// SPDX-License-Identifier: BSD-2-Clause-Patent
// Haotian SM8750 (Xiaomi 15 Pro) UFS 4.0 Storport Miniport Driver
// Preserves UEFI UFSDxe HS-Gear link state and exposes outer GPT "WINDOWS" slice
// (/dev/block/sda35) as a hardware-bounded 4Kn disk to Windows 11 ARM64.

#include "haotianufs.h"

__declspec(dllimport) ULONG DbgPrintEx(ULONG ComponentId, ULONG Level, const char *Format, ...);

ULONG DriverEntry(PVOID DriverObject, PVOID RegistryPath);
// Ensure a non-empty .reloc directory so winload/ntoskrnl accept DYNAMIC_BASE on ARM64
const void * volatile g_HaotianRelocAnchor = (const void *)&DriverEntry;

#define UFS_LOG(fmt, ...) DbgPrintEx(77, 0, "[haotianufs] " fmt, ##__VA_ARGS__)

void *memset(void *dst, int c, size_t n) {
    UCHAR *p = (UCHAR *)dst;
    while (n--) {
        *p++ = (UCHAR)c;
    }
    return dst;
}

void *memcpy(void *dst, const void *src, size_t n) {
    UCHAR *d = (UCHAR *)dst;
    const UCHAR *s = (const UCHAR *)src;
    while (n--) {
        *d++ = *s++;
    }
    return dst;
}

typedef struct _HAOTIAN_SRB_EXT {
    ULONG Slot;
    ULONG RequestedBytes;
} HAOTIAN_SRB_EXT, *PHAOTIAN_SRB_EXT;

// 4096-byte aligned uncached DMA block
typedef struct _HAOTIAN_UFS_DMA {
    UCHAR Utrl[HAOTIAN_UFS_MAX_SLOTS][32];                 // +0x00000 (1024 B)
    UCHAR Pad0[3072];                                      // +0x00400 (align UCDs to 4096 B)
    UCHAR Ucd[HAOTIAN_UFS_MAX_SLOTS][HAOTIAN_UFS_UCD_SIZE];// +0x01000 (131072 B)
    UCHAR Scratch[9 * 4096];                               // +0x21000 (36864 B admin buffer)
} HAOTIAN_UFS_DMA, *PHAOTIAN_UFS_DMA;

_Static_assert(offsetof(HAOTIAN_UFS_DMA, Ucd) == 0x1000, "Ucd 4K alignment");
_Static_assert(offsetof(HAOTIAN_UFS_DMA, Scratch) == 0x21000, "Scratch 4K alignment");

typedef struct _HAOTIAN_DIAG_SRB {
    USHORT Seq;
    UCHAR  Function;
    UCHAR  Lun;
    UCHAR  Cdb0;
    UCHAR  Cdb1;
    UCHAR  SrbStatus;
    UCHAR  ScsiStatus;
    ULONG  XferLen;
    ULONG  Extra;
} HAOTIAN_DIAG_SRB;

_Static_assert(sizeof(HAOTIAN_DIAG_SRB) == 16, "HAOTIAN_DIAG_SRB size");

typedef struct _HAOTIAN_UFS_EXT {
    volatile UCHAR     *MmioBase;
    PHAOTIAN_UFS_DMA    DmaVa;
    ULONGLONG           DmaPa;
    ULONGLONG           UtrlPa;
    ULONGLONG           UcdPaBase;
    ULONGLONG           ScratchPa;

    ULONGLONG           Lun0TotalBlocks;
    ULONGLONG           WinStartLba;
    ULONGLONG           WinBlockCount;
    ULONGLONG           DiagMsrPhysLba;
    ULONG               DiagSrbCount;
    ULONG               DiagReadCount;
    ULONG               DiagWriteCount;
    ULONG               DiagErrorCount;
    HAOTIAN_DIAG_SRB    DiagRing[64];

    ULONG               ActiveSlotMask;
    BOOLEAN             TimerArmed;
    BOOLEAN             Initialized;
    BOOLEAN             DumpMode;
    UCHAR               NextTag;

    PSCSI_REQUEST_BLOCK SlotSrb[HAOTIAN_UFS_MAX_SLOTS];
} HAOTIAN_UFS_EXT, *PHAOTIAN_UFS_EXT;

static inline ULONG HciRead(PHAOTIAN_UFS_EXT Ext, ULONG Offset) {
    ULONG v = *(volatile ULONG *)(Ext->MmioBase + Offset);
    __builtin_arm_dmb(0xF);
    return v;
}

static inline VOID HciWrite(PHAOTIAN_UFS_EXT Ext, ULONG Offset, ULONG Value) {
    __builtin_arm_dsb(0xF);
    *(volatile ULONG *)(Ext->MmioBase + Offset) = Value;
    __builtin_arm_dsb(0xF);
}

static inline VOID PutLe32(UCHAR *p, ULONG v) {
    p[0] = (UCHAR)(v);
    p[1] = (UCHAR)(v >> 8);
    p[2] = (UCHAR)(v >> 16);
    p[3] = (UCHAR)(v >> 24);
}

static inline ULONG GetLe32(const UCHAR *p) {
    return (ULONG)p[0] | ((ULONG)p[1] << 8) | ((ULONG)p[2] << 16) | ((ULONG)p[3] << 24);
}

static inline ULONGLONG GetLe64(const UCHAR *p) {
    return (ULONGLONG)GetLe32(p) | ((ULONGLONG)GetLe32(p + 4) << 32);
}

static inline VOID PutBe16(UCHAR *p, USHORT v) {
    p[0] = (UCHAR)(v >> 8);
    p[1] = (UCHAR)(v);
}

static inline VOID PutBe32(UCHAR *p, ULONG v) {
    p[0] = (UCHAR)(v >> 24);
    p[1] = (UCHAR)(v >> 16);
    p[2] = (UCHAR)(v >> 8);
    p[3] = (UCHAR)(v);
}

static inline VOID PutBe64(UCHAR *p, ULONGLONG v) {
    PutBe32(p, (ULONG)(v >> 32));
    PutBe32(p + 4, (ULONG)v);
}

static inline ULONG GetBe32(const UCHAR *p) {
    return ((ULONG)p[0] << 24) | ((ULONG)p[1] << 16) | ((ULONG)p[2] << 8) | (ULONG)p[3];
}

static inline ULONGLONG GetBe64(const UCHAR *p) {
    return ((ULONGLONG)GetBe32(p) << 32) | (ULONGLONG)GetBe32(p + 4);
}

static VOID SetSenseData(PSCSI_REQUEST_BLOCK Srb, UCHAR SenseKey, UCHAR Asc, UCHAR Ascq) {
    Srb->ScsiStatus = SCSISTAT_CHECK_CONDITION;
    Srb->SrbStatus = SRB_STATUS_ERROR;
    if (Srb->SenseInfoBuffer != NULL && Srb->SenseInfoBufferLength >= sizeof(SENSE_DATA_FIXED)) {
        SENSE_DATA_FIXED *s = (SENSE_DATA_FIXED *)Srb->SenseInfoBuffer;
        memset(s, 0, Srb->SenseInfoBufferLength);
        s->ErrorCode = 0x70;
        s->SenseKey = SenseKey & 0x0F;
        s->AdditionalSenseLength = 0x0A;
        s->AdditionalSenseCode = Asc;
        s->AdditionalSenseCodeQualifier = Ascq;
        Srb->SrbStatus |= SRB_STATUS_AUTOSENSE_VALID;
    }
}

static BOOLEAN AdminScsiCommand(
    PHAOTIAN_UFS_EXT Ext,
    UCHAR Lun,
    const UCHAR Cdb[16],
    ULONGLONG DataPa,
    ULONG DataBytes,
    BOOLEAN IsWrite
);

// Flush compact SRB execution trace to inner MSR (DiagMsrPhysLba - 1) for offline diagnosis
static VOID DiagFlushToMsr(PHAOTIAN_UFS_EXT Ext) {
    if (Ext->DiagMsrPhysLba <= 1ULL || Ext->DiagMsrPhysLba >= 0xFFFFFFFFULL ||
        Ext->ActiveSlotMask != 0 || Ext->DmaVa == NULL) {
        return;
    }

    UCHAR cdb[16];
    UCHAR *buf = Ext->DmaVa->Scratch;
    memset(cdb, 0, sizeof(cdb));
    memset(buf, 0, HAOTIAN_UFS_BLOCK_SIZE);

    static const char hdr[] = "=== HAOTIANUFS SRB TRACE ===\n";
    memcpy(buf, hdr, sizeof(hdr) - 1U);
    PutLe32(buf + 64, Ext->DiagSrbCount);
    PutLe32(buf + 68, Ext->DiagReadCount);
    PutLe32(buf + 72, Ext->DiagWriteCount);
    PutLe32(buf + 76, Ext->DiagErrorCount);
    PutLe32(buf + 80, Ext->ActiveSlotMask);
    PutLe32(buf + 84, HciRead(Ext, UFS_REG_IS));
    PutLe32(buf + 88, HciRead(Ext, UFS_REG_IE));
    PutLe32(buf + 92, HciRead(Ext, UFS_REG_UTRLDBR));
    memcpy(buf + 128, Ext->DiagRing, sizeof(Ext->DiagRing));

    cdb[0] = 0x2A; // WRITE(10)
    PutBe32(cdb + 2, (ULONG)(Ext->DiagMsrPhysLba - 1ULL));
    PutBe16(cdb + 7, 1U);
    (VOID)AdminScsiCommand(Ext, 0, cdb, Ext->ScratchPa, HAOTIAN_UFS_BLOCK_SIZE, TRUE);
}

static VOID DiagRecordSrb(
    PHAOTIAN_UFS_EXT Ext,
    PSCSI_REQUEST_BLOCK Srb,
    ULONG Extra,
    BOOLEAN IsError
) {
    ULONG seq = ++Ext->DiagSrbCount;
    if (IsError) {
        Ext->DiagErrorCount++;
    }
    if (seq <= 64U) {
        HAOTIAN_DIAG_SRB *e = &Ext->DiagRing[seq - 1U];
        e->Seq = (USHORT)seq;
        e->Function = Srb->Function;
        e->Lun = Srb->Lun;
        e->Cdb0 = Srb->Cdb[0];
        e->Cdb1 = Srb->Cdb[1];
        e->SrbStatus = Srb->SrbStatus;
        e->ScsiStatus = Srb->ScsiStatus;
        e->XferLen = Srb->DataTransferLength;
        e->Extra = Extra;
    }

    if (Ext->ActiveSlotMask == 0 &&
        (seq == 1U || seq == 4U || seq == 8U || seq == 16U || seq == 32U || seq == 64U ||
         (IsError && Ext->DiagErrorCount <= 4U))) {
        DiagFlushToMsr(Ext);
    }
}

