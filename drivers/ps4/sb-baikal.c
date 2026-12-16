#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/pci.h>
#include <linux/init.h>
#include <linux/irq.h>
#include <linux/irqchip.h>
#include <linux/irqdomain.h>
#include <linux/io.h>
#include <linux/delay.h>
#include <linux/iopoll.h>
#include <linux/msi.h>
#include <asm/irqdomain.h>
#include <asm/irq_remapping.h>

#include <asm/msi.h>
#include <asm/ps4.h>

#include "ps4sb.h"

#define AEOLIA_REG_CHIPID_0		0x1104
#define AEOLIA_REG_CHIPID_1		0x1108
#define AEOLIA_REG_CHIPREV		0x110c

static const int subfuncs_per_func[BAIKAL_NUM_FUNCS] = {
	2, 1, 1, 1, 31, 2, 3, 3
};

static void baikal_msi_domain_set_desc(msi_alloc_info_t *arg, struct msi_desc *desc);

static u32 glue_read32(struct ps4sb_dev *sc, u32 offset) {
	return ioread32(sc->bar2 + offset);
}

static void glue_write32(struct ps4sb_dev *sc, u32 offset, u32 value) {
	iowrite32(value, sc->bar2 + offset);
}

static void baikal_msi_write_msg(struct irq_data *data, struct msi_msg *msg)
{
	struct ps4sb_dev *sc = data->chip_data;
	struct msi_desc *desc;

	if (!msg->address_lo) {
		return;
	}

	dev_dbg(&sc->pdev->dev, "baikal_msi_write_msg(%08x, %08x) mask=0x%x irq=%d hwirq=0x%lx %p\n",
	       msg->address_lo, msg->data, data->mask, data->irq, data->hwirq, sc);

	desc = irq_data_get_msi_desc(data);
	if (desc && desc->irq == data->irq)
		__pci_write_msi_msg(desc, msg);
}

void pci_msi_update_mask(struct msi_desc *desc, u32 clear, u32 set);

static bool baikal_msi_is_xhci_shared(struct irq_data *data)
{
	struct msi_desc *desc = irq_data_get_msi_desc(data);
	struct pci_dev *pdev = msi_desc_to_pci_dev(desc);

	return PCI_FUNC(pdev->devfn) == BAIKAL_FUNC_ID_XHCI &&
	       !desc->pci.msi_attrib.is_msix && desc->nvec_used == 1;
}

static void baikal_msi_unmask(struct irq_data *data)
{
	if (baikal_msi_is_xhci_shared(data))
		pci_msi_update_mask(irq_data_get_msi_desc(data), 0x7, 0);
	else
		pci_msi_unmask_irq(data);
}

static void baikal_msi_mask(struct irq_data *data)
{
	if (baikal_msi_is_xhci_shared(data))
		pci_msi_update_mask(irq_data_get_msi_desc(data), 0, 0x7);
	else
		pci_msi_mask_irq(data);
}

static struct irq_chip baikal_msi_controller = {
	.name = "Baikal-MSI",
	.irq_unmask = baikal_msi_unmask,
	.irq_mask = baikal_msi_mask,
	.irq_ack = irq_chip_ack_parent,
	.irq_set_affinity = msi_domain_set_affinity,
	.irq_retrigger = irq_chip_retrigger_hierarchy,
	.irq_compose_msi_msg = irq_msi_compose_msg,
	.irq_write_msi_msg = baikal_msi_write_msg,
	.flags = IRQCHIP_SKIP_SET_WAKE,
};

static irq_hw_number_t baikal_msi_get_hwirq(struct msi_domain_info *info,
					   msi_alloc_info_t *arg)
{
	return arg->hwirq;
}

static void baikal_handle_edge_irq(struct irq_desc *desc)
{
	u32 func = (desc->irq_data.hwirq >> 5) & 7;
	u32 initial_hwirq = desc->irq_data.hwirq & ~0x1fLL;
	unsigned int vector_to_write;
	unsigned int mask;
	char shift;

	if (func == 4)
	{
		vector_to_write = 2;
		mask = -1;
		shift = 0;
	}
	else if (func == 7)
	{
		vector_to_write = 3;
		mask = 7;
		shift = 0x10;
	}
	else if (func == 5)
	{
		mask = 3;
		vector_to_write = 3;
		shift = 0;
	} else {
		handle_edge_irq(desc);
		return;
	}

	raw_spin_lock(&desc->lock);
	struct ps4sb_dev *sc = desc->irq_data.chip_data;
	glue_write32(sc, BAIKAL_ACK_WRITE, vector_to_write);
	u32 vector_read = glue_read32(sc, BAIKAL_ACK_READ);
	raw_spin_unlock(&desc->lock);

	unsigned int subfunc_mask = mask & ~(vector_read >> shift);
	bool run_self = !subfunc_mask;
	unsigned int i;

	for (i = 0; i < 32; i++) {
		unsigned int virq;
		struct irq_desc *new_desc;

		if (!(subfunc_mask & BIT(i)))
			continue;

		virq = irq_find_mapping(desc->irq_data.domain, initial_hwirq + i);
		new_desc = virq ? irq_to_desc(virq) : NULL;
		if (!new_desc || new_desc == desc) {
			run_self = true;
			continue;
		}
		handle_edge_irq(new_desc);
	}

	if (run_self)
		handle_edge_irq(desc);
}

