# Module m_lftime - DCF77 (77.5 kHz) and e-CzasPL (225 kHz) as time sources

Status: implemented and tested in emulation only (Unicorn rig + native host builds of the decoders).
Nothing of it has run on a radio. Sections 7 and 10 say what is not known. On the shared QEMU machine (ICOM's real
IF-DSP program) the main session ran `lftime sync eczas` (clock set after 10.8 s) and `lftime sync dcf77`, which
failed with "second marks not found, depth 0 %": a 32-bit overflow in the DCF77 decoder at the level the DSP's AGC
puts on DCX_REC (-6 dBFS). Cause, fix and the measurements on the DSP program are section 5a. The fixed image has
not run on that machine yet.

Files: `main/diag/m_lftime.c/.h` (session, RTC, console, API), `main/diag/m_lftime_dcf.c/.h` (DCF77 decoder),
`main/diag/m_lftime_ecz.c/.h` + `m_lftime_ecz_{cfg.h,dsp.c/.h,frame.c/.h,tk.c/.h}` + `m_lftime_sintab.c` (e-CzasPL),
tests `emu/diag/test_m_lftime.py`, generator `emu/diag/m_lftime_gen.py`, host tools `emu/diag/m_lftime_ref/`.

## 1. What it does

The IC-705 receives from 30 kHz. The module tunes the receiver to the time-signal transmitter, decodes the time from
the receiver's audio on the main CPU and either offers it to a time-source selector (`lftime_get`) or sets the RTC
(`lftime sync`). The receiver is busy meanwhile; afterwards it is given back as it was.

| source | carrier | dial (USB) | modulation used | time to a confirmed clock (clean signal) |
|---|---|---|---|---|
| `dcf77` | 77 500 Hz | 76 500 Hz | amplitude: second marks | 2 to 3 min (two consecutive minutes) |
| `eczas` | 225 000 Hz | 224 000 Hz | phase: 96-bit frame every 3 s | 9 to 12 s (three agreeing frames) |

## 2. Signal path

```
antenna -> rf_path: band row of the frequency (row 0), pre-amplifier and attenuator off
        -> receiver (m_ifdsp): USB, dial = carrier - 1000 Hz, FIL3 (600..2400 Hz), AGC slow,
           NB / NR / auto-notch / manual notch off, squelch open
        -> IF-DSP audio (DCX_REC) -> module AUDIO's SSIF0 stream, 48 kHz, sets of 2400 samples (50 ms)
        -> audio_sink_set(): mean of 6 samples = 8 kHz, 400 samples per set, with the CPU cycle count of the notice
        -> decoder (integer, polled)
```

The carrier is a 1000 Hz tone in the audio; its amplitude (DCF77) or phase (e-CzasPL) is the carrier's.
The mean-of-6 decimation has nulls at 8 kHz multiples; what aliases to 1 kHz (7 and 9 kHz) is outside FIL3.
AGC slow / RF gain 255 is the setting for both sources. ICOM's IF-DSP program passes the DCF77 second marks with it
(section 5a: measured on the DSP program); a gain search exists for a receiver that would not. e-CzasPL is phase
modulated; the AGC does not hurt it and nothing is changed for it.

Taken and given back (`begin()` / `finish()` in m_lftime.c):
- receiver off before: `mif_start`, afterwards `mif_stop`; band path `rfp_off` if it was idle.
- receiver on before: `mif_save` (settings + squelch) / `mif_restore`; band path `rfp_save` / `rfp_restore`
  (row, frequency, band-pass override, pre-amplifier, attenuator, low-pass, HF/V-UHF side). Going to the long-wave
  row and back pulses the latching low-pass relays (audible clicks).
- module AUDIO's stream is opened if it was not open, and closed again.
- refused while the transmit module is on.

## 3. Rates and CPU load

| | rate |
|---|---|
| audio in | 48 kHz, 50 ms sets |
| decoder samples | 8 kHz |
| e-CzasPL blocks | 16 samples = 2 ms (500 Hz), 10 blocks per bit (50 bit/s) |
| DCF77 envelope | 80 samples = 10 ms, 100 values per second |
| timekeeper tick | 1/8 us (FCY 8 MHz in the taken-over core) = 48 CPU cycles |

Measured on the emulated CPU (test `fw_cpu_load`: instructions executed, not cycles):

