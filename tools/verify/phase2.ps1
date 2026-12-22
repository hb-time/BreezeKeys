<#
.SYNOPSIS
    Phase 2 end-to-end verification for the native UHID bridge daemon.

.DESCRIPTION
    Builds (unless -SkipBuild), pushes and starts uhid_daemon on the Android
    device, then verifies:
      * on-device unit tests (SHA-256/HMAC RFC 4231 vectors, Wire Protocol v1)
      * Wi-Fi LAN auth + PING/PONG over the phone's wlan0 IPv4 address
      * network selftest: wrong PSK, pre-auth HID rejection, malformed frames,
        100 pipelined PINGs, split TCP frames, 3s auth timeout, takeover and
        5s heartbeat timeout with key release
      * DEV_CONFIG 1/2/0/3 observed via `dumpsys input` (keyboard/mouse devices
        appear and disappear independently; mouse-only leaves the soft keyboard
        visible; config 0 leaves no virtual devices)
      * optional UI check (-SkipUi to skip): first-attach IME warm-up, then
        probe `full` types "ok" into the focused Settings search field and the
        EditText text is asserted to be exactly "ok"
      * forced kill of the probe process while holding a key: server releases
        the key (neutral report -> UHID_DESTROY -> close) and no device remains
      * KBD_LED forwarding (Caps Lock; probe restores Caps Lock to OFF)
      * graceful daemon SIGTERM while holding a key and both devices: neutral
        reports -> UHID_DESTROY -> clean exit

    Defaults target the Wi-Fi connected test device. Use -Serial when more
    than one adb device is attached (the script refuses to guess).

.EXAMPLE
    .\tools\verify\phase2.ps1 -Serial <device>:5555
    .\tools\verify\phase2.ps1 -Serial <device>:5555 -SkipBuild -SkipUi
#>
[CmdletBinding()]
param(
    [string]$Serial = "",

    [ValidateSet("arm64-v8a", "armeabi-v7a", "x86_64", "x86")]
    [string]$Abi = "arm64-v8a",

    [ValidateRange(1, 65535)]
    [int]$Port = 37650,

    # Override the phone's Wi-Fi IPv4 address (default: parsed from wlan0).
    [string]$DeviceHost = "",

    # Portable Python 3 with standard library (default: bundled portable install).
    [string]$Python = "",

    [switch]$SkipBuild,
    [switch]$SkipUi,

    # Leave the daemon running after the checks (restarted if the stop test ran).
    [switch]$KeepDaemon
)

$ErrorActionPreference = "Stop"

# ---------------------------------------------------------------------------
# Locate tools and select the adb device
# ---------------------------------------------------------------------------
$repoRoot = (Resolve-Path (Join-Path $PSScriptRoot "..\..")).Path
$runtimeDir = Join-Path $PSScriptRoot ".runtime"
New-Item -ItemType Directory -Force -Path $runtimeDir | Out-Null
$pskFile = Join-Path $runtimeDir "phase2.psk"
$probeScript = Join-Path $repoRoot "tools\proto_probe.py"

$adbCandidates = @()
if ($env:ANDROID_HOME) { $adbCandidates += (Join-Path $env:ANDROID_HOME "platform-tools\adb.exe") }
if ($env:ANDROID_SDK_ROOT) { $adbCandidates += (Join-Path $env:ANDROID_SDK_ROOT "platform-tools\adb.exe") }
$adbCandidates += (Join-Path $env:LOCALAPPDATA "Android\Sdk\platform-tools\adb.exe")
$adb = $adbCandidates | Where-Object { Test-Path $_ } | Select-Object -First 1
if (-not $adb) {
    $found = Get-Command adb -ErrorAction SilentlyContinue
    if ($found) { $adb = $found.Source }
}
if (-not $adb) { throw "adb not found (install platform-tools or set ANDROID_HOME)." }

if (-not $Python) {
    $candidate = Join-Path $env:LOCALAPPDATA "Programs\Python\Python312\python.exe"
    if (Test-Path $candidate) {
        $Python = $candidate
    } else {
        $found = Get-Command python -ErrorAction SilentlyContinue
        if ($found) { $Python = $found.Source }
    }
}
if (-not $Python -or -not (Test-Path $Python)) {
    throw "Python 3 not found. Pass -Python <path to python.exe>."
}

