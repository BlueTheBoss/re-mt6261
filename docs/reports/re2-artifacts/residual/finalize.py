#!/usr/bin/env python3
"""Finalize residual audit: byte accounting, functions_addendum.csv,
bt_boundaries.csv, cluster_summary.csv, REPORT.md.
READ-ONLY inputs; writes only under /tmp/opencode/re2/residual/."""
import csv, json, math, struct, collections, bisect, hashlib
from pathlib import Path
from capstone import Cs, CS_ARCH_ARM, CS_MODE_ARM, CS_MODE_THUMB, CS_GRP_JUMP
from capstone.arm import ARM_OP_REG, ARM_OP_IMM, ARM_OP_MEM, ARM_REG_PC, ARM_CC_AL

SRC=Path("/tmp/opencode/re_work/primary_inventory"); OUT=Path("/tmp/opencode/re2/residual")
BASE=0x1000A5B0; BT0=0x1007C9E6; BT_LEN=0x7228; BT_END=BT0+BT_LEN; BT_TASK_END=0x1008440E
img=(SRC/"primary.bin").read_bytes(); N=len(img)
def va(s): return int(s,16) if isinstance(s,str) else s
def off(v): return v-BASE
def in_img(v): return BASE<=v<BASE+N
def rd32(v):
    o=off(v); return struct.unpack_from("<I",img,o)[0] if 0<=o<=N-4 else None
md_t=Cs(CS_ARCH_ARM,CS_MODE_THUMB); md_t.detail=True
md_a=Cs(CS_ARCH_ARM,CS_MODE_ARM); md_a.detail=True
_cache={}
def decode(addr,mode):
    k=(addr,mode)
    if k in _cache: return _cache[k]
    o=off(addr); res=None
    if 0<=o<N:
        md=md_t if mode=="thumb" else md_a
        try: lst=list(md.disasm(img[o:o+16],addr,count=1))
        except Exception: lst=[]
        res=lst[0] if lst else None
    if len(_cache)<2000000: _cache[k]=res
    return res
def reg_name(ins,op):
    try: return ins.reg_name(op.reg)
    except Exception: return None
def is_uncond_pc_terminal(ins):
    if ins.cc!=ARM_CC_AL: return False
    m=ins.mnemonic; ops=ins.operands
    if m.startswith("bx"): return True
    if m in ("tbb","tbh"): return True
    if not ops: return False
    def op_pc(o): return o.type==ARM_OP_REG and reg_name(ins,o)=="pc"
    if m.startswith(("pop","ldm","ldmia","ldmdb","ldmfd","ldmib")) and any(op_pc(o) for o in ops): return True
    if m.startswith(("mov","add","sub","rsb")) and op_pc(ops[0]): return True
    if m.startswith("ldr") and op_pc(ops[0]): return True
    return False
def literal_pool_addr(ins,mode):
    if not ins.mnemonic.startswith("ldr"): return None
    ops=ins.operands
    if len(ops)<2 or ops[0].type!=ARM_OP_REG or ops[1].type!=ARM_OP_MEM: return None
    mem=ops[1].mem
    if mem.base!=ARM_REG_PC or mem.index!=0: return None
    return (((ins.address+4)&~3)+mem.disp) if mode=="thumb" else (ins.address+8+mem.disp)
FUNCROWS=[]; KNOWN_STARTS=set()
for r in csv.DictReader(open(SRC/"functions.csv")):
    r["_s"]=va(r["start_va"]); r["_e"]=va(r["end_va"]); r["_span"]=int(r["size_span"])
    FUNCROWS.append(r); KNOWN_STARTS.add(r["_s"])
FUNC_BY_START={r["_s"]:r for r in FUNCROWS}
def is_garbage_mnemonic(m):
    if m.startswith(("ldc","stc","cdp","mcrr","mrrc","mcr","mrc")): return True
    if m.startswith("v") and len(m)>1 and m[1].isalpha(): return True
    return False
def plausible_ext(t):
    t&=~1
    return (0x10240000<=t<0x10400000 or 0xF0000000<=t<0xF0400000 or 0x70000000<=t<0x70100000
            or 0x10000000<=t<BASE+N or BASE+N<=t<0x10100000)
