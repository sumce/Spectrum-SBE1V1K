# R3 构建与验证

R3 是 Spectrum SBE1V1K 的定制内存启动镜像。基于社区的原生 PPE 驱动，使用 OpenWrt 官方 SNAPSHOT 的用户空间。官方稳定版 25.12.7 没有提供 SBE1V1K 成品。本项目没有把第三方分支标为官方发行版。

## 源码和版本

| 部件 | 来源 |
| --- | --- |
| 内核源码 | [Linux 6.18.66](https://cdn.kernel.org/pub/linux/kernel/v6.x/linux-6.18.66.tar.xz)，下载散列固定在 build.sh |
| OpenWrt 内核补丁、网口和无线补丁 | [LS3434/openwrt-sbe1v1k 4b658848](https://github.com/LS3434/openwrt-sbe1v1k/tree/4b658848a2aaf8935b8db693f96912b39777da3b)，[与 tested 标签比较](https://github.com/LS3434/openwrt-sbe1v1k/compare/tested-2026-12-25...4b658848a2aaf8935b8db693f96912b39777da3b) 仅有说明文件变化 |
| Wi-Fi | [OpenWrt backports 7.2](https://github.com/openwrt/backports/releases/tag/backports-v7.2)，应用固定分支的 mac80211 补丁，含 ath12k_wifi7 原生 Direct Switch |
| 无线固件 | [LS 的 QCN9274 WLAN.WBE.1.6-01270](https://github.com/LS3434/openwrt-sbe1v1k/tree/4b658848a2aaf8935b8db693f96912b39777da3b/package/firmware/linux-firmware/files/QCN9274/hw2.0)，保留 Qualcomm Notice.txt，板级数据由官方 ipq-wifi-askey_sbe1v1k 提供 |
| 根文件系统 | [官方 qualcommbe/ipq95xx 快照](https://downloads.openwrt.org/snapshots/targets/qualcommbe/ipq95xx/) r39764-b1a5dd519a 的 initramfs，补入通过官方签名索引校验的 LuCI、简体中文、ethtool、iperf3 等包，见 src/inputs |
| 编译器 | OpenWrt 25.12.7 SDK 的 AArch64 Cortex-A53 GCC 14.3.0 交叉工具链。没有使用该 SDK 的 6.12 内核或模块。 |

## 本次改动

- 从 LS3434 的原始 Linux 6.18 系列补丁和 IPQ9570 板级 DTS 启动。保留 GPIO60 在 MDIO 扫描前释放 QCA8075、QSGMII 300 mV、256 MiB CMA、风扇温控与 LED 映射。保持 Realtek、PCS 和 qcom-ppe 为模块，便于加载 RTL826x 固件。适配 eMMC 子节点地址单元并清零两个 PCIe 根端口配置空间的保留地址单元，不改变设备号、卡槽映射、无线变体或复位引脚。
- 在 RAM 版内核 MMC 块设备层将 eMMC 标为只读。保留 ART 的分区和 nvmem 读取能力。禁用根分区挂载、恢复出厂及 sysupgrade，移除引导环境写工具和其他设备的启动计数器。保护范围仅为本镜像启动后的常规块写入，不控制引导程序、其他固件或硬件本身。
- 完整替换官方 6.18.68 模块与加载列表。内核内建防火墙、PPPoE、桥接、风扇、LED 和多种加密算法。测试版不支持在线安装 kmod，未保留与原快照内核绑定的 APK 数据库、原版 USB 控制器模块和 GPIO 按钮热插拔模块。
- 预置三口 LAN 与 DHCP，LuCI 简体中文，防火墙同时开启软件与硬件 flow offload。保留新版 fw4 的无线接口刷新机制，避免重复自动重载。仅把驱动策略设为允许三频 DS，不预设公网可用的密码、无线地区或启用开放热点。网络启动后由独立服务尝试加载无线。LuCI 状态页仅调用一个只读脚本，不读取或显示客户端列表、密码或 SSID。
- 带有设备自身数据的校准文件不进镜像。启动时由固件热插拔脚本按 PCI 对应关系从本机 0:ART 读取各自的 0x2d000 字节。系统参数和 SSH 密钥仅在内存中生成。

## 重新构建

在干净的 x86-64 Linux 目录中（保留可执行权限和符号链接），用普通用户准备 OpenWrt 编译依赖、Python 3.10+、git、curl、zstd、xz、libzstd.so.1、flex、bison、gawk、GNU make、tar、gcc、patch、libelf 和 OpenSSL 开发包。预留约 10 GiB 空间，目录名避免空格。

```sh
cd src
bash build.sh
cd fit
sha256sum -c SHA256SUMS
```

默认自动校验并准备 SDK、Linux 源码、LS3434 源码和 backports。已有干净的对应版本源树可用绝对路径预设 OW 或 SDK。源代码和编译产物严格分开，每次请用新的构建目录。构建入口会把模块与内核一起重编，最终文件是 src/fit/initramfs.itb。路径、工具链环境或时间戳变化可能使新产物的散列不同。

配套的完整构建包在 src/inputs/userland.tar.zst 中保存了应用 R3 定制前的预编译用户空间，含原快照模块，最终组装时一并删除旧模块。仅有源码时可用 userspace.sh 从固定的官方镜像和签名包重做此步骤。快照会滚动，散列不符时请使用归档输入，切勿跳过验证。此方法从源编译内核和驱动，用户态程序使用官方二进制包。

## 静态校验范围

包括内核与设备树的板型、载入地址、镜像体积、两种以上 TFTP 暂存地址的范围重叠、FIT 数据校验、CPIO 所有文件及权限、ARM64 用户程序和动态依赖、驱动加载项、模块符号提供者、无线 PCI ID 和 Direct Switch 接口。检查脚本保存在 src 目录。未模拟运行，未用真实 SBE1V1K 验证启动、DHCP、风扇、无线和吞吐。上游实测记录只代表其各自的构建。

上游 OpenWrt、Linux、各补丁与无线固件沿用各自许可证及声明。硬件加速实现和板级适配的原作者名单见 [LS3434 项目说明](https://github.com/LS3434/openwrt-sbe1v1k/blob/4b658848a2aaf8935b8db693f96912b39777da3b/.github/README.md#credits)。

## 本次镜像的核验记录

- `initramfs.itb` 为 16,268,380 字节，SHA-256 为 `a1939fa1b024a89862be98fa5f69f9453714879141553aba2bec69f19ed49884`。
- [FIT 检查记录](checks/fit-0x80000000.txt)中，内核入口为 `0x42200000`，设备树兼容 `askey,sbe1v1k`。内置 CPIO 共有 983 项。[文件与权限核验](checks/cpio.txt)和[依赖检查](checks/root.txt)均通过。
- [最终模块检查](checks/modules-final.txt)核对了 14 个模块、1,714 个强符号引用，以及 ath12k_wifi7 使用的 13 个原生 PPE-DS 函数。构建保留了[内核](checks/kernel-warnings.txt)和[无线](checks/wifi-final.txt)的模块描述元数据警告。FIT 封装时的单元地址警告来自原厂引导要求的配置名 `config@rtq7300t-rev0`，已保留该名称。
- 随附 [mac80211 补丁散列清单](checks/wifi-patches.sha256)。在固定版 LS3434 源码的 `package/kernel/mac80211` 目录中可用 `sha256sum -c` 和该清单的绝对路径核对。
