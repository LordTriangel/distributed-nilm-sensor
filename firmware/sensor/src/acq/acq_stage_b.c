/*
 * Erfassungskette Stufe B (Zielarchitektur ab M2, Plan Abschnitt 4.4).
 *
 * Vollständige Hardware-Kette auf dem nRF54LM20A mit nrfx (NCS v3.4.2 / nrfx 4.1):
 *   DRDY (P3.07, fallend) -> GPIOTE20 IN -> DPPIC20 (Ch A):
 *       -> SPIM23 TASKS_START  (RX ArrayList, 30 Byte/Rahmen, ORC = 0x00)
 *       -> TIMER21 TASKS_COUNT (TIMER_A: zählt DRDY)
 *       -> GPIOTE20 TASKS_CLR  (nur B-CS1: P3.06 CS low)
 *   SPIM23 EVENTS_END -> DPPIC20 (Ch B):
 *       -> TIMER22 TASKS_COUNT (TIMER_B: zählt fertige Rahmen)
 *       -> GPIOTE20 TASKS_SET  (nur B-CS1: P3.06 CS high)
 *   TIMER21 COMPARE[0]=80, COMPARE[1]=160 (Short -> CLEAR) -> DPPIC20 (Ch C):
 *       -> GRTC TASKS_CAPTURE[grtc_ch]
 *   TIMER22 COMPARE[0]=80, COMPARE[1]=160 (Short -> CLEAR) -> IRQ:
 *       -> bei 160 sofort DMA.RX.PTR auf Block A zurücksetzen (~220 us Frist)
 *       -> GRTC-Capture lesen & neu scharfstellen, Zähler prüfen, Block melden
 *
 * Wichtige SDK-/Hardware-Randbedingungen (in NCS v3.4.2 geprüft):
 * - P3.06 kann kein Hardware-CSN von SPIM23 sein (Port-Regel, Datenblatt
 *   S. 295/1219): PSEL.CSN ist explizit Disconnected; CS per B-CS1 oder B-CS2.
 * - gpiote20 wird bereits von Zephyrs gpio_nrfx initialisiert -> Instanz über
 *   GPIOTE_NRFX_INST_BY_NODE teilen, kein zweites nrfx_gpiote_init().
 * - TIMER20 ist von MPSL reserviert -> hier TIMER21 (A) und TIMER22 (B).
 * - nRF54LM20A nutzt SPIM.PRESCALER (nicht FREQUENCY): 16 MHz / 2 = 8 MHz.
 * - Errata 55/69 (+0xC80 = 0x82) ist auf nRF54LM20A_XXAA aktiv; über
 *   CONFIG_NILM_ACQ_ERRATA_C80 für T-ACQ-0 umschaltbar.
 * - GRTC-Capture wirkt nur bei aktivem SYSCOUNTER (Datenblatt S. 315):
 *   Variante A1 (CONFIG_NILM_ACQ_GRTC_ALWAYS_ON=y) vs. A2 (ISR-Zeitstempel).
 *
 * Hinweis: Noch nicht auf Hardware gemessen (T-ACQ-0 steht in M2 aus).
 *
 * SPDX-License-Identifier: MIT
 */

#include <errno.h>
#include <string.h>
#include <zephyr/irq.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/drivers/timer/nrf_grtc_timer.h>

#include <gpiote_nrfx.h>
#include <hal/nrf_gpio.h>
#include <hal/nrf_spim.h>
#include <helpers/nrfx_gppi.h>
#include <nrfx_gpiote.h>
#include <nrfx_grtc.h>
#include <nrfx_timer.h>

#include "acq.h"

LOG_MODULE_REGISTER(nilm_acq_b, CONFIG_LOG_DEFAULT_LEVEL);

/* Pinbelegung Rev. 1.5 (boards/hm/sensoreinheit_rev15, Plan 4.2) */
#define ACQ_PIN_SCK   NRF_GPIO_PIN_MAP(1, 4)
#define ACQ_PIN_MISO  NRF_GPIO_PIN_MAP(1, 5)
#define ACQ_PIN_MOSI  NRF_GPIO_PIN_MAP(1, 6)
#define ACQ_PIN_CS    NRF_GPIO_PIN_MAP(3, 6)
#define ACQ_PIN_DRDY  NRF_GPIO_PIN_MAP(3, 7)

