// SPDX-License-Identifier: GPL-2.0
/*
 * enuma (Xiaomi Pad 5 Pro 5G, Kona/SM8250) display power binding fixup.
 *
 * The vendor 4.19/5.15 tree from vendor_boot feeds the display stack from
 * the PM8150A S4 "mmcx" ARC regulator (RPMh resource "mmcx.lvl"): the SDE
 * node has mmcx-supply plus a qcom,platform-supply-entries child, dispcc has
 * vdd_mm-supply, and the tree has no RPMh power domain at all.  Before the
 * tree is unflattened this rewrites those nodes to the upstream binding:
 *
 *   SDE (qcom,sde-kms) -> MDSS_GDSC (kona-dispcc) -> MMCX (rpmhpd)
 *
 * The SDE keeps its vendor clocks, clock-rate and #power-domain-cells.  The
 * vendor supply references are dropped so the display power path can neither
 * fall back to a dummy regulator nor defer on a missing provider, and the
 * legacy mmcx ARC regulator is disabled so rpmhpd is the only provider that
 * votes mmcx.lvl.
 *
 * The synthesized RPMh power domain uses the narrow
 * "qcom,sm8250-mmcx-rpmhpd" compatible, which registers only MMCX/MMCX_AO.
 * The generic "qcom,sm8250-rpmhpd" compatible also registers CX/MX/EBI/LCX/
 * LMX/GFX, and its sync_state would vote corner 0 on those rails while the
 * vendor tree still owns them through its own ARC regulators.
 *
 * The fixup is opt-in (enuma_display_power=1) and refuses to touch a tree
 * that does not match the vendor layout it was written for.
 */

#include <linux/init.h>
#include <linux/kernel.h>
#include <linux/libfdt.h>
#include <linux/of_device.h>
#include <linux/platform_device.h>
#include <linux/slab.h>
#include <linux/string.h>
#include <linux/workqueue.h>

#include <dt-bindings/clock/qcom,dispcc-sm8250.h>
#include <dt-bindings/power/qcom,rpmhpd.h>
#include <dt-bindings/clock/qcom,rpmh.h>
#include <dt-bindings/mailbox/qcom-ipcc.h>

#include "enuma_fdt.h"

#define ENUMA_SDE_PATH		"/soc/qcom,mdss_mdp@ae00000"
#define ENUMA_DISPCC_PATH	"/soc/qcom,dispcc@af00000"
#define ENUMA_RSC_PATH		"/soc/rsc@18200000"

/*
 * The remoteproc module stack is loaded by the ramdisk init long after the
 * initcalls have run, so a plain initcall can never observe whether
 * qcom_q6v5_pas bound to the ADSP/SLPI nodes.  When enuma_pas_report=1 this
 * walks the platform bus from a delayed work item once the modules are in,
 * and prints the device state plus every registered driver that would match.
 */
static bool enuma_pas_report_enable;

static int __init enuma_pas_report_setup(char *str)
{
	enuma_pas_report_enable = true;
	return 1;
}
__setup("enuma_pas_report", enuma_pas_report_setup);

static const struct of_device_id enuma_pas_report_ids[] = {
	{ .compatible = "qcom,sm8250-adsp-pas" },
	{ .compatible = "qcom,sm8250-slpi-pas" },
	{ .compatible = "qcom,sm6115-adsp-pas" },
	{ }
};

static bool enuma_pas_report_target(const char *name)
{
	return strstr(name, "lpass") || strstr(name, "ssc") ||
	       strstr(name, "17300000") || strstr(name, "5c00000");
}

/*
 * 0: upstream sm8250 ADSP resource, i.e. with the LCX/LMX proxy power
 *    domains the driver names in adsp_data.proxy_pd_names.
 * 1: sm6115 ADSP resource, which is identical apart from having no proxy
 *    power domains, so the node binds without an rpmhpd LCX/LMX provider.
 */
static int enuma_pas_mode;

static int __init enuma_pas_mode_setup(char *str)
{
	enuma_pas_mode = (str && str[0] == '1') ? 1 : 0;
	return 1;
}
__setup("enuma_pas_mode", enuma_pas_mode_setup);

/*
 * Actively retry the ADSP/SLPI bind once the module stack is in.  This covers
 * the two silent ways the platform bus can leave the node unbound: a stale
 * driver_override (platform_match() then only compares names and never looks
 * at the OF table) and a probe that failed before the driver core armed its
 * deferred list.  Clearing the override needs no root when done from here.
 */
