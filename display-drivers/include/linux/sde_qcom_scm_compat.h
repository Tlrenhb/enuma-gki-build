/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Additional QCOM SCM calls used by the display driver that are not
 * declared by all kernel trees.  The declarations match the QTI SCM
 * driver; the kernel must still provide the implementation.
 */

#ifndef __SDE_QCOM_SCM_COMPAT_H__
#define __SDE_QCOM_SCM_COMPAT_H__

#include <linux/types.h>
#include <linux/kconfig.h>

#if IS_ENABLED(CONFIG_QCOM_SCM_MEM_PROTECT_SD_CTRL)
extern int qcom_scm_mem_protect_sd_ctrl(u32 devid, phys_addr_t mem_addr,
					u64 mem_size, u32 vmid);
#else
/*
 * The vendor SCM extension is not present in ACK/GKI.  Secure display
 * VMID switching is therefore unavailable; non-secure display does not
 * call this path.
 */
static inline int qcom_scm_mem_protect_sd_ctrl(u32 devid,
		phys_addr_t mem_addr, u64 mem_size, u32 vmid)
{
	return -EOPNOTSUPP;
}
#endif

#endif /* __SDE_QCOM_SCM_COMPAT_H__ */
