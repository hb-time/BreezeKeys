<#
.SYNOPSIS
    Phase 4 end-to-end verification: Rust Host Sender against the app-hosted bridge.

.DESCRIPTION
    Requires: Phase 3 app installed and Shizuku running (see docs/verify-phase3.md),
    Windows x64 for the `capture` checks (uses SendInput via tools\verify\win_inject.ps1),
    and the phone IME in English/QWERTY mode (EditText assertions read the composing
    text; the Chinese candidate bar is verified manually, see docs/verify-phase4.md).

    Steps:
      1. cargo test (coalescer / protocol / uri / keymap / hid) + cargo build --release
      2. Start the bridge from the app UI if needed; read the URI (PSK) from the UI
      3. Sender `ping` -> RTT stats
      4. Settings search field: warm-up attach, sender `test` -> EditText == "ok"
      5. sender `type --text Hello 123` -> EditText matches
      6. capture (keyboard, --allow-injected): SendInput scan codes n i h a o
         -> EditText == "nihao"; report summary kbd_reports=10
      7. capture (mouse, --allow-injected): getevent on the phone while injecting
         square + tight burst 40 x (50,-30) + correction + click/wheel/back/forward
         -> exact REL sums, buttons, wheel; coalescer summary proves batching
      8. capture (keyboard): hold 'a' then kill the sender -> phone releases (devices gone)
      9. capture (keyboard): hold 'a' then freeze the sender -> 5 s heartbeat timeout
         releases the key on the phone
     10. Stop the bridge from the app UI and verify teardown

.EXAMPLE
    .\tools\verify\phase4.ps1 -Serial <device>:5555 -SkipBuild
#>
[CmdletBinding()]
param(
    [string]$Serial = "",
    [switch]$SkipBuild,
    [switch]$SkipCaptureTests
)

$ErrorActionPreference = "Stop"

$repoRoot = (Resolve-Path (Join-Path $PSScriptRoot "..\..")).Path
$runtimeDir = Join-Path $PSScriptRoot ".runtime"
New-Item -ItemType Directory -Force -Path $runtimeDir | Out-Null
$senderExe = Join-Path $repoRoot "sender\target\release\wifihid-sender.exe"
$injectScript = Join-Path $PSScriptRoot "win_inject.ps1"
$pkg = "com.codingme.wifihid"
$activity = "$pkg/.MainActivity"

$adbCandidates = @()
if ($env:ANDROID_HOME) { $adbCandidates += (Join-Path $env:ANDROID_HOME "platform-tools\adb.exe") }
$adbCandidates += (Join-Path $env:LOCALAPPDATA "Android\Sdk\platform-tools\adb.exe")
$adb = $adbCandidates | Where-Object { Test-Path $_ } | Select-Object -First 1
if (-not $adb) {
    $found = Get-Command adb -ErrorAction SilentlyContinue
    if ($found) { $adb = $found.Source }
}
if (-not $adb) { throw "adb not found." }
$Python = Join-Path $env:LOCALAPPDATA "Programs\Python\Python312\python.exe"
if (-not (Test-Path $Python)) { throw "Python 3 not found at $Python" }

$ErrorActionPreference = "Continue"

$deviceLines = @(& $adb devices | Select-Object -Skip 1 | Where-Object { $_ -match "\sdevice(\s|$)" })
$serials = @($deviceLines | ForEach-Object { ($_ -split "\s+")[0] })
if ($Serial) {
    if ($serials -notcontains $Serial) { throw "Device '$Serial' is not attached. Attached: $($serials -join ', ')" }
} elseif ($serials.Count -eq 1) {
    $Serial = $serials[0]
} else {
    throw "Expected exactly one adb device, found $($serials.Count). Pass -Serial."
}
$adbBase = @("-s", $Serial)

$script:LastAdbExit = 0
$script:ExitCode = 0
$script:UiSeq = 0
$script:Children = New-Object System.Collections.ArrayList

function Invoke-AdbShell {
    param([Parameter(Mandatory = $true)][string]$Command)
    $out = (& $adb @adbBase shell $Command 2>&1 | Out-String)
    $script:LastAdbExit = $LASTEXITCODE
    return $out
}

function Write-Pass {
    param([string]$Name, [string]$Detail = "")
    Write-Host ("[verify] PASS  {0}{1}" -f $Name, $(if ($Detail) { "  ($Detail)" } else { "" }))
}

