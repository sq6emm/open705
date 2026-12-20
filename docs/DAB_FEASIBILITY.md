# DAB / DAB+ on the IC-705 with open705: feasibility

Date: 2026-12-18 (fw 20261218v33). Desk study plus the numbers of our own design. Nothing was measured on the radio for it.

Tags: **[V]** checked in this repository or in the service manual (page given), **[E]** my estimate, **[?]** open.

## 1. Verdict

**Not feasible with the current hardware path.** Two things stop it, and neither is a matter of code in the CPU or the DSP:

1. **No path carries 2 MS/s.** Everything the radio receives reaches a processor through the FPGA's three serial links to the IF-DSP:
   9.2 Mbit/s in total, all of it in use today. DAB needs at least 2.048 MS/s complex = **32.8 Mbit/s at 8 bit, 65.5 Mbit/s at
   16 bit** of IQ. There is no FPGA to CPU data path at all.
2. **The analogue IF is about 1 MHz wide; a DAB block is 1.536 MHz.** Above 25 MHz the receiver is a superhet with its IF filters
   between 38.35 and 39.35 MHz. Even with the block centred, the outer third of the carriers lies on or beyond the filter skirts.

It becomes **"feasible with major FPGA work, with an uncertain result"** only with a separate DAB bitstream that does the OFDM
demodulation in the FPGA (sections 4.3, 5). Because of point 2, even that is expected to decode only strong ensembles with code rates of
1/2 or lower, and the filter skirts are not documented. **Recommendation: do not start an implementation.** If the owner wants it
anyway, the first step costs nothing (section 5, step 0: look at a local ensemble through the existing 1 MHz wide scope).

## 2. What DAB needs (ETSI EN 300 401, transmission mode I)

| Item | Value |
|---|---|
| Band III channels | 5A 174.928 MHz .. 13F 239.200 MHz, 1.712 MHz raster |
| Channels the IC-705 can tune (RX up to 199.999 MHz) | **5A .. 8C** (174.928 .. 199.360 MHz, 15 blocks; 8D = 201.072 MHz is out). The task text said 5A..10D: 10D is 215.072 MHz, above the radio's range |
| Occupied bandwidth | 1.536 MHz (1536 carriers, 1 kHz apart) |
| Sample rate | 2.048 MS/s complex |
| Symbol | 2048 + 504 guard = 2552 samples = 1.246 ms; 76 symbols + null symbol (2656 samples) per 96 ms frame |
| FFT | 2048 points, 76 per frame = **792 FFTs/s** ~ 5 N log2 N = 113 kflop each = **89 Mflop/s** |
| Modulation | pi/4-DQPSK, differential in time per carrier; frequency interleaving; time interleaving over 16 CIFs (384 ms) |
| Channel coding | convolutional K = 7, mother rate 1/4, punctured: FIC 1/3, MSC EEP-3A = 1/2 (common), EEP-2A 3/8, EEP-1A 1/4 |
| Raw channel bits | 1536 x 2 bit x 72 MSC symbols / 96 ms = **2.304 Mbit/s** hard bits; soft decisions 3..4 bit = 6.9..9.2 Mbit/s |
| One DAB+ service | 64..128 kbit/s audio, e.g. 96 kbit/s in 72 CU at EEP-3A = 288 kbit/s of the MSC; Reed-Solomon (120, 110) over 5 x 24 ms; HE-AAC v2 |

## 3. The radio's hardware path, with numbers

