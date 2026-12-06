#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/pci.h>
#include <linux/init.h>
#include <linux/irq.h>
#include <linux/irqchip.h>
#include <linux/irqdomain.h>
#include <linux/io.h>
#include <linux/msi.h>
#include <asm/irqdomain.h>
#include <asm/irq_remapping.h>

#include <asm/msi.h>
#include <asm/ps4.h>
#include <linux/mfd/ps4-icc.h>
#include <linux/platform_data/ps4-uart.h>

#include "ps4-southbridge.h"

#define AEOLIA_REG_CHIPID_0		0x1104
#define AEOLIA_REG_CHIPID_1		0x1108
#define AEOLIA_REG_CHIPREV		0x110c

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
	struct ps4_icc_pdata icc_pdata;
	struct ps4_uart_pdata uart_pdata;
	struct ps4sb_dev *sc;
	unsigned int i;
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
	uart_pdata.uartclk = sc->family->uart_clock;
	uart_pdata.count = sc->family->uart_count;
	uart_pdata.regshift = 2;
	for (i = 0; i < sc->family->uart_count; i++) {
		u32 off = sc->family->uart_base + (i << 12);

		uart_pdata.port[i].mapbase =
			pci_resource_start(dev, sc->family->uart_bar) + off;
		uart_pdata.port[i].membase =
			ps4sb_bar(sc, sc->family->uart_bar) + off;
		uart_pdata.port[i].irq =
			ps4sb_irqnum(sc, sc->family->uart_subfunc + i);
	}
	sc->uart_pdev = platform_device_register_data(&dev->dev, "ps4-uart",
						      PLATFORM_DEVID_NONE,
						      &uart_pdata, sizeof(uart_pdata));
	if (IS_ERR(sc->uart_pdev)) {
		sc_err("uart not registered: %ld\n", PTR_ERR(sc->uart_pdev));
		sc->uart_pdev = NULL;
	}

	icc_pdata.sb = sc;
	sc->icc_pdev = platform_device_register_data(&dev->dev, "ps4-icc",
						     PLATFORM_DEVID_NONE,
						     &icc_pdata, sizeof(icc_pdata));
	if (IS_ERR(sc->icc_pdev)) {
		ret = PTR_ERR(sc->icc_pdev);
		sc->icc_pdev = NULL;
		goto remove_uart;
	}

	ps4sb_sata_phy_add(sc, BAIKAL_FUNC_ID_AHCI, 0, PS4_SATA_PHY_BAIKAL);
	ps4sb_sata_phy_add(sc, BAIKAL_FUNC_ID_XHCI, 2, PS4_SATA_PHY_BAIKAL);

	WRITE_ONCE(ps4sb_initialized, true);
	return 0;

remove_uart:
	if (sc->uart_pdev)
		platform_device_unregister(sc->uart_pdev);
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
	ps4sb_children_remove(sc);
	ps4sb_sata_phy_remove(sc);
	if (sc->uart_pdev)
		platform_device_unregister(sc->uart_pdev);
	if (sc->icc_pdev)
		platform_device_unregister(sc->icc_pdev);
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
	baikal_glue_suspend(sc, state);
	return 0;
}

static int baikal_resume(struct pci_dev *dev) {
	struct ps4sb_dev *sc;
	sc = pci_get_drvdata(dev);

	ps4sb_icc_resume(sc);
	baikal_glue_resume(sc);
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
