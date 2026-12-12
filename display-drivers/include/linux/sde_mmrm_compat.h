/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Compatibility definitions for building the display techpack against a
 * kernel that does not provide the QTI MMRM driver (e.g. ACK/GKI).
 *
 * The display driver only switches a clock to MMRM-based DVFS when the
 * DT node carries "clock-mmrm" and the MMRM driver reports the clock
 * domain as supported.  With the stubs below no MMRM client is ever
 * registered, so clock scaling keeps using the regular clk_set_rate()
 * path.
 */

#ifndef __SDE_MMRM_COMPAT_H__
#define __SDE_MMRM_COMPAT_H__

#include <linux/types.h>
#include <linux/kconfig.h>

struct clk;
struct mmrm_client;

enum mmrm_client_type {
	MMRM_CLIENT_CLOCK = 0,
};

enum mmrm_client_domain {
	MMRM_CLIENT_DOMAIN_DISPLAY = 0,
};

enum mmrm_client_priority {
	MMRM_CLIENT_PRIOR_LOW = 0,
};

enum mmrm_client_notifier_cb_type {
	MMRM_CLIENT_RESOURCE_VALUE_CHANGE = 0,
};

enum mmrm_client_data_flags {
	MMRM_CLIENT_DATA_FLAG_RESERVE_ONLY = BIT(0),
};

struct mmrm_client_notifier_data {
	enum mmrm_client_notifier_cb_type cb_type;
	void *pvt_data;
	union {
		struct {
			unsigned long new_val;
			unsigned long old_val;
		} val_chng;
	} cb_data;
};

struct mmrm_client_desc {
	enum mmrm_client_type client_type;
	enum mmrm_client_priority priority;
	void *pvt_data;
	int (*notifier_callback_fn)(struct mmrm_client_notifier_data *data);
	struct {
		struct {
			char name[32];
			enum mmrm_client_domain client_domain;
			u32 client_id;
			struct clk *clk;
		} desc;
	} client_info;
};

struct mmrm_client_data {
	u32 num_hw_blocks;
	u32 flags;
};

static inline bool mmrm_client_check_scaling_supported(
		enum mmrm_client_type client_type,
		enum mmrm_client_domain domain)
{
	return false;
}

static inline struct mmrm_client *mmrm_client_register(
		struct mmrm_client_desc *desc)
{
	return NULL;
}

static inline int mmrm_client_deregister(struct mmrm_client *client)
{
	return 0;
}

static inline int mmrm_client_set_value(struct mmrm_client *client,
		struct mmrm_client_data *data, u64 value)
{
	return 0;
}

#endif /* __SDE_MMRM_COMPAT_H__ */
