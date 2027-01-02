// SPDX-License-Identifier: GPL-3.0-or-later

// iOS's screen as a window of gpu-device.exe (window.cpp).
#pragma once
#include <cstdint>

// Opens it, on threads of its own. `ram` is the surfaces' memory (nullptr: pictures come over the
// link), `port` ikernel's panel link on this PC's loopback. `home` is where iDows is: a WSL distribution,
// its user and the directory. The icon in the taskbar's notification area updates it (empty: does not).
struct Home { const char *distro = "", *user = "", *dir = ""; };
void show_window(const void* ram, uint64_t ram_length, int port, const Home& home);

// Takes the icon away, which Windows leaves there otherwise until the pointer is over it.
void remove_icon();

// Brings the window of a gpu-device.exe that runs to the front: 1 where there is none.
int show_running();

// A message with what is on the standard input.
int show_error();

// Asks which system to start. Exits with 10 for iOS, 11 for macOS, 12 to install macOS, 13 to update to
// `update` (a version, or empty for none), 0 for nothing.
int choose_system(bool mac_installed, const char* update);

// Runs a command of a WSL distribution in a console window of its own, which stays until a key is pressed.
int run_in_terminal(const char* distro, const char* user, const char* dir, const char* command);

// (gpu-device.cpp) Writes what the device keeps and ends the program.
[[noreturn]] void end_device();
