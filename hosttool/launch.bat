@echo off
rem epass 内容编辑工具 启动脚本
cd /d "%~dp0"
python main.py
if errorlevel 1 pause
