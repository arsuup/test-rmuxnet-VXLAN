// SPDX-License-Identifier: GPL-2.0
#include <linux/bits.h>
#include <linux/delay.h>
#include <linux/io.h>
#include <linux/iopoll.h>
#include <linux/module.h>
#include <linux/pci.h>
#include <linux/phy/phy.h>
#include <linux/platform_data/phy-ps4-sata.h>
#include <linux/platform_device.h>

#define BELIZE_PHY_SEL			0x178
#define BELIZE_PHY_DATA			0x17c
#define BELIZE_VND_SEL			0xa0
#define BELIZE_VND_DATA			0xa4

#define AEOLIA_GLUE_SATA		0x18004c
#define AEOLIA_EFUSE			0x85400
#define AEOLIA_REVISION_10100		0x10100
#define AEOLIA_REVISION_10200		0x10200
#define AEOLIA_REVISION_10300		0x10300

#define BAIKAL_GLUE_USB_BASE		0x180000
#define BAIKAL_EFUSE_0			(0xc000 + 72)
#define BAIKAL_EFUSE_1			(0xc000 + 108)
#define BAIKAL_REVISION_30100		0x30100

#define PS4_BOOT_PAGE_PHYS		0x9b000
#define PS4_BOOT_NVS_TRACE_SATA0	0x385
#define PS4_BOOT_NVS_TRACE_SATA1	0x386
#define PS4_BOOT_REVISION		0x6e0
#define PS4_TRACE_DEFAULT		6

struct ps4_sata_phy {
	struct device *dev;
	struct device *cdev;
	const struct ps4_sata_phy_pdata *pdata;
	void __iomem *mmio;
	struct phy *phy;
	struct phy_lookup *lookup;
};

struct baikal_sata_rmw {
	u16 reg;
	u32 keep;
	u32 set;
};

static const struct baikal_sata_rmw baikal_trace_0_2[] = {
	{ 0x204C, 0xFFFFC0FF, 0x1D00 },
	{ 0x2054, 0xFFFF9FFF, 0x4000 },
	{ 0x207C, 0xFFFFFFC0, 0x20 },
	{ 0x205C, 0xCFFFFFFF, 0x20000000 },
	{ 0x2080, 0xFFFFF03F, 0x880 },
	{ 0x2080, 0xFFFC0FFF, 0x3000 },
	{ 0x205C, 0x3FFFFFFF, 0x40000000 },
	{ 0x204C, 0xFFFFFFF0, 0x3 },
	{ 0x206C, 0xFFFFF0FF, 0x100 },
	{ 0x2084, 0xFFFFFF00, 0x32 },
};

static const struct baikal_sata_rmw baikal_trace_3_5[] = {
	{ 0x204C, 0xFFC0FFFF, 0x1E0000 },
	{ 0x204C, 0xC0FFFFFF, 0 },
	{ 0x2054, 0xFFFF9FFF, 0x2000 },
	{ 0x207C, 0xFFFFF03F, 0x840 },
	{ 0x207C, 0xFFFC0FFF, 0x2000 },
	{ 0x205C, 0xCFFFFFFF, 0x10000000 },
	{ 0x2080, 0xFFFFF03F, 0x8C0 },
	{ 0x2080, 0xFFFC0FFF, 0x7000 },
	{ 0x205C, 0x3FFFFFFF, 0x40000000 },
	{ 0x204C, 0xFFFFFFF0, 0x3 },
	{ 0x206C, 0xFFFFF0FF, 0x100 },
	{ 0x2084, 0xFFFFFF00, 0x43 },
};