| Stage | Fact | Source |
|---|---|---|
| Front end 108..200 MHz | RX path "RX: 74.8 to 200.0 MHz": HPF, BPF, PRE AMP IC1131, a tuned BPF "108~200MHz" (VUT1V) and RF AMP Q1101 | [V] SM p.76 (crop read 2026-12-18) |
| Mixer, IF | mixer IC352, IF AMP Q341, **LPF fc = 39.35 MHz, BPF 38.85 MHz, HPF fc = 38.35 MHz** (RX path, green) | [V] SM p.76 (crop read 2026-12-18) |
| IF window | ~1.0 MHz (38.35 .. 39.35 MHz); the skirts are not given | [V] cut-offs SM p.76, [?] slopes |
| LO | first LO LMX2571 (our sub-CPU firmware), today in 1 MHz steps: the wanted signal sits anywhere within the window, also on its edges | [V] `docs/VHF_SINAD.md` (IF position), `sub/PARITY.md` |
| ADC | AD9266, 16 bit, 64.512 MS/s; the IF lands in the second Nyquist zone at 25.16..26.16 MHz | [V] `fpga/SPEC.md` 2, `docs/DATV_FEASIBILITY.md` 2 |
| FPGA | Cyclone 10 LP 10CL025: 24 624 LE, 132 9-bit multipliers, 608 256 memory bits. **OWN19T (this release): 23 150 LE (94 %), 84 multipliers, 265 504 bits** | [V] `out/fpga/reports/ic705_fpga.fit.summary` of the OWN19T build |
| FPGA DDCs today | receiver 48 kS/s; scope 3.072 MS/s / D in **bursts of 2048 samples** (one 2048 FIFO, 0.67 ms at D = 1 - shorter than one DAB symbol); WFM 384 kS/s internally | [V] `fpga/SPEC.md` 7, `docs/WIDE_SCOPE.md` 1, 4 |
| FPGA -> IF-DSP | three I2S lines (DFR_RXIF, DFR_SCIF, DFR_WFM), 64 bit per 48 kHz frame each = 3.072 Mbit/s each, **9.216 Mbit/s in total**; today: receiver IQ / RDS baseband, scope pairs, WFM audio + scope | [V] `fpga/SPEC.md` 4.2 / 4.2a, `docs/WIDE_SCOPE.md` 1 |
| FPGA -> CPU | **no data path** (the FPGA only listens to the CPU's RSPI3 words) | [V] `docs/WIDE_SCOPE.md` 1 |
| IF-DSP | ADSP-21478, 245.76 MHz core, 5120 cycles per 48 kHz frame; our program uses 16.8 % in WFM, 20.6 % in WFM with the IQ stream | [V] `dsp/tools/rdscheck.py` budget (2026-12-18) |
| IF-DSP -> CPU | I2S into SSIF (DCX_FMT / LAN / REC), 3.072 Mbit/s each; today the IQ stream at 12 kS/s (mode 2) | [V] `dsp/src/iqout.inc`, `main/firmware/rtcore/iq.c` |
| Main CPU | RZ/A1H Cortex-A9 384..400 MHz with NEON, 10 MiB on-chip RAM, no external RAM. Firmware today: image 1.415 MB of 2 MB, BSS 1.68 MB of 2 MB, decoder arena 2.08 MB | [V] `docs/ARCH_LINUX_SPLIT.md` 1, build log `sizecheck` (20261218v33) |

## 4. Where it breaks

### 4.1 Transport (hard limit)

| Option | Rate needed | Available | Result |
|---|---|---|---|
| Raw IQ 2.048 MS/s, 8 + 8 bit | 32.8 Mbit/s | 9.2 Mbit/s (all three links, nothing else running) | **no** (3.6 x over) |
| Raw IQ, 4 + 4 bit | 16.4 Mbit/s | 9.2 Mbit/s | **no** |
| Soft bits of the whole ensemble (FPGA does FFT + DQPSK) | 6.9..9.2 Mbit/s | 9.2 Mbit/s | only with every link given up (no WFM audio, no scope); no margin |
| Soft bits of one sub-channel + the FIC (FPGA also de-interleaves in frequency and picks the CUs) | ~0.3 + 0.1 Mbit/s x 4 bit = ~1.6 Mbit/s | 3.07 Mbit/s on one link | **yes** - but that means the OFDM receiver is in the FPGA (4.3) |

### 4.2 Analogue IF (soft limit, unmeasured)

The 1.536 MHz block in a ~1.0 MHz window: if the block is centred (which needs IF centring by the sub-CPU's LO, section 5 step 1),
about 1000 of the 1536 carriers are inside, the outer ~2 x 270 carriers on the skirts. DAB is differential per carrier, so a
static amplitude / phase slope of the filter cancels; what is lost is SNR on the outer carriers, i.e. erasures. Frequency
interleaving spreads them over the code words: with ~1/3 erasures a rate-1/2 code is at rate ~3/4 on what is left - decodable at a
good SNR in theory, rate 3/8 and 1/4 better. With today's 1 MHz LO steps the block can be up to 0.5 MHz off centre, which loses
half of it. **[E]**, the filter skirts are **[?]**.

### 4.3 The FPGA (the work that would be needed)

An OFDM front end for one ensemble: DDC to 2.048 MS/s (~2 k LE), null-symbol / coarse time sync and fine frequency (~2 k LE),
2048-point streaming FFT (~4..5 k LE, 15..20 M9K, 24..40 multipliers; `docs/WIDE_SCOPE.md` 3), DQPSK and soft bits, frequency
de-interleave and CU selection (~1..2 k LE): **~10..12 k LE [E]**. OWN19T has 1 474 LE free, so it does not fit **beside** the
existing design; it would be a **separate DAB bitstream** (the CPU loads the FPGA from RAM, `fpga/SPEC.md` 6), without the TX DUC,
the scope and the WFM path. Plus a link format for soft bits on DFR_RXIF and a matching IF-DSP receiver.

### 4.4 IF-DSP and CPU budget (not the problem)

| Job | Where | Cost [E] |
|---|---|---|
| Time de-interleave (16 CIF of one 72-CU sub-channel ~ 16 x 4.6 kbit) | SHARC | memory 74 kbit soft = fits; < 1 % |
| Viterbi K = 7 of the sub-channel (~288 kbit/s coded) + FIC (~96 kbit/s coded) | SHARC | ~ (288 + 96) k x 64 states x ~3 cycles = ~74 Mcycles/s = **30 %** of 245.76 MHz (or the CPU with NEON) |
| Energy dispersal, RS (120, 110), DAB+ super-frame, AU split | CPU | < 2 % |
| HE-AAC v2 (AAC-LC + SBR + PS) at 48 kHz, mono out | CPU | FAAD2 (no NEON) **~15..25 %** of 400 MHz, ~200 kB code, ~100..200 kB RAM |
| FIC (FIG 0/1/2: ensemble, services, labels), service list UI | CPU | small |

RAM is not the limit (10 MiB; the decoder arena alone is 2 MB). The DSP and CPU budgets are tight but plausible; the transport and
the FPGA are the blockers.

### 4.5 HE-AAC v2 decoder and the GPL-3

| Decoder | Licence | Usable in open705 (GPL-3)? |
|---|---|---|
| **FAAD2** | GPL-2.0-or-later | **yes**: "or later" allows GPL-3; the combined work is GPL-3 |
| fdk-aac (Fraunhofer) | "Software License for The Fraunhofer FDK AAC Codec Library" (own terms, patent clause) | **no**: the FSF lists it as GPL-incompatible; Debian / Fedora keep it out of their main archives |
| libavcodec native AAC (FFmpeg) | LGPL-2.1-or-later | yes in licence terms, but it is not a stand-alone library for a bare-metal build |

Patents: AAC / HE-AAC / HE-AAC v2 were licensed through a patent pool (Via LA); many of the core patents have expired by 2026,
not necessarily all of the SBR / PS ones **[?]**. This is a distribution question for the owner, not a technical one.

## 5. If it were done anyway: plan

0. **Measure first (no code):** tune a local ensemble (5A..8C) and look at it through the existing FPGA wide scope at 1000 kHz
   span (span code 7, `docs/WIDE_SCOPE.md` 4; diag can set it, the UI limits spans above 25 MHz to 250 kHz) at several LO
   offsets: how much of the 1.536 MHz block survives the IF window. If less than ~2/3 of it is above the noise, stop here.
1. **IF centring** in the sub-CPU firmware: LO in fine steps so the block sits at 38.85 MHz (`docs/VHF_SINAD.md` proposes 0.5 MHz
   steps for SSB / FM; DAB needs better than ~50 kHz). Also good for WFM (see `docs/WFM_RDS.md` 4).
2. **DAB bitstream** (separate .rbf, loaded only in a DAB mode): DDC 2.048 MS/s, sync, FFT 2048, DQPSK soft bits, frequency
   de-interleave, FIC + one sub-channel's CUs onto DFR_RXIF (~1.6 Mbit/s). Bit-exact model + simulation as for the other paths.
3. **IF-DSP DAB program** (or a DAB mode of ours): time de-interleave, Viterbi (FIC + sub-channel), energy dispersal; bytes to the
   CPU on the IQ stream path (SSIF).
4. **CPU**: FIC parser (ensemble / service labels), DAB+ super-frame + RS, FAAD2 HE-AAC v2, audio back to the DSP for the speaker
   (DCR_PLAY path exists for CPU -> DSP audio [?] for this use).
5. **UI**: service list per ensemble, DLS (dynamic label) and MOT slide show (the 480x272 screen could show it).

Rough size: FPGA 3..4 weeks, DSP 1..2 weeks, CPU + UI 2 weeks, plus radio measurements - and the outcome still depends on step 0.

## 6. Related

- WFM + RDS, what this release does instead: `docs/WFM_RDS.md`.
- The same transport limits for DVB-S2: `docs/DATV_FEASIBILITY.md`.
