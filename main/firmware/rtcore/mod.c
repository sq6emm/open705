/* open705 product firmware - the module manager (api/mod.h, main/modules/include/o705mod.h; docs/MODULES.md). GPL-3.0-or-later.
 *
 * Modules live ONLY in the radio's flash: the module directory "O705MDIR" follows the resident image (4 KiB aligned) inside the
 * firmware-main payload, so the bootloader's / installer's CRC-32 + SHA-256 of the payload cover them, and they are read straight
 * from the memory-mapped SPI flash (XIP window). A module runs only when the SHA-256 of its unpacked image is the one in the
 * manifest compiled into this resident image (mod_manifest.c, tools/mkmod.py).
 *
 * Load (main loop, mod_poll, at most MOD_SLICE_US a pass, never while the transmitter holds the RF path):
 *   container header + CRC -> RAM check + a slot of the module arena -> per 16 KiB chunk: flash -> staging buffer (CRC-32 of
 *   the stored bytes), raw inflate into the slot, SHA-256 -> hash == manifest -> header (magic, ABI, sizes, name) -> relocation
 *   (word += base) -> .bss zeroed -> D-cache clean / I-cache invalidate -> init(api) (guarded: a fault there drops the module only).
 * Unload: users 0 -> fini (guarded) -> the slot and the module's api->alloc blocks freed.
 * Module arena 0x20010000-0x200FFFFF (960 KiB; the RAM below the image the M0 map left unused, cached once the MMU is on):
 * first-fit list of blocks (4 KiB granules for module images, 64 bytes for api->alloc), no compaction - modules are few and big. */
#include "rt.h"
#include "api.h"
#include "mod.h"
#include "o705mod.h"
#include "tx.h"

#define MOD_ARENA_LO  0x20010000u
#define MOD_ARENA_HI  0x20100000u
#define MOD_XIP_FWM   0x18100000u           /* the firmware-main package in the XIP window (flash 0x100000) */
#define MOD_MAX       12u                   /* manifest entries handled */
#define MOD_NBLK      24u
#define MOD_SLICE_US  6000u                 /* one pass of the loader at most (the watchdog's late-feed limit is 80 ms) */
#define MOD_FAULTS    3u                    /* faults before a module is refused until the next start */

extern uint8_t __image_end[];
int32_t inflate_dec(uint8_t *dst, uint32_t osz, const uint8_t *src, uint32_t csz, uint32_t *used);    /* main/installer/inflate.c */
int  svc_setjmp(uint32_t jb[12]);
void svc_longjmp(uint32_t jb[12], int v);
void mmu_sync_code(uint32_t a, uint32_t n);

struct blk { uint32_t a, n; int8_t owner; };          /* owner: manifest index, -1 = free (never stored) */
static struct blk B[MOD_NBLK];
static uint32_t nblk, arena_hi = MOD_ARENA_HI;

enum { S_IDLE = 0, S_WANT, S_LOAD, S_READY };
static struct mstate {
    uint8_t  s, used, faulted, faults;              /* used: a user took it since this load */
    int8_t   err;                                 /* last error (MOD_E*) or 0 */
    uint16_t users;
    uint32_t base, ram, t_req, t_err, t_ready, load_ms, load_cpu_us, slice_max_us, loads, unloads, fault_pc;
    const struct o705_mod_hdr *h;
    int8_t   dep[2];                              /* the dependencies held: manifest index + 1, 0 = none */
    char     why[64];
} M[MOD_MAX];

static struct {
    int      on, idx, phase;
    const uint8_t *c;                             /* the container in the XIP window */
    uint32_t n_chunks, ci, zpos, rdone, crc;
    sha256_t sha;
    uint32_t cpu_us;
    const uint8_t *sha_p; uint32_t sha_n;          /* the chunk unpacked last, to be hashed */
} J = { 0, -1, 0, 0, 0, 0, 0, 0, 0, { { 0 }, 0, { 0 }, 0 }, 0 };
static uint8_t zbuf[O705_MOD_CHUNK + 512u];
static int mod_cur = -1;                          /* the module whose init / fini / test call runs (api->alloc owner) */
static volatile uint8_t mod_in_call;
static uint32_t mod_jb[12];
uint32_t mod_slice_max_us;                        /* the longest loader pass since the start (console, tests) */
static int hold[MOD_MAX];                         /* users the console holds (`mod load`) */
static uint8_t hold_want[MOD_MAX];                /* `mod load` while it loads: held once ready */

