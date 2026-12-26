// SPDX-License-Identifier: BSD-3-Clause-Clear
/*
 * Copyright (c) Qualcomm Technologies, Inc. and/or its subsidiaries.
 * Copyright (c) 2026 JiaY-shi <shi05275@163.com>
 *
 * Native Direct Switch client. The descriptor ABI and index protocol follow
 * QSDK PPE-DS. Packet storage remains DMA mapped across the two devices;
 * normal completions recycle buffers without passing payloads to mac80211.
 */
#include <linux/module.h>
#include <linux/delay.h>
#include <linux/debugfs.h>
#include <linux/seq_file.h>
#include <linux/uaccess.h>
#include "qsdk_ds.h"
#include <linux/of.h>
#include <linux/pci.h>
#include <linux/qca_ecm_events.h>

#include "core.h"
#include "debug.h"
#include "dp_rx.h"
#include "dp_tx.h"
#include "hif.h"
#include "hal.h"
#include "hal_desc.h"
#include "hal_tx.h"
#include "hal_rx.h"
#include "ppe_ds.h"

#define ATH12K_DS_RING_ENTRIES 1024
#define ATH12K_DS_BUFFER_COUNT 2048
#define ATH12K_DS_BUFFER_SIZE 2048
#define ATH12K_DS_VP_COUNT 8
#define ATH12K_DS_VP_TABLE 0x00a44194

/* Registration rejects unsupported PPE/DMA topologies before activation. */
static bool ppe_ds;
module_param(ppe_ds, bool, 0444);
MODULE_PARM_DESC(ppe_ds, "Enable QSDK PPE Direct Switch (experimental)");

struct ath12k_ds_buffer {
	struct list_head list;
	struct ath12k_tx_desc_info *desc;
	dma_addr_t paddr;
	bool in_use;
};

struct ath12k_ds_vp {
	struct ath12k_vif *vif;
	struct net_device *dev;
	int port, bank;
	bool closing, drained;
};

struct ath12k_ds_peer {
	struct list_head list;
	struct ath12k *ar;
	struct ath12k_vif *vif;
	u32 vdev;
	u8 addr[ETH_ALEN];
	u8 mld_addr[ETH_ALEN];
	struct net_device *dev;
};

struct ath12k_ds {
	struct ath12k_dp *dp;
	struct qcom_ppe_ds *handle;
	struct dp_srng tcl, reo, complete;
	struct ath12k_ds_buffer *buffers;
	/* Serialize refill and WLAN TX completion access to the buffer pool. */
	spinlock_t tx_lock;
	/* Protect pending RX buffers returned by PPE completion batches. */
	spinlock_t rx_lock;
	struct list_head free_buffers;
	/* Serialize peer/VP control, shutdown and fault handling. */
	struct mutex control_lock;
	struct list_head peers;
	/* Completion-side exception lookup cannot take the control mutex. */
	spinlock_t peer_lock;
	struct ath12k_ds_vp vps[ATH12K_DS_VP_COUNT];
	struct work_struct fault_work;
	struct dentry *debugfs;
	struct list_head pending_rx[ATH12K_MAX_DEVICES];
	/* Last validated allocation, protected by rx_lock. Cache indices only;
	 * every lookup still checks the group's current descriptor storage.
	 */
	u16 rx_cookie_page;
	u8 rx_cookie_device;
	u32 buffer_count;
	u32 reo_map[ATH12K_MAX_DEVICES];
	unsigned long reo_mapped;
	bool tcl_ready, reo_ready, complete_ready;
	bool stopped, faulted, started, preflight;
	unsigned long fault_flags;
	atomic64_t tx_completed, rx_recycled, bad_cookie, tx_exception;
	atomic64_t tx_acked, tx_dropped;
};

static struct ath12k_dp *ath12k_ds_member(struct ath12k_hw_group *ag, unsigned int i)
{
	if (i >= ATH12K_MAX_DEVICES || !ag->ab[i])
		return NULL;
	return &ag->ab[i]->dp;
}

static void ath12k_ds_fault(struct ath12k_ds *ds)
{
	WRITE_ONCE(ds->faulted, true);
	/* RX service may still run while a failed stop quarantines the rings.
	 * Notify once per registration, including when fault_work is running;
	 * otherwise those calls can continuously requeue the same teardown.
	 */
	if (!test_and_set_bit(0, &ds->fault_flags))
		queue_work(ds->dp->ab->workqueue_aux, &ds->fault_work);
}

static void ath12k_ds_fault_work(struct work_struct *work)
{
	struct ath12k_ds *ds = container_of(work, struct ath12k_ds, fault_work);

	ath12k_warn(ds->dp->ab, "Direct Switch fault; stop DMA and restore CPU delivery\n");
	if (ath12k_wifi7_ds_stop(ds->dp)) {
		struct ath12k_hw_group *ag = ds->dp->ab->ag;
		int i;

		set_bit(ATH12K_GROUP_FLAG_DS_QUARANTINED, &ag->flags);
		for (i = 0; i < ATH12K_MAX_DEVICES; i++)
			if (ag->ab[i])
				ag->ab[i]->dp.ds_quarantined = true;
	}
}

static struct hal_srng *ath12k_ds_srng(struct ath12k_ds *ds,
				     struct dp_srng *ring)
{
	return &ds->dp->ab->hal.srng_list[ring->ring_id];
}

static int ath12k_ds_start_indices(void *priv, u16 tcl, u16 reo)
{
	struct ath12k_ds *ds = priv;

	ath12k_wifi7_hal_ds_set_indices(ds->dp->ab,
				       ath12k_ds_srng(ds, &ds->tcl), tcl);
	ath12k_wifi7_hal_ds_set_indices(ds->dp->ab,
				       ath12k_ds_srng(ds, &ds->reo), reo);
	return 0;
}

static u16 ath12k_ds_read_index(struct hal_srng *srng, const volatile u32 *addr)
{
	u32 words = READ_ONCE(*addr);

	if (words >= srng->ring_size || words % srng->entry_size)
		return U16_MAX;
	return words / srng->entry_size;
}

static u16 ath12k_ds_tcl_cons(void *priv)
{
	struct ath12k_ds *ds = priv;
	struct hal_srng *srng = ath12k_ds_srng(ds, &ds->tcl);

	return ath12k_ds_read_index(srng, srng->u.src_ring.tp_addr);
}

