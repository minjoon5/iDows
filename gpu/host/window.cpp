// SPDX-License-Identifier: GPL-3.0-or-later

// iOS's screen as a window on Windows, and its touches, keys and wheel (window.h). A client of
// ikernel's panel link (kernel/hostlink.h) that has the surfaces' memory mapped: the link says
// where in it a frame is ('IDFR'), which goes from there into a texture. So no picture crosses a
// socket, unless the surface is not in that memory ('IDFB').
#include <winsock2.h>
#include <windows.h>
#include <windowsx.h>

#include <commctrl.h>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <dwmapi.h>
#include <dxgi1_4.h>
#include <imm.h>
#include <propsys.h>
#include <shellapi.h>
extern "C" {  // (MinGW-w64's does not say so itself)
#include <hidsdi.h>
}

#include <math.h>
#include <stdio.h>
#include <string.h>

#include <algorithm>
#include <atomic>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <vector>

#include "window.h"

namespace {
constexpr uint32_t tag(const char (&t)[5]) {
  return static_cast<uint32_t>(t[0]) | static_cast<uint32_t>(t[1]) << 8 | static_cast<uint32_t>(t[2]) << 16 |
         static_cast<uint32_t>(t[3]) << 24;
}
enum Phase : uint32_t { kDown, kMove, kUp, kCancel };
constexpr uint32_t kMouseFinger = 1, kWheelFinger[2] = {0, 2}, kFirstTouch = 3;
constexpr uint32_t kFingers = 5;  // that iOS's screen has (kernel/iokit.cpp)
bool g_fingers[kFingers];         // which of them are down
constexpr UINT_PTR kStatusTimer = 1, kWheelTimer = 2, kSwipeTimer = 3, kHoldTimer = 4;

const uint8_t* g_ram;
uint64_t g_ram_length;
int g_port;
HWND g_window, g_view;
std::atomic<uint32_t> g_view_size{0};           // width | height << 16
std::atomic<uint32_t> g_picture_size{1170 | 2532u << 16};
std::atomic<uint32_t> g_shown{0}, g_drawn{0};   // frames the window showed, and iOS drew
std::atomic<bool> g_linked{false}, g_pictured{false}, g_on{true};
std::atomic<uint64_t> g_asked{0};               // when a finger went down that no frame has followed yet
std::mutex g_send;
SOCKET g_link = INVALID_SOCKET;                 // under g_send

// The app speaks Windows' language, Korean or else English, or the one chosen in the window's menu (the
// icon in the title bar). iOS has its own.
constexpr wchar_t kSettings[] = L"Software\\iDows";
int g_korean = -1;  // -1: not looked up yet
bool korean() {
  DWORD kept = 0, size = sizeof kept;
  if (g_korean < 0)
    g_korean = RegGetValueW(HKEY_CURRENT_USER, kSettings, L"Korean", RRF_RT_REG_DWORD, nullptr, &kept, &size) == ERROR_SUCCESS
                 ? kept != 0
                 : PRIMARYLANGID(GetUserDefaultUILanguage()) == LANG_KOREAN;
  return g_korean != 0;
}
void choose_language(bool ko) {
  const DWORD kept = ko;
  g_korean = ko;
  RegSetKeyValueW(HKEY_CURRENT_USER, kSettings, L"Korean", REG_DWORD, &kept, sizeof kept);
}
const wchar_t* say(const wchar_t* ko, const wchar_t* en) { return korean() ? ko : en; }

void put(const void* data, int size) {
  std::lock_guard<std::mutex> hold(g_send);
  if (g_link != INVALID_SOCKET) send(g_link, static_cast<const char*>(data), size, 0);
}
void put(uint32_t magic, uint32_t a = 0, uint32_t b = 0, uint32_t c = 0, uint32_t d = 0) {
  const uint32_t record[5] = {magic, a, b, c, d};
  put(record, sizeof record);
}
void touch(uint32_t finger, uint32_t phase, float x, float y) {
  if (finger < kFingers) g_fingers[finger] = phase < kUp;
  const float at[2] = {std::clamp(x, 0.f, 1.f), std::clamp(y, 0.f, 1.f)};
  uint32_t bits[2];
  memcpy(bits, at, sizeof bits);
  uint64_t none = 0;
  if (phase == kDown && g_pictured) g_asked.compare_exchange_strong(none, GetTickCount64());
  put(tag("IDTC"), finger, phase, bits[0], bits[1]);
}

// A picture wider than high is a Mac's (scripts/mac.sh), which has a pointer in place of fingers.
bool mac() {
  const uint32_t picture = g_picture_size;
  return (picture & 0xffff) > picture >> 16;
}
void pointer(uint32_t buttons, float x, float y) {
  const float at[2] = {std::clamp(x, 0.f, 1.f), std::clamp(y, 0.f, 1.f)};
  uint32_t bits[2];
  memcpy(bits, at, sizeof bits);
  put(tag("IDPT"), buttons, 1 /* of the whole screen */, bits[0], bits[1]);
}

bool take(SOCKET s, void* to, size_t size) {
  for (char* p = static_cast<char*>(to); size;) {
    const int n = recv(s, p, static_cast<int>(std::min<size_t>(size, 1 << 20)), 0);
    if (n <= 0) return false;
    p += n;
    size -= static_cast<size_t>(n);
  }
  return true;
}

// ---- the picture ---------------------------------------------------------------------------

template <typename T>
void drop(T*& p) {
  if (p) p->Release();
  p = nullptr;
}

const char kShaders[] = R"(
Texture2D picture : register(t0);
SamplerState smooth : register(s0);
struct Corner { float4 at : SV_Position; float2 uv : TEXCOORD; };
Corner corner(uint n : SV_VertexID) {
  Corner c;
  c.uv = float2((n << 1) & 2, n & 2);
  c.at = float4(c.uv * float2(2, -2) + float2(-1, 1), 0, 1);
  return c;
}
float4 colour(Corner c) : SV_Target { return float4(picture.Sample(smooth, c.uv).rgb, 1); }
)";

