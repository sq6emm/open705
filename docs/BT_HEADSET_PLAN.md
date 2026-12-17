# Bluetooth headset (HFP / HSP) for open705: findings and plan

Date 2026-12-16. Analysis only: no firmware was changed, nothing ran on the radio.
Marks: **[V]** verified (the schematic page or the function address is given), **[I]** inferred (the reason is given),
**[?]** unknown. Abbreviations: SM = the service manual (`tools/smview.sh`, PDF page numbers); stock = ICOM main firmware
1.40 (stock image, a local copy, at 0x20005000; decompilation in the local RE notes, not published); DSP words =
the IF-DSP word protocol (`dsp/ICOM_FINDINGS.md`, `docs/RX_CONTROL.md`). No ICOM code is copied here: the facts below are
addresses, register values and bit meanings only.

## 1. Audio path: analogue between the module and codec IC301, digital from there to the IF-DSP

```
IF-DSP SPORT1A DAX_DET2 -> IC301 SDTI -> IC301 LOUT (pin 20) -> C306 -> BT_AF  -> R1131 22k / R1137 2.2k -> C1131 -> IC1131 MIC_LN (pin 23)
IF-DSP SPORT0A DAR_MIC2 <- IC301 SDTO <- IC301 LIN1 (pin 7) <- BT_MOD <- R1135 10k <- C1136 <- IC1131 SP_LN (pin 31)
```

* **[V] SM p87:** the module IC1131 HRM1016 has an analogue interface only. MIC_LN/LP (pins 23/24) and SP_LN/LP (31/32) are
  wired. PCM_IN/OUT/CLK/SYNC (pins 65-68) are marked not connected (X). The module samples the radio's audio on its
  **microphone input** and sends it to the headset; it plays the headset's microphone on its **speaker output**.
  * BT_AF enters through the divider R1131 22 k / R1137 2.2 k (about -21 dB) and C1131.
  * SP_LN leaves through C1136 and R1135 10 k as BT_MOD. SP_LP goes through C1137 and R1136 100 Ω to ground.
  * The 600 dpi crop `out/sm/p87_410_420_40_30_600-87.png` shows the wiring: BT_AF turns up to R1131 and BT_MOD to R1135.
* **[V] SM p87:** the BT_AF and BT_MOD nets go "To MAIN UNIT 2/8 (IF-DSP)". **[V] SM p81:** BT_MOD goes to **IC301
  (AK4951) pin 7 LIN1**, and **IC301 pin 20 SPP/LOUT** goes through C306 to BT_AF (R312 22 k is a load to ground).
  USB_MOD/USB_AF use the right channel (RIN1, pin 19 ROUT) of the same codec. `dsp/SCHEMATIC_AUDIT.md` 3 agrees.
* **No analogue switch, mux or GPIO selects Bluetooth against the speaker or mic [V, SM p81/p87].** The module's
  audio is the left I2S channel of IC301. All routing is digital, inside the IF-DSP:
  * BT AF = DAX_DET2 slot 0 (L);
  * BT MOD = DAR_MIC2 slot 0 (L).
  The speaker (IC251, IC273) and the internal mic (IC251 RIN1) are separate parts.
* **[V, I]** IC301 is set up by the DSP over TWI SCL2/SDAT2 (ICOM's list: 00=C7 01=01 02=80 01=03 03=00 04=24 05=5B 06=0B
  07=00 0D/0E=91 12=80 13/14=18, `dsp/docs/ref/ak4951.md` 1). Our `dsp_rx` already sends the same list
  (`dsp/CONTRACT.md` "Codec IC301"). The line out is at 0 dB (2.26 Vpp at 0 dBFS), the input at MGAIN 0 dB.
  The electrical path is therefore live with our DSP program today **[I]**: board.inc writes slot 0 as zero.
* **[I]** The module's analogue gains (its microphone pre-amplifier, its speaker DAC level) are set by the module's own
  firmware. The CPU has no command for them that we know of.

## 2. How stock switches the audio to the headset

