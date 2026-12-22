<#
.SYNOPSIS
    Builds the BreezeKeys Android APK with the portable JDK 17 + Android SDK on this PC.

.DESCRIPTION
    Sets JAVA_HOME / ANDROID_HOME for this process only and invokes the Gradle
    wrapper. libuhidbridge.so is built by Gradle's externalNativeBuild from
    native/CMakeLists.txt (WIFI_HID_BUILD_TOOLS=OFF).

.EXAMPLE
    .\build-apk.ps1                 # debug APK
    .\build-apk.ps1 -Task assembleRelease
    .\build-apk.ps1 -Clean
#>
[CmdletBinding()]
param(
    [string]$Task = "assembleDebug",
    [string]$Jdk = $env:JAVA_HOME,
    [string]$Sdk = $env:ANDROID_HOME,
    [switch]$Clean
)

$ErrorActionPreference = "Stop"
$androidDir = $PSScriptRoot

if (-not $Sdk) { $Sdk = $env:ANDROID_SDK_ROOT }
if (-not $Sdk) { $Sdk = Join-Path $env:LOCALAPPDATA "Android\Sdk" }
if (-not $Jdk) {
    foreach ($candidate in @((Join-Path $env:LOCALAPPDATA "Android\jdk17"), (Join-Path $env:USERPROFILE ".jdks\jdk17"))) {
        if (Test-Path (Join-Path $candidate "bin\java.exe")) { $Jdk = $candidate; break }
    }
}
if (-not $Jdk -or -not (Test-Path (Join-Path $Jdk "bin\java.exe"))) { throw "JDK 17 not found; set JAVA_HOME or pass -Jdk <path>" }
if (-not (Test-Path (Join-Path $Sdk "platforms\android-35"))) { throw "Android SDK 35 not found at '$Sdk'; set ANDROID_HOME or pass -Sdk <path>" }

$env:JAVA_HOME = $Jdk
$env:ANDROID_HOME = $Sdk
$env:ANDROID_SDK_ROOT = $Sdk
$env:PATH = "$Jdk\bin;$env:PATH"

# local.properties is gitignored but required by Gradle; write it if missing.
$localProps = Join-Path $androidDir "local.properties"
if (-not (Test-Path $localProps)) {
    $escaped = $Sdk -replace '\\', '\\' -replace ':', '\:'
    Set-Content -Path $localProps -Value "sdk.dir=$escaped" -Encoding ASCII
}

Push-Location $androidDir
try {
    if ($Clean) {
        & (Join-Path $androidDir "gradlew.bat") clean --console=plain
        if ($LASTEXITCODE -ne 0) { throw "gradle clean failed ($LASTEXITCODE)" }
    }
    & (Join-Path $androidDir "gradlew.bat") $Task --console=plain
    $code = $LASTEXITCODE
} finally {
    Pop-Location
}
if ($code -ne 0) { throw "gradle $Task failed ($code)" }

$apk = Get-ChildItem (Join-Path $androidDir "app\build\outputs\apk") -Recurse -Filter "*.apk" -ErrorAction SilentlyContinue |
    Sort-Object LastWriteTime -Descending | Select-Object -First 1
if ($apk) {
    Write-Host ""
    Write-Host ("APK: {0} ({1:N0} bytes)" -f $apk.FullName, $apk.Length)
}
