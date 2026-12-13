#!/usr/bin/env python3
"""Systematic residual-blob identification campaign.
Writes residual_attempts.log, residual_decoded.bin, residual_decoded/subNN.bin
All attempts logged with exact parameters + outcome (output bytes / error point).
"""
import lzma, struct, hashlib, math, os, re, subprocess, sys, zlib, bz2, collections
BASE='/tmp/opencode/re2/dsp'
dump=open('/home/armevox/lava/dump.bin','rb').read()
resid=dump[0xB1B20:0xBA253]
sec=open('/tmp/opencode/re_work/secmain_regen/secmain.bin','rb').read(); S=0xF02684CC
log=[]
def L(s=''):
    print(s); log.append(s)
def sha(b): return hashlib.sha256(b).hexdigest()
L(f"residual flash 0xB1B20-0xBA253 VA 0x100B1B20-0x100BA252 len={len(resid)} sha256={sha(resid)}")
open(f'{BASE}/residual.bin','wb').write(resid)
# entropy
def ent(b):
    c=collections.Counter(b); n=len(b)
    return -sum(v/n*math.log2(v/n) for v in c.values()) if n else 0
L(f"entropy whole = {ent(resid):.3f} bits/B; distinct bytes={len(set(resid))}")
for i in range(0,len(resid),8192):
    L(f" entropy @{i:#06x} len={len(resid[i:i+8192])} H={ent(resid[i:i+8192]):.3f}")
L(f"first64: {resid[:64].hex(' ')}")
L(f"last64:  {resid[-64:].hex(' ')}")
L("first u32le words: "+",".join(hex(struct.unpack_from('<I',resid,i*4)[0]) for i in range(8)))
L("first u32be words: "+",".join(hex(struct.unpack_from('>I',resid,i*4)[0]) for i in range(8)))
L(f"as u16le[0..7]: {[hex(x) for x in struct.unpack_from('<8H',resid,0)]}")
# XOR period IC-ish: match fraction at lag p
best=[]
for p in range(1,65):
    m=sum(1 for i in range(len(resid)-p) if resid[i]==resid[i+p])/(len(resid)-p)
    best.append((m,p))
best.sort(reverse=True)
L(f"lag-match max (random~0.0039): {[(p,round(m,5)) for m,p in best[:5]]}")
# single-byte XOR printable score
scores=[]
for k in range(256):
    dec=bytes(b^k for b in resid[:4096])
    sc=sum(1 for b in dec if 32<=b<127 or b in (0,9,10,13))/len(dec)
    scores.append((sc,k))
scores.sort(reverse=True)
L(f"single-byte XOR best printable scores (first4096): {[(hex(k),round(s,3)) for s,k in scores[:3]]} (plain={sum(1 for b in resid[:4096] if 32<=b<127 or b in (0,9,10,13))/4096:.3f})")
for name,magic in [('GIF89a',b'GIF89a'),('JPEG',b'\xff\xd8\xff'),('PNG',b'\x89PNG'),('RIFF',b'RIFF'),('XZ',b'\xfd7zXZ'),('gzip',b'\x1f\x8b'),('ALICE',b'ALICE'),('CAKE',b'CAKE'),('zlib789c',b'\x78\x9c'),('zlib7801',b'\x78\x01'),('zlib78da',b'\x78\xda')]:
    idx=[]; i=0
    while True:
        j=resid.find(magic,i)
        if j<0: break
        idx.append(hex(j)); i=j+1
    L(f"magic {name}: {len(idx)} hits {idx[:8]}")
strs=[hex(m.start()) for m in re.finditer(rb'[\x20-\x7e]{6,}',resid)]
L(f"ascii strings >=6 in residual: {len(strs)} {strs[:10]}")
strs16=[hex(m.start()) for m in re.finditer(rb'(?:[\x20-\x7e]\x00){6,}',resid)]
L(f"utf16le strings >=6 chars: {len(strs16)} {strs16[:10]}")

