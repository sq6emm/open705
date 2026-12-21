/* open705 product firmware - offline map tiles from the SD card (docs/APRS.md 5). GPL-3. Map data (C) OpenStreetMap contributors (ODbL):
 * the pack is made from OSM DATA by tools/maps/mkmap.py (no tile server is used), the attribution is drawn on the map.
 *
 * Pack \OPEN705\MAPS\MAP.PAK (one file, little endian):
 *   0   "O7MAP1\0\0"   8 bytes
 *   8   u32 ntiles     12 u32 index offset     16 u8 zmin, u8 zmax, u16 tile size (256)     20 u32 flags (0)     24 8 bytes reserved
 *   32  16 x u16       the palette (RGB565)
 *   index: ntiles x { u32 (z << 24) | x, u32 y, u32 offset, u32 length }, sorted by (z, x, y)
 *   tile:  raw deflate (RFC 1951) of 256 x 256 4-bit pixels, two a byte (the high nibble = the left pixel), rows top down = 32768 bytes
 * Web Mercator tiles (the slippy-map numbering, z / x / y). Decoded tiles stay in a cache in the application scratch RAM
 * (O705_APP_AREA: 20 x 32 KiB + the compressed buffer), least recently used out; a tile not in the pack is remembered as missing.
 * Without a pack (or outside it) the map is a plain background with the tile grid: the markers work the same. */
#include "app.h"
#include "ui.h"
#include "map.h"

int32_t inflate_dec(uint8_t *dst, uint32_t osz, const uint8_t *src, uint32_t csz, uint32_t *used);   /* main/installer/inflate.c */
#define PACK "/OPEN705/MAPS/MAP.PAK"
#define TB 32768u                           /* a decoded tile */
#define NC 20
#define ZBUF (O705_APP_AREA + NC * TB)      /* the compressed tile being read (64 KiB) */
#define ZMAX_BYTES 65536u
_Static_assert(NC * TB + ZMAX_BYTES <= O705_APP_AREA_BYTES, "the tile cache fits the application scratch");

struct map_pack map_pk;
static struct { uint32_t zx, y, use; int8_t st; } C[NC];   /* st: 0 free, 1 decoded, -1 missing */
static uint32_t use_n;
uint32_t map_reads, map_decodes, map_misses, map_errors;   /* (tests) */
#define PC_DEPTH 10
static struct { uint32_t zx, y, off, len; } pc[1u << PC_DEPTH];
static uint32_t pc_m[1u << PC_DEPTH];                       /* the entry number + 1 each node holds (0 = not read yet) */
static int map_sz;                                          /* the pack's size when it was opened (v89) */
uint32_t map_pc_hits;                                        /* (tests) */

static uint32_t rd32(const uint8_t *p) { return p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }
int map_open(void)
{
    uint8_t h[64];
    memset(&map_pk, 0, sizeof map_pk);
    memset(C, 0, sizeof C);
    memset(pc_m, 0, sizeof pc_m);                           /* (v89: the probe cache belongs to the pack read before) */
    map_pk.tried = 1;
    map_sz = api_file_size(PACK);                           /* (no I/O: the RT-core keeps the file open; < 0 = none or being written) */
    if (api_file_read(PACK, 0, h, 64) != 64 || memcmp(h, "O7MAP1", 6) || h[18] != 0 || h[19] != 1) return -1;   /* (tile size 256) */
    map_pk.n = rd32(h + 8); map_pk.idx = rd32(h + 12); map_pk.zmin = h[16]; map_pk.zmax = h[17];
    for (int i = 0; i < 16; i++) map_pk.pal[i] = (uint16_t)(h[32 + 2 * i] | h[33 + 2 * i] << 8);
    map_pk.ok = map_pk.n > 0 && map_pk.zmax >= map_pk.zmin && map_pk.zmax <= 18;
    log_printf("map: %s: %u tiles, zoom %u..%u", map_pk.ok ? "pack" : "BAD pack", map_pk.n, map_pk.zmin, map_pk.zmax);
    return map_pk.ok ? 0 : -1;
}
/* 20261221v89: the probe cache. Every search starts with lo = 0, hi = n - 1, so its first probes are always the same entries: the nodes of
 * the top PC_DEPTH levels of the implicit search tree (node 1 = the root, 2k / 2k + 1 = its halves). They are kept here after their first
 * read: a lookup in the 458752-entry Europe index (19 probes) reads the card only from level 10 on, where the rest of the search spans 448
 * entries (14 sectors; the last 5 probes share one sector, which the RT-core's open file keeps). 1023 x 16 bytes. */
