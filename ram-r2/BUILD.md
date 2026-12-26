# RAM 测试镜像 R2 的源码及构建记录

基础为仓库中的 a0d9d969、[OpenWrt v25.12.7](https://github.com/openwrt/openwrt/tree/v25.12.7) 和 Linux 6.12.122。设备树、内核和用户空间分开构建。文件用于在隔离的 Linux 构建目录复核，不能在路由器上执行。需要自行准备上游源码、下载缓存、工具链和独立的编译目录。这里没有提供一键构建环境。

1. 按仓库根目录说明应用 OpenWrt 移植补丁。参考 tools/verify-kernel.sh 准备带 OpenWrt 通用和 qualcommbe 目标补丁的 6.12.122 源码、25.12.7 的 aarch64_cortex-a53 GCC 14.3.0 SDK 环境，包括 PATH、STAGING_DIR 和主机工具。复制 environment.example 为 environment 并设定实际路径。以下工作目录为 ram-r2，先执行 `. ./environment`。
2. 在内核源码应用 src/001-ipq9574-nsscc-ssdk-parent-fallback.patch。将 src/dts 内两份 DTS 与 src/diag-led.dtsi 复制到内核 arch/arm64/boot/dts/qcom 下。它们保留原移植的风扇、散热保护和存储禁用配置。A 的 UNIPHY 由 SSDK 管理，PCS 节点关闭时用共享时钟框架的名称回退查找父时钟。B 用 OpenWrt 原生 PCS 和 PPE 驱动。两个 DTS 都采用上游 SBE1V1K 的 PHY 300 mV 设置和状态灯引脚。
3. src/linux.config 的 @ROOTFS@ 应替换成临时空目录，@OPENWRT@ 替换成已打补丁的 OpenWrt 源码目录，INITRAMFS_ROOT_UID/GID 按构建用户设置。用于内核 .config，运行 olddefconfig、Image、modules、qcom/ipq9574-sbe1v1k.dtb 和 qcom/ipq9574-sbe1v1k-native.dtb。最终链接由 assemble.sh 覆盖 INITRAMFS_SOURCE。需要 mkimage、libdeflate-gzip、dtc、xz 和 Python 3。
4. 为 A 版复制仓库根目录 modules 到 ram-r2/modules，参考根目录 build.sh 和 tools/verify-wireless.sh 以 PPE_DS=1 编译 10 个 QSDK 和 6 个 backports 模块。本次复用了 LAN8 已编译的相同模块，另有 5 个 Linux 模块，最终重新校验符号。B 仅装入原生 pcs-qcom-ipq9574 和 qcom-ppe。
5. 在 src/common 下运行 fetch.sh 准备已校验的同版本 ImageBuilder。安装记录依次为 getindex.sh、preparepkg.sh、install.sh、finalize.sh。需要将相应内核配置放到 build.config，创建 ibcache。已安装清单为 installed.json。对照 src/radio/evidence.md 取得对应射频固件、监管数据库、许可及板级文件，按 files.sha256 核对，放入 src/common/radio/root 对应路径。src/radio/stage.py 用于验证已下载的指定 APK，密钥、索引和原始二进制需另外准备。上游包索引会更新，未承诺逐字节可复现。
6. 在 src/common 执行 `bash overlay.sh "$WORK/initroot"`、`python3 stage-kmods.py "$WORK/initroot"`，随后在 initroot 使用 patch -p1 应用 lan8.patch。回到 ram-r2，执行 `python3 src/roots.py`、`bash assemble.sh a b`。请使用干净的工作目录。a/root、b/root 是两棵互相独立的目标文件树。脚本保留源文件许可。镜像没有任何单机 ART 数据。
7. 在 ram-r2/images 运行 `sha256sum -c SHA256SUMS`。checks 中记录的是文件级核对结果，不能替代真机测试。