def trial_raw(data,props,dict_size,label,chunk=256):
    pb=props//45; rem=props%45; lp=rem//9; lc=rem-lp*9
    try:
        dec=lzma.LZMADecompressor(format=lzma.FORMAT_RAW, filters=[{"id":lzma.FILTER_LZMA1,"dict_size":dict_size,"lc":lc,"lp":lp,"pb":pb}])
    except Exception as e:
        L(f"{label}: INIT ERR {e!r}"); return b''
    out=b''; err=None; fed=0
    for i in range(0,len(data),chunk):
        c=data[i:i+chunk]
        try: out+=dec.decompress(c); fed+=len(c)
        except Exception as e: err=f"@{i} (fed_before={fed}) {e}"; break
        if dec.eof: break
    L(f"{label}: out={len(out)} fed_ok={fed} eof={dec.eof} err={err} sha_out={sha(out)[:16] if out else '-'} head={out[:24].hex()}")
    return out

def trial_alone(data,label,chunk=1024):
    dec=lzma.LZMADecompressor(format=lzma.FORMAT_ALONE)
    out=b''; err=None; fed=0
    for i in range(0,len(data),chunk):
        c=data[i:i+chunk]
        try: out+=dec.decompress(c); fed+=len(c)
        except Exception as e: err=f"@{i} (fed_before={fed}) {e}"; break
        if dec.eof: break
    unused=len(dec.unused_data) if dec.eof else None
    L(f"{label}: out={len(out)} fed_ok={fed} eof={dec.eof} unused={unused} err={err}")
    return out

L("\n=== A. whole-residual offset0 attempts ===")
trial_alone(resid,"A1 FORMAT_ALONE as-is @off0")
try:
    dec=lzma.LZMADecompressor(format=lzma.FORMAT_XZ); out=dec.decompress(resid)
    L(f"A2 FORMAT_XZ: out={len(out)} eof={dec.eof}")
except Exception as e: L(f"A2 FORMAT_XZ: ERR {e!r} out=0")
for off in (0,5):
    for wbits,wname in [(15,'zlib'),(-15,'raw-deflate'),(31,'gzip')]:
        try:
            o=zlib.decompressobj(wbits); out=o.decompress(resid[off:]); out+=o.flush()
            L(f"A3 zlib wbits={wbits}@{off}: out={len(out)} eof={o.eof} unused={len(o.unused_data)}")
        except Exception as e: L(f"A3 zlib wbits={wbits}@{off}: ERR {e!r}")
    try:
        out=bz2.decompress(resid[off:]); L(f"A3 bz2@{off}: out={len(out)}")
    except Exception as e: L(f"A3 bz2@{off}: ERR {e!r}")
for props in (0x5C,0x5D,0x5E):
    for ds in (0x10000,0x100000,0x400000):
        trial_raw(resid,props,ds,f"A4 RAW off0 props={props:#04x} dict={ds:#x}")
for props in (0x5C,0x5D):
    for ds in (0x10000,0x400000):
        for unp,uname in [(0xFFFFFFFFFFFFFFFF,'unknown'),(34611,'34611'),(65536,'65536'),(0x8000,'0x8000')]:
            hdr=bytes([props])+struct.pack('<I',ds)+struct.pack('<Q',unp)
            trial_alone(hdr+resid,f"A5 ALONE-synth off0 props={props:#04x} dict={ds:#x} unp={uname}",1024)
L("\n=== B. offset+5 (skip 5B header) whole attempts ===")
for props in (0x5C,0x5D,0x5E):
    for ds in (0x10000,0x400000):
        trial_raw(resid[5:],props,ds,f"B1 RAW off5 props={props:#04x} dict={ds:#x}")
for props in (0x5D,):
    for ds in (0x10000,):
        for unp,uname in [(0xFFFFFFFFFFFFFFFF,'unknown'),(3882,'3882'),(65536,'65536')]:
            hdr=bytes([props])+struct.pack('<I',ds)+struct.pack('<Q',unp)
            trial_alone(hdr+resid[5:],f"B2 ALONE-synth off5 props={props:#04x} dict={ds:#x} unp={uname}",256)

