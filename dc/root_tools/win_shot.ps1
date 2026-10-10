# win_shot.ps1 - a picture of one window's own contents (PrintWindow): never the screen, never
# brings the window to the front.
#   powershell -File tools\win_shot.ps1 out.png [process name, default flycast_re1]
param([string]$out, [string]$name = 'flycast_re1')
Add-Type -AssemblyName System.Drawing
Add-Type @'
using System; using System.Runtime.InteropServices;
public class WinShot {
  [DllImport("user32.dll")] public static extern bool SetProcessDPIAware();
  [DllImport("user32.dll")] public static extern bool GetClientRect(IntPtr h, out RECT r);
  [DllImport("user32.dll")] public static extern bool PrintWindow(IntPtr h, IntPtr dc, uint flags);
  public struct RECT { public int L, T, R, B; }
}
'@
[WinShot]::SetProcessDPIAware() | Out-Null
$p = Get-Process $name -ErrorAction SilentlyContinue | Where-Object { $_.MainWindowHandle -ne 0 } | Select-Object -First 1
if (-not $p) { Write-Output "no $name window"; exit 1 }
$r = New-Object WinShot+RECT
[WinShot]::GetClientRect($p.MainWindowHandle, [ref]$r) | Out-Null
$b = New-Object System.Drawing.Bitmap ($r.R - $r.L), ($r.B - $r.T)
$g = [System.Drawing.Graphics]::FromImage($b)
$dc = $g.GetHdc()
[WinShot]::PrintWindow($p.MainWindowHandle, $dc, 3) | Out-Null
$g.ReleaseHdc($dc)
$b.Save($out)
Write-Output ('saved {0}x{1}' -f $b.Width, $b.Height)
