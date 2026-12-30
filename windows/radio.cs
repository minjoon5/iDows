// SPDX-License-Identifier: GPL-3.0-or-later

// The PC's Wi-Fi and Bluetooth for iOS: what only Windows can ask of them. scripts/radio.py starts
// it from WSL, builds it before that with the C# compiler that Windows has (so C# 5), and speaks
// iOS's side. Lines of words on both pipes; bytes are in hexadecimal, "-" is none.
//
//   out  wifi POWERED ASSOCIATED RSSI MHZ MBPS SECURITY BSSID SSID     at the start and when it changes
//        ap RSSI MHZ CAPABILITY SECURITY BSSID SSID ELEMENTS ... scanned SEQUENCE
//        bluetooth 0|1
//        le ADDRESS RANDOM CONNECTABLE RSSI DATA         an advertisement
//        classic ADDRESS CLASS RSSI NAME                 a device in range
//        service N UUID / characteristic N PROPERTIES UUID / descriptor N UUID ... ready    of a link L,
//        value|wrote N STATUS [DATA], notify N DATA, closed                                 `gatt L` first
//   in   scan SEQUENCE; le 0|1; classic 0|1; gatt L open ADDRESS RANDOM; gatt L read N;
//        gatt L write N RESPONSE DATA; gatt L subscribe N 0|1|2; gatt L close
//
// SECURITY is kernel/wifi.h's. N counts what was listed, from 0; STATUS is ATT's error, 0 for none.
// It ends with its input.
using System;
using System.Collections.Generic;
using System.Globalization;
using System.IO;
using System.Linq;
using System.Runtime.InteropServices;
using System.Text;
using System.Threading;
using System.Threading.Tasks;
using Windows.Devices.Bluetooth;
using Windows.Devices.Bluetooth.Advertisement;
using Windows.Devices.Bluetooth.GenericAttributeProfile;
using Windows.Devices.Enumeration;
using Windows.Devices.Radios;
using Windows.Foundation;
using Windows.Networking.Connectivity;
using Windows.Storage.Streams;

static class Out {
    static readonly StreamWriter pipe = new StreamWriter(Console.OpenStandardOutput(), new UTF8Encoding(false));
    public static void Line(params object[] words) {
        lock (pipe) {
            try {
                pipe.Write(string.Join(" ", words.Select(w => Convert.ToString(w, CultureInfo.InvariantCulture))) + "\n");
                pipe.Flush();
            } catch (IOException) { Environment.Exit(0); }
        }
    }
    public static string Hex(byte[] b) { return b == null || b.Length == 0 ? "-" : BitConverter.ToString(b).Replace("-", ""); }
    public static byte[] Bytes(string hex) {
        if (hex == "-") return new byte[0];
        var b = new byte[hex.Length / 2];
        for (int i = 0; i < b.Length; i++) b[i] = Convert.ToByte(hex.Substring(i * 2, 2), 16);
        return b;
    }
    // A name of at most `most` bytes, whole letters
    public static byte[] Name(string s, int most) {
        s = s ?? "";
        while (Encoding.UTF8.GetByteCount(s) > most) s = s.Substring(0, s.Length - 1);
        return Encoding.UTF8.GetBytes(s);
    }
    public static void Problem(string what, Exception e) {
        var a = e as AggregateException;
        if (a != null) e = a.Flatten().InnerException ?? e;
        Console.Error.WriteLine("radio: " + what + ": " + e.GetType().Name + " " + e.HResult.ToString("x"));
    }
}

// ---- Wi-Fi: wlanapi.h's calls and layouts --------------------------------------------------------

