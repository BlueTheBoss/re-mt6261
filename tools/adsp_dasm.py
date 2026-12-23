#!/usr/bin/env python3
"""ADSP-2100-family disassembler for the MT6261 DSP firmware corpora.

The MT6261 audio DSP is ADSP-21xx-compatible (docs/HW_PROBES.md P14).
Field layouts follow the ADSP-2100 Family User's Manual Appendix A and
MAME's adsp2100 core (2100dasm.cpp / adsp2100.cpp).

Usage:
  tools/adsp_dasm.py <file> [start_word] [count]   linear disassembly
  tools/adsp_dasm.py <file> --refs                 DM-range references
"""
import sys

REG = [
    ['AX0','AX1','MX0','MX1','AY0','AY1','MY0','MY1','SI','SE','AR','MR0','MR1','MR2','SR0','SR1'],
    ['I0','I1','I2','I3','M0','M1','M2','M3','L0','L1','L2','L3','??','??','PMOVLAY','DMOVLAY'],
    ['I4','I5','I6','I7','M4','M5','M6','M7','L4','L5','L6','L7','??','??','??','??'],
    ['ASTAT','MSTAT','SSTAT','IMASK','ICNTL','CNTR','SB','PX','RX0','TX0','RX1','TX1','IFC','OWRCNTR','??','??'],
]
COND = ['IF EQ ','IF NE ','IF GT ','IF LE ','IF LT ','IF GE ','IF AV ','IF NOT AV ',
        'IF AC ','IF NOT AC ','IF NEG ','IF POS ','IF MV ','IF NOT MV ','IF NOT CE ','']
ALU_X = ['AX0','AX1','AR','MR0','MR1','MR2','SR0','SR1']
ALU_Y = ['AY0','AY1','AF','0']
MAC_X = ['MX0','MX1','AR','MR0','MR1','MR2','SR0','SR1']
MAC_Y = ['MY0','MY1','MF','0']

def bits(v, pos, n):
    return (v >> pos) & ((1 << n) - 1)

def alumac(op):
    idx = bits(op, 13, 5)
    if idx & 0x10:
        x, y = ALU_X[bits(op, 8, 3)], ALU_Y[bits(op, 11, 2)]
        dst = ['AR', 'AF', 'NONE'][bits(op, 18, 2)] if bits(op, 18, 2) < 3 else '?'
    else:
        x, y = MAC_X[bits(op, 8, 3)], MAC_Y[bits(op, 11, 2)]
        dst = ['MR', 'MF', 'NONE'][bits(op, 18, 2)] if bits(op, 18, 2) < 3 else '?'
    return 'MAC/ALU %s, %s, %s (fn %02X)' % (dst, x, y, idx)

