// SPDX-License-Identifier: GPL-2.0-only
/*
 * QSDK 12.5 transport for ath12k's single-link PPE direct-switch client.
 *
 * WLAN owns both shared primary rings, TX buffers and RX descriptor cookies.
 * QSDK owns EDMA, secondary rings, refill/completion IRQs and index polling.
 * Do not attach the native PPE transport to the same hardware.
 */
#include <linux/dma-direct.h>
#include <linux/dma-map-ops.h>
#include <linux/iommu.h>
#include <linux/mutex.h>
#include <linux/netdevice.h>
#include <linux/of_platform.h>
#include <linux/platform_device.h>
#include <linux/slab.h>

#include <ppe_drv.h>
#include <ppe_ds_wlan.h>
#include "qsdk_ds.h"

#define QSDK_DS_BATCH		32
#define QSDK_DS_TX_ID_MASK	GENMASK(19, 0)
#define QSDK_DS_RING_COUNT	1024
#define QSDK_DS_BUFFER_SIZE	2048
#define QSDK_DS_DESC_BYTES	32

struct qsdk_ds_vp {
	struct net_device *dev;
	bool direct;
};

struct qcom_ppe_ds {
	struct qcom_ppe_ds_config cfg;
	struct device *edma;
	ppe_ds_wlan_handle_t *wlan;
	struct mutex lock;	/* state and VP ownership, never used by callbacks */
	struct qsdk_ds_vp vps[PPE_DRV_VIRTUAL_MAX];
	atomic_t faulted;
	u16 tcl_cons;
	u16 reo_prod;
	u16 queue;
	bool active;		/* only true after successful QSDK start */
	bool running;		/* index updates allowed from WLAN NAPI */
	bool stopped;		/* one registration per hardware lifetime */
	bool poisoned;		/* no release until hardware reset */
};

/* All clients sharing a netdev must observe its existing VP before allocation. */
static DEFINE_MUTEX(qsdk_ds_vp_lock);

static struct qcom_ppe_ds *qsdk_ds_from_wlan(ppe_ds_wlan_handle_t *wlan)
{
	struct qcom_ppe_ds **priv = ppe_ds_wlan_priv(wlan);

	return *priv;
}

static void qsdk_ds_fault(struct qcom_ppe_ds *ds)
{
	if (!atomic_xchg(&ds->faulted, 1) && smp_load_acquire(&ds->running))
		ds->cfg.ops->fault(ds->cfg.priv);
}

/* DMA engines exchange raw physical addresses. Neither endpoint may translate
 * them. The EDMA v2 primary descriptor address field is only 32 bits wide.
 */
static bool qsdk_ds_identity_dma(struct device *dev)
{
	const struct bus_dma_region *region;

	if (get_dma_ops(dev) || iommu_get_domain_for_dev(dev) ||
	    dma_get_mask(dev) < DMA_BIT_MASK(32))
		return false;
	for (region = dev->dma_range_map; region && region->size; region++)
		if (region->cpu_start != region->dma_start)
			return false;
	return true;
}

static bool qsdk_ds_valid_ring(dma_addr_t base, u16 count)
{
	return count == QSDK_DS_RING_COUNT && base && IS_ALIGNED(base, 8) &&
	       base <= U32_MAX - (u32)count * QSDK_DS_DESC_BYTES + 1;
}

/* get_tx_desc_many supplies RXFILL for the PPE -> TCL direction. Keep the
 * original mapped start address. This instance requests zero EDMA headroom.
 * TX cookies are short software IDs, distinct from the full RX cookies.
 */