#define ACQ_SPIM_BASE_HZ   16000000u
#define ACQ_SPIM_ERRATA_REG_OFFSET 0xC80u
#define ACQ_SPIM_ERRATA_VAL_ENABLE 0x82u

#define ACQ_DOUBLE_FRAMES  (2u * ACQ_BLOCK_FRAMES) /* 160 */

/* Shared Zephyr gpiote20 instance (initialisiert in gpio_nrfx, PRE_KERNEL_1) */
static nrfx_gpiote_t *const gpiote20 =
	&GPIOTE_NRFX_INST_BY_NODE(DT_NODELABEL(gpiote20));

static nrfx_timer_t timer_a = NRFX_TIMER_INSTANCE(NRF_TIMER21);
static nrfx_timer_t timer_b = NRFX_TIMER_INSTANCE(NRF_TIMER22);

static uint8_t dma_buf[2][ACQ_BLOCK_BYTES] __aligned(4);
K_MSGQ_DEFINE(block_q, sizeof(struct acq_block), 8, 4);

static nrfx_gppi_handle_t gppi_drdy;
static nrfx_gppi_handle_t gppi_end;
static nrfx_gppi_handle_t gppi_cap;
static uint8_t gpiote_ch_drdy;
#if IS_ENABLED(CONFIG_NILM_ACQ_CS_GPIOTE)
static uint8_t gpiote_ch_cs;
#endif
static int32_t grtc_ch = -1;

static bool initialized;
static volatile bool running;
static volatile bool first_block_pending;
static uint32_t block_no;
static uint64_t prev_anchor_us;
static struct acq_stats stats;
static struct k_spinlock stats_lock;

static inline void spim_errata_55_69_set(bool enable)
{
#if IS_ENABLED(CONFIG_NILM_ACQ_ERRATA_C80) && \
	(NRF_ERRATA_STATIC_CHECK(54L, 55) || NRF_ERRATA_STATIC_CHECK(54L, 69))
	if (NRF_ERRATA_DYNAMIC_CHECK(54L, 55) || NRF_ERRATA_DYNAMIC_CHECK(54L, 69)) {
		volatile uint32_t *reg =
			(volatile uint32_t *)((uint8_t *)NRF_SPIM23 +
					      ACQ_SPIM_ERRATA_REG_OFFSET);
		*reg = enable ? ACQ_SPIM_ERRATA_VAL_ENABLE : 0u;
	}
#else
	ARG_UNUSED(enable);
#endif
}

static uint32_t compute_prescaler(uint32_t target_hz)
{
	if (target_hz == 0u || target_hz > 8000000u) {
		target_hz = 8000000u;
	}
	uint32_t div = (ACQ_SPIM_BASE_HZ + target_hz - 1u) / target_hz;

	if (div < 2u) {
		div = 2u;
	}
	if ((div & 1u) != 0u) {
		div++;
	}
	if (div > 126u) {
		div = 126u;
	}
	return div;
}

static void spim23_configure_common(void)
{
	nrf_spim_disable(NRF_SPIM23);

	/* Pins direkt konfigurieren, da spi23 im Feld-Build disabled ist */
	nrf_gpio_cfg_output(ACQ_PIN_SCK);
	nrf_gpio_pin_clear(ACQ_PIN_SCK);
	nrf_gpio_cfg_output(ACQ_PIN_MOSI);
	nrf_gpio_pin_clear(ACQ_PIN_MOSI);
	nrf_gpio_cfg_input(ACQ_PIN_MISO, NRF_GPIO_PIN_NOPULL);

	NRF_SPIM23->PSEL.SCK = ACQ_PIN_SCK;
	NRF_SPIM23->PSEL.MOSI = ACQ_PIN_MOSI;
	NRF_SPIM23->PSEL.MISO = ACQ_PIN_MISO;
	/* P3.06 ist auf anderem Port als P1.04-P1.06 -> kein HW-CSN */
	NRF_SPIM23->PSEL.CSN =
		((uint32_t)SPIM_PSEL_CSN_CONNECT_Disconnected <<
		 SPIM_PSEL_CSN_CONNECT_Pos);

	nrf_spim_configure(NRF_SPIM23, NRF_SPIM_MODE_1, NRF_SPIM_BIT_ORDER_MSB_FIRST);
	nrf_spim_prescaler_set(NRF_SPIM23, compute_prescaler(CONFIG_NILM_ACQ_SPI_HZ));
	nrf_spim_orc_set(NRF_SPIM23, 0x00u);
	nrf_spim_int_disable(NRF_SPIM23, NRF_SPIM_ALL_INTS_MASK);
	nrf_spim_event_clear(NRF_SPIM23, NRF_SPIM_EVENT_END);
}

