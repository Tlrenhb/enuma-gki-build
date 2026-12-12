// SPDX-License-Identifier: GPL-2.0-only
/*
 * Copyright (c) 2014, The Linux Foundation. All rights reserved.
 *
 * Regmap divider with flags support for the 7nm DSI PLL.
 */

#include <linux/kernel.h>
#include <linux/bitops.h>
#include <linux/regmap.h>
#include <linux/export.h>

#include "pll_7nm_div.h"

static inline struct pll_7nm_div *to_pll_7nm_div(struct clk_hw *hw)
{
	return container_of(to_clk_regmap(hw), struct pll_7nm_div, clkr);
}

static long pll_7nm_div_round_rate(struct clk_hw *hw, unsigned long rate,
				   unsigned long *prate)
{
	struct pll_7nm_div *divider = to_pll_7nm_div(hw);

	return divider_round_rate(hw, rate, prate, divider->table,
				  divider->width,
				  CLK_DIVIDER_ROUND_CLOSEST |
				  divider->flags);
}

static int pll_7nm_div_set_rate(struct clk_hw *hw, unsigned long rate,
				unsigned long parent_rate)
{
	struct pll_7nm_div *divider = to_pll_7nm_div(hw);
	struct clk_regmap *clkr = &divider->clkr;
	u32 div;

	div = divider_get_val(rate, parent_rate, divider->table,
			      divider->width, CLK_DIVIDER_ROUND_CLOSEST |
			      divider->flags);

	return regmap_update_bits(clkr->regmap, divider->reg,
				  (BIT(divider->width) - 1) << divider->shift,
				  div << divider->shift);
}

static unsigned long pll_7nm_div_recalc_rate(struct clk_hw *hw,
					     unsigned long parent_rate)
{
	struct pll_7nm_div *divider = to_pll_7nm_div(hw);
	struct clk_regmap *clkr = &divider->clkr;
	u32 div;

	regmap_read(clkr->regmap, divider->reg, &div);
	div >>= divider->shift;
	div &= BIT(divider->width) - 1;

	return divider_recalc_rate(hw, parent_rate, div, divider->table,
				   CLK_DIVIDER_ROUND_CLOSEST | divider->flags,
				   divider->width);
}

const struct clk_ops pll_7nm_div_ops = {
	.round_rate = pll_7nm_div_round_rate,
	.set_rate = pll_7nm_div_set_rate,
	.recalc_rate = pll_7nm_div_recalc_rate,
};
