/*
 * xhci-aeoliat.c - xHCI host controller driver for Aeolia (Sony PS4)
 *
 * Borrows code from xhci-pci.c, hcd-pci.c, and xhci-plat.c.
 *
 * This program is free software; you can redistribute it and/or
 * modify it under the terms of the GNU General Public License
 * version 2 as published by the Free Software Foundation.
 */

#include <linux/pci.h>
#include <linux/slab.h>
#include <linux/module.h>
#include <linux/acpi.h>
#include <linux/io.h>
#include <linux/delay.h>
#include <asm/ps4.h>
#include "xhci-aeolia.h"
#include "../../ps4/ps4sb.h"

#include "xhci.h"

static const char hcd_name[] = "xhci_aeolia";

static struct hc_driver __read_mostly xhci_aeolia_hc_driver;

#define NR_DEVICES 3
#define BELIZE_USB_BOOT_PAGE_PHYS 0x9b000
#define BELIZE_USB_BOOT_PAGE_SIZE 0x1000
#define BELIZE_USB_BOOT_REVISION 0x6e0
#define BELIZE2_REV_MASK 0xff0000
#define BELIZE2_REV 0x40000

struct aeolia_xhci {
	struct ata_host *host;
	int nr_irqs;
	struct usb_hcd *hcd[NR_DEVICES];
};

static int xhci_aeolia_setup(struct usb_hcd *hcd);
static bool xhci_aeolia_is_baikal(struct pci_dev *dev);

static const struct xhci_driver_overrides xhci_aeolia_overrides __initconst = {
	.extra_priv_size = sizeof(struct xhci_hcd),
	.reset = xhci_aeolia_setup,
};

static void xhci_aeolia_quirks(struct device *dev, struct xhci_hcd *xhci)
{
	/*
	 * Do not try to enable MSIs, we provide the MSIs ourselves
	 * Do not touch DMA mask, we need a custom one
	 */
	xhci->quirks |= XHCI_PLAT_DMA;

	if (to_pci_dev(dev)->device == PCI_DEVICE_ID_SONY_BAIKAL_XHCI) {
		xhci->quirks |= XHCI_PLAT;
		xhci->imod_interval = 0;
	}
}

/* called during probe() after chip reset completes */
static int xhci_aeolia_setup(struct usb_hcd *hcd)
{
	struct pci_dev *pdev = to_pci_dev(hcd->self.controller);
	int retval;

	hcd_to_xhci(hcd)->imod_interval = 40000;
	retval = xhci_gen_setup(hcd, xhci_aeolia_quirks);
	if (!retval && usb_hcd_is_primary_hcd(hcd) && xhci_aeolia_is_baikal(pdev))
		ps4sb_baikal_usb_post_reset(hcd->regs,
			hcd->rsrc_start == pci_resource_start(pdev, 0) ? 0 : 1);
	return retval;
}

static bool xhci_aeolia_is_baikal(struct pci_dev *dev)
{
	return dev->device == PCI_DEVICE_ID_SONY_BAIKAL_XHCI;
}

static bool xhci_aeolia_is_belize2(struct pci_dev *dev)
{
	void *page;
	u32 rev;

	if (dev->device != PCI_DEVICE_ID_SONY_BELIZE_XHCI)
		return false;
	page = memremap(BELIZE_USB_BOOT_PAGE_PHYS, BELIZE_USB_BOOT_PAGE_SIZE,
			MEMREMAP_WB);
	if (!page)
		return false;
	rev = *(u32 *)(page + BELIZE_USB_BOOT_REVISION);
	memunmap(page);
	return (rev & BELIZE2_REV_MASK) == BELIZE2_REV;
}

static bool xhci_aeolia_has_middle_host(struct pci_dev *dev)
{
	return dev->device == PCI_DEVICE_ID_SONY_AEOLIA_XHCI;
}

static bool xhci_aeolia_skip_index(struct pci_dev *dev, int index)
{
	return !xhci_aeolia_has_middle_host(dev) && index == 1;
}

