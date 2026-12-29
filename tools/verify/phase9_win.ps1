param(
    [int]$Port = 37650,
    [string]$Name = "PC-Target",
    # Empty by default: a throwaway PSK is generated per run (never commit real keys).
    [string]$PskHex = "",
    [string]$TrayExe = "",
    [string]$CliExe = "",
    [string]$RuntimeDir = ""
)
# Phase 9 Windows desktop target verification.
#
# Part A (the deliverable): wifihid-target.exe — the double-click tray exe
#   * GUI subsystem (no console window)
#   * first run (no PSK arguments) auto-generates <state>\pc_target.psk and writes
#     <state>\wifihid-target.log; tray icon appears (Shell_NotifyIconGetRect)
#   * launching the exe a second time does NOT start a second server: the second
#     process exits 0 and opens the running instance's pairing QR window
#   * QR window capture (PrintWindow) -> ZXing decode == target URI == PSK file
#   * tray hook copy URI == clipboard; local CLI client authenticates with the
#     decoded URI and the log-driven tray status flips waiting -> connected
#     (ChaCha20, keyboard+mouse) -> waiting again
#   * quit via tray hook exits cleanly and removes the tray icon
#   * second launch reuses the saved PSK (same URI, no regeneration)
# Part B: wifihid-sender.exe serve still works (CLI mode with tray).
#
# Tray test hooks (same handlers as menu / double click / click):
#   WM_APP+3 (0x8003) = open QR, WM_APP+4 (0x8004) = copy URI, WM_APP+5 (0x8005) = quit.
$ErrorActionPreference = "Stop"
$repo = (Resolve-Path (Join-Path $PSScriptRoot "..\..")).Path
if (-not $TrayExe) { $TrayExe = Join-Path $repo "sender\target\release\wifihid-target.exe" }
if (-not $CliExe) { $CliExe = Join-Path $repo "sender\target\release\wifihid-sender.exe" }
if (-not $RuntimeDir) { $RuntimeDir = Join-Path $PSScriptRoot ".runtime" }
if (-not $PskHex) {
    $pskBytes = New-Object byte[] 32
    ([System.Security.Cryptography.RNGCryptoServiceProvider]::new()).GetBytes($pskBytes)
    $PskHex = ($pskBytes | ForEach-Object { $_.ToString("x2") }) -join ""
}
New-Item -ItemType Directory -Force -Path $RuntimeDir | Out-Null
foreach ($f in @($TrayExe, $CliExe)) {
    if (-not (Test-Path $f)) { Write-Output "FAIL exe not found: $f (run: cargo build --release in sender/)"; exit 1 }
}

Add-Type -AssemblyName System.Drawing
Add-Type -AssemblyName System.Windows.Forms
Add-Type @"
using System;
using System.Text;
using System.Runtime.InteropServices;
public static class W32 {
  [StructLayout(LayoutKind.Sequential)] public struct RECT { public int Left, Top, Right, Bottom; }
  [StructLayout(LayoutKind.Sequential)] public struct NOTIFYICONIDENTIFIER { public uint cbSize; public IntPtr hWnd; public uint uID; public Guid guidItem; }
  [DllImport("user32.dll", CharSet=CharSet.Unicode)] public static extern IntPtr FindWindow(string cls, string title);
  [DllImport("user32.dll", CharSet=CharSet.Unicode)] public static extern int GetWindowText(IntPtr h, StringBuilder sb, int max);
  [DllImport("user32.dll", CharSet=CharSet.Unicode)] public static extern int GetClassName(IntPtr h, StringBuilder sb, int max);
  [DllImport("shell32.dll")] public static extern int Shell_NotifyIconGetRect(ref NOTIFYICONIDENTIFIER id, out RECT rect);
  [DllImport("user32.dll")] public static extern bool PostMessage(IntPtr h, uint msg, IntPtr w, IntPtr l);
  [DllImport("user32.dll")] public static extern bool IsWindowVisible(IntPtr h);
  [DllImport("user32.dll")] public static extern bool GetWindowRect(IntPtr h, out RECT r);
  [DllImport("user32.dll")] public static extern bool PrintWindow(IntPtr h, IntPtr hdc, uint flags);
  [DllImport("user32.dll")] public static extern bool SetProcessDPIAware();
  public delegate bool EnumProc(IntPtr h, IntPtr l);
  [DllImport("user32.dll")] public static extern bool EnumWindows(EnumProc p, IntPtr l);
}
"@
[void][W32]::SetProcessDPIAware()

