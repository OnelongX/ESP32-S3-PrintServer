#Requires -Version 5.1
<#
.SYNOPSIS
    Cross-worktree lock for the single OnePrint board and its serial port.

.DESCRIPTION
    Multiple sessions/worktrees share one ESP32 and one COM port. File writes are
    isolated by git worktrees, but builds, flashes, serial readers, USB/IP
    attaches and printer tests are not. This lock is a convention: take it before
    any operation that touches the board and release it afterwards.

    The lock file lives next to the repositories (default:
    <Desktop>\esp32\.device-lock), so every worktree sees the same file.

.PARAMETER Action
    run | acquire | release | status
    run takes the lock, executes -Command, and always releases it.

.PARAMETER Command
    Script block to run under the lock (used by -Action run).

.PARAMETER Purpose
    Free text recorded in the lock, e.g. "flash 0.3.114-usbip-eoj".

.PARAMETER Port
    Serial port to guard. Default COM6.

.PARAMETER StaleMinutes
    A lock whose owner process is gone, or older than this, is treated as stale.

.EXAMPLE
    .\device-lock.ps1 run -Purpose "flash 0.3.114-usbip-eoj" -Command {
        & esptool --port COM6 --baud 460800 write-flash 0x20000 build-usbip\usb_host_probe.bin
    }
#>
[CmdletBinding()]
param(
    [ValidateSet('run', 'acquire', 'release', 'status')][string]$Action = 'status',
    [scriptblock]$Command,
    [string]$Purpose = 'device',
    [string]$Port = 'COM6',
    [int]$StaleMinutes = 120
)

$ErrorActionPreference = 'Stop'
$repo = Split-Path -Parent $PSScriptRoot
$root = Split-Path -Parent $repo
$lockPath = Join-Path $root '.device-lock'

function Get-Owner {
    if (-not (Test-Path -LiteralPath $lockPath)) { return $null }
    try { return Get-Content -LiteralPath $lockPath -Raw | ConvertFrom-Json } catch { return $null }
}

function Get-ActiveBoardProcesses {
    Get-CimInstance Win32_Process -ErrorAction SilentlyContinue | Where-Object {
        $_.ProcessId -ne $PID -and $_.CommandLine -and
        $_.CommandLine -notmatch 'device-lock\.ps1' -and
        ($_.CommandLine -match 'esptool' -or $_.CommandLine -match 'idf\.py' -or
         $_.CommandLine -match 'serial_reader' -or
         ($_.CommandLine -match [regex]::Escape($Port) -and $_.Name -match 'python|esptool|powershell')) -and
        $_.Name -notmatch 'DeepSeek'
    } | Select-Object ProcessId, Name, CommandLine
}

function Test-Stale($owner) {
    if (-not $owner) { return $true }
    $alive = Get-Process -Id ([int]$owner.pid) -ErrorAction SilentlyContinue
    if (-not $alive) { return $true }
    try {
        $age = (Get-Date) - [datetime]$owner.time
        if ($age.TotalMinutes -gt $StaleMinutes) { return $true }
    } catch { return $true }
    return $false
}

function Acquire-Lock {
    $owner = Get-Owner
    if ($owner -and -not (Test-Stale $owner)) {
        throw "Device lock held by pid $($owner.pid) since $($owner.time): $($owner.purpose)"
    }
    if ($owner) { Remove-Item -LiteralPath $lockPath -Force -ErrorAction SilentlyContinue }
    $procs = @(Get-ActiveBoardProcesses)
    if ($procs) {
        throw "Board is busy (esptool/serial/$Port): $($procs.ProcessId -join ', ')"
    }
    $record = [pscustomobject]@{
        pid      = $PID
        time     = (Get-Date).ToString('o')
        purpose  = $Purpose
        port     = $Port
        worktree = $repo
        user     = [Security.Principal.WindowsIdentity]::GetCurrent().Name
    } | ConvertTo-Json -Compress
    $stream = [IO.File]::Open($lockPath, [IO.FileMode]::CreateNew, [IO.FileAccess]::Write, [IO.FileShare]::None)
    try {
        $bytes = [Text.Encoding]::UTF8.GetBytes($record)
        $stream.Write($bytes, 0, $bytes.Length)
    } finally { $stream.Dispose() }
    Write-Host "Lock acquired: $record"
}

function Release-Lock {
    $owner = Get-Owner
    if (-not $owner) { return }
    if ([int]$owner.pid -ne $PID -and -not (Test-Stale $owner)) {
        throw "Lock is owned by pid $($owner.pid) ($($owner.purpose)); release from that session"
    }
    Remove-Item -LiteralPath $lockPath -Force -ErrorAction SilentlyContinue
    Write-Host 'Lock released'
}

switch ($Action) {
    'status' {
        $owner = Get-Owner
        if ($owner) {
            $state = if (Test-Stale $owner) { 'STALE' } else { 'HELD' }
            "Lock: $state"
            $owner | ConvertTo-Json -Compress
        } else { 'Lock: free' }
        $procs = @(Get-ActiveBoardProcesses)
        if ($procs) { 'Board processes:'; $procs | Format-Table -AutoSize -Wrap | Out-String -Width 180 }
        else { 'Board processes: none' }
    }
    'acquire' { Acquire-Lock }
    'release' { Release-Lock }
    'run' {
        if (-not $Command) { throw 'run requires -Command { ... }' }
        Acquire-Lock
        try { & $Command } finally { Release-Lock }
    }
}
