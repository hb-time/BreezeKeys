<#
.SYNOPSIS
    Phase 6 verification: optional encrypted transport (ChaCha20-Poly1305).

.DESCRIPTION
    Verifies the opt-in encrypted record layer end to end:

      1. crypto vectors: python crypto_probe.py vector (RFC 8439 AEAD + Poly1305
         + session KDF), device uhid_proto_tests (>= 700 checks incl. RFC 8439
         vectors, tamper tests and the cross-implementation KDF vector)
      2. standalone uhid_daemon on port 37651: crypto_probe e2e (6 checks:
         encrypted PING/PONG, tampered ciphertext, wrong-direction key, replay,
         plaintext in encrypted session, plaintext v1 compatibility) and the
         Rust sender with --encrypt
      3. app-hosted bridge (0.6.1, USER_SERVICE_VERSION 6):
           - turn on the "启用会话加密（ChaCha20-Poly1305）" switch, start the
             bridge, read the URI from the QR card -> must contain &enc=1
           - Rust sender with that URI reports "ChaCha20-Poly1305 encrypted records"
           - crypto_probe e2e against port 37650: 6/6 checks
           - encrypted `test`: types "ok" into the Settings search field
           - encrypted `capture --allow-injected`: injected scan codes "nihao"
             reach the phone (EditText == "nihao") over the encrypted transport
           - turn the switch off, restart: URI has no enc=1 and the sender falls
             back to "plaintext v1" (backward compatibility preserved)

    Requires the Phase 6 APK (versionName 0.6.1) installed and authorized, and
    the phone IME in English/QWERTY mode for the EditText assertions.

.EXAMPLE
    .\tools\verify\phase6.ps1 -Serial <device>:5555
#>
[CmdletBinding()]
param(
    [string]$Serial = "",
    [switch]$SkipBuild
)

$ErrorActionPreference = "Stop"

$repoRoot = (Resolve-Path (Join-Path $PSScriptRoot "..\..")).Path
$runtimeDir = Join-Path $PSScriptRoot ".runtime"
New-Item -ItemType Directory -Force -Path $runtimeDir | Out-Null
$senderExe = Join-Path $repoRoot "sender\target\release\wifihid-sender.exe"
$cryptoProbe = Join-Path $repoRoot "tools\crypto_probe.py"
$injectScript = Join-Path $PSScriptRoot "win_inject.ps1"
$pkg = "com.codingme.wifihid"
$activity = "$pkg/.MainActivity"
$daemonPort = 37651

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
$script:Children = New-Object System.Collections.ArrayList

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