// Used by the link's thread alone.
class Screen {
 public:
  bool start(HWND view) {
    const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_0};
    HRESULT r = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, D3D11_CREATE_DEVICE_SINGLETHREADED, levels,
                                  2, D3D11_SDK_VERSION, &device_, nullptr, &context_);
    if (FAILED(r)) return failed("Direct3D 11", r);
    IDXGIDevice1* dxgi = nullptr;
    IDXGIAdapter* adapter = nullptr;
    IDXGIFactory2* factory = nullptr;
    r = device_->QueryInterface(__uuidof(IDXGIDevice1), reinterpret_cast<void**>(&dxgi));
    if (SUCCEEDED(r)) dxgi->SetMaximumFrameLatency(1);
    if (SUCCEEDED(r)) r = dxgi->GetAdapter(&adapter);
    if (SUCCEEDED(r)) r = adapter->GetParent(__uuidof(IDXGIFactory2), reinterpret_cast<void**>(&factory));
    if (SUCCEEDED(r)) {
      DXGI_SWAP_CHAIN_DESC1 d = {};
      d.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
      d.SampleDesc.Count = 1;
      d.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
      d.BufferCount = 3;
      d.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
      r = factory->CreateSwapChainForHwnd(device_, view, &d, nullptr, nullptr, &chain_);
      if (FAILED(r)) {
        d.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;
        d.BufferCount = 1;
        r = factory->CreateSwapChainForHwnd(device_, view, &d, nullptr, nullptr, &chain_);
      }
      factory->MakeWindowAssociation(view, DXGI_MWA_NO_WINDOW_CHANGES | DXGI_MWA_NO_ALT_ENTER);
    }
    drop(factory);
    drop(adapter);
    drop(dxgi);
    if (FAILED(r)) return failed("a swap chain", r);
    ID3DBlob *vs = nullptr, *ps = nullptr, *why = nullptr;
    r = D3DCompile(kShaders, sizeof kShaders - 1, nullptr, nullptr, nullptr, "corner", "vs_4_0", 0, 0, &vs, &why);
    if (SUCCEEDED(r)) r = D3DCompile(kShaders, sizeof kShaders - 1, nullptr, nullptr, nullptr, "colour", "ps_4_0", 0, 0, &ps, &why);
    if (SUCCEEDED(r)) r = device_->CreateVertexShader(vs->GetBufferPointer(), vs->GetBufferSize(), nullptr, &vertex_);
    if (SUCCEEDED(r)) r = device_->CreatePixelShader(ps->GetBufferPointer(), ps->GetBufferSize(), nullptr, &pixel_);
    drop(vs);
    drop(ps);
    drop(why);
    D3D11_SAMPLER_DESC s = {};
    s.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    s.AddressU = s.AddressV = s.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    s.MipLODBias = -0.5f;  // (text stays sharper than the whole average leaves it)
    s.MaxLOD = D3D11_FLOAT32_MAX;
    if (SUCCEEDED(r)) r = device_->CreateSamplerState(&s, &sampler_);
    return SUCCEEDED(r) || failed("the shaders", r);
  }

  void picture(const void* pixels, uint32_t w, uint32_t h, uint32_t row, DXGI_FORMAT format) {
    if (!texture_ || w != w_ || h != h_ || format != format_) {
      drop(seen_);
      drop(texture_);
      D3D11_TEXTURE2D_DESC d = {};
      d.Width = w;
      d.Height = h;
      d.Format = format;
      d.ArraySize = 1;
      d.SampleDesc.Count = 1;
      d.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
      d.MiscFlags = D3D11_RESOURCE_MISC_GENERATE_MIPS;
      HRESULT r = device_->CreateTexture2D(&d, nullptr, &texture_);
      if (SUCCEEDED(r)) r = device_->CreateShaderResourceView(texture_, nullptr, &seen_);
      if (FAILED(r)) {
        failed("a texture", r);
        drop(texture_);
        return;
      }
      w_ = w, h_ = h, format_ = format;
    }
    context_->UpdateSubresource(texture_, 0, nullptr, pixels, row, 0);
    fresh_ = true;
  }

  // Shows the picture, where it is new or the window has another size. False once the GPU is gone.
  bool show() {
    const uint32_t size = g_view_size.load();
    const uint32_t w = size & 0xffff, h = size >> 16;
    if (!seen_ || !w || !h || (!fresh_ && size == size_)) return true;
    if (size != size_) {
      drop(target_);
      context_->ClearState();
      HRESULT r = chain_->ResizeBuffers(0, w, h, DXGI_FORMAT_UNKNOWN, 0);
      if (FAILED(r)) return failed("the window's new size", r);
      size_ = size;
    }
    if (fresh_) context_->GenerateMips(seen_);
    ID3D11Texture2D* back = nullptr;
    HRESULT r = S_OK;
    if (!target_) {
      r = chain_->GetBuffer(0, __uuidof(ID3D11Texture2D), reinterpret_cast<void**>(&back));
      if (SUCCEEDED(r)) r = device_->CreateRenderTargetView(back, nullptr, &target_);
      drop(back);
      if (FAILED(r)) return failed("the window's picture", r);
    }
    const D3D11_VIEWPORT port = {0, 0, static_cast<float>(w), static_cast<float>(h), 0, 1};
    context_->OMSetRenderTargets(1, &target_, nullptr);
    context_->RSSetViewports(1, &port);
    context_->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    context_->VSSetShader(vertex_, nullptr, 0);
    context_->PSSetShader(pixel_, nullptr, 0);
    context_->PSSetShaderResources(0, 1, &seen_);
    context_->PSSetSamplers(0, 1, &sampler_);
    context_->Draw(3, 0);
    // (0: the newest picture is on the glass at the next refresh, and nothing here waits for one)
    r = chain_->Present(0, 0);
    fresh_ = false;
    if (FAILED(r)) return failed("showing a picture", r);
    return true;
  }

  void end() {
    drop(target_), drop(seen_), drop(texture_), drop(sampler_), drop(pixel_), drop(vertex_), drop(chain_);
    if (context_) context_->ClearState(), context_->Flush();
    drop(context_), drop(device_);
    size_ = 0;
  }

 private:
  static bool failed(const char* what, HRESULT r) {
    fprintf(stderr, "window: %s: %#lx\n", what, static_cast<unsigned long>(r));
    return false;
  }
  ID3D11Device* device_ = nullptr;
  ID3D11DeviceContext* context_ = nullptr;
  IDXGISwapChain1* chain_ = nullptr;
  ID3D11VertexShader* vertex_ = nullptr;
  ID3D11PixelShader* pixel_ = nullptr;
  ID3D11SamplerState* sampler_ = nullptr;
  ID3D11Texture2D* texture_ = nullptr;
  ID3D11ShaderResourceView* seen_ = nullptr;
  ID3D11RenderTargetView* target_ = nullptr;
  uint32_t w_ = 0, h_ = 0, size_ = 0;
  DXGI_FORMAT format_ = DXGI_FORMAT_UNKNOWN;
  bool fresh_ = false;
};

// ---- the link ------------------------------------------------------------------------------

struct Link {
  Screen& screen;
  std::vector<uint8_t> pixels;
  uint32_t last = 0;

  void drew(uint32_t sequence, uint32_t w, uint32_t h) {
    const uint32_t more = sequence - last;
    g_drawn += last && more < 1000 ? more : 1;
    last = sequence;
    g_shown++;
    g_pictured = true;
    g_asked = 0;
    if (g_picture_size.exchange(w | h << 16) != (w | h << 16)) PostMessageW(g_window, WM_APP, 0, 0);
  }

  // One record of the server's. False: the connection is over.
  bool record(SOCKET s) {
    uint32_t r[4];
    if (!take(s, r, sizeof r)) return false;
    const uint32_t w = r[1], h = r[2];
    const bool sized = w && h && w <= 8192 && h <= 8192;
    if (r[0] == tag("IDFR")) {
      struct { uint64_t at; uint32_t row, format; } p;
      if (!take(s, &p, sizeof p) || !sized || p.format > 1) return false;
      const uint32_t bytes = p.format ? 8 : 4;
      if (p.row < uint64_t{w} * bytes || p.at > g_ram_length || uint64_t{p.row} * h > g_ram_length - p.at) return false;
      screen.picture(g_ram + p.at, w, h, p.row, p.format ? DXGI_FORMAT_R16G16B16A16_FLOAT : DXGI_FORMAT_B8G8R8A8_UNORM);
      put(tag("IDFD"), r[3]);
      drew(r[3], w, h);
    } else if (r[0] == tag("IDFB")) {
      if (!sized) return false;
      pixels.resize(size_t{w} * h * 4);
      if (!take(s, pixels.data(), pixels.size())) return false;
      screen.picture(pixels.data(), w, h, w * 4, DXGI_FORMAT_R8G8B8A8_UNORM);
      drew(r[3], w, h);
    } else if (r[0] == tag("IDPW")) {
      g_on = r[1] != 0;
    }
    return true;
  }

  // False: the GPU is gone.
  bool serve(SOCKET s) {
    for (;;) {
      fd_set in;
      FD_ZERO(&in);
      FD_SET(s, &in);
      timeval wait = {0, 30000};  // (then the window may have another size)
      const int n = select(0, &in, nullptr, nullptr, &wait);
      if (n < 0 || (n > 0 && !record(s))) return true;
      if (!screen.show()) return false;
    }
  }
};

SOCKET dial() {
  SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
  sockaddr_in a = {};
  a.sin_family = AF_INET;
  a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  a.sin_port = htons(static_cast<u_short>(g_port));
  if (s != INVALID_SOCKET && connect(s, reinterpret_cast<sockaddr*>(&a), sizeof a) == 0) {
    const DWORD on = 1;
    setsockopt(s, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&on), sizeof on);
    return s;
  }
  if (s != INVALID_SOCKET) closesocket(s);
  return INVALID_SOCKET;
}

void link_main() {
  SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_ABOVE_NORMAL);
  Screen screen;
  bool there = false;
  for (int failures = 0; failures < 5;) {
    if (!there) {
      there = screen.start(g_view);
      if (!there) {
        screen.end();
        failures++;
        Sleep(1000);
        continue;
      }
    }
    SOCKET s = dial();
    if (s == INVALID_SOCKET) {  // (backboardd listens once iOS is that far)
      Sleep(500);
      screen.show();
      continue;
    }
    {
      std::lock_guard<std::mutex> hold(g_send);
      g_link = s;
    }
    if (g_ram) put(tag("IDFS"), 1);
    g_linked = true;
    PostMessageW(g_window, WM_APP + 2, 0, 0);
    Link link{screen, {}};
    if (link.serve(s)) {
      if (link.last) failures = 0;
    } else {
      screen.end();
      there = false;
      failures++;
    }
    g_linked = g_pictured = false;
    std::lock_guard<std::mutex> hold(g_send);
    g_link = INVALID_SOCKET;
    closesocket(s);
  }
  fprintf(stderr, "window: no picture can be shown here: scripts/boot.sh --web has it in a browser\n");
  PostMessageW(g_window, WM_APP + 1, 0, 0);
}

// ---- the input -----------------------------------------------------------------------------

struct At { float x, y; };
At in_view(POINT p) {
  RECT r;
  GetClientRect(g_view, &r);
  return {static_cast<float>(p.x) / static_cast<float>(std::max(1L, r.right)),
          static_cast<float>(p.y) / static_cast<float>(std::max(1L, r.bottom))};
}

