/* SPDX-License-Identifier: BSD-2-Clause-Patent
 *
 * haotianbuttons.c - Windows 11 ARM64 Generic Button Device (ACPI\ACPI0011)
 * HID Class Minidriver for Xiaomi 15 Pro (haotian / SM8750-AB).
 *
 * Exposes standard Windows HID Top-Level Collections:
 *   - Report ID 1: System Control (0x01/0x80) -> System Power Down (0x01/0x81)
 *   - Report ID 2: Consumer Control (0x0C/0x01) -> Volume Increment (0xE9) / Decrement (0xEA)
 *
 * Hardware sensing uses the APPS EE=0 read-only SPMI0 PMIC Arbiter v7 observer window:
 *   - Power (kpdpwr) & Volume Down (resin): PMK8550 pon_hlos@1300 (PPID 0x013)
 *   - Volume Up (gpio6, active-low):        PM8550  gpio6@8d00    (PPID 0x18D)
 */
#include "haotianbuttons.h"

/* =========================================================================
 * Freestanding Memory, MMIO & Telemetry Helpers
 * ========================================================================= */
static void BtnMemZero(void *dst, SIZE_T len) {
    volatile UCHAR *p = (volatile UCHAR *)dst;
    for (SIZE_T i = 0; i < len; i++) p[i] = 0;
}

static void BtnMemCopy(void *dst, const void *src, SIZE_T len) {
    UCHAR *d = (UCHAR *)dst;
    const UCHAR *s = (const UCHAR *)src;
    for (SIZE_T i = 0; i < len; i++) d[i] = s[i];
}

static inline uint32_t MmioRead32(volatile uint8_t *base, ULONG off) {
    uint32_t v = *(volatile uint32_t *)(base + off);
    __asm__ __volatile__("dmb ld" ::: "memory");
    return v;
}

static inline void MmioWrite32(volatile uint8_t *base, ULONG off, uint32_t v) {
    __asm__ __volatile__("dmb st" ::: "memory");
    *(volatile uint32_t *)(base + off) = v;
}

static void BtnWriteDebugDword(const WCHAR *name, ULONG val) {
    UNICODE_STRING keyPath, valStr;
    OBJECT_ATTRIBUTES oa;
    HANDLE hKey = NULL;
    ULONG disp = 0;
    static const WCHAR kPath[] =
        L"\\Registry\\Machine\\SYSTEM\\CurrentControlSet\\Services\\haotianbuttons\\Debug";

    RtlInitUnicodeString(&keyPath, kPath);
    BtnMemZero(&oa, sizeof(oa));
    oa.Length     = sizeof(oa);
    oa.ObjectName = &keyPath;
    oa.Attributes = OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE;
    if (!NT_SUCCESS(ZwCreateKey(&hKey, KEY_ALL_ACCESS, &oa, 0, NULL, REG_OPTION_NON_VOLATILE, &disp))) {
        return;
    }
    RtlInitUnicodeString(&valStr, name);
    ZwSetValueKey(hKey, &valStr, 0, REG_DWORD, &val, sizeof(val));
    ZwClose(hKey);
}

/* =========================================================================
 * Standard Windows HID Report Descriptor (Power + Volume Up/Down)
 * ========================================================================= */
static const UCHAR g_BtnReportDescriptor[] = {
    /* Collection 1: System Control (Power Button) */
    0x05, 0x01,       /* Usage Page (Generic Desktop) */
    0x09, 0x80,       /* Usage (System Control) */
    0xA1, 0x01,       /* Collection (Application) */
    0x85, REPORTID_POWER, /* Report ID (1) */
    0x15, 0x00,       /*   Logical Minimum (0) */
    0x25, 0x01,       /*   Logical Maximum (1) */
    0x75, 0x01,       /*   Report Size (1) */
    0x95, 0x01,       /*   Report Count (1) */
    0x09, 0x81,       /*   Usage (System Power Down) */
    0x81, 0x02,       /*   Input (Data, Var, Abs) */
    0x75, 0x07,       /*   Report Size (7) */
    0x95, 0x01,       /*   Report Count (1) */
    0x81, 0x03,       /*   Input (Const, Var, Abs) */
    0xC0,             /* End Collection */

    /* Collection 2: Consumer Control (Volume Up / Volume Down) */
    0x05, 0x0C,       /* Usage Page (Consumer) */
    0x09, 0x01,       /* Usage (Consumer Control) */
    0xA1, 0x01,       /* Collection (Application) */
    0x85, REPORTID_VOLUME, /* Report ID (2) */
    0x15, 0x00,       /*   Logical Minimum (0) */
    0x25, 0x01,       /*   Logical Maximum (1) */
    0x75, 0x01,       /*   Report Size (1) */
    0x95, 0x02,       /*   Report Count (2) */
    0x09, 0xE9,       /*   Usage (Volume Increment) */
    0x09, 0xEA,       /*   Usage (Volume Decrement) */
    0x81, 0x02,       /*   Input (Data, Var, Abs) */
    0x75, 0x06,       /*   Report Size (6) */
    0x95, 0x01,       /*   Report Count (1) */
    0x81, 0x03,       /*   Input (Const, Var, Abs) */
    0xC0              /* End Collection */
};

