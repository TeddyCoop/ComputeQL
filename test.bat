@echo off
setlocal
cd /d "%~dp0"

:: tec: smoke test of build\cql.exe on a fresh database: creates a table, inserts three rows and checks the rows of a filtered select
call .\env_check.bat built vulkan gpu || exit /b 1

if exist build\cql_data\smoke rd /s /q build\cql_data\smoke
pushd build
call .\cql.exe --gpu=vulkan --query="CREATE DATABASE smoke; USE smoke; CREATE TABLE products (id u32, price f64, name string8); INSERT INTO products (id, price, name) VALUES (1, 9.99, 'widget'), (2, 19.99, 'gadget'), (3, 4.50, 'gizmo'); SELECT id, name, price FROM products WHERE price > 5.00;" > smoke_out.txt 2>&1
set run_status=%errorlevel%
popd

type build\smoke_out.txt
if not "%run_status%"=="0" goto :failed
findstr /c:"widget" build\smoke_out.txt >nul || goto :failed
findstr /c:"gadget" build\smoke_out.txt >nul || goto :failed
findstr /c:"gizmo" build\smoke_out.txt >nul && goto :failed
echo.
echo smoke test passed
exit /b 0

:failed
echo.
echo smoke test FAILED, output above
exit /b 1
