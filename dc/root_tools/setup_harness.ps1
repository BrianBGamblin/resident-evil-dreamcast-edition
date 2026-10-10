# setup_harness.ps1 - one-time: give this project its own Flycast copy, the DreamSDK shell
# wrapper and a run script (all adapted from the Diablo port).
$root = Split-Path -Parent (Split-Path -Parent $MyInvocation.MyCommand.Path)
$port = "$root\port"
$dia = 'A:\DC Projects\Diablo-Ultimate'

(Get-Content "$dia\dsdk.ps1") | Set-Content "$port\dc\dsdk.ps1" -Encoding ascii
Copy-Item "$port\config.ini.template" "$port\dc\config.ini" -Force

$fc = "$root\tools\flycast_re1"
if (-not (Test-Path "$fc\flycast_re1.exe")) {
    Copy-Item "$dia\tools\flycast_d" $fc -Recurse -Force
    Rename-Item "$fc\flycast_diablo.exe" 'flycast_re1.exe'
    foreach ($f in 'flycast.log', 'serial.log') {
        if (Test-Path "$fc\$f") { [IO.File]::Delete("$fc\$f") }
    }
}
$cfg = "$fc\emu.cfg"
(Get-Content $cfg) -replace 'SerialLogFile = .*', 'SerialLogFile = A:/DC Projects/RE1-GODA/tools/flycast_re1/serial.log' |
    Set-Content $cfg -Encoding ascii

$r = (Get-Content "$dia\run_dc.ps1") `
    -replace 'flycast_d"', 'flycast_re1"' `
    -replace 'flycast_diablo\.exe', 'flycast_re1.exe' `
    -replace '\$root\\disc\\diablo\.cdi', '$root\disc_out\re1.cdi' `
    -replace "Diablo's own Flycast", "this project's own Flycast"
$r = $r -replace '^\$root = Split-Path -Parent \$MyInvocation\.MyCommand\.Path$',
    '$root = Split-Path -Parent (Split-Path -Parent (Split-Path -Parent $MyInvocation.MyCommand.Path))'
$r | Set-Content "$port\dc\run_dc.ps1" -Encoding ascii

Get-ChildItem "$fc" | Select-Object Name, Length
Select-String -Path "$port\dc\run_dc.ps1" -Pattern '^\$root|^\$fc|Disc = "\$root|^\$out' | ForEach-Object { $_.Line }