/* =========================================================================
 * SPMI0 PMIC Arbiter v7 Read-Only Observer Access
 * ========================================================================= */
static ULONG SpmiFindApid(volatile uint8_t *coreVa, ULONG targetPpid) {
    if (!coreVa) return INVALID_APID;
    for (ULONG apid = 0; apid < SPMI0_MAX_APIDS; apid++) {
        uint32_t entry = MmioRead32(coreVa, SPMI0_APID_TABLE_OFF + apid * 4u);
        ULONG ppid = (entry >> 8) & 0xFFFu;
        if (ppid == targetPpid) return apid;
    }
    return INVALID_APID;
}

static BOOLEAN SpmiObsrvrReadByte(volatile uint8_t *obsrvrVa, ULONG apid, UCHAR regOff, UCHAR *outVal) {
    if (!obsrvrVa || apid >= SPMI0_MAX_APIDS) return FALSE;
    ULONG base = apid * SPMI_OBSRVR_STRIDE;
    uint32_t cmd = (SPMI_CMD_EXT_READL << 27) | ((uint32_t)regOff << 4);
    MmioWrite32(obsrvrVa, base + SPMI_REG_CMD, cmd);

    for (ULONG i = 0; i < 200u; i++) {
        uint32_t st = MmioRead32(obsrvrVa, base + SPMI_REG_STATUS);
        if (st & 0x1u) {
            if (st & 0xEu) return FALSE; /* FAILURE / DENIED / DROPPED */
            *outVal = (UCHAR)(MmioRead32(obsrvrVa, base + SPMI_REG_RDATA0) & 0xFFu);
            return TRUE;
        }
        KeStallExecutionProcessor(5u);
    }
    return FALSE;
}

/* =========================================================================
 * HID Input Report Queue & Cancel-Safe Pending IRP Dispatch
 * ========================================================================= */
static inline PHAOTIAN_BTN_EXT GetBtnExt(PDEVICE_OBJECT devObj) {
    return (PHAOTIAN_BTN_EXT)((PHID_DEVICE_EXTENSION)devObj->DeviceExtension)->MiniDeviceExtension;
}

static void BtnReadIrpCancel(PDEVICE_OBJECT devObj, PIRP irp) {
    PHAOTIAN_BTN_EXT ext = GetBtnExt(devObj);
    IoReleaseCancelSpinLock(irp->CancelIrql);

    KIRQL oldIrql = KeAcquireSpinLockRaiseToDpc(&ext->QueueLock);
    RemoveEntryList(&irp->Tail.Overlay.ListEntry);
    KeReleaseSpinLock(&ext->QueueLock, oldIrql);

    irp->IoStatus.Status      = STATUS_CANCELLED;
    irp->IoStatus.Information = 0;
    IofCompleteRequest(irp, IO_NO_INCREMENT);
}

static void BtnWakeIrpCancel(PDEVICE_OBJECT devObj, PIRP irp) {
    PHAOTIAN_BTN_EXT ext = GetBtnExt(devObj);
    IoReleaseCancelSpinLock(irp->CancelIrql);

    KIRQL oldIrql = KeAcquireSpinLockRaiseToDpc(&ext->QueueLock);
    if (ext->PendingWakeIrp == irp) {
        ext->PendingWakeIrp = NULL;
    }
    KeReleaseSpinLock(&ext->QueueLock, oldIrql);

    PoStartNextPowerIrp(irp);
    irp->IoStatus.Status      = STATUS_CANCELLED;
    irp->IoStatus.Information = 0;
    IofCompleteRequest(irp, IO_NO_INCREMENT);
}

