# Board `sensoreinheit_rev15`

Zephyr-Board-Definition der Sensoreinheit, PCB Rev. 1.5 mit XIAO nRF54LM20A. Sie ist die eine Quelle für die Pinbelegung. Build-Ziel: `sensoreinheit_rev15/nrf54lm20a/cpuapp`.

## Pinbelegung

| Signal | Pin | Knoten |
|---|---|---|
| **ADC (ADS131M08)** | | |
| SPI_SCLK / MISO / MOSI | P1.04 / P1.05 / P1.06 | `&spi23` |
| ADC_CS_N | P3.06 | `cs-gpios` von `&spi23` |
| ADC_DRDY_N | P3.07 | `&ads131m08` `drdy-gpios` |
| ADC_SYNC_RST_N | P3.05 | `&ads131m08` `sync-reset-gpios` |
| MCU_CLK_EN | P3.01 | `&ads131m08` `clk-en-gpios` |
| **Bedienung** | | |
| OLED_EN | P3.04 | `&oled_vdd` (regulator-fixed) |
| I2C_SDA / SCL | P1.03 / P1.07 | `&i2c22`, `&oled` (SSD1306 @ 0x3C) |
| BTN_NEXT_N / BTN_OK_N | P1.08 / P1.09 | `gpio-keys`, `sw0` / `sw1` |
| Konsole TX / RX | P1.11 / P1.10 | `&uart20` |
| **Versorgung und Speicher** | | |
| EH_ON_3V3 (Ernte aktiv) | P3.00 | `zephyr,user` `eh-on-gpios` |
| nPM1300 | SDA P1.18 / SCL P1.17 (Bit-Bang-I2C) | `&pmic`, Ladeschluss 4,10 V |
| Flash PY25Q64 (8 MB) | P2.00 bis P2.05 | `&spi00`, `&py25q64` |
| **Auf dem XIAO** | | |
| LED rot / blau / grün | P1.22 / P1.23 / P1.24, aktiv low | `led1` / `led0` / `led2` |
| Taster des XIAO | P0.09 | `sw2` |

Aufteilung des Flash: `ev_log` 512 KB, `rms_log` 1536 KB, `raw_log` 5 MB, `reserve` 1 MB.

## Dateien

| Datei | Inhalt |
|---|---|
| `sensoreinheit_rev15_nrf54lm20a_cpuapp.dts` | Trägerplatine: ADC, Taster, OLED, Ernte-Signal |
| `xiao_nrf54lm20a_modul.dtsi` | was auf dem XIAO sitzt: nPM1300, Flash-Partitionen, Takte, LEDs, Konsole |
| `sensoreinheit_rev15-pinctrl.dtsi` | Zuordnung der Pins zu UART20, SPIM23, TWIM22, SPIM00 |

## Herkunft

NCS v3.4.2 enthält das XIAO-Board nicht. Diese Definition ist deshalb von `boards/seeed/xiao_nrf54lm20a` aus `nrfconnect/sdk-zephyr` abgeleitet (Zweig `main`, letzter Commit am Board-Ordner `303242d` vom 22.05.2026). Dass v3.4.2 alles Nötige mitbringt, ist geprüft: SoC `nrf54lm20a`, `nordic/nrf54lm20a_cpuapp.dtsi`, `gpio3`, `spi00`, `spi23`, `i2c22`, `uart20`, `grtc` und die RRAM-Partitionsdatei.

- **Korrigiert, am Modul nachgewiesen:** Die Seeed-Datei nennt für den nPM1300 fälschlich P1.15/P1.16 und vertauscht die rote und die blaue LED.
- **Weggelassen:** IMU, PDM, UART21 (Konflikt mit den Tastern), NFCT, PWM-LEDs, SAADC-Kanäle, XIAO-Steckerleiste, FLPR-Ziel.

## Offen [prüfen]

Lastkapazität des 32-kHz-Quarzes: eingestellt sind 13 pF. Damit geht die Uhr um 33,9 ppm falsch, mit 17 pF um 37,9 ppm in die andere Richtung; der passende Wert liegt dazwischen ([Messung](../../../../../docs/bringup/einheit-01-drift-2026-12-23.md)).

Außerdem: GRTC-Capture-Kanal für die Erfassungskette, FLPR-Speicher dem M33 zurückgeben, TIMER20/21 gegen MPSL/802.15.4, SPI-Takt des ADS131M08, OLED-Parameter, Ladestrom und NTC des Akkus.
