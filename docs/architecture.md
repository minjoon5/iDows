# Architecture & Layout

How `ikernel` and the firmware preparation work. Much of it was written when
the host was an Android phone: where a section speaks of a phone or its app, that part is not here.

## Core design

- **`ikernel` plays XNU.** `ikernel` (`kernel/`, static C++20 x86-64 Linux binary) maps the
  firmware's dyld shared cache, `dyld`, and the target Mach-O executable, then enters guest
  code. Every `svc #0x80` the guest executes is answered by `ikernel`: BSD system calls, Mach
  traps, Mach IPC (ports, rights, messages, port sets, MIG requests to kernel objects),
  `kqueue`/`kevent`, the pthread workqueue, and IOKit.
- **The guest's arm64 code is translated** by dynarmic (`third_party/dynarmic/` holds the change
  to it, `scripts/build-dynarmic.sh` builds it). `kernel/cpu.cpp` runs each guest thread, a host
  thread, in it. Guest memory is the process's own at the same addresses, so
  translated code reads and writes it directly. The translator stops for a system call, a fault,
  an instruction it does not know and a kick (`cpu::kick`: a signal, `thread_suspend`, the end
  of the process); the thread's registers are then in `ThreadHost::fast_uc`, `ikernel` does its
  work as ordinary code, outside any signal handler, and the translator goes on from there.
- **A fault is exact.** Translated code that faults on a guest address runs into the host's
  `SIGSEGV` handler, which first makes ready what the guest's access may have (a copy on write,
  another process's memory) and otherwise has the access done again in a way that reports it, so
  that the guest's signal carries the instruction's address and the registers as they were.
- **Translated code is shared.** A process's threads have one translation of each block. What is
  code of the shared cache is translated once for all processes, whichever needs it first
  (`cpu::share`), in memory that every process has at the same address; a process that writes to
  its own copy of a page of the cache leaves this for translations of its own (`cpu::changes`).
  Without it a hundred processes with a thousand threads need more than 13 GB for translations.
  Once the memory for them is full (3 million blocks were too few) every process translates for
  itself, which is seen as an iOS that is slow everywhere.
- **Translations outlive the boot** with `--translations FILE` (`cpu::keep_translations`): a
  process beside iOS writes the shared ones to it while iOS runs, and the next boot reads them if
  the program, the processor and the shared cache's files are the same. A file that is damaged is
  not used.
- **Translated code is dropped** (`cpu::invalidate`) where its memory is unmapped, loses
  `PROT_EXEC`, is replaced or is written by `ikernel`, and by the guest's own `ic ivau`.
- **What the guest's processor can do** is one table, `kernel/guest_hwcap.h`: what the commpage
  and `hw.optional` answer. What dynarmic lacks and iOS uses, half-precision
  arithmetic most of all, is done by functions that translated code calls (`kernel/simd.cpp`,
  which `spikes/jit/run.sh check` compares with QEMU). Pointer authentication signs and checks nothing: signed pointers are
  plain pointers.
- **Each iOS process is a Linux process**, created by `fork`. The kernel state shared across
  processes (ports, messages, the process table, IOSurfaces, memory entries) lives in a
  single shared memory arena.
- **Mach fileports** keep the original open file description, including its access
  mode and offset. Regular files stay queued as `SCM_RIGHTS` until the last send
  right goes away. Each `fileport_makefd` peeks a new descriptor. Discarding the
  message leaves the guest's POSIX record locks intact. The first eight queues
  are inherited across forks. Additional queues and other descriptors such as
  sockets use `pidfd_getfd` where available, or a Unix socket relay on older hosts.
  When another task drops the last right, the owner's IPC watcher releases its
  private descriptor even if the owner never uses a kqueue.
- **One-time shared cache preparation (`fwprep cache`).** Ahead of boots, the dyld shared
  cache is rebased at slide 0 and patched where the firmware needs hardware that is not there.