static bool enuma_pas_kick_enable;

static int __init enuma_pas_kick_setup(char *str)
{
	enuma_pas_kick_enable = true;
	return 1;
}
__setup("enuma_pas_kick", enuma_pas_kick_setup);

static int enuma_pas_report_drv(struct device_driver *drv, void *data)
{
	struct device *dev = data;

	if (of_driver_match_device(dev, drv))
		pr_emerg("enuma_dbg: %s -> would match driver '%s'\n",
			 dev_name(dev), drv->name);
	return 0;
}

static int enuma_pas_report_dev(struct device *dev, void *data)
{
	struct platform_device *pdev = to_platform_device(dev);
	const char *compat = NULL;

	if (!enuma_pas_report_target(pdev->name))
		return 0;

	if (dev->of_node)
		compat = of_get_property(dev->of_node, "compatible", NULL);
	pr_emerg("enuma_dbg: dev '%s' driver=%s of_node=%s compat=%s override=%s can_match=%d\n",
		 pdev->name,
		 dev->driver ? dev->driver->name : "(none)",
		 dev->of_node ? "yes" : "no",
		 compat ? compat : "(none)",
		 pdev->driver_override ? pdev->driver_override : "(none)",
		 dev->can_match);
	pr_emerg("enuma_dbg: dev '%s' pas-probe-table=%s\n", pdev->name,
		 dev->of_node && of_match_node(enuma_pas_report_ids, dev->of_node) ?
		 "hit" : "miss");
	bus_for_each_drv(dev->bus, NULL, dev, enuma_pas_report_drv);
	return 0;
}

static int enuma_pas_report_kick(struct device *dev, void *data)
{
	struct platform_device *pdev = to_platform_device(dev);
	int ret;

	if (!enuma_pas_report_target(pdev->name))
		return 0;
	if (pdev->driver_override) {
		pr_emerg("enuma_dbg: dev '%s' clearing driver_override '%s'\n",
			 pdev->name, pdev->driver_override);
		kfree(pdev->driver_override);
		pdev->driver_override = NULL;
	}
	ret = device_attach(dev);
	pr_emerg("enuma_dbg: dev '%s' device_attach=%d driver=%s\n", pdev->name,
		 ret, dev->driver ? dev->driver->name : "(none)");
	return 0;
}

static void enuma_pas_report_work(struct work_struct *work)
{
	if (enuma_pas_kick_enable)
		bus_for_each_dev(&platform_bus_type, NULL, NULL,
				 enuma_pas_report_kick);
	bus_for_each_dev(&platform_bus_type, NULL, NULL, enuma_pas_report_dev);
}

static DECLARE_DELAYED_WORK(enuma_pas_report, enuma_pas_report_work);

static int __init enuma_pas_report_init(void)
{
	if (!enuma_pas_report_enable)
		return 0;
	schedule_delayed_work(&enuma_pas_report, 20 * HZ);
	return 0;
}
late_initcall(enuma_pas_report_init);

#define ENUMA_SUPPLY_NODE	"qcom,platform-supply-entries"
#define ENUMA_RPMHPD_NODE	"power-controller"
#define ENUMA_OPP_TABLE_NODE	"opp-table"

#define ENUMA_SDE_CLOCKS	8
#define ENUMA_PATH_LEN		128

/* Same shape as enuma_fdt_set_properties(): NULL value deletes. */
struct enuma_dt_prop {
	const char *name;
	const void *value;
	int len;
};

/* MMCX corners the display devices require. */
static const struct {
	const char *node;
	u32 level;
} enuma_opps[] = {
	{ "opp-low-svs", RPMH_REGULATOR_LEVEL_LOW_SVS },
	{ "opp-nom", RPMH_REGULATOR_LEVEL_NOM },
};

static int __init enuma_fdt_set_props(void *fdt, const char *path,
				      const struct enuma_dt_prop *props,
				      size_t count)
{
	int node = fdt_path_offset(fdt, path);
	size_t i;

	if (node < 0)
		return node;

	for (i = 0; i < count; i++) {
		int ret;

		if (props[i].value)
			ret = fdt_setprop(fdt, node, props[i].name,
					  props[i].value, props[i].len);
		else
			ret = fdt_delprop(fdt, node, props[i].name);

		/* Optional vendor properties may already be absent. */
		if (ret && (props[i].value || ret != -FDT_ERR_NOTFOUND))
			return ret;
	}

	return 0;
}