static VOID HaotianUfsWatchdogTimer(PVOID DeviceExtension);

static VOID ArmWatchdogIfNeeded(PHAOTIAN_UFS_EXT Ext) {
    if (!Ext->DumpMode && !Ext->TimerArmed && Ext->ActiveSlotMask != 0) {
        Ext->TimerArmed = TRUE;
        StorPortNotification(RequestTimerCall, Ext, HaotianUfsWatchdogTimer, 5000);
    }
}

// Quiesce legacy transfer and task management queues without resetting HCE or M-PHY
static BOOLEAN QuiesceController(PHAOTIAN_UFS_EXT Ext) {
    ULONG mcfg = HciRead(Ext, UFS_REG_MEM_CFG);
    if (mcfg & 1U) {
        // Switch back to legacy single-doorbell mode if MCQ bit was set
        HciWrite(Ext, UFS_REG_MEM_CFG, mcfg & ~1U);
    }

    HciWrite(Ext, UFS_REG_UTRLRSR, 0);
    HciWrite(Ext, UFS_REG_UTMRLRSR, 0);

    ULONG trDbr = HciRead(Ext, UFS_REG_UTRLDBR);
    ULONG tmDbr = HciRead(Ext, UFS_REG_UTMRLDBR);
    if (trDbr != 0) {
        HciWrite(Ext, UFS_REG_UTRLCLR, ~trDbr);
    }
    if (tmDbr != 0) {
        HciWrite(Ext, UFS_REG_UTMRLCLR, ~tmDbr);
    }

    for (ULONG i = 0; i < 100000; i++) {
        if ((HciRead(Ext, UFS_REG_UTRLDBR) |
             HciRead(Ext, UFS_REG_UTMRLDBR) |
             HciRead(Ext, UFS_REG_UTRLRSR) |
             HciRead(Ext, UFS_REG_UTMRLRSR)) == 0) {
            return TRUE;
        }
        StorPortStallExecution(1);
    }
    return FALSE;
}

// Verify M-PHY TX FSM state and exit Hibern8 if sleeping
static BOOLEAN EnsureLinkAwake(PHAOTIAN_UFS_EXT Ext) {
    if ((HciRead(Ext, UFS_REG_HCS) & UFS_HCS_UCRDY) == 0) {
        return FALSE;
    }

    HciWrite(Ext, UFS_REG_IS, UFS_IS_UCCS);
    HciWrite(Ext, UFS_REG_UICCMDARG1, 0x00410000U); // TX_FSM_State (Attr 0x0041, GenSel 0)
    HciWrite(Ext, UFS_REG_UICCMDARG2, 0);
    HciWrite(Ext, UFS_REG_UICCMDARG3, 0);
    HciWrite(Ext, UFS_REG_UICCMD, 0x01U);           // DME_GET

    BOOLEAN done = FALSE;
    for (ULONG i = 0; i < 50000; i++) {
        if (HciRead(Ext, UFS_REG_IS) & UFS_IS_UCCS) {
            done = TRUE;
            break;
        }
        StorPortStallExecution(10);
    }
    if (!done || (HciRead(Ext, UFS_REG_UICCMDARG2) & 0xFFU) != 0) {
        return FALSE;
    }

    ULONG txState = HciRead(Ext, UFS_REG_UICCMDARG3);
    HciWrite(Ext, UFS_REG_IS, UFS_IS_UCCS);
    if (txState != 1U) {
        return TRUE;
    }

    UFS_LOG("UFS link in Hibern8 (TX_FSM=1); issuing DME_HIBERNATE_EXIT\n");
    HciWrite(Ext, UFS_REG_IS, UFS_IS_UCCS | UFS_IS_UHXS | UFS_IS_UPMS);
    HciWrite(Ext, UFS_REG_UICCMDARG1, 0);
    HciWrite(Ext, UFS_REG_UICCMDARG2, 0);
    HciWrite(Ext, UFS_REG_UICCMDARG3, 0);
    HciWrite(Ext, UFS_REG_UICCMD, 0x18U);           // DME_HIBERNATE_EXIT

    for (ULONG i = 0; i < 50000; i++) {
        ULONG isVal = HciRead(Ext, UFS_REG_IS);
        if ((isVal & (UFS_IS_UCCS | UFS_IS_UHXS)) == (UFS_IS_UCCS | UFS_IS_UHXS)) {
            ULONG uicErr = HciRead(Ext, UFS_REG_UICCMDARG2) & 0xFFU;
            ULONG upmcrs = (HciRead(Ext, UFS_REG_HCS) >> 8) & 0x07U;
            HciWrite(Ext, UFS_REG_IS, UFS_IS_UCCS | UFS_IS_UHXS | UFS_IS_UPMS);
            return (uicErr == 0) && (upmcrs == 0 || upmcrs == 1);
        }
        StorPortStallExecution(10);
    }
    return FALSE;
}

static VOID InitSlotHeaders(PHAOTIAN_UFS_EXT Ext, ULONG Slot, ULONG Dw0, ULONG PrdtCount) {
    UCHAR *trd = Ext->DmaVa->Utrl[Slot];
    UCHAR *ucd = Ext->DmaVa->Ucd[Slot];
    ULONGLONG ucdPa = Ext->UcdPaBase + ((ULONGLONG)Slot * HAOTIAN_UFS_UCD_SIZE);

    memset(trd, 0, 32);
    memset(ucd, 0, HAOTIAN_UFS_PRDT_OFFSET);

    PutLe32(trd + 0x00, Dw0);
    PutLe32(trd + 0x08, 0x0000000FU); // OCS = Invalid until controller updates
    PutLe32(trd + 0x10, (ULONG)(ucdPa & 0xFFFFFFFFULL));
    PutLe32(trd + 0x14, (ULONG)(ucdPa >> 32));
    PutLe32(trd + 0x18, ((HAOTIAN_UFS_RESP_OFFSET / 4U) << 16) | (HAOTIAN_UFS_RESP_BYTES / 4U));
    if (PrdtCount != 0) {
        PutLe32(trd + 0x1C, ((HAOTIAN_UFS_PRDT_OFFSET / 4U) << 16) | PrdtCount);
    }
}

// Synchronous polled execution on HAOTIAN_UFS_ADMIN_SLOT (slot 31) during init/flush
static BOOLEAN ExecAdminSlot(PHAOTIAN_UFS_EXT Ext, ULONG TimeoutUs) {
    const ULONG bit = (1U << HAOTIAN_UFS_ADMIN_SLOT);
    HciWrite(Ext, UFS_REG_UTRLCNR, bit);
    __builtin_arm_dsb(0xF);
    HciWrite(Ext, UFS_REG_UTRLDBR, bit);

    ULONG loops = (TimeoutUs / 10U) + 1U;
    for (ULONG i = 0; i < loops; i++) {
        if ((HciRead(Ext, UFS_REG_UTRLDBR) & bit) == 0) {
            __builtin_arm_dmb(0xF);
            HciWrite(Ext, UFS_REG_UTRLCNR, bit);
            HciWrite(Ext, UFS_REG_IS, UFS_IS_UTRCS);
            return TRUE;
        }
        StorPortStallExecution(10);
    }

    // Timed out: clear slot
    HciWrite(Ext, UFS_REG_UTRLCLR, ~bit);
    StorPortStallExecution(100);
    return FALSE;
}

static BOOLEAN AdminSendNop(PHAOTIAN_UFS_EXT Ext) {
    UCHAR tag = ++Ext->NextTag;
    InitSlotHeaders(Ext, HAOTIAN_UFS_ADMIN_SLOT, 0x11000000U, 0);
    UCHAR *req = Ext->DmaVa->Ucd[HAOTIAN_UFS_ADMIN_SLOT];
    req[0] = 0x00; // NOP OUT
    req[3] = tag;

    if (!ExecAdminSlot(Ext, 500000)) {
        return FALSE;
    }
    const UCHAR *trd = Ext->DmaVa->Utrl[HAOTIAN_UFS_ADMIN_SLOT];
    const UCHAR *rsp = req + HAOTIAN_UFS_RESP_OFFSET;
    return ((GetLe32(trd + 8) & 0xFFU) == 0) && ((rsp[0] & 0x3FU) == 0x20U) && (rsp[3] == tag) && (rsp[6] == 0);
}

static BOOLEAN AdminEnsureDeviceActive(PHAOTIAN_UFS_EXT Ext) {
    ULONG pwrMode = 0xFFFFFFFFU;
    for (ULONG attempt = 0; attempt < 3; attempt++) {
        UCHAR tag = ++Ext->NextTag;
        InitSlotHeaders(Ext, HAOTIAN_UFS_ADMIN_SLOT, 0x11000000U, 0);
        UCHAR *req = Ext->DmaVa->Ucd[HAOTIAN_UFS_ADMIN_SLOT];
        req[0] = 0x16; // Query Request
        req[3] = tag;
        req[5] = 0x01; // Standard Read Request
        req[12] = 0x03; // Read Attribute
        req[13] = 0x02; // bCurrentPowerMode
        if (!ExecAdminSlot(Ext, 500000)) {
            return FALSE;
        }
        const UCHAR *trd = Ext->DmaVa->Utrl[HAOTIAN_UFS_ADMIN_SLOT];
        const UCHAR *rsp = req + HAOTIAN_UFS_RESP_OFFSET;
        if ((GetLe32(trd + 8) & 0xFFU) != 0 || (rsp[0] & 0x3FU) != 0x36U || rsp[6] != 0) {
            return FALSE;
        }
        pwrMode = GetBe32(rsp + 20);
        if (pwrMode == 0x00U || pwrMode == 0x11U) {
            return TRUE; // Already Active
        }
        if (pwrMode != 0x10U && pwrMode != 0x20U && pwrMode != 0x30U) {
            break;
        }
        StorPortStallExecution(10000);
    }

    // Wake UFS device WLUN 0xD0 via START STOP UNIT (Active = 0x10)
    for (ULONG attempt = 0; attempt < 3; attempt++) {
        UCHAR tag = ++Ext->NextTag;
        InitSlotHeaders(Ext, HAOTIAN_UFS_ADMIN_SLOT, 0x11000000U, 0);
        UCHAR *req = Ext->DmaVa->Ucd[HAOTIAN_UFS_ADMIN_SLOT];
        req[0] = 0x01;
        req[2] = 0xD0; // UFS Device WLUN
        req[3] = tag;
        req[16] = 0x1B; // START STOP UNIT
        req[20] = 0x10; // PowerCondition = Active
        if (ExecAdminSlot(Ext, 1000000)) {
            const UCHAR *trd = Ext->DmaVa->Utrl[HAOTIAN_UFS_ADMIN_SLOT];
            const UCHAR *rsp = req + HAOTIAN_UFS_RESP_OFFSET;
            if ((GetLe32(trd + 8) & 0xFFU) == 0 && (rsp[0] & 0x3FU) == 0x21U && rsp[6] == 0 && rsp[7] == 0) {
                return TRUE;
            }
        }
        StorPortStallExecution(10000);
    }
    return FALSE;
}

