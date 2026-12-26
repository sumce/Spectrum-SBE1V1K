/*
 * Copyright (c) 2022-2024 Qualcomm Innovation Center, Inc. All rights reserved.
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

#include <asm/cacheflush.h>
#include <linux/irq.h>
#include <linux/iopoll.h>
#include <linux/overflow.h>
#include "edma.h"
#include "edma_regs.h"
#include "edma_debug.h"
#include "nss_dp_dev.h"
#include "edma_cfg_rx.h"
#include "edma_cfg_tx.h"
#include <ppe_drv.h>

static char edma_ppeds_txcmpl_irq_name[EDMA_PPEDS_MAX_NODES][EDMA_IRQ_NAME_SIZE];
static char edma_ppeds_rxdesc_irq_name[EDMA_PPEDS_MAX_NODES][EDMA_IRQ_NAME_SIZE];
static char edma_ppeds_rxfill_irq_name[EDMA_PPEDS_MAX_NODES][EDMA_IRQ_NAME_SIZE];

/* PPE and EDMA share the lower 32 bits of the IPQ9574 DMA aperture.
 * The WLAN driver owns both primary rings. Never convert a client's DMA
 * address back to a CPU VA or zero a ring from this driver.
 */
static bool ppeds_dma_valid(dma_addr_t addr, size_t len)
{
	return addr && addr <= U32_MAX && len && len - 1 <= U32_MAX - addr;
}

static bool ppeds_ring_valid(dma_addr_t addr, u32 count)
{
	return is_power_of_2(count) && count >= 128 && count <= U16_MAX &&
		IS_ALIGNED(addr, sizeof(u32)) && ppeds_dma_valid(addr, count * 32);
}

/* Multiple WLAN radios share packed ring-mapping registers. */
static DEFINE_MUTEX(ppeds_cfg_lock);

static int edma_ppeds_rx_fill_ring_alloc(struct edma_rxfill_ring *rxfill_ring)
{
	/*
	 * Allocate RxFill ring descriptors
	 */
	rxfill_ring->desc = dma_alloc_coherent(&edma_gbl_ctx.pdev->dev,
				(sizeof(struct edma_rxfill_desc) * rxfill_ring->count),
				&rxfill_ring->dma, GFP_KERNEL | __GFP_ZERO);
	if (!rxfill_ring->desc) {
		edma_err("Descriptor alloc for RXFILL ring %u failed\n",
							rxfill_ring->ring_id);
		return -ENOMEM;
	}

	return 0;
}

/*
 * edma_ppeds_rx_fill_ring_free()
 *	API to free Rxfill ring for PPE-DS node
 */
static void edma_ppeds_rx_fill_ring_free(struct edma_rxfill_ring *rxfill_ring)
{
	/*
	 * Free RXFILL ring descriptors
	 */
	dma_free_coherent(&edma_gbl_ctx.pdev->dev,
			(sizeof(struct edma_rxfill_desc) * rxfill_ring->count),
			rxfill_ring->desc, rxfill_ring->dma);
	rxfill_ring->desc = NULL;
	rxfill_ring->dma = (dma_addr_t)0;
}

/*
 * edma_ppeds_rx_secondary_alloc()
 *	API to allocate secondary Rx ring for PPE-DS node
 */
static int edma_ppeds_rx_secondary_alloc(struct edma_rxdesc_ring *ring)
{
	ring->sdesc = dma_alloc_coherent(&edma_gbl_ctx.pdev->dev,
			sizeof(struct edma_rxdesc_sec_desc) * ring->count, &ring->sdma,
			GFP_KERNEL | __GFP_ZERO);
	return ring->sdesc ? 0 : -ENOMEM;
}

/*
 * edma_ppeds_tx_cmpl_ring_alloc()
 *	API to allocate Tx complete ring for PPE-DS node
 */
static int edma_ppeds_tx_cmpl_ring_alloc(struct edma_txcmpl_ring *txcmpl_ring)
{
	txcmpl_ring->desc = dma_alloc_coherent(&edma_gbl_ctx.pdev->dev,
				(sizeof(struct edma_txcmpl_desc) *  txcmpl_ring->count),
				&txcmpl_ring->dma, GFP_KERNEL | __GFP_ZERO);
	if (!txcmpl_ring->desc) {
		edma_err("Descriptor alloc for TXCMPL ring %u failed\n",
				txcmpl_ring->id);
		return -ENOMEM;
	}

	return 0;
}

/*
 * edma_ppeds_tx_cmpl_ring_free()
 *	API to free Tx complete ring for PPE-DS node
 */
static void edma_ppeds_tx_cmpl_ring_free(struct edma_txcmpl_ring *txcmpl_ring)
{
	dma_free_coherent(&edma_gbl_ctx.pdev->dev,
			(sizeof(struct edma_txcmpl_desc) *  txcmpl_ring->count),
			txcmpl_ring->desc, txcmpl_ring->dma);
	txcmpl_ring->desc = NULL;
	txcmpl_ring->dma = (dma_addr_t)0;
}

/*
 * edma_ppeds_tx_secondary_alloc()
 *	API to allocate secondary Tx ring for PPE-DS node
 */
static int edma_ppeds_tx_secondary_alloc(struct edma_txdesc_ring *ring)
{
	ring->sdesc = dma_alloc_coherent(&edma_gbl_ctx.pdev->dev,
			sizeof(struct edma_sec_txdesc) * ring->count, &ring->sdma,
			GFP_KERNEL | __GFP_ZERO);
	return ring->sdesc ? 0 : -ENOMEM;
}

static void edma_ppeds_free_rings(struct edma_ppeds *node)
{
	struct device *dev = &edma_gbl_ctx.pdev->dev;

	if (node->tx_ring.sdesc)
		dma_free_coherent(dev, sizeof(*node->tx_ring.sdesc) * node->tx_ring.count,
				  node->tx_ring.sdesc, node->tx_ring.sdma);
	if (node->rx_ring.sdesc)
		dma_free_coherent(dev, sizeof(*node->rx_ring.sdesc) * node->rx_ring.count,
				  node->rx_ring.sdesc, node->rx_ring.sdma);
	node->rx_ring.sdesc = NULL;
	node->tx_ring.sdesc = NULL;
	if (node->txcmpl_ring.desc)
		edma_ppeds_tx_cmpl_ring_free(&node->txcmpl_ring);
	if (node->rxfill_ring.desc)
		edma_ppeds_rx_fill_ring_free(&node->rxfill_ring);
	kfree(node->ppeds_handle.tx_cmpl_arr);
	kfree(node->ppeds_handle.rx_fill_arr);
	node->ppeds_handle.tx_cmpl_arr = NULL;
	node->ppeds_handle.rx_fill_arr = NULL;
}

static uint32_t edma_ppeds_tx_complete(uint32_t work_to_do, struct edma_txcmpl_ring *txcmpl_ring)
{
	struct edma_ppeds *ppeds_node = container_of(txcmpl_ring, struct edma_ppeds, txcmpl_ring);
	nss_dp_ppeds_handle_t *ppeds_handle = &ppeds_node->ppeds_handle;
	struct edma_txcmpl_desc *txcmpl;
	uint32_t cons_idx, prod_idx, data, avail;
	uint16_t count;
	struct edma_gbl_ctx *egc = &edma_gbl_ctx;

	cons_idx = txcmpl_ring->cons_idx;

	/*
	 * Get TXCMPL ring producer index
	 */
	data = edma_reg_read(EDMA_REG_TXCMPL_PROD_IDX(txcmpl_ring->id));
	prod_idx = data & EDMA_TXCMPL_PROD_IDX_MASK;

	if (unlikely(!work_to_do || cons_idx >= txcmpl_ring->count ||
		     prod_idx >= txcmpl_ring->count))
		return 0;
	dma_rmb();
	avail = EDMA_DESC_AVAIL_COUNT(prod_idx, cons_idx, txcmpl_ring->count);
	if (!avail) {
		return 0;
	}

	if (unlikely(egc->enable_ring_util_stats)) {
		edma_update_ring_stats(avail, ppeds_node->txcmpl_ring.count,
				       &ppeds_node->txcmpl_ring.tx_cmpl_stats.ring_stats);
	}

	avail = min(avail, work_to_do);
	count = avail;

	txcmpl = EDMA_TXCMPL_DESC(txcmpl_ring, cons_idx);

	while (likely(avail--)) {
		ppeds_handle->tx_cmpl_arr[count - avail - 1].cookie = EDMA_TXCMPL_OPAQUE_GET(txcmpl);

		cons_idx = ((cons_idx + 1) & (txcmpl_ring->count - 1));
		txcmpl = EDMA_TXCMPL_DESC(txcmpl_ring, cons_idx);
	}

	mb(); /* Complete descriptor reads before returning credits. */
	txcmpl_ring->cons_idx = cons_idx;
	edma_reg_write(EDMA_REG_TXCMPL_CONS_IDX(txcmpl_ring->id), cons_idx);

	ppeds_node->ops->tx_cmpl(ppeds_handle, count);
	return count;
}

