#!/usr/bin/env python3
"""ADSP-2100-family disassembler for the MT6261 DSP firmware corpora.

The MT6261 audio DSP is ADSP-21xx-compatible (docs/HW_PROBES.md P14).
Field layouts follow the ADSP-2100 Family User's Manual Appendix A and
MAME's adsp2100 core (adsp2100.cpp execute_one).

Usage:
  tools/adsp_dasm.py <file> [start_word] [count]   linear disassembly
  tools/adsp_dasm.py <file> --mailbox              DPRAM-range references
"""
import sys

DREG0 = ['AX0','AX1','MX0','MX1','AY0','AY1','MY0','MY1',
         'SI','SE','AR','MR0','MR1','MR2','SR0','SR1']
DREG1 = ['I0','I1','I2','I3','M0','M1','M2','M3','L0','L1','L2','L3','L0','L1','L2','L3']
DREG2 = ['I4','I5','I6','I7','M4','M5','M6','M7','L4','L5','L6','L7','L4','L5','L6','L7']
DREG3 = ['ASTAT','MSTAT','SSTAT','IMASK','ICNTL','CNTR','SB','PX',
         'RX0','TX0','RX1','TX1','IFC','OWRCNTR','-','-']

def sext(v, bits):
    if v & (1 << (bits - 1)):
        v -= 1 << bits
    return v

def regname(group, idx):
    return (DREG0, DREG1, DREG2, DREG3)[group][idx]

def decode(w):
    top = w >> 16
    cls = top
    if w == 0:
        return 'nop'
    if 0x30 <= cls <= 0x3F:          # load non-data register immediate
        g = (top >> 2) & 3
        data = sext((w >> 4) & 0x3FFF, 14)
        return 'load %s, 0x%X' % (regname(g, w & 0xF), data & 0xFFFFFFFF if data < 0 else data)
    if 0x40 <= cls <= 0x4F:          # load data register immediate
        return 'load %s, 0x%04X' % (regname(0, w & 0xF), (w >> 4) & 0xFFFF)
    if 0x80 <= cls <= 0x8F:          # read DM immediate -> reg
        g = top & 3
        return 'read %s, DM[0x%04X]' % (regname(g, w & 0xF), (w >> 4) & 0x3FFF)
    if 0x90 <= cls <= 0x9F:          # write DM immediate <- reg
        g = top & 3
        return 'write DM[0x%04X], %s' % ((w >> 4) & 0x3FFF, regname(g, w & 0xF))
    if 0xA0 <= cls <= 0xAF:          # write DM immediate, DAG1
        return 'write DAG1 DM[?], 0x%04X' % ((w >> 4) & 0xFFFF)
    if 0xB0 <= cls <= 0xBF:          # write DM immediate, DAG2
        return 'write DAG2 DM[?], 0x%04X' % ((w >> 4) & 0xFFFF)
    if 0x18 <= top <= 0x1F:          # jump / call immediate
        addr = (w >> 4) & 0x3FFF
        cond = w & 0xF
        s = (w >> 18) & 1
        return '%s%s 0x%04X (cond %X)' % ('call' if s else 'jump',
                                         '' if cond == 0xF else '?', addr, cond)
    if 0x28 <= top <= 0x2F:
        return 'alu-internal-move  (op %02X)' % top
    if 0x50 <= cls <= 0x7F:
        kind = 'pm' if cls < 0x60 else 'dm'
        dag = 2 if (cls & 0xF) < 8 else 1
        return '%s access via DAG%d  I=%d M=%d  (%06X)' % (kind, dag, (w >> 4) & 0xF, w & 0xF, w)
    if 0xC0 <= cls <= 0xFF:          # multifunction alu/mac + parallel moves
        i = (w >> 4) & 0xF
        m = w & 0xF
        return 'multifunc %s  I=%d M=%d  (%06X)' % ('MAC' if top < 0xE0 else 'ALU', i, m, w)
    return 'special (%06X)' % w

def main():
    path = sys.argv[1]
    b = open(path, 'rb').read()
    words = [(b[i] << 16) | (b[i + 1] << 8) | b[i + 2] for i in range(0, len(b) - 2, 3)]
    if len(sys.argv) > 2 and sys.argv[2] == '--mailbox':
        for i, w in enumerate(words):
            if 0x80 <= (w >> 20) <= 0x9F:
                a = (w >> 4) & 0x3FFF
                if 0x3E00 <= a <= 0x3F40:
                    print('%4d: %s' % (i, decode(w)))
        return 0
    start = int(sys.argv[2], 0) if len(sys.argv) > 2 else 0
    count = int(sys.argv[3], 0) if len(sys.argv) > 3 else 32
    for i in range(start, min(len(words), start + count)):
        print('%4d (%04X): %06X  %s' % (i, i, words[i], decode(words[i])))
    return 0

if __name__ == '__main__':
    sys.exit(main())
