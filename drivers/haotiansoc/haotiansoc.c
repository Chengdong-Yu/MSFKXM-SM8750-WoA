/* SPDX-License-Identifier: BSD-2-Clause-Patent
 *
 * haotiansoc.c - Standard Windows 11 ARM64 WDM Function Driver for Xiaomi 15 Pro
 * (haotian / SM8750-AB) ACPI Platform & Subsystem Devices:
 *   - HTN0A60 : USB 3.2 Gen2 (DWC3 / SSUSB) Controller
 *   - HTN0C40 : SPMI PMIC Arbiter v7
 *   - HTN0406 : IPCC Inter-Processor Communication & AOSS QMP
 *   - HTN0300 : Hexagon ADSP Subsystem
 *   - HTN3230 : Hexagon CDSP / NPU Subsystem
 *   - HTN0AA0 : Iris Video Codec v2
 *   - HTN0C22 : TSENS v2 Thermal Sensors (TSENS0..3)
 *   - HTN1783 : CPUCP v2 & SCMI Telemetry Mailbox
 *   - HTN0898 : Bluetooth GENI High-Speed UART
 *   - HTN09C0 : QUPv3 GENI Serial Engine Wrapper
 *   - HTN1500 : APPS SMMU-500 System IOMMU
 */
#include "haotiansoc.h"

/* =========================================================================
 * Freestanding Memory, Wide-String & MMIO Helpers
 * ========================================================================= */
static void SocMemZero(void *dst, SIZE_T len) {
    volatile UCHAR *p = (volatile UCHAR *)dst;
    for (SIZE_T i = 0; i < len; i++) p[i] = 0;
}

static void SocMemCopy(void *dst, const void *src, SIZE_T len) {
    UCHAR *d = (UCHAR *)dst;
    const UCHAR *s = (const UCHAR *)src;
    for (SIZE_T i = 0; i < len; i++) d[i] = s[i];
}

static inline uint32_t MmioRead32(volatile uint8_t *base, ULONG off) {
    uint32_t v = *(volatile uint32_t *)(base + off);
    __asm__ __volatile__("dmb ld" ::: "memory");
    return v;
}

static BOOLEAN WideContainsAscii(const WCHAR *hay, ULONG maxChars, const char *needle) {
    /* HardwareID from IoGetDeviceProperty is a REG_MULTI_SZ (NUL-separated list,
     * e.g. "ACPI\\VEN_HTN&DEV_1500\\0ACPI\\HTN1500\\0*HTN1500\\0\\0"); scan across
     * embedded NULs so tokens like "HTN1500" match subsequent entries cleanly. */
    for (ULONG i = 0; i < maxChars; i++) {
        if (hay[i] == 0) continue;
        ULONG j = 0;
        while (needle[j] != 0 && (i + j) < maxChars) {
            WCHAR c = hay[i + j];
            if (c >= 'a' && c <= 'z') c = (WCHAR)(c - ('a' - 'A'));
            WCHAR n = (WCHAR)(UCHAR)needle[j];
            if (n >= 'a' && n <= 'z') n = (WCHAR)(n - ('a' - 'A'));
            if (c != n) break;
            j++;
        }
        if (needle[j] == 0) return TRUE;
    }
    return FALSE;
}

/* =========================================================================
 * Data-Driven ACPI Hardware ID Table & Per-Device Safe Probes
 * ========================================================================= */
typedef void (*PFN_SOC_PROBE)(PHAOTIAN_SOC_EXT ext);

typedef struct _SOC_DEV_DESC {
    HAOTIAN_SOC_DEV_KIND Kind;
    const char          *HidToken;
    const WCHAR         *DebugSubkey;
    PFN_SOC_PROBE        ProbeFn;
} SOC_DEV_DESC;

