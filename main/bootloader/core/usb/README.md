# USB console, debug monitor and GDB stub of the service image

Scope: `main/bootloader/core/usb/` (USB0 function driver + CDC-ACM), `main/bootloader/core/mon/` (console, memory access, block
transfer, load-and-run, GDB remote stub, fault recovery), `emu/usbmodel/` (controller model, host,
tests), `tools/gdbtool/` (PC side). Contract with the core: `main/bootloader/core/include/con.h`, `plat.h`.

Status: verified in emulation only (`emu/usbmodel/test_usbmon.py`, 9 tests; evidence of the last
run in `emu/usbmodel/evidence/usbmon_evidence.txt`, a new run writes `out/usbmon_evidence.txt`).
Nothing here has run on a radio yet.

## Hardware path (service manual `IC-705_SM.pdf`, PDF page numbers)

| Fact | Source |
|---|---|
| micro-USB -> MAX14656 (IC1251) UR/UT/TD -> TUSB2046 hub (IC1221) upstream DP0/DM0 | p87 (MAIN UNIT 8/8) |
| hub port 2 (DP2/DM2, R1223/R1224 27R, R1221/R1222 15k pull-downs) -> nets USB_0P/USB_0M -> CPU DP0/DM0 | p87, p85 (MAIN UNIT 6/8) |
| hub port 4 -> PCM2901E codec (IC1191); ports 1, 3 unused | p87 |
| hub is self-powered (BUSPWR low), upstream pull-up R1232 1.5k to its VCC = USB3R3V | p87 |
| USB3R3V = H3R3V through P-FET Q1192, driven by N-FET Q1191, gate = **UPWS** (pull-down R1199): high = on | p87 |
| UPWS = CPU **P7_13** (ball N1). Same port: P7_14 DSP_PD, **P7_15 PWRS** (never touched) | p85 |
| **VBUS0** (CPU) = drain of N-FET Q1221 with pull-up R1225 10k, clamp D1221; gate = hub PWRON2 (active low) | p87 |
| 48 MHz X701 for the CPU (USB_X1/USB_X2 pins on the same sheet) | p10, p85 |

Consequences:
- Without UPWS = 1 the hub is unpowered and the PC sees nothing at all (not even the hub).
- VBUS0 polarity: hub port 2 unpowered -> PWRON2 high -> Q1221 on -> VBUS0 **low**. When the PC has
  configured the hub and switched port 2 power on, PWRON2 goes low -> Q1221 off -> VBUS0 **high**.
  So `INTSTS0.VBSTS = 1` means "a host is there and port 2 is powered", and only then the D+ pull-up
  is switched on - exactly what the stock driver does.
- The hub is USB 1.1: the link is full speed. HSE is never set (stock does not set it either).
- DP0/DM0/VBUS0/USB_X1/USB_X2 are dedicated pins: no pin multiplexing is needed for USB0.

## Register sequence (`con_init()` in `usb0.c`) and where each value comes from

Stock = IC-705 E1.40 main application (RE corpus in the 705 tree, `notes_qemu/fwmap`).

Since bootloader 0.7 a step 0 comes first (`usb_known_state()`, ours, not stock; docs/BOOTLOADER.md "Bootloader 0.7"): clock
on, events off, EP0 / pipes NAK, status cleared, DPRPU off, USBE / UPLLE / SUSPM off; D+ off 400 ms with the hub powered when
the device was still attached at entry; then UPWS driven low until 300 ms after the start (at least 10 ms).

