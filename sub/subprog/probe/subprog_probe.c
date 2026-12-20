/* open705 - probe "subprog" for the SVC probe runtime (open705/probes/common/probe.h): installs
 * the open sub diagnostic firmware into the sub CPU through ICOM's boot block, or puts ICOM's
 * application back. Build it inside the probes tree with these extra sources:
 *     subprog.c subprog_hal_rza1.c (and this file), include path = this directory's parent,
 *     plus the generated headers
 *         subfw_image.h      python3 tools/bin2c.py out/open705_sub_diag.bin subfw_image
 *         icom_aux.h         python3 tools/dat_aux.py <the user's 705E140.dat> --c icom_aux.h
 *                            (only with -DSUBPROG_WITH_ICOM; ICOM code: generated, never committed)
 * Arguments: a0 = 1 install the diagnostic firmware (open stub, read-back verified)
 *            a0 = 2 install ICOM's application with the open stub      (needs SUBPROG_WITH_ICOM)
 *            a0 = 3 install ICOM's application with ICOM's own stub    (needs SUBPROG_WITH_ICOM)
 *            a0 = 4 only check: is the image acceptable (no traffic)
 * Only 0x2000..0xFFFF of the sub flash is ever written. */
#include <stdarg.h>
#include "probe.h"
#include "subprog.h"
#include "subprog_stub_blob.h"
#include "subfw_image.h"
#ifdef SUBPROG_WITH_ICOM
#include "icom_aux.h"
#endif

const char probe_name[] = "subprog";
const uint32_t probe_default_seconds = 300;

void subprog_plat_delay_us(uint32_t us) { pr_delay_us(us); }
uint32_t subprog_plat_ms(void) { return pr_ms(); }
void subprog_plat_log(const char *fmt, ...)
{
    char line[120];
    va_list ap;
    va_start(ap, fmt);
    pr_vsnprintf(line, sizeof line, fmt, ap);
    va_end(ap);
    pr_printf("%s", line);
}

uint32_t probe_main(uint32_t a0, uint32_t a2, uint32_t a3)
{
    struct subprog_job j = { subfw_image, 0x2000, sizeof subfw_image, subprog_stub_blob,
                             (uint16_t)sizeof subprog_stub_blob, SUBPROG_STUB_OPEN, 0, 0, 0, 0, 0 };
    struct subprog_result r;
    int e;
    (void)a2; (void)a3;
    switch (a0) {
    case 1:
        break;
    case 4:
        e = subprog_check_image(&j);
        pr_printf("subprog: image check %d (%s)", e, subprog_strerror(e));
        return e ? PR_E_HW : PR_OK;
#ifdef SUBPROG_WITH_ICOM
    case 3:
        j.stub = icom_aux1; j.stub_len = (uint16_t)sizeof icom_aux1; j.stub_kind = SUBPROG_STUB_ICOM;
        /* fall through */
    case 2:
        j.image = icom_aux2 + 0x2000; j.image_len = 0xE000; j.boot_ref = icom_aux2;
        break;
#endif
    default:
        pr_printf("subprog: step %u not available in this build", a0);
        return PR_E_ARG;
    }
    subprog_rza1_open();
    e = subprog_run(subprog_rza1_hal(), &j, &r);
    pr_printf("subprog: step %u -> %d (%s), %u blocks programmed, %u verified, boot crc %08x/%08x",
              a0, e, subprog_strerror(e), r.blocks_programmed, r.blocks_verified,
              r.boot_crc_before, r.boot_crc_after);
    return e ? PR_E_HW : PR_OK;
}
