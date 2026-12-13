# Camera power-on pseudocode (stock, byte-verified in translated ALICE_2)

See REPORT.md §B3/B8 for evidence, V/S/U marks, and the exact cam10 sequence.
VA = file_off + 0x1024C800 in alice2_decomp_translated.bin.

Common wrapper (both sensors)
  0x102FAD28  cam_power(dev_id_byte_from_RAM_struct, on=1):
    GPIO_mode(27,1); GPIO_mode(28,1); GPIO_mode(29,1); GPIO_mode(30,1)   // 0x10040538
    sccb_pin_setup(1, pin171, 1, pin172, stack{1,0xA0})                  // 0x102BE114 -> 0x102CAF7C
    dcl_pmu_set_voltage_and_enable(id=8, 2800000)                        // 0x102BE0D8 -> DCL B01 cmd4+cmd2
  off path (on!=1):
    dcl_pmu_disable(id=8)                                                // 0x102BE0AC -> DCL B01 cmd2 val0
    gpio_set_by_pinbyte(dev_id, 1)                                       // 0x10316814 (CMPDN=1)

GC6133 PowerOn 0x102B21F4 (struct ptr 0xF0108830, candidate table RAM 0xF005ABF0)
  trace(0x0F, "GC6133_SERIALPowerOn" @0x102B22CC; "SENSOR ID: %x" follows in pool area)
  GPIO_mode(26,1); delay_ms(5)                                           // 0x10040538, 0x100336CC
  cam_power(byte[0xF0108830], 1)
  byte[0xF0108810+4] = 1
  sccb_register(dev=0, slave=0x80, addr_w=1, data_w=1, speed=100)        // 0x102BE138
  delay_ms(5)
  *(u32*)0xA0420000 |= (1<<29)                                           // CAM block enable
  delay_ms(40)
  cmpdn(dev,0); delay_ms(2); cmpdn(dev,1); delay_ms(5); cmpdn(dev,0); delay_ms(1)
  GPIO_mode(27,1); GPIO_mode(28,1); GPIO_mode(29,1); GPIO_mode(30,1)     // 29 = MCLK mux, no divider code
  for idx in 0..255 (byte wrap):
    sccb_set_slave(dev=0, candidate[idx])                                // 0x102BE1DC
    delay_ms(1)
    id = sccb_read_reg8(0xF0)                                            // 0x10305E88
    if id == 0xBA: swap candidate[0]<->candidate[idx]; break
  trace(0x0F, fmt, id); return id

GC6153 PowerOn 0x102B2C28 (struct ptr 0xF010885C, candidate table RAM 0xF005AC04)
  identical prefix, except:
  for idx in 0..255:
    sccb_set_slave(dev=0, candidate[idx]); delay_ms(1)
    id16 = (sccb_read_reg8(0xF0) << 8) | sccb_read_reg8(0xF1)
    if id16 == 0x6153: swap candidate[0]<->candidate[idx]; break
  trace(0x0F, fmt, id16); return id16

Direct-register equivalent for bare firmware (fmvcama, for cam10):
  REG16(PMU_BASE+0x0130) |= 0x0801   // VCAMA CON0, datasheet A0700130; cam9-proven prefix
  // DCL set-voltage 2.8V == VCAMA CAL code 0 (CON1 reset 0) -- S, see REPORT B3
  REG32(0xA0420000) |= (1u<<29)
  GPIO26 (CMPDN via pin-byte/GPIO26): 0,2ms,1,5ms,0,1ms  (stock order above)
  GPIO27/28/29/30 mode1 (29=MCLK; leave clock at HW default, no divider in stock)
