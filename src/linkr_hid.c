/*
 * Linkr Bee USB HID keyboard (ESP32-S3 native USB, Zephyr USB device stack).
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "linkr_hid.h"

#if IS_ENABLED(CONFIG_LINKR_BLE_BRIDGE_USB_HID)

#include <ctype.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>

#include <zephyr/device.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/sys/atomic.h>
#include <zephyr/sys/util.h>
#include <zephyr/usb/usbd.h>
#include <zephyr/usb/class/usbd_hid.h>
#include <zephyr/drivers/usb/usb_buf.h>

LOG_MODULE_DECLARE(linkr_ble_bridge, LOG_LEVEL_INF);

#define REPORT_SIZE 8
/* Boot keyboards poll at 1 ms; 5 ms between reports keeps every host happy. */
#define KEY_GAP_MS 5

/* USB HID usage IDs, Keyboard/Keypad page (0x07). */
enum hid_usage {
	USAGE_A = 0x04,
	USAGE_ENTER = 0x28,
	USAGE_ESC = 0x29,
	USAGE_BACKSPACE = 0x2a,
	USAGE_TAB = 0x2b,
	USAGE_SPACE = 0x2c,
	USAGE_1 = 0x1e,
	USAGE_0 = 0x27,
	USAGE_F1 = 0x3a,
	USAGE_PAUSE = 0x48,
	USAGE_INSERT = 0x49,
	USAGE_HOME = 0x4a,
	USAGE_PAGEUP = 0x4b,
	USAGE_DELETE = 0x4c,
	USAGE_END = 0x4d,
	USAGE_PAGEDOWN = 0x4e,
	USAGE_RIGHT = 0x4f,
	USAGE_LEFT = 0x50,
	USAGE_DOWN = 0x51,
	USAGE_UP = 0x52,
	USAGE_APP = 0x65,
};

enum hid_mod {
	MOD_LCTRL = 0x01,
	MOD_LSHIFT = 0x02,
	MOD_LALT = 0x04,
	MOD_LGUI = 0x08,
	MOD_RCTRL = 0x10,
	MOD_RSHIFT = 0x20,
	MOD_RALT = 0x40,
	MOD_RGUI = 0x80,
};

static const uint8_t report_desc[] = HID_KEYBOARD_REPORT_DESC();
static const struct device *const hid_dev = DEVICE_DT_GET_ONE(zephyr_hid_device);

USBD_DEVICE_DEFINE(linkr_usbd, DEVICE_DT_GET(DT_NODELABEL(zephyr_udc0)),
		   CONFIG_LINKR_BLE_BRIDGE_USB_HID_VID,
		   CONFIG_LINKR_BLE_BRIDGE_USB_HID_PID);
USBD_DESC_LANG_DEFINE(linkr_lang);
USBD_DESC_MANUFACTURER_DEFINE(linkr_mfr, "Linkr Bee");
USBD_DESC_PRODUCT_DEFINE(linkr_product, "Linkr Bee Keyboard");
IF_ENABLED(CONFIG_HWINFO, (USBD_DESC_SERIAL_NUMBER_DEFINE(linkr_sn)));
USBD_DESC_CONFIG_DEFINE(linkr_cfg_desc, "HID Keyboard");
/* Bus powered: the board is fed from the target computer's USB port. */
USBD_CONFIGURATION_DEFINE(linkr_fs_config, 0, CONFIG_LINKR_BLE_BRIDGE_USB_HID_MAX_POWER,
			  &linkr_cfg_desc);

static const char *const class_blocklist[] = { "dfu_dfu", NULL };

UDC_STATIC_BUF_DEFINE(hid_report, REPORT_SIZE);

static atomic_t iface_ready;
static atomic_t host_ready;

#define HID_CHECK(expr) do {						\
	int err_ = (expr);							\
	if (err_ != 0) {							\
		LOG_ERR("USB HID: %s failed: %d", #expr, err_);			\
		return err_;							\
	}									\
} while (0)

/* ---- USB device callbacks ------------------------------------------- */

static void hid_iface_ready(const struct device *dev, const bool ready)
{
	ARG_UNUSED(dev);
	atomic_set(&iface_ready, ready ? 1 : 0);
	LOG_INF("USB HID keyboard interface %s", ready ? "ready" : "not ready");
}

static int hid_get_report(const struct device *dev, const uint8_t type, const uint8_t id,
			  const uint16_t len, uint8_t *const buf)
{
	ARG_UNUSED(dev);
	ARG_UNUSED(type);
	if (id != 0 || len != REPORT_SIZE) {
		return -ENOTSUP;
	}
	/* The last report is not cached; an all-zero report is a valid answer. */
	memset(buf, 0, len);
	return 0;
}