static int baikal_msi_init(struct irq_domain *domain,
			 struct msi_domain_info *info, unsigned int virq,
			 irq_hw_number_t hwirq, msi_alloc_info_t *arg)
{
	struct ps4sb_dev *sc = info->chip_data;

	irq_domain_set_info(domain, virq, hwirq, info->chip, info->chip_data,
			baikal_handle_edge_irq, NULL, "edge");

	if (sc) {
		int i;
		for (i = 0; i < 100; i++) {
			if (sc->irq_map[i] == -1) {
				sc->irq_map[i] = virq;
				break;
			}
		}
	}

	return 0;
}

static void baikal_msi_free(struct irq_domain *domain,
			  struct msi_domain_info *info, unsigned int virq)
{
	pr_devel("baikal_msi_free(%d)\n", virq);
}

static int baikal_msi_prepare(struct irq_domain *domain, struct device *dev,
			     int nvec, msi_alloc_info_t *arg)
{
	arg->type = X86_IRQ_ALLOC_TYPE_PCI_MSI;
	return 0;
}

static struct msi_domain_ops baikal_msi_domain_ops = {
	.get_hwirq	= baikal_msi_get_hwirq,
	.msi_init	= baikal_msi_init,
	.msi_free	= baikal_msi_free,
	.set_desc	= baikal_msi_domain_set_desc,
	.msi_prepare = baikal_msi_prepare,
};

static struct msi_domain_info baikal_msi_domain_info = {
	.flags		= MSI_FLAG_USE_DEF_DOM_OPS | MSI_FLAG_USE_DEF_CHIP_OPS | MSI_FLAG_ACTIVATE_EARLY | MSI_FLAG_MULTI_PCI_MSI,
	.ops		= &baikal_msi_domain_ops,
	.chip		= &baikal_msi_controller,
	.bus_token	= DOMAIN_BUS_PCI_DEVICE_MSI,
	.handler	= baikal_handle_edge_irq,
};

static void baikal_msi_domain_set_desc(msi_alloc_info_t *arg,
				    struct msi_desc *desc)
{
	struct pci_dev *dev = msi_desc_to_pci_dev(desc);
	arg->type = X86_IRQ_ALLOC_TYPE_PCI_MSI;
	arg->desc = desc;
	arg->hwirq = (PCI_SLOT(dev->devfn) << 8) | (PCI_FUNC(dev->devfn) << 5);

	#ifndef QEMU_HACK_NO_IOMMU
		if (!(baikal_msi_domain_info.flags & MSI_FLAG_MULTI_PCI_MSI)) {
			arg->hwirq |= 0x1F;
		}
	#endif
}

static struct irq_domain *baikal_create_irq_domain(struct ps4sb_dev *sc,
						  struct pci_dev *pdev)
{
	struct irq_domain *parent;
	struct irq_domain *d;

	dev_info(&pdev->dev, "baikal_create_irq_domain\n");
	if (x86_vector_domain == NULL) {
		dev_err(&pdev->dev, "baikal: x86_vector_domain is NULL\n");
		return NULL;
	}

	baikal_msi_domain_info.chip_data = (void *)sc;
	baikal_msi_controller.name = "Baikal-MSI";

	parent = x86_vector_domain;

	d = msi_create_irq_domain(NULL, &baikal_msi_domain_info, parent);
	if (d)
		dev_set_msi_domain(&pdev->dev, d);
	else
		dev_err(&pdev->dev, "baikal: failed to create irq domain\n");

	return d;
}

int baikal_is_compatible_device(struct pci_dev *dev)
{
	if (!dev || dev->vendor != PCI_VENDOR_ID_SONY) {
		return 0;
	}
	return (dev->device == PCI_DEVICE_ID_SONY_BAIKAL_PCIE);
}

