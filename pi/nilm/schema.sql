-- Datenbank nilm.db (Schema-Version 1). Grundlage: Softwareplan 6.3 (v1.4) im privaten
-- Arbeits-Repo. Ergänzungen gegenüber dem Plan sind mit [Festlegung] markiert und in
-- pi/README.md aufgezählt. Alle Zeiten ganzzahlig: Einheitenzeit in µs (*_us),
-- UTC in ns seit 1970 (*_utc_ns).

-- ================================================================ Stammdaten
-- Sensoreinheiten; legt nilm-ingest beim ersten Kontakt an, Name und Ort trägt der Betreiber ein.
CREATE TABLE IF NOT EXISTS units (
  unit_id        INTEGER PRIMARY KEY,           -- 16 bit, steht auf der Platine
  eui64          TEXT UNIQUE,                   -- bleibt leer, die Quelladresse verrät sie nicht
  name           TEXT, location TEXT,           -- location = Verteiler
  hw_rev         TEXT, first_seen_utc_ns INTEGER, last_seen_utc_ns INTEGER,
  last_addr      TEXT                           -- [Festlegung] letzte Quelladresse (IPv6)
);
-- Einheitenzeiten (*_us) beginnen bei jedem Start bei 0 und gelten nur zusammen mit boot_pk.
CREATE TABLE IF NOT EXISTS boots (                            -- eine Zeitepoche je Neustart
  boot_pk        INTEGER PRIMARY KEY,
  unit_id        INTEGER NOT NULL REFERENCES units,
  boot_id        INTEGER NOT NULL,              -- 32 bit Zufall von der Einheit
  fw_version     TEXT, reset_reason INTEGER, cfg_ver INTEGER,   -- aus dem Hello (FORMAT.md 6)
  filter_delay_us INTEGER,                      -- µs, von der Einheit bereits abgezogen
  first_seen_utc_ns INTEGER,
  hello_seen     INTEGER DEFAULT 1,             -- 0 = automatisch angelegt, kein Hello empfangen
  UNIQUE (unit_id, boot_id)
);
CREATE TABLE IF NOT EXISTS boot_channels (                    -- [Festlegung] Kalibrierung aus dem Hello je Epoche
  boot_pk        INTEGER NOT NULL REFERENCES boots,
  ch             INTEGER NOT NULL CHECK (ch BETWEEN 0 AND 7),
  pga INTEGER, cal_gain REAL, enabled INTEGER, cal_offset INTEGER,   -- cal_offset in LSB
  PRIMARY KEY (boot_pk, ch)
);
-- Welcher Stromkreis hängt an welchem Kanal. Eine Zeile gilt bis zur nächsten desselben Kanals.
CREATE TABLE IF NOT EXISTS channels (                         -- Zuordnung, mit Gültigkeit (Umklemmen!)
  unit_id        INTEGER NOT NULL REFERENCES units,
  ch             INTEGER NOT NULL CHECK (ch BETWEEN 0 AND 7),
  valid_from_utc_ns INTEGER NOT NULL,
  label          TEXT,                          -- Abgang
  phase          TEXT CHECK (phase IN ('L1','L2','L3','?')),
  device         TEXT, three_phase INTEGER DEFAULT 0,   -- 1 = Kanal gehört zu mehrphasigem Gerät
  ct_type        TEXT DEFAULT 'SCT-013-000', burden_ohm REAL DEFAULT 32.0,   -- Stromwandler, Bürde in Ohm
  pga_gain       INTEGER, cal_gain REAL, cal_offset REAL,
  idle_ma        INTEGER DEFAULT 0,             -- Ruhestrom in mA für die Ein/Aus-Entscheidung
  enabled        INTEGER DEFAULT 1,
  PRIMARY KEY (unit_id, ch, valid_from_utc_ns)
);

