/* SPDX-License-Identifier: BSD-2-Clause-Patent
 *
 * haotiangpu.c - Windows 11 ARM64 WDDM 2.0 Render-Only 3D GPU KMD for
 *                Qualcomm Adreno 830v2 (ACPI\HTN0830) on Xiaomi 15 Pro (SM8750).
 *
 * Architectural design:
 *  - Registers as a full WDDM 2.0 (Version = 0x5023, Size = 0x340) GPU driver
 *    via \Device\DxgKrnl IOCTL 0x0023003F (binary-verified on Win11 26H2 ARM64).
 *  - Reports NumberOfVideoPresentSources = 0, NumberOfChildren = 0 (Render-Only
 *    WDDM 2.0 GPU, matching Microsoft BasicRender.sys), so BasicDisplay.sys
 *    continues driving the 1440x3200 MIPI-DSI UEFI GOP display seamlessly with
 *    zero VidPn risk while DWM, DXGI, DirectX 12 (haotiand3d12.dll), and Mesa
 *    Turnip Vulkan (vulkan_freedreno.dll) use Adreno 830v2 for 3D acceleration.
 */

#include "haotiangpu.h"

#ifdef __clang__
#pragma clang diagnostic ignored "-Wunused-function"
#endif

#define HTN_GPU_TAG 0x55504748u /* 'HGPU' */

typedef NTSTATUS (*PFN_DXGK_INITIALIZE)(
    PVOID DriverObject,
    PUNICODE_STRING RegistryPath,
    PDRIVER_INITIALIZATION_DATA DriverInitializationData
);

typedef struct _HAOTIAN_GPU_PROCESS {
    HANDLE               hDxgkProcess;
    ULONG                Flags;
    PVOID                OwnerProcess;
} HAOTIAN_GPU_PROCESS, *PHAOTIAN_GPU_PROCESS;

typedef struct _HAOTIAN_GPU_DEVICE {
    PHAOTIAN_GPU_ADAPTER Adapter;
    HANDLE               hDxgkDevice;
    HANDLE               hKmdProcess;
    PVOID                OwnerProcess;
} HAOTIAN_GPU_DEVICE, *PHAOTIAN_GPU_DEVICE;

typedef struct _HAOTIAN_GPU_CONTEXT {
    PHAOTIAN_GPU_DEVICE  Device;
    ULONG                NodeOrdinal;
    ULONG                EngineAffinity;
    HANDLE               hDxgkContext;
} HAOTIAN_GPU_CONTEXT, *PHAOTIAN_GPU_CONTEXT;

#define HTN_ALLOC_MAGIC      0x434C4148u /* 'HALC' */
#define HTN_MAX_ALLOC_PAGES  65536u      /* 256 MiB max tracked Segment-1 allocation */
typedef struct _HAOTIAN_GPU_ALLOC {
    ULONG                Magic;
    ULONG                Size;
    ULONG                Width;
    ULONG                Height;
    ULONG                Format;       /* D3DDDIFORMAT */
    ULONG                DxgiFormat;   /* DXGI_FORMAT */
    ULONG                Pitch;
    ULONG                Flags;
    ULONG                AllocFlags;   /* HAOTIAN_ALLOC_FLAG_* */
    ULONG                StdType;
    BOOLEAN              IsPrimary;
    PMDL                 MappedMdl;
    ULONG                MdlOffsetPages;
    ULONG                NumPages;
    ULONG                ValidPages;
    ULONG                PfnGen;
    ULONG                CachedMdlGen;
    PMDL                 CachedMdl;
    PVOID                CachedVa;
    ULONG_PTR           *Pfns;
} HAOTIAN_GPU_ALLOC, *PHAOTIAN_GPU_ALLOC;

/* =========================================================================
 * WDDM 2.0 PnP & Core Lifecycle Callbacks
 * ========================================================================= */
/* Exact mirror of HAOTIAN_PCIE_DIAG (v4) in Mu-Silicium HaotianPcieInitDxe.c */
typedef struct _UEFI_PCIE_DIAG {
    uint32_t Magic;
    uint32_t Version;
    uint32_t Stage;
    uint32_t Flags;
    uint32_t VrmErrMask;
    uint32_t QmpErrMask;
    uint32_t CoreGdscCfg;
    uint32_t PhyGdscCfg;
    uint32_t CbcrFailMask;
    uint32_t PhyStatus;
    uint32_t LtssmState;
    uint32_t RcVenDev;
    uint32_t EpVenDev;
    uint32_t EpBar0;
    uint32_t EpCmd;
    uint32_t EpMhiVer;
    uint32_t SmmuIdr0;
    uint32_t SmmuIdr1;
    uint32_t SmmuBypassCb;
    uint32_t SmmuSlot0;
    uint32_t SmmuSlot1;
    uint32_t SmmuEmulated;
    uint32_t SmmuFaultStep;
    uint32_t SmmuFaultEsr;
    uint64_t SmmuFaultFar;
    uint32_t AcpiInstalled;
    uint32_t Reserved;
} UEFI_PCIE_DIAG;

_Static_assert(sizeof(UEFI_PCIE_DIAG) == 112u, "UEFI_PCIE_DIAG must match HaotianPcieInitDxe.c");

static VOID DumpUefiPcieDiag(VOID)
{
    PHYSICAL_ADDRESS pa;
    pa.QuadPart = 0xA353FE00LL; /* HAOTIAN_RAMOOPS_BASE + HAOTIAN_RAMOOPS_PCIE_OFF */
    volatile UEFI_PCIE_DIAG *diag = (volatile UEFI_PCIE_DIAG *)MmMapIoSpace(pa, 0x100u, MmNonCached);
    if (!diag) {
        GpuWriteDebugDword(L"PcieDiagMapErr", 1u);
        return;
    }
    uint32_t magic = diag->Magic;
    GpuWriteDebugDword(L"PcieDiagMagic", magic);
    if (magic == 0x43505448u) { /* 'HTPC' */
        uint64_t farVal = diag->SmmuFaultFar;
        GpuWriteDebugDword(L"PcieVersion",        diag->Version);
        GpuWriteDebugDword(L"PcieStage",          diag->Stage);
        GpuWriteDebugDword(L"PcieFlags",          diag->Flags);
        GpuWriteDebugDword(L"PcieVrmErr",         diag->VrmErrMask);
        GpuWriteDebugDword(L"PcieQmpErr",         diag->QmpErrMask);
        GpuWriteDebugDword(L"PcieCoreGdsc",       diag->CoreGdscCfg);
        GpuWriteDebugDword(L"PciePhyGdsc",        diag->PhyGdscCfg);
        GpuWriteDebugDword(L"PcieCbcrFail",       diag->CbcrFailMask);
        GpuWriteDebugDword(L"PciePhyStatus",      diag->PhyStatus);
        GpuWriteDebugDword(L"PcieLtssm",          diag->LtssmState);
        GpuWriteDebugDword(L"PcieRcVenDev",       diag->RcVenDev);
        GpuWriteDebugDword(L"PcieEpVenDev",       diag->EpVenDev);
        GpuWriteDebugDword(L"PcieEpBar0",         diag->EpBar0);
        GpuWriteDebugDword(L"PcieEpCmd",          diag->EpCmd);
        GpuWriteDebugDword(L"PcieEpMhiVer",       diag->EpMhiVer);
        GpuWriteDebugDword(L"PcieSmmuIdr0",       diag->SmmuIdr0);
        GpuWriteDebugDword(L"PcieSmmuIdr1",       diag->SmmuIdr1);
        GpuWriteDebugDword(L"PcieSmmuBypassCb",   diag->SmmuBypassCb);
        GpuWriteDebugDword(L"PcieSmmuSlot0",      diag->SmmuSlot0);
        GpuWriteDebugDword(L"PcieSmmuSlot1",      diag->SmmuSlot1);
        GpuWriteDebugDword(L"PcieSmmuEmulated",   diag->SmmuEmulated);
        GpuWriteDebugDword(L"PcieSmmuFaultStep",  diag->SmmuFaultStep);
        GpuWriteDebugDword(L"PcieSmmuFaultEsr",   diag->SmmuFaultEsr);
        GpuWriteDebugDword(L"PcieSmmuFaultFarLo", (ULONG)(farVal & 0xFFFFFFFFULL));
        GpuWriteDebugDword(L"PcieSmmuFaultFarHi", (ULONG)(farVal >> 32));
        GpuWriteDebugDword(L"PcieAcpiInstalled",  diag->AcpiInstalled);
    }
    MmUnmapIoSpace((PVOID)diag, 0x100u);
}

/* DIRQL callback invoked via DxgkCbSynchronizeExecution (matches BasicRender.sys 0x1400062a0) */
static BOOLEAN GpuSyncNotifyCb(PVOID Context)
{
    PHAOTIAN_GPU_ADAPTER ad = (PHAOTIAN_GPU_ADAPTER)Context;
    PFN_DXGKCB_NOTIFY_INTERRUPT pfnNotify =
        (PFN_DXGKCB_NOTIFY_INTERRUPT)ad->DxgkInterface.DxgkCbNotifyInterrupt;
    PFN_DXGKCB_QUEUE_DPC pfnQueueDpc =
        (PFN_DXGKCB_QUEUE_DPC)ad->DxgkInterface.DxgkCbQueueDpc;
    if (pfnNotify && ad->DxgkInterface.DeviceHandle) {
        pfnNotify(ad->DxgkInterface.DeviceHandle, ad->FenceNotifyBuf);
    }
    if (pfnQueueDpc && ad->DxgkInterface.DeviceHandle) {
        return pfnQueueDpc(ad->DxgkInterface.DeviceHandle);
    }
    return TRUE;
}

/* Async WDDM VidSch fence/preempt completion worker (aligned to qcdxkm8480.sys) */
static VOID GpuFenceWorkerThread(PVOID ctx)
{
    PHAOTIAN_GPU_ADAPTER ad = (PHAOTIAN_GPU_ADAPTER)ctx;
    /* Elevate WDDM fence completion worker to real-time priority (24) so DWM/LogonUI
     * SubmitCommand & Paging completions are NEVER starved behind 8 rasterizer threads! */
    (void)KeSetPriorityThread(KeGetCurrentThread(), 24);
    static BOOLEAN s_AliveLogged = FALSE;
    if (!s_AliveLogged) {
        s_AliveLogged = TRUE;
        GpuWriteDebugDword(L"FenceThreadAlive", 1u);
    }
    while (!ad->Stopping) {
        KeWaitForSingleObject(&ad->FenceEvent, Executive, KernelMode, FALSE, NULL);
        if (ad->Stopping) break;
        for (;;) {
            HAOTIAN_FENCE_WORK item;
            BOOLEAN haveItem = FALSE;
            KIRQL oldIrql = KeAcquireSpinLockRaiseToDpc(&ad->FenceLock);
            if (ad->FenceHead != ad->FenceTail) {
                item = ad->FenceQueue[ad->FenceHead];
                ad->FenceHead = (ad->FenceHead + 1u) % HAOTIAN_FENCE_QUEUE_LEN;
                haveItem = TRUE;
            } else {
                KeSetEvent(&ad->FenceDrainedEvent, 0, FALSE);
            }
            KeReleaseSpinLock(&ad->FenceLock, oldIrql);
            if (!haveItem) break;

            if (item.InterruptType == DXGK_INTERRUPT_DMA_COMPLETED) {
                ULONG n = (item.NodeOrdinal < HAOTIAN_NUM_NODES) ? item.NodeOrdinal : 0u;
                if (item.FenceId > ad->NodeCompletedFence[n]) {
                    ad->NodeCompletedFence[n] = item.FenceId;
                }
                if (item.FenceId > ad->CompletedFence) {
                    ad->CompletedFence = item.FenceId;
                }
            }

            PFN_DXGKCB_SYNCHRONIZE_EXECUTION pfnSync =
                (PFN_DXGKCB_SYNCHRONIZE_EXECUTION)ad->DxgkInterface.DxgkCbSynchronizeExecution;
            if (!pfnSync || !ad->DxgkInterface.DeviceHandle) continue;

            GpuMemZero(ad->FenceNotifyBuf, sizeof(ad->FenceNotifyBuf));
            ad->FenceNotifyBuf[0] = item.InterruptType;
            if (item.InterruptType == DXGK_INTERRUPT_DMA_COMPLETED) {
                /* Exact layout verified against Snapdragon X2 Elite qcdxkm8480.sys (0x140019e60):
                 * +0x00 InterruptType=1, +0x08 SubmissionFenceId, +0x0C NodeOrdinal, +0x10 EngineOrdinal */
                ad->FenceNotifyBuf[2] = item.FenceId;     /* +0x08 SubmissionFenceId */
                ad->FenceNotifyBuf[3] = item.NodeOrdinal; /* +0x0C NodeOrdinal */
                ad->FenceNotifyBuf[4] = item.Extra;       /* +0x10 EngineOrdinal */
            } else {
                /* Exact layout verified against Snapdragon X2 Elite qcdxkm8480.sys (0x140019e24..34):
                 * +0x00 InterruptType=2, +0x08 PreemptionFenceId, +0x0C LastCompletedFenceId, +0x10 NodeOrdinal */
                ad->FenceNotifyBuf[2] = item.FenceId;     /* +0x08 PreemptionFenceId */
                ad->FenceNotifyBuf[3] = item.Extra;       /* +0x0C LastCompletedFenceId */
                ad->FenceNotifyBuf[4] = item.NodeOrdinal; /* +0x10 NodeOrdinal */
            }
            static BOOLEAN s_WakeLogged = FALSE;
            if (!s_WakeLogged) {
                s_WakeLogged = TRUE;
                GpuWriteDebugDword(L"FenceWorkerWake", item.FenceId);
            }
            BOOLEAN retVal = FALSE;
            NTSTATUS syncSt = pfnSync(ad->DxgkInterface.DeviceHandle, GpuSyncNotifyCb, ad, 0u, &retVal);
            if (!NT_SUCCESS(syncSt)) {
                KIRQL fbIrql = KeAcquireSpinLockRaiseToDpc(&ad->SubmitLock);
                (void)GpuSyncNotifyCb(ad);
                KeReleaseSpinLock(&ad->SubmitLock, fbIrql);
            }
            static BOOLEAN s_SyncLogged = FALSE;
            if (!s_SyncLogged) {
                s_SyncLogged = TRUE;
                GpuWriteDebugDword(L"FirstSyncExecSt", (ULONG)syncSt);
                GpuWriteDebugDword(L"FirstSyncFence", item.FenceId);
            }

            KIRQL drainIrql = KeAcquireSpinLockRaiseToDpc(&ad->FenceLock);
            if (ad->FenceHead == ad->FenceTail) {
                KeSetEvent(&ad->FenceDrainedEvent, 0, FALSE);
            }
            KeReleaseSpinLock(&ad->FenceLock, drainIrql);
        }
    }
    PsTerminateSystemThread(STATUS_SUCCESS);
}

static VOID GpuQueueFenceNotify(
    PHAOTIAN_GPU_ADAPTER ad, ULONG interruptType, ULONG fenceId, ULONG nodeOrdinal, ULONG extra)
{
    if (!ad || ad->Stopping) return;
    KIRQL oldIrql = KeAcquireSpinLockRaiseToDpc(&ad->FenceLock);
    ULONG nextTail = (ad->FenceTail + 1u) % HAOTIAN_FENCE_QUEUE_LEN;
    if (nextTail != ad->FenceHead) {
        ad->FenceQueue[ad->FenceTail].InterruptType = interruptType;
        ad->FenceQueue[ad->FenceTail].FenceId       = fenceId;
        ad->FenceQueue[ad->FenceTail].NodeOrdinal   = nodeOrdinal;
        ad->FenceQueue[ad->FenceTail].Extra         = extra;
        ad->FenceTail = nextTail;
        KeResetEvent(&ad->FenceDrainedEvent);
    }
    KeReleaseSpinLock(&ad->FenceLock, oldIrql);
    KeSetEvent(&ad->FenceEvent, 0, FALSE);
}

static VOID GpuWaitFenceQueueDrained(PHAOTIAN_GPU_ADAPTER ad, ULONG timeoutMs)
{
    if (!ad || ad->Stopping) return;
    if (ad->FenceHead == ad->FenceTail) return;
    LARGE_INTEGER to;
    to.QuadPart = -(LONGLONG)timeoutMs * 10000LL;
    KeWaitForSingleObject(&ad->FenceDrainedEvent, Executive, KernelMode, FALSE, &to);
}

static VOID GpuStartFenceWorker(PHAOTIAN_GPU_ADAPTER ad)
{
    if (!ad || ad->FenceThreadHandle) return;
    ad->FenceHead = 0u;
    ad->FenceTail = 0u;
    if (NT_SUCCESS(PsCreateSystemThread(&ad->FenceThreadHandle, 0x001F03FFu, NULL, NULL, NULL,
                                        (PVOID)GpuFenceWorkerThread, ad))) {
        ObReferenceObjectByHandle(ad->FenceThreadHandle, 0x00100000u, NULL, KernelMode,
                                  &ad->FenceThreadObj, NULL);
    }
}

static VOID GpuStopFenceWorker(PHAOTIAN_GPU_ADAPTER ad)
{
    if (!ad) return;
    ad->Stopping = TRUE;
    KeSetEvent(&ad->FenceEvent, 0, FALSE);
    if (ad->FenceThreadObj) {
        KeWaitForSingleObject(ad->FenceThreadObj, Executive, KernelMode, FALSE, NULL);
        ObfDereferenceObject(ad->FenceThreadObj);
        ad->FenceThreadObj = NULL;
    }
    if (ad->FenceThreadHandle) {
        ZwClose(ad->FenceThreadHandle);
        ad->FenceThreadHandle = NULL;
    }
}

static VOID GpuStartVsyncThread(PHAOTIAN_GPU_ADAPTER ad)
{
    if (!ad || ad->VsyncThreadHandle) return;
    if (NT_SUCCESS(PsCreateSystemThread(&ad->VsyncThreadHandle, 0x001F03FFu, NULL, NULL, NULL,
                                        (PVOID)HaotianDispVsyncLoop, ad))) {
        ObReferenceObjectByHandle(ad->VsyncThreadHandle, 0x00100000u, NULL, KernelMode,
                                  &ad->VsyncThreadObj, NULL);
    }
}

static VOID GpuStopVsyncThread(PHAOTIAN_GPU_ADAPTER ad)
{
    if (!ad) return;
    ad->Stopping = TRUE;
    ad->VsyncEnabled = FALSE;
    KeSetEvent(&ad->FlipEvent, 0, FALSE);
    if (ad->VsyncThreadObj) {
        KeWaitForSingleObject(ad->VsyncThreadObj, Executive, KernelMode, FALSE, NULL);
        ObfDereferenceObject(ad->VsyncThreadObj);
        ad->VsyncThreadObj = NULL;
    }
    if (ad->VsyncThreadHandle) {
        ZwClose(ad->VsyncThreadHandle);
        ad->VsyncThreadHandle = NULL;
    }
}

static VOID A830WorkerThread(PVOID ctx)
{
    PHAOTIAN_GPU_ADAPTER ad = (PHAOTIAN_GPU_ADAPTER)ctx;
    LARGE_INTEGER delay;

    /* Boost SM8750-AB Oryon CPU clusters early (200ms) to full 3.53 / 4.32 GHz.
     * Do NOT power on unused GPU GDSC/clocks/RPMh rails (which previously burned SoC thermal
     * headroom while GMU failed to boot and caused CPU thermal clock decay by t=10s!). */
    delay.QuadPart = -2000000LL; /* 200 ms */
    KeWaitForSingleObject(&ad->StopEvent, Executive, KernelMode, FALSE, &delay);
    if (!ad->Stopping) {
        A830CpuFreqInit(ad);
    }
    delay.QuadPart = -100000000LL; /* 10000 ms */
    KeWaitForSingleObject(&ad->StopEvent, Executive, KernelMode, FALSE, &delay);
    if (!ad->Stopping) {
        A830CpuFreqVerify10s(ad);
    }
    PsTerminateSystemThread(STATUS_SUCCESS);
}

static VOID A830EnsureWorkerStarted(PHAOTIAN_GPU_ADAPTER ad)
{
    if (!ad || ad->Stopping || ad->WorkerThreadHandle) return;
    if (NT_SUCCESS(PsCreateSystemThread(&ad->WorkerThreadHandle, 0x001F03FFu, NULL, NULL, NULL,
                                        (PVOID)A830WorkerThread, ad))) {
        ObReferenceObjectByHandle(ad->WorkerThreadHandle, 0x00100000u, NULL, KernelMode,
                                  &ad->WorkerThreadObj, NULL);
        GpuWriteDebugDword(L"WorkerLaunched", 1u);
    }
}

static VOID A830StopWorker(PHAOTIAN_GPU_ADAPTER ad)
{
    if (!ad) return;
    ad->Stopping = TRUE;
    KeSetEvent(&ad->StopEvent, 0, FALSE);
    if (ad->WorkerThreadObj) {
        KeWaitForSingleObject(ad->WorkerThreadObj, Executive, KernelMode, FALSE, NULL);
        ObfDereferenceObject(ad->WorkerThreadObj);
        ad->WorkerThreadObj = NULL;
    }
    if (ad->WorkerThreadHandle) {
        ZwClose(ad->WorkerThreadHandle);
        ad->WorkerThreadHandle = NULL;
    }
}

static NTSTATUS DdiAddDevice(PVOID PhysicalDeviceObject, PVOID *MiniportDeviceContext)
{
    PHAOTIAN_GPU_ADAPTER ad;
    if (!MiniportDeviceContext) return STATUS_INVALID_PARAMETER;

    ad = (PHAOTIAN_GPU_ADAPTER)ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(*ad), HTN_GPU_TAG);
    if (!ad) return STATUS_NO_MEMORY;

    GpuMemZero(ad, sizeof(*ad));
    ad->PhysicalDeviceObject = PhysicalDeviceObject;
    KeInitializeSpinLock(&ad->RpmhLock);
    KeInitializeSpinLock(&ad->SubmitLock);
    KeInitializeSpinLock(&ad->BoLock);
    KeInitializeSpinLock(&ad->FenceLock);
    KeInitializeEvent(&ad->StopEvent, NotificationEvent, FALSE);
    KeInitializeEvent(&ad->FenceEvent, SynchronizationEvent, FALSE);
    KeInitializeEvent(&ad->FenceDrainedEvent, NotificationEvent, TRUE);
    KeInitializeEvent(&ad->FlipEvent, SynchronizationEvent, FALSE);
    KeInitializeEvent(&ad->MdlCacheMutex, SynchronizationEvent, TRUE);
    KeInitializeEvent(&ad->ScmiMutex, SynchronizationEvent, TRUE);
    ad->PowerState        = 1u; /* PowerDeviceD0 */
    ad->MonitorPowerState = 1u; /* PowerDeviceD0 */

    *MiniportDeviceContext = ad;
    GpuWriteDebugDword(L"AddDeviceCalled", 1u);
    return STATUS_SUCCESS;
}

void GpuSetHighResTimer(PHAOTIAN_GPU_ADAPTER ad, BOOLEAN enable)
{
    if (!ad) return;
    /* Serialize ExSetTimerResolution refcount updates across VSync, SetPowerState, and StopDevice */
    KeWaitForSingleObject(&ad->ScmiMutex, Executive, KernelMode, FALSE, NULL);
    if (ad->HighResTimerActive != enable) {
        if (enable) {
            (void)ExSetTimerResolution(10000u, TRUE);
        } else {
            (void)ExSetTimerResolution(0u, FALSE);
        }
        ad->HighResTimerActive = enable;
    }
    KeSetEvent(&ad->ScmiMutex, 0, FALSE);
}

