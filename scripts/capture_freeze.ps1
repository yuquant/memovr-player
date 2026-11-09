# Capture Quest logs/memory around a reproducible freeze.
# Usage: powershell -NoProfile -File scripts\capture_freeze.ps1 [-Minutes 30]
# Stop early: create logs\capture\stop (any content).

param(
    [string]$OutDir = "logs\capture",
    [int]$Minutes = 30
)

$ErrorActionPreference = 'Continue'
New-Item -ItemType Directory -Force -Path $OutDir | Out-Null
$stamp = Get-Date -Format 'yyyyMMdd_HHmmss'
$logPath = Join-Path $OutDir "logcat_$stamp.txt"
$watchPath = Join-Path $OutDir "watch_$stamp.txt"
$script:adb = (Get-Command adb -ErrorAction Stop).Source

function Write-W([string]$msg) {
    $line = "{0} {1}" -f (Get-Date -Format 'HH:mm:ss.fff'), $msg
    Add-Content -Path $watchPath -Value $line -Encoding utf8
}

function Write-Raw([string[]]$lines) {
    foreach ($l in $lines) {
        if ($null -ne $l -and $l.Trim().Length -gt 0) {
            Add-Content -Path $watchPath -Value ("    " + $l.TrimEnd()) -Encoding utf8
        }
    }
}

function Invoke-Adb([string]$argLine, [int]$TimeoutMs = 4000) {
    $psi = New-Object System.Diagnostics.ProcessStartInfo
    $psi.FileName = $script:adb
    $psi.Arguments = $argLine
    $psi.RedirectStandardOutput = $true
    $psi.RedirectStandardError = $true
    $psi.UseShellExecute = $false
    $psi.CreateNoWindow = $true
    $sw = [System.Diagnostics.Stopwatch]::StartNew()
    $p = [System.Diagnostics.Process]::Start($psi)
    $outTask = $p.StandardOutput.ReadToEndAsync()
    $null = $p.StandardError.ReadToEndAsync()
    if (-not $p.WaitForExit($TimeoutMs)) {
        try { $p.Kill() } catch { }
        return @{ Ok = $false; TimedOut = $true; Ms = $TimeoutMs; Text = '' }
    }
    $sw.Stop()
    $text = ''
    try { $text = $outTask.Result } catch { }
    return @{ Ok = ($p.ExitCode -eq 0); TimedOut = $false; Ms = $sw.ElapsedMilliseconds; Text = $text }
}

Write-W "START outdir=$OutDir logcat=$logPath"

$null = Invoke-Adb 'logcat -c' 3000

$logcatProc = Start-Process -FilePath $script:adb `
    -ArgumentList 'logcat','-v','threadtime','-b','all' `
    -RedirectStandardOutput $logPath `
    -RedirectStandardError ($logPath + '.err') `
    -PassThru -WindowStyle Hidden
Write-W "logcat pid=$($logcatProc.Id)"

$deadline = (Get-Date).AddMinutes($Minutes)
$fail = 0
$frozenReported = $false
$sample = 0

while ((Get-Date) -lt $deadline) {
    if (Test-Path (Join-Path $OutDir 'stop')) { Write-W 'STOP sentinel'; break }

    $probe = Invoke-Adb 'shell echo ok' 3000
    $sample++
    if ($probe.Ok -and $probe.Text -match 'ok') {
        if ($frozenReported) { Write-W 'ADB_BACK (device responsive again)'; $frozenReported = $false }
        $fail = 0
        Write-W ("adb_ok ms={0} n={1}" -f $probe.Ms, $sample)

        if ($sample % 2 -eq 1) {
            $mem = Invoke-Adb 'shell cat /proc/meminfo' 4000
            if ($mem.Text) {
                $keep = @()
                foreach ($l in ($mem.Text -split "`n")) {
                    if ($l -match '^(MemTotal|MemFree|MemAvailable|SwapTotal|SwapFree|Dirty|Writeback):') { $keep += $l }
                }
                Write-Raw $keep
            }
            foreach ($pf in @('/proc/pressure/memory', '/proc/pressure/io', '/proc/pressure/cpu')) {
                $pr = Invoke-Adb ("shell cat " + $pf) 4000
                if ($pr.Text) { Write-Raw @(($pf + " :: " + ($pr.Text -replace "`r?`n", " | "))) }
            }
            $pidOut = Invoke-Adb 'shell pidof com.vrcam.osvplayer' 4000
            $appPid = $pidOut.Text.Trim()
            Write-Raw @("app_pid=" + $appPid)
            if ($appPid -match '^\d+$') {
                $st = Invoke-Adb ("shell cat /proc/" + $appPid + "/status") 4000
                if ($st.Text) {
                    $keep2 = @()
                    foreach ($l in ($st.Text -split "`n")) {
                        if ($l -match '^(VmRSS|VmHWM|VmSwap|Threads):') { $keep2 += $l }
                    }
                    Write-Raw $keep2
                }
                # GPU side of the same process: an 8K pipeline shows up here, not in VmRSS.
                $mi = Invoke-Adb 'shell dumpsys meminfo com.vrcam.osvplayer' 6000
                if ($mi.Text) {
                    foreach ($l in ($mi.Text -split "`n")) {
                        if ($l -match 'GL mtrack|Gfx dev|TOTAL PSS') {
                            Write-Raw @("meminfo " + ($l.Trim() -replace '\s+', ' '))
                        }
                    }
                }
            }
        }
    }
    else {
        $fail++
        $kind = 'FAIL'
        if ($probe.TimedOut) { $kind = 'TIMEOUT' }
        Write-W ("adb_{0} ms={1} consecutive={2}" -f $kind, $probe.Ms, $fail)
        if ($fail -ge 2 -and -not $frozenReported) {
            Write-W 'LIKELY_FROZEN (2+ consecutive probe failures)'
            $frozenReported = $true
        }
    }
    Start-Sleep -Milliseconds 1200
}

Write-W 'END'
try { if (-not $logcatProc.HasExited) { Stop-Process -Id $logcatProc.Id -Force } } catch { }
if (Test-Path $logPath) { Write-W ("logcat bytes=" + (Get-Item $logPath).Length) }
