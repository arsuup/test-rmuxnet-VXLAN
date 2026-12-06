/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef __LINUX_PLATFORM_DATA_PS4_UART_H
#define __LINUX_PLATFORM_DATA_PS4_UART_H

#include <linux/types.h>

struct ps4_uart_port_pdata {
	phys_addr_t mapbase;
	void __iomem *membase;
	int irq;
};

struct ps4_uart_pdata {
	unsigned int uartclk;
	unsigned int count;
	unsigned int regshift;
	struct ps4_uart_port_pdata port[2];
};

#endif
