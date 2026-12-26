/*
 * Copyright (c) 2022-2023 Qualcomm Innovation Center, Inc. All rights reserved.
 *
 * Permission to use, copy, modify, and/or distribute this software for any
 * purpose with or without fee is hereby granted, provided that the above
 * copyright notice and this permission notice appear in all copies.
 *
 * THE SOFTWARE IS PROVIDED "AS IS" AND THE AUTHOR DISCLAIMS ALL WARRANTIES
 * WITH REGARD TO THIS SOFTWARE INCLUDING ALL IMPLIED WARRANTIES OF
 * MERCHANTABILITY AND FITNESS. IN NO EVENT SHALL THE AUTHOR BE LIABLE FOR
 * ANY SPECIAL, DIRECT, INDIRECT, OR CONSEQUENTIAL DAMAGES OR ANY DAMAGES
 * WHATSOEVER RESULTING FROM LOSS OF USE, DATA OR PROFITS, WHETHER IN AN
 * ACTION OF CONTRACT, NEGLIGENCE OR OTHER TORTIOUS ACTION, ARISING OUT OF
 * OR IN CONNECTION WITH THE USE OR PERFORMANCE OF THIS SOFTWARE.
 */

#include <linux/types.h>
#include <linux/kernel.h>
#include <linux/debugfs.h>
#include <linux/smp.h>

#include "ppe_vp_public.h"
#include "ppe_ds.h"
#include "ppe_ds_stats.h"

#define IDX_MGMT_PERIOD max_t(u64, 10000, NSEC_PER_SEC / max_t(unsigned int, 1, READ_ONCE(idx_mgmt_freq)))

/* Mainline PINNED timers select the CPU at start, not at initialization. */
static void ppe_ds_timer_start_local(void *arg)
{
	struct ppe_ds *node = arg;

	hrtimer_start(&node->timer, ns_to_ktime(IDX_MGMT_PERIOD), HRTIMER_MODE_REL_PINNED_SOFT);
}

static void ppe_ds_timer_start(struct ppe_ds *node)
{
	unsigned int cpu = node->timer_cpu;

	/* Only a task with interrupts enabled may wait for a remote IPI. */
	if (in_task() && !irqs_disabled() && cpu < nr_cpu_ids && cpu_online(cpu) &&
	    !smp_call_function_single(cpu, ppe_ds_timer_start_local, node, 1))
		return;
	ppe_ds_timer_start_local(node);
}

/*
 * ppe_ds_ppe2tcl_rx()
 *	PPE-DS PPE2TCL Rx processing API
 */
static void ppe_ds_ppe2tcl_rx(nss_dp_ppeds_handle_t *edma_handle, uint16_t hw_prod_idx)
{
	struct ppe_ds *node = nss_dp_ppeds_priv(edma_handle);
	ppe_ds_wlan_handle_t *wlan_handle = &node->wlan_handle;

	return node->wlan_ops->set_tcl_prod_idx(wlan_handle, hw_prod_idx);
}

/*
 * ppe_ds_ppe2tcl_fill()
 *	PPE-DS WLAN Tx descriptor and buffer fill API
 */
static uint32_t ppe_ds_ppe2tcl_fill(nss_dp_ppeds_handle_t *edma_handle, uint32_t num_buff_req, uint32_t buff_size,
		uint32_t headroom)
{
	struct ppe_ds *node = nss_dp_ppeds_priv(edma_handle);
	ppe_ds_wlan_handle_t *wlan_handle = &node->wlan_handle;

	struct ppe_ds_wlan_txdesc_elem *tx_desc_arr = (struct ppe_ds_wlan_txdesc_elem *)nss_dp_ppeds_get_rx_fill_arr(edma_handle);

	return node->wlan_ops->get_tx_desc_many(wlan_handle, tx_desc_arr, num_buff_req, buff_size, headroom);
}

/*
 * ppe_ds_reo2ppe_tx_cmpl()
 *	PPE-DS WLAN Rx descriptor and buffer fill API
 */
static void ppe_ds_reo2ppe_tx_cmpl(nss_dp_ppeds_handle_t *edma_handle, uint16_t count)
{
	struct ppe_ds *node = nss_dp_ppeds_priv(edma_handle);
	ppe_ds_wlan_handle_t *wlan_handle = &node->wlan_handle;

	struct ppe_ds_wlan_rxdesc_elem *rx_desc_arr = (struct ppe_ds_wlan_rxdesc_elem *)nss_dp_ppeds_get_tx_cmpl_arr(edma_handle);

	return node->wlan_ops->release_rx_desc(wlan_handle, rx_desc_arr, count);
}

/*
 * ppe_ds_ppe2tcl_rel()
 *	PPE-DS WLAN Tx descriptor and buffer release API
 */
static void ppe_ds_ppe2tcl_rel(nss_dp_ppeds_handle_t *edma_handle, uint64_t rx_opaque)
{
	struct ppe_ds *node = nss_dp_ppeds_priv(edma_handle);
	ppe_ds_wlan_handle_t *wlan_handle = &node->wlan_handle;
	uint32_t cookie = (uint32_t)(rx_opaque) & 0x000fffff;

	return node->wlan_ops->release_tx_desc_single(wlan_handle, cookie);
}

