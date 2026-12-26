/*
 * sfe_trustsec.h
 *	Shortcut flow acceleration for trustsec
 *
 * Copyright (c) 2022, Qualcomm Innovation Center, Inc. All rights reserved.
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

#ifndef __SFE_TRUSTSEC_H
#define __SFE_TRUSTSEC_H

/* TrustSec is left to Linux. Refuse tagged rules at creation and
 * return tagged ingress frames to their native handler before parsing.
 */
#ifndef ETH_P_TRSEC
#define ETH_P_TRSEC 0x8909
#endif

static inline bool sfe_trustsec_validate_ingress_sgt(struct sk_buff *skb,
		bool sgt_valid, struct sfe_trustsec_hdr *hdr,
		struct sfe_l2_info *l2_info)
{
	return !sgt_valid && !sfe_l2_parse_flag_check(l2_info, SFE_L2_PARSE_FLAGS_TRUSTSEC_INGRESS);
}

#endif