/*
 * edma_ppeds_txcomp_napi_poll()
 *	PPE-DS EDMA TX NAPI handler
 */
static int edma_ppeds_txcomp_napi_poll(struct napi_struct *napi, int budget)
{
	struct edma_txcmpl_ring *ring = container_of(napi, struct edma_txcmpl_ring, napi);
	struct edma_ppeds *node = container_of(ring, struct edma_ppeds, txcmpl_ring);
	unsigned long flags;
	int work;

	if (!budget)
		return 0;
	set_bit(EDMA_PPEDS_TXCOMP_NAPI_BIT, &node->service_running);
	edma_reg_read(EDMA_REG_TX_INT_STAT(ring->id));
	work = edma_ppeds_tx_complete(budget, ring);
	if (work == budget)
		return work;

	spin_lock_irqsave(&node->irq_lock, flags);
	clear_bit(EDMA_PPEDS_TXCOMP_NAPI_BIT, &node->service_running);
	if (napi_complete_done(napi, work) && node->running)
		edma_reg_write(EDMA_REG_TX_INT_MASK(ring->id), edma_gbl_ctx.txcmpl_intr_mask);
	spin_unlock_irqrestore(&node->irq_lock, flags);
	return work;
}

/* Delayed retry avoids an empty-ring interrupt storm or a NAPI busy loop
 * when the WLAN completion path hasn't returned buffers to the pool yet. */
static void edma_ppeds_refill_retry(struct work_struct *work)
{
	struct edma_ppeds *node = container_of(to_delayed_work(work), struct edma_ppeds, refill_retry);
	unsigned long flags;

	spin_lock_irqsave(&node->irq_lock, flags);
	if (node->running)
		napi_schedule(&node->rxfill_ring.napi);
	spin_unlock_irqrestore(&node->irq_lock, flags);
}

static void edma_ppeds_rx_alloc_buffer(struct edma_rxfill_ring *rxfill_ring, int alloc_count, struct nss_dp_ppeds_rx_fill_elem *rx_fill_arr,
		uint32_t headroom)
{
	struct edma_rxfill_desc *rxfill_desc;
	uint16_t prod_idx;
	uint16_t num_alloc = 0;
	uint32_t rx_alloc_size = rxfill_ring->alloc_size;
	uint32_t ring_size_mask = rxfill_ring->count -1 ;

	/*
	 * Get RXFILL ring producer index
	 */
	prod_idx = rxfill_ring->prod_idx;

	while (likely(alloc_count--)) {
		/*
		 * Get RXFILL descriptor
		 */
		rxfill_desc = EDMA_RXFILL_DESC(rxfill_ring, prod_idx);

		EDMA_RXFILL_BUFFER_ADDR_SET(rxfill_desc, rx_fill_arr[num_alloc].buff_addr);
		rxfill_desc->word2 = rx_fill_arr[num_alloc].opaque_lo;
		rxfill_desc->word3 = rx_fill_arr[num_alloc].opaque_hi;
		EDMA_RXFILL_PACKET_LEN_SET(rxfill_desc,
			((uint32_t)(rx_alloc_size - headroom)
			& EDMA_RXFILL_BUF_SIZE_MASK));

		prod_idx = (prod_idx + 1) & ring_size_mask;
		EDMA_RXFILL_ENDIAN_SET(rxfill_desc);
		num_alloc++;
	}

	if (likely(num_alloc)) {
		dma_wmb();
		edma_reg_write(EDMA_REG_RXFILL_PROD_IDX(rxfill_ring->ring_id),
								prod_idx);
		WRITE_ONCE(rxfill_ring->prod_idx, prod_idx);
	}
}

static u32 edma_ppeds_post(struct edma_ppeds *node, u32 limit)
{
	struct edma_rxfill_ring *ring = &node->rxfill_ring;
	nss_dp_ppeds_handle_t *handle = &node->ppeds_handle;
	u32 available, requested, count, cons, i;
	u32 len = ring->alloc_size - node->headroom;

	cons = edma_reg_read(EDMA_REG_RXFILL_CONS_IDX(ring->ring_id)) &
			EDMA_RXFILL_CONS_IDX_MASK;
	if (unlikely(cons >= ring->count || ring->prod_idx >= ring->count))
		return 0;
	available = (cons - ring->prod_idx - 1) & (ring->count - 1);
	if (unlikely(edma_gbl_ctx.enable_ring_util_stats))
		edma_update_ring_stats(available, ring->count, &ring->rx_fill_stats.ring_stats);
	requested = min(limit, available);
	if (!requested)
		return 0;
	count = node->ops->rx_fill(handle, requested, ring->alloc_size, node->headroom);
	if (WARN_ON_ONCE(count > requested))
		count = requested;
	for (i = 0; i < count; ) {
		struct nss_dp_ppeds_rx_fill_elem *e = &handle->rx_fill_arr[i];

		if (unlikely(!ppeds_dma_valid(e->buff_addr, len))) {
			node->ops->rx_release(handle, (u64)e->opaque_hi << 32 | e->opaque_lo);
			if (--count > i)
				*e = handle->rx_fill_arr[count];
		} else {
			i++;
		}
	}
	if (count)
		edma_ppeds_rx_alloc_buffer(ring, count, handle->rx_fill_arr, node->headroom);
	return count;
}

static int edma_ppeds_rxfill_napi_poll(struct napi_struct *napi, int budget)
{
	struct edma_rxfill_ring *ring = container_of(napi, struct edma_rxfill_ring, napi);
	struct edma_ppeds *node = container_of(ring, struct edma_ppeds, rxfill_ring);
	unsigned long flags;
	int work;

	if (!budget)
		return 0;
	edma_reg_read(EDMA_REG_RXFILL_INT_STAT(ring->ring_id));
	work = edma_ppeds_post(node, budget);
	if (work == budget)
		return work;

	spin_lock_irqsave(&node->irq_lock, flags);
	if (napi_complete_done(napi, work) && node->running) {
		u32 cons = edma_reg_read(EDMA_REG_RXFILL_CONS_IDX(ring->ring_id));
		if ((cons - ring->prod_idx - 1) & (ring->count - 1))
			schedule_delayed_work(&node->refill_retry, msecs_to_jiffies(10));
		else
			edma_reg_write(EDMA_REG_RXFILL_INT_MASK(ring->ring_id), EDMA_RXFILL_INT_MASK);
	}
	spin_unlock_irqrestore(&node->irq_lock, flags);
	return work;
}

/*
 * edma_ppeds_set_rx_mapping()
 *	API for PPE-DS EDMA Rx ring mapping
 */
static void edma_ppeds_set_rx_mapping(uint32_t rxfill_ring_id, uint32_t rx_ring_id, uint32_t ppe_qid,
		uint32_t num_ppe_queues)
{
	uint32_t reg, data;
	uint8_t start_reg_index = ppe_qid/EDMA_QID2RID_NUM_PER_REG;
	uint8_t start_qnum = ppe_qid - (start_reg_index * EDMA_QID2RID_NUM_PER_REG);

	/*
	 * Setup RxFill to Rx mapping.
	 */
	if ((rx_ring_id >= 0) && (rx_ring_id <= 9)) {
		reg = EDMA_REG_RXDESC2FILL_MAP_0;
	} else if ((rx_ring_id >= 10) && (rx_ring_id <= 19)) {
		reg = EDMA_REG_RXDESC2FILL_MAP_1;
	} else {
		reg = EDMA_REG_RXDESC2FILL_MAP_2;
	}

	data = edma_reg_read(reg);
	data &= ~(EDMA_RXDESC2FILL_MAP_RXDESC_MASK << ((rx_ring_id % 10) * 3));
	data |= (rxfill_ring_id &
			EDMA_RXDESC2FILL_MAP_RXDESC_MASK) <<
		((rx_ring_id % 10) * 3);
	edma_reg_write(reg, data);

	/*
	 * Setup PPE Queue to Rx Ring mapping.
	 */
	while (num_ppe_queues > 0) {
		data = edma_reg_read(EDMA_QID2RID_TABLE_MEM(start_reg_index));
		switch (start_qnum) {
		case 0:
			data &= (~EDMA_RX_RING_ID_QUEUE0_MASK);
			data |= EDMA_RX_RING_ID_QUEUE0_SET(rx_ring_id);
			num_ppe_queues--;
			if (num_ppe_queues == 0) {
				break;
			}
#if GCC_VERSION > 70500
			fallthrough;
#endif
			/* fall through */
		case 1:
			data &= (~EDMA_RX_RING_ID_QUEUE1_MASK);
			data |= EDMA_RX_RING_ID_QUEUE1_SET(rx_ring_id);
			num_ppe_queues--;
			if (num_ppe_queues == 0) {
				break;
			}
#if GCC_VERSION > 70500
			fallthrough;
#endif
			/* fall through */
		case 2:
			data &= (~EDMA_RX_RING_ID_QUEUE2_MASK);
			data |= EDMA_RX_RING_ID_QUEUE2_SET(rx_ring_id);
			num_ppe_queues--;
			if (num_ppe_queues == 0) {
				break;
			}
#if GCC_VERSION > 70500
			fallthrough;
#endif
			/* fall through */
		case 3:
			data &= (~EDMA_RX_RING_ID_QUEUE3_MASK);
			data |= EDMA_RX_RING_ID_QUEUE3_SET(rx_ring_id);
			num_ppe_queues--;
			if (num_ppe_queues == 0) {
				break;
			}
		}
		start_qnum = 0;
		edma_reg_write(EDMA_QID2RID_TABLE_MEM(start_reg_index), data);
		start_reg_index++;
	}

	edma_debug("PPE Queue %d mapped to EDMA ring %d", ppe_qid, rx_ring_id);
}