// A swipe by a key: a finger moved by a timer.
struct Swipe { At from, to; int step, steps; } g_swipe;
void swipe(At from, At to) {
  if (g_swipe.steps) return;
  g_swipe = {from, to, 0, 15};
  touch(kMouseFinger, kDown, from.x, from.y);
  SetTimer(g_view, kSwipeTimer, 15, nullptr);
}
void swipe_on() {
  Swipe& s = g_swipe;
  s.step++;
  const float t = static_cast<float>(s.step) / static_cast<float>(s.steps);
  const At at = {s.from.x + (s.to.x - s.from.x) * t, s.from.y + (s.to.y - s.from.y) * t};
  touch(kMouseFinger, s.step == s.steps ? kUp : kMove, at.x, at.y);
  if (s.step < s.steps) return;
  KillTimer(g_view, kSwipeTimer);
  s = {};
}

// The fingers on the touchpad, which its wheel messages do not tell of: Windows goes on sending those
// after the fingers have left, for a page that glides on. Here iOS does that itself.
struct Pad {
  struct Device { std::vector<uint8_t> parsed; std::vector<USHORT> contacts; };  // (a link collection for each contact)
  std::map<HANDLE, Device> devices;
  std::set<ULONG> down;
  ULONG left = 0;    // contacts of this moment that further reports have
  uint64_t at = 0;   // the last report
} g_pad;

Pad::Device& pad_device(HANDLE h) {
  auto [it, fresh] = g_pad.devices.try_emplace(h);
  Pad::Device& d = it->second;
  UINT size = 0;
  if (!fresh || GetRawInputDeviceInfoW(h, RIDI_PREPARSEDDATA, nullptr, &size) != 0 || !size) return d;
  d.parsed.resize(size);
  if (GetRawInputDeviceInfoW(h, RIDI_PREPARSEDDATA, d.parsed.data(), &size) == static_cast<UINT>(-1)) return d;
  auto* parsed = reinterpret_cast<PHIDP_PREPARSED_DATA>(d.parsed.data());
  HIDP_CAPS caps = {};
  if (HidP_GetCaps(parsed, &caps) != HIDP_STATUS_SUCCESS) return d;
  USHORT n = caps.NumberInputValueCaps;
  std::vector<HIDP_VALUE_CAPS> values(n);
  if (!n || HidP_GetValueCaps(HidP_Input, values.data(), &n, parsed) != HIDP_STATUS_SUCCESS) return d;
  for (USHORT k = 0; k < n; k++)
    if (values[k].UsagePage == 0x0d && !values[k].IsRange && values[k].NotRange.Usage == 0x51)
      d.contacts.push_back(values[k].LinkCollection);
  std::sort(d.contacts.begin(), d.contacts.end());
  return d;
}

void pad_report(HRAWINPUT input) {
  UINT size = 0;
  if (GetRawInputData(input, RID_INPUT, nullptr, &size, sizeof(RAWINPUTHEADER)) != 0 || !size) return;
  std::vector<uint64_t> room(size / 8 + 1);
  auto* raw = reinterpret_cast<RAWINPUT*>(room.data());
  if (GetRawInputData(input, RID_INPUT, raw, &size, sizeof(RAWINPUTHEADER)) != size) return;
  if (raw->header.dwType != RIM_TYPEHID) return;
  Pad::Device& d = pad_device(raw->header.hDevice);
  if (d.contacts.empty()) return;
  auto* parsed = reinterpret_cast<PHIDP_PREPARSED_DATA>(d.parsed.data());
  const ULONG length = raw->data.hid.dwSizeHid;
  for (DWORD k = 0; k < raw->data.hid.dwCount; k++) {
    auto* report = reinterpret_cast<PCHAR>(raw->data.hid.bRawData + size_t{k} * length);
    // The first report of a moment has how many contacts there are, and those that follow for the rest have 0.
    ULONG count = 0;
    if (HidP_GetUsageValue(HidP_Input, 0x0d, 0, 0x54, &count, parsed, report, length) != HIDP_STATUS_SUCCESS) continue;
    if (count) g_pad.left = count;
    for (size_t c = 0; c < d.contacts.size() && g_pad.left; c++, g_pad.left--) {
      ULONG id = 0, n = 8;
      USAGE pressed[8] = {};
      if (HidP_GetUsageValue(HidP_Input, 0x0d, d.contacts[c], 0x51, &id, parsed, report, length) != HIDP_STATUS_SUCCESS) continue;
      const bool known = HidP_GetUsages(HidP_Input, 0x0d, d.contacts[c], pressed, &n, parsed, report, length) == HIDP_STATUS_SUCCESS;
      if (known && std::find(pressed, pressed + n, 0x42) != pressed + n) g_pad.down.insert(id);
      else g_pad.down.erase(id);
    }
    g_pad.at = GetTickCount64();
  }
}
// Two fingers are what turns the wheel. (A pad reports all the time they are there.)
bool pad_scrolls() { return g_pad.down.size() >= 2 && GetTickCount64() - g_pad.at < 500; }

// The wheel: a finger that drags from where the pointer is. A page may go on for longer than the screen
// has room, and iOS has no finger past the edge: another then comes down at the far side before the first
// one leaves, which to iOS is one drag that never ended.
struct Wheel {
  bool down, pad;
  uint32_t finger, leaving;  // of kWheelFinger; leaving: the other one is still down
  At at, left_at;
  float left_x, left_y;
  int idle;
} g_wheel;
bool g_gliding = false;     // the pad's fingers have left: iOS glides, and what Windows sends for it is nothing
uint64_t g_wheel_time = 0;  // the last message

void wheel_turned(POINT p, float x, float y) {
  Wheel& w = g_wheel;
  const uint64_t now = GetTickCount64();
  const bool chained = now - g_wheel_time < 300;
  g_wheel_time = now;
  if (g_gliding && chained && !pad_scrolls()) return;
  g_gliding = false;
  if (!w.down) {
    w = {};
    w.down = true;
    // (away from the edges, where a drag that begins is a gesture of the system's)
    w.at = in_view(p);
    w.at = {std::clamp(w.at.x, 0.1f, 0.9f), std::clamp(w.at.y, 0.1f, 0.9f)};
    touch(kWheelFinger[0], kDown, w.at.x, w.at.y);
    SetTimer(g_view, kWheelTimer, 10, nullptr);
  }
  w.pad = pad_scrolls();
  w.left_x += x;
  w.left_y += y;
  w.idle = 0;
}
void wheel_lift(uint32_t phase) {
  Wheel& w = g_wheel;
  if (!w.down) return;
  if (w.leaving) touch(kWheelFinger[1 - w.finger], phase, w.left_at.x, w.left_at.y);
  touch(kWheelFinger[w.finger], phase, w.at.x, w.at.y);
  KillTimer(g_view, kWheelTimer);
  w = {};
}
void wheel_on() {
  Wheel& w = g_wheel;
  if (w.leaving) {
    touch(kWheelFinger[1 - w.finger], kUp, w.left_at.x, w.left_at.y);
    w.leaving = 0;
  }
  if (fabsf(w.left_x) + fabsf(w.left_y) < 0.0005f) {
    if (w.pad && pad_scrolls()) w.idle = 0;  // resting there: what they hold stays held
    else if (++w.idle == 8) wheel_lift(kUp);
    return;
  }
  const float part = w.pad ? 0.5f : 0.25f;
  const float x = std::clamp(w.left_x * part, -0.12f, 0.12f), y = std::clamp(w.left_y * part, -0.12f, 0.12f);
  w.left_x -= x;
  w.left_y -= y;
  w.at = {std::clamp(w.at.x + x, 0.01f, 0.99f), std::clamp(w.at.y + y, 0.01f, 0.99f)};
  touch(kWheelFinger[w.finger], kMove, w.at.x, w.at.y);
  const bool wide = w.at.x < 0.13f ? x < 0 : w.at.x > 0.87f && x > 0;
  const bool high = w.at.y < 0.13f ? y < 0 : w.at.y > 0.87f && y > 0;
  if (!wide && !high) return;
  w.left_at = w.at;
  w.leaving = 1;
  w.finger = 1 - w.finger;
  if (wide) w.at.x = x > 0 ? 0.15f : 0.85f;
  if (high) w.at.y = y > 0 ? 0.15f : 0.85f;
  touch(kWheelFinger[w.finger], kDown, w.at.x, w.at.y);
}

