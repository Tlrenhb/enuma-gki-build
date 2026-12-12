// SPDX-License-Identifier: GPL-2.0-only

#include <linux/bits.h>
#include <linux/device.h>
#include <linux/err.h>
#include <linux/i2c.h>
#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/power_supply.h>
#include <linux/regmap.h>
#include <linux/slab.h>

#define BQ2597X_REG_STATUS 0x0d
#define BQ2597X_REG_DEVICE_ID 0x13
#define BQ2597X_ADAPTER_PRESENT BIT(2)
#define BQ2597X_BATTERY_PRESENT BIT(1)
#define BQ2597X_MAX_REGISTER 0x3a

enum bq2597x_role {
	BQ2597X_ROLE_MASTER,
	BQ2597X_ROLE_SLAVE,
};

static const enum bq2597x_role bq2597x_master_role =
	BQ2597X_ROLE_MASTER;
static const enum bq2597x_role bq2597x_slave_role = BQ2597X_ROLE_SLAVE;

struct bq2597x_monitor {
	struct device *dev;
	struct regmap *regmap;
	struct power_supply *psy;
	struct power_supply_desc desc;
	enum bq2597x_role role;
	u8 device_id;
};

static const enum power_supply_property bq2597x_monitor_props[] = {
	POWER_SUPPLY_PROP_PRESENT,
	POWER_SUPPLY_PROP_ONLINE,
	POWER_SUPPLY_PROP_MODEL_NAME,
};

static int bq2597x_monitor_status(struct bq2597x_monitor *chip, u8 *status)
{
	unsigned int value;
	int ret;

	ret = regmap_read(chip->regmap, BQ2597X_REG_STATUS, &value);
	if (ret)
		return ret;

	*status = value;
	return 0;
}

static int monitor_get_property(struct power_supply *psy,
				enum power_supply_property prop,
				union power_supply_propval *val)
{
	struct bq2597x_monitor *chip = power_supply_get_drvdata(psy);
	u8 status;
	int ret;

	switch (prop) {
	case POWER_SUPPLY_PROP_PRESENT:
		ret = bq2597x_monitor_status(chip, &status);
		if (ret)
			return ret;
		val->intval = !!(status & BQ2597X_BATTERY_PRESENT);
		return 0;
	case POWER_SUPPLY_PROP_ONLINE:
		ret = bq2597x_monitor_status(chip, &status);
		if (ret)
			return ret;
		val->intval = !!(status & BQ2597X_ADAPTER_PRESENT);
		return 0;
	case POWER_SUPPLY_PROP_MODEL_NAME:
		val->strval = chip->role == BQ2597X_ROLE_MASTER ?
			"bq2597x-master" : "bq2597x-slave";
		return 0;
	default:
		return -EINVAL;
	}
}

static const struct regmap_config bq2597x_monitor_regmap_config = {
	.reg_bits = 8,
	.val_bits = 8,
	.max_register = BQ2597X_MAX_REGISTER,
	.cache_type = REGCACHE_NONE,
};

static int bq2597x_monitor_probe(struct i2c_client *client)
{
	const enum bq2597x_role *of_role;
	struct device *dev = &client->dev;
	struct bq2597x_monitor *chip;
	struct power_supply_config psy_cfg = {};
	unsigned int device_id;
	int ret;

	of_role = device_get_match_data(dev);
	if (!of_role)
		return -ENODEV;

	chip = devm_kzalloc(dev, sizeof(*chip), GFP_KERNEL);
	if (!chip)
		return -ENOMEM;

	of_role = device_get_match_data(dev);
	chip->dev = dev;
	chip->role = *of_role;
	chip->regmap = devm_regmap_init_i2c(client,
					    &bq2597x_monitor_regmap_config);
	if (IS_ERR(chip->regmap))
		return dev_err_probe(dev, PTR_ERR(chip->regmap),
				     "failed to initialize regmap\n");

	ret = regmap_read(chip->regmap, BQ2597X_REG_DEVICE_ID, &device_id);
	if (ret)
		return dev_err_probe(dev, ret, "failed to read device ID\n");
	chip->device_id = device_id;

	chip->desc.name = chip->role == BQ2597X_ROLE_MASTER ?
		"bq2597x-master" : "bq2597x-slave";
	chip->desc.type = POWER_SUPPLY_TYPE_MAINS;
	chip->desc.properties = bq2597x_monitor_props;
	chip->desc.num_properties = ARRAY_SIZE(bq2597x_monitor_props);
	chip->desc.get_property = monitor_get_property;
	psy_cfg.drv_data = chip;
	psy_cfg.of_node = dev->of_node;
	chip->psy = devm_power_supply_register(dev, &chip->desc, &psy_cfg);
	if (IS_ERR(chip->psy))
		return dev_err_probe(dev, PTR_ERR(chip->psy),
				     "failed to register power supply\n");

	dev_info(dev, "BQ2597x role=%s device-id=0x%02x read-only monitor\n",
		 chip->role == BQ2597X_ROLE_MASTER ? "master" : "slave",
		 chip->device_id);
	return 0;
}

static const struct of_device_id bq2597x_monitor_of_match[] = {
	{ .compatible = "ti,bq2597x-master",
	  .data = &bq2597x_master_role },
	{ .compatible = "ti,bq2597x-slave",
	  .data = &bq2597x_slave_role },
	{}
};
MODULE_DEVICE_TABLE(of, bq2597x_monitor_of_match);

static struct i2c_driver bq2597x_monitor_driver = {
	.driver = {
		.name = "xiaomi-bq2597x-monitor",
		.of_match_table = bq2597x_monitor_of_match,
	},
	.probe = bq2597x_monitor_probe,
};
module_i2c_driver(bq2597x_monitor_driver);

MODULE_DESCRIPTION("Read-only Xiaomi BQ2597x charger monitor");
MODULE_LICENSE("GPL");