static u16 ath12k_ds_reo_prod(void *priv)
{
	struct ath12k_ds *ds = priv;
	struct hal_srng *srng = ath12k_ds_srng(ds, &ds->reo);

	return ath12k_ds_read_index(srng, srng->u.dst_ring.hp_addr);
}

static void ath12k_ds_tcl_prod(void *priv, u16 index)
{
	struct ath12k_ds *ds = priv;
	struct hal_srng *srng = ath12k_ds_srng(ds, &ds->tcl);
	unsigned long flags;

	spin_lock_irqsave(&srng->lock, flags);
	srng->u.src_ring.hp = index * srng->entry_size;
	ath12k_hal_srng_access_end(ds->dp->ab, srng);
	spin_unlock_irqrestore(&srng->lock, flags);
}

static void ath12k_ds_reo_cons(void *priv, u16 index)
{
	struct ath12k_ds *ds = priv;
	struct hal_srng *srng = ath12k_ds_srng(ds, &ds->reo);
	unsigned long flags;

	spin_lock_irqsave(&srng->lock, flags);
	srng->u.dst_ring.tp = index * srng->entry_size;
	ath12k_hal_srng_access_end(ds->dp->ab, srng);
	spin_unlock_irqrestore(&srng->lock, flags);
}

static unsigned int ath12k_ds_refill(void *priv,
				    struct qcom_ppe_ds_buffer *out,
				    unsigned int count, unsigned int size)
{
	struct ath12k_ds *ds = priv;
	struct ath12k_ds_buffer *buffer;
	unsigned long flags;
	unsigned int done = 0;

	if (size != ATH12K_DS_BUFFER_SIZE || READ_ONCE(ds->faulted))
		return 0;
	spin_lock_irqsave(&ds->tx_lock, flags);
	while (done < count && !list_empty(&ds->free_buffers)) {
		buffer = list_first_entry(&ds->free_buffers,
					  struct ath12k_ds_buffer, list);
		list_del_init(&buffer->list);
		buffer->in_use = true;
		out[done].addr = buffer->paddr;
		out[done].cookie = buffer->desc->desc_id;
		done++;
	}
	spin_unlock_irqrestore(&ds->tx_lock, flags);
	return done;
}

/* PPE returns converted WLAN RX descriptor pointers. Resolve them against
 * the group's live descriptor allocations before any pointer dereference.
 */
static struct ath12k_rx_desc_info *
ath12k_ds_rx_cookie(struct ath12k_ds *ds, u64 cookie, struct ath12k_dp **owner)
{
	struct ath12k_hw_group *group = ds->dp->ab->ag;
	struct ath12k_dp *dp;
	unsigned long addr, base;
	size_t size = sizeof(struct ath12k_rx_desc_info) * ATH12K_MAX_SPT_ENTRIES;
	int i, page;

	lockdep_assert_held(&ds->rx_lock);
	if (cookie != (unsigned long)cookie)
		return NULL;
	addr = cookie;
	/* Completion batches commonly return adjacent descriptors. Try their
	 * last allocation first without trusting or dereferencing the cookie.
	 */
	dp = ath12k_ds_member(group, ds->rx_cookie_device);
	if (dp == ds->dp && dp->rxbaddr && dp->ds_rx_bidir &&
	    ds->rx_cookie_page < ATH12K_NUM_RX_SPT_PAGES(dp->ab)) {
		base = (unsigned long)dp->rxbaddr[ds->rx_cookie_page];
		if (base && addr >= base && addr - base < size &&
		    !((addr - base) % sizeof(struct ath12k_rx_desc_info))) {
			*owner = dp;
			return (struct ath12k_rx_desc_info *)addr;
		}
	}
	for (i = 0; i < ATH12K_MAX_DEVICES; i++) {
		dp = ath12k_ds_member(group, i);
		if (dp != ds->dp || !dp->rxbaddr || !dp->ds_rx_bidir)
			continue;
		for (page = 0; page < ATH12K_NUM_RX_SPT_PAGES(dp->ab); page++) {
			base = (unsigned long)dp->rxbaddr[page];
			if (!base || addr < base || addr - base >= size ||
			    (addr - base) % sizeof(struct ath12k_rx_desc_info))
				continue;
			*owner = dp;
			ds->rx_cookie_device = i;
			ds->rx_cookie_page = page;
			return (struct ath12k_rx_desc_info *)addr;
		}
	}
	return NULL;
}

static void ath12k_ds_flush_rx(struct ath12k_ds *ds)
{
	struct ath12k_rx_desc_info *rx;
	struct ath12k_buffer_addr *entry;
	struct ath12k_dp *dp;
	struct hal_srng *srng;
	unsigned long flags;
	unsigned int recycled = 0;
	int i;

	spin_lock_irqsave(&ds->rx_lock, flags);
	for (i = 0; i < ATH12K_MAX_DEVICES; i++) {
		if (list_empty(&ds->pending_rx[i]))
			continue;
		dp = ath12k_ds_member(ds->dp->ab->ag, i);
		if (!dp)
			continue;
		srng = &dp->ab->hal.srng_list[dp->rx_refill_buf_ring.refill_buf_ring.ring_id];
		spin_lock(&srng->lock);
		ath12k_hal_srng_access_begin(dp->ab, srng);
		while (!list_empty(&ds->pending_rx[i])) {
			entry = ath12k_hal_srng_src_get_next_entry(dp->ab, srng);
			if (!entry)
				break;
			rx = list_first_entry(&ds->pending_rx[i],
					     struct ath12k_rx_desc_info, list);
			list_del_init(&rx->list);
			rx->ds_pending = false;
			ath12k_hal_rx_buf_addr_info_set(entry,
						       ATH12K_SKB_RXCB(rx->skb)->paddr,
						       rx->cookie, dp->ab->hw_params->hal_params->rx_buf_rbm);
			recycled++;
		}
		ath12k_hal_srng_access_end(dp->ab, srng);
		spin_unlock(&srng->lock);
	}
	spin_unlock_irqrestore(&ds->rx_lock, flags);
	if (recycled)
		atomic64_add(recycled, &ds->rx_recycled);
}