static class Wifi {
    [DllImport("wlanapi.dll")] static extern uint WlanOpenHandle(uint version, IntPtr none, out uint got, out IntPtr handle);
    [DllImport("wlanapi.dll")] static extern uint WlanEnumInterfaces(IntPtr handle, IntPtr none, out IntPtr list);
    [DllImport("wlanapi.dll")] static extern uint WlanQueryInterface(IntPtr handle, ref Guid nic, uint what, IntPtr none, out uint size, out IntPtr data, IntPtr type);
    [DllImport("wlanapi.dll")] static extern uint WlanGetNetworkBssList(IntPtr handle, ref Guid nic, IntPtr ssid, uint type, bool secure, IntPtr none, out IntPtr list);
    [DllImport("wlanapi.dll")] static extern uint WlanScan(IntPtr handle, ref Guid nic, IntPtr ssid, IntPtr elements, IntPtr none);
    [DllImport("wlanapi.dll")] static extern void WlanFreeMemory(IntPtr p);

    const uint kRadio = 4, kConnection = 7, kRssi = 0x10000102;
    enum Security { Unknown, Open, Wep, Psk, Sae, Eap }
    class Station { public int rssi; public uint mhz; public ushort capability; public byte[] bssid, ssid, elements; }

    static IntPtr handle;
    static string said;
    static bool refused;  // Windows gives the names of networks where it may give the PC's location

    static byte[] Take(IntPtr at, int offset, int n) {
        var b = new byte[n];
        Marshal.Copy(IntPtr.Add(at, offset), b, 0, n);
        return b;
    }
    static byte[] Ssid(IntPtr at, int offset) { return Take(at, offset + 4, Math.Min(32, Marshal.ReadInt32(at, offset))); }

    static bool Interface(out Guid nic, out bool connected) {
        nic = Guid.Empty;
        connected = false;
        uint version;
        IntPtr list;
        if (handle == IntPtr.Zero && WlanOpenHandle(2, IntPtr.Zero, out version, out handle) != 0) { handle = IntPtr.Zero; return false; }
        if (WlanEnumInterfaces(handle, IntPtr.Zero, out list) != 0) { handle = IntPtr.Zero; return false; }
        int n = Marshal.ReadInt32(list);
        for (int i = 0; i < n && !connected; i++) {  // WLAN_INTERFACE_INFO: 532 bytes, its state last
            int at = 8 + i * 532;
            nic = new Guid(Take(list, at, 16));
            connected = Marshal.ReadInt32(list, at + 528) == 1;
        }
        WlanFreeMemory(list);
        return n > 0;
    }

    static IntPtr Query(Guid nic, uint what) {
        uint size;
        IntPtr data;
        uint error = WlanQueryInterface(handle, ref nic, what, IntPtr.Zero, out size, out data, IntPtr.Zero);
        if (error == 5) Refused();
        return error == 0 ? data : IntPtr.Zero;
    }
    static void Refused() {
        if (!refused) Console.Error.WriteLine("radio: Windows keeps the names of Wi-Fi networks back: Settings, Privacy & security, Location is off");
        refused = true;
    }

    static List<Station> Stations(Guid nic) {
        var all = new List<Station>();
        IntPtr list;
        uint error = WlanGetNetworkBssList(handle, ref nic, IntPtr.Zero, 3 /* any type */, false, IntPtr.Zero, out list);
        if (error == 5) Refused();
        if (error != 0) return all;
        int n = Marshal.ReadInt32(list, 4);
        for (int i = 0; i < n; i++) {  // WLAN_BSS_ENTRY: 360 bytes
            IntPtr e = IntPtr.Add(list, 8 + i * 360);
            all.Add(new Station {
                ssid = Ssid(e, 0), bssid = Take(e, 40, 6), rssi = Marshal.ReadInt32(e, 56),
                capability = (ushort)Marshal.ReadInt16(e, 88), mhz = (uint)Marshal.ReadInt32(e, 92) / 1000,
                elements = Take(e, Marshal.ReadInt32(e, 352), Math.Min(Marshal.ReadInt32(e, 356), 2048))
            });
        }
        WlanFreeMemory(list);
        return all;
    }

