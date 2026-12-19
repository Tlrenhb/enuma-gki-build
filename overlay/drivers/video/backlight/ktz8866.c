// SPDX-License-Identifier: GPL-2.0-only
/*
 * Backlight driver for the Kinetic KTZ8866
 *
 * Copyright (C) 2022, 2023 Jianhua Lu <lujianhua000@gmail.com>
 */

#include <linux/backlight.h>
#include <linux/err.h>
#include <linux/gpio/consumer.h>
#include <linux/i2c.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/regmap.h>
#include <linux/regulator/consumer.h>

#include "ktz8866-enuma.h"

#define DEFAULT_BRIGHTNESS 1500
#define MAX_BRIGHTNESS 2047
#define REG_MAX 0x15

/* reg */
#define DEVICE_ID 0x01
#define BL_CFG1 0x02
#define BL_CFG2 0x03
#define BL_BRT_LSB 0x04
#define BL_BRT_MSB 0x05
#define BL_EN 0x08
#define LCD_BIAS_CFG1 0x09
#define BL_FULL_CURRENT 0x15
#define LCD_BIAS_CFG2 0x0A
#define LCD_BIAS_CFG3 0x0B
#define LCD_BOOST_CFG 0x0C
#define OUTP_CFG 0x0D
#define OUTN_CFG 0x0E
#define FLAG 0x0F
#define BL_OPTION1 0x10
#define BL_OPTION2 0x11
#define PWM2DIG_LSBs 0x12
#define PWM2DIG_MSBs 0x13
#define BL_DIMMING 0x14
#define PWM_RAMP_TIME 0x15

/* definition */
#define BL_EN_BIT BIT(6)
#define LCD_BIAS_EN 0x9F
#define PWM_HYST 0x5

struct ktz8866 {
	struct i2c_client *client;
	struct regmap *regmap;
	bool led_on;
	bool legacy;
};

static const struct regmap_config ktz8866_regmap_config = {
	.reg_bits = 8,
	.val_bits = 8,
	.max_register = REG_MAX,
};

static int ktz8866_write(struct ktz8866 *ktz, unsigned int reg,
			 unsigned int val)
{
	return regmap_write(ktz->regmap, reg, val);
}

static int ktz8866_update_bits(struct ktz8866 *ktz, unsigned int reg,
			       unsigned int mask, unsigned int val)
{
	return regmap_update_bits(ktz->regmap, reg, mask, val);
}

static int ktz8866_backlight_update_status(struct backlight_device *backlight_dev)
{
	struct ktz8866 *ktz = bl_get_data(backlight_dev);
	unsigned int requested = backlight_get_brightness(backlight_dev);
	unsigned int brightness = requested;
	int ret;

	if (ktz->legacy) {
		unsigned int idx = min(requested, (unsigned int)MAX_BRIGHTNESS);
		brightness = enuma_bl_level_remap[idx];
	}

	if (!ktz->led_on && brightness > 0) {
		ret = ktz8866_update_bits(ktz, BL_EN, BL_EN_BIT, BL_EN_BIT);
		if (ret)
			return ret;
		ktz->led_on = true;
	} else if (brightness == 0) {
		ret = ktz8866_update_bits(ktz, BL_EN, BL_EN_BIT, 0);
		if (ret)
			return ret;
		ktz->led_on = false;
	}

	/* Set brightness */
	ret = ktz8866_write(ktz, BL_BRT_LSB, brightness & 0x7);
	if (ret)
		return ret;
	ret = ktz8866_write(ktz, BL_BRT_MSB, (brightness >> 3) & 0xFF);
	if (ret)
		return ret;

	if (ktz->legacy) {
		static int trace_count;

		if (trace_count < 8) {
			unsigned int cfg1 = 0, bl_en = 0, lsb = 0, msb = 0, flag = 0;

			trace_count++;
			regmap_read(ktz->regmap, BL_CFG1, &cfg1);
			regmap_read(ktz->regmap, BL_EN, &bl_en);
			regmap_read(ktz->regmap, BL_BRT_LSB, &lsb);
			regmap_read(ktz->regmap, BL_BRT_MSB, &msb);
			regmap_read(ktz->regmap, FLAG, &flag);
			dev_info(&ktz->client->dev,
				 "ktz8866 set[%d]: req=%u map=%u hw=%u cfg1=%#x bl_en=%#x flag=%#x\n",
				 trace_count, requested, brightness,
				 ((msb & 0xff) << 3) | (lsb & 0x7),
				 cfg1, bl_en, flag);
		}
	}

	return 0;
}

static const struct backlight_ops ktz8866_backlight_ops = {
	.options = BL_CORE_SUSPENDRESUME,
	.update_status = ktz8866_backlight_update_status,
};

