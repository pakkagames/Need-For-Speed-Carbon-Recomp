@echo off
rem Runs nfsc-build.ps1 (set up, build and test the NFS Carbon recomp). See that file for the steps.
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0nfsc-build.ps1"
