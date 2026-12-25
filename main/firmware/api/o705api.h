/* open705 product firmware - RT-core <-> application API: message IDs, structs, error codes, version.
 *
 * Specification: docs/API.md (this header is its machine-readable half; the two change together).
 * Origin: docs/ARCH_LINUX_SPLIT.md 4 (sketch), docs/PRODUCT_FW_PLAN.md 2 (message set, M1 subset) and 11 (owner
 * decisions of 2026-12-09, D3: settings live ONLY in the radio's EEPROM, in a free block of their own).
 *
 * One message set, three transports (docs/API.md 5): in-chip rings (M1), USB CDC framing (M4), WLAN TCP (M4).
 * Every multi-byte field is little-endian. Every struct here is packed and has a fixed size (asserted below),
 * so the same bytes travel through a ring slot, a USB frame and a TCP stream.
 *
 * Rules that no message can change (docs/API.md 3):
 *   - the TX ban flag, the standard-band table (v19: a warning only, TX at any tunable frequency) and the protection thresholds are RT-core
 *     constants / RT-core-owned settings: there is no SET_* for them;
 *   - PTT is a lease with a heartbeat of at most 1000 ms; a missing heartbeat drops TX in the RT-core's timer IRQ;
 *   - every command gets exactly one ACK(seq, status); an unknown or malformed message gets ACK(seq, O705_EINVAL or
 *     O705_EUNKNOWN) and never a fault;
 *   - there is no raw EEPROM, QSPI or charger write message. Settings reach the EEPROM only through SETTINGS_PUT, and
 *     the RT-core's settings store writes only inside the open705 block (O705_EEP_CFG_*), never ICOM's calibration
 *     block or chip-ID block. M0 writes nothing to the EEPROM at all.
 */
#ifndef O705API_H
#define O705API_H
#include <stdint.h>

/* ---- version ------------------------------------------------------------------------------------------------- */
/* major: incompatible change (a struct or an ID changed meaning); minor: messages added. HELLO exchanges it;
 * a peer with another major gets ACK(O705_EVERSION) to everything but HELLO / CAPS. 0.x = draft (owner review). */
#define O705API_VERSION_MAJOR 0
#define O705API_VERSION_MINOR 9         /* 0.2 (M1): in-chip rings live, LCD back buffer, o705_state.flags, EV_BOOT twice;
                                         * 0.3 (M1.5): scope stream (STREAM_OPEN scope, SCOPE_CFG, EV_SCOPE records), panel keys /
                                         * knobs / touch events, CW keyer (SET_CW, EV_CW), Vin / Vd read-only (EV_POWER), the
                                         * in-chip clock word and sampling hook (api.h);
                                         * 0.4 (M2): transmit - TX_ARM / PTT / TX_HEARTBEAT / TX_ABORT live (TX_BUILD=1), EV_TX_STATE, refusal
                                         * reasons STATE / DSP / ABORT, o705_tx_arm.mode TUNE + rsv[0] = break-in delay, key MICPTT, keys txenable / txtimeout;
                                         * 0.5 (M2 step 2): TX_ARM modes USB / LSB / CW / CW-R / AM / FM, CW semi break-in (TX_HEARTBEAT while ARMED), EV_KEY MICPTT
                                         * live, o705_ptt.rsv = PTT source (O705_PTT_SRC_*);
                                         * 0.6 (v13): S-meter below the raw floor from PAVG (o705_meter.s_raw flags O705_SM_EXT / O705_SM_LE);
                                         * 0.7 (20261216v05): the Bluetooth headset - EV_KEY BTPTT, PTT source O705_PTT_SRC_BT, keys bths* (docs/API.md 17.2);
                                         * 0.8 (20261216, charge manager): o705_power 8 -> 32 bytes (Iin, Ibat, Icharge, pack, temperature, hold, clock),
                                         * enum o705_charge, O705_PWH_* (docs/API.md 18);
                                         * 0.9 (20261218, time sources): UTC sources NTP / DCF77 / ECZAS, TIME_OFFER (a measured UTC with
                                         * the RT-core ms instant it holds for), keys timesrc / ntpsrv / gpson / timestat .. (docs/API.md 19);
                                         * and (split / RIT / dTX / XFC): VFO_OP, EV_VFO, o705_set_freq.vfo / o705_set_mode.rsv[0]
                                         * = the unselected VFO, o705_state.vfo bits O705_SV_* (docs/API.md 20) */
#define O705API_VERSION       ((O705API_VERSION_MAJOR << 8) | O705API_VERSION_MINOR)

/* ---- message header ------------------------------------------------------------------------------------------ */
/* len  = whole message in bytes, header included (8 .. O705_MSG_MAX)
 * type = O705_MSG_* below; bit 15 set = sent by the RT-core (ACK and events), clear = sent by the application
 * seq  = sender's sequence number, +1 per message, wraps; an ACK carries the seq of the command it answers in its
 *        payload and its own seq in the header */
struct o705_hdr {
    uint16_t len;
    uint16_t type;
    uint32_t seq;
} __attribute__((packed));

#define O705_MSG_MAX      256u      /* one ring slot; the largest message (header + payload) */
#define O705_PAYLOAD_MAX  (O705_MSG_MAX - sizeof(struct o705_hdr))
#define O705_FROM_RT      0x8000u   /* type bit: RT-core -> application */

/* ---- message IDs ----------------------------------------------------------------------------------------------- */
/* groups by the high byte; M1 = needed by milestone M1 (PRODUCT_FW_PLAN 2.2, marked *), M2 / M3 / M4 = later */
enum o705_msg_type {
    /* session 0x00xx */
    O705_MSG_HELLO          = 0x0001,   /* M1  o705_hello                    -> ACK + EV_HELLO */
    O705_MSG_CAPS_GET       = 0x0002,   /* M1  (no payload)                  -> ACK + EV_CAPS */
    O705_MSG_LEASE          = 0x0003,   /* M4  o705_lease (in-chip: the app holds a permanent local lease) */
    O705_MSG_PING           = 0x0004,   /* M1  (no payload)                  -> ACK (transport check) */

    /* receiver 0x01xx */
    O705_MSG_SET_FREQ       = 0x0101,   /* M1  o705_set_freq   (the band follows the frequency: the RT-core owns the band table) */
    O705_MSG_SET_MODE       = 0x0102,   /* M1  o705_set_mode */
    O705_MSG_SET_PBT        = 0x0103,   /* M1  o705_set_pbt */
    O705_MSG_SET_AGC        = 0x0104,   /* M1  o705_set_u8     (enum o705_agc) */
    O705_MSG_SET_NB         = 0x0105,   /* M1  o705_set_u8     (0 off, 1..10 level) */
    O705_MSG_SET_NR         = 0x0106,   /* M1  o705_set_u8     (0 off, 1..15 level) */
    O705_MSG_SET_ATT        = 0x0107,   /* M1  o705_set_u8     (0 off, 1 on) */
    O705_MSG_SET_PREAMP     = 0x0108,   /* M1  o705_set_u8     (0 off, 1, 2) */
    O705_MSG_SET_SQL        = 0x0109,   /* M1  o705_set_u8     (0..255, 0 = open) */
    O705_MSG_SET_AF         = 0x010A,   /* M1  o705_set_u8     (0..255; 0 at every power-on: night rule) */
    O705_MSG_SET_RF         = 0x010B,   /* M1  o705_set_u8     (0..255 RF gain) */
    O705_MSG_SET_MUTE       = 0x010C,   /* M1  o705_set_u8     (0 unmuted, 1 muted) */
    O705_MSG_RX_START       = 0x0110,   /* M1  (no payload)    RF bring-up (PRODUCT_FW_PLAN 4.1 step 8); progress in EV_STATE */
    O705_MSG_RX_STOP        = 0x0111,   /* M1  (no payload) */
    O705_MSG_SET_CW         = 0x0120,   /* M1.5 o705_cw: keyer settings + practice on / off (side tone only: TX ban) */
    O705_MSG_VFO_OP         = 0x0130,   /* 0.9 o705_vfo_op: VFO A / B select, exchange, equalize, split, RIT, dTX, the shift, XFC, quick split */

    /* streams 0x02xx */
    O705_MSG_STREAM_OPEN    = 0x0201,   /* M1.5 scope, RX audio later, M3 IQ, M2 TX audio: o705_stream_open */
    O705_MSG_STREAM_CLOSE   = 0x0202,   /*     o705_set_u8 (ring id) */
    O705_MSG_SCOPE_CFG      = 0x0203,   /* M1.5 o705_scope_cfg: span code, averaging (kept while closed, used at the next open) */

    /* transmit 0x03xx (M2; refused with O705_EDENIED + o705_tx_reason while the ban flag is set) */
    O705_MSG_TX_ARM         = 0x0301,   /* M2  o705_tx_arm */
    O705_MSG_PTT            = 0x0302,   /* M2  o705_ptt */
    O705_MSG_TX_HEARTBEAT   = 0x0303,   /* M2  (no payload) */
    O705_MSG_TX_ABORT       = 0x0304,   /* M2  (no payload; never refused) */

    /* HMI 0x04xx */
    O705_MSG_LCD_FLIP       = 0x0401,   /* M1  o705_lcd_flip   (the app draws into its back buffer, the RT-core copies / flips) */
    O705_MSG_BACKLIGHT      = 0x0402,   /* M1  o705_set_u8     (0..255) */
    O705_MSG_LED            = 0x0403,   /* M1  o705_led */
    O705_MSG_BEEP           = 0x0404,   /*     o705_beep */
    O705_MSG_ACCEL          = 0x0405,   /* 20261220 o705_set_u8 op (O705_ACC_OP_*): the accelerometer (KX123) - run / stand-by / zero -> ACK + EV_ACCEL */
    O705_MSG_GNSS           = 0x0406,   /* 20261220 o705_set_u8 op (O705_GNSS_OP_*): hold the GPS receiver on (the GPS screen) / release / get -> ACK + EV_GNSS */