static int __init enuma_fdt_add_node(void *fdt, const char *parent_path,
				     const char *name)
{
	int parent = fdt_path_offset(fdt, parent_path);

	if (parent < 0)
		return parent;

	return fdt_add_subnode(fdt, parent, name);
}

/* Give @path a currently unused phandle and return it. */
static int __init enuma_fdt_set_phandle(void *fdt, const char *path,
					u32 *phandle)
{
	int node = fdt_path_offset(fdt, path);
	int ret;

	if (node < 0)
		return node;

	ret = fdt_generate_phandle(fdt, phandle);
	if (ret)
		return ret;

	return fdt_setprop_u32(fdt, node, "phandle", *phandle);
}

/* The SDE must still carry the eight vendor clocks the stack relies on. */
static int __init enuma_sde_clocks_ok(void *fdt, int sde)
{
	int len;

	if (fdt_stringlist_count(fdt, sde, "clock-names") != ENUMA_SDE_CLOCKS ||
	    !fdt_getprop(fdt, sde, "clock-rate", &len) ||
	    len != ENUMA_SDE_CLOCKS * sizeof(fdt32_t) ||
	    !fdt_getprop(fdt, sde, "clock-max-rate", &len) ||
	    len != ENUMA_SDE_CLOCKS * sizeof(fdt32_t))
		return -FDT_ERR_BADVALUE;

	return 0;
}

/* The legacy "mmcx.lvl" ARC provider; @supply must point into it. */
static int __init enuma_legacy_provider(void *fdt, int rsc, int supply)
{
	int node;

	for (node = fdt_first_subnode(fdt, rsc); node >= 0;
	     node = fdt_next_subnode(fdt, node)) {
		const char *res;
		int len;

		res = fdt_getprop(fdt, node, "qcom,resource-name", &len);
		if (!res || len != sizeof("mmcx.lvl") || memcmp(res, "mmcx.lvl", len) ||
		    fdt_node_check_compatible(fdt, node,
					      "qcom,rpmh-arc-regulator"))
			continue;

		return fdt_parent_offset(fdt, supply) == node ? node :
			-FDT_ERR_BADVALUE;
	}

	return -FDT_ERR_NOTFOUND;
}

/* Add the MMCX-only RPMh power domain and its OPP table. */
static int __init enuma_add_rpmhpd(void *fdt, u32 *rpmhpd_phandle, u32 *opp_phandles)
{
	static const char rpmhpd_compat[] = "qcom,sm8250-mmcx-rpmhpd";
	static const char opp_compat[] = "operating-points-v2";
	static const char rpmhpd_path[] = ENUMA_RSC_PATH "/" ENUMA_RPMHPD_NODE;
	static const char table_path[] =
		ENUMA_RSC_PATH "/" ENUMA_RPMHPD_NODE "/" ENUMA_OPP_TABLE_NODE;
	const fdt32_t one = cpu_to_fdt32(1);
	const struct enuma_dt_prop rpmhpd_props[] = {
		{ "compatible", rpmhpd_compat, sizeof(rpmhpd_compat) },
		{ "#power-domain-cells", &one, sizeof(one) },
	};
	const struct enuma_dt_prop table_props[] = {
		{ "compatible", opp_compat, sizeof(opp_compat) },
	};
	u32 table_phandle;
	size_t i;
	int ret;

	ret = enuma_fdt_add_node(fdt, ENUMA_RSC_PATH, ENUMA_RPMHPD_NODE);
	if (ret < 0)
		return ret;

	ret = enuma_fdt_set_props(fdt, rpmhpd_path, rpmhpd_props,
				  ARRAY_SIZE(rpmhpd_props));
	if (!ret)
		ret = enuma_fdt_set_phandle(fdt, rpmhpd_path, rpmhpd_phandle);
	if (!ret)
		ret = enuma_fdt_add_node(fdt, rpmhpd_path, ENUMA_OPP_TABLE_NODE);
	if (ret < 0)
		return ret;

	ret = enuma_fdt_set_props(fdt, table_path, table_props,
				  ARRAY_SIZE(table_props));
	if (!ret)
		ret = enuma_fdt_set_phandle(fdt, table_path, &table_phandle);
	if (!ret) {
		fdt32_t table = cpu_to_fdt32(table_phandle);
		const struct enuma_dt_prop v2 = { "operating-points-v2",
						  &table, sizeof(table) };

		ret = enuma_fdt_set_props(fdt, rpmhpd_path, &v2, 1);
	}
	if (ret)
		return ret;

	for (i = 0; i < ARRAY_SIZE(enuma_opps); i++) {
		fdt32_t level = cpu_to_fdt32(enuma_opps[i].level);
		const struct enuma_dt_prop props[] = {
			{ "opp-level", &level, sizeof(level) },
		};
		char path[ENUMA_PATH_LEN];

		ret = enuma_fdt_add_node(fdt, table_path, enuma_opps[i].node);
		if (ret < 0)
			return ret;
		if (snprintf(path, sizeof(path), "%s/%s", table_path,
			     enuma_opps[i].node) >= (int)sizeof(path))
			return -FDT_ERR_NOSPACE;
		ret = enuma_fdt_set_props(fdt, path, props, ARRAY_SIZE(props));
		if (!ret)
			ret = enuma_fdt_set_phandle(fdt, path, &opp_phandles[i]);
		if (ret)
			return ret;
	}

	return 0;
}

