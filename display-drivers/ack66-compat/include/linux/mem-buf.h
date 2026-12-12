/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Minimal mem-buf interface used by the display driver.
 *
 * ACK/GKI has no QTI mem-buf driver, so no dma-buf can carry a mem-buf
 * VM permission list.  -EINVAL tells msm_gem_prime that the buffer is
 * a plain (non mem-buf) dma-buf.  The only exporters available on the
 * Kona bring-up are this tree's GEM, the DMA heaps and enuma_ion, none
 * of which can create a protected buffer (enuma_ion rejects all flags
 * except ION_FLAG_CACHED and does not implement secure heaps).
 */

#ifndef _MEM_BUF_H
#define _MEM_BUF_H

#include <linux/dma-buf.h>
#include <linux/errno.h>

static inline int mem_buf_dma_buf_copy_vmperm(struct dma_buf *dmabuf,
		int **vmids, int **perms, int *nr_acl_entries)
{
	return -EINVAL;
}

#endif /* _MEM_BUF_H */
