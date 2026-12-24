/*
 * Umsetzung zu keys.h; dort steht die Beschreibung der öffentlichen Funktionen.
 *
 * SPDX-License-Identifier: MIT
 */

#include "keys.h"

enum key_cmd keys_event(struct keys *k, enum key_btn b, bool down, uint32_t now)
{
	uint32_t held = now - k->since[b];

	if (down) {
		if (!k->down[b]) {
			k->down[b] = true;
			k->used[b] = false;
			k->since[b] = now;
			k->chord |= k->down[KEY_BTN_NEXT] && k->down[KEY_BTN_OK];
		}
		return KEY_NONE;
	}
	if (!k->down[b]) {
		return KEY_NONE;
	}
	k->down[b] = false;
	if (b != KEY_BTN_XIAO && k->chord) {
		if (!k->down[KEY_BTN_NEXT] && !k->down[KEY_BTN_OK]) {
			k->chord = false; /* erst wenn beide los sind */
			return k->used[b] ? KEY_NONE : KEY_BOTH;
		}
		return KEY_NONE;
	}
	if (k->used[b]) {
		return KEY_NONE;
	}
	if (b == KEY_BTN_XIAO) {
		return held < KEYS_ONE_OK_MS ? KEY_NEXT : KEY_OK;
	}
	return b == KEY_BTN_NEXT ? KEY_NEXT : KEY_OK;
}

/**
 * @brief Dauer, seit der beide Tasten gedrückt sind.
 *
 * @param[in] k Zustand
 * @param[in] now Zeit in ms
 * @return ms, 0 = nicht beide gedrückt
 */
static uint32_t both_ms(const struct keys *k, uint32_t now)
{
	uint32_t a = now - k->since[KEY_BTN_NEXT], b = now - k->since[KEY_BTN_OK];

	return k->down[KEY_BTN_NEXT] && k->down[KEY_BTN_OK] ? (a < b ? a : b) : 0u;
}

enum key_cmd keys_tick(struct keys *k, uint32_t now)
{
	if (k->chord) {
		if (both_ms(k, now) >= KEYS_POWER_MS && !k->used[KEY_BTN_OK]) {
			k->used[KEY_BTN_NEXT] = true;
			k->used[KEY_BTN_OK] = true;
			return KEY_POWER;
		}
		return KEY_NONE;
	}
	for (uint32_t b = 0; b < KEY_BTNS; b++) {
		uint32_t lim = b == KEY_BTN_XIAO ? KEYS_ONE_LONG_MS : KEYS_LONG_MS;

		if (k->down[b] && !k->used[b] && now - k->since[b] >= lim) {
			k->used[b] = true;
			return b == KEY_BTN_NEXT ? KEY_BACK : KEY_OK_LONG;
		}
	}
	return KEY_NONE;
}

uint8_t keys_power_pct(const struct keys *k, uint32_t now)
{
	uint32_t t = both_ms(k, now);

	if (t < 500u || k->used[KEY_BTN_OK]) {
		return 0;
	}
	return (uint8_t)(t >= KEYS_POWER_MS ? 100u : t * 100u / KEYS_POWER_MS);
}
