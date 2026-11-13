// SPDX-License-Identifier: GPL-2.0-only
#include <linux/input.h>
#include <linux/module.h>
#include <linux/notifier.h>
#include <linux/platform_device.h>
#include <asm/ps4.h>

struct ps4_pwrbutton {
	struct input_dev *input;
	struct notifier_block nb;
};

static int ps4_pwrbutton_event(struct notifier_block *nb, unsigned long event,
			       void *data)
{
	struct ps4_pwrbutton *pb = container_of(nb, struct ps4_pwrbutton, nb);

	switch (event) {
	case PS4SB_ICC_EVENT_POWER_PRESS:
	case PS4SB_ICC_EVENT_POWER_RELEASE:
		input_report_key(pb->input, KEY_POWER,
				 event == PS4SB_ICC_EVENT_POWER_PRESS);
		input_sync(pb->input);
		return NOTIFY_STOP;
	}
	return NOTIFY_DONE;
}

static void ps4_pwrbutton_unregister(void *data)
{
	struct ps4_pwrbutton *pb = data;

	ps4sb_icc_notifier_unregister(&pb->nb);
}

static void ps4_pwrbutton_enable(struct device *dev, u16 button,
				 const char *what)
{
	int ret = ps4sb_icc_cmd(8, 1, &button, sizeof(button), NULL, 0);

	if (ret < 0)
		dev_info(dev, "failed to enable %s notifications (%d)\n", what,
			 ret);
}

static int ps4_pwrbutton_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct ps4_pwrbutton *pb;
	int ret;

	pb = devm_kzalloc(dev, sizeof(*pb), GFP_KERNEL);
	if (!pb)
		return -ENOMEM;

	pb->input = devm_input_allocate_device(dev);
	if (!pb->input)
		return -ENOMEM;

	pb->input->name = "Power Button";
	pb->input->phys = "LNXPWRBN/button/input0";
	pb->input->id.bustype = BUS_HOST;
	pb->input->id.product = 0x02;
	input_set_capability(pb->input, EV_KEY, KEY_POWER);

	ret = input_register_device(pb->input);
	if (ret)
		return ret;

	pb->nb.notifier_call = ps4_pwrbutton_event;
	ret = ps4sb_icc_notifier_register(&pb->nb);
	if (ret)
		return ret;
	ret = devm_add_action_or_reset(dev, ps4_pwrbutton_unregister, pb);
	if (ret)
		return ret;

	ps4_pwrbutton_enable(dev, 0x100, "power");
	ps4_pwrbutton_enable(dev, 0x102, "reset");
	return 0;
}

static struct platform_driver ps4_pwrbutton_driver = {
	.probe	= ps4_pwrbutton_probe,
	.driver	= {
		.name	= "ps4-pwrbutton",
	},
};
module_platform_driver(ps4_pwrbutton_driver);

MODULE_DESCRIPTION("PS4 southbridge power button driver");
MODULE_LICENSE("GPL");
MODULE_ALIAS("platform:ps4-pwrbutton");
