/* open705 diagnostic firmware - module AUDIO: WAV files on the SD card.
 * Called only while no audio session is open: SD transfers can take longer than the 131 ms watchdog
 * period that guards PWRS (out.c), so a file is read into RAM before the rails go on and written after
 * they went off.
 * Read: RIFF / WAVE, PCM (format tag 1), 16 bit, 1 or 2 channels, 8 / 16 / 24 / 48 kHz; chunks other than
 * "fmt " and "data" are skipped (the stock recorder's files are plain 8 kHz 16-bit mono PCM; its files may
 * carry further chunks). The first channel is reduced to 8 kHz mono, the rate of the playback slot, by
 * the mean of rate / 8000 samples.
 * Write: canonical 44-byte header + 16-bit PCM. */
#include "diag.h"
#include "fatfs/ff.h"
#include "fsg.h"
#include "m_audio.h"

static FIL wf;
static uint8_t blk[4096];
static uint32_t le32(const uint8_t *p) { return p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }
static void put32(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24); }
static int tag(const uint8_t *p, const char *t) { return p[0] == (uint8_t)t[0] && p[1] == (uint8_t)t[1] && p[2] == (uint8_t)t[2] && p[3] == (uint8_t)t[3]; }
static int ferr(const char *what, int fr) { snprintf_(audio_why, sizeof audio_why, "%s: FatFs error %d", what, fr); return AUD_E_FILE; }
static int bad(const char *what) { snprintf_(audio_why, sizeof audio_why, "%s", what); return AUD_E_FILE; }

static int card(void)
{
    int r;
    if (audio_is_open() || pwrs_refs) return bad("SD card is not used while the switched rails are on");
    r = sd_use();
    if (r == 1) return bad("no card in the slot");
    if (r) { snprintf_(audio_why, sizeof audio_why, "SD card: init error %d", r); return AUD_E_FILE; }
    if (!sd_mounted) return bad("SD card: no FAT volume");
    return AUD_OK;
}

int audio_wav_load(const char *path, int16_t *dst, uint32_t max, struct audio_wav *w)
{
    UINT n; int fr, r; uint32_t size = 0, k, ph = 0, left, fsz, have_fmt = 0; int32_t sum = 0;
    memset(w, 0, sizeof *w);
    if ((r = card()) != AUD_OK) return r;
    if ((fr = f_open(&wf, path, FA_READ)) != FR_OK) return ferr(path, fr);
    fr = f_read(&wf, blk, 12, &n);
    if (fr != FR_OK || n != 12 || !tag(blk, "RIFF") || !tag(blk + 8, "WAVE")) { f_close(&wf); return fr ? ferr("read", fr) : bad("not a RIFF / WAVE file"); }
    for (;;) {                                              /* chunks up to "data" */
        fr = f_read(&wf, blk, 8, &n);
        if (fr != FR_OK || n != 8) { f_close(&wf); return fr ? ferr("read", fr) : bad("no data chunk in the file"); }
        size = le32(blk + 4);
        if (tag(blk, "data")) break;
        if (tag(blk, "fmt ")) {
            uint32_t take = size > 16u ? 16u : size;
            fr = f_read(&wf, blk, take, &n);
            if (fr != FR_OK || n != take || take < 16u) { f_close(&wf); return fr ? ferr("read", fr) : bad("fmt chunk too short"); }
            if ((blk[0] | blk[1] << 8) != 1 || (blk[14] | blk[15] << 8) != 16) { f_close(&wf); return bad("not 16-bit PCM (format tag 1)"); }
            w->channels = blk[2] | (uint32_t)blk[3] << 8; w->rate = le32(blk + 4);
            have_fmt = 1; size -= take;
        }
        if ((fr = f_lseek(&wf, f_tell(&wf) + size + (size & 1u))) != FR_OK) { f_close(&wf); return ferr("seek", fr); }
    }
    if (!have_fmt) { f_close(&wf); return bad("data chunk before the fmt chunk"); }
    if (w->channels < 1u || w->channels > 2u) { f_close(&wf); return bad("more than 2 channels"); }
    if (w->rate != 8000u && w->rate != 16000u && w->rate != 24000u && w->rate != 48000u) {
        f_close(&wf); snprintf_(audio_why, sizeof audio_why, "sample rate %u (8000, 16000, 24000 or 48000 only)", w->rate); return AUD_E_FILE;
    }
    k = w->rate / AUDIO_PLAY_FS; fsz = 2u * w->channels;
    left = size - size % fsz;
    if (left > f_size(&wf) - f_tell(&wf)) left = (uint32_t)(f_size(&wf) - f_tell(&wf)), left -= left % fsz;   /* a header that promises more than the file has */
    w->frames = left / fsz;
    while (left && w->samples < max) {
        uint32_t want = left > sizeof blk ? sizeof blk : left;
        fr = f_read(&wf, blk, want, &n);
        if (fr != FR_OK || n != want) { f_close(&wf); return fr ? ferr("read", fr) : bad("file shorter than its header says"); }
        for (uint32_t i = 0; i + fsz <= n && w->samples < max; i += fsz) {
            sum += (int16_t)(blk[i] | blk[i + 1] << 8);
            if (++ph == k) { dst[w->samples++] = (int16_t)(sum / (int32_t)k); sum = 0; ph = 0; }
        }
        left -= want;
        bg_poll();
    }
    f_close(&wf);
    if (!w->samples) return bad("no samples in the file");
    return AUD_OK;
}

int audio_wav_save(const char *path, uint32_t base, uint32_t n_values, uint32_t rate, uint32_t channels)
{
    uint8_t *h = (uint8_t *)base; UINT n; int fr, r; uint32_t bytes = n_values * 2u, total = bytes + 44u, off = 0;
    static const uint8_t hdr[44] = { 'R','I','F','F', 0,0,0,0, 'W','A','V','E', 'f','m','t',' ', 16,0,0,0, 1,0, 0,0,
                                     0,0,0,0, 0,0,0,0, 0,0, 16,0, 'd','a','t','a', 0,0,0,0 };
    if ((r = card()) != AUD_OK) return r;
    memcpy(h, hdr, 44);
    put32(h + 4, bytes + 36u); h[22] = (uint8_t)channels; put32(h + 24, rate); put32(h + 28, rate * channels * 2u);
    h[32] = (uint8_t)(channels * 2u); put32(h + 40, bytes);
    if (path[0] == '/' && to_upper(path[1]) == 'D' && to_upper(path[2]) == 'I' && to_upper(path[3]) == 'A' && to_upper(path[4]) == 'G' && path[5] == '/') f_mkdir("/DIAG");
    if ((fr = f_open(&wf, path, FA_WRITE | FA_CREATE_ALWAYS)) != FR_OK) return ferr(path, fr);
    while (off < total) {
        uint32_t want = total - off > 0x8000u ? 0x8000u : total - off;
        fr = f_write(&wf, h + off, want, &n);
        if (fr != FR_OK || n != want) { f_close(&wf); return fr ? ferr("write", fr) : bad("card full"); }
        off += want;
        bg_poll();
    }
    if ((fr = f_close(&wf)) != FR_OK) return ferr("close", fr);
    return AUD_OK;
}
