/*
 * Platinensignale: Tabelle aus dem Devicetree, setzen, lesen, takten.
 * Pegel sind physikalisch (raw): 0 = 0 V, 1 = 3,3 V, unabhängig von
 * GPIO_ACTIVE_LOW im Devicetree.
 *
 * SPDX-License-Identifier: MIT
 */

#include <stdlib.h>
#include <string.h>
#include <zephyr/kernel.h>
#include <zephyr/drivers/regulator.h>
#include <zephyr/shell/shell.h>

#include "bu.h"

#define ADS_NODE  DT_NODELABEL(ads131m08)
#define USER_NODE DT_PATH(zephyr_user)

const struct gpio_dt_spec bu_clk_en = GPIO_DT_SPEC_GET(ADS_NODE, clk_en_gpios);
const struct gpio_dt_spec bu_sync = GPIO_DT_SPEC_GET(ADS_NODE, sync_reset_gpios);
const struct gpio_dt_spec bu_cs = GPIO_DT_SPEC_GET_BY_IDX(DT_NODELABEL(spi23), cs_gpios, 0);
const struct gpio_dt_spec bu_drdy = GPIO_DT_SPEC_GET(ADS_NODE, drdy_gpios);
const struct gpio_dt_spec bu_eh_on = GPIO_DT_SPEC_GET(USER_NODE, eh_on_gpios);

static const struct gpio_dt_spec btn_next = GPIO_DT_SPEC_GET(DT_NODELABEL(btn_next), gpios);
static const struct gpio_dt_spec btn_ok = GPIO_DT_SPEC_GET(DT_NODELABEL(btn_ok), gpios);
static const struct gpio_dt_spec led_r = GPIO_DT_SPEC_GET(DT_NODELABEL(red_led), gpios);
static const struct gpio_dt_spec led_g = GPIO_DT_SPEC_GET(DT_NODELABEL(green_led), gpios);
static const struct gpio_dt_spec led_b = GPIO_DT_SPEC_GET(DT_NODELABEL(blue_led), gpios);

static const struct device *const oled_vdd = DEVICE_DT_GET(DT_NODELABEL(oled_vdd));
static bool oled_on; /* zuletzt gesetzt; verhindert doppeltes Ein- oder Ausschalten */

enum dir { OUT, IN };

/* Ein Signal der Platine */
struct sig {
	const char *name;  /* Name in der Shell */
	const struct gpio_dt_spec *spec;
	enum dir dir;
	const char *pad;   /* XIAO-Pad */
	const char *net;   /* Netz und Messpunkt */
};

/* oled_en fehlt hier: P3.04 gehört dem Reglertreiber, siehe bu_oled_power() */
static const struct sig sigs[] = {
	{ "clk_en",   &bu_clk_en, OUT, "D12 (U1.16)", "MCU_CLK_EN -> R16 -> ADC_CLK_EN, TP16" },
	{ "sync",     &bu_sync,   OUT, "D16 (U1.20)", "ADC_SYNC_RST_N, TP14, R4" },
	{ "cs",       &bu_cs,     OUT, "D17 (U1.21)", "ADC_CS_N, TP12, R3" },
	{ "drdy",     &bu_drdy,   IN,  "D18 (U1.22)", "ADC_DRDY_N, TP13" },
	{ "eh_on",    &bu_eh_on,  IN,  "D11 (U1.15)", "EH_ON_3V3, TP8, U7.4" },
	{ "btn_next", &btn_next,  IN,  "D6 (U1.7)",   "BTN_NEXT_N, SW1" },
	{ "btn_ok",   &btn_ok,    IN,  "D7 (U1.8)",   "BTN_OK_N, SW2" },
	{ "led_r",    &led_r,     OUT, "Modul",       "RGB-LED rot (P1.22)" },
	{ "led_g",    &led_g,     OUT, "Modul",       "RGB-LED grün (P1.24)" },
	{ "led_b",    &led_b,     OUT, "Modul",       "RGB-LED blau (P1.23)" },
};