L("\n=== C. C preset-dict raw decoder (lzma_raw_preset2, fixed dict_use) ===")
subprocess.run(['gcc','-O2','-o',f'{BASE}/lzma_raw_preset2',f'{BASE}/lzma_raw_preset2.c','-llzma'],check=False)
open(f'{BASE}/residual_off5.bin','wb').write(resid[5:])
open(f'{BASE}/zeros64k.bin','wb').write(b'\x00'*0x10000)
dicts={'zeros64k':f'{BASE}/zeros64k.bin','zeros4m':f'{BASE}/zeros4m.bin','secmain':'/tmp/opencode/re_work/secmain_regen/secmain.bin','secmain_pre':'/tmp/opencode/re_work/secmain_regen/secmain_mtk_prepatch.bin','alice2t':'/tmp/opencode/re_work/alice2_islands/alice2_decomp_translated.bin','alice2r':'/tmp/opencode/re_work/alice2_islands/alice2_decomp_raw_hwstream.bin','islandBcat':f'{BASE}/islandb_decoded_concat.bin','primary':'/tmp/opencode/re_work/primary_inventory/primary.bin'}
if not os.path.exists(f'{BASE}/zeros4m.bin'): open(f'{BASE}/zeros4m.bin','wb').write(b'\x00'*0x400000)
if not os.path.exists(f'{BASE}/islandb_decoded_concat.bin'):
    _cat=b''.join(open(f'/tmp/opencode/re_work/alice2_islands/island_b/chunk{i:02d}_decoded.bin','rb').read() for i in range(1,61))
    open(f'{BASE}/islandb_decoded_concat.bin','wb').write(_cat)
def ctry(dictpath,inpath,dict_size,lc,lp,pb,dict_use,label):
    outp=f'{BASE}/ctry_out.bin'
    r=subprocess.run([f'{BASE}/lzma_raw_preset2',dictpath,inpath,outp,str(dict_size),str(lc),str(lp),str(pb),str(dict_use)],capture_output=True,text=True)
    out=open(outp,'rb').read() if os.path.exists(outp) else b''
    L(f"{label}: rc={r.returncode} out={len(out)} stderr={r.stderr.strip()!r} sha={sha(out)[:16] if out else '-'}")
    return out
for dn,dp in dicts.items():
    ctry(dp,f'{BASE}/residual.bin',0x10000,3,0,2,0,f"C1 whole@off0 dict={dn} dictsize=0x10000 lc3lp0pb2 dict_use=fullfile")
for dn,dp in dicts.items():
    ctry(dp,f'{BASE}/residual_off5.bin',0x10000,3,0,2,0,f"C2 whole@off5 dict={dn} dictsize=0x10000 lc3lp0pb2 dict_use=fullfile")
for dn in ('secmain','alice2t'):
    ctry(dicts[dn],f'{BASE}/residual_off5.bin',0x400000,3,0,2,0,f"C3 whole@off5 dict={dn} dictsize=0x400000 lc3lp0pb2")

L("\n=== D. 5-byte header scan {props,dictLE,nextbyte==0} over residual ===")
valid_dicts={0x1000,0x2000,0x4000,0x8000,0x10000,0x20000,0x40000,0x80000,0x100000,0x200000,0x400000,0x800000}
cands=[]
for i in range(len(resid)-5):
    p=resid[i]
    if p>225: continue
    pb=p//45; rem=p%45; lp=rem//9; lc=rem-lp*9
    if lc+lp>4: continue
    ds=struct.unpack_from('<I',resid,i+1)[0]
    if ds in valid_dicts and resid[i+5]==0:
        cands.append(i)
L(f"candidates ({len(cands)}): {[hex(c) for c in cands]}")
L("all candidates props/dict: "+str([(hex(c),hex(resid[c]),hex(struct.unpack_from('<I',resid,c+1)[0])) for c in cands]))
# broader scan: any dict >=4096 <=8MiB (not just powers in set), props valid, next byte 0
broad=[]
for i in range(len(resid)-5):
    p=resid[i]
    if p>225: continue
    pb=p//45; rem=p%45; lp=rem//9; lc=rem-lp*9
    if lc+lp>4: continue
    ds=struct.unpack_from('<I',resid,i+1)[0]
    if 4096<=ds<=0x800000 and resid[i+5]==0:
        broad.append((i,p,ds))
