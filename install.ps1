$ErrorActionPreference = "Stop"

Write-Host "========================================================" -ForegroundColor Cyan
Write-Host "   CAI DAT VELONET OBS PLUGIN v2.1 (144 FPS & PURPLE)  " -ForegroundColor Yellow
Write-Host "========================================================" -ForegroundColor Cyan

# Require Administrator privileges because OBS Studio lives under Program Files
$currentPrincipal = New-Object Security.Principal.WindowsPrincipal([Security.Principal.WindowsIdentity]::GetCurrent())
if (-not $currentPrincipal.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)) {
    Write-Host "[ERROR] Vui long chay install.bat / install.ps1 voi quyen Administrator." -ForegroundColor Red
    Exit 1
}

$obsDir = "C:\Program Files\obs-studio"
if (-not (Test-Path $obsDir)) {
    Write-Host "[ERROR] Khong tim thay thu muc OBS Studio tai: $obsDir" -ForegroundColor Red
    Write-Host "Luu y: Script nay chi chay tren PC1 (may cai OBS Studio 64-bit)." -ForegroundColor Yellow
    Exit 1
}

Write-Host "[1/3] Dong ung dung OBS neu dang mo..." -ForegroundColor Gray
$obsProcs = Get-Process -Name "obs64" -ErrorAction SilentlyContinue
if ($obsProcs) {
    $obsProcs | Stop-Process -Force
    Start-Sleep -Seconds 2
}

Write-Host "[2/3] Chep tap tin plugin vao OBS Studio..." -ForegroundColor Gray
$scriptDir = Split-Path -Parent $MyInvocation.MyCommand.Path
$srcPlugin = Join-Path $scriptDir "obs-plugins\64bit\obs-color-correction.dll"
$dstPlugin = Join-Path $obsDir "obs-plugins\64bit\obs-color-correction.dll"
$srcTurbo = Join-Path $scriptDir "bin\64bit\turbojpeg.dll"
if (-not (Test-Path $srcTurbo)) {
    $srcTurbo = Join-Path $scriptDir "obs-plugins\64bit\turbojpeg.dll"
}
$dstTurbo = Join-Path $obsDir "bin\64bit\turbojpeg.dll"

try {
    if (-not (Test-Path $srcPlugin)) {
        throw "Thieu file DLL nguon: $srcPlugin"
    }
    if (-not (Test-Path $srcTurbo)) {
        throw "Thieu file DLL nguon: $srcTurbo"
    }
    New-Item -ItemType Directory -Force -Path (Split-Path -Parent $dstPlugin) | Out-Null
    New-Item -ItemType Directory -Force -Path (Split-Path -Parent $dstTurbo) | Out-Null
    if (Test-Path $dstPlugin) {
        Copy-Item $dstPlugin "$dstPlugin.bak" -Force
    }
    if (Test-Path $dstTurbo) {
        Copy-Item $dstTurbo "$dstTurbo.bak" -Force
    }
    Copy-Item $srcPlugin $dstPlugin -Force
    Copy-Item $srcTurbo $dstTurbo -Force
} catch {
    Write-Host "`n[THAT BAI] Khong the ghi de file vao thu muc OBS: $_" -ForegroundColor Red
    Write-Host "Kiem tra xem OBS Studio da tat han chua va thu chay lai voi quyen Administrator." -ForegroundColor Yellow
    Exit 1
}

Write-Host "[3/3] Xac thuc file sau khi chep..." -ForegroundColor Gray
$srcHash = (Get-FileHash -Algorithm SHA256 -Path $srcPlugin).Hash
$dstHash = (Get-FileHash -Algorithm SHA256 -Path $dstPlugin).Hash
$turboOk = (Test-Path $dstTurbo) -and ((Get-FileHash -Algorithm SHA256 -Path $srcTurbo).Hash -eq (Get-FileHash -Algorithm SHA256 -Path $dstTurbo).Hash)

if ($srcHash -eq $dstHash -and $turboOk) {
    Write-Host "`n[THANH CONG] Da cai dat & xac thuc Plugin v2.1 vao OBS Studio (PC1)!" -ForegroundColor Green
    Write-Host "[INFO] Tren PC2, CVM-Ultimate da tich hop san turbojpeg.dll (khong can cai OBS)." -ForegroundColor Cyan
    Write-Host "Ban co the mo OBS len va thiet lap 144 FPS / 320x320 / Port 5000 ngay." -ForegroundColor Cyan
} else {
    Write-Host "`n[THAT BAI] File dich khong khop SHA-256 sau khi chep!" -ForegroundColor Red
    Exit 1
}