static NTSTATUS DdiStartDevice(
    PVOID MiniportDeviceContext,
    PDXGK_START_INFO DxgkStartInfo,
    PDXGKRNL_INTERFACE DxgkInterface,
    PULONG NumberOfVideoPresentSources,
    PULONG NumberOfChildren)
{
    PHAOTIAN_GPU_ADAPTER ad = (PHAOTIAN_GPU_ADAPTER)MiniportDeviceContext;
    if (!ad || !DxgkStartInfo || !DxgkInterface ||
        !NumberOfVideoPresentSources || !NumberOfChildren) {
        return STATUS_INVALID_PARAMETER;
    }

    ad->AdapterLuid = DxgkStartInfo->AdapterLuid;
    SIZE_T copyLen = sizeof(ad->DxgkInterface);
    if (DxgkInterface->Size > 0u && DxgkInterface->Size < copyLen) {
        copyLen = DxgkInterface->Size;
    }
    GpuMemCopy(&ad->DxgkInterface, DxgkInterface, copyLen);

    /* Default to Xiaomi 15 Pro UEFI GOP MIPI-DSI 1440x3200 linear framebuffer */
    ad->FbPhys.QuadPart   = (LONGLONG)HAOTIAN_GOP_FB_PHYS;
    ad->FbWidth           = HAOTIAN_GOP_WIDTH;
    ad->FbHeight          = HAOTIAN_GOP_HEIGHT;
    ad->FbStride          = HAOTIAN_GOP_STRIDE;
    ad->FbSize            = HAOTIAN_GOP_FB_SIZE;
    ad->FbFormat          = 22u; /* D3DDDIFMT_X8R8G8B8 */
    ad->PostDisplayAcpiId = 0x00010100u; /* Matches Dsdt.asl GPU0._DOD / MON0._ADR */

    /* Acquire POST Display Ownership from UEFI/BasicDisplay per WDDM 1.2+/2.0 spec */
    if (ad->DxgkInterface.DxgkCbAcquirePostDisplayOwnership && ad->DxgkInterface.DeviceHandle) {
        DXGK_DISPLAY_INFORMATION dispInfo;
        GpuMemZero(&dispInfo, sizeof(dispInfo));
        PFN_DXGKCB_ACQUIRE_POST_DISPLAY_OWNERSHIP pfnAcqPost =
            (PFN_DXGKCB_ACQUIRE_POST_DISPLAY_OWNERSHIP)ad->DxgkInterface.DxgkCbAcquirePostDisplayOwnership;
        NTSTATUS postSt = pfnAcqPost(ad->DxgkInterface.DeviceHandle, &dispInfo);
        GpuWriteDebugDword(L"PostDispSt",     (ULONG)postSt);
        GpuWriteDebugDword(L"PostDispW",      dispInfo.Width);
        GpuWriteDebugDword(L"PostDispH",      dispInfo.Height);
        GpuWriteDebugDword(L"PostDispPitch",  dispInfo.Pitch);
        GpuWriteDebugDword(L"PostDispFmt",    dispInfo.ColorFormat);
        GpuWriteDebugDword(L"PostDispPhysLo", (ULONG)dispInfo.PhysicAddress.u.LowPart);
        GpuWriteDebugDword(L"PostDispAcpiId", dispInfo.AcpiId);
        if (NT_SUCCESS(postSt) && dispInfo.Width > 0u && dispInfo.Height > 0u &&
            dispInfo.PhysicAddress.QuadPart != 0) {
            ad->FbPhys            = dispInfo.PhysicAddress;
            ad->FbWidth           = dispInfo.Width;
            ad->FbHeight          = dispInfo.Height;
            ad->FbStride          = dispInfo.Pitch ? dispInfo.Pitch : (dispInfo.Width * 4u);
            ad->FbFormat          = dispInfo.ColorFormat ? dispInfo.ColorFormat : 22u;
            ad->FbSize            = ad->FbStride * ad->FbHeight;
            if (dispInfo.AcpiId != 0u) {
                ad->PostDisplayAcpiId = dispInfo.AcpiId;
            }
        }
    }

    /* Map linear GOP framebuffer VRAM region (36 MiB inside 43 MiB splash_region) */
    ad->FbMapSize = HAOTIAN_GOP_VRAM_SIZE;
    ad->FbVa = (volatile uint8_t *)MmMapIoSpace(ad->FbPhys, ad->FbMapSize, MmWriteCombined);
    if (!ad->FbVa) {
        ad->FbMapSize = ad->FbSize;
        ad->FbVa = (volatile uint8_t *)MmMapIoSpace(ad->FbPhys, ad->FbMapSize, MmWriteCombined);
    }
    ad->CurrentScanoutPa = (uint64_t)ad->FbPhys.QuadPart;
    ad->SourceVisible    = TRUE;
    ad->VsyncEnabled     = FALSE;
    ad->FbShadowValid    = FALSE;
    if (!ad->FbShadow && ad->FbSize > 0u) {
        ad->FbShadow = (uint8_t *)ExAllocatePool2(POOL_FLAG_NON_PAGED, ad->FbSize, HTN_GPU_TAG);
    }
    GpuSetHighResTimer(ad, TRUE); /* Enable 1ms kernel timer resolution while active at 60-120Hz VRR */
    HaotianDispInitMode(ad);

    /* Full WDDM 2.0 Global GPU Display + 3D + Hardware Video: 1 VidPn Source, 1 Internal Panel Child */
    *NumberOfVideoPresentSources = 1u;
    *NumberOfChildren            = 1u;
    ad->Stopping                 = FALSE;
    GpuStartFenceWorker(ad);
    GpuStartVsyncThread(ad);
    A830StartBlitWorkers(ad);
    A830EnsureWorkerStarted(ad);

    GpuWriteDebugDword(L"StartDeviceCalled", 1u);
    GpuWriteDebugDword(L"FbMapOk",           ad->FbVa ? 1u : 0u);
    GpuWriteDebugDword(L"FbMapSize",         ad->FbMapSize);
    GpuWriteDebugDword(L"DxgkDevHandleLo", (ULONG)(ULONG_PTR)ad->DxgkInterface.DeviceHandle);
    GpuWriteDebugDword(L"DxgkIfcSize",     DxgkInterface->Size);
    return STATUS_SUCCESS;
}

static NTSTATUS DdiStopDevice(PVOID MiniportDeviceContext)
{
    PHAOTIAN_GPU_ADAPTER ad = (PHAOTIAN_GPU_ADAPTER)MiniportDeviceContext;
    GpuWriteDebugDword(L"StopDeviceCalled", 1u);
    if (ad) {
        GpuWriteDebugDword(L"VsyncCount",      ad->VsyncCount);
        GpuWriteDebugDword(L"SetSrcAddrCount", ad->SetSrcAddrCount);
        GpuWriteDebugDword(L"EscPresFullCnt",  ad->EscPresFullCnt);
        GpuWriteDebugDword(L"EscPresDirtyCnt", ad->EscPresDirtyCnt);
        GpuWriteDebugDword(L"EscPresWrittenKB",ad->EscPresWrittenKB);
    }
    A830StopWorker(ad);
    A830StopBlitWorkers(ad);
    GpuStopVsyncThread(ad);
    GpuStopFenceWorker(ad);
    A830HwShutdown(ad);
    GpuSetHighResTimer(ad, FALSE);
    return STATUS_SUCCESS;
}

static NTSTATUS DdiRemoveDevice(PVOID MiniportDeviceContext)
{
    PHAOTIAN_GPU_ADAPTER ad = (PHAOTIAN_GPU_ADAPTER)MiniportDeviceContext;
    GpuWriteDebugDword(L"RemoveDeviceCalled", 1u);
    if (ad) {
        A830StopWorker(ad);
        GpuStopVsyncThread(ad);
        GpuStopFenceWorker(ad);
        A830HwShutdown(ad);
        GpuSetHighResTimer(ad, FALSE);
        if (ad->FbShadow) {
            ExFreePoolWithTag(ad->FbShadow, HTN_GPU_TAG);
            ad->FbShadow = NULL;
        }
        ExFreePoolWithTag(ad, HTN_GPU_TAG);
    }
    return STATUS_SUCCESS;
}

static NTSTATUS DdiDispatchIoRequest(PVOID MiniportDeviceContext, ULONG VidPnSourceId, PVOID VideoRequestPacket)
{
    (void)MiniportDeviceContext; (void)VidPnSourceId; (void)VideoRequestPacket;
    return STATUS_NOT_SUPPORTED;
}

static BOOLEAN DdiInterruptRoutine(PVOID MiniportDeviceContext, ULONG MessageNumber)
{
    (void)MessageNumber;
    return A830HandleInterrupt((PHAOTIAN_GPU_ADAPTER)MiniportDeviceContext);
}

static VOID DdiDpcRoutine(PVOID MiniportDeviceContext)
{
    PHAOTIAN_GPU_ADAPTER ad = (PHAOTIAN_GPU_ADAPTER)MiniportDeviceContext;
    if (!ad) return;
    PFN_DXGKCB_NOTIFY_DPC pfnNotifyDpc =
        (PFN_DXGKCB_NOTIFY_DPC)ad->DxgkInterface.DxgkCbNotifyDpc;
    if (pfnNotifyDpc && ad->DxgkInterface.DeviceHandle) {
        pfnNotifyDpc(ad->DxgkInterface.DeviceHandle);
    }
}

static NTSTATUS DdiQueryChildRelations(PVOID MiniportDeviceContext, PVOID ChildRelations, ULONG ChildRelationsSize)
{
    PHAOTIAN_GPU_ADAPTER ad = (PHAOTIAN_GPU_ADAPTER)MiniportDeviceContext;
    if (!ad || !ChildRelations || ChildRelationsSize < 2u * sizeof(DXGK_CHILD_DESCRIPTOR)) {
        return STATUS_INVALID_PARAMETER;
    }
    GpuMemZero(ChildRelations, ChildRelationsSize);
    PDXGK_CHILD_DESCRIPTOR desc = (PDXGK_CHILD_DESCRIPTOR)ChildRelations;
    /* Exact 28-byte descriptor verified against Win11 26H2 BasicDisplay.sys (0x14000c860) */
    desc[0].ChildDeviceType             = 1u;          /* TypeVideoOutput */
    desc[0].InterfaceTechnology         = 0x80000000u; /* D3DKMDT_VOT_INTERNAL */
    desc[0].MonitorOrientationAwareness = 1u;          /* D3DKMDT_MOA_NONE */
    desc[0].SupportsSdtvModes           = FALSE;
    desc[0].HpdAwareness                = 1u;          /* HpdAwarenessAlwaysConnected */
    desc[0].AcpiUid                     = ad->PostDisplayAcpiId;
    desc[0].ChildUid                    = 0u;          /* TargetId 0 */
    /* desc[1] stays zeroed (TypeUninitialized sentinel) */
    GpuWriteDebugDword(L"ChildRelCalled", ChildRelationsSize);
    return STATUS_SUCCESS;
}

static NTSTATUS DdiQueryChildStatus(PVOID MiniportDeviceContext, PVOID ChildStatus, BOOLEAN NonDestructiveOnly)
{
    (void)MiniportDeviceContext; (void)NonDestructiveOnly;
    if (!ChildStatus) return STATUS_INVALID_PARAMETER;
    PDXGK_CHILD_STATUS st = (PDXGK_CHILD_STATUS)ChildStatus;
    if (st->ChildUid != 0u) return STATUS_INVALID_PARAMETER;
    if (st->Type == 1u) { /* StatusConnection */
        st->HotPlug.Connected = TRUE;
        return STATUS_SUCCESS;
    }
    if (st->Type == 2u) { /* StatusRotation */
        return STATUS_INVALID_PARAMETER;
    }
    return STATUS_NOT_SUPPORTED;
}

static void BuildHaotianEdid(uint8_t edid[128], ULONG w, ULONG h)
{
    GpuMemZero(edid, 128u);
    /* Standard EDID v1.3 8-byte header */
    edid[0] = 0x00; edid[1] = 0xFF; edid[2] = 0xFF; edid[3] = 0xFF;
    edid[4] = 0xFF; edid[5] = 0xFF; edid[6] = 0xFF; edid[7] = 0x00;
    /* Manufacturer 'XMI' = ((24<<10)|(13<<5)|9) = 0x61A9 -> big-endian 61 A9 */
    edid[8]  = 0x61; edid[9]  = 0xA9;
    edid[10] = 0x50; edid[11] = 0x87; /* Product ID 0x8750 */
    edid[12] = 0x01; edid[16] = 0x01; edid[17] = 0x24; /* Week 1, Year 2026 */
    edid[18] = 0x01; edid[19] = 0x03; /* EDID v1.3 */
    edid[20] = 0x80;                  /* Digital input */
    edid[21] = 0x16; edid[22] = 0x31; /* 22cm x 49cm (~166 DPI -> Windows selects clean 150%-200% scaling instead of 400%+ oversized UI/tooltips!) */
    edid[23] = 0x78;                  /* Gamma 2.2 */
    edid[24] = 0x0A;                  /* RGB color, Preferred timing in DTD 1 */
    /* Standard sRGB chromaticity */
    edid[25] = 0xEE; edid[26] = 0x91; edid[27] = 0xA3; edid[28] = 0x54;
    edid[29] = 0x4C; edid[30] = 0x99; edid[31] = 0x26; edid[32] = 0x0F;
    edid[33] = 0x50; edid[34] = 0x54;
    /* Standard timings unused (0x01, 0x01) */
    for (ULONG i = 38u; i < 54u; i++) edid[i] = 0x01;
    /* DTD 1 (bytes 54..71): Native w x h @ 60Hz */
    ULONG hBlank = 64u, vBlank = 32u;
    ULONG pclk10k = ((w + hBlank) * (h + vBlank) * 60u) / 10000u;
    if (pclk10k > 0xFFFFu) pclk10k = 0xFFFFu;
    edid[54] = (uint8_t)(pclk10k & 0xFFu);
    edid[55] = (uint8_t)((pclk10k >> 8) & 0xFFu);
    edid[56] = (uint8_t)(w & 0xFFu);
    edid[57] = (uint8_t)(hBlank & 0xFFu);
    edid[58] = (uint8_t)((((w >> 8) & 0xFu) << 4) | ((hBlank >> 8) & 0xFu));
    edid[59] = (uint8_t)(h & 0xFFu);
    edid[60] = (uint8_t)(vBlank & 0xFFu);
    edid[61] = (uint8_t)((((h >> 8) & 0xFu) << 4) | ((vBlank >> 8) & 0xFu));
    edid[62] = 16u; edid[63] = 16u; edid[64] = 0x44u; edid[65] = 0x00u;
    /* Image size in mm: 220mm x 490mm (low 8 bits in 66/67, high 4 bits in 68) */
    edid[66] = (uint8_t)(220u & 0xFFu); edid[67] = (uint8_t)(490u & 0xFFu);
    edid[68] = (uint8_t)((((220u >> 8) & 0xFu) << 4) | ((490u >> 8) & 0xFu));
    edid[69] = 0u;  edid[70] = 0u;  edid[71] = 0x1Eu; /* Digital separate +H +V */
    /* DTD 2 (bytes 72..89): Monitor Name "Xiaomi 15 Pro" */
    edid[75] = 0xFC;
    static const char kName[13] = { 'X','i','a','o','m','i',' ','1','5',' ','P','r','o' };
    GpuMemCopy(&edid[77], kName, 13u);
    /* DTD 3 (bytes 90..107): Dummy descriptor */
    edid[93] = 0x10;
    /* DTD 4 (bytes 108..125): Dummy descriptor */
    edid[111] = 0x10;
    /* Checksum at byte 127 */
    uint8_t sum = 0u;
    for (ULONG i = 0u; i < 127u; i++) sum = (uint8_t)(sum + edid[i]);
    edid[127] = (uint8_t)(0u - sum);
}

static NTSTATUS DdiQueryDeviceDescriptor(PVOID MiniportDeviceContext, ULONG ChildUid, PVOID DeviceDescriptor)
{
    PHAOTIAN_GPU_ADAPTER ad = (PHAOTIAN_GPU_ADAPTER)MiniportDeviceContext;
    if (!ad || ChildUid != 0u || !DeviceDescriptor) return STATUS_INVALID_PARAMETER;
    PDXGK_DEVICE_DESCRIPTOR dd = (PDXGK_DEVICE_DESCRIPTOR)DeviceDescriptor;
    if (!dd->DescriptorBuffer || dd->DescriptorLength == 0u) return STATUS_INVALID_PARAMETER;
    if (dd->DescriptorOffset >= 256u) {
        return STATUS_GRAPHICS_MONITOR_NO_MORE_DESCRIPTOR_DATA;
    }
    uint8_t edid[256];
    HaotianBuildEdid256(edid, ad->FbWidth ? ad->FbWidth : HAOTIAN_GOP_WIDTH,
                        ad->FbHeight ? ad->FbHeight : HAOTIAN_GOP_HEIGHT);
    ULONG avail = 256u - dd->DescriptorOffset;
    ULONG toCopy = (dd->DescriptorLength < avail) ? dd->DescriptorLength : avail;
    GpuMemCopy(dd->DescriptorBuffer, edid + dd->DescriptorOffset, toCopy);
    return STATUS_SUCCESS;
}

static NTSTATUS DdiSetPowerState(PVOID MiniportDeviceContext, ULONG DeviceUid, ULONG DevicePowerState, ULONG ActionType)
{
    PHAOTIAN_GPU_ADAPTER ad = (PHAOTIAN_GPU_ADAPTER)MiniportDeviceContext;
    (void)ActionType;
    if (!ad) return STATUS_SUCCESS;
    if (DeviceUid == 0xFFFFFFFFu) {
        ad->PowerState = DevicePowerState;
        GpuWriteDebugDword(L"LastPowerState", DevicePowerState);
    } else {
        ad->MonitorPowerState = DevicePowerState;
        GpuWriteDebugDword(L"LastMonPowerState", DevicePowerState);
    }
    BOOLEAN sleeping = (ad->PowerState > 1u || ad->MonitorPowerState > 1u || !ad->SourceVisible) ? TRUE : FALSE;
    A830SetDisplayBlanked(ad, sleeping);
    if (sleeping) {
        /* Entering D2/D3 (Modern Standby / display off): release 1ms tick, step CPUs to idle OPP,
         * blank AMOLED scanout to pure black, and wake VSync thread so it parks on FlipEvent. */
        A830CpuFreqSetLevel(ad, 0u);
        GpuSetHighResTimer(ad, FALSE);
        KeSetEvent(&ad->FlipEvent, 0, FALSE);
    } else if (DevicePowerState == 1u) {
        /* Both adapter and display are back in D0: refresh activity timestamp and wake VSync loop. */
        ad->LastPresentQpc = KeQueryPerformanceCounter(NULL).QuadPart;
        KeSetEvent(&ad->FlipEvent, 0, FALSE);
    }
    return STATUS_SUCCESS;
}

static VOID DdiResetDevice(PVOID MiniportDeviceContext)
{
    (void)MiniportDeviceContext;
}

static PVOID g_DxgkFileObj = NULL;

static VOID DdiUnload(VOID)
{
    if (g_DxgkFileObj) {
        ObfDereferenceObject(g_DxgkFileObj);
        g_DxgkFileObj = NULL;
    }
}

/* =========================================================================
 * WDDM 2.0 QueryAdapterInfo (Offsets Verified Against BasicRender.sys)
 * ========================================================================= */
static ULONG g_QaiTypesMask = 0u;

