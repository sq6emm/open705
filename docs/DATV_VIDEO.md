# DATV pictures on the radio's own screen

Date: 2026-12-19. Scope: what reduced-bandwidth DATV ("RB-TV") transmitters send, which video decoder covers it, what it costs
on the main CPU, and the player built for it (TS demux, H.264 decoder, picture on the LCD, the DATV screen).

**Nothing in this document was run on the radio.** The numbers come from the product-firmware emulator (`emu/fw`, Unicorn,
instruction counts) and host builds. Tags: **[W]** read on the public web (source given), **[code]** this repository,
**[sim]** measured in emulation here, **[E]** estimate, **[?]** not known.

## 1. What the transmitters send

The BATC forum (forum.batc.org.uk) refused automated fetches (HTTP 503) on 2026-12-19; facts marked "forum" below come from
search-result snippets only. Everything else was read in the sources given.

### 1.1 Portsdown 4 (the most common amateur DATV transmitter)

Source: `scripts/a.sh` of https://github.com/BritishAmateurTelevisionClub/portsdown4 (raw:
https://raw.githubusercontent.com/BritishAmateurTelevisionClub/portsdown4/master/scripts/a.sh), defaults in
`scripts/portsdown_config.txt` of the same repository.

| Item | Fact | Source |
|---|---|---|
| Default mode | `modulation=S2QPSK`, `symbolrate=333`, `encoding=H264`, `pidvideo=256`, `pidaudio=257`, `pidpmt=4095` | portsdown_config.txt [W] |
| DVB-S / DVB-S2 | both: DVB-S QPSK and DVB-S2 QPSK / 8PSK ...; the default is DVB-S2 | portsdown_config.txt, a.sh [W] |
| H.264 encoder | F5OEO **avc2ts** with the Raspberry Pi's hardware encoder (OpenMAX): `avc2ts -b $BITRATE_VIDEO -m $BITRATE_TS -d 300 -x W -y H -f FPS -i $IDRPERIOD ... -p $PIDPMT -s $CALL -a audioin.wav -z $BITRATE_AUDIO` | a.sh [W] |
| H.264 profile | **High** (`encoder.setProfileLevel(OMX_VIDEO_AVCProfileHigh)`, level 4; the TS descriptor says AVC_HIGH level 42) | https://raw.githubusercontent.com/F5OEO/avc2ts/master/avc2ts.cpp [W] |
| Entropy coding | not set by avc2ts (it only prints `bEntropyCodingCABAC`): the Broadcom encoder's default decides, **CABAC must be expected** [?] | avc2ts.cpp [W] |
| B-frames | **none** ("QP->nQpB = 0; // No B Frame, only zero is allowed") | avc2ts.cpp [W] |
| GOP | `IDRPERIOD=100` ("one every 4 sec at 25 fps"), 10 in the desktop / contest modes; **cyclic intra refresh** (`nCirMBs`): a receiver joins mid-GOP | a.sh, avc2ts.cpp [W] |
| SPS / PPS | in band, low-delay HRD | avc2ts.cpp [W] |
| Video bit rate | TS rate from the symbol rate / FEC (dvb2iq), then H.264 with audio `(TS - 24000 - 36000) * 725 / 1000`, without audio `(TS - 12000) * 725 / 1000` | a.sh [W] |
| Picture size (H.264) | video rate > 190 kbit/s ("333KS FEC 1/2 or better"): 704x576 at 25 fps; else **352x288 at 25 fps**; below 100 kbit/s **160x120**; Pi camera 768x576 / 384x288; desktop / contest / caption card modes 10 fps (160x112 at the low end) | a.sh [W] |
| MPEG-2 modes | ffmpeg `-c:v mpeg2video` constant rate, `-acodec mp2 -b:a 64K -ar 44100`; 720x576 > 300 k, 352x288 170..300 k, 160x140 < 170 k, 96x80 < 100 k, 15 fps below 150 k | a.sh [W] |
| H.265 | **no H.265 encoder in Portsdown 4**; mode IPTSIN265 passes an external transport stream through (service type 0x1f; 0x19 for H.264) | a.sh [W]; https://wiki.batc.org.uk/IPTS_Input_to_Portsdown_with_the_LimeSDR [W] |
| Audio (H.264) | fdk-aac **HE-AAC v2** (AOT 29), stereo, ADTS, 24 kHz, `BITRATE_AUDIO=24000`; "AAC encoder at 20 Kbit/second"; "For lower symbol rates, the Audio should be switched off" | avc2ts.cpp, a.sh; https://wiki.batc.org.uk/H264_Encoding_with_Audio [W] |
| TS | PCR on the video PID; SDT with ONID 1, TSID 1, service_id 1, provider "Portsdown_4", **service name = the call sign**; `-muxrate` constant (null packets fill up) | a.sh, avc2ts.cpp [W] |

