# Hardware rendering

iOS draws with Metal. Here Metal's commands are carried out by the PC's graphics processor through
Windows' own Vulkan driver, with [reims-vgpu](https://github.com/steelbrain/reims-vgpu) (a
paravirtual Metal device made for macOS guests) doing both ends of it:

```
iOS process                       ikernel              gpu-host (WSL)       gpu-device.exe (Windows)
  Metal                             the accelerator's    the control ring,    reims-vgpu: Metal's
  reims-graphics.bundle  - IOKit ->  user clients  ----> contexts, the    ->  commands on Vulkan
  (the Metal driver)                kernel/gpu.cpp       region's blocks      (metal2vulkan); the window
                                              a socket                shared memory
```

- **The bundle** (`reims-graphics.bundle`) is reims-vgpu's guest Metal driver, built for iOS out of
  its tree and put into the root at `/System/Library/Extensions`. iOS's Metal loads it for the
  accelerator service that ikernel's registry shows (`RgfxAccelerator`).
- **ikernel** carries the bundle's calls as they are (`kernel/gpu.cpp`, `gpu_link.h`) to the host
  over a socket (`--gpu SOCKET`), and maps the memory the host grants.
- **gpu-host** does what the guest's kernel extension does on a Mac: the control ring, the region's
  blocks, contexts, shared events.
- **gpu-device.exe** holds the library's graphics device. The two share memory (`host/bridge.h`),
  so a surface is not copied between them, and it shows iOS's screen in a window
  (`host/window.cpp`), which also takes the mouse, touch, pen and touchpad.

## What is where

| Path | What |
| --- | --- |
| `gpu/host/gpu-host.cpp`, `bridge_device.hpp` | the host in WSL; `build-gpu.sh host` links the library into it instead, for Linux |
| `gpu/host/gpu-device.cpp`, `bridge.h` | the device on Windows, and what the two say to each other |
| `gpu/host/window.cpp` | the window: pictures, input |
| `gpu/bundle/` | what the bundle's build for iOS needs beside the library's tree |
| `gpu/patches/` | our changes to `reims-vgpu` and `metal2vulkan` |
| `gpu/sources.lock`, `gpu/env.sh` | the commits those are at; where things are |
| `tests/guest/metal*.m` | programs that draw inside iOS and read the result back (built on a Mac) |

## Building

```sh
scripts/setup-gpu.sh              # all of the below but the bundle, which it takes from Windows' downloads or the latest release
scripts/gpu-sources.sh            # the sources into work/src, with the patches
scripts/build-gpu.sh windows      # gpu-device.exe and the gpu-host that uses it -> build/gpu/windows
scripts/build-gpu.sh bundle       # reims-graphics.bundle: a Mac with the iOS SDK
```

Without a Mac, the "GPU bundle" workflow (`.github/workflows/gpu-bundle.yml`) builds the bundle:
download the `reims-graphics-macos-*` artifact from its run's page (`setup-gpu.sh` finds it among
Windows' downloads). Pushing a tag `v*` makes a draft release with it.

## Finding out what happens

- `scripts/diag.sh` collects the logs; `scripts/perf.py` measures frames, the busiest threads and
  the GPU while iOS animates.
- `kill -USR1` to `gpu-host`: its rings, queues, each buffer's operations, the display's events and
  the surfaces, into its log. `-USR2`: every thread's frames.
- `ikernel --log frames`: besides the swaps, each process's `gpu calls:` line gives the time spent
  in calls, the slowest selector and the count returning an error.

## The patches

`gpu/patches/NAME/` is this tree's changes to one upstream source as a series: unnumbered
`<slug>.patch` files (each one change with its reason, written by `git format-patch` without a
numeric prefix; duplicate slugs in the same series are disambiguated as `<slug>-2.patch`,
`<slug>-3.patch`, …) listed in apply order in `gpu/patches/NAME/series` (one filename per line,
blank lines and `#` comments ignored, applied by `git am`). In `work/src/NAME` the series is the
branch `idows`: the pinned commit, then what `prepare.sh` does to it where there is one, then a
commit for each patch. `refs/idows/base` names the commit the series starts after.

```sh
scripts/gpu-sources.sh          # says whether each working copy matches its patches; applies them
                                # anew where they or the pin changed and the copy holds no work
scripts/gpu-sources.sh save     # the working copy's commits -> gpu/patches/NAME/*.patch + series
```

- **A new change** is a new commit on `idows`, its message saying what and why, with a
  `Signed-off-by:` and an `Upstream-Status:` line (below). Then `save`.
- **A change to an existing patch** goes into that patch's commit:
  `git commit --fixup=<its commit>`, then `git rebase -i --autosquash refs/idows/base`. Then
  `save`; only the patches that changed (and `series` if the order or filenames changed) are
  written again. Inserting, reordering, or dropping a patch no longer renumbers other patch files.
- **A newer upstream commit:** change the source's line in `gpu/sources.lock` and run
  `scripts/gpu-sources.sh`. It fetches
  the commit, prepares it and applies the series three-way. Where a patch no longer applies,
  `git am` stops at that patch with the conflict in the files: resolve it, `git am --continue`,
  and `save` once the series is through. A patch upstream has taken whole is left out, and the
  script says so: `save` then drops it from `gpu/patches` and `series` (and removes `series` if
  no patches remain).
- **A patch sent upstream:** each patch's message ends with `Upstream-Status:` `Pending` (not
  sent), `Submitted <url>`, or `Inappropriate [why]` (ours alone, as the first of
  `reims-vgpu`'s). Once upstream has it, delete the patch and its `series` entry (or drop its
  commit and run `save`) and move the pin past it.

The patches of a source apply in order, and a later one may build on an earlier one's lines:
`iDroid:` in a message names the commit (and pull request) of the project iDows is made from
([NOTICE](../NOTICE)) that the change came with. What `save` writes does not depend on whose git writes it, so a patch's file changes only
where its commit does.

`scripts/test-gpu-patches.sh` checks the series as commits, in working copies of its own
(`build/gpu-patches`): that they apply and read as a `save` would write them, and that each commit
compiles by itself (`cargo check` of metal2vulkan's translator and runtime and of reims-vgpu's
Vulkan and graphics crates, on a Linux host).

## Licenses

reims-vgpu and metal2vulkan are their authors', each under the GNU GPL version 2 or later
or the GNU LGPL version 3 or later, at the user's choice. The patches here are changes to
them and carry their licenses. `gpu-host` includes reims-vgpu's wire and kext headers and
links its library.