$script:pass = 0
$script:fail = 0
function Check([string]$name, [bool]$ok, [string]$detail) {
    if ($ok) { $script:pass++; Write-Output ("PASS {0} {1}" -f $name, $detail) }
    else { $script:fail++; Write-Output ("FAIL {0} {1}" -f $name, $detail) }
}
function Get-AppWindows {
    $list = New-Object System.Collections.ArrayList
    $cb = [W32+EnumProc]{
        param($h, $l)
        $cls = New-Object System.Text.StringBuilder 256
        [void][W32]::GetClassName($h, $cls, 256)
        if ($cls.ToString() -eq "WifiHidTargetWnd") {
            $t = New-Object System.Text.StringBuilder 512
            [void][W32]::GetWindowText($h, $t, 512)
            [void]$list.Add([pscustomobject]@{ Hwnd = $h; Title = $t.ToString(); Visible = [W32]::IsWindowVisible($h) })
        }
        return $true
    }
    [void][W32]::EnumWindows($cb, [IntPtr]::Zero)
    return $list
}
function Wait-Until([scriptblock]$cond, [int]$timeoutMs) {
    $sw = [Diagnostics.Stopwatch]::StartNew()
    while ($sw.ElapsedMilliseconds -lt $timeoutMs) {
        if (& $cond) { return $true }
        Start-Sleep -Milliseconds 100
    }
    return [bool](& $cond)
}
function Read-Log([string]$path) {
    if (-not (Test-Path $path)) { return "" }
    try { return (Get-Content $path -Raw -Encoding UTF8) } catch { return "" }
}
function Get-PeSubsystem([string]$path) {
    $b = [System.IO.File]::ReadAllBytes($path)
    $pe = [BitConverter]::ToInt32($b, 0x3c)
    if ([System.Text.Encoding]::ASCII.GetString($b, $pe, 4) -ne "PE`0`0") { return -1 }
    return [BitConverter]::ToUInt16($b, $pe + 24 + 68)
}
function Test-TrayIcon([IntPtr]$hwnd) {
    $id = New-Object W32+NOTIFYICONIDENTIFIER
    $id.cbSize = [uint32][Runtime.InteropServices.Marshal]::SizeOf([type][W32+NOTIFYICONIDENTIFIER])
    $id.hWnd = $hwnd
    $id.uID = 1
    $rect = New-Object W32+RECT
    $hr = [W32]::Shell_NotifyIconGetRect([ref]$id, [ref]$rect)
    return [pscustomobject]@{ Hr = $hr; Left = $rect.Left; Top = $rect.Top; Right = $rect.Right; Bottom = $rect.Bottom }
}
function Stop-Tray([IntPtr]$tray, [System.Diagnostics.Process]$proc) {
    [void][W32]::PostMessage($tray, 0x8005, [IntPtr]::Zero, [IntPtr]::Zero)
    $exited = $proc.WaitForExit(5000)
    if (-not $exited) { try { $proc.Kill() } catch {} }
    return $exited
}
# ZXing core jar (from the Android Gradle cache) + JDK 17 javac for QR decoding.
$jar = Get-ChildItem (Join-Path $env:USERPROFILE ".gradle\caches\modules-2\files-2.1\com.google.zxing\core") -Recurse -Filter "core-*.jar" -ErrorAction SilentlyContinue | Select-Object -First 1
$jdkCandidates = @()
if ($env:JAVA_HOME) { $jdkCandidates += $env:JAVA_HOME }
$jdkCandidates += (Join-Path $env:LOCALAPPDATA "Android\jdk17")
$jdkCandidates += (Join-Path $env:USERPROFILE ".jdks\jdk17")
$jdk = $jdkCandidates | Where-Object { $_ -and (Test-Path (Join-Path $_ "bin\javac.exe")) } | Select-Object -First 1
function Decode-QrPng([string]$png) {
    if (-not $jar -or -not $jdk) { return "" }
    $classes = Join-Path $RuntimeDir "qrdec"
    New-Item -ItemType Directory -Force -Path $classes | Out-Null
    & (Join-Path $jdk "bin\javac.exe") -cp $jar.FullName -d $classes (Join-Path $PSScriptRoot "DecodeQr.java") 2>&1 | Out-Null
    $out = & (Join-Path $jdk "bin\java.exe") -cp "$($jar.FullName);$classes" DecodeQr $png 2>&1 | Select-Object -First 1
    if ("$out" -match "QR_DECODE_OK .* text=(.*)$") { return $Matches[1] }
    return ""
}
function Save-QrShot([IntPtr]$hwnd, [string]$path) {
    $r = New-Object W32+RECT
    [void][W32]::GetWindowRect($hwnd, [ref]$r)
    $w = $r.Right - $r.Left; $h = $r.Bottom - $r.Top
    $bmp = New-Object System.Drawing.Bitmap $w, $h
    $g = [System.Drawing.Graphics]::FromImage($bmp)
    $hdc = $g.GetHdc()
    $pwOk = [W32]::PrintWindow($hwnd, $hdc, 2)
    $g.ReleaseHdc($hdc); $g.Dispose()
    $bmp.Save($path, [System.Drawing.Imaging.ImageFormat]::Png)
    $nonBlack = 0
    for ($py = 0; $py -lt $h; $py += 8) { for ($px = 0; $px -lt $w; $px += 8) { $c = $bmp.GetPixel($px, $py); if (($c.R + $c.G + $c.B) -gt 60) { $nonBlack++ } } }
    $bmp.Dispose()
    return [pscustomobject]@{ Ok = $pwOk; W = $w; H = $h; NonBlack = $nonBlack }
}

