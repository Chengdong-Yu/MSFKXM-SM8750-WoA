/*
 * haotiantouch.c - Windows 11 ARM64 HID Multi-Touch Minidriver for Xiaomi 15 Pro (haotian)
 *
 * Target Hardware (verified from live_fdt.dtb, pinctrl-sun.ko, cmd-db, RpmhDxe.efi, synaptics_tcm2.ko):
 *   - Touch IC   : Synaptics S3910P (S3910VA0A0-15.20), TouchComm v1 over SPI Mode 0
 *   - Resolution : 1440 x 3200 (0..1439 x 0..3199), 10 simultaneous contacts
 *   - Power      : AVDD via TLMM GPIO 114 (active-high), IOVDD 1.8V via RPMh VRM ldob12 (0x40B00)
 *   - Signals    : TLMM GPIO 32 (MISO), 33 (MOSI), 34 (SCLK), 35 (CS_N), 161 (RESET_N), 162 (ATTN_N)
 *
 * Architecture:
 *   - Native WDM HID Minidriver registered via HidRegisterMinidriver (hidclass.sys)
 *   - Self-contained TLMM SPI Mode 0 transport bypasses QUP1_SE0 GPI-only firmware / SMMU constraints
 *   - Windows 11 10-finger Parallel Multi-Touch HID Digitizer with THQA device certification blob
 */

#include "haotiantouch.h"

/* =========================================================================
 * Freestanding Memory Helpers
 * ========================================================================= */

static void HtnMemZero(void *dst, SIZE_T len) {
    volatile UCHAR *p = (volatile UCHAR *)dst;
    for (SIZE_T i = 0; i < len; i++) {
        p[i] = 0;
    }
}

static void HtnMemCopy(void *dst, const void *src, SIZE_T len) {
    UCHAR *d = (UCHAR *)dst;
    const UCHAR *s = (const UCHAR *)src;
    for (SIZE_T i = 0; i < len; i++) {
        d[i] = s[i];
    }
}

static void HtnSleepMs(ULONG ms) {
    LARGE_INTEGER interval;
    interval.QuadPart = -((LONGLONG)ms * 10000LL);
    KeDelayExecutionThread(KernelMode, FALSE, &interval);
}

static void HtnSleepUs(ULONG us) {
    LARGE_INTEGER interval;
    interval.QuadPart = -((LONGLONG)us * 10LL);
    KeDelayExecutionThread(KernelMode, FALSE, &interval);
}

/* =========================================================================
 * MMIO & ARM64 Memory Barriers
 * ========================================================================= */

static inline void HtnDmb(void) {
    __asm__ __volatile__("dmb sy" ::: "memory");
}

static inline uint32_t MmioRead32(volatile uint8_t *base, ULONG off) {
    uint32_t val = *(volatile uint32_t *)(base + off);
    __asm__ __volatile__("dmb ld" ::: "memory");
    return val;
}

static inline void MmioWrite32(volatile uint8_t *base, ULONG off, uint32_t val) {
    __asm__ __volatile__("dmb st" ::: "memory");
    *(volatile uint32_t *)(base + off) = val;
}

/* Fast spin-delay for TLMM SPI half-clock (~150-250 ns -> ~2-3 MHz SCLK) */
static inline void HtnSpiHalfCycleDelay(void) {
    for (volatile int i = 0; i < 6; i++) {
        __asm__ __volatile__("yield");
    }
}

/* =========================================================================
 * Registry Telemetry Helper (HKLM\SYSTEM\CurrentControlSet\Services\haotiantouch\Debug)
 * ========================================================================= */

static void HtnWriteDebugDword(const WCHAR *valueName, ULONG val) {
    UNICODE_STRING keyPath;
    UNICODE_STRING valStr;
    OBJECT_ATTRIBUTES oa;
    HANDLE hKey = NULL;
    ULONG disp = 0;

    static const WCHAR kDebugPath[] =
        L"\\Registry\\Machine\\SYSTEM\\CurrentControlSet\\Services\\haotiantouch\\Debug";

    RtlInitUnicodeString(&keyPath, kDebugPath);
    HtnMemZero(&oa, sizeof(oa));
    oa.Length     = sizeof(oa);
    oa.ObjectName = &keyPath;
    oa.Attributes = OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE;

    if (!NT_SUCCESS(ZwCreateKey(&hKey, KEY_ALL_ACCESS, &oa, 0, NULL, REG_OPTION_NON_VOLATILE, &disp))) {
        return;
    }

    RtlInitUnicodeString(&valStr, valueName);
    ZwSetValueKey(hKey, &valStr, 0, REG_DWORD, &val, sizeof(val));
    ZwClose(hKey);
}

static void HtnFlushTelemetry(PHAOTIAN_TOUCH_EXT ext) {
    HtnWriteDebugDword(L"InitStage",         ext->InitStage);
    HtnWriteDebugDword(L"RpmhStatus",        ext->RpmhStatus);
    HtnWriteDebugDword(L"IdentifyOk",        ext->IdentifyOk);
    HtnWriteDebugDword(L"AppInfoOk",         ext->AppInfoOk);
    HtnWriteDebugDword(L"ExitSleepOk",       ext->ExitSleepOk);
    HtnWriteDebugDword(L"DynCfgOk",          ext->DynCfgOk);
    HtnWriteDebugDword(L"TcmFwMode",         ext->TcmFwMode);
    HtnWriteDebugDword(L"TcmBuildId",        ext->TcmBuildId);
    HtnWriteDebugDword(L"MaxX",              ext->MaxX);
    HtnWriteDebugDword(L"MaxY",              ext->MaxY);
    HtnWriteDebugDword(L"TouchConfigLen",    ext->TouchConfigLen);
    HtnWriteDebugDword(L"TouchConfig0",      ext->TouchConfig0);
    HtnWriteDebugDword(L"TouchConfig1",      ext->TouchConfig1);
    HtnWriteDebugDword(L"TouchConfig2",      ext->TouchConfig2);
    HtnWriteDebugDword(L"TouchConfig3",      ext->TouchConfig3);
    HtnWriteDebugDword(L"TouchReportCount",  ext->TouchReportCount);
    HtnWriteDebugDword(L"IrpCompletedCount", ext->IrpCompletedCount);
    HtnWriteDebugDword(L"LastX",             ext->LastX);
    HtnWriteDebugDword(L"LastY",             ext->LastY);
    HtnWriteDebugDword(L"LastContacts",      ext->LastContacts);
    HtnWriteDebugDword(L"Gpio32CtlInit",     ext->Gpio32CtlInit);
    HtnWriteDebugDword(L"AttnLevelInit",     ext->AttnLevelInit);
    HtnWriteDebugDword(L"FirstSpiHdr",       ext->FirstSpiHdr);
    HtnWriteDebugDword(L"ContSpiHdr",        ext->ContSpiHdr);
    HtnWriteDebugDword(L"TcmHasCrc",         ext->TcmHasCrc ? 1u : 0u);
    HtnWriteDebugDword(L"LastCmdFail",       ext->LastCmdFail);
    HtnWriteDebugDword(L"RawAttnCount",      ext->RawAttnCount);
    HtnWriteDebugDword(L"RawTouchPktCount",  ext->RawTouchPktCount);
    HtnWriteDebugDword(L"LastReportHdr",     ext->LastReportHdr);
    HtnWriteDebugDword(L"RawTouch0",         ext->RawTouch0);
    HtnWriteDebugDword(L"RawTouch1",         ext->RawTouch1);
    HtnWriteDebugDword(L"ReadIrpCount",      (ULONG)__atomic_load_n(&ext->ReadIrpCount, __ATOMIC_RELAXED));
    HtnWriteDebugDword(L"FeatureIrpCount",   (ULONG)__atomic_load_n(&ext->FeatureIrpCount, __ATOMIC_RELAXED));
    HtnWriteDebugDword(L"LastFeatureId",     (ULONG)__atomic_load_n(&ext->LastFeatureId, __ATOMIC_RELAXED));
    HtnWriteDebugDword(L"IoctlMask",         (ULONG)__atomic_load_n(&ext->IoctlMask, __ATOMIC_RELAXED));
}

/* =========================================================================
 * Windows 11 10-Finger Parallel Multi-Touch HID Report Descriptor
 * Strictly conforms to Microsoft WHLK Windows 10/11 Precision Touch Screen
 * specification with explicit global Unit / Physical reset on every finger
 * and before Contact Count to prevent global-item leakage across collections.
 * ========================================================================= */

#define FINGER_COLLECTION_BYTES \
    0x05, 0x0D,                   /* Usage Page (Digitizers) */ \
    0x09, 0x22,                   /* Usage (Finger) */ \
    0xA1, 0x02,                   /* Collection (Logical) */ \
    0x55, 0x00,                   /*   Unit Exponent (0) */ \
    0x65, 0x00,                   /*   Unit (None) */ \
    0x35, 0x00,                   /*   Physical Minimum (0) */ \
    0x45, 0x00,                   /*   Physical Maximum (0) */ \
    0x09, 0x42,                   /*   Usage (Tip Switch) */ \
    0x15, 0x00,                   /*   Logical Minimum (0) */ \
    0x25, 0x01,                   /*   Logical Maximum (1) */ \
    0x75, 0x01,                   /*   Report Size (1) */ \
    0x95, 0x01,                   /*   Report Count (1) */ \
    0x81, 0x02,                   /*   Input (Data, Var, Abs) */ \
    0x95, 0x07,                   /*   Report Count (7) */ \
    0x81, 0x03,                   /*   Input (Const, Var, Abs) - 7-bit pad */ \
    0x75, 0x08,                   /*   Report Size (8) */ \
    0x09, 0x51,                   /*   Usage (Contact Identifier) */ \
    0x15, 0x00,                   /*   Logical Minimum (0) */ \
    0x26, 0xFF, 0x00,             /*   Logical Maximum (255) */ \
    0x95, 0x01,                   /*   Report Count (1) */ \
    0x81, 0x02,                   /*   Input (Data, Var, Abs) */ \
    0x05, 0x01,                   /*   Usage Page (Generic Desktop) */ \
    0x15, 0x00,                   /*   Logical Minimum (0) */ \
    0x26, 0x9F, 0x05,             /*   Logical Maximum (1439 = 0x059F) */ \
    0x75, 0x10,                   /*   Report Size (16) */ \
    0x55, 0x0E,                   /*   Unit Exponent (-2: 0.01 cm = 0.1 mm) */ \
    0x65, 0x11,                   /*   Unit (SI Linear: cm) */ \
    0x09, 0x30,                   /*   Usage (X) */ \
    0x35, 0x00,                   /*   Physical Minimum (0) */ \
    0x46, 0xBC, 0x02,             /*   Physical Maximum (700 = 70.0 mm) */ \
    0x81, 0x02,                   /*   Input (Data, Var, Abs) */ \
    0x26, 0x7F, 0x0C,             /*   Logical Maximum (3199 = 0x0C7F) */ \
    0x46, 0x13, 0x06,             /*   Physical Maximum (1555 = 155.5 mm) */ \
    0x09, 0x31,                   /*   Usage (Y) */ \
    0x81, 0x02,                   /*   Input (Data, Var, Abs) */ \
    0xC0                          /* End Collection (Finger) */

