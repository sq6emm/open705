/* SPDX-License-Identifier: GPL-3.0-or-later
 * hfdlref.c - open705 reference harness around dumphfdl's own HFDL physical layer (tools/ref/hfdl/build.sh).  Not part of
 * any build.  dumphfdl's hfdl.c is compiled unchanged (#included below, so the probe can read its static tables) together with
 * its block / FFT channelizer / file input sources and libfec; the PDU layer (pdu.c and up) needs libacars, which is not packaged
 * in Debian / Ubuntu, so it is replaced by pdu_decoder_queue_push() below: every frame dumphfdl's demodulator delivers is
 * printed as one line
 *     PDU rate=<bit/s> slot=<S|D> ferr=<Hz> len=<octets> fcs=<ok|bad|-> <hex>
 * (fcs: the MPDU header / SPDU check of dumphfdl's pdu.c hfdl_pdu_fcs_check, with its crc.c).
 *   hfdlref <iq-file> <cf32|cs16> <sample-rate> <centre-Hz> <channel-Hz>     decode; the HFDL carrier is channel + 1440 Hz
 *   hfdlref --probe                                                          the tables open705's dec_hfdl.c takes from it
 */
#include "hfdl.c"                 /* dumphfdl/src (-I) */
#include <errno.h>
#include "input-common.h"
#include "input-helpers.h"
#include "fft.h"
#include "libcsdr.h"
#include "crc.h"

int32_t do_exit = 0;
int32_t exitcode = 0;
struct dumphfdl_config Config = {0};

void *xcalloc(size_t nmemb, size_t size, char const *file, int32_t line, char const *func)
{
	void *p = calloc(nmemb, size);
	if(!p) { fprintf(stderr, "%s:%d %s: calloc failed\n", file, line, func); _exit(1); }
	return p;
}
void *xrealloc(void *ptr, size_t size, char const *file, int32_t line, char const *func)
{
	void *p = realloc(ptr, size);
	if(!p) { fprintf(stderr, "%s:%d %s: realloc failed\n", file, line, func); _exit(1); }
	return p;
}
int32_t start_thread(pthread_t *pth, void *(*start_routine)(void *), void *thread_ctx)
{
	int32_t ret = pthread_create(pth, NULL, start_routine, thread_ctx);
	if(ret) return ret;
	return pthread_detach(*pth);
}
void stop_thread(pthread_t pth) { pthread_join(pth, NULL); }
int32_t pthread_barrier_create(pthread_barrier_t *barrier, uint32_t count) { return pthread_barrier_init(barrier, NULL, count); }
int32_t pthread_cond_initialize(pthread_cond_t *cond) { return pthread_cond_init(cond, NULL); }
int32_t pthread_mutex_initialize(pthread_mutex_t *mutex) { return pthread_mutex_init(mutex, NULL); }
struct octet_string *octet_string_new(void *buf, size_t len)
{
	struct octet_string *o = calloc(1, sizeof *o);
	o->buf = buf; o->len = len;
	return o;
}
struct metadata *hfdl_pdu_metadata_create(void)
{
	struct hfdl_pdu_metadata *m = calloc(1, sizeof *m);
	return &m->metadata;
}
/* dumphfdl pdu.c hfdl_pdu_fcs_check (GPL-3, same logic) */
static bool fcs_check(uint8_t *buf, uint32_t hdr_len)
{
	uint16_t fcs_check = buf[hdr_len] | (buf[hdr_len + 1] << 8);
	uint16_t fcs_computed = crc16_ccitt(buf, hdr_len, 0xFFFFu) ^ 0xFFFFu;
	return fcs_check == fcs_computed;
}
static pthread_mutex_t out_lock = PTHREAD_MUTEX_INITIALIZER;
void pdu_decoder_queue_push(struct metadata *metadata, struct octet_string *pdu, uint32_t flags)
{
	(void)flags;
	struct hfdl_pdu_metadata *hm = container_of(metadata, struct hfdl_pdu_metadata, metadata);
	uint8_t *b = pdu->buf; size_t len = pdu->len;
	const char *fcs = "-";
	if(len >= 2) {
		if(b[0] & 1) {                                   /* MPDU (mpdu.c header lengths) */
			uint32_t hdr = 0;
			if(b[0] & 2) hdr = 6 + ((b[0] >> 2) & 0xF);
			else {
				uint32_t ac = ((b[0] & 0x70) >> 4) + 1; hdr = 2;
				for(uint32_t i = 0; i < ac && hdr + 2 <= len; i++) hdr += 2 + (b[hdr + 1] >> 4);
			}
			if(hdr + 2 <= len) fcs = fcs_check(b, hdr) ? "ok" : "bad";
		} else if(len >= 66) fcs = fcs_check(b, 64) ? "ok" : "bad";   /* SPDU */
	}
	pthread_mutex_lock(&out_lock);
	printf("PDU rate=%d slot=%c ferr=%.1f len=%zu fcs=%s ", hm->bit_rate, hm->slot, hm->freq_err_hz, len, fcs);
	for(size_t i = 0; i < len; i++) printf("%02x", b[i]);
	printf("\n");
	fflush(stdout);
	pthread_mutex_unlock(&out_lock);
	free(pdu->buf); free(pdu); free(hm);
}

