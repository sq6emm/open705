# Loadable modules (since fw 20261219v09)

The resident image (firmware-main, linked at `0x20100000`, at most 2 MiB, `sizecheck` stops the build above 90 %) holds what
must always be there. Big features that are used only now and then are **modules**: separately linked code + data blobs that
live compressed in the flash and are unpacked into a RAM arena only while the feature runs.

| | before (v49 + FreeDV + neural CW, all resident) | after (both as modules) |
|---|---|---|
| resident IMAGE | 2 047 048 B = **98 %** (sizecheck FAILED) | 1 568 980 B = **75 %** |
| v49 + FreeDV only (int-fdv) | 1 767 280 B = 84 % | - |
| firmware-main payload (flash) | 2 047 048 B | 1 996 846 B (resident + module directory) |

Modules of this build (`sizecheck` prints this table):

| module | what | raw image | stored (flash) | RAM slot | relocations | activation at 192 MIPS |
|---|---|---|---|---|---|---|
| `CWNN` | neural CW reader + its 253 KB int8 weights (main/modules/cwnn) | 281 864 | 254 761 | 280 K | 182 | ~294 ms |
| `FDV` | FreeDV 700D / 700E / 1600: codec2 1.3.0 port + engine (main/modules/fdv) | 219 612 | 168 318 | 216 K | 445 | ~200 ms |
| `JS8` | JS8 decoder core (main/modules/js8) | 95 112 | 63 646 | 100 K | 184 | ~83 ms |
| `JTTY` | JTTY decoder core (main/modules/jtty) | 32 792 | 22 409 | 36 K | 154 | ~33 ms |
| `H264` | DATV video: the vendored FFmpeg 7.1.3 H.264 subset + vdec / vdraw / vlibc (main/modules/h264, main/h264; 20261220) | 560 084 | 286 848 | 612 K | 4307 | - |
| `RADEB` | the RADE cost benchmark (`fdv bench rade`, docs/FREEDV_RADE.md): rade_c + the Opus 1.6.1 vocoders from main/rade, weight arrays of the real shapes; b2 (20261225): + the mini-FARGAN on its real weights, the complete V2 receiver / transmitter (manifest limit MOD_MAX 8 -> 12 for the ninth module) | 289 276 | 214 900 | 284 K | 1311 | - |
| `RADE` | FreeDV RADE V2 (20261225, docs/FREEDV_RADE.md section 12): rade_c's V2 receiver / transmitter, the mini-FARGAN, the LPCNet analysis, the small weights; the FDV engine table. Its decoder / encoder weights are the data entries `RADEDEC` (1 883 392 B) / `RADEENC` (1 155 648 B), below | 360 308 | 296 718 | 352 K | 451 | - |
| `MODTEST` | the module system's test module | 696 | 546 | 4 K | 22 | 5 ms |
| `MODDEP` | dependency test (needs MODTEST) | 216 | 211 | 4 K | 4 | - |

## 1 Owner rules (2026-12-19)

- **No application code on the SD card.** Modules live ONLY in the radio's flash, inside the installed and verified
  firmware-main package (region `0x100000-0xFFFFFF` of the IS25LP128F). Data (map packs, recordings, pictures) may stay
  on the card; code may not. There is no loader path from the card at all.
- A module runs only when the SHA-256 of its unpacked image is the one in the **manifest compiled into the resident
  image**. The resident image itself is covered by the package's CRC-32 + SHA-256, so the chain is: bootloader / installer
  checks the package -> the package contains the manifest -> the manifest pins every module byte.

## 2 Format (main/modules/include/o705mod.h, tools/mkmod.py)

### 2.1 The module image (raw, what runs)

A module is linked on its own at address 0 (`main/modules/mod.ld`, `-q` = keep relocations, `-nostdlib`, libgcc only, its
own run-time `main/modules/rt/modrt.c`: memcpy / memset / str* and the `o705_api` pointer). No symbol of the firmware is
visible: a reference to one fails the build (`mkmod: undefined symbol ... a module may not link to the firmware`).

```
+0      struct o705_mod_hdr (128 bytes): "O705MOD1", abi, api_min, name, version, image_bytes, bss_bytes, reloc_n,
        heap_bytes, flags (O705_MOD_F_FPU), deps[2], init, fini, exports, exports_ver
+128    .text .rodata
        .data                                   image_bytes = header .. end of .data
        u32 reloc[reloc_n]                      offsets of the ABS32 words (each += load base)
```