static void ath12k_ds_release(void *priv, const u64 *cookies, unsigned int count)
{
	struct ath12k_ds *ds = priv;
	struct ath12k_rx_desc_info *rx;
	struct ath12k_dp *owner;
	unsigned long flags;
	unsigned int i;

	spin_lock_irqsave(&ds->rx_lock, flags);
	for (i = 0; i < count; i++) {
		rx = ath12k_ds_rx_cookie(ds, cookies[i], &owner);
		if (!rx || owner != ds->dp || owner->ab->device_id >= ATH12K_MAX_DEVICES ||
		    rx->magic != ATH12K_DP_RX_DESC_MAGIC ||
		    !rx->in_use || !rx->skb || rx->ds_pending ||
		    rx->device_id != owner->ab->device_id ||
		    !ATH12K_SKB_RXCB(rx->skb)->dma_bidir) {
			atomic64_inc(&ds->bad_cookie);
			WRITE_ONCE(ds->faulted, true);
			continue;
		}
		rx->ds_pending = true;
		list_add_tail(&rx->list, &ds->pending_rx[owner->ab->device_id]);
	}
	spin_unlock_irqrestore(&ds->rx_lock, flags);
	ath12k_ds_flush_rx(ds);
	if (READ_ONCE(ds->faulted))
		ath12k_ds_fault(ds);
}

/* EDMA returns unused fill buffers here, separately from WBM completions. */
static void ath12k_ds_release_tx(void *priv, u32 cookie)
{
	struct ath12k_ds *ds = priv;
	struct ath12k_tx_desc_info *desc;
	struct ath12k_ds_buffer *buf;
	unsigned long flags;

	desc = ath12k_dp_get_tx_desc(ds->dp->ab, cookie);
	spin_lock_irqsave(&ds->tx_lock, flags);
	if (!desc || desc->desc_id != cookie || !desc->ds_index ||
	    desc->ds_index > ds->buffer_count)
		goto invalid;
	buf = &ds->buffers[desc->ds_index - 1];
	if (buf->desc != desc || !buf->in_use)
		goto invalid;
	buf->in_use = false;
	list_add_tail(&buf->list, &ds->free_buffers);
	spin_unlock_irqrestore(&ds->tx_lock, flags);
	return;
invalid:
	spin_unlock_irqrestore(&ds->tx_lock, flags);
	atomic64_inc(&ds->bad_cookie);
	ath12k_ds_fault(ds);
}

static void ath12k_ds_transport_fault(void *priv)
{
	ath12k_ds_fault(priv);
}

static const struct qcom_ppe_ds_ops ath12k_ds_ops = {
	.set_start_indices = ath12k_ds_start_indices,
	.get_tcl_cons = ath12k_ds_tcl_cons,
	.set_tcl_prod = ath12k_ds_tcl_prod,
	.get_reo_prod = ath12k_ds_reo_prod,
	.set_reo_cons = ath12k_ds_reo_cons,
	.refill = ath12k_ds_refill,
	.release = ath12k_ds_release,
	.release_tx = ath12k_ds_release_tx,
	.fault = ath12k_ds_transport_fault,
};

static int ath12k_ds_stats_show(struct seq_file *seq, void *unused)
{
	struct ath12k_ds *ds = seq->private;
	struct ath12k_ds_peer *peer;
	int i, peers = 0;

	mutex_lock(&ds->control_lock);
	list_for_each_entry(peer, &ds->peers, list)
		peers++;
	seq_printf(seq, "started:%u stopped:%u faulted:%u peers:%d\n",
		   ds->started, READ_ONCE(ds->stopped), READ_ONCE(ds->faulted), peers);
	seq_printf(seq, "tx_complete:%lld rx_recycled:%lld bad_cookie:%lld tx_exception:%lld\n",
		   atomic64_read(&ds->tx_completed), atomic64_read(&ds->rx_recycled),
		   atomic64_read(&ds->bad_cookie), atomic64_read(&ds->tx_exception));
	seq_printf(seq, "tx_acked:%lld tx_dropped:%lld\n",
		   atomic64_read(&ds->tx_acked), atomic64_read(&ds->tx_dropped));
	for (i = 0; i < ATH12K_DS_VP_COUNT; i++)
		if (ds->vps[i].dev)
			seq_printf(seq, "vp:%d device:%s port:%d bank:%d closing:%u\n",
				   i, ds->vps[i].dev->name, ds->vps[i].port,
				   ds->vps[i].bank, ds->vps[i].closing);
	mutex_unlock(&ds->control_lock);
	return 0;
}
static int ath12k_ds_start(struct ath12k_ds *ds);

static int ath12k_ds_stats_open(struct inode *inode, struct file *file)
{
	return single_open(file, ath12k_ds_stats_show, inode->i_private);
}

/* An idle-only preflight checks ring activation and quiescence without a
 * station or installed VP. It consumes this handle's single start lifetime.
 * Cold boot before a subsequent client test.
 */
static ssize_t ath12k_ds_preflight(struct file *file, const char __user *buf,
				  size_t count, loff_t *pos)
{
	struct ath12k_ds *ds = ((struct seq_file *)file->private_data)->private;
	char command[16];
	int ret, stopped;

	if (!count || count >= sizeof(command))
		return -EINVAL;
	if (copy_from_user(command, buf, count))
		return -EFAULT;
	command[count] = '\0';
	if (!sysfs_streq(command, "preflight"))
		return -EINVAL;
	mutex_lock(&ds->control_lock);
	if (!list_empty(&ds->peers) || ds->started || ds->faulted ||
	    ds->stopped || ds->preflight) {
		mutex_unlock(&ds->control_lock);
		return -EBUSY;
	}
	ds->preflight = true;
	ret = ath12k_ds_start(ds);
	mutex_unlock(&ds->control_lock);
	if (ret)
		return ret;
	msleep(100);
	stopped = ath12k_wifi7_ds_stop(ds->dp);
	if (stopped)
		return stopped;
	return READ_ONCE(ds->faulted) ? -EIO : count;
}

static const struct file_operations ath12k_ds_stats_fops __maybe_unused = {
	.owner = THIS_MODULE,
	.open = ath12k_ds_stats_open,
	.read = seq_read,
	.write = ath12k_ds_preflight,
	.llseek = seq_lseek,
	.release = single_release,
};