/*
 * Blockierender Einzelrahmen-Transfer über NRF_SPIM23 für ads131m08_init()
 * vor dem Start der DPPI-Kette. Lehnt Aufrufe bei laufender Kette mit -EBUSY ab.
 */
static int spim23_init_transceive(void *ctx,
				  const uint8_t tx[ADS_FRAME_BYTES],
				  uint8_t rx[ADS_FRAME_BYTES])
{
	uint32_t guard = 100000u;

	ARG_UNUSED(ctx);
	if (running) {
		return -EBUSY;
	}

	nrf_gpio_cfg_output(ACQ_PIN_CS);
	nrf_gpio_pin_set(ACQ_PIN_CS);

	spim23_configure_common();
	NRF_SPIM23->DMA.RX.LIST =
		(SPIM_DMA_RX_LIST_TYPE_Disabled << SPIM_DMA_RX_LIST_TYPE_Pos);
	NRF_SPIM23->DMA.TX.LIST = 0u;
	nrf_spim_tx_buffer_set(NRF_SPIM23, tx, ADS_FRAME_BYTES);
	nrf_spim_rx_buffer_set(NRF_SPIM23, rx, ADS_FRAME_BYTES);
	nrf_spim_enable(NRF_SPIM23);
	spim_errata_55_69_set(true);

	nrf_gpio_pin_clear(ACQ_PIN_CS);
	k_busy_wait(1); /* t_d(CSSC) >= 16 ns */
	nrf_spim_task_trigger(NRF_SPIM23, NRF_SPIM_TASK_START);

	while (!nrf_spim_event_check(NRF_SPIM23, NRF_SPIM_EVENT_END) && --guard > 0u) {
	}
	nrf_spim_event_clear(NRF_SPIM23, NRF_SPIM_EVENT_END);
	spim_errata_55_69_set(false);
	nrf_gpio_pin_set(ACQ_PIN_CS);
	nrf_spim_disable(NRF_SPIM23);

	return (guard > 0u) ? 0 : -ETIMEDOUT;
}

static const struct ads131m08_bus_ops spim23_init_bus = {
	.transceive = spim23_init_transceive,
	.ctx = NULL,
};

static void timer_a_handler(nrf_timer_event_t event_type, void *p_context)
{
	ARG_UNUSED(event_type);
	ARG_UNUSED(p_context);
}

