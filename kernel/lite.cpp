// iDroid-Lite: arm64e code on an Armv8.2 processor. See lite.h and tools/fwprep/v83.go.
#include "lite.h"

#include <asm/sigcontext.h>
#include <fcntl.h>
#include <sched.h>
#include <sys/stat.h>
#include <unistd.h>

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "log.h"

namespace idroid::lite {
namespace {

constexpr uint32_t kNop = 0xD503201Fu, kRet = 0xD65F03C0u;

template <typename T>
T rd(const uint8_t* p) {
  T v;
  memcpy(&v, p, sizeof v);
  return v;
}

int32_t ldra_offset(uint32_t w) {
  int32_t imm = static_cast<int32_t>((w >> 12) & 0x1FF) | static_cast<int32_t>((w >> 22) & 1) << 9;
  if (imm & 0x200) imm -= 0x400;
  return imm * 8;
}

bool is_ldra(uint32_t w) { return (w & 0xFF200400u) == 0xF8200400u; }

std::atomic<uint64_t> g_rewritten{0};

}  // namespace

bool rewrite_word(uint32_t w, uint32_t* out) {
  const uint32_t d = w & 31, n = (w >> 5) & 31;
  if (w == 0xD65F0BFFu || w == 0xD65F0FFFu) { *out = kRet; return true; }            // retaa/retab
  if ((w & 0xFEDFF800u) == 0xD61F0800u) {                                             // br/blr A/B
    *out = 0xD61F0000u | (w & 0x00200000u) | (w & 0x3E0u);
    return true;
  }
  if ((w & 0xFFFFC000u) == 0xDAC10000u) { *out = kNop; return true; }                // pac*/aut*
  // xpaci/xpacd: nothing is signed, so a canonical pointer (or a sentinel such as -2) is
  // already its own stripped form; a mask would break the sentinels (tools/fwprep/v83.go).
  if ((w & 0xFFFFFFE0u) == 0xDAC143E0u || (w & 0xFFFFFFE0u) == 0xDAC147E0u) { *out = kNop; return true; }
  if ((w & 0xFFE0FC00u) == 0x9AC03000u) { *out = 0xD2800000u | d; return true; }     // pacga
  if (is_ldra(w)) {                                                                   // ldraa/ldrab
    const int32_t off = ldra_offset(w);
    if (w & 0x800) {
      if (off < -256 || off > 255) return false;
      *out = 0xF8400C00u | (static_cast<uint32_t>(off) & 0x1FF) << 12 | n << 5 | d;
    } else if (off >= 0) {
      *out = 0xF9400000u | static_cast<uint32_t>(off / 8) << 10 | n << 5 | d;
    } else if (off >= -256) {
      *out = 0xF8400000u | (static_cast<uint32_t>(off) & 0x1FF) << 12 | n << 5 | d;
    } else {
      return false;
    }
    return true;
  }
  return false;
}

void rewrite_macho(const uint8_t* cmds, uint32_t ncmds, uint32_t sizeofcmds, uint64_t slide, uint64_t lo,
                   uint64_t hi) {
  uint64_t hits = 0;
  for (uint32_t at = 0, k = 0; k < ncmds && at + 8 <= sizeofcmds; ++k) {
    uint32_t cmd = rd<uint32_t>(cmds + at), len = rd<uint32_t>(cmds + at + 4);
    if (len < 8 || len > sizeofcmds - at) break;
    if (cmd == 0x19 && len >= 72) {  // LC_SEGMENT_64
      uint32_t nsects = rd<uint32_t>(cmds + at + 64);
      for (uint32_t s = 0; s < nsects && 72 + (s + 1) * 80ull <= len; ++s) {
        const uint8_t* sect = cmds + at + 72 + s * 80;
        uint64_t a = rd<uint64_t>(sect + 32) + slide, size = rd<uint64_t>(sect + 40);
        if (!(rd<uint32_t>(sect + 64) & 0x80000400u)) continue;
        uint64_t b = a + (size & ~3ull);
        if (a < lo) a = (lo + 3) & ~3ull;
        if (b > hi) b = hi & ~3ull;
        for (uint64_t p = a; p + 4 <= b; p += 4) {
          uint32_t w, r;
          memcpy(&w, reinterpret_cast<void*>(p), 4);
          if (rewrite_word(w, &r)) {
            memcpy(reinterpret_cast<void*>(p), &r, 4);
            ++hits;
          }
        }
        if (b > a) __builtin___clear_cache(reinterpret_cast<char*>(a), reinterpret_cast<char*>(b));
      }
    }
    at += len;
  }
  if (hits) {
    g_rewritten += hits;
    ILOG(kLoad, "lite: rewrote %llu Armv8.3 instructions in %#llx..%#llx", (unsigned long long)hits,
         (unsigned long long)lo, (unsigned long long)hi);
  }
}

void rewrite_mapped(int fd, uint64_t off, uint64_t addr, uint64_t len) {
  // The Mach-O this range is from: the file itself, or its arm64 slice in a fat file.
  uint8_t hdr[32];
  if (pread(fd, hdr, 8, 0) != 8) return;
  uint64_t slice = 0;
  if (rd<uint32_t>(hdr) == 0xBEBAFECAu) {  // FAT_MAGIC, big-endian
    uint32_t nfat = __builtin_bswap32(rd<uint32_t>(hdr + 4));
    bool found = false;
    for (uint32_t i = 0; i < nfat && i < 16 && !found; ++i) {
      uint8_t a[20];
      if (pread(fd, a, 20, 8 + i * 20) != 20) return;
      uint32_t cpu = __builtin_bswap32(rd<uint32_t>(a)), o = __builtin_bswap32(rd<uint32_t>(a + 8)),
               size = __builtin_bswap32(rd<uint32_t>(a + 12));
      if (cpu == 0x0100000Cu && off >= o && off < static_cast<uint64_t>(o) + size) {
        slice = o;
        found = true;
      }
    }
    if (!found) return;
  }
  if (pread(fd, hdr, 32, static_cast<off_t>(slice)) != 32 || rd<uint32_t>(hdr) != 0xFEEDFACFu ||
      rd<uint32_t>(hdr + 4) != 0x0100000Cu)
    return;
  uint32_t ncmds = rd<uint32_t>(hdr + 16), sizeofcmds = rd<uint32_t>(hdr + 20);
  if (sizeofcmds > (1u << 20)) return;
  auto* cmds = static_cast<uint8_t*>(malloc(sizeofcmds));
  if (!cmds) return;
  if (pread(fd, cmds, sizeofcmds, static_cast<off_t>(slice + 32)) == static_cast<ssize_t>(sizeofcmds)) {
    // Sections are found by file offset: a section at slice+sect.offset is mapped at
    // addr + (slice + sect.offset - off). Rewrite by address with a slide that turns each
    // section's file offset into its mapped address.
    uint64_t hits = 0;
    for (uint32_t at = 0, k = 0; k < ncmds && at + 8 <= sizeofcmds; ++k) {
      uint32_t cmd = rd<uint32_t>(cmds + at), clen = rd<uint32_t>(cmds + at + 4);
      if (clen < 8 || clen > sizeofcmds - at) break;
      if (cmd == 0x19 && clen >= 72) {
        uint32_t nsects = rd<uint32_t>(cmds + at + 64);
        for (uint32_t s = 0; s < nsects && 72 + (s + 1) * 80ull <= clen; ++s) {
          const uint8_t* sect = cmds + at + 72 + s * 80;
          uint64_t size = rd<uint64_t>(sect + 40) & ~3ull;
          uint64_t foff = slice + rd<uint32_t>(sect + 48);
          if (!(rd<uint32_t>(sect + 64) & 0x80000400u) || !rd<uint32_t>(sect + 48)) continue;
          uint64_t from = foff > off ? foff : off, to = foff + size < off + len ? foff + size : off + len;
          from = (from + 3) & ~3ull;
          for (uint64_t f = from; f + 4 <= to; f += 4) {
            uint64_t p = addr + (f - off);
            uint32_t w, r;
            memcpy(&w, reinterpret_cast<void*>(p), 4);
            if (rewrite_word(w, &r)) {
              memcpy(reinterpret_cast<void*>(p), &r, 4);
              ++hits;
            }
          }
        }
      }
      at += clen;
    }
    if (hits) {
      __builtin___clear_cache(reinterpret_cast<char*>(addr), reinterpret_cast<char*>(addr + len));
      g_rewritten += hits;
      ILOG(kLoad, "lite: rewrote %llu Armv8.3 instructions at %#llx", (unsigned long long)hits,
           (unsigned long long)addr);
    }
  }
  free(cmds);
}

namespace {

// FJCVTZS: JavaScript's ToInt32 of a double. Z is set where the conversion was exact.
uint32_t js_to_int32(uint64_t bits, bool* exact) {
  const bool neg = bits >> 63;
  const int exp = static_cast<int>((bits >> 52) & 0x7FF);
  const uint64_t frac = bits & ((1ull << 52) - 1);
  *exact = false;
  if (exp == 0x7FF) return 0;  // NaN, infinities
  if (exp == 0) {              // zero, subnormals
    *exact = frac == 0 && !neg;
    return 0;
  }
  const uint64_t mant = frac | (1ull << 52);
  const int e = exp - 1075;  // value = mant * 2^e
  uint64_t low;              // the integer part, modulo 2^64 (only its low 32 bits matter)
  bool whole, in_range;
  if (e >= 0) {
    low = e < 64 ? mant << e : 0;
    whole = true;
    in_range = false;  // at least 2^52
  } else if (e > -53) {
    low = mant >> -e;
    whole = (mant & ((1ull << -e) - 1)) == 0;
    in_range = low <= (neg ? 0x80000000ull : 0x7FFFFFFFull);
  } else {
    low = 0;
    whole = false;
    in_range = true;
  }
  uint32_t r = static_cast<uint32_t>(low);
  if (neg) r = 0u - r;
  // Exact: a whole number in int32's range, and not -0.
  *exact = whole && in_range && !(neg && low == 0);
  return r;
}

fpsimd_context* fpsimd(ucontext_t* uc) {
  auto* p = reinterpret_cast<uint8_t*>(uc->uc_mcontext.__reserved);
  auto* end = p + sizeof uc->uc_mcontext.__reserved;
  while (p + sizeof(_aarch64_ctx) <= end) {
    auto* h = reinterpret_cast<_aarch64_ctx*>(p);
    if (h->magic == 0 || h->size == 0) return nullptr;
    if (h->magic == FPSIMD_MAGIC) return reinterpret_cast<fpsimd_context*>(p);
    p += h->size;
  }
  return nullptr;
}

std::atomic<uint32_t> g_emulated{0};

}  // namespace

bool emulate(ucontext_t* uc) {
  auto& m = uc->uc_mcontext;
  uint32_t w;
  memcpy(&w, reinterpret_cast<void*>(m.pc), 4);
  const uint64_t next = m.pc + 4;
  const uint32_t d = w & 31, n = (w >> 5) & 31;
  auto x = [&](uint32_t r) -> uint64_t { return r == 31 ? 0 : m.regs[r]; };
  auto set = [&](uint32_t r, uint64_t v) {
    if (r != 31) m.regs[r] = v;
  };
  const char* what = nullptr;
  if (w == 0xD65F0BFFu || w == 0xD65F0FFFu) {  // retaa/retab
    m.pc = m.regs[30];
    what = "retab";
  } else if ((w & 0xFEDFF800u) == 0xD61F0800u) {  // br/blr with a key
    uint64_t target = x(n);
    if (w & 0x00200000u) m.regs[30] = next;
    m.pc = target;
    what = "braa";
  } else if ((w & 0xFFFFC000u) == 0xDAC10000u) {  // pac*/aut*: keys off
    m.pc = next;
    what = "pac";
  } else if ((w & 0xFFFFFFE0u) == 0xDAC143E0u) {
    // The architecture's XPACI: the PAC field (bits 63:48 with TBI off) filled from bit 55.
    set(d, (x(d) >> 55 & 1) ? x(d) | 0xFFFF000000000000ull : x(d) & 0x0000FFFFFFFFFFFFull);
    m.pc = next;
    what = "xpaci";
  } else if ((w & 0xFFFFFFE0u) == 0xDAC147E0u) {
    // XPACD with the top byte kept: bits 54:48 filled from bit 55.
    set(d, (x(d) >> 55 & 1) ? x(d) | 0x007F000000000000ull : x(d) & 0xFF80FFFFFFFFFFFFull);
    m.pc = next;
    what = "xpacd";
  } else if ((w & 0xFFE0FC00u) == 0x9AC03000u) {
    set(d, 0);
    m.pc = next;
    what = "pacga";
  } else if (is_ldra(w)) {
    const uint64_t base = n == 31 ? m.sp : m.regs[n];
    const uint64_t at = base + static_cast<int64_t>(ldra_offset(w));
    uint64_t v;
    memcpy(&v, reinterpret_cast<void*>(at), 8);
    if (w & 0x800) {
      if (n == 31) m.sp = at; else m.regs[n] = at;
    }
    set(d, v);
    m.pc = next;
    what = "ldraa";
  } else if ((w & 0xFFFFFC00u) == 0x1E7E0000u) {  // fjcvtzs Wd, Dn
    fpsimd_context* fp = fpsimd(uc);
    if (!fp) return false;
    uint64_t bits = static_cast<uint64_t>(fp->vregs[n]);
    bool exact;
    set(d, js_to_int32(bits, &exact));
    m.pstate = (m.pstate & ~0xF0000000ull) | (exact ? 0x40000000ull : 0);
    m.pc = next;
    what = "fjcvtzs";
  } else if (w == 0xD50330FFu) {  // sb (Armv8.5): a barrier, not needed for correctness here
    asm volatile("dsb nsh; isb" ::: "memory");
    m.pc = next;
    what = "sb";
  } else if (w == 0xD500401Fu) {  // cfinv (Armv8.4)
    m.pstate ^= 0x20000000ull;
    m.pc = next;
    what = "cfinv";
  } else {
    return false;
  }
  // The first ones say where the rewrite missed something (an app's JIT, a far ldraa).
  if (g_emulated.fetch_add(1) < 32)
    logf("lite: emulated %s (%#x) at %#llx", what, w, (unsigned long long)(next - 4));
  return true;
}

namespace {
char g_big[8][32] = {"backboardd"};
int g_nbig = 1;
}  // namespace

void add_big(const char* program) {
  if (!strcmp(program, "none")) {
    g_nbig = 0;
    return;
  }
  if (g_nbig < 8) snprintf(g_big[g_nbig++], sizeof g_big[0], "%s", program);
}

void on_exec(const char* program) {
  bool big = false;
  for (int i = 0; i < g_nbig && !big; ++i) big = !strcmp(program, g_big[i]);
  if (!big) return;
  // The fastest cores: those with the highest cpuinfo_max_freq. Where all are alike, or
  // the frequencies cannot be read, nothing changes.
  long freq[64] = {};
  long best = 0, worst = 0;
  int ncpu = static_cast<int>(sysconf(_SC_NPROCESSORS_CONF));
  if (ncpu > 64) ncpu = 64;
  for (int c = 0; c < ncpu; ++c) {
    char path[96];
    snprintf(path, sizeof path, "/sys/devices/system/cpu/cpu%d/cpufreq/cpuinfo_max_freq", c);
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) continue;
    char buf[32] = {};
    if (read(fd, buf, sizeof buf - 1) > 0) freq[c] = atol(buf);
    close(fd);
    if (freq[c] > best) best = freq[c];
    if (freq[c] && (!worst || freq[c] < worst)) worst = freq[c];
  }
  if (!best || best == worst) return;
  cpu_set_t set;
  CPU_ZERO(&set);
  int count = 0;
  for (int c = 0; c < ncpu; ++c)
    if (freq[c] == best) {
      CPU_SET(c, &set);
      ++count;
    }
  if (sched_setaffinity(0, sizeof set, &set) == 0)
    ILOG(kLoad, "lite: %s on the %d fastest cores (%ld kHz)", program, count, best);
}

}  // namespace idroid::lite