static const struct baikal_sata_rmw baikal_trace_6_8[] = {
	{ 0x204C, 0xFFC0FFFF, 0x200000 },
	{ 0x204C, 0xC0FFFFFF, 0x1000000 },
	{ 0x2054, 0xFFFF9FFF, 0x2000 },
	{ 0x207C, 0xFFFFF03F, 0x880 },
	{ 0x207C, 0xFFFC0FFF, 0x6000 },
	{ 0x205C, 0xCFFFFFFF, 0x10000000 },
	{ 0x2080, 0xFFFFF03F, 0x900 },
	{ 0x2080, 0xFFFC0FFF, 0xF000 },
	{ 0x205C, 0x3FFFFFFF, 0x40000000 },
	{ 0x204C, 0xFFFFFFF0, 0x5 },
	{ 0x206C, 0xFFFFF0FF, 0x200 },
	{ 0x2084, 0xFFFFFF00, 0x55 },
};

static const struct baikal_sata_rmw baikal_trace_9_12[] = {
	{ 0x204C, 0xFFC0FFFF, 0x240000 },
	{ 0x204C, 0xC0FFFFFF, 0x4000000 },
	{ 0x2054, 0xFFFF9FFF, 0x2000 },
	{ 0x207C, 0xFFFFF03F, 0x880 },
	{ 0x207C, 0xFFFC0FFF, 0x6000 },
	{ 0x205C, 0xCFFFFFFF, 0x10000000 },
	{ 0x2080, 0xFFFFF03F, 0x900 },
	{ 0x2080, 0xFFFC0FFF, 0xF000 },
	{ 0x205C, 0x3FFFFFFF, 0x40000000 },
	{ 0x204C, 0xFFFFFFF0, 0x5 },
	{ 0x206C, 0xFFFFF0FF, 0x200 },
	{ 0x2084, 0xFFFFFF00, 0x55 },
};

static const struct baikal_sata_rmw baikal_trace_13_18[] = {
	{ 0x204C, 0xFFC0FFFF, 0x260000 },
	{ 0x204C, 0xC0FFFFFF, 0x7000000 },
	{ 0x2054, 0xFFFF9FFF, 0x2000 },
	{ 0x207C, 0xFFFFF03F, 0x880 },
	{ 0x207C, 0xFFFC0FFF, 0x6000 },
	{ 0x205C, 0xCFFFFFFF, 0x10000000 },
	{ 0x2080, 0xFFFFF03F, 0x900 },
	{ 0x2080, 0xFFFC0FFF, 0xF000 },
	{ 0x205C, 0x3FFFFFFF, 0x40000000 },
	{ 0x204C, 0xFFFFFFF0, 0x5 },
	{ 0x206C, 0xFFFFF0FF, 0x200 },
	{ 0x2084, 0xFFFFFF00, 0x55 },
};

static const struct {
	u32 max_length;
	const struct baikal_sata_rmw *rmw;
	size_t count;
} baikal_trace_sets[] = {
	{ 2, baikal_trace_0_2, ARRAY_SIZE(baikal_trace_0_2) },
	{ 5, baikal_trace_3_5, ARRAY_SIZE(baikal_trace_3_5) },
	{ 8, baikal_trace_6_8, ARRAY_SIZE(baikal_trace_6_8) },
	{ 12, baikal_trace_9_12, ARRAY_SIZE(baikal_trace_9_12) },
	{ 18, baikal_trace_13_18, ARRAY_SIZE(baikal_trace_13_18) },
};

static void ps4_sata_phy_rmw(struct ps4_sata_phy *p, u32 reg, u32 keep, u32 set)
{
	iowrite32((ioread32(p->mmio + reg) & keep) | set, p->mmio + reg);
}

static void belize_phy_rmw(struct ps4_sata_phy *p, u32 sel, u32 keep, u32 set)
{
	iowrite32(sel, p->mmio + BELIZE_PHY_SEL);
	ps4_sata_phy_rmw(p, BELIZE_PHY_DATA, keep, set);
}

static void belize_phy_write(struct ps4_sata_phy *p, u32 sel, u32 val)
{
	iowrite32(sel, p->mmio + BELIZE_PHY_SEL);
	iowrite32(val, p->mmio + BELIZE_PHY_DATA);
}