static const UCHAR g_HidReportDescriptor[] = {
    0x05, 0x0D,                   /* Usage Page (Digitizers) */
    0x09, 0x04,                   /* Usage (Touch Screen) */
    0xA1, 0x01,                   /* Collection (Application) */
    0x85, REPORTID_TOUCH,         /*   Report ID (1) */

    /* 10 Parallel Finger Logical Collections (6 bytes each = 60 bytes) */
    FINGER_COLLECTION_BYTES,
    FINGER_COLLECTION_BYTES,
    FINGER_COLLECTION_BYTES,
    FINGER_COLLECTION_BYTES,
    FINGER_COLLECTION_BYTES,
    FINGER_COLLECTION_BYTES,
    FINGER_COLLECTION_BYTES,
    FINGER_COLLECTION_BYTES,
    FINGER_COLLECTION_BYTES,
    FINGER_COLLECTION_BYTES,

    /* Scan Time (16-bit, 100 us ticks) */
    0x05, 0x0D,                   /*   Usage Page (Digitizers) */
    0x55, 0x0C,                   /*   Unit Exponent (-4: 100 us) */
    0x66, 0x01, 0x10,             /*   Unit (SI Time: s) */
    0x35, 0x00,                   /*   Physical Minimum (0) */
    0x47, 0xFF, 0xFF, 0x00, 0x00, /*   Physical Maximum (65535) */
    0x15, 0x00,                   /*   Logical Minimum (0) */
    0x27, 0xFF, 0xFF, 0x00, 0x00, /*   Logical Maximum (65535) */
    0x75, 0x10,                   /*   Report Size (16) */
    0x95, 0x01,                   /*   Report Count (1) */
    0x09, 0x56,                   /*   Usage (Scan Time) */
    0x81, 0x02,                   /*   Input (Data, Var, Abs) */

    /* Contact Count (8-bit, 0..10) - explicitly reset Physical & Unit globals */
    0x55, 0x00,                   /*   Unit Exponent (0) */
    0x65, 0x00,                   /*   Unit (None) */
    0x35, 0x00,                   /*   Physical Minimum (0) */
    0x45, 0x00,                   /*   Physical Maximum (0) */
    0x15, 0x00,                   /*   Logical Minimum (0) */
    0x25, 0x0A,                   /*   Logical Maximum (10) */
    0x75, 0x08,                   /*   Report Size (8) */
    0x95, 0x01,                   /*   Report Count (1) */
    0x09, 0x54,                   /*   Usage (Contact Count) */
    0x81, 0x02,                   /*   Input (Data, Var, Abs) */

    /* Feature Report 2: Contact Count Maximum (required by Windows Touch) */
    0x85, REPORTID_MAX_COUNT,     /*   Report ID (2) */
    0x09, 0x55,                   /*   Usage (Contact Count Maximum) */
    0x15, 0x00,                   /*   Logical Minimum (0) */
    0x25, 0x0A,                   /*   Logical Maximum (10) */
    0x75, 0x08,                   /*   Report Size (8) */
    0x95, 0x01,                   /*   Report Count (1) */
    0xB1, 0x02,                   /*   Feature (Data, Var, Abs) */

    /* Feature Report 3: Microsoft THQA Device Certification Blob (256 bytes) */
    0x85, REPORTID_THQA_CERT,     /*   Report ID (3) */
    0x06, 0x00, 0xFF,             /*   Usage Page (Vendor Defined 0xFF00) */
    0x09, 0xC5,                   /*   Usage (0xC5 - Device Certification Status) */
    0x15, 0x00,                   /*   Logical Minimum (0) */
    0x26, 0xFF, 0x00,             /*   Logical Maximum (255) */
    0x75, 0x08,                   /*   Report Size (8) */
    0x96, 0x00, 0x01,             /*   Report Count (256) */
    0xB1, 0x02,                   /*   Feature (Data, Var, Abs) */

    0xC0                          /* End Collection (Touch Screen) */
};

/* Standard Microsoft Windows 10/11 THQA certification blob (enables full multi-touch gestures) */
static const UCHAR g_ThqaCertBlob[256] = {
    0xFC, 0x28, 0xFE, 0x84, 0x40, 0xCB, 0x9A, 0x87,
    0x0D, 0xBE, 0x57, 0x3C, 0xB6, 0x70, 0x09, 0x88,
    0x07, 0x97, 0x2D, 0x2B, 0xE3, 0x38, 0x34, 0xB6,
    0x6C, 0xED, 0xB0, 0xF7, 0xE5, 0x9C, 0xF6, 0xC2,
    0x2E, 0x84, 0x1B, 0xE8, 0xB4, 0x51, 0x78, 0x43,
    0x1F, 0x28, 0x4B, 0x7C, 0x2D, 0x53, 0xAF, 0xFC,
    0x47, 0x70, 0x1B, 0x59, 0x6F, 0x74, 0x43, 0xC4,
    0xF3, 0x47, 0x18, 0x53, 0x1A, 0xA2, 0xA1, 0x71,
    0xC7, 0x95, 0x0E, 0x31, 0x55, 0x21, 0xD3, 0xB5,
    0x1E, 0xE9, 0x0C, 0xBA, 0xEC, 0xB8, 0x89, 0x19,
    0x3E, 0xB3, 0xAF, 0x75, 0x81, 0x9D, 0x53, 0xB9,
    0x41, 0x57, 0xF4, 0x6D, 0x39, 0x25, 0x29, 0x7C,
    0x87, 0xD9, 0xB4, 0x98, 0x45, 0x7D, 0xA7, 0x26,
    0x9C, 0x65, 0x3B, 0x85, 0x68, 0x89, 0xD7, 0x3B,
    0xBD, 0xFF, 0x14, 0x67, 0xF2, 0x2B, 0xF0, 0x2A,
    0x41, 0x54, 0xF0, 0xFD, 0x2C, 0x66, 0x7C, 0xF8,
    0xC0, 0x8F, 0x33, 0x13, 0x03, 0xF1, 0xD3, 0xC1,
    0x0B, 0x89, 0xD9, 0x1B, 0x62, 0xCD, 0x51, 0xB7,
    0x80, 0xB8, 0xAF, 0x3A, 0x10, 0xC1, 0x8A, 0x5B,
    0xE8, 0x8A, 0x56, 0xF0, 0x8C, 0xAA, 0xFA, 0x35,
    0xE9, 0x42, 0xC4, 0xD8, 0x55, 0xC3, 0x38, 0xCC,
    0x2B, 0x53, 0x5C, 0x69, 0x52, 0xD5, 0xC8, 0x73,
    0x02, 0x38, 0x7C, 0x73, 0xB6, 0x41, 0xE7, 0xFF,
    0x05, 0xD8, 0x2B, 0x79, 0x9A, 0xE2, 0x34, 0x60,
    0x8F, 0xA3, 0x32, 0x1F, 0x09, 0x78, 0x62, 0xBC,
    0x80, 0xE3, 0x0F, 0xBD, 0x65, 0x20, 0x08, 0x13,
    0xC1, 0xE2, 0xEE, 0x53, 0x2D, 0x86, 0x7E, 0xA7,
    0x5A, 0xC5, 0xD3, 0x7D, 0x98, 0xBE, 0x31, 0x48,
    0x1F, 0xFB, 0xDA, 0xAF, 0xA2, 0xA8, 0x6A, 0x89,
    0xD6, 0xBF, 0xF2, 0xD3, 0x32, 0x2A, 0x9A, 0xE4,
    0xCF, 0x17, 0xB7, 0xB8, 0xF4, 0xE1, 0x33, 0x08,
    0x24, 0x8B, 0xC4, 0x43, 0xA5, 0xE5, 0x24, 0xC2
};

/* =========================================================================
 * SM8750 RPMh VRM Power Control (pm_humu_l12 = 1.8V IOVDD)
 * Uses APPS RSC DRV2 Active-Only TCS 3 (exact register offsets from RpmhDxe.efi).
 * ========================================================================= */

