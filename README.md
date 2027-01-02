# iDows

iDows runs the user space of an unmodified iOS firmware, or macOS's, on **Windows** PCs with an x86-64
processor, inside WSL2. A just-in-time translator turns iOS's arm64 code into x86-64 code,
`ikernel`, a program standing in for Apple's XNU kernel, answers its system calls, and what iOS
draws with Metal, Liquid Glass included, is drawn by the PC's graphics processor through Vulkan,
in a window of Windows.

iOS boots to the Home Screen and its apps open, at about 20 to 40 frames a second on the PC it has
been tried on, a Galaxy Book 5 Pro 360 (Intel Core Ultra, Arc 140V). Other PCs have not been tried:
[reports](https://github.com/minjoon5/iDows/issues) are welcome. This repository contains no Apple
software.

## What works

| | |
| --- | --- |
| iOS 27.2.1 (`24B156`, as an iPhone 14) to the Home Screen | works |
| The apps that come with iOS | they open; not every part of each has been tried |
| Liquid Glass, blurs and animations, drawn by the graphics processor | work |
| Mouse, touchpad and keyboard, in a window | work |
| Touch screen and pen | supported, little tried |
| Sound | not yet |
| macOS 27.2.1 (`26B131`, as a MacBook Air) to the desktop, with Finder, Calculator, System Settings and the keyboard | works |
| Wi-Fi | iOS is on the PC's network and shows its Wi-Fi's name, strength and the networks around; another one is chosen in Windows. With a cable it shows that network as Wi-Fi. macOS has the same |
| Battery | the PC's |
| Bluetooth | iOS alone. New, little tried: apps find Bluetooth LE devices and exchange data with them (GATT). No pairing in Settings, no headphones, keyboards or mice: Windows does not let programs have those |
| Camera, phone calls and mobile data | not supported |
| Apps from the App Store, an Apple Account | not supported |

## Requirements

- Windows 11 on a PC with an x86-64 processor that has AVX2, and a graphics processor whose Windows
  driver has Vulkan 1.3. Update the driver first.
- Virtualization on in the BIOS, which it is on most PCs.
- 32 GB of memory is what it has been tried with.
- 60 GB of free disk for the installation, of which some 35 GB stay in use.

## Installation

Download `iDows-Setup.cmd` from the [latest release](https://github.com/minjoon5/iDows/releases/latest)
and double-click it. Where Windows warns of an unknown program, choose *More info*, then
*Run anyway*: the file is plain text, and you can read what it does.

It installs WSL if the PC has none (Windows then wants a restart, after which it goes on by itself),
makes a Linux of iDows' own in it, builds iDows and downloads the firmware from Apple (11 GB). That
takes long. If it stops, run it again: it goes on with what is missing. It asks once whether to
install macOS too (below), which wants 110 GB of free disk for both.

Then **iDows on the desktop or in the Start menu** asks whether to start iOS or macOS, now and at any
later time, and says when there is a newer version of iDows. The first start takes some minutes, and
the first use of each app is slower than the next: what has been translated is kept.

<details>
<summary>By hand, in an Ubuntu 24.04 of yours</summary>

```sh
git clone https://github.com/minjoon5/iDows ~/iDows
cd ~/iDows
scripts/setup.sh        # builds iDows, downloads the firmware and unpacks it
scripts/setup-gpu.sh    # drawing by the graphics processor
scripts/boot.sh         # starts iOS, in a window
```

`windows/iDows-Setup.cmd` then finds it and makes the shortcuts.
</details>

## Use

| | |
| --- | --- |
| Touch | mouse, touch screen or pen, also over the edge of the picture; scroll with the wheel or two fingers on the touchpad |
| Press and hold | hold, or click with the right button (two fingers on the touchpad) |
| Home | <kbd>F1</kbd>, or swipe up from the bottom edge |
| Control Center | <kbd>F2</kbd>, or swipe down from the top right |
| Side button | <kbd>F3</kbd> |
| Full screen | <kbd>F11</kbd> |
| Language of the window | Windows', Korean or English; another in the menu of the title bar's icon |
| End iOS | close the window, and choose *Yes*; *No* minimizes it and leaves iOS on |
| Update | choose it where iDows says that there is a newer version, *Update iDows* in the Start menu, or, while iOS or macOS is on, in the menu of iDows' icon in the taskbar (under **^** until you drag it out) |
| Remove | *Uninstall iDows* in the Start menu, or *iDows* in Windows' *Settings > Apps*: iOS, macOS and everything in them goes with it |

iOS gets the names of the Wi-Fi networks from Windows only while *Settings > Privacy & security >
Location* is on there, also for desktop apps. `IDOWS_RADIO=0` before `scripts/boot.sh` starts iOS
without the PC's Wi-Fi and Bluetooth, and with it before `scripts/mac.sh` macOS has a cable's network.

### macOS

macOS 27.2.1 can take iOS's place, one of the two at a time. It has the PC's network, Wi-Fi and
battery as iOS does, and is used with the mouse and the keyboard. Where the installation left it out, iDows offers to install it each time it
starts: that downloads 14 GB, and needs 48 GB of free disk while it goes on (`scripts/mac.sh setup`).

The user is `kimmi` and the password `12345`. Apple's license allows macOS on computers of Apple's
make: whether you may use it here is yours to find out.

### When something goes wrong

Open an [issue](https://github.com/minjoon5/iDows/issues) with what
this prints in a terminal, after reading it through for anything private:

```sh
wsl -d iDows -u idows --cd /home/idows/iDows -e scripts/diag.sh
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

iDows is an independent project, not affiliated with or endorsed by Apple or
Microsoft. iOS, iPhone, iPad, iPadOS, Mac, macOS, Apple Watch, watchOS, Apple TV and tvOS are trademarks
of Apple Inc.; Windows is a trademark of Microsoft Corporation.

`scripts/setup.sh` downloads the firmware from Apple's own servers to your PC. It is Apple's, under
Apple's software license, not this project's: whether you may use it this way is for you to check.
Do not pass it on.

This repository contains no firmware and no code of Apple's. `kernel/gen/` holds names of
system calls and MIG routines taken from the tables in Apple's open-source XNU;
`gpu/bundle/compat/` declares a few calls and records as those sources give them, and names
one class of the firmware's IOGPU framework, for the link.

## License

Copyright (C) 2026. 김민준.

iDows is free software: you can redistribute it and/or modify it under the terms of the
GNU General Public License as published by the Free Software Foundation, either version 3
of the License, or (at your option) any later version ([LICENSE](LICENSE)). It is
distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the
implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. Each source file
names its license on its first line (`SPDX-License-Identifier`).

[NOTICE](NOTICE) names the work iDows is based on and the other people's work in the repository,
with their notices and licenses. Contributions are under the license of the files they change,
signed off under the Developer Certificate of Origin: [CONTRIBUTING.md](CONTRIBUTING.md).