static void ath12k_ds_free_buffers(struct ath12k_ds *ds)
{
	struct ath12k_ds_buffer *buffer;
	struct ath12k_tx_desc_info *desc;
	unsigned int i;

	for (i = 0; i < ds->buffer_count; i++) {
		buffer = &ds->buffers[i];
		desc = buffer->desc;
		dma_unmap_single(ds->dp->ab->dev, buffer->paddr,
				 ATH12K_DS_BUFFER_SIZE, DMA_BIDIRECTIONAL);
		dev_kfree_skb(desc->skb);
		desc->skb = NULL;
		desc->ds_index = 0;
		ath12k_dp_tx_release_txbuf(ds->dp, desc, desc->pool_id);
	}
	kfree(ds->buffers);
}

static int ath12k_ds_alloc_buffers(struct ath12k_ds *ds)
{
	struct ath12k_tx_desc_info *desc;
	struct ath12k_ds_buffer *buffer;
	struct sk_buff *skb;
	dma_addr_t paddr;
	unsigned int i;

	ds->buffers = kcalloc(ATH12K_DS_BUFFER_COUNT, sizeof(*ds->buffers), GFP_KERNEL);
	if (!ds->buffers)
		return -ENOMEM;
	for (i = 0; i < ATH12K_DS_BUFFER_COUNT; i++) {
		skb = alloc_skb(ATH12K_DS_BUFFER_SIZE + DP_RX_BUFFER_ALIGN_SIZE, GFP_KERNEL);
		if (!skb)
			return -ENOMEM;
		skb_reserve(skb, PTR_ALIGN(skb->data, DP_RX_BUFFER_ALIGN_SIZE) - skb->data);
		memset(skb->cb, 0, sizeof(skb->cb));
		paddr = dma_map_single(ds->dp->ab->dev, skb->data,
				       ATH12K_DS_BUFFER_SIZE, DMA_BIDIRECTIONAL);
		if (dma_mapping_error(ds->dp->ab->dev, paddr)) {
			dev_kfree_skb(skb);
			return -EIO;
		}
		if (!paddr || paddr > U32_MAX - ATH12K_DS_BUFFER_SIZE + 1)
			goto fail_mapping;
		desc = ath12k_dp_tx_assign_buffer(ds->dp, i % ATH12K_HW_MAX_QUEUES);
		if (!desc)
			goto fail_mapping;
		desc->skb = skb;
		desc->ds_index = i + 1;
		buffer = &ds->buffers[i];
		buffer->desc = desc;
		buffer->paddr = paddr;
		list_add_tail(&buffer->list, &ds->free_buffers);
		ds->buffer_count++;
	}
	return 0;

fail_mapping:
	dma_unmap_single(ds->dp->ab->dev, paddr, ATH12K_DS_BUFFER_SIZE, DMA_BIDIRECTIONAL);
	dev_kfree_skb(skb);
	return -ENOSPC;
}

/* FW reinject completions describe an Ethernet frame in the mapped buffer.
 * Copy exceptional packets only: the reusable DMA storage must never become
 * an skb owned by mac80211. Resolve its destination against authorized peers.
 */
static void ath12k_ds_reinject(struct ath12k_ds *ds,
			       struct ath12k_ds_buffer *buffer,
			       const struct htt_tx_wbm_completion *status,
			       struct sk_buff_head *queue)
{
	struct ath12k_ds_peer *peer;
	struct net_device *dev = NULL;
	struct sk_buff *skb;
	u16 len = le32_get_bits(status->info2, GENMASK(31, 16));
	u8 tid = le32_get_bits(status->info3, GENMASK(4, 0));
	unsigned long flags;
	bool ambiguous = false;
	const u8 *data = buffer->desc->skb->data;

	if (len < ETH_HLEN || len > ATH12K_DS_BUFFER_SIZE || tid > 15)
		goto fault;
	dma_sync_single_for_cpu(ds->dp->ab->dev, buffer->paddr,
				ATH12K_DS_BUFFER_SIZE, DMA_BIDIRECTIONAL);
	spin_lock_irqsave(&ds->peer_lock, flags);
	list_for_each_entry(peer, &ds->peers, list) {
		if (!ether_addr_equal(data, peer->addr) &&
		    !ether_addr_equal(data, peer->mld_addr))
			continue;
		if (dev && dev != peer->dev) {
			ambiguous = true;
			break;
		}
		dev = peer->dev;
	}
	if (dev && !ambiguous)
		dev_hold(dev);
	spin_unlock_irqrestore(&ds->peer_lock, flags);
	if (!dev || ambiguous)
		goto sync_fault;
	skb = dev_alloc_skb(len);
	if (skb) {
		skb_put_data(skb, data, len);
		skb->dev = dev;
		skb->protocol = ((struct ethhdr *)skb->data)->h_proto;
		skb_reset_mac_header(skb);
		skb->priority = tid & 7;
		__skb_queue_tail(queue, skb);
	} else {
		dev_put(dev);
	}
	dma_sync_single_for_device(ds->dp->ab->dev, buffer->paddr,
				   ATH12K_DS_BUFFER_SIZE, DMA_BIDIRECTIONAL);
	return;

sync_fault:
	dma_sync_single_for_device(ds->dp->ab->dev, buffer->paddr,
				   ATH12K_DS_BUFFER_SIZE, DMA_BIDIRECTIONAL);
fault:
	WRITE_ONCE(ds->faulted, true);
}