- **Hardware is described, not emulated.** The IOKit registry is generated from the phone's
  own device tree (`fwprep registry`). Without GPU acceleration, the display is a
  framebuffer service that Core Animation's software renderer draws into; touch, buttons,
  the ring/silent switch, the phone's accelerometer, gyroscope, magnetometer and light sensor, and the
  device motion and device orientation its motion coprocessor would report are HID event
  services. With GPU acceleration, Metal runs over Vulkan on the phone's GPU
  ([gpu/README.md](../gpu/README.md)). Speaker output is handled by iDows's own driver
  inside iOS (`guest/audio`), loaded by iOS's audio server as a third-party plugin.

## Firmware preparation (`tools/fwprep`)

`tools/fwprep` (Go, with cgo for LZFSE and zlib) is the single implementation of every firmware
preparation step (`build/host/fwprep`):

1. **Firmware download (`docker/fetch-firmware.py`).** Downloads the IPSW members it needs (the device tree, the System volume, the OS cryptex
   and the small App cryptex — ~11 GB) from Apple's CDN via HTTP byte ranges, resumable and verified against
   the ZIP's CRCs, into `files/firmware/` (or reads them directly from a local IPSW on the
   phone). For the Apple TV, which has no IPSW, it downloads the whole OTA update
  .
2. **Unpacking (`fwprep install`).** Reads the APFS images directly out of the AEA archives
   (using the key from the URL Apple embeds in them) and unpacks the System volume and OS
   cryptex into the root directory, and the App cryptex (Safari's settings pane and its
   daemons) where `System/Cryptexes/App` points. The AEA reader passes authenticated plaintext buffers
   directly to its cache. It recycles an evicted buffer only after the last reader has
   finished copying from it. The APFS reader keeps parsed nodes with their validated
   blocks and inflates complete zlib chunks directly into the worker's output buffer.
   One walker creates parent directories. Workers create
   empty directories and unpack files, writing each inode once before linking or copying
   its other names. The install skips the dyld symbols, atlas and maps that cache
   preparation would delete. The standalone `fwprep extract` keeps them.
3. **Shared cache (`fwprep cache`).** During installation, each worker rebases a subcache
   at slide 0 and rewrites thread-pointer accesses and ISA compatibility instructions
   (`-ldar`, `-nopauth`, `-nolse2`) as soon as it finishes writing that file. This avoids reading
   several GB back from storage. The cache step then uses the main file's UUID to select
   and apply the patches defined in `tools/fwprep/cache.go`. The standalone `fwprep cache`
   still does all of this on an extracted directory. Thread-pointer reads rewritten to `x18` hold because
   `ikernel` keeps the thread pointer there too. Incremental cache patches leave existing
   indexes intact.
4. **IOKit registry (`fwprep registry`).** Compiles the device tree into
   `System/Library/Caches/idows/registry.bin`. The app refreshes older registries at boot.
   For local IPSW installs without a retained tree, fwprep updates the battery and motion
   sensor services in the existing registry and leaves the Data volume in place.
5. **Data volume (`fwprep data`).** Creates what a restore leaves on an iPhone: Data volume
   directories, persona manifest, finished Setup Assistant state, missing-hardware daemons
   disabled, lock screen switched off (`SBDontLockEver` as a managed preference; keep it
   with `-lockscreen` / `IDOWS_LOCKSCREEN=1`, or at boot prep from the app's Lock Screen
   setting via `fwprep job -lockscreen`, which also presses the guest side button on
   leaving/returning; there is no guest passcode, so it is not protection), and the
   sparse APFS disk image formatted by
   the firmware's own `newfs_apfs` (what `/dev/disk0s1` reads as for boot-time `fsck`; the
   files themselves live in the root directory).
6. **Launchd jobs (`fwprep job`).** Registers iDows's own guest daemons into the firmware's
   `launchd` job cache (`/System/Library/xpc/launchd.plist`).

`fwprep install` reports each completed step's elapsed time on stderr. These timings appear
in the CI install log and in the app's `fwprep.log`. Download and first boot are separate.

