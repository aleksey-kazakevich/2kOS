#pragma once

#include <Usb/Usb.h>
#include <Types.h>

/* ==========================================================================
 * USB HID Class Constants
 * ======================================================================= */
#define HID_CLASS                   0x03
#define HID_SUBCLASS_BOOT           0x01
#define HID_PROTOCOL_MOUSE          0x02
#define HID_PROTOCOL_KEYBOARD       0x01

#define HID_DT_HID                  0x21
#define HID_DT_REPORT               0x22
#define HID_DT_PHYSICAL             0x23

#define HID_REQ_GET_REPORT          0x01
#define HID_REQ_GET_IDLE            0x02
#define HID_REQ_GET_PROTOCOL        0x03
#define HID_REQ_SET_REPORT          0x09
#define HID_REQ_SET_IDLE            0x0A
#define HID_REQ_SET_PROTOCOL        0x0B

/* Item types (short items) */
#define HID_ITEM_TYPE_MAIN          0
#define HID_ITEM_TYPE_GLOBAL        1
#define HID_ITEM_TYPE_LOCAL         2

/* Main item tags */
#define HID_MAIN_INPUT              8
#define HID_MAIN_OUTPUT             9
#define HID_MAIN_FEATURE            10
#define HID_MAIN_COLLECTION         11
#define HID_MAIN_END_COLLECTION     12

/* Input/Output/Feature flags (bit positions) */
#define HID_FLAG_CONSTANT           (1u << 0)
#define HID_FLAG_VARIABLE           (1u << 1)
#define HID_FLAG_RELATIVE           (1u << 2)
#define HID_FLAG_WRAP               (1u << 3)
#define HID_FLAG_NON_LINEAR         (1u << 4)
#define HID_FLAG_NO_PREFERRED       (1u << 5)
#define HID_FLAG_NULL_STATE         (1u << 6)
#define HID_FLAG_VOLATILE           (1u << 7)
#define HID_FLAG_BUFFERED_BYTES     (1u << 8)

/* Global item tags */
#define HID_GLOBAL_USAGE_PAGE       0
#define HID_GLOBAL_LOGICAL_MIN      1
#define HID_GLOBAL_LOGICAL_MAX      2
#define HID_GLOBAL_PHYSICAL_MIN     3
#define HID_GLOBAL_PHYSICAL_MAX     4
#define HID_GLOBAL_UNIT_EXPONENT    5
#define HID_GLOBAL_UNIT             6
#define HID_GLOBAL_REPORT_SIZE      7
#define HID_GLOBAL_REPORT_ID        8
#define HID_GLOBAL_REPORT_COUNT     9
#define HID_GLOBAL_PUSH             10
#define HID_GLOBAL_POP              11

/* Local item tags */
#define HID_LOCAL_USAGE             0
#define HID_LOCAL_USAGE_MIN         1
#define HID_LOCAL_USAGE_MAX         2

/* Usage Pages */
#define HID_USAGE_PAGE_UNDEFINED    0x00
#define HID_USAGE_PAGE_GENERIC      0x01
#define HID_USAGE_PAGE_SIMULATION   0x02
#define HID_USAGE_PAGE_KEYBOARD     0x07
#define HID_USAGE_PAGE_LED          0x08
#define HID_USAGE_PAGE_BUTTON       0x09
#define HID_USAGE_PAGE_CONSUMER     0x0C

/* Generic Desktop Usages */
#define HID_USAGE_POINTER           0x01
#define HID_USAGE_MOUSE             0x02
#define HID_USAGE_X                 0x30
#define HID_USAGE_Y                 0x31
#define HID_USAGE_Z                 0x32
#define HID_USAGE_WHEEL             0x38

/* Limits */
#define HID_MAX_FIELDS              64
#define HID_MAX_LOCAL_USAGES        16
#define HID_MAX_PUSH_POP            8
#define HID_MAX_REPORT_IDS          4

typedef struct {
    UINT16 UsagePage;
    UINT16 Usage;
    INT32  LogicalMin;
    INT32  LogicalMax;
    UINT8  ReportSize;      /* bits per element */
    UINT8  ReportCount;     /* 1 for Variable, N for Array */
    UINT16 BitOffset;       /* bits from start of report (after Report ID byte if present) */
    UINT8  ReportId;        /* 0 if no Report ID in descriptor */
    UINT8  ReportType;      /* 1=Input, 2=Output, 3=Feature */
    UINT8  Flags;
} HidField;

#define HID_FIELD_IS_CONSTANT     (1u << 0)
#define HID_FIELD_IS_VARIABLE     (1u << 1)
#define HID_FIELD_IS_RELATIVE     (1u << 2)
#define HID_FIELD_HAS_NULL_STATE  (1u << 3)
#define HID_FIELD_IS_ARRAY        (1u << 4)

/* ==========================================================================
 * Parsed report descriptor
 * ======================================================================= */
typedef struct {
    HidField Fields[HID_MAX_FIELDS];
    UINT8    FieldCount;
    UINT16   ReportSizeBits;      /* total size in bits */
    UINT16   ReportSizeBytes;     /* total size in bytes (rounded up) */
    BOOL     HasReportId;
    UINT8    MaxReportId;

    /* Quick access for mouse */
    BOOL     HasX;
    BOOL     HasY;
    BOOL     HasButtons;
    BOOL     HasWheel;
    BOOL     IsAbsolute;          /* TRUE for tablet, FALSE for mouse */
    INT32    XMin, XMax;
    INT32    YMin, YMax;
    UINT8    ButtonCount;
    UINT8    XFieldIdx;
    UINT8    YFieldIdx;
    UINT8    WheelFieldIdx;
    UINT8    ButtonFieldIdx;
} HidReportDesc;

/* ==========================================================================
 * HID Mouse device state
 * ======================================================================= */
typedef struct {
    UsbDevice    *Dev;
    UsbInterface *Intf;
    UsbEndpoint  *IntInEp;
    UINT32        PipeIn;
    UINT16        MaxPacket;
    UINT8         Interval;
    UINT8         ReportBuf[64];
    HidReportDesc Desc;
    BOOL          Active;
    BOOL          IsAbsolute;
    INT32         LastX;
    INT32         LastY;
    UINT8         LastButtons;
    SpinLock      Lock;
    Urb          *IrqUrb;
} HidMouse;

#define HID_MOUSE_MAX  4

/* ==========================================================================
 * HID Quirks
 * ======================================================================= */
#define HID_QUIRK_ALWAYS_RELATIVE   (1u << 0)
#define HID_QUIRK_ALWAYS_ABSOLUTE   (1u << 1)
#define HID_QUIRK_NO_INIT_REPORTS   (1u << 2)

typedef struct {
    UINT16 VendorId;
    UINT16 ProductId;   /* 0xFFFF = any product from this manufacturer */
    UINT32 Quirks;
} HidQuirkEntry;


/* ==========================================================================
 * Public API
 * ======================================================================= */
INT   UsbHidMouseInit(VOID);
VOID  UsbHidMousePollAll(VOID);

/* Parser + extractor */
INT   HidParseReportDescriptor(CONST UINT8 *Data, UINT32 Len, HidReportDesc *Out);
INT32 HidExtractField(CONST UINT8 *Report, UINT32 ReportLen, CONST HidField *F);

UINT32 HidLookupQuirks(UINT16 Vid, UINT16 Pid);