static int xhci_aeolia_irqnum(struct aeolia_xhci *axhci,
			      struct pci_dev *dev, int index)
{
	if (axhci->nr_irqs <= 1 || index >= axhci->nr_irqs)
		return dev->irq;

	return dev->irq + index;
}

static int xhci_aeolia_probe_one(struct pci_dev *dev, int index)
{
	int retval;
	struct aeolia_xhci *axhci = pci_get_drvdata(dev);
	struct hc_driver *driver = &xhci_aeolia_hc_driver;
	struct usb_hcd *hcd;
	struct xhci_hcd *xhci;
	int irq = xhci_aeolia_irqnum(axhci, dev, index);

	if (xhci_aeolia_is_baikal(dev))
		dev_info(&dev->dev,
			 "xhci_aeolia_probe_one %d controller %04x irq %d\n",
			 index, dev->device, irq);
	else
		dev_dbg(&dev->dev, "xhci_aeolia_probe_one %d\n", index);
	usleep_range(200, 500);

	hcd = usb_create_hcd(driver, &dev->dev, pci_name(dev));
	pci_set_drvdata(dev, axhci); /* usb_create_hcd clobbers this */
	if (!hcd)
		return -ENOMEM;

	hcd->rsrc_start = pci_resource_start(dev, 2 * index);
	hcd->rsrc_len = pci_resource_len(dev, 2 * index);

	if (!devm_request_mem_region(&dev->dev, hcd->rsrc_start, hcd->rsrc_len,
			driver->description)) {
		dev_dbg(&dev->dev, "controller already in use\n");
		retval = -EBUSY;
		goto put_hcd;
	}
	hcd->regs = pci_ioremap_bar(dev, 2 * index);
	if (hcd->regs == NULL) {
		dev_dbg(&dev->dev, "error mapping memory\n");
		retval = -EFAULT;
		goto release_mem_region;
	}

	if (xhci_aeolia_is_baikal(dev)) {
		retval = ps4sb_baikal_usb_phy_init(dev, hcd->regs, index ? 1 : 0);
		if (retval) {
			dev_err(&dev->dev, "Baikal USB PHY init failed: %d\n", retval);
			goto unmap_registers;
		}
	}

	device_wakeup_enable(hcd->self.controller);

	xhci = hcd_to_xhci(hcd);
	xhci->main_hcd = hcd;
	xhci->shared_hcd = usb_create_shared_hcd(driver, &dev->dev,
			pci_name(dev), hcd);
	if (!xhci->shared_hcd) {
		retval = -ENOMEM;
		goto unmap_registers;
	}

	retval = usb_add_hcd(hcd, irq, IRQF_SHARED);
	if (retval)
		goto put_usb3_hcd;

	if (xhci_aeolia_is_belize2(dev)) {
		xhci->hcc_params &= ~HCC_MAX_PSA;
		xhci->hcc_params |= FIELD_PREP(HCC_MAX_PSA, 1);
	}

	if (GET_MAX_PSA_SIZE(xhci->hcc_params) >= 4 &&
	    !(xhci->quirks & XHCI_BROKEN_STREAMS))
		xhci->shared_hcd->can_do_streams = 1;

	retval = usb_add_hcd(xhci->shared_hcd, irq, IRQF_SHARED);
	if (retval)
		goto dealloc_usb2_hcd;

	axhci->hcd[index] = hcd;

	return 0;

dealloc_usb2_hcd:
	usb_remove_hcd(hcd);
put_usb3_hcd:
	usb_put_hcd(xhci->shared_hcd);
unmap_registers:
	iounmap(hcd->regs);
release_mem_region:
	devm_release_mem_region(&dev->dev, hcd->rsrc_start, hcd->rsrc_len);
put_hcd:
	usb_put_hcd(hcd);
	dev_err(&dev->dev, "init %s(%d) fail, %d\n",
			pci_name(dev), index, retval);
	return retval;
}

