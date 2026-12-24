# Ein Messlauf: Knotenbefehle absetzen, Testdienst neu starten, warten, auswerten.
# Aufruf: phase.ps1 -Name B_x -Seconds 280 -Xiao "cmd1","cmd2" -Nano "cmd" [-ServerArgs "--drop 0.3"] [-Settle 15] [-Pi <benutzer>@<adresse>]
#
# -Name        Name des Laufs, zugleich Ausgabeverzeichnis auf dem Pi (~/meshtest/<Name>)
# -Seconds     Messdauer in s
# -Xiao/-Nano  Shell-Kommandos für den XIAO (COM9) bzw. den nice!nano (COM10) vor dem Lauf
# -ServerArgs  Argumente für mt_server.py
# -Settle      Wartezeit in s zwischen Knotenbefehlen und Start des Testdienstes
# -Pi          SSH-Ziel des Raspberry Pi; ohne Angabe gilt $LokalPi aus lokal.ps1
#
# lokal.ps1 liegt nur auf dem Messrechner (.gitignore), Vorlage ist lokal.ps1.example.
#
# Voraussetzungen: Windows-PC mit beiden Knoten am USB, Python der NCS-Toolchain mit pyserial,
# SSH-Zugang zum Pi ohne Passwortabfrage, dort pi_run.sh, mt_server.py und mt_analyze.py in ~/meshtest.
param([Parameter(Mandatory)][string]$Name, [int]$Seconds = 280, [string[]]$Xiao = @(),
      [string[]]$Nano = @(), [string]$ServerArgs = "", [int]$Settle = 15, [string]$Pi)
if (Test-Path "$PSScriptRoot/lokal.ps1") { . "$PSScriptRoot/lokal.ps1" }
if (-not $Pi) { $Pi = $LokalPi }
if (-not $Pi) { throw 'SSH-Ziel fehlt: -Pi angeben oder lokal.ps1 nach lokal.ps1.example anlegen' }
$py = 'C:\ncs\toolchains\5f5ef0cea0\opt\bin\python.exe'
$t = 'C:\nilm\distributed-nilm-sensor\tools\meshtest\sercmd.py'
if ($Nano.Count) { & $py $t COM10 @Nano | Out-Null }
if ($Xiao.Count) { & $py $t COM9 @Xiao | Out-Null }
Start-Sleep $Settle
"=== $Name : Zustand vor dem Lauf"
& $py $t COM9 "ot state" "ot mode" "ot parent" "mt stat" | Select-String -Pattern 'child|router|leader|detached|disabled|Rloc|Link Quality|^[-rdn]+$|server|unit'
ssh -o BatchMode=yes $Pi "bash ~/meshtest/pi_run.sh $Name $ServerArgs; sudo ot-ctl neighbor table | grep -E '^\| +[RC]'; sudo ot-ctl child table | grep -E '^\| +[0-9]'"
Start-Sleep $Seconds
"=== $Name : Auswertung"
ssh -o BatchMode=yes $Pi "cd ~/meshtest; python3 mt_analyze.py $Name --json"