/*
 * ppe_ds_notify_napi_done()
 *	PPE-DS ring NAPI done notification to WLAN.
 */
static void ppe_ds_notify_napi_done(nss_dp_ppeds_handle_t *edma_handle)
{
	struct ppe_ds *node = nss_dp_ppeds_priv(edma_handle);
	ppe_ds_wlan_handle_t *wlan_handle = &node->wlan_handle;

	node->wlan_ops->notify_napi_done(wlan_handle);
}

/* The timer and explicit WLAN final flush both own the same four doorbells.
 * Validate all four snapshots before forwarding any value. Callback indices
 * and hardware indices are always descriptors, never byte or dword offsets.
 */
bool ppe_ds_wlan_sync(ppe_ds_wlan_handle_t *h)
{
	struct ppe_ds *node;
	nss_dp_ppeds_handle_t *edma;
	bool ok = false;
	u32 rx, tcl, reo, tx;

	if (!h)
		return false;
	node = container_of(h, struct ppe_ds, wlan_handle);
	edma = node->edma_handle;
	spin_lock_bh(&node->index_lock);
	if (!node->timer_enabled || !node->en_process_irq)
		goto out;
	rx = node->dp_ops->get_rx_prod_idx(edma);
	tcl = node->wlan_ops->get_tcl_cons_idx(h);
	reo = node->wlan_ops->get_reo_prod_idx(h);
	tx = node->dp_ops->get_tx_cons_idx(edma);
	if (unlikely(rx >= edma->ppe2tcl_num_desc || tcl >= edma->ppe2tcl_num_desc ||
		     reo >= edma->reo2ppe_num_desc || tx >= edma->reo2ppe_num_desc))
		goto out;

	dma_rmb();
	if (rx != node->last_rx_prod_idx) {
		node->wlan_ops->set_tcl_prod_idx(h, rx);
		atomic64_add((rx - node->last_rx_prod_idx) & (edma->ppe2tcl_num_desc - 1),
			     &ppe_ds_node_stats[node->hw_node_id].tx_pkts);
		node->last_rx_prod_idx = rx;
	}
	if (tcl != node->last_edma_rx_cons_idx) {
		node->dp_ops->set_rx_cons_idx(edma, tcl);
		node->last_edma_rx_cons_idx = tcl;
	}
	if (reo != node->last_edma_tx_prod_idx) {
		node->dp_ops->set_tx_prod_idx(edma, reo);
		atomic64_add((reo - node->last_edma_tx_prod_idx) & (edma->reo2ppe_num_desc - 1),
			     &ppe_ds_node_stats[node->hw_node_id].rx_pkts);
		node->last_edma_tx_prod_idx = reo;
	}
	if (tx != node->last_reo2ppe_cons_idx) {
		node->wlan_ops->set_reo_cons_idx(h, tx);
		node->last_reo2ppe_cons_idx = tx;
	}
	ok = true;
out:
	spin_unlock_bh(&node->index_lock);
	return ok;
}
EXPORT_SYMBOL(ppe_ds_wlan_sync);

static enum hrtimer_restart ppe_ds_timer(struct hrtimer *timer)
{
	struct ppe_ds *node = container_of(timer, struct ppe_ds, timer);

	if (!READ_ONCE(node->timer_enabled))
		return HRTIMER_NORESTART;
	ppe_ds_wlan_sync(&node->wlan_handle);
	hrtimer_forward_now(timer, ns_to_ktime(IDX_MGMT_PERIOD));
	return HRTIMER_RESTART;
}

/*
 * ppe_ds_ppe2tcl_ds_wlan_handle_intr()
 *	PPE-DS PPE2TCL IRQ Tx processing API
 *
 * This is an interrupt handler for PPE2TCL ring.
 * Gets trggered periodically at configured time.
 *
 */
int ppe_ds_ppe2tcl_wlan_handle_intr(void *ctxt)
{
	uint32_t cons_idx, prod_idx, move;
	struct ppe_ds *node = (struct ppe_ds *)ctxt;
	ppe_ds_wlan_handle_t *wlan_handle = &node->wlan_handle;
	nss_dp_ppeds_handle_t *edma_handle = node->edma_handle;
	struct nss_dp_ppeds_ops *dp_ops = node->dp_ops;

	if (!READ_ONCE(node->en_process_irq) || edma_handle->polling_for_idx_update) {
		if (node->umac_reset_inprogress) {
			node->wlan_ops->enable_tx_consume_intr(wlan_handle,
							       false);
		}
		return 0;
	}

	prod_idx = dp_ops->get_rx_prod_idx(edma_handle);
	cons_idx = node->wlan_ops->get_tcl_cons_idx(wlan_handle);
	if (unlikely(prod_idx >= edma_handle->ppe2tcl_num_desc || cons_idx >= edma_handle->ppe2tcl_num_desc))
		return -ERANGE;

	/*
	 * Move Consumer Index
	 */
	dp_ops->set_rx_cons_idx(edma_handle, cons_idx);
	if (unlikely(prod_idx == cons_idx)) {
		/* Disable the wlan interrupt */
		node->wlan_ops->enable_tx_consume_intr(wlan_handle, false);
		/* Enable the edma interrupt */
		dp_ops->enable_rx_reap_intr(edma_handle);
	} else {
		uint32_t ppe2tcl_ring_size = edma_handle->ppe2tcl_num_desc;

		move = (prod_idx - cons_idx  + ppe2tcl_ring_size) &
				(ppe2tcl_ring_size - 1);
		atomic64_add(move, &ppe_ds_node_stats[node->hw_node_id].tx_pkts);
		/*
		 * Move Producer Idx
		 */
		node->wlan_ops->set_tcl_prod_idx(wlan_handle, prod_idx);
	}

	return 0;
}
EXPORT_SYMBOL(ppe_ds_ppe2tcl_wlan_handle_intr);

