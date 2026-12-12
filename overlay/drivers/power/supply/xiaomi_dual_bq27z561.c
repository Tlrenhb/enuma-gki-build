// SPDX-License-Identifier: GPL-2.0-only

#include <linux/device.h>
#include <linux/err.h>
#include <linux/kernel.h>
#include <linux/math64.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/power_supply.h>
#include <linux/slab.h>

struct xiaomi_dual_bq27z561 {
	struct power_supply *master;
	struct power_supply *slave;
	struct power_supply *bms;
	struct power_supply_desc desc;
	struct notifier_block psy_nb;
};

static const enum power_supply_property xiaomi_dual_bq27z561_props[] = {
	POWER_SUPPLY_PROP_PRESENT,
	POWER_SUPPLY_PROP_VOLTAGE_NOW,
	POWER_SUPPLY_PROP_CURRENT_NOW,
	POWER_SUPPLY_PROP_CAPACITY,
	POWER_SUPPLY_PROP_CAPACITY_LEVEL,
	POWER_SUPPLY_PROP_TEMP,
	POWER_SUPPLY_PROP_TIME_TO_EMPTY_NOW,
	POWER_SUPPLY_PROP_TIME_TO_FULL_NOW,
	POWER_SUPPLY_PROP_TECHNOLOGY,
	POWER_SUPPLY_PROP_CHARGE_NOW,
	POWER_SUPPLY_PROP_CHARGE_FULL,
	POWER_SUPPLY_PROP_CHARGE_FULL_DESIGN,
	POWER_SUPPLY_PROP_CHARGE_COUNTER,
	POWER_SUPPLY_PROP_CYCLE_COUNT,
	POWER_SUPPLY_PROP_MODEL_NAME,
};

static int read_pair(struct power_supply *master,
		     struct power_supply *slave,
		     enum power_supply_property prop,
		     int *master_value, int *slave_value)
{
	union power_supply_propval val;
	int ret;

	ret = power_supply_get_property(master, prop, &val);
	if (ret)
		return ret;
	*master_value = val.intval;

	ret = power_supply_get_property(slave, prop, &val);
	if (ret)
		return ret;
	*slave_value = val.intval;

	return 0;
}

static int xiaomi_dual_bq27z561_sum(struct power_supply *master,
				    struct power_supply *slave,
				    enum power_supply_property prop,
				    union power_supply_propval *val)
{
	int master_value, slave_value, ret;

	ret = read_pair(master, slave, prop, &master_value, &slave_value);
	if (ret)
		return ret;

	val->intval = master_value + slave_value;
	return 0;
}

static int xiaomi_dual_bq27z561_capacity(struct power_supply *master,
					 struct power_supply *slave,
					 union power_supply_propval *val)
{
	int master_capacity, slave_capacity;
	int master_full, slave_full;
	enum power_supply_property prop;
	s64 total_full, weighted_capacity;
	int ret;

	prop = POWER_SUPPLY_PROP_CAPACITY;
	ret = read_pair(master, slave, prop, &master_capacity, &slave_capacity);
	if (ret)
		return ret;

	prop = POWER_SUPPLY_PROP_CHARGE_FULL;
	ret = read_pair(master, slave, prop, &master_full, &slave_full);
	if (ret && ret != -ENODATA)
		return ret;
	if (ret || master_full <= 0 || slave_full <= 0) {
		prop = POWER_SUPPLY_PROP_CHARGE_FULL_DESIGN;
		ret = read_pair(master, slave, prop, &master_full, &slave_full);
		if (ret)
			return ret;
	}

	total_full = (s64)master_full + slave_full;
	if (master_full <= 0 || slave_full <= 0 || total_full <= 0)
		return -ENODATA;

	weighted_capacity = (s64)master_capacity * master_full +
			    (s64)slave_capacity * slave_full;
	val->intval = div_s64(weighted_capacity + total_full / 2,
			      total_full);
	return 0;
}

static int bms_get_property(struct power_supply *psy,
			    enum power_supply_property prop,
			    union power_supply_propval *val)
{
	struct xiaomi_dual_bq27z561 *fg = power_supply_get_drvdata(psy);
	int master_value, slave_value, ret;