static int find(uint32_t zx, uint32_t y, uint32_t *off, uint32_t *len)    /* binary search in the index on the card */
{
    int32_t lo = 0, hi = (int32_t)map_pk.n - 1;
    uint32_t node = 1;
    uint8_t e[16];
    while (lo <= hi) {
        int32_t m = (lo + hi) / 2;
        uint32_t a, b, o, l;
        if (node < (1u << PC_DEPTH) && pc_m[node] == (uint32_t)m + 1u) { a = pc[node].zx; b = pc[node].y; o = pc[node].off; l = pc[node].len; map_pc_hits++; }
        else {
            if (api_file_read(PACK, map_pk.idx + 16u * (uint32_t)m, e, 16) != 16) { map_errors++; return 0; }
            map_reads++;
            a = rd32(e); b = rd32(e + 4); o = rd32(e + 8); l = rd32(e + 12);
            if (node < (1u << PC_DEPTH)) { pc[node].zx = a; pc[node].y = b; pc[node].off = o; pc[node].len = l; pc_m[node] = (uint32_t)m + 1u; }
        }
        if (a == zx && b == y) { *off = o; *len = l; return 1; }
        if (a < zx || (a == zx && b < y)) { lo = m + 1; node = 2 * node + 1; } else { hi = m - 1; node = 2 * node; }
        if (node >= (1u << PC_DEPTH)) node = 1u << PC_DEPTH;  /* (below the cached levels: stays out of range) */
    }
    return 0;
}
const uint8_t *map_tile(int z, uint32_t x, uint32_t y)    /* the 4-bit pixels of a tile, 0 = none */
{
    uint32_t zx = (uint32_t)z << 24 | x, off, len;
    int v = 0;
    { static uint32_t chk; if (map_pk.tried && (map_pk.ok || !(++chk & 511u)) && api_file_size(PACK) != map_sz) map_open(); }   /* (v89) the pack went away / was replaced (an open pack: a size check without I/O) or appeared (no pack: looked for every 512th call) - `sd put2` while running */
    if (!map_pk.ok || z < map_pk.zmin || z > map_pk.zmax) return 0;
    for (int i = 0; i < NC; i++) if (C[i].st && C[i].zx == zx && C[i].y == y) { C[i].use = ++use_n; return C[i].st > 0 ? (const uint8_t *)(O705_APP_AREA + (uint32_t)i * TB) : 0; }
    for (int i = 1; i < NC; i++) if (!C[i].st || (C[v].st && C[i].use < C[v].use)) { v = i; if (!C[i].st) break; }
    C[v].zx = zx; C[v].y = y; C[v].use = ++use_n; C[v].st = -1;
    if (!find(zx, y, &off, &len)) { map_misses++; return 0; }
    if (len > ZMAX_BYTES || api_file_read(PACK, off, (void *)ZBUF, len) != (int)len) { map_errors++; return 0; }
    m_radio_sample();
    if (inflate_dec((uint8_t *)(O705_APP_AREA + (uint32_t)v * TB), TB, (const uint8_t *)ZBUF, len, 0) != (int32_t)TB) { map_errors++; return 0; }
    map_decodes++;
    C[v].st = 1;
    return (const uint8_t *)(O705_APP_AREA + (uint32_t)v * TB);
}

/* ---------------------------------------------------------------- projection (Web Mercator) in Q32 world units */
static float lnf_(float x)                                  /* x > 0 */
{
    int e = 0; float m = x, t, t2, r;
    while (m >= 2.0f) { m *= 0.5f; e++; }
    while (m < 1.0f) { m *= 2.0f; e--; }
    t = (m - 1.0f) / (m + 1.0f); t2 = t * t;
    r = 2.0f * t * (1.0f + t2 / 3.0f + t2 * t2 / 5.0f + t2 * t2 * t2 / 7.0f + t2 * t2 * t2 * t2 / 9.0f);
    return r + (float)e * 0.693147181f;
}
static float sinf_(float x) { float x2 = x * x; return x * (1.0f - x2 / 6.0f * (1.0f - x2 / 20.0f * (1.0f - x2 / 42.0f * (1.0f - x2 / 72.0f)))); }   /* |x| <= pi/2 */
void map_project(int32_t lat_u, int32_t lon_u, uint32_t *u, uint32_t *v)
{
    float lat = (float)lat_u * 1.7453293e-8f, s, y;
    if (lat > 1.4844f) lat = 1.4844f; else if (lat < -1.4844f) lat = -1.4844f;      /* +-85.05 degrees */
    s = sinf_(lat);
    y = 0.5f - lnf_((1.0f + s) / (1.0f - s)) / (4.0f * 3.14159265f);                /* ln(tan(pi/4 + phi/2)) = ln((1 + sin) / (1 - sin)) / 2 */
    *u = (uint32_t)(((int64_t)lon_u + 180000000LL) * 4294967296LL / 360000000LL);
    *v = y <= 0 ? 0u : y >= 1.0f ? 0xFFFFFFFFu : (uint32_t)(y * 4294967296.0f);
}
void map_unproject(uint32_t u, uint32_t v, int32_t *lat_u, int32_t *lon_u)   /* (the view centre for the header) */
{
    float y = (float)v / 4294967296.0f, k = (0.5f - y) * 4.0f * 3.14159265f, e = 1.0f, t = 1.0f, s;
    for (int i = 1; i < 9; i++) { t *= k / 16.0f / (float)i; e += t; }   /* exp(k) = exp(k / 16)^16 */
    for (int i = 0; i < 4; i++) e *= e;
    s = (e - 1.0f) / (e + 1.0f);                                     /* sin(lat) = tanh(k / 2) */
    {   /* asin(s) = atan(s / sqrt(1 - s^2)): Newton square root, the 4-term atan polynomial (+-1e-4 rad) */
        float c2 = 1.0f - s * s, c = c2 > 0.5f ? c2 : 0.5f, a, x, x2, r; int big;
        for (int i = 0; i < 12; i++) c = 0.5f * (c + c2 / c);
        a = s < 0 ? -s : s; big = a > c; x = big ? c / a : a / c; x2 = x * x;
        r = ((-0.0464964749f * x2 + 0.15931422f) * x2 - 0.327622764f) * x2 * x + x;
        if (big) r = 1.57079637f - r;
        if (s < 0) r = -r;
        *lat_u = (int32_t)(r * 57295779.5f); }
    *lon_u = (int32_t)((int64_t)u * 360000000LL / 4294967296LL - 180000000LL);
}

