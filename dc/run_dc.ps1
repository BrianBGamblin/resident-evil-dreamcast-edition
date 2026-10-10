# run_dc.ps1 - boot the disc in this project's own Flycast for N seconds, save the serial log and
# screenshots. Only ever touches the process it started (other Flycasts belong to other projects).
#   powershell -File run_dc.ps1 -Secs 60 -Tag boot [-Shots 20,40,60] [-Disc path.cdi] [-KeepVmu]
# Each run starts with blank memory cards unless -KeepVmu is given (saves change the menu path).
# -Pad presses buttons of the emulated controller through Flycast's keyboard mapping, so the
# input takes the real route (controller -> driver -> game), unlike the disc's input script:
#   -Pad "70:L","72.5:A:300"   = at 70 s tap the left trigger, at 72.5 s hold A for 300 ms
# Names: A B X Y START UP DOWN LEFT RIGHT L R. Flycast's window must not be minimised.
# -Cable picks the video cable the console sees: 0 VGA (default), 2 RGB, 3 composite. The TV cables
# give an interlaced 480i picture, which is a different path in the page flip (dc_video.cpp).
param([int]$Secs = 60, [string]$Tag = "run", [double[]]$Shots = @(), [string]$Disc = "", [switch]$KeepVmu, [int]$Cable = 0, [switch]$Ram32, [string[]]$Pad = @(), [switch]$JumpPack, [int]$Pads = 1, [switch]$Interp, [switch]$NoCard, [string]$Emu = 'flycast_re1', [switch]$Framebuffer, [string]$ShotAfter = '', [double]$ShotAfterDelay = 17)
# -ShotAfter <regex>: the screenshots are not taken at the -Shots times but -ShotAfterDelay seconds
# after each line of the game's log that matches (the n-th match gets the n-th -Shots name). The
# game's clock falls behind the wall clock when the PC is busy with other emulators, and a sweep's
# pictures then land in the door before the room; this ties them to what the game has done. The run
# ends when every picture is taken, or after twice -Secs.
$root = Split-Path -Parent (Split-Path -Parent (Split-Path -Parent $MyInvocation.MyCommand.Path))
$fc = "$root\tools\$Emu"   # -Emu flycast_re1b = the second copy, for a run alongside another
if (-not $Disc) { $Disc = "$root\disc_out\re1.cdi" }
$out = "$root\runs"; New-Item -ItemType Directory -Force $out | Out-Null
if (-not $Shots) { $Shots = @($Secs) }
Add-Type -AssemblyName System.Drawing
Add-Type @'
using System; using System.Runtime.InteropServices;
public class DShot {
  [DllImport("user32.dll")] public static extern bool SetProcessDPIAware();
  [DllImport("user32.dll")] public static extern bool GetClientRect(IntPtr h, out RECT r);
  [DllImport("user32.dll")] public static extern bool PrintWindow(IntPtr h, IntPtr dc, uint flags);
  [DllImport("user32.dll")] public static extern bool PostMessage(IntPtr h, uint msg, IntPtr w, IntPtr l);
  [DllImport("user32.dll")] public static extern uint MapVirtualKey(uint code, uint type);
  public struct RECT { public int L, T, R, B; }
}
'@
[DShot]::SetProcessDPIAware() | Out-Null
function Shot($proc, $path) {
    $proc.Refresh(); $h = $proc.MainWindowHandle
    if ($h -eq 0) { "no window for shot"; return }
    $r = New-Object DShot+RECT
    [DShot]::GetClientRect($h, [ref]$r) | Out-Null
    $b = New-Object System.Drawing.Bitmap ($r.R - $r.L), ($r.B - $r.T)
    $g = [System.Drawing.Graphics]::FromImage($b); $dc = $g.GetHdc()
    [DShot]::PrintWindow($h, $dc, 3) | Out-Null
    $g.ReleaseHdc($dc); $b.Save($path); $g.Dispose(); $b.Dispose()
}
$cfg = [IO.File]::ReadAllText("$fc\emu.cfg")
# -Interp runs the SH4 interpreter instead of the dynarec: slower, but it faults on misaligned
# memory accesses the way a real console does (the dynarec forgives them). Do this before a burn.
$dyn = if ($Interp) { "no" } else { "yes" }
if ($cfg -match "Dynarec\.Enabled = \w+") { $cfg = $cfg -replace "Dynarec\.Enabled = \w+", "Dynarec.Enabled = $dyn" } else { $cfg = $cfg -replace "\[config\]", "[config]`r`nDynarec.Enabled = $dyn" }
# -Ram32 emulates a console with the 32 MB RAM modification. Only for diagnostic builds that are
# too big for 16 MB (go.ps1 -AlignCheck); never for memory or speed measurements.
$ram = if ($Ram32) { "yes" } else { "no" }
$cfg = $cfg -replace "Dreamcast\.RamMod32MB = \w+", "Dreamcast.RamMod32MB = $ram"
# -JumpPack puts a vibration pack in the second slot of controller A instead of the second memory
# card (the game saves to the first), to exercise the rumble code.
# -Framebuffer makes the emulator show the picture the way a television gets it: read back from
# video memory through the display registers (size, line step, interlace). Without it Flycast
# shows what was drawn and never looks at them, which is how a wrong FB_SIZE value that scrambles
# every TV-cable picture on a console looked perfect here. Use it with -Cable 2 or 3 whenever the
# video registers are touched.
$emuFb = if ($Framebuffer) { "yes" } else { "no" }
$cfg = $cfg -replace "rend\.EmulateFramebuffer = \w+", "rend.EmulateFramebuffer = $emuFb"
$slot2 = if ($JumpPack) { 3 } else { 1 }
# -NoCard leaves both slots of controller A empty: no memory card and no screen on it.
$slot1 = 1; if ($NoCard) { $slot1 = 10; $slot2 = 10 }
$cfg = $cfg -replace "(?m)^device1\.1 = \d+", "device1.1 = $slot1"
$cfg = $cfg -replace "(?m)^device1\.2 = \d+", "device1.2 = $slot2"
# -Pads 2 or 3 plugs controllers into ports B and C as well (local co-op). Port B otherwise
# holds the keyboard, as before.
$portB = if ($Pads -ge 2) { 0 } else { 5 }; $portC = if ($Pads -ge 3) { 0 } else { 10 }
$cfg = ($cfg -replace "(?m)^device2 = \d+", "device2 = $portB") -replace "(?m)^device3 = \d+", "device3 = $portC"
[IO.File]::WriteAllText("$fc\emu.cfg", ($cfg -replace "Dreamcast\.Cable = \d+", "Dreamcast.Cable = $Cable"))
Remove-Item "$fc\serial.log" -ErrorAction SilentlyContinue
if (-not $KeepVmu) { Remove-Item "$fc\data\*vmu_save_*.bin" -ErrorAction SilentlyContinue }
$p = Start-Process "$fc\flycast_re1.exe" -ArgumentList "`"$Disc`"" -WorkingDirectory $fc -PassThru `
    -RedirectStandardOutput "$out\$Tag.stdout.log" -RedirectStandardError "$out\$Tag.stderr.log"
