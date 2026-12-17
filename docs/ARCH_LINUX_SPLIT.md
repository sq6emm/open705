# Splitting the main-CPU software: a real-time API layer and a Linux/GUI layer (feasibility study)

Date: 2026-12-09. Status: **study only**. No code was changed, nothing ran on the radio, and no Linux was
built or booted. Every hardware statement either cites a service-manual page or says where it comes from.

## Summary

- **Hardware:** the main processor is IC701 **R7S721001VCBG** (Renesas RZ/A1H, SM p85). It has one
  Cortex-A9 r3p0 core with MMU, NEON/VFPv3, 32+32 KiB L1 and 128 KiB L2. The vendor rates it at max 400 MHz; we clock it at 384 MHz.
  There is **10 MiB of SRAM** on the chip. **There is no external RAM**: no SDRAM/DDR part appears on any schematic page (p76-p96), and all
  P0-P11 pins go to peripherals (SM p85). The flash is a single QSPI **IS25LP128F, 16 MiB** (IC704, SM p85). There is an
  SD card (J831, SDHI0), a 480x272 LCD on VDC5, and USB0 running at full speed through a TUSB2046 hub (SM p87).
- **Will Linux run?** Technically yes, but with no margin. Mainline supports RZ/A1H (`r7s72100.dtsi`), and GR-Peach
  runs with 10 MiB SRAM and an XIP kernel from QSPI. Renesas reported about 4.5 MB of RAM for the XIP kernel alone with all
  drivers. That leaves about 5 MiB for the GUI, decoders (Q65 30 s = 1.16 MiB), audio/IQ buffers and the RT layer. Mainline
  lacks drivers for VDC5 and SSIF (audio), CC3120 and our sub-CPU link. Linux also costs CPU,
  and the decoders already take 14-34 % (FT8) and up to 85 % (FT4).
- **AMP / hypervisor:** ruled out. There is one core, the A9 has no virtualization extensions, and TrustZone on this SoC
  **does not isolate** RAM or peripherals (per the manual only the GIC and L2 look at the secure bit). So Linux could
  always touch the TX pins.
- **Recommendation:** split into two layers **yes**, but not through Linux on this CPU. Proposal:
  (1) in the current bare-metal firmware, carve out an **RT-core** layer: only it touches the hardware, the TX interlocks
  run from interrupts and a timer, and the API is messages and rings in memory;
  (2) expose the same API, serialized, **externally** (USB CDC, WLAN), so that the GUI and decoders can run
  on a phone or PC;
  (3) the sub-CPU (our firmware) as a second, hardware-independent TX guard.
  Linux stays as a research spike in QEMU only, with clear go/no-go criteria. The phases are in section 7.

## 1. Hardware facts (verified)

Sources: **SM pNN** = `IC-705_SM.pdf`, PDF page, read with `tools/smview.sh words|crop`. **RZ-HWM** = Renesas
*RZ/A1H Group, RZ/A1M Group User's Manual: Hardware* R01UH0403EJ0700 Rev.7.00 (text extract `man.txt`, a local copy, not published;
line numbers given). **RE** = our stock-firmware reverse engineering
(docs/HW_FACTS.md, docs/HW_INVENTORY.md).