### A second device: Apple Watch (experimental)

`fwprep install -device Watch7,1` makes a root out of watchOS 27.2 (24S118) for an Apple
Watch Series 9 the same way. What differs is the firmware's, and fwprep and ikernel take it
from the firmware, not from a switch:

- **No OS cryptex.** The shared cache is on the System volume; `ikernel` looks for it in
  the cryptex first and then there. The code patches are chosen by the cache's UUID.
- **Identity.** `fwprep registry` writes `System/Library/Caches/idows/identity` (model,
  board, system version, panel) beside the registry for a root that is not the phone's;
  `ikernel` answers `sysctl` and sizes the framebuffer from it, and is the phone without it.
  The panel's shape reaches the app too: the GPU's host draws the guest's panel size
  (`Gpu.java` passes the identity's `panel_width`/`panel_height` as `--mode`), and
  `PanelView` lays the panel out by the size the display link's pictures carry
  (`DisplayLink.frameSize`), which is that mode's: under hardware rendering the pictures go
  to the layer, not through the link's frames, so the view's bitmap never sees them. A
  watch's case keeps its own geometry (`WatchCase`), so its layout ignores the host's size.
- **No personas.** A watch's `launchd` spawns nothing into a persona; a process without one
  is in the system persona there.
- **Carousel, not SpringBoard**, is kept in the job cache; setup (pairing with a phone) is
  skipped with the firmware's own `ForceNoBuddy`.

The watch's faces need Metal (without a device NanoTimeKit shows a fallback face): the watch
draws through the GPU's host as the phone does, where the host takes the phone's GPU, with the
Metal bundle linked once more for watchOS (`scripts/build-gpu.sh`, `gpu/bundle/compat/watch`);
on the CPU elsewhere. It is told it runs on its battery (a watch that charges shows Nightstand
mode when left alone) unless Settings says it is on its charger.

In the app, `Device` names the devices; the watch's root, firmware and logs are under
`files/watch/`, the phone's where they always were, and the settings switch between them
(a switch stops the running systems). With both installed, the iPhone's guest quick
actions also open a companion watch. This private Android task runs in the same package's
`:watch` process, so its kernel handle, panel, audio and foreground service are independent.
It reads the saved phone selection without changing it. A file lock serializes companion
startup with device changes, and cleanup of a companion is restricted to native children
in the watch's working directories. Its display has a separate abstract socket on both
the direct GPU path and the relay used to reconnect.

The companion can enter Android picture-in-picture. Android handles placement and
expansion. A private receiver forwards the PiP Crown action only to a visible pinned
watch. In the expanded view, controls and optional performance stats occupy separate
rows above the watch.

The remote reads the peer's live display power and sends Home or Digital Crown through
its private panel link. Each command opens one UID-checked Unix socket. The client
reads the initial power record, sends key down and up, then requests a clock sample
(IDTS). The same input loop reads all three requests in order. Only the sample reply
on that connection confirms panel receipt. Power changes are observed separately,
including wake after the reply. Receipt cannot establish that a guest app acted on
the key. If the reply is lost, the remote asks the user to check the other device
and requires a fresh status check before retrying. Automatically replaying a Crown press could undo it.

Separately, standalone watch setup can leave MobileTimer waiting for a phone
restore that never starts. On Watch7,1 (24S118) this blocked Timers even after
Carousel started. For a watch with ForceNoBuddy and SetupDone, fwprep initializes
local restore progress to complete only when the pairedsync domain is absent.
This can expose the first-use navigation tutorial and creates no phone pairing.
While a watch panel is visible, WatchTimerWake observes changes to mobiletimerd's
preferences. The fwprep watch-timer reader returns the latest trigger time only
if there is a matching undismissed timer. A new trigger can wake a sleeping
guest via HID System Wake Up. It does not wake Android or press the Crown.
The preferences write may lag expiry by several seconds.

When watchOS is installed, GuestFiles passes `-watch-companion` to
`fwprep job` at iPhone boot. This restores the phone's wcd Mach services
on demand. The watch already has its own wcd job. Activating a native
WatchConnectivity session on the phone can succeed with no paired device.
The clock relay runs independently of these services.

Both guests can also use the host's loopback network, which other
Android applications share. Apple pairing, WatchConnectivity message
delivery, account sync and health data transfer remain unsupported.

The watch's panel is drawn a whole number of times its
own pixels inside a case (`WatchCase`), whose Digital Crown turns under a finger: the panel
link's `IDCR` message, which ikernel hands on as a scroll event.

### A third device: iPad (experimental)

`fwprep install -device iPad14,1` makes a root out of iPadOS 27.2.1 (24B156) for an iPad mini
(6th generation, Wi-Fi). It is the phone's chip and the phone's build, so nearly all of it is
the phone's path: an OS cryptex, personas, SpringBoard, the phone's daemons and guest files,
and the phone's code patches (chosen by the cache's UUID; the functions are the same ones).
`identity::ios()` is what `ikernel` asks where a phone and an iPad agree. What differs:

