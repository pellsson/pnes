@echo off
setlocal ENABLEDELAYEDEXPANSION

set VS_MAJOR=

for /f "delims=. tokens=1" %%a in ("%VSCMD_VER%") do (
	set VS_MAJOR=%%a
)

if not defined VS_MAJOR (
	echo VS2019 Developer Console not found. Trying to promote...
	goto make_devenv
)
echo hatt, %VS_MAJOR%
if %VS_MAJOR% NEQ 16 (
	echo Developer Console must be version 16 ^(VS2019^), found %VS_MAJOR%
	goto failure
)

goto found_vsdevcmd

:make_devenv
set devcmd="%ProgramFiles(x86)%\Microsoft Visual Studio\2019\Professional\Common7\Tools\VsDevCmd.bat","%ProgramFiles(x86)%\Microsoft Visual Studio\2019\Community\Common7\Tools\VsDevCmd.bat"

for %%a in (%devcmd%) do (
    if exist %%a (
    	echo Promoting console to VS2019 Developer Console...
        call %%a
        goto found_vsdevcmd
    )
)
echo Unable to find Visual Studio 2019. Add another path to the hack...
goto failure

:found_vsdevcmd
tools\make.exe platform=windows verbose=yes
goto :eof

:failure
echo Unable to build.
exit /B 1337