static void xhci_aeolia_remove_one(struct pci_dev *dev, int index)
{
	struct aeolia_xhci *axhci = pci_get_drvdata(dev);
	struct usb_hcd *hcd = axhci->hcd[index];
	struct xhci_hcd *xhci;

	if (!hcd)
		return;
	xhci = hcd_to_xhci(hcd);

	usb_remove_hcd(xhci->shared_hcd);
	usb_remove_hcd(hcd);
	usb_put_hcd(xhci->shared_hcd);

	if (hcd->regs)
		iounmap(hcd->regs);
	usb_put_hcd(hcd);
	axhci->hcd[index] = NULL;
}

#define DRV_VERSION	"3.0"
#define DRV_NAME	"ahci"
static const struct ata_port_info ahci_port_info = {
	AHCI_HFLAGS	(AHCI_HFLAG_31BIT_ONLY),
	.flags		= AHCI_FLAG_COMMON,
	.pio_mask	= ATA_PIO4,
	.udma_mask	= ATA_UDMA6,
	.port_ops	= &ahci_ops,
};

static struct scsi_host_template ahci_sht = {
	AHCI_SHT(DRV_NAME),
};

static bool bus_master;
static int ahci_init_one(struct pci_dev *pdev)
{
	struct f_resource* r_mem;
	struct ahci_controller* ctlr;
	struct aeolia_xhci *axhci = pci_get_drvdata(pdev);
	struct ata_port_info pi = ahci_port_info;
	const struct ata_port_info *ppi[] = { &pi, NULL };
	struct ahci_host_priv *hpriv;
      struct ata_host *host;
	int n_ports, i, rc;
	int ahci_pci_bar = 2;
	resource_size_t		rsrc_start;
	resource_size_t		rsrc_len;
	bool baikal = xhci_aeolia_is_baikal(pdev);

	if (!baikal && pdev->device != PCI_DEVICE_ID_SONY_BELIZE_XHCI)
		return 0;

	WARN_ON((int)ATA_MAX_QUEUE > AHCI_MAX_CMDS);

	ata_print_version_once(&pdev->dev, DRV_VERSION);

	/*
	rc = pcim_iomap_regions_request_all(pdev, 1 << ahci_pci_bar, DRV_NAME);
	if (rc == -EBUSY)
		pcim_pin_device(pdev);
	if (rc)
		return rc;
	*/

	hpriv = devm_kzalloc(&pdev->dev, sizeof(*hpriv), GFP_KERNEL);
	//hpriv = kzalloc(sizeof(*hpriv), GFP_KERNEL);
	if (!hpriv)
		return -ENOMEM;
	hpriv->flags |= (unsigned long)pi.private_data;

	//hpriv->mmio = pcim_iomap_table(pdev)[ahci_pci_bar];
	rsrc_start = pci_resource_start(pdev, ahci_pci_bar);
	rsrc_len = pci_resource_len(pdev, ahci_pci_bar);
	//if (!request_mem_region(rsrc_start, rsrc_len, "xhci-ahci.mem")) {
	if (!devm_request_mem_region(&pdev->dev, rsrc_start, rsrc_len, "xhci-ahci.mem")) {
		dev_dbg(&pdev->dev, "controller already in use\n");
		rc = -EBUSY;
		goto put_hpriv;
	}

	hpriv->mmio = pci_ioremap_bar(pdev, ahci_pci_bar);
	if (hpriv->mmio == NULL) {
		dev_dbg(&pdev->dev, "error mapping memory\n");
		rc = -EFAULT;
		goto release_mem_region;
	}

	if (baikal) {
		rc = baikal_sata_phy_init(pdev, hpriv->mmio);
		if (rc)
			goto unmap_registers;
	} else {
		r_mem = kzalloc(sizeof(*r_mem), GFP_KERNEL);
		if (r_mem) {
			r_mem->r_bustag = 1;
			r_mem->r_bushandle = hpriv->mmio;

			ctlr = kzalloc(sizeof(*ctlr), GFP_KERNEL);
			if (ctlr) {
				ctlr->r_mem = r_mem;
				ctlr->dev_id = 0;
				ctlr->trace_len = 6;
				ps4sb_sata_phy_init(&pdev->dev, ctlr);
				kfree(ctlr);
			}
			kfree(r_mem);
		}
	}
	device_wakeup_enable(&pdev->dev);

	/* save initial config */
	ahci_save_initial_config(&pdev->dev, hpriv);

	/* prepare host */
	if (hpriv->cap & HOST_CAP_NCQ) {
		pi.flags |= ATA_FLAG_NCQ;
		/*
		 * Auto-activate optimization is supposed to be
		 * supported on all AHCI controllers indicating NCQ
		 * capability, but it seems to be broken on some
		 * chipsets including NVIDIAs.
		 */
		if (!(hpriv->flags & AHCI_HFLAG_NO_FPDMA_AA))
			pi.flags |= ATA_FLAG_FPDMA_AA;

		/*
		 * All AHCI controllers should be forward-compatible
		 * with the new auxiliary field. This code should be
		 * conditionalized if any buggy AHCI controllers are
		 * encountered.
		 */
		pi.flags |= ATA_FLAG_FPDMA_AUX;
	}

	if (hpriv->cap & HOST_CAP_PMP)
		pi.flags |= ATA_FLAG_PMP;

	ahci_set_em_messages(hpriv, &pi);

	/* CAP.NP sometimes indicate the index of the last enabled
	 * port, at other times, that of the last possible port, so
	 * determining the maximum port number requires looking at
	 * both CAP.NP and port_map.
	 */
	n_ports = max(ahci_nr_ports(hpriv->cap), fls(hpriv->port_map));

	host = ata_host_alloc_pinfo(&pdev->dev, ppi, n_ports);
	if (!host) {
		rc = -ENOMEM;
		goto unmap_registers;
	}
	axhci->host = host;
	pci_set_drvdata(pdev, axhci);

	host->private_data = hpriv;

	hpriv->irq = xhci_aeolia_irqnum(axhci, pdev, 1);

	if (!(hpriv->cap & HOST_CAP_SSS) || ahci_ignore_sss)
		host->flags |= ATA_HOST_PARALLEL_SCAN;
	else
		dev_info(&pdev->dev, "SSS flag set, parallel bus scan disabled\n");

	if (!baikal) {
		if (!(hpriv->cap & HOST_CAP_PART))
			host->flags |= ATA_HOST_NO_PART;

		if (!(hpriv->cap & HOST_CAP_SSC))
			host->flags |= ATA_HOST_NO_SSC;

		if (!(hpriv->cap2 & HOST_CAP2_SDS))
			host->flags |= ATA_HOST_NO_DEVSLP;
	}

	if (pi.flags & ATA_FLAG_EM)
		ahci_reset_em(host);

	for (i = 0; i < host->n_ports; i++) {
		struct ata_port *ap = host->ports[i];

		ata_port_pbar_desc(ap, ahci_pci_bar, -1, "abar");
		ata_port_pbar_desc(ap, ahci_pci_bar,
				   0x100 + ap->port_no * 0x80, "port");

		/* set enclosure management message type */
		if (ap->flags & ATA_FLAG_EM)
			ap->em_message_type = hpriv->em_msg_type;

		/* disabled/not-implemented port */
		if (!(hpriv->port_map & (1 << i)))
			ap->ops = &ata_dummy_port_ops;
	}

	rc = ahci_reset_controller(host);
	dev_dbg(&pdev->dev, "ahci_reset_controller returned %d\n", rc);
	if (rc)
		goto release_host;

	ahci_init_controller(host);
	ahci_print_info(host, "ATA");

	if (!bus_master) {
		pci_set_master(pdev);
		bus_master = true;
	}

	rc = ahci_host_activate(host, &ahci_sht);
	dev_dbg(&pdev->dev, "ahci_host_activate returned %d\n", rc);
	if (rc)
		goto release_host;

	pm_runtime_put_noidle(&pdev->dev);
	return 0;

	release_host:
		axhci->host = NULL;
	unmap_registers:
		iounmap(hpriv->mmio);
	release_mem_region:
		devm_release_mem_region(&pdev->dev, rsrc_start, rsrc_len);
	put_hpriv:
		//kfree(hpriv);
		devm_kfree(&pdev->dev, hpriv);
		dev_err(&pdev->dev, "init %s fail, %d\n",
				pci_name(pdev), rc);
	return rc;
}

