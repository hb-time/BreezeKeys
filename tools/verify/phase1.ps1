<#
.SYNOPSIS
    Phase 1 on-device verification for uhid_smoke_test.

.DESCRIPTION
    Pushes native/build/<abi>/uhid_smoke_test to /data/local/tmp, runs it with
    --hold so `dumpsys input` can observe both virtual devices, collects the
    smoke log / exit code / dumpsys excerpt and asserts:
      * "Shizuku Virtual Keyboard" and "Shizuku Virtual Mouse" were listed by dumpsys input
      * the smoke log contains PASS
      * exit code is 0

    BEFORE running this script, focus a text field on the phone (for example the
    Settings search box) and keep the screen unlocked, so the typed "ok" and the
    mouse square are visible while the smoke test acts.

.EXAMPLE
    .\tools\verify\phase1.ps1
    .\tools\verify\phase1.ps1 -Hold 20 -Serial 1234567890
#>
[CmdletBinding()]
param(
    [ValidateSet("arm64-v8a", "armeabi-v7a", "x86_64", "x86")]
    [string]$Abi = "arm64-v8a",

    [ValidateRange(5, 120)]
    [int]$Hold = 12,

    # Wait this many seconds after launch before taking the dumpsys snapshot.
    [ValidateRange(1, 60)]
    [int]$SnapshotAt = 3,

    [string]$Serial = "",

    # Defaults to native/build/<abi>/uhid_smoke_test
    [string]$Binary = ""
)

$ErrorActionPreference = "Stop"
$repoRoot = (Resolve-Path (Join-Path $PSScriptRoot "..\..")).Path

$adbCmd = Get-Command adb -ErrorAction SilentlyContinue
if (-not $adbCmd) { throw "adb not found in PATH." }
$adb = $adbCmd.Source
$adbArgs = @()
if ($Serial) { $adbArgs += @("-s", $Serial) }

if (-not $Binary) { $Binary = Join-Path $repoRoot "native\build\$Abi\uhid_smoke_test" }
if (-not (Test-Path $Binary)) {
    throw "Binary not found: $Binary`nBuild it first: cd native; .\build-android.ps1 -Abi $Abi"
}
$Binary = (Resolve-Path $Binary).Path

# Windows PowerShell 5.1 turns native stderr into terminating errors when
# $ErrorActionPreference is Stop, so handle adb failures explicitly below.
$ErrorActionPreference = "Continue"

$state = (& $adb @adbArgs get-state 2>$null | Out-String).Trim()
if ($LASTEXITCODE -ne 0 -or $state -ne "device") {
    throw "No usable Android device (adb get-state: '$state'). Connect the phone, authorize USB debugging, then retry."
}

Write-Host "[verify] pushing $Binary"
& $adb @adbArgs push $Binary "/data/local/tmp/uhid_smoke_test" | Out-Host
if ($LASTEXITCODE -ne 0) { throw "adb push failed." }
& $adb @adbArgs shell "chmod 755 /data/local/tmp/uhid_smoke_test" | Out-Null

Write-Host "[verify] running on device (hold=${Hold}s, snapshot at ${SnapshotAt}s)."
Write-Host "[verify] WATCH THE PHONE NOW: 'ok' should be typed, then the cursor should trace a small square."

# Single-line device shell script. Single quotes around the grep pattern survive
# both PowerShell and adb argument passing; $? is evaluated on the device.
$deviceCmd = "rm -f /data/local/tmp/uhid_smoke.log /data/local/tmp/uhid_smoke.rc /data/local/tmp/uhid_smoke_dump.txt; " +
             "( /data/local/tmp/uhid_smoke_test --hold $Hold > /data/local/tmp/uhid_smoke.log 2>&1; echo `$? > /data/local/tmp/uhid_smoke.rc ) & " +
             "sleep $SnapshotAt; " +
             "dumpsys input 2>&1 | grep -F 'Shizuku Virtual' > /data/local/tmp/uhid_smoke_dump.txt; " +
             "wait; echo SMOKE_DONE"

$sessionOut = (& $adb @adbArgs shell $deviceCmd 2>&1 | Out-String)
if ($sessionOut -notmatch "SMOKE_DONE") {
    Write-Host $sessionOut
    throw "On-device smoke session did not finish (missing SMOKE_DONE)."
}

$dump = (& $adb @adbArgs shell "cat /data/local/tmp/uhid_smoke_dump.txt" 2>&1 | Out-String)
$rcText = (& $adb @adbArgs shell "cat /data/local/tmp/uhid_smoke.rc" 2>&1 | Out-String).Trim()
$log = (& $adb @adbArgs shell "cat /data/local/tmp/uhid_smoke.log" 2>&1 | Out-String)

Write-Host ""
Write-Host "===== dumpsys input excerpt (taken ~${SnapshotAt}s after launch) ====="
Write-Host $dump.TrimEnd()
Write-Host ""
Write-Host "===== uhid_smoke_test log ====="
Write-Host $log.TrimEnd()
Write-Host ""
Write-Host "===== checks ====="

$hasKbd = $dump -match [regex]::Escape("Shizuku Virtual Keyboard")
$hasMouse = $dump -match [regex]::Escape("Shizuku Virtual Mouse")
$hasPass = $log -match "\[smoke\] PASS:"
$rcOk = ($rcText -eq "0")

Write-Host ("  dumpsys lists virtual keyboard : {0}" -f $(if ($hasKbd) { "PASS" } else { "FAIL" }))
Write-Host ("  dumpsys lists virtual mouse    : {0}" -f $(if ($hasMouse) { "PASS" } else { "FAIL" }))
Write-Host ("  smoke log contains PASS        : {0}" -f $(if ($hasPass) { "PASS" } else { "FAIL" }))
Write-Host ("  exit code is 0 (got '{0}')      : {1}" -f $rcText, $(if ($rcOk) { "PASS" } else { "FAIL" }))

if ($hasKbd -and $hasMouse -and $hasPass -and $rcOk) {
    Write-Host ""
    Write-Host "[verify] PASS. Manual checks still required on the phone:"
    Write-Host "  1) the focused text field received the two characters 'ok' exactly once;"
    Write-Host "  2) the cursor traced a small ~80px square and no button stayed pressed;"
    Write-Host "  3) after exit, 'Shizuku Virtual' no longer appears in: adb shell dumpsys input"
    exit 0
}

Write-Host ""
Write-Host "[verify] FAIL. Re-run manually for full logs:"
Write-Host "  adb shell /data/local/tmp/uhid_smoke_test --hold 15"
Write-Host "See docs/verify-phase1.md troubleshooting."
exit 1
