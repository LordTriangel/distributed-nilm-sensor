/*
 * Showcase der Sensoreinheit: ein SCT wird zur Messzange mit OLED, Tasten,
 * Ereigniserkennung und Wiedererkennen gelernter Geräte. Ohne Funk und Pi.
 *
 *   acq (Thread) -> meas (Thread) -> meter -> ui (Hauptthread) -> OLED, Terminal
 *
 * meter und app sind reines C (src/core). Ein Mutex ordnet Rechnen und
 * Zeichnen. Zeichnen dauert wenige ms, ein Block hat 20 ms Zeit.
 *
 * SPDX-License-Identifier: MIT
 */

#include <string.h>
#include <zephyr/input/input.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/sys/printk.h>
#include <app_version.h>

#include "acq.h"
#include "adc_raster.h"
#include "app.h"
#include "demo.h"
#include "meter.h"
#include "mirror.h"
#include "oled.h"
#include "persist.h"
#include "power.h"

LOG_MODULE_REGISTER(main, LOG_LEVEL_WRN);

#define MEAS_STACK    4096
#define MEAS_PRIORITY K_PRIO_PREEMPT(1)
#define UI_PRIORITY   K_PRIO_PREEMPT(8)
#define FRAME_FAST_MS 30   /* während einer Bewegung */
#define FRAME_SLOW_MS 100
#define OLED_RETRY_MS 5000
#define SLEEP_MS      ((int64_t)CONFIG_SHOW_SLEEP_S * 1000)

BUILD_ASSERT(ADC_N_BLOCK <= MET_N_MAX && ADC_N_HALF <= DET_N_HALF_MAX, "Datenrate zu hoch");

static struct meter meter;
static K_MUTEX_DEFINE(meter_lock);
static atomic_t demo_on;
static uint32_t block_us_max; /* längste Rechenzeit eines Blocks */

/** Tastenereignis für den Hauptthread. */
struct key_msg {
	uint8_t btn; /**< enum key_btn */
	bool down;   /**< true = gedrückt */
	uint32_t t;  /**< Zeitpunkt, k_uptime_get_32() */
};
K_MSGQ_DEFINE(key_q, sizeof(struct key_msg), 16, 4);

/* ------------------------------------------------------------ Messen */

/**
 * @brief Einen Block rechnen, mit Sperre und Zeitmessung.
 *
 * @param[in] x Abtastwerte in LSB
 * @param[in] bad unbrauchbare Rahmen oder NULL
 * @param[in] prev_us Zeit am Ende des vorigen Blocks
 * @param[in] cur_us Zeit am Ende dieses Blocks
 */
static void feed(const int32_t *x, const uint8_t *bad, uint64_t prev_us, uint64_t cur_us)
{
	uint32_t t0, us;

	k_mutex_lock(&meter_lock, K_FOREVER);
	t0 = k_cycle_get_32();
	meter.up_s = (uint32_t)(k_uptime_get() / 1000);
	meter_block(&meter, x, bad, prev_us, cur_us);
	us = k_cyc_to_us_near32(k_cycle_get_32() - t0);
	block_us_max = MAX(block_us_max, us);
	k_mutex_unlock(&meter_lock);
}

/**
 * @brief Lücke in den Daten an den Rechenkern melden.
 */
static void gap(void)
{
	k_mutex_lock(&meter_lock, K_FOREVER);
	meter_gap(&meter);
	k_mutex_unlock(&meter_lock);
}

/**
 * @brief Demobetrieb, bis er abgeschaltet wird: alle 20 ms ein nachgebildeter Block.
 *
 * @param[out] x Puffer für einen Block
 */
