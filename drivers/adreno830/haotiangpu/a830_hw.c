/* SPDX-License-Identifier: BSD-2-Clause-Patent
 *
 * a830_hw.c - Qualcomm Adreno 830v2 (0x44050001) Hardware Bring-Up, GMU, SMMU,
 *             PM4 Command Ringbuffer & Escape Engine for Xiaomi 15 Pro (SM8750).
 *
 * Hardware register tables and power/clock sequences verified from:
 *  - Linux upstream SM8750 GPU patches (0012, 0013, 0018)
 *  - Device vendor_ramdisk/gpucc-sun.ko & gcc-sun.ko
 *  - Mesa 27.0 a6xx.xml / a6xx_gmu.xml / a6xx_enums.xml
 *  - Device live_cmd_db.txt (RPMh ARC/BCM) & gen80000_{gmu,sqe,aqe} blobs
 */

#include "haotiangpu.h"

/* =========================================================================
 * Basic Freestanding Helpers & Telemetry
 * ========================================================================= */
void GpuMemZero(void *dst, SIZE_T len)
{
    volatile uint8_t *p = (volatile uint8_t *)dst;
    while (len--) *p++ = 0;
}

void GpuMemCopy(void *dst, const void *src, SIZE_T len)
{
    uint8_t *d = (uint8_t *)dst;
    const uint8_t *s = (const uint8_t *)src;
    while (len--) *d++ = *s++;
}

void GpuSleepMs(ULONG ms)
{
    LARGE_INTEGER interval;
    interval.QuadPart = -(LONGLONG)ms * 10000LL;
    KeDelayExecutionThread(KernelMode, FALSE, &interval);
}

static inline void GpuBarrier(void)
{
    __asm__ __volatile__("dsb sy" ::: "memory");
}

static inline uint32_t MmioRd32(volatile uint8_t *base, uint32_t off)
{
    uint32_t v = *(volatile uint32_t *)(base + off);
    __asm__ __volatile__("dsb ld" ::: "memory");
    return v;
}

static inline void MmioWr32(volatile uint8_t *base, uint32_t off, uint32_t val)
{
    __asm__ __volatile__("dsb st" ::: "memory");
    *(volatile uint32_t *)(base + off) = val;
    __asm__ __volatile__("dsb sy" ::: "memory");
}

static inline uint32_t GpuRegRd(PHAOTIAN_GPU_ADAPTER ad, uint32_t reg)
{
    return MmioRd32(ad->GpuVa, reg << 2);
}

static inline void GpuRegWr(PHAOTIAN_GPU_ADAPTER ad, uint32_t reg, uint32_t val)
{
    MmioWr32(ad->GpuVa, reg << 2, val);
}

#ifndef A830_ENABLE_GMU_BRINGUP
#define A830_ENABLE_GMU_BRINGUP 0
#endif

#if A830_ENABLE_GMU_BRINGUP
static inline void GpuRegWr64(PHAOTIAN_GPU_ADAPTER ad, uint32_t reg, uint64_t val)
{
    GpuRegWr(ad, reg, (uint32_t)(val & 0xFFFFFFFFULL));
    GpuRegWr(ad, reg + 1u, (uint32_t)(val >> 32));
}
#endif

void GpuWriteDebugDword(const WCHAR *name, ULONG val)
{
    UNICODE_STRING keyPath, valName;
    OBJECT_ATTRIBUTES oa;
    HANDLE hKey = NULL;
    ULONG disp = 0;

    RtlInitUnicodeString(&keyPath,
        L"\\Registry\\Machine\\SYSTEM\\CurrentControlSet\\Services\\haotiangpu\\Debug");
    oa.Length = sizeof(oa);
    oa.RootDirectory = NULL;
    oa.ObjectName = &keyPath;
    oa.Attributes = OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE;
    oa.SecurityDescriptor = NULL;
    oa.SecurityQualityOfService = NULL;

    if (!NT_SUCCESS(ZwCreateKey(&hKey, KEY_ALL_ACCESS, &oa, 0, NULL,
                                REG_OPTION_NON_VOLATILE, &disp))) {
        return;
    }
    RtlInitUnicodeString(&valName, name);
    ZwSetValueKey(hKey, &valName, 0, REG_DWORD, &val, sizeof(val));
    ZwClose(hKey);
}

typedef struct _HTN_REG_KV {
    const WCHAR *Name;
    ULONG        Val;
} HTN_REG_KV;

static void GpuWriteDebugBatch(const HTN_REG_KV *items, ULONG count)
{
    if (!items || count == 0u) return;
    UNICODE_STRING keyPath, valName;
    OBJECT_ATTRIBUTES oa;
    HANDLE hKey = NULL;
    ULONG disp = 0;

    RtlInitUnicodeString(&keyPath,
        L"\\Registry\\Machine\\SYSTEM\\CurrentControlSet\\Services\\haotiangpu\\Debug");
    oa.Length = sizeof(oa);
    oa.RootDirectory = NULL;
    oa.ObjectName = &keyPath;
    oa.Attributes = OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE;
    oa.SecurityDescriptor = NULL;
    oa.SecurityQualityOfService = NULL;

    if (!NT_SUCCESS(ZwCreateKey(&hKey, KEY_ALL_ACCESS, &oa, 0, NULL,
                                REG_OPTION_NON_VOLATILE, &disp))) {
        return;
    }
    for (ULONG i = 0u; i < count; i++) {
        RtlInitUnicodeString(&valName, items[i].Name);
        ZwSetValueKey(hKey, &valName, 0, REG_DWORD, (PVOID)&items[i].Val, sizeof(ULONG));
    }
    ZwClose(hKey);
}

void GpuFlushTelemetry(PHAOTIAN_GPU_ADAPTER ad)
{
    if (!ad) return;
    GpuWriteDebugDword(L"InitStage", ad->InitStage);
    GpuWriteDebugDword(L"RpmhOkMask", ad->RpmhOkMask);
    GpuWriteDebugDword(L"SpeedBin", ad->SpeedBin);
    GpuWriteDebugDword(L"GccClkMask", ad->GccClkMask);
    GpuWriteDebugDword(L"CxGdscVal", ad->CxGdscVal);
    GpuWriteDebugDword(L"GxGdscVal", ad->GxGdscVal);
    GpuWriteDebugDword(L"GpuccClkMask", ad->GpuccClkMask);
    GpuWriteDebugDword(L"SmmuIdr0", ad->SmmuIdr0);
    GpuWriteDebugDword(L"SmmuIdr1", ad->SmmuIdr1);
    GpuWriteDebugDword(L"RbbmChipId", ad->RbbmChipId);
    GpuWriteDebugDword(L"RbbmStatus", ad->RbbmStatus);
    GpuWriteDebugDword(L"SmmuOk", ad->SmmuOk);
    GpuWriteDebugDword(L"GmuFwInitResult", ad->GmuFwInitResult);
    GpuWriteDebugDword(L"GmuBootOk", ad->GmuBootOk);
    GpuWriteDebugDword(L"GmuBootErr", ad->GmuBootErr);
    GpuWriteDebugDword(L"SqeBootOk", ad->SqeBootOk);
    GpuWriteDebugDword(L"SelfTestOk", ad->SelfTestOk);
    GpuWriteDebugDword(L"SubmitsCount", ad->SubmitsCount);
    GpuWriteDebugDword(L"EscapesCount", ad->EscapesCount);
    GpuWriteDebugDword(L"PresentsCount", ad->PresentsCount);
    GpuWriteDebugDword(L"IrqCount", ad->IrqCount);
    GpuWriteDebugDword(L"CompletedFence", ad->CompletedFence);
}

/* =========================================================================
 * DMA Allocation & Firmware File Loader
 * ========================================================================= */
static BOOLEAN GpuAllocDma(HAOTIAN_GPU_DMA *dma, ULONG size, ULONG cacheType)
{
    PHYSICAL_ADDRESS lo, hi, bnd;
    ULONG aligned = (size + 4095u) & ~4095u;
    lo.QuadPart = 0;
    hi.QuadPart = 0xFFFFFFFFFFFFFFFFLL;
    bnd.QuadPart = 0;

    GpuMemZero(dma, sizeof(*dma));
    dma->Va = MmAllocateContiguousMemorySpecifyCache(aligned, lo, hi, bnd, cacheType);
    if (!dma->Va) return FALSE;
    GpuMemZero(dma->Va, aligned);
    dma->Pa = MmGetPhysicalAddress(dma->Va);
    dma->Size = aligned;
    return TRUE;
}

static void GpuFreeDma(HAOTIAN_GPU_DMA *dma)
{
    if (dma->Mdl) {
        IoFreeMdl(dma->Mdl);
        dma->Mdl = NULL;
    }
    if (dma->Va) {
        MmFreeContiguousMemory(dma->Va);
        dma->Va = NULL;
    }
    dma->Pa.QuadPart = 0;
    dma->Size = 0;
}

static BOOLEAN GpuLoadFirmwareFile(const WCHAR *path, uint8_t **outBuf, ULONG *outSize)
{
    UNICODE_STRING uPath;
    OBJECT_ATTRIBUTES oa;
    IO_STATUS_BLOCK iosb;
    HANDLE hFile = NULL;
    FILE_STANDARD_INFORMATION fsi;
    LARGE_INTEGER offset;
    uint8_t *buf;
    NTSTATUS st;

    *outBuf = NULL;
    *outSize = 0;

    RtlInitUnicodeString(&uPath, path);
    oa.Length = sizeof(oa);
    oa.RootDirectory = NULL;
    oa.ObjectName = &uPath;
    oa.Attributes = OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE;
    oa.SecurityDescriptor = NULL;
    oa.SecurityQualityOfService = NULL;

    st = ZwCreateFile(&hFile, GENERIC_READ | FILE_READ_DATA, &oa, &iosb, NULL,
                      0, FILE_SHARE_READ, FILE_OPEN,
                      FILE_SYNCHRONOUS_IO_NONALERT | FILE_NON_DIRECTORY_FILE,
                      NULL, 0);
    if (!NT_SUCCESS(st)) return FALSE;

    GpuMemZero(&fsi, sizeof(fsi));
    st = ZwQueryInformationFile(hFile, &iosb, &fsi, sizeof(fsi), FileStandardInformation);
    if (!NT_SUCCESS(st) || fsi.EndOfFile.QuadPart <= 0 ||
        fsi.EndOfFile.QuadPart > (16LL * 1024LL * 1024LL)) {
        ZwClose(hFile);
        return FALSE;
    }

    ULONG sz = (ULONG)fsi.EndOfFile.QuadPart;
    buf = (uint8_t *)ExAllocatePool2(POOL_FLAG_NON_PAGED, sz, 0x57464748u); /* 'HGFW' */
    if (!buf) {
        ZwClose(hFile);
        return FALSE;
    }

    offset.QuadPart = 0;
    st = ZwReadFile(hFile, NULL, NULL, NULL, &iosb, buf, sz, &offset, NULL);
    ZwClose(hFile);
    if (!NT_SUCCESS(st) || iosb.Information < sz) {
        ExFreePoolWithTag(buf, 0x57464748u);
        return FALSE;
    }

    *outBuf = buf;
    *outSize = sz;
    return TRUE;
}

/* =========================================================================
 * Stage 1: RPMh ARC / BCM Votes via APPS_RSC_DRV2 (0x16520000, Active TCS 3)
 * ========================================================================= */
#define RSC_DRV_IRQ_ENABLE       0x0D00u
#define RSC_DRV_IRQ_CLEAR        0x0D08u
#define RSC_TCS_DISTANCE         0x02A0u
#define RSC_ACTIVE_TCS_ID        3u
#define RSC_TCS_WAIT_CMPL(t)     (0x0D20u + (t) * RSC_TCS_DISTANCE)
#define RSC_TCS_CONTROL(t)       (0x0D24u + (t) * RSC_TCS_DISTANCE)
#define RSC_TCS_STATUS(t)        (0x0D28u + (t) * RSC_TCS_DISTANCE)
#define RSC_TCS_CMD_ENABLE(t)    (0x0D2Cu + (t) * RSC_TCS_DISTANCE)
#define RSC_TCS_CMD_MSGID(t, c)  (0x0D34u + (t) * RSC_TCS_DISTANCE + (c) * 0x18u)
#define RSC_TCS_CMD_ADDR(t, c)   (0x0D38u + (t) * RSC_TCS_DISTANCE + (c) * 0x18u)
#define RSC_TCS_CMD_DATA(t, c)   (0x0D3Cu + (t) * RSC_TCS_DISTANCE + (c) * 0x18u)
#define RSC_CTL_AMC_MODE_EN      (1u << 16)
#define RSC_CTL_AMC_MODE_TRIG    (1u << 24)
#define RSC_MSGID_WRITE_RESP_8B  0x00010108u

static BOOLEAN RpmhWriteSingle(PHAOTIAN_GPU_ADAPTER ad, uint32_t addr, uint32_t data)
{
    uint32_t tcs = RSC_ACTIVE_TCS_ID;
    uint32_t to;
    BOOLEAN ok = FALSE;

    if (!ad->RscVa) return FALSE;
    KIRQL irql = KeAcquireSpinLockRaiseToDpc(&ad->RpmhLock);
    uint32_t origIrqEn = MmioRd32(ad->RscVa, RSC_DRV_IRQ_ENABLE);
    MmioWr32(ad->RscVa, RSC_DRV_IRQ_ENABLE, origIrqEn & ~(1u << tcs));

    for (to = 0; to < 5000u; to++) {
        if ((MmioRd32(ad->RscVa, RSC_TCS_STATUS(tcs)) & 1u) != 0u) break;
        KeStallExecutionProcessor(2);
    }
    if (to >= 5000u) goto out;

    MmioWr32(ad->RscVa, RSC_DRV_IRQ_CLEAR, 1u << tcs);
    MmioWr32(ad->RscVa, RSC_TCS_CMD_ENABLE(tcs), 0u);
    MmioWr32(ad->RscVa, RSC_TCS_WAIT_CMPL(tcs), 1u);
    MmioWr32(ad->RscVa, RSC_TCS_CMD_MSGID(tcs, 0), RSC_MSGID_WRITE_RESP_8B);
    MmioWr32(ad->RscVa, RSC_TCS_CMD_ADDR(tcs, 0), addr);
    MmioWr32(ad->RscVa, RSC_TCS_CMD_DATA(tcs, 0), data);
    MmioWr32(ad->RscVa, RSC_TCS_CMD_ENABLE(tcs), 1u);

    uint32_t ctl = MmioRd32(ad->RscVa, RSC_TCS_CONTROL(tcs));
    ctl |= RSC_CTL_AMC_MODE_EN;
    MmioWr32(ad->RscVa, RSC_TCS_CONTROL(tcs), ctl);
    ctl &= ~RSC_CTL_AMC_MODE_TRIG;
    MmioWr32(ad->RscVa, RSC_TCS_CONTROL(tcs), ctl);
    ctl |= RSC_CTL_AMC_MODE_TRIG;
    MmioWr32(ad->RscVa, RSC_TCS_CONTROL(tcs), ctl);

    for (to = 0; to < 5000u; to++) {
        if ((MmioRd32(ad->RscVa, RSC_TCS_STATUS(tcs)) & 1u) != 0u) {
            MmioWr32(ad->RscVa, RSC_DRV_IRQ_CLEAR, 1u << tcs);
            ok = TRUE;
            break;
        }
        KeStallExecutionProcessor(2);
    }

out:
    MmioWr32(ad->RscVa, RSC_DRV_IRQ_ENABLE, origIrqEn);
    KeReleaseSpinLock(&ad->RpmhLock, irql);
    return ok;
}

static void A830ReleaseGpuOnlyRails(PHAOTIAN_GPU_ADAPTER ad)
{
    /* Release ONLY GPU-exclusive ARC rails (GFX/GMXC) to level 0 without touching
     * shared HLOS DRV2 resources (MX/CX/MC0/SH0/ACV) used by display/UFS/touch. */
    uint32_t relMask = 0u;
    if (RpmhWriteSingle(ad, RPMH_ARC_GFX_LVL,  0u)) relMask |= (1u << 0);
    if (RpmhWriteSingle(ad, RPMH_ARC_GMXC_LVL, 0u)) relMask |= (1u << 1);
    GpuWriteDebugDword(L"GpuRailRelMask", relMask);
}

#if A830_ENABLE_GMU_BRINGUP
static void DisableCbcr(volatile uint8_t *base, uint32_t cbcrOff)
{
    uint32_t v = MmioRd32(base, cbcrOff);
    v &= ~1u; /* Clear CLK_ENABLE */
    MmioWr32(base, cbcrOff, v);
}

static void A830DisableClocksAndGdscs(PHAOTIAN_GPU_ADAPTER ad)
{
    if (!ad || !ad->GpuVa) return;
    volatile uint8_t *gpucc = ad->GpuVa + A830_GPUCC_OFF;

    if (ad->GccClkMask & 1u) {
        if (ad->CxGdscVal & (1u << 31)) {
            static const uint32_t cxCbcrs[] = {
                GPU_CC_DPM_CBCR, GPU_CC_CX_ACCU_SHIFT_CBCR, GPU_CC_MEMNOC_GFX_CBCR,
                GPU_CC_CX_GMU_CBCR, GPU_CC_HUB_CX_INT_CBCR, GPU_CC_HUB_AON_CBCR,
                GPU_CC_CXO_CBCR, GPU_CC_AHB_CBCR, GPU_CC_HLOS1_VOTE_SMMU_CBCR
            };
            for (uint32_t i = 0u; i < sizeof(cxCbcrs) / sizeof(cxCbcrs[0]); i++) {
                DisableCbcr(gpucc, cxCbcrs[i]);
            }
            MmioWr32(gpucc, GPU_CC_CX_CLAMP_IO_CTRL, 1u);
            uint32_t gdsc = MmioRd32(gpucc, GPU_CC_CX_GDSCR);
            MmioWr32(gpucc, GPU_CC_CX_GDSCR, gdsc | 1u /* SW_COLLAPSE */);
            ad->CxGdscVal = MmioRd32(gpucc, GPU_CC_CX_GDSCR);
        }
        static const uint32_t probeCbcrs[] = {
            GPU_CC_PROBE_CBCR_90CC, GPU_CC_PROBE_CBCR_9004, GPU_CC_PROBE_CBCR_93A8,
            GPU_CC_PROBE_CBCR_9064, GPU_CC_PROBE_CBCR_9008, GPU_CC_PROBE_CBCR_93A4
        };
        for (uint32_t i = 0u; i < sizeof(probeCbcrs) / sizeof(probeCbcrs[0]); i++) {
            DisableCbcr(gpucc, probeCbcrs[i]);
        }
        ad->GpuccClkMask = 0u;
    }
    if (ad->GccGpuVa && ad->GccClkMask) {
        DisableCbcr(ad->GccGpuVa, GCC_DDRSS_GPU_AXI_CBCR);
        DisableCbcr(ad->GccGpuVa, GCC_GPU_GEMNOC_GFX_CBCR);
        DisableCbcr(ad->GccGpuVa, GCC_QMIP_GPU_AHB_CBCR);
        ad->GccClkMask = 0u;
    }
    if (ad->GccVote0Va) {
        uint32_t v = MmioRd32(ad->GccVote0Va, 0u);
        v &= ~(GCC_GPU_GPLL0_CLK_SRC_BIT | GCC_GPU_GPLL0_DIV_CLK_SRC_BIT);
        MmioWr32(ad->GccVote0Va, 0u, v);
    }
}