int ath12k_wifi7_ds_service(struct ath12k_dp *dp, int budget)
{
	struct ath12k_ds *ds = READ_ONCE(dp->ds);
	struct hal_wbm_completion_ring_tx *status;
	struct ath12k_tx_desc_info *desc;
	struct ath12k_ds_buffer *buffer;
	struct hal_srng *srng;
	struct sk_buff_head reinject;
	struct sk_buff *skb;
	struct net_device *dev;
	unsigned long flags;
	u32 cookie, info;
	unsigned int completed = 0, acked = 0, dropped = 0;
	int done = 0;
	int quota;

	if (!ds || !ds->complete_ready || READ_ONCE(ds->stopped) || budget <= 0)
		return 0;
	/* QSDK charges four lightweight PPE completions per NAPI budget unit.
	 * Bound each batch and round its cost up so a full batch requests
	 * another poll instead of completing NAPI with work on the ring.
	 */
	quota = (budget << 2) - 1;
	__skb_queue_head_init(&reinject);
	srng = ath12k_ds_srng(ds, &ds->complete);
	spin_lock_irqsave(&srng->lock, flags);
	ath12k_hal_srng_access_begin(dp->ab, srng);
	/* The ring lock already excludes IRQs. Recycle one completion batch
	 * under the buffer-pool lock instead of locking and counting each
	 * packet separately; publish the counters once after the batch.
	 */
	spin_lock(&ds->tx_lock);
	while (done < quota) {
		status = ath12k_hal_srng_dst_get_next_entry(dp->ab, srng);
		if (!status)
			break;
		done++;
		info = le32_to_cpu(status->info0);
		/* Ring 6 uses software conversion. Never trust a hardware VA. */
		if (info & (HAL_WBM_COMPL_TX_INFO0_CC_DONE |
			    HAL_WBM_COMPL_TX_INFO0_WBM_INTERNAL_ERROR))
			goto bad_cookie;
		cookie = le32_get_bits(status->buf_va_hi, BUFFER_ADDR_INFO1_SW_COOKIE);
		desc = ath12k_dp_get_tx_desc(dp->ab, cookie);
		if (!desc || desc->desc_id != cookie || !desc->ds_index || desc->ds_index > ds->buffer_count)
			goto bad_cookie;
		buffer = &ds->buffers[desc->ds_index - 1];
		if (buffer->desc != desc || !buffer->in_use) {
			goto bad_cookie;
		}
		if (FIELD_GET(HAL_WBM_COMPL_TX_INFO0_REL_SRC_MODULE, info) !=
		    HAL_WBM_REL_SRC_MODULE_TQM) {
			struct htt_tx_wbm_completion *htt = (void *)status;
			u32 fw_status;

			atomic64_inc(&ds->tx_exception);
			if (FIELD_GET(HAL_WBM_COMPL_TX_INFO0_REL_SRC_MODULE, info) !=
			    HAL_WBM_REL_SRC_MODULE_FW) {
				WRITE_ONCE(ds->faulted, true);
				continue;
			}
			fw_status = le32_get_bits(htt->info0, HTT_TX_WBM_COMP_INFO0_STATUS);
			if (fw_status == HAL_WBM_REL_HTT_TX_COMP_STATUS_REINJ ||
			    fw_status == HAL_WBM_REL_HTT_TX_COMP_STATUS_INSPECT)
				ath12k_ds_reinject(ds, buffer, htt, &reinject);
			else if (fw_status >= HAL_WBM_REL_HTT_TX_COMP_STATUS_MAX ||
				 fw_status == HAL_WBM_REL_HTT_TX_COMP_STATUS_MEC_NOTIFY)
				WRITE_ONCE(ds->faulted, true);
			/* FW owns an ambiguous completion; keep its storage mapped. */
			if (READ_ONCE(ds->faulted)) {
				continue;
			}
		}
		if (FIELD_GET(HAL_WBM_COMPL_TX_INFO0_REL_SRC_MODULE, info) ==
		    HAL_WBM_REL_SRC_MODULE_TQM) {
			if (FIELD_GET(HAL_WBM_COMPL_TX_INFO0_TQM_RELEASE_REASON, info) ==
			    HAL_WBM_TQM_REL_REASON_FRAME_ACKED)
				acked++;
			else
				dropped++;
		}
		buffer->in_use = false;
		list_add_tail(&buffer->list, &ds->free_buffers);
		completed++;
		continue;

bad_cookie:
		atomic64_inc(&ds->bad_cookie);
		WRITE_ONCE(ds->faulted, true);
	}
	spin_unlock(&ds->tx_lock);
	if (done)
		ath12k_hal_srng_access_end(dp->ab, srng);
	spin_unlock_irqrestore(&srng->lock, flags);
	atomic64_add(completed, &ds->tx_completed);
	atomic64_add(acked, &ds->tx_acked);
	atomic64_add(dropped, &ds->tx_dropped);
	while ((skb = __skb_dequeue(&reinject))) {
		dev = skb->dev;
		dev_queue_xmit(skb);
		dev_put(dev);
	}
	ath12k_ds_flush_rx(ds);
	if (ds->handle && !READ_ONCE(ds->faulted)) {
		qcom_ppe_ds_sync(ds->handle);
		if (completed)
			qcom_ppe_ds_refill_ready(ds->handle);
	}
	if (READ_ONCE(ds->faulted))
		ath12k_ds_fault(ds);
	return (done + 3) >> 2;
}

/* control_lock held. The hardware rings stay registered across a VAP's
 * lifetime; the first authorized peer starts the shared transport.
 */
static int ath12k_ds_start(struct ath12k_ds *ds)
{
	struct ath12k_base *ab = ds->dp->ab;
	struct ath12k_dp *partner;
	u32 reg, val;
	int i, ret;

	if (ds->started)
		return ds->stopped || ds->faulted ? -ESHUTDOWN : 0;
	for (i = 0; i < ATH12K_MAX_DEVICES; i++) {
		partner = ath12k_ds_member(ab->ag, i);
		if (partner != ds->dp || !partner->ds_rx_bidir)
			continue;
		/* Firmware uses logical destination 6. QSDK maps that slot to
		 * hardware destination 11 (PPE); ordinary REO setup does not.
		 * Only touch this radio. Other APs have independent DS handles.
		 */
		reg = HAL_SEQ_WCSS_UMAC_REO_REG + HAL_REO1_DEST_RING_CTRL_IX_0;
		val = ath12k_hif_read32(partner->ab, reg);
		if (!test_bit(i, &ds->reo_mapped)) {
			ds->reo_map[i] = val & GENMASK(27, 24);
			set_bit(i, &ds->reo_mapped);
		}
		val &= ~GENMASK(27, 24);
		val |= FIELD_PREP(GENMASK(27, 24), 11);
		ath12k_hif_write32(partner->ab, reg, val);
		ret = ath12k_dp_rx_htt_ds_cfg(partner->ab);
		if (ret) {
			ath12k_ds_fault(ds);
			return ret;
		}
	}
	if (!ds->reo_mapped)
		return -ENODEV;
	ath12k_hif_write32(ab, HAL_SEQ_WCSS_UMAC_REO_REG + HAL_REO2PPE_DEST_INFO,
			   HAL_REO2PPE_DEST_INFO_VALUE);
	reg = HAL_SEQ_WCSS_UMAC_TCL_REG + HAL_TCL_DS_RBM_MAPPING_OFFSET;
	val = ath12k_hif_read32(ab, reg);
	val &= ~GENMASK(31, HAL_TCL_DS_RBM_MAPPING_SHIFT);
	val |= (u32)HAL_WBM2SW_DS_RBM_ID << HAL_TCL_DS_RBM_MAPPING_SHIFT;
	ath12k_hif_write32(ab, reg, val);
	ret = qcom_ppe_ds_start(ds->handle);
	if (!ret)
		ds->started = true;
	else
		ath12k_ds_fault(ds);
	return ret;
}

