/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef __LINUX_PLATFORM_DATA_PS4_UART_H
#define __LINUX_PLATFORM_DATA_PS4_UART_H

struct ps4sb_dev;

struct ps4_uart_pdata {
	struct ps4sb_dev *sb;
};

#endif
