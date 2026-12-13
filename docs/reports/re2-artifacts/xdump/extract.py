#!/usr/bin/env python3
"""Parse MT6261D dumps (lava/nokia150/u8clone/kidswatch): GFH chains, build/ROMINFO
strings, primary task-config tables. Writes tasks_<dump>.csv, comparison.csv,
summary.json into /tmp/opencode/re2/xdump/. Read-only w.r.t. source dumps.
No IMEI/NVRAM/FTL content is extracted (FTL start/size are GFH header fields only)."""
import struct, hashlib, re, csv, json, os, lzma

OUT = "/tmp/opencode/re2/xdump"
DUMPS = {
    "lava":      "/home/armevox/lava/dump.bin",
    "nokia150":  "/tmp/opencode/sweep/nokia150.bin",
    "u8clone":   "/tmp/opencode/sweep/u8clone.bin",
    "kidswatch": "/tmp/opencode/sweep/kidswatch.bin",
}
def u16(d,o): return struct.unpack_from("<H",d,o)[0]
def u32(d,o): return struct.unpack_from("<I",d,o)[0]
def cstr(d,o,maxlen=200):
    if o<0 or o>=len(d): return ""
    e=d.find(b"\x00",o,min(len(d),o+maxlen))
    if e<0: e=min(len(d),o+maxlen)
    t=d[o:e]
    return t.decode("ascii","replace") if all(32<=b<127 for b in t) else ""
def va_str(d,v):
    if 0x10000000<=v<0x10400000:
        return cstr(d,v-0x10000000,80)
    return ""

