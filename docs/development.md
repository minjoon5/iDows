# Development & Debugging

Running programs and tests under `ikernel` on this machine, its diagnostic options, the panel
and audio links, and common pitfalls. For the build see [building.md](building.md).

## Common commands

```sh
scripts/test-bare.sh        # arm64 code of our own under ikernel: needs no firmware, only clang and lld
scripts/test-host.sh        # ikernel's own parts, tested without a guest (also NAME... or build)
scripts/run.sh --log missing /usr/local/bin/foundation   # one program of the firmware
scripts/test-guest.sh       # all self-checking guest tests, and the host tests
scripts/test-abi.sh         # compare ikernel's answers with XNU's (tests/abi/README.md)
spikes/jit/run.sh check     # dynarmic against a real or emulated arm64 processor's results
scripts/sym.sh 0x18053efd8  # resolve a guest address in the firmware's shared cache
```

`run.sh`, `test-guest.sh` and `test-abi.sh` use the root in `work/local/root`, or in the
directory `IDOWS_LOCAL_DIR` names (`scripts/device.sh`). `fwprep install` makes it:

```sh
build/host/fwprep install -firmware DIR -root work/local/root -ikernel build/x86_64/ikernel
```

The guest's test programs (`build/guest`) are built on a Mac with `scripts/build-guest.sh`.

## `ikernel` CLI options

Options accepted by `ikernel` (via `scripts/run.sh [options]`). What some say of the app is of
the Android app that this code comes from ([NOTICE](../NOTICE)):

