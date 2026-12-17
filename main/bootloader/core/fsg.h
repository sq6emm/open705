/* open705 bootloader - time bound for every FatFs call. Include AFTER fatfs/ff.h.
 * Each f_xxx() call arms a deadline; the disk layer (diskio.c) fails all sector I/O once it has
 * passed, so a corrupt FAT or a card that answers slowly forever cannot hang the image: the call
 * returns an error, the SD side is marked dead and everything else keeps running. */
#ifndef FSG_H
#define FSG_H
#define FS_CALL_LIMIT_MS 20000u
extern uint32_t fs_deadline;
extern int fs_timed_out;
static inline void fs_arm(void) { fs_deadline = (ms_now() + FS_CALL_LIMIT_MS) | 1u; }
#define f_mount(...)    (fs_arm(), f_mount(__VA_ARGS__))
#define f_open(...)     (fs_arm(), f_open(__VA_ARGS__))
#define f_close(...)    (fs_arm(), f_close(__VA_ARGS__))
#define f_read(...)     (fs_arm(), f_read(__VA_ARGS__))
#define f_write(...)    (fs_arm(), f_write(__VA_ARGS__))
#define f_lseek(...)    (fs_arm(), f_lseek(__VA_ARGS__))
#define f_sync(...)     (fs_arm(), f_sync(__VA_ARGS__))
#define f_opendir(...)  (fs_arm(), f_opendir(__VA_ARGS__))
#define f_readdir(...)  (fs_arm(), f_readdir(__VA_ARGS__))
#define f_closedir(...) (fs_arm(), f_closedir(__VA_ARGS__))
#define f_unlink(...)   (fs_arm(), f_unlink(__VA_ARGS__))
#define f_rename(...)   (fs_arm(), f_rename(__VA_ARGS__))
#define f_mkdir(...)    (fs_arm(), f_mkdir(__VA_ARGS__))
#define f_stat(...)     (fs_arm(), f_stat(__VA_ARGS__))
#endif
