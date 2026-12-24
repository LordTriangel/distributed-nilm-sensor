/*
 * Labor-Build: Shell-Kommandos für cfg, cal, det, store, net und pwr
 * (Softwareplan 4.6, 4.11). Alles läuft im Shell-Thread; die Module werden
 * nur über ihre öffentlichen Funktionen benutzt.
 *
 * SPDX-License-Identifier: MIT
 */

#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <zephyr/kernel.h>
#include <zephyr/shell/shell.h>
#include <zephyr/sys/reboot.h>

#if defined(CONFIG_NILM_NET)
#include <openthread/ip6.h>
#endif

#include "adc_raster.h"
#include "cfg.h"
#include "det.h"
#include "diag.h"
#include "net.h"
#include "pwr.h"
#include "rec.h"
#include "store.h"

static struct cfg c; /* nur im Shell-Thread benutzt */

/**
 * @brief Bearbeitete Konfiguration c übernehmen und einen Fehler ausgeben.
 *
 * @param[in] sh Shell für die Ausgabe
 * @return wie cfg_set()
 */
static int apply(const struct shell *sh)
{
	const char *why = NULL;
	int err = cfg_set(&c, &why);

	if (err == -EINVAL) {
		shell_error(sh, "abgelehnt: %s", why);
	} else if (err) {
		shell_error(sh, "gilt jetzt, aber nicht gespeichert (%d)", err);
	}
	return err;
}

/**
 * @brief Kanalnummer aus einem Argument lesen; bei einem Fehler Meldung ausgeben.
 *
 * @param[in] sh Shell für die Ausgabe
 * @param[in] s Text des Arguments
 * @return Kanal 0 bis 7 oder -1
 */
static int arg_ch(const struct shell *sh, const char *s)
{
	char *end;
	long k = strtol(s, &end, 10);

	if (*end != '\0' || k < 0 || k >= (long)NILM_N_CH) {
		shell_error(sh, "Kanal 0 bis 7");
		return -1;
	}
	return (int)k;
}

/* ------------------------------------------------------------ cfg */

/**
 * @brief cfg show: alle Werte der Konfiguration ausgeben.
 *
 * @param[in] sh Shell für die Ausgabe
 * @param[in] argc Anzahl der Argumente einschließlich Kommandoname
 * @param[in] argv keine weiteren Argumente
 * @return 0 oder ein negativer Fehler
 */
static int cmd_cfg_show(const struct shell *sh, size_t argc, char **argv)
{
	ARG_UNUSED(argc);
	ARG_UNUSED(argv);
	cfg_get(&c);
	shell_print(sh, "Einheit %u, Konfiguration %u, Firmware-Raster %u mHz", c.unit.unit_id,
		    c.cfg_ver, ADC_F_DATA_MHZ);
#if defined(CONFIG_NILM_NET)
	char addr[OT_IP6_ADDRESS_STRING_SIZE];

	otIp6AddressToString((const otIp6Address *)c.unit.server, addr, sizeof(addr));
	shell_print(sh, "Zentrale %s (:: = CONFIG_NILM_SERVER_ADDR)", addr);
#endif
	for (unsigned int i = 0; i < NILM_N_CH; i++) {
		const struct cfg_ch *k = &c.ch[i];

		shell_print(sh, "CH%u %s Rohdaten %s, PGA %u, cal_gain %.4f (Modus %u), Offset %d, "
			    "Schwelle %u mA / %u Promille", i, k->enabled ? "an " : "aus",
			    k->raw_enabled ? "an " : "aus", k->pga, (double)k->cal_gain, k->cal_mode,
			    k->cal_offset, k->thr_abs_ma, k->thr_rel_permille);
	}
	shell_print(sh, "Erkennung W %u, G %u, Ruhe %u mA / %u Promille, höchstens %u ms",
		    c.det.w_half, c.det.gap_half, c.det.rest_ma, c.det.rest_permille,
		    c.det.max_trans_ms);
	shell_print(sh, "Rohdaten %u + %u Werte, höchstens %u je Stunde", c.raw.pre_samples,
		    c.raw.post_samples, c.raw.max_per_hour);
	shell_print(sh, "RMS %u ms, Zeitabgleich %u s, Status %u s, Bündel %u ms, Poll %u/%u ms, "
		    "Nutzlast %u", c.op.rms_interval_ms, c.op.sync_interval_s, c.op.status_interval_s,
		    c.op.bundle_ms, c.op.poll_idle_ms, c.op.poll_active_ms, c.op.max_payload);
	return 0;
}