static void ahci_remove_one(struct pci_dev *pdev)
{
	pm_runtime_get_noresume(&pdev->dev);

	struct aeolia_xhci *axhci = pci_get_drvdata(pdev);
	if (axhci && axhci->host) {
		ata_host_detach(axhci->host);
		struct ahci_host_priv *hpriv = axhci->host->private_data;
		if (hpriv) {
			iounmap(hpriv->mmio);
		}
		axhci->host = NULL;
	}
}

static int xhci_aeolia_probe(struct pci_dev *dev, const struct pci_device_id *id)
{
	int idx;
	int retval;
	bool ahci_started = false;
	struct aeolia_xhci *axhci;

	if (ps4sb_status() == 0)
		return -EPROBE_DEFER;

	if (pci_enable_device(dev) < 0)
		return -ENODEV;

	axhci = kzalloc(sizeof(*axhci), GFP_KERNEL);
	if (!axhci) {
		retval = -ENOMEM;
		goto disable_device;
	}
	pci_set_drvdata(dev, axhci);

	axhci->nr_irqs = retval = ps4sb_assign_irqs(dev, NR_DEVICES);
	if (retval < 0) {
		goto free_axhci;
	}

	if (dev->device == PCI_DEVICE_ID_SONY_AEOLIA_XHCI) {
		pci_set_master(dev);
	}

	if (dma_set_mask_and_coherent(&dev->dev, DMA_BIT_MASK(31))) {
		retval = -ENODEV;
		goto free_irqs;
	}

	if (dev->device == PCI_DEVICE_ID_SONY_BELIZE_XHCI ||
	    xhci_aeolia_is_baikal(dev)) {
		retval = ahci_init_one(dev);
		dev_dbg(&dev->dev, "ahci_init_one returned %d", retval);
		if (retval && xhci_aeolia_is_baikal(dev))
			goto free_irqs;
		if (!retval)
			ahci_started = true;
		if (!bus_master) {
			pci_set_master(dev);
			bus_master = true;
		}
	}

	for (idx = 0; idx < NR_DEVICES; idx++) {
		if (xhci_aeolia_skip_index(dev, idx))
			continue;
		retval = xhci_aeolia_probe_one(dev, idx);
		if (retval)
			goto remove_hcds;
		if (xhci_aeolia_is_baikal(dev))
			msleep(20);
	}

	return 0;

remove_hcds:
	while (idx--)
		if (!xhci_aeolia_skip_index(dev, idx))
			xhci_aeolia_remove_one(dev, idx);
	if (ahci_started)
		ahci_remove_one(dev);
free_irqs:
	ps4sb_free_irqs(dev->irq, axhci->nr_irqs);
free_axhci:
	pci_set_drvdata(dev, NULL);
	kfree(axhci);

disable_device:
	pci_disable_device(dev);
	return retval;
}

