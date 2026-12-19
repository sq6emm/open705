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
