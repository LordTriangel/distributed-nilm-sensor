/*
 * Erfassungskette Stufe A (Labor / M1, Plan Abschnitt 4.4).
 *
 * DRDY-Interrupt + Zephyr-SPI-Treiber (spi23, CS als GPIO), ein 30-Byte-Rahmen
 * je DRDY in einen Doppelpuffer (2 x 80 Rahmen = 2 x 2400 Byte). Nur für
 * Laborbetrieb, Skalierungs- und Stromvergleichsmessungen gegen Stufe B.
 *
 * SPDX-License-Identifier: MIT
 */

#include <errno.h>
#include <string.h>
#include <zephyr/device.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>

#include "acq.h"

LOG_MODULE_REGISTER(nilm_acq_a, CONFIG_LOG_DEFAULT_LEVEL);

#define ADS_NODE DT_NODELABEL(ads131m08)
#define ACQ_A_STACK_SIZE 1536
#define ACQ_A_PRIO       K_PRIO_COOP(2)

static const struct gpio_dt_spec pin_drdy =
	GPIO_DT_SPEC_GET(ADS_NODE, drdy_gpios);

static uint8_t dma_buf[2][ACQ_BLOCK_BYTES] __aligned(4);
K_MSGQ_DEFINE(block_q, sizeof(struct acq_block), 8, 4);
static K_SEM_DEFINE(drdy_sem, 0, 16);
static K_SEM_DEFINE(run_sem, 0, 1);

static struct gpio_callback drdy_cb;
static atomic_t drdy_edges;
static volatile bool running;
static bool initialized;

static struct acq_stats stats;
static struct k_spinlock stats_lock;

static void drdy_isr(const struct device *dev, struct gpio_callback *cb, uint32_t pins)
{
	ARG_UNUSED(dev);
	ARG_UNUSED(cb);
	ARG_UNUSED(pins);
	if (!running) {
		return;
	}
	atomic_inc(&drdy_edges);
	k_sem_give(&drdy_sem);
}

static void acq_a_thread_fn(void *p1, void *p2, void *p3)
{
	static const uint8_t null_tx[ADS_FRAME_BYTES] = { 0 };
	uint32_t block_no = 0u;
	uint8_t cur_buf = 0u;
	uint32_t frame_idx = 0u;
	uint32_t edges_block_start = 0u;
	bool first_block = true;
	uint64_t prev_anchor_us = 0u;

	ARG_UNUSED(p1);
	ARG_UNUSED(p2);
	ARG_UNUSED(p3);

	while (true) {
		if (!running) {
			k_sem_take(&run_sem, K_FOREVER);
			block_no = 0u;
			cur_buf = 0u;
			frame_idx = 0u;
			first_block = true;
			prev_anchor_us = 0u;
			edges_block_start = (uint32_t)atomic_get(&drdy_edges);
			continue;
		}

		if (k_sem_take(&drdy_sem, K_MSEC(50)) != 0) {
			continue;
		}
		if (!running) {
			continue;
		}

		uint8_t *dst = &dma_buf[cur_buf][frame_idx * ADS_FRAME_BYTES];

		if (ads131m08_frame(null_tx, dst) != 0) {
			k_spinlock_key_t key = k_spin_lock(&stats_lock);

			stats.cnt_mismatch++;
			k_spin_unlock(&stats_lock, key);
			continue;
		}

		frame_idx++;
		if (frame_idx < ACQ_BLOCK_FRAMES) {
			continue;
		}

		uint64_t now_us = k_cyc_to_us_near64(k_cycle_get_64());
		uint32_t edges_now = (uint32_t)atomic_get(&drdy_edges);
		uint32_t d_edges = edges_now - edges_block_start;
		uint8_t flags = 0u;

		edges_block_start = edges_now;
		if (first_block) {
			flags |= ACQ_FLAG_FIRST_BLOCK;
			first_block = false;
		} else if (!acq_anchor_delta_ok(prev_anchor_us, now_us)) {
			flags |= ACQ_FLAG_BAD_DELTA;
		}
		if (d_edges != ACQ_BLOCK_FRAMES) {
			flags |= ACQ_FLAG_CNT_MISMATCH;
		}
		prev_anchor_us = now_us;

		struct acq_block blk = {
			.block_no = ++block_no,
			.anchor_us = now_us,
			.isr_time_us = now_us,
			/* Stufe A hat keinen Hardware-GRTC-Anker */
			.anchor_ok = false,
			.buf_idx = cur_buf,
			.flags = flags,
			.cnt_drdy = d_edges,
			.cnt_end = ACQ_BLOCK_FRAMES,
			.p_data = dma_buf[cur_buf],
		};

		k_spinlock_key_t key = k_spin_lock(&stats_lock);

		stats.blocks_total++;
		stats.last_cnt_drdy = d_edges;
		stats.last_cnt_end = ACQ_BLOCK_FRAMES;
		stats.last_anchor_us = now_us;
		if (flags & ACQ_FLAG_CNT_MISMATCH) {
			stats.cnt_mismatch++;
		}
		if (k_msgq_put(&block_q, &blk, K_NO_WAIT) != 0) {
			stats.blocks_dropped++;
		}
		k_spin_unlock(&stats_lock, key);

		cur_buf ^= 1u;
		frame_idx = 0u;
	}
}

K_THREAD_DEFINE(acq_a_thread, ACQ_A_STACK_SIZE, acq_a_thread_fn,
		NULL, NULL, NULL, ACQ_A_PRIO, 0, 0);

const struct ads131m08_bus_ops *acq_get_init_bus(void)
{
	/* Stufe A nutzt direkt Zephyrs spi23-Treiber */
	return NULL;
}

int acq_init(void)
{
	if (initialized) {
		return 0;
	}
	if (!gpio_is_ready_dt(&pin_drdy)) {
		return -ENODEV;
	}
	int err = gpio_pin_configure_dt(&pin_drdy, GPIO_INPUT);

	if (err != 0) {
		return err;
	}
	gpio_init_callback(&drdy_cb, drdy_isr, BIT(pin_drdy.pin));
	err = gpio_add_callback(pin_drdy.port, &drdy_cb);
	if (err != 0) {
		return err;
	}
	memset(&stats, 0, sizeof(stats));
	initialized = true;
	return 0;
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
	k_sem_reset(&drdy_sem);
	atomic_set(&drdy_edges, 0);
	/* Zwei Rahmen sofort verwerfen (FIFO synchronisieren, SBAS950B) */
	static const uint8_t null_tx[ADS_FRAME_BYTES] = { 0 };
	uint8_t dummy[ADS_FRAME_BYTES];

	(void)ads131m08_frame(null_tx, dummy);
	(void)ads131m08_frame(null_tx, dummy);

	running = true;
	k_spinlock_key_t key = k_spin_lock(&stats_lock);

	stats.running = true;
	k_spin_unlock(&stats_lock, key);

	int err = gpio_pin_interrupt_configure_dt(&pin_drdy, GPIO_INT_EDGE_TO_ACTIVE);

	if (err != 0) {
		running = false;
		return err;
	}
	k_sem_give(&run_sem);
	LOG_INF("Erfassungskette Stufe A gestartet (Zephyr-SPI + DRDY-IRQ)");
	return 0;
}

int acq_stop(void)
{
	if (!running) {
		return 0;
	}
	running = false;
	(void)gpio_pin_interrupt_configure_dt(&pin_drdy, GPIO_INT_DISABLE);
	k_sem_give(&drdy_sem);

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
	return "Stufe A (Zephyr-SPI + DRDY-IRQ)";
}
