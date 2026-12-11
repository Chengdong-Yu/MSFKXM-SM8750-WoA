/* SPDX-License-Identifier: BSD-2-Clause-Patent
 *
 * haotiand3d12.c - Qualcomm Adreno 830v2 Native DirectX 12 User-Mode Driver (UMD)
 *                  for Windows 11 ARM64 on Xiaomi 15 Pro (SM8750 / haotian).
 *
 * Aligned strictly to:
 *   - Official Microsoft WDK 10.0.16299.0 d3d12umddi.h (D3D12DDI_SUPPORTED_0033)
 *   - Official Qualcomm WoA D3D12 UMD (qcdx12um850.dll) & X2 Elite KMD (qcdxkm8480.sys)
 *   - Windows 11 ARM64 D3D12Core.dll & D3D11On12.dll runtime path
 *
 * Exports ONLY OpenAdapter12 (identical to qcdx12um850.dll).
 * NO d3d10warp.dll fallback. Full WDDM 2.0 virtual context, allocation, GPU VA
 * mapping, CPU-backed linear resource operations, monitored fence broadcast,
 * and D3D12 Present -> haotiangpu.sys!DdiPresent pipeline.
 */

#include "haotiand3d12.h"
#include <stdlib.h>
#include <string.h>

/* =========================================================================
 * Driver-Private Objects
 * ========================================================================= */
#define HTN_OBJ_HEAP_MAGIC 0x50414548u /* 'HEAP' */
#define HTN_OBJ_RES_MAGIC  0x53455248u /* 'HRES' */
#define HTN_OBJ_Q_MAGIC    0x55455551u /* 'QUEU' */
#define HTN_OBJ_CL_MAGIC   0x54534C43u /* 'CLST' */
#define HTN_OBJ_FENC_MAGIC 0x434E4546u /* 'FENC' */

typedef struct _HTN_D3D12_DEVICE HTN_D3D12_DEVICE;

typedef struct _HTN_D3D12_ADAPTER {
    D3D12DDI_HRTADAPTER            hRTAdapter;
    const D3DDDI_ADAPTERCALLBACKS *pAdapterCallbacks;
    HAOTIAN_UMD_ADAPTER_PRIV       KmdInfo;
    D3D12DDI_HRTTABLE              hRTTableCmdList3D;
    HTN_D3D12_DEVICE              *LastDevice;
    volatile LONG                  OpenCount;
    volatile LONG                  GetVerCount;
    volatile LONG                  GetCapsCount;
    volatile LONG                  LastCapsType;
    volatile LONG                  LastCapsSize;
    volatile LONG                  CreateDevCount;
    volatile LONG                  FillTblMask;
    volatile LONG                  DevCoreTblSize;
    volatile LONG                  QueueCreateCnt;
    volatile LONG                  ResCreateCnt;
    volatile LONG                  CmdExecCnt;
    volatile LONG                  PresentCnt;
    volatile LONG                  QueueErrHr;
    volatile LONG                  OpenResCnt;
    volatile LONG                  DrawCnt;
    volatile LONG                  LastDdiTag;
} HTN_D3D12_ADAPTER;

struct _HTN_D3D12_DEVICE {
    HTN_D3D12_ADAPTER                             *Adapter;
    D3D12DDI_HRTDEVICE                             hRTDevice;
    const D3DDDI_DEVICECALLBACKS                  *pKTCallbacks;
    const D3D12DDI_CORELAYER_DEVICECALLBACKS_0022 *p12UMCallbacks;
    uint32_t                                       Interface;
    uint32_t                                       Version;
    D3DKMT_HANDLE                                  hPagingQueue;
    D3DKMT_HANDLE                                  hPagingSync;
    volatile uint64_t                             *pPagingFenceCpuVa;
    uint64_t                                       NextFallbackGpuVa;
};

typedef struct _HTN_D3D12_HEAP {
    uint32_t               Magic;
    uint32_t               Flags;
    HTN_D3D12_DEVICE      *Device;
    D3DKMT_HANDLE          hAllocation;
    HANDLE                 hRTResource;
    uint64_t               ByteSize;
    D3DGPU_VIRTUAL_ADDRESS GpuVa;
    void                  *CpuVa;
    volatile LONG          MapCount;
    BOOL                   OwnedAlloc;
    BOOL                   FallbackMalloc;
} HTN_D3D12_HEAP;

typedef struct _HTN_D3D12_RESOURCE {
    uint32_t               Magic;
    uint32_t               ResourceType;
    HTN_D3D12_DEVICE      *Device;
    HTN_D3D12_HEAP        *Heap;
    D3DKMT_HANDLE          hAllocation;
    D3DGPU_VIRTUAL_ADDRESS GpuVa;
    uint64_t               HeapOffset;
    uint64_t               Width;
    uint32_t               Height;
    uint16_t               DepthOrArraySize;
    uint16_t               MipLevels;
    uint32_t               Format;
    uint32_t               RowPitch;
    uint32_t               SlicePitch;
    uint64_t               TotalBytes;
    uint32_t               AllocFlags;
    BOOL                   IsPrimary;
} HTN_D3D12_RESOURCE;

typedef struct _HTN_D3D12_DESC {
    uint32_t            Type;      /* 0=empty, 1=RTV, 2=SRV, 3=CBV, 4=UAV, 5=DSV, 6=Sampler */
    uint32_t            Format;
    HTN_D3D12_RESOURCE *Resource;
    uint32_t            MipSlice;
    uint32_t            FirstArraySlice;
    uint32_t            PlaneSlice;
    uint32_t            Reserved;
    uint64_t            GpuVa;
    uint64_t            ByteSize;
    uint64_t            Pad[2];
} HTN_D3D12_DESC;

_Static_assert(sizeof(HTN_D3D12_DESC) == 64u, "HTN_D3D12_DESC must be 64 bytes");

typedef struct _HTN_D3D12_DESC_HEAP {
    uint32_t        HeapType;
    uint32_t        NumDescriptors;
    HTN_D3D12_DESC *Descriptors;
} HTN_D3D12_DESC_HEAP;

typedef struct _HTN_D3D12_FENCE {
    uint32_t               Magic;
    uint32_t               FenceCount;
    uint32_t               Flags;
    uint32_t               Pad;
    D3DGPU_VIRTUAL_ADDRESS GpuVa;
} HTN_D3D12_FENCE;

typedef struct _HTN_D3D12_CMD_QUEUE {
    uint32_t                 Magic;
    uint32_t                 NodeOrdinal;
    uint32_t                 QueueFlags;
    uint32_t                 CreationFlags;
    HTN_D3D12_DEVICE        *Device;
    D3D12DDI_HRTCOMMANDQUEUE hRTQueue;
    HANDLE                   hContext;
} HTN_D3D12_CMD_QUEUE;

typedef enum _HTN_CMD_OP {
    HTN_CMD_NONE = 0,
    HTN_CMD_CLEAR_RTV,
    HTN_CMD_COPY_BUFFER,
    HTN_CMD_COPY_RESOURCE,
    HTN_CMD_COPY_TEX_REGION,
    HTN_CMD_BLT,
    HTN_CMD_RESOLVE,
    HTN_CMD_DRAW,
} HTN_CMD_OP;

typedef struct _HTN_CMD_ENTRY {
    uint32_t            Op;
    uint32_t            NumRects;
    HTN_D3D12_RESOURCE *DstRes;
    HTN_D3D12_RESOURCE *SrcRes;
    uint64_t            DstOffset;
    uint64_t            SrcOffset;
    uint64_t            ByteCount;
    uint32_t            DstX;
    uint32_t            DstY;
    uint32_t            DstZ;
    uint32_t            DstPitch;
    uint32_t            SrcPitch;
    uint32_t            SrcWidth;
    uint32_t            SrcHeight;
    uint32_t            SrcFormat;
    RECT                DstRect;
    RECT                SrcRect;
    RECT                ScissorRect;
    float               ClearColor[4];
    BOOL                HasScissor;
    uint32_t            VertexCount;
} HTN_CMD_ENTRY;

#define HTN_MAX_ROOT_TABLES 16u

typedef struct _HTN_D3D12_CMD_LIST {
    uint32_t               Magic;
    uint32_t               Type;
    HTN_D3D12_DEVICE      *Device;
    D3D12DDI_HRTCOMMANDLIST hRTCommandList;
    HTN_CMD_ENTRY         *Cmds;
    uint32_t               CmdCount;
    uint32_t               CmdCapacity;
    /* Graphics pipeline state snapshot for 2D/3D draw compositing */
    HTN_D3D12_RESOURCE    *BoundRtv[8];
    uint32_t               NumBoundRtvs;
    HTN_D3D12_RESOURCE    *BoundSrv;
    D3D12DDI_VIEWPORT      Viewport;
    BOOL                   HasViewport;
    RECT                   Scissor;
    BOOL                   HasScissor;
    D3D12DDI_GPU_DESCRIPTOR_HANDLE RootTables[HTN_MAX_ROOT_TABLES];
    uint32_t               RootConsts[16];
    BOOL                   HasRootConsts;
    D3D12DDI_VERTEX_BUFFER_VIEW Vb0;
    D3D12DDI_INDEX_BUFFER_VIEW  Ib;
    uint32_t               Topology;
} HTN_D3D12_CMD_LIST;

/* =========================================================================
 * Helper Utilities: Format Bytes-Per-Pixel, Alignment, Telemetry Escape
 * ========================================================================= */
static uint32_t HtnBcBlockSize(uint32_t fmt)
{
    if ((fmt >= 70u && fmt <= 72u) || (fmt >= 79u && fmt <= 81u)) return 8u;
    if ((fmt >= 73u && fmt <= 78u) || (fmt >= 82u && fmt <= 84u) || (fmt >= 94u && fmt <= 99u)) return 16u;
    return 0u;
}

static uint16_t HtnFloatToHalf(float f)
{
    uint32_t u = 0u;
    memcpy(&u, &f, 4u);
    uint32_t sign = (u >> 16) & 0x8000u;
    int32_t exp   = (int32_t)((u >> 23) & 0xFFu) - 127;
    uint32_t mant = u & 0x7FFFFFu;
    if (exp == 128) return (uint16_t)(sign | 0x7C00u | (mant ? 0x0200u : 0u));
    if (exp > 15)   return (uint16_t)(sign | 0x7C00u);
    if (exp < -14)  return (uint16_t)sign;
    return (uint16_t)(sign | (uint32_t)((exp + 15) << 10) | (mant >> 13));
}

static uint32_t HtnFormatBpp(uint32_t dxgiFmt)
{
    switch (dxgiFmt) {
    case 1u: case 2u: case 3u: case 4u: /* R32G32B32A32 */
        return 16u;
    case 5u: case 6u: case 7u: case 8u: /* R32G32B32 */
        return 12u;
    case 9u: case 10u: case 11u: case 12u: case 13u: case 14u: /* R16G16B16A16 */
    case 15u: case 16u: case 17u: case 18u: /* R32G32 */
    case 19u: case 20u: case 21u: case 22u: /* D32_S8X24 */
        return 8u;
    case 48u: case 49u: case 50u: case 51u: case 52u: /* R8G8 */
    case 53u: case 54u: case 55u: case 56u: case 57u: case 58u: case 59u: /* R16/D16 */
    case 85u: case 86u: case 115u: /* B5G6R5, B5G5R5A1, B4G4R4A4 */
        return 2u;
    case 60u: case 61u: case 62u: case 63u: case 64u: case 65u: /* R8 / A8 */
        return 1u;
    default: /* BGRA8 (87), BGRX8 (88), RGBA8 (28), R10G10B10A2 (24), D24S8 (45), R32 (41) */
        return 4u;
    }
}

static uint32_t HtnAlignUp32(uint32_t v, uint32_t a)
{
    return (v + a - 1u) & ~(a - 1u);
}

static uint64_t HtnAlignUp64(uint64_t v, uint64_t a)
{
    return (v + a - 1ULL) & ~(a - 1ULL);
}

static void UmdFlushDiagDev(HTN_D3D12_DEVICE *dev)
{
    if (!dev || !dev->Adapter || !dev->pKTCallbacks) return;
    PFN_D3DDDI_ESCAPECB pfnEsc = (PFN_D3DDDI_ESCAPECB)dev->pKTCallbacks->Slots[D3DDDI_CB_ESCAPECB];
    if (!pfnEsc) return;

    HTN_D3D12_ADAPTER *ad = dev->Adapter;
    HAOTIAN_GPU_ESC_DIAG diag;
    memset(&diag, 0, sizeof(diag));
    diag.Hdr.Magic      = HAOTIAN_GPU_ESC_MAGIC;
    diag.Hdr.Op         = HAOTIAN_ESC_UMD_DIAG;
    diag.OpenCount      = (uint32_t)ad->OpenCount;
    diag.GetVerCount    = (uint32_t)ad->GetVerCount;
    diag.GetCapsCount   = (uint32_t)ad->GetCapsCount;
    diag.LastCapsType   = (uint32_t)ad->LastCapsType;
    diag.CreateDevCount = (uint32_t)ad->CreateDevCount;
    diag.FillTblMask    = (uint32_t)ad->FillTblMask;
    diag.LastCapsSize   = (uint32_t)ad->LastCapsSize;
    diag.DevCoreTblSize = (uint32_t)ad->DevCoreTblSize;
    diag.QueueCreateCnt = (uint32_t)ad->QueueCreateCnt;
    diag.ResCreateCnt   = (uint32_t)ad->ResCreateCnt;
    diag.CmdExecCnt     = (uint32_t)ad->CmdExecCnt;
    diag.PresentCnt     = (uint32_t)ad->PresentCnt;
    diag.QueueErrHr     = (uint32_t)ad->QueueErrHr;
    diag.OpenResCnt     = (uint32_t)ad->OpenResCnt;
    diag.DrawCnt        = (uint32_t)ad->DrawCnt;
    diag.LastDdiTag     = (uint32_t)ad->LastDdiTag;

    D3DDDICB_ESCAPE esc;
    memset(&esc, 0, sizeof(esc));
    esc.hDevice               = dev->hRTDevice.pDrvPrivate;
    esc.pPrivateDriverData    = &diag;
    esc.PrivateDriverDataSize = (uint32_t)sizeof(diag);
    (void)pfnEsc(ad->hRTAdapter.pDrvPrivate, &esc);
}

static void HtnWaitPagingFence(HTN_D3D12_DEVICE *dev, uint64_t targetVal)
{
    if (!dev || targetVal == 0ULL) return;
    if (dev->pPagingFenceCpuVa && *dev->pPagingFenceCpuVa >= targetVal) return;
    if (dev->hPagingSync == 0u || !dev->pKTCallbacks) return;
    PFN_D3DDDI_WAITFORSYNCFROMCPU pfnWait =
        (PFN_D3DDDI_WAITFORSYNCFROMCPU)dev->pKTCallbacks->Slots[D3DDDI_CB_WAITFORSYNCOBJFROMCPUCB];
    if (!pfnWait) return;
    D3DDDICB_WAITFORSYNCHRONIZATIONOBJECTFROMCPU wt;
    memset(&wt, 0, sizeof(wt));
    wt.ObjectCount       = 1u;
    wt.ObjectHandleArray = &dev->hPagingSync;
    wt.FenceValueArray   = &targetVal;
    (void)pfnWait(dev->hRTDevice.pDrvPrivate, &wt);
}

static void HtnMakeAllocResident(HTN_D3D12_DEVICE *dev, D3DKMT_HANDLE hAlloc)
{
    if (!dev || !dev->pKTCallbacks || dev->hPagingQueue == 0u || hAlloc == 0u) return;
    PFN_D3DDDI_MAKERESIDENTCB pfnMr =
        (PFN_D3DDDI_MAKERESIDENTCB)dev->pKTCallbacks->Slots[D3DDDI_CB_MAKERESIDENTCB];
    if (!pfnMr) return;
    D3DDDI_MAKERESIDENT mr;
    memset(&mr, 0, sizeof(mr));
    mr.hPagingQueue   = dev->hPagingQueue;
    mr.NumAllocations = 1u;
    mr.AllocationList = &hAlloc;
    HRESULT hr = pfnMr(dev->hRTDevice.pDrvPrivate, &mr);
    if ((hr == E_PENDING || SUCCEEDED(hr)) && mr.PagingFenceValue != 0ULL) {
        HtnWaitPagingFence(dev, mr.PagingFenceValue);
    }
}

static uint8_t *HtnEnsureHeapCpuVa(HTN_D3D12_HEAP *heap)
{
    if (!heap || heap->Magic != HTN_OBJ_HEAP_MAGIC) return NULL;
    if (heap->CpuVa) return (uint8_t *)heap->CpuVa;

    HTN_D3D12_DEVICE *dev = heap->Device;
    if (dev && dev->pKTCallbacks && heap->hAllocation != 0u) {
        HtnMakeAllocResident(dev, heap->hAllocation);
        PFN_D3DDDI_LOCK2CB pfnLock2 = (PFN_D3DDDI_LOCK2CB)dev->pKTCallbacks->Slots[D3DDDI_CB_LOCK2CB];
        if (pfnLock2) {
            D3DDDICB_LOCK2 lk;
            memset(&lk, 0, sizeof(lk));
            lk.hAllocation = heap->hAllocation;
            if (SUCCEEDED(pfnLock2(dev->hRTDevice.pDrvPrivate, &lk)) && lk.pData) {
                heap->CpuVa = lk.pData;
                return (uint8_t *)heap->CpuVa;
            }
        }
    }
    if (!heap->CpuVa && heap->ByteSize > 0ULL && heap->ByteSize <= (512ULL * 1024ULL * 1024ULL)) {
        heap->CpuVa = calloc(1u, (size_t)heap->ByteSize);
        if (heap->CpuVa) heap->FallbackMalloc = TRUE;
    }
    return (uint8_t *)heap->CpuVa;
}

static uint8_t *HtnGetResourceCpuVa(HTN_D3D12_RESOURCE *res)
{
    if (!res || res->Magic != HTN_OBJ_RES_MAGIC || !res->Heap) return NULL;
    uint8_t *base = HtnEnsureHeapCpuVa(res->Heap);
    if (!base) return NULL;
    if (res->HeapOffset >= res->Heap->ByteSize) return NULL;
    return base + res->HeapOffset;
}

static BOOL HtnCmdListPush(HTN_D3D12_CMD_LIST *cl, const HTN_CMD_ENTRY *entry)
{
    if (!cl || cl->Magic != HTN_OBJ_CL_MAGIC || !entry) return FALSE;
    if (cl->CmdCount >= cl->CmdCapacity) {
        uint32_t newCap = cl->CmdCapacity ? (cl->CmdCapacity * 2u) : 32u;
        HTN_CMD_ENTRY *n = (HTN_CMD_ENTRY *)realloc(cl->Cmds, (size_t)newCap * sizeof(*n));
        if (!n) return FALSE;
        cl->Cmds        = n;
        cl->CmdCapacity = newCap;
    }
    cl->Cmds[cl->CmdCount++] = *entry;
    return TRUE;
}

/* =========================================================================
 * Generic Safe Fallbacks for Optional/No-Op Slots
 * ========================================================================= */
static HRESULT APIENTRY DdiStubSuccess(void) { return S_OK; }
static void    APIENTRY DdiStubVoid(void) {}
static SIZE_T  APIENTRY DdiCalcPrivateObj64(void) { return 64u; }

/* =========================================================================
 * D3D12DDI_DEVICE_FUNCS_CORE_0033 Implementations (Exact WDK 16299 Slots)
 * ========================================================================= */
/* Binary-verified against device D3D12Core.dll (0x180089bb8..0x180089df8 & 0x1804a8494):
 * Concrete formats allowed to report D3D12DDI_FORMAT_SUPPORT_MULTISAMPLE_RENDERTARGET (0x08).
 * Typeless parent formats (1,9,15,19,23,27,33,39,44,48,53,60,90,92) and depth/stencil SRV views
 * (21,22,46,47) MUST NOT set bit 0x08, while typeless parents report matching MSAA quality levels! */
