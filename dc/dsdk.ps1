# dsdk.ps1 - run a shell script inside the DreamSDK shell (KOS environment loaded).
#   powershell -File dsdk.ps1 <script.sh> [log file] [timeout seconds]
# DreamSDK's bash hangs when started from Git Bash, so always launch it from PowerShell.
param([Parameter(Mandatory)][string]$Script, [string]$Log = "", [int]$TimeoutSec = 3600)
$root = Split-Path -Parent $MyInvocation.MyCommand.Path
if (-not $Log) { $Log = Join-Path $root ("logs\" + [IO.Path]::GetFileNameWithoutExtension($Script) + ".log") }
New-Item -ItemType Directory -Force (Split-Path -Parent $Log) | Out-Null
$env:MSYSTEM = 'MINGW64'; $env:CHERE_INVOKING = '1'
$unix = '/' + $Script.Substring(0,1).ToLower() + ($Script.Substring(2) -replace '\\','/')
$cmd = "export PATH=/usr/bin:/mingw64/bin:/opt/toolchains/dc/sh-elf/bin:`$PATH; source /opt/toolchains/dc/kos/environ.sh; sh '$unix'"
$p = Start-Process -FilePath "C:\DreamSDK\usr\bin\bash.exe" -ArgumentList '-c', "`"$cmd`"" -WorkingDirectory $root `
    -NoNewWindow -PassThru -RedirectStandardOutput $Log -RedirectStandardError "$Log.err"
$null = $p.Handle   # without this, ExitCode stays empty for a redirected process
if (-not $p.WaitForExit($TimeoutSec * 1000)) { Stop-Process -Id $p.Id -Force; "TIMED OUT after $TimeoutSec s"; exit 124 }
$p.WaitForExit()
"exit $($p.ExitCode)  log: $Log"
exit $p.ExitCode
