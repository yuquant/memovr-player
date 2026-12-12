@echo off
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0git-push.ps1" %*