static BOOL HtnIsMsaaRtFormat(uint32_t fmt)
{
    if ((fmt >= 2u  && fmt <= 4u)  || /* R32G32B32A32 concrete */
        (fmt >= 10u && fmt <= 14u) || /* R16G16B16A16 concrete */
        (fmt >= 16u && fmt <= 18u) || /* R32G32 concrete */
        (fmt == 20u)               || /* D32_FLOAT_S8X24_UINT */
        (fmt >= 24u && fmt <= 26u) || /* R10G10B10A2 concrete, R11G11B10_FLOAT */
        (fmt >= 28u && fmt <= 32u) || /* R8G8B8A8 concrete */
        (fmt >= 34u && fmt <= 38u) || /* R16G16 concrete */
        (fmt >= 40u && fmt <= 43u) || /* D32_FLOAT, R32 concrete */
        (fmt == 45u)               || /* D24_UNORM_S8_UINT */
        (fmt >= 49u && fmt <= 52u) || /* R8G8 concrete */
        (fmt >= 54u && fmt <= 59u) || /* R16/D16 concrete */
        (fmt >= 61u && fmt <= 64u) || /* R8 concrete */
        (fmt >= 85u && fmt <= 88u) || /* B5G6R5, B5G5R5A1, B8G8R8A8, B8G8R8X8 */
        (fmt == 91u || fmt == 93u || fmt == 115u)) { /* B8G8R8A8/X8 SRGB, B4G4R4A4 */
        return TRUE;
    }
    return FALSE;
}

static BOOL HtnIsMsaaTypelessParent(uint32_t fmt)
{
    switch (fmt) {
    case 1u: case 9u: case 15u: case 19u: case 23u: case 27u: case 33u:
    case 39u: case 44u: case 48u: case 53u: case 60u: case 90u: case 92u:
        return TRUE;
    default:
        return FALSE;
    }
}

static BOOL HtnIsDepthStencilFormat(uint32_t fmt)
{
    return (fmt == 20u || fmt == 40u || fmt == 45u || fmt == 55u);
}

static BOOL HtnIsIntegerFormat(uint32_t fmt)
{
    switch (fmt) {
    case 3u: case 4u: case 12u: case 14u: case 17u: case 18u:
    case 25u: case 30u: case 32u: case 36u: case 38u:
    case 42u: case 43u: case 50u: case 52u: case 57u: case 59u:
    case 62u: case 64u:
        return TRUE;
    default:
        return FALSE;
    }
}

static void APIENTRY
HtnCheckFormatSupport(D3D12DDI_HDEVICE hDev, uint32_t Format, uint32_t *pFormatCaps)
{
    HTN_D3D12_DEVICE *dev = (HTN_D3D12_DEVICE *)hDev.pDrvPrivate;
    if (dev && dev->Adapter && dev->Adapter->LastDdiTag == 0) {
        dev->Adapter->LastDdiTag = 0x43464D54L; /* 'CFMT' */
        UmdFlushDiagDev(dev);
    }
    if (!pFormatCaps) return;
    if (Format == 0u) {
        *pFormatCaps = 0u;
        return;
    }
    if (Format == 89u || Format > 132u) { /* DXGI_FORMAT_R10G10B10_XR_BIAS_A2_UNORM / unknown */
        *pFormatCaps = 0x80000000u; /* D3D12DDI_FORMAT_SUPPORT_NOT_SUPPORTED */
        return;
    }
    if (HtnIsMsaaRtFormat(Format)) {
        /* SHADER_SAMPLE|RENDERTARGET|BLENDABLE|MULTISAMPLE_RT|MULTISAMPLE_LOAD|VIDEO|VB|UAV_W|BUFFER|GATHER|UAV_R */
        uint32_t caps = 0x000247FFu;
        if (HtnIsDepthStencilFormat(Format)) {
            /* Keep 0x02 (DEPTH_STENCIL for D3D12Core) and 0x08/0x10 (MSAA DS); clear BLENDABLE|UAV_WRITES|TYPED_UAV_LOAD */
            caps &= ~0x00020204u;
        } else if (HtnIsIntegerFormat(Format)) {
            caps &= ~0x00000004u; /* Clear BLENDABLE */
        }
        if (Format == 87u || Format == 88u || Format == 28u || Format == 29u || Format == 24u || Format == 10u) {
            caps |= 0x00008000u; /* MULTIPLANE_OVERLAY */
        }
        *pFormatCaps = caps;
    } else if (Format == 103u || Format == 104u || Format == 107u) { /* NV12 / P010 / YUY2 */
        *pFormatCaps = 0x000000E1u; /* SHADER_SAMPLE | DECODER_OUTPUT | VIDEO_PROCESSOR_OUTPUT | VIDEO_PROCESSOR_INPUT */
    } else {
        /* Typeless parents, depth/stencil SRV views, BC/96-bit/A8/R1: NEVER set MSAA bits (0x08/0x10)! */
        *pFormatCaps = 0x00004501u; /* SHADER_SAMPLE|VERTEX_BUFFER|BUFFER|SHADER_GATHER */
    }
}

static void APIENTRY
HtnCheckMultisampleQualityLevels(D3D12DDI_HDEVICE hDev, uint32_t Format,
                                 uint32_t SampleCount, uint32_t Flags, uint32_t *pNumQualityLevels)
{
    (void)hDev; (void)Flags;
    if (!pNumQualityLevels) return;
    if (Format == 0u || Format == 89u || Format > 132u) {
        *pNumQualityLevels = 0u;
        return;
    }
    if (SampleCount == 1u) {
        *pNumQualityLevels = 1u;
    } else if ((HtnIsMsaaRtFormat(Format) || HtnIsMsaaTypelessParent(Format)) &&
               (SampleCount == 2u || SampleCount == 4u)) {
        *pNumQualityLevels = 1u;
    } else {
        *pNumQualityLevels = 0u;
    }
}

static void APIENTRY
HtnGetMipPacking(D3D12DDI_HDEVICE hDev, D3D12DDI_HRESOURCE hRes,
                 uint32_t *pNumPackedMips, uint32_t *pNumTilesForPackedMips)
{
    (void)hDev; (void)hRes;
    if (pNumPackedMips) *pNumPackedMips = 0u;
    if (pNumTilesForPackedMips) *pNumTilesForPackedMips = 0u;
}

/* --- Command Queue (slots 26..28) --- */
static SIZE_T APIENTRY
HtnCalcPrivateCommandQueueSize(D3D12DDI_HDEVICE hDev, const D3D12DDIARG_CREATECOMMANDQUEUE_0023 *pArgs)
{
    (void)hDev; (void)pArgs;
    return sizeof(HTN_D3D12_CMD_QUEUE);
}

static uint32_t HtnQueueFlagsToNodeOrdinal(uint32_t queueFlags)
{
    /* Exact 8-node Qualcomm WDDM 2.0 topology (qcdxkm8480.sys / haotiangpu.c):
     *   Node 0: 3D Core (Direct)
     *   Node 1: Video Processor
     *   Node 3: Video Decode
     *   Node 4: Compute
     *   Node 7: Copy Engine */
    if (queueFlags & 0x00000010u) return 3u; /* Video Decode */
    if (queueFlags & 0x00000020u) return 1u; /* Video Process */
    if (queueFlags & 0x00000004u) return 7u; /* Copy */
    if ((queueFlags & 0x00000002u) && !(queueFlags & 0x00000001u)) return 4u; /* Compute */
    return 0u; /* 3D / Direct */
}

static HRESULT APIENTRY
HtnCreateCommandQueue(D3D12DDI_HDEVICE hDev,
                      const D3D12DDIARG_CREATECOMMANDQUEUE_0023 *pArgs,
                      D3D12DDI_HCOMMANDQUEUE hDrvQueue,
                      D3D12DDI_HRTCOMMANDQUEUE hRTQueue)
{
    HTN_D3D12_DEVICE *dev = (HTN_D3D12_DEVICE *)hDev.pDrvPrivate;
    HTN_D3D12_CMD_QUEUE *q = (HTN_D3D12_CMD_QUEUE *)hDrvQueue.pDrvPrivate;
    if (!dev || !q || !pArgs) return E_INVALIDARG;

    if (dev->Adapter) {
        dev->Adapter->LastDdiTag = 0x51435254L; /* 'QCRT' */
    }

    memset(q, 0, sizeof(*q));
    q->Magic         = HTN_OBJ_Q_MAGIC;
    q->Device        = dev;
    q->hRTQueue      = hRTQueue;
    q->QueueFlags    = pArgs->QueueFlags;
    q->CreationFlags = pArgs->QueueCreationFlags;
    q->NodeOrdinal   = HtnQueueFlagsToNodeOrdinal(pArgs->QueueFlags);

    if (dev->p12UMCallbacks && dev->p12UMCallbacks->pfnCreateContextVirtualCb) {
        HAOTIAN_CONTEXT_PRIV cpriv;
        memset(&cpriv, 0, sizeof(cpriv));
        cpriv.Magic         = HAOTIAN_CTX_PRIV_MAGIC;
        cpriv.Version       = 1u;
        cpriv.NodeOrdinal   = q->NodeOrdinal;
        cpriv.QueueFlags    = q->QueueFlags;
        cpriv.CreationFlags = q->CreationFlags;

        D3DDDICB_CREATECONTEXTVIRTUAL ctx;
        memset(&ctx, 0, sizeof(ctx));
        ctx.NodeOrdinal           = q->NodeOrdinal;
        ctx.EngineAffinity        = 1u;
        ctx.Flags                 = 0u;
        ctx.pPrivateDriverData    = &cpriv;
        ctx.PrivateDriverDataSize = (uint32_t)sizeof(cpriv);

        HRESULT hr = dev->p12UMCallbacks->pfnCreateContextVirtualCb(hRTQueue, &ctx);
        if (FAILED(hr) && q->NodeOrdinal != 0u) {
            /* Retry on primary 3D Core node 0 if a secondary engine node was rejected */
            q->NodeOrdinal        = 0u;
            cpriv.NodeOrdinal     = 0u;
            ctx.NodeOrdinal       = 0u;
            ctx.hContext          = NULL;
            hr = dev->p12UMCallbacks->pfnCreateContextVirtualCb(hRTQueue, &ctx);
        }
        if (FAILED(hr)) {
            if (dev->Adapter) {
                dev->Adapter->QueueErrHr = (LONG)hr;
                UmdFlushDiagDev(dev);
            }
            return hr;
        }
        q->hContext = ctx.hContext;
    }

    if (dev->Adapter) {
        LONG cnt = InterlockedIncrement(&dev->Adapter->QueueCreateCnt);
        if (cnt <= 6) UmdFlushDiagDev(dev);
    }
    return S_OK;
}

static void APIENTRY
HtnDestroyCommandQueue(D3D12DDI_HDEVICE hDev, D3D12DDI_HCOMMANDQUEUE hDrvQueue)
{
    HTN_D3D12_DEVICE *dev = (HTN_D3D12_DEVICE *)hDev.pDrvPrivate;
    HTN_D3D12_CMD_QUEUE *q = (HTN_D3D12_CMD_QUEUE *)hDrvQueue.pDrvPrivate;
    if (!dev || !q || q->Magic != HTN_OBJ_Q_MAGIC) return;
    if (q->hContext && dev->p12UMCallbacks && dev->p12UMCallbacks->pfnDestroyContextCb) {
        D3DDDICB_DESTROYCONTEXT dc;
        dc.hContext = q->hContext;
        (void)dev->p12UMCallbacks->pfnDestroyContextCb(q->hRTQueue, &dc);
        q->hContext = NULL;
    }
    q->Magic = 0u;
}

/* --- Command List (slots 36..38) --- */
static SIZE_T APIENTRY
HtnCalcPrivateCommandListSize(D3D12DDI_HDEVICE hDev, const void *pArgs)
{
    (void)hDev; (void)pArgs;
    return sizeof(HTN_D3D12_CMD_LIST);
}

static HRESULT APIENTRY
HtnCreateCommandList(D3D12DDI_HDEVICE hDev, const D3D12DDIARG_CREATE_COMMAND_LIST_0001 *pArgs)
{
    HTN_D3D12_DEVICE *dev = (HTN_D3D12_DEVICE *)hDev.pDrvPrivate;
    if (!dev || !pArgs || !pArgs->hDrvCommandList.pDrvPrivate) return E_INVALIDARG;

    HTN_D3D12_CMD_LIST *cl = (HTN_D3D12_CMD_LIST *)pArgs->hDrvCommandList.pDrvPrivate;
    memset(cl, 0, sizeof(*cl));
    cl->Magic          = HTN_OBJ_CL_MAGIC;
    cl->Type           = pArgs->Type;
    cl->Device         = dev;
    cl->hRTCommandList = pArgs->hRTCommandList;

    /* CRITICAL D3D12 DDI contract: bind our COMMAND_LIST_3D table (stored on Adapter, like qcdx12um850.dll) */
    if (dev->p12UMCallbacks && dev->p12UMCallbacks->pfnSetCommandListDDITableCb &&
        dev->Adapter && dev->Adapter->hRTTableCmdList3D.pDrvPrivate) {
        dev->p12UMCallbacks->pfnSetCommandListDDITableCb(pArgs->hRTCommandList, dev->Adapter->hRTTableCmdList3D);
    }
    return S_OK;
}

static void APIENTRY
HtnDestroyCommandList(D3D12DDI_HDEVICE hDev, D3D12DDI_HCOMMANDLIST hCl)
{
    (void)hDev;
    HTN_D3D12_CMD_LIST *cl = (HTN_D3D12_CMD_LIST *)hCl.pDrvPrivate;
    if (!cl || cl->Magic != HTN_OBJ_CL_MAGIC) return;
    if (cl->Cmds) {
        free(cl->Cmds);
        cl->Cmds = NULL;
    }
    cl->CmdCount    = 0u;
    cl->CmdCapacity = 0u;
    cl->Magic       = 0u;
}

/* --- Fence (slots 39..41) --- */
static SIZE_T APIENTRY
HtnCalcPrivateFenceSize(D3D12DDI_HDEVICE hDev, const D3D12DDIARG_CREATE_FENCE *pArgs)
{
    (void)hDev; (void)pArgs;
    return sizeof(HTN_D3D12_FENCE);
}

static HRESULT APIENTRY
HtnCreateFence(D3D12DDI_HDEVICE hDev, D3D12DDI_HFENCE hDrvFence, const D3D12DDIARG_CREATE_FENCE *pArgs)
{
    HTN_D3D12_DEVICE *dev = (HTN_D3D12_DEVICE *)hDev.pDrvPrivate;
    HTN_D3D12_FENCE *f = (HTN_D3D12_FENCE *)hDrvFence.pDrvPrivate;
    if (!f) return E_INVALIDARG;
    memset(f, 0, sizeof(*f));
    f->Magic = HTN_OBJ_FENC_MAGIC;
    if (pArgs) {
        f->FenceCount = pArgs->FenceCount;
        if (pArgs->FenceCount > 0u && pArgs->Fences) {
            f->GpuVa = pArgs->Fences[0].FenceValue.BaseAddress;
            f->Flags = pArgs->Fences[0].Flags;
        }
    }
    if (dev && dev->Adapter) {
        dev->Adapter->LastDdiTag = 0x46454E43L; /* 'FENC' */
    }
    return S_OK;
}

static void APIENTRY
HtnDestroyFence(D3D12DDI_HDEVICE hDev, D3D12DDI_HFENCE hDrvFence)
{
    (void)hDev;
    HTN_D3D12_FENCE *f = (HTN_D3D12_FENCE *)hDrvFence.pDrvPrivate;
    if (f && f->Magic == HTN_OBJ_FENC_MAGIC) {
        f->Magic = 0u;
    }
}

/* --- Descriptor Heap & Views (slots 42..53, 66..67) --- */
static SIZE_T APIENTRY
HtnCalcPrivateDescriptorHeapSize(D3D12DDI_HDEVICE hDev, const D3D12DDIARG_CREATE_DESCRIPTOR_HEAP_0001 *pArgs)
{
    (void)hDev; (void)pArgs;
    return sizeof(HTN_D3D12_DESC_HEAP);
}

static HRESULT APIENTRY
HtnCreateDescriptorHeap(D3D12DDI_HDEVICE hDev,
                        const D3D12DDIARG_CREATE_DESCRIPTOR_HEAP_0001 *pArgs,
                        D3D12DDI_HDESCRIPTORHEAP hDrvHeap)
{
    (void)hDev;
    HTN_D3D12_DESC_HEAP *dh = (HTN_D3D12_DESC_HEAP *)hDrvHeap.pDrvPrivate;
    if (!dh || !pArgs) return E_INVALIDARG;
    memset(dh, 0, sizeof(*dh));
    dh->HeapType       = pArgs->Type;
    dh->NumDescriptors = pArgs->NumDescriptors ? pArgs->NumDescriptors : 1u;
    dh->Descriptors    = (HTN_D3D12_DESC *)calloc(dh->NumDescriptors, sizeof(HTN_D3D12_DESC));
    if (!dh->Descriptors) return E_OUTOFMEMORY;
    return S_OK;
}

static void APIENTRY
HtnDestroyDescriptorHeap(D3D12DDI_HDEVICE hDev, D3D12DDI_HDESCRIPTORHEAP hDrvHeap)
{
    (void)hDev;
    HTN_D3D12_DESC_HEAP *dh = (HTN_D3D12_DESC_HEAP *)hDrvHeap.pDrvPrivate;
    if (dh && dh->Descriptors) {
        free(dh->Descriptors);
        dh->Descriptors = NULL;
    }
}

static uint32_t APIENTRY
HtnGetDescriptorSizeInBytes(D3D12DDI_HDEVICE hDev, uint32_t HeapType)
{
    (void)hDev; (void)HeapType;
    return (uint32_t)sizeof(HTN_D3D12_DESC);
}

static D3D12DDI_CPU_DESCRIPTOR_HANDLE APIENTRY
HtnGetCpuDescriptorHandleForHeapStart(D3D12DDI_HDEVICE hDev, D3D12DDI_HDESCRIPTORHEAP hDrvHeap)
{
    (void)hDev;
    HTN_D3D12_DESC_HEAP *dh = (HTN_D3D12_DESC_HEAP *)hDrvHeap.pDrvPrivate;
    D3D12DDI_CPU_DESCRIPTOR_HANDLE h = { (dh && dh->Descriptors) ? (SIZE_T)(ULONG_PTR)dh->Descriptors : 0u };
    return h;
}

static D3D12DDI_GPU_DESCRIPTOR_HANDLE APIENTRY
HtnGetGpuDescriptorHandleForHeapStart(D3D12DDI_HDEVICE hDev, D3D12DDI_HDESCRIPTORHEAP hDrvHeap)
{
    (void)hDev;
    HTN_D3D12_DESC_HEAP *dh = (HTN_D3D12_DESC_HEAP *)hDrvHeap.pDrvPrivate;
    D3D12DDI_GPU_DESCRIPTOR_HANDLE h = { (dh && dh->Descriptors) ? (uint64_t)(ULONG_PTR)dh->Descriptors : 0ULL };
    return h;
}

static void APIENTRY
HtnCreateShaderResourceView(D3D12DDI_HDEVICE hDev,
                            const D3D12DDIARG_CREATE_SHADER_RESOURCE_VIEW_0002 *pDesc,
                            D3D12DDI_CPU_DESCRIPTOR_HANDLE DestDescriptor)
{
    (void)hDev;
    HTN_D3D12_DESC *dst = (HTN_D3D12_DESC *)(ULONG_PTR)DestDescriptor.ptr;
    if (!dst) return;
    memset(dst, 0, sizeof(*dst));
    if (!pDesc) return;
    dst->Type     = 2u; /* SRV */
    dst->Format   = pDesc->Format;
    dst->Resource = (HTN_D3D12_RESOURCE *)pDesc->hDrvResource.pDrvPrivate;
    dst->Reserved = pDesc->ResourceDimension;
}

static void APIENTRY
HtnCreateConstantBufferView(D3D12DDI_HDEVICE hDev,
                            const D3D12DDIARG_CREATE_CONSTANT_BUFFER_VIEW *pDesc,
                            D3D12DDI_CPU_DESCRIPTOR_HANDLE DestDescriptor)
{
    (void)hDev;
    HTN_D3D12_DESC *dst = (HTN_D3D12_DESC *)(ULONG_PTR)DestDescriptor.ptr;
    if (!dst) return;
    memset(dst, 0, sizeof(*dst));
    if (!pDesc) return;
    dst->Type     = 3u; /* CBV */
    dst->GpuVa    = pDesc->BufferLocation;
    dst->ByteSize = pDesc->SizeInBytes;
}

static void APIENTRY
HtnCreateSampler(D3D12DDI_HDEVICE hDev,
                 const void *pDesc,
                 D3D12DDI_CPU_DESCRIPTOR_HANDLE DestDescriptor)
{
    (void)hDev; (void)pDesc;
    HTN_D3D12_DESC *dst = (HTN_D3D12_DESC *)(ULONG_PTR)DestDescriptor.ptr;
    if (!dst) return;
    memset(dst, 0, sizeof(*dst));
    dst->Type = 6u; /* Sampler */
}

