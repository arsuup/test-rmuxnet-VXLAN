// SPDX-License-Identifier: GPL-2.0-only

#include <linux/module.h>
#include <linux/platform_device.h>
#include <linux/mutex.h>
#include <asm/ps4.h>

#define PS4_BUZZER_ICC_MAJOR	0x09
#define PS4_BUZZER_ICC_MINOR	0x00
#define PS4_BUZZER_PAYLOAD_LEN	1

static DEFINE_MUTEX(ps4_buzzer_lock);

static int ps4_buzzer_send(u8 value)
{
	u8 payload = value;
	u8 reply[16];
	int ret;

	mutex_lock(&ps4_buzzer_lock);
	ret = ps4sb_icc_cmd(PS4_BUZZER_ICC_MAJOR, PS4_BUZZER_ICC_MINOR,
			    &payload, PS4_BUZZER_PAYLOAD_LEN,
			    reply, sizeof(reply));
	mutex_unlock(&ps4_buzzer_lock);

	return ret;
}

static ssize_t beep_store(struct device *dev, struct device_attribute *attr,
			  const char *buf, size_t count)
{
	u8 val;
	int ret;

	ret = kstrtou8(buf, 0, &val);
	if (ret)
		return ret;

	ret = ps4_buzzer_send(val);
	if (ret < 0)
		return ret;

	return count;
}

static DEVICE_ATTR_WO(beep);

static struct attribute *ps4_buzzer_attrs[] = {
	&dev_attr_beep.attr,
	NULL,
};

ATTRIBUTE_GROUPS(ps4_buzzer);

static int ps4_buzzer_probe(struct platform_device *pdev)
{
	dev_info(&pdev->dev, "PS4 buzzer driver ready.\n");
	return 0;
}

static struct platform_driver ps4_buzzer_driver = {
	.probe  = ps4_buzzer_probe,
	.driver = {
		.name		= "ps4-buzzer",
		.dev_groups	= ps4_buzzer_groups,
	},
};
module_platform_driver(ps4_buzzer_driver);

MODULE_LICENSE("GPL");
MODULE_AUTHOR("Armandas Kvietkus <armandas.kvietkus@proton.me>");
MODULE_DESCRIPTION("PS4 southbridge front panel buzzer driver");
MODULE_ALIAS("platform:ps4-buzzer");