/*
 * ppe_ds_reo2ppe_wlan_handle_intr()
 *	PPE-DS REO2PPE IRQ Rx processing API
 *
 * This is an interrupt handler for REO2PPE ring.
 * Gets trggered periodically at configured time,
 * whenever the head pointer moves.
 *
 */
int ppe_ds_reo2ppe_wlan_handle_intr(void *ctxt)
{
	uint16_t cons_idx, prod_idx, move;
	struct ppe_ds *node = (struct ppe_ds *)ctxt;
	ppe_ds_wlan_handle_t *wlan_handle = &node->wlan_handle;
	nss_dp_ppeds_handle_t *edma_handle = node->edma_handle;
	uint32_t reo2ppe_size = edma_handle->reo2ppe_num_desc;
	struct nss_dp_ppeds_ops *dp_ops = node->dp_ops;

	if (!READ_ONCE(node->en_process_irq) || edma_handle->polling_for_idx_update) {
		return 0;
	}

	/*
	 * Move producer index for UL
	 */
	prod_idx = node->wlan_ops->get_reo_prod_idx(wlan_handle);
	cons_idx = dp_ops->get_tx_cons_idx(edma_handle);
	if (unlikely(prod_idx >= reo2ppe_size || cons_idx >= reo2ppe_size))
		return -ERANGE;
	move = (prod_idx - cons_idx  + reo2ppe_size) & (reo2ppe_size - 1);
	if (move > 0) {
		dp_ops->set_tx_prod_idx(edma_handle, prod_idx);
	}

	/*
	 * Move consumer index for UL
	 */
	if (cons_idx != node->last_reo2ppe_cons_idx) {
		node->wlan_ops->set_reo_cons_idx(wlan_handle, cons_idx);
		node->last_reo2ppe_cons_idx = cons_idx;
	}
	atomic64_add(move, &ppe_ds_node_stats[node->hw_node_id].rx_pkts);

	return 0;
}
EXPORT_SYMBOL(ppe_ds_reo2ppe_wlan_handle_intr);

static void ppe_ds_enable_wlan_intr(nss_dp_ppeds_handle_t *edma_handle,
					bool enable)
{
	struct ppe_ds *node = nss_dp_ppeds_priv(edma_handle);
	ppe_ds_wlan_handle_t *wlan_handle = &node->wlan_handle;

	node->wlan_ops->enable_tx_consume_intr(wlan_handle, enable);
}

void *ppe_ds_wlan_get_intr_ctxt(ppe_ds_wlan_handle_t *wlan_handle)
{
	struct ppe_ds *node = container_of(wlan_handle, struct ppe_ds,
			wlan_handle);

	return (void *)node;
}
EXPORT_SYMBOL(ppe_ds_wlan_get_intr_ctxt);

/*
 * ppe_ds_wlan_service_status_update()
 *	Umac reset service update.
 */
void ppe_ds_wlan_service_status_update(ppe_ds_wlan_handle_t *wlan_handle, bool enable)
{
	struct ppe_ds *node = container_of(wlan_handle, struct ppe_ds,
			wlan_handle);
	nss_dp_ppeds_handle_t *edma_handle = node->edma_handle;
	struct nss_dp_ppeds_ops *dp_ops = node->dp_ops;

	if (!dp_ops || !dp_ops->service_status_update) {
		ppe_ds_err("NULL service status update API\n");
		return;
	}

	dp_ops->service_status_update(edma_handle, enable);
}
EXPORT_SYMBOL(ppe_ds_wlan_service_status_update);

/*
 * ppe_ds_get_cur_prod_cons_ring_idx()
 *	Get the current EDMA producer and consumer ring indices
 */
