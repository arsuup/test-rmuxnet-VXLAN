// SPDX-License-Identifier: GPL-2.0-only

#include <linux/ctype.h>
#include <linux/delay.h>
#include <linux/dmi.h>
#include <linux/init.h>
#include <linux/io.h>
#include <linux/pci.h>
#include <linux/printk.h>
#include <linux/string.h>
#include <asm/io.h>
#include <asm/pci-direct.h>
#include <asm/ps4.h>

#include "ps4-dmi.h"

#define PS4_SF_CTRL		0x1000
#define PS4_SF_BITS		0x1004
#define PS4_SF_ADDR		0x1030
#define PS4_SF_OPCODE		0x1034
#define PS4_SF_RX		0x1038
#define PS4_SF_IRQ_STATUS	0x10a8
#define PS4_SF_IRQ_MASK		0x10ac
#define PS4_SF_CFG		0x10b0
#define PS4_SF_TIMING		0x10c4
#define PS4_SF_UNLOCK		0x4010
#define PS4_SF_CLAIM_STATUS	0xb000
#define PS4_SF_CLAIM		0xb004
#define PS4_SF_PINS		0xeb420

#define PS4_SF_IDS_ADDR		0x1c8030
#define PS4_SF_IDS_SIZE		32

static const char * const ps4_strings[DMI_STRING_MAX] = {
	[DMI_BIOS_VENDOR]           = "Sony Interactive Entertainment Inc.",
	[DMI_BIOS_VERSION]          = "1.00",
	[DMI_BIOS_DATE]             = "11/15/2013",

	[DMI_SYS_VENDOR]            = "Sony Interactive Entertainment Inc.",
	[DMI_PRODUCT_FAMILY]        = "PlayStation",

	[DMI_BOARD_VENDOR]          = "Sony Interactive Entertainment Inc.",

	[DMI_CHASSIS_VENDOR]        = "Sony Interactive Entertainment Inc.",
	[DMI_CHASSIS_TYPE]          = "3",
};

static char ps4_serial[20];
static char ps4_sku[20];
static char ps4_model[64];
static char ps4_family[32];
static char ps4_product_ver[20];
static char ps4_sb_rev[20];

static void __iomem *ps4_sf_low;
static void __iomem *ps4_sf_claim;
static void __iomem *ps4_sf_pins;
static void __iomem *ps4_sf_unlock;

static bool __init ps4_dmi_date_ok(const char *date)
{
	int i;

	if (strlen(date) != 10)
		return false;
	for (i = 0; i < 10; i++) {
		if (i == 2 || i == 5) {
			if (date[i] != '/')
				return false;
		} else if (!isdigit(date[i])) {
			return false;
		}
	}
	return true;
}

static int __init ps4_sf_map(u32 bar4)
{
	ps4_sf_low = early_ioremap(bar4, 0x2000);
	ps4_sf_claim = early_ioremap(bar4 + 0xb000, 0x1000);
	ps4_sf_pins = early_ioremap(bar4 + 0xeb000, 0x1000);
	ps4_sf_unlock = early_ioremap(bar4 + 0x4000, 0x1000);

	if (ps4_sf_low && ps4_sf_claim && ps4_sf_pins && ps4_sf_unlock)
		return 0;
	return -ENOMEM;
}

static void __init ps4_sf_unmap(void)
{
	if (ps4_sf_low) {
		early_iounmap(ps4_sf_low, 0x2000);
		ps4_sf_low = NULL;
	}
	if (ps4_sf_claim) {
		early_iounmap(ps4_sf_claim, 0x1000);
		ps4_sf_claim = NULL;
	}
	if (ps4_sf_pins) {
		early_iounmap(ps4_sf_pins, 0x1000);
		ps4_sf_pins = NULL;
	}
	if (ps4_sf_unlock) {
		early_iounmap(ps4_sf_unlock, 0x1000);
		ps4_sf_unlock = NULL;
	}
}

static bool __init ps4_char_ok(u8 c)
{
	return c >= 0x20 && c < 0x7f;
}

