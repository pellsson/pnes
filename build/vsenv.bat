@echo off
setlocal ENABLEDELAYEDEXPANSION

set VS_MAJOR=

for /f "delims=. tokens=1" %%a in ("%VSCMD_VER%") do (
    set VS_MAJOR=%%a
)

if not defined VS_MAJOR (
    echo VS2022 Developer Console not found. Trying to promote...
    goto make_devenv
)
if %VS_MAJOR% NEQ 17 (
    echo Developer Console must be version 17 ^(VS2022^), found %VS_MAJOR%
    goto failure
)

goto found_vsdevcmd

:make_devenv
set devcmd="%ProgramFiles%\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat"

rem Prefer any VS2022 edition (Community/Professional/Enterprise/BuildTools) found by vswhere.
set "vswhere=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
if not exist "%vswhere%" goto find_devcmd
for %%p in ("%vswhere%") do set "vswhere=%%~sp"
for /f "usebackq delims=" %%i in (`%vswhere% -latest -products * -version "[17.0,18.0)" -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set devcmd="%%i\VC\Auxiliary\Build\vcvars64.bat" !devcmd!

:find_devcmd
for %%a in (%devcmd%) do (
    if exist %%a (
        echo Promoting console to VS2022 Developer Console...
        call %%a
        goto found_vsdevcmd
    )
)
echo Unable to find Visual Studio 2022. Add another path to the hack...
goto failure

:found_vsdevcmd
if %VSCMD_ARG_TGT_ARCH% NEQ x64 (
    echo Developer Console must target x64...
    goto failure
)

%*
goto :eof

:failure
echo Unable to build.
exit /B 1337