    /* system 0x05xx */
    O705_MSG_POWER_OFF      = 0x0501,   /* M1  (no payload; settings / state saved first) */
    O705_MSG_REBOOT_BL      = 0x0502,   /* M1  (no payload; watchdog reset into the bootloader) */
    O705_MSG_TIME_SET       = 0x0503,   /*     o705_time */
    O705_MSG_SETTINGS_GET   = 0x0504,   /* M1  o705_setting (value empty)  -> ACK + EV_SETTING */
    O705_MSG_SETTINGS_PUT   = 0x0505,   /* M1  o705_setting                -> ACK (stored in the EEPROM block from M1) */
    O705_MSG_SETTINGS_EXPORT= 0x0506,   /* M1  o705_path       (EEPROM block -> \OPEN705\RADIO.CFG, optional) */
    O705_MSG_SETTINGS_IMPORT= 0x0507,   /* M1  o705_path       (\OPEN705\RADIO.CFG -> EEPROM block, optional, confirm screen) */
    O705_MSG_SUB_UPDATE     = 0x0508,   /*     o705_sub_update */
    O705_MSG_TIME_OFFER     = 0x0509,   /* 0.9 o705_time_offer (a UTC the application measured: DCF77 / e-CzasPL) */
    O705_MSG_IMG_SAVE       = 0x050A,   /* 20261218 o705_img_save (in-chip only: a decoded picture -> \OPEN705\IMG\<prefix>nnnn.BMP, in the background) */

    /* RT-core -> application 0x80xx */
    O705_MSG_ACK            = 0x8000,   /* o705_ack */
    O705_EV_HELLO           = 0x8001,   /* o705_hello (RT-core's side) */
    O705_EV_CAPS            = 0x8002,   /* o705_caps */
    O705_EV_KEY             = 0x8010,   /* M1  o705_key */
    O705_EV_KNOB            = 0x8011,   /* M1  o705_knob */
    O705_EV_TOUCH           = 0x8012,   /* M1  o705_touch */
    O705_EV_METER           = 0x8020,   /* M1  o705_meter, 8..20 Hz */
    O705_EV_STATE           = 0x8021,   /* M1  o705_state, on change */
    O705_EV_TX_STATE        = 0x8022,   /* M2  o705_tx_state */
    O705_EV_FAULT           = 0x8023,   /* M1  o705_fault */
    O705_EV_POWER           = 0x8024,   /* M1  o705_power */
    O705_EV_GPS             = 0x8025,   /*     o705_gps */
    O705_EV_STREAM_XRUN     = 0x8026,   /* M1  o705_set_u8 (ring id) */
    O705_EV_SETTING         = 0x8027,   /* M1  o705_setting (answer to SETTINGS_GET) */
    O705_EV_BOOT            = 0x8028,   /* M0  o705_boot (start-up facts: bootloader, confirm result, settings source) */
    O705_EV_SCOPE           = 0x8029,   /* M1.5 o705_scope_frame: ONLY in the scope stream ring (O705_RING_SCOPE), never the event ring */
    O705_EV_CW              = 0x802A,   /* M1.5 o705_cw_ev: key down / up, decoded character (practice only) */
    O705_EV_VFO             = 0x802B,   /* 0.9 o705_vfo: the VFO pair, split, RIT / dTX, XFC, receive and transmit frequency, on change */
    O705_EV_ACCEL           = 0x802C,   /* 20261220 o705_accel: the answer to MSG_ACCEL (to the port that asked) */
    O705_EV_GNSS            = 0x802D,   /* 20261220 o705_gnss: the answer to MSG_GNSS (to the port that asked) */
};

/* ---- status codes (ACK.status) ---------------------------------------------------------------------------------- */
enum o705_status {
    O705_OK        = 0,
    O705_EINVAL    = 1,     /* malformed: length, field out of its declared range */
    O705_EUNKNOWN  = 2,     /* unknown message type */
    O705_EVERSION  = 3,     /* peer's major version differs (only HELLO / CAPS_GET are answered normally) */
    O705_ERANGE    = 4,     /* valid field, value outside what the radio can do (frequency not covered, ...) */
    O705_ESTATE    = 5,     /* not possible in this state (e.g. SET_FREQ while RX not started is stored, not refused;
                               STREAM_OPEN scope before RX runs is refused with this) */
    O705_EBUSY     = 6,     /* an operation of the same kind is still running */
    O705_ENOLEASE  = 7,     /* control message without the lease (external transports) */
    O705_EDENIED   = 8,     /* refused by an RT-core rule (TX ban, write outside the settings block, ...) */
    O705_EIO       = 9,     /* hardware / bus / card error */
    O705_ETIMEOUT  = 10,
    O705_ENOSPC    = 11,    /* settings block full, ring full */
    O705_ENOTIMPL  = 12,    /* known message, not implemented in this release (M0 answers most messages so) */
};

/* TX refusal reasons (ACK.detail of TX_ARM / PTT, o705_tx_state.reason) - PRODUCT_FW_PLAN 2.2 */
enum o705_tx_reason {
    O705_TXR_NONE = 0, O705_TXR_BAN, O705_TXR_BAND, O705_TXR_UNLOCK, O705_TXR_VD, O705_TXR_THML, O705_TXR_SWR,
    O705_TXR_ID, O705_TXR_TIMEOUT, O705_TXR_SUBCPU, O705_TXR_NOLEASE, O705_TXR_FAULT,
    O705_TXR_DSP, O705_TXR_STATE, O705_TXR_ABORT,    /* 0.4: IF-DSP (no 7E 00 transmit bit, TXERR, silent, a key word not taken); not armed / receiver not running; TX_ABORT */
};
#define O705_TXMODE_TUNE 0xFEu      /* 0.4: o705_tx_arm.mode = the carrier (TUNE); else an enum o705_mode (0.5: USB, LSB, CW, CWR, AM, FM = the receiver's mode) */
#define O705_KEY_MICPTT  0x30u      /* 0.4: EV_KEY code of the microphone PTT line (MICPTT P5_5, HIGH = pressed, SM p81 Q251 / R264): PRESS / RELEASE, 20 ms debounce;
                                     * a line that reads pressed at power-on is ignored until seen released (0.5) */
#define O705_PTT_SRC_SCREEN 0u      /* 0.5: o705_ptt.rsv - the on-screen key / the application */
#define O705_PTT_SRC_MIC    1u      /* 0.5: the mic PTT: refused unless it is pressed, un-keyed by the RT-core when it is released */
#define O705_PTT_SRC_EXT    2u      /* M4: an external session (USB / WLAN; rtcore/extport.c sets it on every PTT from outside) */
#define O705_PTT_SRC_BT     3u      /* 0.7: the Bluetooth headset's PTT (BTPTT P5_6): refused unless the headset PTT is active (level held / one-touch on),
                                     * un-keyed by the RT-core when it ends or the headset goes; hard time-out min(bthstot, txtimeout) */
#define O705_PTT_SRC_SEND   4u      /* 20261218v29: the [ALC/SEND] jack's SEND input (SENI P5_1): refused unless the jack is closed (debounced, seen open
                                     * since power-up, sendin=1), un-keyed by the RT-core when it opens; TRAS is not driven for it */
#define O705_KEY_SEND    0x32u      /* 20261218v29: EV_KEY of the SEND input (SENI P5_1 HIGH = TXIO pulled to ground, SM p80 / p85 / p88): PRESS when an
                                     * external switch closes it (20 ms; not while our own TRAS holds the line), RELEASE when it opens (50 ms) */
#define O705_KEY_MICUP   0x33u      /* 20261225: EV_KEY of the HM-243 keys (the MUDL ladder on AN6, rtcore/mickey.c: 30 ms debounce): UP / DN = PRESS, then */
#define O705_KEY_MICDN   0x34u      /* HOLD after 500 ms and again every 20 ms (micud=1, fast) or 40 ms (micud=0, slow) while held, RELEASE; A / B = PRESS, */
#define O705_KEY_MICA    0x35u      /* HOLD once at O705_KEY_HOLD_MS, RELEASE. None of them while the transmitter holds the radio or the mic PTT is pressed; */
#define O705_KEY_MICB    0x36u      /* a key down at power-on is ignored until the line was seen open. UP / DN HOLD: o705_key.rsv = the steps it stands
                                     * for (1..100: the repeats due since the last one, when a main-loop pass took longer than the repeat time) */
#define O705_KEY_BTPTT   0x31u    /* 0.7: EV_KEY of the headset PTT (BTPTT P5_6 = IC1131 PIO[6], HIGH = pressed, SM p85 / p87): PRESS when it asks for
                                     * transmit (held in level mode / toggled on in one-touch mode), RELEASE when it stops asking */

/* ---- enums used in payloads ------------------------------------------------------------------------------------- */
enum o705_mode { O705_MODE_LSB = 0, O705_MODE_USB, O705_MODE_AM, O705_MODE_CW, O705_MODE_RTTY, O705_MODE_FM, O705_MODE_WFM,
                 O705_MODE_CWR, O705_MODE_RTTYR, O705_MODE_DV, O705_MODE_LSBD, O705_MODE_USBD, O705_MODE_AMD, O705_MODE_FMD };
enum o705_agc  { O705_AGC_OFF = 0, O705_AGC_FAST, O705_AGC_MID, O705_AGC_SLOW };
enum o705_rx   { O705_RX_NOT_STARTED = 0, O705_RX_STARTING, O705_RX_RUNNING, O705_RX_HELD, O705_RX_UNLOCKED, O705_RX_FAILED };
enum o705_stream_kind { O705_STREAM_SCOPE = 1, O705_STREAM_RX_AUDIO, O705_STREAM_IQ, O705_STREAM_TX_AUDIO };
enum o705_key_action { O705_KEY_PRESS = 0, O705_KEY_HOLD, O705_KEY_RELEASE };
/* o705_key.code: POWER = 1 (PRESS = a short press 30 ms .. 1.5 s, sent on release; HOLD = held 2 s, sent while held; no RELEASE);
 * panel keys = O705_KEY_PANEL + bit of the sub-CPU key bitmap (docs/UI_PHYSICAL_KEYS.md: 0 TWIN PBT push, 1 MULTI push, 2 RIT,
 * 3 MENU, 4 AF/RF/SQL push, 5 CALL, 6 VOX, 7 FUNCTION, 8 M.SCOPE, 9 QUICK, 10 EXIT, 11 SPEECH, 12 AUTOTUNE, 13 SCAN, 14 MPAD,
 * 15 XFC): PRESS on the down edge, HOLD once after O705_KEY_HOLD_MS still down, RELEASE on the up edge (short = RELEASE without HOLD) */
#define O705_KEY_POWER    1u
#define O705_KEY_PANEL    0x10u
#define O705_KEY_HOLD_MS  600u
/* o705_knob.delta: MAIN = tuning steps (quadrature counts / dialdiv, the RT-core's setting), MULTI = detents (4 counts each),
 * AF (DIAL-B, AF/RF/SQL) and PBT (DIAL-A, TWIN PBT) = quadrature counts; positive = clockwise. RF: not on the IC-705 (unused). */