static void A830VoteRpmhPower(PHAOTIAN_GPU_ADAPTER ad)
{
    /* Vote ARC power rails to SVS/NOM corners and BCM memory bandwidth (MC0/SH0/ACV).
     * ARC level index 4..6 = LOW_SVS..SVS; BCM VCD format: [31]=valid, [29]=commit, [27:14]=y, [13:0]=x */
    static const struct { uint32_t addr; uint32_t data; } votes[] = {
        { RPMH_ARC_MX_LVL,   5u },         /* MX SVS */
        { RPMH_ARC_CX_LVL,   5u },         /* CX SVS */
        { RPMH_ARC_GMXC_LVL, 5u },         /* GMXC SVS */
        { RPMH_ARC_GFX_LVL,  5u },         /* GFX SVS */
        { RPMH_BCM_MC0,      0xA0004010u },/* MC0 active BW vote */
        { RPMH_BCM_SH0,      0xA0004010u },/* SH0 active BW vote */
        { RPMH_BCM_ACV,      0xA0000008u },/* ACV DDR keep-alive */
    };
    uint32_t okMask = 0;
    for (uint32_t i = 0; i < sizeof(votes) / sizeof(votes[0]); i++) {
        if (RpmhWriteSingle(ad, votes[i].addr, votes[i].data)) {
            okMask |= (1u << i);
        }
    }
    ad->RpmhOkMask = okMask;
}

/* =========================================================================
 * Stage 2: GCC, GPUCC, and GX_CLKCTL Power Domains & Clocks
 * ========================================================================= */
static BOOLEAN EnableGdsc(volatile uint8_t *base, uint32_t gdscrOff)
{
    uint32_t v = MmioRd32(base, gdscrOff);
    v &= ~1u; /* Clear SW_COLLAPSE */
    MmioWr32(base, gdscrOff, v);

    for (uint32_t i = 0; i < 1000u; i++) {
        if ((MmioRd32(base, gdscrOff) & (1u << 31)) != 0u) return TRUE; /* PWR_ON */
        KeStallExecutionProcessor(5);
    }
    return FALSE;
}

static BOOLEAN EnableCbcr(volatile uint8_t *base, uint32_t cbcrOff)
{
    uint32_t v = MmioRd32(base, cbcrOff);
    v |= 1u; /* CLK_ENABLE */
    MmioWr32(base, cbcrOff, v);
    v = MmioRd32(base, cbcrOff);
    /* Match Linux clk_branch2_in_hwcg_mode & HaotianPcieInitDxe GccWaitCbcrOn:
     * HW_CTL (BIT1) means hardware dynamically gates CLK_OFF based on bus traffic.
     * Verified in stock gcc-sun.ko: gcc_qmip_gpu_ahb_clk (0x71008),
     * gcc_gpu_gemnoc_gfx_clk (0x71010), and gcc_ddrss_gpu_axi_clk (0x71150) all use HWCG. */
    if ((v & (1u << 1)) != 0u) {
        KeStallExecutionProcessor(10);
        return TRUE;
    }
    for (uint32_t i = 0; i < 500u; i++) {
        if ((MmioRd32(base, cbcrOff) & (1u << 31)) == 0u) return TRUE; /* CLK_OFF == 0 */
        KeStallExecutionProcessor(2);
    }
    return FALSE;
}

static BOOLEAN A830EnableClocksAndGdscs(PHAOTIAN_GPU_ADAPTER ad)
{
    volatile uint8_t *gpucc = ad->GpuVa + A830_GPUCC_OFF;
    volatile uint8_t *gxctl = ad->GpuVa + A830_GXCLKCTL_OFF;

    /* 1. Vote GCC_GPU_GPLL0_CLK_SRC & DIV_CLK_SRC (GCC_VOTE_0 bits 15 & 16, from gcc-sun.ko) */
    if (ad->GccVote0Va) {
        uint32_t v = MmioRd32(ad->GccVote0Va, 0u);
        v |= GCC_GPU_GPLL0_CLK_SRC_BIT | GCC_GPU_GPLL0_DIV_CLK_SRC_BIT;
        MmioWr32(ad->GccVote0Va, 0u, v);
        KeStallExecutionProcessor(50);
        GpuWriteDebugDword(L"GccVote0Raw", MmioRd32(ad->GccVote0Va, 0u));
    }

    /* 2. GCC GPU interconnect clocks (0x00171000) */
    uint32_t gccMask = 0u;
    if (ad->GccGpuVa) {
        if (EnableCbcr(ad->GccGpuVa, GCC_QMIP_GPU_AHB_CBCR))   gccMask |= (1u << 0);
        if (EnableCbcr(ad->GccGpuVa, GCC_GPU_GEMNOC_GFX_CBCR)) gccMask |= (1u << 1);
        /* gcc_ddrss_gpu_axi_clk has BRANCH_HALT_SKIP (flags=0x30001 in gcc-sun.ko) */
        (void)EnableCbcr(ad->GccGpuVa, GCC_DDRSS_GPU_AXI_CBCR);
        gccMask |= (1u << 2);
        GpuWriteDebugDword(L"GccRaw008", MmioRd32(ad->GccGpuVa, GCC_QMIP_GPU_AHB_CBCR));
        GpuWriteDebugDword(L"GccRaw010", MmioRd32(ad->GccGpuVa, GCC_GPU_GEMNOC_GFX_CBCR));
        GpuWriteDebugDword(L"GccRaw150", MmioRd32(ad->GccGpuVa, GCC_DDRSS_GPU_AXI_CBCR));
    }
    ad->GccClkMask = gccMask;
    if ((gccMask & 1u) == 0u) {
        /* Without GCC_QMIP_GPU_AHB_CBCR on, accessing GPUCC/GXCLKCTL can hang the NOC */
        return FALSE;
    }

    /* 3. GPUCC probe keep-alive clocks (exact 6 registers from gpucc-sun.ko gpu_cc_sun_probe) */
    (void)EnableCbcr(gpucc, GPU_CC_PROBE_CBCR_93A4);
    (void)EnableCbcr(gpucc, GPU_CC_PROBE_CBCR_9008);
    (void)EnableCbcr(gpucc, GPU_CC_PROBE_CBCR_9064);
    (void)EnableCbcr(gpucc, GPU_CC_PROBE_CBCR_93A8);
    (void)EnableCbcr(gpucc, GPU_CC_PROBE_CBCR_9004);
    (void)EnableCbcr(gpucc, GPU_CC_PROBE_CBCR_90CC);

    /* 4. GPUCC CX GDSC & IO clamp release (strictly verify PWR_ON before touching SMMU/GMU) */
    BOOLEAN cxOk = EnableGdsc(gpucc, GPU_CC_CX_GDSCR);
    ad->CxGdscVal = MmioRd32(gpucc, GPU_CC_CX_GDSCR);
    if (!cxOk) {
        return FALSE;
    }
    MmioWr32(gpucc, GPU_CC_CX_CLAMP_IO_CTRL, 0u);

    /* 5. GPUCC CX + SMMU + GMU clocks */
    uint32_t gMask = 0u;
    if (EnableCbcr(gpucc, GPU_CC_HLOS1_VOTE_SMMU_CBCR)) gMask |= (1u << 0);
    if (EnableCbcr(gpucc, GPU_CC_AHB_CBCR))             gMask |= (1u << 1);
    if (EnableCbcr(gpucc, GPU_CC_CXO_CBCR))             gMask |= (1u << 2);
    if (EnableCbcr(gpucc, GPU_CC_HUB_AON_CBCR))         gMask |= (1u << 3);
    if (EnableCbcr(gpucc, GPU_CC_HUB_CX_INT_CBCR))      gMask |= (1u << 4);
    if (EnableCbcr(gpucc, GPU_CC_CX_GMU_CBCR))          gMask |= (1u << 5);
    if (EnableCbcr(gpucc, GPU_CC_MEMNOC_GFX_CBCR))      gMask |= (1u << 6);
    if (EnableCbcr(gpucc, GPU_CC_CX_ACCU_SHIFT_CBCR))   gMask |= (1u << 7);
    if (EnableCbcr(gpucc, GPU_CC_DPM_CBCR))             gMask |= (1u << 8);
    ad->GpuccClkMask = gMask;

    /* 6. Read GX_CLKCTL GX GDSC status (GMU/RSCC controls GX via gdsc_gx_do_nothing_enable) */
    ad->GxGdscVal = MmioRd32(gxctl, GX_CLKCTL_GX_GDSCR);
    return TRUE;
}

/* =========================================================================
 * Stage 3: Adreno SMMU-500 (0x03DA0000) Configuration (Dynamic PageShift/Bounds)
 * ========================================================================= */
#define SMMU_GR0_sCR0            0x0000u
#define SMMU_GR0_IDR0            0x0020u
#define SMMU_GR0_IDR1            0x0024u
#define SMMU_GR0_SMR(n)          (0x0800u + (n) * 4u)
#define SMMU_GR0_S2CR(n)         (0x0C00u + (n) * 4u)
#define SMMU_CB_SCTLR            0x0000u
#define SMMU_CB_TTBR0_LO         0x0020u
#define SMMU_CB_TTBR0_HI         0x0024u
#define SMMU_CB_TCR              0x0030u
#define SMMU_CB_TCR2             0x0010u
#define SMMU_CB_MAIR0            0x0038u
#define SMMU_CB_FSR              0x0058u

static void A830InitSmmu(PHAOTIAN_GPU_ADAPTER ad)
{
    if (!ad->SmmuVa || (ad->GpuccClkMask & (1u << 0)) == 0u) return;

    uint32_t idr0 = MmioRd32(ad->SmmuVa, SMMU_GR0_IDR0);
    uint32_t idr1 = MmioRd32(ad->SmmuVa, SMMU_GR0_IDR1);
    ad->SmmuIdr0 = idr0;
    ad->SmmuIdr1 = idr1;
    if (idr0 == 0u || idr0 == 0xFFFFFFFFu) return;

    uint32_t numSmrg   = idr0 & 0xFFu;
    uint32_t numCb     = idr1 & 0xFFu;
    uint32_t pageShift = (idr1 & (1u << 31)) ? 16u : 12u;
    uint32_t numPages  = 1u << (((idr1 >> 28) & 7u) + 1u);
    uint32_t gr1Off    = 1u << pageShift;
    uint32_t cb0Off    = numPages << pageShift;

    if (gr1Off + 0x1000u > A830_SMMU_SIZE || cb0Off + 0x1000u > A830_SMMU_SIZE) {
        return;
    }

    /* Allocate 6 pages for 3-level LPAE (32-bit IA, 4KB granule: L1[4] -> L2 -> L3) */
    if (GpuAllocDma(&ad->GmuPtDma, 6u * 4096u, MmCached) &&
        GpuAllocDma(&ad->GmuMemDma, 2u * 1024u * 1024u, MmWriteCombined)) {
        uint64_t *l1    = (uint64_t *)((uint8_t *)ad->GmuPtDma.Va + 0x0000u);
        uint64_t *l2_lo = (uint64_t *)((uint8_t *)ad->GmuPtDma.Va + 0x1000u);
        uint64_t *l3_lo = (uint64_t *)((uint8_t *)ad->GmuPtDma.Va + 0x2000u);
        uint64_t *l2_hi = (uint64_t *)((uint8_t *)ad->GmuPtDma.Va + 0x3000u);
        uint64_t *l3_hi = (uint64_t *)((uint8_t *)ad->GmuPtDma.Va + 0x4000u);

        uint64_t paL1   = (uint64_t)ad->GmuPtDma.Pa.QuadPart;
        uint64_t paL2Lo = paL1 + 0x1000ULL;
        uint64_t paL3Lo = paL1 + 0x2000ULL;
        uint64_t paL2Hi = paL1 + 0x3000ULL;
        uint64_t paL3Hi = paL1 + 0x4000ULL;

        const uint64_t pageFlags = (1ULL << 10) | (3ULL << 8) | (1ULL << 6) | 3ULL;
        l1[0] = paL2Lo | 3ULL;
        l1[1] = paL2Hi | 3ULL;
        l2_lo[0] = paL3Lo | 3ULL;
        l2_hi[256] = paL3Hi | 3ULL;

        uint64_t gmuPa = (uint64_t)ad->GmuMemDma.Pa.QuadPart;
        for (uint32_t p = 0; p < 256u; p++) {
            l3_lo[p] = (gmuPa + (uint64_t)p * 4096ULL) | pageFlags;
        }
        for (uint32_t p = 0; p < 64u; p++) {
            l3_hi[p] = (gmuPa + 0x100000ULL + (uint64_t)p * 4096ULL) | pageFlags;
        }
        GpuBarrier();

        /* Program Context Bank 0 for GMU SID 5 (if CB available) */
        if (numCb > 0u && numSmrg >= 3u) {
            MmioWr32(ad->SmmuVa, gr1Off + 0x0800u, 1u);           /* CBA2R(0) = VA64 */
            MmioWr32(ad->SmmuVa, gr1Off + 0x0000u, (1u << 16));   /* CBAR(0) = S1_TRANS_S2_BYPASS */
            MmioWr32(ad->SmmuVa, cb0Off + SMMU_CB_FSR, 0xFFFFFFFFu);
            MmioWr32(ad->SmmuVa, cb0Off + SMMU_CB_MAIR0, 0x000044FFu);
            MmioWr32(ad->SmmuVa, cb0Off + SMMU_CB_TCR2, (1u << 4));
            MmioWr32(ad->SmmuVa, cb0Off + SMMU_CB_TCR, 32u | (1u << 8) | (1u << 10) | (3u << 12));
            MmioWr32(ad->SmmuVa, cb0Off + SMMU_CB_TTBR0_LO, (uint32_t)paL1);
            MmioWr32(ad->SmmuVa, cb0Off + SMMU_CB_TTBR0_HI, (uint32_t)(paL1 >> 32));
            MmioWr32(ad->SmmuVa, cb0Off + SMMU_CB_SCTLR, 0x000000E5u);

            MmioWr32(ad->SmmuVa, SMMU_GR0_SMR(0), (1u << 31) | 0u);
            MmioWr32(ad->SmmuVa, SMMU_GR0_S2CR(0), (1u << 16));   /* SID 0 -> BYPASS */
            MmioWr32(ad->SmmuVa, SMMU_GR0_SMR(1), (1u << 31) | 1u);
            MmioWr32(ad->SmmuVa, SMMU_GR0_S2CR(1), (1u << 16));   /* SID 1 -> BYPASS */
            MmioWr32(ad->SmmuVa, SMMU_GR0_SMR(2), (1u << 31) | 5u);
            MmioWr32(ad->SmmuVa, SMMU_GR0_S2CR(2), 0u);           /* SID 5 -> CB 0 */
        }
    }

    /* Only write sCR0 if CLIENTPD is actually set (avoid touching TZ-locked sCR0 unnecessarily) */
    uint32_t scr0 = MmioRd32(ad->SmmuVa, SMMU_GR0_sCR0);
    if ((scr0 & ((1u << 0) | (1u << 10))) != 0u) {
        scr0 &= ~((1u << 0) | (1u << 10));
        MmioWr32(ad->SmmuVa, SMMU_GR0_sCR0, scr0);
    }
    ad->SmmuOk = 1u;
}

/* =========================================================================
 * Stage 4: GMU Firmware Load & Boot (gen80000_gmu.bin)
 * ========================================================================= */
typedef struct _GMU_FW_BLOCK {
    uint32_t Addr;
    uint32_t Size;
    uint32_t Type;
    uint32_t Value;
} GMU_FW_BLOCK;

static void A830BootGmu(PHAOTIAN_GPU_ADAPTER ad)
{
    uint8_t *fw = NULL;
    ULONG fwSize = 0;

    /* Require GPU_CC_AHB_CBCR (bit 1) and GPU_CC_CX_GMU_CBCR (bit 5) to be running */
    if ((ad->GpuccClkMask & ((1u << 1) | (1u << 5))) != ((1u << 1) | (1u << 5))) {
        ad->GmuBootErr = 4u;
        return;
    }

    if (!GpuLoadFirmwareFile(L"\\SystemRoot\\System32\\drivers\\haotian_fw\\gpu\\gen80000_gmu.bin",
                             &fw, &fwSize)) {
        ad->GmuBootErr = 1u;
        return;
    }

    /* Validate Gen8 GMU firmware image header, then defer Cortex-M3 release safely.
     *
     * Verified against stock SM8750 msm_kgsl.ko (gen8_gmu_boot / gen8_gmu_register_config):
     * Adreno 830 (Gen8) GMU boot requires:
     *   1) GPUCC GMU/HUB RCG clock rate programming (gen8_gmu_enable_clks),
     *   2) gen8_rscc_wakeup_sequence (0x23B07/0x23B08) + gen8_cx_timer_init (0x27880),
     *   3) gen8_build_rpmh_tables (PDC/RSC tables in gmu_ao_blk_dec0 @ 0x03D40000),
     *   4) HFI queue table DMA + gen8_gmu_register_config (0x1F400=1, 0x1F401=1, 0x1F40F=1,
     *      0x1F81C poll (val & 0x1FF) == 0x100, NOT A6xx 0x27 / 0xBABEFACE) + SOCCP vote.
     * Writing A6xx GMU cache/reset registers and releasing CM3 without those Gen8 tables
     * triggers an uncorrectable NOC/AHB bus fault -> ARM64 SError (BugCheck 0x124 WHEA).
     * Keep CX GDSC + GPUCC clocks + SMMU cleanly active while WDDM 2.0 / D3D12 UMD runs! */
    GpuWriteDebugDword(L"GmuFwSize", fwSize);
    ExFreePoolWithTag(fw, 0x57464748u);
    ad->GmuBootOk = 0u;
    ad->GmuBootErr = 0x10u; /* Deferred safely pending full Gen8 RSCC/PDC/HFI sequence */
}

/* =========================================================================
 * Stage 5: Adreno 830v2 Core Non-Context Registers, CP_PROTECT, SQE/AQE,
 *          PM4 Ringbuffer, and Hardware Fence Self-Test
 * ========================================================================= */
typedef struct _A830_REG_PAIR {
    uint32_t Reg;
    uint32_t Val;
} A830_REG_PAIR;

