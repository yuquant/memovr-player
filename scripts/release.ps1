# Cut a release: bump the version, build both flavors, tag, and publish a GitHub
# Release with both APKs attached.
#
#   powershell -ExecutionPolicy Bypass -File .\scripts\release.ps1 -Version 1.29.0
#   ... -Version 1.29.0 -NotesFile 发布说明.md -Yes
#   ... -Version 1.29.0 -DryRun
#
# It stops before pushing unless -Yes is given, and never touches the stores:
# upload dist/*.apk to Pico Store / Meta Quest Store yourself.
[CmdletBinding()]
param(
    [Parameter(Mandatory = $true)]
    [ValidatePattern('^\d+\.\d+\.\d+$')]
    [string]$Version,
    [string]$NotesFile = '',
    [string]$Message = '',
    [switch]$SkipPush,
    [switch]$SkipUpload,
    [switch]$AllowDirty,
    [switch]$DryRun,
    [switch]$Yes
)

$ErrorActionPreference = 'Stop'
$Root = Split-Path -Parent $PSScriptRoot
Set-Location $Root

$gradlePath = Join-Path $Root 'android\build.gradle'

function Get-RepoVersion {
    $m = Select-String -Path $gradlePath -Pattern 'def appVersionName\s*=\s*"(\d+\.\d+\.\d+)"' | Select-Object -First 1
    if (-not $m) { throw 'def appVersionName not found in android/build.gradle' }
    return $m.Matches[0].Groups[1].Value
}

function ConvertTo-Code([string]$v) {
    $p = $v.Split('.')
    return [int]$p[0] * 10000 + [int]$p[1] * 100 + [int]$p[2]
}

$currentVersion = Get-RepoVersion
$currentCode = ConvertTo-Code $currentVersion
$newCode = ConvertTo-Code $Version
if ($newCode -le $currentCode) {
    throw "Version $Version (versionCode $newCode) must be greater than current $currentVersion (versionCode $currentCode)."
}

Write-Host 'Release plan' -ForegroundColor Cyan
Write-Host "  version : $currentVersion ($currentCode) -> $Version ($newCode)"
Write-Host '  build   : assemblePicoRelease assembleQuestRelease -> dist/'
if (-not $SkipPush) {
    Write-Host "  git     : commit bump, tag v$Version, push HEAD + tag"
}
if (-not $SkipUpload) {
    Write-Host "  github  : gh release create v$Version with dist/MemoVR-$Version-*.apk"
}
if ($NotesFile) {
    Write-Host "  notes   : $NotesFile"
} else {
    Write-Host '  notes   : none (pass -NotesFile for release notes)'
}

if ($DryRun) {
    Write-Host 'Dry run - nothing changed.' -ForegroundColor Yellow
    return
}

# Only the version bump itself may be dirty; anything else would land in the tag.
$dirty = @(git status --porcelain | Where-Object { $_ -match '^[ MARCUD][MARCUD]' })
$dirtyOther = @($dirty | Where-Object { $_ -notmatch 'android/build\.gradle' })
if ($dirtyOther.Count -gt 0 -and -not $AllowDirty) {
    $dirtyOther | ForEach-Object { Write-Host "  $_" }
    throw 'Working tree has other tracked changes. Commit or stash them, or pass -AllowDirty.'
}

if (-not $Yes) {
    $answer = Read-Host "Continue? [y/N]"
    if ($answer -notmatch '^(y|yes)$') {
        Write-Host 'Aborted.'
        return
    }
}

# --- 1. bump version --------------------------------------------------------
$content = Get-Content -LiteralPath $gradlePath -Raw
$updated = [regex]::Replace($content, 'def appVersionName\s*=\s*"\d+\.\d+\.\d+"', "def appVersionName = `"$Version`"")
if ($updated -eq $content) { throw 'versionName replacement did not change android/build.gradle' }
$utf8NoBom = New-Object System.Text.UTF8Encoding($false)
[System.IO.File]::WriteAllText($gradlePath, $updated, $utf8NoBom)
Write-Host "Bumped android/build.gradle -> $Version" -ForegroundColor Green

# --- 2. build + stage -------------------------------------------------------
& (Join-Path $PSScriptRoot 'build-all.ps1') -Type Release
if ($LASTEXITCODE -ne 0) { throw "build-all.ps1 failed (exit $LASTEXITCODE)" }

# --- 3. commit + tag + push -------------------------------------------------
$commitMsg = if ($Message) { "$Version $Message" } else { $Version }
if (-not $SkipPush) {
    & git add android/build.gradle
    if ($LASTEXITCODE -ne 0) { throw 'git add failed' }
    & git commit -m $commitMsg
    if ($LASTEXITCODE -ne 0) { throw 'git commit failed' }

    & git tag -a "v$Version" -m $commitMsg
    if ($LASTEXITCODE -ne 0) { throw "git tag v$Version failed (tag already exists?)" }

    & git push origin HEAD
    if ($LASTEXITCODE -ne 0) { throw 'git push HEAD failed' }
    & git push origin "v$Version"
    if ($LASTEXITCODE -ne 0) { throw "git push v$Version failed" }
    Write-Host "Tagged and pushed v$Version" -ForegroundColor Green
} else {
    Write-Host 'Skipped git commit/tag/push (-SkipPush).' -ForegroundColor Yellow
}

# --- 4. GitHub Release ------------------------------------------------------
if ($SkipUpload) {
    Write-Host 'Skipped GitHub Release (-SkipUpload).' -ForegroundColor Yellow
    return
}

$gh = Get-Command gh -ErrorAction SilentlyContinue
if (-not $gh) {
    Write-Warning 'GitHub CLI (gh) not found; upload dist/*.apk manually.'
    return
}

$assets = @(Get-ChildItem (Join-Path $Root 'dist') -Filter "MemoVR-$Version-*.apk" -ErrorAction SilentlyContinue |
    ForEach-Object { $_.FullName })
if ($assets.Count -eq 0) { throw "No APKs staged in dist/ for $Version" }

$ghArgs = @('release', 'create', "v$Version", '--title', $Version)
if ($NotesFile -and (Test-Path -LiteralPath $NotesFile)) {
    $ghArgs += @('--notes-file', (Resolve-Path -LiteralPath $NotesFile).Path)
} else {
    $ghArgs += @('--notes', $Version)
}
$ghArgs += $assets

& gh $ghArgs
if ($LASTEXITCODE -ne 0) { throw 'gh release create failed' }

Write-Host ''
Write-Host "Release v$Version ready." -ForegroundColor Green
Write-Host "  Pico Store : dist\MemoVR-$Version-pico-release.apk"
Write-Host "  Meta Quest : dist\MemoVR-$Version-quest-release.apk"
Write-Host '  Remember to add the version entry to CHANGELOG.md if you have not already.'
