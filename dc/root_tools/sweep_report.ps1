# sweep_report.ps1 - what a room sweep run found (a go.ps1 run whose -Keys hold "ROOM" lines).
#   & tools\sweep_report.ps1 -Tag sweep
# Prints the trouble in the log room by room, the lowest memory headroom seen, and writes contact
# sheets of the run's screenshots (runs\<tag>_sheet<N>.png, 30 pictures each, in time order).
param([string]$Tag = 'sweep')
$root = Split-Path -Parent (Split-Path -Parent $MyInvocation.MyCommand.Path)
$runs = "$root\runs"
$log = Get-Content "$runs\$Tag.stdout.log"
$room = '(before the sweep)'
$visited = 0; $minGrow = 1e9; $minVideo = 1e9; $boots = 0
$trouble = New-Object System.Collections.Generic.List[string]
$work = @{}; $retries = 0
foreach ($l in $log) {
    if ($l -match '^\[SWEEP\] (.+)$') { $room = $Matches[1]; $visited++; continue }
    if ($l -match 'KallistiOS v') { $boots++; if ($boots -gt 1) { $trouble.Add("${room}: THE CONSOLE RESTARTED") } }
    if ($l -notmatch '^\[assets\]' -and $l -match 'out of video memory|Unhandled|exception|assert|room change blocked|script room change: no stage|\[AUDIO\] no file|not a PCM WAV|too large|NULL command|FAILED TO LOAD|unfilled queue entry') {
        $msg = "${room}: " + $l.Substring(0, [Math]::Min(110, $l.Length))
        if (-not $trouble.Contains($msg)) { $trouble.Add($msg) }
    }
    # KOS's own message when a first try for texture memory fails; the renderer then releases
    # parked textures and tries again ("[PVR] out of video memory" is the real failure)
    if ($l -match 'out of PVR memory') { $retries++ }
    # the game's work a frame: keep each room's last reading (the first can hold the room before)
    if ($l -match '^\[WORK\] average (\d+) us a frame, worst (\d+)') { $work[$room] = @([int]$Matches[1], [int]$Matches[2]) }
    if ($l -match '^\[MEM\].* (\d+) KB left to grow; video memory (\d+) KB free') {
        if ([int]$Matches[1] -lt $minGrow) { $minGrow = [int]$Matches[1] }
        if ([int]$Matches[2] -lt $minVideo) { $minVideo = [int]$Matches[2] }
    }
}
"rooms asked for: $visited   console boots in the log: $boots"
"lowest heap left to grow: $minGrow KB   lowest video memory free: $minVideo KB"
"texture memory tries that needed parked textures released first: $([int]$retries)"
if ($work.Count -gt 0) {
    "heaviest rooms by the game's work a frame (emulator; a console is about twice as slow, 33 ms = 30 fps):"
    $work.GetEnumerator() | Sort-Object { $_.Value[0] } -Descending | Select-Object -First 12 |
        ForEach-Object { "  {0,-18} average {1,5:N1} ms   worst {2,5:N1} ms" -f $_.Key, ($_.Value[0] / 1000), ($_.Value[1] / 1000) }
}
$late = ($log | Where-Object { $_ -match '(\d+) late disc windows' } | Select-Object -Last 1)
if ($late) { "sound: " + ([regex]::Match($late, '\d+ late disc windows so far').Value) }
"trouble lines: $($trouble.Count)"
$trouble | Select-Object -First 60

$shots = Get-ChildItem "$runs\${Tag}_*.png" | Where-Object { $_.Name -match "^${Tag}_\d+\.png$" } |
    Sort-Object { [int]($_.BaseName -replace '^.*_', '') }
"screenshots: $($shots.Count)"
$sheet = 0
for ($i = 0; $i -lt $shots.Count; $i += 30) {
    $part = $shots[$i..([Math]::Min($i + 29, $shots.Count - 1))]
    $list = "$runs\${Tag}_list.txt"
    Set-Content $list ($part | ForEach-Object { "file '$($_.FullName -replace '\\', '/')'" }) -Encoding ascii
    $sheet++
    ffmpeg -v error -y -f concat -safe 0 -i $list -vf "scale=320:252,tile=6x5" -frames:v 1 "$runs\${Tag}_sheet$sheet.png"
    "sheet $sheet : $($part[0].BaseName) .. $($part[-1].BaseName)"
}
