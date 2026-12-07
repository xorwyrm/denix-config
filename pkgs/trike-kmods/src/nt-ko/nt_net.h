/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * True sibling Layer-2 virtual Ethernet NIC (trike-nt0) for LiberNT (nt.ko).
 * Passes raw Ethernet frames between Linux's netdev stack and LiberNT's
 * native NDIS miniport (fki_net.sys) -> ndis.sys -> tcpip.sys -> afd.sys.
 */
#ifndef _NT_NET_H
#define _NT_NET_H

#include <linux/types.h>
#include "nt_fki_abi.h"

int nt_net_init(void);
void nt_net_exit(void);

int nt_net_get_info(struct nt_fki_net_info *info);
int nt_net_tx_from_nt(const void *frame, size_t len);
size_t nt_net_rx_to_nt(void *buf, size_t max_len);

#endif