static int hid_verify_set_report(const struct device *dev, const uint8_t type,
				  const uint8_t id, const uint16_t len)
{
	ARG_UNUSED(dev);
	if (type != HID_REPORT_TYPE_OUTPUT || id != 0 || len != 1) {
		return -ENOTSUP;
	}
	return 0;
}

static int hid_set_report(const struct device *dev, const uint8_t type, const uint8_t id,
			  const uint16_t len, const uint8_t *const buf)
{
	ARG_UNUSED(dev);
	ARG_UNUSED(type);
	ARG_UNUSED(id);
	ARG_UNUSED(len);
	ARG_UNUSED(buf);
	/* Keyboard LED state is accepted and ignored. */
	return 0;
}

static const struct hid_device_ops hid_ops = {
	.iface_ready = hid_iface_ready,
	.get_report = hid_get_report,
	.verify_set_report = hid_verify_set_report,
	.set_report = hid_set_report,
};

static void usbd_msg_cb(struct usbd_context *const ctx, const struct usbd_msg *const msg)
{
	switch (msg->type) {
	case USBD_MSG_CONFIGURATION:
		atomic_set(&host_ready, 1);
		LOG_INF("USB HID keyboard configured by host");
		break;
	case USBD_MSG_RESET:
		atomic_set(&host_ready, 0);
		break;
	case USBD_MSG_VBUS_READY:
		if (usbd_enable(ctx) != 0) {
			LOG_WRN("USB HID: usbd_enable failed");
		}
		break;
	case USBD_MSG_VBUS_REMOVED:
		atomic_set(&host_ready, 0);
		(void)usbd_disable(ctx);
		break;
	default:
		break;
	}
}

/* ---- Key tables ------------------------------------------------------ */

struct key_name {
	const char *name;
	uint8_t usage;
};

static const struct key_name key_names[] = {
	{ "enter", USAGE_ENTER },     { "return", USAGE_ENTER },
	{ "esc", USAGE_ESC },         { "escape", USAGE_ESC },
	{ "backspace", USAGE_BACKSPACE }, { "tab", USAGE_TAB },
	{ "space", USAGE_SPACE },     { "insert", USAGE_INSERT },
	{ "home", USAGE_HOME },       { "end", USAGE_END },
	{ "pageup", USAGE_PAGEUP },   { "pgup", USAGE_PAGEUP },
	{ "pagedown", USAGE_PAGEDOWN }, { "pgdn", USAGE_PAGEDOWN },
	{ "delete", USAGE_DELETE },   { "del", USAGE_DELETE },
	{ "left", USAGE_LEFT },       { "right", USAGE_RIGHT },
	{ "up", USAGE_UP },           { "down", USAGE_DOWN },
	{ "printscreen", 0x46 },      { "scrolllock", 0x47 },
	{ "pause", USAGE_PAUSE },     { "numlock", 0x53 },
	{ "capslock", 0x39 },         { "menu", USAGE_APP },
	{ "minus", 0x2d },            { "equal", 0x2e },
	{ "lbracket", 0x2f },         { "rbracket", 0x30 },
	{ "backslash", 0x31 },        { "semicolon", 0x33 },
	{ "quote", 0x34 },            { "grave", 0x35 },
	{ "comma", 0x36 },            { "dot", 0x37 },
	{ "slash", 0x38 },
};

struct mod_name {
	const char *name;
	uint8_t bit;
};

static const struct mod_name mod_names[] = {
	{ "ctrl", MOD_LCTRL },   { "control", MOD_LCTRL }, { "shift", MOD_LSHIFT },
	{ "alt", MOD_LALT },     { "option", MOD_LALT },   { "gui", MOD_LGUI },
	{ "win", MOD_LGUI },     { "meta", MOD_LGUI },     { "super", MOD_LGUI },
	{ "cmd", MOD_LGUI },     { "rctrl", MOD_RCTRL },   { "rshift", MOD_RSHIFT },
	{ "ralt", MOD_RALT },    { "ropt", MOD_RALT },     { "rgui", MOD_RGUI },
	{ "rwin", MOD_RGUI },
};

/* US layout: characters that need Shift, with the unshifted key's usage. */
struct shifted_char {
	char ch;
	uint8_t usage;
};

static const struct shifted_char shifted_chars[] = {
	{ '!', USAGE_1 },  { '@', 0x1f },  { '#', 0x20 },  { '$', 0x21 },  { '%', 0x22 },
	{ '^', 0x23 },    { '&', 0x24 },   { '*', 0x25 },  { '(', 0x26 },  { ')', USAGE_0 },
	{ '_', 0x2d },    { '+', 0x2e },   { '{', 0x2f },  { '}', 0x30 },  { '|', 0x31 },
	{ ':', 0x33 },    { '"', 0x34 },  { '~', 0x35 },  { '<', 0x36 },  { '>', 0x37 },
	{ '?', 0x38 },
};

