# digi - memory plan for firmware-main (proposal for the owner of `main/diag/`; nothing in `main/diag/` was edited)

Written 2026-12-07 by reading `main/diag/`, `main/bootloader/core/`, `main/bootloader/start/`, `main/probes/common/`, `docs/` (read only). Marks: **[V file:line]** =
read in that source; **[M]** = measured here (how is stated); **[A]** = assumption. Paths are relative to
the repository root. Refresh the numbers with `out/digi/host*/test_mem` (it prints the table and fails when the
total no longer fits the reservation).

## 1. What the library needs

One region; only the ACTIVE decoder occupies memory (`include/digi_mem.h`, `src/core/digi_mem.c`, `test/test_mem.c`):

```
region = | fixed block | stream slot (optional) | arena slot .................... |
           fe, iq16,     ONE small always-on      ONE period decoder at a time
           wf, queue,    decoder beside the       (FT8, FT4, WSPR, JT4, PI4, Q65)
           pdec struct   period decoder
```

| Part | Bytes today | Macro (the number to refresh) | Source of the figure |
|---|---|---|---|
| FT8 arena, min / rec | 608 K / 848 K | `DIGI_FT8_ARENA_MIN` / `_REC` | `include/digi.h` |
| FT4 | 533 K / 637 K | `DIGI_FT4_ARENA_MIN` / `_REC` | `include/digi.h` |
| WSPR | 448 K | `DIGI_WSPR_ARENA_MIN` (= `_REC`) | `include/digi.h` |
| JT4 | 992 K | `DIGI_JT4_ARENA_MIN` (= `_REC`) | `include/digi.h` |
| PI4 | 592 K | `DIGI_PI4_ARENA_MIN` (= `_REC`) | `include/digi.h` |
| Q65 15 / 30 / 60 s, min | 482 K / 705 K / 1111 K | `DIGI_Q65_ARENA_MIN_P(period_s)`, largest: `DIGI_Q65_ARENA_MIN` | `include/digi.h` (agent q65; the macro form changed twice today: `digi_mem.h` accepts both forms; 30 s raised from 704 K on 2026-12-08: the result struct grew, need 704.02 K; 15 s raised from 481 K on 2026-12-08: the 32-entry callsign table, 0.5 K of mode state, need 481.1 K) |
| Q65 15 / 30 / 60 s, rec | 714 K / 1161 K / 1111 K | `DIGI_Q65_ARENA_REC_P(period_s)`, largest: `DIGI_Q65_ARENA_REC` | same |
| **largest arena** | **1161 K** (Q65 30 s, two slots) | `DIGI_ARENA_MAX_BYTES` | `digi_mem.h`: max over the lines above, preprocessor arithmetic |
| largest minimum | 1111 K (Q65 60 s) | `DIGI_ARENA_MAX_MIN_BYTES` | `digi_mem.h` |
| CW: `digi_cw_t` + arena | 24 K budget (`sizeof` 15 904 on the host today) + 27 736 = 52 312 | `DIGI_MEM_CW_BYTES` = `DIGI_MEM_CW_T_BYTES` + `DIGI_CW_ARENA_BYTES` | `digi_cw.h`; sizeof checked by `_Static_assert` |
| DCF77 state | 80 K | `DIGI_DCF77_BYTES` | `digi_lftime.h` |
| e-CzasPL state | 20 K | `DIGI_ECZAS_BYTES` | `digi_lftime.h` |
| **stream slot** | **80 K** | `DIGI_STREAM_MAX_BYTES` | max of the three |
| fixed block: `digi_fe_t` 6104, `digi_iq16_t` 56, `digi_wf_t` 6200, `digi_queue_t` 2316, `digi_pdec_t` 288 | 14 968 used, **24 K budget** | `DIGI_MEM_FIXED_BYTES` (>= `sizeof(digi_mem_fixed_t)`, `_Static_assert`) | [M] `test_mem` output, x86-64 host; the ARM structs are smaller (4-byte pointers) |