enum o705_knob_id { O705_KNOB_MAIN = 0, O705_KNOB_MULTI, O705_KNOB_AF, O705_KNOB_RF, O705_KNOB_PBT };
#define O705_FAULT_RX_RESTART 0x0100u  /* v08: EV_FAULT code: the RT-core restarted the receiver (addr = reason: 1 no scope frame 2 s, 2 reply flood, 3 6C not taken, 4 console; pc = start status) */
#define O705_NA16 0xFFFFu           /* a 16-bit reading the RT-core cannot give (o705_meter.iin_ma, o705_power.vin_mv / vd_mv) */
enum o705_settings_src { O705_SET_DEFAULTS = 0, O705_SET_EEPROM, O705_SET_IMPORTED };

/* ---- payloads --------------------------------------------------------------------------------------------------- */
struct o705_ack        { uint32_t seq; uint16_t status; uint16_t detail; } __attribute__((packed));          /* detail: e.g. o705_tx_reason */
struct o705_hello      { uint16_t api_version; uint16_t role; char build[32]; } __attribute__((packed));       /* role 0 = app, 1 = RT-core; build = header version text */
struct o705_caps       { uint32_t rx_lo_hz, rx_hi_hz; uint32_t flags; uint16_t api_version; uint8_t n_streams, rsv; } __attribute__((packed));
#define O705_CAP_RX     0x0001u     /* receiver available in this build (M0: 0) */
#define O705_CAP_TX     0x0002u     /* transmit path exists (M2); the ban flag is in EV_TX_STATE, not here */
#define O705_CAP_EEPCFG 0x0004u     /* settings store in the EEPROM block is active (from M1) */
#define O705_CAP_SCOPE  0x0008u     /* scope stream (our IF-DSP program's panorama frames) - M1.5 */
#define O705_CAP_STONE  0x0010u     /* the running IF-DSP program reported the CW side tone (7E 00 capability bit 7) - M1.5 */
#define O705_CAP_PANEL  0x0020u     /* panel keys / knobs / touch events - M1.5 */
#define O705_CAP_CW     0x0040u     /* CW keyer practice (SET_CW) - M1.5 */
struct o705_lease      { uint8_t ctrl; uint8_t rsv; uint16_t rsv2; uint32_t ttl_ms; } __attribute__((packed));
struct o705_set_u8     { uint8_t v; uint8_t rsv[3]; } __attribute__((packed));
struct o705_set_freq   { uint8_t vfo; uint8_t rsv[3]; uint32_t hz; } __attribute__((packed));                  /* 0.9: vfo 0 = the selected VFO (the dial),
                                                                                                                  * 1 = the unselected one (CI-V 25 00 / 01) */
struct o705_set_mode   { uint8_t mode; uint8_t filter; uint8_t rsv[2]; } __attribute__((packed));              /* filter 1..3 = FIL1..FIL3; 0.9: rsv[0] = vfo as
                                                                                                                  * o705_set_freq (1 = the unselected VFO), rsv[1] = 0 */
struct o705_set_pbt    { uint16_t width_hz; int16_t shift_hz; } __attribute__((packed));
struct o705_stream_open{ uint8_t kind; uint8_t ring_id; uint8_t format; uint8_t rsv; uint32_t rate; } __attribute__((packed));
/* scope (M1.5): STREAM_OPEN kind O705_STREAM_SCOPE, ring_id O705_RING_SCOPE, format O705_SCOPE_FMT_240, rate = frames a second
 * (10 / 20 / 30); a second STREAM_OPEN while open changes the rate. ESTATE while RX is not running (the stream closes by itself
 * when RX stops: EV_STATE flags lose O705_ST_SCOPE). Records = o705_hdr type O705_EV_SCOPE + o705_scope_frame, one a slot; a full
 * ring drops the frame and raises EV_STREAM_XRUN(ring id) at most once a second. */
#define O705_RING_SCOPE     1u
#define O705_SCOPE_FMT_240  1u
#define O705_SCOPE_BINS     240u
#define O705_SCOPE_SLOTS    8u
struct o705_scope_cfg  { uint8_t span; uint8_t avg; uint8_t rsv[2]; } __attribute__((packed));
/* span: 0..3 = 48 / 24 / 12 / 6 kHz, 4..8 = the wide path (240 bins over fs: 204.8 k / 512 k / 1.024 M / 3.072 M / 6.4512 MHz);
 * above 25 MHz the RT-core refuses codes above 5 (ERANGE: the IF window is ~1 MHz, SM p76). avg 0..8 (the DSP's averaging). */
struct o705_scope_frame{ uint32_t seq; uint8_t span; uint8_t flags; uint16_t nbins; uint8_t bins[O705_SCOPE_BINS]; } __attribute__((packed));
/* bins: 8 bit, (dBFS + 160) x 2, lower frequency first, bin 120 = the dial; flags bit 0 ADC overload, bit 1 averaging (the DSP's) */
/* CW keyer (M1.5, docs/CW_KEYER.md): the keyer core runs in the RT-core (KEY jack AN4 / AN5); practice = side tone only, NEVER a
 * transmitter (TX ban). The side tone is the IF-DSP's own (word 00 bit 21) when it reports capability bit 7 (O705_CAP_STONE), else
 * the beep oscillator (word 44). Fields as main/diag/cw_keyer.h struct cw_cfg; EINVAL outside its ranges. */
struct o705_cw         { uint8_t mode, wpm, weight, ratio, reverse, debounce_ms, practice, level_pct; uint16_t pitch_hz; uint8_t dot_mem, dash_mem; } __attribute__((packed));
struct o705_cw_ev      { uint8_t key; uint8_t ch; uint8_t practice; uint8_t tone; } __attribute__((packed));    /* ch 0 = none; tone 0 none, 1 beep, 2 DSP side tone */
struct o705_tx_arm     { uint32_t band_lo_hz, band_hi_hz; uint8_t power_max_pct; uint8_t mode; uint8_t rsv[2]; } __attribute__((packed));
/* 0.4: rsv[0] = CW break-in delay in 10 ms (0 = the keyer does not key the transmitter by itself), rsv[1] = 0. 0.5: with mode CW / CWR and
 * rsv[0] > 0 the paddle keys the transmitter from ARMED (semi break-in) while TX_HEARTBEAT renews the armed lease (1000 ms); un-keyed
 * rsv[0] x 10 ms after the last element */
struct o705_ptt        { uint8_t on; uint8_t rsv; uint16_t heartbeat_ms; } __attribute__((packed));            /* heartbeat_ms <= 1000 or EINVAL; rsv = O705_PTT_SRC_* (0.5; > 1 EINVAL) */
struct o705_lcd_flip   { uint16_t x, y, w, h; } __attribute__((packed));
struct o705_led        { uint8_t id; uint8_t on; uint8_t rsv[2]; } __attribute__((packed));
struct o705_beep       { uint16_t hz; uint16_t ms; } __attribute__((packed));
struct o705_time       { uint32_t unix_s; uint16_t ms; uint8_t source; uint8_t rsv; } __attribute__((packed));
/* one setting as the RADIO.CFG text line "key=value" (NUL terminated, at most 119 characters): the same text is stored
 * in the EEPROM block and in an export, so export / import is a copy. Keys owned by the RT-core (charger manager,
 * dialdiv, ...) are checked there; every other key is application data the RT-core stores without looking at it. */
#define O705_SETTING_MAX 120
struct o705_setting    { char kv[O705_SETTING_MAX]; } __attribute__((packed));
struct o705_path       { char path[64]; } __attribute__((packed));
struct o705_sub_update { uint32_t confirm_token; } __attribute__((packed));
struct o705_key        { uint16_t code; uint8_t action; uint8_t rsv; } __attribute__((packed));
struct o705_knob       { uint8_t id; uint8_t rsv; int16_t delta; } __attribute__((packed));
struct o705_touch      { uint16_t x, y; uint8_t down; uint8_t rsv[3]; } __attribute__((packed));    /* screen pixels; down 1 = pressed or
                                                                                                   * moved (every 40 ms while down), 0 = released (last x, y) */
struct o705_meter      { uint16_t s_raw; int16_t dbm_x10; uint16_t po_x10w, swr_x100, alc, id_ma, vd_mv, vin_mv, iin_ma; int16_t thml_x10c; } __attribute__((packed));
/* o705_meter.s_raw below O705_SM_FLOOR_RAW = the receiver's noise floor: dbm_x10 is then the floor value, shown as "<" (docs/SMETER_CAL.md) */
/* 0.6 (v13): s_raw bits 0..13 = the raw detector, bit 15 O705_SM_EXT = dbm_x10 is the level below the raw floor from the IF-DSP's PAVG
 * (debug word E0000010, self-calibrated offset), bit 14 O705_SM_LE = at the PAVG floor + 3 dB: show "<=" that value. Without EXT the M1 rule
 * (raw < O705_SM_FLOOR_RAW = "<=" the raw floor) stays. */
#define O705_SM_RAW_MASK 0x3FFFu
#define O705_SM_LE       0x4000u
#define O705_SM_EXT      0x8000u
#define O705_SM_FLOOR_RAW 30u
struct o705_state      { uint8_t rx; uint8_t band_row; uint8_t mode; uint8_t vfo; uint32_t hz; uint16_t flags; uint8_t filter; uint8_t why; } __attribute__((packed));
/* o705_state.band_row: index into the RT-core's band list (630 m = 0 .. 70 cm = 14), 0xFF = outside every amateur band;
 * o705_state.filter 1..3; o705_state.why = why RX failed (enum o705_rx_why) while rx == O705_RX_FAILED, else 0 */