summary={}
all_tasks={}  # dump -> {key: row}
for name,path in DUMPS.items():
    d=open(path,"rb").read()
    info={"path":path,"size":len(d),"sha256":hashlib.sha256(d).hexdigest()}
    # SF_BOOT / BRLYT
    info["sf_boot"]=d[0:8].decode("ascii","replace")
    ver,bootsz,mainend=struct.unpack_from("<III",d,0x200+8)
    info["brlyt"]={"ver":ver,"boot_region_size":bootsz,"main_region_end":mainend,"descriptors":[]}
    o=0x200+20
    while d[o:o+4]==b"BBBB":
        flash,ftype=struct.unpack_from("<HH",d,o+4); start,end,flag=struct.unpack_from("<III",d,o+8)
        info["brlyt"]["descriptors"].append({"flash_dev":flash,"file_type":ftype,"start":start,"end":end,"flag":flag})
        o+=20
    # True FILE_INFO GFHs: MMM(\x01|\x00) + size 0x38 + 'FILE_INFO' + ver==1
    comps=[]
    for magic in (b"MMM\x01",b"MMM\x00"):
        s=0
        while True:
            j=d.find(magic,s)
            if j<0: break
            if u32(d,j+4)==0x38 and d[j+8:j+17]==b"FILE_INFO" and u32(d,j+0x14)==1:
                comps.append(j)
            s=j+1
    comps.sort()
    info["gfh_components"]=[]
    prim=None
    for c in comps:
        ftype=u16(d,c+0x18); sig=d[c+0x1B]; load=u32(d,c+0x1C); flen=u32(d,c+0x20)
        off_f=u32(d,c+0x28); siglen=u32(d,c+0x2C); jump=u32(d,c+0x30); attr=u32(d,c+0x34)
        comp={"flash_off":c,"va":0x10000000+c,"magic_byte3":d[c+3],"size_field":u32(d,c+4),
              "file_ver":u32(d,c+0x14),"file_type":ftype,"flash_dev":d[c+0x1A],"sig_type":sig,
              "load_addr":load,"file_len":flen,"flash_end":c+flen,"offset_field":off_f,
              "sig_len":siglen,"jump_offset":jump,"entry":(load+jump)&0xFFFFFFFF,"attr":attr,
              "header_bytes":d[c:c+0x38].hex(" ")}
        # GFH chain walk (subheader size = u16 at +4)
        chain=[]; oo=c; limit=c+(jump if jump else off_f if off_f else 0x38)
        for _ in range(24):
            if oo+8>len(d) or d[oo:oo+3]!=b"MMM": break
            sz=u16(d,oo+4)
            chain.append({"off":oo,"id":d[oo+3],"size":sz,"typeword":u16(d,oo+6),
                          "preview":d[oo:oo+16].hex(" ")})
            if sz==0: break
            oo+=sz
            if oo>=limit: break
        comp["chain"]=chain; comp["chain_end"]=oo
        if ftype==0x100: prim=comp
        if ftype==0x108: info["secondary"]=comp
        info["gfh_components"].append(comp)
    assert prim, name
    info["primary"]=prim
    po=prim["flash_off"]; pend=po+prim["file_len"]; pentry=po+prim["jump_offset"]
    info["primary_flash_range"]=[po,pend]; info["primary_entry_flash"]=pentry
    # MAUI_INFO strings (first chain subheader after FILE_INFO in primary)
    maui_strings=[]
    for sub in prim["chain"][1:]:
        if sub["id"]==2 and sub["size"]==0x130:
            base=sub["off"]+8
            # strings are NUL-separated within subheader payload at +8..+0x88 and +0x88..
            for soff in (base, sub["off"]+0x88):
                s=cstr(d,soff,120)
                if s: maui_strings.append({"off":soff,"str":s})
            # also generic run
            region=d[base:sub["off"]+sub["size"]]
            for m in re.finditer(rb"[\x20-\x7e]{8,}",region):
                maui_strings.append({"off":base+m.start(),"str":m.group().decode()})
            break
    info["maui_info_strings"]=maui_strings
    # FLASH_INFO subheader (id1 size0x7C typeword 0x207): FTL start +0x1C, size +0x20
    for sub in prim["chain"]:
        if sub["size"]==0x7C:
            info["flash_info_ftl"]={"sub_off":sub["off"],"ftl_start":u32(d,sub["off"]+0x1C),"ftl_size":u32(d,sub["off"]+0x20)}
            break
    # ROMINFO
    ri=d.find(b"MTK_ROMINFO_v09",po,pend)
    rominfo=[]
    if ri>=0:
        for m in re.finditer(rb"[\x20-\x7e]{8,}",d[ri:ri+0x200]):
            rominfo.append({"off":ri+m.start(),"str":m.group().decode()})
    info["rominfo_off"]=ri; info["rominfo_strings"]=rominfo
    # BUILD_NO context (primary only)
    build_ctx=[]
    for m in re.finditer(rb"BUILD_NO",d[po:pend]):
        j=po+m.start()
        build_ctx.append({"off":j,"ctx":cstr(d,j-60,140)})
    info["build_no_contexts"]=build_ctx
    # Secondary layout
    sec=info.get("secondary")
    if sec:
        body=sec["flash_off"]+0x38
        words=[u32(d,body+4*i) for i in range(11)]
        dcmgva=words[3]; aliceva=words[4]
        dcmg=dcmgva-0x10000000
        secinfo={"body_off":body,"words":[hex(w) for w in words],
                 "chunk1_packed":words[8],"chunk1_unpacked":words[10],
                 "chunk1_lzma_off":body+0x2C,
                 "dcmg_off":dcmg,"dcmg_va":dcmgva,"alice_off":aliceva-0x10000000,"alice_va":aliceva}
        if 0<=dcmg<len(d):
            cnt=u32(d,dcmg+0x88)
            secinfo["dcmg_count"]=cnt; secinfo["dcmg_entries"]=[]
            if cnt<=64:
                for i in range(cnt):
                    oo=dcmg+0x88+4+i*20
                    dest,unp,packed,src_=struct.unpack_from("<IIII",d,oo+4)
                    secinfo["dcmg_entries"].append({"i":i,"flags4":d[oo:oo+4].hex(),"dest":dest,"unpacked":unp,"packed":packed,"src_off":src_})
            # stack_init location in DCMG chunks (quick LZMA, plain alone format)
            hits=[]
            for e in secinfo.get("dcmg_entries",[]):
                rec=dcmg+e["src_off"]+12
                try:
                    out=lzma.LZMADecompressor(format=lzma.FORMAT_ALONE).decompress(d[rec:rec+e["packed"]])
                except Exception:
                    continue
                for needle in (b"stack_init_tasks",b"LLC_ACK_TIMER",b"cc_base_timer",b"RAC_Base_Timer"):
                    if needle in out: hits.append({"dcmg_entry":e["i"],"needle":needle.decode(),"off":out.find(needle)})
            secinfo["dcmg_string_hits"]=hits
        # ALICE slice size + decompressed size if we produced it in xdump
        alice_slice_len=sec["flash_off"]+sec["file_len"]-secinfo["alice_off"]
        secinfo["alice_slice_len"]=alice_slice_len
        info["secondary_info"]=secinfo
    # Panel needles in primary plaintext
    panel=[]
    for needle in [b"7735",b"ST7735",b"GC9106",b"GC6133",b"6133",b"9106",b"JXD9307",b"init_lcd_interface",b"LCM_ID"]:
        for m in re.finditer(re.escape(needle),d[po:pend]):
            j=po+m.start()
            panel.append({"needle":needle.decode(),"off":j,"ctx":cstr(d,max(po,j-30),110)})
    info["panel_primary"]=panel
    summary[name]=info

