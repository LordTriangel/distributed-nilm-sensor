-- Schema-Version 2 von nilm.db: Aufbereitung (Softwareplan 6.5). Alle Tabellen hier sind
-- abgeleitet; nilm-proc kann sie jederzeit aus events, rms_1s und status_log neu bilden.

CREATE TABLE IF NOT EXISTS event_checks (       -- Einordnung und Plausibilität je Event
  event_id       INTEGER PRIMARY KEY REFERENCES events,
  switching      TEXT NOT NULL CHECK (switching IN ('ein','aus','aenderung')),
  i_rms_after_ma INTEGER,                       -- erster ganzer 1-s-Wert nach dem Übergang
  plausible      INTEGER,                       -- 1 passt zu i_post, 0 nicht, NULL nicht prüfbar
  group_event    INTEGER REFERENCES events      -- mehrphasiges Gerät: erstes Event der Gruppe
);
CREATE TABLE IF NOT EXISTS measurement_gaps (   -- „keine Messung“: hier fehlt die Dauerreihe
  unit_id        INTEGER NOT NULL REFERENCES units,
  from_utc_ns    INTEGER NOT NULL,              -- letzter vorhandener Wert vor der Lücke
  to_utc_ns      INTEGER NOT NULL,              -- Beginn des ersten Intervalls danach; dauert die Lücke an,
                                                -- der letzte Lauf von nilm-proc
  reason         TEXT NOT NULL,                 -- Zustand der Einheit, 'Neustart' oder 'Daten fehlen'; vorläufig
                                                -- auch 'kein Kontakt', 'kein Zeitabgleich', 'Daten stehen aus'
  PRIMARY KEY (unit_id, from_utc_ns)
);
CREATE TABLE IF NOT EXISTS alerts (             -- Überwachung, eine Zeile je Auftreten
  id             INTEGER PRIMARY KEY,
  unit_id        INTEGER NOT NULL REFERENCES units,
  kind           TEXT NOT NULL,                 -- z. B. 'kontakt', 'akku' (monitor.py)
  text           TEXT NOT NULL,
  since_utc_ns   INTEGER NOT NULL,
  cleared_utc_ns INTEGER                        -- NULL = besteht noch
);
ALTER TABLE load_cycles ADD COLUMN note TEXT;   -- NULL = vollständiger Zyklus ohne Auffälligkeit
-- Zugriffswege von prep.py (Zyklen je Kanal, Dauerreihe nach UTC) und chan.py (jüngste Auswertungen)
CREATE INDEX IF NOT EXISTS load_cycles_ch ON load_cycles (unit_id, ch, t_on_utc_ns);
CREATE INDEX IF NOT EXISTS channel_scans_ts ON channel_scans (ts_utc_ns);
CREATE INDEX IF NOT EXISTS rms_1s_utc ON rms_1s (boot_pk, t_utc_ns);
