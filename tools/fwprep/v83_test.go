package main

import (
	"encoding/hex"
	"os"
	"os/exec"
	"regexp"
	"strings"
	"testing"
)

// Each Armv8.3 instruction and what it must become. With LLVM_MC set (the NDK's llvm-mc,
// as CI sets it), both sides are assembled by LLVM, so the encodings are not only ours.
var v83Cases = []struct{ from, to string }{
	{"retaa", "ret"},
	{"retab", "ret"},
	{"braaz x16", "br x16"},
	{"brabz x1", "br x1"},
	{"blraaz x8", "blr x8"},
	{"blrabz x30", "blr x30"},
	{"braa x16, x17", "br x16"},
	{"brab x2, sp", "br x2"},
	{"blraa x8, x17", "blr x8"},
	{"blrab x9, x10", "blr x9"},
	{"pacia x16, x17", "nop"},
	{"pacib x0, sp", "nop"},
	{"pacda x3, x4", "nop"},
	{"pacdb x5, x6", "nop"},
	{"autia x16, x17", "nop"},
	{"autib x1, x2", "nop"},
	{"autda x7, x8", "nop"},
	{"autdb x9, x10", "nop"},
	{"paciza x16", "nop"},
	{"pacizb x1", "nop"},
	{"pacdza x2", "nop"},
	{"pacdzb x3", "nop"},
	{"autiza x4", "nop"},
	{"autizb x5", "nop"},
	{"autdza x6", "nop"},
	{"autdzb x7", "nop"},
	{"xpaci x16", "nop"},
	{"xpacd x0", "nop"},
	{"pacga x1, x2, x3", "mov x1, #0"},
	{"ldraa x16, [x17]", "ldr x16, [x17]"},
	{"ldrab x0, [x1, #8]", "ldr x0, [x1, #8]"},
	{"ldraa x2, [sp, #4088]", "ldr x2, [sp, #4088]"},
	{"ldraa x3, [x4, #-8]", "ldur x3, [x4, #-8]"},
	{"ldrab x5, [x6, #-256]", "ldur x5, [x6, #-256]"},
	{"ldraa x7, [x8, #16]!", "ldr x7, [x8, #16]!"},
	{"ldrab x9, [x10, #-256]!", "ldr x9, [x10, #-256]!"},
}

// Left for ikernel: no one instruction does it.
var v83Left = []string{"ldraa x1, [x2, #-264]", "ldraa x1, [x2, #256]!", "fjcvtzs w0, d1"}

// Armv8.0 instructions that must stay as they are.
var v83Keep = []string{"ret", "br x16", "blr x8", "nop", "pacibsp", "autibsp", "xpaclri", "ldr x0, [x1, #8]",
	"ldr x0, [x1, x2]", "ldadd x0, x1, [x2]", "ldur x0, [x1, #-8]", "ldr x7, [x8, #16]!", "mov x1, #0"}

var known = map[string]uint32{
	"retaa": 0xD65F0BFF, "retab": 0xD65F0FFF, "ret": 0xD65F03C0, "nop": 0xD503201F,
	"braaz x16": 0xD61F0A1F, "br x16": 0xD61F0200, "blraaz x8": 0xD63F091F, "blr x8": 0xD63F0100,
	"braa x16, x17": 0xD71F0A11, "blraa x8, x17": 0xD73F0911,
	"pacia x16, x17": 0xDAC10230, "autia x16, x17": 0xDAC11230, "paciza x16": 0xDAC123F0,
	"xpaci x16": 0xDAC143F0, "xpacd x0": 0xDAC147E0, "pacga x1, x2, x3": 0x9AC33041,
	"ldraa x16, [x17]": 0xF8200630, "ldr x16, [x17]": 0xF9400230,
}

func assemble(t *testing.T, mc, src string) uint32 {
	cmd := exec.Command(mc, "-triple=aarch64", "-mattr=+v8.5a,+pauth,+jsconv,+lse,+rcpc", "-show-encoding")
	cmd.Stdin = strings.NewReader(src + "\n")
	out, err := cmd.CombinedOutput()
	if err != nil {
		t.Fatalf("llvm-mc %q: %v\n%s", src, err, out)
	}
	m := regexp.MustCompile(`encoding: \[(.*?)\]`).FindStringSubmatch(string(out))
	if m == nil {
		t.Fatalf("llvm-mc %q: no encoding\n%s", src, out)
	}
	raw, err := hex.DecodeString(strings.NewReplacer("0x", "", ",", "").Replace(m[1]))
	if err != nil || len(raw) != 4 {
		t.Fatalf("llvm-mc %q: %q", src, m[1])
	}
	return le.Uint32(raw)
}