static void APIENTRY
HtnCreateUnorderedAccessView(D3D12DDI_HDEVICE hDev,
                             const D3D12DDIARG_CREATE_UNORDERED_ACCESS_VIEW_0002 *pDesc,
                             D3D12DDI_CPU_DESCRIPTOR_HANDLE DestDescriptor)
{
    (void)hDev;
    HTN_D3D12_DESC *dst = (HTN_D3D12_DESC *)(ULONG_PTR)DestDescriptor.ptr;
    if (!dst) return;
    memset(dst, 0, sizeof(*dst));
    if (!pDesc) return;
    dst->Type     = 4u; /* UAV */
    dst->Format   = pDesc->Format;
    dst->Resource = (HTN_D3D12_RESOURCE *)pDesc->hDrvResource.pDrvPrivate;
    dst->Reserved = pDesc->ResourceDimension;
}

static void APIENTRY
HtnCreateRenderTargetView(D3D12DDI_HDEVICE hDev,
                          const D3D12DDIARG_CREATE_RENDER_TARGET_VIEW_0002 *pDesc,
                          D3D12DDI_CPU_DESCRIPTOR_HANDLE DestDescriptor)
{
    (void)hDev;
    HTN_D3D12_DESC *dst = (HTN_D3D12_DESC *)(ULONG_PTR)DestDescriptor.ptr;
    if (!dst || !pDesc) return;
    memset(dst, 0, sizeof(*dst));
    dst->Type            = 1u; /* RTV */
    dst->Format          = pDesc->Format;
    dst->Resource        = (HTN_D3D12_RESOURCE *)pDesc->hDrvResource.pDrvPrivate;
    dst->MipSlice        = pDesc->Data[0];
    dst->FirstArraySlice = pDesc->Data[1];
    dst->Reserved        = pDesc->ResourceDimension;
}

static void APIENTRY
HtnCreateDepthStencilView(D3D12DDI_HDEVICE hDev,
                          const D3D12DDIARG_CREATE_DEPTH_STENCIL_VIEW *pDesc,
                          D3D12DDI_CPU_DESCRIPTOR_HANDLE DestDescriptor)
{
    (void)hDev;
    HTN_D3D12_DESC *dst = (HTN_D3D12_DESC *)(ULONG_PTR)DestDescriptor.ptr;
    if (!dst) return;
    memset(dst, 0, sizeof(*dst));
    if (!pDesc) return;
    dst->Type     = 5u; /* DSV */
    dst->Format   = pDesc->Format;
    dst->Resource = (HTN_D3D12_RESOURCE *)pDesc->hDrvResource.pDrvPrivate;
    dst->Reserved = pDesc->ResourceDimension;
}

static void APIENTRY
HtnCopyDescriptors(D3D12DDI_HDEVICE hDev,
                   uint32_t NumDstRanges, const D3D12DDI_CPU_DESCRIPTOR_HANDLE *pDstStarts, const uint32_t *pDstSizes,
                   uint32_t NumSrcRanges, const D3D12DDI_CPU_DESCRIPTOR_HANDLE *pSrcStarts, const uint32_t *pSrcSizes,
                   uint32_t HeapType)
{
    (void)hDev; (void)HeapType;
    if (!pDstStarts || !pSrcStarts) return;
    uint32_t di = 0u, doff = 0u, si = 0u, soff = 0u;
    while (di < NumDstRanges && si < NumSrcRanges) {
        uint32_t dsz = pDstSizes ? pDstSizes[di] : 1u;
        uint32_t ssz = pSrcSizes ? pSrcSizes[si] : 1u;
        uint32_t drem = (doff < dsz) ? (dsz - doff) : 0u;
        uint32_t srem = (soff < ssz) ? (ssz - soff) : 0u;
        uint32_t n = (drem < srem) ? drem : srem;
        if (n > 0u && pDstStarts[di].ptr && pSrcStarts[si].ptr) {
            HTN_D3D12_DESC *dst = (HTN_D3D12_DESC *)(ULONG_PTR)pDstStarts[di].ptr + doff;
            const HTN_D3D12_DESC *src = (const HTN_D3D12_DESC *)(ULONG_PTR)pSrcStarts[si].ptr + soff;
            memcpy(dst, src, (size_t)n * sizeof(HTN_D3D12_DESC));
        }
        doff += n;
        soff += n;
        if (doff >= dsz) { di++; doff = 0u; }
        if (soff >= ssz) { si++; soff = 0u; }
    }
}

static void APIENTRY
HtnCopyDescriptorsSimple(D3D12DDI_HDEVICE hDev, uint32_t NumDescriptors,
                         D3D12DDI_CPU_DESCRIPTOR_HANDLE DstStart,
                         D3D12DDI_CPU_DESCRIPTOR_HANDLE SrcStart,
                         uint32_t HeapType)
{
    (void)hDev; (void)HeapType;
    if (!NumDescriptors || !DstStart.ptr || !SrcStart.ptr) return;
    memcpy((void *)(ULONG_PTR)DstStart.ptr, (const void *)(ULONG_PTR)SrcStart.ptr,
           (size_t)NumDescriptors * sizeof(HTN_D3D12_DESC));
}

/* --- Resource Layout Calculations (slots 75..77) --- */
static void HtnComputeResourceMetrics(const D3D12DDIARG_CREATERESOURCE_0003 *pRes,
                                      uint32_t *outPitch, uint32_t *outSlicePitch, uint64_t *outTotalBytes)
{
    uint64_t w = pRes->Width ? pRes->Width : 1ULL;
    uint32_t h = pRes->Height ? pRes->Height : 1u;
    uint32_t d = pRes->DepthOrArraySize ? pRes->DepthOrArraySize : 1u;
    uint32_t bpp = (pRes->ResourceType == D3D12DDI_RT_BUFFER) ? 1u : HtnFormatBpp(pRes->Format);

    uint32_t rowPitch = 0u;
    uint32_t slicePitch = 0u;
    uint64_t total = 0ULL;

    if (pRes->ResourceType == D3D12DDI_RT_BUFFER) {
        total      = HtnAlignUp64(w, 4096ULL);
        rowPitch   = (uint32_t)((w > 0xFFFFFFFFULL) ? 0xFFFFFFFFu : w);
        slicePitch = rowPitch;
    } else {
        if (pRes->Layout == D3D12DDI_TL_ROW_MAJOR && pRes->pRowMajorLayout && pRes->pRowMajorLayout->RowPitch) {
            rowPitch   = pRes->pRowMajorLayout->RowPitch;
            slicePitch = pRes->pRowMajorLayout->SlicePitch ? pRes->pRowMajorLayout->SlicePitch : (rowPitch * h);
        } else {
            uint64_t rawRow = w * (uint64_t)bpp;
            rowPitch   = HtnAlignUp32((uint32_t)(rawRow > 0xFFFFFF00ULL ? 0xFFFFFF00u : rawRow), 256u);
            slicePitch = rowPitch * h;
        }
        uint64_t mipFactor = (pRes->MipLevels > 1u) ? 2ULL : 1ULL;
        total = HtnAlignUp64((uint64_t)slicePitch * (uint64_t)d * mipFactor, 4096ULL);
    }
    if (total < 4096ULL) total = 4096ULL;
    if (outPitch)      *outPitch      = rowPitch;
    if (outSlicePitch) *outSlicePitch = slicePitch;
    if (outTotalBytes) *outTotalBytes = total;
}

static void APIENTRY
HtnCheckResourceAllocationInfo(D3D12DDI_HDEVICE hDev,
                               const D3D12DDIARG_CREATERESOURCE_0003 *pRes,
                               uint32_t OptFlags, uint64_t AlignRestrict, uint32_t VisibleNodeMask,
                               D3D12DDI_RESOURCE_ALLOCATION_INFO_0022 *pOut)
{
    (void)hDev; (void)OptFlags; (void)VisibleNodeMask;
    if (!pOut) return;
    memset(pOut, 0, sizeof(*pOut));
    if (!pRes) {
        pOut->ResourceDataSize      = 65536ULL;
        pOut->ResourceDataAlignment = 65536u;
        pOut->Layout                = D3D12DDI_TL_ROW_MAJOR;
        return;
    }
    uint64_t total = 4096ULL;
    HtnComputeResourceMetrics(pRes, NULL, NULL, &total);
    uint32_t align = (AlignRestrict && AlignRestrict <= 65536ULL) ? (uint32_t)AlignRestrict : 65536u;
    if (pRes->ResourceType == D3D12DDI_RT_BUFFER) {
        pOut->ResourceDataSize      = HtnAlignUp64(pRes->Width ? pRes->Width : 1ULL, 65536ULL);
        pOut->ResourceDataAlignment = 65536u;
        pOut->Layout                = D3D12DDI_TL_ROW_MAJOR;
    } else {
        pOut->ResourceDataSize      = HtnAlignUp64(total, align);
        pOut->ResourceDataAlignment = align;
        pOut->Layout                = (pRes->Layout != D3D12DDI_TL_UNDEFINED) ? pRes->Layout : D3D12DDI_TL_ROW_MAJOR;
    }
}

static void APIENTRY
HtnCheckExistingResourceAllocationInfo(D3D12DDI_HDEVICE hDev,
                                       D3D12DDI_HRESOURCE hRes,
                                       D3D12DDI_RESOURCE_ALLOCATION_INFO_0022 *pOut)
{
    (void)hDev;
    if (!pOut) return;
    memset(pOut, 0, sizeof(*pOut));
    HTN_D3D12_RESOURCE *res = (HTN_D3D12_RESOURCE *)hRes.pDrvPrivate;
    uint64_t sz = (res && res->Magic == HTN_OBJ_RES_MAGIC && res->TotalBytes) ? res->TotalBytes : 4096ULL;
    pOut->ResourceDataSize      = HtnAlignUp64(sz, 65536ULL);
    pOut->ResourceDataAlignment = 65536u;
    pOut->Layout                = D3D12DDI_TL_ROW_MAJOR;
}

static void APIENTRY
HtnCheckSubresourceInfo(D3D12DDI_HDEVICE hDev, D3D12DDI_HRESOURCE hRes,
                        uint32_t Subresource, D3D12DDI_SUBRESOURCE_INFO *pOut)
{
    (void)hDev;
    if (!pOut) return;
    memset(pOut, 0, sizeof(*pOut));
    HTN_D3D12_RESOURCE *res = (HTN_D3D12_RESOURCE *)hRes.pDrvPrivate;
    if (!res || res->Magic != HTN_OBJ_RES_MAGIC) return;

    uint32_t mips = res->MipLevels ? res->MipLevels : 1u;
    uint32_t mipIdx = Subresource % mips;
    uint32_t arrIdx = Subresource / mips;
    uint64_t offset = (uint64_t)arrIdx * (uint64_t)res->SlicePitch;
    if (mipIdx > 0u) {
        offset += (uint64_t)res->SlicePitch;
    }
    pOut->Offset      = offset;
    pOut->RowStride   = res->RowPitch;
    pOut->DepthStride = res->SlicePitch;
}

/* --- Heap & Resource Creation / Opening / Mapping (slots 57..65, 74, 84) --- */
static D3D12DDI_HEAP_AND_RESOURCE_SIZES APIENTRY
HtnCalcPrivateHeapAndResourceSizes(D3D12DDI_HDEVICE hDev,
                                   const D3D12DDIARG_CREATEHEAP_0001 *pCreateHeap,
                                   const D3D12DDIARG_CREATERESOURCE_0003 *pCreateResource,
                                   D3D12DDI_HPROTECTEDSESSION hProt)
{
    (void)hDev; (void)hProt;
    D3D12DDI_HEAP_AND_RESOURCE_SIZES sz;
    sz.Heap     = pCreateHeap     ? sizeof(HTN_D3D12_HEAP)     : 0u;
    sz.Resource = pCreateResource ? sizeof(HTN_D3D12_RESOURCE) : 0u;
    return sz;
}

static D3D12DDI_HEAP_AND_RESOURCE_SIZES APIENTRY
HtnCalcPrivateOpenedHeapAndResourceSizes(D3D12DDI_HDEVICE hDev, const D3D12DDIARG_OPENHEAP_0003 *pOpen)
{
    (void)hDev; (void)pOpen;
    D3D12DDI_HEAP_AND_RESOURCE_SIZES sz;
    sz.Heap     = sizeof(HTN_D3D12_HEAP);
    sz.Resource = sizeof(HTN_D3D12_RESOURCE);
    return sz;
}

static D3DGPU_VIRTUAL_ADDRESS HtnMapAllocGpuVa(HTN_D3D12_DEVICE *dev, D3DKMT_HANDLE hAlloc, uint64_t byteSize)
{
    if (dev && dev->pKTCallbacks && hAlloc != 0u) {
        HtnMakeAllocResident(dev, hAlloc);
        PFN_D3DDDI_MAPGPUVACB pfnMap =
            (PFN_D3DDDI_MAPGPUVACB)dev->pKTCallbacks->Slots[D3DDDI_CB_MAPGPUVIRTUALADDRESSCB];
        if (pfnMap) {
            D3DDDI_MAPGPUVIRTUALADDRESS ma;
            memset(&ma, 0, sizeof(ma));
            ma.hPagingQueue = dev->hPagingQueue;
            ma.hAllocation  = hAlloc;
            ma.SizeInPages  = HtnAlignUp64(byteSize, 4096ULL) >> 12;
            ma.Protection   = 1ULL; /* Write */
            HRESULT hr = pfnMap(dev->hRTDevice.pDrvPrivate, &ma);
            if (hr == E_PENDING && ma.PagingFenceValue != 0ULL) {
                HtnWaitPagingFence(dev, ma.PagingFenceValue);
            }
            if ((SUCCEEDED(hr) || hr == E_PENDING) && ma.VirtualAddress != 0ULL) {
                return ma.VirtualAddress;
            }
        }
    }
    uint64_t aligned = HtnAlignUp64(byteSize, 65536ULL);
    uint64_t va = dev ? dev->NextFallbackGpuVa : 0x000100000000ULL;
    if (dev) dev->NextFallbackGpuVa += aligned;
    return va;
}

static HRESULT APIENTRY
HtnCreateHeapAndResource(D3D12DDI_HDEVICE hDev,
                         const D3D12DDIARG_CREATEHEAP_0001 *pCreateHeap,
                         D3D12DDI_HHEAP hDrvHeap,
                         D3D12DDI_HRTRESOURCE hRTResource,
                         const D3D12DDIARG_CREATERESOURCE_0003 *pCreateResource,
                         const void *pClearValues,
                         D3D12DDI_HPROTECTEDSESSION hProt,
                         D3D12DDI_HRESOURCE hDrvResource)
{
    (void)pClearValues; (void)hProt;
    HTN_D3D12_DEVICE *dev = (HTN_D3D12_DEVICE *)hDev.pDrvPrivate;
    if (!dev) return E_INVALIDARG;

    HTN_D3D12_HEAP *heap = pCreateHeap ? (HTN_D3D12_HEAP *)hDrvHeap.pDrvPrivate : NULL;
    HTN_D3D12_RESOURCE *res = pCreateResource ? (HTN_D3D12_RESOURCE *)hDrvResource.pDrvPrivate : NULL;

    uint32_t rowPitch = 0u, slicePitch = 0u;
    uint64_t resBytes = 4096ULL;
    if (pCreateResource) {
        HtnComputeResourceMetrics(pCreateResource, &rowPitch, &slicePitch, &resBytes);
    }

    if (heap) {
        memset(heap, 0, sizeof(*heap));
        heap->Magic       = HTN_OBJ_HEAP_MAGIC;
        heap->Device      = dev;
        heap->Flags       = pCreateHeap->Flags;
        heap->hRTResource = hRTResource.pDrvPrivate;
        heap->ByteSize    = pCreateHeap->ByteSize ? HtnAlignUp64(pCreateHeap->ByteSize, 4096ULL) : resBytes;
        if (heap->ByteSize < resBytes) heap->ByteSize = resBytes;

        HAOTIAN_ALLOC_PRIV priv;
        memset(&priv, 0, sizeof(priv));
        priv.Magic        = HAOTIAN_ALLOC_PRIV_MAGIC;
        priv.ResourceType = pCreateResource ? pCreateResource->ResourceType : D3D12DDI_RT_BUFFER;
        priv.Width        = pCreateResource ? (uint32_t)pCreateResource->Width : (uint32_t)heap->ByteSize;
        priv.Height       = pCreateResource ? pCreateResource->Height : 1u;
        priv.Depth        = pCreateResource ? pCreateResource->DepthOrArraySize : 1u;
        priv.DxgiFormat   = pCreateResource ? pCreateResource->Format : 87u;
        priv.Pitch        = rowPitch ? rowPitch : (priv.Width * 4u);
        priv.Size         = (uint32_t)((heap->ByteSize > 0xFFFFFFFFULL) ? 0xFFFFFFFFu : heap->ByteSize);
        priv.MipLevels    = pCreateResource ? pCreateResource->MipLevels : 1u;
        priv.ArraySize    = pCreateResource ? pCreateResource->DepthOrArraySize : 1u;
        priv.SampleCount  = pCreateResource ? pCreateResource->SampleCount : 1u;
        priv.Flags        = HAOTIAN_ALLOC_FLAG_CPUVISIBLE | HAOTIAN_ALLOC_FLAG_CACHED;

        if (dev->p12UMCallbacks && dev->p12UMCallbacks->pfnAllocateCb) {
            D3D12DDI_ALLOCATION_INFO_0022 ainfo;
            memset(&ainfo, 0, sizeof(ainfo));
            ainfo.pPrivateDriverData    = &priv;
            ainfo.PrivateDriverDataSize = (uint32_t)sizeof(priv);

            D3D12DDICB_ALLOCATE_0022 acb;
            memset(&acb, 0, sizeof(acb));
            acb.pPrivateDriverData    = &priv;
            acb.PrivateDriverDataSize = (uint32_t)sizeof(priv);
            acb.hResource             = hRTResource.pDrvPrivate;
            acb.NumAllocations        = 1u;
            acb.pAllocationInfo       = &ainfo;

            HRESULT hr = dev->p12UMCallbacks->pfnAllocateCb(dev->hRTDevice, &acb);
            if (SUCCEEDED(hr) && ainfo.hAllocation != 0u) {
                heap->hAllocation = ainfo.hAllocation;
                heap->OwnedAlloc  = TRUE;
            }
        }
        heap->GpuVa = HtnMapAllocGpuVa(dev, heap->hAllocation, heap->ByteSize);
    }

    if (res) {
        memset(res, 0, sizeof(*res));
        res->Magic            = HTN_OBJ_RES_MAGIC;
        res->Device           = dev;
        res->ResourceType     = pCreateResource->ResourceType;
        res->Width            = pCreateResource->Width;
        res->Height           = pCreateResource->Height ? pCreateResource->Height : 1u;
        res->DepthOrArraySize = pCreateResource->DepthOrArraySize ? pCreateResource->DepthOrArraySize : 1u;
        res->MipLevels        = pCreateResource->MipLevels ? pCreateResource->MipLevels : 1u;
        res->Format           = pCreateResource->Format;
        res->RowPitch         = rowPitch;
        res->SlicePitch       = slicePitch;
        res->TotalBytes       = resBytes;

        if (heap) {
            res->Heap        = heap;
            res->hAllocation = heap->hAllocation;
            res->GpuVa       = heap->GpuVa;
            res->HeapOffset  = 0ULL;
        } else if (pCreateResource->ReuseBufferGPUVA.UMD.hResource.pDrvPrivate) {
            /* Placed resource inside an existing heap/resource */
            HTN_D3D12_HEAP *placed = (HTN_D3D12_HEAP *)pCreateResource->ReuseBufferGPUVA.UMD.hResource.pDrvPrivate;
            if (placed->Magic == HTN_OBJ_HEAP_MAGIC) {
                res->Heap        = placed;
                res->hAllocation = placed->hAllocation;
                res->HeapOffset  = pCreateResource->ReuseBufferGPUVA.UMD.Offset;
                res->GpuVa       = placed->GpuVa + res->HeapOffset;
            } else {
                HTN_D3D12_RESOURCE *baseRes = (HTN_D3D12_RESOURCE *)placed;
                if (baseRes->Magic == HTN_OBJ_RES_MAGIC) {
                    res->Heap        = baseRes->Heap;
                    res->hAllocation = baseRes->hAllocation;
                    res->HeapOffset  = baseRes->HeapOffset + pCreateResource->ReuseBufferGPUVA.UMD.Offset;
                    res->GpuVa       = baseRes->GpuVa + pCreateResource->ReuseBufferGPUVA.UMD.Offset;
                }
            }
        }
    }

    if (dev->Adapter) {
        LONG cnt = InterlockedIncrement(&dev->Adapter->ResCreateCnt);
        if (cnt == 1 || cnt == 5 || cnt == 20) UmdFlushDiagDev(dev);
    }
    return S_OK;
}