| Option | Effect |
| --- | --- |
| `--log trap,missing,load,vm,path,enter,caller,frames` | What to trace: every trap, unimplemented calls, loaded images, memory operations, path translation, trap entries, callers' stacks; `frames` logs once per second the display swaps shown and how long each waited |
| `--only PROG,…` | Trace only the named programs |
| `--guest-env K=V` | Add an environment variable to traced programs (`OS_ACTIVITY_DT_MODE=1` routes `os_log` to `stderr`) |
| `--system-env K=V` | Add an environment variable to every program, whatever `--only` names (the app passes the GPU's settings this way, so tracing a few programs leaves rendering alone) |
| `--direct-lookup` | On macOS, check ordinary absolute paths in writable trees with one Linux `openat2` lookup refusing symlink traversal. The normal walker handles contention or a returned error. Only enable this when the launching process allows `openat2`. A successful `adb shell` test does not establish APK support. The app's syscall filter can kill the process before it can fall back. Set `IDOWS_TEST_DIRECT_LOOKUP=1` to exercise this mode in pathtest on a supported host. |
| `--probe ADDR[:HITS[:REG:OFF[:OFF2]]]` | Log registers (and optional memory dereference) when execution hits a guest address |
| `--probe-after N` | Delay `--probe` activation until `N` traps have elapsed |
| `--poke ADDR=INSN` | Patch a 32-bit instruction at a guest address |
| `--translations FILE` | Keeps the translations that processes share (1.5 GB after the first boot, 3 GB at most) in `FILE` from one boot to the next. It is written half a minute after a fifth of it or more is new, for less than that every ten minutes at most, and in pieces, so that iOS's own writes to the disk do not wait for it; and once more after iOS has ended, for which `scripts/boot.sh stop` waits. `scripts/boot.sh` passes `translations` beside `root/`; deleting it is safe |
| `--panel-port N` | TCP port on `127.0.0.1` for the panel link, and `N + 1` for the audio link (default `27042`; `0` disables both; the app passes `0`) |
| `--panel-socket PATH`, `--audio-socket PATH` | Unix sockets for the panel and audio links, beside TCP if both are given; clients must be ikernel's user. The app passes `files/panel.sock` and `files/audio.sock` (the watch's under `files/watch/`); overriding them in `ikernel.args` moves only ikernel's end, not the app's |
| `--bluetooth-socket PATH` | Bluetooth discovery, pairing and GATT on iPhone14,7 (24B156). The panel supplies its private socket on Android 12+ with BLE. Use the iOS Bluetooth switch. A command-line kernel needs a separate socket server. |
| `--carplay`, `--no-carplay` | The experimental wireless CarPlay display of an ordinary iPhone boot: the Bluetooth transport, Android Wi-Fi request and AVC encoder. The app turns it on by default on Android 16+ and takes both options out of `ikernel.args`; `--no-carplay` there turns it off. `ikernel` itself knows only `--carplay` and has it off by default. |
| `--carplay-bluetooth` | Only the Wireless iAP2 over Bluetooth part of CarPlay, for an already paired head unit: without `--carplay` beside it, the display stays off. Requires the phone panel's Bluetooth link on Android 16+. |
| `--device-model MODEL` | Override the reported iOS/iPadOS device model identifier for this boot (canonical `iPhone<M>,<N>`, `iPad<M>,<N>`, or `iPod<M>,<N>`, with no built-in model table). Updates `hw.machine`, `hw.product`, and IOKit `model`, `compatible`, `sub-product-type`, and `fdr-product-type` properties. Board, target, CPU family, commpage, marketing names, installed firmware classification, GPU/display pipeline, host ISA features, and Bluetooth root compatibility checks remain unchanged. Remove `--device-model` and boot again to restore the original identity; MobileGestalt's cache is invalidated automatically when the override changes or reverts (and left untouched on ordinary unmodified iPad boots). |
| `--dynamic-island activities\|always` | iPhone only: iOS shows its own Dynamic Island (Live Activities, compact and expanded) where the iPhone 14 has its notch. Its idle pill is black from the display's gain map, which the framebuffer does not carry: with `activities` the island shows only while a Live Activity runs; `always` also draws the idle pill via SpringBoard's `SBAlwaysRenderSystemApertureFillOnGPU` in `/private/var/Managed Preferences/mobile/com.apple.springboard.plist`, managed by `fwprep` (`fwprep job -island-fill yes\|no` in the app and `scripts/boot-gpu.sh`, `fwprep data -island-fill yes\|no\|keep` via `scripts/boot.sh` and `scripts/run.sh`; direct `ikernel` callers run `fwprep job -island-fill yes\|no` before booting) while preserving `SBDontLockEver` and any other keys (boots without `always` remove only that key). The device tree's `product` node gets an `island-notch-location` (MobileGestalt's `DeviceSupportsDynamicIsland`) and the `artwork-device-subtype` and `display-corner-radius` of the island iPhone whose screen in points is nearest the panel's (`kernel/gen/island_phones.inc`, generated from Xcode's simulator device types by `tools/gen_island_phones.py` for the firmware's iOS), from which UIKit takes the screen's shape. A firmware made for an island iPhone has its island without the option, its shape fitted the same way. Where the panel has a camera hole in the middle of its top edge, the app tells `ikernel` its centre, width and height in iOS's points (`IDOWS_CAMERA_HOLE`) and SpringBoard puts the island and the status bar level with it. Settings → Display → Dynamic Island (Off, With Live Activities, Always) passes it. Takes effect at boot; turning it on or off drops MobileGestalt's cache |
| `--rcv-spin US` | How long, at most, a thread about to sleep for a Mach message in `mach_msg`, or for work as an idle workqueue thread, first watches for it (default `200`; `0`: never, as with one online CPU). What arrives meanwhile wakes no sleeping thread on another CPU. Each thread learns per port whether watching pays and stops where it keeps finding nothing. For A/B measurements |
| `--scratch DIR` | Separate directory for this run's shared arena, allowing a guest run beside a booted system on the same root |
| `--casefold-volume PATH` | On macOS, give an existing case-insensitive directory under `/Users/darwin/` a distinct filesystem ID for clients that cache lookup rules per volume. The mount reports its backing directory as its source so Launch Services can distinguish it from the Data mount. Use a canonical guest path without symlinks or casefold ancestors. While mounted, the path and its ancestors cannot be moved or removed. Renames and hard links across the boundary return EXDEV. The host directory must already have the Linux casefold flag. This option does not convert files or set flags. |
| `--gpu SOCKET`, `--gpu-not PROG`, `--gpu-record FILE` | Hardware rendering ([gpu/README.md](../gpu/README.md)): GPU host socket; programs excluded from GPU; replay device answers from a record with no host |
| `--refresh HZ` | Panel refresh rate (default `60`): sets Core Animation's display beat for the boot, read from the argument once at startup. The Android app also requests that rate for its window and panel layer, and it moves those requests with battery saver while the guest runs (60 Hz with saver on, back to the guest's own rate with saver off). The guest's own beat stays at the boot value until reboot, which is the capped peak whether saver was on at boot or not. While saver is on the guest may pace above the 60 Hz panel until saver turns off |
| `--home-cores` | Opt-in Home Screen latency experiment. From a primary touch until the next SwapBegin, lift, cancel or 80 ms deadline, try to run SpringBoard's main thread on the faster CPUs in its existing mask. Requires at least two allowed faster CPUs. This reacts to touches even inside an app and may cost power. Compare Home to App Library and back separately after idle. Omit the flag to restore normal scheduling. |
| `--p-cores PROGRAMS` | Optional comma-separated executable names, e.g. `--p-cores WindowServer,Finder,WindowManager`. On heterogeneous hosts, restrict these guests to the performance cores already available to the process (at least two). An unlisted program started by one of them gets the original affinity back on exec. Leave unset for normal host scheduling. Measure sustained frame timing and temperature on the target before choosing programs. |
| `--e-cores PROGRAMS` | Same selection rules for the efficiency cores. Useful when a render loop outruns the GPU and keeps too many frames in flight. Measure frame times and memory across several minutes. Leave unset by default. The performance list wins for a program in both lists. |
| `--glass-lead US` | Experiments with the phase of Core Animation's beat under hardware rendering. The display's frame info tells iOS when each swap reached the glass, less the lead Android's compositor took the frame by (measured per frame, about 10 ms on a 60 Hz panel), so the beat falls where the compositor takes a frame and a frame has a whole refresh to make the next one. This option takes a fixed lead in microseconds off instead (`0`: the beat falls on the panel's refresh itself). `--log frames` prints each report (`frame info: swap N on the glass ...`) |
| `--no-frame-pace` | Under hardware rendering, shows every picture as soon as it can be instead of keeping each to the refresh its swap asked for ([gpu/README.md](../gpu/README.md), "Frame timing"): for comparing the two. `--log frames` prints what the pace did with each swap (`frame pace: swap N asks for the refresh ...`) |