func enc(t *testing.T, src string) (uint32, bool) {
	if mc := os.Getenv("LLVM_MC"); mc != "" {
		return assemble(t, mc, src), true
	}
	w, ok := known[src]
	return w, ok
}

func TestV83Rewrite(t *testing.T) {
	for _, c := range v83Cases {
		from, ok1 := enc(t, c.from)
		to, ok2 := enc(t, c.to)
		if !ok1 || !ok2 {
			continue
		}
		got, ok := v83Rewrite(from)
		if !ok || got != to {
			t.Errorf("%s (%#08x): got %#08x %v, want %s (%#08x)", c.from, from, got, ok, c.to, to)
		}
		if _, again := v83Rewrite(got); again {
			t.Errorf("%s: its replacement %#08x would be rewritten again", c.from, got)
		}
	}
	for _, src := range v83Left {
		w, ok := enc(t, src)
		if !ok {
			continue
		}
		if _, r := v83Rewrite(w); r {
			t.Errorf("%s (%#08x) must be left for ikernel", src, w)
		}
		buf := make([]byte, 4)
		le.PutUint32(buf, w)
		if d, l := v83RewriteWords(buf); d != 0 || l != 1 {
			t.Errorf("%s: done %d left %d, want 0 1", src, d, l)
		}
	}
	for _, src := range v83Keep {
		w, ok := enc(t, src)
		if !ok {
			continue
		}
		if r, changed := v83Rewrite(w); changed {
			t.Errorf("%s (%#08x) must stay, became %#08x", src, w, r)
		}
	}
}

// A cache file of one executable mapping holding one image: its __text is rewritten, its
// __const (data that happens to look like retab) is not, and a second pass changes nothing.
func TestV83Cache(t *testing.T) {
	b := make([]byte, 0x8000)
	copy(b, "dyld_v1  arm64e")
	le.PutUint32(b[0x10:], 0x100) // mappingOffset
	le.PutUint32(b[0x14:], 1)     // mappingCount
	m := b[0x100:]
	le.PutUint64(m, 0x180000000)
	le.PutUint64(m[8:], 0x4000)
	le.PutUint64(m[16:], 0x4000)
	le.PutUint32(m[24:], 5) // maxprot r-x
	le.PutUint32(m[28:], 5) // initprot r-x
	h := b[0x4000:]
	le.PutUint32(h, 0xFEEDFACF)
	le.PutUint32(h[4:], 0x0100000C)
	le.PutUint32(h[12:], 6)
	le.PutUint32(h[16:], 1)
	le.PutUint32(h[20:], 72+2*80)
	c := h[32:]
	le.PutUint32(c, 0x19)
	le.PutUint32(c[4:], 72+2*80)
	copy(c[8:], "__TEXT")
	le.PutUint32(c[64:], 2)
	sect := func(i int, name string, addr, size uint64, flags uint32) {
		s := c[72+i*80:]
		copy(s, name)
		copy(s[16:], "__TEXT")
		le.PutUint64(s[32:], addr)
		le.PutUint64(s[40:], size)
		le.PutUint32(s[64:], flags)
	}
	sect(0, "__text", 0x180001000, 16, 0x80000400)
	sect(1, "__const", 0x180002000, 8, 0)
	text, data := b[0x5000:], b[0x6000:]
	for i, w := range []uint32{0xD65F0FFF, 0xDAC10230, 0x1E7E0000, 0xD503201F} { // retab, pacia, fjcvtzs, nop
		le.PutUint32(text[i*4:], w)
	}
	le.PutUint32(data, 0xD65F0FFF)
	le.PutUint32(data[4:], 0xDAC10230)
	done, left := rewriteV83Cache(b)
	if done != 2 || left != 1 {
		t.Fatalf("done %d left %d, want 2 1", done, left)
	}
	want := []uint32{0xD65F03C0, 0xD503201F, 0x1E7E0000, 0xD503201F}
	for i, w := range want {
		if got := le.Uint32(text[i*4:]); got != w {
			t.Errorf("__text word %d: %#08x, want %#08x", i, got, w)
		}
	}
	if le.Uint32(data) != 0xD65F0FFF || le.Uint32(data[4:]) != 0xDAC10230 {
		t.Errorf("__const was rewritten")
	}
	if done, _ := rewriteV83Cache(b); done != 0 {
		t.Errorf("second pass rewrote %d", done)
	}
}

