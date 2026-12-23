@echo off
rem Builds bin\bench.exe against bin\pnes.lib (run make-windows.bat first), then runs it once.
rem Usage (from the repo root): bench-windows.bat [interpreter_runs] [jit_runs]

mkdir bin 2>nul
mkdir test\obj 2>nul

cl /nologo /MT /O2 /W3 /D_CRT_SECURE_NO_WARNINGS /DPNES_WIN /DPNES_X64 /DWIN32 /Ilibpnes test\bench.c /Fotest\obj\bench.obj /Febin\bench.exe /link /NOLOGO kernel32.lib user32.lib bin\pnes.lib
if errorlevel 1 (
    echo Unable to build bench.
    exit /B 1
)

bin\bench.exe %*
