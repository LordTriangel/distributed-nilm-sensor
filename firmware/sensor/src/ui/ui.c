/*
 * OLED SSD1306 und Taster. Eigene kleine Ansteuerung statt des
 * Display-Subsystems: OLED_EN nimmt dem SSD1306 die Versorgung, danach
 * braucht er die volle Startsequenz, und das kann der Zephyr-Treiber nicht
 * wiederholen (Plan 4.10).
 *
 * Auf Einheit 01 sind OLED und Taster noch nicht bestückt. Fehlt das OLED,
 * bleibt es beim I2C-Fehler und die Anzeige aus.
 *
 * Tasten kommen als Input-Ereignis über key_q in den ui-Thread; dort laufen
 * Tastenlogik (ui_core), Zeichnen und I2C.
 *
 * SPDX-License-Identifier: MIT
 */

#include <string.h>
#include <zephyr/drivers/i2c.h>
#include <zephyr/drivers/regulator.h>
#include <zephyr/input/input.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/pm/device.h>
#include <app_version.h>

#include "cfg.h"
#include "det.h"
#include "diag.h"
#include "font8x8.h"
#include "net.h"
#include "pwr.h"
#include "store.h"
#include "ui.h"
#include "ui_core.h"

LOG_MODULE_REGISTER(ui, LOG_LEVEL_INF);

#define OLED_ADDR    DT_REG_ADDR(DT_NODELABEL(oled))
#define OLED_W       128u
#define CTRL_CMD     0x00u
#define CTRL_DATA    0x40u
#define TICK_MS      100
#define REDRAW_TICKS 5 /* 2 Hz */
#define UI_STACK     2048
#define UI_PRIORITY  K_PRIO_PREEMPT(8)

BUILD_ASSERT(OLED_W / 8u == UI_COLS);

static const struct device *const i2c = DEVICE_DT_GET(DT_NODELABEL(i2c22));
static const struct device *const vdd = DEVICE_DT_GET(DT_NODELABEL(oled_vdd));

/* Tastenereignis für den ui-Thread */
struct key_msg {
	uint8_t key;  /* enum ui_key */
	bool down;    /* true = gedrückt */
	int64_t t_ms; /* Zeitpunkt, k_uptime_get() */
};
K_MSGQ_DEFINE(key_q, sizeof(struct key_msg), 8, 8);

/* ------------------------------------------------------------ SSD1306 */

/**
 * @brief Befehle an das SSD1306 senden.
 *
 * @param[in] c Befehlsbytes
 * @param[in] n Anzahl
 * @return 0 oder Fehler des I2C-Treibers
 */
static int oled_cmds(const uint8_t *c, size_t n)
{
	return i2c_burst_write(i2c, OLED_ADDR, CTRL_CMD, c, n);
}

/**
 * @brief OLED mit Strom versorgen und einrichten. Die Anzeige bleibt dunkel, bis Inhalt da ist.
 *
 * @return 0 oder Fehler, wenn es nicht antwortet
 */
static int oled_on(void)
{
	static const uint8_t init[] = {
		0xAE,             /* Anzeige aus */
		0xD5, 0x80,       /* Takt */
		0xA8, 0x3F,       /* 64 Zeilen */
		0xD3, 0x00, 0x40, /* kein Versatz, Startzeile 0 */
		0x8D, 0x14,       /* Ladungspumpe an */
		0x20, 0x02,       /* Seitenadressierung */
		0xA1, 0xC8,       /* Segmente und Zeilen gespiegelt wie im Board-DTS */
		0xDA, 0x12,
		0x81, 0x7F,       /* Kontrast */
		0xD9, 0x22, 0xDB, 0x20,
		0xA4, 0xA6,       /* Speicherinhalt, nicht invertiert */
	};
	int err = regulator_enable(vdd);

	if (err) {
		return err;
	}
	(void)pm_device_action_run(i2c, PM_DEVICE_ACTION_RESUME);
	k_msleep(100); /* nach 20 ms noch keine Antwort, ab 50 ms immer (Einheit 01, 24.12.) */
	err = oled_cmds(init, sizeof(init));
	if (err) {
		LOG_WRN("OLED antwortet nicht (%d)", err);
	}
	return err;
}

