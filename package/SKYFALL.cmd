@echo off
rem Starts SKYFALL. Everything it writes goes into the folder "data" beside this file.
start "" /min powershell.exe -NoProfile -STA -ExecutionPolicy Bypass -WindowStyle Hidden -File "%~dp0app\start.ps1" %*