/* Legacy Kona describes the SDE DMA sub-block indices by child order. */
static int __init enuma_fdt_index_dgm(void *fdt)
{
	static const char * const names[] = { "dgm@0", "dgm@1" };
	int blocks = fdt_path_offset(fdt, ENUMA_SDE_PATH "/qcom,sde-sspp-dma-blocks");

	if (blocks < 0)
		return blocks;
	for (size_t i = 0; i < ARRAY_SIZE(names); i++) {
		int node = fdt_subnode_offset(fdt, blocks, names[i]);
		const fdt32_t *index;
		int len, ret;

		if (node < 0)
			return node;
		index = fdt_getprop(fdt, node, "cell-index", &len);
		if (index) {
			if (len != sizeof(*index) || fdt32_to_cpu(*index) != i)
				return -FDT_ERR_BADVALUE;
			continue;
		}
		if (len != -FDT_ERR_NOTFOUND)
			return len;
		ret = fdt_setprop_u32(fdt, node, "cell-index", i);
		if (ret)
			return ret;
	}
	return 0;
}

/* The original driver uses the same eight remap values for RP and LVL. */
static int __init enuma_fdt_expand_vbif(void *fdt)
{
	static const char * const properties[] = {
		"qcom,sde-vbif-qos-rt-remap",
		"qcom,sde-vbif-qos-nrt-remap",
		"qcom,sde-vbif-qos-cwb-remap",
		"qcom,sde-vbif-qos-lutdma-remap",
	};
	int sde = fdt_path_offset(fdt, ENUMA_SDE_PATH);

	if (sde < 0)
		return sde;
	for (size_t i = 0; i < ARRAY_SIZE(properties); i++) {
		fdt32_t table[2][8];
		const fdt32_t *legacy;
		int len, ret;

		legacy = fdt_getprop(fdt, sde, properties[i], &len);
		if (len == -FDT_ERR_NOTFOUND || len == sizeof(table))
			continue;
		if (!legacy || len != sizeof(table[0]))
			return -FDT_ERR_BADVALUE;
		memcpy(table[0], legacy, sizeof(table[0]));
		memcpy(table[1], legacy, sizeof(table[1]));
		ret = fdt_setprop(fdt, sde, properties[i], table, sizeof(table));
		if (ret)
			return ret;
	}
	return 0;
}

/*
 * enuma_fdt_bind_display_power() - move the display rail to RPMhPD
 * @fdt: writable flat device tree with spare space
 *
 * Returns 0 when the vendor layout was found and rewritten, or a negative
 * fdt error when the tree does not match the expected 4.19/5.15 layout.
 */
/*
 * ADSP/SLPI remoteproc bring-up. The vendor live DT describes the subsystems
 * with qcom,pil-tz-generic nodes that the upstream q6v5 PAS driver does not
 * bind. Synthesize upstream PAS nodes (qcom,sm8250-adsp/slpi-pas) reusing the
 * live smp2p/pdc/ipcc/reserved-memory phandles, expose the CXO clock through the
 * existing kona-rpmh-clk node, turn the vendor AOP QMP mailbox into the upstream
 * AOSS QMP, and hand LCX/LMX to rpmhpd by disabling their ARC regulators.
 */
