/*
 * Linkr Bee status display: a small monochrome OLED (SH1106/SSD1306 over I2C)
 * showing the same states the status LED blinks, plus the LAN address and a
 * QR code of the LAN access token.
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#ifndef LINKR_DISPLAY_H
#define LINKR_DISPLAY_H

#include <stdbool.h>
#include <zephyr/sys/util.h>

#if IS_ENABLED(CONFIG_LINKR_BLE_BRIDGE_DISPLAY)
int linkr_display_init(void);
/* State inputs; the display polls WiFi/HID/LAN itself. */
void linkr_display_set_ble(bool attached);
#else
static inline int linkr_display_init(void) { return 0; }
static inline void linkr_display_set_ble(bool attached) { ARG_UNUSED(attached); }
#endif /* CONFIG_LINKR_BLE_BRIDGE_DISPLAY */
#endif /* LINKR_DISPLAY_H */