static void timer_b_handler(nrf_timer_event_t event_type, void *p_context)
{
	uint8_t buf_idx;
	uint8_t flags = 0u;
	uint64_t anchor_us = 0u;
	uint64_t isr_time_us;
	uint32_t cnt_a;
	uint32_t cnt_b;
	bool anchor_ok = false;

	ARG_UNUSED(p_context);
	if (!running) {
		return;
	}

	if (event_type == NRF_TIMER_EVENT_COMPARE0) {
		buf_idx = 0u;
	} else if (event_type == NRF_TIMER_EVENT_COMPARE1) {
		buf_idx = 1u;
		/*
		 * Zeitkritisch (~220 us bis zum nächsten DRDY): ArrayList-Zeiger
		 * sofort auf Block A zurücksetzen.
		 */
		NRF_SPIM23->DMA.RX.PTR = (uint32_t)&dma_buf[0][0];
	} else {
		return;
	}

	isr_time_us = k_cyc_to_us_near64(k_cycle_get_64());
	cnt_a = nrfx_timer_capture(&timer_a, NRF_TIMER_CC_CHANNEL2);
	cnt_b = nrfx_timer_capture(&timer_b, NRF_TIMER_CC_CHANNEL2);

	/* GRTC-Capture auslesen und sofort für den nächsten Block scharfstellen */
	if (z_nrf_grtc_timer_capture_read(grtc_ch, &anchor_us) == 0) {
		anchor_ok = true;
	} else {
		anchor_us = isr_time_us;
		flags |= ACQ_FLAG_NO_ANCHOR;
	}
	(void)z_nrf_grtc_timer_capture_prepare(grtc_ch);

	/*
	 * Auf COMPARE1 (160) wurden beide Zähler per Short geleert; ist cnt_a > 0,
	 * traf DRDY #161 vor dem Zurücksetzen von DMA.RX.PTR ein -> Overrun.
	 */
	if (buf_idx == 1u && cnt_a > 0u) {
		flags |= ACQ_FLAG_OVERRUN;
	}
	if (cnt_a != cnt_b) {
		flags |= ACQ_FLAG_CNT_MISMATCH;
	}

	if (first_block_pending) {
		flags |= ACQ_FLAG_FIRST_BLOCK;
		first_block_pending = false;
	} else if (!acq_anchor_delta_ok(prev_anchor_us, anchor_us)) {
		flags |= ACQ_FLAG_BAD_DELTA;
	}
	prev_anchor_us = anchor_us;

	struct acq_block blk = {
		.block_no = ++block_no,
		.anchor_us = anchor_us,
		.isr_time_us = isr_time_us,
		.anchor_ok = anchor_ok,
		.buf_idx = buf_idx,
		.flags = flags,
		.cnt_drdy = cnt_a,
		.cnt_end = cnt_b,
		.p_data = dma_buf[buf_idx],
	};

	k_spinlock_key_t key = k_spin_lock(&stats_lock);

	stats.blocks_total++;
	stats.last_cnt_drdy = cnt_a;
	stats.last_cnt_end = cnt_b;
	stats.last_anchor_us = anchor_us;
	if (!anchor_ok) {
		stats.anchor_miss++;
	}
	if (flags & ACQ_FLAG_CNT_MISMATCH) {
		stats.cnt_mismatch++;
	}
	if (flags & ACQ_FLAG_OVERRUN) {
		stats.overruns++;
	}
	if (k_msgq_put(&block_q, &blk, K_NO_WAIT) != 0) {
		stats.blocks_dropped++;
	}
	k_spin_unlock(&stats_lock, key);
}

static void timer_b_isr_trampoline(const void *arg)
{
	nrfx_timer_irq_handler((nrfx_timer_t const *)arg);
}

const struct ads131m08_bus_ops *acq_get_init_bus(void)
{
	return &spim23_init_bus;
}

