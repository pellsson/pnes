@echo off
cd /d %~dp0
build\vsenv.bat build\tools\make.exe platform=windows %*