int baikal_assign_irqs(struct pci_dev *dev, int nvec)
{
	int ret;
	unsigned int sc_devfn;
	struct pci_dev *sc_dev;
	struct ps4sb_dev *sc;

	sc_devfn = (dev->devfn & ~7) | BAIKAL_FUNC_ID_PCIE;
	sc_dev = pci_get_slot(dev->bus, sc_devfn);

	if (!baikal_is_compatible_device(sc_dev)) {
		dev_err(&dev->dev, "baikal: this is not a Baikal device\n");
		ret = -ENODEV;
		goto fail;
	}
	sc = pci_get_drvdata(sc_dev);
	if (!sc) {
		dev_err(&dev->dev, "baikal: not ready yet, cannot assign IRQs\n");
		ret = -ENODEV;
		goto fail;
	}

	dev_dbg(&dev->dev, "baikal_assign_irqs(%d)\n", nvec);

	if (PCI_FUNC(dev->devfn) != BAIKAL_FUNC_ID_PCIE)
		nvec = 1;
	if (dev->msi_enabled)
		ret = nvec;
	else
		ret = pci_alloc_irq_vectors(dev, 1, nvec, PCI_IRQ_MSI);

fail:
	dev_dbg(&dev->dev, "baikal_assign_irqs returning %d\n", ret);
	if (sc_dev)
		pci_dev_put(sc_dev);
	return ret;
}
EXPORT_SYMBOL(baikal_assign_irqs);

#define BAIKAL_USB_GLUE_BASE	0x180000
#define BAIKAL_USB_EFUSE_BASE	0xc000

static u32 baikal_usb_efuse(struct ps4sb_dev *sc, u32 offset)
{
	return ioread32(sc->bar4 + BAIKAL_USB_EFUSE_BASE + offset);
}

static void baikal_usb_rmw(void __iomem *base, u32 offset, u32 mask, u32 set)
{
	u32 value = readl(base + offset);

	writel((value & mask) | set, base + offset);
}

static void baikal_usb_gconfig(void __iomem *xbar, int inst)
{
	if (inst) {
		writel(0x00001408, xbar + 0xc200);
		writel(readl(xbar + 0xc12c) | 0x00004600, xbar + 0xc12c);
		writel(0x0000000e, xbar + 0xc100);
		baikal_usb_rmw(xbar, 0xc104, 0xfffff0ff, 0x00000700);
		writel(readl(xbar + 0xc12c) | 0x00004600, xbar + 0xc12c);
		baikal_usb_rmw(xbar, 0xc108, 0xf000ffff, 0x04100000);
		baikal_usb_rmw(xbar, 0xc10c, 0xf007ffff, 0x04800000);
	} else {
		baikal_usb_rmw(xbar, 0xc200, 0xffffc2ff, 0x00001500);
		baikal_usb_rmw(xbar, 0xc204, 0xffffc2ff, 0x00001500);
		baikal_usb_rmw(xbar, 0xc12c, 0xffffb800, 0x00004010);
		writel(0x0000000e, xbar + 0xc100);
		baikal_usb_rmw(xbar, 0xc104, 0xfffff0ff, 0x00000700);
		baikal_usb_rmw(xbar, 0xc108, 0xf000ffff, 0x04100000);
		baikal_usb_rmw(xbar, 0xc10c, 0xf007ffff, 0x04800000);
	}
}

static int baikal_usb_slew(void __iomem *phy)
{
	u32 count = 0, value;
	int i;

	writel(readl(phy + 0x814) | 0x00008000, phy + 0x814);
	udelay(1);
	writel(readl(phy + 0x110) | 0x00000100, phy + 0x110);
	writel((readl(phy + 0x100) & 0xff000000) | 0x00000400, phy + 0x100);
	writel(readl(phy + 0x100) | 0x01000000, phy + 0x100);

	for (i = 0; i < 1000; i++) {
		count = readl(phy + 0x10c);
		if (count)
			break;
		udelay(1);
	}

	writel(readl(phy + 0x100) & 0xfeffffff, phy + 0x100);
	writel(readl(phy + 0x110) & 0xfffffeff, phy + 0x110);

	if (!count)
		return -ETIMEDOUT;

	value = (0xb9000 / count) / 1000;
	writel((readl(phy + 0x814) & 0xffff8fff) | (value << 12), phy + 0x814);
	writel(readl(phy + 0x814) & 0xffff7fff, phy + 0x814);
	return 0;
}

static void baikal_usb_port_enable(void __iomem *phy)
{
	writel(readl(phy + 0x800) | 0x00000001, phy + 0x800);
	writel(readl(phy + 0x808) & ~BIT(17), phy + 0x808);
	writel(readl(phy + 0x880) | 0x00000001, phy + 0x880);
}