/*
 * edma_ppeds_set_tx_mapping()
 *	API for PPE-DS EDMA Tx ring mapping
 */
static void edma_ppeds_set_tx_mapping(uint32_t tx_ring_id, uint32_t txcmpl_ring_id)
{
	uint32_t reg, data;

	/*
	 * Setup TxDesc to TxComplete mapping.
	 */
	if ((tx_ring_id >= 0) && (tx_ring_id <= 5)) {
		reg = EDMA_REG_TXDESC2CMPL_MAP_0;
	} else if ((tx_ring_id >= 6) && (tx_ring_id <= 11)) {
		reg = EDMA_REG_TXDESC2CMPL_MAP_1;
	} else if ((tx_ring_id >= 12) && (tx_ring_id <= 17)) {
		reg = EDMA_REG_TXDESC2CMPL_MAP_2;
	} else if ((tx_ring_id >= 18) && (tx_ring_id <= 23)) {
		reg = EDMA_REG_TXDESC2CMPL_MAP_3;
	} else if ((tx_ring_id >= 24) && (tx_ring_id <= 29)) {
		reg = EDMA_REG_TXDESC2CMPL_MAP_4;
	} else {
		reg = EDMA_REG_TXDESC2CMPL_MAP_5;
	}

	data = edma_reg_read(reg);
	data &= ~((u32)EDMA_TXDESC2CMPL_MAP_TXDESC_MASK <<
		  ((tx_ring_id % EDMA_TXDESC2CMPL_MAP_NUM_IN_SINGLE_REG) *
		   EDMA_TXDESC2CMPL_MAP_TXDESC_ID_BIT_COUNT));
	data |= (txcmpl_ring_id & EDMA_TXDESC2CMPL_MAP_TXDESC_MASK) <<
		 ((tx_ring_id % EDMA_TXDESC2CMPL_MAP_NUM_IN_SINGLE_REG) *
		   EDMA_TXDESC2CMPL_MAP_TXDESC_ID_BIT_COUNT);
	edma_reg_write(reg, data);
}

/*
 * edma_ppeds_cfg_tx()
 *	API to configure PPE-DS EDMA Tx ring
 */
static void edma_ppeds_cfg_tx(struct edma_ppeds *ppeds_node)
{
	uint32_t tx_mod_timer;
	struct edma_txdesc_ring *txdesc_ring = &ppeds_node->tx_ring;
	struct edma_txcmpl_ring *txcmpl_ring = &ppeds_node->txcmpl_ring;

	/*
	 * Configure TXDESC ring
	 */
	edma_reg_write(EDMA_REG_TXDESC_BA(txdesc_ring->id),
			(uint32_t)(txdesc_ring->pdma &
				EDMA_RING_DMA_MASK));

	edma_reg_write(EDMA_REG_TXDESC_BA2(txdesc_ring->id),
			(uint32_t)(txdesc_ring->sdma &
				EDMA_RING_DMA_MASK));

	edma_reg_write(EDMA_REG_TXDESC_RING_SIZE(txdesc_ring->id),
			(uint32_t)(txdesc_ring->count &
				EDMA_TXDESC_RING_SIZE_MASK));

	edma_reg_write(EDMA_REG_TXDESC_PROD_IDX(txdesc_ring->id), EDMA_TX_INITIAL_PROD_IDX);

	/*
	 * Configure TxCmpl ring base address
	 */
	edma_reg_write(EDMA_REG_TXCMPL_BA(txcmpl_ring->id),
			(uint32_t)(txcmpl_ring->dma & EDMA_RING_DMA_MASK));
	edma_reg_write(EDMA_REG_TXCMPL_RING_SIZE(txcmpl_ring->id),
			(uint32_t)(txcmpl_ring->count & EDMA_TXDESC_RING_SIZE_MASK));

	/*
	 * Set TxCmpl ret mode to opaque
	 */
	edma_reg_write(EDMA_REG_TXCMPL_CTRL(txcmpl_ring->id),
			EDMA_TXCMPL_RETMODE_OPAQUE);

	/*
	 * Configure the default timer mitigation value
	 */
	tx_mod_timer = (EDMA_TX_MOD_TIMER & EDMA_TX_MOD_TIMER_INIT_MASK)
			<< EDMA_TX_MOD_TIMER_INIT_SHIFT;
	edma_reg_write(EDMA_REG_TX_MOD_TIMER(txcmpl_ring->id),
				tx_mod_timer);

	txcmpl_ring->cons_idx = edma_reg_read(EDMA_REG_TXCMPL_CONS_IDX(txcmpl_ring->id)) & EDMA_TXCMPL_CONS_IDX_MASK;

	edma_reg_write(EDMA_REG_TX_INT_CTRL(txcmpl_ring->id), EDMA_TX_NE_INT_EN);
}

/*
 * edma_ppeds_rx_desc_ring_to_queue_mapping()
 *	PPE-DS rx descriptor ring to queue mapping API
 */
static bool edma_ppeds_rx_desc_ring_to_queue_mapping(struct edma_ppeds *ppeds_node)
{
	struct edma_rxdesc_ring *rxdesc_ring = &ppeds_node->rx_ring;
	uint32_t num_queues = ppeds_node->ppe_num_queues;
	uint32_t queue_id = ppeds_node->ppe_qid;
	fal_queue_bmp_t queue_bmp = {0};
	uint32_t word_idx, bit_idx, i;
	sw_error_t ret;

	while (num_queues) {
		word_idx = (queue_id / EDMA_BITS_IN_WORD);
		if (word_idx >= EDMA_RING_MAPPED_QUEUE_BM_WORD_COUNT) {
			edma_err("Invalid word index (%d) for %d queue\n", word_idx, queue_id);
			return false;
		}

		bit_idx = (queue_id % EDMA_BITS_IN_WORD);
		queue_bmp.bmp[word_idx] |= BIT(bit_idx);
		num_queues--;
		queue_id++;
	}

	ret = fal_edma_ring_queue_map_set(EDMA_SWITCH_DEV_ID, rxdesc_ring->ring_id, &queue_bmp);
	if (ret != SW_OK) {
		edma_err("Error in configuring Rx ring to PPE queue mapping."
				" ret: %d, ring id: %d\n",
				ret, rxdesc_ring->ring_id);
		for (i = 0; i < EDMA_RING_MAPPED_QUEUE_BM_WORD_COUNT; i++) {
			edma_err("\tPPE queue bitmap[%d]: %0x\n", i, queue_bmp.bmp[i]);
		}
		return false;
	}

	edma_debug("Rx desc ring %d to PPE queue mapping for backpressure:\n",
			rxdesc_ring->ring_id);
	for (i = 0; i < EDMA_RING_MAPPED_QUEUE_BM_WORD_COUNT; i++) {
		edma_debug("\tPPE queue bitmap[%d]: %0x\n", i, queue_bmp.bmp[i]);
	}
	return true;
}

/*
 * edma_ppeds_rx_desc_ring_flow_control()
 *	PPE-DS Rx descriptor ring flow control configuration API
 */
