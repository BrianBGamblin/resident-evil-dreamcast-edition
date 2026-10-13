# run_sweep.ps1 - a room sweep: new game (Director's Cut disc, no movies), then jump to a list of
# rooms through the input script's ROOM lines, one screenshot per room. Read the result with
# tools\sweep_report.ps1 -Tag <tag>.
#   & tools\run_sweep.ps1 -Tag sweep2 -Stages 0,1,2,3,4
# -Stages are 0-based as the game numbers them (stage 0 = folder Stage1). Rooms 00-1C are asked
# for in each; the ones a stage does not have only log "room change blocked".
# -RoomsFile takes a list instead (lines "<anything> stage <n> room <hex>", as runs\<tag>_rooms.txt).
# -Step is the seconds given to each room: at 10 the screenshot lands in the door animation.
# The input script holds at most 160 rooms.
param([string]$Tag = 'sweep', [int[]]$Stages = @(), [string]$RoomsFile = '', [int]$Step = 20, [int]$First = 211, [switch]$Interp, [switch]$SlowDrive, [switch]$Jill, [switch]$Second, [switch]$NoBuild, [switch]$AlignCheck, [switch]$Fsaa, [string[]]$Extra = @())
# -Jill plays as Jill (RIGHT on the character cards, which are up from about 30 to 34 s).
# -Second / -NoBuild: go.ps1's (the second emulator, alongside another run).
$root = Split-Path -Parent (Split-Path -Parent $MyInvocation.MyCommand.Path)
$rooms = @()
if ($RoomsFile) {
    foreach ($l in Get-Content $RoomsFile) { if ($l -match 'stage (\d+) room ([0-9A-Fa-f]+)') { $rooms += ,@([int]$Matches[1], $Matches[2]) } }
} else {
    foreach ($s in $Stages) { 0..0x1C | ForEach-Object { $rooms += ,@($s, ('{0:X2}' -f $_)) } }
}
if ($rooms.Count -gt 160) { "too many rooms ($($rooms.Count)): the input script holds 160"; exit 1 }
# new game as Chris, then A every 5 s to talk through the opening scene in the hall
$keys = @('14 START 0.3') + (19, 24, 29, 34, 39, 44 | ForEach-Object { "$_ A 0.3" }) + ((0..29) | ForEach-Object { "$(50 + 5 * $_) A 0.1" })
# Jill: the cards are up and take input from about 31 s (a press while they slide in is lost),
# so no A between 24 and 36, RIGHT at 36, A at 40.
if ($Jill) { $keys = @('14 START 0.3', '19 A 0.3', '24 A 0.3', '36 RIGHT 0.3', '40 A 0.3') + ((0..30) | ForEach-Object { "$(45 + 5 * $_) A 0.1" }) }
$keys += $Extra    # more input script lines, e.g. '200 VMEAT 3000'
if ($Fsaa) { $keys += '0 FSAA' }   # SMOOTH EDGES on (MarniDX::Create looks for the word)
$shots = @(); $list = @(); $t = $First
foreach ($r in $rooms) {
    $keys += "$t ROOM $($r[0]) $($r[1])"
    $list += "$t = stage $($r[0]) room $($r[1])"
    $shots += $t + $Step - 3
    $t += $Step
}
Set-Content "$root\runs\${Tag}_rooms.txt" $list -Encoding ascii
"$($rooms.Count) rooms, $($t + 5) seconds"
& "$root\port\dc\go.ps1" -DirCut -NoMovies -Secs ($t + 5) -Tag $Tag -Shots $shots -ShotAfter '^\[SWEEP\] ' -ShotAfterDelay ($Step - 8) -Keys $keys -Interp:$Interp -SlowDrive:$SlowDrive -Second:$Second -NoBuild:$NoBuild -AlignCheck:$AlignCheck
