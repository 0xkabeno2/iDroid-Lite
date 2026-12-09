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
	{"xpaci x16", "and x16, x16, #0x0000ffffffffffff"},
	{"xpacd x0", "and x0, x0, #0xff00ffffffffffff"},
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
	cmd := exec.Command(mc, "-triple=aarch64", "-mattr=+pauth,+jsconv", "-show-encoding")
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