static void belize_vnd_rmw(struct ps4_sata_phy *p, u32 sel, u32 keep, u32 set)
{
	iowrite32(sel, p->mmio + BELIZE_VND_SEL);
	ps4_sata_phy_rmw(p, BELIZE_VND_DATA, keep, set);
}

static u32 belize_phy_read(struct ps4_sata_phy *p, u32 sel)
{
	iowrite32(sel, p->mmio + BELIZE_PHY_SEL);
	return ioread32(p->mmio + BELIZE_PHY_DATA);
}

static void belize_vnd_write(struct ps4_sata_phy *p, u32 sel, u32 val)
{
	iowrite32(sel, p->mmio + BELIZE_VND_SEL);
	iowrite32(val, p->mmio + BELIZE_VND_DATA);
}

static bool ps4_sata_phy_sata1(struct ps4_sata_phy *p)
{
	u16 id = p->pdata->consumer->device;

	return id == PCI_DEVICE_ID_SONY_BELIZE_XHCI ||
	       id == PCI_DEVICE_ID_SONY_BAIKAL_XHCI;
}

static bool ps4_sata_phy_boot_info(struct ps4_sata_phy *p, u8 *trace,
				   u32 *revision)
{
	u8 *page = memremap(PS4_BOOT_PAGE_PHYS, PAGE_SIZE, MEMREMAP_WB);

	*trace = 0;
	*revision = 0;
	if (!page) {
		dev_warn(p->cdev, "SATA PHY boot block not mapped\n");
		return false;
	}
	*trace = page[ps4_sata_phy_sata1(p) ? PS4_BOOT_NVS_TRACE_SATA1 :
					       PS4_BOOT_NVS_TRACE_SATA0];
	*revision = *(u32 *)(page + PS4_BOOT_REVISION);
	memunmap(page);
	return true;
}

static u32 belize_trace_length(u8 trace)
{
	u32 length = trace & 0x1f;

	if (!trace || length > 18)
		length = PS4_TRACE_DEFAULT;
	return length;
}

static u32 aeolia_efuse_version(struct ps4_sata_phy *p)
{
	void __iomem *efuse = p->pdata->chipid + AEOLIA_EFUSE;
	u32 v, i;

	if (readl_poll_timeout(efuse + 0x28, v, v & BIT(0), 10, USEC_PER_SEC))
		return 1;
	iowrite32(ioread32(efuse + 0x24) | BIT(1), efuse + 0x24);
	if (readl_poll_timeout(efuse + 0x28, v, !(v & BIT(2)), 10, USEC_PER_SEC))
		return 1;
	for (i = 0; i <= 0x20; i += 4)
		if (i == 0x1c)
			v = ioread32(efuse + i);
		else
			ioread32(efuse + i);
	return v >> 28;
}

static void aeolia_sata_phy_prelude(struct ps4_sata_phy *p)
{
	void __iomem *glue = p->pdata->glue + AEOLIA_GLUE_SATA;

	iowrite32(9, glue);
	belize_vnd_write(p, 0x04, 0x30000000);
	iowrite32(8, glue);
	udelay(1);
	iowrite32(9, glue);
	fsleep(15000);
}

