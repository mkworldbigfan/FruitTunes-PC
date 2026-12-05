@echo off
setlocal
set PATH=C:\w64devkit\bin;%PATH%
echo kompilando...
if not exist build mkdir build
windres source/app.rc -O coff -o build/app_res.o
if %errorlevel% neq 0 (
    echo rip windres
    exit /b 1
)
gcc -std=c11 -O2 -Wall -Wextra -Iinclude -Ithird_party -Wno-unused-function -Wno-unused-parameter -Wno-format-truncation source/main.c source/font.c source/covers.c source/bpmshit.c source/audiothingy.c source/filezz.c source/fnf2021lyricsvideo.c source/lastfm.c source/discord_rpc.c source/qrcodegen.c source/devicesyncThinggg.c source/uiStuff.c source/platform_win32.c source/smtc_win32.c build/app_res.o -o build/FruitTunes.exe -mwindows -lgdi32 -luser32 -lshell32 -lcomdlg32 -lole32 -lws2_32 -lwinhttp -lwinmm -lruntimeobject -lm
if %errorlevel% neq 0 (
    del /q build\app_res.o 2>nul
    echo rip rip rip sahur
    exit /b 1
)
del /q build\app_res.o 2>nul
if exist build\assets rmdir /s /q build\assets
xcopy /E /I /Y /Q assets build\assets >nul
echo hecho!!