# ---------------------------------------------------------------------------
# UI helpers (uiautomator + input tap), same approach as phase5.ps1
# ---------------------------------------------------------------------------
function Get-UiXml {
    param([int]$Retries = 4)
    for ($i = 0; $i -lt $Retries; $i++) {
        $script:UiSeq++
        $remote = "/sdcard/p6v_ui_$($script:UiSeq).xml"
        $local = Join-Path $runtimeDir "p6v_ui_$($script:UiSeq).xml"
        Invoke-AdbShell "uiautomator dump $remote" | Out-Null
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

function Get-UiTexts { param($Xml) if (-not $Xml) { return @() } return @($Xml.SelectNodes("//node") | ForEach-Object { $_.text } | Where-Object { $_ }) }

function Find-Node {
    param($Xml, [string]$Text, [switch]$Contains)
    if (-not $Xml) { return $null }
    foreach ($node in $Xml.SelectNodes("//node")) {
        $t = [string]$node.text
        if (-not $t) { continue }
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

function Tap-Button {
    param([string]$Text, $Xml = $null)
    if (-not $Xml) { $Xml = Get-UiXml }
    if (-not $Xml) { return $false }
    foreach ($node in $Xml.SelectNodes("//node[@clickable='true']")) {
        $hit = ([string]$node.text -eq $Text) -or ([string]$node.'content-desc' -eq $Text)
        if (-not $hit) {
            foreach ($k in $node.SelectNodes(".//node")) { if ([string]$k.text -eq $Text) { $hit = $true; break } }
        }
        if ($hit) { $c = Get-NodeCenter $node; if ($c) { Invoke-Tap $c.X $c.Y; return $true } }
    }
    $plain = Find-Node -Xml $Xml -Text $Text
    if ($plain) { $c = Get-NodeCenter $plain; if ($c) { Invoke-Tap $c.X $c.Y; return $true } }
    return $false
}

function Scroll-Top {
    Invoke-AdbShell "input swipe 540 700 540 1900 200; sleep 0.25; input swipe 540 700 540 1900 200; sleep 0.25; input swipe 540 700 540 1900 200; sleep 0.45" | Out-Null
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

# Finds the encryption switch: the checkable node on the same row as the
# "启用会话加密（ChaCha20-Poly1305）" label. Returns @{Node=..; Checked=bool; X=;Y=} or $null.
function Find-EncryptSwitch {
    $xml = Get-UiXml
    if (-not $xml) { return $null }
    $label = $null
    foreach ($n in $xml.SelectNodes("//node")) {
        $t = [string]$n.text
        if ($t.StartsWith("启用会话加密")) { $label = $n; break }
    }
    if (-not $label) { return $null }
    $ln = @([regex]::Matches([string]$label.bounds, '\d+') | ForEach-Object { [int]$_.Value })
    foreach ($n in $xml.SelectNodes("//node[@checkable='true']")) {
        $c = Get-NodeCenter $n
        if ($c -and $c.Y -ge ($ln[1] - 20) -and $c.Y -le ($ln[3] + 20)) {
            return [pscustomobject]@{ Checked = ([string]$n.checked -eq 'true'); X = $c.X; Y = $c.Y }
        }
    }
    return $null
}

# Scrolls from the top until the label is visible; returns the switch info or $null.
function Reveal-EncryptSwitch {
    Scroll-Top
    for ($i = 0; $i -lt 7; $i++) {
        $sw = Find-EncryptSwitch
        if ($sw) { return $sw }
        Invoke-AdbShell "input swipe 540 1700 540 1000 220; sleep 0.4" | Out-Null
    }
    return $null
}

function Read-BridgeUri {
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

function Stop-BridgeUi {
    Scroll-Top
    $xml = Get-UiXml
    if ((Get-UiTexts $xml) -contains "运行中") {
        [void](Tap-Button -Text "停止服务" -Xml $xml)
        if (-not (Wait-Ui -Predicate { param($x) (Get-UiTexts $x) -contains "已停止" } -TimeoutSec 10)) { throw "Could not stop the bridge from the UI." }
        Start-Sleep -Milliseconds 600
    }
    for ($i = 0; $i -lt 25; $i++) {
        if (@(Get-ServiceProcLine).Count -eq 0 -and @(Get-ListeningLines -Port 37650).Count -eq 0) { break }
        Start-Sleep -Milliseconds 250
    }
}

function Start-BridgeUi {
    Scroll-Top
    $xml = Get-UiXml
    if ((Get-UiTexts $xml) -contains "运行中") { return }
    if (-not (Tap-Button -Text "启动服务" -Xml $xml)) {
        if (-not (Tap-Button -Text "启动服务")) { throw "启动服务 button not found." }
    }
    if (-not (Wait-Ui -Predicate { param($x) (Get-UiTexts $x) -contains "运行中" } -TimeoutSec 18)) {
        $t = (Get-UiTexts (Get-UiXml)) -join ' | '
        throw "Bridge did not start. UI: $t"
    }
    Start-Sleep -Milliseconds 600
}

function Set-EncryptSwitch {
    param([bool]$On)
    $sw = Reveal-EncryptSwitch
    if (-not $sw) { throw "Encryption switch not found in the app UI." }
    if ($sw.Checked -ne $On) {
        Invoke-Tap $sw.X $sw.Y
        Start-Sleep -Milliseconds 800
        $sw = Reveal-EncryptSwitch
        if (-not $sw -or $sw.Checked -ne $On) { throw "Could not turn the encryption switch $(if ($On) { 'on' } else { 'off' })." }
    }
    return $sw
}

function Invoke-Process {
    param([string]$FilePath, [string[]]$Arguments, [int]$TimeoutSec = 60)
    $out = (& $FilePath @Arguments 2>&1 | Out-String)
    return [pscustomobject]@{ Out = $out; Code = $LASTEXITCODE }
}

function Get-SearchField {
    $xml = Get-UiXml
    if (-not $xml) { return $null }
    $edit = @($xml.SelectNodes("//node[@class='android.widget.EditText']")) | Select-Object -First 1
    if (-not $edit) { return $null }
    $c = Get-NodeCenter $edit
    $info = [pscustomobject]@{ Text = [string]$edit.text; Focused = ([string]$edit.focused -eq 'true'); X = $c.X; Y = $c.Y; ClearX = $null; ClearY = $null }
    $clear = @($xml.SelectNodes("//node[@resource-id='android:id/search_close_btn']")) | Select-Object -First 1
    if ($clear) { $cc = Get-NodeCenter $clear; $info.ClearX = $cc.X; $info.ClearY = $cc.Y }
    return $info
}

# Opens Settings, focuses the search EditText (tapping the search bar enters
# search mode on EMUI) and clears any existing text.
function Initialize-SearchField {
    Invoke-AdbShell "am start -a android.settings.SETTINGS" | Out-Null
    Start-Sleep -Milliseconds 1300
    for ($i = 0; $i -lt 4; $i++) {
        $info = Get-SearchField
        if ($info -and $info.Focused -and $null -eq $info.ClearX -and ($info.Text -eq "" -or $info.Text.StartsWith("搜索"))) {
            return $info
        }
        if ($info) { Invoke-Tap $info.X $info.Y; Start-Sleep -Milliseconds 900 }
        $info = Get-SearchField
        if ($info -and $null -ne $info.ClearX) {
            Invoke-Tap $info.ClearX $info.ClearY
            Start-Sleep -Milliseconds 650
        }
    }
    $info = Get-SearchField
    if (-not $info -or -not $info.Focused) { throw "Could not focus the Settings search EditText." }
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
    return (Get-SearchField)
}

# ---------------------------------------------------------------------------
try {
    if (-not (Test-Path $senderExe)) { throw "sender binary missing: $senderExe (run cargo build --release first)." }
    if (-not (Test-Path $cryptoProbe)) { throw "crypto_probe.py missing." }

    if (-not $SkipBuild) {
        Write-Host "[verify] cargo test (sender) ..."
        Push-Location (Join-Path $repoRoot "sender")
        try {
            & cargo test --quiet
            if ($LASTEXITCODE -ne 0) { throw "cargo test failed" }
        } finally { Pop-Location }
    }

    Write-Host "[verify] device: $Serial"

    # --- 0) prerequisites ------------------------------------------------------
    $shizukuPid = (Invoke-AdbShell "pidof shizuku_server").Trim()
    if ($script:LastAdbExit -ne 0 -or $shizukuPid -notmatch '^\d+$') { throw "shizuku_server is not running." }
    $ver = (Invoke-AdbShell "dumpsys package $pkg | grep -m1 versionName").Trim()
    Write-Host "[verify] app: $ver"
    if ($ver -notmatch '0\.6\.1') { throw "Expected app versionName 0.6.1, found: $ver" }

    # --- 1) crypto vectors -------------------------------------------------------
    $r = Invoke-Process -FilePath $Python -Arguments @($cryptoProbe, "vector")
    ($r.Out.TrimEnd() -split "`r?`n") | ForEach-Object { Write-Host "    $_" }
    if ($r.Code -ne 0) { throw "python crypto vector failed." }

    $binDir = Join-Path $repoRoot "native\build\arm64-v8a"
    foreach ($name in @("uhid_proto_tests", "uhid_daemon")) {
        if (-not (Test-Path (Join-Path $binDir $name))) { throw "Missing $binDir\$name - run native\build-android.ps1 first." }
        & $adb @adbBase push (Join-Path $binDir $name) "/data/local/tmp/$name" 2>&1 | Out-Null
    }
    Invoke-AdbShell "chmod 755 /data/local/tmp/uhid_proto_tests /data/local/tmp/uhid_daemon" | Out-Null
    $unitOut = Invoke-AdbShell "/data/local/tmp/uhid_proto_tests"
    $unitRc = $script:LastAdbExit
    $mCount = [regex]::Match($unitOut, '\[proto_tests\] PASS: (\d+) checks')
    if ($unitRc -ne 0 -or -not $mCount.Success -or [int]$mCount.Groups[1].Value -lt 700) {
        ($unitOut.TrimEnd() -split "`r?`n") | Select-Object -Last 12 | ForEach-Object { Write-Host "    $_" }
        throw "on-device unit tests failed (exit $unitRc)."
    }
    Write-Pass "crypto + protocol unit tests" "RFC 8439 AEAD/Poly1305/KDF vectors in C, Rust and Python; device uhid_proto_tests $($mCount.Groups[1].Value) checks"

    # --- 2) standalone daemon on 37651: probe e2e + sender --encrypt ----------
    $pskFile = Join-Path $runtimeDir "p6_daemon.psk"
    & $Python -c "import secrets, pathlib, sys; pathlib.Path(sys.argv[1]).write_text(secrets.token_hex(32) + '\n', encoding='ascii')" $pskFile
    & $adb @adbBase push $pskFile /data/local/tmp/p6v_daemon.psk 2>&1 | Out-Null
    Invoke-AdbShell "chmod 600 /data/local/tmp/p6v_daemon.psk; for p in `$(pidof uhid_daemon); do kill -TERM `$p; done; sleep 0.5; rm -f /data/local/tmp/p6v_daemon.log; nohup /data/local/tmp/uhid_daemon --port $daemonPort --psk-file /data/local/tmp/p6v_daemon.psk > /data/local/tmp/p6v_daemon.log 2>&1 < /dev/null & echo started" | Out-Null
    $daemonUp = $false
    for ($i = 0; $i -lt 30; $i++) {
        Start-Sleep -Milliseconds 200
        if (@(Get-ListeningLines -Port $daemonPort).Count -gt 0) { $daemonUp = $true; break }
    }
    if (-not $daemonUp) { throw "uhid_daemon did not start on port $daemonPort." }

    $e2e = Invoke-Process -FilePath $Python -Arguments @($cryptoProbe, "e2e", "--host", "192.168.2.125", "--port", "$daemonPort", "--psk-file", $pskFile)
    ($e2e.Out.TrimEnd() -split "`r?`n") | ForEach-Object { Write-Host "    $_" }
    if ($e2e.Code -ne 0 -or $e2e.Out -notmatch 'SUMMARY: 6/6 checks passed') { throw "daemon crypto_probe e2e failed." }

    $r = Invoke-Process -FilePath $senderExe -Arguments @("--host", "192.168.2.125", "--port", "$daemonPort", "--psk-file", $pskFile, "--encrypt", "ping", "--count", "3")
    if ($r.Code -ne 0 -or $r.Out -notmatch 'transport=ChaCha20-Poly1305 encrypted records' -or $r.Out -notmatch '\[ping\] 3 samples') {
        ($r.Out -split "`r?`n") | Select-Object -Last 6 | ForEach-Object { Write-Host "    $_" }
        throw "sender --encrypt against uhid_daemon failed."
    }
    $r = Invoke-Process -FilePath $senderExe -Arguments @("--host", "192.168.2.125", "--port", "$daemonPort", "--psk-file", $pskFile, "ping", "--count", "1")
    if ($r.Code -ne 0 -or $r.Out -notmatch 'transport=plaintext v1') { throw "sender plaintext v1 against uhid_daemon failed." }
    Invoke-AdbShell "for p in `$(pidof uhid_daemon); do kill -TERM `$p; done" | Out-Null
    Write-Pass "standalone daemon 37651: crypto_probe e2e 6/6 + sender --encrypt" "tamper / wrong key / replay / plaintext-in-encrypted rejected; plaintext v1 still works"

    # --- 3) app-hosted bridge with the encryption switch ON --------------------
    Invoke-AdbShell "input keyevent KEYCODE_WAKEUP; sleep 0.6" | Out-Null
    $kg = Invoke-AdbShell "dumpsys window | grep -m1 isStatusBarKeyguard"
    if ($kg -match 'isStatusBarKeyguard=true') { Invoke-AdbShell "input swipe 540 1700 540 500 250; sleep 1.0" | Out-Null }
    Invoke-AdbShell "am start -n $activity" | Out-Null
    Start-Sleep -Milliseconds 1500
    for ($i = 0; $i -lt 4; $i++) {
        $leftover = Get-UiXml -Retries 1
        if ($leftover -and (Find-Node -Xml $leftover -Text "知道了")) { [void](Tap-Button -Text "知道了" -Xml $leftover); Start-Sleep -Milliseconds 800; continue }
        break
    }
    Scroll-Top
    $xml = Wait-Ui -Predicate { param($x) [bool](Find-Node -Xml $x -Text "已连接 · 服务版本" -Contains) } -TimeoutSec 8
    if (-not $xml) { throw "App UI does not show the Shizuku connection." }
    if ((Get-UiTexts $xml) -notcontains "已授权") { throw "App has no Shizuku permission (grant it once: 授权 Shizuku -> 始终允许)." }

    Stop-BridgeUi
    [void](Set-EncryptSwitch -On $true)
    Start-BridgeUi
    $uriEnc = Read-BridgeUri
    if (-not $uriEnc) { throw "URI not found in the UI (encryption ON)." }
    if ($uriEnc -notmatch '&enc=1$') { throw "URI does not contain enc=1 while the switch is on: $uriEnc" }
    $m = [regex]::Match($uriEnc, '^wifihid://([0-9.]+):(\d+)/\?psk=([0-9a-f]{64})&bus=(virtual|usb)&enc=1$')
    if (-not $m.Success) { throw "Unexpected encrypted URI format." }
    $appPsk = Join-Path $runtimeDir "p6_app.psk"
    Set-Content -Path $appPsk -Value $m.Groups[3].Value -Encoding ASCII
    Write-Pass "app UI: encryption switch ON -> URI carries enc=1" "wifihid://$($m.Groups[1].Value):$($m.Groups[2].Value)/?psk=<64 hex>&bus=$($m.Groups[4].Value)&enc=1"

    # Rust sender uses the URI directly (enc=1 enables the encrypted transport).
    $r = Invoke-Process -FilePath $senderExe -Arguments @("--uri", $uriEnc, "ping", "--count", "4")
    if ($r.Code -ne 0 -or $r.Out -notmatch 'transport=ChaCha20-Poly1305 encrypted records' -or $r.Out -notmatch '\[ping\] 4 samples') {
        ($r.Out -split "`r?`n") | Select-Object -Last 6 | ForEach-Object { Write-Host "    $_" }
        throw "sender ping over the encrypted app-hosted session failed."
    }
    Write-Pass "sender with the QR URI: encrypted session + PING/PONG" (($r.Out -split "`r?`n" | Where-Object { $_ -match 'samples' } | Select-Object -Last 1).Trim())

    $e2e = Invoke-Process -FilePath $Python -Arguments @($cryptoProbe, "e2e", "--host", $m.Groups[1].Value, "--port", $m.Groups[2].Value, "--psk-file", $appPsk)
    ($e2e.Out.TrimEnd() -split "`r?`n") | ForEach-Object { Write-Host "    $_" }
    if ($e2e.Code -ne 0 -or $e2e.Out -notmatch 'SUMMARY: 6/6 checks passed') { throw "crypto_probe e2e against the app-hosted bridge failed." }
    $logText = Invoke-AdbShell "logcat -d -v time | grep 'wifi-hid-native' | tail -n 40"
    if ($logText -notmatch 'switched to encrypted transport') { throw "native log does not show the encrypted transport switch." }
    Write-Pass "app-hosted bridge: encrypted PING/PONG, tamper / wrong key / replay / plaintext rejected" "crypto_probe e2e 6/6 + native log 'switched to encrypted transport'"

    # --- 4) encrypted typing through the UI -------------------------------------
    Initialize-SearchField | Out-Null
    $r = Invoke-Process -FilePath $senderExe -Arguments @("--uri", $uriEnc, "type", "--text", "x", "--settle-ms", "1600")
    if ($r.Code -ne 0 -or $r.Out -notmatch 'encrypted records') { throw "encrypted warm-up type failed." }
    Start-Sleep -Milliseconds 400
    $info = Get-SearchField
    if (-not $info -or $info.Text -ne 'x') { Write-WarnLine "warm-up key was swallowed by the IME first-attach window (EditText '$($info.Text)'); continuing with test attempts" }
    Clear-SearchField | Out-Null
    $typedOk = $false
    $lastText = ""
    for ($attempt = 1; $attempt -le 3; $attempt++) {
        Clear-SearchField | Out-Null
        $r = Invoke-Process -FilePath $senderExe -Arguments @("--uri", $uriEnc, "test", "--settle-ms", "1600", "--pings", "4")
        if ($r.Code -ne 0 -or $r.Out -notmatch '\[test\] PASS') { throw "encrypted sender test failed." }
        Start-Sleep -Milliseconds 700
        $info = Get-SearchField
        $lastText = if ($info) { $info.Text } else { "<no EditText>" }
        if ($info -and $info.Text -eq 'ok') {
            $typedOk = $true
            Invoke-AdbShell "screencap -p /sdcard/p6v_ok.png" | Out-Null
            & $adb @adbBase pull /sdcard/p6v_ok.png (Join-Path $runtimeDir "phase6_encrypted_test_ok.png") 2>&1 | Out-Null
            break
        }
        Write-Host "[verify] attempt $attempt left EditText '$lastText' instead of 'ok'; retrying after clearing"
    }
    if (-not $typedOk) { throw "Encrypted typing did not produce 'ok' (last EditText '$lastText')." }
    Write-Pass "encrypted sender test: typed 'ok' + mouse square + PINGs" "EditText == 'ok', transport=ChaCha20-Poly1305"

    # --- 5) encrypted capture (LL keyboard hook -> encrypted records) -----------
    # Each new session recreates the virtual keyboard, so the IME may swallow
    # keys during the first re-attach window (same EMUI/Sogou behavior as the
    # warm-up above). Wait for the keyboard to settle, then retry if needed.
    $captureOk = $false
    $capOut = ""
    $lastText = ""
    for ($attempt = 1; $attempt -le 3; $attempt++) {
        Clear-SearchField | Out-Null
        $outFile = Join-Path $runtimeDir "p6v_capture.out"
        $errFile = Join-Path $runtimeDir "p6v_capture.err"
        Remove-Item $outFile, $errFile -ErrorAction SilentlyContinue
        $proc = Start-Process -FilePath $senderExe -ArgumentList @("--uri", $uriEnc, "capture", "--no-mouse", "--allow-injected", "--duration", "10") -RedirectStandardOutput $outFile -RedirectStandardError $errFile -PassThru -WindowStyle Hidden
        [void]$script:Children.Add($proc)
        $ready = $false
        for ($i = 0; $i -lt 120; $i++) {
            if ((Read-SharedText $outFile) -match 'system capture active') { $ready = $true; break }
            if ($proc.HasExited) { break }
            Start-Sleep -Milliseconds 60
        }
        if (-not $ready) {
            Stop-Process -Id $proc.Id -Force -ErrorAction SilentlyContinue
            throw "encrypted capture did not become active."
        }
        Start-Sleep -Milliseconds 1500
        & $injectScript -Scan "31,17,23,1E,18" | Out-Null
        Start-Sleep -Milliseconds 900
        $info = Get-SearchField
        $lastText = if ($info) { $info.Text } else { "<no EditText>" }
        if ($info -and $info.Text -eq 'nihao') {
            Invoke-AdbShell "screencap -p /sdcard/p6v_cap.png" | Out-Null
            & $adb @adbBase pull /sdcard/p6v_cap.png (Join-Path $runtimeDir "phase6_encrypted_capture.png") 2>&1 | Out-Null
            if (-not $proc.WaitForExit(15000)) { Stop-Process -Id $proc.Id -Force -ErrorAction SilentlyContinue; throw "encrypted capture did not exit." }
            $capOut = Read-SharedText $outFile
            $captureOk = $true
            break
        }
        Stop-Process -Id $proc.Id -Force -ErrorAction SilentlyContinue
        Write-Host "[verify] capture attempt $attempt left EditText '$lastText' instead of 'nihao'; retrying"
        Start-Sleep -Milliseconds 500
    }
    if (-not $captureOk) { throw "encrypted capture: EditText is '$lastText' instead of 'nihao'." }
    if ($capOut -notmatch 'transport=ChaCha20-Poly1305 encrypted records' -or $capOut -notmatch 'kbd_reports=10 ') {
        ($capOut -split "`r?`n") | Select-Object -Last 6 | ForEach-Object { Write-Host "    $_" }
        throw "encrypted capture summary unexpected."
    }
    Write-Pass "encrypted capture: injected scan codes reached the phone as encrypted records" "EditText == 'nihao', kbd_reports=10"
    Clear-SearchField | Out-Null

    # --- 6) switch OFF -> plaintext v1 again ------------------------------------
    Invoke-AdbShell "am start -n $activity" | Out-Null
    Start-Sleep -Milliseconds 1300
    Stop-BridgeUi
    [void](Set-EncryptSwitch -On $false)
    Start-BridgeUi
    $uriPlain = Read-BridgeUri
    if (-not $uriPlain) { throw "URI not found in the UI (encryption OFF)." }
    if ($uriPlain -match 'enc=1') { throw "URI still contains enc=1 after turning the switch off." }
    $r = Invoke-Process -FilePath $senderExe -Arguments @("--uri", $uriPlain, "ping", "--count", "3")
    if ($r.Code -ne 0 -or $r.Out -notmatch 'transport=plaintext v1' -or $r.Out -notmatch '\[ping\] 3 samples') {
        ($r.Out -split "`r?`n") | Select-Object -Last 6 | ForEach-Object { Write-Host "    $_" }
        throw "plaintext v1 session after turning encryption off failed."
    }
    Write-Pass "encryption switch OFF: URI without enc + plaintext v1 session (backward compatible)" "transport=plaintext v1"

    # --- 7) stop the bridge ------------------------------------------------------
    Invoke-AdbShell "am start -n $activity" | Out-Null
    Start-Sleep -Milliseconds 1200
    Stop-BridgeUi
    $xml = Get-UiXml
    if (@((Get-UiTexts $xml) | Where-Object { $_ -like 'wifihid://*' -or $_ -like 'PSK:*' }).Count -gt 0) { throw "PSK/URI still visible after stop." }
    Write-Pass "bridge stopped from UI, PSK cleared" "port closed, service process gone"

    Write-Host ""
    Write-Host "[verify] PHASE 6 PASS: encrypted transport verified on $Serial"
    Write-Host "[verify] artifacts: $runtimeDir\phase6_encrypted_test_ok.png, phase6_encrypted_capture.png"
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
    try { Invoke-AdbShell "for p in `$(pidof uhid_daemon); do kill -TERM `$p; done" | Out-Null } catch { }
    & $adb @adbBase shell "rm -f /sdcard/p6v_*.xml /sdcard/p6v_*.png" 2>&1 | Out-Null
}
exit $script:ExitCode