static bool ppe_ds_get_cur_prod_cons_ring_idx(ppe_ds_wlan_handle_t *wlan_handle, struct ppe_ds_wlan_reg_info *reg_info)
{
	struct ppe_ds *node = container_of(wlan_handle, struct ppe_ds, wlan_handle);
	nss_dp_ppeds_handle_t *edma_handle = node->edma_handle;
	struct nss_dp_ppeds_ops *dp_ops = node->dp_ops;

	u16 fill = dp_ops->get_rxfill_cons_idx(edma_handle);

	reg_info->reo2ppe_start_idx = dp_ops->get_tx_cons_idx(edma_handle);
	reg_info->ppe2tcl_start_idx = dp_ops->get_rx_prod_idx(edma_handle);
	if (reg_info->reo2ppe_start_idx >= edma_handle->reo2ppe_num_desc ||
	    reg_info->ppe2tcl_start_idx >= edma_handle->ppe2tcl_num_desc ||
	    fill >= edma_handle->ppe2tcl_rxfill_num_desc)
		return false;

	dp_ops->set_tx_prod_idx(edma_handle, reg_info->reo2ppe_start_idx);
	dp_ops->set_rx_cons_idx(edma_handle, reg_info->ppe2tcl_start_idx);
	dp_ops->set_rxfill_prod_idx(edma_handle, fill);
	node->last_reo2ppe_cons_idx = reg_info->reo2ppe_start_idx;
	node->last_edma_tx_prod_idx = reg_info->reo2ppe_start_idx;
	node->last_edma_rx_cons_idx = reg_info->ppe2tcl_start_idx;
	node->last_rx_prod_idx = reg_info->ppe2tcl_start_idx;
	reg_info->ppe_ds_int_mode_enabled = !edma_handle->polling_for_idx_update;
	return true;
}

/*
 * ppe_ds_wlan_rx()
 *	PPE-DS REO2PPE Rx processing API
 */
void ppe_ds_wlan_rx(ppe_ds_wlan_handle_t *wlan_handle, uint16_t reo_prod_idx)
{
	struct ppe_ds *node = container_of(wlan_handle, struct ppe_ds, wlan_handle);
	struct ppe_ds_node_config *node_cfg = &(ppe_ds_node_cfg[node->node_cfg_idx]);
	nss_dp_ppeds_handle_t *edma_handle = node->edma_handle;
	struct nss_dp_ppeds_ops *dp_ops = node->dp_ops;

	read_lock_bh(&node_cfg->lock);
	if(node_cfg->node_state != PPE_DS_NODE_STATE_START_DONE) {
		ppe_ds_err("Invalid node state: %d, PPE-DS REO2PPE processing API failed\n",
				node_cfg->node_state);
		read_unlock_bh(&node_cfg->lock);
		return;
	}
	read_unlock_bh(&node_cfg->lock);

	if (!dp_ops || !dp_ops->set_tx_prod_idx) {
		ppe_ds_err("NULL EDMA operation in REO2PPE processing API\n");
		return;
	}

	dp_ops->set_tx_prod_idx(edma_handle, reo_prod_idx);
}
EXPORT_SYMBOL(ppe_ds_wlan_rx);

/*
 * ppe_ds_wlan_vp_free()
 *	PPE-DS WLAN VP free API
 */
ppe_vp_status_t ppe_ds_wlan_vp_free(ppe_ds_wlan_handle_t *wlan_handle, ppe_vp_num_t vp_num)
{
	return ppe_vp_free(vp_num);
}
EXPORT_SYMBOL(ppe_ds_wlan_vp_free);

/*
 * ppe_ds_wlan_vp_alloc()
 *	PPE-DS WLAN VP alloc API
 */
ppe_vp_num_t ppe_ds_wlan_vp_alloc(ppe_ds_wlan_handle_t *wlan_handle, struct net_device *dev, struct ppe_vp_ai *vpai)
{
	uint32_t ppe_queue_start;
	struct ppe_ds *node;
	struct ppe_ds_node_config *node_cfg;
	nss_dp_ppeds_handle_t *edma_handle;
	struct nss_dp_ppeds_ops *dp_ops;

	if (!dev || !vpai)
		return -1;

	if ((!wlan_handle) && (vpai->net_dev_flags != PPE_VP_NET_DEV_FLAG_IS_MLD)) {
		ppe_ds_err("wlan_handle is NULL for non MLD VP\n");
		return -1;
	}

	if (vpai->net_dev_flags == PPE_VP_NET_DEV_FLAG_IS_MLD) {
		ppe_ds_info("MLD VP so skipping node to queue mapping\n");
		goto vp_alloc;
	}

	node = container_of(wlan_handle, struct ppe_ds, wlan_handle);
	dp_ops = node->dp_ops;
	if (!dp_ops || !dp_ops->get_queues) {
		ppe_ds_err("NULL EDMA operation, in PPE-DS VP alloc API\n");
		return -1;
	}

	node_cfg = &(ppe_ds_node_cfg[node->node_cfg_idx]);
	edma_handle = node->edma_handle;

	read_lock_bh(&node_cfg->lock);
	if(node_cfg->node_state != PPE_DS_NODE_STATE_START_DONE) {
		ppe_ds_err("Invalid node state: %d, PPE-DS vp alloc failed\n",
				node_cfg->node_state);
		read_unlock_bh(&node_cfg->lock);
		return -1;
	}
	read_unlock_bh(&node_cfg->lock);

	if (!dp_ops->get_queues(edma_handle, &ppe_queue_start))
		return -1;
	ppe_ds_info("%px: PPE-DS node mapped start queue-id: %d", node, ppe_queue_start);

	vpai->queue_num = ppe_queue_start;
vp_alloc:
	vpai->xmit_port = PPE_DRV_PORT_CPU;

	return ppe_vp_alloc(dev, vpai);
}
EXPORT_SYMBOL(ppe_ds_wlan_vp_alloc);

