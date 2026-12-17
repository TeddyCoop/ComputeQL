@echo off

:: tec: checks that what a script needs is on this machine and says how to get what is missing. no setlocal, so the compiler and Vulkan SDK settings it finds stay set in the calling script.
:: usage: call env_check.bat [need ...]   (no needs = everything the paper run uses)
::   compiler    cl (or clang with CQL_CLANG=1) plus the Windows SDK, the Visual Studio environment is set up when the shell does not have it
::   vulkan      Vulkan SDK (VULKAN_SDK is found if unset), shaderc_shared.dll, a Vulkan driver, the vendored vulkan-1.lib
::   glslc       glslc.exe from the Vulkan SDK
::   gpu         a Vulkan device with shaderFloat64 (warning only when vulkaninfo is not available)
::   sqlite      src\third_party\sqlite\sqlite3.c and sqlite3.h
::   duckdb      src\third_party\duckdb\duckdb.h, duckdb.lib and duckdb.dll
::   memory      installed RAM and free disk space (warning only)
::   python      python for bench\run_paper_reports.bat (warning only)
::   git         git and a checkout (warning only)
::   built       build\cql.exe and its shaders
:: exits 1 when a required item is missing

set "ec_root=%~dp0"
set "ec_fail=0"
set "ec_needs=%*"
if "%ec_needs%"=="" set "ec_needs=compiler vulkan glslc gpu sqlite duckdb memory python git"

for %%n in (%ec_needs%) do (
  call :need_%%n 2>nul
  if errorlevel 1 (
    echo [FAIL] unknown check "%%n"
    set "ec_fail=1"
  )
)

set "cql_ec_result=%ec_fail%"
for /f "tokens=1 delims==" %%v in ('set ec_ 2^>nul') do set "%%v="
if "%cql_ec_result%"=="1" (
  set "cql_ec_result="
  echo.
  echo Environment check failed, fix the items marked FAIL and run again.
  exit /b 1
)
set "cql_ec_result="
exit /b 0


