# Board `sensoreinheit_rev15`

Build-Ziel: `sensoreinheit_rev15/nrf54lm20a/cpuapp`

Abgeleitet von `boards/seeed/xiao_nrf54lm20a` aus `nrfconnect/sdk-zephyr` (Zweig `main`, letzter Commit am Board-Ordner `303242d` vom 22.05.2026), weil NCS v3.4.2 das XIAO-Board nicht enthält. Gegen v3.4.2 geprüft: SoC `nrf54lm20a`, `nordic/nrf54lm20a_cpuapp.dtsi`, `gpio3`, `spi00`, `spi23`, `i2c22`, `uart20`, `grtc` und die RRAM-Partitionsdatei sind vorhanden.

| Signal | Pin | Knoten |
|---|---|---|
| SPI_SCLK / MISO / MOSI | P1.04 / P1.05 / P1.06 | `&spi23` |
| ADC_CS_N | P3.06 | `cs-gpios` von `&spi23` |
| ADC_DRDY_N | P3.07 | `&ads131m08` `drdy-gpios` |
| ADC_SYNC_RST_N | P3.05 | `&ads131m08` `sync-reset-gpios` |
| MCU_CLK_EN | P3.01 | `&ads131m08` `clk-en-gpios` |
| EH_ON_3V3 | P3.00 | `zephyr,user` `eh-on-gpios` |
| OLED_EN | P3.04 | `&oled_vdd` (regulator-fixed) |
| I2C_SDA / SCL | P1.03 / P1.07 | `&i2c22`, `&oled` (SSD1306 @ 0x3C) |
| BTN_NEXT_N / BTN_OK_N | P1.08 / P1.09 | `gpio-keys`, `sw0` / `sw1` |
| Konsole TX / RX | P1.11 / P1.10 | `&uart20` |
| Flash PY25Q64 | P2.00 bis P2.05 | `&spi00`, `&py25q64` mit Partitionen ev_log, rms_log, raw_log, reserve |
| nPM1300 | SDA P1.18 / SCL P1.17 (Bit-Bang-I2C, Seeed-Datei nennt falsch P1.15/P1.16) | `&pmic`, Ladeschluss 4,10 V (E6) |

Gegenüber dem Seeed-Board weggelassen: IMU, PDM, UART21 (Konflikt mit den Tastern), NFCT, PWM-LEDs, SAADC-Kanäle, XIAO-Steckerleiste, FLPR-Ziel.

Offen [prüfen]: GRTC-Capture-Kanal für die Erfassungskette, FLPR-Speicher dem M33 zurückgeben, TIMER20/21 gegen MPSL/802.15.4 prüfen, SPI-Takt des ADS131M08, OLED-Parameter, Ladestrom/NTC des Akkus, OpenOCD-Unterstützung des nRF54LM20A.
