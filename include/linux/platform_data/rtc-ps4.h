/* SPDX-License-Identifier: GPL-2.0 */
#ifndef __LINUX_PLATFORM_DATA_RTC_PS4_H
#define __LINUX_PLATFORM_DATA_RTC_PS4_H

#include <linux/types.h>

struct ps4_rtc_pdata {
	void __iomem *regs;
	void __iomem *status;
	bool byte_regs;
	s64 epoch;
};

#endif
