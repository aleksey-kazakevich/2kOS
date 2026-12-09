#pragma once

#include <Drivers/Pci.h>
#include <SysDevice.h>
#include <Types.h>

/* ============================================================================
 * PIIX3 PCI Device IDs
 * ========================================================================== */
#define PIIX3_VENDOR_INTEL          0x8086
#define PIIX3_DEVID_ISA             0x1237   /* 82371FB/SD ISA Bridge */
#define PIIX3_DEVID_IDE             0x7010   /* 82371FB/SD IDE Controller */
#define PIIX3_DEVID_USB             0x7020   /* 82371SB/AB USB Controller */
#define PIIX3_DEVID_PM              0x7113   /* 82371AB Power Management */

/* ============================================================================
 * ISA Bridge (Function 0) — Config Space Registers
 * ========================================================================== */
#define PIIX3_ISA_PIRQRC            0x60   /* PIRQ0..3 Routing Control (4 bytes) */
#define PIIX3_ISA_SERIRQ            0x64   /* Serial IRQ Control */
#define PIIX3_ISA_TOM               0x68   /* Top of Memory (1 byte) */
#define PIIX3_ISA_DMA_CFG           0x46   /* DMA Configuration */
#define PIIX3_ISA_IDETIM            0x40   /* IDE Timing (4 bytes, 2 per channel) */

/* PIRQ routing: each byte = IRQ number (0x80 = disabled) */
#define PIIX3_PIRQ_DISABLED         0x80

/* ============================================================================
 * IDE Controller (Function 1) — Config Space Registers
 * ========================================================================== */
#define PIIX3_IDE_BMIBA             0x20   /* Bus Master Interface Base Addr (BAR4) */
#define PIIX3_IDE_IDETIM0           0x40   /* IDE Timing for Primary */
#define PIIX3_IDE_IDETIM1           0x42   /* IDE Timing for Secondary */
#define PIIX3_IDE_SIDETIM           0x44   /* Slave IDE Timing */
#define PIIX3_IDE_UDMACTL           0x48   /* UDMA Control */
#define PIIX3_IDE_UDMATIM           0x4A   /* UDMA Timing */

/* IDE Timing bits */
#define PIIX3_IDETIM_IDE            (1 << 15)  /* IDE decode enable */
#define PIIX3_IDETIM_SITRE          (1 << 14)  /* Slave IDE timing register enable */
#define PIIX3_IDETIM_FAST           (1 << 13)  /* Fast timing (PIO 3/4) */
#define PIIX3_IDETIM_PIO_MASK       0x0C       /* PIO mode bits */
#define PIIX3_IDETIM_PIO_SHIFT      2
#define PIIX3_IDETIM_DMA            (1 << 7)   /* DMA enable (per drive) */
#define PIIX3_IDETIM_TIME_MASK      0x03       /* Recovery time */

/* ============================================================================
 * Power Management (Function 3) — Config Space Registers
 * ========================================================================== */
#define PIIX3_PM_PMBA               0x40   /* PM Base Address (BAR, I/O space) */
#define PIIX3_PM_CNTA               0x44   /* PM Control Register A */
#define PIIX3_PM_STS                0x46   /* PM Status */
#define PIIX3_PM_PCNTRL             0x48   /* Processor Control */
#define PIIX3_PM_PLVL               0x4A   /* PM Level (GP outputs) */
#define PIIX3_PM_GPSEL              0x4C   /* GP Select */
#define PIIX3_PM_RSM_STS            0x4D   /* Resume Status */
#define PIIX3_PM_EXTSMI             0x4E   /* Extended SMI Control */
#define PIIX3_PM_GEN_STS            0x4F   /* General Status */
#define PIIX3_PM_DEVRES             0x50   /* Device Resume */
#define PIIX3_PM_DBG                0x54   /* Debug */
#define PIIX3_PM_IOSEL              0x58   /* GP I/O Select (4 bytes) */
#define PIIX3_PM_GPOCTL             0x5C   /* GP Output Control */
#define PIIX3_PM_GEN_PMCON1         0xD0   /* General PM Config 1 */
#define PIIX3_PM_GEN_PMCON2         0xD2   /* General PM Config 2 */

