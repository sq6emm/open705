# Sub-CPU bootloader (IC901, STM32L051R8H6): ICOM's boot block, our replacement, and how to get from one to the other

Status 2026-12-13: **design + implementation + emulator tests only.** Nothing here has run on a radio, nothing
was flashed anywhere real, the live emulator :8099 was not used. Owner decision this follows: ICOM's boot block
in 0x08000000..0x08001FFF stays only temporarily; the target is our own sub-CPU bootloader.

Files:

| Path | What |
|---|---|
| `subcpu/subbl/start.S`, `core.c`, `upd.c`, `ram.c`, `bl.ld`, `bl_A.ld`, `bl_B.ld` | the bootloader ("subbl"), 8 KiB boot region; reset core in slot A or B |
| `subcpu/subbl/bbw/` | boot-region writer (BBW): an application image that carries out a replacement on the sub-CPU |
| `subcpu/tools/mkbl.py` | finishes the bootloader image (fixed-address checks, boot path mask, descriptor CRC) |
| `subcpu/tools/mkbbw.py` | reference job builder (BBW code + job for old region -> new region) |
| `subcpu/subprog/subbl_job.c/.h` | the same job builder in C for the main CPU (byte-identical to mkbbw.py, tested) |
| `subcpu/emu/test_subbl.py` | emulator tests (STM32L051 model `emu/stm32l0.py`, main-CPU model `emu/rza1.py`) |
| `subcpu/out/open705_subbl_A.bin`, `open705_subbl_B.bin`, `open705_subbbw.bin` | build outputs (`subcpu/dk.sh build make subbl`) |

Evidence used: ICOM's boot block disassembly `subcpu/ref/sub_stock.dis` (from the SWD dump of a real radio,
a local dump of the stock sub-CPU flash (not published), mounted as `/in/sub_stock.bin`), ICOM's RAM stub
`subcpu/ref/aux1.dis` (from 705E140.dat), the decompiled main-CPU updater FUN_2006b78c
(local RE notes, not published), register traces of the real boot block in
the model (`stm32l0.py` `trace_io`), and the service manual (`tools/smview.sh`, PDF page 86). ICOM's code was
only run inside the emulator as a reference; none of it is in the bootloader (test `Static.test_no_icom_content_besides_the_interface_words`).

---

## 1. What ICOM's boot block does

Layout of the 8 KiB (code ends at 0x08000F54; the rest is zero but for 0x08001FFC):

