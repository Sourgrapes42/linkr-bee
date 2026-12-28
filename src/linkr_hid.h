/*
 * Linkr Bee USB HID keyboard.
 *
 * The ESP32-S3 native USB port enumerates as a boot keyboard. Keystrokes
 * arrive over the encrypted BLE management channel or the LAN control
 * channel as `@linkr hid type <text>` / `@linkr hid key <mod+...+key>`,
 * so the same web terminal that drives a UART console can also drive a
 * computer that only offers a keyboard.
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#ifndef LINKR_HID_H
#define LINKR_HID_H

#include <stdbool.h>
#include <stddef.h>
#include <zephyr/sys/util.h>

#if IS_ENABLED(CONFIG_LINKR_BLE_BRIDGE_USB_HID)

/* Registers the HID class and the USB device. Called once at boot. */
int linkr_hid_init(void);
/* True once the host configured the device and the HID interface is up. */
bool linkr_hid_ready(void);
/* Types ASCII text; '\n' and '\t' become Enter and Tab. 0 or -errno. */
int linkr_hid_type(const char *text);
/* Presses and releases one combo, e.g. "ctrl+shift+a", "enter", "f5". */
int linkr_hid_key(const char *combo);
/* "hid?" is the only read-only HID body. */
bool linkr_hid_is_readonly(const char *body);
/* Handles "hid ..." bodies; returns true when the body was consumed. */
bool linkr_hid_command(const char *body, char *response, size_t response_size);

#else

static inline int linkr_hid_init(void) { return 0; }
static inline bool linkr_hid_ready(void) { return false; }
static inline bool linkr_hid_is_readonly(const char *body) { return false; }
static inline bool linkr_hid_command(const char *body, char *response,
				      size_t response_size) { return false; }

#endif /* CONFIG_LINKR_BLE_BRIDGE_USB_HID */
#endif /* LINKR_HID_H */