static int ktz8866_init(struct ktz8866 *ktz)
{
	unsigned int val = 0;
	int ret;

	if (!of_property_read_u32(ktz->client->dev.of_node, "current-num-sinks", &val))
		ret = ktz8866_write(ktz, BL_EN, BIT(val) - 1);
	else
		/* Enable all 6 current sinks if the number of current sinks isn't specified. */
		ret = ktz8866_write(ktz, BL_EN, BIT(6) - 1);
	if (ret)
		return ret;

	if (!of_property_read_u32(ktz->client->dev.of_node, "kinetic,current-ramp-delay-ms", &val)) {
		if (val <= 128)
			ret = ktz8866_write(ktz, BL_CFG2,
					BIT(7) | (ilog2(val) << 3) | PWM_HYST);
		else
			ret = ktz8866_write(ktz, BL_CFG2,
					BIT(7) | ((5 + val / 64) << 3) | PWM_HYST);
		if (ret)
			return ret;
	}

	if (!of_property_read_u32(ktz->client->dev.of_node, "kinetic,led-enable-ramp-delay-ms", &val)) {
		if (val == 0)
			ret = ktz8866_write(ktz, BL_DIMMING, 0);
		else {
			unsigned int ramp_off_time = ilog2(val) + 1;
			unsigned int ramp_on_time = ramp_off_time << 4;
			ret = ktz8866_write(ktz, BL_DIMMING,
					ramp_on_time | ramp_off_time);
		}
		if (ret)
			return ret;
	}

	if (of_property_read_bool(ktz->client->dev.of_node, "kinetic,enable-lcd-bias"))
		return ktz8866_write(ktz, LCD_BIAS_CFG1, LCD_BIAS_EN);

	return 0;
}

/*
 * The vendor 4.19 node uses the same KTZ8866 register defaults as the stock
 * driver: OVP/ramp/bias and the panel-strap-selected full-scale current.
 * The bias outputs are enabled later through the existing ENP/ENN fixed
 * regulators referenced by the panel; this driver must not own those GPIOs.
 */
static int ktz8866_legacy_init(struct ktz8866 *ktz, int panel_id)
{
	static const struct {
		u8 reg;
		u8 val;
	} seq[] = {
		{ BL_BRT_LSB, 0x01 },
		{ BL_BRT_MSB, 0x7e },
		/* Bit 0 (PWM_EN)=0: pure I2C mode so LEDs do not stay dark if panel CABC PWM is off. */
		{ BL_CFG1, 0x32 },
		{ BL_FULL_CURRENT, 0xb1 },		/* FULL_CURRENT, panel-dependent */
		{ BL_CFG2, 0xbd },
		{ BL_DIMMING, 0x11 },
		{ LCD_BIAS_CFG1, LCD_BIAS_EN },
	};
	u8 full_current = 0xb1;
	int i, ret;

	if (panel_id == 0)
		full_current = 0xc1;

	for (i = 0; i < ARRAY_SIZE(seq); i++) {
		u8 val = seq[i].val;

		if (seq[i].reg == BL_FULL_CURRENT)
			val = full_current;
		ret = ktz8866_write(ktz, seq[i].reg, val);
		if (ret)
			return ret;
	}

	return ktz8866_write(ktz, BL_EN, 0x5f);
}

static int ktz8866_enable_optional_regulator(struct device *dev,
		const char *name)
{
	int ret;

	/*
	 * The legacy node has no vddpos/vddneg, so a missing supply must not
	 * instantiate a dummy regulator.  With devm registration the real
	 * supply is disabled automatically if a later probe step fails.
	 */
	ret = devm_regulator_get_enable_optional(dev, name);
	if (ret == -ENODEV)
		return 0;

	return ret;
}

static void ktz8866_hwen_off(void *data)
{
	gpiod_set_value_cansleep(data, 0);
}

