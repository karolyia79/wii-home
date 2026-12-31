@echo off
setlocal enabledelayedexpansion
title Wii-Home Launcher

echo [1/4] Futo Wii-Home Dev Container keresese...
set "CID="
for /f "tokens=*" %%i in ('docker ps -q') do (
    docker exec %%i test -d /workspaces/wii-home 2>nul
    if !errorlevel! equ 0 (
        set "CID=%%i"
        goto :found
    )
)

:found
if "%CID%"=="" (
    echo [HIBA] Nem talalhato futo Wii-Home Dev Container!
    echo Nyisd meg elobb a projektet VS Code-ban ^(Dev Containerben^), majd futtasd ujra.
    pause
    exit /b 1
)
echo       Kontener ID: %CID%

echo [2/4] Korabbi folyamatok leallitasa...
docker exec %CID% bash -c "pkill -9 wii-home 2>/dev/null; pkill -f fake_mqtt_device.py 2>/dev/null; true"

echo [3/4] Wii-Home szerver forditasa es inditasa...
start "Wii-Home Server" powershell -NoExit -Command "docker exec -it %CID% bash -c 'cd /workspaces/wii-home && cmake --build build-host && ./build-host/wii-home'"

timeout /t 3 /nobreak >nul

echo [4/4] Kamu MQTT eszkoz szimulator inditasa...
start "Wii-Home Fake MQTT" powershell -NoExit -Command "docker exec -it %CID% bash -c 'cd /workspaces/wii-home && python3 tools/fake_mqtt_device.py'"

timeout /t 2 /nobreak >nul
start http://localhost:8080
echo.
echo Kesz! A WebUI elerheto: http://localhost:8080
echo (Leallitashoz futtasd a stop-wii-home.bat fajlt.)
