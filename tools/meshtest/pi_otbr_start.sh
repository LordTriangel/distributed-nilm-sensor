#!/bin/bash
# OTBR auf den nice!nano-RCP einstellen und starten (auf dem Pi ausführen)
# Aufruf: bash pi_otbr_start.sh
# Voraussetzungen: otbr-agent installiert, RCP am USB (Produktname beginnt mit "NILM_Thread_RCP"),
# sudo-Rechte. Überschreibt /etc/default/otbr-agent; Infrastrukturnetz ist wlan0.
RCP=$(ls /dev/serial/by-id/usb-NILM_Thread_RCP* | head -1)
echo "OTBR_AGENT_OPTS=\"-I wpan0 -B wlan0 spinel+hdlc+uart://${RCP}?uart-baudrate=1000000\"" | sudo tee /etc/default/otbr-agent
echo 'OTBR_NO_AUTO_ATTACH=0' | sudo tee -a /etc/default/otbr-agent
sudo systemctl daemon-reload
sudo systemctl enable otbr-agent
sudo systemctl restart otbr-agent
sleep 6
systemctl status otbr-agent --no-pager | head -12
sudo ot-ctl state
sudo ot-ctl rcp version
sudo ot-ctl version