-- ================================================================ Zeit
-- Austausche des Zeitabgleichs (FORMAT.md 8), Rohdaten des Uhrmodells; schreibt nilm-timed.
-- t1, t4 in der Uhr der Einheit, t2, t3 in der Uhr des Pi.
CREATE TABLE IF NOT EXISTS sync_exchanges (
  id             INTEGER PRIMARY KEY,
  boot_pk        INTEGER NOT NULL REFERENCES boots,
  seq            INTEGER NOT NULL,              -- u32 im Protokoll
  t1_us INTEGER, t2_utc_ns INTEGER, t3_utc_ns INTEGER, t4_us INTEGER,   -- t4 kommt mit dem Folgepaket
  rtt_us         INTEGER GENERATED ALWAYS AS ((t4_us - t1_us) - (t3_utc_ns - t2_utc_ns)/1000) VIRTUAL,
  burst          INTEGER, used INTEGER DEFAULT 0,                       -- von nilm-proc gesetzt:
                 -- burst = Nummer der Serie, used = 1: Stützpunkt des Uhrmodells
  UNIQUE (boot_pk, seq)
);
-- Gilt für Einheitenzeiten ab from_us bis to_us; nilm-proc ersetzt alle Zeilen einer Epoche je Lauf.
CREATE TABLE IF NOT EXISTS clock_segments (                   -- stückweise lineares Uhrmodell
  boot_pk        INTEGER NOT NULL REFERENCES boots,
  from_us INTEGER NOT NULL, to_us INTEGER NOT NULL,
  utc0_ns INTEGER NOT NULL, us0 INTEGER NOT NULL, rate_ppb INTEGER NOT NULL,  -- utc = utc0 + (t-us0)*1000*(1+rate_ppb/1e9)
  resid_rms_us INTEGER, n_points INTEGER, final INTEGER DEFAULT 0,
                 -- Reststreuung in µs, Zahl der Stützpunkte, final = 1: ändert sich nicht mehr
  PRIMARY KEY (boot_pk, from_us)
);

-- ================================================================ Messdaten
-- Erkannte Übergänge (FORMAT.md 3), Ströme in mA primär; schreibt nilm-ingest, die UTC-Spalten nilm-proc.
CREATE TABLE IF NOT EXISTS events (
  id             INTEGER PRIMARY KEY,
  boot_pk        INTEGER NOT NULL REFERENCES boots,
  seq            INTEGER NOT NULL,
  ch             INTEGER NOT NULL, kind INTEGER NOT NULL, flags INTEGER NOT NULL, det INTEGER,
                 -- kind 1 steigend, 2 fallend; det 255 = Flanke am Prüfeingang
  t_start_us     INTEGER NOT NULL, dur_ms INTEGER,   -- dur_ms 65535 = Zeitüberschreitung
  i_pre_ma INTEGER, i_post_ma INTEGER, i_os_ma INTEGER, i_peak_ma INTEGER,
  raw_id         INTEGER,                       -- raw.raw_windows, NULL = kein Rohdatenfenster
  t_start_utc_ns INTEGER, t_unc_us INTEGER, utc_final INTEGER DEFAULT 0,  -- von nilm-proc:
                 -- NULL = noch ohne Zeitabgleich, t_unc_us = Unsicherheit, utc_final 0 = extrapoliert
  received_utc_ns INTEGER NOT NULL,
  UNIQUE (boot_pk, seq)
);
CREATE INDEX IF NOT EXISTS events_utc ON events (t_start_utc_ns);
-- Dauerreihe der Effektivströme (FORMAT.md 4), üblicherweise eine Zeile je Sekunde.
CREATE TABLE IF NOT EXISTS rms_1s (
  boot_pk        INTEGER NOT NULL REFERENCES boots,
  t_us           INTEGER NOT NULL,              -- Ende des Intervalls
  t_utc_ns       INTEGER,
  c0 INTEGER, c1 INTEGER, c2 INTEGER, c3 INTEGER, c4 INTEGER, c5 INTEGER, c6 INTEGER, c7 INTEGER,  -- mA
                 -- NULL = Kanal nicht übertragen
  PRIMARY KEY (boot_pk, t_us)
) WITHOUT ROWID;
-- Statusmeldungen (FORMAT.md 6), Zähler cnt_* laufend seit Start, u16 mit Überlauf.
CREATE TABLE IF NOT EXISTS status_log (
  id INTEGER PRIMARY KEY, boot_pk INTEGER NOT NULL REFERENCES boots, received_utc_ns INTEGER,
  seq INTEGER, kind INTEGER, t_now_us INTEGER, cfg_ver INTEGER,   -- [Festlegung] aus dem Paket (7.3)
  uptime_s INTEGER, state INTEGER, vbat_mv INTEGER, soc_pct INTEGER, eh_on_pct INTEGER,
                 -- soc_pct 255 = unbekannt, eh_on_pct = Zeitanteil mit aktiver Ernte
  rssi_dbm INTEGER, parent_rloc16 INTEGER,         -- rssi_dbm 127 = unbekannt
  cnt_crc INTEGER, cnt_lost_blocks INTEGER, cnt_chain_restart INTEGER, cnt_overflow INTEGER,
  cnt_tx_fail INTEGER,                             -- [Festlegung] „Sendefehler“ aus 7.3
  cnt_mac_retry INTEGER, cnt_cca_fail INTEGER,     -- Hinweis auf Störungen des Funkkanals
  fill_ev_pct INTEGER, fill_rms_pct INTEGER, fill_raw_pct INTEGER, temp_c INTEGER,   -- %, %, %, °C
  filter_delay_us INTEGER, adc_mode INTEGER,       -- [Festlegung] aus dem Paket (7.3)
  pwr_flags INTEGER, fdata_mhz INTEGER,            -- Bitfeld; Datenrate in mHz (Millihertz)
  UNIQUE (boot_pk, seq)
);