static BOOLEAN BtnCompleteWakeIrp(PHAOTIAN_BTN_EXT ext, NTSTATUS status) {
    PIRP wakeIrp = NULL;
    KIRQL oldIrql = KeAcquireSpinLockRaiseToDpc(&ext->QueueLock);
    if (ext->PendingWakeIrp) {
        PIRP cand = ext->PendingWakeIrp;
        if (IoSetCancelRoutine(cand, NULL) != NULL) {
            ext->PendingWakeIrp = NULL;
            wakeIrp = cand;
            if (NT_SUCCESS(status)) ext->WakeDoneCount++;
        }
    }
    KeReleaseSpinLock(&ext->QueueLock, oldIrql);

    if (wakeIrp) {
        PoStartNextPowerIrp(wakeIrp);
        wakeIrp->IoStatus.Status      = status;
        wakeIrp->IoStatus.Information = 0;
        IofCompleteRequest(wakeIrp, IO_NO_INCREMENT);
        return TRUE;
    }
    return FALSE;
}

static BOOLEAN BtnPushReport(PHAOTIAN_BTN_EXT ext, UCHAR reportId, UCHAR mask) {
    HID_BTN_REPORT rep;
    rep.ReportId = reportId;
    rep.Mask     = mask;

    PIRP irpToComplete = NULL;
    KIRQL oldIrql = KeAcquireSpinLockRaiseToDpc(&ext->QueueLock);

    while (!IsListEmpty(&ext->PendingReadIrps)) {
        PLIST_ENTRY entry = RemoveHeadList(&ext->PendingReadIrps);
        PIRP cand = (PIRP)((UCHAR *)entry - offsetof(IRP, Tail.Overlay.ListEntry));
        if (IoSetCancelRoutine(cand, NULL) != NULL) {
            irpToComplete = cand;
            break;
        }
        InitializeListHead(entry);
    }

    if (irpToComplete) {
        ext->ReportDelivered++;
    } else {
        if (ext->RingCount == BTN_QUEUE_DEPTH) {
            ext->RingHead = (ext->RingHead + 1u) % BTN_QUEUE_DEPTH;
            ext->RingCount--;
        }
        ext->ReportRing[ext->RingTail] = rep;
        ext->RingTail = (ext->RingTail + 1u) % BTN_QUEUE_DEPTH;
        ext->RingCount++;
        ext->ReportQueued++;
    }

    KeReleaseSpinLock(&ext->QueueLock, oldIrql);

    if (irpToComplete) {
        BtnMemCopy(irpToComplete->UserBuffer, &rep, sizeof(rep));
        irpToComplete->IoStatus.Status      = STATUS_SUCCESS;
        irpToComplete->IoStatus.Information = sizeof(rep);
        IofCompleteRequest(irpToComplete, IO_NO_INCREMENT);
        return TRUE;
    }
    return FALSE;
}

/* =========================================================================
 * Hardware Button Polling Thread (20 ms slice, 2-sample debounce)
 * ========================================================================= */
