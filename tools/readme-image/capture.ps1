# Take the screenshots for docs/images/overview.png: the send window and the settings
# (sendcheck) and the accept notification (toastcheck), in English.
# Run with Windows PowerShell 5.1, which has System.Drawing:
#   powershell -ExecutionPolicy Bypass -File tools/readme-image/capture.ps1 -Build pc/build -Out <dir>
# Then compose them with compose.py. sendcheck lists the files of its own folder, so it is
# copied into -Out next to two sample photos.
param(
    [Parameter(Mandatory)] [string] $Build,
    [Parameter(Mandatory)] [string] $Out
)
$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName System.Drawing, System.Windows.Forms
Add-Type -ReferencedAssemblies System.Drawing @'
using System; using System.Drawing; using System.Runtime.InteropServices;
public static class Shot {
  [DllImport("user32.dll")] static extern bool PrintWindow(IntPtr h, IntPtr dc, uint f);
  [DllImport("dwmapi.dll")] static extern int DwmGetWindowAttribute(IntPtr h, int a, out RECT r, int s);
  [DllImport("user32.dll")] static extern bool GetWindowRect(IntPtr h, out RECT r);
  [DllImport("user32.dll")] public static extern bool SetProcessDPIAware();
  public struct RECT { public int L, T, R, B; }
  // The window as Windows draws it, without the invisible resize border.
  public static void Window(IntPtr h, string path) {
    RECT w; GetWindowRect(h, out w);
    RECT f; DwmGetWindowAttribute(h, 9, out f, 16);   // DWMWA_EXTENDED_FRAME_BOUNDS
    var bmp = new Bitmap(w.R - w.L, w.B - w.T);
    using (var g = Graphics.FromImage(bmp)) { var dc = g.GetHdc(); PrintWindow(h, dc, 2); g.ReleaseHdc(dc); }
    bmp.Clone(new Rectangle(f.L - w.L, f.T - w.T, f.R - f.L, f.B - f.T), bmp.PixelFormat)
       .Save(path, System.Drawing.Imaging.ImageFormat.Png);
  }
}
'@
[Shot]::SetProcessDPIAware() | Out-Null
$env:C5AIRDROP_LANG = 'en'
New-Item -ItemType Directory -Force $Out | Out-Null
$Out = (Resolve-Path $Out).Path

# sendcheck with its DLLs and two sample photos as the files to send
foreach ($f in 'sendcheck.exe', 'libssl-3-x64.dll', 'libcrypto-3-x64.dll', 'z.dll') {
    Copy-Item (Join-Path $Build $f) $Out
}
fsutil file createnew "$Out\IMG_0412.HEIC" 2457600 | Out-Null
fsutil file createnew "$Out\IMG_0413.MOV" 48234496 | Out-Null

foreach ($state in 'readme', 'settings') {
    $p = Start-Process "$Out\sendcheck.exe" -ArgumentList $state -PassThru
    Start-Sleep 3
    $p.Refresh()
    if ($p.MainWindowHandle -eq 0) { Stop-Process $p -Force; throw "sendcheck ${state}: no window" }
    [Shot]::Window($p.MainWindowHandle, "$Out\$state.png")
    Stop-Process $p -Force
}

# The notification: the bottom right of the primary screen, where Windows shows it.
$p = Start-Process (Join-Path $Build 'toastcheck.exe') -ArgumentList ask -PassThru -WindowStyle Hidden
Start-Sleep 4
$b = [System.Windows.Forms.Screen]::PrimaryScreen.Bounds
$w = 1000; $h = 600
$bmp = New-Object System.Drawing.Bitmap $w, $h
[System.Drawing.Graphics]::FromImage($bmp).CopyFromScreen($b.Right - $w, $b.Bottom - $h, 0, 0, $bmp.Size)
$bmp.Save("$Out\screen.png", [System.Drawing.Imaging.ImageFormat]::Png)
Stop-Process $p -Force -ErrorAction SilentlyContinue
"Wrote readme.png, settings.png and screen.png to $Out"