static void xhci_aeolia_remove(struct pci_dev *dev)
{
	int idx;
	struct aeolia_xhci *axhci = pci_get_drvdata(dev);
	if (!axhci)
		return;

	for (idx = 0; idx < NR_DEVICES; idx++) {
		if (!xhci_aeolia_skip_index(dev, idx))
			xhci_aeolia_remove_one(dev, idx);
	}

	if (dev->device == PCI_DEVICE_ID_SONY_BELIZE_XHCI ||
	    xhci_aeolia_is_baikal(dev))
		ahci_remove_one(dev);
	ps4sb_free_irqs(dev->irq, axhci->nr_irqs);

	pci_set_drvdata(dev, NULL);
	kfree(axhci);

	pci_disable_device(dev);
}

static void xhci_hcd_pci_shutdown(struct pci_dev *dev)
{
	struct aeolia_xhci *axhci;
	struct usb_hcd	   *hcd;
	int idx;

	if (dev->device == PCI_DEVICE_ID_SONY_AEOLIA_XHCI) {
		usb_hcd_pci_shutdown(dev);
		return;
	}

	axhci = pci_get_drvdata(dev);
	if (!axhci)
		return;

	for (idx = 0; idx < NR_DEVICES; idx++) {
		if (xhci_aeolia_skip_index(dev, idx))
			continue;

		hcd = axhci->hcd[idx];
		if (!hcd || !test_bit(HCD_FLAG_HW_ACCESSIBLE, &hcd->flags) ||
		    !hcd->driver->shutdown)
			continue;

		hcd->driver->shutdown(hcd);
		if (dev->device == PCI_DEVICE_ID_SONY_BELIZE_XHCI &&
		    usb_hcd_is_primary_hcd(hcd) && hcd->irq > 0)
			free_irq(hcd->irq, hcd);
	}
}

