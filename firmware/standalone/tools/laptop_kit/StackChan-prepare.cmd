@echo off
chcp 65001 >nul
title StackChan 준비 - 창을 닫지 마세요
cd /d "%~dp0"
set PYTHONUTF8=1
"..\..\.venv\Scripts\python.exe" phase1.py
pause
