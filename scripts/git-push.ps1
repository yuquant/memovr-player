# Commit tracked changes and push the current branch.
# Does not add untracked files (for example com/).
param(
    [Parameter(Mandatory = $true)]
    [string]$Message
)

$ErrorActionPreference = "Stop"
$Root = Split-Path -Parent $PSScriptRoot
Set-Location $Root

if ([string]::IsNullOrWhiteSpace($Message)) {
    throw "Commit message is empty."
}

git add -u
$staged = git diff --cached --name-only
if (-not $staged) {
    Write-Host "No tracked changes to commit."
} else {
    git commit -m $Message
    if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
}

git push origin HEAD
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
Write-Host "Pushed $(git rev-parse --abbrev-ref HEAD)."