static void ProbeSpmi(PHAOTIAN_SOC_EXT ext) {
    /* Region 0: cnfg (0x0C42D000), Region 1: core (0x0C400000) */
    if (ext->BarCount >= 1u && ext->BarVa[0] && ext->BarLen[0] >= 0x10u) {
        ext->Info.HwId0 = MmioRead32(ext->BarVa[0], 0x0000u); /* PMIC_ARB_VERSION (0x07000000) */
    }
    if (ext->BarCount >= 2u && ext->BarVa[1] && ext->BarLen[1] >= 0x3000u) {
        ULONG activeApids = 0u;
        for (ULONG apid = 0; apid < 1024u; apid++) {
            uint32_t e = MmioRead32(ext->BarVa[1], 0x2000u + apid * 4u);
            if (((e >> 8) & 0xFFFu) != 0u) activeApids++;
        }
        ext->Info.Extra0 = activeApids;
    }
}

static void ProbeTsens(PHAOTIAN_SOC_EXT ext) {
    /* Region 0: TSENS0..3 TM (0x0C222000, 4 x 4 KiB), Region 1: SROT (0x0C228000) */
    if (ext->BarCount < 1u || !ext->BarVa[0] || ext->BarLen[0] < 0x1000u) return;
    ULONG numCtrl = ext->BarLen[0] / 0x1000u;
    if (numCtrl > 4u) numCtrl = 4u;

    ULONG validCnt = 0u;
    LONG maxDeciC  = -2730;
    for (ULONG c = 0; c < numCtrl; c++) {
        ULONG base = c * 0x1000u;
        for (ULONG s = 0; s < 16u; s++) {
            uint32_t st = MmioRead32(ext->BarVa[0], base + s * 4u);
            if (st & (1u << 21)) { /* TSENS_TRDY_VALID */
                LONG raw = (LONG)(st & 0xFFFu);
                if (raw & 0x800) raw |= (LONG)0xFFFFF000u; /* sign-extend 12-bit decideg C */
                if (raw >= -400 && raw <= 1500) {
                    validCnt++;
                    if (raw > maxDeciC) maxDeciC = raw;
                }
            }
        }
    }
    ext->Info.HwId0  = (ext->BarCount >= 2u && ext->BarVa[1]) ? MmioRead32(ext->BarVa[1], 0x0000u) : 0u;
    ext->Info.Extra0 = validCnt;
    ext->Info.Extra1 = (validCnt > 0u) ? (ULONG)maxDeciC : 0u;
}

static void ProbeIpcc(PHAOTIAN_SOC_EXT ext) {
    /* Region 0: IPCC MPROC (0x00406000), Region 2: AOSS QMP (0x0C300000) */
    if (ext->BarCount >= 1u && ext->BarVa[0] && ext->BarLen[0] >= 0x10u) {
        ext->Info.HwId0 = MmioRead32(ext->BarVa[0], 0x0000u);
        ext->Info.HwId1 = MmioRead32(ext->BarVa[0], 0x0004u);
    }
    if (ext->BarCount >= 3u && ext->BarVa[2] && ext->BarLen[2] >= 0x10u) {
        ext->Info.Extra0 = MmioRead32(ext->BarVa[2], 0x0000u);
    }
}

static void ProbeSmmu(PHAOTIAN_SOC_EXT ext) {
    /* Region 0: APPS SMMU-500 (0x15000000) — read-only global identification & fault status */
    if (ext->BarCount >= 1u && ext->BarVa[0] && ext->BarLen[0] >= 0x100u) {
        ext->Info.HwId0  = MmioRead32(ext->BarVa[0], 0x0020u); /* SMMU_IDR0 */
        ext->Info.HwId1  = MmioRead32(ext->BarVa[0], 0x0024u); /* SMMU_IDR1 */
        ext->Info.Extra0 = MmioRead32(ext->BarVa[0], 0x0048u); /* SMMU_GFSR */
    }
}

static void ProbeCpucp(PHAOTIAN_SOC_EXT ext) {
    /* Region 0: SCMI shared memory SRAM (0x17B4E000) */
    if (ext->BarCount >= 1u && ext->BarVa[0] && ext->BarLen[0] >= 0x20u) {
        ext->Info.HwId0 = MmioRead32(ext->BarVa[0], 0x0004u); /* SCMI channel status */
        ext->Info.HwId1 = MmioRead32(ext->BarVa[0], 0x0010u); /* SCMI channel flags */
    }
}