static BOOLEAN AdminScsiCommand(
    PHAOTIAN_UFS_EXT Ext,
    UCHAR Lun,
    const UCHAR Cdb[16],
    ULONGLONG DataPa,
    ULONG DataBytes,
    BOOLEAN IsWrite
) {
    for (ULONG attempt = 0; attempt < 3; attempt++) {
        UCHAR tag = ++Ext->NextTag;
        ULONG prdtEntries = 0;
        ULONG dw0 = 0x11000000U;
        UCHAR flags = 0x00;

        if (DataBytes != 0) {
            prdtEntries = 1U + ((DataBytes - 1U) / HAOTIAN_UFS_PRDT_MAX_BYTES);
            dw0 = IsWrite ? 0x13000000U : 0x15000000U;
            flags = IsWrite ? 0x20U : 0x40U;
        }

        InitSlotHeaders(Ext, HAOTIAN_UFS_ADMIN_SLOT, dw0, prdtEntries);
        UCHAR *ucd = Ext->DmaVa->Ucd[HAOTIAN_UFS_ADMIN_SLOT];
        ucd[0] = 0x01;
        ucd[1] = flags;
        ucd[2] = Lun;
        ucd[3] = tag;
        PutBe32(ucd + 12, DataBytes);
        memcpy(ucd + 16, Cdb, 16);

        UCHAR *prdt = ucd + HAOTIAN_UFS_PRDT_OFFSET;
        ULONG rem = DataBytes;
        ULONGLONG curPa = DataPa;
        for (ULONG i = 0; i < prdtEntries; i++, prdt += 16) {
            ULONG chunk = (rem > HAOTIAN_UFS_PRDT_MAX_BYTES) ? HAOTIAN_UFS_PRDT_MAX_BYTES : rem;
            PutLe32(prdt + 0, (ULONG)(curPa & 0xFFFFFFFFULL));
            PutLe32(prdt + 4, (ULONG)(curPa >> 32));
            PutLe32(prdt + 8, 0);
            PutLe32(prdt + 12, chunk - 1U);
            curPa += chunk;
            rem -= chunk;
        }

        if (!ExecAdminSlot(Ext, 2000000)) {
            return FALSE;
        }

        const UCHAR *trd = Ext->DmaVa->Utrl[HAOTIAN_UFS_ADMIN_SLOT];
        const UCHAR *rsp = ucd + HAOTIAN_UFS_RESP_OFFSET;
        ULONG ocs = GetLe32(trd + 8) & 0xFFU;
        if (ocs == 0 && (rsp[0] & 0x3FU) == 0x21U && rsp[6] == 0 && rsp[7] == SCSISTAT_GOOD) {
            return TRUE;
        }
        // Retry UNIT ATTENTION (0x06) or Logical Unit Becoming Ready (0x02/04/01)
        if (ocs == 0 && rsp[7] == SCSISTAT_CHECK_CONDITION) {
            StorPortStallExecution(5000);
            continue;
        }
        return FALSE;
    }
    return FALSE;
}

static BOOLEAN MatchPartitionNameWindows(const UCHAR *NameUtf16Le) {
    static const WCHAR target[8] = { 'W', 'I', 'N', 'D', 'O', 'W', 'S', 0 };
    for (ULONG i = 0; i < 8; i++) {
        WCHAR ch = (WCHAR)NameUtf16Le[i * 2] | ((WCHAR)NameUtf16Le[i * 2 + 1] << 8);
        if (ch >= 'a' && ch <= 'z') {
            ch = (WCHAR)(ch - ('a' - 'A'));
        }
        if (ch != target[i]) {
            return FALSE;
        }
    }
    return TRUE;
}

static BOOLEAN DiscoverOuterWindowsPartition(PHAOTIAN_UFS_EXT Ext) {
    UCHAR cdb[16];

    // 1. Drain any pending UNIT ATTENTION on WLUN 0xD0 and LUN 0
    memset(cdb, 0, sizeof(cdb)); // TEST UNIT READY
    (VOID)AdminScsiCommand(Ext, 0xD0, cdb, 0, 0, FALSE);
    (VOID)AdminScsiCommand(Ext, 0x00, cdb, 0, 0, FALSE);

    // 2. READ CAPACITY(16) on LUN 0
    memset(cdb, 0, sizeof(cdb));
    memset(Ext->DmaVa->Scratch, 0, 4096);
    cdb[0] = 0x9E;
    cdb[1] = 0x10;
    PutBe32(cdb + 10, 32);
    if (!AdminScsiCommand(Ext, 0, cdb, Ext->ScratchPa, 32, FALSE)) {
        UFS_LOG("READ CAPACITY(16) failed on LUN 0\n");
        return FALSE;
    }

    ULONGLONG lastLba = GetBe64(Ext->DmaVa->Scratch + 0);
    ULONG blockBytes = GetBe32(Ext->DmaVa->Scratch + 8);
    if (blockBytes != HAOTIAN_UFS_BLOCK_SIZE || lastLba < 64ULL) {
        UFS_LOG("Unexpected LUN0 geometry: lastLba=%llu blockBytes=%u\n", lastLba, blockBytes);
        return FALSE;
    }
    Ext->Lun0TotalBlocks = lastLba + 1ULL;

    // 3. Read outer GPT Header at LBA 1 (4096B) + Partition Entries at LBAs 2..9 (32 KiB = 256 entries)
    memset(cdb, 0, sizeof(cdb));
    memset(Ext->DmaVa->Scratch, 0, sizeof(Ext->DmaVa->Scratch));
    cdb[0] = 0x28; // READ(10)
    PutBe32(cdb + 2, 1U); // LBA 1
    PutBe16(cdb + 7, 9U); // 9 blocks (LBA 1 .. LBA 9)
    if (!AdminScsiCommand(Ext, 0, cdb, Ext->ScratchPa, 9U * HAOTIAN_UFS_BLOCK_SIZE, FALSE)) {
        UFS_LOG("Failed reading outer GPT at LBA 1..9\n");
        return FALSE;
    }

    const UCHAR *gptHdr = Ext->DmaVa->Scratch;
    if (GetLe64(gptHdr + 0) != 0x5452415020494645ULL) { // "EFI PART"
        UFS_LOG("Invalid outer GPT signature\n");
        return FALSE;
    }

    ULONGLONG partEntryLba = GetLe64(gptHdr + 72);
    ULONG numEntries = GetLe32(gptHdr + 80);
    ULONG entrySize = GetLe32(gptHdr + 84);
    if (partEntryLba != 2ULL || entrySize < 128U || (entrySize & 7U) != 0) {
        UFS_LOG("Unsupported outer GPT layout: entryLba=%llu entrySize=%u\n", partEntryLba, entrySize);
        return FALSE;
    }

    ULONG maxEntriesInBuf = (8U * HAOTIAN_UFS_BLOCK_SIZE) / entrySize;
    if (numEntries > maxEntriesInBuf) {
        numEntries = maxEntriesInBuf;
    }

    const UCHAR *entries = Ext->DmaVa->Scratch + HAOTIAN_UFS_BLOCK_SIZE;
    for (ULONG i = 0; i < numEntries; i++) {
        const UCHAR *e = entries + (i * entrySize);
        ULONGLONG startLba = GetLe64(e + 32);
        ULONGLONG endLba = GetLe64(e + 40);
        if (startLba == 0 || endLba < startLba) {
            continue;
        }
        if (MatchPartitionNameWindows(e + 56)) {
            ULONGLONG count = (endLba - startLba) + 1ULL;
            if (startLba >= 6ULL && startLba <= Ext->Lun0TotalBlocks && count <= (Ext->Lun0TotalBlocks - startLba)) {
                Ext->WinStartLba = startLba;
                Ext->WinBlockCount = count;
                UFS_LOG("Bound outer WINDOWS partition (idx=%u): LBA %llu..%llu (%llu blocks)\n",
                        i + 1U, startLba, endLba, count);

                // Locate inner MSR partition (E3C9E316-0B5C-4DB8-817D-F92DF00215AE) for persistent breadcrumb sector
                memset(cdb, 0, sizeof(cdb));
                memset(Ext->DmaVa->Scratch, 0, sizeof(Ext->DmaVa->Scratch));
                if (startLba + 9ULL < 0xFFFFFFFFULL) {
                    cdb[0] = 0x28;
                    PutBe32(cdb + 2, (ULONG)(startLba + 1ULL));
                    PutBe16(cdb + 7, 9U);
                    if (AdminScsiCommand(Ext, 0, cdb, Ext->ScratchPa, 9U * HAOTIAN_UFS_BLOCK_SIZE, FALSE)) {
                        const UCHAR *inHdr = Ext->DmaVa->Scratch;
                        if (GetLe64(inHdr + 0) == 0x5452415020494645ULL && GetLe64(inHdr + 72) == 2ULL) {
                            ULONG inNum = GetLe32(inHdr + 80);
                            ULONG inSz  = GetLe32(inHdr + 84);
                            static const UCHAR msrGuid[16] = {
                                0x16, 0xE3, 0xC9, 0xE3, 0x5C, 0x0B, 0xB8, 0x4D,
                                0x81, 0x7D, 0xF9, 0x2D, 0xF0, 0x02, 0x15, 0xAE
                            };
                            if (inSz >= 128U && (inSz & 7U) == 0) {
                                ULONG inMax = (8U * HAOTIAN_UFS_BLOCK_SIZE) / inSz;
                                if (inNum > inMax) inNum = inMax;
                                const UCHAR *inEnt = Ext->DmaVa->Scratch + HAOTIAN_UFS_BLOCK_SIZE;
                                for (ULONG j = 0; j < inNum; j++) {
                                    const UCHAR *ie = inEnt + (j * inSz);
                                    BOOLEAN match = TRUE;
                                    for (ULONG k = 0; k < 16; k++) {
                                        if (ie[k] != msrGuid[k]) { match = FALSE; break; }
                                    }
                                    if (match) {
                                        ULONGLONG msrStart = GetLe64(ie + 32);
                                        ULONGLONG msrEnd   = GetLe64(ie + 40);
                                        if (msrStart > 0 && msrEnd >= msrStart + 16ULL && msrEnd < count) {
                                            Ext->DiagMsrPhysLba = startLba + msrEnd;
                                        }
                                        break;
                                    }
                                }
                            }
                        }
                    }
                }
                return TRUE;
            }
        }
    }

    UFS_LOG("Outer WINDOWS partition not found in %u GPT entries!\n", numEntries);
    return FALSE;
}