**Total = `DIGI_MEM_TOTAL_BYTES` = `DIGI_MEM_FIXED_BYTES + DIGI_STREAM_MAX_BYTES + DIGI_ARENA_MAX_BYTES`
= 24 K + 80 K + 1161 K = 1 295 360 bytes = 1265 KiB** (one period decoder + one of CW / DCF77 / e-CzasPL beside it).
Without the second decoder: `DIGI_MEM_TOTAL_NOSTREAM_BYTES` = 1185 KiB. **Reservation asked for: 2 MiB** (section 3):
735 KiB of margin for decoders that grow; `test_mem` checks `DIGI_MEM_TOTAL_BYTES <= 2 MiB`.

Not in the region: the library's own `.bss` + `.data` (9 564 + 412 bytes for all modes, `out/digi/arm_vfp_integ/size.txt`
[M]), the caller's stack (`digi_wf_step` has 3.1 KB of locals, `digi_fe_init32` 1 KB: read from the sources, `digi_wf.c:41`, `digi_fe.c:261`; the decodes run on their own 32 KiB stack
inside the arena, `DIGI_STACK_BYTES`), and the firmware's receive buffers for the IQ stream (two DMA sets of 50 ms =
2 x 4800 words x 4 bytes = 38.4 KB if the pattern of the audio driver is copied, `main/diag/m_audio.c:31` [V]).

Options for the second, always-on decoder (the stream slot):

| Option | Region | Use case | Remark |
|---|---|---|---|
| A (proposed) | 1265 K: stream slot 80 K | DCF77 or e-CzasPL keeps the clock disciplined, or CW runs, WHILE a period decoder works | needs a second receiver path for LF time: the radio has one receiver, so DCF77 beside FT8 is only real with a second IQ source [A]; CW beside FT8 on the same audio is real |
| B | 1185 K: no stream slot | one decoder of any kind at a time | `digi_mem_init(.., 0)`: CW / LF time then take the large slot |
| C | 1265 K, two stream decoders | CW in the stream slot + DCF77 in the large slot, no period decoder | allowed by `digi_mem_acquire` (tested) |

`digi_mem_t` rules (tested, 65 checks): a second period decoder is refused until the first is released; the same mode
twice is refused; a stream decoder gets the small slot, else the free large slot; a region too small for a mode
refuses that mode only; the memory is not cleared (each `digi_*_init` initialises what it uses).

## 2. RAM of the radio and who uses it today

- **10 MiB on-chip RAM at 0x20000000-0x209FFFFF, no external RAM.** RZ/A1H R7S721001 [V `docs/HW_INVENTORY.md:36`:
  "10 MiB on-chip: 0x20000000 128 KiB retention + 0x20020000; no external RAM"; `docs/BOARD_PHOTOS.md:46`: IC701
  R7S721001VC]; `main/bootloader/core/hw.h:71-74` RAM_BASE 0x20000000, RAM_END 0x20A00000, USER_END 0x209F0000 [V]; the stock loader maps
  exactly ten 1 MiB sections of RAM, cached: `main/bootloader/start/stage.c:78` `sections(0x20000000u, 10, 0x00085C06u)` [V]. No SDRAM
  controller (BSC) set-up exists in `main/bootloader/start/`, `main/bootloader/core/` or `main/diag/` (grep for SDRAM / 0x08000000 / 0x0C000000: none) [V].
- **firmware-main runs with the MMU and the D-cache OFF**: `main/diag/start.S:41-44` clears SCTLR.M and .C, only the I-cache
  and branch prediction are switched on (`start.S:68-70`); the bootloader switches its own MMU + caches off before the
  hand-over (`main/bootloader/start/stage.c:296-297`) [V]. On ARMv7-A without the MMU every data access is uncached. **The decoders need
  cached data memory** [A: not measured - Unicorn counts instructions, not cycles; the project's 192 MIPS figure
  assumes 2 cycles per instruction, which uncached FFT / LDPC data will not reach]. See section 4.