static void BtnPollThread(PVOID ctx) {
    PHAOTIAN_BTN_EXT ext = (PHAOTIAN_BTN_EXT)ctx;
    LARGE_INTEGER slice;
    slice.QuadPart = -200000LL; /* 20 ms */

    UCHAR prevRawPwr = 0, prevRawVol = 0;
    UCHAR stablePwr  = 0, stableVol  = 0;

    while (!__atomic_load_n(&ext->Stopping, __ATOMIC_ACQUIRE)) {
        KeWaitForSingleObject(&ext->StopEvent, Executive, KernelMode, FALSE, &slice);
        if (__atomic_load_n(&ext->Stopping, __ATOMIC_ACQUIRE)) break;

        UCHAR rawPwr = 0, rawVol = 0;
        UCHAR ponSts = 0, gpio6Sts = GPIO_RT_LEVEL_BIT;

        if (ext->PonApid != INVALID_APID &&
            SpmiObsrvrReadByte(ext->SpmiObsrvrVa, ext->PonApid, SPMI_PERIPH_INT_RT_STS, &ponSts)) {
            if (ponSts & PON_RT_KPDPWR_BIT) rawPwr |= 0x01u;
            if (ponSts & PON_RT_RESIN_BIT)  rawVol |= 0x02u; /* Bit 1: Volume Decrement */
        }
        if (ext->VolUpApid != INVALID_APID &&
            SpmiObsrvrReadByte(ext->SpmiObsrvrVa, ext->VolUpApid, SPMI_PERIPH_INT_RT_STS, &gpio6Sts)) {
            if ((gpio6Sts & GPIO_RT_LEVEL_BIT) == 0u) rawVol |= 0x01u; /* Bit 0: Volume Increment */
        }

        if (rawPwr == prevRawPwr && rawPwr != stablePwr) {
            stablePwr = rawPwr;
            ext->LastPowerMask = stablePwr;
            BOOLEAN wokeIrp = FALSE;
            if (stablePwr) {
                ext->PressCount++;
                wokeIrp = BtnCompleteWakeIrp(ext, STATUS_SUCCESS);
            }
            BOOLEAN delivered = BtnPushReport(ext, REPORTID_POWER, stablePwr);
            /* If HIDCLASS suspended BTNS during S0ix (WAIT_WAKE pending, D>D0, or no active
             * READ_REPORT IRP), explicitly wake the display & system on Power Button press. */
            if (stablePwr && (wokeIrp || ext->DevicePowerState > 1u || !delivered)) {
                PoSetSystemState(ES_SYSTEM_REQUIRED | ES_DISPLAY_REQUIRED);
            }
            BtnWriteDebugDword(L"PressCount",       ext->PressCount);
            BtnWriteDebugDword(L"DevicePowerState", ext->DevicePowerState);
            BtnWriteDebugDword(L"PowerIrpCount",    ext->PowerIrpCount);
            BtnWriteDebugDword(L"WaitWakeCount",    ext->WaitWakeCount);
            BtnWriteDebugDword(L"WakeDoneCount",    ext->WakeDoneCount);
            BtnWriteDebugDword(L"ReportDelivered",  ext->ReportDelivered);
            BtnWriteDebugDword(L"ReportQueued",     ext->ReportQueued);
        }
        if (rawVol == prevRawVol && rawVol != stableVol) {
            stableVol = rawVol;
            ext->LastVolMask = stableVol;
            if (stableVol) ext->PressCount++;
            (void)BtnPushReport(ext, REPORTID_VOLUME, stableVol);
            BtnWriteDebugDword(L"PressCount", ext->PressCount);
        }
        prevRawPwr = rawPwr;
        prevRawVol = rawVol;
    }

    PsTerminateSystemThread(STATUS_SUCCESS);
}

/* =========================================================================
 * PnP Start / Stop & Synchronous IRP Forwarding
 * ========================================================================= */
static NTSTATUS BtnSyncCompletion(PDEVICE_OBJECT devObj, PIRP irp, PVOID ctx) {
    (void)devObj; (void)irp;
    KeSetEvent((PKEVENT)ctx, IO_NO_INCREMENT, FALSE);
    return STATUS_MORE_PROCESSING_REQUIRED;
}

static NTSTATUS BtnForwardIrpSync(PDEVICE_OBJECT target, PIRP irp) {
    KEVENT ev;
    KeInitializeEvent(&ev, NotificationEvent, FALSE);
    IoCopyCurrentIrpStackLocationToNext(irp);
    IoSetCompletionRoutine(irp, BtnSyncCompletion, &ev, TRUE, TRUE, TRUE);
    NTSTATUS st = IofCallDriver(target, irp);
    if (st == STATUS_PENDING) {
        KeWaitForSingleObject(&ev, Executive, KernelMode, FALSE, NULL);
        st = irp->IoStatus.Status;
    }
    return st;
}

