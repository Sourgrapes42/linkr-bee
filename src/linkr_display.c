/*
 * Linkr Bee status display: a 128x64 monochrome OLED on I2C (SH1106/SSD1306).
 *
 * Page 1 repeats what the status LED blinks (BLE attached, WiFi associated,
 * LAN bridge up, HID keyboard ready, uptime) together with the LAN address;
 * page 2 shows the LAN access token as a QR code for phone clients. All large
 * buffers live in PSRAM where the board has it; the display is refreshed from
 * the system workqueue so no thread stack is added.
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "linkr_display.h"

#if IS_ENABLED(CONFIG_LINKR_BLE_BRIDGE_DISPLAY)

#include <ctype.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>

#include <zephyr/device.h>
#include <zephyr/drivers/display.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/net/net_ip.h>
#include <zephyr/sys/atomic.h>
#include <zephyr/sys/util.h>

#include "ext_ram.h"
#include "linkr_hid.h"
#include "wifi.h"
#include "ws_bridge.h"
#include "qrcodegen/qrcodegen.h"

LOG_MODULE_DECLARE(linkr_ble_bridge, LOG_LEVEL_INF);

#define DISP_NODE DT_CHOSEN(zephyr_display)
#define DISP_W DT_PROP(DISP_NODE, width)
#define DISP_H DT_PROP(DISP_NODE, height)
#define FB_SIZE ((DISP_W * DISP_H) / 8)
#define TICK_MS 500
#define QR_SCALE 2

BUILD_ASSERT(DISP_W % 8 == 0 && DISP_H % 8 == 0, "display must be byte-aligned");

static const struct device *const display = DEVICE_DT_GET(DISP_NODE);
static uint8_t fb[FB_SIZE] LINKR_EXT_RAM_BSS;
/* qrcodegen works in two scratch buffers; both go to PSRAM as well. */
static uint8_t qr_temp[qrcodegen_BUFFER_LEN_FOR_VERSION(3)] LINKR_EXT_RAM_BSS;
static uint8_t qr_code[qrcodegen_BUFFER_LEN_FOR_VERSION(3)] LINKR_EXT_RAM_BSS;

static void display_tick(struct k_work *work);

static K_WORK_DELAYABLE_DEFINE(display_work, display_tick);

static atomic_t ble_attached;
static bool have_token;
static char lan_token[32 + 1];
static int last_page = -1;
static uint32_t last_second;

/* ---- 5x8 font ------------------------------------------------------- */

#define GLYPH_W 5
#define GLYPH_H 8
#define ADVANCE (GLYPH_W + 1)

/* Classic 5x7 bitmap font (public domain), column-major, LSB = top row,
 * ASCII 0x20..0x7E. */
