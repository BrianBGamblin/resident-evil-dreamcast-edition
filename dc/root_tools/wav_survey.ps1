# wav_survey.ps1 - sizes and formats of the game's sound files (Sound\ and Voice\).
param([string]$Tree = 'A:\DC Projects\RE1-GODA\assets\USA')
foreach ($dir in 'Sound', 'Voice') {
    $rows = foreach ($f in Get-ChildItem "$Tree\$dir" -File) {
        $fmt = 'n/a'
        if ($f.Extension -ieq '.wav' -and $f.Length -ge 44) {
            $fs = [IO.File]::OpenRead($f.FullName); $b = New-Object byte[] 44; $null = $fs.Read($b, 0, 44); $fs.Close()
            $fmt = '{0}Hz {1}ch {2}bit tag{3}' -f [BitConverter]::ToInt32($b, 24), [BitConverter]::ToInt16($b, 22), [BitConverter]::ToInt16($b, 34), [BitConverter]::ToInt16($b, 20)
        }
        [pscustomobject]@{ Name = $f.Name; KB = [int]($f.Length / 1KB); Fmt = $fmt; Ext = $f.Extension.ToLower() }
    }
    "=== $dir : $($rows.Count) files, $([int](($rows | Measure-Object KB -Sum).Sum / 1024)) MB"
    $rows | Group-Object Ext | ForEach-Object { '  ext {0}: {1}' -f $_.Name, $_.Count }
    $rows | Group-Object Fmt | Sort-Object Count -Descending | ForEach-Object { '  {0,5} x {1}' -f $_.Count, $_.Name }
    foreach ($lim in 64, 128, 256, 512, 1024, 4096) { '  <= {0,5} KB: {1}' -f $lim, @($rows | Where-Object KB -le $lim).Count }
    '  largest:'
    $rows | Sort-Object KB -Descending | Select-Object -First 8 | ForEach-Object { '    {0,6} KB  {1}  {2}' -f $_.KB, $_.Name, $_.Fmt }
}