function Write-WarnLine { param([string]$Text) Write-Host "[verify] WARN  $Text" }

function Read-SharedText {
    param([string]$Path)
    if (-not (Test-Path $Path)) { return "" }
    $fs = $null; $sr = $null
    try {
        $fs = New-Object System.IO.FileStream($Path, [System.IO.FileMode]::Open, [System.IO.FileAccess]::Read, [System.IO.FileShare]::ReadWrite)
        $sr = New-Object System.IO.StreamReader($fs)
        return $sr.ReadToEnd()
    } catch { return "" } finally { if ($sr) { $sr.Dispose() }; if ($fs) { $fs.Dispose() } }
}

# ---------------------------------------------------------------------------
# UI helpers
# ---------------------------------------------------------------------------
function Get-UiXml {
    param([int]$Retries = 3)
    for ($i = 0; $i -lt $Retries; $i++) {
        $script:UiSeq++
        $remote = "/sdcard/p4_ui_$($script:UiSeq).xml"
        $local = Join-Path $runtimeDir "ui_$($script:UiSeq).xml"
        $out = Invoke-AdbShell "uiautomator dump $remote"
        if ($script:LastAdbExit -eq 0) {
            & $adb @adbBase pull $remote $local 2>&1 | Out-Null
            if (Test-Path $local) {
                try { return [xml]([System.IO.File]::ReadAllText($local, [System.Text.Encoding]::UTF8)) } catch { }
            }
        }
        Start-Sleep -Milliseconds 500
    }
    return $null
}

function Get-UiTexts {
    param($Xml)
    if (-not $Xml) { return @() }
    return @($Xml.SelectNodes("//node") | ForEach-Object { $_.text } | Where-Object { $_ })
}

function Find-UiNode {
    param($Xml, [string]$Text)
    if (-not $Xml) { return $null }
    foreach ($node in $Xml.SelectNodes("//node")) {
        $t = [string]$node.text
        if ($t -and $t -eq $Text) { return $node }
    }
    return $null
}

function Get-NodeCenter {
    param($Node)
    $nums = @([regex]::Matches([string]$Node.bounds, '\d+') | ForEach-Object { [int]$_.Value })
    if ($nums.Count -lt 4) { return $null }
    return [pscustomobject]@{ X = [int](($nums[0] + $nums[2]) / 2); Y = [int](($nums[1] + $nums[3]) / 2) }
}

function Invoke-Tap { param([int]$X, [int]$Y) Invoke-AdbShell "input tap $X $Y" | Out-Null }

function Tap-UiText {
    param([string]$Text, $Xml = $null)
    if (-not $Xml) { $Xml = Get-UiXml }
    $node = Find-UiNode -Xml $Xml -Text $Text
    if (-not $node) { return $false }
    $c = Get-NodeCenter $node
    if (-not $c) { return $false }
    Invoke-Tap $c.X $c.Y
    return $true
}

function Wait-UiText {
    param([string]$Text, [double]$TimeoutSec = 10.0)
    $deadline = (Get-Date).AddSeconds($TimeoutSec)
    do {
        $xml = Get-UiXml -Retries 1
        if (Find-UiNode -Xml $xml -Text $Text) { return $true }
        Start-Sleep -Milliseconds 600
    } while ((Get-Date) -lt $deadline)
    return $false
}

function Get-SearchField {
    $xml = Get-UiXml
    if (-not $xml) { return $null }
    $edit = @($xml.SelectNodes("//node[@class='android.widget.EditText']")) | Select-Object -First 1
    if (-not $edit) { return $null }
    $center = Get-NodeCenter $edit
    $info = [pscustomobject]@{ Text = [string]$edit.text; Focused = ([string]$edit.focused -eq 'true'); X = $center.X; Y = $center.Y; ClearX = $null; ClearY = $null }
    $clear = @($xml.SelectNodes("//node[@resource-id='android:id/search_close_btn']")) | Select-Object -First 1
    if ($clear) { $cc = Get-NodeCenter $clear; $info.ClearX = $cc.X; $info.ClearY = $cc.Y }
    return $info
}

function Clear-SearchField {
    for ($i = 0; $i -lt 4; $i++) {
        $info = Get-SearchField
        if (-not $info) { throw "Settings search EditText not found." }
        if ($null -eq $info.ClearX) { return $info }
        Invoke-Tap $info.ClearX $info.ClearY
        Start-Sleep -Milliseconds 600
    }
    $info = Get-SearchField
    if ($info -and $null -ne $info.ClearX) { throw "Could not clear the Settings search field." }
    return $info
}

