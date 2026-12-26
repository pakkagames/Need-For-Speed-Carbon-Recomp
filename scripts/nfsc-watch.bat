@echo off
rem Starts the NFS Carbon recomp build watcher (rebuilds and tests whenever dev\nfsc-src.zip changes).
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0nfsc-watch.ps1"