- **Identity and registry.** The identity file names the iPad and its 1488×2266 panel at
  326 ppi; `chosen` has the phone's fuse state and `display-scale` 2.
- **A backlight driver.** The iPad's panel is an LCD. BrightnessControl and CoreBrightness
  (in `backboardd`) build the display's brightness modules, and with them libEDR's server,
  only for a service matching `backlight-control`; without it Core Animation waits on that
  server at every change of the display's state and SpringBoard's backlight watchdog ends
  SpringBoard every 100 seconds. `fwprep registry` adds an `AppleARMBacklight` under the
  tree's `backlight` node where the node has an LCD's current table, with the brightness
  range and calibration from the tree's own product values. The phone publishes the same
  virtual control on its OLED panel so CoreBrightness can track the slider. The last word
  of IDPW carries its 16.16 position plus one (zero means unavailable). Guest IOKit
  `set_properties` runs in forked children, so the published value lives in shm; the
  process that serves the panel link copies it for IDPW. An opt-in setting applies it to
  the app's window only, leaving Android system brightness alone.

From the shell, boot an iPad's root with `ikernel` itself, as the app does:

```sh
adb shell "cd /data/local/tmp/idows && ./ikernel --root root --guest-env CA_DISABLE_ASYNCHRONOUS=1 /sbin/launchd"
```

`scripts/boot.sh` is the phone's and is not for an iPad's root: it puts the phone's device
tree and the registry made from it into the root, which takes the iPad's own (and its
backlight driver) away.

In the app it is a third `Device` (`files/pad/`), drawn as the phone is, without a case.
Its panel is larger than a phone's screen shows well, so two fingers on it make the picture
larger and move it (`PanelView`: the view's rectangle grows, iPadOS's panel keeps its size and
a touch lands where the finger is on the picture); the button in the corner gives the two
fingers back to iPadOS for its own pinches.

## Hardware rendering

