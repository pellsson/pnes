@echo off
rem smbdump.bat [frames] : stats build with a link map, run SMB, write exp\smbdump\smb_jit.asm + blocks.txt
cd /d %~dp0..
set FRAMES=%1
if "%FRAMES%"=="" set FRAMES=3000
rmdir /s /q libpnes\obj pnesemu\obj 2>nul
del bin\pnes_dump.exe bin\pnes_dump.map 2>nul
rem pnesemu target only: test.exe would get the same /MAP path and overwrite it
call "%~dp0..\_exp_make.bat" stats=yes PNESEMU=pnes_dump.exe "LDFLAGS=/NOLOGO kernel32.lib user32.lib /MAP:../bin/pnes_dump.map" pnesemu || exit /b 1
if not exist exp\smbdump mkdir exp\smbdump
bin\pnes_dump.exe smb.nes --blockmap exp\smbdump\bm.txt --graphs %FRAMES% exp\smbdump\graphs >nul || exit /b 1
python exp\smbdump.py
