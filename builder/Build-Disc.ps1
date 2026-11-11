# Build-Disc.ps1 - make the Resident Evil: Dreamcast Edition disc image from your own copy of the game.
#
#   powershell -ExecutionPolicy Bypass -File builder\Build-Disc.ps1 -Game "C:\GOG Games\Resident Evil"
#       [-Ps1Disc "D:\rips\SLUS_00747.cue"]     your own PlayStation Director's Cut (Dual Shock ver.) disc image
#       [-HdPack "D:\RE_SHDP_1.1"]              your own download of the Resident Evil Seamless HD Project, unzipped
#       [-Upscales "D:\re1_upscales"]           Real-ESRGAN pictures for the rooms the pack has none of (optional)
#       [-NoMovies]                             leave the movies off (a quick first try)
#       [-From <step>]                          start again from a step: game, dc, extras, title, movies, sharp, compile, disc
#
# Nothing of the game is in this repository. Every step below works on your files, on your PC.
# The folders it makes sit beside the repository folder (assets, movies_*, hdwork, cd_root, disc_out),
# so clone the repository into an empty folder with a few GB free. A full build with every option
# takes a few hours, most of it the movies and the sharp pictures; without them, about ten minutes.
# See builder\README.md.
param(
    [Parameter(Mandatory)][string]$Game,
    [string]$Ps1Disc = '',
    [string]$HdPack = '',
    [string]$Upscales = '',
    [switch]$NoMovies,
    [string]$From = 'game'
)
$ErrorActionPreference = 'Stop'
$here = Split-Path -Parent $MyInvocation.MyCommand.Path
$repo = Split-Path -Parent $here
$work = Split-Path -Parent $repo
$sdk = 'C:\DreamSDK'
$steps = @('game', 'dc', 'extras', 'title', 'movies', 'sharp', 'compile', 'disc')
if ($steps -notcontains $From) { throw "-From must be one of: $($steps -join ', ')" }
$script:reached = $false
$dirCut = $Ps1Disc -ne ''
$sharp = $HdPack -ne ''

function Step([string]$name, [string]$what, [scriptblock]$body) {
    if ($name -eq $From) { $script:reached = $true }
    if (-not $script:reached) { Write-Host "-- $what (skipped: -From $From)"; return }
    Write-Host ""
    Write-Host "== $what"
    $sw = [Diagnostics.Stopwatch]::StartNew()
    & $body
    Write-Host ("   done in {0:n0} s" -f $sw.Elapsed.TotalSeconds)
}
function Py { & $script:python @args; if ($LASTEXITCODE -ne 0) { throw "python $($args[0]) failed (exit $LASTEXITCODE)" } }

# ---- what the build needs on this PC --------------------------------------------------------
Write-Host "== Checking this PC"
if (-not (Test-Path "$sdk\usr\bin\bash.exe")) { throw "DreamSDK is not at $sdk. Install it from https://dreamsdk.org (default folder)." }
$script:python = $null
foreach ($c in 'python', 'python3', 'py') {
    $cmd = Get-Command $c -ErrorAction SilentlyContinue
    if ($cmd) {
        & $cmd.Source -c "import numpy, PIL, scipy" 2>$null
        if ($LASTEXITCODE -eq 0) { $script:python = $cmd.Source; break }
    }
}
if (-not $script:python) { throw "Python 3 with numpy, Pillow and scipy is needed:  pip install numpy pillow scipy" }
if (-not $NoMovies) {
    $ff = Get-Command ffmpeg -ErrorAction SilentlyContinue
    if (-not $ff -and -not (Test-Path "$env:LOCALAPPDATA\Microsoft\WinGet\Links\ffmpeg.exe")) {
        throw "ffmpeg is needed for the movies:  winget install Gyan.FFmpeg   (or build with -NoMovies)"
    }
}
$usa = Join-Path $Game 'USA'
if (-not (Test-Path (Join-Path $usa 'Data'))) { throw "$Game has no USA\Data folder. -Game is the folder the game is installed in." }
if ($dirCut -and -not (Test-Path $Ps1Disc)) { throw "-Ps1Disc: $Ps1Disc not found" }
if ($sharp -and -not (Test-Path (Join-Path $HdPack 'hires'))) { throw "-HdPack: $HdPack has no hires folder. Unzip the Seamless HD Project pack and point at its folder." }
Write-Host "   DreamSDK, Python ($script:python)$(if (-not $NoMovies) { ', ffmpeg' }) found"
Write-Host "   building: the game$(if ($dirCut) { ' + Director''s Cut' })$(if ($sharp) { ' + SHARP PICTURES' })$(if ($NoMovies) { ', no movies' })"
$assets = Join-Path $work 'assets'