static void ProbePassive(PHAOTIAN_SOC_EXT ext) {
    /* Clock-gated or TZ-managed subsystems (USB0, ADSP, NSP0, VID0, BTHU, QUP0):
     * keep ACPI MMIO windows cleanly mapped without blind unclocked register reads. */
    ext->Info.HwId0 = 0x50524553u; /* 'PRES' */
}

static const SOC_DEV_DESC g_SocDeviceTable[] = {
    { SOC_DEV_USB0, "HTN0A60", L"USB0", ProbePassive },
    { SOC_DEV_SPMI, "HTN0C40", L"SPMI", ProbeSpmi    },
    { SOC_DEV_IPCC, "HTN0406", L"IPCC", ProbeIpcc    },
    { SOC_DEV_ADSP, "HTN0300", L"ADSP", ProbePassive },
    { SOC_DEV_NSP0, "HTN3230", L"NSP0", ProbePassive },
    { SOC_DEV_VID0, "HTN0AA0", L"VID0", ProbePassive },
    { SOC_DEV_TSEN, "HTN0C22", L"TSEN", ProbeTsens   },
    { SOC_DEV_CPCP, "HTN1783", L"CPCP", ProbeCpucp   },
    { SOC_DEV_BTHU, "HTN0898", L"BTHU", ProbePassive },
    { SOC_DEV_QUP0, "HTN09C0", L"QUP0", ProbePassive },
    { SOC_DEV_MMU0, "HTN1500", L"MMU0", ProbeSmmu    },
};

static const SOC_DEV_DESC *FindDescByKind(HAOTIAN_SOC_DEV_KIND kind) {
    for (ULONG i = 0; i < (ULONG)(sizeof(g_SocDeviceTable) / sizeof(g_SocDeviceTable[0])); i++) {
        if (g_SocDeviceTable[i].Kind == kind) return &g_SocDeviceTable[i];
    }
    return NULL;
}

/* =========================================================================
 * Registry Telemetry Helper (Services\haotiansoc\Debug\<DevSubkey>)
 * ========================================================================= */
static void SocWriteTelemetry(PHAOTIAN_SOC_EXT ext) {
    static const WCHAR kBase[] =
        L"\\Registry\\Machine\\SYSTEM\\CurrentControlSet\\Services\\haotiansoc\\Debug";
    WCHAR pathBuf[160];
    ULONG pos = 0;
    for (ULONG i = 0; kBase[i] != 0 && pos < 140u; i++) pathBuf[pos++] = kBase[i];

    /* Ensure parent Debug key exists before creating per-device subkey */
    UNICODE_STRING keyPath;
    OBJECT_ATTRIBUTES oa;
    HANDLE hParent = NULL;
    ULONG disp = 0;
    pathBuf[pos] = 0;
    RtlInitUnicodeString(&keyPath, pathBuf);
    SocMemZero(&oa, sizeof(oa));
    oa.Length     = sizeof(oa);
    oa.ObjectName = &keyPath;
    oa.Attributes = OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE;
    if (!NT_SUCCESS(ZwCreateKey(&hParent, KEY_ALL_ACCESS, &oa, 0, NULL, REG_OPTION_NON_VOLATILE, &disp))) {
        return;
    }
    ZwClose(hParent);

    if (ext->DebugSubkey) {
        pathBuf[pos++] = L'\\';
        for (ULONG i = 0; ext->DebugSubkey[i] != 0 && pos < 158u; i++) {
            pathBuf[pos++] = ext->DebugSubkey[i];
        }
        pathBuf[pos] = 0;
    }

    HANDLE hKey = NULL;
    RtlInitUnicodeString(&keyPath, pathBuf);
    if (!NT_SUCCESS(ZwCreateKey(&hKey, KEY_ALL_ACCESS, &oa, 0, NULL, REG_OPTION_NON_VOLATILE, &disp))) {
        return;
    }

    struct { const WCHAR *Name; ULONG Val; } fields[] = {
        { L"SocBuildRev", 202612102u          },
        { L"Kind",        ext->Info.Kind      },
        { L"BarCount",    ext->Info.BarCount  },
        { L"IrqCount",    ext->Info.IrqCount  },
        { L"Bar0PhysLo",  ext->Info.Bar0PhysLo},
        { L"Bar0Len",     ext->Info.Bar0Len   },
        { L"HwId0",       ext->Info.HwId0     },
        { L"HwId1",       ext->Info.HwId1     },
        { L"Extra0",      ext->Info.Extra0    },
        { L"Extra1",      ext->Info.Extra1    },
    };
    for (ULONG i = 0; i < (ULONG)(sizeof(fields) / sizeof(fields[0])); i++) {
        UNICODE_STRING valStr;
        RtlInitUnicodeString(&valStr, fields[i].Name);
        ZwSetValueKey(hKey, &valStr, 0, REG_DWORD, &fields[i].Val, sizeof(ULONG));
    }
    ZwClose(hKey);
}