	switch (prop) {
	case POWER_SUPPLY_PROP_PRESENT:
		ret = read_pair(fg->master, fg->slave,
				prop, &master_value, &slave_value);
		if (ret)
			return ret;
		val->intval = master_value && slave_value;
		return 0;
	case POWER_SUPPLY_PROP_VOLTAGE_NOW:
		ret = read_pair(fg->master, fg->slave,
				prop, &master_value, &slave_value);
		if (ret)
			return ret;
		val->intval = max(master_value, slave_value);
		return 0;
	case POWER_SUPPLY_PROP_CURRENT_NOW:
	case POWER_SUPPLY_PROP_CHARGE_NOW:
	case POWER_SUPPLY_PROP_CHARGE_FULL:
	case POWER_SUPPLY_PROP_CHARGE_FULL_DESIGN:
		return xiaomi_dual_bq27z561_sum(fg->master, fg->slave, prop, val);
	case POWER_SUPPLY_PROP_CHARGE_COUNTER:
		return xiaomi_dual_bq27z561_sum(fg->master, fg->slave,
						POWER_SUPPLY_PROP_CHARGE_NOW, val);
	case POWER_SUPPLY_PROP_CAPACITY:
		return xiaomi_dual_bq27z561_capacity(fg->master, fg->slave, val);
	case POWER_SUPPLY_PROP_CAPACITY_LEVEL:
		ret = read_pair(fg->master, fg->slave,
				prop, &master_value, &slave_value);
		if (ret)
			return ret;
		val->intval = (master_value + slave_value + 1) / 2;
		return 0;
	case POWER_SUPPLY_PROP_TEMP:
		ret = read_pair(fg->master, fg->slave,
				prop, &master_value, &slave_value);
		if (ret)
			return ret;
		if (master_value <= 150 || slave_value <= 150 ||
		    max(master_value, slave_value) > 1000)
			val->intval = min(master_value, slave_value);
		else
			val->intval = max(master_value, slave_value);
		return 0;
	case POWER_SUPPLY_PROP_TIME_TO_EMPTY_NOW:
	case POWER_SUPPLY_PROP_TIME_TO_FULL_NOW:
		ret = read_pair(fg->master, fg->slave,
				prop, &master_value, &slave_value);
		if (ret)
			return ret;
		val->intval = max(master_value, slave_value);
		return 0;
	case POWER_SUPPLY_PROP_TECHNOLOGY:
		return power_supply_get_property(fg->master, prop, val);
	case POWER_SUPPLY_PROP_CYCLE_COUNT:
		ret = read_pair(fg->master, fg->slave,
				prop, &master_value, &slave_value);
		if (ret)
			return ret;
		val->intval = min(master_value, slave_value);
		return 0;
	case POWER_SUPPLY_PROP_MODEL_NAME:
		val->strval = "bq27z561_dual_fg";
		return 0;
	default:
		return -EINVAL;
	}
}

static int bms_psy_notifier(struct notifier_block *nb,
			    unsigned long event,
			    void *data)
{
	struct xiaomi_dual_bq27z561 *fg =
		container_of(nb, struct xiaomi_dual_bq27z561, psy_nb);
	struct power_supply *changed = data;

	if (event == PSY_EVENT_PROP_CHANGED &&
	    (changed == fg->master || changed == fg->slave))
		power_supply_changed(fg->bms);

	return NOTIFY_OK;
}

static void xiaomi_dual_bq27z561_unreg_notifier(void *data)
{
	power_supply_unreg_notifier(data);
}

static void put_power_supply(void *data)
{
	power_supply_put(data);
}

static int xiaomi_dual_bq27z561_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct xiaomi_dual_bq27z561 *fg;
	struct power_supply_config psy_cfg = {};
	int ret;

	fg = devm_kzalloc(dev, sizeof(*fg), GFP_KERNEL);
	if (!fg)
		return -ENOMEM;

	fg->master = power_supply_get_by_name("bms_master");
	if (!fg->master)
		return -EPROBE_DEFER;
	ret = devm_add_action_or_reset(dev, put_power_supply, fg->master);
	if (ret)
		return ret;

	fg->slave = power_supply_get_by_name("bms_slave");
	if (!fg->slave)
		return -EPROBE_DEFER;
	ret = devm_add_action_or_reset(dev, put_power_supply, fg->slave);
	if (ret)
		return ret;

	fg->desc.name = "bms";
	fg->desc.type = POWER_SUPPLY_TYPE_BATTERY;
	fg->desc.properties = xiaomi_dual_bq27z561_props;
	fg->desc.num_properties = ARRAY_SIZE(xiaomi_dual_bq27z561_props);
	fg->desc.get_property = bms_get_property;
	psy_cfg.drv_data = fg;
	psy_cfg.of_node = dev->of_node;
	fg->bms = devm_power_supply_register(dev, &fg->desc, &psy_cfg);
	if (IS_ERR(fg->bms))
		return dev_err_probe(dev, PTR_ERR(fg->bms),
				     "failed to register BMS power supply\n");

	fg->psy_nb.notifier_call = bms_psy_notifier;
	ret = power_supply_reg_notifier(&fg->psy_nb);
	if (ret)
		return dev_err_probe(dev, ret, "failed to register notifier\n");

	ret = devm_add_action_or_reset(dev, xiaomi_dual_bq27z561_unreg_notifier,
				       &fg->psy_nb);
	if (ret)
		return ret;

	platform_set_drvdata(pdev, fg);
	return 0;
}

static const struct of_device_id xiaomi_dual_bq27z561_of_match[] = {
	{ .compatible = "xiaomi,dual-FuelGauge" },
	{}
};
MODULE_DEVICE_TABLE(of, xiaomi_dual_bq27z561_of_match);

static struct platform_driver xiaomi_dual_bq27z561_driver = {
	.probe = xiaomi_dual_bq27z561_probe,
	.driver = {
		.name = "xiaomi-dual-bq27z561",
		.of_match_table = xiaomi_dual_bq27z561_of_match,
	},
};
module_platform_driver(xiaomi_dual_bq27z561_driver);

MODULE_DESCRIPTION("Xiaomi dual BQ27Z561 fuel gauge aggregator");
MODULE_LICENSE("GPL");
