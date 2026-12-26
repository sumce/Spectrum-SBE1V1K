# SBE1V1K 验收清单

本项目只做源码和构建验证。驱动会访问硬件寄存器、队列和 DMA。请先在有独立串口、原厂恢复方式和完整备份的测试机上验证。运行中不要卸载物理端口或虚拟端口驱动。更换构建或遇到异常时通过已验证的恢复方式重新启动。

## 启动与网口

1. 只测试当前设备对应的内存启动方式。按实际 U-Boot 分区与内存图确认 FIT 载入区域、解压地址、保留区和可用内存。不得把内核解压地址直接当作 TFTP 缓冲区。没有任意一项信息时请停在源码构建阶段。不要使用 sysupgrade、mtd、dd 或 U-Boot 的写闪存指令。
2. 先隔离外网，接串口核对 RAM 容量、风扇、温度、看门狗、MDIO 和时钟。核对设备树型号及四个 PHY。此开发目标没有完整的闪存布局、校准和 Wi-Fi 网络配置。
3. 新内核包未设置自动加载，避免启机就接管未验证的硬件。使用与当前内核一起构建的模块。确保 ECM 未提前加载。OpenWrt 的 modprobe 包装器会忽略附加参数，下文用 kmodloader 指定模式。先检查 /proc/modules，确保没有原生 qcom_ppe 和 pcs_qcom_ipq9574。在每个阶段检查 dmesg，异常时不要继续。以下为隔离测试设备的参考操作，未实机执行。

```sh
cat /tmp/sysinfo/board_name
cat /proc/modules
dmesg | grep -Ei 'mdio|qca80|rtl826|uniphy|nss|ppe|edma|fault'
modprobe qca-ssdk
modprobe qca-nss-ppe
modprobe qca-nss-ppe-rule
modprobe qca-nss-dp
ip -br link
cat /proc/interrupts | grep -Ei 'edma|ppe'
```

对照实机逐一插拔网线，核对 eth0、eth2、eth3 预期为 LAN，eth1 预期为 WAN。驱动仅在本板按交换机端口 ID 固定命名。不能从设备名称推断机壳标注，也不要假定 MAC 与原厂一致。确认基础网络可用并确认 LAN 与 WAN 隔离、转发策略、防火墙正常。必要时在有线设备就绪后用串口重启网络服务。检查常规 CPU 转发的基准值。

## 有线硬件卸载

用两个独立有线终端跨两个子网传输。测试路由与 NAT 时请勿仅用同桥的两个 LAN 端口。让路由器转发流量，避免在路由器本机运行测速端点。避免与 nftables flow offload、其他加速插件、SQM 或特殊策略路由同时测试。测试前核对策略是否允许被加速流量脱离常规逐包处理。

```sh
modprobe qca-nss-ppe-vp
modprobe qca-nss-ppe-vlan
modprobe qca-nss-ppe-bridge-mgr
modprobe qca-nss-sfe
modprobe qca-nss-ppe-ds
d=$(mktemp -d /tmp/sbe-ecm.XXXXXX) || exit 1
printf '%s\n' 'ecm front_end_selection=3' > "$d/ecm"
/sbin/kmodloader "$d/"
cat /proc/sys/ppe/ppe_drv/if_bm_to_offload
cat /sys/kernel/debug/ecm/ecm_ppe_ipv4/accelerated_count
cat /sys/kernel/debug/ecm/ecm_ppe_ipv6/accelerated_count
ls /sys/kernel/debug/qca-nss-ppe/stats/
```

上述命令要求 debugfs 可见，参数 3 对应该源码枚举的 PPE 模式，便于排除仅命中 SFE 的情况。SFE 仍是 ECM 的模块依赖。参数 5 为 PPE 与 SFE 混合模式，默认自动选择在 qcom,ipq9574 上走混合模式。更换模式先重启隔离测试环境。

- 连接建立前、双向传输中、连接结束后分别记录同一组值。`accelerated_count` 是当前加速连接数，可能随连接关闭而下降。还需核对 PPE 对应流表和数据包、字节计数，以及 CPU、丢包、延迟和温度。仅有流量、吞吐提升或 SFE 数值增长，均不足以证明有线硬件命中。
- 分别复测 IPv4 TCP/UDP、IPv6 转发、VLAN 和桥接。再测试 MAC 地址变化、断线重连、停用接口、规则变化与断开已有连接，检查旧加速流是否及时失效。计数异常、流量越界、温度异常或驱动报错时停止测试。
- 禁止将无隔离验证的设备接入生产网络。PPPoE、隧道、IPsec/EIP、厂商 QoS 与无线直连均不在当前有线验证范围。