#define O705_ST_MUTED    0x0001u    /* AF gate held closed (MUTE; also the night rule's start state) */
#define O705_ST_PRE1     0x0002u    /* pre-amplifier 1 */
#define O705_ST_PRE2     0x0004u    /* pre-amplifier 2 */
#define O705_ST_ATT      0x0008u    /* HF attenuator */
#define O705_ST_TUNED    0x0010u    /* the FPGA has its tuning word (sub-CPU answered) */
#define O705_ST_SQL_OPEN 0x0020u    /* squelch open */
#define O705_ST_NB       0x0040u
#define O705_ST_NR       0x0080u
#define O705_ST_AGC_MASK 0x0300u    /* enum o705_agc << 8 */
#define O705_ST_SCOPE    0x0400u    /* scope frames running (M1: not yet) */
#define O705_ST_TSQL     0x0800u    /* 20261218: receive tone squelch on (rxtone set, FM): the IF-DSP keeps the speaker closed unless the tone / code is heard */
#define O705_ST_TONE     0x1000u    /* 20261218: the selected CTCSS tone / DCS code is heard (IF-DSP class-A word bit 9) */
/* 0.9: o705_state.vfo = O705_SV_* bits (was 0 = A): the selected VFO, split, RIT, dTX, XFC and a 3-bit change count of the data that
 * EV_VFO carries (the unselected VFO, the shift): a client that does not take EV_VFO asks SETTINGS_GET "vfo" when the count moved */
#define O705_SV_B        0x01u      /* VFO B is the selected one (the dial) */
#define O705_SV_SPLIT    0x02u      /* split: receive on the selected VFO, transmit on the unselected one */
#define O705_SV_RIT      0x04u      /* RIT on: the receiver at dial + the shift */
#define O705_SV_DTX      0x08u      /* dTX on: the transmitter at its VFO + the shift */
#define O705_SV_XFC      0x10u      /* XFC held: the receiver listens on the transmit frequency */
#define O705_SV_GEN_SHIFT 5
enum o705_rx_why { O705_RXW_NONE = 0, O705_RXW_IMAGE, O705_RXW_RAILS, O705_RXW_FPGA, O705_RXW_DSP, O705_RXW_LINK, O705_RXW_RFPATH,
                   O705_RXW_SUBCPU };
struct o705_tx_state   { uint8_t state; uint8_t reason; uint8_t ban; uint8_t flags; } __attribute__((packed));   /* state 0 off, 1 armed, 2 on */
/* o705_tx_state.flags (v19, was rsv = 0): warnings about the TX frequency (while ON: the keyed one, else the tuned one) - NEVER a refusal
 * (owner 2026-12-14: transmit unlocked at any frequency the radio tunes; 20261218v29: except the aviation band 108-137 MHz while txair=0 -
 * refused with O705_TXR_BAND, see o705_tx_freq_class below) */
#define O705_TXF_OUTBAND 0x01u      /* outside the RT-core's table of standard amateur bands of the chosen region (key region: IARU R1 + Poland default, R2, R3, Japan; o705_hamb below) */
#define O705_TXF_NOLPF   0x02u      /* below 1.8 MHz: the radio has no transmit low-pass there (SM p.95) */
#define O705_TXF_PMR     0x04u      /* 20261218: a PMR446 channel (446.000 .. 446.200 MHz), keyed only with txpmr=1 (O705_TXR_BAND otherwise: the ONE refusal by
                                     * frequency, docs/PMR.md - licence-free PMR446 is for type-approved handhelds only), the power capped at 5 % */
#define O705_TXF_PAPROT  0x08u      /* 20261221: the power is below the operator's setting to protect the PA (4 m cap 60..68 MHz, or the drain current
                                     * guard: Id > 2.6 A for 200 ms reduced the power) - set while ON only */
/* 0.9: split / RIT / dTX / XFC (rtcore/vfo.c, docs/API.md 19). The RIT and dTX share ONE shift (as stock), -9999..+9999 Hz. */
struct o705_vfo_op     { uint8_t op; uint8_t v; uint8_t rsv[2]; int32_t val; } __attribute__((packed));
enum o705_vfo_opcode {
    O705_VOP_SELECT = 0,    /* v 0 = VFO A, 1 = VFO B the selected one (the dial shows it; a change exchanges the receiver with the other VFO) */
    O705_VOP_SWAP,          /* exchange the contents of VFO A and VFO B (frequency, mode, filter); the selection stays (CI-V 07 B0) */
    O705_VOP_EQUAL,         /* the unselected VFO = the selected one (CI-V 07 A0) */
    O705_VOP_SPLIT,         /* v 0 / 1 */
    O705_VOP_RIT,           /* v 0 / 1 */
    O705_VOP_DTX,           /* v 0 / 1 */
    O705_VOP_SHIFT,         /* val = the RIT / dTX shift in Hz, -9999..9999 (ERANGE outside) */
    O705_VOP_XFC,           /* v 1 = held, 0 = released: the receiver listens on the transmit frequency while held */
    O705_VOP_QSPLIT,        /* quick split: the unselected VFO = the selected one + val Hz (-9999000..9999000), split on */
};
struct o705_vfo        { uint8_t sel; uint8_t flags; uint8_t umode; uint8_t ufilter; uint32_t uhz; int16_t shift_hz; uint8_t gen; uint8_t rsv;
                         uint32_t rx_hz; uint32_t tx_hz; } __attribute__((packed));
/* sel 0 A / 1 B; flags = O705_SV_* without the count; umode / ufilter / uhz = the UNSELECTED VFO (the selected one = EV_STATE mode /
 * filter / hz); rx_hz = where the receiver listens (dial + RIT, or the transmit frequency while XFC is held), tx_hz = where the
 * transmitter keys (split: the unselected VFO, + the shift with dTX); gen = the change count of EV_STATE.vfo bits 5..7 (8 bit here) */
struct o705_fault      { uint16_t code; uint16_t rsv; uint32_t pc, addr; } __attribute__((packed));
struct o705_power      { uint8_t source; uint8_t pack; uint8_t level_pct; uint8_t charge; uint16_t vin_mv; uint16_t vd_mv;
                         /* 0.8 (20261216, the gated charge manager of main/firmware/rtcore/power.c): */
                         uint16_t iin_ma, ibat_ma, ichg_ma, ichg_set_ma, pack_mv, vbat_mv, temp_raw, hold, chg_min, limit_min;
                         uint8_t temp_state; uint8_t flags; uint8_t lowbat_s; uint8_t rsv; } __attribute__((packed));
/* M1.5: vin_mv = the DC jack (sub-CPU analog report VIN), vd_mv = the PA supply VDL (0.3: was rsv), both read only, O705_NA16 when
 * the sub-CPU gives no report. 0.8: source = O705_PSRC_* (0 none, 1..4 USB class of the MAX14656, 5 DC); pack = O705_PACK_* (0 none,
 * 1 low = BTVIN below 5.85 V, 2 pack); level_pct = the pack estimate (ICOM's BP-272 level table), 0xFF = no pack / not known;
 * charge = enum o705_charge; iin_ma = the charger's input current (BQ25703A ADC IIN, 50 mA steps, 10 mOhm shunt R10 || R11 SM p94),
 * ibat_ma = the pack's discharge current on the pack alone (ADC IDCHG, 256 mA steps), ichg_ma = the charge current (ADC ICHG, 64 mA
 * steps) while charging - each O705_NA16 when not valid (manager off, ADC not started, other supply situation); ichg_set_ma = the
 * charge current programmed (ICOM's table), 0 when not charging; pack_mv = BTVIN (AN7 x 8.986 mV), vbat_mv = the charger's ADC VBAT
 * (O705_NA16 = not known); temp_raw = the sub-CPU's TEMP (10 bit, RISES with the temperature, 1023 = divider not fed; no degrees:
 * the NTC's curve is not verified), temp_state 0 ok / 1 cold / 2 hot / 3 not fed / 0xFF no report; hold = O705_PWH_* (what keeps the
 * charge off now); chg_min / limit_min = the charge clock and ICOM's time limit (minutes). The RT-core sends it about once a second
 * and at every change of the charge state.
 * 20261221 (field use on battery; were rsv = 0): flags = O705_PWF_* (supply warnings, ICOM's limits - rtcore/power.c), lowbat_s = the seconds
 * left before the low-battery power-off while O705_PWF_LOWBAT is set (0xFF otherwise, or when the shutdown is switched off). */
#define O705_PWF_LOWBAT 0x01u       /* on the pack alone and BTVIN below count 0x2AB (6.14 V, stock FUN_2000c9b4): ICOM powers off after 30 s of it
                                     * (the count restarts while transmitting); released above count 0x30A (6.99 V) or when a supply appears */
