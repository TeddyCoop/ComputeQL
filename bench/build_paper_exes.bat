@echo off
setlocal
cd /d "%~dp0.."

:: tec: builds the engine and every program that bench\paper.py and bench\paper_steps.py run, without running any of them.
:: tec: cl by default, set CQL_CLANG=1 to use clang. the Visual Studio environment is loaded by env_check.bat when the shell does not have it.

call .\bench\bench_prep.bat || exit /b 1
call .\build.bat %cc_build_args% || exit /b 1

echo === compiling tests ===
for %%f in (src\tests\bench_*.c src\tests\net_*.c) do (
  echo compiling %%f
  pushd build
  %cc_compile% ..\%%f %cc_sqlite_obj% %cc_link_vk_duck% %cc_exe_out%%%~nf.exe || exit /b 1
  popd
)

echo === compiling the scale benchmarks ===
for %%f in (bench_query_xlarge bench_select_scale bench_pipeline_create) do (
  echo compiling src\tests\scale\%%f.c
  pushd build
  %cc_compile% ..\src\tests\scale\%%f.c %cc_sqlite_obj% %cc_link_vk_duck% %cc_exe_out%%%f.exe || exit /b 1
  popd
)

echo === compiling the transfer benchmark ===
"%VULKAN_SDK%\Bin\glslc.exe" src\tests\scale\transfer_read.comp -o build\shaders\transfer_read.spv || exit /b 1
pushd build
%cc_compile% ..\src\tests\scale\bench_gpu_transfer.c %cc_link_vk% %cc_exe_out%bench_gpu_transfer.exe || exit /b 1
popd

echo === built ===
endlocal
exit /b 0
