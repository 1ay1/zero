# zero's installer, end to end, as a user without admin: install, upgrade
# while a server runs from it, uninstall -- and the profile exactly as before.
#   test-installer.ps1 -Setup zero-windows-x86_64-setup.exe -Version 0.5.1
param([string]$Setup = 'C:\Develop\Temp\setup\zero-windows-x86_64-setup.exe', [string]$Version = '')
$ErrorActionPreference = 'Stop'
$setup = (Resolve-Path $Setup).Path
$dir = Join-Path ([IO.Path]::GetTempPath()) 'zero-installer-test'
$env:ZERO_SOCKET = Join-Path ([IO.Path]::GetTempPath()) 'zero-installer-sock\s.sock'; $env:ZERO_STATE = ''
$fails = 0
New-Item -ItemType Directory -Force (Split-Path $env:ZERO_SOCKET) | Out-Null
$pathBefore = [Environment]::GetEnvironmentVariable('Path', 'User')
$frag = "$env:LOCALAPPDATA\Microsoft\Windows Terminal\Fragments\zero\zero.json"
$lnk = "$env:APPDATA\Microsoft\Windows\Start Menu\Programs\zero.lnk"
$key = 'HKCU:\Software\Microsoft\Windows\CurrentVersion\Uninstall\{6F1C9E2A-6A0B-4C1D-9E8B-2E5A7D3C0F51}_is1'
function check($ok, $what) { if (-not $ok) { $script:fails++ }; "{0} {1}" -f ($(if ($ok) { 'ok  ' } else { 'FAIL' })), $what }

$elevated = ([Security.Principal.WindowsPrincipal][Security.Principal.WindowsIdentity]::GetCurrent()).IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)
"(this shell elevated: $elevated)"

# 1. install
$p = Start-Process $setup -ArgumentList '/VERYSILENT','/SUPPRESSMSGBOXES','/NORESTART',"/DIR=$dir" -PassThru -Wait
check ($p.ExitCode -eq 0) "install exits 0"
check (Test-Path "$dir\zero.exe") "zero.exe installed"
check ((& "$dir\zero.exe" version) -match [regex]::Escape($Version)) "it runs"
$path = [Environment]::GetEnvironmentVariable('Path', 'User')
check (($path -split ';') -contains $dir) "on the user PATH"
check (Test-Path $lnk) "Start menu entry"
check ((Test-Path $frag) -and ((Get-Content $frag -Raw | ConvertFrom-Json).profiles[0].commandline -like "*zero-installer-test\zero.exe*")) "Windows Terminal profile (valid JSON)"
check ((Get-ItemProperty $key -ErrorAction SilentlyContinue).DisplayName -eq 'zero') "in Apps & features (HKCU)"

# 2. upgrade while a server runs from it
& "$dir\zero.exe" new -d keep | Out-Null
$p = Start-Process $setup -ArgumentList '/VERYSILENT','/SUPPRESSMSGBOXES','/NORESTART',"/DIR=$dir" -PassThru -Wait
check ($p.ExitCode -eq 0) "reinstall over a running server exits 0"
check ((Get-ChildItem $dir -Filter 'zero.exe.old-*').Count -eq 1) "the running exe was set aside"
check (((& "$dir\zero.exe" ls --tsv) -join "`n") -match 'keep') "the window kept running through it"
check (([Environment]::GetEnvironmentVariable('Path', 'User') -split ';' | ? { $_ -eq $dir }).Count -eq 1) "PATH not added twice"

# 3. uninstall
$p = Start-Process "$dir\unins000.exe" -ArgumentList '/VERYSILENT','/SUPPRESSMSGBOXES','/NORESTART' -PassThru -Wait
Start-Sleep 2
check (-not (Test-Path "$dir\zero.exe")) "uninstall removed zero.exe"
check (-not (Get-Process zero -ErrorAction SilentlyContinue)) "the server was stopped"
check ([Environment]::GetEnvironmentVariable('Path', 'User') -eq $pathBefore) "user PATH exactly as before"
check (-not (Test-Path $lnk)) "Start menu entry gone"
check (-not (Test-Path $frag)) "Terminal profile gone"
check (-not (Test-Path $key)) "gone from Apps & features"
Remove-Item -Recurse -Force $dir, (Split-Path $env:ZERO_SOCKET) -ErrorAction SilentlyContinue
exit $fails