    // What a beacon says of its security: the RSN element's first key management, else the privacy bit
    static Security Of(Station s) {
        for (int i = 0; i + 2 <= s.elements.Length; i += 2 + s.elements[i + 1]) {
            if (s.elements[i] != 48) continue;
            int at = i + 2, end = Math.Min(s.elements.Length, at + s.elements[i + 1]);
            at += 6;
            if (at + 2 > end) break;
            at += 2 + 4 * s.elements[at];
            if (at + 6 > end) break;
            int count = s.elements[at];
            var best = Security.Eap;
            for (int k = 0; k < count && at + 6 + 4 * k <= end; k++) {
                int kind = s.elements[at + 5 + 4 * k];
                if (kind == 2 || kind == 4 || kind == 6) return Security.Psk;
                if (kind == 8 || kind == 9) best = Security.Sae;
            }
            return best;
        }
        return (s.capability & 16) != 0 ? Security.Wep : Security.Open;
    }
    static Security Of(int algorithm) {  // DOT11_AUTH_ALGORITHM
        switch (algorithm) {
            case 1: case 10: return Security.Open;
            case 2: return Security.Wep;
            case 4: case 7: return Security.Psk;
            case 9: return Security.Sae;
            case 3: case 6: case 8: case 11: return Security.Eap;
        }
        return Security.Unknown;
    }

    static string Network() {
        try {
            var p = NetworkInformation.GetInternetConnectionProfile();
            return p == null ? null : p.ProfileName;
        } catch (Exception e) { Out.Problem("the network's name", e); return null; }
    }

    static bool RadioOn(Guid nic) {
        IntPtr radio = Query(nic, kRadio);  // WLAN_RADIO_STATE: a count, then (index, software, hardware)
        if (radio == IntPtr.Zero) return true;
        int n = Marshal.ReadInt32(radio);
        bool on = n == 0;
        for (int i = 0; i < n && i < 64; i++)
            on |= Marshal.ReadInt32(radio, 8 + i * 12) == 1 && Marshal.ReadInt32(radio, 12 + i * 12) == 1;
        WlanFreeMemory(radio);
        return on;
    }

    static void Say(bool always) {
        Guid nic;
        bool connected;
        bool there = Interface(out nic, out connected);
        int rssi = -50;
        uint mhz = 5180, mbps = 866;
        var security = Security.Unknown;
        // iOS has no other network than Wi-Fi: with a cable, or where the PC has a network by other means,
        // it is on one of that network's name.
        byte[] bssid = { 2, 0xd2, 0x7a, 0, 0, 2 }, ssid = null;
        IntPtr c = connected ? Query(nic, kConnection) : IntPtr.Zero;
        if (c != IntPtr.Zero) {  // WLAN_CONNECTION_ATTRIBUTES
            ssid = Ssid(c, 520);
            bssid = Take(c, 560, 6);
            mbps = (uint)Marshal.ReadInt32(c, 584) / 1000;
            security = Of(Marshal.ReadInt32(c, 596));
            WlanFreeMemory(c);
            foreach (var s in Stations(nic)) {
                if (!s.bssid.SequenceEqual(bssid)) continue;
                mhz = s.mhz;
                rssi = s.rssi;
            }
            IntPtr r = Query(nic, kRssi);
            if (r != IntPtr.Zero) { rssi = Marshal.ReadInt32(r); WlanFreeMemory(r); }
        }
        if (ssid == null || ssid.Length == 0) {
            string name = Network();
            ssid = name == null ? null : Out.Name(name, 32);
        }
        bool up = ssid != null && ssid.Length > 0;
        // (a dB or two is no news)
        string line = string.Join(" ", new object[] { "wifi", up || !there || RadioOn(nic) ? 1 : 0, up ? 1 : 0, rssi / 4 * 4, mhz, mbps / 50 * 50,
            (int)security, Out.Hex(bssid), Out.Hex(ssid) });
        if (always || line != said) Out.Line(line);
        said = line;
    }
    public static void Watch() {
        for (bool first = true;; first = false) {
            try { Say(first); } catch (Exception e) { Out.Problem("Wi-Fi", e); }
            Thread.Sleep(3000);
        }
    }

