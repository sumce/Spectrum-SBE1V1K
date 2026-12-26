# Spectrum / Askey SBE1V1K R3 · Windows 10 / 11 内存启动

仅用于原厂恢复模式或已确认的内存启动流程。不要用于写入式恢复或刷机页面。

1. 把 [脚本](sbe1v1k_boot.py) 和 [R3 的 initramfs.itb](https://raw.githubusercontent.com/sumce/Spectrum-SBE1V1K/f9220d8b481e08a4e1c63e1cd8b5cf9751ff5e64/ram-r3/images/initramfs.itb) 放在同一文件夹。需要 Python 3.9 或更高版本，无需安装第三方库。
2. 退出 Tftpd64 等现有 TFTP 和 DHCP 服务。拔掉路由器 WAN 和其他网线，电脑用网线直连 2.5G LAN1。有线 IPv4 保持 192.168.8.2，掩码 255.255.255.0，网关和 DNS 可留空。脚本不会改动网卡配置。可先让路由器正常通电，等网口亮起。
3. 在该目录打开管理员 PowerShell，执行 py .\sbe1v1k_boot.py 。未安装 py 启动器时可以用 python 代替 py。确认直连后按回车。只允许 Python 在这条可信的隔离网络上接收数据，无需关闭防火墙。
4. 等待“服务已就绪”。可沿用原来的内存启动方法。原厂 SBE1V1K 恢复模式一般是断电 5 秒，按住 Reset 上电，约 12 秒松开。其他系统上长按 Reset 可能重置配置。
5. 观察 DHCP OFFER/ACK，然后是 rtq7300t_boot_auto_upgrade_fw.img 和 initramfs.itb（16,268,380 字节）。第一阶段文件在内存生成，无需另找。传完会关闭脚本的 DHCP 和 TFTP，随后最多等待 120 秒检查 LuCI。下载完成不代表系统启动成功。
6. 访问 http://192.168.8.1/ ，登录 root 后设置密码，到“状态 → SBE1V1K”检查。Wi-Fi 默认未启用。
7. 按 Ctrl+C 可中止。若卡在等待，核对网口、原有服务和防火墙。如果两次传输都成功但页面打不开，记下灯色与最后几行日志，不要刷入闪存。

仅检查文件可执行 py .\sbe1v1k_boot.py --check

独立 DHCP 服务器已配置选项 43 为 ASCII askey 时可加 --tftp-only ，仍须确保 UDP 69 没有被占用。

保留 OneNAS 示例的有线地址时可加 --server 172.16.252.252（掩码 255.255.0.0），传完需自行切回 192.168.8.2/24。

此工具不会发送重启、刷写或永久保存环境的命令。固件和 Windows 网卡行为尚需实机验证。

参考 [OneNAS 原厂恢复模式说明](https://github.com/OneNAS-space/Askey_Spectrum_SBE1V1K/blob/main/README_SBE1V1K_cn.md)。脚本按电脑所选的地址生成引导器。两种配置均已与 mkimage 生成的文件逐字节比对，完整 R3 已用本机 TFTP 客户端传输并核对。
