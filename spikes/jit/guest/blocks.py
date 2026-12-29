#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later

"""Writes an arm64 program of random straight code, which prints what every block of it leaves in the
registers, the flags and memory: blocks.py SEED BLOCKS > blocks.S. One result feeds the next block, so
that what the translator knows of a register across instructions (32 bits of it, 64, a constant, a part
of a vector) is what goes wrong if anything does."""
import random
import sys

seed, blocks = int(sys.argv[1]), int(sys.argv[2])
R = random.Random(seed)
GPR = [0, 1, 2, 3, 4, 5, 6, 7, 9, 10, 11]  # few, so that they meet; x20: memory
VEC = [0, 1, 2, 3, 4, 5]
CONDS = "eq ne cs cc mi pl vs vc hi ls ge lt gt le".split()


def r(w): return f"{w}{R.choice(GPR)}"
def rz(w): return f"{w}zr" if R.random() < 0.1 else r(w)
def v(): return R.choice(VEC)
def sz(): return R.choice("wx")
def off(n): return R.randrange(0, 256 // n) * n


def mask(w):
    n = R.randrange(1, 32)
    return hex(((1 << n) - 1) << R.randrange(0, 32 - n))


def constant():
    w = sz()
    k = R.choice([0, 1, 0xffff, R.getrandbits(16)])
    return R.choice([f"mov {r(w)}, #{k}", f"movn {r(w)}, #{k}", f"movk {r(w)}, #{k}, lsl #16", f"mov {r(w)}, {rz(w)}"])


def arithmetic():
    w = sz()
    s = R.choice(["", "s"])
    return R.choice([
        lambda: f"{R.choice(['add', 'sub'])}{s} {rz(w) if s else r(w)}, {r(w)}, {rz(w)}, {R.choice(['lsl', 'lsr', 'asr'])} #{R.randrange(0, 32)}",
        lambda: f"{R.choice(['add', 'sub'])}{s} {r(w)}, {r(w)}, #{R.choice([0, 1, R.randrange(4096)])}",
        lambda: f"{R.choice(['add', 'sub'])}{s} {r('x')}, {r('x')}, {r('w')}, {R.choice(['uxtb', 'sxth', 'uxtw', 'sxtw'])} #{R.randrange(0, 5)}",
        lambda: f"{R.choice(['adc', 'sbc'])}{s} {r(w)}, {rz(w)}, {rz(w)}",
        lambda: f"{R.choice(['madd', 'msub'])} {r(w)}, {r(w)}, {r(w)}, {rz(w)}",
        lambda: f"{R.choice(['smull', 'umull'])} {r('x')}, {r('w')}, {r('w')}",
        lambda: f"{R.choice(['smulh', 'umulh'])} {r('x')}, {r('x')}, {r('x')}",
        lambda: f"{R.choice(['sdiv', 'udiv'])} {r(w)}, {r(w)}, {rz(w)}",
    ])()


def logic():
    w = sz()
    return R.choice([
        lambda: f"{R.choice(['and', 'ands', 'orr', 'eor', 'bic', 'bics', 'orn', 'eon'])} {r(w)}, {rz(w)}, {rz(w)}, {R.choice(['lsl', 'lsr', 'asr', 'ror'])} #{R.randrange(0, 32)}",
        lambda: f"{R.choice(['and', 'ands', 'orr', 'eor'])} {r(w)}, {rz(w)}, #{mask(w)}",
        lambda: f"tst {rz(w)}, {rz(w)}",
        lambda: f"{R.choice(['lsl', 'lsr', 'asr', 'ror'])} {r(w)}, {r(w)}, {rz(w)}",
        lambda: f"{R.choice(['ubfx', 'sbfx', 'bfi', 'bfxil'])} {r(w)}, {rz(w)}, #{R.randrange(0, 16)}, #{R.randrange(1, 16)}",
        lambda: f"{R.choice(['clz', 'cls', 'rbit', 'rev', 'rev16'])} {r(w)}, {r(w)}",
        lambda: f"extr {(k := w)}{R.choice(GPR)}, {r(w)}, {r(w)}, #{R.randrange(0, 32)}",
        lambda: f"{R.choice(['sxtb', 'sxth'])} {r(w)}, {r('w')}",
        lambda: f"{R.choice(['uxtb', 'uxth'])} {r('w')}, {r('w')}",
    ])()


def flags():
    w = sz()
    c = R.choice(CONDS)
    return R.choice([
        lambda: f"{R.choice(['csel', 'csinc', 'csinv', 'csneg'])} {r(w)}, {rz(w)}, {rz(w)}, {c}",
        lambda: f"{R.choice(['cset', 'csetm'])} {r(w)}, {c}",
        lambda: f"{R.choice(['ccmp', 'ccmn'])} {r(w)}, {rz(w)}, #{R.randrange(16)}, {c}",
        lambda: f"{R.choice(['cmp', 'cmn'])} {r(w)}, {rz(w)}",
        lambda: f"mrs {r('x')}, nzcv",
        lambda: f"msr nzcv, {r('x')}",
        lambda: f"fcmp d{v()}, d{v()}",
        lambda: f"fcsel d{v()}, d{v()}, d{v()}, {c}",
    ])()


def memory():
    w = sz()
    n = 8 if w == "x" else 4
    a, b = R.sample(GPR, 2)
    return R.choice([
        lambda: f"{R.choice(['ldr', 'str'])} {r(w)}, [x20, #{off(n)}]",
        lambda: f"{R.choice(['ldrb', 'strb', 'ldrh', 'strh', 'ldrsb', 'ldrsh'])} {r('w')}, [x20, #{off(2)}]",
        lambda: f"ldrsw {r('x')}, [x20, #{off(4)}]",
        lambda: f"{R.choice(['ldp', 'stp'])} {w}{a}, {w}{b}, [x20, #{off(16)}]",
        lambda: f"{R.choice(['ldr', 'str'])} {R.choice('bhs')}{v()}, [x20, #{off(4)}]",
        lambda: f"{R.choice(['ldr', 'str'])} d{v()}, [x20, #{off(8)}]",
        lambda: f"{R.choice(['ldr', 'str'])} q{v()}, [x20, #{off(16)}]",
        lambda: f"{R.choice(['ldadd', 'ldset', 'ldclr', 'ldeor', 'swp', 'ldsmax', 'ldumin'])} {r(w)}, {r(w)}, [x20]",
        lambda: f"casal {r(w)}, {r(w)}, [x20]",
        lambda: f"{R.choice(['ldar', 'stlr'])} {r(w)}, [x20]",
        lambda: f"add x21, x20, #{off(16)}\n ldr {r(w)}, [x21], #8\n str {r(w)}, [x21, #-8]!",
    ])()


def vector():
    t = R.choice(["8b", "16b", "4h", "8h", "2s", "4s"])
    a = "8b" if R.random() < 0.5 else "16b"
    p = R.choice("sd")
    return R.choice([
        lambda: f"{R.choice(['add', 'sub', 'mul', 'cmeq', 'cmhi', 'smax', 'umin'])} v{v()}.{t}, v{v()}.{t}, v{v()}.{t}",
        lambda: f"{R.choice(['and', 'orr', 'eor', 'bic', 'bsl'])} v{v()}.{a}, v{v()}.{a}, v{v()}.{a}",
        lambda: f"mov v{v()}.{a}, v{v()}.{a}",
        lambda: f"fmov {R.choice(['w', 's'])}{R.choice(VEC)}, {R.choice(['s'])}{v()}",
        lambda: f"fmov d{v()}, {r('x')}",
        lambda: f"fmov {r('x')}, d{v()}",
        lambda: f"fmov s{v()}, {r('w')}",
        lambda: f"ins v{v()}.d[{R.randrange(2)}], {r('x')}",
        lambda: f"ins v{v()}.s[{R.randrange(4)}], v{v()}.s[{R.randrange(4)}]",
        lambda: f"umov {r('x')}, v{v()}.d[1]",
        lambda: f"dup v{v()}.{t}, {r('w')}",
        lambda: f"scvtf {p}{v()}, {r(sz())}",
        lambda: f"fcvtzs {r(sz())}, {p}{v()}",
        lambda: f"scvtf v{v()}.2d, v{v()}.2d\n fadd v0.2d, v0.2d, v1.2d\n scvtf v0.2d, v0.2d",
        lambda: f"addv b{v()}, v{v()}.16b",
        lambda: f"ext v{v()}.16b, v{v()}.16b, v{v()}.16b, #{R.randrange(16)}",
    ])()


KINDS = [constant] * 2 + [arithmetic] * 4 + [logic] * 4 + [flags] * 4 + [memory] * 3 + [vector] * 3
print("// Made by spikes/jit/guest/blocks.py\n.arch armv8.2-a\n.text\n.global blocks\nblocks:")
print(" stp x29, x30, [sp, #-32]!\n stp x20, x21, [sp, #16]\n mov x20, x0\n msr nzcv, xzr\n msr fpsr, xzr")
for g in GPR:
    print(f" mov x{g}, #{R.getrandbits(16)}")
for q in VEC:
    print(f" movi v{q}.16b, #{R.getrandbits(8)}")
for n in range(blocks):
    print(f" bl block{n}\n mov w12, #{n & 0xffff}\n bl record")
print(" ldp x20, x21, [sp, #16]\n ldp x29, x30, [sp], #32\n ret")
print("""record:                           // x20: memory, and after it the registers for report()
 str x30, [x20, #1000]
 stp x0, x1, [x20, #256]\n stp x2, x3, [x20, #272]\n stp x4, x5, [x20, #288]\n stp x6, x7, [x20, #304]
 stp x9, x10, [x20, #320]\n mrs x13, nzcv\n stp x11, x13, [x20, #336]
 stp q0, q1, [x20, #352]\n stp q2, q3, [x20, #384]\n stp q4, q5, [x20, #416]
 mov x0, x20\n mov w1, w12\n bl report
 ldp x0, x1, [x20, #256]\n ldp x2, x3, [x20, #272]\n ldp x4, x5, [x20, #288]\n ldp x6, x7, [x20, #304]
 ldp x9, x10, [x20, #320]\n ldp x11, x13, [x20, #336]\n msr nzcv, x13
 ldp q0, q1, [x20, #352]\n ldp q2, q3, [x20, #384]\n ldp q4, q5, [x20, #416]
 ldr x30, [x20, #1000]\n ret""")
for n in range(blocks):
    print(f"block{n}:")
    for _ in range(R.randrange(4, 40)):
        print(" " + R.choice(KINDS)())
        if R.random() < 0.04:  # a side way out of the block, where all is to be as it is here
            print(f" b.{R.choice(CONDS)} 1f\n {R.choice(KINDS)()}\n1:")
    print(" ret")