/**
 * @brief Signal in der Tabelle suchen.
 *
 * @param[in] name Name in der Shell
 * @return Eintrag oder NULL
 */
static const struct sig *find(const char *name)
{
	for (size_t i = 0; i < ARRAY_SIZE(sigs); i++) {
		if (strcmp(sigs[i].name, name) == 0) {
			return &sigs[i];
		}
	}
	return NULL;
}

int bu_pin_get_by_name(const char *name)
{
	const struct sig *s = find(name);

	return s ? gpio_pin_get_raw(s->spec->port, s->spec->pin) : -EINVAL;
}

/*
 * Ausgänge immer mit GPIO_INPUT: Beim nRF trennt der Zephyr-Treiber sonst den
 * Eingangspuffer ab (gpio_nrfx.c, INPUT_DISCONNECT), und gpio_pin_get_raw
 * liefert für einen Ausgang immer 0. So zeigt `bu pins` den echten Pegel am
 * Pad, auch einen Kurzschluss gegen GND oder 3V3.
 */
#define BU_OUT (GPIO_OUTPUT | GPIO_INPUT)

int bu_pin_set_raw(const struct gpio_dt_spec *s, int level)
{
	int err = gpio_pin_configure(s->port, s->pin, BU_OUT);

	return err ? err : gpio_pin_set_raw(s->port, s->pin, level);
}

int bu_oled_power(bool on)
{
	int err;

	if (!device_is_ready(oled_vdd)) {
		return -ENODEV;
	}
	if (on == oled_on) {
		return 0;
	}
	err = on ? regulator_enable(oled_vdd) : regulator_disable(oled_vdd);
	if (!err) {
		oled_on = on;
	}
	return err;
}

int bu_pins_init(void)
{
	int err = 0;

	for (size_t i = 0; i < ARRAY_SIZE(sigs); i++) {
		if (!gpio_is_ready_dt(sigs[i].spec)) {
			return -ENODEV;
		}
	}
	/* X1 an (wie R13), SYNC/RESET inaktiv high (wie R4). */
	err |= bu_pin_set_raw(&bu_clk_en, 1);
	/*
	 * CS schaltet der SPI-Treiber (cs-gpios). Er hat den Pin beim Start als
	 * reinen Ausgang konfiguriert; hier nur den Eingangspuffer dazu, damit
	 * `bu pins` den Pegel zeigt. Inaktiv = high, wegen GPIO_ACTIVE_LOW.
	 */
	err |= gpio_pin_configure_dt(&bu_cs, GPIO_OUTPUT_INACTIVE | GPIO_INPUT);
	err |= bu_pin_set_raw(&bu_sync, 1);
	err |= gpio_pin_configure_dt(&bu_eh_on, GPIO_INPUT);
	err |= gpio_pin_configure_dt(&btn_next, GPIO_INPUT);
	err |= gpio_pin_configure_dt(&btn_ok, GPIO_INPUT);
	/*
	 * RGB-LED physikalisch high = aus: Mit allen drei Pins auf 0 leuchtet sie
	 * weiß [gemessen, Einheit 01, 19.12.2026]. Hier physikalische Pegel wie bei
	 * allen Signalen dieser Datei, unabhängig von GPIO_ACTIVE_LOW im DTS.
	 */
	err |= gpio_pin_configure_dt(&led_r, GPIO_OUTPUT | GPIO_INPUT);
	err |= gpio_pin_configure_dt(&led_g, GPIO_OUTPUT | GPIO_INPUT);
	err |= gpio_pin_configure_dt(&led_b, GPIO_OUTPUT | GPIO_INPUT);
	err |= bu_pin_set_raw(&led_r, 1);
	err |= bu_pin_set_raw(&led_g, 1);
	err |= bu_pin_set_raw(&led_b, 1);
	return err ? -EIO : 0;
}

