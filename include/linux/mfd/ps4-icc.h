/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef __LINUX_MFD_PS4_ICC_H
#define __LINUX_MFD_PS4_ICC_H

struct ps4sb_dev;

struct ps4_icc_pdata {
	struct ps4sb_dev *sb;
};

struct ps4_i2c_pdata {
	struct ps4sb_dev *sb;
};

#endif
