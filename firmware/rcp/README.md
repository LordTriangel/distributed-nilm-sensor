# Thread-RCP auf dem nRF52840-Dongle

Der Dongle steckt am Raspberry Pi und ist der Funkteil des OpenThread Border Routers (`ot-br-posix`). Er läuft als Radio Co-Processor (RCP) und spricht Spinel über USB CDC ACM.

## Bauen (NCS v3.4.2, selber Workspace wie die Sensoreinheit)

Aus `C:\nilm` in der Toolchain-Shell:

```
west build -b nrf52840dongle/nrf52840 nrf/samples/openthread/coprocessor -d build/rcp
```

[prüfen] Für den Dongle ist USB-Transport nötig. Im README des Samples (`nrf/samples/openthread/coprocessor/README.rst`, Stand v3.4.2) nachsehen, welches Snippet bzw. Overlay dafür vorgesehen ist (z. B. `-S usb` oder eine `*_usb.conf`), und den Befehl hier ergänzen.

## Flashen (USB-DFU-Bootloader des Dongles)

1. Dongle einstecken, seitliche Reset-Taste drücken, die rote LED pulsiert.
2. Paket bauen und übertragen:
   ```
   nrfutil install nrf5sdk-tools
   nrfutil nrf5sdk-tools pkg generate --hw-version 52 --sd-req=0x00 --application build/rcp/merged.hex --application-version 1 rcp_dongle.zip
   nrfutil nrf5sdk-tools dfu usb-serial -pkg rcp_dongle.zip -p COMx
   ```
   Alternativ: nRF Connect for Desktop → Programmer.

Die fertige `rcp_dongle.zip` und die `merged.hex` werden hier mit Datum und Commit des NCS abgelegt, damit der Pi ohne Neubau eingerichtet werden kann.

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