Map of `main/diag/link.ld:4-12` [V] and every user of fixed addresses found (grep over `main/diag/`, `main/bootloader/core/`, `main/probes/common/`):

| Range | Size | Owner | Evidence |
|---|---|---|---|
| 0x20000000-0x20004FFF | 20 K | bootloader's reserved area: stock page table 0x20000000 (16 K), service block 0x20004000 | `link.ld:4`, `main/bootloader/start/stage.c:70,81`, `main/bootloader/core/svc.h:167`, `main/drivers/bootconf.c:3-6` |
| 0x20005000-0x200FFFFF | 1004 K | free; RAM test region 0; the service image when started by `go` | `link.ld:5`, `main/diag/t_core.c:23` |
| 0x20100000-0x202FFFFF | 2 M | IMAGE (text + rodata + data: 0x88C3C used) | `link.ld:16`; `build/diag/diag.sym`: `__image_end` 0x20188C3C |
| 0x20300000-0x204FFFFF | 2 M | BSS (0x15BF18 = 1.36 M used, 0.64 M free) | `link.ld:17`; `diag.sym`: `__bss_end` 0x2045BF18 |
| 0x20500000-0x205FFFFF | 1 M | audio play store (`audio play / tone`, `tx wav`) | `main/diag/m_audio.h:30-31`, `m_audio_cmd.c:10`, `m_txmod.c:36` |
| 0x20600000-0x208DFFFF | 2.9 M | audio capture store (`audio rec`, audio test) | `main/diag/m_audio.h:32-33`, `m_audio_cmd.c:11,53,190,267` |
| 0x20600000-0x207FFFFF, 0x20800000-0x2087FFFF | 2 M + 512 K | `ic553 backup / extract`: image, and the bit-reversed copy of region 3 (0x80000 bytes) | `main/diag/m_boot.c:31-33,44-49,168,199,210` |
| \_\_bss_end (page) - 0x208FFFFF | 4.6 M | RAM test region 1 (destroys the content) | `main/diag/t_core.c:23-26` |
| 0x20900000-0x2093FFFF | 255 K | LCD frame buffer, read by the display controller | `main/probes/common/lcd.h:20`, `link.ld:9` |
| 0x20940000-0x209DFFFF | 640 K | free; RAM test region 2 | `link.ld:10`, `t_core.c:23` |
| 0x209E0000-0x209EFFFF | 64 K | no-init area; breadcrumb at 0x209EFFE0 | `link.ld:11`, `main/diag/fw.c:30` |
| 0x209F0000-0x209FFFFF | 64 K | stacks: SVC 44 K (top 0x209FB000), SYS / ABT / UND / IRQ / FIQ 4 K each | `link.ld:30-35` |

`main/diag/m_shot.c:20-21` only reads frame buffers inside RAM; no other fixed RAM address is used [V grep `0x20[5-9]`].

## 3. Proposal: **0x20700000-0x208FFFFF, 2 MiB** (two whole 1 MiB sections), shared by rule

Neighbours: below 0x20700000 the audio stores (0x20500000 play, 0x20600000 capture) stay; above 0x20900000 the LCD
frame buffer. Nothing is linked there (`link.ld` has only IMG and BSS); the range is "free" in `link.ld:8` but three
users take it for the duration of a command. None of them runs while decoding runs if the digi module follows the
convention the time-signal module already has ("any console line but `lftime ...` ends its decoding",
`main/diag/main.c:156`, `m_lftime.c:546` [V]) - so the collisions are settled by rule, with these changes in `main/diag/`:

1. `main/diag/link.ld` after line 35: `__digi_arena = 0x20700000; __digi_arena_end = 0x20900000;` and the comment line 8
   split into `0x20500000-0x206FFFFF free (audio stores)` / `0x20700000-0x208FFFFF digi arena (while decoding)`.
