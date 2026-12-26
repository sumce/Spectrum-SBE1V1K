# SBE1V1K RAM 镜像无线文件核对记录

设备树把三个 PCIe 节点分别映射到 `Askey-SBE1V1K_1`、`Askey-SBE1V1K_4`、`Askey-SBE1V1K_2`。三路都查找 `/lib/firmware/ath12k/QCN9274/hw2.0/`。本记录仅证明离线文件来源与完整性，未在实机确认芯片版本、射频校准或 PPE‑DS 工作状态。镜像不含任何单机 ART 校准数据，必须使用本机数据。

| 文件 | 来源和版本 | SHA-256 |
|---|---|---|
| `firmware-2.bin` | [ath12k-firmware-qcn9274 20261019-r3](https://downloads.openwrt.org/releases/25.12.7/packages/aarch64_cortex-a53/base/ath12k-firmware-qcn9274-20261019-r3.apk)，WLAN.WBE.1.6-01243-QCAHKSWPL_SILICONZ-1 | `5115c1c1e91278f0c50dcf2bbdacf9ba666cd5e99d225005c4d462d234deebfc` |
| `Notice.txt` | 同一固件 APK 的原始声明 | `097ceeb6f03dad7e74a2de0f217b1dad149989e550681e8726908ef477c9d58f` |
| `board-2.bin` | [ipq-wifi 2026.11.12~e1c4cbaf](https://sources.openwrt.org/ipq-wifi-2026.11.12~e1c4cbaf.tar.zst) 中的 `board-askey_sbe1v1k.qcn9274` | `57ef9bfb61a00bbf5d1d7e4ea7703ee06cdc451b2264f6007cae7c3d8a17fac5` |
| `/lib/firmware/regulatory.db` | [wireless-regdb 2026.09.03-r1](https://downloads.openwrt.org/releases/25.12.7/packages/aarch64_cortex-a53/base/wireless-regdb-2026.09.03-r1.apk) | `c682b8e0f2f61385929586409f092638ba84dd795503d220be15b5c3d16dd75d` |

## 校验方法

- 以 OpenWrt [v25.12.7 发布密钥配方](https://github.com/openwrt/openwrt/blob/v25.12.7/package/system/openwrt-keyring/Makefile) 的源码校验值核对 [openwrt-keyring 源档](https://sources.openwrt.org/openwrt-keyring-2025.12.10~f0670054.tar.zst)，提取 `openwrt-25.12.pem`。使用 apk-tools 离线验证 [aarch64_cortex-a53/base 签名索引](https://downloads.openwrt.org/releases/25.12.7/packages/aarch64_cortex-a53/base/packages.adb)，再对两个 APK 的 ADB 元数据和所用文件逐项核对 SHA-256。签名覆盖索引，APK 通过索引和文件摘要验证。
- 对照 [ipq-wifi 配方](https://github.com/openwrt/openwrt/blob/v25.12.7/package/firmware/ipq-wifi/Makefile) 验证源码包 SHA-256 为 `2d525d7af66de1dc947aff2653669265ccad678424e7fdfe71aebc6c55692437`。板级补丁补齐 Askey 包注册，归档内的板级数据覆盖通用固件 APK 中的同名文件。三条 `bus=pci,qmi-chip-id=0,qmi-board-id=255` 变体与 DTS 一致，另有板级监管数据。
- 固件采用 [linux-firmware 20261019 WHENCE](https://gitlab.com/kernel-firmware/linux-firmware/-/blob/20261019/WHENCE) 指定的 [Qualcomm Atheros 许可](https://gitlab.com/kernel-firmware/linux-firmware/-/blob/20261019/LICENSES/LICENSE.QualcommAtheros_ath10k)，限 Qualcomm Atheros 芯片配套使用，以原样二进制形式提供并保留声明。[wireless-regdb](https://github.com/openwrt/openwrt/blob/v25.12.7/package/firmware/wireless-regdb/Makefile) 采用 ISC 许可。两份许可原文位于镜像 `/usr/share/licenses/sbe1v1k-radio/`。
- [Askey BDF 上游提交](https://github.com/openwrt/firmware_qca-wireless/commit/0c67bbcca45f7fc00255dbb078754cac89d3f40e) 标明其来自原厂固件。该归档未提供这组 BDF 的单独再分发许可。此处仅用于本机 RAM 验证。