    public static void Scan(string sequence) {
        try {
            Guid nic;
            bool connected;
            if (Interface(out nic, out connected)) {
                if (WlanScan(handle, ref nic, IntPtr.Zero, IntPtr.Zero, IntPtr.Zero) == 0) Thread.Sleep(3000);
                foreach (var s in Stations(nic).OrderByDescending(s => s.rssi).Take(64))
                    Out.Line("ap", s.rssi, s.mhz, s.capability, (int)Of(s), Out.Hex(s.bssid), Out.Hex(s.ssid), Out.Hex(s.elements));
            }
        } catch (Exception e) { Out.Problem("looking for networks", e); }
        Out.Line("scanned", sequence);
    }
}

// .NET's own bridges to WinRT (GetAwaiter, AsBuffer) want metadata that only the SDK has.
static class Bridge {
    public static Task<T> Done<T>(this IAsyncOperation<T> operation) {
        var end = new TaskCompletionSource<T>();
        operation.Completed = (o, status) => {
            try {
                if (status == AsyncStatus.Completed) end.TrySetResult(o.GetResults());
                else if (status == AsyncStatus.Canceled) end.TrySetCanceled();
                else end.TrySetException(o.ErrorCode ?? new Exception());
            } catch (Exception e) { end.TrySetException(e); }
        };
        return end.Task;
    }
    public static byte[] Bytes(this IBuffer buffer) {
        var b = new byte[buffer == null ? 0 : (int)buffer.Length];
        if (b.Length > 0) DataReader.FromBuffer(buffer).ReadBytes(b);
        return b;
    }
    public static IBuffer Buffer(byte[] data) {
        var w = new DataWriter();
        w.WriteBytes(data);
        return w.DetachBuffer();
    }
}

// ---- Bluetooth -----------------------------------------------------------------------------------

static class Blue {
    static BluetoothLEAdvertisementWatcher watcher;
    static DeviceWatcher classic;
    static readonly Dictionary<string, Link> links = new Dictionary<string, Link>();

    public static async Task Watch() {
        string said = null;
        for (;;) {
            bool on = false;
            try {
                var adapter = await BluetoothAdapter.GetDefaultAsync().Done();
                if (adapter != null) {
                    var radio = await adapter.GetRadioAsync().Done();
                    on = radio != null && radio.State == RadioState.On;
                }
            } catch (Exception e) { if (said == null) Out.Problem("Bluetooth", e); }
            string now = on ? "1" : "0";
            if (now != said) Out.Line("bluetooth", said = now);
            await Task.Delay(5000);
        }
    }

    public static void Advertisements(bool on) {
        if (watcher != null) { watcher.Stop(); watcher = null; }
        if (!on) return;
        watcher = new BluetoothLEAdvertisementWatcher { ScanningMode = BluetoothLEScanningMode.Active };
        // What a device adds when asked comes as a report of its own, a moment later: with what it said first
        var first = new Dictionary<ulong, KeyValuePair<bool, byte[]>>();
        watcher.Received += (w, a) => {
            // (31 bytes are all that a report of the older kind holds)
            var data = new List<byte>();
            foreach (var s in a.Advertisement.DataSections) {
                byte[] b = s.Data.Bytes();
                if (data.Count + 2 + b.Length > 31) continue;
                data.Add((byte)(b.Length + 1));
                data.Add(s.DataType);
                data.AddRange(b);
            }
            bool connectable = a.AdvertisementType == BluetoothLEAdvertisementType.ConnectableUndirected ||
                               a.AdvertisementType == BluetoothLEAdvertisementType.ConnectableDirected;
            lock (first) {
                KeyValuePair<bool, byte[]> before;
                if (a.AdvertisementType == BluetoothLEAdvertisementType.ScanResponse) {
                    if (!first.TryGetValue(a.BluetoothAddress, out before)) return;
                    connectable = before.Key;
                    data.InsertRange(0, before.Value);
                } else {
                    if (first.Count > 1000) first.Clear();
                    first[a.BluetoothAddress] = new KeyValuePair<bool, byte[]>(connectable, data.ToArray());
                }
            }
            bool random = true;
            try { random = a.BluetoothAddressType == BluetoothAddressType.Random; } catch (Exception) { }  // (Windows 10)
            Out.Line("le", a.BluetoothAddress.ToString("X12"), random ? 1 : 0, connectable ? 1 : 0, a.RawSignalStrengthInDBm,
                     Out.Hex(data.ToArray()));
        };
        watcher.Start();
    }