static uint32_t rd32(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }
static int find(const char *name)
{
    for (uint32_t i = 0; i < mod_manifest_n && i < MOD_MAX; i++) if (!strcmp(mod_manifest[i].name, name)) return (int)i;
    return -1;
}
static void why(int i, int err, const char *fmt, ...)
{
    va_list ap; va_start(ap, fmt); vsnprintf_(M[i].why, sizeof M[i].why, fmt, ap); va_end(ap);
    M[i].err = (int8_t)err; M[i].t_err = ms_now();
    log_printf("mod: %s refused: %s", mod_manifest[i].name, M[i].why);
}

/* ---- the arena */
static uint32_t blk_alloc(uint32_t n, uint32_t align, int owner)
{
    uint32_t a = MOD_ARENA_LO;
    if (nblk >= MOD_NBLK || !n) return 0;
    for (uint32_t k = 0; k <= nblk; k++) {
        uint32_t lim = k < nblk ? B[k].a : arena_hi;
        a = (a + align - 1u) & ~(align - 1u);
        if (a + n <= lim && a + n > a) {
            for (uint32_t j = nblk; j > k; j--) B[j] = B[j - 1];
            B[k].a = a; B[k].n = n; B[k].owner = (int8_t)owner; nblk++;
            return a;
        }
        if (k < nblk) a = B[k].a + B[k].n;
    }
    return 0;
}
static void blk_free_at(uint32_t k) { for (; k + 1u < nblk; k++) B[k] = B[k + 1u]; nblk--; }
static void blk_free_owner(int owner) { for (uint32_t k = 0; k < nblk;) if (B[k].owner == owner) blk_free_at(k); else k++; }
static uint32_t largest_free(void)
{
    uint32_t a = MOD_ARENA_LO, best = 0;
    for (uint32_t k = 0; k <= nblk; k++) {
        uint32_t lim = k < nblk ? B[k].a : arena_hi, ga = (a + 4095u) & ~4095u;
        if (lim > ga && lim - ga > best) best = lim - ga;
        if (k < nblk) a = B[k].a + B[k].n;
    }
    return best;
}

/* ---- the API table handed to every module */
static void *api_alloc(uint32_t n)
{
    uint32_t a;
    if (mod_cur < 0) { log_printf("mod: api->alloc outside a module's init: refused"); return 0; }
    a = blk_alloc((n + 63u) & ~63u, 64u, mod_cur);
    if (a) memset((void *)a, 0, n);
    return (void *)a;
}
static void api_free(void *p) { for (uint32_t k = 0; k < nblk; k++) if (B[k].a == (uint32_t)p && B[k].owner >= 0 && (uint32_t)p != M[B[k].owner].base) { blk_free_at(k); return; } }
static void api_sha(const void *p, uint32_t n, uint8_t out[32]) { sha256_t c; sha256_init(&c); sha256_update(&c, p, n); sha256_final(&c, out); }
static void *api_iq(void) { return api_iq_ring(); }
static const struct o705_modapi API = {
    O705_MODAPI_ABI, O705_MODAPI_MINOR, sizeof(struct o705_modapi),
    log_printf, snprintf_, api_time_ms, api_time_us, api_alloc, api_free, crc32_upd, inflate_dec, api_sha, api_cmd, api_iq,
};