/*
 * ppe_ds_wlan_get_node_id()
 *	PPE-DS WLAN get node id API
 *	This API is called only in case of MLO
 */
uint32_t ppe_ds_wlan_get_node_id(ppe_ds_wlan_handle_t *wlan_handle)
{
	struct ppe_ds *node;
	struct ppe_ds_node_config *node_cfg;

	if (!wlan_handle) {
		ppe_ds_err("wlan_handle is NULL\n");
		return PPE_VP_DS_INVALID_NODE_ID;
	}

	node = container_of(wlan_handle, struct ppe_ds, wlan_handle);
	node_cfg = &(ppe_ds_node_cfg[node->node_cfg_idx]);

	read_lock_bh(&node_cfg->lock);
	if(node_cfg->node_state != PPE_DS_NODE_STATE_START_DONE) {
		ppe_ds_err("Invalid node state: %d, PPE-DS wlan get node id failed\n",
				node_cfg->node_state);
		read_unlock_bh(&node_cfg->lock);
		return PPE_VP_DS_INVALID_NODE_ID;
	}

	read_unlock_bh(&node_cfg->lock);

	ppe_ds_info("node id of the wlan_handle %d\n", node->hw_node_id);

	return node->hw_node_id;
}
EXPORT_SYMBOL(ppe_ds_wlan_get_node_id);

/* The WLAN caller serializes the instance lifecycle in process context.
 * Datapath consumers query the published state without holding driver locks
 * across a potentially sleeping registration or shutdown. */
static bool ppe_ds_transition(struct ppe_ds *node, ppe_ds_node_state_t from,
			      ppe_ds_node_state_t to)
{
	struct ppe_ds_node_config *cfg = &ppe_ds_node_cfg[node->node_cfg_idx];
	bool ok;

	write_lock_bh(&cfg->lock);
	ok = cfg->node_state == from;
	if (ok)
		cfg->node_state = to;
	write_unlock_bh(&cfg->lock);
	return ok;
}

bool ppe_ds_wlan_set_poll_mode(ppe_ds_wlan_handle_t *h, bool enable)
{
	struct ppe_ds *node;
	struct ppe_ds_node_config *cfg;
	bool ok;

	if (!h)
		return false;
	node = container_of(h, struct ppe_ds, wlan_handle);
	cfg = &ppe_ds_node_cfg[node->node_cfg_idx];
	write_lock_bh(&cfg->lock);
	ok = cfg->node_state == PPE_DS_NODE_STATE_ALLOC;
	if (ok) {
		node->poll_override = true;
		node->polling = enable;
	}
	write_unlock_bh(&cfg->lock);
	return ok;
}
EXPORT_SYMBOL(ppe_ds_wlan_set_poll_mode);

bool ppe_ds_wlan_set_buffer_geometry(ppe_ds_wlan_handle_t *h, u32 size, u16 count)
{
	struct ppe_ds *node;
	struct ppe_ds_node_config *cfg;
	bool ok;

	if (!h || count < 128 || !is_power_of_2(count))
		return false;
	node = container_of(h, struct ppe_ds, wlan_handle);
	cfg = &ppe_ds_node_cfg[node->node_cfg_idx];
	write_lock_bh(&cfg->lock);
	ok = cfg->node_state == PPE_DS_NODE_STATE_ALLOC &&
	     nss_dp_ppeds_set_buffer_size(node->edma_handle, size);
	if (ok)
		node->client_fill_count = count;
	write_unlock_bh(&cfg->lock);
	return ok;
}
EXPORT_SYMBOL(ppe_ds_wlan_set_buffer_geometry);

bool ppe_ds_wlan_get_queue(ppe_ds_wlan_handle_t *h, u32 *qid)
{
	struct ppe_ds *node;

	if (!h || !qid)
		return false;
	node = container_of(h, struct ppe_ds, wlan_handle);
	return READ_ONCE(node->en_process_irq) && node->dp_ops->get_queues(node->edma_handle, qid);
}
EXPORT_SYMBOL(ppe_ds_wlan_get_queue);

bool ppe_ds_wlan_refill_ready(ppe_ds_wlan_handle_t *h)
{
	struct ppe_ds *node;

	if (!h)
		return false;
	node = container_of(h, struct ppe_ds, wlan_handle);
	return READ_ONCE(node->en_process_irq) && nss_dp_ppeds_refill_ready(node->edma_handle);
}
EXPORT_SYMBOL(ppe_ds_wlan_refill_ready);