int acq_init(void)
{
	int err;

	if (initialized) {
		return 0;
	}
	if (!nrfx_gpiote_init_check(gpiote20)) {
		LOG_ERR("gpiote20 nicht durch Zephyr initialisiert");
		return -ENODEV;
	}

	/* GRTC-Capture-Kanal dynamisch holen (Plan 4.2) */
	grtc_ch = z_nrf_grtc_timer_chan_alloc();
	if (grtc_ch < 0) {
		LOG_ERR("Kein freier GRTC-Kanal (%d)", grtc_ch);
		return grtc_ch;
	}

	/* TIMER_A (TIMER21): zählt DRDY-Flanken, COMPARE0/1 -> GRTC Capture */
	const nrfx_timer_config_t cfg_a = {
		.frequency = NRFX_MHZ_TO_HZ(16),
		.mode = NRF_TIMER_MODE_COUNTER,
		.bit_width = NRF_TIMER_BIT_WIDTH_32,
		.interrupt_priority = 3,
		.p_context = NULL,
	};
	err = nrfx_timer_init(&timer_a, &cfg_a, timer_a_handler);
	if (err != 0) {
		LOG_ERR("TIMER21 init fehlgeschlagen (%d)", err);
		goto err_grtc;
	}
	nrfx_timer_compare(&timer_a, NRF_TIMER_CC_CHANNEL0, ACQ_BLOCK_FRAMES, false);
	nrfx_timer_extended_compare(&timer_a, NRF_TIMER_CC_CHANNEL1, ACQ_DOUBLE_FRAMES,
				    NRF_TIMER_SHORT_COMPARE1_CLEAR_MASK, false);

	/* TIMER_B (TIMER22): zählt SPIM23 EVENTS_END, COMPARE0/1 -> IRQ */
	const nrfx_timer_config_t cfg_b = {
		.frequency = NRFX_MHZ_TO_HZ(16),
		.mode = NRF_TIMER_MODE_COUNTER,
		.bit_width = NRF_TIMER_BIT_WIDTH_32,
		.interrupt_priority = 2, /* hoch, unter MPSL */
		.p_context = NULL,
	};
	err = nrfx_timer_init(&timer_b, &cfg_b, timer_b_handler);
	if (err != 0) {
		LOG_ERR("TIMER22 init fehlgeschlagen (%d)", err);
		goto err_timer_a;
	}
	IRQ_CONNECT(DT_IRQN(DT_NODELABEL(timer22)), 2,
		    timer_b_isr_trampoline, &timer_b, 0);
	irq_enable(DT_IRQN(DT_NODELABEL(timer22)));
	nrfx_timer_compare(&timer_b, NRF_TIMER_CC_CHANNEL0, ACQ_BLOCK_FRAMES, true);
	nrfx_timer_extended_compare(&timer_b, NRF_TIMER_CC_CHANNEL1, ACQ_DOUBLE_FRAMES,
				    NRF_TIMER_SHORT_COMPARE1_CLEAR_MASK, true);

	/* GPIOTE20-Kanal für DRDY (P3.07, fallende Flanke, nur DPPI, kein CPU-IRQ) */
	err = nrfx_gpiote_channel_alloc(gpiote20, &gpiote_ch_drdy);
	if (err != 0) {
		LOG_ERR("Kein GPIOTE20-Kanal für DRDY (%d)", err);
		goto err_timer_b;
	}
	const nrfx_gpiote_input_pin_config_t drdy_cfg = {
		.p_pull_config = NULL,
		.p_trigger_config = &(const nrfx_gpiote_trigger_config_t){
			.trigger = NRFX_GPIOTE_TRIGGER_HITOLO,
			.p_in_channel = &gpiote_ch_drdy,
		},
		.p_handler_config = NULL,
	};
	err = nrfx_gpiote_input_configure(gpiote20, ACQ_PIN_DRDY, &drdy_cfg);
	if (err != 0) {
		LOG_ERR("GPIOTE20 DRDY config fehlgeschlagen (%d)", err);
		goto err_drdy_ch;
	}

#if IS_ENABLED(CONFIG_NILM_ACQ_CS_GPIOTE)
	/* Variante B-CS1: P3.06 als GPIOTE20-Ausgangstask (Ruhe high) */
	err = nrfx_gpiote_channel_alloc(gpiote20, &gpiote_ch_cs);
	if (err != 0) {
		LOG_ERR("Kein GPIOTE20-Kanal für CS (%d)", err);
		goto err_drdy_uninit;
	}
	const nrfx_gpiote_output_config_t cs_out_cfg = {
		.drive = NRF_GPIO_PIN_S0S1,
		.input_connect = NRF_GPIO_PIN_INPUT_DISCONNECT,
		.pull = NRF_GPIO_PIN_NOPULL,
	};
	const nrfx_gpiote_task_config_t cs_task_cfg = {
		.task_ch = gpiote_ch_cs,
		.polarity = NRF_GPIOTE_POLARITY_NONE,
		.init_val = NRF_GPIOTE_INITIAL_VALUE_HIGH,
	};
	err = nrfx_gpiote_output_configure(gpiote20, ACQ_PIN_CS,
					   &cs_out_cfg, &cs_task_cfg);
	if (err != 0) {
		LOG_ERR("GPIOTE20 CS config fehlgeschlagen (%d)", err);
		goto err_cs_ch;
	}
#endif

	/* DPPI-Verbindungen in DPPIC20 (alle Peripherien in Domain 2 = PERI) */
	uint32_t eep_drdy = nrfx_gpiote_in_event_address_get(gpiote20, ACQ_PIN_DRDY);
	uint32_t tep_start = nrf_spim_task_address_get(NRF_SPIM23, NRF_SPIM_TASK_START);
	uint32_t tep_cnt_a = nrfx_timer_task_address_get(&timer_a, NRF_TIMER_TASK_COUNT);

	err = nrfx_gppi_conn_alloc(eep_drdy, tep_start, &gppi_drdy);
	err = err ? err : nrfx_gppi_ep_attach(tep_cnt_a, gppi_drdy);
#if IS_ENABLED(CONFIG_NILM_ACQ_CS_GPIOTE)
	uint32_t tep_cs_clr = nrfx_gpiote_clr_task_address_get(gpiote20, ACQ_PIN_CS);

	err = err ? err : nrfx_gppi_ep_attach(tep_cs_clr, gppi_drdy);
#endif
	if (err != 0) {
		LOG_ERR("DPPI DRDY-Kanal fehlgeschlagen (%d)", err);
		goto err_cs_uninit;
	}

	uint32_t eep_end = nrf_spim_event_address_get(NRF_SPIM23, NRF_SPIM_EVENT_END);
	uint32_t tep_cnt_b = nrfx_timer_task_address_get(&timer_b, NRF_TIMER_TASK_COUNT);

	err = nrfx_gppi_conn_alloc(eep_end, tep_cnt_b, &gppi_end);
#if IS_ENABLED(CONFIG_NILM_ACQ_CS_GPIOTE)
	uint32_t tep_cs_set = nrfx_gpiote_set_task_address_get(gpiote20, ACQ_PIN_CS);

	err = err ? err : nrfx_gppi_ep_attach(tep_cs_set, gppi_end);
#endif
	if (err != 0) {
		LOG_ERR("DPPI END-Kanal fehlgeschlagen (%d)", err);
		goto err_gppi_drdy;
	}

	uint32_t eep_cap0 = nrfx_timer_compare_event_address_get(&timer_a, 0u);
	uint32_t eep_cap1 = nrfx_timer_compare_event_address_get(&timer_a, 1u);
	uint32_t tep_grtc = z_nrf_grtc_timer_capture_task_address_get(grtc_ch);

	err = nrfx_gppi_conn_alloc(eep_cap0, tep_grtc, &gppi_cap);
	err = err ? err : nrfx_gppi_ep_attach(eep_cap1, gppi_cap);
	if (err != 0) {
		LOG_ERR("DPPI GRTC-Capture-Kanal fehlgeschlagen (%d)", err);
		goto err_gppi_end;
	}

	memset(&stats, 0, sizeof(stats));
	initialized = true;
	LOG_INF("Stufe B bereit (%s, GRTC %s, Errata 0xC80 %s, grtc_ch=%d)",
		IS_ENABLED(CONFIG_NILM_ACQ_CS_GPIOTE) ? "B-CS1" : "B-CS2",
		IS_ENABLED(CONFIG_NILM_ACQ_GRTC_ALWAYS_ON) ? "A1" : "A2",
		IS_ENABLED(CONFIG_NILM_ACQ_ERRATA_C80) ? "an" : "aus",
		grtc_ch);
	return 0;

err_gppi_end:
	nrfx_gppi_conn_free(eep_end, tep_cnt_b, gppi_end);
err_gppi_drdy:
	nrfx_gppi_conn_free(eep_drdy, tep_start, gppi_drdy);
err_cs_uninit:
#if IS_ENABLED(CONFIG_NILM_ACQ_CS_GPIOTE)
	nrfx_gpiote_pin_uninit(gpiote20, ACQ_PIN_CS);
err_cs_ch:
	(void)nrfx_gpiote_channel_free(gpiote20, gpiote_ch_cs);
err_drdy_uninit:
#endif
	nrfx_gpiote_pin_uninit(gpiote20, ACQ_PIN_DRDY);
err_drdy_ch:
	(void)nrfx_gpiote_channel_free(gpiote20, gpiote_ch_drdy);
err_timer_b:
	nrfx_timer_uninit(&timer_b);
err_timer_a:
	nrfx_timer_uninit(&timer_a);
err_grtc:
	z_nrf_grtc_timer_chan_free(grtc_ch);
	grtc_ch = -1;
	return err;
}

