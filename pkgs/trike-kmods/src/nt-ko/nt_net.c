// SPDX-License-Identifier: GPL-2.0-only
/*
 * trike-nt0: Layer-2 virtual Ethernet peer for the LiberNT sibling kernel.
 *
 * Host Linux sees a standard Ethernet net_device ("trike-nt0", MAC 52:54:00:54:52:00)
 * that can be bridged into a Linux L2 switch (br0) or routed/NAT'd to the uplink.
 * LiberNT's NDIS 6 miniport (fki_net.sys, MAC 52:54:00:54:52:01) exchanges raw
 * IEEE 802.3 Ethernet frames via NT_FKI_CALL_NET_TX / NT_FKI_CALL_NET_RX.
 */
#include <linux/module.h>
#include <linux/kernel.h>
#include <linux/netdevice.h>
#include <linux/etherdevice.h>
#include <linux/skbuff.h>
#include <linux/spinlock.h>
#include <linux/mm.h>
#include <linux/vmalloc.h>
#include "../fki-ko/fki.h"
#include "nt_net.h"

#define NT_NET_RING_SLOTS   256U
#define NT_NET_MAX_FRAME    2048U
#define NT_NET_MTU          1500U

struct nt_net_slot {
	u16 len;
	u8  data[NT_NET_MAX_FRAME];
};

struct nt_net_priv {
	spinlock_t rx_lock;
	struct nt_net_slot *rx_ring;	/* Linux -> NT frames */
	u32 rx_head;
	u32 rx_tail;
	u32 rx_count;
	u8  nt_mac[ETH_ALEN];
};

static struct net_device *nt_netdev;
static const u8 nt_host_mac[ETH_ALEN] = { 0x52, 0x54, 0x00, 0x54, 0x52, 0x00 };
static const u8 nt_peer_mac[ETH_ALEN] = { 0x52, 0x54, 0x00, 0x54, 0x52, 0x01 };

static int nt_net_open(struct net_device *dev)
{
	netif_carrier_on(dev);
	netif_start_queue(dev);
	return 0;
}

static int nt_net_stop(struct net_device *dev)
{
	netif_stop_queue(dev);
	netif_carrier_off(dev);
	return 0;
}

/*
 * Linux transmits an Ethernet frame out of trike-nt0 -> enqueue into NT's RX ring.
 */
static netdev_tx_t nt_net_xmit(struct sk_buff *skb, struct net_device *dev)
{
	struct nt_net_priv *priv = netdev_priv(dev);
	unsigned long flags;
	unsigned int len;

	if (skb_linearize(skb)) {
		dev->stats.tx_dropped++;
		dev_kfree_skb_any(skb);
		return NETDEV_TX_OK;
	}

	len = skb->len;
	if (len < ETH_HLEN || len > NT_NET_MAX_FRAME) {
		dev->stats.tx_dropped++;
		dev_kfree_skb_any(skb);
		return NETDEV_TX_OK;
	}

	spin_lock_irqsave(&priv->rx_lock, flags);
	if (priv->rx_count >= NT_NET_RING_SLOTS) {
		/* Drop oldest or drop incoming; drop incoming and count tx_dropped */
		dev->stats.tx_dropped++;
	} else {
		struct nt_net_slot *slot = &priv->rx_ring[priv->rx_tail];
		slot->len = (u16)len;
		memcpy(slot->data, skb->data, len);
		priv->rx_tail = (priv->rx_tail + 1U) % NT_NET_RING_SLOTS;
		priv->rx_count++;
		dev->stats.tx_packets++;
		dev->stats.tx_bytes += len;
	}
	spin_unlock_irqrestore(&priv->rx_lock, flags);

	dev_kfree_skb_any(skb);
	return NETDEV_TX_OK;
}

static const struct net_device_ops nt_netdev_ops = {
	.ndo_open       = nt_net_open,
	.ndo_stop       = nt_net_stop,
	.ndo_start_xmit = nt_net_xmit,
};