# ---- 1. a working copy of the game -----------------------------------------------------------
Step 'game' 'Copying the game to a working folder' {
    New-Item -ItemType Directory -Force "$assets\USA" | Out-Null
    robocopy $usa "$assets\USA" /E /NFL /NDL /NJH /NJS /NP /R:1 /W:1 | Out-Null
    if ($LASTEXITCODE -ge 8) { throw "copying $usa failed (robocopy $LASTEXITCODE)" }
    $global:LASTEXITCODE = 0
}

# ---- 2. the Director's Cut overlay, from the PlayStation disc -------------------------------
Step 'dc' "The Director's Cut content from your PlayStation disc" {
    if (-not $dirCut) { Write-Host "   no -Ps1Disc: the original game only"; return }
    $tool = Join-Path $work 'tools\bin\re1am_selftest.exe'
    if (-not (Test-Path $tool)) {
        Write-Host "   compiling the asset migrator (about a minute)"
        New-Item -ItemType Directory -Force (Split-Path -Parent $tool) | Out-Null
        $am = Join-Path $repo 'tools\asset_migrator'
        $srcs = @(Get-ChildItem "$am\src\core\*.cpp" | ForEach-Object { $_.FullName })
        $old = $env:PATH; $env:PATH = "$sdk\mingw64\bin;$env:PATH"
        $ErrorActionPreference = 'Continue'
        & "$sdk\mingw64\bin\g++.exe" -std=c++17 -O2 -w -static "-I$am\src" "-I$repo\src\third_party" "-I$repo\src\system" -o $tool "$am\tests\selftest.cpp" @srcs 2>&1 | Out-Null
        $ErrorActionPreference = 'Stop'; $env:PATH = $old
        if (-not (Test-Path $tool)) { throw "the asset migrator did not compile" }
    }
    $ErrorActionPreference = 'Continue'
    & $tool dc $Ps1Disc $assets USA 2>&1 | Set-Content (Join-Path $assets 'dc-build.log')
    $code = $LASTEXITCODE; $ErrorActionPreference = 'Stop'
    if ($code -ne 0 -or -not (Test-Path "$assets\DC\Data")) { throw "the Director's Cut content could not be made from $Ps1Disc (see $assets\dc-build.log). The disc must be the Dual Shock version, SLUS-00747, ripped as BIN/CUE." }
}

# ---- 3. this port's own additions ------------------------------------------------------------
Step 'extras' 'Cleaner footsteps, the ATMOSPHERE sounds, the Lost Brothers, subtitles' {
    $env:RE1_SOUND_ORIG = Join-Path $work 'sound_orig'
    Py (Join-Path $repo 'tools\sfx_declick.py') | Select-Object -Last 1 | ForEach-Object { Write-Host "   footsteps: $_" }
    Py (Join-Path $here 'install_extras.py') $assets | ForEach-Object { Write-Host "   $_" }
}

# ---- 4. the title picture --------------------------------------------------------------------
Step 'title' 'The Dreamcast Edition title picture' {
    Push-Location $repo
    try { Py 'dc\make_title.py' | Out-Null } finally { Pop-Location }
}

# ---- 5. the movies ---------------------------------------------------------------------------
$movies = ''
Step 'movies' 'Converting the movies (the long step)' {
    if ($NoMovies) { Write-Host "   -NoMovies: left off"; return }
    $out = Join-Path $work 'movies_out'
    if ($dirCut) {
        # the PlayStation disc's pictures, where they are the same footage in better shape
        $bin = (Get-Content $Ps1Disc | Where-Object { $_ -match '^\s*FILE\s+"(.+?)"' } | Select-Object -First 1) -replace '^\s*FILE\s+"(.+?)".*$', '$1'
        $bin = Join-Path (Split-Path -Parent $Ps1Disc) $bin
        $ps1 = Join-Path $work 'ps1movies'
        New-Item -ItemType Directory -Force $ps1 | Out-Null
        foreach ($m in 'DM1', 'DM4', 'DM6', 'DMB', 'DMC', 'DMD', 'DME', 'ED3', 'ED6', 'ED7', 'OJ') {
            if (-not (Test-Path "$ps1\$m.mp4")) { Py (Join-Path $repo 'tools\str_to_video.py') --bin $bin --format mp4 --filter $m --out $ps1 | Out-Null }
        }
        $out = Join-Path $work 'movies_clean\out'
        Py (Join-Path $repo 'dc\make_movies_clean.py') "$assets\USA\Movie" $out | Select-Object -Last 1 | ForEach-Object { Write-Host "   $_" }
    }
    else {
        Py (Join-Path $repo 'dc\make_movies.py') "$assets\USA\Movie" $out | Select-Object -Last 1 | ForEach-Object { Write-Host "   $_" }
    }
    if ($sharp) {
        # SHARP PICTURES leave no room for four copies of the credits' stereo music: those in mono
        $disc = Join-Path $work 'movies_disc'
        New-Item -ItemType Directory -Force $disc | Out-Null
        foreach ($f in Get-ChildItem "$out\*.avi") {
            if ($f.BaseName -match '^(staf|stfc|stfj|stfz)_r$') { Py (Join-Path $here 'gdv_mono.py') $f.FullName (Join-Path $disc $f.Name) }
            else { Copy-Item $f.FullName (Join-Path $disc $f.Name) -Force }
        }
        $out = $disc
    }
    $script:movies = '../' + (Split-Path -Leaf (Split-Path -Parent $out)) + '/' + (Split-Path -Leaf $out)
    if ((Split-Path -Parent $out) -eq $work) { $script:movies = '../' + (Split-Path -Leaf $out) }
}
if (-not $NoMovies -and $script:movies -eq '') {       # the step was skipped by -From: the folder a full run would have used
    if ($sharp) { $script:movies = '../movies_disc' } elseif ($dirCut) { $script:movies = '../movies_clean/out' } else { $script:movies = '../movies_out' }
}

