# Ein Messlauf: Knotenbefehle absetzen, Testdienst neu starten, warten, auswerten.
# Aufruf: phase.ps1 -Name B_x -Seconds 280 -Xiao "cmd1","cmd2" -Nano "cmd" [-ServerArgs "--drop 0.3"] [-Settle 15]
param([string]$Name, [int]$Seconds = 280, [string[]]$Xiao = @(), [string[]]$Nano = @(),
      [string]$ServerArgs = "", [int]$Settle = 15)
$py = 'C:\ncs\toolchains\5f5ef0cea0\opt\bin\python.exe'
$t = 'C:\nilm\distributed-nilm-sensor\tools\meshtest\sercmd.py'
$pi = 'pi@192.168.178.95'
if ($Nano.Count) { & $py $t COM10 @Nano | Out-Null }
if ($Xiao.Count) { & $py $t COM9 @Xiao | Out-Null }
Start-Sleep $Settle
"=== $Name : Zustand vor dem Lauf"
& $py $t COM9 "ot state" "ot mode" "ot parent" "mt stat" | Select-String -Pattern 'child|router|leader|detached|disabled|Rloc|Link Quality|^[-rdn]+$|server|unit'
ssh -o BatchMode=yes $pi "bash ~/meshtest/pi_run.sh $Name $ServerArgs; sudo ot-ctl neighbor table | grep -E '^\| +[RC]'; sudo ot-ctl child table | grep -E '^\| +[0-9]'"
Start-Sleep $Seconds
"=== $Name : Auswertung"
ssh -o BatchMode=yes $pi "cd ~/meshtest; python3 mt_analyze.py $Name --json"