static int aeolia_sata_phy_seq(struct ps4_sata_phy *p)
{
	static const u8 save_sel[] = { 0xa3, 0x95, 0x9b, 0xa1, 0x8f, 0xc9, 0xda, 0xd7 };
	u32 save[ARRAY_SIZE(save_sel)];
	u32 revision, version, align;
	size_t i;
	u8 trace;

	ps4_sata_phy_boot_info(p, &trace, &revision);
	dev_info(p->cdev, "Aeolia SATA PHY init, revision 0x%x\n", revision);

	if (revision == AEOLIA_REVISION_10300) {
		version = aeolia_efuse_version(p);
		dev_info(p->cdev, "Aeolia SATA eFuse version %u\n", version);
		if (version >= 1 && version <= 4)
			belize_vnd_rmw(p, 0x08, 0xffffff33, 0);
	}

	dev_info(p->cdev, "Aeolia SATA PHY ID 0x%x\n", belize_phy_read(p, 0x80));
	belize_phy_rmw(p, 0xa3, 0xfffff3ff, 0x800);
	belize_phy_rmw(p, 0x82, 0xffffffff, 0x1000);

	if (revision == AEOLIA_REVISION_10100 ||
	    revision == AEOLIA_REVISION_10200) {
		belize_phy_write(p, 0x47, 0x1a02);
		belize_phy_write(p, 0x48, 0x62d8);
		belize_phy_write(p, 0x8f, 0xa4a);
		belize_phy_write(p, 0x0e, 0x412281);
		return 0;
	}

	belize_phy_write(p, 0xd0, 0x441);
	belize_phy_rmw(p, 0xe1, 0xffffff0f, 0x60);
	belize_phy_write(p, 0x48, 0x62d8);
	belize_phy_write(p, 0x0e, 0x2281);
	belize_phy_write(p, 0x8d, 0xc99c);
	belize_phy_write(p, 0x8f, 0xaa5a);
	if (revision != AEOLIA_REVISION_10300)
		return 0;

	belize_vnd_write(p, 0x00, 0x30840000);
	fsleep(15000);
	belize_phy_write(p, 0xa6, 0x8111);
	for (i = 0; i < ARRAY_SIZE(save_sel); i++)
		save[i] = belize_phy_read(p, save_sel[i]);

	belize_phy_write(p, 0xa3, 0x2470);
	belize_phy_write(p, 0x95, 0xe0);
	belize_phy_write(p, 0x9b, 0xc0);
	belize_phy_write(p, 0xa1, 0x2030);
	belize_phy_write(p, 0x95, 0x80e0);
	belize_phy_write(p, 0x95, 0xc0e0);
	belize_phy_write(p, 0x95, 0x80e0);
	belize_phy_write(p, 0xa1, 0x6030);
	belize_phy_rmw(p, 0x8f, 0xfffffffe, 0);
	belize_phy_write(p, 0xda, 0x6028);
	belize_phy_rmw(p, 0xc7, 0xffffffff, 0x8000);
	belize_phy_rmw(p, 0xc6, 0xffffffff, 0x20);
	belize_phy_write(p, 0xd7, 0);
	udelay(100);
	belize_phy_write(p, 0xd7, 0x400);
	fsleep(1000);
	align = (belize_phy_read(p, 0xe8) >> 9) & 0x7f;
	belize_phy_rmw(p, 0xc6, 0xffffffdf, 0);

	for (i = 0; i < ARRAY_SIZE(save_sel); i++)
		belize_phy_write(p, save_sel[i], save[i]);
	belize_phy_write(p, 0xa6, 0x111);
	belize_phy_write(p, 0xda, 0x8028 | (align << 8));

	dev_info(p->cdev, "PHY calibration result[align90]: 0x%x\n", align);
	return 0;
}

static int aeolia_sata_phy_init(struct ps4_sata_phy *p)
{
	aeolia_sata_phy_prelude(p);
	return aeolia_sata_phy_seq(p);
}

