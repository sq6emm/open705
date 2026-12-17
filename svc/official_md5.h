/* Allow-list of official Icom IC-705 update files accepted by `restoredat` without an explicit
 * md5= argument (whole-file MD5). Extend at build time; a file that is not listed can still be
 * used by stating its MD5 on the command line (the container's own MD5 must be valid in any case). */
static const struct { const char *name; uint8_t md5[16]; } official_md5[] = {
    {"705E140.dat", {0x2c,0x9c,0x1d,0x7f,0x3f,0xc8,0x0e,0xf1,0x73,0xe0,0x1d,0x84,0x1c,0xd1,0x24,0x8a}},
};
