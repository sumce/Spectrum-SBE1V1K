# SBE1V1K 的 ath12k 与 QSDK PPE-DS 接口

范围为 IPQ9574、Linux 6.12.122、QSDK 12.5，使用同一次构建的 NSS-DP、PPE、VP、PPE-DS 和无线适配层。原 15 个 PPE-DS 导出接口均保留，额外提供 6 个无线接口和 4 个 EDMA 接口。初始化及停机由同一无线实例在可睡眠的进程上下文串行调用。

## 初始化与队列

1. 用 `ppe_ds_wlan_inst_alloc()` 提供 9 个回调并申请私有区。用 `ppe_ds_wlan_priv()` 保存适配器指针。EDMA 与 PPE 的私有区按 `NETDEV_ALIGN` 对齐，柔性数组均置于结构尾部。
2. 注册前调用 `ppe_ds_wlan_set_poll_mode(h, true)` 和 `ppe_ds_wlan_set_buffer_geometry(h, 2048, 1024)`。后者将 EDMA 头部预留设为 0。策略只影响当前实例。
3. `ppe_ds_wlan_inst_register()` 接收 WLAN 持有的两个主环，各有 1024 个 32 字节描述符。DMA 地址范围必须完全落在 4 GiB 以下，且两环不重叠，两个设备必须共享同一 DMA 地址空间。EDMA 自行分配每节点的次级环、RXFILL 和 TXCMPL。将返回的两个初始索引写回 WLAN HAL。接口用描述符计数，HAL 使用 32 位字偏移时每项为 8 个字。
4. `ppe_ds_wlan_inst_start()` 成功后，`ppe_ds_wlan_get_queue()` 取实际队列首号。设备树三个实例的四种环 ID 分别为 1、2、3，各占八个队列，首号为 32、40、48。不要按频段猜测分配顺序。VP 使用 `PPE_VP_TYPE_SW_L2`、`PPE_VP_USER_TYPE_DS`、`PPE_VP_NET_DEV_TYPE_WIFI`。建立 VP 后，先写入并回读 TCL 表项，再切换队列，随后发送 WMI peer 启用请求。请求发送失败会触发停机。

## 数据与停机

- 下行 PPE2TCL 由 EDMA 写入、WLAN 消费。RXFILL 保留一个空位，最多发布 1023 个缓冲区。未消费的项由 `release_tx_desc_single()` 取回低 20 位软件 ID，已交给 WLAN 的缓冲区由 WBM 完成路径处理。供给不足会延时重试，首次供给完全失败时启动会返回错误。
- 上行 REO2PPE 由 WLAN 写入、EDMA 消费。TXCMPL 传回两个 32 位字组成的 64 位 cookie，`release_rx_desc()` 必须按实际归属回收。两条路径不能混用 cookie 格式。
- 每实例软中断高精度定时器与 `ppe_ds_wlan_sync()` 用同一把锁更新四个索引。回调不可睡眠。`ppe_ds_wlan_refill_ready()` 仅查询是否仍有已发布的 RXFILL 缓冲区。
- 停机先让 VP 停止导流，关 WLAN 的 REO 生产端，完成最后一次同步，再调用 `ppe_ds_wlan_inst_stop()`。EDMA 屏蔽中断、同步 NAPI、取消重试、等待 DMA 停止并回收未消费的 RXFILL 项。关闭 WLAN 的 TCL 侧并同步其 IRQ/NAPI 后，只有 `ppe_ds_wlan_is_stopped()` 返回真才可调用 `ppe_ds_wlan_inst_free()` 和释放共享映射。分配后或注册后尚未启动的实例也能安全释放。
- 当 DMA 停机超时或最终游标不可信时，驱动保留映射并锁定 DP 模块，需整机重启。DS 实例存续期间不允许通过 `edma_hang_recover` 重置整个 EDMA。

## 验证边界

交叉编译、MODPOST 和主机侧模拟测试不能确认芯片实际收发。实机需逐节点核对无线双向流量前后 `/sys/kernel/debug/qca-nss-ppe/ppe_ds/ppe_ds_node_stats` 的变化，同时查看 WLAN 的完成、丢包与错误计数。轮询路径的 DS 计数代表环上新提交的描述符数，不能单独证明无线端已成功发送或确认。
