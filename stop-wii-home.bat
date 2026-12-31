@echo off
setlocal enabledelayedexpansion
title Wii-Home Stop

for /f "tokens=*" %%i in ('docker ps -q') do (
    docker exec %%i test -d /workspaces/wii-home 2>nul
    if !errorlevel! equ 0 (
        echo Folyamatok leallitasa a %%i kontenerben...
        docker exec %%i bash -c "pkill -9 wii-home 2>/dev/null; pkill -f fake_mqtt_device.py 2>/dev/null; true"
        echo Kesz!
        timeout /t 2 /nobreak >nul
        exit /b 0
    )
)
echo Nem talalhato futo Wii-Home kontener.
pause
