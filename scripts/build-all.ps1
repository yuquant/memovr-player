# Build every MemoVR flavor/type, verify the APK signature, and stage
# versioned copies under dist/ for the stores.
#
#   powershell -ExecutionPolicy Bypass -File .\scripts\build-all.ps1
#   powershell -ExecutionPolicy Bypass -File .\scripts\build-all.ps1 -Type Release
#   powershell -ExecutionPolicy Bypass -File .\scripts\build-all.ps1 -Type Both -Clean
#
# Exit code is non-zero if any variant fails to build or fails signature check.
[CmdletBinding()]
param(
    [ValidateSet('Debug', 'Release', 'Both')]
    [string]$Type = 'Both',
    [switch]$Clean,
    [string]$OutDir = 'dist'
)

$ErrorActionPreference = 'Stop'
$Root = Split-Path -Parent $PSScriptRoot
Set-Location $Root

# --- toolchain --------------------------------------------------------------
if (-not $env:JAVA_HOME -or -not (Test-Path (Join-Path $env:JAVA_HOME 'bin\java.exe'))) {
    $fallbackJdk = 'C:\Program Files\Microsoft\jdk-17.0.20.101-hotspot'
    if (Test-Path (Join-Path $fallbackJdk 'bin\java.exe')) {
        $env:JAVA_HOME = $fallbackJdk
    } else {
        throw 'JAVA_HOME is not set and the default JDK 17 path was not found. See the dev environment doc.'
    }
}

$sdk = if ($env:ANDROID_SDK_ROOT) { $env:ANDROID_SDK_ROOT }
       elseif ($env:ANDROID_HOME) { $env:ANDROID_HOME }
       else { 'C:\Android\Sdk' }
if (-not (Test-Path $sdk)) { throw "Android SDK not found: $sdk" }
$env:ANDROID_SDK_ROOT = $sdk
$env:ANDROID_HOME = $sdk

$apksigner = Join-Path $sdk 'build-tools\34.0.0\apksigner.bat'
if (-not (Test-Path $apksigner)) {
    $bt = Get-ChildItem (Join-Path $sdk 'build-tools') -Directory -ErrorAction SilentlyContinue |
        Sort-Object Name -Descending | Select-Object -First 1
    if ($bt) { $apksigner = Join-Path $bt.FullName 'apksigner.bat' }
}
if (-not (Test-Path $apksigner)) { throw "apksigner not found under $sdk\build-tools" }

# --- version (single source of truth: android/build.gradle) ------------------
$gradleFile = Join-Path $Root 'android\build.gradle'
$versionMatch = Select-String -Path $gradleFile -Pattern 'def appVersionName\s*=\s*"(\d+\.\d+\.\d+)"' |
    Select-Object -First 1
if (-not $versionMatch) { throw "def appVersionName not found in $gradleFile" }
$versionName = $versionMatch.Matches[0].Groups[1].Value
$v = $versionName.Split('.')
$versionCode = [int]$v[0] * 10000 + [int]$v[1] * 100 + [int]$v[2]
Write-Host "MemoVR $versionName (versionCode $versionCode)" -ForegroundColor Cyan

# --- build ------------------------------------------------------------------
$types = if ($Type -eq 'Both') { @('Debug', 'Release') } else { @($Type) }
$tasks = @()
foreach ($t in $types) {
    foreach ($f in @('Pico', 'Quest')) { $tasks += "assemble$f$t" }
}

Push-Location (Join-Path $Root 'android')
try {
    if ($Clean) {
        & .\gradlew.bat clean --no-daemon --console=plain
        if ($LASTEXITCODE -ne 0) { throw "gradle clean failed (exit $LASTEXITCODE)" }
    }
    & .\gradlew.bat $tasks --no-daemon --console=plain
    if ($LASTEXITCODE -ne 0) { throw "gradle $($tasks -join ' ') failed (exit $LASTEXITCODE)" }
} finally {
    Pop-Location
}

# --- verify + stage ---------------------------------------------------------
$dest = Join-Path $Root $OutDir
New-Item -ItemType Directory -Force -Path $dest | Out-Null

$rows = @()
foreach ($t in $types) {
    $lower = $t.ToLower()
    foreach ($f in @('pico', 'quest')) {
        $apk = Join-Path $Root "android\build\outputs\apk\$f\$lower\MemoVR-$f-$lower.apk"
        if (-not (Test-Path -LiteralPath $apk)) { throw "APK missing: $apk" }

        $verifyText = (& $apksigner verify --verbose $apk 2>&1) -join "`n"
        if ($LASTEXITCODE -ne 0) { throw "signature verification failed: $apk`n$verifyText" }
        # apksigner prints: "Verified using v2 scheme (APK Signature Scheme v2): true"
        $v2 = $verifyText -match 'v2 scheme[^:]*:\s*true'

        $targetName = "MemoVR-$versionName-$f-$lower.apk"
        Copy-Item -LiteralPath $apk -Destination (Join-Path $dest $targetName) -Force
        $rows += [pscustomobject]@{
            Flavor = $f
            Type   = $t
            SizeMB = [math]::Round((Get-Item -LiteralPath $apk).Length / 1MB, 2)
            V2     = $v2
            File   = Join-Path $OutDir $targetName
        }
    }
}

$rows | Format-Table -AutoSize
Write-Host "Staged in $dest" -ForegroundColor Green
Write-Host "Next: upload pico/*.apk to Pico Store, quest/*.apk to Meta Quest Store. Tag with: git tag -a v$versionName"
