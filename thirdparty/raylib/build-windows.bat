@echo off
rem Rebuilds what is kept of raylib here: lib\raylib.lib (/MT), lib\raylibd.lib (/MTd) and
rem include\raylib.h. Static libraries against the static CRT, GLFW inside, so that nothing we
rem link needs the VC++ redistributable.
rem
rem Usage: thirdparty\raylib\build-windows.bat [tag]     (the default is the tag below)
rem Needs VS2022, and curl and tar (both come with Windows).

if not defined VSCMD_VER (
    "%~dp0..\..\build\vsenv.bat" "%~f0" %*
    exit /B
)

setlocal
set VER=%~1
if "%VER%"=="" set VER=6.2

set HERE=%~dp0
set WORK=%TEMP%\pnes-raylib-%VER%
set DEFS=/DPLATFORM_DESKTOP /DGRAPHICS_API_OPENGL_33 /D_CRT_SECURE_NO_WARNINGS /DWIN32 /D_WINDOWS
set SRCS=rcore.c rshapes.c rtext.c rtextures.c raudio.c rmodels.c

if exist "%WORK%" rmdir /S /Q "%WORK%"
mkdir "%WORK%" || goto failure
pushd "%WORK%"

echo Fetching raylib %VER%...
curl -sSfL -o raylib.tar.gz https://github.com/raysan5/raylib/archive/refs/tags/%VER%.tar.gz || goto failure
tar xzf raylib.tar.gz || goto failure
cd raylib-%VER%\src || goto failure

rem Relative paths only: a library remembers the names its objects were given.
mkdir rel dbg
echo Building raylib.lib (/MT)...
cl /nologo /c /w /MT /O2 /DNDEBUG %DEFS% /Iexternal\glfw\include /Forel\ %SRCS% || goto failure
cl /nologo /c /w /MT /O2 /DNDEBUG %DEFS% /DUNICODE /D_UNICODE /Iexternal\glfw\include /Forel\ rglfw.c || goto failure
lib /NOLOGO /OUT:raylib.lib rel\*.obj || goto failure

echo Building raylibd.lib (/MTd)...
cl /nologo /c /w /MTd /Od /D_DEBUG %DEFS% /Iexternal\glfw\include /Fodbg\ %SRCS% || goto failure
cl /nologo /c /w /MTd /Od /D_DEBUG %DEFS% /DUNICODE /D_UNICODE /Iexternal\glfw\include /Fodbg\ rglfw.c || goto failure
lib /NOLOGO /OUT:raylibd.lib dbg\*.obj || goto failure

copy /Y raylib.lib "%HERE%lib\raylib.lib" >nul || goto failure
copy /Y raylibd.lib "%HERE%lib\raylibd.lib" >nul || goto failure
copy /Y raylib.h "%HERE%include\raylib.h" >nul || goto failure
copy /Y ..\LICENSE "%HERE%LICENSE" >nul || goto failure

popd
rmdir /S /Q "%WORK%"
echo raylib %VER% is in %HERE%
exit /B 0

:failure
popd
echo Unable to build raylib.
exit /B 1
