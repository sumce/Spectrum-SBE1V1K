@echo off
setlocal EnableExtensions DisableDelayedExpansion
cd /d "%~dp0" || exit /b 1
set "TFTP_INI=%CD%\r3-active.ini"
set "TFTP_DIR=%CD%\r3-active"
rem The data below is a checked 855-byte mkimage FIT for the 192.168.8.2 host.
set "R3_FIT8=0A3+7QAAA1cAAAA4AAAChAAAACgAAAARAAAAEAAAAAAAAABLAAACTAAAAAAAAAAAAAAAAAAAAAAAAAABAAAAAAAAAAMAAAAEAAAAO2sul7AAAAADAAAAGgAAAABTQkUxVjFLIHJlY292ZXJ5IGxhdW5jaGVyAAAAAAAAAwAAAAQAAAAMAAAAAQAAAAFpbWFnZXMAAAAAAAFSVFE3MzAwVAAAAAAAAAADAAAADQAAAABtb2RlbCBtYXJrZXIAAAAAAAAAAwAAAAEAAAAbAAAAAAAAAAMAAAAJAAAAIGZpcm13YXJlAAAAAAAAAAMAAAAEAAAAJWFybQAAAAADAAAABQAAACpub25lAAAAAAAAAAFoYXNoLTEAAAAAAAMAAAAgAAAARW40C5z/s3qYnKVE5rt4Cix4kB0/szc4doURowYXr6AdAAAAAwAAAAcAAAA2c2hhMjU2AAAAAAACAAAAAgAAAAFzY3JpcHQAAAAAAAMAAAAXAAAAAGJvb3QgT3BlbldydCBpbml0cmFtZnMAAAAAAAMAAABPAAAAG3NldGVudiBzZXJ2ZXJpcCAxOTIuMTY4LjguMgp0ZnRwYm9vdCAweDgwMDAwMDAwIGluaXRyYW1mcy5pdGIKYm9vdG0gMHg4MDAwMDAwMAoAAAAAAwAAAAcAAAAgc2NyaXB0AAAAAAADAAAABAAAACVhcm0AAAAAAwAAAAUAAAAqbm9uZQAAAAAAAAABaGFzaC0xAAAAAAADAAAAIAAAAEUxeUw5FnqTIY2M9DS+MnZSyqVjzlyBFaHSe/Z6vOFHvQAAAAMAAAAHAAAANnNoYTI1NgAAAAAAAgAAAAIAAAACAAAAAgAAAAlkZXNjcmlwdGlvbgAjYWRkcmVzcy1jZWxscwBkYXRhAHR5cGUAYXJjaABjb21wcmVzc2lvbgBhbGdvAHRpbWVzdGFtcAB2YWx1ZQAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA"
echo SBE1V1K R3 / direct Ethernet / RAM only
echo Power the router on normally first. Leave only the PC connected to 2.5G LAN1.
echo Your Windows IP settings will not be changed.
if not exist "tftpd64.exe" goto :missing
if not exist "source\recovery.ini" goto :missing
if not exist "tftp-root\initramfs.itb" goto :missing
:check
echo.
echo Checking wired adapters...
powershell.exe -NoProfile -NonInteractive -Command "$ErrorActionPreference='Stop'; $wanted=@{'192.168.8.2'=24; '172.16.252.252'=16}; $cards=@(Get-NetAdapter -Physical | Where-Object { $_.InterfaceType -eq 6 -or $_.ifType -eq 6 }); if (!$cards.Count) { Write-Host 'No physical Ethernet adapter. Check Device Manager and the USB adapter.'; exit 1 }; $ips=@(Get-NetIPAddress -AddressFamily IPv4 -PolicyStore ActiveStore -ErrorAction SilentlyContinue); $choices=@(); foreach ($card in $cards) { $idx=$card.InterfaceIndex; Write-Host ('Ethernet #{0}  {1}  Link={2}  Speed={3}' -f $idx,$card.Name,$card.Status,$card.LinkSpeed); $rows=@($ips | Where-Object { $_.InterfaceIndex -eq $idx }); if ($card.Status -ne 'Up') { Write-Host '  No link. Power the router ON normally. Check LAN1 and cable, then retry.'; continue }; if (!$rows.Count) { Write-Host '  No active IPv4. Wait for the adapter or check IPv4 settings.'; continue }; foreach ($addr in $rows) { $ip=[string]$addr.IPAddress; Write-Host ('  IPv4 {0}/{1}  State={2}' -f $ip,$addr.PrefixLength,$addr.AddressState); if (!$wanted.ContainsKey($ip)) { continue }; if ([int]$addr.PrefixLength -ne $wanted[$ip]) { Write-Host ('  Wrong mask. Expected /'+$wanted[$ip]+' for '+$ip); continue }; $state=[string]$addr.AddressState; if ($state -in @('Duplicate','2')) { Write-Host '  Duplicate address. Disconnect other equipment.'; continue }; if ($state -notin @('Preferred','4')) { Write-Host '  Not ready yet. Wait a few seconds and retry.'; continue }; if (@($ips | Where-Object { $_.IPAddress -eq $ip }).Count -ne 1) { Write-Host '  This IP is on more than one interface.'; continue }; $choices+=$ip } }; if ($choices.Count -eq 0) { Write-Host 'No matching active wired IP. Check the lines above.'; exit 1 }; if ($choices.Count -gt 1) { Write-Host 'Multiple candidates. Leave only one recovery address active.'; exit 1 }; if (Get-Process -Name tftpd64,tftpd32 -ErrorAction SilentlyContinue) { Write-Host 'Exit the running Tftpd64 or Tftpd32 first.'; exit 1 }; $ports=@(Get-NetUDPEndpoint -LocalPort 67,69 -ErrorAction SilentlyContinue | Where-Object { $_.LocalAddress -in @('0.0.0.0',$choices[0]) }); if ($ports.Count) { foreach($p in $ports){Write-Host ('UDP {0} in use by PID {1}. Stop the other DHCP/TFTP server.' -f $p.LocalPort,$p.OwningProcess)}; exit 1 }; if ($choices[0] -eq '192.168.8.2') {exit 24}; exit 16"
set "R3_RESULT=%ERRORLEVEL%"
if "%R3_RESULT%"=="24" goto :lan8
if "%R3_RESULT%"=="16" goto :recovery
echo.
echo Supported Ethernet profiles:
echo    192.168.8.2       mask 255.255.255.0
echo    172.16.252.252    mask 255.255.0.0
echo If needed, use Win+R and ncpa.cpl to check Ethernet IPv4 settings.
choice /c RQ /n /m "R = retry, Q = quit: "
if errorlevel 2 exit /b 1
goto :check
:lan8
set "R3_ADDR=192.168.8.2"
goto :prepare
:recovery
set "R3_ADDR=172.16.252.252"
:prepare
powershell.exe -NoProfile -NonInteractive -Command "$ErrorActionPreference='Stop'; function CheckFile($path,$expected) { if (!(Test-Path -LiteralPath $path -PathType Leaf)) { throw ('Missing file: '+$path) }; if ((Get-FileHash -LiteralPath $path -Algorithm SHA256).Hash -ne $expected) { throw ('File check failed: '+$path) } }; $exe='43a8a79001510fa969ae31521aef550ff4c9c7771e903792b60a499ecf48b388'; $kernel='a1939fa1b024a89862be98fa5f69f9453714879141553aba2bec69f19ed49884'; $template='021017839ed544c324436fc8f5742a291245559573ba22640efbf1df8b3799d9'; $first='rtq7300t_boot_auto_upgrade_fw.img'; $root=$env:TFTP_DIR; $ini=$env:TFTP_INI; CheckFile 'tftpd64.exe' $exe; CheckFile 'tftp-root/initramfs.itb' $kernel; CheckFile 'source/recovery.ini' $template; $cfg=[IO.File]::ReadAllText((Resolve-Path -LiteralPath 'source/recovery.ini').Path); $cfg=$cfg.Replace('.\tftp-root','.\r3-active'); if ($env:R3_ADDR -eq '192.168.8.2') { $cfg=$cfg.Replace('172.16.252.252','192.168.8.2').Replace('172.16.252.10','192.168.8.10').Replace('255.255.0.0','255.255.255.0'); $image=[Convert]::FromBase64String($env:R3_FIT8); $digest='d9f4020514f7c50cfa387d056707f49eed92a3ec4677fd6699334345ca6a8a1b' } elseif ($env:R3_ADDR -eq '172.16.252.252') { $image=[IO.File]::ReadAllBytes((Resolve-Path -LiteralPath ('tftp-root/'+$first)).Path); $digest='997bbdb9e373fe5d803e7aa8cbf75931607fd9b18c79d929f388752121bb43b2' } else {throw 'Unexpected IP profile'}; if (Test-Path -LiteralPath $root) { $dir=Get-Item -LiteralPath $root -Force; if (!$dir.PSIsContainer -or ($dir.Attributes -band [IO.FileAttributes]::ReparsePoint)) {throw 'Choose a clean, writable R3 folder'}; foreach ($item in (Get-ChildItem -Force -LiteralPath $root)) { if ($item.Name -notin @($first,'initramfs.itb') -or ($item.Attributes -band [IO.FileAttributes]::ReparsePoint)) {throw 'Unexpected file in r3-active. Extract to a clean folder.'} } } else { [void][IO.Directory]::CreateDirectory($root) }; $boot=Join-Path $root $first; $itb=Join-Path $root 'initramfs.itb'; [IO.File]::WriteAllBytes($boot,$image); Copy-Item -LiteralPath 'tftp-root/initramfs.itb' -Destination $itb -Force; CheckFile $boot $digest; CheckFile $itb $kernel; [IO.File]::WriteAllText($ini,$cfg,[Text.Encoding]::ASCII); Write-Host ('Verified Tftpd64, R3 and RAM launcher for '+$env:R3_ADDR); Write-Host ('TFTP folder: '+$root)"
if errorlevel 1 goto :failed
echo Expected server interface: %R3_ADDR%
echo Close Python DHCP and other TFTP servers before continuing.
echo Press a key to start Tftpd64. Check its interface and r3-active folder.
echo Then use the stock RAM recovery procedure. Close Tftpd64 after BOTH transfers.
if "%R3_ADDR%"=="172.16.252.252" echo Then restore your wired IP to 192.168.8.2 / 255.255.255.0.
echo Open http://192.168.8.1/ after boot.
pause
start "" /wait "%CD%\tftpd64.exe"
exit /b
:missing
echo Put Start-R3.cmd next to tftpd64.exe in the extracted R3-TFTP folder.
echo You also need source\recovery.ini and tftp-root\initramfs.itb.
:failed
echo No DHCP or TFTP service started by this launcher.
pause
exit /b 1
