package main

import (
	"bytes"
	"strings"
)

// iDroid-Lite: the firmware's arm64e code on an Armv8.2 processor.
//
// Mid-range phones (Cortex-A76/A77/A78 with A55) have no PAuth and no JSCVT. ikernel runs
// arm64e code with the pointer-authentication keys off, so every PAC* leaves a pointer as it
// is and every AUT* passes it: on such a processor the hint-space forms (pacibsp, autibsp,
// xpaclri, the *1716 and *z forms) are NOPs already. The other forms are undefined there
// and would stop the program with SIGILL. This rewrites each into the Armv8.0 instruction
// that does what it does with the keys off, once, in the prepared cache, so that no hot
// path ever traps:
//
//   retaa, retab                          -> ret
//   braa/brab/braaz/brabz Xn(, Xm)        -> br Xn
//   blraa/blrab/blraaz/blrabz Xn(, Xm)    -> blr Xn
//   pacia..autdb, paciza..autdzb Xd(, Xn) -> nop
//   xpaci, xpacd Xd                       -> nop (nothing is ever signed, so a canonical
//                                            pointer or sentinel is its own stripped form)
//   pacga Xd, Xn, Xm                      -> mov Xd, #0 (the same code for every input)
//   ldraa/ldrab Xt, [Xn, #off](!)         -> ldr/ldur Xt, [Xn, #off](!) where off fits
//
// What does not fit (an ldraa with a far negative offset, fjcvtzs) ikernel emulates when it
// traps (kernel/lite.cpp). Only sections that hold instructions are rewritten, never data.
//
// corecrypto is left as Apple built it: its FIPS power-on self test (FIPS_POST, at boot)
// checks an HMAC of its own code, which any rewrite there breaks, and launchd then stops
// the boot. Its Armv8.3 instructions trap and are emulated instead (kernel/lite.cpp).

const (
	insNop = 0xD503201F
	insRet = 0xD65F03C0
)

// v83Rewrite gives the Armv8.0 replacement of an Armv8.3 instruction, if w is one that has
// a replacement of one instruction.
func v83Rewrite(w uint32) (uint32, bool) {
	switch {
	case w == 0xD65F0BFF || w == 0xD65F0FFF: // retaa, retab
		return insRet, true
	case w&0xFEDFF800 == 0xD61F0800: // br/blr with A/B key, with or without a modifier
		return 0xD61F0000 | w&0x00200000 | w&0x3E0, true
	case w&0xFFFFC000 == 0xDAC10000: // pacia..autdb, paciza..autdzb
		return insNop, true
	case w&0xFFFFFFE0 == 0xDAC143E0, w&0xFFFFFFE0 == 0xDAC147E0: // xpaci, xpacd Xd
		return insNop, true
	case w&0xFFE0FC00 == 0x9AC03000: // pacga Xd, Xn, Xm
		return 0xD2800000 | w&31, true
	case w&0xFF200400 == 0xF8200400: // ldraa, ldrab
		return ldraRewrite(w)
	}
	return 0, false
}

// ldraOffset is an ldraa/ldrab's byte offset: S:imm9, scaled by 8.
func ldraOffset(w uint32) int32 {
	imm := int32((w>>12)&0x1FF) | int32((w>>22)&1)<<9
	if imm&0x200 != 0 {
		imm -= 0x400
	}
	return imm * 8
}

func ldraRewrite(w uint32) (uint32, bool) {
	t, n := w&31, (w>>5)&31
	off := ldraOffset(w)
	if w&0x800 != 0 { // pre-indexed, with writeback
		if off >= -256 && off <= 255 {
			return 0xF8400C00 | (uint32(off)&0x1FF)<<12 | n<<5 | t, true
		}
		return 0, false
	}
	if off >= 0 { // at most 511*8: ldr Xt, [Xn, #off]
		return 0xF9400000 | uint32(off/8)<<10 | n<<5 | t, true
	}
	if off >= -256 { // ldur Xt, [Xn, #off]
		return 0xF8400000 | (uint32(off)&0x1FF)<<12 | n<<5 | t, true
	}
	return 0, false
}

// v83RewriteWords rewrites code in place; it gives how many words it changed and how many
// Armv8.3 instructions it had to leave (for ikernel to emulate).
func v83RewriteWords(code []byte) (done, left int) {
	for off := 0; off+4 <= len(code); off += 4 {
		w := le.Uint32(code[off:])
		if r, ok := v83Rewrite(w); ok {
			le.PutUint32(code[off:], r)
			done++
		} else if w&0xFF200400 == 0xF8200400 || w&0xFFFFFC00 == 0x1E7E0000 { // far ldraa, fjcvtzs
			left++
		}
	}
	done += fixAuthChecks(code)
	return done, left
}

