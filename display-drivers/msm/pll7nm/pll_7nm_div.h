/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Regmap divider with divider flags, ported from the Qualcomm clock
 * driver used by the 7nm DSI PLL.  The upstream clk-regmap divider
 * dropped the flags/table fields, but the 7nm PLL divider instances
 * rely on CLK_DIVIDER_POWER_OF_TWO and CLK_DIVIDER_ONE_BASED.
 */

#ifndef __PLL_7NM_DIV_H
#define __PLL_7NM_DIV_H

#include <linux/clk-provider.h>
#include "clk-regmap.h"

struct pll_7nm_div {
	u32			reg;
	u32			shift;
	u32			width;
	u32			flags;
	const struct clk_div_table	*table;
	struct clk_regmap	clkr;
};

extern const struct clk_ops pll_7nm_div_ops;

#endif
