# AGENTS.md

Guidance for coding agents working in the iDows repository. Read this file first; load the
deeper references under `docs/` and `gpu/` only when your task touches those areas.

## Project overview

iDows runs the user space of an unmodified iOS firmware (`iOS 27.2.1` / `24B156` for
`iPhone14,7`) on x86-64 Windows PCs, in WSL2 ([README.md](README.md) has the stages). Android and
arm64 hosts are not supported: code that only serves them can go. The code comes from iDroid
([NOTICE](NOTICE)); its name stays only there, in `gpu/patches/` and where a comment cites one of that
project's issues, and `tools/fwprep/oldnames.go` renames what older installations hold. iOS code is translated by
dynarmic (`kernel/cpu.cpp`; what it costs: [spikes/jit/README.md](spikes/jit/README.md)). The parts:

- **`ikernel`** (`kernel/`, C++20) stands in for XNU, answering the guest's `svc #0x80`: BSD syscalls, Mach traps, Mach IPC/MIG, `kqueue`/`kevent`,
  pthread workqueues, and IOKit.
- **Processes & state:** each iOS process is a Linux process (`fork`); shared kernel state
  (ports, messages, process table, surfaces) lives in one shared memory arena.
- **Firmware preparation:** `tools/fwprep` (Go) unpacks the IPSW's AEA/APFS images,
  prepares the dyld shared cache, builds the IOKit registry from the device tree, and
  initializes the Data volume.
- **Hardware rendering** (`gpu/`): iOS's Metal carried out on Vulkan. The device runs on Windows
  (`gpu/host/gpu-device.cpp`), and `gpu-host` in WSL uses it through shared memory
  (`gpu/host/bridge.h`), and shows the screen in a window (`gpu/host/window.cpp`).

## Non-negotiable rules

- **Nothing of Apple's & license compatibility ([CONTRIBUTING.md](CONTRIBUTING.md)).**
  Never commit firmware binaries, libraries, shared cache, plists, images, device trees,
  anything extracted/decrypted/disassembled from firmware, keys/certificates, protection
  bypasses, code under a GPL-3.0-incompatible license, or code copied from Apple's APSL
  open sources (XNU, dyld, libdispatch, CF, etc.). Read Apple's open sources (e.g. under
  `work/src/`) only to understand behavior, then write clean-room code. Interface names,
  syscall/MIG numbers, and struct layouts are allowed when the file documents their origin
  (e.g. `kernel/gen/` from `tools/gen_*_names.py`).
- **License header on every new source file.** Put `SPDX-License-Identifier:` on line 1 (or
  line 2 after `#!`):
  - `GPL-3.0-or-later` everywhere by default.
  - `GPL-2.0-or-later OR LGPL-3.0-or-later` under `gpu/patches/` and `gpu/bundle/compat/`.
  - `MIT` under `tools/fwprep/aea/`.
  - `GPL-2.0-or-later` under `tools/fwprep/lzraven/`.
  - Code from another project (under a GPL-3.0-compatible license) keeps its copyright and
    license notice, and the commit states where it came from.
- **DCO sign-off.** Every commit must include a `Signed-off-by:` trailer (`git commit -s`).
- **@-mention the maintainer only when needed.** Every pull request is read and reviewed,
  and a mention does not move it ahead. Mention the maintainer only for a disagreement (e.g.
  with the automated review or another contributor), a decision that is theirs to make, or
  coordination across pull requests or issues, and say in that comment what is needed. Not
  in a title, a description, or a commit message, and not to ask for a review or a merge;
  fill in `.github/PULL_REQUEST_TEMPLATE.md` instead.
- **Say which harness and model you are.** Fill in "AI assistance" in the pull request
  description, also when not using the template. Do not guess: write `unknown` for what your
  session does not tell you.
- **Match XNU and firmware behavior.** Judge changes by what the firmware actually does.
  Behavior that differs from XNU needs a clear reason. Vendor- or device-specific switches
  on product paths need evidence that a general fix is not possible.
- **Keep `tools/fwprep` as the single source of truth.** Put new shared-cache code
  patches in `codePatches` in `tools/fwprep/cache.go` (apply incrementally with
  `fwprep cache -patch-only DIR`).
- **GPU patches live in `gpu/patches/`,** a series per upstream source: unnumbered
  `<slug>.patch` files (one change a patch) listed in apply order in `gpu/patches/NAME/series`.
  Work in `work/src/reims-vgpu` and `work/src/metal2vulkan` on the branch `idows`, where each
  patch is a commit: a new change is a new commit, a change to an existing patch a `--fixup` of
  its commit squashed in (`git rebase -i --autosquash refs/idows/base`). Then run
  `scripts/gpu-sources.sh save` to export the patches and update `series`
  ([gpu/README.md](gpu/README.md), "The patches"). Never commit anything under `work/` or
  `build/`.

## Repository map