/**
 * @brief cfg unit <id>: Kennung der Einheit setzen.
 *
 * @param[in] sh Shell für die Ausgabe
 * @param[in] argc Anzahl der Argumente einschließlich Kommandoname
 * @param[in] argv argv[1] = Kennung, 1 bis 65535
 * @return 0 oder ein negativer Fehler
 */
static int cmd_cfg_unit(const struct shell *sh, size_t argc, char **argv)
{
	unsigned long id = strtoul(argv[1], NULL, 0);

	ARG_UNUSED(argc);
	if (id == 0u || id > UINT16_MAX) {
		shell_error(sh, "Kennung 1 bis 65535");
		return -EINVAL;
	}
	cfg_get(&c);
	c.unit.unit_id = (uint16_t)id;
	shell_print(sh, "Einheit %lu; Neustart nötig, wenn der Funk schon läuft", id);
	return apply(sh);
}

#if defined(CONFIG_NILM_NET)

/**
 * @brief cfg server <ipv6>: Adresse des Pi setzen.
 *
 * @param[in] sh Shell für die Ausgabe
 * @param[in] argc Anzahl der Argumente einschließlich Kommandoname
 * @param[in] argv argv[1] = IPv6-Adresse
 * @return 0 oder ein negativer Fehler
 */
static int cmd_cfg_server(const struct shell *sh, size_t argc, char **argv)
{
	otIp6Address a;

	ARG_UNUSED(argc);
	if (otIp6AddressFromString(argv[1], &a) != OT_ERROR_NONE) {
		shell_error(sh, "keine IPv6-Adresse (am Pi: ot-ctl ipaddr mleid)");
		return -EINVAL;
	}
	cfg_get(&c);
	memcpy(c.unit.server, a.mFields.m8, sizeof(c.unit.server));
	return apply(sh);
}
#endif

/**
 * @brief cfg ch <k> on|raw|pga|thr|rel <wert>: einen Kanalwert setzen.
 *
 * @param[in] sh Shell für die Ausgabe
 * @param[in] argc Anzahl der Argumente einschließlich Kommandoname
 * @param[in] argv argv[1] = Kanal, argv[2] = Name des Werts, argv[3] = neuer Wert
 * @return 0 oder ein negativer Fehler
 */
static int cmd_cfg_ch(const struct shell *sh, size_t argc, char **argv)
{
	int k = arg_ch(sh, argv[1]);
	long v = strtol(argv[3], NULL, 0);
	struct cfg_ch *p;

	ARG_UNUSED(argc);
	if (k < 0) {
		return -EINVAL;
	}
	cfg_get(&c);
	p = &c.ch[k];
	if (strcmp(argv[2], "on") == 0) {
		p->enabled = v != 0;
	} else if (strcmp(argv[2], "raw") == 0) {
		p->raw_enabled = v != 0;
	} else if (strcmp(argv[2], "pga") == 0 && v > 0 && v <= 128) {
		p->pga = (uint8_t)v;
	} else if (strcmp(argv[2], "thr") == 0 && v >= 0 && v <= UINT16_MAX) {
		p->thr_abs_ma = (uint16_t)v;
	} else if (strcmp(argv[2], "rel") == 0 && v >= 0 && v <= UINT16_MAX) {
		p->thr_rel_permille = (uint16_t)v;
	} else {
		shell_error(sh, "cfg ch <k> on|raw|pga|thr|rel <wert>");
		return -EINVAL;
	}
	return apply(sh);
}

/* ------------------------------------------------------------ cal */