static int ath12k_ds_bind_vif(struct ath12k_ds *ds, struct ath12k_link_vif *arvif)
{
	struct ath12k_vif *vif = arvif->ahvif;
	struct wireless_dev *wdev = ieee80211_vif_to_wdev(ath12k_ahvif_to_vif(vif));
	struct ath12k_ds_vp *vp;
	u32 config, bank_config;
	int i, ret, bank, port;

	for (i = 0; i < ATH12K_DS_VP_COUNT; i++)
		if (ds->vps[i].vif == vif)
			return ds->vps[i].closing ? -ESHUTDOWN : ds->vps[i].port;
	for (i = 0; i < ATH12K_DS_VP_COUNT; i++)
		if (!ds->vps[i].dev)
			break;
	if (i == ATH12K_DS_VP_COUNT || !wdev || !wdev->netdev)
		return -ENOSPC;
	ret = ath12k_ds_start(ds);
	if (ret)
		return ret;
	bank_config = ath12k_dp_tx_get_vdev_bank_config(ds->dp->ab, arvif);
	bank_config &= ~(HAL_TX_BANK_CONFIG_ENCAP_TYPE |
			 HAL_TX_BANK_CONFIG_VDEV_ID_CHECK_EN |
			 HAL_TX_BANK_CONFIG_PMAC_ID);
	bank_config |= FIELD_PREP(HAL_TX_BANK_CONFIG_ENCAP_TYPE,
				  HAL_TCL_ENCAP_TYPE_ETHERNET);
	/* QSDK uses the wildcard LMAC in both the VP and bank tables.
	 * The table itself and the bound VP are local to this radio.
	 */
	bank_config |= FIELD_PREP(HAL_TX_BANK_CONFIG_PMAC_ID, 3);
	bank = ath12k_dp_tx_get_bank_config(ds->dp, bank_config);
	if (bank < 0)
		return -ENOSPC;
	port = qcom_ppe_ds_vp_alloc(ds->handle, wdev->netdev);
	if (port < 0) {
		ath12k_dp_tx_put_bank_profile(ds->dp, bank);
		return port;
	}
	config = FIELD_PREP(GENMASK(7, 0), port) |
		 FIELD_PREP(GENMASK(9, 8), 3) |
		 FIELD_PREP(GENMASK(15, 10), bank) |
		 FIELD_PREP(GENMASK(23, 16), arvif->vdev_id);
	ath12k_hif_write32(ds->dp->ab, ATH12K_DS_VP_TABLE + i * 4, config);
	/* Finish the WLAN table write before PPE can publish a descriptor. */
	ath12k_hif_read32(ds->dp->ab, ATH12K_DS_VP_TABLE + i * 4);
	ret = qcom_ppe_ds_vp_route(ds->handle, port, true);
	if (ret) {
		ath12k_hif_write32(ds->dp->ab, ATH12K_DS_VP_TABLE + i * 4, 0);
		qcom_ppe_ds_vp_free(ds->handle, port);
		ath12k_dp_tx_put_bank_profile(ds->dp, bank);
		return ret;
	}
	vp = &ds->vps[i];
	vp->vif = vif;
	vp->dev = wdev->netdev;
	dev_hold(vp->dev);
	vp->port = port;
	vp->bank = bank;
	return port;
}

int ath12k_wifi7_ds_sta_state(struct ath12k *ar, struct ath12k_link_vif *arvif,
			     struct ath12k_link_sta *arsta, bool enable)
{
	struct ath12k_sta *ahsta = arsta->ahsta;
	struct ath12k_link_vif *primary;
	struct ath12k_ds_peer *peer, *tmp;
	struct ath12k_ds *ds;
	struct ieee80211_vif *vif = ath12k_ahvif_to_vif(arvif->ahvif);
	struct ieee80211_sta *sta = ath12k_ahsta_to_sta(ahsta);
	int port, ret = 0;

	/* Only single-link AP users. Do not assign a shared VP to MLO or WDS. */
	if (!ppe_ds)
		return 0;
	if (enable) {
		struct wireless_dev *wdev = ieee80211_vif_to_wdev(vif);

		if (vif->type != NL80211_IFTYPE_AP || vif->valid_links ||
		    sta->valid_links || sta->mlo || ahsta->ds_4addr ||
		    !wdev || !wdev->netdev || wdev->use_4addr ||
		    netif_is_bridge_port(wdev->netdev) ||
		    test_bit(ATH12K_FLAG_RAW_MODE, &ar->ab->dev_flags) ||
		    test_bit(ATH12K_FLAG_HW_CRYPTO_DISABLED, &ar->ab->dev_flags))
			return 0;
	}
	primary = arvif;
	ds = ar->ab->dp.ds;
	if (!ds)
		return 0;
	mutex_lock(&ds->control_lock);
	list_for_each_entry_safe(peer, tmp, &ds->peers, list) {
		if (peer->ar != ar || peer->vdev != arvif->vdev_id ||
		    !ether_addr_equal(peer->addr, arsta->addr))
			continue;
		if (!enable) {
			atomic_notifier_call_chain(&qca_ecm_neigh_chain, 0, peer->addr);
			ret = ath12k_wmi_config_peer_ds(ar, peer->addr, peer->vdev, 0, false);
			if (ret)
				ath12k_ds_fault(ds);
			spin_lock_bh(&ds->peer_lock);
			list_del(&peer->list);
			spin_unlock_bh(&ds->peer_lock);
			dev_put(peer->dev);
			kfree(peer);
		}
		goto unlock;
	}
	if (!enable || ds->stopped || ds->faulted || ds->preflight)
		goto unlock;
	peer = kzalloc(sizeof(*peer), GFP_KERNEL);
	if (!peer) {
		ret = -ENOMEM;
		goto unlock;
	}
	port = ath12k_ds_bind_vif(ds, primary);
	if (port < 0) {
		ret = port;
		kfree(peer);
		goto unlock;
	}
	/* An AP can stay up across reassociation. Expire any stale fast path. */
	atomic_notifier_call_chain(&qca_ecm_neigh_chain, 0, arsta->addr);
	ret = ath12k_wmi_config_peer_ds(ar, arsta->addr, arvif->vdev_id, port, true);
	if (ret) {
		ath12k_ds_fault(ds);
		kfree(peer);
		goto unlock;
	}
	peer->ar = ar;
	peer->vdev = arvif->vdev_id;
	peer->vif = arvif->ahvif;
	ether_addr_copy(peer->addr, arsta->addr);
	ether_addr_copy(peer->mld_addr,
			sta->addr);
	peer->dev = ieee80211_vif_to_wdev(ath12k_ahvif_to_vif(arvif->ahvif))->netdev;
	dev_hold(peer->dev);
	spin_lock_bh(&ds->peer_lock);
	list_add_tail(&peer->list, &ds->peers);
	spin_unlock_bh(&ds->peer_lock);
unlock:
	mutex_unlock(&ds->control_lock);
	return ret;
}