static ULONG HaotianUfsFindAdapter(
    PVOID DeviceExtension,
    PVOID HwContext,
    PVOID BusInformation,
    PCHAR ArgumentString,
    PPORT_CONFIGURATION_INFORMATION ConfigInfo,
    PBOOLEAN Again
) {
    (VOID)HwContext;
    (VOID)BusInformation;
    (VOID)ArgumentString;

    PHAOTIAN_UFS_EXT Ext = (PHAOTIAN_UFS_EXT)DeviceExtension;
    memset(Ext, 0, sizeof(*Ext));
    if (Again != NULL) {
        *Again = FALSE;
    }

    Ext->DumpMode = (ConfigInfo->DumpMode != 0);

    STOR_PHYSICAL_ADDRESS mmioPhys;
    mmioPhys.QuadPart = (LONGLONG)UFS_MEM_PHYS_BASE;
    ULONG mmioLen = UFS_MEM_PHYS_SIZE;

    if (ConfigInfo->NumberOfAccessRanges > 0 && ConfigInfo->AccessRanges != NULL) {
        PACCESS_RANGE r0 = &((*ConfigInfo->AccessRanges)[0]);
        if (r0->RangeStart.QuadPart != 0 && r0->RangeLength >= 0x400U) {
            mmioPhys = r0->RangeStart;
            mmioLen = r0->RangeLength;
        }
    }

    // Matches Windows 11 ARM64 storufs.sys (0x14000f0c0): when AdapterInterfaceType
    // is ACPIBus (17), pass PNPBus (15) to StorPortGetDeviceBase!
    ULONG mapBusType = (ConfigInfo->AdapterInterfaceType == ACPIBus)
                     ? PNPBus
                     : ConfigInfo->AdapterInterfaceType;
    Ext->MmioBase = (volatile UCHAR *)StorPortGetDeviceBase(
        Ext,
        mapBusType,
        ConfigInfo->SystemIoBusNumber,
        mmioPhys,
        mmioLen,
        FALSE
    );
    if (Ext->MmioBase == NULL) {
        Ext->MmioBase = (volatile UCHAR *)StorPortGetDeviceBase(
            Ext,
            ConfigInfo->AdapterInterfaceType,
            ConfigInfo->SystemIoBusNumber,
            mmioPhys,
            mmioLen,
            FALSE
        );
    }
    if (Ext->MmioBase == NULL) {
        UFS_LOG("StorPortGetDeviceBase failed for PA=0x%llx\n", (ULONGLONG)mmioPhys.QuadPart);
        return SP_RETURN_BAD_CONFIG;
    }

    ConfigInfo->MaximumTransferLength = HAOTIAN_UFS_MAX_XFER_BYTES;
    ConfigInfo->NumberOfPhysicalBreaks = HAOTIAN_UFS_MAX_PRDT - 1U;
    ConfigInfo->AlignmentMask = 0x07U; // Matches storufs.sys (0x1400062b0: 8-byte alignment)
    ConfigInfo->NumberOfBuses = 1;
    ConfigInfo->ScatterGather = TRUE;
    ConfigInfo->Master = TRUE;
    ConfigInfo->CachesData = TRUE;
    // Map non-R/W SRB buffers (INQUIRY, REPORT LUNS, READ CAPACITY, MODE SENSE, PNP) into kernel VA;
    // READ/WRITE SRBs continue to use pure hardware Scatter-Gather DMA.
    ConfigInfo->MapBuffers = STOR_MAP_NON_READ_WRITE_BUFFERS;
    ConfigInfo->NeedPhysicalAddresses = TRUE;
    ConfigInfo->TaggedQueuing = TRUE;
    ConfigInfo->AutoRequestSense = TRUE;
    ConfigInfo->MultipleRequestPerLu = TRUE;
    ConfigInfo->MaximumNumberOfTargets = 1;
    ConfigInfo->SrbType = SRB_TYPE_SCSI_REQUEST_BLOCK; // Matches storufs.sys (0x140006258: 0)
    ConfigInfo->MaximumNumberOfLogicalUnits = 1;
    ConfigInfo->ResetTargetSupported = TRUE;
    ConfigInfo->VirtualDevice = FALSE;
    ConfigInfo->SynchronizationModel = StorSynchronizeHalfDuplex;
    if ((ConfigInfo->Dma64BitAddresses & SCSI_DMA64_SYSTEM_SUPPORTED) != 0) {
        ConfigInfo->Dma64BitAddresses = SCSI_DMA64_MINIPORT_FULL64_SUPPORTED;
    } else {
        ConfigInfo->Dma64BitAddresses = SCSI_DMA64_MINIPORT_SUPPORTED;
    }
    ConfigInfo->FeatureSupport |= STOR_FEATURE_FULL_PNP_DEVICE_CAPABILITIES;
    ConfigInfo->MaxNumberOfIO = Ext->DumpMode ? 1U : HAOTIAN_UFS_IO_SLOTS;
    ConfigInfo->MaxIOsPerLun = Ext->DumpMode ? 1U : HAOTIAN_UFS_IO_SLOTS;
    ConfigInfo->InitialLunQueueDepth = Ext->DumpMode ? 1U : HAOTIAN_UFS_IO_SLOTS;

    ULONG allocBytes = (ULONG)(sizeof(HAOTIAN_UFS_DMA) + 4096U);
    UCHAR *rawVa = NULL;
    ULONGLONG rawPa = 0;

    if (Ext->DumpMode &&
        ConfigInfo->DumpRegion.VirtualBase != NULL &&
        ConfigInfo->DumpRegion.PhysicalBase.QuadPart != 0 &&
        ConfigInfo->DumpRegion.Length >= allocBytes) {
        rawVa = ConfigInfo->DumpRegion.VirtualBase;
        ULONG_PTR alignedVa = ((ULONG_PTR)rawVa + 4095ULL) & ~4095ULL;
        ULONG_PTR delta = alignedVa - (ULONG_PTR)rawVa;
        memset(rawVa, 0, allocBytes);
        Ext->DmaVa = (PHAOTIAN_UFS_DMA)alignedVa;
        rawPa = (ULONGLONG)ConfigInfo->DumpRegion.PhysicalBase.QuadPart + (ULONGLONG)delta;
    } else {
        rawVa = (UCHAR *)StorPortGetUncachedExtension(Ext, ConfigInfo, allocBytes);
        if (rawVa == NULL) {
            UFS_LOG("StorPortGetUncachedExtension(%u) failed\n", allocBytes);
            return SP_RETURN_ERROR;
        }
        memset(rawVa, 0, allocBytes);

        ULONG_PTR alignedVa = ((ULONG_PTR)rawVa + 4095ULL) & ~4095ULL;
        Ext->DmaVa = (PHAOTIAN_UFS_DMA)alignedVa;

        ULONG physLen = (ULONG)sizeof(HAOTIAN_UFS_DMA);
        STOR_PHYSICAL_ADDRESS pa = StorPortGetPhysicalAddress(Ext, NULL, Ext->DmaVa, &physLen);
        if (pa.QuadPart == 0) {
            UFS_LOG("StorPortGetPhysicalAddress failed for UncachedExtension\n");
            return SP_RETURN_ERROR;
        }
        rawPa = (ULONGLONG)pa.QuadPart;
    }

    Ext->DmaPa = rawPa;
    Ext->UtrlPa = Ext->DmaPa + offsetof(HAOTIAN_UFS_DMA, Utrl);
    Ext->UcdPaBase = Ext->DmaPa + offsetof(HAOTIAN_UFS_DMA, Ucd);
    Ext->ScratchPa = Ext->DmaPa + offsetof(HAOTIAN_UFS_DMA, Scratch);

    UFS_LOG("FindAdapter OK: MMIO=%p DmaVa=%p DmaPa=0x%llx Dump=%u\n",
            Ext->MmioBase, Ext->DmaVa, Ext->DmaPa, Ext->DumpMode);
    return SP_RETURN_FOUND;
}

