@echo off
setlocal
cd /d "%~dp0.."

:: tec: builds and runs the star schema benchmark against duckdb. --sf=N sets the scale factor (default 1), --only=Q2 picks queries,
:: --duckdb_only and --no_duckdb run one engine per process, --duckdb_checkpoint compresses duckdb's tables first
:: run_ssb.bat build compiles without running
:: tec: cl by default, set CQL_CLANG=1 to use clang
call .\bench\bench_prep.bat || exit /b 1

pushd build
%cc_compile% ..\src\tests\scale\bench_ssb.c %cc_sqlite_obj% %cc_link_vk_duck% %cc_exe_out%bench_ssb.exe || (popd & exit /b 1)
if "%1"=="build" (
  popd
  exit /b 0
)
call .\bench_ssb.exe %*
set run_status=%errorlevel%
popd

endlocal & exit /b %run_status%