static void run_demo(int32_t *x)
{
	static struct demo d;
	uint64_t us = k_ticks_to_us_floor64(k_uptime_ticks());
	k_timepoint_t next;
	struct acq_block blk;

	demo_init(&d, (float)ADC_F_DATA_MHZ / 1000.0f, ADC_N_BLOCK, meter.cfg.lsb_ma, meter.ch, true);
	while (atomic_get(&demo_on)) {
		next = sys_timepoint_calc(K_USEC(ADC_BLOCK_US));
		d.ch = meter.ch;
		while (acq_block_get(&blk, K_NO_WAIT) == 0) {
			/* echte Blöcke abholen und verwerfen, sonst zählt acq sie als Überlauf */
		}
		demo_block(&d, x);
		feed(x, NULL, us, us + ADC_BLOCK_US);
		us += ADC_BLOCK_US;
		k_sleep(sys_timepoint_timeout(next));
	}
}

/**
 * @brief Messthread: Blöcke von acq holen, prüfen, auspacken, rechnen.
 *
 * Der Ablauf bei Lücken und Neustarts des ADC entspricht dem Thread det der Hauptfirmware.
 *
 * @param[in] p1 unbenutzt
 * @param[in] p2 unbenutzt
 * @param[in] p3 unbenutzt
 */
static void meas_thread(void *p1, void *p2, void *p3)
{
	static int32_t x[ADC_N_BLOCK * MET_CH];
	static uint8_t bad[ADC_N_BLOCK];
	uint64_t prev_us = 0; /* gültig, solange in_step */
	bool in_step = false;
	struct acq_block blk;

	ARG_UNUSED(p1);
	ARG_UNUSED(p2);
	ARG_UNUSED(p3);
	for (;;) {
		uint32_t n_crc, chk;

		if (atomic_get(&demo_on)) {
			gap();
			run_demo(x);
			gap();
			in_step = false;
		}
		if (acq_block_get(&blk, K_MSEC(200)) != 0) {
			if (in_step) {
				gap();
				in_step = false;
			}
			continue;
		}
		chk = acq_block_check(&blk, &n_crc);
		if ((chk & ADS_CHK_RESET) || n_crc == ADC_N_BLOCK) {
			LOG_WRN("ADC neu gestartet oder nicht lesbar");
			gap();
			in_step = false;
			(void)acq_recover();
			continue;
		}
		if (!in_step || (blk.flags & (ACQ_BLK_F_FIRST | ACQ_BLK_F_OVERRUN)) ||
		    !acq_block_delta_ok(prev_us, &blk)) {
			/* nach Start oder Lücke liefert der erste Block nur den Anker */
			if (in_step) {
				gap();
			}
			prev_us = blk.anchor_us;
			in_step = blk.anchor_ok;
			continue;
		}
		for (uint32_t i = 0; i < ADC_N_BLOCK; i++) {
			const uint8_t *f = &blk.p_data[i * ADS_FRAME_BYTES];

			bad[i] = !ads_frame_crc_ok(f);
			for (uint32_t ch = 0; ch < MET_CH; ch++) {
				x[i * MET_CH + ch] = ads_channel(f, ch);
			}
		}
		feed(x, bad, prev_us, blk.anchor_us);
		prev_us = blk.anchor_us;
	}
}

K_THREAD_STACK_DEFINE(meas_stack, MEAS_STACK);
static struct k_thread meas_tcb;

/* ------------------------------------------------------------ Bedienen */

/**
 * @brief Rückruf des Input-Subsystems: Tastendruck mit Zeit weitergeben.
 *
 * @param[in] evt Ereignis
 * @param[in] user unbenutzt
 */
static void on_input(struct input_event *evt, void *user)
{
	struct key_msg k = { .down = evt->value != 0, .t = k_uptime_get_32() };

	ARG_UNUSED(user);
	if (evt->type != INPUT_EV_KEY) {
		return;
	}
	if (evt->code == DT_PROP(DT_NODELABEL(btn_next), zephyr_code)) {
		k.btn = KEY_BTN_NEXT;
	} else if (evt->code == DT_PROP(DT_NODELABEL(btn_ok), zephyr_code)) {
		k.btn = KEY_BTN_OK;
	} else if (evt->code == DT_PROP(DT_NODELABEL(xiao_btn), zephyr_code)) {
		k.btn = KEY_BTN_XIAO;
	} else {
		return;
	}
	(void)k_msgq_put(&key_q, &k, K_NO_WAIT);
}
INPUT_CALLBACK_DEFINE(NULL, on_input, NULL);