# ---- Task tables (verified locations; see REPORT for byte evidence) ----
TABLES={
 "lava":      {"hdr_off":0x64418,"hdr_len":24,"table_off":0x64430,"count":108},
 "kidswatch": {"hdr_off":0x651D4,"hdr_len":24,"table_off":0x651EC,"count":105},
 "nokia150":  {"hdr_off":0x865B0,"hdr_len":16,"table_off":0x865C0,"count":112},
 "u8clone":   None,
}
def entry_kind(entry,prim):
    if entry==0xF0F0F0F0: return "not_created"
    if 0x70000000<=entry<0x70100000: return "sram"
    if prim["load_addr"]<=entry<prim["load_addr"]+prim["file_len"]: return "primary_thumb"
    if 0x10200000<=entry<0x10300000: return "alice_stub_ram"
    if 0xF0000000<=entry<0xF1000000: return "secmain_ram"
    return "other"

for name,path in DUMPS.items():
    d=open(path,"rb").read(); prim=summary[name]["primary"]
    tbl=TABLES[name]
    rows=[]; keymap={}
    if tbl:
        summary[name]["task_table"]={**tbl,"hdr_bytes":d[tbl["hdr_off"]:tbl["hdr_off"]+tbl["hdr_len"]].hex(" "),
            "hdr_va":0x10000000+tbl["hdr_off"],"table_va":0x10000000+tbl["table_off"],
            "table_end":tbl["table_off"]+tbl["count"]*24,
            "after_bytes":d[tbl["table_off"]+tbl["count"]*24:tbl["table_off"]+tbl["count"]*24+32].hex(" ")}
        for i in range(tbl["count"]):
            o=tbl["table_off"]+i*24
            namep,qp,depth,stack,entry,flags=struct.unpack_from("<IIIIII",d,o)
            nm=va_str(d,namep); qs=va_str(d,qp)
            created = entry!=0xF0F0F0F0
            qbase = qs[:-2] if qs.endswith(" Q") else qs
            key = nm if nm else qbase
            row={"index":i,"name":nm,"queue_name":qs,"key":key,"name_ptr":hex(namep),"queue_ptr":hex(qp),
                 "queue_depth":depth,"stack_size":stack,"entry_ptr":hex(entry),
                 "flags":hex(flags),"created":created,"entry_kind":entry_kind(entry,prim),"flash_off":hex(o)}
            rows.append(row)
            if key: keymap[key]=row
        summary[name]["task_table"]["created_count"]=sum(1 for r in rows if r["created"])
        summary[name]["task_table"]["created_names"]=[r["key"] for r in rows if r["created"] and r["key"]]
    else:
        summary[name]["task_table"]={"found":False,
            "note":"No 24B task-config table / task-name strings / F0F0F0F0 sentinel in primary (see REPORT §U8 searches)"}
    all_tasks[name]=keymap
    # CSV per dump
    fields=["index","name","queue_name","name_ptr","queue_ptr","queue_depth","stack_size","entry_ptr","flags","created","entry_kind"]
    with open(os.path.join(OUT,f"tasks_{name}.csv"),"w",newline="") as f:
        w=csv.DictWriter(f,fieldnames=fields); w.writeheader()
        for r in rows: w.writerow({k:r[k] for k in fields})

