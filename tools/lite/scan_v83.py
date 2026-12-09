#!/usr/bin/env python3
"""Fails when an ELF's .text holds an instruction an Armv8.2 processor lacks (the PAC
forms, fjcvtzs, RCPC2's ldapur): iDroid Lite's prebuilt parts must run as they are."""
import struct
import sys

PATTERNS = {
    'retaa/retab': (0xFFFFFBFF, 0xD65F0BFF),
    'braa/brab/blraa/blrab': (0xFE9FF000, 0xD61F0800),
    'ldraa/ldrab': (0xFF200400, 0xF8200400),
    'fjcvtzs': (0xFFFFFC00, 0x1E7E0000),
    'pac*/aut* (register)': (0xFFFFC000, 0xDAC10000),
    'ldapur (RCPC2)': (0x3F200C00, 0x19000000),
}


def scan(path):
    d = open(path, 'rb').read()
    assert d[:4] == b'\x7fELF' and d[4] == 2, path + ': not a 64-bit ELF'
    shoff, = struct.unpack_from('<Q', d, 0x28)
    shentsize, shnum, shstrndx = struct.unpack_from('<HHH', d, 0x3A)
    secs = [struct.unpack_from('<IIQQQQIIQQ', d, shoff + i * shentsize) for i in range(shnum)]
    names = secs[shstrndx][4]
    found = {k: 0 for k in PATTERNS}
    words = 0
    for s in secs:
        if d[names + s[0]:d.index(b'\0', names + s[0])] != b'.text':
            continue
        for i in range(s[4], s[4] + s[5] - 3, 4):
            w, = struct.unpack_from('<I', d, i)
            words += 1
            for k, (m, v) in PATTERNS.items():
                if w & m == v:
                    found[k] += 1
    return words, {k: n for k, n in found.items() if n}


bad = False
for p in sys.argv[1:]:
    words, found = scan(p)
    print(f'{p}: {words} words of .text, Armv8.3+: {found or "none"}')
    bad |= bool(found) or words == 0
sys.exit(1 if bad else 0)