static int belize_sata_phy_init(struct ps4_sata_phy *p)
{
	bool sata0 = !ps4_sata_phy_sata1(p);
	u32 revision, trace;
	bool gen3;
	u8 byte;
	u32 v;

	dev_info(p->cdev, "Belize SATA PHY init\n");

	ps4_sata_phy_boot_info(p, &byte, &revision);
	trace = belize_trace_length(byte);

	fsleep(1000000);

	belize_phy_rmw(p, 0x81, 0xffffff00, 0x1);

	iowrite32(0xa5, p->mmio + BELIZE_PHY_SEL);
	v = ioread32(p->mmio + BELIZE_PHY_DATA);
	if (sata0) {
		gen3 = false;
		iowrite32(v & 0xfffff3ff, p->mmio + BELIZE_PHY_DATA);
	} else {
		gen3 = (ioread32(p->mmio + 0x0) & 0xf00000) == 0x300000;
		if (gen3)
			dev_info(p->cdev, "PHY SET GEN3\n");
		iowrite32((v & 0xfffff3ff) | (gen3 ? 0x800 : 0x400),
			  p->mmio + BELIZE_PHY_DATA);
	}

	dev_info(p->cdev, "Belize SATA PHY Trace length : %u\n", trace);

	belize_phy_rmw(p, 0xa3, 0xfffff3ff, 0x800);
	belize_phy_rmw(p, 0xd0, 0xfffff800, 0x441);
	belize_phy_rmw(p, 0xe1, 0xffffff8f, 0x60);
	belize_phy_rmw(p, 0xd0, 0xffff3fff, 0x8000);
	belize_phy_rmw(p, 0xf1, 0xfffff3ff, 0x400);
	belize_phy_write(p, 0x48, 0x62d8);

	belize_phy_rmw(p, 0x0e, 0xffffdfff, 0);
	belize_phy_rmw(p, 0x8d, 0xffffffff, 0x1);
	belize_phy_rmw(p, 0x8f, 0xffffffff, 0x1);
	belize_phy_rmw(p, 0x91, 0xffffffff, 0x1);

	if (trace >= 0xe)
		belize_phy_rmw(p, 0x8d, 0xffffffc1, 0x28);
	else if (trace < 0xb)
		belize_phy_rmw(p, 0x8d, 0xffffffc1, 0x8);
	else
		belize_phy_rmw(p, 0x8d, 0xffffffc1, 0x10);
	belize_phy_rmw(p, 0x8f, 0xffffffc1, 0x12);
	belize_phy_rmw(p, 0x91, 0xffffffc1, trace < 5 ? 0x24 : 0x2a);

	belize_phy_write(p, 0xff, 0x1);
	belize_phy_rmw(p, 0x97, 0xffffff80, gen3 ? 0xd3 : 0xee);
	belize_phy_rmw(p, 0x95, 0xffffff00, 0xee);
	belize_phy_write(p, 0xff, 0x0);

	belize_phy_rmw(p, 0x8d, 0xfffff87f, trace < 0xe ? 0x900 : 0xe00);
	belize_phy_rmw(p, 0x8f, 0xfffff07f, 0x900);
	belize_phy_rmw(p, 0x91, 0xfffff87f, gen3 ? 0xd00 : 0xe80);

	belize_phy_rmw(p, 0xc8, 0xffffefff, 0);
	belize_phy_rmw(p, 0x0a, 0xffffefff, 0);
	belize_phy_rmw(p, 0x82, 0xffffffff, 0x1000);
	belize_phy_rmw(p, 0xc9, 0xffffffff, 0x1000);
	belize_phy_rmw(p, 0x84, 0xffffffc0, 0xc);
	belize_phy_rmw(p, 0x8d, 0xffff0fff, trace < 0xe ? 0x8000 : 0);
	belize_phy_rmw(p, 0x8f, 0xffff0fff, 0x8000);

	belize_vnd_rmw(p, 0x0, 0xffffffff, 0x40);
	belize_vnd_rmw(p, 0x4, 0x88ffffff, sata0 ? 0x30000000 : 0x73000000);
	ioread32(p->mmio + BELIZE_VND_DATA);

	fsleep(1000000);

	iowrite32(0xf9, p->mmio + BELIZE_PHY_SEL);
	v = ioread32(p->mmio + BELIZE_PHY_DATA);
	if (gen3)
		dev_info(p->cdev, "Align 90=0x%02x\n", v & 0x7f);

	return 0;
}

static u32 baikal_trace_length(u8 trace)
{
	u32 length = trace & 0x1f;

	if (trace > 0x5f)
		length += (trace >> 5) - 2;
	if (!trace || length > 18)
		length = PS4_TRACE_DEFAULT;
	return length;
}