static NTSTATUS DdiQueryAdapterInfo(PVOID MiniportDeviceContext, PDXGKARG_QUERYADAPTERINFO args)
{
    PHAOTIAN_GPU_ADAPTER ad = (PHAOTIAN_GPU_ADAPTER)MiniportDeviceContext;
    if (!ad || !args || !args->pOutputData) return STATUS_INVALID_PARAMETER;

    uint8_t *out = (uint8_t *)args->pOutputData;
    ULONG outSz  = args->OutputDataSize;
    if (args->Type < 32u) {
        ULONG bit = (1u << args->Type);
        if ((g_QaiTypesMask & bit) == 0u) {
            g_QaiTypesMask |= bit;
            GpuWriteDebugDword(L"QaiTypesMask", g_QaiTypesMask);
            GpuWriteDebugDword(L"QaiLastType",  args->Type);
            GpuWriteDebugDword(L"QaiLastSize",  outSz);
        }
    }

    switch (args->Type) {
    case DXGKQAITYPE_UMDRIVERPRIVATE: {
        /* Qualcomm-style KMD -> haotiand3d11.dll / haotiand3d12.dll adapter metadata + early UMD telemetry.
         * dxgkrnl.sys zeroes args->pOutputData before calling DdiQueryAdapterInfo(UMDRIVERPRIVATE),
         * so haotiand3d11.dll encodes the telemetry stage in OutputDataSize:
         *   64 = OpenAdapter10_2, 68 = GetSupportedVersions, 72 = GetCaps,
         *   76 = CalcPrivateDeviceSize, 80 = CreateDevice, 84 = UMD12 OpenAdapter12. */
        static ULONG s_QaiPrivCalls = 0u;
        static ULONG s_Umd11Open = 0u, s_Umd11Ver = 0u, s_Umd11Caps = 0u;
        static ULONG s_Umd11Calc = 0u, s_Umd11Dev = 0u, s_Umd12Open = 0u;
        s_QaiPrivCalls++;
        if (s_QaiPrivCalls <= 64u || (s_QaiPrivCalls & 0x3Fu) == 0u) {
            GpuWriteDebugDword(L"QaiPrivCalls", s_QaiPrivCalls);
        }
        if (outSz == 64u) {
            s_Umd11Open++;
            if (s_Umd11Open <= 32u) GpuWriteDebugDword(L"Umd11QaiOpen", s_Umd11Open);
        } else if (outSz == 68u) {
            s_Umd11Ver++;
            if (s_Umd11Ver <= 32u) GpuWriteDebugDword(L"Umd11QaiVer", s_Umd11Ver);
        } else if (outSz == 72u) {
            s_Umd11Caps++;
            if (s_Umd11Caps <= 32u) GpuWriteDebugDword(L"Umd11QaiCaps", s_Umd11Caps);
        } else if (outSz == 76u) {
            s_Umd11Calc++;
            if (s_Umd11Calc <= 32u) GpuWriteDebugDword(L"Umd11QaiCalcDev", s_Umd11Calc);
        } else if (outSz == 80u) {
            s_Umd11Dev++;
            if (s_Umd11Dev <= 32u) GpuWriteDebugDword(L"Umd11QaiCreateDev", s_Umd11Dev);
        } else if (outSz == 84u) {
            s_Umd12Open++;
            if (s_Umd12Open <= 32u) GpuWriteDebugDword(L"Umd12QaiOpen", s_Umd12Open);
        }
        if (outSz < sizeof(HAOTIAN_UMD_ADAPTER_PRIV)) {
            GpuMemZero(out, outSz);
            return STATUS_SUCCESS;
        }
        HAOTIAN_UMD_ADAPTER_PRIV priv;
        GpuMemZero(&priv, sizeof(priv));
        priv.Magic       = HAOTIAN_UMD_PRIV_MAGIC;
        priv.Version     = 1u;
        priv.WddmVersion = DXGKDDI_WDDMv2_9;
        priv.ChipId      = 0x44050001u;
        priv.NumNodes    = HAOTIAN_NUM_NODES;
        priv.FbWidth     = ad->FbWidth  ? ad->FbWidth  : HAOTIAN_GOP_WIDTH;
        priv.FbHeight    = ad->FbHeight ? ad->FbHeight : HAOTIAN_GOP_HEIGHT;
        priv.FbStride    = ad->FbStride ? ad->FbStride : (priv.FbWidth * 4u);
        priv.GpuVaBits   = 39u;
        priv.GmemSize    = 0x00C00000u; /* 12 MiB Adreno 830 GMEM */
        GpuMemCopy(out, &priv, sizeof(priv));
        return STATUS_SUCCESS;
    }

    case DXGKQAITYPE_DRIVERCAPS: {
        /* Full WDDM 2.0 (0x2000) Global Display + 3D + Hardware Video KMD
         * Aligned directly to Snapdragon X2 Elite official KMD (qcdxkm8480.sys). */
        if (outSz < 0x154u) {
            GpuWriteDebugDword(L"QaiCapsTooSmall", outSz);
            return STATUS_BUFFER_TOO_SMALL;
        }
        GpuMemZero(out, outSz);
        *(uint64_t *)(out + 0x00u) = 0xFFFFFFFFFFFFFFFFULL; /* HighestAcceptableAddress */
        *(uint32_t *)(out + 0x34u) = 0x08201CF2u;           /* PresentationCaps (qcdxkm8480.sys 0x140737844) */
        *(uint32_t *)(out + 0x3Cu) = 0x0000000Bu;           /* FlipCaps (qcdxkm850.sys 0x14033a4b0: no FlipIndependent 0x40!) */
        *(uint32_t *)(out + 0x40u) = 0x00000007u;           /* SchedulingCaps (qcdxkm850/8480) */
        *(uint32_t *)(out + 0x44u) = 0x00000078u;           /* MemoryManagementCaps (qcdxkm850.sys 0x14033a4f4: exact 0x78!) */
        *(uint32_t *)(out + 0x4Cu) = HAOTIAN_NUM_NODES;     /* 8 Qualcomm 3D + Video nodes */
        *(uint32_t *)(out + 0x150u) = DXGKDDI_WDDMv2_9;     /* WDDMVersion = DXGKDDI_WDDMv2_9 (0x2900: enables VRR/DRR) */
        if (outSz >= 0x21Cu) {
            *(uint32_t *)(out + 0x210u) = 100u;             /* GraphicsPreemptionGranularity = PRIMITIVE */
            *(uint32_t *)(out + 0x214u) = 100u;             /* ComputePreemptionGranularity = DISPATCH */
            *(uint8_t  *)(out + 0x218u) = 1u;               /* SupportNonVGA */
            *(uint8_t  *)(out + 0x219u) = 1u;               /* SupportSmoothRotation = 1 (matches qcdxkm8480.sys) */
            *(uint8_t  *)(out + 0x21Au) = 1u;               /* SupportPerEngineTDR */
            *(uint8_t  *)(out + 0x21Bu) = 0u;               /* SupportDirectFlip = 0 (UEFI GOP linear scanout cannot HW-flip arbitrary VA) */
        }
        if (outSz >= 0x228u) {
            *(uint8_t  *)(out + 0x21Cu) = 0u;               /* SupportMultiPlaneOverlay = 0 (single primary plane) */
            *(uint8_t  *)(out + 0x21Du) = 0u;               /* SupportRuntimePowerManagement = 0 (always-on max perf; avoids QAI Type 6/7 PoFx) */
            *(uint8_t  *)(out + 0x21Eu) = 0u;               /* SupportSurpriseRemovalInHibernation = 0 */
            *(uint8_t  *)(out + 0x21Fu) = 0u;               /* HybridDiscrete = 0 */
            *(uint32_t *)(out + 0x220u) = 1u;               /* MaxOverlayPlanes = 1 (matches qcdxkm8480.sys when MPO=0) */
            *(uint8_t  *)(out + 0x224u) = 0u;               /* HybridIntegrated = 0 (standalone single-GPU SoC) */
        }
        if (outSz >= 0x244u) {
            /* MiscCaps (+0x240): bit4 = IndependentVidPnVSyncControl (0x10).
             * Do NOT set bit0 (SupportContextlessPresent) so DdiPresent always receives a valid hContext. */
            *(uint32_t *)(out + 0x240u) |= 0x00000010u;
        }
        GpuWriteDebugDword(L"QaiDriverCapsOk", outSz);
        return STATUS_SUCCESS;
    }

    case DXGKQAITYPE_QUERYSEGMENT3: {
        /* 2 Segments: Seg 1 = 2 GiB System Memory Aperture, Seg 2 = 36 MiB GOP Linear VRAM */
        if (outSz < 0x20u) return STATUS_BUFFER_TOO_SMALL;
        uint8_t *segDesc = *(uint8_t **)(out + 0x08u);
        if (!segDesc) {
            *(uint32_t *)(out + 0x00u) = 2u; /* NbSegment = 2 */
            return STATUS_SUCCESS;
        }
        GpuMemZero(segDesc, 2u * 0x38u);
        *(uint32_t *)(out + 0x10u) = 1u;      /* PagingBufferSegmentId = 1 */
        *(uint32_t *)(out + 0x14u) = 0x1000u; /* PagingBufferSize = 4 KiB */
        *(uint32_t *)(out + 0x18u) = 0x130u;  /* PagingBufferPrivateDataSize */

        /* Segment 1: System Memory Aperture (matched to X2 Elite, without DirectFlip) */
        *(uint32_t *)(segDesc + 0x00u) = 0x00080015u;
        *(uint64_t *)(segDesc + 0x08u) = 0ULL;
        *(uint64_t *)(segDesc + 0x10u) = 0ULL;
        *(uint64_t *)(segDesc + 0x18u) = 0x200000000ULL;
        *(uint32_t *)(segDesc + 0x20u) = 0u;
        *(uint64_t *)(segDesc + 0x28u) = 0ULL;
        *(uint64_t *)(segDesc + 0x30u) = 0x200000000ULL;

        /* Segment 2: Linear Framebuffer VRAM backed by UEFI GOP 0xFC800000 (36 MiB) */
        uint8_t *seg2 = segDesc + 0x38u;
        uint64_t fbPa = ad->FbPhys.QuadPart ? (uint64_t)ad->FbPhys.QuadPart : HAOTIAN_GOP_FB_PHYS;
        uint64_t vramSz = ad->FbMapSize ? (uint64_t)ad->FbMapSize : (uint64_t)HAOTIAN_GOP_VRAM_SIZE;
        *(uint32_t *)(seg2 + 0x00u) = 0x00000004u; /* CpuVisible only (no DirectFlip on static GOP) */
        *(uint64_t *)(seg2 + 0x08u) = 0ULL;        /* BaseAddress = 0 (matches qcdxkm8480) */
        *(uint64_t *)(seg2 + 0x10u) = fbPa;        /* CpuTranslatedAddress = 0xFC800000 */
        *(uint64_t *)(seg2 + 0x18u) = vramSz;      /* Size */
        *(uint32_t *)(seg2 + 0x20u) = 0u;
        *(uint64_t *)(seg2 + 0x28u) = 0ULL;
        *(uint64_t *)(seg2 + 0x30u) = vramSz;      /* CommitLimit */

        GpuWriteDebugDword(L"QaiSeg3Ok", outSz);
        A830EnsureWorkerStarted(ad);
        return STATUS_SUCCESS;
    }

    case DXGKQAITYPE_QUERYSEGMENT4: {
        /* 2 Segments: Seg 1 = System Memory Aperture (X2 Elite flags), Seg 2 = GOP Linear VRAM */
        if (outSz < 0x28u) return STATUS_BUFFER_TOO_SMALL;
        uint8_t *segDesc = *(uint8_t **)(out + 0x08u);
        if (!segDesc) {
            *(uint32_t *)(out + 0x00u) = 2u; /* NbSegment = 2 */
            GpuWriteDebugDword(L"QaiSeg4Count", 2u);
            return STATUS_SUCCESS;
        }
        uint64_t stride = *(uint64_t *)(out + 0x20u);
        if (stride < 0x58u) stride = 0x58u;
        GpuMemZero(segDesc, (SIZE_T)(2ULL * stride));
        *(uint32_t *)(out + 0x10u) = 1u;      /* PagingBufferSegmentId = 1 */
        *(uint32_t *)(out + 0x14u) = 0x10000u;/* PagingBufferSize = 64 KiB (qcdxkm8480) */
        *(uint32_t *)(out + 0x18u) = 0x130u;  /* PagingBufferPrivateDataSize */

        /* Segment 1: System Memory Aperture (2 GiB) — CpuVisible | Aperture | Cached */
        *(uint32_t *)(segDesc + 0x00u) = 0x00080015u;
        *(uint64_t *)(segDesc + 0x08u) = 0ULL;
        *(uint64_t *)(segDesc + 0x10u) = 0x200000000ULL;
        *(uint64_t *)(segDesc + 0x18u) = 0x200000000ULL;
        *(uint64_t *)(segDesc + 0x28u) = 0ULL;

        /* Segment 2: Linear Framebuffer VRAM at 0xFC800000 (36 MiB inside splash_region) */
        uint8_t *seg2 = segDesc + (SIZE_T)stride;
        uint64_t fbPa = ad->FbPhys.QuadPart ? (uint64_t)ad->FbPhys.QuadPart : HAOTIAN_GOP_FB_PHYS;
        uint64_t vramSz = ad->FbMapSize ? (uint64_t)ad->FbMapSize : (uint64_t)HAOTIAN_GOP_VRAM_SIZE;
        *(uint32_t *)(seg2 + 0x00u) = 0x00000004u; /* CpuVisible only (no DirectFlip on static GOP) */
        *(uint64_t *)(seg2 + 0x08u) = 0ULL;        /* BaseAddress = 0 (matches qcdxkm8480 0x140737e44) */
        *(uint64_t *)(seg2 + 0x10u) = vramSz;      /* Size */
        *(uint64_t *)(seg2 + 0x18u) = vramSz;      /* CommitLimit */
        *(uint64_t *)(seg2 + 0x28u) = fbPa;        /* CpuTranslatedAddress = 0xFC800000 */

        GpuWriteDebugDword(L"QaiSeg4Ok", outSz);
        A830EnsureWorkerStarted(ad);
        return STATUS_SUCCESS;
    }

    case DXGKQAITYPE_PREFERREDGPUNODE: {
        /* Verified against BasicRender.sys (0x140006184): +0x04 NodeOrdinal = 0 (3D Core), +0x08 EngineCount = 1 */
        if (outSz < 12u) return STATUS_BUFFER_TOO_SMALL;
        GpuMemZero(out, outSz);
        *(uint32_t *)(out + 0x04u) = 0u;
        *(uint32_t *)(out + 0x08u) = 1u;
        return STATUS_SUCCESS;
    }

    case DXGKQAITYPE_HISTORYBUFFERPRECISION: {
        uint32_t cnt = outSz >> 2;
        uint32_t *p = (uint32_t *)out;
        for (uint32_t i = 0; i < cnt; i++) p[i] = 64u;
        return STATUS_SUCCESS;
    }

    case DXGKQAITYPE_GPUMMUCAPS: {
        /* Exact DXGK_GPUMMUCAPS layout verified against qcdxkm850.sys (0x14033a690):
         * +0x00 Flags, +0x04 VirtualAddressMode, +0x08 VirtualAddressBitCount (9*levels + 12 = 39),
         * +0x0C LeafPageTableSize, +0x10 PageTableLevelCount */
        if (outSz < 0x14u) return STATUS_BUFFER_TOO_SMALL;
        GpuMemZero(out, outSz);
        *(uint32_t *)(out + 0x00u) = 0x00000007u; /* ReadOnly | NoExecute | CacheCoherent */
        *(uint32_t *)(out + 0x04u) = 0u;          /* VirtualAddressMode */
        *(uint32_t *)(out + 0x08u) = 39u;         /* VirtualAddressBitCount = 3*9 + 12 (qcdxkm850) */
        *(uint32_t *)(out + 0x0Cu) = 0x1000u;     /* LeafPageTableSize = 4 KiB */
        *(uint32_t *)(out + 0x10u) = 3u;          /* PageTableLevelCount */
        GpuWriteDebugDword(L"QaiGpuMmuOk", outSz);
        return STATUS_SUCCESS;
    }

    case DXGKQAITYPE_PAGETABLELEVELDESC: {
        /* Exact DXGK_PAGE_TABLE_LEVEL_DESC verified against qcdxkm850.sys (0x14033a754):
         * +0x00 PageTableIndexBitCount = 9 (3*9 + 12 = 39-bit VA),
         * +0x04 PageTableSegmentId = 1 (1-based segment ID, NOT byte size!),
         * +0x08 PagingProcessPageTableSegmentId = 1,
         * +0x0C PageTableSizeInBytes = 0x1000,
         * +0x10 PageTableAlignmentInBytes = 0x1000 (power of 2) */
        if (outSz < 0x14u) return STATUS_BUFFER_TOO_SMALL;
        static ULONG s_PtDescCount = 0u;
        GpuMemZero(out, outSz);
        *(uint32_t *)(out + 0x00u) = 9u;      /* PageTableIndexBitCount */
        *(uint32_t *)(out + 0x04u) = 1u;      /* PageTableSegmentId */
        *(uint32_t *)(out + 0x08u) = 1u;      /* PagingProcessPageTableSegmentId */
        *(uint32_t *)(out + 0x0Cu) = 0x1000u; /* PageTableSizeInBytes */
        *(uint32_t *)(out + 0x10u) = 0u;      /* +0x10 = 0 (exact match to qcdxkm8480 0x140737cd4 & qcdxkm850 0x14033a758) */
        s_PtDescCount++;
        GpuWriteDebugDword(L"QaiPageTblCount", s_PtDescCount);
        return STATUS_SUCCESS;
    }

    case DXGKQAITYPE_PHYSICALADAPTERCAPS: {
        /* Exact layout verified against Snapdragon X2 Elite qcdxkm8480.sys (0x140738418..0x140738438)
         * and qcdxkm850.sys (0x14033ab60..0x14033ab7c):
         * +0x00 NumExecutionNodes, +0x02 PagingNodeIndex,
         * +0x08 DxgkPhysicalAdapterHandle (= DxgkInterface.DeviceHandle),
         * +0x10 Flags = 0x12 (GpuMmuSupported (0x02) | AllowHardwareProtectedNoVpr (0x10)).
         * Leaving Flags = 0 disables GpuMmu on Physical Adapter 0 and skips GetRootPageTableSize! */
        if (outSz < 0x14u) return STATUS_BUFFER_TOO_SMALL;
        GpuMemZero(out, outSz);
        *(uint16_t *)(out + 0x00u) = (uint16_t)HAOTIAN_NUM_NODES; /* 8 execution nodes (3D + Video) */
        *(uint16_t *)(out + 0x02u) = 0u; /* PagingNodeIndex */
        *(HANDLE   *)(out + 0x08u) = ad->DxgkInterface.DeviceHandle;
        *(uint32_t *)(out + 0x10u) = 0x00000012u; /* GpuMmuSupported | AllowHardwareProtectedNoVpr (X2 Elite & 850) */
        GpuWriteDebugDword(L"QaiPhysCapsOk", outSz);
        return STATUS_SUCCESS;
    }

    case DXGKQAITYPE_DISPLAY_DRIVERCAPS_EXT: {
        /* Binary-verified dxgkrnl.sys (0x1401012dc..0x140101308 & 0x1401018c4..0x14010198c):
         * VirtualRefreshRateSupport (bit 5) requires WDDMVersion >= 0x2900, NumVidPnSources > 0,
         * and VirtualModeSupport (bit 1). ChildUid=0 passes DoesTargetIdSupportDwmClone
         * ((ChildUid & 0xFF000000) == 0 at 0x1401398f8), so ADAPTER_DISPLAY+0x121=1 and
         * TargetMode.MinimumVSyncFreq (1-120 Hz LTPO) is enabled for Windows DRR/VRR. */
        if (outSz < 4u) return STATUS_BUFFER_TOO_SMALL;
        GpuMemZero(out, outSz);
        *(uint32_t *)(out + 0x00u) =
            DXGK_DISPCAPS_EXT_VIRTUAL_MODE | DXGK_DISPCAPS_EXT_VIRTUAL_REFRESH_RATE;
        return STATUS_SUCCESS;
    }

    case DXGKQAITYPE_QUERYCOLORIMETRYOVERRIDES: {
        /* Exact match to Qualcomm qcdxkm8480.sys (0x140738bd8..0x140738dd4) & Microsoft WDK DXGK_COLORIMETRY spec:
         * FormatBitDepths (+0x2C) MUST have at least one RGB BPC bit set (0x01 | (0x03 << 2) = 0x0D: 6bpc|8bpc). */
        if (outSz < 0x34u) return STATUS_BUFFER_TOO_SMALL;
        GpuMemZero(out, outSz);
        *(uint32_t *)(out + 0x2Cu) = 0x01u | (0x03u << 2);
        return STATUS_SUCCESS;
    }

    case DXGKQAITYPE_ADAPTERPERFDATA: {
        /* Verified against Snapdragon X2 Elite qcdxkm8480.sys (0x140738e9c): min OutputDataSize = 0x2C */
        if (outSz < 0x2Cu) return STATUS_BUFFER_TOO_SMALL;
        GpuMemZero(out, outSz);
        *(uint64_t *)(out + 0x00u) = 4200000000ULL; /* MemoryFrequency (4.2 GHz LPDDR5X) */
        *(uint64_t *)(out + 0x08u) = 4200000000ULL; /* MaxMemoryFrequency */
        *(uint64_t *)(out + 0x10u) = 4200000000ULL; /* MaxMemoryFrequencyOC */
        *(uint64_t *)(out + 0x18u) = 0ULL;          /* MemoryBandwidth */
        *(uint32_t *)(out + 0x20u) = 0u;            /* PCIEBandwidth */
        *(uint32_t *)(out + 0x24u) = 0u;            /* FanRPM */
        *(uint32_t *)(out + 0x28u) = 0u;            /* Power */
        return STATUS_SUCCESS;
    }

    case DXGKQAITYPE_ADAPTERPERFDATACAPS: {
        /* Verified against Snapdragon X2 Elite qcdxkm8480.sys (0x14073901c): min OutputDataSize = 0x35 (53) */
        if (outSz < 0x35u) return STATUS_BUFFER_TOO_SMALL;
        GpuMemZero(out, outSz);
        *(uint64_t *)(out + 0x00u) = 67200000000ULL; /* MaxMemoryBandwidth (67.2 GB/s LPDDR5X) */
        *(uint64_t *)(out + 0x08u) = 0ULL;           /* MaxPCIEBandwidth */
        *(uint64_t *)(out + 0x10u) = 0ULL;           /* MaxFanRPM / flags */
        *(uint8_t  *)(out + 0x34u) = 0u;             /* SoftwareOnly = FALSE (hardware GPU) */
        return STATUS_SUCCESS;
    }

    case DXGKQAITYPE_NODEPERFDATA: {
        /* Exact match to Qualcomm qcdxkm8480.sys (0x14073912c): >= 0x1C bytes, zeroed */
        if (outSz < 0x1Cu) return STATUS_BUFFER_TOO_SMALL;
        GpuMemZero(out, outSz);
        *(uint64_t *)(out + 0x00u) = 1100000000ULL; /* Frequency (1.1 GHz Adreno 830) */
        *(uint64_t *)(out + 0x08u) = 1100000000ULL; /* MaxFrequency */
        *(uint64_t *)(out + 0x10u) = 1100000000ULL; /* MaxFrequencyOC */
        return STATUS_SUCCESS;
    }

    case DXGKQAITYPE_GPUVERSION: {
        /* DXGK_GPUVERSION: +0x00 WCHAR BiosVersion[32], +0x40 WCHAR GpuArchitecture[32] */
        if (outSz < 0x80u) return STATUS_BUFFER_TOO_SMALL;
        GpuMemZero(out, outSz);
        static const WCHAR kBios[] = L"Adreno 830v2 (0x44050001)";
        static const WCHAR kArch[] = L"Qualcomm Adreno 8xx";
        GpuMemCopy(out + 0x00u, kBios, sizeof(kBios));
        GpuMemCopy(out + 0x40u, kArch, sizeof(kArch));
        return STATUS_SUCCESS;
    }

    case DXGKQAITYPE_WDDMDEVICECAPS: {
        if (outSz < 4u) return STATUS_BUFFER_TOO_SMALL;
        *(uint32_t *)(out + 0x00u) = DXGKDDI_WDDMv2_9; /* WDDM 2.9 (0x2900, VRR/DRR) */
        return STATUS_SUCCESS;
    }

    case DXGKQAITYPE_DEVICE_TYPE_CAPS: {
        if (outSz < 4u) return STATUS_BUFFER_TOO_SMALL;
        *(uint32_t *)(out + 0x00u) = 0x00000001u; /* Integrated / Discrete 3D GPU */
        return STATUS_SUCCESS;
    }

    default:
        GpuWriteDebugDword(L"QaiUnsupType", args->Type);
        return STATUS_NOT_SUPPORTED;
    }
}

/* =========================================================================
 * WDDM 2.0 Device, Allocation, Context, Command Submission & Escape
 * ========================================================================= */
static uint32_t D3dFmtToDxgi(uint32_t d3dFmt)
{
    switch (d3dFmt) {
    case 21u: return 87u;  /* D3DDDIFMT_A8R8G8B8 -> DXGI_FORMAT_B8G8R8A8_UNORM */
    case 22u: return 88u;  /* D3DDDIFMT_X8R8G8B8 -> DXGI_FORMAT_B8G8R8X8_UNORM */
    case 23u: return 85u;  /* D3DDDIFMT_R5G6B5   -> DXGI_FORMAT_B5G6R5_UNORM */
    case 24u: return 86u;  /* D3DDDIFMT_X1R5G5B5 -> DXGI_FORMAT_B5G5R5A1_UNORM */
    case 31u: return 24u;  /* D3DDDIFMT_A2B10G10R10 -> DXGI_FORMAT_R10G10B10A2_UNORM */
    case 32u: return 28u;  /* D3DDDIFMT_A8B8G8R8 -> DXGI_FORMAT_R8G8B8A8_UNORM */
    case 36u: return 11u;  /* D3DDDIFMT_A16B16G16R16 -> DXGI_FORMAT_R16G16B16A16_UNORM */
    case 113u: return 10u; /* D3DDDIFMT_A16B16G16R16F -> DXGI_FORMAT_R16G16B16A16_FLOAT */
    default:  return 87u;  /* DXGI_FORMAT_B8G8R8A8_UNORM */
    }
}

static uint32_t DxgiFmtToD3d(uint32_t dxgiFmt)
{
    switch (dxgiFmt) {
    case 87u: return 21u;  /* BGRA8 -> A8R8G8B8 */
    case 88u: return 22u;  /* BGRX8 -> X8R8G8B8 */
    case 28u: return 32u;  /* RGBA8 -> A8B8G8R8 */
    case 24u: return 31u;  /* R10G10B10A2 -> A2B10G10R10 */
    case 85u: return 23u;  /* B5G6R5 -> R5G6B5 */
    case 86u: return 24u;  /* B5G5R5A1 -> X1R5G5B5 */
    case 10u: return 113u; /* R16G16B16A16F */
    default:  return 21u;
    }
}

static NTSTATUS DdiCreateDevice(PVOID MiniportDeviceContext, PVOID pCreateDevice)
{
    if (!MiniportDeviceContext || !pCreateDevice) return STATUS_INVALID_PARAMETER;
    PHAOTIAN_GPU_DEVICE dev = (PHAOTIAN_GPU_DEVICE)ExAllocatePool2(
        POOL_FLAG_NON_PAGED, sizeof(*dev), HTN_GPU_TAG);
    if (!dev) return STATUS_NO_MEMORY;
    GpuMemZero(dev, sizeof(*dev));

    /* DXGKARG_CREATEDEVICE (verified against X2 Elite qcdxkm8480 0x14071ea54):
     * +0x00 HANDLE hDevice (in/out), +0x18 HANDLE hKmdProcess (in) */
    uint8_t *arg = (uint8_t *)pCreateDevice;
    dev->Adapter      = (PHAOTIAN_GPU_ADAPTER)MiniportDeviceContext;
    dev->hDxgkDevice  = *(HANDLE *)(arg + 0x00u);
    dev->hKmdProcess  = *(HANDLE *)(arg + 0x18u);
    dev->OwnerProcess = IoGetCurrentProcess();
    if (dev->OwnerProcess) {
        ObfReferenceObject(dev->OwnerProcess);
    }
    *(HANDLE *)(arg + 0x00u) = (HANDLE)dev;
    static ULONG s_DevCnt = 0u;
    s_DevCnt++;
    if (s_DevCnt == 1u || s_DevCnt == 5u) {
        GpuWriteDebugDword(L"CreateDevCalled", s_DevCnt);
    }
    return STATUS_SUCCESS;
}

static NTSTATUS DdiDestroyDevice(PVOID hDevice)
{
    PHAOTIAN_GPU_DEVICE dev = (PHAOTIAN_GPU_DEVICE)hDevice;
    if (dev) {
        if (dev->OwnerProcess) {
            ObfDereferenceObject(dev->OwnerProcess);
            dev->OwnerProcess = NULL;
        }
        ExFreePoolWithTag(dev, HTN_GPU_TAG);
    }
    return STATUS_SUCCESS;
}