| step | evidence | what happens |
|---|---|---|
| headset connected | **[V]** FUN_200107b8(0) = "slot 0 address in 0x20387420+0x0E is not zero" (event 16 type 00) | everything below depends on it |
| speaker gate | **[V]** FUN_2011b5dc (word 01 refresh), st = 0x203E1B30 | if st+0x26C (headset audio active) is set or st+0x26F is set, and st+0x26E (AF Output = Headset & Speaker) is clear: word 01 bit 11 (speaker gate) = 0 and bit 12 = st+0x266 (tones only) |
| BT output gate | **[V]** same function | if st+0x26D is set: word 01 **bit 22 = 1** (tones into the BT output) and **bit 21 = the receive AF gate** (the same squelch/mute result as the speaker). If it is clear: FUN_2011acc8 clears bits 21 and 22 |
| BT level | **[V]** builder FUN_2011b120 (part_016 l.6337) | **word 52** = `52 | beep lvl | side-tone lvl | AF`. With Headset & Speaker (st+0x26C and st+0x26E == 1) it uses the speaker's values st+0x3BF / 0x369 / **0x38A** (the main AF). Otherwise it uses its own st+0x3C0 / 0x36A / **0x38B** |
| DSP side | **[V]** ICOM_FINDINGS 12.1 and 7 | word 52 byte 0 goes through law B (as word 50), gain 4.11, into DAX_DET2 slot 0. Word 01 bits 21/22 are gate and tones, bit 23 is the voice source |
| headset mic | **[V]** ICOM_FINDINGS 11.5 / 8.5 | TX audio = (MIC1 x (word 00 bit 2 ? 0 : 1) + **BT MOD** x (word 01 **bit 10** ? 0 : 1) + PLAY) x word 58 byte 0 / 128 + USB MOD ... **Word 00 bit 5** = take BT MOD instead of MIC1 for the TX audio and the VOX detector (`128f65`, `129502`; likely). Stock builds word 00 bits 5/2/1 from st+0x331..0x333 (`RX_CONTROL.md` 4.1) |
| SCO link on (request 1A) | **[V]** FUN_20012904 | headset connected, SCO down (0x20387420+0x28 bit 0 clear), and "wanted" (bt+7) or a rising edge in the activity array 0x20380084[0..4]. FUN_20012b64 fills that array: [0] = st+0x380 = receive AF gate open (squelch open), then beep, key and other sources (FUN_2000e7c8, FUN_20101398, FUN_200bfb80, FUN_2000e904; not decoded) |
| SCO link off (request 1B) | **[V]** FUN_200126e0 | no activity (FUN_200126ac), not transmitting, and one of: (a) a VS-3 (FUN_200108f8(0)) with Power Save (setting 0x445) and the 120 s timer expired, or (b) any headset with **Auto Disconnect** (0x461 = 1..10 s, table 0x20012C10) expired. Matches the Basic manual 8-21: "the SCO link is connected when the signal is received, a beep sounds, or there is a key operation" |
| request 35 b | **[V]** FUN_20012a0c sends it when its flag changes, b = !flag | the flag depends on TX (FUN_20200658), a mode-9 case and the serial-port function 0x449. **[?]** meaning, probably DV-data related, not audio |
| disconnect | **[V]** part_001 l.1739 | when reason 0x15 arrives and AF Output = Headset Only (0x443 == 0), a dialog asks "output from the speaker?". NO sets the volume to 0 (manual 10-3) |

**Not found [?]:** the stock code that *writes* st+0x26C..0x26F. Only readers and the init (0x200D3808) were located: no
immediate-offset store, no pointer literal and no Thumb form. The meanings above come from the readers and the manual.
No codec register write and no sub-CPU command is involved in the switch-over: the IC301 list is written only once, at
DSP start **[V]** (as far as the DSP trace shows). No GPIO is involved either, except the module's own lines.

Stock BT settings at 0x203EAA49 **[V offsets, I names]**:

