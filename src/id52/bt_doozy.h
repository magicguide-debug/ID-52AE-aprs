#ifndef ID52_BT_DOOZY_H
#define ID52_BT_DOOZY_H

#include <stdint.h>

/* ==========================================================================
 * ICOM ID-52 (52E127) Bluetooth SPP Terminal Mode (ID-52 PLUS v2 Protocol)
 * Enables direct Bluetooth connection to PA7LIM Doozy for Android without a
 * hotspot or USB cable, while preserving 100% stock USB Terminal Mode when
 * Bluetooth SPP is not connected.
 * ========================================================================== */

/* Hook 1 @ 0xFFEBBDAB (replaces bsr.a 0xFFE86565 in BT task) */
uint32_t bt_doozy_hook_bt_rx_has(void);

/* Hook 2 @ 0xFFEE3BF0 (replaces bsr.a 0xFFEBF97F in DV Data BT SPP poll) */
uint32_t bt_doozy_hook_spp_poll_guard(void);

/* Hook 3 @ 0xFFEE3CB3 (replaces bsr.w 0xFFEE3223; bsr.w 0xFFEE35B0 in DVGW tick) */
void bt_doozy_dvgw_tick(void);

#endif /* ID52_BT_DOOZY_H */
