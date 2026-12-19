/* ts.h - MPEG-2 transport-stream demultiplexer for open705 DATV (ISO/IEC 13818-1, ETSI EN 300 468 for the SDT).
 * Copyright (C) 2026 SQ6EMM and the open705 contributors.  GPL-3.0-or-later.  Own code.
 *
 * Packets in (188 bytes, as main/datv/dvbs_rx delivers them), out: the video elementary stream of the first programme as a byte
 * stream (PES headers removed; the PTS of each PES is reported), and what the receiver screen shows: the service name and provider
 * from the SDT, the PIDs and stream types from the PAT / PMT, the PCR, continuity errors.  PSI sections are reassembled across
 * packets and checked with their CRC-32; a section with a bad CRC is dropped.  No heap; the state is ts_demux_t.
 * Stream types recognised for video: 0x1B H.264, 0x24 H.265, 0x01 / 0x02 MPEG-1/2; audio: 0x03 / 0x04 MPEG audio (MP2),
 * 0x0F AAC (ADTS), 0x11 AAC (LATM), 0x81 AC-3.  Packets with transport_error_indicator set (RS uncorrectable) are dropped and
 * mark a discontinuity on their PID. */
#ifndef TS_H
#define TS_H
#include <stdint.h>
#include <stddef.h>

#define TS_PKT 188
#define TS_NAME 32
typedef struct ts_demux ts_demux_t;
/* video elementary-stream bytes; pes_start != 0 on the first bytes of a PES packet (pts valid if have_pts);
 * discontinuity != 0 when packets of the video PID were lost before these bytes */
typedef void (*ts_es_cb)(void *user, const uint8_t *data, size_t n, int pes_start, int have_pts, uint64_t pts90k, int discontinuity);

typedef struct {
    uint32_t packets, bad, nulls, cc_errors, crc_errors, pes;    /* packets seen, TEI set, null packets, continuity errors (all PIDs), PSI CRC errors, video PES started */
    uint32_t video_bytes;
    uint16_t pmt_pid, video_pid, audio_pid, pcr_pid, program;    /* 0x1FFF = none */
    uint8_t  video_type, audio_type;                              /* stream_type (0 = none) */
    uint8_t  have_pat, have_pmt, have_sdt, have_pcr;
    uint8_t  service_type;
    uint64_t pcr27m;                                              /* the last PCR (27 MHz) */
    uint32_t pcr_count;
    char     service[TS_NAME], provider[TS_NAME];                 /* from the SDT (EN 300 468 descriptor 0x48), "" if none */
} ts_info_t;

struct ts_sec { uint8_t buf[1024]; uint16_t len, need; uint8_t on; };
struct ts_demux {
    ts_es_cb cb; void *user;
    ts_info_t in;
    struct ts_sec pat, pmt, sdt;
    uint8_t cc[3][2];                     /* last continuity counter + valid flag of the PSI PIDs (0, PMT, 0x11) */
    uint8_t vcc, vcc_ok, vdisc, vstarted;
    uint8_t pes_hdr[32]; uint8_t pes_hlen, pes_need;   /* PES header bytes being collected across packets */
    uint8_t pmt_version, pmt_have_version;
};

void ts_init(ts_demux_t *d, ts_es_cb cb, void *user);
void ts_push(ts_demux_t *d, const uint8_t pkt[TS_PKT]);      /* one packet (pkt[0] must be 0x47, else it is counted bad) */
const ts_info_t *ts_info(const ts_demux_t *d);
uint32_t ts_crc32(const uint8_t *p, size_t n);                /* MPEG-2 CRC-32 (poly 0x04C11DB7, init ~0, no reflection) */
const char *ts_stream_name(uint8_t stream_type);              /* "H.264", "H.265", "MPEG-2", "MP2", "AAC", ... ("?" otherwise) */
#endif