| offset | setting | values / default | evidence |
|---|---|---|---|
| 0x441 | Bluetooth | | |
| 0x442 | Auto Connect | | |
| 0x443 | AF Output | 0 = Headset Only (the default) | FUN_200109d8, disconnect dialog |
| 0x444 | Headset Function Select | 0 Normal, 1 Microphone, 2 PTT | FUN_20010a78; strings 0x202EDA80.. |
| 0x445 | Power Save (VS-3) | | |
| 0x446 / 0x447 / 0x448 | sent as requests **09 / 0A / 24** and together as `18 a b c 00` | | FUN_20010c24 |
| 0x461 | Auto Disconnect | 0 = OFF | |
| 0x462 / 0x463 / 0x6CF / 0x6D0 | beep and side-tone levels, also those of the BT output | | FUN_2000e9d8 / 2000ea10 |

**Correction to `main/diag/M_BT.md`:** 0x446 is **One-Touch PTT**, not Power Save. FUN_201094E0 reads `0x446 == 1` as
one-touch. The manual's Icom-headset items in order are One-Touch PTT, PTT Beep and Custom Key Beep, so 09 = One-Touch PTT,
0A = PTT Beep and 24 = Custom Key Beep **[I]**. Power Save (0x445) never goes to the module: the CPU applies it through 1B.

## 3. Levels

* RX: word 52 byte 0 (law B, like the speaker). Stock uses a separate BT AF value st+0x38B with Headset Only and the main AF
  with Headset & Speaker **[V builder; I that the AF knob drives 0x38B in Headset Only mode]**. Word 52 bytes 2/1 =
  beep / side-tone level into the headset **[V]**.
* TX: **the same chain as the internal mic [V, DSP 128f0b]**. BT MOD is summed before the word 58 byte 0 mic gain and goes
  through the same compressor, band pass, modulator and ALC. No separate headset mic gain was found, neither in the DSP nor
  among the CPU strings **[I]**. The analogue BT_MOD level depends on the module and the headset **[?]**. Measure it.
* Stock defaults (manual 8-21): Bluetooth OFF, Auto Connect ON, AF Output Headset Only, Auto Disconnect OFF, Headset
  Function Normal; VS-3 settings Power Save OFF, One-Touch OFF, PTT Beep OFF.

## 4. PTT

* **[V] SM p87:** BTPTT = module **PIO[6] (pin 6)**, with R1138 100 k to ground. **SM p85:** it goes to the CPU as P5_6.
  **[V]** Stock FUN_20010a0c reads PPR5 (0xFCFE3214) **bit 6, active high**, only while a headset is connected. Its only
  caller is FUN_201095f8, the TX-request collector:
  * Without one-touch, BTPTT becomes **TX request bit 9**. It is suppressed when the mic-side bit 10 is set or the
    Headset Function rules say so.
  * With one-touch, FUN_20109514 works on BTPTT edges: press -> event 0x12/0x13 (TX on), next press -> 0x14 (TX off), via
    FUN_2000e6f4.
  * **One-touch is active when 0x446 == 1 OR the connected headset's record flag == 1 (FUN_200108f8(1)).** The manual says
    "when a headset (user supplied) is connected, [One-Touch PTT] is automatically turned ON", so **flag 1 = third-party
    headset [I]**. That tells us how a generic HFP button reaches the radio: the module turns the headset's button command
    (HSP AT+CKPD=200 or an HFP call-control command) into a **pulse on BTPTT**. A pulse has no release, so stock toggles.
    **[I strong; the exact pulse shape and which AT commands count are ?]**
* No module event for headset buttons is read by the PTT code **[V]**. Events 1E/21/22 (bd + 1 byte) are parsed and stored
  with no reader found. They are probably the VS-3 custom keys PLAY/FWD/RWD **[?]**. Event 19 = VS-3 battery **[I]**.
* VOX with the headset: the DSP's VOX detector runs on the selected TX audio source (word 00 bit 5 = BT MOD) **[I, likely
  from 129502]**. The CPU keys on class-0 bit 5 exactly as for the mic. The manual: Power Save is disabled while VOX is ON.
* Headset Function Select **[V manual 8-21, I code]**:
  * Normal = the audio of whichever PTT was pressed. BTPTT -> BT MOD (word 00 bit 5, MIC1 muted); MIC PTT -> MIC1.
  * Microphone = always BT MOD, both PTTs key.
  * PTT = always MIC1, both PTTs key.

## 5. Module capability

