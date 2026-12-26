# SBE1V1K 原生 PPE Direct Switch 无线模块

本目录用于 Linux 6.18.66（arm64）及 LS3434/openwrt-sbe1v1k 的提交 `4b658848a2aaf8935b8db693f96912b39777da3b`。它依赖该提交的整套内核补丁、配置和原生 qcom-ppe，不能混用 OpenWrt 25.12.7、官方 SNAPSHOT 6.18.68 或 QSDK 的模块。LS3434 的 0539 补丁修改了内核 nf_flow_key 和 PPPoE 匹配逻辑，0542、0544、0545、0559 给原生 PPE 添加了专用接口。

## 构建

在一个干净的工作目录中放入本目录的 shell 脚本、wifi.config 和 verify.py。默认读取上级目录的 env，可用 R3_ENV 指向另一份等效的环境脚本。该脚本必须设置 OW（LS3434 源码根）、K（已按同版本构建的 Linux 源码目录）、ARCH、CROSS_COMPILE、STAGING_DIR 和 PATH。使用与内核一致的交叉工具链。每次调用 make 最多并发两项。

```sh
./fetch.sh > fetch.log 2>&1
./prepare.sh > prepare.log 2>&1
./build.sh config > config.log 2>&1
./finish.sh > final.log 2>&1
```

fetch.sh 下载 OpenWrt backports-7.2.tar.zst，并校验 SHA256。prepare.sh 采用 LS3434 的 package/kernel/mac80211 补丁顺序和 GNU patch 的默认上下文容差，输出 patches.sha256。可在原 LS3434 的 package/kernel/mac80211 目录运行 sha256sum -c 加上该清单的绝对路径，确认每份补丁。编译时启用了 ath12k、Wi-Fi 7 变体、PPE DS、debugfs 和 mac80211 mesh。

若内核只完成了 modules_prepare，可先执行 `./build.sh trial >trial.log 2>&1` 代替配置步骤。它打开 KBUILD_MODPOST_WARN，产物只供编译检查。等内核及 qcom-ppe 都完成构建后，必须再执行 finish.sh。该脚本强制重新运行严格的 MODPOST，逐个核查所有强引用和依赖、PCI ID、DS 符号来源和版本信息，最后才将七个模块复制到 out。请只取 out 的模块，保留独立内核提供的 mhi、qrtr、qrtr-mhi、qcom-ppe 和 pcs-qcom-ipq9574 等依赖。

启用 AHB 后 backports 的 Kconfig 会提示 QCOM_MDT_LOADER 依赖警告。LS3434 没有构建第二套 mdt_loader，实际使用本次内核内建的 CONFIG_QCOM_MDT_LOADER=y，最终以严格 MODPOST 结果为准。SBE1V1K 的三个 QCN9274 设备使用 PCIe。

## 板上核验

以下命令只读取运行状态。需要先由内核完成原生 PPE 初始化，随后由 ath12k_wifi7 注册 DS 环。固件、板级 BDF 和每台机器自己的 ART 校准数据均为单独依赖。

```sh
cat /sys/module/ath12k_wifi7/parameters/ppe_ds_band
cat /sys/kernel/debug/ppe/direct_switch
cat /sys/kernel/debug/ath12k/*/direct_switch
```

在支持的单链路终端完成关联、授权并产生双向流量后，对比两次计数。关注无线端 started、peers、tx_complete、rx_recycled 与 PPE 端 running、down_desc、up_desc。faulted、bad_cookie 或持续累积的 refill_fail 需要排查。只看到 rings registered 无法证明有实际转发。

ppe_ds_band 默认选择 2.4、5、6 GHz。参数支持 0、all 或用逗号隔开的 2、5、6，改变后在后续终端授权时生效。多链路 AP 上的单链路终端可以参与；真正的多链路终端和四地址 WDS 终端仍走 CPU 路径。此处只做构建与静态检查，未加载驱动，未验证实机无线和加速效果。
