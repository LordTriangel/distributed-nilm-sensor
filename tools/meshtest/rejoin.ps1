# Messlauf F: Ausfall des Parent/Leaders, Neustart der Einheit, Ausfall des Border Routers
# Aufruf: rejoin.ps1 [-Pi <benutzer>@<adresse>] [-PiExtAddr <16 Hexziffern>] (etwa 8 min)
#
# -Pi         SSH-Ziel des Raspberry Pi
# -PiExtAddr  Extended Address des Pi-Knotens, auf dem Pi mit "sudo ot-ctl extaddr" zu lesen
# Ohne Angabe gelten $LokalPi und $LokalPiExtAddr aus lokal.ps1, siehe phase.ps1.
#
# Voraussetzungen wie phase.ps1. Auswertung auf dem Pi im Lauf F_rejoin; die MARK-Zeilen tragen
# die Pi-Zeit, damit sich die Schritte den CSV-Dateien zuordnen lassen.
param([string]$Pi, [string]$PiExtAddr)
if (Test-Path "$PSScriptRoot/lokal.ps1") { . "$PSScriptRoot/lokal.ps1" }
if (-not $Pi) { $Pi = $LokalPi }
if (-not $PiExtAddr) { $PiExtAddr = $LokalPiExtAddr }
if (-not $Pi) { throw 'SSH-Ziel fehlt: -Pi angeben oder lokal.ps1 nach lokal.ps1.example anlegen' }
if ($PiExtAddr -notmatch '^[0-9a-fA-F]{16}$') { throw 'PiExtAddr fehlt oder hat nicht 16 Hexziffern' }
$py = 'C:\ncs\toolchains\5f5ef0cea0\opt\bin\python.exe'
$t = 'C:\nilm\distributed-nilm-sensor\tools\meshtest\sercmd.py'
# Zeitpunkt eines Schritts in Pi-Zeit ausgeben
function Mark($what) { $ts = ssh -o BatchMode=yes $Pi "date +%s.%N"; "MARK $ts $what" }
# Zustand des XIAO: Rolle, Parent und die Zähler aus "mt stat"
function Xstat { & $py $t COM9 "ot state" "ot parent" "mt stat" | Select-String -Pattern '^(child|router|leader|detached|disabled)|Rloc|unit|sync tx' }

# XIAO als SED an den nice!nano zwingen (Pi vorübergehend sperren), danach Filter aus
& $py $t COM9 "ot mode -" "ot macfilter addr clear" "ot macfilter addr add $PiExtAddr" "ot macfilter addr denylist" "ot thread stop" "ot thread start" | Out-Null
Start-Sleep 25
& $py $t COM9 "ot macfilter addr disable" "ot macfilter addr clear" | Out-Null
ssh -o BatchMode=yes $Pi "bash ~/meshtest/pi_run.sh F_rejoin"
Start-Sleep 40
"--- Ausgangszustand"; Xstat

Mark "T1 nano thread stop (Parent und Leader faellt aus)"
& $py $t COM10 "ot thread stop" "ot ifconfig down" | Out-Null
Start-Sleep 150
"--- nach T1"; Xstat
ssh -o BatchMode=yes $Pi "sudo ot-ctl state; sudo ot-ctl child table | grep -E '^\| +[0-9]'"
Mark "T1b nano thread start"
& $py $t COM10 "ot ifconfig up" "ot thread start" | Out-Null
Start-Sleep 45
"--- nano wieder da"; & $py $t COM10 "ot state" "mt stat" | Select-String -Pattern '^(child|router|leader|detached)|sync tx|ev seq'

Mark "T2 XIAO reboot"
& $py $t COM9 "mt reboot" | Out-Null
Start-Sleep 45
"--- nach T2"; Xstat

Mark "T3 otbr-agent stop"
ssh -o BatchMode=yes $Pi "sudo systemctl stop otbr-agent"
Start-Sleep 60
Mark "T3b otbr-agent start"
ssh -o BatchMode=yes $Pi "sudo systemctl start otbr-agent"
Start-Sleep 75
"--- nach T3"; Xstat
& $py $t COM10 "ot state" "mt stat" | Select-String -Pattern '^(child|router|leader|detached)|sync tx|ev seq'
ssh -o BatchMode=yes $Pi "sudo ot-ctl state; cd ~/meshtest; python3 mt_analyze.py F_rejoin --json"
