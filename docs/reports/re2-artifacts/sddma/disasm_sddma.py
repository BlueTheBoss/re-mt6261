#!/usr/bin/env python3
import struct, sys
from capstone import Cs, CS_ARCH_ARM, CS_MODE_THUMB
prim = open('/tmp/opencode/re_work/primary_inventory/primary.bin','rb').read()
BASE = 0x1000A5B0
md = Cs(CS_ARCH_ARM, CS_MODE_THUMB)
md.detail=False

def pool_val(va, op_str):
    # ldr rX, [pc, #imm]
    try:
        if '[pc' not in op_str: return None
        imm=int(op_str.split('#')[1].strip(']'),0)
        pool=((va+4)&~3)+imm
        if 0 <= pool-BASE < len(prim)-3:
            return pool, struct.unpack_from('<I',prim,pool-BASE)[0]
    except Exception:
        pass
    return None

def dis(va, n, label, out):
    out.write(f"\n=== {label} @{va:#x} len={n:#x} ===\n")
    o=va-BASE
    for ins in md.disasm(prim[o:o+n], va):
        extra=""
        p=pool_val(ins.address, ins.op_str)
        if p:
            extra=f"   ; pool {p[0]:#x}={p[1]:#010x} ({p[1]})"
            # if pool looks like thumb ptr in range, note target bytes
            if BASE <= p[1] < BASE+len(prim) and p[1]&1:
                extra+=f" thumb-> {p[1]-1:#x}"
        # raw bytes
        raw=prim[ins.address-BASE:ins.address-BASE+ins.size].hex()
        out.write(f"{ins.address:#010x}: {raw:<12} {ins.mnemonic:<8} {ins.op_str}{extra}\n")

def dump_words(va, n_words, label, out):
    out.write(f"\n=== WORDS {label} @{va:#x} ===\n")
    o=va-BASE
    for i in range(n_words):
        w=struct.unpack_from('<I',prim,o+i*4)[0]
        out.write(f"{va+i*4:#010x}: {w:#010x}  ({w})\n")

def find_bl(target):
    """scan for Thumb BL / BLX immediate to target. Decode approx: search all offsets even? BL is 32-bit, aligned 2. Brute disasm sliding? Simpler: scan halfwords for BL encoding."""
    hits=[]
    # Thumb BL: first hw 11110 S imm10, second hw 11 J1 1 J2 imm11
    tbl = target & ~1
    for off in range(0, len(prim)-4, 2):
        hw1, hw2 = struct.unpack_from('<HH', prim, off)
        if (hw1 & 0xF800)==0xF000 and (hw2 & 0xD000)==0xD000:
            S=(hw1>>10)&1; imm10=hw1&0x3FF; J1=(hw2>>13)&1; J2=(hw2>>11)&1; imm11=hw2&0x7FF
            I1 = 1-(J1^S); I2=1-(J2^S)
            imm = (S<<24)|(I1<<23)|(I2<<22)|(imm10<<12)|(imm11<<1)
            if S: imm -= (1<<25)
            va = BASE+off
            dest = va+4+imm
            # BLX dest must be even? Actually BLX imm has low bit 0; dest even.
            if dest==tbl or dest==target:
                hits.append((va, 'BL'))
        # BLX register is different; BLX imm: hw1 11110..., hw2 11 J1 0 J2 imm10H:0 ?? check: (hw2 & 0xD000)==0xC000 and bit12=0
        if (hw1 & 0xF800)==0xF000 and (hw2 & 0xD000)==0xC000 and ((hw2>>12)&1)==0:
            S=(hw1>>10)&1; imm10=hw1&0x3FF; J1=(hw2>>13)&1; J2=(hw2>>11)&1; imm10lo=(hw2&0x7FF)
            I1=1-(J1^S); I2=1-(J2^S)
            imm=(S<<24)|(I1<<23)|(I2<<22)|(imm10<<12)|(imm10lo<<2)
            if S: imm-=(1<<25)
            va=BASE+off; dest=va+4+imm
            if dest==tbl:
                hits.append((va,'BLXimm'))
    return hits

def find_word(val):
    hits=[]
    b=struct.pack('<I', val)
    i=0
    while True:
        j=prim.find(b,i)
        if j<0: break
        hits.append(BASE+j); i=j+1
    return hits

def main():
    out=open('/tmp/opencode/re2/sddma/all_disasm.txt','w')
    for va,n,label in [
        (0x1001063C,0x80,"MSDC0 init 0x1001063C"),
        (0x10011D20,0x1D0,"Builder 0x10011D20 (to 0x10011EF0 incl pools)"),
        (0x10011EE0,0x80,"Divider 0x10011EE0"),
        (0x10011F44,0x300,"Send routine called at end of builder 0x10011F44"),
        (0x10011EC9,0x20,"Resp-template stub 0x10011EC9 (odd)"),
        (0x1000EC24,0x400,"Caller 0x1000EC24 (extended)"),
        (0x1000EA00,0x300,"Context before caller 0x1000EA00"),
        (0x1000E000,0x300,"Earlier SD cluster 0x1000E000"),
        (0x10039DA4,0x400,"Generic GDMA helper 0x10039DA4 full"),
        (0x10037FBC,0x400,"Template family 0x10037FBC"),
        (0x10037CA8,0x120,"Check helper 0x10037CA8 called by builder"),
    ]:
        dis(va,n,label,out)
    dump_words(0x10037FBC, 64, "template words 0x10037FBC", out)
    dump_words(0x10011EB0, 32, "builder pools 0x10011EB0", out)
    dump_words(0x10011EC0, 32, "builder pools2", out)
    # searches
    out.write("\n=== BL/BLX-imm search ===\n")
    for tgt in [0x10011D20,0x1000EC24,0x10011F44,0x10039DA4,0x1001063C,0x10011EE0,0x10011EC9,0x10037FBC]:
        hits=find_bl(tgt)
        out.write(f"\n-- BL to {tgt:#x}: {len(hits)} hits\n")
        for va,k in hits:
            out.write(f"  {va:#x} {k}\n")
    out.write("\n=== Word literal search ===\n")
    for val in [0xF0057CA4,0xA0130000,0xA0070000,0xA0270000,0x10011D21,0x1000EC25,0x1000EC24]:
        hits=find_word(val)
        out.write(f"\n-- word {val:#x}: {len(hits)} hits: "+", ".join(f"{h:#x}" for h in hits[:200])+"\n")
    out.close()
    print("wrote all_disasm.txt")

if __name__=="__main__":
    main()