| Item | Fact | Evidence |
|---|---|---|
| Main CPU | IC701 **R7S721001VCBG** = RZ/A1H, BGA (ball names A1..AB22) | SM p85: the part label appears on all four IC701 symbol blocks |
| Core | **single-core** Arm Cortex-A9 MPCore r3p0; FPU + NEON included; Accelerator Coherence Port not included | RZ-HWM §2 (man.txt 6980-6993) |
| MMU / caches | MMU with 128 TLB entries; L1 32 KiB I + 32 KiB D (write-back); L2 = L2C-310, **128 KiB**, 133 MHz | RZ-HWM Table 1.1 (man.txt 2600-2612) |
| Clock | max 400 MHz (RZ-HWM Table 1.1). Board: X701 CR-1017 48 MHz on USB_X1 (SM p85, block diagram SM p77); stock FRQCR gives **I = 384 MHz**, P1 = 64 MHz, P0 = 32 MHz | SM p85; FRQCR value from RE (HW_INVENTORY §1 "Clock") |
| On-chip RAM | **10 MiB** at 0x20000000-0x209FFFFF, pages 0-4; 128 KiB of it can be retained in deep standby | RZ-HWM man.txt 2577, 3078, 7994 |
| External RAM | **none**. The SoC has a bus state controller with SDRAM support (CS0-CS5, up to 64 MiB per area; RZ-HWM Table 1.1), but: (a) no SDRAM/DDR/PSRAM part appears on any schematic page p76-p96 (the main-unit memory parts on SM p85 are IC704 IS25LP128F and IC705/IC706 GT24C1024 EEPROMs); (b) every IC701 port pin P0_x..P11_x is routed to a named peripheral net (SPI, GPIO, LCD, SD, ...) and none to an address/data bus; (c) CKIO (V1) goes only to test point CP706. The SDRAS/SDCAS/SDCKE nets on SM p81 belong to the IF-DSP IC202 (ADSP-21478), and no memory is connected to them there either | SM p85 (all four IC701 blocks), p81, p77 |
| Code flash | IC704 **IS25LP128F**, 128 Mbit = **16 MiB** serial quad-SPI (CE#, SO/IO1, WP#/IO2, HOLD#/IO3, SCK, SI/IO0) on nets SFL_SS/SFL_CK/SFL_D0..D3 = SPIBSC0 (P9_2..P9_7), memory-mapped (XIP) at 0x18000000. One device: no dual-QSPI, no NOR, NAND or eMMC | SM p85 (crop: IC704 pins 1-8); RDID 9D 60 18 on hardware (HW_INVENTORY) |
| Other non-volatile memory | IC705, IC706 GT24C1024 (1 Mbit I2C EEPROMs: settings, calibration) | SM p85 |
| SD card | socket J831 (DAT0-3, CMD, CLK, CD/DAT3) on SDHI0 (SD_* nets, P11_4..P11_11); card supply SD3R3V switched by Q801/Q802 from SDPWS (P11_3) | SM p85 |
| LCD | VDC5 channel 0, RGB pixel bus (LCD_R*/G*/B*, LCD_CLK/VS/HS/DE) on P6/P10/P11; LCD_PWS P8_15, LCD_ON P6_7; LCD3R3V. The panel is a module; the schematic does not state its resolution. **480x272 RGB565** comes from the stock VDC5 register sequence (RE). Frame buffer 480x272x2 = 255 KiB | SM p85, SM p78; resolution RE (HW_INVENTORY "LCD") |
| Touch | IC41 UC6528 (ADS7846-type resistive controller), bit-banged on P3_4/5/6/10/11/12 (TW* nets) | SM p78, SM p85 |
| USB | USB0 (DP0/DM0 AA12/AB12) -> hub IC1221 **TUSB2046** (a full-speed USB hub per TI) -> the radio's USB socket; hub port 4 = PCM2901 USB audio codec IC1191 (its own USB device, not the CPU). USB1 unused. Stock never sets HSE, so the link is **full speed only, 12 Mbit/s**, although the SoC has two USB 2.0 HS host/function channels | SM p87, SM p85; HSE: RE (HW_FACTS "USB0") |
| WLAN / BT / GPS | CC3120MOD (SPI network processor on RSPI1), HRM1016 Bluetooth (SCIF4), GPS (UART) | SM p87 |
| RT peers | sub-CPU STM32L051R8H6 (SM p86; gates TXS/VTXS/UTXS from SCTXS, runs **our own firmware** since 2026-12-08), FPGA 10CL025 (SM p83, our own design), IF-DSP ADSP-21478 (SM p81), DV-DSP TMS320C5517 (SM p84) | SM p81, p83, p84, p86 |

Two consequences shape everything below:

1. **10 MiB is all the RAM there is**, for code and data alike, unless code runs from the 16 MiB QSPI flash (XIP).
2. **One core.** Any "two layers" design shares a single CPU: either by interrupt priority, or by sending one layer off-chip.

Bus security (relevant to TrustZone, §3.2): every bus master issues non-secure accesses, and of the slaves **only the
interrupt controller and the L2 cache look at the secure/non-secure bit**. RAM and peripherals do not
(RZ-HWM §5.8.1(3), §5.8.3(3), §5.8.5(3); man.txt 8121-8125, 8160, 8180).

## 2. Can Linux run on it?

### 2.1 Upstream support for the SoC

Mainline Linux has `arch/arm/boot/dts/renesas/r7s72100.dtsi` (fetched 2026-12-09) [W1]. It describes a single
`arm,cortex-a9` CPU, the PL390 GIC, the PL310 L2, the CPG clocks, IRQC, SCIF0-7, RSPI0-4, RIIC0-3, `renesas,rza1-usbhs` for
USB0 and USB1 (Linux USB gadget is possible through the `renesas_usbhs` driver), SDHI0/1, MMCIF, DMAC, OSTM, MTU2, WDT,
RTC, Ethernet, CEU and pinctrl.
**It has no VDC5 (display) node, no SSI/SSIF (audio) node, no SPIBSC controller node and no ADC node.**

GR-Peach is the board closest to the IC-705: the same RZ/A1H, no SDRAM, one 8 MiB QSPI. Its mainline device tree
[W2] declares `memory@20000000` with 10 MiB, the flash as `mtd-rom` at 0x18000000, and the root file system as a 2 MiB
XIP partition (`root=/dev/mtdblock0`). So upstream does run on RZ/A1H with on-chip RAM only, using an XIP kernel.

XIP caveats:

- Upstream does not support XIP for ARMv7-A platforms built under ARCH_MULTIPLATFORM. This is the stated reason the
  RZ/A2M EVB device tree needs SDRAM [W3]. Nicolas Pitre called the restriction artificial: a single-platform XIP
  kernel can be built with Kconfig tweaks [W3].
- In practice an RZ/A1 XIP kernel means a non-multiplatform build, or Renesas' own BSP. The old BSP layer is
  `meta-renesas-rza1` (kernel 3.14, years without commits) [W4]. Timesys also documented XIP on the RSK-RZA1 [W5].
- Measured by Renesas: "I'm running an xipImage with all the RZ/A1 upstream drivers enabled and only using about
  4.5MB of total system RAM" (Chris Brandt, LKML, 2017-08-16) [W6]. That thread is the cramfs refresh that added
  XIP of user-space binaries from flash to cramfs (Linux 4.15). AXFS was the out-of-tree alternative shown by Renesas
  at ELC 2017 [W7].

There is no NuttX or Zephyr port for RZ/A1. Zephyr's Renesas RZ support covers RZ/A2M, RZ/A3UL, RZ/A3M, RZ/T2, RZ/N2 and RZ/G3S;
NuttX lists other Renesas families [W8][W9]. Renesas ships a **FreeRTOS** SDK for RZ/A1H [W10], and Mbed OS supported
GR-Peach.

### 2.2 RAM budget (estimate)

| Consumer | RAM | Basis |
|---|---|---|
| Bootloader reserve 0x20000000-0x20004FFF (page table, service block with `confirm`) | 20 KiB | docs/BOOTLOADER.md |
| XIP kernel data, bss, page tables, slab, page cache, init + busybox | 2.5-4.5 MiB | 4.5 MB with all drivers [W6]; a trimmed kernel is less [estimate] |
| GUI process (LVGL or similar on fbdev) and control logic | 0.5-1 MiB | estimate |
| Frame buffer, 1 or 2 x 255 KiB (CMA or reserved) | 0.25-0.5 MiB | 480x272x2 |
| Decoder region (one period decoder + one stream decoder) | 1.27 MiB (2 MiB reservation) | main/digi/MEMORY_PLAN.md §1 |
| Audio + IQ DMA rings, scope | 0.1-0.3 MiB | MEMORY_PLAN.md §1 (38.4 KB per 50 ms double set) |
| The RT layer, if it is not a Linux driver (§3) | 0.3-1 MiB | today's diag image is 0.55 MiB of code + 1.36 MiB of bss, mostly test stores |
| **Total** | **~5-8.5 MiB of 10** | |

It fits on paper, with 1.5-5 MiB of slack, no swap and fragmentation risk. A non-XIP kernel (zImage in RAM) adds
about 3-5 MiB and **does not fit** next to the GUI and decoders.

### 2.3 Storage and boot under the bootloader-first rule

- Flash map (docs/BOOTLOADER.md): bootloader 0x000000-0x0FFFFF, untouched; **firmware-main region
  0x100000-0xFFFFFF (15 MiB)**. A Linux "firmware-main" would hold an XIP kernel of about 3-4 MiB, a cramfs/AXFS rootfs of 2-6 MiB
  and a DTB. It fits. ICOM's firmware comes back the same way as today: "Restore ICOM" from `\recovery.dat` on SD,
  driven by the bootloader. The POWER-key menu is not affected, because the bootloader runs first and Linux never
  writes block 0.
- Required changes: a new package type, an XIP package that stays in flash instead of the current
  RAM-copied payload (max 9 MiB, 0x20100000-0x209FFFFF), and a small shim for the Linux boot ABI. The hand-over today gives
  `r1 = 0x20004000`; Linux wants `r1 = machine`, `r2 = DTB`.
- **Writing the flash while Linux executes from it** is the hard part. SPIBSC cannot be in XIP mode and in
  programming mode at once. The `confirm()` call already handles this: it runs from RAM with interrupts masked, so a
  kernel driver can call it. Any other flash write (`fwinstall`, settings) must stay in the bootloader. **Rule: Linux
  never writes the QSPI.** Writable data goes to the SD card. This also protects restorability.
- An alternative is to load the kernel from SD into RAM. It does not fit (§2.2).
- The 0x600000+ "cal_keep" note in HW_INVENTORY.md conflicts with BOOTLOADER.md's claim that the whole of
  0x100000-0xFFFFFF belongs to firmware-main. This must be settled before any large image is placed there, Linux or
  not (open item O1).

### 2.4 Drivers: what exists and what is missing

| Function | Upstream status | Work for IC-705 |
|---|---|---|
| Display | no VDC5 driver in mainline (W1 has no node) | **simplefb**: the bootloader programs VDC5 (it already does) and Linux uses its frame buffer as `simple-framebuffer`. A real DRM/fbdev VDC5 driver means porting from the old Renesas BSP |
| Touch | `ads7846` driver exists | over `spi-gpio` on the bit-banged pins (SM p78) plus calibration from EEPROM |
| SD card | `renesas,sdhi-r7s72100` exists | DT only |
| USB device | `renesas_usbhs` with `rza1-usbhs` | gadget CDC-ACM / UAC / ECM at **full speed** (hub TUSB2046) |
| Audio / IQ (SSIF0/3/5 from the IF-DSP) | **no SSIF node or driver for RZ/A1** | new ASoC CPU-DAI driver; the IQ format of dsp/CONTRACT.md §6 needs a custom capture path |
| RSPI to FPGA, DSPs | `rspi-rz` exists | the IF-DSP boot and word protocol, FPGA configuration and FP link would all be new kernel or user-space code |
| Sub-CPU link (SCIF3 + SCTRG/SCACK handshake) | SCIF exists; the handshake does not | custom driver |
| CC3120 WLAN | no Linux netdev; it is a network processor with TI's host driver | user-space SimpleLink over spidev, no Linux IP stack |
| BT HRM1016, GPS | serial | user space |
| L2 cache, MMU, NEON | yes | the decoders gain from caches being on (today the MMU is off, MEMORY_PLAN.md §4) |

**Net:** about half of the radio-specific I/O would have to be rewritten as Linux drivers. That code already exists
as bare-metal in `main/diag/`: IF-DSP, FPGA, sub-CPU, TX chain, SSIF audio, IQ.

### 2.5 CPU budget

Decoder load at 192 MIPS (estimate, main/digi/INTEGRATION.md): FT8 14-34 %, **FT4 24-85 %**, Q65 about 0.4-2.3 s per decode.
Linux running XIP from one quad-SPI device has instruction fetches miss to slow flash. The L2 helps, but the kernel's
own overhead (timer tick, scheduler, page faults, context switches) comes out of the same budget. FT4 would probably
miss its periods. GUI redraws on a 384 MHz A9 without a GPU are fine at 480x272 with LVGL; X11, Wayland or Qt are out of the question.

**Verdict on full Linux:** possible, but the margin is thin in RAM, flash bandwidth and CPU. It needs a
non-multiplatform XIP kernel, simplefb and several new drivers. It would duplicate radio I/O that already works on bare
metal, and it does not give the TX-safety isolation the owner wants (§3.2).

## 3. Architecture options

### 3.1 Requirements that decide the comparison

- R1: TX-safety interlocks are in the RT layer and cannot be bypassed by the app layer. They are: band limits (lowest TX band 630 m), the TX
  ban flag, time-out timer, PLL unlock inhibit at 25 MHz and above, Vd/THML/IDL limits, PTT dead-man.
- R2: ICOM's firmware stays restorable. The bootloader and the POWER-key menu are never overwritten by the app layer.
- R3: it fits 10 MiB of RAM and one core.
- R4: decoders keep real-time throughput (FT8/FT4 within their periods).
- R5: effort is reasonable for this project and fits the 2026-12-09 operator-app priority.

### 3.2 Why AMP and hypervisor-light are ruled out

- **AMP across cores:** impossible. The CPU has one core (RZ-HWM §2).
- **Hypervisor:** Cortex-A9 (ARMv7-A) has no Virtualization Extensions (no HYP mode, no stage-2 translation), so
  Jailhouse, Xen and KVM cannot run.
- **TrustZone dual-OS** (SafeG-style: RTOS in the secure world on FIQ, Linux in the normal world on IRQ) gives
  interrupt **priority** but **no isolation** on this SoC. RAM and every peripheral ignore the secure bit, and only the
  GIC and the L2 cache check it (RZ-HWM §5.8). Linux in the normal world could still write the TX port pins (SCTXS
  P4_9, RESL P10_6, PA strobes). The interlock would hold only as long as Linux behaved, which is the same as having no
  isolation. It would also need a secure monitor, a secure-world RTOS port and Linux boot changes. Ruled out.
- **The only real hardware isolation on this radio is another chip:** the sub-CPU (our firmware) gates TXS/VTXS/UTXS
  from SCTXS, and the FPGA (our design) controls the DAC/AMS path. Interlocks placed there survive any main-CPU bug.

### 3.3 Comparison

Scores: + good, 0 acceptable, - poor. Times and sizes are estimates unless cited.

| | A. Full Linux, RT in kernel drivers | B. TrustZone RTOS + Linux | C. RTOS (FreeRTOS) with an RT domain and an app domain | D. External host runs GUI and decoders; radio exposes the API | E. Current bare metal with a strict internal API (RT-core + app loop) |
|---|---|---|---|---|---|
| R1 TX safety in the RT layer | 0: kernel drivers, but any root process can mmap `/dev/mem` | -: no isolation (§3.2) | +: RT tasks at top priority; MPU-less, so it is discipline plus review | +: the app is off-chip and physically cannot touch pins | +: the RT-core owns the pins; ISR/timer-driven checks; reviewable boundary |
| Real-time guarantees | 0: PREEMPT_RT gives tens of µs, but XIP stalls | 0 | +: µs | +: unchanged RT-core | +: µs (ISR); add timer-driven interlocks |
| Boot time | -: about 2-5 s on top of the bootloader [estimate] | - | +: under 0.5 s | +: radio as E; the host app starts separately | +: today's |
| RAM | -: 5-8.5 of 10 MiB | - | +: about 3-4 MiB | +: the radio holds no decoders or GUI (optional) | +: about 3-4 MiB |
| CPU for decoders | -: kernel overhead + XIP | - | 0: small RTOS overhead | +: phone/PC CPU, wideband possible | +: all of it |
| Effort | -: XIP build, simplefb, 4-6 new drivers, port of IF-DSP/FPGA/sub/TX code | --: plus a secure monitor | 0: port the loop to tasks, IRQ-driven drivers | 0: protocol, streaming, a host app or a WSJT-X/CI-V bridge | +: refactor inside `main/diag/`, no new platform |
| Restorability risk | 0: new XIP package type; Linux must never write QSPI | 0 | +: same package type as today | +: none | +: none |
| Who benefits | GUI developers who want Linux tools | - | team | operators with a phone/PC; WSJT-X users | everybody, and it is the base for C and D |

## 4. API definition sketch

The same message set serves three transports: in-chip (RT-core <-> app loop), USB/WLAN (radio <-> host), and a
future RTOS or Linux user space. The RT-core is the **only** code that touches the RT hardware: ports, RSPI, SCIF3,
SSIF, FPGA, DSP, the sub-CPU link and the TX chain.

### 4.1 Commands (app -> RT-core), each with a sequence number; answer `ACK(seq, status)`

| Group | Commands |
|---|---|
| Session | `HELLO(api_version)`, `CAPS?`, `LEASE(ctrl, ttl_ms)` (one controller at a time; the lease ends without a heartbeat) |
| Receiver | `SET_FREQ(vfo, Hz)`, `SET_MODE(mode, filter)`, `SET_AGC`, `SET_NB/NR/notch`, `SET_ATT/PREAMP`, `SET_SQL`, `SET_AF/RF gain`, `SELECT_ANT/BAND` |
| Streams | `STREAM_OPEN(kind, rate, format, ring_id)`, `STREAM_CLOSE`; kinds: RX audio (48/12/8 kS/s), IQ (`7E 01` modes 1/2/3, dsp/CONTRACT.md §6), scope, TX audio/IQ |
| Transmit | `TX_ARM(band, power_max, mode)`, `PTT(on, heartbeat_ms)`, `TX_HEARTBEAT`, `TX_ABORT`. The RT-core refuses with a reason code (ban, band, unlock, Vd, THML, SWR, timeout) |
| HMI pass-through | `LCD_SURFACE(addr)` (app draws; RT-core only flips), `BACKLIGHT(level)`, `LED`, `BEEP` |
| System | `POWER_OFF`, `REBOOT_TO_BOOTLOADER`, `TIME_SET`, `SETTINGS_GET/PUT` (EEPROM writes only through the RT-core and only where the owner allows them) |

### 4.2 Events (RT-core -> app)

`KEY(code, press/hold/release)`, `KNOB(id, delta)` (dial, encoders), `TOUCH(x, y, down)`, `METER(S, PO, SWR, ALC,
Id, Vd, THML)` at 10-20 Hz, `STATE(rx/tx, band, freq, mode)` on change, `TX_STATE(off/armed/on, reason)`,
`FAULT(code)`, `POWER(source, battery)`, `GPS(fix, time)`, `STREAM_XRUN(id)`.

### 4.3 Transport

- **In-chip:** single-producer, single-consumer rings in a fixed shared-RAM area: one command ring, one event ring and
  one ring per stream. Each slot is length + type + payload, with a 32-bit sequence and a CRC in debug builds. Doorbell: a GIC SGI
  or software-raised IRQ for the RT side; the app side polls once per loop pass. Ring memory is uncached, or cached with
  explicit clean/invalidate, according to MEMORY_PLAN.md §4. Stream rings carry timestamps from the SSIF frame count
  (CONTRACT.md §6). Example: 12 kS/s complex IQ at 2 x 32 bit = 96 KB/s, so a 200 ms ring is about 19 KiB.
- **External:** the same messages in a framed binary protocol (length, type, seq, CRC-16) over USB CDC-ACM. The
  stock device already has two CDC functions, so control and streams can be separated. TCP is also an option over CC3120
  (SPI-limited; the throughput still needs measuring). Budget at USB full speed (about 1 MB/s usable): 12 kS/s IQ (96 KB/s) and
  48 kS/s audio (192 KB/s) fit together. 48 kS/s 32-bit IQ (384 KB/s) fits alone. A CI-V gateway on the host or on
  the radio maps the API to ICOM CI-V for WSJT-X, fldigi and similar programs.
- **Safety rules carried by the protocol:** PTT is a lease. The RT-core drops TX when heartbeats stop
  (`heartbeat_ms` ≤ 1000), when the USB cable is pulled, or when the WLAN link drops. The TX ban and band limits are
  RT-core configuration that no API message can lift. The sub-CPU independently drops TXS/VTXS/UTXS when the main CPU
  stops its keep-alive frames. That last one is a proposed sub-CPU firmware feature and needs checking against
  docs/PROBES.md §2.

## 5. Recommendation

1. **Do the split, but as E + D, not Linux.** Inside the current firmware-main, separate an **RT-core** (drivers, TX
   state machine, interlocks, streams; interrupt- and timer-driven, no blocking) from an **app layer** (GUI, operator
   logic, decoders in the existing cooperative `step(budget)` form). The two layers talk only through the §4 API. This
   is the "real technical API, separated from control and decoding" the owner asked for, without spending RAM and CPU on an OS.
2. **Expose the same API externally** (D). A phone or PC can then run a full GUI, wide-band decoders and WSJT-X
   through a CI-V bridge, while the radio keeps the safety-relevant layer. This is the most capable "Linux GUI" option,
   and the Linux runs off the radio.
3. **Make the sub-CPU (and the FPGA) the second, hardware-separate TX guard.** This is the only real isolation
   available on this board.
4. **Optional later step C:** if the app layer grows beyond a cooperative loop, move it to FreeRTOS tasks (Renesas has an
   RZ/A1H FreeRTOS SDK [W10]). The RT-core keeps the top IRQ priorities. The API does not change.
5. **Linux (A) only as a QEMU research spike** with go/no-go criteria. It must not take time from the operator-app goal.

## 6. Risks and open items

- O1: the flash region 0x600000+ "cal_keep" (HW_INVENTORY.md) versus firmware-main 0x100000-0xFFFFFF (BOOTLOADER.md).
  Settle it before any large image is placed there.
- O2: the MMU and D-cache are off in firmware-main today (MEMORY_PLAN.md §4). Every option needs at least a
  section-mapped cached setup for decoder data.
- O3: the CPU figures are Unicorn instruction counts at an assumed 192 MIPS. Measure on the radio with the PMU cycle
  counter before deciding anything CPU-bound.
- O4: the sub-CPU keep-alive / TX-drop feature is a proposal and must be designed against the real sub-CPU firmware.
- O5: the TUSB2046 full-speed limit comes from TI's product description and the stock HSE=0 setting. It is not a
  schematic statement.

## 7. Phased plan

| Phase | Work | Gate |
|---|---|---|
| P0 (now) | Write the API spec (`docs/API.md`): message IDs, structs, version, error codes, ring layout. No code change | owner review |
| P1 | In `main/diag/` or the operator firmware: create the `rtcore/` module boundary. Move pin, RSPI, SCIF3 and SSIF ownership behind it; TX state machine and interlocks driven by timer interrupt; in-chip rings; the app loop uses only the API. Static check: no app file includes hardware headers | Unicorn tests green; QEMU on the live emulator :8099; then the radio (TX ban stands) |
| P2 | External transport: framed protocol over the second CDC function; stream IQ and audio; a host reference client (Python in Docker) and a CI-V bridge | QEMU and USB loopback; XRUN counters zero for 10 min |
| P3 | Sub-CPU keep-alive guard and FPGA TX-path lock as the hardware second layer | sub-CPU emulation, then the radio, in receive mode only |
| P4 (optional) | App domain on FreeRTOS if the cooperative loop is too limiting | latency tests |
| S (spike, parallel, low priority) | Single-platform XIP Linux for the QEMU RZ/A1H machine: simplefb, SDHI, usbhs gadget, cramfs-XIP rootfs; measure free RAM after boot with LVGL and the FT8 decoder | **go only if** ≥ 2 MiB is free with GUI + FT8, boot ≤ 3 s, FT4 keeps up in emulation, and a design exists where Linux never writes the QSPI and never owns TX pins. Otherwise close the spike |

## Sources

- [W1] Linux mainline `r7s72100.dtsi`: https://raw.githubusercontent.com/torvalds/linux/master/arch/arm/boot/dts/renesas/r7s72100.dtsi
- [W2] Linux mainline `r7s72100-gr-peach.dts`: https://raw.githubusercontent.com/torvalds/linux/master/arch/arm/boot/dts/renesas/r7s72100-gr-peach.dts
- [W3] "ARM: dts: rza2mevb: Upstream Linux requires SDRAM" (Geert Uytterhoeven, 2020/2021; Nicolas Pitre's reply):
  https://lists.infradead.org/pipermail/linux-arm-kernel/2021-March/642120.html ,
  https://lore.kernel.org/all/20200507080528.547-1-geert+renesas@glider.be/t/
- [W4] meta-renesas-rza1 layer: https://layers.openembedded.org/layerindex/branch/master/layer/meta-renesas-rza1
- [W5] Timesys, RSK-RZA1 XIP guide: https://linuxlink.timesys.com/docs/gsg/rsk_rza1_xip
- [W6] Chris Brandt, LKML 2017-08-16, "RE: [PATCH 0/5] cramfs refresh for embedded usage": https://lists.openwall.net/linux-kernel/2017/08/16/570
- [W7] Electronic Design, "XIP with Linux: A New Spin on Embedded Architecture": https://www.electronicdesign.com/technologies/embedded/article/21805857/xip-with-linux-a-new-spin-on-embedded-architecture
- [W8] Renesas RZ Zephyr support wiki: https://github.com/renesas/zephyr/wiki/
- [W9] NuttX Renesas platforms: https://nuttx.apache.org/docs/12.7.0/platforms/renesas/index.html
- [W10] Renesas RZ/A1H product page and FreeRTOS SDK: https://www.renesas.com/en/products/microcontrollers-microprocessors/rz-mpus/rza1h-rtos-mpu-10mb-chip-ram ,
  https://www.renesas.com/in/en/products/software-tools/software-os-middleware-driver/software-package/rza1h-software-development-kit-free-rtos.html
- RZ/A1H hardware manual R01UH0403EJ0700 Rev.7.00, local text extract `man.txt` (a local copy, not published).
- Service manual `IC-705_SM.pdf` (a local copy, not published), pages 77, 78, 81, 85, 86, 87 (crops in `out/sm/p85_*.png`).
