@echo off
setlocal EnableExtensions
pushd "%~dp0"

title VeloNet Ultra-Fast UDP Receiver (144 FPS Diagnostic)
echo ========================================================
echo    VELONET ULTRA-FAST UDP STREAM RECEIVER (144 FPS)
echo    [Luu y: Dong cua so nay truoc khi bat CVM-Ultimate]
echo ========================================================
echo.

set "PY_EXE="
if exist "..\..\CVM-Ultimate\CVM-Ultimate\runtime\Scripts\python.exe" set "PY_EXE=..\..\CVM-Ultimate\CVM-Ultimate\runtime\Scripts\python.exe"
if not defined PY_EXE if exist "..\CVM-Ultimate\runtime\Scripts\python.exe" set "PY_EXE=..\CVM-Ultimate\runtime\Scripts\python.exe"
if not defined PY_EXE if exist "%USERPROFILE%\Desktop\CVM-Ultimate\CVM-Ultimate\runtime\Scripts\python.exe" set "PY_EXE=%USERPROFILE%\Desktop\CVM-Ultimate\CVM-Ultimate\runtime\Scripts\python.exe"

if defined PY_EXE (
    "%PY_EXE%" receiver_ultra_fast.py --port 5000 --timeout 0.005 %*
) else (
    python receiver_ultra_fast.py --port 5000 --timeout 0.005 %*
)

if errorlevel 1 (
    echo.
    echo [ERROR] Receiver ket thuc voi loi.
    echo [GOI Y] Kiem tra: (1) Da dong CVM-Ultimate / app chiem cong 5000 chua?
    echo         (2) Neu dung Python he thong: pip install opencv-python numpy
    pause
)

popd
