<#
.SYNOPSIS
    Cross-compile the wifi-hid native targets with the Android NDK (CMake + Ninja).

.DESCRIPTION
    Auto-discovers the Android SDK, NDK and the SDK-bundled CMake/Ninja when
    -Sdk / -Ndk are not supplied. Outputs go to native/build/<abi>/.

.EXAMPLE
    .\build-android.ps1
    .\build-android.ps1 -Abi arm64-v8a -BuildType Debug -Clean
#>
[CmdletBinding()]
param(
    [ValidateSet("arm64-v8a", "armeabi-v7a", "x86_64", "x86")]
    [string]$Abi = "arm64-v8a",

    [ValidateRange(29, 36)]
    [int]$Api = 29,

    [ValidateSet("Release", "Debug", "RelWithDebInfo")]
    [string]$BuildType = "Release",

    [string]$Sdk = $env:ANDROID_HOME,
    [string]$Ndk = $env:ANDROID_NDK_HOME,

    # Optional: build only one target (e.g. uhid_smoke_test). Empty builds all.
    [string]$Target = "",

    [switch]$Clean
)

$ErrorActionPreference = "Stop"
$nativeDir = $PSScriptRoot

if (-not $Sdk) { $Sdk = $env:ANDROID_SDK_ROOT }
if (-not $Sdk) { $Sdk = Join-Path $env:LOCALAPPDATA "Android\Sdk" }
if (-not (Test-Path (Join-Path $Sdk "cmdline-tools"))) {
    throw "Android SDK not found at '$Sdk'. Pass -Sdk or set ANDROID_HOME."
}
$Sdk = (Resolve-Path $Sdk).Path

if (-not $Ndk) {
    $ndkRoot = Join-Path $Sdk "ndk"
    if (Test-Path $ndkRoot) {
        $candidate = Get-ChildItem $ndkRoot -Directory | Sort-Object Name -Descending | Select-Object -First 1
        if ($candidate) { $Ndk = $candidate.FullName }
    }
}
if (-not $Ndk -or -not (Test-Path (Join-Path $Ndk "source.properties"))) {
    throw "Android NDK not found. Pass -Ndk <path> or install an NDK via sdkmanager."
}
$Ndk = (Resolve-Path $Ndk).Path

# Prefer the SDK-bundled CMake + Ninja so a system install is not required.
$cmakeBin = Join-Path $Sdk "cmake"
$cmake = $null
$ninja = $null
if (Test-Path $cmakeBin) {
    $cmakeDir = Get-ChildItem $cmakeBin -Directory | Sort-Object Name -Descending | Select-Object -First 1
    if ($cmakeDir) {
        $bin = Join-Path $cmakeDir.FullName "bin"
        if (Test-Path (Join-Path $bin "cmake.exe")) { $cmake = Join-Path $bin "cmake.exe" }
        if (Test-Path (Join-Path $bin "ninja.exe")) { $ninja = Join-Path $bin "ninja.exe" }
        if (Test-Path $bin) { $env:PATH = "$bin;$env:PATH" }
    }
}
if (-not $cmake) {
    $cmd = Get-Command cmake -ErrorAction SilentlyContinue
    if (-not $cmd) { throw "cmake not found. Install SDK package 'cmake;3.22.1' or add cmake to PATH." }
    $cmake = $cmd.Source
}
if (-not $ninja) {
    $cmd = Get-Command ninja -ErrorAction SilentlyContinue
    if ($cmd) { $ninja = $cmd.Source }
}

$toolchain = Join-Path $Ndk "build\cmake\android.toolchain.cmake"
if (-not (Test-Path $toolchain)) {
    throw "NDK CMake toolchain not found at '$toolchain'."
}
if (-not $ninja) {
    throw "ninja not found. Install SDK package 'cmake;3.22.1' (it bundles ninja)."
}

$buildDir = Join-Path $nativeDir "build\$Abi"
if ($Clean -and (Test-Path $buildDir)) {
    $resolvedBuild = (Resolve-Path $buildDir).Path
    $resolvedNative = (Resolve-Path $nativeDir).Path
    if (-not $resolvedBuild.StartsWith($resolvedNative, [System.StringComparison]::OrdinalIgnoreCase)) {
        throw "Refusing to remove build directory outside native/: $resolvedBuild"
    }
    Remove-Item -Recurse -Force $resolvedBuild
}

Write-Host "SDK      : $Sdk"
Write-Host "NDK      : $Ndk"
Write-Host "CMake    : $cmake"
Write-Host "Ninja    : $ninja"
Write-Host "ABI/API  : $Abi / android-$Api ($BuildType)"
Write-Host "Build dir: $buildDir"

& $cmake -S $nativeDir -B $buildDir -G Ninja `
    "-DCMAKE_TOOLCHAIN_FILE=$toolchain" `
    "-DCMAKE_MAKE_PROGRAM=$ninja" `
    "-DANDROID_ABI=$Abi" `
    "-DANDROID_PLATFORM=android-$Api" `
    "-DCMAKE_BUILD_TYPE=$BuildType" `
    "-DCMAKE_EXPORT_COMPILE_COMMANDS=ON"
if ($LASTEXITCODE -ne 0) { throw "CMake configure failed ($LASTEXITCODE)" }

$buildArgs = @("--build", $buildDir)
if ($Target) { $buildArgs += @("--target", $Target) }
& $cmake @buildArgs
if ($LASTEXITCODE -ne 0) { throw "Build failed ($LASTEXITCODE)" }

Write-Host ""
Write-Host "Artifacts:"
Get-ChildItem $buildDir -File | Where-Object { $_.Extension -in @("", ".so") -and $_.Name -notlike "*.ninja*" } |
    ForEach-Object { "  {0}  ({1:N0} bytes)" -f $_.FullName, $_.Length }
