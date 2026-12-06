/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef __LINUX_MFD_PS4_ICC_H
#define __LINUX_MFD_PS4_ICC_H

#include <linux/types.h>

struct ps4_i2c_pdata {
	u8 data_off;
	u8 err_off;
};

#endif