| Path | Role |
| --- | --- |
| `kernel/` | `ikernel` (C++20 static x86-64 Linux binary): the translator, traps, BSD, Mach/IPC/MIG, VM, IOKit, IOSurface, host links; `kernel/gen/` holds generated tables |
| `gpu/` | Hardware rendering: `gpu-host` and the Windows device (`gpu/host/`), patches to `reims-vgpu`/`metal2vulkan`, iOS Metal bundle compat stubs |
| `guest/` | Our code running inside iOS (arm64e, iOS SDK), not yet used on Windows: speaker audio and haptics plugin (`guest/audio/`), IPv4 DNS bridge (`guest/dns/`), GameController HID feedback plugin (`guest/gamepad/`), IPA installer daemon (`guest/installer/`), Maps widget snapshot adapter (`guest/maps/`) |
| `third_party/dynarmic/` | The patch to dynarmic (`scripts/build-dynarmic.sh save` writes it) |
| `spikes/jit/` | Translator measurements and checks |
| `spikes/winshare/` | Whether Windows' GPU driver can use WSL2's memory in place (`run.sh`, on the PC) |
| `windows/` | `iDows-Setup.cmd`, which installs iDows from Windows, makes the shortcuts (`scripts/launch.sh`, `scripts/update.sh`) and removes it (`/uninstall`); the icon |
| `docker/` | Firmware download and browser viewer, which `scripts/` use |
| `tools/fwprep/` | Firmware preparation tool (Go + cgo LZFSE) |
| `tools/` | `panel.py` (panel/audio client), `gen_*_names.py` |
| `fw/` | Firmware analysis (`isa_census.py`) |
| `scripts/` | Build, run, test, and symbolication scripts (`device.sh` says where the firmware is) |
| `tests/` | `tests/guest/` (arm64e iOS self-checking tests), `tests/abi/` (programs run on both XNU and ikernel, whose records must agree) and `tests/host/` (ikernel unit tests) and `tests/bare/` (our own arm64 code, no firmware) |
| `docs/` | Developer documentation (`architecture.md`, `building.md`, `development.md`, `contracts/`) |
| `work/`, `build/` | Git-ignored working files (firmware, rootfs, `work/src/` reference repos) and build outputs |

## Quick commands

```sh
# Build
scripts/build.sh                    # dynarmic and ikernel -> build/x86_64/ikernel
scripts/build-fwprep.sh             # fwprep -> build/host/fwprep
# On a Mac with the iOS SDK, the programs that run inside iOS:
scripts/build-{audio,gamepad,dns,installer}.sh   # -> build/guest-*
scripts/build-guest.sh              # tests/guest -> build/guest (needs iOS SDK)

# Test & debug
scripts/test-bare.sh                # our own arm64 code under ikernel; needs no firmware
scripts/test-host.sh [test...]      # ikernel's own parts
scripts/test-guest.sh [test...]     # self-checking guest + host tests
scripts/test-abi.sh [test...]       # ABI tests: ikernel's answers against XNU's kept records
scripts/test-abi.sh xnu|record      # on a Mac: check / rewrite those records from its XNU
scripts/setup.sh; scripts/boot.sh   # everything from a fresh Ubuntu to the Home Screen; boot.sh stop
scripts/setup-gpu.sh                # then: iOS draws with Windows' Vulkan driver (gpu/host/bridge.h)
scripts/perf.py                     # with iOS up: frames, busiest threads and the GPU while it animates
scripts/diag.sh                     # what to send about a problem
scripts/run.sh --log missing /usr/local/bin/foundation
scripts/sym.sh 0x18053efd8          # symbolize guest address against work/fw shared cache
```

## Gotchas (things that cost time)

- **Dumping guest stacks:** `kill -30 PID` (host PID of a guest process) writes
  every guest thread's PC and backtrace to the log; resolve addresses with `scripts/sym.sh`.
  Note: freezes the process for several seconds.
- **Guest `stderr` and `os_log`:** only reach the log with `--log trap` for programs named
  by `--only`. Add `--guest-env OS_ACTIVITY_DT_MODE=1` to route `os_log` to `stderr`.
- **Diagnosing slow boots:** a slow boot usually means a hung or crash-looping daemon, not
  heavy work. Check which daemon is restarting and watch for watchdogs at 10, 60, 240, and
  300 seconds.
- **`launchd` job cache:** this firmware's `launchd` loads jobs **only** from
  `/System/Library/xpc/launchd.plist`. Dropping a plist in `LaunchDaemons` is ignored. Use
  `fwprep job`.
- **Code signing:** `dyld` refuses unsigned binaries inside the root; ad hoc signing
  (`codesign -s -`) is enough.

## Read more when needed (progressive disclosure)

Load only the document that matches your current task:

| When your task involves… | Read |
| --- | --- |
| `kernel/` internals, file-by-file breakdown, app internals, panel/audio links, `fwprep` pipeline | [docs/architecture.md](docs/architecture.md) |
| The interfaces between the parts; changing a link's wire format or a kernel facility `ikernel` requires | [docs/layers.md](docs/layers.md) and [docs/contracts/](docs/contracts/) |
| Toolchains, building components, host-side `work/` firmware layout, `fwprep` CLI | [docs/building.md](docs/building.md) |
| `ikernel` CLI flags (`--log`, `--probe`, `--poke`, `--scratch`, etc.), `panel.py`, `prepare-data.sh`, `fwprep cache -patch-only` | [docs/development.md](docs/development.md) |
| Hardware rendering (`reims-vgpu`, `metal2vulkan`, `gpu-host`, Metal bundle), GPU build/tests/FPS benchmarks, GPU debugging | [gpu/README.md](gpu/README.md) |
| Checking a kernel behavior against real XNU, adding an ABI test, listing a deviation | [tests/abi/README.md](tests/abi/README.md) |
| License exceptions, DCO sign-off, clean-room policy; where code comes from | [CONTRIBUTING.md](CONTRIBUTING.md), [NOTICE](NOTICE) |