// fixAuthChecks: caches prepared by lite.1 to lite.10 made xpaci/xpacd an AND with a mask.
// The compiler's check after an authenticated load,
//
//	mov Xa, Xb; xpac Xa; cmp Xb, Xa; b.eq ok; brk #0xc47x
//
// then fails for a sentinel with bit 55 set (libdispatch's -2: SpringBoard's crash loop),
// which the real XPAC leaves as it is. In that sequence alone the AND becomes the NOP the
// xpac now is; an AND outside it may be the code's own and stays.
func fixAuthChecks(code []byte) (n int) {
	for off := 4; off+12 <= len(code); off += 4 {
		w := le.Uint32(code[off:])
		a := w & 31
		if w != 0x9248DC00|a<<5|a && w != 0x9240BC00|a<<5|a || a == 31 {
			continue
		}
		mov := le.Uint32(code[off-4:])
		if mov&0xFFE0FFE0 != 0xAA0003E0 || mov&31 != a {
			continue
		}
		b := (mov >> 16) & 31
		if le.Uint32(code[off+4:]) != 0xEB00001F|a<<16|b<<5 || le.Uint32(code[off+8:])&0xFF00001F != 0x54000000 {
			continue
		}
		le.PutUint32(code[off:], insNop)
		n++
	}
	return n
}

// rewriteV83Cache finds every image whose Mach-O header is in one of this cache file's
// executable mappings and rewrites its instruction sections that this file holds.
func rewriteV83Cache(b []byte) (done, left int) {
	maps := plainMappings(b)
	fileOff := func(addr, size uint64) (uint64, bool) {
		for _, m := range maps {
			if addr >= m.addr && addr+size <= m.addr+m.size && m.foff+(addr-m.addr)+size <= uint64(len(b)) {
				return m.foff + addr - m.addr, true
			}
		}
		return 0, false
	}
	for _, m := range maps {
		if m.initp&4 == 0 {
			continue
		}
		for off := m.foff; off+32 <= m.foff+m.size && off+32 <= uint64(len(b)); off += 0x1000 {
			if le.Uint32(b[off:]) != 0xFEEDFACF || le.Uint32(b[off+4:]) != 0x0100000C {
				continue
			}
			ncmds, sizeofcmds := le.Uint32(b[off+16:]), le.Uint32(b[off+20:])
			if sizeofcmds > 1<<20 || off+32+uint64(sizeofcmds) > uint64(len(b)) {
				continue
			}
			cmds := b[off+32 : off+32+uint64(sizeofcmds)]
			if keepAsBuilt(dylibID(cmds, ncmds)) {
				continue
			}
			for i, at := uint32(0), uint32(0); i < ncmds && at+8 <= sizeofcmds; i++ {
				cmd, size := le.Uint32(cmds[at:]), le.Uint32(cmds[at+4:])
				if size < 8 || at+size > sizeofcmds {
					break
				}
				if cmd == 0x19 && size >= 72 { // LC_SEGMENT_64
					nsects := le.Uint32(cmds[at+64:])
					for s := uint32(0); s < nsects && 72+(s+1)*80 <= size; s++ {
						sect := cmds[at+72+s*80:]
						addr, ssize, flags := le.Uint64(sect[32:]), le.Uint64(sect[40:]), le.Uint32(sect[64:])
						if flags&0x80000400 == 0 || ssize < 4 {
							continue
						}
						ssize &^= 3
						fo, ok := fileOff(addr, ssize)
						if !ok {
							continue
						}
						d, l := v83RewriteWords(b[fo : fo+ssize])
						done += d
						left += l
					}
				}
				at += size
			}
		}
	}
	return done, left
}

// keepAsBuilt: the images whose code stays byte for byte as built (their own integrity checks).
func keepAsBuilt(id string) bool {
	return strings.HasSuffix(id, "/libcorecrypto.dylib")
}

// dylibID gives the install name in an image's LC_ID_DYLIB, or "".
func dylibID(cmds []byte, ncmds uint32) string {
	for i, at := uint32(0), uint32(0); i < ncmds && int(at)+8 <= len(cmds); i++ {
		cmd, size := le.Uint32(cmds[at:]), le.Uint32(cmds[at+4:])
		if size < 8 || int(at+size) > len(cmds) {
			break
		}
		if cmd == 0xD && size >= 24 { // LC_ID_DYLIB
			name := le.Uint32(cmds[at+8:])
			if name < size {
				n := cmds[at+name : at+size]
				if z := bytes.IndexByte(n, 0); z >= 0 {
					n = n[:z]
				}
				return string(n)
			}
		}
		at += size
	}
	return ""
}