## 无线直连 A/B 测试

**仅测试独立路由、单链路、无四地址的 AP。** AP 接口不能加入 `br-lan`。当前版本在终端授权时跳过已入桥的接口。运行中不要改变网桥、VLAN 或 WDS 拓扑。先在隔离环境验证有线和普通无线。测试机应有串口、原系统恢复方式和本机原厂校准备份。

1. 按[无线板级说明](radio-board.md)在 RAM 中准备本机三份校准数据。确认有线端口和 PPE、VP、DS、ECM 模块已按上文加载，确认没有 nftables flow offload 和其他加速程序。第一次仅加载 `ath12k ppe_ds=0`。验证三路 PCI/QMI、正常收发、温度和掉线重连。即便参数为 0，编入直连的 ath12k 仍需加载提供符号的 QSDK 模块。
2. 先只开一个 AP。举例，可在有线测试口配置 192.0.2.1/24，直接在独立无线接口配置 198.51.100.1/24。两台终端各接一侧并以各自接口地址为网关。明确放行这两个隔离网段之间的测试流量，保留管理面隔离。用相同频段、信道、带宽、安全设置、MTU 1500 和终端位置作为对照。选择符合所在地监管要求的频段及功率。
3. 从内存环境重新启动，重新执行校准和模块加载步骤，仅将模块参数改为 `ppe_ds=1`。用 `cat /sys/module/ath12k/parameters/ppe_ds` 核对参数。查看 `dmesg` 中的注册结果及实际无线固件版本。WMI/HTT 命令按 WLAN.WBE.1.6 参考接口移植。命令成功提交给固件无法证明固件已接受其语义。若出现 firmware crash、DMA/IOMMU 错误、队列停滞或 QMI 异常，立即停止测试并重新内存启动。
4. 验证单个普通终端授权后出现 `started:1 stopped:0 faulted:0 peers:1` 和对应 AP 的 `vp`。将 [sample-ds.sh](../tools/sample-ds.sh) 临时放在路由器的 /tmp 下。先在空闲时运行一次，再在同一条持续的测试流中采样。脚本只读调试节点，输出每个无线设备和每个 DS 实例的计数差值。节点编号不能直接当作频段。

```sh
# 路由器
cat /sys/kernel/debug/ath12k/*/direct_switch
cat /sys/kernel/debug/qca-nss-ppe/ppe_ds/ppe_ds_node_stats
sh /tmp/sample-ds.sh 10
```

```sh
# 有线终端 192.0.2.2
iperf3 -s
```

```sh
# 无线终端 198.51.100.2，分两次运行，每次在路由器另开串口采样
iperf3 -c 192.0.2.2 -P 4 -t 40
iperf3 -c 192.0.2.2 -P 4 -t 40 -R
```

| 测试 | 应观察的现象 |
| --- | --- |
| 终端 → 有线 | 单一活动节点在流量期间有增量，`rx_recycled` 持续增加，接收端确认收到有效数据 |
| 有线 → 终端 | `tx_complete` 和 `tx_acked` 持续增加，终端确认收到有效数据 |
| 两个方向 | 同时核对 ECM PPE 活跃流、PPE 对应流表和包数，比较 `ppe_ds=0` 时的吞吐、CPU、延迟和丢包；TCP 确认包会产生反向流量 |
| 退出及重连 | 退出后 peer 数归零、旧流失效。重连后建立新流，检查是否持续收发、是否有异常计数或泄漏 |

`bad_cookie`、`faulted`、意外的 `stopped`、持续增长的 `tx_exception` 或大量 `tx_dropped` 均应排查。脚本正常退出仅表示成功采样。若没有 VP、队列或相应方向的增量，不能宣称已命中无线硬件卸载。逐路通过后才能考虑多路并发。

### 停机和恢复

不要在线卸载 DMA 驱动。遇到停机超时，代码会尽量保留可能仍由硬件持有的内存，需整机重启。回退时重新内存启动并使用默认的 `ppe_ds=0`。独立的调试写入命令 `preflight` 会消耗该实例的唯一启动周期，正常 A/B 测试不使用它。原 QWRT 系统只使用 [qwrt-check-ds.sh](../tools/qwrt-check-ds.sh) 读取其原有节点。