static void baikal_write_trace_set(struct ps4_sata_phy *p, u32 length)
{
	size_t i, j;

	for (i = 0; i < ARRAY_SIZE(baikal_trace_sets); i++) {
		if (length > baikal_trace_sets[i].max_length)
			continue;
		for (j = 0; j < baikal_trace_sets[i].count; j++)
			ps4_sata_phy_rmw(p, baikal_trace_sets[i].rmw[j].reg,
					 baikal_trace_sets[i].rmw[j].keep,
					 baikal_trace_sets[i].rmw[j].set);
		return;
	}
}

static int baikal_sata_phy_init(struct ps4_sata_phy *p)
{
	const struct ps4_sata_phy_pdata *pd = p->pdata;
	u32 tune0 = 40, tune1 = 16, tune2 = 16;
	u32 pulse, hold, efuse0, efuse1;
	u32 status, revision, length;
	bool shared;
	u8 trace;

	dev_info(p->cdev, "Baikal SATA PHY init\n");

	shared = pd->consumer->device == PCI_DEVICE_ID_SONY_BAIKAL_XHCI;
	pulse = BAIKAL_GLUE_USB_BASE + (shared ? 112 : 108);
	hold = BAIKAL_GLUE_USB_BASE + (shared ? 48 : 44);

	iowrite32(1, pd->glue + pulse);
	iowrite32(1, pd->glue + hold);
	iowrite32(0, pd->glue + pulse);

	efuse0 = ioread32(pd->chipid + BAIKAL_EFUSE_0);
	efuse1 = ioread32(pd->chipid + BAIKAL_EFUSE_1);

	if (shared) {
		if (efuse1 & BIT(26)) {
			tune0 = (efuse0 >> 16) & 0x3f;
			tune1 = (efuse0 >> 22) & 0x1f;
			tune2 = efuse0 >> 27;
		}
	} else if (efuse1 & BIT(18)) {
		tune0 = efuse0 & 0x3f;
		tune1 = (efuse0 >> 6) & 0x1f;
		tune2 = (efuse0 >> 11) & 0x1f;
	}

	dev_info(p->cdev, "Baikal SATA EFUSE VALUE: 0x%02x:0x%02x:0x%02x\n",
		 tune0, tune1, tune2);

	ps4_sata_phy_boot_info(p, &trace, &revision);
	length = baikal_trace_length(trace);
	dev_info(p->cdev,
		 "Baikal SATA PHY trace byte 0x%02x, length %u, revision 0x%x\n",
		 trace, length, revision);

	ps4_sata_phy_rmw(p, 0x20A0, 0xFBFF03FF, (tune0 << 10) | 0x4000000);
	ps4_sata_phy_rmw(p, 0x2014, 0xFFFFFFFF, 0x100000);
	ps4_sata_phy_rmw(p, 0x2054, 0xFFFFF07F, tune1 << 7);
	ps4_sata_phy_rmw(p, 0x201C, 0xFFFFFFFF, 0x4);
	ps4_sata_phy_rmw(p, 0x2078, 0xFFFFFE0F, tune2 << 4);

	baikal_write_trace_set(p, length);

	ps4_sata_phy_rmw(p, 0x2040, 0xFFFFFFE0, 0x12);
	ps4_sata_phy_rmw(p, 0x2040, 0xFFFFC0FF, 0x3100);
	ps4_sata_phy_rmw(p, 0x2040, 0xFFE0FFFF, 0xE0000);
	ps4_sata_phy_rmw(p, 0x2040, 0xFFFFFF1F, 0x80);
	if (revision == BAIKAL_REVISION_30100) {
		ps4_sata_phy_rmw(p, 0x2028, 0xFDFFFFFF, 0);
		ps4_sata_phy_rmw(p, 0x2044, 0xFFFFFF80, 0x1C);
	}
	ps4_sata_phy_rmw(p, 0x201C, 0xFF0FFFFF, 0x200000);
	ps4_sata_phy_rmw(p, 0x20DC, 0xFFFFE0FF, 0x400);
	ps4_sata_phy_rmw(p, 0x2024, 0xFFFFFFFF, 0x30);

	iowrite32(0, pd->glue + hold);
	readl_poll_timeout_atomic(p->mmio + 0xDC, status, status & 0x1, 10, 1000);

	ps4_sata_phy_rmw(p, 0x0, 0xE7FFFFFF, 0);
	iowrite32(0x1, p->mmio + 0x0C);
	ps4_sata_phy_rmw(p, 0x0B8, 0xFFFDFFFF, 0);
	ps4_sata_phy_rmw(p, 0x118, 0xFFE3FFFF, 0x40000);

	return 0;
}

