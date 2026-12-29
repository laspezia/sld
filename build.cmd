@echo off
rem build.cmd [Debug|Release] [target] - configure if needed, build, run the checks, put the programs into Z:\_OUT
rem Targets: Daemon (default), checks, ALL_BUILD (with wallets and miner)
setlocal
set CFG=%~1
if "%CFG%"=="" set CFG=Release
set TGT=%~2
if "%TGT%"=="" set TGT=Daemon

set VS=C:\Program Files\Microsoft Visual Studio\18\Community
set CMAKEDIR=%VS%\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin
rem The build folder takes about a gigabyte, SOLDO_BUILD moves it to another disk
if "%SOLDO_BUILD%"=="" if exist T:\BC set SOLDO_BUILD=T:\BC\soldo-build\main
if "%SOLDO_BUILD%"=="" set SOLDO_BUILD=%~dp0~build
set TREE=%SOLDO_BUILD%
if "%BOOST_ROOT%"=="" set BOOST_ROOT=Y:\boost_1_91_0

"%CMAKEDIR%\cmake.exe" -S "%~dp0." -B "%TREE%" -G "Visual Studio 18 2026" -A x64 -DBOOST_ROOT="%BOOST_ROOT:\=/%" -DBOOST_LIBRARYDIR="%BOOST_ROOT:\=/%/lib64-msvc-14.5" >"%TEMP%\soldo-cmake.log" 2>&1
if errorlevel 1 (
	type "%TEMP%\soldo-cmake.log"
	exit /b 1
)

"%CMAKEDIR%\cmake.exe" --build "%TREE%" --config %CFG% --target %TGT% checks -- -m:3 -v:m -nologo
if errorlevel 1 exit /b 1

"%CMAKEDIR%\ctest.exe" --test-dir "%TREE%" -C %CFG% --output-on-failure
if errorlevel 1 exit /b 1

if /i "%CFG%"=="Release" for %%f in ("%TREE%\src\Release\sld*.exe") do copy /y "%%f" "Z:\_OUT\" >nul
exit /b 0