/**
 * @brief cal ch <k> <mA_ref>: cal_gain aus 2 s Messung gegen ein Referenzgerät bestimmen.
 *
 * @param[in] sh Shell für die Ausgabe
 * @param[in] argc Anzahl der Argumente einschließlich Kommandoname
 * @param[in] argv argv[1] = Kanal, argv[2] = Referenzstrom in mA (10 bis 60000)
 * @return 0 oder ein negativer Fehler
 */
static int cmd_cal_ch(const struct shell *sh, size_t argc, char **argv)
{
	int k = arg_ch(sh, argv[1]);
	float ref = strtof(argv[2], NULL), ma[DET_CH], sq = 0.0f, meas, old;

	ARG_UNUSED(argc);
	if (k < 0) {
		return -EINVAL;
	}
	if (!(ref >= 10.0f && ref <= 60000.0f)) {
		shell_error(sh, "Referenzstrom 10 bis 60000 mA");
		return -EINVAL;
	}
	/* die laufende Sekunde verwerfen, dann 2 s mitteln (Plan 4.6) */
	for (int i = 0; i < 3; i++) {
		if (det_rms_1s_wait(ma, K_SECONDS(3)) != 0) {
			shell_error(sh, "keine Messwerte (Analogteil: %s)",
				    pwr_analog_str(pwr_analog_get()));
			return -EAGAIN;
		}
		sq += i > 0 ? ma[k] * ma[k] / 2.0f : 0.0f;
	}
	meas = sqrtf(sq);
	if (meas < 5.0f) {
		shell_error(sh, "CH%d misst nur %.1f mA: falscher Kanal?", k, (double)meas);
		return -EINVAL;
	}
	cfg_get(&c);
	old = c.ch[k].cal_gain;
	c.ch[k].cal_gain = old * ref / meas;
	c.ch[k].cal_mode = ADC_PWR_CODE;
	shell_print(sh, "CH%d: gemessen %.1f mA, Referenz %.1f mA, cal_gain %.4f -> %.4f", k,
		    (double)meas, (double)ref, (double)old, (double)c.ch[k].cal_gain);
	if (fabsf(c.ch[k].cal_gain - 1.0f) > 0.1f) {
		shell_warn(sh, "über 10 %% neben dem Nennwert: Kanal, Windungszahl und Zange prüfen");
	}
	return apply(sh);
}

/**
 * @brief cal gain <k> <faktor>: cal_gain direkt setzen.
 *
 * @param[in] sh Shell für die Ausgabe
 * @param[in] argc Anzahl der Argumente einschließlich Kommandoname
 * @param[in] argv argv[1] = Kanal, argv[2] = Faktor
 * @return 0 oder ein negativer Fehler
 */
static int cmd_cal_gain(const struct shell *sh, size_t argc, char **argv)
{
	int k = arg_ch(sh, argv[1]);

	ARG_UNUSED(argc);
	if (k < 0) {
		return -EINVAL;
	}
	cfg_get(&c);
	c.ch[k].cal_gain = strtof(argv[2], NULL);
	c.ch[k].cal_mode = ADC_PWR_CODE;
	return apply(sh);
}

/**
 * @brief cal offset: gemessenen Offset aller stromlosen Kanäle übernehmen.
 *
 * @param[in] sh Shell für die Ausgabe
 * @param[in] argc Anzahl der Argumente einschließlich Kommandoname
 * @param[in] argv keine weiteren Argumente
 * @return 0 oder ein negativer Fehler
 */
static int cmd_cal_offset(const struct shell *sh, size_t argc, char **argv)
{
	struct det_info info;
	float ma[DET_CH];

	ARG_UNUSED(argc);
	ARG_UNUSED(argv);
	det_info_get(&info);
	det_rms_get(ma);
	cfg_get(&c);
	for (unsigned int i = 0; i < NILM_N_CH; i++) {
		if (ma[i] > 10.0f) {
			shell_warn(sh, "CH%u führt Strom (%.0f mA), übersprungen", i, (double)ma[i]);
			continue;
		}
		c.ch[i].cal_offset = (int32_t)lrintf(info.offset[i]);
		shell_print(sh, "CH%u Offset %d LSB", i, c.ch[i].cal_offset);
	}
	return apply(sh);
}