static u32 qsdk_ds_get_tx(ppe_ds_wlan_handle_t *wlan,
			  struct ppe_ds_wlan_txdesc_elem *out,
			  u32 requested, u32 size, u32 headroom)
{
	struct qcom_ppe_ds *ds = qsdk_ds_from_wlan(wlan);
	struct qcom_ppe_ds_buffer batch[QSDK_DS_BATCH];
	unsigned int done = 0, want, n, i;

	if (unlikely(headroom || size != ds->cfg.buffer_size || !out ||
		     requested > QSDK_DS_RING_COUNT)) {
		qsdk_ds_fault(ds);
		return 0;
	}

	while (done < requested && !atomic_read(&ds->faulted)) {
		want = min_t(unsigned int, ARRAY_SIZE(batch), requested - done);
		n = ds->cfg.ops->refill(ds->cfg.priv, batch, want, size);
		if (unlikely(n > want)) {
			qsdk_ds_fault(ds);
			break;
		}
		for (i = 0; i < n; i++) {
			if (unlikely(!batch[i].addr || batch[i].addr > U32_MAX - size + 1 ||
				     batch[i].cookie > QSDK_DS_TX_ID_MASK)) {
				/* Never publish a partial, invalid batch. The client
				 * retains its pool until both engines have quiesced.
				 */
				qsdk_ds_fault(ds);
				goto publish;
			}
			out[done + i].buff_addr = batch[i].addr;
			out[done + i].opaque_lo = lower_32_bits(batch[i].cookie);
			out[done + i].opaque_hi = upper_32_bits(batch[i].cookie);
		}
		done += n;
		if (n < want)
			break;
	}

publish:
	dma_wmb();
	return done;
}

static void qsdk_ds_release_tx(ppe_ds_wlan_handle_t *wlan, u32 cookie)
{
	struct qcom_ppe_ds *ds = qsdk_ds_from_wlan(wlan);

	if (unlikely(cookie > QSDK_DS_TX_ID_MASK)) {
		qsdk_ds_fault(ds);
		return;
	}
	/* Unused RXFILL entry returned by EDMA. In-flight TX belongs to WBM. */
	ds->cfg.ops->release_tx(ds->cfg.priv, cookie);
}

static void qsdk_ds_release_rx(ppe_ds_wlan_handle_t *wlan,
			       struct ppe_ds_wlan_rxdesc_elem *in, u16 count)
{
	struct qcom_ppe_ds *ds = qsdk_ds_from_wlan(wlan);
	u64 cookies[QSDK_DS_BATCH];
	unsigned int i, n;

	/* Converted WLAN RX descriptor addresses must survive the full path.
	 * The ath12k client checks page, alignment, magic and ownership.
	 */
	static_assert(sizeof(in->cookie) == sizeof(u64));
	dma_rmb();
	while (count) {
		n = min_t(unsigned int, count, ARRAY_SIZE(cookies));
		for (i = 0; i < n; i++)
			cookies[i] = in[i].cookie;
		ds->cfg.ops->release(ds->cfg.priv, cookies, n);
		count -= n;
		in += n;
	}
}

/* QSDK serializes the timer and explicit index updates. Never pass an
 * out-of-range WLAN index through to EDMA, including the U16_MAX sentinel.
 */
static u16 qsdk_ds_get_tcl_cons(ppe_ds_wlan_handle_t *wlan)
{
	struct qcom_ppe_ds *ds = qsdk_ds_from_wlan(wlan);
	u16 idx;

	if (unlikely(atomic_read(&ds->faulted)))
		return ds->tcl_cons;
	idx = ds->cfg.ops->get_tcl_cons(ds->cfg.priv);
	if (unlikely(idx >= ds->cfg.ppe2tcl_count)) {
		qsdk_ds_fault(ds);
		return ds->tcl_cons;
	}
	dma_rmb();
	ds->tcl_cons = idx;
	return idx;
}

static u16 qsdk_ds_get_reo_prod(ppe_ds_wlan_handle_t *wlan)
{
	struct qcom_ppe_ds *ds = qsdk_ds_from_wlan(wlan);
	u16 idx;

	if (unlikely(atomic_read(&ds->faulted)))
		return ds->reo_prod;
	idx = ds->cfg.ops->get_reo_prod(ds->cfg.priv);
	if (unlikely(idx >= ds->cfg.reo2ppe_count)) {
		qsdk_ds_fault(ds);
		return ds->reo_prod;
	}
	dma_rmb();
	ds->reo_prod = idx;
	return idx;
}

