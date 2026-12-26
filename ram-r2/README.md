**先下载 `initramfs-A-lan8.itb`。只用于 Spectrum SBE1V1K 的 RAM 启动测试，尚未实机验证。** 不要通过固件升级页面、自动刷写流程或分区写入命令安装。两份文件各自完整，A 和 B 仅表示两种驱动配置，和双分区无关。

| 文件 | 建议用途 | 传输大小 |
|---|---|---:|
| [下载 initramfs-A-lan8.itb](https://raw.githubusercontent.com/sumce/Spectrum-SBE1V1K/417dc05572b388c5bedb9a42f120e851a4dc4cdc/ram-r2/images/initramfs-A-lan8.itb) | 先试这份。保留 QSDK 12.5 与 ath12k，新增 UNIPHY 父时钟名称回退，按板级配置将 QCA8075 发送幅度设为 300 mV | 17,158,756 字节 |
| [下载 initramfs-B-lan8.itb](https://raw.githubusercontent.com/sumce/Spectrum-SBE1V1K/417dc05572b388c5bedb9a42f120e851a4dc4cdc/ram-r2/images/initramfs-B-lan8.itb) | A 无法连接时才用。改用 OpenWrt 25.12.7 的 qcom-ppe 和 PCS 驱动，只启用两个千兆口。无 QSDK 和无线模块 | 10,267,764 字节 |

### 上机测试

- 在已确认只从 RAM 启动的 TFTP 环境中使用。自动下载时，按引导程序实际请求的文件名提供所选镜像。保留引导阶段所需的电脑静态 IP，待传输结束、系统启动后再测试 LAN。
- 电脑用网线直连任一 **1G LAN** 口，拔掉上级网络和其他网线。管理地址为 **http://192.168.8.1/**。两版都已配置 LAN DHCP 地址池 `192.168.8.100–192.168.8.249`，也可将电脑设为 `192.168.8.2/24`。如果使用带 DHCP 的 TFTP 软件，测试 LAN 时请关闭电脑端 DHCP 服务器。WAN、无线和 ECM 默认关闭。首次登录请设置 root 密码。
- 出现异常时，记录最后的灯色、网线所接端口、分到的地址和是否能打开网页。风扇不转且温度上升、连续重启时停止测试。

### 预期状态灯

| 灯色 | 表示的阶段 |
|---|---|
| 蓝、白 | 内核 LED 初始化、OpenWrt 预启动 |
| 红、紫 | 正在加载底层网口驱动或 PPE，持续停留时优先查这一阶段 |
| 黄 | 网口注册或等待 LAN 地址和链路就绪 |
| 青 | `br-lan` 有载波且已绑定 `192.168.8.1/24` |
| 绿 | 检测到静态测试电脑 `192.168.8.2` 的有效 ARP 表项。电脑使用 DHCP 时保持青色也可以正常通信 |

灯色只能辅助判断进度，实际颜色、网络收发和硬件加速均待实机确认。已完成 FIT、内存区间、内置文件系统和模块符号检查。未验证实机 DHCP 租约。镜像不包含单机 ART、校准备份或预置私钥。

### 源码与校验

基于本仓库提交 `a0d9d969` 与 OpenWrt v25.12.7，Linux 6.12.122。下载后请根据 [SHA256SUMS](https://raw.githubusercontent.com/sumce/Spectrum-SBE1V1K/417dc05572b388c5bedb9a42f120e851a4dc4cdc/ram-r2/images/SHA256SUMS) 校验。固件分支包含 [构建说明与增量源码](https://github.com/sumce/Spectrum-SBE1V1K/blob/ram-v25.12.7-lan8-r2/ram-r2/BUILD.md)。A 的无线固件和 BDF 来自 OpenWrt 上游，相关声明和许可说明见 ram-r2/src/radio/evidence.md 及系统内的 `/usr/share/licenses/sbe1v1k-radio/`。
