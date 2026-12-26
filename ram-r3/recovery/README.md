# SBE1V1K R3 · 单次内存启动

仅用于原厂 SBE1V1K / RTQ7300T 的 RAM 恢复流程。自定义引导程序可能改变 Reset 和自动下载的行为，不能确认用途时请停止。不要把两个文件写入闪存。电脑用网线直连 2.5G LAN1，路由器拔掉 WAN 和其他网线。关闭旧的 Python、TFTP、DHCP 服务。每次只开一套。

**请使用 [便携小包](SBE1V1K-R3-TFTP-Lite.zip) 中的完整目录结构**，另外复制[原版 R3 initramfs.itb](https://raw.githubusercontent.com/sumce/Spectrum-SBE1V1K/f9220d8b481e08a4e1c63e1cd8b5cf9751ff5e64/ram-r3/images/initramfs.itb) 到解压后的 tftp-root 文件夹。仓库中单独陈列的脚本和配置信息供检查。请用小包内自带的 SHA256SUMS 核对运行时文件，仓库本目录的 SHA256SUMS 用于核对压缩包和第一阶段引导文件。

## Windows 10 / 11

1. 完整解压至新的可写目录。若用小包，将此前下载的 R3 文件复制到 tftp-root 文件夹，文件名为 initramfs.itb，大小 16,268,380 字节。第一阶段 rtq7300t_boot_auto_upgrade_fw.img 为 859 字节，保持原名。
2. 记录原先有线 IPv4 配置。按 Win+R，运行 ncpa.cpl，右键“以太网”选择属性，打开 Internet 协议版本 4（TCP/IPv4）。仅将这张有线网卡临时设为 172.16.252.252，掩码 255.255.0.0，网关和 DNS 留空。不要同时配置第二个有线地址。Wi-Fi 不需要改。工具不会改动网卡。
3. 先让网口连上。双击 Start-Windows.cmd，它会检查网卡和文件散列，指定本包的配置及 TFTP 目录，按提示启动便携版 Tftpd64。只在可信的直连网卡上允许程序。不要关闭系统防火墙。
4. 确认 Server interfaces 为 172.16.252.252，Current Directory 指向本次解压的 tftp-root。TFTP Server 与 DHCP Server 应同时开启。若看到其他地址或目录，先退出。配置写在 tftpd32.ini 中，64 位版也用这个名字。
5. 等服务开始后，按原先的 RAM 恢复方法操作。原厂恢复一般是断电 5 秒，按住 Reset 上电约 12 秒，松开。Log viewer 中应依次看到 DHCP、读取第一阶段文件和读取 initramfs.itb。
6. 两个文件都传完就退出 Tftpd64。把电脑有线网卡改回 192.168.8.2，掩码 255.255.255.0，隔离测试期间无需网关和 DNS。等 1 至 2 分钟，打开 http://192.168.8.1/ ，设置 root 密码。结束后恢复电脑原有配置。

## 原生 dnsmasq 对照

[OneNAS 原始流程](https://github.com/OneNAS-space/Askey_Spectrum_SBE1V1K/blob/main/README_SBE1V1K_cn.md) 使用 macOS 的 dnsmasq。Windows 版 Tftpd64 是独立实现，额外显式设置 BootFile 和 66。要对照原方案，请使用能直接控制有线网口的 macOS 或 Linux。WSL 默认 NAT 无法直接接收来自网线的二层广播。

安装 dnsmasq（macOS 可用 brew install dnsmasq，Ubuntu 可用 sudo apt install dnsmasq-base）。在网络设置中将直连有线接口设为 172.16.252.252/16，网关及 DNS 留空。Mac 下用 networksetup -listallhardwareports 查网口名，Linux 下用 ip -br link 查网口名。进入解压目录，替换下方示例接口名 en7 后运行。

    sh Start-dnsmasq.sh en7

脚本会校验文件并用独立配置启动 dnsmasq，使用广播、地址池 172.16.252.10 至 .20、5 分钟租期、43=askey、无网关和 DNS。见到启动日志后执行上面第 5 步。两次 sent 均出现后按 Ctrl+C，再执行第 6 步的有线地址及管理页面操作。R3 使用 192.168.8.1。

## 如何定位

- 反复 OFFER/ACK 且未见文件请求，只能说明服务端重复应答。先检查恢复模式、服务显示的地址、是否只有一台 DHCP 服务器。可用 Wireshark 在有线接口查看 arp || dhcp || tftp。观察 ACK 中的 Next server IP、选项 43，以及其后的 ARP 和读文件请求，无需公开抓包。
- 只传完第一阶段时，核对第二个文件的名称与大小。第一阶段明确指定服务器 172.16.252.252。
- 两个都传完，再进入启动和 LAN 排查。若发现明显过热或反复重启，断电结束。

## 版本与验证

Tftpd64 4.74 x64 程序与帮助文件来自 [上游便携包](https://github.com/PJO2/tftpd64/releases/download/v4.74/tftpd64_portable_v4.74.zip)，程序未修改，附带 EUPL-EN.pdf。[对应完整源码](https://github.com/PJO2/tftpd64/tree/v4.74)。原压缩包 SHA-256 为 3ad38a71c0d7d42915429f8f02945e27bcf88161ad1028980d1364af8f76bf22。本包另提供专用 ini 配置、检查脚本和启动文件。

第一阶段由 mkimage 按 source/auto.its 和 source/boot.cmd 生成，脚本只有 setenv serverip、tftpboot 和 bootm。Linux 内核入口为 0x42200000。[R3 构建说明及固件来源](https://github.com/sumce/Spectrum-SBE1V1K/tree/96ec8eb8ffb746ec52c351b899acce379d8ab895/ram-r3)。已校验第一阶段、R3 文件及 dnsmasq 2.93 配置语法，用 dnsmasq 在本机回环地址完成两次 TFTP 传输并逐字节比对。Windows 版程序、物理 DHCP 和路由器启动尚未实测。
