-- Datenbank nilm.db (Schema-Version 1). Grundlage: Softwareplan 6.3 (v1.4) im privaten
-- Arbeits-Repo. Ergänzungen gegenüber dem Plan sind mit [Festlegung] markiert und in
-- pi/README.md aufgezählt. Alle Zeiten ganzzahlig: Einheitenzeit in µs (*_us),
-- UTC in ns seit 1970 (*_utc_ns).

-- Stammdaten
CREATE TABLE IF NOT EXISTS units (
  unit_id        INTEGER PRIMARY KEY,           -- 16 bit, steht auf der Platine
  eui64          TEXT UNIQUE,
  name           TEXT, location TEXT,
  hw_rev         TEXT, first_seen_utc_ns INTEGER, last_seen_utc_ns INTEGER,
  last_addr      TEXT                           -- [Festlegung] letzte Quelladresse (IPv6)
);
CREATE TABLE IF NOT EXISTS boots (                            -- eine Zeitepoche je Neustart
  boot_pk        INTEGER PRIMARY KEY,
  unit_id        INTEGER NOT NULL REFERENCES units,
  boot_id        INTEGER NOT NULL,              -- 32 bit Zufall von der Einheit
  fw_version     TEXT, reset_reason INTEGER, cfg_ver INTEGER,
  filter_delay_us INTEGER,                      -- von der Einheit bereits abgezogen
  first_seen_utc_ns INTEGER,
  hello_seen     INTEGER DEFAULT 1,             -- 0 = automatisch angelegt, kein Hello empfangen
  UNIQUE (unit_id, boot_id)
);
CREATE TABLE IF NOT EXISTS boot_channels (                    -- [Festlegung] Kalibrierung aus dem Hello je Epoche
  boot_pk        INTEGER NOT NULL REFERENCES boots,
  ch             INTEGER NOT NULL CHECK (ch BETWEEN 0 AND 7),
  pga INTEGER, cal_gain REAL, enabled INTEGER, cal_offset INTEGER,
  PRIMARY KEY (boot_pk, ch)
);
CREATE TABLE IF NOT EXISTS channels (                         -- Zuordnung, mit Gültigkeit (Umklemmen!)
  unit_id        INTEGER NOT NULL REFERENCES units,
  ch             INTEGER NOT NULL CHECK (ch BETWEEN 0 AND 7),
  valid_from_utc_ns INTEGER NOT NULL,
  label          TEXT,
  phase          TEXT CHECK (phase IN ('L1','L2','L3','?')),
  device         TEXT, three_phase INTEGER DEFAULT 0,
  ct_type        TEXT DEFAULT 'SCT-013-000', burden_ohm REAL DEFAULT 32.0,
  pga_gain       INTEGER, cal_gain REAL, cal_offset REAL,
  idle_ma        INTEGER DEFAULT 0,
  enabled        INTEGER DEFAULT 1,
  PRIMARY KEY (unit_id, ch, valid_from_utc_ns)
);

-- Zeit
CREATE TABLE IF NOT EXISTS sync_exchanges (
  id             INTEGER PRIMARY KEY,
  boot_pk        INTEGER NOT NULL REFERENCES boots,
  seq            INTEGER NOT NULL,              -- u32 im Protokoll
  t1_us INTEGER, t2_utc_ns INTEGER, t3_utc_ns INTEGER, t4_us INTEGER,   -- t4 kommt mit dem Folgepaket
  rtt_us         INTEGER GENERATED ALWAYS AS ((t4_us - t1_us) - (t3_utc_ns - t2_utc_ns)/1000) VIRTUAL,
  burst          INTEGER, used INTEGER DEFAULT 0,                       -- von nilm-proc gesetzt
  UNIQUE (boot_pk, seq)
);
CREATE TABLE IF NOT EXISTS clock_segments (                   -- stückweise lineares Uhrmodell
  boot_pk        INTEGER NOT NULL REFERENCES boots,
  from_us INTEGER NOT NULL, to_us INTEGER NOT NULL,
  utc0_ns INTEGER NOT NULL, us0 INTEGER NOT NULL, rate_ppb INTEGER NOT NULL,  -- utc = utc0 + (t-us0)*1000*(1+rate_ppb/1e9)
  resid_rms_us INTEGER, n_points INTEGER, final INTEGER DEFAULT 0,
  PRIMARY KEY (boot_pk, from_us)
);