static BOOLEAN HaotianUfsInitialize(PVOID DeviceExtension) {
    PHAOTIAN_UFS_EXT Ext = (PHAOTIAN_UFS_EXT)DeviceExtension;

    ULONG cap = HciRead(Ext, UFS_REG_CAP);
    ULONG ver = HciRead(Ext, UFS_REG_VER);
    ULONG hcs = HciRead(Ext, UFS_REG_HCS);
    ULONG hce = HciRead(Ext, UFS_REG_HCE);
    ULONG mcfg = HciRead(Ext, UFS_REG_MEM_CFG);
    UFS_LOG("HwInitialize CAP=%08x VER=%08x HCS=%08x HCE=%08x MCFG=%08x\n",
            cap, ver, hcs, hce, mcfg);

    if ((hce & 1U) == 0) {
        UFS_LOG("FATAL: UFS HCE is 0 at handoff!\n");
        return FALSE;
    }

    HciWrite(Ext, UFS_REG_IE, 0);
    if (!QuiesceController(Ext)) {
        UFS_LOG("QuiesceController failed!\n");
        return FALSE;
    }

    // Disable autonomous auto-hibern8 so link remains active cleanly
    HciWrite(Ext, UFS_REG_AHIT, 0);

    if (!EnsureLinkAwake(Ext)) {
        UFS_LOG("EnsureLinkAwake failed! HCS=%08x\n", HciRead(Ext, UFS_REG_HCS));
        return FALSE;
    }

    // Clear pending completion/interrupt statuses and program our UTRL
    HciWrite(Ext, UFS_REG_UTRLCNR, 0xFFFFFFFFU);
    HciWrite(Ext, UFS_REG_IS, 0xFFFFFFFFU);
    HciWrite(Ext, UFS_REG_UTRLBA, (ULONG)(Ext->UtrlPa & 0xFFFFFFFFULL));
    HciWrite(Ext, UFS_REG_UTRLBAU, (ULONG)(Ext->UtrlPa >> 32));
    HciWrite(Ext, UFS_REG_UTRLRSR, 1U);

    BOOLEAN rsrReady = FALSE;
    for (ULONG i = 0; i < 10000; i++) {
        if (HciRead(Ext, UFS_REG_UTRLRSR) & 1U) {
            rsrReady = TRUE;
            break;
        }
        StorPortStallExecution(1);
    }
    if (!rsrReady) {
        UFS_LOG("UTRLRSR failed to start!\n");
        return FALSE;
    }

    if (!AdminSendNop(Ext)) {
        UFS_LOG("UFS NOP OUT handshake failed! IS=%08x HCS=%08x\n",
                HciRead(Ext, UFS_REG_IS), HciRead(Ext, UFS_REG_HCS));
        return FALSE;
    }

    if (!AdminEnsureDeviceActive(Ext)) {
        UFS_LOG("UFS EnsureDeviceActive failed!\n");
        return FALSE;
    }

    if (!DiscoverOuterWindowsPartition(Ext)) {
        return FALSE;
    }

    if (Ext->DiagMsrPhysLba > 1ULL && Ext->DiagMsrPhysLba < 0xFFFFFFFFULL) {
        UCHAR cdb[16];
        UCHAR *logBuf = Ext->DmaVa->Scratch;
        memset(cdb, 0, sizeof(cdb));
        memset(logBuf, 0, HAOTIAN_UFS_BLOCK_SIZE);
        static const char hdr[] = "=== HAOTIANUFS MSR BREADCRUMB: HwInitialize OK v2 ===\n";
        memcpy(logBuf, hdr, sizeof(hdr) - 1U);
        PutLe32(logBuf + 64, cap);
        PutLe32(logBuf + 68, ver);
        PutLe32(logBuf + 72, hcs);
        PutLe32(logBuf + 76, hce);
        PutLe32(logBuf + 80, mcfg);
        PutLe32(logBuf + 84, (ULONG)Ext->WinStartLba);
        PutLe32(logBuf + 88, (ULONG)Ext->WinBlockCount);
        PutLe32(logBuf + 92, (ULONG)Ext->DumpMode);
        cdb[0] = 0x2A; // WRITE(10)
        PutBe32(cdb + 2, (ULONG)Ext->DiagMsrPhysLba);
        PutBe16(cdb + 7, 1U);
        (VOID)AdminScsiCommand(Ext, 0, cdb, Ext->ScratchPa, HAOTIAN_UFS_BLOCK_SIZE, TRUE);

        // Clear SRB trace sector so only current boot's SRBs appear
        memset(logBuf, 0, HAOTIAN_UFS_BLOCK_SIZE);
        PutBe32(cdb + 2, (ULONG)(Ext->DiagMsrPhysLba - 1ULL));
        (VOID)AdminScsiCommand(Ext, 0, cdb, Ext->ScratchPa, HAOTIAN_UFS_BLOCK_SIZE, TRUE);
    }

    HciWrite(Ext, UFS_REG_UTRLCNR, 0xFFFFFFFFU);
    HciWrite(Ext, UFS_REG_IS, 0xFFFFFFFFU);
    if (!Ext->DumpMode) {
        HciWrite(Ext, UFS_REG_IE,
                 UFS_IS_UTRCS | UFS_IS_UE | UFS_IS_DFES | UFS_IS_HCFES | UFS_IS_SBFES | UFS_IS_CEFES);
    }

    Ext->Initialized = TRUE;
    UFS_LOG("HwInitialize COMPLETE!\n");
    return TRUE;
}

static BOOLEAN CompleteFinishedSlots(PHAOTIAN_UFS_EXT Ext) {
    ULONG isVal = HciRead(Ext, UFS_REG_IS);
    ULONG cnrVal = HciRead(Ext, UFS_REG_UTRLCNR);
    ULONG dbrVal = HciRead(Ext, UFS_REG_UTRLDBR);

    ULONG doneMask = Ext->ActiveSlotMask & ~dbrVal;
    if (doneMask == 0 && isVal == 0) {
        return FALSE;
    }

    if (doneMask != 0) {
        HciWrite(Ext, UFS_REG_UTRLCNR, doneMask | (cnrVal & doneMask));
    }
    if (isVal != 0) {
        HciWrite(Ext, UFS_REG_IS, isVal);
    }
    __builtin_arm_dmb(0xF);

    for (ULONG slot = 0; slot < HAOTIAN_UFS_IO_SLOTS; slot++) {
        ULONG bit = (1U << slot);
        if ((doneMask & bit) == 0) {
            continue;
        }
        PSCSI_REQUEST_BLOCK srb = Ext->SlotSrb[slot];
        Ext->SlotSrb[slot] = NULL;
        Ext->ActiveSlotMask &= ~bit;
        if (srb == NULL) {
            continue;
        }

        PHAOTIAN_SRB_EXT srbExt = (PHAOTIAN_SRB_EXT)srb->SrbExtension;
        ULONG reqBytes = (srbExt != NULL) ? srbExt->RequestedBytes : srb->DataTransferLength;
        const UCHAR *trd = Ext->DmaVa->Utrl[slot];
        const UCHAR *rsp = Ext->DmaVa->Ucd[slot] + HAOTIAN_UFS_RESP_OFFSET;

        ULONG ocs = GetLe32(trd + 8) & 0xFFU;
        UCHAR respType = rsp[0] & 0x3FU;
        UCHAR respCode = rsp[6];
        UCHAR scsiStat = rsp[7];
        ULONG residual = GetBe32(rsp + 12);

        if (ocs == 0 && respType == 0x21U && respCode == 0 && scsiStat == SCSISTAT_GOOD) {
            srb->ScsiStatus = SCSISTAT_GOOD;
            if ((rsp[1] & 0x20U) != 0 && residual <= reqBytes) {
                srb->DataTransferLength = reqBytes - residual;
            } else {
                srb->DataTransferLength = reqBytes;
            }
            srb->SrbStatus = SRB_STATUS_SUCCESS;
            if (srb->Cdb[0] == 0x28U || srb->Cdb[0] == 0x88U || srb->Cdb[0] == 0x08U || srb->Cdb[0] == 0xA8U) {
                Ext->DiagReadCount++;
            } else if (srb->Cdb[0] == 0x2AU || srb->Cdb[0] == 0x8AU || srb->Cdb[0] == 0x0AU || srb->Cdb[0] == 0xAAU) {
                Ext->DiagWriteCount++;
            }
            DiagRecordSrb(Ext, srb, GetBe32(srb->Cdb + 2), FALSE);
        } else if (ocs == 0 && respType == 0x21U && scsiStat == SCSISTAT_CHECK_CONDITION) {
            USHORT senseLen = ((USHORT)rsp[32] << 8) | rsp[33];
            srb->ScsiStatus = SCSISTAT_CHECK_CONDITION;
            srb->SrbStatus = SRB_STATUS_ERROR;
            if (senseLen > 0 && senseLen <= 32U && srb->SenseInfoBuffer != NULL && srb->SenseInfoBufferLength > 0) {
                ULONG copyLen = (senseLen < srb->SenseInfoBufferLength) ? senseLen : srb->SenseInfoBufferLength;
                memset(srb->SenseInfoBuffer, 0, srb->SenseInfoBufferLength);
                memcpy(srb->SenseInfoBuffer, rsp + 34, copyLen);
                srb->SrbStatus |= SRB_STATUS_AUTOSENSE_VALID;
            }
            DiagRecordSrb(Ext, srb, ocs | ((ULONG)respCode << 8) | ((ULONG)scsiStat << 16), TRUE);
        } else {
            UFS_LOG("IO err slot=%u cdb0=%02x ocs=%02x rt=%02x rc=%02x st=%02x\n",
                    slot, srb->Cdb[0], ocs, respType, respCode, scsiStat);
            srb->ScsiStatus = scsiStat;
            srb->SrbStatus = SRB_STATUS_ERROR;
            DiagRecordSrb(Ext, srb, ocs | ((ULONG)respCode << 8) | ((ULONG)scsiStat << 16), TRUE);
        }

        StorPortNotification(RequestComplete, Ext, srb);
    }

    return TRUE;
}

static BOOLEAN HaotianUfsInterrupt(PVOID DeviceExtension) {
    PHAOTIAN_UFS_EXT Ext = (PHAOTIAN_UFS_EXT)DeviceExtension;
    if (!Ext->Initialized || Ext->MmioBase == NULL) {
        return FALSE;
    }
    return CompleteFinishedSlots(Ext);
}

// Under StorSynchronizeHalfDuplex, Storport already holds the interrupt spinlock
// when invoking HwStorTimer, so CompleteFinishedSlots must be called directly.
static VOID HaotianUfsWatchdogTimer(PVOID DeviceExtension) {
    PHAOTIAN_UFS_EXT Ext = (PHAOTIAN_UFS_EXT)DeviceExtension;
    Ext->TimerArmed = FALSE;
    if (!Ext->Initialized || Ext->MmioBase == NULL) {
        return;
    }
    (VOID)CompleteFinishedSlots(Ext);
    ArmWatchdogIfNeeded(Ext);
}

static LONG AllocateIoSlot(PHAOTIAN_UFS_EXT Ext) {
    ULONG dbr = HciRead(Ext, UFS_REG_UTRLDBR);
    ULONG busy = Ext->ActiveSlotMask | dbr;
    for (ULONG slot = 0; slot < HAOTIAN_UFS_IO_SLOTS; slot++) {
        if ((busy & (1U << slot)) == 0) {
            return (LONG)slot;
        }
    }
    return -1;
}

static PVOID GetSrbSystemBuffer(PHAOTIAN_UFS_EXT Ext, PSCSI_REQUEST_BLOCK Srb) {
    if (Srb->DataBuffer == NULL || Srb->DataTransferLength == 0) {
        return NULL;
    }
    if (((ULONG_PTR)Srb->DataBuffer & 0xFFFF000000000000ULL) != 0ULL) {
        return Srb->DataBuffer;
    }
    ULONG physLen = Srb->DataTransferLength;
    STOR_PHYSICAL_ADDRESS pa = StorPortGetPhysicalAddress(Ext, Srb, Srb->DataBuffer, &physLen);
    if (pa.QuadPart != 0) {
        PVOID va = StorPortGetVirtualAddress(Ext, pa);
        if (va != NULL) {
            return va;
        }
    }
    return Srb->DataBuffer;
}

