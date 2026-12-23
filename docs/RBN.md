# CW skimmer and the Reverse Beacon Network

open705's CW decoder is a skimmer for the receiver's audio passband (at most 3 kHz): every CW signal found
there is decoded at once, one row per signal on the DIGI screen, and calling stations become spots on a
telnet port that the RBN Aggregator can read.

## What decodes what

- One shared front end (main/firmware/dg/cwnn.c): a 25 Hz-bin spectrogram of the 8 kS/s audio, a 20 ms
  frame. Every 2.5 s it scans for narrow keyed tones (8 s window); every 15 s it scans for wide keyed bands (30 s window:
  rain scatter, aurora).
- The neural reader (the network path of EMMdecoder, cwnn*.c) reads the first `digi cwst` stations
  (default 2, about 15 % of the A9 each).
- Every other narrow tone gets a cheap channel (dg/cwnn_skim.c): one instance of the classic decoder
  (digi_cw) fixed on that tone. A channel costs about 1.8 % of the A9 (3.4 M instructions a second, on the
  emulated A9). Up to `digi cwskim` channels (default 8, at most 16).
- Default load: 2 neural stations + 8 channels + the scans is about 50 % of the A9 when all are busy;
  one neural station and 8 channels about 35 %.
- Rows (dg/cwnn_rows.c, app/cwview.c): one per signal, by frequency. Each row shows the RF frequency
  (dial + offset), WPM, SNR and the newest text, scrolling left. A row is dimmed after 30 s of silence
  and goes after 2 minutes. Tap a row: the dial moves so that this station lands on the CW pitch, and its
  whole text is shown. Tap again: back to the rows.
- Console: `digi rows`, `digi stat`.

## Spots

A spot is made the way CW Skimmer makes them. In one signal's text a keyword comes first (CQ, TEST, FD,
SS, NA, UP, NCDXF, BEACON), then within the next 8 words the same callsign at least twice
("CQ CQ DE DL1ABC DL1ABC K").
- The call must have a callsign's shape: a digit, 4 to 10 characters, not a locator, not our own call.
- The frequency is the dial plus the tone's offset. The decoder's IQ is upper sideband whatever the
  receiver's mode, so this holds for CW and CW-R alike.
- The same call within 300 Hz is not spotted again for 10 minutes.
- A QSO without a keyword gives no spot.

False spots on EMMdecoder's comparison set (tools/cwnn/bench/spots_score.py): **0 spots on the 66
fragments without CW**. On the units with known calls, 30 of 39 spotted calls are among the known calls.
The other 9 are on the HF units, which hold 2-5 other stations whose calls are not in the reference
text. They are unverified, not known to be false.

## The telnet port (rtcore/rbn.c)

- Settings: MENU > Spots > "RBN feed (CW skimmer)" (key `rbnfeed`, off by default, can be switched on) and "RBN telnet port"
  (key `rbnport`, default 7300, CW Skimmer's default); both apply at once. The spotter is
  `mycall` (MENU > Spots); without mycall the port does not listen.
- Where: the radio's WLAN (station or access point), while the WLAN service runs. Up to 3 clients.
- Login, as CW Skimmer's telnet server does it:

      Please enter your callsign: SQ6EMM-1
      Hello SQ6EMM-1, this is the open705 CW skimmer of SQ6EMM.

      SQ6EMM-#>

- Spot line (CW Skimmer's fields):

      DX de SQ6EMM-#:  7025.8  DL1ABC       CW     3 dB  21 WPM  CQ      1240Z

  Source for the fields and their order: the RBN spot parser in rbn-lib 0.1.4
  (docs.rs/crate/rbn-lib/0.1.4/source/src/packet.rs). It reads
  `DX de <spotter>-#: <freq kHz> <call> <mode> <snr> dB <wpm> WPM <message> <hhmm>Z` with any spacing.
  The column widths follow the DX cluster convention.
  No official specification of CW Skimmer's exact column layout was found. Check against a real CW
  Skimmer before relying on fixed columns.
- Console: `rbn` (state, clients, lines sent, spots made / repeated).
- Test: fw-digi `t_rbn` (login, one spot with the right fields, no repeat, no spot for a QSO).

## Setting up the Aggregator (on a Windows PC)

The RBN takes spots only through its RBN Aggregator (reversebeacon.net). The Aggregator reads a CW
Skimmer / Skimmer Server telnet port and forwards the spots; its protocol to the RBN is not documented,
and open705 does not try to talk to the RBN servers itself.

1. On the radio: MENU > WLAN joins your network (station mode).
2. MENU > Spots: set your call, switch "RBN feed (CW skimmer)" on, and change "RBN telnet port" only if 7300 is
   not wanted.
3. Check with `rbn` on the console: "listening".
4. Note the radio's IP address (MENU > WLAN status).
5. In the RBN Aggregator, set the Skimmer telnet connection to the radio's address and port 7300
   instead of a local CW Skimmer. Use your callsign as the login.
6. The Aggregator shows the spots as they come and forwards them to the RBN.

Caveats:
- The RBN may expect genuine CW Skimmer software. The Aggregator may check the Skimmer version or
  behave differently with other sources. Ask the RBN team before feeding the network.
- Spot quality: the decoder makes no spots on the 66 fragments without CW of the benchmark. Real-band false
  calls are still possible (single-letter errors in a call that is repeated the same wrong way). Watch the first
  hours of spots before leaving it unattended.
- The decoder covers only the receiver's audio passband (at most 3 kHz), not a whole band segment like a
  wideband SDR skimmer.

## Later: the DV-DSP coprocessor

The C55x DV-DSP (own program, 8 Mbit/s link) could take the shared spectrogram and the cheap channels'
envelope detectors. The A9 would then keep the timing / character stages, the neural reader and the
rows. Not done: the split is only noted here.
