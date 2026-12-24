/*
 * Umsetzung zu mirror.h; dort steht die Beschreibung der öffentlichen Funktionen.
 *
 * SPDX-License-Identifier: MIT
 */

#include <string.h>
#include <zephyr/drivers/uart.h>
#include <zephyr/kernel.h>
#include <zephyr/sys/printk.h>

#include "mirror.h"

#define PERIOD_MS 250
#define ROWS      (GFX_H / 4)
#define COLS      (GFX_W / 2)

static const struct device *const uart = DEVICE_DT_GET(DT_CHOSEN(zephyr_console));
static struct gfx_fb shown;
static bool active, fresh;
static int64_t last;

int mirror_getc(void)
{
	unsigned char c;

	return device_is_ready(uart) && uart_poll_in(uart, &c) == 0 ? c : -1;
}

void mirror_puts(const char *s)
{
	while (*s != '\0') {
		uart_poll_out(uart, (unsigned char)*s++);
	}
}

bool mirror_toggle(void)
{
	active = !active;
	fresh = true;
	/* Bild löschen, Cursor aus bzw. wieder an */
	mirror_puts(active ? "\x1b[2J\x1b[?25l" : "\x1b[0m\x1b[2J\x1b[H\x1b[?25h");
	return active;
}

void mirror_draw(const struct gfx_fb *fb)
{
	/* Bit des Braille-Musters je Punkt: Spalte links/rechts, Zeile 0 bis 3 */
	static const uint8_t bit[2][4] = { { 0x01, 0x02, 0x04, 0x40 }, { 0x08, 0x10, 0x20, 0x80 } };
	char pos[16];

	if (!active || k_uptime_get() - last < PERIOD_MS) {
		return;
	}
	last = k_uptime_get();
	for (int r = 0; r < ROWS; r++) {
		uint8_t sh = r % 2 ? 4 : 0, mask = (uint8_t)(0x0Fu << sh);
		bool same = !fresh;

		for (int x = 0; same && x < GFX_W; x++) {
			same = ((fb->px[r / 2][x] ^ shown.px[r / 2][x]) & mask) == 0u;
		}
		if (same) {
			continue;
		}
		snprintk(pos, sizeof(pos), "\x1b[%d;1H", r + 1);
		mirror_puts(pos);
		for (int c = 0; c < COLS; c++) {
			uint8_t v = 0;

			for (int i = 0; i < 2; i++) {
				uint8_t n = (uint8_t)(fb->px[r / 2][2 * c + i] >> sh);

				for (int j = 0; j < 4; j++) {
					v |= (n >> j) & 1u ? bit[i][j] : 0u;
				}
			}
			/* U+2800 + v in UTF-8 */
			uart_poll_out(uart, 0xE2);
			uart_poll_out(uart, (unsigned char)(0xA0u | (v >> 6)));
			uart_poll_out(uart, (unsigned char)(0x80u | (v & 0x3Fu)));
		}
	}
	if (fresh) {
		mirror_puts("\x1b[18;1Hn weiter  b zurueck  o OK  l OK lang  x beide  "
			    "m Spiegel aus");
	}
	fresh = false;
	shown = *fb;
}

void mirror_dump(const struct gfx_fb *fb)
{
	static const char hex[] = "0123456789abcdef";

	mirror_puts("\r\nFB:");
	for (int p = 0; p < GFX_PAGES; p++) {
		for (int x = 0; x < GFX_W; x++) {
			uart_poll_out(uart, (unsigned char)hex[fb->px[p][x] >> 4]);
			uart_poll_out(uart, (unsigned char)hex[fb->px[p][x] & 0x0Fu]);
		}
	}
	mirror_puts("\r\n");
}