/* ---------------------------------------------------------------- drawing */
static uint16_t def_pal[16];
void map_draw(int x0, int y0, int w, int h, int z, uint32_t cu, uint32_t cv)
{
    int sh = 24 - z;                                            /* Q32 units a pixel = 2^(24 - z) */
    uint32_t tl_u = cu - ((uint32_t)(w / 2) << sh), tl_v = cv - ((uint32_t)(h / 2) << sh);
    uint32_t tx0 = tl_u >> (32 - z), ty0 = tl_v >> (32 - z), ntx = (uint32_t)1 << z;
    int ox = -(int)((tl_u >> sh) & 255u), oy = -(int)((tl_v >> sh) & 255u);   /* where tile tx0 / ty0 starts on the screen */
    const uint16_t *pal = map_pk.ok ? map_pk.pal : def_pal;
    if (!def_pal[0]) { def_pal[0] = RGB565(232, 228, 218); def_pal[1] = RGB565(170, 200, 230); }
    for (int ty = 0; oy + 256 * ty < h; ty++) {
        for (int tx = 0; ox + 256 * tx < w; tx++) {
            uint32_t X = (tx0 + (uint32_t)tx) & (ntx - 1u), Y = ty0 + (uint32_t)ty;
            const uint8_t *t = Y < ntx ? map_tile(z, X, Y) : 0;
            int sx = ox + 256 * tx, sy = oy + 256 * ty;
            int ax = sx < 0 ? 0 : sx, ay = sy < 0 ? 0 : sy, bx = sx + 256 > w ? w : sx + 256, by = sy + 256 > h ? h : sy + 256;
            for (int yy = ay; yy < by; yy++) {
                uint16_t *p = gfx_fb + (y0 + yy) * LCD_W + x0;
                if (!t) {
                    uint16_t c = (yy - sy == 0) ? RGB565(190, 186, 176) : def_pal[0];
                    for (int xx = ax; xx < bx; xx++) p[xx] = xx - sx == 0 ? RGB565(190, 186, 176) : c;
                    continue;
                }
                {
                    const uint8_t *r = t + (uint32_t)(yy - sy) * 128u;
                    for (int xx = ax; xx < bx; xx++) { int px = xx - sx; uint8_t b = r[px >> 1]; p[xx] = pal[(px & 1) ? (b & 15u) : (b >> 4)]; }
                }
                if (!(yy & 31)) m_radio_sample();
            }
        }
    }
}
int map_screen_xy(int x0, int y0, int w, int h, int z, uint32_t cu, uint32_t cv, int32_t lat, int32_t lon, int *sx, int *sy)
{
    uint32_t u, v; int sh = 24 - z; int64_t dx, dy;
    map_project(lat, lon, &u, &v);
    dx = (int64_t)(int32_t)(u - cu) >> sh; dy = (int64_t)(int32_t)(v - cv) >> sh;
    *sx = x0 + w / 2 + (int)dx; *sy = y0 + h / 2 + (int)dy;
    return dx > -4000 && dx < 4000 && dy > -4000 && dy < 4000 && *sx >= x0 && *sx < x0 + w && *sy >= y0 && *sy < y0 + h;
}