static const uint8_t font5x8[95][5] = {
	{ 0x00,0x00,0x00,0x00,0x00 },
	{ 0x00,0x00,0x5F,0x00,0x00 },
	{ 0x00,0x07,0x00,0x07,0x00 },
	{ 0x14,0x7F,0x14,0x7F,0x14 },
	{ 0x24,0x2A,0x7F,0x2A,0x12 },
	{ 0x23,0x13,0x08,0x64,0x62 },
	{ 0x36,0x49,0x55,0x22,0x50 },
	{ 0x00,0x05,0x03,0x00,0x00 },
	{ 0x00,0x1C,0x22,0x41,0x00 },
	{ 0x00,0x41,0x22,0x1C,0x00 },
	{ 0x08,0x2A,0x1C,0x2A,0x08 },
	{ 0x08,0x08,0x3E,0x08,0x08 },
	{ 0x00,0x50,0x30,0x00,0x00 },
	{ 0x08,0x08,0x08,0x08,0x08 },
	{ 0x00,0x60,0x60,0x00,0x00 },
	{ 0x20,0x10,0x08,0x04,0x02 },
	{ 0x3E,0x51,0x49,0x45,0x3E },
	{ 0x00,0x42,0x7F,0x40,0x00 },
	{ 0x42,0x61,0x51,0x49,0x46 },
	{ 0x21,0x41,0x45,0x4B,0x31 },
	{ 0x18,0x14,0x12,0x7F,0x10 },
	{ 0x27,0x45,0x45,0x45,0x39 },
	{ 0x3C,0x4A,0x49,0x49,0x30 },
	{ 0x01,0x71,0x09,0x05,0x03 },
	{ 0x36,0x49,0x49,0x49,0x36 },
	{ 0x06,0x49,0x49,0x29,0x1E },
	{ 0x00,0x36,0x36,0x00,0x00 },
	{ 0x00,0x56,0x36,0x00,0x00 },
	{ 0x00,0x08,0x14,0x22,0x41 },
	{ 0x14,0x14,0x14,0x14,0x14 },
	{ 0x41,0x22,0x14,0x08,0x00 },
	{ 0x02,0x01,0x51,0x09,0x06 },
	{ 0x32,0x49,0x79,0x41,0x3E },
	{ 0x7E,0x11,0x11,0x11,0x7E },
	{ 0x7F,0x49,0x49,0x49,0x36 },
	{ 0x3E,0x41,0x41,0x41,0x22 },
	{ 0x7F,0x41,0x41,0x22,0x1C },
	{ 0x7F,0x49,0x49,0x49,0x41 },
	{ 0x7F,0x09,0x09,0x01,0x01 },
	{ 0x3E,0x41,0x41,0x51,0x32 },
	{ 0x7F,0x08,0x08,0x08,0x7F },
	{ 0x00,0x41,0x7F,0x41,0x00 },
	{ 0x20,0x40,0x41,0x3F,0x01 },
	{ 0x7F,0x08,0x14,0x22,0x41 },
	{ 0x7F,0x40,0x40,0x40,0x40 },
	{ 0x7F,0x02,0x04,0x02,0x7F },
	{ 0x7F,0x04,0x08,0x10,0x7F },
	{ 0x3E,0x41,0x41,0x41,0x3E },
	{ 0x7F,0x09,0x09,0x09,0x06 },
	{ 0x3E,0x41,0x51,0x21,0x5E },
	{ 0x7F,0x09,0x19,0x29,0x46 },
	{ 0x46,0x49,0x49,0x49,0x31 },
	{ 0x01,0x01,0x7F,0x01,0x01 },
	{ 0x3F,0x40,0x40,0x40,0x3F },
	{ 0x1F,0x20,0x40,0x20,0x1F },
	{ 0x7F,0x20,0x18,0x20,0x7F },
	{ 0x63,0x14,0x08,0x14,0x63 },
	{ 0x03,0x04,0x78,0x04,0x03 },
	{ 0x61,0x51,0x49,0x45,0x43 },
	{ 0x00,0x00,0x7F,0x41,0x41 },
	{ 0x02,0x04,0x08,0x10,0x20 },
	{ 0x41,0x41,0x7F,0x00,0x00 },
	{ 0x04,0x02,0x01,0x02,0x04 },
	{ 0x40,0x40,0x40,0x40,0x40 },
	{ 0x00,0x01,0x02,0x04,0x00 },
	{ 0x20,0x54,0x54,0x54,0x78 },
	{ 0x7F,0x48,0x44,0x44,0x38 },
	{ 0x38,0x44,0x44,0x44,0x20 },
	{ 0x38,0x44,0x44,0x48,0x7F },
	{ 0x38,0x54,0x54,0x54,0x18 },
	{ 0x08,0x7E,0x09,0x01,0x02 },
	{ 0x08,0x14,0x54,0x54,0x3C },
	{ 0x7F,0x08,0x04,0x04,0x78 },
	{ 0x00,0x44,0x7D,0x40,0x00 },
	{ 0x20,0x40,0x44,0x3D,0x00 },
	{ 0x00,0x7F,0x10,0x28,0x44 },
	{ 0x00,0x41,0x7F,0x40,0x00 },
	{ 0x7C,0x04,0x18,0x04,0x78 },
	{ 0x7C,0x08,0x04,0x04,0x78 },
	{ 0x38,0x44,0x44,0x44,0x38 },
	{ 0x7C,0x14,0x14,0x14,0x08 },
	{ 0x08,0x14,0x14,0x18,0x7C },
	{ 0x7C,0x08,0x04,0x04,0x08 },
	{ 0x48,0x54,0x54,0x54,0x20 },
	{ 0x04,0x3F,0x44,0x40,0x20 },
	{ 0x3C,0x40,0x40,0x20,0x7C },
	{ 0x1C,0x20,0x40,0x20,0x1C },
	{ 0x3C,0x40,0x30,0x40,0x3C },
	{ 0x44,0x28,0x10,0x28,0x44 },
	{ 0x0C,0x50,0x50,0x50,0x3C },
	{ 0x44,0x64,0x54,0x4C,0x44 },
	{ 0x00,0x08,0x36,0x41,0x00 },
	{ 0x00,0x00,0x7F,0x00,0x00 },
	{ 0x00,0x41,0x36,0x08,0x00 },
	{ 0x08,0x08,0x2A,0x1C,0x08 },
};