* **[V] board photo** `docs/BOARD_PHOTOS.md`: the can is marked FCC ID `VIYHRM101?`. The web shows FCC ID **VIYHRM1016**
  = Hosiden, Bluetooth module, granted 2017-02-10 ([fccid.io/VIY](https://fccid.io/VIY),
  [usermanual.wiki](https://usermanual.wiki/Hosiden/HRM1016/info)). The chip is not named in what could be read **[?]**.
* **[I]** The pin set (PIO[n], AIO, CAP_SENSE0-5, QSPI flash/SRAM, VREGENABLE, CHG_EXT, MIC_BIAS_A/B, SP_LP/LN) is that of
  a Qualcomm/CSR BlueCore audio SoC of the CSR867x family running ICOM's custom firmware. Such chips support HFP 1.6+
  with mSBC wideband speech, A2DP and so on. **Whether ICOM's firmware offers anything besides HFP, HSP and SPP is
  unknown.** The protocol knows profiles 0 HFP, 1 HSP, 2 SPP and 4 (list type 3: maybe a BLE or GATT kind) **[?]**.
* Wideband: irrelevant for the audio quality on our side. The audio passes the module's ADC/DAC and IC301 at 48 kHz, so
  mSBC (16 kHz) or CVSD (8 kHz) is the module's choice and is invisible to us **[I]**. It might show in the 0F/27 answers
  **[?]**.
* Firmware version: 0F answers 16 bytes; stock shows the first 4 characters as the "Bluetooth" version. The '1.12' in the
  QEMU/Unicorn models is invented. **No real 0F answer is recorded anywhere in the tree [?].** It is the first thing to read
  on the radio.

## 6. Pairing a third-party HFP headset (Shokz)

* Inquiry `02 00` (headsets). Results `02 bd6 cod3 name`, at most 10 kept, end `03`. Whether the module filters by class of
  device is **[?]**. Shokz headsets report major class Audio/Video (CoD around 0x240404). The model's VS-3 uses
  `04 04 24` (escaped LE). Show all results and let the user choose.
* Pair `05 bd cod` -> `06 bd type ...`. A modern headset uses SSP "Just Works" or numeric comparison (type 1). The answer
  is `06 00`. Older headsets ask for a PIN (type 0): `06 00 0000` is the common headset PIN. Result `05 00` = paired, then
  `0C` again. **[V protocol, from M_BT; ? whether Shokz gives type 1 or no 06 at all]**
* Connect `07 00 bd 03` (profile 0 = HFP, tail 03 from the menu, 01 from auto-connect) -> `07 st`, event `16 bd 00`. If HFP
  fails, try profile 1 (HSP).
* Auto-reconnect: `0E 00` returns the last headset. Stock sends `07 00 bd 01` at start when Auto Connect is set.
* **Pairings live in the module [V]**: the `0C` list holds up to 4 headsets + 4 data devices, and stock reads it at every
  start. The EEPROM keeps only the settings. The record flag that marks Icom against third-party headsets is in the `0C`
  record **[I]**: hfp/hsp bytes, ext, name "ICOM BT-...".

## 7. Our firmware today

* `main/firmware/rtcore/btsvc.c`, `bt_inc.c`, `btcfg.c`: power, INIT (0F, 12, 0C, 13, 01 01, 28 00), pairing reception, **SPP data link
  only** (one ext.h session, CI-V). There is no inquiry, no headset connect, no 1A/1B and no BTPTT.
* `main/firmware/rtcore/rx.c` build(): word 52 = a copy of word 50; word 01 base `0x01841650` (bit 10 = BT MOD muted; bits 21/22 clear);
  gate() handles bits 11 and 14 only.
* `main/firmware/rtcore/tx.c`: MICPTT P5_5 is sampled in the 1 kHz tick (mic_irq) with a 20 ms debounce. EV_KEY MICPTT goes to
  `rad_mic_ptt`, which keys only through the API lease with PTT source MIC. P5_6 is not read.
* **IF-DSP (ours) [V source]:**
  * `board.inc` usb_out writes DAX_DET2 **slot 0 = 0**: "word 52 channel, not driven".
  * `tx.inc` tx_inputs reads SPORT0A L (BT MOD) and **throws it away**. The mm=0 mix has MIC1, PLAY and USB MOD only.
  * Word 00 bit 5 and word 01 bit 10 are not implemented.
* Hook points:
  * receive: rx.c gate() and build() (bits 21/22, word 52);
  * transmit: tx.c source/key path (word 00 bits 5/2, word 01 bit 10, a new PTT source);
  * module side: btsvc.c (headset state machine, 1A/1B);
  * DSP: board.inc (slot 0 out), tx.inc (BT MOD in the mix and VOX).

## 8. Implementation plan

Steps in order; each is tested on the emulator before the next.

1. **IF-DSP (ifdsp agent):**
   * Output: DAX_DET2 slot 0 = receive audio x word 01 bit 21 (gate, 10 ms / 5 ms ramp as for bit 11) x law B[word 52
     byte 0] x 4.11, plus tones x bit 22. Clip at 0.999.
   * Input: SPORT0A L (BT MOD) into the mm=0 mix, x (word 01 bit 10 ? 0 : 1).
   * Word 00 bit 5: BT MOD replaces MIC1 as the source of the TX audio and of the VOX detector.
   * Add a debug read-back word with BT MOD peak/RMS (like E56/E57) so the level can be measured.
   * Contract entry in `dsp/CONTRACT.md`. Test with `sharc_run --ak` on the IC301 L stream (`SHARC_ST_BTAF` exists).
2. **rx.c:**
   * A `rx_bt_route(on, with_speaker)` call. With the headset audio on, set bits 21/22 (bit 21 follows the same
     sq_open/!muted as bit 11).
   * With Headset Only, clear bit 11 (keep 12 for beeps).
   * Word 52 byte 0 = its own `btaf` level (0..255; default = the AF value at connect), or the AF value with Headset &
     Speaker.
   * The night rule (start muted) applies to the headset too.
3. **tx.c:**
   * A new PTT source `O705_PTT_SRC_BT` (API minor bump; `docs/API.md`). It is read in the same 1 kHz tick as MICPTT:
     P5_6, PIBC5 bit 6 set like bit 5, 20 ms debounce, only while a headset is connected, ignored until seen low after
     connect.
   * Two modes:
     * *level*: press = key, release = unkey; same rules as the mic: refused unless pressed, unkeyed at release.
     * *toggle* (one-touch; forced for third-party headsets): each debounced rising edge toggles. A toggle-keyed TX
       **must** have a hard time-out: the existing `txtimeout` key (default lower, e.g. 3 min). It is also unkeyed on
       headset disconnect, SCO loss (event 1B/17), BT off, or a MIC PTT edge.
   * Every interlock of the mic path applies unchanged: lease, txenable, the band/power checks, TX ban state, PLL lock,
     SWR/PA protection.
   * Source routing per Headset Function: word 00 bit 5 and bit 2 (mute MIC1); word 01 bit 10 cleared only while the
     headset audio is used.
   * VOX on BT MOD needs only bit 5. The keying decision stays in tx.c.
4. **btsvc.c headset part:**
   * States HS_NONE / CONNECTING / CONNECTED(SCO on|off).
   * Inquiry 02 00 with a result list (10), cancel 04, pair 05/06 (SSP accept; PIN 0000 or btpin on a type 0 request),
     connect 07 00 bd 03 (HFP, then HSP 07 01 as fallback), disconnect 08 00 00 bd.
   * Auto-connect at INIT: 0E 00 then 07 00 bd 01, one try plus a retry after 30 s.
   * Events 16/17 drive the routing (rx/tx calls above).
   * 1A at connect and on activity (squelch opening, beep, key). 1B after Auto Disconnect (setting, default OFF = never).
   * Send `18` (the three settings) when event 18 asks. For third-party headsets: all 0.
   * Log events 19/1E/21/22/23 (unknown) for the radio test.
   * At most one headset and one data device: the module's own rule.
5. **MENU > Bluetooth > Headset (app agent, after menu.c is free):**
   * Search (list, tap = Pair + Connect), Paired list (connect / disconnect / delete 0D with a confirmation), Auto Connect,
     AF Output (Headset Only / Headset & Speaker), Headset Function (Normal / Microphone / PTT), PTT mode (Auto / Level /
     Toggle), BT AF level, Auto Disconnect (OFF, 1-10 s), Status (connected name, SCO on/off, BTPTT state).
   * New settings-store keys (`bths*`, EEPROM block S) following btcfg.c.
   * Status bar: a headset icon; "BT PTT" as the TX source.
6. **Emulator (`emu/diag/models/m_bt_model.py`, `emu/fw/test_fw_bt.py`):**
   * Add a third-party HFP peer (name "OpenComm", CoD 0x240404 as `04 04 24`, auth type 1).
   * Add an SCO state driven by 1A/1B, and BTPTT modes "level" and "pulse 100 ms".
   * Record the word 01/52/00 history from the DSP mock.
   * Tests:
     * connect -> bits 21/22 set, bit 11 cleared (Headset Only);
     * disconnect -> speaker back;
     * BTPTT level keys and unkeys;
     * a pulse toggles, the time-out unkeys, disconnect while keyed unkeys;
     * BTPTT ignored without a headset and with txenable off;
     * auto-connect at boot;
     * Auto Disconnect sends 1B;
     * no 10/0D without the user's action.
   * On the QEMU side (`bt_hrm1016.c`, owned by the live-emulator maintainers): the same SCO / PTT pulse property. Use only
     the main live emulator :8099.

## 9. Risks

* **Unintended transmission:** a toggle PTT driven by a headset button (a bump, a voice-assistant press) can key the
  radio and leave it keyed. Mitigation: the TX time-out, an on-screen TX indication, a beep in the headset at key/unkey
  (word 52 tones), and unkey on any link loss. Start with BT PTT **off** by default.
* The generic-headset button may not reach BTPTT at all (the module may only report an event, or may handle it
  internally). Then the headset can only be used with MIC PTT or VOX.
* Level mismatch: BT MOD may be far below or above the internal mic (module gain, -21 dB pad on BT_AF). It is the same
  word-58 gain, so switching sources may overdrive. A separate per-source gain in the DSP may be needed (ours, not stock's).
* SCO start-up latency (about 100-300 ms) clips the first syllables of RX after squelch opening. Stock accepts that. Auto
  Disconnect default OFF keeps SCO up and avoids it.
* RF: the module's 2.4 GHz emission near 2.4 GHz amateur and WLAN use; the module's supply on during TX at high power
  (stock does it; fine).
* Module behaviour beyond the stock-observed protocol is unverified (event 08 layout, replies to 09/0A/18/24/35). A wrong
  frame must never wedge btsvc: the time-outs exist.
* Coordination: rx.c / tx.c / btsvc.c / the DSP program / menu are owned by different agents. The word-01 bits must be set
  in one place only (rx.c gate()).

## 10. To try on the radio with the owner's headset

Use the diag image or `bt` console commands, with `bt mon on`. The steps are mostly read-only; the TX step only into the
Siglent with the pad, as the standing rule says.

1. `bt up`, `bt info`, `raw 27`: record the **real 0F and 27 answers** (firmware version).
2. `bt search headset` with the Shokz in pairing mode. Record the class of device and the name. Is it found with type 00?
3. `bt pair n`: auth type (06), with or without PIN; the `0C` record (type, hfp/hsp bytes, flag).
4. `bt connect n hfp`: events 07/16 (+ unknown ones); then `bt audio on` (1A) / `audio off` (1B) and their answers.
5. Press the headset's button: short, double, long. Watch BTPTT in `bt status` / P5_6 (pulse width, level or toggle) and
   any event frames. Repeat with the SCO link on and off, and with HSP (`connect n hsp`).
6. Audio, once the DSP slot-0 output exists: a tone on DAX_DET2 L -> hear it in the headset; speak into the headset ->
   read the BT MOD peak/RMS debug word; find the word-58 gain for full ALC at the normal mic level.
7. Disconnect by switching the headset off: record event 17's reason (stock tests 0x15). Then check auto-reconnect via
   `0E 00` / `07 00 bd 01`.
8. Only then, with the owner: BT PTT keying into the Siglent at minimum power, and the toggle time-out.
