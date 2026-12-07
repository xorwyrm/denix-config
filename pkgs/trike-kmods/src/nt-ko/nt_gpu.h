/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef NT_GPU_H
#define NT_GPU_H

#include "nt_fki_abi.h"

int nt_gpu_init(void);
void nt_gpu_exit(void);
int nt_gpu_rpc(struct nt_fki_gpu_rpc_req *req);
int nt_gpu_map(struct nt_fki_gpu_map_req *req);

#endif
