# iDows

iDows runs the user space of an unmodified iOS firmware on **Windows** PCs with an x86-64
processor, inside WSL2. A just-in-time translator turns iOS's arm64 code into x86-64 code,
`ikernel`, a program standing in for Apple's XNU kernel, answers its system calls, and what iOS
draws with Metal, Liquid Glass included, is drawn by the PC's graphics processor through Vulkan,
in a window of Windows.

> **Work in progress.** iOS boots to the Home Screen and its apps open, at 20 to 40 frames a second
> on the one PC it is tried on (Intel Lunar Lake, Arc 140V). There is no sound yet. This repository
> contains no Apple software.

| Stage | What | State |
| --- | --- | --- |
| 0 | Measure whether translating the code is feasible ([spikes/jit](spikes/jit/README.md)) | done |
| 1 | `ikernel` as an x86-64 Linux program with the translator inside | done |
| 2 | The first iOS programs run | done |
| 3 | iOS boots to the Home Screen, drawn by the processor | done, in WSL2 too |
| 4 | Translated code kept on disk, speed | kept on disk; speed goes on |
| 5 | A Windows program: screen, touch, pen, keyboard, sound | screen, touch, mouse and touchpad; no sound yet |
| 6 | Drawing by the graphics processor | done, through Windows' Vulkan driver; speed goes on |

## Quick start

On Ubuntu 24.04 in WSL2, with about 45 GB of free disk ([docs/building.md](docs/building.md)):

```sh
scripts/setup.sh        # builds everything and fetches the firmware from Apple
scripts/setup-gpu.sh    # drawing by the graphics processor
scripts/boot.sh         # iOS in a window; scripts/boot.sh stop
```

## Documentation

- [docs/building.md](docs/building.md), [docs/development.md](docs/development.md): building it in
  WSL2, running and testing it
- [docs/architecture.md](docs/architecture.md): how `ikernel` and the firmware preparation work
  (what it says of a phone's app is not here)
- [docs/layers.md](docs/layers.md), [docs/contracts/](docs/contracts/): the interfaces between
  the parts
- [gpu/README.md](gpu/README.md): hardware rendering
- [CONTRIBUTING.md](CONTRIBUTING.md): license rules, sign-off and clean-room policy

## Legal

iDows is an independent project, not affiliated with or endorsed by Apple
or Microsoft.
iOS, iPhone, iPad, iPadOS, Mac, macOS, Apple Watch, watchOS, Apple TV and tvOS are trademarks
of Apple Inc.; Windows is a trademark of Microsoft Corporation.

This repository contains no firmware and no code of Apple's. `kernel/gen/` holds names of
system calls and MIG routines taken from the tables in Apple's open-source XNU;
`gpu/bundle/compat/` declares a few calls and records as those sources give them, and names
one class of the firmware's IOGPU framework, for the link.

## License

Copyright (C) 2026 김민준

iDows is free software: you can redistribute it and/or modify it under the terms of the
GNU General Public License as published by the Free Software Foundation, either version 3
of the License, or (at your option) any later version ([LICENSE](LICENSE)). It is
distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the
implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. Each source file
names its license on its first line (`SPDX-License-Identifier`).

[NOTICE](NOTICE) names the work iDows is based on and the other people's work in the repository,
with their notices and licenses. Contributions are under the license of the files they change,
signed off under the Developer Certificate of Origin: [CONTRIBUTING.md](CONTRIBUTING.md).