static void px(int x, int y, bool on)
{
	if (x < 0 || y < 0 || x >= DISP_W || y >= DISP_H) {
		return;
	}
	uint8_t mask = BIT(y % 8);
	size_t i = (y / 8) * DISP_W + x;
	if (on) {
		fb[i] |= mask;
	} else {
		fb[i] &= ~mask;
	}
}

static void draw_text(int x, int y, const char *text)
{
	for (; *text; text++) {
		unsigned int c = (unsigned char)*text - 0x20;

		if (c >= ARRAY_SIZE(font5x8)) {
			c = '?' - 0x20;
		}
		for (int col = 0; col < GLYPH_W; col++) {
			for (int row = 0; row < GLYPH_H; row++) {
				px(x + col, y + row, (font5x8[c][col] & BIT(row)) != 0);
			}
		}
		x += ADVANCE;
		if (x >= DISP_W) {
			break;
		}
	}
}

/* ---- Pages ----------------------------------------------------------- */

static void render_status(void)
{
	char line[32];
	char ip[NET_IPV4_ADDR_LEN];
	uint32_t seconds = (uint32_t)(k_uptime_get() / 1000);

	memset(fb, 0, sizeof(fb));
	(void)linkr_wifi_ip(ip, sizeof(ip));
	draw_text(0, 0, "LINKR BEE " CONFIG_LINKR_BLE_BRIDGE_FIRMWARE_VERSION);
	if (ip[0]) {
		snprintf(line, sizeof(line), "WiFi %s", ip);
	} else {
		snprintf(line, sizeof(line), "WiFi %s",
			 linkr_wifi_state_name(linkr_wifi_get_state()));
	}
	draw_text(0, 8, line);
	snprintf(line, sizeof(line), "BLE %s LAN %d HID %s",
		 atomic_get(&ble_attached) ? "1" : "0", linkr_ws_clients(),
		 IS_ENABLED(CONFIG_LINKR_BLE_BRIDGE_USB_HID) ? (linkr_hid_ready() ? "ok" : "--") : "n/a");
	draw_text(0, 16, line);
	snprintf(line, sizeof(line), "ws %s  up %02u:%02u:%02u",
		 linkr_ws_is_enabled() ? "on" : "off", seconds / 3600U, (seconds / 60U) % 60U,
		 seconds % 60U);
	draw_text(0, 24, line);
	draw_text(0, 40, have_token ? "token: see QR page" : "token: none (LAN open)");
	last_second = seconds;
}