#define O705_PWF_HIVOLT 0x02u       /* DC jack above ICOM's window: VIN 8-bit count > 0xD2 (15.86 V, stock FUN_2000c6cc; the manual: 13.8 V +-15 %)
                                     * - a warning (screen + log), no shutdown (ICOM's limit only stops the charge: O705_PWH_VIN) */
enum o705_charge { O705_CHG_OFF = 0, O705_CHG_IDLE, O705_CHG_WAIT, O705_CHG_PRE, O705_CHG_FAST, O705_CHG_FULL, O705_CHG_TIMEOUT, O705_CHG_FAULT };
/* OFF = the manager does not run (charger untouched / left inhibited); IDLE = no charge (no source / no pack / after FULL); WAIT = a guard
 * stops it (hold); PRE = the first phase (64 mA below 5.85 V); FAST = ICOM's current of the table; FULL = 8.32 V with < 65 mA;
 * TIMEOUT = ICOM's time limit (latched until the source or the pack goes); FAULT = the charger failed writes / lost its settings */
#define O705_PWH_NOSRC  0x0001u     /* no usable supply */
#define O705_PWH_NOBAT  0x0002u     /* no pack */
#define O705_PWH_HOT    0x0004u
#define O705_PWH_COLD   0x0008u
#define O705_PWH_NOTEMP 0x0010u     /* no temperature (divider not fed / no sub-CPU report) */
#define O705_PWH_VIN    0x0020u     /* DC outside ICOM's window (9.97 .. 15.86 V) */
#define O705_PWH_SENSE  0x0040u     /* BTVIN and BTSENC disagree */
#define O705_PWH_CHIP   0x0080u     /* charger does not answer / wrong id / fault */
#define O705_PWH_CHGOK  0x0100u     /* CHG_OK low although a source is there */
struct o705_gps        { uint8_t fix; uint8_t sats; uint16_t course_deg; uint32_t unix_s; int32_t lat_e7, lon_e7; uint16_t speed_kmh10; int16_t alt_m; } __attribute__((packed));   /* 20261218: EV_GPS once a second while the receiver has a position (fix 0 = lost); course 0xFFFF = unknown */
struct o705_boot       { int16_t confirm_result; uint8_t settings_src; uint8_t sd; uint32_t bl_version; uint32_t start_ms; char bl_text[32]; } __attribute__((packed));

_Static_assert(sizeof(struct o705_hdr) == 8, "o705_hdr");
_Static_assert(sizeof(struct o705_ack) == 8, "o705_ack");
_Static_assert(sizeof(struct o705_hello) == 36, "o705_hello");
_Static_assert(sizeof(struct o705_set_freq) == 8, "o705_set_freq");
_Static_assert(sizeof(struct o705_meter) == 20, "o705_meter");
_Static_assert(sizeof(struct o705_state) == 12, "o705_state");
/* 20261220 (v70): EV_STATE carries 4 more bytes after struct o705_state (16 in all; a reader of 12 bytes ignores them): the operator's
 * AF / RF gain / SQL 0..255 as the RT-core has them (set by the application, the API or CI-V 14 01..03), levels bit 0 = valid */
struct o705_state_lv { uint8_t af, rf, sql, levels; } __attribute__((packed));
_Static_assert(sizeof(struct o705_state_lv) == 4, "o705_state_lv");
_Static_assert(sizeof(struct o705_setting) == 120, "o705_setting");
_Static_assert(sizeof(struct o705_boot) == 44, "o705_boot");
_Static_assert(sizeof(struct o705_scope_cfg) == 4, "o705_scope_cfg");
_Static_assert(sizeof(struct o705_scope_frame) + sizeof(struct o705_hdr) == O705_MSG_MAX, "a scope frame fills one slot");
_Static_assert(sizeof(struct o705_cw) == 12, "o705_cw");
_Static_assert(sizeof(struct o705_cw_ev) == 4, "o705_cw_ev");
_Static_assert(sizeof(struct o705_power) == 32, "o705_power");      /* 0.8: 8 -> 32 */
_Static_assert(sizeof(struct o705_vfo_op) == 8, "o705_vfo_op");
_Static_assert(sizeof(struct o705_vfo) == 20, "o705_vfo");
_Static_assert(sizeof(struct o705_setting) + sizeof(struct o705_hdr) <= O705_MSG_MAX, "largest message fits a slot");

/* ---- in-chip ring (docs/API.md 5.1) ------------------------------------------------------------------------------ */
/* single producer, single consumer; slots of O705_MSG_MAX bytes; head written only by the producer, tail only by the
 * consumer; empty = head == tail, full = head - tail == n_slots. Area 0x20500000.. (PRODUCT_FW_PLAN 1.5). */
#define O705_RING_MAGIC 0x474E5252u     /* "RRNG" */
#define O705_RING_AREA  0x20500000u
struct o705_ring {
    uint32_t magic, n_slots, slot_size, flags;
    volatile uint32_t head, tail;
    uint32_t drops, rsv;
    /* uint8_t slot[n_slots][slot_size] follows */
};
_Static_assert(sizeof(struct o705_ring) == 32, "o705_ring");
/* M1 layout of the area (main/firmware/api/api.c): the application's command ring (app -> RT-core) and event ring (RT-core -> app),
 * then a second pair of the same kind for a second local client (the emulator tests; the M4 transports later use their
 * own). The ACK of a command goes back on the event ring of the pair it came from; the other events go to the app only. */
#define O705_CMD_SLOTS  16u
#define O705_EV_SLOTS   32u

/* ---- LCD (M1): the application draws RGB565 pixels into ITS back buffer, rows of O705_LCD_W, and sends LCD_FLIP(rect);
 * the RT-core copies that rectangle into the controller's front buffer. Nothing else of the LCD is the application's. */
#define O705_LCD_W      480u
#define O705_LCD_H      272u
#define O705_LCD_BACK   0x20940000u     /* back buffer (PRODUCT_FW_PLAN 1.5: 0x20900000.. front, then the app's back buffer) */

/* ---- settings store in the radio's EEPROM (owner decision D3, docs/API.md 6) -------------------------------------- */
/* Logical EEPROM offsets (ICOM's 256 KiB logical space, 64-byte logical pages interleaved over the two GT24C1024:
 * docs/EEPROM_PRODUCT_SETTINGS.md 1.1). Stock 1.40/1.41 never accesses logical 0x3D470..0x3FB3F (ibid. 1.5).
 * S = settings block: copy A on device 0x51 and copy B on device 0x53, memory 0xF400..0xFBFF each (8 x 256-byte pages; 20261216v04,
 * owner-approved: 2 KiB, it took the region of the never-used state block V, which is gone; 0xF400..0xF7FF before).
 * The RT-core's single EEPROM writer writes whole aligned 256-byte physical pages only, on devices 0x51 / 0x53 only,
 * and refuses every address outside S. Header: struct o705_eep_cfg_hdr. */
#define O705_EEP_CFG_LO     0x3E800u
#define O705_EEP_CFG_HI     0x3F7FFu            /* (20261216v04; 0x3EFFF before) */
#define O705_EEP_DEV_A      0x51u               /* IC705 (A16 = 1 half) */
#define O705_EEP_DEV_B      0x53u               /* IC706 */
#define O705_EEP_MEM_CFG    0xF400u             /* S on each device: 0xF400..0xFBFF */
#define O705_EEP_PAGE       256u                /* physical page = one write cycle (GT24C1024, tWR 5 ms) */
#define O705_EEP_CFG_COPY   0x800u              /* one S copy: 16-byte header + up to 2032 bytes of "key=value\n" (1008 before v04) */
#define O705_EEP_CFG_MAGIC  "O7CF"
#define O705_EEP_STOCK_FREE_LO 0x3D470u         /* no stock 1.40/1.41 access in [LO, HI] (EEPROM_PRODUCT_SETTINGS 1.5) */
#define O705_EEP_STOCK_FREE_HI 0x3FB3Fu
/* never written, never part of any open705 range (ICOM's data): */
#define O705_EEP_ICOM_CAL_LO  0x3FD00u          /* adjust / calibration block */
#define O705_EEP_ICOM_CAL_HI  0x3FE93u
#define O705_EEP_ICOM_ID_LO   0x3FF80u          /* chip-ID block: a mismatch makes ICOM rewrite the calibration */
#define O705_EEP_ICOM_ID_HI   0x3FFFFu
#define O705_EEP_TRV7_LO      0x3E000u          /* the owner's patched-TRV record: avoided too */
#define O705_EEP_TRV7_HI      0x3E06Fu
/* version = 1; flags bit 0 = "eeporig saved"; length = payload bytes; sequence +1 per commit (serial arithmetic);
 * crc = CRC-32 (zlib) over header bytes 0..11 then the payload. Bytes after the payload are 0xFF. */
struct o705_eep_cfg_hdr { char magic[4]; uint8_t version, flags; uint16_t length; uint32_t sequence; uint32_t crc; } __attribute__((packed));
_Static_assert(sizeof(struct o705_eep_cfg_hdr) == 16, "o705_eep_cfg_hdr");
/* the block lies inside stock's untouched range and clear of every ICOM record */
_Static_assert(O705_EEP_CFG_LO >= O705_EEP_STOCK_FREE_LO && O705_EEP_CFG_HI <= O705_EEP_STOCK_FREE_HI, "S in the stock-free range");
_Static_assert(O705_EEP_CFG_LO > O705_EEP_TRV7_HI && O705_EEP_CFG_HI < O705_EEP_ICOM_CAL_LO && O705_EEP_CFG_HI < O705_EEP_ICOM_ID_LO, "clear of ICOM / TRV7");

/* ---- M3 (docs/M3_PLAN.md WP0): the IQ stream ring and UTC ------------------------------------------------------------ */
/* IQ: STREAM_OPEN { kind O705_STREAM_IQ, ring_id O705_RING_IQ, format O705_IQ_FMT_MODE2, rate 12000 } (EINVAL for any other
 * ring / format / rate; ENOTIMPL when the running IF-DSP program does not report 7E 00 capability bit 2 = IQ stream; ESTATE while
 * RX is not running). STREAM_CLOSE(O705_RING_IQ). The ring is NOT slot based: a fixed area at O705_IQ_AREA (uncached, inside the
 * rings region) = struct o705_iqring then n_sets x set_words 32-bit words, exactly as the SSIF5 DMA delivered them (IF-DSP
 * CONTRACT 6.3.2 mode 2 groups of 8 words: the consumer deframes, digi_dfr_feed). Producer = RT-core (head_set, lost_sets,
 * epoch, words_total, t_ms[]), consumer = application (tail_set only). Sets count for ever (set index = counter % n_sets);
 * empty = head == tail; when the consumer is n_sets behind, the producer overwrites the oldest and advances tail itself
 * (lost_sets += 1). epoch +1 at every (re)start of the stream (rx_restart re-sends 7E 01): the consumer re-locks. t_ms[i] =
 * the RT-core's ms clock when set i % n_sets was completed. */
#define O705_RING_IQ        2u
#define O705_IQ_AREA        0x20600000u
#define O705_IQ_MAGIC       0x51494F37u     /* "7OIQ" */
#define O705_IQ_FMT_MODE2   2u              /* IF-DSP stream mode 2: decimated 12 kS/s, groups of 8 words (CONTRACT 6.3.2) */
#define O705_IQ_RATE        12000u
#define O705_IQ_SET_WORDS   4800u           /* one DMA set = 600 complex samples = 50 ms */
#define O705_IQ_SETS        16u             /* 800 ms of buffer */
#define O705_CAP_IQ         0x0080u         /* caps flag: the running IF-DSP program offers the IQ stream (7E 00 bit 2) */
struct o705_iqring {
    uint32_t magic, set_words, n_sets, fmt;
    volatile uint32_t head_set, tail_set, lost_sets, epoch, words_total;
    uint32_t rate, rsv[6];
    volatile uint32_t t_ms[O705_IQ_SETS];
    /* uint32_t data[n_sets][set_words] follows */
};
_Static_assert(sizeof(struct o705_iqring) == 128, "o705_iqring");
#define O705_IQ_DATA(r, set) ((const uint32_t *)((const uint8_t *)(r) + sizeof(struct o705_iqring)) + ((set) % O705_IQ_SETS) * O705_IQ_SET_WORDS)
#define O705_IQ_AREA_BYTES  (sizeof(struct o705_iqring) + O705_IQ_SETS * O705_IQ_SET_WORDS * 4u)
/* ---- wide IQ (docs/BANDWIDTH.md; rtcore/iqw.c): the FPGA OWN19 stream of 96 / 192 / 384 kS/s ------------------------------------ */
/* A fixed area behind the IQ ring: struct o705_iqwring, then line A's 16 sets of 4800 words (DCX_LAN, SSIF5), then line B's (DCX_FMT,
 * SSIF3), exactly as the DMA delivered them. Applications do not read the area themselves (the two lines start at different words):
 * iqw_open(mode, gain, pattern) / iqw_read(dst, max_frames) / iqw_gain / iqw_close (rtcore/rt.h), main loop context only.
 * iqw_read copies whole 48 kHz frames, oldest first: 2 words a frame in mode 1 (2 samples of int16 I, int16 Q), 4 words in mode 2
 * (4 samples of int16 I, Q) and in mode 3 (8 samples of int8 I, int8 Q); the little-endian memory image is I, Q, I, Q, ...
 * The header mirrors the state (read only). Exclusive with the 12 kS/s stream (O705_RING_IQ) for now. */
#define O705_IQW_AREA       0x2064C000u
#define O705_IQW_MAGIC      0x57514F37u     /* "7OQW" */
#define O705_IQW_SET_WORDS  4800u           /* one DMA set of a line = 50 ms */
#define O705_IQW_SETS       16u
struct o705_iqwring {
    uint32_t magic, set_words, n_sets;
    volatile uint32_t mode, rate, bits, lines, gain, state, epoch, frames, lost;    /* state: 0 closed, 1 synchronising, 2 running, 3 paused */
    uint32_t rsv[20];
    /* uint32_t line_a[n_sets][set_words], line_b[n_sets][set_words] follow */
};
_Static_assert(sizeof(struct o705_iqwring) == 128, "o705_iqwring");
_Static_assert(O705_IQW_AREA >= O705_IQ_AREA + O705_IQ_AREA_BYTES && O705_IQW_AREA + 128u + 2u * O705_IQW_SETS * O705_IQW_SET_WORDS * 4u <= 0x20700000u, "wide IQ rings inside the rings region");
/* UTC (api_utc_get, TIME_SET): source of the time; quality = 0 unknown .. 100 (RTC 1 s resolution = 10, decodes servo = its
 * confidence, GPS = 100). TIME_SET.source: O705_UTC_MANUAL or O705_UTC_DECODES (the decode-dt servo); others EINVAL.
 * 0.9: NTP (the RT-core's client over the WLAN station), DCF77 / ECZAS (the application's long-wave decoders, main/firmware/dg/dg_lf.c,
 * through TIME_OFFER). Which source may set the base: the selector in rtcore/utc.c (key timesrc, docs/API.md 19). */
enum o705_utc_src { O705_UTC_NONE = 0, O705_UTC_RTC, O705_UTC_MANUAL, O705_UTC_DECODES, O705_UTC_GPS, O705_UTC_NTP, O705_UTC_DCF77, O705_UTC_ECZAS,
                    O705_UTC_NSRC };
struct o705_utc        { uint32_t unix_s; uint16_t ms; uint8_t source; uint8_t quality; } __attribute__((packed));
_Static_assert(sizeof(struct o705_utc) == 8, "o705_utc");
/* TIME_OFFER (0.9): "UTC was unix_s.ms at the RT-core's ms clock at_ms" (api_time_ms(): the instant of the measurement, not of the
 * send - the command may wait a main-loop pass in the ring). source O705_UTC_DCF77 or O705_UTC_ECZAS, quality 1..100; unix_s >= 2025;
 * else EINVAL. The selector decides whether it becomes the base (ACK OK either way: the offer is recorded for the status keys). */
struct o705_time_offer { uint32_t unix_s; uint16_t ms; uint8_t source; uint8_t quality; uint32_t at_ms; } __attribute__((packed));
_Static_assert(sizeof(struct o705_time_offer) == 12, "o705_time_offer");
/* IMG_SAVE (20261218, the image decoders SSTV / WEFAX of main/firmware/dg): RGB565 pixels at addr (the decoder arena
 * 0x20700000..0x208FFFFF only), w x h; the RT-core writes them as a 24-bit BMP \OPEN705\IMG\<prefix><nnnn>.BMP (prefix 1..5 of A-Z 0-9,
 * nnnn the first free 0001..9999) a few rows a main-loop pass; the pixels must stay put until the log line "img: saved .." (about
 * 1 s). ACK OK = started; EBUSY a save running; ESTATE no SD card; EINVAL outside the arena / a bad prefix. Refused to external
 * sessions (an address).*/
struct o705_img_save { uint32_t addr; uint16_t w, h; char prefix[8]; } __attribute__((packed));
_Static_assert(sizeof(struct o705_img_save) == 16, "o705_img_save");
_Static_assert(sizeof(struct o705_time) == 8, "o705_time");

/* 20261218v29: the transmit class of a frequency - ONE table and ONE rule for the RT-core's gate (rtcore/tx.c ready(), the warning flags)
 * and for the application (rad_tx_class: the frequency's colour). The standard amateur bands (IARU Region 1 + Poland; v19 owner
 * decision: outside them a warning only), the aviation band 108..137 MHz (owner 2026-12-18: blocked unless the stored key txair=1, reason
 * O705_TXR_BAND), and the radio's tuning range (30 kHz .. 470 MHz, nothing outside). Pass the RADIO's transmit frequency (not a
 * transverter's display frequency).
 * 20261219 (owner: "the filter cuts it"): where the radio has NO transmit filter path the class is O705_TXC_NONE too (blocked for every
 * source). The transmit filters, verified in the service manual (IC-705_SM.pdf, PDF pages): RF UNIT (3/3) p.91 - the drive filters
 * "TXf:0.03~24.99MHz", "TXf:25~49.99MHz", "TXf:50~470MHz" (switched IC441 / IC442), "TX:0.03~25MHz", "TX:25~75MHz", and for the
 * V/UHF exciter "TXf:74.8~200MHz" (L413..L415) and "TXf=390~470MHz" (FI421 / FI422 TA1808A, switched by IC402 / IC431); block diagram
 * p.76 ("TX:HF/50MHz", "TX:144/430MHz Band"); FILTER UNIT p.95 - the HF PA low-pass bank 0.03~2, 2~4.7, 4.7~7.3, 7.3~14.35,
 * 14.35~21.45, 21.45~33 MHz; PA-A UNIT (1/3) p.92 "50M/70M(33~75MHz)". So: 0.03 .. 200 MHz and 390 .. 470 MHz have a path (below
 * 1.8 MHz the 0.03~2 MHz low-pass passes the 2nd harmonic: O705_TXF_NOLPF stays a warning, owner 2026-12-14); 200 .. 390 MHz has none.
 * 20261221 (radio 2026-12-20, fw v80, 100 %, Siglent via 50 dB pad: 32 MHz 8.18 W, 36 MHz 3.15 W, 40 MHz 0.00 W, 45 MHz 0.01 W, 50.1 MHz
 * 7.91 W): 37 .. 50 MHz has no USABLE drive filter either. SM p.91 component values: "TXf:25~49.99MHz" (TXF1S) = C444 120p / L445 0.27u /
 * C439 120p, then C445 100p, L441 0.15u || C446 100p (a series trap at 41.1 MHz), C447 220p, L442 0.22u || C448 39p (54.3 MHz), C449 120p:
 * an elliptic low pass, -3 dB at 33 MHz, -20 dB at 37, -40 dB at 40..50 MHz (ladder model, 50 ohm); "TXf:50~470MHz" (TXF2S) = C451 82p,
 * L443 0.27u + C452 56p to ground (41.0 MHz), C453 39p, L444 0.18u + C454 180p (28.0 MHz), C455 47p: a high pass, -11 dB at 45, -3 dB
 * at 47 MHz. Both put a zero on the IF (38.85 MHz) - the IF leak of the TX mixer is notched, and with it every carrier near it. ICOM's own
 * band table (tx_tab.c rows 20..22, 33..50 MHz) selects TXF1S there; ICOM's stock radio does not transmit there. So 37 .. 50 MHz is
 * O705_TXC_NONE like 200 .. 390 MHz (36 MHz still gave 3.15 W: allowed). */
#define O705_NOTXF_LO_HZ 200000000u        /* above this .. */
#define O705_NOTXF_HI_HZ 390000000u        /* .. and below this: no transmit filter path (SM p.91) */
#define O705_NOTXF_IF_LO_HZ 37000000u      /* 20261221: from this .. */
#define O705_NOTXF_IF_HI_HZ 50000000u      /* .. to below this: the drive filters' IF notch (SM p.91, measured 2026-12-20) */
#define O705_AIR_LO_HZ 108000000u
#define O705_AIR_HI_HZ 137000000u
#define O705_TXC_HAM     0          /* TX allowed, inside a standard amateur band */
#define O705_TXC_OUTSIDE 1          /* TX allowed outside the amateur bands (warned: O705_TXF_OUTBAND) */
#define O705_TXC_NONE    2          /* TX not possible there: the aviation band while locked, no transmit filter path (200..390 MHz), or outside the radio's range */
/* 20261222v93 (owner): the band plan is a choice - region 1 (IARU Region 1 + Poland: THE table above, unchanged, the default), 2 (IARU Region 2)
 * or 3 (IARU Region 3) or 4 (Japan, 2026-12-22), stored key `region` (MENU > Receiver > Band plan). Sources and every edge: docs/BANDPLANS.md. The class rule and the hard limits
 * (airband, no transmit filter, the IF notch, the range) do not depend on it - only the warning (O705_TXC_HAM or O705_TXC_OUTSIDE). */
struct o705_hband { uint32_t lo, hi; const char *name; };
static const struct o705_hband o705_hamb[] = {
    { 472000u, 479000u, "630m" }, { 1810000u, 2000000u, "160m" }, { 3500000u, 3800000u, "80m" }, { 5351500u, 5366500u, "60m" },
    { 7000000u, 7200000u, "40m" }, { 10100000u, 10150000u, "30m" }, { 14000000u, 14350000u, "20m" }, { 18068000u, 18168000u, "17m" },
    { 21000000u, 21450000u, "15m" }, { 24890000u, 24990000u, "12m" }, { 28000000u, 29700000u, "10m" }, { 50000000u, 52000000u, "6m" },
    { 70000000u, 70300000u, "4m" }, { 144000000u, 146000000u, "2m" }, { 430000000u, 440000000u, "70cm" } };
static const struct o705_hband o705_hamb_r2[] = {      /* IARU Region 2 (the Americas); no 4 m (70 MHz) allocation */
    { 472000u, 479000u, "630m" }, { 1800000u, 2000000u, "160m" }, { 3500000u, 4000000u, "80m" }, { 5351500u, 5366500u, "60m" },
    { 7000000u, 7300000u, "40m" }, { 10100000u, 10150000u, "30m" }, { 14000000u, 14350000u, "20m" }, { 18068000u, 18168000u, "17m" },
    { 21000000u, 21450000u, "15m" }, { 24890000u, 24990000u, "12m" }, { 28000000u, 29700000u, "10m" }, { 50000000u, 54000000u, "6m" },
    { 144000000u, 148000000u, "2m" }, { 420000000u, 450000000u, "70cm" } };
static const struct o705_hband o705_hamb_r3[] = {      /* IARU Region 3 (Asia, Oceania); no 4 m (70 MHz) allocation */
    { 472000u, 479000u, "630m" }, { 1800000u, 2000000u, "160m" }, { 3500000u, 3900000u, "80m" }, { 5351500u, 5366500u, "60m" },
    { 7000000u, 7200000u, "40m" }, { 10100000u, 10150000u, "30m" }, { 14000000u, 14350000u, "20m" }, { 18068000u, 18168000u, "17m" },
    { 21000000u, 21450000u, "15m" }, { 24890000u, 24990000u, "12m" }, { 28000000u, 29700000u, "10m" }, { 50000000u, 54000000u, "6m" },
    { 144000000u, 148000000u, "2m" }, { 430000000u, 440000000u, "70cm" } };
/* 2026-12-22 (owner): region 4 = Japan, the default on a radio whose bootloader is J-keyed (rtcore/boot.c bl_family, rtcore/tx.c). The MIC
 * notice on the use of amateur frequencies (Reiwa 5 MIC Notice No. 80, in force 2023-09-25, last amended by Reiwa 7 Notice No. 259 of
 * 2025-07-17) and the JARL band plan of 2025-07-17: 1.9 MHz and 3.5 / 3.8 MHz are SEGMENTS - the gaps between them are outside (warned).
 * No 5 MHz and no 4 m allocation in Japan; 4630 kHz is an emergency-only channel, not a band. Sources: docs/BANDPLANS.md. */
static const struct o705_hband o705_hamb_jp[] = {
    { 472000u, 479000u, "630m" }, { 1800000u, 1875000u, "160m" }, { 1907500u, 1912500u, "160m" },
    { 3500000u, 3580000u, "80m" }, { 3599000u, 3612000u, "80m" }, { 3662000u, 3687000u, "80m" },
    { 3702000u, 3716000u, "80m" }, { 3745000u, 3770000u, "80m" }, { 3791000u, 3805000u, "80m" },
    { 7000000u, 7200000u, "40m" }, { 10100000u, 10150000u, "30m" }, { 14000000u, 14350000u, "20m" }, { 18068000u, 18168000u, "17m" },
    { 21000000u, 21450000u, "15m" }, { 24890000u, 24990000u, "12m" }, { 28000000u, 29700000u, "10m" }, { 50000000u, 54000000u, "6m" },
    { 144000000u, 146000000u, "2m" }, { 430000000u, 440000000u, "70cm" } };
#define O705_REGION_MAX 4               /* the key region: 1 IARU R1, 2 IARU R2, 3 IARU R3, 4 Japan */
static inline const char *o705_region_name(int region)   /* the band plan's name in messages: "IARU R1" .. "IARU R3", "Japan" */
{ return region == 2 ? "IARU R2" : region == 3 ? "IARU R3" : region == 4 ? "Japan" : "IARU R1"; }
static inline const struct o705_hband *o705_hamtab(int region, unsigned *n)   /* the band table of a region (anything but 2 / 3 / 4 = region 1) */
{
    if (region == 2) { *n = sizeof o705_hamb_r2 / sizeof o705_hamb_r2[0]; return o705_hamb_r2; }
    if (region == 3) { *n = sizeof o705_hamb_r3 / sizeof o705_hamb_r3[0]; return o705_hamb_r3; }
    if (region == 4) { *n = sizeof o705_hamb_jp / sizeof o705_hamb_jp[0]; return o705_hamb_jp; }
    *n = sizeof o705_hamb / sizeof o705_hamb[0]; return o705_hamb;
}
static inline int o705_ham_of_r(uint32_t hz, int region)  /* index in o705_hamtab(region), -1 = outside every standard band of that region */
{ unsigned n; const struct o705_hband *t = o705_hamtab(region, &n); for (unsigned i = 0; i < n; i++) if (hz >= t[i].lo && hz <= t[i].hi) return (int)i; return -1; }
static inline int o705_ham_of(uint32_t hz) { return o705_ham_of_r(hz, 1); }   /* index in o705_hamb (region 1), -1 = outside every standard band */
static inline int o705_air_of(uint32_t hz) { return hz >= O705_AIR_LO_HZ && hz <= O705_AIR_HI_HZ; }
static inline int o705_notxf_of(uint32_t hz)   /* 20261219: no transmit filter path; 20261221: also the IF notch 37 .. 50 MHz */
{ return (hz > O705_NOTXF_LO_HZ && hz < O705_NOTXF_HI_HZ) || (hz >= O705_NOTXF_IF_LO_HZ && hz < O705_NOTXF_IF_HI_HZ); }
static inline int o705_notxf_if_of(uint32_t hz) { return hz >= O705_NOTXF_IF_LO_HZ && hz < O705_NOTXF_IF_HI_HZ; }
/* 20261219 (owner bug: tuned into 200-400 MHz on the radio, the PLL never locked, every 100 kHz step stalled the UI): the frequencies the
 * radio RECEIVES, as stock (0.030-199.999 MHz and 400-470 MHz) - ONE table for the RT-core (SET_FREQ / CI-V refuse the rest with ERANGE /
 * FA, the RIT / dTX / split clamps) and the application (the dial / MULTI jump the gap, a typed frequency in it is refused). Verified in
 * the service manual (IC-705_SM.pdf, PDF pages): block diagram p.76 - the receive paths "0~25MHz", "25~75MHz", "RX:75~225MHz" and
 * "RX:400~470MHz" behind the RF switch IC361; PA-A UNIT (2/3) p.93 - the V/UHF receive band-pass filters "74.8~108MHz", "108~200MHz"
 * (D1111..D1116) and "400~470MHz" (D1151..D1156). Between 200 and 400 MHz there is no receive filter and the LMX2571 first LO does not
 * lock (radio 2026-12-19: "rx: HELD (PLL not locked), 343800000 Hz FM"). */
#define O705_RX_LO_HZ     30000u
#define O705_RX_GAP_LO_HZ 199999999u        /* the last receivable Hz below the gap */
#define O705_RX_GAP_HI_HZ 400000000u        /* the first receivable Hz above it */
#define O705_RX_HI_HZ     470000000u
static inline int o705_rx_ok(uint32_t hz) { return hz >= O705_RX_LO_HZ && hz <= O705_RX_HI_HZ && (hz <= O705_RX_GAP_LO_HZ || hz >= O705_RX_GAP_HI_HZ); }
/* 20261220 (owner: P.AMP must not be usable at the lowest frequencies; docs/SMETER_CAL.md "P.AMP lockout"): below this DIAL frequency
 * P.AMP1 / P.AMP2 LOSE signal (HP 8642B sweep out/smcal_prelf.txt: PRE1 -11.7 dB @40 kHz ... -2.0 @80k, +0.5 @90k, +1.9 @100k; PRE2
 * -10.3 @40k, -0.4 @80k, +4.5 @100k). The RT-core refuses SET_PREAMP 1/2 below it (O705_EDENIED; CI-V 16 02 01/02 -> FA) and switches
 * an active P.AMP off when the dial goes below it (it does not come back by itself); the application's P.AMP key says so. */
#define O705_PRE_MIN_HZ   100000u
static inline uint32_t o705_rx_clamp(int64_t v)   /* the nearest receivable frequency (the gap: its nearer edge) */
{
    if (v < (int64_t)O705_RX_LO_HZ) return O705_RX_LO_HZ;
    if (v > (int64_t)O705_RX_HI_HZ) return O705_RX_HI_HZ;
    if (v > (int64_t)O705_RX_GAP_LO_HZ && v < (int64_t)O705_RX_GAP_HI_HZ) return v < 300000000 ? O705_RX_GAP_LO_HZ : O705_RX_GAP_HI_HZ;
    return (uint32_t)v;
}
static inline int o705_tx_freq_class_r(uint32_t hz, int air_unlocked, int region)   /* O705_TXC_*; air_unlocked = the key txair, region = the key region (1..4) */
{
    if (hz < 30000u || hz > 470000000u || o705_notxf_of(hz) || (!air_unlocked && o705_air_of(hz))) return O705_TXC_NONE;
    return o705_ham_of_r(hz, region) >= 0 ? O705_TXC_HAM : O705_TXC_OUTSIDE;
}
static inline int o705_tx_freq_class(uint32_t hz, int air_unlocked) { return o705_tx_freq_class_r(hz, air_unlocked, 1); }   /* (region 1: as before v93) */
/* ---- 20261218 (API 0.9 addition: APRS / D-PRS; generic for FreeDV and any CPU-made transmit signal): the TRANSMIT SAMPLE STREAM (docs/API.md 22).
 * STREAM_OPEN { kind O705_STREAM_TX_AUDIO, ring_id O705_RING_TXA, format O705_TXA_FMT_*, rate 8000 | 12000 | 16000 | 24000 | 48000 }
 * (EINVAL otherwise; ESTATE while keyed): the ring at O705_TXA_AREA is reset (head = tail = eos = 0) and, until STREAM_CLOSE(O705_RING_TXA),
 * EVERY key-up in a voice mode (USB / LSB / AM / FM and the data modes) takes its modulation from this ring instead of the microphone:
 *   O705_TXA_FMT_AUDIO   int16 PCM = the AUDIO of the mode's normal modulator (IF-DSP 7E 02 01 00: DCR_PLAY L, unity: 32767 = full
 *                        drive = the microphone path's full scale; SSB / AM / FM filters, pre-emphasis and limits of the mode apply)
 *   O705_TXA_FMT_FMFREQ  int16 = the instantaneous FREQUENCY in Hz (FM only, else the key-up is refused EDENIED / STATE): the RT-core
 *                        integrates it into the FM baseband z = 0.37733 exp(j phi) (the IF-DSP's own FM carrier level, so the RF power is the
 *                        TX power setting) sent as IQ (7E 02 02 00: limiter and RF ramp only) - DC coupled, exact deviation: AFSK, GMSK, FSK.
 * Producer = the application (writes data[head % n], then head; eos = 1 after the last sample of a transmission), consumer = the RT-core
 * (tail, played, underruns). Rates below 48 kS/s are interpolated linearly. Underrun rule: an empty ring while keyed sends silence
 * (AUDIO 0, FMFREQ 0 Hz = the plain carrier) and counts underruns; an empty ring with eos set UN-KEYS (EV_TX_STATE back to ARMED,
 * reason 0): a burst (a packet) ends by itself. Every transmit gate applies unchanged (txenable, the inhibits, time-out, lease, ...).
 * The ring keeps its content across STREAM_OPEN only if the format and rate are the same and keep=1 (o705_stream_open.rsv bit 0). */
#define O705_RING_TXA       3u
#define O705_TXA_AREA       0x20580000u
#define O705_TXA_MAGIC      0x41545837u     /* "7XTA" */
#define O705_TXA_FMT_AUDIO  1u
#define O705_TXA_FMT_FMFREQ 2u
#define O705_TXA_SAMPLES    65536u          /* int16 slots (1.37 s at 48 kS/s, 8.2 s at 8 kS/s) */
struct o705_txaring {
    uint32_t magic, fmt, rate, n;
    volatile uint32_t head, eos;            /* application */
    volatile uint32_t tail, played, underruns, keyed, sets, restarts;   /* RT-core: keyed = 1 while it streams to the IF-DSP */
    uint32_t rsv[4];
    /* int16_t data[n] follows */
};
_Static_assert(sizeof(struct o705_txaring) == 64, "o705_txaring");
#define O705_TXA_DATA(r) ((int16_t *)((uint8_t *)(r) + sizeof(struct o705_txaring)))
/* RECEIVE audio from the CPU to the speaker / phones (FreeDV RX, a decoded-voice player): STREAM_OPEN kind O705_STREAM_RX_AUDIO,
 * ring_id O705_RING_RXA - RESERVED, answered ENOTIMPL in this release (docs/API.md 22.3 has the planned contract: int16 8 kS/s
 * into DCR_PLAY L (the IF-DSP's playback slot), the demodulated audio muted while it plays) */
#define O705_RING_RXA       4u
#define O705_RXA_AREA       0x205B0000u     /* (reserved: 64 KiB; after the TXA ring, which ends at 0x205A0040) */
/* application scratch (20261218): uncached RAM nobody else uses - the application's big buffers (the map tile cache, app/map.c) */
#define O705_APP_AREA       0x2064C000u
#define O705_APP_AREA_BYTES 0x000B4000u     /* up to 0x20700000 (the decoder arena) */
_Static_assert(O705_APP_AREA >= O705_IQ_AREA + O705_IQ_AREA_BYTES, "the application scratch after the IQ ring");

/* 20261219 (DATV pictures, docs/DATV_VIDEO.md): the state of the DVB-S receiver, the transport stream and the video player, read
 * with api_datv_get() (application side, a direct call like api_utc_get; not a ring message). */
enum { O705_DATV_V_OFF = 0, O705_DATV_V_LOADING, O705_DATV_V_WAIT, O705_DATV_V_PLAY, O705_DATV_V_FAIL };
struct o705_datv {
    uint8_t  rx_on, lock, rate, rate_cfg;        /* receiver running; lock flags T 1, C 2, S 4, P 8 (dvbs.h); code rate 0..4 = 1/2..7/8 (5 = searching) */
    uint32_t symrate;                            /* symbols/s */
    int16_t  mer_db10;                           /* MER in 0.1 dB (-1 = none) */
    int16_t  carrier_hz10;                       /* carrier offset in 10 Hz */
    uint32_t ber_ppm, packets, uncorrectable, relocks, cc_errors;
    uint16_t vpid, apid;                         /* 0x1FFF = none */
    uint8_t  vtype, atype, service_type, have_sdt;   /* stream_type of the video / audio (0 none; 0x1B H.264, 0x24 H.265, 0x02 MPEG-2, 0x03 MP2, 0x0F AAC) */
    char     service[24], provider[24];          /* SDT names ("" = none) */
    uint8_t  vstate, cabac;                      /* O705_DATV_V_*; CABAC seen */
    uint16_t w, h;                               /* decoded picture size (0 = none yet) */
    uint8_t  profile, level;                     /* H.264 profile_idc (66 baseline, 77 main, 100 high), level_idc */
    uint16_t fps10;                              /* pictures shown per second, last second, x10 */
    uint32_t pics, dropped, skipped;             /* pictures decoded; elementary-stream bytes dropped (decoder behind); pictures skipped by policy */
    uint8_t  cpu_pct, backlog_pct, skip_level, rsv;   /* share of the last second spent decoding; elementary-stream backlog; 0 / 1 / 2 (vdec.h vd_skip) */
    uint32_t heap_peak, heap_total;
    uint32_t pic_seq;                            /* changes with every new picture */
    char     why[32];                            /* why there is no picture ("" = none) */
} __attribute__((packed));

/* 20261220: the accelerometer - IC753 KX123 on RIIC2 (MO_SCL P1_4 / MO_SDA P1_5, address 0x1F, INT1 = MO_INT P7_12; service manual p.85),
 * rtcore/accel.c. It runs only while somebody holds it (the MOTION screen, the console's `accel on`, an external client): otherwise the chip
 * stays in its stand-by (CNTL1.PC1 = 0, its state after power-up) and RIIC2 is stopped. MSG_ACCEL ops; every op answers EV_ACCEL. */
enum { O705_ACC_OP_STANDBY = 0, O705_ACC_OP_RUN, O705_ACC_OP_ZERO, O705_ACC_OP_CLEAR, O705_ACC_OP_GET };
enum { O705_ACC_STANDBY = 0, O705_ACC_STARTING, O705_ACC_RUNNING, O705_ACC_FAILED };
#define O705_ACC_F_ZERO   0x01u                  /* a zero (the level reference) is set: stored as accelzero=x,y,z (mg) */
#define O705_ACC_F_MOVED  0x02u                  /* the attitude changed (the fast low-pass left the slow one by > 40 mg) in the last 2 s */
#define O705_ACC_F_SHAKEN 0x04u                  /* a sample left the low-pass by > 300 mg in the last 2 s */
#define O705_ACC_F_DRDY   0x08u                  /* samples are taken on the DRDY pin (INT1 -> P7_12), not on the time-out */
struct o705_accel {
    uint8_t  state, who_am_i, flags, holders;    /* O705_ACC_*; WHO_AM_I (0x20 = KX123); O705_ACC_F_*; bit 0 the application, 1 the console, 2 external */
    int16_t  x_mg, y_mg, z_mg;                   /* low-passed (1/4 a sample at 50 Hz: ~70 ms), +-2 g range; 20261222v94: the RADIO frame = Right, Up, Front (towards the operator);
                                                  * chip frame: right = +X, up = -Y, front = -Z (the radio standing naturally reads Up +1 g) */
    int16_t  pitch_d10, roll_d10, tilt_d10;      /* 0.1 deg relative to the zero (none: to the radio's up axis): pitch = atan2(front, up) (+ the top tilted away),
                                                  * roll = atan2(-right, up) (+ tilted right); tilt = the angle between g and the zero's vertical (none: the up axis) */
    uint16_t g_mg, rate_hz10, shake_mg;          /* |a|; samples a second over the last second x 10; the largest high-pass value of the last second */
    int16_t  zx_mg, zy_mg, zz_mg;                /* the zero vector (0, 0, 0 = none), radio frame (the stored accelzero= is the chip's) */
    uint32_t samples, errors, moves, shakes;     /* since power-up: samples, bus errors, MOVED / SHAKEN events */
} __attribute__((packed));
_Static_assert(sizeof(struct o705_accel) == 44, "o705_accel");
/* 20261220: the GPS screen - the receiver's state (rtcore/gps_inc.c, the parser main/diag/m_gps_nmea.c). MSG_GNSS ops; every op answers
 * EV_GNSS. A hold powers the receiver while MENU > Time > GPS receiver is off (gpson=0); such a receiver is NOT a UTC source. */
enum { O705_GNSS_OP_RELEASE = 0, O705_GNSS_OP_HOLD = 1, O705_GNSS_OP_GET = 4 };
enum { O705_GNSS_OFF = 0, O705_GNSS_STARTING, O705_GNSS_NODATA, O705_GNSS_SEARCHING, O705_GNSS_FIX };
enum { O705_GSYS_GPS = 0, O705_GSYS_SBAS, O705_GSYS_GLO, O705_GSYS_GAL, O705_GSYS_BDS, O705_GSYS_QZS, O705_GSYS_NAV };   /* = m_gps.h GSYS_* */
#define O705_GNSS_F_POS  0x01u
#define O705_GNSS_F_ALT  0x02u
#define O705_GNSS_F_SOG  0x04u
#define O705_GNSS_F_TIME 0x08u                   /* hh:mm:ss received */
#define O705_GNSS_F_DATE 0x10u
struct o705_gnss {
    uint8_t  state, fix, used, in_view;          /* O705_GNSS_*; 0 / 2 (2D) / 3 (3D); satellites used (GSA) / in view (GSV) */
    uint8_t  view_sys[8], used_sys[8];           /* per O705_GSYS_* */
    uint16_t hdop, pdop, vdop;                   /* x 100, 0xFFFF = none */
    int32_t  lat_e7, lon_e7, alt_dm;             /* degrees x 1e7, metres x 10 (above the geoid) */
    uint16_t speed_kmh10, course_d10, year;      /* km/h x 10, degrees x 10 (true) */
    uint8_t  mon, day, hh, mm, ss, flags, gns;   /* UTC of the receiver; O705_GNSS_F_*; the @GNS mask in use (0x09 GPS + QZSS, 0x0B + GLONASS, 0x0F + SBAS) */
    char     locator[8];                         /* "JO81mc" ("" without a position) */
    uint32_t ttff_ms, on_ms, sentences, cksum_bad;   /* time to first fix after the start command (0 = no fix yet); ms since then; counters */
    uint8_t  held, rsv[3];                       /* bit 0 the application, bit 1 an external client */
} __attribute__((packed));
_Static_assert(sizeof(struct o705_gnss) == 79, "o705_gnss");
struct o705_gnss_sat { uint16_t prn, az; int8_t el; uint8_t snr, sys, used; } __attribute__((packed));   /* az 0xFFFF / el -1 / snr 255 = not given */

#endif