static void edma_ppeds_rx_desc_ring_flow_control(struct edma_rxdesc_ring *rxdesc_ring)
{
	uint32_t data;

	data = (EDMA_PPEDS_RX_FC_XOFF_DEF & EDMA_RXDESC_FC_XOFF_THRE_MASK) <<
			 EDMA_RXDESC_FC_XOFF_THRE_SHIFT;
	data |= ((EDMA_PPEDS_RX_FC_XON_DEF & EDMA_RXDESC_FC_XON_THRE_MASK) <<
			 EDMA_RXDESC_FC_XON_THRE_SHIFT);

	edma_debug("Rxdesc flow control threshold value is %d for ring: %d\n",
			data, rxdesc_ring->ring_id);
	edma_reg_write(EDMA_REG_RXDESC_FC_THRE(rxdesc_ring->ring_id), data);
}

/*
 * edma_ppeds_rx_fill_ring_flow_control()
 *	PPE-DS Rx fill ring flow control configuration API
 */
static void edma_ppeds_rx_fill_ring_flow_control(struct edma_rxfill_ring *rxfill_ring)
{
	uint32_t data;

	data = (EDMA_PPEDS_RX_FC_XOFF_DEF & EDMA_RXFILL_FC_XOFF_THRE_MASK) <<
			 EDMA_RXFILL_FC_XOFF_THRE_SHIFT;
	data |= ((EDMA_PPEDS_RX_FC_XON_DEF & EDMA_RXFILL_FC_XON_THRE_MASK) <<
			 EDMA_RXFILL_FC_XON_THRE_SHIFT);

	edma_debug("Rxfill flow control threshold value is %d for ring: %d\n",
			data, rxfill_ring->ring_id);
	edma_reg_write(EDMA_REG_RXFILL_FC_THRE(rxfill_ring->ring_id), data);
}

/*
 * edma_ppeds_cfg_rx()
 *	API to configure PPE-DS EDMA Rx ring
 */
static bool edma_ppeds_cfg_rx(struct edma_ppeds *ppeds_node)
{
	struct edma_rxfill_ring *rxfill_ring = &ppeds_node->rxfill_ring;
	struct edma_rxdesc_ring *rxdesc_ring = &ppeds_node->rx_ring;
	uint32_t ring_sz;
	uint32_t data;

	edma_reg_write(EDMA_REG_RXFILL_BA(rxfill_ring->ring_id),
			(uint32_t)(rxfill_ring->dma & EDMA_RING_DMA_MASK));

	ring_sz = rxfill_ring->count & EDMA_RXFILL_RING_SIZE_MASK;
	edma_reg_write(EDMA_RXFILL_RING_SIZE(rxfill_ring->ring_id), ring_sz);

	rxfill_ring->prod_idx = edma_reg_read(EDMA_REG_RXFILL_PROD_IDX(rxfill_ring->ring_id));

	edma_reg_write(EDMA_REG_RXDESC_BA(rxdesc_ring->ring_id),
			(uint32_t)(rxdesc_ring->pdma & EDMA_RXDESC_BA_MASK));

	edma_reg_write(EDMA_REG_RXDESC_PREHEADER_BA(rxdesc_ring->ring_id),
			(uint32_t)(rxdesc_ring->sdma & EDMA_RXDESC_PREHEADER_BA_MASK));

	data = rxdesc_ring->count & EDMA_RXDESC_RING_SIZE_MASK;

	/*
	 * For SOC's where Rxdesc ring register do not contain PL offset
	 * fields, skip writing that data into the Register.
	 */
#if !defined(NSS_DP_EDMA_SKIP_PL_OFFSET)
	data |= (EDMA_RXDESC_PL_DEFAULT_VALUE & EDMA_RXDESC_PL_OFFSET_MASK)
		 << EDMA_RXDESC_PL_OFFSET_SHIFT;
#endif
	edma_reg_write(EDMA_REG_RXDESC_RING_SIZE(rxdesc_ring->ring_id), data);

	/*
	 * Configure the default timer mitigation value
	 */
	data = (EDMA_RX_MOD_TIMER_INIT & EDMA_RX_MOD_TIMER_INIT_MASK)
			<< EDMA_RX_MOD_TIMER_INIT_SHIFT;
	edma_reg_write(EDMA_REG_RX_MOD_TIMER(rxdesc_ring->ring_id), data);

	/*
	 * Enable ring. Set ret mode to 'opaque'.
	 */
	edma_reg_write(EDMA_REG_RX_INT_CTRL(rxdesc_ring->ring_id), EDMA_RX_NE_INT_EN);

	/*
	 * Configure flow control and Rx ring to queue mapping
	 */
	if (!edma_ppeds_rx_desc_ring_to_queue_mapping(ppeds_node))
		return false;
	edma_ppeds_rx_desc_ring_flow_control(rxdesc_ring);
	edma_ppeds_rx_fill_ring_flow_control(rxfill_ring);
	return true;
}

/*
 * edma_ppeds_rx_handle_irq
 *	Disable edma interrupt and enable wlan interrupt
 */
static irqreturn_t edma_ppeds_rx_handle_irq(int irq, void *ctx)
{
	struct edma_rxdesc_ring *rxdesc_ring = (struct edma_rxdesc_ring *)ctx;
	struct edma_ppeds *ppeds_node =
			container_of(rxdesc_ring, struct edma_ppeds, rx_ring);

	/*
	 * Clear RxDesc ring interrupt mask
	 */
	edma_reg_write(EDMA_REG_RXDESC_INT_MASK(rxdesc_ring->ring_id),
			EDMA_MASK_INT_CLEAR);

	/*
	 * Enable wlan interrupt
	 */
	if (READ_ONCE(ppeds_node->running)) {
		u32 prod = edma_reg_read(EDMA_REG_RXDESC_PROD_IDX(rxdesc_ring->ring_id)) &
			   EDMA_RXDESC_PROD_IDX_MASK;
		if (prod < rxdesc_ring->count) {
			dma_rmb();
			ppeds_node->ops->rx(&ppeds_node->ppeds_handle, prod);
			ppeds_node->ops->enable_wlan_intr(&ppeds_node->ppeds_handle, true);
		}
	}

	return IRQ_HANDLED;
}

/*
 * edma_ppeds_enable_rx_reap_intr()
 *	PPEDS enable edma interrupt
 */
static void edma_ppeds_enable_rx_reap_intr(nss_dp_ppeds_handle_t *ppeds_handle)
{
	struct edma_ppeds *ppeds_node =
		container_of(ppeds_handle, struct edma_ppeds, ppeds_handle);
	struct edma_rxdesc_ring *rx_ring = &ppeds_node->rx_ring;
	unsigned long flags;

	spin_lock_irqsave(&ppeds_node->irq_lock, flags);
	if (ppeds_node->running && !ppeds_handle->polling_for_idx_update) {
		edma_reg_read(EDMA_REG_RXDESC_INT_STAT(rx_ring->ring_id));
		edma_reg_write(EDMA_REG_RXDESC_INT_MASK(rx_ring->ring_id),
			       EDMA_RXDESC_INT_MASK_PKT_INT);
	}
	spin_unlock_irqrestore(&ppeds_node->irq_lock, flags);
}

static void edma_ppeds_mask(struct edma_ppeds *node)
{
	edma_reg_write(EDMA_REG_RXDESC_INT_MASK(node->rx_ring.ring_id), EDMA_MASK_INT_CLEAR);
	edma_reg_write(EDMA_REG_RXFILL_INT_MASK(node->rxfill_ring.ring_id), EDMA_MASK_INT_CLEAR);
	edma_reg_write(EDMA_REG_TX_INT_MASK(node->txcmpl_ring.id), EDMA_MASK_INT_CLEAR);
}

static void edma_ppeds_drop_irqs(struct edma_ppeds *node)
{
	if (!node->ppeds_handle.polling_for_idx_update)
		free_irq(node->rxdesc_intr, &node->rx_ring);
	free_irq(node->rxfill_intr, &node->rxfill_ring);
	free_irq(node->txcmpl_intr, &node->txcmpl_ring);
	netif_napi_del(&node->rxfill_ring.napi);
	netif_napi_del(&node->txcmpl_ring.napi);
}

