@echo off
net session >nul 2>nul || (
echo CreateObject("Shell.Application"^).NameSpace("%CD%"^).ParseName("%~nx0"^).InvokeVerb("runas"^)>"%TEMP%\UAC.vbs"
"%TEMP%\UAC.vbs"
del "%TEMP%\UAC.vbs"
exit /b
)
cd /d "%~dp0"
@echo on

start "" RamDyn X: 2097152 -1 0 21 "/fs:NTFS" "RamDyn" 512 0
start "" RamDyn Y: 2097152 -1 0 21 "/fs:NTFS" "RamDyn" 512 0