L(f"broad scan (dict 4096..8MiB any): {len(broad)} hits; non-power/non-64k extra: {[(hex(i),hex(p),hex(ds)) for i,p,ds in broad if ds!=0x10000][:20]}")

L("\n=== E. per-substream decode (16) liblzma RAW props0x5D dict0x10000 loud ===")
# secmain descriptor packed/unpacked: at pool-0x28 / pool-0x24 (words -10/-9 rel src word)
desc_pool_fileoffs=[0x118800,0x11BA3C,0x11BC7C,0x118C48,0x11906C,0x119328,0x11990C,0x1199CC,0x119ADC,0x119E0C,0x11A030,0x11A5B8,0x11AA30,0x11ACB4,0x11B0FC,0x11B528]
# order by residual offset:
order=[0,0xB23,0x1A9E,0x1D2B,0x2554,0x2DC9,0x3562,0x46EB,0x4833,0x4A17,0x4F89,0x531F,0x5FAE,0x6A08,0x706C,0x7AFB]
# map resid off -> pool fileoff via secmain search
pool_by_off={}
for off in order:
    va=0x100B1B20+off; j=sec.find(struct.pack('<I',va)); pool_by_off[off]=j
os.makedirs(f'{BASE}/residual_decoded',exist_ok=True)
concat=b''
dec_cache={}
for idx,off in enumerate(order):
    nxt=order[idx+1] if idx+1<len(order) else len(resid)
    j=pool_by_off[off]
    tpack=struct.unpack_from('<I',sec,j-0x28)[0]; tunp=struct.unpack_from('<I',sec,j-0x24)[0]
    payload=resid[off+5:nxt]
    dec=lzma.LZMADecompressor(format=lzma.FORMAT_RAW, filters=[{"id":lzma.FILTER_LZMA1,"dict_size":0x10000,"lc":3,"lp":0,"pb":2}])
    out=b''; err=None
    for i in range(0,len(payload),256):
        try: out+=dec.decompress(payload[i:i+256])
        except Exception as e: err=f"@{i} {e}"; break
        if dec.eof: break
    span=nxt-off
    trunc=out[:tunp]
    dec_cache[idx]=trunc
    concat+=trunc
    open(f'{BASE}/residual_decoded/sub{idx+1:02d}.bin','wb').write(trunc)
    L(f"E{idx+1} resid@{off:#06x} hdrVA={0x100B1B20+off:#x} span={span} table_packed={tpack} span-table={span-tpack} payload={len(payload)} liblzma_out={len(out)} table_unp={tunp} out-table={len(out)-tunp} eof={dec.eof} err={err} trunc_sha={sha(trunc)} extra_tail={out[tunp:].hex() if len(out)>tunp else ''} head={trunc[:32].hex(' ')} H={ent(trunc):.2f}")
    strs=[m.group()[:40] for m in re.finditer(rb'[\x20-\x7e]{6,}',trunc)]
    L(f"   strings>=6: {strs[:5]} utf16: {[m.group()[:40] for m in re.finditer(rb'(?:[\\x20-\\x7e]\\x00){6,}',trunc)][:3]} magics: {[n for n,m in [('GIF89a',b'GIF89a'),('JPEG',b'\xff\xd8\xff'),('PNG',b'\x89PNG'),('RIFF',b'RIFF')] if m in trunc]}")
open(f'{BASE}/residual_decoded.bin','wb').write(concat)
L(f"E concat(trunc to table sizes) len={len(concat)} sha256={sha(concat)}")
# duplicates vs islandB decoded?
import glob
bhashes={}
for f in sorted(glob.glob('/tmp/opencode/re_work/alice2_islands/island_b/chunk*_decoded.bin')):
    bhashes[sha(open(f,'rb').read())]=os.path.basename(f)