static void qsdk_ds_set_tcl_prod(ppe_ds_wlan_handle_t *wlan, u16 idx)
{
	struct qcom_ppe_ds *ds = qsdk_ds_from_wlan(wlan);

	if (unlikely(idx >= ds->cfg.ppe2tcl_count)) {
		qsdk_ds_fault(ds);
		return;
	}
	if (!atomic_read(&ds->faulted)) {
		dma_rmb();
		ds->cfg.ops->set_tcl_prod(ds->cfg.priv, idx);
	}
}

static void qsdk_ds_set_reo_cons(ppe_ds_wlan_handle_t *wlan, u16 idx)
{
	struct qcom_ppe_ds *ds = qsdk_ds_from_wlan(wlan);

	if (unlikely(idx >= ds->cfg.reo2ppe_count)) {
		qsdk_ds_fault(ds);
		return;
	}
	if (!atomic_read(&ds->faulted)) {
		dma_rmb();
		ds->cfg.ops->set_reo_cons(ds->cfg.priv, idx);
	}
}

static void qsdk_ds_consume_irq(ppe_ds_wlan_handle_t *wlan, bool enable)
{
	/* No dedicated WLAN consume IRQ is installed in polling mode. */
	if (unlikely(enable))
		qsdk_ds_fault(qsdk_ds_from_wlan(wlan));
}

static void qsdk_ds_napi_done(ppe_ds_wlan_handle_t *wlan)
{
	/* The client stops both engines before recovery, without UMAC reset. */
}

static struct ppe_ds_wlan_ops qsdk_ds_ops = {
	.get_tx_desc_many = qsdk_ds_get_tx,
	.release_tx_desc_single = qsdk_ds_release_tx,
	.release_rx_desc = qsdk_ds_release_rx,
	.get_tcl_cons_idx = qsdk_ds_get_tcl_cons,
	.get_reo_prod_idx = qsdk_ds_get_reo_prod,
	.set_tcl_prod_idx = qsdk_ds_set_tcl_prod,
	.set_reo_cons_idx = qsdk_ds_set_reo_cons,
	.enable_tx_consume_intr = qsdk_ds_consume_irq,
	.notify_napi_done = qsdk_ds_napi_done,
};

struct qcom_ppe_ds *qcom_ppe_ds_register(const struct qcom_ppe_ds_config *cfg)
{
	struct ppe_ds_wlan_reg_info info = {};
	struct qcom_ppe_ds *ds, **priv;
	struct platform_device *pdev;
	struct device_node *np;
	int ret;