static int edma_ppeds_request_irqs(struct edma_ppeds *node)
{
	int id = node->db_idx, ret;

	edma_ppeds_mask(node);
	init_dummy_netdev(&node->napi_ndev);
	netif_napi_add_weight(&node->napi_ndev, &node->txcmpl_ring.napi,
			       edma_ppeds_txcomp_napi_poll, node->ppeds_handle.eth_txcomp_budget);
	netif_napi_add_weight(&node->napi_ndev, &node->rxfill_ring.napi,
			       edma_ppeds_rxfill_napi_poll, EDMA_PPEDS_RXFILL_WEIGHT);
	snprintf(edma_ppeds_txcmpl_irq_name[id], EDMA_IRQ_NAME_SIZE, "edma_ppeds_txcmpl_%d", id);
	snprintf(edma_ppeds_rxdesc_irq_name[id], EDMA_IRQ_NAME_SIZE, "edma_ppeds_rxdesc_%d", id);
	snprintf(edma_ppeds_rxfill_irq_name[id], EDMA_IRQ_NAME_SIZE, "edma_ppeds_rxfill_%d", id);

	ret = request_irq(node->txcmpl_intr, edma_tx_handle_irq, IRQF_SHARED,
			  edma_ppeds_txcmpl_irq_name[id], &node->txcmpl_ring);
	if (ret)
		goto del_napi;
	ret = request_irq(node->rxfill_intr, edma_rxfill_handle_irq, IRQF_SHARED,
			  edma_ppeds_rxfill_irq_name[id], &node->rxfill_ring);
	if (ret)
		goto drop_tx;
	/* In polling mode the hrtimer is the sole RXDESC index owner. */
	if (node->ppeds_handle.polling_for_idx_update)
		return 0;
	ret = request_irq(node->rxdesc_intr, edma_ppeds_rx_handle_irq, IRQF_SHARED,
			  edma_ppeds_rxdesc_irq_name[id], &node->rx_ring);
	if (!ret)
		return 0;
	free_irq(node->rxfill_intr, &node->rxfill_ring);
drop_tx:
	free_irq(node->txcmpl_intr, &node->txcmpl_ring);
del_napi:
	netif_napi_del(&node->rxfill_ring.napi);
	netif_napi_del(&node->txcmpl_ring.napi);
	return ret;
}

static bool edma_ppeds_inst_register(nss_dp_ppeds_handle_t *handle)
{
	struct edma_gbl_ctx *egc = &edma_gbl_ctx;
	struct edma_ppeds_drv *drv = &egc->ppeds_drv;
	struct edma_ppeds *node = container_of(handle, struct edma_ppeds, ppeds_handle);
	struct edma_ppeds_node_cfg *cfg = &drv->ppeds_node_cfg[node->db_idx];
	struct edma_rxfill_ring *fill = &node->rxfill_ring;
	struct edma_txcmpl_ring *cmpl = &node->txcmpl_ring;
	bool success = false;

	static_assert(sizeof(struct edma_pri_txdesc) == 32);
	static_assert(sizeof(struct edma_rxdesc_desc) == 32);
	if (!ppeds_ring_valid(handle->ppe2tcl_ba, handle->ppe2tcl_num_desc) ||
	    !ppeds_ring_valid(handle->reo2ppe_ba, handle->reo2ppe_num_desc) ||
	    (handle->ppe2tcl_ba < handle->reo2ppe_ba + 32ULL * handle->reo2ppe_num_desc &&
	     handle->reo2ppe_ba < handle->ppe2tcl_ba + 32ULL * handle->ppe2tcl_num_desc) ||
	    !is_power_of_2(handle->ppe2tcl_rxfill_num_desc) ||
	    !is_power_of_2(handle->reo2ppe_txcmpl_num_desc) ||
	    handle->ppe2tcl_rxfill_num_desc > U16_MAX ||
	    handle->reo2ppe_txcmpl_num_desc > U16_MAX ||
	    handle->ppe2tcl_rxfill_num_desc < 128 || handle->reo2ppe_txcmpl_num_desc < 128 ||
	    !handle->eth_txcomp_budget || handle->eth_txcomp_budget > handle->reo2ppe_txcmpl_num_desc)
		return false;

	write_lock_bh(&drv->lock);
	if (cfg->node_state != EDMA_PPEDS_NODE_STATE_ALLOC) {
		write_unlock_bh(&drv->lock);
		return false;
	}
	cfg->node_state = EDMA_PPEDS_NODE_STATE_REG_IN_PROG;
	write_unlock_bh(&drv->lock);
	fill->count = handle->ppe2tcl_rxfill_num_desc;
	fill->alloc_size = node->client_buffer_size ?:
		(egc->rx_jumbo_mru ?: NSS_DP_RX_BUFFER_SIZE);
	node->headroom = node->client_buffer_size ? 0 : EDMA_RX_SKB_HEADROOM + NET_IP_ALIGN;
	if (fill->alloc_size <= node->headroom || fill->alloc_size - node->headroom > U16_MAX)
		goto out;
	cmpl->count = handle->reo2ppe_txcmpl_num_desc;
	node->rx_ring.count = handle->ppe2tcl_num_desc;
	node->rx_ring.pdma = handle->ppe2tcl_ba;
	node->tx_ring.count = handle->reo2ppe_num_desc;
	node->tx_ring.pdma = handle->reo2ppe_ba;

	if (edma_ppeds_rx_fill_ring_alloc(fill) || edma_ppeds_tx_cmpl_ring_alloc(cmpl) ||
	    edma_ppeds_rx_secondary_alloc(&node->rx_ring) ||
	    edma_ppeds_tx_secondary_alloc(&node->tx_ring))
		goto out;
	if (!ppeds_dma_valid(fill->dma, sizeof(*fill->desc) * fill->count) ||
	    !ppeds_dma_valid(cmpl->dma, sizeof(*cmpl->desc) * cmpl->count) ||
	    !ppeds_dma_valid(node->rx_ring.sdma, sizeof(*node->rx_ring.sdesc) * node->rx_ring.count) ||
	    !ppeds_dma_valid(node->tx_ring.sdma, sizeof(*node->tx_ring.sdesc) * node->tx_ring.count))
		goto out;
	handle->rx_fill_arr = kcalloc(fill->count, sizeof(*handle->rx_fill_arr), GFP_KERNEL);
	handle->tx_cmpl_arr = kcalloc(cmpl->count, sizeof(*handle->tx_cmpl_arr), GFP_KERNEL);
	if (!handle->rx_fill_arr || !handle->tx_cmpl_arr)
		goto out;

	if (!node->txcmpl_intr || !node->rxfill_intr ||
	    (!handle->polling_for_idx_update && !node->rxdesc_intr))
		goto out;
	if (edma_ppeds_request_irqs(node))
		goto out;

	mutex_lock(&ppeds_cfg_lock);
	edma_ppeds_set_tx_mapping(node->tx_ring.id, cmpl->id);
	edma_ppeds_set_rx_mapping(fill->ring_id, node->rx_ring.ring_id,
				  node->ppe_qid, node->ppe_num_queues);
	edma_ppeds_cfg_tx(node);
	success = edma_ppeds_cfg_rx(node);
	mutex_unlock(&ppeds_cfg_lock);
	if (!success || cmpl->cons_idx >= cmpl->count) {
		edma_ppeds_drop_irqs(node);
		success = false;
	}
out:
	if (!success)
		edma_ppeds_free_rings(node);
	write_lock_bh(&drv->lock);
	cfg->node_state = success ? EDMA_PPEDS_NODE_STATE_REG_DONE : EDMA_PPEDS_NODE_STATE_ALLOC;
	write_unlock_bh(&drv->lock);
	return success;
}

static void edma_ppeds_inst_refill(nss_dp_ppeds_handle_t *handle, int count)
{
	struct edma_ppeds *node = container_of(handle, struct edma_ppeds, ppeds_handle);

	if (count > 0 && !READ_ONCE(node->running))
		edma_ppeds_post(node, count);
}

/*
 * edma_ppeds_get_ppe_queues()
 *	Get the associated PPE queues with the given instance
 */
static bool edma_ppeds_get_ppe_queues(nss_dp_ppeds_handle_t *ppeds_handle, uint32_t *ppe_queue_start)
{
	struct edma_ppeds_drv *drv = &edma_gbl_ctx.ppeds_drv;
	struct edma_ppeds *ppeds_node = container_of(ppeds_handle, struct edma_ppeds, ppeds_handle);
	struct edma_ppeds_node_cfg *node_cfg = &(drv->ppeds_node_cfg[ppeds_node->db_idx]);

	read_lock_bh(&drv->lock);
	if (node_cfg->node_state != EDMA_PPEDS_NODE_STATE_START_DONE) {
		edma_err("%px: Invalid node state: %d, PPE-DS get queues failed\n", ppeds_node,
				node_cfg->node_state);
		read_unlock_bh(&drv->lock);
		return false;
	}
	read_unlock_bh(&drv->lock);

	*ppe_queue_start = ppeds_node->ppe_qid;
	return true;
}

/*
 * edma_ppeds_set_tx_prod_idx()
 *	Set EDMA RX producer idx
 */
