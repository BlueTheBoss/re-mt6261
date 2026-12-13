#!/usr/bin/env python3
import struct, csv, pathlib
OUT=pathlib.Path('/tmp/opencode/re2/usbpmu')
prim=open('/tmp/opencode/re_work/primary_inventory/primary.bin','rb').read()
BASE=0x1000A5B0
def u32(va): return struct.unpack_from('<I',prim,va-BASE)[0]
def u16(va): return struct.unpack_from('<H',prim,va-BASE)[0]
def bytes_at(va,n): o=va-BASE; return prim[o:o+n]

# ---------- USB descriptors bin: exact flash slice FA8..7070 ----------
start=0x10066FA8; end=0x10067070
blob=bytes_at(start,end-start)
(OUT/'usb_descriptors.bin').write_bytes(blob)
print(f"usb_descriptors.bin {len(blob)} bytes VA {start:08X}..{end:08X}")

# ---------- usb_descriptors.csv ----------
rows=[]
def R(*a): rows.append(a)
R("field","VA","file_off_in_primary","raw_hex","decoded","evidence","notes")
R("struct_base (EINT-code byte)","0x10066FA8","0x66F98","19210000","byte0=0x19 (25) byte1=0x21 (33) u16=0x2119 u32extra=0","V","byte0 read as EINT/CIRQ code by 4 primary + 1 ALICE2 helpers (0x1000FB54,0x100110B0,0x100129B4,0x10012A88, ALICE2 0x102FB4DC); byte1=0x21=ADIE EINT base in helpers (code-0x21<=0xE dispatch)")
R("getter_a_ptr","0x10066FAC","0x66F9C","fdf50210","ptr=0x1002F5FD (Thumb)","V","getter at 0x1002F5FC: ldr r0,[pc,#0]; bx lr -> returns &0xF005860C (RAM word, pool at 0x1002F600)")
R("field_0101","0x10066FB0","0x66FA0","01010000","u32=0x00000101 bytes=[01,01,00,00]","V","candidate bcdUSB bytes? 01 01 != 10 01 (USB1.10 LE); also = bDeviceClass=1,bDeviceSubClass=1 if byte-packed - U")
R("idVendor/idProduct","0x10066FB4","0x66FA4","01008d0e","u16[0]=0x0001 u16[1]=0x0E8D","V","LE bytes 01 00 8D 0E = idProduct=0x0001, idVendor=0x0E8D in USB descriptor byte order; getter CE1 returns &this word")
R("str1_ptr (manufacturer)","0x10066FB8","0x66FA8","fc6f0610","ptr=0x10066FFC","V","string 'Lava A3' header 1A03 at 0x10066FFC (stale bLength)")
R("str1_len_words","0x10066FBC","0x66FAC","08000000","8 words = 16 bytes","V","builder length (record) overrides stale header byte 0x1A; actual = 2 + 7*2 = 16")
R("str2_ptr (product)","0x10066FC0","0x66FB0","0c700610","ptr=0x1006700C","V","second 'Lava A3' at 0x1006700C header 1A03 stale")
R("str2_len_words","0x10066FC4","0x66FB4","08000000","8 words = 16 bytes","V","")
R("field_FC8 (via getter CE9)","0x10066FC8","0x66FB8","02000000","u32=2","V","getter 0x10013CE8 returns &0x10066FC8 (pool at 0x10013CEC); interpretation U/S: bNumInterfaces-group count? bDeviceClass=CDC(2)? see REPORT")
R("field_FCC","0x10066FCC","0x66FBC","00800000","u32=0x00008000 bytes=[00,80,00,00]","V","candidate bmAttributes=0x00/bMaxPower=0x80 (256mA) if LE byte pair, or bmAttributes=0x80/bMaxPower=0x00 if reversed - U/S")
R("field_FD0","0x10066FD0","0x66FC0","13000000","u32=0x13 (19)","V","candidate EP/index/string-index field - U")
R("str3_ptr (MSC interface)","0x10066FD4","0x66FC4","1c700610","ptr=0x1006701C","V","'Mass Storage ' (trailing space) header 1C03 correct")
R("str3_len_words","0x10066FD8","0x66FC8","0e000000","14 words = 28 bytes","V","2 + 13*2 = 28")
R("field_FDC (via getter CD9)","0x10066FDC","0x66FCC","03000000","u32=3","V","getter 0x10013CD8 returns &0x10066FDC (pool at 0x10013CDC); S: bNumInterfaces=3 for composite CDC(2 iface)+MSC(1)")
R("str4_ptr (CDC comm_if)","0x10066FE0","0x66FD0","38700610","ptr=0x10067038","V","'COM(comm_if)' header 1A03 correct")
R("str4_len_words","0x10066FE4","0x66FD4","0d000000","13 words = 26 bytes","V","2 + 12*2 = 26")
R("str5_ptr (CDC data_if)","0x10066FE8","0x66FD8","52700610","ptr=0x10067052","V","'COM(data_if)' header 1A03 correct")
R("str5_len_words","0x10066FEC","0x66FDC","0d000000","13 words = 26 bytes","V","")
R("getter_table[0] CE1","0x10066FF0","0x66FE0","e13c0110","ptr=0x10013CE1 (Thumb) -> &0x10066FB4 VID/PID","V","")
R("getter_table[1] CE9","0x10066FF4","0x66FE4","e93c0110","ptr=0x10013CE9 -> &0x10066FC8 (=2)","V","")
R("getter_table[2] CD9","0x10066FF8","0x66FE8","d93c0110","ptr=0x10013CD9 -> &0x10066FDC (=3)","V","")
R("string1 bytes","0x10066FFC","0x66FEC","1a03 4c00 6100 7600 6100 2000 4100 3300","bLength=0x1A(stale) type=3 'Lava A3'","V","record len 16B governs; dump UTF16LE at VA 0x10066FFE")
R("string2 bytes","0x1006700C","0x66FFC","1a03 4c00 6100 7600 6100 2000 4100 3300","'Lava A3' (2nd copy)","V","VA text 0x1006700E")
R("string3 bytes","0x1006701C","0x6700C","1c03 4d00 6100 7300 7300 2000 5300 7400 6f00 7200 6100 6700 6500 2000","bLength=0x1C type=3 'Mass Storage '","V","text VA 0x1006701E; trailing space is byte-exact")
R("string4 bytes","0x10067038","0x67028","1a03 4300 4f00 4d00 2800 6300 6f00 6d00 6d00 5f00 6900 6600 2900","'COM(comm_if)'","V","text VA 0x1006703A")
R("string5 bytes","0x10067052","0x67042","1a03 4300 4f00 4d00 2800 6400 6100 7400 6100 5f00 6900 6600 2900","'COM(data_if)'","V","text VA 0x10067054")
R("getter CD8 body","0x10013CD8","0x13C28","0048 7047 dc6f0610","ldr r0,[pc,#0]; bx lr -> &0x10066FDC","V","pool word at 0x10013CDC")
R("getter CE0 body","0x10013CE0","0x13C30","0048 7047 b46f0610","ldr r0,[pc,#0]; bx lr -> &0x10066FB4","V","pool at 0x10013CE4")
R("getter CE8 body","0x10013CE8","0x13C38","0048 7047 c86f0610","ldr r0,[pc,#0]; bx lr -> &0x10066FC8","V","pool at 0x10013CEC")
R("getter FAC body","0x1002F5FC","0x2F54C","0048 7047 0c8605f0","ldr r0,[pc,#0]; bx lr -> &0xF005860C","V","pool word at 0x1002F600 = RAM address")
R("MUSB ISR entry","0x1002A740","0x2A190","","push {r3-r7,lr}; reads MUSB+6 INTRUSB, +2 INTRIN, +4 INTROUT","V","286B per inventory (0x1002A740-0x1002A85C); dispatches reset/resume/suspend + EP1-4 IN (handler at drvstruct+ep*4+0x10 or default 0x1003D934) + EP1-2 OUT (drvstruct+ep*4+0x20); acks CIRQ 0x14 via 0x1003FE9C")
R("EP0 maxpacket","-","-","","not in FA8 struct (no 64/8/16 byte field beside VID/PID); BROM EP0 setup writes 0x48/0x90 CSR2 patterns at 0xFFF01544/157C","U","stock EP0 FIFO size from MUSB driver init in ROM2 (not primary)")
R("interface EPs CDC","-","-","","no EP address/size bytes in FA8 struct; ISR supports EP1-4 IN + EP1-2 OUT","U","DZ09/custom CDC convention EP1 bulk 64 + EP3IN intr 16 is S-analogy only, not stock V")
R("interface EPs MSC","-","-","","no EP bytes in FA8 struct","U","")
R("bDeviceClass/SubClass/Protocol","-","-","","no dedicated nonzero triple in FA8 struct; 0x0101 word at FB0 is only candidate","U","composite devices typically class 0x00/EF with IAD or class per-interface; do not assert")
R("bcdUSB","-","-","","candidate bytes 01,01 at 0x10066FB0","U","USB1.10 would be LE 10 01; stock word is 01 01")
R("bcdDevice","-","-","","no candidate field isolated","U","0x2119 at FA8 is EINT-code area, not bcdDevice (S)")
R("iManufacturer/iProduct/iSerial","-","-","","string order in struct: Lava,Lava,Mass,COMcomm,COMdata suggests indices 1..5","S","index assignment by struct order; builder in ROM2 not decoded")
R("bNumConfigurations","-","-","","candidate FC8=2 via getter CE9","U","also candidate for CDC class code 2")
R("bNumInterfaces","-","-","","candidate FDC=3 via getter CD9","S","matches CDC comm+data+MSC = 3 interfaces; BROM analogue PID field also getter-accessed")
R("bmAttributes/bMaxPower (wattage)","","","0080","bytes [00,80] at 0x10066FCC","U","if bmAttr=0x00,maxPower=0x80 => 256mA bus-powered; if reversed maxPower=0 => 0mA/self-powered interpretation; unresolved byte order in builder (ROM2)")
with open(OUT/'usb_descriptors.csv','w',newline='') as f:
    w=csv.writer(f); w.writerows(rows)
