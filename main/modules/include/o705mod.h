/* open705 - the loadable module ABI (docs/MODULES.md). Shared by the resident firmware (main/firmware/rtcore/mod.c, the
 * manager) and every module (main/modules/<name>/). GPL-3.0-or-later.
 *
 * A module is linked on its own at address 0 (main/modules/mod.ld), no symbol of the firmware is visible to it: it reaches
 * the firmware ONLY through the API table below (a struct of function pointers handed to its init), and the firmware
 * reaches it only through the header (init / fini / exports). tools/mkmod.py turns the ELF into the raw image
 *
 *   [struct o705_mod_hdr | .text .rodata | .data]  image_bytes   (loaded at the slot base, every ABS32 word + base)
 *   [u32 reloc offset] x reloc_n                    (applied, then overwritten by .bss: RAM = image + max(bss, relocs))
 *
 * and stores it compressed ("O705MODZ", independent 8 KiB raw-deflate chunks) in the module directory ("O705MDIR") that
 * follows the resident image inside the firmware-main payload. The SHA-256 of the raw image is in the manifest compiled into
 * the resident image: a module whose hash is not there is never run.
 *
 * Versioning: O705_MODAPI_ABI changes when anything of the header layout or of an existing API field changes (a module of
 * another ABI is refused); O705_MODAPI_MINOR grows when fields are APPENDED to struct o705_modapi (a module asks for the
 * lowest minor it needs in api_min; it may test api->size before using a field newer than that). */
#ifndef O705MOD_H
#define O705MOD_H
#include <stdint.h>
#include <stddef.h>

#define O705_MOD_MAGIC    "O705MOD1"
#define O705_MODZ_MAGIC   "O705MODZ"
#define O705_MDIR_MAGIC   "O705MDIR"
#define O705_MODAPI_ABI   1u
#define O705_MODAPI_MINOR 1u                  /* 1 (20261225): blob() */
#define O705_MOD_CHUNK    8192u           /* raw bytes per deflate chunk (the last one shorter): ~3 ms to unpack + hash at 192 MIPS */
#define O705_MOD_NAME     12              /* name field: up to 11 characters + NUL, upper case, no blanks */

#define O705_MOD_F_FPU    0x1u            /* uses VFP / NEON (softfp): called from the main loop only, never from an interrupt */

struct o705_modapi;

/* at offset 0 of every module (128 bytes, little-endian). Fields marked (mkmod) are written by tools/mkmod.py after the link. */
struct o705_mod_hdr {
    char     magic[8];                    /* O705_MOD_MAGIC */
    uint16_t abi;                         /* O705_MODAPI_ABI the module was built against */
    uint16_t api_min;                     /* lowest O705_MODAPI_MINOR it needs */
    uint32_t hdr_bytes;                   /* sizeof(struct o705_mod_hdr) */
    char     name[O705_MOD_NAME];         /* "CWNN" */
    char     version[20];                 /* the module's own version text */
    uint32_t image_bytes;                 /* (mkmod) header .. end of .data */
    uint32_t bss_bytes;                   /* (mkmod) */
    uint32_t reloc_n;                     /* (mkmod) u32 offsets after the image */
    uint32_t heap_bytes;                  /* arena bytes the module takes with api->alloc in its init (checked before the load) */
    uint32_t flags;                       /* O705_MOD_F_* */
    char     deps[2][O705_MOD_NAME];      /* modules that must be loaded first ("" = none) */
    int    (*init)(const struct o705_modapi *api);   /* 0 = ready; anything else = the load fails (the module is freed) */
    void   (*fini)(void);                 /* before the slot is freed (not after a fault: its state is undefined then); may be 0 */
    const void *exports;                  /* the module's own function table (its header in main/modules/<name>/) */
    uint32_t exports_ver;                 /* version of that table (the client checks it) */
    uint32_t rsv[5];
};