int nt_net_init(void)
{
	struct net_device *dev;
	struct nt_net_priv *priv;
	int err;

	if (nt_netdev)
		return 0;

	dev = alloc_etherdev(sizeof(struct nt_net_priv));
	if (!dev)
		return -ENOMEM;

	strscpy(dev->name, "trike-nt0", IFNAMSIZ);
	dev->netdev_ops = &nt_netdev_ops;
	dev->mtu = NT_NET_MTU;
	dev->min_mtu = ETH_MIN_MTU;
	dev->max_mtu = NT_NET_MTU;
	dev->flags |= IFF_BROADCAST | IFF_MULTICAST;
	eth_hw_addr_set(dev, nt_host_mac);

	priv = netdev_priv(dev);
	spin_lock_init(&priv->rx_lock);
	memcpy(priv->nt_mac, nt_peer_mac, ETH_ALEN);
	priv->rx_ring = kvzalloc(NT_NET_RING_SLOTS * sizeof(struct nt_net_slot), GFP_KERNEL);
	if (!priv->rx_ring) {
		free_netdev(dev);
		return -ENOMEM;
	}

	err = register_netdev(dev);
	if (err) {
		kvfree(priv->rx_ring);
		free_netdev(dev);
		return err;
	}

	netif_carrier_on(dev);
	nt_netdev = dev;
	pr_info("nt: registered L2 Ethernet peer %s (host %pM, nt %pM)\n",
		dev->name, nt_host_mac, nt_peer_mac);
	return 0;
}

void nt_net_exit(void)
{
	struct net_device *dev = nt_netdev;
	struct nt_net_priv *priv;

	if (!dev)
		return;
	nt_netdev = NULL;
	priv = netdev_priv(dev);
	unregister_netdev(dev);
	if (priv->rx_ring) {
		kvfree(priv->rx_ring);
		priv->rx_ring = NULL;
	}
	free_netdev(dev);
}

int nt_net_get_info(struct nt_fki_net_info *info)
{
	struct net_device *dev = nt_netdev;
	struct nt_net_priv *priv;
	unsigned long flags;

	if (!info)
		return -EINVAL;
	memset(info, 0, sizeof(*info));
	memcpy(info->mac, nt_peer_mac, ETH_ALEN);
	info->mtu = NT_NET_MTU;
	if (!dev)
		return 0;

	priv = netdev_priv(dev);
	info->link_up = netif_running(dev) ? 1U : 0U;
	spin_lock_irqsave(&priv->rx_lock, flags);
	info->rx_pending = priv->rx_count;
	spin_unlock_irqrestore(&priv->rx_lock, flags);
	return 0;
}

static void nt_net_tx_body(void *p)
{
	struct sk_buff *skb = p;

	local_irq_enable();
	netif_rx(skb);
	local_irq_disable();
}

/*
 * LiberNT (fki_net.sys) transmits a raw Ethernet frame -> inject into Linux via netif_rx().
 */
int nt_net_tx_from_nt(const void *frame, size_t len)
{
	struct net_device *dev = nt_netdev;
	struct sk_buff *skb;

	if (!dev || !frame || len < ETH_HLEN || len > NT_NET_MAX_FRAME)
		return -EINVAL;

	if (!netif_running(dev)) {
		dev->stats.rx_dropped++;
		return 0;
	}

	skb = netdev_alloc_skb_ip_align(dev, len);
	if (!skb) {
		dev->stats.rx_dropped++;
		return -ENOMEM;
	}

	skb_put_data(skb, frame, len);
	skb->protocol = eth_type_trans(skb, dev);
	skb->ip_summed = CHECKSUM_NONE;

	dev->stats.rx_packets++;
	dev->stats.rx_bytes += len;

	fki_linux_runs_ext(nt_net_tx_body, skb);
	return 0;
}

/*
 * LiberNT (fki_net.sys) polls/drains one raw Ethernet frame from Linux -> NT RX ring.
 */
size_t nt_net_rx_to_nt(void *buf, size_t max_len)
{
	struct net_device *dev = nt_netdev;
	struct nt_net_priv *priv;
	unsigned long flags;
	size_t out_len = 0;

	if (!dev || !buf || max_len < ETH_HLEN)
		return 0;

	priv = netdev_priv(dev);
	spin_lock_irqsave(&priv->rx_lock, flags);
	if (priv->rx_count > 0) {
		struct nt_net_slot *slot = &priv->rx_ring[priv->rx_head];
		if (slot->len <= max_len) {
			out_len = slot->len;
			memcpy(buf, slot->data, out_len);
		}
		priv->rx_head = (priv->rx_head + 1U) % NT_NET_RING_SLOTS;
		priv->rx_count--;
	}
	spin_unlock_irqrestore(&priv->rx_lock, flags);
	return out_len;
}
