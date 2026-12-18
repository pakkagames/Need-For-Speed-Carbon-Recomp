@echo off
rem Starts the NFS Carbon recomp watcher (rebuilds and tests whenever nfsc-src.zip changes).
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0nfsc-watch.ps1"