| Step | Write | Source |
|---|---|---|
| 1 | PMC7.13 = 0 (if set), `PSR7 = 0x20002000` (P7_13 = 1, masked write: bit 15 untouched), PM7.13 = 0 | SM p85/p87; same PSR idiom the stock uses for SDPWS |
| 2 | `STBCR7 (0xFCFE0430) &= ~0x02` (MSTP71: USB0 clock), dummy read | stock FUN_20245bd4, literal 0x20246B2C (`& 0xfd` for channel 0) |
| 3 | `BUSWAIT = 3`, `D0FBCFG = 0`, `D1FBCFG = 0` | FUN_20245bd4 |
| 4 | USBE off if set; if SUSPM was set: DVSTCTR0/INTENB0/INTENB1 = 0, status registers cleared with the stock masks (0xF808, 0xD870) | FUN_20245bd4 |
| 5 | `SUSPMODE = 0`; `SYSCFG0 = (SYSCFG0 & 0x0004) \| 0x0002` (UPLLE, UCKSEL kept = 0: 48 MHz USB_X1) | FUN_20245bd4 |
| 6 | wait 2 ms (stock: 1 OS tick) | FUN_20245bd4 -> FUN_2024408c(1) |
| 7 | `SUSPMODE = 0x4000` (SUSPM), `SYSCFG0 \|= 0x0001` (USBE) | FUN_20245bd4 |
| 8 | `DVSTCTR0 = 0`, INTENB1/NRDYENB/BEMPENB/SOFCFG = 0, `DCPMAXP = 64` | FUN_20245bd4 |
| 9 | `INTENB0 = 0x9900` (VBSE, DVSE, CTRE, BRDYE), `BRDYENB = 0x0002` - polled; the GIC source stays off | stock shadow is 0xDF00 (FUN_2024a0a0) |
| 10 | when `INTSTS0 & 0x0080` (VBSTS): `SYSCFG0 \|= 0x0010` (DPRPU) | FUN_20245bd4 tail, FUN_2024617c |
| bus reset | `DCPCTR = 0x0100`, `DCPCFG = 0`, `DCPMAXP = 64`, `DCPCTR = 0` | stock pipe-0 open (FUN_20247984) |
| pipes | FIFO select `0x0800 \| pipe` (MBW = 32 bit), wait for read-back; CFIFO for EP0, D0FIFO for OUT, D1FIFO for IN | FUN_20246b38 / FUN_202468e8 / FUN_20246564 |
| FIFO access | 32-bit words; tail: 1 byte @+3, 2 bytes as a word @+2, 3 bytes word @+2 then byte @+1; reads always 32 bit; short packet `xFIFOCTR = 0x8000`, clear `0x4000` | FUN_20246964, FUN_2024639c, FUN_20246718 |
| EP0 data stage | `DCPCTR = 0x0081` (SQSET + BUF) | FUN_202486fc |

Differences from stock, on purpose: the CDC pipes are single-buffer, non-continuous 64-byte pipes
(`PIPECFG 0x4001` OUT on pipe 1, `0x4012` IN on pipe 2, `0x8013` interrupt IN on pipe 6; `PIPEBUF`
8 / 16 / 4). Stock uses DBLB|CNTMD with 512/1024-byte buffers (`0x4310`/`0x4380`, `0x1C00`/`0x3C00`),
which delays packets that are an exact multiple of 64 bytes - wrong for a console.

If VBUS0 is never seen within 4 s of init the driver logs what the controller reports and switches
the pull-up on anyway (covers a fault in the Q1221 sense path only).

Device: full speed, VID:PID `1209:0705` (private, unpublished), CDC-ACM (class 2/2 + data 0x0A),
strings `open705` / `IC-705 service monitor (SVC)`. EP1 OUT + EP2 IN bulk 64, EP3 IN interrupt 16.

## The one interrupt: break-in while uploaded code runs

The monitor polls USB; nothing is polled while uploaded code / the gdb debuggee runs. For exactly
that time GIC source 73 (USBI0) is enabled (`usb0_brk_arm`): console data (gdb Ctrl-C, any key), a
SETUP packet, a bus reset or a VBUS change raises IRQ -> the existing IRQ vector -> `mon_fault(EXC_IRQ)`
-> source disabled, EOI, debuggee stopped (`T02` / `=STOP interrupted`). The monitor and the core
always run with IRQ masked; no vector-table change. GIC values are the stock ones (priority 0x10,
ICDISER2 bit 9: FUN_20245bd4; ICCICR.0, ICCBPR 3, ICCPMR 0xFF, ICDDCR.0: FUN_201248d8/FUN_201246d4;
EOI: stock IRQ entry 0x20005264). `brk off` disables the mechanism.

## Console

Open the port, press Enter: prompt `svc> `. `help` lists the monitor commands and the commands the
core registered (`info`, `log`, `token`, `sd`, `flash`, `restore`, `reboot`, ...).

    md[.b|.w|.l] <addr> [count]        mw[.b|.w|.l] <addr> <value> [count]     mf[.b|.w|.l] <addr> <bytes> <value>
    regs | regs <name> <value>          go <addr> [r0..r3]   cont   step        crc <addr> <len>
    rb <addr> <len>                     wb <addr> <len> <crc32>                 unlock <token> | lock
    usb   ver   brk [on|off]   gdb      fault dabt|undef (recovery self-test)

- Every memory access is guarded: a bad address gives `ERR fault ...`, never a dead monitor.
- Writes go through `addr_write_allowed()`: flash window never; SPIBSC, RIIC, SCIF3, USB0, ports,
  CPG/WDT, RSPI and the image's own RAM only after `unlock <token>` (`token` prints it).
- Uploaded code runs in SYS mode on its own stack (top of RAM), `lr` = the monitor's return stub.
  It ends by returning (`=RET r0=..`), by a fault (`FAULT dabt in uploaded code: pc= DFAR= DFSR=`,
  then `=STOP`), or by a key press. `regs` shows the context afterwards.
- `rb`/`wb`: `=RB <len> <crc32>` + raw bytes + `=OK`; `wb` answers `=WB go`, takes the raw bytes,
  answers `=OK <crc32>` or `=ERR ...`. Send the command line with CR only.