	if (!cfg || !cfg->wlan_dev || !cfg->ops || !cfg->ops->set_start_indices ||
	    !cfg->ops->get_tcl_cons || !cfg->ops->set_tcl_prod ||
	    !cfg->ops->get_reo_prod || !cfg->ops->set_reo_cons ||
	    !cfg->ops->refill || !cfg->ops->release || !cfg->ops->release_tx ||
	    !cfg->ops->fault || cfg->buffer_size != QSDK_DS_BUFFER_SIZE ||
	    !qsdk_ds_valid_ring(cfg->ppe2tcl, cfg->ppe2tcl_count) ||
	    !qsdk_ds_valid_ring(cfg->reo2ppe, cfg->reo2ppe_count))
		return ERR_PTR(-EINVAL);
	if (max(cfg->ppe2tcl, cfg->reo2ppe) - min(cfg->ppe2tcl, cfg->reo2ppe) <
	    QSDK_DS_RING_COUNT * QSDK_DS_DESC_BYTES)
		return ERR_PTR(-EINVAL);
	if (!of_machine_is_compatible("qcom,ipq9574"))
		return ERR_PTR(-ENODEV);
	np = of_find_compatible_node(NULL, NULL, "qcom,edma");
	pdev = np ? of_find_device_by_node(np) : NULL;
	of_node_put(np);
	if (!pdev)
		return ERR_PTR(-ENODEV);
	if (!qsdk_ds_identity_dma(cfg->wlan_dev) || !qsdk_ds_identity_dma(&pdev->dev)) {
		put_device(&pdev->dev);
		return ERR_PTR(-EOPNOTSUPP);
	}
	ds = kzalloc(sizeof(*ds), GFP_KERNEL);
	if (!ds) {
		put_device(&pdev->dev);
		return ERR_PTR(-ENOMEM);
	}
	mutex_init(&ds->lock);
	ds->cfg = *cfg;
	ds->edma = &pdev->dev;
	get_device(cfg->wlan_dev);
	ds->wlan = ppe_ds_wlan_inst_alloc(&qsdk_ds_ops, sizeof(*priv));
	if (!ds->wlan) {
		ret = -ENOSPC;
		goto put_devices;
	}
	priv = ppe_ds_wlan_priv(ds->wlan);
	*priv = ds;
	if (!ppe_ds_wlan_set_poll_mode(ds->wlan, true) ||
	    !ppe_ds_wlan_set_buffer_geometry(ds->wlan, cfg->buffer_size,
					     QSDK_DS_RING_COUNT)) {
		ret = -EOPNOTSUPP;
		goto free_wlan;
	}
	info.ppe2tcl_ba = cfg->ppe2tcl;
	info.reo2ppe_ba = cfg->reo2ppe;
	info.ppe2tcl_num_desc = cfg->ppe2tcl_count;
	info.reo2ppe_num_desc = cfg->reo2ppe_count;
	if (!ppe_ds_wlan_inst_register(ds->wlan, &info)) {
		ret = -EIO;
		goto free_wlan;
	}
	if (info.ppe_ds_int_mode_enabled || info.ppe2tcl_start_idx >= cfg->ppe2tcl_count ||
	    info.reo2ppe_start_idx >= cfg->reo2ppe_count) {
		ret = -EPROTO;
		goto free_wlan;
	}
	ds->tcl_cons = info.ppe2tcl_start_idx;
	ds->reo_prod = info.reo2ppe_start_idx;
	ret = cfg->ops->set_start_indices(cfg->priv, ds->tcl_cons, ds->reo_prod);
	if (!ret)
		return ds;
free_wlan:
	/* Registration does not enable ring DMA. Both ALLOC and REG_DONE
	 * are releasable in the matching QSDK transport.
	 */
	ppe_ds_wlan_inst_free(ds->wlan);
put_devices:
	put_device(ds->edma);
	put_device(cfg->wlan_dev);
	kfree(ds);
	return ERR_PTR(ret);
}

/* WLAN NAPI can make an index handoff before the regular EDMA timer tick.
 * Stop closes this gate and waits for any callback already inside it.
 */
void qcom_ppe_ds_sync(struct qcom_ppe_ds *ds)
{
	rcu_read_lock();
	if (smp_load_acquire(&ds->running) && !atomic_read(&ds->faulted) &&
	    !ppe_ds_wlan_sync(ds->wlan))
		qsdk_ds_fault(ds);
	rcu_read_unlock();
}

void qcom_ppe_ds_refill_ready(struct qcom_ppe_ds *ds)
{
	rcu_read_lock();
	/* The EDMA refill NAPI owns RXFILL and retries pool shortages itself.
	 * Never write its producer index or call the refill op from WLAN NAPI.
	 * On depletion, hand over current consumption before its next retry.
	 */
	if (smp_load_acquire(&ds->running) && !atomic_read(&ds->faulted) &&
	    !ppe_ds_wlan_refill_ready(ds->wlan) && !ppe_ds_wlan_sync(ds->wlan))
		qsdk_ds_fault(ds);
	rcu_read_unlock();
}

u16 qcom_ppe_ds_queue(struct qcom_ppe_ds *ds)
{
	return READ_ONCE(ds->queue);
}