def traverse(start,mode,limit=6000,bug_compat=False,prune_invalid=False):
    visited={}; work=[start]; calls=[]; branches=[]; pools=[]; tails=[]
    returns=0; wild=0; invalid=0; invalid_sites=[]; garbage=[]; pruned=[]
    steps=0
    while work:
        addr=work.pop()
        while True:
            steps+=1
            if steps>limit*80: break
            if addr in visited: break
            if not in_img(addr): break
            if addr!=start and addr in KNOWN_STARTS:
                tails.append(addr); break
            ins=decode(addr,mode)
            if ins is None:
                invalid+=1
                if len(invalid_sites)<6: invalid_sites.append((hex(addr),img[off(addr):off(addr)+4].hex()))
                if prune_invalid: pruned.append(addr)
                break
            visited[addr]=ins
            if len(visited)>limit: break
            if is_garbage_mnemonic(ins.mnemonic): garbage.append((hex(addr),ins.mnemonic,ins.op_str))
            m=ins.mnemonic; ops=ins.operands; sz=ins.size
            pool=literal_pool_addr(ins,mode)
            if pool is not None and in_img(pool):
                v=rd32(pool); dest=reg_name(ins,ops[0]) if ops else None
                pools.append((addr,pool,v,dest))
                if dest=="pc":
                    if v is not None and in_img(v&~1) and (v&~1) not in KNOWN_STARTS and (v&~1)!=start: work.append(v&~1)
                    elif v is not None and (v&~1) in KNOWN_STARTS: tails.append(v&~1)
                    break
            if m in ("bl","blx") and ops and ops[0].type==ARM_OP_IMM:
                t=ops[0].imm&~1; cmode=("thumb" if mode=="arm" else "arm") if m=="blx" else mode
                calls.append((addr,t,cmode)); addr+=sz; continue
            if m=="blx" and ops and ops[0].type==ARM_OP_REG: addr+=sz; continue
            if m.startswith("bx") and ops and ops[0].type==ARM_OP_REG:
                if reg_name(ins,ops[0])=="lr": returns+=1
                break
            if CS_GRP_JUMP in ins.groups and ops and ops[0].type==ARM_OP_IMM and m not in ("bl","blx"):
                t=ops[0].imm&~1; branches.append((addr,t,ins.cc==ARM_CC_AL,m))
                if bug_compat and ins.cc!=ARM_CC_AL: addr+=sz; continue
                if ins.cc==ARM_CC_AL:
                    if in_img(t):
                        if t in KNOWN_STARTS and t!=start: tails.append(t); break
                        addr=t; continue
                    else:
                        if not plausible_ext(t): wild+=1
                        break
                else:
                    if in_img(t):
                        if t in KNOWN_STARTS and t!=start: tails.append(t)
                        elif t not in visited: work.append(t)
                    elif not plausible_ext(t): wild+=1
                    addr+=sz; continue
            if m in ("cbz","cbnz") and ops and ops[0].type==ARM_OP_IMM:
                t=ops[0].imm&~1
                if in_img(t) and t not in visited: work.append(t)
                addr+=sz; continue
            if is_uncond_pc_terminal(ins): returns+=1; break
            addr+=sz
        if len(visited)>limit: break
    bad_bl=[(hex(a),hex(t)) for a,t,_ in calls if not in_img(t) and not plausible_ext(t)]
    end=(max(visited)+decode(max(visited),mode).size) if visited else start
    return {"start":start,"mode":mode,"visited":visited,"end":end,"span":end-start,
            "code_bytes":sum(i.size for i in visited.values()),"instr":len(visited),
            "calls":calls,"branches":branches,"pools":pools,"tails":tails,"returns":returns,
            "wild":wild,"invalid":invalid,"invalid_sites":invalid_sites,"bad_bl":bad_bl,
            "garbage":garbage,"pruned":pruned,"truncated":len(visited)>limit}
def mask_of(tr):
    m=bytearray(N)
    for a,ins in tr["visited"].items():
        o=off(a)
        for i in range(ins.size):
            if 0<=o+i<N: m[o+i]=1
    return m
def entropy(d):
    if not d: return 0.0
    c=collections.Counter(d); L=len(d); return -sum(v/L*math.log2(v/L) for v in c.values())

print("recomputing sweep-exact + proper traversals...",flush=True)
owner_sweep={}; sweep_tr={}; pool_mask=bytearray(N)
for r in FUNCROWS:
    tr=traverse(r["_s"],r["mode"],bug_compat=True); sweep_tr[r["_s"]]=tr
    for a in tr["visited"]:
        if a not in owner_sweep: owner_sweep[a]=r["_s"]
    for (ia,pool,v,dest) in tr["pools"]:
        po=off(pool)
        if 0<=po<N-3:
            for i in range(4): pool_mask[po+i]=1
sweep_code=bytearray(N)
for a,s in owner_sweep.items():
    ins=decode(a,FUNC_BY_START[s]["mode"]); o=off(a)
    for i in range(ins.size): sweep_code[o+i]=1
owner_proper={}; proper_tr={}
for r in FUNCROWS:
    tr=traverse(r["_s"],r["mode"],bug_compat=False); proper_tr[r["_s"]]=tr
    for a in tr["visited"]:
        if a not in owner_proper: owner_proper[a]=r["_s"]
proper_code=bytearray(N)
for a,s in owner_proper.items():
    ins=decode(a,FUNC_BY_START[s]["mode"]); o=off(a)
    for i in range(ins.size): proper_code[o+i]=1
garbage_owners={s for s,tr in proper_tr.items() if tr["garbage"]}
KNOWN_DATA=[(0x1000A5D0,0x1000A5F0,"vector_literals"),(0x1000A5F0,0x1000A670,"reset_header"),
 (0x10064418,0x10064E50,"task_config"),(0x10067074,0x1007C508,"island_A"),(0x10084BC0,0x100BA254,"island_B"),
 (0x1008467A,0x10084734,"FM_init_table"),(0x10083C14,0x10083D04,"GPIO_board_struct(sweep range)"),
 (0x10066F40,0x10067074,"BT_script+USB_desc"),(0x100BA963,0x100BAE78,"module_task_names"),
 (0x100BAF14,0x100BAF50,"DPRAM_bank"),(0x100BAF90,0x100BB208,"ISO8859_font_subtables"),
 (0x100BC487,0x100BC75C,"font_charmap"),(0x100BF70C,0x100BF9F8,"BT_SDP_attr"),
 (0x100BFAF4,0x100BFB40,"LCD_GC9106_ops"),(0x100BFB44,0x100BFB94,"LCD_ST7735S_ops"),
 (0x100C13B0,0x100C2100,"NVRAM_LID_table")]
known_mask=bytearray(N)
for s,e,_ in KNOWN_DATA:
    for v in range(max(s,BASE),min(e,BASE+N)): known_mask[off(v)]=1