## GDB

    arm-none-eabi-gdb -ex "set confirm off" -ex "target extended-remote /dev/ttyACM0" program.elf
    (or: tools/gdbtool/svc705.py gdb program.elf      - also finds gdb-multiarch)

The stub starts on the first `$` (no command needed) and returns to the text console on `detach`,
`kill` or Ctrl-D. Link the program into user RAM 0x20100000-0x209EFFFF; `load`, `break`, `continue`,
`stepi`/`next`/`finish`, `info registers`, `x`, `set var`, `set $pc = ...`, Ctrl-C, and
`monitor <console command>` work. gdb single-steps ARMv7-A by itself (temporary breakpoints + `c`);
the stub's own `s` (ARM + Thumb-2 successor decoder, `step.c`) serves other clients.

Stop replies: `T05` breakpoint / step / return into the monitor, `T04` undefined instruction, `T0b`
data or prefetch abort (`monitor regs` prints DFAR/DFSR/IFAR/IFSR, the log has the same line),
`T02` break-in. Errors: `E0e` bad address, `E0d` refused by the write policy.

Limits: software breakpoints only (RAM; flash code cannot be stepped), one thread, the debuggee has
IRQ open only for the break-in and FIQ masked, no watchpoints, registers are r0-r15 + cpsr.

Linux PC: driver `cdc_acm` (in every distribution kernel), user in group `dialout`
(`sudo usermod -aG dialout $USER`, log in again). Install `tools/gdbtool/99-open705.rules` so
ModemManager does not probe the port with AT commands.

## Sizes (arm-none-eabi-gcc -Os)

| Object | text | data | bss |
|---|---|---|---|
| usb/usb0.o | 6.6 KiB | 11 B | 6.2 KiB (RX ring 2 KiB, TX ring 4 KiB) |
| mon/mon.o | 10.7 KiB | 8 B | 1.1 KiB |
| mon/gdb.o | 5.3 KiB | 4 B | 5.8 KiB (2 x 2 KiB packet buffers, 1 KiB memory buffer) |
| mon/step.o | 2.6 KiB | 0 | 0 |

## First boot on hardware: what `\SVC\LOG.TXT` shows

Each line is written and synced before the next step, so the last `usb:` line tells where it stopped.

| Log line | Meaning if it is the last one / if the value is off |
|---|---|
| `usb: UPWS(P7_13)=1 -> USB3R3V on; P7 .. PM7 .. PMC7 ..` | P7 must have bit 13 set, PM7 bit 13 clear |
| `usb: STBCR7 xx -> yy` | yy must have bit 1 clear; a fault right after = module clock not running |
| `usb: SYSCFG0 .. SUSPMODE .. INTSTS0 .. before init` | state left by the boot stage (expected 0000 0000) |
| `usb: controller on: SYSCFG0 0003 SUSPMODE 4000 ...` | anything else: PLL/clock (X701/UCKSEL) problem -> `con: init FAILED (-2)` |
| `usb: VBUS0 present: host has powered hub port 2` | missing: PC not connected, hub not enumerated, or the VBUS0 path |
| `usb: no VBUS0 after 4 s (...) - forcing D+ pull-up` | fallback taken; INTSTS0/SYSSTS0 printed for diagnosis |
| `usb: D+ pull-up on (SYSCFG0 0013)` | device is now visible to the PC |
| `usb: bus reset #n, RHST 2 (full speed)` | missing after pull-up: D+/D- path hub <-> CPU |
| `usb: SETUP 80 06 val 0100 ...` (first 40 requests) | enumeration traffic; `-> STALL` only for the qualifier (0600) |
| `usb: SET_CONFIGURATION 1 -> configured, CDC pipes up` | `/dev/ttyACM0` exists now |
| `usb: DTR=1 (host opened the port)` | a program opened the port |

On the PC, `dmesg` shows the hub (`0451:2046`) first, then `1209:0705` and `cdc_acm ... ttyACM0`.

## Not verifiable without hardware

- that the controller comes up from the boot stage's state with this sequence (PLL lock time, UCKSEL = 0);
- VBUS0 timing/polarity in practice (the schematic reading above), and the 4 s fallback;
- status flags being latched with the reduced INTENB0 set (stock enables more sources; ours are a subset);
- FIFO byte-lane behaviour for 1/2/3-byte tails (copied from stock, modelled as "access width = bytes");
- single-buffer 64-byte pipe configuration (differs from the stock CNTMD setup);
- the GIC break-in path (IRQ delivery, EOI) - if it misbehaves, `brk off`;
- data aborts for unmapped addresses being synchronous on the real bus (guarded probes rely on it);
- interaction with ModemManager / Windows (usbser needs no driver on Windows 10+, untested).
