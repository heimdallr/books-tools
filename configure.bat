rem @echo off

set start_time=%DATE% %TIME%

call src\ext\scripts\batch\check_executable.bat cmake
if NOT [%ERRORLEVEL%]==[0] goto end

if [%BUILD_TYPE%]==[] set BUILD_TYPE=Debug
set BUILD_DIR=%~dp0build\%BUILD_TYPE%
mkdir %BUILD_DIR%
del %BUILD_DIR%\*.sln

set VSLANG=1033
set PreferredUILang=en-US
set DOTNET_CLI_UI_LANGUAGE=en-US
set run=%~dp0src\ext\scripts\batch\run_log.bat

call %run% "%BUILD_DIR%\configure.log" ^
cmake -B %BUILD_DIR% ^
--no-warn-unused-cli ^
-DPLATFORM=x86_64 ^
-DCMAKE_BUILD_TYPE=%BUILD_TYPE% ^
-DQt6_DIR=D:/sdk/Qt/Qt6/6.12.1/msvc2026_x86_64_%BUILD_TYPE%/lib/cmake/Qt6 ^
-D7zip_BIN_DIR=D:/sdk/7z/x86_64/bin ^
%* ^
-G "Visual Studio 18 2026" %~dp0

echo -- Start: %start_time%
echo -- Stop:  %DATE% %TIME%

:end
