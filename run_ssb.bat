@echo off
setlocal

:: tec: builds and runs the star schema benchmark against duckdb. --sf=N sets the scale factor (default 1), --only=Q2 picks queries,
:: --duckdb_only and --no_duckdb run one engine per process, --duckdb_checkpoint compresses duckdb's tables first
:: run_ssb.bat build compiles without running
:: tec: cl by default, set CQL_CLANG=1 to use clang
call .\bench_cc.bat
if not exist build\%cc_sqlite_obj% (
  echo ERROR: build\%cc_sqlite_obj% missing, run build_and_run_tests.bat once first.
  exit /b 1
)

copy /y src\third_party\duckdb\duckdb.dll build\duckdb.dll >nul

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