bool ppe_ds_wlan_is_stopped(ppe_ds_wlan_handle_t *h)
{
	struct ppe_ds *node;
	struct ppe_ds_node_config *cfg;
	ppe_ds_node_state_t state;

	if (!h)
		return false;
	node = container_of(h, struct ppe_ds, wlan_handle);
	cfg = &ppe_ds_node_cfg[node->node_cfg_idx];
	read_lock_bh(&cfg->lock);
	state = cfg->node_state;
	read_unlock_bh(&cfg->lock);
	return (state == PPE_DS_NODE_STATE_ALLOC || state == PPE_DS_NODE_STATE_REG_DONE ||
		state == PPE_DS_NODE_STATE_STOP_DONE) && nss_dp_ppeds_can_free(node->edma_handle);
}
EXPORT_SYMBOL(ppe_ds_wlan_is_stopped);

bool ppe_ds_wlan_inst_register(ppe_ds_wlan_handle_t *h, struct ppe_ds_wlan_reg_info *info)
{
	struct ppe_ds *node;
	nss_dp_ppeds_handle_t *edma;
	bool restart, ok;
	u32 fill, cmpl, budget, threshold;

	if (!h || !info)
		return false;
	node = container_of(h, struct ppe_ds, wlan_handle);
	edma = node->edma_handle;
	restart = ppe_ds_transition(node, PPE_DS_NODE_STATE_STOP_DONE, PPE_DS_NODE_STATE_REG_IN_PROG);
	if (restart) {
		/* Re-registration reuses the same mappings. To replace either
		 * ring, the caller must free and allocate a new instance. */
		ok = edma->ppe2tcl_ba == info->ppe2tcl_ba && edma->reo2ppe_ba == info->reo2ppe_ba &&
		     edma->ppe2tcl_num_desc == info->ppe2tcl_num_desc &&
		     edma->reo2ppe_num_desc == info->reo2ppe_num_desc &&
		     ppe_ds_get_cur_prod_cons_ring_idx(h, info);
		ppe_ds_transition(node, PPE_DS_NODE_STATE_REG_IN_PROG,
				  ok ? PPE_DS_NODE_STATE_REG_DONE : PPE_DS_NODE_STATE_STOP_DONE);
		return ok;
	}
	if (!ppe_ds_transition(node, PPE_DS_NODE_STATE_ALLOC, PPE_DS_NODE_STATE_REG_IN_PROG))
		return false;
	edma->polling_for_idx_update = node->poll_override ? node->polling : !!READ_ONCE(polling_for_idx_update);
	if (edma->polling_for_idx_update) {
		switch (node->hw_node_id) {
		case 0: node->timer_cpu = READ_ONCE(cpu_mask_2g); break;
		case 1: node->timer_cpu = READ_ONCE(cpu_mask_6g); break;
		case 2: node->timer_cpu = READ_ONCE(cpu_mask_5g_hi); break;
		default: node->timer_cpu = READ_ONCE(cpu_mask_5g_lo); break;
		}
		hrtimer_init(&node->timer, CLOCK_MONOTONIC, HRTIMER_MODE_REL_SOFT);
		node->timer.function = ppe_ds_timer;
	}

	edma->ppe2tcl_ba = info->ppe2tcl_ba;
	edma->reo2ppe_ba = info->reo2ppe_ba;
	edma->ppe2tcl_num_desc = info->ppe2tcl_num_desc;
	edma->reo2ppe_num_desc = info->reo2ppe_num_desc;
	fill = READ_ONCE(ppe2tcl_rxfill_num_desc);
	cmpl = READ_ONCE(reo2ppe_txcmpl_num_desc);
	threshold = READ_ONCE(rxfill_low_threshold);
	budget = READ_ONCE(txcmpl_budget);
	if (!is_power_of_2(fill) || fill < PPE_DS_RXFILL_NUM_DESC_MIN || fill > U16_MAX)
		fill = PPE_DS_RXFILL_NUM_DESC_DEF;
	if (!is_power_of_2(cmpl) || cmpl < PPE_DS_TXCMPL_NUM_DESC_MIN || cmpl > U16_MAX)
		cmpl = PPE_DS_TXCMPL_NUM_DESC_DEF;
	if (node->client_fill_count)
		fill = node->client_fill_count;
	edma->ppe2tcl_rxfill_num_desc = fill;
	edma->reo2ppe_txcmpl_num_desc = cmpl;
	edma->eth_rxfill_low_thr = threshold && threshold < fill ? threshold : fill >> 3;
	edma->eth_txcomp_budget = budget >= PPE_DS_TXCMPL_MIN_BUDGET && budget <= cmpl ?
				  budget : PPE_DS_TXCMPL_DEF_BUDGET;
	if (!node->dp_ops->reg(edma)) {
		ppe_ds_transition(node, PPE_DS_NODE_STATE_REG_IN_PROG, PPE_DS_NODE_STATE_ALLOC);
		return false;
	}
	ok = ppe_ds_get_cur_prod_cons_ring_idx(h, info);
	/* A registered but invalid hardware cursor is never startable.
	 * STOP_DONE is safe to free, or to retry reading the same rings. */
	ppe_ds_transition(node, PPE_DS_NODE_STATE_REG_IN_PROG,
			  ok ? PPE_DS_NODE_STATE_REG_DONE : PPE_DS_NODE_STATE_STOP_DONE);
	return ok;
}
EXPORT_SYMBOL(ppe_ds_wlan_inst_register);