/* Exact upstream a830_nonctxt_regs from 0018-UPSTREAM-adreno-a830-driver.patch */
static const A830_REG_PAIR g_A830NonCtxtRegs[] = {
    { REG_A8XX_CP_SMMU_STREAM_ID_LPAC,        0x00000101u },
    { REG_A8XX_GRAS_DBG_ECO_CNTL,             0x00000800u },
    { REG_A6XX_PC_AUTO_VERTEX_STRIDE,         0x00000001u },
    { REG_A8XX_PC_VIS_STREAM_CNTL,            0x10010000u },
    { REG_A8XX_PC_CONTEXT_SWITCH_STABILIZE_1, 0x00000002u },
    { REG_A8XX_PC_CHICKEN_BITS_1,             0x00000003u },
    { REG_A8XX_PC_CHICKEN_BITS_2,             0x00000200u },
    { REG_A8XX_PC_CHICKEN_BITS_3,             0x00400000u },
    { REG_A8XX_PC_CHICKEN_BITS_4,             0x00500050u },
    { REG_A8XX_UCHE_GBIF_GX_CONFIG,           0x010240E0u },
    { REG_A8XX_RBBM_GBIF_CLIENT_QOS_CNTL,     0x22122212u },
    { REG_A7XX_RB_CCU_CNTL,                   0x00000068u },
    { REG_A7XX_RB_CCU_DBG_ECO_CNTL,           0x00002200u },
    { REG_A8XX_RB_GC_GMEM_PROTECT,            0x0C000000u },
    { REG_A8XX_RB_RESOLVE_PREFETCH_CNTL,      0x00000007u },
    { REG_A8XX_RB_CMP_DBG_ECO_CNTL,           0x00004000u },
    { REG_A8XX_RBBM_NC_MODE_CNTL,             0x00000001u },
    { REG_A8XX_RBBM_SLICE_NC_MODE_CNTL,       0x00000001u },
    { REG_A8XX_RBBM_WAIT_IDLE_CLOCKS_CNTL,    0x00000030u },
    { REG_A8XX_RBBM_WAIT_IDLE_CLOCKS_CNTL2,   0x00000030u },
    { REG_A8XX_RBBM_CGC_P2S_CNTL,             0x00000040u },
    { REG_A6XX_SP_PERFCTR_SHADER_MASK,        0x0000003Fu },
    { REG_A7XX_SP_CHICKEN_BITS_1,             (1u << 26) | (1u << 30) },
    { REG_A7XX_SP_CHICKEN_BITS_2,             (1u << 22) | (1u << 23) },
    { REG_A7XX_SP_CHICKEN_BITS_3,             0x00300000u },
    { REG_A7XX_SP_HLSQ_TIMEOUT_THRESHOLD_DP,  0x00000080u },
    { REG_A6XX_TPL1_DBG_ECO_CNTL,             0x10000000u },
    { REG_A6XX_TPL1_DBG_ECO_CNTL1,            0x04000724u },
    { REG_A6XX_UCHE_MODE_CNTL,                0x00080000u },
    { REG_A8XX_UCHE_CCHE_MODE_CNTL,           0x00001000u },
    { REG_A8XX_UCHE_CCHE_CACHE_WAYS,          0x00000800u },
    { REG_A8XX_UCHE_HW_DBG_CNTL,              (1u << 8) },
    { REG_A8XX_UCHE_VARB_IDLE_TIMEOUT,        0x00000020u },
    { REG_A7XX_VFD_DBG_ECO_CNTL,              0x00008000u },
    { REG_A8XX_VFD_CB_BV_THRESHOLD,           0x00500050u },
    { REG_A8XX_VFD_CB_BR_THRESHOLD,           0x00600060u },
    { REG_A8XX_VFD_CB_BUSY_REQ_CNT,           0x00200020u },
    { REG_A8XX_VFD_CB_LP_REQ_CNT,             0x00100020u },
    { REG_A8XX_VPC_FLATSHADE_MODE_CNTL,       0x00000001u },
    { REG_A8XX_VSC_KMD_DBG_ECO_CNTL,          (1u << 11) },
};

/* Exact upstream 48-entry a830_protect_regs */
static const uint32_t g_A830ProtectRegs[] = {
    A6XX_PROTECT_RDONLY(0x00000, 0x03a3),
    A6XX_PROTECT_RDONLY(0x003b4, 0x008b),
    A6XX_PROTECT_NORDWR(0x00440, 0x001f),
    A6XX_PROTECT_RDONLY(0x00580, 0x005f),
    A6XX_PROTECT_NORDWR(0x005e0, 0x011f),
    A6XX_PROTECT_RDONLY(0x0074a, 0x0005),
    A6XX_PROTECT_RDONLY(0x00759, 0x0026),
    A6XX_PROTECT_RDONLY(0x00789, 0x0000),
    A6XX_PROTECT_RDONLY(0x0078c, 0x0013),
    A6XX_PROTECT_NORDWR(0x00800, 0x0029),
    A6XX_PROTECT_NORDWR(0x00837, 0x00af),
    A6XX_PROTECT_RDONLY(0x008e7, 0x00c9),
    A6XX_PROTECT_NORDWR(0x008ec, 0x00c3),
    A6XX_PROTECT_NORDWR(0x009b1, 0x0250),
    A6XX_PROTECT_RDONLY(0x00ce0, 0x0001),
    A6XX_PROTECT_RDONLY(0x00df0, 0x0000),
    A6XX_PROTECT_NORDWR(0x00df1, 0x0000),
    A6XX_PROTECT_NORDWR(0x00e01, 0x0000),
    A6XX_PROTECT_NORDWR(0x00e03, 0x1fff),
    A6XX_PROTECT_NORDWR(0x03c00, 0x00c5),
    A6XX_PROTECT_RDONLY(0x03cc6, 0x1fff),
    A6XX_PROTECT_NORDWR(0x08600, 0x01ff),
    A6XX_PROTECT_NORDWR(0x08e00, 0x00ff),
    A6XX_PROTECT_RDONLY(0x08f00, 0x0000),
    A6XX_PROTECT_NORDWR(0x08f01, 0x01be),
    A6XX_PROTECT_NORDWR(0x09600, 0x01ff),
    A6XX_PROTECT_RDONLY(0x0981a, 0x02e5),
    A6XX_PROTECT_NORDWR(0x09e00, 0x01ff),
    A6XX_PROTECT_NORDWR(0x0a600, 0x01ff),
    A6XX_PROTECT_NORDWR(0x0ae00, 0x0000),
    A6XX_PROTECT_NORDWR(0x0ae02, 0x0004),
    A6XX_PROTECT_NORDWR(0x0ae08, 0x0006),
    A6XX_PROTECT_NORDWR(0x0ae10, 0x036f),
    A6XX_PROTECT_NORDWR(0x0b600, 0x1fff),
    A6XX_PROTECT_NORDWR(0x0dc00, 0x1fff),
    A6XX_PROTECT_RDONLY(0x0fc00, 0x1fff),
    A6XX_PROTECT_NORDWR(0x18400, 0x003f),
    A6XX_PROTECT_RDONLY(0x18440, 0x013f),
    A6XX_PROTECT_NORDWR(0x18580, 0x1fff),
    A6XX_PROTECT_NORDWR(0x1b400, 0x1fff),
    A6XX_PROTECT_NORDWR(0x1f400, 0x0477),
    A6XX_PROTECT_RDONLY(0x1f878, 0x0787),
    A6XX_PROTECT_NORDWR(0x1f930, 0x0329),
    A6XX_PROTECT_NORDWR(0x20000, 0x1fff),
    A6XX_PROTECT_NORDWR(0x27800, 0x007f),
    A6XX_PROTECT_RDONLY(0x27880, 0x0381),
    A6XX_PROTECT_NORDWR(0x27882, 0x0001),
    A6XX_PROTECT_NORDWR(0x27c02, 0x0000),
};
#endif /* A830_ENABLE_GMU_BRINGUP */

static inline uint32_t OddParityBit(uint32_t val)
{
    val ^= val >> 16;
    val ^= val >> 8;
    val ^= val >> 4;
    val ^= val >> 2;
    val ^= val >> 1;
    return (~val) & 1u;
}

static inline uint32_t Pm4Type7Hdr(uint32_t opcode, uint32_t count)
{
    return (7u << 28) |
           ((opcode & 0x7Fu) << 16) |
           (OddParityBit(opcode & 0x7Fu) << 23) |
           (OddParityBit(count & 0x7FFFu) << 15) |
           (count & 0x7FFFu);
}

static void RingEmit(PHAOTIAN_GPU_ADAPTER ad, uint32_t dw)
{
    volatile uint32_t *ring = (volatile uint32_t *)ad->RingDma.Va;
    ring[ad->RingWptr & (A830_RING_DWORDS - 1u)] = dw;
    ad->RingWptr = (ad->RingWptr + 1u) & (A830_RING_DWORDS - 1u);
}

static uint32_t A830SubmitIbsLocked(PHAOTIAN_GPU_ADAPTER ad,
                                    const HAOTIAN_GPU_IB_DESC *ibs,
                                    uint32_t numIbs)
{
    uint32_t fence = ++ad->NextFence;
    uint64_t fenceAddr = (uint64_t)ad->FenceDma.Pa.QuadPart + 4ULL;

    if (ad->RingDma.Va && ad->FenceDma.Va && ad->SqeBootOk) {
        for (uint32_t i = 0; i < numIbs; i++) {
            if (ibs[i].Dwords == 0u || ibs[i].GpuVa == 0ULL) continue;
            RingEmit(ad, Pm4Type7Hdr(CP_INDIRECT_BUFFER_PFE, 3u));
            RingEmit(ad, (uint32_t)(ibs[i].GpuVa & 0xFFFFFFFFULL));
            RingEmit(ad, (uint32_t)(ibs[i].GpuVa >> 32));
            RingEmit(ad, ibs[i].Dwords);
        }
        /* Flush & write completion fence value to FenceDma[1] */
        RingEmit(ad, Pm4Type7Hdr(CP_WAIT_FOR_IDLE, 0u));
        RingEmit(ad, Pm4Type7Hdr(CP_MEM_WRITE, 3u));
        RingEmit(ad, (uint32_t)(fenceAddr & 0xFFFFFFFFULL));
        RingEmit(ad, (uint32_t)(fenceAddr >> 32));
        RingEmit(ad, fence);
        RingEmit(ad, Pm4Type7Hdr(CP_WAIT_MEM_WRITES, 0u));

        GpuBarrier();
        GpuRegWr(ad, REG_A8XX_CP_RB_WPTR, ad->RingWptr);
    } else {
        /* Fallback when SQE hardware is unavailable: advance fence immediately */
        if (ad->FenceDma.Va) {
            ((volatile uint32_t *)ad->FenceDma.Va)[1] = fence;
        }
        ad->CompletedFence = fence;
    }

    ad->SubmitsCount++;
    return fence;
}

static uint32_t A830ReadCompletedFence(PHAOTIAN_GPU_ADAPTER ad)
{
    if (ad->FenceDma.Va) {
        GpuBarrier();
        uint32_t hw = ((volatile uint32_t *)ad->FenceDma.Va)[1];
        if (hw > ad->CompletedFence) {
            ad->CompletedFence = hw;
        }
    }
    return ad->CompletedFence;
}

#if A830_ENABLE_GMU_BRINGUP
static BOOLEAN A830LoadUcodeDma(const WCHAR *path, HAOTIAN_GPU_DMA *dma)
{
    uint8_t *fw = NULL;
    ULONG fwSize = 0;
    if (!GpuLoadFirmwareFile(path, &fw, &fwSize)) return FALSE;
    if (!GpuAllocDma(dma, fwSize, MmWriteCombined)) {
        ExFreePoolWithTag(fw, 0x57464748u);
        return FALSE;
    }
    GpuMemCopy(dma->Va, fw, fwSize);
    GpuBarrier();
    ExFreePoolWithTag(fw, 0x57464748u);
    return TRUE;
}

static void A830InitCoreAndRing(PHAOTIAN_GPU_ADAPTER ad)
{
    /* Verify RBBM accessibility */
    ad->RbbmStatus = GpuRegRd(ad, REG_A8XX_RBBM_STATUS);
    ad->RbbmChipId = A830_CHIP_ID;

    /* Program non-context registers */
    for (uint32_t i = 0; i < sizeof(g_A830NonCtxtRegs) / sizeof(g_A830NonCtxtRegs[0]); i++) {
        GpuRegWr(ad, g_A830NonCtxtRegs[i].Reg, g_A830NonCtxtRegs[i].Val);
    }

    /* Program 48 CP_PROTECT_GLOBAL entries and enable register protection */
    for (uint32_t i = 0; i < sizeof(g_A830ProtectRegs) / sizeof(g_A830ProtectRegs[0]); i++) {
        GpuRegWr(ad, REG_A8XX_CP_PROTECT_GLOBAL(i), g_A830ProtectRegs[i]);
    }
    GpuRegWr(ad, REG_A8XX_CP_PROTECT_CNTL_PIPE, 0x0000000Bu); /* PROT_EN | FAULT_EN | LAST_SPAN_INF */

    /* Allocate 32 KiB PM4 ringbuffer + 4 KiB fence/RPTR shadow page */
    if (!GpuAllocDma(&ad->RingDma, A830_RING_DWORDS * 4u, MmWriteCombined)) return;
    if (!GpuAllocDma(&ad->FenceDma, 4096u, MmNonCached)) return;

    /* Load SQE and AQE microcode blobs */
    BOOLEAN sqeLoaded = A830LoadUcodeDma(
        L"\\SystemRoot\\System32\\drivers\\haotian_fw\\gpu\\gen80000_sqe.fw", &ad->SqeDma);
    BOOLEAN aqeLoaded = A830LoadUcodeDma(
        L"\\SystemRoot\\System32\\drivers\\haotian_fw\\gpu\\gen80000_aqe.fw", &ad->AqeDma);
    if (!sqeLoaded) return;

    /* Configure CP microcode bases and ringbuffer registers */
    GpuRegWr(ad, REG_A8XX_CP_SQE_CNTL, 0x00000000u); /* Hold SQE stopped */
    GpuRegWr64(ad, REG_A8XX_CP_SQE_INSTR_BASE, (uint64_t)ad->SqeDma.Pa.QuadPart);
    if (aqeLoaded) {
        GpuRegWr64(ad, REG_A8XX_CP_AQE_INSTR_BASE_0, (uint64_t)ad->AqeDma.Pa.QuadPart);
    }

    GpuRegWr64(ad, REG_A8XX_CP_RB_BASE, (uint64_t)ad->RingDma.Pa.QuadPart);
    GpuRegWr64(ad, REG_A8XX_CP_RB_RPTR_ADDR, (uint64_t)ad->FenceDma.Pa.QuadPart);
    /* RB_BUFSZ = log2(A830_RING_DWORDS) - 1 = 13 - 1 = 12; BLKSZ = 3 (8 dwords) */
    GpuRegWr(ad, REG_A8XX_CP_RB_CNTL, (12u) | (3u << 8));
    GpuRegWr(ad, REG_A8XX_CP_RB_RPTR, 0u);
    GpuRegWr(ad, REG_A8XX_CP_RB_WPTR, 0u);
    ad->RingWptr = 0u;

    /* Clear interrupts & enable RBBM + CP completion mask */
    GpuRegWr(ad, REG_A8XX_RBBM_INT_CLEAR_CMD, 0xFFFFFFFFu);
    GpuRegWr(ad, REG_A8XX_CP_INTERRUPT_STATUS_MASK_GLOBAL, 0xFFFFFFFFu);
    GpuRegWr(ad, REG_A8XX_RBBM_INT_0_MASK, 0xFFFFFFFFu);

    /* Release SQE microcode engine */
    GpuRegWr(ad, REG_A8XX_CP_SQE_CNTL, 0x00000001u);
    ad->SqeBootOk = 1u;

    /* Emit PM4 CP_NOP + CP_MEM_WRITE fence self-test */
    KIRQL irql = KeAcquireSpinLockRaiseToDpc(&ad->SubmitLock);
    RingEmit(ad, Pm4Type7Hdr(CP_NOP, 1u));
    RingEmit(ad, 0x48475055u); /* 'HGPU' */
    uint32_t testFence = A830SubmitIbsLocked(ad, NULL, 0u);
    KeReleaseSpinLock(&ad->SubmitLock, irql);

    for (uint32_t i = 0; i < 50u; i++) {
        if (A830ReadCompletedFence(ad) >= testFence) {
            ad->SelfTestOk = 1u;
            break;
        }
        GpuSleepMs(2);
    }
    ad->RbbmStatus = GpuRegRd(ad, REG_A8XX_RBBM_STATUS);
}
#endif /* A830_ENABLE_GMU_BRINGUP */

/* =========================================================================
 * Public Hardware Lifecycle Entrypoints
 * ========================================================================= */
BOOLEAN A830HwInit(PHAOTIAN_GPU_ADAPTER ad)
{
    PHYSICAL_ADDRESS pa;

    ad->InitStage = 1u;
    ad->NextBoHandle = 1u;
    ad->NextGpuVa = 0x000100000000ULL;
    ad->RbbmChipId = A830_CHIP_ID;
    GpuWriteDebugDword(L"InitStage", 1u);

    /* Map MMIO apertures (never map GOP framebuffer eagerly to avoid BasicDisplay conflict) */
    if (!ad->GpuVa) {
        pa.QuadPart = (LONGLONG)A830_GPU_BASE_PHYS;
        ad->GpuVa = (volatile uint8_t *)MmMapIoSpace(pa, A830_GPU_MAP_SIZE, MmNonCached);
    }
    if (!ad->SmmuVa) {
        pa.QuadPart = (LONGLONG)A830_SMMU_BASE_PHYS;
        ad->SmmuVa = (volatile uint8_t *)MmMapIoSpace(pa, A830_SMMU_SIZE, MmNonCached);
    }
    if (!ad->GccVote0Va) {
        pa.QuadPart = (LONGLONG)A830_GCC_VOTE0_BASE_PHYS;
        ad->GccVote0Va = (volatile uint8_t *)MmMapIoSpace(pa, A830_GCC_VOTE0_SIZE, MmNonCached);
    }
    if (!ad->GccGpuVa) {
        pa.QuadPart = (LONGLONG)A830_GCC_GPU_BASE_PHYS;
        ad->GccGpuVa = (volatile uint8_t *)MmMapIoSpace(pa, A830_GCC_GPU_SIZE, MmNonCached);
    }
    if (!ad->QfpromVa) {
        pa.QuadPart = (LONGLONG)A830_QFPROM_BASE_PHYS;
        ad->QfpromVa = (volatile uint8_t *)MmMapIoSpace(pa, A830_QFPROM_SIZE, MmNonCached);
    }
    if (!ad->RscVa) {
        pa.QuadPart = (LONGLONG)A830_APPS_RSC_PHYS;
        ad->RscVa = (volatile uint8_t *)MmMapIoSpace(pa, A830_APPS_RSC_SIZE, MmNonCached);
    }

    if (ad->FbPhys.QuadPart == 0) {
        ad->FbPhys.QuadPart = (LONGLONG)HAOTIAN_GOP_FB_PHYS;
        ad->FbWidth  = HAOTIAN_GOP_WIDTH;
        ad->FbHeight = HAOTIAN_GOP_HEIGHT;
        ad->FbStride = HAOTIAN_GOP_STRIDE;
        ad->FbSize   = HAOTIAN_GOP_FB_SIZE;
        ad->FbFormat = 22u;
    }

    if (!ad->GpuVa) {
        ad->InitStage = 0xE001u;
        GpuFlushTelemetry(ad);
        return FALSE;
    }

    /* Read QFPROM GPU speedbin fuse (0x221C8000 + 0x138, bits [8:0]) */
    if (ad->QfpromVa) {
        ad->SpeedBin = MmioRd32(ad->QfpromVa, 0x138u) & 0x1FFu;
    }

    /* Boost SM8750-AB Oryon CPU clusters via CPUCP SCMI protocol 0x13 */
    A830CpuFreqInit(ad);

    /* Gen8 GMU boot is currently deferred pending full RSCC/PDC/HFI tables.
     * Avoid pinning Adreno 830 CX GDSC, 18 GPU clocks, and active RPMh GFX/GMXC/DDR-BW
     * votes awake at idle (which wastes power and causes severe thermal buildup).
     * Explicitly release GPU-exclusive GFX/GMXC rails to 0 and validate firmware presence. */
#if !A830_ENABLE_GMU_BRINGUP
    {
        uint8_t *fw = NULL;
        ULONG fwSize = 0u;
        if (GpuLoadFirmwareFile(L"\\SystemRoot\\System32\\drivers\\haotian_fw\\gpu\\gen80000_gmu.bin",
                                &fw, &fwSize)) {
            GpuWriteDebugDword(L"GmuFwSize", fwSize);
            ExFreePoolWithTag(fw, 0x57464748u);
        }
        A830ReleaseGpuOnlyRails(ad);
        ad->GmuBootOk = 0u;
        ad->GmuBootErr = 0x10u;
        ad->InitStage = 0xE005u;
        GpuWriteDebugDword(L"GpuIdlePowerGated", 1u);
        GpuFlushTelemetry(ad);
        return TRUE;
    }
#else
    ad->InitStage = 2u;
    GpuWriteDebugDword(L"InitStage", 2u);
    A830VoteRpmhPower(ad);
    GpuWriteDebugDword(L"RpmhOkMask", ad->RpmhOkMask);

    ad->InitStage = 3u;
    GpuWriteDebugDword(L"InitStage", 3u);
    if (!A830EnableClocksAndGdscs(ad)) {
        A830DisableClocksAndGdscs(ad);
        A830ReleaseGpuOnlyRails(ad);
        ad->InitStage = 0xE003u;
        GpuFlushTelemetry(ad);
        return TRUE; /* Keep WDDM adapter alive without touching unpowered SMMU/GMU/GX */
    }
    GpuFlushTelemetry(ad);

    ad->InitStage = 4u;
    GpuWriteDebugDword(L"InitStage", 4u);
    A830InitSmmu(ad);
    GpuFlushTelemetry(ad);

    ad->InitStage = 5u;
    GpuWriteDebugDword(L"InitStage", 5u);
    A830BootGmu(ad);
    GpuFlushTelemetry(ad);

    /* CRITICAL: Never touch GX core / RBBM / CP registers unless GMU booted AND GX PWR_ON == 1! */
    ad->GxGdscVal = MmioRd32(ad->GpuVa + A830_GXCLKCTL_OFF, GX_CLKCTL_GX_GDSCR);
    if (!ad->GmuBootOk || (ad->GxGdscVal & (1u << 31)) == 0u) {
        A830DisableClocksAndGdscs(ad);
        A830ReleaseGpuOnlyRails(ad);
        ad->InitStage = 0xE005u;
        GpuFlushTelemetry(ad);
        return TRUE;
    }

    ad->InitStage = 6u;
    GpuWriteDebugDword(L"InitStage", 6u);
    A830InitCoreAndRing(ad);

    ad->InitStage = 7u; /* Ready */
    GpuFlushTelemetry(ad);
    return TRUE;
#endif
}

