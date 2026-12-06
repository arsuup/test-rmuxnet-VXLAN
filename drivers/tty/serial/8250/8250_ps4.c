// SPDX-License-Identifier: GPL-2.0-only

#include <linux/module.h>
#include <linux/platform_device.h>
#include <linux/platform_data/ps4-uart.h>
#include <linux/serial_8250.h>
#include <linux/serial_core.h>
#include <linux/serial_reg.h>

#include <linux/mfd/ps4-southbridge.h>

static void ps4_uart_stop(struct ps4sb_dev *sc)
{
	int i;

	for (i = 0; i < sc->family->uart_count; i++) {
		if (sc->serial_line[i] >= 0) {
			serial8250_unregister_port(sc->serial_line[i]);
			sc->serial_line[i] = -1;
		}
	}
}

static int ps4_uart_start(struct ps4sb_dev *sc)
{
	const struct ps4sb_family *f = sc->family;
	struct uart_8250_port uart;
	int i;

	for (i = 0; i < f->uart_count; i++)
		sc->serial_line[i] = -1;

	for (i = 0; i < f->uart_count; i++) {
		u32 off = f->uart_base + (i << 12);

		memset(&uart, 0, sizeof(uart));
		uart.port.irq = ps4sb_irqnum(sc, f->uart_subfunc + i);
		uart.port.uartclk = f->uart_clock;
		uart.port.flags = UPF_SHARE_IRQ;
		uart.port.iotype = UPIO_MEM32;
		uart.port.mapbase = pci_resource_start(sc->pdev, f->uart_bar) + off;
		uart.port.membase = ps4sb_bar(sc, f->uart_bar) + off;
		uart.port.regshift = 2;
		uart.port.dev = &sc->pdev->dev;

		sc->serial_line[i] = serial8250_register_8250_port(&uart);
		if (sc->serial_line[i] < 0) {
			ps4_uart_stop(sc);
			sc_err("Failed to register serial port %d\n", i);
			return -EIO;
		}
	}
	return 0;
}

#ifdef CONFIG_PM
static int ps4_uart_suspend(struct device *dev)
{
	struct ps4_uart_pdata *pdata = dev_get_platdata(dev);
	struct ps4sb_dev *sc = pdata->sb;
	int i;

	for (i = 0; i < sc->family->uart_count; i++)
		if (sc->serial_line[i] >= 0)
			serial8250_suspend_port(sc->serial_line[i]);
	return 0;
}

static int ps4_uart_resume(struct device *dev)
{
	struct ps4_uart_pdata *pdata = dev_get_platdata(dev);
	struct ps4sb_dev *sc = pdata->sb;
	int i;

	for (i = 0; i < sc->family->uart_count; i++)
		if (sc->serial_line[i] >= 0)
			serial8250_resume_port(sc->serial_line[i]);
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
	struct ps4_uart_pdata *pdata = dev_get_platdata(&pdev->dev);

	if (!pdata || !pdata->sb)
		return -EINVAL;

	return ps4_uart_start(pdata->sb);
}

static void ps4_uart_remove(struct platform_device *pdev)
{
	struct ps4_uart_pdata *pdata = dev_get_platdata(&pdev->dev);

	if (pdata && pdata->sb)
		ps4_uart_stop(pdata->sb);
}

static struct platform_driver ps4_uart_driver = {
	.probe	= ps4_uart_probe,
	.remove	= ps4_uart_remove,
	.driver	= {
		.name = "ps4-uart",
		.pm = PS4_UART_PM_OPS,
	},
};
module_platform_driver(ps4_uart_driver);