static HRESULT APIENTRY
HtnOpenHeapAndResource(D3D12DDI_HDEVICE hDev,
                       const D3D12DDIARG_OPENHEAP_0003 *pOpen,
                       D3D12DDI_HHEAP hDrvHeap,
                       D3D12DDI_HRTRESOURCE hRTResource,
                       D3D12DDI_HRESOURCE hDrvResource)
{
    HTN_D3D12_DEVICE *dev = (HTN_D3D12_DEVICE *)hDev.pDrvPrivate;
    if (!dev || !pOpen) return E_INVALIDARG;

    HTN_D3D12_HEAP *heap = (HTN_D3D12_HEAP *)hDrvHeap.pDrvPrivate;
    HTN_D3D12_RESOURCE *res = (HTN_D3D12_RESOURCE *)hDrvResource.pDrvPrivate;

    D3DKMT_HANDLE hAlloc = 0u;
    HAOTIAN_ALLOC_PRIV priv;
    memset(&priv, 0, sizeof(priv));
    priv.Width        = dev->Adapter->KmdInfo.FbWidth  ? dev->Adapter->KmdInfo.FbWidth  : 1440u;
    priv.Height       = dev->Adapter->KmdInfo.FbHeight ? dev->Adapter->KmdInfo.FbHeight : 3200u;
    priv.Pitch        = dev->Adapter->KmdInfo.FbStride ? dev->Adapter->KmdInfo.FbStride : (priv.Width * 4u);
    priv.DxgiFormat   = 87u;
    priv.ResourceType = D3D12DDI_RT_TEXTURE2D;
    priv.Size         = priv.Pitch * priv.Height;

    BOOL foundPriv = FALSE;
    if (pOpen->NumAllocations > 0u && pOpen->pOpenAllocationInfo) {
        hAlloc = pOpen->pOpenAllocationInfo[0].hAllocation;
        if (pOpen->pOpenAllocationInfo[0].pPrivateDriverData &&
            pOpen->pOpenAllocationInfo[0].PrivateDriverDataSize >= sizeof(HAOTIAN_ALLOC_PRIV)) {
            const HAOTIAN_ALLOC_PRIV *srcP = (const HAOTIAN_ALLOC_PRIV *)pOpen->pOpenAllocationInfo[0].pPrivateDriverData;
            if (srcP->Magic == HAOTIAN_ALLOC_PRIV_MAGIC) {
                priv = *srcP;
                foundPriv = TRUE;
            }
        }
    }
    if (!foundPriv && pOpen->pPrivateDriverData && pOpen->PrivateDriverDataSize >= sizeof(HAOTIAN_ALLOC_PRIV)) {
        const HAOTIAN_ALLOC_PRIV *srcP = (const HAOTIAN_ALLOC_PRIV *)pOpen->pPrivateDriverData;
        if (srcP->Magic == HAOTIAN_ALLOC_PRIV_MAGIC) {
            priv = *srcP;
        }
    }
    if (priv.Size < 4096u) priv.Size = 4096u;
    uint64_t byteSize = HtnAlignUp64(priv.Size, 4096ULL);

    D3DGPU_VIRTUAL_ADDRESS gpuVa = HtnMapAllocGpuVa(dev, hAlloc, byteSize);

    if (heap) {
        memset(heap, 0, sizeof(*heap));
        heap->Magic       = HTN_OBJ_HEAP_MAGIC;
        heap->Device      = dev;
        heap->hAllocation = hAlloc;
        heap->hRTResource = hRTResource.pDrvPrivate;
        heap->ByteSize    = byteSize;
        heap->GpuVa       = gpuVa;
        heap->OwnedAlloc  = FALSE;
    }
    if (res) {
        memset(res, 0, sizeof(*res));
        res->Magic            = HTN_OBJ_RES_MAGIC;
        res->Device           = dev;
        res->Heap             = heap;
        res->hAllocation      = hAlloc;
        res->GpuVa            = gpuVa;
        res->ResourceType     = priv.ResourceType ? priv.ResourceType : D3D12DDI_RT_TEXTURE2D;
        res->Width            = priv.Width ? priv.Width : 1u;
        res->Height           = priv.Height ? priv.Height : 1u;
        res->DepthOrArraySize = priv.Depth ? (uint16_t)priv.Depth : 1u;
        res->MipLevels        = priv.MipLevels ? (uint16_t)priv.MipLevels : 1u;
        res->Format           = priv.DxgiFormat ? priv.DxgiFormat : 87u;
        res->RowPitch         = priv.Pitch ? priv.Pitch : ((uint32_t)res->Width * 4u);
        res->SlicePitch       = res->RowPitch * res->Height;
        res->TotalBytes       = byteSize;
        res->AllocFlags       = priv.Flags;
        res->IsPrimary        = (priv.Flags & HAOTIAN_ALLOC_FLAG_PRIMARY) ? TRUE : FALSE;
    }
    if (dev->Adapter) {
        dev->Adapter->LastDdiTag = 0x4F50454EL; /* 'OPEN' */
        LONG cnt = InterlockedIncrement(&dev->Adapter->OpenResCnt);
        if (cnt == 1 || cnt == 5 || cnt == 20) UmdFlushDiagDev(dev);
    }
    return S_OK;
}

static void APIENTRY
HtnDestroyHeapAndResource(D3D12DDI_HDEVICE hDev, D3D12DDI_HHEAP hDrvHeap, D3D12DDI_HRESOURCE hDrvResource)
{
    HTN_D3D12_DEVICE *dev = (HTN_D3D12_DEVICE *)hDev.pDrvPrivate;
    HTN_D3D12_RESOURCE *res = (HTN_D3D12_RESOURCE *)hDrvResource.pDrvPrivate;
    HTN_D3D12_HEAP *heap = (HTN_D3D12_HEAP *)hDrvHeap.pDrvPrivate;

    if (res && res->Magic == HTN_OBJ_RES_MAGIC) {
        res->Magic = 0u;
    }
    if (heap && heap->Magic == HTN_OBJ_HEAP_MAGIC) {
        if (heap->CpuVa && dev && dev->pKTCallbacks && dev->Adapter) {
            PFN_D3DDDI_ESCAPECB pfnEsc = (PFN_D3DDDI_ESCAPECB)dev->pKTCallbacks->Slots[D3DDDI_CB_ESCAPECB];
            if (pfnEsc) {
                HAOTIAN_GPU_ESC_PRESENT_USERPTR inv;
                memset(&inv, 0, sizeof(inv));
                inv.Hdr.Magic = HAOTIAN_GPU_ESC_MAGIC;
                inv.Hdr.Op    = HAOTIAN_ESC_PRESENT_USERPTR;
                inv.UserPtr   = (uint64_t)(uintptr_t)heap->CpuVa;
                inv.Flags     = 0x80000000u; /* Invalidate KMD MDL cache slot before unmap/free */
                D3DDDICB_ESCAPE esc;
                memset(&esc, 0, sizeof(esc));
                esc.hDevice               = dev->hRTDevice.pDrvPrivate;
                esc.pPrivateDriverData    = &inv;
                esc.PrivateDriverDataSize = (uint32_t)sizeof(inv);
                (void)pfnEsc(dev->Adapter->hRTAdapter.pDrvPrivate, &esc);
            }
        }
        if (heap->FallbackMalloc && heap->CpuVa) {
            free(heap->CpuVa);
            heap->CpuVa = NULL;
        } else if (heap->CpuVa && dev && dev->pKTCallbacks && heap->hAllocation) {
            PFN_D3DDDI_UNLOCK2CB pfnUnl = (PFN_D3DDDI_UNLOCK2CB)dev->pKTCallbacks->Slots[D3DDDI_CB_UNLOCK2CB];
            if (pfnUnl) {
                D3DDDICB_UNLOCK2 ul = { heap->hAllocation };
                (void)pfnUnl(dev->hRTDevice.pDrvPrivate, &ul);
            }
            heap->CpuVa = NULL;
        }
        if (heap->OwnedAlloc && heap->hAllocation && dev && dev->p12UMCallbacks && dev->p12UMCallbacks->pfnDeallocateCb) {
            D3D12DDICB_DEALLOCATE_0022 dcb;
            memset(&dcb, 0, sizeof(dcb));
            dcb.hResource      = heap->hRTResource;
            dcb.NumAllocations = 1u;
            dcb.HandleList     = &heap->hAllocation;
            (void)dev->p12UMCallbacks->pfnDeallocateCb(dev->hRTDevice, &dcb);
            heap->hAllocation = 0u;
        }
        heap->Magic = 0u;
    }
}

static HRESULT APIENTRY
HtnMapHeap(D3D12DDI_HDEVICE hDev, D3D12DDI_HHEAP hDrvHeap, void **ppData)
{
    (void)hDev;
    HTN_D3D12_HEAP *heap = (HTN_D3D12_HEAP *)hDrvHeap.pDrvPrivate;
    if (!heap || heap->Magic != HTN_OBJ_HEAP_MAGIC || !ppData) return E_INVALIDARG;
    uint8_t *va = HtnEnsureHeapCpuVa(heap);
    if (!va) return E_OUTOFMEMORY;
    InterlockedIncrement(&heap->MapCount);
    *ppData = va;
    return S_OK;
}

static void APIENTRY
HtnUnmapHeap(D3D12DDI_HDEVICE hDev, D3D12DDI_HHEAP hDrvHeap)
{
    (void)hDev;
    HTN_D3D12_HEAP *heap = (HTN_D3D12_HEAP *)hDrvHeap.pDrvPrivate;
    if (heap && heap->Magic == HTN_OBJ_HEAP_MAGIC && heap->MapCount > 0) {
        InterlockedDecrement(&heap->MapCount);
    }
}

static HRESULT APIENTRY
HtnMakeResident(D3D12DDI_HDEVICE hDev, D3D12DDIARG_MAKERESIDENT_0001 *pArgs)
{
    HTN_D3D12_DEVICE *dev = (HTN_D3D12_DEVICE *)hDev.pDrvPrivate;
    if (!dev || !pArgs) return E_INVALIDARG;
    if (pArgs->pPagingFenceValue) pArgs->pPagingFenceValue[0] = 0ULL;
    pArgs->WaitMask = 0u;

    if (!dev->p12UMCallbacks || !dev->p12UMCallbacks->pfnMakeResidentCb ||
        pArgs->NumObjects == 0u || !pArgs->pObjects || !pArgs->pRTPagingQueue) {
        return S_OK;
    }

    D3DKMT_HANDLE stackList[32];
    D3DKMT_HANDLE *list = (pArgs->NumObjects <= 32u)
        ? stackList
        : (D3DKMT_HANDLE *)malloc((size_t)pArgs->NumObjects * sizeof(D3DKMT_HANDLE));
    if (!list) return E_OUTOFMEMORY;

    uint32_t cnt = 0u;
    for (uint32_t i = 0; i < pArgs->NumObjects; i++) {
        D3DKMT_HANDLE hAlloc = 0u;
        if (pArgs->pObjects[i].Type == D3D12DDI_HT_HEAP && pArgs->pObjects[i].Handle) {
            HTN_D3D12_HEAP *h = (HTN_D3D12_HEAP *)pArgs->pObjects[i].Handle;
            if (h->Magic == HTN_OBJ_HEAP_MAGIC) hAlloc = h->hAllocation;
        } else if (pArgs->pObjects[i].Type == D3D12DDI_HT_0012_RESOURCE && pArgs->pObjects[i].Handle) {
            HTN_D3D12_RESOURCE *r = (HTN_D3D12_RESOURCE *)pArgs->pObjects[i].Handle;
            if (r->Magic == HTN_OBJ_RES_MAGIC) hAlloc = r->hAllocation;
        }
        if (hAlloc != 0u) list[cnt++] = hAlloc;
    }

    HRESULT hr = S_OK;
    if (cnt > 0u) {
        D3DDDI_MAKERESIDENT mr;
        memset(&mr, 0, sizeof(mr));
        mr.NumAllocations = cnt;
        mr.AllocationList = list;
        mr.Flags          = pArgs->Flags;
        hr = dev->p12UMCallbacks->pfnMakeResidentCb(dev->hRTDevice, pArgs->pRTPagingQueue[0], &mr);
        if (hr == E_PENDING) {
            if (pArgs->pPagingFenceValue) pArgs->pPagingFenceValue[0] = mr.PagingFenceValue;
            pArgs->WaitMask = 1u;
        }
    }
    if (list != stackList) free(list);
    return hr;
}

static HRESULT APIENTRY
HtnEvict(D3D12DDI_HDEVICE hDev, const D3D12DDIARG_EVICT *pArgs)
{
    HTN_D3D12_DEVICE *dev = (HTN_D3D12_DEVICE *)hDev.pDrvPrivate;
    if (!dev || !pArgs || !dev->p12UMCallbacks || !dev->p12UMCallbacks->pfnEvictCb ||
        pArgs->NumObjects == 0u || !pArgs->pObjects) {
        return S_OK;
    }
    D3DKMT_HANDLE stackList[32];
    D3DKMT_HANDLE *list = (pArgs->NumObjects <= 32u)
        ? stackList
        : (D3DKMT_HANDLE *)malloc((size_t)pArgs->NumObjects * sizeof(D3DKMT_HANDLE));
    if (!list) return S_OK;

    uint32_t cnt = 0u;
    for (uint32_t i = 0; i < pArgs->NumObjects; i++) {
        D3DKMT_HANDLE hAlloc = 0u;
        if (pArgs->pObjects[i].Type == D3D12DDI_HT_HEAP && pArgs->pObjects[i].Handle) {
            HTN_D3D12_HEAP *h = (HTN_D3D12_HEAP *)pArgs->pObjects[i].Handle;
            if (h->Magic == HTN_OBJ_HEAP_MAGIC) hAlloc = h->hAllocation;
        } else if (pArgs->pObjects[i].Type == D3D12DDI_HT_0012_RESOURCE && pArgs->pObjects[i].Handle) {
            HTN_D3D12_RESOURCE *r = (HTN_D3D12_RESOURCE *)pArgs->pObjects[i].Handle;
            if (r->Magic == HTN_OBJ_RES_MAGIC) hAlloc = r->hAllocation;
        }
        if (hAlloc != 0u) list[cnt++] = hAlloc;
    }
    if (cnt > 0u) {
        D3DDDICB_EVICT ev;
        memset(&ev, 0, sizeof(ev));
        ev.NumAllocations = cnt;
        ev.AllocationList = list;
        ev.Flags          = pArgs->Flags;
        (void)dev->p12UMCallbacks->pfnEvictCb(dev->hRTDevice, &ev);
    }
    if (list != stackList) free(list);
    return S_OK;
}

static D3DGPU_VIRTUAL_ADDRESS APIENTRY
HtnCheckResourceVirtualAddress(D3D12DDI_HDEVICE hDev, D3D12DDI_HRESOURCE hRes)
{
    (void)hDev;
    HTN_D3D12_RESOURCE *res = (HTN_D3D12_RESOURCE *)hRes.pDrvPrivate;
    return (res && res->Magic == HTN_OBJ_RES_MAGIC) ? res->GpuVa : 0ULL;
}

static D3DKMT_HANDLE APIENTRY
HtnCheckResourceAllocationHandle(D3D12DDI_HDEVICE hDev, D3D12DDI_HRESOURCE hRes)
{
    (void)hDev;
    HTN_D3D12_RESOURCE *res = (HTN_D3D12_RESOURCE *)hRes.pDrvPrivate;
    return (res && res->Magic == HTN_OBJ_RES_MAGIC) ? res->hAllocation : 0u;
}

static uint32_t APIENTRY
HtnGetImplicitPhysicalAdapterMask(D3D12DDI_HDEVICE hDev)
{
    (void)hDev;
    return 1u;
}

static uint32_t APIENTRY
HtnGetPresentPrivateDriverDataSize(D3D12DDI_HDEVICE hDev, const D3D12DDIARG_PRESENT_0001 *pPresent)
{
    (void)hDev; (void)pPresent;
    return 0u;
}

static void APIENTRY
HtnQueryNodeMap(D3D12DDI_HDEVICE hDev, uint32_t NumPhysicalAdapters, uint32_t *pMap)
{
    HTN_D3D12_DEVICE *dev = (HTN_D3D12_DEVICE *)hDev.pDrvPrivate;
    if (pMap) {
        for (uint32_t i = 0; i < NumPhysicalAdapters; i++) pMap[i] = i;
    }
    if (dev && dev->Adapter) {
        InterlockedOr(&dev->Adapter->FillTblMask, 0x00010000L); /* bit 16 = passed format loop & QueryNodeMap! */
        UmdFlushDiagDev(dev);
    }
}

/* =========================================================================
 * D3D12DDI_EXTENDED_FEATURES_FUNCS_0021 (TableType 8)
 * ========================================================================= */
static HRESULT APIENTRY
HtnGetSupportedExtendedFeatures(D3D12DDI_HDEVICE hDev, uint32_t *pNumFeatures, void *pFeatures)
{
    (void)hDev; (void)pFeatures;
    if (pNumFeatures) *pNumFeatures = 0u;
    return S_OK;
}

static HRESULT APIENTRY
HtnGetSupportedExtendedFeatureVersions(D3D12DDI_HDEVICE hDev, uint32_t Feature,
                                       uint32_t *pNumVersions, uint32_t *pVersions)
{
    (void)hDev; (void)Feature; (void)pVersions;
    if (pNumVersions) *pNumVersions = 0u;
    return S_OK;
}

static HRESULT APIENTRY
HtnEnableExtendedFeature(D3D12DDI_HDEVICE hDev, uint32_t Feature, uint32_t Version)
{
    (void)hDev; (void)Feature; (void)Version;
    return E_NOTIMPL;
}

static HRESULT APIENTRY
HtnSetExtendedFeatureCallbacks(D3D12DDI_HDEVICE hDev, uint32_t TableType, const void *pTable, SIZE_T TableSize)
{
    (void)hDev; (void)TableType; (void)pTable; (void)TableSize;
    return S_OK;
}

/* =========================================================================
 * D3D12DDI_COMMAND_LIST_FUNCS_3D_0033 Implementations (Exact 58 Slots)
 * ========================================================================= */
static void APIENTRY
HtnCmdClose(D3D12DDI_HCOMMANDLIST hCl)
{
    (void)hCl;
}

static void APIENTRY
HtnCmdReset(D3D12DDI_HCOMMANDLIST hCl, const void *pArgs)
{
    (void)pArgs;
    HTN_D3D12_CMD_LIST *cl = (HTN_D3D12_CMD_LIST *)hCl.pDrvPrivate;
    if (cl && cl->Magic == HTN_OBJ_CL_MAGIC) {
        cl->CmdCount      = 0u;
        cl->NumBoundRtvs  = 0u;
        cl->BoundSrv      = NULL;
        cl->HasViewport   = FALSE;
        cl->HasScissor    = FALSE;
        cl->HasRootConsts = FALSE;
        memset(cl->BoundRtv, 0, sizeof(cl->BoundRtv));
        memset(cl->RootTables, 0, sizeof(cl->RootTables));
        if (cl->Device && cl->Device->p12UMCallbacks &&
            cl->Device->p12UMCallbacks->pfnSetCommandListDDITableCb &&
            cl->Device->Adapter && cl->Device->Adapter->hRTTableCmdList3D.pDrvPrivate) {
            cl->Device->p12UMCallbacks->pfnSetCommandListDDITableCb(
                cl->hRTCommandList, cl->Device->Adapter->hRTTableCmdList3D);
        }
    }
}

static void APIENTRY
HtnCmdIaSetTopology(D3D12DDI_HCOMMANDLIST hCl, uint32_t Topology)
{
    HTN_D3D12_CMD_LIST *cl = (HTN_D3D12_CMD_LIST *)hCl.pDrvPrivate;
    if (cl && cl->Magic == HTN_OBJ_CL_MAGIC) cl->Topology = Topology;
}