# string/zero/ff/ptrtab heuristics over non-code non-pool (sweep logic)
def in_class_codepool(i): return sweep_code[i] or pool_mask[i]
string_mask=bytearray(N); i=0
while i<N:
    if in_class_codepool(i): i+=1; continue
    if 0x20<=img[i]<=0x7e:
        j=i
        while j<N and 0x20<=img[j]<=0x7e and not in_class_codepool(j): j+=1
        if j-i>=8:
            k=j+(1 if j<N and img[j]==0 and not in_class_codepool(j) else 0)
            for t in range(i,k): string_mask[t]=1
            i=k; continue
        i=j+1; continue
    i+=1
utf16_mask=bytearray(N); i=0
while i+1<N:
    if in_class_codepool(i) or in_class_codepool(i+1): i+=1; continue
    if 0x20<=img[i]<=0x7e and img[i+1]==0:
        j=i; cnt=0
        while j+1<N and 0x20<=img[j]<=0x7e and img[j+1]==0 and not in_class_codepool(j): j+=2; cnt+=1
        if cnt>=6:
            for t in range(i,j): utf16_mask[t]=1
            i=j; continue
        i=j; continue
    i+=1
resid=bytearray(N)
for i in range(N):
    if not sweep_code[i] and not pool_mask[i] and not known_mask[i] and not string_mask[i] and not utf16_mask[i]: resid[i]=1
# zero/ff runs >=16 in resid
i=0; zero_mask=bytearray(N); ff_mask=bytearray(N)
while i<N:
    if not resid[i]: i+=1; continue
    b=img[i]; j=i
    while j<N and resid[j] and img[j]==b: j+=1
    if j-i>=16 and b==0:
        for t in range(i,j): zero_mask[t]=1
    elif j-i>=16 and b==0xFF:
        for t in range(i,j): ff_mask[t]=1
    i=j if j>i else i+1
for i in range(N):
    if zero_mask[i] or ff_mask[i]: resid[i]=0
def plausible_ptr(v):
    if v==0: return True,False
    t=v&~1
    if BASE<=t<BASE+N: return True,True
    for lo,hi in [(0xF0000000,0xF0400000),(0x70000000,0x70010000),(0x10240000,0x10300000)]:
        if lo<=t<hi: return True,False
    if 0<v<0x400000: return True,False
    return False,False
ptrtab_mask=bytearray(N); o=0
while o+4<=N:
    if not resid[o]: o+=4; continue
    run=[]
    while o+4<=N and resid[o]:
        v=struct.unpack_from("<I",img,o)[0]; ok,inprim=plausible_ptr(v)
        if not ok: break
        run.append((o,inprim)); o+=4
    if len(run)>=4 and sum(1 for _,f in run if f)>=1:
        for oo,_ in run:
            for t in range(oo,oo+4): ptrtab_mask[t]=1
    if not run: o+=4
for i in range(N):
    if ptrtab_mask[t] if False else ptrtab_mask[i]: resid[i]=0
recon_resid=sum(resid); recon_code=sum(sweep_code); recon_pool=sum(1 for i in range(N) if pool_mask[i] and not sweep_code[i])
recon_known=sum(known_mask); recon_string=sum(1 for i in range(N) if (string_mask[i] or utf16_mask[i]) and not sweep_code[i] and not pool_mask[i] and not known_mask[i])
print(f"RECON code={recon_code} pool={recon_pool} known={recon_known} stringish={recon_string} zero={sum(zero_mask)} ff={sum(ff_mask)} ptrtab={sum(ptrtab_mask)} resid={recon_resid} (published resid 204172 code 201782 pool 17090)")

summary=json.load(open(SRC/"summary.json"))
hunt=json.load(open(OUT/"gap_hunt.json"))
bt=json.load(open(OUT/"bt_audit.json"))
gaps_by_lo={}
for _g in hunt["gaps"]: gaps_by_lo.setdefault(_g["lo"],_g)  # first wins (duplicate 4F840: first has branch hits)

# ---- targeted traversals ----
def tr_mask_bytes(tr,lo,hi):
    return sum(ins.size for a,ins in tr["visited"].items() if lo<=a<hi)
verified_mask=bytearray(N); entry_mask=bytearray(N); cont_mask=bytearray(N)
def add_to(m,tr):
    for a,ins in tr["visited"].items():
        o=off(a)
        for i in range(ins.size):
            if 0<=o+i<N: m[o+i]=1
targeted={}
def T(name,start,mode,prune=False):
    tr=traverse(start,mode,prune_invalid=prune); targeted[name]=tr; return tr
# new entries
tr_D968=T("D968",0x1004D968,"thumb"); add_to(entry_mask,tr_D968); add_to(verified_mask,tr_D968)
tr_50038=T("50038",0x10050038,"thumb"); add_to(entry_mask,tr_50038); add_to(verified_mask,tr_50038)
tr_20B50=T("20B50",0x10020B50,"thumb"); add_to(entry_mask,tr_20B50); add_to(verified_mask,tr_20B50)
tr_1556C=T("1556C",0x1001556C,"thumb",prune=True); add_to(entry_mask,tr_1556C); add_to(verified_mask,tr_1556C)
tr_15BBC=T("15BBC",0x10015BBC,"thumb",prune=True); add_to(entry_mask,tr_15BBC); add_to(verified_mask,tr_15BBC)
for nm,seed in [("15BF0",0x10015BF0),("15C68",0x10015C68)]:
    tr=T(nm,seed,"thumb"); add_to(entry_mask,tr); add_to(verified_mask,tr)
