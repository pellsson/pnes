@echo off
rem mk.bat <name> [extra defines...] : clean rebuilds libpnes and links exp\fbench_<name>.exe
call "%ProgramFiles%\Microsoft Visual Studio\2022\Professional\VC\Auxiliary\Build\vcvars64.bat" >nul
cd /d %~dp0..
set NAME=%1
shift
set EXTRA=
:loop
if "%~1"=="" goto done
set EXTRA=%EXTRA% %1
shift
goto loop
:done
rmdir /s /q libpnes\obj 2>nul
build\tools\make.exe platform=windows "DEFINES=_CRT_SECURE_NO_WARNINGS PNES_WIN PNES_X64 WIN32 PHEAP_LOCK_PRIMITIVE=0%EXTRA%" libpnes >exp\mk_%NAME%.log 2>&1 || (type exp\mk_%NAME%.log & exit /b 1)
cl /nologo /O2 /DPNES_WIN /DPNES_X64 /Ilibpnes exp\fbench.c /Foexp\fbench.obj /Feexp\fbench_%NAME%.exe /link kernel32.lib user32.lib bin\pnes.lib >>exp\mk_%NAME%.log 2>&1 || (type exp\mk_%NAME%.log & exit /b 1)
echo built exp\fbench_%NAME%.exe