:need_compiler
set "ec_tool=cl"
if "%CQL_CLANG%"=="1" set "ec_tool=clang"
if defined INCLUDE goto :compiler_have_env
set "ec_vswhere=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
set "ec_vs="
if exist "%ec_vswhere%" (
  for /f "usebackq delims=" %%i in (`"%ec_vswhere%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "ec_vs=%%i"
)
if not defined ec_vs goto :compiler_no_vs
if not exist "%ec_vs%\VC\Auxiliary\Build\vcvars64.bat" goto :compiler_no_vs
call "%ec_vs%\VC\Auxiliary\Build\vcvars64.bat" >nul
echo [ ok ] Visual Studio environment loaded from %ec_vs%
goto :compiler_have_env

:compiler_no_vs
echo [FAIL] Visual Studio C++ tools not found. Install Visual Studio 2019/2022 or the Build Tools with the "Desktop development with C++" workload (MSVC and a Windows SDK),
echo        or run from an "x64 Native Tools Command Prompt".
set "ec_fail=1"
exit /b 0

:compiler_have_env
where %ec_tool% >nul 2>nul
if errorlevel 1 goto :compiler_missing
echo %INCLUDE% | findstr /i /c:"\um" >nul
if errorlevel 1 (
  echo [FAIL] the Windows SDK is not in the include path. Add the "Windows 10/11 SDK" component in the Visual Studio installer.
  set "ec_fail=1"
  exit /b 0
)
echo [ ok ] compiler: %ec_tool%
exit /b 0

:compiler_missing
if "%ec_tool%"=="clang" (
  echo [FAIL] clang not on PATH. Install LLVM 14+ from https://releases.llvm.org with lld, or unset CQL_CLANG to use MSVC.
) else (
  echo [FAIL] cl.exe not on PATH although the Visual Studio environment is loaded. Repair the "MSVC v14x x64/x86 build tools" component.
)
set "ec_fail=1"
exit /b 0


:need_vulkan
if not defined VULKAN_SDK (
  for /d %%d in (C:\VulkanSDK\*) do set "VULKAN_SDK=%%d"
)
if not defined VULKAN_SDK goto :vulkan_no_sdk
if not exist "%VULKAN_SDK%\Bin" goto :vulkan_no_sdk
echo [ ok ] Vulkan SDK: %VULKAN_SDK%
if exist "%VULKAN_SDK%\Bin\shaderc_shared.dll" (
  echo [ ok ] shaderc_shared.dll
) else (
  echo [FAIL] %VULKAN_SDK%\Bin\shaderc_shared.dll is missing. Reinstall the Vulkan SDK with the shader toolchain, the engine compiles its kernels with it at run time.
  set "ec_fail=1"
)
goto :vulkan_driver

:vulkan_no_sdk
echo [FAIL] Vulkan SDK not found. Install it from https://vulkan.lunarg.com/ and open a new shell so VULKAN_SDK is set.
set "ec_fail=1"

:vulkan_driver
if exist "%SystemRoot%\System32\vulkan-1.dll" (
  echo [ ok ] Vulkan runtime: vulkan-1.dll
) else (
  echo [FAIL] vulkan-1.dll not found in System32. Install the current graphics driver of your GPU.
  set "ec_fail=1"
)
if exist "%ec_root%src\third_party\vulkan\vulkan-1.lib" (
  echo [ ok ] vendored vulkan-1.lib
) else (
  echo [FAIL] src\third_party\vulkan\vulkan-1.lib is missing, restore it from git.
  set "ec_fail=1"
)
exit /b 0


:need_glslc
if defined VULKAN_SDK if exist "%VULKAN_SDK%\Bin\glslc.exe" (
  echo [ ok ] glslc.exe
  exit /b 0
)
echo [FAIL] glslc.exe not found in the Vulkan SDK ^(VULKAN_SDK=%VULKAN_SDK%^).
set "ec_fail=1"
exit /b 0


:need_gpu
set "ec_vi="
if defined VULKAN_SDK (
  if exist "%VULKAN_SDK%\Bin\vulkaninfoSDK.exe" set "ec_vi=%VULKAN_SDK%\Bin\vulkaninfoSDK.exe"
  if exist "%VULKAN_SDK%\Bin\vulkaninfo.exe" set "ec_vi=%VULKAN_SDK%\Bin\vulkaninfo.exe"
)
if not defined ec_vi (
  where vulkaninfo >nul 2>nul
  if not errorlevel 1 set "ec_vi=vulkaninfo"
)
if not defined ec_vi goto :gpu_no_tool
set "ec_vi_out=%TEMP%\cql_vulkaninfo_%RANDOM%.txt"
"%ec_vi%" > "%ec_vi_out%" 2>nul
findstr /i /r /c:"shaderFloat64 *= *true" /c:"shaderFloat64 *= *1" "%ec_vi_out%" >nul
if errorlevel 1 goto :gpu_no_f64
set "ec_gpu="
for /f "tokens=1,* delims==" %%a in ('findstr /i /r /c:"deviceName *=" "%ec_vi_out%"') do if not defined ec_gpu set "ec_gpu=%%b"
del "%ec_vi_out%" >nul 2>nul
echo [ ok ] Vulkan GPU with shaderFloat64:%ec_gpu%
exit /b 0

:gpu_no_tool
echo [WARN] vulkaninfo not found, cannot check the GPU. The engine needs a Vulkan GPU with shaderFloat64.
exit /b 0

:gpu_no_f64
del "%ec_vi_out%" >nul 2>nul
echo [FAIL] no Vulkan device reports shaderFloat64, the engine refuses such GPUs. Update the driver or use another GPU.
set "ec_fail=1"
exit /b 0


:need_sqlite
if exist "%ec_root%src\third_party\sqlite\sqlite3.c" if exist "%ec_root%src\third_party\sqlite\sqlite3.h" (
  echo [ ok ] SQLite amalgamation
  exit /b 0
)
echo [FAIL] src\third_party\sqlite\sqlite3.c / sqlite3.h not found.
echo        Download the amalgamation zip from https://sqlite.org/download.html and copy sqlite3.c and sqlite3.h there ^(3.53.4 was used^).
set "ec_fail=1"
exit /b 0


:need_duckdb
if exist "%ec_root%src\third_party\duckdb\duckdb.h" if exist "%ec_root%src\third_party\duckdb\duckdb.lib" if exist "%ec_root%src\third_party\duckdb\duckdb.dll" (
  echo [ ok ] DuckDB C library
  exit /b 0
)
echo [FAIL] src\third_party\duckdb\duckdb.h / duckdb.lib / duckdb.dll not found.
echo        Download libduckdb-windows-amd64.zip from https://github.com/duckdb/duckdb/releases and copy duckdb.h, duckdb.lib and duckdb.dll there.
set "ec_fail=1"
exit /b 0


:need_memory
set "ec_ram="
for /f "tokens=2 delims=:" %%m in ('systeminfo 2^>nul ^| findstr /b /c:"Total Physical Memory"') do set "ec_ram=%%m"
if not defined ec_ram goto :memory_no_ram
set "ec_ram=%ec_ram:,=%"
set "ec_ram=%ec_ram:.=%"
set "ec_ram=%ec_ram: MB=%"
set "ec_ram=%ec_ram: =%"
set /a ec_ram=(ec_ram+512)/1024
if %ec_ram% LSS 32 (
  echo [WARN] %ec_ram% GB RAM. The 1B-row runs need about 15 GB for the engine alone and more for DuckDB, run them with --duckdb_max_rows=100000000 or expect failures.
) else (
  echo [ ok ] %ec_ram% GB RAM
)
goto :memory_disk

:memory_no_ram
echo [WARN] could not read the installed RAM.

:memory_disk
set "ec_last="
set "ec_free="
for /f "tokens=*" %%l in ('dir /-c "%ec_root%." 2^>nul ^| findstr /r "[0-9]"') do set "ec_last=%%l"
if not defined ec_last exit /b 0
for /f "tokens=1-9" %%a in ("%ec_last%") do (
  call :memory_tok %%a
  call :memory_tok %%b
  call :memory_tok %%c
  call :memory_tok %%d
  call :memory_tok %%e
  call :memory_tok %%f
  call :memory_tok %%g
  call :memory_tok %%h
  call :memory_tok %%i
)
if not defined ec_free exit /b 0
set "ec_gb=0"
if not "%ec_free:~9%"=="" call set "ec_gb=%%ec_free:~0,-9%%"
if %ec_gb% LSS 50 (
  echo [WARN] %ec_gb% GB free on the drive of the repository, the benchmark data and logs need tens of GB.
) else (
  echo [ ok ] %ec_gb% GB free on the drive of the repository
)
exit /b 0

:memory_tok
if "%~1"=="" exit /b 0
echo.%~1| findstr /r "^[0-9][0-9]*$" >nul
if not errorlevel 1 set "ec_free=%~1"
exit /b 0


:need_python
where python >nul 2>nul
if errorlevel 1 (
  echo [WARN] python not found. bench\run_paper_reports.bat needs Python 3.8 or newer.
  exit /b 0
)
echo [ ok ] python
exit /b 0


:need_git
where git >nul 2>nul
if errorlevel 1 (
  echo [WARN] git not found, runs are labelled "nogit" and the clean-tree check is skipped.
  exit /b 0
)
if exist "%ec_root%.git" (
  echo [ ok ] git checkout
) else (
  echo [WARN] not a git checkout, runs are labelled "nogit" and the clean-tree check is skipped.
)
exit /b 0


:need_built
if exist "%ec_root%build\cql.exe" if exist "%ec_root%build\shaders\scan_simple.comp" (
  echo [ ok ] build\cql.exe
  exit /b 0
)
echo [FAIL] build\cql.exe not found, run build.bat first.
set "ec_fail=1"
exit /b 0
