<#
.SYNOPSIS
  Long-run stability, memory and CPU soak monitor for MaiCord on Windows.

.DESCRIPTION
  Samples a running MaiCord process every -IntervalSeconds seconds (default 30) for -Hours hours
  (default 10), or until the process exits. Each sample is appended to a CSV file with:
  timestamp, phase, working set (MB), private bytes (MB), CPU percent since the previous sample,
  thread count, handle count, GDI object count, USER object count and context switches per minute.

  The script computes a baseline per phase from the first -WarmupSamples samples of that phase
  (default 4). After warmup it checks a rolling average of the last -SustainedSamples samples
  (default 3) against the baseline. A metric fails when the rolling average exceeds:

      baseline + max(absolute floor, baseline * MaxGrowthPercent / 100)

  Default floors and limits:
      working set: 12 MB floor     private bytes: 8 MB floor     percent: 10%
      threads:      4 floor         handles:      20 floor
      GDI objects:  8 floor         USER objects: 8 floor
  Set a floor to 0 to check only the percentage for RAM metrics. Growth failures print a
  "GROWTH" line when first seen, are listed in the summary, and make the script exit with code 2.
  The script keeps sampling to the end of the run unless -FailFast is given.

  Phase markers: use -PhaseFile with a plain text file whose last non-empty line names the current
  phase. Recognized names (case-insensitive): normal (aliases active, awake), minimized (alias min),
  and "deep sleep" (aliases sleep, deep_sleep, deep-sleep). The phase is stored in the CSV and
  every phase gets a per-phase RAM/CPU report and its own baseline. A missing or unknown marker
  keeps the previous phase.

  CPU percent is normalized by logical processor count (100% = all logical cores busy), like Task
  Manager. GDI/USER counts use user32!GetGuiResources through built-in .NET P/Invoke; if that is
  unavailable the columns are 0. The script needs no admin rights and no external modules.

  Wake/context-switch samples: every interval also reads the process's threads through
  Win32_PerfRawData_PerfProc_Thread and writes context_switches_per_min (all threads, summed,
  normalised to a minute). This is the Windows-side wake proxy for the idle, minimized and Deep
  Sleep phases; the exact main-loop wake counts come from tools\perf\run_perf.ps1 (phases
  idle_static, idle_final and idle_hidden). If the counter is unavailable the column stays 0.

  Measurement phases (all numbers below are Windows-only except where noted in the report):
  1. 10-minute idle CPU + idle wakes:
       powershell -ExecutionPolicy Bypass -File tools\windows_soak.ps1 -Hours 0.1667 -IntervalSeconds 15 `
         -OutputPath "$env:TEMP\maicord-idle10.csv" -PhaseFilesDirectory "$env:TEMP\maicord-phases"
     Bring the window to the foreground, leave it idle, and read the normal phase's avg_cpu_percent
     and avg_ctx_switches_per_min (or wakes/min from run_perf). Switch phases by copying the marker:
       Copy-Item "$env:TEMP\maicord-phases\phase-minimized.txt" "$env:TEMP\maicord-phases\phase-current.txt"
       Copy-Item "$env:TEMP\maicord-phases\phase-deep-sleep.txt" "$env:TEMP\maicord-phases\phase-current.txt"
     Minimize the window (or enter Deep Sleep) after copying the matching phase file.
  2. Main-loop wakes/min in idle and minimized (short, exact); Deep Sleep uses the soak phase:
       powershell -ExecutionPolicy Bypass -File tools\perf\run_perf.ps1 -Runs 2
     Read the 'wakes' column for idle_static (idle), idle_final (idle after the workload) and
     idle_hidden (minimized) and divide by the phase's ms/60000. The probe documents its phase
     durations in tools\perf\README.md. For Deep Sleep, copy phase-deep-sleep.txt over phase-current.txt
     while the app is in Deep Sleep: the phase's avg_cpu_percent, avg_private_mb and
     avg_ctx_switches_per_min show the CPU, RAM and thread activity left after the UI, renderer and
     caches are torn down (the account worker stays alive for RPC by design, so read the measured
     values rather than expecting zero). The Auto Deep Sleep timer policy itself is covered by
     maicord_tray_click; the full teardown and wake path is only exercised on a running Windows
     build (manual or soak).
  3. Startup to window and first content:
       powershell -ExecutionPolicy Bypass -File tools\perf\run_perf.ps1 -ProductionStartup -Runs 5
     The table prints process TTFF (first successful Present = window) and app TTFF; the named
     startup points include window_shown, ui_ready, frame_begin and account_ui_initialized.
     The offline probe's startup table prints first_present_ms, ready_ms and history_ms; ready_ms
     is the restored shell (window) and history_ms is the first message content.
  4. RAM returns to baseline after 50k-message scroll and channel switching:
       powershell -ExecutionPolicy Bypass -File tools\perf\run_perf.ps1 -Runs 2
     The memory snapshot table shows private/resident bytes at shell, after_scroll and end;
     the offline probe scrolls 90 notches (loading older history) and switches 24 channels.
     The exact 50,000-message resident-window and history-cache caps are asserted locally and on
     Windows by the registered tests maicord_history_retry and maicord_history_page_cache.

  Phase files: pass -PhaseFilesDirectory DIR to write phase-normal.txt, phase-minimized.txt,
  phase-deep-sleep.txt and phase-current.txt (initial value normal) there. Unless -PhaseFile is
  given, the script follows phase-current.txt. Switch phases by copying or writing one marker
  into phase-current.txt.

  Exit codes: 0 = soak finished, no growth beyond the thresholds; 2 = growth detected;
  other non-zero = the script or PowerShell failed.

.PARAMETER ProcessName
  Process name without .exe. Default MaiCord.

.PARAMETER Hours
  Run length in hours. Default 10.

.PARAMETER IntervalSeconds
  Seconds between samples. Default 30.

.PARAMETER OutputPath
  CSV output path. Default %USERPROFILE%\MaiCord-soak.csv. An existing file at this path is moved
  to a timestamped .bak file so each run has a clean baseline.

.PARAMETER SummaryPath
  Text summary path. Default: same folder and base name as OutputPath, with .summary.txt.

.PARAMETER Phase
  Initial phase before any marker is read: normal, minimized or "deep sleep". Default normal.

.PARAMETER PhaseFile
  Optional text file whose last non-empty line is the current phase marker. Write a new line or
  replace the file contents to change phase while the soak runs.

.PARAMETER WarmupSamples
  Samples per phase used for its baseline. Default 4.

.PARAMETER SustainedSamples
  Rolling samples that must stay above the threshold before growth fails. Default 3.

.PARAMETER MaxWorkingSetGrowthMb
  Absolute working set growth floor in MB. Default 12.

.PARAMETER MaxPrivateGrowthMb
  Absolute private bytes growth floor in MB. Default 8.

.PARAMETER MaxGrowthPercent
  Relative growth allowance in percent of the phase baseline. Default 10.

.PARAMETER MaxThreadGrowth
  Absolute thread count growth floor. Default 4.

.PARAMETER MaxHandleGrowth
  Absolute handle count growth floor. Default 20.

.PARAMETER MaxGdiGrowth
  Absolute GDI object growth floor. Default 8.

.PARAMETER MaxUserGrowth
  Absolute USER object growth floor. Default 8.

.PARAMETER FailFast
  Stop and write the summary as soon as a growth check fails.

.EXAMPLE
  powershell -ExecutionPolicy Bypass -File tools\windows_soak.ps1 -Hours 10 -IntervalSeconds 30

.EXAMPLE
  # Track normal, minimized and Deep Sleep phases in CSV and summary.
  $marker = Join-Path $env:TEMP "maicord-phase.txt"
  "normal" | Set-Content -LiteralPath $marker
  powershell -ExecutionPolicy Bypass -File tools\windows_soak.ps1 -Hours 10 -PhaseFile $marker
  # In another shell while it runs:
  "minimized" | Set-Content -LiteralPath $marker
  "deep sleep" | Set-Content -LiteralPath $marker
  "normal" | Set-Content -LiteralPath $marker

.EXAMPLE
  # Stricter thresholds and stop at the first sustained growth.
  powershell -ExecutionPolicy Bypass -File tools\windows_soak.ps1 -Hours 10 -MaxPrivateGrowthMb 4 -MaxWorkingSetGrowthMb 6 -FailFast
#>
param(
    [string]$ProcessName = "MaiCord",
    [ValidateRange(0.01, 720)][double]$Hours = 10,
    [ValidateRange(1, 3600)][int]$IntervalSeconds = 30,
    [string]$OutputPath = (Join-Path $env:USERPROFILE "MaiCord-soak.csv"),
    [string]$SummaryPath = "",
    [string]$Phase = "normal",
    [string]$PhaseFile = "",
    [string]$PhaseFilesDirectory = "",
    [ValidateRange(1, 1000)][int]$WarmupSamples = 4,
    [ValidateRange(1, 1000)][int]$SustainedSamples = 3,
    [ValidateRange(0, 100000)][double]$MaxWorkingSetGrowthMb = 12.0,
    [ValidateRange(0, 100000)][double]$MaxPrivateGrowthMb = 8.0,
    [ValidateRange(0, 1000)][double]$MaxGrowthPercent = 10.0,
    [ValidateRange(0, 100000)][int]$MaxThreadGrowth = 4,
    [ValidateRange(0, 100000)][int]$MaxHandleGrowth = 20,
    [ValidateRange(0, 100000)][int]$MaxGdiGrowth = 8,
    [ValidateRange(0, 100000)][int]$MaxUserGrowth = 8,
    [switch]$FailFast
)

$ErrorActionPreference = "Stop"

function ConvertTo-PhaseName {
    param([string]$Text)
    if ($null -eq $Text) { return $null }
    $value = $Text.Trim().ToLowerInvariant()
    $value = [System.Text.RegularExpressions.Regex]::Replace($value, "[_\-]+", " ")
    $value = [System.Text.RegularExpressions.Regex]::Replace($value, "\s+", " ")
    switch ($value) {
        "normal" { return "normal" }
        "active" { return "normal" }
        "awake" { return "normal" }
        "minimized" { return "minimized" }
        "minimised" { return "minimized" }
        "min" { return "minimized" }
        "tray" { return "minimized" }
        "deep sleep" { return "deep sleep" }
        "deepsleep" { return "deep sleep" }
        "sleep" { return "deep sleep" }
        "asleep" { return "deep sleep" }
        default { return $null }
    }
}

function Get-AllowedGrowth {
    param([double]$Baseline, [double]$Floor, [double]$Percent)
    $relative = $Baseline * $Percent / 100.0
    if ($relative -gt $Floor) { return $relative }
    return $Floor
}

function New-PhaseState {
    return [pscustomobject]@{
        Samples = 0
        SumWorkingSet = 0.0
        MaxWorkingSet = 0.0
        SumPrivate = 0.0
        MaxPrivate = 0.0
        SumCpu = 0.0
        MaxCpu = 0.0
        SumContextPerMin = 0.0
        MaxContextPerMin = 0.0
        MaxThreads = 0
        MaxHandles = 0
        MaxGdi = 0
        MaxUser = 0
        WarmupWorkingSet = 0.0
        WarmupPrivate = 0.0
        WarmupThreads = 0.0
        WarmupHandles = 0.0
        WarmupGdi = 0.0
        WarmupUser = 0.0
        BaselineSet = $false
        BaselineWorkingSet = 0.0
        BaselinePrivate = 0.0
        BaselineThreads = 0.0
        BaselineHandles = 0.0
        BaselineGdi = 0.0
        BaselineUser = 0.0
        RollingWorkingSet = (New-Object System.Collections.ArrayList)
        RollingPrivate = (New-Object System.Collections.ArrayList)
        RollingThreads = (New-Object System.Collections.ArrayList)
        RollingHandles = (New-Object System.Collections.ArrayList)
        RollingGdi = (New-Object System.Collections.ArrayList)
        RollingUser = (New-Object System.Collections.ArrayList)
        Failed = @{}
    }
}

$initialPhase = ConvertTo-PhaseName $Phase
if (-not $initialPhase) {
    throw "Unknown -Phase '$Phase'. Use normal, minimized or 'deep sleep'."
}
$currentPhase = $initialPhase
$Phase = $initialPhase

if ($PhaseFilesDirectory) {
    if (-not (Test-Path -LiteralPath $PhaseFilesDirectory)) {
        New-Item -ItemType Directory -Path $PhaseFilesDirectory -Force | Out-Null
    }
    $phaseFiles = [ordered]@{
        normal = "phase-normal.txt"
        minimized = "phase-minimized.txt"
        "deep sleep" = "phase-deep-sleep.txt"
    }
    foreach ($name in $phaseFiles.Keys) {
        Set-Content -LiteralPath (Join-Path $PhaseFilesDirectory $phaseFiles[$name]) -Value $name -Encoding ASCII
    }
    $activePhaseFile = Join-Path $PhaseFilesDirectory "phase-current.txt"
    Set-Content -LiteralPath $activePhaseFile -Value $initialPhase -Encoding ASCII
    if (-not $PhaseFile) { $PhaseFile = $activePhaseFile }
    Write-Host ("soak: phase files written under {0}; active marker {1}" -f $PhaseFilesDirectory, $activePhaseFile)
}

if (-not $SummaryPath) {
    $directory = Split-Path -Parent $OutputPath
    if (-not $directory) { $directory = "." }
    $summaryName = [System.IO.Path]::GetFileNameWithoutExtension($OutputPath) + ".summary.txt"
    $SummaryPath = Join-Path $directory $summaryName
}

$header = "timestamp,phase,working_set_mb,private_mb,cpu_percent,threads,handles,gdi_objects,user_objects,context_switches_per_min"
if (Test-Path -LiteralPath $OutputPath) {
    $backup = "{0}.{1}.bak" -f $OutputPath, (Get-Date -Format "yyyyMMdd-HHmmss")
    Move-Item -LiteralPath $OutputPath -Destination $backup -Force -ErrorAction Stop
    Write-Host ("soak: moved existing CSV to {0}" -f $backup)
}
$outputDirectory = Split-Path -Parent $OutputPath
if ($outputDirectory -and -not (Test-Path -LiteralPath $outputDirectory)) {
    New-Item -ItemType Directory -Path $outputDirectory -Force | Out-Null
}
Set-Content -LiteralPath $OutputPath -Value $header -Encoding ASCII

$guiResourcesReady = $false
try {
    if (-not ("MaiCordSoakNative" -as [type])) {
        Add-Type -TypeDefinition @"
using System;
using System.Runtime.InteropServices;
public static class MaiCordSoakNative {
    [DllImport("user32.dll")] public static extern uint GetGuiResources(IntPtr hProcess, uint flags);
}
"@ -ErrorAction Stop
    }
    $guiResourcesReady = $true
} catch {
    Write-Host "soak: GDI/USER counters unavailable; those columns stay 0."
}

$deadline = (Get-Date).AddHours($Hours)
$previousCpu = $null
$previousTime = $null
$previousContextSwitches = $null
$previousWakeTime = $null
$previousWakeProcessId = 0
$samples = 0
$peakWorkingSet = 0.0
$maxCpu = 0.0
$failures = (New-Object System.Collections.ArrayList)
$phases = [ordered]@{}
$lastMarkerWarning = ""
$stopEarly = $false

Write-Host ("soak: monitoring '{0}' for {1} h every {2} s -> {3}" -f $ProcessName, $Hours, $IntervalSeconds, $OutputPath)
Write-Host ("soak: summary -> {0}; phase marker file: {1}" -f $SummaryPath, $(if ($PhaseFile) { $PhaseFile } else { '(none)' }))
Write-Host ("soak: thresholds: warmup {0} sample(s), sustained {1} sample(s), RAM growth max(floor, {2}% of baseline): working set {3} MB, private {4} MB; threads {5}, handles {6}, GDI {7}, USER {8}" -f $WarmupSamples, $SustainedSamples, $MaxGrowthPercent, $MaxWorkingSetGrowthMb, $MaxPrivateGrowthMb, $MaxThreadGrowth, $MaxHandleGrowth, $MaxGdiGrowth, $MaxUserGrowth)

while ((Get-Date) -lt $deadline -and -not $stopEarly) {
    $process = Get-Process -Name $ProcessName -ErrorAction SilentlyContinue | Select-Object -First 1
    if (-not $process) {
        if ($samples -gt 0) {
            Write-Host "soak: the process exited; stopping."
            break
        }
        Write-Host ("soak: waiting for {0} to start..." -f $ProcessName)
        Start-Sleep -Seconds $IntervalSeconds
        continue
    }
    $processSampleFailed = $false
    $workingMb = 0.0
    $privateMb = 0.0
    $cpuPercent = 0.0
    $threads = 0
    $handles = 0
    $gdi = 0
    $user = 0
    $contextPerMin = 0.0
    $now = Get-Date
    try {
        $cpuSeconds = $process.TotalProcessorTime.TotalSeconds
        if ($null -ne $previousCpu -and $null -ne $previousTime) {
            $elapsed = ($now - $previousTime).TotalSeconds
            if ($elapsed -gt 0) {
                $cpuPercent = [math]::Round(100.0 * ($cpuSeconds - $previousCpu) / $elapsed / [Environment]::ProcessorCount, 2)
                if ($cpuPercent -lt 0) { $cpuPercent = 0.0 }
            }
        }
        try {
            $threadRows = @(Get-CimInstance -ClassName Win32_PerfRawData_PerfProc_Thread `
                -Filter ("IDProcess={0}" -f $process.Id) -ErrorAction Stop)
            $contextSwitches = 0.0
            foreach ($threadRow in $threadRows) {
                $switches = 0.0
                if ($null -ne $threadRow.ContextSwitchesPerSec -and
                    [double]::TryParse([string]$threadRow.ContextSwitchesPerSec, [ref]$switches)) {
                    $contextSwitches += $switches
                }
            }
            if ($null -ne $previousContextSwitches -and $null -ne $previousWakeTime -and
                $previousWakeProcessId -eq $process.Id) {
                $wakeElapsed = ($now - $previousWakeTime).TotalSeconds
                if ($wakeElapsed -gt 0) {
                    $contextPerMin = [math]::Round(($contextSwitches - $previousContextSwitches) * 60.0 / $wakeElapsed, 1)
                    if ($contextPerMin -lt 0) { $contextPerMin = 0.0 }
                }
            }
            $previousContextSwitches = $contextSwitches
            $previousWakeTime = $now
            $previousWakeProcessId = $process.Id
        } catch {
            $contextPerMin = 0.0
        }
        $previousCpu = $cpuSeconds
        $previousTime = $now
        $workingMb = [math]::Round($process.WorkingSet64 / 1MB, 1)
        $privateMb = [math]::Round($process.PrivateMemorySize64 / 1MB, 1)
        $threads = $process.Threads.Count
        $handles = $process.HandleCount
        if ($workingMb -gt $peakWorkingSet) { $peakWorkingSet = $workingMb }
        if ($cpuPercent -gt $maxCpu) { $maxCpu = $cpuPercent }
        if ($guiResourcesReady) {
            try {
                $nativeHandle = $process.Handle
                $gdi = [MaiCordSoakNative]::GetGuiResources($nativeHandle, 0)
                $user = [MaiCordSoakNative]::GetGuiResources($nativeHandle, 1)
            } catch {
                $gdi = 0
                $user = 0
            }
        }
    } catch {
        $processSampleFailed = $true
        Write-Host ("soak: sample failed: {0}" -f $_.Exception.Message)
    } finally {
        $process.Dispose()
    }
    if ($processSampleFailed) {
        Start-Sleep -Seconds $IntervalSeconds
        continue
    }

    if ($PhaseFile) {
        try {
            if (Test-Path -LiteralPath $PhaseFile) {
                $line = Get-Content -LiteralPath $PhaseFile -ErrorAction Stop |
                    Where-Object { $_.Trim() -ne "" } | Select-Object -Last 1
                if ($null -ne $line) {
                    $nextPhase = ConvertTo-PhaseName $line
                    if ($nextPhase) {
                        if ($nextPhase -ne $currentPhase) {
                            Write-Host ("soak: phase {0} -> {1}" -f $currentPhase, $nextPhase)
                        }
                        $currentPhase = $nextPhase
                    } elseif ($line.Trim() -ne $lastMarkerWarning) {
                        $lastMarkerWarning = $line.Trim()
                        Write-Host ("soak: ignoring unknown phase marker '{0}'" -f $lastMarkerWarning)
                    }
                }
            }
        } catch {
            Write-Host ("soak: phase marker read failed: {0}" -f $_.Exception.Message)
        }
    }

    if (-not $phases.Contains($currentPhase)) {
        $phases[$currentPhase] = New-PhaseState
    }
    $st = $phases[$currentPhase]
    $st.Samples++
    $st.SumWorkingSet += $workingMb
    $st.SumPrivate += $privateMb
    $st.SumCpu += $cpuPercent
    $st.SumContextPerMin += $contextPerMin
    if ($contextPerMin -gt $st.MaxContextPerMin) { $st.MaxContextPerMin = $contextPerMin }
    if ($workingMb -gt $st.MaxWorkingSet) { $st.MaxWorkingSet = $workingMb }
    if ($privateMb -gt $st.MaxPrivate) { $st.MaxPrivate = $privateMb }
    if ($cpuPercent -gt $st.MaxCpu) { $st.MaxCpu = $cpuPercent }
    if ($threads -gt $st.MaxThreads) { $st.MaxThreads = $threads }
    if ($handles -gt $st.MaxHandles) { $st.MaxHandles = $handles }
    if ($gdi -gt $st.MaxGdi) { $st.MaxGdi = $gdi }
    if ($user -gt $st.MaxUser) { $st.MaxUser = $user }

    if ($st.Samples -le $WarmupSamples) {
        $st.WarmupWorkingSet += $workingMb
        $st.WarmupPrivate += $privateMb
        $st.WarmupThreads += $threads
        $st.WarmupHandles += $handles
        $st.WarmupGdi += $gdi
        $st.WarmupUser += $user
        if ($st.Samples -eq $WarmupSamples) {
            $st.BaselineWorkingSet = $st.WarmupWorkingSet / $WarmupSamples
            $st.BaselinePrivate = $st.WarmupPrivate / $WarmupSamples
            $st.BaselineThreads = $st.WarmupThreads / $WarmupSamples
            $st.BaselineHandles = $st.WarmupHandles / $WarmupSamples
            $st.BaselineGdi = $st.WarmupGdi / $WarmupSamples
            $st.BaselineUser = $st.WarmupUser / $WarmupSamples
            $st.BaselineSet = $true
            Write-Host ("soak: phase '{0}' baseline after {1} samples: working set {2:N1} MB, private {3:N1} MB, threads {4:N1}, handles {5:N1}, GDI {6:N1}, USER {7:N1}" -f $currentPhase, $WarmupSamples, $st.BaselineWorkingSet, $st.BaselinePrivate, $st.BaselineThreads, $st.BaselineHandles, $st.BaselineGdi, $st.BaselineUser)
        }
    } else {
        [void]$st.RollingWorkingSet.Add([double]$workingMb)
        [void]$st.RollingPrivate.Add([double]$privateMb)
        [void]$st.RollingThreads.Add([double]$threads)
        [void]$st.RollingHandles.Add([double]$handles)
        [void]$st.RollingGdi.Add([double]$gdi)
        [void]$st.RollingUser.Add([double]$user)
        foreach ($list in @($st.RollingWorkingSet, $st.RollingPrivate, $st.RollingThreads, $st.RollingHandles, $st.RollingGdi, $st.RollingUser)) {
            while ($list.Count -gt $SustainedSamples) { $list.RemoveAt(0) }
        }
        if ($st.BaselineSet -and $st.RollingWorkingSet.Count -ge $SustainedSamples) {
            $metrics = @(
                @{ Key = "working_set_mb"; Label = "working set"; Unit = "MB"; List = $st.RollingWorkingSet; Baseline = $st.BaselineWorkingSet; Floor = $MaxWorkingSetGrowthMb },
                @{ Key = "private_mb"; Label = "private bytes"; Unit = "MB"; List = $st.RollingPrivate; Baseline = $st.BaselinePrivate; Floor = $MaxPrivateGrowthMb },
                @{ Key = "threads"; Label = "threads"; Unit = ""; List = $st.RollingThreads; Baseline = $st.BaselineThreads; Floor = [double]$MaxThreadGrowth },
                @{ Key = "handles"; Label = "handles"; Unit = ""; List = $st.RollingHandles; Baseline = $st.BaselineHandles; Floor = [double]$MaxHandleGrowth },
                @{ Key = "gdi_objects"; Label = "GDI objects"; Unit = ""; List = $st.RollingGdi; Baseline = $st.BaselineGdi; Floor = [double]$MaxGdiGrowth },
                @{ Key = "user_objects"; Label = "USER objects"; Unit = ""; List = $st.RollingUser; Baseline = $st.BaselineUser; Floor = [double]$MaxUserGrowth }
            )
            foreach ($metric in $metrics) {
                $sum = 0.0
                foreach ($value in $metric.List) { $sum += [double]$value }
                $average = $sum / $metric.List.Count
                $allowed = Get-AllowedGrowth $metric.Baseline $metric.Floor $MaxGrowthPercent
                $limit = $metric.Baseline + $allowed
                if ($average -gt $limit -and -not $st.Failed.ContainsKey($metric.Key)) {
                    $unit = $metric.Unit
                    $message = "phase '{0}': {1} rolling average {2:N1}{3} exceeded baseline {4:N1}{3} + allowed {5:N1}{3} (limit {6:N1}{3}) at {7}" -f $currentPhase, $metric.Label, $average, $unit, $metric.Baseline, $allowed, $limit, $now.ToString("yyyy-MM-dd HH:mm:ss")
                    $st.Failed[$metric.Key] = $message
                    [void]$failures.Add($message)
                    Write-Host ("soak: GROWTH {0}" -f $message)
                    if ($FailFast) { $stopEarly = $true }
                }
            }
        }
    }

    $line = "{0},{1},{2},{3},{4},{5},{6},{7},{8},{9}" -f $now.ToString("yyyy-MM-dd HH:mm:ss"), $currentPhase, $workingMb, $privateMb, $cpuPercent, $threads, $handles, $gdi, $user, $contextPerMin
    Add-Content -LiteralPath $OutputPath -Value $line -Encoding ASCII
    $samples++
    Write-Host ("soak #{0}: [{1}] RAM {2} MB (private {3} MB) CPU {4}% threads {5} handles {6} GDI {7} USER {8} ctxsw/min {9}" -f $samples, $currentPhase, $workingMb, $privateMb, $cpuPercent, $threads, $handles, $gdi, $user, $contextPerMin)
    if (-not $stopEarly) { Start-Sleep -Seconds $IntervalSeconds }
}