/* --- Blinken für Messungen am Testpunkt --- */

static const struct sig *blink_sig; /* gerade getaktetes Signal, NULL = keins */
static int blink_restore;           /* Pegel vor dem Takten, danach wieder gesetzt */

/**
 * @brief Ablauf von blink_timer: Pegel umschalten. Läuft im Interrupt.
 *
 * @param[in] t unbenutzt
 */
static void blink_fn(struct k_timer *t)
{
	ARG_UNUSED(t);
	if (blink_sig) {
		gpio_pin_toggle(blink_sig->spec->port, blink_sig->spec->pin);
	}
}
K_TIMER_DEFINE(blink_timer, blink_fn, NULL);

/**
 * @brief Laufendes Takten beenden und den Pegel davor wiederherstellen.
 *
 * Bliebe clk_en oder sync zufällig auf 0, stünde der ADC, und jede weitere Prüfung ginge fehl. Ohne
 * Wirkung, wenn nichts taktet.
 */
static void blink_stop(void)
{
	k_timer_stop(&blink_timer);
	if (blink_sig != NULL) {
		(void)bu_pin_set_raw(blink_sig->spec, blink_restore);
		blink_sig = NULL;
	}
}

/* --- Shell --- */

/**
 * @brief `bu pins`: alle Signale mit gemessenem Pegel, XIAO-Pad und Netz zeigen.
 *
 * @param[in] sh Shell für die Ausgabe
 * @param[in] argc unbenutzt
 * @param[in] argv unbenutzt
 * @return 0
 */
static int cmd_pins(const struct shell *sh, size_t argc, char **argv)
{
	ARG_UNUSED(argc);
	ARG_UNUSED(argv);
	shell_print(sh, "%-9s %-4s %-6s %-12s %s", "Signal", "Dir", "Pegel", "XIAO-Pad", "Netz");
	for (size_t i = 0; i < ARRAY_SIZE(sigs); i++) {
		const struct sig *s = &sigs[i];
		int v = gpio_pin_get_raw(s->spec->port, s->spec->pin);

		shell_print(sh, "%-9s %-4s %-6d %-12s %s", s->name, s->dir == OUT ? "out" : "in",
			    v, s->pad, s->net);
	}
	shell_print(sh, "%-9s %-4s %-6s %-12s %s", "oled_en", "out", oled_on ? "1" : "0",
		    "D15 (U1.19)", "OLED_EN -> U5, TP4 (regulator-fixed)");
	return 0;
}
SHELL_SUBCMD_ADD((bu), pins, NULL, "Alle Signale mit Pegel", cmd_pins, 1, 0);

/**
 * @brief `bu set <signal> <0|1|z>`: Ausgang setzen, physikalischer Pegel.
 *
 * Taktet das Signal gerade (`bu blink`), endet das.
 *
 * @param[in] sh Shell für die Ausgabe
 * @param[in] argc unbenutzt
 * @param[in] argv argv[1] = Signalname, argv[2] = "0", "1" oder "z" für hochohmig (nicht oled_en)
 * @return 0, -EINVAL bei unbekanntem Ausgang oder Pegel, sonst Fehler des Treibers
 */