$t0 = Get-Date
# Flycast's default keyboard mapping for controller A
$padKeys = @{ A = 0x58; B = 0x43; X = 0x53; Y = 0x44; START = 0x0D; UP = 0x26; DOWN = 0x28; LEFT = 0x25; RIGHT = 0x27; L = 0x46; R = 0x56 }
function PadKey($proc, [int]$vk, [bool]$down) {
    $proc.Refresh(); $h = $proc.MainWindowHandle
    $scan = [DShot]::MapVirtualKey([uint32]$vk, 0)
    $l = 1 -bor ($scan -shl 16)
    if (-not $down) { $l = $l -bor 0xC0000000 }
    $msg = 0x0100; if (-not $down) { $msg = 0x0101 }
    [DShot]::PostMessage($h, [uint32]$msg, [IntPtr]$vk, [IntPtr]([int64]$l)) | Out-Null
}
$events = @()
if (-not $ShotAfter) { foreach ($s in $Shots) { $events += [pscustomobject]@{ t = [double]$s; kind = 'shot'; vk = 0; name = "$s" } } }
foreach ($e in $Pad) {
    $f = $e -split ':'
    $hold = 150; if ($f.Count -gt 2) { $hold = [int]$f[2] }
    $vk = $padKeys[$f[1].ToUpper()]
    $events += [pscustomobject]@{ t = [double]$f[0]; kind = 'down'; vk = $vk; name = $f[1] }
    $events += [pscustomobject]@{ t = [double]$f[0] + $hold / 1000.0; kind = 'up'; vk = $vk; name = $f[1] }
}
foreach ($e in ($events | Sort-Object t)) {
    $wait = $e.t - ((Get-Date) - $t0).TotalSeconds
    if ($wait -gt 0) { Start-Sleep -Milliseconds ([int]($wait * 1000)) }
    if ($p.HasExited) { "flycast exited early (code $($p.ExitCode))"; break }
    if ($e.kind -eq 'shot') { Shot $p "$out\$Tag`_$($e.name).png" }
    else { PadKey $p $e.vk ($e.kind -eq 'down') }
}
if ($ShotAfter) {
    $logPath = "$out\$Tag.stdout.log"; $pos = 0L; $tail = ''; $seen = 0; $taken = 0; $due = New-Object System.Collections.ArrayList
    while (-not $p.HasExited -and $taken -lt $Shots.Count -and ((Get-Date) - $t0).TotalSeconds -lt 2 * $Secs) {
        Start-Sleep -Milliseconds 250
        try {
            $fs = New-Object IO.FileStream($logPath, [IO.FileMode]::Open, [IO.FileAccess]::Read, [IO.FileShare]::ReadWrite)
            if ($fs.Length -gt $pos) {
                $buf = New-Object byte[] ($fs.Length - $pos); $fs.Position = $pos; [void]$fs.Read($buf, 0, $buf.Length); $pos = $fs.Length
                $tail += [Text.Encoding]::ASCII.GetString($buf)
            }
            $fs.Close()
        } catch { }
        $cut = $tail.LastIndexOf("`n")
        if ($cut -ge 0) {
            foreach ($line in $tail.Substring(0, $cut).Split("`n")) {
                if ($line -match $ShotAfter -and $seen -lt $Shots.Count) { $at = ((Get-Date) - $t0).TotalSeconds + $ShotAfterDelay; [void]$due.Add(@($at, $Shots[$seen])); $seen++ }
            }
            $tail = $tail.Substring($cut + 1)
        }
        while ($due.Count -gt 0 -and ((Get-Date) - $t0).TotalSeconds -ge $due[0][0]) {
            Shot $p "$out\$Tag`_$($due[0][1]).png"; $due.RemoveAt(0); $taken++
        }
    }
    Start-Sleep -Seconds 2
} else {
$wait = $Secs - ((Get-Date) - $t0).TotalSeconds
if ($wait -gt 0 -and -not $p.HasExited) { Start-Sleep -Milliseconds ([int]($wait * 1000)) }
}
if (-not $p.HasExited) { Stop-Process -Id $p.Id -Force }
if (Test-Path "$fc\serial.log") { Copy-Item "$fc\serial.log" "$out\$Tag.serial.log" -Force }
"done: $out\$Tag.*"