Portsdown 5 (Raspberry Pi 5, no hardware encoder; transmit still being ported, the README still recommends Portsdown 4,
https://wiki.batc.org.uk/Portsdown_5_Introduction): `scripts/transmit/tx_video.sh` of
https://github.com/BritishAmateurTelevisionClub/portsdown5 uses **libx264 with its defaults (High profile, CABAC, B-frames
allowed)**, `-r 12` / `-r 15`, `-g 100`, AAC 22.05 kHz 64 k; H.265 with libx265 `-profile:v main -x265-params bframes=0
-g 150`, audio MP2 22.05 kHz 64 k or AAC 32 k; `BITRATE_VIDEO = TS * 60 / 100 - 10000` [W].

### 1.2 Other transmitters

- DATV-Express: "protocol encoding is performed inside FFMPEG", no codec named (https://www.datv-express.com/); with
  Portsdown it is "DVB-S only"; G4GUO's Windows software "Generates DVB-S, DVB-S2 and DVB-T"
  (https://wiki.batc.org.uk/DATV_equipment_capability) [W]. DATV-Easy (F1EJP, LimeSDR Mini / Pluto): codec defaults not found [?].
- OBS + FreeStreamCoder (BATC wiki, https://wiki.batc.org.uk/OBS_-_Open_Broadcast_Studio): H.264 with NVENC or QuickSync,
  1280x720 25 fps, AAC 64 k 48 kHz stereo, 333 kS/s 3/4 DVB-S2; "the Pluto cannot handle H265 in this configuration ... the Lime
  Mini and the BATC Filter/Modulator board can take both H265 and H264" [W].
- F5OEO Pluto firmware: no encoder of its own; the PC encodes (OBS x264) and sends RTMP (H.264 only) or UDP (H.265 allowed)
  (https://wiki.batc.org.uk/Custom_DATV_Firmware_for_the_Pluto; forum p=22545) [W].
- Receivers the community uses decode all three: MiniTiouner, Ryde, Portsdown 4 RX "DVB-S and DVB-S2 (MPEG-2, H264 and H265)"
  down to 125 kS (https://wiki.batc.org.uk/DATV_equipment_capability); the Ryde specification asks for MPEG-2, H.264, H.265 video
  and MP3, AAC audio (https://wiki.batc.org.uk/Ryde_Requirement_Specification, snippet) [W].

### 1.3 Practice on the air

- QO-100 wide band: narrow 500 / 333 / 250 kS/s, very narrow 125 / 66 / 33 kS/s; "Regular nets should use 10499.25 MHz and
  333 kS" (https://wiki.batc.org.uk/QO-100_WB_Bandplan); AMSAT-DL advises DVB-S2
  (https://amsat-dl.org/en/p4-a-wb-transponder-bandplan-and-operating-guidelines/) [W]. Terrestrial RB-TV rates 500 / 333 /
  250 / 125 / 66 kS/s (https://rsgb.org/main/technical/amateur-television/) [W].
- Forum snippets: "333 kS 2/3 H264 ... TS rate of 440 kb/s" (p=26036), "333Ks down to 65 Ks, 7/8 FEC and H264 / H 265"
  (p=18343) [W].
- **Not found:** the share of DVB-S against DVB-S2, or of H.264 against H.265 on the air; no BATC bit-rate table. The earlier
  study (`docs/DATV_FEASIBILITY.md`) assumed most stations send H.265; no source here confirms or refutes it [?].

### 1.4 What that means at the rates this radio receives (DVB-S QPSK only, `main/datv`)

TS rate = symbol rate x 2 x code rate x 188 / 204 [E, from EN 300 421]. Applied to the Portsdown 4 formulas:

| Signal | TS rate | Video (no audio) | Picture Portsdown 4 picks |
|---|---|---|---|
| 125 kS/s 1/2 | 115.2 kbit/s | ~75 kbit/s (~40 k with audio) | 160x120 |
| 125 kS/s 7/8 | 201.6 kbit/s | ~137 kbit/s | 352x288 25 fps |
| 250 kS/s 1/2 | 230.4 kbit/s | ~158 kbit/s | 352x288 25 fps |
| 250 kS/s 2/3 | 307.2 kbit/s | ~214 kbit/s (~179 k with audio) | 704x576 25 fps (352x288 with audio) |

**Requirements for the decoder, from these facts:** H.264 **High profile with CABAC** and 8x8 transform (Portsdown 4, libx264
defaults, OBS), progressive, no B-frames from Portsdown 4 but B-frames from libx264 / OBS, joining a stream on an intra
refresh without an IDR; pictures 160x120 .. 704x576; MPEG-2 video for the Portsdown MPEG-2 modes; audio HE-AAC v2, AAC-LC
or MP2. A baseline-only decoder (h264bsd: CAVLC, no 8x8 transform) decodes none of the Portsdown 4 H.264 streams.

## 2. Summary

| | Result |
|---|---|
| What is shown | **DVB-S (QPSK) H.264 pictures on the LCD**: MENU > Receiver > "DATV (digital TV) screen" ([code] `ui/DATV.LAY`, `app/datvview.c`): service name + provider (SDT), lock, the picture letterboxed (display aspect from the SAR), status line (symbol rate, code rate, MER, input BER, codec / size / profile, pictures/s, decoder CPU), keys BACK / SR / FEC / FREQ / INFO / MENU |
| Decoder | **libavcodec's H.264 decoder (FFmpeg 7.1.3, LGPL-2.1+)**, trimmed to 8 bit, NEON; baseline, main, high, CAVLC + CABAC, B-frames, interlaced; **bit-identical to ffmpeg** on all test streams [sim] |
| Supported mode | **125 kS/s** (and lower: 33 / 66 kS/s) with up to 352x288 at 25 fps or 320x240 at 15 fps. 250 kS/s receives, but receiver + video exceed the CPU at CIF 25 fps (section 5) |
| CPU (192 MIPS convention) | receiver 30..41 %; video 15..17 % for 320x240 15 fps, 33 % for 352x288 25 fps [sim] |
| RAM | decoder heap 1.40 MB of the digi arena (0.80..1.33 MB used), the module 0.63 MB at the arena's end, 64 kB stream ring + 32 kB stack; the digital-mode decoders are stopped while DATV runs |
| Image | +280 kB: the decoder module is stored deflate-compressed (262 kB) and unpacked at every DATV start (0.42 s, in the coroutine). IMAGE 1 773 208 bytes = **84.6 %** of 2 MiB (71 % before), BSS 88 % |
| Main loop | the decoder is a coroutine: 12 ms slices, a yield after every macroblock row; longest main-loop pass with DVB-S + video running 37.8 ms (watchdog: 80 ms) [sim] |
| Not done | audio (no PCM playback path on the main CPU: `rtcore/apath.h` does not exist), H.265, MPEG-2 video, DVB-S2; nothing run on the radio |

## 3. The decoder: choice and cost

### 3.1 Candidates

| Decoder | Covers the RB-TV streams of section 1? | Bare metal | Verdict |
|---|---|---|---|
| h264bsd (Apache-2.0) | **no**: baseline only (CAVLC, no 8x8 transform, no B) - Portsdown 4 sends High profile | yes, small | rejected |
| OpenH264 decoder (BSD-2) | mostly (CABAC; B-frames only since 2.x), not interlaced | C++ with its own threads / allocators: a C++ runtime port needed | rejected |
| **libavcodec H.264 (LGPL-2.1+)** | **all 8-bit 4:2:0 H.264**, the reference every DATV receiver (Ryde, MiniTiouner players) uses | C, needs a small libc (written: `main/h264/vlibc.c`), NEON assembler for ARMv7 | **chosen** |

Port: `main/h264/PROVENANCE.md` (configure line, file list, the four patches). 98 FFmpeg sources; own freestanding libc and
headers; the decoder runs without FFmpeg's parser (PES packet = access unit).

### 3.2 Measured cost (emulator, `emu/fw/test_fw_datv.py`, streams of `main/datv/video_tools/make_streams.sh`)

Every picture's CRC equals ffmpeg's own decode of the same stream (`*_dec.yuv`) [sim].

| Stream (libx264, TS as Portsdown muxes it) | Instructions / picture | / macroblock | CPU at the stream's rate (192 MIPS) | Heap used |
|---|---|---|---|---|
| a: 320x240 15 fps, High, CABAC, no B, 1 ref, ~100 kbit/s (avc2ts style; 125 kS/s 3/4) | 2.08 M | 6 940 | **16.3 %** | 0.80 MB |
| b: 352x288 25 fps, High, CABAC, no B, 1 ref, ~180 kbit/s (250 kS/s 2/3) | 2.54 M | 6 410 | **33.1 %** | 0.90 MB |
| c: 320x240 15 fps, Constrained Baseline, CAVLC | 1.88 M | 6 280 | 14.7 % | 0.80 MB |
| d: 320x240 15 fps, High, CABAC, 2 B-frames, 2 refs | 2.13 M | 7 090 | 16.6 % | 1.33 MB |
| e: 352x288 25 fps, libx264 defaults (3 B, 3 refs, pyramid) | - | - | - | **does not fit** (refused, "out of memory") |

Module: 544 kB code + data, 83 kB bss; unpacking it costs 81 M instructions (0.42 s at 192 MIPS; inflate is bit-serial and
runs once per DATV start, inside the coroutine). Opening the decoder (avcodec_open2, tables) is one 31 ms slice without a yield.

### 3.3 Memory

The arena (0x20700000..0x208FFFFF, 2 MB) belongs to the digital-mode decoders otherwise (`dg_start` / `dg_lf_start` refuse while
the player holds it): coroutine stack 32 kB (13 kB used) | decoder heap 1.40 MB | the module 640 kB (0x20860000). The elementary-
stream ring (64 kB = 1.7 s at 300 kbit/s) is in `.bss`. Three FFmpeg defaults had to go to fit: the film-grain database in
`H264Context` (700 kB), the 256 kB NAL padding, the 88-QP PPS tables (`PROVENANCE.md` 4); dropping the parser saved its own
SPS / PPS copies (~110 kB). What still limits: every reference picture costs its frame (115..150 kB) plus ~40 kB of motion data.

### 3.4 How reliable the instruction counts are

The emulator (Unicorn) counts executed instructions; the rig runs at 2 cycles an instruction (the project's 192 MIPS for the
384 MHz Cortex-A9, never measured on the radio). A NEON instruction counts as one, like any other; there is no cache model. The
decoder's frame buffers (115..150 kB each) are far larger than the 32 kB L1 D-cache and the PL310 L2 is off (`rtcore/mmu.c`), so
motion compensation and deblocking will miss often on the radio: the real cost is probably **higher, I estimate up to 1.5x [E]**.
The receiver's share is the same kind of number. Section 5 keeps that margin.

H.265 [E]: libavcodec's HEVC decoder is about 1.5x the code (a second module of ~0.8 MB would not fit beside the heap) and 1.5..2x the
instructions per pixel; 320x240 15 fps would be 25..35 % of the CPU. Not built: no amateur DVB-S transmitter in section 1 sends
H.265 by default, and the H.265 stations on QO-100 use DVB-S2, which `main/datv` does not demodulate.

## 4. The player

```
iqw (wide IQ) -> rtcore/datv.c datv_poll (8 ms slices): DVB-S receiver -> 188-byte packets -> datv_sink
  -> rtcore/vplay.c ts_in -> main/datv/ts.c (PAT, PMT, SDT, PES of the video PID, PCR, continuity, TEI)
  -> the elementary-stream ring (.bss) + the positions where PES packets start
  -> vplay_poll (12 ms slices): resumes the decoder coroutine (main/h264/vcoro.c) -> the module's vd_feed: one PES packet = one
     access unit -> avcodec_send_packet / receive_frame -> the last picture held
  -> app/datvview.c (UI pass, only when a new picture came): api_datv_draw -> the module's vd_draw: YUV -> RGB565 (NEON, BT.601,
     nearest scaling, letterbox) straight into the back buffer
```

- TS demultiplexer (`main/datv/ts.c`, own code, host test `main/datv/test/test_ts.c` 18 checks): sections reassembled across
  packets and CRC-checked; the first programme; video stream types H.264 / H.265 / MPEG-2, audio MP2 / AAC / AC-3; the SDT's service
  descriptor (provider, service name: Portsdown puts the call sign there).
- Behind real time (the ring above half full) the decoder skips non-reference pictures (B-frames); a full ring drops new bytes
  (counted, the decoder is told). Damaged packets (RS uncorrectable = TEI) are dropped; the decoder conceals until the next
  intra refresh / IDR (`AV_CODEC_FLAG2_SHOW_ALL`: a stream joined on intra refresh, as avc2ts sends, builds up instead of
  waiting for the IDR every 4 s).
- Pictures are shown as they are decoded; the PCR / PTS are read but not used for pacing (constant mux rate keeps the arrival
  regular). No audio: there is no PCM playback path on the main CPU yet (MP2 would cost a few % of the CPU; HE-AAC v2, which
  Portsdown 4 sends, more).
- Console: `datv video on|off|stat|hash on|flush|ts <addr> <n>|draw <addr> <w> <h>`, `datv agc on|off`.

## 5. CPU budget on one Cortex-A9 (192 MIPS convention)

Receiver (rtcore/datv.c + main/datv, measured here on the 125 kS/s 3/4 capture fed from memory): 407 instructions per input
sample = 78 M/s = 41 % at 192 kS/s; the earlier measurement (`docs/BANDWIDTH.md` 9) gave 30..38 % (125 kS/s) and 59..75 %
(250 kS/s at 384 kS/s). By function (`t_rx_profile`): matched filter / timing / soft decisions 55 %, **Viterbi 22 %**,
Reed-Solomon 2 %, deinterleaver 1 %, the rest the glue and code the symbol table does not attribute (16 %).

| Mode | Receiver | Video | Total | Fits? |
|---|---|---|---|---|
| 125 kS/s + 320x240 15 fps | 30..41 % | 16 % | 46..57 % (x1.5 cache margin on video: 54..65 %) | **yes - the supported mode** |
| 125 kS/s + 352x288 25 fps (only at 7/8, TS 202 kbit/s) | 30..41 % | 33 % | 63..74 % | yes, little margin |
| 250 kS/s + 320x240 15 fps | 59..75 % | 16 % | 75..91 % | marginal |
| 250 kS/s + 352x288 25 fps (what Portsdown sends at 250 kS/s) | 59..75 % | 33 % | 92..108 % | **no** |

Measured in real time (`t_chain`: the capture through the wide-stream rig, iqw, datv, the player, at 192 MIPS): lock 0.75 s after
the start, the first picture 1.75 s, then 14.3 / 16.4 pictures per second (the stream has 15), the decoder's share 12..19 %
(including the test's CRC of every picture), the longest main-loop pass 37.8 ms.

**Offloading to the DV-DSP** (the TMS320C5517 being brought up as a coprocessor): Viterbi + Reed-Solomon + deinterleaver are 25 %
of the receiver's instructions [sim], i.e. **about 10 % of the CPU at 125 kS/s and 15..19 % at 250 kS/s** [E, scaled]. That would
bring 250 kS/s + 320x240 15 fps to 60..75 % (fits) and 250 kS/s + 352x288 25 fps to 77..93 % (still marginal). The soft symbols
(4 bit) would go to the DSP at 2 x symbol rate x 4 bit = 2 Mbit/s for 250 kS/s and the packets come back at the TS rate. The
matched filter / timing / carrier part (55 %) is the bigger lever: it belongs in the FPGA (`docs/BANDWIDTH.md` 7.3).

## 6. Tests (`emu/fw/test_fw_datv.py`, suite fw-datv; streams made by `main/datv/video_tools/streams.sh`)

| Test | What |
|---|---|
| decode_a / b / c / d | each stream as TS packets into the player: every picture bit-identical to ffmpeg; cost and heap (table 3.2) |
| chain | the whole chain in real time at 192 MIPS: stream a modulated at 125 kS/s 3/4 (`main/datv/test/ts2iq.c`, Es/N0 10 dB, +2 % carrier, +20 ppm) through the wide-stream rig, iqw, the receiver, the demultiplexer and the decoder: lock, pictures before the carrier gap bit-identical, lock lost in the 0.5 s gap and found again, pictures again after it, 14.3 / 16.4 pictures/s, the longest main-loop pass, the still frame drawn 1:1 against its source: **PSNR R / G / B 38.5 / 42.8 / 38.4 dB** |
| screen | the DATV screen on the LCD: the picture letterboxed, against its source scaled the same way: **38.6 / 42.7 / 38.6 dB**; header and status line; FEC 1/2 = no lock, 3/4 = lock and pictures again; leaving stops it. PNG `out/fw_test/datv_screen.png` |
| too_big | stream e (3 references + B pyramid at CIF): refused for memory, nothing breaks, the next stream plays |
| rx_profile | the receiver's instructions by function (section 5) |

The PSNR includes the H.264 coding loss, the YUV -> RGB565 conversion (5/6/5 bits) and the nearest-pixel scaling.

Rig note: `s.m.call` of the emulator (`emu/svcemu.py`) saves only the core registers. A call into code that uses VFP / NEON (the
receiver's statistics, the video module) while the main loop is stopped inside the receiver's float code destroyed the
receiver's state (NaNs: lock lost for good, at a different time with every code layout). `test_fw_datv.py` therefore saves and
restores d0..d31 and FPSCR around its calls (`vcall`). The firmware itself never does this (no call from inside another one);
other suites that call VFP code through `s.m.call` while the receiver runs (fw-iqw `datv_rx`) may see the same.

## 7. For the radio test with the owner

1. Install the image; MENU > Receiver > "DATV (digital TV) screen" on 437 MHz (or 145 MHz) with a DVB-S transmitter (Portsdown /
   DATV-Express / a Pluto) set to **125 kS/s, DVB-S (not S2), H.264**, 320x240 or 352x288, a few hundred mW into a dummy load
   / attenuator next to the radio. FEC: auto first, then the transmitter's.
2. Check in this order: the receiver locks (header LOCK, MER > 6 dB) - the wide IQ stream and the IF window are untested on the
   radio (`docs/BANDWIDTH.md`); the service name appears; the picture; `datv video stat` on the console (pictures/s, decoder CPU,
   heap) and `prof` / `scope ui` for the main loop.
3. Measure what the emulator cannot: the real decoder CPU (cache misses), the unpack time, the main-loop pass with the UI on the
   DATV screen; whether 352x288 25 fps keeps up at 125 kS/s 7/8.
4. Expect: no sound; H.265, MPEG-2 or DVB-S2 transmitters show the reason on the screen ("H.265 video: not decoded here") or
   no lock (DVB-S2).

## 8. Sources

Section 1 lists every URL; fetched 2026-12-19. Repository: `docs/BANDWIDTH.md` (the receiver, the wide IQ stream),
`docs/DATV_FEASIBILITY.md` (the earlier estimate), `main/h264/PROVENANCE.md`.
