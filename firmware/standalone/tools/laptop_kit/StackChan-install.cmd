@echo off
chcp 65001 >nul
title StackChan 설치 - 창을 닫지 마세요
cd /d "%~dp0"
set PYTHONUTF8=1
"..\..\.venv\Scripts\python.exe" phase3.py install
pause