$trayTitle = "BreezeKeys Tray $Name"
$stateDir = Join-Path $RuntimeDir "p9_tray_state"
$log = Join-Path $stateDir "wifihid-target.log"
$pskFile = Join-Path $stateDir "pc_target.psk"
Remove-Item -Recurse -Force $stateDir -ErrorAction SilentlyContinue

Write-Output "== Part A: wifihid-target.exe (double-click tray exe) =="
$sub = Get-PeSubsystem $TrayExe
Check "TRAY_EXE_GUI_SUBSYSTEM" ($sub -eq 2) ("PE subsystem={0} (2=WINDOWS_GUI, no console window)" -f $sub)
$cliSub = Get-PeSubsystem $CliExe
Check "CLI_EXE_CONSOLE_SUBSYSTEM" ($cliSub -eq 3) ("PE subsystem={0} (3=WINDOWS_CUI)" -f $cliSub)

# --- first run: no PSK arguments, like double-clicking the exe ---
$proc = Start-Process -FilePath $TrayExe -ArgumentList @("--state-dir", $stateDir, "--name", $Name, "--port", "$Port") -WorkingDirectory $RuntimeDir -PassThru
try {
    $found = Wait-Until { [W32]::FindWindow("WifiHidTargetWnd", $trayTitle) -ne [IntPtr]::Zero } 8000
    $tray = [W32]::FindWindow("WifiHidTargetWnd", $trayTitle)
    Check "TRAY_WINDOW" ($found -and $tray -ne [IntPtr]::Zero) ("pid={0} hwnd=0x{1:X}" -f $proc.Id, $tray.ToInt64())

    $genOk = Wait-Until { (Test-Path $pskFile) -and ((Read-Log $log) -match "generated new 32-byte PSK") } 5000
    $psk = ""
    if (Test-Path $pskFile) { $psk = (Get-Content $pskFile -Raw).Trim() }
    Check "PSK_AUTO_GENERATED" ($genOk -and $psk -match '^[0-9a-f]{64}$') ("file=$pskFile len=$($psk.Length)")

    $ti = Test-TrayIcon $tray
    Check "TRAY_ICON_GETRECT" ($ti.Hr -eq 0 -and $ti.Right -gt $ti.Left -and $ti.Bottom -gt $ti.Top) ("hr=0x{0:X8} rect={1},{2},{3},{4}" -f $ti.Hr, $ti.Left, $ti.Top, $ti.Right, $ti.Bottom)

    $listening = Wait-Until { (Read-Log $log) -match "listening on 0\.0\.0\.0:$Port" } 6000
    $logText = Read-Log $log
    # The tray log carries endpoint + masked PSK only; rebuild the URI from the
    # PSK file and advertised host (the same value the tray/QR use).
    $endpointHost = ""
    if ($logText -match "endpoint (\d+\.\d+\.\d+\.\d+):$Port") { $endpointHost = $Matches[1] }
    if ($endpointHost -eq "" -or $endpointHost -eq "0.0.0.0") { $endpointHost = "127.0.0.1" }
    $expectedUri = "wifihid://${endpointHost}:$Port/?psk=$psk&bus=virtual&enc=1"
    Check "TARGET_LISTENING" ($listening -and $logText -match "tray ready") ("endpoint=$endpointHost`:$Port")
    Check "URI_MATCHES_PSK_FILE" ($endpointHost -match '^\d+\.\d+\.\d+\.\d+$' -and $psk -match '^[0-9a-f]{64}$' -and $logText -match "PSK " -and $logText -notmatch "psk=$psk") ("endpoint=$endpointHost psk_len=$($psk.Length)")

    # --- second launch = single instance: exits 0 and opens the existing QR window ---
    $beforeStarts = ([regex]::Matches((Read-Log $log), "wifihid-target start")).Count
    $p2 = Start-Process -FilePath $TrayExe -ArgumentList @("--state-dir", $stateDir, "--name", $Name, "--port", "$Port") -PassThru
    $secondExited = $p2.WaitForExit(4000)
    $secondCode = if ($secondExited) { $p2.ExitCode } else { -999 }
    $qrVisible = Wait-Until { @(Get-AppWindows | Where-Object { $_.Visible -and $_.Title -like "BreezeKeys 配对二维码*" }).Count -gt 0 } 4000
    $afterStarts = ([regex]::Matches((Read-Log $log), "wifihid-target start")).Count
    Check "SINGLE_INSTANCE_OPENS_QR" ($secondExited -and $secondCode -eq 0 -and $qrVisible -and $afterStarts -eq $beforeStarts) ("second pid={0} exited={1} code={2} qrVisible={3} start_log_entries={4}->{5}" -f $p2.Id, $secondExited, $secondCode, $qrVisible, $beforeStarts, $afterStarts)

    $qr = Get-AppWindows | Where-Object { $_.Visible } | Select-Object -First 1
    Check "QR_WINDOW_VISIBLE" ($null -ne $qr) ("title=" + $qr.Title)
    $shot = Join-Path $RuntimeDir "p9_win_qr_window.png"
    $cap = Save-QrShot $qr.Hwnd $shot
    Check "QR_WINDOW_CAPTURE" ($cap.Ok -and $cap.NonBlack -gt 100) ("png=$shot size=$($cap.W)x$($cap.H) nonblack_samples=$($cap.NonBlack)")
    $decoded = Decode-QrPng $shot
    Check "QR_DECODE_MATCHES_URI" ($decoded -ne "" -and $decoded -eq $expectedUri) ("decoded=$decoded")

    [void][W32]::PostMessage($tray, 0x8004, [IntPtr]::Zero, [IntPtr]::Zero)
    Start-Sleep -Milliseconds 500
    $clip = (Get-Clipboard -Raw)
    if ($clip) { $clip = $clip.Trim() }
    Check "CLIPBOARD_URI_MATCHES" ($clip -eq $expectedUri) "clipboard=$clip"

    # --- local CLI client authenticates with the decoded QR payload ---
    $holdOut = & $CliExe --uri $decoded hold --seconds 2 --config 3 --ping-ms 400 2>&1 | Out-String
    Start-Sleep -Milliseconds 400
    $connectedOk = Wait-Until { (Read-Log $log) -match "已连接 .*ChaCha20 加密 · 键盘\+鼠标" } 3000
    $updatedAfter = Wait-Until { (Read-Log $log) -match "session 192\.168\.2\.204:\d+ ended[\s\S]*?\[tray\] status:" } 3000
    Check "CLIENT_URI_AUTH" ($holdOut -match "authenticated \(HMAC-SHA256, 32-byte PSK" -and $holdOut -match "encrypted records") (($holdOut -split "`n" | Where-Object { $_ -match "authenticated|held" } | Select-Object -First 1))
    Check "TRAY_STATUS_CONNECTED" $connectedOk "log shows connected + ChaCha20 + keyboard+mouse"
    Check "TRAY_STATUS_AFTER_CLIENT_LEFT" $updatedAfter "tray published a new status after session end"

    $exited = Stop-Tray $tray $proc
    $logText = Read-Log $log
    Check "QUIT_CLEAN_EXIT" ($exited -and $logText -match "shutdown requested; stopping target") ("exited=$exited")
    $trayAfter = [W32]::FindWindow("WifiHidTargetWnd", $trayTitle)
    Check "TRAY_REMOVED" ($trayAfter -eq [IntPtr]::Zero) "tray window gone"
} finally {
    if (-not $proc.HasExited) { try { $proc.Kill() } catch {} }
}