void ppe_ds_wlan_instance_stop(ppe_ds_wlan_handle_t *h, struct ppe_ds_wlan_ctx_info_handle *info)
{
	struct nss_ppe_ds_ctx_info_handle ctx = { };
	struct ppe_ds *node;

	if (!h)
		return;
	node = container_of(h, struct ppe_ds, wlan_handle);
	if (!ppe_ds_transition(node, PPE_DS_NODE_STATE_START_DONE, PPE_DS_NODE_STATE_STOP_IN_PROG))
		return;
	if (info)
		ctx.umac_reset_inprogress = info->umac_reset_inprogress;
	spin_lock_bh(&node->index_lock);
	node->umac_reset_inprogress = ctx.umac_reset_inprogress;
	WRITE_ONCE(node->en_process_irq, false);
	WRITE_ONCE(node->timer_enabled, false);
	spin_unlock_bh(&node->index_lock);
	if (node->edma_handle->polling_for_idx_update)
		hrtimer_cancel(&node->timer);
	node->dp_ops->stop(node->edma_handle, !node->edma_handle->polling_for_idx_update, &ctx);
	if (!node->edma_handle->polling_for_idx_update)
		node->wlan_ops->enable_tx_consume_intr(h, false);
	if (nss_dp_ppeds_can_free(node->edma_handle))
		ppe_ds_transition(node, PPE_DS_NODE_STATE_STOP_IN_PROG, PPE_DS_NODE_STATE_STOP_DONE);
}
EXPORT_SYMBOL(ppe_ds_wlan_instance_stop);

void ppe_ds_wlan_inst_stop(ppe_ds_wlan_handle_t *h)
{
	ppe_ds_wlan_instance_stop(h, NULL);
}
EXPORT_SYMBOL(ppe_ds_wlan_inst_stop);

int ppe_ds_wlan_instance_start(ppe_ds_wlan_handle_t *h, struct ppe_ds_wlan_ctx_info_handle *info)
{
	struct nss_ppe_ds_ctx_info_handle ctx = { };
	struct ppe_ds *node;
	nss_dp_ppeds_handle_t *edma;
	int ret;

	if (!h)
		return -EINVAL;
	node = container_of(h, struct ppe_ds, wlan_handle);
	edma = node->edma_handle;
	if (!ppe_ds_transition(node, PPE_DS_NODE_STATE_REG_DONE, PPE_DS_NODE_STATE_START_IN_PROG))
		return -EINVAL;
	if (info)
		ctx.umac_reset_inprogress = info->umac_reset_inprogress;
	node->dp_ops->refill(edma, edma->ppe2tcl_rxfill_num_desc - 1);
	ret = node->dp_ops->start(edma, !edma->polling_for_idx_update, &ctx);
	if (ret) {
		ppe_ds_transition(node, PPE_DS_NODE_STATE_START_IN_PROG, PPE_DS_NODE_STATE_REG_DONE);
		return ret;
	}
	node->umac_reset_inprogress = 0;
	ppe_ds_transition(node, PPE_DS_NODE_STATE_START_IN_PROG, PPE_DS_NODE_STATE_START_DONE);
	WRITE_ONCE(node->en_process_irq, true);
	if (edma->polling_for_idx_update) {
		WRITE_ONCE(node->timer_enabled, true);
		ppe_ds_timer_start(node);
	} else {
		node->dp_ops->enable_rx_reap_intr(edma);
	}
	return 0;
}
EXPORT_SYMBOL(ppe_ds_wlan_instance_start);

int ppe_ds_wlan_inst_start(ppe_ds_wlan_handle_t *h)
{
	return ppe_ds_wlan_instance_start(h, NULL);
}
EXPORT_SYMBOL(ppe_ds_wlan_inst_start);

void ppe_ds_wlan_inst_free(ppe_ds_wlan_handle_t *h)
{
	struct ppe_ds *node;
	struct ppe_ds_node_config *cfg;

	if (!ppe_ds_wlan_is_stopped(h))
		return;
	node = container_of(h, struct ppe_ds, wlan_handle);
	cfg = &ppe_ds_node_cfg[node->node_cfg_idx];
	write_lock_bh(&cfg->lock);
	if (cfg->node_state != PPE_DS_NODE_STATE_ALLOC &&
	    cfg->node_state != PPE_DS_NODE_STATE_REG_DONE &&
	    cfg->node_state != PPE_DS_NODE_STATE_STOP_DONE) {
		write_unlock_bh(&cfg->lock);
		return;
	}
	cfg->node_state = PPE_DS_NODE_STATE_FREE_IN_PROG;
	write_unlock_bh(&cfg->lock);
	node->dp_ops->free(node->edma_handle);
	/* 'node' is part of the just released EDMA private area. */
	write_lock_bh(&cfg->lock);
	cfg->node_state = PPE_DS_NODE_STATE_AVAIL;
	write_unlock_bh(&cfg->lock);
}
EXPORT_SYMBOL(ppe_ds_wlan_inst_free);

