#pragma once

#include <SpinLock.h>
#include <Usb/Usb.h>
#include <Types.h>

/* wHubCharacteristics bits */
#define HUB_CHAR_LPSM_MASK      0x0003  /* Logical Power Switching Mode */
#define HUB_CHAR_LPSM_GANGED    0x0000
#define HUB_CHAR_LPSM_INDIV     0x0001
#define HUB_CHAR_COMPOUND       0x0004  /* hub is part of a compound device */
#define HUB_CHAR_OCPM_MASK      0x0018  /* Over-Current Protection Mode */
#define HUB_CHAR_OCPM_GLOBAL    0x0000
#define HUB_CHAR_OCPM_INDIV     0x0008
#define HUB_CHAR_TTTT_MASK      0x0060  /* Think Time (in 8 FS bit times) */
#define HUB_CHAR_TTTT_8         0x0000
#define HUB_CHAR_TTTT_16        0x0020
#define HUB_CHAR_TTTT_24        0x0040
#define HUB_CHAR_TTTT_32        0x0060
#define HUB_CHAR_INDICATORS     0x0080  /* port indicators supported */

/* ==========================================================================
 * Hub port change bits (status word, high 16 bits)
 *
 * These are the "C_xxx" bits that must be cleared via CLEAR_FEATURE
 * after the host has observed the change. Defined here because Usb.h
 * only has the feature-selector constants.
 * ======================================================================= */
#define USB_PORT_STAT_C_CONNECTION   (1U << 16)
#define USB_PORT_STAT_C_ENABLE       (1U << 17)
#define USB_PORT_STAT_C_SUSPEND      (1U << 18)
#define USB_PORT_STAT_C_OVERCURRENT  (1U << 19)
#define USB_PORT_STAT_C_RESET        (1U << 20)
#define USB_PORT_STAT_C_MASK         0x001F0000U  /* all C_xxx bits */

/* ==========================================================================
 * Hub state (per hub device)
 *
 * Allocated by HubProbe and stored in UsbDevice->DriverPriv.
 * The HCD-specific port status is kept here as a shadow so that
 * HubPoll can detect changes without querying the device every tick.
 * ======================================================================= */
typedef struct {
    UsbDevice *Dev;
    UINT8      NumPorts;
    UINT32     PortStatus[USB_MAXCHILDREN];
    UINT64     LastPollMs;
} UsbHub;

/* ==========================================================================
 * Public API — lifecycle
 * ======================================================================= */

/*
 * UsbHubInit — register the hub class driver with the USB core.
 *
 * Call once, after UsbInit(). The hub driver will automatically
 * bind to any device with bDeviceClass == USB_CLASS_HUB (0x09),
 * either at the device level or at interface level.
 *
 * Returns SUCCESS or an error code.
 */
INT  UsbHubInit(VOID);

/*
 * UsbHubPollAll — poll every registered hub for port status changes.
 *
 * This is the entry point called by the timer subscriber (or by the
 * HCD's RHSC interrupt handler). For each hub it:
 *   - reads GET_PORT_STATUS on every port,
 *   - detects connect/disconnect by diffing against PortStatus[],
 *   - on connect: debounces, resets the port, enumerates the device,
 *   - on disconnect: unbinds the driver and frees the UsbDevice.
 *
 * Safe to call from any context (task or timer callback).
 */
VOID UsbHubPollAll(VOID);

/* ==========================================================================
 * Internal API — port control
 *
 * These are used by HubPoll and by HCD root-hub emulation. They
 * send class-specific requests to the hub via UsbControlMsg.
 * ======================================================================= */

/*
 * Read the 4-byte port status + change word.
 * Status is returned in host byte order (little-endian on x86).
 */
INT UsbHubGetStatus(UsbHub *Hub, UINT8 Port, UINT32 *StatusOut);

/*
 * SET_FEATURE on a port (e.g. PORT_POWER, PORT_RESET).
 */
INT UsbHubSetFeature(UsbHub *Hub, UINT8 Port, UINT16 Feature);

/*
 * CLEAR_FEATURE on a port (used to ack C_xxx change bits).
 */
INT UsbHubClearFeature(UsbHub *Hub, UINT8 Port, UINT16 Feature);

/*
 * Reset a port and wait for the device to become enabled.
 * Times out after 200 ms. Returns SUCCESS or TIMEOUT.
 */
INT UsbHubPortReset(UsbHub *Hub, UINT8 Port);

/*
 * Read the hub descriptor into *Desc.
 * The caller must provide a buffer of at least sizeof(UsbHubDesc).
 */
INT UsbHubReadDescriptor(UsbDevice *Dev, UsbHubDesc *Desc);

/* ==========================================================================
 * Internal API — device attach/detach
 * ======================================================================= */

/*
 * Handle a newly connected device on Hub->Port.
 * Called by HubPoll after a successful port reset.
 * Allocates a UsbDevice, enumerates it, and probes class drivers.
 */
INT UsbHubAttachDevice(UsbHub *Hub, UINT8 Port, UINT8 Speed);

/*
 * Handle a disconnected device on Hub->Port.
 * Finds the UsbDevice by (ParentHub, Port), unbinds its driver,
 * and frees it.
 */
VOID UsbHubDetachDevice(UsbHub *Hub, UINT8 Port);

/* ==========================================================================
 * Hub driver callbacks (used by the USB core's driver matching)
 * ======================================================================= */

/*
 * UsbHubProbe — called by the USB core when a device with class 0x09
 * is enumerated. Allocates a UsbHub, reads the descriptor, powers on
 * the ports, and does an initial scan.
 *
 * Returns SUCCESS on bind, or a negative error code.
 */
INT UsbHubProbe(UsbDevice *Dev, UsbInterface *Intf);

/*
 * UsbHubDisconnect — called when the hub itself is removed.
 * Frees the UsbHub state.
 */
VOID UsbHubDisconnect(UsbDevice *Dev, UsbInterface *Intf);

/* ==========================================================================
 * Diagnostics
 * ======================================================================= */

/*
 * Dump the state of all registered hubs to stdout.
 * Useful for the `sysdev tree` command and for debugging hotplug.
 */
VOID UsbHubDumpAll(VOID);