// HID usages of the keyboard page by the key's place (its scan code; 0x100: the extended ones), so
// that iOS's own layouts apply.
uint32_t usage_of(uint32_t scan) {
  static const uint8_t plain[0x59] = {
      0,    0x29, 0x1e, 0x1f, 0x20, 0x21, 0x22, 0x23, 0x24, 0x25, 0x26, 0x27, 0x2d, 0x2e, 0x2a, 0x2b,  // Esc 1..0 - = Bksp Tab
      0x14, 0x1a, 0x08, 0x15, 0x17, 0x1c, 0x18, 0x0c, 0x12, 0x13, 0x2f, 0x30, 0x28, 0xe0, 0x04, 0x16,  // Q..P [ ] Enter Ctrl A S
      0x07, 0x09, 0x0a, 0x0b, 0x0d, 0x0e, 0x0f, 0x33, 0x34, 0x35, 0xe1, 0x31, 0x1d, 0x1b, 0x06, 0x19,  // D..L ; ' ` Shift \ Z X C V
      0x05, 0x11, 0x10, 0x36, 0x37, 0x38, 0xe5, 0x55, 0xe2, 0x2c, 0x39, 0x3a, 0x3b, 0x3c, 0x3d, 0x3e,  // B N M , . / Shift * Alt Space Caps F1..F5
      0x3f, 0x40, 0x41, 0x42, 0x43, 0x53, 0x47, 0x5f, 0x60, 0x61, 0x56, 0x5c, 0x5d, 0x5e, 0x57, 0x59,  // F6..F10 Num Scroll, the pad
      0x5a, 0x5b, 0x62, 0x63, 0,    0,    0x64, 0x44, 0x45};
  static const std::map<uint32_t, uint8_t> extended = {
      {0x1c, 0x58}, {0x1d, 0xe4}, {0x35, 0x54}, {0x38, 0xe6}, {0x47, 0x4a}, {0x48, 0x52}, {0x49, 0x4b}, {0x4b, 0x50},
      {0x4d, 0x4f}, {0x4f, 0x4d}, {0x50, 0x51}, {0x51, 0x4e}, {0x52, 0x49}, {0x53, 0x4c}, {0x5b, 0xe3}, {0x5c, 0xe7}};
  if (scan & 0x100) {
    auto it = extended.find(scan & 0xff);
    return it == extended.end() ? 0 : it->second;
  }
  switch (scan) {
    case 0x70: return 0x88;  // the Korean and Japanese keyboards' own
    case 0x71: return 0x91;
    case 0x72: return 0x90;
  }
  return scan < sizeof plain ? plain[scan] : 0;
}

// iOS has it, and its own on the screen is away: from the start, as iOS takes a while to get ready for one
// that comes, until a finger on the screen asks for its own. The next key then brings it back.
bool g_keyboard = false;
std::set<uint32_t> g_keys;
void key_up(uint32_t usage) { put(tag("IDKK"), 0, 7, usage, 0); }
void keys_up() {
  for (uint32_t usage : g_keys) key_up(usage);
  g_keys.clear();
}
void keyboard(bool there) {
  if (g_keyboard == there) return;
  if (!there) keys_up();
  g_keyboard = there;
  struct { uint32_t magic, slot, vendor, product, flags; char uuid[40], name[128]; } r = {};
  static_assert(sizeof r == 188);
  r.magic = tag("IDKB");
  if (there) {
    r.flags = 1 | 8 | 0xff00;  // there, USB, all the modifiers
    strcpy(r.uuid, "49446f77-734b-4244-8000-000000000001");
    strcpy(r.name, "iDows Keyboard");
  }
  put(&r, sizeof r);
}

void full_screen() {
  static WINDOWPLACEMENT before = {};
  const LONG_PTR style = GetWindowLongPtrW(g_window, GWL_STYLE);
  if (style & WS_CAPTION) {
    MONITORINFO m = {};
    m.cbSize = sizeof m;
    before.length = sizeof before;
    GetWindowPlacement(g_window, &before);
    GetMonitorInfoW(MonitorFromWindow(g_window, MONITOR_DEFAULTTONEAREST), &m);
    SetWindowLongPtrW(g_window, GWL_STYLE, style & ~static_cast<LONG_PTR>(WS_OVERLAPPEDWINDOW));
    const RECT& r = m.rcMonitor;
    SetWindowPos(g_window, HWND_TOP, r.left, r.top, r.right - r.left, r.bottom - r.top, SWP_FRAMECHANGED);
  } else {
    SetWindowLongPtrW(g_window, GWL_STYLE, style | WS_OVERLAPPEDWINDOW);
    SetWindowPlacement(g_window, &before);
    SetWindowPos(g_window, nullptr, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_FRAMECHANGED);
  }
}

// The window's own keys. True if `key` is one.
bool own_key(WPARAM key, bool down, bool again) {
  if (mac() && key != VK_F11) return false;
  switch (key) {
    case VK_F1: if (down && !again) swipe({0.5f, 0.995f}, {0.5f, 0.4f}); return true;
    case VK_F2: if (down && !again) swipe({0.9f, 0.001f}, {0.9f, 0.45f}); return true;
    case VK_F3: if (!again) put(tag("IDKY"), 0x0c, 0x30, down); return true;
    case VK_F11: if (down && !again) full_screen(); return true;
  }
  return false;
}