#define ENUMA_STR(name, lit) { name, lit, sizeof(lit) }

static int __init enuma_fdt_phandle(void *fdt, const char *path, u32 *phandle)
{
	int node = fdt_path_offset(fdt, path);

	if (node < 0)
		return node;
	*phandle = fdt_get_phandle(fdt, node);
	if (!*phandle)
		return -FDT_ERR_BADPHANDLE;
	return 0;
}

static int __init enuma_fdt_add_pas(void *fdt, const char *name, const char *compat,
				    bool want_pds,
				    u32 reg, u32 reg_len, u32 pdc, u32 pdc_irq,
				    u32 smp2p_in, u32 smp2p_out, u32 rpmhcc,
				    u32 rpmhpd, u32 qmp, u32 mem, u32 ipcc,
				    u32 ipcc_client, u32 remote_pid, const char *label)
{
	char path[ENUMA_PATH_LEN], gpath[ENUMA_PATH_LEN];
	const fdt32_t edge = cpu_to_fdt32(1);	/* IRQ_TYPE_EDGE_RISING */
	const fdt32_t level = cpu_to_fdt32(4);	/* IRQ_TYPE_LEVEL_HIGH */
	fdt32_t irqs[15], clock[2], memory[1], qmp_ref[1], smem[2], domains[4];
	fdt32_t regv[2], girq[4], gmbox[3], pid[1];
	int ret;

	/* Transform the existing vendor pil-tz node in place (avoids a second
	 * platform device claiming the same reg, which blocked driver match). */
	snprintf(path, sizeof(path), "/soc/%s", name);
	ret = fdt_path_offset(fdt, path);
	if (ret < 0)
		return ret;

	irqs[0] = cpu_to_fdt32(pdc); irqs[1] = cpu_to_fdt32(pdc_irq); irqs[2] = level;
	irqs[3] = cpu_to_fdt32(smp2p_in); irqs[4] = cpu_to_fdt32(0); irqs[5] = edge;
	irqs[6] = cpu_to_fdt32(smp2p_in); irqs[7] = cpu_to_fdt32(1); irqs[8] = edge;
	irqs[9] = cpu_to_fdt32(smp2p_in); irqs[10] = cpu_to_fdt32(2); irqs[11] = edge;
	irqs[12] = cpu_to_fdt32(smp2p_in); irqs[13] = cpu_to_fdt32(3); irqs[14] = edge;
	clock[0] = cpu_to_fdt32(rpmhcc); clock[1] = cpu_to_fdt32(RPMH_CXO_CLK);
	memory[0] = cpu_to_fdt32(mem);
	qmp_ref[0] = cpu_to_fdt32(qmp);
	smem[0] = cpu_to_fdt32(smp2p_out); smem[1] = cpu_to_fdt32(0);
	regv[0] = cpu_to_fdt32(reg); regv[1] = cpu_to_fdt32(reg_len);
	domains[0] = cpu_to_fdt32(rpmhpd); domains[1] = cpu_to_fdt32(RPMHPD_LCX);
	domains[2] = cpu_to_fdt32(rpmhpd); domains[3] = cpu_to_fdt32(RPMHPD_LMX);

	{
		const struct enuma_dt_prop props[] = {
			{ "compatible", compat, strlen(compat) + 1 },
			{ "reg", regv, sizeof(regv) },
			{ "interrupts-extended", irqs, sizeof(irqs) },
			ENUMA_STR("interrupt-names", "wdog\0fatal\0ready\0handover\0stop-ack"),
			{ "clocks", clock, sizeof(clock) },
			ENUMA_STR("clock-names", "xo"),
			{ "memory-region", memory, sizeof(memory) },
			{ "qcom,qmp", qmp_ref, sizeof(qmp_ref) },
			{ "qcom,smem-states", smem, sizeof(smem) },
			ENUMA_STR("qcom,smem-state-names", "stop"),
			ENUMA_STR("status", "okay"),
		};
		ret = enuma_fdt_set_props(fdt, path, props, ARRAY_SIZE(props));
		if (ret)
			return ret;
	}

	/*
	 * qcom_q6v5_pas names these in adsp_data.proxy_pd_names and attaches
	 * them through the consumer's power-domain-names.  adsp_pds_attach()
	 * fails with a bare -EINVAL when they are absent and adsp_probe()
	 * bails out through free_rproc() without logging, so a node without
	 * them looks exactly like a device that never probed.
	 */
	if (want_pds) {
		const struct enuma_dt_prop pd_props[] = {
			{ "power-domains", domains, sizeof(domains) },
			ENUMA_STR("power-domain-names", "lcx\0lmx"),
		};

		ret = enuma_fdt_set_props(fdt, path, pd_props, ARRAY_SIZE(pd_props));
		if (ret)
			return ret;
	}

	ret = enuma_fdt_add_node(fdt, path, "glink-edge");
	if (ret < 0)
		return ret;
	snprintf(gpath, sizeof(gpath), "%s/glink-edge", path);
	girq[0] = cpu_to_fdt32(ipcc); girq[1] = cpu_to_fdt32(ipcc_client);
	girq[2] = cpu_to_fdt32(IPCC_MPROC_SIGNAL_GLINK_QMP); girq[3] = edge;
	gmbox[0] = cpu_to_fdt32(ipcc); gmbox[1] = cpu_to_fdt32(ipcc_client);
	gmbox[2] = cpu_to_fdt32(IPCC_MPROC_SIGNAL_GLINK_QMP);
	pid[0] = cpu_to_fdt32(remote_pid);
	{
		const struct enuma_dt_prop gprops[] = {
			{ "interrupts-extended", girq, sizeof(girq) },
			{ "mboxes", gmbox, sizeof(gmbox) },
			{ "label", label, strlen(label) + 1 },
			{ "qcom,remote-pid", pid, sizeof(pid) },
		};
		ret = enuma_fdt_set_props(fdt, gpath, gprops, ARRAY_SIZE(gprops));
	}
	return ret;
}