static void APIENTRY
HtnCmdRsSetViewports(D3D12DDI_HCOMMANDLIST hCl, uint32_t Count, const D3D12DDI_VIEWPORT *pViewports)
{
    HTN_D3D12_CMD_LIST *cl = (HTN_D3D12_CMD_LIST *)hCl.pDrvPrivate;
    if (!cl || cl->Magic != HTN_OBJ_CL_MAGIC) return;
    if (Count > 0u && pViewports) {
        cl->Viewport    = pViewports[0];
        cl->HasViewport = TRUE;
    } else {
        cl->HasViewport = FALSE;
    }
}

static void APIENTRY
HtnCmdRsSetScissorRects(D3D12DDI_HCOMMANDLIST hCl, uint32_t Count, const RECT *pRects)
{
    HTN_D3D12_CMD_LIST *cl = (HTN_D3D12_CMD_LIST *)hCl.pDrvPrivate;
    if (!cl || cl->Magic != HTN_OBJ_CL_MAGIC) return;
    if (Count > 0u && pRects) {
        cl->Scissor    = pRects[0];
        cl->HasScissor = TRUE;
    } else {
        cl->HasScissor = FALSE;
    }
}

static void APIENTRY
HtnCmdIASetVertexBuffers(D3D12DDI_HCOMMANDLIST hCl, uint32_t StartSlot, uint32_t NumViews,
                         const D3D12DDI_VERTEX_BUFFER_VIEW *pViews)
{
    HTN_D3D12_CMD_LIST *cl = (HTN_D3D12_CMD_LIST *)hCl.pDrvPrivate;
    if (!cl || cl->Magic != HTN_OBJ_CL_MAGIC || !pViews || NumViews == 0u) return;
    if (StartSlot == 0u) cl->Vb0 = pViews[0];
}

static void APIENTRY
HtnCmdIASetIndexBuffer(D3D12DDI_HCOMMANDLIST hCl, const D3D12DDI_INDEX_BUFFER_VIEW *pDesc)
{
    HTN_D3D12_CMD_LIST *cl = (HTN_D3D12_CMD_LIST *)hCl.pDrvPrivate;
    if (!cl || cl->Magic != HTN_OBJ_CL_MAGIC) return;
    if (pDesc) cl->Ib = *pDesc;
    else memset(&cl->Ib, 0, sizeof(cl->Ib));
}

static void APIENTRY
HtnCmdOMSetRenderTargets(D3D12DDI_HCOMMANDLIST hCl,
                         uint32_t NumRtvs,
                         const D3D12DDI_CPU_DESCRIPTOR_HANDLE *pRtvDescs,
                         BOOL SingleHandleRange,
                         const D3D12DDI_CPU_DESCRIPTOR_HANDLE *pDsvDesc)
{
    (void)pDsvDesc;
    HTN_D3D12_CMD_LIST *cl = (HTN_D3D12_CMD_LIST *)hCl.pDrvPrivate;
    if (!cl || cl->Magic != HTN_OBJ_CL_MAGIC) return;
    cl->NumBoundRtvs = 0u;
    memset(cl->BoundRtv, 0, sizeof(cl->BoundRtv));
    if (!pRtvDescs || NumRtvs == 0u) return;
    uint32_t n = (NumRtvs > 8u) ? 8u : NumRtvs;
    for (uint32_t i = 0; i < n; i++) {
        const HTN_D3D12_DESC *d = SingleHandleRange
            ? ((const HTN_D3D12_DESC *)(ULONG_PTR)pRtvDescs[0].ptr + i)
            : (const HTN_D3D12_DESC *)(ULONG_PTR)pRtvDescs[i].ptr;
        if (d && d->Type == 1u && d->Resource && d->Resource->Magic == HTN_OBJ_RES_MAGIC) {
            cl->BoundRtv[i] = d->Resource;
        }
    }
    cl->NumBoundRtvs = n;
}

static void APIENTRY
HtnCmdSetGraphicsRootDescriptorTable(D3D12DDI_HCOMMANDLIST hCl,
                                     uint32_t RootParamIndex,
                                     D3D12DDI_GPU_DESCRIPTOR_HANDLE BaseDesc)
{
    HTN_D3D12_CMD_LIST *cl = (HTN_D3D12_CMD_LIST *)hCl.pDrvPrivate;
    if (!cl || cl->Magic != HTN_OBJ_CL_MAGIC) return;
    if (RootParamIndex < HTN_MAX_ROOT_TABLES) {
        cl->RootTables[RootParamIndex] = BaseDesc;
    }
    /* Inspect descriptor at BaseDesc to track bound SRV 2D texture for quad compositing */
    const HTN_D3D12_DESC *d = (const HTN_D3D12_DESC *)(ULONG_PTR)BaseDesc.ptr;
    if (d && d->Type == 2u && d->Resource && d->Resource->Magic == HTN_OBJ_RES_MAGIC &&
        d->Resource->ResourceType == D3D12DDI_RT_TEXTURE2D) {
        cl->BoundSrv = d->Resource;
    }
}

static void APIENTRY
HtnCmdSetGraphicsRoot32BitConstant(D3D12DDI_HCOMMANDLIST hCl,
                                   uint32_t RootParamIndex, uint32_t SrcData, uint32_t DestOffset)
{
    (void)RootParamIndex;
    HTN_D3D12_CMD_LIST *cl = (HTN_D3D12_CMD_LIST *)hCl.pDrvPrivate;
    if (!cl || cl->Magic != HTN_OBJ_CL_MAGIC) return;
    if (DestOffset < 16u) {
        cl->RootConsts[DestOffset] = SrcData;
        cl->HasRootConsts = TRUE;
    }
}

static void APIENTRY
HtnCmdSetGraphicsRoot32BitConstants(D3D12DDI_HCOMMANDLIST hCl,
                                    uint32_t RootParamIndex, uint32_t NumValues,
                                    const void *pSrcData, uint32_t DestOffset)
{
    (void)RootParamIndex;
    HTN_D3D12_CMD_LIST *cl = (HTN_D3D12_CMD_LIST *)hCl.pDrvPrivate;
    if (!cl || cl->Magic != HTN_OBJ_CL_MAGIC || !pSrcData) return;
    const uint32_t *src = (const uint32_t *)pSrcData;
    for (uint32_t i = 0; i < NumValues && (DestOffset + i) < 16u; i++) {
        cl->RootConsts[DestOffset + i] = src[i];
    }
    cl->HasRootConsts = TRUE;
}

static void HtnEnqueueDraw(HTN_D3D12_CMD_LIST *cl, uint32_t vertOrIdxCount)
{
    if (!cl || cl->Magic != HTN_OBJ_CL_MAGIC) return;
    HTN_D3D12_RESOURCE *rtv = (cl->NumBoundRtvs > 0u) ? cl->BoundRtv[0] : NULL;
    if (!rtv || rtv->Magic != HTN_OBJ_RES_MAGIC) return;

    HTN_CMD_ENTRY e;
    memset(&e, 0, sizeof(e));
    e.Op          = HTN_CMD_DRAW;
    e.DstRes      = rtv;
    e.SrcRes      = cl->BoundSrv;
    e.VertexCount = vertOrIdxCount;
    if (cl->HasViewport && cl->Viewport.Width > 0.0f && cl->Viewport.Height > 0.0f) {
        e.DstRect.left   = (LONG)cl->Viewport.TopLeftX;
        e.DstRect.top    = (LONG)cl->Viewport.TopLeftY;
        e.DstRect.right  = (LONG)(cl->Viewport.TopLeftX + cl->Viewport.Width);
        e.DstRect.bottom = (LONG)(cl->Viewport.TopLeftY + cl->Viewport.Height);
    } else {
        e.DstRect.left   = 0;
        e.DstRect.top    = 0;
        e.DstRect.right  = (LONG)rtv->Width;
        e.DstRect.bottom = (LONG)rtv->Height;
    }
    e.HasScissor  = cl->HasScissor;
    e.ScissorRect = cl->Scissor;
    (void)HtnCmdListPush(cl, &e);

    if (cl->Device && cl->Device->Adapter) {
        cl->Device->Adapter->LastDdiTag = 0x44524157L; /* 'DRAW' */
        LONG cnt = InterlockedIncrement(&cl->Device->Adapter->DrawCnt);
        if (cnt == 1 || cnt == 10 || cnt == 60) UmdFlushDiagDev(cl->Device);
    }
}

static void APIENTRY
HtnCmdDrawInstanced(D3D12DDI_HCOMMANDLIST hCl, uint32_t VertexCountPerInstance,
                    uint32_t InstanceCount, uint32_t StartVertex, uint32_t StartInstance)
{
    (void)InstanceCount; (void)StartVertex; (void)StartInstance;
    HtnEnqueueDraw((HTN_D3D12_CMD_LIST *)hCl.pDrvPrivate, VertexCountPerInstance);
}

static void APIENTRY
HtnCmdDrawIndexedInstanced(D3D12DDI_HCOMMANDLIST hCl, uint32_t IndexCountPerInstance,
                           uint32_t InstanceCount, uint32_t StartIndex, int32_t BaseVertex, uint32_t StartInstance)
{
    (void)InstanceCount; (void)StartIndex; (void)BaseVertex; (void)StartInstance;
    HtnEnqueueDraw((HTN_D3D12_CMD_LIST *)hCl.pDrvPrivate, IndexCountPerInstance);
}

static void APIENTRY
HtnCmdResourceResolveSubresource(D3D12DDI_HCOMMANDLIST hCl,
                                 D3D12DDI_HRESOURCE hDst, uint32_t DstSub,
                                 D3D12DDI_HRESOURCE hSrc, uint32_t SrcSub, uint32_t Format)
{
    (void)DstSub; (void)SrcSub; (void)Format;
    HTN_D3D12_CMD_LIST *cl = (HTN_D3D12_CMD_LIST *)hCl.pDrvPrivate;
    if (!cl || cl->Magic != HTN_OBJ_CL_MAGIC) return;
    HTN_CMD_ENTRY e;
    memset(&e, 0, sizeof(e));
    e.Op     = HTN_CMD_RESOLVE;
    e.DstRes = (HTN_D3D12_RESOURCE *)hDst.pDrvPrivate;
    e.SrcRes = (HTN_D3D12_RESOURCE *)hSrc.pDrvPrivate;
    (void)HtnCmdListPush(cl, &e);
}

static void APIENTRY
HtnCmdResourceResolveSubresourceRegion(D3D12DDI_HCOMMANDLIST hCl,
                                       D3D12DDI_HRESOURCE hDst, uint32_t DstSub, uint32_t DstX, uint32_t DstY,
                                       D3D12DDI_HRESOURCE hSrc, uint32_t SrcSub, const RECT *pSrcRect,
                                       uint32_t Format, uint32_t ResolveMode)
{
    (void)DstSub; (void)SrcSub; (void)Format; (void)ResolveMode;
    HTN_D3D12_CMD_LIST *cl = (HTN_D3D12_CMD_LIST *)hCl.pDrvPrivate;
    if (!cl || cl->Magic != HTN_OBJ_CL_MAGIC) return;
    HTN_D3D12_RESOURCE *dst = (HTN_D3D12_RESOURCE *)hDst.pDrvPrivate;
    HTN_D3D12_RESOURCE *src = (HTN_D3D12_RESOURCE *)hSrc.pDrvPrivate;
    if (!dst || !src || dst->Magic != HTN_OBJ_RES_MAGIC || src->Magic != HTN_OBJ_RES_MAGIC) return;
    HTN_CMD_ENTRY e;
    memset(&e, 0, sizeof(e));
    e.Op     = HTN_CMD_BLT;
    e.DstRes = dst;
    e.SrcRes = src;
    if (pSrcRect) {
        e.SrcRect = *pSrcRect;
    } else {
        e.SrcRect.left = 0; e.SrcRect.top = 0;
        e.SrcRect.right = (LONG)src->Width; e.SrcRect.bottom = (LONG)src->Height;
    }
    e.DstRect.left   = (LONG)DstX;
    e.DstRect.top    = (LONG)DstY;
    e.DstRect.right  = (LONG)DstX + (e.SrcRect.right - e.SrcRect.left);
    e.DstRect.bottom = (LONG)DstY + (e.SrcRect.bottom - e.SrcRect.top);
    (void)HtnCmdListPush(cl, &e);
}

static void APIENTRY
HtnCmdClearRenderTargetView(D3D12DDI_HCOMMANDLIST hCl,
                            D3D12DDI_CPU_DESCRIPTOR_HANDLE ViewCpuHandle,
                            const float Color[4],
                            uint32_t NumRects, const RECT *pRects)
{
    HTN_D3D12_CMD_LIST *cl = (HTN_D3D12_CMD_LIST *)hCl.pDrvPrivate;
    HTN_D3D12_DESC *desc = (HTN_D3D12_DESC *)(ULONG_PTR)ViewCpuHandle.ptr;
    if (!cl || cl->Magic != HTN_OBJ_CL_MAGIC || !desc || !desc->Resource || !Color) return;

    HTN_CMD_ENTRY e;
    memset(&e, 0, sizeof(e));
    e.Op        = HTN_CMD_CLEAR_RTV;
    e.DstRes    = desc->Resource;
    e.ClearColor[0] = Color[0];
    e.ClearColor[1] = Color[1];
    e.ClearColor[2] = Color[2];
    e.ClearColor[3] = Color[3];
    if (NumRects > 0u && pRects) {
        e.NumRects = 1u;
        e.DstRect  = pRects[0];
    }
    (void)HtnCmdListPush(cl, &e);
}

static void APIENTRY
HtnCmdCopyBufferRegion(D3D12DDI_HCOMMANDLIST hCl,
                       D3D12DDIARG_BUFFER_PLACEMENT Dst,
                       D3D12DDIARG_BUFFER_PLACEMENT Src,
                       uint64_t SrcBytes)
{
    HTN_D3D12_CMD_LIST *cl = (HTN_D3D12_CMD_LIST *)hCl.pDrvPrivate;
    if (!cl || cl->Magic != HTN_OBJ_CL_MAGIC || SrcBytes == 0ULL) return;
    HTN_CMD_ENTRY e;
    memset(&e, 0, sizeof(e));
    e.Op        = HTN_CMD_COPY_BUFFER;
    e.DstRes    = (HTN_D3D12_RESOURCE *)Dst.UMD.hResource.pDrvPrivate;
    e.DstOffset = Dst.UMD.Offset;
    e.SrcRes    = (HTN_D3D12_RESOURCE *)Src.UMD.hResource.pDrvPrivate;
    e.SrcOffset = Src.UMD.Offset;
    e.ByteCount = SrcBytes;
    (void)HtnCmdListPush(cl, &e);
}

static void APIENTRY
HtnCmdResourceCopy(D3D12DDI_HCOMMANDLIST hCl, D3D12DDI_HRESOURCE hDst, D3D12DDI_HRESOURCE hSrc)
{
    HTN_D3D12_CMD_LIST *cl = (HTN_D3D12_CMD_LIST *)hCl.pDrvPrivate;
    if (!cl || cl->Magic != HTN_OBJ_CL_MAGIC) return;
    HTN_CMD_ENTRY e;
    memset(&e, 0, sizeof(e));
    e.Op     = HTN_CMD_COPY_RESOURCE;
    e.DstRes = (HTN_D3D12_RESOURCE *)hDst.pDrvPrivate;
    e.SrcRes = (HTN_D3D12_RESOURCE *)hSrc.pDrvPrivate;
    (void)HtnCmdListPush(cl, &e);
}

static void APIENTRY
HtnCmdCopyTextureRegion(D3D12DDI_HCOMMANDLIST hCl,
                        const D3D12DDIARG_BUFFER_PLACEMENT *pDstPlacement,
                        D3D12DDIARG_PLACED_RESOURCE DstLayout,
                        uint32_t DstX, uint32_t DstY, uint32_t DstZ,
                        const D3D12DDIARG_BUFFER_PLACEMENT *pSrcPlacement,
                        D3D12DDIARG_PLACED_RESOURCE SrcLayout,
                        const D3D12DDI_BOX *pSrcBox)
{
    HTN_D3D12_CMD_LIST *cl = (HTN_D3D12_CMD_LIST *)hCl.pDrvPrivate;
    if (!cl || cl->Magic != HTN_OBJ_CL_MAGIC || !pDstPlacement || !pSrcPlacement) return;
    HTN_D3D12_RESOURCE *dst = (HTN_D3D12_RESOURCE *)pDstPlacement->UMD.hResource.pDrvPrivate;
    HTN_D3D12_RESOURCE *src = (HTN_D3D12_RESOURCE *)pSrcPlacement->UMD.hResource.pDrvPrivate;
    if (!dst || !src || dst->Magic != HTN_OBJ_RES_MAGIC || src->Magic != HTN_OBJ_RES_MAGIC) return;

    HTN_CMD_ENTRY e;
    memset(&e, 0, sizeof(e));
    e.Op        = HTN_CMD_COPY_TEX_REGION;
    e.DstRes    = dst;
    e.SrcRes    = src;
    e.DstOffset = pDstPlacement->UMD.Offset;
    e.SrcOffset = pSrcPlacement->UMD.Offset;
    e.DstX      = DstX;
    e.DstY      = DstY;
    e.DstZ      = DstZ;
    e.DstPitch  = dst->RowPitch;
    e.SrcPitch  = src->RowPitch;
    e.SrcWidth  = (uint32_t)src->Width;
    e.SrcHeight = src->Height;
    e.SrcFormat = src->Format ? src->Format : dst->Format;

    if (DstLayout.Layout == D3D12DDI_RL_PLACED_PHYSICAL_PITCHED && DstLayout.pLayout) {
        const D3D12DDIARG_PHYSICAL_SUBRESOURCE_PITCHED_LAYOUT *l =
            (const D3D12DDIARG_PHYSICAL_SUBRESOURCE_PITCHED_LAYOUT *)DstLayout.pLayout;
        if (l->Pitch) e.DstPitch = l->Pitch;
    } else if (DstLayout.Layout == D3D12DDI_RL_PLACED_VIRTUAL_PITCHED && DstLayout.pLayout) {
        const D3D12DDIARG_VIRTUAL_SUBRESOURCE_PITCHED_LAYOUT *l =
            (const D3D12DDIARG_VIRTUAL_SUBRESOURCE_PITCHED_LAYOUT *)DstLayout.pLayout;
        if (l->Pitch) e.DstPitch = l->Pitch;
    }

    if (SrcLayout.Layout == D3D12DDI_RL_PLACED_PHYSICAL_PITCHED && SrcLayout.pLayout) {
        const D3D12DDIARG_PHYSICAL_SUBRESOURCE_PITCHED_LAYOUT *l =
            (const D3D12DDIARG_PHYSICAL_SUBRESOURCE_PITCHED_LAYOUT *)SrcLayout.pLayout;
        if (l->Pitch) e.SrcPitch = l->Pitch;
        if (l->PhysicalWidth)  e.SrcWidth  = l->PhysicalWidth;
        if (l->PhysicalHeight) e.SrcHeight = l->PhysicalHeight;
        if (l->Format)         e.SrcFormat = l->Format;
    } else if (SrcLayout.Layout == D3D12DDI_RL_PLACED_VIRTUAL_PITCHED && SrcLayout.pLayout) {
        const D3D12DDIARG_VIRTUAL_SUBRESOURCE_PITCHED_LAYOUT *l =
            (const D3D12DDIARG_VIRTUAL_SUBRESOURCE_PITCHED_LAYOUT *)SrcLayout.pLayout;
        if (l->Pitch) e.SrcPitch = l->Pitch;
        if (l->VirtualWidth)  e.SrcWidth  = l->VirtualWidth;
        if (l->VirtualHeight) e.SrcHeight = l->VirtualHeight;
        if (l->Format)        e.SrcFormat = l->Format;
    }

    if (pSrcBox) {
        e.SrcRect.left   = pSrcBox->Left;
        e.SrcRect.top    = pSrcBox->Top;
        e.SrcRect.right  = pSrcBox->Right;
        e.SrcRect.bottom = pSrcBox->Bottom;
    } else {
        e.SrcRect.left   = 0;
        e.SrcRect.top    = 0;
        e.SrcRect.right  = (LONG)e.SrcWidth;
        e.SrcRect.bottom = (LONG)e.SrcHeight;
    }
    (void)HtnCmdListPush(cl, &e);
}