// The title bar, the space beside the picture and the line under it have one backdrop, Mica, as
// Explorer and Settings have it: the desktop's picture, blurred, while the window is the active one, and one
// colour while it is not. It shows wherever the window's own pixels are black with no alpha, which is what
// GDI's black is.
bool g_backdrop = false;
constexpr COLORREF kPlain = RGB(17, 17, 17);  // where Windows has none
void backdrop() {
  const int mica = 2 /* DWMSBT_MAINWINDOW */;
  const BOOL on = TRUE;
  const MARGINS all = {-1, -1, -1, -1};
  // (before Windows 11 22H2 there is no such setting, but its forerunner, or neither)
  g_backdrop = (SUCCEEDED(DwmSetWindowAttribute(g_window, 38 /* DWMWA_SYSTEMBACKDROP_TYPE */, &mica, sizeof mica)) ||
                SUCCEEDED(DwmSetWindowAttribute(g_window, 1029 /* Windows 11 21H2's */, &on, sizeof on))) &&
               SUCCEEDED(DwmExtendFrameIntoClientArea(g_window, &all));
}
void clear(HDC dc, const RECT& r) {
  SetDCBrushColor(dc, g_backdrop ? RGB(0, 0, 0) : kPlain);
  FillRect(dc, &r, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
}

wchar_t g_status[200] = L"";  // the line of text under the picture
int status_height() { return MulDiv(26, static_cast<int>(GetDpiForWindow(g_window)), 96); }

// A window of the picture's shape, as high as nine tenths of the desktop where it has the width
void shape() {
  MONITORINFO m = {};
  m.cbSize = sizeof m;
  GetMonitorInfoW(MonitorFromWindow(g_window, MONITOR_DEFAULTTONEAREST), &m);
  const RECT& work = m.rcWork;
  const uint32_t picture = g_picture_size;
  int h = (work.bottom - work.top) * 9 / 10 - status_height(), w = MulDiv(h, picture & 0xffff, picture >> 16);
  const int most = (work.right - work.left) * 9 / 10;
  if (w > most) w = most, h = MulDiv(w, picture >> 16, picture & 0xffff);
  RECT r = {0, 0, w, h + status_height()};
  AdjustWindowRectExForDpi(&r, WS_OVERLAPPEDWINDOW, FALSE, 0, GetDpiForWindow(g_window));
  const int fw = r.right - r.left, fh = r.bottom - r.top;
  SetWindowPos(g_window, nullptr, work.left + (work.right - work.left - fw) / 2,
               work.top + std::max(0L, (work.bottom - work.top - fh) / 2), fw, fh, SWP_NOZORDER | SWP_NOACTIVATE);
}

// The picture in the middle, as large as its shape allows, and the line of text under it.
void lay_out() {
  RECT r;
  GetClientRect(g_window, &r);
  const int line = status_height();
  const int w = r.right, h = std::max(0L, r.bottom - line);
  const uint32_t picture = g_picture_size;
  const int pw = picture & 0xffff, ph = picture >> 16;
  int vw = w, vh = MulDiv(w, ph, pw);
  if (vh > h) vh = h, vw = MulDiv(h, pw, ph);
  if (vw > 0 && vh > 0) {
    g_view_size = static_cast<uint32_t>(vw) | static_cast<uint32_t>(vh) << 16;
    MoveWindow(g_view, (w - vw) / 2, (h - vh) / 2, vw, vh, TRUE);
  }
  InvalidateRect(g_window, nullptr, FALSE);
}

// What is not the picture's.
void paint() {
  PAINTSTRUCT ps;
  HDC dc = BeginPaint(g_window, &ps);
  RECT r;
  GetClientRect(g_window, &r);
  const int w = r.right, line = status_height(), top = std::max(0L, r.bottom - line);
  clear(dc, {0, 0, w, top});
  // GDI's text has no alpha, without which the backdrop would shine through it: drawn white on black, a
  // pixel's brightness is how much of it is the text's.
  BITMAPINFO info = {};
  info.bmiHeader.biSize = sizeof info.bmiHeader;
  info.bmiHeader.biWidth = w;
  info.bmiHeader.biHeight = -line;
  info.bmiHeader.biPlanes = 1;
  info.bmiHeader.biBitCount = 32;
  void* bits = nullptr;
  HDC mem = CreateCompatibleDC(dc);
  HBITMAP bitmap = w > 0 ? CreateDIBSection(dc, &info, DIB_RGB_COLORS, &bits, nullptr, 0) : nullptr;
  if (mem && bitmap) {
    const int dpi = static_cast<int>(GetDpiForWindow(g_window)), margin = line / 3, room = std::max(1, w - 2 * margin);
    const auto font_of = [&](int height) {
      return CreateFontW(-height, 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0, 0, ANTIALIASED_QUALITY, 0, L"Malgun Gothic");
    };
    int height = MulDiv(12, dpi, 96);
    HFONT font = font_of(height);
    HGDIOBJ old_bitmap = SelectObject(mem, bitmap), old_font = SelectObject(mem, font);
    // (smaller where the line is wider than the window, as far as it can be read)
    const int length = static_cast<int>(wcslen(g_status)), least = MulDiv(9, dpi, 96);
    for (SIZE size; height > least && GetTextExtentPoint32W(mem, g_status, length, &size) && size.cx > room;) {
      HFONT smaller = font_of(--height);
      SelectObject(mem, smaller);
      DeleteObject(font);
      font = smaller;
    }
    SetBkMode(mem, TRANSPARENT);
    SetTextColor(mem, RGB(255, 255, 255));
    RECT at = {margin, 0, w - margin, line};
    DrawTextW(mem, g_status, -1, &at, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
    GdiFlush();
    uint32_t* pixel = static_cast<uint32_t*>(bits);
    for (uint32_t* end = pixel + static_cast<size_t>(w) * line; pixel != end; pixel++) {
      const uint32_t a = *pixel >> 8 & 0xff, back = g_backdrop ? 0 : GetRValue(kPlain);
      const uint32_t v = (a * 220 + (255 - a) * back) / 255;
      *pixel = (g_backdrop ? a : 255) << 24 | v << 16 | v << 8 | v;
    }
    BitBlt(dc, 0, top, w, line, mem, 0, 0, SRCCOPY);
    SelectObject(mem, old_font);
    DeleteObject(font);
    SelectObject(mem, old_bitmap);
  }
  if (bitmap) DeleteObject(bitmap);
  if (mem) DeleteDC(mem);
  EndPaint(g_window, &ps);
}

void say_status() {
  static uint64_t before = GetTickCount64();
  static uint32_t shown = 0, drawn = 0;
  const uint64_t now = GetTickCount64();
  const float seconds = std::max(0.001f, static_cast<float>(now - before) / 1000.f);
  const uint32_t s = g_shown, d = g_drawn;
  const float here = static_cast<float>(s - shown) / seconds, ios = static_cast<float>(d - drawn) / seconds;
  before = now, shown = s, drawn = d;
  // A touch that nothing on the screen follows: often one of nothing, else iOS is stuck. The line is
  // what scripts/stalls.py waits for, which then notes what iOS's processes wait for.
  static uint64_t told = 0;
  const uint64_t asked = g_asked;
  const uint64_t still = asked && asked < now ? (now - asked) / 1000 : 0;
  if (still >= 4 && told != asked) {
    fprintf(stderr, "window: no frame for %llu s after a touch\n", static_cast<unsigned long long>(still));
    told = asked;
  }
  wchar_t text[200];
  const wchar_t* off = g_on ? L"" : say(L" | 화면 꺼짐", L" | Screen off");
  if (!g_linked || !g_pictured)
    wcscpy(text, g_linked ? say(L"첫 화면을 기다리는 중", L"Waiting for the first picture") : say(L"시작하는 중", L"Starting"));
  else if (mac())
    swprintf(text, 200, say(L"iDows: %.0fFPS | macOS: %.0fFPS%ls | F11: 전체 화면",
                            L"iDows: %.0fFPS | macOS: %.0fFPS%ls | F11: Full Screen"), here, ios, off);
  else
    swprintf(text, 200, say(L"iDows: %.0fFPS | iOS: %.0fFPS%ls | F1: 홈 | F2: 제어 센터 | F3: 화면 잠금 | F11: 전체 화면",
                            L"iDows: %.0fFPS | iOS: %.0fFPS%ls | F1: Home | F2: Control Center | F3: Lock Screen | F11: Full Screen"),
             here, ios, off);
  if (!wcscmp(text, g_status)) return;
  wcscpy(g_status, text);
  RECT r;
  GetClientRect(g_window, &r);
  r.top = std::max(0L, r.bottom - status_height());
  InvalidateRect(g_window, &r, FALSE);
}

// A finger as iOS has it, of the mouse's or a touch.
//
// One that comes down beside the picture (the bars of a full screen, the line of text) is none until it
// reaches it: it then comes in over the edge, as a finger does from a phone's rim, which is what Home,
// Control Center and going back begin with.
//
// One that scrolls and leaves the picture scrolls on: iOS has no finger past the edge, so another comes
// down at the far side before this one lifts, as the wheel's do. Not one that came in over the edge, nor
// one that rested before it moved: that may carry something, and stays at the edge until it is back.
class Finger {
 public:
  void down(uint32_t finger, At at) {
    *this = {};
    finger_ = finger;
    raw_ = at;
    since_ = GetTickCount64();
    if (!inside(at)) return;
    on_ = true;
    began_ = at;
    scrolls_ = at.x > kRim && at.x < 1 - kRim && at.y > kRim && at.y < 1 - kRim;
    touch(finger_, kDown, at.x, at.y);
  }
  void move(At at) {
    const At before = raw_;
    raw_ = at;
    if (!on_) {
      if (!inside(at)) return;
      on_ = true;
      touch(finger_, kDown, before.x, before.y);  // (touch() has it at the edge it came over)
    }
    lift_other(kUp);
    if (scrolls_ && !moved_ && fabsf(at.x - began_.x) + fabsf(at.y - began_.y) > 0.015f) {
      moved_ = true;
      scrolls_ = GetTickCount64() - since_ < 350;
    }
    At to = {at.x + shift_.x, at.y + shift_.y};
    const bool wide = to.x < 0 ? at.x < before.x : to.x > 1 && at.x > before.x;
    const bool high = to.y < 0 ? at.y < before.y : to.y > 1 && at.y > before.y;
    touch(finger_, kMove, to.x, to.y);
    if (!scrolls_ || !moved_ || (!wide && !high) || std::count(g_fingers, g_fingers + kFingers, true) != 1) return;
    other_ = finger_;
    other_at_ = to;
    if (wide) shift_.x += (to.x < 0 ? 0.85f : 0.15f) - to.x;
    if (high) shift_.y += (to.y < 0 ? 0.85f : 0.15f) - to.y;
    finger_ = static_cast<uint32_t>(std::find(g_fingers, g_fingers + kFingers, false) - g_fingers);
    touch(finger_, kDown, at.x + shift_.x, at.y + shift_.y);
  }
  void up(uint32_t phase) {
    lift_other(phase);
    if (on_) touch(finger_, phase, raw_.x + shift_.x, raw_.y + shift_.y);
    on_ = false;
  }
  void up(uint32_t phase, At at) {
    raw_ = at;
    up(phase);
  }

 private:
  static constexpr float kRim = 0.02f;
  static constexpr uint32_t kNone = ~0u;
  static bool inside(At at) { return at.x >= 0 && at.x <= 1 && at.y >= 0 && at.y <= 1; }
  void lift_other(uint32_t phase) {
    if (other_ != kNone) touch(other_, phase, other_at_.x, other_at_.y);
    other_ = kNone;
  }
  uint32_t finger_ = 0, other_ = kNone;  // other_: the one it was before, still down
  bool on_ = false;                      // iOS has it
  bool scrolls_ = false, moved_ = false;
  At raw_ = {}, began_ = {}, other_at_ = {};
  At shift_ = {};  // from where it is to where iOS has it
  uint64_t since_ = 0;
};

// The right button, or two fingers' tap on a touchpad: a finger that stays where it is for as long as iOS's
// menus take to open, however short the click. Held for longer, it then drags.
struct Hold {
  static constexpr UINT kTime = 800;
  Finger finger;
  bool on = false, pressed = false, ripe = false;
  void down(At at) {
    up(kCancel);
    if (at.x < 0 || at.x > 1 || at.y < 0 || at.y > 1) return;
    on = pressed = true;
    ripe = false;
    finger.down(kMouseFinger, at);
    SetTimer(g_view, kHoldTimer, kTime, nullptr);
  }
  void move(At at) {
    if (on && pressed && ripe) finger.move(at);
  }
  void release() {
    pressed = false;
    if (on && ripe) up(kUp);
  }
  void time() {
    KillTimer(g_view, kHoldTimer);
    ripe = true;
    if (on && !pressed) up(kUp);
  }
  void up(uint32_t phase) {
    if (!on) return;
    KillTimer(g_view, kHoldTimer);
    on = pressed = false;
    finger.up(phase);
  }
};

LRESULT CALLBACK view_proc(HWND w, UINT m, WPARAM a, LPARAM b) {
  static bool down = false;
  static Finger mouse;
  static Hold hold;
  static std::map<uint32_t, std::pair<uint32_t, Finger>> fingers;  // by a pointer's id, with the number it began as
  POINT p = {GET_X_LPARAM(b), GET_Y_LPARAM(b)};
  if (mac() && (m == WM_CAPTURECHANGED || (m >= WM_MOUSEFIRST && m <= WM_MBUTTONDBLCLK))) {
    static uint32_t held = 0;
    const uint32_t now = m == WM_CAPTURECHANGED ? 0
                         : (a & MK_LBUTTON ? 1 : 0) | (a & MK_RBUTTON ? 2 : 0) | (a & MK_MBUTTON ? 4 : 0);
    static At at = {};
    if (m != WM_CAPTURECHANGED) at = in_view(p);
    else if (!held) return 0;
    const uint32_t before = held;
    held = now;
    pointer(now, at.x, at.y);
    if (now && !before) SetFocus(g_window), SetCapture(w);
    if (!now && before && m != WM_CAPTURECHANGED) ReleaseCapture();
    return 0;
  }
  switch (m) {
    case WM_ERASEBKGND: return 1;
    case WM_PAINT: {
      PAINTSTRUCT ps;
      HDC dc = BeginPaint(w, &ps);
      if (!g_pictured) clear(dc, ps.rcPaint);
      EndPaint(w, &ps);
      return 0;
    }
    case WM_LBUTTONDOWN:
      SetFocus(g_window);
      hold.up(kUp);
      SetCapture(w);
      down = true;
      mouse.down(kMouseFinger, in_view(p));
      return 0;
    case WM_MOUSEMOVE:
      if (down) mouse.move(in_view(p));
      hold.move(in_view(p));
      return 0;
    case WM_RBUTTONDOWN:
    case WM_RBUTTONDBLCLK:
      SetFocus(g_window);
      if (down || g_swipe.steps) return 0;
      SetCapture(w);
      hold.down(in_view(p));
      return 0;
    case WM_RBUTTONUP:
      hold.release();
      if (!down && GetCapture() == w) ReleaseCapture();
      return 0;
    case WM_LBUTTONUP:
      if (down) {
        down = false;
        mouse.up(kUp, in_view(p));
        ReleaseCapture();
      }
      return 0;
    case WM_CAPTURECHANGED:
      if (down) mouse.up(kCancel);
      down = false;
      if (hold.pressed) hold.up(kCancel);
      return 0;
    case WM_POINTERDOWN:
    case WM_POINTERUPDATE:
    case WM_POINTERUP:
    case WM_POINTERCAPTURECHANGED: {
      const uint32_t id = GET_POINTERID_WPARAM(a);
      auto it = fingers.find(id);
      const bool lost = m == WM_POINTERCAPTURECHANGED;
      ScreenToClient(w, &p);
      const At at = in_view(p);
      if (m == WM_POINTERDOWN && it == fingers.end()) {
        SetFocus(g_window);
        uint32_t finger = kFirstTouch;
        const auto taken = [&](uint32_t n) {
          return g_fingers[n] || std::any_of(fingers.begin(), fingers.end(), [&](auto& f) { return f.second.first == n; });
        };
        for (uint32_t k = 0; k < kFingers && taken(finger); k++) finger = (finger + 1) % kFingers;
        it = fingers.emplace(id, std::pair<uint32_t, Finger>{finger, {}}).first;
        POINTER_INPUT_TYPE type = PT_POINTER;
        // (a finger means the screen is in use as one: iOS's own keyboard comes back)
        if (GetPointerType(id, &type) && type == PT_TOUCH) keyboard(false);
        it->second.second.down(finger, at);
        return 0;
      }
      if (it == fingers.end()) return 0;
      Finger& f = it->second.second;
      if (m == WM_POINTERUPDATE) {
        f.move(at);
        return 0;
      }
      if (lost) f.up(kCancel);
      else f.up(HIWORD(a) & POINTER_MESSAGE_FLAG_CANCELED ? kCancel : kUp, at);
      fingers.erase(it);
      return 0;
    }
    case WM_TIMER:
      if (a == kWheelTimer) wheel_on();
      if (a == kSwipeTimer) swipe_on();
      if (a == kHoldTimer) hold.time();
      return 0;
  }
  return DefWindowProcW(w, m, a, b);
}

constexpr UINT kKorean = 0x1000, kEnglish = 0x1010;  // in the window's menu

// ---- the icon in the taskbar's notification area, and its menu ------------------------------

struct { std::string distro, user, dir; } g_home;  // (window.h)
constexpr UINT kIcon = WM_APP + 3;                 // what it sends
std::atomic<bool> g_icon{false};

NOTIFYICONDATAW icon() {
  NOTIFYICONDATAW n = {};
  n.cbSize = sizeof n;
  n.hWnd = g_window;
  n.uID = 1;
  return n;
}
void add_icon() {
  NOTIFYICONDATAW n = icon();
  n.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP | NIF_SHOWTIP;
  n.uCallbackMessage = kIcon;
  n.hIcon = static_cast<HICON>(LoadImageW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(1), IMAGE_ICON,
                                          GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), LR_SHARED));
  wcscpy(n.szTip, L"iDows");
  // (no taskbar yet: it says when it is there, TaskbarCreated)
  if (!Shell_NotifyIconW(NIM_ADD, &n)) return;
  g_icon = true;
  n.uVersion = NOTIFYICON_VERSION_4;
  Shell_NotifyIconW(NIM_SETVERSION, &n);
}