static NTSTATUS BtnStartHardware(PHAOTIAN_BTN_EXT ext) {
    PHYSICAL_ADDRESS pa;
    pa.QuadPart = (LONGLONG)SPMI0_CORE_PHYS;
    ext->SpmiCoreVa = (volatile uint8_t *)MmMapIoSpace(pa, SPMI0_CORE_SIZE, MmNonCached);
    pa.QuadPart = (LONGLONG)SPMI0_OBSRVR_PHYS;
    ext->SpmiObsrvrVa = (volatile uint8_t *)MmMapIoSpace(pa, SPMI0_OBSRVR_EE0_SIZE, MmNonCached);

    ext->PonApid   = SpmiFindApid(ext->SpmiCoreVa, SPMI_PPID_PON_HLOS);
    ext->VolUpApid = SpmiFindApid(ext->SpmiCoreVa, SPMI_PPID_PM8550_GPIO6);

    UCHAR ponInit = 0, volUpInit = 0;
    if (ext->PonApid != INVALID_APID) {
        (void)SpmiObsrvrReadByte(ext->SpmiObsrvrVa, ext->PonApid, SPMI_PERIPH_INT_RT_STS, &ponInit);
    }
    if (ext->VolUpApid != INVALID_APID) {
        (void)SpmiObsrvrReadByte(ext->SpmiObsrvrVa, ext->VolUpApid, SPMI_PERIPH_INT_RT_STS, &volUpInit);
    }

    ext->DevicePowerState = 1u; /* PowerDeviceD0 */
    BtnWriteDebugDword(L"ButtonsBuildRev", 202612103u);
    BtnWriteDebugDword(L"PonApid",         ext->PonApid);
    BtnWriteDebugDword(L"VolUpApid",       ext->VolUpApid);
    BtnWriteDebugDword(L"PonRtStsInit",    (ULONG)ponInit);
    BtnWriteDebugDword(L"VolUpRtStsInit",  (ULONG)volUpInit);

    __atomic_store_n(&ext->Stopping, 0, __ATOMIC_RELEASE);
    KeInitializeEvent(&ext->StopEvent, NotificationEvent, FALSE);

    if (ext->SpmiObsrvrVa && (ext->PonApid != INVALID_APID || ext->VolUpApid != INVALID_APID)) {
        if (NT_SUCCESS(PsCreateSystemThread(&ext->ThreadHandle, 0x001F03FFu, NULL, NULL, NULL,
                                            BtnPollThread, ext))) {
            ObReferenceObjectByHandle(ext->ThreadHandle, 0x00100000u, NULL, KernelMode,
                                      &ext->ThreadObj, NULL);
        }
    }
    return STATUS_SUCCESS;
}

static void BtnStopHardware(PHAOTIAN_BTN_EXT ext) {
    __atomic_store_n(&ext->Stopping, 1, __ATOMIC_RELEASE);
    KeSetEvent(&ext->StopEvent, IO_NO_INCREMENT, FALSE);

    if (ext->ThreadObj) {
        KeWaitForSingleObject(ext->ThreadObj, Executive, KernelMode, FALSE, NULL);
        ObfDereferenceObject(ext->ThreadObj);
        ext->ThreadObj = NULL;
    }
    if (ext->ThreadHandle) {
        ZwClose(ext->ThreadHandle);
        ext->ThreadHandle = NULL;
    }

    /* Cancel any armed IRP_MN_WAIT_WAKE before teardown */
    (void)BtnCompleteWakeIrp(ext, STATUS_DEVICE_NOT_CONNECTED);

    /* Fail any queued pending READ_REPORT IRPs cleanly */
    for (;;) {
        PIRP irp = NULL;
        KIRQL oldIrql = KeAcquireSpinLockRaiseToDpc(&ext->QueueLock);
        while (!IsListEmpty(&ext->PendingReadIrps)) {
            PLIST_ENTRY e = RemoveHeadList(&ext->PendingReadIrps);
            PIRP c = (PIRP)((UCHAR *)e - offsetof(IRP, Tail.Overlay.ListEntry));
            if (IoSetCancelRoutine(c, NULL) != NULL) {
                irp = c;
                break;
            }
            InitializeListHead(e);
        }
        KeReleaseSpinLock(&ext->QueueLock, oldIrql);
        if (!irp) break;
        irp->IoStatus.Status      = STATUS_DEVICE_NOT_CONNECTED;
        irp->IoStatus.Information = 0;
        IofCompleteRequest(irp, IO_NO_INCREMENT);
    }

    if (ext->SpmiObsrvrVa) {
        MmUnmapIoSpace((PVOID)ext->SpmiObsrvrVa, SPMI0_OBSRVR_EE0_SIZE);
        ext->SpmiObsrvrVa = NULL;
    }
    if (ext->SpmiCoreVa) {
        MmUnmapIoSpace((PVOID)ext->SpmiCoreVa, SPMI0_CORE_SIZE);
        ext->SpmiCoreVa = NULL;
    }
}

/* =========================================================================
 * WDM / HIDCLASS Dispatch Handlers
 * ========================================================================= */