static NTSTATUS DdiCreateAllocation(PVOID MiniportDeviceContext, PVOID pCreateAllocation)
{
    PHAOTIAN_GPU_ADAPTER ad = (PHAOTIAN_GPU_ADAPTER)MiniportDeviceContext;
    if (!ad || !pCreateAllocation) return STATUS_INVALID_PARAMETER;
    /* DXGK_ALLOCATIONINFO (0x58 bytes) + 0x40-byte HAOTIAN_ALLOC_PRIV (aligned to qcdxkm8480.sys) */
    uint8_t *arg   = (uint8_t *)pCreateAllocation;
    uint32_t num   = *(uint32_t *)(arg + 0x0Cu);
    uint8_t *infos = *(uint8_t **)(arg + 0x10u);
    if (!infos) return STATUS_SUCCESS;

    for (uint32_t i = 0; i < num; i++) {
        uint8_t *ai = infos + (SIZE_T)i * 0x58u;
        const void *pPriv = *(const void **)(ai + 0x00u);
        uint32_t privSz   = *(uint32_t *)(ai + 0x08u);

        PHAOTIAN_GPU_ALLOC alloc = (PHAOTIAN_GPU_ALLOC)ExAllocatePool2(
            POOL_FLAG_NON_PAGED, sizeof(*alloc), HTN_GPU_TAG);
        if (!alloc) return STATUS_NO_MEMORY;
        GpuMemZero(alloc, sizeof(*alloc));

        alloc->Magic      = HTN_ALLOC_MAGIC;
        alloc->Width      = 64u;
        alloc->Height     = 64u;
        alloc->Format     = 21u; /* D3DDDIFMT_A8R8G8B8 */
        alloc->DxgiFormat = 87u; /* DXGI_FORMAT_B8G8R8A8_UNORM */
        alloc->Pitch      = 256u;
        alloc->Size       = 4096u;

        if (pPriv && privSz >= sizeof(HAOTIAN_ALLOC_PRIV) &&
            ((const HAOTIAN_ALLOC_PRIV *)pPriv)->Magic == HAOTIAN_ALLOC_PRIV_MAGIC) {
            const HAOTIAN_ALLOC_PRIV *hp = (const HAOTIAN_ALLOC_PRIV *)pPriv;
            alloc->Width      = hp->Width ? hp->Width : 1u;
            alloc->Height     = hp->Height ? hp->Height : 1u;
            alloc->DxgiFormat = hp->DxgiFormat ? hp->DxgiFormat : 87u;
            alloc->Format     = DxgiFmtToD3d(alloc->DxgiFormat);
            alloc->Pitch      = hp->Pitch ? hp->Pitch : (alloc->Width * 4u);
            alloc->Size       = hp->Size  ? hp->Size  : (alloc->Pitch * alloc->Height);
            alloc->AllocFlags = hp->Flags;
            alloc->IsPrimary  = (hp->Flags & HAOTIAN_ALLOC_FLAG_PRIMARY) ? TRUE : FALSE;
            if (hp->Flags & HAOTIAN_ALLOC_FLAG_PRIMARY)      alloc->StdType = 1u;
            else if (hp->Flags & HAOTIAN_ALLOC_FLAG_SHADOW)  alloc->StdType = 2u;
            else if (hp->Flags & HAOTIAN_ALLOC_FLAG_STAGING) alloc->StdType = 3u;
            else if (hp->Flags & HAOTIAN_ALLOC_FLAG_GDI)     alloc->StdType = 4u;
            static ULONG s_HtnAllocCnt = 0u;
            s_HtnAllocCnt++;
            if (s_HtnAllocCnt == 1u || s_HtnAllocCnt == 10u || s_HtnAllocCnt == 50u) {
                GpuWriteDebugDword(L"HtnAllocCount", s_HtnAllocCnt);
            }
        }

        if (alloc->Size < 4096u) alloc->Size = 4096u;
        ULONG alignedSz = (alloc->Size + 4095u) & ~4095u;
        alloc->Size = alignedSz;

        *(uint32_t *)(ai + 0x0Cu) = 4096u;                /* Alignment */
        *(uint64_t *)(ai + 0x10u) = (uint64_t)alignedSz;  /* Size */
        *(uint64_t *)(ai + 0x18u) = 0ULL;                 /* PitchAlignedSize */
        *(uint32_t *)(ai + 0x20u) = 0u;                   /* HintedBank */
        /* Segment 1 (UMA System Memory Aperture) backs ALL allocations, including DWM/DXGI Primary swapchains!
         * Note: Segment 2 (36 MiB GOP VRAM) can only hold 1.95x 1440x3200x4 (18.432 MB) frames.
         * Pinning Win32k SharedPrimary + 2-3 DWM FlipEx primaries in Segment 2 exhausts Segment 2 and
         * causes VidMm MakeResidentCb/Lock2Cb to deadlock during boot!
         * Only Win32k's single SHAREDPRIMARYSURFACE (StdType==1, allocated by DdiGetStandardAllocationDriverData)
         * prefers Segment 2 with Segment 1 fallback; all UMD Primary swapchains live in 2 GiB UMA Segment 1
         * (just like real Qualcomm Adreno UMA drivers) and DdiPresent / DdiSetVidPnSourceAddress blits them to GOP! */
        if (alloc->IsPrimary && alloc->StdType == 1u && !(alloc->AllocFlags & HAOTIAN_ALLOC_FLAG_CACHED)) {
            /* Win32k GDI Shared Primary Surface: prefer Segment 2 (GOP VRAM), allow Segment 1 UMA fallback */
            *(uint32_t *)(ai + 0x24u) = 2u;               /* PreferredSegment = Segment 2 */
            *(uint32_t *)(ai + 0x28u) = 0x03u;            /* SupportedReadSegmentSet = Seg 1 | Seg 2 */
            *(uint32_t *)(ai + 0x2Cu) = 0x03u;            /* SupportedWriteSegmentSet = Seg 1 | Seg 2 */
            *(uint32_t *)(ai + 0x30u) = 0x01u;            /* EvictionSegmentSet = Seg 1 */
            *(uint32_t *)(ai + 0x40u) = 0x00000001u;      /* Flags: CpuVisible = 1 */
            *(uint32_t *)(ai + 0x50u) = 0xA0000000u;      /* High AllocationPriority */
            GpuWriteDebugDword(L"PrimaryAllocSize", alignedSz);
        } else if (alloc->IsPrimary) {
            /* UMD D3D11/D3D12 SwapChain Primary: place in 2 GiB UMA Segment 1 so 3+ swapchain backbuffers
             * never exhaust 36 MiB GOP VRAM or deadlock VidMm MakeResidentCb/Lock2Cb.
             * CRITICAL (verified in dxgmms2.sys @ 0x140087be8..0x140088018):
             *   "PermanentSysMem, Cached, ExistingSysMem, ExistingKernelSysMem and ManagedPrimary flags
             *    can't be specified with Primary."
             * Setting Cached (0x04) on a Primary allocation causes VidMm to reject CreateAllocation with
             * STATUS_INVALID_PARAMETER (0xC000000D), leaving hAllocation=0 and failing Present with E_INVALIDARG!
             * Therefore Primary allocations MUST use Flags = 0x00000001u (CpuVisible only, Cached=0). */
            *(uint32_t *)(ai + 0x24u) = 1u;               /* PreferredSegment = Segment 1 (UMA) */
            *(uint32_t *)(ai + 0x28u) = 0x01u;            /* SupportedReadSegmentSet = Seg 1 */
            *(uint32_t *)(ai + 0x2Cu) = 0x01u;            /* SupportedWriteSegmentSet = Seg 1 */
            *(uint32_t *)(ai + 0x30u) = 0u;               /* EvictionSegmentSet */
            *(uint32_t *)(ai + 0x40u) = 0x00000001u;      /* CpuVisible ONLY (NEVER set Cached 0x04 with Primary!) */
            *(uint32_t *)(ai + 0x50u) = 0xA0000000u;      /* High AllocationPriority */
            GpuWriteDebugDword(L"UmdPrimaryAllocSize", alignedSz);
        } else {
            /* All other D3D11/D3D12 Resources/Heaps/Shadow/Staging/GDI live in Segment 1 (UMA System Memory Aperture) */
            *(uint32_t *)(ai + 0x24u) = 1u;               /* PreferredSegment = Segment 1 */
            *(uint32_t *)(ai + 0x28u) = 0x01u;            /* SupportedReadSegmentSet = Seg 1 */
            *(uint32_t *)(ai + 0x2Cu) = 0x01u;            /* SupportedWriteSegmentSet = Seg 1 */
            *(uint32_t *)(ai + 0x30u) = 0u;               /* EvictionSegmentSet */
            *(uint32_t *)(ai + 0x40u) = 0x00000005u;      /* CpuVisible | Cached */
            *(uint32_t *)(ai + 0x50u) = 0x78000000u;      /* Normal AllocationPriority */
        }
        *(HANDLE *)(ai + 0x38u) = (HANDLE)alloc;          /* hAllocation */
    }
    static ULONG s_AllocCalls = 0u;
    s_AllocCalls++;
    if (s_AllocCalls == 1u || s_AllocCalls == 2u || s_AllocCalls == 10u || s_AllocCalls == 50u) {
        GpuWriteDebugDword(L"CreateAllocCalled", s_AllocCalls);
    }
    return STATUS_SUCCESS;
}

static NTSTATUS DdiDestroyAllocation(PVOID MiniportDeviceContext, PVOID pDestroyAllocation)
{
    (void)MiniportDeviceContext;
    if (!pDestroyAllocation) return STATUS_SUCCESS;
    uint8_t *arg = (uint8_t *)pDestroyAllocation;
    uint32_t num = *(uint32_t *)(arg + 0x00u);
    HANDLE *list = *(HANDLE **)(arg + 0x08u);
    if (list) {
        for (uint32_t i = 0; i < num; i++) {
            PHAOTIAN_GPU_ALLOC alloc = (PHAOTIAN_GPU_ALLOC)list[i];
            if (alloc) {
                if (alloc->Magic == HTN_ALLOC_MAGIC) {
                    if (alloc->CachedVa && alloc->CachedMdl) {
                        MmUnmapLockedPages(alloc->CachedVa, alloc->CachedMdl);
                        alloc->CachedVa = NULL;
                    }
                    if (alloc->CachedMdl) {
                        IoFreeMdl(alloc->CachedMdl);
                        alloc->CachedMdl = NULL;
                    }
                    if (alloc->Pfns) {
                        ExFreePoolWithTag(alloc->Pfns, HTN_GPU_TAG);
                        alloc->Pfns = NULL;
                    }
                    alloc->Magic = 0u;
                }
                ExFreePoolWithTag(alloc, HTN_GPU_TAG);
            }
        }
    }
    return STATUS_SUCCESS;
}

static NTSTATUS DdiDescribeAllocation(PVOID MiniportDeviceContext, PVOID pDescribe)
{
    (void)MiniportDeviceContext;
    if (!pDescribe) return STATUS_INVALID_PARAMETER;
    uint8_t *arg = (uint8_t *)pDescribe;
    PHAOTIAN_GPU_ALLOC alloc = *(PHAOTIAN_GPU_ALLOC *)(arg + 0x00u);
    *(uint32_t *)(arg + 0x08u) = (alloc && alloc->Width)  ? alloc->Width  : 64u;
    *(uint32_t *)(arg + 0x0Cu) = (alloc && alloc->Height) ? alloc->Height : 64u;
    *(uint32_t *)(arg + 0x10u) = (alloc && alloc->Format) ? alloc->Format : 21u;
    return STATUS_SUCCESS;
}

static NTSTATUS DdiGetStandardAllocationDriverData(PVOID MiniportDeviceContext, PVOID pArgs)
{
    PHAOTIAN_GPU_ADAPTER ad = (PHAOTIAN_GPU_ADAPTER)MiniportDeviceContext;
    if (!ad || !pArgs) return STATUS_INVALID_PARAMETER;

    /* Clean 64-byte HAOTIAN_ALLOC_PRIV shared with haotiand3d12.dll (aligned to qcdxkm8480.sys) */
    uint8_t *arg     = (uint8_t *)pArgs;
    uint32_t stdType = *(uint32_t *)(arg + 0x00u);
    uint8_t *pDesc   = *(uint8_t **)(arg + 0x08u);
    void    *pAllocP = *(void    **)(arg + 0x10u);

    static uint32_t s_StdMask = 0u;
    uint32_t sbit = (stdType < 32u) ? (1u << stdType) : 0x80000000u;
    if ((s_StdMask & sbit) == 0u) {
        s_StdMask |= sbit;
        GpuWriteDebugDword(L"StdAllocTypesMask", s_StdMask);
    }

    if (!pAllocP) {
        *(uint32_t *)(arg + 0x18u) = (uint32_t)sizeof(HAOTIAN_ALLOC_PRIV); /* 0x40 */
        *(uint32_t *)(arg + 0x28u) = 0u;
        return STATUS_SUCCESS;
    }

    HAOTIAN_ALLOC_PRIV hp;
    GpuMemZero(&hp, sizeof(hp));
    hp.Magic        = HAOTIAN_ALLOC_PRIV_MAGIC;
    hp.ResourceType = 3u;  /* Texture2D / Surface */
    hp.Width        = ad->FbWidth  ? ad->FbWidth  : HAOTIAN_GOP_WIDTH;
    hp.Height       = ad->FbHeight ? ad->FbHeight : HAOTIAN_GOP_HEIGHT;
    hp.Depth        = 1u;
    hp.DxgiFormat   = D3dFmtToDxgi(ad->FbFormat ? ad->FbFormat : 22u);
    hp.MipLevels    = 1u;
    hp.ArraySize    = 1u;
    hp.SampleCount  = 1u;

    if (pDesc) {
        if (stdType == 1u) { /* D3DKMDT_STANDARDALLOCATION_SHAREDPRIMARYSURFACE */
            hp.Width         = *(uint32_t *)(pDesc + 0x00u);
            hp.Height        = *(uint32_t *)(pDesc + 0x04u);
            hp.DxgiFormat    = D3dFmtToDxgi(*(uint32_t *)(pDesc + 0x08u));
            hp.RefreshNum    = *(uint32_t *)(pDesc + 0x0Cu);
            hp.RefreshDen    = *(uint32_t *)(pDesc + 0x10u);
            hp.VidPnSourceId = *(uint32_t *)(pDesc + 0x14u);
            hp.Flags         = HAOTIAN_ALLOC_FLAG_PRIMARY | HAOTIAN_ALLOC_FLAG_CPUVISIBLE;
            hp.Pitch         = (hp.Width == ad->FbWidth && ad->FbStride >= hp.Width * 4u)
                                   ? ad->FbStride : ((hp.Width * 4u + 3u) & ~3u);
        } else if (stdType == 2u) { /* SHADOWSURFACE */
            hp.Width      = *(uint32_t *)(pDesc + 0x00u);
            hp.Height     = *(uint32_t *)(pDesc + 0x04u);
            hp.DxgiFormat = D3dFmtToDxgi(*(uint32_t *)(pDesc + 0x08u));
            hp.Flags      = HAOTIAN_ALLOC_FLAG_SHADOW | HAOTIAN_ALLOC_FLAG_CPUVISIBLE | HAOTIAN_ALLOC_FLAG_CACHED;
            hp.Pitch      = (hp.Width * 4u + 3u) & ~3u;
            *(uint32_t *)(pDesc + 0x0Cu) = hp.Pitch; /* out Pitch */
        } else if (stdType == 3u) { /* STAGINGSURFACE */
            hp.Width      = *(uint32_t *)(pDesc + 0x00u);
            hp.Height     = *(uint32_t *)(pDesc + 0x04u);
            hp.DxgiFormat = 88u; /* DXGI_FORMAT_B8G8R8X8_UNORM */
            hp.Flags      = HAOTIAN_ALLOC_FLAG_STAGING | HAOTIAN_ALLOC_FLAG_CPUVISIBLE | HAOTIAN_ALLOC_FLAG_CACHED;
            hp.Pitch      = (hp.Width * 4u + 3u) & ~3u;
            *(uint32_t *)(pDesc + 0x08u) = hp.Pitch; /* out Pitch */
        } else if (stdType == 4u) { /* GDISURFACE */
            hp.Width      = *(uint32_t *)(pDesc + 0x00u);
            hp.Height     = *(uint32_t *)(pDesc + 0x04u);
            uint32_t d3df = *(uint32_t *)(pDesc + 0x08u);
            uint32_t gdiT = *(uint32_t *)(pDesc + 0x0Cu);
            hp.DxgiFormat = d3df ? D3dFmtToDxgi(d3df) : 88u;
            hp.Flags      = HAOTIAN_ALLOC_FLAG_GDI | HAOTIAN_ALLOC_FLAG_CPUVISIBLE | HAOTIAN_ALLOC_FLAG_CACHED;
            if ((gdiT == 7u || gdiT == 8u) && d3df == 0u) {
                hp.ResourceType = 1u; /* Linear buffer */
                hp.Pitch = hp.Width;
            } else {
                hp.Pitch = (hp.Width * 4u + 3u) & ~3u;
            }
            *(uint32_t *)(pDesc + 0x14u) = hp.Pitch; /* out Pitch */
        }
    }
    if (hp.Pitch == 0u) hp.Pitch = (hp.Width * 4u + 3u) & ~3u;
    uint64_t rawBytes = (uint64_t)hp.Pitch * (uint64_t)hp.Height;
    if (rawBytes < 4096ULL) rawBytes = 4096ULL;
    hp.Size = (uint32_t)((rawBytes > 0xFFFFFFFFULL) ? 0xFFFFFFFFu : rawBytes);

    if (*(uint32_t *)(arg + 0x18u) >= sizeof(hp)) {
        GpuMemCopy(pAllocP, &hp, sizeof(hp));
    }
    return STATUS_SUCCESS;
}

static inline BOOLEAN IsValidKernelPtr(const void *p)
{
    return ((ULONG_PTR)p >= 0xFFFF800000000000ULL) ? TRUE : FALSE;
}

static NTSTATUS DdiOpenAllocation(PVOID hDevice, PVOID pOpen)
{
    PHAOTIAN_GPU_DEVICE dev = (PHAOTIAN_GPU_DEVICE)hDevice;
    PHAOTIAN_GPU_ADAPTER ad = (dev && IsValidKernelPtr(dev)) ? dev->Adapter : NULL;
    if (!pOpen) return STATUS_INVALID_PARAMETER;

    /* Binary-verified against BasicRender.sys (0x140002e70..0x140002fa0):
     * DXGK_OPENALLOCATIONINFO (+0x00) is a 32-bit D3DKMT_HANDLE, NOT a KMD pointer!
     * Resolve it to our PHAOTIAN_GPU_ALLOC via DxgkCbAcquireHandleData (+0x120) /
     * DxgkCbReleaseHandleData (+0x128) and store the resolved KMD pointer at +0x18. */
    PFN_DXGKCB_ACQUIRE_HANDLE_DATA pfnAcq = (ad && IsValidKernelPtr(ad))
        ? (PFN_DXGKCB_ACQUIRE_HANDLE_DATA)ad->DxgkInterface.DxgkCbAcquireHandleData : NULL;
    PFN_DXGKCB_RELEASE_HANDLE_DATA pfnRel = (ad && IsValidKernelPtr(ad))
        ? (PFN_DXGKCB_RELEASE_HANDLE_DATA)ad->DxgkInterface.DxgkCbReleaseHandleData : NULL;

    uint8_t *arg   = (uint8_t *)pOpen;
    uint32_t num   = *(uint32_t *)(arg + 0x00u);
    uint8_t *infos = *(uint8_t **)(arg + 0x08u);
    if (infos && IsValidKernelPtr(infos)) {
        for (uint32_t i = 0; i < num; i++) {
            uint8_t *oi = infos + (SIZE_T)i * 0x20u;
            uint32_t kmtHandle = *(uint32_t *)(oi + 0x00u);
            HANDLE resolved = NULL;
            if (pfnAcq && pfnRel && kmtHandle != 0u) {
                DXGKARGCB_GETHANDLEDATA getHd;
                DXGKCB_RELEASEHANDLEDATA relHd;
                GpuMemZero(&getHd, sizeof(getHd));
                GpuMemZero(&relHd, sizeof(relHd));
                getHd.hObject = kmtHandle;
                getHd.Type    = 1u; /* DXGK_HANDLE_ALLOCATION */
                relHd.Type    = 1u;
                resolved = (HANDLE)pfnAcq(&getHd, &relHd);
                if (resolved) {
                    pfnRel(relHd);
                    static ULONG s_ResolvedCnt = 0u;
                    if (s_ResolvedCnt < 2u && IsValidKernelPtr(resolved) &&
                        ((PHAOTIAN_GPU_ALLOC)resolved)->Magic == HTN_ALLOC_MAGIC) {
                        s_ResolvedCnt++;
                        GpuWriteDebugDword(L"OpenAllocResolved", s_ResolvedCnt);
                    }
                }
            }
            *(HANDLE *)(oi + 0x18u) = resolved;
        }
    }
    return STATUS_SUCCESS;
}

static NTSTATUS DdiCloseAllocation(PVOID hDevice, PVOID pClose)
{
    (void)hDevice; (void)pClose;
    return STATUS_SUCCESS;
}

static NTSTATUS DdiCreateContext(PVOID hDevice, PVOID pCreateContext)
{
    if (!hDevice || !pCreateContext) return STATUS_INVALID_PARAMETER;
    PHAOTIAN_GPU_CONTEXT ctx = (PHAOTIAN_GPU_CONTEXT)ExAllocatePool2(
        POOL_FLAG_NON_PAGED, sizeof(*ctx), HTN_GPU_TAG);
    if (!ctx) return STATUS_NO_MEMORY;

    /* Verified against Snapdragon X2 Elite qcdxkm8480.sys (0x1407094c0..0x140709d04):
     * DXGKARG_CREATECONTEXT: +0x00 hContext, +0x08 NodeOrdinal, +0x0C EngineAffinity,
     * +0x10 Flags (bit2=VirtualAddressing), +0x18 pPrivateDriverData, +0x20 PrivateDriverDataSize,
     * +0x24 ContextInfo { DmaBufferSize, DmaBufferSegmentSet, DmaBufferPrivateDataSize,
     *   AllocationListSize, PatchLocationListSize, Reserved, Caps } */
    uint8_t *arg = (uint8_t *)pCreateContext;
    ctx->Device         = (PHAOTIAN_GPU_DEVICE)hDevice;
    ctx->hDxgkContext   = *(HANDLE *)(arg + 0x00u);
    ctx->NodeOrdinal    = *(uint32_t *)(arg + 0x08u);
    ctx->EngineAffinity = *(uint32_t *)(arg + 0x0Cu);
    uint32_t ctxFlags   = *(uint32_t *)(arg + 0x10u);

    *(HANDLE *)(arg + 0x00u)   = (HANDLE)ctx; /* out hContext */
    *(uint32_t *)(arg + 0x24u) = 0x10000u;    /* ContextInfo.DmaBufferSize (64 KiB, page-aligned) */
    *(uint32_t *)(arg + 0x28u) = 1u;          /* ContextInfo.DmaBufferSegmentSet (bit 0 = seg 1) */
    *(uint32_t *)(arg + 0x2Cu) = 0x130u;      /* ContextInfo.DmaBufferPrivateDataSize */
    *(uint32_t *)(arg + 0x30u) = 0x100u;      /* ContextInfo.AllocationListSize (qcdxkm8480 0x140709c90) */
    *(uint32_t *)(arg + 0x34u) = 0x100u;      /* ContextInfo.PatchLocationListSize */
    *(uint32_t *)(arg + 0x3Cu) = 2u;          /* ContextInfo.Caps = DriverManagesResidency (exact qcdxkm8480 0x140709d00) */

    static ULONG s_CtxCnt = 0u;
    static ULONG s_CtxNodeMask = 0u;
    s_CtxCnt++;
    if (ctx->NodeOrdinal < 32u) s_CtxNodeMask |= (1u << ctx->NodeOrdinal);
    if (s_CtxCnt <= 4u || s_CtxCnt == 8u) {
        GpuWriteDebugDword(L"CreateCtxCalled",   s_CtxCnt);
        GpuWriteDebugDword(L"CreateCtxNodeMask", s_CtxNodeMask);
        GpuWriteDebugDword(L"CreateCtxLastFlags", ctxFlags);
    }
    return STATUS_SUCCESS;
}

static NTSTATUS DdiDestroyContext(PVOID hContext)
{
    if (hContext) ExFreePoolWithTag(hContext, HTN_GPU_TAG);
    return STATUS_SUCCESS;
}

static NTSTATUS DdiBuildPagingBuffer(PVOID MiniportDeviceContext, PVOID pBuildPagingBuffer)
{
    (void)MiniportDeviceContext;
    if (pBuildPagingBuffer) {
        /* DXGKARG_BUILDPAGINGBUFFER (binary-verified against qcdxkm8480 0x1407110f0 / 0x1407122bc):
         * +0x1C Operation
         * op==5 MAP_APERTURE_SEGMENT:   +0x30 hAllocation, +0x48 pMdl, +0x50 MdlOffset
         * op==6 UNMAP_APERTURE_SEGMENT: +0x30 hAllocation
         * op==11 UPDATE_PAGE_TABLE:     +0x28 PageTableLevel, +0x30 hAllocation, +0x48 pPageTableEntries (16B DXGK_PTE),
         *                               +0x54 NumPageTableEntries, +0x5C Flags (bit0=Repeat, bit3=Page64KB),
         *                               +0x68 AllocationOffsetInBytes */
        uint8_t *arg = (uint8_t *)pBuildPagingBuffer;
        uint32_t op  = *(uint32_t *)(arg + 0x1Cu);
        static uint32_t s_OpMask = 0u;
        uint32_t bit = (op < 32u) ? (1u << op) : 0x80000000u;
        if ((s_OpMask & bit) == 0u) {
            s_OpMask |= bit;
            GpuWriteDebugDword(L"PagingOpMask", s_OpMask);
        }
        if (op == 5u) { /* DXGK_OPERATION_MAP_APERTURE_SEGMENT */
            PHAOTIAN_GPU_ALLOC alloc = *(PHAOTIAN_GPU_ALLOC *)(arg + 0x30u);
            if (IsValidKernelPtr(alloc) && alloc->Magic == HTN_ALLOC_MAGIC) {
                alloc->MappedMdl      = *(PMDL *)(arg + 0x48u);
                alloc->MdlOffsetPages = *(uint32_t *)(arg + 0x50u);
            }
        } else if (op == 6u) { /* DXGK_OPERATION_UNMAP_APERTURE_SEGMENT */
            PHAOTIAN_GPU_ALLOC alloc = *(PHAOTIAN_GPU_ALLOC *)(arg + 0x30u);
            if (IsValidKernelPtr(alloc) && alloc->Magic == HTN_ALLOC_MAGIC) {
                alloc->MappedMdl      = NULL;
                alloc->MdlOffsetPages = 0u;
            }
        } else if (op == 11u) { /* DXGK_OPERATION_UPDATE_PAGE_TABLE */
            uint32_t ptLevel = *(uint32_t *)(arg + 0x28u);
            PHAOTIAN_GPU_ALLOC alloc = *(PHAOTIAN_GPU_ALLOC *)(arg + 0x30u);
            const uint64_t *ptes = *(const uint64_t **)(arg + 0x48u);
            uint32_t numEnts = *(uint32_t *)(arg + 0x54u);
            uint32_t ptFlags = *(uint32_t *)(arg + 0x5Cu);
            uint64_t allocOff = *(uint64_t *)(arg + 0x68u);
            if (ptLevel == 0u && IsValidKernelPtr(alloc) && alloc->Magic == HTN_ALLOC_MAGIC &&
                IsValidKernelPtr(ptes) && numEnts > 0u) {
                ULONG totalPages = (alloc->Size + 4095u) >> 12;
                if (totalPages > 0u && totalPages <= HTN_MAX_ALLOC_PAGES) {
                    if (!alloc->Pfns) {
                        alloc->Pfns = (ULONG_PTR *)ExAllocatePool2(
                            POOL_FLAG_NON_PAGED, (SIZE_T)totalPages * sizeof(ULONG_PTR), HTN_GPU_TAG);
                        if (alloc->Pfns) {
                            GpuMemZero(alloc->Pfns, (SIZE_T)totalPages * sizeof(ULONG_PTR));
                            alloc->NumPages = totalPages;
                        }
                    }
                    if (alloc->Pfns) {
                        ULONG basePage = (ULONG)(allocOff >> 12);
                        BOOLEAN repeat = (ptFlags & 0x01u) ? TRUE : FALSE;
                        ULONG step = (ptFlags & 0x08u) ? 16u : 1u; /* Page64KB vs 4KB */
                        for (uint32_t i = 0; i < numEnts; i++) {
                            const uint64_t *pe = repeat ? ptes : (ptes + (SIZE_T)i * 2u);
                            uint64_t pteFl  = pe[0];
                            uint64_t ptePfn = pe[1];
                            BOOLEAN valid = ((pteFl & 0x01ULL) != 0ULL) && ((pteFl & 0x02ULL) == 0ULL);
                            for (ULONG k = 0; k < step; k++) {
                                ULONG pg = basePage + i * step + k;
                                if (pg < alloc->NumPages) {
                                    ULONG_PTR oldVal = alloc->Pfns[pg];
                                    ULONG_PTR newVal = (valid && ptePfn != 0ULL) ? (ULONG_PTR)(ptePfn + k) : 0u;
                                    alloc->Pfns[pg] = newVal;
                                    if (!oldVal && newVal) alloc->ValidPages++;
                                    else if (oldVal && !newVal && alloc->ValidPages > 0u) alloc->ValidPages--;
                                    if (oldVal != newVal) alloc->PfnGen++;
                                }
                            }
                        }
                        static ULONG s_PtHits = 0u;
                        if (alloc->ValidPages > 0u && s_PtHits < 4u) {
                            s_PtHits++;
                            GpuWriteDebugDword(L"UpdatePtAllocHits", s_PtHits);
                            GpuWriteDebugDword(L"UpdatePtValidPages", alloc->ValidPages);
                        }
                    }
                }
            }
        }
    }
    return STATUS_SUCCESS;
}

