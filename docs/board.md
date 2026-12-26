# SBE1V1K 有线加速开发板支持

此补丁面向 OpenWrt v25.12.7 的 `qualcommbe/ipq95xx` 源码目标。设备名为 `spectrum_sbe1v1k`。仅供 initramfs 内存测试，尚未实机验证启动、风扇转速、PHY 协商和流量卸载。须另行编入本项目的 QSDK 12.5 内核模块，并选中 `CONFIG_TARGET_ROOTFS_INITRAMFS=y`。单独应用板级补丁后没有可用的原生 PPE 数据通路。

## 适配内容

- 保留其他设备的原生 PPE。仅对本机移除原生 PPE 设备树节点、停用三组 PCS，排除 `kmod-qcom-ppe` 和 `kmod-pcs-qcom-ipq9574`，避免重复接管寄存器与 EDMA。
- 从 QWRT R26.12.06 的设备树核对四个数据端口、交换机位图、MDIO 地址、EDMA 寄存器及中断表。QSDK 12.5 的 `edma_irq_init()` 顺序为 28 个 Tx、4 个 Rx、1 个杂项中断（261）和 9 个可选 PPEDS 中断。没有移入 QSDK 14 样例中额外的四个 RxFill 中断。保留 `nss-edma-clk`，供当前驱动引用。
- 依据 `nss_dp_of_get_pdata()` 和 `nss_dp_mdio_attach()` 补齐每个 DP 的 `phy-mode`、`qcom,link-poll`、`qcom,phy-mdio-addr` 和 `mdio-bus`。交换机及每个端口也显式引用 MDIO 总线。eth2 和 eth3 采用 QSGMII，以满足 Linux 6.12 的 QCA807x 组接口检查。10G PHY 的 Clause 45 地址为 0。此目标的内核配置包含 RTL8261N、QCA807x、QCA808x、IPQ4019 MDIO。未烧录固定 MAC 地址，若引导程序未填入有效 MAC，DP 驱动会随机产生本地地址。
- 设备配置采用原包 `/etc/board.d/02_network` 的角色。交换机寄存器中的端口位图与 Linux 接口角色独立。已在本机的 DP 驱动中按端口 ID 固定网口名称，防止探测延后造成 WAN 与 LAN 名称互换。仍须在隔离网络中逐口验证。

| Linux 预期名称 | 交换机端口 | MDIO 地址 | 接口模式 | 网络 |
| --- | --- | --- | --- | --- |
| eth0 | 6 | 0x00 | USXGMII | LAN |
| eth1 | 5 | 0x1c | SGMII | WAN |
| eth2 | 3 | 0x12 | QSGMII | LAN |
| eth3 | 4 | 0x13 | QSGMII | LAN |

- 加入社区实现的内核兼容接口，包括 swconfig、ARM64 DMA 缓存维护、桥接查询和通知、路由变更、SFE 接收钩子及连接跟踪兼容字段。兼容钩子随目标内核构建，TCP 窗口检查保持 Linux 默认开启。未引入保存命令行的导出或厂商无线卸载接口。没有复制上游仓库的 WAN 管理端口设置、第三方插件或无线固件。
- 沿用社区板级内存预留、启动时 CPU 工作点及风扇 PWM 适配。FIT 配置名 `config@al02-c4` 与原包一致，内核加载地址采用社区方案 `0x42200000`，避开 32 MiB 的 NSS 保留区。此地址未在用户设备上确认。保留主线睡眠时钟与看门狗配置。
- 本开发目标的设备树关闭 SPI NOR、NAND 和 eMMC，去除参考板闪存分区表，拒绝平台升级，且不生成可持久刷写的 factory 或 sysupgrade 镜像。不要在其他机型上测试，也不要将 initramfs 写进闪存。本机校准和独立路由 AP 测试见[无线板级说明](radio-board.md)。

## 验证与来源

在官方 v25.12.7 提交 `9b2171e9c4934faed2e074f9075c26686b55b505` 上核验板级差异。Linux 6.12.122 应用 OpenWrt 通用和目标补丁后，Kbuild 成功编译 `qcom/ipq9574-sbe1v1k.dtb`。这是静态证据，不能确认设备可以运行。社区参考工程曾记录过启动时网络模块等待问题。

- [OpenWrt 的 source-only 目标配置](https://github.com/openwrt/openwrt/blob/v25.12.7/target/linux/qualcommbe/Makefile)
- [社区板级补丁及内核接口](https://github.com/1451229086/sbe1v1k-wrt-builder/tree/aa9392e39336612c33270247da9a2fef14e5e0fe/25.12-6.12/patches)
- [社区启动排查记录](https://github.com/1451229086/sbe1v1k-wrt-builder/commit/cdd6db9b17)
- [QSDK 12.5 DP 源码](https://github.com/CodeLinaro-mirror/qsdk_oss_lklm_nss-dp/blob/NHSS.QSDK.12.5/nss_dp_main.c)
- [SSDK 设备树解析](https://github.com/CodeLinaro-mirror/qsdk_oss_lklm_qca-ssdk/blob/NHSS.QSDK.12.5/src/init/ssdk_dts.c)
- [PPE 初始化](https://github.com/CodeLinaro-mirror/qsdk_oss_lklm_nss-ppe/blob/NHSS.QSDK.12.5/drv/ppe_drv/ppe_drv.c)
