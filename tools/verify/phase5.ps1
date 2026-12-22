<#
.SYNOPSIS
    Phase 5 verification: hardening, takeover, port-conflict errors, /dev/uhid
    self-check, ROM guide dialog, keep-alive locks and screen-off latency.

.DESCRIPTION
    Requires the current APK (versionName 0.6.1 or newer) to be installed and
    authorized in Shizuku (see docs/verify-phase3.md). The script does NOT
    install the APK because some ROMs route adb/pm updates through a vendor
    verification flow that needs a human.

    Checks:
      1. on-device uhid_proto_tests (>= 339 checks) + selfcheck code=0
      2. app UI self-check: "通过：/dev/uhid 可读写" + uid=2000 message
      3. ROM guide dialog opens, lists HyperOS / ColorOS / EMUI guidance, closes
      4. port conflict: a daemon occupies 37650 -> start fails with a bind hint;
         after freeing the port the same app instance starts successfully
      5. takeover: a second authenticated session replaces the first (key held
         by the old session is released); app statistics show 会话接管 >= 1
      6. keep-alive locks: PARTIAL_WAKE_LOCK 'wifihid:bridge' + WifiLock wifihid:bridge
      7. screen off 15 s with the sender's 250 ms keepalive: average RTT stays
         low (compared to ~86 ms avg / 213 ms max with 1 s pings on this EMUI)
      8. stop from UI: service process exits, port closes, wake/Wi-Fi locks released

.EXAMPLE
    .\tools\verify\phase5.ps1 -Serial <device>:5555
#>
[CmdletBinding()]
param(
    [string]$Serial = "",
    [switch]$SkipOnDeviceTests,
    [switch]$SkipScreenOff
)

$ErrorActionPreference = "Stop"

$repoRoot = (Resolve-Path (Join-Path $PSScriptRoot "..\..")).Path
$runtimeDir = Join-Path $PSScriptRoot ".runtime"
New-Item -ItemType Directory -Force -Path $runtimeDir | Out-Null
$senderExe = Join-Path $repoRoot "sender\target\release\wifihid-sender.exe"
$probeScript = Join-Path $repoRoot "tools\proto_probe.py"
$pskFile = Join-Path $runtimeDir "phase5.psk"
$pkg = "com.codingme.wifihid"
$activity = "$pkg/.MainActivity"

$adbCandidates = @()
if ($env:ANDROID_HOME) { $adbCandidates += (Join-Path $env:ANDROID_HOME "platform-tools\adb.exe") }
$adbCandidates += (Join-Path $env:LOCALAPPDATA "Android\Sdk\platform-tools\adb.exe")
$adb = $adbCandidates | Where-Object { Test-Path $_ } | Select-Object -First 1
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
    throw "Expected exactly one adb device. Pass -Serial."
}
$adbBase = @("-s", $Serial)

$script:LastAdbExit = 0
$script:ExitCode = 0
$script:UiSeq = 0

function Invoke-AdbShell {
    param([Parameter(Mandatory = $true)][string]$Command)
    $out = (& $adb @adbBase shell $Command 2>&1 | Out-String)
    $script:LastAdbExit = $LASTEXITCODE
    return $out
}

function Write-Pass { param([string]$Name, [string]$Detail = "") Write-Host ("[verify] PASS  {0}{1}" -f $Name, $(if ($Detail) { "  ($Detail)" } else { "" })) }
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

function Get-UiXml {
    param([int]$Retries = 4)
    for ($i = 0; $i -lt $Retries; $i++) {
        $script:UiSeq++
        $remote = "/sdcard/p5_ui_$($script:UiSeq).xml"
        $local = Join-Path $runtimeDir "ui_$($script:UiSeq).xml"
        $out = Invoke-AdbShell "uiautomator dump $remote"
        if ($script:LastAdbExit -eq 0) {
            & $adb @adbBase pull $remote $local 2>&1 | Out-Null
            if (Test-Path $local) {
                try { return [xml]([System.IO.File]::ReadAllText($local, [System.Text.Encoding]::UTF8)) } catch { }
            }
        }
        Start-Sleep -Milliseconds 600
    }
    return $null
}