RAM of a module = `image_bytes + max(bss_bytes, 4 * reloc_n)`, 4 KiB rounded: the relocation table is applied first and
then overwritten by the zeroed `.bss`. `mkmod.py` accepts R_ARM_ABS32 / TARGET1 / ABS32_NOI against module symbols (table
entries) and PC-relative types inside the module (nothing to do); anything else (MOVW / MOVT, GOT, TLS) stops the build -
modules are compiled with `-mword-relocations -fno-common -fno-unwind-tables`, no constructors (`.init_array` = error).

### 2.2 The stored container "O705MODZ"

80-byte header (name, raw_bytes, chunk = 8192, n_chunks, z_bytes, z_crc = CRC-32 of everything after the header, the raw
image's SHA-256 for information, header CRC-32), then `u32 csize[n_chunks]`, then the chunks: each 8 KiB of the raw image
is an independent raw-deflate stream (RFC 1951; a chunk that deflate cannot shrink by 3 % is a stored block - the int8
weights - unpacked at memcpy speed). Independent chunks bound the time of one loader step (~1.5 ms at 192 MIPS) and need no
coroutine.

### 2.3 The module directory "O705MDIR" and the package

```
firmware-main payload  = fw.bin (resident image, __image_end) | zero pad to 4 KiB | "O705MDIR" directory
"O705MDIR"             = 24-byte header (version 1, n, total bytes, CRC-32 of header + entries) | n x {name[12], off, len}
                         | the O705MODZ containers (16-byte aligned)
```

`tools/mkmod.py payload` makes `build/fw/fw_full.bin`; `scripts/build_fw.sh` packs THAT with `tools/fwmpack.py` into the
`.fwm` (format unchanged: `O705FWM1`, CRC-32 + SHA-256 of the whole payload). The firmware finds the directory at
`align4k(__image_end - 0x20100000)` after the `.fwm` header in the XIP window (`0x18100100`), checks magic, version, sizes
against the header's payload length and the directory CRC.

### 2.4 The manifest

`tools/mkmod.py manifest` writes `build/fw/mod_manifest.c` (name, version, raw bytes, RAM bytes, heap bytes, SHA-256,
dependencies) from the containers it unpacks itself; it is compiled into the resident image. Modules are therefore built
before the resident image links (`main/modules/modules.mk`); they never depend on the resident binary, only on the API
header - module and firmware can be rebuilt independently within one ABI version, but a module only RUNS under a resident
image whose manifest names its hash (owner rule: no unlisted code).

## 3 Flash layout, install, update, power cut

- Region `0x100000-0xFFFFFF` (15 MiB) holds ONE package: `.fwm` header (256 B) + payload. Payload limit: the bootloader
  copies the whole payload to RAM `0x20100000` before it starts it, so it must end below the no-init crumbs at
  `0x209E0000`: **at most 9 306 112 bytes** (`mkmod.py payload` refuses more; `sizecheck` prints the figure). Resident
  image up to 2 MiB + modules up to ~6.8 MiB compressed. (The copy of the module bytes into RAM beyond `__image_end` is
  harmless: BSS / rings / arena are set up after it; the modules are read from the flash, not from that copy.)
- Integrity: **nothing new, nothing weakened**. `fwinstall` / `recovery` / the release installer verify header, CRC-32 and
  SHA-256 of the WHOLE payload before the first write, write the payload blocks first and the header block LAST, then verify
  CRC-32 + SHA-256 of the flash. The bootloader checks the payload CRC (and the RAM copy) at every start. The module
  directory is part of that payload, so all of it is covered. **The bootloader is not changed** (0.3 as it is); the
  installer's inflate got a faster decoding path (same output, rel-policy 517/517 incl. the fuzz).
- Read on load: straight from the memory-mapped SPI flash (XIP window `0x18100000`), chunk by chunk into a staging buffer
  in RAM (the window is strongly ordered), CRC-32 of the stored bytes, inflate into the slot, SHA-256 of the output. No
  RSPI / manual-mode command; nothing else uses the SPI controller in firmware-main except `confirm()` (once, synchronous in
  the main loop, so never during a load).
- Atomic update: the resident image and its modules are one package with one hash, replaced in one `fwinstall`. A power
  cut mid-write leaves "no valid firmware-main" (the header block is written last) - never an old resident image with new
  modules or the reverse; the bootloader then shows its menu and installs `\recovery.dat` (automatically once when
  firmware-main is invalid), exactly as for the image alone today. Stale modules cannot run under a new image: their hash
  would not be in the new manifest.
- Release packages: the FWMAIN part grows by the stored modules (already compressed; deflate cannot shrink them again).
  The resident-only build deflated to 1 048 481 B (v49 + FreeDV); with the neural CW weights the `.fwm` deflates to
  1 322 781 B - above package B's size rule (0x110000, ICOM's updater path). That is the weights (incompressible int8), not
  the module system; options for the integrator: ship CWNN only in the open705 installer path (`recovery.dat`, no ICOM
  size rule), or a smaller weight set.

