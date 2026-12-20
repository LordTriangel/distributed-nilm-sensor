-- Datenbank raw.db (Schema-Version 1): Rohdatenfenster als BLOB, getrennt von nilm.db,
-- damit die Hauptdatenbank klein und schnell zu sichern bleibt (Softwareplan 6.3).
CREATE TABLE IF NOT EXISTS raw_windows (
  boot_pk INTEGER NOT NULL, raw_id INTEGER NOT NULL, ch INTEGER NOT NULL,
  t_first_us INTEGER NOT NULL, n_samples INTEGER NOT NULL,
  fs_hz REAL,                                   -- [Festlegung] NULL, solange kein Status der Epoche mit fdata_mhz da ist; nilm-proc trägt nach
  lsb_na REAL NOT NULL,                         -- nA primär je LSB inkl. Kalibrierung
  data BLOB,                                    -- n_samples × int24 LE
  received INTEGER DEFAULT 0,                   -- lückenlos empfangene Abtastwerte ab Index 0
  complete INTEGER DEFAULT 0,
  PRIMARY KEY (boot_pk, raw_id)
);