## Panel link & audio link (`tools/panel.py`)

**Panel link (port `27042`):** served by `backboardd` once it starts (connecting earlier hangs
waiting for the listener). Serves several clients at once.

```sh
tools/panel.py swipe 0.5 0.995 0.5 0.3 shot home.png
```

**Audio link (port `27043`):** streams stereo 48 kHz PCM (Float32 on iPhone, signed 16-bit on
iPad and Mac) from `/dev/idows-audio` whenever iOS plays sound, on the port after the panel
link's:

```sh
tools/panel.py listen out.wav 10
```

## Data volume & shared cache updates

`scripts/prepare-data.sh`, which `run.sh` runs, invokes `fwprep data` to create or update what a
restore leaves on the Data volume (directories, persona manifest, finished Setup Assistant,
disabled daemons of missing hardware, and the sparse APFS image at `/dev/disk0s1` formatted by the
firmware's `newfs_apfs`). It disables the lock screen; `IDOWS_LOCKSCREEN=1` keeps it.

To add a patch to the shared cache, add an entry to `codePatches` in `tools/fwprep/cache.go` and
apply it to an already prepared cache:

```sh
scripts/build-fwprep.sh
build/host/fwprep cache -patch-only work/local/root/private/preboot/Cryptexes/OS/System/Library/Caches/com.apple.dyld
```

## Things that cost time (debugging pitfalls)

- **Guest backtraces via `kill -30`:** `kill -30 PID` (the *host* PID of a guest process) dumps
  every guest thread's PC and stack frames to the log; resolve them with `scripts/sym.sh`. Note
  that it freezes the process for several seconds.
- **`gdb` on `ikernel`:** `handle SIGSEGV nostop noprint pass` first: faults are ordinary work.
  A guest thread's registers are in its `ThreadHost::fast_uc` whenever it is not in translated
  code.
- **Guest `stderr` and `os_log`:** reach the log only when `--log trap` is enabled for the
  programs listed in `--only` (add `--guest-env OS_ACTIVITY_DT_MODE=1` for `os_log`).
- **`run.sh` ends what runs on the same root:** two systems would share an arena directory.
  Running beside another needs `--scratch`.
- **Slow boots:** a slow boot is usually waiting on a daemon that hangs or crash-loops, not
  doing useful work. Check which processes keep restarting and look for watchdogs firing at
  10, 60, 240, and 300 seconds.
- **First boot of a new Data volume:** runs iOS migration for 49 system apps and takes
  several minutes on a phone.
- **`launchd` job cache:** this firmware's `launchd` loads jobs **only** from
  `/System/Library/xpc/launchd.plist`. A plist dropped into `LaunchDaemons` is ignored. To
  add a daemon, use `fwprep job`.
- **IOKit services of packages (experimental):** a package can publish an IOKit service
  that its own daemon answers. Its manifest, a property list in
  `/var/jb/Library/idows/IOKitServices/`, names the class (`IOClass`), the Unix socket under
  `/var/jb` the daemon listens on (`Socket`) and, if wanted, `IOUserClientClass` and other
  `Properties` (`tools/fwprep/iokitsvc.go`). The same `fwprep job -packages` makes of the
  manifests `/System/Library/Caches/idows/package-services.bin`, and `ikernel --packages` adds
  the services under `IOResources` and passes what a client asks of one (open, methods with
  scalars and structures, close) to the daemon; `kernel/iokit_package.h` has what crosses the
  socket. Not passed on: asynchronous methods, notifications, mapped memory, traps. A class
  the system already has is left out, and a daemon that is not there or does not answer in
  ten seconds gives the client an error. `files/fwprep-job.log` names each service taken
  and each left out. A manifest may also list, under `LaunchDaemons`, labels of the
  firmware's jobs that `fwprep` disables for want of the service (`launchdDisabledLabels`
  in `tools/fwprep/launchd.go`): with the service they are in launchd's cache again, started
  on demand, and no other job can be named. Such a daemon was disabled because its clients
  wait on it without end when what it needs is missing, so a service that does not answer
  it brings that back.
- **Tweaks in daemons (experimental):** with tweak injection on, `ikernel` loads the
  injector into SpringBoard and the apps, and into the daemons a tweak's filter names
  under `Executables`. The same `fwprep job -packages` lists those names in
  `/System/Library/Caches/idows/tweak-daemons`, which `ikernel` reads when it starts, so
  a tweak installed later reaches a daemon at the next boot. Never `launchd` or iDows's own
  daemons. A daemon that crashes three times with tweaks starts without them until the next
  boot (`ikernel.log` says so).
- **Unsigned guest binaries:** `dyld` refuses unsigned code in the root; an ad hoc signature
  (`codesign -s -`) is enough.