# Verify lava re-parse against inventory tasks.csv
verify={}
inv="/tmp/opencode/re_work/primary_inventory/tasks.csv"
if os.path.exists(inv):
    invrows=list(csv.DictReader(open(inv)))
    mism=[]
    d=open(DUMPS["lava"],"rb").read()
    for r in invrows:
        i=int(r["index"]); o=0x64430+i*24
        namep,qp,depth,stack,entry,flags=struct.unpack_from("<IIIIII",d,o)
        inv_created = r["created"]=="True"
        my_created = entry!=0xF0F0F0F0
        if inv_created!=my_created or int(r["queue_depth"])!=depth or int(r["stack_size"])!=stack or int(r["entry_ptr"],16)!=entry:
            mism.append({"index":i,"inv_created":inv_created,"my_created":my_created,
                         "inv_depth":r["queue_depth"],"my_depth":depth,"inv_entry":r["entry_ptr"],"my_entry":hex(entry)})
    verify={"inventory_rows":len(invrows),"mismatches":mism}
summary["_lava_verify_vs_inventory"]=verify

# Comparison CSV: union of keys, order: lava order, then kidswatch-only, then nokia-only
order=[]
for dump in ("lava","kidswatch","nokia150"):
    # preserve table order
    tbl=TABLES[dump]
    if not tbl: continue
    d=open(DUMPS[dump],"rb").read()
    for i in range(tbl["count"]):
        o=tbl["table_off"]+i*24
        namep,qp=struct.unpack_from("<II",d,o)
        nm=va_str(d,namep); qs=va_str(d,qp)
        key=nm if nm else (qs[:-2] if qs.endswith(" Q") else qs)
        if key and key not in order: order.append(key)
with open(os.path.join(OUT,"comparison.csv"),"w",newline="") as f:
    w=csv.writer(f); w.writerow(["task","lava","kidswatch","nokia150","u8clone","lava_entry","kidswatch_entry","nokia150_entry"])
    for key in order:
        vals=[]
        for dump in ("lava","kidswatch","nokia150"):
            r=all_tasks[dump].get(key)
            vals.append(("created" if r["created"] else "not_created") if r else "absent_from_table")
        ents=[all_tasks[d].get(key,{}).get("entry_ptr","") for d in ("lava","kidswatch","nokia150")]
        w.writerow([key,vals[0],vals[1],vals[2],"unknown",ents[0],ents[1],ents[2]])

# ALICE decompressed sizes (our xdump products + lava reference in re_work, read-only stat)
alice_info={}
for label,p in [("u8clone","/tmp/opencode/re2/xdump/u8alice/alice-py.bin"),
                ("kidswatch","/tmp/opencode/re2/xdump/kidsalice/alice-py.bin"),
                ("nokia150","/tmp/opencode/re2/xdump/nokiaalice/alice-py.bin"),
                ("lava","/tmp/opencode/re_work/alice2_islands/alice2_decomp_translated.bin")]:
    if os.path.exists(p):
        dd=open(p,"rb").read()
        hits={}
        for needle in [b"stack_init_tasks",b"LLC_ACK_TIMER",b"SND_TIMER",b"SM_TIMER",b"RAC_Base_Timer",b"cc_base_timer",b"TCPIP",b"GC6133",b"GC9106",b"ST7735",b"7735"]:
            idx=[m.start() for m in re.finditer(re.escape(needle),dd)]
            if idx: hits[needle.decode()]=[hex(x) for x in idx[:4]]
        alice_info[label]={"path":p,"size":len(dd),"sha256":hashlib.sha256(dd).hexdigest(),"string_hits":hits}
summary["_alice_decompressed"]=alice_info

json.dump(summary,open(os.path.join(OUT,"summary.json"),"w"),indent=1,default=str)
print(json.dumps({k:(v.get("task_table",{}).get("created_count"),v.get("task_table",{}).get("count")) for k,v in summary.items() if not k.startswith("_")},indent=1))
print("lava verify:",verify)
print("comparison tasks:",len(order))
print("wrote",OUT)