static ULONG HtnRpmhEnableLdoB12(PHAOTIAN_TOUCH_EXT ext) {
    if (!ext->RscBase) {
        return 1;
    }

    const ULONG tcs = RSC_ACTIVE_TCS_ID;
    ULONG timeout;

    /* Wait for TCS 3 idle (STATUS bit 0 == 1) */
    for (timeout = 0; timeout < 10000; timeout++) {
        if ((MmioRead32(ext->RscBase, RSC_TCS_STATUS(tcs)) & 1u) != 0) {
            break;
        }
        HtnSleepUs(10);
    }
    if (timeout >= 10000) {
        return 2;
    }

    /* Disable commands and switch TCS 3 into Active Mode Controller (AMC) mode */
    MmioWrite32(ext->RscBase, RSC_TCS_CMD_ENABLE(tcs), 0u);
    MmioWrite32(ext->RscBase, RSC_TCS_CONTROL(tcs), RSC_CTL_AMC_MODE_EN);
    MmioWrite32(ext->RscBase, RSC_TCS_WAIT_CMPL(tcs), 0x7u);

    /* Cmd 0: Voltage = 1800 mV, Cmd 1: Mode = 7 (PMIC5 HPM), Cmd 2: Enable = 1 */
    static const struct { ULONG addr; ULONG data; } kCmds[3] = {
        { VRM_ADDR_LDOB12_VOLT, 1800u },
        { VRM_ADDR_LDOB12_MODE, 7u    },
        { VRM_ADDR_LDOB12_EN,   1u    },
    };
    for (ULONG c = 0; c < 3; c++) {
        MmioWrite32(ext->RscBase, RSC_TCS_CMD_MSGID(tcs, c), RSC_MSGID_WRITE_RESP_8B);
        MmioWrite32(ext->RscBase, RSC_TCS_CMD_ADDR(tcs, c),  kCmds[c].addr);
        MmioWrite32(ext->RscBase, RSC_TCS_CMD_DATA(tcs, c),  kCmds[c].data);
    }

    /* Clear stale IRQ, enable all 3 commands, and pulse AMC_MODE_TRIGGER */
    MmioWrite32(ext->RscBase, RSC_DRV_IRQ_CLEAR, (1u << tcs));
    MmioWrite32(ext->RscBase, RSC_TCS_CMD_ENABLE(tcs), 0x7u);
    MmioWrite32(ext->RscBase, RSC_TCS_CONTROL(tcs), RSC_CTL_AMC_MODE_EN);
    MmioWrite32(ext->RscBase, RSC_TCS_CONTROL(tcs), RSC_CTL_AMC_MODE_EN | RSC_CTL_AMC_MODE_TRIGGER);
    HtnDmb();

    for (timeout = 0; timeout < 10000; timeout++) {
        if ((MmioRead32(ext->RscBase, RSC_TCS_STATUS(tcs)) & 1u) != 0) {
            break;
        }
        HtnSleepUs(10);
    }

    MmioWrite32(ext->RscBase, RSC_DRV_IRQ_CLEAR, (1u << tcs));
    return (timeout < 10000) ? 0u : 3u;
}

/* =========================================================================
 * SM8750 TLMM GPIO & Software SPI Mode 0 Engine
 * ========================================================================= */

static inline ULONG TlmmPinOff(ULONG pin) {
    return HAOTIAN_TLMM_TILE_OFF + pin * HAOTIAN_TLMM_PIN_STRIDE;
}

static inline void TlmmWriteCfgPreservingEgpio(PHAOTIAN_TOUCH_EXT ext, ULONG off, uint32_t cfgLow) {
    uint32_t cur = MmioRead32(ext->TlmmBase, off + TLMM_REG_CTL);
    uint32_t upper = cur & ~TLMM_CTL_CFG_MASK;
    if (cur & TLMM_EGPIO_PRESENT) {
        /* Force APPS TLMM ownership on EGPIO-capable pads (e.g. SPI GPIOs 32..35). */
        upper |= TLMM_EGPIO_ENABLE;
    }
    MmioWrite32(ext->TlmmBase, off + TLMM_REG_CTL, upper | (cfgLow & TLMM_CTL_CFG_MASK));
}

static inline void TlmmSetPinOutput(PHAOTIAN_TOUCH_EXT ext, ULONG pin, ULONG drv, BOOLEAN high) {
    ULONG off = TlmmPinOff(pin);
    MmioWrite32(ext->TlmmBase, off + TLMM_REG_IO, high ? TLMM_IO_OUT_BIT : 0u);
    TlmmWriteCfgPreservingEgpio(ext, off, TLMM_PULL_NONE | TLMM_FUNC_GPIO | drv | TLMM_OE);
}

static inline void TlmmSetPinInput(PHAOTIAN_TOUCH_EXT ext, ULONG pin, ULONG pull) {
    ULONG off = TlmmPinOff(pin);
    TlmmWriteCfgPreservingEgpio(ext, off, pull | TLMM_FUNC_GPIO | TLMM_DRV_2MA);
}

static inline void TlmmWritePin(PHAOTIAN_TOUCH_EXT ext, ULONG pin, BOOLEAN high) {
    *(volatile uint32_t *)(ext->TlmmBase + TlmmPinOff(pin) + TLMM_REG_IO) =
        high ? TLMM_IO_OUT_BIT : 0u;
}

static inline BOOLEAN TlmmReadPin(PHAOTIAN_TOUCH_EXT ext, ULONG pin) {
    uint32_t v = *(volatile uint32_t *)(ext->TlmmBase + TlmmPinOff(pin) + TLMM_REG_IO);
    return (v & TLMM_IO_IN_BIT) ? TRUE : FALSE;
}

static void HtnTlmmInitAndReset(PHAOTIAN_TOUCH_EXT ext) {
    /* 1. Enable IOVDD 1.8V via RPMh VRM ldob12 */
    ext->RpmhStatus = HtnRpmhEnableLdoB12(ext);
    HtnSleepMs(5);

    /* 2. Configure SPI GPIOs as Mode 0 (CS=HIGH, SCLK=LOW, MOSI=LOW, MISO=IN) */
    TlmmSetPinInput(ext,  PIN_SPI_MISO, TLMM_PULL_DOWN);
    TlmmSetPinOutput(ext, PIN_SPI_MOSI, TLMM_DRV_6MA, FALSE);
    TlmmSetPinOutput(ext, PIN_SPI_SCLK, TLMM_DRV_6MA, FALSE);
    TlmmSetPinOutput(ext, PIN_SPI_CS,   TLMM_DRV_6MA, TRUE);

    /* 3. Configure ATTN input (active-low, no pull per live_fdt.dtb) */
    TlmmSetPinInput(ext,  PIN_TOUCH_ATTN, TLMM_PULL_NONE);

    /* 4. Hold RESET low, enable AVDD (GPIO 114 high), wait power-delay-ms=50 */
    TlmmSetPinOutput(ext, PIN_TOUCH_RESET,   TLMM_DRV_2MA, FALSE);
    TlmmSetPinOutput(ext, PIN_TOUCH_AVDD_EN, TLMM_DRV_2MA, TRUE);
    HtnSleepMs(50);

    /* 5. Pulse RESET low 10 ms -> high, wait reset-delay-ms=200 (from live_fdt.dtb) */
    TlmmWritePin(ext, PIN_TOUCH_RESET, FALSE);
    HtnDmb();
    HtnSleepMs(10);
    TlmmWritePin(ext, PIN_TOUCH_RESET, TRUE);
    HtnDmb();
    HtnSleepMs(200);

    ext->Gpio32CtlInit = MmioRead32(ext->TlmmBase, TlmmPinOff(PIN_SPI_MISO) + TLMM_REG_CTL);
    ext->AttnLevelInit = TlmmReadPin(ext, PIN_TOUCH_ATTN) ? 1u : 0u;
}

/* Full-duplex SPI Mode 0 (CPOL=0, CPHA=0), MSB first */
static void HtnSpiXfer(PHAOTIAN_TOUCH_EXT ext, const UCHAR *tx, UCHAR *rx, ULONG len) {
    volatile uint32_t *mosiIo = (volatile uint32_t *)(ext->TlmmBase + TlmmPinOff(PIN_SPI_MOSI) + TLMM_REG_IO);
    volatile uint32_t *sclkIo = (volatile uint32_t *)(ext->TlmmBase + TlmmPinOff(PIN_SPI_SCLK) + TLMM_REG_IO);
    volatile uint32_t *csIo   = (volatile uint32_t *)(ext->TlmmBase + TlmmPinOff(PIN_SPI_CS)   + TLMM_REG_IO);
    volatile uint32_t *misoIo = (volatile uint32_t *)(ext->TlmmBase + TlmmPinOff(PIN_SPI_MISO) + TLMM_REG_IO);

    *sclkIo = 0u;
    HtnDmb();
    *csIo = 0u; /* Assert CS_N low */
    HtnDmb();
    HtnSpiHalfCycleDelay();

    for (ULONG i = 0; i < len; i++) {
        /* Synaptics TCM v1 SPI reads must clock 0xFF on MOSI (verified in syna_spi_read). */
        UCHAR outByte = tx ? tx[i] : 0xFFu;
        UCHAR inByte  = 0u;

        for (int bit = 7; bit >= 0; bit--) {
            *mosiIo = ((outByte >> bit) & 1u) ? TLMM_IO_OUT_BIT : 0u;
            HtnSpiHalfCycleDelay();
            *sclkIo = TLMM_IO_OUT_BIT; /* Rising edge: slave latches MOSI, master samples MISO */
            HtnSpiHalfCycleDelay();
            if ((*misoIo) & TLMM_IO_IN_BIT) {
                inByte |= (UCHAR)(1u << bit);
            }
            *sclkIo = 0u;              /* Falling edge: slave shifts next MISO bit */
        }
        if (rx) {
            rx[i] = inByte;
        }
    }

    HtnSpiHalfCycleDelay();
    *csIo   = TLMM_IO_OUT_BIT; /* Deassert CS_N high */
    *mosiIo = TLMM_IO_OUT_BIT;
    HtnDmb();
    for (ULONG d = 0; d < 4; d++) {
        HtnSpiHalfCycleDelay();
    }
}

/* =========================================================================
 * Synaptics TouchComm v1 (TCM v1) Protocol Layer
 * Framing, inter-packet stall (200 us), and CRC-16-CCITT verified against
 * synaptics_tcm2.ko (syna_tcm_v1_detect / syna_tcm_v1_continued_read / write).
 * ========================================================================= */

static USHORT HtnCrc16Ccitt(const UCHAR *data, ULONG len) {
    USHORT crc = 0xFFFFu;
    for (ULONG i = 0; i < len; i++) {
        crc ^= (USHORT)((USHORT)data[i] << 8);
        for (ULONG b = 0; b < 8; b++) {
            if (crc & 0x8000u) {
                crc = (USHORT)((crc << 1) ^ 0x1021u);
            } else {
                crc = (USHORT)(crc << 1);
            }
        }
    }
    return crc;
}