static int cmd_set(const struct shell *sh, size_t argc, char **argv)
{
	const char *name = argv[1];
	const char *val = argv[2];
	const bool oled = strcmp(name, "oled_en") == 0;

	ARG_UNUSED(argc);
	/* genau ein Zeichen: ein Tippfehler darf nicht als 0 gelten und z. B. X1 abschalten */
	if (strlen(val) != 1u || strchr(oled ? "01" : "01z", val[0]) == NULL) {
		shell_error(sh, "Pegel %s", oled ? "0 oder 1" : "0, 1 oder z");
		return -EINVAL;
	}
	if (oled) {
		int err = bu_oled_power(val[0] == '1');

		shell_print(sh, "oled_en -> %c (%d)", val[0], err);
		return err;
	}

	const struct sig *s = find(name);

	if (s == NULL || s->dir != OUT) {
		shell_error(sh, "Ausgänge: clk_en sync cs oled_en led_r led_g led_b");
		return -EINVAL;
	}
	if (s == blink_sig) {
		blink_stop(); /* sonst schaltet der Timer den neuen Pegel gleich wieder um */
	}
	if (val[0] == 'z') {
		shell_print(sh, "%s -> hochohmig%s", name,
			    (s->spec == &bu_cs) ? " (SPI zum ADC geht erst nach 'bu set cs 1' wieder)"
						 : "");
		return gpio_pin_configure(s->spec->port, s->spec->pin, GPIO_INPUT);
	}
	int level = (val[0] == '1');

	shell_print(sh, "%s -> %d (%s)", name, level, s->net);
	return bu_pin_set_raw(s->spec, level);
}
SHELL_SUBCMD_ADD((bu), set, NULL, "bu set <signal> <0|1|z>: Ausgang setzen (physikalisch)",
		 cmd_set, 3, 0);

/**
 * @brief `bu get <signal>`: Pegel eines Signals lesen.
 *
 * @param[in] sh Shell für die Ausgabe
 * @param[in] argc unbenutzt
 * @param[in] argv argv[1] = Signalname
 * @return 0 oder -EINVAL
 */
static int cmd_get(const struct shell *sh, size_t argc, char **argv)
{
	const struct sig *s = find(argv[1]);

	ARG_UNUSED(argc);
	if (s == NULL) {
		shell_error(sh, "unbekanntes Signal, siehe bu pins");
		return -EINVAL;
	}
	shell_print(sh, "%s = %d", s->name, gpio_pin_get_raw(s->spec->port, s->spec->pin));
	return 0;
}
SHELL_SUBCMD_ADD((bu), get, NULL, "bu get <signal>: Pegel lesen", cmd_get, 2, 0);

/**
 * @brief `bu blink <signal> [Hz]` / `bu blink off`: Ausgang zum Messen am Testpunkt takten.
 *
 * Es taktet höchstens ein Signal; ein neues beendet das laufende. Danach hat der Pin wieder den
 * Pegel von vorher. Eine ungültige Eingabe ändert nichts.
 *
 * @param[in] sh Shell für die Ausgabe
 * @param[in] argc Anzahl der Argumente mit Kommando
 * @param[in] argv argv[1] = Signalname oder "off", argv[2] = Frequenz 1 bis 1000 Hz (Standard 1)
 * @return 0 oder -EINVAL
 */
static int cmd_blink(const struct shell *sh, size_t argc, char **argv)
{
	if (strcmp(argv[1], "off") == 0) {
		blink_stop();
		shell_print(sh, "Blinken aus");
		return 0;
	}

	const struct sig *s = find(argv[1]);
	char *end = "";
	long hz = (argc > 2) ? strtol(argv[2], &end, 10) : 1;

	if (s == NULL || s->dir != OUT || *end != '\0' || hz < 1 || hz > 1000) {
		shell_error(sh, "bu blink <clk_en|sync|cs|led_x> [1..1000 Hz] | bu blink off");
		return -EINVAL;
	}
	blink_stop();
	(void)gpio_pin_configure(s->spec->port, s->spec->pin, BU_OUT);
	blink_restore = gpio_pin_get_raw(s->spec->port, s->spec->pin) > 0;
	blink_sig = s;
	/* zwei Umschaltungen je Periode, also halbe Periodendauer */
	k_timer_start(&blink_timer, K_USEC(500000 / hz), K_USEC(500000 / hz));
	shell_print(sh, "%s taktet mit %ld Hz (%s)", s->name, hz, s->net);
	return 0;
}
SHELL_SUBCMD_ADD((bu), blink, NULL, "bu blink <signal> [Hz] | off: Ausgang dauerhaft takten",
		 cmd_blink, 2, 1);