# ---- 6. SHARP PICTURES -----------------------------------------------------------------------
$hd = Join-Path $work 'hdwork\out'
Step 'sharp' 'SHARP PICTURES from the Seamless HD Project pack (about an hour)' {
    if (-not $sharp) { Write-Host "   no -HdPack: the game's own pictures"; return }
    $ups = $Upscales
    if ($ups -eq '') { $ups = Join-Path $work 'hdwork\gap_x4'; New-Item -ItemType Directory -Force $ups | Out-Null }
    $j = [Math]::Max(1, [Environment]::ProcessorCount - 1)
    Push-Location $repo
    try {
        Py 'tools\hdart\make_hd_art.py' $assets $HdPack $ups $hd -j $j | Select-Object -Last 2 | ForEach-Object { Write-Host "   $_" }
        Py 'tools\hdart\make_hd_skins.py' $assets $HdPack $hd -j $j | Select-Object -Last 1 | ForEach-Object { Write-Host "   $_" }
        Py 'tools\hdart\make_hd_files.py' $assets $HdPack $hd | Select-Object -Last 1 | ForEach-Object { Write-Host "   $_" }
    }
    finally { Pop-Location }
}

# ---- 7. the program --------------------------------------------------------------------------
Step 'compile' 'Compiling the game for the Dreamcast (about five minutes)' {
    & powershell -NoProfile -ExecutionPolicy Bypass -File (Join-Path $repo 'dc\build.ps1') -Release | Select-Object -Last 1 | ForEach-Object { Write-Host "   $_" }
    if ($LASTEXITCODE -ne 0) { throw "the compile failed: see $repo\build\dc\build.log" }
}

# ---- 8. the disc image -----------------------------------------------------------------------
Step 'disc' 'Putting the disc image together' {
    New-Item -ItemType Directory -Force (Join-Path $work 'disc_out') | Out-Null
    $in = Join-Path $work 'disc_out\input.txt'
    if (Test-Path $in) { Remove-Item $in -Confirm:$false }       # a test script must never reach a real disc
    # the game tree is copied afresh: a build made here before with other options leaves its own
    # title picture and extras in the old copy (seen in testing: a title from an earlier build)
    $stamp = Join-Path $work 'cd_root\.usa.stamp'
    if (Test-Path $stamp) { Remove-Item $stamp -Confirm:$false }
    if ($dirCut) { $env:DC = '1' } else { $env:DC = '' }
    if ($NoMovies) { $env:NOMOVIES = '1'; $env:MOVIES = '' } else { $env:NOMOVIES = ''; $env:MOVIES = $script:movies }
    if ($sharp) { $env:NOHD = ''; $env:HDART = '../hdwork/out/HD' } else { $env:NOHD = '1' }
    $env:DISCNAME = 're1'
    & powershell -NoProfile -ExecutionPolicy Bypass -File (Join-Path $repo 'dc\dsdk.ps1') -Script (Join-Path $repo 'dc\make_disc.sh') -TimeoutSec 1800 | Out-Null
    if ($LASTEXITCODE -ne 0) { Get-Content (Join-Path $repo 'dc\logs\make_disc.log.err') -Tail 10; throw "packaging failed" }
    Get-Content (Join-Path $repo 'dc\logs\make_disc.log') | Where-Object { $_ -match 'DISC SECTORS' } | ForEach-Object { Write-Host "   $_" }
}

$cdi = Join-Path $work 'disc_out\re1.cdi'
Write-Host ""
if (Test-Path $cdi) {
    Write-Host "Your disc image:  $cdi  ($([Math]::Round((Get-Item $cdi).Length / 1MB)) MB)"
    Write-Host "Burn it to a CD-R with a program that writes .cdi images (ImgBurn with the padus plug-in,"
    Write-Host "DiscJuggler, or BootDreams), or copy it to an optical drive emulator's card. See builder\README.md."
}
else { Write-Host "No disc image was made." }