/**
 * @brief Anzeige und Versorgung des OLED abschalten.
 */
static void oled_off(void)
{
	static const uint8_t off = 0xAE;

	(void)oled_cmds(&off, 1);
	/* erst die Bus-Pins loslassen, sonst speist der Pull-up das unversorgte OLED */
	(void)pm_device_action_run(i2c, PM_DEVICE_ACTION_SUSPEND);
	(void)regulator_disable(vdd);
}

/**
 * @brief Alle Textzeilen in den Speicher des OLED schreiben.
 *
 * @param[in] rows UI_ROWS Zeilen zu UI_COLS Zeichen
 * @return 0 oder Fehler des I2C-Treibers
 */
static int oled_draw(const char rows[UI_ROWS][UI_COLS + 1u])
{
	uint8_t px[OLED_W];
	int err = 0;

	for (uint8_t r = 0; !err && r < UI_ROWS; r++) {
		const uint8_t pos[] = { 0xB0u | r, 0x00, 0x10 };

		for (uint32_t c = 0; c < UI_COLS; c++) {
			uint8_t ch = (uint8_t)rows[r][c];

			memcpy(&px[c * 8u], font8x8[ch < 0x20u || ch > 0x7Eu ? 0u : ch - 0x20u], 8);
		}
		err = oled_cmds(pos, sizeof(pos));
		if (!err) {
			err = i2c_burst_write(i2c, OLED_ADDR, CTRL_DATA, px, sizeof(px));
		}
	}
	return err;
}

/* ------------------------------------------------------------ Taster */

/**
 * @brief Rückruf des Input-Subsystems: Tastendruck mit Zeit an den ui-Thread geben.
 *
 * @param[in] evt Ereignis des Tasters
 * @param[in] user unbenutzt
 */
static void on_input(struct input_event *evt, void *user)
{
	struct key_msg m = { .down = evt->value != 0, .t_ms = k_uptime_get() };

	ARG_UNUSED(user);
	if (evt->type != INPUT_EV_KEY) {
		return;
	}
	if (evt->code == DT_PROP(DT_NODELABEL(btn_next), zephyr_code)) {
		m.key = UI_KEY_NEXT;
	} else if (evt->code == DT_PROP(DT_NODELABEL(btn_ok), zephyr_code)) {
		m.key = UI_KEY_OK;
	} else {
		return;
	}
	(void)k_msgq_put(&key_q, &m, K_NO_WAIT);
}
INPUT_CALLBACK_DEFINE(NULL, on_input, NULL);

/* ------------------------------------------------------------ Ablauf */

/**
 * @brief Alter eines Zeitpunkts ausrechnen.
 *
 * @param[in] t_us Einheitenzeit in us, 0 = nie
 * @return Alter in s, -1 = nie
 */
static int32_t age_s(uint64_t t_us)
{
	return t_us == 0u ? -1 : (int32_t)((diag_now_us() - t_us) / 1000000u);
}

/**
 * @brief Aktuelle Werte aller Module für die Anzeige einsammeln.
 *
 * @param[out] d Werte für ui_render()
 */