$summaryLines = New-Object System.Collections.ArrayList
[void]$summaryLines.Add("MaiCord soak summary")
[void]$summaryLines.Add(("process={0} samples={1} interval_s={2} planned_hours={3} finished={4}" -f $ProcessName, $samples, $IntervalSeconds, $Hours, (Get-Date).ToString("yyyy-MM-dd HH:mm:ss")))
[void]$summaryLines.Add(("thresholds: warmup_samples={0} sustained_samples={1} max_growth_percent={2} floors: working_set_mb={3} private_mb={4} threads={5} handles={6} gdi={7} user={8}; allowed_growth=max(floor, baseline*percent/100)" -f $WarmupSamples, $SustainedSamples, $MaxGrowthPercent, $MaxWorkingSetGrowthMb, $MaxPrivateGrowthMb, $MaxThreadGrowth, $MaxHandleGrowth, $MaxGdiGrowth, $MaxUserGrowth))
[void]$summaryLines.Add("phase,samples,avg_working_set_mb,max_working_set_mb,avg_private_mb,max_private_mb,avg_cpu_percent,max_cpu_percent,avg_ctx_switches_per_min,max_ctx_switches_per_min,max_threads,max_handles,max_gdi,max_user,status")

$phaseRows = New-Object System.Collections.ArrayList
foreach ($name in $phases.Keys) {
    $st = $phases[$name]
    $avgWorkingSet = if ($st.Samples -gt 0) { [math]::Round($st.SumWorkingSet / $st.Samples, 1) } else { 0.0 }
    $avgPrivate = if ($st.Samples -gt 0) { [math]::Round($st.SumPrivate / $st.Samples, 1) } else { 0.0 }
    $avgCpu = if ($st.Samples -gt 0) { [math]::Round($st.SumCpu / $st.Samples, 2) } else { 0.0 }
    $avgContextPerMin = if ($st.Samples -gt 0) { [math]::Round($st.SumContextPerMin / $st.Samples, 1) } else { 0.0 }
    $status = if ($st.Failed.Count -gt 0) { "FAIL" } else { "ok" }
    $row = "{0},{1},{2},{3},{4},{5},{6},{7},{8},{9},{10},{11},{12},{13},{14}" -f $name, $st.Samples, $avgWorkingSet, $st.MaxWorkingSet, $avgPrivate, $st.MaxPrivate, $avgCpu, $st.MaxCpu, $avgContextPerMin, $st.MaxContextPerMin, $st.MaxThreads, $st.MaxHandles, $st.MaxGdi, $st.MaxUser, $status
    [void]$phaseRows.Add(("phase '{0}': {1} samples, RAM avg {2:N1} MB (working set max {3:N1} MB), private avg {4:N1} MB (max {5:N1} MB), CPU avg {6:N2}% max {7:N2}%, context switches/min avg {8:N1} max {9:N1}, threads max {10}, handles max {11}, GDI max {12}, USER max {13}, {14}" -f $name, $st.Samples, $avgWorkingSet, $st.MaxWorkingSet, $avgPrivate, $st.MaxPrivate, $avgCpu, $st.MaxCpu, $avgContextPerMin, $st.MaxContextPerMin, $st.MaxThreads, $st.MaxHandles, $st.MaxGdi, $st.MaxUser, $status))
    [void]$summaryLines.Add($row)
}
if ($failures.Count -gt 0) {
    [void]$summaryLines.Add("growth_failures:")
    foreach ($failure in $failures) { [void]$summaryLines.Add("  " + $failure) }
    $result = "FAIL"
    $exitCode = 2
} else {
    $result = "PASS"
    $exitCode = 0
}
[void]$summaryLines.Add(("result={0} exit_code={1}" -f $result, $exitCode))
$summaryDirectory = Split-Path -Parent $SummaryPath
if ($summaryDirectory -and -not (Test-Path -LiteralPath $summaryDirectory)) {
    New-Item -ItemType Directory -Path $summaryDirectory -Force | Out-Null
}
Set-Content -LiteralPath $SummaryPath -Value $summaryLines -Encoding ASCII

Write-Host ""
Write-Host ("soak summary: {0} samples, peak working set {1:N1} MB, max CPU {2}%, result {3}" -f $samples, $peakWorkingSet, $maxCpu, $result)
foreach ($summaryRow in $phaseRows) { Write-Host ("  " + $summaryRow) }
if ($failures.Count -gt 0) {
    Write-Host "growth failures:"
    foreach ($failure in $failures) { Write-Host ("  " + $failure) }
}
Write-Host ("soak: CSV {0}; summary {1}" -f $OutputPath, $SummaryPath)
exit $exitCode
