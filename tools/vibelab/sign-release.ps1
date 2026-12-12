# Sign the PICO VibeLab (vr-player-psp) unsigned release APK with the project's
# official release keystore, producing an installable APK for real-device testing.
#
# The submission repo stays unsigned ON PURPOSE (Vibe Lab signs it uniformly),
# so this script lives in the dev repo and never touches the psp build config.
# Keystore secrets are read from android/keystore.properties (gitignored).
#
# Usage:
#   powershell -NoProfile -ExecutionPolicy Bypass -File tools\vibelab\sign-release.ps1
#   powershell ... -SkipBuild        # reuse the existing unsigned APK
#   powershell ... -Version 1.33.0   # override the output version label

param(
    [switch]$SkipBuild,
    [string]$Version
)

$ErrorActionPreference = 'Stop'

$ToolDir = Split-Path -Parent $MyInvocation.MyCommand.Path
$DevRepo = Split-Path -Parent (Split-Path -Parent $ToolDir)          # vr-player
$PspRepo = Join-Path (Split-Path -Parent $DevRepo) 'vr-player-psp'
$DistDir = Join-Path $ToolDir 'dist'

# --- 1. Resolve keystore settings from the dev repo (never committed) ---
$KsProps = Join-Path $DevRepo 'android/keystore.properties'
if (-not (Test-Path $KsProps)) { throw "keystore.properties not found: $KsProps" }

$ks = @{}
foreach ($line in Get-Content $KsProps) {
    if ($line -match '^\s*([^#=]+)=(.*)$') {
        $ks[$Matches[1].Trim()] = $Matches[2].Trim()
    }
}
$storeFileRel = $ks['storeFile']
$storePass    = $ks['storePassword']
$keyAlias     = $ks['keyAlias']
$keyPass      = $ks['keyPassword']
if (-not $storeFileRel -or -not $storePass -or -not $keyAlias -or -not $keyPass) {
    throw 'keystore.properties is missing storeFile/storePassword/keyAlias/keyPassword'
}
$StoreFile = Join-Path (Join-Path $DevRepo 'android') $storeFileRel
if (-not (Test-Path $StoreFile)) { throw "Keystore not found: $StoreFile" }

# --- 2. Locate apksigner (latest installed build-tools) ---
$btRoot = $env:ANDROID_HOME
if (-not $btRoot -or -not (Test-Path $btRoot)) { $btRoot = 'C:/Android/Sdk' }
$btRoot = Join-Path $btRoot 'build-tools'
$latestBt = Get-ChildItem -Directory $btRoot -ErrorAction Stop |
            Sort-Object { [version]($_.Name -replace '[^0-9.].*$','') } -Descending |
            Select-Object -First 1
if (-not $latestBt) { throw "No build-tools found under $btRoot" }
$Apksigner = Join-Path $latestBt.FullName 'apksigner.bat'
if (-not (Test-Path $Apksigner)) { throw "apksigner not found: $Apksigner" }
Write-Host "Keystore : $StoreFile (alias $keyAlias)"
Write-Host "Signer   : $Apksigner"

# --- 3. Build the unsigned APK from the submission repo (unless skipped) ---
if (-not $SkipBuild) {
    Write-Host 'Building unsigned release APK in vr-player-psp ...'
    Push-Location $PspRepo
    try {
        & .\gradlew assembleRelease --no-daemon --console=plain
    } finally {
        Pop-Location
    }
    if ($LASTEXITCODE -ne 0) { throw "assembleRelease failed with exit code $LASTEXITCODE" }
}

$unsigned = Get-ChildItem (Join-Path $PspRepo 'build/outputs/apk/release') -Filter '*release-unsigned.apk' |
            Select-Object -First 1
if (-not $unsigned) { throw 'Unsigned release APK not found; run without -SkipBuild first.' }

# --- 4. Determine output version label ---
if (-not $Version) {
    $gradle = Get-Content -Raw (Join-Path $PspRepo 'build.gradle')
    if ($gradle -match 'def appVersionName\s*=\s*"([^"]+)"') {
        $Version = $Matches[1]
    } else {
        $Version = 'unknown'
    }
}
New-Item -ItemType Directory -Force -Path $DistDir | Out-Null
$signed = Join-Path $DistDir "MemoVR-$Version-signed.apk"

# --- 5. Sign v1 + v2 + v3 with the official key ---
Copy-Item $unsigned.FullName $signed -Force
Write-Host "Signing -> $signed"
& $Apksigner sign `
    --ks $StoreFile `
    --ks-key-alias $keyAlias `
    --ks-pass "pass:$storePass" `
    --key-pass "pass:$keyPass" `
    --v1-signing-enabled true `
    --v2-signing-enabled true `
    --v3-signing-enabled true `
    --min-sdk-version 26 `
    $signed
if ($LASTEXITCODE -ne 0) { throw "apksigner sign failed with exit code $LASTEXITCODE" }

# --- 6. Verify and print summary ---
Write-Host 'Verifying signature ...'
& $Apksigner verify --verbose --min-sdk-version 26 $signed
if ($LASTEXITCODE -ne 0) { throw "apksigner verify failed with exit code $LASTEXITCODE" }

Write-Host ''
Write-Host '=== DONE ==='
Write-Host "Signed APK: $signed"
Write-Host "Install on a real Pico device:"
Write-Host "  adb install -r `"$signed`""
Write-Host 'NOTE: this uses the official keystore. If the device has an older build'
Write-Host '      signed with a DIFFERENT key (e.g. a debug build), uninstall it first.'