/* =========================================================================
 * Resource Mapping & Teardown
 * ========================================================================= */
static void SocUnmapResources(PHAOTIAN_SOC_EXT ext) {
    for (ULONG i = 0; i < ext->BarCount && i < HAOTIAN_SOC_MAX_BARS; i++) {
        if (ext->BarVa[i]) {
            MmUnmapIoSpace((PVOID)ext->BarVa[i], ext->BarLen[i]);
            ext->BarVa[i] = NULL;
        }
    }
    ext->BarCount = 0;
    ext->IrqCount = 0;
}

static NTSTATUS SocStartDevice(PHAOTIAN_SOC_EXT ext, PIRP irp) {
    SocUnmapResources(ext);
    PIO_STACK_LOCATION sp = IoGetCurrentIrpStackLocation(irp);
    PCM_RESOURCE_LIST rl = sp->Parameters.StartDevice.AllocatedResourcesTranslated;

    if (rl && rl->Count > 0) {
        PCM_PARTIAL_RESOURCE_LIST prl = &rl->List[0].PartialResourceList;
        for (ULONG i = 0; i < prl->Count; i++) {
            PCM_PARTIAL_RESOURCE_DESCRIPTOR d = &prl->PartialDescriptors[i];
            if ((d->Type == CmResourceTypeMemory || d->Type == CmResourceTypeMemoryLarge) &&
                ext->BarCount < HAOTIAN_SOC_MAX_BARS && d->u.Memory.Length > 0u) {
                ULONG idx = ext->BarCount;
                ext->BarPhys[idx] = d->u.Memory.Start;
                ext->BarLen[idx]  = d->u.Memory.Length;
                ext->BarVa[idx]   = (volatile uint8_t *)MmMapIoSpace(
                    d->u.Memory.Start, d->u.Memory.Length, MmNonCached);
                ext->BarCount++;
            } else if (d->Type == CmResourceTypeInterrupt) {
                ext->IrqCount++;
            }
        }
    }

    SocMemZero(&ext->Info, sizeof(ext->Info));
    ext->Info.Kind       = (ULONG)ext->Kind;
    ext->Info.BarCount   = ext->BarCount;
    ext->Info.IrqCount   = ext->IrqCount;
    ext->Info.Bar0PhysLo = (ext->BarCount > 0u) ? ext->BarPhys[0].LowPart : 0u;
    ext->Info.Bar0Len    = (ext->BarCount > 0u) ? ext->BarLen[0] : 0u;

    const SOC_DEV_DESC *desc = FindDescByKind(ext->Kind);
    if (desc && desc->ProbeFn) {
        desc->ProbeFn(ext);
    }

    SocWriteTelemetry(ext);
    return STATUS_SUCCESS;
}

/* =========================================================================
 * Standard WDM PnP, Power, WMI & IOCTL Dispatch
 * ========================================================================= */