static NTSTATUS BtnDispatchPnp(PDEVICE_OBJECT devObj, PIRP irp) {
    PHAOTIAN_BTN_EXT ext  = GetBtnExt(devObj);
    PIO_STACK_LOCATION sp = IoGetCurrentIrpStackLocation(irp);

    switch (sp->MinorFunction) {
    case IRP_MN_START_DEVICE: {
        NTSTATUS st = BtnForwardIrpSync(ext->NextDevice, irp);
        if (NT_SUCCESS(st)) st = BtnStartHardware(ext);
        irp->IoStatus.Status = st;
        IofCompleteRequest(irp, IO_NO_INCREMENT);
        return st;
    }
    case IRP_MN_STOP_DEVICE:
    case IRP_MN_SURPRISE_REMOVAL:
    case IRP_MN_REMOVE_DEVICE:
        BtnStopHardware(ext);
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

static NTSTATUS BtnDispatchPower(PDEVICE_OBJECT devObj, PIRP irp) {
    PHAOTIAN_BTN_EXT ext  = GetBtnExt(devObj);
    PIO_STACK_LOCATION sp = IoGetCurrentIrpStackLocation(irp);

    if (sp->MinorFunction == IRP_MN_WAIT_WAKE) {
        KIRQL oldIrql = KeAcquireSpinLockRaiseToDpc(&ext->QueueLock);
        if (__atomic_load_n(&ext->Stopping, __ATOMIC_ACQUIRE)) {
            KeReleaseSpinLock(&ext->QueueLock, oldIrql);
            PoStartNextPowerIrp(irp);
            irp->IoStatus.Status      = STATUS_DEVICE_NOT_CONNECTED;
            irp->IoStatus.Information = 0;
            IofCompleteRequest(irp, IO_NO_INCREMENT);
            return STATUS_DEVICE_NOT_CONNECTED;
        }
        if (ext->PendingWakeIrp != NULL) {
            KeReleaseSpinLock(&ext->QueueLock, oldIrql);
            PoStartNextPowerIrp(irp);
            irp->IoStatus.Status      = STATUS_INVALID_DEVICE_REQUEST;
            irp->IoStatus.Information = 0;
            IofCompleteRequest(irp, IO_NO_INCREMENT);
            return STATUS_INVALID_DEVICE_REQUEST;
        }
        IoMarkIrpPending(irp);
        ext->PendingWakeIrp = irp;
        ext->WaitWakeCount++;
        IoSetCancelRoutine(irp, BtnWakeIrpCancel);
        if (irp->Cancel && IoSetCancelRoutine(irp, NULL) != NULL) {
            ext->PendingWakeIrp = NULL;
            KeReleaseSpinLock(&ext->QueueLock, oldIrql);
            PoStartNextPowerIrp(irp);
            irp->IoStatus.Status      = STATUS_CANCELLED;
            irp->IoStatus.Information = 0;
            IofCompleteRequest(irp, IO_NO_INCREMENT);
            return STATUS_CANCELLED;
        }
        KeReleaseSpinLock(&ext->QueueLock, oldIrql);
        return STATUS_PENDING;
    }

    if (sp->MinorFunction == IRP_MN_SET_POWER) {
        /* 64-bit IO_STACK_LOCATION.Parameters.Power:
         * Argument1 = SystemContext, Argument2 = Type (1=DevicePowerState), Argument3 = State (1=D0..4=D3) */
        ULONG pwrType  = (ULONG)((ULONG_PTR)sp->Parameters.Others.Argument2 & 0xFFFFFFFFu);
        ULONG pwrState = (ULONG)((ULONG_PTR)sp->Parameters.Others.Argument3 & 0xFFFFFFFFu);
        ext->PowerIrpCount++;
        if (pwrType == 1u) {
            ext->DevicePowerState = pwrState;
        }
    }

    PoStartNextPowerIrp(irp);
    IoSkipCurrentIrpStackLocation(irp);
    return PoCallDriver(ext->NextDevice, irp);
}

static NTSTATUS BtnDispatchSystemControl(PDEVICE_OBJECT devObj, PIRP irp) {
    PHAOTIAN_BTN_EXT ext = GetBtnExt(devObj);
    IoSkipCurrentIrpStackLocation(irp);
    return IofCallDriver(ext->NextDevice, irp);
}

static NTSTATUS BtnHandleReadReport(PHAOTIAN_BTN_EXT ext, PIRP irp, PIO_STACK_LOCATION sp) {
    if (!irp->UserBuffer || sp->Parameters.DeviceIoControl.OutputBufferLength < sizeof(HID_BTN_REPORT)) {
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
        HID_BTN_REPORT rep = ext->ReportRing[ext->RingHead];
        ext->RingHead = (ext->RingHead + 1u) % BTN_QUEUE_DEPTH;
        ext->RingCount--;
        KeReleaseSpinLock(&ext->QueueLock, oldIrql);

        BtnMemCopy(irp->UserBuffer, &rep, sizeof(rep));
        irp->IoStatus.Status      = STATUS_SUCCESS;
        irp->IoStatus.Information = sizeof(rep);
        IofCompleteRequest(irp, IO_NO_INCREMENT);
        return STATUS_SUCCESS;
    }

    IoMarkIrpPending(irp);
    InsertTailList(&ext->PendingReadIrps, &irp->Tail.Overlay.ListEntry);
    IoSetCancelRoutine(irp, BtnReadIrpCancel);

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

static NTSTATUS BtnHandleGetString(PIRP irp, PIO_STACK_LOCATION sp) {
    ULONG id = (ULONG)((ULONG_PTR)sp->Parameters.DeviceIoControl.Type3InputBuffer & 0xFFFFu);
    static const WCHAR kManuf[]  = L"Xiaomi / Qualcomm";
    static const WCHAR kProd[]   = L"Xiaomi 15 Pro Generic Buttons (ACPI0011)";
    static const WCHAR kSerial[] = L"ACPI0011";
    const WCHAR *s = NULL;
    SIZE_T bytes = 0;

    switch (id) {
    case HID_STRING_ID_IMANUFACTURER: s = kManuf;  bytes = sizeof(kManuf);  break;
    case HID_STRING_ID_IPRODUCT:      s = kProd;   bytes = sizeof(kProd);   break;
    case HID_STRING_ID_ISERIALNUMBER: s = kSerial; bytes = sizeof(kSerial); break;
    default: return STATUS_INVALID_PARAMETER;
    }
    if (!irp->UserBuffer || sp->Parameters.DeviceIoControl.OutputBufferLength < bytes) {
        return STATUS_BUFFER_TOO_SMALL;
    }
    BtnMemCopy(irp->UserBuffer, s, bytes);
    irp->IoStatus.Information = bytes;
    return STATUS_SUCCESS;
}

static NTSTATUS BtnDispatchInternalIoctl(PDEVICE_OBJECT devObj, PIRP irp) {
    PHAOTIAN_BTN_EXT ext  = GetBtnExt(devObj);
    PIO_STACK_LOCATION sp = IoGetCurrentIrpStackLocation(irp);
    ULONG ioctl  = sp->Parameters.DeviceIoControl.IoControlCode;
    ULONG outLen = sp->Parameters.DeviceIoControl.OutputBufferLength;
    NTSTATUS st  = STATUS_NOT_SUPPORTED;

    irp->IoStatus.Information = 0;

    switch (ioctl) {
    case IOCTL_HID_READ_REPORT:
        return BtnHandleReadReport(ext, irp, sp);

    case IOCTL_HID_GET_DEVICE_DESCRIPTOR:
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
            desc.wReportLength   = (USHORT)sizeof(g_BtnReportDescriptor);
            BtnMemCopy(irp->UserBuffer, &desc, sizeof(desc));
            irp->IoStatus.Information = sizeof(desc);
            st = STATUS_SUCCESS;
        }
        break;

    case IOCTL_HID_GET_REPORT_DESCRIPTOR:
        if (!irp->UserBuffer || outLen < sizeof(g_BtnReportDescriptor)) {
            st = STATUS_BUFFER_TOO_SMALL;
        } else {
            BtnMemCopy(irp->UserBuffer, g_BtnReportDescriptor, sizeof(g_BtnReportDescriptor));
            irp->IoStatus.Information = sizeof(g_BtnReportDescriptor);
            st = STATUS_SUCCESS;
        }
        break;

    case IOCTL_HID_GET_DEVICE_ATTRIBUTES:
        if (!irp->UserBuffer || outLen < sizeof(HID_DEVICE_ATTRIBUTES)) {
            st = STATUS_BUFFER_TOO_SMALL;
        } else {
            HID_DEVICE_ATTRIBUTES attr;
            BtnMemZero(&attr, sizeof(attr));
            attr.Size          = sizeof(attr);
            attr.VendorID      = 0x05C6u; /* Qualcomm */
            attr.ProductID     = 0x0011u; /* ACPI0011 Generic Buttons */
            attr.VersionNumber = 0x0100u;
            BtnMemCopy(irp->UserBuffer, &attr, sizeof(attr));
            irp->IoStatus.Information = sizeof(attr);
            st = STATUS_SUCCESS;
        }
        break;

    case IOCTL_HID_GET_INPUT_REPORT: {
        PHID_XFER_PACKET pkt = (PHID_XFER_PACKET)irp->UserBuffer;
        if (!pkt || !pkt->reportBuffer) {
            st = STATUS_INVALID_PARAMETER;
        } else if (pkt->reportBufferLen < sizeof(HID_BTN_REPORT)) {
            st = STATUS_BUFFER_TOO_SMALL;
        } else if (pkt->reportId == REPORTID_POWER || pkt->reportId == REPORTID_VOLUME) {
            pkt->reportBuffer[0] = pkt->reportId;
            pkt->reportBuffer[1] = (pkt->reportId == REPORTID_POWER) ? ext->LastPowerMask : ext->LastVolMask;
            irp->IoStatus.Information = sizeof(HID_BTN_REPORT);
            st = STATUS_SUCCESS;
        } else {
            st = STATUS_INVALID_DEVICE_REQUEST;
        }
        break;
    }

    case IOCTL_HID_ACTIVATE_DEVICE:
    case IOCTL_HID_DEACTIVATE_DEVICE:
        st = STATUS_SUCCESS;
        break;

    case IOCTL_HID_GET_STRING:
        st = BtnHandleGetString(irp, sp);
        break;

    default:
        st = STATUS_NOT_SUPPORTED;
        break;
    }

    irp->IoStatus.Status = st;
    IofCompleteRequest(irp, IO_NO_INCREMENT);
    return st;
}

static NTSTATUS BtnAddDevice(PDRIVER_OBJECT driverObj, PDEVICE_OBJECT fdo) {
    (void)driverObj;
    PHID_DEVICE_EXTENSION hidExt = (PHID_DEVICE_EXTENSION)fdo->DeviceExtension;
    PHAOTIAN_BTN_EXT ext = (PHAOTIAN_BTN_EXT)hidExt->MiniDeviceExtension;

    BtnMemZero(ext, sizeof(*ext));
    ext->Fdo        = fdo;
    ext->NextDevice = hidExt->NextDeviceObject;
    ext->PonApid    = INVALID_APID;
    ext->VolUpApid  = INVALID_APID;

    KeInitializeSpinLock(&ext->QueueLock);
    InitializeListHead(&ext->PendingReadIrps);
    KeInitializeEvent(&ext->StopEvent, NotificationEvent, FALSE);

    fdo->Flags &= ~DO_DEVICE_INITIALIZING;
    return STATUS_SUCCESS;
}

static void BtnDriverUnload(PDRIVER_OBJECT driverObj) { (void)driverObj; }

NTSTATUS DriverEntry(PDRIVER_OBJECT driverObj, PUNICODE_STRING registryPath) {
    driverObj->MajorFunction[IRP_MJ_INTERNAL_DEVICE_CONTROL] = BtnDispatchInternalIoctl;
    driverObj->MajorFunction[IRP_MJ_PNP]                     = BtnDispatchPnp;
    driverObj->MajorFunction[IRP_MJ_POWER]                   = BtnDispatchPower;
    driverObj->MajorFunction[IRP_MJ_SYSTEM_CONTROL]          = BtnDispatchSystemControl;
    driverObj->DriverExtension->AddDevice                    = BtnAddDevice;
    driverObj->DriverUnload                                  = BtnDriverUnload;

    HID_MINIDRIVER_REGISTRATION reg;
    BtnMemZero(&reg, sizeof(reg));
    reg.Revision            = HID_REVISION;
    reg.DriverObject        = driverObj;
    reg.RegistryPath        = registryPath;
    reg.DeviceExtensionSize = sizeof(HAOTIAN_BTN_EXT);
    reg.DevicesArePolled    = FALSE;

    return HidRegisterMinidriver(&reg);
}