On devices with a supported Vulkan driver, Metal commands go through
[reims-vgpu](https://github.com/steelbrain/reims-vgpu) and `metal2vulkan` to Vulkan,
presenting each swap's surface via `AHardwareBuffer` straight to the app's layer with no
copy, at the screen's refresh rate. When the APK is built after `scripts/gpu-sources.sh` and
`scripts/build-gpu.sh`, the app carries `libgpuhost.so`, `libreims_vgpu.so`,
`libreims_vgpu_compile.so`, and `reims-graphics.bundle` and starts `gpu-host` automatically
(`Gpu.java`). Where the host does not start, the app boots iOS on the CPU only if the user
chose CPU rendering in the setup guide (`Gpu.cpuAllowed`).

See [gpu/README.md](../gpu/README.md) for the GPU architecture, build and patches.

## Guest networking

Darwin interface ioctls, routing sysctls and IOKit expose an Ethernet interface `en0`
at the same index (4) as NECP. `kernel/bsd_if.cpp` selects the source address with a
UDP connect which sends no traffic. The panel writes the default network's IPv4
addresses, masks, gateways and default route presence to `network-v4` beside the root.
If the active source is absent (for example on a stacked 464XLAT link), the kernel
queries Linux for that address and its route. A directly connected default route
identifies the link itself and has no IPv4 gateway.

In a shared log archive, `device.txt` reports the saved IPv4 default route as
`direct`, `via gateway` or `none` without including addresses. An empty snapshot
has no IPv4 records. Check the timestamp of `network-v4` in the file listing.
The snapshot can outlive the panel and does not establish Internet reachability.

Guest networking (`kernel/bsd_net.cpp`, `guest/dns/idows-dns.c`) uses Android sockets and
the app's network access:

- Outbound access is enabled by default for every guest app and background service,
  including daemons started before an app is opened.
- An NECP descriptor is readable while any client has an unread path result.
  The process's epoll thread watches the panel's atomic replacement of `network-v4`
  through inotify and checks the effective IPv4 route again, even while clients are
  waiting. Its timer thread also checks every three seconds while clients exist,
  as the file can outlive the panel. A change of the route (its availability or
  the source address it selects) makes all their results unread again. Duplicates surviving a fork share the client and
  flow tables with the parent, along with the descriptor's readiness.
- The process that adds an NECP client may hand it to another by its id, as `airplayd` hands
  the screen's stream to `avconferenced`: the parameters are kept in a table shared by all
  processes (`necp-offers`) until one claims the client or its creator removes it. The
  creator's descriptor loses the claimed client, and the readiness of its unread result, at
  its next call on that descriptor or within three seconds; on XNU it does at once.
- A control message that Linux has no counterpart for does not fail a UDP send, as on XNU: the
  datagram goes without it. `Network.framework` sets `SO_TRAFFIC_CLASS` this way on each
  packet of a video stream.
- A socket's low-water marks (`SO_SNDLOWAT`, `SO_RCVLOWAT`) are kept as XNU keeps them, at
  most the buffer's size. Linux refuses to set the send mark, which `Network.framework` sets to
  a datagram's size when the datagram would block, before it waits to send it again.
- The optional `idows-dns` daemon uses Android's resolver for IPv4 lookups. It answers
  `Network.framework` on `com.apple.dnssd.service`. For libc's `getaddrinfo`, it answers
  `mDNSResponder` on the guest's private UDP port `127.0.0.1:53`. It starts at boot so a
  libc lookup can be the first request. If the private UDP listener fails to start,
  the daemon retries it every 10 seconds while continuing to serve DNS-SD over XPC.
- Once that socket is listening, the daemon publishes `en0`'s IPv4 and DNS service keys
  in configd's store. On iOS it also publishes the real en0 service's enabled proxy
  settings from `preferences.plist` to `State:/Network/Global/Proxies` for CFNetwork.
  When the user clears the proxy, `fwprep` mirrors the disabled dictionary to the
  synthetic service and `idows-dns` removes the global key. A failed read or invalid
  service order leaves the previous value in place. The daemon's entitlement allows
  writes to all three keys. With a gateway, configd can select the primary service. On a
  direct route, the daemon publishes a supplemental resolver matching the root domain. It
  checks the link, IPv4, DNS and proxy keys every 10 seconds, including after a configd
  restart. Proxy publication is independent of IPv4/DNS publication. The macOS daemon
  leaves proxy management to macOS.
- Listening sockets accept connections from the device itself only (loopback), so firmware
  services that bind every interface (`lockdownd`, remote pairing) are not exposed on the
  Android device's network.
- A UDP socket bound to `127.0.0.1` at a port below 1024 (which Android does not let an app
  bind) is a local datagram socket in the boot's shared memory directory (`udp<port>`, beside
  the root or under `--scratch`), so other apps on the phone cannot reach it, as nothing
  outside an iPhone reaches its `127.0.0.1`. A UDP socket that sends or connects to such a
  port becomes one too, even before the port has a server (a datagram for a port with no
  server is dropped); the guest sees `127.0.0.1` addresses on both ends. Other loopback
  addresses and ports stay the host's. Such a socket cannot reach the network outside, and
  only its socket-level options apply. Run `IDOWS_TARGET=app scripts/test-guest.sh loopdgram`
  on Android. Some devices deny the adb shell user filesystem socket binds.
