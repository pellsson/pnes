@echo off

mkdir bin 2>nul

build\tools\make.exe platform=windows %*