/* PMBA: bits 15..6 = I/O base address, bit 0 = enable */
#define PIIX3_PMBA_MASK             0x0000FFC0
#define PIIX3_PMBA_EN               (1 << 0)

/* Default PM I/O base (QEMU/Bochs default) */
#define PIIX3_PM_DEFAULT_BASE       0x600

/* ============================================================================
 * PM I/O Registers (relative to PMBA)
 * ========================================================================== */
#define PIIX3_PM1A_STS              0x00   /* PM1a Status (2 bytes) */
#define PIIX3_PM1A_EN               0x02   /* PM1a Enable (2 bytes) */
#define PIIX3_PM1A_CNT              0x04   /* PM1a Control (2 bytes) */
#define PIIX3_TMR_STS               0x08   /* Timer Status */
#define PIIX3_TMR_EN                0x0A   /* Timer Enable */
#define PIIX3_GP_STS                0x0C   /* GP Status */
#define PIIX3_GP_EN                 0x0E   /* GP Enable */
#define PIIX3_DEV_STS               0x10   /* Device Status */
#define PIIX3_DEV_EN                0x12   /* Device Enable */
#define PIIX3_GPE0_STS              0x14   /* GPE0 Status (4 bytes) */
#define PIIX3_GPE0_EN               0x18   /* GPE0 Enable (4 bytes) */
#define PIIX3_SMI_EN                0x28   /* SMI Control (4 bytes) */
#define PIIX3_SMI_STS               0x2A   /* SMI Status (4 bytes)) */
#define PIIX3_ALT_GP_SMI_EN         0x2C   /* Alt GP SMI Enable */
#define PIIX3_ALT_GP_SMI_STS        0x2E   /* Alt GP SMI Status */
#define PIIX3_PIRQ_SC               0x30   /* PIRQ Status/Control */

/* PM1a_STS bits */
#define PIIX3_PM1A_STS_TMR_STS      (1 << 0)
#define PIIX3_PM1A_STS_BM_STS       (1 << 4)
#define PIIX3_PM1A_STS_GBL_STS      (1 << 5)
#define PIIX3_PM1A_STS_PWRBTN_STS   (1 << 8)
#define PIIX3_PM1A_STS_SLPBTN_STS   (1 << 9)
#define PIIX3_PM1A_STS_RTC_STS      (1 << 10)

/* PM1a_CNT bits */
#define PIIX3_PM1A_CNT_SCI_EN       (1 << 0)
#define PIIX3_PM1A_CNT_BM_RLD       (1 << 1)
#define PIIX3_PM1A_CNT_GBL_RLS      (1 << 2)
#define PIIX3_PM1A_CNT_SLP_TYP_MASK 0x1C   /* bits 4..2 = SLP_TYP */
#define PIIX3_PM1A_CNT_SLP_TYP_SHIFT 2
#define PIIX3_PM1A_CNT_SLP_EN       (1 << 13)

/* ============================================================================
 * Public API
 * ========================================================================== */

/* Main init — scans PCI for PIIX3, registers all functions. */
INT Piix3Init(VOID);

/* Is PIIX3 present? */
BOOL Piix3IsPresent(VOID);

/* PM helpers — only valid if Piix3IsPresent() && Piix3PmDetected() */
BOOL Piix3PmDetected(VOID);
UINT16 Piix3GetPmBase(VOID);
VOID Piix3PmWrite(UINT16 Offset, UINT32 Value, UINT8 Width);
UINT32 Piix3PmRead(UINT16 Offset, UINT8 Width);

/* Sleep/shutdown via PIIX3 PM (SLP_TYP 5 = S5 = power off). */
VOID Piix3Shutdown(VOID);
VOID Piix3Sleep(UINT8 SlpTyp);

/* PIRQ routing — set IRQ for a given PIRQ pin (0..3). */
INT Piix3SetPirqRoute(UINT8 PirqPin, UINT8 Irq);
INT Piix3GetPirqRoute(UINT8 PirqPin, UINT8 *OutIrq);

/* SysDevice integration */
SysDevice *Piix3GetIsaDevice(VOID);
SysDevice *Piix3GetIdeDevice(VOID);
SysDevice *Piix3GetUsbDevice(VOID);
SysDevice *Piix3GetPmDevice(VOID);