static void __init ps4_read_sb_rev(void)
{
	u8 __iomem *page;
	u32 id;

	page = early_ioremap(0x9b000, 0x1000);
	if (!page)
		return;
	id = readl(page + 0x6e0);
	early_iounmap(page, 0x1000);

	switch (id) {
	case 0x10100:
		strscpy(ps4_sb_rev, "Aeolia A0", sizeof(ps4_sb_rev));
		break;
	case 0x10200:
		strscpy(ps4_sb_rev, "Aeolia A1", sizeof(ps4_sb_rev));
		break;
	case 0x10300:
		strscpy(ps4_sb_rev, "Aeolia A2", sizeof(ps4_sb_rev));
		break;
	case 0x20100:
		strscpy(ps4_sb_rev, "Belize A0", sizeof(ps4_sb_rev));
		break;
	case 0x20200:
		strscpy(ps4_sb_rev, "Belize B0", sizeof(ps4_sb_rev));
		break;
	case 0x30100:
		strscpy(ps4_sb_rev, "Baikal A0", sizeof(ps4_sb_rev));
		break;
	case 0x30200:
		strscpy(ps4_sb_rev, "Baikal B0", sizeof(ps4_sb_rev));
		break;
	case 0x30201:
		strscpy(ps4_sb_rev, "Baikal B1", sizeof(ps4_sb_rev));
		break;
	case 0x40100:
		strscpy(ps4_sb_rev, "Belize2 A0", sizeof(ps4_sb_rev));
		break;
	}
}

static void __init ps4_set_model(const char *base)
{
	strscpy(ps4_model, "Sony ", sizeof(ps4_model));
	strlcat(ps4_model, base, sizeof(ps4_model));
	strlcat(ps4_model, " ", sizeof(ps4_model));
	strlcat(ps4_model, ps4_southbridge_name(), sizeof(ps4_model));
	if (ps4_sku[0]) {
		strlcat(ps4_model, " ", sizeof(ps4_model));
		strlcat(ps4_model, ps4_sku, sizeof(ps4_model));
	}
	strscpy(ps4_family, base, sizeof(ps4_family));
}

static int __init ps4_sf_wait(void __iomem *reg, u32 mask, u32 value, int loops)
{
	while (loops--) {
		if ((readl(reg) & mask) == value)
			return 0;
		udelay(10);
	}
	return -ETIMEDOUT;
}

static int __init ps4_sf_read(u32 address, u8 *out, unsigned int length)
{
	unsigned int done;

	for (done = 0; done < length; done += 2) {
		unsigned int words = length - done >= 2 ? 2 : 1;
		unsigned int i;
		u8 first, second;

		writel(0x13, ps4_sf_low + PS4_SF_OPCODE);
		for (i = 0; i < 4; i++)
			writel(((address + done) >> (24 - i * 8)) & 0xff,
			       ps4_sf_low + PS4_SF_ADDR - i * 4);
		writel(8 + (4 + words) * 8, ps4_sf_low + PS4_SF_BITS);
		writel(4, ps4_sf_low + PS4_SF_CTRL);

		if (ps4_sf_wait(ps4_sf_low + PS4_SF_CTRL, 4, 0, 1000)) {
			writel(0, ps4_sf_low + PS4_SF_CTRL);
			return -ETIMEDOUT;
		}

		first = readl(ps4_sf_low + PS4_SF_RX) & 0xff;
		if (words == 2) {
			second = readl(ps4_sf_low + PS4_SF_RX + 4) & 0xff;
			out[done] = second;
			out[done + 1] = first;
		} else {
			out[done] = first;
		}
		writel(0, ps4_sf_low + PS4_SF_CTRL);
	}
	return 0;
}

