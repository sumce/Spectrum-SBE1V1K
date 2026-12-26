@echo off
setlocal
cd /d "%~dp0" || exit /b 1
set "TFTP_INI=%CD%\tftpd32.ini"
set "TFTP_DIR=%CD%\tftp-root"
echo SBE1V1K R3 / Tftpd64 portable / RAM BOOT ONLY
echo Direct cable to 2.5G LAN1. Disconnect WAN and all other router cables.
echo Close other DHCP and TFTP servers first. This launcher does not change your IP.
echo Required wired IPv4: 172.16.252.252   Mask: 255.255.0.0   No gateway
echo After both transfers, close Tftpd64 and restore 192.168.8.2/24.
echo.
if not exist "tftp-root\initramfs.itb" (
  echo Please copy the original R3 initramfs.itb into tftp-root first.
  pause
  exit /b 1
)
powershell.exe -NoProfile -NonInteractive -Command "$ErrorActionPreference='Stop'; $a=@(Get-NetIPAddress -AddressFamily IPv4 -IPAddress '172.16.252.252' -ErrorAction SilentlyContinue); if($a.Count -ne 1 -or $a[0].PrefixLength -ne 16 -or $a[0].AddressState -ne 'Preferred'){Write-Host 'Check static IPv4 and cable. Power the router on first.'; exit 1}; $n=Get-NetAdapter -InterfaceIndex $a[0].InterfaceIndex; if(-not $n.HardwareInterface -or ($n.InterfaceType -ne 6 -and $n.ifType -ne 6)){Write-Host 'Check Ethernet adapter.';exit 1}; Write-Host 'Adapter:' $n.Name; foreach($line in (Get-Content -LiteralPath '.\SHA256SUMS')){ $hash,$file=$line -split '  ',2; if((Get-FileHash -LiteralPath $file -Algorithm SHA256).Hash -ne $hash){Write-Host 'Unexpected file:' $file; exit 1} }; Write-Host 'Files verified.'"
if errorlevel 1 (
  echo Check the message above. Nothing was started.
  pause
  exit /b 1
)
copy /y "%CD%\source\recovery.ini" "%TFTP_INI%" >nul || exit /b 1
echo Confirm the isolated Ethernet cable, then press any key.
pause
start "" /wait "%CD%\tftpd64.exe"
endlocal
