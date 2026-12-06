// SPDX-License-Identifier: GPL-2.0-only

#include <linux/module.h>
#include <linux/platform_device.h>
#include <linux/platform_data/ps4-uart.h>
#include <linux/serial_8250.h>
#include <linux/serial_core.h>
#include <linux/serial_reg.h>

struct ps4_uart {
	struct device *dev;
	int line[2];
	unsigned int count;
};

static void ps4_uart_stop(struct ps4_uart *u)
{
	int i;

	for (i = 0; i < u->count; i++) {
		if (u->line[i] >= 0) {
			serial8250_unregister_port(u->line[i]);
			u->line[i] = -1;
		}
	}
}

static int ps4_uart_start(struct ps4_uart *u, const struct ps4_uart_pdata *pdata)
{
	struct uart_8250_port uart;
	int i;

	for (i = 0; i < pdata->count; i++)
		u->line[i] = -1;

	for (i = 0; i < pdata->count; i++) {
		memset(&uart, 0, sizeof(uart));
		uart.port.irq = pdata->port[i].irq;
		uart.port.uartclk = pdata->uartclk;
		uart.port.flags = UPF_SHARE_IRQ;
		uart.port.iotype = UPIO_MEM32;
		uart.port.mapbase = pdata->port[i].mapbase;
		uart.port.membase = pdata->port[i].membase;
		uart.port.regshift = pdata->regshift;
		uart.port.dev = u->dev;

		u->line[i] = serial8250_register_8250_port(&uart);
		if (u->line[i] < 0) {
			ps4_uart_stop(u);
			dev_err(u->dev, "failed to register serial port %d\n", i);
			return -EIO;
		}
	}
	return 0;
}

#ifdef CONFIG_PM
static int ps4_uart_suspend(struct device *dev)
{
	struct ps4_uart *u = dev_get_drvdata(dev);
	int i;

	for (i = 0; i < u->count; i++)
		if (u->line[i] >= 0)
			serial8250_suspend_port(u->line[i]);
	return 0;
}

static int ps4_uart_resume(struct device *dev)
{
	struct ps4_uart *u = dev_get_drvdata(dev);
	int i;

	for (i = 0; i < u->count; i++)
		if (u->line[i] >= 0)
			serial8250_resume_port(u->line[i]);
	return 0;
}

static const struct dev_pm_ops ps4_uart_pm_ops = {
	.suspend = ps4_uart_suspend,
	.resume = ps4_uart_resume,
};
#define PS4_UART_PM_OPS (&ps4_uart_pm_ops)
#else
#define PS4_UART_PM_OPS NULL
#endif

static int ps4_uart_probe(struct platform_device *pdev)
{
	const struct ps4_uart_pdata *pdata = dev_get_platdata(&pdev->dev);
	struct ps4_uart *u;

	if (!pdata)
		return -EINVAL;

	u = devm_kzalloc(&pdev->dev, sizeof(*u), GFP_KERNEL);
	if (!u)
		return -ENOMEM;

	u->dev = &pdev->dev;
	u->count = pdata->count;
	platform_set_drvdata(pdev, u);

	return ps4_uart_start(u, pdata);
}

static void ps4_uart_remove(struct platform_device *pdev)
{
	struct ps4_uart *u = platform_get_drvdata(pdev);

	if (u)
		ps4_uart_stop(u);
}

static struct platform_driver ps4_uart_driver = {
	.probe = ps4_uart_probe,
	.remove = ps4_uart_remove,
	.driver = {
		.name = "ps4-uart",
		.pm = PS4_UART_PM_OPS,
	},
};
module_platform_driver(ps4_uart_driver);
