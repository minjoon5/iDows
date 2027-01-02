// SPDX-License-Identifier: GPL-3.0-or-later

// Functions of the shared cache's libsystem_platform that the host's own code does in place of their
// translation: memmove (memcpy is the same one), memset and bzero, which everything in iOS calls.
// Translated, their vector loops go by 16 bytes at a time and take several times as long.
//
// What the guest sees is the function's contract: memory, x0, and a return to x30. Where an address
// cannot be read or written, the host's code gives up and the guest's runs from its start, so that a
// fault has the instruction and the registers that iOS expects.
#pragma once
#include <cstdint>

namespace idows::routines {

using Routine = bool (*)(uint64_t* x);

// Looks the functions up by name in the shared cache mapped at `cache`. Once, before the first fork and
// before any of the cache's code is translated: a translation is for every process, and is kept.
void find(uint64_t cache);

// What does the function that begins at `pc`, null for any other address.
Routine at(uint64_t pc);

}  // namespace idows::routines
