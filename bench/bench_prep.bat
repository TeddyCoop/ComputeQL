@echo off

:: tec: common start of the bench scripts, call it from the repo root without setlocal around it so the compiler variables of bench_cc.bat stay set.
:: checks the machine, picks the compiler, copies the shaders and DLLs next to the exes and builds the cached sqlite object
call .\env_check.bat compiler vulkan glslc gpu sqlite duckdb || exit /b 1
call .\bench\bench_cc.bat

if not exist build mkdir build
if not exist build\shaders mkdir build\shaders
copy /y "%VULKAN_SDK%\Bin\shaderc_shared.dll" build\shaderc_shared.dll >nul
copy /y src\gpu\vulkan\shaders\*.comp build\shaders\ >nul
copy /y src\third_party\duckdb\duckdb.dll build\duckdb.dll >nul

if not exist build\%cc_sqlite_obj% (
  echo.
  echo === compiling sqlite3.c ^(one time, cached as build\%cc_sqlite_obj%^) ===
  pushd build
  %cc_compile% %cc_c_only% ..\src\third_party\sqlite\sqlite3.c %cc_obj_out%%cc_sqlite_obj% || (popd & exit /b 1)
  popd
)
exit /b 0
