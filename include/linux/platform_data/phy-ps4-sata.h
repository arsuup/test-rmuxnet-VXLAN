/* SPDX-License-Identifier: GPL-2.0 */
#ifndef __LINUX_PLATFORM_DATA_PHY_PS4_SATA_H
#define __LINUX_PLATFORM_DATA_PHY_PS4_SATA_H

#include <linux/types.h>

struct pci_dev;

enum ps4_sata_phy_type {
	PS4_SATA_PHY_AEOLIA,
	PS4_SATA_PHY_BELIZE,
	PS4_SATA_PHY_BAIKAL,
};

struct ps4_sata_phy_pdata {
	enum ps4_sata_phy_type type;
	struct pci_dev *consumer;
	int bar;
	void __iomem *glue;
	void __iomem *chipid;
};

#endif
