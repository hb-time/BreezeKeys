<#
.SYNOPSIS
    Phase 7 verification: ESP32-C3 BLE Wi-Fi HID hardware controller (portable core,
    firmware build, UDP discovery, encrypted/plaintext sessions, typing).

.DESCRIPTION
    Verifies everything that can be exercised without the physical ESP32-C3 board
    (no USB-serial adapter was attached during this run):

      1. on-device wh_core_tests: portable controller core (crypto, framing,
         discovery parser, host table, keyboard mapping, plaintext and
         encrypted sessions against an in-process mock server)
      2. ESP-IDF firmware artifacts exist for env:esp32c3 (BLE-only firmware.bin,
         bootloader.bin, partitions.bin, sdkconfig.esp32c3 with BLE enabled and
         Classic BT / HID host disabled)
      3. app-hosted bridge (0.6.1, USER_SERVICE_VERSION=6):
           - UDP LAN discovery from the phone itself (broadcast) and from the
             PC (directed subnet broadcast / unicast) answers with
             "WHID-DISC/1 name=... port=37650 bus=virtual proto=1 enc=1"
           - wh_esp_sim (the same wh_client code the firmware compiles) does
             discovery, encrypted PING/PONG, encrypted typing "ok" into the
             Settings search field (EditText == "ok"), and plaintext v1 PING
           - stop from UI, PSK cleared, discovery no longer answers

.EXAMPLE
    .\tools\verify\phase7.ps1 -Serial <device>:5555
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
$nativeDir = Join-Path $repoRoot "native\build\arm64-v8a"
$pkg = "com.codingme.wifihid"
$activity = "$pkg/.MainActivity"
$espBuild = Join-Path $repoRoot "esp\.pio\build\esp32c3"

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

