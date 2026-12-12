/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Compatibility definitions for LLCC system-cache staling mode.
 *
 * The staling APIs are only used by display targets that advertise
 * SDE_FEATURE_SYS_CACHE_STALING (newer SoCs than Kona).  Kernels whose
 * llcc-qcom.h predates the staling API (e.g. ACK/GKI) get no-op
 * callbacks, which matches the fact that their LLCC driver cannot
 * configure staling mode.
 */

#ifndef __SDE_LLCC_COMPAT_H__
#define __SDE_LLCC_COMPAT_H__

#include <linux/soc/qcom/llcc-qcom.h>

#ifndef LLCC_STALING_MODE_CAPACITY

enum llcc_staling_mode {
	LLCC_STALING_MODE_CAPACITY,
	LLCC_STALING_MODE_NOTIFY,
	LLCC_STALING_MODE_MAX
};

struct llcc_staling_mode_params {
	enum llcc_staling_mode staling_mode;
};

static inline int llcc_configure_staling_mode(struct llcc_slice_desc *desc,
		struct llcc_staling_mode_params *p)
{
	return -EOPNOTSUPP;
}

static inline int llcc_notif_staling_inc_counter(
		struct llcc_slice_desc *desc)
{
	return -EOPNOTSUPP;
}

#endif /* LLCC_STALING_MODE_CAPACITY */

#endif /* __SDE_LLCC_COMPAT_H__ */