/**
 * @brief Messwerte und Zähler als Text ausgeben, für die Fehlersuche ohne Anzeige.
 *
 * @param[in] sys Werte des Geräts
 */
static void print_info(const struct app_sys *sys)
{
	static char s[400];
	struct acq_stats st;

	acq_stats_get(&st);
	snprintk(s, sizeof(s),
		 "\r\nShowcase %s, Analogteil %d, Demo %d, CH%u: %d uA eff, Spitze %d uA, "
		 "Netz %d mHz, Ereignisse %u\r\n"
		 "Bloecke %u, verpasst %u, CRC %u, Ueberlauf %u, Rechenzeit max %u us\r\n"
		 "Akku %u mV %d mA, USB %d, Ernte %d, %d C, OLED %s (%d)\r\n",
		 APP_VERSION_STRING, sys->analog, sys->demo, meter.ch + 1u,
		 (int)(meter.live.rms_ma * 1000.0f), (int)(meter.live.peak_ma * 1000.0f),
		 meter.freq_ok ? (int)(meter.freq_hz * 1000.0f) : 0, meter.ev_n, st.blocks,
		 st.frames_missed, st.crc_errors, st.overruns, block_us_max, sys->vbat_mv,
		 sys->ibat_ma, sys->usb, sys->harvest, sys->temp_c,
		 oled_error() ? "antwortet nicht" : "ok", oled_error());
	mirror_puts(s);
}

/**
 * @brief Eingabe im Terminal auswerten.
 *
 * @param[in] sys Werte des Geräts
 * @param[in] fb letztes Bild
 * @return Bedienbefehl oder KEY_NONE
 */
static enum key_cmd term_key(const struct app_sys *sys, const struct gfx_fb *fb)
{
	switch (mirror_getc()) {
	case 'n':
		return KEY_NEXT;
	case 'b':
		return KEY_BACK;
	case 'o':
		return KEY_OK;
	case 'l':
		return KEY_OK_LONG;
	case 'x':
		return KEY_BOTH;
	case 'm':
		(void)mirror_toggle();
		return KEY_NONE;
	case 's':
		mirror_dump(fb);
		return KEY_NONE;
	case 'i':
		print_info(sys);
		return KEY_NONE;
	default:
		return KEY_NONE;
	}
}

/**
 * @brief Aufträge der Bedienung ausführen. Ohne Sperre aufrufen, Speichern dauert.
 *
 * @param[in] act ODER der APP_ACT_*
 * @param[in] app Bedienung
 * @param[in,out] store Puffer für das Speichern
 */
static void run_actions(uint32_t act, const struct app *app, struct persist *store)
{
	if (act & APP_ACT_CONTRAST) {
		oled_contrast(app->contrast);
	}
	if (act & (APP_ACT_SAVE | APP_ACT_CONTRAST)) {
		k_mutex_lock(&meter_lock, K_FOREVER);
		store->ch = meter.ch;
		store->contrast = app->contrast;
		memcpy(store->dev, meter.dev, sizeof(store->dev));
		k_mutex_unlock(&meter_lock);
		(void)persist_save(store);
	}
	if (act & APP_ACT_DEMO) {
		(void)atomic_xor(&demo_on, 1);
	}
	if (act & APP_ACT_POWER) {
		oled_off();
		power_off();
	}
}

/**
 * @brief Module starten, danach Tasten auswerten und zeichnen.
 *
 * @return kehrt nicht zurück
 */