static VOID HandleInquiry(PHAOTIAN_UFS_EXT Ext, PSCSI_REQUEST_BLOCK Srb) {
    UCHAR *buf = (UCHAR *)GetSrbSystemBuffer(Ext, Srb);
    ULONG allocLen = Srb->DataTransferLength;
    if (buf == NULL || allocLen == 0) {
        Srb->DataTransferLength = 0;
        Srb->ScsiStatus = SCSISTAT_GOOD;
        Srb->SrbStatus = SRB_STATUS_SUCCESS;
        return;
    }
    memset(buf, 0, allocLen);

    if ((Srb->Cdb[1] & 0x01U) == 0) {
        if (Srb->Cdb[2] != 0) {
            SetSenseData(Srb, 0x05, 0x24, 0x00); // INVALID FIELD IN CDB
            return;
        }
        UCHAR stdInq[36];
        memset(stdInq, 0, sizeof(stdInq));
        stdInq[0] = 0x00; // Direct-access block device
        stdInq[1] = 0x00; // Non-removable
        stdInq[2] = 0x06; // SPC-4
        stdInq[3] = 0x02; // Response format 2
        stdInq[4] = 31;   // Additional length
        stdInq[7] = 0x02; // CmdQue = 1
        memcpy(stdInq + 8,  "XIAOMI  ", 8);
        memcpy(stdInq + 16, "HAOTIAN UFS WIN ", 16);
        memcpy(stdInq + 32, "0400", 4);

        ULONG copy = (allocLen < sizeof(stdInq)) ? allocLen : (ULONG)sizeof(stdInq);
        memcpy(buf, stdInq, copy);
        Srb->DataTransferLength = copy;
        Srb->ScsiStatus = SCSISTAT_GOOD;
        Srb->SrbStatus = SRB_STATUS_SUCCESS;
        return;
    }

    // EVPD pages
    UCHAR page = Srb->Cdb[2];
    UCHAR vpd[64];
    ULONG vpdLen = 0;
    memset(vpd, 0, sizeof(vpd));

    if (page == 0x00) {
        vpd[0] = 0x00;
        vpd[1] = 0x00;
        vpd[3] = 5;
        vpd[4] = 0x00;
        vpd[5] = 0x80;
        vpd[6] = 0x83;
        vpd[7] = 0xB0;
        vpd[8] = 0xB1;
        vpdLen = 9;
    } else if (page == 0x80) {
        static const char serial[] = "HTN8750WIN35";
        vpd[0] = 0x00;
        vpd[1] = 0x80;
        vpd[3] = 12;
        memcpy(vpd + 4, serial, 12);
        vpdLen = 16;
    } else if (page == 0x83) {
        static const char idStr[] = "XIAOMI  HAOTIAN-WIN-SDA35   "; // 28 bytes
        vpd[0] = 0x00;
        vpd[1] = 0x83;
        vpd[3] = 32; // 4-byte descriptor header + 28-byte ID
        vpd[4] = 0x02; // CodeSet = ASCII
        vpd[5] = 0x01; // IdentifierType = T10 Vendor ID
        vpd[6] = 0x00;
        vpd[7] = 28;
        memcpy(vpd + 8, idStr, 28);
        vpdLen = 36;
    } else if (page == 0xB0) {
        // Block Limits VPD (64 bytes)
        vpd[0] = 0x00;
        vpd[1] = 0xB0;
        PutBe16(vpd + 2, 0x003C);
        PutBe16(vpd + 6, 1);    // Optimal transfer length granularity = 1 block (4 KiB)
        PutBe32(vpd + 8, 128);  // Maximum transfer length = 128 blocks (512 KiB)
        PutBe32(vpd + 12, 64);  // Optimal transfer length = 64 blocks (256 KiB)
        vpdLen = 64;
    } else if (page == 0xB1) {
        // Block Device Characteristics VPD (64 bytes)
        vpd[0] = 0x00;
        vpd[1] = 0xB1;
        PutBe16(vpd + 2, 0x003C);
        PutBe16(vpd + 4, 0x0001); // Non-rotating medium (SSD)
        vpdLen = 64;
    } else {
        SetSenseData(Srb, 0x05, 0x24, 0x00); // Unsupported VPD page
        return;
    }

    ULONG copy = (allocLen < vpdLen) ? allocLen : vpdLen;
    memcpy(buf, vpd, copy);
    Srb->DataTransferLength = copy;
    Srb->ScsiStatus = SCSISTAT_GOOD;
    Srb->SrbStatus = SRB_STATUS_SUCCESS;
}

static VOID HandleModeSense(PHAOTIAN_UFS_EXT Ext, PSCSI_REQUEST_BLOCK Srb, BOOLEAN Mode10) {
    UCHAR *buf = (UCHAR *)GetSrbSystemBuffer(Ext, Srb);
    ULONG allocLen = Srb->DataTransferLength;
    UCHAR pageCode = Srb->Cdb[2] & 0x3FU;
    UCHAR subPage = Srb->Cdb[3];

    if ((subPage != 0 && !(pageCode == 0x3F && subPage == 0xFF)) ||
        (pageCode != 0x00 && pageCode != 0x08 && pageCode != 0x0A && pageCode != 0x1C && pageCode != 0x3F)) {
        SetSenseData(Srb, 0x05, 0x24, 0x00);
        return;
    }

    UCHAR tmp[64];
    memset(tmp, 0, sizeof(tmp));
    ULONG hdrLen = Mode10 ? 8U : 4U;
    ULONG pos = hdrLen;

    // Device-Specific Parameter: DPOFUA = 0x10 (WriteProtect = 0)
    tmp[Mode10 ? 3 : 2] = 0x10;

    if (pageCode == 0x08 || pageCode == 0x3F) {
        tmp[pos + 0] = 0x08; // Caching Mode Page
        tmp[pos + 1] = 0x12; // 18 bytes
        tmp[pos + 2] = 0x04; // WCE = 1
        pos += 20U;
    }
    if (pageCode == 0x0A || pageCode == 0x3F) {
        tmp[pos + 0] = 0x0A; // Control Mode Page
        tmp[pos + 1] = 0x0A; // 10 bytes
        pos += 12U;
    }
    if (pageCode == 0x1C || pageCode == 0x3F) {
        tmp[pos + 0] = 0x1C; // Informational Exceptions Control Mode Page
        tmp[pos + 1] = 0x0A; // 10 bytes
        pos += 12U;
    }

    if (Mode10) {
        PutBe16(tmp + 0, (USHORT)(pos - 2U));
    } else {
        tmp[0] = (UCHAR)(pos - 1U);
    }

    if (buf != NULL && allocLen > 0) {
        ULONG copy = (allocLen < pos) ? allocLen : pos;
        memset(buf, 0, allocLen);
        memcpy(buf, tmp, copy);
        Srb->DataTransferLength = copy;
    } else {
        Srb->DataTransferLength = 0;
    }
    Srb->ScsiStatus = SCSISTAT_GOOD;
    Srb->SrbStatus = SRB_STATUS_SUCCESS;
}

static BOOLEAN ParseReadWriteCdb(
    const UCHAR Cdb[16],
    ULONGLONG *RelLba,
    ULONG *Blocks,
    BOOLEAN *IsWrite,
    BOOLEAN *Fua
) {
    UCHAR op = Cdb[0];
    *IsWrite = FALSE;
    *Fua = FALSE;

    switch (op) {
        case 0x08: // READ(6)
        case 0x0A: // WRITE(6)
            *IsWrite = (op == 0x0A);
            *RelLba = (((ULONGLONG)(Cdb[1] & 0x1FU)) << 16) | ((ULONGLONG)Cdb[2] << 8) | Cdb[3];
            *Blocks = (Cdb[4] == 0) ? 256U : (ULONG)Cdb[4];
            return TRUE;

        case 0x28: // READ(10)
        case 0x2A: // WRITE(10)
            *IsWrite = (op == 0x2A);
            *Fua = ((Cdb[1] & 0x08U) != 0);
            *RelLba = (ULONGLONG)GetBe32(Cdb + 2);
            *Blocks = ((ULONG)Cdb[7] << 8) | Cdb[8];
            return TRUE;

        case 0xA8: // READ(12)
        case 0xAA: // WRITE(12)
            *IsWrite = (op == 0xAA);
            *Fua = ((Cdb[1] & 0x08U) != 0);
            *RelLba = (ULONGLONG)GetBe32(Cdb + 2);
            *Blocks = GetBe32(Cdb + 6);
            return TRUE;

        case 0x88: // READ(16)
        case 0x8A: // WRITE(16)
            *IsWrite = (op == 0x8A);
            *Fua = ((Cdb[1] & 0x08U) != 0);
            *RelLba = GetBe64(Cdb + 2);
            *Blocks = GetBe32(Cdb + 10);
            return TRUE;

        default:
            return FALSE;
    }
}

// Fast-poll UFS 4.0 doorbell completion (typically 15-250 us) so early boot I/O
// never stalls even if GIC SPI delivery is delayed; falls back to IRQ + RequestTimerCall.
static VOID RingDoorbellAndWaitOrArm(PHAOTIAN_UFS_EXT Ext, ULONG SlotBit) {
    HciWrite(Ext, UFS_REG_UTRLCNR, SlotBit);
    HciWrite(Ext, UFS_REG_UTRLDBR, SlotBit);

    ULONG fastPolls = 500U;
    for (ULONG i = 0; i < fastPolls; i++) {
        if ((HciRead(Ext, UFS_REG_UTRLDBR) & SlotBit) == 0) {
            (VOID)CompleteFinishedSlots(Ext);
            return;
        }
        StorPortStallExecution(1);
    }

    ULONG slowPolls = Ext->DumpMode ? 500000U : 10000U; // 5s in dump mode, 100ms in normal mode
    for (ULONG i = 0; i < slowPolls; i++) {
        if ((HciRead(Ext, UFS_REG_UTRLDBR) & SlotBit) == 0) {
            (VOID)CompleteFinishedSlots(Ext);
            return;
        }
        StorPortStallExecution(10);
    }

    ArmWatchdogIfNeeded(Ext);
}

static VOID SubmitAsyncSyncCache(PHAOTIAN_UFS_EXT Ext, PSCSI_REQUEST_BLOCK Srb) {
    LONG slot = AllocateIoSlot(Ext);
    if (slot < 0) {
        Srb->SrbStatus = SRB_STATUS_BUSY;
        DiagRecordSrb(Ext, Srb, 0xBEEF0001U, TRUE);
        StorPortNotification(RequestComplete, Ext, Srb);
        return;
    }

    UCHAR tag = (UCHAR)(slot + 1);
    InitSlotHeaders(Ext, (ULONG)slot, 0x11000000U, 0);
    UCHAR *ucd = Ext->DmaVa->Ucd[slot];
    ucd[0] = 0x01;
    ucd[1] = 0x00;
    ucd[2] = 0x00; // UFS LUN 0
    ucd[3] = tag;
    ucd[16] = 0x35; // SYNCHRONIZE CACHE(10), full LUN

    PHAOTIAN_SRB_EXT srbExt = (PHAOTIAN_SRB_EXT)Srb->SrbExtension;
    if (srbExt != NULL) {
        srbExt->Slot = (ULONG)slot;
        srbExt->RequestedBytes = 0;
    }

    ULONG bit = (1U << (ULONG)slot);
    Ext->SlotSrb[slot] = Srb;
    Ext->ActiveSlotMask |= bit;
    RingDoorbellAndWaitOrArm(Ext, bit);
}

