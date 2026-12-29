// SPDX-License-Identifier: GPL-3.0-or-later

// Runs the blocks of blocks.py and prints a sum for each: what differs first is where to look. With
// an argument, a block's number, what it left.
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

void blocks(uint64_t* memory);

static int wanted = -1;
void report(const uint64_t* at, unsigned n) {
  uint64_t sum = 14695981039346656037u;
  for (int i = 0; i < 56; ++i) sum = (sum ^ at[i]) * 1099511628211u;
  printf("%u %016llx\n", n, (unsigned long long)sum);
  if ((int)n == wanted)
    for (int i = 0; i < 56; ++i) printf("  %s%d %016llx\n", i < 32 ? "memory " : i < 44 ? "general " : "vector ", i < 32 ? i : i < 44 ? i - 32 : i - 44, (unsigned long long)at[i]);
}

int main(int argc, char** argv) {
  static _Alignas(16) uint64_t memory[256];
  if (argc > 1) wanted = atoi(argv[1]);
  for (int i = 0; i < 32; ++i) memory[i] = i * 0x9E3779B97F4A7C15u;
  blocks(memory);
}