static void baikal_usb_phy_port(struct ps4sb_dev *sc, void __iomem *xbar,
				int inst, int port)
{
	void __iomem *phy = xbar + ((!inst && port) ? 0x124000 : 0x120000);
	u32 fuse = baikal_usb_efuse(sc, 0x6c);
	u32 a, b, c, d;

	if ((fuse & BIT(17)) && (fuse & BIT(25)) &&
	    (fuse & BIT(20)) && (fuse & BIT(28))) {
		if (inst) {
			a = (baikal_usb_efuse(sc, 0x44) >> 26) & 0x1f;
			b = (baikal_usb_efuse(sc, 0x50) >> 16) & 0x3f;
			c = (baikal_usb_efuse(sc, 0x50) >> 22) & 0x1f;
			d = (baikal_usb_efuse(sc, 0x50) >> 27) & 0x1f;
		} else if (port) {
			a = (baikal_usb_efuse(sc, 0x44) >> 21) & 0x1f;
			b = (baikal_usb_efuse(sc, 0x54) >> 16) & 0x3f;
			c = (baikal_usb_efuse(sc, 0x54) >> 22) & 0x1f;
			d = (baikal_usb_efuse(sc, 0x54) >> 27) & 0x1f;
		} else {
			a = (baikal_usb_efuse(sc, 0x44) >> 16) & 0x1f;
			b = baikal_usb_efuse(sc, 0x54) & 0x3f;
			c = (baikal_usb_efuse(sc, 0x54) >> 6) & 0x1f;
			d = (baikal_usb_efuse(sc, 0x54) >> 11) & 0x1f;
		}
	} else {
		a = 0x13;
		b = 0x28;
		c = 0x10;
		d = 0x10;
	}

	readl(phy + 0x800);
	writel(0x0000480a, phy + 0x800);
	readl(phy + 0x814);
	writel(0x10a01000, phy + 0x814);
	baikal_usb_rmw(phy, 0x818, 0xff7fffff, 0);
	writel(readl(phy + 0x800) | 0x00000020, phy + 0x800);
	baikal_usb_rmw(phy, 0x868, 0xfffbffff, 0);
	baikal_usb_rmw(phy, 0x804, 0xff07ffff, a << 19);
	baikal_usb_rmw(phy, 0xb00, 0xffff03ff, b << 10);
	writel(readl(phy + 0x910) | 0x80000000, phy + 0x910);
	baikal_usb_rmw(phy, 0x910, 0xe0ffffff, c << 24);
	writel(readl(phy + 0x914) | 0x80000000, phy + 0x914);
	baikal_usb_rmw(phy, 0x914, 0xe0ffffff, d << 24);
	baikal_usb_rmw(phy, 0xa04, 0xff000000, inst ? 0x4e6a72 : 0x506c74);
	baikal_usb_rmw(phy, 0xa08, 0xf0fedfff, 0x0b012000);
	baikal_usb_rmw(phy, 0xb14, 0xffff0000, 0x00000190);
	baikal_usb_rmw(phy, 0xc38, 0xffff0000, 0x00000047);
	baikal_usb_rmw(phy, 0xc40, 0x0000ffff, 0x00440000);
	baikal_usb_rmw(phy, 0xa28, 0xfffc01ff, 0x00002000);
	baikal_usb_rmw(phy, 0xa2c, 0xfffffe00, 0x00000010);
	baikal_usb_rmw(phy, 0x818, 0xffffff0f, 0x000000a0);
	baikal_usb_rmw(phy, 0x818, 0xfffffff0, inst ? 7 : (port ? 5 : 4));
	baikal_usb_rmw(phy, 0x90c, 0xffc0ffff, 0x001e0000);
}

int ps4sb_baikal_usb_phy_init(struct pci_dev *dev, void __iomem *xbar, int inst)
{
	struct ps4sb_dev *sc;
	struct pci_dev *glue;
	u32 g = inst ? 0x68 : 0x64;
	u32 h = inst ? 0x28 : 0x24;
	int port, ret = 0;

	glue = pci_get_slot(dev->bus, (dev->devfn & ~7) | BAIKAL_FUNC_ID_PCIE);
	if (!glue)
		return -ENODEV;
	sc = pci_get_drvdata(glue);
	if (!sc) {
		pci_dev_put(glue);
		return -EPROBE_DEFER;
	}

	glue_write32(sc, BAIKAL_USB_GLUE_BASE + g,
		     glue_read32(sc, BAIKAL_USB_GLUE_BASE + g) | 1);
	glue_write32(sc, BAIKAL_USB_GLUE_BASE + h,
		     glue_read32(sc, BAIKAL_USB_GLUE_BASE + h) | 1);
	glue_write32(sc, BAIKAL_USB_GLUE_BASE + g,
		     glue_read32(sc, BAIKAL_USB_GLUE_BASE + g) & ~1);

	for (port = 0; port <= (inst ? 0 : 1); port++)
		baikal_usb_phy_port(sc, xbar, inst, port);

	glue_write32(sc, BAIKAL_USB_GLUE_BASE + h,
		     glue_read32(sc, BAIKAL_USB_GLUE_BASE + h) & ~1);
	usleep_range(2000, 2500);

	ret = baikal_usb_slew(xbar + (inst ? 0x120000 : 0x124000));
	if (!ret && !inst)
		ret = baikal_usb_slew(xbar + 0x124000);
	if (ret)
		goto out;

	if (!inst) {
		baikal_usb_port_enable(xbar + 0x120000);
		baikal_usb_port_enable(xbar + 0x124000);
	}

	writel(readl(xbar + 0x100008) & ~1, xbar + 0x100008);
	baikal_usb_gconfig(xbar, inst);
	if (inst)
		writel(readl(xbar + 0x100004) & ~BIT(2), xbar + 0x100004);

out:
	pci_dev_put(glue);
	return ret;
}
EXPORT_SYMBOL_GPL(ps4sb_baikal_usb_phy_init);

