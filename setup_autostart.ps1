<#
.SYNOPSIS
Configure simplewall silent elevated autostart via a dedicated scheduled task.

.DESCRIPTION
Manual prerequisites (on Windows, once):
  1) Put simplewall.exe in a non-user-writable folder (e.g. C:\Program Files\simplewall).
  2) Run it as administrator and check "Skip User Account Control prompt warning"
     in Settings -> General. This creates the scheduled task "simplewallTask"
     (used for manual non-elevated launches; keep it checked).
This script:
  - checks the exe folder is not writable by normal users
  - verifies "simplewallTask" exists with highest run level and matching action path
  - registers the scheduled task "SimplewallAutostart" (at logon with a
    delay, -DelaySeconds parameter, default 10s, highest run level,
    interactive) to start simplewall minimized and elevated
  - removes the HKCU Run entry (name "simplewall") to avoid double startup
Leave "Load on startup" unchecked in simplewall settings; the Run entry it
manages is superseded by the scheduled task.
Use -Rollback to remove the scheduled task and restore the Run entry.
Requires elevated PowerShell (task registration and rollback need admin rights).
#>
[CmdletBinding()]
param(
    [string] $ExePath,
    [int] $DelaySeconds = 10,
    [switch] $Rollback
)

$ErrorActionPreference = 'Stop'
$runKey = 'HKCU:\Software\Microsoft\Windows\CurrentVersion\Run'
$valueName = 'simplewall'
$taskName = 'SimplewallAutostart'
$skipuacTaskName = 'simplewallTask'

function Test-SecureLocation {
    param([string] $Path)
    try { $acl = Get-Acl -LiteralPath $Path -ErrorAction Stop } catch { return $false }
    $write = [Security.AccessControl.FileSystemRights]::Write -bor
              [Security.AccessControl.FileSystemRights]::Modify -bor
              [Security.AccessControl.FileSystemRights]::FullControl -bor
              [Security.AccessControl.FileSystemRights]::Delete -bor
              [Security.AccessControl.FileSystemRights]::ChangePermissions -bor
              [Security.AccessControl.FileSystemRights]::TakeOwnership
    $sids = @(
        [Security.Principal.WindowsIdentity]::GetCurrent().User.Value,
        'S-1-1-0',
        'S-1-5-7',
        'S-1-5-11',
        'S-1-5-32-545',
        'S-1-5-32-546'
    )
    foreach ($rule in $acl.Access) {
        if ($rule.AccessControlType -ne 'Allow') { continue }
        try { $sid = $rule.IdentityReference.Translate([Security.Principal.SecurityIdentifier]).Value }
        catch { continue }
        if ($sids -notcontains $sid) { continue }
        if (($rule.FileSystemRights -band $write) -ne 0) { return $false }
    }
    return $true
}

function Test-SkipUacTask {
    param([string] $ExpectedExe)
    if (-not (Get-Command Get-ScheduledTask -ErrorAction SilentlyContinue)) {
        throw "Get-ScheduledTask is unavailable; check task $skipuacTaskName manually."
    }
    $task = Get-ScheduledTask -TaskName $skipuacTaskName -ErrorAction SilentlyContinue
    if (-not $task) {
        Write-Host "[!] Scheduled task '$skipuacTaskName' not found."
        Write-Host "    Run simplewall.exe as administrator once and check"
        Write-Host "    'Skip User Account Control prompt warning' in Settings -> General."
        if (Get-ItemProperty -Path $runKey -Name $valueName -ErrorAction SilentlyContinue) {
            Write-Host "[!] Autostart entry is present; remove it until the task is configured."
        }
        throw "Scheduled task $skipuacTaskName is not configured."
    }
    $actions = @($task.Actions)
    if ($actions.Count -ne 1) { throw "Task $skipuacTaskName has $($actions.Count) actions; expected 1." }
    $taskExe = ($actions[0].Execute -replace '^"|"$', '').Trim()
    if ($taskExe -ine $ExpectedExe) { throw "Task action path mismatch: '$taskExe' != '$ExpectedExe'." }
    if ($task.Principal.RunLevel -ne 'Highest') { throw "Task $skipuacTaskName is not set to highest run level." }
    if ($task.Principal.LogonType -ne 'Interactive') { throw "Task $skipuacTaskName has unexpected logon type." }
    Write-Host "[OK] Scheduled task: $skipuacTaskName (highest, interactive, action path matches)"
}