/* =========================================================================
 * SM8750-AB CPUCP v2 + ARM SCMI Protocol 0x13 (CPU Frequency Boost & Governor)
 * Verified against stock haotian.dts (scmi-shmem@0 @ 0x17B4E000,
 * qcom,cpucp-v2 tx @ 0x17830000) & vendor_ramdisk/qcom_cpucp.ko (tx_off=0x104).
 * ========================================================================= */
static BOOLEAN A830ScmiCall(
    PHAOTIAN_GPU_ADAPTER ad,
    uint32_t protoId,
    uint32_t msgId,
    const uint32_t *reqWords,
    ULONG reqWordCount,
    uint32_t *respWords,
    ULONG maxRespWords,
    ULONG *outRespWords)
{
    if (!ad || !ad->ScmiShmemVa || !ad->CpucpTxVa) return FALSE;
    volatile uint32_t *shm = (volatile uint32_t *)ad->ScmiShmemVa;

    /* 1. Wait up to 20ms for channel_status bit0 (FREE) */
    BOOLEAN freeOk = FALSE;
    for (ULONG i = 0u; i < 200u; i++) {
        uint32_t st = shm[1];
        if (st == 0xFFFFFFFFu) return FALSE;
        if ((st & 1u) != 0u) { freeOk = TRUE; break; }
        KeStallExecutionProcessor(100u);
    }
    if (!freeOk) return FALSE;

    /* 2. Claim channel (clear FREE bit), write polling flags + header + payload */
    shm[1] = 0u; /* channel_status = BUSY */
    shm[4] = 0u; /* flags = 0 (polling mode, no completion IRQ required) */
    shm[5] = 4u + reqWordCount * 4u; /* length includes 4-byte msg_header */
    uint32_t tok = (ad->CpuScmiToken++) & 0x3FFu;
    shm[6] = (msgId & 0xFFu) | ((protoId & 0xFFu) << 10) | (tok << 18);
    for (ULONG i = 0u; i < reqWordCount; i++) {
        shm[7u + i] = reqWords[i];
    }
    GpuBarrier();

    /* 3. Ring qcom,cpucp-v2 TX channel 0 doorbell (tx_base + 0x104) */
    MmioWr32(ad->CpucpTxVa, HAOTIAN_CPUCP_TX_DB0_OFF, 1u);

    /* 4. Poll channel_status bit0 (FREE) up to 20ms */
    BOOLEAN doneOk = FALSE;
    for (ULONG i = 0u; i < 200u; i++) {
        GpuBarrier();
        uint32_t st = shm[1];
        if (st == 0xFFFFFFFFu) return FALSE;
        if ((st & 1u) != 0u) { doneOk = TRUE; break; }
        KeStallExecutionProcessor(100u);
    }
    if (!doneOk) return FALSE;

    uint32_t respLen = shm[5];
    ULONG nWords = (respLen >= 4u) ? ((respLen - 4u) / 4u) : 0u;
    if (nWords > 64u) nWords = 64u;
    if (outRespWords) *outRespWords = nWords;
    if (respWords && maxRespWords > 0u) {
        ULONG copyN = (nWords < maxRespWords) ? nWords : maxRespWords;
        for (ULONG i = 0u; i < copyN; i++) {
            respWords[i] = shm[7u + i];
        }
    }
    return (nWords >= 1u);
}

static BOOLEAN A830ScmiPerfGet(PHAOTIAN_GPU_ADAPTER ad, uint32_t domainId, uint32_t *outLvl)
{
    uint32_t req[1] = { domainId };
    uint32_t resp[4] = { 0 };
    ULONG n = 0u;
    if (!A830ScmiCall(ad, 0x13u, 0x08u /* PERF_LEVEL_GET */, req, 1u, resp, 4u, &n)) {
        return FALSE;
    }
    if (n < 2u || (int32_t)resp[0] != 0) return FALSE;
    if (outLvl) *outLvl = resp[1];
    return TRUE;
}

static BOOLEAN A830ScmiPerfSet(PHAOTIAN_GPU_ADAPTER ad, uint32_t domainId, uint32_t lvl)
{
    uint32_t req[2] = { domainId, lvl };
    uint32_t resp[2] = { 0 };
    ULONG n = 0u;
    if (!A830ScmiCall(ad, 0x13u, 0x07u /* PERF_LEVEL_SET */, req, 2u, resp, 2u, &n)) {
        return FALSE;
    }
    return (n >= 1u && (int32_t)resp[0] == 0);
}

static BOOLEAN A830ScmiPerfLimitsSet(PHAOTIAN_GPU_ADAPTER ad, uint32_t domainId, uint32_t rMax, uint32_t rMin)
{
    uint32_t req[3] = { domainId, rMax, rMin };
    uint32_t resp[2] = { 0 };
    ULONG n = 0u;
    if (!A830ScmiCall(ad, 0x13u, 0x05u /* PERF_LIMITS_SET */, req, 3u, resp, 2u, &n)) {
        return FALSE;
    }
    return (n >= 1u && (int32_t)resp[0] == 0);
}

static uint32_t A830ScmiQueryMaxLevel(
    PHAOTIAN_GPU_ADAPTER ad, uint32_t domainId, uint32_t bootLvl, uint32_t fallbackMax)
{
    /* SCMI PERF_DESCRIBE_LEVELS (msgId 0x04): req={domainId, levelIndex}
     * resp[0]=status, resp[1]=(num_remaining<<16)|num_returned.
     * On SM8750 SCMI v4.0 (0x40000), each level descriptor is 5 words (20 bytes:
     * perf_val, power_cost, latency_flags, indicative_freq_khz, level_index),
     * whereas v3.x uses 4 words and v1..v2 uses 3 words. Derive actual stride dynamically
     * from (n - 2) / numRet so we ALWAYS read perf_val and NEVER indicative_freq_khz! */
    uint32_t best = 0u;
    uint32_t totalLevels = 0u;
    uint32_t idx = 0u;
    BOOLEAN isIndexDomain = (bootLvl < 1000u) ? TRUE : FALSE;
    for (ULONG iter = 0u; iter < 16u; iter++) {
        uint32_t req[2] = { domainId, idx };
        uint32_t resp[64];
        ULONG n = 0u;
        if (!A830ScmiCall(ad, 0x13u, 0x04u, req, 2u, resp, 64u, &n) ||
            n < 2u || (int32_t)resp[0] != 0) {
            break;
        }
        uint32_t numRet = resp[1] & 0xFFFu;
        uint32_t numRem = (resp[1] >> 16) & 0xFFFFu;
        if (numRet == 0u) break;
        ULONG stride = (n > 2u) ? ((n - 2u) / numRet) : 3u;
        if (stride < 3u) stride = 3u;
        for (uint32_t i = 0u; i < numRet; i++) {
            ULONG wOff = 2u + i * stride;
            if (wOff < n) {
                uint32_t perfVal = resp[wOff];
                /* On index-based domains (bootLvl < 1000), ignore kHz fields (>1000) */
                if (!isIndexDomain || perfVal < 1000u) {
                    if (perfVal > best) best = perfVal;
                }
            }
        }
        totalLevels += numRet;
        idx += numRet;
        if (numRem == 0u) break;
    }
    if (isIndexDomain && best == 0u && totalLevels > 1u) {
        best = totalLevels - 1u;
    }
    return (best > 0u) ? best : fallbackMax;
}

static BOOLEAN A830ScmiBoostDomainToMax(PHAOTIAN_GPU_ADAPTER ad, uint32_t domainId, uint32_t candLvl, uint32_t *outApplied)
{
    /* Lift limits to candLvl and apply candLvl (NEVER probe above SCMI-reported candLvl:
     * on SM8750 Dom0, OPP 15 is accepted by CPUCP but throttles Perf cores from 3.53 GHz to ~800 MHz!).
     * Step down only if PERF_LEVEL_SET rejects candLvl. */
    uint32_t applied = 0u;
    BOOLEAN ok = FALSE;
    if (candLvl < 64u) {
        uint32_t top = candLvl;
        for (uint32_t probe = candLvl; probe >= 1u; probe--) {
            (void)A830ScmiPerfLimitsSet(ad, domainId, probe, 0u);
            if (A830ScmiPerfSet(ad, domainId, probe)) {
                top = probe;
                ok = TRUE;
                break;
            }
            if (probe == 1u) break;
        }
        applied = top;
    } else {
        (void)A830ScmiPerfLimitsSet(ad, domainId, candLvl, 0u);
        ok = A830ScmiPerfSet(ad, domainId, candLvl);
        applied = candLvl;
    }
    if (outApplied) *outApplied = applied;
    return ok;
}

static ULONG A830CpuBenchCoreUs(ULONG cpuIdx)
{
    /* Measure 500K dependent integer ALU ops pinned to cpuIdx at real-time priority (31)
     * across 3 short (~0.4ms) trials and take the MINIMUM, scaled x8 to 4M-op equivalent.
     * Completely eliminates boot-time thread preemption noise and reports true physical GHz! */
    PVOID curTh = KeGetCurrentThread();
    LONG oldPrio = KeSetPriorityThread(curTh, 31);
    KAFFINITY oldAff = KeSetSystemAffinityThreadEx((KAFFINITY)(1ULL << cpuIdx));
    LARGE_INTEGER freq;
    freq.QuadPart = 0;
    (void)KeQueryPerformanceCounter(&freq);
    int64_t qf = (freq.QuadPart > 0) ? freq.QuadPart : 19200000LL;

    ULONG minUs = 0xFFFFFFFFu;
    uint64_t sink = 0x123456789ABCDEF0ULL;
    for (ULONG trial = 0u; trial < 3u; trial++) {
        LARGE_INTEGER t0 = KeQueryPerformanceCounter(NULL);
        uint64_t x = sink ^ (uint64_t)trial;
        for (uint32_t i = 0u; i < 500000u; i++) {
            __asm__ __volatile__(
                "eor %0, %0, %0, ror #7\n\t"
                "add %0, %0, #1\n\t"
                : "+r"(x));
        }
        LARGE_INTEGER t1 = KeQueryPerformanceCounter(NULL);
        sink ^= x;
        int64_t dt = t1.QuadPart - t0.QuadPart;
        if (dt < 0) dt = 0;
        ULONG us = (ULONG)((dt * 1000000LL) / qf);
        if (us < minUs) minUs = us;
    }
    KeRevertToUserAffinityThreadEx(oldAff);
    (void)KeSetPriorityThread(curTh, oldPrio);
    if (sink == 0ULL) GpuBarrier(); /* keep loop live */
    return (minUs == 0xFFFFFFFFu) ? 0u : (minUs * 8u);
}

void A830CpuFreqInit(PHAOTIAN_GPU_ADAPTER ad)
{
    if (!ad || ad->CpuScmiVer != 0u) return;
    GpuWriteDebugDword(L"CpuScmiStage", 1u);
    PHYSICAL_ADDRESS pa;
    if (!ad->ScmiShmemVa) {
        pa.QuadPart = (LONGLONG)HAOTIAN_SCMI_SHMEM_PA;
        ad->ScmiShmemVa = (volatile uint8_t *)MmMapIoSpace(pa, HAOTIAN_SCMI_SHMEM_SIZE, MmNonCached);
    }
    if (!ad->CpucpTxVa) {
        pa.QuadPart = (LONGLONG)HAOTIAN_CPUCP_TX_PA;
        ad->CpucpTxVa = (volatile uint8_t *)MmMapIoSpace(pa, HAOTIAN_CPUCP_TX_SIZE, MmNonCached);
    }
    if (!ad->ScmiShmemVa || !ad->CpucpTxVa) {
        ad->CpuScmiStatus = 0xE001u;
        GpuWriteDebugDword(L"CpuScmiStatus", ad->CpuScmiStatus);
        return;
    }
    GpuWriteDebugDword(L"CpuScmiStage", 2u);

    uint32_t verResp[2] = { 0 };
    ULONG n = 0u;
    if (!A830ScmiCall(ad, 0x13u, 0x00u /* PROTOCOL_VERSION */, NULL, 0u, verResp, 2u, &n) ||
        n < 2u || (int32_t)verResp[0] != 0) {
        ad->CpuScmiStatus = 0xE002u;
        GpuWriteDebugDword(L"CpuScmiStatus", ad->CpuScmiStatus);
        return;
    }
    ad->CpuScmiVer = verResp[1];
    GpuWriteDebugDword(L"CpuScmiStage", 3u);

    /* Query total SCMI performance domains (Domain 0=6x Perf, Domain 1=2x Prime, Domain 2+=L3/DSU) */
    uint32_t attrResp[4] = { 0 };
    ULONG numDom = 2u;
    if (A830ScmiCall(ad, 0x13u, 0x01u /* PROTOCOL_ATTRIBUTES */, NULL, 0u, attrResp, 4u, &n) &&
        n >= 2u && (int32_t)attrResp[0] == 0) {
        uint32_t d = attrResp[1] & 0xFFFFu;
        if (d >= 2u && d <= 8u) numDom = d;
    }
    ad->CpuScmiNumDom = numDom;

    uint32_t d0 = 0u, d1 = 0u, d2 = 0u;
    BOOLEAN g0 = A830ScmiPerfGet(ad, 0u, &d0);
    BOOLEAN g1 = A830ScmiPerfGet(ad, 1u, &d1);
    if (numDom > 2u) (void)A830ScmiPerfGet(ad, 2u, &d2);
    ad->CpuDom0BootLvl = d0;
    ad->CpuDom1BootLvl = d1;
    ad->CpuDom2BootLvl = d2;
    if (!g0 && !g1) {
        ad->CpuScmiStatus = 0xE003u;
        GpuWriteDebugDword(L"CpuScmiVer", ad->CpuScmiVer);
        GpuWriteDebugDword(L"CpuScmiStatus", ad->CpuScmiStatus);
        return;
    }

    /* Pre-boost hardware cycle benchmark on CPU 0 (Perf) and CPU 6 (Prime) */
    ad->CpuPerfPreUs  = A830CpuBenchCoreUs(0u);
    ad->CpuPrimePreUs = A830CpuBenchCoreUs(6u);

    /* Dynamically discover TRUE max OPP level and save boot/idle OPP per domain */
    for (ULONG d = 0u; d < numDom && d < 8u; d++) {
        uint32_t bLvl = (d == 0u) ? d0 : ((d == 1u) ? d1 : d2);
        if (d > 2u) (void)A830ScmiPerfGet(ad, d, &bLvl);
        uint32_t fb = (bLvl >= 100000u) ? ((d == 0u) ? 3532800u : 4320000u)
                    : ((bLvl >= 1000u)  ? ((d == 0u) ? 3532u : 4320u) : ((d == 0u) ? 14u : 13u));
        ad->CpuDomMaxLvl[d]  = A830ScmiQueryMaxLevel(ad, d, bLvl, fb);
        ad->CpuDomIdleLvl[d] = bLvl;
    }

    /* Probe highest accepted OPP per domain while keeping dynamic min limit unlocked (rMin=0) */
    uint32_t applied0 = ad->CpuDomMaxLvl[0], applied1 = ad->CpuDomMaxLvl[1];
    BOOLEAN s0 = A830ScmiBoostDomainToMax(ad, 0u, ad->CpuDomMaxLvl[0], &applied0);
    BOOLEAN s1 = A830ScmiBoostDomainToMax(ad, 1u, ad->CpuDomMaxLvl[1], &applied1);
    ad->CpuDomMaxLvl[0] = applied0;
    ad->CpuDomMaxLvl[1] = applied1;
    ad->CpuDom0BoostLvl = applied0;
    ad->CpuDom1BoostLvl = applied1;
    /* Cool 3-tier Oryon v2 OPP targets (Idle / Cruise / Burst):
     * Keep Idle low-voltage (Dom0 ~OPP 3, Dom1 ~OPP 1) to prevent passive thermal buildup,
     * Cruise mid-band (Dom0 ~OPP 10, Dom1 ~OPP 7), and Burst at calibrated max. */
    ad->CpuDom0IdleLvl   = (applied0 >= 8u) ? (applied0 / 4u) : ((applied0 > 2u) ? 1u : 0u);
    ad->CpuDom1IdleLvl   = (d1 > 0u && d1 <= 2u) ? d1 : ((applied1 > 2u) ? 1u : 0u);
    ad->CpuDom0CruiseLvl = (applied0 >= 4u) ? ((applied0 * 2u) / 3u) : applied0;
    ad->CpuDom1CruiseLvl = (applied1 >= 4u) ? (applied1 / 2u) : applied1;
    ad->CpuDomIdleLvl[0] = ad->CpuDom0IdleLvl;
    ad->CpuDomIdleLvl[1] = ad->CpuDom1IdleLvl;
    for (ULONG d = 2u; d < numDom && d < 8u; d++) {
        if (ad->CpuDomMaxLvl[d] > 0u) {
            (void)A830ScmiPerfLimitsSet(ad, d, ad->CpuDomMaxLvl[d], 0u);
            if (ad->CpuDomIdleLvl[d] == 0u || ad->CpuDomIdleLvl[d] >= ad->CpuDomMaxLvl[d]) {
                ad->CpuDomIdleLvl[d] = (ad->CpuDomMaxLvl[d] > 2u) ? (ad->CpuDomMaxLvl[d] / 2u) : 1u;
            }
        }
    }
    ad->CpuScmiStatus = (s0 ? 1u : 0u) | (s1 ? 2u : 0u) | (g0 ? 4u : 0u) | (g1 ? 8u : 0u);

    /* One-time init calibration: sweep top 5 OPPs to identify the physically fastest non-throttled
     * boost OPP (avoiding CPUCP dummy/throttled top index), then immediately unlock limits (rMin=0)
     * and drop back to idle OPP so runtime scaling is purely on-demand boost! */
    if (s0 && applied0 > 1u && applied0 < 64u) {
        GpuSleepMs(3u);
        uint32_t bestLvl = applied0;
        ULONG bestUs = A830CpuBenchCoreUs(0u);
        for (ULONG step = 1u; step <= 4u && applied0 > step; step++) {
            uint32_t tryLvl = applied0 - (uint32_t)step;
            (void)A830ScmiPerfLimitsSet(ad, 0u, applied0, 0u);
            if (A830ScmiPerfSet(ad, 0u, tryLvl)) {
                GpuSleepMs(3u);
                ULONG tryUs = A830CpuBenchCoreUs(0u);
                if (tryUs + 150u < bestUs) {
                    bestUs = tryUs;
                    bestLvl = tryLvl;
                }
            }
        }
        applied0 = bestLvl;
        ad->CpuDomMaxLvl[0]  = applied0;
        ad->CpuDom0BoostLvl  = applied0;
        ad->CpuDom0IdleLvl   = (applied0 >= 8u) ? (applied0 / 4u) : ((applied0 > 2u) ? 1u : 0u);
        ad->CpuDom0CruiseLvl = (applied0 >= 4u) ? ((applied0 * 2u) / 3u) : applied0;
        ad->CpuDomIdleLvl[0] = ad->CpuDom0IdleLvl;
        (void)A830ScmiPerfLimitsSet(ad, 0u, applied0, 0u);
        ad->CpuPerfPostUs = bestUs;
    } else {
        ad->CpuPerfPostUs = A830CpuBenchCoreUs(0u);
    }

    if (s1 && applied1 > 1u && applied1 < 64u) {
        GpuSleepMs(3u);
        uint32_t bestLvl = applied1;
        ULONG bestUs = A830CpuBenchCoreUs(6u);
        for (ULONG step = 1u; step <= 4u && applied1 > step; step++) {
            uint32_t tryLvl = applied1 - (uint32_t)step;
            (void)A830ScmiPerfLimitsSet(ad, 1u, applied1, 0u);
            if (A830ScmiPerfSet(ad, 1u, tryLvl)) {
                GpuSleepMs(3u);
                ULONG tryUs = A830CpuBenchCoreUs(6u);
                if (tryUs + 150u < bestUs) {
                    bestUs = tryUs;
                    bestLvl = tryLvl;
                }
            }
        }
        applied1 = bestLvl;
        ad->CpuDomMaxLvl[1]  = applied1;
        ad->CpuDom1BoostLvl  = applied1;
        ad->CpuDom1IdleLvl   = (d1 > 0u && d1 <= 2u) ? d1 : ((applied1 > 2u) ? 1u : 0u);
        ad->CpuDom1CruiseLvl = (applied1 >= 4u) ? (applied1 / 2u) : applied1;
        ad->CpuDomIdleLvl[1] = ad->CpuDom1IdleLvl;
        (void)A830ScmiPerfLimitsSet(ad, 1u, applied1, 0u);
        ad->CpuPrimePostUs = bestUs;
    } else {
        ad->CpuPrimePostUs = A830CpuBenchCoreUs(6u);
    }

    /* Enter cool idle state after calibration; VSync/Present loop boosts on demand */
    ad->CpuFreqBoosted = TRUE;
    ad->CpuFreqLevel   = 2u;
    A830CpuFreqSetLevel(ad, 0u);
    (void)A830ScmiPerfGet(ad, 0u, &ad->CpuDom0CurLvl);
    (void)A830ScmiPerfGet(ad, 1u, &ad->CpuDom1CurLvl);
    if (numDom > 2u) (void)A830ScmiPerfGet(ad, 2u, &ad->CpuDom2CurLvl);

    GpuWriteDebugDword(L"CpuScmiVer",     ad->CpuScmiVer);
    GpuWriteDebugDword(L"CpuScmiStatus",  ad->CpuScmiStatus);
    GpuWriteDebugDword(L"CpuScmiNumDom",  ad->CpuScmiNumDom);
    GpuWriteDebugDword(L"CpuDom0BootLvl", ad->CpuDom0BootLvl);
    GpuWriteDebugDword(L"CpuDom1BootLvl", ad->CpuDom1BootLvl);
    GpuWriteDebugDword(L"CpuDom0MaxLvl",  ad->CpuDom0BoostLvl);
    GpuWriteDebugDword(L"CpuDom1MaxLvl",  ad->CpuDom1BoostLvl);
    GpuWriteDebugDword(L"CpuDom0IdleLvl", ad->CpuDom0IdleLvl);
    GpuWriteDebugDword(L"CpuDom1IdleLvl", ad->CpuDom1IdleLvl);
    GpuWriteDebugDword(L"CpuDom0CurLvl",  ad->CpuDom0CurLvl);
    GpuWriteDebugDword(L"CpuDom1CurLvl",  ad->CpuDom1CurLvl);
    GpuWriteDebugDword(L"CpuDom2BootLvl", ad->CpuDom2BootLvl);
    GpuWriteDebugDword(L"CpuDom2CurLvl",  ad->CpuDom2CurLvl);
    GpuWriteDebugDword(L"CpuPerfPreUs",   ad->CpuPerfPreUs);
    GpuWriteDebugDword(L"CpuPerfPostUs",  ad->CpuPerfPostUs);
    GpuWriteDebugDword(L"CpuPrimePreUs",  ad->CpuPrimePreUs);
    GpuWriteDebugDword(L"CpuPrimePostUs", ad->CpuPrimePostUs);
}