int qcom_ppe_ds_start(struct qcom_ppe_ds *ds)
{
	u32 queue;
	int ret = -ESHUTDOWN;

	mutex_lock(&ds->lock);
	if (ds->stopped || ds->poisoned || atomic_read(&ds->faulted))
		goto out;
	if (ds->active) {
		ret = -EALREADY;
		goto out;
	}
	ret = ppe_ds_wlan_inst_start(ds->wlan);
	if (ret) {
		if (!ppe_ds_wlan_is_stopped(ds->wlan))
			ds->poisoned = true;
		ret = -EIO;
		goto out;
	}
	/* The IPQ9574 board reserves three groups of eight PPE queues, 32-55.
	 * Select by the actual EDMA allocation, never by radio discovery order.
	 */
	if (!ppe_ds_wlan_get_queue(ds->wlan, &queue) ||
	    (queue != 32 && queue != 40 && queue != 48) ||
	    !ppe_ds_wlan_refill_ready(ds->wlan) || atomic_read(&ds->faulted)) {
		ppe_ds_wlan_inst_stop(ds->wlan);
		ds->poisoned = !ppe_ds_wlan_is_stopped(ds->wlan);
		ds->stopped = !ds->poisoned;
		ret = -EIO;
		goto out;
	}
	WRITE_ONCE(ds->queue, queue);
	ds->active = true;
	smp_store_release(&ds->running, true);
out:
	mutex_unlock(&ds->lock);
	return ret;
}

static int qsdk_ds_vp_idx(int vp)
{
	if (vp < PPE_DRV_VIRTUAL_START || vp >= PPE_DRV_VIRTUAL_END)
		return -EINVAL;
	return vp - PPE_DRV_VIRTUAL_START;
}

int qcom_ppe_ds_vp_alloc(struct qcom_ppe_ds *ds, struct net_device *dev)
{
	struct ppe_vp_ai ai = {
		.type = PPE_VP_TYPE_SW_L2,
		.usr_type = PPE_VP_USER_TYPE_DS,
		.net_dev_type = PPE_VP_NET_DEV_TYPE_WIFI,
		.xmit_port = PPE_DRV_PORT_CPU,
		.queue_num = 0,
	};
	int idx, vp;

	if (!dev)
		return -EINVAL;
	mutex_lock(&ds->lock);
	if (!ds->active || ds->poisoned || atomic_read(&ds->faulted)) {
		vp = -ESHUTDOWN;
		goto out;
	}
	mutex_lock(&qsdk_ds_vp_lock);
	if (ppe_drv_port_num_from_dev(dev) >= 0) {
		vp = -EALREADY;
		goto unlock_vp;
	}
	/* ppe_ds_wlan_vp_alloc() would immediately enable DS delivery.
	 * Allocate the same DS Wi-Fi VP on queue 0 so WLAN can first program
	 * and read back its transmit bank and VP table entry.
	 */
	vp = ppe_vp_alloc(dev, &ai);
	idx = qsdk_ds_vp_idx(vp);
	if (idx < 0) {
		vp = -ENOSPC;
		goto unlock_vp;
	}
	if (WARN_ON_ONCE(ds->vps[idx].dev)) {
		qsdk_ds_fault(ds);
		vp = -EIO;
		goto unlock_vp;
	}
	dev_hold(dev);
	ds->vps[idx].dev = dev;
	ds->vps[idx].direct = false;
unlock_vp:
	mutex_unlock(&qsdk_ds_vp_lock);
out:
	mutex_unlock(&ds->lock);
	return vp;
}

/* The QSDK VP init recorded the DS user type. Its queue setter selects the
 * DS priority profile and programs the SSDK queue as well as its shadow.
 */
static int qsdk_ds_vp_route_locked(struct qcom_ppe_ds *ds, int idx, bool direct)
{
	struct qsdk_ds_vp *entry = &ds->vps[idx];
	struct ppe_drv_iface *iface;
	u8 queue = direct ? ds->queue : 0;

	lockdep_assert_held(&ds->lock);
	if (!entry->dev)
		return -ENOENT;
	if (direct && (!ds->active || ds->poisoned || atomic_read(&ds->faulted)))
		return -ESHUTDOWN;
	iface = ppe_drv_iface_get_by_dev(entry->dev);
	if (!iface || ppe_drv_iface_port_idx_get(iface) != idx + PPE_DRV_VIRTUAL_START)
		return -ENODEV;
	if (ppe_drv_iface_ucast_queue_set(iface, queue) != PPE_DRV_RET_SUCCESS)
		return -EIO;
	entry->direct = direct;
	return 0;
}