static NTSTATUS DdiPatch(PVOID MiniportDeviceContext, PVOID pPatch)
{
    (void)MiniportDeviceContext; (void)pPatch;
    return STATUS_SUCCESS;
}

static NTSTATUS DdiRender(PVOID hContext, PVOID pRender)
{
    /* Legacy DMA render path; D3D12 haotiand3d12.dll uses VirtualAddressing + DdiSubmitCommandVirtual */
    (void)hContext; (void)pRender;
    return STATUS_SUCCESS;
}

static NTSTATUS DdiRenderKm(PVOID hContext, PVOID pRender)
{
    (void)hContext; (void)pRender;
    static ULONG s_RenderKmCalls = 0u;
    s_RenderKmCalls++;
    if (s_RenderKmCalls == 1u || s_RenderKmCalls == 10u) {
        GpuWriteDebugDword(L"RenderKmCalled", s_RenderKmCalls);
    }
    return STATUS_SUCCESS;
}

static const UCHAR *AllocGetCachedSysVa(PHAOTIAN_GPU_ALLOC alloc)
{
    if (!alloc || alloc->Magic != HTN_ALLOC_MAGIC) return NULL;
    if (alloc->MappedMdl) {
        PMDL mdl = alloc->MappedMdl;
        PVOID sysVa = (mdl->MdlFlags & 0x05)
            ? mdl->MappedSystemVa
            : MmMapLockedPagesSpecifyCache(mdl, KernelMode, MmCached, NULL, FALSE, 16u);
        if (sysVa) {
            SIZE_T pageOff = (SIZE_T)alloc->MdlOffsetPages * 4096u;
            if (pageOff < (SIZE_T)mdl->ByteCount) {
                return (const UCHAR *)sysVa + pageOff;
            }
        }
    }
    if (!alloc->Pfns || alloc->NumPages == 0u || alloc->ValidPages == 0u) return NULL;

    /* Reuse cached kernel VA across frames; rebuild only when PfnGen changes */
    if (alloc->CachedVa && alloc->CachedMdl && alloc->CachedMdlGen == alloc->PfnGen) {
        return (const UCHAR *)alloc->CachedVa;
    }
    if (alloc->CachedVa && alloc->CachedMdl) {
        MmUnmapLockedPages(alloc->CachedVa, alloc->CachedMdl);
        alloc->CachedVa = NULL;
    }
    if (alloc->CachedMdl) {
        IoFreeMdl(alloc->CachedMdl);
        alloc->CachedMdl = NULL;
    }

    ULONG_PTR fallbackPfn = 0u;
    for (ULONG p = 0; p < alloc->NumPages; p++) {
        if (alloc->Pfns[p]) { fallbackPfn = alloc->Pfns[p]; break; }
    }
    if (!fallbackPfn) return NULL;

    PMDL mdl = IoAllocateMdl(NULL, alloc->NumPages * 4096u, FALSE, FALSE, NULL);
    if (!mdl) return NULL;
    mdl->MdlFlags = 0x0012; /* MDL_PAGES_LOCKED | MDL_PARTIAL */
    ULONG_PTR *pfnArr = (ULONG_PTR *)(mdl + 1);
    for (ULONG p = 0; p < alloc->NumPages; p++) {
        pfnArr[p] = alloc->Pfns[p] ? alloc->Pfns[p] : fallbackPfn;
    }
    ULONG mapCache = alloc->IsPrimary ? MmWriteCombined : MmCached;
    PVOID va = MmMapLockedPagesSpecifyCache(mdl, KernelMode, mapCache, NULL, FALSE, 16u);
    if (!va) {
        va = MmMapLockedPagesSpecifyCache(
            mdl, KernelMode, (mapCache == MmWriteCombined) ? MmCached : MmWriteCombined, NULL, FALSE, 16u);
    }
    if (!va) {
        IoFreeMdl(mdl);
        return NULL;
    }
    alloc->CachedMdl    = mdl;
    alloc->CachedVa     = va;
    alloc->CachedMdlGen = alloc->PfnGen;
    return (const UCHAR *)va;
}

static VOID PresentBlitRect(
    volatile uint8_t *dstBase, ULONG dstW, ULONG dstH, ULONG dstStride,
    const UCHAR *srcBase, ULONG srcW, ULONG srcH, ULONG srcStride,
    int32_t dstL, int32_t dstT, int32_t dstR, int32_t dstB,
    int32_t srcOriginX, int32_t srcOriginY, int32_t dstOriginX, int32_t dstOriginY)
{
    if (dstL < 0) dstL = 0;
    if (dstT < 0) dstT = 0;
    if (dstR > (int32_t)dstW) dstR = (int32_t)dstW;
    if (dstB > (int32_t)dstH) dstB = (int32_t)dstH;
    if (dstL >= dstR || dstT >= dstB) return;

    int32_t sx = srcOriginX + (dstL - dstOriginX);
    int32_t sy = srcOriginY + (dstT - dstOriginY);
    if (sx < 0) { dstL -= sx; sx = 0; }
    if (sy < 0) { dstT -= sy; sy = 0; }
    if (dstL >= dstR || dstT >= dstB) return;

    ULONG copyW = (ULONG)(dstR - dstL);
    ULONG copyH = (ULONG)(dstB - dstT);
    if ((ULONG)sx >= srcW || (ULONG)sy >= srcH) return;
    if ((ULONG)sx + copyW > srcW) copyW = srcW - (ULONG)sx;
    if ((ULONG)sy + copyH > srcH) copyH = srcH - (ULONG)sy;
    if (copyW == 0u || copyH == 0u) return;

    BOOLEAN sameSurf  = ((const volatile uint8_t *)srcBase == dstBase);
    BOOLEAN revRows   = sameSurf && (dstT > sy);
    BOOLEAN revCols   = sameSurf && (dstT == sy) && (dstL > sx);

    for (ULONG r = 0; r < copyH; r++) {
        ULONG row = revRows ? (copyH - 1u - r) : r;
        const uint32_t *sp = (const uint32_t *)(srcBase + (SIZE_T)((ULONG)sy + row) * srcStride + (SIZE_T)(ULONG)sx * 4u);
        volatile uint32_t *dp = (volatile uint32_t *)(dstBase + (SIZE_T)((ULONG)dstT + row) * dstStride + (SIZE_T)(ULONG)dstL * 4u);
        if (revCols) {
            for (ULONG i = copyW; i > 0u; i--) {
                dp[i - 1u] = sp[i - 1u];
            }
        } else {
            ULONG x = 0u;
            for (; x + 1u < copyW; x += 2u) {
                *(volatile uint64_t *)(dp + x) = *(const uint64_t *)(sp + x);
            }
            if (x < copyW) {
                dp[x] = sp[x];
            }
        }
    }
}

static NTSTATUS DdiPresent(PVOID hContext, PVOID pPresent)
{
    PHAOTIAN_GPU_CONTEXT ctx = (PHAOTIAN_GPU_CONTEXT)hContext;
    PHAOTIAN_GPU_ADAPTER ad  = (ctx && ctx->Device) ? ctx->Device->Adapter : NULL;
    if (!ad || !pPresent) return STATUS_SUCCESS;

    /* Fast-path: when UMD already scanned out via HAOTIAN_ESC_PRESENT_USERPTR and this is a
     * standard DWM Flip (flags bit 2), return immediately BEFORE waiting on the fence queue. */
    uint32_t fastFlags = *(uint32_t *)((uint8_t *)pPresent + 0x6Cu);
    if (ad->EscPresentActive && (fastFlags & 0x04u)) {
        return STATUS_SUCCESS;
    }

    /* Drain queued GPU fence completions before blitting to the 1440x3200 GOP framebuffer */
    GpuWaitFenceQueueDrained(ad, 150u);

    /* Exact DXGKARG_PRESENT offsets binary-verified against Win11 26H2 BasicRender.sys (0x140004930..0x140004be8):
     * +0x20 pAllocationInfo (stride 0x20 when pPatchLocationListOut==NULL) / pAllocationList (stride 0x18 otherwise):
     *       Entry [1] = Source, Entry [2] = Destination
     * +0x28 pPatchLocationListOut, +0x38 Color, +0x3C DstRect (16B), +0x4C SrcRect (16B),
     * +0x5C SubRectCnt, +0x60 pDstSubRects, +0x6C Flags (bit0=Blt, bit1=ColorFill, bit2=Flip) */
    uint8_t *arg        = (uint8_t *)pPresent;
    uint8_t *allocList  = *(uint8_t **)(arg + 0x20u);
    void    *patchOut   = *(void    **)(arg + 0x28u);
    uint32_t color      = *(uint32_t *)(arg + 0x38u);
    int32_t  dstL       = *(int32_t  *)(arg + 0x3Cu);
    int32_t  dstT       = *(int32_t  *)(arg + 0x40u);
    int32_t  dstR       = *(int32_t  *)(arg + 0x44u);
    int32_t  dstB       = *(int32_t  *)(arg + 0x48u);
    int32_t  srcL       = *(int32_t  *)(arg + 0x4Cu);
    int32_t  srcT       = *(int32_t  *)(arg + 0x50u);
    uint32_t subRectCnt = *(uint32_t *)(arg + 0x5Cu);
    const int32_t *subRects = *(const int32_t **)(arg + 0x60u);
    uint32_t flags      = *(uint32_t *)(arg + 0x6Cu);

    PHAOTIAN_GPU_ALLOC srcAlloc = NULL;
    PHAOTIAN_GPU_ALLOC dstAlloc = NULL;
    uint64_t srcPa = 0ULL, dstPa = 0ULL;
    uint16_t srcSeg = 0u, dstSeg = 0u;

    if (allocList) {
        if (!patchOut) {
            srcAlloc = *(PHAOTIAN_GPU_ALLOC *)(allocList + 0x20u);
            srcPa    = *(uint64_t *)(allocList + 0x30u);
            srcSeg   = *(uint16_t *)(allocList + 0x38u);
            dstAlloc = *(PHAOTIAN_GPU_ALLOC *)(allocList + 0x40u);
            dstPa    = *(uint64_t *)(allocList + 0x50u);
            dstSeg   = *(uint16_t *)(allocList + 0x58u);
        } else {
            srcAlloc = *(PHAOTIAN_GPU_ALLOC *)(allocList + 0x18u);
            srcSeg   = (uint16_t)(*(uint32_t *)(allocList + 0x20u) & 0x1Fu);
            srcPa    = *(uint64_t *)(allocList + 0x28u);
            dstAlloc = *(PHAOTIAN_GPU_ALLOC *)(allocList + 0x30u);
            dstSeg   = (uint16_t)(*(uint32_t *)(allocList + 0x38u) & 0x1Fu);
            dstPa    = *(uint64_t *)(allocList + 0x40u);
        }
    }

    if (!IsValidKernelPtr(srcAlloc) || srcAlloc->Magic != HTN_ALLOC_MAGIC) srcAlloc = NULL;
    if (!IsValidKernelPtr(dstAlloc) || dstAlloc->Magic != HTN_ALLOC_MAGIC) dstAlloc = NULL;
    if (!IsValidKernelPtr(subRects)) subRects = NULL;

    static ULONG s_PresCalls = 0u;
    s_PresCalls++;
    if (s_PresCalls == 1u || s_PresCalls == 2u || s_PresCalls == 10u ||
        s_PresCalls == 15u || s_PresCalls == 20u || s_PresCalls == 60u) {
        GpuWriteDebugDword(L"PresentCalled",   s_PresCalls);
        GpuWriteDebugDword(L"PresentFlags",    flags);
        GpuWriteDebugDword(L"PresentSubRects", subRectCnt);
        GpuWriteDebugDword(L"PresentSrcSeg",   (ULONG)srcSeg);
        GpuWriteDebugDword(L"PresentDstSeg",   (ULONG)dstSeg);
        GpuWriteDebugDword(L"PresentSrcStd",   srcAlloc ? srcAlloc->StdType : 0xFFu);
        GpuWriteDebugDword(L"PresentDstStd",   dstAlloc ? dstAlloc->StdType : 0xFFu);
        if (srcAlloc) {
            GpuWriteDebugDword(L"PresentSrcW",     srcAlloc->Width);
            GpuWriteDebugDword(L"PresentSrcH",     srcAlloc->Height);
            GpuWriteDebugDword(L"PresentSrcPages", srcAlloc->ValidPages);
        }
    }

    if (!ad->FbVa) return STATUS_SUCCESS;
    ULONG fbW = ad->FbWidth  ? ad->FbWidth  : HAOTIAN_GOP_WIDTH;
    ULONG fbH = ad->FbHeight ? ad->FbHeight : HAOTIAN_GOP_HEIGHT;
    ULONG fbS = ad->FbStride ? ad->FbStride : (fbW * 4u);
    uint64_t fbPa = ad->FbPhys.QuadPart ? (uint64_t)ad->FbPhys.QuadPart : HAOTIAN_GOP_FB_PHYS;

    /* Handle Flip */
    if (flags & 0x04u) {
        if (srcSeg == 2u) {
            uint64_t off = (srcPa >= fbPa) ? (srcPa - fbPa) : srcPa;
            if (off > 0u && off + (uint64_t)ad->FbSize <= (uint64_t)ad->FbMapSize) {
                ad->PendingFlipOffset = (ULONG)off;
                KeSetEvent(&ad->FlipEvent, 0, FALSE);
            }
        } else if (srcAlloc) {
            /* When UMD already scanned out cached shadow buffer via HAOTIAN_ESC_PRESENT_USERPTR,
             * skip copying the untouched Lock2 allocation so we never overwrite DWM output. */
            if (ad->EscPresentActive) return STATUS_SUCCESS;
            const UCHAR *srcBase = AllocGetCachedSysVa(srcAlloc);
            if (srcBase) {
                ULONG sW = srcAlloc->Width  ? srcAlloc->Width  : fbW;
                ULONG sH = srcAlloc->Height ? srcAlloc->Height : fbH;
                ULONG sS = srcAlloc->Pitch  ? srcAlloc->Pitch  : (sW * 4u);
                PresentBlitRect(ad->FbVa, fbW, fbH, fbS, srcBase, sW, sH, sS,
                                0, 0, (int32_t)fbW, (int32_t)fbH, 0, 0, 0, 0);
                ad->LastPresentQpc = KeQueryPerformanceCounter(NULL).QuadPart;
    ad->PresentsCount++;
            } else {
                static ULONG s_FlipNullVa = 0u;
                s_FlipNullVa++;
                if (s_FlipNullVa <= 4u) GpuWriteDebugDword(L"PresentFlipNullVa", s_FlipNullVa);
            }
        }
        return STATUS_SUCCESS;
    }

    /* Check destination is Primary */
    BOOLEAN dstIsPrimary = (dstSeg == 2u) || (dstAlloc && dstAlloc->IsPrimary);
    if (!dstIsPrimary) return STATUS_SUCCESS;

    /* Once UMD11's direct scanout Escape is active, NEVER let DdiPresent Blt/ColorFill
     * overwrite ad->FbVa with untouched zeroed dxgkrnl allocations (which previously
     * painted permanent black regions and desynced ad->FbShadow!). */
    if (ad->EscPresentActive) return STATUS_SUCCESS;
    ad->FbShadowValid = FALSE;

    uint64_t dstOff = (dstSeg == 2u) ? ((dstPa >= fbPa) ? (dstPa - fbPa) : dstPa) : 0ULL;
    volatile uint8_t *dstBase = ad->FbVa + ((dstOff + (uint64_t)ad->FbSize <= (uint64_t)ad->FbMapSize) ? dstOff : 0u);

    if ((flags & 0x02u) && !(flags & 0x01u)) {
        /* ColorFill */
        ULONG nRects = (subRectCnt > 0u && subRects) ? subRectCnt : 1u;
        for (ULONG r = 0; r < nRects; r++) {
            int32_t rL = (subRectCnt > 0u && subRects) ? subRects[r * 4u + 0u] : dstL;
            int32_t rT = (subRectCnt > 0u && subRects) ? subRects[r * 4u + 1u] : dstT;
            int32_t rR = (subRectCnt > 0u && subRects) ? subRects[r * 4u + 2u] : dstR;
            int32_t rB = (subRectCnt > 0u && subRects) ? subRects[r * 4u + 3u] : dstB;
            if (rL < 0) rL = 0;
            if (rT < 0) rT = 0;
            if (rR > (int32_t)fbW) rR = (int32_t)fbW;
            if (rB > (int32_t)fbH) rB = (int32_t)fbH;
            for (int32_t y = rT; y < rB; y++) {
                volatile uint32_t *row = (volatile uint32_t *)(dstBase + (SIZE_T)(ULONG)y * fbS);
                for (int32_t x = rL; x < rR; x++) row[x] = color;
            }
        }
        ad->LastPresentQpc = KeQueryPerformanceCounter(NULL).QuadPart;
    ad->PresentsCount++;
        return STATUS_SUCCESS;
    }

    if (flags & 0x01u) {
        if (!srcAlloc) return STATUS_SUCCESS;
        const UCHAR *srcBase = NULL;
        BOOLEAN usedCachedSys = FALSE;

        if (srcSeg == 2u) {
            uint64_t off = (srcPa >= fbPa) ? (srcPa - fbPa) : srcPa;
            if (off + (uint64_t)ad->FbSize <= (uint64_t)ad->FbMapSize) {
                srcBase = (const UCHAR *)(ad->FbVa + off);
            } else {
                srcBase = (const UCHAR *)ad->FbVa;
            }
        } else {
            srcBase = AllocGetCachedSysVa(srcAlloc);
            usedCachedSys = (srcBase != NULL) ? TRUE : FALSE;
        }

        if (srcBase) {
            ULONG sW = srcAlloc->Width  ? srcAlloc->Width  : fbW;
            ULONG sH = srcAlloc->Height ? srcAlloc->Height : fbH;
            ULONG sS = srcAlloc->Pitch  ? srcAlloc->Pitch  : (sW * 4u);
            if (usedCachedSys && srcAlloc->NumPages > 0u && sS > 0u) {
                ULONG maxH = (srcAlloc->NumPages * 4096u) / sS;
                if (sH > maxH) sH = maxH;
            }
            ULONG nRects = (subRectCnt > 0u && subRects) ? subRectCnt : 1u;
            for (ULONG r = 0; r < nRects; r++) {
                int32_t rL = (subRectCnt > 0u && subRects) ? subRects[r * 4u + 0u] : dstL;
                int32_t rT = (subRectCnt > 0u && subRects) ? subRects[r * 4u + 1u] : dstT;
                int32_t rR = (subRectCnt > 0u && subRects) ? subRects[r * 4u + 2u] : dstR;
                int32_t rB = (subRectCnt > 0u && subRects) ? subRects[r * 4u + 3u] : dstB;
                PresentBlitRect(dstBase, fbW, fbH, fbS, srcBase, sW, sH, sS,
                                rL, rT, rR, rB, srcL, srcT, dstL, dstT);
            }
            ad->LastPresentQpc = KeQueryPerformanceCounter(NULL).QuadPart;
    ad->PresentsCount++;
            if (ad->PresentsCount == 1u || ad->PresentsCount == 10u || ad->PresentsCount == 60u) {
                GpuWriteDebugDword(L"PresentCopyOk", ad->PresentsCount);
            }
        }
    }
    return STATUS_SUCCESS;
}

static NTSTATUS DdiSubmitCommand(PVOID MiniportDeviceContext, PVOID pSubmit)
{
    PHAOTIAN_GPU_ADAPTER ad = (PHAOTIAN_GPU_ADAPTER)MiniportDeviceContext;
    if (!ad || !pSubmit) return STATUS_INVALID_PARAMETER;
    /* Offsets verified against Snapdragon X2 Elite qcdxkm8480.sys (0x1400182b8):
     * +0x3C SubmissionFenceId, +0x58 NodeOrdinal */
    uint8_t *arg      = (uint8_t *)pSubmit;
    uint32_t subFence = *(uint32_t *)(arg + 0x3Cu);
    uint32_t nodeOrd  = *(uint32_t *)(arg + 0x58u);
    if (nodeOrd >= HAOTIAN_NUM_NODES) nodeOrd = 0u;

    ad->SubmitsCount++;
    if (!ad->CpuFreqBoosted && ad->CpuDom0BoostLvl != 0u) {
        ad->LastPresentQpc = KeQueryPerformanceCounter(NULL).QuadPart;
        KeSetEvent(&ad->FlipEvent, 0, FALSE);
    }
    GpuQueueFenceNotify(ad, DXGK_INTERRUPT_DMA_COMPLETED, subFence, nodeOrd, 0u);
    return STATUS_SUCCESS;
}

static NTSTATUS DdiPreemptCommand(PVOID MiniportDeviceContext, PVOID pPreempt)
{
    PHAOTIAN_GPU_ADAPTER ad = (PHAOTIAN_GPU_ADAPTER)MiniportDeviceContext;
    if (!ad || !pPreempt) return STATUS_INVALID_PARAMETER;
    /* +0x00 PreemptionFenceId, +0x04 NodeOrdinal */
    uint8_t *arg = (uint8_t *)pPreempt;
    uint32_t preemptFence = *(uint32_t *)(arg + 0x00u);
    uint32_t nodeOrd      = *(uint32_t *)(arg + 0x04u);
    if (nodeOrd >= HAOTIAN_NUM_NODES) nodeOrd = 0u;
    GpuQueueFenceNotify(ad, DXGK_INTERRUPT_DMA_PREEMPTED, preemptFence, nodeOrd,
                        ad->NodeCompletedFence[nodeOrd]);
    return STATUS_SUCCESS;
}

static NTSTATUS DdiQueryCurrentFence(PVOID MiniportDeviceContext, PVOID pFence)
{
    PHAOTIAN_GPU_ADAPTER ad = (PHAOTIAN_GPU_ADAPTER)MiniportDeviceContext;
    if (!ad || !pFence) return STATUS_INVALID_PARAMETER;
    /* DXGKARG_QUERYCURRENTFENCE: +0x00 CurrentFence (out), +0x04 NodeOrdinal (in) */
    uint32_t nodeOrd = *((uint32_t *)pFence + 1u);
    if (nodeOrd >= HAOTIAN_NUM_NODES) nodeOrd = 0u;
    *(uint32_t *)pFence = ad->NodeCompletedFence[nodeOrd];
    return STATUS_SUCCESS;
}

static NTSTATUS DdiResetFromTimeout(PVOID MiniportDeviceContext)
{
    (void)MiniportDeviceContext;
    return STATUS_SUCCESS;
}

static NTSTATUS DdiRestartFromTimeout(PVOID MiniportDeviceContext)
{
    (void)MiniportDeviceContext;
    return STATUS_SUCCESS;
}

static NTSTATUS DdiEscape(PVOID MiniportDeviceContext, PDXGKARG_ESCAPE pEscape)
{
    PHAOTIAN_GPU_ADAPTER ad = (PHAOTIAN_GPU_ADAPTER)MiniportDeviceContext;
    if (!ad || !pEscape || !pEscape->pPrivateDriverData) return STATUS_INVALID_PARAMETER;
    if (pEscape->PrivateDriverDataSize >= sizeof(HAOTIAN_GPU_ESC_HDR) &&
        *(uint32_t *)pEscape->pPrivateDriverData == HAOTIAN_GPU_ESC_MAGIC) {
        return A830HandleEscape(ad, pEscape->pPrivateDriverData, pEscape->PrivateDriverDataSize);
    }
    return STATUS_NOT_SUPPORTED;
}

static NTSTATUS DdiCollectDbgInfo(PVOID MiniportDeviceContext, PVOID pDbgInfo)
{
    PHAOTIAN_GPU_ADAPTER ad = (PHAOTIAN_GPU_ADAPTER)MiniportDeviceContext;
    (void)pDbgInfo;
    GpuFlushTelemetry(ad);
    return STATUS_SUCCESS;
}