static VOID SubmitAsyncReadWrite(
    PHAOTIAN_UFS_EXT Ext,
    PSCSI_REQUEST_BLOCK Srb,
    ULONGLONG RelLba,
    ULONG Blocks,
    BOOLEAN IsWrite,
    BOOLEAN Fua
) {
    if (Blocks == 0) {
        Srb->DataTransferLength = 0;
        Srb->ScsiStatus = SCSISTAT_GOOD;
        Srb->SrbStatus = SRB_STATUS_SUCCESS;
        DiagRecordSrb(Ext, Srb, (ULONG)RelLba, FALSE);
        StorPortNotification(RequestComplete, Ext, Srb);
        return;
    }

    // Strict hardware-enforced partition slice bounds check
    if (RelLba >= Ext->WinBlockCount || Blocks > (Ext->WinBlockCount - RelLba)) {
        UFS_LOG("REJECTED out-of-bounds LBA=%llu Blocks=%u (Max=%llu)\n",
                RelLba, Blocks, Ext->WinBlockCount);
        SetSenseData(Srb, 0x05, 0x21, 0x00); // LBA OUT OF RANGE
        DiagRecordSrb(Ext, Srb, (ULONG)RelLba, TRUE);
        StorPortNotification(RequestComplete, Ext, Srb);
        return;
    }

    ULONGLONG physLba = Ext->WinStartLba + RelLba;
    ULONGLONG xferBytes64 = (ULONGLONG)Blocks * HAOTIAN_UFS_BLOCK_SIZE;
    if (xferBytes64 > HAOTIAN_UFS_MAX_XFER_BYTES || xferBytes64 > Srb->DataTransferLength) {
        SetSenseData(Srb, 0x05, 0x24, 0x00);
        DiagRecordSrb(Ext, Srb, (ULONG)xferBytes64, TRUE);
        StorPortNotification(RequestComplete, Ext, Srb);
        return;
    }
    ULONG xferBytes = (ULONG)xferBytes64;

    PSTOR_SCATTER_GATHER_LIST sgl = StorPortGetScatterGatherList(Ext, Srb);
    if (sgl == NULL || sgl->NumberOfElements == 0) {
        Srb->SrbStatus = SRB_STATUS_ERROR;
        DiagRecordSrb(Ext, Srb, 0xBEEF0002U, TRUE);
        StorPortNotification(RequestComplete, Ext, Srb);
        return;
    }

    LONG slot = AllocateIoSlot(Ext);
    if (slot < 0) {
        Srb->SrbStatus = SRB_STATUS_BUSY;
        DiagRecordSrb(Ext, Srb, 0xBEEF0003U, TRUE);
        StorPortNotification(RequestComplete, Ext, Srb);
        return;
    }

    UCHAR *ucd = Ext->DmaVa->Ucd[slot];
    UCHAR *prdt = ucd + HAOTIAN_UFS_PRDT_OFFSET;
    ULONG prdtCount = 0;
    ULONG rem = xferBytes;

    for (ULONG i = 0; i < sgl->NumberOfElements && rem > 0; i++) {
        ULONGLONG elemPa = (ULONGLONG)sgl->List[i].PhysicalAddress.QuadPart;
        ULONG elemLen = sgl->List[i].Length;
        if (elemLen > rem) {
            elemLen = rem;
        }
        if ((elemPa & 3ULL) != 0 || elemLen == 0) {
            Srb->SrbStatus = SRB_STATUS_ERROR;
            DiagRecordSrb(Ext, Srb, 0xBEEF0004U, TRUE);
            StorPortNotification(RequestComplete, Ext, Srb);
            return;
        }
        while (elemLen > 0) {
            if (prdtCount >= HAOTIAN_UFS_MAX_PRDT) {
                Srb->SrbStatus = SRB_STATUS_ERROR;
                DiagRecordSrb(Ext, Srb, 0xBEEF0005U, TRUE);
                StorPortNotification(RequestComplete, Ext, Srb);
                return;
            }
            ULONG chunk = (elemLen > HAOTIAN_UFS_PRDT_MAX_BYTES) ? HAOTIAN_UFS_PRDT_MAX_BYTES : elemLen;
            PutLe32(prdt + 0, (ULONG)(elemPa & 0xFFFFFFFFULL));
            PutLe32(prdt + 4, (ULONG)(elemPa >> 32));
            PutLe32(prdt + 8, 0);
            PutLe32(prdt + 12, chunk - 1U);
            prdt += 16;
            prdtCount++;
            elemPa += chunk;
            elemLen -= chunk;
            rem -= chunk;
        }
    }

    if (rem != 0 || prdtCount == 0) {
        Srb->SrbStatus = SRB_STATUS_ERROR;
        DiagRecordSrb(Ext, Srb, 0xBEEF0006U, TRUE);
        StorPortNotification(RequestComplete, Ext, Srb);
        return;
    }

    ULONG dw0 = IsWrite ? 0x13000000U : 0x15000000U;
    InitSlotHeaders(Ext, (ULONG)slot, dw0, prdtCount);

    ucd[0] = 0x01;
    ucd[1] = IsWrite ? 0x20U : 0x40U;
    ucd[2] = 0x00; // UFS LUN 0
    ucd[3] = (UCHAR)(slot + 1);
    PutBe32(ucd + 12, xferBytes);

    UCHAR *cdb = ucd + 16;
    if (physLba <= 0xFFFFFFFFULL && Blocks <= 0xFFFFU) {
        cdb[0] = IsWrite ? 0x2AU : 0x28U; // WRITE(10) / READ(10)
        cdb[1] = Fua ? 0x08U : 0x00U;
        PutBe32(cdb + 2, (ULONG)physLba);
        PutBe16(cdb + 7, (USHORT)Blocks);
    } else {
        cdb[0] = IsWrite ? 0x8AU : 0x88U; // WRITE(16) / READ(16)
        cdb[1] = Fua ? 0x08U : 0x00U;
        PutBe64(cdb + 2, physLba);
        PutBe32(cdb + 10, Blocks);
    }

    PHAOTIAN_SRB_EXT srbExt = (PHAOTIAN_SRB_EXT)Srb->SrbExtension;
    if (srbExt != NULL) {
        srbExt->Slot = (ULONG)slot;
        srbExt->RequestedBytes = xferBytes;
    }

    ULONG bit = (1U << (ULONG)slot);
    Ext->SlotSrb[slot] = Srb;
    Ext->ActiveSlotMask |= bit;
    RingDoorbellAndWaitOrArm(Ext, bit);
}

static BOOLEAN HaotianUfsBuildIo(PVOID DeviceExtension, PSCSI_REQUEST_BLOCK Srb) {
    (VOID)DeviceExtension;
    (VOID)Srb;
    return TRUE;
}