# --- second run: saved PSK is reused (same URI, stable pairing) ---
$pskBefore = (Get-Content $pskFile -Raw).Trim()
$proc = Start-Process -FilePath $TrayExe -ArgumentList @("--state-dir", $stateDir, "--name", $Name, "--port", "$Port") -WorkingDirectory $RuntimeDir -PassThru
try {
    $tray = [IntPtr]::Zero
    $up = Wait-Until {
        $t = [W32]::FindWindow("WifiHidTargetWnd", $trayTitle)
        if ($t -ne [IntPtr]::Zero -and (Read-Log $log) -match "reusing saved PSK" -and (Read-Log $log) -match "listening on 0\.0\.0\.0:$Port") { $script:tray2 = $t; return $true }
        return $false
    } 7000
    $tray = $script:tray2
    $pskAfter = (Get-Content $pskFile -Raw).Trim()
    $logText = Read-Log $log
    $tail = ($logText -split "wifihid-target start")[-1]
    $tailHost = ""
    if ($tail -match "endpoint (\d+\.\d+\.\d+\.\d+):$Port") { $tailHost = $Matches[1] }
    if ($tailHost -eq "" -or $tailHost -eq "0.0.0.0") { $tailHost = "127.0.0.1" }
    $uriTail = "wifihid://${tailHost}:$Port/?psk=$pskAfter&bus=virtual&enc=1"
    Check "PSK_REUSED_SAME_URI" ($up -and $pskAfter -eq $pskBefore -and $uriTail -eq $expectedUri) ("reused psk={0} uri_matches_first_run={1}" -f ($pskAfter -eq $pskBefore), ($uriTail -eq $expectedUri))
    if ($tray -ne [IntPtr]::Zero) {
        $exited2 = Stop-Tray $tray $proc
        Check "SECOND_RUN_QUIT" $exited2 "exited=$exited2"
    }
} finally {
    if (-not $proc.HasExited) { try { $proc.Kill() } catch {} }
}

