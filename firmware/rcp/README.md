# Thread-RCP auf dem nRF52840-Dongle

Der Dongle steckt am Raspberry Pi und ist der Funkteil des OpenThread Border Routers (`ot-br-posix`). Er läuft als Radio Co-Processor (RCP) und spricht Spinel über USB CDC ACM.

## Bauen (NCS v3.4.2, selber Workspace wie die Sensoreinheit)

Aus `C:\nilm` in der Toolchain-Shell:

```
west build -b nrf52840dongle/nrf52840 nrf/samples/openthread/coprocessor -d build/rcp
```

Kein Snippet nötig: Das Sample bringt für `nrf52840dongle/nrf52840` eigene Board-Dateien mit (USB CDC ACM, Spinel über `zephyr,ot-uart`, `reset bootloader` über P0.19). Am 13.11.2026 gebaut: 135 KB Flash, 34 KB RAM. Ergebnis: `build/rcp/coprocessor/zephyr/zephyr.hex`, abgelegt als `rcp_nrf52840dongle_ncs-v3.4.2.hex` in diesem Ordner.

## Flashen (USB-DFU-Bootloader des Dongles)

1. Dongle einstecken, seitliche Reset-Taste drücken, die rote LED pulsiert.
2. Paket bauen und übertragen:
   ```
   nrfutil install nrf5sdk-tools
   nrfutil nrf5sdk-tools pkg generate --hw-version 52 --sd-req=0x00 --application rcp_nrf52840dongle_ncs-v3.4.2.hex --application-version 1 rcp_dongle.zip
   nrfutil nrf5sdk-tools dfu usb-serial -pkg rcp_dongle.zip -p COMx
   ```
   Alternativ: nRF Connect for Desktop → Programmer.

Die fertige Hex-Datei (und später die `rcp_dongle.zip`) wird hier mit Datum und Commit des NCS abgelegt, damit der Pi ohne Neubau eingerichtet werden kann.

## Falls die Sensoreinheit später auf NCS ≥ v3.5 wechselt

Dann ist der Dongle im Sample nicht mehr gelistet. Eigener Workspace nur für den RCP:

```
mkdir C:\nilm-rcp && cd C:\nilm-rcp
west init -m https://github.com/nrfconnect/sdk-nrf --mr v3.4.2
west update
west build -b nrf52840dongle/nrf52840 nrf/samples/openthread/coprocessor -d build/rcp
```

Alternative ohne NCS: `ot-nrf528xx` von OpenThread, `script/build nrf52840 USB_trans -DOT_BOOTLOADER=USB`.

Hinweis: Host (`ot-br-posix`) und RCP sollten aus nicht zu weit auseinanderliegenden OpenThread-Ständen kommen. Bei „RCP API version“-Fehlern den RCP aus einem passenden Stand neu bauen.