tr_5FC94=T("5FC94",0x1005FC94,"thumb"); add_to(entry_mask,tr_5FC94); add_to(verified_mask,tr_5FC94)
# veneer 5FC8C ARM 8B
for i in range(8): verified_mask[off(0x1005FC8C)+i]=1; entry_mask[off(0x1005FC8C)+i]=1
# continuations: seeds from gap_hunt b_from_known (span_owner mode), plus proper owner traversals for 27321
CONT_DEF={
 "0x1006176c":("0x1006145c","LZMA core ARM"),
 "0x10060cf4":(None,"ARM helper cluster"),
 "0x10040cd0":("0x10040bec","40BEC"),
 "0x1004f840":("0x1004f828","4F828"),
 "0x1001f9a2":("0x1001f910","1F910"),
 "0x10018fae":("0x10018f58","18F58"),
 "0x100460b8":("0x10046030","46030"),
 "0x1003f8d0":("0x1003f7e0","3F7E0"),
}
cont_detail={}
for lohex,(ownerhex,olab) in CONT_DEF.items():
    g=gaps_by_lo.get(lohex)
    if g is None: continue
    lo=va(g["lo"]); hi=va(g["hi"])
    seeds=set()
    if ownerhex:
        for h in g["b_from_known"]:
            if h["span_owner"]==ownerhex: seeds.add(int(h["target"],16))
        omode=FUNC_BY_START[int(ownerhex,16)]["mode"]
        modes={ownerhex:omode}
    else:
        modes={}
        for h in g["b_from_known"]:
            if h["span_owner"]:
                seeds.add(int(h["target"],16)); modes[h["span_owner"]]=FUNC_BY_START[int(h["span_owner"],16)]["mode"]
    union=set()
    for h in g["b_from_known"]:
        # also include all span owners' targets for ARM clusters (union same)
        pass
    if ownerhex is None:
        # use all owners
        allseeds={}
        for h in g["b_from_known"]:
            if h["span_owner"]: allseeds.setdefault(int(h["target"],16),FUNC_BY_START[int(h["span_owner"],16)]["mode"])
        for tgt,m in allseeds.items():
            tr=traverse(tgt,m)
            if tr["invalid"]==0 and tr["wild"]==0 and not tr["garbage"]:
                for a,ins in tr["visited"].items():
                    union.add(a)
                    o=off(a)
                    for i in range(ins.size):
                        if 0<=o+i<N: cont_mask[o+i]=1; verified_mask[o+i]=1
    else:
        for tgt in seeds:
            tr=traverse(tgt,omode)
            if tr["invalid"]==0 and tr["wild"]==0 and not tr["garbage"]:
                for a,ins in tr["visited"].items():
                    union.add(a)
                    o=off(a)
                    for i in range(ins.size):
                        if 0<=o+i<N: cont_mask[o+i]=1; verified_mask[o+i]=1
    cont_detail[lohex]={"owner":ownerhex,"seeds":[hex(x) for x in sorted(seeds)],
                        "union_code_in_cluster":sum(1 for i in range(off(lo),off(hi)) if cont_mask[i])}
    print("cont",lohex,cont_detail[lohex])
# 27321 partial cont from 272F4 proper traversal (exclude garbage instr at 2735E)
tr_272F4=proper_tr[0x100272F4]
for a,ins in tr_272F4["visited"].items():
    if is_garbage_mnemonic(ins.mnemonic): continue
    o=off(a)
    for i in range(ins.size):
        if 0<=o+i<N and 0x10027321<=a<0x10027630: cont_mask[o+i]=1; verified_mask[o+i]=1
cont_detail["0x10027321"]={"owner":"0x100272f4","seeds":["0x10027304"],"union_code_in_cluster":sum(1 for i in range(off(0x10027321),off(0x10027630)) if cont_mask[i] and verified_mask[i])}

verified_in_resid=sum(1 for i in range(N) if verified_mask[i] and resid[i])
entry_in_resid=sum(1 for i in range(N) if entry_mask[i] and resid[i])
cont_only_in_resid=sum(1 for i in range(N) if verified_mask[i] and resid[i] and not entry_mask[i])
print(f"verified_in_resid={verified_in_resid} entry={entry_in_resid} cont_only={cont_only_in_resid}")
print(f"D968 code={tr_D968['code_bytes']} incl={tr_mask_bytes(tr_D968,0x1004D968,0x1004E530)} end={hex(tr_D968['end'])}")
print(f"50038 code={tr_50038['code_bytes']} end={hex(tr_50038['end'])} 20B50 code={tr_20B50['code_bytes']} end={hex(tr_20B50['end'])} incl={tr_mask_bytes(tr_20B50,0x10020B50,0x10020EDA)}")
print(f"1556C code={tr_1556C['code_bytes']} incl={tr_mask_bytes(tr_1556C,0x1001556C,0x10015988)} end={hex(tr_1556C['end'])} inv={tr_1556C['invalid']}{tr_1556C['invalid_sites']} badbl={tr_1556C['bad_bl']}")
print(f"15BBC entrycode={tr_15BBC['code_bytes']} end={hex(tr_15BBC['end'])} union_in_cluster={sum(1 for i in range(off(0x10015BBC),off(0x10015F38)) if entry_mask[i])}")
print(f"5FC94 code={tr_5FC94['code_bytes']} end={hex(tr_5FC94['end'])}")

# proper delta probable tier
delta_probable_mask=bytearray(N)
for i in range(N):
    if proper_code[i] and not sweep_code[i] and resid[i]:
        ow=owner_proper.get(BASE+i)  # owner of instr addr containing byte i (approx: instr start)
        # find instr start: byte i may be mid-instr; owner map keyed by instr addr. Use byte's instr start via owner_proper keys not trivial; approximate by checking instr starts <=va<start+size via owner of nearest instr start: we instead compute below with instr loop.
        pass