for idx,trunc in dec_cache.items():
    if sha(trunc) in bhashes: L(f"E sub{idx+1} DUPLICATE of {bhashes[sha(trunc)]}")
L("E duplicate check vs IslandB60 done (silence=no duplicates)")

L("\n=== F. per-substream preset-dict independence (C, dict_size=0x10000 dict_use=last65536) ===")
for dn,dp in [('zeros64k',dicts['zeros64k']),('islandBcat',dicts['islandBcat']),('secmain',dicts['secmain']),('alice2t',dicts['alice2t'])]:
    d=open(dp,'rb').read()
    L(f"F dict {dn} lastbyte={d[-1]:#04x}")
for idx,off in enumerate(order):
    nxt=order[idx+1] if idx+1<len(order) else len(resid)
    open(f'{BASE}/sub_payload.bin','wb').write(resid[off+5:nxt])
    j=pool_by_off[off]; tunp=struct.unpack_from('<I',sec,j-0x24)[0]
    res={}
    for dn,dp in [('zeros64k',dicts['zeros64k']),('islandBcat',dicts['islandBcat']),('secmain',dicts['secmain']),('alice2t',dicts['alice2t'])]:
        outp=f'{BASE}/sub_out.bin'
        r=subprocess.run([f'{BASE}/lzma_raw_preset2',dp,f'{BASE}/sub_payload.bin',outp,'65536','3','0','2','65536'],capture_output=True,text=True)
        out=open(outp,'rb').read()
        res[dn]=(len(out),sha(out[:tunp])[:12],r.stderr.strip())
    L(f"F{idx+1} tunp={tunp} {res}")

L("\n=== G. MTK segmented decoder emulation sub1 (0x10046BF0) ===")
try:
    r=subprocess.run([sys.executable,f'{BASE}/mtk_test_sub1.py','3882'],capture_output=True,text=True,timeout=180)
    tail=[l for l in r.stdout.splitlines() if any(k in l for k in ('emu ','blocks','*unpacked','out sha','liblzma','MTK==','diff bytes','ALLOC'))]
    L(f"G rc={r.returncode} lines={tail} stderr_tail={r.stderr[-300:]!r}")
except Exception as e:
    L(f"G ERR {e!r}")

L("\n=== H. ALICE/unalice test ===")
try:
    r=subprocess.run([sys.executable,'/tmp/opencode/re_work/alice2_islands/tools/unalice.py',f'{BASE}/residual.bin'],capture_output=True,text=True,timeout=60,cwd=BASE)
    L(f"H unalice rc={r.returncode} stdout_tail={r.stdout[-500:]!r} stderr_tail={r.stderr[-800:]!r}")
except Exception as e: L(f"H unalice ERR {e!r}")
try:
    import bitstring; L("H bitstring import OK")
except Exception as e: L(f"H bitstring import ERR {e!r}")
try:
    import lz4; L("H lz4 import OK")
except Exception as e: L(f"H lz4 import ERR {e!r} (not attempted)")
try:
    import zstandard; L("H zstandard import OK")
    import io as _io
    for _off in (0,5):
        try:
            _out=zstandard.ZstdDecompressor().decompress(resid[_off:], max_output_size=200000)
            L(f"H2 zstd@{_off}: out={len(_out)}")
        except Exception as e: L(f"H2 zstd@{_off}: ERR {e!r}")
        try:
            _out=zstandard.ZstdDecompressor().stream_reader(_io.BytesIO(resid[_off:])).read()
            L(f"H2 zstd-stream@{_off}: out={len(_out)}")
        except Exception as e: L(f"H2 zstd-stream@{_off}: ERR {type(e).__name__} {e!r}")
except Exception as e: L(f"H zstandard import ERR {e!r} (not attempted)")

open(f'{BASE}/residual_attempts.log','w').write("\n".join(log)+"\n")
print(f"\nwrote {BASE}/residual_attempts.log ({len(log)} lines), residual_decoded.bin {len(concat)}B sha={sha(concat)}")
