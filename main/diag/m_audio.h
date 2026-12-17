/* open705 diagnostic firmware - module AUDIO: the audio path as the main CPU sees it (main/diag/M_AUDIO.md).
 *
 *   m_audio.c       session (rails + IF-DSP + SSIF0 stream), the DMA ping-pong pump, playback source,
 *                   capture sink, level meters, tone generator
 *   m_audio_dsp.c   the IF-DSP side of a session: the IF-DSP module's receiver when that is on (SHARED: its
 *                   words, changed through m_ifdsp.c), else a boot of its own by the code of t_dsp.c (OWN,
 *                   m_audio_glue.h); the DSP words that belong to audio: 50 / 52 (AF volume, beep level),
 *                   01 bit 11 (AF gate), 02 bits 9:8 (output route), 44 (beep), 45 (speech)
 *   m_audio_wav.c   WAV files on the SD card (only while the switched rails are off)
 *   m_audio_cmd.c   console `audio <subcommand>` and the tests of group m_audio
 *   m_audio_page.c  LCD page AUDIO
 *
 * Nothing here can transmit: the DSP words go through dl_send() (receive-only guard of
 * main/probes/audio_common/dsplink.c), the transmit-modulation slot of DCR_PLAY is never written (it stays
 * zero in every frame), MICBS / the RF DACs, SCTXS, TRAS and the sub-CPU's transmit frames are not touched.
 * And nothing here runs beside the transmit module: no session while m_tx is on (audio_open: AUD_E_TX), `tx on`
 * closes an open one first, and an `audio ...` line that arrives while transmit is on is refused (M_AUDIO.md 10). */
#ifndef M_AUDIO_H
#define M_AUDIO_H
#include <stdint.h>

#define AUDIO_FS            48000u          /* frames per second on the link */
#define AUDIO_PLAY_FS       8000u           /* sample rate of the playback slot (stock: 8 kHz, zero-stuffed x6) */
#define AUDIO_HALF_FRAMES   2400u           /* one DMA register set = 50 ms (stock: 36 frames = 0.75 ms, served by a 250 us interrupt) */
#define AUDIO_VOL_DEFAULT   0x33u           /* stock factory default of AF volume (word 50 byte 0) */
#define AUDIO_BEEP_DEFAULT  0x80u           /* stock beep level byte (word 50 byte 2) */
#define AUDIO_TONE_LEVEL    8192u           /* default peak of `audio tone`: -12 dBFS */

/* PCM stores in RAM (link.ld: 0x20500000-0x208FFFFF is free; the RAM test uses it only while it runs) */
#define AUDIO_PLAY_BASE     0x20500000u     /* s16 mono 8 kHz to play: 1 MiB = 65 s */
#define AUDIO_PLAY_MAX      (0x100000u / 2u)
#define AUDIO_CAP_BASE      0x20600000u     /* 44 bytes WAV header, then the captured s16 samples */
#define AUDIO_CAP_MAX       ((0x208E0000u - AUDIO_CAP_BASE - 64u) / 2u)   /* samples (int16) */

enum { AUD_OK = 0, AUD_E_RAILS = -1, AUD_E_NOSRC = -2, AUD_E_BOOT = -3, AUD_E_LINK = -4, AUD_E_CLOCK = -5,
       AUD_E_ARG = -6, AUD_E_STALL = -7, AUD_E_FILE = -8, AUD_E_ABORT = -9, AUD_E_CLOSED = -10, AUD_E_TX = -11 };
enum { AUD_CAP_OFF = 0, AUD_CAP_8K = 1, AUD_CAP_48K = 2 };          /* 8 kHz mono (L, mean of 6 frames) / 48 kHz stereo (L, R) */

struct audio_meter { uint16_t peak, rms; int16_t db10; uint16_t hz; };   /* 16-bit units; dBFS x 10 of the RMS (-999 = silence); zero-cross estimate */
struct audio_levels { struct audio_meter rx_l, rx_r, tx; uint32_t frames; };

/* ---- session (m_audio.c). Reference counted; every open has one close. ---- */
int  audio_open(void);                      /* PWRS, IF-DSP (the receiver's session or FPGA + boot + receive defaults), SSIF0 + DMA stream;
                                             * AUD_OK or AUD_E_* (audio_why = text); AUD_E_TX while the transmit module is on */
