// SPDX-License-Identifier: GPL-2.0
/*
 * Legacy /dev/ion ABI for the enuma (SM8250) QSEE HALs.
 *
 * The stock Android 15 userspace (libQSEEComAPI.so -> libion.so) still
 * allocates QSEE shared buffers through /dev/ion using the Android 4.19
 * ION ioctl ABI. This shim serves that ABI on top of the DMA-BUF CMA heap
 * exporter, for the two pools the QSEE stack actually uses:
 *
 *   ion heap 27 "qsecom"    -> qseecom_region    (qseecom_mem phandle)
 *   ion heap 19 "qsecom_ta" -> qseecom_ta_region (qseecom_ta_mem phandle)
 *
 * Both are ION_HEAP_TYPE_DMA (reusable CMA) pools in the stock DT. The
 * buffers are ordinary HLOS memory that the qseecom driver assigns to QSEE
 * through SCM, so no secure heap or security flag is emulated here.
 *
 * Only ION_IOC_ALLOC and ION_IOC_HEAP_QUERY are implemented. Every other
 * command returns -ENOTTY, which is also how libion detects the new ABI:
 * it probes the old ION_IOC_FREE (0xc0044901) and treats -ENOTTY as "not
 * legacy".
 */

#include <linux/bits.h>
#include <linux/compat.h>
#include <linux/dma-buf.h>
#include <linux/dma-heap.h>
#include <linux/fcntl.h>
#include <linux/file.h>
#include <linux/init.h>
#include <linux/ioctl.h>
#include <linux/miscdevice.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/of_reserved_mem.h>
#include <linux/string.h>
#include <linux/uaccess.h>

#include "cma_heap.h"

/* Android 4.19 ION UAPI (drivers/staging/android/uapi/ion.h). */
#define ION_IOC_MAGIC		'I'
#define ION_FLAG_CACHED		1
#define ION_HEAP_TYPE_DMA	4
#define MAX_HEAP_NAME		32

struct ion_allocation_data {
	__u64 len;
	__u32 heap_id_mask;
	__u32 flags;
	__u32 fd;
	__u32 unused;
};

struct ion_heap_data {
	char name[MAX_HEAP_NAME];
	__u32 type;
	__u32 heap_id;
	__u32 reserved0;
	__u32 reserved1;
	__u32 reserved2;
};

struct ion_heap_query {
	__u32 cnt;
	__u32 reserved0;
	__u64 heaps;
	__u32 reserved1;
	__u32 reserved2;
};

#define ION_IOC_ALLOC		_IOWR(ION_IOC_MAGIC, 0, struct ion_allocation_data)
#define ION_IOC_HEAP_QUERY	_IOWR(ION_IOC_MAGIC, 8, struct ion_heap_query)

/*
 * Pin the ABI to the constants captured from the device libion.so
 * (ION_IOC_ALLOC 0xc0184900, ION_IOC_HEAP_QUERY 0xc0184908). The layouts
 * are identical for 32-bit compat clients: all members are fixed-width
 * and the heaps buffer is passed as a __u64 address.
 */
static_assert(sizeof(struct ion_allocation_data) == 24);
static_assert(sizeof(struct ion_heap_query) == 24);
static_assert(sizeof(struct ion_heap_data) == 52);

struct enuma_ion_heap {
	unsigned int id;	/* stock ion heap id, a bit in heap_id_mask */
	const char *name;	/* stock ion heap name, reported by HEAP_QUERY */
	const char *pool;	/* DT phandle property on the qseecom node */
	struct cma *cma;
};

/* Descending id order matches the stock allocation priority. */
static struct enuma_ion_heap enuma_ion_heaps[] = {
	{ .id = 27, .name = "qsecom",    .pool = "qseecom_mem" },
	{ .id = 19, .name = "qsecom_ta", .pool = "qseecom_ta_mem" },
};

struct enuma_cma_lookup {
	const struct reserved_mem *rmem;
	struct cma *cma;
};

static int enuma_cma_match(struct cma *cma, void *data)
{
	struct enuma_cma_lookup *lookup = data;

	if (cma_get_base(cma) == lookup->rmem->base &&
	    cma_get_size(cma) == lookup->rmem->size) {
		lookup->cma = cma;
		return 1;
	}
	return 0;
}

