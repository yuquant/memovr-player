# Sync Pico-only VibeLab submission repo from the dev repo's current HEAD.
# Run from anywhere; paths are resolved relative to this script.

$ErrorActionPreference = 'Stop'

$ToolDir    = Split-Path -Parent $MyInvocation.MyCommand.Path
$DevRepo    = Split-Path -Parent (Split-Path -Parent $ToolDir)   # vr-player
$TargetRepo = Join-Path (Split-Path -Parent $DevRepo) 'vr-player-psp'
$Templates  = Join-Path $ToolDir 'templates'
$Tmp        = Join-Path $env:TEMP ('vibelab-sync-' + [guid]::NewGuid().ToString('N'))

if (-not (Test-Path $DevRepo))   { throw "Dev repo not found: $DevRepo" }
if (-not (Test-Path $TargetRepo)){ throw "Target repo not found: $TargetRepo" }

Write-Host "Dev   : $DevRepo"
Write-Host "Target: $TargetRepo"

# 1. Export tracked files only (no keystore / local.properties / build output).
#    Do NOT pipe binary git output through PowerShell - use an intermediate file.
New-Item -ItemType Directory -Force -Path $Tmp | Out-Null
$Archive = Join-Path $Tmp 'android.tar'
git -C $DevRepo archive HEAD android -o $Archive
if ($LASTEXITCODE -ne 0) { throw "git archive failed with exit code $LASTEXITCODE" }
tar -xf $Archive -C $Tmp
if ($LASTEXITCODE -ne 0) { throw "tar extract failed with exit code $LASTEXITCODE" }
$Exported = Join-Path $Tmp 'android'
if (-not (Test-Path $Exported)) { throw 'git archive did not produce android/ directory' }

# 2. Replace target contents (keep .git).
Get-ChildItem -Force -Path $TargetRepo | Where-Object { $_.Name -ne '.git' } |
    Remove-Item -Recurse -Force
Copy-Item -Path (Join-Path $Exported '*') -Destination $TargetRepo -Recurse -Force

# 3. Derive the submission version from the dev build.gradle: bump minor, reset patch.
#    (1.32.0 -> 1.33.0). VibeLab builds live on their own version line.
$devGradle = Get-Content -Raw (Join-Path $Exported 'build.gradle')
if ($devGradle -match 'def appVersionName\s*=\s*"(\d+)\.(\d+)\.(\d+)"') {
    $major = [int]$Matches[1]; $minor = [int]$Matches[2] + 1
    $version = "$major.$minor.0"
} else {
    throw 'Cannot read appVersionName from dev build.gradle'
}
# templates/build.gradle currently carries 1.33.0 as the placeholder value.
$placeholder = '1\.33\.0'
Write-Host "Version: $version"

# 4. Apply VibeLab templates and substitute version.
$buildTemplate = Get-Content -Raw (Join-Path $Templates 'build.gradle')
$buildTemplate = $buildTemplate -replace $placeholder, $version
# Windows PowerShell 5.1's -Encoding utf8 writes a BOM; Groovy rejects a leading BOM.
[System.IO.File]::WriteAllText(
    (Join-Path $TargetRepo 'build.gradle'),
    $buildTemplate,
    (New-Object System.Text.UTF8Encoding $false))

Copy-Item (Join-Path $Templates 'AndroidManifest.xml') (Join-Path $TargetRepo 'app/AndroidManifest.xml') -Force
Copy-Item (Join-Path $Templates 'gradle.properties')   (Join-Path $TargetRepo 'gradle.properties') -Force
Copy-Item (Join-Path $Templates 'settings.gradle')     (Join-Path $TargetRepo 'settings.gradle') -Force
Copy-Item (Join-Path $Templates 'gradle-wrapper.properties') (Join-Path $TargetRepo 'gradle/wrapper/gradle-wrapper.properties') -Force
Copy-Item (Join-Path $Templates 'gitignore')           (Join-Path $TargetRepo '.gitignore') -Force
Copy-Item (Join-Path $Templates 'README.md')           (Join-Path $TargetRepo 'README.md') -Force

# 5. Remove Quest flavor files and anything signing-related from the export.
Remove-Item -Recurse -Force -ErrorAction SilentlyContinue (Join-Path $TargetRepo 'jniLibs_quest')
Remove-Item -Recurse -Force -ErrorAction SilentlyContinue (Join-Path $TargetRepo 'app/manifests')
Remove-Item -Force -ErrorAction SilentlyContinue (Join-Path $TargetRepo 'keystore.properties.example')
Remove-Item -Force -ErrorAction SilentlyContinue (Join-Path $TargetRepo 'keystore.properties')
Remove-Item -Recurse -Force -ErrorAction SilentlyContinue (Join-Path $TargetRepo 'keystore')

# 6. Safety check: no secrets in the submission tree.
$forbidden = @('local.properties', 'keystore.properties', '*.jks', '*.keystore', 'deploy_key', 'id_rsa')
$bad = @()
foreach ($f in $forbidden) {
    $bad += Get-ChildItem -Path $TargetRepo -Filter $f -Recurse -Force -ErrorAction SilentlyContinue
}
if ($bad.Count -gt 0) {
    $bad | ForEach-Object { Write-Error "Forbidden file: $($_.FullName)" }
    throw 'Submission repo contains sensitive files; aborting.'
}

Remove-Item -Recurse -Force $Tmp
Write-Host 'Sync done. Next: cd vr-player-psp && ./gradlew assembleRelease'