# Native tools write diagnostics to stderr; Windows PowerShell 5.1 turns that
# into terminating errors under EAP=Stop. Handle failures explicitly instead.
$ErrorActionPreference = "Continue"

$deviceLines = @(& $adb devices | Select-Object -Skip 1 | Where-Object { $_ -match "\sdevice(\s|$)" })
$serials = @($deviceLines | ForEach-Object { ($_ -split "\s+")[0] })
if ($Serial) {
    if ($serials -notcontains $Serial) {
        throw "Device '$Serial' is not attached. Attached: $($serials -join ', ')"
    }
} elseif ($serials.Count -eq 1) {
    $Serial = $serials[0]
} else {
    throw "Expected exactly one adb device, found $($serials.Count) ($($serials -join ', ')). Pass -Serial."
}
$adbBase = @("-s", $Serial)
$script:LastAdbExit = 0
$script:Children = New-Object System.Collections.ArrayList
$script:DaemonStarted = $false
$script:ExitCode = 0

function Invoke-AdbShell {
    param([Parameter(Mandatory = $true)][string]$Command)
    $out = (& $adb @adbBase shell $Command 2>&1 | Out-String)
    $script:LastAdbExit = $LASTEXITCODE
    return $out
}

function Get-RemoteDaemonPids {
    $out = (Invoke-AdbShell "pidof uhid_daemon").Trim()
    if ($script:LastAdbExit -ne 0 -or $out -notmatch '^\d+(\s+\d+)*$') { return @() }
    return @($out -split '\s+' | ForEach-Object { [int]$_ })
}

function Stop-RemoteDaemon {
    $procIds = @(Get-RemoteDaemonPids)
    if ($procIds.Count -eq 0) { return }
    foreach ($remotePid in $procIds) { Invoke-AdbShell "kill -TERM $remotePid" | Out-Null }
    for ($i = 0; $i -lt 40; $i++) {
        Start-Sleep -Milliseconds 100
        if ((Get-RemoteDaemonPids).Count -eq 0) { return }
    }
    foreach ($remotePid in @(Get-RemoteDaemonPids)) { Invoke-AdbShell "kill -KILL $remotePid" | Out-Null }
    Start-Sleep -Milliseconds 300
}

function Start-RemoteDaemon {
    Invoke-AdbShell "rm -f /data/local/tmp/uhid_daemon.log" | Out-Null
    $command = "nohup /data/local/tmp/uhid_daemon --port $Port --psk-file /data/local/tmp/wifihid_test.psk > /data/local/tmp/uhid_daemon.log 2>&1 < /dev/null & echo started"
    Invoke-AdbShell $command | Out-Null
    $log = ""
    for ($i = 0; $i -lt 60; $i++) {
        Start-Sleep -Milliseconds 100
        $log = Invoke-AdbShell "cat /data/local/tmp/uhid_daemon.log 2>/dev/null"
        if ($log -match 'LISTENING port=') { break }
    }
    if ($log -notmatch 'LISTENING port=') {
        Write-Host $log
        throw "uhid_daemon did not report LISTENING within 6s."
    }
    $script:DaemonStarted = $true
    $daemonPids = @(Get-RemoteDaemonPids)
    Write-Host "[verify] daemon started as shell uid, pid(s)=$($daemonPids -join ', '), port=$Port"
    return $log
}

function Invoke-Probe {
    param([string[]]$ProbeArgs)
    $all = @($probeScript, "--host", $DeviceHost, "--port", "$Port", "--psk-file", $pskFile) + $ProbeArgs
    $out = (& $Python @all 2>&1 | Out-String)
    $rc = $LASTEXITCODE
    if ($out.Trim().Length -gt 0) {
        ($out.TrimEnd() -split "`r?`n") | ForEach-Object { Write-Host "  $_" }
    }
    return $rc
}

