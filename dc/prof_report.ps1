# prof_report.ps1 - histograms of the sampling profiler's "P pc:pr:s1:s2... ..." lines.
#   & dc\prof_report.ps1 runs\x.stdout.log [-From 39 -To 76] [-Top 30]
# -From/-To pick a window by sample time: one P line is one second of the game thread
# (100 samples), counted from the first line.
# "on the stack" counts a function once per sample if it appears anywhere in the sample (pc,
# return address, or the code addresses found on the stack): roughly "time spent under it".
param([Parameter(Mandatory)][string]$Log, [int]$From = 0, [int]$To = 1000000, [int]$Top = 30)
$port = Split-Path -Parent (Split-Path -Parent $MyInvocation.MyCommand.Path)
$nm = & 'C:\DreamSDK\opt\toolchains\dc\sh-elf\bin\sh-elf-nm.exe' -n -C "$port\build\dc\re1.elf"
$addrs = New-Object System.Collections.Generic.List[uint32]
$names = New-Object System.Collections.Generic.List[string]
foreach ($l in $nm) {
    if ($l -match '^([0-9a-f]{8}) [tTwW] (.+)$') { $addrs.Add([Convert]::ToUInt32($Matches[1], 16)); $names.Add($Matches[2]) }
}
function NameOf([uint32]$a) {
    $i = $addrs.BinarySearch($a)
    if ($i -lt 0) { $i = (-bnot $i) - 1 }
    if ($i -lt 0) { return ('{0:x}' -f $a) }
    return $names[$i]
}
$byPc = @{}; $byAny = @{}; $n = 0; $sec = 0
foreach ($l in [IO.File]::ReadLines($Log)) {
    if (-not $l.StartsWith('P ')) { continue }
    if ($sec -ge $From -and $sec -lt $To) {
        foreach ($t in $l.Substring(2).Split(' ')) {
            $p = $t.Split(':'); if ($p.Count -lt 2) { continue }
            $seen = @{}
            for ($k = 0; $k -lt $p.Count; $k++) {
                try { $a = NameOf ([Convert]::ToUInt32($p[$k], 16)) } catch { continue }
                if ($k -eq 0) { $byPc[$a] = 1 + [int]$byPc[$a] }
                if (-not $seen[$a]) { $seen[$a] = $true; $byAny[$a] = 1 + [int]$byAny[$a] }
            }
            $n++
        }
    }
    $sec++
}
"$n samples ($sec seconds of P lines in the log)"
'--- by function (where the program counter was)'
$byPc.GetEnumerator() | Sort-Object Value -Descending | Select-Object -First $Top | ForEach-Object { '{0,6:P1} {1}' -f ($_.Value / [Math]::Max(1, $n)), $_.Key }
'--- on the stack'
$byAny.GetEnumerator() | Sort-Object Value -Descending | Select-Object -First $Top | ForEach-Object { '{0,6:P1} {1}' -f ($_.Value / [Math]::Max(1, $n)), $_.Key }