int main(void)
{
	static struct persist store;
	static struct app app;
	static struct gfx_fb fb;
	static struct keys keys;
	const struct meter_cfg cfg = {
		.fdata_mhz = ADC_F_DATA_MHZ,
		.n_block = ADC_N_BLOCK,
		.filter_delay_us = ACQ_FILTER_DELAY_US,
		.lsb_ma = adc_lsb_na(1, ADC_CAL_GAIN_START) / 1e6f *
			  (1.0f + (float)CONFIG_SHOW_CAL_PPM / 1e6f),
		.mains_v = (float)CONFIG_SHOW_MAINS_V,
	};
	struct app_sys sys = { .tariff_ct = CONFIG_SHOW_TARIFF_CT, .fw = APP_VERSION_STRING };
	int64_t awake_ms = 0, oled_try = -OLED_RETRY_MS;
	bool lit = false;
	uint32_t ev_seen;
	k_tid_t tid;

	persist_load(&store);
	meter_init(&meter, &cfg, store.ch);
	memcpy(meter.dev, store.dev, sizeof(meter.dev));
	ev_seen = meter.ev_n;
	power_start();
	tid = k_thread_create(&meas_tcb, meas_stack, K_THREAD_STACK_SIZEOF(meas_stack), meas_thread,
			      NULL, NULL, NULL, MEAS_PRIORITY, K_FP_REGS, K_NO_WAIT);
	(void)k_thread_name_set(tid, "meas");
	k_thread_priority_set(k_current_get(), UI_PRIORITY);
	mirror_puts("\r\nNILM-Zange " APP_VERSION_STRING ": m = Anzeige im Terminal, i = Zustand\r\n");
	app_init(&app, &meter, k_uptime_get_32());
	app.contrast = store.contrast;

	for (;;) {
		bool busy = app_animating(&app, k_uptime_get_32()) || keys.down[KEY_BTN_NEXT] ||
			    keys.down[KEY_BTN_OK] || keys.down[KEY_BTN_XIAO];
		enum key_cmd cmd;
		struct key_msg k;
		uint32_t now, act, ev_n;
		int64_t t;
		bool rising = false, clip;

		if (k_msgq_get(&key_q, &k, K_MSEC(busy ? FRAME_FAST_MS : FRAME_SLOW_MS)) == 0) {
			cmd = keys_event(&keys, (enum key_btn)k.btn, k.down, k.t);
		} else {
			cmd = keys_tick(&keys, k_uptime_get_32());
		}
		if (cmd == KEY_NONE) {
			cmd = term_key(&sys, &fb);
		}
		power_get(&sys);
		sys.demo = atomic_get(&demo_on) != 0;
		now = k_uptime_get_32();
		t = k_uptime_get();

		k_mutex_lock(&meter_lock, K_FOREVER);
		if (cmd != KEY_NONE) {
			/* bei dunkler Anzeige schaltet die Taste nur ein */
			if (t - awake_ms < SLEEP_MS || cmd == KEY_POWER) {
				app_key(&app, cmd, &sys, now);
			}
			awake_ms = t;
		}
		app.power_pct = keys_power_pct(&keys, now);
		app_render(&app, &sys, now, &fb);
		ev_n = meter.ev_n;
		if (ev_n != ev_seen) {
			rising = meter_ev_get(&meter, 0)->rising;
		}
		clip = meter.live.clip;
		k_mutex_unlock(&meter_lock);

		if (ev_n != ev_seen) {
			ev_seen = ev_n;
			awake_ms = t;
			power_led(rising ? LED_GREEN : LED_BLUE, 300);
		} else if (clip) {
			power_led(LED_RED, 150);
		}
		act = app_actions(&app);
		if (act) {
			run_actions(act, &app, &store);
		}
		if (t - awake_ms >= SLEEP_MS) {
			oled_off();
			lit = false;
		} else if (!lit && t - oled_try >= OLED_RETRY_MS) {
			lit = oled_on(app.contrast) == 0;
			oled_try = lit ? t - OLED_RETRY_MS : t; /* nach dem Dunkeln sofort wieder */
		}
		if (oled_draw(&fb) != 0) {
			oled_off(); /* abgezogen oder Wackelkontakt: später neu versuchen */
			lit = false;
			oled_try = t;
		}
		mirror_draw(&fb);
	}
	return 0;
}