/* ---- the directory in the flash */
static const uint8_t *mdir(uint32_t *len)
{
    const uint8_t *f = (const uint8_t *)MOD_XIP_FWM, *d;
    uint32_t plen, off = ((uint32_t)(__image_end - (uint8_t *)0x20100000u) + 4095u) & ~4095u, n, nb;
    if (memcmp(f, "O705FWM1", 8) || rd32(f + 48) != 0x20100000u) return 0;
    plen = rd32(f + 56);
    if (plen < off + 24u || plen > 0x00F00000u) return 0;
    d = f + 256u + off;
    if (memcmp(d, O705_MDIR_MAGIC, 8) || rd32(d + 8) != 1u) return 0;
    n = rd32(d + 12); nb = rd32(d + 16);
    if (n > 32u || nb > plen - off || 24u + 20u * n > nb) return 0;
    if (crc32_upd(crc32_upd(0, d, 20), d + 24, 20u * n) != rd32(d + 20)) return 0;
    *len = nb;
    return d;
}
static const uint8_t *container(const char *name, uint32_t *clen)
{
    uint32_t dl, n;
    const uint8_t *d = mdir(&dl);
    if (!d) return 0;
    n = rd32(d + 12);
    for (uint32_t k = 0; k < n; k++) {
        const uint8_t *e = d + 24u + 20u * k;
        uint32_t off = rd32(e + 12), ln = rd32(e + 16);
        if (strncmp((const char *)e, name, O705_MOD_NAME)) continue;
        if (off > dl || ln > dl - off || ln < 80u) return 0;
        *clen = ln;
        return d + off;
    }
    return 0;
}

/* ---- guarded calls into a module: a fault there drops the module, the main loop goes on */
int mod_fault_recover(struct regs *r, int kind)       /* rtcore/fault.c, before anything else */
{
    if (!mod_in_call || (r->cpsr & 0x1Fu) != 0x13u || (kind != EXC_DABT && kind != EXC_PABT && kind != EXC_UNDEF)) return 0;
    mod_in_call = 0;
    mod_fault_note(r->pc, r->lr);
    svc_longjmp(mod_jb, 1);
    return 1;
}
static int guarded(int i, int (*fn)(const struct o705_modapi *), void (*vfn)(void), int *rc)
{
    int prev = mod_cur;
    if (svc_setjmp(mod_jb)) { mod_cur = prev; return -1; }
    mod_cur = i; mod_in_call = 1;
    if (fn) *rc = fn(&API); else vfn();
    mod_in_call = 0; mod_cur = prev;
    return 0;
}

static void release_deps(int i) { for (int k = 0; k < 2; k++) if (M[i].dep[k]) { int j = M[i].dep[k] - 1; M[i].dep[k] = 0; mod_put(mod_manifest[j].name); } }
static void drop(int i, int call_fini)
{
    struct mstate *m = &M[i];
    if (call_fini && m->h && m->h->fini) { int rc = 0; (void)rc; guarded(i, 0, m->h->fini, &rc); }
    blk_free_owner(i);
    release_deps(i);
    m->s = S_IDLE; m->users = 0; m->h = 0; m->base = 0; m->unloads++;
}

int mod_fault_note(uint32_t pc, uint32_t lr)
{
    for (uint32_t i = 0; i < mod_manifest_n && i < MOD_MAX; i++) {
        struct mstate *m = &M[i];
        if (m->s != S_READY && !(m->s == S_LOAD)) continue;
        if (!m->base) continue;
        if ((pc - m->base < m->ram) || (lr - m->base < m->ram)) {
            m->faulted = 1; m->fault_pc = pc - m->base < m->ram ? pc - m->base : lr - m->base;
            log_printf("mod: FAULT inside module %s at +0x%x: it is dropped", mod_manifest[i].name, m->fault_pc);
            return 1;
        }
    }
    return 0;
}

/* ---- requests */
static int retry_ok(int i)
{
    struct mstate *m = &M[i];
    switch (m->err) {
    case 0: return 1;
    case MOD_EFAULT: return 1;                                                              /* (a fresh copy; MOD_FAULTS of them, then disabled) */
    case MOD_ENOMEM: case MOD_EINIT: case MOD_EBUSY: return ms_now() - m->t_err >= 1000u;   /* (may succeed later) */
    default: return 0;                                                                      /* bad image / hash / ABI / disabled: sticky */
    }
}
const void *mod_get(const char *name, int *status)
{
    int i = find(name), st;
    struct mstate *m;
    if (i < 0) { if (status) *status = MOD_EUNKNOWN; return 0; }
    m = &M[i];
    if (m->s == S_READY && !m->faulted) { m->users++; m->used = 1; if (status) *status = MOD_READY; return m->h->exports; }
    if (m->s == S_IDLE) {
        if (!retry_ok(i)) { if (status) *status = m->err; return 0; }
        m->s = S_WANT; m->t_req = ms_now(); m->err = 0; m->why[0] = 0;
    }
    st = MOD_PENDING;
    if (status) *status = st;
    return 0;
}
void mod_put(const char *name)
{
    int i = find(name);
    if (i < 0) return;
    if (M[i].s != S_READY || M[i].faulted || !M[i].users) return;     /* (not loaded, or faulted: mod_poll drops it without fini) */
    M[i].users--;                                                   /* (the unload itself: mod_poll at 0 users - so this is safe in a fault handler) */
}
int mod_state(const char *name)
{
    int i = find(name);
    if (i < 0) return MOD_EUNKNOWN;
    if (M[i].s == S_READY) return MOD_READY;
    if (M[i].s == S_WANT || M[i].s == S_LOAD) return MOD_PENDING;
    return M[i].err ? M[i].err : MOD_ENOENT;
}
const char *mod_why(const char *name) { int i = find(name); return i < 0 ? "unknown module" : M[i].why; }

