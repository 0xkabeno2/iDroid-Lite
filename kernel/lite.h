// iDroid-Lite: arm64e code on an Armv8.2 processor (no PAuth, no JSCVT), and a few things
// for mid-range phones. tools/fwprep/v83.go says what is rewritten and why.
#pragma once
#include <cstdint>
#include <signal.h>

namespace idroid::lite {

// The Armv8.0 replacement of an Armv8.3 instruction (the same table as v83.go).
bool rewrite_word(uint32_t w, uint32_t* out);
// Rewrites the instruction sections of a Mach-O mapped writable at addr: cmds are its load
// commands, slide what was added to its addresses. Only words in [lo, hi) are touched.
void rewrite_macho(const uint8_t* cmds, uint32_t ncmds, uint32_t sizeofcmds, uint64_t slide, uint64_t lo,
                   uint64_t hi);
// The same for code dyld maps from a file (fd at file offset off, mapped at addr for len).
void rewrite_mapped(int fd, uint64_t off, uint64_t addr, uint64_t len);
// SIGILL: does what an Armv8.3+ instruction would have done, where the rewrite could not.
bool emulate(ucontext_t* uc);
// At exec: programs that draw (backboardd, with the CPU renderer) go to the fastest cores.
void on_exec(const char* program);
// --big PROGRAM: one more program for the fastest cores; --big none: none at all.
void add_big(const char* program);

}  // namespace idroid::lite