void ath12k_wifi7_ds_vif_remove(struct ath12k_link_vif *arvif,
			       bool before, bool deleted)
{
	struct ath12k_hw_group *ag = arvif->ar->ab->ag;
	struct ath12k_ds_peer *peer, *tmp;
	struct ath12k_ds_vp *vp;
	struct ath12k_ds *ds;
	struct ath12k_dp *dp;
	int n, i, ret, retry;
	bool fault;

	for (n = 0; n < ATH12K_MAX_DEVICES; n++) {
		dp = ath12k_ds_member(ag, n);
		if (!dp || !dp->ds)
			continue;
		ds = dp->ds;
		fault = false;
		mutex_lock(&ds->control_lock);
		if (before) {
			list_for_each_entry_safe(peer, tmp, &ds->peers, list) {
				if (peer->vif != arvif->ahvif)
					continue;
				atomic_notifier_call_chain(&qca_ecm_neigh_chain, 0, peer->addr);
				if (!test_bit(ATH12K_FLAG_CRASH_FLUSH,
					      &peer->ar->ab->dev_flags) &&
				    ath12k_wmi_config_peer_ds(peer->ar, peer->addr,
						      peer->vdev, 0, false))
					fault = true;
				spin_lock_bh(&ds->peer_lock);
				list_del(&peer->list);
				spin_unlock_bh(&ds->peer_lock);
				dev_put(peer->dev);
				kfree(peer);
			}
		}
		for (i = 0; i < ATH12K_DS_VP_COUNT; i++) {
			vp = &ds->vps[i];
			if (vp->vif != arvif->ahvif)
				continue;
			if (before) {
				vp->closing = true;
				ret = qcom_ppe_ds_vp_route(ds->handle, vp->port, false);
				for (retry = 0; !ret && retry < 200; retry++) {
					qcom_ppe_ds_sync(ds->handle);
					if (ath12k_ds_tcl_cons(ds) ==
					    ath12k_ds_srng(ds, &ds->tcl)->u.src_ring.hp /
					    ath12k_ds_srng(ds, &ds->tcl)->entry_size) {
						vp->drained = true;
						break;
					}
					usleep_range(1000, 2000);
				}
				if (ret || !vp->drained)
					fault = true;
			} else {
				/* Keep the VP/bank reserved on an unacknowledged delete.
				 * No reference to the soon-freed mac80211 vif survives.
				 */
				vp->vif = NULL;
				if (!deleted || !vp->drained || ds->faulted)
					continue;
				ath12k_hif_write32(dp->ab, ATH12K_DS_VP_TABLE + i * 4, 0);
				ath12k_hif_read32(dp->ab, ATH12K_DS_VP_TABLE + i * 4);
				ret = qcom_ppe_ds_vp_free(ds->handle, vp->port);
				if (ret) {
					fault = true;
					continue;
				}
				ath12k_dp_tx_put_bank_profile(dp, vp->bank);
				dev_put(vp->dev);
				memset(vp, 0, sizeof(*vp));
			}
		}
		mutex_unlock(&ds->control_lock);
		if (fault)
			ath12k_ds_fault(ds);
	}
}

int ath12k_wifi7_ds_stop(struct ath12k_dp *dp)
{
	struct ath12k_ds *ds = READ_ONCE(dp->ds);
	struct ath12k_ds_peer *peer;
	int i, ret = 0;

	if (!ds)
		return 0;
	if (current_work() != &ds->fault_work)
		cancel_work_sync(&ds->fault_work);
	mutex_lock(&ds->control_lock);
	if (ds->stopped)
		goto unlock;
	for (i = 0; i < ATH12K_DS_VP_COUNT; i++)
		if (ds->vps[i].dev)
			qcom_ppe_ds_vp_route(ds->handle, ds->vps[i].port, false);
	list_for_each_entry(peer, &ds->peers, list) {
		if (!test_bit(ATH12K_FLAG_CRASH_FLUSH, &peer->ar->ab->dev_flags))
			ath12k_wmi_config_peer_ds(peer->ar, peer->addr, peer->vdev, 0, false);
	}
	if (ds->reo_ready) {
		ath12k_wifi7_hal_ds_disable(dp->ab, ath12k_ds_srng(ds, &ds->reo));
		/* Observe the final DMA head writeback before EDMA drains. */
		usleep_range(1000, 2000);
		if (ds->handle)
			qcom_ppe_ds_sync(ds->handle);
	}
	if (ds->handle)
		ret = qcom_ppe_ds_stop(ds->handle);
	if (ds->tcl_ready)
		ath12k_wifi7_hal_ds_disable(dp->ab, ath12k_ds_srng(ds, &ds->tcl));
	if (!ret)
		WRITE_ONCE(ds->stopped, true);
	if (!ret) {
		for_each_set_bit(i, &ds->reo_mapped, ATH12K_MAX_DEVICES) {
			struct ath12k_dp *partner = ath12k_ds_member(dp->ab->ag, i);
			u32 reg = HAL_SEQ_WCSS_UMAC_REO_REG +
				  HAL_REO1_DEST_RING_CTRL_IX_0;
			u32 val;

			if (!partner ||
			    test_bit(ATH12K_FLAG_CRASH_FLUSH, &partner->ab->dev_flags))
				continue;
			val = ath12k_hif_read32(partner->ab, reg);
			val = (val & ~GENMASK(27, 24)) | ds->reo_map[i];
			ath12k_hif_write32(partner->ab, reg, val);
		}
		ds->reo_mapped = 0;
	}
unlock:
	mutex_unlock(&ds->control_lock);
	return ret;
}