| | instructions | at 2 cycles per instruction, 384 MHz |
|---|---|---|
| e-CzasPL, per 50 ms set | 107 000 mean, 128 000 max | 1.1 % of the CPU (0.6 ms per set) |
| e-CzasPL, one frame decoded | 113 000 | 0.6 ms |
| e-CzasPL, one frame not decodable (all soft retries) | 1 130 000 | 6 ms, once per 3 s at most; the audio stream is served inside it (`ecz_yield`) |
| DCF77, per 50 ms set | 21 000 mean, 76 000 max (once a second) | 0.2 % |

The cycles-per-instruction figure is an estimate (soft-float image, 64-bit integer divisions in the helper library
count as many instructions already); it is not measured on hardware. Module AUDIO's own stream cost comes on top and
is not changed by the tap except for one addition per 48 kHz sample.

RAM: e-CzasPL state 4.5 kB, DCF77 2.9 kB, static.

## 4. e-CzasPL decoder (taken over)

The owner's receiver core (section 11) with the sample rate changed from 10 kHz / 20 samples per block to
8 kHz / 16 samples per block; everything counted in 500 Hz blocks is unchanged:
NCO mixer + integrate-and-dump -> FLL acquisition -> PLL tracking -> level learning -> correlator on the frame
start -> 96 soft bits -> descramble, Reed-Solomon RS(15,9) with soft (Chase) retries, CRC-8 -> timekeeper
(three agreeing frames set the clock; later frames discipline it; frames that disagree are refused).

Around it (`m_lftime_ecz.c`), following the owner's host simulator loop:
- plausibility before the clock sees a frame: date 2025..2045, and not (>= 2 RS symbols repaired at snr <= -3 dB);
- after the clock is set, a frame that cannot be decoded may confirm the time if it correlates with the frame the
  clock expects ("by the expected frame");
- deviation from the host simulator: BEFORE the first synchronisation only fully decoded frames count. With the
  simulator's rule a station sending wrong check bits got one miscorrected frame "confirmed" by its neighbours into
  a wrong time (test `host_eczas_bad_crc`). The owner's NUCLEO firmware behaves as this port does.

## 5. DCF77 decoder (own code)

Integer, non-coherent, written after the steps of the owner's float receiver (no code copied; no carrier loop,
no pseudo-random phase bits):
1. mix 1 kHz to 0, sum 80 samples, envelope = |I + jQ| per 10 ms;
2. second mark: envelope folded modulo 1 s (100 bins), the edge of the reduction found and interpolated;
3. per second: mean level in 10..90 ms, 110..190 ms, 300..900 ms -> bit 0 / 1 with a soft value 0..255;
   no reduction = minute marker (or a missing mark = erasure);
4. minute: 59 bits; checks: bit 0 = 0, bit 20 = 1, exactly one of CEST / CET, three even parities, BCD ranges,
   calendar date, weekday matches the date, year 2025..2045. An erased bit may be filled by its parity; a failing
   parity may flip one bit only if that bit was doubtful (soft < 96); at most 3 repairs per minute;
5. clock: a decoded minute sets the clock only when it is the previously decoded minute plus the minutes elapsed
   (two consecutive minutes); later minutes that disagree are refused and need the same agreement to step it;
6. leap second: with A2 set, the last minute of the hour has 61 seconds (second 59 is a 0, second 60 the marker);
   the UTC count repeats :59 during it. Flags: Z1 (summer time), A1 (zone change announced), A2 (leap second
   announced).

## 5a. DCF77 at the IF-DSP's audio level (the defect of 2026-12-06), and the gain search