| Address | Content |
|---|---|
| 0x08000000 | vector table: SP 0x20002000, reset 0x08000E71, every other exception n (2..47) -> 0x08002001 + 10*(n-2) (into the application's exception slots). 0x000000C0..0x000000FF zero |
| 0x08000100 | `cmp(a, b, n)` -> 0 equal / 1 differ (also called by ICOM's application, 0x080049D2) |
| 0x08000140 / 0x080001CE | link: receive one byte / send one byte (SPI1 slave + SCTRG/SCACK/SCRXD/SCTXD handshake) |
| 0x08000286 | `for (;;)` - where every refusal and timeout of the updater ends (only SCRES gets it out) |
| 0x0800034C | updater "wait" byte parser (FC frames, magic window) |
| 0x08000494 | key check: 0x63 always; else the key that belongs to the text at `*(0x08001FFC)` (0x08000F04 "CTCSS AGC" -> 0x1E; "P-SCAN ON" -> 0x63, "MSK TRAIN" -> 0x28) |
| 0x080004F8 / 0x08000562 | version text -> value (4 bits per character; '-', '.', 'A', 'J', 'E' = 0; anything else -> whole value 0) / "new >= installed" with installed = `*(0x0800FFF4)` |
| 0x0800059C | decipher: `p = (prev + ctr) ^ c; prev = p; ctr++` |
| 0x080005B6 | handshake + stub upload + application erase |
| 0x080007BC | updater entry (also called by ICOM's application on FB A2, 0x080041AA, and by ours, `subfw/startup.S boot_updater`) |
| 0x08000844 | clear RAM 0x20000000..0x20001BFF (bytes) |
| 0x08000858 | application valid? `*(0x0800FFFC) != 0` and the 8 bytes there == "Icom Inc" (0x08000F4C) |
| 0x080008B4 | boot main: clear RAM; valid -> `bl 0x0800220C`; else GPIO set-up 0x080008F0, TIM2 0x08000A58, updater 0x080007BC |
| 0x080008D4 | read SPI1 DR + SR (called by ICOM's application 0x08004058 / 0x080040A2) |
| 0x080008F0 | board GPIO set-up (called by ICOM's application 0x08002244) |
| 0x08000A58 | TIM2 PWM for the backlight, ends with `cpsie i` (called by ICOM's application 0x0800235C) |
| 0x08000B58..0x08000D27 | flash routines copied to RAM 0x20000608: table {0x20000777 = erase 0x08000000..0x08001FFF, 0x2000076B = erase 0x08002000..0x0800FFFF}, each erasing 128-byte pages from the top down, skipping blank pages (0x08000C68) |
| 0x08000D28 / 0x08000D96 | CMSIS SystemInit / clock set-up |
| 0x08000E70 | reset handler (ST start-up: MSP, system-memory remap check, SystemInit, `__main` 0x08000F41) |
| 0x08000EF8 | "0.00-000" (ICOM's application 1.20 points `*(0x0800FFF4)` here) |
| 0x08000F04 / 0x08000F10 / 0x08000F1C.. | "CTCSS AGC", "ICOM4075S", "P-SCAN ON", "CTCSS AGC", "MSK TRAIN" |
| 0x08000F4C | "Icom Inc" (every application points `*(0x0800FFFC)` here) |
| 0x08001FFC | 0x08000F04 (key text pointer) |

**Reset path** (register trace in the model): RCC MSI on, CFGR/CR/CRRCR masks of CMSIS SystemInit (no change from
reset), CFGR STOPWUCK = 1, CIER = 0, VTOR = 0x08000000, FLASH_ACR PRE_READ (bit 6; 0 wait states), APB2ENR SYSCFG,
APB1ENR PWR, PWR_CR VOS = range 1, ICSCR HSITRIM 16, HSI16 on, SW = HSI16 (it does not wait for HSIRDY), all
prescalers 1. Then RAM 0x20000000..0x20001BFF cleared, application check, `bl 0x0800220C` (thread mode, MSP near
0x20002000, interrupts enabled as after reset - ICOM's application does not mask them at its entry, ours starts
with `cpsid i`). The application entry is reached 2.7 ms after reset in the model.

**Vector table hand-over:** there is none. VTOR stays 0x08000000; the boot block's own table sends every exception
into the application's slot n at 0x08002000 + 10*(n-2). ICOM's application 1.20 never writes VTOR (its slots
dispatch through a table); ours (2.x) sets VTOR to its own table at its entry and keeps the slots only as
`b via_table`. The boot block itself runs with interrupts off.

**Update protocol** (main CPU side: FUN_2006b78c; sub side: addresses above). Bytes travel one per SCTRG
transaction (a transaction with more bytes ends in an SPI overrun and is ignored):

1. Main: `FB A2 A2 FE` (the application jumps to 0x080007BC), then "ICOM4075S" byte by byte every 3 ticks until 0x55.
   While waiting, the boot block acts on `FC 00 hi lo FE` (TIM2 CCR1 = level, >= 415 -> 416) and `FC 02 x FE`
   (bit 0 PA11 RX LED, bit 1 PA12 TX LED); escape FF + (b & 0x0F) as in the application protocol; magic bytes are
   matched in a 9-byte sliding window outside frames.
2. `00` -> `00`. Any byte s -> `~s` (s seeds the cipher; the main sends 0x55, answer AA).
3. key -> `AA`, or `FF` and the endless loop. Main derives the key from ITS image: text at `image[u16 at 0x1FFC]`.
4. "0.00-000" (plain) -> `AA`, or `FF` + endless loop if lower than the version text of the installed application
   (unless key 0x63). An erased application gives `*(0x0800FFF4)` = 0 -> reads the vector table at 0 -> value 0.
5. length hi, lo (no limit checked) -> both echoed.
6. stub bytes, enciphered `c = (prev + ctr) ^ p` with prev0 = s ^ key, ctr0 = 0x4B, stored from 0x20000008;
   cipher state left at 0x20000809 (prev) / 0x2000080A (ctr), key at 0x20000808.
7. Boot block copies the flash routines to 0x20000608, calls table[1] (erase the application, top page first),
   answers `AA` (or `FF` + loop), calls `*(0x20000008)`.
8. Stub frames (ICOM aux1): enciphered `FE FE cmd <payload, bytes >= FA escaped> FD`, answer FB ok / FA failed.
   0 = program 256 bytes at 0x08000000 + addr24 (word writes, no erase, no range check), 1 = 16-bit sum of all
   64 KiB, 8 = compare 256 bytes, F = PA15 low (no answer). Command 8 keeps a sticky "differs" flag; at the block
   0x1F00 it calls **table[0] = erase the boot block** and answers FA (aux1 0x200001E0..0x200001F4).
9. Main sequence: command 8 on the boot-region blocks until one is not FB; if one was not: command 0 on every
   non-empty boot-region block, then every non-empty application block; checksum; command F; SCRES pulse.
   So **ICOM's main firmware rewrites the boot block itself when it differs** - this is what the restore rule
   (section 4) builds on.

**CRC checks:** none in the boot block. The only integrity elements are the marker word 0x0800FFFC (written last
by every updater we know, erased first by the top-down erase), the 16-bit sum checked by the stub, and the
version text rule.

**Option bytes, RDP, WRP:** the boot block never touches them (no OPTKEYR keys 0xFBEAD9C8/0x24252627, no FLASH_OPTR,
FLASH_WRPROT, RCC_CSR, IWDG or EEPROM address among its literals; checked over all 0x2000 bytes). The radio whose
flash was dumped was readable over SWD, so it was at RDP level 0. WRP on any unit: unknown; ICOM's own aux1 erases
the boot block on a mismatch, which would fail under WRP, so ICOM does not seem to set it. The model reports
FLASH_OPTR 0x807000AA (RDP 0, nBOOT1 = 1, IWDG_SW = 1) and no WRP.

**What our application 2.11 relies on:** entry 0x0800220C reached by a call in thread mode; exception slots at
0x08002000 + 10*(n-2) (only until it sets VTOR); the clock state above (it switches to HSI16 again itself); marker
pointer 0x08000F4C -> "Icom Inc"; updater entry 0x080007BD with VTOR = 0x08000000, SP = 0x20002000, interrupts off,
TIM2 running; RAM 0x20001C00..0x20001C0B (keep words) and the RCC_CSR reset flags (SFTRSTF) surviving a system reset
through the boot region. **ICOM's application 1.20 relies on more**: VTOR = 0x08000000 forwarding (it never sets
VTOR), the functions at 0x08000100, 0x080008D4, 0x080008F0, 0x08000A58, 0x080007BC, and `*(0x0800FFF4)` = 0x08000EF8.

---

## 2. Our bootloader (subbl)

### 2.1 Layout (8 KiB, same footprint; the application region 0x08002000..0x0800FFFF is untouched)

| Address | Content | Page |
|---|---|---|
| 0x08000000..0x080000FF | **the same vector table words** (SP 0x20002000, reset 0x08000E71, n -> 0x08002001 + 10*(n-2)) | 0, 1 |
| 0x08000100 | veneer -> `abi_cmp` (ICOM 1.20 ABI) | 2 |
| 0x08000180.. | reset core, slot B (5 pages) | 3..7 |
| 0x080007BC | veneer -> updater entry from an application | 15 |
| 0x080008D4, 0x080008F0 | veneers -> `abi_spi_flush`, `abi_gpio_init` | 17 |
| 0x08000A58 | veneer -> `abi_tim2_init` | 20 |
| 0x08000A80.. | reset core, slot A (5 pages) | 21..25 |
| 0x08000E70 | `ldr r0, =core_reset; bx r0` (the rest of page 28 stays erased) | 28 = "X" |
| 0x08000EF8, 0x08000F04, 0x08000F4C | "0.00-000", "CTCSS AGC", "Icom Inc" (interface texts) | 29, 30 |
| 0x08000F80.. | updater, ABI functions, RAM-routine image (2.4 KiB used) | 31.. |
| 0x08001E00 | updater vector table (every exception: reset into the updater) | 60 |
| 0x08001FC0 | descriptor: "O7SB", version 1.00, slot, boot path page mask (64 bits), "subbl v1.00", CRC-32 | 63 |
| 0x08001FFC | 0x08000F04 | 63 |

The pages ICOM's boot block needs from reset to the application are 0, 1, 2, 16, 17, 26, 27, 28, 29, 30 (traced in
the model, `BootPath.test_icom_boot_block_reset_to_application_uses_exactly_the_known_pages`). The bootloader puts
nothing into them but veneers and the interface texts (mkbl.py refuses otherwise), and its own boot path is
{0, 1, 28} + its core slot (traced: `test_bootloader_reset_to_application_uses_exactly_its_mask`; each path
alone, every other page erased, starts the application: `test_each_boot_path_alone_starts_the_application`).
Slots A and B are disjoint so that one bootloader version can replace the other the same way (section 3).

### 2.2 Reset core (`core.c`, in the slot)

`cpsid i`; the clock state of section 1 (STOPWUCK, VTOR 0x08000000, PRE_READ, SYSCFG + PWR clocks, range 1, HSITRIM
16, HSI16 on and waited for, SW = HSI16 waited for); RAM 0x20000000..0x20001BFF zeroed (keep words and RCC_CSR
untouched); keep words "stay in the updater" (0x55504454 + complement at 0x20001C00, with SFTRSTF) -> updater with
the kept backlight level; else application check -> `MSP = 0x20002000; cpsie i; blx 0x0800220D` with VTOR =
0x08000000 and no NVIC line enabled (as ICOM's); a returning application resets into the updater. Same RCC/PWR/FLASH register values at the application entry as
ICOM's (`Boot.test_open_application_starts_with_the_clock_the_boot_block_leaves`).

**Application check** (CRC before the jump): `*(0x0800FFFC)` == 0x08000F4C (or a pointer into the application to
"Icom Inc"), and if `*(0x0800FFF0)` != 0, CRC-32 (zlib) of 0x08002000..0x0800FFEF == that word. open705 images carry
it (tools/mkimage.py); ICOM's 1.20 has 0 there and is accepted on the marker alone (its own rule). A half-written
marker never starts (all 2^8 subsets of 0x08000F4C's bits tested; ICOM's boot block would also start 0x00000F4C).
Cost: the nibble-table CRC takes 55 ms in the model (application entry 57.7 ms after reset instead of 2.7 ms);
on silicon about 1.5x (flash loads). The installer's `relink(3000)` and subprog's 2.5 s entry loop cover it.
A hardware-CRC path (CRC unit, REV_IN/REV_OUT) would cut this to a few ms but is not modelled; open item.
SHA-256 was not chosen: 4x the code in the 5-page core slot and no security gain (anyone can upload a stub with
key 0x63, as with ICOM's).

### 2.3 Updater (`upd.c`): ICOM's protocol, byte for byte

Exactly section 1 steps 1..7 as the main CPU sees them, including the RAM table at 0x20000608 (our own erase
routines, `ram.c`) and the cipher state at 0x20000808..0A, so **every existing main-CPU side works unchanged**:
open705 subprog with the open stub (installer, svc, diag, product firmware: `MainSideUnchanged`, the C module on
the emulated RZ/A1H), open705 subprog with ICOM's stub, and ICOM's own main firmware (section 4). Differences, all
on the safe side:

- no endless loop: a refusal (`FF`) or a 1.5 s gap goes back to waiting for "ICOM4075S" (no SCRES needed);
- stub length 4..0x600 bytes (ICOM's would let a longer stub overwrite its own RAM routines); refused with `FF`
  before anything is erased;
- PC6..PC8 (TXS/VTXS/UTXS) driven low at every entry; from reset the board pin set-up of ICOM's (same register
  values, `abi_gpio_init`) with every output low;
- the updater runs with its own vector table: a fault, or a stub that returns, resets into the updater (keep words);
- byte waits are bounded (50 ms SCTRG, 2 s for the main CPU to fetch an answer);
- IWDG is reloaded while waiting (no effect unless an application started it).

**Safe mode:** no valid application (marker / CRC) or the keep words -> the updater, which waits forever for the
main CPU. The application never runs from a half-written image.

**ABI for ICOM's application 1.20:** `abi_cmp`, `abi_spi_flush`, `abi_gpio_init` (same register writes as ICOM's
0x080008F0, from the trace), `abi_tim2_init` (same writes as 0x08000A58, ends with `cpsie i`) behind veneers at the
ICOM addresses. ICOM's application behind our bootloader shows the same identity, GPIO, TIM2 state and reports as
behind its own boot block (`Boot.test_icom_application_runs_behind_the_bootloader_like_behind_its_boot_block`).
That keeps a radio usable if someone installs only ICOM's application.

---

## 3. Replacing the boot region power-cut-safe

### 3.1 The hardware ways in (service manual p86, `tools/smview.sh`)

- **BOOT0** (IC901 ball B4) has only R913 100k to GND and CP901 pin 4. No main-CPU net reaches it (p86 crop
  x115..275 y295..465 pt and x140..200 y440..480 pt). The main CPU **cannot** select the ST ROM bootloader.
- **NRST** = SCRES from the main CPU (6/8 MAIN-CPU sheet connector), R938 10k pull-up to H3R3V (p86 crop
  x240..380 y560..660 pt). The main CPU can reset the sub-CPU at any time (SCRES, P10_7: already used by subprog).
- **CP901 "8PIN-JIGU"** (p86 crop x80..260 y215..300 pt): 1 VCC, 2 SUBTXD (PA2), 3 SUBRXD (PA3), 4 BOOT0, 5..8 GND.
  SUBTXD/SUBRXD have R910/R911 100k pull-ups. = USART2 + BOOT0: the factory jig for the ST ROM bootloader.
- **SWD**: SWDIO (PA13, ball A8, R912 100k pull-up) and SWCLK (PA14, ball A7) run into the bus on p86 and end there:
  no pad or connector in the schematic. The dump of this radio was read over SWD, so some access exists (open question).
- The sub-CPU is supplied from H3R3V, alive whenever battery or DC is present; "power cut" for it = battery and DC
  both gone, or a brown-out. An SCRES pulse in the middle of a flash operation is equivalent.
- The ROM bootloader entered by software (jump to system memory) would listen on USART1 (PA9/PA10 = FP_TXD/FP_STB to
  the FPGA), USART2 (CP901), SPI1 on PA4..PA7 (analog inputs) and SPI2 (PB12..PB15 = IMS lines) - none reaches the
  main CPU (interface list from AN2606 from memory: verify). So the ROM bootloader is a **recovery path with a
  cable on CP901**, not an update path.

### 3.2 Why a two-stage job, and the one page that matters

The reset vector (page 0) is the same word in ICOM's region and ours, so pages 0 and 1 are never written. Reset
always lands at 0x08000E70 in page 28 ("X"). A boot path = the pages a region needs from reset to a valid
application: ICOM {0,1,2,16,17,26..30}, subbl-A {0,1,21..25,28}, subbl-B {0,1,3..7,28}. Any two of them share only
pages 0, 1 and X. The job is done by **BBW, an ordinary application** (it is started by whichever region boots),
installed through the updater in place with a job built by the main CPU (`subbl_job_build` / mkbbw.py): the new
region N (8 KiB), the boot path masks of O and N, and the CRC-32 of each of O's 64 pages. At every start BBW:

1. checks its own CRC-32 and the job (else: stop);
2. if page X is not yet N's: checks that O's boot path pages are still O's (page CRCs; else stop);
   **phase 1**: every page outside O's boot path (and not 0, 1, X) := N - O still boots BBW at every reset;
   checks that N's boot path pages (but X) are N's now (else stop);
   **phase 2**: X := N (erase, then only its non-zero words);
3. **phase 3**: every other page := N - N boots BBW now;
4. end (after phase 3, or after a "stop" in the checks before any page is written): erase BBW's last page
   (marker + CRC) and reset: the region in place finds no application and waits in its updater. The main CPU then
   installs the real application through it.

Erased flash reads 0 and every page is checked after writing (3 attempts). A page that still does not take once
writing has begun does **not** retire BBW (the updater pages of O or N may be half-written by then and only BBW
can finish them): BBW resets and runs again; a flash that fails for good keeps it in that loop = programmer
(found by the independent review, fixed before the final test run). BBW never talks to the link and
leaves the pins in reset state (transmit gates are inputs, pulled down on the board).

**Brick window:** only the phase-2 operations on page X. Measured in the model (each flash operation recorded,
power cut after each, then a cold start, `test_power_cut_after_every_sampled_flash_operation`):

| Job | Flash operations (whole job) | Cut points tested, all recovered | Window (states that do not boot) | Silicon estimate (3.2 ms per erase / word program, data sheet value from memory) |
|---|---|---|---|---|
| ICOM -> subbl-A | 859 | 117 | 2 (after erasing X, after its first word; X = erase + 2 words) | about 10 ms |
| subbl-A -> ICOM | 953 | 122 | 32 (X = erase + 32 words of ICOM's page 28) | about 105 ms (about 10 ms with half-page programming) |
| subbl-A -> subbl-B | 192 | 29 | 2 | about 10 ms |

Cut points: every erase, the first and last word of every page, 3 % of the other words, the three operations
before and after the switch page, the BBW retire step. After each, a cold start (the model's power-on reset) must
end with the complete new region, BBW retired and the updater answering; then the application goes in through the
new region with the unchanged subprog (`test_then_the_application_goes_in_through_the_new_region`). A reset storm
(SCRES every 20..150 ms through the whole job, never inside the switch page) also completes. Every state inside the
window was checked to be really dead (no updater, no application), so the table is not optimistic.

There is no zero-window variant: rewriting X (or page 0) is unavoidable, and the erased state of X sends the CPU
through erased words (`movs r0, r0`) into page 29, which belongs to the old path only while X is old. The window
is kept to the minimum by doing everything else first and by N's X holding 3 words.

**Main-CPU rules for the job** (from `subbl_job.h`): build the job from reference images whose CRC-32 matches the
read-back region (subprog with the open stub reads it back before it writes anything); install it with subprog
(open stub, `boot_ref` = old region); then **no SCRES while waiting** - poll with `SUBPROG_F_NO_RETRY` until the
updater answers (BBW needs well under a second in the model, up to ~7 s on silicon when all 62 pages are written word
by word); read back the boot region (open stub command 09) and compare with N's CRC; install the application.

### 3.3 Programmer for recovery

Needed only if the window is hit (power gone during ~10 ms) or a new region fails at reset on silicon although it
passed the model. Then:

- **ST ROM bootloader via CP901** (preferred, no soldering on the BGA): BOOT0 (pin 4) to VCC (pin 1) through ~1 k,
  a **3.3 V USB-UART** on pins 2/3/5 (SUBTXD = PA2 = sub TX, SUBRXD = PA3), reset by SCRES (from the main CPU's
  firmware, which keeps running) or by removing battery + DC; then `stm32flash` / STM32CubeProgrammer, write the
  8 KiB region (ours from the package, or ICOM's = aux2[0..0x1FFF] of 705E140.dat). A CH341A *SPI flash programmer*
  is the wrong tool (no STM32 bootloader protocol, many boards drive 5 V); a CH340/CP2102/FT232 adapter at 3.3 V is right.
- **SWD** (ST-Link or any CMSIS-DAP) on PA13/PA14 if the place used for the dump is known.

---

## 4. Restore rule: an original ICOM .dat must still bring the whole radio back

Two mechanisms, both implemented; use both:

**A. The bootloader speaks ICOM's protocol including the RAM table** (implemented, `IcomRestore`): when ICOM's main
firmware re-flashes the sub-CPU (its first start after a restore, because the sub does not report 1.20), it uploads
its own stub through our updater; the stub's command 8 finds the boot region different, calls table[0] = our
`ram_erase_boot`, the main CPU programs ICOM's boot block from block 0 and ICOM's application, checksum, SCRES:
flash = ICOM's dump byte for byte, ICOM's application runs (`test_icom_firmware_restores_boot_block_and_application_over_the_bootloader`,
from slot A and slot B, also from an empty application). Trade-off: this is ICOM's sequence, with ICOM's brick
window - the whole boot region is erased (top page first) and then written block by block: measured 1009 flash
operations without a working boot region (from the erase of page 0x1780, our updater, to ICOM's last code word
0x0F44; `test_brick_window_of_icom_restore_over_the_bootloader`), i.e. about 3 s of flash time plus the transfer of
16 blocks on silicon. It needs no open705 code at all.

**B. Our restore tool puts ICOM's boot block back first** with BBW (`OpenToIcom`, window ~33 operations,
~0.1 s), from aux2[0..0x1FFF] of the user's .dat (no ICOM bytes in any package; `subbl_job_build` recognises ICOM's
region by CRC 0x0F92C1C0), then ICOM's application (ICOM's stub or ours). When ICOM's main firmware starts later,
command 8 finds an equal boot block and it writes only the application, as on a stock radio
(`test_model_on_a_stock_boot_block_writes_only_the_application`).

Recommendation: the open705 "back to stock" path does B (short window, verified), and A stays as the safety net
for a radio that gets an ICOM .dat by any other route. Running ICOM's stub/firmware here is the owner's own choice
to return to stock (restore rule), not open705 code using ICOM code.

---

## 5. Exact radio procedure for later (owner present, programmer at hand)

Preconditions: DC supply **and** a charged battery; the radio on the bench with CP901 reachable and a 3.3 V USB-UART
+ BOOT0 jumper prepared (or SWD); `\DIAG\SUB.DAT` (705E140.dat) on the card; the same build first on :8099 (after a
state backup) - **missing pieces marked TODO must exist first**.

1. `subflash check`: identity, boot region CRC must be 0f92c1c0 (ICOM) - anything else: stop.
2. TODO: `subflash dump` - read the whole 64 KiB back (open stub command 09) to `\DIAG\SUBFLASH.BIN`.
3. TODO (open stub v2): read the option bytes (0x1FF80000) - RDP level 0 and no WRP on 0x08000000..0x08001FFF;
   otherwise stop (BBW would stop safely in phase 1 under WRP, but better to know first).
4. TODO: `subflash bootloader REPLACE-SUB-BOOT-REGION`: subprog installs BBW + job ICOM -> subbl-A (open stub,
   boot_ref = aux2[0..0x1FFF]); then **no SCRES**, poll the updater with NO_RETRY for up to 60 s; read back the
   region: CRC = open705_subbl_A.bin's (printed by the build: `c7d86216` for this build).
5. `subflash diag REPLACE-SUB-FIRMWARE` (app 2.11 through the new updater, unchanged code path); identity
   O705D1211D01; `run all`.
6. Checks on the radio: SCRES reset -> application; `FB A2` -> updater answers 55; power off/on; battery-only start.
7. Later, separately: rehearsal of the way back (BBW subbl-A -> ICOM, then ICOM's application), then this
   procedure again.

If step 4 is interrupted: just start it again (BBW resumes); only if the radio cut out inside the switch page and
the sub-CPU is dead (no identity, no 55 after SCRES): CP901 recovery (section 3.3) with open705_subbl_A.bin or ICOM's region.

---

## 6. Risks

| Risk | Mitigation / state |
|---|---|
| Power cut during the switch page (phase 2) | ~10 ms (ICOM -> ours) / ~105 ms (back); DC + battery; nothing else in that window; CP901 recovery |
| A model-only bug in the bootloader's reset core | traced boot path, ICOM's register values reproduced, both applications run; still: first start on silicon with the programmer at hand |
| SCRES from main-CPU code during a job | job rule: no SCRES while waiting (subprog NO_RETRY); installer/svc/product code paths must follow it |
| Flash timings / erase behaviour of the real part differ from the model | page verify after every write; BBW stops before the switch if any phase-1 page fails |
| WRP / RDP set on some unit | boot block never sets them; BBW stops in phase 1 under WRP; read option bytes first (TODO) |
| Interrupted erase leaves garbage instead of zeros | not modelled (the model's erase is atomic); for pages off the active path harmless (rewritten on resume); inside X = the window |
| Application start 55 ms later (CRC) | callers retry for seconds; hardware CRC as an option |
| ICOM's restore over our bootloader (mechanism A) has ICOM's long window | prefer mechanism B for planned restores |
| Different boot block on other units (CRC not 0f92c1c0) | job builder refuses unknown regions |
| Main-side code that assumes ICOM's boot block | `subflash icom` (ICOM stub) computes the 64 KiB checksum with `boot_ref` = aux2[0..0x1FFF]: with our bootloader installed it must pass the bootloader image instead, else a false E_CHECKSUM after a complete write; diag's "DIFFERS from the boot block in the .dat" line becomes the normal case (TODO with the main-side tools) |

## 7. Open questions for the owner

1. Where was SWD connected for the dump (PA13/PA14 have no pad in the schematic)? Is CP901 reachable without
   removing the board?
2. Programmer of choice for the first silicon run: 3.3 V USB-UART on CP901 (+ BOOT0 jumper) or ST-Link on SWD?
3. Slot A first (pages 21..25), slot B for the next bootloader version - agreed?
4. Restore: mechanism B by default + A as safety net - agreed? Should the open705 restore tool refuse to run ICOM's
   application behind our bootloader (it works, `abi_*`), or allow it?
5. Accept the ~55 ms (model) longer start with the CRC check, or add the hardware-CRC path?
6. Is it acceptable that the job (step 4) needs the TODO tools first (`subflash dump`, option-byte read in the open
   stub, `subflash bootloader`)? They are main-CPU side only; the sub-CPU side is complete.

## 8. Tests (`subcpu/emu/test_subbl.py`, 54 tests; `subcpu/run_tests.sh test_subbl`)

| Class | What |
|---|---|
| Static (6) | vector pages = ICOM's words; interface texts at ICOM's addresses; no other ICOM content; ICOM region CRC known; boot paths disjoint but 0/1/28; job-builder refusals |
| BootPath (3) | traced pages reset -> application for ICOM's block and both slots; each path alone starts the application |
| Boot (6) | clock registers at the application entry equal ICOM's; ICOM 1.20 behind subbl = behind its own block; empty / wrong-CRC application -> updater; half-written marker never starts; start time |
| Updater (8) | A2 from both applications, FC frames while waiting, wrong key without a hang, version rule + master key, stub length limit, fault -> updater, RAM table for the stub |
| MainSideUnchanged (3) | C subprog on the emulated RZ/A1H: open stub install, application replaced through A2, ICOM stub installs ICOM's application |
| MainSideJobBuilder (2) | `subbl_job.c` = `mkbbw.py` byte for byte in 5 directions; refusals |
| JobRefusals (2) | BBW with a job for another region / a damaged image writes nothing and retires |
| IcomRestore (4) | ICOM main-firmware model (FUN_2006b78c) + ICOM's stub: stock block untouched; over subbl A and B and over an empty application -> ICOM's dump byte for byte; ICOM's brick window measured |
| IcomToOpen / OpenToIcom / OpenAToOpenB (6 each) | job completes, only region + BBW's last page written, switch page written once, power cut after each sampled operation, SCRES storm, application installed through the new region |

Run in Docker only (`subcpu/dk.sh`, image svc705-tools:1). The replacement classes take 3..5 minutes each.
Not added to the top-level `test_all.sh` (shared with other work); `subcpu/run_tests.sh` runs it.
