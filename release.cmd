@echo off
setlocal
cd /d "%~dp0"

set "SH=C:\Program Files\Git\bin\sh.exe"
if not exist "%SH%" set "SH=C:\msys64\usr\bin\sh.exe"
if not exist "%SH%" (
    echo Couldn't find sh.exe ^(Git for Windows or MSYS2^).
    exit /b 1
)

set WAS_RUNNING=0
tasklist /fi "imagename eq strwclip.exe" | find /i "strwclip.exe" >nul && set WAS_RUNNING=1
if %WAS_RUNNING%==1 (
    echo Closing strwClip...
    start "" /wait strwclip.exe --quit
    for /l %%i in (1,1,20) do (
        tasklist /fi "imagename eq strwclip.exe" | find /i "strwclip.exe" >nul || goto closed
        ping -n 2 127.0.0.1 >nul
    )
    echo strwClip didn't close. Quit it from the tray and run this again.
    exit /b 1
)
:closed

"%SH%" tools/release.sh
set RC=%ERRORLEVEL%

if %WAS_RUNNING%==1 start "" strwclip.exe
if not %RC%==0 echo Build failed ^(exit %RC%^).
exit /b %RC%
