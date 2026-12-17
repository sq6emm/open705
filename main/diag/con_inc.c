/* open705 diagnostic firmware - the USB0 CDC console of the service image (lib/usb0.c: the diagnostics'
 * variant of main/bootloader/core/usb/usb0.c, see lib/README.md) compiled into this image by inclusion, plus one accessor for its transmit queue so that console
 * output never has to wait (a write that fits as a whole cannot block in con_write()). */
#include "lib/usb0.c"
int con_space(void) { return (int)(TXQ - (tx_w - tx_r)); }
