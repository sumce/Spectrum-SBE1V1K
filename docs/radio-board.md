# SBE1V1K 无线板级支持和本机校准

这套配置仅用于 initramfs 内存测试。它保留原有四个有线端口、42 个 EDMA 中断和闪存保护。eMMC、NAND 和 SPI NOR 仍然禁用，不生成 factory 或 sysupgrade 镜像。测试包不含无线固件、板级二进制文件或机器专属数据。实际启动、三路射频校准、无线速率和硬件卸载均需实机核验。

## 源码与构建

在 OpenWrt v25.12.7 和有线板级补丁基础上应用 `openwrt-radio.patch`。整合版若已自动应用，请勿重复打补丁。整合版无线补丁已包含 [ath12k 从设备树读取板型的补丁](https://github.com/openwrt/openwrt/blob/24ab1e83d0524d8cd783b6fafc4c4eacab69aa94/package/kernel/mac80211/patches/ath12k/700-ath12k-read-calibration-variant-from-dt.patch) 和本项目的 PPE‑DS 适配。

该设备的镜像配方加入三个包。构建后检查以下配置均为 `y`。

```text
CONFIG_PACKAGE_kmod-ath12k=y
CONFIG_PACKAGE_ath12k-firmware-qcn9274=y
CONFIG_PACKAGE_ipq-wifi-askey_sbe1v1k=y
```

- [kmod-ath12k](https://github.com/openwrt/openwrt/blob/v25.12.7/package/kernel/mac80211/ath.mk#L367-L390) 会引入 mac80211、QMI、MHI、QRTR 等依赖。目标内核需支持 PCI、MSI、QCOM PCIe 控制器、QMP PCIe PHY、设备树和固件加载。请保留对应的 `CONFIG_PCI`、`CONFIG_PCI_MSI`、`CONFIG_PCIE_QCOM`、`CONFIG_PHY_QCOM_QMP_PCIE`、`CONFIG_OF` 和 `CONFIG_FW_LOADER`。无需额外开启 ATH12K_AHB。
- [QCN9274 固件包](https://github.com/openwrt/openwrt/blob/v25.12.7/package/firmware/linux-firmware/qca_ath12k.mk#L11-L17) 和 [ipq-wifi 配方](https://github.com/openwrt/openwrt/blob/v25.12.7/package/firmware/ipq-wifi/Makefile) 在正常构建时取得所需文件。板级补丁补上稳定版本缺少的 Askey 包注册。该版的 ipq-wifi 源归档已有 [SBE1V1K 三套板级数据和监管数据库](https://github.com/openwrt/firmware_qca-wireless/commit/0c67bbcca45f7fc00255dbb078754cac89d3f40e)。
- ath12k 按 PCI ID 和硬件版本自动选择固件。这里适配 `17cb:1109` 及 `ath12k/QCN9274/hw2.0`。驱动优先读取 `firmware-2.bin`，部分旧固件支持单独的 `amss.bin` 和 `m3.bin`。双 MAC 模式需要相应的固件数据段。无需手工指定固件路径。若实机日志显示其他硬件版本，应暂停测试，核对型号及固件。

## 本机校准

[上游 SBE1V1K 设备树](https://github.com/openwrt/openwrt/blob/31c49dd07660a8c9a3b8a34f6fb66ec37244c948/target/linux/qualcommbe/dts/ipq9570-sbe1v1k.dts) 使用 PCIe 1 → 2 → 3 → 1 的 WSI 环，PCIe 2 是控制节点。下表偏移依据[上游校准脚本](https://github.com/openwrt/openwrt/blob/31c49dd07660a8c9a3b8a34f6fb66ec37244c948/target/linux/qualcommbe/ipq95xx/base-files/etc/hotplug.d/firmware/11-ath12k-caldata)，从 `0:ART` 分区文件开头计算，每块长度为 `0x2d000` 字节。

| PCI 地址 | 板级变体 | 校准偏移 | 复位 GPIO |
| --- | --- | --- | --- |
| 0001:01:00.0 | Askey-SBE1V1K_1 | 0x58800 | 26 |
| 0002:01:00.0 | Askey-SBE1V1K_4 | 0x8a800 | 29 |
| 0003:01:00.0 | Askey-SBE1V1K_2 | 0xbc800 | 32 |

**只使用同一台设备已有的原厂 `0:ART` 分区备份。** 缺少备份时保持无线模块未加载，仍可开展有线测试。请勿使用别台设备的校准数据、完整 eMMC 镜像或刷机包代替分区文件。工具检查长度、明显空白、重复块和传输校验值，无法判断备份归属或校准内容真伪。

1. 在持有分区备份的本地 Linux 电脑运行，输出目录应先不存在。不要把该目录放到源码仓库或公开构建目录下。

   ```sh
   python3 tools/extract-sbe1v1k-cal.py /private/ART.bin ./sbe1v1k-cal
   ```

2. 通过本机与测试路由器之间的私有连接，将生成的整个目录复制到该机的 `/tmp/sbe1v1k-cal`。保留私有权限。只需传输该目录中的三份数据和各自的校验文件。临时目录里的文件重启后失效。
3. 从可信的串口控制台进入内存系统，在加载 ath12k **之前**执行以下命令。

   ```sh
   /usr/sbin/sbe1v1k-caldata
   ```

   预启动脚本只对 `spectrum,sbe1v1k` 的 initramfs 生效。它把 ath12k 从默认加载列表中移出，并用 PCI 的 `driver_override` 暂停三块无线设备的驱动绑定。校准脚本会检查板型、PCI 标识、板级变体、板级文件哈希和每个校准块，在 RAM 中装入数据后解除暂停。若校验失败，请检查日志及实际板型，不要跳过校验强行加载。此配置不从 eMMC 读取原厂 MAC，实际接口地址还需确认。

## 模块参数与确认

按主文档先就绪 QSDK 驱动及 PPE‑DS 提供端。[稳定版 ubox](https://github.com/openwrt/ubox/blob/6f78fa496bf36c55864a41e353df7d13f04b1077/kmodloader.c#L1071-L1255) 的 `modprobe` 会忽略模块名后的参数。可让 `kmodloader` 从内存中的专用目录读取参数并处理模块依赖。首次测试应保持 `ppe_ds=0`，确认三路校准与 Wi‑Fi 正常后，重新内存启动并完成校准，再把下面的值改为 `1` 测试。

```sh
d=$(mktemp -d /tmp/sbe-wlan.XXXXXX) || exit 1
printf '%s\n' 'ath12k ppe_ds=0' > "$d/ath12k"
/sbin/kmodloader "$d/"
cat /sys/module/ath12k/parameters/ppe_ds
dmesg | grep -Ei 'ath12k|qmi|firmware|caldata|ppe.ds'
iw phy
```

`ppe_ds` 仅在加载时设置，`Y` 只表示已请求直接交换。仍须查看 PPE‑DS 实际注册、虚拟端口及测试流量下的收发计数。WSI 分组后无线设备数量不能简单依靠 `iw phy` 条目数判断，请同时确认三个 PCI 设备、驱动绑定及每路 QMI 日志。

## 验证与可选内存设置

已在官方源码上按顺序验证有线板级补丁与无线板级补丁。使用 Linux 6.12.122 的头文件、GCC 预处理器和内核 DTC 生成 DTB，检查三路 PCIe 的 PHY、复位线、WSI 双向引用、板级变体、TZAPP 保留区、有线中断与闪存禁用状态。DTC 仍报告原板级树的 9 条警告，涉及虚拟总线节点、SPI 地址属性与重复单元地址。无线节点未新增警告。用合成数据模拟了本地提取、文件错误拒绝及加载暂停与解除。未接触真实个人校准文件。

若实机持续出现 QMI 连续 DMA 内存分配失败，可单独评估 `optional-cma.patch`。它在该板设备树上启用 256 MiB 可复用的 CMA 区域，地址由内核动态分配。该补丁默认不应用，仅验证过设备树编译和独立的内核配置解析。它会改变内核配置，需要重新构建内核、所有模块和镜像，不能与默认构建的模块混用。引导参数中的 `cma=` 可覆盖设备树设置。
