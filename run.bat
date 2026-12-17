@echo off
cd /d "%~dp0"
call .\env_check.bat built vulkan || exit /b 1
pushd build
call .\cql.exe --gpu=vulkan %*
popd