static BOOLEAN HaotianUfsStartIo(PVOID DeviceExtension, PSCSI_REQUEST_BLOCK Srb) {
    PHAOTIAN_UFS_EXT Ext = (PHAOTIAN_UFS_EXT)DeviceExtension;

    // Opportunistically retire any already-finished slots
    if (Ext->Initialized && Ext->ActiveSlotMask != 0) {
        (VOID)CompleteFinishedSlots(Ext);
    }

    ULONG diagExtra = 0;

    switch (Srb->Function) {
        case SRB_FUNCTION_PNP: {
            PSCSI_PNP_REQUEST_BLOCK pnp = (PSCSI_PNP_REQUEST_BLOCK)Srb;
            diagExtra = (pnp->PnPAction & 0xFFFFU) | ((pnp->SrbPnPFlags & 0xFFFFU) << 16);
            if ((pnp->SrbPnPFlags & SRB_PNP_FLAGS_ADAPTER_REQUEST) == 0 &&
                (Srb->PathId != 0 || Srb->TargetId != 0 || Srb->Lun != 0)) {
                Srb->SrbStatus = SRB_STATUS_NO_DEVICE;
                break;
            }
            if (pnp->PnPAction == StorQueryCapabilities &&
                (pnp->SrbPnPFlags & SRB_PNP_FLAGS_ADAPTER_REQUEST) == 0 &&
                pnp->DataTransferLength >= 8U) {
                PSTOR_DEVICE_CAPABILITIES_EX caps = (PSTOR_DEVICE_CAPABILITIES_EX)GetSrbSystemBuffer(Ext, Srb);
                if (caps != NULL) {
                    // Matches storufs.sys (0x14000d048..0x14000d070) for internal LUN 0 boot disk
                    caps->DeviceD1 = 0;
                    caps->DeviceD2 = 0;
                    caps->LockSupported = 0;
                    caps->EjectSupported = 0;
                    caps->Removable = 0;
                    caps->DockDevice = 0;
                    caps->UniqueID = 0;
                    caps->SilentInstall = 1;
                    caps->SurpriseRemovalOK = 0;
                    caps->NoDisplayInUI = 0;
                }
            }
            Srb->SrbStatus = SRB_STATUS_SUCCESS;
            break;
        }

        case SRB_FUNCTION_POWER:
            Srb->SrbStatus = SRB_STATUS_SUCCESS;
            break;

        case SRB_FUNCTION_IO_CONTROL:
            Srb->SrbStatus = SRB_STATUS_INVALID_REQUEST;
            break;

        case SRB_FUNCTION_WMI:
            Srb->SrbStatus = SRB_STATUS_INVALID_REQUEST;
            break;

        case SRB_FUNCTION_FLUSH:
        case SRB_FUNCTION_SHUTDOWN:
            if (Ext->Initialized && Srb->PathId == 0 && Srb->TargetId == 0 && Srb->Lun == 0) {
                SubmitAsyncSyncCache(Ext, Srb);
                return TRUE;
            }
            Srb->SrbStatus = SRB_STATUS_SUCCESS;
            break;

        case SRB_FUNCTION_RESET_BUS:
        case SRB_FUNCTION_RESET_DEVICE:
        case SRB_FUNCTION_RESET_LOGICAL_UNIT:
        case SRB_FUNCTION_FLUSH_QUEUE:
            if (Ext->Initialized) {
                (VOID)CompleteFinishedSlots(Ext);
            }
            Srb->SrbStatus = SRB_STATUS_SUCCESS;
            break;

        case SRB_FUNCTION_EXECUTE_SCSI: {
            if (!Ext->Initialized || Srb->PathId != 0 || Srb->TargetId != 0 || Srb->Lun != 0) {
                Srb->SrbStatus = SRB_STATUS_NO_DEVICE;
                break;
            }

            ULONGLONG relLba = 0;
            ULONG blocks = 0;
            BOOLEAN isWrite = FALSE;
            BOOLEAN fua = FALSE;
            if (ParseReadWriteCdb(Srb->Cdb, &relLba, &blocks, &isWrite, &fua)) {
                SubmitAsyncReadWrite(Ext, Srb, relLba, blocks, isWrite, fua);
                return TRUE;
            }

            UCHAR op = Srb->Cdb[0];
            diagExtra = ((ULONG)Srb->Cdb[2] << 8) | Srb->Cdb[3];
            switch (op) {
                case 0x00: // TEST UNIT READY
                case 0x1B: // START STOP UNIT
                case 0x2F: // VERIFY(10)
                case 0x8F: // VERIFY(16)
                    Srb->DataTransferLength = 0;
                    Srb->ScsiStatus = SCSISTAT_GOOD;
                    Srb->SrbStatus = SRB_STATUS_SUCCESS;
                    break;

                case 0x03: { // REQUEST SENSE
                    UCHAR *buf = (UCHAR *)GetSrbSystemBuffer(Ext, Srb);
                    if (buf != NULL && Srb->DataTransferLength > 0) {
                        memset(buf, 0, Srb->DataTransferLength);
                        buf[0] = 0x70;
                        if (Srb->DataTransferLength > 7) {
                            buf[7] = 0x0A;
                        }
                    }
                    Srb->ScsiStatus = SCSISTAT_GOOD;
                    Srb->SrbStatus = SRB_STATUS_SUCCESS;
                    break;
                }

                case 0x12: // INQUIRY
                    HandleInquiry(Ext, Srb);
                    break;

                case 0xA0: { // REPORT LUNS
                    UCHAR *buf = (UCHAR *)GetSrbSystemBuffer(Ext, Srb);
                    ULONG allocLen = Srb->DataTransferLength;
                    if (buf != NULL && allocLen > 0) {
                        UCHAR rl[16];
                        memset(rl, 0, sizeof(rl));
                        PutBe32(rl + 0, 8U); // 1 LUN (LUN 0 = 8 zero bytes at +8)
                        ULONG copy = (allocLen < sizeof(rl)) ? allocLen : (ULONG)sizeof(rl);
                        memset(buf, 0, allocLen);
                        memcpy(buf, rl, copy);
                        Srb->DataTransferLength = copy;
                        Srb->ScsiStatus = SCSISTAT_GOOD;
                        Srb->SrbStatus = SRB_STATUS_SUCCESS;
                    } else {
                        SetSenseData(Srb, 0x05, 0x24, 0x00);
                    }
                    break;
                }

                case 0x25: { // READ CAPACITY(10)
                    UCHAR *buf = (UCHAR *)GetSrbSystemBuffer(Ext, Srb);
                    if (buf == NULL || Srb->DataTransferLength < 8U) {
                        SetSenseData(Srb, 0x05, 0x24, 0x00);
                        break;
                    }
                    ULONGLONG last = Ext->WinBlockCount - 1ULL;
                    PutBe32(buf + 0, (last > 0xFFFFFFFFULL) ? 0xFFFFFFFFUL : (ULONG)last);
                    PutBe32(buf + 4, HAOTIAN_UFS_BLOCK_SIZE);
                    Srb->DataTransferLength = 8U;
                    Srb->ScsiStatus = SCSISTAT_GOOD;
                    Srb->SrbStatus = SRB_STATUS_SUCCESS;
                    break;
                }

                case 0x9E: { // SERVICE ACTION IN(16)
                    if ((Srb->Cdb[1] & 0x1FU) != 0x10U) {
                        SetSenseData(Srb, 0x05, 0x24, 0x00);
                        break;
                    }
                    UCHAR *buf = (UCHAR *)GetSrbSystemBuffer(Ext, Srb);
                    ULONG allocLen = Srb->DataTransferLength;
                    if (buf == NULL || allocLen < 12U) {
                        SetSenseData(Srb, 0x05, 0x24, 0x00);
                        break;
                    }
                    UCHAR rc16[32];
                    memset(rc16, 0, sizeof(rc16));
                    PutBe64(rc16 + 0, Ext->WinBlockCount - 1ULL);
                    PutBe32(rc16 + 8, HAOTIAN_UFS_BLOCK_SIZE);
                    ULONG copy = (allocLen < sizeof(rc16)) ? allocLen : (ULONG)sizeof(rc16);
                    memset(buf, 0, allocLen);
                    memcpy(buf, rc16, copy);
                    Srb->DataTransferLength = copy;
                    Srb->ScsiStatus = SCSISTAT_GOOD;
                    Srb->SrbStatus = SRB_STATUS_SUCCESS;
                    break;
                }

                case 0x1A: // MODE SENSE(6)
                    HandleModeSense(Ext, Srb, FALSE);
                    break;

                case 0x5A: // MODE SENSE(10)
                    HandleModeSense(Ext, Srb, TRUE);
                    break;

                case 0x35: // SYNCHRONIZE CACHE(10)
                case 0x91: // SYNCHRONIZE CACHE(16)
                    SubmitAsyncSyncCache(Ext, Srb);
                    return TRUE;

                default:
                    SetSenseData(Srb, 0x05, 0x20, 0x00); // INVALID COMMAND OPERATION CODE
                    break;
            }
            break;
        }

        default:
            Srb->SrbStatus = SRB_STATUS_INVALID_REQUEST;
            break;
    }

    DiagRecordSrb(Ext, Srb, diagExtra, (Srb->SrbStatus != SRB_STATUS_SUCCESS && Srb->SrbStatus != SRB_STATUS_NO_DEVICE));
    StorPortNotification(RequestComplete, Ext, Srb);
    return TRUE;
}

static BOOLEAN HaotianUfsResetBus(PVOID DeviceExtension, ULONG PathId) {
    (VOID)PathId;
    PHAOTIAN_UFS_EXT Ext = (PHAOTIAN_UFS_EXT)DeviceExtension;
    if (!Ext->Initialized) {
        return TRUE;
    }
    (VOID)CompleteFinishedSlots(Ext);

    // Abort any stranded slots cleanly
    if (Ext->ActiveSlotMask != 0) {
        HciWrite(Ext, UFS_REG_UTRLCLR, ~Ext->ActiveSlotMask);
        for (ULONG slot = 0; slot < HAOTIAN_UFS_IO_SLOTS; slot++) {
            PSCSI_REQUEST_BLOCK srb = Ext->SlotSrb[slot];
            if (srb != NULL) {
                Ext->SlotSrb[slot] = NULL;
                srb->SrbStatus = SRB_STATUS_BUS_RESET;
                StorPortNotification(RequestComplete, Ext, srb);
            }
        }
        Ext->ActiveSlotMask = 0;
    }
    return TRUE;
}

static ULONG HaotianUfsAdapterControl(
    PVOID DeviceExtension,
    ULONG ControlType,
    PVOID Parameters
) {
    PHAOTIAN_UFS_EXT Ext = (PHAOTIAN_UFS_EXT)DeviceExtension;

    switch (ControlType) {
        case ScsiQuerySupportedControlTypes: {
            PSCSI_SUPPORTED_CONTROL_TYPE_LIST list = (PSCSI_SUPPORTED_CONTROL_TYPE_LIST)Parameters;
            if (list != NULL) {
                if (list->MaxControlType > ScsiQuerySupportedControlTypes)
                    list->SupportedTypeList[ScsiQuerySupportedControlTypes] = TRUE;
                if (list->MaxControlType > ScsiStopAdapter)
                    list->SupportedTypeList[ScsiStopAdapter] = TRUE;
                if (list->MaxControlType > ScsiRestartAdapter)
                    list->SupportedTypeList[ScsiRestartAdapter] = TRUE;
            }
            return ScsiAdapterControlSuccess;
        }

        case ScsiStopAdapter:
            if (Ext->Initialized && Ext->MmioBase != NULL) {
                (VOID)CompleteFinishedSlots(Ext);
                HciWrite(Ext, UFS_REG_IE, 0);
            }
            return ScsiAdapterControlSuccess;

        case ScsiRestartAdapter:
            if (Ext->MmioBase != NULL) {
                (VOID)HaotianUfsInitialize(Ext);
            }
            return ScsiAdapterControlSuccess;

        default:
            return ScsiAdapterControlUnsuccessful;
    }
}

ULONG DriverEntry(PVOID DriverObject, PVOID RegistryPath) {
    HW_INITIALIZATION_DATA hw;
    memset(&hw, 0, sizeof(hw));

    hw.HwInitializationDataSize = sizeof(HW_INITIALIZATION_DATA);
    hw.HwInitialize = (PVOID)HaotianUfsInitialize;
    hw.HwStartIo = (PVOID)HaotianUfsStartIo;
    hw.HwInterrupt = (PVOID)HaotianUfsInterrupt;
    hw.HwFindAdapter = (PVOID)HaotianUfsFindAdapter;
    hw.HwResetBus = (PVOID)HaotianUfsResetBus;
    hw.HwAdapterControl = (PVOID)HaotianUfsAdapterControl;
    hw.HwBuildIo = (PVOID)HaotianUfsBuildIo;

    hw.DeviceExtensionSize = sizeof(HAOTIAN_UFS_EXT);
    hw.SpecificLuExtensionSize = sizeof(ULONG);
    hw.SrbExtensionSize = sizeof(HAOTIAN_SRB_EXT);
    hw.NumberOfAccessRanges = 1;

    hw.MapBuffers = STOR_MAP_NON_READ_WRITE_BUFFERS;
    hw.NeedPhysicalAddresses = TRUE;
    hw.TaggedQueuing = TRUE;
    hw.AutoRequestSense = TRUE;
    hw.MultipleRequestPerLu = TRUE;
    hw.FeatureSupport = STOR_FEATURE_FULL_PNP_DEVICE_CAPABILITIES;
    hw.SrbTypeFlags = 0;     // Matches storufs.sys DriverEntry (0 = legacy SCSI_REQUEST_BLOCK)
    hw.AddressTypeFlags = 0; // Matches storufs.sys DriverEntry (0 = BTL8)

    // Matches storufs.sys DriverEntry (0x140004e2c): single registration on ACPIBus (17)
    // (or Internal when invoked in crashdump mode with RegistryPath == NULL).
    hw.AdapterInterfaceType = (RegistryPath == NULL) ? Internal : ACPIBus;
    ULONG st = StorPortInitialize(DriverObject, RegistryPath, &hw, NULL);
    UFS_LOG("DriverEntry(BusType=%u) status=0x%08x\n", hw.AdapterInterfaceType, st);
    return st;
}