static BOOLEAN HtnTcmReadMessage(
    PHAOTIAN_TOUCH_EXT ext,
    UCHAR *outCode,
    UCHAR *outPayload,
    ULONG  maxPayload,
    ULONG *outLen
) {
    UCHAR hdr[4];
    *outCode = 0xFFu;
    *outLen  = 0u;

    /* Retry header read up to 8 times to sync on 0xA5 marker */
    BOOLEAN gotMarker = FALSE;
    for (ULONG attempt = 0; attempt < 8; attempt++) {
        HtnSpiXfer(ext, NULL, hdr, 4);
        if (ext->FirstSpiHdr == 0u) {
            ext->FirstSpiHdr = (ULONG)hdr[0] | ((ULONG)hdr[1] << 8) |
                               ((ULONG)hdr[2] << 16) | ((ULONG)hdr[3] << 24);
        }
        if (hdr[0] == TCM_V1_MARKER) {
            gotMarker = TRUE;
            break;
        }
        KeStallExecutionProcessor(500);
    }
    if (!gotMarker) {
        return FALSE;
    }

    UCHAR  code = hdr[1];
    USHORT plen = (USHORT)hdr[2] | ((USHORT)hdr[3] << 8);
    *outCode = code;

    if (plen == 0) {
        return TRUE;
    }

    /* Mandatory 200 us turnaround delay before continued read (verified in syna_tcm_v1_continued_read) */
    KeStallExecutionProcessor(250);

    /* TCM v1 continued read:
     *   - Without CRC: [0xA5, 0x03, payload[0..plen-1], 0x5A]  (plen + 3 bytes)
     *   - With CRC16 : [0xA5, 0x03, payload[0..plen-1], 0x5A, crc_lo, crc_hi, extra0, extra1] (plen + 7 bytes)
     * On first packet (before TcmCrcChecked), read plen + 7 and auto-detect via 0x5A5A check. */
    ULONG tailBytes = (!ext->TcmCrcChecked || ext->TcmHasCrc) ? 5u : 1u;
    ULONG readTotal = 2u + (ULONG)plen + tailBytes;
    if (readTotal > sizeof(ext->SpiRxBuf)) {
        /* Drain oversized packet safely in chunks to keep SPI state machine clean */
        ULONG rem = readTotal;
        while (rem > 0) {
            ULONG chunk = (rem > sizeof(ext->SpiRxBuf)) ? sizeof(ext->SpiRxBuf) : rem;
            HtnSpiXfer(ext, NULL, ext->SpiRxBuf, chunk);
            rem -= chunk;
        }
        return FALSE;
    }

    BOOLEAN gotCont = FALSE;
    for (ULONG attempt = 0; attempt < 10; attempt++) {
        HtnSpiXfer(ext, NULL, ext->SpiRxBuf, readTotal);
        if (ext->ContSpiHdr == 0u) {
            ext->ContSpiHdr = (ULONG)ext->SpiRxBuf[0] |
                              ((ULONG)ext->SpiRxBuf[1] << 8) |
                              ((ULONG)ext->SpiRxBuf[2] << 16) |
                              ((ULONG)ext->SpiRxBuf[3] << 24);
        }
        if (ext->SpiRxBuf[0] == TCM_V1_MARKER) {
            gotCont = (ext->SpiRxBuf[1] == TCM_STATUS_CONTINUED_READ) ? TRUE : FALSE;
            break;
        }
        KeStallExecutionProcessor(500);
    }
    if (!gotCont) {
        return FALSE;
    }

    /* Auto-detect CRC16 mode identically to syna_tcm_v1_detect (0x7150..0x7160):
     * bytes right after the 0x5A end marker are 0x5A, 0x5A when CRC is disabled. */
    if (!ext->TcmCrcChecked && tailBytes >= 3u) {
        UCHAR c0 = ext->SpiRxBuf[2u + plen + 1u];
        UCHAR c1 = ext->SpiRxBuf[2u + plen + 2u];
        ext->TcmHasCrc     = (c0 == TCM_V1_END_MARKER && c1 == TCM_V1_END_MARKER) ? FALSE : TRUE;
        ext->TcmCrcChecked = TRUE;
    }

    ULONG copyLen = (plen <= maxPayload) ? (ULONG)plen : maxPayload;
    if (outPayload && copyLen > 0) {
        HtnMemCopy(outPayload, &ext->SpiRxBuf[2], copyLen);
    }
    *outLen = copyLen;
    return TRUE;
}

static BOOLEAN HtnTcmSendCommand(
    PHAOTIAN_TOUCH_EXT ext,
    UCHAR        cmd,
    const UCHAR *payload,
    USHORT       payloadLen,
    UCHAR       *respPayload,
    ULONG        maxRespPayload,
    ULONG       *respLen,
    ULONG        timeoutMs
) {
    ULONG txLen = (ULONG)payloadLen + 3u + (ext->TcmHasCrc ? 2u : 0u);
    if (txLen > sizeof(ext->SpiTxBuf)) {
        return FALSE;
    }

    ext->SpiTxBuf[0] = cmd;
    ext->SpiTxBuf[1] = (UCHAR)(payloadLen & 0xFFu);
    ext->SpiTxBuf[2] = (UCHAR)((payloadLen >> 8) & 0xFFu);
    if (payload && payloadLen > 0) {
        HtnMemCopy(&ext->SpiTxBuf[3], payload, payloadLen);
    }
    if (ext->TcmHasCrc) {
        USHORT crc = HtnCrc16Ccitt(ext->SpiTxBuf, (ULONG)payloadLen + 3u);
        ext->SpiTxBuf[3u + payloadLen] = (UCHAR)(crc & 0xFFu);
        ext->SpiTxBuf[4u + payloadLen] = (UCHAR)((crc >> 8) & 0xFFu);
    }

    /* Ensure clean CS-high turnaround gap before issuing a new TCM command */
    KeStallExecutionProcessor(1000);
    HtnSpiXfer(ext, ext->SpiTxBuf, NULL, txLen);
    HtnSleepMs(2);

    /* Poll for response (skip idle 0x00 and unsolicited reports >= 0x10 except IDENTIFY on reset) */
    ULONG loops = (timeoutMs / 2u < 40u) ? 40u : (timeoutMs / 2u);
    UCHAR lastCode = 0xFFu;
    ULONG lastRlen = 0u;
    for (ULONG i = 0; i < loops; i++) {
        UCHAR code = 0xFFu;
        ULONG rlen = 0u;
        if (HtnTcmReadMessage(ext, &code, respPayload, maxRespPayload, &rlen)) {
            lastCode = code;
            lastRlen = rlen;
            if (code == TCM_STATUS_OK) {
                if (respLen) *respLen = rlen;
                return TRUE;
            }
            if (cmd == TCM_CMD_RUN_APPLICATION_FW && code == TCM_REPORT_IDENTIFY) {
                if (respLen) *respLen = rlen;
                return TRUE;
            }
            /* Reject explicit error status codes (0x0C..0x0F) */
            if (code >= 0x0Cu && code <= 0x0Fu) {
                ext->LastCmdFail = ((ULONG)cmd << 24) | ((ULONG)code << 16) | (rlen & 0xFFFFu);
                return FALSE;
            }
        }
        HtnSleepMs(2);
    }
    ext->LastCmdFail = ((ULONG)cmd << 24) | ((ULONG)lastCode << 16) | (lastRlen & 0xFFFFu);
    return FALSE;
}

static ULONG HtnPackLe32(const UCHAR *buf, ULONG len, ULONG off) {
    ULONG v = 0;
    for (ULONG i = 0; i < 4u && (off + i) < len; i++) {
        v |= ((ULONG)buf[off + i] << (i * 8u));
    }
    return v;
}

/* Enter normal active sensing and enable standard Touch Report (0x11),
 * matching syna_dev_enter_normal_sensing + syna_tcm_enable_touch_raw(0) in synaptics_tcm2.ko. */
static BOOLEAN HtnTcmEnableNormalTouch(PHAOTIAN_TOUCH_EXT ext) {
    UCHAR buf[TCM_MAX_PACKET_LEN];
    ULONG rlen = 0;

    if (HtnTcmSendCommand(ext, TCM_CMD_EXIT_DEEP_SLEEP, NULL, 0, buf, sizeof(buf), &rlen, 100)) {
        ext->ExitSleepOk = 1;
    }

    UCHAR dcPayload[3] = { TCM_DC_ENABLE_WAKEUP_GESTURE_MODE, 0x00u, 0x00u };
    if (HtnTcmSendCommand(ext, TCM_CMD_SET_DYNAMIC_CONFIG, dcPayload, 3, buf, sizeof(buf), &rlen, 100)) {
        ext->DynCfgOk = 1;
    }

    UCHAR repRaw   = TCM_REPORT_RAW_THP;
    UCHAR repTouch = TCM_REPORT_TOUCH;
    HtnTcmSendCommand(ext, TCM_CMD_DISABLE_REPORT, &repRaw, 1, buf, sizeof(buf), &rlen, 100);

    for (ULONG retry = 0; retry < 3u; retry++) {
        if (HtnTcmSendCommand(ext, TCM_CMD_ENABLE_REPORT, &repTouch, 1, buf, sizeof(buf), &rlen, 100)) {
            return TRUE;
        }
        HtnSleepMs(20);
    }
    return FALSE;
}