static NTSTATUS DdiGetNodeMetadata(PVOID MiniportDeviceContext, ULONG NodeOrdinal, PVOID pNodeMetadata)
{
    PHAOTIAN_GPU_ADAPTER ad = (PHAOTIAN_GPU_ADAPTER)MiniportDeviceContext;
    if (!pNodeMetadata || NodeOrdinal >= HAOTIAN_NUM_NODES) return STATUS_INVALID_PARAMETER;
    /* Exact 8-node Qualcomm WDDM 2.0 3D + Hardware Video Engine Topology
     * Binary-verified against qcdxkm850.sys (0x140343230) & qcdxkm8480.sys (0x14074307c):
     *   Node 0: DXGK_ENGINE_TYPE_3D (1)               "3D Core"
     *   Node 1: DXGK_ENGINE_TYPE_VIDEO_PROCESSING (4) "Video Processor"
     *   Node 2: DXGK_ENGINE_TYPE_OTHER (0)            "HW Rotator"
     *   Node 3: DXGK_ENGINE_TYPE_VIDEO_DECODE (2)     "Video Decode"
     *   Node 4: DXGK_ENGINE_TYPE_OTHER (0)            "Compute"
     *   Node 5: DXGK_ENGINE_TYPE_OTHER (0)            "Decryption"
     *   Node 6: DXGK_ENGINE_TYPE_VIDEO_ENCODE (3)     "Video Encode"
     *   Node 7: DXGK_ENGINE_TYPE_COPY (6)             "Copy"
     * DXGK_NODEMETADATA (0x4A bytes): +0x00 EngineType, +0x04 FriendlyName[32],
     *   +0x44 Flags, +0x48 GpuMmuSupported=1, +0x49 IoMmuSupported=0 */
    static const uint32_t kEngTypes[HAOTIAN_NUM_NODES] = { 1u, 4u, 0u, 2u, 0u, 0u, 3u, 6u };
    static const WCHAR *const kNames[HAOTIAN_NUM_NODES] = {
        L"3D Core",
        L"Video Processor",
        L"HW Rotator",
        L"Video Decode",
        L"Compute",
        L"Decryption",
        L"Video Encode",
        L"Copy"
    };
    GpuMemZero(pNodeMetadata, 0x4Au);
    *(uint32_t *)pNodeMetadata = kEngTypes[NodeOrdinal];
    const WCHAR *src = kNames[NodeOrdinal];
    WCHAR *dst = (WCHAR *)((uint8_t *)pNodeMetadata + 4u);
    for (ULONG i = 0; i < 31u && src[i]; i++) dst[i] = src[i];
    *((uint8_t *)pNodeMetadata + 0x48u) = 1u; /* GpuMmuSupported (qcdxkm850/8480) */
    *((uint8_t *)pNodeMetadata + 0x49u) = 0u; /* IoMmuSupported */

    static ULONG s_MetaMask = 0u;
    if ((s_MetaMask & (1u << NodeOrdinal)) == 0u) {
        s_MetaMask |= (1u << NodeOrdinal);
        GpuWriteDebugDword(L"GetNodeMetaMask", s_MetaMask);
    }
    if (ad) A830EnsureWorkerStarted(ad);
    return STATUS_SUCCESS;
}

static NTSTATUS DdiQueryDependentEngineGroup(PVOID MiniportDeviceContext, PVOID pArgs)
{
    (void)MiniportDeviceContext;
    if (!pArgs) return STATUS_INVALID_PARAMETER;
    /* Verified against BasicRender.sys 0x1400040b0 */
    uint32_t node = *(uint32_t *)pArgs;
    *(uint64_t *)((uint8_t *)pArgs + 8u) = (node < 64u) ? (1ULL << node) : 1ULL;
    return STATUS_SUCCESS;
}

static NTSTATUS DdiQueryEngineStatus(PVOID MiniportDeviceContext, PVOID pArgs)
{
    (void)MiniportDeviceContext;
    if (!pArgs) return STATUS_INVALID_PARAMETER;
    /* Verified against BasicRender.sys 0x140004050: EngineStatus.Responsive = 1 */
    *(uint32_t *)((uint8_t *)pArgs + 8u) |= 1u;
    return STATUS_SUCCESS;
}

static NTSTATUS DdiResetEngine(PVOID MiniportDeviceContext, PVOID pArgs)
{
    PHAOTIAN_GPU_ADAPTER ad = (PHAOTIAN_GPU_ADAPTER)MiniportDeviceContext;
    if (ad && pArgs) {
        uint32_t nodeOrd = *(uint32_t *)pArgs;
        if (nodeOrd >= HAOTIAN_NUM_NODES) nodeOrd = 0u;
        *(uint32_t *)((uint8_t *)pArgs + 8u) = ad->NodeCompletedFence[nodeOrd];
    }
    return STATUS_SUCCESS;
}

static NTSTATUS DdiCalibrateGpuClock(
    PVOID MiniportDeviceContext,
    ULONG NodeOrdinal,
    ULONG EngineOrdinal,
    PVOID pClockCalibration)
{
    (void)MiniportDeviceContext; (void)NodeOrdinal; (void)EngineOrdinal;
    if (!pClockCalibration) return STATUS_INVALID_PARAMETER;
    /* Verified against BasicRender.sys 0x140005710:
     * +0x00 GpuFrequency, +0x08 GpuClockCounter, +0x10 CpuClockCounter */
    LARGE_INTEGER freq;
    freq.QuadPart = 0;
    LARGE_INTEGER qpc = KeQueryPerformanceCounter(&freq);
    *(uint64_t *)((uint8_t *)pClockCalibration + 0x00u) = (uint64_t)freq.QuadPart;
    *(uint64_t *)((uint8_t *)pClockCalibration + 0x08u) = (uint64_t)qpc.QuadPart;
    *(uint64_t *)((uint8_t *)pClockCalibration + 0x10u) = (uint64_t)qpc.QuadPart;
    return STATUS_SUCCESS;
}

static NTSTATUS DdiFormatHistoryBuffer(PVOID MiniportDeviceContext, PVOID pArgs)
{
    (void)MiniportDeviceContext; (void)pArgs;
    return STATUS_SUCCESS;
}

static NTSTATUS DdiSubmitCommandVirtual(PVOID MiniportDeviceContext, PVOID pSubmitVirtual)
{
    PHAOTIAN_GPU_ADAPTER ad = (PHAOTIAN_GPU_ADAPTER)MiniportDeviceContext;
    if (!ad || !pSubmitVirtual) return STATUS_INVALID_PARAMETER;
    /* Binary-verified against Snapdragon X2 Elite qcdxkm8480.sys (0x140744a28):
     * +0x28 SubmissionFenceId, +0x38 EngineOrdinal, +0x3C NodeOrdinal */
    uint8_t *arg      = (uint8_t *)pSubmitVirtual;
    uint32_t subFence = *(uint32_t *)(arg + 0x28u);
    uint32_t engOrd   = *(uint32_t *)(arg + 0x38u);
    uint32_t nodeOrd  = *(uint32_t *)(arg + 0x3Cu);
    if (nodeOrd >= HAOTIAN_NUM_NODES) nodeOrd = 0u;
    if (engOrd  >= 1u) engOrd = 0u;

    ad->SubmitsCount++;
    if (!ad->CpuFreqBoosted && ad->CpuDom0BoostLvl != 0u) {
        ad->LastPresentQpc = KeQueryPerformanceCounter(NULL).QuadPart;
        KeSetEvent(&ad->FlipEvent, 0, FALSE);
    }
    GpuQueueFenceNotify(ad, DXGK_INTERRUPT_DMA_COMPLETED, subFence, nodeOrd, engOrd);
    return STATUS_SUCCESS;
}

static VOID DdiSetRootPageTable(PVOID MiniportDeviceContext, PVOID pArgs)
{
    (void)MiniportDeviceContext; (void)pArgs;
    static BOOLEAN s_Logged = FALSE;
    if (!s_Logged) {
        s_Logged = TRUE;
        GpuWriteDebugDword(L"SetRootPtCalled", 1u);
    }
}

static SIZE_T DdiGetRootPageTableSize(PVOID MiniportDeviceContext, PVOID pArgs)
{
    (void)MiniportDeviceContext;
    /* Exact match to Snapdragon X2 Elite qcdxkm8480.sys (0x140744c2c..0x140744c34)
     * and qcdxkm850.sys (0x140344ffc..0x140345008):
     * writes NumberOfPte = 512 (0x200) and 0 at [pArgs+0, pArgs+4] and returns 0x1000. */
    if (pArgs) {
        *(uint32_t *)((uint8_t *)pArgs + 0u) = 512u;
        *(uint32_t *)((uint8_t *)pArgs + 4u) = 0u;
    }
    static BOOLEAN s_Logged = FALSE;
    if (!s_Logged) {
        s_Logged = TRUE;
        GpuWriteDebugDword(L"GetRootPtCalled", 1u);
    }
    return 0x1000u; /* 4 KiB root page table */
}

static NTSTATUS DdiCreateProcess(PVOID MiniportDeviceContext, PVOID pArgs)
{
    (void)MiniportDeviceContext;
    if (!pArgs) return STATUS_INVALID_PARAMETER;
    /* Exact match to Snapdragon X2 Elite qcdxkm8480.sys (0x140744cc8..0x140744d90)
     * and qcdxkm850.sys (0x1403450a8..0x140345110):
     * MUST allocate and return a non-NULL hKmdProcess handle at [pArgs+8]! */
    PHAOTIAN_GPU_PROCESS proc = (PHAOTIAN_GPU_PROCESS)ExAllocatePool2(
        POOL_FLAG_NON_PAGED, sizeof(*proc), HTN_GPU_TAG);
    if (!proc) return STATUS_NO_MEMORY;
    uint8_t *arg = (uint8_t *)pArgs;
    proc->hDxgkProcess = *(HANDLE *)(arg + 0x00u);
    proc->Flags        = *(uint32_t *)(arg + 0x10u);
    proc->OwnerProcess = IoGetCurrentProcess();
    *(HANDLE *)(arg + 0x08u) = (HANDLE)proc; /* out hKmdProcess */
    static BOOLEAN s_Logged = FALSE;
    if (!s_Logged) {
        s_Logged = TRUE;
        GpuWriteDebugDword(L"CreateProcCalled", 1u);
    }
    return STATUS_SUCCESS;
}

static NTSTATUS DdiDestroyProcess(PVOID MiniportDeviceContext, HANDLE hKmdProcess)
{
    PHAOTIAN_GPU_ADAPTER ad = (PHAOTIAN_GPU_ADAPTER)MiniportDeviceContext;
    if (hKmdProcess) {
        PHAOTIAN_GPU_PROCESS proc = (PHAOTIAN_GPU_PROCESS)hKmdProcess;
        if (ad && proc->OwnerProcess) {
            A830FlushMdlCache(ad, proc->OwnerProcess);
        }
        ExFreePoolWithTag(hKmdProcess, HTN_GPU_TAG);
    }
    return STATUS_SUCCESS;
}

static VOID DdiSetStablePowerState(PVOID MiniportDeviceContext, BOOLEAN Enabled)
{
    (void)MiniportDeviceContext; (void)Enabled;
}

static BOOLEAN IsVsyncInterruptType(ULONG interruptType)
{
    /* Exact match to Qualcomm qcdxkm8480.sys (0x140745aa0: bitmask 0x488 = bits 3, 7, 10):
     * 3 = DXGK_INTERRUPT_CRTC_VSYNC
     * 7 = DXGK_INTERRUPT_CRTC_VSYNC_WITH_MULTIPLANE_OVERLAY
     * 10 = DXGK_INTERRUPT_CRTC_VSYNC_WITH_MULTIPLANE_OVERLAY2 */
    return (interruptType == DXGK_INTERRUPT_CRTC_VSYNC ||
            interruptType == DXGK_INTERRUPT_CRTC_VSYNC_WITH_MPO ||
            interruptType == DXGK_INTERRUPT_CRTC_VSYNC_WITH_MPO2 ||
            interruptType == 0u || interruptType == 5u) ? TRUE : FALSE;
}

static NTSTATUS DdiControlInterrupt(PVOID MiniportDeviceContext, ULONG InterruptType, BOOLEAN Enable)
{
    PHAOTIAN_GPU_ADAPTER ad = (PHAOTIAN_GPU_ADAPTER)MiniportDeviceContext;
    if (!ad) return STATUS_INVALID_PARAMETER;
    static BOOLEAN s_Logged = FALSE;
    if (!s_Logged) {
        s_Logged = TRUE;
        GpuWriteDebugDword(L"CtrlIntFirstType", InterruptType);
        GpuWriteDebugDword(L"CtrlIntFirstEn",   Enable ? 1u : 0u);
    }
    if (IsVsyncInterruptType(InterruptType)) {
        ad->VsyncEnabled = Enable ? TRUE : FALSE;
        if (Enable) {
            ad->LastPresentQpc = KeQueryPerformanceCounter(NULL).QuadPart;
            KeSetEvent(&ad->FlipEvent, 0, FALSE);
        }
    }
    return STATUS_SUCCESS;
}

static NTSTATUS DdiControlInterrupt2(PVOID MiniportDeviceContext, PVOID pArgs)
{
    if (!pArgs) return STATUS_INVALID_PARAMETER;
    /* Microsoft d3dkmddi.h & Qualcomm qcdxkm8480.sys (0x140745a98..0x140745acc):
     * +0x00 InterruptType
     * +0x04 union { DXGK_INTERRUPT_STATE (1=ENABLE, 2=DISABLE);
     *               DXGK_CRTC_VSYNC_STATE (0=DXGK_VSYNC_ENABLE, 1=DISABLE_KEEP_PHASE, 2=DISABLE_NO_PHASE); }
     * For VSync types (3, 7, 10), state == 0 means ENABLE! */
    const uint32_t *w = (const uint32_t *)pArgs;
    BOOLEAN enable = IsVsyncInterruptType(w[0]) ? ((w[1] == 0u) ? TRUE : FALSE)
                                                : ((w[1] == 1u) ? TRUE : FALSE);
    return DdiControlInterrupt(MiniportDeviceContext, w[0], enable);
}

static NTSTATUS DdiControlInterrupt3(PVOID MiniportDeviceContext, PVOID pArgs)
{
    if (!pArgs) return STATUS_INVALID_PARAMETER;
    /* DXGKARG_CONTROLINTERRUPT3 (WDDM 2.7, verified against qcdxkm8480.sys 0x1407459d0..0x140745acc):
     * +0x00 InterruptType, +0x04 CrtcVsyncState (0=ENABLE!) / InterruptState (1=ENABLE), +0x08 VidPnSourceId */
    const uint32_t *w = (const uint32_t *)pArgs;
    BOOLEAN enable = IsVsyncInterruptType(w[0]) ? ((w[1] == 0u) ? TRUE : FALSE)
                                                : ((w[1] == 1u) ? TRUE : FALSE);
    static ULONG s_Ci3Cnt = 0u;
    s_Ci3Cnt++;
    if (s_Ci3Cnt == 1u) {
        GpuWriteDebugDword(L"CtrlInt3FirstType",  w[0]);
        GpuWriteDebugDword(L"CtrlInt3FirstState", w[1]);
    }
    if (s_Ci3Cnt <= 4u) {
        GpuWriteDebugDword(L"CtrlInt3Calls",  s_Ci3Cnt);
        GpuWriteDebugDword(L"CtrlInt3LastEn", enable ? 1u : 0u);
    }
    return DdiControlInterrupt(MiniportDeviceContext, w[0], enable);
}

static NTSTATUS DdiCollectDiagnosticInfo(PVOID PhysicalDeviceObject, PVOID pArgs)
{
    (void)PhysicalDeviceObject;
    if (!pArgs) return STATUS_INVALID_PARAMETER;
    /* DXGKARG_COLLECTDIAGNOSTICINFO (WDDM 2.6/2.7, verified against qcdxkm8480.sys 0x140745638):
     * +0x00 hAdapter(8), +0x08 Type(4), +0x0C BucketingString[64](0x40), +0x4C DescriptionString[128](0x80),
     * +0xD0 pReserved(8), +0xD8 BufferSizeIn(4), +0xDC BufferSizeOut(4), +0xE0 pBuffer(8) */
    uint8_t *arg = (uint8_t *)pArgs;
    *(uint32_t *)(arg + 0xDCu) = 0u;
    static ULONG s_DiagCnt = 0u;
    s_DiagCnt++;
    if (s_DiagCnt <= 4u) {
        GpuWriteDebugDword(L"CollectDiagCalled", s_DiagCnt);
    }
    return STATUS_SUCCESS;
}

static NTSTATUS DdiExchangePreStartInfo(PVOID MiniportDeviceContext, PVOID pPreStartInfo)
{
    (void)MiniportDeviceContext;
    if (!pPreStartInfo) return STATUS_INVALID_PARAMETER;
    /* DXGK_PRE_START_INFO (WDDM 2.2+, verified against Microsoft dispmprt.h & qcdxkm8480.sys 0x140726d70):
     * +0x00 Input (4B), +0x04 Output: bit0 = SupportPreserveBootDisplay, bit1 = IsUEFIFrameBufferCpuAccessible */
    *(uint32_t *)((uint8_t *)pPreStartInfo + 0x04u) |= 0x03u;
    static ULONG s_PreStartCnt = 0u;
    s_PreStartCnt++;
    if (s_PreStartCnt <= 2u) {
        GpuWriteDebugDword(L"PreStartInfoCalled", s_PreStartCnt);
    }
    return STATUS_SUCCESS;
}

static NTSTATUS DdiDisplayDetectControl(PVOID MiniportDeviceContext, PVOID pDisplayDetectControl)
{
    (void)MiniportDeviceContext; (void)pDisplayDetectControl;
    static ULONG s_DetectCnt = 0u;
    s_DetectCnt++;
    if (s_DetectCnt <= 4u) {
        GpuWriteDebugDword(L"DispDetectCalled", s_DetectCnt);
    }
    return STATUS_SUCCESS;
}

static NTSTATUS DdiQueryConnectionChange(PVOID MiniportDeviceContext, PVOID pQueryConnectionChange)
{
    (void)MiniportDeviceContext; (void)pQueryConnectionChange;
    /* Always-connected internal panel: no queued hot-plug connection changes */
    return STATUS_ALREADY_COMPLETE;
}

static NTSTATUS DdiUpdateMonitorLinkInfo(PVOID MiniportDeviceContext, PVOID pArgs)
{
    (void)MiniportDeviceContext; (void)pArgs;
    return STATUS_SUCCESS;
}

static NTSTATUS DdiNotifyAcpiEvent(
    PVOID MiniportDeviceContext, ULONG EventType, ULONG Event, PVOID Argument, PULONG AcpiFlags)
{
    (void)MiniportDeviceContext; (void)EventType; (void)Event; (void)Argument;
    if (AcpiFlags) *AcpiFlags = 0u;
    return STATUS_SUCCESS;
}

static VOID DdiControlEtwLogging(BOOLEAN Enable, ULONG Flags, UCHAR Level)
{
    (void)Enable; (void)Flags; (void)Level;
}

static NTSTATUS DdiGetChildContainerId(PVOID MiniportDeviceContext, ULONG ChildUid, PVOID pContainerId)
{
    (void)MiniportDeviceContext; (void)ChildUid; (void)pContainerId;
    return STATUS_NOT_SUPPORTED;
}

static NTSTATUS DdiSetPowerComponentFState(PVOID MiniportDeviceContext, ULONG ComponentIndex, UCHAR FState)
{
    (void)MiniportDeviceContext; (void)ComponentIndex; (void)FState;
    return STATUS_SUCCESS;
}

static NTSTATUS DdiPowerRuntimeControlRequest(
    PVOID MiniportDeviceContext, PVOID PowerControlCode,
    PVOID InBuffer, SIZE_T InBufferSize,
    PVOID OutBuffer, SIZE_T OutBufferSize, SIZE_T *BytesReturned)
{
    (void)MiniportDeviceContext; (void)PowerControlCode;
    (void)InBuffer; (void)InBufferSize; (void)OutBuffer; (void)OutBufferSize;
    if (BytesReturned) *BytesReturned = 0u;
    return STATUS_NOT_SUPPORTED;
}

static NTSTATUS DdiPowerRuntimeSetDeviceHandle(PVOID MiniportDeviceContext, HANDLE PoHandle)
{
    (void)MiniportDeviceContext; (void)PoHandle;
    return STATUS_SUCCESS;
}

static NTSTATUS DdiCreatePeriodicFrameNotification(PVOID pCreatePeriodicFrameNotification)
{
    (void)pCreatePeriodicFrameNotification;
    return STATUS_NOT_SUPPORTED;
}

static NTSTATUS DdiDestroyPeriodicFrameNotification(PVOID pDestroyPeriodicFrameNotification)
{
    (void)pDestroyPeriodicFrameNotification;
    return STATUS_SUCCESS;
}

static NTSTATUS DdiQueryInterface(PVOID MiniportDeviceContext, PVOID pQueryInterface)
{
    (void)MiniportDeviceContext;
    if (pQueryInterface) {
        static ULONG s_QiCnt = 0u;
        s_QiCnt++;
        if (s_QiCnt <= 6u) {
            const uint8_t *qi = (const uint8_t *)pQueryInterface;
            const uint32_t *guid = *(const uint32_t *const *)(qi + 0x00u);
            uint16_t sz  = *(const uint16_t *)(qi + 0x08u);
            uint16_t ver = *(const uint16_t *)(qi + 0x0Au);
            GpuWriteDebugDword(L"QryIfcCnt", s_QiCnt);
            GpuWriteDebugDword(L"QryIfcLastSzVer", ((ULONG)ver << 16) | (ULONG)sz);
            if (guid) {
                GpuWriteDebugDword(L"QryIfcLastGuid0", guid[0]);
            }
        }
    }
    return STATUS_NOT_SUPPORTED;
}

/* =========================================================================
 * WDDM 2.0 Full Display & VidPN DDIs (Binary-Verified against BasicDisplay.sys)
 * ========================================================================= */
static NTSTATUS DdiSetPalette(PVOID MiniportDeviceContext, PVOID pSetPalette)
{
    (void)MiniportDeviceContext; (void)pSetPalette;
    return STATUS_SUCCESS;
}

static NTSTATUS DdiSetPointerPosition(PVOID MiniportDeviceContext, PVOID pPos)
{
    PHAOTIAN_GPU_ADAPTER ad = (PHAOTIAN_GPU_ADAPTER)MiniportDeviceContext;
    (void)pPos;
    if (ad) {
        LARGE_INTEGER freq;
        freq.QuadPart = 0;
        int64_t nowQpc  = KeQueryPerformanceCounter(&freq).QuadPart;
        int64_t prevQpc = ad->LastPresentQpc;
        ad->LastPresentQpc = nowQpc;
        /* Only signal FlipEvent when waking LTPO VRR / CPU boost out of idle (avoid mouse-move VSync flood) */
        if (!ad->CpuFreqBoosted || (freq.QuadPart > 0 && (nowQpc - prevQpc) > (freq.QuadPart / 2LL))) {
            KeSetEvent(&ad->FlipEvent, 0, FALSE);
        }
    }
    return STATUS_SUCCESS;
}

static NTSTATUS DdiSetPointerShape(PVOID MiniportDeviceContext, PVOID pShape)
{
    (void)MiniportDeviceContext; (void)pShape;
    return STATUS_NOT_SUPPORTED; /* Use OS software cursor on linear GOP framebuffer */
}

static NTSTATUS DdiIsSupportedVidPn(PVOID MiniportDeviceContext, PVOID pArgs)
{
    PHAOTIAN_GPU_ADAPTER ad = (PHAOTIAN_GPU_ADAPTER)MiniportDeviceContext;
    if (!ad || !pArgs) return STATUS_INVALID_PARAMETER;
    /* DXGKARG_ISSUPPORTEDVIDPN (verified BasicDisplay 0x140010214):
     * +0x00 HANDLE hDesiredVidPn, +0x08 BOOLEAN IsVidPnSupported */
    uint8_t *arg = (uint8_t *)pArgs;
    HANDLE hVidPn = *(HANDLE *)(arg + 0x00u);
    *(BOOLEAN *)(arg + 0x08u) = FALSE;
    if (!hVidPn) {
        *(BOOLEAN *)(arg + 0x08u) = TRUE;
        return STATUS_SUCCESS;
    }
    PFN_DXGKCB_QUERYVIDPNINTERFACE pfnQuery =
        (PFN_DXGKCB_QUERYVIDPNINTERFACE)ad->DxgkInterface.DxgkCbQueryVidPnInterface;
    if (!pfnQuery) return STATUS_UNSUCCESSFUL;

    const DXGK_VIDPN_INTERFACE *pVidPn = NULL;
    NTSTATUS st = pfnQuery(hVidPn, 1u, (const void **)&pVidPn);
    if (!NT_SUCCESS(st) || !pVidPn) return st;

    HANDLE hTopo = NULL;
    const DXGK_VIDPNTOPOLOGY_INTERFACE *pTopo = NULL;
    st = pVidPn->pfnGetTopology(hVidPn, &hTopo, &pTopo);
    if (!NT_SUCCESS(st) || !pTopo) return st;

    SIZE_T numPaths = 0;
    st = pTopo->pfnGetNumPathsFromSource(hTopo, 0u, &numPaths);
    if (st == STATUS_GRAPHICS_DATASET_IS_EMPTY || (NT_SUCCESS(st) && numPaths <= 1u)) {
        *(BOOLEAN *)(arg + 0x08u) = TRUE;
        return STATUS_SUCCESS;
    }
    return NT_SUCCESS(st) ? STATUS_SUCCESS : st;
}

