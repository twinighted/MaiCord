<#
.SYNOPSIS
  Long-run stability and memory soak monitor for MaiCord on Windows.

.DESCRIPTION
  Samples a running MaiCord process every -IntervalSeconds seconds and appends one CSV row per sample:
  timestamp, working set (MB), private bytes (MB), CPU percent since the previous sample, thread count,
  handle count and GDI/USER object counts. It runs for -Hours hours (default 10), or until the process exits.
  Use it to check that memory stays flat and CPU stays at zero at idle. Leave MaiCord running normally
  (you may switch channels, open images, minimize to the tray, or enter Deep Sleep while it monitors).

  Nothing is installed and no administrator rights are needed. Results go to %USERPROFILE%\MaiCord-soak.csv.

.EXAMPLE
  powershell -ExecutionPolicy Bypass -File tools\windows_soak.ps1 -Hours 10 -IntervalSeconds 30
#>
param(
    [string]$ProcessName = "MaiCord",
    [double]$Hours = 10,
    [int]$IntervalSeconds = 30,
    [string]$OutputPath = (Join-Path $env:USERPROFILE "MaiCord-soak.csv")
)

$ErrorActionPreference = "Stop"
$deadline = (Get-Date).AddHours($Hours)
$previousCpu = $null
$previousTime = $null
$samples = 0
$peakWorkingSet = 0.0
$maxCpu = 0.0

if (-not (Test-Path -LiteralPath $OutputPath)) {
    "timestamp,working_set_mb,private_mb,cpu_percent,threads,handles,gdi_objects,user_objects" | Out-File -LiteralPath $OutputPath -Encoding ASCII
}
Write-Host ("soak: monitoring '{0}' for {1} h every {2} s -> {3}" -f $ProcessName, $Hours, $IntervalSeconds, $OutputPath)

while ((Get-Date) -lt $deadline) {
    $process = Get-Process -Name $ProcessName -ErrorAction SilentlyContinue | Select-Object -First 1
    if (-not $process) {
        if ($samples -gt 0) {
            Write-Host "soak: the process exited; stopping."
            break
        }
        Write-Host "soak: waiting for $ProcessName to start..."
        Start-Sleep -Seconds $IntervalSeconds
        continue
    }
    try {
        $now = Get-Date
        $cpuSeconds = $process.TotalProcessorTime.TotalSeconds
        $cpuPercent = 0.0
        if ($null -ne $previousCpu -and $null -ne $previousTime) {
            $elapsed = ($now - $previousTime).TotalSeconds
            if ($elapsed -gt 0) {
                $cpuPercent = [math]::Round(100.0 * ($cpuSeconds - $previousCpu) / $elapsed / [Environment]::ProcessorCount, 2)
                if ($cpuPercent -lt 0) { $cpuPercent = 0.0 }
            }
        }
        $previousCpu = $cpuSeconds
        $previousTime = $now
        $workingMb = [math]::Round($process.WorkingSet64 / 1MB, 1)
        $privateMb = [math]::Round($process.PrivateMemorySize64 / 1MB, 1)
        if ($workingMb -gt $peakWorkingSet) { $peakWorkingSet = $workingMb }
        if ($cpuPercent -gt $maxCpu) { $maxCpu = $cpuPercent }
        $gdi = 0; $user = 0
        try {
            Add-Type -TypeDefinition @"
using System;
using System.Runtime.InteropServices;
public static class MaiCordSoakNative {
    [DllImport("user32.dll")] public static extern uint GetGuiResources(IntPtr hProcess, uint flags);
}
"@ -ErrorAction SilentlyContinue
            $gdi = [MaiCordSoakNative]::GetGuiResources($process.Handle, 0)
            $user = [MaiCordSoakNative]::GetGuiResources($process.Handle, 1)
        } catch { }
        $line = "{0},{1},{2},{3},{4},{5},{6},{7}" -f $now.ToString("yyyy-MM-dd HH:mm:ss"), $workingMb, $privateMb, $cpuPercent, $process.Threads.Count, $process.HandleCount, $gdi, $user
        Add-Content -LiteralPath $OutputPath -Value $line -Encoding ASCII
        $samples++
        Write-Host ("soak #{0}: RAM {1} MB (private {2} MB) CPU {3}% threads {4} handles {5}" -f $samples, $workingMb, $privateMb, $cpuPercent, $process.Threads.Count, $process.HandleCount)
    } catch {
        Write-Host ("soak: sample failed: {0}" -f $_.Exception.Message)
    }
    Start-Sleep -Seconds $IntervalSeconds
}
$summary = "soak: {0} samples, peak working set {1} MB, max CPU {2}%, log {3}" -f $samples, $peakWorkingSet, $maxCpu, $OutputPath
Write-Host $summary