void ps4sb_baikal_usb_post_reset(void __iomem *xbar, int inst)
{
	if (inst) {
		writel(readl(xbar + 0x100004) & ~BIT(1), xbar + 0x100004);
		usleep_range(10000, 11000);
		writel(readl(xbar + 0x100004) | BIT(2), xbar + 0x100004);
	} else {
		writel(readl(xbar + 0x100004) & ~BIT(1), xbar + 0x100004);
		writel(readl(xbar + 0x100004) & ~BIT(17), xbar + 0x100004);
		usleep_range(20000, 21000);
	}

	baikal_usb_gconfig(xbar, inst);
}
EXPORT_SYMBOL_GPL(ps4sb_baikal_usb_post_reset);

void baikal_free_irqs(unsigned int virq, unsigned int nr_irqs)
{
	struct msi_desc *desc = irq_get_msi_desc(virq);
	struct pci_dev *pdev = desc ? msi_desc_to_pci_dev(desc) : NULL;

	if (pdev) {
		pci_free_irq_vectors(pdev);
		return;
	}

	irq_domain_free_irqs(virq, nr_irqs);
}
EXPORT_SYMBOL(baikal_free_irqs);

static void baikal_glue_remove(struct ps4sb_dev *sc);

static struct pci_dev * get_baikal_device(struct ps4sb_dev *sc, u32 baikal_func) {
	unsigned int devfn;
	struct pci_dev *sc_dev;

	sc_dev = sc->pdev;
	devfn = (sc_dev->devfn & ~7) | baikal_func;
	return pci_get_slot(sc_dev->bus, devfn);
}

static void baikal_create_irq_domains(struct ps4sb_dev *sc) {
	int func;
	for (func = 0; func < BAIKAL_NUM_FUNCS; ++func) {
		struct pci_dev * baikal_pdev = get_baikal_device(sc, func);
		if (baikal_pdev) {
			struct irq_domain * domain = baikal_create_irq_domain(sc, baikal_pdev);
			if (func == BAIKAL_FUNC_ID_PCIE) sc->irqdomain = domain;
			pci_dev_put(baikal_pdev);
		} else
			sc_err("cannot find baikal func %d device", func);
	}
}

static int baikal_glue_init(struct ps4sb_dev *sc)
{
	sc_info("baikal glue probe\n");

	if (!request_mem_region(pci_resource_start(sc->pdev, 2), pci_resource_len(sc->pdev, 2),
				"baikal.glue")) {
		sc_err("Failed to request pcie region\n");
		return -EBUSY;

	}

	if (!request_mem_region(pci_resource_start(sc->pdev, 4), pci_resource_len(sc->pdev, 4),
				"baikal.chipid")) {
		sc_err("Failed to request chipid region\n");

		release_mem_region(pci_resource_start(sc->pdev, 2), pci_resource_len(sc->pdev, 2));

		return -EBUSY;
	}

	sc_info("Baikal chip revision: %08x:%08x:%08x\n",
		ioread32(sc->bar4 + BAIKAL_REG_CHIPID_0),
		ioread32(sc->bar4 + BAIKAL_REG_CHIPID_1),
		ioread32(sc->bar4 + BAIKAL_REG_CHIPREV));

	baikal_create_irq_domains(sc);
	if (!sc->irqdomain) {
		sc_err("Failed to create IRQ domain");
		baikal_glue_remove(sc);
		return -EIO;
	}

	sc->nvec = pci_alloc_irq_vectors(sc->pdev, BAIKAL_SUBFUNC_ICC+1, BAIKAL_NUM_SUBFUNCS, PCI_IRQ_MSI);
	if (sc->nvec <= 0) {
		sc_err("Failed to assign IRQs");
		baikal_glue_remove(sc);
		return -EIO;
	}
	sc_dbg("dev->irq=%d nvec=%d\n", sc->pdev->irq, sc->nvec);

	return 0;
}