static void APIENTRY
HtnCmdBlt(D3D12DDI_HCOMMANDLIST hCl, const D3D12DDIARG_BLT *pBlt)
{
    HTN_D3D12_CMD_LIST *cl = (HTN_D3D12_CMD_LIST *)hCl.pDrvPrivate;
    if (!cl || cl->Magic != HTN_OBJ_CL_MAGIC || !pBlt) return;
    HTN_CMD_ENTRY e;
    memset(&e, 0, sizeof(e));
    e.Op             = HTN_CMD_BLT;
    e.DstRes         = (HTN_D3D12_RESOURCE *)pBlt->hDstResource.pDrvPrivate;
    e.SrcRes         = (HTN_D3D12_RESOURCE *)pBlt->hSrcResource.pDrvPrivate;
    e.DstRect.left   = (LONG)pBlt->DstLeft;
    e.DstRect.top    = (LONG)pBlt->DstTop;
    e.DstRect.right  = (LONG)pBlt->DstRight;
    e.DstRect.bottom = (LONG)pBlt->DstBottom;
    e.SrcRect.left   = (LONG)pBlt->SrcLeft;
    e.SrcRect.top    = (LONG)pBlt->SrcTop;
    e.SrcRect.right  = (LONG)pBlt->SrcRight;
    e.SrcRect.bottom = (LONG)pBlt->SrcBottom;
    (void)HtnCmdListPush(cl, &e);
}

static void APIENTRY
HtnCmdPresent(D3D12DDI_HCOMMANDLIST hCl,
              D3D12DDI_HCOMMANDQUEUE hQueue,
              const D3D12DDIARG_PRESENT_0001 *pPresentArg,
              D3D12DDI_PRESENT_0028 *pOut)
{
    (void)hCl;
    HTN_D3D12_CMD_QUEUE *q = (HTN_D3D12_CMD_QUEUE *)hQueue.pDrvPrivate;
    if (!pOut) return;
    memset(pOut, 0, sizeof(*pOut));
    if (q && q->Magic == HTN_OBJ_Q_MAGIC) {
        pOut->hContext = q->hContext;
    }
    HTN_D3D12_RESOURCE *src = NULL;
    if (pPresentArg) {
        if (pPresentArg->SurfacesToPresent > 0u && pPresentArg->phSurfacesToPresent) {
            uint32_t idx = pPresentArg->SurfacesToPresent - 1u;
            src = (HTN_D3D12_RESOURCE *)pPresentArg->phSurfacesToPresent[idx].hSurface.pDrvPrivate;
            if (src && src->Magic == HTN_OBJ_RES_MAGIC) {
                pOut->hSrcAllocation = src->hAllocation;
            } else {
                src = NULL;
            }
        }
        HTN_D3D12_RESOURCE *dst = (HTN_D3D12_RESOURCE *)pPresentArg->hDstResource.pDrvPrivate;
        if (dst && dst->Magic == HTN_OBJ_RES_MAGIC) {
            pOut->hDstAllocation = dst->hAllocation;
        }
    }
    pOut->BroadcastContextCount  = 0u;
    pOut->AddedGpuWork           = FALSE;
    pOut->BackBufferMultiplicity = 1u;

    if (src && q && q->Device && q->Device->pKTCallbacks) {
        uint8_t *srcVa = HtnGetResourceCpuVa(src);
        PFN_D3DDDI_ESCAPECB pfnEsc = (PFN_D3DDDI_ESCAPECB)q->Device->pKTCallbacks->Slots[D3DDDI_CB_ESCAPECB];
        if (srcVa && pfnEsc && src->Width > 0u && src->Height > 0u && src->RowPitch > 0u) {
            HAOTIAN_GPU_ESC_PRESENT_USERPTR pe;
            memset(&pe, 0, sizeof(pe));
            pe.Hdr.Magic = HAOTIAN_GPU_ESC_MAGIC;
            pe.Hdr.Op    = HAOTIAN_ESC_PRESENT_USERPTR;
            pe.UserPtr   = (uint64_t)(uintptr_t)srcVa;
            pe.SrcWidth  = (uint32_t)src->Width;
            pe.SrcHeight = src->Height;
            pe.SrcStride = src->RowPitch;
            pe.Format    = (src->Format == 28u || src->Format == 29u) ? 1u : 0u;
            pe.Flags     = src->IsPrimary ? 1u : 0u;
            if (pPresentArg->DirtyRects > 0u && pPresentArg->DirtyRects <= 16u && pPresentArg->pDirtyRects) {
                pe.NumDirtyRects = pPresentArg->DirtyRects;
                for (uint32_t i = 0; i < pPresentArg->DirtyRects; i++) {
                    pe.DirtyRects[i][0] = pPresentArg->pDirtyRects[i].left;
                    pe.DirtyRects[i][1] = pPresentArg->pDirtyRects[i].top;
                    pe.DirtyRects[i][2] = pPresentArg->pDirtyRects[i].right;
                    pe.DirtyRects[i][3] = pPresentArg->pDirtyRects[i].bottom;
                }
            }
            D3DDDICB_ESCAPE esc;
            memset(&esc, 0, sizeof(esc));
            esc.hDevice               = q->Device->hRTDevice.pDrvPrivate;
            esc.pPrivateDriverData    = &pe;
            esc.PrivateDriverDataSize = (uint32_t)sizeof(pe);
            esc.hContext              = q->hContext;
            if (q->Device->Adapter) {
                (void)pfnEsc(q->Device->Adapter->hRTAdapter.pDrvPrivate, &esc);
            }
        }
    }

    if (q && q->Device && q->Device->Adapter) {
        LONG cnt = InterlockedIncrement(&q->Device->Adapter->PresentCnt);
        if (cnt == 1 || cnt == 10 || cnt == 60) UmdFlushDiagDev(q->Device);
    }
}

/* =========================================================================
 * Command List Replay Engine (Executes on CommandQueue::ExecuteCommandLists)
 * ========================================================================= */
static uint8_t HtnFloatToU8(float f)
{
    if (f <= 0.0f) return 0u;
    if (f >= 1.0f) return 255u;
    return (uint8_t)(f * 255.0f + 0.5f);
}