/* ---- the loader */
enum { P_START = 0, P_CHUNKS, P_CHECK, P_RELOC, P_INIT };
static void fail(int err) { int i = J.idx; blk_free_owner(i); release_deps(i); M[i].s = S_IDLE; M[i].base = 0; M[i].h = 0; J.on = 0; (void)err; }
static int start_job(int i)
{
    const struct mod_manifest *mf = &mod_manifest[i];
    struct mstate *m = &M[i];
    uint32_t clen, raw, nc, zn;
    const uint8_t *c = container(mf->name, &clen);
    memset(&J, 0, sizeof J); J.idx = i; J.on = 1; m->s = S_LOAD;
    if (m->faults >= MOD_FAULTS) { why(i, MOD_EDISABLED, "faulted %u times: refused until the next start", m->faults); fail(0); return -1; }
    if (!c) { why(i, MOD_ENOENT, "not in the module directory of the flash"); fail(0); return -1; }
    raw = rd32(c + 20); nc = rd32(c + 28); zn = rd32(c + 32);
    if (memcmp(c, O705_MODZ_MAGIC, 8) || crc32_upd(0, c, 76) != rd32(c + 76) || strncmp((const char *)c + 8, mf->name, O705_MOD_NAME) ||
        rd32(c + 24) != O705_MOD_CHUNK || nc != (raw + O705_MOD_CHUNK - 1u) / O705_MOD_CHUNK || zn > clen - 80u || 4u * nc > zn) {
        why(i, MOD_EBAD, "container header invalid"); fail(0); return -1;
    }
    if (raw != mf->raw_bytes) { why(i, MOD_EHASH, "size %u is not the manifest's %u", raw, mf->raw_bytes); fail(0); return -1; }
    if (mf->ram_bytes + mf->heap_bytes > largest_free()) {
        why(i, MOD_ENOMEM, "not enough module RAM: needs %u K, largest free %u K", (mf->ram_bytes + mf->heap_bytes + 1023u) / 1024u, largest_free() / 1024u);
        fail(0); return -1;
    }
    m->base = blk_alloc(mf->ram_bytes, 4096u, i);
    if (!m->base) { why(i, MOD_ENOMEM, "no slot of %u K", mf->ram_bytes / 1024u); fail(0); return -1; }
    m->ram = mf->ram_bytes;
    J.c = c; J.n_chunks = nc; J.zpos = 80u + 4u * nc; J.crc = crc32_upd(0, c + 80, 4u * nc);
    sha256_init(&J.sha);
    J.phase = P_CHUNKS;
    return 0;
}
static int step_chunk(void)
{
    int i = J.idx;
    const struct mod_manifest *mf = &mod_manifest[i];
    uint32_t cs = rd32(J.c + 80u + 4u * J.ci), zn = rd32(J.c + 32), want, used = 0;
    uint8_t *dst = (uint8_t *)M[i].base + J.ci * O705_MOD_CHUNK;
    int32_t got;
    if (cs > sizeof zbuf || J.zpos + cs > 80u + zn) { why(i, MOD_EBAD, "chunk %u size", J.ci); return -1; }
    memcpy(zbuf, J.c + J.zpos, cs);                         /* (through RAM: the XIP window is strongly ordered) */
    J.crc = crc32_upd(J.crc, zbuf, cs);
    want = J.ci + 1u < J.n_chunks ? O705_MOD_CHUNK : mf->raw_bytes - J.ci * O705_MOD_CHUNK;
    got = inflate_dec(dst, want, zbuf, cs, &used);
    if (got != (int32_t)want) { why(i, MOD_EBAD, "chunk %u does not unpack (%d)", J.ci, (int)got); return -1; }
    J.sha_p = dst; J.sha_n = want;                         /* (hashed in the next step: unpack and hash ~1.5 ms each at 192 MIPS) */
    J.zpos += cs; J.ci++;
    if (J.ci == J.n_chunks) {
        if (J.crc != rd32(J.c + 36)) { why(i, MOD_EBAD, "container CRC-32"); return -1; }
        J.phase = P_CHECK;
    }
    return 0;
}
int mod_data_step(const char *name, void *dst, uint32_t cap, struct mod_data *d)      /* (mod.h; the staging buffer is only used inside one call) */
{
    uint32_t cs, want, used = 0;
    if (!d->c) {
        uint32_t clen = 0, h[20];
        const uint8_t *c = container(name, &clen);
        if (!c) return MOD_ENOENT;
        memcpy(h, c, 80);
        if (memcmp(h, O705_MODZ_MAGIC, 8) || crc32_upd(0, h, 76) != h[19]) return MOD_EBAD;
        d->raw = h[5]; d->n = h[7]; d->crc = 0;
        if (h[6] != O705_MOD_CHUNK || !d->raw || d->n != (d->raw + O705_MOD_CHUNK - 1u) / O705_MOD_CHUNK || h[8] > clen - 80u || 4u * d->n > h[8]) return MOD_EBAD;
        if (d->raw > cap) return MOD_ENOMEM;
        d->ci = 0; d->zpos = 80u + 4u * d->n; d->done = 0; d->c = c;
        for (uint32_t k = 0; k < d->n; k++) { uint32_t w = rd32(c + 80u + 4u * k); d->crc = crc32_upd(d->crc, &w, 4); }
        return 1;
    }
    cs = rd32(d->c + 80u + 4u * d->ci);
    want = d->ci + 1u < d->n ? O705_MOD_CHUNK : d->raw - d->ci * O705_MOD_CHUNK;
    if (cs > sizeof zbuf || d->zpos + cs > 80u + rd32(d->c + 32)) return MOD_EBAD;
    memcpy(zbuf, d->c + d->zpos, cs);
    d->crc = crc32_upd(d->crc, zbuf, cs);
    if (inflate_dec((uint8_t *)dst + d->ci * O705_MOD_CHUNK, want, zbuf, cs, &used) != (int32_t)want) return MOD_EBAD;
    d->zpos += cs; d->done += want;
    if (++d->ci < d->n) return 1;
    return d->crc == rd32(d->c + 36) ? 0 : MOD_EBAD;
}
static int check_image(void)
{
    int i = J.idx;
    const struct mod_manifest *mf = &mod_manifest[i];
    const struct o705_mod_hdr *h = (const struct o705_mod_hdr *)M[i].base;
    uint8_t dig[32];
    sha256_final(&J.sha, dig);
    if (memcmp(dig, mf->sha256, 32)) { why(i, MOD_EHASH, "SHA-256 is not the manifest's: refused"); return -1; }
    if (memcmp(h->magic, O705_MOD_MAGIC, 8) || h->hdr_bytes != sizeof *h || strncmp(h->name, mf->name, O705_MOD_NAME)) { why(i, MOD_EBAD, "module header"); return -1; }
    if (h->abi != O705_MODAPI_ABI || h->api_min > O705_MODAPI_MINOR) { why(i, MOD_EABI, "API %u.%u needed, firmware %u.%u", h->abi, h->api_min, O705_MODAPI_ABI, O705_MODAPI_MINOR); return -1; }
    if (h->image_bytes < sizeof *h || h->image_bytes + 4u * h->reloc_n != mf->raw_bytes || h->image_bytes + h->bss_bytes > M[i].ram) { why(i, MOD_EBAD, "module sizes"); return -1; }
    J.phase = P_RELOC; J.rdone = 0;
    return 0;
}
static int step_reloc(void)
{
    int i = J.idx;
    uint8_t *base = (uint8_t *)M[i].base;
    const struct o705_mod_hdr *h = (const struct o705_mod_hdr *)base;
    const uint8_t *tab = base + h->image_bytes;
    uint32_t end = J.rdone + 8192u < h->reloc_n ? J.rdone + 8192u : h->reloc_n;
    for (; J.rdone < end; J.rdone++) {
        uint32_t o = rd32(tab + 4u * J.rdone), v;
        uint8_t *p = base + o;
        if (o > h->image_bytes - 4u) { why(i, MOD_EBAD, "relocation %u outside the image", J.rdone); return -1; }
        v = rd32(p) + (uint32_t)base;
        p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);
    }
    if (J.rdone == h->reloc_n) {
        memset(base + h->image_bytes, 0, M[i].ram - h->image_bytes);       /* .bss (and the relocation table under it) */
        mmu_sync_code((uint32_t)base, h->image_bytes);
        J.phase = P_INIT;
    }
    return 0;
}
static void finish(void)
{
    int i = J.idx, rc = 0;
    struct mstate *m = &M[i];
    m->h = (const struct o705_mod_hdr *)m->base;
    if (guarded(i, m->h->init, 0, &rc) || m->faulted) {
        m->faulted = 0; m->faults++;
        why(i, m->faults >= MOD_FAULTS ? MOD_EDISABLED : MOD_EFAULT, "CPU fault in its init at +0x%x", m->fault_pc);
        blk_free_owner(i); release_deps(i); m->s = S_IDLE; m->h = 0; m->base = 0; J.on = 0; return;
    }
    if (rc) { why(i, MOD_EINIT, "its init returned %d", rc); blk_free_owner(i); release_deps(i); m->s = S_IDLE; m->h = 0; m->base = 0; J.on = 0; return; }
    m->s = S_READY; m->used = 0; m->t_ready = ms_now(); m->loads++; m->load_ms = ms_now() - m->t_req; m->load_cpu_us = J.cpu_us;
    J.on = 0;
    log_printf("mod: %s %s loaded at 0x%08x: %u bytes, RAM %u K, %u relocations, %u ms (CPU %u us, longest pass %u us)", mod_manifest[i].name,
               m->h->version, m->base, m->h->image_bytes, m->ram / 1024u, m->h->reloc_n, m->load_ms, m->load_cpu_us, m->slice_max_us);
}
static int wanted_as_dep(int j)       /* a module waiting to load needs j */
{
    for (uint32_t i = 0; i < mod_manifest_n && i < MOD_MAX; i++)
        if (M[i].s == S_WANT) for (int k = 0; k < 2; k++) { const char *d = mod_manifest[i].deps[k]; if (d && d[0] && !strcmp(d, mod_manifest[j].name)) return 1; }
    return 0;
}
static int deps_ready(int i)         /* the dependencies (manifest): loaded first, held by the dependent, released at its unload */
{
    int ok = 1;
    for (int k = 0; k < 2; k++) {
        const char *d = mod_manifest[i].deps[k];
        int j, st;
        if (!d || !d[0] || M[i].dep[k]) continue;
        j = find(d);
        if (j < 0 || j == i) { why(i, MOD_ENOENT, "dependency '%s' is not in the manifest", d); M[i].s = S_IDLE; return 0; }
        if (mod_get(d, &st)) { M[i].dep[k] = (int8_t)(j + 1); continue; }
        if (st != MOD_PENDING) {
            why(i, MOD_ENOENT, "dependency %s refused: %s", d, M[j].why); M[i].s = S_IDLE;
            for (int q = 0; q < 2; q++) if (M[i].dep[q]) { mod_put(mod_manifest[M[i].dep[q] - 1].name); M[i].dep[q] = 0; }
            return 0;
        }
        ok = 0;
    }
    return ok;
}
void mod_poll(void)
{
    uint32_t t0, el;
    for (uint32_t i = 0; i < mod_manifest_n && i < MOD_MAX; i++) {          /* faulted modules (rtcore/fault.c): dropped, no fini */
        if (!M[i].faulted || M[i].s == S_LOAD) continue;
        M[i].faulted = 0; M[i].faults++; hold[i] = 0;
        drop((int)i, 0);
        for (uint32_t j = 0; j < mod_manifest_n && j < MOD_MAX; j++)          /* (a dependent's hold on it is gone with it) */
            for (int k = 0; k < 2; k++) if (M[j].dep[k] == (int8_t)(i + 1)) M[j].dep[k] = 0;
        why((int)i, M[i].faults >= MOD_FAULTS ? MOD_EDISABLED : MOD_EFAULT, "CPU fault at +0x%x (%u)", M[i].fault_pc, M[i].faults);
    }
    for (uint32_t i = 0; i < mod_manifest_n && i < MOD_MAX; i++) {
        if (hold_want[i] && M[i].s == S_READY) { hold_want[i] = 0; M[i].users++; M[i].used = 1; hold[i]++; }   /* (`mod load` while it was loading) */
        if (hold_want[i] && M[i].s == S_IDLE) hold_want[i] = 0;                                 /* (refused) */
        if (M[i].s == S_READY && !M[i].users && (M[i].used || ms_now() - M[i].t_ready > 2000u) && !wanted_as_dep((int)i)) {   /* (a fresh load waits 2 s for its user) */                                                  /* the last user is gone: unload */
            log_printf("mod: %s unloaded (%u loads)", mod_manifest[i].name, M[i].loads);
            drop((int)i, 1);
        }
    }
    if (tx_rx_busy()) return;                                              /* (never while transmitting) */
    if (!J.on) {
        for (uint32_t i = 0; i < mod_manifest_n && i < MOD_MAX; i++)
            if (M[i].s == S_WANT && deps_ready((int)i)) { M[i].slice_max_us = 0; start_job((int)i); break; }
        if (!J.on) return;
    }
    t0 = api_time_us();
    while (J.on) {
        int rc = 0;
        if (J.sha_n) { sha256_update(&J.sha, J.sha_p, J.sha_n); J.sha_n = 0; }
        else if (J.phase == P_CHUNKS) rc = step_chunk();
        else if (J.phase == P_CHECK) rc = check_image();
        else if (J.phase == P_RELOC) rc = step_reloc();
        else { J.cpu_us += api_time_us() - t0; finish(); break; }
        if (rc) { fail(rc); break; }
        if (api_time_us() - t0 >= MOD_SLICE_US / 2u) break;              /* (a step is <= ~2 ms at 192 MIPS: the pass stays under MOD_SLICE_US) */
    }
    el = api_time_us() - t0;
    if (J.on) J.cpu_us += el;
    if (J.idx >= 0 && el > M[J.idx].slice_max_us) M[J.idx].slice_max_us = el;
    if (el > mod_slice_max_us) mod_slice_max_us = el;
}