static BOOLEAN HtnTcmInit(PHAOTIAN_TOUCH_EXT ext) {
    UCHAR buf[TCM_MAX_PACKET_LEN];
    ULONG rlen = 0;
    UCHAR code = 0;

    ext->MaxX = HAOTIAN_MAX_X;
    ext->MaxY = HAOTIAN_MAX_Y;
    ext->InitStage = 1;

    /* Drain any power-on IDENTIFY report pending on ATTN */
    if (!TlmmReadPin(ext, PIN_TOUCH_ATTN)) {
        if (HtnTcmReadMessage(ext, &code, buf, sizeof(buf), &rlen) &&
            code == TCM_REPORT_IDENTIFY && rlen >= 22) {
            ext->TcmFwMode  = buf[1];
            ext->TcmBuildId = HtnPackLe32(buf, rlen, 18);
            ext->IdentifyOk = 1;
        }
    }

    /* Explicitly issue CMD_IDENTIFY if not yet identified */
    if (!ext->IdentifyOk) {
        for (ULONG retry = 0; retry < 3; retry++) {
            if (HtnTcmSendCommand(ext, TCM_CMD_IDENTIFY, NULL, 0, buf, sizeof(buf), &rlen, 120) &&
                rlen >= 22) {
                ext->TcmFwMode  = buf[1];
                ext->TcmBuildId = HtnPackLe32(buf, rlen, 18);
                ext->IdentifyOk = 1;
                break;
            }
            HtnSleepMs(20);
        }
    }

    if (!ext->IdentifyOk) {
        ext->InitStage = 0xE1;
        return FALSE;
    }
    ext->InitStage = 2;

    /* Allow S3910P application FW to complete post-reset housekeeping */
    HtnSleepMs(20);

    /* Ensure device is running Application Firmware (mode 0x01) */
    if (ext->TcmFwMode != TCM_MODE_APPLICATION) {
        HtnTcmSendCommand(ext, TCM_CMD_RUN_APPLICATION_FW, NULL, 0, buf, sizeof(buf), &rlen, 250);
        HtnSleepMs(200);
        if (HtnTcmSendCommand(ext, TCM_CMD_IDENTIFY, NULL, 0, buf, sizeof(buf), &rlen, 120) && rlen >= 22) {
            ext->TcmFwMode = buf[1];
        }
        if (ext->TcmFwMode != TCM_MODE_APPLICATION) {
            ext->InitStage = 0xE2;
            return FALSE;
        }
    }
    ext->InitStage = 3;

    /* Query Application Info (status at +2, max_x at +32, max_y at +34 per syna_tcm_get_app_info) */
    for (ULONG retry = 0; retry < 3u; retry++) {
        if (HtnTcmSendCommand(ext, TCM_CMD_GET_APPLICATION_INFO, NULL, 0, buf, sizeof(buf), &rlen, 150) &&
            rlen >= 36) {
            USHORT appStatus = (USHORT)buf[2] | ((USHORT)buf[3] << 8);
            if (appStatus == 0u) {
                USHORT mx = (USHORT)buf[32] | ((USHORT)buf[33] << 8);
                USHORT my = (USHORT)buf[34] | ((USHORT)buf[35] << 8);
                if (mx > 0) ext->MaxX = mx;
                if (my > 0) ext->MaxY = my;
                ext->AppInfoOk = 1;
                break;
            }
        }
        HtnSleepMs(20);
    }
    ext->InitStage = 4;

    /* Read Touch Report Configuration (0x25, verified in syna_tcm_preserve_touch_report_config) */
    BOOLEAN gotCfg = FALSE;
    for (ULONG retry = 0; retry < 3u; retry++) {
        if (HtnTcmSendCommand(ext, TCM_CMD_GET_TOUCH_REPORT_CONFIG, NULL, 0,
                              ext->TouchConfig, sizeof(ext->TouchConfig), &rlen, 150) &&
            rlen > 0) {
            ext->TouchConfigLen = rlen;
            ext->TouchConfig0   = HtnPackLe32(ext->TouchConfig, rlen, 0);
            ext->TouchConfig1   = HtnPackLe32(ext->TouchConfig, rlen, 4);
            ext->TouchConfig2   = HtnPackLe32(ext->TouchConfig, rlen, 8);
            ext->TouchConfig3   = HtnPackLe32(ext->TouchConfig, rlen, 12);
            gotCfg = TRUE;
            break;
        }
        HtnSleepMs(20);
    }
    if (!gotCfg) {
        ext->InitStage = 0xE4;
        return FALSE;
    }
    ext->InitStage = 5;

    /* Exit deep sleep, disable wakeup gesture mode, disable raw THP (0xC0), enable Touch Report (0x11) */
    if (!HtnTcmEnableNormalTouch(ext)) {
        ext->InitStage = 0xE5;
        return FALSE;
    }

    ext->InitStage = 6; /* Fully initialized and streaming REPORT_TOUCH (0x11) */
    return TRUE;
}

/* =========================================================================
 * TCM v1 Touch Report Bit-Stream Parser & Windows Multi-Touch State Machine
 * ========================================================================= */

static ULONG HtnExtractBits(const UCHAR *data, ULONG totalBits, ULONG bitOffset, ULONG numBits) {
    if (numBits == 0 || numBits > 32 || bitOffset + numBits > totalBits) {
        return 0;
    }
    ULONG val = 0;
    for (ULONG b = 0; b < numBits; b++) {
        ULONG pos = bitOffset + b;
        ULONG bit = (data[pos >> 3] >> (pos & 7u)) & 1u;
        val |= (bit << b);
    }
    return val;
}

static USHORT HtnScaleCoord(ULONG raw, USHORT rawMax, USHORT hidMax) {
    if (rawMax == 0) {
        return 0;
    }
    if (raw > rawMax) {
        raw = rawMax;
    }
    if (rawMax == hidMax) {
        return (USHORT)raw;
    }
    return (USHORT)((raw * (ULONG)hidMax) / (ULONG)rawMax);
}

static void HtnParseTcmTouchReport(
    PHAOTIAN_TOUCH_EXT ext,
    const UCHAR       *report,
    ULONG              reportLen,
    TOUCH_SLOT_STATE   outSlots[HAOTIAN_MAX_CONTACTS]
) {
    HtnMemZero(outSlots, sizeof(TOUCH_SLOT_STATE) * HAOTIAN_MAX_CONTACTS);

    const UCHAR *cfg = ext->TouchConfig;
    const ULONG  cfgLen = ext->TouchConfigLen;
    const ULONG  totalBits = reportLen * 8u;

    ULONG idx = 0;
    ULONG bitOff = 0;
    ULONG loopStartIdx = 0;
    ULONG iterStartBit = 0;
    BOOLEAN activeOnly = FALSE;
    BOOLEAN hasNumActive = FALSE;
    ULONG numActive = 0;
    ULONG objIter = 0;
    ULONG curSlot = 0;
    ULONG curClass = 0;
    BOOLEAN hasClass = FALSE;
    USHORT curX = 0;
    USHORT curY = 0;
    BOOLEAN inLoop = FALSE;

    while (idx < cfgLen && bitOff <= totalBits) {
        UCHAR code = cfg[idx++];

        if (code == TOUCH_END) {
            break;
        }
        if (code == TOUCH_FOREACH_ACTIVE_OBJECT || code == TOUCH_FOREACH_OBJECT) {
            activeOnly = (code == TOUCH_FOREACH_ACTIVE_OBJECT);
            if (activeOnly && hasNumActive && numActive == 0u) {
                /* Zero active objects in this report: skip loop body up to TOUCH_FOREACH_END */
                while (idx < cfgLen) {
                    UCHAR skipCode = cfg[idx++];
                    if (skipCode == TOUCH_FOREACH_END || skipCode == TOUCH_END) {
                        break;
                    }
                    if (skipCode != TOUCH_PAD_TO_NEXT_BYTE && idx < cfgLen) {
                        idx++; /* Skip 1-byte bit-width operand */
                    }
                }
                continue;
            }
            loopStartIdx = idx;
            iterStartBit = bitOff;
            objIter      = 0;
            curSlot      = 0;
            curClass     = 0;
            hasClass     = FALSE;
            curX         = 0;
            curY         = 0;
            inLoop       = TRUE;
            continue;
        }
        if (code == TOUCH_FOREACH_END) {
            if (inLoop) {
                /* Commit parsed object:
                 * Classification 1..7 = finger/glove/stylus/small/palm/edge; 0=lift, 8=hover.
                 * If TOUCH_FOREACH_ACTIVE_OBJECT omits classification, every iterated entry is active. */
                BOOLEAN isObjActive = hasClass ? (curClass != 0u && curClass != 8u) : activeOnly;
                if (curSlot < HAOTIAN_MAX_CONTACTS && isObjActive) {
                    outSlots[curSlot].Active = TRUE;
                    outSlots[curSlot].X      = HtnScaleCoord(curX, ext->MaxX, HAOTIAN_MAX_X);
                    outSlots[curSlot].Y      = HtnScaleCoord(curY, ext->MaxY, HAOTIAN_MAX_Y);
                }
                ULONG objBits = bitOff - iterStartBit;
                objIter++;
                BOOLEAN more = FALSE;
                if (activeOnly && hasNumActive) {
                    more = (objIter < numActive);
                } else {
                    more = (objIter < HAOTIAN_MAX_CONTACTS) &&
                           (objBits > 0u) &&
                           (bitOff + objBits <= totalBits);
                }
                if (more) {
                    idx          = loopStartIdx;
                    iterStartBit = bitOff;
                    curSlot      = objIter;
                    curClass     = 0;
                    hasClass     = FALSE;
                    curX         = 0;
                    curY         = 0;
                    continue;
                }
                inLoop = FALSE;
            }
            continue;
        }
        if (code == TOUCH_PAD_TO_NEXT_BYTE) {
            bitOff = (bitOff + 7u) & ~7u;
            continue;
        }

        /* All remaining entity codes are followed by a 1-byte bit width */
        if (idx >= cfgLen) {
            break;
        }
        ULONG bits = cfg[idx++];
        if (bitOff + bits > totalBits) {
            break;
        }
        ULONG val = HtnExtractBits(report, totalBits, bitOff, bits);
        bitOff += bits;

        switch (code) {
        case TOUCH_NUM_OF_ACTIVE_OBJECTS:
            numActive    = val;
            hasNumActive = TRUE;
            break;
        case TOUCH_OBJECT_N_INDEX:
            curSlot = val;
            break;
        case TOUCH_OBJECT_N_CLASSIFICATION:
            curClass = val;
            hasClass = TRUE;
            break;
        case TOUCH_OBJECT_N_X_POSITION:
            curX = (USHORT)val;
            break;
        case TOUCH_OBJECT_N_Y_POSITION:
            curY = (USHORT)val;
            break;
        default:
            /* Timestamp, Z, X/Y width, gestures, custom 0x86, etc. - safely skipped */
            break;
        }
    }
}

/* =========================================================================
 * HID Read IRP Queue & Report Dispatch
 * ========================================================================= */

static void HtnReadIrpCancelRoutine(PDEVICE_OBJECT devObj, PIRP irp) {
    PHAOTIAN_TOUCH_EXT ext = GetTouchExt(devObj);
    IoReleaseCancelSpinLock(irp->CancelIrql);

    KIRQL oldIrql = KeAcquireSpinLockRaiseToDpc(&ext->QueueLock);
    RemoveEntryList(&irp->Tail.Overlay.ListEntry);
    KeReleaseSpinLock(&ext->QueueLock, oldIrql);

    irp->IoStatus.Status      = STATUS_CANCELLED;
    irp->IoStatus.Information = 0;
    IofCompleteRequest(irp, IO_NO_INCREMENT);
}

