@echo off
setlocal
cd /d "%~dp0.."

:: tec: checks the machine, then runs bench\paper.py, which builds and runs every benchmark of the paper. options: see "python bench\paper.py --help"
:: tec: cl by default, set CQL_CLANG=1 to use clang
if /i "%~1"=="check" goto :check
call .\env_check.bat compiler vulkan glslc gpu sqlite duckdb memory python git || exit /b 1
where python >nul 2>nul
if errorlevel 1 (
  echo [FAIL] python not found. Install Python 3.8 or newer from https://www.python.org/downloads/ and open a new shell.
  exit /b 1
)
python "%~dp0paper.py" %*
exit /b %errorlevel%

:check
call .\env_check.bat compiler vulkan glslc gpu sqlite duckdb memory python git || exit /b 1
exit /b 0
