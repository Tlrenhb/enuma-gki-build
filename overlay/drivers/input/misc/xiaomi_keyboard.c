// SPDX-License-Identifier: GPL-2.0-only
/*
 * Xiaomi Pad keyboard connection controller (enuma), ported to GKI 6.6.
 *
 * Detects keyboard attach/detach via a GPIO IRQ and exposes a sysfs
 * connection status; drives the keyboard reset / power GPIOs and pinctrl.
 *
 * Porting notes vs the 4.19 vendor driver:
 *  - Legacy GPIO-number API (of_get_named_gpio_flags / gpio_request_one) is
 *    gone in 6.6 (no CONFIG_GPIOLIB_LEGACY); use descriptor-based gpiod.
 *  - The Xiaomi mi_drm display-blank notifier is not present in the GKI tree.
 *    Display-blank suspend/resume of the keyboard is therefore stubbed out
 *    until the Xiaomi display notifier is migrated; attach/detach detection
 *    (the core function) is unaffected.
 *  - usb_reset_host() is a Xiaomi USB-host helper not available here; the
 *    "host_reset" sysfs command only toggles the reset GPIO.
 */

#include <linux/delay.h>
#include <linux/err.h>
#include <linux/gpio/consumer.h>
#include <linux/interrupt.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/notifier.h>
#include <linux/of.h>
#include <linux/pinctrl/consumer.h>
#include <linux/platform_device.h>
#include <linux/pm.h>
#include <linux/power_supply.h>
#include <linux/slab.h>
#include <linux/workqueue.h>

