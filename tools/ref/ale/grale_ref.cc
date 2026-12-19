/* SPDX-License-Identifier: GPL-3.0-or-later
 * grale_ref.cc - the gr-ale 2G ALE decoder (gat3way/gr-ale lib/decode_ff_impl.cc, GPL-3-or-later, LinuxALE heritage) as a plain
 * command line tool for the open705 ALE cross-check (tools/ref/ale/build.sh; not part of any firmware build).  The gr-ale source is
 * compiled unchanged in this translation unit (GNU Radio replaced by the stubs in stub/).
 *   grale_ref dec <file.s16>            decode 8 kS/s s16 LE mono audio (gr-ale prints its lines on stdout)
 *   grale_ref tones <word> ...          per 24-bit word (hex): the 49 tone indices (0 = 750 Hz .. 7 = 2500 Hz) gr-ale's decoder
 *                                       inverts: its own Golay encode_table, its de-interleave, its tone lookup (row 6 = no offset)
 *   grale_ref enc <out.s16> <word> ...  those tones as audio (64 samples a tone, continuous phase), 1 s silence before, 3 s after
 */
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cmath>
#include <vector>
#define private public
#include "decode_ff_impl.cc"
#undef private

using gr::ale::decode_ff_impl;

static void word_tones(decode_ff_impl &d, unsigned long w, int *tone)
{
    unsigned long A = d.golay_encode((unsigned)((w >> 12) & 0xFFF)), B = d.golay_encode((unsigned)(w & 0xFFF)) ^ 0xFFFul;
    int b49[49], b[147];
    /* modem_de_interleave_and_fec: input[0], [2] ... -> worda MSB first, input[1], [3] ... -> wordb; input[48] (stuff) unused */
    for (int j = 0; j < 24; j++) { b49[2 * j] = (A >> (23 - j)) & 1; b49[2 * j + 1] = (B >> (23 - j)) & 1; }
    b49[48] = 0;
    for (int j = 0; j < 147; j++) b[j] = b49[j % 49];          /* modem_new_symbol votes bit i, i + 49, i + 98 */
    for (int k = 0; k < 49; k++) {
        int sym = b[3 * k] << 2 | b[3 * k + 1] << 1 | b[3 * k + 2], t = -1;   /* sym & 4 first */
        for (int bin = 6; bin <= 20; bin += 2) if (gr::ale::g_symbol_lookup[6][bin] == sym) t = (bin - 6) / 2;
        tone[k] = t;
    }
}

int main(int argc, char **argv)
{
    if (argc < 3) { fprintf(stderr, "usage: grale_ref dec <f.s16> | tones <hex>... | enc <out.s16> <hex>...\n"); return 2; }
    decode_ff_impl *d = new decode_ff_impl(0, 0, 0);
    if (!strcmp(argv[1], "dec")) {
        FILE *f = fopen(argv[2], "rb");
        if (!f) { perror(argv[2]); return 1; }
        std::vector<short> s; short v;
        while (fread(&v, 2, 1, f) == 1) s.push_back(v);
        fclose(f);
        std::vector<float> x(s.size());
        for (size_t i = 0; i < s.size(); i++) x[i] = s[i] / 32768.0f;
        for (size_t i = 0; i < x.size(); i += 512) {
            int n = (int)(x.size() - i < 512 ? x.size() - i : 512);
            gr_vector_int ni(1, n); gr_vector_const_void_star in(1, &x[i]); gr_vector_void_star out;
            d->general_work(n, ni, in, out);
        }
        std::vector<float> z(16000, 0.0f);                        /* flush: gr-ale logs a frame 16000 samples after its last word */
        gr_vector_int ni(1, 16000); gr_vector_const_void_star in(1, &z[0]); gr_vector_void_star out;
        d->general_work(16000, ni, in, out);
        fflush(stdout);
        return 0;
    }
    int first = !strcmp(argv[1], "enc") ? 3 : 2;
    std::vector<int> tones;
    for (int i = first; i < argc; i++) {
        int t[49];
        word_tones(*d, strtoul(argv[i], 0, 16), t);
        if (first == 2) { for (int k = 0; k < 49; k++) putchar('0' + t[k]); putchar('\n'); }
        tones.insert(tones.end(), t, t + 49);
    }
    if (first == 3) {
        FILE *f = fopen(argv[2], "wb");
        if (!f) { perror(argv[2]); return 1; }
        double ph = 0;
        for (int i = 0; i < 8000; i++) { short z = 0; fwrite(&z, 2, 1, f); }
        for (size_t k = 0; k < tones.size(); k++)
            for (int n = 0; n < 64; n++) { ph += 2 * M_PI * (750.0 + 250.0 * tones[k]) / 8000.0; short v = (short)lrint(8000.0 * sin(ph)); fwrite(&v, 2, 1, f); }
        for (int i = 0; i < 24000; i++) { short z = 0; fwrite(&z, 2, 1, f); }
        fclose(f);
    }
    return 0;
}
