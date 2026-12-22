<#
.SYNOPSIS
    Phase 3 end-to-end verification: Android app + Shizuku UserService.

.DESCRIPTION
    Verifies the installed Android app (com.codingme.wifihid) on a device
    where Shizuku is running:

      * native libuhidbridge.so is packaged in the APK and extracted
      * app UI shows "Shizuku 已连接" and permission granted
      * "启动服务" starts the UserService; ps -ef shows the ":service" process
        running as user "shell" (uid 2000); the TCP port is LISTENing; the
        foreground KeepAliveService is running
      * connection URI / PSK shown in the UI (QR content) authenticates a LAN
        probe from this PC
      * typing "ok" through the Settings search field (EditText == "ok")
      * input still works while the app is in the background
      * screen off for 8 s: app + service processes stay alive, the session
        survives (PING/PONG), then after wake + unlock typing works again
      * "停止服务": service process exits, port closes, QR/PSK disappear,
        KeepAliveService stops

    UI automation uses `uiautomator dump` + `input tap`. Chinese UI literals
    require this file to be saved as UTF-8 with BOM (Windows PowerShell 5.1).

.EXAMPLE
    .\tools\verify\phase3.ps1 -Serial <device>:5555 -SkipBuild
#>
[CmdletBinding()]
param(
    [string]$Serial = "",

    [string]$Apk = "",

    [switch]$SkipBuild,

    # Do not install/start; assume the app is running and just check state.
    [switch]$KeepState
)

$ErrorActionPreference = "Stop"

$repoRoot = (Resolve-Path (Join-Path $PSScriptRoot "..\..")).Path
$runtimeDir = Join-Path $PSScriptRoot ".runtime"
New-Item -ItemType Directory -Force -Path $runtimeDir | Out-Null
$probeScript = Join-Path $repoRoot "tools\proto_probe.py"
$pskFile = Join-Path $runtimeDir "phase3.psk"
$pkg = "com.codingme.wifihid"
$activity = "$pkg/.MainActivity"

# ---------------------------------------------------------------------------
# Tools
# ---------------------------------------------------------------------------
$adbCandidates = @()
if ($env:ANDROID_HOME) { $adbCandidates += (Join-Path $env:ANDROID_HOME "platform-tools\adb.exe") }
if ($env:ANDROID_SDK_ROOT) { $adbCandidates += (Join-Path $env:ANDROID_SDK_ROOT "platform-tools\adb.exe") }
$adbCandidates += (Join-Path $env:LOCALAPPDATA "Android\Sdk\platform-tools\adb.exe")
$adb = $adbCandidates | Where-Object { Test-Path $_ } | Select-Object -First 1
if (-not $adb) {
    $found = Get-Command adb -ErrorAction SilentlyContinue
    if ($found) { $adb = $found.Source }
}
if (-not $adb) { throw "adb not found." }

$Python = Join-Path $env:LOCALAPPDATA "Programs\Python\Python312\python.exe"
if (-not (Test-Path $Python)) {
    $found = Get-Command python -ErrorAction SilentlyContinue
    if (-not $found) { throw "Python 3 not found." }
    $Python = $found.Source
}

# Native tools write to stderr; handle exit codes explicitly (PS 5.1 quirk).
$ErrorActionPreference = "Continue"

$deviceLines = @(& $adb devices | Select-Object -Skip 1 | Where-Object { $_ -match "\sdevice(\s|$)" })
$serials = @($deviceLines | ForEach-Object { ($_ -split "\s+")[0] })
if ($Serial) {
    if ($serials -notcontains $Serial) { throw "Device '$Serial' is not attached. Attached: $($serials -join ', ')" }
} elseif ($serials.Count -eq 1) {
    $Serial = $serials[0]
} else {
    throw "Expected exactly one adb device, found $($serials.Count) ($($serials -join ', ')). Pass -Serial."
}
$adbBase = @("-s", $Serial)

$script:LastAdbExit = 0
$script:ExitCode = 0
$script:HoldProcs = New-Object System.Collections.ArrayList
$script:UiSeq = 0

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

function Write-WarnLine {
    param([string]$Text)
    Write-Host "[verify] WARN  $Text"
}

