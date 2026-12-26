@echo off
chcp 65001 >nul
title StackChan 구글 키
cd /d "%~dp0"
set PYTHONUTF8=1
"..\..\.venv\Scripts\python.exe" gemini_key.py %*
pause