/* the firmware's side (struct version O705_MODAPI_ABI.O705_MODAPI_MINOR). Main loop context only. */
struct o705_modapi {
    uint16_t abi, minor;                  /* O705_MODAPI_ABI, O705_MODAPI_MINOR of the firmware */
    uint32_t size;                        /* sizeof(struct o705_modapi) of the firmware */
    /* logging, text, time */
    int      (*log)(const char *fmt, ...);                      /* one line into the firmware log (console `log`) */
    int      (*snprintf)(char *b, int cap, const char *fmt, ...);
    uint32_t (*time_ms)(void);
    uint32_t (*time_us)(void);                                  /* free-running microseconds (wraps) */
    /* memory: module-owned blocks from the module arena, freed with the module at its unload at the latest */
    void    *(*alloc)(uint32_t bytes);                          /* 64-byte aligned, zeroed; 0 = no room */
    void     (*free)(void *p);
    /* helpers */
    uint32_t (*crc32)(uint32_t crc, const void *p, uint32_t n); /* zlib CRC-32, start with 0 */
    int32_t  (*inflate)(uint8_t *dst, uint32_t osz, const uint8_t *src, uint32_t csz, uint32_t *used);  /* raw deflate: bytes out, < 0 bad */
    void     (*sha256)(const void *p, uint32_t n, uint8_t out[32]);
    /* the RT-core: the in-chip API (main/firmware/api/o705api.h), as the application uses it */
    uint32_t (*api_cmd)(uint16_t type, const void *payload, uint16_t n);   /* a command message (settings, streams, ...): its seq, 0 = not sent */
    void    *(*iq_ring)(void);                                  /* struct o705_iqring * (read head_set / data, write tail_set) */
    /* minor 1 (20261225): a data entry "O705DAT1" of the module directory (tools/mkmod.py payload NAME=file): its data in the XIP
       window (strongly ordered, read-only), 64-byte aligned, *bytes long; 0 = none. Not checked here: the module checks the SHA-256
       of what it copies against its own constant (the manifest pins the module, the module pins its data). */
    const void *(*blob)(const char *name, uint32_t *bytes);
    /* (minor 2+: UI hooks, settings helpers, file reads of data packs - appended here, docs/MODULES.md "API growth") */
};

/* "O705MODZ": a compressed module (in the module directory). 80 bytes, then u32 csize[n_chunks], then the chunks. */
struct o705_modz {
    char     magic[8];
    char     name[O705_MOD_NAME];
    uint32_t raw_bytes;                   /* image + relocation table */
    uint32_t chunk;                       /* O705_MOD_CHUNK */
    uint32_t n_chunks;
    uint32_t z_bytes;                     /* the chunk table + the chunks */
    uint32_t z_crc;                       /* CRC-32 of those z_bytes */
    uint8_t  sha256[32];                  /* of the raw image (information: the manifest's copy is the one checked) */
    uint32_t rsv;
    uint32_t hcrc;                        /* CRC-32 of bytes 0..75 */
};

/* "O705MDIR": the module directory (4 KiB aligned after the resident image in the payload). 24 bytes, entries, containers. */
struct o705_mdir {
    char     magic[8];
    uint32_t version;                     /* 1 */
    uint32_t n;                           /* entries */
    uint32_t bytes;                       /* the whole directory incl. the containers */
    uint32_t hcrc;                        /* CRC-32 of bytes 0..19 + the n entries */
};
struct o705_mdir_ent { char name[O705_MOD_NAME]; uint32_t off, len; };   /* off: from the directory start */

/* a module's own definition (in one of its .c files):
 *   O705_MODULE("CWNN", "20261219", my_init, my_fini, &my_exports, 1, 0, O705_MOD_F_FPU);
 * O705_MODULE_DEPS(...) variant for dependencies. The API pointer is kept in o705_api (main/modules/rt/modrt.c). */
#define O705_MODULE_DEPS(nm, ver, ini, fin, exp, expver, heap, fl, d0, d1)                                             \
    const struct o705_mod_hdr o705_mod_hdr __attribute__((section(".mod_hdr"), used)) = {                             \
        O705_MOD_MAGIC, O705_MODAPI_ABI, O705_MODAPI_MINOR, sizeof(struct o705_mod_hdr), nm, ver, 0, 0, 0, heap, fl,  \
        { d0, d1 }, ini, fin, exp, expver, { 0, 0, 0, 0, 0 } }
#define O705_MODULE(nm, ver, ini, fin, exp, expver, heap, fl) O705_MODULE_DEPS(nm, ver, ini, fin, exp, expver, heap, fl, "", "")
extern const struct o705_modapi *o705_api;

#if defined(__STDC_VERSION__) && __STDC_VERSION__ >= 201112L
_Static_assert(sizeof(struct o705_mod_hdr) == 128, "o705_mod_hdr layout");
_Static_assert(sizeof(struct o705_modz) == 80, "o705_modz layout");
_Static_assert(sizeof(struct o705_mdir) == 24 && sizeof(struct o705_mdir_ent) == 20, "o705_mdir layout");
#endif
#endif