## 4 RAM: the module arena

`0x20010000-0x200FFFFF` (960 KiB; the RAM below the image that the M0 memory map left unused, link.ld). Mapped normal
write-back once the MMU is on (rtcore/mmu.c section 0x200; the bootloader page 0x20000000-0x20004FFF is not used after
`confirm()`). First-fit list of blocks (24 at most): module slots 4 KiB aligned, `api->alloc` blocks 64 bytes aligned,
owned by the module and freed with it. No compaction (few, big modules). CWNN + FDV side by side: 496 K, 464 K free
(`mod list`). A module that does not fit is refused: `not enough module RAM: needs 280 K, largest free 100 K` (retry 1 s
later). The decoders' state (FreeDV heap, the CW reader's network state) stays in the digi arena as before: the module
arena holds code + constants only.

## 5 The manager (main/firmware/rtcore/mod.c, api/mod.h)

```c
const void *mod_get(const char *name, int *status);   /* exports (users + 1) or 0: MOD_PENDING = loading, < 0 refused */
void mod_put(const char *name);                       /* users - 1 (unload: mod_poll at 0 users) */
int  mod_state(const char *name); const char *mod_why(const char *name);
void mod_poll(void);                                  /* main loop, after dg_poll / fdv_poll */
```

- Load in `mod_poll`, sliced: container header + CRC, manifest size, RAM check, slot; per 8 KiB chunk one step for
  copy + CRC + inflate and one for the SHA-256; a pass stops after 2 ms of steps (longest pass measured: 6.6 ms at 192 MIPS;
  the watchdog's late-feed limit is 80 ms); then hash == manifest, header (magic, ABI, sizes, name), relocation (8192 words
  a step), `.bss` zeroed, D-cache clean to PoU + I-cache / branch predictor invalidate (`mmu_sync_code`), `init(api)`.
- Never in an interrupt; no load step while the transmitter holds the RF path (`tx_rx_busy()`). Modules flagged
  `O705_MOD_F_FPU` use VFP / NEON (softfp) and are called from the main loop only, like the digi library.
- Dependencies (`deps[]` in the header, copied into the manifest): loaded first, held by the dependent, released at its
  unload.
- Unload: when the last user is gone (`mod_put`), at the next `mod_poll`: `fini` (guarded), the slot + the module's
  `api->alloc` blocks freed. A freshly loaded module no one took within 2 s is unloaded too.
- Refusal reasons are sticky (bad container, hash, ABI, not in the directory) until `mod retry`; RAM / init failures may be
  retried after 1 s; a faulted module can be loaded again (a fresh copy) - after 3 faults it is refused until the next start.
- Console `mod list | load <n> | unload <n> | retry <n> [all] | arena <KiB> | call MODTEST <fn>` (service + tests).

### 5.1 Faults

`rtcore/fault.c fault_c`: first `mod_fault_recover` (a fault inside a guarded call of the manager: `init`, `fini`, a
console test call -> back to the caller via setjmp), then `mod_fault_note(pc, lr)`: a fault whose pc / lr is inside a loaded
module marks it faulted (logged `mod: FAULT inside module X at +0x..`), then the feature's own recovery runs as before
(`fault_dg_recover`, `fault_fdv_recover`: the decoder state is dropped, the main loop goes on). The next `mod_poll` drops the
module WITHOUT `fini` (its state is undefined), counts it and reports the reason (`mod list`). The client's fault handler
calls `mod_put` as usual - for a faulted module that put is void; the client calls `mod_get` again when it restarts and gets
a fresh copy. A fault in a module called from somewhere without a recovery path keeps the general rule (record, reset).

## 6 The API table (struct o705_modapi, ABI 1, minor 1)

