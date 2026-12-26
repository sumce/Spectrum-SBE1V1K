# Spectrum SBE1V1K 无线硬件加速移植
## R3 内存测试版

[下载与校验](https://github.com/sumce/Spectrum-SBE1V1K/releases/tag/ram-r3-6.18.66) · [上机步骤](ram-r3/) · [构建与验证](ram-r3/BUILD.md)

R3 单独放在 `ram-r3/`，使用 Linux 6.18.66、LS3434 原生 PPE、ath12k Direct Switch 和 OpenWrt SNAPSHOT 用户空间。只用于 SBE1V1K 的 TFTP 内存启动，尚未实机验证。管理地址为 `192.168.8.1`，预设 LAN DHCP，建议先接 2.5G LAN1。请勿刷写。构建 R3 使用 `cd ram-r3/src && bash build.sh`，不要混用下方 6.12 方案的模块。

## 早期 25.12.7 适配方案

基于官方 [OpenWrt v25.12.7](https://github.com/openwrt/openwrt/tree/v25.12.7) 的独立开发工程，目标为 `qualcommbe/ipq95xx`，内核 Linux 6.12.122，无线栈 backports 6.18.67。采用 QSDK 12.5 的 PPE、NSS-DP 和 ECM，通过一个新的适配层把 ath12k 的 QCN9274 数据环接入 PPE-DS。

**目前通过 ARM64 交叉编译、符号检查和主机模拟测试。尚未在 SBE1V1K 上启动或实测无线加速。** 本工程只提供源码和内存测试配置。请勿用 sysupgrade 刷入，也不要把独立验证构建的模块装进已有系统。

## 当前可测试的路径

- **有线到无线**。PPE 将包送到 Wi-Fi 虚拟端口的队列，EDMA 经 PPE2TCL 提交给无线芯片。ath12k 从 WBM2SW6 处理发送结果、确认和缓冲区回收。
- **无线到有线**。ath12k 在终端授权时配置 HTT、WMI 和 REO 目的地，PPE 由 REO2PPE 接收数据。EDMA 的 TXCMPL 返回接收描述符，驱动检查来源、地址和占用状态后回收。
- **启用条件**。加载时的 `ppe_ds` 参数默认关闭。只对本机上的普通独立路由 AP 尝试启用。首次授权时才启动对应队列。已加入 Linux 网桥的 AP、MLO、四地址 WDS、mesh、STA、RAW 和软件加密模式均不在本轮支持范围。使用默认 `br-lan` 的 AP 不会进入该路径。
- **硬件前提**。参考 WLAN.WBE.1.6 的 WMI/HTT 接口。实际无线固件是否接受命令、PCIe 与 EDMA 能否共享 32 位 DMA 地址、三路无线能否一起稳定工作都要在设备上验证。当前采用定时器同步环索引，普通 WLAN 完成处理使用 NAPI。未移植厂商完整 FSE、MLO 或 QoS 方案。

| 入口 | 内容 |
| --- | --- |
| [ppe_ds.c](ath12k/ppe_ds.c) · [qsdk_ds.c](ath12k/qsdk_ds.c) | 无线客户端、DMA 缓冲区、终端及虚拟端口生命周期、QSDK 适配层 |
| [完整 ath12k 补丁](patches/999-sbe1v1k-ath12k-ppe-ds.patch) | 包含上述源码和 ath12k 的 HAL、DP、MAC、WMI、板型选择及构建修改 |
| [PPE-DS](modules/qca-nss-ppe/drv/ppe_ds) · [EDMA](modules/qca-nss-dp/hal/dp_ops/edma_dp/edma_v2/edma_ppeds.c) | 驱动提供端、环管理、轮询、停机保护 |
| [接口说明](docs/ppeds-abi.md) · [有线板级支持](docs/board.md) · [三路无线和校准](docs/radio-board.md) | DMA 和队列约定、端口和 PCIe 映射、原厂校准文件操作 |
| [实机验收步骤](docs/testing.md) · [只读采样工具](tools/sample-ds.sh) | 从普通无线基线开始，分别验证上下行、ECM 流表、队列、确认和错误计数 |
| [构建记录](checks) · [源码版本](sources.json) | 模块依赖、校验值、主机测试、设备树检查与上游固定提交 |

## 集成到 OpenWrt

使用普通 Linux 用户、无空格路径、干净的终端环境和全新源码目录。先安装 [OpenWrt 构建依赖](https://openwrt.org/docs/guide-developer/toolchain/install-buildsystem)。不要将其他 SDK 的 ARCH、STAGING_DIR、LINUX 或交叉编译环境变量带入 OpenWrt 的 make 流程。以下从本仓库根目录运行。

```bash
umask 022
kit="$PWD"
sha256sum -c SHA256SUMS
python3 tools/check-client.py
python3 tools/test-ppeds.py modules
git clone --depth 1 --branch v25.12.7 https://github.com/openwrt/openwrt.git ../openwrt-sbe
bash "$kit/apply.sh" ../openwrt-sbe
cd ../openwrt-sbe
ow="$PWD"
cp "$kit/config.seed" .config
make defconfig
while read -r entry; do grep -Fqx "$entry" .config || { echo "Missing $entry"; exit 1; }; done < "$kit/checks/defconfig.txt"
```

`apply.sh` 校验官方提交，合并有线、三路无线和 mac80211 构建补丁，安装 QSDK 包和无线补丁。设备专用配置会在编译 mac80211 前构建 QSDK 并导出头文件和符号。不要同时启用原生 `kmod-qcom-ppe` 或 `kmod-pcs-qcom-ipq9574`。仅在专用源码树使用，因为部分内核接口会影响整个 qualcommbe 目标。可选的 `optional-cma.patch` 默认不应用。

以下是完整系统的构建步骤。本次已完成独立内核和驱动验证，尚未跑完完整的 OpenWrt 镜像构建。未安装外部 feeds 时，配置阶段可能提示未选中包的可选依赖。需要额外软件包时，先配置对应 feeds 后重新执行 `make defconfig`。

```bash
make -j4 download
make -j4 tools/install
make -j4 toolchain/install
make -j4 target/linux/compile V=s
make -j4 package/kernel/sbe1v1k-qsdk/compile V=s
make -j4 package/kernel/mac80211/compile V=s
make -j4 V=s
```

此机型仅配置 initramfs 测试目标。eMMC、NAND 和 SPI NOR 保持禁用。测试需要独立串口、可靠的恢复方式和**同一台机器的原厂 0:ART 备份**。本仓库不分发厂商刷机包、无线固件或个人校准数据。正式测试前按[无线板级说明](docs/radio-board.md)在 RAM 中校验本机校准文件，先以 `ppe_ds=0` 建立普通无线基线，再重新内存启动测试 `ppe_ds=1`。直连模块的存在或一次测速均不足以证明硬件命中。

## 独立复现交叉编译

本次使用 [25.12.7 qualcommax/ipq807x SDK](https://downloads.openwrt.org/releases/25.12.7/targets/qualcommax/ipq807x/) 的 Cortex-A53 GCC 14.3.0 和主机工具。目标内核从 IPQ95xx 的源码及配置单独生成。验证内核使用 [verify.config](tools/verify.config)，与完整 OpenWrt 固件的模块 ABI 可能不同。需要 GNU make、主机 C 编译器、Perl、Python 3、patch、xz、zstd 等。沿用上述 `kit` 和 `ow`，在独立的新目录操作。

```bash
mkdir "$ow/../sbe-verify"
cd "$ow/../sbe-verify"
sdk=openwrt-sdk-25.12.7-qualcommax-ipq807x_gcc-14.3.0_musl.Linux-x86_64.tar.zst
curl -fLO "https://downloads.openwrt.org/releases/25.12.7/targets/qualcommax/ipq807x/$sdk"
curl -fLO https://cdn.kernel.org/pub/linux/kernel/v6.x/linux-6.12.122.tar.xz
curl -fLO https://github.com/openwrt/backports/releases/download/backports-v6.18.67/backports-6.18.67.tar.zst
sha256sum -c "$kit/checks/downloads.sha256"
mkdir sdk
tar --zstd -xf "$sdk" --strip-components=1 -C sdk
export JOBS=4 PPE_DS=1
bash "$kit/tools/verify-kernel.sh" "$ow" "$PWD/sdk" "$PWD/linux-6.12.122.tar.xz"
bash "$kit/tools/verify-wireless.sh" "$ow" "$PWD/sdk" "$PWD/backports-6.18.67.tar.zst"
export CROSS_COMPILE="$PWD/sdk/staging_dir/toolchain-aarch64_cortex-a53_gcc-14.3.0_musl/bin/aarch64-openwrt-linux-musl-"
export LINUX="$PWD/linux-6.12.122" MODULES="$PWD/modules"
python3 "$kit/tools/check-modules.py" 1
python3 "$kit/tools/check-wireless.py"
```

仅核对内核配置和 DTB 时，在另一个空目录用 `quick-check.sh` 代替 `verify-kernel.sh` 并到此停止。内核和模块哈希会受路径、工具和构建时间影响。请以目标架构、所需符号、ABI、板型及检查结果为准。

## 来源和许可

[固定版本清单](sources.json)列出五棵 CodeLinaro QSDK 12.5 驱动源码树和板级参考项目。保留上游文件各自的版权和许可证。公开 QSDK 代码与 QWRT 的实现可能有差异。本项目没有合入 OpenWrt 上游。

- 无线客户端移植自 [JiaY-shi 的原生 PPE Direct Switch 补丁及后续修改](https://github.com/LS3434/openwrt-sbe1v1k/tree/4b658848a2aaf8935b8db693f96912b39777da3b/package/kernel/mac80211/patches/ath12k)，针对 6.18.67 的驱动布局和 QSDK 12.5 的接口重新适配。板型选择来自 [Andrew LaMarche 的校准变体补丁](https://github.com/openwrt/openwrt/blob/24ab1e83d0524d8cd783b6fafc4c4eacab69aa94/package/kernel/mac80211/patches/ath12k/700-ath12k-read-calibration-variant-from-dt.patch)。
- `modules/` 已包含 `patches/qca-*.patch` 以及后续 `patches/001-ppeds-ath12k.patch` 的改动。无需再次套用。OpenWrt 构建使用 `patches/999-sbe1v1k-ath12k-ppe-ds.patch`。为便于阅读，`ath12k/` 单独列出其中四份新文件。改动这些文件时须同步更新补丁，并用 `tools/check-client.py` 检查一致性。