static const struct pci_device_id pci_ids[] = {
		{ PCI_DEVICE(PCI_VENDOR_ID_SONY, PCI_DEVICE_ID_SONY_AEOLIA_XHCI) },
		{ PCI_DEVICE(PCI_VENDOR_ID_SONY, PCI_DEVICE_ID_SONY_BELIZE_XHCI) },
		{ PCI_DEVICE(PCI_VENDOR_ID_SONY, PCI_DEVICE_ID_SONY_BAIKAL_XHCI) },
	{ /* end: all zeroes */ }
};
MODULE_DEVICE_TABLE(pci, pci_ids);

#ifdef CONFIG_PM_SLEEP
static int xhci_aeolia_suspend(struct device *dev)
{
	int idx;
	struct aeolia_xhci *axhci = dev_get_drvdata(dev);
	struct xhci_hcd	*xhci;
	int retval;
	struct pci_dev		*pdev = to_pci_dev(dev);

	for (idx = 0; idx < NR_DEVICES; idx++) {
		if (xhci_aeolia_skip_index(pdev, idx) || !axhci->hcd[idx])
			continue;
		xhci = hcd_to_xhci(axhci->hcd[idx]);
		retval = xhci_suspend(xhci, device_may_wakeup(dev));
		if (retval < 0)
			goto resume;
	}
	return 0;

resume:
	while (idx--) {
		if (xhci_aeolia_skip_index(pdev, idx) || !axhci->hcd[idx])
			continue;
		xhci = hcd_to_xhci(axhci->hcd[idx]);
		xhci_resume(xhci, false, false);
	}
	return retval;
}

static int xhci_aeolia_resume(struct device *dev)
{
	int idx;
	struct aeolia_xhci *axhci = dev_get_drvdata(dev);
	struct xhci_hcd	*xhci;
	int retval;
	struct pci_dev		*pdev = to_pci_dev(dev);

	for (idx = 0; idx < NR_DEVICES; idx++) {
		if (xhci_aeolia_skip_index(pdev, idx) || !axhci->hcd[idx])
			continue;
		xhci = hcd_to_xhci(axhci->hcd[idx]);
		retval = xhci_resume(xhci, false, false);
		if (retval < 0)
			return retval;
	}
	return 0;
}

static const struct dev_pm_ops xhci_aeolia_pm_ops = {
	SET_SYSTEM_SLEEP_PM_OPS(xhci_aeolia_suspend, xhci_aeolia_resume)
};
#endif

/* pci driver glue; this is a "new style" PCI driver module */
static struct pci_driver xhci_aeolia_driver = {
	.name =		"xhci_aeolia",
	.id_table =	pci_ids,

	.probe =	xhci_aeolia_probe,
	.remove =	xhci_aeolia_remove,
	/* suspend and resume implemented later */
	.shutdown = 	xhci_hcd_pci_shutdown,
#ifdef CONFIG_PM_SLEEP
	.driver = {
		.pm = &xhci_aeolia_pm_ops
	},
#endif
};

static int __init xhci_aeolia_init(void)
{
	xhci_init_driver(&xhci_aeolia_hc_driver, &xhci_aeolia_overrides);
	return pci_register_driver(&xhci_aeolia_driver);
}
module_init(xhci_aeolia_init);

static void __exit xhci_aeolia_exit(void)
{
	pci_unregister_driver(&xhci_aeolia_driver);
}
module_exit(xhci_aeolia_exit);

MODULE_DESCRIPTION("xHCI Aeolia Host Controller Driver");
MODULE_LICENSE("GPL");