/* ------------------------------------------------------------ Zustände */

/**
 * @brief det: Zähler der Erkennung und Ströme ausgeben.
 *
 * @param[in] sh Shell für die Ausgabe
 * @param[in] argc Anzahl der Argumente einschließlich Kommandoname
 * @param[in] argv keine weiteren Argumente
 * @return 0 oder ein negativer Fehler
 */
static int cmd_det(const struct shell *sh, size_t argc, char **argv)
{
	struct det_info i;
	float ma[DET_CH];

	ARG_UNUSED(argc);
	ARG_UNUSED(argv);
	det_info_get(&i);
	det_rms_get(ma);
	shell_print(sh, "Events %u, verworfen %u, ohne Fensterplatz %u, über Stundengrenze %u, "
		    "Lücken %u, Rahmen mit CRC-Fehler %u", i.core.events, i.core.discarded,
		    i.core.no_slot, i.core.quota, i.core.gaps, i.core.bad_frames);
	shell_print(sh, "verlorene Blöcke %u, Rechenzeit je Block höchstens %u von %u us",
		    i.lost_blocks, i.max_us, ADC_BLOCK_US);
	for (unsigned int k = 0; k < DET_CH; k++) {
		shell_print(sh, "CH%u %9.1f mA eff., Offset %8.1f LSB", k, (double)ma[k],
			    (double)i.offset[k]);
	}
	return 0;
}

/**
 * @brief store: Stand der Flash-Ringe ausgeben.
 *
 * @param[in] sh Shell für die Ausgabe
 * @param[in] argc Anzahl der Argumente einschließlich Kommandoname
 * @param[in] argv keine weiteren Argumente
 * @return 0 oder ein negativer Fehler
 */
static int cmd_store(const struct shell *sh, size_t argc, char **argv)
{
	static const char *const n[] = { "Events", "RMS", "Rohdaten" };
	struct store_stats s;

	ARG_UNUSED(argc);
	ARG_UNUSED(argv);
	store_stats_get(&s);
	for (unsigned int i = 0; i < STORE_KINDS; i++) {
		shell_print(sh, "%-8s nächste Nummer %u, quittiert bis %u, verloren %u, belegt %u %%",
			    n[i], s.next[i], s.ack[i], s.lost[i], s.fill_pct[i]);
	}
	shell_print(sh, "Schreibfehler %u, neu angelegt %u, Warteschlange voll %u", s.write_errors,
		    s.formats, rec_dropped());
	return 0;
}

/**
 * @brief net [send]: Funkzustand ausgeben oder sofort senden.
 *
 * @param[in] sh Shell für die Ausgabe
 * @param[in] argc Anzahl der Argumente einschließlich Kommandoname
 * @param[in] argv argv[1] = "send" (optional)
 * @return 0 oder ein negativer Fehler
 */
static int cmd_net(const struct shell *sh, size_t argc, char **argv)
{
	struct net_info n;

	if (argc > 1 && strcmp(argv[1], "send") == 0) {
		net_send_now(true);
		return 0;
	}
	net_info_get(&n);
	shell_print(sh, "%s, RLOC16 %04x, Parent %04x, RSSI %d dBm%s", net_state_str(n.state),
		    n.rloc16, n.parent_rloc16, n.rssi_dbm,
		    net_provisioned() ? "" : "; kein Datensatz oder keine Kennung");
	shell_print(sh, "beantwortet %u, ohne Antwort %u, abgelehnt %u, verworfen %u, "
		    "nicht gesendet %u, Abrisse %u", n.tx_ok, n.tx_timeout, n.tx_rejected,
		    n.tx_dropped, n.tx_errors, n.detaches);
	shell_print(sh, "Zeitabgleich %u von %u beantwortet, MAC-Wiederholungen %u, Kanal belegt %u",
		    n.sync_answered, n.sync_sent, n.mac_retry, n.cca_fail);
	return 0;
}

/**
 * @brief pwr [lager]: Betriebszustand ausgeben oder in LAGER abschalten.
 *
 * @param[in] sh Shell für die Ausgabe
 * @param[in] argc Anzahl der Argumente einschließlich Kommandoname
 * @param[in] argv argv[1] = "lager" (optional)
 * @return 0 oder ein negativer Fehler
 */