print("usb_descriptors.csv",len(rows))

# ---------- gpio_board_table.csv ----------
DIR=[u32(0x10083C14),u32(0x10083C18)]
PULLSEL=[u32(0x10083C1C),u32(0x10083C20)]
PULLEN=[u32(0x10083C24),u32(0x10083C28)]
DOUT=[u32(0x10083C2C),u32(0x10083C30)]
PUPDEN=[u32(0x10083C34),u32(0x10083C38)]
MODE=[u32(0x10083C3C+i*4) for i in range(7)]
print("MODE",[hex(x) for x in MODE])
# function names mode1 etc from STOCK_RE 4.1 + DZ09 gpio.h (S)
FUNC={
0:"IO (EINT0 m1)",1:"IO torch LED (HW) / EINT1",2:"IO audio PA in custom FW; stock GPIO (EINT2)",3:"IO/MCINS?",4:"IO strap PIN-ID (SANGLONG sel)",5:"IO/EINT5",6:"IO/EINT6",7:"IO/EINT7",
8:"IO/EINT7? mode0 in table (MODE1 low nibble=0)",9:"EINT8 (m1); SDA is m2-not used",10:"U1RXD",11:"U1TXD",
12:"KCOL4",13:"KCOL3",14:"KCOL2",15:"KCOL1",16:"KCOL0",17:"KROW4",18:"KROW3",19:"KROW2",20:"KROW1",21:"KROW0",
22:"BPI_BUS2 (audio PI)",23:"PI_BUS1",24:"BPI_BUS0",25:"CMRST (camera)",26:"CMPDN (camera pwr)",27:"CMCSD0/SCCB?",28:"CMCSD1",29:"CMMCLK/MCLK",30:"CMCSK/SCCB clk?",31:"MCCK (MSDC clk)",
32:"MCCM0 (MSDC cmd)",33:"MCDA0",34:"MCDA1",35:"MCDA2",36:"MCDA3",37:"SIM1 SIO",38:"SIM1 SRST",39:"SIM1 SCLK",40:"SIM2 SIO",41:"SIM2 SRST",42:"SIM2 SCLK",
43:"SCL (I2C)",44:"SDA (I2C)",45:"IO mode0 static -> LSRSTB mode1 at LCD reset",46:"LSCE_B0 (LCD CE)",47:"LSCK0 (LCD clk) + panel strap pull-down",48:"LSDA0 (LCD data)",49:"LSA0DA0 (LCD addr/data)",50:"LPTE (LCM TE)",51:"RESETB (touch rst line, no touch drv)",52:"EINT23 m2 (unused)",53:"EINT24 m2 (unused)",54:"AGPIO mode0",55:"AGPIO mode0",
}
PULLSEL0_MASK=0x43C00BFF; PUPD0_MASK=0xBC3FF400; PULLSEL1_MASK=0x00F01800; PUPD1_MASK=0x000FE7FF
def pull_decode(pin):
    bank=0 if pin<32 else 1; bit=pin%32; m=1<<bit
    if bank==0:
        if m & PULLSEL0_MASK:
            en = (PULLEN[0]>>bit)&1; sel=(PULLSEL[0]>>bit)&1
            return (f"pull{'up' if sel else 'down'}" if en else "disabled(PULLEN=0)"), "PULLSEL-mechanism"
        elif m & PUPD0_MASK:
            pd=(PUPDEN[0]>>bit)&1
            return (f"pull{'down' if pd else 'up'} (PUPDEN-mech)"), "PUPDEN-mechanism (DZ09 SETPULLUP=CLR PUPD)"
        else: return "none","no pull mask"
    else:
        if m & PULLSEL1_MASK:
            en=(PULLEN[1]>>bit)&1; sel=(PULLSEL[1]>>bit)&1
            return (f"pull{'up' if sel else 'down'}" if en else "disabled(PULLEN=0)"), "PULLSEL-mechanism"
        elif m & PUPD1_MASK:
            pd=(PUPDEN[1]>>bit)&1
            return (f"pull{'down' if pd else 'up'} (PUPDEN-mech)"), "PUPDEN-mechanism"
        else: return "none","no pull mask"