int ath12k_wifi7_ds_cleanup(struct ath12k_dp *dp)
{
	struct ath12k_ds *ds = dp->ds;
	struct ath12k_ds_peer *peer, *tmp;
	int ret, i;

	if (!ds)
		return 0;
	cancel_work_sync(&ds->fault_work);
	debugfs_remove(ds->debugfs);
	ds->debugfs = NULL;
	if (ds->handle) {
		ret = ath12k_wifi7_ds_stop(dp);
		if (ret)
			return ret;
		ret = qcom_ppe_ds_unregister(ds->handle);
		if (ret)
			return ret;
		ds->handle = NULL;
	}
	WRITE_ONCE(ds->stopped, true);
	list_for_each_entry_safe(peer, tmp, &ds->peers, list) {
		list_del(&peer->list);
		dev_put(peer->dev);
		kfree(peer);
	}
	for (i = 0; i < ATH12K_DS_VP_COUNT; i++) {
		if (!ds->vps[i].dev)
			continue;
		ath12k_dp_tx_put_bank_profile(dp, ds->vps[i].bank);
		dev_put(ds->vps[i].dev);
	}
	/* The caller must already have synchronized WLAN IRQ/NAPI and stopped
	 * WLAN DMA before releasing the shared rings and completion buffers.
	 */
	if (ds->complete_ready)
		ath12k_dp_srng_cleanup(dp->ab, &ds->complete);
	if (ds->reo_ready)
		ath12k_dp_srng_cleanup(dp->ab, &ds->reo);
	if (ds->tcl_ready)
		ath12k_dp_srng_cleanup(dp->ab, &ds->tcl);
	cancel_work_sync(&ds->fault_work);
	ath12k_ds_free_buffers(ds);
	dp->ds = NULL;
	kfree(ds);
	return 0;
}

int ath12k_wifi7_ds_setup(struct ath12k_dp *dp)
{
	struct qcom_ppe_ds_config config = {};
	struct ath12k_ds *ds;
	int ret, i;

	if (!ppe_ds || !of_machine_is_compatible("spectrum,sbe1v1k") ||
	    !dev_is_pci(dp->ab->dev) || !dp->ab->ag)
		return 0;
	if (dp->ab->hw_rev != ATH12K_HW_QCN9274_HW10 &&
	    dp->ab->hw_rev != ATH12K_HW_QCN9274_HW20)
		return 0;
	BUILD_BUG_ON(sizeof(struct hal_tcl_entrance_from_ppe_ring) != 32);
	BUILD_BUG_ON(sizeof(struct hal_reo_dest_ring) != 32);
	ds = kzalloc(sizeof(*ds), GFP_KERNEL);
	if (!ds)
		return -ENOMEM;
	ds->dp = dp;
	mutex_init(&ds->control_lock);
	spin_lock_init(&ds->peer_lock);
	INIT_LIST_HEAD(&ds->peers);
	INIT_WORK(&ds->fault_work, ath12k_ds_fault_work);
	spin_lock_init(&ds->tx_lock);
	spin_lock_init(&ds->rx_lock);
	INIT_LIST_HEAD(&ds->free_buffers);
	for (i = 0; i < ATH12K_MAX_DEVICES; i++)
		INIT_LIST_HEAD(&ds->pending_rx[i]);
	dp->ds = ds;
	ret = ath12k_ds_alloc_buffers(ds);
	if (ret)
		goto fail;
	ret = ath12k_dp_srng_setup(dp->ab, &ds->tcl, HAL_PPE2TCL, 0, 0,
				   ATH12K_DS_RING_ENTRIES);
	if (ret)
		goto fail;
	ds->tcl_ready = true;
	ret = ath12k_dp_srng_setup(dp->ab, &ds->reo, HAL_REO2PPE, 0, 0,
				   ATH12K_DS_RING_ENTRIES);
	if (ret)
		goto fail;
	ds->reo_ready = true;
	ret = ath12k_dp_srng_setup(dp->ab, &ds->complete, HAL_WBM2SW_RELEASE,
				   HAL_WBM2SW_DS_RING_NUM, 0, ATH12K_DS_RING_ENTRIES);
	if (ret)
		goto fail;
	ds->complete_ready = true;
	config.wlan_dev = dp->ab->dev;
	config.ops = &ath12k_ds_ops;
	config.priv = ds;
	config.ppe2tcl = ath12k_ds_srng(ds, &ds->tcl)->ring_base_paddr;
	config.reo2ppe = ath12k_ds_srng(ds, &ds->reo)->ring_base_paddr;
	config.ppe2tcl_count = ATH12K_DS_RING_ENTRIES;
	config.reo2ppe_count = ATH12K_DS_RING_ENTRIES;
	config.buffer_size = ATH12K_DS_BUFFER_SIZE;
	ds->handle = qcom_ppe_ds_register(&config);
	if (IS_ERR(ds->handle)) {
		ret = PTR_ERR(ds->handle);
		ds->handle = NULL;
		goto fail;
	}
	dp->ds_rx_bidir = true;
	/* Registration only. VP/peer setup must complete before starting DMA. */
#ifdef CPTCFG_ATH12K_DEBUGFS
	if (dp->ab->debugfs_soc)
		ds->debugfs = debugfs_create_file("direct_switch", 0600,
						 dp->ab->debugfs_soc, ds,
						 &ath12k_ds_stats_fops);
#endif
	ath12k_info(dp->ab, "QSDK PPE Direct Switch rings registered (CPU fallback until authorization)\n");
	return 0;

fail:
	/* SRNG setup programs the WLAN registers before transport registration.
	 * No VP exists yet. Disable every armed ring before freeing its memory.
	 */
	if (ds->complete_ready)
		ath12k_wifi7_hal_ds_disable(dp->ab, ath12k_ds_srng(ds, &ds->complete));
	if (ds->reo_ready)
		ath12k_wifi7_hal_ds_disable(dp->ab, ath12k_ds_srng(ds, &ds->reo));
	if (ds->tcl_ready)
		ath12k_wifi7_hal_ds_disable(dp->ab, ath12k_ds_srng(ds, &ds->tcl));
	ath12k_wifi7_ds_cleanup(dp);
	return ret;
}