static void __init ps4_dmi_ids(void)
{
	u8 buf[PS4_SF_IDS_SIZE];
	u32 bar4, pins;
	unsigned int n;
	bool claimed = false;

	bar4 = read_pci_config(0, 0x14, 4, PCI_BASE_ADDRESS_4) &
	       PCI_BASE_ADDRESS_MEM_MASK;
	if (!bar4)
		return;
	if (ps4_sf_map(bar4))
		goto unmap;

	writel(1, ps4_sf_claim + PS4_SF_CLAIM - PS4_SF_CLAIM_STATUS);
	if (ps4_sf_wait(ps4_sf_claim, 7, 4, 2000))
		goto unmap;
	claimed = true;

	writel(1, ps4_sf_unlock + PS4_SF_UNLOCK - 0x4000);
	pins = readl(ps4_sf_pins + PS4_SF_PINS - 0xeb000);
	writel(pins & ~0x11u, ps4_sf_pins + PS4_SF_PINS - 0xeb000);
	writel(0, ps4_sf_unlock + PS4_SF_UNLOCK - 0x4000);

	writel(0, ps4_sf_low + PS4_SF_CFG);
	writel(0x30, ps4_sf_low + PS4_SF_TIMING);
	writel(0xff, ps4_sf_low + PS4_SF_IRQ_STATUS);
	writel(0, ps4_sf_low + PS4_SF_IRQ_MASK);
	writel(0, ps4_sf_low + 0x1800);
	writel(0, ps4_sf_low + 0x1804);

	if (ps4_sf_read(PS4_SF_IDS_ADDR, buf, sizeof(buf)))
		goto release;

	for (n = 0; n < 17; n++)
		if (!ps4_char_ok(buf[n]))
			goto release;
	memcpy(ps4_serial, buf, 17);
	ps4_serial[17] = '\0';

	for (n = 17; n < sizeof(buf) && ps4_char_ok(buf[n]); n++)
		;
	n -= 17;
	if (n < 4 || n > 16 || memcmp(buf + 17, "CUH-", 4))
		goto release;
	memcpy(ps4_sku, buf + 17, n);
	ps4_sku[n] = '\0';

	for (n = 0; n < sizeof(ps4_sku) && ps4_sku[n] && ps4_sku[n] != ' '; n++)
		;
	if (n && n < sizeof(ps4_product_ver)) {
		memcpy(ps4_product_ver, ps4_sku, n);
		ps4_product_ver[n] = '\0';
	}

	switch (ps4_sku[4]) {
	case '1':
		ps4_set_model("PlayStation 4");
		break;
	case '2':
		ps4_set_model("PlayStation 4 Slim");
		break;
	case '7':
		ps4_set_model("PlayStation 4 Pro");
		break;
	}

release:
	if (claimed)
		writel(0, ps4_sf_claim + PS4_SF_CLAIM - PS4_SF_CLAIM_STATUS);
unmap:
	ps4_sf_unmap();
}

void __init ps4_dmi_populate(const char *ident[DMI_STRING_MAX])
{
	const char *model;
	int i;

	ps4_dmi_ids();
	ps4_read_sb_rev();
	if (!ps4_model[0])
		ps4_set_model("PlayStation 4");
	model = ps4_model;

	if (ident[DMI_BIOS_DATE] && !ps4_dmi_date_ok(ident[DMI_BIOS_DATE])) {
		pr_info("ps4_dmi: replacing the bad loader bios version and date\n");
		ident[DMI_BIOS_VERSION] = ps4_strings[DMI_BIOS_VERSION];
		ident[DMI_BIOS_DATE] = ps4_strings[DMI_BIOS_DATE];
	}

	pr_info("ps4_dmi: filling missing DMI fields with PS4 defaults\n");

	for (i = 0; i < DMI_STRING_MAX; i++) {
		const char *value = ps4_strings[i];

		if (i == DMI_PRODUCT_NAME || i == DMI_BOARD_NAME)
			value = model;
		else if (i == DMI_PRODUCT_FAMILY)
			value = ps4_family;
		if (value && !ident[i])
			ident[i] = value;
	}

	if (ps4_serial[0]) {
		ident[DMI_PRODUCT_SERIAL] = ps4_serial;
		ident[DMI_BOARD_SERIAL] = ps4_serial;
	}
	if (ps4_sku[0])
		ident[DMI_PRODUCT_SKU] = ps4_sku;

	ident[DMI_PRODUCT_VERSION] = ps4_product_ver[0] ? ps4_product_ver : "1.0";
	ident[DMI_BOARD_VERSION] = ps4_sb_rev[0] ? ps4_sb_rev : "1.0";
	ident[DMI_CHASSIS_VERSION] = "1.0";
}