def decode(w):
    tb = bits(w, 16, 8)
    if tb == 0x00:
        return 'NOP'
    if tb == 0x01:
        if not bits(w, 15, 1):
            return '%s = IO($%X)' % (REG[0][bits(w, 0, 4)], bits(w, 4, 11))
        return 'IO($%X) = %s' % (bits(w, 4, 11), REG[0][bits(w, 0, 4)])
    if tb == 0x02:
        if bits(w, 12, 4) == 0:
            return 'FLAGS %s' % COND[bits(w, 0, 4)]
        if bits(w, 4, 12) == 0x800:
            return 'IDLE' if bits(w, 0, 4) == 0 else 'IDLE(%d)' % (bits(w, 0, 4) << 4)
        return '??? (%06X)' % w
    if tb == 0x03:
        tgt = bits(w, 4, 12) | (bits(w, 2, 2) << 12)
        return '%s%s $%04X' % ('IF FLAG_IN ' if bits(w, 1, 1) else 'IF NOT FLAG_IN ',
                              'CALL' if bits(w, 0, 1) else 'JUMP', tgt)
    if tb == 0x04:
        if bits(w, 5, 11) == 0:
            out = []
            if bits(w, 4, 1): out.append('POP PC')
            if bits(w, 3, 1): out.append('POP LOOP')
            if bits(w, 2, 1): out.append('POP CNTR')
            if bits(w, 0, 2) == 2: out.append('PUSH STAT')
            elif bits(w, 0, 2) == 3: out.append('POP STAT')
            return ' '.join(out) if out else 'STACKCTL'
        return '??? (%06X)' % w
    if tb == 0x05:
        return 'IF MV SAT MR' if bits(w, 0, 16) == 0 else '??? (%06X)' % w
    if tb == 0x06:
        return 'DIVS %s,%s' % (ALU_Y[bits(w, 11, 2)], ALU_X[bits(w, 8, 3)]) if (w & 0x00E0FF) == 0 else '??? (%06X)' % w
    if tb == 0x07:
        return 'DIVQ %s' % ALU_X[bits(w, 8, 3)] if (w & 0x00F8FF) == 0x001000 else '??? (%06X)' % w
    if tb == 0x09:
        t = bits(w, 2, 3)
        return 'MODIFY (I%d,M%d)' % (t, (t & 4) + bits(w, 0, 2)) if bits(w, 5, 11) == 0 else '??? (%06X)' % w
    if tb == 0x0A:
        if bits(w, 5, 11) == 0:
            return '%s%s' % (COND[bits(w, 0, 4)], 'RTI' if bits(w, 4, 1) else 'RTS')
        return '??? (%06X)' % w
    if tb == 0x0B:
        if bits(w, 8, 8) == 0:
            return '%s%s (I%d)' % (COND[bits(w, 0, 4)],
                                  'CALL' if bits(w, 4, 1) else 'JUMP', 4 + bits(w, 6, 2))
        return '??? (%06X)' % w
    if tb == 0x0C:
        return 'MODE CONTROL (%06X)' % w
    if tb == 0x0D:
        if bits(w, 12, 4) == 0:
            return '%s = %s' % (REG[bits(w, 10, 2)][bits(w, 4, 4)], REG[bits(w, 8, 2)][bits(w, 0, 4)])
        return '??? (%06X)' % w
    if tb == 0x0E:
        return 'COND SHIFT (%06X)' % w
    if tb == 0x0F:
        return 'SHIFT IMM (%06X)' % w
    if tb == 0x10:
        return 'SHIFT + MOVE (%06X)' % w
    if tb == 0x11:
        return 'SHIFT + PM(I%d,M%d) (%06X)' % (4 + bits(w, 2, 2), 4 + bits(w, 0, 2), w)
    if tb in (0x12, 0x13):
        t = 4 if bits(w, 16, 1) else 0
        return 'SHIFT + DM(I%d,M%d) (%06X)' % (t + bits(w, 2, 2), t + bits(w, 0, 2), w)
    if 0x14 <= tb <= 0x17:
        return 'DO $%04X UNTIL %X' % (bits(w, 4, 14), bits(w, 0, 4))
    if 0x18 <= tb <= 0x1F:
        return '%s%s $%04X' % (COND[bits(w, 0, 4)], 'CALL' if bits(w, 18, 1) else 'JUMP', bits(w, 4, 14))
    if 0x20 <= tb <= 0x27:
        return '%s%s' % (COND[bits(w, 0, 4)], alumac(w))
    if 0x28 <= tb <= 0x2F:
        return '%s, %s = %s' % (alumac(w), REG[0][bits(w, 4, 4)], REG[0][bits(w, 0, 4)])
    if 0x30 <= tb <= 0x3F:
        return '%s = $%04X' % (REG[bits(w, 18, 2)][bits(w, 0, 4)], bits(w, 4, 14))
    if 0x40 <= tb <= 0x4F:
        return '%s = $%04X' % (REG[0][bits(w, 0, 4)], bits(w, 4, 16))
    if 0x50 <= tb <= 0x5F:
        side = 'PM(I%d,M%d) = %s' % (4 + bits(w, 2, 2), 4 + bits(w, 0, 2), REG[0][bits(w, 4, 4)]) if bits(w, 19, 1) \
               else '%s = PM(I%d,M%d)' % (REG[0][bits(w, 4, 4)], 4 + bits(w, 2, 2), 4 + bits(w, 0, 2))
        return '%s, %s' % (alumac(w), side) if bits(w, 13, 5) else side
    if 0x60 <= tb <= 0x7F:
        t = 4 if bits(w, 20, 1) else 0
        side = 'DM(I%d,M%d) = %s' % (t + bits(w, 2, 2), t + bits(w, 0, 2), REG[0][bits(w, 4, 4)]) if bits(w, 19, 1) \
               else '%s = DM(I%d,M%d)' % (REG[0][bits(w, 4, 4)], t + bits(w, 2, 2), t + bits(w, 0, 2))
        return '%s, %s' % (alumac(w), side) if bits(w, 13, 5) else side
    if 0x80 <= tb <= 0x9F:
        g = bits(w, 18, 2)
        if bits(w, 20, 1):
            return 'DM($%04X) = %s' % (bits(w, 4, 14), REG[g][bits(w, 0, 4)])
        return '%s = DM($%04X)' % (REG[g][bits(w, 0, 4)], bits(w, 4, 14))
    if 0xA0 <= tb <= 0xBF:
        t = 4 if bits(w, 20, 1) else 0
        return 'DM(I%d,M%d) = $%04X' % (t + bits(w, 2, 2), t + bits(w, 0, 2), bits(w, 4, 16))
    # 0xC0-0xFF: ALU/MAC with data & program memory read
    dx = ['AX0','AX1','MX0','MX1'][bits(w, 18, 2)]
    dy = ['AY0','AY1','MY0','MY1'][bits(w, 20, 2)]
    return '%s%s = DM(I%d,M%d), %s = PM(I%d,M%d)' % (
        (alumac(w) + ', ') if bits(w, 13, 5) else '',
        dx, bits(w, 2, 2), bits(w, 0, 2), dy, 4 + bits(w, 6, 2), 4 + bits(w, 4, 2))

def main():
    path = sys.argv[1]
    b = open(path, 'rb').read()
    words = [(b[i] << 16) | (b[i + 1] << 8) | b[i + 2] for i in range(0, len(b) - 2, 3)]
    if len(sys.argv) > 2 and sys.argv[2] == '--refs':
        for i, w in enumerate(words):
            if 0x80 <= (w >> 16) <= 0x9F:
                a = bits(w, 4, 14)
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