with open(OUT/'gpio_board_table.csv','w',newline='') as f:
    w=csv.writer(f)
    w.writerow(["pin","mode","mode_word_VA","mode_reg","dir_bit(1=out)","dout_bit","pullen_bit","pullsel_bit","pupden_bit","pull_effective_DZ09decode","pull_mechanism","function_in_stock_config","evidence","notes"])
    for pin in range(56):
        bank=0 if pin<32 else 1; bit=pin%32
        mw=pin//8; shift=(pin%8)*4; mode=(MODE[mw]>>shift)&0xF
        pull,mech=pull_decode(pin)
        notes=""
        if pin==45: notes="static mode0 OUT LOW holds panel low; LCD_Reset 0x10034D70 calls GPIO_ModeSetup(45,1) (0x10040538) before LCD_RSTB pulse"
        if pin==47: notes="panel strap: PULLEN1=1 PULLSEL1 bit15=0 PUPDEN1 bit15=1 -> pull-down (HARDWARE_NOTES s2)"
        if pin==1: notes="rear torch LED HW-verified; stock pin-byte table[0]=0x81"
        if pin==2: notes="stock pin-byte table[1]=0x82; custom FW uses as audio PA (no stock PA counterpart)"
        if pin==4: notes="GPIO4 strap selects SANGLONG vs ST7735S-A (STOCK_RE s5)"
        if pin in (43,44): notes="pin-byte table[14/15]=0xAB/0xAC no primary consumers found (STOCK_RE)"
        if 12<=pin<=21: notes="keypad pin-byte table idx3-12 (0x8C..0x95 &0x7F); copied reversed by 0x100282CC to RAM 0xF00FF874"
        if pin==26: notes="pin-byte table[13]=0x9A CMPDN camera power"
        w.writerow([pin,mode,f"0x{0x10083C3C+mw*4:08X}",f"GPIO_MODE{mw} (0xA0020C{mw*16:02X})",(DIR[bank]>>bit)&1,(DOUT[bank]>>bit)&1,(PULLEN[bank]>>bit)&1,(PULLSEL[bank]>>bit)&1,(PUPDEN[bank]>>bit)&1,pull,mech,FUNC.get(pin,""),"V(mode/dir/dout/pull bits from struct @0x10083C14)" + ("; S(function name DZ09/STOCK_RE)" if pin not in (1,45,47) else "; V(HW/stock code)"),notes])