# instr-level probable mask
probable_mask=bytearray(N)
for a,s in owner_proper.items():
    if s in garbage_owners: continue
    ins=decode(a,FUNC_BY_START[s]["mode"]); o=off(a)
    for i in range(ins.size):
        bi=o+i
        if 0<=bi<N and proper_code[bi] and not sweep_code[bi] and resid[bi] and not (BT0<=BASE+bi<BT_END):
            probable_mask[bi]=1
# remove verified (already counted) from probable for partition disjointness
probable_only=sum(1 for i in range(N) if probable_mask[i] and not verified_mask[i])
print(f"probable_only_in_resid={probable_only} probable_total_in_resid={sum(probable_mask)}")

# ---- addendum ----
rows=[]
def add_row(v,size,arch,cls,conf,ev):
    rows.append({"start_va":hex(v),"size_span":size,"arch":arch,"classification":cls,"confidence":conf,"evidence_note":ev})
# REMOVE BT
for r in bt["funcs"]:
    v=va(r["va"])
    inside="inside BT payload [0x1007C9E6,0x10083C0E)" if r["inside_bt_payload"] else "outside BT payload (0x10083FBC > 0x10083C0E) in task-extended range, board/pin data"
    add_row(v,int(r["span"]),r["mode"],"REMOVE","V",
      f"{inside}; seed={r['seed_source']} only, caller_count={r['caller_count_csv']}, "
      f"first='{r['first_insn']}' (entry_push_lr={r['entry_push_lr']}), sweep calls_to_known={r['calls_to_known']}, "
      f"pools_plausible={r['pools_plausible']}/{r['pools_total']}, garbage_instrs={len(r['sweep_garbage'])}/{len(r['proper_garbage'])}; see bt_disasm.txt")
# NEW entries
add_row(0x1004D968,tr_D968["span"],"thumb","CODE_NEW","V",
 f"push{{r0-r7,lr}} at gap boundary (prev func ends 0x1004D962); proper traversal {tr_D968['instr']} instr code={tr_D968['code_bytes']}B ret={tr_D968['returns']} invalid=0 wild=0 garbage=0 bad_bl=0; BLs to known 0x10039B00/0x10037D18/0x100515FC; code_in_gap={tr_mask_bytes(tr_D968,0x1004D968,0x1004E530)}B; cold blocks 0x1004E1F0/0x1004E33C/0x1004E364/0x1004E474 also branch-targeted from 0x10035F6A/0x10048224/0x10048254/0x1004CA88 (shared tails, counted once)")
add_row(0x10050038,tr_50038["span"],"thumb","CODE_NEW","V",
 f"push{{r0,r1,r4-r7,lr}} prologue (only even prologue in merged 4F840 cluster); strict traversal {tr_50038['instr']} instr code={tr_50038['code_bytes']}B ret={tr_50038['returns']} clean; BLs to known 0x100532F4/0x10053308/0x10039B48")
add_row(0x10020B50,tr_20B50["span"],"thumb","CODE_NEW","V",
 f"push{{r0,r1,r4-r7,lr}} at gap boundary; strict traversal {tr_20B50['instr']} instr code={tr_20B50['code_bytes']}B ret={tr_20B50['returns']} clean, code_in_gap={tr_mask_bytes(tr_20B50,0x10020B50,0x10020EDA)}B (entire gap); tail to known 0x100211D8 whose span lies inside this span (visited set excludes its entry block; span overlap=caveat)")
add_row(0x1001556C,tr_1556C["span"],"thumb","CODE_NEW","S",
 f"push{{r0-r7,lr}} at gap boundary (prev func ends 0x10015560); core traversal {tr_1556C['instr']} instr code={tr_1556C['code_bytes']}B in-cl={tr_mask_bytes(tr_1556C,0x1001556C,0x10015988)}B ret=1, BLs to known 0x1003415C/0x100169E8/0x10043678; pruned invalid at {tr_1556C['invalid_sites']} and bad_bl {tr_1556C['bad_bl']} at embedded table 0x1001561E-0x1001562C (explorer fallthrough into pool/table); remainder of cluster suspected same function (S not V)")
add_row(0x10015BBC,0x10015F26-0x10015BBC,"thumb","CODE_NEW","S",
 f"push{{r4-r7,lr}} + word_ptr caller in secmain (word 0x10015BBD @0xF02EAACC, gap_hunt.json); entry traversal dies at 6B pool 0x10015BEA (bytes feeafde3, invalid Thumb-2) after {tr_15BBC['instr']} instr; verified union entry+seed0x10015BF0+seed0x10015C68 = {sum(1 for i in range(off(0x10015BBC),off(0x10015F38)) if entry_mask[i])}B in cluster; cold setter blocks at 0x10015BF0 and contiguous run 0x10015C24-0x10015DAA clean with ret at 0x10015F22; remainder suspected same function (S)")
add_row(0x1005FC94,tr_5FC94["span"],"thumb","CODE_NEW","V",
 f"push{{r0,r1,r2,r4-r7,lr}} at 0x1005FC94 immediately after ARM veneer at 0x1005FC8C; strict traversal {tr_5FC94['instr']} instr code={tr_5FC94['code_bytes']}B ret={tr_5FC94['returns']} clean; BLs to known 0x1006416C/0x10041C28/0x10032754")
add_row(0x1005FC8C,8,"arm","CODE_VENEER","V",
 "ARM `add ip,pc,#1; bx ip` (bytes 01c08fe2 1cff2fe1) at gap start = interworking veneer into Thumb func 0x1005FC94 (ip=pc+1 sets Thumb); ARM B hits into 0x1005FC8C from span of 0x10060138")