if (-not $ExePath) {
    $candidates = @((Join-Path $PSScriptRoot 'simplewall.exe'), (Join-Path $PSScriptRoot 'bin\64\simplewall.exe'))
    $ExePath = $candidates | Where-Object { Test-Path -LiteralPath $_ -PathType Leaf } | Select-Object -First 1
}
if (-not $ExePath) { throw 'Specify -ExePath with the full path to simplewall.exe.' }
$exe = [IO.Path]::GetFullPath($ExePath.Trim('"'))
if (-not (Test-Path -LiteralPath $exe -PathType Leaf)) { throw "simplewall.exe not found: $exe" }
if ($DelaySeconds -lt 0) { throw 'DelaySeconds must be greater than or equal to 0.' }

if ($Rollback) {
    if (Get-ScheduledTask -TaskName $taskName -ErrorAction SilentlyContinue) {
        Unregister-ScheduledTask -TaskName $taskName -Confirm:$false
        Write-Host "[OK] Removed scheduled task: $taskName"
    } else {
        Write-Host "[i] Scheduled task not present: $taskName"
    }
    if (-not (Test-Path $runKey)) { New-Item -Path $runKey -Force | Out-Null }
    $data = '"{0}" -minimized' -f $exe
    Set-ItemProperty -Path $runKey -Name $valueName -Value $data -Type String
    $actual = (Get-ItemProperty -Path $runKey -Name $valueName).$valueName
    if ($actual -ne $data) { throw 'Autostart entry verification failed.' }
    Write-Host "[OK] Restored autostart entry: $valueName = $data"
    Write-Host '[i] Alternatively check "Load on startup" in simplewall settings.'
    return
}

$identity = [Security.Principal.WindowsIdentity]::GetCurrent()
$caller = New-Object Security.Principal.WindowsPrincipal($identity)
if (-not $caller.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)) {
    throw 'Run this script from an elevated (administrator) PowerShell.'
}

$folder = Split-Path -Parent $exe
if (-not (Test-SecureLocation $folder)) {
    Write-Host "[!] Folder is writable by normal users (elevation risk): $folder"
    Write-Host "    Move simplewall.exe to C:\Program Files\simplewall first, then rerun."
    exit 1
}
Write-Host "[OK] Secure location: $exe"

Test-SkipUacTask $exe

$action = New-ScheduledTaskAction -Execute $exe -Argument '-minimized'
$trigger = New-ScheduledTaskTrigger -AtLogOn
$trigger.Delay = 'PT{0}S' -f $DelaySeconds
$taskPrincipal = New-ScheduledTaskPrincipal -UserId "$env:USERDOMAIN\$env:USERNAME" -LogonType Interactive -RunLevel Highest
$settings = New-ScheduledTaskSettingsSet -ExecutionTimeLimit ([TimeSpan]::Zero) -AllowStartIfOnBatteries -DontStopIfGoingOnBatteries -DontStopOnIdleEnd -MultipleInstances IgnoreNew -StartWhenAvailable

Register-ScheduledTask -TaskName $taskName -Action $action -Trigger $trigger -Principal $taskPrincipal -Settings $settings -Force | Out-Null
Write-Host "[OK] Scheduled task: $taskName (at logon, +${DelaySeconds}s, highest, interactive)"

if (Get-ItemProperty -Path $runKey -Name $valueName -ErrorAction SilentlyContinue) {
    Remove-ItemProperty -Path $runKey -Name $valueName -ErrorAction Stop
    Write-Host "[OK] Removed autostart entry: $valueName"
} else {
    Write-Host "[i] Autostart entry not present: $valueName"
}

$task = Get-ScheduledTask -TaskName $taskName
if ($task.Principal.RunLevel -ne 'Highest') { throw "Task $taskName is not set to highest run level." }
if ($task.Principal.LogonType -ne 'Interactive') { throw "Task $taskName has unexpected logon type." }
if ($DelaySeconds -gt 0) {
    $registered_delay = @($task.Triggers)[0].Delay
    if ("$registered_delay" -ine ('PT{0}S' -f $DelaySeconds)) { throw "Task $taskName delay not registered (got '$registered_delay')." }
}

Write-Host 'Done. After reboot simplewall starts silently with admin rights.'