void to_front() {
  if (IsIconic(g_window)) ShowWindow(g_window, SW_RESTORE);
  SetForegroundWindow(g_window);
}

// scripts/update.sh in a console window, which ends iOS itself, and only if there is something newer
void update() {
  keys_up();
  const wchar_t* ask = mac()
      ? say(L"iDows를 업데이트할까요?\n\n새 버전이 있으면 macOS를 끄고 설치합니다. 저장하지 않은 작업은 먼저 저장해 주세요. 앱과 데이터는 그대로 남습니다.",
            L"Update iDows?\n\nIf there is a newer version, macOS is ended and it is installed. Save your work first. Apps and data stay as they are.")
      : say(L"iDows를 업데이트할까요?\n\n새 버전이 있으면 iOS를 끄고 설치합니다. 앱과 데이터는 그대로 남습니다.",
            L"Update iDows?\n\nIf there is a newer version, iOS is ended and it is installed. Apps and data stay as they are.");
  if (MessageBoxW(g_window, ask, L"iDows", MB_OKCANCEL | MB_ICONQUESTION | MB_SETFOREGROUND) != IDOK) return;
  if (run_in_terminal(g_home.distro.c_str(), g_home.user.c_str(), g_home.dir.c_str(), "scripts/update.sh") != 0)
    MessageBoxW(g_window, say(L"업데이트를 시작하지 못했습니다.", L"The update could not be started."), L"iDows", MB_OK | MB_ICONERROR);
}

void icon_menu(POINT at) {
  enum : UINT { kOpen = 1, kUpdate, kEnd };
  static bool open = false;  // (the menu, or what was chosen in it and has a question on the screen)
  if (open) return;
  open = true;
  HMENU menu = CreatePopupMenu();
  AppendMenuW(menu, MF_STRING, kOpen, say(L"iDows 열기", L"Open iDows"));
  if (!g_home.distro.empty()) AppendMenuW(menu, MF_STRING, kUpdate, say(L"iDows 업데이트", L"Update iDows"));
  AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
  AppendMenuW(menu, MF_STRING, kEnd, mac() ? say(L"macOS 끄기", L"End macOS") : say(L"iOS 끄기", L"End iOS"));
  SetMenuDefaultItem(menu, kOpen, FALSE);
  SetForegroundWindow(g_window);  // (else a click elsewhere would not close it)
  const UINT side = GetSystemMetrics(SM_MENUDROPALIGNMENT) ? TPM_RIGHTALIGN : TPM_LEFTALIGN;
  const int chosen = TrackPopupMenuEx(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON | TPM_BOTTOMALIGN | side, at.x, at.y, g_window, nullptr);
  DestroyMenu(menu);
  if (chosen == kOpen) to_front();
  if (chosen == kUpdate) update();
  if (chosen == kEnd) SendMessageW(g_window, WM_CLOSE, 0, 0);
  open = false;
}