/*
 * Find the CMA area that backs the firmware's reserved-memory region.
 */
static struct cma *enuma_ion_pool_cma(struct device_node *marker,
				      const char *prop)
{
	struct enuma_cma_lookup lookup;
	struct reserved_mem *rmem;
	struct device_node *pool;

	pool = of_parse_phandle(marker, prop, 0);
	if (!pool) {
		pr_err("enuma_ion: missing %s phandle\n", prop);
		return NULL;
	}
	rmem = of_reserved_mem_lookup(pool);
	of_node_put(pool);
	if (!rmem) {
		pr_err("enuma_ion: %s is not a reserved-memory region\n", prop);
		return NULL;
	}

	lookup.rmem = rmem;
	lookup.cma = NULL;
	cma_for_each_area(enuma_cma_match, &lookup);
	if (!lookup.cma)
		pr_err("enuma_ion: no CMA area for %s (%s)\n", prop, rmem->name);
	return lookup.cma;
}

/*
 * gralloc (qdgralloc) allocates GPU/display buffers through the legacy
 * "system" heap (id 25). Back it with the ACK system dma-heaps: cached
 * requests use "system", uncached (flags=0) use "system-uncached". The
 * QSEE CMA heaps below only serve ION_FLAG_CACHED buffers.
 */
#define ION_HEAP_ID_SYSTEM	25

static struct dma_buf *enuma_ion_system_alloc(u64 len, u32 flags)
{
	static struct dma_heap *cached_heap, *uncached_heap;
	struct dma_heap *heap;

	if (flags & ION_FLAG_CACHED) {
		if (!cached_heap)
			cached_heap = dma_heap_find("system");
		heap = cached_heap;
	} else {
		if (!uncached_heap)
			uncached_heap = dma_heap_find("system-uncached");
		heap = uncached_heap;
	}
	if (!heap)
		return ERR_PTR(-ENODEV);
	return dma_heap_buffer_alloc(heap, len, O_RDWR, 0);
}

static long enuma_ion_alloc(struct ion_allocation_data *data, void __user *arg)
{
	struct enuma_ion_heap *h;
	struct dma_buf *dmabuf;
	int i, fd, ret;

	if (!data->len)
		return -EINVAL;

	ret = -ENODEV;
	dmabuf = ERR_PTR(-ENODEV);

	/* gralloc system heap (id 25): cached or uncached pages. */
	if (data->heap_id_mask & BIT(ION_HEAP_ID_SYSTEM)) {
		dmabuf = enuma_ion_system_alloc(data->len, data->flags);
		if (!IS_ERR(dmabuf))
			ret = 0;
		else
			ret = PTR_ERR(dmabuf);
	}

	/*
	 * QSEE CMA heaps: stock tries matching heaps in descending id order
	 * until one succeeds. They provide cached mappings only; secure/CP
	 * flags need secure heaps, which are deliberately not emulated.
	 */
	if (ret && data->flags == ION_FLAG_CACHED) {
		for (i = 0; i < ARRAY_SIZE(enuma_ion_heaps); i++) {
			h = &enuma_ion_heaps[i];
			if (!(data->heap_id_mask & BIT(h->id)))
				continue;
			if (data->len > cma_get_size(h->cma)) {
				ret = -ENOMEM;
				continue;
			}
			dmabuf = cma_heap_alloc_dmabuf(h->cma, h->name, data->len, O_RDWR);
			if (!IS_ERR(dmabuf)) {
				ret = 0;
				break;
			}
			ret = PTR_ERR(dmabuf);
			if (ret == -EINTR)
				break;
		}
	}
	if (ret)
		return ret;

	/*
	 * Reserve the fd, copy out, then publish. On copy failure the fd
	 * was never visible to userspace, so there is no close/reuse race
	 * and nothing to leak. Stock ion installs the fd with O_CLOEXEC
	 * and exports the buffer with O_RDWR.
	 */
	fd = get_unused_fd_flags(O_CLOEXEC);
	if (fd < 0) {
		dma_buf_put(dmabuf);
		return fd;
	}
	data->fd = fd;
	if (copy_to_user(arg, data, sizeof(*data))) {
		put_unused_fd(fd);
		dma_buf_put(dmabuf);
		return -EFAULT;
	}
	fd_install(fd, dmabuf->file);
	return 0;
}

