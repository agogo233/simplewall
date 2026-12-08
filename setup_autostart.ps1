<#
.SYNOPSIS
Verify and configure simplewall silent elevated autostart (skip-UAC).

.DESCRIPTION
Manual prerequisites (on Windows, once):
  1) Put simplewall.exe in a non-user-writable folder (e.g. C:\Program Files\simplewall).
  2) Run it as administrator and check "Skip User Account Control prompt warning"
     in Settings -> General. This creates the scheduled task "simplewallTask".
This script only:
  - checks the exe folder is not writable by normal users
  - verifies "simplewallTask" exists with highest run level and matching action path
  - sets the HKCU Run entry (name "simplewall", data "<exe>" -minimized)
It never creates or modifies the scheduled task itself; the task is owned by simplewall.
Use -Rollback to remove the Run entry; remove the task via simplewall settings.
#>
[CmdletBinding()]
param(
    [string] $ExePath,
    [switch] $Rollback
)

$ErrorActionPreference = 'Stop'
$runKey = 'HKCU:\Software\Microsoft\Windows\CurrentVersion\Run'
$valueName = 'simplewall'
$taskName = 'simplewallTask'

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
        throw "Get-ScheduledTask is unavailable; check task $taskName manually."
    }
    $task = Get-ScheduledTask -TaskName $taskName -ErrorAction SilentlyContinue
    if (-not $task) {
        Write-Host "[!] Scheduled task '$taskName' not found."
        Write-Host "    Run simplewall.exe as administrator once and check"
        Write-Host "    'Skip User Account Control prompt warning' in Settings -> General."
        if (Get-ItemProperty -Path $runKey -Name $valueName -ErrorAction SilentlyContinue) {
            Write-Host "[!] Autostart entry is present; remove it until the task is configured."
        }
        throw "Scheduled task $taskName is not configured."
    }
    $actions = @($task.Actions)
    if ($actions.Count -ne 1) { throw "Task $taskName has $($actions.Count) actions; expected 1." }
    $taskExe = ($actions[0].Execute -replace '^"|"$', '').Trim()
    if ($taskExe -ine $ExpectedExe) { throw "Task action path mismatch: '$taskExe' != '$ExpectedExe'." }
    if ($task.Principal.RunLevel -ne 'Highest') { throw "Task $taskName is not set to highest run level." }
    if ($task.Principal.LogonType -ne 'Interactive') { throw "Task $taskName has unexpected logon type." }
    Write-Host "[OK] Scheduled task: $taskName (highest, interactive, action path matches)"
}

if (-not $ExePath) {
    $candidates = @((Join-Path $PSScriptRoot 'simplewall.exe'), (Join-Path $PSScriptRoot 'bin\64\simplewall.exe'))
    $ExePath = $candidates | Where-Object { Test-Path -LiteralPath $_ -PathType Leaf } | Select-Object -First 1
}
if (-not $ExePath) { throw 'Specify -ExePath with the full path to simplewall.exe.' }
$exe = [IO.Path]::GetFullPath($ExePath.Trim('"'))
if (-not (Test-Path -LiteralPath $exe -PathType Leaf)) { throw "simplewall.exe not found: $exe" }

if ($Rollback) {
    if (Get-ItemProperty -Path $runKey -Name $valueName -ErrorAction SilentlyContinue) {
        Remove-ItemProperty -Path $runKey -Name $valueName -ErrorAction Stop
        Write-Host "[OK] Removed autostart entry: $valueName"
    } else {
        Write-Host "[OK] Autostart entry not present: $valueName"
    }
    Write-Host '[i] The scheduled task belongs to simplewall; remove it by unchecking the option in settings.'
    return
}

$folder = Split-Path -Parent $exe
if (-not (Test-SecureLocation $folder)) {
    Write-Host "[!] Folder is writable by normal users (elevation risk): $folder"
    Write-Host "    Move simplewall.exe to C:\Program Files\simplewall first, then rerun."
    exit 1
}
Write-Host "[OK] Secure location: $exe"

Test-SkipUacTask $exe

if (-not (Test-Path $runKey)) { New-Item -Path $runKey -Force | Out-Null }
$data = '"{0}" -minimized' -f $exe
Set-ItemProperty -Path $runKey -Name $valueName -Value $data -Type String
$actual = (Get-ItemProperty -Path $runKey -Name $valueName).$valueName
if ($actual -ne $data) { throw 'Autostart entry verification failed.' }
Write-Host "[OK] Autostart: $valueName = $data"

Write-Host 'Done. After reboot simplewall should start silently with admin rights.'