-- Messdaten
CREATE TABLE IF NOT EXISTS events (
  id             INTEGER PRIMARY KEY,
  boot_pk        INTEGER NOT NULL REFERENCES boots,
  seq            INTEGER NOT NULL,
  ch             INTEGER NOT NULL, kind INTEGER NOT NULL, flags INTEGER NOT NULL, det INTEGER,
  t_start_us     INTEGER NOT NULL, dur_ms INTEGER,
  i_pre_ma INTEGER, i_post_ma INTEGER, i_os_ma INTEGER, i_peak_ma INTEGER,
  raw_id         INTEGER,
  t_start_utc_ns INTEGER, t_unc_us INTEGER, utc_final INTEGER DEFAULT 0,  -- von nilm-proc
  received_utc_ns INTEGER NOT NULL,
  UNIQUE (boot_pk, seq)
);
CREATE INDEX IF NOT EXISTS events_utc ON events (t_start_utc_ns);
CREATE TABLE IF NOT EXISTS rms_1s (
  boot_pk        INTEGER NOT NULL REFERENCES boots,
  t_us           INTEGER NOT NULL,              -- Ende des Intervalls
  t_utc_ns       INTEGER,
  c0 INTEGER, c1 INTEGER, c2 INTEGER, c3 INTEGER, c4 INTEGER, c5 INTEGER, c6 INTEGER, c7 INTEGER,  -- mA
  PRIMARY KEY (boot_pk, t_us)
) WITHOUT ROWID;
CREATE TABLE IF NOT EXISTS status_log (
  id INTEGER PRIMARY KEY, boot_pk INTEGER NOT NULL REFERENCES boots, received_utc_ns INTEGER,
  seq INTEGER, kind INTEGER, t_now_us INTEGER, cfg_ver INTEGER,   -- [Festlegung] aus dem Paket (7.3)
  uptime_s INTEGER, state INTEGER, vbat_mv INTEGER, soc_pct INTEGER, eh_on_pct INTEGER,
  rssi_dbm INTEGER, parent_rloc16 INTEGER,
  cnt_crc INTEGER, cnt_lost_blocks INTEGER, cnt_chain_restart INTEGER, cnt_overflow INTEGER,
  cnt_tx_fail INTEGER,                             -- [Festlegung] „Sendefehler“ aus 7.3
  cnt_mac_retry INTEGER, cnt_cca_fail INTEGER,
  fill_ev_pct INTEGER, fill_rms_pct INTEGER, fill_raw_pct INTEGER, temp_c INTEGER,
  filter_delay_us INTEGER, adc_mode INTEGER,       -- [Festlegung] aus dem Paket (7.3)
  pwr_flags INTEGER, fdata_mhz INTEGER,
  UNIQUE (boot_pk, seq)
);

-- Aufbereitung
CREATE TABLE IF NOT EXISTS load_cycles (
  id INTEGER PRIMARY KEY, unit_id INTEGER, ch INTEGER,
  on_event INTEGER REFERENCES events, off_event INTEGER REFERENCES events,
  t_on_utc_ns INTEGER, t_off_utc_ns INTEGER, delta_i_ma INTEGER, charge_mas INTEGER
);
CREATE TABLE IF NOT EXISTS channel_scans (
  ts_utc_ns INTEGER, node TEXT,
  channel INTEGER, rssi_max_dbm INTEGER, occupancy_pct REAL, method TEXT
);
CREATE TABLE IF NOT EXISTS channel_changes (ts_utc_ns INTEGER, old_ch INTEGER, new_ch INTEGER, delay_s INTEGER, reason TEXT);
CREATE TABLE IF NOT EXISTS config_versions (cfg_ver INTEGER, unit_id INTEGER, created_utc_ns INTEGER, payload BLOB,
                              PRIMARY KEY (unit_id, cfg_ver));
CREATE TABLE IF NOT EXISTS ingest_state (                     -- je Epoche und Datenart, für Lücken
  boot_pk INTEGER NOT NULL REFERENCES boots, kind INTEGER NOT NULL,   -- 1 e, 2 r, 3 w, 4 s
  last_seq INTEGER, gap_count INTEGER DEFAULT 0, gap_seqs INTEGER DEFAULT 0,
  PRIMARY KEY (boot_pk, kind)
);

-- Sicht für die Auswertung: Kanalzuordnung, die zur Zeit des Events galt
CREATE VIEW IF NOT EXISTS v_events AS
SELECT e.id, e.boot_pk, e.seq, b.unit_id, b.boot_id, u.name AS unit_name, u.location,
       e.ch, c.label, c.phase, c.device, c.three_phase, c.idle_ma,
       e.kind, e.flags, e.det, e.t_start_us, e.t_start_utc_ns, e.t_unc_us, e.utc_final,
       e.dur_ms, e.i_pre_ma, e.i_post_ma, e.i_os_ma, e.i_peak_ma, e.raw_id, e.received_utc_ns
FROM events e
JOIN boots b ON b.boot_pk = e.boot_pk
JOIN units u ON u.unit_id = b.unit_id
LEFT JOIN channels c ON c.unit_id = b.unit_id AND c.ch = e.ch AND c.valid_from_utc_ns = (
  SELECT MAX(c2.valid_from_utc_ns) FROM channels c2
  WHERE c2.unit_id = b.unit_id AND c2.ch = e.ch
    AND c2.valid_from_utc_ns <= COALESCE(e.t_start_utc_ns, e.received_utc_ns));