static void probe(void)
{
	hfdl_init_globals();
	/* A: the transmit order of the 127 bits (the order that, pushed, correlates 127 with A_bs) */
	for(int order = 0; order < 2; order++) {
		bsequence t = bsequence_create(A_LEN);
		for(int i = 0; i < A_LEN; i++) bsequence_push(t, bsequence_index(A_bs, order ? i : A_LEN - 1 - i));
		int c = bsequence_correlate(A_bs, t);
		if(c == A_LEN) {
			printf("A ");
			for(int i = 0; i < A_LEN; i++) printf("%u", bsequence_index(A_bs, order ? i : A_LEN - 1 - i));
			printf("\n");
		}
		bsequence_destroy(t);
	}
	/* M1 shift 0 as pushed (time order), for the record */
	printf("M1_0 ");
	for(int i = 0; i < M1_LEN; i++) printf("%u", bsequence_index(M1[0], M1_LEN - 1 - i));
	printf("\n");
	/* the descrambler: 120 bits per data symbol (1 = phase + pi) */
	descrambler d = hfdl_descrambler_create();
	printf("SCR ");
	for(int i = 0; i < 120; i++) printf("%u", descrambler_advance(d));
	printf("\n");
	printf("liquid %d\n", liquid_libversion_number());
	/* the PSK maps: symbol index -> point; soft bits of the point (soft_bits[0] first: the bit pushed first) */
	modem m[4] = { 0, modem_create(LIQUID_MODEM_BPSK), modem_create(LIQUID_MODEM_PSK4), modem_create(LIQUID_MODEM_PSK8) };
	for(int a = 1; a <= 3; a++)
		for(unsigned s = 0; s < (1u << a); s++) {
			float complex y; unsigned int sym; unsigned char sb[3];
			modem_modulate(m[a], s, &y);
			modem_demodulate_soft(m[a], y, &sym, sb);
			printf("PSK%d %u %+.6f %+.6f sym %u soft", 1 << a, s, crealf(y), cimagf(y), sym);
			for(int j = 0; j < a; j++) printf(" %u", sb[j]);
			printf("\n");
		}
	/* the deinterleaver: for M1 0 (single slot) and 4 (double): for every pop index the push index (16-bit via two passes) */
	for(int mi = 0; mi < 8; mi += 4) {
		deinterleaver di = deinterleaver_create(mi);
		uint32_t n = (uint32_t)di->column_cnt * DEINTERLEAVER_ROW_CNT;
		uint32_t *perm = calloc(n, sizeof *perm);
		for(int pass = 0; pass < 2; pass++) {
			deinterleaver_reset(di);
			for(uint32_t i = 0; i < n; i++) deinterleaver_push(di, (uint8_t)(pass ? i >> 8 : i));
			deinterleaver_reset(di);
			for(uint32_t i = 0; i < n; i++) perm[i] |= (uint32_t)deinterleaver_pop(di) << (pass ? 8 : 0);
		}
		uint32_t h = 2166136261u;
		for(uint32_t i = 0; i < n; i++) h = (h ^ perm[i]) * 16777619u;
		printf("DEINT M1=%d n=%u first", mi, n);
		for(int i = 0; i < 12; i++) printf(" %u", perm[i]);
		printf(" fnv %08x\n", h);
		free(perm);
	}
	printf("MF");
	for(int i = 0; i < HFDL_MF_TAPS_CNT; i++) printf(" %.17g", hfdl_matched_filter[i]);
	printf("\n");
}

int main(int argc, char **argv)
{
	if(argc == 2 && !strcmp(argv[1], "--probe")) { probe(); return 0; }
	if(argc != 6) { fprintf(stderr, "usage: hfdlref <iq-file> <cf32|cs16> <rate> <centre-Hz> <channel-Hz> | --probe\n"); return 2; }
	struct input_cfg *ic = input_cfg_create();
	ic->type = INPUT_TYPE_FILE; ic->source = argv[1];
	ic->sfmt = sample_format_from_string(argv[2]);
	ic->sample_rate = atoi(argv[3]); ic->centerfreq = atoi(argv[4]);
	int32_t freq = atoi(argv[5]);
	struct block *input = input_create(ic);
	if(!input || input_init(input) < 0) { fprintf(stderr, "input failed\n"); return 1; }
	csdr_fft_init(1);
	int32_t dec = compute_fft_decimation_rate(ic->sample_rate, HFDL_SYMBOL_RATE * SPS);
	float tbw = compute_filter_relative_transition_bw(ic->sample_rate, HFDL_CHANNEL_TRANSITION_BW_HZ);
	struct block *fft = fft_create(dec, tbw);
	hfdl_init_globals();
	struct block *ch[1] = { hfdl_channel_create(ic->sample_rate, dec, tbw, ic->centerfreq, freq) };
	if(!fft || !ch[0] || block_connect_one2one(input, fft) != 1 || block_connect_one2many(fft, 1, ch) != 1) return 1;
	if(block_set_start(1, ch) != 1 || block_start(fft) != 1 || block_start(input) != 1) return 1;
	while(block_is_running(input) || block_is_running(fft) || block_set_is_any_running(1, ch)) usleep(100000);
	usleep(200000);
	return 0;
}