int acq_start(void)
{
	if (!initialized) {
		int err = acq_init();

		if (err != 0) {
			return err;
		}
	}
	if (running) {
		return -EALREADY;
	}

	k_msgq_purge(&block_q);
	block_no = 0u;
	prev_anchor_us = 0u;
	first_block_pending = true;

	/* SPIM23 in RX-ArrayList-Modus bringen (TXD.MAXCNT = 0, ORC = 0x00) */
	spim23_configure_common();
	nrf_spim_tx_buffer_set(NRF_SPIM23, NULL, 0u);
	nrf_spim_rx_buffer_set(NRF_SPIM23, &dma_buf[0][0], ADS_FRAME_BYTES);
	nrf_spim_rx_list_enable(NRF_SPIM23);
	nrf_spim_enable(NRF_SPIM23);
	spim_errata_55_69_set(true);

#if IS_ENABLED(CONFIG_NILM_ACQ_CS_GPIOTE)
	nrfx_gpiote_out_task_enable(gpiote20, ACQ_PIN_CS);
#else
	/* Variante B-CS2: CS dauerhaft low während der laufenden Kette */
	nrf_gpio_cfg_output(ACQ_PIN_CS);
	nrf_gpio_pin_clear(ACQ_PIN_CS);
#endif

	nrfx_timer_clear(&timer_a);
	nrfx_timer_clear(&timer_b);
	nrfx_timer_enable(&timer_a);
	nrfx_timer_enable(&timer_b);

#if IS_ENABLED(CONFIG_NILM_ACQ_GRTC_ALWAYS_ON)
	/* Variante A1: SYSCOUNTER aktiv halten, sonst ist TASKS_CAPTURE im Schlaf wirkungslos */
	nrfx_grtc_active_request_set(true);
#endif
	(void)z_nrf_grtc_timer_capture_prepare(grtc_ch);

	nrfx_gppi_conn_enable(gppi_cap);
	nrfx_gppi_conn_enable(gppi_end);
	nrfx_gppi_conn_enable(gppi_drdy);

	running = true;
	k_spinlock_key_t key = k_spin_lock(&stats_lock);

	stats.running = true;
	k_spin_unlock(&stats_lock, key);

	nrfx_gpiote_trigger_enable(gpiote20, ACQ_PIN_DRDY, false);
	LOG_INF("Erfassungskette Stufe B gestartet");
	return 0;
}