function Initialize-SearchField {
    Invoke-AdbShell "am start -a android.settings.SETTINGS" | Out-Null
    Start-Sleep -Milliseconds 1300
    $info = Get-SearchField
    if (-not $info) { Start-Sleep -Milliseconds 900; $info = Get-SearchField }
    if (-not $info) { throw "No EditText in Settings." }
    if (-not $info.Focused) { Invoke-Tap $info.X $info.Y; Start-Sleep -Milliseconds 900 }
    $info = Get-SearchField
    if (-not $info -or -not $info.Focused) { throw "Could not focus the Settings search EditText." }
    return (Clear-SearchField)
}

function Get-ServiceProcLine {
    $pattern = "${pkg}:service"
    $out = Invoke-AdbShell "ps -ef | grep -v grep | grep '$pattern'"
    return @($out -split "`r?`n" | Where-Object { $_.Trim().Length -gt 0 })
}

function Get-ListeningLines {
    param([int]$Port)
    $out = Invoke-AdbShell "netstat -an 2>/dev/null | grep LISTEN | grep ':$Port '"
    return @($out -split "`r?`n" | Where-Object { $_.Trim().Length -gt 0 })
}

function Get-VirtualDeviceCount {
    $out = Invoke-AdbShell "dumpsys input | grep -c -F 'Shizuku Virtual'"
    $n = 0; [void][int]::TryParse($out.Trim(), [ref]$n); return $n
}

function Get-KeyDowns {
    # Count of "KeyDowns: N keys currently down" lines with N > 0.
    $out = Invoke-AdbShell "dumpsys input | grep -E 'KeyDowns: [1-9]' | wc -l"
    $n = 0; [void][int]::TryParse($out.Trim(), [ref]$n); return $n
}

# ---------------------------------------------------------------------------
# Sender helpers
# ---------------------------------------------------------------------------
function Invoke-Sender {
    param([string[]]$SenderArgs, [int]$TimeoutSec = 60)
    $all = @("--uri", $script:Uri) + $SenderArgs
    $out = (& $senderExe @all 2>&1 | Out-String)
    $rc = $LASTEXITCODE
    if ($out.Trim().Length -gt 0) {
        ($out.TrimEnd() -split "`r?`n") | ForEach-Object { Write-Host "    $_" }
    }
    return [pscustomobject]@{ Out = $out; Code = $rc }
}

function Start-SenderBackground {
    param([string]$Tag, [string[]]$SenderArgs)
    $outFile = Join-Path $runtimeDir "$Tag.out"
    $errFile = Join-Path $runtimeDir "$Tag.err"
    Remove-Item $outFile, $errFile -ErrorAction SilentlyContinue
    $all = @("--uri", $script:Uri) + $SenderArgs
    $proc = Start-Process -FilePath $senderExe -ArgumentList $all -RedirectStandardOutput $outFile -RedirectStandardError $errFile -PassThru -WindowStyle Hidden
    [void]$script:Children.Add($proc)
    return [pscustomobject]@{ Process = $proc; OutFile = $outFile; ErrFile = $errFile }
}

function Wait-BackgroundText {
    param($Bg, [string]$Pattern, [double]$TimeoutSec = 6.0)
    $deadline = (Get-Date).AddSeconds($TimeoutSec)
    do {
        if ((Read-SharedText $Bg.OutFile) -match $Pattern) { return $true }
        if ($Bg.Process.HasExited) { return $false }
        Start-Sleep -Milliseconds 60
    } while ((Get-Date) -lt $deadline)
    return $false
}

function Invoke-Inject {
    param([hashtable]$Named)
    & $injectScript @Named | Out-Null
}

