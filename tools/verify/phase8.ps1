<#
.SYNOPSIS
    Phase 8 — BreezeKeys Control Terminal verification.

.DESCRIPTION
    1. JVM unit tests of the pure protocol/URI codec (:control:testDebugUnitTest, 15 tests).
    2. Builds the release APK (:control:assembleRelease, R8-minified, ~3.9 MB).
    3. Runs the on-device UI flow (tools\verify\phase8_control_flow.py) against the
       installed control app on the given adb device using the built-in ESP32-C3
       protocol simulator (演示设备).

    The control APK must already be installed on the device:
        adb -s <serial> install -r android\control\build\outputs\apk\release\control-release.apk
    (On EMUI/HarmonyOS phones, approve the "风险提示 → 继续安装" dialog on the phone,
    or temporarily `pm disable-user --user 0 com.huawei.appmarket` to skip the
    AppGallery scan page; re-enable it afterwards.)
    The active IME must be an English/Latin keyboard so `adb shell input text` types
    the Wi-Fi password and pairing URI correctly.

.EXAMPLE
    .\tools\verify\phase8.ps1
    .\tools\verify\phase8.ps1 -Serial <device>:5555 -SkipBuild
#>
[CmdletBinding()]
param(
    [string]$Serial = $env:ANDROID_SERIAL,
    [string]$Jdk = $env:JAVA_HOME,
    [string]$Sdk = $env:ANDROID_HOME,
    [string]$Python = $env:WIFI_HID_PYTHON,
    [switch]$SkipBuild,
    [switch]$SkipUi
)

$ErrorActionPreference = "Stop"
$root = (Resolve-Path (Join-Path $PSScriptRoot "..\..")).Path
$androidDir = Join-Path $root "android"

if (-not $Sdk) { $Sdk = $env:ANDROID_SDK_ROOT }
if (-not $Sdk) { $Sdk = Join-Path $env:LOCALAPPDATA "Android\Sdk" }
if (-not $Jdk) {
    foreach ($candidate in @((Join-Path $env:LOCALAPPDATA "Android\jdk17"), (Join-Path $env:USERPROFILE ".jdks\jdk17"))) {
        if (Test-Path (Join-Path $candidate "bin\java.exe")) { $Jdk = $candidate; break }
    }
}
if (-not $Jdk -or -not (Test-Path (Join-Path $Jdk "bin\java.exe"))) {
    throw "JDK 17 not found; set JAVA_HOME or pass -Jdk <path>"
}
if (-not (Test-Path (Join-Path $Sdk "platforms\android-35"))) {
    throw "Android SDK 35 not found at '$Sdk'; set ANDROID_HOME/ANDROID_SDK_ROOT or pass -Sdk <path>"
}
if (-not $Python) {
    $portable = Join-Path $env:LOCALAPPDATA "Programs\Python\Python312\python.exe"
    if (Test-Path $portable) { $Python = $portable }
    else {
        $cmd = Get-Command python -ErrorAction SilentlyContinue
        if ($cmd) { $Python = $cmd.Source }
    }
}
$env:JAVA_HOME = $Jdk
$env:ANDROID_HOME = $Sdk
$env:ANDROID_SDK_ROOT = $Sdk
$env:PATH = "$Jdk\bin;$env:PATH"

$gradlew = Join-Path $androidDir "gradlew.bat"
$failed = $false

if (-not $SkipBuild) {
    Write-Host "[1/2] gradle :control:testDebugUnitTest :control:assembleRelease"
    Push-Location $androidDir
    try {
        & $gradlew :control:testDebugUnitTest :control:assembleRelease --console=plain
        if ($LASTEXITCODE -ne 0) { throw "gradle failed ($LASTEXITCODE)" }
    } finally {
        Pop-Location
    }
}

$xmlPath = Join-Path $androidDir "control\build\test-results\testDebugUnitTest\TEST-com.codingme.wifihid.control.ControlProtocolTest.xml"
if (Test-Path $xmlPath) {
    [xml]$x = Get-Content $xmlPath
    Write-Host ("Unit tests (ControlProtocolTest): tests={0} failures={1} errors={2} skipped={3}" -f $x.testsuite.tests, $x.testsuite.failures, $x.testsuite.errors, $x.testsuite.skipped)
    if ([int]$x.testsuite.failures -ne 0 -or [int]$x.testsuite.errors -ne 0) { $failed = $true }
} else {
    Write-Host "Unit test report not found: $xmlPath"
    if (-not $SkipBuild) { $failed = $true }
}

$apk = Join-Path $androidDir "control\build\outputs\apk\release\control-release.apk"
if (Test-Path $apk) {
    $item = Get-Item $apk
    Write-Host ("Release APK: {0} ({1:N0} bytes)" -f $item.FullName, $item.Length)
}

if (-not $SkipUi) {
    if (-not $Serial) { throw "no adb device: pass -Serial <device>:5555 or set ANDROID_SERIAL" }
    if (-not $Python) { throw "python not found: set WIFI_HID_PYTHON or add python to PATH" }
    Write-Host "[2/2] On-device UI flow (demo simulator)"
    & $Python -X utf8 (Join-Path $PSScriptRoot "phase8_control_flow.py") --serial $Serial
    if ($LASTEXITCODE -ne 0) { $failed = $true }
}

if ($failed) {
    Write-Host "PHASE 8 VERIFY: FAILED"
    exit 1
}
Write-Host "PHASE 8 VERIFY: PASS"
exit 0