static NTSTATUS DdiRecommendFunctionalVidPn(PVOID MiniportDeviceContext, PVOID pArgs)
{
    (void)MiniportDeviceContext; (void)pArgs;
    /* Exact match to BasicDisplay.sys (0x14000e1c8): let VidPN manager construct functional VidPN */
    return STATUS_GRAPHICS_NO_RECOMMENDED_FUNCTIONAL_VIDPN;
}

static NTSTATUS DdiSetVidPnSourceAddress(PVOID MiniportDeviceContext, PVOID pArgs)
{
    PHAOTIAN_GPU_ADAPTER ad = (PHAOTIAN_GPU_ADAPTER)MiniportDeviceContext;
    if (!ad || !pArgs) return STATUS_INVALID_PARAMETER;
    /* DXGKARG_SETVIDPNSOURCEADDRESS:
     * +0x00 VidPnSourceId, +0x04 PrimarySegment, +0x08 PrimaryAddress (8B), +0x10 hAllocation */
    uint8_t *arg  = (uint8_t *)pArgs;
    ULONG    seg  = *(uint32_t *)(arg + 0x04u);
    uint64_t addr = *(uint64_t *)(arg + 0x08u);
    uint64_t fbPa = ad->FbPhys.QuadPart ? (uint64_t)ad->FbPhys.QuadPart : HAOTIAN_GOP_FB_PHYS;

    uint64_t phys = (seg == 2u) ? ((addr >= fbPa) ? addr : (fbPa + addr)) : fbPa;
    ad->CurrentScanoutPa = phys;
    ad->SetSrcAddrCount++;

    if (ad->SetSrcAddrCount == 1u) {
        GpuWriteDebugDword(L"SetSrcAddrFirstSeg",  seg);
        GpuWriteDebugDword(L"SetSrcAddrFirstPaLo", (ULONG)(addr & 0xFFFFFFFFULL));
        GpuWriteDebugDword(L"SetSrcAddrCount",     1u);
    } else if (ad->SetSrcAddrCount == 2u || ad->SetSrcAddrCount == 3u ||
               ad->SetSrcAddrCount == 4u || ad->SetSrcAddrCount == 10u || ad->SetSrcAddrCount == 60u) {
        GpuWriteDebugDword(L"SetSrcAddrLastSeg",   seg);
        GpuWriteDebugDword(L"SetSrcAddrLastPaLo",  (ULONG)(addr & 0xFFFFFFFFULL));
        GpuWriteDebugDword(L"SetSrcAddrCount",     ad->SetSrcAddrCount);
    }

    if (seg == 2u && phys > fbPa) {
        uint64_t off = phys - fbPa;
        if (off + (uint64_t)ad->FbSize <= (uint64_t)ad->FbMapSize) {
            ad->PendingFlipOffset = (ULONG)off;
            KeSetEvent(&ad->FlipEvent, 0, FALSE);
        }
    } else if (seg == 1u && ad->FbVa && !ad->EscPresentActive) {
        PHAOTIAN_GPU_ALLOC alloc = *(PHAOTIAN_GPU_ALLOC *)(arg + 0x10u);
        if (IsValidKernelPtr(alloc) && alloc->Magic == HTN_ALLOC_MAGIC) {
            const UCHAR *srcBase = AllocGetCachedSysVa(alloc);
            if (srcBase) {
                ULONG fbW = ad->FbWidth  ? ad->FbWidth  : HAOTIAN_GOP_WIDTH;
                ULONG fbH = ad->FbHeight ? ad->FbHeight : HAOTIAN_GOP_HEIGHT;
                ULONG fbS = ad->FbStride ? ad->FbStride : (fbW * 4u);
                ULONG sW  = alloc->Width  ? alloc->Width  : fbW;
                ULONG sH  = alloc->Height ? alloc->Height : fbH;
                ULONG sS  = alloc->Pitch  ? alloc->Pitch  : (sW * 4u);
                PresentBlitRect(ad->FbVa, fbW, fbH, fbS, srcBase, sW, sH, sS,
                                0, 0, (int32_t)fbW, (int32_t)fbH, 0, 0, 0, 0);
                ad->LastPresentQpc = KeQueryPerformanceCounter(NULL).QuadPart;
    ad->PresentsCount++;
            } else {
                static ULONG s_SsaNullVa = 0u;
                s_SsaNullVa++;
                if (s_SsaNullVa <= 4u) GpuWriteDebugDword(L"SetSrcAddrNullVa", s_SsaNullVa);
            }
        }
    }
    return STATUS_SUCCESS;
}

static NTSTATUS DdiSetVidPnSourceVisibility(PVOID MiniportDeviceContext, PVOID pArgs)
{
    PHAOTIAN_GPU_ADAPTER ad = (PHAOTIAN_GPU_ADAPTER)MiniportDeviceContext;
    if (!ad || !pArgs) return STATUS_INVALID_PARAMETER;
    uint8_t *arg = (uint8_t *)pArgs;
    ad->SourceVisible = *(BOOLEAN *)(arg + 0x04u);
    BOOLEAN wantBlank = (!ad->SourceVisible || ad->PowerState > 1u || ad->MonitorPowerState > 1u) ? TRUE : FALSE;
    A830SetDisplayBlanked(ad, wantBlank);
    if (wantBlank) {
        A830CpuFreqSetLevel(ad, 0u);
        GpuSetHighResTimer(ad, FALSE);
    } else {
        ad->LastPresentQpc = KeQueryPerformanceCounter(NULL).QuadPart;
    }
    KeSetEvent(&ad->FlipEvent, 0, FALSE);
    return STATUS_SUCCESS;
}

static NTSTATUS DdiCommitVidPn(PVOID MiniportDeviceContext, PVOID pArgs)
{
    PHAOTIAN_GPU_ADAPTER ad = (PHAOTIAN_GPU_ADAPTER)MiniportDeviceContext;
    if (!ad || !pArgs) return STATUS_INVALID_PARAMETER;
    ad->CommitVidPnCalled++;
    if (ad->CommitVidPnCalled <= 2u) {
        GpuWriteDebugDword(L"CommitVidPnCalled", ad->CommitVidPnCalled);
    }
    return STATUS_SUCCESS;
}

static NTSTATUS DdiUpdateActiveVidPnPresentPath(PVOID MiniportDeviceContext, PVOID pArgs)
{
    (void)MiniportDeviceContext; (void)pArgs;
    return STATUS_SUCCESS;
}

static NTSTATUS DdiRecommendMonitorModes(PVOID MiniportDeviceContext, PVOID pArgs)
{
    PHAOTIAN_GPU_ADAPTER ad = (PHAOTIAN_GPU_ADAPTER)MiniportDeviceContext;
    if (!ad || !pArgs) return STATUS_INVALID_PARAMETER;
    /* DXGKARG_RECOMMENDMONITORMODES (verified BasicDisplay 0x1400106c8):
     * +0x00 VideoPresentTargetId, +0x08 hMonitorSourceModeSet, +0x10 pMonitorSourceModeSetInterface */
    uint8_t *arg = (uint8_t *)pArgs;
    HANDLE hSet = *(HANDLE *)(arg + 0x08u);
    const DXGK_MONITORSOURCEMODESET_INTERFACE *pIfc =
        *(const DXGK_MONITORSOURCEMODESET_INTERFACE **)(arg + 0x10u);
    if (!hSet || !pIfc) return STATUS_INVALID_PARAMETER;

    uint8_t *mode = NULL;
    NTSTATUS st = pIfc->pfnCreateNewModeInfo(hSet, (PVOID *)&mode);
    if (!NT_SUCCESS(st) || !mode) return st;

    ULONG w = ad->FbWidth  ? ad->FbWidth  : HAOTIAN_GOP_WIDTH;
    ULONG h = ad->FbHeight ? ad->FbHeight : HAOTIAN_GOP_HEIGHT;
    /* Exact D3DKMDT_MONITOR_SOURCE_MODE offsets verified in BasicDisplay.sys (0x14000edf0..0x14000ee9c) */
    *(uint32_t *)(mode + 0x08u) = 255u; /* VideoStandard = OTHER */
    *(uint32_t *)(mode + 0x0Cu) = w;
    *(uint32_t *)(mode + 0x10u) = h;
    *(uint32_t *)(mode + 0x14u) = w;
    *(uint32_t *)(mode + 0x18u) = h;
    *(uint32_t *)(mode + 0x1Cu) = 60u;
    *(uint32_t *)(mode + 0x20u) = 1u;
    *(uint32_t *)(mode + 0x24u) = 60u * h;
    *(uint32_t *)(mode + 0x28u) = 1u;
    *(uint64_t *)(mode + 0x30u) = (uint64_t)w * (uint64_t)h * 60ULL;
    *(uint32_t *)(mode + 0x38u) = 1u;   /* ScanLineOrdering = PROGRESSIVE */
    *(uint32_t *)(mode + 0x40u) = 2u;   /* ColorBasis = SRGB */
    *(uint32_t *)(mode + 0x44u) = 8u;   /* R=8 */
    *(uint32_t *)(mode + 0x48u) = 8u;   /* G=8 */
    *(uint32_t *)(mode + 0x4Cu) = 8u;   /* B=8 */
    *(uint32_t *)(mode + 0x50u) = 8u;   /* A=8 */
    *(uint32_t *)(mode + 0x54u) = 5u;   /* Origin = DRIVER */
    *(uint32_t *)(mode + 0x58u) = 1u;   /* Preference = PREFERRED */

    st = pIfc->pfnAddMode(hSet, mode);
    if (!NT_SUCCESS(st)) {
        pIfc->pfnReleaseModeInfo(hSet, mode);
        if (st == STATUS_GRAPHICS_MODE_ALREADY_IN_MODESET) return STATUS_SUCCESS;
    }
    return st;
}

static NTSTATUS DdiRecommendVidPnTopology(PVOID MiniportDeviceContext, PVOID pArgs)
{
    PHAOTIAN_GPU_ADAPTER ad = (PHAOTIAN_GPU_ADAPTER)MiniportDeviceContext;
    if (!ad || !pArgs) return STATUS_INVALID_PARAMETER;
    HANDLE hVidPn = *(HANDLE *)pArgs;
    PFN_DXGKCB_QUERYVIDPNINTERFACE pfnQuery =
        (PFN_DXGKCB_QUERYVIDPNINTERFACE)ad->DxgkInterface.DxgkCbQueryVidPnInterface;
    if (!pfnQuery || !hVidPn) return STATUS_SUCCESS;

    const DXGK_VIDPN_INTERFACE *pVidPn = NULL;
    if (!NT_SUCCESS(pfnQuery(hVidPn, 1u, (const void **)&pVidPn)) || !pVidPn) return STATUS_SUCCESS;
    HANDLE hTopo = NULL;
    const DXGK_VIDPNTOPOLOGY_INTERFACE *pTopo = NULL;
    if (!NT_SUCCESS(pVidPn->pfnGetTopology(hVidPn, &hTopo, &pTopo)) || !pTopo) return STATUS_SUCCESS;

    SIZE_T num = 0;
    if (NT_SUCCESS(pTopo->pfnGetNumPaths(hTopo, &num)) && num == 0u) {
        uint8_t *path = NULL;
        if (NT_SUCCESS(pTopo->pfnCreateNewPathInfo(hTopo, (PVOID *)&path)) && path) {
            *(uint32_t *)(path + 0x00u) = 0u; /* VidPnSourceId = 0 */
            *(uint32_t *)(path + 0x04u) = 0u; /* VidPnTargetId = 0 */
            *(uint32_t *)(path + 0x08u) = 1u; /* ImportanceOrdinal = PRIMARY */
            *(uint32_t *)(path + 0x0Cu) = 1u;    /* Scaling = IDENTITY */
            *(uint32_t *)(path + 0x10u) = 0x0Fu; /* ScalingSupport = all */
            *(uint32_t *)(path + 0x14u) = 1u;    /* Rotation = IDENTITY */
            *(uint32_t *)(path + 0x18u) = 0x1Fu; /* Identity|Rotate90|Rotate180|Rotate270|Offset0 (WDDM 2.0 PIR) */
            *(uint32_t *)(path + 0x44u) = 1u;    /* Content = GRAPHICS */
            if (!NT_SUCCESS(pTopo->pfnAddPath(hTopo, path))) {
                pTopo->pfnReleasePathInfo(hTopo, path);
            }
        }
    }
    return STATUS_SUCCESS;
}

static NTSTATUS DdiGetScanLine(PVOID MiniportDeviceContext, PVOID pArgs)
{
    PHAOTIAN_GPU_ADAPTER ad = (PHAOTIAN_GPU_ADAPTER)MiniportDeviceContext;
    if (!ad || !pArgs) return STATUS_INVALID_PARAMETER;
    /* DXGKARG_GETSCANLINE: +0x00 VidPnTargetId, +0x04 InVerticalBlank (BOOLEAN), +0x08 ScanLine */
    uint8_t *arg = (uint8_t *)pArgs;
    ULONG h = ad->FbHeight ? ad->FbHeight : HAOTIAN_GOP_HEIGHT;
    LARGE_INTEGER freq;
    freq.QuadPart = 0;
    LARGE_INTEGER qpc = KeQueryPerformanceCounter(&freq);
    ULONG hz = ad->ActiveRefreshHz ? ad->ActiveRefreshHz : 120u;
    ULONG line = (freq.QuadPart > 0)
        ? (ULONG)(((uint64_t)qpc.QuadPart * (uint64_t)hz * (uint64_t)(h + 32u) / (uint64_t)freq.QuadPart) % (uint64_t)(h + 32u))
        : 0u;
    *(BOOLEAN  *)(arg + 0x04u) = (line >= h) ? TRUE : FALSE;
    *(uint32_t *)(arg + 0x08u) = (line >= h) ? 0u : line;
    return STATUS_SUCCESS;
}

static NTSTATUS DdiStopCapture(PVOID MiniportDeviceContext, PVOID pArgs)
{
    (void)MiniportDeviceContext; (void)pArgs;
    return STATUS_SUCCESS;
}

static NTSTATUS DdiSetDisplayPrivateDriverFormat(PVOID MiniportDeviceContext, PVOID pArgs)
{
    (void)MiniportDeviceContext; (void)pArgs;
    return STATUS_SUCCESS;
}

static NTSTATUS DdiQueryVidPnHWCapability(PVOID MiniportDeviceContext, PVOID pArgs)
{
    (void)MiniportDeviceContext;
    if (!pArgs) return STATUS_INVALID_PARAMETER;
    /* Exact match to BasicDisplay.sys (0x14000cca4): +0x10 Capabilities = 0x9 */
    uint8_t *arg = (uint8_t *)pArgs;
    *(uint32_t *)(arg + 0x10u) = (*(uint32_t *)(arg + 0x10u) & ~0x3Fu) | 0x09u;
    return STATUS_SUCCESS;
}

static NTSTATUS DdiStopDeviceAndReleasePostDisplayOwnership(
    PVOID MiniportDeviceContext,
    ULONG TargetId,
    PDXGK_DISPLAY_INFORMATION DisplayInfo)
{
    PHAOTIAN_GPU_ADAPTER ad = (PHAOTIAN_GPU_ADAPTER)MiniportDeviceContext;
    (void)TargetId;
    if (ad && DisplayInfo) {
        DisplayInfo->Width         = ad->FbWidth  ? ad->FbWidth  : HAOTIAN_GOP_WIDTH;
        DisplayInfo->Height        = ad->FbHeight ? ad->FbHeight : HAOTIAN_GOP_HEIGHT;
        DisplayInfo->Pitch         = ad->FbStride ? ad->FbStride : HAOTIAN_GOP_STRIDE;
        DisplayInfo->ColorFormat   = ad->FbFormat ? ad->FbFormat : 22u;
        DisplayInfo->PhysicAddress = ad->FbPhys.QuadPart ? ad->FbPhys : (PHYSICAL_ADDRESS){ .QuadPart = (LONGLONG)HAOTIAN_GOP_FB_PHYS };
        DisplayInfo->TargetId      = 0u;
        DisplayInfo->AcpiId        = ad->PostDisplayAcpiId;
    }
    return DdiStopDevice(MiniportDeviceContext);
}

static NTSTATUS DdiSystemDisplayEnable(
    PVOID MiniportDeviceContext,
    ULONG TargetId,
    PVOID SystemDisplayParams,
    PULONG Width,
    PULONG Height,
    PULONG ColorFormat)
{
    PHAOTIAN_GPU_ADAPTER ad = (PHAOTIAN_GPU_ADAPTER)MiniportDeviceContext;
    (void)TargetId; (void)SystemDisplayParams;
    if (!ad) return STATUS_INVALID_PARAMETER;
    if (Width)       *Width       = ad->FbWidth  ? ad->FbWidth  : HAOTIAN_GOP_WIDTH;
    if (Height)      *Height      = ad->FbHeight ? ad->FbHeight : HAOTIAN_GOP_HEIGHT;
    if (ColorFormat) *ColorFormat = ad->FbFormat ? ad->FbFormat : 22u;
    return STATUS_SUCCESS;
}

static VOID DdiSystemDisplayWrite(
    PVOID MiniportDeviceContext,
    PVOID Source,
    ULONG SourceWidth,
    ULONG SourceHeight,
    ULONG SourceStride,
    ULONG PositionX,
    ULONG PositionY)
{
    PHAOTIAN_GPU_ADAPTER ad = (PHAOTIAN_GPU_ADAPTER)MiniportDeviceContext;
    if (!ad || !Source || !ad->FbVa) return;
    A830PresentBufferToFb(ad, (const UCHAR *)Source, SourceWidth, SourceHeight,
                          SourceStride, PositionX, PositionY, 0u);
}

static VOID BlitDisplayOnlyRect(
    volatile uint8_t *dstBase, ULONG fbW, ULONG fbH, ULONG fbStride,
    const uint8_t *srcBase, int64_t srcPitch,
    int32_t rL, int32_t rT, int32_t rR, int32_t rB)
{
    if (rL < 0) rL = 0;
    if (rT < 0) rT = 0;
    if (rR > (int32_t)fbW) rR = (int32_t)fbW;
    if (rB > (int32_t)fbH) rB = (int32_t)fbH;
    if (rL >= rR || rT >= rB) return;

    ULONG copyW = (ULONG)(rR - rL);
    for (int32_t y = rT; y < rB; y++) {
        const uint32_t *sp = (const uint32_t *)(srcBase + (int64_t)y * srcPitch + (int64_t)rL * 4);
        volatile uint32_t *dp = (volatile uint32_t *)(dstBase + (SIZE_T)(ULONG)y * fbStride + (SIZE_T)(ULONG)rL * 4u);
        ULONG x = 0u;
        for (; x + 1u < copyW; x += 2u) {
            *(volatile uint64_t *)(dp + x) = *(const uint64_t *)(sp + x);
        }
        if (x < copyW) {
            dp[x] = sp[x];
        }
    }
}

/* Binary-verified DXGKARG_PRESENT_DISPLAYONLY (BasicDisplay.sys 0x140012390..0x140012710):
 * +0x00 VidPnSourceId, +0x08 pSource, +0x10 BytesPerPixel, +0x14 Pitch,
 * +0x18 Flags, +0x1C NumMoves, +0x20 pMoves (stride 0x18: +0x08 DestRect),
 * +0x28 NumDirtyRects, +0x30 pDirtyRect (stride 0x10: Left, Top, Right, Bottom) */
static NTSTATUS DdiPresentDisplayOnly(PVOID MiniportDeviceContext, PVOID pPresentDisplayOnly)
{
    PHAOTIAN_GPU_ADAPTER ad = (PHAOTIAN_GPU_ADAPTER)MiniportDeviceContext;
    if (!ad || !pPresentDisplayOnly) return STATUS_INVALID_PARAMETER;
    if (!ad->FbVa) return STATUS_SUCCESS;

    const uint8_t *arg      = (const uint8_t *)pPresentDisplayOnly;
    ULONG          srcId    = *(const uint32_t *)(arg + 0x00u);
    const uint8_t *pSource  = *(const uint8_t *const *)(arg + 0x08u);
    ULONG          bpp      = *(const uint32_t *)(arg + 0x10u);
    int32_t        pitch    = *(const int32_t  *)(arg + 0x14u);
    ULONG          numMoves = *(const uint32_t *)(arg + 0x1Cu);
    const uint8_t *pMoves   = *(const uint8_t *const *)(arg + 0x20u);
    ULONG          numDirty = *(const uint32_t *)(arg + 0x28u);
    const int32_t *pDirty   = *(const int32_t *const *)(arg + 0x30u);

    if (srcId != 0u || !pSource || bpp != 4u || pitch == 0) {
        return STATUS_SUCCESS;
    }

    ULONG fbW = ad->FbWidth  ? ad->FbWidth  : HAOTIAN_GOP_WIDTH;
    ULONG fbH = ad->FbHeight ? ad->FbHeight : HAOTIAN_GOP_HEIGHT;
    ULONG fbS = ad->FbStride ? ad->FbStride : (fbW * 4u);

    if (numMoves == 0u && numDirty == 0u) {
        BlitDisplayOnlyRect(ad->FbVa, fbW, fbH, fbS, pSource, (int64_t)pitch,
                            0, 0, (int32_t)fbW, (int32_t)fbH);
    } else {
        if (pMoves && numMoves > 0u) {
            for (ULONG i = 0; i < numMoves; i++) {
                const int32_t *dr = (const int32_t *)(pMoves + (SIZE_T)i * 0x18u + 0x08u);
                BlitDisplayOnlyRect(ad->FbVa, fbW, fbH, fbS, pSource, (int64_t)pitch,
                                    dr[0], dr[1], dr[2], dr[3]);
            }
        }
        if (pDirty && numDirty > 0u) {
            for (ULONG i = 0; i < numDirty; i++) {
                const int32_t *dr = pDirty + (SIZE_T)i * 4u;
                BlitDisplayOnlyRect(ad->FbVa, fbW, fbH, fbS, pSource, (int64_t)pitch,
                                    dr[0], dr[1], dr[2], dr[3]);
            }
        }
    }

    ad->LastPresentQpc = KeQueryPerformanceCounter(NULL).QuadPart;
    ad->PresentsCount++;
    if (ad->PresentsCount == 1u || ad->PresentsCount == 10u || ad->PresentsCount == 60u) {
        GpuWriteDebugDword(L"PresentDodCalled", ad->PresentsCount);
        GpuWriteDebugDword(L"PresentDodPitch",  (ULONG)pitch);
        GpuWriteDebugDword(L"PresentDodDirty",  numDirty);
        GpuWriteDebugDword(L"PresentDodMoves",  numMoves);
    }
    return STATUS_SUCCESS;
}

static NTSTATUS DdiStubSuccess(PVOID a, PVOID b)
{
    (void)a; (void)b;
    return STATUS_SUCCESS;
}

static NTSTATUS DdiStubNotSupported(PVOID a, PVOID b)
{
    (void)a; (void)b;
    return STATUS_NOT_SUPPORTED;
}

static NTSTATUS DdiStubUnsuccessful(PVOID a, PVOID b)
{
    (void)a; (void)b;
    return STATUS_UNSUCCESSFUL;
}

static NTSTATUS DdiSetPowerPState(PVOID MiniportDeviceContext, ULONG ComponentIndex, ULONG RequestedComponentState)
{
    (void)MiniportDeviceContext; (void)ComponentIndex; (void)RequestedComponentState;
    /* Exact match to qcdxkm8480.sys (0x1407163d0): returns STATUS_NOT_SUPPORTED */
    return STATUS_NOT_SUPPORTED;
}

static NTSTATUS DdiRenderGdi(PVOID hContext, PVOID pRenderGdi)
{
    (void)hContext;
    if (!pRenderGdi) return STATUS_INVALID_PARAMETER;
    return STATUS_SUCCESS;
}

/* WDDM 2.2 Multi-Plane Overlay & Post-Composition Caps DDIs
 * Exact struct offsets verified against Microsoft d3dkmddi.h & qcdxkm8480.sys (0x140726be0 / 0x140726d40):
 * - DXGKARG_GETMULTIPLANEOVERLAYCAPS: +0x00 VidPnSourceId, +0x04 MaxPlanes, +0x08 MaxRGBPlanes,
 *   +0x0C MaxYUVPlanes, +0x10 OverlayCaps, +0x14 MaxStretchFactor, +0x18 MaxShrinkFactor
 * - DXGKARG_GETPOSTCOMPOSITIONCAPS: +0x00 VidPnSourceId, +0x04 MaxStretchFactor, +0x08 MaxShrinkFactor */
static NTSTATUS DdiGetMultiPlaneOverlayCaps(PVOID MiniportDeviceContext, PVOID pArgs)
{
    if (!MiniportDeviceContext || !pArgs) return STATUS_INVALID_PARAMETER;
    uint8_t *arg = (uint8_t *)pArgs;
    *(uint32_t *)(arg + 0x04u) = 1u;    /* MaxPlanes = 1 (single primary plane) */
    *(uint32_t *)(arg + 0x08u) = 1u;    /* MaxRGBPlanes = 1 */
    *(uint32_t *)(arg + 0x0Cu) = 0u;    /* MaxYUVPlanes = 0 */
    *(uint32_t *)(arg + 0x10u) = 0u;    /* OverlayCaps = 0 */
    *(float    *)(arg + 0x14u) = 1.0f;  /* MaxStretchFactor */
    *(float    *)(arg + 0x18u) = 1.0f;  /* MaxShrinkFactor */
    static ULONG s_MpoCapsCnt = 0u;
    s_MpoCapsCnt++;
    if (s_MpoCapsCnt <= 2u) GpuWriteDebugDword(L"MpoCapsCalled", s_MpoCapsCnt);
    return STATUS_SUCCESS;
}