Write-Output "== Part B: wifihid-sender.exe serve (CLI mode keeps tray) =="
$cliLog = Join-Path $RuntimeDir "p9_win_cli_target.log"
$cliErr = Join-Path $RuntimeDir "p9_win_cli_target.err.log"
Remove-Item $cliLog, $cliErr -ErrorAction SilentlyContinue
$cli = Start-Process -FilePath $CliExe -ArgumentList @("--psk-hex", $PskHex, "serve", "--name", $Name, "--port", "$Port") -WorkingDirectory $RuntimeDir -RedirectStandardOutput $cliLog -RedirectStandardError $cliErr -PassThru -WindowStyle Hidden
try {
    $tray = [IntPtr]::Zero
    $ok = Wait-Until {
        $t = [W32]::FindWindow("WifiHidTargetWnd", $trayTitle)
        if ($t -ne [IntPtr]::Zero -and (Read-Log $cliLog) -match "listening on 0\.0\.0\.0:$Port") { $script:trayCli = $t; return $true }
        return $false
    } 7000
    $tray = $script:trayCli
    $ti = if ($tray -ne [IntPtr]::Zero) { Test-TrayIcon $tray } else { $null }
    Check "CLI_SERVE_TRAY_AND_LISTEN" ($ok -and $ti -and $ti.Hr -eq 0 -and (Read-Log $cliLog) -match "等待连接|已连接") ("tray hr=0x{0:X8}" -f $(if ($ti) { $ti.Hr } else { -1 }))
    if ($tray -ne [IntPtr]::Zero) {
        $exited3 = Stop-Tray $tray $cli
        Check "CLI_SERVE_QUIT" $exited3 "exited=$exited3"
    }
} finally {
    if (-not $cli.HasExited) { try { $cli.Kill() } catch {} }
}

Write-Output "== Part C: wifihid-target.exe --help (early-exit CLI contract) =="
$helpOut = Join-Path $RuntimeDir "p9_win_help.txt"
$helpErr = Join-Path $RuntimeDir "p9_win_help.err.log"
Remove-Item $helpOut, $helpErr -ErrorAction SilentlyContinue
$hp = Start-Process -FilePath $TrayExe -ArgumentList @("--help") -RedirectStandardOutput $helpOut -RedirectStandardError $helpErr -PassThru -Wait -WindowStyle Hidden
$helpText = if (Test-Path $helpOut) { (Get-Content $helpOut -Raw) } else { "" }
$helpOk = $hp.ExitCode -eq 0 -and $helpText -match "Usage: wifihid-target" -and $helpText -match "--state-dir"
Check "TRAY_EXE_HELP_EXITS_0" $helpOk ("exit={0} usage={1} state_dir_flag={2}" -f $hp.ExitCode, ($helpText -match "Usage: wifihid-target"), ($helpText -match "--state-dir"))
Remove-Item $helpOut, $helpErr -ErrorAction SilentlyContinue

Write-Output ("SUMMARY pass={0} fail={1}" -f $script:pass, $script:fail)
if ($script:fail -gt 0) { exit 1 }