-- ================================================================ Aufbereitung und Betrieb
-- Betriebszyklen aus Ein- und Aus-Event, von nilm-proc abgeleitet (prep.py).
CREATE TABLE IF NOT EXISTS load_cycles (
  id INTEGER PRIMARY KEY, unit_id INTEGER, ch INTEGER,
  on_event INTEGER REFERENCES events, off_event INTEGER REFERENCES events,
  t_on_utc_ns INTEGER, t_off_utc_ns INTEGER, delta_i_ma INTEGER, charge_mas INTEGER
                 -- delta_i_ma = Sprunghöhe, charge_mas = Ladung in mA·s aus rms_1s
);
-- Störpegel der Funkkanäle; alle Messorte einer Auswertung tragen denselben Zeitstempel (chan.py).
CREATE TABLE IF NOT EXISTS channel_scans (
  ts_utc_ns INTEGER, node TEXT,                 -- 'zentrale' oder 'router-0x<RLOC16>'
  channel INTEGER, rssi_max_dbm INTEGER, occupancy_pct REAL, method TEXT
                 -- method: 'scan', 'monitor', 'commissioner' oder 'erststart'
);
-- Kanalumzüge des Netzes; noch ohne Schreiber, weil nilm-chan nur misst.
CREATE TABLE IF NOT EXISTS channel_changes (ts_utc_ns INTEGER, old_ch INTEGER, new_ch INTEGER, delay_s INTEGER, reason TEXT);
-- Hinterlegte Konfigurationen je Einheit (payload = CBOR, FORMAT.md 7); es gilt der höchste cfg_ver.
CREATE TABLE IF NOT EXISTS config_versions (cfg_ver INTEGER, unit_id INTEGER, created_utc_ns INTEGER, payload BLOB,
                              PRIMARY KEY (unit_id, cfg_ver));
CREATE TABLE IF NOT EXISTS ingest_state (                     -- je Epoche und Datenart, für Lücken
  boot_pk INTEGER NOT NULL REFERENCES boots, kind INTEGER NOT NULL,   -- 1 e, 2 r, 3 w, 4 s
  last_seq INTEGER, gap_count INTEGER DEFAULT 0, gap_seqs INTEGER DEFAULT 0,
                 -- höchste empfangene Nummer, Zahl der Lücken, Zahl der darin fehlenden Nummern
  PRIMARY KEY (boot_pk, kind)
);

-- Sicht für die Auswertung: Kanalzuordnung, die zur Zeit des Events galt. Events ohne UTC-Zeit werden
-- ersatzweise nach der Empfangszeit zugeordnet; ohne Zuordnung bleiben die Spalten aus channels NULL.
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