static void edma_ppeds_set_tx_prod_idx(nss_dp_ppeds_handle_t *ppeds_handle, uint16_t tx_prod_idx)
{
	struct edma_ppeds *ppeds_node = container_of(ppeds_handle, struct edma_ppeds, ppeds_handle);
	uint32_t cons_idx;
	struct edma_gbl_ctx *egc = &edma_gbl_ctx;
	uint32_t work_to_do = 0;

	if (unlikely(tx_prod_idx >= ppeds_node->tx_ring.count))
		return;
	dma_wmb();
	edma_reg_write(EDMA_REG_TXDESC_PROD_IDX(ppeds_node->tx_ring.id), tx_prod_idx);

	if (unlikely(egc->enable_ring_util_stats)) {
		cons_idx = edma_reg_read(EDMA_REG_TXDESC_CONS_IDX(ppeds_node->tx_ring.id)) & EDMA_TXDESC_CONS_IDX_MASK;
		work_to_do = EDMA_DESC_AVAIL_COUNT(tx_prod_idx, cons_idx, ppeds_node->tx_ring.count);
		edma_update_ring_stats(work_to_do, ppeds_node->tx_ring.count,
				       &ppeds_node->tx_ring.tx_desc_stats.ring_stats);
	}
}

/*
 * edma_ppeds_set_rx_cons_idx()
 *	Set EDMA RX consumer idx
 */
static void edma_ppeds_set_rx_cons_idx(nss_dp_ppeds_handle_t *ppeds_handle, uint16_t rx_cons_idx)
{
	struct edma_ppeds *ppeds_node = container_of(ppeds_handle, struct edma_ppeds, ppeds_handle);
	uint32_t prod_idx;
	struct edma_gbl_ctx *egc = &edma_gbl_ctx;
	uint32_t work_to_do = 0;

	if (unlikely(rx_cons_idx >= ppeds_node->rx_ring.count))
		return;
	mb();
	edma_reg_write(EDMA_REG_RXDESC_CONS_IDX(ppeds_node->rx_ring.ring_id), rx_cons_idx);

	if (unlikely(egc->enable_ring_util_stats)) {
		prod_idx = edma_reg_read(EDMA_REG_RXDESC_PROD_IDX(ppeds_node->rx_ring.ring_id)) & EDMA_RXDESC_PROD_IDX_MASK;
		work_to_do = EDMA_DESC_AVAIL_COUNT(prod_idx, rx_cons_idx, ppeds_node->rx_ring.count);
		edma_update_ring_stats(work_to_do, ppeds_node->rx_ring.count,
				       &ppeds_node->rx_ring.rx_desc_stats.ring_stats);
	}
}

/*
 * edma_ppeds_get_rx_prod_idx()
 *	Get EDMA RX producer idx
 */
static uint16_t edma_ppeds_get_rx_prod_idx(nss_dp_ppeds_handle_t *ppeds_handle)
{
	uint32_t data;
	uint16_t prod_idx;
	struct edma_ppeds *ppeds_node = container_of(ppeds_handle, struct edma_ppeds, ppeds_handle);

	data = edma_reg_read(EDMA_REG_RXDESC_PROD_IDX(ppeds_node->rx_ring.ring_id));
	prod_idx = data & EDMA_RXDESC_PROD_IDX_MASK;

	return prod_idx;
}

/*
 * edma_ppeds_get_tx_cons_idx()
 *	Get EDMA TX consumer idx
 */
static uint16_t edma_ppeds_get_tx_cons_idx(nss_dp_ppeds_handle_t *ppeds_handle)
{
	uint32_t data;
	uint16_t cons_idx;
	struct edma_ppeds *ppeds_node = container_of(ppeds_handle, struct edma_ppeds, ppeds_handle);

	data = edma_reg_read(EDMA_REG_TXDESC_CONS_IDX(ppeds_node->tx_ring.id));
	cons_idx = data & EDMA_TXDESC_CONS_IDX_MASK;

	return cons_idx;
}

/*
 * edma_ppeds_get_rxfill_cons_idx()
 *	Get rxfill ring consumer index
 */
static uint16_t edma_ppeds_get_rxfill_cons_idx(nss_dp_ppeds_handle_t *ppeds_handle)
{
	struct edma_ppeds *ppeds_node = container_of(ppeds_handle, struct edma_ppeds, ppeds_handle);
	struct edma_rxfill_ring *rxfill_ring = &ppeds_node->rxfill_ring;

	return edma_reg_read(EDMA_REG_RXFILL_CONS_IDX(rxfill_ring->ring_id)) &
				EDMA_RXFILL_CONS_IDX_MASK;
}

/*
 * edma_ppeds_set_rxfill_prod_idx()
 *	Set rxfill ring producer index
 */
static void edma_ppeds_set_rxfill_prod_idx(nss_dp_ppeds_handle_t *ppeds_handle,
					   uint16_t prod_idx)
{
	struct edma_ppeds *ppeds_node = container_of(ppeds_handle, struct edma_ppeds, ppeds_handle);
	struct edma_rxfill_ring *rxfill_ring = &ppeds_node->rxfill_ring;

	if (prod_idx >= rxfill_ring->count)
		return;
	rxfill_ring->prod_idx = prod_idx;
	edma_reg_write(EDMA_REG_RXFILL_PROD_IDX(rxfill_ring->ring_id), prod_idx);
}

bool nss_dp_ppeds_refill_ready(nss_dp_ppeds_handle_t *handle)
{
	struct edma_ppeds *node = container_of(handle, struct edma_ppeds, ppeds_handle);
	struct edma_rxfill_ring *ring = &node->rxfill_ring;
	u32 cons = edma_ppeds_get_rxfill_cons_idx(handle);

	return cons < ring->count && cons != READ_ONCE(ring->prod_idx);
}
EXPORT_SYMBOL(nss_dp_ppeds_refill_ready);

bool nss_dp_ppeds_can_free(nss_dp_ppeds_handle_t *handle)
{
	struct edma_ppeds *node = container_of(handle, struct edma_ppeds, ppeds_handle);
	struct edma_ppeds_drv *drv = &edma_gbl_ctx.ppeds_drv;
	edma_ppeds_node_state_t state;

	read_lock_bh(&drv->lock);
	state = drv->ppeds_node_cfg[node->db_idx].node_state;
	read_unlock_bh(&drv->lock);
	return state == EDMA_PPEDS_NODE_STATE_ALLOC || state == EDMA_PPEDS_NODE_STATE_REG_DONE ||
	       state == EDMA_PPEDS_NODE_STATE_STOP_DONE;
}
EXPORT_SYMBOL(nss_dp_ppeds_can_free);

bool nss_dp_ppeds_set_buffer_size(nss_dp_ppeds_handle_t *handle, u32 size)
{
	struct edma_ppeds *node = container_of(handle, struct edma_ppeds, ppeds_handle);
	struct edma_ppeds_drv *drv = &edma_gbl_ctx.ppeds_drv;
	bool ok;

	if (size < ETH_FRAME_LEN || size > U16_MAX)
		return false;
	write_lock_bh(&drv->lock);
	ok = drv->ppeds_node_cfg[node->db_idx].node_state == EDMA_PPEDS_NODE_STATE_ALLOC;
	if (ok)
		node->client_buffer_size = size;
	write_unlock_bh(&drv->lock);
	return ok;
}
EXPORT_SYMBOL(nss_dp_ppeds_set_buffer_size);

u32 nss_dp_ppeds_node_id(nss_dp_ppeds_handle_t *handle)
{
	struct edma_ppeds *node = container_of(handle, struct edma_ppeds, ppeds_handle);

	return node->db_idx;
}
EXPORT_SYMBOL(nss_dp_ppeds_node_id);

static int edma_ppeds_inst_start(nss_dp_ppeds_handle_t *handle, uint8_t intr_enable,
				struct nss_ppe_ds_ctx_info_handle *info)
{
	struct edma_ppeds_drv *drv = &edma_gbl_ctx.ppeds_drv;
	struct edma_ppeds *node = container_of(handle, struct edma_ppeds, ppeds_handle);
	struct edma_ppeds_node_cfg *cfg = &drv->ppeds_node_cfg[node->db_idx];
	u32 fill = node->rxfill_ring.ring_id, rx = node->rx_ring.ring_id, tx = node->tx_ring.id;
	unsigned long flags;

	write_lock_bh(&drv->lock);
	if (cfg->node_state != EDMA_PPEDS_NODE_STATE_REG_DONE &&
	    cfg->node_state != EDMA_PPEDS_NODE_STATE_STOP_DONE) {
		write_unlock_bh(&drv->lock);
		return -EINVAL;
	}
	if (!nss_dp_ppeds_refill_ready(handle)) {
		write_unlock_bh(&drv->lock);
		return -ENOBUFS;
	}
	cfg->node_state = EDMA_PPEDS_NODE_STATE_START_IN_PROG;
	write_unlock_bh(&drv->lock);

