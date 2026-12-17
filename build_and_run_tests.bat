@echo off
setlocal
cd /d "%~dp0.."

:: tec: builds the engine and every bench_*.c / net_*.c test, runs them and lists the ones that exited non-zero. reports go to build\bench_reports
:: tec: cl by default, set CQL_CLANG=1 to build everything with clang instead. list a known broken test in skip_tests to leave it out
set skip_tests=

call .\bench\bench_prep.bat || exit /b 1
call .\build.bat %cc_build_args% || exit /b 1

echo.
echo === compiling tests ===
for %%f in (src\tests\bench_*.c src\tests\net_*.c) do (
  echo %skip_tests% | findstr /i /c:"%%~nf" >nul
  if errorlevel 1 (
    echo compiling %%f
    pushd build
    %cc_compile% ..\%%f %cc_sqlite_obj% %cc_link_vk_duck% %cc_exe_out%%%~nf.exe || (popd & exit /b 1)
    popd
  ) else (
    echo skipping %%f
  )
)

echo.
echo === running tests ===
set failed=
set run_count=0
for %%f in (src\tests\bench_*.c src\tests\net_*.c) do (
  echo %skip_tests% | findstr /i /c:"%%~nf" >nul
  if errorlevel 1 call :run_test %%~nf
)

echo.
if "%failed%"=="" (
  echo all %run_count% tests exited with 0, reports are in build\bench_reports
  endlocal
  exit /b 0
)
echo tests with a failing exit code:%failed%
endlocal & exit /b 1

:run_test
echo.
echo ===== running %1 =====
set /a run_count+=1
pushd build
call .\%1.exe
if errorlevel 1 set failed=%failed% %1
popd
exit /b 0