static int ktz8866_probe(struct i2c_client *client)
{
	struct backlight_device *backlight_dev;
	struct backlight_properties props;
	struct ktz8866 *ktz;
	struct gpio_desc *enable_gpio, *panelid;
	bool legacy;
	int ret, panel_id = -1;

	ktz = devm_kzalloc(&client->dev, sizeof(*ktz), GFP_KERNEL);
	if (!ktz)
		return -ENOMEM;

	ktz->client = client;
	ktz->regmap = devm_regmap_init_i2c(client, &ktz8866_regmap_config);
	if (IS_ERR(ktz->regmap))
		return dev_err_probe(&client->dev, PTR_ERR(ktz->regmap),
				"failed to init regmap\n");

	legacy = of_device_is_compatible(client->dev.of_node, "ktz,ktz8866");
	ktz->legacy = legacy;

	if (legacy) {
		/*
		 * The vendor node does not model vddpos/vddneg.  Do not let
		 * the regulator core provide a dummy: enable them only when
		 * the DT actually describes a real supply.
		 */
		ret = ktz8866_enable_optional_regulator(&client->dev, "vddpos");
		if (ret)
			return dev_err_probe(&client->dev, ret,
					"failed to enable vddpos\n");
		ret = ktz8866_enable_optional_regulator(&client->dev, "vddneg");
		if (ret)
			return dev_err_probe(&client->dev, ret,
					"failed to enable vddneg\n");

		enable_gpio = devm_gpiod_get(&client->dev, "enable", GPIOD_OUT_HIGH);
		if (IS_ERR(enable_gpio))
			return dev_err_probe(&client->dev, PTR_ERR(enable_gpio),
					     "failed to get HWEN GPIO\n");
		ret = devm_add_action_or_reset(&client->dev, ktz8866_hwen_off, enable_gpio);
		if (ret)
			return dev_err_probe(&client->dev, ret,
					"failed to register HWEN unwind\n");

		/* Optional strap; it selects the panel full-scale current. */
		panelid = devm_gpiod_get_optional(&client->dev, "panelid", GPIOD_IN);
		if (IS_ERR(panelid))
			return dev_err_probe(&client->dev, PTR_ERR(panelid),
					     "failed to get panel-id GPIO\n");
		if (panelid) {
			ret = gpiod_get_value_cansleep(panelid);
			if (ret < 0)
				return dev_err_probe(&client->dev, ret,
						     "failed to read panel ID\n");
			panel_id = ret;
		}
	} else {
		ret = devm_regulator_get_enable(&client->dev, "vddpos");
		if (ret)
			return dev_err_probe(&client->dev, ret,
					"get regulator vddpos failed\n");
		ret = devm_regulator_get_enable(&client->dev, "vddneg");
		if (ret)
			return dev_err_probe(&client->dev, ret,
					"get regulator vddneg failed\n");

		enable_gpio = devm_gpiod_get_optional(&client->dev, "enable", GPIOD_OUT_HIGH);
		if (IS_ERR(enable_gpio))
			return PTR_ERR(enable_gpio);
	}

	/*
	 * Legacy hardware must be programmed before the raw backlight device
	 * becomes visible to the panel driver.
	 */
	if (legacy) {
		unsigned int cfg1 = 0, bl_en = 0, bias = 0, flag = 0;

		ret = ktz8866_legacy_init(ktz, panel_id);
		if (ret)
			return dev_err_probe(&client->dev, ret,
					"failed to initialize KTZ8866\n");
		ktz->led_on = true;
		regmap_read(ktz->regmap, BL_CFG1, &cfg1);
		regmap_read(ktz->regmap, BL_EN, &bl_en);
		regmap_read(ktz->regmap, LCD_BIAS_CFG1, &bias);
		regmap_read(ktz->regmap, FLAG, &flag);
		dev_info(&client->dev,
			 "ktz8866 legacy init ok: panel_id=%d cfg1=%#x bl_en=%#x bias=%#x flag=%#x\n",
			 panel_id, cfg1, bl_en, bias, flag);
	}

	memset(&props, 0, sizeof(props));
	props.type = BACKLIGHT_RAW;
	props.max_brightness = MAX_BRIGHTNESS;
	props.brightness = DEFAULT_BRIGHTNESS;
	props.scale = BACKLIGHT_SCALE_LINEAR;

	backlight_dev = devm_backlight_device_register(&client->dev,
			legacy ? dev_name(&client->dev) : "ktz8866-backlight",
			&client->dev, ktz, &ktz8866_backlight_ops, &props);
	if (IS_ERR(backlight_dev))
		return dev_err_probe(&client->dev, PTR_ERR(backlight_dev),
				"failed to register backlight device\n");

	if (!legacy) {
		ret = ktz8866_init(ktz);
		if (ret)
			return dev_err_probe(&client->dev, ret,
					"failed to initialize KTZ8866\n");
	}

	i2c_set_clientdata(client, backlight_dev);
	return backlight_update_status(backlight_dev);
}

static void ktz8866_remove(struct i2c_client *client)
{
	struct backlight_device *backlight_dev = i2c_get_clientdata(client);
	int ret;

	backlight_dev->props.brightness = 0;
	ret = backlight_update_status(backlight_dev);
	if (ret)
		dev_warn(&client->dev, "failed to disable backlight: %d\n", ret);
}

static const struct i2c_device_id ktz8866_ids[] = {
	{ "ktz8866", 0 },
	{},
};
MODULE_DEVICE_TABLE(i2c, ktz8866_ids);

static const struct of_device_id ktz8866_match_table[] = {
	{
		.compatible = "kinetic,ktz8866",
	},
	{
		.compatible = "ktz,ktz8866",
	},
	{},
};

static struct i2c_driver ktz8866_driver = {
	.driver = {
		.name = "ktz8866",
		.of_match_table = ktz8866_match_table,
	},
	.probe = ktz8866_probe,
	.remove = ktz8866_remove,
	.id_table = ktz8866_ids,
};

module_i2c_driver(ktz8866_driver);

MODULE_DESCRIPTION("Kinetic KTZ8866 Backlight Driver");
MODULE_AUTHOR("Jianhua Lu <lujianhua000@gmail.com>");
MODULE_LICENSE("GPL");