static const struct nss_dp_ppeds_cb edma_ops =
{
	.rx = ppe_ds_ppe2tcl_rx,
	.rx_fill = ppe_ds_ppe2tcl_fill,
	.rx_release = ppe_ds_ppe2tcl_rel,
	.tx_cmpl = ppe_ds_reo2ppe_tx_cmpl,
	.enable_wlan_intr = ppe_ds_enable_wlan_intr,
	.notify_napi_done = ppe_ds_notify_napi_done,
};

/*
 * ppe_ds_wlan_inst_alloc()
 *	PPE-DS WLAN instance allocation API
 */
ppe_ds_wlan_handle_t *ppe_ds_wlan_inst_alloc(struct ppe_ds_wlan_ops *ops, size_t priv_size)
{
	struct ppe_ds *node;
	nss_dp_ppeds_handle_t *edma_handle;
	size_t size;
	struct nss_dp_ppeds_ops *dp_ops = NULL;
	uint32_t i;

	static_assert(offsetof(struct ppe_ds, wlan_handle.priv) % NETDEV_ALIGN == 0);
	static_assert(sizeof(struct ppe_ds_wlan_txdesc_elem) == sizeof(struct nss_dp_ppeds_rx_fill_elem));
	static_assert(sizeof(struct ppe_ds_wlan_rxdesc_elem) == sizeof(struct nss_dp_ppeds_tx_cmpl_elem));
	if (check_add_overflow(priv_size, sizeof(struct ppe_ds), &size))
		return NULL;

	if (!ops || !ops->get_tx_desc_many || !ops->release_tx_desc_single ||
	    !ops->set_tcl_prod_idx || !ops->set_reo_cons_idx ||
	    !ops->get_tcl_cons_idx || !ops->get_reo_prod_idx ||
	    !ops->release_rx_desc || !ops->enable_tx_consume_intr ||
	    !ops->notify_napi_done) {
		ppe_ds_err("Missing PPE-DS WLAN callbacks\n");
		return NULL;
	}

	dp_ops = nss_dp_ppeds_get_ops();
	if (!dp_ops || !dp_ops->alloc || !dp_ops->reg || !dp_ops->free ||
	    !dp_ops->start || !dp_ops->stop || !dp_ops->refill || !dp_ops->get_queues ||
	    !dp_ops->get_tx_cons_idx || !dp_ops->get_rx_prod_idx ||
	    !dp_ops->set_tx_prod_idx || !dp_ops->set_rx_cons_idx ||
	    !dp_ops->get_rxfill_cons_idx || !dp_ops->set_rxfill_prod_idx ||
	    !dp_ops->enable_rx_reap_intr) {
		printk("NULL EDMA operation in PPE-DS alloc API\n");
		return NULL;
	}

	for (i = 0; i < PPE_DS_MAX_NODE; i++) {
		write_lock_bh(&ppe_ds_node_cfg[i].lock);
		if (ppe_ds_node_cfg[i].node_state != PPE_DS_NODE_STATE_AVAIL) {
			write_unlock_bh(&ppe_ds_node_cfg[i].lock);
			continue;
		}
		break;
	}

	if(i == PPE_DS_MAX_NODE) {
		printk("Could not get a free PPE-DS node entry\n");
		return NULL;
	}

	ppe_ds_node_cfg[i].node_state = PPE_DS_NODE_STATE_NOT_AVAIL;
	write_unlock_bh(&ppe_ds_node_cfg[i].lock);

	edma_handle = dp_ops->alloc(&edma_ops, size);
	if (!edma_handle) {
		write_lock_bh(&ppe_ds_node_cfg[i].lock);
		ppe_ds_node_cfg[i].node_state = PPE_DS_NODE_STATE_AVAIL;
		write_unlock_bh(&ppe_ds_node_cfg[i].lock);
		printk("Failed to get edma handle. alloc size requested: %zu\n", size);
		return NULL;
	}

	node = (struct ppe_ds *)nss_dp_ppeds_priv(edma_handle);
	node->wlan_ops = ops;
	node->dp_ops = dp_ops;
	node->edma_handle = edma_handle;
	node->node_cfg_idx = i;
	node->hw_node_id = nss_dp_ppeds_node_id(edma_handle);
	spin_lock_init(&node->index_lock);
	node->en_process_irq = false;
	node->umac_reset_inprogress = 0;

	write_lock_bh(&ppe_ds_node_cfg[i].lock);
	ppe_ds_node_cfg[i].node_state = PPE_DS_NODE_STATE_ALLOC;
	write_unlock_bh(&ppe_ds_node_cfg[i].lock);

	ppe_ds_info("PPE-DS allocated node %u\n", node->hw_node_id);
	return &node->wlan_handle;
}
EXPORT_SYMBOL(ppe_ds_wlan_inst_alloc);