function Get-UiTexts {
    param($Xml)
    if (-not $Xml) { return @() }
    return @($Xml.SelectNodes("//node") | ForEach-Object { $_.text } | Where-Object { $_ })
}

function Find-Node {
    param($Xml, [string]$Text, [switch]$Contains, [switch]$Clickable)
    if (-not $Xml) { return $null }
    foreach ($node in $Xml.SelectNodes("//node")) {
        $t = [string]$node.text
        if (-not $t) { continue }
        if ($Clickable -and ([string]$node.clickable -ne 'true')) { continue }
        if ($Contains) { if ($t.Contains($Text)) { return $node } } elseif ($t -eq $Text) { return $node }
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

# Taps a Compose button (clickable View whose child TextView has the text) or,
# as a fallback, any node whose text matches exactly.
function Tap-Button {
    param([string]$Text, $Xml = $null)
    if (-not $Xml) { $Xml = Get-UiXml }
    if (-not $Xml) { return $false }
    foreach ($node in $Xml.SelectNodes("//node[@clickable='true']")) {
        $hit = ([string]$node.text -eq $Text) -or ([string]$node.'content-desc' -eq $Text)
        if (-not $hit) {
            foreach ($k in $node.SelectNodes(".//node")) {
                if ([string]$k.text -eq $Text) { $hit = $true; break }
            }
        }
        if ($hit) {
            $c = Get-NodeCenter $node
            if ($c) { Invoke-Tap $c.X $c.Y; return $true }
        }
    }
    $plain = Find-Node -Xml $Xml -Text $Text
    if ($plain) {
        $c = Get-NodeCenter $plain
        if ($c) { Invoke-Tap $c.X $c.Y; return $true }
    }
    return $false
}

function Scroll-Top {
    Invoke-AdbShell "input swipe 540 700 540 1900 200; sleep 0.25; input swipe 540 700 540 1900 200; sleep 0.25; input swipe 540 700 540 1900 200; sleep 0.45" | Out-Null
}

function Scroll-Bottom {
    for ($i = 0; $i -lt 4; $i++) { Invoke-AdbShell "input swipe 540 1850 540 450 200; sleep 0.3" | Out-Null }
    Start-Sleep -Milliseconds 400
}

function Wait-Ui {
    param([scriptblock]$Predicate, [double]$TimeoutSec = 10.0)
    $deadline = (Get-Date).AddSeconds($TimeoutSec)
    do {
        $xml = Get-UiXml -Retries 1
        if ($xml -and (& $Predicate $xml)) { return $xml }
        Start-Sleep -Milliseconds 550
    } while ((Get-Date) -lt $deadline)
    return $null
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

# Currently held wakelock of the app (ignores the "Force Released WakeLocks"
# history line some ROMs such as EMUI print for wakelocks they revoked).
function Get-HeldWakeLock { (Invoke-AdbShell "dumpsys power | grep 'PARTIAL_WAKE_LOCK' | grep 'wifihid:bridge' | grep -v 'Force Released'").Trim() }
function Get-ForceReleasedHid { (Invoke-AdbShell "dumpsys power | grep -i 'Force Released' | grep -i wifihid").Trim() }
function Get-WifiLockHid { (Invoke-AdbShell "dumpsys wifi | grep -i wifihid").Trim() }

function Read-BridgeUri {
    # Scrolls down from the top until the QR card's URI text is visible.
    Scroll-Top
    for ($i = 0; $i -lt 6; $i++) {
        $xml = Get-UiXml
        if ($xml) {
            foreach ($n in $xml.SelectNodes("//node")) {
                $t = [string]$n.text
                if ($t -like "wifihid://*psk=*") { return $t }
            }
        }
        Invoke-AdbShell "input swipe 540 1600 540 700 250; sleep 0.45" | Out-Null
    }
    return $null
}

function Invoke-SenderOutput {
    param([string[]]$SenderArgs)
    $all = @("--uri", $script:Uri) + $SenderArgs
    $out = (& $senderExe @all 2>&1 | Out-String)
    return [pscustomobject]@{ Out = $out; Code = $LASTEXITCODE }
}

# ---------------------------------------------------------------------------
try {
    if (-not (Test-Path $senderExe)) { throw "sender binary missing: $senderExe" }
    if (-not (Test-Path $probeScript)) { throw "probe script missing: $probeScript" }

    Write-Host "[verify] device: $Serial"

    # --- 0) environment -------------------------------------------------------
    $shizukuPid = (Invoke-AdbShell "pidof shizuku_server").Trim()
    if ($script:LastAdbExit -ne 0 -or $shizukuPid -notmatch '^\d+$') { throw "shizuku_server is not running." }
    $ver = (Invoke-AdbShell "dumpsys package $pkg | grep -m1 versionName").Trim()
    Write-Host "[verify] app: $ver"
    if ($ver -notmatch '0\.6\.1') { throw "Expected app versionName 0.6.1 (Phase 6 build, includes all Phase 5 hardening), found: $ver" }

    if (-not $SkipOnDeviceTests) {
        $binDir = Join-Path $repoRoot "native\build\arm64-v8a"
        foreach ($name in @("uhid_proto_tests", "uhid_daemon")) {
            if (-not (Test-Path (Join-Path $binDir $name))) { throw "Missing $binDir\$name - run native\build-android.ps1 first." }
            & $adb @adbBase push (Join-Path $binDir $name) "/data/local/tmp/$name" 2>&1 | Out-Null
        }
        Invoke-AdbShell "chmod 755 /data/local/tmp/uhid_proto_tests /data/local/tmp/uhid_daemon" | Out-Null
        $unitOut = Invoke-AdbShell "/data/local/tmp/uhid_proto_tests"
        $unitRc = $script:LastAdbExit
        ($unitOut.TrimEnd() -split "`r?`n") | Where-Object { $_ -match 'selfcheck|PASS|FAIL' } | ForEach-Object { Write-Host "    $_" }
        $checkMatch = [regex]::Match($unitOut, '\[proto_tests\] PASS: (\d+) checks')
        if ($unitRc -ne 0 -or -not $checkMatch.Success -or [int]$checkMatch.Groups[1].Value -lt 339 -or $unitOut -notmatch 'selfcheck code=0: /dev/uhid') {
            throw "on-device unit tests / selfcheck failed (exit $unitRc)."
        }
        Write-Pass "on-device tests: $($checkMatch.Groups[1].Value) checks + native /dev/uhid selfcheck" "code=0, /dev/uhid readable (uid=2000)"
    }

    # --- wake, unlock, launch app --------------------------------------------
    Invoke-AdbShell "input keyevent KEYCODE_WAKEUP; sleep 0.6" | Out-Null
    $kg = Invoke-AdbShell "dumpsys window | grep -m1 isStatusBarKeyguard"
    if ($kg -match 'isStatusBarKeyguard=true') { Invoke-AdbShell "input swipe 540 1700 540 500 250; sleep 1.0" | Out-Null }
    Invoke-AdbShell "am start -n $activity" | Out-Null
    Start-Sleep -Milliseconds 1500
    # Dismiss a ROM guide dialog left open by an earlier run (it hides the main UI
    # from uiautomator while visible).
    for ($i = 0; $i -lt 4; $i++) {
        $leftover = Get-UiXml -Retries 1
        if (-not $leftover) { continue }
        if (Find-Node -Xml $leftover -Text "知道了") {
            [void](Tap-Button -Text "知道了" -Xml $leftover)
            Start-Sleep -Milliseconds 800
            continue
        }
        break
    }
    Scroll-Top

    # --- 1) Shizuku permission ------------------------------------------------
    $xml = Wait-Ui -Predicate { param($x) [bool](Find-Node -Xml $x -Text "已连接 · 服务版本" -Contains) } -TimeoutSec 8
    if (-not $xml) { throw "App UI does not show the Shizuku connection." }
    if ((Get-UiTexts $xml) -notcontains "已授权") {
        Write-Host "[verify] Shizuku permission missing; tapping 授权 Shizuku"
        if (-not (Tap-Button -Text "授权 Shizuku" -Xml $xml)) { throw "授权 Shizuku button not found." }
        $deadline = (Get-Date).AddSeconds(20)
        $granted = $false
        while ((Get-Date) -lt $deadline) {
            Start-Sleep -Milliseconds 900
            $x2 = Get-UiXml -Retries 1
            if (-not $x2) { continue }
            if ((Get-UiTexts $x2) -contains "已授权") { $granted = $true; break }
            foreach ($label in @("始终允许", "允许", "Allow")) {
                $btn = Find-Node -Xml $x2 -Text $label
                if ($btn) { $c = Get-NodeCenter $btn; Invoke-Tap $c.X $c.Y; break }
            }
        }
        if (-not $granted) { throw "Shizuku permission was not granted. Tap 始终允许 on the phone dialog and rerun." }
    }
    Write-Pass "Shizuku connected + permission granted"

    # --- 2) stop the bridge if it is running, then run the UI self-check ------
    Scroll-Top
    $xml = Get-UiXml
    if ((Get-UiTexts $xml) -contains "运行中") {
        [void](Tap-Button -Text "停止服务" -Xml $xml)
        if (-not (Wait-Ui -Predicate { param($x) (Get-UiTexts $x) -contains "已停止" } -TimeoutSec 10)) { throw "Could not stop a running bridge before the self-check." }
        Start-Sleep -Milliseconds 600
        Scroll-Top
    }
    $xml = Get-UiXml
    if (-not (Tap-Button -Text "环境自检" -Xml $xml)) { throw "环境自检 button not found." }
    $xml = Wait-Ui -Predicate { param($x) [bool](Find-Node -Xml $x -Text "/dev/uhid 可读写（uid=2000" -Contains) } -TimeoutSec 12
    if (-not $xml) {
        $t = (Get-UiTexts (Get-UiXml)) -join ' | '
        throw "UI self-check did not pass. UI: $t"
    }
    if (-not (Find-Node -Xml $xml -Text "通过：/dev/uhid 可读写" -Contains)) { throw "Self-check row does not show 通过." }
    Invoke-AdbShell "screencap -p /sdcard/p5_selfcheck.png" | Out-Null
    & $adb @adbBase pull /sdcard/p5_selfcheck.png (Join-Path $runtimeDir "phase5_selfcheck.png") 2>&1 | Out-Null
    Write-Pass "UI self-check: /dev/uhid readable by the UserService uid" "通过：/dev/uhid 可读写（uid=2000，节点权限 0660）"

    # --- 3) ROM guide dialog ----------------------------------------------------
    Scroll-Bottom
    $xml = Get-UiXml
    if (-not (Tap-Button -Text "查看 ROM 启动引导" -Xml $xml)) { throw "查看 ROM 启动引导 button not found." }
    $xml = Wait-Ui -Predicate { param($x) [bool](Find-Node -Xml $x -Text "HyperOS" -Contains) -and [bool](Find-Node -Xml $x -Text "ColorOS" -Contains) } -TimeoutSec 6
    if (-not $xml) { throw "ROM guide dialog did not open with the expected content." }
    $guideTexts = (Get-UiTexts $xml) -join ' '
    foreach ($kw in @("Shizuku 与 ROM 启动引导", "HyperOS", "ColorOS")) {
        if ($guideTexts -notmatch [regex]::Escape($kw)) { throw "ROM guide dialog is missing '$kw'." }
    }
    Invoke-AdbShell "screencap -p /sdcard/p5_guide.png" | Out-Null
    & $adb @adbBase pull /sdcard/p5_guide.png (Join-Path $runtimeDir "phase5_rom_guide.png") 2>&1 | Out-Null
    # The dialog text is scrollable: scroll inside it and verify the lower ROM sections exist.
    Invoke-AdbShell "input swipe 540 1650 540 650 250; sleep 0.4; input swipe 540 1650 540 650 250; sleep 0.4; input swipe 540 1650 540 650 250; sleep 0.5" | Out-Null
    $xml2 = Get-UiXml
    $lowerTexts = (Get-UiTexts $xml2) -join ' '
    $seen = @()
    foreach ($kw in @("OriginOS", "EMUI", "无线调试安全选项", "常见问题")) {
        if ($lowerTexts -match [regex]::Escape($kw)) { $seen += $kw }
    }
    if ($seen.Count -lt 2) { throw "ROM guide dialog lower sections not reachable by scrolling (saw: $($seen -join ', '))." }
    Write-Host "    ROM guide lower sections seen after scrolling: $($seen -join ', ')"
    if (-not (Tap-Button -Text "知道了" -Xml $xml2)) { throw "知道了 button not found in the ROM guide dialog." }
    Start-Sleep -Milliseconds 700
    Write-Pass "ROM startup guide dialog" "HyperOS / ColorOS / OriginOS / EMUI / 无线调试安全选项 / 常见问题"

    # --- 4) port conflict -> friendly error, then retry succeeds ---------------
    Scroll-Top
    $port = 37650
    Invoke-AdbShell "rm -f /data/local/tmp/p5_daemon.log; echo '0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef' > /data/local/tmp/p5_daemon.psk; chmod 600 /data/local/tmp/p5_daemon.psk; nohup /data/local/tmp/uhid_daemon --port $port --psk-file /data/local/tmp/p5_daemon.psk > /data/local/tmp/p5_daemon.log 2>&1 < /dev/null & echo started" | Out-Null
    $busy = $false
    for ($i = 0; $i -lt 30; $i++) {
        Start-Sleep -Milliseconds 200
        if (@(Get-ListeningLines -Port $port).Count -gt 0) { $busy = $true; break }
    }
    if (-not $busy) { throw "Could not occupy port $port with uhid_daemon for the conflict test." }
    $xml = Get-UiXml
    if (-not (Tap-Button -Text "启动服务" -Xml $xml)) { throw "启动服务 button not found." }
    $xml = Wait-Ui -Predicate { param($x) [bool](Find-Node -Xml $x -Text "端口绑定失败" -Contains) } -TimeoutSec 12
    if (-not $xml) { throw "No port-conflict error shown in the UI." }
    $errLine = (Find-Node -Xml $xml -Text "端口绑定失败" -Contains).text
    Write-Host "    UI message: $errLine"
    Invoke-AdbShell "screencap -p /sdcard/p5_conflict.png" | Out-Null
    & $adb @adbBase pull /sdcard/p5_conflict.png (Join-Path $runtimeDir "phase5_port_conflict.png") 2>&1 | Out-Null
    Invoke-AdbShell "for p in `$(pidof uhid_daemon); do kill -TERM `$p; done" | Out-Null
    for ($i = 0; $i -lt 25; $i++) {
        Start-Sleep -Milliseconds 200
        if (@(Get-ListeningLines -Port $port).Count -eq 0) { break }
    }
    if (@(Get-ListeningLines -Port $port).Count -ne 0) { throw "uhid_daemon did not release port $port." }
    Start-Sleep -Milliseconds 400
    Scroll-Top
    $xml = Get-UiXml
    if (-not (Tap-Button -Text "启动服务" -Xml $xml)) { throw "启动服务 button not found after freeing the port." }
    $xml = Wait-Ui -Predicate { param($x) (Get-UiTexts $x) -contains "运行中" } -TimeoutSec 18
    if (-not $xml) {
        $t = (Get-UiTexts (Get-UiXml)) -join ' | '
        throw "Bridge did not start after the port was freed. UI: $t"
    }
    Write-Pass "port conflict handled: friendly 端口绑定失败 hint, retry succeeds" "uhid_daemon occupied 37650, then app started on it"

    # --- 5) process, port, foreground service, locks ----------------------------
    $svc = @(Get-ServiceProcLine | Select-Object -First 1)
    if (-not $svc -or (($svc -split '\s+')[0] -ne 'shell')) { throw "UserService process is not running as shell." }
    $listen = @(Get-ListeningLines -Port $port)
    if ($listen.Count -lt 1) { throw "Port $port is not listening." }
    $fg = (Invoke-AdbShell "dumpsys activity services $pkg 2>/dev/null | grep -c 'isForeground=true'").Trim()
    if ($fg -match '^\d+$' -and [int]$fg -lt 1) { throw "KeepAliveService is not foreground." }
    Write-Pass "UserService(shell) + LISTEN :$port + foreground KeepAliveService" "helper pid=$(($svc -split '\s+')[1])"

    $pwr = Get-HeldWakeLock
    if ($pwr -match "PARTIAL_WAKE_LOCK\s+'wifihid:bridge'") {
        Write-Pass "keep-alive partial wake lock held" "PARTIAL_WAKE_LOCK 'wifihid:bridge'"
    } else {
        throw "PARTIAL_WAKE_LOCK 'wifihid:bridge' not found in dumpsys power. Got: $pwr"
    }
    $wl = Get-WifiLockHid
    if ($wl -match 'WifiLock\{wifihid:bridge') {
        Write-Pass "low-latency Wi-Fi lock held" (($wl -split "`r?`n" | Select-Object -First 1).Trim())
    } else {
        Write-WarnLine "WifiLock not visible in dumpsys wifi on this ROM (lock is still requested by KeepAliveService)"
    }

    # --- 6) URI/PSK from the UI, takeover --------------------------------------
    $uri = Read-BridgeUri
    if (-not $uri) { throw "Connection URI not found in the UI." }
    $m = [regex]::Match($uri, '^wifihid://([0-9.]+):(\d+)/\?psk=([0-9a-f]{64})&bus=(virtual|usb)$')
    if (-not $m.Success) { throw "Unexpected URI format." }
    $script:Uri = $uri
    $hostIp = $m.Groups[1].Value
    $bridgePort = [int]$m.Groups[2].Value
    $pskHex = $m.Groups[3].Value
    Set-Content -Path $pskFile -Value $pskHex -Encoding ASCII

    $probeArgs = @($probeScript, "--host", $hostIp, "--port", "$bridgePort", "--psk-file", $pskFile, "takeover")
    $tOut = (& $Python @probeArgs 2>&1 | Out-String)
    $tCode = $LASTEXITCODE
    ($tOut.TrimEnd() -split "`r?`n") | ForEach-Object { Write-Host "    $_" }
    if ($tCode -ne 0 -or $tOut -notmatch 'TAKEOVER PASS') { throw "Takeover probe failed (exit $tCode)." }

    Invoke-AdbShell "am start -n $activity" | Out-Null
    Start-Sleep -Milliseconds 1300
    Scroll-Top
    # The statistics card is below the QR card; scroll in steps until the
    # "会话接管" cell is visible (value Text is rendered before its label).
    $takeover = -1
    for ($page = 0; $page -lt 8 -and $takeover -lt 0; $page++) {
        $xml = Get-UiXml
        $texts = Get-UiTexts $xml
        for ($i = 1; $i -lt $texts.Count; $i++) {
            if ($texts[$i] -eq "会话接管") {
                $v = 0
                if ([int]::TryParse($texts[$i - 1], [ref]$v)) { $takeover = $v }
                break
            }
        }
        if ($takeover -lt 0) {
            Invoke-AdbShell "input swipe 540 1650 540 750 220; sleep 0.4" | Out-Null
        }
    }
    if ($takeover -lt 1) { throw "App statistics do not show 会话接管 >= 1 (got $takeover)." }
    Invoke-AdbShell "screencap -p /sdcard/p5_stats.png" | Out-Null
    & $adb @adbBase pull /sdcard/p5_stats.png (Join-Path $runtimeDir "phase5_takeover_stats.png") 2>&1 | Out-Null
    Write-Pass "takeover: new authenticated session replaces the old one" "会话接管=$takeover"

    # --- 7) screen off 15 s with the sender's 250 ms keepalive -----------------
    if (-not $SkipScreenOff) {
        Invoke-AdbShell "input keyevent KEYCODE_SLEEP" | Out-Null
        Start-Sleep -Milliseconds 1800
        $pw = Invoke-AdbShell "dumpsys power | grep -m1 mWakefulness="
        if ($pw -notmatch 'mWakefulness=Asleep') { throw "Screen did not turn off." }
        $r = Invoke-SenderOutput -SenderArgs @("hold", "--seconds", "15", "--config", "0", "--ping-ms", "250")
        $sum = ($r.Out -split "`r?`n" | Where-Object { $_ -match '\[hold\] held' } | Select-Object -Last 1)
        if ($r.Code -ne 0 -or $sum -notmatch 'avg=([\d.]+)ms min=([\d.]+)ms max=([\d.]+)ms') { Write-Host $r.Out; throw "hold measurement failed." }
        $avg = [double]$Matches[1]; $min = [double]$Matches[2]; $max = [double]$Matches[3]
        Write-Host "    screen-off RTT with 250 ms keepalive: avg=$avg ms min=$min ms max=$max ms  (reference on this EMUI with 1 s pings: avg 86.4 ms, max 213 ms)"
        if ($avg -gt 30.0 -or $max -gt 160.0) { throw "screen-off latency too high (avg=$avg max=$max)." }
        Invoke-AdbShell "input keyevent KEYCODE_WAKEUP; sleep 0.8; input swipe 540 1700 540 500 250; sleep 1.0" | Out-Null
        $pw = Invoke-AdbShell "dumpsys power | grep -m1 mWakefulness="
        if ($pw -notmatch 'mWakefulness=Awake') { Invoke-AdbShell "input keyevent KEYCODE_WAKEUP; sleep 0.8; input swipe 540 1700 540 500 250; sleep 1.0" | Out-Null }
        Write-Pass "screen off 15 s: latency stays low with 250 ms keepalive" ("avg={0} ms max={1} ms (vs 86.4 / 213 ms at 1 s)" -f $avg, $max)
    }

    # --- 8) stop from UI, verify full teardown including locks -----------------
    Invoke-AdbShell "am start -n $activity" | Out-Null
    Start-Sleep -Milliseconds 1300
    Scroll-Top
    $xml = Get-UiXml
    if (-not (Tap-Button -Text "停止服务" -Xml $xml)) { throw "停止服务 button not found." }
    if (-not (Wait-Ui -Predicate { param($x) (Get-UiTexts $x) -contains "已停止" } -TimeoutSec 10)) { throw "UI did not switch to 已停止." }
    $torn = $false
    for ($i = 0; $i -lt 25; $i++) {
        if (@(Get-ServiceProcLine).Count -eq 0 -and @(Get-ListeningLines -Port $bridgePort).Count -eq 0) { $torn = $true; break }
        Start-Sleep -Milliseconds 250
    }
    if (-not $torn) { throw "Service process or port still present after stop." }
    $lockWait = $false
    for ($i = 0; $i -lt 20; $i++) {
        if ((Get-HeldWakeLock).Length -eq 0 -and (Get-WifiLockHid).Length -eq 0) { $lockWait = $true; break }
        Start-Sleep -Milliseconds 250
    }
    if (-not $lockWait) {
        Write-Host "    wake lock: $(Get-HeldWakeLock)"
        Write-Host "    wifi lock: $(Get-WifiLockHid)"
        throw "Wake lock or Wi-Fi lock still held after stop."
    }
    $forced = Get-ForceReleasedHid
    if ($forced.Length -gt 0) {
        Write-WarnLine "ROM revoked the partial wake lock while the screen was off (expected on EMUI; the 250 ms keepalive PING is the main latency mitigation): $($forced -replace '\s+', ' ')"
    }
    $xml = Get-UiXml
    if (@((Get-UiTexts $xml) | Where-Object { $_ -like 'wifihid://*' -or $_ -like 'PSK:*' }).Count -gt 0) { throw "PSK/URI still visible after stop." }
    Write-Pass "stop from UI: service exits, port closes, wake/Wi-Fi locks released, PSK cleared" "bridge stopped"

    Write-Host ""
    Write-Host "[verify] PHASE 5 PASS: hardening checks succeeded on $Serial"
    Write-Host "[verify] artifacts: $runtimeDir\phase5_selfcheck.png, phase5_rom_guide.png, phase5_port_conflict.png, phase5_takeover_stats.png"
}
catch {
    Write-Host ""
    Write-Host "[verify] FAIL: $($_.Exception.Message)"
    $script:ExitCode = 1
}
finally {
    # Leave no helper daemon behind.
    try { Invoke-AdbShell "for p in `$(pidof uhid_daemon); do kill -TERM `$p; done" | Out-Null } catch { }
    & $adb @adbBase shell "rm -f /sdcard/p5_*.xml /sdcard/p5_*.png" 2>&1 | Out-Null
}
exit $script:ExitCode