static int __init enuma_fdt_bind_remoteproc(void *fdt, u32 rpmhpd_phandle)
{
	u32 pdc, ipcc, adsp_in, adsp_out, slpi_in, slpi_out;
	u32 adsp_mem, slpi_mem, rpmhcc, qmp;
	const char *adsp_compat;
	bool adsp_pds;
	int ret;

	ret = enuma_fdt_phandle(fdt, "/soc/interrupt-controller@b220000", &pdc);
	if (!ret)
		ret = enuma_fdt_phandle(fdt, "/soc/qcom,ipcc@408000", &ipcc);
	if (!ret)
		ret = enuma_fdt_phandle(fdt, "/soc/qcom,smp2p-adsp/slave-kernel", &adsp_in);
	if (!ret)
		ret = enuma_fdt_phandle(fdt, "/soc/qcom,smp2p-adsp/master-kernel", &adsp_out);
	if (!ret)
		ret = enuma_fdt_phandle(fdt, "/soc/qcom,smp2p-dsps/slave-kernel", &slpi_in);
	if (!ret)
		ret = enuma_fdt_phandle(fdt, "/soc/qcom,smp2p-dsps/master-kernel", &slpi_out);
	if (!ret)
		ret = enuma_fdt_phandle(fdt, "/reserved-memory/pil_adsp_region@8bb00000", &adsp_mem);
	if (!ret)
		ret = enuma_fdt_phandle(fdt, "/reserved-memory/pil_slpi_region@88c00000", &slpi_mem);
	if (!ret)
		ret = enuma_fdt_phandle(fdt, ENUMA_RSC_PATH "/qcom,rpmhclk", &rpmhcc);
	if (!ret)
		ret = enuma_fdt_phandle(fdt, "/soc/qcom,qmp-aop@c300000", &qmp);
	if (ret)
		return ret;

	/* Turn the vendor AOP QMP mailbox into the upstream AOSS QMP. */
	{
		fdt32_t reg[2] = { cpu_to_fdt32(0x0c300000), cpu_to_fdt32(0x400) };
		fdt32_t girq[4] = { cpu_to_fdt32(ipcc), cpu_to_fdt32(IPCC_CLIENT_AOP),
			cpu_to_fdt32(IPCC_MPROC_SIGNAL_GLINK_QMP), cpu_to_fdt32(1) };
		fdt32_t gmbox[3] = { cpu_to_fdt32(ipcc), cpu_to_fdt32(IPCC_CLIENT_AOP),
			cpu_to_fdt32(IPCC_MPROC_SIGNAL_GLINK_QMP) };
		const fdt32_t zero = cpu_to_fdt32(0);
		const struct enuma_dt_prop props[] = {
			ENUMA_STR("compatible", "qcom,sm8250-aoss-qmp\0qcom,aoss-qmp"),
			{ "reg", reg, sizeof(reg) },
			{ "interrupts-extended", girq, sizeof(girq) },
			{ "mboxes", gmbox, sizeof(gmbox) },
			{ "#clock-cells", &zero, sizeof(zero) },
			{ "qcom,early-boot", NULL, 0 },
			{ "priority", NULL, 0 },
			{ "mbox-desc-offset", NULL, 0 },
			{ "mbox-names", NULL, 0 },
			{ "reg-names", NULL, 0 },
			{ "label", NULL, 0 },
			{ "#mbox-cells", NULL, 0 },
		};

		ret = enuma_fdt_set_props(fdt, "/soc/qcom,qmp-aop@c300000",
					  props, ARRAY_SIZE(props));
		if (ret)
			return ret;
	}

	adsp_compat = enuma_pas_mode == 1 ? "qcom,sm6115-adsp-pas"
					  : "qcom,sm8250-adsp-pas";
	adsp_pds = enuma_pas_mode != 1;

	ret = enuma_fdt_add_pas(fdt, "qcom,lpass@17300000", adsp_compat, adsp_pds,
				0x17300000, 0x100, pdc, 6, adsp_in, adsp_out,
				rpmhcc, rpmhpd_phandle, qmp, adsp_mem, ipcc,
				IPCC_CLIENT_LPASS, 2, "adsp");
	if (!ret)
		ret = enuma_fdt_add_pas(fdt, "qcom,ssc@5c00000", "qcom,sm8250-slpi-pas",
					true,
					0x05c00000, 0x4000, pdc, 9, slpi_in, slpi_out,
					rpmhcc, rpmhpd_phandle, qmp, slpi_mem, ipcc,
					IPCC_CLIENT_SLPI, 3, "slpi");
	if (ret)
		return ret;

	pr_info("enuma: ADSP/SLPI PAS nodes (q6v5), AOSS QMP, ADSP mode %d (%s, pds=%d)\n",
		enuma_pas_mode, adsp_compat, adsp_pds);
	return 0;
}

