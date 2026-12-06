# Capture the live dashboard (Windows, headless Edge).
#   powershell -File host/screenshot.ps1 [-Out docs/img/dashboard.png] [-Delay 0]
# SPDX-License-Identifier: MIT
param([string]$Out = "$PSScriptRoot\..\docs\img\dashboard.png", [int]$Delay = 0,
      [string]$Url = "http://localhost:8080/", [string]$Size = "1920,1080", [int]$LoadMs = 7000)
$edge = @("${env:ProgramFiles(x86)}\Microsoft\Edge\Application\msedge.exe",
          "$env:ProgramFiles\Microsoft\Edge\Application\msedge.exe") | Where-Object { Test-Path $_ } | Select-Object -First 1
if (-not $edge) { throw "Microsoft Edge not found" }
Start-Sleep $Delay
$prof = "$env:TEMP\pitstop-edge-profile"
New-Item -ItemType Directory -Force (Split-Path $Out) | Out-Null
$p = Start-Process -FilePath $edge -PassThru -ArgumentList "--headless=new", "--disable-gpu", "--hide-scrollbars",
    "--user-data-dir=$prof", "--window-size=$Size", "--timeout=$LoadMs", "--screenshot=$Out", $Url
Start-Sleep 20
# stop only the headless instance started here (it keeps the event stream open)
Get-CimInstance Win32_Process -Filter "Name='msedge.exe'" | Where-Object { $_.CommandLine -match 'pitstop-edge-profile' } |
    ForEach-Object { Stop-Process -Id $_.ProcessId -Force -ErrorAction SilentlyContinue }
Get-Item $Out | Select-Object FullName, Length