**Defect** (seen by the main session on the shared QEMU machine, ICOM's IF-DSP program): `lftime sync dcf77` ended
`second marks not found, depth 0 %`, `lftime status` said `carrier tone -24 dBFS, C/N0 0 dB-Hz ... 0 seconds`, with
every gain setting, and no gain search started - although the speaker stream of the same receiver showed the marks
cleanly (carrier 100 %, marks 15 %, 100 / 200 ms, one second apart).

**Cause**: an overflow in the decoder, not the receiver. `find_phase()` (m_lftime_dcf.c) took the carrier level as
the sum of 60 values of the folded second in 32 bits. A value is 320 x 16 x the tone's peak amplitude, so the sum
wraps for a tone above 13 980 = **-7.4 dBFS**. ICOM's DSP program holds the tone on DCX_REC at **-6 dBFS peak**
(-9 dBFS RMS) with the AGC on, whatever the antenna level. The wrapped sum read as a carrier of -23 dBFS (printed
"-24"), lower than the marks' own level, so "depth 0 %" and never a second; the 1.2 s windows of the gain search
(64-bit sums) saw the marks at 85 % and rightly did not start. The rig's scenes and the reference recordings were
at -12 dBFS and lower, the speaker recording at -30 dBFS: all decoded. The first explanation (the AGC removes the
marks) was wrong; the "-24 dBFS / -20 dBFS" figures it was fitted to were the wrapped sum.

**Fix**: the two sums are 64 bits wide (the variance of the carrier window is limited to 32 bits instead of being
cut). Checked for the whole 16-bit range: tests `host_dcf_rec_level` (-50 dBFS ... full scale and a clipped tone:
marks after 3 s, time error under 1 ms) and `fw_dcf77_dsp_level` (the live case on the rig: -60 dBm, AGC slow,
RF 255, tone -6 dBFS, almost no noise; before the fix it printed exactly the lines above).

**Measured on ICOM's DSP program [P]** (image md5 `9c616742...`, stand-alone SHARC runner of the emulator project,
the words this module sends: USB, FIL3 `2082b060`, `27004a00`, word 13 for 76.5 kHz; input: a 1 kHz beat on the
receive IF keyed to 15 % for 100 / 200 ms each second; DCX_REC = SPORT7 B, left slot; right slot silent):

| setting | tone on DCX_REC L | the mark (10 ms RMS values, % of the carrier) |
|---|---|---|
| AGC slow `2300ff0c`, IF input -10 / -25 / -40 / -60 / -80 dBFS | -8.4 / -8.6 / -9.0 / -9.3 / -9.8 dBFS RMS | 15 % flat for the whole mark, edges within one value |
| the same, -100 dBFS (under the knee) | -17.9 dBFS RMS | 14 % |
| AGC mid `2300ff06` | -8.9 dBFS RMS | 15 % rising to 24 % over 200 ms |
| AGC fast `2300ff00` | -8.9 dBFS RMS | 14 % for 40 ms, then 28 / 47 / 75 / 95 %: gone after 90 ms |
| RF gain 96 with AGC slow `2300600c` | as RF 255 | as RF 255 |

So AGC slow passes the marks untouched, at any level above the knee; AGC fast does not. That agrees with the
speaker stream of the shared machine. Not measured: the knee in dBm at the antenna, AGC off (one run with RF 96
gave -3 dBFS RMS and marks of 27 %: clipping).

**Rig model** (`test_m_ifdsp.RxModel.agc_gain`, used by `test_m_lftime.Scene(dbm=...)`): fitted to the table: a
-6 dBFS peak tone above the knee (0.9 dB over 70 dB), gain down at once, up after a hold of 50 ms at 33 dB per
time constant of word 23; AGC off = maximum gain and clipping. Assumed, not measured: knee at -100 dBm, 0.3 dB per
RF-gain step. `RxModel.AGC_FLAT` is a different receiver, NOT ICOM's: -24 dBFS tone, 7.5 : 1 compression, release
1000 dB/s even at "slow", so that the marks are gone; the gain search is tested against it.