    static void Tell(string id) {
        BluetoothDevice.FromIdAsync(id).Done().ContinueWith(t => {
            if (t.Status != TaskStatus.RanToCompletion || t.Result == null) return;
            using (var d = t.Result)
                Out.Line("classic", d.BluetoothAddress.ToString("X12"), d.ClassOfDevice.RawValue.ToString("X6"), -60, Out.Hex(Out.Name(d.Name, 248)));
        });
    }
    public static void Inquiry(bool on) {
        if (classic != null) {
            if (classic.Status == DeviceWatcherStatus.Started || classic.Status == DeviceWatcherStatus.EnumerationCompleted) classic.Stop();
            classic = null;
        }
        if (!on) return;
        classic = DeviceInformation.CreateWatcher(BluetoothDevice.GetDeviceSelectorFromPairingState(false));
        classic.Added += (w, d) => Tell(d.Id);
        classic.Updated += (w, d) => { };  // (without one there is no enumeration)
        classic.Start();
    }

    class Link {
        public string name;
        public BluetoothLEDevice device;
        public readonly List<GattDeviceService> services = new List<GattDeviceService>();
        public readonly List<GattCharacteristic> characteristics = new List<GattCharacteristic>();
        public readonly List<GattDescriptor> descriptors = new List<GattDescriptor>();
        public readonly List<object> all = new List<object>();
        public Task last = Task.FromResult(0);  // one thing after another, as ATT has it
        public bool closed;

        public void Say(params object[] words) { if (!closed) Out.Line(new object[] { "gatt", name }.Concat(words).ToArray()); }

