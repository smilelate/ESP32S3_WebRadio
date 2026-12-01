@echo off
setlocal enabledelayedexpansion
chcp 65001 >nul
title ESP32-S3 WebRadio - One-Click Flash

rem ============================================================
rem  ESP32-S3 N16R8 Web Radio  - 一键烧录脚本
rem  ------------------------------------------------------------
rem  用法 (3 种，任选):
rem     Flash.bat                 双击,自动探测端口
rem     Flash.bat COM3            指定端口
rem     Flash.bat COM3 app        只写应用固件(保留NVS/配网)
rem  ------------------------------------------------------------
rem  第一次烧录建议 "整片烧录" (默认)
rem  后续只更新固件用 "仅应用固件" 模式, 省时间且保留已存 WiFi
rem ============================================================

cd /d "%~dp0"

rem ---------- 1. 定位 esptool ----------
set "ESPTOOL="
set "CAND1=%LOCALAPPDATA%\Arduino15\packages\esp32\tools\esptool_py\5.3.1\esptool.exe"
set "CAND2=%LOCALAPPDATA%\Arduino15\packages\esp32\tools\esptool_py\esptool.exe"
if exist "%CAND1%"  set "ESPTOOL=%CAND1%"
if not defined ESPTOOL if exist "%CAND2%"  set "ESPTOOL=%CAND2%"
if not defined ESPTOOL (
  for /f "delims=" %%i in ('dir /b /s "%LOCALAPPDATA%\Arduino15\packages\esp32\tools\esptool_py\esptool.exe" 2^>nul') do (
    if not defined ESPTOOL set "ESPTOOL=%%i"
  )
)
if not defined ESPTOOL (
  echo [ERROR] 找不到 esptool.exe
  echo         请先安装 Arduino IDE + ESP32 开发板支持包
  pause & exit /b 1
)

for /f "tokens=*" %%v in ('"%ESPTOOL%" version 2^>nul') do set "ESPVER=%%v"
echo [OK] esptool  !ESPVER!
echo      !ESPTOOL!

rem ---------- 2. 确认固件文件 ----------
set "BIN_MERGED=build\ESP32S3_WebRadio.ino.merged.bin"
set "BIN_APP=build\ESP32S3_WebRadio.ino.bin"
set "BIN_BOOT=build\ESP32S3_WebRadio.ino.bootloader.bin"
set "BIN_PART=build\ESP32S3_WebRadio.ino.partitions.bin"
set "BIN_BOOTAPP=build\boot_app0.bin"

if not exist "%BIN_MERGED%" (
  echo [ERROR] 找不到 merged.bin: %BIN_MERGED%
  echo         请先在 Arduino IDE 里编译一次
  pause & exit /b 1
)

rem ---------- 3. 探测/选择端口 ----------
set "PORT=%~1"
if not defined PORT (
  echo.
  echo 正在扫描串口 ...
  set "IDX=0"
  for /f "tokens=*" %%p in ('powershell -NoProfile -Command "(Get-CimInstance Win32_SerialPort | Sort-Object DeviceID).DeviceID" 2^>nul') do (
    set /a IDX+=1
    set "P!IDX!=%%p"
    echo    !IDX!. %%p
  )
  if "!IDX!"=="0" (
    echo [ERROR] 没有发现任何 COM 口
    echo         请用 Type-C 数据线把 ESP32-S3 接到电脑的 "USB" 口
    echo         (另一个口是 UART 下载口, 不支持枚举)
    pause & exit /b 1
  )
  set /p SEL=输入序号 (直接回车用默认 1):
  if "!SEL!"=="" set "SEL=1"
  set "PORT=!P%SEL%!"
)
if not defined PORT (
  echo [ERROR] 没有指定端口
  pause & exit /b 1
)

rem ---------- 4. 烧录模式 ----------
set "MODE=%~2"
set "FLASH_MODE=MERGED"
if /i "%MODE%"=="app"  set "FLASH_MODE=APP"

echo.
echo   烧录工具 : !ESPTOOL!  (!ESPVER!)
echo   目标端口 : !PORT!
echo   固件文件 : %BIN_MERGED%
if "!FLASH_MODE!"=="APP" (
  echo   烧录模式 : 仅应用固件 (0x10000, 保留 NVS 配网)
) else (
  echo   烧录模式 : 整片镜像 (0x0, 包含 bootloader/分区表/APP)
)
echo.
echo   注意: 如果 Arduino IDE 串口监视器打开着, 请先关闭, 它会占用端口
echo.
choice /c YN /m "确认开始烧录"
if errorlevel 2  echo 已取消 & exit /b 0

rem ---------- 5. 执行烧录 ----------
echo.
echo Flashing ...  (16MB, 整片约 30-45 秒)
echo.

set "COMMON=--chip esp32s3 --port !PORT! --baud 921600 --before default-reset --after hard-reset"

if "!FLASH_MODE!"=="APP" (
  rem 只更新 APP 分区, 保留 bootloader/分区表/NVS/OTA 数据
  "!ESPTOOL!" !COMMON! write-flash 0x10000 "%BIN_APP%"
) else (
  rem 整片烧录, merged.bin 包含所有内容
  "!ESPTOOL!" !COMMON! write-flash 0x0 "%BIN_MERGED%"
)

if errorlevel 1 goto :fail

rem ---------- 6. 成功 ----------
echo.
echo ============================================================
echo   烧录成功 ^! 板子正在自动重启
echo.
echo   串口监视器 波特率 115200
echo   WiFi 热点   WebRadio-XXXX  (XXXX = MAC 低 16bit)
echo ============================================================
echo.
choice /c YN /m "是否立即打开串口监视器"
if not errorlevel 2 (
  start "" powershell -NoProfile -Command "$port='!PORT!'; $baud=115200; [System.IO.Ports.SerialPort]::GetPortNames() | Out-Null; Write-Host \"连接 $port @ $baud ...  Ctrl+C 退出\"; try { $s=New-Object System.IO.Ports.SerialPort $port,$baud,'None',8,'one'; $s.NewLine=[Environment]::NewLine; $s.Open(); while($true){ $line=$s.ReadLine(); Write-Host $line } } catch { Write-Host \"错误: $_\"; if($s){$s.Close()} }"
)
exit /b 0

:fail
echo.
echo ============================================================
echo   烧录失败 ^!
echo.
echo   可能原因:
echo     1. Arduino IDE 串口监视器占用了 COM 口 ^-^> 关掉再试
echo     2. 数据线只有供电没有数据 ^-^> 换一根 Type-C 数据线
echo     3. 接错口 ^-^> 板子上两个口, 用标记 "USB" 那个
echo     4. 921600 太高 ^-^> 本脚本不提供降速, 先用 460800 重试
echo     5. 首次烧录没进下载模式 ^-^> 按住 BOOT 点一下 RST 再松 BOOT
echo ============================================================
exit /b 1