- WebKit Networking falls back to TCP for HTTPS: IPv4 UDP port 443 attempts via `connectx`
  return `ENETUNREACH` because QUIC path migration requires NECP flow registrations not yet
  implemented in `ikernel`.

In launcher Settings for an iPhone or iPad, **Network diagnostics** first shows
Android's validation and VPN state. Only **Run check** asks the running guest's
`idows-installd` to check IPv4 on `en0`, resolve `example.com.` with libc and
send a single HTTPS HEAD to `https://example.com/` even if libc returns no address.
URLSession can resolve independently. A lookup taking ten seconds or more still
ends the check before HTTPS. The session uses no cookies,
credentials or cache and declines redirects. The site can see the public source IP.
The guest writes one status byte per stage to a fresh private file beside the
root through `/dev/idows-network-report`. The report contains no addresses.
An absent helper or a missing report leaves the guest status unknown.

To check DNS on a booted test system, build `tests/guest/dnslookup.c` with
`scripts/build-guest.sh`. Stage `build/guest/dnslookup` under `/usr/local/bin` and use
a one-boot launchd job like the one in `scripts/test-audio.sh`, with arguments
`/usr/local/bin/dnslookup example.com. 20`. The last argument delays the test by
20 seconds for configd. With network access it should print an IPv4 address and
`done`. It calls libc first, then checks the local DNS server's empty AAAA answer
and malformed names. A standalone guest does not run the system daemons.

## Host links (panel & audio)

- **Panel link (`kernel/hostlink.h`).** Served by the guest process owning the framebuffer
  (`backboardd`). The app's system serves it on a Unix socket in the app's private
  directory (`--panel-socket`, `files/panel.sock` for the phone), which only the app's own
  processes can reach, and checks each client's user (`SO_PEERCRED`). A system booted from
  the shell serves it on `127.0.0.1:27042` (`--panel-port`) for `tools/panel.py`; the app
  passes `--panel-port 0`, as a TCP port on the loopback interface is open to every program
  on the phone (#1521) and may be taken by another (#114). Frames (when the picture
  changes, at most 60 FPS on the CPU path, bounded by the configured display refresh rate),
  panel power state and the motion sensors' rates
  go out; touches, button events and sensor samples come in. Serves multiple clients
  simultaneously.