#define ENUMA_ION_NUM_HEAPS	(ARRAY_SIZE(enuma_ion_heaps) + 1)

static long enuma_ion_query(struct ion_heap_query *query)
{
	struct ion_heap_data hdata[ENUMA_ION_NUM_HEAPS];
	u32 i, cnt;

	if (query->reserved0 || query->reserved1 || query->reserved2)
		return -EINVAL;

	/* No buffer: report the heap count, like stock ion_query_heaps. */
	if (!query->heaps) {
		query->cnt = ENUMA_ION_NUM_HEAPS;
		return 0;
	}
	if (!query->cnt)
		return -EINVAL;

	cnt = min_t(u32, query->cnt, ENUMA_ION_NUM_HEAPS);
	memset(hdata, 0, sizeof(hdata));
	/* gralloc system heap first, then the QSEE CMA heaps. */
	strscpy(hdata[0].name, "system", MAX_HEAP_NAME);
	hdata[0].type = ION_HEAP_TYPE_DMA;
	hdata[0].heap_id = ION_HEAP_ID_SYSTEM;
	for (i = 1; i < cnt; i++) {
		strscpy(hdata[i].name, enuma_ion_heaps[i - 1].name, MAX_HEAP_NAME);
		hdata[i].type = ION_HEAP_TYPE_DMA;
		hdata[i].heap_id = enuma_ion_heaps[i - 1].id;
	}
	if (copy_to_user(u64_to_user_ptr(query->heaps), hdata,
			 cnt * sizeof(hdata[0])))
		return -EFAULT;
	query->cnt = cnt;
	return 0;
}

static long enuma_ion_ioctl(struct file *file, unsigned int cmd,
			    unsigned long arg)
{
	union {
		struct ion_allocation_data alloc;
		struct ion_heap_query query;
	} data;
	long ret;

	if (cmd != ION_IOC_ALLOC && cmd != ION_IOC_HEAP_QUERY)
		return -ENOTTY;
	if (copy_from_user(&data, (void __user *)arg, _IOC_SIZE(cmd)))
		return -EFAULT;

	if (cmd == ION_IOC_ALLOC) {
		/* Copies out itself, ordered against the fd publication. */
		return enuma_ion_alloc(&data.alloc, (void __user *)arg);
	}
	ret = enuma_ion_query(&data.query);
	if (ret)
		return ret;

	if (copy_to_user((void __user *)arg, &data, _IOC_SIZE(cmd)))
		return -EFAULT;
	return 0;
}

static const struct file_operations enuma_ion_fops = {
	.owner		= THIS_MODULE,
	.unlocked_ioctl	= enuma_ion_ioctl,
#ifdef CONFIG_COMPAT
	.compat_ioctl	= compat_ptr_ioctl,
#endif
};

static struct miscdevice enuma_ion_misc = {
	.minor	= MISC_DYNAMIC_MINOR,
	.name	= "ion",
	.fops	= &enuma_ion_fops,
};

static int __init enuma_ion_init(void)
{
	struct device_node *marker;
	u32 board;
	int i;

	if (!of_machine_is_compatible("qcom,kona") ||
	    of_property_read_u32(of_root, "qcom,board-id", &board) || board != 0x2e)
		return -ENODEV;

	marker = of_find_compatible_node(NULL, NULL, "qcom,qseecom");
	if (!marker)
		return -ENODEV;
	if (!of_property_read_bool(marker, "qcom,enuma-qseecom")) {
		of_node_put(marker);
		return -ENODEV;
	}

	for (i = 0; i < ARRAY_SIZE(enuma_ion_heaps); i++) {
		enuma_ion_heaps[i].cma = enuma_ion_pool_cma(marker, enuma_ion_heaps[i].pool);
		if (!enuma_ion_heaps[i].cma) {
			of_node_put(marker);
			return -ENODEV;
		}
	}
	of_node_put(marker);
	return misc_register(&enuma_ion_misc);
}

module_init(enuma_ion_init);
MODULE_DESCRIPTION("enuma legacy /dev/ion ABI for QSEE HALs");
MODULE_LICENSE("GPL");
MODULE_IMPORT_NS(DMA_BUF);