void A830CpuFreqSetLevel(PHAOTIAN_GPU_ADAPTER ad, ULONG level)
{
    if (!ad || !ad->ScmiShmemVa || !ad->CpucpTxVa || ad->CpuDom0BoostLvl == 0u) return;
    if (level > 2u) level = 2u;
    if (ad->CpuFreqLevel == level) return;

    KeWaitForSingleObject(&ad->ScmiMutex, Executive, KernelMode, FALSE, NULL);
    if (ad->CpuFreqLevel == level) {
        KeSetEvent(&ad->ScmiMutex, 0, FALSE);
        return;
    }

    /* 3-tier on-demand DVFS (0=Idle, 1=Cruise, 2=Burst): keeps rMin=0 unlocked for CPUCP
     * hardware thermal control while dropping voltage/frequency rapidly between UI bursts. */
    uint32_t t0 = (level == 2u) ? ad->CpuDom0BoostLvl : ((level == 1u) ? ad->CpuDom0CruiseLvl : ad->CpuDom0IdleLvl);
    uint32_t t1 = (level == 2u) ? ad->CpuDom1BoostLvl : ((level == 1u) ? ad->CpuDom1CruiseLvl : ad->CpuDom1IdleLvl);
    (void)A830ScmiPerfLimitsSet(ad, 0u, ad->CpuDom0BoostLvl, 0u);
    (void)A830ScmiPerfLimitsSet(ad, 1u, ad->CpuDom1BoostLvl, 0u);
    (void)A830ScmiPerfSet(ad, 0u, t0);
    (void)A830ScmiPerfSet(ad, 1u, t1);
    for (ULONG d = 2u; d < ad->CpuScmiNumDom && d < 8u; d++) {
        uint32_t td = (level == 2u) ? ad->CpuDomMaxLvl[d]
                    : ((level == 1u) ? ((ad->CpuDomMaxLvl[d] + ad->CpuDomIdleLvl[d]) / 2u)
                                     : ad->CpuDomIdleLvl[d]);
        if (td > 0u) {
            (void)A830ScmiPerfLimitsSet(ad, d, ad->CpuDomMaxLvl[d], 0u);
            (void)A830ScmiPerfSet(ad, d, td);
        }
    }
    ULONG prev = ad->CpuFreqLevel;
    ad->CpuFreqLevel   = level;
    ad->CpuFreqBoosted = (level >= 2u) ? TRUE : FALSE;
    ad->CpuDom0CurLvl  = t0;
    ad->CpuDom1CurLvl  = t1;
    if (level > prev) ad->CpuBoostUpCnt++;
    else              ad->CpuBoostDownCnt++;
    KeSetEvent(&ad->ScmiMutex, 0, FALSE);
}

void A830CpuFreqSetBoost(PHAOTIAN_GPU_ADAPTER ad, BOOLEAN boost)
{
    A830CpuFreqSetLevel(ad, boost ? 2u : 0u);
}

void A830CpuFreqVerify10s(PHAOTIAN_GPU_ADAPTER ad)
{
    if (!ad || !ad->ScmiShmemVa || !ad->CpucpTxVa || ad->CpuDom0BoostLvl == 0u) return;
    /* Report on-demand boost transition counters without forcing max-frequency lock */
    GpuWriteDebugDword(L"CpuBoostUpCnt",   ad->CpuBoostUpCnt);
    GpuWriteDebugDword(L"CpuBoostDownCnt", ad->CpuBoostDownCnt);
    GpuWriteDebugDword(L"CpuBoostHintCnt", ad->CpuBoostHintCnt);
}

void A830CpuFreqShutdown(PHAOTIAN_GPU_ADAPTER ad)
{
    if (!ad) return;
    if (ad->ScmiShmemVa && ad->CpucpTxVa && ad->CpuDom0IdleLvl != 0u) {
        A830CpuFreqSetBoost(ad, FALSE);
    }
    if (ad->CpucpTxVa)   { MmUnmapIoSpace((PVOID)ad->CpucpTxVa, HAOTIAN_CPUCP_TX_SIZE); ad->CpucpTxVa = NULL; }
    if (ad->ScmiShmemVa) { MmUnmapIoSpace((PVOID)ad->ScmiShmemVa, HAOTIAN_SCMI_SHMEM_SIZE); ad->ScmiShmemVa = NULL; }
}

static void FreeMdlCacheSlot(HAOTIAN_MDL_CACHE_SLOT *s)
{
    if (!s || !s->Mdl) return;
    if (s->KernelVa) {
        MmUnmapLockedPages(s->KernelVa, s->Mdl);
        s->KernelVa = NULL;
    }
    MmUnlockPages(s->Mdl);
    IoFreeMdl(s->Mdl);
    GpuMemZero(s, sizeof(*s));
}

void A830FlushMdlCache(PHAOTIAN_GPU_ADAPTER ad, PVOID targetProcess)
{
    if (!ad) return;
    KeWaitForSingleObject(&ad->MdlCacheMutex, Executive, KernelMode, FALSE, NULL);
    for (ULONG i = 0u; i < HAOTIAN_MDL_CACHE_SLOTS; i++) {
        if (ad->MdlCache[i].Mdl &&
            (!targetProcess || ad->MdlCache[i].OwnerProcess == targetProcess)) {
            FreeMdlCacheSlot(&ad->MdlCache[i]);
        }
    }
    KeSetEvent(&ad->MdlCacheMutex, 0, FALSE);
}

void A830HwShutdown(PHAOTIAN_GPU_ADAPTER ad)
{
    if (!ad) return;
    A830CpuFreqShutdown(ad);
    A830FlushMdlCache(ad, NULL);

    if (ad->GpuVa) {
        if (ad->SqeBootOk) {
            GpuRegWr(ad, REG_A8XX_CP_SQE_CNTL, 0u);
            GpuRegWr(ad, REG_A8XX_RBBM_INT_0_MASK, 0u);
        }
        if (ad->GmuBootOk) {
            GpuRegWr(ad, REG_A6XX_GMU_CM3_SYSRESET, 1u);
        }
    }

    /* Free any remaining user BOs */
    for (uint32_t i = 0; i < HAOTIAN_GPU_MAX_BOS; i++) {
        if (ad->Bos[i].InUse) {
            GpuFreeDma(&ad->Bos[i].Dma);
            ad->Bos[i].InUse = FALSE;
        }
    }

    GpuFreeDma(&ad->RingDma);
    GpuFreeDma(&ad->FenceDma);
    GpuFreeDma(&ad->SqeDma);
    GpuFreeDma(&ad->AqeDma);
    GpuFreeDma(&ad->GmuMemDma);
    GpuFreeDma(&ad->GmuPtDma);

    if (ad->FbVa)       { MmUnmapIoSpace((PVOID)ad->FbVa, ad->FbMapSize ? ad->FbMapSize : ad->FbSize); ad->FbVa = NULL; ad->FbMapSize = 0u; }
    if (ad->RscVa)      { MmUnmapIoSpace((PVOID)ad->RscVa, A830_APPS_RSC_SIZE); ad->RscVa = NULL; }
    if (ad->QfpromVa)   { MmUnmapIoSpace((PVOID)ad->QfpromVa, A830_QFPROM_SIZE); ad->QfpromVa = NULL; }
    if (ad->GccGpuVa)   { MmUnmapIoSpace((PVOID)ad->GccGpuVa, A830_GCC_GPU_SIZE); ad->GccGpuVa = NULL; }
    if (ad->GccVote0Va) { MmUnmapIoSpace((PVOID)ad->GccVote0Va, A830_GCC_VOTE0_SIZE); ad->GccVote0Va = NULL; }
    if (ad->SmmuVa)     { MmUnmapIoSpace((PVOID)ad->SmmuVa, A830_SMMU_SIZE); ad->SmmuVa = NULL; }
    if (ad->GpuVa)      { MmUnmapIoSpace((PVOID)ad->GpuVa, A830_GPU_MAP_SIZE); ad->GpuVa = NULL; }
}

/* =========================================================================
 * Interrupt Handler & Framebuffer Blit Helper
 * ========================================================================= */
BOOLEAN A830HandleInterrupt(PHAOTIAN_GPU_ADAPTER ad)
{
    if (!ad || !ad->GpuVa || !ad->SqeBootOk) return FALSE;
    uint32_t st = GpuRegRd(ad, REG_A8XX_RBBM_INT_0_STATUS);
    if (st == 0u || st == 0xFFFFFFFFu) return FALSE;

    GpuRegWr(ad, REG_A8XX_RBBM_INT_CLEAR_CMD, st);
    ad->IrqCount++;
    (void)A830ReadCompletedFence(ad);
    return TRUE;
}

void A830SetDisplayBlanked(PHAOTIAN_GPU_ADAPTER ad, BOOLEAN blank)
{
    if (!ad) return;
    KeWaitForSingleObject(&ad->MdlCacheMutex, Executive, KernelMode, FALSE, NULL);
    if (ad->DisplayBlanked == blank) {
        KeSetEvent(&ad->MdlCacheMutex, 0, FALSE);
        return;
    }
    ad->DisplayBlanked = blank;
    if (ad->FbVa && ad->FbSize > 0u) {
        volatile uint64_t *dst = (volatile uint64_t *)ad->FbVa;
        SIZE_T qwords = ad->FbSize >> 3;
        if (blank) {
            /* AMOLED screen-off: drive every pixel to pure black (0x00000000) while preserving
             * ad->FbShadow intact so wake restores the frame instantaneously with zero flicker. */
            for (SIZE_T i = 0; i < qwords; i++) {
                dst[i] = 0ULL;
            }
            ad->DispBlankCount++;
        } else if (ad->FbShadow && ad->FbShadowValid) {
            const uint64_t *src = (const uint64_t *)ad->FbShadow;
            for (SIZE_T i = 0; i < qwords; i++) {
                dst[i] = src[i];
            }
        }
        GpuBarrier();
    }
    ULONG blankCnt = ad->DispBlankCount;
    KeSetEvent(&ad->MdlCacheMutex, 0, FALSE);
    GpuWriteDebugDword(L"DisplayBlanked", blank ? 1u : 0u);
    if (blank) {
        GpuWriteDebugDword(L"DispBlankCount", blankCnt);
    }
}

void A830PresentBufferToFb(PHAOTIAN_GPU_ADAPTER ad, const UCHAR *src,
                           ULONG srcW, ULONG srcH, ULONG srcStride,
                           ULONG dstX, ULONG dstY, ULONG format)
{
        if (!ad || !src || srcW == 0u || srcH == 0u || ad->DisplayBlanked) return;
    if (!ad->FbVa) {
        ad->FbVa = (volatile uint8_t *)MmMapIoSpace(ad->FbPhys, ad->FbSize, MmWriteCombined);
        if (!ad->FbVa) return;
    }
    if (dstX >= ad->FbWidth || dstY >= ad->FbHeight) return;

    ULONG copyW = srcW;
    ULONG copyH = srcH;
    if (dstX + copyW > ad->FbWidth)  copyW = ad->FbWidth - dstX;
    if (dstY + copyH > ad->FbHeight) copyH = ad->FbHeight - dstY;

    for (ULONG y = 0; y < copyH; y++) {
        const uint32_t *sRow = (const uint32_t *)(src + (SIZE_T)y * srcStride);
        volatile uint32_t *dRow = (volatile uint32_t *)(ad->FbVa + (SIZE_T)(dstY + y) * ad->FbStride) + dstX;
        if (format == 0u) {
            /* B8G8R8A8 direct copy */
            for (ULONG x = 0; x < copyW; x++) {
                dRow[x] = sRow[x];
            }
        } else {
            /* R8G8B8A8 -> B8G8R8A8 channel swap */
            for (ULONG x = 0; x < copyW; x++) {
                uint32_t px = sRow[x];
                dRow[x] = (px & 0xFF00FF00u) | ((px & 0x000000FFu) << 16) | ((px >> 16) & 0x000000FFu);
            }
        }
    }
    GpuBarrier();
    ad->PresentsCount++;
}

/* =========================================================================
 * Shared KMD <-> UMD Escape Handler (Turnip Vulkan ICD & DirectX 12 UMD)
 * ========================================================================= */
static HAOTIAN_GPU_BO *FindBoLocked(PHAOTIAN_GPU_ADAPTER ad, uint32_t handle)
{
    if (handle == 0u) return NULL;
    for (uint32_t i = 0; i < HAOTIAN_GPU_MAX_BOS; i++) {
        if (ad->Bos[i].InUse && ad->Bos[i].Handle == handle) {
            return &ad->Bos[i];
        }
    }
    return NULL;
}

typedef uint64_t __attribute__((__may_alias__)) htn_u64_alias_t;

