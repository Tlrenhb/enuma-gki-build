/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Compile-only subset of the QCOM mem-buf API used by KGSL 15.0.
 * The full vendor header pulls in Gunyah headers absent from ACK 6.6.
 * Prototypes are copied verbatim from the QCOM 6.6 header; the
 * implementation (CONFIG_QCOM_MEM_BUF) is not present in enuma ACK 6.6.
 */
#ifndef _MEM_BUF_H
#define _MEM_BUF_H

#include <linux/types.h>
#include <linux/dma-buf.h>

bool mem_buf_dma_buf_exclusive_owner(struct dma_buf *dmabuf);
int mem_buf_dma_buf_copy_vmperm(struct dma_buf *dmabuf, int **vmids, int **perms,
		int *nr_acl_entries);

#endif /* _MEM_BUF_H */
