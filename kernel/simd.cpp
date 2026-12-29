// SPDX-License-Identifier: GPL-3.0-or-later

#include "simd.h"

#include <immintrin.h>

#include <cmath>
#include <cstring>
#include <initializer_list>

namespace idroid::simd {
namespace {

enum : uint32_t { kInvalid = 1, kDivideByZero = 2, kOverflow = 4, kUnderflow = 8, kInexact = 16, kInputDenormal = 128, kSaturated = 1u << 27 };
enum Rounding { kNearest, kUp, kDown, kZero, kAway };
constexpr uint32_t kFz16 = 1u << 19, kFz = 1u << 24, kDefaultNan = 1u << 25;

Rounding rounding(const State& s) { return static_cast<Rounding>(s.fpcr >> 22 & 3); }

unsigned rd(uint32_t i) { return i & 31; }
unsigned rn(uint32_t i) { return i >> 5 & 31; }
unsigned rm(uint32_t i) { return i >> 16 & 31; }
bool bit(uint32_t i, unsigned n) { return i >> n & 1; }

struct Vec {
  uint64_t d[2] = {};
  template <class T> T get(unsigned i) const {
    T v;
    memcpy(&v, reinterpret_cast<const char*>(d) + i * sizeof v, sizeof v);
    return v;
  }
  template <class T> void set(unsigned i, T v) { memcpy(reinterpret_cast<char*>(d) + i * sizeof v, &v, sizeof v); }
};
Vec load(const State& s, unsigned r) { return {{s.v[r][0], s.v[r][1]}}; }
void store(State& s, unsigned r, const Vec& v) { s.v[r][0] = v.d[0], s.v[r][1] = v.d[1]; }
uint16_t scalar(const State& s, unsigned r) { return static_cast<uint16_t>(s.v[r][0]); }
void set_scalar(State& s, unsigned r, uint64_t v) { s.v[r][0] = v, s.v[r][1] = 0; }

// ---- half precision: values are doubles, which hold every half, and every sum, difference and
// product of two, exactly ----

constexpr uint16_t kNan = 0x7e00, kInf = 0x7c00, kMax = 0x7bff, kSign = 0x8000;
bool is_nan(uint16_t h) { return (h & 0x7fff) > kInf; }
bool is_signaling(uint16_t h) { return is_nan(h) && !(h & 0x200); }
bool is_inf(uint16_t h) { return (h & 0x7fff) == kInf; }

uint16_t flushed(const State& s, uint16_t h) { return s.fpcr & kFz16 && !(h & 0x7c00) ? h & kSign : h; }

double value(uint16_t h) {
  const int e = h >> 10 & 31, m = h & 0x3ff;
  const double v = e == 31 ? INFINITY : e ? std::ldexp(m + 1024, e - 25) : std::ldexp(m, -24);
  return h & kSign ? -v : v;
}

uint16_t quiet(State& s, uint16_t h) {
  if (is_signaling(h)) s.fpsr |= kInvalid;
  return s.fpcr & kDefaultNan ? kNan : h | 0x200;
}
uint16_t invalid(State& s) {
  s.fpsr |= kInvalid;
  return kNan;
}
// The result where an operand is not a number: the first that is signaling, else the first.
template <class... H>
bool any_nan(State& s, uint16_t& out, H... of) {
  for (const uint16_t h : {of...})
    if (is_signaling(h)) return out = quiet(s, h), true;
  for (const uint16_t h : {of...})
    if (is_nan(h)) return out = quiet(s, h), true;
  return false;
}

// v, which is not zero, or v and a little: `more` is the sign of what the true value has beyond v.
uint16_t round_half(State& s, double v, double more = 0) {
  const uint16_t sign = std::signbit(v) ? kSign : 0;
  if (sign) v = -v, more = -more;
  int e = std::ilogb(v);
  if (more < 0 && std::ldexp(1.0, e) == v) --e;  // just below a power of two
  if (e < -14 && s.fpcr & kFz16) {
    s.fpsr |= kUnderflow;
    return sign;
  }
  const bool tiny = e < -14;
  const int quantum = (tiny ? -14 : e) - 10;
  const double units = std::ldexp(v, -quantum), whole = std::floor(units);
  auto n = static_cast<uint32_t>(std::fmin(whole, 1e9));
  double rest = units - whole;
  if (more < 0 && rest == 0) --n, rest = 0.75;  // (between a half and one is all that counts)
  const bool inexact = rest != 0 || more != 0;
  bool up = false;
  switch (rounding(s)) {
    case kNearest: up = rest > 0.5 || (rest == 0.5 && (more > 0 || (more == 0 && n & 1))); break;
    case kUp: up = inexact && !sign; break;
    case kDown: up = inexact && sign; break;
    default: break;
  }
  if (up) ++n;
  uint32_t bits = n >= 1024 ? static_cast<uint32_t>(quantum + 25) * 1024 + (n - 1024) : n;
  if (e > 15 || bits >= kInf) {
    s.fpsr |= kOverflow | kInexact;
    const Rounding r = rounding(s);
    return sign | (r == kNearest || (r == kUp && !sign) || (r == kDown && sign) ? kInf : kMax);
  }
  if (inexact) s.fpsr |= kInexact | (tiny ? kUnderflow : 0u);
  return static_cast<uint16_t>(sign | bits);
}

uint16_t zero_sum(const State& s) { return rounding(s) == kDown ? kSign : 0; }

uint16_t add(State& s, uint16_t a, uint16_t b) {
  a = flushed(s, a), b = flushed(s, b);
  uint16_t nan;
  if (any_nan(s, nan, a, b)) return nan;
  if (is_inf(a)) return is_inf(b) && a != b ? invalid(s) : a;
  if (is_inf(b)) return b;
  const double sum = value(a) + value(b);
  if (sum == 0) return !((a | b) & 0x7fff) && a == b ? a : zero_sum(s);
  return round_half(s, sum);
}
uint16_t negated(uint16_t h) { return h ^ kSign; }
uint16_t sub(State& s, uint16_t a, uint16_t b) { return add(s, a, is_nan(b) ? b : negated(b)); }
uint16_t abd(State& s, uint16_t a, uint16_t b) { return sub(s, a, b) & 0x7fff; }

uint16_t product(State& s, uint16_t a, uint16_t b, bool extended) {
  a = flushed(s, a), b = flushed(s, b);
  uint16_t nan;
  if (any_nan(s, nan, a, b)) return nan;
  const uint16_t sign = (a ^ b) & kSign;
  const bool za = !(a & 0x7fff), zb = !(b & 0x7fff);
  if ((is_inf(a) && zb) || (is_inf(b) && za)) return extended ? sign | 0x4000 : invalid(s);
  if (is_inf(a) || is_inf(b)) return sign | kInf;
  if (za || zb) return sign;
  return round_half(s, value(a) * value(b));
}
uint16_t mul(State& s, uint16_t a, uint16_t b) { return product(s, a, b, false); }
uint16_t mulx(State& s, uint16_t a, uint16_t b) { return product(s, a, b, true); }

uint16_t div(State& s, uint16_t a, uint16_t b) {
  a = flushed(s, a), b = flushed(s, b);
  uint16_t nan;
  if (any_nan(s, nan, a, b)) return nan;
  const uint16_t sign = (a ^ b) & kSign;
  const bool za = !(a & 0x7fff), zb = !(b & 0x7fff);
  if ((is_inf(a) && is_inf(b)) || (za && zb)) return invalid(s);
  if (is_inf(a)) return sign | kInf;
  if (zb) {
    s.fpsr |= kDivideByZero;
    return sign | kInf;
  }
  if (is_inf(b) || za) return sign;
  const double q = value(a) / value(b), left = std::fma(-q, value(b), value(a));
  return round_half(s, q, value(b) < 0 ? -left : left);
}

uint16_t square_root(State& s, uint16_t a) {
  a = flushed(s, a);
  uint16_t nan;
  if (any_nan(s, nan, a)) return nan;
  if (!(a & 0x7fff) || a == kInf) return a;
  if (a & kSign) return invalid(s);
  const double r = std::sqrt(value(a));
  return round_half(s, r, std::fma(-r, r, value(a)));
}

uint16_t mul_add(State& s, uint16_t c, uint16_t a, uint16_t b) {
  a = flushed(s, a), b = flushed(s, b), c = flushed(s, c);
  const bool za = !(a & 0x7fff), zb = !(b & 0x7fff);
  const bool no_product = (is_inf(a) && zb) || (is_inf(b) && za);
  uint16_t nan;
  if (any_nan(s, nan, c, a, b)) {
    if (is_nan(c) && !is_signaling(c) && no_product) return invalid(s);
    return nan;
  }
  const uint16_t sign = (a ^ b) & kSign;
  const bool inf = is_inf(a) || is_inf(b);
  if (no_product || (inf && is_inf(c) && (c & kSign) != sign)) return invalid(s);
  if (is_inf(c)) return c;
  if (inf) return sign | kInf;
  const double p = value(a) * value(b), q = value(c), sum = p + q;
  if (sum == 0) return (za || zb) && !(c & 0x7fff) && (c & kSign) == sign ? c : zero_sum(s);
  const double from = sum - p, more = (p - (sum - from)) + (q - from);
  return round_half(s, sum, more);
}

uint16_t larger(State& s, uint16_t a, uint16_t b, bool max, bool number) {
  a = flushed(s, a), b = flushed(s, b);
  if (number && is_nan(a) != is_nan(b)) {  // one that is not a number loses, if it is quiet
    if (is_nan(a) && !is_signaling(a)) a = max ? kSign | kInf : kInf;
    else if (is_nan(b) && !is_signaling(b)) b = max ? kSign | kInf : kInf;
  }
  uint16_t nan;
  if (any_nan(s, nan, a, b)) return nan;
  const double x = value(a), y = value(b);
  if (x == 0 && y == 0) return max ? a & b : a | b;
  return (max ? x > y : x < y) ? a : b;
}
uint16_t max(State& s, uint16_t a, uint16_t b) { return larger(s, a, b, true, false); }
uint16_t min(State& s, uint16_t a, uint16_t b) { return larger(s, a, b, false, false); }
uint16_t maxnm(State& s, uint16_t a, uint16_t b) { return larger(s, a, b, true, true); }
uint16_t minnm(State& s, uint16_t a, uint16_t b) { return larger(s, a, b, false, true); }

template <class Compare>
uint16_t compare(State& s, uint16_t a, uint16_t b, bool quiet_equal, Compare holds) {
  a = flushed(s, a), b = flushed(s, b);
  if (is_nan(a) || is_nan(b)) {
    if (!quiet_equal || is_signaling(a) || is_signaling(b)) s.fpsr |= kInvalid;
    return 0;
  }
  return holds(value(a), value(b)) ? 0xffff : 0;
}
uint16_t cmeq(State& s, uint16_t a, uint16_t b) { return compare(s, a, b, true, [](double x, double y) { return x == y; }); }
uint16_t cmge(State& s, uint16_t a, uint16_t b) { return compare(s, a, b, false, [](double x, double y) { return x >= y; }); }
uint16_t cmgt(State& s, uint16_t a, uint16_t b) { return compare(s, a, b, false, [](double x, double y) { return x > y; }); }
uint16_t acge(State& s, uint16_t a, uint16_t b) { return cmge(s, a & 0x7fff, b & 0x7fff); }
uint16_t acgt(State& s, uint16_t a, uint16_t b) { return cmgt(s, a & 0x7fff, b & 0x7fff); }

// ---- half precision and integers ----

uint16_t from_integer(State& s, uint64_t bits, bool is_signed, int fraction) {
  if (!bits) return 0;
  const bool negative = is_signed && static_cast<int64_t>(bits) < 0;
  const uint64_t m = negative ? 0 - bits : bits;
  const uint64_t top = m >> 53 ? m & ~0x7ffull : m;  // what a double holds
  const double v = std::ldexp(static_cast<double>(top), -fraction), more = m != top;
  return round_half(s, negative ? -v : v, negative ? -more : more);
}

uint64_t to_integer(State& s, uint16_t h, bool is_unsigned, unsigned size, Rounding r, int fraction = 0) {
  h = flushed(s, h);
  const uint64_t mask = size == 64 ? ~0ull : (1ull << size) - 1;
  if (is_nan(h)) {
    s.fpsr |= kInvalid;
    return 0;
  }
  const double exact = std::ldexp(value(h), fraction);
  double v = std::floor(exact);
  const double rest = is_inf(h) ? 0 : exact - v;
  switch (r) {
    case kNearest: if (rest > 0.5 || (rest == 0.5 && std::fmod(v, 2) != 0)) v += 1; break;
    case kAway: if (rest > 0.5 || (rest == 0.5 && v >= 0)) v += 1; break;
    case kUp: if (rest > 0) v += 1; break;
    case kZero: if (rest > 0 && v < 0) v += 1; break;
    case kDown: break;
  }
  const double lo = is_unsigned ? 0 : -std::ldexp(1.0, size - 1), end = std::ldexp(1.0, is_unsigned ? size : size - 1);
  if (v < lo || v >= end) {
    s.fpsr |= kInvalid;
    return (v < lo ? is_unsigned ? 0 : 1ull << (size - 1) : is_unsigned ? mask : mask >> 1) & mask;
  }
  if (rest != 0) s.fpsr |= kInexact;
  return (v < 0 ? static_cast<uint64_t>(static_cast<int64_t>(v)) : static_cast<uint64_t>(v)) & mask;
}

// ---- half precision: vectors ----

using Binary = uint16_t (*)(State&, uint16_t, uint16_t);

unsigned lanes(uint32_t i, unsigned bytes) { return (bit(i, 30) ? 16 : 8) / bytes; }

// Vd = f(Vn, Vm) by lane; a scalar instruction (bit 28) has one
template <class F>
void by_lane(State& s, uint32_t i, F f) {
  const Vec n = load(s, rn(i)), m = load(s, rm(i));
  Vec d;
  for (unsigned k = 0, end = bit(i, 28) ? 1 : lanes(i, 2); k < end; ++k) d.set<uint16_t>(k, f(n.get<uint16_t>(k), m.get<uint16_t>(k)));
  store(s, rd(i), d);
}

Binary same_operation(uint32_t i) {
  switch ((i >> 29 & 1) << 4 | (i >> 23 & 1) << 3 | (i >> 11 & 7)) {
    case 0x00: return maxnm;
    case 0x02: return add;
    case 0x03: return mulx;
    case 0x04: return cmeq;
    case 0x06: return max;
    case 0x08: return minnm;
    case 0x0a: return sub;
    case 0x0e: return min;
    case 0x13: return mul;
    case 0x14: return cmge;
    case 0x15: return acge;
    case 0x17: return div;
    case 0x1a: return abd;
    case 0x1c: return cmgt;
    case 0x1d: return acgt;
    default: return nullptr;
  }
}
Binary scalar_same_operation(uint32_t i) {
  const Binary f = same_operation(i);
  return f == mulx || f == cmeq || f == cmge || f == acge || f == abd || f == cmgt || f == acgt ? f : nullptr;
}
void three_same(State& s, uint32_t i) {
  const Binary f = same_operation(i);
  by_lane(s, i, [&](uint16_t a, uint16_t b) { return f(s, a, b); });
}

void fmla(State& s, uint32_t i) {
  const Vec n = load(s, rn(i)), m = load(s, rm(i));
  Vec d = load(s, rd(i)), out;
  for (unsigned k = 0; k < lanes(i, 2); ++k) {
    const uint16_t a = n.get<uint16_t>(k);
    out.set<uint16_t>(k, mul_add(s, d.get<uint16_t>(k), bit(i, 23) ? negated(a) : a, m.get<uint16_t>(k)));
  }
  store(s, rd(i), out);
}

Binary pair_operation(uint32_t i) {
  switch ((i >> 23 & 1) << 3 | (i >> 11 & 7)) {
    case 0x0: return maxnm;
    case 0x2: return add;
    case 0x6: return max;
    case 0x8: return minnm;
    case 0xe: return min;
    default: return nullptr;
  }
}
void pairwise(State& s, uint32_t i) {
  const Vec n = load(s, rn(i)), m = load(s, rm(i));
  const Binary f = pair_operation(i);
  Vec d;
  const unsigned count = lanes(i, 2);
  for (unsigned k = 0; k < count; ++k) {
    const Vec& from = k < count / 2 ? n : m;
    const unsigned at = 2 * (k % (count / 2));
    d.set<uint16_t>(k, f(s, from.get<uint16_t>(at), from.get<uint16_t>(at + 1)));
  }
  store(s, rd(i), d);
}

Binary across_operation(uint32_t i, bool pair) {
  switch ((i >> 23 & 1) << 5 | (i >> 12 & 31)) {
    case 0x0c: return maxnm;
    case 0x0d: return pair ? add : nullptr;
    case 0x0f: return max;
    case 0x2c: return minnm;
    case 0x2f: return min;
    default: return nullptr;
  }
}
uint16_t reduce(State& s, const Vec& v, Binary f, unsigned lo, unsigned count) {
  if (count == 1) return v.get<uint16_t>(lo);
  const uint16_t a = reduce(s, v, f, lo, count / 2);
  return f(s, a, reduce(s, v, f, lo + count / 2, count / 2));
}
void scalar_pair(State& s, uint32_t i) {
  set_scalar(s, rd(i), reduce(s, load(s, rn(i)), across_operation(i, true), 0, 2));
}
void across(State& s, uint32_t i) {
  set_scalar(s, rd(i), reduce(s, load(s, rn(i)), across_operation(i, false), 0, lanes(i, 2)));
}

// Two-register miscellaneous: comparisons with zero, conversions, the square root
constexpr uint32_t misc(uint32_t i) { return (i >> 29 & 1) << 6 | (i >> 23 & 1) << 5 | (i >> 12 & 31); }
bool misc_known(uint32_t i, bool scalar) {
  switch (misc(i)) {
    case 0x1a: case 0x1b: case 0x1c: case 0x1d: case 0x2c: case 0x2d: case 0x2e: case 0x3a: case 0x3b:
    case 0x5a: case 0x5b: case 0x5c: case 0x5d: case 0x6c: case 0x6d: case 0x7a: case 0x7b: return true;
    case 0x7f: return !scalar;
    default: return false;
  }
}
void two_misc(State& s, uint32_t i) {
  const Vec n = load(s, rn(i));
  Vec d;
  const auto integer = [&](uint16_t a, Rounding r) { return static_cast<uint16_t>(to_integer(s, a, bit(i, 29), 16, r)); };
  const auto f = [&](uint16_t a) -> uint16_t {
    switch (misc(i)) {
      case 0x1a: case 0x5a: return integer(a, kNearest);
      case 0x1b: case 0x5b: return integer(a, kDown);
      case 0x1c: case 0x5c: return integer(a, kAway);
      case 0x3a: case 0x7a: return integer(a, kUp);
      case 0x3b: case 0x7b: return integer(a, kZero);
      case 0x1d: return from_integer(s, static_cast<uint64_t>(int64_t{static_cast<int16_t>(a)}), true, 0);
      case 0x5d: return from_integer(s, a, false, 0);
      case 0x2c: return cmgt(s, a, 0);
      case 0x2d: return cmeq(s, a, 0);
      case 0x2e: return cmgt(s, 0, a);
      case 0x6c: return cmge(s, a, 0);
      case 0x6d: return cmge(s, 0, a);
      default: return square_root(s, a);
    }
  };
  for (unsigned k = 0, end = bit(i, 28) ? 1 : lanes(i, 2); k < end; ++k) d.set<uint16_t>(k, f(n.get<uint16_t>(k)));
  store(s, rd(i), d);
}

void fixed_point(State& s, uint32_t i) {  // SCVTF, UCVTF, FCVTZS, FCVTZU #fbits
  const Vec n = load(s, rn(i));
  Vec d;
  const int fraction = 32 - static_cast<int>(i >> 16 & 31);
  for (unsigned k = 0, end = bit(i, 28) ? 1 : lanes(i, 2); k < end; ++k) {
    const auto a = n.get<uint16_t>(k);
    const bool is_unsigned = bit(i, 29);
    d.set<uint16_t>(k, bit(i, 11) ? static_cast<uint16_t>(to_integer(s, a, is_unsigned, 16, kZero, fraction))
                       : is_unsigned ? from_integer(s, a, false, fraction)
                                     : from_integer(s, static_cast<uint64_t>(int64_t{static_cast<int16_t>(a)}), true, fraction));
  }
  store(s, rd(i), d);
}

unsigned h_index(uint32_t i) { return bit(i, 11) << 2 | bit(i, 21) << 1 | bit(i, 20); }

void by_element(State& s, uint32_t i) {  // FMLA, FMLS, FMUL, FMULX
  const Vec n = load(s, rn(i)), acc = load(s, rd(i));
  const auto m = load(s, i >> 16 & 15).get<uint16_t>(h_index(i));
  Vec d;
  for (unsigned k = 0, end = bit(i, 28) ? 1 : lanes(i, 2); k < end; ++k) {
    const auto a = n.get<uint16_t>(k);
    d.set<uint16_t>(k, bit(i, 15) ? product(s, a, m, bit(i, 29)) : mul_add(s, acc.get<uint16_t>(k), bit(i, 14) ? negated(a) : a, m));
  }
  store(s, rd(i), d);
}

void complex_mul_add(State& s, const Vec& n, const Vec& m, uint32_t i, unsigned rotation, int index) {
  const Vec acc = load(s, rd(i));
  Vec d;
  for (unsigned k = 0; k < lanes(i, 4); ++k) {
    const unsigned at = 2 * (index < 0 ? k : static_cast<unsigned>(index));
    const uint16_t re = m.get<uint16_t>(at), im = m.get<uint16_t>(at + 1);
    const uint16_t e2 = n.get<uint16_t>(2 * k + (rotation & 1));
    uint16_t to_re = rotation & 1 ? im : re, to_im = rotation & 1 ? re : im;
    if (rotation == 1 || rotation == 2) to_re = negated(to_re);
    if (rotation == 2 || rotation == 3) to_im = negated(to_im);
    d.set<uint16_t>(2 * k, mul_add(s, acc.get<uint16_t>(2 * k), e2, to_re));
    d.set<uint16_t>(2 * k + 1, mul_add(s, acc.get<uint16_t>(2 * k + 1), e2, to_im));
  }
  store(s, rd(i), d);
}
void fcmla(State& s, uint32_t i) { complex_mul_add(s, load(s, rn(i)), load(s, rm(i)), i, i >> 11 & 3, -1); }
void fcmla_element(State& s, uint32_t i) {
  complex_mul_add(s, load(s, rn(i)), load(s, rm(i)), i, i >> 13 & 3, bit(i, 11) << 1 | bit(i, 21));
}
void fcadd(State& s, uint32_t i) {
  const Vec n = load(s, rn(i)), m = load(s, rm(i));
  Vec d;
  for (unsigned k = 0; k < lanes(i, 4); ++k) {
    uint16_t re = m.get<uint16_t>(2 * k + 1), im = m.get<uint16_t>(2 * k);
    (bit(i, 12) ? im : re) ^= kSign;
    d.set<uint16_t>(2 * k, add(s, n.get<uint16_t>(2 * k), re));
    d.set<uint16_t>(2 * k + 1, add(s, n.get<uint16_t>(2 * k + 1), im));
  }
  store(s, rd(i), d);
}

// ---- half precision: scalars ----

Binary two_source_operation(uint32_t i) {
  constexpr Binary kOperations[] = {mul, div, add, sub, max, min, maxnm, minnm, mul};
  return (i >> 12 & 15) < 9 ? kOperations[i >> 12 & 15] : nullptr;
}
void two_source(State& s, uint32_t i) {
  uint16_t r = two_source_operation(i)(s, scalar(s, rn(i)), scalar(s, rm(i)));
  if ((i >> 12 & 15) == 8) r = negated(r);  // FNMUL
  set_scalar(s, rd(i), r);
}
void fsqrt(State& s, uint32_t i) { set_scalar(s, rd(i), square_root(s, scalar(s, rn(i)))); }

uint32_t flags(State& s, uint16_t a, uint16_t b, bool signal) {
  a = flushed(s, a), b = flushed(s, b);
  if (is_nan(a) || is_nan(b)) {
    if (signal || is_signaling(a) || is_signaling(b)) s.fpsr |= kInvalid;
    return 0x30000000;
  }
  return value(a) == value(b) ? 0x60000000 : value(a) < value(b) ? 0x80000000 : 0x20000000;
}
void fcmp(State& s, uint32_t i) { s.nzcv = flags(s, scalar(s, rn(i)), bit(i, 3) ? 0 : scalar(s, rm(i)), bit(i, 4)); }

bool holds(uint32_t nzcv, unsigned condition) {
  const bool n = nzcv >> 31 & 1, z = nzcv >> 30 & 1, c = nzcv >> 29 & 1, v = nzcv >> 28 & 1;
  const bool base[] = {z, c, n, v, c && !z, n == v, n == v && !z, true};
  return condition >= 14 || base[condition >> 1] != (condition & 1);
}
void fccmp(State& s, uint32_t i) {
  s.nzcv = holds(s.nzcv, i >> 12 & 15) ? flags(s, scalar(s, rn(i)), scalar(s, rm(i)), bit(i, 4)) : (i & 15) << 28;
}
void fcsel(State& s, uint32_t i) { set_scalar(s, rd(i), scalar(s, holds(s.nzcv, i >> 12 & 15) ? rn(i) : rm(i))); }

void set_general(State& s, uint32_t i, uint64_t v) { if (rd(i) != 31) s.x[rd(i)] = v; }
uint64_t general(State& s, uint32_t i) {
  const uint64_t v = rn(i) == 31 ? 0 : s.x[rn(i)];
  return bit(i, 31) ? v : static_cast<uint32_t>(v);
}
void convert_general(State& s, uint32_t i, Rounding r, int fraction) {
  const unsigned size = bit(i, 31) ? 64 : 32;
  const bool is_unsigned = bit(i, 16);
  if (bit(i, 17)) {
    uint64_t v = general(s, i);
    if (!is_unsigned && size == 32) v = static_cast<uint64_t>(int64_t{static_cast<int32_t>(v)});
    set_scalar(s, rd(i), from_integer(s, v, !is_unsigned, fraction));
  } else {
    set_general(s, i, to_integer(s, scalar(s, rn(i)), is_unsigned, size, r, fraction));
  }
}
bool integer_known(uint32_t i) {
  const unsigned mode = i >> 19 & 3, operation = i >> 16 & 7;
  return operation < 2 || (mode == 0 && operation < 6);
}
void integer(State& s, uint32_t i) {
  constexpr Rounding kModes[] = {kNearest, kUp, kDown, kZero};
  convert_general(s, i, bit(i, 18) ? kAway : kModes[i >> 19 & 3], 0);
}
bool fixed_known(uint32_t i) {
  const unsigned what = i >> 16 & 31;  // the mode, then the operation
  return (what == 2 || what == 3 || what == 24 || what == 25) && (bit(i, 31) || bit(i, 15));
}
void fixed(State& s, uint32_t i) { convert_general(s, i, kZero, 64 - static_cast<int>(i >> 10 & 63)); }

// ---- FMLAL, FMLSL: halves multiplied exactly and added to a single ----

uint32_t widened(uint16_t h) { return (h & kSign) << 16u | 0x7f800000u | (h & 0x3ffu) << 13; }
bool is_nan32(uint32_t f) { return (f & 0x7fffffff) > 0x7f800000; }
bool is_signaling32(uint32_t f) { return is_nan32(f) && !(f & 0x400000); }

uint32_t mul_add_long(State& s, uint32_t c, uint16_t a, uint16_t b) {
  constexpr uint32_t kNan32 = 0x7fc00000;
  a = flushed(s, a), b = flushed(s, b);
  if (s.fpcr & kFz && !(c & 0x7f800000) && c & 0x7fffff) c &= 0x80000000, s.fpsr |= kInputDenormal;
  const bool no_product = (is_inf(a) && !(b & 0x7fff)) || (is_inf(b) && !(a & 0x7fff));
  if (is_nan32(c) || is_nan(a) || is_nan(b)) {
    const bool signaling = is_signaling32(c) || is_signaling(a) || is_signaling(b);
    if (signaling) s.fpsr |= kInvalid;
    if (no_product && !is_signaling32(c)) return s.fpsr |= kInvalid, kNan32;
    if (s.fpcr & kDefaultNan) return kNan32;
    const uint32_t first = is_signaling32(c) ? c : is_signaling(a) ? widened(a) : is_signaling(b) ? widened(b)
                           : is_nan32(c)     ? c : is_nan(a) ? widened(a) : widened(b);
    return first | 0x400000;
  }
  constexpr unsigned kHostRounding[] = {_MM_ROUND_NEAREST, _MM_ROUND_UP, _MM_ROUND_DOWN, _MM_ROUND_TOWARD_ZERO};
  const unsigned saved = _mm_getcsr();
  _mm_setcsr(_MM_MASK_MASK | kHostRounding[rounding(s)] | (s.fpcr & kFz ? _MM_FLUSH_ZERO_ON : 0));
  float sum;
  memcpy(&sum, &c, 4);
  // (volatile: the compiler does not know the rounding mode)
  volatile float x = static_cast<float>(value(a)), y = static_cast<float>(value(b)), z = sum;
  __m128 r;
  asm volatile("vmovss %1, %0\n vfmadd213ss %3, %2, %0" : "=&x"(r) : "m"(x), "x"(_mm_set_ss(y)), "m"(z));
  const unsigned raised = _mm_getcsr();
  _mm_setcsr(saved);
  if (raised & _MM_EXCEPT_INVALID) return s.fpsr |= kInvalid, kNan32;
  if (raised & _MM_EXCEPT_OVERFLOW) s.fpsr |= kOverflow;
  if (raised & _MM_EXCEPT_UNDERFLOW) s.fpsr |= kUnderflow;
  if (raised & _MM_EXCEPT_INEXACT && !(raised & _MM_EXCEPT_UNDERFLOW && s.fpcr & kFz)) s.fpsr |= kInexact;
  return static_cast<uint32_t>(_mm_cvtsi128_si32(_mm_castps_si128(r)));
}
void fmlal(State& s, uint32_t i) {
  const bool element = bit(i, 24), upper = bit(i, 29), minus = element ? bit(i, 14) : bit(i, 23);
  const Vec n = load(s, rn(i)), m = load(s, element ? i >> 16 & 15 : rm(i)), acc = load(s, rd(i));
  Vec d;
  const unsigned count = lanes(i, 4), base = upper ? count : 0;
  for (unsigned k = 0; k < count; ++k) {
    const uint16_t a = n.get<uint16_t>(base + k), b = m.get<uint16_t>(element ? h_index(i) : base + k);
    d.set<uint32_t>(k, mul_add_long(s, acc.get<uint32_t>(k), minus ? negated(a) : a, b));
  }
  store(s, rd(i), d);
}

// ---- integers that saturate ----

using Wide = __int128;

int64_t lane(const Vec& v, unsigned size, unsigned k) {
  switch (size) {
    case 0: return v.get<int8_t>(k);
    case 1: return v.get<int16_t>(k);
    case 2: return v.get<int32_t>(k);
    default: return v.get<int64_t>(k);
  }
}
void set_lane(Vec& v, unsigned size, unsigned k, uint64_t x) {
  switch (size) {
    case 0: return v.set(k, static_cast<uint8_t>(x));
    case 1: return v.set(k, static_cast<uint16_t>(x));
    case 2: return v.set(k, static_cast<uint32_t>(x));
    default: return v.set(k, x);
  }
}
uint64_t saturated(State& s, Wide v, unsigned bits, bool is_unsigned) {
  const Wide lo = is_unsigned ? 0 : -(Wide{1} << (bits - 1)), hi = (Wide{1} << (is_unsigned ? bits : bits - 1)) - 1;
  if (v < lo || v > hi) s.fpsr |= kSaturated, v = v < lo ? lo : hi;
  return static_cast<uint64_t>(v);
}
unsigned element_index(uint32_t i, unsigned size) { return size == 1 ? h_index(i) : bit(i, 11) << 1 | bit(i, 21); }
unsigned element_register(uint32_t i, unsigned size) { return size == 1 ? i >> 16 & 15 : rm(i); }

void sqrdmlah(State& s, uint32_t i) {
  const bool element = bit(i, 24), minus = bit(i, element ? 13 : 11);
  const unsigned size = i >> 22 & 3, bits = 8u << size;
  const Vec n = load(s, rn(i)), m = load(s, element ? element_register(i, size) : rm(i)), acc = load(s, rd(i));
  Vec d;
  for (unsigned k = 0, end = bit(i, 28) ? 1 : lanes(i, 1u << size); k < end; ++k) {
    const Wide product = Wide{lane(n, size, k)} * lane(m, size, element ? element_index(i, size) : k) * 2;
    const Wide sum = (Wide{lane(acc, size, k)} << bits) + (minus ? -product : product) + (Wide{1} << (bits - 1));
    set_lane(d, size, k, saturated(s, sum >> bits, bits, false));
  }
  store(s, rd(i), d);
}

void sqdml(State& s, uint32_t i) {  // SQDMLAL, SQDMLSL, SQDMULL
  const bool element = bit(i, 24), one = bit(i, 28);
  const unsigned size = i >> 22 & 3, bits = 16u << size, what = element ? i >> 14 & 3 : i >> 13 & 3;  // 0 plus, 1 minus, 2 alone
  const Vec n = load(s, rn(i)), m = load(s, element ? element_register(i, size) : rm(i)), acc = load(s, rd(i));
  Vec d;
  const unsigned count = one ? 1 : 8u >> size, base = !one && bit(i, 30) ? count : 0;
  for (unsigned k = 0; k < count; ++k) {
    const Wide product = Wide{lane(n, size, base + k)} * lane(m, size, element ? element_index(i, size) : base + k) * 2;
    auto r = static_cast<int64_t>(saturated(s, product, bits, false));
    if (what != 2) {
      if (bits == 32) r = static_cast<int32_t>(r);
      const Wide a = lane(acc, size + 1, k);
      r = static_cast<int64_t>(saturated(s, what == 1 ? a - r : a + r, bits, false));
    }
    set_lane(d, size + 1, k, static_cast<uint64_t>(r));
  }
  store(s, rd(i), d);
}

void qrshl(State& s, uint32_t i) {  // SQRSHL, UQRSHL
  const unsigned size = i >> 22 & 3, bits = 8u << size;
  const bool is_unsigned = bit(i, 29);
  const uint64_t mask = bits == 64 ? ~0ull : (1ull << bits) - 1;
  const Vec n = load(s, rn(i)), m = load(s, rm(i));
  Vec d;
  for (unsigned k = 0, end = bit(i, 28) ? 1 : lanes(i, 1u << size); k < end; ++k) {
    const int shift = static_cast<int8_t>(lane(m, size, k));
    Wide v = lane(n, size, k);
    if (is_unsigned) v = static_cast<uint64_t>(v) & mask;
    if (shift < 0) v = -shift > 65 ? 0 : (v + (Wide{1} << (-shift - 1))) >> -shift;
    else if (shift >= 63 && v != 0) v = v < 0 ? -(Wide{1} << 100) : Wide{1} << 100;
    else v = v * (Wide{1} << (shift > 62 ? 0 : shift));
    set_lane(d, size, k, saturated(s, v, bits, is_unsigned));
  }
  store(s, rd(i), d);
}

void qrshrn(State& s, uint32_t i) {  // scalar SQRSHRN, UQRSHRN, SQRSHRUN
  const unsigned imm = i >> 16 & 127, size = 31 - __builtin_clz(imm >> 3), bits = 8u << size, shift = 2 * bits - imm;
  const bool to_unsigned = bit(i, 29), from_unsigned = to_unsigned && bit(i, 12);
  Wide v = lane(load(s, rn(i)), size + 1, 0);
  if (from_unsigned) v = static_cast<uint64_t>(v) & (bits == 32 ? ~0ull : (1ull << 2 * bits) - 1);
  const uint64_t r = saturated(s, (v + (Wide{1} << (shift - 1))) >> shift, bits, to_unsigned);
  set_scalar(s, rd(i), r & ((1ull << bits) - 1));
}

// ---- matrices of bytes ----

int byte(const Vec& v, unsigned k, bool is_unsigned) { return is_unsigned ? v.get<uint8_t>(k) : v.get<int8_t>(k); }

void matrix_multiply(State& s, uint32_t i) {  // SMMLA, UMMLA, USMMLA
  const Vec n = load(s, rn(i)), m = load(s, rm(i));
  Vec d = load(s, rd(i));
  const bool un = bit(i, 29) || bit(i, 11), um = bit(i, 29);
  for (unsigned k = 0; k < 4; ++k) {
    uint32_t sum = d.get<uint32_t>(k);
    for (unsigned j = 0; j < 8; ++j) sum += static_cast<uint32_t>(byte(n, (k & 2) * 4 + j, un) * byte(m, (k & 1) * 8 + j, um));
    d.set(k, sum);
  }
  store(s, rd(i), d);
}

void mixed_dot(State& s, uint32_t i) {  // USDOT, SUDOT
  const Vec n = load(s, rn(i)), m = load(s, rm(i)), acc = load(s, rd(i));
  const bool element = !bit(i, 15) || bit(i, 14), un = !element || bit(i, 23);
  Vec d;
  for (unsigned k = 0; k < lanes(i, 4); ++k) {
    uint32_t sum = acc.get<uint32_t>(k);
    const unsigned at = 4 * (element ? element_index(i, 2) : k);
    for (unsigned j = 0; j < 4; ++j) sum += static_cast<uint32_t>(byte(n, 4 * k + j, un) * byte(m, at + j, !un));
    d.set(k, sum);
  }
  store(s, rd(i), d);
}

// ---- single and double precision to integers ----

// FJCVTZS truncates modulo 2^32. Z says whether the conversion was exact, which it is not of
// negative zero.
void jscvt(State& s, uint32_t i) {
  const uint64_t bits = s.v[rn(i)][0], fraction = bits & ((1ull << 52) - 1);
  const unsigned exponent = bits >> 52 & 0x7ff;
  const bool negative = bits >> 63;
  uint32_t result = 0, raised = 0;
  bool exact = bits == 0;
  if (exponent == 0x7ff) {
    raised = kInvalid;
  } else if (exponent < 1023) {
    if (!exponent && fraction && s.fpcr & kFz) raised = kInputDenormal, exact = !negative;
    else if (exponent || fraction) raised = kInexact;
  } else {
    const unsigned shift = exponent - 1023;
    const uint64_t significand = 1ull << 52 | fraction;
    uint64_t magnitude = 0;
    bool integral = true;
    if (shift < 52) {
      magnitude = significand >> (52 - shift);
      integral = !(significand & ((1ull << (52 - shift)) - 1));
    } else if (shift < 84) {
      magnitude = significand << (shift - 52);
    }
    result = static_cast<uint32_t>(negative ? 0 - magnitude : magnitude);
    const bool in_range = shift <= 31 && magnitude <= (negative ? 0x80000000ull : 0x7fffffffull);
    raised = !in_range ? kInvalid : !integral ? kInexact : 0u;
    exact = !raised;
  }
  s.fpsr |= raised;
  if (rd(i) != 31) s.x[rd(i)] = result;
  s.nzcv = exact ? 1u << 30 : 0;
}

// FRINT{32,64}{Z,X}: to an integral value that fits a 32- or 64-bit integer, toward zero or as FPCR
// says. What is not a number or does not fit gives the most negative such integer.
template <class T>
T round_to_fit(State& s, T v, bool wide, bool toward_zero) {
  constexpr unsigned kDigits = sizeof(T) == 8 ? 52 : 23;
  if (s.fpcr & kFz && v != 0 && std::fabs(v) < std::ldexp(T{1}, sizeof(T) == 8 ? -1022 : -126)) s.fpsr |= kInputDenormal, v = std::copysign(T{0}, v);
  T r = std::trunc(v);
  const T rest = std::fabs(v - r), one = std::copysign(T{1}, v);
  if (!toward_zero && rest != 0 && std::fabs(v) < std::ldexp(T{1}, kDigits)) switch (rounding(s)) {
    case kNearest: if (rest > T{0.5} || (rest == T{0.5} && std::fmod(r, T{2}) != 0)) r += one; break;
    case kUp: if (v > 0) r += one; break;
    case kDown: if (v < 0) r += one; break;
    default: break;
  }
  const T limit = std::ldexp(T{1}, wide ? 63 : 31);
  if (std::isnan(v) || r < -limit || r >= limit) return s.fpsr |= kInvalid, -limit;
  if (r != v) s.fpsr |= kInexact;
  return std::copysign(r, v);
}
template <class T>
void round_lanes(State& s, uint32_t i, unsigned count, bool wide, bool toward_zero) {
  const Vec n = load(s, rn(i));
  Vec d;
  for (unsigned k = 0; k < count; ++k) d.set(k, round_to_fit(s, n.get<T>(k), wide, toward_zero));
  store(s, rd(i), d);
}
void frint_scalar(State& s, uint32_t i) {
  (bit(i, 22) ? round_lanes<double> : round_lanes<float>)(s, i, 1, bit(i, 16), !bit(i, 15));
}
void frint_vector(State& s, uint32_t i) {
  const bool dbl = bit(i, 22);
  (dbl ? round_lanes<double> : round_lanes<float>)(s, i, lanes(i, dbl ? 8 : 4), bit(i, 12), !bit(i, 29));
}

void setf(State& s, uint32_t i) {  // SETF8, SETF16
  const unsigned bits = bit(i, 14) ? 16 : 8;
  const auto v = static_cast<uint32_t>(rn(i) == 31 ? 0 : s.x[rn(i)]);
  const uint32_t negative = v >> (bits - 1) & 1, zero = !(v & ((1u << bits) - 1)), overflow = (v >> bits & 1) ^ negative;
  s.nzcv = (s.nzcv & 1u << 29) | negative << 31 | zero << 30 | overflow << 28;
}

}  // namespace

Instruction find(uint32_t i) {
  const auto is = [i](uint32_t mask, uint32_t want) { return (i & mask) == want; };
  const unsigned size = i >> 22 & 3;
  // half precision, vectors
  if (is(0x9f60c400, 0x0e400400)) {
    if (same_operation(i)) return three_same;
    if (!bit(i, 29) && (i >> 11 & 7) == 1) return fmla;
    return bit(i, 29) && pair_operation(i) ? pairwise : nullptr;
  }
  if (is(0xdf60c400, 0x5e400400)) return scalar_same_operation(i) ? three_same : nullptr;
  if (is(0x9f7e0c00, 0x0e780800)) return misc_known(i, false) ? two_misc : nullptr;
  if (is(0xdf7e0c00, 0x5e780800)) return misc_known(i, true) ? two_misc : nullptr;
  if (is(0xff7e0c00, 0x5e300800)) return across_operation(i, true) ? scalar_pair : nullptr;
  if (is(0xbf7e0c00, 0x0e300800)) return across_operation(i, false) ? across : nullptr;
  if (is(0x8ff0e400, 0x0f10e400) && (bit(i, 11) == bit(i, 12)) && (!bit(i, 28) || bit(i, 30))) return fixed_point;
  if (is(0x8fc00400, 0x0f000000) && (!bit(i, 28) || bit(i, 30))) {
    const unsigned operation = i >> 12 & 15;
    if (operation == 9 || (!bit(i, 29) && !bit(i, 28) && (operation == 1 || operation == 5))) return by_element;
  }
  if (is(0xbfe0e400, 0x2e40c400)) return fcmla;
  if (is(0xbfe0ec00, 0x2e40e400)) return fcadd;
  if (is(0xbfc09400, 0x2f401000) && (bit(i, 30) || !bit(i, 11))) return fcmla_element;
  // half precision, scalars
  if (is(0xffe00c00, 0x1ee00800)) return two_source_operation(i) ? two_source : nullptr;
  if (is(0xfffffc00, 0x1ee1c000)) return fsqrt;
  if (is(0xffe0fc07, 0x1ee02000)) return fcmp;
  if (is(0xffe00c00, 0x1ee00400)) return fccmp;
  if (is(0xffe00c00, 0x1ee00c00)) return fcsel;
  if (is(0x7fe0fc00, 0x1ee00000)) return integer_known(i) ? integer : nullptr;
  if (is(0x7fe00000, 0x1ec00000)) return fixed_known(i) ? fixed : nullptr;
  // to single precision
  if (is(0xbf60fc00, 0x0e20ec00) || is(0xbf60fc00, 0x2e20cc00)) return fmlal;
  if (is(0xbfc0b400, 0x0f800000) || is(0xbfc0b400, 0x2f808000)) return fmlal;
  // integers
  if (is(0xbf20f400, 0x2e008400) || is(0xff20f400, 0x7e008400)) return size == 1 || size == 2 ? sqrdmlah : nullptr;
  if (is(0xbf00d400, 0x2f00d000) || is(0xff00d400, 0x7f00d000)) return size == 1 || size == 2 ? sqrdmlah : nullptr;
  if (is(0x9f20fc00, 0x0e205c00)) return size < 3 || bit(i, 30) ? qrshl : nullptr;
  if (is(0xdf20fc00, 0x5e205c00)) return qrshl;
  if ((is(0xbf209c00, 0x0e209000) || is(0xff209c00, 0x5e209000)) && (i >> 13 & 3) < 3) return size == 1 || size == 2 ? sqdml : nullptr;
  if ((is(0xbf003400, 0x0f003000) || is(0xff003400, 0x5f003000)) && (i >> 14 & 3) < 3) return size == 1 || size == 2 ? sqdml : nullptr;
  if (is(0xbfe0fc00, 0x0e809c00) || is(0xbfc0f400, 0x0f80f000) || is(0xbfc0f400, 0x0f00f000)) return mixed_dot;
  if (is(0xffe0fc00, 0x4e80a400) || is(0xffe0fc00, 0x6e80a400) || is(0xffe0fc00, 0x4e80ac00)) return matrix_multiply;
  if (is(0xfffffc00, 0x1e7e0000)) return jscvt;
  if (is(0xffbe7c00, 0x1e284000)) return frint_scalar;
  if (is(0x9fbfec00, 0x0e21e800) && (!bit(i, 22) || bit(i, 30))) return frint_vector;
  if (is(0xffffbc1f, 0x3a00080d)) return setf;
  if ((is(0xdf80fc00, 0x5f009c00) || is(0xff80fc00, 0x7f008c00)) && (i >> 19 & 15) && !bit(i, 22)) return qrshrn;
  return nullptr;
}

}  // namespace idroid::simd
