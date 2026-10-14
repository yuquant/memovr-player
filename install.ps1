# Build APK and install to a connected Pico over ADB.
# Usage:  powershell -ExecutionPolicy Bypass -File D:\projects\vr_cam_player\install.ps1
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $MyInvocation.MyCommand.Path
$env:JAVA_HOME = 'C:\Program Files\Microsoft\jdk-17.0.20.101-hotspot'
$env:ANDROID_SDK_ROOT = 'C:\Android\Sdk'
$adb = Join-Path $env:ANDROID_SDK_ROOT 'platform-tools\adb.exe'
$apk = Join-Path $root 'OSV-VR-Player.apk'

if (-not (Test-Path $adb)) {
    throw "adb not found: $adb"
}

$flavor = if ($env:VR_FLAVOR) { $env:VR_FLAVOR } else { 'pico' }
$assembleTask = "assemble$($flavor.Substring(0,1).ToUpper() + $flavor.Substring(1))Debug"
$builtApk = Join-Path $root "android\build\outputs\apk\$flavor\debug\OsvVrPlayer-$flavor-debug.apk"

Set-Location (Join-Path $root 'android')
& .\gradlew.bat $assembleTask --no-daemon
if ($LASTEXITCODE -ne 0) { throw "gradle build failed" }
if (-not (Test-Path $builtApk)) {
    throw "APK not found: $builtApk"
}
Copy-Item -Force $builtApk $apk

$devices = & $adb devices
$ready = $devices | Select-String -Pattern 'device$'
if (-not $ready) {
    Write-Host ''
    Write-Host 'No Pico on ADB. Enable developer mode + USB debugging, then:'
    Write-Host "  $adb devices"
    Write-Host 'Wireless:'
    Write-Host "  $adb tcpip 5555"
    Write-Host "  $adb connect <headset-ip>:5555"
    Write-Host "APK is ready at $apk"
    exit 1
}

& $adb install -r $apk
if ($LASTEXITCODE -ne 0) { throw "adb install failed" }
Write-Host "Installed. Color debug: adb logcat -s player:E"
Write-Host "A cycle mode  B reset knobs  X limited  Y hide patch"
Write-Host "Right stick Y=exposure X=contrast  Left stick Y=gamma X=sat"