int qcom_ppe_ds_vp_route(struct qcom_ppe_ds *ds, int vp, bool direct)
{
	int idx = qsdk_ds_vp_idx(vp);
	int ret;

	if (idx < 0)
		return idx;
	mutex_lock(&ds->lock);
	ret = qsdk_ds_vp_route_locked(ds, idx, direct);
	mutex_unlock(&ds->lock);
	return ret;
}

static int qsdk_ds_vp_free_locked(struct qcom_ppe_ds *ds, int idx)
{
	struct qsdk_ds_vp *entry = &ds->vps[idx];
	ppe_vp_status_t status;
	int ret;

	lockdep_assert_held(&ds->lock);
	if (!entry->dev)
		return -ENOENT;
	if (entry->direct) {
		ret = qsdk_ds_vp_route_locked(ds, idx, false);
		if (ret)
			return ret;
	}
	mutex_lock(&qsdk_ds_vp_lock);
	status = ppe_vp_free(idx + PPE_DRV_VIRTUAL_START);
	mutex_unlock(&qsdk_ds_vp_lock);
	/* QSDK documents VP_FREE_FAIL as an already released slot. */
	if (status != PPE_VP_STATUS_SUCCESS && status != PPE_VP_STATUS_VP_FREE_FAIL)
		return -EIO;
	dev_put(entry->dev);
	entry->dev = NULL;
	return status == PPE_VP_STATUS_SUCCESS ? 0 : -EIO;
}

int qcom_ppe_ds_vp_free(struct qcom_ppe_ds *ds, int vp)
{
	int idx = qsdk_ds_vp_idx(vp);
	int ret;

	if (idx < 0)
		return idx;
	mutex_lock(&ds->lock);
	ret = qsdk_ds_vp_free_locked(ds, idx);
	mutex_unlock(&ds->lock);
	return ret;
}

int qcom_ppe_ds_stop(struct qcom_ppe_ds *ds)
{
	int i, ret = 0;

	mutex_lock(&ds->lock);
	if (ds->poisoned) {
		ret = -EIO;
		goto out;
	}
	if (ds->stopped)
		goto out;
	smp_store_release(&ds->running, false);
	for (i = 0; i < ARRAY_SIZE(ds->vps); i++) {
		if (ds->vps[i].direct && qsdk_ds_vp_route_locked(ds, i, false))
			ret = -EIO;
	}
	if (ds->active) {
		synchronize_rcu();
		/* REO is disabled by the caller. Publish its last head index. */
		if (!atomic_read(&ds->faulted) && !ppe_ds_wlan_sync(ds->wlan))
			ret = -EIO;
		ppe_ds_wlan_inst_stop(ds->wlan);
		ds->active = false;
	}
	if (!ppe_ds_wlan_is_stopped(ds->wlan))
		ret = -EIO;
	ds->poisoned = ret != 0;
	ds->stopped = !ret;
out:
	mutex_unlock(&ds->lock);
	return ret;
}

int qcom_ppe_ds_unregister(struct qcom_ppe_ds *ds)
{
	int i, ret = 0;

	/* The caller has synchronized WLAN IRQ/NAPI and stopped WLAN DMA.
	 * If either engine cannot quiesce, retain every mapping and callback.
	 */
	mutex_lock(&ds->lock);
	if (ds->active || ds->poisoned || !ppe_ds_wlan_is_stopped(ds->wlan)) {
		ret = -EBUSY;
		goto out;
	}
	for (i = 0; i < ARRAY_SIZE(ds->vps); i++) {
		if (ds->vps[i].dev) {
			ret = qsdk_ds_vp_free_locked(ds, i);
			if (ret)
				goto out;
		}
	}
	ppe_ds_wlan_inst_free(ds->wlan);
	put_device(ds->edma);
	put_device(ds->cfg.wlan_dev);
out:
	mutex_unlock(&ds->lock);
	if (!ret)
		kfree(ds);
	return ret;
}