`abi, minor, size`, then `log`, `snprintf`, `time_ms`, `time_us`, `alloc`, `free`, `crc32`, `inflate`, `sha256`,
`api_cmd` (any command message of main/firmware/api/o705api.h: settings get / put, streams, UI-visible state), `iq_ring`.
Rules: the module keeps the pointer it gets in `init` (`o705_api`); main-loop context only; `alloc` only inside `init`
(the owner is the module being initialised). Growth: new fields are APPENDED and `O705_MODAPI_MINOR` grows (a module sets
`api_min` to the minor it needs and may look at `api->size`); changing or removing a field, or the header layout, bumps
`O705_MODAPI_ABI` (every module is then refused until rebuilt). **Minor 1 (20261225): `blob(name, &bytes)`** - a DATA entry of the
module directory: container "O705DAT1" (64 bytes: magic, name[12], bytes, the data's SHA-256, 8 reserved; then the data, stored,
64-byte aligned), made by `tools/mkmod.py payload ... NAME=file` from a module's `MOD_<m>_DATA` (main/modules/modules.mk); `blob`
returns the data's address in the XIP window (strongly ordered, read only) or 0, and checks nothing else: the module that reads an
entry copies it itself (a slice a call) and checks it against the SHA-256 compiled into it (`tools/mkmod.py sha-h`), so the chain
stays manifest -> module -> data. Data entries are not modules (not in the manifest: `mod_get` refuses the name); `mkmod.py info`
lists them. First user: module RADE's model weights (docs/FREEDV_RADE.md section 12), 3.04 MB of the payload. Planned minor-2 fields: UI hooks (a text line for the info
area, a screen draw callback), settings helpers, a read-only file API for data packs on the card (data, not code).

The resident side calls a module only through its header (`init`, `fini`) and its export table (`exports`, a struct of
function pointers with a version word, defined in the module's own header: `main/modules/cwnn/cwnn_mod.h`,
`main/modules/fdv/fdv_mod.h`). Callbacks from the module into resident code are function pointers handed over at run
time (e.g. `cwnn_cfg_t.on_result = digi_queue_put`), never symbols.

## 7 Migrated features

- **CWNN** (neural CW reader, merged from worktree-agent-aeec94027e8bd6d51): `cwnn.c`, `cwnn_net.c`, `cwnn_w.c`
  moved to main/modules/cwnn/ unchanged; `cwnn_mod.c` = the header + export table. Client `main/firmware/dg/dg.c`:
  `lib_init` for `DG_CW` with the neural engine takes `mod_get("CWNN")`; while it is loading `lib_init` returns
  `DG_PENDING`, `dg_start` succeeds and `dg_poll` finishes the set-up on the pass the module is ready (the IQ sets since
  `dg_start` are kept); `dg_stop` / `dg_fault` put it. The classic CW engine loads nothing. fw-digi cw / cw_classic pass.
- **FDV** (FreeDV, merged from int-fdv = the integrator's FreeDV merge into v48): the codec2 port (main/codec2, unchanged,
  built from main/codec2/codec2.mk inside the module) + `fdv_eng.c` (moved to main/modules/fdv/); `fdv_mod.c` exports the
  engine and the codec2 heap functions. Client `main/firmware/fdv/fdv.c`: the engine calls go through the export table
  (macros at the top), `fdv_start` takes the module (pending: `fdv_poll` opens the engine when it is loaded, the IQ sets kept),
  `fdv_stop` / `fdv_fault` put it. The codec2 assertion hook stays resident (`on_fail` traps; the trap's lr is in the module,
  so the module is dropped and reloaded fresh - fw-fdv fault). fw-fdv waits for "module FDV loaded" before it plays a
  signal (as the operator sees the FDV screen get ready).
- **JS8 / JTTY** (decoders group 3, merged from worktree-agent-a786af09c90ffee1b, 20261219): the decoder cores
  (main/digi/src/modes/js8dec.c + js8msg.c + js8_tab.h; jttydec.c + jttytbcc.c + jttymsg.c; each with digi_math.c and digi_fft.c
  of the library compiled in) are modules "JS8" / "JTTY" (main/modules/js8, jtty); the files stay in main/digi so the host tests
  build unchanged. The library's period glue (digi_js8.c, digi_jtty.c) stays resident and calls the core through
  `digi_js8_core()` / `digi_jtty_core()` (struct js8_core / jtty_core); built with `-DDIGI_CORE_IN_MODULES` (the firmware) it has no
  core until dg.c sets it, host builds use the linked core. Client dg.c `lib_init`: `mod_get("JS8" / "JTTY")` (pending as
  CWNN), the core set, `pmx_put()` on stop / fault. SELCAL and ALE (digi_x.h, src/modes/dec_selcal.c / dec_ale.c, small) are
  resident, run through dg_dec.c.

## 8 Migration guide (APRS, PMR, decoders, JTTY, JS8, H.264 ...)

