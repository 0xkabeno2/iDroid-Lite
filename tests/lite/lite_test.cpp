// iDroid-Lite: kernel/lite.cpp under emulation. CI runs this (static, glibc) in
// qemu-aarch64 twice:
//   -cpu cortex-a76 a76   an Armv8.2 processor, as a mid-range phone's: every Armv8.3
//                         instruction runs both raw (SIGILL -> lite::emulate) and rewritten
//                         (lite::rewrite_word, no trap), and each must give the right answer;
//   -cpu max max          a processor with JSCVT: fjcvtzs in hardware.
// Both print the fjcvtzs table; CI compares the two, so the emulation matches the hardware.
#include <signal.h>
#include <sys/mman.h>
#include <unistd.h>

#include <cmath>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <initializer_list>
#include <limits>

#include "../../kernel/lite.h"

namespace idroid {
uint32_t g_log_mask = 0;
void logf(const char*, ...) {}
}  // namespace idroid

using idroid::lite::rewrite_word;

namespace {

volatile sig_atomic_t g_traps = 0;
int g_failed = 0;

void on_sigill(int, siginfo_t*, void* ctx) {
  g_traps = g_traps + 1;
  if (!idroid::lite::emulate(static_cast<ucontext_t*>(ctx))) {
    static const char m[] = "lite_test: an instruction lite::emulate does not know\n";
    if (write(2, m, sizeof m - 1) < 0) {}
    _exit(3);
  }
}

// Encoders (Armv8.0 forms, and the Armv8.3 ones under test).
uint32_t movz(uint32_t d, uint32_t imm) { return 0xD2800000u | imm << 5 | d; }
uint32_t mov(uint32_t d, uint32_t m) { return 0xAA0003E0u | m << 16 | d; }
constexpr uint32_t kRet = 0xD65F03C0u, kRetab = 0xD65F0FFFu, kSb = 0xD50330FFu;
uint32_t braaz(uint32_t n) { return 0xD61F081Fu | n << 5; }
uint32_t blraaz(uint32_t n) { return 0xD63F081Fu | n << 5; }
uint32_t braa(uint32_t n, uint32_t m) { return 0xD71F0800u | n << 5 | m; }
uint32_t pacia(uint32_t d, uint32_t n) { return 0xDAC10000u | n << 5 | d; }
uint32_t autdzb(uint32_t d) { return 0xDAC13FE0u | d; }
uint32_t xpaci(uint32_t d) { return 0xDAC143E0u | d; }
uint32_t xpacd(uint32_t d) { return 0xDAC147E0u | d; }
uint32_t pacga(uint32_t d, uint32_t n, uint32_t m) { return 0x9AC03000u | m << 16 | n << 5 | d; }
uint32_t ldra(uint32_t t, uint32_t n, int32_t off, bool wb, bool keyb) {
  uint32_t imm = static_cast<uint32_t>(off / 8) & 0x3FF;
  return 0xF8200400u | (keyb ? 1u << 23 : 0) | (imm >> 9) << 22 | (imm & 0x1FF) << 12 | (wb ? 1u << 11 : 0) |
         n << 5 | t;
}
uint32_t adr(uint32_t d, int32_t imm) {
  uint32_t u = static_cast<uint32_t>(imm);
  return 0x10000000u | (u & 3) << 29 | ((u >> 2) & 0x7FFFF) << 5 | d;
}
constexpr uint32_t kStpFpLr = 0xA9BF7BFDu;   // stp x29, x30, [sp, #-16]!
constexpr uint32_t kLdpFpLr = 0xA8C17BFDu;   // ldp x29, x30, [sp], #16
constexpr uint32_t kFmovD0X0 = 0x9E670000u;  // fmov d0, x0
constexpr uint32_t kFjcvtzs = 0x1E7E0000u;   // fjcvtzs w0, d0
constexpr uint32_t kCsetX1Eq = 0x9A9F17E1u;  // cset x1, eq
constexpr uint32_t kOrrHi = 0xAA018000u;     // orr x0, x0, x1, lsl #32

using Fn = uint64_t (*)(uint64_t, uint64_t, uint64_t);

uint8_t* g_code;

// Puts the words into fresh code (rewritten where `rewrite`) and returns it.
Fn load(const uint32_t* w, int n, bool rewrite) {
  for (int i = 0; i < n; ++i) {
    uint32_t r = w[i];
    if (rewrite) rewrite_word(w[i], &r);
    memcpy(g_code + i * 4, &r, 4);
  }
  __builtin___clear_cache(reinterpret_cast<char*>(g_code), reinterpret_cast<char*>(g_code + n * 4));
  return reinterpret_cast<Fn>(g_code);
}

void expect(const char* what, bool rewrite, uint64_t got, uint64_t want, int traps, int want_traps) {
  bool ok = got == want && traps == want_traps;
  if (!ok) ++g_failed;
  fprintf(stderr, "%s %-28s %-9s got %#llx want %#llx, traps %d want %d\n", ok ? "PASS" : "FAIL", what,
          rewrite ? "rewritten" : "raw", (unsigned long long)got, (unsigned long long)want, traps, want_traps);
}

// Runs words both ways. `left`: the rewrite cannot replace them, so they trap either way.
void both(const char* what, const uint32_t* w, int n, uint64_t a, uint64_t b, uint64_t c, uint64_t want,
          int raw_traps, int left = 0) {
  for (bool rw : {false, true}) {
    int before = g_traps;
    uint64_t got = load(w, n, rw)(a, b, c);
    expect(what, rw, got, want, g_traps - before, rw ? left : raw_traps);
  }
}

uint64_t fjcvtzs_hw_or_emulated(double v) {
  const uint32_t w[] = {kFmovD0X0, kFjcvtzs, kCsetX1Eq, kOrrHi, kRet};
  uint64_t bits;
  memcpy(&bits, &v, 8);
  return load(w, 5, false)(bits, 0, 0);
}

void a76_tests() {
  alignas(16) static uint64_t arr[64];
  for (int i = 0; i < 64; ++i) arr[i] = 0x1000 + i;
  const uint64_t base = reinterpret_cast<uint64_t>(arr);
  const uint64_t code = reinterpret_cast<uint64_t>(g_code);

  { const uint32_t w[] = {ldra(0, 1, 8, false, false), kRet};
    both("ldraa x0,[x1,#8]", w, 2, 0, base, 0, arr[1], 1); }
  { const uint32_t w[] = {ldra(0, 1, -8, false, true), kRet};
    both("ldrab x0,[x1,#-8]", w, 2, 0, base + 16, 0, arr[1], 1); }
  { const uint32_t w[] = {ldra(0, 1, 4088, false, false), kRet};
    static uint64_t big[512];
    big[511] = 0xBEEF;
    both("ldraa x0,[x1,#4088]", w, 2, 0, reinterpret_cast<uint64_t>(big), 0, 0xBEEF, 1); }
  { const uint32_t w[] = {ldra(0, 1, -264, false, false), kRet};
    both("ldraa x0,[x1,#-264] (far)", w, 2, 0, base + 40 * 8, 0, arr[7], 1, 1); }
  { const uint32_t w[] = {ldra(2, 1, 16, true, false), mov(0, 1), kRet};
    both("ldraa x2,[x1,#16]! (base)", w, 3, 0, base, 0, base + 16, 1); }
  { const uint32_t w[] = {ldra(0, 1, 16, true, false), kRet};
    both("ldraa x0,[x1,#16]! (value)", w, 2, 0, base, 0, arr[2], 1); }
  { const uint32_t w[] = {pacia(0, 1), autdzb(0), kRet};
    both("pacia+autdzb (keys off)", w, 3, 0x123456789ull, 7, 0, 0x123456789ull, 2); }
  { const uint32_t w[] = {xpaci(0), kRet};
    both("xpaci (sentinel -2 stays)", w, 2, 0xFFFFFFFFFFFFFFFEull, 0, 0, 0xFFFFFFFFFFFFFFFEull, 1); }
  { const uint32_t w[] = {xpacd(0), kRet};
    both("xpacd (unsigned pointer stays)", w, 2, 0x0000001234567890ull, 0, 0, 0x0000001234567890ull, 1); }
  { const uint32_t w[] = {pacga(0, 1, 2), kRet};
    both("pacga", w, 2, 0x55, 1, 2, 0, 1); }
  { // braaz x1 to the second exit (offset 12)
    const uint32_t w[] = {braaz(1), movz(0, 1), kRet, movz(0, 2), kRet};
    both("braaz x1", w, 5, 0, code + 12, 0, 2, 1); }
  { const uint32_t w[] = {braa(1, 2), movz(0, 1), kRet, movz(0, 2), kRet};
    both("braa x1, x2", w, 5, 0, code + 12, 99, 2, 1); }
  { // blraaz x1 to a leaf at offset 20 that returns 7, and back
    const uint32_t w[] = {kStpFpLr, blraaz(1), kLdpFpLr, kRet, 0, movz(0, 7), kRet};
    both("blraaz x1 (call, return)", w, 7, 0, code + 20, 0, 7, 1); }
  { // retab to offset 16: mov x9,x30; adr x30,#12; retab; movz x0,#1; movz x0,#5; br x9
    const uint32_t w[] = {mov(9, 30), adr(30, 12), kRetab, movz(0, 1), movz(0, 5), 0xD61F0120u};
    both("retab", w, 6, 0, 0, 0, 5, 1); }
  { const uint32_t w[] = {kSb, movz(0, 4), kRet};
    both("sb", w, 3, 0, 0, 0, 4, 1, 1); }
  // Armv8.0 code is left alone, and runs without a trap.
  { const uint32_t w[] = {movz(0, 3), 0xD503233Fu /*paciasp: a hint*/, kRet};
    both("paciasp (hint, untouched)", w, 3, 0, 0, 0, 3, 0); }
}

void fjcvtzs_table() {
  const double inf = std::numeric_limits<double>::infinity(), nan = std::numeric_limits<double>::quiet_NaN();
  const double values[] = {0.0, -0.0, 1.0, -1.0, 1.5, -1.5, 0.4999, -0.9999, 2147483647.0, 2147483648.0,
                           -2147483648.0, -2147483649.0, 4294967295.0, 4294967296.0, 4294967297.5,
                           1e10, -1e10, 1e19, -1e19, 1e300, -1e300, 9007199254740991.0, 9007199254740993.0,
                           1.8446744073709552e19, 5e-324, -5e-324, 2.2250738585072014e-308, 123456789.75,
                           -123456789.0, 3.0e9, -3.0e9, 1099511627776.0, inf, -inf, nan, -nan};
  for (double v : values) {
    uint64_t bits;
    memcpy(&bits, &v, 8);
    uint64_t r = fjcvtzs_hw_or_emulated(v);
    printf("fjcvtzs %016llx -> %08x Z%llu\n", (unsigned long long)bits, (unsigned)(r & 0xFFFFFFFF),
           (unsigned long long)(r >> 32));
  }
  // A sweep around powers of two, with fractions.
  for (int e = 0; e < 70; ++e)
    for (double f : {0.0, 0.25, 0.5, 0.75}) {
      double v = std::ldexp(1.0, e) + f;
      for (double s : {1.0, -1.0}) {
        double x = v * s;
        uint64_t bits;
        memcpy(&bits, &x, 8);
        uint64_t r = fjcvtzs_hw_or_emulated(x);
        printf("fjcvtzs %016llx -> %08x Z%llu\n", (unsigned long long)bits, (unsigned)(r & 0xFFFFFFFF),
               (unsigned long long)(r >> 32));
      }
    }
}

}  // namespace

int main(int argc, char** argv) {
  const bool a76 = argc > 1 && !strcmp(argv[1], "a76");
  g_code = static_cast<uint8_t*>(
      mmap(nullptr, 4096, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0));
  if (g_code == MAP_FAILED) return 2;
  struct sigaction sa {};
  sa.sa_sigaction = on_sigill;
  sa.sa_flags = SA_SIGINFO | SA_NODEFER;
  sigaction(SIGILL, &sa, nullptr);
  int before = g_traps;
  fjcvtzs_table();
  fprintf(stderr, "fjcvtzs: %d traps (%s)\n", g_traps - before, a76 ? "emulated" : "hardware");
  if (a76) {
    if (g_traps == before) {
      fprintf(stderr, "FAIL: fjcvtzs did not trap: this CPU has JSCVT, not an Armv8.2 one\n");
      return 1;
    }
    a76_tests();
  } else if (g_traps != before) {
    fprintf(stderr, "FAIL: fjcvtzs trapped under -cpu max\n");
    return 1;
  }
  fprintf(stderr, "%s\n", g_failed ? "FAILED" : "all passed");
  return g_failed ? 1 : 0;
}