static int ps4_sata_phy_init(struct phy *phy)
{
	struct ps4_sata_phy *p = phy_get_drvdata(phy);

	switch (p->pdata->type) {
	case PS4_SATA_PHY_AEOLIA:
		return aeolia_sata_phy_init(p);
	case PS4_SATA_PHY_BELIZE:
		return belize_sata_phy_init(p);
	case PS4_SATA_PHY_BAIKAL:
		return baikal_sata_phy_init(p);
	}
	return -EINVAL;
}

static int ps4_sata_phy_reset(struct phy *phy)
{
	struct ps4_sata_phy *p = phy_get_drvdata(phy);

	switch (p->pdata->type) {
	case PS4_SATA_PHY_AEOLIA:
		return aeolia_sata_phy_seq(p);
	case PS4_SATA_PHY_BELIZE:
		return belize_sata_phy_init(p);
	case PS4_SATA_PHY_BAIKAL:
		return 0;
	}
	return -EINVAL;
}

static const struct phy_ops ps4_sata_phy_ops = {
	.init	= ps4_sata_phy_init,
	.reset	= ps4_sata_phy_reset,
	.owner	= THIS_MODULE,
};

static void ps4_sata_phy_remove_lookup(void *data)
{
	struct ps4_sata_phy *p = data;

	phy_remove_lookup(p->phy, "sata", pci_name(p->pdata->consumer));
}

static int ps4_sata_phy_probe(struct platform_device *pdev)
{
	const struct ps4_sata_phy_pdata *pd = dev_get_platdata(&pdev->dev);
	struct device *dev = &pdev->dev;
	struct ps4_sata_phy *p;
	int ret;

	if (!pd || !pd->consumer)
		return -EINVAL;
	if (pd->type != PS4_SATA_PHY_BELIZE && (!pd->glue || !pd->chipid))
		return -EINVAL;

	p = devm_kzalloc(dev, sizeof(*p), GFP_KERNEL);
	if (!p)
		return -ENOMEM;

	p->dev = dev;
	p->cdev = &pd->consumer->dev;
	p->pdata = pd;
	p->mmio = devm_ioremap(dev, pci_resource_start(pd->consumer, pd->bar),
			       pci_resource_len(pd->consumer, pd->bar));
	if (!p->mmio)
		return -ENOMEM;

	p->phy = devm_phy_create(dev, NULL, &ps4_sata_phy_ops);
	if (IS_ERR(p->phy))
		return PTR_ERR(p->phy);
	phy_set_drvdata(p->phy, p);

	ret = phy_create_lookup(p->phy, "sata", pci_name(pd->consumer));
	if (ret)
		return ret;

	return devm_add_action_or_reset(dev, ps4_sata_phy_remove_lookup, p);
}

static struct platform_driver ps4_sata_phy_driver = {
	.probe	= ps4_sata_phy_probe,
	.driver	= {
		.name	= "ps4-sata-phy",
	},
};
module_platform_driver(ps4_sata_phy_driver);

MODULE_DESCRIPTION("PS4 southbridge SATA PHY driver");
MODULE_LICENSE("GPL");
MODULE_ALIAS("platform:ps4-sata-phy");