static void render_token(void)
{
	memset(fb, 0, sizeof(fb));
	if (!have_token) {
		draw_text(0, 0, "LAN token");
		draw_text(0, 16, "@s token off:");
		draw_text(0, 24, "no token (open)");
		return;
	}
	/* Alphanumeric mode keeps a 32-digit hex token at version 2 (25 modules);
	 * version 3 (29) still fits at 2 px per module under one text row. */
	for (size_t i = 0; i < 32; i++) {
		lan_token[i] = toupper((unsigned char)lan_token[i]);
	}
	if (!qrcodegen_encodeText(lan_token, qr_temp, qr_code, qrcodegen_Ecc_LOW, 1, 3,
				  qrcodegen_Mask_AUTO, true)) {
		draw_text(0, 0, "token");
		draw_text(0, 16, lan_token);
		draw_text(0, 24, lan_token + 16);
		return;
	}
	int n = qrcodegen_getSize(qr_code);
	int size = n * QR_SCALE;
	int x0 = (DISP_W - size) / 2;
	int y0 = DISP_H - size - 1;

	draw_text(0, 0, "LAN token / scan");
	for (int y = 0; y < n; y++) {
		for (int x = 0; x < n; x++) {
			if (!qrcodegen_getModule(qr_code, x, y)) {
				continue;
			}
			for (int dy = 0; dy < QR_SCALE; dy++) {
				for (int dx = 0; dx < QR_SCALE; dx++) {
					px(x0 + x * QR_SCALE + dx, y0 + y * QR_SCALE + dy, true);
				}
			}
		}
	}
}

static int flush_fb(void)
{
	struct display_buffer_descriptor desc = {
		.buf_size = sizeof(fb),
		.width = DISP_W,
		.height = DISP_H,
		.pitch = DISP_W,
	};

	return display_write(display, 0, 0, &desc, fb);
}

static void display_tick(struct k_work *work)
{
	ARG_UNUSED(work);
	char token[32 + 1];
	size_t token_len = linkr_ws_token(token, sizeof(token));
	bool token_changed = false;

	if (token_len == 32) {
		if (!have_token || memcmp(lan_token, token, sizeof(lan_token)) != 0) {
			memcpy(lan_token, token, sizeof(lan_token));
			have_token = true;
			token_changed = true;
		}
	} else if (have_token) {
		have_token = false;
		token_changed = true;
	}

	int page = 0;
	if (have_token) {
		int64_t period_ms = CONFIG_LINKR_BLE_BRIDGE_DISPLAY_PAGE_SECONDS * 1000;

		page = (int)((k_uptime_get() / period_ms) & 1);
	}
	if (page != 0) {
		/* Refresh the QR page only when the token changed; it has no clock. */
		if (page != last_page || token_changed) {
			render_token();
			(void)flush_fb();
		}
	} else {
		uint32_t second = (uint32_t)(k_uptime_get() / 1000);

		if (page != last_page || token_changed || second != last_second) {
			render_status();
			(void)flush_fb();
		}
	}
	last_page = page;
	k_work_reschedule(&display_work, K_MSEC(TICK_MS));
}

void linkr_display_set_ble(bool attached)
{
	atomic_set(&ble_attached, attached ? 1 : 0);
}

int linkr_display_init(void)
{
	if (!device_is_ready(display)) {
		LOG_WRN("Status display %s is not ready", display->name);
		return -ENODEV;
	}
	/* 1 = lit pixel; invert here if a panel ships with inverted polarity. */
	int err = display_set_pixel_format(display, PIXEL_FORMAT_MONO10);
	if (err) {
		LOG_WRN("Display pixel format not set: %d", err);
	}
	err = display_blanking_off(display);
	if (err) {
		LOG_WRN("Display blanking off failed: %d", err);
	}
	k_work_schedule(&display_work, K_MSEC(100));
	LOG_INF("Status display %ux%u on %s", DISP_W, DISP_H, display->name);
	return 0;
}

#endif /* CONFIG_LINKR_BLE_BRIDGE_DISPLAY */
