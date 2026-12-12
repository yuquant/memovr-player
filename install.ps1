# Build APK and install to a connected Pico over ADB.
# Usage:  powershell -ExecutionPolicy Bypass -File D:\projects\vr_cam_player\install.ps1
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $MyInvocation.MyCommand.Path
$env:JAVA_HOME = 'C:\Program Files\Microsoft\jdk-17.0.20.101-hotspot'
$env:ANDROID_SDK_ROOT = 'C:\Android\Sdk'
$adb = Join-Path $env:ANDROID_SDK_ROOT 'platform-tools\adb.exe'
$apk = Join-Path $root 'MemoVR.apk'

if (-not (Test-Path $adb)) {
    throw "adb not found: $adb"
}

$flavor = if ($env:VR_FLAVOR) { $env:VR_FLAVOR } else { 'pico' }
$assembleTask = "assemble$($flavor.Substring(0,1).ToUpper() + $flavor.Substring(1))Debug"
$builtApk = Join-Path $root "android\build\outputs\apk\$flavor\debug\MemoVR-$flavor-debug.apk"

# Keep in-app About page in sync with the repo guide before compile.
# Build the Chinese filename via code points so the .ps1 need not be UTF-8 with BOM.
$guideName = -join ([char[]]@(0x8F6F, 0x4EF6, 0x4F7F, 0x7528, 0x8BF4, 0x660E)) + '.md'
$guideSrc = Join-Path $root $guideName
$guideDstDir = Join-Path $root 'android\app\assets'
$guideDst = Join-Path $guideDstDir 'user_guide.md'
if (-not (Test-Path -LiteralPath $guideSrc)) {
    # Fallback: any root *.md other than readme.md
    $guideSrc = Get-ChildItem -LiteralPath $root -File -Filter '*.md' |
        Where-Object { $_.Name -notin @('readme.md', 'README.md') } |
        Select-Object -First 1 -ExpandProperty FullName
}
if (-not $guideSrc -or -not (Test-Path -LiteralPath $guideSrc)) {
    throw "guide md not found under $root"
}
New-Item -ItemType Directory -Force -Path $guideDstDir | Out-Null
Copy-Item -LiteralPath $guideSrc -Destination $guideDst -Force
Write-Host "Synced guide -> $guideDst"

Set-Location (Join-Path $root 'android')
& .\gradlew.bat $assembleTask --no-daemon
if ($LASTEXITCODE -ne 0) { throw "gradle build failed" }
if (-not (Test-Path $builtApk)) {
    throw "APK not found: $builtApk"
}
Copy-Item -Force $builtApk $apk

$devices = & $adb devices
# Keep only the serial of rows whose state is exactly "device" (skip offline /
# unauthorized). A row looks like "PA811...  device  product:Phoenix ...".
$serials = @($devices | ForEach-Object {
    if ($_ -match '^(\S+)\s+device\b') { $Matches[1] }
})
if ($serials.Count -eq 0) {
    Write-Host ''
    Write-Host 'No Pico on ADB. Enable developer mode + USB debugging, then:'
    Write-Host "  $adb devices"
    Write-Host 'Wireless:'
    Write-Host "  $adb tcpip 5555"
    Write-Host "  $adb connect <headset-ip>:5555"
    Write-Host "APK is ready at $apk"
    exit 1
}

# Pick a target when several devices are attached (e.g. a headset plus the OS6
# emulator, which is exactly what caused "more than one device/emulator").
# Explicit ADB_SERIAL wins; otherwise prefer a real headset over an emulator.
# If still ambiguous, ask instead of guessing.
$serial = $env:ADB_SERIAL
if ($serial -and $serials -notcontains $serial) {
    throw "ADB_SERIAL='$serial' is not connected. Connected: $($serials -join ', ')"
}
if (-not $serial) {
    if ($serials.Count -eq 1) {
        $serial = $serials[0]
    } else {
        $physical = @($serials | Where-Object { $_ -notlike 'emulator-*' })
        if ($physical.Count -eq 1) {
            $serial = $physical[0]
            Write-Host "Multiple ADB devices; picked headset $serial (set ADB_SERIAL to override)."
        } else {
            Write-Host ''
            Write-Host 'Multiple ADB devices; cannot pick one automatically:'
            $serials | ForEach-Object { Write-Host "  $_" }
            Write-Host 'Re-run with:  $env:ADB_SERIAL = "<serial>"; .\install.ps1'
            throw 'Ambiguous ADB device target'
        }
    }
}
$adbAt = @('-s', $serial)
Write-Host "Target device: $serial"

& $adb @adbAt install -r $apk
if ($LASTEXITCODE -ne 0) {
    # The headset often still carries a locally built debug package with a higher
    # versionCode (a temporary version bump, an older checkout). adb then refuses with
    # INSTALL_FAILED_VERSION_DOWNGRADE even though this is only a debug redeploy.
    # Retry with --downgrade; app data (playback positions, favorites, settings) is kept.
    Write-Host ''
    Write-Host 'Install refused (usually INSTALL_FAILED_VERSION_DOWNGRADE: headset has a newer build).'
    Write-Host 'Retrying with --downgrade; app data is preserved...'
    & $adb @adbAt install -r -d $apk
}
if ($LASTEXITCODE -ne 0) { throw "adb install failed on $serial" }
Write-Host "Installed. Color debug: adb logcat -s player:E"
Write-Host "A cycle mode  B reset knobs  X limited  Y hide patch"
Write-Host "Right stick Y=exposure X=contrast  Left stick Y=gamma X=sat"
