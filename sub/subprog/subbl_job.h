/* open705 - main-CPU side of a sub-CPU boot-region replacement (docs/SUB_BOOTLOADER.md section 5).
 *
 * subbl_job_build() makes the application image that carries out the replacement on the sub-CPU: the
 * boot-region writer code (subcpu/out/open705_subbbw.bin, 0xE000 bytes) + a job for "old region -> new region".
 * The result is installed like any application (subprog_run with the open stub, boot_ref = old region); after
 * the sub-CPU's next start it rewrites its boot region by itself, retires (erases its own last page) and
 * waits in the new region's updater. Same output as subcpu/tools/mkbbw.py (emu/test_subbl.py compares them).
 *
 * The caller then MUST NOT pulse SCRES while it waits (one page of the job is a brick window): poll with
 * subprog_run(..., SUBPROG_F_NO_RETRY) until the updater answers (up to SUBBL_JOB_WAIT_MS), then install the
 * application through the new region.
 */
#ifndef SUBBL_JOB_H
#define SUBBL_JOB_H
#include <stdint.h>

#define SUBBL_REGION     0x2000u
#define SUBBL_APP_LEN    0xE000u
#define SUBBL_JOB_WAIT_MS 60000u
#define SUBBL_ICOM_CRC   0x0F92C1C0u   /* IC-705 sub boot block (radio read-back, 705E140.dat aux2[0..0x1FFF]) */

enum {
    SUBBL_OK = 0,
    SUBBL_E_CODE = -50,        /* BBW code image: wrong size, or data in the job area / CRC word */
    SUBBL_E_UNKNOWN = -51,     /* a region is neither an open705 bootloader (descriptor) nor ICOM's boot block */
    SUBBL_E_DESC = -52,        /* open705 bootloader descriptor CRC wrong */
    SUBBL_E_PATHS = -53,       /* boot paths share a page other than 0, 1, 28, or one misses page 28 */
    SUBBL_E_VECTORS = -54,     /* pages 0/1 differ (they are never written) */
};

/* out: SUBBL_APP_LEN bytes for flash 0x08002000. 0 or SUBBL_E_*. */
int subbl_job_build(const uint8_t *code, uint32_t code_len, const uint8_t *old_region,
                    const uint8_t *new_region, uint8_t *out);
/* boot path page mask of a boot region image (bit n = page n of 128 bytes); 0 = unknown / bad descriptor */
uint64_t subbl_region_mask(const uint8_t *region, int *err);
#endif
