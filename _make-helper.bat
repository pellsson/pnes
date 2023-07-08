@echo off

mkdir bin 2>nul

echo Building thirdparty...
pushd thirdparty
REM call _make-thirdparty.bat
popd

echo Building libpnes...
pushd libpnes
..\build\tools\make.exe platform=windows %*
popd

echo Building pnes emulator...
pushd pnesemu
..\build\tools\make.exe platform=windows %*
popd