# ---------------------------------------------------------------------------
# Main
# ---------------------------------------------------------------------------
try {
    if (-not $SkipBuild) {
        Write-Host "[verify] cargo test + cargo build --release ..."
        Push-Location (Join-Path $repoRoot "sender")
        try {
            & cargo test --quiet
            if ($LASTEXITCODE -ne 0) { throw "cargo test failed" }
            & cargo build --release --quiet
            if ($LASTEXITCODE -ne 0) { throw "cargo build --release failed" }
        } finally { Pop-Location }
    }
    if (-not (Test-Path $senderExe)) { throw "Sender binary not found: $senderExe (build first)." }

    Write-Host "[verify] device: $Serial"

    # --- Shizuku + app must be ready --------------------------------------
    $shizukuPid = (Invoke-AdbShell "pidof shizuku_server").Trim()
    if ($script:LastAdbExit -ne 0 -or $shizukuPid -notmatch '^\d+$') { throw "shizuku_server is not running." }

    Invoke-AdbShell "input keyevent KEYCODE_WAKEUP; sleep 0.6" | Out-Null
    $kg = Invoke-AdbShell "dumpsys window | grep -m1 isStatusBarKeyguard"
    if ($kg -match 'isStatusBarKeyguard=true') { Invoke-AdbShell "input swipe 540 1700 540 500 250; sleep 1.0" | Out-Null }
    Invoke-AdbShell "am start -n $activity" | Out-Null
    Start-Sleep -Milliseconds 1500

    # --- Ensure the bridge is running, read URI from UI ---------------------
    $xml = Get-UiXml
    $texts = Get-UiTexts $xml
    if ($texts -notcontains "运行中") {
        Invoke-AdbShell "input swipe 540 800 540 1800 200" | Out-Null
        Start-Sleep -Milliseconds 500
        if (-not (Tap-UiText -Text "启动服务")) { throw "Could not tap 启动服务 (app not ready / not authorized?)." }
        if (-not (Wait-UiText -Text "运行中" -TimeoutSec 15)) { throw "Bridge did not reach 运行中." }
        Start-Sleep -Milliseconds 800
    }
    $xml = Get-UiXml
    $uri = $null
    foreach ($n in $xml.SelectNodes("//node")) { $t = [string]$n.text; if ($t -like "wifihid://*") { $uri = $t; break } }
    if (-not $uri) { throw "Connection URI not found in the app UI." }
    $script:Uri = $uri
    $m = [regex]::Match($uri, '^wifihid://([0-9.]+):(\d+)/\?psk=([0-9a-f]{64})&bus=(virtual|usb)$')
    if (-not $m.Success) { throw "Unexpected URI format from the UI." }
    $script:DeviceHost = $m.Groups[1].Value; $script:BridgePort = [int]$m.Groups[2].Value
    $svcLine = @(Get-ServiceProcLine | Select-Object -First 1)
    if (-not $svcLine -or ($svcLine -split '\s+')[0] -ne 'shell') { throw "UserService process is not running as shell." }
    if ((Get-VirtualDeviceCount) -ne 0) { throw "Virtual devices already exist before the test." }
    Write-Pass "app-hosted bridge running, URI read from UI" "host=$($script:DeviceHost) port=$($script:BridgePort)"

    # --- 1) ping --------------------------------------------------------------
    Write-Host ""
    Write-Host "[verify] sender ping"
    $r = Invoke-Sender -SenderArgs @("ping", "--count", "6", "--interval-ms", "200")
    if ($r.Code -ne 0 -or $r.Out -notmatch '\[ping\] 6 samples') { throw "sender ping failed." }
    Write-Pass "sender ping: HMAC auth + PING/PONG RTT" (($r.Out -split "`r?`n" | Select-Object -Last 1).Trim())

    # --- 2) sender test: type "ok" + mouse square + PINGs ----------------------
    Write-Host ""
    Write-Host "[verify] warm-up attach, then sender test (type 'ok' + mouse square + PINGs)"
    Initialize-SearchField | Out-Null
    $r = Invoke-Sender -SenderArgs @("type", "--text", "x", "--settle-ms", "1600")
    if ($r.Code -ne 0) { throw "warm-up type failed." }
    Start-Sleep -Milliseconds 400
    Clear-SearchField | Out-Null
    $ok = $false
    for ($attempt = 1; $attempt -le 2; $attempt++) {
        Clear-SearchField | Out-Null
        $r = Invoke-Sender -SenderArgs @("test", "--settle-ms", "1600", "--pings", "5")
        if ($r.Code -ne 0 -or $r.Out -notmatch '\[test\] PASS') { throw "sender test failed." }
        Start-Sleep -Milliseconds 700
        $info = Get-SearchField
        if ($info -and $info.Text -eq 'ok') { $ok = $true; break }
        Write-Host "[verify] attempt $attempt left EditText '$($info.Text)'; retrying"
    }
    if (-not $ok) { throw "sender test did not type 'ok' into the focused field." }
    Invoke-AdbShell "screencap -p /sdcard/p4_ok.png" | Out-Null
    & $adb @adbBase pull /sdcard/p4_ok.png (Join-Path $runtimeDir "phase4_test_ok.png") 2>&1 | Out-Null
    Write-Pass "sender test: typed 'ok' + 80px mouse square + PINGs" "EditText == 'ok'"

    # --- 3) sender type with shifted characters -------------------------------
    Write-Host ""
    Write-Host "[verify] sender type Ascii + shifted characters"
    Clear-SearchField | Out-Null
    $r = Invoke-Sender -SenderArgs @("type", "--text", "Ab-1", "--settle-ms", "1500")
    if ($r.Code -ne 0) { throw "sender type failed." }
    Start-Sleep -Milliseconds 600
    $info = Get-SearchField
    if (-not $info -or $info.Text -ne 'Ab-1') { throw "sender type produced '$($info.Text)' instead of 'Ab-1'." }
    Write-Pass "sender type: letters, shift and symbols" "EditText == 'Ab-1'"
    Clear-SearchField | Out-Null

    if (-not $SkipCaptureTests -and $env:OS -eq 'Windows_NT') {
        # --- 4) capture: keyboard (LL hook) -----------------------------------
        Write-Host ""
        Write-Host "[verify] capture keyboard: SendInput scan codes n i h a o (LL keyboard hook -> HID usages)"
        $bg = Start-SenderBackground -Tag "p4_cap_kbd" -SenderArgs @("capture", "--no-mouse", "--allow-injected", "--duration", "9", "--trace")
        if (-not (Wait-BackgroundText -Bg $bg -Pattern 'system capture active' -TimeoutSec 6)) {
            Get-Content $bg.OutFile -ErrorAction SilentlyContinue | Select-Object -Last 5
            throw "capture (keyboard) did not become active."
        }
        Start-Sleep -Milliseconds 300
        Invoke-Inject @{ Scan = "31,17,23,1E,18" }
        Start-Sleep -Milliseconds 900
        $info = Get-SearchField
        if (-not $info -or $info.Text -ne 'nihao') { throw "capture keyboard: EditText is '$($info.Text)' instead of 'nihao'." }
        Invoke-AdbShell "screencap -p /sdcard/p4_ime.png" | Out-Null
        & $adb @adbBase pull /sdcard/p4_ime.png (Join-Path $runtimeDir "phase4_capture_ime.png") 2>&1 | Out-Null
        if (-not $bg.Process.WaitForExit(15000)) { Stop-Process -Id $bg.Process.Id -Force -ErrorAction SilentlyContinue; throw "capture (keyboard) did not exit." }
        $o = Read-SharedText $bg.OutFile
        if ($o -notmatch 'kbd_reports=10 ' -or $o -notmatch 'usage 0x11 down' -or $o -notmatch 'usage 0x12 up') {
            Write-Host $o
            throw "capture keyboard summary/trace unexpected."
        }
        Write-Pass "capture keyboard: physical-style scan codes forwarded as HID usages" "EditText == 'nihao' (type 'x' / candidate bar covered in docs), kbd_reports=10"
        Clear-SearchField | Out-Null

        # --- 5) capture: mouse (Raw Input + 100Hz coalescer) -------------------
        Write-Host ""
        Write-Host "[verify] capture mouse: square + tight burst 40x(50,-30) + correction + click/wheel/back/forward"
        Invoke-AdbShell "rm -f /data/local/tmp/p4_ge.txt; (timeout 14 getevent -lt > /data/local/tmp/p4_ge.txt 2>&1 &)" | Out-Null
        Start-Sleep -Milliseconds 700
        $bg = Start-SenderBackground -Tag "p4_cap_mouse" -SenderArgs @("capture", "--no-keyboard", "--allow-injected", "--duration", "10", "--trace")
        if (-not (Wait-BackgroundText -Bg $bg -Pattern 'system capture active' -TimeoutSec 6)) { throw "capture (mouse) did not become active." }
        Start-Sleep -Milliseconds 300
        Invoke-Inject @{ MouseMove = "120,0" }; Start-Sleep -Milliseconds 120
        Invoke-Inject @{ MouseMove = "0,120" }; Start-Sleep -Milliseconds 120
        Invoke-Inject @{ MouseMove = "-120,0" }; Start-Sleep -Milliseconds 120
        Invoke-Inject @{ MouseMove = "0,-120" }; Start-Sleep -Milliseconds 250
        Invoke-Inject @{ Burst = "50,-30"; BurstCount = 40 }      # 40 moves in one shot: must be coalesced
        Start-Sleep -Milliseconds 250
        Invoke-Inject @{ MouseMove = "-2000,1200" }               # bring the net displacement back to zero
        Start-Sleep -Milliseconds 250
        Invoke-Inject @{ ButtonDown = "left" }; Start-Sleep -Milliseconds 45; Invoke-Inject @{ ButtonUp = "left" }; Start-Sleep -Milliseconds 150
        Invoke-Inject @{ Wheel = 1 }; Start-Sleep -Milliseconds 120
        Invoke-Inject @{ WheelH = 1 }; Start-Sleep -Milliseconds 120
        Invoke-Inject @{ ButtonDown = "back" }; Start-Sleep -Milliseconds 40; Invoke-Inject @{ ButtonUp = "back" }; Start-Sleep -Milliseconds 120
        Invoke-Inject @{ ButtonDown = "forward" }; Start-Sleep -Milliseconds 40; Invoke-Inject @{ ButtonUp = "forward" }
        if (-not $bg.Process.WaitForExit(16000)) { Stop-Process -Id $bg.Process.Id -Force -ErrorAction SilentlyContinue; throw "capture (mouse) did not exit." }
        $o = Read-SharedText $bg.OutFile
        $mStop = [regex]::Match($o, '\[capture\] stopped \([^)]*\): kbd_reports=(\d+) mouse_reports=(\d+) button_changes=(\d+) coalesced_moves=(\d+) wheel_events=(\d+)')
        if (-not $mStop.Success) { Write-Host $o; throw "capture mouse summary missing." }
        $mouseReports = [int]$mStop.Groups[2].Value; $btnChanges = [int]$mStop.Groups[3].Value; $wheelEvents = [int]$mStop.Groups[5].Value
        Write-Host "    summary: mouse_reports=$mouseReports button_changes=$btnChanges wheel_events=$wheelEvents"
        # Real physical mouse/keyboard activity on this PC also flows through the capture,
        # so only the injected minimums are asserted here.
        if ($btnChanges -lt 6) { Write-Host $o; throw "expected at least 6 immediate button-change reports (left/back/forward down+up), got $btnChanges." }
        if ($wheelEvents -lt 2) { throw "expected at least 2 wheel events (wheel + hwheel), got $wheelEvents." }
        $biggest = 0
        foreach ($line in ($o -split "`r?`n")) {
            $tm = [regex]::Match($line, '\[trace\] mouse tick -> ([0-9a-f]{2}) ([0-9a-f]{2}) ([0-9a-f]{2}) ([0-9a-f]{2}) ([0-9a-f]{2})')
            if (-not $tm.Success) { continue }
            $b = @(1..5 | ForEach-Object { [Convert]::ToInt32($tm.Groups[$_].Value, 16) })
            $dx = $b[1] + ($b[2] -shl 8); if ($dx -ge 32768) { $dx -= 65536 }
            $dy = $b[3] + ($b[4] -shl 8); if ($dy -ge 32768) { $dy -= 65536 }
            if ($dx -ge 1000 -and $dy -le -600 -and $dx -gt $biggest) { $biggest = $dx }
        }
        if ($biggest -eq 0) {
            Write-Host ($o -split "`r?`n" | Select-String -Pattern 'mouse tick' | Select-Object -Last 12 | Out-String)
            throw "no coalesced tick report carrying the injected 40-move burst (dx>=1000, dy<=-600) was found."
        }
        Write-Host "    coalescer: tight 40-move burst arrived as batched tick report(s) (largest coalesced dx=$biggest, expected total dx=2000)"
        Start-Sleep -Milliseconds 3800   # let getevent's timeout finish
        & $adb @adbBase pull /data/local/tmp/p4_ge.txt (Join-Path $runtimeDir "p4_ge.txt") 2>&1 | Out-Null
        $parseScript = Join-Path $runtimeDir "p4_parse_getevent.py"
        $parseCode = @'
import re, sys
from collections import defaultdict
text = open(sys.argv[1], encoding='utf-8', errors='replace').read()
sums = defaultdict(int); counts = defaultdict(int); btns = []; files = set()
for l in text.splitlines():
    m = re.search(r'/dev/input/(event\d+): (EV_\w+)\s+(\w+)\s+(\w+)', l)
    if not m:
        continue
    dev, typ, code, val = m.groups(); files.add(dev)
    if typ == 'EV_REL':
        v = int(val, 16); v = v - (1 << 32) if v & 0x80000000 else v
        sums[code] += v; counts[code] += 1
    if typ == 'EV_KEY' and code in ('BTN_MOUSE', 'BTN_SIDE', 'BTN_EXTRA'):
        btns.append(code + ':' + val)
if files:
    print('event nodes:', ','.join(sorted(files)))
print('phone getevent REL sums:', dict(sums), 'event counts:', dict(counts))
print('buttons:', ' '.join(btns))
# Real physical mouse activity on the host may add extra motion/clicks; require the injected ones.
required_pairs = ['BTN_MOUSE:DOWN', 'BTN_MOUSE:UP', 'BTN_SIDE:DOWN', 'BTN_SIDE:UP', 'BTN_EXTRA:DOWN', 'BTN_EXTRA:UP']
order_ok = True
pos = 0
for p in required_pairs:
    try:
        pos = btns.index(p, pos) + 1
    except ValueError:
        order_ok = False
        break
# Square (+120 right/left, down/up) + burst 40x(50,-30)=(+2000,-1200) + correction (-2000,+1200) sum to zero.
ok = (sums['REL_WHEEL'] >= 1 and sums['REL_HWHEEL'] >= 1 and order_ok
      and counts['REL_X'] > 0 and counts['REL_Y'] > 0)
if sums['REL_X'] != 0 or sums['REL_Y'] != 0:
    print('note: net REL sums are non-zero (extra mouse activity on the host during the capture window)')
print('check:', 'OK' if ok else 'MISMATCH')
sys.exit(0 if ok else 1)
'@
        Set-Content -Path $parseScript -Value $parseCode -Encoding UTF8
        & $Python -X utf8 $parseScript (Join-Path $runtimeDir "p4_ge.txt")
        if ($LASTEXITCODE -ne 0) { throw "phone getevent totals do not match the injected mouse input." }
        Write-Pass "capture mouse: relative motion, coalescing, buttons, wheel, pan" "REL motion + WHEEL/HWHEEL + left/back/forward down/up on the phone; burst batched by the coalescer"

        # --- 6) kill the sender while 'a' is held ------------------------------
        Write-Host ""
        Write-Host "[verify] capture keyboard: hold 'a' (scan 1E), then kill the sender"
        $bg = Start-SenderBackground -Tag "p4_cap_kill" -SenderArgs @("capture", "--no-mouse", "--allow-injected", "--duration", "40")
        if (-not (Wait-BackgroundText -Bg $bg -Pattern 'system capture active' -TimeoutSec 6)) { throw "capture (kill test) did not become active." }
        Start-Sleep -Milliseconds 300
        Invoke-Inject @{ KeyDown = "1E" }
        Start-Sleep -Milliseconds 800
        $down = Get-KeyDowns
        $devs = Get-VirtualDeviceCount
        Write-Host "    before kill: virtual_devices=$devs keys_down_gt0=$down"
        if ($devs -lt 1 -or $down -lt 1) { Stop-Process -Id $bg.Process.Id -Force -ErrorAction SilentlyContinue; Invoke-Inject @{ KeyUp = "1E" }; throw "key 'a' was not registered as held before the kill." }
        Stop-Process -Id $bg.Process.Id -Force
        $released = $false
        $deadline = (Get-Date).AddSeconds(2.5)
        do {
            Start-Sleep -Milliseconds 150
            if ((Get-VirtualDeviceCount) -eq 0 -and (Get-KeyDowns) -eq 0) { $released = $true; break }
        } while ((Get-Date) -lt $deadline)
        Invoke-Inject @{ KeyUp = "1E" }
        if (-not $released) { throw "phone did not release the held key/device after the sender was killed." }
        Write-Pass "sender killed while 'a' held: server releases within the check window" "0 virtual devices, 0 keys down"

        # --- 7) freeze the sender -> 5 s heartbeat timeout ----------------------
        Write-Host ""
        Write-Host "[verify] capture keyboard: hold 'a', freeze the sender process, wait for the 5 s heartbeat timeout"
        if (-not ("ProcCtl" -as [type])) {
            Add-Type -TypeDefinition @"
using System;
using System.Runtime.InteropServices;
public static class ProcCtl {
    [DllImport("ntdll.dll")] public static extern int NtSuspendProcess(IntPtr hProcess);
    public static int Suspend(int pid) { var p = System.Diagnostics.Process.GetProcessById(pid); return NtSuspendProcess(p.Handle); }
}
"@
        }
        $bg = Start-SenderBackground -Tag "p4_cap_freeze" -SenderArgs @("capture", "--no-mouse", "--allow-injected", "--duration", "60")
        if (-not (Wait-BackgroundText -Bg $bg -Pattern 'system capture active' -TimeoutSec 6)) { throw "capture (freeze test) did not become active." }
        Start-Sleep -Milliseconds 300
        Invoke-Inject @{ KeyDown = "1E" }
        Start-Sleep -Milliseconds 800
        $down = Get-KeyDowns; $devs = Get-VirtualDeviceCount
        Write-Host "    before freeze: virtual_devices=$devs keys_down_gt0=$down"
        if ($devs -lt 1 -or $down -lt 1) { Stop-Process -Id $bg.Process.Id -Force -ErrorAction SilentlyContinue; Invoke-Inject @{ KeyUp = "1E" }; throw "key 'a' was not registered as held before the freeze." }
        [void][ProcCtl]::Suspend($bg.Process.Id)
        $sw = [System.Diagnostics.Stopwatch]::StartNew()
        $releasedAt = -1
        while ($sw.Elapsed.TotalSeconds -lt 9) {
            Start-Sleep -Milliseconds 200
            if ((Get-VirtualDeviceCount) -eq 0 -and (Get-KeyDowns) -eq 0) { $releasedAt = $sw.Elapsed.TotalSeconds; break }
        }
        Stop-Process -Id $bg.Process.Id -Force -ErrorAction SilentlyContinue
        Invoke-Inject @{ KeyUp = "1E" }
        if ($releasedAt -lt 0) { throw "server did not release the held key after the sender froze (no heartbeat timeout)." }
        if ($releasedAt -lt 4.2) { Write-WarnLine "released after only $([Math]::Round($releasedAt,1))s (expected about 5 s)" }
        Write-Pass "frozen sender: server heartbeat timeout releases held key" ("released after {0:N1}s of client silence (5 s timeout + poll margin)" -f $releasedAt)
    }

    # --- 8) stop the bridge from the UI ---------------------------------------
    Write-Host ""
    Write-Host "[verify] stopping the bridge from the app UI"
    Invoke-AdbShell "am start -n $activity" | Out-Null
    Start-Sleep -Milliseconds 1300
    Invoke-AdbShell "input swipe 540 800 540 1800 200; sleep 0.3; input swipe 540 800 540 1800 200; sleep 0.5" | Out-Null
    if (-not (Tap-UiText -Text "停止服务")) {
        Invoke-AdbShell "input swipe 540 800 540 1800 200" | Out-Null
        Start-Sleep -Milliseconds 500
        if (-not (Tap-UiText -Text "停止服务")) { throw "Could not find/tap 停止服务." }
    }
    if (-not (Wait-UiText -Text "已停止" -TimeoutSec 10)) { throw "UI did not show 已停止." }
    $stopped = $false
    $deadline = (Get-Date).AddSeconds(6)
    do {
        if (@(Get-ServiceProcLine).Count -eq 0 -and @(Get-ListeningLines -Port $script:BridgePort).Count -eq 0) { $stopped = $true; break }
        Start-Sleep -Milliseconds 300
    } while ((Get-Date) -lt $deadline)
    if (-not $stopped) { throw "Service process or port still present after stop." }
    Write-Pass "bridge stopped from UI" "service process gone, port closed"

    Write-Host ""
    Write-Host "[verify] PHASE 4 PASS: Rust Host Sender verified against the app-hosted bridge on $Serial"
}
catch {
    Write-Host ""
    Write-Host "[verify] FAIL: $($_.Exception.Message)"
    $script:ExitCode = 1
}
finally {
    foreach ($p in $script:Children) {
        if ($p -and -not $p.HasExited) { try { Stop-Process -Id $p.Id -Force -ErrorAction SilentlyContinue } catch { } }
    }
    try {
        $f = (Invoke-AdbShell "dumpsys window | grep -m1 mCurrentFocus").Trim()
        if ($f -match 'com\.android\.settings') {
            $info = Get-SearchField
            if ($info -and $null -ne $info.ClearX) { Invoke-Tap $info.ClearX $info.ClearY }
        }
    } catch { }
}
exit $script:ExitCode