static ULONG BlitNativeRowDiff(
    volatile uint32_t *fbRow,
    uint32_t *shRow,
    const uint32_t *sRow,
    ULONG xStart,
    ULONG width,
    ULONG format,
    BOOLEAN useDiff)
{
    ULONG writtenBytes = 0u;
    ULONG x = 0u;

    if (format == 0u && shRow) {
        /* Process in 32-pixel (128B = 2 cache lines) super-blocks with 256B/320B-ahead prefetch,
         * skipping unchanged 64B halves independently before emitting stnp streaming WC stores. */
        for (; x + 32u <= width; x += 32u) {
            const htn_u64_alias_t *s64  = (const htn_u64_alias_t *)(sRow + x);
            htn_u64_alias_t       *sh64 = (htn_u64_alias_t *)(shRow + xStart + x);
            __asm__ __volatile__(
                "prfm pldl1keep, [%0, #256]\n\t"
                "prfm pldl1keep, [%0, #320]"
                :: "r"(s64));
            if (useDiff) {
                __asm__ __volatile__(
                    "prfm pldl1keep, [%0, #256]\n\t"
                    "prfm pldl1keep, [%0, #320]"
                    :: "r"(sh64));
            }
            for (ULONG h = 0u; h < 2u; h++) {
                const htn_u64_alias_t *cs  = s64  + (h * 8u);
                htn_u64_alias_t       *csh = sh64 + (h * 8u);
                uint64_t v0, v1, v2, v3, v4, v5, v6, v7;
                __asm__ __volatile__(
                    "ldp %0, %1, [%8, #0]\n\t"
                    "ldp %2, %3, [%8, #16]\n\t"
                    "ldp %4, %5, [%8, #32]\n\t"
                    "ldp %6, %7, [%8, #48]\n\t"
                    : "=&r"(v0), "=&r"(v1), "=&r"(v2), "=&r"(v3),
                      "=&r"(v4), "=&r"(v5), "=&r"(v6), "=&r"(v7)
                    : "r"(cs)
                    : "memory");
                if (useDiff) {
                    uint64_t s0, s1, s2, s3, s4, s5, s6, s7;
                    __asm__ __volatile__(
                        "ldp %0, %1, [%8, #0]\n\t"
                        "ldp %2, %3, [%8, #16]\n\t"
                        "ldp %4, %5, [%8, #32]\n\t"
                        "ldp %6, %7, [%8, #48]\n\t"
                        : "=&r"(s0), "=&r"(s1), "=&r"(s2), "=&r"(s3),
                          "=&r"(s4), "=&r"(s5), "=&r"(s6), "=&r"(s7)
                        : "r"(csh)
                        : "memory");
                    uint64_t diff = (v0 ^ s0) | (v1 ^ s1) | (v2 ^ s2) | (v3 ^ s3) |
                                    (v4 ^ s4) | (v5 ^ s5) | (v6 ^ s6) | (v7 ^ s7);
                    if (diff == 0ULL) continue;
                }
                __asm__ __volatile__(
                    "stp %0, %1, [%8, #0]\n\t"
                    "stp %2, %3, [%8, #16]\n\t"
                    "stp %4, %5, [%8, #32]\n\t"
                    "stp %6, %7, [%8, #48]\n\t"
                    :: "r"(v0), "r"(v1), "r"(v2), "r"(v3),
                       "r"(v4), "r"(v5), "r"(v6), "r"(v7), "r"(csh)
                    : "memory");
                volatile uint8_t *d8 = (volatile uint8_t *)(fbRow + xStart + x + h * 16u);
                __asm__ __volatile__(
                    "stnp %0, %1, [%8, #0]\n\t"
                    "stnp %2, %3, [%8, #16]\n\t"
                    "stnp %4, %5, [%8, #32]\n\t"
                    "stnp %6, %7, [%8, #48]\n\t"
                    :: "r"(v0), "r"(v1), "r"(v2), "r"(v3),
                       "r"(v4), "r"(v5), "r"(v6), "r"(v7), "r"(d8)
                    : "memory");
                writtenBytes += 64u;
            }
        }
        /* Remaining 16-pixel (64B) cache-line chunk */
        for (; x + 16u <= width; x += 16u) {
            const htn_u64_alias_t *s64  = (const htn_u64_alias_t *)(sRow + x);
            htn_u64_alias_t       *sh64 = (htn_u64_alias_t *)(shRow + xStart + x);
            uint64_t v0 = s64[0], v1 = s64[1], v2 = s64[2], v3 = s64[3];
            uint64_t v4 = s64[4], v5 = s64[5], v6 = s64[6], v7 = s64[7];
            if (useDiff) {
                uint64_t diff = (v0 ^ sh64[0]) | (v1 ^ sh64[1]) |
                                (v2 ^ sh64[2]) | (v3 ^ sh64[3]) |
                                (v4 ^ sh64[4]) | (v5 ^ sh64[5]) |
                                (v6 ^ sh64[6]) | (v7 ^ sh64[7]);
                if (diff == 0ULL) continue;
            }
            sh64[0] = v0; sh64[1] = v1; sh64[2] = v2; sh64[3] = v3;
            sh64[4] = v4; sh64[5] = v5; sh64[6] = v6; sh64[7] = v7;
            volatile uint8_t *d8 = (volatile uint8_t *)(fbRow + xStart + x);
            __asm__ __volatile__(
                "stnp %0, %1, [%8, #0]\n\t"
                "stnp %2, %3, [%8, #16]\n\t"
                "stnp %4, %5, [%8, #32]\n\t"
                "stnp %6, %7, [%8, #48]\n\t"
                :: "r"(v0), "r"(v1), "r"(v2), "r"(v3),
                   "r"(v4), "r"(v5), "r"(v6), "r"(v7), "r"(d8)
                : "memory");
            writtenBytes += 64u;
        }
        for (; x + 2u <= width; x += 2u) {
            uint64_t v = *(const htn_u64_alias_t *)(sRow + x);
            htn_u64_alias_t *sh64 = (htn_u64_alias_t *)(shRow + xStart + x);
            if (useDiff && *sh64 == v) continue;
            *sh64 = v;
            *(volatile htn_u64_alias_t *)(fbRow + xStart + x) = v;
            writtenBytes += 8u;
        }
        if (x < width) {
            uint32_t px = sRow[x];
            if (!useDiff || shRow[xStart + x] != px) {
                shRow[xStart + x] = px;
                fbRow[xStart + x] = px;
                writtenBytes += 4u;
            }
        }
        return writtenBytes;
    }

    if (format == 0u) {
        for (; x + 16u <= width; x += 16u) {
            const htn_u64_alias_t *s64 = (const htn_u64_alias_t *)(sRow + x);
            volatile htn_u64_alias_t *d64 = (volatile htn_u64_alias_t *)(fbRow + xStart + x);
            d64[0] = s64[0]; d64[1] = s64[1]; d64[2] = s64[2]; d64[3] = s64[3];
            d64[4] = s64[4]; d64[5] = s64[5]; d64[6] = s64[6]; d64[7] = s64[7];
            writtenBytes += 64u;
        }
        for (; x + 2u <= width; x += 2u) {
            *(volatile htn_u64_alias_t *)(fbRow + xStart + x) = *(const htn_u64_alias_t *)(sRow + x);
            writtenBytes += 8u;
        }
        if (x < width) {
            fbRow[xStart + x] = sRow[x];
            writtenBytes += 4u;
        }
    } else {
        for (x = 0u; x < width; x++) {
            uint32_t px = sRow[x];
            uint32_t sw = (px & 0xFF00FF00u) | ((px & 0x000000FFu) << 16) | ((px >> 16) & 0x000000FFu);
            if (!shRow || !useDiff || shRow[xStart + x] != sw) {
                if (shRow) shRow[xStart + x] = sw;
                fbRow[xStart + x] = sw;
                writtenBytes += 4u;
            }
        }
    }
    return writtenBytes;
}

static ULONG BlitScaledRotatedBoxRange(
    PHAOTIAN_GPU_ADAPTER ad,
    const UCHAR *srcBase, ULONG pinY0, ULONG pinY1,
    ULONG srcW, ULONG srcH, ULONG srcS, ULONG format, ULONG rot,
    ULONG px0, ULONG py0, ULONG px1, ULONG py1, BOOLEAN useDiff);

static void A830BlitRunStripes(PHAOTIAN_GPU_ADAPTER ad)
{
    LONG endY        = ad->BlitEndY;
    ULONG pinY0      = ad->BlitPinY0;
    ULONG srcS       = ad->BlitSrcS;
    ULONG fbS        = ad->BlitFbS;
    ULONG x0         = ad->BlitX0;
    ULONG rw         = ad->BlitWidth;
    ULONG fmt        = ad->BlitFormat;
    BOOLEAN useDiff  = ad->BlitUseDiff;
    BOOLEAN scaled   = ad->BlitScaled;
    const UCHAR *src = ad->BlitSrcBase;
    ULONG localBytes = 0u;

    for (;;) {
        LONG y0 = __atomic_fetch_add(&ad->BlitCurY, 64, __ATOMIC_ACQ_REL);
        if (y0 >= endY) break;
        LONG y1 = y0 + 64;
        if (y1 > endY) y1 = endY;
        if (scaled) {
            localBytes += BlitScaledRotatedBoxRange(
                ad, src, pinY0, ad->BlitPinY1, ad->BlitSrcW, ad->BlitSrcH,
                srcS, fmt, ad->BlitRot, x0, (ULONG)y0, x0 + rw, (ULONG)y1, useDiff);
        } else {
            for (LONG y = y0; y < y1; y++) {
                const uint32_t *sRow = (const uint32_t *)(src + (SIZE_T)((ULONG)y - pinY0) * srcS) + x0;
                volatile uint32_t *dRow = (volatile uint32_t *)(ad->FbVa + (SIZE_T)(ULONG)y * fbS);
                uint32_t *shRow = ad->FbShadow ? (uint32_t *)(ad->FbShadow + (SIZE_T)(ULONG)y * fbS) : NULL;
                localBytes += BlitNativeRowDiff(dRow, shRow, sRow, x0, rw, fmt, useDiff);
            }
        }
    }
    if (localBytes > 0u) {
        __atomic_fetch_add(&ad->BlitWrittenBytes, localBytes, __ATOMIC_RELAXED);
    }
}

static ULONG A830DispatchBlitWorkers(PHAOTIAN_GPU_ADAPTER ad, ULONG y0, ULONG y1)
{
    ad->BlitEndY         = (LONG)y1;
    ad->BlitWrittenBytes = 0u;
    __atomic_store_n(&ad->BlitCurY, (LONG)y0, __ATOMIC_RELEASE);
    __atomic_store_n(&ad->BlitRemaining, 3, __ATOMIC_RELEASE);
    for (ULONG i = 0u; i < 3u; i++) {
        KeSetEvent(&ad->BlitStartEvents[i], 0, FALSE);
    }
    A830BlitRunStripes(ad);
    if (__atomic_load_n(&ad->BlitRemaining, __ATOMIC_ACQUIRE) > 0) {
        KeWaitForSingleObject(&ad->BlitDoneEvent, Executive, KernelMode, FALSE, NULL);
    }
    return ad->BlitWrittenBytes;
}

static VOID A830BlitWorkerThread(PVOID ctx)
{
    struct {
        PHAOTIAN_GPU_ADAPTER Ad;
        ULONG Idx;
    } *w = ctx;
    PHAOTIAN_GPU_ADAPTER ad = w->Ad;
    ULONG idx = w->Idx;
    (void)KeSetPriorityThread(KeGetCurrentThread(), 16);
    while (!ad->Stopping) {
        KeWaitForSingleObject(&ad->BlitStartEvents[idx], Executive, KernelMode, FALSE, NULL);
        if (ad->Stopping) break;
        A830BlitRunStripes(ad);
        if (__atomic_sub_fetch(&ad->BlitRemaining, 1, __ATOMIC_ACQ_REL) == 0) {
            KeSetEvent(&ad->BlitDoneEvent, 0, FALSE);
        }
    }
    PsTerminateSystemThread(STATUS_SUCCESS);
}

void A830StartBlitWorkers(PHAOTIAN_GPU_ADAPTER ad)
{
    if (!ad || ad->BlitWorkersReady) return;
    KeInitializeEvent(&ad->BlitDoneEvent, SynchronizationEvent, FALSE);
    ULONG okCnt = 0u;
    for (ULONG i = 0u; i < 3u; i++) {
        KeInitializeEvent(&ad->BlitStartEvents[i], SynchronizationEvent, FALSE);
        ad->BlitCtx[i].Ad  = ad;
        ad->BlitCtx[i].Idx = i;
        if (NT_SUCCESS(PsCreateSystemThread(&ad->BlitThreadHandles[i], 0x001F03FFu, NULL, NULL, NULL,
                                            (PVOID)A830BlitWorkerThread, &ad->BlitCtx[i]))) {
            ObReferenceObjectByHandle(ad->BlitThreadHandles[i], 0x00100000u, NULL, KernelMode,
                                      &ad->BlitThreadObjs[i], NULL);
            okCnt++;
        }
    }
    if (okCnt == 3u) {
        ad->BlitWorkersReady = 1;
    }
}

void A830StopBlitWorkers(PHAOTIAN_GPU_ADAPTER ad)
{
    if (!ad) return;
    ad->BlitWorkersReady = 0;
    ad->Stopping = TRUE;
    for (ULONG i = 0u; i < 3u; i++) {
        if (ad->BlitThreadObjs[i]) {
            KeSetEvent(&ad->BlitStartEvents[i], 0, FALSE);
        }
    }
    for (ULONG i = 0u; i < 3u; i++) {
        if (ad->BlitThreadObjs[i]) {
            KeWaitForSingleObject(ad->BlitThreadObjs[i], Executive, KernelMode, FALSE, NULL);
            ObfDereferenceObject(ad->BlitThreadObjs[i]);
            ad->BlitThreadObjs[i] = NULL;
        }
        if (ad->BlitThreadHandles[i]) {
            ZwClose(ad->BlitThreadHandles[i]);
            ad->BlitThreadHandles[i] = NULL;
        }
    }
}

static ULONG A830BlitNativeRect(
    PHAOTIAN_GPU_ADAPTER ad,
    const UCHAR *srcBase, ULONG pinY0, ULONG srcS, ULONG fbS,
    ULONG x0, ULONG y0, ULONG rw, ULONG y1, ULONG format, BOOLEAN useDiff)
{
    if (y1 <= y0 || rw == 0u) return 0u;
    if (ad->BlitWorkersReady && (y1 - y0) >= 256u && rw >= 256u) {
        ad->BlitSrcBase = srcBase;
        ad->BlitPinY0   = pinY0;
        ad->BlitSrcS    = srcS;
        ad->BlitFbS     = fbS;
        ad->BlitX0      = x0;
        ad->BlitWidth   = rw;
        ad->BlitFormat  = format;
        ad->BlitUseDiff = useDiff;
        ad->BlitScaled  = FALSE;
        return A830DispatchBlitWorkers(ad, y0, y1);
    }
    ULONG writtenBytes = 0u;
    for (ULONG y = y0; y < y1; y++) {
        const uint32_t *sRow = (const uint32_t *)(srcBase + (SIZE_T)(y - pinY0) * srcS) + x0;
        volatile uint32_t *dRow = (volatile uint32_t *)(ad->FbVa + (SIZE_T)y * fbS);
        uint32_t *shRow = ad->FbShadow ? (uint32_t *)(ad->FbShadow + (SIZE_T)y * fbS) : NULL;
        writtenBytes += BlitNativeRowDiff(dRow, shRow, sRow, x0, rw, format, useDiff);
    }
    return writtenBytes;
}

static void MapSrcRectToPanel(
    int32_t x0, int32_t y0, int32_t x1, int32_t y1,
    ULONG srcW, ULONG srcH, ULONG fbW, ULONG fbH, ULONG rot,
    ULONG *outPx0, ULONG *outPy0, ULONG *outPx1, ULONG *outPy1)
{
    int32_t px0, py0, px1, py1;
    if (rot == 2u) {
        py0 = (int32_t)(((int64_t)x0 * fbH) / (int64_t)srcW);
        py1 = (int32_t)(((int64_t)x1 * fbH + (int64_t)srcW - 1) / (int64_t)srcW);
        px0 = (int32_t)fbW - (int32_t)(((int64_t)y1 * fbW + (int64_t)srcH - 1) / (int64_t)srcH);
        px1 = (int32_t)fbW - (int32_t)(((int64_t)y0 * fbW) / (int64_t)srcH);
    } else if (rot == 3u) {
        px0 = (int32_t)fbW - (int32_t)(((int64_t)x1 * fbW + (int64_t)srcW - 1) / (int64_t)srcW);
        px1 = (int32_t)fbW - (int32_t)(((int64_t)x0 * fbW) / (int64_t)srcW);
        py0 = (int32_t)fbH - (int32_t)(((int64_t)y1 * fbH + (int64_t)srcH - 1) / (int64_t)srcH);
        py1 = (int32_t)fbH - (int32_t)(((int64_t)y0 * fbH) / (int64_t)srcH);
    } else if (rot == 4u) {
        px0 = (int32_t)(((int64_t)y0 * fbW) / (int64_t)srcH);
        px1 = (int32_t)(((int64_t)y1 * fbW + (int64_t)srcH - 1) / (int64_t)srcH);
        py0 = (int32_t)fbH - (int32_t)(((int64_t)x1 * fbH + (int64_t)srcW - 1) / (int64_t)srcW);
        py1 = (int32_t)fbH - (int32_t)(((int64_t)x0 * fbH) / (int64_t)srcW);
    } else {
        px0 = (int32_t)(((int64_t)x0 * fbW) / (int64_t)srcW);
        px1 = (int32_t)(((int64_t)x1 * fbW + (int64_t)srcW - 1) / (int64_t)srcW);
        py0 = (int32_t)(((int64_t)y0 * fbH) / (int64_t)srcH);
        py1 = (int32_t)(((int64_t)y1 * fbH + (int64_t)srcH - 1) / (int64_t)srcH);
    }
    if (px0 < 0) px0 = 0;
    if (py0 < 0) py0 = 0;
    if (px1 > (int32_t)fbW) px1 = (int32_t)fbW;
    if (py1 > (int32_t)fbH) py1 = (int32_t)fbH;
    px0 &= ~1;
    *outPx0 = (ULONG)px0;
    *outPy0 = (ULONG)py0;
    *outPx1 = (ULONG)px1;
    *outPy1 = (ULONG)py1;
}

