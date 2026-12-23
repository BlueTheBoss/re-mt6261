#!/usr/bin/env python3
"""DSP firmware analysis helper (MT6261 audio DSP).

Current ISA model (H, from HW_PROBES P14): 24-bit big-endian words,
memory-op family {opcode8, addr16 BE}; DSP data space word-addressed
with DPRAM at address 0 ((0x82200000 + n) -> n/2).

Usage:
  tools/dsp_isa.py words <file>...        word listing with decode
  tools/dsp_isa.py mailbox <file>...      find DPRAM mailbox refs
  tools/dsp_isa.py ctx <file> <wordidx> [n]  annotated window
  tools/dsp_isa.py hist <file>            opcode histogram
"""
import sys

# DPRAM mailbox word offsets (AP 0x82207xxx / 2), from inc_dpram.h + secmain.
MAILBOX = {
    0x3E2C: 'mbox 7C58 cmd/sts',
    0x3E2D: 'mbox 7C5A cmd/sts',
    0x3E05: 'mbox 7C0A status?',
    0x3F06: 'DSP_PCM_CTRL',
    0x3F07: 'DSP_PCM_R ptr',
    0x3F08: 'DSP_PCM_W ptr',
    0x3F30: 'ring len',
    0x3F36: 'ring addr',
    0x3F37: 'ring addr hi',
    0x3F38: 'ring pagenum',
    0x3EE5: 'dca 7DCA lo',
}


def words(path):
    b = open(path, 'rb').read()
    return [(b[i] << 16) | (b[i + 1] << 8) | b[i + 2] for i in range(0, len(b) - 2, 3)]


def decode(w):
    return (w >> 16) & 0xFF, w & 0xFFFF


def main():
    if len(sys.argv) < 3:
        print(__doc__)
        return 1
    cmd, files = sys.argv[1], sys.argv[2:]
    for path in files:
        ws = words(path)
        if cmd == 'hist':
            from collections import Counter
            c = Counter(w >> 16 for w in ws)
            print('%s: %d words, %d distinct opcodes' % (path, len(ws), len(c)))
            print('  ' + ' '.join('%02X:%d' % (k, n) for k, n in c.most_common(16)))
        elif cmd == 'mailbox':
            for i, w in enumerate(ws):
                op, a = decode(w)
                if a in MAILBOX:
                    print('%s word %d (0x%04X): %06X  op=%02X %s' % (path, i, i, w, op, MAILBOX[a]))
        elif cmd == 'words':
            for i, w in enumerate(ws):
                op, a = decode(w)
                note = MAILBOX.get(a, '')
                print('%4d: %06X  op=%02X addr=%04X %s' % (i, w, op, a, note))
        elif cmd == 'ctx':
            if len(files) < 2:
                print('ctx needs <file> <wordidx> [n]')
                return 1
            path = files[0]
            idx = int(files[1], 0)
            n = int(files[2], 0) if len(files) > 2 else 16
            ws = words(path)
            for i in range(max(0, idx - n), min(len(ws), idx + n + 1)):
                op, a = decode(ws[i])
                mark = ' <== ' if i == idx else '     '
                note = MAILBOX.get(a, '')
                print('%4d: %06X  op=%02X addr=%04X %s%s' % (i, ws[i], op, a, note, mark))
            return 0
        else:
            print('unknown command', cmd)
            return 1
    return 0


if __name__ == '__main__':
    sys.exit(main())