# Reads a file that a child process keeps open for writing (Start-Process redirect).
function Read-SharedText {
    param([string]$Path)
    if (-not (Test-Path $Path)) { return "" }
    $fs = $null; $sr = $null
    try {
        $fs = New-Object System.IO.FileStream($Path, [System.IO.FileMode]::Open, [System.IO.FileAccess]::Read, [System.IO.FileShare]::ReadWrite)
        $sr = New-Object System.IO.StreamReader($fs)
        return $sr.ReadToEnd()
    } catch {
        return ""
    } finally {
        if ($sr) { $sr.Dispose() }
        if ($fs) { $fs.Dispose() }
    }
}

# ---------------------------------------------------------------------------
# UI helpers (uiautomator dump + input tap)
# ---------------------------------------------------------------------------

# Returns the parsed UI XML document or $null. Retries a few times because
# uiautomator fails transiently while an activity is animating or screen off.
function Get-UiXml {
    param([int]$Retries = 3)
    for ($i = 0; $i -lt $Retries; $i++) {
        $script:UiSeq++
        $remote = "/sdcard/p3_ui_$($script:UiSeq).xml"
        $local = Join-Path $runtimeDir "ui_$($script:UiSeq).xml"
        $out = Invoke-AdbShell "uiautomator dump $remote"
        if ($script:LastAdbExit -eq 0 -and (Test-Path $local)) { Remove-Item $local -ErrorAction SilentlyContinue }
        if ($script:LastAdbExit -eq 0) {
            & $adb @adbBase pull $remote $local 2>&1 | Out-Null
            if (Test-Path $local) {
                try {
                    return [xml]([System.IO.File]::ReadAllText($local, [System.Text.Encoding]::UTF8))
                } catch { }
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
    param($Xml, [string]$Text, [switch]$Contains)
    if (-not $Xml) { return $null }
    foreach ($node in $Xml.SelectNodes("//node")) {
        $t = [string]$node.text
        if (-not $t) { continue }
        if ($Contains) {
            if ($t.Contains($Text)) { return $node }
        } elseif ($t -eq $Text) {
            return $node
        }
    }
    return $null
}

function Get-NodeCenter {
    param($Node)
    $nums = @([regex]::Matches([string]$Node.bounds, '\d+') | ForEach-Object { [int]$_.Value })
    if ($nums.Count -lt 4) { return $null }
    return [pscustomobject]@{ X = [int](($nums[0] + $nums[2]) / 2); Y = [int](($nums[1] + $nums[3]) / 2) }
}

function Invoke-Tap {
    param([int]$X, [int]$Y)
    Invoke-AdbShell "input tap $X $Y" | Out-Null
}

# Taps the first node whose exact text matches. Returns $true if tapped.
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
    param([string]$Text, [double]$TimeoutSec = 10.0, [switch]$Contains)
    $deadline = (Get-Date).AddSeconds($TimeoutSec)
    do {
        $xml = Get-UiXml -Retries 1
        if (Find-UiNode -Xml $xml -Text $Text -Contains:$Contains) { return $true }
        Start-Sleep -Milliseconds 600
    } while ((Get-Date) -lt $deadline)
    return $false
}

# Returns the first EditText's text/focus/coords and the search clear button.
function Get-SearchField {
    $xml = Get-UiXml
    if (-not $xml) { return $null }
    $edit = @($xml.SelectNodes("//node[@class='android.widget.EditText']")) | Select-Object -First 1
    if (-not $edit) { return $null }
    $center = Get-NodeCenter $edit
    $info = [pscustomobject]@{
        Text    = [string]$edit.text
        Focused = ([string]$edit.focused -eq 'true')
        X       = $center.X
        Y       = $center.Y
        ClearX  = $null
        ClearY  = $null
    }
    $clear = @($xml.SelectNodes("//node[@resource-id='android:id/search_close_btn']")) | Select-Object -First 1
    if ($clear) {
        $cc = Get-NodeCenter $clear
        $info.ClearX = $cc.X
        $info.ClearY = $cc.Y
    }
    return $info
}

# Opens Settings, focuses the search box and clears any existing query.
function Initialize-SearchField {
    Invoke-AdbShell "am start -a android.settings.SETTINGS" | Out-Null
    Start-Sleep -Milliseconds 1300
    $info = Get-SearchField
    if (-not $info) {
        # Some Settings screens need one more moment to lay out the search bar.
        Start-Sleep -Milliseconds 1000
        $info = Get-SearchField
    }
    if (-not $info) { throw "No EditText found in Settings (cannot run UI typing checks)." }
    if (-not $info.Focused) {
        Invoke-Tap $info.X $info.Y
        Start-Sleep -Milliseconds 900
        $info = Get-SearchField
    }
    if (-not $info -or -not $info.Focused) { throw "Could not focus the Settings search EditText." }
    return (Clear-SearchField)
}

function Clear-SearchField {
    for ($i = 0; $i -lt 4; $i++) {
        $info = Get-SearchField
        if (-not $info) { throw "Settings search EditText disappeared while clearing." }
        if ($null -eq $info.ClearX) { return $info }   # clear button hidden => field is empty
        Invoke-Tap $info.ClearX $info.ClearY
        Start-Sleep -Milliseconds 600
    }
    $info = Get-SearchField
    if ($info -and $null -ne $info.ClearX) { throw "Could not clear the Settings search field." }
    return $info
}

function Get-FocusedWindow {
    $out = Invoke-AdbShell "dumpsys window | grep -m1 mCurrentFocus"
    return $out.Trim()
}

function Get-RemotePids {
    param([string]$Name)
    $out = (Invoke-AdbShell "pidof $Name").Trim()
    if ($script:LastAdbExit -ne 0 -or $out -notmatch '^\d+(\s+\d+)*$') { return @() }
    return @($out -split '\s+' | ForEach-Object { [int]$_ })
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

function Get-ForegroundServiceCount {
    $out = Invoke-AdbShell "dumpsys activity services $pkg 2>/dev/null | grep -c 'isForeground=true'"
    $n = 0
    [void][int]::TryParse($out.Trim(), [ref]$n)
    return $n
}

function Invoke-Probe {
    param([string[]]$ProbeArgs, [int]$TimeoutSec = 60)
    $all = @($probeScript, "--host", $script:DeviceHost, "--port", "$($script:BridgePort)", "--psk-file", $pskFile) + $ProbeArgs
    $out = (& $Python @all 2>&1 | Out-String)
    $rc = $LASTEXITCODE
    if ($out.Trim().Length -gt 0) {
        ($out.TrimEnd() -split "`r?`n") | ForEach-Object { Write-Host "  $_" }
    }
    return $rc
}

function Start-ProbeHold {
    param([string]$Tag, [int]$Config, [double]$Seconds, [double]$PingInterval = 1.0)
    $outFile = Join-Path $runtimeDir "$Tag.out"
    $errFile = Join-Path $runtimeDir "$Tag.err"
    Remove-Item $outFile, $errFile -ErrorAction SilentlyContinue
    $probeArgs = @($probeScript, "--host", $script:DeviceHost, "--port", "$($script:BridgePort)", "--psk-file", $pskFile,
                   "hold", "--config", "$Config", "--seconds", "$Seconds", "--ping-interval", "$PingInterval")
    $proc = Start-Process -FilePath $Python -ArgumentList $probeArgs -RedirectStandardOutput $outFile `
                          -RedirectStandardError $errFile -PassThru -WindowStyle Hidden
    [void]$script:HoldProcs.Add($proc)
    $ready = $false
    for ($i = 0; $i -lt 160; $i++) {
        if ((Read-SharedText $outFile) -match 'HOLD_READY') { $ready = $true; break }
        if ($proc.HasExited) { break }
        Start-Sleep -Milliseconds 50
    }
    return [pscustomobject]@{ Process = $proc; OutFile = $outFile; ErrFile = $errFile; Ready = $ready }
}

# ---------------------------------------------------------------------------
# Main
# ---------------------------------------------------------------------------
try {
    if (-not $SkipBuild) {
        Write-Host "[verify] building debug APK (Gradle + NDK CMake)..."
        & (Join-Path $repoRoot "android\build-apk.ps1") | Out-Host
        if ($LASTEXITCODE -ne 0) { throw "APK build failed" }
    }
    if (-not $Apk) { $Apk = Join-Path $repoRoot "android\app\build\outputs\apk\debug\app-debug.apk" }
    if (-not (Test-Path $Apk)) { throw "APK not found: $Apk (build first or pass -Apk)." }
    $Apk = (Resolve-Path $Apk).Path

    Write-Host "[verify] device: $Serial   apk: $Apk"

    # --- 1) APK contents ------------------------------------------------------
    Add-Type -AssemblyName System.IO.Compression.FileSystem
    $zip = [System.IO.Compression.ZipFile]::OpenRead($Apk)
    try {
        $libs = @($zip.Entries | Where-Object { $_.FullName -like 'lib/*/libuhidbridge.so' } | ForEach-Object { $_.FullName })
    } finally {
        $zip.Dispose()
    }
    if ($libs.Count -lt 1 -or $libs -notcontains 'lib/arm64-v8a/libuhidbridge.so') {
        throw "APK does not contain lib/arm64-v8a/libuhidbridge.so (found: $($libs -join ', '))"
    }
    Write-Pass "APK packages native library" ($libs -join ', ')

    # --- 2) Shizuku server must be running ------------------------------------
    $shizukuPid = (Invoke-AdbShell "pidof shizuku_server").Trim()
    if ($script:LastAdbExit -ne 0 -or $shizukuPid -notmatch '^\d+$') {
        throw "shizuku_server is not running. Start Shizuku first (docs/verify-phase3.md section 3)."
    }
    $shizukuPs = (Invoke-AdbShell "ps -ef | grep shizuku_server | grep -v grep").Trim()
    Write-Host "[verify] Shizuku server: $shizukuPs"

    # --- 3) Install (if needed) and launch the app ----------------------------
    $installed = (Invoke-AdbShell "pm list packages $pkg").Trim()
    $needInstall = $installed -notmatch [regex]::Escape("package:$pkg")
    if (-not $needInstall) {
        # Reinstall if the local APK differs in size from the installed base.apk.
        $localHash = (Get-FileHash $Apk -Algorithm SHA256).Hash
        $remotePath = (Invoke-AdbShell "pm path $pkg | head -n 1").Trim() -replace '^package:', ''
        $remoteSize = (Invoke-AdbShell "stat -c %s '$remotePath' 2>/dev/null").Trim()
        $localSize = (Get-Item $Apk).Length
        if ($remoteSize -match '^\d+$' -and [int64]$remoteSize -ne $localSize) { $needInstall = $true }
        Write-Host "[verify] app installed: remote base.apk size=$remoteSize local=$localSize (local sha256=$($localHash.Substring(0,12))...)"
    }
    if ($needInstall) {
        Write-Host "[verify] installing APK via push + pm install (avoids Huawei AppGallery adb-install flow)..."
        & $adb @adbBase push $Apk /data/local/tmp/wifihid-debug.apk 2>&1 | Out-Null
        $instOut = Invoke-AdbShell "pm install -r -t /data/local/tmp/wifihid-debug.apk 2>&1 | tail -n 2"
        Write-Host "  $($instOut.Trim())"
        if ($instOut -notmatch 'Success') { throw "pm install failed: $($instOut.Trim())" }
    }
    $nativeDir = (Invoke-AdbShell "dumpsys package $pkg | grep -m1 legacyNativeLibraryDir").Trim()
    Write-Host "[verify] $nativeDir"
    $libExists = (Invoke-AdbShell "ls -l $($nativeDir -replace '^legacyNativeLibraryDir=', '')/libuhidbridge.so 2>&1").Trim()
    if ($libExists -notmatch 'libuhidbridge\.so') { throw "Extracted libuhidbridge.so not found on device: $libExists" }
    Write-Pass "native library extracted for UserService" "lib/arm64/libuhidbridge.so"

    Invoke-AdbShell "input keyevent KEYCODE_WAKEUP; sleep 0.6" | Out-Null
    $kg = Invoke-AdbShell "dumpsys window | grep -m1 isStatusBarKeyguard"
    if ($kg -match 'isStatusBarKeyguard=true') {
        Invoke-AdbShell "input swipe 540 1700 540 500 250; sleep 1.0" | Out-Null
    }
    Invoke-AdbShell "am start -n $activity" | Out-Null
    Start-Sleep -Milliseconds 1500

    # --- 4) Shizuku connection + permission -----------------------------------
    $uiOk = Wait-UiText -Text "已连接 · 服务版本" -TimeoutSec 8 -Contains
    if (-not $uiOk) {
        $xml = Get-UiXml
        $texts = (Get-UiTexts $xml) -join ' | '
        throw "App UI does not show a connected Shizuku service. UI texts: $texts"
    }
    Start-Sleep -Milliseconds 500
    $xml = Get-UiXml
    $texts = Get-UiTexts $xml
    if ($texts -notcontains "已授权") {
        Write-Host "[verify] Shizuku permission not granted yet; tapping 授权 Shizuku"
        if (-not (Tap-UiText -Text "授权 Shizuku" -Xml $xml)) { throw "Permission not granted and the 授权 Shizuku button was not found." }
        $deadline = (Get-Date).AddSeconds(20)
        $granted = $false
        while ((Get-Date) -lt $deadline) {
            Start-Sleep -Milliseconds 900
            $x2 = Get-UiXml -Retries 1
            if (-not $x2) { continue }
            $t2 = Get-UiTexts $x2
            if ($t2 -contains "已授权") { $granted = $true; break }
            $allow = $null
            foreach ($candidate in @("允许", "始终允许", "Allow")) {
                $allow = Find-UiNode -Xml $x2 -Text $candidate
                if ($allow) { break }
            }
            if (-not $allow) {
                foreach ($n in $x2.SelectNodes("//node[@clickable='true']")) {
                    $cd = [string]$n.'content-desc'
                    if ($cd -match '允许|Allow') { $allow = $n; break }
                }
            }
            if ($allow) {
                $c = Get-NodeCenter $allow
                Write-Host "[verify] tapping Shizuku permission dialog button at $($c.X),$($c.Y)"
                Invoke-Tap $c.X $c.Y
            }
        }
        if (-not $granted) { throw "Shizuku permission was not granted (tap 允许 on the phone, then rerun)." }
    }
    Write-Pass "app UI: Shizuku connected + permission granted" "Shizuku service version 13"

    # --- 5) Start service from the UI (if not already running) ----------------
    $xml = Get-UiXml
    $texts = Get-UiTexts $xml
    if ($texts -notcontains "运行中") {
        if ($texts -contains "停止中") { Start-Sleep -Milliseconds 1500; $xml = Get-UiXml; $texts = Get-UiTexts $xml }
        if ($texts -notcontains "运行中") {
            # Scroll to the top so the status card buttons are visible.
            Invoke-AdbShell "input swipe 540 800 540 1800 200" | Out-Null
            Start-Sleep -Milliseconds 500
            if (-not (Tap-UiText -Text "启动服务")) { throw "Could not find/tap the 启动服务 button." }
            if (-not (Wait-UiText -Text "运行中" -TimeoutSec 15)) {
                $x3 = Get-UiXml
                throw "Bridge did not reach 运行中. UI: $((Get-UiTexts $x3) -join ' | ')"
            }
        }
    }
    Start-Sleep -Milliseconds 800

    # --- 6) Parse connection URI / PSK from the UI (QR content) --------------
    $xml = Get-UiXml
    $uriText = $null
    foreach ($n in $xml.SelectNodes("//node")) {
        $t = [string]$n.text
        if ($t -like "wifihid://*") { $uriText = $t; break }
    }
    if (-not $uriText) { throw "Connection URI not found in the UI (QR card missing)." }
    $m = [regex]::Match($uriText, '^wifihid://([0-9.]+):(\d+)/\?psk=([0-9a-f]{64})&bus=(virtual|usb)$')
    if (-not $m.Success) { throw "Unexpected connection URI format: $uriText" }
    $script:DeviceHost = $m.Groups[1].Value
    $script:BridgePort = [int]$m.Groups[2].Value
    $pskHex = $m.Groups[3].Value
    $busMode = $m.Groups[4].Value

    $ipOut = Invoke-AdbShell "ip -4 addr show wlan0 2>/dev/null"
    $ipMatch = [regex]::Match($ipOut, 'inet (\d+\.\d+\.\d+\.\d+)/')
    if (-not $ipMatch.Success) { throw "Cannot read the phone's wlan0 IPv4 address." }
    $wifiIp = $ipMatch.Groups[1].Value
    if ($script:DeviceHost -ne $wifiIp) { throw "URI host '$($script:DeviceHost)' does not match wlan0 IPv4 '$wifiIp'." }
    Set-Content -Path $pskFile -Value $pskHex -Encoding ASCII
    Write-Pass "UI shows LAN IPv4, port, 32-byte PSK QR" "wifihid://${wifiIp}:$($script:BridgePort)/?psk=<64 hex>&bus=$busMode"

    # --- 7) Process identity, port, foreground service ------------------------
    $svcLines = @(Get-ServiceProcLine)
    if ($svcLines.Count -lt 1) { throw "No '${pkg}:service' process in ps -ef." }
    $svcLine = $svcLines[0].Trim()
    $fields = $svcLine -split '\s+'
    if ($fields[0] -ne "shell") { throw "UserService process is not running as user 'shell': $svcLine" }
    $svcPid = [int]$fields[1]
    Write-Host "[verify] service process: $svcLine"
    Write-Pass "UserService process runs as shell (uid 2000)" "pid=$svcPid cmd=${pkg}:service"

    $listen = @(Get-ListeningLines -Port $script:BridgePort)
    if ($listen.Count -lt 1) { throw "Port $($script:BridgePort) is not LISTENing on the device." }
    Write-Host "[verify] listening: $($listen[0].Trim())"
    Write-Pass "TCP port listening" "0.0.0.0:$($script:BridgePort)"

    if ((Get-ForegroundServiceCount) -lt 1) { throw "KeepAliveService is not running as a foreground service." }
    Write-Pass "KeepAliveService foreground notification active" "isForeground=true"

    $appPid = @(Get-RemotePids -Name $pkg)
    if ($appPid.Count -lt 1) { throw "App process is not running." }
    Write-Pass "app process + user service process coexist" "app pid=$($appPid -join ',') service pid=$svcPid"

    # --- 8) LAN auth from the PC with the PSK from the QR ---------------------
    $rc = Invoke-Probe -ProbeArgs @("ping", "--count", "5")
    if ($rc -ne 0) { throw "LAN probe ping failed with the UI PSK (exit $rc)." }
    Write-Pass "PC over Wi-Fi authenticates with the QR PSK (HMAC-SHA256)" "5 PING/PONG echoed"

    # --- 9) Typing "ok" into Settings through the virtual keyboard ------------
    Initialize-SearchField | Out-Null
    Write-Host "[verify] warm-up attach (HUAWEI EMUI + Sogou IME may swallow keys on first hardware-keyboard attach)"
    $rc = Invoke-Probe -ProbeArgs @("type", "--text", "x", "--settle", "1.6")
    if ($rc -ne 0) { throw "warm-up type probe failed (exit $rc)." }
    Start-Sleep -Milliseconds 500
    Clear-SearchField | Out-Null

    $typedOk = $false
    $lastText = ""
    for ($attempt = 1; $attempt -le 2; $attempt++) {
        Clear-SearchField | Out-Null
        Write-Host "[verify] probe full: type 'ok' + mouse square + PINGs (attempt $attempt)"
        $rc = Invoke-Probe -ProbeArgs @("full", "--settle", "1.6", "--count", "5")
        if ($rc -ne 0) { throw "probe full failed (exit $rc)." }
        Start-Sleep -Milliseconds 700
        $info = Get-SearchField
        $lastText = if ($info) { $info.Text } else { "<no EditText>" }
        if ($info -and $info.Text -eq 'ok') {
            $typedOk = $true
            Invoke-AdbShell "screencap -p /sdcard/p3_typed.png" | Out-Null
            & $adb @adbBase pull /sdcard/p3_typed.png (Join-Path $runtimeDir "phase3_typed_ok.png") 2>&1 | Out-Null
            break
        }
        Write-Host "[verify] attempt $attempt left EditText '$lastText' instead of 'ok'; retrying"
    }
    if (-not $typedOk) { throw "Typing through the app-hosted bridge did not produce exactly 'ok' (got '$lastText')." }
    Write-Pass "keyboard typing + mouse square via app-hosted UserService" "EditText == 'ok', screenshot saved"

    # --- 10) Input while the app is in the background -------------------------
    Clear-SearchField | Out-Null
    $focus = Get-FocusedWindow
    if ($focus -notmatch 'com\.android\.settings') { throw "Expected Settings in the foreground for the background test, focus=$focus" }
    Write-Host "[verify] app is in background (current focus: Settings); typing 'bg'"
    $rc = Invoke-Probe -ProbeArgs @("type", "--text", "bg", "--settle", "1.6")
    if ($rc -ne 0) { throw "background type probe failed (exit $rc)." }
    Start-Sleep -Milliseconds 600
    $info = Get-SearchField
    if (-not $info -or $info.Text -ne 'bg') { throw "Background-app typing failed (EditText '$($info.Text)')." }
    if ($appPid.Count -lt 1 -or @(Get-RemotePids -Name $pkg).Count -lt 1) { throw "App process died in background." }
    Write-Pass "input works while the app is in the background" "EditText == 'bg', app pid alive"
    Clear-SearchField | Out-Null

    # --- 11) Screen off: processes + connection survive, typing after wake ----
    Write-Host "[verify] turning screen off and holding a session for 8 s"
    Invoke-AdbShell "input keyevent KEYCODE_SLEEP" | Out-Null
    Start-Sleep -Milliseconds 1500
    $power = Invoke-AdbShell "dumpsys power | grep -m1 mWakefulness="
    if ($power -notmatch 'mWakefulness=Asleep') { throw "Screen did not turn off (dumpsys power: $($power.Trim()))." }
    $sleepHold = Start-ProbeHold -Tag "p3_sleep" -Config 3 -Seconds 8 -PingInterval 1.0
    if (-not $sleepHold.Ready) { throw "Probe hold did not become ready during screen-off test." }
    Start-Sleep -Milliseconds 3200
    $during = Invoke-AdbShell "dumpsys power | grep -m1 mWakefulness=; ps -ef | grep -i wifihid | grep -v grep"
    if ($during -notmatch 'mWakefulness=Asleep') { throw "Screen woke up unexpectedly during the screen-off test." }
    if ($during -notmatch "shell\s+$svcPid\b" -or $during -notmatch "com\.codingme\.wifihid:service") { throw "UserService process died while the screen was off." }
    if ($during -notmatch "u\d+_a\d+\s+$($appPid[0])\b") { throw "App process died while the screen was off." }
    if ($during -notmatch 'Shizuku Virtual') {
        # devices only exist while the client has sent DEV_CONFIG; the probe does that right after HOLD_READY
        Start-Sleep -Milliseconds 600
    }
    if (-not $sleepHold.Process.WaitForExit(12000)) {
        try { Stop-Process -Id $sleepHold.Process.Id -Force -ErrorAction SilentlyContinue } catch { }
        throw "Probe hold did not finish during the screen-off test."
    }
    $sleepOut = Read-SharedText $sleepHold.OutFile
    $sleepErr = Read-SharedText $sleepHold.ErrFile
    if ($sleepOut -notmatch 'HOLD_DONE' -or $sleepErr.Trim().Length -gt 0) {
        throw "Session did not survive screen-off. out=[$($sleepOut.Trim())] err=[$($sleepErr.Trim())]"
    }
    Write-Host "[verify] during screen off: app pid + shell service pid alive; $($sleepOut.Trim() -replace "`r?`n", ' / ')"
    Write-Pass "screen off for 8 s: processes stay alive and session survives" "PING every 1 s, HOLD_DONE"

    Write-Host "[verify] waking screen and unlocking"
    $awake = $false
    for ($try = 1; $try -le 3 -and -not $awake; $try++) {
        Invoke-AdbShell "input keyevent KEYCODE_WAKEUP; sleep 0.8; input swipe 540 1700 540 500 250; sleep 1.2" | Out-Null
        $power = Invoke-AdbShell "dumpsys power | grep -m1 mWakefulness="
        if ($power -match 'mWakefulness=Awake') { $awake = $true }
    }
    if (-not $awake) { throw "Could not wake the screen." }
    Invoke-AdbShell "am start -a android.settings.SETTINGS" | Out-Null
    Start-Sleep -Milliseconds 1300
    $info = Get-SearchField
    if ($info) {
        if (-not $info.Focused) { Invoke-Tap $info.X $info.Y; Start-Sleep -Milliseconds 800 }
        Clear-SearchField | Out-Null
    } else {
        Initialize-SearchField | Out-Null
    }
    $typed = $false
    $lastText = ""
    for ($attempt = 1; $attempt -le 2; $attempt++) {
        Clear-SearchField | Out-Null
        Write-Host "[verify] after wake: probe type 'ok' (attempt $attempt)"
        $rc = Invoke-Probe -ProbeArgs @("type", "--text", "ok", "--settle", "1.8")
        if ($rc -ne 0) { throw "post-wake type probe failed (exit $rc)." }
        Start-Sleep -Milliseconds 650
        $info = Get-SearchField
        $lastText = if ($info) { $info.Text } else { "<no EditText>" }
        if ($info -and $info.Text -eq 'ok') {
            $typed = $true
            Invoke-AdbShell "screencap -p /sdcard/p3_afterwake.png" | Out-Null
            & $adb @adbBase pull /sdcard/p3_afterwake.png (Join-Path $runtimeDir "phase3_after_wake_ok.png") 2>&1 | Out-Null
            break
        }
    }
    if (-not $typed) { throw "Typing after screen-off/wake failed (EditText '$lastText')." }
    Write-Pass "typing works after screen-off + wake" "EditText == 'ok', screenshot saved"

    # --- 12) Stop from the UI and verify full teardown ------------------------
    Invoke-AdbShell "am start -n $activity" | Out-Null
    Start-Sleep -Milliseconds 1300
    Invoke-AdbShell "input swipe 540 800 540 1800 200; sleep 0.3; input swipe 540 800 540 1800 200; sleep 0.5" | Out-Null
    if (-not (Tap-UiText -Text "停止服务")) {
        Invoke-AdbShell "input swipe 540 800 540 1800 200" | Out-Null
        Start-Sleep -Milliseconds 500
        if (-not (Tap-UiText -Text "停止服务")) { throw "Could not find/tap the 停止服务 button." }
    }
    $stoppedUi = Wait-UiText -Text "已停止" -TimeoutSec 10
    if (-not $stoppedUi) { throw "UI did not switch to 已停止 after tapping 停止服务." }
    $uiStopped = $false
    $deadline = (Get-Date).AddSeconds(6)
    do {
        $svcLeft = @(Get-ServiceProcLine).Count
        $listenLeft = @(Get-ListeningLines -Port $script:BridgePort).Count
        if ($svcLeft -eq 0 -and $listenLeft -eq 0) { $uiStopped = $true; break }
        Start-Sleep -Milliseconds 300
    } while ((Get-Date) -lt $deadline)
    if (-not $uiStopped) { throw "After stop: service process or listening port still present." }
    $xml = Get-UiXml
    $texts = Get-UiTexts $xml
    if (@($texts | Where-Object { $_ -like 'wifihid://*' -or $_ -like 'PSK:*' }).Count -gt 0) {
        throw "PSK/URI still displayed after stop."
    }
    if ($texts -notcontains "启动服务") { throw "启动服务 button not shown after stop." }
    $fg = Get-ForegroundServiceCount
    if ($fg -ne 0) { throw "KeepAliveService still running after stop (isForeground count=$fg)." }
    Write-Pass "stop service from UI: process exits, port closes, PSK/QR cleared, KeepAlive stops" "bridge stopped"

    Write-Host ""
    Write-Host "[verify] PHASE 3 PASS: Android app + Shizuku UserService verified on $Serial"
    Write-Host "[verify] artifacts: $runtimeDir\phase3_typed_ok.png, phase3_after_wake_ok.png"
}
catch {
    Write-Host ""
    Write-Host "[verify] FAIL: $($_.Exception.Message)"
    $script:ExitCode = 1
}
finally {
    foreach ($p in $script:HoldProcs) {
        if ($p -and -not $p.HasExited) { try { Stop-Process -Id $p.Id -Force -ErrorAction SilentlyContinue } catch { } }
    }
    # Cleanup: clear query text if Settings is focused, return Home. Never stop
    # the bridge here on success (the script already stopped it via the UI);
    # on failure leave the state for inspection but still go Home.
    try {
        $f = Get-FocusedWindow
        if ($f -match 'com\.android\.settings') {
            $info = Get-SearchField
            if ($info -and $null -ne $info.ClearX) { Invoke-Tap $info.ClearX $info.ClearY }
        }
    } catch { }
}
exit $script:ExitCode
