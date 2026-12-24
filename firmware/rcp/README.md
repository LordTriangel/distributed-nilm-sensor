# Funkmodul am Pi (Thread-RCP)

Der Raspberry Pi hat kein Thread-Funkteil. Das übernimmt ein nRF52840-Modul am USB, das als Radio Co-Processor (RCP) für den OpenThread Border Router (`ot-br-posix`) arbeitet.

| Modul | Dateien | Stand |
|---|---|---|
| nRF52840-Dongle | `rcp_nrf52840dongle_ncs-v3.4.2.hex` (fertig gebaut) | gebaut 13.11.2026, 135 KB Flash, 34 KB RAM |
| nice!nano | `nice_nano/` (Konfiguration und Overlay) | seit 16.11.2026 am Pi im Einsatz |

## nRF52840-Dongle

**Flashen** über den USB-Bootloader, die fertige Hex-Datei genügt:

1. Dongle einstecken und die seitliche Reset-Taste drücken. Die rote LED pulsiert.
2. Paket bauen und übertragen (alternativ nRF Connect for Desktop → Programmer):
   ```
   nrfutil install nrf5sdk-tools
   nrfutil nrf5sdk-tools pkg generate --hw-version 52 --sd-req=0x00 --application rcp_nrf52840dongle_ncs-v3.4.2.hex --application-version 1 rcp_dongle.zip
   nrfutil nrf5sdk-tools dfu usb-serial -pkg rcp_dongle.zip -p COMx
   ```

**Selbst bauen**, aus `C:\nilm` in der Toolchain-Shell ([Einrichtung](../README.md#einmalige-einrichtung-windows)):

```
west build -b nrf52840dongle/nrf52840 nrf/samples/openthread/coprocessor -d build/rcp
```

Ergebnis: `build/rcp/coprocessor/zephyr/zephyr.hex`. Ein Snippet ist nicht nötig, das Sample bringt die Board-Dateien für den Dongle mit (USB CDC ACM, Spinel über `zephyr,ot-uart`, `reset bootloader` über P0.19). Eine neue Hex-Datei (und später `rcp_dongle.zip`) hier mit Datum und Commit des NCS ablegen, damit sich der Pi ohne Neubau einrichten lässt.

## nice!nano

Dasselbe Sample für das Board `promicro_nrf52840/nrf52840/uf2`, zusätzlich mit `nice_nano/rcp_nice_nano.conf` (`EXTRA_CONF_FILE`) und `nice_nano/rcp_nice_nano.overlay` (`EXTRA_DTC_OVERLAY_FILE`). Geflasht wird durch Kopieren der UF2-Datei auf das USB-Laufwerk des Bootloaders. OTBR darauf einstellen: `tools/meshtest/pi_otbr_start.sh` auf dem Pi.

## Bei Problemen

- **„RCP API version“-Fehler:** `ot-br-posix` und RCP stammen aus zu weit auseinanderliegenden OpenThread-Ständen. Den RCP aus einem passenden Stand neu bauen.
- **Sensoreinheit wechselt auf NCS ab v3.5:** Dort ist der Dongle im Sample nicht mehr gelistet. Der RCP bekommt dann einen eigenen Workspace:
  ```
  mkdir C:\nilm-rcp && cd C:\nilm-rcp
  west init -m https://github.com/nrfconnect/sdk-nrf --mr v3.4.2
  west update
  west build -b nrf52840dongle/nrf52840 nrf/samples/openthread/coprocessor -d build/rcp
  ```
  Alternative ohne NCS: `ot-nrf528xx` von OpenThread, `script/build nrf52840 USB_trans -DOT_BOOTLOADER=USB`.