static const struct shifted_char plain_chars[] = {
	{ '-', 0x2d }, { '=', 0x2e }, { '[', 0x2f }, { ']', 0x30 }, { '\\', 0x31 },
	{ ';', 0x33 }, { '\'', 0x34 }, { '`', 0x35 }, { ',', 0x36 }, { '.', 0x37 },
	{ '/', 0x38 }, { ' ', USAGE_SPACE },
};

static bool char_to_key(char c, uint8_t *usage, uint8_t *mods)
{
	*mods = 0;
	if (c >= 'a' && c <= 'z') {
		*usage = USAGE_A + (c - 'a');
		return true;
	}
	if (c >= 'A' && c <= 'Z') {
		*usage = USAGE_A + (c - 'A');
		*mods = MOD_LSHIFT;
		return true;
	}
	if (c >= '1' && c <= '9') {
		*usage = USAGE_1 + (c - '1');
		return true;
	}
	if (c == '0') {
		*usage = USAGE_0;
		return true;
	}
	for (size_t i = 0; i < ARRAY_SIZE(plain_chars); i++) {
		if (plain_chars[i].ch == c) {
			*usage = plain_chars[i].usage;
			return true;
		}
	}
	for (size_t i = 0; i < ARRAY_SIZE(shifted_chars); i++) {
		if (shifted_chars[i].ch == c) {
			*usage = shifted_chars[i].usage;
			*mods = MOD_LSHIFT;
			return true;
		}
	}
	return false;
}

/* Case-insensitive compare against a lowercase name (picolibc has no
 * strncasecmp). */
static bool token_is(const char *tok, size_t len, const char *name)
{
	if (strlen(name) != len) {
		return false;
	}
	for (size_t i = 0; i < len; i++) {
		if (tolower((unsigned char)tok[i]) != (unsigned char)name[i]) {
			return false;
		}
	}
	return true;
}

/* Maps a key token ("f5", "left", "a", "!") to a usage. */
static bool token_to_key(const char *tok, size_t len, uint8_t *usage, uint8_t *mods)
{
	if (len == 1) {
		return char_to_key(*tok, usage, mods);
	}
	for (size_t i = 0; i < ARRAY_SIZE(key_names); i++) {
		if (token_is(tok, len, key_names[i].name)) {
			*usage = key_names[i].usage;
			*mods = 0;
			return true;
		}
	}
	if (tolower((unsigned char)tok[0]) == 'f' && len <= 3) {
		int n = 0;
		for (size_t i = 1; i < len; i++) {
			if (!isdigit((unsigned char)tok[i])) {
				return false;
			}
			n = n * 10 + (tok[i] - '0');
		}
		if (n >= 1 && n <= 12) {
			*usage = USAGE_F1 + (n - 1);
			*mods = 0;
			return true;
		}
	}
	return false;
}

static bool token_to_mod(const char *tok, size_t len, uint8_t *bit)
{
	for (size_t i = 0; i < ARRAY_SIZE(mod_names); i++) {
		if (token_is(tok, len, mod_names[i].name)) {
			*bit = mod_names[i].bit;
			return true;
		}
	}
	return false;
}

/* ---- Report submission ----------------------------------------------- */

static int submit(uint8_t mods, const uint8_t *keys, size_t count)
{
	if (!linkr_hid_ready()) {
		return -ENODEV;
	}
	memset(hid_report, 0, REPORT_SIZE);
	hid_report[0] = mods;
	for (size_t i = 0; i < MIN(count, 6); i++) {
		hid_report[2 + i] = keys[i];
	}
	return hid_device_submit_report(hid_dev, REPORT_SIZE, hid_report);
}

static int tap(uint8_t mods, uint8_t usage)
{
	int err = submit(mods, &usage, 1);

	if (err) {
		return err;
	}
	k_msleep(KEY_GAP_MS);
	err = submit(0, NULL, 0);
	k_msleep(KEY_GAP_MS);
	return err;
}

bool linkr_hid_ready(void)
{
	return atomic_get(&iface_ready) != 0 && atomic_get(&host_ready) != 0;
}

int linkr_hid_type(const char *text)
{
	int err;

	if (!linkr_hid_ready()) {
		return -ENODEV;
	}
	for (; *text; text++) {
		uint8_t usage = 0;
		uint8_t mods = 0;

		if (*text == '\r') {
			/* CRLF is one Enter. */
			if (text[1] == '\n') {
				text++;
			}
			usage = USAGE_ENTER;
		} else if (*text == '\n') {
			usage = USAGE_ENTER;
		} else if (*text == '\t') {
			usage = USAGE_TAB;
		} else if (!char_to_key(*text, &usage, &mods)) {
			/* Not on a US keyboard; the web client strips it. */
			continue;
		}
		err = tap(mods, usage);
		if (err) {
			return err;
		}
	}
	return 0;
}