void audio_close(void);
void audio_force_close(void);               /* every reference dropped, everything off */
void audio_fault_reset(void);               /* after a CPU fault (rails are off already) */
int  audio_is_open(void);
/* continuous receive tap for another module (m_lftime.c): every finished 50 ms set of DCX_REC as 400 samples at 8 kHz (L, mean of
 * six frames - the reduction of AUD_CAP_8K), with ccnt_read() of the moment the set was noticed. Called from audio_poll; 0 = none. */
typedef void (*audio_sink_fn)(const int16_t *x, uint32_t n, uint32_t t_ccnt);
void audio_sink_set(audio_sink_fn fn);
int  audio_stream_ok(void);                 /* 0 = the DMA stream stopped (service late or clocks lost) */
void audio_poll(void);                      /* the pump: from bg_poll(), i.e. from every bounded wait */
extern char audio_why[96];
const char *audio_err(int e);

/* ---- playback to the speaker path: DCR_PLAY playback slot, 8 kHz samples ---- */
int  audio_play_start(const int16_t *pcm, uint32_t n);
int  audio_play_busy(void);                 /* 1 until the last sample has left the wire */
void audio_play_stop(void);
uint32_t audio_play_left(void);             /* samples not yet queued */
uint32_t audio_tone_render(int16_t *dst, uint32_t max, unsigned hz, unsigned ms, unsigned level);   /* -> samples (8 kHz), 0 = bad argument */

/* ---- capture of DCX_REC (L = receive audio before AF gain, R = second stream) ---- */
int  audio_capture_start(int mode, int16_t *dst, uint32_t max_samples);
uint32_t audio_capture_count(void);         /* int16 values stored so far */
int  audio_capture_busy(void);
uint32_t audio_capture_stop(void);

/* ---- meters: levels since the previous call ---- */
void audio_levels_take(struct audio_levels *l);
uint32_t audio_frame_rate(void);            /* frames per second measured on the DMA stream (0 = not enough data yet) */

/* ---- controls (m_audio_dsp.c): kept when no session is open and applied at the next open ---- */
int  audio_set_volume(unsigned af);         /* 0..255: word 50 / 52 byte 0 */
int  audio_set_beep_level(unsigned lv);     /* 0..255: word 50 / 52 byte 2 */
int  audio_set_mute(int on);                /* AF gate, word 01 bit 11 */
int  audio_set_route(unsigned r);           /* word 02 bits 9:8: 1 = internal speaker (stock), 2 / 3 = [SP] jack functions */
int  audio_beep(unsigned hz, unsigned ms);  /* DSP beep generator (word 44), blocking; needs a session */
int  audio_say(const uint8_t *phrase, int n);   /* DSP voice clips (word 45 c0 xx 80), 96 ms apart; needs a session */
int  audio_shared(void);                    /* 1 = the IF-DSP module's receiver is on: its volume / route / mute were taken over, changes go through it */
extern uint8_t aud_vol, aud_beep_lv, aud_muted, aud_route;
extern char aud_dsp_ver[5];
int  m_audio_dsp_up(void);                  /* (m_audio.c only) */
void m_audio_dsp_down(void);
void m_audio_dsp_fault(void);
int  audio_extspk(void);                    /* 1 plug in, 0 out, -1 unknown: sub-CPU report byte 0x35 bit 0 */

/* ---- WAV on the SD card (m_audio_wav.c): rails must be off ---- */
struct audio_wav { uint32_t rate, channels, frames, samples; };
int  audio_wav_load(const char *path, int16_t *dst, uint32_t max, struct audio_wav *w);   /* any 16-bit PCM of 8 / 16 / 24 / 48 kHz -> 8 kHz mono */
int  audio_wav_save(const char *path, uint32_t base, uint32_t n_values, uint32_t rate, uint32_t channels);   /* header at base, data at base + 44 */

/* ---- console, tests, page ---- */
void m_audio_cmd(char *arg);                /* `audio ...` */
void m_audio_before_cmd(const char *line);  /* a console line is about to run: other commands get the rails to themselves */
void m_audio_suspend(void);                 /* RE-RUN ALL etc. */
void m_audio_page_poll(void);
void m_audio_page_draw(void);
void m_audio_page_touch(int x, int y);
void m_audio_page_fault(void);
int  ui_audio_page(void);
#endif