	napi_enable(&node->rxfill_ring.napi);
	napi_enable(&node->txcmpl_ring.napi);
	spin_lock_irqsave(&node->irq_lock, flags);
	node->umac_reset_inprogress = 0;
	WRITE_ONCE(node->running, true);
	edma_reg_write(EDMA_REG_RXFILL_UGT_THRE(fill), EDMA_RXFILL_LOW_THRE_MASK & handle->eth_rxfill_low_thr);
	edma_reg_write(EDMA_REG_RXFILL_DISABLE(fill), 0);
	edma_reg_write(EDMA_REG_RXFILL_RING_EN(fill),
		       edma_reg_read(EDMA_REG_RXFILL_RING_EN(fill)) | EDMA_RXFILL_RING_EN);
	edma_reg_write(EDMA_REG_RXDESC_DISABLE(rx), 0);
	edma_reg_write(EDMA_REG_RXDESC_CTRL(rx),
		       edma_reg_read(EDMA_REG_RXDESC_CTRL(rx)) | EDMA_RXDESC_RX_EN);
	edma_reg_write(EDMA_REG_TXDESC_CTRL(tx),
		       edma_reg_read(EDMA_REG_TXDESC_CTRL(tx)) | EDMA_TXDESC_TX_ENABLE);
	edma_reg_write(EDMA_REG_TX_INT_MASK(node->txcmpl_ring.id), EDMA_TX_INT_MASK_PKT_INT);
	/* Also handles a partially populated initial fill. */
	napi_schedule(&node->rxfill_ring.napi);
	spin_unlock_irqrestore(&node->irq_lock, flags);
	write_lock_bh(&drv->lock);
	cfg->node_state = EDMA_PPEDS_NODE_STATE_START_DONE;
	write_unlock_bh(&drv->lock);
	return 0;
}

/* Only buffers between the RXFILL hardware consumer and software producer
 * have not been handed to WLAN. WLAN reclaims the others after DMA stops. */
static bool edma_ppeds_release_fill(struct edma_ppeds *node)
{
	nss_dp_ppeds_handle_t *handle = &node->ppeds_handle;
	struct edma_rxfill_ring *ring = &node->rxfill_ring;
	u32 cons = edma_ppeds_get_rxfill_cons_idx(handle);

	if (cons >= ring->count || ring->prod_idx >= ring->count)
		return false;
	dma_rmb();
	while (cons != ring->prod_idx) {
		struct edma_rxfill_desc *desc = EDMA_RXFILL_DESC(ring, cons);

		node->ops->rx_release(handle, EDMA_RXFILL_OPAQUE_GET(desc));
		cons = (cons + 1) & (ring->count - 1);
	}
	edma_ppeds_set_rxfill_prod_idx(handle, edma_ppeds_get_rxfill_cons_idx(handle));
	return true;
}

static void edma_ppeds_inst_stop(nss_dp_ppeds_handle_t *handle, uint8_t intr_enable,
				struct nss_ppe_ds_ctx_info_handle *info)
{
	struct edma_ppeds_drv *drv = &edma_gbl_ctx.ppeds_drv;
	struct edma_ppeds *node = container_of(handle, struct edma_ppeds, ppeds_handle);
	struct edma_ppeds_node_cfg *cfg = &drv->ppeds_node_cfg[node->db_idx];
	u32 fill = node->rxfill_ring.ring_id, rx = node->rx_ring.ring_id, tx = node->tx_ring.id;
	unsigned long flags;
	u32 data, target;
	int err;

	write_lock_bh(&drv->lock);
	if (cfg->node_state != EDMA_PPEDS_NODE_STATE_START_DONE) {
		write_unlock_bh(&drv->lock);
		return;
	}
	cfg->node_state = EDMA_PPEDS_NODE_STATE_STOP_IN_PROG;
	write_unlock_bh(&drv->lock);

	spin_lock_irqsave(&node->irq_lock, flags);
	WRITE_ONCE(node->running, false);
	node->umac_reset_inprogress = info && info->umac_reset_inprogress;
	edma_ppeds_mask(node);
	spin_unlock_irqrestore(&node->irq_lock, flags);
	if (!handle->polling_for_idx_update)
		synchronize_irq(node->rxdesc_intr);
	synchronize_irq(node->txcmpl_intr);
	synchronize_irq(node->rxfill_intr);
	cancel_delayed_work_sync(&node->refill_retry);
	napi_disable(&node->rxfill_ring.napi);
	napi_disable(&node->txcmpl_ring.napi);
	/* Pair with the final napi_complete_done + interrupt mask update. */
	spin_lock_irqsave(&node->irq_lock, flags);
	edma_ppeds_mask(node);
	spin_unlock_irqrestore(&node->irq_lock, flags);

	/* IPQ9574 has no per-ring reset. Drain the last submitted REO entries
	 * before disabling EDMA, never deallocate shared DMA on timeout. */
	target = edma_reg_read(EDMA_REG_TXDESC_PROD_IDX(tx)) & EDMA_TXDESC_PROD_IDX_MASK;
	err = read_poll_timeout(edma_reg_read, data, (data & EDMA_TXDESC_CONS_IDX_MASK) == target,
				 10, 100000, false, EDMA_REG_TXDESC_CONS_IDX(tx));
	edma_reg_write(EDMA_REG_TXDESC_CTRL(tx),
		       edma_reg_read(EDMA_REG_TXDESC_CTRL(tx)) & ~EDMA_TXDESC_TX_ENABLE);
	err |= read_poll_timeout(edma_reg_read, data, !(data & EDMA_TXDESC_TX_ENABLE),
				 10, 100000, false, EDMA_REG_TXDESC_CTRL(tx));
	edma_reg_write(EDMA_REG_RXDESC_CTRL(rx),
		       edma_reg_read(EDMA_REG_RXDESC_CTRL(rx)) & ~EDMA_RXDESC_RX_EN);
	edma_reg_write(EDMA_REG_RXDESC_DISABLE(rx), EDMA_RXDESC_RX_DISABLE);
	err |= read_poll_timeout(edma_reg_read, data, data, 10, 100000,
				 false, EDMA_REG_RXDESC_DISABLE_DONE(rx));
	edma_reg_write(EDMA_REG_RXFILL_RING_EN(fill),
		       edma_reg_read(EDMA_REG_RXFILL_RING_EN(fill)) & ~EDMA_RXFILL_RING_EN);
	edma_reg_write(EDMA_REG_RXFILL_DISABLE(fill), EDMA_RXFILL_RING_DISABLE);
	err |= read_poll_timeout(edma_reg_read, data, data, 10, 100000,
				 false, EDMA_REG_RXFILL_DISABLE_DONE(fill));
	if (err || target >= node->tx_ring.count)
		goto unsafe;

	usleep_range(5000, 6000);
	edma_ppeds_tx_complete(node->txcmpl_ring.count, &node->txcmpl_ring);
	/* Re-read after the last completion batch. Invalid hardware cursors
	 * or residual device writes must not become a successful stop. */
	data = edma_reg_read(EDMA_REG_TXCMPL_PROD_IDX(node->txcmpl_ring.id));
	if ((data & EDMA_TXCMPL_PROD_IDX_MASK) != node->txcmpl_ring.cons_idx ||
	    !edma_ppeds_release_fill(node))
		goto unsafe;

	node->service_running = 0;
	if (node->umac_reset_inprogress && node->ops->notify_napi_done)
		node->ops->notify_napi_done(handle);
	write_lock_bh(&drv->lock);
	cfg->node_state = EDMA_PPEDS_NODE_STATE_STOP_DONE;
	write_unlock_bh(&drv->lock);
	return;
unsafe:
	/* Keep the disabled IRQ handlers and their DMA owner resident until
	 * a system reset. A client may attempt module removal after timeout. */
	__module_get(THIS_MODULE);
	edma_err("PPE-DS node %u could not quiesce, retaining DMA mappings\n", node->db_idx);
}

static void edma_ppeds_inst_free(nss_dp_ppeds_handle_t *handle)
{
	struct edma_ppeds_drv *drv = &edma_gbl_ctx.ppeds_drv;
	struct edma_ppeds *node = container_of(handle, struct edma_ppeds, ppeds_handle);
	struct edma_ppeds_node_cfg *cfg = &drv->ppeds_node_cfg[node->db_idx];
	bool registered;

	if (!nss_dp_ppeds_can_free(handle))
		return;
	write_lock_bh(&drv->lock);
	registered = cfg->node_state != EDMA_PPEDS_NODE_STATE_ALLOC;
	cfg->node_state = EDMA_PPEDS_NODE_STATE_FREE_IN_PROG;
	cfg->ppeds_db = NULL;
	write_unlock_bh(&drv->lock);

	if (registered) {
		edma_ppeds_drop_irqs(node);
		edma_ppeds_free_rings(node);
	}
	kfree(node);
	write_lock_bh(&drv->lock);
	cfg->node_state = EDMA_PPEDS_NODE_STATE_AVAIL;
	write_unlock_bh(&drv->lock);
}