static NTSTATUS SocSyncCompletion(PDEVICE_OBJECT devObj, PIRP irp, PVOID ctx) {
    (void)devObj; (void)irp;
    KeSetEvent((PKEVENT)ctx, IO_NO_INCREMENT, FALSE);
    return STATUS_MORE_PROCESSING_REQUIRED;
}

static NTSTATUS SocForwardIrpSync(PDEVICE_OBJECT target, PIRP irp) {
    KEVENT ev;
    KeInitializeEvent(&ev, NotificationEvent, FALSE);
    IoCopyCurrentIrpStackLocationToNext(irp);
    IoSetCompletionRoutine(irp, SocSyncCompletion, &ev, TRUE, TRUE, TRUE);
    NTSTATUS st = IofCallDriver(target, irp);
    if (st == STATUS_PENDING) {
        KeWaitForSingleObject(&ev, Executive, KernelMode, FALSE, NULL);
        st = irp->IoStatus.Status;
    }
    return st;
}

static NTSTATUS SocDispatchPnp(PDEVICE_OBJECT devObj, PIRP irp) {
    PHAOTIAN_SOC_EXT ext  = (PHAOTIAN_SOC_EXT)devObj->DeviceExtension;
    PIO_STACK_LOCATION sp = IoGetCurrentIrpStackLocation(irp);

    switch (sp->MinorFunction) {
    case IRP_MN_START_DEVICE: {
        NTSTATUS st = SocForwardIrpSync(ext->NextDevice, irp);
        if (NT_SUCCESS(st)) st = SocStartDevice(ext, irp);
        irp->IoStatus.Status = st;
        IofCompleteRequest(irp, IO_NO_INCREMENT);
        return st;
    }

    case IRP_MN_STOP_DEVICE:
    case IRP_MN_SURPRISE_REMOVAL:
        SocUnmapResources(ext);
        irp->IoStatus.Status = STATUS_SUCCESS;
        IoSkipCurrentIrpStackLocation(irp);
        return IofCallDriver(ext->NextDevice, irp);

    case IRP_MN_REMOVE_DEVICE: {
        SocUnmapResources(ext);
        PDEVICE_OBJECT lower = ext->NextDevice;
        irp->IoStatus.Status = STATUS_SUCCESS;
        IoSkipCurrentIrpStackLocation(irp);
        NTSTATUS st = IofCallDriver(lower, irp);
        IoDetachDevice(lower);
        IoDeleteDevice(devObj);
        return st;
    }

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

static NTSTATUS SocDispatchPower(PDEVICE_OBJECT devObj, PIRP irp) {
    PHAOTIAN_SOC_EXT ext = (PHAOTIAN_SOC_EXT)devObj->DeviceExtension;
    PoStartNextPowerIrp(irp);
    IoSkipCurrentIrpStackLocation(irp);
    return PoCallDriver(ext->NextDevice, irp);
}

static NTSTATUS SocDispatchSystemControl(PDEVICE_OBJECT devObj, PIRP irp) {
    PHAOTIAN_SOC_EXT ext = (PHAOTIAN_SOC_EXT)devObj->DeviceExtension;
    IoSkipCurrentIrpStackLocation(irp);
    return IofCallDriver(ext->NextDevice, irp);
}

static NTSTATUS SocDispatchCreateClose(PDEVICE_OBJECT devObj, PIRP irp) {
    (void)devObj;
    irp->IoStatus.Status      = STATUS_SUCCESS;
    irp->IoStatus.Information = 0;
    IofCompleteRequest(irp, IO_NO_INCREMENT);
    return STATUS_SUCCESS;
}

static NTSTATUS SocDispatchDeviceControl(PDEVICE_OBJECT devObj, PIRP irp) {
    PHAOTIAN_SOC_EXT ext  = (PHAOTIAN_SOC_EXT)devObj->DeviceExtension;
    PIO_STACK_LOCATION sp = IoGetCurrentIrpStackLocation(irp);
    NTSTATUS st = STATUS_INVALID_DEVICE_REQUEST;
    irp->IoStatus.Information = 0;

    if (sp->Parameters.DeviceIoControl.IoControlCode == IOCTL_HAOTIAN_SOC_GET_INFO) {
        if (!irp->AssociatedIrp.SystemBuffer ||
            sp->Parameters.DeviceIoControl.OutputBufferLength < sizeof(HAOTIAN_SOC_INFO)) {
            st = STATUS_BUFFER_TOO_SMALL;
        } else {
            SocMemCopy(irp->AssociatedIrp.SystemBuffer, &ext->Info, sizeof(HAOTIAN_SOC_INFO));
            irp->IoStatus.Information = sizeof(HAOTIAN_SOC_INFO);
            st = STATUS_SUCCESS;
        }
    }

    irp->IoStatus.Status = st;
    IofCompleteRequest(irp, IO_NO_INCREMENT);
    return st;
}

static NTSTATUS SocAddDevice(PDRIVER_OBJECT driverObj, PDEVICE_OBJECT pdo) {
    PDEVICE_OBJECT fdo = NULL;
    NTSTATUS st = IoCreateDevice(
        driverObj, sizeof(HAOTIAN_SOC_EXT), NULL,
        FILE_DEVICE_UNKNOWN, FILE_DEVICE_SECURE_OPEN, FALSE, &fdo);
    if (!NT_SUCCESS(st) || !fdo) return st;

    PHAOTIAN_SOC_EXT ext = (PHAOTIAN_SOC_EXT)fdo->DeviceExtension;
    SocMemZero(ext, sizeof(*ext));
    ext->Fdo         = fdo;
    ext->Pdo         = pdo;
    ext->Kind        = SOC_DEV_UNKNOWN;
    ext->DebugSubkey = L"UNKNOWN";

    /* Identify which ACPI HTN* device this PDO represents via HardwareID */
    WCHAR hwIdBuf[128];
    ULONG resLen = 0;
    SocMemZero(hwIdBuf, sizeof(hwIdBuf));
    if (NT_SUCCESS(IoGetDeviceProperty(pdo, DevicePropertyHardwareID,
                                       sizeof(hwIdBuf) - sizeof(WCHAR), hwIdBuf, &resLen))) {
        ULONG chars = resLen / sizeof(WCHAR);
        for (ULONG i = 0; i < (ULONG)(sizeof(g_SocDeviceTable) / sizeof(g_SocDeviceTable[0])); i++) {
            if (WideContainsAscii(hwIdBuf, chars, g_SocDeviceTable[i].HidToken)) {
                ext->Kind        = g_SocDeviceTable[i].Kind;
                ext->DebugSubkey = g_SocDeviceTable[i].DebugSubkey;
                break;
            }
        }
    }

    ext->NextDevice = IoAttachDeviceToDeviceStack(fdo, pdo);
    if (!ext->NextDevice) {
        IoDeleteDevice(fdo);
        return STATUS_NO_SUCH_DEVICE;
    }

    fdo->Flags |= DO_POWER_PAGABLE;
    fdo->Flags &= ~DO_DEVICE_INITIALIZING;
    return STATUS_SUCCESS;
}

static void SocDriverUnload(PDRIVER_OBJECT driverObj) { (void)driverObj; }

NTSTATUS DriverEntry(PDRIVER_OBJECT driverObj, PUNICODE_STRING registryPath) {
    (void)registryPath;
    driverObj->MajorFunction[IRP_MJ_CREATE]         = SocDispatchCreateClose;
    driverObj->MajorFunction[IRP_MJ_CLOSE]          = SocDispatchCreateClose;
    driverObj->MajorFunction[IRP_MJ_DEVICE_CONTROL] = SocDispatchDeviceControl;
    driverObj->MajorFunction[IRP_MJ_PNP]            = SocDispatchPnp;
    driverObj->MajorFunction[IRP_MJ_POWER]          = SocDispatchPower;
    driverObj->MajorFunction[IRP_MJ_SYSTEM_CONTROL] = SocDispatchSystemControl;
    driverObj->DriverExtension->AddDevice           = SocAddDevice;
    driverObj->DriverUnload                         = SocDriverUnload;
    return STATUS_SUCCESS;
}