static void baikal_glue_remove(struct ps4sb_dev *sc) {
	sc_info("baikal glue remove\n");

	if (sc->nvec > 0) {
		baikal_free_irqs(sc->pdev->irq, sc->nvec);
		sc->nvec = 0;
	}

	if (sc->irqdomain) {
		irq_domain_remove(sc->irqdomain);
		sc->irqdomain = NULL;
	}

	release_mem_region(pci_resource_start(sc->pdev, 4), pci_resource_len(sc->pdev, 4));
	release_mem_region(pci_resource_start(sc->pdev, 2), pci_resource_len(sc->pdev, 2));
}

#ifdef CONFIG_PM
static int baikal_glue_suspend(struct ps4sb_dev *sc, pm_message_t state) {
	return 0;
}

static int baikal_glue_resume(struct ps4sb_dev *sc) {
	return 0;
}
#endif

#ifdef CONFIG_PM
#endif


static const struct ps4sb_family baikal_family = {
	.name			= "Baikal",
	.uart_bar		= 2,
	.uart_base		= BAIKAL_RGN_UART_BASE,
	.uart_clock		= 25000000,
	.uart_subfunc		= BAIKAL_SUBFUNC_UART0,
	.uart_count		= BAIKAL_NR_UARTS,
	.icc_bar		= 2,
	.icc_base		= BAIKAL_RGN_ICC_BASE,
	.icc_atomic_power	= true,
	.icc_usb_power		= true,
	.i2c_data_off		= 8,
	.i2c_err_off		= 0,
	.rtc_bar		= 4,
	.rtc_reg		= 0x50d0,
	.rtc_status		= 0x50cc,
	.rtc_epoch		= 1325376000LL,
};

static int baikal_probe(struct pci_dev *dev, const struct pci_device_id *id) {
	struct ps4sb_dev *sc;
	int ret;

	dev_dbg(&dev->dev, "baikal_probe()\n");

	ret = pci_enable_device(dev);
	if (ret) {
		dev_err(&dev->dev,
			"baikal_probe(): pci_enable_device failed: %d\n", ret);
		return ret;
	}

	sc = kzalloc(sizeof(*sc), GFP_KERNEL);
	if (!sc) {
		dev_err(&dev->dev, "baikal_probe(): alloc sc failed\n");
		ret = -ENOMEM;
		goto disable_dev;
	}
	sc->pdev = dev;
	sc->family = &baikal_family;
	memset(sc->irq_map, -1, sizeof(sc->irq_map));
	pci_set_drvdata(dev, sc);

	sc->bar0 = pci_ioremap_bar(dev, 0);
	sc->bar2 = pci_ioremap_bar(dev, 2);
	sc->bar4 = pci_ioremap_bar(dev, 4);

	if (!sc->bar0 || !sc->bar2 || !sc->bar4) {
		sc_err("failed to map some BARs, bailing out\n");
		ret = -EIO;
		goto free_bars;
	}

	if ((ret = baikal_glue_init(sc)) < 0)
		goto free_bars;
	if (ps4sb_uart_init(sc) < 0)
		sc_err("uart not registered\n");
	if ((ret = ps4sb_icc_init(sc)) < 0)
		goto remove_uart;
	if (ps4sb_rtc_init(sc) < 0)
		sc_err("rtc not registered\n");

	WRITE_ONCE(ps4sb_initialized, true);
	return 0;

remove_uart:
	ps4sb_uart_remove(sc);
	baikal_glue_remove(sc);
free_bars:
	if (sc->bar0)
		iounmap(sc->bar0);
	if (sc->bar2)
		iounmap(sc->bar2);
	if (sc->bar4)
		iounmap(sc->bar4);
	kfree(sc);
disable_dev:
	pci_disable_device(dev);
	return ret;
}

static void baikal_remove(struct pci_dev *dev) {
	struct ps4sb_dev *sc;
	sc = pci_get_drvdata(dev);

	WRITE_ONCE(ps4sb_initialized, false);
	ps4sb_icc_remove(sc);
	ps4sb_uart_remove(sc);
	baikal_glue_remove(sc);

	if (sc->bar0)
		iounmap(sc->bar0);
	if (sc->bar2)
		iounmap(sc->bar2);
	if (sc->bar4)
		iounmap(sc->bar4);
	kfree(sc);
	pci_disable_device(dev);
}

#ifdef CONFIG_PM
static int baikal_suspend(struct pci_dev *dev, pm_message_t state) {
	struct ps4sb_dev *sc;
	sc = pci_get_drvdata(dev);

	ps4sb_icc_suspend(sc, state);
	ps4sb_uart_suspend(sc, state);
	baikal_glue_suspend(sc, state);
	return 0;
}

static int baikal_resume(struct pci_dev *dev) {
	struct ps4sb_dev *sc;
	sc = pci_get_drvdata(dev);

	ps4sb_icc_resume(sc);
	baikal_glue_resume(sc);
	ps4sb_uart_resume(sc);
	return 0;
}
#endif