static NTSTATUS DdiGetPostCompositionCaps(PVOID MiniportDeviceContext, PVOID pArgs)
{
    if (!MiniportDeviceContext || !pArgs) return STATUS_INVALID_PARAMETER;
    uint8_t *arg = (uint8_t *)pArgs;
    *(float *)(arg + 0x04u) = 1.0f;     /* MaxStretchFactor */
    *(float *)(arg + 0x08u) = 1.0f;     /* MaxShrinkFactor */
    return STATUS_SUCCESS;
}

/* DXGKARG_CHECKMULTIPLANEOVERLAYSUPPORT / SUPPORT2 (verified against qcdxkm8480.sys 0x140729a20 / 0x140729eb0):
 * +0x00 PlaneCount, +0x08 pPlanes, +0x10 Supported (BOOL), +0x14 ReturnInfo */
static NTSTATUS DdiCheckMpoSupport12(PVOID MiniportDeviceContext, PVOID pArgs)
{
    if (!MiniportDeviceContext || !pArgs) return STATUS_INVALID_PARAMETER;
    uint8_t *arg = (uint8_t *)pArgs;
    *(uint32_t *)(arg + 0x10u) = 0u;    /* Supported = FALSE (stay on single-plane primary path) */
    *(uint32_t *)(arg + 0x14u) = 0u;    /* ReturnInfo = 0 */
    return STATUS_SUCCESS;
}

/* DXGKARG_CHECKMULTIPLANEOVERLAYSUPPORT3 (verified against qcdxkm8480.sys 0x14072a330):
 * +0x00 PlaneCount, +0x08 ppPlanes, +0x10 PostCompositionCount, +0x18 ppPostComposition,
 * +0x20 Supported (BOOL), +0x24 ReturnInfo */
static NTSTATUS DdiCheckMpoSupport3(PVOID MiniportDeviceContext, PVOID pArgs)
{
    if (!MiniportDeviceContext || !pArgs) return STATUS_INVALID_PARAMETER;
    uint8_t *arg = (uint8_t *)pArgs;
    *(uint32_t *)(arg + 0x20u) = 0u;    /* Supported = FALSE */
    *(uint32_t *)(arg + 0x24u) = 0u;    /* ReturnInfo = 0 */
    static ULONG s_Chk3 = 0u;
    s_Chk3++;
    if (s_Chk3 <= 2u) GpuWriteDebugDword(L"CheckMpo3Called", s_Chk3);
    return STATUS_SUCCESS;
}

static NTSTATUS DdiSetVidPnSourceAddressWithMpo12(PVOID MiniportDeviceContext, PVOID pArgs)
{
    if (!MiniportDeviceContext || !pArgs) return STATUS_INVALID_PARAMETER;
    static ULONG s_Mpo12 = 0u;
    s_Mpo12++;
    if (s_Mpo12 <= 4u) GpuWriteDebugDword(L"Mpo12FlipCount", s_Mpo12);
    return STATUS_SUCCESS;
}

/* DXGKARG_SETVIDPNSOURCEADDRESSWITHMULTIPLANEOVERLAY3 (verified against qcdxkm8480.sys 0x14000d4c0..0x14000d674):
 * +0x00 VidPnSourceId, +0x04 InputFlags, +0x08 OutputFlags, +0x0C PlaneCount, +0x10 ppPlanes
 * DXGK_MULTIPLANE_OVERLAY_PLANE3:
 * +0x00 LayerIndex, +0x08 PresentId, +0x10 InputFlags (bit0=Enabled), +0x14 OutputFlags,
 * +0x1C ContextCount, +0x20 ppContextData -> DXGK_PRIMARYCONTEXTDATA (+0x08 hAllocation, +0x10 SegmentId, +0x18 SegmentAddress) */
static NTSTATUS DdiSetVidPnSourceAddressWithMpo3(PVOID MiniportDeviceContext, PVOID pArgs)
{
    PHAOTIAN_GPU_ADAPTER ad = (PHAOTIAN_GPU_ADAPTER)MiniportDeviceContext;
    if (!ad || !pArgs) return STATUS_INVALID_PARAMETER;
    uint8_t *arg = (uint8_t *)pArgs;
    *(uint32_t *)(arg + 0x08u) = 0u;    /* OutputFlags = 0 */
    ULONG planeCount = *(const uint32_t *)(arg + 0x0Cu);
    uint8_t **ppPlanes = *(uint8_t ***)(arg + 0x10u);

    static ULONG s_Mpo3Cnt = 0u;
    s_Mpo3Cnt++;
    if (s_Mpo3Cnt <= 4u || s_Mpo3Cnt == 60u) {
        GpuWriteDebugDword(L"Mpo3FlipCount", s_Mpo3Cnt);
    }

    if (ppPlanes && IsValidKernelPtr(ppPlanes) && planeCount > 0u && planeCount <= 16u) {
        for (ULONG i = 0; i < planeCount; i++) {
            uint8_t *pl = ppPlanes[i];
            if (!pl || !IsValidKernelPtr(pl)) continue;
            *(uint32_t *)(pl + 0x14u) = 0u; /* Plane OutputFlags = 0 */
            uint32_t plInFlags = *(const uint32_t *)(pl + 0x10u);
            if (!(plInFlags & 1u)) continue; /* Plane disabled */
            uint32_t ctxCnt = *(const uint32_t *)(pl + 0x1Cu);
            uint8_t **ppCtx = *(uint8_t ***)(pl + 0x20u);
            if (ctxCnt >= 1u && ppCtx && IsValidKernelPtr(ppCtx) && ppCtx[0] && IsValidKernelPtr(ppCtx[0])) {
                uint8_t *ctxData = ppCtx[0];
                PHAOTIAN_GPU_ALLOC alloc = *(PHAOTIAN_GPU_ALLOC *)(ctxData + 0x08u);
                ULONG seg = *(const uint32_t *)(ctxData + 0x10u);
                uint64_t addr = *(const uint64_t *)(ctxData + 0x18u);
                uint64_t fbPa = ad->FbPhys.QuadPart ? (uint64_t)ad->FbPhys.QuadPart : HAOTIAN_GOP_FB_PHYS;
                if (seg == 2u) {
                    uint64_t phys = (addr >= fbPa) ? addr : (fbPa + addr);
                    ad->CurrentScanoutPa = phys;
                    if (phys > fbPa) {
                        uint64_t off = phys - fbPa;
                        if (off + (uint64_t)ad->FbSize <= (uint64_t)ad->FbMapSize) {
                            ad->PendingFlipOffset = (ULONG)off;
                            KeSetEvent(&ad->FlipEvent, 0, FALSE);
                        }
                    }
                } else if (!ad->EscPresentActive && ad->FbVa &&
                           IsValidKernelPtr(alloc) && alloc->Magic == HTN_ALLOC_MAGIC) {
                    const UCHAR *srcBase = AllocGetCachedSysVa(alloc);
                    if (srcBase) {
                        ULONG fbW = ad->FbWidth  ? ad->FbWidth  : HAOTIAN_GOP_WIDTH;
                        ULONG fbH = ad->FbHeight ? ad->FbHeight : HAOTIAN_GOP_HEIGHT;
                        ULONG fbS = ad->FbStride ? ad->FbStride : (fbW * 4u);
                        ULONG sW  = alloc->Width  ? alloc->Width  : fbW;
                        ULONG sH  = alloc->Height ? alloc->Height : fbH;
                        ULONG sS  = alloc->Pitch  ? alloc->Pitch  : (sW * 4u);
                        PresentBlitRect(ad->FbVa, fbW, fbH, fbS, srcBase, sW, sH, sS,
                                        0, 0, (int32_t)fbW, (int32_t)fbH, 0, 0, 0, 0);
                        ad->LastPresentQpc = KeQueryPerformanceCounter(NULL).QuadPart;
                        ad->PresentsCount++;
                    }
                }
            }
        }
    }
    ad->SetSrcAddrCount++;
    return STATUS_SUCCESS;
}

static NTSTATUS DdiSetVideoProtectedRegion(PVOID MiniportDeviceContext, PVOID pArgs)
{
    (void)MiniportDeviceContext; (void)pArgs;
    return STATUS_SUCCESS;
}

/* =========================================================================
 * DriverEntry: Register as Official Full WDDM 2.0 Global GPU (Display + 3D + Video)
 * via \Device\DxgKrnl IOCTL 0x0023003F -> DxgkInitialize
 * ========================================================================= */
NTSTATUS DriverEntry(PVOID DriverObject, PUNICODE_STRING RegistryPath)
{
    UNICODE_STRING dxgName;
    PVOID fileObj = NULL;
    PVOID devObj = NULL;
    KEVENT evt;
    IO_STATUS_BLOCK iosb;
    PFN_DXGK_INITIALIZE pfnDxgkInit = NULL;
    DRIVER_INITIALIZATION_DATA initData;
    NTSTATUS st;

    GpuWriteDebugDword(L"DriverEntryHit", 1u);
    GpuWriteDebugDword(L"GpuBuildRev", 202612104u);
    /* Synchronously capture UEFI HaotianPcieInitDxe ramoops diagnostics (0xA353FE00) */
    DumpUefiPcieDiag();

    RtlInitUnicodeString(&dxgName, L"\\Device\\DxgKrnl");
    st = IoGetDeviceObjectPointer(&dxgName, GENERIC_READ, &fileObj, &devObj);
    if (!NT_SUCCESS(st) || !devObj) {
        GpuWriteDebugDword(L"DxgKrnlOpenErr", (ULONG)st);
        return st;
    }

    /* Match official Microsoft displib.lib (verified in qcdxkm850.sys & qcdxkm8480.sys):
     * Try Win8/10/11 IOCTL_VIDEO_DXGK_INITIALIZE_V2 (0x00230047) first, falling back to
     * legacy IOCTL_VIDEO_DXGK_INITIALIZE (0x0023003F) only if STATUS_INVALID_DEVICE_REQUEST. */
    ULONG ioctlCode = IOCTL_VIDEO_DXGK_INITIALIZE_V2;
    for (ULONG attempt = 0u; attempt < 2u; attempt++) {
        KeInitializeEvent(&evt, NotificationEvent, FALSE);
        GpuMemZero(&iosb, sizeof(iosb));
        pfnDxgkInit = NULL;
        PVOID irp = IoBuildDeviceIoControlRequest(
            ioctlCode, devObj,
            NULL, 0u,
            &pfnDxgkInit, sizeof(pfnDxgkInit),
            TRUE, &evt, &iosb);
        if (!irp) {
            if (fileObj) ObfDereferenceObject(fileObj);
            GpuWriteDebugDword(L"DxgKrnlIrpErr", 1u);
            return STATUS_INSUFFICIENT_RESOURCES;
        }
        st = IofCallDriver(devObj, irp);
        if (st == STATUS_PENDING) {
            KeWaitForSingleObject(&evt, Executive, KernelMode, FALSE, NULL);
            st = iosb.Status;
        }
        if (st == STATUS_INVALID_DEVICE_REQUEST && ioctlCode == IOCTL_VIDEO_DXGK_INITIALIZE_V2) {
            ioctlCode = IOCTL_VIDEO_DXGK_INITIALIZE;
            continue;
        }
        break;
    }
    g_DxgkFileObj = fileObj;
    GpuWriteDebugDword(L"DxgkIoctlUsed", ioctlCode);

    if (!NT_SUCCESS(st) || !pfnDxgkInit) {
        if (g_DxgkFileObj) {
            ObfDereferenceObject(g_DxgkFileObj);
            g_DxgkFileObj = NULL;
        }
        GpuWriteDebugDword(L"DxgKrnlIoctlErr", (ULONG)st);
        return NT_SUCCESS(st) ? STATUS_UNSUCCESSFUL : st;
    }

    GpuMemZero(&initData, sizeof(initData));
    initData.Version = DXGKDDI_INTERFACE_VERSION_WDDM2_7; /* 0xC004 (WDDM 2.7) */

    initData.DxgkDdiAddDevice                             = (PVOID)DdiAddDevice;
    initData.DxgkDdiStartDevice                           = (PVOID)DdiStartDevice;
    initData.DxgkDdiStopDevice                            = (PVOID)DdiStopDevice;
    initData.DxgkDdiRemoveDevice                          = (PVOID)DdiRemoveDevice;
    initData.DxgkDdiDispatchIoRequest                     = (PVOID)DdiDispatchIoRequest;
    initData.DxgkDdiInterruptRoutine                      = (PVOID)DdiInterruptRoutine;
    initData.DxgkDdiDpcRoutine                            = (PVOID)DdiDpcRoutine;
    initData.DxgkDdiQueryChildRelations                   = (PVOID)DdiQueryChildRelations;
    initData.DxgkDdiQueryChildStatus                      = (PVOID)DdiQueryChildStatus;
    initData.DxgkDdiQueryDeviceDescriptor                 = (PVOID)DdiQueryDeviceDescriptor;
    initData.DxgkDdiSetPowerState                         = (PVOID)DdiSetPowerState;
    initData.DxgkDdiNotifyAcpiEvent                       = (PVOID)DdiNotifyAcpiEvent;
    initData.DxgkDdiResetDevice                           = (PVOID)DdiResetDevice;
    initData.DxgkDdiUnload                                = (PVOID)DdiUnload;
    initData.DxgkDdiQueryInterface                        = (PVOID)DdiQueryInterface;
    initData.DxgkDdiControlEtwLogging                     = (PVOID)DdiControlEtwLogging;
    initData.DxgkDdiQueryAdapterInfo                      = (PVOID)DdiQueryAdapterInfo;
    initData.DxgkDdiCreateDevice                          = (PVOID)DdiCreateDevice;
    initData.DxgkDdiCreateAllocation                      = (PVOID)DdiCreateAllocation;
    initData.DxgkDdiDestroyAllocation                     = (PVOID)DdiDestroyAllocation;
    initData.DxgkDdiDescribeAllocation                    = (PVOID)DdiDescribeAllocation;
    initData.DxgkDdiGetStandardAllocationDriverData       = (PVOID)DdiGetStandardAllocationDriverData;
    initData.DxgkDdiAcquireSwizzlingRange                 = (PVOID)DdiStubSuccess;
    initData.DxgkDdiReleaseSwizzlingRange                 = (PVOID)DdiStubSuccess;
    initData.DxgkDdiPatch                                 = (PVOID)DdiPatch;
    initData.DxgkDdiSubmitCommand                         = (PVOID)DdiSubmitCommand;
    initData.DxgkDdiPreemptCommand                        = (PVOID)DdiPreemptCommand;
    initData.DxgkDdiBuildPagingBuffer                     = (PVOID)DdiBuildPagingBuffer;
    initData.DxgkDdiSetPalette                            = (PVOID)DdiSetPalette;
    initData.DxgkDdiSetPointerPosition                    = (PVOID)DdiSetPointerPosition;
    initData.DxgkDdiSetPointerShape                       = (PVOID)DdiSetPointerShape;
    initData.DxgkDdiResetFromTimeout                      = (PVOID)DdiResetFromTimeout;
    initData.DxgkDdiRestartFromTimeout                    = (PVOID)DdiRestartFromTimeout;
    initData.DxgkDdiEscape                                = (PVOID)DdiEscape;
    initData.DxgkDdiCollectDbgInfo                        = (PVOID)DdiCollectDbgInfo;
    initData.DxgkDdiQueryCurrentFence                     = (PVOID)DdiQueryCurrentFence;
    initData.DxgkDdiIsSupportedVidPn                      = (PVOID)HaotianDispIsSupportedVidPn;
    initData.DxgkDdiRecommendFunctionalVidPn              = (PVOID)HaotianDispRecommendFunctionalVidPn;
    initData.DxgkDdiEnumVidPnCofuncModality               = (PVOID)HaotianDispEnumVidPnCofuncModality;
    initData.DxgkDdiSetVidPnSourceAddress                 = (PVOID)DdiSetVidPnSourceAddress;
    initData.DxgkDdiSetVidPnSourceVisibility              = (PVOID)DdiSetVidPnSourceVisibility;
    initData.DxgkDdiCommitVidPn                           = (PVOID)HaotianDispCommitVidPn;
    initData.DxgkDdiUpdateActiveVidPnPresentPath          = (PVOID)HaotianDispUpdateActiveVidPnPresentPath;
    initData.DxgkDdiRecommendMonitorModes                 = (PVOID)HaotianDispRecommendMonitorModes;
    initData.DxgkDdiRecommendVidPnTopology                = (PVOID)DdiRecommendVidPnTopology;
    initData.DxgkDdiGetScanLine                           = (PVOID)DdiGetScanLine;
    initData.DxgkDdiStopCapture                           = (PVOID)DdiStopCapture;
    initData.DxgkDdiControlInterrupt                      = (PVOID)DdiControlInterrupt;
    initData.DxgkDdiCreateOverlay                         = (PVOID)DdiStubSuccess;
    initData.DxgkDdiDestroyDevice                         = (PVOID)DdiDestroyDevice;
    initData.DxgkDdiOpenAllocation                        = (PVOID)DdiOpenAllocation;
    initData.DxgkDdiCloseAllocation                       = (PVOID)DdiCloseAllocation;
    initData.DxgkDdiRender                                = (PVOID)DdiRender;
    initData.DxgkDdiPresent                               = (PVOID)DdiPresent;
    initData.DxgkDdiUpdateOverlay                         = (PVOID)DdiStubSuccess;
    initData.DxgkDdiFlipOverlay                           = (PVOID)DdiStubSuccess;
    initData.DxgkDdiDestroyOverlay                        = (PVOID)DdiStubSuccess;
    initData.DxgkDdiCreateContext                         = (PVOID)DdiCreateContext;
    initData.DxgkDdiDestroyContext                        = (PVOID)DdiDestroyContext;
    initData.DxgkDdiSetDisplayPrivateDriverFormat         = (PVOID)DdiSetDisplayPrivateDriverFormat;
    initData.DxgkDdiRenderKm                              = (PVOID)DdiRenderKm;
    initData.DxgkDdiQueryVidPnHWCapability                = (PVOID)HaotianDispQueryVidPnHWCapability;
    initData.DxgkDdiSetPowerComponentFState               = (PVOID)DdiSetPowerComponentFState;
    initData.DxgkDdiQueryDependentEngineGroup             = (PVOID)DdiQueryDependentEngineGroup;
    initData.DxgkDdiQueryEngineStatus                     = (PVOID)DdiQueryEngineStatus;
    initData.DxgkDdiResetEngine                           = (PVOID)DdiResetEngine;
    initData.DxgkDdiStopDeviceAndReleasePostDisplayOwnership = (PVOID)DdiStopDeviceAndReleasePostDisplayOwnership;
    initData.DxgkDdiSystemDisplayEnable                   = (PVOID)DdiSystemDisplayEnable;
    initData.DxgkDdiSystemDisplayWrite                    = (PVOID)DdiSystemDisplayWrite;
    /* +0x270 DxgkDdiCancelCommand intentionally NULL (matches qcdxkm850 & qcdxkm8480) */
    initData.DxgkDdiGetChildContainerId                   = (PVOID)DdiGetChildContainerId;
    initData.DxgkDdiPowerRuntimeControlRequest            = (PVOID)DdiPowerRuntimeControlRequest;
    initData.DxgkDdiSetVidPnSourceAddressWithMultiPlaneOverlay = (PVOID)DdiSetVidPnSourceAddressWithMpo12;
    initData.DxgkDdiGetNodeMetadata                       = (PVOID)DdiGetNodeMetadata;
    initData.DxgkDdiSetPowerPState                        = (PVOID)DdiSetPowerPState;
    initData.DxgkDdiControlInterrupt2                     = (PVOID)DdiControlInterrupt2;
    initData.DxgkDdiCheckMultiPlaneOverlaySupport         = (PVOID)DdiCheckMpoSupport12;
    initData.DxgkDdiCalibrateGpuClock                     = (PVOID)DdiCalibrateGpuClock;
    initData.DxgkDdiFormatHistoryBuffer                   = (PVOID)DdiFormatHistoryBuffer;
    initData.DxgkDdiRenderGdi                             = (PVOID)DdiRenderGdi;
    initData.DxgkDdiSubmitCommandVirtual                  = (PVOID)DdiSubmitCommandVirtual;
    initData.DxgkDdiSetRootPageTable                      = (PVOID)DdiSetRootPageTable;
    initData.DxgkDdiGetRootPageTableSize                  = (PVOID)DdiGetRootPageTableSize;
    initData.DxgkDdiCheckMultiPlaneOverlaySupport2        = (PVOID)DdiCheckMpoSupport12;
    initData.DxgkDdiCreateProcess                         = (PVOID)DdiCreateProcess;
    initData.DxgkDdiDestroyProcess                        = (PVOID)DdiDestroyProcess;
    initData.DxgkDdiSetVidPnSourceAddressWithMultiPlaneOverlay2 = (PVOID)DdiSetVidPnSourceAddressWithMpo12;
    initData.DxgkDdiPowerRuntimeSetDeviceHandle           = (PVOID)DdiPowerRuntimeSetDeviceHandle;
    initData.DxgkDdiSetStablePowerState                   = (PVOID)DdiSetStablePowerState;
    initData.DxgkDdiSetVideoProtectedRegion               = (PVOID)DdiSetVideoProtectedRegion;
    /* WDDM 2.1 .. WDDM 2.7 DDIs (verified 100% against Microsoft dispmprt.h & qcdxkm850/8480):
     * - +0x228 Reserved MUST remain NULL
     * - +0x290 DxgkDdiNotifySurpriseRemoval remains NULL (matches qcdxkm850 & qcdxkm8480)
     * - +0x360 DxgkDdiControlModeBehavior remains NULL (matches qcdxkm850 & qcdxkm8480) */
    initData.DxgkDdiCheckMultiPlaneOverlaySupport3        = (PVOID)DdiCheckMpoSupport3;
    initData.DxgkDdiSetVidPnSourceAddressWithMultiPlaneOverlay3 = (PVOID)DdiSetVidPnSourceAddressWithMpo3;
    initData.DxgkDdiValidateUpdateAllocationProperty      = (PVOID)DdiStubSuccess;
    initData.DxgkDdiUpdateMonitorLinkInfo                 = (PVOID)DdiUpdateMonitorLinkInfo;
    initData.DxgkDdiCreatePeriodicFrameNotification       = (PVOID)DdiCreatePeriodicFrameNotification;
    initData.DxgkDdiDestroyPeriodicFrameNotification      = (PVOID)DdiDestroyPeriodicFrameNotification;
    initData.DxgkDdiSetTimingsFromVidPn                   = (PVOID)HaotianDispSetTimingsFromVidPn;
    initData.DxgkDdiSetTargetGamma                        = (PVOID)DdiStubSuccess;
    initData.DxgkDdiSetTargetContentType                  = (PVOID)DdiStubSuccess;
    initData.DxgkDdiSetTargetAnalogCopyProtection         = (PVOID)DdiStubSuccess;
    initData.DxgkDdiSetTargetAdjustedColorimetry          = (PVOID)DdiStubSuccess;
    initData.DxgkDdiDisplayDetectControl                  = (PVOID)DdiDisplayDetectControl;
    initData.DxgkDdiQueryConnectionChange                 = (PVOID)DdiQueryConnectionChange;
    initData.DxgkDdiExchangePreStartInfo                  = (PVOID)DdiExchangePreStartInfo;
    initData.DxgkDdiGetMultiPlaneOverlayCaps              = (PVOID)DdiGetMultiPlaneOverlayCaps;
    initData.DxgkDdiGetPostCompositionCaps                = (PVOID)DdiGetPostCompositionCaps;
    initData.DxgkDdiCreateProtectedSession                = (PVOID)DdiStubUnsuccessful;
    initData.DxgkDdiDestroyProtectedSession               = (PVOID)DdiStubUnsuccessful;
    initData.DxgkDdiSetVirtualMachineData                 = (PVOID)DdiStubSuccess;
    initData.DxgkDdiValidateSubmitCommand                 = (PVOID)DdiStubSuccess;
    initData.DxgkDdiSetTargetAdjustedColorimetry2         = (PVOID)DdiStubSuccess;
    initData.DxgkDdiSetTrackedWorkloadPowerLevel          = (PVOID)DdiStubSuccess;
    initData.DxgkDdiCollectDiagnosticInfo                 = (PVOID)DdiCollectDiagnosticInfo;
    initData.DxgkDdiControlInterrupt3                     = (PVOID)DdiControlInterrupt3;

    st = pfnDxgkInit(DriverObject, RegistryPath, &initData);
    if (!NT_SUCCESS(st) && g_DxgkFileObj) {
        ObfDereferenceObject(g_DxgkFileObj);
        g_DxgkFileObj = NULL;
    }
    GpuWriteDebugDword(L"DxgkInitStatus", (ULONG)st);
    return st;
}
