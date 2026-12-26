@echo off
setlocal
pushd "%~dp0" || exit /b 1
python -X utf8 build_swd.py %*
set "result=%errorlevel%"
if not "%result%"=="0" echo BUILD FAILED. Do not use old HEX files.
popd
if not defined CI pause
exit /b %result%