static const struct pci_device_id baikal_pci_tbl[] = {
	{ PCI_DEVICE(PCI_VENDOR_ID_SONY, PCI_DEVICE_ID_SONY_BAIKAL_PCIE), },
	{ }
};
MODULE_DEVICE_TABLE(pci, baikal_pci_tbl);

static struct pci_driver baikal_driver = {
	.name		= "baikal_pcie",
	.id_table	= baikal_pci_tbl,
	.probe		= baikal_probe,
	.remove		= baikal_remove,
#ifdef CONFIG_PM
	.suspend	= baikal_suspend,
	.resume		= baikal_resume,
#endif
};
module_pci_driver(baikal_driver);

static void baikal_ahci_rmw(void __iomem *mmio, u32 offset, u32 mask, u32 set)
{
	u32 val = ioread32(mmio + offset);

	iowrite32((val & mask) | set, mmio + offset);
}

#define BAIKAL_BOOT_PAGE_PHYS		0x9b000
#define BAIKAL_BOOT_TRACE_HDD		0x386
#define BAIKAL_BOOT_TRACE_OTHER		0x385
#define BAIKAL_BOOT_REVISION		0x6e0
#define BAIKAL_REVISION_30100		0x30100
#define BAIKAL_SATA_TRACE_DEFAULT	6

struct baikal_sata_rmw {
	u16 reg;
	u32 keep;
	u32 set;
};

