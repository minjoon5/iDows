# Building

Everything is built and run on x86-64 Linux: in WSL2 on Windows 11, or on Linux itself. Keep the
checkout in the Linux file system (not under `/mnt/c`), which is much faster and tells
upper from lower case.

## From nothing to the Home Screen

On Ubuntu 24.04, with about 45 GB of free disk (25 GB of it for good):

```sh
scripts/setup.sh       # packages, both builds, the firmware from Apple, its unpacking
scripts/boot.sh        # iOS in the background, its screen in a window (without the GPU: http://localhost:8080)
scripts/boot.sh stop
```

In WSL2 a browser of Windows opens that address too (`scripts/boot.sh --web` in place of the window). The rest of this page is what `setup.sh` does.

`boot.sh` also starts `scripts/radio.py`, the PC's end of the Wi-Fi and Bluetooth links, and builds
its Windows part, `windows/radio.cs`, with the C# compiler that every Windows has (log: `radio.log`
beside `root/`). With the window, `scripts/stalls.py` waits for a touch that no frame follows and then
notes in `stalls.log` what the system was busy with; `scripts/diag.sh` prints both.

## Requirements

- An x86-64 processor with AVX2 (`-march=x86-64-v3`), Linux 5.13 or later.
- Ubuntu 24.04's packages, or their like:

  ```sh
  sudo apt install git cmake ninja-build g++ libboost-dev zlib1g-dev clang lld python3
  ```

- Go, of the version in `tools/fwprep/go.mod` or later, for `fwprep`.
- The programs that run inside iOS (`guest/`, `tests/guest`) need Xcode's iOS SDK, on a Mac.

## Components

```sh
scripts/build.sh           # dynarmic, then ikernel    -> build/x86_64/ikernel
scripts/build-fwprep.sh    # fwprep                    -> build/host/fwprep
```

`scripts/build.sh` fetches dynarmic at the commit in `scripts/build-dynarmic.sh`, applies
`third_party/dynarmic/dynarmic.patch` and builds it into `build/dynarmic/` once. To change
dynarmic, edit `build/dynarmic/src` and run `scripts/build-dynarmic.sh save`.

## Host-side firmware files (`work/`)

Some host scripts expect the firmware (`iOS 27.2.1` / `24B156` for `iPhone14,7`) under the
git-ignored `work/` directory:

| Path | What | Used by |
| --- | --- | --- |
| `work/fw/24B156-iPhone14,7/…/dyld_shared_cache_arm64e*` | The shared cache as shipped in the IPSW | `scripts/sym.sh` |
| `work/cache/24B156/` | The prepared shared cache: `build/host/fwprep cache -from CACHE_DIR work/cache/24B156` (build host `fwprep` via `scripts/build-fwprep.sh host`) | `fwprep cache -patch-only` |
| `work/fw/dt/d27ap.dtree` | The phone's device tree | `scripts/boot.sh`, `scripts/demo.sh` |
| `work/rootfs/` | The unpacked root filesystem | `scripts/demo.sh` (when staging a root) |

### Inspecting IPSW images with `fwprep`

Use `scripts/build-fwprep.sh` for the build. It and the
Docker image use `tools/fwprep/with-apfs.sh` to apply `go-apfs.patch` to a temporary
copy of the module pinned in `go.mod`. This keeps the Go module cache intact.
Plain `go build` uses the upstream reader. To test the optimized reader locally,
run these commands in `tools/fwprep`.

```sh
./with-apfs.sh test ./...
./with-apfs.sh test -run '^TestReader' github.com/blacktop/go-apfs
```

`build/host/fwprep` (built by `scripts/build-fwprep.sh host`) can inspect and unpack AEA
archives, plain APFS images, and APFS-backed UDIF disk images (`.dmg`) directly on
macOS ([`ipsw`](https://github.com/blacktop/ipsw) works too):

```sh
build/host/fwprep ls IMAGE.aea [PATH]
build/host/fwprep extract IMAGE.aea DEST [PATH]
build/host/fwprep decrypt IMAGE.aea OUT
build/host/fwprep ota OTA.aea DEST [DEVICETREE]   # the System volume of a full OTA update
```

For a Mac download, **Settings → Apps and files → Extract apps from a DMG**
uses a separate command. Its first argument is the Mac instance directory,
the parent of `root`. The second is a filename in `root/Users/darwin/Downloads`.

```sh
build/host/fwprep mac-apps MAC_HOME Example.dmg
```

This creates `Downloads/Example/` containing the top-level application bundles.
Open that folder in Finder and double-click the app. The image is left in
place. An existing destination is never replaced. No app is launched by
extraction. The Mac instance reserves `mac-apps.new` for incomplete output.
The next extraction or deleting the Mac removes an interrupted copy.

The reader accepts unencrypted, single-file UDIF images with XML block tables,
HFS+/HFSX or one supported APFS volume. The input and extracted files are each
limited to 4 GiB in total. HFS+ files needing resource forks (other than those
of filesystem compression) or overflow extents and links leaving the bundle are
unsupported.
This does not mount the volume or run package installers. The firmware commands
above still require APFS for disk images.