static int cmd_pwr(const struct shell *sh, size_t argc, char **argv)
{
	struct pwr_info p;

	if (argc > 1 && strcmp(argv[1], "lager") == 0) {
		pwr_storage_request();
		return 0;
	}
	pwr_info_get(&p, false);
	shell_print(sh, "Zustand %s; Analogteil: %s", pwr_state_str(p.state),
		    pwr_analog_str(p.analog));
	shell_print(sh, "Akku %u mV, Ladestand %d %% (255 = unbekannt), Flags 0x%02x, Chip %d C",
		    p.vbat_mv, p.soc_pct, p.flags, p.temp_c);
	shell_print(sh, "Ernte %s, %u %% der Zeit seit dem letzten Status", p.eh_on ? "aktiv" : "aus",
		    p.eh_on_pct);
	shell_print(sh, "letzter Neustart: %s; neuer Startversuch in ANALOG_AUS alle %u s",
		    diag_reset_str(diag_reset_reason()), CONFIG_NILM_PWR_RETRY_S);
	return 0;
}

/**
 * @brief reboot: wartende Messdaten und Quittungsstand sichern, dann neu starten.
 *
 * @param[in] sh Shell für die Ausgabe
 * @param[in] argc Anzahl der Argumente einschließlich Kommandoname
 * @param[in] argv keine weiteren Argumente
 * @return 0 oder ein negativer Fehler
 */
static int cmd_reboot(const struct shell *sh, size_t argc, char **argv)
{
	ARG_UNUSED(sh);
	ARG_UNUSED(argc);
	ARG_UNUSED(argv);
	(void)rec_sync(K_SECONDS(5)); /* sonst ginge die angefangene RMS-Reihe verloren */
	store_flush();
	sys_reboot(SYS_REBOOT_COLD);
	return 0;
}

SHELL_STATIC_SUBCMD_SET_CREATE(sub_cfg,
	SHELL_CMD_ARG(show, NULL, "alle Werte", cmd_cfg_show, 1, 0),
	SHELL_CMD_ARG(unit, NULL, "unit <id>: Kennung der Einheit", cmd_cfg_unit, 2, 0),
	SHELL_COND_CMD_ARG(CONFIG_NILM_NET, server, NULL, "server <ipv6>: Adresse des Pi",
			   cmd_cfg_server, 2, 0),
	SHELL_CMD_ARG(ch, NULL, "ch <k> on|raw|pga|thr|rel <wert>", cmd_cfg_ch, 4, 0),
	SHELL_SUBCMD_SET_END
);
SHELL_CMD_REGISTER(cfg, &sub_cfg, "Konfiguration (Modul cfg)", NULL);

SHELL_STATIC_SUBCMD_SET_CREATE(sub_cal,
	SHELL_CMD_ARG(ch, NULL, "ch <k> <mA_ref>: cal_gain aus 2 s Messung", cmd_cal_ch, 3, 0),
	SHELL_CMD_ARG(gain, NULL, "gain <k> <faktor>: cal_gain direkt setzen", cmd_cal_gain, 3, 0),
	SHELL_CMD_ARG(offset, NULL, "Offset aller stromlosen Kanäle übernehmen", cmd_cal_offset, 1,
		      0),
	SHELL_SUBCMD_SET_END
);
SHELL_CMD_REGISTER(cal, &sub_cal, "Kalibrierung", NULL);
SHELL_CMD_REGISTER(det, NULL, "Erkennung: Zähler und Ströme", cmd_det);
SHELL_CMD_REGISTER(store, NULL, "Flash-Ringe", cmd_store);
SHELL_CMD_ARG_REGISTER(net, NULL, "Funk; 'net send' sendet sofort", cmd_net, 1, 1);
SHELL_CMD_ARG_REGISTER(pwr, NULL, "Betriebszustand; 'pwr lager' schaltet ab", cmd_pwr, 1, 1);
SHELL_CMD_REGISTER(reboot, NULL, "Neustart", cmd_reboot);