static void HtnDeliverHidReport(PHAOTIAN_TOUCH_EXT ext, const HID_TOUCH_REPORT *rep) {
    PIRP irpToComplete = NULL;

    KIRQL oldIrql = KeAcquireSpinLockRaiseToDpc(&ext->QueueLock);

    /* Find first non-cancelled pending IOCTL_HID_READ_REPORT IRP */
    while (!IsListEmpty(&ext->PendingReadIrps)) {
        PLIST_ENTRY entry = RemoveHeadList(&ext->PendingReadIrps);
        PIRP irp = (PIRP)((uint8_t *)entry - offsetof(IRP, Tail.Overlay.ListEntry));

        if (IoSetCancelRoutine(irp, NULL) != NULL) {
            irpToComplete = irp;
            break;
        }
        /* Cancel routine is already running and waiting for QueueLock; re-link briefly
         * so it can safely unlink itself when we drop QueueLock. */
        InitializeListHead(entry);
    }

    if (!irpToComplete) {
        /* No pending IRP right now: push into bounded ring buffer (drop oldest on overflow) */
        if (ext->RingCount == REPORT_QUEUE_DEPTH) {
            ext->RingHead = (ext->RingHead + 1u) % REPORT_QUEUE_DEPTH;
            ext->RingCount--;
        }
        ext->ReportRing[ext->RingTail] = *rep;
        ext->RingTail = (ext->RingTail + 1u) % REPORT_QUEUE_DEPTH;
        ext->RingCount++;
    }

    KeReleaseSpinLock(&ext->QueueLock, oldIrql);

    if (irpToComplete) {
        PIO_STACK_LOCATION sp = IoGetCurrentIrpStackLocation(irpToComplete);
        ULONG outLen = sp->Parameters.DeviceIoControl.OutputBufferLength;
        if (irpToComplete->UserBuffer && outLen >= sizeof(HID_TOUCH_REPORT)) {
            HtnMemCopy(irpToComplete->UserBuffer, rep, sizeof(HID_TOUCH_REPORT));
            irpToComplete->IoStatus.Status      = STATUS_SUCCESS;
            irpToComplete->IoStatus.Information = sizeof(HID_TOUCH_REPORT);
            ext->IrpCompletedCount++;
        } else {
            irpToComplete->IoStatus.Status      = STATUS_BUFFER_TOO_SMALL;
            irpToComplete->IoStatus.Information = 0;
        }
        IofCompleteRequest(irpToComplete, IO_NO_INCREMENT);
    }
}

static void HtnBuildAndSendTouchFrame(
    PHAOTIAN_TOUCH_EXT ext,
    const TOUCH_SLOT_STATE curSlots[HAOTIAN_MAX_CONTACTS]
) {
    HID_TOUCH_REPORT rep;
    HtnMemZero(&rep, sizeof(rep));
    rep.ReportId = REPORTID_TOUCH;

    ULONG count = 0;
    for (ULONG i = 0; i < HAOTIAN_MAX_CONTACTS; i++) {
        BOOLEAN wasDown = ext->PrevSlots[i].Active;
        BOOLEAN isDown  = curSlots[i].Active;

        if (isDown) {
            rep.Contacts[count].Flags     = 0x01u; /* Tip Switch = 1 */
            rep.Contacts[count].ContactId = (UCHAR)i;
            rep.Contacts[count].X         = curSlots[i].X;
            rep.Contacts[count].Y         = curSlots[i].Y;
            count++;
        } else if (wasDown) {
            /* Windows Multi-Touch Parallel Mode requires one explicit lift packet (Tip=0)
             * counted in ContactCount so win32k cleanly releases the contact. */
            rep.Contacts[count].Flags     = 0x00u;
            rep.Contacts[count].ContactId = (UCHAR)i;
            rep.Contacts[count].X         = ext->PrevSlots[i].X;
            rep.Contacts[count].Y         = ext->PrevSlots[i].Y;
            count++;
        }
        ext->PrevSlots[i] = curSlots[i];
    }

    if (count == 0) {
        return;
    }

    LARGE_INTEGER now;
    KeQuerySystemTimePrecise(&now);
    /* SystemTime is 100 ns units -> divide by 1000 for 100 us HID ScanTime ticks */
    rep.ScanTime     = (USHORT)((ULONGLONG)now.QuadPart / 1000ULL);
    rep.ContactCount = (UCHAR)count;

    ext->TouchReportCount++;
    ext->LastContacts = count;
    ext->LastX        = rep.Contacts[0].X;
    ext->LastY        = rep.Contacts[0].Y;

    HtnDeliverHidReport(ext, &rep);
}

/* =========================================================================
 * Touch Hardware Polling / Event Worker Thread (PASSIVE_LEVEL)
 * ========================================================================= */

static void HtnTouchWorkerThread(PVOID context) {
    PHAOTIAN_TOUCH_EXT ext = (PHAOTIAN_TOUCH_EXT)context;
    UCHAR pktBuf[TCM_MAX_PACKET_LEN];
    TOUCH_SLOT_STATE curSlots[HAOTIAN_MAX_CONTACTS];

    HtnTlmmInitAndReset(ext);
    BOOLEAN ready = HtnTcmInit(ext);
    HtnFlushTelemetry(ext);

    ULONG idlePolls  = 0;
    ULONG flushDiv   = 0;
    BOOLEAN didPostBootFlush = FALSE;

    while (!__atomic_load_n(&ext->Stopping, __ATOMIC_ACQUIRE)) {
        if (!ready) {
            /* Retry hardware bring-up every 2 seconds if initial probe failed */
            LARGE_INTEGER wait2s;
            wait2s.QuadPart = -20000000LL;
            if (KeWaitForSingleObject(&ext->StopEvent, Executive, KernelMode, FALSE, &wait2s) == STATUS_SUCCESS) {
                break;
            }
            HtnTlmmInitAndReset(ext);
            ready = HtnTcmInit(ext);
            HtnFlushTelemetry(ext);
            continue;
        }

        /* ATTN (GPIO 162) is active-low when S3910P has a touch/status message ready */
        if (!TlmmReadPin(ext, PIN_TOUCH_ATTN)) {
            idlePolls = 0;
            ext->RawAttnCount++;
            UCHAR code = 0xFFu;
            ULONG plen = 0;

            if (HtnTcmReadMessage(ext, &code, pktBuf, sizeof(pktBuf), &plen)) {
                ext->LastReportHdr = ((ULONG)code << 16) | (plen & 0xFFFFu);
                if (code == TCM_REPORT_TOUCH && plen > 0) {
                    ext->RawTouchPktCount++;
                    ext->RawTouch0 = HtnPackLe32(pktBuf, plen, 0);
                    ext->RawTouch1 = HtnPackLe32(pktBuf, plen, 4);
                    HtnParseTcmTouchReport(ext, pktBuf, plen, curSlots);
                    HtnBuildAndSendTouchFrame(ext, curSlots);
                    if ((++flushDiv & 0x3Fu) == 1u) {
                        HtnFlushTelemetry(ext);
                    }
                } else if (code == TCM_REPORT_IDENTIFY) {
                    /* Spontaneous IC reset detected: re-enter normal sensing & re-enable REPORT_TOUCH */
                    HtnTcmEnableNormalTouch(ext);
                    HtnFlushTelemetry(ext);
                }
            } else {
                HtnSleepUs(500);
            }
        } else {
            /* Adaptive cadence: 1 ms while actively tracking fingers, 6 ms when idle */
            idlePolls++;
            if (!didPostBootFlush && idlePolls == 400u) {
                /* Persist HID IOCTL counters (~2.4s after startup) even if no touch yet */
                didPostBootFlush = TRUE;
                HtnFlushTelemetry(ext);
            }
            LARGE_INTEGER waitInt;
            waitInt.QuadPart = (idlePolls < 60u) ? -10000LL : -60000LL;
            if (KeWaitForSingleObject(&ext->StopEvent, Executive, KernelMode, FALSE, &waitInt) == STATUS_SUCCESS) {
                break;
            }
        }
    }

    HtnFlushTelemetry(ext);
    PsTerminateSystemThread(STATUS_SUCCESS);
}

/* =========================================================================
 * WDM HID Minidriver IRP Handlers
 * ========================================================================= */

static NTSTATUS HtnSyncForwardCompletion(PDEVICE_OBJECT devObj, PIRP irp, PVOID ctx) {
    (void)devObj;
    (void)irp;
    KeSetEvent((PKEVENT)ctx, IO_NO_INCREMENT, FALSE);
    return STATUS_MORE_PROCESSING_REQUIRED;
}

static NTSTATUS HtnForwardIrpSync(PDEVICE_OBJECT lowerDev, PIRP irp) {
    KEVENT done;
    KeInitializeEvent(&done, NotificationEvent, FALSE);
    IoCopyCurrentIrpStackLocationToNext(irp);
    IoSetCompletionRoutine(irp, HtnSyncForwardCompletion, &done, TRUE, TRUE, TRUE);

    NTSTATUS st = IofCallDriver(lowerDev, irp);
    if (st == STATUS_PENDING) {
        KeWaitForSingleObject(&done, Executive, KernelMode, FALSE, NULL);
        st = irp->IoStatus.Status;
    }
    return st;
}

static void HtnDrainPendingReadIrps(PHAOTIAN_TOUCH_EXT ext, NTSTATUS status) {
    LIST_ENTRY toCancel;
    InitializeListHead(&toCancel);

    KIRQL oldIrql = KeAcquireSpinLockRaiseToDpc(&ext->QueueLock);
    while (!IsListEmpty(&ext->PendingReadIrps)) {
        PLIST_ENTRY entry = RemoveHeadList(&ext->PendingReadIrps);
        PIRP irp = (PIRP)((uint8_t *)entry - offsetof(IRP, Tail.Overlay.ListEntry));
        if (IoSetCancelRoutine(irp, NULL) != NULL) {
            InsertTailList(&toCancel, entry);
        } else {
            InitializeListHead(entry);
        }
    }
    KeReleaseSpinLock(&ext->QueueLock, oldIrql);

    while (!IsListEmpty(&toCancel)) {
        PLIST_ENTRY entry = RemoveHeadList(&toCancel);
        PIRP irp = (PIRP)((uint8_t *)entry - offsetof(IRP, Tail.Overlay.ListEntry));
        irp->IoStatus.Status      = status;
        irp->IoStatus.Information = 0;
        IofCompleteRequest(irp, IO_NO_INCREMENT);
    }
}

