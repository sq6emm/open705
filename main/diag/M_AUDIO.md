# Module AUDIO - the audio path as the main CPU sees it

Code `main/diag/m_audio.h`, `m_audio.c` (stream), `m_audio_dsp.c` (DSP words), `m_audio_wav.c` (files),
`m_audio_cmd.c` (console + tests), `m_audio_page.c` (LCD page), `m_audio_rows.h` (test rows).
Emulation: `emu/diag/m_audio_rig.py`, `emu/diag/test_m_audio.py`.

Status: everything here was run in EMULATION ONLY (Unicorn rig). Nothing was heard on a radio and nothing
was run on the shared QEMU machine by this module. Sections 9 (audio with the IF-DSP module's receiver) and 10
(audio and the transmit module) were added when the module was merged into the tree with the other modules. Confidence marks: [H] read in the schematic or seen in
the stock code and reproduced by a model built independently of this code; [M] one source, or an
interpretation; [L] a guess.

## 1. Signal path

```
                     FPGA: MCLK 12.288 MHz, BCLK 64 fs, FRM 48 kHz (the CPU is slave on all of them)
                                         |
  RF -> ADC -> FPGA -> IF-DSP (SHARC ADSP-21478, IC202) -- I2C + PDN_CODEC1/2 + AFOS --> both codecs, amp
                         |   ^
        DCX_REC  (P2_10) |   | DCR_PLAY (P2_11)        SSIF0 of the RZ/A1H, 2 x 32-bit slots, 24-bit data
                         v   |
                      main CPU: DMAC ch 3 (receive) / ch 4 (transmit), ping-pong register sets

  IF-DSP DAX_DET1 -> IC251 AK4951 (speaker / mic codec) -> pin 20 -> IC271 TLV9002 -> IC273 TPA0211
        -> internal speaker, or [SP] jack J271 (the jack contact cuts the speaker and selects SE / BTL: analogue)
        HPL / HPR -> 4.7 ohm -> jack
  MIC J251 -> IC251 RIN1 -> DAR_MIC1 (right channel) -> IF-DSP     bias: Q251 / Q252 / IC261, level MICBS
  IF-DSP -> IC301 AK4951 (USB / Bluetooth codec):
        ROUT pin 19 -> C305 -> USB_AF (R311 22k is a load to ground, SM p81)  -> IC1191 PCM2901E -> USB hub port 4
        RIN1 <- USB_MOD <- IC1191            LOUT -> BT_AF, LIN1 <- BT_MOD (Bluetooth module, analogue)
```

What follows from it:

- **The main CPU controls no analogue audio part.** Both codecs, their I2C bus, their power-down pins and
  the amplifier shutdown (AFOS) hang on the IF-DSP. There is no mute pin, no amp enable and no codec
  register the CPU could write. Everything is a command word to the DSP. [H schematic]
- **MUDL is not a mute line** (it is the microphone UP / DN key line). [H]
- **MICBS** is a channel of DAC IC111 (strobe DMSTB). This module never writes it; it stays at zero. The
  transmit module owns it.
- **External speaker / phones detect** goes to the sub-CPU (PC14), not to the main CPU: report byte 0x35
  bit 0, asked with `FC 0B 0C FE`. `audio_extspk()` reads it. The switch-over itself is the jack contact. [H]
- **USB audio**: the PCM2901E is a stand-alone USB codec on hub port 4, powered from USB3R3V (= UPWS,
  P7_13), clocked by its own 12 MHz crystal X1191. Its audio is analogue to and from IC301. The main CPU's
  own USB function is a composite of two CDC-ACM ports (VID 0C26 PID 0036) and has no audio class; there
  is nothing to drive from firmware except the level words 51 (USB AF out) and the route. [H]

## 2. Pins and peripherals

| Pin | Net | Function | Use here |
|---|---|---|---|
| P2_8 | BCLK | SSISCK0 in | SSIF0 bit clock |
| P2_9 | FRM | SSIWS0 in | SSIF0 word clock, 48 kHz |
| P2_10 | DCX_REC | SSIRxD0 | DSP -> CPU |
| P2_11 | DCR_PLAY | SSITxD0 | CPU -> DSP |
| P2_6 | DCX_LAN (SM p85) | SSIRxD3 | not used: demodulated audio + scope packets |
| P7_10 | DCX_FMT (SM p85) | SSIRxD5 | not used: network audio |

(*) the two documents at hand name these two nets the other way round; open question 6.

Registers, all values those of the stock driver (`main/probes/audio_common/aud.c`, reused unchanged):
SSICR0 slave, 2 channels, 32-bit system word, 24-bit data (0x3C2B0033 running, 0x022B0030 stopped);
SCUX SSIPMD_CIM = 0x4101; module clocks STBCR11 (SSIF) and STBCR8 (SCUX).
DMAC ch 3 = SSIF0 receive: DMARS 0xE2, CHCFG 0x61122263. DMAC ch 4 = SSIF0 transmit: DMARS 0xE1,
CHCFG 0x6122226C. Both with REN | RSW | DEM: two register sets (N0 / N1) that alternate.
SSIFTDR is written 0 once before the DMA starts, exactly as the stock code does (see open question 2).

## 3. The stream (m_audio.c)

One set = 2400 frames = 50 ms (the stock driver uses shorter sets and an interrupt; this firmware has no
interrupts). `audio_poll()` is called from `bg_poll()`, that is from every bounded wait of the firmware.
For each channel it reads CHSTAT; on END / TC it takes the set that just finished (SR tells which set runs
now), clears with CHCTRL = 0x60, re-arms with CHCFG |= 0x41000000, then refills (transmit) or reads
(receive) the finished buffer. The pump has 50 ms to do that. Counters: `aud_rx_halves`, `aud_tx_halves`,
`aud_xruns` (same set twice = a set was missed), `aud_stalls`. The stream is declared stopped when a
channel is neither enabled nor finished, or when nothing finished for 300 ms (clocks lost).

Frame rate is measured from DMA progress against the CPU cycle counter (`audio_frame_rate()`), not from
edges on P2_9: the QEMU machine shows 96 kHz on that pin while it moves frames at 48 kHz.

**DCR_PLAY** (CPU -> DSP), per frame two 32-bit words:
- word 0 = playback to the speaker path. 8 kHz samples, `sample << 16`, one frame carries the sample, the
  next five are zero (zero stuffing x6, the stock recorder's format). [H stock code FUN_200ffe2c]
- word 1 = transmit modulation. **This module writes zero into it in every frame, always**; the tests check
  that on the wire.

**DCX_REC** (DSP -> CPU): L = receive audio before the AF volume, after the squelch; R = microphone /
transmit monitor (what the stock "voice TX" recorder stores). [M]
Capture: `AUD_CAP_8K` = L only, mean of 6 frames, 8 kHz mono (the stock recorder takes every 6th frame
without a filter; the mean costs 0.2 dB at 1 kHz and aliases less). `AUD_CAP_48K` = L and R, 16 bit.
Meters (`audio_levels_take`): peak, RMS in 0.1 dBFS, zero-crossing frequency of L, peak of what was sent.

## 4. Session, power, card

`audio_open()`: refused while the transmit module is on (`AUD_E_TX`, section 10); rails on (ref-counted
`rails_get`); then the DSP side - if the IF-DSP module's receiver is on, its session is used and nothing is
booted or sent (section 9); otherwise FPGA + IF-DSP boot (the code of `t_dsp.c` through `m_audio_glue.h`,
included at the end of that file), identity, receive defaults (USB, 7.074 MHz), mute word, volume words,
route word - then the stream. `audio_close()` undoes it in reverse and gives its rail reference back (the
rails go off unless the receiver holds them).
Errors: `AUD_E_*` with a text in `audio_why` (no word clock, command link, no DSP image -> tests SKIP,
stream stopped, aborted, file, bad argument).

**The SD card is never used while the rails are on** (the watchdog period that guards PWRS is shorter
than a card transfer can take). So a WAV is read completely into RAM before the session opens
(`AUDIO_PLAY_BASE` 0x20500000, up to 65 s at 8 kHz) and a capture is written after it closed
(`AUDIO_CAP_BASE` 0x20600000, header in front of the data). Limits: 65 s 8 kHz mono, 5 s 48 kHz stereo.

WAV in: RIFF, PCM tag 1, 16 bit, 1 or 2 channels, 8 / 16 / 24 / 48 kHz; other chunks are skipped; the first
channel is reduced to 8 kHz by the mean of rate / 8000 frames. WAV out: canonical 44-byte header.
The stock recorder writes `IC-705/Voice/YYYYMMDD/YYYYMMDD_hhmmss.wav` (8000 Hz, 1 ch, 16 bit) and
`IC-705/VoiceTx/voicetx1..8.wav`; such files should load, but none was at hand to try (question 7).

## 5. Command words to the IF-DSP

Sent through `dsplink.c` (its guard refuses every transmit-related word). Bytes are named 3..0 from the top.

| Word | Meaning | Used by | Conf. |
|---|---|---|---|
| 50 / 52 | byte 2 beep level, byte 1 side-tone level, byte 0 **AF volume 0..255**. Stock default 50 80 80 33 | `audio_set_volume`, `audio_set_beep_level` | H / word 52: L |
| 01 | bit 11 = AF gate (squelch open). 01841650 closed, 01841E50 open | `audio_set_mute` | H |
| 01 | bit 0 = receiver HOLD (level 0, no audio while set): the receiver module's - set around every change and while the PLL is unlocked, cleared once tuned and locked, on every band (M_IFDSP.md 4; corrects the older note "V/UHF signal path") | not touched | M |
| 02 | bits 9:8 output route: 1 = internal speaker; 2, 3 = the two "SP Jack Function" settings | `audio_set_route` | M |
| 44 | byte 2 = beep pitch in 10 Hz (0x64 = 1 kHz); 44000000 = off | `audio_beep` | H |
| 45 | 45 C0 xx 80 = say clip xx (1..63), one word per 96 ms; 45800000 = idle | `audio_say` | M |
| 51 | byte 2 / 1 beep and side-tone level (raw), byte 0 **USB AF (or IF) output level** through the curve at 0x202E0540: 0 -> 0, 0x80 -> 0x64, 0xFF -> 0x96. `51808064` = the 50 % default (FUN_2011b120, FUN_20060a84) | documented only | C |
| 01 | **bit 14 = USB AF gate**: receiver audio to IC301 ROUT -> USB_AF -> IC1191. Decided by FUN_2011b5dc, written by FUN_2011ac1c: 0 when the "USB present" flag (FUN_2012295c) is 0; with "USB AF SQL" off it is open whatever the squelch does; closed in transmit. 0 in the trace word 01 was copied from (`01841650`), 1 in the 145 MHz trace (`01845650 / 01845e50`) | `audio usb on\|off` -> `mif_usb_af()` | C for the CPU side; the effect in the DSP: not tried on a radio |
| 01 | bit 13 = "USB Output Select" (0 = AF; 1 taken as IF) | not touched (0) | M |
| 43, 58, 59 | CW side tone, transmit audio levels | not used (58 / 59 refused by the guard) | - |

**`audio usb on|off`** (2026-12-08). Why the USB sound card of the radio records silence with this firmware: word 01
was copied from a stock trace taken without USB, where ICOM's firmware keeps bit 14 clear. The command sets / clears
that one bit in every word 01 the receiver sends (mute, hold and retune keep it; it is taken away while the transmit
module has the DSP; with the receiver off it is stored and goes out at the next `ifdsp on`; off after every start of
the image). Receive direction only: no word 58 / 59, no bit of word 00, bit 13 stays 0. Wiring [SM]: IC301 pin 19
SPN/ROUT -> C305 -> R311 22k to ground (`p81 700 540 200 150`); USB_AF -> C1194 / C1195 -> IC1191 pins 12 / 13
VINL / VINR (`p87 180 420 180 240`). Test `usb_af` in `emu/diag/test_m_audio.py`. Whether ICOM's DSP program then
drives the codec is **not shown**: the emulator models no audio path to IC301. If the recording stays silent with
the bit set, the CPU side has nothing more (no PDN_CODEC2 / DAX_DET2 word was found); the next place is the SHARC program.

**Volume is a DSP parameter** (word 50 / 52 byte 0), there is no other AF level element. Per the
convention with the IF-DSP module, `audio_set_volume()` is only a thin wrapper that sends these two words.

**Shared words.** Word 01 also carries the receive state the IF-DSP module owns, and word 02 also carries
the FPGA boot-select field (bits 7, 5:4 must stay 0xA0 = "run") and mode-class bits. In a session of its own
this module builds both from fixed stock values (0x01841650, 0x020000A4) and changes only bit 11 / bits 9:8.
While the IF-DSP module's receiver is on it builds neither: see section 9.

The squelch is decided on the CPU and acts through word 01 bit 11; with the gate closed the DSP's own
beeps and clips are assumed to be still audible [L].

## 6. Console and LCD

```
audio status                    session, volume, mute, route, speaker plug, stream counters
audio on | off                  LCD page AUDIO (live session) / leave it, rails off
audio vol <0..255> | mute on|off | route <0..3> | beeplevel <0..255>
audio beep [hz 100..2550] [ms 10..5000]
audio say <n> [n ...]           clips 1..63, at most 16
audio tone [hz 50..3400] [ms] [peak 0..32767]      default 1000 Hz, 1000 ms, 8192
audio play <file.wav>
audio rec <file.wav> [ms] [48k]                    default 2000 ms, 8 kHz mono
audio meter [ms]                one line per 100 ms
audio frm                       P2_9 edge rate and DMA frame rate
run m_audio                     tests audlink, audtone, audrec (audrec writes /DIAG/AUDTEST.WAV)
page audio                      same as `audio on`
```
While the transmit module is on every `audio ...` line except `audio status` / `audio off` is refused (section 10).

Volume, mute, route and beep level are kept between sessions; without a session they only change the
stored value. Each command that needs the hardware opens and closes its own session (about 0.6 s of
boot) unless page AUDIO is shown, whose session it then shares.

Page AUDIO has the number INPUTS + 4 (GPS is INPUTS + 1, POWER + 2, TX + 3) and is NOT in the NEXT PAGE
cycle, which is result pages, SUB-CPU, INPUTS, GPS, first page. It is entered from the console only
(`audio on`, `page audio`; `page <n>` reaches the pages of the cycle only) and NEXT PAGE / POWER short
leaves it to the first page. Content: title with DSP version and frame rate, volume / mute / route, speaker
plug, two meters with bars (-60..0 dBFS), play state, stream counters, buttons VOL- VOL+ MUTE TONE BEEP.
Any console command other than `audio ...`, RE-RUN ALL and a CPU fault close the session; the main loop
opens it again while the page is still shown. If the session cannot be opened the page shows the reason
and does not retry until it is entered again - except when the reason was the transmit module: then the
session opens by itself once transmit is off. Row 4 says when the session is the receiver's (section 9).

## 7. What the shared QEMU machine should show

Not run by this module (the machine is operated by the main session only). Expected from reading
`qemu7300/qemu-machine/src` (ssif.c, dmac.c, sharc.c, ak4951.c) and `live_view.py`:

- The DMA setup is the stock one (REN, stock DMARS), so it should take the machine's "stream path". That
  path counts a period as N0TB / 8 frames and counts overruns when END is not cleared; with 50 ms sets the
  pump has ample time. CHSTAT END is bit 6 there, bit 5 in the manual; the pump tests both (0x60).
- `audio tone 1000 2000`: a 1 kHz tone on the speaker stream (TCP 50707, page `/audio` of live_view),
  level following the machine's playback law (gain about 0.2 at volume 64, 0.75 at 128). At the default
  volume 51 it is quiet: use `audio vol 128` first.
- `audio beep`, `audio say 1`: Icom's own DSP program produces them; the beep level drops at high volume.
- `audio mute on` silences receive audio; `audio rec` stores whatever the machine's receiver delivers.
- `audio frm` reports about 96000 Hz on P2_9 and about 48000 frames/s on the stream. That is the machine's
  pin model. `audio_open()` only needs edges on P2_9 (it starts the SSIF after the tenth edge, as the
  stock code does) and does not judge their rate, so the session opens there all the same.

## 8. Open questions / not verified

1. Whether the IF-DSP alone, after its boot and the words above, powers the codec and the amplifier
   (AFOS), i.e. whether anything is audible at all without further words the stock firmware sends.
2. Which wire slot carries playback. In the Unicorn rig the samples appear in the LEFT slot. The QEMU
   machine saw the stock firmware's playback on the RIGHT one, probably because SSIFTDR is written once
   before the DMA and that machine counts slots from TEN. The code follows the stock sequence exactly, so
   it should land where the stock one lands - but if it is off by one slot, playback would go to the
   transmit-modulation input. Harmless with no transmitter keyed - and the merged firmware, which has a
   transmit module, never has an audio session while that module is on (section 10) - but it must still be
   settled on the QEMU machine: STILL OPEN after the merge (the merge did not run on that machine).
   ANSWERED by module TXMOD (M_TXMOD.md 3), from the stock pump FUN_200ffe2c and from ICOM's DSP program run in the
   stand-alone SHARC runner: buffer word 0 = LEFT = playback (speaker), word 1 = RIGHT = transmit modulation, and the
   DSP uses the modulation slot only in transmit with the modulation bits and word 58 byte 1 non-zero. This module's
   word 0 is right. What stays unverified is the hardware alignment of the first DMA word (Unicorn rig only).
3. Whether the DSP mixes the playback slot to the speaker without a "play" command of its own.
4. Loudness taper of volume, and the true meaning of word 52 (sent as a twin of 50 because stock does).
5. Content of DCX_REC right channel in receive.
6. Net names of SSIF3 / SSIF5 (DCX_LAN vs DCX_FMT).
7. Extra chunks of the stock recorder's WAV files ("IC-705 Voice Recorder Data"); the loader skips
   unknown chunks, untested with a real file.
8. The whole module on the QEMU machine. The rig's QEMU-like configuration (real DSP handshakes, pin at
   96 kHz) passes, but that is still the Unicorn rig with the hw.py DMAC model, not the machine's dmac.c.
9. Clip numbers of word 45: the numbering is that of the DSP's flash data, no table exists yet.
10. Real-time margin of the polled pump on hardware: any firmware path that does not call `bg_poll()` for
    more than 50 ms while a session is open loses a set (counted, reported, not fatal).

## 9. Audio with the IF-DSP module's receiver (`ifdsp on ...`)

The receiver module (`m_ifdsp.c`, M_IFDSP.md) owns the DSP session and the whole parameter block, including the
words audio has bits in. So while the receiver is on (`mif_is_on()`), this module is a guest in its session
(`aud_dsp_kind` 2 = SHARED; 1 = OWN, a session it booted itself; `audio_shared()`):

| `audio ...` | SHARED: what happens | words on the command link |
|---|---|---|
| open a session (`tone`, `play`, `rec`, `meter`, `frm`, page AUDIO, tests) | no boot, no receive defaults, no word; a rail reference of its own; SSIF0 / DMA stream started | none |
| `vol <n>` | `mif_set_af(n)`: the receiver's AF setting. Bytes 2 / 1 follow the AF setting by the stock rule of the receiver module | 50, 52 |
| `mute on / off` | `mif_audio_gate()`: bit 11 of the receiver's current word 01, held closed until `mute off`; bit 0 (receiver hold) and the rest untouched; squelch service, retune and mode change do not open it | 01 |
| `route <1..3>` | `mif_set_route()`: bits 9:8 of the receiver's word 02; class and band bits untouched. `route 0` is refused | 02 |
| `beeplevel <n>` | only kept (used by the next OWN session): the receiver derives the beep level from the AF setting | none |
| `beep`, `say` | `mif_raw()`: through the receiver's guard, not kept in the block | 44 on / off; 45 ... 45800000 |
| close the session | stream stopped, rail reference back. The receiver stays on, exactly as it was | none |

- The values shown (`audio status`, page AUDIO) are the receiver's: they are taken over from it at every use,
  so `ifdsp af 100` and `audio vol 100` are the same setting. `audio vol / mute / route` act at once, also
  without an open audio session. Values typed while no receiver was on are not pushed into a receiver started
  later (`ifdsp on` starts with its own defaults: AF 51, route 1, gate by squelch).
- Nothing audio does can end the receiver: `m_audio_suspend()`, `audio off`, a failed open and leaving page
  AUDIO only stop the stream. `ifdsp off`, a test of group dsp / m_ifdsp or `tx on` end the receiver; each is a
  console line other than `audio ...`, which closes the audio session first (`m_audio_before_cmd`).
- OWN session (no receiver): as section 4 / 5. The boot is `maud_boot()` etc. in `m_audio_glue.h`, included
  once at the end of `t_dsp.c` beside the entry points of m_ifdsp and m_tx. (Before the merge `m_audio_dsp.c`
  compiled a second copy of `t_dsp.c` into itself; that no longer links - those entry points would exist
  twice - and it duplicated the saved port set.)
- Emulation test `ifdsp_shared` (test_m_audio.py): receiver on 145.5 MHz FM with the PLL locked (word 01 = 01841E50, word 02 =
  020001A2), then every row of the table with the exact words on the wire, page AUDIO, `audio off`; the latest
  word of every opcode except 50 / 52 equals the one before audio, no rail cycle, receiver still on and
  answering; after `ifdsp off` a tone boots its own session with the stock words.

Console lines to see it on the shared QEMU emulator (not run there by this merge):
```
ifdsp on 14100000 usb          receiver on; `band 14.1` for the RF path (the audio session is closed by any non-audio line)
band 14.1
audio status                   "the IF-DSP module's receiver is on ... audio uses ITS session"
audio vol 128                  "volume 128/255 set in the IF-DSP module's receiver"; ifdsp status then shows AF 128
audio tone 1000 2000           2 s of 1 kHz on DCR_PLAY over the running receiver; receive audio continues
audio mute on / audio mute off receive audio off / on; `ifdsp smeter`: "AF gate closed (audio mute on)"
audio frm                      FRM pin rate / DMA frame rate
ifdsp status                   still "on, 14100000 Hz USB FIL2 ...", the block unchanged except 50 / 52
```

## 10. Audio and the transmit module

DCR_PLAY carries two things: word 0 of a frame is playback, word 1 feeds the transmit modulator. Which WIRE slot
word 0 lands in on a radio is open question 2. Two independent measures make that question harmless:

1. **Word 1 is zero in every frame this module sends.** Both DMA buffers are cleared at the start of a stream and
   `tx_fill()` stores to even word indexes only. Test `txslot`: full-scale WAV, full-scale tone, recording with
   loud input on both receive slots, beep, page tone - the buffers are read out of RAM while they are being
   played (odd indexes all zero) and the wire is checked. In the plain rig the right slot is zero in every
   frame. In the QEMU-like rig configuration (FRM pin at 96 kHz) word 0 appears in the left or the right wire
   slot depending on the start instant of the session - one slot per session, never both; that is the pin
   model, and it is exactly why measure 2 exists.
2. **Audio never runs beside the transmit module** (decision: no coexistence - it could not be shown safe):
   - `audio_open()` returns `AUD_E_TX` while `m_tx_active()` (starting, set up or transmitting), for every
     caller: console, page, touch buttons, tests;
   - `tx on` calls `m_audio_suspend()` first: an open session (page AUDIO) is closed, the stream stopped, before
     the first transmit step. Page AUDIO then shows "no session ... the transmit module is on" and opens again
     by itself after `tx off`;
   - a console line `audio ...` that arrives while transmit is on: the transmit module ends transmit, as it
     does for every line other than `tx ...` (its own rule, unchanged), and the audio command is REFUSED
     ("the transmit module was on when this line arrived ... type the command again") - so one keystroke
     never turns a transmission into a playback. `audio status` and `audio off` are answered.
   Test `tx_exclusive` (rig of test_m_tx.py: PA model, armed): all of the above, with the number of frames on
   DCR_PLAY unchanged while transmit is on.

The transmit module's own modulation (its DSP words) is not part of this module and is unchanged.
Not covered: transmit by the tests of group tx (`run tx`, t_tx.c) - they are console lines, so an audio session
is closed before they start, and RE-RUN ALL suspends audio; they do not go through `m_tx_active()`.

With the IF-DSP module's receiver on (section 9), `tx on` borrows the receiver (M_TX.md 14): its AF gate is closed
for the whole transmission, audio commands through it answer "is with the transmit module", and after transmit the
gate opens again by the receiver's decision - a mute set here (`audio mute on`) is kept.
