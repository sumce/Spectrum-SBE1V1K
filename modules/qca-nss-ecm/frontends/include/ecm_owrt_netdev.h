/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef ECM_OWRT_NETDEV_H
#define ECM_OWRT_NETDEV_H
#include <linux/netdevice.h>
#include <linux/if_arp.h>
#include <linux/if_vlan.h>
#include <linux/if_bridge.h>
#include <net/rtnetlink.h>

/* Linux 6.12 has no QSDK priv_flags_ext. Use local masks for ECM only. */
#define IFF_EXT_ETH_L2TPV3 BIT(0)
#define IFF_EXT_GRE_V4_TAP BIT(1)
#define IFF_EXT_GRE_V6_TAP BIT(2)
#define IFF_EXT_HW_NO_OFFLOAD BIT(3)
#define IFF_EXT_PPP_L2TPV2 BIT(4)
#define IFF_EXT_PPP_L2TPV3 BIT(5)
#define IFF_EXT_PPP_PPTP BIT(6)
#define IFF_EXT_TUN_TAP BIT(7)

static inline unsigned int ecm_netdev_flags(const struct net_device *dev)
{
	const char *kind;

	if (!dev)
		return IFF_EXT_HW_NO_OFFLOAD;
	/* Leave all PPP variants in Linux when no vendor channel API is available. */
	if (dev->type == ARPHRD_PPP)
		return IFF_EXT_PPP_L2TPV2 | IFF_EXT_PPP_L2TPV3 |
		       IFF_EXT_PPP_PPTP | IFF_EXT_HW_NO_OFFLOAD;
	if (dev->type != ARPHRD_ETHER)
		return IFF_EXT_HW_NO_OFFLOAD;
	kind = dev->rtnl_link_ops ? dev->rtnl_link_ops->kind : NULL;
	if (kind) {
		if (!strcmp(kind, "gretap"))
			return IFF_EXT_GRE_V4_TAP | IFF_EXT_HW_NO_OFFLOAD;
		if (!strcmp(kind, "ip6gretap"))
			return IFF_EXT_GRE_V6_TAP | IFF_EXT_HW_NO_OFFLOAD;
		if (!strcmp(kind, "l2tpeth"))
			return IFF_EXT_ETH_L2TPV3 | IFF_EXT_HW_NO_OFFLOAD;
		if (!strcmp(kind, "tun"))
			return IFF_EXT_TUN_TAP | IFF_EXT_HW_NO_OFFLOAD;
		if (!netif_is_bridge_master(dev) && !is_vlan_dev(dev))
			return IFF_EXT_HW_NO_OFFLOAD;
	}
	return 0;
}
#endif
