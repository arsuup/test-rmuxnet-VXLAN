/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef __LINUX_MFD_PS4_SOUTHBRIDGE_H
#define __LINUX_MFD_PS4_SOUTHBRIDGE_H

#include <linux/compiler_types.h>

#define PS4SB_FUNC_ID_MEM	6

#define AEOLIA_SPM_BP_BASE	0x2f000
#define AEOLIA_SPM_BP_SIZE	0x20

struct pci_dev;

#if IS_ENABLED(CONFIG_MFD_PS4_SOUTHBRIDGE)
int ps4sb_baikal_usb_phy_init(struct pci_dev *dev, void __iomem *xbar, int inst);
void ps4sb_baikal_usb_post_reset(void __iomem *xbar, int inst);
#else
static inline int ps4sb_baikal_usb_phy_init(struct pci_dev *dev,
					    void __iomem *xbar, int inst)
{
	return 0;
}

static inline void ps4sb_baikal_usb_post_reset(void __iomem *xbar, int inst)
{
}
#endif

#endif