static void collect(struct ui_data *d)
{
	static struct cfg cfg;
	struct store_stats ss;
	struct net_info ni;
	struct pwr_info pi;

	cfg_get(&cfg);
	store_stats_get(&ss);
	net_info_get(&ni);
	pwr_info_get(&pi, false);
	*d = (struct ui_data){
		.measuring = pi.analog == PWR_ANALOG_OK, .state = pwr_state_str(pi.state),
		.net = net_state_str(ni.state), .rssi_dbm = ni.rssi_dbm,
		.ack_age_s = age_s(ni.last_ack_us), .sync_age_s = age_s(ni.last_sync_us),
		.vbat_mv = pi.vbat_mv, .soc_pct = pi.soc_pct, .eh_on = pi.eh_on,
		.usb = (pi.flags & NILM_PWR_USB) != 0u,
		.fill_pct = { ss.fill_pct[0], ss.fill_pct[1], ss.fill_pct[2] },
		.utc_s = (uint32_t)(ni.utc_ns / 1000000000u), .unit_id = cfg.unit.unit_id,
		.cfg_ver = cfg.cfg_ver, .fw = APP_VERSION_STRING, .boot_id = store_boot_id(),
	};
	det_rms_get(d->rms_ma);
	for (unsigned int i = 0; i < NILM_N_CH; i++) {
		d->ch_enabled |= cfg.ch[i].enabled ? (uint8_t)BIT(i) : 0u;
	}
}

/**
 * @brief Thread der Anzeige: Tasten auswerten, OLED schalten und zweimal je Sekunde neu zeichnen.
 *
 * Schläft, solange die Anzeige aus und keine Taste gedrückt ist.
 *
 * @param[in] p1 unbenutzt
 * @param[in] p2 unbenutzt
 * @param[in] p3 unbenutzt
 */
static void ui_thread(void *p1, void *p2, void *p3)
{
	static char rows[UI_ROWS][UI_COLS + 1u];
	struct ui_fsm fsm = { 0 };
	struct ui_data data;
	bool lit = false;
	int ticks = 0;

	ARG_UNUSED(p1);
	ARG_UNUSED(p2);
	ARG_UNUSED(p3);
	for (;;) {
		bool busy = fsm.on || fsm.down[UI_KEY_NEXT] || fsm.down[UI_KEY_OK];
		enum ui_action a;
		struct key_msg m;

		if (k_msgq_get(&key_q, &m, busy ? K_MSEC(TICK_MS) : K_FOREVER) == 0) {
			a = ui_key_event(&fsm, (enum ui_key)m.key, m.down, m.t_ms);
		} else {
			a = ui_tick(&fsm, k_uptime_get());
		}
		if (a == UI_SEND_NOW) {
			net_send_now(true);
		}
		if (lit && !fsm.on) {
			oled_off();
			lit = false;
		}
		if (a == UI_STORAGE) {
			pwr_storage_request();
		}
		if (!fsm.on) {
			continue;
		}
		if (!lit) {
			lit = true;
			if (oled_on() != 0) {
				oled_off();
				lit = false;
				fsm.on = false;
				continue;
			}
			ticks = REDRAW_TICKS;
		}
		if (a == UI_REDRAW || ++ticks >= REDRAW_TICKS) {
			static const uint8_t on = 0xAF;

			ticks = 0;
			collect(&data);
			ui_render(fsm.page, &data, rows);
			if (oled_draw((const char (*)[UI_COLS + 1u])rows) == 0 && a == UI_REDRAW) {
				(void)oled_cmds(&on, 1); /* erst mit gültigem Inhalt einschalten */
			}
		}
	}
}

K_THREAD_STACK_DEFINE(ui_stack, UI_STACK);
static struct k_thread ui_tcb;

void ui_start(void)
{
	k_tid_t tid;

	if (!device_is_ready(i2c) || !device_is_ready(vdd)) {
		LOG_ERR("I2C oder Lastschalter des OLED nicht bereit");
		return;
	}
	(void)pm_device_action_run(i2c, PM_DEVICE_ACTION_SUSPEND);
	tid = k_thread_create(&ui_tcb, ui_stack, K_THREAD_STACK_SIZEOF(ui_stack), ui_thread, NULL,
			      NULL, NULL, UI_PRIORITY, K_FP_REGS, K_NO_WAIT);
	(void)k_thread_name_set(tid, "ui");
}