static const struct baikal_sata_rmw baikal_sata_trace_0_2[] = {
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

static const struct baikal_sata_rmw baikal_sata_trace_3_5[] = {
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

static const struct baikal_sata_rmw baikal_sata_trace_6_8[] = {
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

static const struct baikal_sata_rmw baikal_sata_trace_9_12[] = {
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

static const struct baikal_sata_rmw baikal_sata_trace_13_18[] = {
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
} baikal_sata_trace_sets[] = {
	{ 2, baikal_sata_trace_0_2, ARRAY_SIZE(baikal_sata_trace_0_2) },
	{ 5, baikal_sata_trace_3_5, ARRAY_SIZE(baikal_sata_trace_3_5) },
	{ 8, baikal_sata_trace_6_8, ARRAY_SIZE(baikal_sata_trace_6_8) },
	{ 12, baikal_sata_trace_9_12, ARRAY_SIZE(baikal_sata_trace_9_12) },
	{ 18, baikal_sata_trace_13_18, ARRAY_SIZE(baikal_sata_trace_13_18) },
};

static bool baikal_baikal_boot_info(bool hdd, u8 *trace, u32 *revision)
{
	u8 *page = memremap(BAIKAL_BOOT_PAGE_PHYS, PAGE_SIZE, MEMREMAP_WB);

	*trace = 0;
	*revision = 0;
	if (!page)
		return false;
	*trace = page[hdd ? BAIKAL_BOOT_TRACE_HDD : BAIKAL_BOOT_TRACE_OTHER];
	*revision = *(u32 *)(page + BAIKAL_BOOT_REVISION);
	memunmap(page);
	return true;
}

static u32 baikal_sata_trace_length(u8 trace)
{
	u32 length = trace & 0x1f;

	if (trace > 0x5f)
		length += (trace >> 5) - 2;
	if (!trace || length > 18)
		length = BAIKAL_SATA_TRACE_DEFAULT;
	return length;
}

static void baikal_sata_write_trace_set(void __iomem *mmio, u32 length)
{
	size_t i, j;

	for (i = 0; i < ARRAY_SIZE(baikal_sata_trace_sets); i++) {
		if (length > baikal_sata_trace_sets[i].max_length)
			continue;
		for (j = 0; j < baikal_sata_trace_sets[i].count; j++)
			baikal_ahci_rmw(mmio, baikal_sata_trace_sets[i].rmw[j].reg,
				       baikal_sata_trace_sets[i].rmw[j].keep,
				       baikal_sata_trace_sets[i].rmw[j].set);
		return;
	}
}

int baikal_sata_phy_init(struct pci_dev *pdev, void __iomem *ahci_mmio)
{
	struct pci_dev *glue_dev;
	struct ps4sb_dev *sc;
	u32 efuse0, efuse1;
	u32 tune0 = 40;
	u32 tune1 = 16;
	u32 tune2 = 16;
	u32 pulse_offset;
	u32 hold_offset;
	u32 status;
	u32 revision;
	u32 length;
	u8 trace;
	bool have_boot;
	bool shared_path;
	int ret = 0;

	if (!pdev || pdev->vendor != PCI_VENDOR_ID_SONY || !ahci_mmio)
		return 0;

	if (pdev->device != PCI_DEVICE_ID_SONY_BAIKAL_AHCI &&
	    pdev->device != PCI_DEVICE_ID_SONY_BAIKAL_XHCI)
		return 0;

	glue_dev = pci_get_slot(pdev->bus,
				(pdev->devfn & ~0x7) | BAIKAL_FUNC_ID_PCIE);
	if (!glue_dev)
		return -EPROBE_DEFER;

	if (!baikal_is_compatible_device(glue_dev)) {
		ret = -ENODEV;
		goto out_put;
	}

	sc = pci_get_drvdata(glue_dev);
	if (!sc || !sc->bar2 || !sc->bar4) {
		ret = -EPROBE_DEFER;
		goto out_put;
	}

	dev_info(&pdev->dev, "Baikal SATA PHY init\n");

	shared_path = pdev->device == PCI_DEVICE_ID_SONY_BAIKAL_XHCI;
	if (shared_path) {
		pulse_offset = 112;
		hold_offset = 48;
	} else {
		pulse_offset = 108;
		hold_offset = 44;
	}

	glue_write32(sc, BAIKAL_USB_BASE + pulse_offset, 1);
	glue_write32(sc, BAIKAL_USB_BASE + hold_offset, 1);
	glue_write32(sc, BAIKAL_USB_BASE + pulse_offset, 0);

	efuse0 = ioread32(sc->bar4 + 0xC000 + 72);
	efuse1 = ioread32(sc->bar4 + 0xC000 + 108);

	if (shared_path) {
		if (efuse1 & BIT(26)) {
			tune0 = (efuse0 >> 16) & 0x3f;
			tune1 = (efuse0 >> 22) & 0x1f;
			tune2 = efuse0 >> 27;
		}
	} else if (efuse1 & BIT(18)) {
		tune0 = efuse0 & 0x3f;
		tune1 = (efuse0 >> 6) & 0x1f;
		tune2 = efuse0 >> 11;
	}

	dev_info(&pdev->dev, "Baikal SATA EFUSE VALUE: 0x%02x:0x%02x:0x%02x\n",
		 tune0, tune1, tune2);
	have_boot = baikal_baikal_boot_info(shared_path, &trace, &revision);
	length = baikal_sata_trace_length(trace);
	if (have_boot)
		dev_info(&pdev->dev,
			 "Baikal SATA PHY trace byte 0x%02x, length %u, revision 0x%x\n",
			 trace, length, revision);
	else
		dev_warn(&pdev->dev,
			 "Baikal SATA PHY boot block not mapped, length %u\n",
			 length);

	baikal_ahci_rmw(ahci_mmio, 0x20A0, 0xFBFF03FF, (tune0 << 10) | 0x4000000);
	iowrite32(ioread32(ahci_mmio + 0x2014) | 0x100000, ahci_mmio + 0x2014);
	baikal_ahci_rmw(ahci_mmio, 0x2054, 0xFFFFF07F, tune1 << 7);
	iowrite32(ioread32(ahci_mmio + 0x201C) | 0x4, ahci_mmio + 0x201C);
	baikal_ahci_rmw(ahci_mmio, 0x2078, 0xFFFFFE0F, tune2 << 4);

	baikal_sata_write_trace_set(ahci_mmio, length);

	baikal_ahci_rmw(ahci_mmio, 0x2040, 0xFFFFFFE0, 0x12);
	baikal_ahci_rmw(ahci_mmio, 0x2040, 0xFFFFC0FF, 0x3100);
	baikal_ahci_rmw(ahci_mmio, 0x2040, 0xFFE0FFFF, 0xE0000);
	baikal_ahci_rmw(ahci_mmio, 0x2040, 0xFFFFFF1F, 0x80);
	if (revision == BAIKAL_REVISION_30100) {
		iowrite32(ioread32(ahci_mmio + 0x2028) & ~BIT(25),
			  ahci_mmio + 0x2028);
		baikal_ahci_rmw(ahci_mmio, 0x2044, 0xFFFFFF80, 0x1C);
	}
	baikal_ahci_rmw(ahci_mmio, 0x201C, 0xFF0FFFFF, 0x200000);
	baikal_ahci_rmw(ahci_mmio, 0x20DC, 0xFFFFE0FF, 0x400);
	iowrite32(ioread32(ahci_mmio + 0x2024) | 0x30, ahci_mmio + 0x2024);

	glue_write32(sc, BAIKAL_USB_BASE + hold_offset, 0);
	readl_poll_timeout_atomic(ahci_mmio + 0xDC, status, status & 0x1,
				  10, 1000);

	baikal_ahci_rmw(ahci_mmio, 0x0, 0xE7FFFFFF, 0);
	iowrite32(0x1, ahci_mmio + 0x0C);
	baikal_ahci_rmw(ahci_mmio, 0x0B8, 0xFFFDFFFF, 0);
	baikal_ahci_rmw(ahci_mmio, 0x118, 0xFFE3FFFF, 0x40000);

out_put:
	pci_dev_put(glue_dev);
	return ret;
}
EXPORT_SYMBOL_GPL(baikal_sata_phy_init);