// corecrypto's image (by its LC_ID_DYLIB) keeps its code byte for byte: FIPS_POST checks it.
func TestV83CacheKeepsCorecrypto(t *testing.T) {
	for _, tc := range []struct {
		id   string
		kept bool
	}{{"/usr/lib/system/libcorecrypto.dylib", true}, {"/usr/lib/system/libsystem_c.dylib", false}} {
		b := make([]byte, 0x8000)
		copy(b, "dyld_v1  arm64e")
		le.PutUint32(b[0x10:], 0x100)
		le.PutUint32(b[0x14:], 1)
		m := b[0x100:]
		le.PutUint64(m, 0x180000000)
		le.PutUint64(m[8:], 0x4000)
		le.PutUint64(m[16:], 0x4000)
		le.PutUint32(m[24:], 5)
		le.PutUint32(m[28:], 5)
		idSize := uint32(24 + len(tc.id) + 1)
		idSize = (idSize + 7) &^ 7
		seg := uint32(72 + 80)
		h := b[0x4000:]
		le.PutUint32(h, 0xFEEDFACF)
		le.PutUint32(h[4:], 0x0100000C)
		le.PutUint32(h[12:], 6)
		le.PutUint32(h[16:], 2)
		le.PutUint32(h[20:], seg+idSize)
		c := h[32:]
		le.PutUint32(c, 0x19)
		le.PutUint32(c[4:], seg)
		copy(c[8:], "__TEXT")
		le.PutUint32(c[64:], 1)
		s := c[72:]
		copy(s, "__text")
		copy(s[16:], "__TEXT")
		le.PutUint64(s[32:], 0x180001000)
		le.PutUint64(s[40:], 8)
		le.PutUint32(s[64:], 0x80000400)
		d := c[seg:]
		le.PutUint32(d, 0xD)
		le.PutUint32(d[4:], idSize)
		le.PutUint32(d[8:], 24)
		copy(d[24:], tc.id)
		if got := dylibID(c[:seg+idSize], 2); got != tc.id {
			t.Fatalf("dylibID = %q, want %q", got, tc.id)
		}
		text := b[0x5000:]
		le.PutUint32(text, 0xD65F0FFF)   // retab
		le.PutUint32(text[4:], 0xDAC10230) // pacia
		done, _ := rewriteV83Cache(b)
		if tc.kept {
			if done != 0 || le.Uint32(text) != 0xD65F0FFF || le.Uint32(text[4:]) != 0xDAC10230 {
				t.Errorf("%s: rewritten (done %d)", tc.id, done)
			}
		} else if done != 2 || le.Uint32(text) != 0xD65F03C0 {
			t.Errorf("%s: done %d, word %#08x", tc.id, done, le.Uint32(text))
		}
	}
}

// The auth check a lite.1..lite.10 cache carries (libdispatch+0x1cc6c on iOS 27.2.1): its AND
// becomes a NOP; the same AND anywhere else stays.
func TestFixAuthChecks(t *testing.T) {
	check := []uint32{0xAA1003F1, 0x9248DE31, 0xEB11021F, 0x54000040, 0xD4388E40}
	buf := make([]byte, 4*len(check))
	for i, w := range check {
		le.PutUint32(buf[4*i:], w)
	}
	if n := fixAuthChecks(buf); n != 1 || le.Uint32(buf[4:]) != insNop {
		t.Fatalf("check: fixed %d, word %#08x", n, le.Uint32(buf[4:]))
	}
	if n := fixAuthChecks(buf); n != 0 {
		t.Fatalf("second pass fixed %d", n)
	}
	other := []uint32{0xAA1003F1, 0x9248DE31, 0xF9400000, 0x54000040, 0xD503201F}
	for i, w := range other {
		le.PutUint32(buf[4*i:], w)
	}
	if n := fixAuthChecks(buf); n != 0 {
		t.Fatalf("plain AND changed")
	}
}