print("gpio_board_table.csv done")
# struct header rows append? add separate section in report instead.

# ---------- keypad_matrix.csv ----------
# custom HW map (word,bit,key) word0=MEM1
kmap={(3,7):"LSK (menu)","menu":0}
custom=[(3,7,"LSK"),(2,14,"RSK"),(4,3,"UP"),(0,7,"DOWN"),(2,5,"LEFT"),(3,4,"RIGHT"),(1,6,"OK"),(3,1,"CALL"),(4,6,"0"),(1,3,"1"),(1,9,"2"),(1,0,"3"),(0,4,"4"),(0,10,"5"),(0,1,"6"),(2,2,"7"),(2,8,"8"),(1,15,"9"),(4,0,"STAR (*)"),(3,13,"HASH (#)")]
cmap={(w,b):k for w,b,k in custom}
# KROW pin per MEM word: MEM1=KROW0 pin21, MEM2=KROW1 pin20, MEM3=KROW2 pin19, MEM4=KROW3 pin18, MEM5=KROW4 pin17
krowpin={0:21,1:20,2:19,3:18,4:17}
krowname={0:"KROW0",1:"KROW1",2:"KROW2",3:"KROW3",4:"KROW4"}
with open(OUT/'keypad_matrix.csv','w',newline='') as f:
    w=csv.writer(f)
    w.writerow(["stock_idx","mem_word","mem_bit","KROW","KROW_pin","KCOL_pin","key","legend_guess","evidence","notes"])
    for idx in range(72):
        word=idx//16; bit=idx%16
        key=cmap.get((word,bit),"")
        legend={"LSK":"left softkey (Menu)","RSK":"right softkey (Back)","UP":"up arrow","DOWN":"down arrow","LEFT":"left arrow","RIGHT":"right arrow","OK":"center OK/select","CALL":"call (green)","STAR (*)":"* key","HASH (#)":"# key"}.get(key, key if key.isdigit() else "")
        ev="V-custom-HW + S-stock (idx space per STOCK_RE agent-3; lookup fn 0x1002B52C)" if key else "U (no key in HW-verified custom map; stock RAM table idx exists but legend unknown)"
        note=""
        if idx==0x4C: note="END/POWER comparison value lives at RAM table+0x4C (outside 72 entries) - see END row below"
        w.writerow([idx,f"MEM{word+1}",bit,krowname[word],krowpin[word],"U (MEM bit does not map 1:1 to a KCOL pin in primary evidence; KCOL pins 12-16 = KCOL4..KCOL0)",key,legend,ev,note])
    w.writerow(["END(row-1)","-","-","not a matrix key","-","-","END/POWER","power/end key","V (primary 0x10025CAC reads [0xA0730048] bit0; 0x1002B52C compares input to RAM table[0x4C] then calls 0x10025CAC)","analog-die sense bit, 20ms debounce in custom FW"])
print("keypad_matrix.csv done")