LRESULT CALLBACK window_proc(HWND w, UINT m, WPARAM a, LPARAM b) {
  static const UINT taskbar_created = RegisterWindowMessageW(L"TaskbarCreated");  // (Explorer started anew)
  if (m == taskbar_created) {
    add_icon();
    return 0;
  }
  switch (m) {
    case WM_SIZE:
      if (a != SIZE_MINIMIZED && g_view) lay_out();
      return 0;
    case WM_APP: {
      static bool wide = false;
      if (wide != mac() && !IsZoomed(w)) wide = mac(), shape();
      lay_out();
      return 0;
    }
    case WM_APP + 1: DestroyWindow(w); return 0;
    case WM_APP + 2:  // a new link, which knows of no keyboard
      g_keys.clear();
      g_keyboard = false;
      keyboard(true);
      return 0;
    case kIcon:
      if (LOWORD(b) == NIN_SELECT || LOWORD(b) == NIN_KEYSELECT || LOWORD(b) == WM_CONTEXTMENU)
        icon_menu({GET_X_LPARAM(a), GET_Y_LPARAM(a)});
      return 0;
    case WM_DPICHANGED: {
      const RECT& r = *reinterpret_cast<RECT*>(b);
      SetWindowPos(w, nullptr, r.left, r.top, r.right - r.left, r.bottom - r.top, SWP_NOZORDER | SWP_NOACTIVATE);
      return 0;
    }
    case WM_TIMER: say_status(); return 0;
    case WM_INITMENUPOPUP:
      if (HIWORD(b)) CheckMenuRadioItem(GetSystemMenu(w, FALSE), kKorean, kEnglish, korean() ? kKorean : kEnglish, MF_BYCOMMAND);
      break;
    case WM_SYSCOMMAND:
      if ((a & 0xfff0) != kKorean && (a & 0xfff0) != kEnglish) break;
      choose_language((a & 0xfff0) == kKorean);
      say_status();
      return 0;
    // Beside the picture: the view's, which gets a mouse's further ones itself (its capture)
    case WM_LBUTTONDOWN: {
      POINT p = {GET_X_LPARAM(b), GET_Y_LPARAM(b)};
      MapWindowPoints(w, g_view, &p, 1);
      if (!mac()) SendMessageW(g_view, m, a, MAKELPARAM(p.x, p.y));
      return 0;
    }
    case WM_POINTERDOWN:
    case WM_POINTERUPDATE:
    case WM_POINTERUP:
    case WM_POINTERCAPTURECHANGED:
      if (mac()) break;
      return SendMessageW(g_view, m, a, b);
    case WM_ERASEBKGND: return 1;
    case WM_PAINT: paint(); return 0;
    case WM_INPUT:
      pad_report(reinterpret_cast<HRAWINPUT>(b));
      if (g_wheel.down && g_wheel.pad && g_pad.down.size() < 2) {
        wheel_lift(kUp);
        g_gliding = true;
        g_wheel_time = GetTickCount64();
      }
      break;  // (Windows frees it)
    case WM_MOUSEWHEEL:
    case WM_MOUSEHWHEEL: {
      POINT p = {GET_X_LPARAM(b), GET_Y_LPARAM(b)};
      if (mac()) {
        const float turns = static_cast<float>(GET_WHEEL_DELTA_WPARAM(a)) / WHEEL_DELTA * 2;
        const float by[2] = {m == WM_MOUSEWHEEL ? turns : 0, m == WM_MOUSEHWHEEL ? -turns : 0};
        uint32_t bits[2];
        memcpy(bits, by, sizeof bits);
        put(tag("IDCR"), bits[0], bits[1]);
        return 0;
      }
      ScreenToClient(g_view, &p);
      const float turn = static_cast<float>(GET_WHEEL_DELTA_WPARAM(a)) / WHEEL_DELTA * 0.09f;
      const At at = in_view(p);
      if (!g_wheel.down && (at.x < 0 || at.x > 1 || at.y < 0 || at.y > 1)) return 0;
      wheel_turned(p, m == WM_MOUSEHWHEEL ? -turn : 0, m == WM_MOUSEWHEEL ? turn : 0);
      return 0;
    }
    case WM_KEYDOWN:
    case WM_KEYUP:
    case WM_SYSKEYDOWN:
    case WM_SYSKEYUP: {
      const bool down = m == WM_KEYDOWN || m == WM_SYSKEYDOWN, again = down && (b & 1 << 30);
      if (own_key(a, down, again)) return 0;
      if (m == WM_SYSKEYDOWN && a == VK_F4) break;  // Alt+F4 stays Windows'
      const uint32_t usage = usage_of(static_cast<uint32_t>(b >> 16) & 0x1ff);
      if (!usage || again) return 0;
      if (down) {
        if (!g_keyboard) {
          keyboard(true);
          if (!mac()) Sleep(150);  // (a key before iOS knows of the keyboard is lost)
        }
        g_keys.insert(usage);
        put(tag("IDKK"), 0, 7, usage, 1);
      } else if (g_keys.erase(usage)) {
        key_up(usage);
      }
      return 0;
    }
    case WM_KILLFOCUS: keys_up(); return 0;
    case WM_CLOSE: {
      keys_up();
      const int answer = MessageBoxW(w,
          mac() ? say(L"macOS를 끌까요?\n\n예: macOS를 끕니다.\n아니요: 창만 최소화하고 macOS는 켜 둡니다.",
                      L"End macOS?\n\nYes: ends it.\nNo: minimizes the window and leaves macOS on.")
                : say(L"iOS를 끌까요?\n\n예: iOS를 끕니다. 바탕 화면이나 시작 메뉴의 iDows로 다시 켤 수 있습니다.\n"
                      L"아니요: 창만 최소화하고 iOS는 켜 둡니다.",
                      L"End iOS?\n\nYes: ends it. iDows on the desktop or in the Start menu starts it again.\n"
                      L"No: minimizes the window and leaves iOS on."),
          L"iDows", MB_YESNOCANCEL | MB_ICONQUESTION | MB_DEFBUTTON1);
      if (answer == IDNO) ShowWindow(w, SW_MINIMIZE);
      if (answer != IDYES) return 0;
      ShowWindow(w, SW_HIDE);
      // The GPU's device is this program: with it gpu-host ends, and with that iOS (boot.sh watch).
      std::thread(end_device).detach();
      return 0;
    }
    case WM_DESTROY: PostQuitMessage(0); return 0;
  }
  return DefWindowProcW(w, m, a, b);
}

