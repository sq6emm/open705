/* open705 - host driver of the FreeDV engine (main/firmware/fdv/fdv_eng.c on the port main/codec2): the same command lines and
 * the same stderr report as upstream codec2 1.3.0 freedv_tx / freedv_rx, so main/codec2/test/ref_test.sh can compare the two
 * byte for byte (docs/FREEDV.md "Reference comparison"). Built in o705-c2ref:1 (host gcc), never for the target.
 *
 *   fdv_host tx 700D|700E|1600 speech.raw modem.raw [--testframes] [--clip 0|1] [--txbpf 0|1] [--chunk N]
 *   fdv_host rx 700D|700E|1600 modem.raw speech.raw [--testframes] [-v] [--txtrx file] [--squelch dB] [--chunk N]
 * --chunk N: the input is given to the engine N samples at a time (default 400 = the firmware's 50 ms blocks), not per frame
 * as upstream reads it: the output must not depend on it. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "freedv_api.h"
#include "fdv_eng.h"

static FILE *fout, *ftxt;
static struct fdv_eng E;
static int verbose;

static void pcm_out(void *u, const int16_t *p, int n) { (void)u; fwrite(p, sizeof(int16_t), (size_t)n, fout); }
static void chr_out(void *u, char c) { (void)u; if (ftxt) fprintf(ftxt, "%c", c); }
static void frame(void *u)
{
    (void)u;
    if (verbose == 1)
        fprintf(stderr, "frame: %d  sync: %d  nin: %d snr: %3.2f dB  bit errors: %d clock_off: %6.2f foff: %5.2f\n", (int)E.st.frames,
                E.st.sync, E.nin, E.st.snr_db, (int)E.st.errs, E.st.clock_off, E.st.foff_hz);
}

int main(int argc, char **argv)
{
    struct fdv_cfg c = { 0, 0, 1, 0, 0.0f, 0 };
    int tx, mode, chunk = 400, i;
    FILE *fin;
    int16_t *buf;
    if (argc < 5) { fprintf(stderr, "usage: fdv_host tx|rx 700D|700E|1600 in out [options]\n"); return 2; }
    tx = !strcmp(argv[1], "tx");
    mode = fdv_mode_parse(argv[2]);
    if (mode < 0) { fprintf(stderr, "Error in mode: %s\n", argv[2]); return 2; }
    for (i = 5; i < argc; i++) {
        if (!strcmp(argv[i], "--testframes")) c.testframes = 1;
        else if (!strcmp(argv[i], "--clip") && i + 1 < argc) c.clip = (uint8_t)atoi(argv[++i]);
        else if (!strcmp(argv[i], "--txbpf") && i + 1 < argc) c.txbpf = (uint8_t)atoi(argv[++i]);
        else if (!strcmp(argv[i], "--chunk") && i + 1 < argc) chunk = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--squelch") && i + 1 < argc) { c.squelch = 1; c.squelch_db = (float)atof(argv[++i]); }
        else if (!strcmp(argv[i], "--txtrx") && i + 1 < argc) ftxt = fopen(argv[++i], "wt");
        else if (!strcmp(argv[i], "-v")) verbose = 1;
        else { fprintf(stderr, "unknown option %s\n", argv[i]); return 2; }
    }
    if (chunk < 1) chunk = 1;
    fin = fopen(argv[3], "rb"); fout = fopen(argv[4], "wb");
    if (!fin || !fout) { fprintf(stderr, "cannot open the files\n"); return 2; }
    if (tx) c.tx_text = "cq cq cq hello world\r";                  /* (upstream freedv_tx.c's text) */
    if (fdv_eng_open(&E, mode, &c, tx ? 0 : pcm_out, tx ? pcm_out : 0, chr_out, 0)) { fprintf(stderr, "open failed\n"); return 1; }
    E.frame_fn = frame;
    buf = malloc(sizeof(int16_t) * (size_t)chunk);
    for (;;) {
        size_t n = fread(buf, sizeof(int16_t), (size_t)chunk, fin);
        if (!n) break;
        if (tx) fdv_eng_tx(&E, buf, (int)n); else fdv_eng_rx(&E, buf, (int)n);
    }
    if (!tx) {
        fprintf(stderr, "frames decoded: %d  output speech samples: %d\n", (int)E.st.frames, (int)E.st.speech_out);
        if (c.testframes) {
            int Tbits = (int)E.st.bits, Terrs = (int)E.st.errs;
            fprintf(stderr, "BER......: %5.4f  Tbits: %8d  Terrs: %8d\n", (double)((float)Terrs / Tbits), Tbits, Terrs);
            if (mode == FDV_700D || mode == FDV_700E) {
                int Tb = (int)E.st.bits_coded, Te = (int)E.st.errs_coded;
                int Tp = freedv_get_total_packets(E.f), Tpe = freedv_get_total_packet_errors(E.f);
                fprintf(stderr, "Coded BER: %5.4f  Tbits: %8d  Terrs: %8d\n", (double)((float)Te / Tb), Tb, Te);
                fprintf(stderr, "Coded PER: %5.4f  Tpkts: %8d  Tpers: %8d\n", (float)Tpe / Tp, Tp, Tpe);
            }
        }
        fprintf(stderr, "sync frames: %u  bad frames: %u  text chars: %u\n", E.st.sync_frames, E.st.bad_frames, E.st.rx_chars);
    }
    fdv_eng_close(&E);
    fclose(fin); fclose(fout); if (ftxt) fclose(ftxt);
    return 0;
}