/* ---- console `mod ...` (tests, service) */
static const char *sname(int i)
{
    static const char *const s[] = { "idle", "wanted", "loading", "ready" };
    return M[i].s == S_IDLE && M[i].err ? "refused" : s[M[i].s];
}
static int word(const char **a, char *w, int cap)
{
    int n = 0;
    while (**a == ' ') (*a)++;
    while (**a && **a != ' ' && n < cap - 1) w[n++] = *(*a)++;
    w[n] = 0;
    while (**a == ' ') (*a)++;
    return n;
}
struct modtest_x { uint32_t ver; int (*add)(int, int); int (*fault)(int); uint32_t (*sum)(void); const char *(*hello)(void); uint32_t (*heap)(void); };
int mod_console(const char *a, char *o, int cap)
{
    char cmd[16], nm[16];
    int n = 0, i;
    word(&a, cmd, sizeof cmd); word(&a, nm, sizeof nm);
    i = find(nm);
    if (!cmd[0] || !strcmp(cmd, "list")) {
        uint32_t dl = 0; const uint8_t *d = mdir(&dl);
        n += snprintf_(o + n, cap - n, "mod: API %u.%u, arena 0x%08x-0x%08x, largest free %u K, directory %s (%u bytes), longest pass %u us\n",
                       O705_MODAPI_ABI, O705_MODAPI_MINOR, MOD_ARENA_LO, arena_hi, largest_free() / 1024u, d ? "ok" : "none", dl, mod_slice_max_us);
        for (uint32_t k = 0; k < mod_manifest_n && k < MOD_MAX && n < cap - 160; k++) {
            uint32_t cl = 0; const uint8_t *c = container(mod_manifest[k].name, &cl);
            n += snprintf_(o + n, cap - n, "%-8s %-7s users %u base 0x%08x ram %u stored %u loads %u load_ms %u cpu_us %u slice_us %u faults %u why '%s'\n",
                           mod_manifest[k].name, sname((int)k), M[k].users, M[k].base, mod_manifest[k].ram_bytes, c ? cl : 0u, M[k].loads, M[k].load_ms,
                           M[k].load_cpu_us, M[k].slice_max_us, M[k].faults, M[k].why);
        }
        return n;
    }
    if (!strcmp(cmd, "arena")) {                     /* `mod arena <KiB>`: the arena's top (tests: a short-RAM refusal); 0 = all */
        uint32_t kb = 0; for (const char *p = nm; *p >= '0' && *p <= '9'; p++) kb = kb * 10u + (uint32_t)(*p - '0');
        arena_hi = kb ? MOD_ARENA_LO + kb * 1024u : MOD_ARENA_HI; if (arena_hi > MOD_ARENA_HI) arena_hi = MOD_ARENA_HI;
        return snprintf_(o, cap, "mod: arena 0x%08x-0x%08x, largest free %u K", MOD_ARENA_LO, arena_hi, largest_free() / 1024u);
    }
    if (i < 0) return snprintf_(o, cap, "mod: unknown module '%s' (mod list)", nm);
    if (!strcmp(cmd, "load")) {                      /* the console holds one user while loaded */
        int st; const void *x = mod_get(nm, &st);
        if (x) { hold[i]++; return snprintf_(o, cap, "mod: %s ready (held by the console: %d)", nm, hold[i]); }
        if (st == MOD_PENDING) { hold_want[i] = 1; return snprintf_(o, cap, "mod: %s loading", nm); }
        return snprintf_(o, cap, "mod: %s refused (%d): %s", nm, st, M[i].why);
    }
    if (!strcmp(cmd, "unload")) { while (hold[i] > 0) { hold[i]--; mod_put(nm); } return snprintf_(o, cap, "mod: %s %s", nm, sname(i)); }
    if (!strcmp(cmd, "retry")) { M[i].err = 0; M[i].why[0] = 0; if (!strcmp(a, "all")) M[i].faults = 0; return snprintf_(o, cap, "mod: %s may load again", nm); }
    if (!strcmp(cmd, "call")) {                      /* the test module only: `mod call MODTEST add|sum|hello|fault|heap` */
        const struct modtest_x *x; char fn[12]; int rc = 0, r2 = 0;
        if (strcmp(nm, "MODTEST") || M[i].s != S_READY) return snprintf_(o, cap, "mod: MODTEST is not loaded");
        x = M[i].h->exports; word(&a, fn, sizeof fn);
        if (x->ver != 1u) return snprintf_(o, cap, "mod: MODTEST exports version %u", x->ver);
        if (svc_setjmp(mod_jb)) { mod_cur = -1; return snprintf_(o, cap, "mod: MODTEST faulted: dropped at the next pass"); }
        mod_cur = i; mod_in_call = 1;
        if (!strcmp(fn, "add")) rc = x->add(40, 2);
        else if (!strcmp(fn, "sum")) rc = (int)x->sum();
        else if (!strcmp(fn, "heap")) rc = (int)x->heap();
        else if (!strcmp(fn, "fault")) rc = x->fault(1);
        else if (!strcmp(fn, "hello")) { mod_in_call = 0; mod_cur = -1; return snprintf_(o, cap, "mod: hello '%s'", x->hello()); }
        else r2 = -1;
        mod_in_call = 0; mod_cur = -1;
        return r2 ? snprintf_(o, cap, "mod: call add|sum|hello|heap|fault") : snprintf_(o, cap, "mod: %s = %d", fn, rc);
    }
    return snprintf_(o, cap, "mod list | load <name> | unload <name> | retry <name> [all] | arena <KiB> | call MODTEST <fn>");
}