static __attribute__((noinline)) ULONG BlitScaledRotatedBoxRange(
    PHAOTIAN_GPU_ADAPTER ad,
    const UCHAR *srcBase, ULONG pinY0, ULONG pinY1,
    ULONG srcW, ULONG srcH, ULONG srcS, ULONG format, ULONG rot,
    ULONG px0, ULONG py0, ULONG px1, ULONG py1, BOOLEAN useDiff)
{
    ULONG fbW = ad->FbWidth  ? ad->FbWidth  : HAOTIAN_GOP_WIDTH;
    ULONG fbH = ad->FbHeight ? ad->FbHeight : HAOTIAN_GOP_HEIGHT;
    ULONG fbS = ad->FbStride ? ad->FbStride : (fbW * 4u);
    ULONG writtenBytes = 0u;
    uint32_t tile[16][16];

    /* Exact 32.32 fixed-point reciprocal: ((idx * ceil(src * 2^32 / fb)) >> 32) == (idx * src) / fb
     * bit-for-bit for all 0 <= idx < fb <= 65535 (eliminates 2x 64-bit udiv per pixel with zero drift). */
    ULONG limX = (rot == 2u || rot == 4u) ? srcH : srcW;
    ULONG limY = (rot == 2u || rot == 4u) ? srcW : srcH;
    uint64_t stepX_fp = (((uint64_t)limX << 32) + (uint64_t)fbW - 1ULL) / (uint64_t)fbW;
    uint64_t stepY_fp = (((uint64_t)limY << 32) + (uint64_t)fbH - 1ULL) / (uint64_t)fbH;

    for (ULONG by = py0; by < py1; by += 16u) {
        ULONG th = (by + 16u <= py1) ? 16u : (py1 - by);
        ULONG rowMap[16];
        for (ULONG ly = 0u; ly < th; ly++) {
            ULONG py = by + ly;
            ULONG idxY = (rot == 3u || rot == 4u) ? (fbH - 1u - py) : py;
            ULONG v = (ULONG)(((uint64_t)idxY * stepY_fp) >> 32);
            if (v >= limY) v = limY - 1u;
            rowMap[ly] = v;
        }
        for (ULONG bx = px0; bx < px1; bx += 16u) {
            ULONG tw = (bx + 16u <= px1) ? 16u : (px1 - bx);
            ULONG colMap[16];
            for (ULONG lx = 0u; lx < tw; lx++) {
                ULONG px = bx + lx;
                ULONG idxX = (rot == 2u || rot == 3u) ? (fbW - 1u - px) : px;
                ULONG v = (ULONG)(((uint64_t)idxX * stepX_fp) >> 32);
                if (v >= limX) v = limX - 1u;
                colMap[lx] = v;
            }
            /* Gather 16x16 panel tile from source space using precomputed row/col maps */
            if (rot == 2u || rot == 4u) {
                for (ULONG lx = 0u; lx < tw; lx++) {
                    ULONG sy = colMap[lx];
                    if (sy < pinY0) sy = pinY0;
                    if (sy >= pinY1) sy = pinY1 - 1u;
                    const uint32_t *sRow = (const uint32_t *)(srcBase + (SIZE_T)(sy - pinY0) * srcS);
                    for (ULONG ly = 0u; ly < th; ly++) {
                        uint32_t c = sRow[rowMap[ly]];
                        if (format != 0u) {
                            c = (c & 0xFF00FF00u) | ((c & 0x000000FFu) << 16) | ((c >> 16) & 0x000000FFu);
                        }
                        tile[ly][lx] = c;
                    }
                }
            } else {
                for (ULONG ly = 0u; ly < th; ly++) {
                    ULONG sy = rowMap[ly];
                    if (sy < pinY0) sy = pinY0;
                    if (sy >= pinY1) sy = pinY1 - 1u;
                    const uint32_t *sRow = (const uint32_t *)(srcBase + (SIZE_T)(sy - pinY0) * srcS);
                    for (ULONG lx = 0u; lx < tw; lx++) {
                        uint32_t c = sRow[colMap[lx]];
                        if (format != 0u) {
                            c = (c & 0xFF00FF00u) | ((c & 0x000000FFu) << 16) | ((c >> 16) & 0x000000FFu);
                        }
                        tile[ly][lx] = c;
                    }
                }
            }
            /* Row-wise WB diff skip + 64-bit WC stores to FbVa */
            for (ULONG ly = 0u; ly < th; ly++) {
                ULONG py = by + ly;
                volatile uint32_t *dRow = (volatile uint32_t *)(ad->FbVa + (SIZE_T)py * fbS) + bx;
                uint32_t *shRow = ad->FbShadow
                    ? ((uint32_t *)(ad->FbShadow + (SIZE_T)py * fbS) + bx)
                    : NULL;
                const uint32_t *tRow = &tile[ly][0];
                if (shRow && useDiff) {
                    BOOLEAN same = TRUE;
                    for (ULONG lx = 0u; lx < tw; lx++) {
                        if (shRow[lx] != tRow[lx]) { same = FALSE; break; }
                    }
                    if (same) continue;
                }
                if (shRow) {
                    for (ULONG lx = 0u; lx < tw; lx++) shRow[lx] = tRow[lx];
                }
                if (tw == 16u) {
                    const htn_u64_alias_t *t64 = (const htn_u64_alias_t *)tRow;
                    volatile uint8_t *d8 = (volatile uint8_t *)dRow;
                    __asm__ __volatile__(
                        "stnp %0, %1, [%8, #0]\n\t"
                        "stnp %2, %3, [%8, #16]\n\t"
                        "stnp %4, %5, [%8, #32]\n\t"
                        "stnp %6, %7, [%8, #48]\n\t"
                        :: "r"(t64[0]), "r"(t64[1]), "r"(t64[2]), "r"(t64[3]),
                           "r"(t64[4]), "r"(t64[5]), "r"(t64[6]), "r"(t64[7]), "r"(d8)
                        : "memory");
                } else {
                    ULONG lx = 0u;
                    for (; lx + 2u <= tw; lx += 2u) {
                        *(volatile htn_u64_alias_t *)(dRow + lx) = *(const htn_u64_alias_t *)(tRow + lx);
                    }
                    if (lx < tw) dRow[lx] = tRow[lx];
                }
                writtenBytes += tw * 4u;
            }
        }
    }
    return writtenBytes;
}

static ULONG BlitScaledRotatedBox(
    PHAOTIAN_GPU_ADAPTER ad,
    const UCHAR *srcBase, ULONG pinY0, ULONG pinY1,
    ULONG srcW, ULONG srcH, ULONG srcS, ULONG format, ULONG rot,
    ULONG px0, ULONG py0, ULONG px1, ULONG py1, BOOLEAN useDiff)
{
    if (py1 <= py0 || px1 <= px0) return 0u;
    if (ad->BlitWorkersReady && (py1 - py0) >= 256u && (px1 - px0) >= 256u) {
        ULONG fbW = ad->FbWidth ? ad->FbWidth : HAOTIAN_GOP_WIDTH;
        ad->BlitSrcBase = srcBase;
        ad->BlitPinY0   = pinY0;
        ad->BlitPinY1   = pinY1;
        ad->BlitSrcW    = srcW;
        ad->BlitSrcH    = srcH;
        ad->BlitSrcS    = srcS;
        ad->BlitFbS     = ad->FbStride ? ad->FbStride : (fbW * 4u);
        ad->BlitX0      = px0;
        ad->BlitWidth   = px1 - px0;
        ad->BlitFormat  = format;
        ad->BlitRot     = rot;
        ad->BlitUseDiff = useDiff;
        ad->BlitScaled  = TRUE;
        return A830DispatchBlitWorkers(ad, py0, py1);
    }
    return BlitScaledRotatedBoxRange(
        ad, srcBase, pinY0, pinY1, srcW, srcH, srcS, format, rot,
        px0, py0, px1, py1, useDiff);
}