int __init enuma_fdt_bind_display_power(void *fdt)
{
	static const char * const phy_paths[] = {
		"/soc/qcom,mdss_dsi_phy0@ae94400",
		"/soc/qcom,mdss_dsi_phy1@ae96400",
	};
	const fdt32_t zero = cpu_to_fdt32(0);
	const fdt32_t one = cpu_to_fdt32(1);
	fdt32_t dispcc_domains[2], sde_domains[2];
	fdt32_t dispcc_opp, sde_opp;
	u32 opp_phandles[ARRAY_SIZE(enuma_opps)];
	char legacy_path[ENUMA_PATH_LEN];
	const fdt32_t *prop;
	u32 dispcc_phandle, rpmhpd_phandle;
	int sde, dispcc, rsc, supply, legacy, node;
	int len, ret;

	if (!fdt)
		return -FDT_ERR_BADSTATE;

	sde = fdt_path_offset(fdt, ENUMA_SDE_PATH);
	dispcc = fdt_path_offset(fdt, ENUMA_DISPCC_PATH);
	rsc = fdt_path_offset(fdt, ENUMA_RSC_PATH);
	if (sde < 0 || dispcc < 0 || rsc < 0)
		return -FDT_ERR_NOTFOUND;

	if (fdt_node_check_compatible(fdt, sde, "qcom,sde-kms") ||
	    fdt_node_check_compatible(fdt, dispcc, "qcom,kona-dispcc") ||
	    fdt_node_check_compatible(fdt, rsc, "qcom,rpmh-rsc"))
		return -FDT_ERR_BADVALUE;

	/* Only the vendor binding: refuse an already migrated tree. */
	if (fdt_getprop(fdt, sde, "power-domains", NULL) ||
	    fdt_getprop(fdt, dispcc, "power-domains", NULL) ||
	    fdt_getprop(fdt, dispcc, "#power-domain-cells", NULL))
		return -FDT_ERR_BADVALUE;

	ret = enuma_sde_clocks_ok(fdt, sde);
	if (ret)
		return ret;

	prop = fdt_getprop(fdt, sde, "#power-domain-cells", &len);
	if (!prop || len != sizeof(fdt32_t) || memcmp(prop, &zero, sizeof(zero)))
		return -FDT_ERR_BADVALUE;

	prop = fdt_getprop(fdt, sde, "mmcx-supply", &len);
	if (!prop || len != sizeof(fdt32_t))
		return -FDT_ERR_BADVALUE;

	supply = fdt_node_offset_by_phandle(fdt, fdt32_to_cpu(*prop));
	if (supply < 0)
		return -FDT_ERR_BADPHANDLE;

	legacy = enuma_legacy_provider(fdt, rsc, supply);
	if (legacy < 0)
		return legacy;

	ret = fdt_get_path(fdt, legacy, legacy_path, sizeof(legacy_path));
	if (ret)
		return ret;

	node = fdt_subnode_offset(fdt, sde, ENUMA_SUPPLY_NODE);
	if (node < 0)
		return -FDT_ERR_BADVALUE;

	dispcc_phandle = fdt_get_phandle(fdt, dispcc);
	if (!dispcc_phandle)
		return -FDT_ERR_BADPHANDLE;

	ret = enuma_add_rpmhpd(fdt, &rpmhpd_phandle, opp_phandles);
	if (ret)
		return ret;

	dispcc_opp = cpu_to_fdt32(opp_phandles[0]);
	sde_opp = cpu_to_fdt32(opp_phandles[1]);
	dispcc_domains[0] = cpu_to_fdt32(rpmhpd_phandle);
	dispcc_domains[1] = cpu_to_fdt32(RPMHPD_MMCX);
	sde_domains[0] = cpu_to_fdt32(dispcc_phandle);
	sde_domains[1] = cpu_to_fdt32(MDSS_GDSC);

	{
		const struct enuma_dt_prop dispcc_props[] = {
			{ "#power-domain-cells", &one, sizeof(one) },
			{ "power-domains", dispcc_domains,
			  sizeof(dispcc_domains) },
			{ "required-opps", &dispcc_opp, sizeof(dispcc_opp) },
			{ "vdd_mm-supply", NULL, 0 },
		};
		const struct enuma_dt_prop sde_props[] = {
			{ "power-domains", sde_domains, sizeof(sde_domains) },
			{ "required-opps", &sde_opp, sizeof(sde_opp) },
			{ "mmcx-supply", NULL, 0 },
		};

		ret = enuma_fdt_set_props(fdt, ENUMA_DISPCC_PATH, dispcc_props,
					  ARRAY_SIZE(dispcc_props));
		if (!ret)
			ret = enuma_fdt_set_props(fdt, ENUMA_SDE_PATH, sde_props,
						  ARRAY_SIZE(sde_props));
		if (ret)
			return ret;
	}

	node = fdt_path_offset(fdt, ENUMA_SDE_PATH);
	node = node < 0 ? node : fdt_subnode_offset(fdt, node,
						    ENUMA_SUPPLY_NODE);
	if (node < 0)
		return node;

	ret = fdt_del_node(fdt, node);
	if (ret)
		return ret;

	{
		const struct enuma_dt_prop legacy_props[] = {
			{ "status", "disabled", sizeof("disabled") },
		};

		ret = enuma_fdt_set_props(fdt, legacy_path, legacy_props,
					  ARRAY_SIZE(legacy_props));
		if (ret)
			return ret;
	}

	/* Both DSI PHYs of the dual-C-PHY panel share the MDSS GDSC. */
	for (size_t i = 0; i < ARRAY_SIZE(phy_paths); i++) {
		node = fdt_path_offset(fdt, phy_paths[i]);
		if (node < 0)
			return node;
		if (fdt_node_check_compatible(fdt, node, "qcom,dsi-phy-v4.1") ||
		    fdt_getprop(fdt, node, "power-domains", NULL))
			return -FDT_ERR_BADVALUE;
		ret = fdt_setprop(fdt, node, "power-domains", sde_domains, sizeof(sde_domains));
		if (ret)
			return ret;
	}

	ret = enuma_fdt_index_dgm(fdt);
	if (!ret)
		ret = enuma_fdt_expand_vbif(fdt);
	if (ret)
		return ret;

	ret = enuma_fdt_bind_remoteproc(fdt, rpmhpd_phandle);
	if (ret)
		return ret;

	pr_info("enuma: SDE -> MDSS_GDSC -> MMCX (rpmhpd), legacy mmcx ARC regulator disabled\n");
	return 0;
}
