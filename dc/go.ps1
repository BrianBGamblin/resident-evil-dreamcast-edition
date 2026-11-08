# go.ps1 - build, package the disc and run it in Flycast in one step.
#   & dc\go.ps1 -Secs 50 -Tag title -Shots 10,30 -Keys '15 START','21 A 0.4' [-DirCut]
# Call it with & from PowerShell (not powershell -File): -File turns "10,30" into the number 1030.
# -Keys is the disc's input script (src/platform/dreamcast/input.cpp): "<seconds> <button> [hold]".
#   It needs no keyboard focus on the emulator. No -Keys = no script on the disc.
# -DirCut puts the Director's Cut overlay on the disc.
# -Prof builds in the sampling profiler; read the result with dc\prof_report.ps1.
param([int]$Secs = 40, [string]$Tag = "run", [int[]]$Shots = @(), [string[]]$Keys = @(), [switch]$DirCut, [switch]$Prof, [switch]$KeepVmu, [switch]$NoMovies, [switch]$Release, [switch]$Interp, [switch]$SlowDrive, [switch]$CdLog, [string]$Movies = '', [switch]$Second, [switch]$NoBuild, [switch]$NoCard, [string]$ShotAfter = '', [double]$ShotAfterDelay = 17, [switch]$AlignCheck)
# -Second runs in the second emulator copy (tools\flycast_re1b) from its own disc (disc_out\re1b.cdi),
# so a test can run while a long sweep has the first. Do not start two disc builds at once: they
# share cd_root. -NoBuild skips the compile (the tree is already built).
$here = Split-Path -Parent $MyInvocation.MyCommand.Path
$discOut = Join-Path (Split-Path -Parent (Split-Path -Parent $here)) 'disc_out'
# -Release builds without the debug trace (for discs that will be burned).
# -SlowDrive and -CdLog may be combined (a timed load with every file open listed).
$bargs = @()
if ($AlignCheck) { $bargs += '-AlignCheck' }
if ($CdLog) { $bargs += '-CdLog' }
if ($SlowDrive) { $bargs += '-SlowDrive' }
if ($Release) { $bargs += '-Release' }
if ($Prof) { $bargs += '-Prof' }
# These are build flags: -NoBuild runs the tree as it was last built through here, so it must
# have been built with the same ones (10/18: three -SlowDrive -NoBuild runs had no slow drive).
$flagFile = "$here\..\build\dc\go_flags.txt"
if ($NoBuild) {
    $built = if (Test-Path $flagFile) { (Get-Content $flagFile -Raw).Trim() } else { '?' }
    if ($built -ne ($bargs -join ' ')) { "-NoBuild: the tree was built with '$built', this run asks for '$($bargs -join ' ')'"; exit 1 }
    $global:LASTEXITCODE = 0
}
else {
    # 11/07: drive A lost build.ps1's file record (bad sector; Windows can neither read nor rename it).
    # Until the disk is replaced, the copy git restores beside it (build.restored.ps1, not tracked) runs.
    $buildScript = if (Test-Path "$here\build.ps1") { "$here\build.ps1" } else { "$here\build.restored.ps1" }
    powershell -NoProfile -ExecutionPolicy Bypass -File $buildScript @bargs
    if ($LASTEXITCODE -eq 0) { Set-Content $flagFile ($bargs -join ' ') -Encoding ascii }
}
if ($LASTEXITCODE -ne 0) {
    Get-Content "$here\..\build\dc\build.log" | Where-Object { $_ -match ': (fatal )?error:|undefined reference|multiple definition' } |
        Select-Object -First 20 | ForEach-Object { $_.Substring(0, [Math]::Min(240, $_.Length)) }
    exit 1
}
New-Item -ItemType Directory -Force $discOut | Out-Null
if ($Keys.Count -gt 0) { Set-Content "$discOut\input.txt" $Keys -Encoding ascii }
elseif (Test-Path "$discOut\input.txt") { [IO.File]::Delete("$discOut\input.txt") }
if ($DirCut) { $env:DC = '1' } else { $env:DC = '' }
# -NoMovies leaves the movies off the disc: a smaller disc that reaches the title in about 10 seconds.
if ($NoMovies) { $env:NOMOVIES = '1' } else { $env:NOMOVIES = '' }
# -Movies <folder, relative to port\> puts another converted movie set on the disc (default ../movies_out).
$env:MOVIES = $Movies
$disc = if ($Second) { 're1b' } else { 're1' }
$env:DISCNAME = $disc
powershell -NoProfile -ExecutionPolicy Bypass -File "$here\dsdk.ps1" -Script "$here\make_disc.sh" -TimeoutSec 900
if ($LASTEXITCODE -ne 0) { Get-Content "$here\logs\make_disc.log.err" -Tail 10; exit 1 }
# -KeepVmu keeps the emulator's memory cards from the previous run (default: blank cards).
& "$here\run_dc.ps1" -Secs $Secs -Tag $Tag -Shots $Shots -KeepVmu:$KeepVmu -Interp:$Interp -NoCard:$NoCard -ShotAfter $ShotAfter -ShotAfterDelay $ShotAfterDelay -Ram32:$AlignCheck `
    -Disc "$discOut\$disc.cdi" -Emu $(if ($Second) { 'flycast_re1b' } else { 'flycast_re1' })