# CONT rows
cont_rows=[
 (0x1006176C,2408,"arm","V","LZMA core ARM func 0x1006145C: 423 distinct B targets into gap from its span (523 source hits in scan; e.g. sweep-owned bhs@0x100615A8->0x1006176C); ARM traversal union = 602 instr = all 2408 gap bytes, clean (no garbage/wild); neighbouring ARM helpers 0x100610DC/0x10061268/0x100613DC spans overlap same region and also branch in (per-block ownership ambiguous, code-ness certain)"),
 (0x10060CF4,788,"arm","V","ARM helper cluster preceding LZMA: B targets from spans of 0x100606E4/0x10060870/0x10060C34/0x10061268/0x100613DC/0x1006145C et al.; ARM union covers cluster (see cluster_summary); Thumb decode at gap start invalid (0x10060CF6) confirming ARM mode; last window entropy 2.22 = pools at end"),
 (0x10040CD0,1580,"thumb","V","Continuation of BL-seeded func 0x10040BEC: sweep-owned bne@0x10040CBA->0x10040CD2; proper traversal from 0x10040CD0 end 0x10041312 ret=1 clean; code_in_cluster=1580B of 1592B gap (12B pools at end)"),
 (0x1004F840,1974,"thumb","V","Continuation of func 0x1004F828: bne@0x1004F838->0x1004F840 (span owner of source); proper traversal end 0x10050010 ret=1 clean, code_in_cluster=1974B; separate new func at 0x10050038 follows (merged cluster)"),
 (0x1001F9A2,1034,"thumb","V","Continuation of BL-seeded func 0x1001F910: sweep-owned beq@0x1001F980 and bge@0x1001F998 ->0x1001F9A2; proper traversal end 0x10020196 ret=1 clean; code_in_cluster=1034B of 1036B gap"),
 (0x10018FAE,898,"thumb","V","Continuation of func 0x10018F58 (csv span 0x10018F58-0x1001934C, code_bytes only 114): 53 B sources from its span into gap (sweep-owned bne@0x10018FA6->0x10018FAE, blt@0x10018F70->0x1001905C); union = all 898 gap bytes"),
 (0x100460B8,778,"thumb","V","Continuation of func 0x10046030: sweep-owned beq@0x10046054->0x100460B8 and beq@0x10046050->0x10046138; union226? code_in_cluster=778B (see gap_hunt.json)"),
 (0x1003F8D0,774,"thumb","V","Continuation of BL-seeded func 0x1003F7E0: sweep-owned beq@0x1003F874->0x1003F8D0 (36 targets/44 sources from its span); union = all 774 gap bytes, tail block pool window at end"),
 (0x10027322,cont_detail["0x10027321"]["union_code_in_cluster"],"thumb","S","Partial continuation of dispatch func 0x100272F4 (push{{r1-r7,lr}}@0x100272F4; sweep span only 16B because blo@0x100272FC fell through to pop{{...,pc}}@0x10027302): proper traversal reaches scattered accessor/dispatch blocks in cluster (runs 0x10027322-27350, 0x100273EE, 0x1002741C, 0x100274E6, 0x10027580 BLs to known funcs); verified code_in_cluster (excl garbage instr @0x1002735E cdp in pool run 0x10027356-2736A) as computed; remainder ~679B code-like blocks entry-unresolved (S)"),
]
# fix 460B8 evidence typo dynamically: replace placeholder
cont_rows=[(v,s,a,c,ev.replace("union226? ","")) for v,s,a,c,ev in cont_rows]
for v,s,a,c,ev in cont_rows: add_row(v,s,a,"CODE_CONT",c,ev)
add_row(0x10016B6A,780,"thumb","UNRESOLVED_CODELIKE","U",
 "No prologue, no BL/B from span/sweep owners, no word-pointer into cluster; no csv func proper traversal reaches it (tested 0x100169E8/0x10016A94/0x10016B46 all end before). Samples at 0x10016B6A/0x10016C80/0x10016D80 are coherent Thumb with BLs to known funcs (0x10043F64/0x1001824C/0x10010F84) and entropy 6.42, so almost certainly code blocks of an unidentified entry (computed/table entry?) — NOT counted in verified coverage")
with open(OUT/"bt_audit.csv","w",newline="") as fh:
    w=csv.writer(fh); w.writerow(["va","end","span","mode","caller_count","seed_source","inside_bt_payload","verdict","confidence","first_insn","entry_push_lr","sweep_calls_to_known","pools_plausible","garbage_sweep","garbage_proper"])
    for r in bt["funcs"]:
        w.writerow([r["va"],r["end"],r["span"],r["mode"],r["caller_count_csv"],r["seed_source"],r["inside_bt_payload"],"FALSE_POSITIVE","V",r["first_insn"],r["entry_push_lr"],r["calls_to_known"],f"{r['pools_plausible']}/{r['pools_total']}",len(r["sweep_garbage"]),len(r["proper_garbage"])])
with open(OUT/"functions_addendum.csv","w",newline="") as fh:
    w=csv.DictWriter(fh,fieldnames=["start_va","size_span","arch","classification","confidence","evidence_note"]); w.writeheader()
    for r in rows: w.writerow(r)
print(f"addendum rows={len(rows)}")