1. **Pick the cut.** The module gets the big, self-contained part (codec, decoder core, tables, weights); the glue that
   touches the RT-core API, the UI and the arena layout stays resident. The cut must be a function-pointer table: list
   every function the glue calls into the part (`nm -u` of the glue against the part's symbols).
2. **Make the part self-contained.** It may use only its own code, libgcc and main/modules/rt/modrt.c (memcpy, memmove,
   memset, memcmp, strlen, strcmp, strncmp, strcpy, strncpy, strchr). Math: link your own (main/codec2/port/libm is an
   example) or the digi library's sources into the module. Anything from the firmware (log, time, settings, the IQ ring,
   memory) comes through `o705_api` - add a field (minor + 1) if it is missing. Callbacks into resident code: function
   pointers passed at run time. No constructors, no static C++ objects, no MOVW/MOVT (the flags of modules.mk do that).
3. **Create `main/modules/<dir>/`**: `module.mk` (`MOD_<dir>_SRCS` with paths from main/firmware, `MOD_<dir>_CFLAGS`,
   optional `MOD_<dir>_FILEFLAGS`), `<dir>_mod.h` (the export struct with a `ver` word first + `#define <X>_EXPORTS_VER`),
   `<dir>_mod.c` (the table and `O705_MODULE("NAME", "version", init, fini, &X, ver, heap_bytes, flags)` /
   `O705_MODULE_DEPS(..., "DEP1", "DEP2")`), and add `<dir>` to main/modules/MODULES. Move the sources with `git mv`
   (keep the history); remove them from the firmware Makefile's object lists.
4. **Client changes** (copy dg.c / fdv.c): `x = mod_get("NAME", &st)` where the feature starts (UI entry or start function);
   `MOD_PENDING` = come back next pass (keep the stream / input since the start, finish the set-up then); `< 0` = refused,
   show `mod_why("NAME")`; check `x->ver`; `mod_put("NAME")` where the feature stops AND in its fault handler (then forget
   the pointer). Never cache the pointer across a stop; never call the module from an interrupt or the TX path.
5. **Faults**: the feature needs its own guarded poll (as `dg_poll_guarded` / `fdv_poll_guarded` with a recover function in
   fault.c) so that a fault inside it returns to the main loop; `mod_fault_note` already marks the module.
6. **H.264 (DATV branch) - DONE 20261220 (v64)**: module `H264` (main/modules/h264: module.mk over main/h264/h264.mk's lists and flags, h264_mod.c the table, h264_rt.c its own run-time because vlibc has memcpy & co.; modules.mk got `.S` sources and `MOD_<m>_RT`; ffmpeg's asm.S `movrel` uses `ldr =` in a module, -DO705_MOD). vplay.c: `mod_get("H264")` in the coroutine (it waits while mod_poll loads), `mod_put` at the close; the decoder heap is the whole decoder arena after the stack (~2.0 MB, was 1.4 MB). Original plan: `vdm` is already a module in spirit (separately linked at VDM_BASE, deflated, own hooks table).
   Convert: link `vdm` with main/modules/mod.ld at 0 + `-q` instead of the fixed VDM_BASE, put the `vdm_api_t` hooks in the
   export table / `init`, drop vdmdata.S + zpack.py (the directory carries it), and replace vplay.c `load()` by
   `mod_get("H264")`. Its ~560 KB fit the arena alone (960 K); with CWNN + FDV loaded it does not - the DATV screen should
   stop the decoders first (it already does: `dg_stop`), their puts free the arena. The coroutine stays resident.
7. **Check**: `scripts/build_fw.sh` prints the module table (stored / raw / RAM / relocations) and the payload; add the
   module to emu/fw/test_fw_mod.py `t_format` (automatic from MODULES) and run the feature's own suite + fw-mod.

## 9 Tests

`emu/fw/test_fw_mod.py` (suite `fw-mod`, 192 MIPS): format, list, load_unload (code / data relocations / .bss / API /
alloc through MODTEST's exports, unload with fini, reload), latency (CWNN ~294 ms, FDV ~200 ms, longest pass <= 8 ms, both
at once in disjoint slots), hash (one code bit changed with valid CRCs -> refused "SHA-256 is not the manifest's", never
run; a damaged container refused; the dependent module refused with the reason), ram_short (arena 100 K -> refused, loads
when it is back), fault (trap inside MODTEST -> dropped without fini, the main loop runs, reload works, refused after 3),
deps (MODDEP loads MODTEST first and lets it go), clients (dg_start CW -> CWNN loaded / dg_stop unloads, classic CW loads
nothing, fdv_start -> FDV / fdv_stop).
