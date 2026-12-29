// SPDX-License-Identifier: GPL-3.0-or-later

// iOS's screen as a window of gpu-device.exe (window.cpp).
#pragma once
#include <cstdint>

// Opens it, on threads of its own. `ram` is the surfaces' memory (nullptr: pictures come over the
// link), `port` ikernel's panel link on this PC's loopback.
void show_window(const void* ram, uint64_t ram_length, int port);