**Gain search** (kept; not needed and not started on ICOM's DSP program with AGC slow): for a receiver whose gain
control removes the marks.
The module judges every setting by the marks themselves, so it does not depend on a model of the receiver.
- The 10 ms envelope is looked at in windows of 1.2 s: carrier tone (dBFS, mean of the upper half of the values),
  depth of the deepest 50 ms against it (the transmitted marks give 85 %), and whether the upper half is as steady
  as a carrier (mean deviation under 15 %; noise alone has 18 % and does not start anything).
- Start: AGC slow, RF 255 (as before). A steady carrier whose marks are under 70 % in two windows in a row (2.4 s
  after the first second) starts the **search**.
- Pass 1: AGC fast with the shortest time constant (0.1 s: the worst case, and the gain settles within the 0.4 s
  left out after every change), RF gain 255, 224, 192, 160, 128, 112, 96, 80, 64, 48, 32, 16, 0 - one window each
  (1.6 s per step). The first setting with marks of 75 % or more is kept: the carrier is under the AGC's knee there
  and the receiver is linear. The decoder starts again with that setting.
- Pass 2, if no RF gain gave the marks or the carrier was lost (under -62 dBFS / not steady): the same steps with
  **AGC off** (word 00 bit 8 clear: `00400006`). A tone that clips has no marks either, so the same test finds
  the gain without clipping.
- End without success: in pass 1 the tone followed the RF gain down 25 dB and still shows no marks - the receiver
  is linear there, the marks are **not in the signal** (said so; this is also what a source without amplitude
  keying gives); or both passes ended. The receiver goes back to AGC slow / RF 255, decoding goes on, one more
  search after 30 s, then the normal time-out.
- After a found setting the windows go on; marks under 70 % again (the signal became stronger) continue the search
  downwards from the found step.
- Every step is printed (`lftime sync`) or logged (background), so the DSP's laws can be read off the console:
  ```
  lftime: gain: carrier tone -24 dBFS but second marks of 32 % only (AGC slow, RF 255): the receiver's AGC flattens them - RF gain search
  lftime: gain search: AGC fast (0.1 s), RF 255: carrier tone -24 dBFS, second marks 22 %
  lftime: gain search: AGC fast (0.1 s), RF 192: carrier tone -26 dBFS, second marks 22 %
  lftime: gain search: AGC fast (0.1 s), RF 160: carrier tone -28 dBFS, second marks 52 %
  lftime: gain search: AGC fast (0.1 s), RF 128: carrier tone -29 dBFS, second marks 81 %
  lftime: gain set: AGC fast (0.1 s), RF 128 - the receiver is linear there (carrier tone -29 dBFS, second marks 81 %); decoding starts again
  lftime: second marks found (depth 85 %)
  ```
  (rig model, -60 dBm; the search costs 9 s here, at most about 45 s for both passes).
- `lftime gain auto | off | <RF 0..255> [off|fast|mid|slow]`: `off` = no search (the former behaviour), a number
  = that fixed setting without a search (for measurements on the shared emulator), `auto` = the default.
- The operator's RF gain and AGC come back with the receiver (`mif_save` / `mif_restore`).

Not used: the S-meter word as the envelope (class-1 reply, 10-bit level, about 1000 replies per second can be read).
The emulator notes say its detector is a 20 ms power average with a peak hold that decays with the AGC time constant
in the emulator's own model, and "the real AGC / meter time laws" are listed there as not known; a held peak would
hide the marks the same way, and the reading is 5 steps per dB. AGC off alone (without the RF gain) clips: the notes
give -95 dBm = -0.4 dBFS rms for the model; that is why pass 2 searches the RF gain too.

## 6. Console and API

```
lftime dcf77|eczas start [seconds]   decode in the background (default 300 s, 0 = no limit)
lftime stop                          end it, receiver as before
lftime status                        carrier, frames / minutes, clock, last times of both sources
lftime sync dcf77|eczas [timeout s]  tune, wait for a confirmed time, set the RTC, receiver as before
                                     (default time-out eczas 120 s, dcf77 300 s; Ctrl-C ends it)
lftime delay [us]                    receive-path delay taken off the decoded time (default 0, not measured)
lftime gain auto|off|<RF> [agc]      DCF77: how the receiver's gain is set (section 5a; default auto)
```
The time-source selector uses the module too: `time source dcf77|eczas`, `time lf ...` (M_NTP.md "Long-wave
sources"; `lftime_sync_bg()`): a background run that sets the RTC when the time is confirmed. Every RTC write of this
module - typed or by the selector - is noted with `m_time_source_note(TSRC_DCF77 | TSRC_ECZAS, ...)` and steps the
time module's software clock (unless the chrony-style client runs).
Any console line other than `lftime ...` (for a run of the selector: also other than `time ...`) ends a background
decoding and gives the receiver back before that command runs. RE-RUN ALL does the same without text.

Example (emulation, e-CzasPL clean signal, receiver off before):
```
> lftime sync eczas 60
lftime: eczas (e-CzasPL, carrier 225000 Hz): receiver USB 224000 Hz FIL3 AGC slow, the carrier is a 1000 Hz tone
lftime: the receiver is busy while decoding; before: off (given back afterwards)
lftime: waiting for a confirmed time, at most 60 s (Ctrl-C ends it)
lftime: frame 2026-12-06 15:30:06 UTC (N 283295402), snr 21 dB, 0 symbols repaired: waits for agreement
lftime: frame 2026-12-06 15:30:09 UTC (N 283295403), snr 27 dB, 0 symbols repaired: waits for agreement
lftime: frame 2026-12-06 15:30:12 UTC (N 283295404), snr 20 dB, 0 symbols repaired: third agreeing frame - clock set
lftime: eczas time confirmed after 11.4 s
lftime: RTC set to 2026-12-06 15:30:15 (UTC 2026-12-06 15:30:15, RTC = UTC +0 min) at the start of that second
lftime: the RTC was 29345401 s behind
lftime: receiver given back: off
```
DCF77 prints `second marks found (depth 85 %)`, then per minute
`minute 2028-06-30 23:12:00 UTC (CEST, leap second announced), 0 bits repaired: waits for the next minute` and
`... follows the minute before - clock set`. Without a usable signal:
`lftime: TIME-OUT: no confirmed time from eczas within 6 s (frames: 0 good, ...): RTC not touched`.

The RTC holds UTC + `gps tz` minutes (the same setting and RTC path as module GPS: `m_gps_rtc_write(.., 0xAA)`);
the zone the station announces is shown and offered in the fix, it does not change `gps tz`.

API for a time-source selector (`m_lftime.h`):
```c
struct lftime_fix { uint32_t utc; uint32_t tick_ms; uint16_t sub_ms_err; uint8_t quality, flags; int8_t tz_h; uint8_t live; };
int  lftime_get(int src, struct lftime_fix *f);   /* src LFT_DCF77 = 1, LFT_ECZAS = 2; 1 = a confirmed time exists */
int  lftime_running(void);  int lftime_start(int src, uint32_t seconds);  void lftime_stop(void);
int  lftime_sync(int src, uint32_t timeout_s);    /* 0 = RTC set */
```
UTC now = `utc + (ms_now() - tick_ms) / 1000` (seconds since 2000-01-01 UTC). `live` = 1 only while that source is
being decoded with a confirmed clock; after it stops the fix stays (aged by the CPU clock). A source that never
confirmed a time gives 0 - a time-out or refused frames never produce a fix.

## 7. Timing

- Samples to CPU time: every finished 50 ms set is noticed with the CPU cycle counter; `cycle count - samples x 48000`
  is the clock offset plus the polling delay of that notice; the minimum of the last 32 notices is used.
- `lft_delay_us` (antenna -> audio sample: IF-DSP filters, FIL3, the DCX_REC path, SSIF) is subtracted.
  It is 0: NOT MEASURED. On the radio the decoded time will be late by that delay (expected to be milliseconds to a
  few tens of milliseconds) until it is measured (for instance against GPS PPS/RMC) and set with `lftime delay`.
- RTC: written so that its seconds register is written at the start of a UTC second (`lft_rtc_lead_us` 300, an
  estimate of the I2C time before that register).

What the emulation shows (the rig's audio wire has no receive-path delay; its I2C timing is a model):

| | host build of the decoders | firmware on the rig: `lftime_get` | RTC seconds register written after the true start of the second |
|---|---|---|---|
| e-CzasPL clean | -1.2 ms | -2.0 ms | 10.2 ms |
| e-CzasPL, noise 41 dB-Hz, tone 1014 Hz | - | - | 10.2 ms |
| DCF77 clean | 0.0 ms | -1.0 ms | 7.0 ms |
| IC-705 recording (ferrite antenna) | -0.003 s / +0.063 s against the file-name time (whole seconds) | | +0.062 s |

So the target of +-50 ms holds in emulation; the 7 to 10 ms of the RTC write is the rig's I2C model in front of the
seconds register and may differ on hardware. The e-CzasPL bias of about -1.2 ms is inherent in the taken-over core
(template ramp 16 ms against the transmitted 18.6 ms). The rig's RTC model does not restart its sub-second phase on a
write, so the tests check the instant of the write against the second written.

## 8. Signal definitions (for an RF-scene generator)

Reference implementation: `emu/diag/m_lftime_gen.py` (written from the published descriptions, not from the
decoders). Host UTC is taken as seconds since 2000-01-01 00:00:00 UTC (`unix - 946684800`), with fraction.

### `dcf77`
- Carrier 77 500.000 Hz, continuous, no phase modulation needed (the decoder ignores the phase).
- Each UTC second k = 0..58 of a minute begins with the carrier amplitude reduced to 15 % of full
  (step, or first-order with tau up to a few ms): 100 ms = bit 0, 200 ms = bit 1. Second 59: no reduction.
- The 59 bits sent during a minute give the legal time (CET = UTC+1 / CEST = UTC+2) of the minute that FOLLOWS:
  bit 0 = 0; 1..14 = 0 (any); 15 call bit 0; 16 A1 = 1 during the hour before a zone change; 17 Z1 = 1 CEST;
  18 Z2 = 1 CET; 19 A2 = 1 during the hour before a leap second; 20 = 1; 21..27 minute BCD (weights 1 2 4 8 10 20 40);
  28 even parity of 21..27; 29..34 hour BCD (1 2 4 8 10 20); 35 even parity of 29..34; 36..41 day of month BCD;
  42..44 weekday (1 = Monday .. 7 = Sunday, LSB first); 45..49 month BCD; 50..57 year in century BCD
  (1 2 4 8 10 20 40 80); 58 even parity of 36..57. All fields LSB first.
- CEST from 01:00 UTC on the last Sunday of March until 01:00 UTC on the last Sunday of October.
- Leap second (optional): the minute before it has 61 seconds: second 59 is a 100 ms mark (0), second 60 has none.

### `eczas`
- Carrier 225 000.000 Hz, constant amplitude, phase modulated.
- A time frame starts at every UTC second that is a multiple of 3 (frame start = second boundary). 96 bits at
  50 bit/s (20 ms each, 1.92 s), then idle carrier until the next slot.
- Bit 1 = idle carrier phase; bit 0 = phase retarded by 36 degrees. Every change is a linear phase ramp of 18.6 ms
  starting at the bit edge; before the first bit and after the last the phase is idle.
- Bits in the order sent: 0..15 = 0101...01 (0x5555); 16..23 = 0x60 MSB first; 24..26 = 1 0 1;
  27..56 = S29..S0, S = floor(UTC / 3 s) since 2000-01-01 (the number of the slot that begins with this frame);
  57 TZ0, 58 TZ1 (legal time ahead of UTC in hours: 1 CET, 2 CEST); 59 LS; 60 LSS; 61 TZC; 62 SK0; 63 SK1
  (all 0 normally); 64..87 Reed-Solomon; 88..95 CRC-8.
- Bits 27..63 are XORed with the 37 low bits of 0x0A47554D2B, MSB first, before RS and CRC are computed.
- RS(15,9) over GF(16), x^4 + x + 1, generator (x - a^1)...(x - a^6): the nine nibbles of bits 27..62 (MSB first,
  first nibble = coefficient of x^6, ... ninth = x^14), parity nibble k = coefficient of x^k at bits 64 + 4k.
- CRC-8, polynomial x^8 + x^2 + x + 1, start value 0, over bits 24..63 as sent, MSB first.

### As receiver audio (what the tests inject)
`sample = level x amp(t) x cos(2 pi (carrier - dial) t + phase(t) + phi0) + noise`, 16-bit; in the tests the tone is
-12 dBFS (level 0.25). The firmware tunes the dial itself (76 500 / 224 000 Hz); a scene should derive the tone
from the dial actually tuned.

## 9. Tests

`emu/diag/test_m_lftime.py` (suite `diag-m_lftime` in `test_all.sh`), 30 tests:
- `host_*` (13): the decoder sources compiled natively (`build/diag_lftime_ref/lft_host`) against the generator:
  frame bits against the reference encoder, clean, noise, tone offset, sparse frames and flags, wrong CRC / RS,
  wrong times (never accepted), DCF77 minute decoder (300 random minutes, single and double bit errors, repairs),
  missing second marks, bad parity, summer time, zone change, leap second.
- `ref_*` (3): against the owner's unchanged host simulators (`ecz_sim_ref`, `dcfminsim_ref`) on the generator's
  signal, and on the four IC-705 recordings of the reference repository: the port finds the same frames as the
  reference (12 / 8 / 1 / 1).
- `fw_*` (8): the image on the Unicorn rig: console, e-CzasPL sync and RTC, background decoding with the receiver on
  (state given back word for word), time-outs (RTC untouched, receiver as before), noise + offset, DCF77 sync with
  leap-second announcement, a recording through the firmware, CPU cost.
- `host_dcf_rec_level`, `fw_dcf77_dsp_level` (section 5a): the level ICOM's DSP program puts on DCX_REC (-6 dBFS
  peak, no noise to speak of, marks through the slow AGC): marks after 3 s, no gain search, RTC set; all levels up
  to a clipped tone on the host build.
- `fw_dcf77_*` against a receiver that removes the marks (`RxModel.AGC_FLAT`, 3 tests, section 5a):
  `fw_dcf77_gain_cmd` - `lftime gain off` ends "second marks not found", a fixed setting, the operator's RF gain /
  AGC given back; `fw_dcf77_agc` - -60 dBm, the search finds RF 112 with AGC fast, marks 85 %, RTC set;
  `fw_dcf77_agc_variants` - an RF-gain byte that does nothing with the AGC on (pass 2 finds AGC off / RF 128 without
  clipping), an AGC that keeps the marks (no search, nothing changed), -30 dBm (RF 16), a carrier without marks
  ("not in the signal", gain put back, time-out, RTC untouched).
- Nothing ran on a radio or on the shared QEMU machine; that machine needs RF-scene kinds `dcf77` and `eczas`
  (section 8).
- Receive-path delay (`lft_delay_us` = 0) and the I2C lead of the RTC write: not measured.
- The gain search (5a) ran against the rig's `AGC_FLAT` receiver only, which is not ICOM's DSP. On ICOM's program
  with AGC slow it should never start; if a line "lftime: gain: ... RF gain search" appears on the shared emulator,
  the envelope there differs from the table in 5a and should be captured (`audio rec <file.wav> <ms>`).
- The fixed decoder has not run on the shared emulator. The DSP figures of 5a are from the stand-alone runner, not
  from that machine (same DSP program, IF input instead of the RF scene).
- Receiver sensitivity and spurs at 77.5 and 225 kHz in row 0; whether the
  IF-DSP's audio path is phase-continuous enough for the e-CzasPL loop (the owner's recordings, made with the stock
  firmware's audio, decode).
- Frequency error of the radio's reference: the e-CzasPL carrier loop searches +-40 Hz (tested with +14 and +17 Hz);
  DCF77 is tested with +-20 Hz (its 10 ms sums lose level with the offset, first null at 100 Hz).
- The CPU share uses an assumed 2 cycles per instruction.
- The reference DCF77 simulator only decodes with `DCF_QUICK=1` and needs about 11 minutes; it is compared on
  decoded minutes only, not on timing.
- The reference e-CzasPL core (and so the port) can miss a clean frame directly after a false detection.

## 11. Taken-over code and licence

From `eczas/Firmware/src/core` of the reference repository (sq6emm/eCzasPL-TimeReceiver225kHz, commit cf12b5d):

| file here | from | changes |
|---|---|---|
| `m_lftime_ecz_cfg.h` | `eczas_cfg.h` | 8 kHz, 16 samples per block, FCY 8 MHz, `ecz_` name prefixes, 2 confirmations (three frames), `ECZ_YIELD` |
| `m_lftime_ecz_dsp.c/.h` | `dsp.c/.h` | per-sample constants rescaled by 10000/8000; integer square root in the correlator normalisation |
| `m_lftime_ecz_frame.c/.h` | `frame.c/.h` | integer SNR estimate; `ECZ_YIELD()` in the retry loop; logic unchanged |
| `m_lftime_ecz_tk.c/.h` | `timekeeper.c/.h` | include line only |
| `m_lftime_sintab.c` | `sintab.c` | none |

Each file carries a header naming its origin. `m_lftime_ecz.c`, `m_lftime_dcf.c`, `m_lftime.c` and the test files
are own code; the DCF77 decoder follows the method of the owner's `firmware/common/dcf.c` / `dcfbits.c`
(repository without a licence file, the owner's own code) without copying it.

```
MIT License

Copyright (c) 2024 e-CzasPL

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all
copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.
```