NTSTATUS A830HandleEscape(PHAOTIAN_GPU_ADAPTER ad, PVOID buf, ULONG len)
{
    if (!ad || !buf || len < sizeof(HAOTIAN_GPU_ESC_HDR)) {
        return STATUS_INVALID_PARAMETER;
    }

    HAOTIAN_GPU_ESC_HDR *hdr = (HAOTIAN_GPU_ESC_HDR *)buf;
    if (hdr->Magic != HAOTIAN_GPU_ESC_MAGIC) {
        return STATUS_INVALID_PARAMETER;
    }

    ad->EscapesCount++;
    hdr->Status = 0u;

    switch (hdr->Op) {
    case HAOTIAN_ESC_GET_INFO: {
        if (len < sizeof(HAOTIAN_GPU_ESC_INFO)) return STATUS_BUFFER_TOO_SMALL;
        HAOTIAN_GPU_ESC_INFO *info = (HAOTIAN_GPU_ESC_INFO *)buf;
        info->ChipId             = A830_CHIP_ID;
        info->GmuChipId          = A830_GMU_CHIP_ID;
        info->GmemSize           = A830_GMEM_SIZE;
        info->MaxSlices          = A830_MAX_SLICES;
        info->SpeedBin           = ad->SpeedBin;
        info->MaxFreqMhz         = 1100u;
        info->GpuReady           = (ad->InitStage == 7u) ? 1u : 0u;
        info->GmuReady           = ad->GmuBootOk;
        info->SqeReady           = ad->SqeBootOk;
        info->SelfTestOk         = ad->SelfTestOk;
        info->FbWidth            = ad->FbWidth;
        info->FbHeight           = ad->FbHeight;
        info->FbStride           = ad->FbStride;
        info->LastCompletedFence = A830ReadCompletedFence(ad);
        info->GmemBase           = 0x01000000ULL;
        info->VaStart            = 0x000100000000ULL;
        info->VaSize             = 0x000800000000ULL;
        return STATUS_SUCCESS;
    }

    case HAOTIAN_ESC_BO_ALLOC: {
        if (len < sizeof(HAOTIAN_GPU_ESC_BO_ALLOC)) return STATUS_BUFFER_TOO_SMALL;
        HAOTIAN_GPU_ESC_BO_ALLOC *req = (HAOTIAN_GPU_ESC_BO_ALLOC *)buf;
        if (req->Size == 0ULL || req->Size > (128ULL * 1024ULL * 1024ULL)) {
            hdr->Status = (uint32_t)STATUS_INVALID_PARAMETER;
            return STATUS_INVALID_PARAMETER;
        }

        ULONG cacheType = (req->Flags & 1u) ? MmCached : MmWriteCombined;
        HAOTIAN_GPU_DMA dma;
        if (!GpuAllocDma(&dma, (ULONG)req->Size, cacheType)) {
            hdr->Status = (uint32_t)STATUS_NO_MEMORY;
            return STATUS_NO_MEMORY;
        }

        PVOID userVa = NULL;
        if (req->Flags & 2u) {
            dma.Mdl = IoAllocateMdl(dma.Va, dma.Size, FALSE, FALSE, NULL);
            if (dma.Mdl) {
                MmBuildMdlForNonPagedPool(dma.Mdl);
                userVa = MmMapLockedPagesSpecifyCache(dma.Mdl, UserMode, cacheType, NULL, 0u, 16u);
            }
            if (!userVa) {
                GpuFreeDma(&dma);
                hdr->Status = (uint32_t)STATUS_INSUFFICIENT_RESOURCES;
                return STATUS_INSUFFICIENT_RESOURCES;
            }
        }

        KIRQL irql = KeAcquireSpinLockRaiseToDpc(&ad->BoLock);
        HAOTIAN_GPU_BO *slot = NULL;
        for (uint32_t i = 0; i < HAOTIAN_GPU_MAX_BOS; i++) {
            if (!ad->Bos[i].InUse) {
                slot = &ad->Bos[i];
                break;
            }
        }
        if (!slot) {
            KeReleaseSpinLock(&ad->BoLock, irql);
            if (userVa && dma.Mdl) MmUnmapLockedPages(userVa, dma.Mdl);
            GpuFreeDma(&dma);
            hdr->Status = (uint32_t)STATUS_INSUFFICIENT_RESOURCES;
            return STATUS_INSUFFICIENT_RESOURCES;
        }

        slot->InUse        = TRUE;
        slot->Handle       = ad->NextBoHandle++;
        /* Because GPU SID 0/1 is in SMMU bypass mode, GPUVA == physical address! */
        slot->GpuVa        = (uint64_t)dma.Pa.QuadPart;
        slot->UserVa       = userVa;
        slot->OwnerProcess = IoGetCurrentProcess();
        slot->Dma          = dma;

        req->Handle   = slot->Handle;
        req->GpuVa    = slot->GpuVa;
        req->CpuVa    = (uint64_t)(ULONG_PTR)userVa;
        req->PhysAddr = (uint64_t)dma.Pa.QuadPart;
        KeReleaseSpinLock(&ad->BoLock, irql);
        return STATUS_SUCCESS;
    }

    case HAOTIAN_ESC_BO_FREE: {
        if (len < sizeof(HAOTIAN_GPU_ESC_BO_FREE)) return STATUS_BUFFER_TOO_SMALL;
        HAOTIAN_GPU_ESC_BO_FREE *req = (HAOTIAN_GPU_ESC_BO_FREE *)buf;
        HAOTIAN_GPU_DMA dma;
        PVOID userVa = NULL;
        PVOID owner = NULL;
        BOOLEAN found = FALSE;

        KIRQL irql = KeAcquireSpinLockRaiseToDpc(&ad->BoLock);
        HAOTIAN_GPU_BO *bo = FindBoLocked(ad, req->Handle);
        if (bo) {
            dma = bo->Dma;
            userVa = bo->UserVa;
            owner = bo->OwnerProcess;
            bo->InUse = FALSE;
            GpuMemZero(bo, sizeof(*bo));
            found = TRUE;
        }
        KeReleaseSpinLock(&ad->BoLock, irql);

        if (found) {
            if (userVa && dma.Mdl && owner == IoGetCurrentProcess()) {
                MmUnmapLockedPages(userVa, dma.Mdl);
            }
            GpuFreeDma(&dma);
        }
        return STATUS_SUCCESS;
    }

    case HAOTIAN_ESC_SUBMIT_IB: {
        if (len < sizeof(HAOTIAN_GPU_ESC_SUBMIT)) return STATUS_BUFFER_TOO_SMALL;
        HAOTIAN_GPU_ESC_SUBMIT *req = (HAOTIAN_GPU_ESC_SUBMIT *)buf;
        if (req->NumIbs > HAOTIAN_GPU_MAX_IBS) {
            hdr->Status = (uint32_t)STATUS_INVALID_PARAMETER;
            return STATUS_INVALID_PARAMETER;
        }
        KIRQL irql = KeAcquireSpinLockRaiseToDpc(&ad->SubmitLock);
        req->FenceOut = A830SubmitIbsLocked(ad, req->Ibs, req->NumIbs);
        KeReleaseSpinLock(&ad->SubmitLock, irql);
        return STATUS_SUCCESS;
    }

    case HAOTIAN_ESC_WAIT_FENCE: {
        if (len < sizeof(HAOTIAN_GPU_ESC_WAIT)) return STATUS_BUFFER_TOO_SMALL;
        HAOTIAN_GPU_ESC_WAIT *req = (HAOTIAN_GPU_ESC_WAIT *)buf;
        ULONG waited = 0u;
        ULONG limit = req->TimeoutMs ? req->TimeoutMs : 1000u;
        while (A830ReadCompletedFence(ad) < req->Fence && waited < limit) {
            GpuSleepMs(1);
            waited++;
        }
        req->CompletedFence = A830ReadCompletedFence(ad);
        return STATUS_SUCCESS;
    }

    case HAOTIAN_ESC_PRESENT_FB: {
        if (len < sizeof(HAOTIAN_GPU_ESC_PRESENT)) return STATUS_BUFFER_TOO_SMALL;
        HAOTIAN_GPU_ESC_PRESENT *req = (HAOTIAN_GPU_ESC_PRESENT *)buf;
        const UCHAR *srcBase = NULL;
        ULONG boSize = 0u;

        KIRQL irql = KeAcquireSpinLockRaiseToDpc(&ad->BoLock);
        HAOTIAN_GPU_BO *bo = FindBoLocked(ad, req->SrcBoHandle);
        if (bo && bo->Dma.Va && req->SrcOffset < bo->Dma.Size) {
            srcBase = (const UCHAR *)bo->Dma.Va + req->SrcOffset;
            boSize  = bo->Dma.Size - req->SrcOffset;
        }
        KeReleaseSpinLock(&ad->BoLock, irql);

        if (!srcBase || req->SrcStride == 0u ||
            (uint64_t)req->SrcHeight * req->SrcStride > boSize) {
            hdr->Status = (uint32_t)STATUS_INVALID_PARAMETER;
            return STATUS_INVALID_PARAMETER;
        }
        A830PresentBufferToFb(ad, srcBase, req->SrcWidth, req->SrcHeight,
                              req->SrcStride, req->DstX, req->DstY, req->Format);
        return STATUS_SUCCESS;
    }

    case HAOTIAN_ESC_REG_READ: {
        if (len < 24u) return STATUS_BUFFER_TOO_SMALL;
        uint32_t *words = (uint32_t *)buf;
        uint32_t regOff = words[4];
        if (ad->SqeBootOk && ad->GpuVa && (regOff << 2) < A830_GPU_MAP_SIZE) {
            words[5] = GpuRegRd(ad, regOff);
        } else {
            words[5] = 0xDEADBEEFu;
        }
        return STATUS_SUCCESS;
    }

    case HAOTIAN_ESC_UMD_DIAG: {
        if (len < 40u) return STATUS_BUFFER_TOO_SMALL;
        const uint32_t *w = (const uint32_t *)buf;
        HTN_REG_KV kv[16];
        ULONG n = 0u;
        kv[n++] = (HTN_REG_KV){ L"UmdOpenCount",      w[4] };
        kv[n++] = (HTN_REG_KV){ L"UmdGetVerCount",    w[5] };
        kv[n++] = (HTN_REG_KV){ L"UmdGetCapsCount",   w[6] };
        kv[n++] = (HTN_REG_KV){ L"UmdLastCapsType",   w[7] };
        kv[n++] = (HTN_REG_KV){ L"UmdCreateDevCount", w[8] };
        kv[n++] = (HTN_REG_KV){ L"UmdFillTblMask",    w[9] };
        if (len >= 48u) {
            kv[n++] = (HTN_REG_KV){ L"UmdLastCapsSize",   w[10] };
            kv[n++] = (HTN_REG_KV){ L"UmdDevCoreTblSize", w[11] };
        }
        if (len >= 64u) {
            kv[n++] = (HTN_REG_KV){ L"UmdQueueCreateCnt", w[12] };
            kv[n++] = (HTN_REG_KV){ L"UmdResCreateCnt",   w[13] };
            kv[n++] = (HTN_REG_KV){ L"UmdCmdExecCnt",     w[14] };
            kv[n++] = (HTN_REG_KV){ L"UmdPresentCnt",     w[15] };
        }
        if (len >= 80u) {
            kv[n++] = (HTN_REG_KV){ L"UmdQueueErrHr",     w[16] };
            kv[n++] = (HTN_REG_KV){ L"UmdOpenResCnt",     w[17] };
            kv[n++] = (HTN_REG_KV){ L"UmdDrawCnt",        w[18] };
            kv[n++] = (HTN_REG_KV){ L"UmdLastDdiTag",     w[19] };
        }
        GpuWriteDebugBatch(kv, n);
        return STATUS_SUCCESS;
    }

    case HAOTIAN_ESC_UMD11_DIAG: {
        if (len < 80u) return STATUS_BUFFER_TOO_SMALL;
        const uint32_t *w = (const uint32_t *)buf;
        HTN_REG_KV kv[64];
        ULONG n = 0u;
        kv[n++] = (HTN_REG_KV){ L"Umd11OpenCount",      w[4] };
        kv[n++] = (HTN_REG_KV){ L"Umd11GetVerCount",    w[5] };
        kv[n++] = (HTN_REG_KV){ L"Umd11GetCapsCount",   w[6] };
        kv[n++] = (HTN_REG_KV){ L"Umd11LastCapsType",   w[7] };
        kv[n++] = (HTN_REG_KV){ L"Umd11CreateDevCount", w[8] };
        kv[n++] = (HTN_REG_KV){ L"Umd11LastDevIface",   w[9] };
        kv[n++] = (HTN_REG_KV){ L"Umd11LastDevFlags",   w[10] };
        kv[n++] = (HTN_REG_KV){ L"Umd11CtxHr",          w[11] };
        kv[n++] = (HTN_REG_KV){ L"Umd11VideoSubCount",  w[12] };
        kv[n++] = (HTN_REG_KV){ L"Umd11ResCreateCnt",   w[13] };
        kv[n++] = (HTN_REG_KV){ L"Umd11OpenResCnt",     w[14] };
        kv[n++] = (HTN_REG_KV){ L"Umd11DrawCnt",        w[15] };
        kv[n++] = (HTN_REG_KV){ L"Umd11PresentCnt",     w[16] };
        kv[n++] = (HTN_REG_KV){ L"Umd11BltCnt",         w[17] };
        kv[n++] = (HTN_REG_KV){ L"Umd11LastPresentHr",  w[18] };
        kv[n++] = (HTN_REG_KV){ L"Umd11LastDdiTag",     w[19] };
        if (len >= 96u) {
            kv[n++] = (HTN_REG_KV){ L"Umd11Lock2OkCnt",   w[20] };
            kv[n++] = (HTN_REG_KV){ L"Umd11Lock2FailCnt", w[21] };
            kv[n++] = (HTN_REG_KV){ L"Umd11Lock2LastHr",  w[22] };
            kv[n++] = (HTN_REG_KV){ L"Umd11PresEscOk",    w[23] };
            if (len >= 108u) {
                kv[n++] = (HTN_REG_KV){ L"Umd11FastDrawCnt", w[24] };
                kv[n++] = (HTN_REG_KV){ L"Umd11IrDrawCnt",   w[25] };
                kv[n++] = (HTN_REG_KV){ L"Umd11LastIrInsns", w[26] };
            }
            if (len >= 116u) {
                kv[n++] = (HTN_REG_KV){ L"Umd11IrFailMask",  w[27] };
                kv[n++] = (HTN_REG_KV){ L"Umd11IrFailOps",   w[28] };
            }
            if (len >= 144u) {
                kv[n++] = (HTN_REG_KV){ L"Umd11FastUs",      w[29] };
                kv[n++] = (HTN_REG_KV){ L"Umd11IrUs",        w[30] };
                kv[n++] = (HTN_REG_KV){ L"Umd11PresEscUs",   w[31] };
                kv[n++] = (HTN_REG_KV){ L"Umd11PresCbUs",    w[32] };
                kv[n++] = (HTN_REG_KV){ L"Umd11JitCompCnt",  w[33] };
                kv[n++] = (HTN_REG_KV){ L"Umd11JitDrawCnt",  w[34] };
            }
            if (len >= 152u) {
                kv[n++] = (HTN_REG_KV){ L"Umd11IrFailOps2",  w[35] };
                kv[n++] = (HTN_REG_KV){ L"Umd11IrFailOps3",  w[36] };
            }
            if (w[23] > 0u || w[6] == 23u) {
                kv[n++] = (HTN_REG_KV){ L"Umd11DwmDrawCnt",    w[15] };
                kv[n++] = (HTN_REG_KV){ L"Umd11DwmPresentCnt", w[16] };
                kv[n++] = (HTN_REG_KV){ L"Umd11DwmPresEscOk",  w[23] };
                if (len >= 108u) {
                    kv[n++] = (HTN_REG_KV){ L"Umd11DwmFastDrawCnt", w[24] };
                    kv[n++] = (HTN_REG_KV){ L"Umd11DwmIrDrawCnt",   w[25] };
                    kv[n++] = (HTN_REG_KV){ L"Umd11DwmLastIrInsns", w[26] };
                }
                if (len >= 116u) {
                    kv[n++] = (HTN_REG_KV){ L"Umd11DwmIrFailMask",  w[27] };
                    kv[n++] = (HTN_REG_KV){ L"Umd11DwmIrFailOps",   w[28] };
                }
                if (len >= 144u) {
                    kv[n++] = (HTN_REG_KV){ L"Umd11DwmFastUs",     w[29] };
                    kv[n++] = (HTN_REG_KV){ L"Umd11DwmIrUs",       w[30] };
                    kv[n++] = (HTN_REG_KV){ L"Umd11DwmPresEscUs",  w[31] };
                    kv[n++] = (HTN_REG_KV){ L"Umd11DwmPresCbUs",   w[32] };
                    kv[n++] = (HTN_REG_KV){ L"Umd11DwmJitCompCnt", w[33] };
                    kv[n++] = (HTN_REG_KV){ L"Umd11DwmJitDrawCnt", w[34] };
                }
                if (len >= 152u) {
                    kv[n++] = (HTN_REG_KV){ L"Umd11DwmIrFailOps2", w[35] };
                    kv[n++] = (HTN_REG_KV){ L"Umd11DwmIrFailOps3", w[36] };
                }
            }
        }
        GpuWriteDebugBatch(kv, n);
        return STATUS_SUCCESS;
    }

    case HAOTIAN_ESC_PRESENT_USERPTR: {
        if (len < sizeof(HAOTIAN_GPU_ESC_PRESENT_USERPTR)) return STATUS_BUFFER_TOO_SMALL;
        const HAOTIAN_GPU_ESC_PRESENT_USERPTR *req = (const HAOTIAN_GPU_ESC_PRESENT_USERPTR *)buf;
        PVOID curProc = IoGetCurrentProcess();

        /* Explicit cache-invalidation call from UMD11 Htn11DestroyResource before freeing heap VA */
        if (req->Flags == 0x80000000u) {
            if (req->UserPtr != 0ULL) {
                KeWaitForSingleObject(&ad->MdlCacheMutex, Executive, KernelMode, FALSE, NULL);
                for (ULONG i = 0u; i < HAOTIAN_MDL_CACHE_SLOTS; i++) {
                    if (ad->MdlCache[i].Mdl &&
                        ad->MdlCache[i].OwnerProcess == curProc &&
                        ad->MdlCache[i].UserPtr == req->UserPtr) {
                        FreeMdlCacheSlot(&ad->MdlCache[i]);
                    }
                }
                KeSetEvent(&ad->MdlCacheMutex, 0, FALSE);
            }
            return STATUS_SUCCESS;
        }

        /* While display is blanked (Modern Standby / monitor D3 / source hidden), skip scanout
         * blits and CPU boost so the OLED panel stays completely black and CPU stays in idle. */
        if (ad->DisplayBlanked || ad->PowerState > 1u || ad->MonitorPowerState > 1u) {
            return STATUS_SUCCESS;
        }
        /* Synchronously restore Burst OPP before blitting if CPU dropped to Cruise/Idle */
        if (ad->CpuDom0BoostLvl != 0u && ad->CpuFreqLevel < 2u) {
            A830CpuFreqSetLevel(ad, 2u);
        }
        if (!ad->FbVa || req->UserPtr == 0ULL || req->UserPtr >= 0x00007FFFFFFFFFFFULL ||
            req->SrcWidth == 0u || req->SrcHeight == 0u || req->SrcStride < req->SrcWidth * 4u) {
            hdr->Status = (uint32_t)STATUS_INVALID_PARAMETER;
            return STATUS_INVALID_PARAMETER;
        }
        uint64_t totalBytes64 = (uint64_t)req->SrcStride * (uint64_t)req->SrcHeight;
        if (totalBytes64 == 0ULL || totalBytes64 > (64ULL * 1024ULL * 1024ULL)) {
            hdr->Status = (uint32_t)STATUS_INVALID_PARAMETER;
            return STATUS_INVALID_PARAMETER;
        }

        ULONG fbW = ad->FbWidth  ? ad->FbWidth  : HAOTIAN_GOP_WIDTH;
        ULONG fbH = ad->FbHeight ? ad->FbHeight : HAOTIAN_GOP_HEIGHT;
        ULONG fbS = ad->FbStride ? ad->FbStride : (fbW * 4u);
        ULONG srcW = req->SrcWidth;
        ULONG srcH = req->SrcHeight;
        ULONG srcS = req->SrcStride;
        ULONG rot  = (ad->ActiveRotation >= 1u && ad->ActiveRotation <= 4u) ? ad->ActiveRotation : 1u;
        /* Under WDDM 1.3+/2.x PIR, DWM renders pre-rotated into a native-orientation primary
         * (signaled by DXGI_DDI_PRIMARY_NONPREROTATED -> req->Flags bit 2, or portrait dimensions
         * on a portrait panel during 90/270 rotation). Avoid double-rotating or squashing it. */
        if ((req->Flags & 4u) != 0u ||
            ((rot == 2u || rot == 4u) && srcW <= srcH && fbW < fbH)) {
            rot = 1u;
        }
        if (ad->ActiveRotation != 1u) {
            static ULONG s_LastRotDiag = 0u;
            ULONG rotDiag = (ad->ActiveRotation << 16) | (rot << 8) | (req->Flags & 0xFFu);
            if (rotDiag != s_LastRotDiag) {
                s_LastRotDiag = rotDiag;
                GpuWriteDebugDword(L"EscPresRotDiag", rotDiag);
                GpuWriteDebugDword(L"EscPresSrcWH", (srcW << 16) | (srcH & 0xFFFFu));
            }
        }
        /* Wake on-demand CPU boost before blitting if coming back from idle */
        if (!ad->CpuFreqBoosted) {
            ad->LastPresentQpc = KeQueryPerformanceCounter(NULL).QuadPart;
            KeSetEvent(&ad->FlipEvent, 0, FALSE);
        }
        BOOLEAN fastNative = (rot == 1u && srcW == fbW && srcH == fbH);
        ULONG nRects = req->NumDirtyRects;
        ULONG pinY0 = 0u;
        ULONG pinY1 = srcH;

        if (nRects > 0u && nRects <= 16u) {
            ULONG minY = srcH;
            ULONG maxY = 0u;
            for (ULONG r = 0u; r < nRects; r++) {
                int32_t x0 = req->DirtyRects[r][0];
                int32_t y0 = req->DirtyRects[r][1];
                int32_t x1 = req->DirtyRects[r][2];
                int32_t y1 = req->DirtyRects[r][3];
                if (x0 < 0) x0 = 0;
                if (y0 < 0) y0 = 0;
                if (x1 > (int32_t)srcW) x1 = (int32_t)srcW;
                if (y1 > (int32_t)srcH) y1 = (int32_t)srcH;
                if (x0 < x1 && y0 < y1) {
                    if ((ULONG)y0 < minY) minY = (ULONG)y0;
                    if ((ULONG)y1 > maxY) maxY = (ULONG)y1;
                }
            }
            if (minY >= maxY) {
                ad->EscPresentActive = 1;
                GpuBarrier();
                int64_t prevQpc = ad->LastPresentQpc;
                int64_t nowQpc  = KeQueryPerformanceCounter(NULL).QuadPart;
                ad->LastPresentQpc = nowQpc;
                if (!ad->CpuFreqBoosted || (nowQpc - prevQpc > 9600000LL)) {
                    KeSetEvent(&ad->FlipEvent, 0, FALSE);
                }
                ad->PresentsCount++;
                return STATUS_SUCCESS;
            }
            pinY0 = minY;
            pinY1 = maxY;
        }

        uint64_t pinOff64 = (uint64_t)pinY0 * (uint64_t)srcS;
        ULONG mapCache = (req->Flags & 2u) ? MmWriteCombined : MmCached;
        ULONG totalBytes = (ULONG)totalBytes64;

        /* Lookup persistent locked/mapped MDL in 4-slot LRU cache (avoids per-frame 8-core TLB shootdown!) */
        KeWaitForSingleObject(&ad->MdlCacheMutex, Executive, KernelMode, FALSE, NULL);
        HAOTIAN_MDL_CACHE_SLOT *hit = NULL;
        HAOTIAN_MDL_CACHE_SLOT *victim = &ad->MdlCache[0];
        for (ULONG i = 0u; i < HAOTIAN_MDL_CACHE_SLOTS; i++) {
            HAOTIAN_MDL_CACHE_SLOT *s = &ad->MdlCache[i];
            if (s->Mdl && s->KernelVa && s->OwnerProcess == curProc &&
                s->UserPtr == req->UserPtr && s->TotalBytes >= totalBytes && s->CacheType == mapCache) {
                hit = s;
                break;
            }
            if (!s->Mdl) {
                victim = s;
            } else if (victim->Mdl && s->LastUseTick < victim->LastUseTick) {
                victim = s;
            }
        }

        if (!hit) {
            FreeMdlCacheSlot(victim);
            PMDL mdl = IoAllocateMdl((PVOID)(ULONG_PTR)req->UserPtr, totalBytes, FALSE, FALSE, NULL);
            if (!mdl) {
                KeSetEvent(&ad->MdlCacheMutex, 0, FALSE);
                hdr->Status = (uint32_t)STATUS_NO_MEMORY;
                return STATUS_NO_MEMORY;
            }
            MmProbeAndLockPages(mdl, UserMode, 0u);
            PVOID kva = MmMapLockedPagesSpecifyCache(mdl, KernelMode, mapCache, NULL, FALSE, 16u);
            ULONG actualCache = mapCache;
            if (!kva) {
                actualCache = (mapCache == MmWriteCombined) ? MmCached : MmWriteCombined;
                kva = MmMapLockedPagesSpecifyCache(mdl, KernelMode, actualCache, NULL, FALSE, 16u);
            }
            if (!kva) {
                MmUnlockPages(mdl);
                IoFreeMdl(mdl);
                KeSetEvent(&ad->MdlCacheMutex, 0, FALSE);
                hdr->Status = (uint32_t)STATUS_INSUFFICIENT_RESOURCES;
                return STATUS_INSUFFICIENT_RESOURCES;
            }
            victim->OwnerProcess = curProc;
            victim->UserPtr      = req->UserPtr;
            victim->TotalBytes   = totalBytes;
            victim->CacheType    = actualCache;
            victim->Mdl          = mdl;
            victim->KernelVa     = kva;
            hit = victim;
            ad->EscMdlMisses++;
        } else {
            ad->EscMdlHits++;
        }
        ad->MdlCacheTick++;
        hit->LastUseTick = ad->MdlCacheTick;

        const UCHAR *fullBase = (const UCHAR *)hit->KernelVa;
        const UCHAR *srcBase  = fullBase + pinOff64;

        BOOLEAN useDiff = (ad->FbShadow != NULL && ad->FbShadowValid) ? TRUE : FALSE;
        ULONG writtenBytes = 0u;
        BOOLEAN isFull = (nRects == 0u || nRects > 16u);
        LARGE_INTEGER presT0 = KeQueryPerformanceCounter(NULL);

        if (fastNative) {
            if (isFull) {
                writtenBytes += A830BlitNativeRect(
                    ad, srcBase, pinY0, srcS, fbS, 0u, 0u, fbW, fbH, req->Format, useDiff);
                if (ad->FbShadow) ad->FbShadowValid = TRUE;
                ad->EscPresFullCnt++;
            } else {
                for (ULONG r = 0u; r < nRects; r++) {
                    int32_t x0 = req->DirtyRects[r][0];
                    int32_t y0 = req->DirtyRects[r][1];
                    int32_t x1 = req->DirtyRects[r][2];
                    int32_t y1 = req->DirtyRects[r][3];
                    if (x0 < 0) x0 = 0;
                    if (y0 < 0) y0 = 0;
                    if (x1 > (int32_t)fbW) x1 = (int32_t)fbW;
                    if (y1 > (int32_t)fbH) y1 = (int32_t)fbH;
                    if (x0 >= x1 || y0 >= y1) continue;
                    x0 &= ~1;
                    ULONG rw = (ULONG)(x1 - x0);
                    writtenBytes += A830BlitNativeRect(
                        ad, srcBase, pinY0, srcS, fbS, (ULONG)x0, (ULONG)y0, rw, (ULONG)y1, req->Format, useDiff);
                }
                ad->EscPresDirtyCnt++;
            }
        } else {
            if (isFull) {
                writtenBytes += BlitScaledRotatedBox(
                    ad, srcBase, pinY0, pinY1, srcW, srcH, srcS, req->Format, rot,
                    0u, 0u, fbW, fbH, useDiff);
                if (ad->FbShadow) ad->FbShadowValid = TRUE;
                ad->EscPresFullCnt++;
            } else {
                for (ULONG r = 0u; r < nRects; r++) {
                    int32_t x0 = req->DirtyRects[r][0];
                    int32_t y0 = req->DirtyRects[r][1];
                    int32_t x1 = req->DirtyRects[r][2];
                    int32_t y1 = req->DirtyRects[r][3];
                    if (x0 < 0) x0 = 0;
                    if (y0 < 0) y0 = 0;
                    if (x1 > (int32_t)srcW) x1 = (int32_t)srcW;
                    if (y1 > (int32_t)srcH) y1 = (int32_t)srcH;
                    if (x0 >= x1 || y0 >= y1) continue;
                    ULONG px0, py0, px1, py1;
                    MapSrcRectToPanel(x0, y0, x1, y1, srcW, srcH, fbW, fbH, rot,
                                      &px0, &py0, &px1, &py1);
                    if (px0 < px1 && py0 < py1) {
                        writtenBytes += BlitScaledRotatedBox(
                            ad, srcBase, pinY0, pinY1, srcW, srcH, srcS, req->Format, rot,
                            px0, py0, px1, py1, useDiff);
                    }
                }
                ad->EscPresDirtyCnt++;
            }
        }
        ad->EscPresWrittenKB += (writtenBytes >> 10);
        ad->EscPresentActive = 1;
        GpuBarrier();
        {
            LARGE_INTEGER qf; qf.QuadPart = 0;
            int64_t prevQpc = ad->LastPresentQpc;
            int64_t nowQpc  = KeQueryPerformanceCounter(&qf).QuadPart;
            int64_t freq    = (qf.QuadPart > 0) ? qf.QuadPart : 19200000LL;
            ULONG   presUs  = (nowQpc > presT0.QuadPart) ? (ULONG)(((nowQpc - presT0.QuadPart) * 1000000LL) / freq) : 0u;
            ad->EscPresTotalUs += presUs;
            if (presUs > ad->EscPresMaxUs) ad->EscPresMaxUs = presUs;
            ad->LastPresentQpc = nowQpc;
            /* Instant wake for VRR 120 Hz + on-demand CPU boost when returning from idle */
            if (!ad->CpuFreqBoosted || (nowQpc - prevQpc > (freq / 2LL))) {
                KeSetEvent(&ad->FlipEvent, 0, FALSE);
            }
        }

        static ULONG s_EscPresCnt = 0u;
        s_EscPresCnt++;
        if (s_EscPresCnt == 1u || s_EscPresCnt == 3u || s_EscPresCnt == 10u || s_EscPresCnt == 60u || s_EscPresCnt == 300u) {
            if (s_EscPresCnt == 10u || s_EscPresCnt == 60u || s_EscPresCnt == 300u) {
                uint32_t pxMid = *(const uint32_t *)(fullBase + (SIZE_T)(srcH / 2u) * srcS + (SIZE_T)(srcW / 2u) * 4u);
                uint32_t pxTop = *(const uint32_t *)(fullBase + (SIZE_T)(srcH / 8u) * srcS + (SIZE_T)(srcW / 4u) * 4u);
                uint32_t nonZero = 0u;
                for (ULONG sy = 0; sy < srcH; sy += 64u) {
                    const uint32_t *r = (const uint32_t *)(fullBase + (SIZE_T)sy * srcS);
                    for (ULONG sx = 0; sx < srcW; sx += 64u) {
                        if ((r[sx] & 0x00FFFFFFu) != 0u) nonZero++;
                    }
                }
                GpuWriteDebugDword(L"EscPresMidPx",   pxMid);
                GpuWriteDebugDword(L"EscPresTopPx",   pxTop);
                GpuWriteDebugDword(L"EscPresNonZero", nonZero);
            }
            HTN_REG_KV pkv[9];
            pkv[0] = (HTN_REG_KV){ L"EscPresCount",     s_EscPresCnt };
            pkv[1] = (HTN_REG_KV){ L"EscPresFullCnt",   ad->EscPresFullCnt };
            pkv[2] = (HTN_REG_KV){ L"EscPresDirtyCnt",  ad->EscPresDirtyCnt };
            pkv[3] = (HTN_REG_KV){ L"EscPresWrittenKB", ad->EscPresWrittenKB };
            pkv[4] = (HTN_REG_KV){ L"EscMdlHits",       ad->EscMdlHits };
            pkv[5] = (HTN_REG_KV){ L"EscMdlMisses",     ad->EscMdlMisses };
            pkv[6] = (HTN_REG_KV){ L"EscPresTotalUs",   ad->EscPresTotalUs };
            pkv[7] = (HTN_REG_KV){ L"EscPresMaxUs",     ad->EscPresMaxUs };
            pkv[8] = (HTN_REG_KV){ L"EscPresAvgUs",     s_EscPresCnt ? (ad->EscPresTotalUs / s_EscPresCnt) : 0u };
            GpuWriteDebugBatch(pkv, 9u);
        }

        KeSetEvent(&ad->MdlCacheMutex, 0, FALSE);
        ad->PresentsCount++;
        return STATUS_SUCCESS;
    }

    case HAOTIAN_ESC_BOOST_HINT: {
        if (ad->DisplayBlanked || ad->PowerState > 1u || ad->MonitorPowerState > 1u) {
            return STATUS_SUCCESS;
        }
        /* Pre-draw on-demand boost hint from UMD11 when resuming rendering after idle so the
         * very first frame runs at full Oryon boost OPP instead of idle OPP before Present. */
        ad->LastPresentQpc = KeQueryPerformanceCounter(NULL).QuadPart;
        ad->CpuBoostHintCnt++;
        if (ad->CpuDom0BoostLvl != 0u && ad->CpuFreqLevel < 2u) {
            A830CpuFreqSetLevel(ad, 2u);
        }
        KeSetEvent(&ad->FlipEvent, 0, FALSE);
        return STATUS_SUCCESS;
    }

    default:
        hdr->Status = (uint32_t)STATUS_NOT_SUPPORTED;
        return STATUS_NOT_SUPPORTED;
    }
}