int linkr_hid_key(const char *combo)
{
	uint8_t mods = 0;
	uint8_t keys[6] = { 0 };
	size_t nkeys = 0;
	const char *tok = combo;
	int err;

	if (!linkr_hid_ready()) {
		return -ENODEV;
	}
	if (combo == NULL || *combo == '\0') {
		return -EINVAL;
	}
	while (*tok) {
		const char *plus = strchr(tok, '+');
		size_t len = plus ? (size_t)(plus - tok) : strlen(tok);
		uint8_t bit;

		if (len == 0) {
			return -EINVAL;
		}
		if (token_to_mod(tok, len, &bit)) {
			mods |= bit;
		} else if (nkeys < ARRAY_SIZE(keys) &&
			   token_to_key(tok, len, &keys[nkeys], &bit)) {
			mods |= bit;
			nkeys++;
		} else {
			return -ENOENT;
		}
		tok += len;
		if (*tok == '+') {
			tok++;
			if (*tok == '\0') {
				return -EINVAL;
			}
		}
	}
	err = submit(mods, keys, nkeys);
	if (err) {
		return err;
	}
	k_msleep(KEY_GAP_MS);
	err = submit(0, NULL, 0);
	k_msleep(KEY_GAP_MS);
	return err;
}

/* ---- Management command ---------------------------------------------- */

bool linkr_hid_is_readonly(const char *body)
{
	return strcmp(body, "hid?") == 0;
}

static const char hid_fail[][16] = {
	[1] = "not ready",
	[2] = "unknown key",
	[3] = "bad request",
};

static int hid_fail_code(int err)
{
	switch (err) {
	case -ENODEV:
		return 1;
	case -ENOENT:
		return 2;
	case -EINVAL:
		return 3;
	default:
		return 3;
	}
}

bool linkr_hid_command(const char *body, char *response, size_t response_size)
{
	int err;

	if (strcmp(body, "hid?") == 0) {
		snprintf(response, response_size, "OK hid %s",
			 linkr_hid_ready() ? "ready" : "not ready");
		return true;
	}
	if (strcmp(body, "hid") == 0 || strcmp(body, "hid help") == 0) {
		snprintf(response, response_size,
			 "OK hid usage: @linkr hid? | @linkr hid type <text> | "
			 "@linkr hid key <[ctrl|shift|alt|gui+]key>");
		return true;
	}
	if (strncmp(body, "hid type ", 9) == 0) {
		err = linkr_hid_type(body + 9);
		if (err) {
			snprintf(response, response_size, "ERR hid %s",
				 hid_fail[hid_fail_code(err)]);
		} else {
			snprintf(response, response_size, "OK hid typed");
		}
		return true;
	}
	if (strncmp(body, "hid key ", 8) == 0) {
		err = linkr_hid_key(body + 8);
		if (err) {
			snprintf(response, response_size, "ERR hid %s",
				 hid_fail[hid_fail_code(err)]);
		} else {
			snprintf(response, response_size, "OK hid key");
		}
		return true;
	}
	return false;
}

/* ---- Initialization -------------------------------------------------- */

int linkr_hid_init(void)
{
	HID_CHECK(hid_device_register(hid_dev, report_desc, sizeof(report_desc), &hid_ops));
	HID_CHECK(usbd_add_descriptor(&linkr_usbd, &linkr_lang));
	HID_CHECK(usbd_add_descriptor(&linkr_usbd, &linkr_mfr));
	HID_CHECK(usbd_add_descriptor(&linkr_usbd, &linkr_product));
#if IS_ENABLED(CONFIG_HWINFO)
	HID_CHECK(usbd_add_descriptor(&linkr_usbd, &linkr_sn));
#endif
	HID_CHECK(usbd_add_configuration(&linkr_usbd, USBD_SPEED_FS, &linkr_fs_config));
	HID_CHECK(usbd_register_all_classes(&linkr_usbd, USBD_SPEED_FS, 1,
					   class_blocklist));
	HID_CHECK(usbd_device_set_code_triple(&linkr_usbd, USBD_SPEED_FS, 0, 0, 0));
	HID_CHECK(usbd_msg_register_cb(&linkr_usbd, usbd_msg_cb));
	HID_CHECK(usbd_init(&linkr_usbd));
	if (!usbd_can_detect_vbus(&linkr_usbd)) {
		HID_CHECK(usbd_enable(&linkr_usbd));
	}
	LOG_INF("USB HID keyboard ready (VID %04x PID %04x)",
		 CONFIG_LINKR_BLE_BRIDGE_USB_HID_VID, CONFIG_LINKR_BLE_BRIDGE_USB_HID_PID);
	return 0;
}

#endif /* CONFIG_LINKR_BLE_BRIDGE_USB_HID */
