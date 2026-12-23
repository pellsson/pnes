@echo off
rem Builds a release from nothing and zips it: pnes-win64-v<version>.zip in the repository root.
rem Usage (from the repository root): release-windows.bat <version>      e.g. release-windows.bat 1.0
rem
rem The GitHub workflow (.github/workflows/release.yml) runs this for a pnes-v<version> tag. What goes in the
rem zip is decided by build\release.py.

if "%~1"=="" (
    echo Usage: release-windows.bat ^<version^>
    exit /B 1
)

cd /D "%~dp0"

rem From nothing: make does not know when an option changed, and a release is not a debug or a stats build.
for %%d in (libpnes pnesemu studio mcp test) do if exist %%d\obj rmdir /S /Q %%d\obj
for %%f in (pnes.exe pnes-studio.exe pnes-tas.exe pnes.lib) do if exist bin\%%f del /F /Q bin\%%f

call make-windows.bat libpnes pnesemu studio mcp
if errorlevel 1 (
    echo Unable to build the release.
    exit /B 1
)

python build\release.py %1
if errorlevel 1 exit /B 1
