# Spectrum / Askey SBE1V1K · R3 内存测试版

**只给 SBE1V1K（RTQ7300T）的 TFTP 内存启动流程使用。** 不要在 LuCI 升级页、U-Boot 固件写入页、自动刷写脚本或分区写入命令中使用。尚未在本机实测。路由器断电后，本次调试的设置与密码会丢失。

[GitHub 预发布页面](https://github.com/sumce/Spectrum-SBE1V1K/releases/tag/ram-r3-6.18.66) · [固件校验值](SHA256SUMS) · [构建与版本](BUILD.md) · [检查结果](checks/fit-0x80000000.txt)

本次只有一份 `initramfs.itb`，大小为 16,268,380 字节。采用 Linux 6.18.66、LS3434 原生 PPE 和官方 OpenWrt SNAPSHOT 用户空间。相比 R2，改用了针对该板卡的交换机复位和网口初始化流程。此前两个千兆口出现过有链路但 ARP 无响应的情况，本版能否解决待上机确认。

## 第一次连接

Windows 用户可用 [Python 启动脚本和分步说明](boot/)。脚本会提供两个阶段的文件，使用脚本时请先退出原有 TFTP 软件。

1. 校验 `initramfs.itb` 与随包的 `SHA256SUMS`。Windows 可执行 `Get-FileHash .\initramfs.itb -Algorithm SHA256`。
2. 沿用已经确认只启动内存镜像的 TFTP 环境，保留第一阶段启动脚本、电脑 TFTP 服务地址和引导程序请求的文件名。若原厂恢复模式依次请求 `rtq7300t_boot_auto_upgrade_fw.img` 和 `initramfs.itb`，只替换第二个文件。可查阅[原厂恢复模式的中文说明](https://github.com/OneNAS-space/Askey_Spectrum_SBE1V1K/blob/main/README_SBE1V1K_cn.md)。不要把内核文件改名覆盖第一阶段脚本。
3. 电脑用网线直连 **2.5G LAN1**，也可以试两个千兆口。先拔掉上级网络及其他网线。若现有 TFTP 引导必须使用另一个端口，先完成下载，再换到 LAN1。传输完成不代表内核已经起来。
4. 若用 Windows 的 TFTP 软件兼做 DHCP 服务器，在第二个文件传输完成后立即停止电脑端的 DHCP 服务，再等待约 1 至 2 分钟。电脑原本设成 `192.168.8.2/24` 的可以保持不变，也可改回自动获取。自动分配范围为 `192.168.8.100` 至 `192.168.8.249`。
   若启动时检测到其他 DHCP 服务器，OpenWrt 可能拒绝分配地址。这时继续用静态地址登录，确认已关掉另一台 DHCP 服务器，再通过 SSH 执行 `/etc/init.d/dnsmasq restart`。
5. 浏览器打开 [http://192.168.8.1](http://192.168.8.1/)，或用 `ssh root@192.168.8.1`。初始 root 密码为空。仅在隔离网络中登录，立即为本次启动设置密码。每次重启都会重新生成 SSH 主机密钥。
6. 打开 **状态 → SBE1V1K**。要查看无线，在网络菜单中按所在地法规设置国家或地区、频段、加密和密码，再启用所需的 SSID。初始没有开放热点。无线数据来自这台设备自己的 ART 分区，若缺失，请不要使用其他设备的校准文件。

| 网口 | 系统名 | 默认用途 |
| --- | --- | --- |
| 2.5G | lan1 | LAN，优先用于管理 |
| 两个 1G | lan2、lan3 | LAN，均加入 br-lan |
| 10G | wan | WAN，默认 DHCP 客户端 |

## 正面状态灯

开机先由 OpenWrt 控制蓝灯。启动后进行一次检查，最长约 60 秒。下表只适用于正面状态灯。灯色和时间仍需真机核对。

| 颜色 | 说明 |
| --- | --- |
| 绿色 | LAN 已配置管理地址，至少一个 LAN 口有载波，网页和 SSH 进程已启动。仍需用电脑确认能访问。 |
| 蓝色 | 可能仍在启动。完成检查后保持蓝色通常表示管理进程已启动，检查时没有 LAN 载波。 |
| 红色 | 检查结束时缺少管理地址、已加入网桥的端口或管理进程。早期快速红闪也可能是 failsafe。 |

灯色记录启动时的检查结果，之后插拔网线不会重新检查。若接线后仍不通，记录正面灯色和插入的物理端口，先确认电脑可用的地址。若发现反复重启，或明显过热且风扇不转，断电结束测试。

## 怎么确认加速

先确认管理页面和 DHCP，再设置密码并连接 WAN。用不同的终端经 WAN 做持续下载和上传。直接访问路由器本机或在路由器上运行 iperf3 服务端，只能测到本机收发。要检验转发，请把 iperf3 服务端放在 WAN 对端。

- **状态 → SBE1V1K** 会定期刷新。SSH 下也可在有流量的前后各执行一次 `sbe-status`，无需串口。
- `PPE flowtable` 的 `bound` 反映是否挂接，`valid` 是有效项数量，`with_packets` 是含非零包数的流数量。持续下载时同一条流可以一直只算一条。`packets_sum` 汇总当前有效流的包数，表项过期后这个合计值可能下降。可在本机进一步查看 `nft list flowtables` 与 `/sys/kernel/debug/ppe/flows` 的 per-flow 计数。原始流表可能包含地址，请勿公开。
- `Direct Switch band policy=2,5,6` 表示策略允许三频。无线客户端连接后，对照 PPE 的 `up_desc`、`down_desc` 和 ath12k 的 `tx_complete`、`rx_recycled`。计数随对应方向流量增长、`faulted` 与 `bad_cookie` 不增加，才能支持加速正在工作的判断。无线关闭时没有相关流量很正常。
- 实验性 Direct Switch 有故障时，可通过 SSH 执行 `echo 0 > /sys/module/ath12k_wifi7/parameters/ppe_ds_band`，再断开并重连客户端。恢复用 `echo all > /sys/module/ath12k_wifi7/parameters/ppe_ds_band`。设置对新授权的终端生效。
- 真正同时使用多条链路的 MLO 终端仍要 CPU 在 PPE 和 Wi-Fi 芯片之间传包。IPv6 高负载、10G 线速、不同硬件修订版的射频能力和长时间稳定性都没有在这份镜像上实测。另见 [H/W 4.1 及更高版本的 5 GHz BDF 报告](https://github.com/openwrt/openwrt/issues/26100)。

详见 [构建说明](BUILD.md)。R3 使用单一原生驱动方案，之前的 R2 A/B 镜像和 QSDK 12.5 模块不能与它混装。
