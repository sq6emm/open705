/* open705 product firmware - the USB links of the external sessions (M4 WP-A, docs/M4_PLAN.md). The driver is usbcdc.c (composite:
 * function 0 = the service console through con_*, function 1 = the data port); until M4 this file included main/diag/lib/usb0.c.
 *
 *   usb1  function 1: a session while the host holds DTR (cdc_acm: the tty is open), USB configured (VBUS / unconfigure end it);
 *         policy EXT_POL_USB (control lease and CI-V PTT allowed: the cable is the operator's own)
 *   con   function 0 after the console command `civ on` (fallback for hosts that bind only the first ACM function): the port is
 *         the engine's until DTR drops after a session, or the first byte of a session is no protocol byte (a human typing:
 *         the console comes back). While the fallback holds the port, console.c reads nothing. */
#include "rt.h"
#include "ext.h"

volatile int usbcon_fallback;
static struct ext_sess *s_usb1, *s_con;
static uint8_t con_had_session;

static int usb1_up(void) { return usbcdc_connected(1); }
static int usb1_read(void *b, int n) { return usbcdc_read(1, b, n); }
static int usb1_write(const void *b, int n) { return usbcdc_write(1, b, n); }
static int usb1_space(void) { return usbcdc_space(1); }
static const struct ext_link L_usb1 = { "usb1", usb1_up, usb1_read, usb1_write, usb1_space };

static int con_up_(void)
{
    if (!usbcon_fallback) return 0;
    if (!usbcdc_configured()) { usbcon_fallback = 0; log_printf("usb: console fallback ended (USB unconfigured)"); return 0; }
    if (s_con && s_con->proto == EXT_P_REFUSED) { usbcon_fallback = 0; log_printf("usb: console fallback ended (no CI-V / API byte): console again"); return 0; }
    if (s_con && s_con->proto != EXT_P_NONE) con_had_session = 1;
    if (!usbcdc_dtr(0)) {
        if (con_had_session) { usbcon_fallback = 0; con_had_session = 0; log_printf("usb: console fallback ended (DTR dropped): console again"); }
        return 0;                                       /* (DTR low before any session: waiting for the CI-V program to open the port) */
    }
    return 1;
}
static int con_read_(void *b, int n) { return usbcdc_read(0, b, n); }
static int con_write_(const void *b, int n) { return usbcdc_write(0, b, n); }
static int con_space_(void) { return usbcdc_space(0); }
static const struct ext_link L_con = { "con", con_up_, con_read_, con_write_, con_space_ };

void usbcon_ext_init(void)
{
    s_usb1 = ext_open(&L_usb1, EXT_POL_USB);
    s_con = ext_open(&L_con, EXT_POL_USB);
}
int usbcon_civ_on(void)
{
    if (!s_con) return 0;
    con_had_session = 0;
    usbcon_fallback = 1;
    log_printf("usb: console fallback: function 0 is the CI-V / framed API port until DTR drops (a non-protocol byte gives it back)");
    return 1;
}