# bt boundaries
with open(OUT/"bt_boundaries.csv","w",newline="") as fh:
    w=csv.writer(fh); w.writerow(["va_start","va_end_exclusive","size","classification","confidence","evidence"])
    w.writerows([
     ["0x1007C508","0x1007C9E6",0x1007C9E6-0x1007C508,"DATA_PTRTABLE_TAIL","V","Pointer words to ROM2 (0x1036xxxx/0x102Exxxx) + date string '20150901144153a' + 'ALPS' at 0x1007C9D9; refs: primary pool words at 0x10040768/0x1005C668 point to 0x1007C508 (gap_hunt word scan / analyze2); entropy 4.14"],
     ["0x1007C9E6","0x10083C0E",BT_LEN,"BT_PATCH_PAYLOAD","V","hal/btif.h:40-41 + btif.c BT_PATCH_LEN 0x7228; first bytes FFFFFFFF E4000000 30B00200... (audit: first 4 data bytes zeroed on send); alice2 literal word @0x102BEDE8 loaded by ldr r5,[pc,#B0]@0x102BED36 / ldr r0,[pc,#64]@0x102BED80 / ldr r2,[pc,#14]@0x102BEDD0; last nonzero @0x1008347E then 1935B zero tail to end"],
     ["0x10083C0E","0x10083D04",0x10083D04-0x10083C0E,"BOARD_INFO_STRUCT","V","Bytes '22222\\0' + binary fields; primary pool word 0x10083C0E @0x1002F1D4 loaded by ldr r0,[pc,#1C]@0x1002F1B4 (func 0x1002F1B4 getters ldrb each char); word 0x10083C14 hits @0x1001021C etc (sweep KNOWN_DATA range starts 0x10083C14, 6B later than true base)"],
     ["0x10083D04","0x10084396",0x10084396-0x10083D04,"DATA_ZERO_PIN_TABLES","S","Mostly zero sparse u32/u16 records (GPIO/pin config tables per sweep KNOWN_DATA adjacency); includes former FP straddler func 0x10083FBC (REMOVE, ARM garbage)"],
     ["0x10084396","0x1008467A",740,"DATA_TABLES","S","Residual rank31 (outside v2 hunt top20): symmetric 8B records, power-of-two u16s, calibration-like u16 table; no even prologues (v1 scan)"],
     ["0x1008467A","0x10084734",0x10084734-0x1008467A,"FM_INIT_TABLE_KNOWN","V","sweep KNOWN_DATA (31x6B)"],
     ["0x100847EF","0x10084BC0",0x10084BC0-0x100847EF,"DATA_PTRTABLE","V","Hunt cluster 0x100847EF (950B to 0x10084BA5) + 0x10084BA5-0x10084BC0 tail: small-int records then ROM2 pointer table 0x102E26xx repeating; ptr_strict (aligned) high, entropy windows ~1.3 after head"],
     ["0x10084BC0","0x100BA254",0x100BA254-0x10084BC0,"ISLAND_B_KNOWN_DATA","V","sweep KNOWN_DATA LZMA island B (compressed fonts/glyphs, not code)"],
    ])

# cluster summary
cluster_class={
 "0x1004d968":("CODE_NEW","V","Single large Thumb function (see addendum)"),
 "0x100bea69":("DATA_TABLE","V","Mixed descriptor tables: head u32 records + ROM2 ptrs 0x1035xxxx/0x1034xxxx, secmain ptrs 0xF038xxxx at +1024/+2048 (12B {id,ptr,0} records), 0x01 flag runs; ent3.87 zero50%; no valid prologue/entry/cont (single ARM bhs hit is spurious decode of Thumb bytes in func 0x1005F830)"),
 "0x1006176c":("CODE_CONT","V","ARM continuation blocks of LZMA core (all 2408B)"),
 "0x100bd99c":("DATA_TABLE","V","Mixed tail tables: charmap-like u8 head (64B), repeated MMIO word 0xA0010310, bitmask u32s 1..128, {0xF0058Cxx ptr,id} records, {..,0x79xx} records, secmain ptr table 0xF03CEFxx; ent4.91; no code seeds valid"),
 "0x10040cd0":("CODE_CONT","V","Continuation of 0x10040BEC"),
 "0x1004f840":("CODE_CONT+CODE_NEW","V","Merged cluster: cont of 0x1004F828 (0x1004F840-0x10050010) + new func 0x10050038; ~70B pools/padding leftover"),
 "0x100665df":("DATA_TABLE","V","MMIO/register descriptor tables: records with 0xA07001xx regs, u16 id/val tables at +512, RAM ptr table 0x14xxxxxx at +1024, signed offset table at 0x10066A5C, reg-offset u32s at end; ent4.67 zero40%; 17 word-target ARM entries all invalid/no-return; B hits to 0x10066708 are spurious ARM decodes in Thumb spans"),
 "0x1001556c":("CODE_NEW","S","Entry verified, traversal incomplete at embedded table (see addendum)"),
 "0x1001f9a2":("CODE_CONT","V","Continuation of 0x1001F910"),
 "0x100847ef":("DATA_PTRTABLE","V","Small-int head records + ROM2 pointer table (see bt_boundaries)"),
 "0x10020b50":("CODE_NEW","V","Large Thumb function (see addendum)"),
 "0x10018fae":("CODE_CONT","V","Continuation of 0x10018F58 (all 898B)"),
 "0x10015bbc":("CODE_NEW","S","Entry suspected-verified, pool-break traversal (see addendum)"),
 "0x100bfc00":("DATA_PTRTABLE","V","Dispatch/pointer tables: ROM2 func ptrs 0x102Axxxx head, u16 index pairs (charmap-like subrange ~0x100BFC28-0x100BFC4C), secmain ptr records 0xF038D4xx, primary/ROM2 ptrs 0x1001E571/0x103B2A61...; ent4.51 zero36%"),
 "0x1005fc8c":("CODE_VENEER+CODE_NEW","V","ARM veneer + Thumb func 0x1005FC94"),
 "0x100460b8":("CODE_CONT","V","Continuation of 0x10046030"),
 "0x10060cf4":("CODE_CONT","V","ARM helper-cluster continuation blocks"),
 "0x10027321":("CODE_CONT_PARTIAL","S","Dispatch func 0x100272F4 continuation verified ~104B; remainder code-like unresolved (see addendum/report)"),
 "0x10016b6a":("UNRESOLVED_CODELIKE","U","No entry/owner found; code-like blocks (see addendum)"),
 "0x1003f8d0":("CODE_CONT","V","Continuation of 0x1003F7E0 (all 774B)"),
}
with open(OUT/"cluster_summary.csv","w",newline="") as fh:
    w=csv.writer(fh); w.writerow(["va_start","va_end","size","classification","confidence","entropy","zero_frac","note"])
    seen=set()
    for g in hunt["gaps"]:
        lo=g["lo"]
        if lo in seen: continue
        seen.add(lo)
        cls,conf,note=cluster_class.get(lo,("UNRESOLVED","U",""))
        w.writerow([lo,g["hi"],g["size"],cls,conf,g["entropy"],g["zero_frac"],note])
    w.writerow(["0x10084396","0x1008467A",740,"DATA_TABLE","S",5.626,0.285,"Residual rank31 outside v2 top-20 hunt (duplicate-merge dropped it); hexdump: symmetric 8B records + power-of-two u16s + calibration-like u16 table + u16 ptr-ish table; no prologues in v1 scan"])

