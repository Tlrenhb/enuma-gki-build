// SPDX-License-Identifier: GPL-2.0-only
/*
 * Read-only SMB5 charger status monitor for Xiaomi Pad 5 Pro 5G (enuma).
 *
 * The enuma PM8150B SMB5 charger is driven by a downstream private stack
 * (qpnp-smb5 / smb5-lib) that depends on pmic-voter, qpnp-revid, USB-PD and
 * regulator/IRQ closures which are not present in the GKI tree. This module
 * deliberately does NOT reproduce that stack. It only reads a few status
 * registers through the parent SPMI PMIC regmap and exposes standard
 * power_supply properties. It never writes a charger register, never enables
 * the ADC, never touches watchdog/protection thresholds and never requests an
 * IRQ, so it cannot alter charging behaviour.
 */

#include <linux/bits.h>
#include <linux/device.h>
#include <linux/err.h>
#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/power_supply.h>
#include <linux/regmap.h>
#include <linux/slab.h>

/* PMIC revision peripheral (read-only identification). */
#define SMB5_PMIC_TYPE		0x104
#define SMB5_PMIC_TYPE_VALUE	0x51
#define SMB5_PMIC_SUBTYPE	0x105
#define SMB5_PM8150B_SUBTYPE	0x20

/* Fixed SMB5 peripheral status registers (absolute PMIC offsets). */
#define SMB5_CHGR_STATUS_1	0x1006
#define SMB5_CHGR_STATUS_MASK	GENMASK(2, 0)
#define SMB5_USBIN_RT_STS	0x1310
#define SMB5_USBIN_PLUGIN	BIT(4)

enum smb5_charge_state {
	SMB5_CHG_INHIBIT = 0,
	SMB5_CHG_TRICKLE,
	SMB5_CHG_PRE,
	SMB5_CHG_FULLON,
	SMB5_CHG_TAPER,
	SMB5_CHG_TERMINATE,
	SMB5_CHG_PAUSE,
	SMB5_CHG_DISABLE,
};

struct smb5_monitor {
	struct regmap *regmap;
	struct power_supply *psy;
	struct power_supply_desc desc;
};

static const enum power_supply_property smb5_monitor_props[] = {
	POWER_SUPPLY_PROP_PRESENT,
	POWER_SUPPLY_PROP_ONLINE,
	POWER_SUPPLY_PROP_STATUS,
	POWER_SUPPLY_PROP_MODEL_NAME,
};

static int smb5_monitor_get_property(struct power_supply *psy,
				     enum power_supply_property psp,
				     union power_supply_propval *val)
{
	struct smb5_monitor *chip = power_supply_get_drvdata(psy);
	unsigned int reg;
	int ret;

	switch (psp) {
	case POWER_SUPPLY_PROP_PRESENT:
		val->intval = 1;
		return 0;
	case POWER_SUPPLY_PROP_ONLINE:
		ret = regmap_read(chip->regmap, SMB5_USBIN_RT_STS, &reg);
		if (ret)
			return ret;
		val->intval = !!(reg & SMB5_USBIN_PLUGIN);
		return 0;
	case POWER_SUPPLY_PROP_STATUS:
		ret = regmap_read(chip->regmap, SMB5_CHGR_STATUS_1, &reg);
		if (ret)
			return ret;
		switch (reg & SMB5_CHGR_STATUS_MASK) {
		case SMB5_CHG_TRICKLE:
		case SMB5_CHG_PRE:
		case SMB5_CHG_FULLON:
		case SMB5_CHG_TAPER:
			val->intval = POWER_SUPPLY_STATUS_CHARGING;
			break;
		case SMB5_CHG_TERMINATE:
			val->intval = POWER_SUPPLY_STATUS_FULL;
			break;
		default:
			val->intval = POWER_SUPPLY_STATUS_NOT_CHARGING;
			break;
		}
		return 0;
	case POWER_SUPPLY_PROP_MODEL_NAME:
		val->strval = "smb5-monitor";
		return 0;
	default:
		return -EINVAL;
	}
}

static int smb5_monitor_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct power_supply_config psy_cfg = {};
	struct smb5_monitor *chip;
	unsigned int type, subtype;
	int ret;

	chip = devm_kzalloc(dev, sizeof(*chip), GFP_KERNEL);
	if (!chip)
		return -ENOMEM;

	chip->regmap = dev_get_regmap(dev->parent, NULL);
	if (!chip->regmap)
		return dev_err_probe(dev, -ENODEV,
				     "missing parent PMIC regmap\n");

	ret = regmap_read(chip->regmap, SMB5_PMIC_TYPE, &type);
	if (ret)
		return dev_err_probe(dev, ret, "failed to read PMIC type\n");
	ret = regmap_read(chip->regmap, SMB5_PMIC_SUBTYPE, &subtype);
	if (ret)
		return dev_err_probe(dev, ret, "failed to read PMIC subtype\n");
	if (type != SMB5_PMIC_TYPE_VALUE || subtype != SMB5_PM8150B_SUBTYPE)
		return dev_err_probe(dev, -ENODEV,
				     "unexpected PMIC type 0x%02x subtype 0x%02x\n",
				     type, subtype);

	chip->desc.name = "smb5-monitor";
	chip->desc.type = POWER_SUPPLY_TYPE_USB;
	chip->desc.properties = smb5_monitor_props;
	chip->desc.num_properties = ARRAY_SIZE(smb5_monitor_props);
	chip->desc.get_property = smb5_monitor_get_property;
	psy_cfg.drv_data = chip;
	psy_cfg.of_node = dev->of_node;
	chip->psy = devm_power_supply_register(dev, &chip->desc, &psy_cfg);
	if (IS_ERR(chip->psy))
		return dev_err_probe(dev, PTR_ERR(chip->psy),
				     "failed to register power supply\n");

	dev_info(dev, "SMB5 read-only monitor on PMIC subtype 0x%02x\n",
		 subtype);
	return 0;
}

static const struct of_device_id smb5_monitor_of_match[] = {
	{ .compatible = "xiaomi,smb5-monitor" },
	{}
};
MODULE_DEVICE_TABLE(of, smb5_monitor_of_match);

static struct platform_driver smb5_monitor_driver = {
	.driver = {
		.name = "xiaomi-smb5-monitor",
		.of_match_table = smb5_monitor_of_match,
	},
	.probe = smb5_monitor_probe,
};
module_platform_driver(smb5_monitor_driver);

MODULE_DESCRIPTION("Read-only Xiaomi SMB5 charger status monitor");
MODULE_LICENSE("GPL");
