/* open705 product firmware - the one declaration main/drivers/i2c.c needs of the power manager (main/diag/m_power.h). Since 20261216 the product has
 * the gated charge manager (rtcore/power.c, from main/diag/m_power.c): power_charger_write_allowed() says yes only inside the manager's own
 * write step and only for ICOM's register values, so i2c_write() refuses every other charger write - and, as always, channel 0 and the
 * EEPROM devices 0x50..0x57. */
#ifndef M_POWER_H
#define M_POWER_H
#include <stdint.h>
int power_charger_write_allowed(uint8_t reg, const uint8_t *buf, int n);
#endif