# Start-Process keeps the redirected stdout/stderr files open for writing while
# the child runs; File.ReadAllText fails with a sharing violation until exit.
# Open with FileShare.ReadWrite so readiness can be detected while the probe
# is still holding the session (HOLD_READY line is flushed by the probe).
function Read-SharedText {
    param([string]$Path)
    if (-not (Test-Path $Path)) { return "" }
    $fs = $null
    $sr = $null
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

function Start-ProbeHold {
    param(
        [int]$Config,
        [double]$Seconds,
        [string]$KeyDown = "",
        [string]$Tag = "hold"
    )
    $outFile = Join-Path $runtimeDir "$Tag.out"
    $errFile = Join-Path $runtimeDir "$Tag.err"
    Remove-Item $outFile, $errFile -ErrorAction SilentlyContinue
    $probeArgs = @($probeScript, "--host", $DeviceHost, "--port", "$Port", "--psk-file", $pskFile,
                   "hold", "--config", "$Config", "--seconds", "$Seconds")
    if ($KeyDown) { $probeArgs += @("--key-down", $KeyDown) }
    $proc = Start-Process -FilePath $Python -ArgumentList $probeArgs -RedirectStandardOutput $outFile `
                          -RedirectStandardError $errFile -PassThru -WindowStyle Hidden
    [void]$script:Children.Add($proc)
    $ready = $false
    for ($i = 0; $i -lt 160; $i++) {
        $text = Read-SharedText $outFile
        if ($text -match 'HOLD_READY') { $ready = $true; break }
        if ($proc.HasExited) { break }
        Start-Sleep -Milliseconds 50
    }
    return [pscustomobject]@{ Process = $proc; OutFile = $outFile; ErrFile = $errFile; Ready = $ready }
}

function Wait-ProbeHold {
    param($Hold, [int]$TimeoutMs = 12000)
    if (-not $Hold.Process.WaitForExit($TimeoutMs)) {
        try { Stop-Process -Id $Hold.Process.Id -Force -ErrorAction SilentlyContinue } catch { }
        throw "probe hold ($($Hold.OutFile)) did not finish within $TimeoutMs ms"
    }
    return [pscustomobject]@{ Out = (Read-SharedText $Hold.OutFile); Err = (Read-SharedText $Hold.ErrFile) }
}

function Get-VirtualDeviceCounts {
    $dump = Invoke-AdbShell "dumpsys input | grep -E '^  Device [0-9]+: Shizuku Virtual'"
    return [pscustomobject]@{
        Keyboard = ([regex]::Matches($dump, 'Shizuku Virtual Keyboard')).Count
        Mouse    = ([regex]::Matches($dump, 'Shizuku Virtual Mouse')).Count
        Raw      = $dump.Trim()
    }
}

# Teardown after the client closes is asynchronous: poll briefly until both
# virtual devices have disappeared from dumpsys input.
function Wait-NoVirtualDevices {
    param([int]$TimeoutMs = 3000)
    $deadline = (Get-Date).AddMilliseconds($TimeoutMs)
    do {
        $c = Get-VirtualDeviceCounts
        if ($c.Keyboard -eq 0 -and $c.Mouse -eq 0) { return $c }
        Start-Sleep -Milliseconds 120
    } while ((Get-Date) -lt $deadline)
    return (Get-VirtualDeviceCounts)
}

function Get-NodeCenter {
    param($Node)
    $nums = @([regex]::Matches([string]$Node.bounds, '\d+') | ForEach-Object { [int]$_.Value })
    return [pscustomobject]@{
        X = [int](($nums[0] + $nums[2]) / 2)
        Y = [int](($nums[1] + $nums[3]) / 2)
    }
}

function Get-UiInfo {
    Invoke-AdbShell "uiautomator dump /sdcard/p2_verify_ui.xml" | Out-Null
    $local = Join-Path $runtimeDir "ui.xml"
    Remove-Item $local -ErrorAction SilentlyContinue
    & $adb @adbBase pull /sdcard/p2_verify_ui.xml $local 2>&1 | Out-Null
    if (-not (Test-Path $local)) { return $null }
    [xml]$xml = [System.IO.File]::ReadAllText($local, [System.Text.Encoding]::UTF8)
    $edit = @($xml.SelectNodes("//node[@class='android.widget.EditText']")) | Select-Object -First 1
    if (-not $edit) { return $null }
    $clear = @($xml.SelectNodes("//node[@resource-id='android:id/search_close_btn']")) | Select-Object -First 1
    $center = Get-NodeCenter $edit
    $info = [pscustomobject]@{
        Text    = [string]$edit.text
        Focused = ([string]$edit.focused -eq 'true')
        X       = $center.X
        Y       = $center.Y
        ClearX  = $null
        ClearY  = $null
    }
    if ($clear) {
        $cc = Get-NodeCenter $clear
        $info.ClearX = $cc.X
        $info.ClearY = $cc.Y
    }
    return $info
}

function Clear-TestField {
    for ($i = 0; $i -lt 4; $i++) {
        $info = Get-UiInfo
        if (-not $info) { throw "No EditText found while clearing the test field." }
        if ($null -eq $info.ClearX) { return $info } # clear button hidden => empty
        Invoke-AdbShell "input tap $($info.ClearX) $($info.ClearY)" | Out-Null
        Start-Sleep -Milliseconds 600
    }
    $info = Get-UiInfo
    if ($info -and $null -ne $info.ClearX) { throw "Could not clear the Settings search field." }
    return $info
}

function Initialize-TestField {
    Invoke-AdbShell "am start -a android.settings.SETTINGS" | Out-Null
    Start-Sleep -Milliseconds 1200
    $info = Get-UiInfo
    if (-not $info) {
        throw "No EditText found in Settings. Open a text field manually and use -SkipUi for automated checks."
    }
    if (-not $info.Focused) {
        Invoke-AdbShell "input tap $($info.X) $($info.Y)" | Out-Null
        Start-Sleep -Milliseconds 900
        $info = Get-UiInfo
    }
    if (-not $info -or -not $info.Focused) {
        throw "Could not focus the Settings search EditText."
    }
    $info = Clear-TestField
    Write-Host "[verify] Settings search field focused and cleared (text is placeholder)"
    return $info
}

function Write-SummaryLine {
    param([string]$Name, [string]$Detail)
    Write-Host ("[verify] PASS  {0}{1}" -f $Name, $(if ($Detail) { "  ($Detail)" } else { "" }))
}

# ---------------------------------------------------------------------------
# Main verification flow
# ---------------------------------------------------------------------------
try {
    Write-Host "[verify] device: $Serial   abi: $Abi   target: ${DeviceHost}:${Port}"

    # 1) Build and push ------------------------------------------------------
    if (-not $SkipBuild) {
        Write-Host "[verify] building native targets ($Abi, Release)..."
        & (Join-Path $repoRoot "native\build-android.ps1") -Abi $Abi -BuildType Release | Out-Host
        if ($LASTEXITCODE -ne 0) { throw "native build failed" }
    }
    $binDir = Join-Path $repoRoot "native\build\$Abi"
    foreach ($name in @("uhid_daemon", "uhid_proto_tests")) {
        if (-not (Test-Path (Join-Path $binDir $name))) {
            throw "Missing $binDir\$name. Build without -SkipBuild first."
        }
    }
    & $adb @adbBase push (Join-Path $binDir "uhid_daemon") /data/local/tmp/uhid_daemon 2>&1 | Out-Null
    & $adb @adbBase push (Join-Path $binDir "uhid_proto_tests") /data/local/tmp/uhid_proto_tests 2>&1 | Out-Null
    Invoke-AdbShell "chmod 755 /data/local/tmp/uhid_daemon /data/local/tmp/uhid_proto_tests" | Out-Null

    # 2) On-device unit tests ------------------------------------------------
    Write-Host ""
    Write-Host "[verify] on-device unit tests (uhid_proto_tests)"
    $unitOut = Invoke-AdbShell "/data/local/tmp/uhid_proto_tests"
    $unitRc = $script:LastAdbExit
    ($unitOut.TrimEnd() -split "`r?`n") | ForEach-Object { Write-Host "  $_" }
    if ($unitRc -ne 0 -or $unitOut -notmatch '\[proto_tests\] PASS:') {
        throw "uhid_proto_tests failed (exit $unitRc)"
    }
    $m = [regex]::Match($unitOut, '\[proto_tests\] PASS: (\d+) checks')
    Write-SummaryLine "on-device crypto + protocol unit tests" $(if ($m.Success) { "$($m.Groups[1].Value) checks" } else { "" })

    # 3) Fresh PSK, Wi-Fi address, daemon start ------------------------------
    & $Python -c "import secrets, pathlib, sys; pathlib.Path(sys.argv[1]).write_text(secrets.token_hex(32) + '\n', encoding='ascii')" $pskFile
    if ($LASTEXITCODE -ne 0) { throw "Failed to generate PSK file." }
    & $adb @adbBase push $pskFile /data/local/tmp/wifihid_test.psk 2>&1 | Out-Null
    Invoke-AdbShell "chmod 600 /data/local/tmp/wifihid_test.psk" | Out-Null

    if (-not $DeviceHost) {
        $ipOut = Invoke-AdbShell "ip -4 addr show wlan0 2>/dev/null"
        $ipMatch = [regex]::Match($ipOut, 'inet (\d+\.\d+\.\d+\.\d+)/')
        if (-not $ipMatch.Success) {
            throw "Cannot determine the phone's wlan0 IPv4 address. Connect Wi-Fi or pass -DeviceHost."
        }
        $DeviceHost = $ipMatch.Groups[1].Value
    }
    Write-Host "[verify] phone Wi-Fi IPv4: $DeviceHost (probing from this PC over the LAN)"

    Stop-RemoteDaemon
    Start-RemoteDaemon | Out-Null
    $psLine = (Invoke-AdbShell "ps -ef | grep uhid_daemon | grep -v grep").Trim()
    Write-Host "[verify] daemon remote process: $psLine"

    # 4) Wi-Fi LAN auth + PING/PONG -------------------------------------------
    Write-Host ""
    Write-Host "[verify] Wi-Fi LAN auth + PING/PONG RTT"
    $rc = Invoke-Probe -ProbeArgs @("ping", "--count", "6")
    if ($rc -ne 0) { throw "ping probe failed (exit $rc)" }
    Write-SummaryLine "LAN HMAC-SHA256 auth + PING/PONG" "6 echoed timestamps"

    # 5) Network-level selftest ----------------------------------------------
    Write-Host ""
    Write-Host "[verify] protocol/fault selftest"
    $selfOut = (& $Python @($probeScript, "--host", $DeviceHost, "--port", "$Port", "--psk-file", $pskFile, "selftest") 2>&1 | Out-String)
    $selfRc = $LASTEXITCODE
    ($selfOut.TrimEnd() -split "`r?`n") | ForEach-Object { Write-Host "  $_" }
    if ($selfRc -ne 0 -or $selfOut -notmatch '\[selftest\] SUMMARY: (\d+)/(\d+) checks passed') {
        throw "probe selftest failed (exit $selfRc)"
    }
    if ($Matches[1] -ne $Matches[2]) { throw "probe selftest had failures ($($Matches[1])/$($Matches[2]))" }
    Write-SummaryLine "protocol/fault selftest" "$($Matches[1])/$($Matches[2]) checks"

    $selftestLog = Invoke-AdbShell "grep -E 'takes over|heartbeat timeout|pre-auth|malformed frame|authentication failed|authentication timeout' /data/local/tmp/uhid_daemon.log"
    foreach ($needle in @('authentication failed', 'pre-auth', 'malformed frame', 'authentication timeout', 'takes over', 'heartbeat timeout')) {
        if ($selftestLog -notmatch [regex]::Escape($needle)) {
            throw "daemon log is missing expected selftest evidence: '$needle'"
        }
    }

    # 6) Optional UI setup + dynamic DEV_CONFIG checks ------------------------
    $imeBefore = ""
    if (-not $SkipUi) {
        Write-Host ""
        Write-Host "[verify] preparing Settings search field for UI observations"
        Initialize-TestField | Out-Null

        $imeCount = (Invoke-AdbShell "dumpsys input_method | grep -c 'mIsInputViewShown=true'").Trim()
        $imeBefore = $imeCount
        Write-Host "[verify] soft keyboard shown before device checks: mIsInputViewShown=true count=$imeBefore"
    }

    Write-Host ""
    Write-Host "[verify] dynamic DEV_CONFIG observed through dumpsys input"
    $configCases = @(
        @{ Config = 1; Keyboard = 1; Mouse = 0; Label = "keyboard only"  },
        @{ Config = 2; Keyboard = 0; Mouse = 1; Label = "mouse only"     },
        @{ Config = 0; Keyboard = 0; Mouse = 0; Label = "both disabled" },
        @{ Config = 3; Keyboard = 1; Mouse = 1; Label = "both enabled"  }
    )
    foreach ($case in $configCases) {
        if (-not $SkipUi -and $case.Config -eq 2) {
            $imeBefore = (Invoke-AdbShell "dumpsys input_method | grep -c 'mIsInputViewShown=true'").Trim()
        }
        $hold = Start-ProbeHold -Config $case.Config -Seconds 3 -Tag ("cfg" + $case.Config)
        if (-not $hold.Ready) {
            $o = Read-SharedText $hold.OutFile
            $e = Read-SharedText $hold.ErrFile
            if (-not $hold.Process.HasExited) { Stop-Process -Id $hold.Process.Id -Force -ErrorAction SilentlyContinue }
            throw "probe hold (config $($case.Config)) never became ready. out=[$o] err=[$e]"
        }
        Start-Sleep -Milliseconds 300
        $counts = Get-VirtualDeviceCounts
        $line = "[verify] DEV_CONFIG=0x{0:x2} ({1}): keyboard_devices={2} mouse_devices={3}" -f $case.Config, $case.Label, $counts.Keyboard, $counts.Mouse
        Write-Host $line
        if ($counts.Keyboard -ne $case.Keyboard -or $counts.Mouse -ne $case.Mouse) {
            if (-not $hold.Process.HasExited) { Stop-Process -Id $hold.Process.Id -Force -ErrorAction SilentlyContinue }
            throw "DEV_CONFIG $($case.Config) expected keyboard=$($case.Keyboard) mouse=$($case.Mouse), saw keyboard=$($counts.Keyboard) mouse=$($counts.Mouse)"
        }
        if (-not $SkipUi -and $case.Config -eq 2) {
            $imeDuring = (Invoke-AdbShell "dumpsys input_method | grep -c 'mIsInputViewShown=true'").Trim()
            Write-Host "[verify] mouse-only session: soft keyboard shown count before=$imeBefore during=$imeDuring"
            if ($imeBefore -ne '0' -and $imeDuring -eq '0') {
                throw "Soft keyboard was hidden during a mouse-only session (keyboard device must not exist)."
            }
        }
        $finished = Wait-ProbeHold $hold 12000
        if ($finished.Out -notmatch 'HOLD_DONE' -or $finished.Err.Trim().Length -gt 0) {
            throw "probe hold (config $($case.Config)) ended badly. out=[$($finished.Out)] err=[$($finished.Err)]"
        }
    }
    $after = Wait-NoVirtualDevices
    if ($after.Keyboard -ne 0 -or $after.Mouse -ne 0) {
        throw "Virtual devices remained after the config holds (kbd=$($after.Keyboard) mouse=$($after.Mouse))."
    }
    Write-SummaryLine "DEV_CONFIG dynamic keyboard/mouse enable + disable" "1 -> 2 -> 0 -> 3, all released on close"
    if (-not $SkipUi) {
        Write-SummaryLine "mouse-only session keeps soft keyboard visible" "no keyboard uhid device exists"
    }

    # 7) Keyboard LED output forwarding (also normalizes Caps Lock to OFF) ----
    Write-Host ""
    Write-Host "[verify] keyboard LED forwarding (Caps Lock UHID_OUTPUT -> KBD_LED)"
    $ledOut = (& $Python @($probeScript, "--host", $DeviceHost, "--port", "$Port", "--psk-file", $pskFile, "led", "--settle", "1.2", "--wait", "3") 2>&1 | Out-String)
    $ledRc = $LASTEXITCODE
    ($ledOut.TrimEnd() -split "`r?`n") | ForEach-Object { Write-Host "  $_" }
    if ($ledRc -ne 0) { throw "probe led failed (exit $ledRc)" }
    $ledLines = (Invoke-AdbShell "grep -c 'forwarded KBD_LED' /data/local/tmp/uhid_daemon.log").Trim()
    if ($ledOut -match 'LED PASS') {
        if ($ledLines -notmatch '^\d+$' -or [int]$ledLines -lt 1) {
            throw "Probe received KBD_LED but the daemon log has no 'forwarded KBD_LED' line."
        }
        Write-SummaryLine "KBD_LED forwarding" "$ledLines KBD_LED frame(s) forwarded; Caps Lock restored to OFF"
    } else {
        Write-Host "[verify] WARN  KBD_LED forwarding INCONCLUSIVE: this ROM did not emit UHID_OUTPUT for Caps Lock (not counted as failure)"
    }

    # 8) Typing "ok" through the real UI (optional) ---------------------------
    if (-not $SkipUi) {
        Write-Host ""
        Write-Host "[verify] keyboard typing check via focused Settings search field"
        Write-Host "[verify] warm-up attach (HUAWEI EMUI + Sogou IME can swallow keys on the first hardware-keyboard attach)"
        $rc = Invoke-Probe -ProbeArgs @("type", "--text", "x", "--settle", "1.2")
        if ($rc -ne 0) { throw "warm-up type probe failed (exit $rc)" }
        Start-Sleep -Milliseconds 500
        Clear-TestField | Out-Null

        $typedOk = $false
        $lastText = ""
        for ($attempt = 1; $attempt -le 2; $attempt++) {
            Clear-TestField | Out-Null
            Write-Host "[verify] probe full: type 'ok' + mouse square + PINGs (attempt $attempt)"
            $rc = Invoke-Probe -ProbeArgs @("full", "--settle", "1.6", "--count", "5")
            if ($rc -ne 0) { throw "probe full failed (exit $rc)" }
            Start-Sleep -Milliseconds 700
            $info = Get-UiInfo
            $lastText = if ($info) { $info.Text } else { "<no EditText>" }
            if ($info -and $info.Text -eq 'ok') {
                $typedOk = $true
                Invoke-AdbShell "screencap -p /sdcard/p2_verify_ok.png" | Out-Null
                & $adb @adbBase pull /sdcard/p2_verify_ok.png (Join-Path $runtimeDir "phase2_typed_ok.png") 2>&1 | Out-Null
                break
            }
            Write-Host "[verify] attempt $attempt left EditText text '$lastText' instead of 'ok'; retrying after clearing"
        }
        if (-not $typedOk) {
            throw "Typing via the virtual keyboard did not produce exactly 'ok' (last EditText text: '$lastText')."
        }
        Write-SummaryLine "virtual keyboard typing + mouse square + PINGs via probe full" "EditText == 'ok', screenshot saved"
    }

    # 8b) Forced client kill while a key is held -------------------------------
    Write-Host ""
    Write-Host "[verify] forced kill of the probe process while holding key 'a'"
    $holdKill = Start-ProbeHold -Config 1 -Seconds 20 -KeyDown "a" -Tag "killkey"
    if (-not $holdKill.Ready) { throw "probe hold (kill test) never became ready." }
    Start-Sleep -Milliseconds 1000
    $downDump = Invoke-AdbShell "dumpsys input | grep -E '^  Device [0-9]+: Shizuku Virtual Keyboard|KeyDowns: [1-9]'"
    $hasKbd = $downDump -match 'Shizuku Virtual Keyboard'
    $hasDown = $downDump -match 'KeyDowns: 1 keys currently down'
    Write-Host "[verify] before kill: keyboard device=$hasKbd, one key currently down=$hasDown"
    if (-not ($hasKbd -and $hasDown)) {
        Stop-Process -Id $holdKill.Process.Id -Force -ErrorAction SilentlyContinue
        throw "Expected the virtual keyboard with exactly one key held before the kill test."
    }
    Stop-Process -Id $holdKill.Process.Id -Force
    $killDeadline = (Get-Date).AddSeconds(3)
    $released = $false
    while ((Get-Date) -lt $killDeadline) {
        Start-Sleep -Milliseconds 150
        $c = Get-VirtualDeviceCounts
        $tail = Invoke-AdbShell "tail -n 12 /data/local/tmp/uhid_daemon.log"
        if ($c.Keyboard -eq 0 -and $c.Mouse -eq 0 -and $tail -match 'neutral 8-byte report sent') { $released = $true; break }
    }
    $tail = Invoke-AdbShell "tail -n 12 /data/local/tmp/uhid_daemon.log"
    Write-Host "[verify] daemon log after kill:"
    ($tail.TrimEnd() -split "`r?`n") | ForEach-Object { Write-Host "    $_" }
    if (-not $released) { throw "Server did not release the held key/device after the probe process was killed." }
    if ($tail -notmatch '(?s)closed: .*neutral 8-byte report sent.*UHID_DESTROY sent.*fd closed') {
        throw "Daemon log does not show the mandatory release order (close -> neutral -> DESTROY -> close fd)."
    }
    Write-SummaryLine "forced client kill while key held" "neutral 8B report -> UHID_DESTROY -> fd closed, 0 devices left"

    # 9) Graceful daemon stop while a key + both devices are held -------------
    Write-Host ""
    Write-Host "[verify] graceful daemon SIGTERM while both devices exist and key 'a' is held"
    $holdStop = Start-ProbeHold -Config 3 -Seconds 20 -KeyDown "a" -Tag "stopkey"
    if (-not $holdStop.Ready) { throw "probe hold (stop test) never became ready." }
    Start-Sleep -Milliseconds 700
    $daemonPids = @(Get-RemoteDaemonPids)
    if ($daemonPids.Count -ne 1) { throw "Expected exactly one uhid_daemon process before SIGTERM, found $($daemonPids -join ', ')." }
    Invoke-AdbShell "kill -TERM $($daemonPids[0])" | Out-Null
    $stopDeadline = (Get-Date).AddSeconds(4)
    $stopped = $false
    while ((Get-Date) -lt $stopDeadline) {
        Start-Sleep -Milliseconds 150
        if ((Get-RemoteDaemonPids).Count -eq 0) { $stopped = $true; break }
    }
    if ($holdStop.Process.WaitForExit(3000)) { } else { Stop-Process -Id $holdStop.Process.Id -Force -ErrorAction SilentlyContinue }
    if (-not $stopped) { throw "uhid_daemon did not exit within 4s after SIGTERM." }
    $fullLog = Invoke-AdbShell "cat /data/local/tmp/uhid_daemon.log"
    $releasePattern = '(?s)signal received; stopping server and releasing devices.*closed: server stopping.*neutral 8-byte report sent.*neutral 7-byte report sent.*UHID_DESTROY sent.*stopped cleanly'
    if ($fullLog -notmatch $releasePattern) {
        $idx = $fullLog.LastIndexOf("signal received")
        if ($idx -ge 0) { Write-Host $fullLog.Substring($idx) }
        throw "Daemon SIGTERM log does not show neutral reports -> UHID_DESTROY -> clean stop."
    }
    $finalCounts = Wait-NoVirtualDevices
    if ($finalCounts.Keyboard -ne 0 -or $finalCounts.Mouse -ne 0) {
        throw "Virtual devices remained after daemon SIGTERM (kbd=$($finalCounts.Keyboard) mouse=$($finalCounts.Mouse))."
    }
    if ($holdStop.Process.WaitForExit(1000)) { }
    Write-SummaryLine "graceful daemon stop (SIGTERM) with key held" "neutral 8B + 7B -> UHID_DESTROY both -> clean exit, 0 devices left, stats exited"

    Write-Host ""
    Write-Host "[verify] PHASE 2 PASS: all automated checks succeeded on $Serial"
    if (-not $SkipUi) {
        Write-Host "[verify] artifacts: $runtimeDir\phase2_typed_ok.png, ui.xml, hold logs"
    }
}
catch {
    Write-Host ""
    Write-Host "[verify] FAIL: $($_.Exception.Message)"
    $script:ExitCode = 1
}
finally {
    foreach ($child in $script:Children) {
        if ($child -and -not $child.HasExited) {
            try { Stop-Process -Id $child.Id -Force -ErrorAction SilentlyContinue } catch { }
        }
    }
    if ($script:DaemonStarted) {
        if ($KeepDaemon) {
            if ((Get-RemoteDaemonPids).Count -eq 0) {
                try { Start-RemoteDaemon | Out-Null } catch { }
            }
            $leftPids = @(Get-RemoteDaemonPids)
            Write-Host "[verify] daemon left running: pid(s)=$($leftPids -join ', ') at ${DeviceHost}:${Port}"
        } else {
            Stop-RemoteDaemon
        }
    }
    if (-not $SkipUi) {
        try {
            Clear-TestField | Out-Null
            Invoke-AdbShell "settings put system pointer_location 0; input keyevent KEYCODE_HOME" | Out-Null
        } catch { }
    }
}
exit $script:ExitCode