- **Audio link.** A second socket: `--audio-socket` (`files/audio.sock`), or TCP on the
  port after the panel's (`127.0.0.1:27043`). The driver in iOS's audio server
  (`guest/audio/idows_audio.c`: an `AudioServerPlugIn` exposing an output device named
  `Speaker`, matching the firmware's built-in speaker routing) writes each mixed cycle to
  `/dev/idows-audio` (a synthetic device exposed by `ikernel`), which streams stereo 48 kHz
  PCM (Float32 on iPhone, signed 16-bit on iPad and Mac) to connected clients only while
  audio is playing. Everything above the driver
  (sessions, routing, volume, mixing) is unmodified iOS.

## Repository layout

| Path | What |
| --- | --- |
| `kernel/` | `ikernel` (C++20, static, x86-64 Linux) |
| `kernel/cpu.cpp` | the guest's processor: the translator, faults and kicks in translated code, sharing and dropping translations |
| `kernel/entry.S`, `signals.cpp` | guest memory accesses of `ikernel`'s own that may fault; host signals and the guest's, exceptions; where a suspended thread, or a whole process `pid_suspend` holds, stands still |
| `kernel/loader.cpp`, `commpage.cpp` | shared cache, `dyld`, executable, initial stack, commpages |
| `kernel/trap.cpp`, `bsd*.cpp`, `mach.cpp` | trap dispatch; BSD calls, `sysctl`, `proc_info`; Mach traps |
| `kernel/ipc.cpp`, `mig.cpp` | ports, rights, messages, port sets, timers; MIG routines of kernel objects |
| `kernel/fileport.cpp`, `pidfd.h` | file descriptor transfer through Mach ports |
| `kernel/fsevents.cpp` | `/dev/fsevents`: the watchers fseventsd reads directory changes from, and their queues |
| `kernel/threads.cpp`, `kevent.cpp` | pthreads, the workqueue, semaphores; `kqueue`, `kevent`, workloops |
| `kernel/proc.cpp`, `shm.cpp`, `vm.cpp`, `memobj.cpp` | processes; the shared arena and its locks; the guest address space; memory entries |
| `kernel/iokit.cpp`, `iosurface.cpp`, `hostlink.cpp` | IOKit registry and user clients (framebuffer, HID, keybag); IOSurface; the panel link and the audio link |
| `kernel/routines.cpp` | `memmove`, `memset` and `bzero` of the cache's libsystem_platform, found by name and done by the host's code (`idows_guest_move`, `idows_guest_fill` in `entry.S`); where an address faults, the guest's own code runs instead |
| `kernel/simd.cpp`, `codesign.cpp`, `gpu.cpp` | instructions the translator lacks; code-signing stubs; GPU IOKit transport |
| `third_party/dynarmic/` | the change to dynarmic, kept with `scripts/build-dynarmic.sh save` |
| `kernel/gen/` | trap and MIG routine names, generated from XNU's tables (`tools/gen_*_names.py`) |
| `fw/` | `isa_census.py` (which instructions the firmware's cache uses) |
| `tools/fwprep/` | firmware preparation (Go), AEA/APFS extraction, shared cache (`cache.go`), IOKit registry (`registry.go`), Data volume (`data.go`), launchd job cache (`launchd.go`); built by `scripts/build-fwprep.sh` |
| `tools/` | `panel.py` (panel and audio link client), `gen_mig_names.py`, `gen_trap_names.py` |
| `guest/audio/` | speaker and actuator driver loaded by iOS's audio server (built with the iOS SDK, `arm64e`) |
| `guest/dns/` | IPv4 DNS bridge (`scripts/build-dns.sh`) |
| `guest/gamepad/` | GameController HID feedback plugin (haptics, lights, sensors) (`scripts/build-gamepad.sh`) |
| `guest/installer/` | IPA installer daemon inside iOS (`scripts/build-installer.sh`) |
| `guest/maps/` | Maps widget snapshot adapter: MapKit draws in-process so Home Screen widgets are not a black surface (`scripts/build-installer.sh`) |
| `gpu/` | hardware rendering: `gpu-host`, patches to `reims-vgpu` and `metal2vulkan`, Metal bundle compat stubs ([gpu/README.md](../gpu/README.md)) |
| `scripts/` | build, run, test, and symbolication scripts; `device.sh` says where the firmware is |
| `tests/guest/` | self-checking test programs that run as iOS processes (built with the iOS SDK, `arm64e`) |
| `tests/bare/` | arm64 code of our own on a root with nothing of Apple's (`scripts/test-bare.sh`) |
| `tests/host/` | tests of `ikernel`'s own parts (`scripts/test-host.sh`) |
| `docs/` | developer documentation |
| `spikes/jit/` | what translating costs, measured |
| `work/` *(ignored)* | firmware, root file system, prepared cache; under `work/src`, Apple's open sources for reference (`kernel/gen/` was made from [xnu](https://github.com/apple-oss-distributions/xnu) at `xnu-12377.1.9`) and `reims-vgpu`/`metal2vulkan` working copies |
| `build/` *(ignored)* | all build outputs |