void window_main() {
  SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
  HINSTANCE self = GetModuleHandleW(nullptr);
  WNDCLASSEXW c = {};
  c.cbSize = sizeof c;
  c.hInstance = self;
  c.hCursor = LoadCursorW(nullptr, reinterpret_cast<LPCWSTR>(IDC_ARROW));
  c.hIcon = LoadIconW(self, MAKEINTRESOURCEW(1));  // (windows/iDows.rc)
  c.lpfnWndProc = window_proc;
  c.lpszClassName = L"iDows";
  RegisterClassExW(&c);
  c.lpfnWndProc = view_proc;
  c.lpszClassName = L"iDowsScreen";
  RegisterClassExW(&c);

  RECT work = {0, 0, 1280, 800};
  SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0);
  const DWORD style = WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN;
  g_window = CreateWindowExW(0, L"iDows", L"iDows", style, work.left, work.top, 400, 800, nullptr, nullptr, self, nullptr);
  if (!g_window) return;
  const BOOL dark = TRUE;
  DwmSetWindowAttribute(g_window, 20 /* DWMWA_USE_IMMERSIVE_DARK_MODE */, &dark, sizeof dark);
  backdrop();
  // A swipe over the edge of a full screen is iOS's, not Windows' (its notifications, its widgets)
  IPropertyStore* store = nullptr;
  if (SUCCEEDED(SHGetPropertyStoreForWindow(g_window, IID_PPV_ARGS(&store)))) {
    const PROPERTYKEY edges = {{0x32ce38b2, 0x2c9a, 0x41b1, {0x9b, 0xc5, 0xb3, 0x78, 0x43, 0x94, 0xaa, 0x44}}, 2};
    PROPVARIANT yes = {};
    yes.vt = VT_BOOL;
    yes.boolVal = VARIANT_TRUE;
    store->SetValue(edges, yes);  // System.EdgeGesture.DisableTouchWhenFullscreen
    store->Commit();
    store->Release();
  }
  HMENU menu = GetSystemMenu(g_window, FALSE);
  AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
  AppendMenuW(menu, MF_STRING, kKorean, L"한국어");
  AppendMenuW(menu, MF_STRING, kEnglish, L"English");
  g_view = CreateWindowExW(0, L"iDowsScreen", L"", WS_CHILD | WS_VISIBLE, 0, 0, 100, 100, g_window, nullptr, self, nullptr);
  // iOS makes Hangul and the like of the keys itself: no input method of Windows' gets ready for them first
  ImmAssociateContext(g_window, nullptr);
  const UINT dpi = GetDpiForWindow(g_window);

  // No rings or squares of Windows' where a finger or a pen is, and no wait to see whether it stays.
  const BOOL off = FALSE;
  const bool wine = GetProcAddress(GetModuleHandleA("ntdll.dll"), "wine_get_version");  // (it ends a program that asks)
  for (int kind = 1 /* touch's contacts */; !wine && kind <= 11 /* the last: press and tap */; kind++)
    SetWindowFeedbackSetting(g_view, static_cast<FEEDBACK_TYPE>(kind), 0, sizeof off, &off);
  // (what tpcshrd.h names MICROSOFT_TABLETPENSERVICE_PROPERTY: no press and hold, no pen's flicks)
  SetPropW(g_view, L"MicrosoftTabletPenServiceProperty", reinterpret_cast<HANDLE>(0x00000001 | 0x00000008 | 0x00000100 | 0x00010000));

  RAWINPUTDEVICE pad = {0x0d, 0x05, RIDEV_INPUTSINK, g_window};  // a precision touchpad's own reports
  RegisterRawInputDevices(&pad, 1, sizeof pad);

  // As high as nine tenths of the desktop, in the picture's shape.
  const int h = (work.bottom - work.top) * 9 / 10 - status_height();
  RECT r = {0, 0, MulDiv(h, 390, 844), h + status_height()};
  AdjustWindowRectExForDpi(&r, style, FALSE, 0, dpi);
  const int fw = r.right - r.left, fh = r.bottom - r.top;
  SetWindowPos(g_window, HWND_TOPMOST, work.left + (work.right - work.left - fw) / 2,
               work.top + std::max(0L, (work.bottom - work.top - fh) / 2), fw, fh, SWP_NOACTIVATE);
  SetWindowPos(g_window, HWND_NOTOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE);
  lay_out();
  say_status();
  ShowWindow(g_window, SW_SHOWNORMAL);
  SetForegroundWindow(g_window);
  add_icon();
  SetTimer(g_window, kStatusTimer, 1000, nullptr);
  std::thread(link_main).detach();
  for (MSG m; GetMessageW(&m, nullptr, 0, 0) > 0;) DispatchMessageW(&m);
}
}  // namespace

int show_running() {
  HWND w = FindWindowW(L"iDows", nullptr);
  if (!w) w = FindWindowW(L"#32770", L"iDows");  // (choose_system's, or a message)
  if (!w) return 1;
  if (IsIconic(w)) ShowWindowAsync(w, SW_RESTORE);
  SetForegroundWindow(w);
  return 0;
}

int show_error() {
  std::string text;
  char part[4096];
  for (size_t n; (n = fread(part, 1, sizeof part, stdin)) > 0;) text.append(part, n);
  // (what scripts/launch.sh cannot say in the app's language)
  const std::string mark = "@start\n";
  const bool start = text.rfind(mark, 0) == 0;
  if (start) text.erase(0, mark.size());
  std::wstring wide(text.size(), 0);  // (UTF-16 has no more units than UTF-8 bytes)
  wide.resize(MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), wide.data(),
                                  static_cast<int>(wide.size())));
  if (start) wide = std::wstring(say(L"시작하지 못했습니다.", L"It could not be started.")) + L"\n" + wide;
  MessageBoxW(nullptr, wide.c_str(), L"iDows", MB_OK | MB_ICONERROR | MB_SETFOREGROUND);
  return 0;
}

int choose_system(bool mac_installed, const char* update) {
  enum { kIos = 10, kMac = 11, kInstallMac = 12, kUpdate = 13 };  // (scripts/launch.sh reads them)
  SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
  using Show = HRESULT(WINAPI*)(const TASKDIALOGCONFIG*, int*, int*, BOOL*);
  const auto show = reinterpret_cast<Show>(
      reinterpret_cast<void*>(GetProcAddress(LoadLibraryW(L"comctl32.dll"), "TaskDialogIndirect")));
  if (!show) return kIos;

  const std::wstring update_words = std::wstring(say(L"새 버전으로 업데이트\n", L"Update iDows\n")) +
      std::wstring(update, update + strlen(update)) +  // (a tag of this project's: ASCII)
      say(L" 버전이 나왔습니다. 설치된 앱과 데이터는 그대로 남습니다.", L" is out. Apps and data stay as they are.");
  std::vector<TASKDIALOG_BUTTON> buttons = {{kIos, L"iOS"}};
  if (mac_installed) buttons.push_back({kMac, L"macOS"});
  else buttons.push_back({kInstallMac, say(L"macOS 설치\n14 GB를 내려받고, 디스크 여유 공간이 48 GB 필요합니다.",
                                           L"Install macOS\nDownloads 14 GB, and needs 48 GB of free disk.")});
  if (*update) buttons.push_back({kUpdate, update_words.c_str()});

  DWORD last = kIos, size = sizeof last;
  RegGetValueW(HKEY_CURRENT_USER, kSettings, L"System", RRF_RT_REG_DWORD, nullptr, &last, &size);
  TASKDIALOGCONFIG c = {};
  c.cbSize = sizeof c;
  c.hInstance = GetModuleHandleW(nullptr);
  c.dwFlags = TDF_USE_COMMAND_LINKS | TDF_ALLOW_DIALOG_CANCELLATION;
  c.dwCommonButtons = TDCBF_CANCEL_BUTTON;
  c.pszWindowTitle = L"iDows";
  c.pszMainIcon = MAKEINTRESOURCEW(1);  // (windows/iDows.rc)
  c.pszMainInstruction = say(L"무엇을 켤까요?", L"What would you like to start?");
  c.cButtons = static_cast<UINT>(buttons.size());
  c.pButtons = buttons.data();
  c.nDefaultButton = last == kMac && mac_installed ? kMac : kIos;
  c.pfCallback = [](HWND w, UINT what, WPARAM, LPARAM, LONG_PTR) -> HRESULT {
    if (what == TDN_CREATED) SetForegroundWindow(w);
    return S_OK;
  };
  int chosen = 0;
  if (FAILED(show(&c, &chosen, nullptr, nullptr))) return kIos;
  if (chosen == kIos || chosen == kMac) {
    const DWORD kept = static_cast<DWORD>(chosen);
    RegSetKeyValueW(HKEY_CURRENT_USER, kSettings, L"System", REG_DWORD, &kept, sizeof kept);
  }
  return chosen >= kIos ? chosen : 0;
}

int run_in_terminal(const char* distro, const char* user, const char* dir, const char* command) {
  const auto wide = [](const char* text) {
    std::wstring w(strlen(text), 0);
    w.resize(MultiByteToWideChar(CP_UTF8, 0, text, static_cast<int>(strlen(text)), w.data(), static_cast<int>(w.size())));
    return w;
  };
  // (wsl.exe takes the quotes around a distribution's name for a part of it)
  std::wstring line = L"cmd.exe /c wsl.exe -d " + wide(distro) + L" -u " + wide(user) + L" --cd \"" + wide(dir) +
      L"\" -e bash -lc \"" + wide(command) + L"\" && (echo. & echo " +
      say(L"끝났습니다. iDows가 꺼져 있으면 다시 실행해 주세요.", L"Done. Start iDows again if it has ended.") + L" & pause) || (echo. & echo " +
      say(L"끝내지 못했습니다. 위의 내용을 확인해 주세요.", L"It was not finished: see above.") + L" & pause)";
  STARTUPINFOW start = {};
  start.cb = sizeof start;
  PROCESS_INFORMATION made = {};
  wchar_t windows[MAX_PATH];
  GetWindowsDirectoryW(windows, MAX_PATH);  // (cmd.exe takes no \\wsl.localhost for its folder)
  return CreateProcessW(nullptr, line.data(), nullptr, nullptr, FALSE, CREATE_NEW_CONSOLE, nullptr, windows, &start, &made) ? 0 : 1;
}

void remove_icon() {
  if (!g_icon.exchange(false)) return;
  NOTIFYICONDATAW n = icon();
  Shell_NotifyIconW(NIM_DELETE, &n);
}

void show_window(const void* ram, uint64_t ram_length, int port, const Home& home) {
  g_ram = static_cast<const uint8_t*>(ram);
  g_ram_length = ram_length;
  g_port = port;
  g_home = {home.distro, home.user, home.dir};
  std::thread(window_main).detach();
}