#define XIAOMI_KB_TAG "xiaomi-keyboard"
#define MI_KB_INFO(fmt, args...) \
	pr_info("[%s] %s %d: " fmt, XIAOMI_KB_TAG, __func__, __LINE__, ##args)
#define MI_KB_ERR(fmt, args...) \
	pr_err("[%s] %s %d: " fmt, XIAOMI_KB_TAG, __func__, __LINE__, ##args)

struct xiaomi_keyboard_data {
	struct gpio_desc *rst_gpiod;
	struct gpio_desc *in_irq_gpiod;
	struct gpio_desc *vdd_gpiod;
	bool dev_pm_suspend;
	int irq;
	struct platform_device *pdev;
	struct pinctrl *pinctrl;
	struct pinctrl_state *pins_active;
	struct pinctrl_state *pins_suspend;
	struct workqueue_struct *event_wq;
	struct work_struct resume_work;
	struct work_struct suspend_work;
	int keyboard_conn_status;
	struct mutex rw_mutex; /* serializes conn_status read/write */
	struct mutex power_supply_lock; /* serializes is_usb_exist updates */
	struct work_struct power_supply_work;
	struct notifier_block power_supply_notifier;
	int is_usb_exist;
	bool keyboard_is_enable;
	bool is_in_suspend;
};

static struct xiaomi_keyboard_data *mdata;
static void set_keyboard_status(bool on);

static void xiaomi_keyboard_reset(void)
{
	if (!mdata || !mdata->rst_gpiod) {
		MI_KB_ERR("reset failed! Invalid Memory\n");
		return;
	}
	MI_KB_INFO("xiaomi keyboard IC Reset\n");
	gpiod_set_value_cansleep(mdata->rst_gpiod, 0);
	msleep(100);
	gpiod_set_value_cansleep(mdata->rst_gpiod, 1);
}

static void xiaomi_keyboard_connected_notify(struct device *dev)
{
	sysfs_notify(&dev->kobj, NULL, "xiaomi_keyboard_conn_status");
	MI_KB_INFO("connected status notify\n");
}

static ssize_t xiaomi_keyboard_conn_status_show(struct device *dev,
						struct device_attribute *attr,
						char *buf)
{
	int value = 1;

	if (!mdata) {
		MI_KB_ERR("Invalid driver info\n");
		return 0;
	}

	mutex_lock(&mdata->rw_mutex);
	value = mdata->keyboard_conn_status;
	mutex_unlock(&mdata->rw_mutex);

	return scnprintf(buf, PAGE_SIZE, "%d", value);
}

static ssize_t xiaomi_keyboard_conn_status_store(struct device *dev,
						 struct device_attribute *attr,
						 const char *buf, size_t count)
{
	char *cmd;

	cmd = kzalloc(count + 1, GFP_KERNEL);
	if (!cmd)
		return -ENOMEM;
	memcpy(cmd, buf, count);

	if (!mdata)
		goto out;

	if (!strncmp(cmd, "reset", 5)) {
		xiaomi_keyboard_reset();
	} else if (!strncmp(cmd, "enable_keyboard", 15)) {
		MI_KB_INFO("enable keyboard\n");
		set_keyboard_status(1);
	} else if (!strncmp(cmd, "disable_keyboard", 16)) {
		MI_KB_INFO("disable keyboard\n");
		set_keyboard_status(0);
	} else if (!strncmp(cmd, "host_reset", 10)) {
		MI_KB_ERR("Reset Host!\n");
		gpiod_set_value_cansleep(mdata->rst_gpiod, 0);
		msleep(100);
		/* usb_reset_host() is Xiaomi-specific and not available here. */
		ssleep(3);
		gpiod_set_value_cansleep(mdata->rst_gpiod, 1);
	} else {
		MI_KB_ERR("Undefined CMD: %s\n", cmd);
	}
out:
	kfree(cmd);
	return count;
}

static DEVICE_ATTR_RW(xiaomi_keyboard_conn_status);

static irqreturn_t xiaomi_keyboard_irq_func(int irq, void *data)
{
	pm_wakeup_event(&mdata->pdev->dev, 500);

	mutex_lock(&mdata->rw_mutex);
	mdata->keyboard_conn_status = !mdata->keyboard_conn_status;
	mutex_unlock(&mdata->rw_mutex);

	xiaomi_keyboard_connected_notify(&mdata->pdev->dev);
	MI_KB_INFO("keyboard connected status: %d\n",
		   mdata->keyboard_conn_status);
	return IRQ_HANDLED;
}

static int xiaomi_keyboard_setup_gpio(struct xiaomi_keyboard_data *md)
{
	int ret;

	gpiod_set_value_cansleep(md->rst_gpiod, 1);

	md->irq = gpiod_to_irq(md->in_irq_gpiod);
	if (md->irq < 0)
		return md->irq;

	ret = request_threaded_irq(md->irq, NULL, xiaomi_keyboard_irq_func,
				   IRQF_TRIGGER_RISING | IRQF_ONESHOT,
				   "MiKB-IRQ", md);
	if (ret)
		MI_KB_ERR("request threaded irq failed\n");
	return ret;
}

static int xiaomi_keyboard_resetup_gpio(struct xiaomi_keyboard_data *md)
{
	gpiod_set_value_cansleep(md->rst_gpiod, 0);
	free_irq(md->irq, md);
	return 0;
}

static int xiaomi_keyboard_pinctrl_init(struct device *dev)
{
	mdata->pinctrl = devm_pinctrl_get(dev);
	if (IS_ERR_OR_NULL(mdata->pinctrl)) {
		MI_KB_ERR("Failed to get pinctrl, please check dts\n");
		return PTR_ERR(mdata->pinctrl);
	}
	mdata->pins_active = pinctrl_lookup_state(mdata->pinctrl,
						  "pm_kb_active");
	if (IS_ERR_OR_NULL(mdata->pins_active)) {
		MI_KB_ERR("Pin state [active] not found\n");
		return PTR_ERR(mdata->pins_active);
	}
	mdata->pins_suspend = pinctrl_lookup_state(mdata->pinctrl,
						   "pm_kb_suspend");
	if (IS_ERR_OR_NULL(mdata->pins_suspend)) {
		MI_KB_ERR("Pin state [suspend] not found\n");
		return PTR_ERR(mdata->pins_suspend);
	}
	return 0;
}

static int xiaomi_keyboard_power_on(void)
{
	if (mdata->vdd_gpiod)
		gpiod_set_value_cansleep(mdata->vdd_gpiod, 1);
	return 0;
}

static void xiaomi_keyboard_power_off(void)
{
	if (mdata->vdd_gpiod)
		gpiod_set_value_cansleep(mdata->vdd_gpiod, 0);
}

static int xiaomi_keyboard_suspend(struct device *dev)
{
	int ret = 0;

	if (mdata->pinctrl && mdata->pins_suspend) {
		ret = (mdata->keyboard_is_enable && mdata->is_usb_exist) ?
			0 : pinctrl_select_state(mdata->pinctrl,
						 mdata->pins_suspend);
		if (ret < 0)
			MI_KB_ERR("Set suspend pin state error:%d\n", ret);
	}
	return ret;
}

static int xiaomi_keyboard_resume(struct device *dev)
{
	int ret = 0;

	if (!mdata->keyboard_is_enable)
		return -1;
	if (mdata->pinctrl && mdata->pins_active) {
		ret = pinctrl_select_state(mdata->pinctrl, mdata->pins_active);
		if (ret < 0)
			MI_KB_ERR("Set active pin state error:%d\n", ret);
	}
	return ret;
}

static int xiaomi_keyboard_pm_suspend(struct device *dev)
{
	enable_irq_wake(mdata->irq);
	mdata->dev_pm_suspend = true;
	return 0;
}

static int xiaomi_keyboard_pm_resume(struct device *dev)
{
	disable_irq_wake(mdata->irq);
	mdata->dev_pm_suspend = false;
	return 0;
}

static const struct dev_pm_ops xiaomi_keyboard_pm_ops = {
	.suspend = xiaomi_keyboard_pm_suspend,
	.resume = xiaomi_keyboard_pm_resume,
};

static void keyboard_resume_work(struct work_struct *work)
{
	struct xiaomi_keyboard_data *md =
		container_of(work, struct xiaomi_keyboard_data, resume_work);

	xiaomi_keyboard_resume(&md->pdev->dev);
}

static void keyboard_suspend_work(struct work_struct *work)
{
	struct xiaomi_keyboard_data *md =
		container_of(work, struct xiaomi_keyboard_data, suspend_work);

	xiaomi_keyboard_suspend(&md->pdev->dev);
}

static int kb_power_supply_event(struct notifier_block *nb,
				 unsigned long event, void *ptr)
{
	struct xiaomi_keyboard_data *md =
		container_of(nb, struct xiaomi_keyboard_data,
			     power_supply_notifier);

	queue_work(md->event_wq, &md->power_supply_work);
	return 0;
}

static void kb_power_supply_work(struct work_struct *work)
{
	struct xiaomi_keyboard_data *md =
		container_of(work, struct xiaomi_keyboard_data,
			     power_supply_work);
	int is_usb_exist;

	mutex_lock(&md->power_supply_lock);
	is_usb_exist = !!power_supply_is_system_supplied();
	if (is_usb_exist != md->is_usb_exist) {
		md->is_usb_exist = is_usb_exist;
		MI_KB_INFO("power supply is: %d\n", md->is_usb_exist);
	}
	mutex_unlock(&md->power_supply_lock);
}

static void set_keyboard_status(bool on)
{
	int ret;

	if (!mdata) {
		MI_KB_ERR("mdata not ready, return!\n");
		return;
	}

	if (on && !mdata->keyboard_is_enable) {
		ret = xiaomi_keyboard_power_on();
		if (ret) {
			MI_KB_ERR("Init 3.3V power failed\n");
			return;
		}
		usleep_range(1000, 2000);
		ret = xiaomi_keyboard_setup_gpio(mdata);
		if (ret) {
			MI_KB_ERR("setup gpio failed\n");
			return;
		}
		usleep_range(2000, 3000);
		if (!mdata->is_in_suspend) {
			ret = pinctrl_select_state(mdata->pinctrl,
						   mdata->pins_active);
			if (ret < 0)
				MI_KB_ERR("Set active pin state error:%d\n",
					  ret);
		}
		mdata->keyboard_is_enable = true;
	} else if (!on && mdata->keyboard_is_enable) {
		if (!mdata->is_in_suspend) {
			ret = pinctrl_select_state(mdata->pinctrl,
						   mdata->pins_suspend);
			if (ret < 0)
				MI_KB_ERR("Set suspend pin state error:%d\n",
					  ret);
		}
		ret = xiaomi_keyboard_resetup_gpio(mdata);
		if (ret < 0) {
			MI_KB_ERR("resetup gpio failed\n");
			return;
		}
		xiaomi_keyboard_power_off();
		mdata->keyboard_is_enable = false;
	} else {
		MI_KB_INFO("keyboard status do not need change!\n");
	}
}

static int xiaomi_keyboard_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	int ret;

	mdata = kzalloc(sizeof(*mdata), GFP_KERNEL);
	if (!mdata)
		return -ENOMEM;

	mdata->pdev = pdev;
	mutex_init(&mdata->rw_mutex);
	mutex_init(&mdata->power_supply_lock);

	mdata->rst_gpiod = devm_gpiod_get(dev, "xiaomi-keyboard,rst",
					  GPIOD_OUT_LOW);
	if (IS_ERR(mdata->rst_gpiod)) {
		ret = PTR_ERR(mdata->rst_gpiod);
		goto err_free;
	}
	mdata->in_irq_gpiod = devm_gpiod_get(dev, "xiaomi-keyboard,in-irq",
					     GPIOD_IN);
	if (IS_ERR(mdata->in_irq_gpiod)) {
		ret = PTR_ERR(mdata->in_irq_gpiod);
		goto err_free;
	}
	mdata->vdd_gpiod = devm_gpiod_get_optional(dev, "xiaomi-keyboard,vdd",
						   GPIOD_OUT_HIGH);
	if (IS_ERR(mdata->vdd_gpiod)) {
		ret = PTR_ERR(mdata->vdd_gpiod);
		goto err_free;
	}

	ret = xiaomi_keyboard_pinctrl_init(dev);
	if (ret) {
		MI_KB_ERR("Pinctrl init failed\n");
		goto err_free;
	}

	ret = sysfs_create_file(&dev->kobj,
				&dev_attr_xiaomi_keyboard_conn_status.attr);
	if (ret) {
		MI_KB_ERR("Create sysfs attribute failed\n");
		goto err_free;
	}

	mdata->event_wq = alloc_workqueue("kb-event-queue",
					  WQ_UNBOUND | WQ_HIGHPRI, 1);
	if (!mdata->event_wq) {
		ret = -ENOMEM;
		goto err_sysfs;
	}
	INIT_WORK(&mdata->resume_work, keyboard_resume_work);
	INIT_WORK(&mdata->suspend_work, keyboard_suspend_work);
	INIT_WORK(&mdata->power_supply_work, kb_power_supply_work);

	/*
	 * Xiaomi mi_drm display-blank notifier is not migrated to GKI yet;
	 * keyboard suspend/resume on screen blank is deferred. Attach/detach
	 * detection above is independent of it.
	 */

	mdata->power_supply_notifier.notifier_call = kb_power_supply_event;
	ret = power_supply_reg_notifier(&mdata->power_supply_notifier);
	if (ret) {
		MI_KB_ERR("register power_supply_notifier failed. ret=%d\n",
			  ret);
		goto err_wq;
	}

	MI_KB_INFO("Success\n");
	return 0;

err_wq:
	destroy_workqueue(mdata->event_wq);
err_sysfs:
	sysfs_remove_file(&dev->kobj,
			  &dev_attr_xiaomi_keyboard_conn_status.attr);
err_free:
	mutex_destroy(&mdata->rw_mutex);
	mutex_destroy(&mdata->power_supply_lock);
	kfree(mdata);
	mdata = NULL;
	MI_KB_ERR("Failed\n");
	return ret;
}

static void xiaomi_keyboard_remove(struct platform_device *pdev)
{
	power_supply_unreg_notifier(&mdata->power_supply_notifier);
	destroy_workqueue(mdata->event_wq);
	sysfs_remove_file(&pdev->dev.kobj,
			  &dev_attr_xiaomi_keyboard_conn_status.attr);
	xiaomi_keyboard_power_off();
	mutex_destroy(&mdata->rw_mutex);
	mutex_destroy(&mdata->power_supply_lock);
	kfree(mdata);
	mdata = NULL;
}

static const struct of_device_id xiaomi_keyboard_dt_match[] = {
	{ .compatible = "xiaomi,keyboard" },
	{}
};
MODULE_DEVICE_TABLE(of, xiaomi_keyboard_dt_match);

static struct platform_driver xiaomi_keyboard_driver = {
	.probe = xiaomi_keyboard_probe,
	.remove_new = xiaomi_keyboard_remove,
	.driver = {
		.name = "xiaomi-keyboard",
		.of_match_table = xiaomi_keyboard_dt_match,
		.pm = &xiaomi_keyboard_pm_ops,
	},
};
module_platform_driver(xiaomi_keyboard_driver);

MODULE_DESCRIPTION("Xiaomi Pad keyboard connection controller (GKI 6.6 port)");
MODULE_AUTHOR("Tonghui Wang <wangtonghui@xiaomi.com>");
MODULE_LICENSE("GPL");
