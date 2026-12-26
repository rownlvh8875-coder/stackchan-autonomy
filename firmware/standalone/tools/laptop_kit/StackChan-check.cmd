@echo off
chcp 65001 >nul
title StackChan 시험
cd /d "%~dp0"
set PYTHONUTF8=1
"..\..\.venv\Scripts\python.exe" check.py %*
pause