        public async Task Open(ulong address, bool random) {
            device = await BluetoothLEDevice.FromBluetoothAddressAsync(address, random ? BluetoothAddressType.Random : BluetoothAddressType.Public).Done();
            var found = device == null ? null : await device.GetGattServicesAsync(BluetoothCacheMode.Uncached).Done();
            if (found == null || found.Status != GattCommunicationStatus.Success) { Close(true); return; }
            device.ConnectionStatusChanged += (d, x) => { if (d.ConnectionStatus == BluetoothConnectionStatus.Disconnected) Close(true); };
            foreach (var s in found.Services) {
                services.Add(s);
                Say("service", all.Count, s.Uuid.ToString("N"));
                all.Add(s);
                // (Windows keeps some to itself, such as keyboards': they are listed without anything in them)
                var inside = await s.GetCharacteristicsAsync(BluetoothCacheMode.Uncached).Done();
                if (inside.Status != GattCommunicationStatus.Success) continue;
                foreach (var c in inside.Characteristics) {
                    int n = all.Count;
                    characteristics.Add(c);
                    all.Add(c);
                    Say("characteristic", n, (int)c.CharacteristicProperties & 0xff, c.Uuid.ToString("N"));
                    c.ValueChanged += (x, v) => Say("notify", n, Out.Hex(v.CharacteristicValue.Bytes()));
                    var more = await c.GetDescriptorsAsync(BluetoothCacheMode.Uncached).Done();
                    if (more.Status != GattCommunicationStatus.Success) continue;
                    foreach (var d in more.Descriptors) {
                        Say("descriptor", all.Count, d.Uuid.ToString("N"));
                        descriptors.Add(d);
                        all.Add(d);
                    }
                }
            }
            Say("ready");
        }
        static int Error(GattCommunicationStatus s, byte? error) {
            if (s == GattCommunicationStatus.Success) return 0;
            if (error.HasValue && error.Value != 0) return error.Value;
            return s == GattCommunicationStatus.AccessDenied ? 5 : 14;  // insufficient authentication; unlikely error
        }
        public async Task Read(int n) {
            GattReadResult r = null;
            try {
                var c = all[n] as GattCharacteristic;
                var d = all[n] as GattDescriptor;
                if (c != null) r = await c.ReadValueAsync(BluetoothCacheMode.Uncached).Done();
                else if (d != null) r = await d.ReadValueAsync(BluetoothCacheMode.Uncached).Done();
            } catch (Exception e) { Out.Problem("reading", e); }
            int error = r == null ? 14 : Error(r.Status, r.ProtocolError);
            Say("value", n, error, error == 0 ? Out.Hex(r.Value.Bytes()) : "-");
        }
        public async Task Write(int n, bool response, byte[] data) {
            GattWriteResult r = null;
            try {
                var c = all[n] as GattCharacteristic;
                var d = all[n] as GattDescriptor;
                if (c != null) r = await c.WriteValueWithResultAsync(Bridge.Buffer(data), response ? GattWriteOption.WriteWithResponse : GattWriteOption.WriteWithoutResponse).Done();
                else if (d != null) r = await d.WriteValueWithResultAsync(Bridge.Buffer(data)).Done();
            } catch (Exception e) { Out.Problem("writing", e); }
            if (response) Say("wrote", n, r == null ? 14 : Error(r.Status, r.ProtocolError));
        }
        public async Task Subscribe(int n, int how) {
            GattWriteResult r = null;
            try {
                r = await ((GattCharacteristic)all[n]).WriteClientCharacteristicConfigurationDescriptorWithResultAsync(
                    (GattClientCharacteristicConfigurationDescriptorValue)how).Done();
            } catch (Exception e) { Out.Problem("subscribing", e); }
            Say("wrote", n, r == null ? 14 : Error(r.Status, r.ProtocolError));
        }
        public void Close(bool say) {
            lock (this) {
                if (closed) return;
                if (say) Say("closed");
                closed = true;
            }
            foreach (var s in services) s.Dispose();
            if (device != null) device.Dispose();
        }
    }

    public static void Gatt(string[] w) {
        Link link;
        if (w[2] == "open") {
            link = new Link { name = w[1] };
            links[w[1]] = link;
            Next(link, () => link.Open(ulong.Parse(w[3], NumberStyles.HexNumber), w[4] == "1"));
            return;
        }
        if (!links.TryGetValue(w[1], out link)) return;
        if (w[2] == "close") { links.Remove(w[1]); link.Close(false); return; }
        int n = int.Parse(w[3]);
        if (n < 0 || n >= link.all.Count) return;
        if (w[2] == "read") Next(link, () => link.Read(n));
        if (w[2] == "write") Next(link, () => link.Write(n, w[4] == "1", Out.Bytes(w[5])));
        if (w[2] == "subscribe") Next(link, () => link.Subscribe(n, int.Parse(w[4])));
    }
    static void Next(Link link, Func<Task> what) {
        link.last = link.last.ContinueWith(t => link.closed ? Task.FromResult(0) : what()).Unwrap().ContinueWith(t => {
            if (!t.IsFaulted) return;
            Out.Problem("a Bluetooth device", t.Exception);
            link.Close(true);
        });
    }
}

static class Radio {
    static void Main() {
        new Thread(Wifi.Watch) { IsBackground = true }.Start();
        Task.Run(() => Blue.Watch());
        var input = new StreamReader(Console.OpenStandardInput(), new UTF8Encoding(false));
        for (string line; (line = input.ReadLine()) != null;) {
            string[] w = line.Split(' ');
            try {
                switch (w[0]) {
                    case "scan": Task.Run(() => Wifi.Scan(w[1])); break;
                    case "le": Blue.Advertisements(w[1] == "1"); break;
                    case "classic": Blue.Inquiry(w[1] == "1"); break;
                    case "gatt": Blue.Gatt(w); break;
                }
            } catch (Exception e) { Out.Problem(w[0], e); }
        }
        Environment.Exit(0);
    }
}