# ---- accounting ----
pub_code=summary["byte_class_counts"]["code"]; pub_resid=summary["byte_class_counts"]["unknown_residual"]
bt_remove_code=sum(int(r["code_bytes"]) for r in FUNCROWS if r["_s"]<BT_TASK_END and r["_e"]>BT0)
verified_code_after=pub_code-bt_remove_code+verified_in_resid
# partition of recon resid
HUNT_RANGES=[(va(g["lo"]),va(g["hi"])) for g in hunt["gaps"]]+[(0x10084396,0x1008467A)]
FONT_RANGES=[(0x100BB208,0x100BC487),(0x100BC75C,0x100BD99C)]
prob_by_seed=collections.Counter()
for a,s in owner_proper.items():
    if s in garbage_owners: continue
    ins=decode(a,FUNC_BY_START[s]["mode"]); o=off(a)
    for i in range(ins.size):
        bi=o+i
        if 0<=bi<N and probable_mask[bi] and not verified_mask[bi]:
            prob_by_seed[FUNC_BY_START[s]["seed_source"]]+=1
print("probable_only by owner seed:",dict(prob_by_seed))
def in_ranges(v,ranges): return any(lo<=v<hi for lo,hi in ranges)
cat=collections.Counter()
for i in range(N):
    if not resid[i]: continue
    v=BASE+i
    if BT0<=v<BT_END: cat["patch_BT"]+=1
    elif verified_mask[i]: cat["code_verified_hunt"]+=1
    elif in_ranges(v,HUNT_RANGES):
        # leftover in hunt ranges: data clusters vs pools in code clusters vs unresolved codelike
        lo=min((lo for lo,hi in HUNT_RANGES if lo<=v<hi),default=None)
        lohex=hex(lo) if lo else ""
        cls=cluster_class.get(lohex,("",""))[0]
        if lohex in ("0x10016b6a",): cat["unknown_suspected_code_16B6A"]+=1
        elif lohex=="0x10027321": cat["unknown_suspected_code_27321"]+=1
        elif lohex in ("0x1001556c","0x10015bbc"): cat["unknown_suspected_code_newfunc_clusters"]+=1
        elif lohex=="0x10084396": cat["data_hunt_clusters"]+=1
        elif cls.startswith("CODE"): cat["data_pools_padding_in_code_clusters"]+=1
        else: cat["data_hunt_clusters"]+=1
    elif probable_mask[i]: cat["code_probable_rest_proper_delta"]+=1
    else:
        if any(lo<=v<hi for lo,hi in FONT_RANGES): cat["font_candidate_tail_gaps"]+=1
        elif v>=0x100BA000: cat["unknown_rest_tail_region"]+=1
        elif v>=0x10083C0E: cat["unknown_rest_board_island_adjacent"]+=1
        else: cat["unknown_rest_main_region"]+=1
print("CAT",dict(cat),"recon_resid",recon_resid)
print(f"pub_code={pub_code} bt_remove={bt_remove_code} verified_in_resid={verified_in_resid} after={verified_code_after} pct={100*verified_code_after/N:.2f}%")
print(f"probable_only={probable_only}")
sha_func=hashlib.sha256((SRC/"functions.csv").read_bytes()).hexdigest()
sha_prim=hashlib.sha256(img).hexdigest()
json.dump({"recon":{"code":int(recon_code),"pool":int(recon_pool),"resid":int(recon_resid)},"cat":dict(cat),
 "verified_in_resid":int(verified_in_resid),"entry_in_resid":int(entry_in_resid),"cont_only_in_resid":int(cont_only_in_resid),
 "probable_only":int(prob_all:=probable_only),"bt_remove_code":int(bt_remove_code),"pub_code":int(pub_code),
 "after_verified":int(verified_code_after),"sha_functions_csv":sha_func,"sha_primary_bin":sha_prim,
 "prob_by_seed":dict(prob_by_seed),
 "cont_detail":{k:{"owner":v["owner"],"n_seeds":len(v["seeds"]),"union_code_in_cluster":v["union_code_in_cluster"]} for k,v in cont_detail.items()}}, open(OUT/"accounting.json","w"), indent=1)
print("wrote addendum/boundaries/cluster_summary/accounting.json")