int acq_stop(void)
{
	if (!running) {
		return 0;
	}
	running = false;
	nrfx_gpiote_trigger_disable(gpiote20, ACQ_PIN_DRDY);
	nrfx_gppi_conn_disable(gppi_drdy);
	nrfx_gppi_conn_disable(gppi_end);
	nrfx_gppi_conn_disable(gppi_cap);

	nrfx_timer_disable(&timer_a);
	nrfx_timer_disable(&timer_b);

#if IS_ENABLED(CONFIG_NILM_ACQ_CS_GPIOTE)
	nrfx_gpiote_out_task_disable(gpiote20, ACQ_PIN_CS);
#endif
	nrf_gpio_cfg_output(ACQ_PIN_CS);
	nrf_gpio_pin_set(ACQ_PIN_CS);

	spim_errata_55_69_set(false);
	nrf_spim_disable(NRF_SPIM23);

#if IS_ENABLED(CONFIG_NILM_ACQ_GRTC_ALWAYS_ON)
	nrfx_grtc_active_request_set(false);
#endif

	k_spinlock_key_t key = k_spin_lock(&stats_lock);

	stats.running = false;
	k_spin_unlock(&stats_lock, key);
	return 0;
}

int acq_restart(void)
{
	int err = acq_stop();

	if (err == 0) {
		err = ads131m08_sync_pulse();
	}
	if (err == 0) {
		k_spinlock_key_t key = k_spin_lock(&stats_lock);

		stats.restarts++;
		k_spin_unlock(&stats_lock, key);
		err = acq_start();
	}
	return err;
}

int acq_get_block(struct acq_block *out, k_timeout_t timeout)
{
	if (out == NULL) {
		return -EINVAL;
	}
	return k_msgq_get(&block_q, out, timeout);
}

void acq_get_stats(struct acq_stats *out)
{
	if (out == NULL) {
		return;
	}
	k_spinlock_key_t key = k_spin_lock(&stats_lock);

	*out = stats;
	k_spin_unlock(&stats_lock, key);
}

const char *acq_backend_name(void)
{
	return IS_ENABLED(CONFIG_NILM_ACQ_CS_GPIOTE)
		? "Stufe B (nrfx DPPI/SPIM23, B-CS1)"
		: "Stufe B (nrfx DPPI/SPIM23, B-CS2)";
}