2. `main/diag/m_audio.h:33`: `AUDIO_CAP_MAX` ends at 0x208E0000 today. Either end it at 0x20700000 (capture time falls from
   188 s to 65 s at 8 kS/s mono, from 15.7 s to 5.4 s at 48 kS/s stereo), or keep it and refuse `audio rec` while a
   decoder holds the arena. The audio tests play 0.2 / 0.5 s (`m_audio_cmd.c:249`): their capture fits below 0x20700000.
3. `main/diag/m_boot.c:31-33`: `IMG_BASE` 0x20600000, 2 MiB, plus the output buffer `IMG_BASE + IMG_SIZE` = 0x20800000
   (`m_boot.c:199`; 512 K used: region 3, `m_boot.c:48`): both overlap the arena. `ic553 backup / extract` must end
   decoding first (the before-command hook does that); the decoder is initialised again afterwards. No source change
   is needed for the addresses themselves.
4. `main/diag/t_core.c:23`: RAM test region 1 covers the arena: `run ram` / `run all` / RE-RUN ALL must stop decoding first
   (as `main.c:226` does for lftime with `m_lftime_abort()`), and no decoder state survives the test.
5. The arena must be in cached memory: section 4.

Alternative, if the owner prefers the linker to own it: a NOLOAD output section after `.bss` in the BSS region,
`.digi_arena (NOLOAD) : { . = ALIGN(8); __digi_arena = .; . += 0x140000; __digi_arena_end = .; } > BSS` - not inside
`__bss_start..__bss_end`, so the start-up loop (`start.S:58-63`) does not clear 1.25 MiB at every boot. It does NOT
fit today: BSS has 0.64 MiB free (`__bss_end` 0x2045BF18). It needs `BSS` extended to `LENGTH = 0x300000`
(0x20300000-0x205FFFFF) and the audio play store (`m_audio.h:30`) moved, e.g. to 0x20600000 with the capture store
behind it; the RAM test then skips it by itself (region 1 starts at `__bss_end`: make it start at
`__digi_arena_end`). Cost: the arena is not section-aligned, so the cache attributes of section 4 need either the whole
BSS cached (DMA buffers of `m_audio.c:31` are in `.bss`: they then need cache maintenance) or a second-level table.

## 4. Cached memory: what the diag owner has to decide

Minimum that makes the decoders run from cached data without touching any driver: a flat 1 MiB-section table
(16 KiB, e.g. `static uint32_t ttb[4096] __attribute__((aligned(16384)))` in `.bss`; the stock one at 0x20000000 is in
the area firmware-main never touches), every section mapped 1:1 **uncached as today**, except

- 0x20700000 and 0x20800000 (the arena): cached write-back - the attribute word the stock loader uses for RAM is
  `0x00085C06` (`main/bootloader/start/stage.c:78`), peripherals `0xC12` (`stage.c:79-80`) [V];
- 0x20100000 and 0x20200000 (IMAGE): cached as well, so that literal pools and the library's constant tables are
  cached [A: IMAGE holds no DMA buffer; `.data` is only written by the CPU];
- BSS (0x20300000, 0x20400000) and 0x20900000 (LCD frame buffer + stacks) stay uncached: the SSIF DMA buffers
  (`m_audio.c:31`, `m_txmod.c:39`) and the frame buffer the display controller reads need no cache maintenance then.

then TTBR0 / DACR / SCTLR.M + .C as `main/bootloader/start/stage.c:74-95` does. With that mapping the library's hot data is all in
cached sections **if** the instance structs live in the region (the fixed block of `digi_mem.h` does that) and the
library's 9.5 KB of `.bss` / `.data` are placed there too: `*libdigi.a:*(.bss* .data*)` into an output section at the
start of 0x20700000 would do it [A: not tried]. What stays uncached: the caller's stack (SVC stack at 0x209F0000) for the
front end's few locals. The RAM test must run with the data cache off or flushed (it would otherwise test the cache).
Whether the L2 cache controller (mapped by the stock loader at 0x3FE00000, `stage.c:79`) is on is not known [A].