static void HtnStopHardware(PHAOTIAN_TOUCH_EXT ext) {
    __atomic_store_n(&ext->Stopping, 1, __ATOMIC_RELEASE);
    KeSetEvent(&ext->StopEvent, IO_NO_INCREMENT, FALSE);

    if (ext->WorkerThreadObj) {
        KeWaitForSingleObject(ext->WorkerThreadObj, Executive, KernelMode, FALSE, NULL);
        ObfDereferenceObject(ext->WorkerThreadObj);
        ext->WorkerThreadObj = NULL;
    }

    HtnDrainPendingReadIrps(ext, STATUS_DEVICE_NOT_CONNECTED);

    if (ext->TlmmBase) {
        MmUnmapIoSpace((PVOID)ext->TlmmBase, ext->TlmmSize);
        ext->TlmmBase = NULL;
    }
    if (ext->RscBase) {
        MmUnmapIoSpace((PVOID)ext->RscBase, ext->RscSize);
        ext->RscBase = NULL;
    }
}

static NTSTATUS HtnStartDevice(PHAOTIAN_TOUCH_EXT ext, PIRP irp) {
    PIO_STACK_LOCATION sp = IoGetCurrentIrpStackLocation(irp);
    PCM_RESOURCE_LIST resList = sp->Parameters.StartDevice.AllocatedResourcesTranslated;

    PHYSICAL_ADDRESS tlmmPhys = { .QuadPart = (LONGLONG)HAOTIAN_TLMM_PHYS_BASE };
    ULONG tlmmLen = HAOTIAN_TLMM_SIZE;
    PHYSICAL_ADDRESS rscPhys = { .QuadPart = (LONGLONG)HAOTIAN_RSC_DRV2_PHYS };
    ULONG rscLen = HAOTIAN_RSC_DRV2_SIZE;

    /* Prefer ACPI _CRS translated memory descriptors when present */
    if (resList && resList->Count > 0) {
        PCM_PARTIAL_RESOURCE_LIST plist = &resList->List[0].PartialResourceList;
        for (ULONG i = 0; i < plist->Count; i++) {
            PCM_PARTIAL_RESOURCE_DESCRIPTOR d = &plist->PartialDescriptors[i];
            if (d->Type == CmResourceTypeMemory) {
                ULONGLONG addr = (ULONGLONG)d->u.Memory.Start.QuadPart;
                if (addr == HAOTIAN_TLMM_PHYS_BASE && d->u.Memory.Length >= HAOTIAN_TLMM_SIZE) {
                    tlmmPhys = d->u.Memory.Start;
                    tlmmLen  = d->u.Memory.Length;
                } else if (addr == HAOTIAN_RSC_DRV2_PHYS && d->u.Memory.Length >= HAOTIAN_RSC_DRV2_SIZE) {
                    rscPhys = d->u.Memory.Start;
                    rscLen  = d->u.Memory.Length;
                }
            }
        }
    }

    ext->TlmmBase = (volatile uint8_t *)MmMapIoSpace(tlmmPhys, tlmmLen, MmNonCached);
    ext->TlmmSize = tlmmLen;
    if (!ext->TlmmBase) {
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    ext->RscBase = (volatile uint8_t *)MmMapIoSpace(rscPhys, rscLen, MmNonCached);
    ext->RscSize = rscLen;

    __atomic_store_n(&ext->Stopping, 0, __ATOMIC_RELEASE);
    KeClearEvent(&ext->StopEvent);

    HANDLE threadHandle = NULL;
    NTSTATUS st = PsCreateSystemThread(
        &threadHandle, 0x001F03FFu /* THREAD_ALL_ACCESS */, NULL, NULL, NULL,
        HtnTouchWorkerThread, ext);
    if (!NT_SUCCESS(st)) {
        HtnStopHardware(ext);
        return st;
    }

    ObReferenceObjectByHandle(threadHandle, 0x001F03FFu, NULL, KernelMode, &ext->WorkerThreadObj, NULL);
    ZwClose(threadHandle);
    return STATUS_SUCCESS;
}

static NTSTATUS HtnDispatchPnp(PDEVICE_OBJECT devObj, PIRP irp) {
    PHAOTIAN_TOUCH_EXT ext = GetTouchExt(devObj);
    PIO_STACK_LOCATION sp  = IoGetCurrentIrpStackLocation(irp);

    switch (sp->MinorFunction) {
    case IRP_MN_START_DEVICE: {
        NTSTATUS st = HtnForwardIrpSync(ext->NextDevice, irp);
        if (NT_SUCCESS(st)) {
            st = HtnStartDevice(ext, irp);
        }
        irp->IoStatus.Status = st;
        IofCompleteRequest(irp, IO_NO_INCREMENT);
        return st;
    }

    case IRP_MN_STOP_DEVICE:
    case IRP_MN_SURPRISE_REMOVAL:
    case IRP_MN_REMOVE_DEVICE:
        HtnStopHardware(ext);
        irp->IoStatus.Status = STATUS_SUCCESS;
        IoSkipCurrentIrpStackLocation(irp);
        return IofCallDriver(ext->NextDevice, irp);

    case IRP_MN_QUERY_STOP_DEVICE:
    case IRP_MN_CANCEL_STOP_DEVICE:
    case IRP_MN_QUERY_REMOVE_DEVICE:
    case IRP_MN_CANCEL_REMOVE_DEVICE:
        irp->IoStatus.Status = STATUS_SUCCESS;
        IoSkipCurrentIrpStackLocation(irp);
        return IofCallDriver(ext->NextDevice, irp);

    default:
        IoSkipCurrentIrpStackLocation(irp);
        return IofCallDriver(ext->NextDevice, irp);
    }
}

static NTSTATUS HtnDispatchPower(PDEVICE_OBJECT devObj, PIRP irp) {
    PHAOTIAN_TOUCH_EXT ext = GetTouchExt(devObj);
    PoStartNextPowerIrp(irp);
    IoSkipCurrentIrpStackLocation(irp);
    return PoCallDriver(ext->NextDevice, irp);
}

static NTSTATUS HtnDispatchSystemControl(PDEVICE_OBJECT devObj, PIRP irp) {
    PHAOTIAN_TOUCH_EXT ext = GetTouchExt(devObj);
    IoSkipCurrentIrpStackLocation(irp);
    return IofCallDriver(ext->NextDevice, irp);
}

static NTSTATUS HtnHandleGetString(PIRP irp, PIO_STACK_LOCATION sp) {
    ULONG stringId = (ULONG)((ULONG_PTR)sp->Parameters.DeviceIoControl.Type3InputBuffer & 0xFFFFu);
    const WCHAR *str = NULL;
    SIZE_T bytes = 0;

    static const WCHAR kManuf[]  = L"Synaptics / Xiaomi";
    static const WCHAR kProd[]   = L"Xiaomi 15 Pro Touch Screen (S3910P)";
    static const WCHAR kSerial[] = L"HTN3910";

    switch (stringId) {
    case HID_STRING_ID_IMANUFACTURER: str = kManuf;  bytes = sizeof(kManuf);  break;
    case HID_STRING_ID_IPRODUCT:      str = kProd;   bytes = sizeof(kProd);   break;
    case HID_STRING_ID_ISERIALNUMBER: str = kSerial; bytes = sizeof(kSerial); break;
    default:
        return STATUS_INVALID_PARAMETER;
    }

    if (!irp->UserBuffer || sp->Parameters.DeviceIoControl.OutputBufferLength < bytes) {
        return STATUS_BUFFER_TOO_SMALL;
    }
    HtnMemCopy(irp->UserBuffer, str, bytes);
    irp->IoStatus.Information = bytes;
    return STATUS_SUCCESS;
}

static NTSTATUS HtnHandleGetFeature(PHAOTIAN_TOUCH_EXT ext, PIRP irp) {
    PHID_XFER_PACKET pkt = (PHID_XFER_PACKET)irp->UserBuffer;
    if (!pkt || !pkt->reportBuffer) {
        return STATUS_INVALID_PARAMETER;
    }

    __atomic_fetch_add(&ext->FeatureIrpCount, 1, __ATOMIC_RELAXED);
    __atomic_store_n(&ext->LastFeatureId, (LONG)pkt->reportId, __ATOMIC_RELAXED);

    if (pkt->reportId == REPORTID_MAX_COUNT) {
        if (pkt->reportBufferLen < 2u) {
            return STATUS_BUFFER_TOO_SMALL;
        }
        pkt->reportBuffer[0] = REPORTID_MAX_COUNT;
        pkt->reportBuffer[1] = HAOTIAN_MAX_CONTACTS;
        irp->IoStatus.Information = 2u;
        return STATUS_SUCCESS;
    }

    if (pkt->reportId == REPORTID_THQA_CERT) {
        if (pkt->reportBufferLen < 1u + sizeof(g_ThqaCertBlob)) {
            return STATUS_BUFFER_TOO_SMALL;
        }
        pkt->reportBuffer[0] = REPORTID_THQA_CERT;
        HtnMemCopy(&pkt->reportBuffer[1], g_ThqaCertBlob, sizeof(g_ThqaCertBlob));
        irp->IoStatus.Information = 1u + sizeof(g_ThqaCertBlob);
        return STATUS_SUCCESS;
    }

    return STATUS_INVALID_DEVICE_REQUEST;
}

static NTSTATUS HtnHandleGetInputReport(PIRP irp) {
    PHID_XFER_PACKET pkt = (PHID_XFER_PACKET)irp->UserBuffer;
    if (!pkt || !pkt->reportBuffer) {
        return STATUS_INVALID_PARAMETER;
    }
    if (pkt->reportId != REPORTID_TOUCH) {
        return STATUS_INVALID_DEVICE_REQUEST;
    }
    if (pkt->reportBufferLen < sizeof(HID_TOUCH_REPORT)) {
        return STATUS_BUFFER_TOO_SMALL;
    }
    HtnMemZero(pkt->reportBuffer, sizeof(HID_TOUCH_REPORT));
    pkt->reportBuffer[0] = REPORTID_TOUCH;
    irp->IoStatus.Information = sizeof(HID_TOUCH_REPORT);
    return STATUS_SUCCESS;
}

static NTSTATUS HtnHandleReadReport(PHAOTIAN_TOUCH_EXT ext, PIRP irp, PIO_STACK_LOCATION sp) {
    __atomic_fetch_add(&ext->ReadIrpCount, 1, __ATOMIC_RELAXED);
    ULONG outLen = sp->Parameters.DeviceIoControl.OutputBufferLength;
    if (!irp->UserBuffer || outLen < sizeof(HID_TOUCH_REPORT)) {
        irp->IoStatus.Status      = STATUS_BUFFER_TOO_SMALL;
        irp->IoStatus.Information = 0;
        IofCompleteRequest(irp, IO_NO_INCREMENT);
        return STATUS_BUFFER_TOO_SMALL;
    }

    KIRQL oldIrql = KeAcquireSpinLockRaiseToDpc(&ext->QueueLock);

    if (__atomic_load_n(&ext->Stopping, __ATOMIC_ACQUIRE)) {
        KeReleaseSpinLock(&ext->QueueLock, oldIrql);
        irp->IoStatus.Status      = STATUS_DEVICE_NOT_CONNECTED;
        irp->IoStatus.Information = 0;
        IofCompleteRequest(irp, IO_NO_INCREMENT);
        return STATUS_DEVICE_NOT_CONNECTED;
    }

    if (ext->RingCount > 0) {
        HID_TOUCH_REPORT rep = ext->ReportRing[ext->RingHead];
        ext->RingHead = (ext->RingHead + 1u) % REPORT_QUEUE_DEPTH;
        ext->RingCount--;
        KeReleaseSpinLock(&ext->QueueLock, oldIrql);

        HtnMemCopy(irp->UserBuffer, &rep, sizeof(rep));
        irp->IoStatus.Status      = STATUS_SUCCESS;
        irp->IoStatus.Information = sizeof(rep);
        ext->IrpCompletedCount++;
        IofCompleteRequest(irp, IO_NO_INCREMENT);
        return STATUS_SUCCESS;
    }

    /* Queue pending IRP with cancel routine */
    IoMarkIrpPending(irp);
    InsertTailList(&ext->PendingReadIrps, &irp->Tail.Overlay.ListEntry);
    IoSetCancelRoutine(irp, HtnReadIrpCancelRoutine);

    if (irp->Cancel && IoSetCancelRoutine(irp, NULL) != NULL) {
        RemoveEntryList(&irp->Tail.Overlay.ListEntry);
        KeReleaseSpinLock(&ext->QueueLock, oldIrql);
        irp->IoStatus.Status      = STATUS_CANCELLED;
        irp->IoStatus.Information = 0;
        IofCompleteRequest(irp, IO_NO_INCREMENT);
        return STATUS_CANCELLED;
    }

    KeReleaseSpinLock(&ext->QueueLock, oldIrql);
    return STATUS_PENDING;
}

static NTSTATUS HtnDispatchInternalIoctl(PDEVICE_OBJECT devObj, PIRP irp) {
    PHAOTIAN_TOUCH_EXT ext = GetTouchExt(devObj);
    PIO_STACK_LOCATION sp  = IoGetCurrentIrpStackLocation(irp);
    ULONG ioctl = sp->Parameters.DeviceIoControl.IoControlCode;
    ULONG outLen = sp->Parameters.DeviceIoControl.OutputBufferLength;
    NTSTATUS st = STATUS_NOT_SUPPORTED;

    irp->IoStatus.Information = 0;

    switch (ioctl) {
    case IOCTL_HID_READ_REPORT:
        __atomic_fetch_or(&ext->IoctlMask, (1 << 5), __ATOMIC_RELAXED);
        return HtnHandleReadReport(ext, irp, sp);

    case IOCTL_HID_GET_DEVICE_DESCRIPTOR:
        __atomic_fetch_or(&ext->IoctlMask, (1 << 0), __ATOMIC_RELAXED);
        if (!irp->UserBuffer || outLen < sizeof(HID_DESCRIPTOR)) {
            st = STATUS_BUFFER_TOO_SMALL;
        } else {
            HID_DESCRIPTOR desc;
            desc.bLength         = sizeof(HID_DESCRIPTOR);
            desc.bDescriptorType = HID_HID_DESCRIPTOR_TYPE;
            desc.bcdHID          = 0x0100u;
            desc.bCountry        = 0u;
            desc.bNumDescriptors = 1u;
            desc.bReportType     = HID_REPORT_DESCRIPTOR_TYPE;
            desc.wReportLength   = (USHORT)sizeof(g_HidReportDescriptor);
            HtnMemCopy(irp->UserBuffer, &desc, sizeof(desc));
            irp->IoStatus.Information = sizeof(desc);
            st = STATUS_SUCCESS;
        }
        break;

    case IOCTL_HID_GET_REPORT_DESCRIPTOR:
        __atomic_fetch_or(&ext->IoctlMask, (1 << 1), __ATOMIC_RELAXED);
        if (!irp->UserBuffer || outLen < sizeof(g_HidReportDescriptor)) {
            st = STATUS_BUFFER_TOO_SMALL;
        } else {
            HtnMemCopy(irp->UserBuffer, g_HidReportDescriptor, sizeof(g_HidReportDescriptor));
            irp->IoStatus.Information = sizeof(g_HidReportDescriptor);
            st = STATUS_SUCCESS;
        }
        break;

    case IOCTL_HID_GET_DEVICE_ATTRIBUTES:
        __atomic_fetch_or(&ext->IoctlMask, (1 << 2), __ATOMIC_RELAXED);
        if (!irp->UserBuffer || outLen < sizeof(HID_DEVICE_ATTRIBUTES)) {
            st = STATUS_BUFFER_TOO_SMALL;
        } else {
            HID_DEVICE_ATTRIBUTES attr;
            HtnMemZero(&attr, sizeof(attr));
            attr.Size          = sizeof(attr);
            attr.VendorID      = 0x06CBu; /* Synaptics Inc. */
            attr.ProductID     = 0x3910u; /* S3910P */
            attr.VersionNumber = 0x0100u;
            HtnMemCopy(irp->UserBuffer, &attr, sizeof(attr));
            irp->IoStatus.Information = sizeof(attr);
            st = STATUS_SUCCESS;
        }
        break;

    case IOCTL_HID_GET_FEATURE:
        __atomic_fetch_or(&ext->IoctlMask, (1 << 3), __ATOMIC_RELAXED);
        st = HtnHandleGetFeature(ext, irp);
        break;

    case IOCTL_HID_GET_INPUT_REPORT:
        __atomic_fetch_or(&ext->IoctlMask, (1 << 8), __ATOMIC_RELAXED);
        st = HtnHandleGetInputReport(irp);
        break;

    case IOCTL_HID_SET_FEATURE:
        __atomic_fetch_or(&ext->IoctlMask, (1 << 4), __ATOMIC_RELAXED);
        st = STATUS_SUCCESS;
        break;

    case IOCTL_HID_ACTIVATE_DEVICE:
    case IOCTL_HID_DEACTIVATE_DEVICE:
        __atomic_fetch_or(&ext->IoctlMask, (1 << 7), __ATOMIC_RELAXED);
        st = STATUS_SUCCESS;
        break;

    case IOCTL_HID_GET_STRING:
        __atomic_fetch_or(&ext->IoctlMask, (1 << 6), __ATOMIC_RELAXED);
        st = HtnHandleGetString(irp, sp);
        break;

    default:
        st = STATUS_NOT_SUPPORTED;
        break;
    }

    irp->IoStatus.Status = st;
    IofCompleteRequest(irp, IO_NO_INCREMENT);
    return st;
}

static NTSTATUS HtnAddDevice(PDRIVER_OBJECT driverObj, PDEVICE_OBJECT functionalDevObj) {
    (void)driverObj;
    PHID_DEVICE_EXTENSION hidExt = (PHID_DEVICE_EXTENSION)functionalDevObj->DeviceExtension;
    PHAOTIAN_TOUCH_EXT ext = (PHAOTIAN_TOUCH_EXT)hidExt->MiniDeviceExtension;

    HtnMemZero(ext, sizeof(*ext));
    ext->Fdo        = functionalDevObj;
    ext->NextDevice = hidExt->NextDeviceObject;
    ext->MaxX       = HAOTIAN_MAX_X;
    ext->MaxY       = HAOTIAN_MAX_Y;

    KeInitializeSpinLock(&ext->QueueLock);
    InitializeListHead(&ext->PendingReadIrps);
    KeInitializeEvent(&ext->StopEvent, NotificationEvent, FALSE);

    functionalDevObj->Flags &= ~DO_DEVICE_INITIALIZING;
    return STATUS_SUCCESS;
}

static void HtnDriverUnload(PDRIVER_OBJECT driverObj) {
    (void)driverObj;
}

NTSTATUS DriverEntry(PDRIVER_OBJECT driverObj, PUNICODE_STRING registryPath) {
    driverObj->MajorFunction[IRP_MJ_INTERNAL_DEVICE_CONTROL] = HtnDispatchInternalIoctl;
    driverObj->MajorFunction[IRP_MJ_PNP]                     = HtnDispatchPnp;
    driverObj->MajorFunction[IRP_MJ_POWER]                   = HtnDispatchPower;
    driverObj->MajorFunction[IRP_MJ_SYSTEM_CONTROL]          = HtnDispatchSystemControl;
    driverObj->DriverExtension->AddDevice                    = HtnAddDevice;
    driverObj->DriverUnload                                  = HtnDriverUnload;

    HID_MINIDRIVER_REGISTRATION reg;
    HtnMemZero(&reg, sizeof(reg));
    reg.Revision            = HID_REVISION;
    reg.DriverObject        = driverObj;
    reg.RegistryPath        = registryPath;
    reg.DeviceExtensionSize = sizeof(HAOTIAN_TOUCH_EXT);
    reg.DevicesArePolled    = FALSE;

    return HidRegisterMinidriver(&reg);
}