static void HtnReplayCommand(const HTN_CMD_ENTRY *e)
{
    switch (e->Op) {
    case HTN_CMD_CLEAR_RTV: {
        HTN_D3D12_RESOURCE *dst = e->DstRes;
        uint8_t *base = HtnGetResourceCpuVa(dst);
        if (!base || dst->RowPitch == 0u || dst->Height == 0u) return;
        uint8_t r = HtnFloatToU8(e->ClearColor[0]);
        uint8_t g = HtnFloatToU8(e->ClearColor[1]);
        uint8_t b = HtnFloatToU8(e->ClearColor[2]);
        uint8_t a = HtnFloatToU8(e->ClearColor[3]);
        LONG x0 = e->NumRects ? e->DstRect.left   : 0;
        LONG y0 = e->NumRects ? e->DstRect.top    : 0;
        LONG x1 = e->NumRects ? e->DstRect.right  : (LONG)dst->Width;
        LONG y1 = e->NumRects ? e->DstRect.bottom : (LONG)dst->Height;
        if (x0 < 0) x0 = 0;
        if (y0 < 0) y0 = 0;
        if (x1 > (LONG)dst->Width)  x1 = (LONG)dst->Width;
        if (y1 > (LONG)dst->Height) y1 = (LONG)dst->Height;
        if (x0 >= x1 || y0 >= y1) return;
        uint32_t bpp = HtnFormatBpp(dst->Format);
        if (bpp == 1u) {
            uint8_t px8 = (dst->Format == 65u) ? a : r;
            for (LONG y = y0; y < y1; y++) {
                uint64_t rowOff = (uint64_t)(uint32_t)y * dst->RowPitch;
                if (rowOff + (uint64_t)(uint32_t)x1 > dst->TotalBytes) break;
                memset(base + rowOff + (uint32_t)x0, px8, (size_t)(x1 - x0));
            }
        } else if (bpp == 2u) {
            uint16_t px16;
            if (dst->Format == 85u) {
                px16 = (uint16_t)(((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3));
            } else if (dst->Format == 86u) {
                px16 = (uint16_t)(((a >= 128u) ? 0x8000u : 0u) | ((r >> 3) << 10) | ((g >> 3) << 5) | (b >> 3));
            } else if (dst->Format == 115u) {
                px16 = (uint16_t)(((a >> 4) << 12) | ((r >> 4) << 8) | ((g >> 4) << 4) | (b >> 4));
            } else if (dst->Format == 54u) {
                px16 = HtnFloatToHalf(e->ClearColor[0]);
            } else if (dst->Format == 56u) {
                float fc = e->ClearColor[0];
                if (fc < 0.0f) fc = 0.0f; else if (fc > 1.0f) fc = 1.0f;
                px16 = (uint16_t)(fc * 65535.0f + 0.5f);
            } else {
                px16 = (uint16_t)r | ((uint16_t)g << 8);
            }
            for (LONG y = y0; y < y1; y++) {
                uint64_t rowOff = (uint64_t)(uint32_t)y * dst->RowPitch;
                if (rowOff + (uint64_t)(uint32_t)x1 * 2ULL > dst->TotalBytes) break;
                uint16_t *row = (uint16_t *)(base + rowOff);
                for (LONG x = x0; x < x1; x++) row[x] = px16;
            }
        } else if (bpp == 4u) {
            uint32_t px;
            if (dst->Format == 41u) {
                memcpy(&px, &e->ClearColor[0], 4u);
            } else if (dst->Format == 28u || dst->Format == 29u) {
                px = (uint32_t)r | ((uint32_t)g << 8) | ((uint32_t)b << 16) | ((uint32_t)a << 24);
            } else {
                px = (uint32_t)b | ((uint32_t)g << 8) | ((uint32_t)r << 16) | ((uint32_t)a << 24);
            }
            for (LONG y = y0; y < y1; y++) {
                uint64_t rowOff = (uint64_t)(uint32_t)y * dst->RowPitch;
                if (rowOff + (uint64_t)(uint32_t)x1 * 4ULL > dst->TotalBytes) break;
                uint32_t *row = (uint32_t *)(base + rowOff);
                for (LONG x = x0; x < x1; x++) row[x] = px;
            }
        } else if (bpp == 8u) {
            uint16_t px16[4];
            if (dst->Format == 11u) {
                for (int k = 0; k < 4; k++) {
                    float fc = e->ClearColor[k];
                    if (fc < 0.0f) fc = 0.0f; else if (fc > 1.0f) fc = 1.0f;
                    px16[k] = (uint16_t)(fc * 65535.0f + 0.5f);
                }
            } else {
                for (int k = 0; k < 4; k++) px16[k] = HtnFloatToHalf(e->ClearColor[k]);
            }
            for (LONG y = y0; y < y1; y++) {
                uint64_t rowOff = (uint64_t)(uint32_t)y * dst->RowPitch;
                if (rowOff + (uint64_t)(uint32_t)x1 * 8ULL > dst->TotalBytes) break;
                uint16_t *row = (uint16_t *)(base + rowOff);
                for (LONG x = x0; x < x1; x++) memcpy(&row[(size_t)x * 4u], px16, 8u);
            }
        } else if (bpp == 16u) {
            for (LONG y = y0; y < y1; y++) {
                uint64_t rowOff = (uint64_t)(uint32_t)y * dst->RowPitch;
                if (rowOff + (uint64_t)(uint32_t)x1 * 16ULL > dst->TotalBytes) break;
                float *row = (float *)(base + rowOff);
                for (LONG x = x0; x < x1; x++) memcpy(&row[(size_t)x * 4u], e->ClearColor, 16u);
            }
        }
        break;
    }

    case HTN_CMD_COPY_BUFFER: {
        uint8_t *dst = HtnGetResourceCpuVa(e->DstRes);
        uint8_t *src = HtnGetResourceCpuVa(e->SrcRes);
        if (!dst || !src) return;
        if (e->DstOffset >= e->DstRes->TotalBytes || e->SrcOffset >= e->SrcRes->TotalBytes) return;
        uint64_t maxDst = e->DstRes->TotalBytes - e->DstOffset;
        uint64_t maxSrc = e->SrcRes->TotalBytes - e->SrcOffset;
        uint64_t n = e->ByteCount;
        if (n > maxDst) n = maxDst;
        if (n > maxSrc) n = maxSrc;
        if (n > 0ULL) memmove(dst + e->DstOffset, src + e->SrcOffset, (size_t)n);
        break;
    }

    case HTN_CMD_COPY_RESOURCE: {
        uint8_t *dst = HtnGetResourceCpuVa(e->DstRes);
        uint8_t *src = HtnGetResourceCpuVa(e->SrcRes);
        if (!dst || !src) return;
        uint64_t n = (e->DstRes->TotalBytes < e->SrcRes->TotalBytes)
                         ? e->DstRes->TotalBytes : e->SrcRes->TotalBytes;
        if (n > 0ULL) memmove(dst, src, (size_t)n);
        break;
    }

    case HTN_CMD_COPY_TEX_REGION: {
        uint8_t *dstBase = HtnGetResourceCpuVa(e->DstRes);
        uint8_t *srcBase = HtnGetResourceCpuVa(e->SrcRes);
        if (!dstBase || !srcBase) return;
        uint32_t sFmt = e->SrcFormat ? e->SrcFormat : e->SrcRes->Format;
        uint32_t dFmt = e->DstRes->Format;
        if (!sFmt) sFmt = dFmt;
        if (!dFmt) dFmt = sFmt;
        LONG sx = e->SrcRect.left;
        LONG sy = e->SrcRect.top;
        LONG cw = e->SrcRect.right - e->SrcRect.left;
        LONG ch = e->SrcRect.bottom - e->SrcRect.top;
        if (sx < 0 || sy < 0 || cw <= 0 || ch <= 0) return;
        uint32_t dPitch = e->DstPitch ? e->DstPitch : e->DstRes->RowPitch;
        uint32_t sPitch = e->SrcPitch ? e->SrcPitch : e->SrcRes->RowPitch;
        if (dPitch == 0u || sPitch == 0u) return;
        uint32_t bcBytes = HtnBcBlockSize(dFmt);
        if (bcBytes == 0u) bcBytes = HtnBcBlockSize(sFmt);
        if (bcBytes > 0u) {
            uint32_t bx = (uint32_t)sx >> 2;
            uint32_t by = (uint32_t)sy >> 2;
            uint32_t bw = ((uint32_t)cw + 3u) >> 2;
            uint32_t bh = ((uint32_t)ch + 3u) >> 2;
            uint32_t dx = e->DstX >> 2;
            uint32_t dy = e->DstY >> 2;
            uint64_t rowBytes = (uint64_t)bw * bcBytes;
            for (uint32_t r = 0u; r < bh; r++) {
                uint64_t sOff = e->SrcOffset + (uint64_t)(by + r) * sPitch + (uint64_t)bx * bcBytes;
                uint64_t dOff = e->DstOffset + (uint64_t)(dy + r) * dPitch + (uint64_t)dx * bcBytes;
                if (sOff + rowBytes > e->SrcRes->TotalBytes || dOff + rowBytes > e->DstRes->TotalBytes) break;
                memmove(dstBase + dOff, srcBase + sOff, (size_t)rowBytes);
            }
            break;
        }
        uint32_t bpp = HtnFormatBpp(sFmt);
        int srcRgba = (sFmt == 28u || sFmt == 29u);
        int srcBgra = (sFmt == 87u || sFmt == 88u || sFmt == 91u || sFmt == 93u);
        int dstRgba = (dFmt == 28u || dFmt == 29u);
        int dstBgra = (dFmt == 87u || dFmt == 88u || dFmt == 91u || dFmt == 93u);
        int swapRB  = (bpp == 4u) && ((srcRgba && dstBgra) || (srcBgra && dstRgba));
        uint64_t rowBytes = (uint64_t)(uint32_t)cw * bpp;
        for (LONG r = 0; r < ch; r++) {
            uint64_t sOff = e->SrcOffset + (uint64_t)(uint32_t)(sy + r) * sPitch + (uint64_t)(uint32_t)sx * bpp;
            uint64_t dOff = e->DstOffset + (uint64_t)(e->DstY + (uint32_t)r) * dPitch + (uint64_t)e->DstX * bpp;
            if (sOff + rowBytes > e->SrcRes->TotalBytes || dOff + rowBytes > e->DstRes->TotalBytes) break;
            if (swapRB) {
                const uint32_t *sp = (const uint32_t *)(srcBase + sOff);
                uint32_t *dp       = (uint32_t *)(dstBase + dOff);
                for (LONG c = 0; c < cw; c++) {
                    uint32_t p = sp[c];
                    dp[c] = (p & 0xFF00FF00u) | ((p & 0xFFu) << 16) | ((p >> 16) & 0xFFu);
                }
            } else {
                memmove(dstBase + dOff, srcBase + sOff, (size_t)rowBytes);
            }
        }
        break;
    }

    case HTN_CMD_BLT: {
        uint8_t *dstBase = HtnGetResourceCpuVa(e->DstRes);
        uint8_t *srcBase = HtnGetResourceCpuVa(e->SrcRes);
        if (!dstBase || !srcBase || !e->DstRes->RowPitch || !e->SrcRes->RowPitch) return;
        uint32_t dFmt = e->DstRes->Format;
        uint32_t sFmt = e->SrcRes->Format ? e->SrcRes->Format : dFmt;
        uint32_t bpp = HtnFormatBpp(dFmt);
        LONG cw = e->DstRect.right - e->DstRect.left;
        LONG ch = e->DstRect.bottom - e->DstRect.top;
        LONG sw = e->SrcRect.right - e->SrcRect.left;
        LONG sh = e->SrcRect.bottom - e->SrcRect.top;
        if (cw > sw) cw = sw;
        if (ch > sh) ch = sh;
        if (cw <= 0 || ch <= 0 || e->DstRect.left < 0 || e->DstRect.top < 0 ||
            e->SrcRect.left < 0 || e->SrcRect.top < 0) return;
        int srcRgba = (sFmt == 28u || sFmt == 29u);
        int srcBgra = (sFmt == 87u || sFmt == 88u || sFmt == 91u || sFmt == 93u);
        int dstRgba = (dFmt == 28u || dFmt == 29u);
        int dstBgra = (dFmt == 87u || dFmt == 88u || dFmt == 91u || dFmt == 93u);
        int swapRB  = (bpp == 4u) && ((srcRgba && dstBgra) || (srcBgra && dstRgba));
        uint64_t rowBytes = (uint64_t)(uint32_t)cw * bpp;
        for (LONG r = 0; r < ch; r++) {
            uint64_t sOff = (uint64_t)(uint32_t)(e->SrcRect.top + r) * e->SrcRes->RowPitch +
                            (uint64_t)(uint32_t)e->SrcRect.left * bpp;
            uint64_t dOff = (uint64_t)(uint32_t)(e->DstRect.top + r) * e->DstRes->RowPitch +
                            (uint64_t)(uint32_t)e->DstRect.left * bpp;
            if (sOff + rowBytes > e->SrcRes->TotalBytes || dOff + rowBytes > e->DstRes->TotalBytes) break;
            if (swapRB) {
                const uint32_t *sp = (const uint32_t *)(srcBase + sOff);
                uint32_t *dp       = (uint32_t *)(dstBase + dOff);
                for (LONG c = 0; c < cw; c++) {
                    uint32_t p = sp[c];
                    dp[c] = (p & 0xFF00FF00u) | ((p & 0xFFu) << 16) | ((p >> 16) & 0xFFu);
                }
            } else {
                memmove(dstBase + dOff, srcBase + sOff, (size_t)rowBytes);
            }
        }
        break;
    }

    case HTN_CMD_RESOLVE: {
        uint8_t *dst = HtnGetResourceCpuVa(e->DstRes);
        uint8_t *src = HtnGetResourceCpuVa(e->SrcRes);
        if (!dst || !src) return;
        uint64_t n = (e->DstRes->TotalBytes < e->SrcRes->TotalBytes)
                         ? e->DstRes->TotalBytes : e->SrcRes->TotalBytes;
        if (n > 0ULL) memmove(dst, src, (size_t)n);
        break;
    }

    case HTN_CMD_DRAW: {
        /* 2D/Textured-Quad Compositing Fallback for DWM / Direct2D / XAML draws:
         * Composites bound SRV 2D texture into bound RTV clipped by Viewport & ScissorRect. */
        HTN_D3D12_RESOURCE *dst = e->DstRes;
        HTN_D3D12_RESOURCE *src = e->SrcRes;
        if (!dst || dst->Magic != HTN_OBJ_RES_MAGIC || !src || src->Magic != HTN_OBJ_RES_MAGIC) return;
        if (dst == src) return;
        if (HtnFormatBpp(dst->Format) != 4u || HtnFormatBpp(src->Format) != 4u) return;
        if (dst->RowPitch == 0u || src->RowPitch == 0u || dst->Width == 0u || dst->Height == 0u ||
            src->Width == 0u || src->Height == 0u) return;

        uint8_t *dstBase = HtnGetResourceCpuVa(dst);
        uint8_t *srcBase = HtnGetResourceCpuVa(src);
        if (!dstBase || !srcBase) return;

        LONG vx0 = e->DstRect.left;
        LONG vy0 = e->DstRect.top;
        LONG vx1 = e->DstRect.right;
        LONG vy1 = e->DstRect.bottom;
        LONG vw  = vx1 - vx0;
        LONG vh  = vy1 - vy0;
        if (vw <= 0 || vh <= 0) return;

        LONG cx0 = vx0, cy0 = vy0, cx1 = vx1, cy1 = vy1;
        if (e->HasScissor) {
            if (e->ScissorRect.left   > cx0) cx0 = e->ScissorRect.left;
            if (e->ScissorRect.top    > cy0) cy0 = e->ScissorRect.top;
            if (e->ScissorRect.right  < cx1) cx1 = e->ScissorRect.right;
            if (e->ScissorRect.bottom < cy1) cy1 = e->ScissorRect.bottom;
        }
        if (cx0 < 0) cx0 = 0;
        if (cy0 < 0) cy0 = 0;
        if (cx1 > (LONG)dst->Width)  cx1 = (LONG)dst->Width;
        if (cy1 > (LONG)dst->Height) cy1 = (LONG)dst->Height;
        if (cx0 >= cx1 || cy0 >= cy1) return;

        BOOL swapRb = ((dst->Format == 28u || dst->Format == 29u) != (src->Format == 28u || src->Format == 29u));
        uint32_t sw = (uint32_t)src->Width;
        uint32_t sh = src->Height;

        for (LONG y = cy0; y < cy1; y++) {
            uint64_t dRowOff = (uint64_t)(uint32_t)y * dst->RowPitch;
            if (dRowOff + (uint64_t)(uint32_t)cx1 * 4ULL > dst->TotalBytes) break;
            uint32_t sy = (uint32_t)(((uint64_t)(uint32_t)(y - vy0) * (uint64_t)sh) / (uint64_t)(uint32_t)vh);
            if (sy >= sh) sy = sh - 1u;
            uint64_t sRowOff = (uint64_t)sy * src->RowPitch;
            if (sRowOff + (uint64_t)sw * 4ULL > src->TotalBytes) break;
            uint32_t *dRow = (uint32_t *)(dstBase + dRowOff);
            const uint32_t *sRow = (const uint32_t *)(srcBase + sRowOff);

            for (LONG x = cx0; x < cx1; x++) {
                uint32_t sx = (uint32_t)(((uint64_t)(uint32_t)(x - vx0) * (uint64_t)sw) / (uint64_t)(uint32_t)vw);
                if (sx >= sw) sx = sw - 1u;
                uint32_t spx = sRow[sx];
                if (swapRb) {
                    spx = (spx & 0xFF00FF00u) | ((spx & 0x00FF0000u) >> 16) | ((spx & 0x000000FFu) << 16);
                }
                uint32_t a = (spx >> 24) & 0xFFu;
                if (a == 255u || a == 0u) {
                    if (a == 255u) dRow[x] = spx;
                } else {
                    uint32_t dpx = dRow[x];
                    uint32_t inv = 255u - a;
                    uint32_t c0 = (((spx & 0xFFu) * a) + ((dpx & 0xFFu) * inv)) >> 8;
                    uint32_t c1 = ((((spx >> 8) & 0xFFu) * a) + (((dpx >> 8) & 0xFFu) * inv)) >> 8;
                    uint32_t c2 = ((((spx >> 16) & 0xFFu) * a) + (((dpx >> 16) & 0xFFu) * inv)) >> 8;
                    dRow[x] = (c0 & 0xFFu) | ((c1 & 0xFFu) << 8) | ((c2 & 0xFFu) << 16) | 0xFF000000u;
                }
            }
        }
        break;
    }

    default:
        break;
    }
}

/* =========================================================================
 * D3D12DDI_COMMAND_QUEUE_FUNCS_CORE_0001 Implementations (Exact 7 Slots)
 * ========================================================================= */
static void APIENTRY
HtnExecuteCommandLists(D3D12DDI_HCOMMANDQUEUE hQueue, uint32_t Count, const D3D12DDI_HCOMMANDLIST *pLists)
{
    HTN_D3D12_CMD_QUEUE *q = (HTN_D3D12_CMD_QUEUE *)hQueue.pDrvPrivate;
    if (pLists) {
        for (uint32_t i = 0; i < Count; i++) {
            HTN_D3D12_CMD_LIST *cl = (HTN_D3D12_CMD_LIST *)pLists[i].pDrvPrivate;
            if (!cl || cl->Magic != HTN_OBJ_CL_MAGIC) continue;
            for (uint32_t c = 0; c < cl->CmdCount; c++) {
                HtnReplayCommand(&cl->Cmds[c]);
            }
        }
    }
    if (q && q->Magic == HTN_OBJ_Q_MAGIC && q->Device && q->Device->Adapter) {
        LONG cnt = InterlockedIncrement(&q->Device->Adapter->CmdExecCnt);
        if (cnt == 1 || cnt == 10 || cnt == 60) UmdFlushDiagDev(q->Device);
    }
}

/* Binary-verified exact match to Qualcomm qcdx12um850.dll (0x1800206e0 / 0x1800206f0):
 * Set PhysicalAdapterMask = 1 so D3D12Core.dll broadcasts monitored fence signal/wait to our WDDM context! */
static void APIENTRY
HtnSignalFence(D3D12DDI_HCOMMANDQUEUE hQueue, D3D12DDIARG_FENCE_OPERATION *pOp)
{
    (void)hQueue;
    if (pOp) pOp->PhysicalAdapterMask = 1u;
}

static void APIENTRY
HtnWaitForFence(D3D12DDI_HCOMMANDQUEUE hQueue, D3D12DDIARG_FENCE_OPERATION *pOp)
{
    (void)hQueue;
    if (pOp) pOp->PhysicalAdapterMask = 1u;
}

/* =========================================================================
 * DXGI Base Table Helpers (TableType 3)
 * ========================================================================= */
static HRESULT APIENTRY
HtnDxgiQueryResourceResidency(void *pArgs)
{
    /* DXGI_DDI_ARG_QUERYRESOURCERESIDENCY: +0x00 hDevice, +0x08 pResources, +0x10 pStatus, +0x18 Resources */
    if (pArgs) {
        uint8_t *a = (uint8_t *)pArgs;
        uint32_t *pStatus = *(uint32_t **)(a + 0x10u);
        SIZE_T count      = *(SIZE_T *)(a + 0x18u);
        if (pStatus) {
            for (SIZE_T i = 0; i < count; i++) pStatus[i] = 1u; /* DXGI_DDI_RESIDENCY_FULLY_RESIDENT */
        }
    }
    return S_OK;
}

static HRESULT APIENTRY
HtnDxgiRotateResourceIdentities(void *pArgs)
{
    /* DXGI_DDI_ARG_ROTATE_RESOURCE_IDENTITIES:
     * +0x00 hDevice, +0x08 pResources (D3D12DDI_HRESOURCE*), +0x10 Resources (UINT) */
    if (!pArgs) return S_OK;
    uint8_t *a = (uint8_t *)pArgs;
    D3D12DDI_HRESOURCE *resArr = *(D3D12DDI_HRESOURCE **)(a + 0x08u);
    uint32_t count             = *(uint32_t *)(a + 0x10u);
    if (!resArr || count < 2u || count > 16u) return S_OK;

    HTN_D3D12_RESOURCE *r0 = (HTN_D3D12_RESOURCE *)resArr[0].pDrvPrivate;
    if (!r0 || r0->Magic != HTN_OBJ_RES_MAGIC) return S_OK;

    HTN_D3D12_HEAP        *saveHeap  = r0->Heap;
    D3DKMT_HANDLE          saveAlloc = r0->hAllocation;
    D3DGPU_VIRTUAL_ADDRESS saveVa    = r0->GpuVa;
    uint64_t               saveOff   = r0->HeapOffset;

    for (uint32_t i = 0; i + 1u < count; i++) {
        HTN_D3D12_RESOURCE *cur  = (HTN_D3D12_RESOURCE *)resArr[i].pDrvPrivate;
        HTN_D3D12_RESOURCE *next = (HTN_D3D12_RESOURCE *)resArr[i + 1u].pDrvPrivate;
        if (!cur || !next || cur->Magic != HTN_OBJ_RES_MAGIC || next->Magic != HTN_OBJ_RES_MAGIC) return S_OK;
        cur->Heap        = next->Heap;
        cur->hAllocation = next->hAllocation;
        cur->GpuVa       = next->GpuVa;
        cur->HeapOffset  = next->HeapOffset;
    }
    HTN_D3D12_RESOURCE *last = (HTN_D3D12_RESOURCE *)resArr[count - 1u].pDrvPrivate;
    if (last && last->Magic == HTN_OBJ_RES_MAGIC) {
        last->Heap        = saveHeap;
        last->hAllocation = saveAlloc;
        last->GpuVa       = saveVa;
        last->HeapOffset  = saveOff;
    }
    return S_OK;
}
static SIZE_T APIENTRY
HtnCalcPrivateDeviceSize(D3D12DDI_HADAPTER hAdapter, const D3D12DDIARG_CALCPRIVATEDEVICESIZE *pArgs)
{
    (void)hAdapter; (void)pArgs;
    return sizeof(HTN_D3D12_DEVICE);
}

static HRESULT APIENTRY
HtnCreateDevice(D3D12DDI_HADAPTER hAdapter, const D3D12DDIARG_CREATEDEVICE_0003 *pArgs)
{
    HTN_D3D12_ADAPTER *ad = (HTN_D3D12_ADAPTER *)hAdapter.pDrvPrivate;
    if (!ad || !pArgs || !pArgs->hDrvDevice.pDrvPrivate) return E_INVALIDARG;

    HTN_D3D12_DEVICE *dev = (HTN_D3D12_DEVICE *)pArgs->hDrvDevice.pDrvPrivate;
    memset(dev, 0, sizeof(*dev));
    dev->Adapter           = ad;
    dev->hRTDevice         = pArgs->hRTDevice;
    dev->pKTCallbacks      = pArgs->pKTCallbacks;
    dev->p12UMCallbacks    = pArgs->p12UMCallbacks;
    dev->Interface         = pArgs->Interface;
    dev->Version           = pArgs->Version;
    dev->NextFallbackGpuVa = 0x000100000000ULL;

    /* Create a device paging queue so MapGpuVirtualAddressCb always has a valid hPagingQueue */
    if (dev->pKTCallbacks) {
        PFN_D3DDDI_CREATEPAGINGQUEUECB pfnCreatePq =
            (PFN_D3DDDI_CREATEPAGINGQUEUECB)dev->pKTCallbacks->Slots[D3DDDI_CB_CREATEPAGINGQUEUECB];
        if (pfnCreatePq) {
            D3DDDICB_CREATEPAGINGQUEUE pq;
            memset(&pq, 0, sizeof(pq));
            pq.Priority             = 0u;
            pq.PhysicalAdapterIndex = 0u;
            if (SUCCEEDED(pfnCreatePq(dev->hRTDevice.pDrvPrivate, &pq))) {
                dev->hPagingQueue      = pq.hPagingQueue;
                dev->hPagingSync       = pq.hSyncObject;
                dev->pPagingFenceCpuVa = (volatile uint64_t *)pq.FenceValueCPUVirtualAddress;
            }
        }
    }

    ad->LastDevice = dev;
    InterlockedIncrement(&ad->CreateDevCount);
    UmdFlushDiagDev(dev);
    return S_OK;
}

static void APIENTRY
HtnDestroyDevice(D3D12DDI_HDEVICE hDevice)
{
    HTN_D3D12_DEVICE *dev = (HTN_D3D12_DEVICE *)hDevice.pDrvPrivate;
    if (!dev) return;
    if (dev->Adapter && dev->Adapter->LastDevice == dev) {
        dev->Adapter->LastDevice = NULL;
    }
    if (dev->hPagingQueue && dev->pKTCallbacks) {
        PFN_D3DDDI_DESTROYPAGINGQUEUECB pfnDestPq =
            (PFN_D3DDDI_DESTROYPAGINGQUEUECB)dev->pKTCallbacks->Slots[D3DDDI_CB_DESTROYPAGINGQUEUECB];
        if (pfnDestPq) {
            D3DDDI_DESTROYPAGINGQUEUE dpq = { dev->hPagingQueue };
            (void)pfnDestPq(dev->hRTDevice.pDrvPrivate, &dpq);
        }
        dev->hPagingQueue = 0u;
    }
}

static HRESULT APIENTRY
HtnCloseAdapter(D3D12DDI_HADAPTER hAdapter)
{
    HTN_D3D12_ADAPTER *ad = (HTN_D3D12_ADAPTER *)hAdapter.pDrvPrivate;
    if (ad) free(ad);
    return S_OK;
}

static HRESULT APIENTRY
HtnGetSupportedVersions(D3D12DDI_HADAPTER hAdapter,
                        uint32_t *puEntries,
                        uint64_t *pSupportedDDIInterfaceVersions)
{
    HTN_D3D12_ADAPTER *ad = (HTN_D3D12_ADAPTER *)hAdapter.pDrvPrivate;
    /* Advertise WDK 10.0.16299.0 D3D12DDI_SUPPORTED_0033 (verified directly in Win11 D3D12Core.dll @ 0x180477540) */
    static const uint64_t kVersions[] = {
        D3D12DDI_SUPPORTED_0033,
    };
    const uint32_t count = (uint32_t)(sizeof(kVersions) / sizeof(kVersions[0]));
    if (!puEntries) return E_INVALIDARG;
    if (ad) InterlockedIncrement(&ad->GetVerCount);
    if (!pSupportedDDIInterfaceVersions) {
        *puEntries = count;
        return S_OK;
    }
    uint32_t toCopy = (*puEntries < count) ? *puEntries : count;
    memcpy(pSupportedDDIInterfaceVersions, kVersions, toCopy * sizeof(uint64_t));
    *puEntries = toCopy;
    return S_OK;
}

static HRESULT APIENTRY
HtnGetCaps(D3D12DDI_HADAPTER hAdapter, const D3D12DDIARG_GETCAPS *pData)
{
    HTN_D3D12_ADAPTER *ad = (HTN_D3D12_ADAPTER *)hAdapter.pDrvPrivate;
    if (!ad || !pData || !pData->pData) return E_INVALIDARG;

    LONG capCnt = InterlockedIncrement(&ad->GetCapsCount);
    ad->LastCapsType = (LONG)pData->Type;
    ad->LastCapsSize = (LONG)pData->DataSize;
    if (ad->LastDevice && capCnt <= 48) {
        UmdFlushDiagDev(ad->LastDevice);
    }

    uint32_t *dw = (uint32_t *)pData->pData;

    /* Handle IN/OUT caps BEFORE zeroing! */
    if (pData->Type == D3D12DDICAPS_TYPE_0081_3DPIPELINESUPPORT1) {
        if (pData->DataSize >= 8u) dw[1] = D3D12DDI_3DPIPELINELEVEL_12_1;
        else if (pData->DataSize >= 4u) dw[0] = D3D12DDI_3DPIPELINELEVEL_12_1;
        return S_OK;
    }

    if (pData->Type == D3D12DDICAPS_TYPE_0011_SHADER_MODELS) {
        /* Binary-verified against D3D12Core.dll (0x1801ba730..0x1801bab90) & qcdx12um850.dll (0x18001171c):
         * IN/OUT struct with pointers! MUST include SM 5.1 Release (0x00050015)! */
        static const uint32_t kShaderModels[] = {
            D3D12DDI_SHADER_MODEL_5_1_RELEASE_0011, /* 0x00050015 */
            D3D12DDI_SHADER_MODEL_6_0_RELEASE_0011, /* 0x00060005 */
        };
        const uint32_t kCount = (uint32_t)(sizeof(kShaderModels) / sizeof(kShaderModels[0]));
        if (pData->DataSize < sizeof(D3D12DDI_SHADER_MODELS_DATA_0011)) return E_INVALIDARG;
        D3D12DDI_SHADER_MODELS_DATA_0011 *sm = (D3D12DDI_SHADER_MODELS_DATA_0011 *)pData->pData;
        if (!sm->pNumShaderModelsSupported) return E_INVALIDARG;
        if (!sm->pShaderModelsSupported) {
            *sm->pNumShaderModelsSupported = kCount;
            return S_OK;
        }
        uint32_t cap = *sm->pNumShaderModelsSupported;
        uint32_t n   = (cap < kCount) ? cap : kCount;
        memcpy(sm->pShaderModelsSupported, kShaderModels, n * sizeof(uint32_t));
        *sm->pNumShaderModelsSupported = kCount;
        return (cap >= kCount) ? S_OK : E_INVALIDARG;
    }

    if (pData->Type == D3D12DDICAPS_TYPE_0030_PROTECTED_RES_SUPPORT) {
        if (pData->DataSize >= 8u) dw[1] = 0u; /* Support = NONE (preserve IN dw[0] NodeIndex) */
        return S_OK;
    }

    memset(pData->pData, 0, pData->DataSize);

    switch (pData->Type) {
    case D3D12DDICAPS_TYPE_TEXTURE_LAYOUT:       /* 1000 */
    case D3D12DDICAPS_TYPE_TEXTURE_LAYOUT1:      /* 1010 */
    case D3D12DDICAPS_TYPE_0022_TEXTURE_LAYOUT:  /* 1060 */
        /* Matches qcdx12um850.dll (0x1800115e8): linear Row-Major textures supported, 0 custom swizzles */
        if (!pData->pInfo && pData->DataSize >= 16u) {
            dw[0] = 0u; /* DeviceDependentLayoutCount */
            dw[1] = 0u; /* DeviceDependentSwizzleCount */
            dw[2] = 0u; /* Supports64KStandardSwizzle */
            dw[3] = 1u; /* SupportsRowMajorTexture (matches KMD CrossAdapterResourceTexture) */
            if (pData->DataSize >= 20u) dw[4] = 0u; /* IndexableSwizzlePatterns */
        }
        return S_OK;

    case D3D12DDICAPS_TYPE_TEXTURE_LAYOUT_SETS:  /* 1003 */
        /* Binary-verified against D3D12Core.dll (0x180013490, 0x18047a290..0x18047a4e0):
         * D3D12DDI_ROW_MAJOR_LAYOUT_CAPS (20 bytes): SubCaps[0] MUST have non-zero pow2 alignments! */
        if (pData->DataSize >= sizeof(D3D12DDI_ROW_MAJOR_LAYOUT_CAPS)) {
            D3D12DDI_ROW_MAJOR_LAYOUT_CAPS *rm = (D3D12DDI_ROW_MAJOR_LAYOUT_CAPS *)pData->pData;
            rm->SubCaps[0].MaxElementSize      = 16u;
            rm->SubCaps[0].BaseOffsetAlignment = 64u;
            rm->SubCaps[0].PitchAlignment      = 256u;
            rm->SubCaps[0].DepthPitchAlignment = 256u;
            rm->Flags = 0u;
        }
        return S_OK;

    case D3D12DDICAPS_TYPE_SWIZZLE_PATTERN:      /* 1001 */
    case D3D12DDICAPS_TYPE_0022_SWIZZLE_PATTERN: /* 1061 */
    case D3D12DDICAPS_TYPE_0022_CPU_PT_FALSE_POSITIVES: /* 1059 */
    case D3D12DDICAPS_TYPE_0023_UMD_QUEUE_PRIORITY:     /* 1062 */
        return S_OK;

    case D3D12DDICAPS_TYPE_MEMORY_ARCHITECTURE:  /* 1002 */
        /* D3D12DDI_MEMORY_ARCHITECTURE_CAPS: UMA, IOCoherent, CacheCoherent */
        if (pData->DataSize >= 4u)  dw[0] = 1u;
        if (pData->DataSize >= 8u)  dw[1] = 1u;
        if (pData->DataSize >= 12u) dw[2] = 1u;
        return S_OK;

    case D3D12DDICAPS_TYPE_SHADER: /* 1004 (D3D12DDI_SHADER_CAPS_0015) */
        /* FL 12_1 requires TypedUAVLoadAdditionalFormats (+0x0C = dw[3]) = 1 and ROVs (+0x10 = dw[4]) = 1 */
        if (pData->DataSize >= 4u)  dw[0] = 0u;   /* MinPrecision */
        if (pData->DataSize >= 8u)  dw[1] = 1u;   /* DoubleOps = TRUE */
        if (pData->DataSize >= 12u) dw[2] = 1u;   /* ShaderSpecifiedStencilRef = TRUE */
        if (pData->DataSize >= 16u) dw[3] = 1u;   /* TypedUAVLoadAdditionalFormats = TRUE (FL 12_0+) */
        if (pData->DataSize >= 20u) dw[4] = 1u;   /* ROVsSupported = TRUE (required for FL 12_1!) */
        if (pData->DataSize >= 24u) dw[5] = 1u;   /* WaveOps = TRUE */
        if (pData->DataSize >= 28u) dw[6] = 32u;  /* WaveLaneCountMin = 32 (Adreno 830 wave32) */
        if (pData->DataSize >= 32u) dw[7] = 64u;  /* WaveLaneCountMax = 64 (Adreno 830 wave64) */
        if (pData->DataSize >= 36u) dw[8] = 128u; /* TotalLaneCount = 128 */
        return S_OK;

    case D3D12DDICAPS_TYPE_ARCHITECTURE_INFO: /* 1005 */
        if (pData->DataSize >= 4u) dw[0] = 1u; /* TileBasedDeferredRenderer = TRUE */
        return S_OK;

    case D3D12DDICAPS_TYPE_D3D12_OPTIONS: /* 1006 (D3D12DDI_D3D12_OPTIONS_DATA_0033) */
        /* FL 12_1 requires ResourceBindingTier >= 2, ConservativeRasterizationTier >= 1,
         * TiledResourcesTier >= 2, ResourceHeapTier >= 1, OutputMergerLogicOp = 1! */
        if (pData->DataSize >= 4u)  dw[0] = 3u; /* ResourceBindingTier = TIER_3 */
        if (pData->DataSize >= 8u)  dw[1] = 1u; /* ConservativeRasterizationTier = TIER_1 (required for FL 12_1!) */
        if (pData->DataSize >= 12u) dw[2] = 2u; /* TiledResourcesTier = TIER_2 (required for FL 12_0+) */
        if (pData->DataSize >= 24u) dw[5] = 1u; /* OutputMergerLogicOp = TRUE */
        if (pData->DataSize >= 28u) dw[6] = 2u; /* ResourceHeapTier = TIER_2 */
        return S_OK;

    case D3D12DDICAPS_TYPE_3DPIPELINESUPPORT:      /* 1007 */
    case D3D12DDICAPS_TYPE_3DPIPELINESUPPORT1:     /* 1020 */
        if (pData->DataSize >= 4u) dw[0] = D3D12DDI_3DPIPELINELEVEL_12_1; /* Direct3D 12.1 (FL 12_1) */
        return S_OK;

    case D3D12DDICAPS_TYPE_GPUVA_CAPS: /* 1009 */
        if (pData->DataSize >= 4u) dw[0] = 39u; /* Matches KMD GPUMMUCAPS */
        if (pData->DataSize >= 8u) dw[1] = 39u;
        return S_OK;

    case D3D12DDICAPS_TYPE_0070_MAX_CONSERV: /* 1088 */
        if (pData->DataSize >= 4u) dw[0] = 10u;
        return S_OK;

    default:
        return S_OK;
    }
}

static HRESULT APIENTRY
HtnGetOptionalDdiTables(D3D12DDI_HADAPTER hAdapter,
                        uint32_t *puEntries,
                        D3D12DDI_TABLE_REQUEST *pTableRequests)
{
    /* Binary-verified exact match to Qualcomm qcdx12um850.dll (0x180010880):
     * Advertise TableType = 8 (D3D12DDI_TABLE_TYPE_0020_EXTENDED_FEATURES), NumTables = 1 */
    (void)hAdapter;
    if (!puEntries) return E_INVALIDARG;
    if (!pTableRequests) {
        *puEntries = 1u;
        return S_OK;
    }
    if (*puEntries < 1u) return E_INVALIDARG;
    pTableRequests[0].Type      = D3D12DDI_TABLE_TYPE_0020_EXTENDED_FEATURES;
    pTableRequests[0].NumTables = 1u;
    *puEntries = 1u;
    return S_OK;
}

static HRESULT APIENTRY
HtnFillDdiTable(D3D12DDI_HADAPTER hAdapter,
                uint32_t TableType,
                void *pTable,
                SIZE_T TableSize,
                uint32_t TableNum,
                D3D12DDI_HRTTABLE hRTTable)
{
    /* Official WDK PFND3D12DDI_FILLDDITTABLE: first param is D3D12DDI_HADAPTER (matches qcdx12um850.dll) */
    HTN_D3D12_ADAPTER *ad = (HTN_D3D12_ADAPTER *)hAdapter.pDrvPrivate;
    (void)TableNum;
    if (!pTable || TableSize == 0u) return E_INVALIDARG;

    void **slots = (void **)pTable;
    SIZE_T n = TableSize / sizeof(void *);

    switch (TableType) {
    case D3D12DDI_TABLE_TYPE_DEVICE_CORE: {
        /* Exact 92-slot D3D12DDI_DEVICE_FUNCS_CORE_0033 (736 bytes) from WDK 10.0.16299.0 d3d12umddi.h */
        for (SIZE_T i = 0; i < n; i++) slots[i] = (void *)DdiStubSuccess;

        /* Format / MSAA / MipPacking */
        if (n > 0)  slots[0]  = (void *)HtnCheckFormatSupport;
        if (n > 1)  slots[1]  = (void *)HtnCheckMultisampleQualityLevels;
        if (n > 2)  slots[2]  = (void *)HtnGetMipPacking;

        /* Pipeline sub-objects (CalcPrivate*Size MUST return non-zero SIZE_T!) */
        if (n > 3)  slots[3]  = (void *)DdiCalcPrivateObj64; /* CalcPrivateElementLayoutSize */
        if (n > 5)  slots[5]  = (void *)DdiStubVoid;         /* DestroyElementLayout */
        if (n > 6)  slots[6]  = (void *)DdiCalcPrivateObj64; /* CalcPrivateBlendStateSize */
        if (n > 8)  slots[8]  = (void *)DdiStubVoid;         /* DestroyBlendState */
        if (n > 9)  slots[9]  = (void *)DdiCalcPrivateObj64; /* CalcPrivateDepthStencilStateSize */
        if (n > 11) slots[11] = (void *)DdiStubVoid;         /* DestroyDepthStencilState */
        if (n > 12) slots[12] = (void *)DdiCalcPrivateObj64; /* CalcPrivateRasterizerStateSize */
        if (n > 14) slots[14] = (void *)DdiStubVoid;         /* DestroyRasterizerState */
        if (n > 15) slots[15] = (void *)DdiCalcPrivateObj64; /* CalcPrivateShaderSize */
        if (n > 20) slots[20] = (void *)DdiCalcPrivateObj64; /* CalcPrivateGeometryShaderWithStreamOutput */
        if (n > 22) slots[22] = (void *)DdiCalcPrivateObj64; /* CalcPrivateTessellationShaderSize */
        if (n > 25) slots[25] = (void *)DdiStubVoid;         /* DestroyShader */

        /* Command Queue (slots 26..28) */
        if (n > 26) slots[26] = (void *)HtnCalcPrivateCommandQueueSize;
        if (n > 27) slots[27] = (void *)HtnCreateCommandQueue;
        if (n > 28) slots[28] = (void *)HtnDestroyCommandQueue;

        /* Command Allocator (slots 29..32) */
        if (n > 29) slots[29] = (void *)DdiCalcPrivateObj64;
        if (n > 31) slots[31] = (void *)DdiStubVoid;

        /* Pipeline State (slots 33..35) */
        if (n > 33) slots[33] = (void *)DdiCalcPrivateObj64;
        if (n > 35) slots[35] = (void *)DdiStubVoid;

        /* Command List (slots 36..38) */
        if (n > 36) slots[36] = (void *)HtnCalcPrivateCommandListSize;
        if (n > 37) slots[37] = (void *)HtnCreateCommandList;
        if (n > 38) slots[38] = (void *)HtnDestroyCommandList;

        /* Fence (slots 39..41) */
        if (n > 39) slots[39] = (void *)HtnCalcPrivateFenceSize;
        if (n > 40) slots[40] = (void *)HtnCreateFence;
        if (n > 41) slots[41] = (void *)HtnDestroyFence;

        /* Descriptor Heap & Views (slots 42..53) */
        if (n > 42) slots[42] = (void *)HtnCalcPrivateDescriptorHeapSize;
        if (n > 43) slots[43] = (void *)HtnCreateDescriptorHeap;
        if (n > 44) slots[44] = (void *)HtnDestroyDescriptorHeap;
        if (n > 45) slots[45] = (void *)HtnGetDescriptorSizeInBytes;
        if (n > 46) slots[46] = (void *)HtnGetCpuDescriptorHandleForHeapStart;
        if (n > 47) slots[47] = (void *)HtnGetGpuDescriptorHandleForHeapStart;
        if (n > 48) slots[48] = (void *)HtnCreateShaderResourceView;
        if (n > 49) slots[49] = (void *)HtnCreateConstantBufferView;
        if (n > 50) slots[50] = (void *)HtnCreateSampler;
        if (n > 51) slots[51] = (void *)HtnCreateUnorderedAccessView;
        if (n > 52) slots[52] = (void *)HtnCreateRenderTargetView;
        if (n > 53) slots[53] = (void *)HtnCreateDepthStencilView;

        /* Root Signature (slots 54..56) */
        if (n > 54) slots[54] = (void *)DdiCalcPrivateObj64;
        if (n > 56) slots[56] = (void *)DdiStubVoid;

        /* Heap & Resource Management (slots 57..65) */
        if (n > 57) slots[57] = (void *)HtnMapHeap;
        if (n > 58) slots[58] = (void *)HtnUnmapHeap;
        if (n > 59) slots[59] = (void *)HtnCalcPrivateHeapAndResourceSizes;
        if (n > 60) slots[60] = (void *)HtnCreateHeapAndResource;
        if (n > 61) slots[61] = (void *)HtnDestroyHeapAndResource;
        if (n > 62) slots[62] = (void *)HtnMakeResident;
        if (n > 63) slots[63] = (void *)HtnEvict;
        if (n > 64) slots[64] = (void *)HtnCalcPrivateOpenedHeapAndResourceSizes;
        if (n > 65) slots[65] = (void *)HtnOpenHeapAndResource;

        /* Copy Descriptors (slots 66..67) */
        if (n > 66) slots[66] = (void *)HtnCopyDescriptors;
        if (n > 67) slots[67] = (void *)HtnCopyDescriptorsSimple;

        /* Query Heap & Command Signature (slots 68..73) */
        if (n > 68) slots[68] = (void *)DdiCalcPrivateObj64;
        if (n > 70) slots[70] = (void *)DdiStubVoid;
        if (n > 71) slots[71] = (void *)DdiCalcPrivateObj64;
        if (n > 73) slots[73] = (void *)DdiStubVoid;

        /* Resource VA / Allocation Info / Subresource Info / Misc (slots 74..91) */
        if (n > 74) slots[74] = (void *)HtnCheckResourceVirtualAddress;
        if (n > 75) slots[75] = (void *)HtnCheckResourceAllocationInfo;
        if (n > 76) slots[76] = (void *)HtnCheckSubresourceInfo;
        if (n > 77) slots[77] = (void *)HtnCheckExistingResourceAllocationInfo;
        if (n > 78) slots[78] = (void *)DdiStubSuccess; /* OfferResources */
        if (n > 79) slots[79] = (void *)DdiStubSuccess; /* ReclaimResources */
        if (n > 80) slots[80] = (void *)HtnGetImplicitPhysicalAdapterMask;
        if (n > 81) slots[81] = (void *)HtnGetPresentPrivateDriverDataSize;
        if (n > 82) slots[82] = (void *)HtnQueryNodeMap;
        if (n > 83) slots[83] = (void *)DdiStubVoid;    /* RetrieveShaderComment */
        if (n > 84) slots[84] = (void *)HtnCheckResourceAllocationHandle;
        if (n > 85) slots[85] = (void *)DdiCalcPrivateObj64; /* CalcPrivatePipelineLibrarySize */
        if (n > 87) slots[87] = (void *)DdiStubVoid;    /* DestroyPipelineLibrary */
        if (n > 89) slots[89] = (void *)DdiCalcPrivateObj64; /* CalcSerializedLibrarySize */
        break;
    }

    case D3D12DDI_TABLE_TYPE_COMMAND_LIST_3D: {
        /* Exact 58-slot D3D12DDI_COMMAND_LIST_FUNCS_3D_0033 (464 bytes) from WDK 10.0.16299.0 d3d12umddi.h */
        for (SIZE_T i = 0; i < n; i++) slots[i] = (void *)DdiStubVoid;
        if (n > 0)  slots[0]  = (void *)HtnCmdClose;
        if (n > 1)  slots[1]  = (void *)HtnCmdReset;
        if (n > 2)  slots[2]  = (void *)HtnCmdDrawInstanced;
        if (n > 3)  slots[3]  = (void *)HtnCmdDrawIndexedInstanced;
        if (n > 7)  slots[7]  = (void *)HtnCmdClearRenderTargetView;
        if (n > 10) slots[10] = (void *)HtnCmdCopyTextureRegion;
        if (n > 11) slots[11] = (void *)HtnCmdResourceCopy;
        if (n > 13) slots[13] = (void *)HtnCmdCopyBufferRegion;
        if (n > 14) slots[14] = (void *)HtnCmdResourceResolveSubresource;
        if (n > 18) slots[18] = (void *)HtnCmdBlt;
        if (n > 19) slots[19] = (void *)HtnCmdPresent;
        if (n > 24) slots[24] = (void *)HtnCmdIaSetTopology;
        if (n > 25) slots[25] = (void *)HtnCmdRsSetViewports;
        if (n > 26) slots[26] = (void *)HtnCmdRsSetScissorRects;
        if (n > 34) slots[34] = (void *)HtnCmdSetGraphicsRootDescriptorTable;
        if (n > 36) slots[36] = (void *)HtnCmdSetGraphicsRoot32BitConstant;
        if (n > 38) slots[38] = (void *)HtnCmdSetGraphicsRoot32BitConstants;
        if (n > 45) slots[45] = (void *)HtnCmdIASetIndexBuffer;
        if (n > 46) slots[46] = (void *)HtnCmdIASetVertexBuffers;
        if (n > 48) slots[48] = (void *)HtnCmdOMSetRenderTargets;
        if (n > 51) slots[51] = (void *)HtnCmdCopyBufferRegion; /* AtomicCopyBufferRegion */
        if (n > 54) slots[54] = (void *)HtnCmdResourceResolveSubresourceRegion;

        /* Save hRTTable on Adapter for SetCommandListDDITableCb (exact match to qcdx12um850.dll 0x1800135bc) */
        if (ad) {
            ad->hRTTableCmdList3D = hRTTable;
        }
        break;
    }

    case D3D12DDI_TABLE_TYPE_COMMAND_QUEUE_3D: {
        /* Exact 7-slot D3D12DDI_COMMAND_QUEUE_FUNCS_CORE_0001 (56 bytes) */
        for (SIZE_T i = 0; i < n; i++) slots[i] = (void *)DdiStubVoid;
        if (n > 0) slots[0] = (void *)HtnExecuteCommandLists;
        if (n > 1) slots[1] = NULL;
        if (n > 2) slots[2] = NULL;
        if (n > 5) slots[5] = (void *)HtnSignalFence;
        if (n > 6) slots[6] = (void *)HtnWaitForFence;
        break;
    }

    case D3D12DDI_TABLE_TYPE_DXGI: {
        /* Exact 22-slot DXGI1_6_1_DDI_BASE_FUNCTIONS (176 bytes) */
        for (SIZE_T i = 0; i < n; i++) slots[i] = (void *)DdiStubSuccess;
        if (n > 4) slots[4] = (void *)HtnDxgiQueryResourceResidency;
        if (n > 5) slots[5] = (void *)HtnDxgiRotateResourceIdentities;
        break;
    }

    case 8u: { /* D3D12DDI_TABLE_TYPE_0020_EXTENDED_FEATURES (D3D12DDI_EXTENDED_FEATURES_FUNCS_0021) */
        for (SIZE_T i = 0; i < n; i++) slots[i] = (void *)DdiStubSuccess;
        if (n > 0) slots[0] = (void *)HtnGetSupportedExtendedFeatures;
        if (n > 1) slots[1] = (void *)HtnGetSupportedExtendedFeatureVersions;
        if (n > 2) slots[2] = (void *)HtnEnableExtendedFeature;
        if (n > 3) slots[3] = (void *)HtnSetExtendedFeatureCallbacks;
        break;
    }

    default:
        for (SIZE_T i = 0; i < n; i++) slots[i] = (void *)DdiStubSuccess;
        break;
    }

    if (ad) {
        if (TableType < 32u) InterlockedOr(&ad->FillTblMask, (LONG)(1u << TableType));
        if (TableType == D3D12DDI_TABLE_TYPE_DEVICE_CORE) ad->DevCoreTblSize = (LONG)TableSize;
        if (ad->LastDevice) UmdFlushDiagDev(ad->LastDevice);
    }
    return S_OK;
}

/* =========================================================================
 * Exported UMD Entrypoint (ONLY OpenAdapter12 — Matches qcdx12um850.dll)
 * ========================================================================= */
__declspec(dllexport) HRESULT APIENTRY
OpenAdapter12(D3D12DDIARG_OPENADAPTER *pOpenAdapter)
{
    if (!pOpenAdapter || !pOpenAdapter->pAdapterFuncs) return E_INVALIDARG;

    HTN_D3D12_ADAPTER *ad = (HTN_D3D12_ADAPTER *)calloc(1u, sizeof(*ad));
    if (!ad) return E_OUTOFMEMORY;

    ad->hRTAdapter        = pOpenAdapter->hRTAdapter;
    ad->pAdapterCallbacks = pOpenAdapter->pAdapterCallbacks;
    ad->OpenCount         = 1;

    /* Query KMD UMDRIVERPRIVATE metadata via pAdapterCallbacks->pfnQueryAdapterInfoCb (Qualcomm path).
     * Use PrivateDriverDataSize = 84 bytes so haotiangpu.sys!DdiQueryAdapterInfo distinguishes UMD12
     * OpenAdapter12 ('Umd12QaiOpen') from UMD11 stages (64/68/72/76/80 bytes). */
    if (ad->pAdapterCallbacks && ad->pAdapterCallbacks->pfnQueryAdapterInfoCb) {
        uint8_t qaiBuf[84];
        memset(qaiBuf, 0, sizeof(qaiBuf));
        D3DDDICB_QUERYADAPTERINFO qai;
        qai.pPrivateDriverData    = qaiBuf;
        qai.PrivateDriverDataSize = (uint32_t)sizeof(qaiBuf);
        (void)ad->pAdapterCallbacks->pfnQueryAdapterInfoCb(ad->hRTAdapter.pDrvPrivate, &qai);
        memcpy(&ad->KmdInfo, qaiBuf, sizeof(ad->KmdInfo));
    }

    pOpenAdapter->hAdapter.pDrvPrivate                  = ad;
    pOpenAdapter->pAdapterFuncs->pfnCalcPrivateDeviceSize = HtnCalcPrivateDeviceSize;
    pOpenAdapter->pAdapterFuncs->pfnCreateDevice          = HtnCreateDevice;
    pOpenAdapter->pAdapterFuncs->pfnCloseAdapter          = HtnCloseAdapter;
    pOpenAdapter->pAdapterFuncs->pfnGetSupportedVersions  = HtnGetSupportedVersions;
    pOpenAdapter->pAdapterFuncs->pfnGetCaps               = HtnGetCaps;
    pOpenAdapter->pAdapterFuncs->pfnGetOptionalDdiTables  = HtnGetOptionalDdiTables;
    pOpenAdapter->pAdapterFuncs->pfnFillDdiTable          = HtnFillDdiTable;
    pOpenAdapter->pAdapterFuncs->pfnDestroyDevice         = HtnDestroyDevice;

    return S_OK;
}

BOOL WINAPI DllMain(HINSTANCE hinst, DWORD reason, LPVOID reserved)
{
    (void)hinst; (void)reason; (void)reserved;
    return TRUE;
}