/*
 * edma_ppeds_inst_alloc()
 *	PPE-DS EDMA instance allocation API
 */
static nss_dp_ppeds_handle_t *edma_ppeds_inst_alloc(const struct nss_dp_ppeds_cb *ops, size_t priv_size)
{
	struct edma_ppeds *ppeds_node;
	uint32_t i;
	struct edma_ppeds_drv *drv = &edma_gbl_ctx.ppeds_drv;
	size_t size;

	static_assert(offsetof(struct edma_ppeds, ppeds_handle.priv) % NETDEV_ALIGN == 0);
	if (check_add_overflow(priv_size, sizeof(struct edma_ppeds), &size) ||
	    size > KMALLOC_MAX_SIZE)
		return NULL;

	if (!ops || !ops->rx || !ops->rx_fill || !ops->rx_release
			|| !ops->tx_cmpl || !ops->enable_wlan_intr) {
		edma_err("Invalid PPE-DS operations\n");
		return NULL;
	}

	edma_debug("ppeds node size %lu total size %zu\n", sizeof(struct edma_ppeds),  size);
	ppeds_node = (struct edma_ppeds *)kzalloc(roundup_pow_of_two(size), GFP_KERNEL);
	if (!ppeds_node) {
		edma_err("Cannot allocate memory for ppeds node\n");
		return NULL;
	}

	INIT_DELAYED_WORK(&ppeds_node->refill_retry, edma_ppeds_refill_retry);
	spin_lock_init(&ppeds_node->irq_lock);
	ppeds_node->ops = ops;

	/*
	 * Add to Database
	 */
	write_lock_bh(&drv->lock);
	for (i = 0; i < drv->num_nodes; i++) {
		if (drv->ppeds_node_cfg[i].node_state == EDMA_PPEDS_NODE_STATE_AVAIL) {
			break;
		}
	}

	if (i == drv->num_nodes) {
		write_unlock_bh(&drv->lock);
		edma_err("Cannot get a free edma PPE-DS resource set\n");
		kfree(ppeds_node);
		return NULL;
	}

	drv->ppeds_node_cfg[i].ppeds_db = ppeds_node;
	ppeds_node->rxfill_ring.ring_id = drv->ppeds_node_cfg[i].node_map[EDMA_PPEDS_ENTRY_RXFILL_IDX];
	ppeds_node->txcmpl_ring.id = drv->ppeds_node_cfg[i].node_map[EDMA_PPEDS_ENTRY_TXCMPL_IDX];
	ppeds_node->rx_ring.ring_id = drv->ppeds_node_cfg[i].node_map[EDMA_PPEDS_ENTRY_RX_IDX];
	ppeds_node->tx_ring.id = drv->ppeds_node_cfg[i].node_map[EDMA_PPEDS_ENTRY_TX_IDX];
	ppeds_node->ppe_qid = drv->ppeds_node_cfg[i].node_map[EDMA_PPEDS_ENTRY_QID_START_IDX];
	ppeds_node->ppe_num_queues = drv->ppeds_node_cfg[i].node_map[EDMA_PPEDS_ENTRY_QID_COUNT_IDX];
	ppeds_node->txcmpl_intr = drv->ppeds_node_cfg[i].irq_map[EDMA_PPEDS_TXCOMP_IRQ_IDX];
	ppeds_node->rxfill_intr = drv->ppeds_node_cfg[i].irq_map[EDMA_PPEDS_RXFILL_IRQ_IDX];
	ppeds_node->rxdesc_intr = drv->ppeds_node_cfg[i].irq_map[EDMA_PPEDS_RXDESC_IRQ_IDX];
	ppeds_node->db_idx = i;
	edma_debug("PPE-DS node(%d): Rxfill ring: %d, Tx complete ring: %d,"
			" Rx ring: %d, Tx ring: %d, Queue start id: %d,"
			" Queue count: %d, Tx complete interrupt: %d,"
			" Rxfill interrupt: %d, Rx interrupt: %d\n", i,
			ppeds_node->rxfill_ring.ring_id, ppeds_node->txcmpl_ring.id,
			ppeds_node->rx_ring.ring_id, ppeds_node->tx_ring.id,
			ppeds_node->ppe_qid, ppeds_node->ppe_num_queues,
			ppeds_node->txcmpl_intr, ppeds_node->rxfill_intr,
			ppeds_node->rxdesc_intr);
	drv->ppeds_node_cfg[i].node_state = EDMA_PPEDS_NODE_STATE_ALLOC;
	write_unlock_bh(&drv->lock);

	return &ppeds_node->ppeds_handle;
}

/*
 * edma_ppeds_deinit()
 *	PPEDS deinit
 */
void edma_ppeds_deinit(struct edma_ppeds_drv *drv)
{
	uint32_t i;

	for (i = 0; i < EDMA_PPEDS_MAX_NODES; i++) {
		drv->ppeds_node_cfg[i].ppeds_db = NULL;
		drv->ppeds_node_cfg[i].node_state = EDMA_PPEDS_NODE_STATE_NOT_AVAIL;
	}
}

/*
 * edma_ppeds_get_queue_start_for_node()
 *	PPEDS get queue_start for a particular node id.
 */
static int edma_ppeds_get_queue_start_for_node(struct edma_ppeds_drv *drv, int i)
{
	return ((uint8_t) drv->ppeds_node_cfg[i].node_map[EDMA_PPEDS_ENTRY_QID_START_IDX]);
}

/*
 * edma_ppeds_init()
 *	PPEDS init
 */
int edma_ppeds_init(struct edma_ppeds_drv *drv)
{
	uint32_t i;
	uint8_t queue_start;

	rwlock_init(&drv->lock);

	for (i = 0; i < EDMA_PPEDS_MAX_NODES; i++) {
		drv->ppeds_node_cfg[i].ppeds_db = NULL;
		if (i < drv->num_nodes) {
			int j;
			for (j = 0; j < EDMA_PPEDS_NUM_ENTRY; j++) {
				drv->ppeds_node_cfg[i].node_map[j] =
					 edma_gbl_ctx.ppeds_node_map[i][j];
			}

			queue_start = edma_ppeds_get_queue_start_for_node(drv, i);
			ppe_drv_ds_map_node_to_queue(i, queue_start);

			drv->ppeds_node_cfg[i].node_state = EDMA_PPEDS_NODE_STATE_AVAIL;
			continue;
		}
		drv->ppeds_node_cfg[i].node_state = EDMA_PPEDS_NODE_STATE_NOT_AVAIL;
	}

	return 0;
}

/*
 * edma_ppeds_service_status_update()
 *	Set/Unset EDMA ring usage service and notify NAPI done.
 */
static void edma_ppeds_service_status_update(nss_dp_ppeds_handle_t *ppeds_handle, bool enable)
{
	struct edma_ppeds *ppeds_node = container_of(ppeds_handle, struct edma_ppeds, ppeds_handle);
	if (enable) {
		set_bit(EDMA_PPEDS_SERVICE_STOP_BIT, &ppeds_node->service_running);
	} else {
		clear_bit(EDMA_PPEDS_SERVICE_STOP_BIT, &ppeds_node->service_running);

		if ((!ppeds_node->service_running) &&
				(ppeds_node->ops->notify_napi_done)) {
			ppeds_node->ops->notify_napi_done(&ppeds_node->ppeds_handle);
		}
	}
}

/*
 * edma_ppeds_ops
 *	PPE-DS operations
 */
struct nss_dp_ppeds_ops edma_ppeds_ops = {
	.alloc			=	edma_ppeds_inst_alloc,
	.reg			=	edma_ppeds_inst_register,
	.start 			=	edma_ppeds_inst_start,
	.refill			=	edma_ppeds_inst_refill,
	.stop			=	edma_ppeds_inst_stop,
	.free			=	edma_ppeds_inst_free,
	.get_queues		=	edma_ppeds_get_ppe_queues,
	.set_rx_cons_idx	=	edma_ppeds_set_rx_cons_idx,
	.set_tx_prod_idx	=	edma_ppeds_set_tx_prod_idx,
	.get_tx_cons_idx	=	edma_ppeds_get_tx_cons_idx,
	.get_rx_prod_idx	=	edma_ppeds_get_rx_prod_idx,
	.get_rxfill_cons_idx	=	edma_ppeds_get_rxfill_cons_idx,
	.set_rxfill_prod_idx	=	edma_ppeds_set_rxfill_prod_idx,
	.enable_rx_reap_intr	=	edma_ppeds_enable_rx_reap_intr,
	.service_status_update	=	edma_ppeds_service_status_update,
};