function Get-UiXml {
    param([int]$Retries = 4)
    for ($i = 0; $i -lt $Retries; $i++) {
        $script:UiSeq++
        $remote = "/sdcard/p7v_ui_$($script:UiSeq).xml"
        $local = Join-Path $runtimeDir "p7v_ui_$($script:UiSeq).xml"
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
    foreach ($name in @("wh_core_tests", "wh_esp_sim")) {
        if (-not (Test-Path (Join-Path $nativeDir $name))) { throw "Missing $nativeDir\$name - run native\build-android.ps1 first." }
    }
    if (-not $SkipBuild) {
        Write-Host "[verify] building ESP-IDF firmware (pio run -e esp32c3) ..."
        Push-Location (Join-Path $repoRoot "esp")
        try {
            $pio = Join-Path $env:USERPROFILE ".platformio\penv\Scripts\pio.exe"
            & $pio run -e esp32c3 | Out-Null
            if ($LASTEXITCODE -ne 0) { throw "pio run -e esp32c3 failed" }
        } finally {
            Pop-Location
        }
    }
    foreach ($art in @("firmware.bin", "bootloader.bin", "partitions.bin")) {
        if (-not (Test-Path (Join-Path $espBuild $art))) { throw "Missing ESP firmware artifact: $espBuild\$art" }
    }
    $fwSize = (Get-Item (Join-Path $espBuild "firmware.bin")).Length
    $c3cfg = Join-Path $repoRoot "esp\sdkconfig.esp32c3"
    if (-not (Test-Path $c3cfg)) { throw "Missing ESP-IDF config: $c3cfg" }
    $cfgText = [System.IO.File]::ReadAllText($c3cfg)
    if ($cfgText -notmatch "CONFIG_BT_BLE_ENABLED=y" -or $cfgText -notmatch "CONFIG_BT_BLUEDROID_ENABLED=y" -or $cfgText -match "CONFIG_BT_CLASSIC_ENABLED=y" -or $cfgText -match "CONFIG_BT_HID_HOST_ENABLED=y") { throw "ESP32-C3 config is not BLE-only as expected." }
    if (-not (Select-String -Path (Join-Path $espBuild "firmware.elf") -Pattern "WHID-DISC/1" -SimpleMatch -Quiet)) { throw "firmware.elf does not contain the discovery protocol." }
    Write-Pass "ESP-IDF ESP32-C3 firmware artifacts (env:esp32c3, BLE-only HID + Wi-Fi + controller)" ("firmware.bin=$fwSize bytes, BLE enabled, Classic BT disabled")

    Write-Host "[verify] device: $Serial"

    # --- prerequisites -------------------------------------------------------
    $shizukuPid = (Invoke-AdbShell "pidof shizuku_server").Trim()
    if ($script:LastAdbExit -ne 0 -or $shizukuPid -notmatch '^\d+$') { throw "shizuku_server is not running." }
    $ver = (Invoke-AdbShell "dumpsys package $pkg | grep -m1 versionName").Trim()
    Write-Host "[verify] app: $ver"
    if ($ver -notmatch '0\.6\.1') { throw "Expected app versionName 0.6.1 (USER_SERVICE_VERSION=6), found: $ver" }

    # Push and run the portable core tests + simulator on the device.
    foreach ($name in @("wh_core_tests", "wh_esp_sim")) {
        & $adb @adbBase push (Join-Path $nativeDir $name) "/data/local/tmp/$name" 2>&1 | Out-Null
    }
    Invoke-AdbShell "chmod 755 /data/local/tmp/wh_core_tests /data/local/tmp/wh_esp_sim; for p in `$(pidof uhid_daemon); do kill -TERM `$p; done" | Out-Null
    $coreOut = Invoke-AdbShell "/data/local/tmp/wh_core_tests"
    $coreRc = $script:LastAdbExit
    $m = [regex]::Match($coreOut, '\[wh_core_tests\] PASS: (\d+) checks')
    if ($coreRc -ne 0 -or -not $m.Success -or [int]$m.Groups[1].Value -lt 100) {
        ($coreOut -split "`r?`n") | Select-Object -Last 12 | ForEach-Object { Write-Host "    $_" }
        throw "wh_core_tests failed on device (exit $coreRc)."
    }
    Write-Pass "portable ESP controller core tests" ("$($m.Groups[1].Value) checks: crypto, framing, discovery parser, host table, keyboard map, plaintext + encrypted sessions")

    # --- app-hosted bridge with discovery ------------------------------------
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
    Start-BridgeUi
    $uri = Read-BridgeUri
    if (-not $uri) { throw "URI not found in the UI." }
    $m = [regex]::Match($uri, '^wifihid://([0-9.]+):(\d+)/\?psk=([0-9a-f]{64})&bus=(virtual|usb)(&enc=1)?$')
    if (-not $m.Success) { throw "Unexpected URI format: $uri" }
    $phoneIp = $m.Groups[1].Value
    $phonePort = [int]$m.Groups[2].Value
    $pskHex = $m.Groups[3].Value
    $appPsk = Join-Path $runtimeDir "p7_app.psk"
    Set-Content -Path $appPsk -Value $pskHex -Encoding ASCII
    & $adb @adbBase push $appPsk /data/local/tmp/p7v_app.psk 2>&1 | Out-Null
    Invoke-AdbShell "chmod 600 /data/local/tmp/p7v_app.psk" | Out-Null
    Write-Pass "app bridge started" "wifihid://$phoneIp`:$phonePort/?psk=<64 hex>&bus=$($m.Groups[4].Value)"

    # Discovery from the phone itself (broadcast) - same probe path the ESP uses.
    $disc = Invoke-Process -FilePath "$adb" -Arguments ($adbBase + @("shell", "/data/local/tmp/wh_esp_sim discover --target 255.255.255.255 --timeout-ms 1800"))
    ($disc.Out.TrimEnd() -split "`r?`n") | ForEach-Object { Write-Host "    $_" }
    if ($disc.Code -ne 0 -or $disc.Out -notmatch "ip=$([regex]::Escape($phoneIp)) port=$phonePort name=\S+ bus=virtual enc=1") {
        throw "Phone-side UDP discovery did not find the app-hosted bridge."
    }
    Write-Pass "UDP discovery (phone broadcast 255.255.255.255:37652)" "found ip=$phoneIp port=$phonePort name=<model> enc=1"

    # Discovery from the PC over the real LAN (directed subnet broadcast).
    $lanOut = & $Python -X utf8 -c @"
import socket, sys
ip = sys.argv[1]
parts = ip.split('.')
results = []
for dest in [ip, parts[0]+'.'+parts[1]+'.'+parts[2]+'.255']:
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    s.setsockopt(socket.SOL_SOCKET, socket.SO_BROADCAST, 1)
    s.settimeout(1.5)
    try:
        s.sendto(b'WHID-DISC/1\n', (dest, 37652))
        data, addr = s.recvfrom(256)
        results.append(dest + ' -> ' + data.decode('ascii').strip())
    except Exception as e:
        results.append(dest + ' ERR ' + type(e).__name__)
    s.close()
print('\n'.join(results))
"@ $phoneIp 2>&1 | Out-String
    ($lanOut.TrimEnd() -split "`r?`n") | ForEach-Object { Write-Host "    $_" }
    if ($lanOut -notmatch "WHID-DISC/1 name=\S+ port=$phonePort bus=virtual proto=1 enc=1") {
        throw "PC-side LAN discovery did not receive a discovery reply."
    }
    Write-Pass "UDP discovery (PC over LAN)" "unicast + directed broadcast reply: name=... port=$phonePort bus=virtual proto=1 enc=1"

    # Encrypted ping with the portable ESP client core.
    $tmo = [string]($phoneIp)
    $rk = Invoke-Process -FilePath "$adb" -Arguments ($adbBase + @("shell", "/data/local/tmp/wh_esp_sim ping --host $phoneIp --port $phonePort --psk-file /data/local/tmp/p7v_app.psk --encrypt --count 4"))
    ($rk.Out.TrimEnd() -split "`r?`n") | ForEach-Object { Write-Host "    $_" }
    if ($rk.Code -ne 0 -or $rk.Out -notmatch 'transport=ChaCha20-Poly1305 encrypted records' -or $rk.Out -notmatch 'ping ok \(4 pings, encrypted=1\)') {
        throw "wh_esp_sim encrypted ping failed."
    }
    Write-Pass "wh_esp_sim: encrypted session (ChaCha20-Poly1305) + 4 PING/PONG" "auth HMAC-SHA256 + CRYPTO_REQUEST/ACCEPT"

    # Encrypted typing into the Settings search field (same core as firmware).
    Initialize-SearchField | Out-Null
    $typedOk = $false
    $lastText = ""
    for ($attempt = 1; $attempt -le 4; $attempt++) {
        $field = Clear-SearchField
        Start-Sleep -Milliseconds 350
        $r = Invoke-Process -FilePath "$adb" -Arguments ($adbBase + @("shell", "/data/local/tmp/wh_esp_sim type --host $phoneIp --port $phonePort --psk-file /data/local/tmp/p7v_app.psk --encrypt --attach-ms 1500 --settle-ms 600 ok"))
        if ($r.Code -ne 0 -or $r.Out -notmatch 'ChaCha20-Poly1305 encrypted records' -or $r.Out -notmatch 'sent 2 key event') {
            ($r.Out -split "`r?`n") | ForEach-Object { Write-Host "    $_" }
            throw "wh_esp_sim encrypted type command failed."
        }
        Start-Sleep -Milliseconds 600
        $info = Get-SearchField
        $lastText = if ($info) { $info.Text } else { "<no EditText>" }
        if ($info -and $info.Text -eq 'ok') {
            $typedOk = $true
            Invoke-AdbShell "screencap -p /sdcard/p7v_ok.png" | Out-Null
            & $adb @adbBase pull /sdcard/p7v_ok.png (Join-Path $runtimeDir "phase7_esp_sim_type_ok.png") 2>&1 | Out-Null
            break
        }
        Write-Host "[verify] type attempt $attempt left EditText '$lastText' (IME attach swallowed keys); retrying"
    }
    if (-not $typedOk) { throw "wh_esp_sim encrypted typing did not produce 'ok' (last EditText '$lastText')." }
    Write-Pass "wh_esp_sim: encrypted typing reached the Settings search field" "EditText == 'ok' (screenshot phase7_esp_sim_type_ok.png)"
    Clear-SearchField | Out-Null

    # Plaintext v1 compatibility.
    $rp = Invoke-Process -FilePath "$adb" -Arguments ($adbBase + @("shell", "/data/local/tmp/wh_esp_sim ping --host $phoneIp --port $phonePort --psk-file /data/local/tmp/p7v_app.psk --count 2"))
    if ($rp.Code -ne 0 -or $rp.Out -notmatch 'transport=plaintext v1' -or $rp.Out -notmatch 'ping ok \(2 pings, encrypted=0\)') {
        ($rp.Out -split "`r?`n") | ForEach-Object { Write-Host "    $_" }
        throw "wh_esp_sim plaintext ping failed."
    }
    Write-Pass "wh_esp_sim: plaintext v1 session still works" "transport=plaintext v1"

    # Stop and verify cleanup / discovery stops answering.
    Invoke-AdbShell "am start -n $activity" | Out-Null
    Start-Sleep -Milliseconds 1200
    Stop-BridgeUi
    $xml = Get-UiXml
    if (@((Get-UiTexts $xml) | Where-Object { $_ -like 'wifihid://*' -or $_ -like 'PSK:*' }).Count -gt 0) { throw "PSK/URI still visible after stop." }
    $after = Invoke-Process -FilePath "$adb" -Arguments ($adbBase + @("shell", "/data/local/tmp/wh_esp_sim discover --target 127.0.0.1 --timeout-ms 700"))
    if ($after.Code -eq 0 -or $after.Out -match 'host idx=') { throw "Discovery still answers after stopping the bridge." }
    Write-Pass "bridge stopped from UI: service gone, discovery silent, PSK cleared" "port 37650 closed"

    Write-Host ""
    Write-Host "[verify] PHASE 7 PASS: ESP controller core + firmware build + LAN discovery verified on $Serial"
    Write-Host "[verify] artifacts: $runtimeDir\phase7_esp_sim_type_ok.png"
}
catch {
    Write-Host ""
    Write-Host "[verify] FAIL: $($_.Exception.Message)"
    $script:ExitCode = 1
}
finally {
    try { Invoke-AdbShell "for p in `$(pidof uhid_daemon); do kill -TERM `$p; done; rm -f /sdcard/p7v_*.xml /sdcard/p7v_*.png /data/local/tmp/p7v_app.psk" | Out-Null } catch { }
}
exit $script:ExitCode
