/* SPDX-License-Identifier: BSD-2-Clause-Patent
 *
 * haotiand3d11.c - Native DirectX 11 User-Mode Display Driver (UMD) for
 *                  Xiaomi 15 Pro (SM8750 / Adreno 830v2).
 *
 * Strictly aligned to Qualcomm Snapdragon X2 Elite qcdx11um850.dll and
 * official WDK 10.0.16299.0 d3d10umddi.h (WDDM 2.0 + D3D11.1 + Video + DXGI 1.4).
 *
 * Exports: OpenAdapter10_2
 * Imports: KERNEL32.dll + UCRT only (zero d3d10warp.dll dependency).
 */
#include "haotiand3d11.h"
#include "htn11_swrast.h"
#include <stdlib.h>
#include <string.h>
#if defined(__aarch64__) && defined(__ARM_NEON)
#include <arm_neon.h>
#endif

#ifndef E_NOTIMPL
#define E_NOTIMPL ((HRESULT)0x80004001L)
#endif
#ifndef E_INVALIDARG
#define E_INVALIDARG ((HRESULT)0x80070057L)
#endif
#ifndef E_OUTOFMEMORY
#define E_OUTOFMEMORY ((HRESULT)0x8007000EL)
#endif
#ifndef DXGI_DDI_ERR_UNSUPPORTED
#define DXGI_DDI_ERR_UNSUPPORTED ((HRESULT)0x887A0004L)
#endif

static volatile LONG g_OpenAdapterCount = 0;

/* Adapter-level QAI telemetry ping to haotiangpu.sys!DdiQueryAdapterInfo(UMDRIVERPRIVATE).
 * Note: dxgkrnl.sys zeroes pOutputData before invoking KMD DdiQueryAdapterInfo(UMDRIVERPRIVATE),
 * so we encode the stage in PrivateDriverDataSize (64='HO11', 68='HV11', 72='HC11', 76='HS11', 80='HD11'). */
static void Htn11QaiPing(HTN11_ADAPTER *adp, uint32_t tag, uint32_t arg0, uint32_t arg1)
{
    if (!adp || !adp->pAdapterCallbacks) return;
    uint32_t buf[24];
    memset(buf, 0, sizeof(buf));
    buf[0] = tag;
    buf[1] = arg0;
    buf[2] = arg1;
    uint32_t sz = 64u;
    if (tag == 0x31315648u) sz = 68u;      /* 'HV11': GetSupportedVersions */
    else if (tag == 0x31314348u) sz = 72u; /* 'HC11': GetCaps */
    else if (tag == 0x31315348u) sz = 76u; /* 'HS11': CalcPrivateDeviceSize */
    else if (tag == 0x31314448u) sz = 80u; /* 'HD11': CreateDevice */

    if (adp->pAdapterCallbacks->pfnQueryAdapterInfoCb) {
        D3DDDICB_QUERYADAPTERINFO qai;
        qai.pPrivateDriverData    = buf;
        qai.PrivateDriverDataSize = sz;
        (void)adp->pAdapterCallbacks->pfnQueryAdapterInfoCb(adp->hRTAdapter.handle, &qai);
    } else if (adp->pAdapterCallbacks->pfnQueryAdapterInfoCb2) {
        D3DDDICB_QUERYADAPTERINFO2 qai2;
        qai2.QueryType             = 0u; /* D3DDDI_QUERYADAPTERTYPE_UMDRIVERPRIVATE */
        qai2.pPrivateDriverData    = buf;
        qai2.PrivateDriverDataSize = sz;
        (void)adp->pAdapterCallbacks->pfnQueryAdapterInfoCb2(adp->hRTAdapter.handle, &qai2);
    }
    if (buf[0] == HAOTIAN_UMD_PRIV_MAGIC) {
        memcpy(&adp->Priv, buf, sizeof(adp->Priv));
    }
}

/* =========================================================================
 * Helper: Unified Kernel-Mode Escape Invocation
 * d3d11.dll!pfnEscapeCb expects arg0 = hRTAdapter (CAdapter*), NOT hRTDevice,
 * and hContext = NULL so the runtime routes directly to D3DKMTEscape.
 * ========================================================================= */
static HRESULT Htn11InvokeEscape(HTN11_DEVICE *dev, void *pBuf, uint32_t bufSize)
{
    if (!dev || !dev->pKTCallbacks || !dev->pAdapter ||
        !dev->pAdapter->hRTAdapter.handle || !pBuf || bufSize == 0u) {
        return E_INVALIDARG;
    }
    PFN_CB_ESCAPE pfnEsc = (PFN_CB_ESCAPE)dev->pKTCallbacks->Slots[D3DDDI_CB_ESCAPECB];
    if (!pfnEsc) return E_NOTIMPL;

    D3DDDICB_ESCAPE esc;
    memset(&esc, 0, sizeof(esc));
    esc.hDevice               = dev->hRTDevice.handle;
    esc.Flags                 = 0u;
    esc.pPrivateDriverData    = pBuf;
    esc.PrivateDriverDataSize = bufSize;
    esc.hContext              = NULL;
    return pfnEsc(dev->pAdapter->hRTAdapter.handle, &esc);
}

/* =========================================================================
 * Helper: Telemetry Escape (HAOTIAN_ESC_UMD11_DIAG = 0x0009)
 * ========================================================================= */
static void Htn11SendDiag(HTN11_DEVICE *dev, uint32_t tag)
{
    if (!dev || !dev->pKTCallbacks || !dev->pAdapter) return;

    InterlockedExchange(&dev->LastDdiTag, (LONG)tag);

    HAOTIAN_GPU_ESC_UMD11_DIAG diag;
    memset(&diag, 0, sizeof(diag));
    diag.Hdr.Magic        = HAOTIAN_GPU_ESC_MAGIC;
    diag.Hdr.Op           = HAOTIAN_ESC_UMD11_DIAG;
    diag.OpenCount        = (uint32_t)g_OpenAdapterCount;
    diag.GetVerCount      = (uint32_t)dev->pAdapter->GetVerCount;
    diag.GetCapsCount     = (uint32_t)dev->pAdapter->GetCapsCount;
    diag.LastCapsType     = (uint32_t)dev->pAdapter->LastCapsType;
    diag.CreateDevCount   = (uint32_t)dev->pAdapter->CreateDevCount;
    diag.LastDevInterface = dev->Interface;
    diag.LastDevFlags     = dev->CreateFlags;
    diag.CtxHr            = dev->CtxHr;
    diag.VideoSubCount    = (uint32_t)dev->VideoSubCount;
    diag.ResCreateCnt     = (uint32_t)dev->ResCreateCnt;
    diag.OpenResCnt       = (uint32_t)dev->OpenResCnt;
    diag.DrawCnt          = (uint32_t)dev->DrawCnt;
    diag.PresentCnt       = (uint32_t)dev->PresentCnt;
    diag.BltCnt           = (uint32_t)dev->BltCnt;
    diag.LastPresentHr    = (uint32_t)dev->LastPresentHr;
    diag.LastDdiTag       = tag;
    diag.Lock2OkCnt       = (uint32_t)dev->Lock2OkCnt;
    diag.Lock2FailCnt     = (uint32_t)dev->Lock2FailCnt;
    diag.Lock2LastHr      = (uint32_t)dev->Lock2LastHr;
    diag.PresEscOkCnt     = (uint32_t)dev->PresEscOkCnt;
    diag.FastDrawCnt      = (uint32_t)dev->FastDrawCnt;
    diag.IrDrawCnt        = (uint32_t)dev->IrDrawCnt;
    diag.LastIrInsns      = (uint32_t)dev->LastIrInsns;
    diag.IrFailMask       = (uint32_t)dev->IrFailMask;
    diag.IrFailOps        = (uint32_t)dev->IrFailOps;
    diag.FastUs           = (uint32_t)dev->FastUs;
    diag.IrUs             = (uint32_t)dev->IrUs;
    diag.PresEscUs        = (uint32_t)dev->PresEscUs;
    diag.PresCbUs         = (uint32_t)dev->PresCbUs;
    diag.JitCompCnt       = (uint32_t)dev->JitCompCnt;
    diag.JitDrawCnt       = (uint32_t)dev->JitDrawCnt;
    diag.IrFailOps2       = (uint32_t)dev->IrFailOps2;
    diag.IrFailOps3       = (uint32_t)dev->IrFailOps3;

    (void)Htn11InvokeEscape(dev, &diag, sizeof(diag));
}

/* =========================================================================
 * Helper: DXGI Format Geometry & Pixel Conversion
 * ========================================================================= */
static uint32_t Htn11DxgiFormatBpp(uint32_t fmt)
{
    switch (fmt) {
    case 1: case 2: case 3: case 4: /* R32G32B32A32 */
        return 16u;
    case 5: case 6: case 7: case 8: /* R32G32B32 */
        return 12u;
    case 9: case 10: case 11: case 12: case 13: case 14: /* R16G16B16A16 */
    case 15: case 16: case 17: case 18:                  /* R32G32 */
    case 19: case 20: case 21: case 22:                  /* R32G8X24 */
        return 8u;
    case 23: case 24: case 25: case 26:                  /* R10G10B10A2, R11G11B10F */
    case 27: case 28: case 29: case 30: case 31: case 32:/* R8G8B8A8 */
    case 33: case 34: case 35: case 36: case 37: case 38:/* R16G16 */
    case 39: case 40: case 41: case 42: case 43:         /* R32 / D32 */
    case 44: case 45: case 46: case 47:                  /* R24G8 / D24S8 */
    case 67:                                             /* R9G9B9E5 */
    case 87: case 88: case 90: case 91: case 92: case 93:/* B8G8R8A8 / B8G8R8X8 */
    case 100:                                            /* AYUV */
        return 4u;
    case 48: case 49: case 50: case 51: case 52:         /* R8G8 */
    case 53: case 54: case 55: case 56: case 57: case 58: case 59: /* R16 / D16 */
    case 85: case 86: case 104: case 107: case 115:      /* B5G6R5 / B5G5R5A1 / P010 / YUY2 / B4G4R4A4 */
        return 2u;
    case 60: case 61: case 62: case 63: case 64: case 65:/* R8 / A8 */
    case 103:                                            /* NV12 (Y plane = 1 Bpp) */
        return 1u;
    case 0: /* DXGI_FORMAT_UNKNOWN (buffers) */
        return 1u;
    default:
        return 4u;
    }
}

static int Htn11IsBcFormat(uint32_t fmt, uint32_t *blockBytes)
{
    switch (fmt) {
    case 70: case 71: case 72: /* BC1 */
    case 79: case 80: case 81: /* BC4 */
        *blockBytes = 8u;
        return 1;
    case 73: case 74: case 75: /* BC2 */
    case 76: case 77: case 78: /* BC3 */
    case 82: case 83: case 84: /* BC5 */
    case 94: case 95: case 96: /* BC6H */
    case 97: case 98: case 99: /* BC7 */
        *blockBytes = 16u;
        return 1;
    default:
        return 0;
    }
}

static uint32_t Htn11AlignUp(uint32_t val, uint32_t align)
{
    return (val + align - 1u) & ~(align - 1u);
}

static uint8_t Htn11FloatToU8(float v)
{
    if (v <= 0.0f) return 0u;
    if (v >= 1.0f) return 255u;
    return (uint8_t)(v * 255.0f + 0.5f);
}

static uint32_t Htn11PackColor(uint32_t fmt, const float c[4])
{
    uint8_t r = Htn11FloatToU8(c[0]);
    uint8_t g = Htn11FloatToU8(c[1]);
    uint8_t b = Htn11FloatToU8(c[2]);
    uint8_t a = Htn11FloatToU8(c[3]);
    switch (fmt) {
    case 87: case 88: case 90: case 91: case 92: case 93: /* BGRA / BGRX */
        return ((uint32_t)a << 24) | ((uint32_t)r << 16) | ((uint32_t)g << 8) | (uint32_t)b;
    default: /* RGBA */
        return ((uint32_t)a << 24) | ((uint32_t)b << 16) | ((uint32_t)g << 8) | (uint32_t)r;
    }
}

/* =========================================================================
 * Helper: WDDM Allocation Locking / Unlocking
 * ========================================================================= */
#ifndef E_PENDING
#define E_PENDING ((HRESULT)0x8000000AL)
#endif

static void Htn11WaitPagingFence(HTN11_DEVICE *dev, uint64_t targetFence)
{
    if (!dev || !dev->hPagingSync || targetFence == 0ULL || !dev->pKTCallbacks) return;
    if (dev->pPagingFenceCpuVa) {
        uint64_t cur = *(volatile uint64_t *)dev->pPagingFenceCpuVa;
        if (cur >= targetFence) return;
    }
    PFN_CB_WAITFORSYNCFROMCPU pfnWait =
        (PFN_CB_WAITFORSYNCFROMCPU)dev->pKTCallbacks->Slots[D3DDDI_CB_WAITFORSYNCOBJFROMCPUCB];
    if (pfnWait) {
        D3DDDICB_WAITFORSYNCHRONIZATIONOBJECTFROMCPU w;
        memset(&w, 0, sizeof(w));
        w.ObjectCount       = 1u;
        w.ObjectHandleArray = &dev->hPagingSync;
        w.FenceValueArray   = &targetFence;
        w.hAsyncEvent       = NULL;
        w.Flags             = 0u;
        (void)pfnWait(dev->hRTDevice.handle, &w);
    }
}

static void Htn11LockAllocation(HTN11_DEVICE *dev, HTN11_RESOURCE *res)
{
    if (!dev || !res || !res->hAllocation || !dev->pKTCallbacks) return;

    /* MakeResident + wait for PagingFenceValue when E_PENDING (0x8000000A, normal WDDM 2.0 async paging!)
     * + MapGpuVirtualAddress for primaries + Lock2Cb so shared cross-process surfaces share physical RAM! */
    if (dev->hPagingQueue) {
        PFN_CB_MAKERESIDENT pfnMR = (PFN_CB_MAKERESIDENT)dev->pKTCallbacks->Slots[D3DDDI_CB_MAKERESIDENTCB];
        if (pfnMR) {
            D3DDDI_MAKERESIDENT mr;
            memset(&mr, 0, sizeof(mr));
            mr.hPagingQueue   = dev->hPagingQueue;
            mr.NumAllocations = 1u;
            mr.AllocationList = &res->hAllocation;
            mr.Flags          = 0u;
            HRESULT mrHr = pfnMR(dev->hRTDevice.handle, &mr);
            if (mrHr == E_PENDING) {
                Htn11WaitPagingFence(dev, mr.PagingFenceValue);
            } else if (FAILED(mrHr)) {
                InterlockedIncrement(&dev->Lock2FailCnt);
                InterlockedExchange(&dev->Lock2LastHr, (LONG)mrHr);
                return;
            }
        }
        /* For Primary allocations, also map GPU VA so VidMm issues UPDATE_PAGE_TABLE (op=11) to KMD */
        if (res->IsPrimary && res->GpuVa == 0ULL) {
            PFN_CB_MAPGPUVA pfnMap = (PFN_CB_MAPGPUVA)dev->pKTCallbacks->Slots[D3DDDI_CB_MAPGPUVIRTUALADDRESSCB];
            if (pfnMap) {
                D3DDDI_MAPGPUVIRTUALADDRESS mv;
                memset(&mv, 0, sizeof(mv));
                mv.hPagingQueue   = dev->hPagingQueue;
                mv.hAllocation    = res->hAllocation;
                mv.SizeInPages    = (D3DGPU_SIZE_T)((res->TotalSize + 4095u) >> 12);
                mv.Protection     = 1ULL; /* Write */
                HRESULT mvHr = pfnMap(dev->hRTDevice.handle, &mv);
                if (SUCCEEDED(mvHr) || mvHr == E_PENDING) {
                    res->GpuVa = mv.VirtualAddress;
                    if (mvHr == E_PENDING) {
                        Htn11WaitPagingFence(dev, mv.PagingFenceValue);
                    }
                }
            }
        }
    }

    PFN_CB_LOCK2 pfnLock2 = (PFN_CB_LOCK2)dev->pKTCallbacks->Slots[D3DDDI_CB_LOCK2CB];
    if (pfnLock2) {
        D3DDDICB_LOCK2 l2;
        memset(&l2, 0, sizeof(l2));
        l2.hAllocation = res->hAllocation;
        HRESULT l2Hr = pfnLock2(dev->hRTDevice.handle, &l2);
        if (SUCCEEDED(l2Hr) && l2.pData) {
            res->CpuPtr   = l2.pData;
            res->IsLocked = 1u;
            res->IsLock2  = 1u;
            InterlockedIncrement(&dev->Lock2OkCnt);
            return;
        }
        InterlockedIncrement(&dev->Lock2FailCnt);
        InterlockedExchange(&dev->Lock2LastHr, (LONG)l2Hr);
    }
}

static void Htn11UnlockAllocation(HTN11_DEVICE *dev, HTN11_RESOURCE *res)
{
    if (!dev || !res || !res->IsLocked || !res->hAllocation || !dev->pKTCallbacks) return;

    if (res->IsLock2) {
        PFN_CB_UNLOCK2 pfnU2 = (PFN_CB_UNLOCK2)dev->pKTCallbacks->Slots[D3DDDI_CB_UNLOCK2CB];
        if (pfnU2) {
            D3DDDICB_UNLOCK2 u2;
            u2.hAllocation = res->hAllocation;
            (void)pfnU2(dev->hRTDevice.handle, &u2);
        }
    } else {
        PFN_CB_UNLOCK pfnU1 = (PFN_CB_UNLOCK)dev->pKTCallbacks->Slots[D3DDDI_CB_UNLOCKCB];
        if (pfnU1) {
            D3DDDICB_UNLOCK u1;
            u1.NumAllocations = 1u;
            u1.phAllocations  = &res->hAllocation;
            (void)pfnU1(dev->hRTDevice.handle, &u1);
        }
    }
    res->IsLocked = 0u;
    res->CpuPtr   = res->FallbackBuf;
}

static int Htn11IsBgraFmt(uint32_t fmt)
{
    switch (fmt) {
    case 87: case 88: case 90: case 91: case 92: case 93:
        return 1;
    default:
        return 0;
    }
}

static int Htn11IsRgbaFmt(uint32_t fmt)
{
    switch (fmt) {
    case 27: case 28: case 29: case 30: case 31: case 32:
        return 1;
    default:
        return 0;
    }
}

/* =========================================================================
 * Helper: Subresource Mipmap Layout & Safe 2D Surface Blit / Copy
 * ========================================================================= */
static void Htn11ComputeMipLayout(
    HTN11_RESOURCE *res,
    int isPrimary,
    const HTN11_DEVICE *dev,
    const D3D10DDI_MIPINFO *pMipInfoList,
    uint32_t forcedMip0Pitch)
{
    uint32_t mips = res->MipLevels ? res->MipLevels : 1u;
    if (mips > HTN11_MAX_MIPS) mips = HTN11_MAX_MIPS;
    uint32_t arrSz = res->ArraySize ? res->ArraySize : 1u;
    uint32_t depth = res->Depth ? res->Depth : 1u;
    uint32_t blockBytes = 0u;

    if (res->Dimension == D3D10DDIRESOURCE_BUFFER || res->Dimension == D3D11DDIRESOURCE_BUFFEREX) {
        res->Bpp              = 1u;
        res->RowPitch         = res->Width;
        res->SlicePitch       = res->Width;
        res->ArraySliceStride = res->Width;
        res->MipWidth[0]      = res->Width;
        res->MipHeight[0]     = 1u;
        res->MipPitch[0]      = res->Width;
        res->MipOffset[0]     = 0u;
        res->TotalSize        = Htn11AlignUp(res->Width ? res->Width : 64u, 256u);
        return;
    }

    int isBc   = Htn11IsBcFormat(res->Format, &blockBytes);
    int isPlanarYuv = Htn11IsPlanarYuvFormat(res->Format);
    uint32_t yuvElem = (res->Format == 104u) ? 2u : 1u; /* P010 = 16-bit/sample, NV12 = 8-bit/sample */
    res->Bpp   = isBc ? blockBytes : (isPlanarYuv ? yuvElem : Htn11DxgiFormatBpp(res->Format));

    uint64_t sliceOff = 0ULL;
    for (uint32_t m = 0u; m < mips; m++) {
        uint32_t mw = (pMipInfoList && pMipInfoList[m].TexelWidth)  ? pMipInfoList[m].TexelWidth  : ((res->Width  >> m) ? (res->Width  >> m) : 1u);
        uint32_t mh = (pMipInfoList && pMipInfoList[m].TexelHeight) ? pMipInfoList[m].TexelHeight : ((res->Height >> m) ? (res->Height >> m) : 1u);
        uint32_t pitch;
        uint64_t mipBytes;

        if (isBc) {
            uint32_t bw = (mw + 3u) / 4u;
            uint32_t bh = (mh + 3u) / 4u;
            pitch = (m == 0u && forcedMip0Pitch) ? forcedMip0Pitch : Htn11AlignUp(bw * blockBytes, 256u);
            mipBytes = (uint64_t)pitch * (bh ? bh : 1u);
        } else if (isPlanarYuv) {
            pitch = (m == 0u && forcedMip0Pitch) ? forcedMip0Pitch : Htn11AlignUp(mw * yuvElem, 256u);
            mipBytes = (uint64_t)pitch * (mh + (mh + 1u) / 2u);
        } else {
            if (m == 0u && forcedMip0Pitch) {
                pitch = forcedMip0Pitch;
            } else if (m == 0u && isPrimary && dev && dev->pAdapter &&
                       dev->pAdapter->Priv.FbWidth == mw &&
                       dev->pAdapter->Priv.FbStride >= mw * res->Bpp) {
                pitch = dev->pAdapter->Priv.FbStride;
            } else if (m == 0u && isPrimary) {
                pitch = Htn11AlignUp(mw * res->Bpp, 64u);
            } else {
                pitch = Htn11AlignUp(mw * res->Bpp, 256u);
            }
            mipBytes = (uint64_t)pitch * mh;
        }
        mipBytes = (mipBytes + 255ULL) & ~255ULL;
        if (mipBytes < 256ULL) mipBytes = 256ULL;

        res->MipWidth[m]  = mw;
        res->MipHeight[m] = mh;
        res->MipPitch[m]  = pitch;
        res->MipOffset[m] = (uint32_t)((sliceOff > 0xFFFFFFFFULL) ? 0xFFFFFFFFu : sliceOff);
        sliceOff += mipBytes;
    }

    res->RowPitch         = res->MipPitch[0];
    res->SlicePitch       = res->MipPitch[0] * res->Height;
    if (isBc)        res->SlicePitch = res->MipPitch[0] * (((res->Height + 3u) / 4u) ? ((res->Height + 3u) / 4u) : 1u);
    if (isPlanarYuv) res->SlicePitch = res->MipPitch[0] * (res->Height + (res->Height + 1u) / 2u);
    res->ArraySliceStride = (uint32_t)((sliceOff > 0xFFFFFFFFULL) ? 0xFFFFFFFFu : sliceOff);

    uint64_t total = sliceOff * (uint64_t)arrSz * (uint64_t)depth;
    if (total > 512ULL * 1024ULL * 1024ULL) total = 512ULL * 1024ULL * 1024ULL;
    res->TotalSize = Htn11AlignUp((uint32_t)(total ? total : 4096ULL), 4096u);
}

static void Htn11CopySubresourceRect(
    HTN11_RESOURCE *dst, uint32_t dstMip, uint32_t dstSlice,
    uint32_t dx, uint32_t dy, uint32_t dw, uint32_t dh,
    HTN11_RESOURCE *src, uint32_t srcMip, uint32_t srcSlice,
    uint32_t sx, uint32_t sy, uint32_t sw, uint32_t sh)
{
    if (!dst || !src || !dst->CpuPtr || !src->CpuPtr) return;
    if (dst->Magic != HTN11_RESOURCE_MAGIC || src->Magic != HTN11_RESOURCE_MAGIC) return;

    int dstBuf = (dst->Dimension == D3D10DDIRESOURCE_BUFFER || dst->Dimension == D3D11DDIRESOURCE_BUFFEREX);
    int srcBuf = (src->Dimension == D3D10DDIRESOURCE_BUFFER || src->Dimension == D3D11DDIRESOURCE_BUFFEREX);
    if (dstBuf || srcBuf) {
        uint32_t copyBytes = (sw > 0u) ? sw : src->TotalSize;
        if (sx >= src->TotalSize || dx >= dst->TotalSize) return;
        if (copyBytes > src->TotalSize - sx) copyBytes = src->TotalSize - sx;
        if (copyBytes > dst->TotalSize - dx) copyBytes = dst->TotalSize - dx;
        if (copyBytes > 0u) {
            memmove((uint8_t *)dst->CpuPtr + dx, (const uint8_t *)src->CpuPtr + sx, copyBytes);
        }
        return;
    }

    uint8_t *dstBase = NULL, *srcBase = NULL;
    uint32_t dstW = 0u, dstH = 0u, dstPitch = 0u;
    uint32_t srcW = 0u, srcH = 0u, srcPitch = 0u;
    if (!Htn11GetSubresourceSlice(dst, dstMip, dstSlice, &dstBase, &dstW, &dstH, &dstPitch)) return;
    if (!Htn11GetSubresourceSlice(src, srcMip, srcSlice, &srcBase, &srcW, &srcH, &srcPitch)) return;

    if (dw == 0u || dh == 0u || sw == 0u || sh == 0u) return;
    if (dx >= dstW || dy >= dstH || sx >= srcW || sy >= srcH) return;

    if (dx + dw > dstW) dw = dstW - dx;
    if (dy + dh > dstH) dh = dstH - dy;
    if (sx + sw > srcW) sw = srcW - sx;
    if (sy + sh > srcH) sh = srcH - sy;

    uint32_t blockBytes = 0u;
    if (Htn11IsBcFormat(dst->Format, &blockBytes) && Htn11IsBcFormat(src->Format, &blockBytes)) {
        uint32_t dbx = dx / 4u, dby = dy / 4u, sbx = sx / 4u, sby = sy / 4u;
        uint32_t bw  = ((dw < sw ? dw : sw) + 3u) / 4u;
        uint32_t bh  = ((dh < sh ? dh : sh) + 3u) / 4u;
        uint32_t rowBytes = bw * blockBytes;
        for (uint32_t r = 0u; r < bh; r++) {
            memmove(dstBase + (size_t)(dby + r) * dstPitch + (size_t)dbx * blockBytes,
                    srcBase + (size_t)(sby + r) * srcPitch + (size_t)sbx * blockBytes,
                    rowBytes);
        }
        return;
    }

    /* Planar YUV (NV12 / P010): copy both Y plane and interleaved UV chroma plane */
    if (Htn11IsPlanarYuvFormat(dst->Format) && dst->Format == src->Format) {
        uint32_t elem = (dst->Format == 104u) ? 2u : 1u;
        uint32_t cw = (dw < sw) ? dw : sw;
        uint32_t ch = (dh < sh) ? dh : sh;
        uint32_t yRowBytes = cw * elem;
        for (uint32_t y = 0u; y < ch; y++) {
            memmove(dstBase + (size_t)(dy + y) * dstPitch + (size_t)dx * elem,
                    srcBase + (size_t)(sy + y) * srcPitch + (size_t)sx * elem,
                    yRowBytes);
        }
        uint8_t *dstUv = dstBase + (size_t)dstH * dstPitch;
        const uint8_t *srcUv = srcBase + (size_t)srcH * srcPitch;
        uint32_t uvDx = dx & ~1u, uvSx = sx & ~1u;
        uint32_t uvDy = dy >> 1,  uvSy = sy >> 1;
        uint32_t uvCh = (ch + 1u) >> 1;
        uint32_t uvMaxDh = (dstH + 1u) >> 1;
        uint32_t uvMaxSh = (srcH + 1u) >> 1;
        if (uvDy + uvCh > uvMaxDh) uvCh = (uvDy < uvMaxDh) ? (uvMaxDh - uvDy) : 0u;
        if (uvSy + uvCh > uvMaxSh) uvCh = (uvSy < uvMaxSh) ? (uvMaxSh - uvSy) : 0u;
        uint32_t uvRowBytes = ((cw + 1u) & ~1u) * elem;
        if (uvDx * elem + uvRowBytes > dstPitch) uvRowBytes = (uvDx * elem < dstPitch) ? (dstPitch - uvDx * elem) : 0u;
        if (uvSx * elem + uvRowBytes > srcPitch) uvRowBytes = (uvSx * elem < srcPitch) ? (srcPitch - uvSx * elem) : 0u;
        for (uint32_t y = 0u; y < uvCh && uvRowBytes > 0u; y++) {
            memmove(dstUv + (size_t)(uvDy + y) * dstPitch + (size_t)uvDx * elem,
                    srcUv + (size_t)(uvSy + y) * srcPitch + (size_t)uvSx * elem,
                    uvRowBytes);
        }
        return;
    }

    uint32_t dstBpp = dst->Bpp ? dst->Bpp : 4u;
    uint32_t srcBpp = src->Bpp ? src->Bpp : 4u;
    int swapRB = (Htn11IsBgraFmt(dst->Format) && Htn11IsRgbaFmt(src->Format)) ||
                 (Htn11IsRgbaFmt(dst->Format) && Htn11IsBgraFmt(src->Format));

    /* Fast path: 1:1 copy with same BPP (8-core parallel NEON when non-overlapping & >=16K px) */
    if (dw == sw && dh == sh && dstBpp == srcBpp) {
        if (dst != src && (uint64_t)dw * (uint64_t)dh >= 16384ULL) {
            Htn11ParallelCopyRect(dstBase, dstPitch, dx, dy,
                                  srcBase, srcPitch, sx, sy,
                                  dw, dh, dstBpp, swapRB);
            return;
        }
        if (swapRB && dstBpp == 4u) {
            for (uint32_t y = 0; y < dh; y++) {
                uint32_t       *dRow = (uint32_t *)(dstBase + (size_t)(dy + y) * dstPitch) + dx;
                const uint32_t *sRow = (const uint32_t *)(srcBase + (size_t)(sy + y) * srcPitch) + sx;
                for (uint32_t x = 0; x < dw; x++) {
                    uint32_t px = sRow[x];
                    dRow[x] = (px & 0xFF00FF00u) | ((px & 0x000000FFu) << 16) | ((px >> 16) & 0x000000FFu);
                }
            }
        } else {
            uint32_t rowBytes = dw * dstBpp;
            for (uint32_t y = 0; y < dh; y++) {
                uint8_t       *dRow = dstBase + (size_t)(dy + y) * dstPitch + (size_t)dx * dstBpp;
                const uint8_t *sRow = srcBase + (size_t)(sy + y) * srcPitch + (size_t)sx * srcBpp;
                memmove(dRow, sRow, rowBytes);
            }
        }
        return;
    }

    /* Scaled nearest-neighbor copy for 32-bit surfaces */
    if (dstBpp == 4u && srcBpp == 4u) {
        for (uint32_t y = 0; y < dh; y++) {
            uint32_t srcY = sy + (uint32_t)(((uint64_t)y * sh) / dh);
            if (srcY >= srcH) srcY = srcH - 1u;
            uint32_t       *dRow = (uint32_t *)(dstBase + (size_t)(dy + y) * dstPitch) + dx;
            const uint32_t *sRow = (const uint32_t *)(srcBase + (size_t)srcY * srcPitch);
            for (uint32_t x = 0; x < dw; x++) {
                uint32_t srcX = sx + (uint32_t)(((uint64_t)x * sw) / dw);
                if (srcX >= srcW) srcX = srcW - 1u;
                uint32_t px = sRow[srcX];
                if (swapRB) {
                    px = (px & 0xFF00FF00u) | ((px & 0x000000FFu) << 16) | ((px >> 16) & 0x000000FFu);
                }
                dRow[x] = px;
            }
        }
    }
}

static inline void Htn11CopySurfaceRect(
    HTN11_RESOURCE *dst, uint32_t dx, uint32_t dy, uint32_t dw, uint32_t dh,
    HTN11_RESOURCE *src, uint32_t sx, uint32_t sy, uint32_t sw, uint32_t sh)
{
    Htn11CopySubresourceRect(dst, 0u, 0u, dx, dy, dw, dh, src, 0u, 0u, sx, sy, sw, sh);
}

/* =========================================================================
 * Device DDI: Resource Creation / Open / Destroy / Map / Copy / Clear
 * ========================================================================= */
static SIZE_T APIENTRY Htn11CalcPrivateResourceSize(
    D3D10DDI_HDEVICE hDevice, const D3D11DDIARG_CREATERESOURCE *pCreateResource)
{
    (void)hDevice; (void)pCreateResource;
    return sizeof(HTN11_RESOURCE);
}

static SIZE_T APIENTRY Htn11CalcPrivateOpenedResourceSize(
    D3D10DDI_HDEVICE hDevice, const D3D10DDIARG_OPENRESOURCE *pOpenResource)
{
    (void)hDevice; (void)pOpenResource;
    return sizeof(HTN11_RESOURCE);
}

static void APIENTRY Htn11CreateResource(
    D3D10DDI_HDEVICE hDevice,
    const D3D11DDIARG_CREATERESOURCE *pDesc,
    D3D10DDI_HRESOURCE hResource,
    D3D10DDI_HRTRESOURCE hRTResource)
{
    HTN11_DEVICE   *dev = (HTN11_DEVICE *)hDevice.pDrvPrivate;
    HTN11_RESOURCE *res = (HTN11_RESOURCE *)hResource.pDrvPrivate;
    if (!dev || !res || !pDesc) return;

    memset(res, 0, sizeof(*res));
    res->Magic       = HTN11_RESOURCE_MAGIC;
    res->pDevice     = dev;
    res->hRTResource = hRTResource;
    res->Dimension   = pDesc->ResourceDimension;
    res->Usage       = pDesc->Usage;
    res->BindFlags   = pDesc->BindFlags;
    res->MapFlags    = pDesc->MapFlags;
    res->MiscFlags   = pDesc->MiscFlags;
    res->Format      = pDesc->Format;
    res->MipLevels   = pDesc->MipLevels ? pDesc->MipLevels : 1u;
    res->ArraySize   = pDesc->ArraySize ? pDesc->ArraySize : 1u;
    res->SampleCount = pDesc->SampleCount ? pDesc->SampleCount : 1u;
    res->ByteStride  = pDesc->ByteStride;

    if (pDesc->pMipInfoList) {
        res->Width  = pDesc->pMipInfoList[0].TexelWidth  ? pDesc->pMipInfoList[0].TexelWidth  : 1u;
        res->Height = pDesc->pMipInfoList[0].TexelHeight ? pDesc->pMipInfoList[0].TexelHeight : 1u;
        res->Depth  = pDesc->pMipInfoList[0].TexelDepth  ? pDesc->pMipInfoList[0].TexelDepth  : 1u;
    } else {
        res->Width  = 1u;
        res->Height = 1u;
        res->Depth  = 1u;
    }

    Htn11ComputeMipLayout(res, pDesc->pPrimaryDesc != NULL, dev, pDesc->pMipInfoList, 0u);

    /* Populate shared 64-byte KMD allocation metadata */
    memset(&res->AllocPriv, 0, sizeof(res->AllocPriv));
    res->AllocPriv.Magic        = HAOTIAN_ALLOC_PRIV_MAGIC;
    res->AllocPriv.ResourceType = res->Dimension;
    res->AllocPriv.Width        = res->Width;
    res->AllocPriv.Height       = res->Height;
    res->AllocPriv.Depth        = res->Depth;
    res->AllocPriv.DxgiFormat   = res->Format;
    res->AllocPriv.Pitch        = res->RowPitch;
    res->AllocPriv.Size         = res->TotalSize;
    res->AllocPriv.MipLevels    = res->MipLevels;
    res->AllocPriv.ArraySize    = res->ArraySize;
    res->AllocPriv.SampleCount  = res->SampleCount;
    res->AllocPriv.Flags        = HAOTIAN_ALLOC_FLAG_CPUVISIBLE | HAOTIAN_ALLOC_FLAG_CACHED;

    if (res->Usage == D3D10_DDI_USAGE_STAGING) {
        res->AllocPriv.Flags |= HAOTIAN_ALLOC_FLAG_STAGING;
    }

    if (pDesc->pPrimaryDesc) {
        res->IsPrimary                = 1u;
        res->PrimaryFlags             = (uint8_t)(pDesc->pPrimaryDesc->Flags & 0xFFu);
        res->PrimaryRotation          = (uint8_t)(pDesc->pPrimaryDesc->ModeDesc.Rotation & 0xFFu);
        res->AllocPriv.Flags         |= HAOTIAN_ALLOC_FLAG_PRIMARY;
        res->AllocPriv.VidPnSourceId  = pDesc->pPrimaryDesc->VidPnSourceId;
        res->AllocPriv.RefreshNum     = pDesc->pPrimaryDesc->ModeDesc.RefreshNum;
        res->AllocPriv.RefreshDen     = pDesc->pPrimaryDesc->ModeDesc.RefreshDen;
        pDesc->pPrimaryDesc->DriverFlags = 0u;
    }

    /* Allocate WDDM kernel backing allocation for Primary, Present-bound, or ANY Shared/GDI/NTHandle/
     * KeyedMutex/Restricted/Displayable resource (covering BOTH D3D10 DDI 0x10/0x20 and D3D11 0x100/0x200/0x800!).
     * Purely private in-process buffers/textures use fast cached heap RAM (zero VidMm paging stalls!). */
    int isBuf = (res->Dimension == D3D10DDIRESOURCE_BUFFER || res->Dimension == D3D11DDIRESOURCE_BUFFEREX);
    int needsKmAlloc = (pDesc->pPrimaryDesc != NULL) ||
                       ((pDesc->BindFlags & D3D10_DDI_BIND_PRESENT) != 0u) ||
                       (!isBuf && ((pDesc->MiscFlags & ~0x0000008Du) != 0u)) ||
                       (isBuf  && ((pDesc->MiscFlags &  0x00307B02u) != 0u));
    if (needsKmAlloc && dev->pKTCallbacks) {
        PFN_CB_ALLOCATE pfnAlloc = (PFN_CB_ALLOCATE)dev->pKTCallbacks->Slots[D3DDDI_CB_ALLOCATECB];
        if (pfnAlloc) {
            D3DDDI_ALLOCATIONINFO2 info;
            memset(&info, 0, sizeof(info));
            info.pPrivateDriverData    = &res->AllocPriv;
            info.PrivateDriverDataSize = sizeof(res->AllocPriv);
            if (pDesc->pPrimaryDesc) {
                info.VidPnSourceId = pDesc->pPrimaryDesc->VidPnSourceId;
                info.Flags         = 1u; /* Primary */
            }

            D3DDDICB_ALLOCATE allocCb;
            memset(&allocCb, 0, sizeof(allocCb));
            allocCb.pPrivateDriverData    = &res->AllocPriv;
            allocCb.PrivateDriverDataSize = sizeof(res->AllocPriv);
            allocCb.hResource             = hRTResource.handle;
            allocCb.NumAllocations        = 1u;
            allocCb.pAllocationInfo2      = &info;

            HRESULT hr = pfnAlloc(dev->hRTDevice.handle, &allocCb);
            if (SUCCEEDED(hr) && info.hAllocation != 0u) {
                res->hKMResource = allocCb.hKMResource;
                res->hAllocation = info.hAllocation;
                res->GpuVa       = info.GpuVirtualAddress;
                Htn11LockAllocation(dev, res);
                /* DWM's own newly-created Primary swapchain backbuffers are ONLY rendered by DWM and
                 * scanned out via HAOTIAN_ESC_PRESENT_USERPTR (never read by other processes), even
                 * when DXGI sets MISC_SHARED / SHARED_NTHANDLE / DISPLAYABLE. Always back them with
                 * cached heap RAM so DWM blending & kernel diff-scanout never hit WC read stalls!
                 * Non-DWM processes and opened shared surfaces are NEVER shadowed. */
                if (dev->IsDwm && res->IsPrimary && !res->IsOpened && res->IsLock2 && res->CpuPtr) {
                    res->FallbackBuf = calloc(1u, res->TotalSize);
                    if (res->FallbackBuf) {
                        res->Lock2Ptr = res->CpuPtr;
                        res->CpuPtr   = res->FallbackBuf;
                    }
                }
            } else if (res->IsPrimary && dev->pUMCallbacks && dev->pUMCallbacks->pfnSetErrorCb) {
                /* Surface Primary allocation failures to D3D11/DXGI instead of silently creating hAllocation=0 */
                InterlockedExchange(&dev->LastPresentHr, (LONG)hr);
                Htn11SendDiag(dev, 0x464D5250u); /* 'PRMF' */
                dev->pUMCallbacks->pfnSetErrorCb(dev->hRTCoreLayer, hr);
                return;
            }
        }
    }

    /* Fallback CPU backing buffer if WDDM lock was unavailable */
    if (!res->CpuPtr) {
        res->FallbackBuf = calloc(1u, res->TotalSize);
        res->CpuPtr      = res->FallbackBuf;
    }

    /* Copy all initial subresources (mips & array slices) if supplied */
    if (pDesc->pInitialDataUP && res->CpuPtr) {
        if (res->Dimension == D3D10DDIRESOURCE_BUFFER || res->Dimension == D3D11DDIRESOURCE_BUFFEREX) {
            if (pDesc->pInitialDataUP[0].pSysMem) {
                uint32_t sz = res->Width;
                if (sz > res->TotalSize) sz = res->TotalSize;
                memcpy(res->CpuPtr, pDesc->pInitialDataUP[0].pSysMem, sz);
            }
        } else {
            uint32_t mips   = res->MipLevels ? res->MipLevels : 1u;
            uint32_t slices = res->ArraySize ? res->ArraySize : 1u;
            if (mips > HTN11_MAX_MIPS) mips = HTN11_MAX_MIPS;
            uint32_t blockBytes = 0u;
            int isBc = Htn11IsBcFormat(res->Format, &blockBytes);
            for (uint32_t s = 0u; s < slices; s++) {
                for (uint32_t m = 0u; m < mips; m++) {
                    const D3D10_DDIARG_SUBRESOURCE_UP *init = &pDesc->pInitialDataUP[s * mips + m];
                    if (!init->pSysMem) continue;
                    uint8_t *dstBase = NULL;
                    uint32_t mw = 0u, mh = 0u, mp = 0u;
                    if (!Htn11GetSubresourceSlice(res, m, s, &dstBase, &mw, &mh, &mp)) continue;
                    int isPlanar = Htn11IsPlanarYuvFormat(res->Format);
                    uint32_t rows     = isBc ? ((mh + 3u) / 4u) : (isPlanar ? (mh + (mh + 1u) / 2u) : mh);
                    uint32_t copyLen  = isBc ? (((mw + 3u) / 4u) * blockBytes) : (mw * res->Bpp);
                    uint32_t srcPitch = init->SysMemPitch ? init->SysMemPitch : copyLen;
                    if (copyLen > mp)       copyLen = mp;
                    if (copyLen > srcPitch) copyLen = srcPitch;
                    for (uint32_t y = 0; y < rows; y++) {
                        memcpy(dstBase + (size_t)y * mp,
                               (const uint8_t *)init->pSysMem + (size_t)y * srcPitch,
                               copyLen);
                    }
                }
            }
        }
    }

    InterlockedIncrement(&dev->ResCreateCnt);
}

static void APIENTRY Htn11OpenResource(
    D3D10DDI_HDEVICE hDevice,
    const D3D10DDIARG_OPENRESOURCE *pOpen,
    D3D10DDI_HRESOURCE hResource,
    D3D10DDI_HRTRESOURCE hRTResource)
{
    HTN11_DEVICE   *dev = (HTN11_DEVICE *)hDevice.pDrvPrivate;
    HTN11_RESOURCE *res = (HTN11_RESOURCE *)hResource.pDrvPrivate;
    if (!dev || !res || !pOpen) return;

    memset(res, 0, sizeof(*res));
    res->Magic       = HTN11_RESOURCE_MAGIC;
    res->pDevice     = dev;
    res->hRTResource = hRTResource;
    res->hKMResource = pOpen->hKMResource.handle;
    res->IsOpened    = 1u;

    const HAOTIAN_ALLOC_PRIV *srcPriv = NULL;
    if (pOpen->NumAllocations > 0u && pOpen->pOpenAllocationInfo2) {
        res->hAllocation = pOpen->pOpenAllocationInfo2[0].hAllocation;
        res->GpuVa       = pOpen->pOpenAllocationInfo2[0].GpuVirtualAddress;
        if (pOpen->pOpenAllocationInfo2[0].pPrivateDriverData &&
            pOpen->pOpenAllocationInfo2[0].PrivateDriverDataSize >= sizeof(HAOTIAN_ALLOC_PRIV)) {
            const HAOTIAN_ALLOC_PRIV *cand =
                (const HAOTIAN_ALLOC_PRIV *)pOpen->pOpenAllocationInfo2[0].pPrivateDriverData;
            if (cand->Magic == HAOTIAN_ALLOC_PRIV_MAGIC) srcPriv = cand;
        }
    }
    if (!srcPriv && pOpen->pPrivateDriverData && pOpen->PrivateDriverDataSize >= sizeof(HAOTIAN_ALLOC_PRIV)) {
        const HAOTIAN_ALLOC_PRIV *cand = (const HAOTIAN_ALLOC_PRIV *)pOpen->pPrivateDriverData;
        if (cand->Magic == HAOTIAN_ALLOC_PRIV_MAGIC) srcPriv = cand;
    }

    if (srcPriv) {
        res->AllocPriv   = *srcPriv;
        res->Dimension   = srcPriv->ResourceType ? srcPriv->ResourceType : D3D10DDIRESOURCE_TEXTURE2D;
        res->Width       = srcPriv->Width  ? srcPriv->Width  : 1u;
        res->Height      = srcPriv->Height ? srcPriv->Height : 1u;
        res->Depth       = srcPriv->Depth  ? srcPriv->Depth  : 1u;
        res->Format      = srcPriv->DxgiFormat ? srcPriv->DxgiFormat : 87u;
        res->MipLevels   = srcPriv->MipLevels ? srcPriv->MipLevels : 1u;
        res->ArraySize   = srcPriv->ArraySize ? srcPriv->ArraySize : 1u;
        res->SampleCount = srcPriv->SampleCount ? srcPriv->SampleCount : 1u;
        res->IsPrimary   = (srcPriv->Flags & HAOTIAN_ALLOC_FLAG_PRIMARY) ? 1u : 0u;
        Htn11ComputeMipLayout(res, res->IsPrimary != 0u, dev, NULL, srcPriv->Pitch);
        if (srcPriv->Size > res->TotalSize) res->TotalSize = srcPriv->Size;
    } else {
        /* Safe default if shared from another driver/component */
        res->Dimension   = D3D10DDIRESOURCE_TEXTURE2D;
        res->Width       = dev->pAdapter ? dev->pAdapter->Priv.FbWidth  : 1440u;
        res->Height      = dev->pAdapter ? dev->pAdapter->Priv.FbHeight : 3200u;
        res->Depth       = 1u;
        res->Format      = 87u;
        res->MipLevels   = 1u;
        res->ArraySize   = 1u;
        res->SampleCount = 1u;
        Htn11ComputeMipLayout(res, 0, dev, NULL, 0u);
    }

    Htn11LockAllocation(dev, res);
    if (!res->CpuPtr) {
        res->FallbackBuf = calloc(1u, res->TotalSize);
        res->CpuPtr      = res->FallbackBuf;
    }

    InterlockedIncrement(&dev->OpenResCnt);
}

static void APIENTRY Htn11DestroyResource(D3D10DDI_HDEVICE hDevice, D3D10DDI_HRESOURCE hResource)
{
    HTN11_DEVICE   *dev = (HTN11_DEVICE *)hDevice.pDrvPrivate;
    HTN11_RESOURCE *res = (HTN11_RESOURCE *)hResource.pDrvPrivate;
    if (!dev || !res || res->Magic != HTN11_RESOURCE_MAGIC) return;

    /* Invalidate cached kernel MDL BEFORE unlocking or freeing the virtual address
     * (Htn11UnlockAllocation overwrites res->CpuPtr with res->FallbackBuf). */
    if (res->WasPresented && res->CpuPtr) {
        HAOTIAN_GPU_ESC_PRESENT_USERPTR req;
        memset(&req, 0, sizeof(req));
        req.Hdr.Magic = HAOTIAN_GPU_ESC_MAGIC;
        req.Hdr.Op    = HAOTIAN_ESC_PRESENT_USERPTR;
        req.UserPtr   = (uint64_t)(uintptr_t)res->CpuPtr;
        req.Flags     = 0x80000000u; /* Invalidate cached kernel MDL before freeing VA */
        (void)Htn11InvokeEscape(dev, &req, sizeof(req));
    }

    Htn11UnlockAllocation(dev, res);

    if (res->hAllocation && dev->pKTCallbacks) {
        PFN_CB_DEALLOCATE pfnDealloc = (PFN_CB_DEALLOCATE)dev->pKTCallbacks->Slots[D3DDDI_CB_DEALLOCATECB];
        if (pfnDealloc) {
            D3DDDICB_DEALLOCATE da;
            memset(&da, 0, sizeof(da));
            da.hResource      = res->hRTResource.handle;
            da.NumAllocations = 1u;
            da.HandleList     = &res->hAllocation;
            (void)pfnDealloc(dev->hRTDevice.handle, &da);
        }
    }

    if (res->FallbackBuf) {
        free(res->FallbackBuf);
        res->FallbackBuf = NULL;
    }
    res->Lock2Ptr    = NULL;
    res->CpuPtr      = NULL;
    res->hAllocation = 0u;
    res->Magic       = 0u;
}

static void APIENTRY Htn11ResourceMap(
    D3D10DDI_HDEVICE hDevice,
    D3D10DDI_HRESOURCE hResource,
    uint32_t Subresource,
    uint32_t MapType,
    uint32_t MapFlags,
    D3D10DDI_MAPPED_SUBRESOURCE *pMapped)
{
    (void)hDevice; (void)MapFlags;
    HTN11_RESOURCE *res = (HTN11_RESOURCE *)hResource.pDrvPrivate;
    if (!pMapped) return;
    if (!res || res->Magic != HTN11_RESOURCE_MAGIC || !res->CpuPtr) {
        pMapped->pData      = NULL;
        pMapped->RowPitch   = 0u;
        pMapped->DepthPitch = 0u;
        return;
    }
    if (res->Dimension == D3D10DDIRESOURCE_BUFFER || res->Dimension == D3D11DDIRESOURCE_BUFFEREX) {
        pMapped->pData      = res->CpuPtr;
        pMapped->RowPitch   = res->RowPitch;
        pMapped->DepthPitch = res->SlicePitch;
        return;
    }
    uint32_t mips  = res->MipLevels ? res->MipLevels : 1u;
    uint32_t mip   = Subresource % mips;
    uint32_t slice = Subresource / mips;
    uint8_t *base  = NULL;
    uint32_t mw = 0u, mh = 0u, mp = 0u;
    if (!Htn11GetSubresourceSlice(res, mip, slice, &base, &mw, &mh, &mp)) {
        pMapped->pData      = res->CpuPtr;
        pMapped->RowPitch   = res->RowPitch;
        pMapped->DepthPitch = res->SlicePitch;
    } else {
        pMapped->pData      = base;
        pMapped->RowPitch   = mp;
        pMapped->DepthPitch = res->ArraySliceStride ? res->ArraySliceStride : (mp * mh);
    }
    if (MapType != 1u && mip == 0u) { /* Not read-only: conservative full-surface dirty mark */
        Htn11MarkDirty(res, 0, 0, (int32_t)res->Width, (int32_t)res->Height);
    }
}

static void APIENTRY Htn11ResourceUnmap(
    D3D10DDI_HDEVICE hDevice, D3D10DDI_HRESOURCE hResource, uint32_t Subresource)
{
    (void)hDevice; (void)hResource; (void)Subresource;
}

static BOOL APIENTRY Htn11ResourceIsStagingBusy(D3D10DDI_HDEVICE hDevice, D3D10DDI_HRESOURCE hResource)
{
    (void)hDevice; (void)hResource;
    return FALSE;
}

static void APIENTRY Htn11ResourceUpdateSubresourceUP(
    D3D10DDI_HDEVICE hDevice,
    D3D10DDI_HRESOURCE hDstResource,
    uint32_t DstSubresource,
    const D3D10_DDI_BOX *pDstBox,
    const void *pSysMemUP,
    uint32_t RowPitch,
    uint32_t DepthPitch,
    uint32_t CopyFlags)
{
    (void)hDevice; (void)DstSubresource; (void)DepthPitch; (void)CopyFlags;
    HTN11_RESOURCE *dst = (HTN11_RESOURCE *)hDstResource.pDrvPrivate;
    if (!dst || dst->Magic != HTN11_RESOURCE_MAGIC || !dst->CpuPtr || !pSysMemUP) return;

    if (dst->Dimension == D3D10DDIRESOURCE_BUFFER || dst->Dimension == D3D11DDIRESOURCE_BUFFEREX) {
        uint32_t left  = (pDstBox && pDstBox->left >= 0) ? (uint32_t)pDstBox->left : 0u;
        uint32_t right = (pDstBox && pDstBox->right > pDstBox->left) ? (uint32_t)pDstBox->right : dst->Width;
        if (left >= dst->TotalSize) return;
        if (right > dst->TotalSize) right = dst->TotalSize;
        if (right > left) {
            memcpy((uint8_t *)dst->CpuPtr + left, pSysMemUP, right - left);
        }
        return;
    }

    uint32_t mips  = dst->MipLevels ? dst->MipLevels : 1u;
    uint32_t mip   = DstSubresource % mips;
    uint32_t slice = DstSubresource / mips;
    uint8_t *dstBase = NULL;
    uint32_t dstW = 0u, dstH = 0u, dstPitch = 0u;
    if (!Htn11GetSubresourceSlice(dst, mip, slice, &dstBase, &dstW, &dstH, &dstPitch)) return;

    uint32_t x0 = (pDstBox && pDstBox->left >= 0) ? (uint32_t)pDstBox->left : 0u;
    uint32_t y0 = (pDstBox && pDstBox->top >= 0)  ? (uint32_t)pDstBox->top  : 0u;
    uint32_t x1 = (pDstBox && pDstBox->right > pDstBox->left) ? (uint32_t)pDstBox->right : dstW;
    uint32_t y1 = (pDstBox && pDstBox->bottom > pDstBox->top) ? (uint32_t)pDstBox->bottom : dstH;
    if (x0 >= dstW || y0 >= dstH) return;
    if (x1 > dstW) x1 = dstW;
    if (y1 > dstH) y1 = dstH;

    uint32_t blockBytes = 0u;
    if (Htn11IsBcFormat(dst->Format, &blockBytes)) {
        uint32_t bx0 = x0 / 4u, by0 = y0 / 4u;
        uint32_t bw  = ((x1 - x0) + 3u) / 4u;
        uint32_t bh  = ((y1 - y0) + 3u) / 4u;
        uint32_t copyBytes = bw * blockBytes;
        uint32_t srcStride = RowPitch ? RowPitch : copyBytes;
        for (uint32_t r = 0; r < bh; r++) {
            uint8_t *d = dstBase + (size_t)(by0 + r) * dstPitch + (size_t)bx0 * blockBytes;
            memcpy(d, (const uint8_t *)pSysMemUP + (size_t)r * srcStride, copyBytes);
        }
        return;
    }

    uint32_t bpp       = dst->Bpp ? dst->Bpp : 4u;
    uint32_t copyBytes = (x1 - x0) * bpp;
    uint32_t srcStride = RowPitch ? RowPitch : copyBytes;
    if (Htn11IsPlanarYuvFormat(dst->Format)) {
        for (uint32_t y = y0; y < y1; y++) {
            uint8_t       *d = dstBase + (size_t)y * dstPitch + (size_t)x0 * bpp;
            const uint8_t *s = (const uint8_t *)pSysMemUP + (size_t)(y - y0) * srcStride;
            memcpy(d, s, copyBytes);
        }
        /* Copy interleaved UV plane immediately following Y plane in pSysMemUP */
        if (x0 == 0u && y0 == 0u && x1 == dstW && y1 == dstH) {
            uint32_t uvRows = (dstH + 1u) >> 1;
            uint32_t uvBytes = ((dstW + 1u) & ~1u) * bpp;
            if (uvBytes > dstPitch) uvBytes = dstPitch;
            uint8_t *dstUv = dstBase + (size_t)dstH * dstPitch;
            const uint8_t *srcUv = (const uint8_t *)pSysMemUP + (size_t)dstH * srcStride;
            for (uint32_t y = 0u; y < uvRows; y++) {
                memcpy(dstUv + (size_t)y * dstPitch, srcUv + (size_t)y * srcStride, uvBytes);
            }
        }
        if (mip == 0u) Htn11MarkDirty(dst, (int32_t)x0, (int32_t)y0, (int32_t)x1, (int32_t)y1);
        return;
    }
    for (uint32_t y = y0; y < y1; y++) {
        uint8_t       *d = dstBase + (size_t)y * dstPitch + (size_t)x0 * bpp;
        const uint8_t *s = (const uint8_t *)pSysMemUP + (size_t)(y - y0) * srcStride;
        memcpy(d, s, copyBytes);
    }
    if (mip == 0u) Htn11MarkDirty(dst, (int32_t)x0, (int32_t)y0, (int32_t)x1, (int32_t)y1);
}

static void APIENTRY Htn11ResourceCopy(
    D3D10DDI_HDEVICE hDevice, D3D10DDI_HRESOURCE hDst, D3D10DDI_HRESOURCE hSrc)
{
    (void)hDevice;
    HTN11_RESOURCE *dst = (HTN11_RESOURCE *)hDst.pDrvPrivate;
    HTN11_RESOURCE *src = (HTN11_RESOURCE *)hSrc.pDrvPrivate;
    if (!dst || !src) return;
    if (dst->Dimension == D3D10DDIRESOURCE_BUFFER || dst->Dimension == D3D11DDIRESOURCE_BUFFEREX) {
        Htn11CopySurfaceRect(dst, 0u, 0u, dst->Width, 1u, src, 0u, 0u, src->Width, 1u);
        return;
    }
    uint32_t mips   = (dst->MipLevels < src->MipLevels) ? dst->MipLevels : src->MipLevels;
    uint32_t slices = (dst->ArraySize < src->ArraySize) ? dst->ArraySize : src->ArraySize;
    if (mips == 0u) mips = 1u;
    if (mips > HTN11_MAX_MIPS) mips = HTN11_MAX_MIPS;
    if (slices == 0u) slices = 1u;
    for (uint32_t s = 0u; s < slices; s++) {
        for (uint32_t m = 0u; m < mips; m++) {
            uint32_t dw = dst->MipWidth[m]  ? dst->MipWidth[m]  : dst->Width;
            uint32_t dh = dst->MipHeight[m] ? dst->MipHeight[m] : dst->Height;
            uint32_t sw = src->MipWidth[m]  ? src->MipWidth[m]  : src->Width;
            uint32_t sh = src->MipHeight[m] ? src->MipHeight[m] : src->Height;
            Htn11CopySubresourceRect(dst, m, s, 0u, 0u, dw, dh, src, m, s, 0u, 0u, sw, sh);
        }
    }
    Htn11MarkDirty(dst, 0, 0, (int32_t)dst->Width, (int32_t)dst->Height);
}

static void APIENTRY Htn11ResourceCopyRegion(
    D3D10DDI_HDEVICE hDevice,
    D3D10DDI_HRESOURCE hDst, uint32_t DstSub,
    uint32_t DstX, uint32_t DstY, uint32_t DstZ,
    D3D10DDI_HRESOURCE hSrc, uint32_t SrcSub,
    const D3D10_DDI_BOX *pSrcBox, uint32_t CopyFlags)
{
    (void)hDevice; (void)DstZ; (void)CopyFlags;
    HTN11_RESOURCE *dst = (HTN11_RESOURCE *)hDst.pDrvPrivate;
    HTN11_RESOURCE *src = (HTN11_RESOURCE *)hSrc.pDrvPrivate;
    if (!dst || !src) return;
    uint32_t dstMips  = dst->MipLevels ? dst->MipLevels : 1u;
    uint32_t srcMips  = src->MipLevels ? src->MipLevels : 1u;
    uint32_t dstMip   = DstSub % dstMips;
    uint32_t dstSlice = DstSub / dstMips;
    uint32_t srcMip   = SrcSub % srcMips;
    uint32_t srcSlice = SrcSub / srcMips;
    uint32_t srcW = (srcMip < HTN11_MAX_MIPS && src->MipWidth[srcMip])  ? src->MipWidth[srcMip]  : src->Width;
    uint32_t srcH = (srcMip < HTN11_MAX_MIPS && src->MipHeight[srcMip]) ? src->MipHeight[srcMip] : src->Height;
    uint32_t sx = (pSrcBox && pSrcBox->left >= 0) ? (uint32_t)pSrcBox->left : 0u;
    uint32_t sy = (pSrcBox && pSrcBox->top >= 0)  ? (uint32_t)pSrcBox->top  : 0u;
    uint32_t sw = (pSrcBox && pSrcBox->right > pSrcBox->left) ? (uint32_t)(pSrcBox->right - pSrcBox->left) : srcW;
    uint32_t sh = (pSrcBox && pSrcBox->bottom > pSrcBox->top) ? (uint32_t)(pSrcBox->bottom - pSrcBox->top) : srcH;
    Htn11CopySubresourceRect(dst, dstMip, dstSlice, DstX, DstY, sw, sh, src, srcMip, srcSlice, sx, sy, sw, sh);
    if (dstMip == 0u) Htn11MarkDirty(dst, (int32_t)DstX, (int32_t)DstY, (int32_t)(DstX + sw), (int32_t)(DstY + sh));
}

static void APIENTRY Htn11ResourceResolveSubresource(
    D3D10DDI_HDEVICE hDevice,
    D3D10DDI_HRESOURCE hDst, uint32_t DstSub,
    D3D10DDI_HRESOURCE hSrc, uint32_t SrcSub, uint32_t Format)
{
    (void)Format;
    Htn11ResourceCopyRegion(hDevice, hDst, DstSub, 0u, 0u, 0u, hSrc, SrcSub, NULL, 0u);
}

/* 2x2 box-filter mipmap generator (fixes black lower mips when apps/D2D1 call GenerateMips) */
static void APIENTRY Htn11GenMips(D3D10DDI_HDEVICE hDevice, D3D10DDI_HSHADERRESOURCEVIEW hSrv)
{
    (void)hDevice;
    HTN11_SRV *srv = (HTN11_SRV *)hSrv.pDrvPrivate;
    if (!srv || srv->Magic != HTN11_SRV_MAGIC || !srv->pRes ||
        srv->pRes->Magic != HTN11_RESOURCE_MAGIC || !srv->pRes->CpuPtr) return;
    HTN11_RESOURCE *res = srv->pRes;
    uint32_t mips = res->MipLevels ? res->MipLevels : 1u;
    if (mips > HTN11_MAX_MIPS) mips = HTN11_MAX_MIPS;
    uint32_t baseMip = srv->MostDetailedMip;
    if (baseMip + 1u >= mips) return;
    uint32_t endMip = (srv->MipLevels && srv->MipLevels != 0xFFFFFFFFu && baseMip + srv->MipLevels < mips)
                          ? (baseMip + srv->MipLevels) : mips;
    uint32_t slices = res->ArraySize ? res->ArraySize : 1u;
    uint32_t firstSlice = srv->FirstArraySlice;
    if (firstSlice >= slices) firstSlice = 0u;
    uint32_t bpp = res->Bpp;
    uint32_t fmt = srv->Format ? srv->Format : res->Format;
    uint32_t bcBytes = 0u;
    if (Htn11IsBcFormat(fmt, &bcBytes)) return;

    for (uint32_t s = firstSlice; s < slices; s++) {
        for (uint32_t m = baseMip; m + 1u < endMip; m++) {
            uint8_t *srcBase = NULL, *dstBase = NULL;
            uint32_t sw = 0u, sh = 0u, sp = 0u, dw = 0u, dh = 0u, dp = 0u;
            if (!Htn11GetSubresourceSlice(res, m, s, &srcBase, &sw, &sh, &sp)) break;
            if (!Htn11GetSubresourceSlice(res, m + 1u, s, &dstBase, &dw, &dh, &dp)) break;
            if (sw == 0u || sh == 0u || dw == 0u || dh == 0u) break;

            if (bpp == 4u && fmt != 41u && fmt != 24u) {
                for (uint32_t y = 0u; y < dh; y++) {
                    uint32_t sy0 = y * 2u;
                    uint32_t sy1 = (sy0 + 1u < sh) ? (sy0 + 1u) : (sh - 1u);
                    if (sy0 >= sh) sy0 = sh - 1u;
                    const uint32_t *r0 = (const uint32_t *)(srcBase + (size_t)sy0 * sp);
                    const uint32_t *r1 = (const uint32_t *)(srcBase + (size_t)sy1 * sp);
                    uint32_t *dr = (uint32_t *)(dstBase + (size_t)y * dp);
                    for (uint32_t x = 0u; x < dw; x++) {
                        uint32_t sx0 = x * 2u;
                        uint32_t sx1 = (sx0 + 1u < sw) ? (sx0 + 1u) : (sw - 1u);
                        if (sx0 >= sw) sx0 = sw - 1u;
                        uint32_t p00 = r0[sx0], p10 = r0[sx1], p01 = r1[sx0], p11 = r1[sx1];
                        uint32_t c0 = (( p00        & 0xFFu) + ( p10        & 0xFFu) + ( p01        & 0xFFu) + ( p11        & 0xFFu) + 2u) >> 2;
                        uint32_t c1 = (((p00 >> 8)  & 0xFFu) + ((p10 >> 8)  & 0xFFu) + ((p01 >> 8)  & 0xFFu) + ((p11 >> 8)  & 0xFFu) + 2u) >> 2;
                        uint32_t c2 = (((p00 >> 16) & 0xFFu) + ((p10 >> 16) & 0xFFu) + ((p01 >> 16) & 0xFFu) + ((p11 >> 16) & 0xFFu) + 2u) >> 2;
                        uint32_t c3 = (((p00 >> 24) & 0xFFu) + ((p10 >> 24) & 0xFFu) + ((p01 >> 24) & 0xFFu) + ((p11 >> 24) & 0xFFu) + 2u) >> 2;
                        dr[x] = c0 | (c1 << 8) | (c2 << 16) | (c3 << 24);
                    }
                }
            } else if (bpp == 1u) {
                for (uint32_t y = 0u; y < dh; y++) {
                    uint32_t sy0 = y * 2u;
                    uint32_t sy1 = (sy0 + 1u < sh) ? (sy0 + 1u) : (sh - 1u);
                    if (sy0 >= sh) sy0 = sh - 1u;
                    const uint8_t *r0 = srcBase + (size_t)sy0 * sp;
                    const uint8_t *r1 = srcBase + (size_t)sy1 * sp;
                    uint8_t *dr = dstBase + (size_t)y * dp;
                    for (uint32_t x = 0u; x < dw; x++) {
                        uint32_t sx0 = x * 2u;
                        uint32_t sx1 = (sx0 + 1u < sw) ? (sx0 + 1u) : (sw - 1u);
                        if (sx0 >= sw) sx0 = sw - 1u;
                        dr[x] = (uint8_t)(((uint32_t)r0[sx0] + r0[sx1] + r1[sx0] + r1[sx1] + 2u) >> 2);
                    }
                }
            } else if (bpp > 0u) {
                /* Nearest downsample for FP16 / R10G10B10A2 / other formats */
                for (uint32_t y = 0u; y < dh; y++) {
                    uint32_t sy0 = (y * 2u < sh) ? (y * 2u) : (sh - 1u);
                    const uint8_t *r0 = srcBase + (size_t)sy0 * sp;
                    uint8_t *dr = dstBase + (size_t)y * dp;
                    for (uint32_t x = 0u; x < dw; x++) {
                        uint32_t sx0 = (x * 2u < sw) ? (x * 2u) : (sw - 1u);
                        memcpy(dr + (size_t)x * bpp, r0 + (size_t)sx0 * bpp, bpp);
                    }
                }
            }
        }
    }
}

/* =========================================================================
 * Device DDI: Views (RTV / SRV / DSV / UAV) & Clear
 * ========================================================================= */
static SIZE_T APIENTRY Htn11CalcPrivateRtvSize(D3D10DDI_HDEVICE hDev, const void *pDesc)
{
    (void)hDev; (void)pDesc;
    return sizeof(HTN11_RTV);
}

static void APIENTRY Htn11CreateRtv(
    D3D10DDI_HDEVICE hDev,
    const D3DWDDM2_0DDIARG_CREATERENDERTARGETVIEW *pDesc,
    D3D10DDI_HRENDERTARGETVIEW hRtv,
    D3D10DDI_HRTRENDERTARGETVIEW hRTRtv)
{
    (void)hDev; (void)hRTRtv;
    HTN11_RTV *rtv = (HTN11_RTV *)hRtv.pDrvPrivate;
    if (!rtv || !pDesc) return;
    memset(rtv, 0, sizeof(*rtv));
    rtv->Magic           = HTN11_RTV_MAGIC;
    rtv->pRes            = (HTN11_RESOURCE *)pDesc->hDrvResource.pDrvPrivate;
    rtv->Format          = pDesc->Format;
    rtv->MipSlice        = pDesc->Param0;
    rtv->FirstArraySlice = pDesc->Param1;
}

static void APIENTRY Htn11DestroyRtv(D3D10DDI_HDEVICE hDev, D3D10DDI_HRENDERTARGETVIEW hRtv)
{
    (void)hDev;
    HTN11_RTV *rtv = (HTN11_RTV *)hRtv.pDrvPrivate;
    if (rtv) rtv->Magic = 0u;
}

static SIZE_T APIENTRY Htn11CalcPrivateSrvSize(D3D10DDI_HDEVICE hDev, const void *pDesc)
{
    (void)hDev; (void)pDesc;
    return sizeof(HTN11_SRV);
}

static void APIENTRY Htn11CreateSrv(
    D3D10DDI_HDEVICE hDev,
    const D3DWDDM2_0DDIARG_CREATESHADERRESOURCEVIEW *pDesc,
    D3D10DDI_HSHADERRESOURCEVIEW hSrv,
    D3D10DDI_HRTSHADERRESOURCEVIEW hRTSrv)
{
    (void)hDev; (void)hRTSrv;
    HTN11_SRV *srv = (HTN11_SRV *)hSrv.pDrvPrivate;
    if (!srv || !pDesc) return;
    memset(srv, 0, sizeof(*srv));
    srv->Magic           = HTN11_SRV_MAGIC;
    srv->pRes            = (HTN11_RESOURCE *)pDesc->hDrvResource.pDrvPrivate;
    srv->Format          = pDesc->Format;
    srv->Dimension       = pDesc->ResourceDimension;
    srv->MostDetailedMip = pDesc->Param0;
    srv->FirstArraySlice = pDesc->Param1;
    srv->MipLevels       = pDesc->Param2;
    srv->NumElements     = pDesc->Param1;
    srv->Flags           = pDesc->Param2;
}

static void APIENTRY Htn11DestroySrv(D3D10DDI_HDEVICE hDev, D3D10DDI_HSHADERRESOURCEVIEW hSrv)
{
    (void)hDev;
    HTN11_SRV *srv = (HTN11_SRV *)hSrv.pDrvPrivate;
    if (srv) srv->Magic = 0u;
}

static uint16_t Htn11FloatToF16(float fv)
{
    uint32_t x;
    memcpy(&x, &fv, sizeof(x));
    uint16_t s = (uint16_t)((x >> 16) & 0x8000u);
    int32_t  e = (int32_t)((x >> 23) & 0xFFu) - 127 + 15;
    uint32_t m = x & 0x7FFFFFu;
    if (e <= 0) return s;
    if (e >= 31) return (uint16_t)(s | 0x7C00u);
    return (uint16_t)(s | ((uint16_t)e << 10) | (uint16_t)(m >> 13));
}

static void Htn11FillSubresourceRect(
    HTN11_RESOURCE *res, uint32_t mip, uint32_t slice, uint32_t fmt,
    uint32_t x0, uint32_t y0, uint32_t x1, uint32_t y1,
    const float ColorRGBA[4])
{
    if (!res || !res->CpuPtr || !ColorRGBA) return;
    uint8_t *base = NULL;
    uint32_t subW = 0u, subH = 0u, subPitch = 0u;
    if (!Htn11GetSubresourceSliceView(res, mip, slice, fmt, &base, &subW, &subH, &subPitch)) return;
    if (x0 >= subW || y0 >= subH) return;
    if (x1 > subW) x1 = subW;
    if (y1 > subH) y1 = subH;
    if (x1 <= x0 || y1 <= y0) return;
    if (mip == 0u) Htn11MarkDirty(res, (int32_t)x0, (int32_t)y0, (int32_t)x1, (int32_t)y1);

    uint32_t effBpp = (Htn11IsPlanarYuvFormat(res->Format) && fmt != res->Format)
                          ? Htn11DxgiFormatBpp(fmt)
                          : res->Bpp;
    if (effBpp == 4u) {
        uint32_t px;
        if (fmt == 24u) { /* R10G10B10A2_UNORM */
            uint32_t r = (uint32_t)(ColorRGBA[0] <= 0.0f ? 0.0f : (ColorRGBA[0] >= 1.0f ? 1023.0f : ColorRGBA[0] * 1023.0f + 0.5f));
            uint32_t g = (uint32_t)(ColorRGBA[1] <= 0.0f ? 0.0f : (ColorRGBA[1] >= 1.0f ? 1023.0f : ColorRGBA[1] * 1023.0f + 0.5f));
            uint32_t b = (uint32_t)(ColorRGBA[2] <= 0.0f ? 0.0f : (ColorRGBA[2] >= 1.0f ? 1023.0f : ColorRGBA[2] * 1023.0f + 0.5f));
            uint32_t a = (uint32_t)(ColorRGBA[3] <= 0.0f ? 0.0f : (ColorRGBA[3] >= 1.0f ? 3.0f    : ColorRGBA[3] * 3.0f    + 0.5f));
            px = (a << 30) | (b << 20) | (g << 10) | r;
        } else if (fmt == 41u) { /* R32_FLOAT */
            memcpy(&px, &ColorRGBA[0], 4u);
        } else {
            px = Htn11PackColor(fmt, ColorRGBA);
        }
        if ((uint64_t)(x1 - x0) * (uint64_t)(y1 - y0) >= 16384ULL) {
            Htn11ParallelFill32(base, subPitch, x0, y0, x1, y1, px);
            return;
        }
        for (uint32_t y = y0; y < y1; y++) {
            uint32_t *row = (uint32_t *)(base + (size_t)y * subPitch);
            uint32_t x = x0;
#if defined(__aarch64__) && defined(__ARM_NEON)
            uint32x4_t vpx = vdupq_n_u32(px);
            for (; x + 16u <= x1; x += 16u) {
                vst1q_u32(row + x + 0u,  vpx);
                vst1q_u32(row + x + 4u,  vpx);
                vst1q_u32(row + x + 8u,  vpx);
                vst1q_u32(row + x + 12u, vpx);
            }
            for (; x + 4u <= x1; x += 4u) {
                vst1q_u32(row + x, vpx);
            }
#endif
            for (; x < x1; x++) row[x] = px;
        }
    } else if (effBpp == 1u) {
        uint8_t v = (fmt == 65u) ? Htn11FloatToU8(ColorRGBA[3]) : Htn11FloatToU8(ColorRGBA[0]);
        for (uint32_t y = y0; y < y1; y++) {
            uint8_t *row = base + (size_t)y * subPitch + x0;
            memset(row, v, x1 - x0);
        }
    } else if (effBpp == 2u) {
        uint16_t px = 0u;
        if (fmt == 49u) { /* R8G8_UNORM */
            px = (uint16_t)Htn11FloatToU8(ColorRGBA[0]) | ((uint16_t)Htn11FloatToU8(ColorRGBA[1]) << 8);
        } else if (fmt == 54u) { /* R16_FLOAT */
            px = Htn11FloatToF16(ColorRGBA[0]);
        } else if (fmt == 85u) { /* B5G6R5 */
            uint16_t r5 = (uint16_t)(Htn11FloatToU8(ColorRGBA[0]) >> 3);
            uint16_t g6 = (uint16_t)(Htn11FloatToU8(ColorRGBA[1]) >> 2);
            uint16_t b5 = (uint16_t)(Htn11FloatToU8(ColorRGBA[2]) >> 3);
            px = (uint16_t)((r5 << 11) | (g6 << 5) | b5);
        } else { /* R16_UNORM */
            float v = ColorRGBA[0] <= 0.0f ? 0.0f : (ColorRGBA[0] >= 1.0f ? 1.0f : ColorRGBA[0]);
            px = (uint16_t)(v * 65535.0f + 0.5f);
        }
        for (uint32_t y = y0; y < y1; y++) {
            uint16_t *row = (uint16_t *)(base + (size_t)y * subPitch);
            for (uint32_t x = x0; x < x1; x++) row[x] = px;
        }
    } else if (effBpp == 8u) {
        uint16_t px[4];
        if (fmt == 10u) { /* R16G16B16A16_FLOAT */
            for (int c = 0; c < 4; c++) px[c] = Htn11FloatToF16(ColorRGBA[c]);
        } else { /* R16G16B16A16_UNORM */
            for (int c = 0; c < 4; c++) {
                float v = ColorRGBA[c] <= 0.0f ? 0.0f : (ColorRGBA[c] >= 1.0f ? 1.0f : ColorRGBA[c]);
                px[c] = (uint16_t)(v * 65535.0f + 0.5f);
            }
        }
        for (uint32_t y = y0; y < y1; y++) {
            uint8_t *row = base + (size_t)y * subPitch + (size_t)x0 * 8u;
            for (uint32_t x = x0; x < x1; x++, row += 8u) memcpy(row, px, 8u);
        }
    } else if (effBpp == 16u) {
        for (uint32_t y = y0; y < y1; y++) {
            uint8_t *row = base + (size_t)y * subPitch + (size_t)x0 * 16u;
            for (uint32_t x = x0; x < x1; x++, row += 16u) memcpy(row, ColorRGBA, 16u);
        }
    }
}

static void APIENTRY Htn11ClearRenderTargetView(
    D3D10DDI_HDEVICE hDevice, D3D10DDI_HRENDERTARGETVIEW hRtv, float ColorRGBA[4])
{
    (void)hDevice;
    HTN11_RTV *rtv = (HTN11_RTV *)hRtv.pDrvPrivate;
    if (!rtv || rtv->Magic != HTN11_RTV_MAGIC || !rtv->pRes || !ColorRGBA) return;
    HTN11_RESOURCE *res = rtv->pRes;
    if (res->Magic != HTN11_RESOURCE_MAGIC || !res->CpuPtr) return;
    uint32_t fmt = rtv->Format ? rtv->Format : res->Format;
    uint32_t subW = res->Width, subH = res->Height;
    Htn11GetSubresourceSliceView(res, rtv->MipSlice, rtv->FirstArraySlice, fmt, NULL, &subW, &subH, NULL);
    Htn11FillSubresourceRect(res, rtv->MipSlice, rtv->FirstArraySlice, fmt, 0u, 0u, subW, subH, ColorRGBA);
}

static void APIENTRY Htn11ClearView(
    D3D10DDI_HDEVICE hDevice, uint32_t viewType, void *hView,
    const float Color[4], const RECT *pRect, uint32_t NumRects)
{
    (void)hDevice; (void)viewType;
    if (!hView || !Color) return;
    /* PFND3D11_1DDI_CLEARVIEW passes hView as pointer-to-handle (&D3D10DDI_HRENDERTARGETVIEW)
     * on Windows d3d11.dll (verified via qcdx11um850.dll disassembly); support both forms safely. */
    HTN11_RTV *rtv = (HTN11_RTV *)hView;
    if (rtv->Magic != HTN11_RTV_MAGIC) {
        void *inner = *(void **)hView;
        if (!inner) return;
        rtv = (HTN11_RTV *)inner;
    }
    if (rtv->Magic != HTN11_RTV_MAGIC || !rtv->pRes || rtv->pRes->Magic != HTN11_RESOURCE_MAGIC) return;
    HTN11_RESOURCE *res = rtv->pRes;
    uint32_t fmt = rtv->Format ? rtv->Format : res->Format;
    uint32_t subW = res->Width, subH = res->Height;
    Htn11GetSubresourceSlice(res, rtv->MipSlice, rtv->FirstArraySlice, NULL, &subW, &subH, NULL);
    if (!pRect || NumRects == 0u) {
        Htn11FillSubresourceRect(res, rtv->MipSlice, rtv->FirstArraySlice, fmt, 0u, 0u, subW, subH, Color);
    } else {
        for (uint32_t i = 0; i < NumRects; i++) {
            uint32_t x0 = (pRect[i].left > 0) ? (uint32_t)pRect[i].left : 0u;
            uint32_t y0 = (pRect[i].top  > 0) ? (uint32_t)pRect[i].top  : 0u;
            uint32_t x1 = (pRect[i].right  > 0) ? (uint32_t)pRect[i].right  : 0u;
            uint32_t y1 = (pRect[i].bottom > 0) ? (uint32_t)pRect[i].bottom : 0u;
            if (x1 > x0 && y1 > y0) {
                Htn11FillSubresourceRect(res, rtv->MipSlice, rtv->FirstArraySlice, fmt, x0, y0, x1, y1, Color);
            }
        }
    }
}

/* =========================================================================
 * Device DDI: Pipeline State Objects, State Binding & Shader-Driven Rasterizer
 * ========================================================================= */
static void APIENTRY Htn11SetRenderTargets(
    D3D10DDI_HDEVICE hDevice,
    const D3D10DDI_HRENDERTARGETVIEW *phRtv,
    uint32_t NumRTVs, uint32_t ClearSlots,
    D3D10DDI_HDEPTHSTENCILVIEW hDsv,
    const D3D11DDI_HUNORDEREDACCESSVIEW *phUav,
    const uint32_t *pUavInitialCounts,
    uint32_t UavStart, uint32_t NumUavs,
    uint32_t UavRangeStart, uint32_t UavRangeSize)
{
    (void)hDsv; (void)phUav; (void)pUavInitialCounts;
    (void)UavStart; (void)NumUavs; (void)UavRangeStart; (void)UavRangeSize;
    HTN11_DEVICE *dev = (HTN11_DEVICE *)hDevice.pDrvPrivate;
    if (!dev) return;

    if (NumRTVs > 8u) NumRTVs = 8u;
    for (uint32_t i = 0; i < NumRTVs; i++) {
        dev->BoundRtv[i] = phRtv ? (HTN11_RTV *)phRtv[i].pDrvPrivate : NULL;
    }
    for (uint32_t i = NumRTVs; i < NumRTVs + ClearSlots && i < 8u; i++) {
        dev->BoundRtv[i] = NULL;
    }
    dev->NumRtv = NumRTVs;
}

static void APIENTRY Htn11VsSetConstantBuffers(
    D3D10DDI_HDEVICE hDevice, uint32_t StartSlot, uint32_t NumBuffers,
    const D3D10DDI_HRESOURCE *phBuffers,
    const uint32_t *pFirstConstant, const uint32_t *pNumConstants)
{
    HTN11_DEVICE *dev = (HTN11_DEVICE *)hDevice.pDrvPrivate;
    if (!dev) return;
    for (uint32_t i = 0; i < NumBuffers && (StartSlot + i) < 14u; i++) {
        uint32_t s = StartSlot + i;
        dev->BoundVsCb[s] = phBuffers ? (HTN11_RESOURCE *)phBuffers[i].pDrvPrivate : NULL;
        dev->VsCbFirst[s] = pFirstConstant ? pFirstConstant[i] : 0u;
        dev->VsCbNum[s]   = pNumConstants  ? pNumConstants[i]  : 0u;
    }
}

static void APIENTRY Htn11PsSetConstantBuffers(
    D3D10DDI_HDEVICE hDevice, uint32_t StartSlot, uint32_t NumBuffers,
    const D3D10DDI_HRESOURCE *phBuffers,
    const uint32_t *pFirstConstant, const uint32_t *pNumConstants)
{
    HTN11_DEVICE *dev = (HTN11_DEVICE *)hDevice.pDrvPrivate;
    if (!dev) return;
    for (uint32_t i = 0; i < NumBuffers && (StartSlot + i) < 14u; i++) {
        uint32_t s = StartSlot + i;
        dev->BoundPsCb[s] = phBuffers ? (HTN11_RESOURCE *)phBuffers[i].pDrvPrivate : NULL;
        dev->PsCbFirst[s] = pFirstConstant ? pFirstConstant[i] : 0u;
        dev->PsCbNum[s]   = pNumConstants  ? pNumConstants[i]  : 0u;
    }
}

static void APIENTRY Htn11PsSetShaderResources(
    D3D10DDI_HDEVICE hDevice, uint32_t Offset, uint32_t NumViews,
    const D3D10DDI_HSHADERRESOURCEVIEW *phSrvs)
{
    HTN11_DEVICE *dev = (HTN11_DEVICE *)hDevice.pDrvPrivate;
    if (!dev) return;
    for (uint32_t i = 0; i < NumViews && (Offset + i) < 16u; i++) {
        dev->BoundPsSrv[Offset + i] = phSrvs ? (HTN11_SRV *)phSrvs[i].pDrvPrivate : NULL;
    }
}

static void APIENTRY Htn11VsSetShaderResources(
    D3D10DDI_HDEVICE hDevice, uint32_t Offset, uint32_t NumViews,
    const D3D10DDI_HSHADERRESOURCEVIEW *phSrvs)
{
    HTN11_DEVICE *dev = (HTN11_DEVICE *)hDevice.pDrvPrivate;
    if (!dev) return;
    for (uint32_t i = 0; i < NumViews && (Offset + i) < 16u; i++) {
        dev->BoundVsSrv[Offset + i] = phSrvs ? (HTN11_SRV *)phSrvs[i].pDrvPrivate : NULL;
    }
}

static void APIENTRY Htn11PsSetSamplers(
    D3D10DDI_HDEVICE hDevice, uint32_t Offset, uint32_t NumSamplers,
    const D3D10DDI_HSAMPLER *phSamplers)
{
    HTN11_DEVICE *dev = (HTN11_DEVICE *)hDevice.pDrvPrivate;
    if (!dev) return;
    for (uint32_t i = 0; i < NumSamplers && (Offset + i) < 16u; i++) {
        dev->BoundPsSamplers[Offset + i] = phSamplers ? (HTN11_SAMPLER *)phSamplers[i].pDrvPrivate : NULL;
    }
}

static void APIENTRY Htn11VsSetSamplers(
    D3D10DDI_HDEVICE hDevice, uint32_t Offset, uint32_t NumSamplers,
    const D3D10DDI_HSAMPLER *phSamplers)
{
    HTN11_DEVICE *dev = (HTN11_DEVICE *)hDevice.pDrvPrivate;
    if (!dev) return;
    for (uint32_t i = 0; i < NumSamplers && (Offset + i) < 16u; i++) {
        dev->BoundVsSamplers[Offset + i] = phSamplers ? (HTN11_SAMPLER *)phSamplers[i].pDrvPrivate : NULL;
    }
}

static void APIENTRY Htn11PsSetShader(D3D10DDI_HDEVICE hDevice, D3D10DDI_HSHADER hShader)
{
    HTN11_DEVICE *dev = (HTN11_DEVICE *)hDevice.pDrvPrivate;
    if (dev) dev->BoundPs = (HTN11_SHADER *)hShader.pDrvPrivate;
}

static void APIENTRY Htn11VsSetShader(D3D10DDI_HDEVICE hDevice, D3D10DDI_HSHADER hShader)
{
    HTN11_DEVICE *dev = (HTN11_DEVICE *)hDevice.pDrvPrivate;
    if (dev) dev->BoundVs = (HTN11_SHADER *)hShader.pDrvPrivate;
}

static void APIENTRY Htn11PsSetShaderWithIfaces(
    D3D10DDI_HDEVICE hDevice, D3D10DDI_HSHADER hShader,
    uint32_t NumClassInstances, const uint32_t *pIfaces, const void *pPointerData)
{
    (void)NumClassInstances; (void)pIfaces; (void)pPointerData;
    Htn11PsSetShader(hDevice, hShader);
}

static void APIENTRY Htn11VsSetShaderWithIfaces(
    D3D10DDI_HDEVICE hDevice, D3D10DDI_HSHADER hShader,
    uint32_t NumClassInstances, const uint32_t *pIfaces, const void *pPointerData)
{
    (void)NumClassInstances; (void)pIfaces; (void)pPointerData;
    Htn11VsSetShader(hDevice, hShader);
}

static void APIENTRY Htn11IaSetInputLayout(D3D10DDI_HDEVICE hDevice, D3D10DDI_HELEMENTLAYOUT hLayout)
{
    HTN11_DEVICE *dev = (HTN11_DEVICE *)hDevice.pDrvPrivate;
    if (dev) dev->BoundLayout = (HTN11_INPUT_LAYOUT *)hLayout.pDrvPrivate;
}

static void APIENTRY Htn11SetViewports(
    D3D10DDI_HDEVICE hDevice, uint32_t NumViewports, uint32_t ClearViewports,
    const D3D10_DDI_VIEWPORT *pViewports)
{
    (void)ClearViewports;
    HTN11_DEVICE *dev = (HTN11_DEVICE *)hDevice.pDrvPrivate;
    if (!dev) return;
    if (NumViewports > 16u) NumViewports = 16u;
    if (pViewports && NumViewports > 0u) {
        memcpy(dev->Viewports, pViewports, sizeof(D3D10_DDI_VIEWPORT) * NumViewports);
    }
    dev->NumViewports = NumViewports;
}

static void APIENTRY Htn11SetScissorRects(
    D3D10DDI_HDEVICE hDevice, uint32_t NumRects, uint32_t ClearRects, const RECT *pRects)
{
    (void)ClearRects;
    HTN11_DEVICE *dev = (HTN11_DEVICE *)hDevice.pDrvPrivate;
    if (!dev) return;
    if (NumRects > 16u) NumRects = 16u;
    if (pRects && NumRects > 0u) {
        memcpy(dev->Scissors, pRects, sizeof(RECT) * NumRects);
    }
    dev->NumScissors = NumRects;
}

static void APIENTRY Htn11IaSetVertexBuffers(
    D3D10DDI_HDEVICE hDevice, uint32_t StartSlot, uint32_t NumBuffers,
    const D3D10DDI_HRESOURCE *phBuffers, const uint32_t *pStrides, const uint32_t *pOffsets)
{
    HTN11_DEVICE *dev = (HTN11_DEVICE *)hDevice.pDrvPrivate;
    if (!dev) return;
    for (uint32_t i = 0; i < NumBuffers && (StartSlot + i) < 16u; i++) {
        dev->BoundVb[StartSlot + i]  = phBuffers ? (HTN11_RESOURCE *)phBuffers[i].pDrvPrivate : NULL;
        dev->VbStride[StartSlot + i] = pStrides  ? pStrides[i] : 0u;
        dev->VbOffset[StartSlot + i] = pOffsets  ? pOffsets[i] : 0u;
    }
}

static void APIENTRY Htn11IaSetIndexBuffer(
    D3D10DDI_HDEVICE hDevice, D3D10DDI_HRESOURCE hBuffer, uint32_t Format, uint32_t Offset)
{
    HTN11_DEVICE *dev = (HTN11_DEVICE *)hDevice.pDrvPrivate;
    if (!dev) return;
    dev->BoundIb  = (HTN11_RESOURCE *)hBuffer.pDrvPrivate;
    dev->IbFormat = Format;
    dev->IbOffset = Offset;
}

static void APIENTRY Htn11IaSetTopology(D3D10DDI_HDEVICE hDevice, uint32_t Topology)
{
    HTN11_DEVICE *dev = (HTN11_DEVICE *)hDevice.pDrvPrivate;
    if (dev) dev->Topology = Topology;
}

/* Input Layout */
static SIZE_T APIENTRY Htn11CalcPrivateElementLayoutSize(
    D3D10DDI_HDEVICE hDev, const D3D10DDIARG_CREATEELEMENTLAYOUT *pDesc)
{
    (void)hDev; (void)pDesc;
    return sizeof(HTN11_INPUT_LAYOUT);
}

static void APIENTRY Htn11CreateElementLayout(
    D3D10DDI_HDEVICE hDev, const D3D10DDIARG_CREATEELEMENTLAYOUT *pDesc,
    D3D10DDI_HELEMENTLAYOUT hLayout, D3D10DDI_HRTELEMENTLAYOUT hRTLayout)
{
    (void)hDev; (void)hRTLayout;
    HTN11_INPUT_LAYOUT *il = (HTN11_INPUT_LAYOUT *)hLayout.pDrvPrivate;
    if (!il) return;
    memset(il, 0, sizeof(*il));
    il->Magic = HTN11_LAYOUT_MAGIC;
    if (pDesc && pDesc->pVertexElements && pDesc->NumElements > 0u) {
        uint32_t n = pDesc->NumElements > 32u ? 32u : pDesc->NumElements;
        il->NumElements = n;
        memcpy(il->Elements, pDesc->pVertexElements, sizeof(D3D10DDIARG_INPUT_ELEMENT_DESC) * n);
    }
}

static void APIENTRY Htn11DestroyElementLayout(D3D10DDI_HDEVICE hDev, D3D10DDI_HELEMENTLAYOUT hLayout)
{
    (void)hDev;
    HTN11_INPUT_LAYOUT *il = (HTN11_INPUT_LAYOUT *)hLayout.pDrvPrivate;
    if (il) il->Magic = 0u;
}

/* Blend State */
static SIZE_T APIENTRY Htn11CalcPrivateBlendStateSize(D3D10DDI_HDEVICE hDev, const D3D11_1_DDI_BLEND_DESC *pDesc)
{
    (void)hDev; (void)pDesc;
    return sizeof(HTN11_BLEND_STATE);
}

static void APIENTRY Htn11CreateBlendState(
    D3D10DDI_HDEVICE hDev, const D3D11_1_DDI_BLEND_DESC *pDesc,
    D3D10DDI_HBLENDSTATE hState, D3D10DDI_HRTBLENDSTATE hRTState)
{
    (void)hDev; (void)hRTState;
    HTN11_BLEND_STATE *bs = (HTN11_BLEND_STATE *)hState.pDrvPrivate;
    if (!bs) return;
    memset(bs, 0, sizeof(*bs));
    bs->Magic = HTN11_BLEND_MAGIC;
    if (pDesc) {
        const D3D11_1_DDI_RENDER_TARGET_BLEND_DESC *rt = &pDesc->RenderTarget[0];
        bs->BlendEnable    = rt->BlendEnable ? 1u : 0u;
        bs->SrcBlend       = (uint8_t)rt->SrcBlend;
        bs->DestBlend      = (uint8_t)rt->DestBlend;
        bs->BlendOp        = (uint8_t)rt->BlendOp;
        bs->SrcBlendAlpha  = (uint8_t)rt->SrcBlendAlpha;
        bs->DestBlendAlpha = (uint8_t)rt->DestBlendAlpha;
        bs->BlendOpAlpha   = (uint8_t)rt->BlendOpAlpha;
        bs->WriteMask      = rt->RenderTargetWriteMask;
    } else {
        bs->WriteMask      = 0xFu;
    }
}

static void APIENTRY Htn11DestroyBlendState(D3D10DDI_HDEVICE hDev, D3D10DDI_HBLENDSTATE hState)
{
    (void)hDev;
    HTN11_BLEND_STATE *bs = (HTN11_BLEND_STATE *)hState.pDrvPrivate;
    if (bs) bs->Magic = 0u;
}

static void APIENTRY Htn11SetBlendState(
    D3D10DDI_HDEVICE hDev, D3D10DDI_HBLENDSTATE hState, const float BlendFactor[4], uint32_t SampleMask)
{
    (void)SampleMask;
    HTN11_DEVICE *dev = (HTN11_DEVICE *)hDev.pDrvPrivate;
    if (!dev) return;
    dev->pBlendState = (HTN11_BLEND_STATE *)hState.pDrvPrivate;
    if (BlendFactor) {
        dev->BlendFactor[0] = BlendFactor[0];
        dev->BlendFactor[1] = BlendFactor[1];
        dev->BlendFactor[2] = BlendFactor[2];
        dev->BlendFactor[3] = BlendFactor[3];
    }
}

/* Rasterizer State */
static SIZE_T APIENTRY Htn11CalcPrivateRasterizerStateSize(
    D3D10DDI_HDEVICE hDev, const D3D11_1_DDI_RASTERIZER_DESC *pDesc)
{
    (void)hDev; (void)pDesc;
    return sizeof(HTN11_RASTERIZER_STATE);
}

static void APIENTRY Htn11CreateRasterizerState(
    D3D10DDI_HDEVICE hDev, const D3D11_1_DDI_RASTERIZER_DESC *pDesc,
    D3D10DDI_HRASTERIZERSTATE hState, D3D10DDI_HRTRASTERIZERSTATE hRTState)
{
    (void)hDev; (void)hRTState;
    HTN11_RASTERIZER_STATE *rs = (HTN11_RASTERIZER_STATE *)hState.pDrvPrivate;
    if (!rs) return;
    memset(rs, 0, sizeof(*rs));
    rs->Magic = HTN11_RAST_MAGIC;
    if (pDesc) {
        rs->CullMode      = (uint8_t)pDesc->CullMode;
        rs->FrontCCW      = pDesc->FrontCounterClockwise ? 1u : 0u;
        rs->ScissorEnable = pDesc->ScissorEnable ? 1u : 0u;
    } else {
        rs->CullMode      = 3u; /* BACK */
    }
}

static void APIENTRY Htn11DestroyRasterizerState(D3D10DDI_HDEVICE hDev, D3D10DDI_HRASTERIZERSTATE hState)
{
    (void)hDev;
    HTN11_RASTERIZER_STATE *rs = (HTN11_RASTERIZER_STATE *)hState.pDrvPrivate;
    if (rs) rs->Magic = 0u;
}

static void APIENTRY Htn11SetRasterizerState(D3D10DDI_HDEVICE hDev, D3D10DDI_HRASTERIZERSTATE hState)
{
    HTN11_DEVICE *dev = (HTN11_DEVICE *)hDev.pDrvPrivate;
    if (dev) dev->pRastState = (HTN11_RASTERIZER_STATE *)hState.pDrvPrivate;
}

/* Shaders (VS / PS) */
static SIZE_T APIENTRY Htn11CalcPrivateShaderSize(
    D3D10DDI_HDEVICE hDev, const uint32_t *pCode, const D3D10DDIARG_STAGE_IO_SIGNATURES *pSigs)
{
    (void)hDev; (void)pCode; (void)pSigs;
    return sizeof(HTN11_SHADER);
}

static void APIENTRY Htn11CreateVertexShader(
    D3D10DDI_HDEVICE hDev, const uint32_t *pCode,
    D3D10DDI_HSHADER hShader, D3D10DDI_HRTSHADER hRTShader,
    const D3D10DDIARG_STAGE_IO_SIGNATURES *pSigs)
{
    (void)hDev; (void)hRTShader;
    HTN11_SHADER *sh = (HTN11_SHADER *)hShader.pDrvPrivate;
    if (!sh) return;
    memset(sh, 0, sizeof(*sh));
    sh->Magic = HTN11_SHADER_MAGIC;
    sh->Stage = 1u; /* VS */
    Htn11ParseShaderBytecode(sh, pCode, pSigs);
}

static void APIENTRY Htn11CreatePixelShader(
    D3D10DDI_HDEVICE hDev, const uint32_t *pCode,
    D3D10DDI_HSHADER hShader, D3D10DDI_HRTSHADER hRTShader,
    const D3D10DDIARG_STAGE_IO_SIGNATURES *pSigs)
{
    (void)hRTShader;
    HTN11_DEVICE *dev = (HTN11_DEVICE *)hDev.pDrvPrivate;
    HTN11_SHADER *sh = (HTN11_SHADER *)hShader.pDrvPrivate;
    if (!sh) return;
    memset(sh, 0, sizeof(*sh));
    sh->Magic = HTN11_SHADER_MAGIC;
    sh->Stage = 0u; /* PS */
    Htn11ParseShaderBytecode(sh, pCode, pSigs);
    if (dev && dev->Magic == HTN11_DEVICE_MAGIC && sh->JitCode) {
        InterlockedIncrement(&dev->JitCompCnt);
    }
}

static void APIENTRY Htn11DestroyShader(D3D10DDI_HDEVICE hDev, D3D10DDI_HSHADER hShader)
{
    (void)hDev;
    HTN11_SHADER *sh = (HTN11_SHADER *)hShader.pDrvPrivate;
    if (!sh || sh->Magic != HTN11_SHADER_MAGIC) return;
    Htn11FreeShaderIR(sh);
    if (sh->Code)    { free(sh->Code);    sh->Code    = NULL; }
    if (sh->IcbData) { free(sh->IcbData); sh->IcbData = NULL; }
    sh->Magic = 0u;
}

/* Samplers */
static SIZE_T APIENTRY Htn11CalcPrivateSamplerSize(
    D3D10DDI_HDEVICE hDev, const D3D10_DDI_SAMPLER_DESC *pDesc)
{
    (void)hDev; (void)pDesc;
    return sizeof(HTN11_SAMPLER);
}

static void APIENTRY Htn11CreateSampler(
    D3D10DDI_HDEVICE hDev, const D3D10_DDI_SAMPLER_DESC *pDesc,
    D3D10DDI_HSAMPLER hSampler, D3D10DDI_HRTSAMPLER hRTSampler)
{
    (void)hDev; (void)hRTSampler;
    HTN11_SAMPLER *smp = (HTN11_SAMPLER *)hSampler.pDrvPrivate;
    if (!smp) return;
    memset(smp, 0, sizeof(*smp));
    smp->Magic = HTN11_SAMPLER_MAGIC;
    if (pDesc) {
        smp->Filter   = pDesc->Filter;
        smp->AddressU = pDesc->AddressU;
        smp->AddressV = pDesc->AddressV;
        memcpy(smp->BorderColor, pDesc->BorderColor, sizeof(smp->BorderColor));
    } else {
        smp->AddressU = 3u; /* CLAMP */
        smp->AddressV = 3u;
    }
}

static void APIENTRY Htn11DestroySampler(D3D10DDI_HDEVICE hDev, D3D10DDI_HSAMPLER hSampler)
{
    (void)hDev;
    HTN11_SAMPLER *smp = (HTN11_SAMPLER *)hSampler.pDrvPrivate;
    if (smp) smp->Magic = 0u;
}

static inline void Htn11NotifyBoostIfIdle(HTN11_DEVICE *dev)
{
    if (!dev || !dev->pAdapter) return;
    uint64_t now = GetTickCount64();
    if (dev->LastBoostTick64 != 0ULL && (now - dev->LastBoostTick64) < 300ULL) return;
    dev->LastBoostTick64 = now;
    HAOTIAN_GPU_ESC_HDR req;
    req.Magic    = HAOTIAN_GPU_ESC_MAGIC;
    req.Op       = HAOTIAN_ESC_BOOST_HINT;
    req.Status   = 0u;
    req.Reserved = 0u;
    (void)Htn11InvokeEscape(dev, &req, sizeof(req));
}

static void Htn11DispatchDraw(
    HTN11_DEVICE *dev, int indexed, uint32_t count,
    uint32_t startLoc, int32_t baseVertex,
    uint32_t instanceCount, uint32_t startInstance)
{
    if (!dev || dev->Magic != HTN11_DEVICE_MAGIC) return;
    Htn11NotifyBoostIfIdle(dev);
    dev->DrawCnt++;
    Htn11SwRastDraw(dev, indexed, count, startLoc, baseVertex, instanceCount, startInstance);
}

static void APIENTRY Htn11Draw(D3D10DDI_HDEVICE hDev, uint32_t VertexCount, uint32_t StartVertex)
{
    Htn11DispatchDraw((HTN11_DEVICE *)hDev.pDrvPrivate, 0, VertexCount, StartVertex, 0, 1u, 0u);
}

static void APIENTRY Htn11DrawIndexed(
    D3D10DDI_HDEVICE hDev, uint32_t IndexCount, uint32_t StartIndex, int32_t BaseVertex)
{
    Htn11DispatchDraw((HTN11_DEVICE *)hDev.pDrvPrivate, 1, IndexCount, StartIndex, BaseVertex, 1u, 0u);
}

static void APIENTRY Htn11DrawInstanced(
    D3D10DDI_HDEVICE hDev, uint32_t Vpc, uint32_t Ic, uint32_t Svl, uint32_t Sil)
{
    Htn11DispatchDraw((HTN11_DEVICE *)hDev.pDrvPrivate, 0, Vpc, Svl, 0, Ic, Sil);
}

static void APIENTRY Htn11DrawIndexedInstanced(
    D3D10DDI_HDEVICE hDev, uint32_t Ipc, uint32_t Ic, uint32_t Sil, int32_t Bvl, uint32_t Sinst)
{
    Htn11DispatchDraw((HTN11_DEVICE *)hDev.pDrvPrivate, 1, Ipc, Sil, Bvl, Ic, Sinst);
}

/* =========================================================================
 * Device DDI: Queries & Capability Checks
 * ========================================================================= */
static SIZE_T APIENTRY Htn11CalcPrivateQuerySize(D3D10DDI_HDEVICE hDev, const void *pDesc)
{
    (void)hDev; (void)pDesc;
    return sizeof(HTN11_QUERY);
}

static void APIENTRY Htn11CreateQuery(
    D3D10DDI_HDEVICE hDev, const D3D10DDIARG_CREATEQUERY *pDesc,
    D3D10DDI_HQUERY hQuery, D3D10DDI_HRTQUERY hRTQuery)
{
    (void)hDev; (void)hRTQuery;
    HTN11_QUERY *q = (HTN11_QUERY *)hQuery.pDrvPrivate;
    if (!q) return;
    q->Magic     = HTN11_QUERY_MAGIC;
    q->QueryType = pDesc ? pDesc->Query : 0u;
    q->Completed = 1u;
}

static void APIENTRY Htn11DestroyQuery(D3D10DDI_HDEVICE hDev, D3D10DDI_HQUERY hQuery)
{
    (void)hDev;
    HTN11_QUERY *q = (HTN11_QUERY *)hQuery.pDrvPrivate;
    if (q) q->Magic = 0u;
}

static void APIENTRY Htn11QueryBegin(D3D10DDI_HDEVICE hDev, D3D10DDI_HQUERY hQuery)
{
    (void)hDev;
    HTN11_QUERY *q = (HTN11_QUERY *)hQuery.pDrvPrivate;
    if (q && q->Magic == HTN11_QUERY_MAGIC) q->Completed = 0u;
}

static void APIENTRY Htn11QueryEnd(D3D10DDI_HDEVICE hDev, D3D10DDI_HQUERY hQuery)
{
    (void)hDev;
    HTN11_QUERY *q = (HTN11_QUERY *)hQuery.pDrvPrivate;
    if (q && q->Magic == HTN11_QUERY_MAGIC) q->Completed = 1u;
}

static void APIENTRY Htn11QueryGetData(
    D3D10DDI_HDEVICE hDev, D3D10DDI_HQUERY hQuery, void *pData, uint32_t DataSize, uint32_t Flags)
{
    (void)hDev; (void)Flags;
    HTN11_QUERY *q = (HTN11_QUERY *)hQuery.pDrvPrivate;
    if (!pData || DataSize == 0u) return;
    memset(pData, 0, DataSize);
    /* D3D10DDI_QUERY_EVENT (0) returns BOOL = TRUE when GPU work has completed */
    if (q && q->Magic == HTN11_QUERY_MAGIC && q->QueryType == 0u && DataSize >= sizeof(BOOL)) {
        *(BOOL *)pData = TRUE;
    } else if (q && q->Magic == HTN11_QUERY_MAGIC && q->QueryType == 3u && DataSize >= 16u) {
        /* D3D10DDI_QUERY_TIMESTAMPDISJOINT: { UINT64 Frequency; BOOL Disjoint; } */
        *(uint64_t *)pData = 19200000ULL;
    }
}

/* Exact FL 11_1 MSAA-capable format predicate verified against d3d11.dll (0x1803b5160 / 0x1803aecb0).
 * Every typeless parent and every MSAA-allowed typed child in the same family MUST agree on quality levels;
 * every non-MSAA format (BC/ASTC, R32G32B32, R32_FLOAT_X8X24, X32_G8X24, R24_X8, X24_G8, A8, XR_BIAS, YUV)
 * MUST have MULTISAMPLE_RENDERTARGET (0x8) cleared and return 0 quality levels for SampleCount >= 2. */
static int Htn11FormatSupportsMsaa(uint32_t Format)
{
    switch (Format) {
    /* 14 MSAA-capable typeless parents (d3d11.dll 0x1803b5160) */
    case 1: case 9: case 15: case 19: case 23: case 27: case 33:
    case 39: case 44: case 48: case 53: case 60: case 90: case 92:
    /* All MSAA-allowed typed children of those 14 families (d3d11.dll 0x1803aecb0) */
    case 2: case 3: case 4:                         /* R32G32B32A32 FLOAT/UINT/SINT */
    case 10: case 11: case 12: case 13: case 14:    /* R16G16B16A16 FLOAT/UNORM/UINT/SNORM/SINT */
    case 16: case 17: case 18:                      /* R32G32 FLOAT/UINT/SINT */
    case 20:                                        /* D32_FLOAT_S8X24_UINT (21,22 disallowed) */
    case 24: case 25:                               /* R10G10B10A2 UNORM/UINT (89 disallowed) */
    case 28: case 29: case 30: case 31: case 32:    /* R8G8B8A8 UNORM/SRGB/UINT/SNORM/SINT */
    case 34: case 35: case 36: case 37: case 38:    /* R16G16 FLOAT/UNORM/UINT/SNORM/SINT */
    case 40: case 41: case 42: case 43:             /* D32_FLOAT + R32 FLOAT/UINT/SINT */
    case 45:                                        /* D24_UNORM_S8_UINT (46,47 disallowed) */
    case 49: case 50: case 51: case 52:             /* R8G8 UNORM/UINT/SNORM/SINT */
    case 54: case 55: case 56: case 57: case 58: case 59: /* R16 FLOAT/D16/UNORM/UINT/SNORM/SINT */
    case 61: case 62: case 63: case 64:             /* R8 UNORM/UINT/SNORM/SINT */
    case 87: case 91:                               /* B8G8R8A8 UNORM/SRGB */
    case 88: case 93:                               /* B8G8R8X8 UNORM/SRGB */
    /* Standalone MSAA-capable color formats */
    case 26: case 85: case 86: case 115:            /* R11G11B10F / B5G6R5 / B5G5R5A1 / B4G4R4A4 */
        return 1;
    default:
        return 0;
    }
}

static int Htn11VpFormatSupported(uint32_t fmt, int isOutput);

static void APIENTRY Htn11CheckFormatSupport(
    D3D10DDI_HDEVICE hDev, uint32_t Format, uint32_t *pFormatCaps)
{
    (void)hDev;
    if (!pFormatCaps) return;
    if (Format == 0u) {
        *pFormatCaps = 0u;
        return;
    }
    if (Format == 89u) { /* DXGI_FORMAT_R10G10B10_XR_BIAS_A2_UNORM */
        *pFormatCaps = 0x80000000u; /* D3D10_DDI_FORMAT_SUPPORT_NOT_SUPPORTED */
        return;
    }
    switch (Format) {
    /* Full color RT + blend + MSAA + UAV + vertex buffer formats */
    case 87: case 28: case 24: case 26:             /* B8G8R8A8 / R8G8B8A8 / R10G10B10A2 / R11G11B10F */
    case 2: case 10: case 11: case 16:              /* R32G32B32A32F / R16G16B16A16F/UNORM / R32G32F */
    case 34: case 35: case 41: case 49:             /* R16G16 / R32F / R8G8 */
    case 54: case 56: case 61:                      /* R16F / R16_UNORM / R8_UNORM */
        *pFormatCaps = D3D10_DDI_FORMAT_SUPPORT_SHADER_SAMPLE |
                       D3D10_DDI_FORMAT_SUPPORT_RENDERTARGET |
                       D3D10_DDI_FORMAT_SUPPORT_BLENDABLE |
                       D3D10_DDI_FORMAT_SUPPORT_MULTISAMPLE_RENDERTARGET |
                       D3D10_DDI_FORMAT_SUPPORT_MULTISAMPLE_LOAD |
                       D3D11_1DDI_FORMAT_SUPPORT_VERTEX_BUFFER |
                       D3D11_1DDI_FORMAT_SUPPORT_UAV_WRITES;
        break;
    /* SNORM / sRGB / B8G8R8X8 / 16-bit packed color MSAA RT + blendable */
    case 13: case 31: case 37: case 51: case 58: case 63: /* SNORM siblings */
    case 88: case 91: case 93: case 29:             /* B8G8R8X8 / sRGB */
    case 85: case 86: case 115:                     /* B5G6R5 / B5G5R5A1 / B4G4R4A4 */
        *pFormatCaps = D3D10_DDI_FORMAT_SUPPORT_SHADER_SAMPLE |
                       D3D10_DDI_FORMAT_SUPPORT_RENDERTARGET |
                       D3D10_DDI_FORMAT_SUPPORT_BLENDABLE |
                       D3D10_DDI_FORMAT_SUPPORT_MULTISAMPLE_RENDERTARGET |
                       D3D10_DDI_FORMAT_SUPPORT_MULTISAMPLE_LOAD |
                       D3D11_1DDI_FORMAT_SUPPORT_VERTEX_BUFFER;
        break;
    /* Integer (UINT/SINT) typed siblings in MSAA families: MUST set 0x8 (MULTISAMPLE_RENDERTARGET)
     * to match sibling UNORM/FLOAT formats per d3d11.dll @ 0x18003fb18..0x18003fb30! */
    case 3: case 4: case 12: case 14: case 17: case 18:
    case 25: case 30: case 32: case 36: case 38:
    case 42: case 43: case 50: case 52: case 57: case 59:
    case 62: case 64:
        *pFormatCaps = D3D10_DDI_FORMAT_SUPPORT_SHADER_SAMPLE |
                       D3D10_DDI_FORMAT_SUPPORT_RENDERTARGET |
                       D3D10_DDI_FORMAT_SUPPORT_MULTISAMPLE_RENDERTARGET |
                       D3D10_DDI_FORMAT_SUPPORT_MULTISAMPLE_LOAD |
                       D3D11_1DDI_FORMAT_SUPPORT_VERTEX_BUFFER |
                       D3D11_1DDI_FORMAT_SUPPORT_UAV_WRITES;
        break;
    /* MSAA-capable Depth/Stencil formats (20, 40, 45, 55): MUST set 0x8 so 40 matches R32 & 55 matches R16 */
    case 20: case 40: case 45: case 55:
        *pFormatCaps = D3D10_DDI_FORMAT_SUPPORT_SHADER_SAMPLE |
                       D3D10_DDI_FORMAT_SUPPORT_MULTISAMPLE_RENDERTARGET |
                       D3D10_DDI_FORMAT_SUPPORT_MULTISAMPLE_LOAD;
        break;
    /* Depth/Stencil SRV views (21, 22, 46, 47): d3d11.dll explicitly forbids 0x8 on these! */
    case 21: case 22: case 46: case 47:
        *pFormatCaps = D3D10_DDI_FORMAT_SUPPORT_SHADER_SAMPLE |
                       D3D10_DDI_FORMAT_SUPPORT_MULTISAMPLE_LOAD;
        break;
    /* A8_UNORM (65): blendable RT, NOT MSAA */
    case 65:
        *pFormatCaps = D3D10_DDI_FORMAT_SUPPORT_SHADER_SAMPLE |
                       D3D10_DDI_FORMAT_SUPPORT_RENDERTARGET |
                       D3D10_DDI_FORMAT_SUPPORT_BLENDABLE;
        break;
    /* Typeless parent formats (NEVER set 0x8 on compressed/typeless parents!) */
    case 1: case 5: case 9: case 15: case 19: case 23: case 27:
    case 33: case 39: case 44: case 48: case 53: case 60:
    case 90: case 92:
        *pFormatCaps = D3D10_DDI_FORMAT_SUPPORT_SHADER_SAMPLE |
                       D3D11_1DDI_FORMAT_SUPPORT_VERTEX_BUFFER;
        break;
    /* BC1..BC7 compressed formats (NO MSAA!) */
    case 70: case 71: case 72: case 73: case 74: case 75:
    case 76: case 77: case 78: case 79: case 80: case 81:
    case 82: case 83: case 84: case 94: case 95: case 96:
    case 97: case 98: case 99:
        *pFormatCaps = D3D10_DDI_FORMAT_SUPPORT_SHADER_SAMPLE;
        break;
    /* Video YUV formats (NO MSAA; no HW decoder profiles -> omit DECODER_OUTPUT so MF uses ARM64 SW MFTs) */
    case 100: case 103: case 104: case 107: /* AYUV / NV12 / P010 / YUY2 */
        *pFormatCaps = D3D10_DDI_FORMAT_SUPPORT_SHADER_SAMPLE;
        break;
    default:
        *pFormatCaps = D3D10_DDI_FORMAT_SUPPORT_SHADER_SAMPLE |
                       D3D11_1DDI_FORMAT_SUPPORT_VERTEX_BUFFER;
        break;
    }
    /* Keep CheckFormatSupport strictly aligned with VideoProcessor format caps */
    if (Htn11VpFormatSupported(Format, 0)) *pFormatCaps |= D3D11_1DDI_FORMAT_SUPPORT_VIDEO_PROCESSOR_INPUT;
    if (Htn11VpFormatSupported(Format, 1)) *pFormatCaps |= D3D11_1DDI_FORMAT_SUPPORT_VIDEO_PROCESSOR_OUTPUT;
}

static void APIENTRY Htn11CheckMsaaWddm13(
    D3D10DDI_HDEVICE hDev, uint32_t Format, uint32_t SampleCount, uint32_t Flags, uint32_t *pLevels)
{
    (void)hDev; (void)Flags;
    if (!pLevels) return;
    if (SampleCount == 1u) {
        *pLevels = (Format != 0u && Format != 89u) ? 1u : 0u;
    } else if (SampleCount == 4u && Htn11FormatSupportsMsaa(Format)) {
        *pLevels = 1u;
    } else {
        *pLevels = 0u;
    }
}

static void APIENTRY Htn11CheckMsaa11_1(
    D3D10DDI_HDEVICE hDev, uint32_t Format, uint32_t SampleCount, uint32_t *pLevels)
{
    (void)hDev;
    if (!pLevels) return;
    if (SampleCount == 1u) {
        *pLevels = (Format != 0u && Format != 89u) ? 1u : 0u;
    } else if (SampleCount == 4u && Htn11FormatSupportsMsaa(Format)) {
        *pLevels = 1u;
    } else {
        *pLevels = 0u;
    }
}

static void APIENTRY Htn11CheckCounterInfo(D3D10DDI_HDEVICE hDev, void *pInfo)
{
    (void)hDev;
    if (!pInfo) return;
    uint32_t *dw = (uint32_t *)pInfo;
    dw[0] = 0u; /* LastDeviceDependentCounter */
    dw[1] = 0u; /* NumSimultaneousCounters */
    ((uint8_t *)pInfo)[8] = 1u; /* NumDetectableParallelUnits */
}

static void APIENTRY Htn11CheckDirectFlipSupport(
    D3D10DDI_HDEVICE hDev, D3D10DDI_HRESOURCE hRes1, D3D10DDI_HRESOURCE hRes2,
    uint32_t Flags, BOOL *pSupported)
{
    (void)hDev; (void)hRes1; (void)hRes2; (void)Flags;
    /* Static UEFI GOP framebuffer cannot hardware DirectFlip arbitrary application VA */
    if (pSupported) *pSupported = FALSE;
}

/* =========================================================================
 * Device DDI: Generic Safe Stubs (Never NULL in D3D11/WDDM2.0 table!)
 * ========================================================================= */
static void    APIENTRY Htn11VoidNoop(void) {}
static SIZE_T  APIENTRY Htn11CalcSize64(void) { return 64u; }
static HRESULT APIENTRY Htn11HrOk(void) { return S_OK; }
static HRESULT APIENTRY Htn11HrNotImpl(void) { return E_NOTIMPL; }
static BOOL    APIENTRY Htn11FlushWddm20(D3D10DDI_HDEVICE hDev, uint32_t ctxType, uint32_t flags)
{
    (void)hDev; (void)ctxType; (void)flags;
    return TRUE;
}

static void APIENTRY Htn11CheckDeferredContextHandleSizes(
    D3D10DDI_HDEVICE hDev, uint32_t *pHSizes, void *pHandleSize)
{
    (void)hDev; (void)pHandleSize;
    if (pHSizes) *pHSizes = 0u;
}

static SIZE_T APIENTRY Htn11CalcDeferredContextHandleSize(
    D3D10DDI_HDEVICE hDev, uint32_t HandleType, void *pICObject)
{
    (void)hDev; (void)HandleType; (void)pICObject;
    return 64u;
}

static void APIENTRY Htn11RelocateDeviceFuncs(D3D10DDI_HDEVICE hDev, void *pFuncs)
{
    (void)hDev; (void)pFuncs;
}

static void APIENTRY Htn11DestroyDevice(D3D10DDI_HDEVICE hDevice)
{
    HTN11_DEVICE *dev = (HTN11_DEVICE *)hDevice.pDrvPrivate;
    if (!dev || dev->Magic != HTN11_DEVICE_MAGIC) return;

    if (dev->hContext && dev->pKTCallbacks) {
        PFN_CB_DESTROYCONTEXT pfnDC = (PFN_CB_DESTROYCONTEXT)dev->pKTCallbacks->Slots[D3DDDI_CB_DESTROYCONTEXTCB];
        if (pfnDC) {
            D3DDDICB_DESTROYCONTEXT dc;
            dc.hContext = dev->hContext;
            (void)pfnDC(dev->hRTDevice.handle, &dc);
        }
        dev->hContext = NULL;
    }

    if (dev->hPagingQueue && dev->pKTCallbacks) {
        PFN_CB_DESTROYPAGINGQUEUE pfnDPQ =
            (PFN_CB_DESTROYPAGINGQUEUE)dev->pKTCallbacks->Slots[D3DDDI_CB_DESTROYPAGINGQUEUECB];
        if (pfnDPQ) {
            D3DDDI_DESTROYPAGINGQUEUE dpq;
            dpq.hPagingQueue = dev->hPagingQueue;
            (void)pfnDPQ(dev->hRTDevice.handle, &dpq);
        }
        dev->hPagingQueue = 0u;
    }

    Htn11SwRastFreeDeviceScratch(dev);
    dev->Magic = 0u;
}

/* =========================================================================
 * DXGI 1.2 / 1.4 Base DDI (Present / Present1 / Blt / Blt1 / Rotate / Residency)
 * ========================================================================= */
static inline int64_t Htn11GetQpcFreq(void)
{
    static int64_t s_Freq = 0;
    if (s_Freq == 0) {
        LARGE_INTEGER qf;
        QueryPerformanceFrequency(&qf);
        s_Freq = (qf.QuadPart > 0) ? qf.QuadPart : 19200000LL;
    }
    return s_Freq;
}

static HRESULT Htn11PresentCommon(
    HTN11_DEVICE *dev,
    HTN11_RESOURCE *src,
    HTN11_RESOURCE *dst,
    void *pDXGIContext,
    const RECT *pDirtyRects,
    uint32_t DirtyRects)
{
    if (!dev || dev->Magic != HTN11_DEVICE_MAGIC) return E_INVALIDARG;
    if (dev->IsDwm) dev->LastBoostTick64 = GetTickCount64();

    if (src && dst && src != dst && src->Magic == HTN11_RESOURCE_MAGIC && dst->Magic == HTN11_RESOURCE_MAGIC) {
        if (pDirtyRects && DirtyRects > 0u) {
            for (uint32_t i = 0; i < DirtyRects; i++) {
                uint32_t x0 = (pDirtyRects[i].left > 0) ? (uint32_t)pDirtyRects[i].left : 0u;
                uint32_t y0 = (pDirtyRects[i].top  > 0) ? (uint32_t)pDirtyRects[i].top  : 0u;
                uint32_t x1 = (pDirtyRects[i].right  > 0) ? (uint32_t)pDirtyRects[i].right  : 0u;
                uint32_t y1 = (pDirtyRects[i].bottom > 0) ? (uint32_t)pDirtyRects[i].bottom : 0u;
                if (x1 > x0 && y1 > y0) {
                    Htn11CopySurfaceRect(dst, x0, y0, x1 - x0, y1 - y0, src, x0, y0, x1 - x0, y1 - y0);
                }
            }
        } else {
            Htn11CopySurfaceRect(dst, 0u, 0u, dst->Width, dst->Height, src, 0u, 0u, src->Width, src->Height);
        }
    }

    /* Scanout blit helper: when presenting a full-screen primary surface (e.g. DWM FlipEx swapchain
     * matching the 1440x3200 GOP display), directly blit the presented surface's pixels to the
     * UEFI GOP linear framebuffer via HAOTIAN_ESC_PRESENT_USERPTR so physical screen updates
     * immediately even when dxgkrnl handles Flip/PresentToken without invoking DdiPresent! */
    HTN11_RESOURCE *scanSurf = (dst && dst->Magic == HTN11_RESOURCE_MAGIC && dst->IsPrimary) ? dst : src;
    if (scanSurf && scanSurf->Magic == HTN11_RESOURCE_MAGIC && scanSurf->CpuPtr &&
        scanSurf->Bpp == 4u && dev->pKTCallbacks && dev->pAdapter) {
        uint32_t fbW = dev->pAdapter->Priv.FbWidth  ? dev->pAdapter->Priv.FbWidth  : 1440u;
        uint32_t fbH = dev->pAdapter->Priv.FbHeight ? dev->pAdapter->Priv.FbHeight : 3200u;
        int isDispRes = (scanSurf->Width == fbW && scanSurf->Height == fbH) ||
                        (scanSurf->Width == fbH && scanSurf->Height == fbW) ||
                        ((scanSurf->Width == 1080u && scanSurf->Height == 2400u) ||
                         (scanSurf->Width == 2400u && scanSurf->Height == 1080u) ||
                         (scanSurf->Width == 900u  && scanSurf->Height == 2000u) ||
                         (scanSurf->Width == 2000u && scanSurf->Height == 900u)  ||
                         (scanSurf->Width == 720u  && scanSurf->Height == 1600u) ||
                         (scanSurf->Width == 1600u && scanSurf->Height == 720u));
        /* Only DWM (or a non-shared exclusive fullscreen primary) may scan out directly to the
         * physical GOP framebuffer; non-DWM FlipModel app swapchains are composited by DWM and
         * must NEVER race with DWM over the physical framebuffer / kernel diff shadow! */
        int allowDirectScanout = dev->IsDwm
            ? (scanSurf->IsPrimary || isDispRes)
            : (scanSurf->IsPrimary && ((scanSurf->MiscFlags & ~0x0000008Du) == 0u));
        if (allowDirectScanout) {
            if (dev->pKTCallbacks->Slots[D3DDDI_CB_ESCAPECB]) {
                HAOTIAN_GPU_ESC_PRESENT_USERPTR req;
                memset(&req, 0, sizeof(req));
                req.Hdr.Magic  = HAOTIAN_GPU_ESC_MAGIC;
                req.Hdr.Op     = HAOTIAN_ESC_PRESENT_USERPTR;
                req.UserPtr    = (uint64_t)(uintptr_t)scanSurf->CpuPtr;
                req.SrcWidth   = scanSurf->Width;
                req.SrcHeight  = scanSurf->Height;
                req.SrcStride  = scanSurf->RowPitch;
                req.Format     = (scanSurf->Format == 28u || scanSurf->Format == 29u) ? 1u : 0u; /* RGBA vs BGRA */
                req.Flags      = (scanSurf->IsPrimary ? 1u : 0u) |
                                 ((scanSurf->IsPrimary && scanSurf->IsLock2 && !scanSurf->Lock2Ptr) ? 2u : 0u) |
                                 ((scanSurf->IsPrimary && (scanSurf->PrimaryFlags & 2u)) ? 4u : 0u);
                /* First 3 frames and any brand-new swapchain buffer always do a full-screen blit */
                if (dev->PresEscOkCnt >= 3 && scanSurf->WasPresented) {
                    if (pDirtyRects && DirtyRects > 0u && DirtyRects <= 16u) {
                        req.NumDirtyRects = DirtyRects;
                        for (uint32_t i = 0; i < DirtyRects; i++) {
                            req.DirtyRects[i][0] = pDirtyRects[i].left;
                            req.DirtyRects[i][1] = pDirtyRects[i].top;
                            req.DirtyRects[i][2] = pDirtyRects[i].right;
                            req.DirtyRects[i][3] = pDirtyRects[i].bottom;
                        }
                        /* Record in 2-frame history ring so swapchain rotation never leaves stale rects */
                        dev->HistDirtyCnt[1] = dev->HistDirtyCnt[0];
                        dev->HistDirtyValid[1] = dev->HistDirtyValid[0];
                        memcpy(dev->HistDirty[1], dev->HistDirty[0], sizeof(dev->HistDirty[1]));
                        uint32_t saveN = (DirtyRects <= 8u) ? DirtyRects : 8u;
                        dev->HistDirtyCnt[0] = (uint8_t)saveN;
                        dev->HistDirtyValid[0] = 1u;
                        for (uint32_t i = 0; i < saveN; i++) {
                            dev->HistDirty[0][i][0] = pDirtyRects[i].left;
                            dev->HistDirty[0][i][1] = pDirtyRects[i].top;
                            dev->HistDirty[0][i][2] = pDirtyRects[i].right;
                            dev->HistDirty[0][i][3] = pDirtyRects[i].bottom;
                        }
                    } else {
                        HTN11_RESOURCE *track = (src && src->Magic == HTN11_RESOURCE_MAGIC &&
                                                 src->Width == scanSurf->Width && src->Height == scanSurf->Height)
                                                    ? src : scanSurf;
                        if (track->NumDirtyRects > 0u || dev->HistDirtyCnt[0] > 0u || dev->HistDirtyCnt[1] > 0u) {
                            uint32_t outN = 0u;
                            int overflow = 0;
                            for (uint32_t i = 0; i < (uint32_t)track->NumDirtyRects; i++) {
                                if (outN < 16u) {
                                    req.DirtyRects[outN][0] = track->DirtyRects[i][0];
                                    req.DirtyRects[outN][1] = track->DirtyRects[i][1];
                                    req.DirtyRects[outN][2] = track->DirtyRects[i][2];
                                    req.DirtyRects[outN][3] = track->DirtyRects[i][3];
                                    outN++;
                                } else overflow = 1;
                            }
                            for (int h = 0; h < 2 && !overflow; h++) {
                                for (uint32_t i = 0; i < (uint32_t)dev->HistDirtyCnt[h]; i++) {
                                    int32_t px0 = dev->HistDirty[h][i][0];
                                    int32_t py0 = dev->HistDirty[h][i][1];
                                    int32_t px1 = dev->HistDirty[h][i][2];
                                    int32_t py1 = dev->HistDirty[h][i][3];
                                    int covered = 0;
                                    for (uint32_t j = 0; j < outN; j++) {
                                        if (req.DirtyRects[j][0] <= px0 && req.DirtyRects[j][1] <= py0 &&
                                            req.DirtyRects[j][2] >= px1 && req.DirtyRects[j][3] >= py1) {
                                            covered = 1;
                                            break;
                                        }
                                    }
                                    if (!covered) {
                                        if (outN < 16u) {
                                            req.DirtyRects[outN][0] = px0;
                                            req.DirtyRects[outN][1] = py0;
                                            req.DirtyRects[outN][2] = px1;
                                            req.DirtyRects[outN][3] = py1;
                                            outN++;
                                        } else {
                                            overflow = 1;
                                            break;
                                        }
                                    }
                                }
                            }
                            req.NumDirtyRects = overflow ? 0u : outN;
                            dev->HistDirtyCnt[1]   = dev->HistDirtyCnt[0];
                            dev->HistDirtyValid[1] = dev->HistDirtyValid[0];
                            memcpy(dev->HistDirty[1], dev->HistDirty[0], sizeof(dev->HistDirty[1]));
                            dev->HistDirtyCnt[0]   = track->NumDirtyRects;
                            dev->HistDirtyValid[0] = (track->NumDirtyRects > 0u) ? 1u : 0u;
                            for (uint32_t i = 0; i < (uint32_t)track->NumDirtyRects; i++) {
                                dev->HistDirty[0][i][0] = track->DirtyRects[i][0];
                                dev->HistDirty[0][i][1] = track->DirtyRects[i][1];
                                dev->HistDirty[0][i][2] = track->DirtyRects[i][2];
                                dev->HistDirty[0][i][3] = track->DirtyRects[i][3];
                            }
                            track->NumDirtyRects = 0u;
                            track->HasDirty = 0u;
                        }
                    }
                    if (src && src->Magic == HTN11_RESOURCE_MAGIC) {
                        src->HasDirty = 0u;
                        src->NumDirtyRects = 0u;
                    }
                    scanSurf->HasDirty = 0u;
                    scanSurf->NumDirtyRects = 0u;
                }
                scanSurf->WasPresented = 1u;
                int wantTiming = (dev->PresentCnt < 300);
                LARGE_INTEGER tEsc0, tEsc1;
                if (wantTiming) QueryPerformanceCounter(&tEsc0);
                if (SUCCEEDED(Htn11InvokeEscape(dev, &req, sizeof(req))) && req.Hdr.Status == 0u) {
                    InterlockedIncrement(&dev->PresEscOkCnt);
                }
                if (wantTiming) {
                    QueryPerformanceCounter(&tEsc1);
                    if (tEsc1.QuadPart > tEsc0.QuadPart) {
                        LONG us = (LONG)(((tEsc1.QuadPart - tEsc0.QuadPart) * 1000000LL) / Htn11GetQpcFreq());
                        InterlockedExchangeAdd(&dev->PresEscUs, us);
                    }
                }
            }
        }
    }

    HRESULT hr = S_OK;
    if (dev->pDXGIBaseCallbacks && dev->pDXGIBaseCallbacks->pfnPresentCb) {
        DXGIDDICB_PRESENT cb;
        memset(&cb, 0, sizeof(cb));
        cb.hSrcAllocation = (src && src->Magic == HTN11_RESOURCE_MAGIC) ? src->hAllocation : 0u;
        cb.hDstAllocation = (dst && dst->Magic == HTN11_RESOURCE_MAGIC) ? dst->hAllocation : 0u;
        cb.pDXGIContext   = pDXGIContext;
        cb.hContext       = dev->hContext;
        int wantTiming = (dev->PresentCnt < 300);
        LARGE_INTEGER tCb0, tCb1;
        if (wantTiming) QueryPerformanceCounter(&tCb0);
        hr = dev->pDXGIBaseCallbacks->pfnPresentCb(dev->hRTDevice.handle, &cb);
        if (wantTiming) {
            QueryPerformanceCounter(&tCb1);
            if (tCb1.QuadPart > tCb0.QuadPart) {
                LONG us = (LONG)(((tCb1.QuadPart - tCb0.QuadPart) * 1000000LL) / Htn11GetQpcFreq());
                InterlockedExchangeAdd(&dev->PresCbUs, us);
            }
        }
    }

    LONG cnt = InterlockedIncrement(&dev->PresentCnt);
    InterlockedExchange(&dev->LastPresentHr, (LONG)hr);
    /* Only 2 clean startup telemetry snapshots (zero runtime overhead!) */
    if (cnt == 60 || cnt == 300 || FAILED(hr)) {
        uint32_t tag = 0x31535250u; /* 'PRS1' */
        if (FAILED(hr)) {
            if (!src || src->Magic != HTN11_RESOURCE_MAGIC) tag = 0x30535250u; /* 'PRS0': bad src */
            else if (src->hAllocation == 0u)                tag = 0x41535250u; /* 'PRSA': hSrcAllocation==0 */
            else if (!dev->hContext)                        tag = 0x43535250u; /* 'PRSC': hContext==0 */
            else                                            tag = 0x46535250u; /* 'PRSF': PresentCb failed */
        }
        Htn11SendDiag(dev, tag);
    }
    return hr;
}

static HRESULT APIENTRY Htn11DxgiPresent(DXGI_DDI_ARG_PRESENT *pArgs)
{
    if (!pArgs) return E_INVALIDARG;
    HTN11_DEVICE   *dev = (HTN11_DEVICE *)(uintptr_t)pArgs->hDevice;
    HTN11_RESOURCE *src = (HTN11_RESOURCE *)(uintptr_t)pArgs->hSurfaceToPresent;
    HTN11_RESOURCE *dst = (HTN11_RESOURCE *)(uintptr_t)pArgs->hDstResource;
    return Htn11PresentCommon(dev, src, dst, pArgs->pDXGIContext, NULL, 0u);
}

/* DXGI 1.3 CheckPresentDurationSupport (dx[17], binary-aligned with Qualcomm qcdx11um850.dll @ 0x180040a10).
 * Advertises Xiaomi 15 Pro LTPO continuous 1-120 Hz custom present durations (83,333 .. 10,000,000 100ns units). */
static HRESULT APIENTRY Htn11DxgiCheckPresentDurationSupport(DXGI_DDI_ARG_CHECKPRESENTDURATIONSUPPORT *pArgs)
{
    if (!pArgs) return E_INVALIDARG;
    HTN11_DEVICE *dev = (HTN11_DEVICE *)(uintptr_t)pArgs->hDevice;
    if (!dev || dev->Magic != HTN11_DEVICE_MAGIC) return E_INVALIDARG;
    if (pArgs->VidPnSourceId != 0u) {
        pArgs->ClosestSmallerDuration = 0u;
        pArgs->ClosestLargerDuration  = 0u;
        return S_OK;
    }
    const uint32_t minDur100ns = 83333u;    /* 120 Hz (10,000,000 / 120) */
    const uint32_t maxDur100ns = 10000000u; /* 1 Hz LTPO floor */
    uint32_t desired = pArgs->DesiredPresentDuration;
    if (desired == 0u) {
        pArgs->ClosestSmallerDuration = 0u;
        pArgs->ClosestLargerDuration  = 0u;
    } else if (desired < minDur100ns) {
        pArgs->ClosestSmallerDuration = 0u;
        pArgs->ClosestLargerDuration  = minDur100ns;
    } else if (desired > maxDur100ns) {
        pArgs->ClosestSmallerDuration = maxDur100ns;
        pArgs->ClosestLargerDuration  = 0u;
    } else {
        /* Continuous LTPO VRR panel supports exact requested duration across 1-120 Hz */
        pArgs->ClosestSmallerDuration = desired;
        pArgs->ClosestLargerDuration  = desired;
    }
    return S_OK;
}

static HRESULT APIENTRY Htn11DxgiPresent1(DXGI_DDI_ARG_PRESENT1 *pArgs)
{
    if (!pArgs) return E_INVALIDARG;
    HTN11_DEVICE *dev = (HTN11_DEVICE *)(uintptr_t)pArgs->hDevice;
    HTN11_RESOURCE *src = NULL;
    if (pArgs->SurfacesToPresent > 0u && pArgs->phSurfacesToPresent) {
        /* Exact match to Qualcomm qcdx11um850.dll (0x180040984): present last surface in array */
        src = (HTN11_RESOURCE *)(uintptr_t)pArgs->phSurfacesToPresent[pArgs->SurfacesToPresent - 1u].hSurface;
    }
    HTN11_RESOURCE *dst = (HTN11_RESOURCE *)(uintptr_t)pArgs->hDstResource;
    pArgs->BackBufferMultiplicity = 1u;
    return Htn11PresentCommon(dev, src, dst, pArgs->pDXGIContext, pArgs->pDirtyRects, pArgs->DirtyRects);
}

static void Htn11CopySurfaceRectRotated(
    HTN11_RESOURCE *dst, uint32_t dstSub, uint32_t dx, uint32_t dy, uint32_t dw, uint32_t dh,
    HTN11_RESOURCE *src, uint32_t srcSub, uint32_t sx, uint32_t sy, uint32_t sw, uint32_t sh,
    uint32_t rotate)
{
    uint32_t dstMips = dst->MipLevels ? dst->MipLevels : 1u;
    uint32_t srcMips = src->MipLevels ? src->MipLevels : 1u;
    uint32_t dMip = dstSub % dstMips, dSlc = dstSub / dstMips;
    uint32_t sMip = srcSub % srcMips, sSlc = srcSub / srcMips;
    if (rotate <= 1u || rotate > 4u || dst->Bpp != 4u || src->Bpp != 4u) {
        Htn11CopySubresourceRect(dst, dMip, dSlc, dx, dy, dw, dh, src, sMip, sSlc, sx, sy, sw, sh);
        return;
    }
    uint8_t *dstBase = NULL, *srcBase = NULL;
    uint32_t dstW = 0u, dstH = 0u, dstPitch = 0u;
    uint32_t srcW = 0u, srcH = 0u, srcPitch = 0u;
    if (!Htn11GetSubresourceSlice(dst, dMip, dSlc, &dstBase, &dstW, &dstH, &dstPitch)) return;
    if (!Htn11GetSubresourceSlice(src, sMip, sSlc, &srcBase, &srcW, &srcH, &srcPitch)) return;
    if (dw == 0u || dh == 0u || sw == 0u || sh == 0u) return;
    if (dx >= dstW || dy >= dstH || sx >= srcW || sy >= srcH) return;
    if (dx + dw > dstW) dw = dstW - dx;
    if (dy + dh > dstH) dh = dstH - dy;
    if (sx + sw > srcW) sw = srcW - sx;
    if (sy + sh > srcH) sh = srcH - sy;
    int swapRB = (Htn11IsBgraFmt(dst->Format) && Htn11IsRgbaFmt(src->Format)) ||
                 (Htn11IsRgbaFmt(dst->Format) && Htn11IsBgraFmt(src->Format));

    for (uint32_t y = 0u; y < dh; y++) {
        uint32_t *dRow = (uint32_t *)(dstBase + (size_t)(dy + y) * dstPitch) + dx;
        for (uint32_t x = 0u; x < dw; x++) {
            uint32_t rx, ry;
            if (rotate == 2u) { /* 90 deg CW */
                rx = sx + (uint32_t)(((uint64_t)y * sw) / dh);
                ry = sy + (uint32_t)(((uint64_t)(dw - 1u - x) * sh) / dw);
            } else if (rotate == 3u) { /* 180 deg */
                rx = sx + (uint32_t)(((uint64_t)(dw - 1u - x) * sw) / dw);
                ry = sy + (uint32_t)(((uint64_t)(dh - 1u - y) * sh) / dh);
            } else { /* 270 deg CW */
                rx = sx + (uint32_t)(((uint64_t)(dh - 1u - y) * sw) / dh);
                ry = sy + (uint32_t)(((uint64_t)x * sh) / dw);
            }
            if (rx >= srcW) rx = srcW - 1u;
            if (ry >= srcH) ry = srcH - 1u;
            uint32_t px = ((const uint32_t *)(srcBase + (size_t)ry * srcPitch))[rx];
            if (swapRB) {
                px = (px & 0xFF00FF00u) | ((px & 0x000000FFu) << 16) | ((px >> 16) & 0x000000FFu);
            }
            dRow[x] = px;
        }
    }
}

static HRESULT APIENTRY Htn11DxgiBlt(DXGI_DDI_ARG_BLT *pArgs)
{
    if (!pArgs) return E_INVALIDARG;
    HTN11_DEVICE   *dev = (HTN11_DEVICE *)(uintptr_t)pArgs->hDevice;
    HTN11_RESOURCE *dst = (HTN11_RESOURCE *)(uintptr_t)pArgs->hDstResource;
    HTN11_RESOURCE *src = (HTN11_RESOURCE *)(uintptr_t)pArgs->hSrcResource;
    if (dev && dev->Magic == HTN11_DEVICE_MAGIC) {
        LONG cnt = InterlockedIncrement(&dev->BltCnt);
        if (cnt == 1) Htn11SendDiag(dev, 0x31544C42u); /* 'BLT1' */
    }
    if (dst && src && pArgs->DstRight > pArgs->DstLeft && pArgs->DstBottom > pArgs->DstTop) {
        Htn11CopySurfaceRectRotated(
            dst, pArgs->DstSubresource, pArgs->DstLeft, pArgs->DstTop,
            pArgs->DstRight - pArgs->DstLeft, pArgs->DstBottom - pArgs->DstTop,
            src, pArgs->SrcSubresource, 0u, 0u, src->Width, src->Height,
            pArgs->Rotate);
        Htn11MarkDirty(dst, (int32_t)pArgs->DstLeft, (int32_t)pArgs->DstTop,
                       (int32_t)pArgs->DstRight, (int32_t)pArgs->DstBottom);
    }
    return S_OK;
}

static HRESULT APIENTRY Htn11DxgiBlt1(DXGI_DDI_ARG_BLT1 *pArgs)
{
    if (!pArgs) return E_INVALIDARG;
    HTN11_DEVICE   *dev = (HTN11_DEVICE *)(uintptr_t)pArgs->hDevice;
    HTN11_RESOURCE *dst = (HTN11_RESOURCE *)(uintptr_t)pArgs->hDstResource;
    HTN11_RESOURCE *src = (HTN11_RESOURCE *)(uintptr_t)pArgs->hSrcResource;
    if (dev && dev->Magic == HTN11_DEVICE_MAGIC) {
        LONG cnt = InterlockedIncrement(&dev->BltCnt);
        if (cnt == 1) Htn11SendDiag(dev, 0x32544C42u); /* 'BLT2' */
    }
    if (dst && src &&
        pArgs->DstRight > pArgs->DstLeft && pArgs->DstBottom > pArgs->DstTop &&
        pArgs->SrcRight > pArgs->SrcLeft && pArgs->SrcBottom > pArgs->SrcTop) {
        Htn11MarkDirty(dst, (int32_t)pArgs->DstLeft, (int32_t)pArgs->DstTop,
                       (int32_t)pArgs->DstRight, (int32_t)pArgs->DstBottom);
        Htn11CopySurfaceRectRotated(
            dst, pArgs->DstSubresource, pArgs->DstLeft, pArgs->DstTop,
            pArgs->DstRight - pArgs->DstLeft, pArgs->DstBottom - pArgs->DstTop,
            src, pArgs->SrcSubresource, pArgs->SrcLeft, pArgs->SrcTop,
            pArgs->SrcRight - pArgs->SrcLeft, pArgs->SrcBottom - pArgs->SrcTop,
            pArgs->Rotate);
    }
    return S_OK;
}

static HRESULT APIENTRY Htn11DxgiRotateResourceIdentities(DXGI_DDI_ARG_ROTATE_RESOURCE_IDENTITIES *pArgs)
{
    if (!pArgs || !pArgs->pResources || pArgs->Resources < 2u) return S_OK;
    HTN11_RESOURCE *r0 = (HTN11_RESOURCE *)(uintptr_t)pArgs->pResources[0];
    if (!r0 || r0->Magic != HTN11_RESOURCE_MAGIC) return S_OK;

    D3DKMT_HANDLE          hKM0   = r0->hKMResource;
    D3DKMT_HANDLE          hAl0   = r0->hAllocation;
    D3DGPU_VIRTUAL_ADDRESS va0    = r0->GpuVa;
    void                  *cpu0   = r0->CpuPtr;
    void                  *fb0    = r0->FallbackBuf;
    void                  *l2p0   = r0->Lock2Ptr;
    uint8_t                lck0   = r0->IsLocked;
    uint8_t                lck20  = r0->IsLock2;
    uint8_t                pres0  = r0->WasPresented;
    uint8_t                hasD0  = r0->HasDirty;
    uint8_t                numD0  = r0->NumDirtyRects;
    int32_t                dRect0[8][4];
    memcpy(dRect0, r0->DirtyRects, sizeof(dRect0));

    for (uint32_t i = 0; i + 1u < pArgs->Resources; i++) {
        HTN11_RESOURCE *cur = (HTN11_RESOURCE *)(uintptr_t)pArgs->pResources[i];
        HTN11_RESOURCE *nxt = (HTN11_RESOURCE *)(uintptr_t)pArgs->pResources[i + 1u];
        if (!cur || !nxt || cur->Magic != HTN11_RESOURCE_MAGIC || nxt->Magic != HTN11_RESOURCE_MAGIC) break;
        cur->hKMResource   = nxt->hKMResource;
        cur->hAllocation   = nxt->hAllocation;
        cur->GpuVa         = nxt->GpuVa;
        cur->CpuPtr        = nxt->CpuPtr;
        cur->FallbackBuf   = nxt->FallbackBuf;
        cur->Lock2Ptr      = nxt->Lock2Ptr;
        cur->IsLocked      = nxt->IsLocked;
        cur->IsLock2       = nxt->IsLock2;
        cur->WasPresented  = nxt->WasPresented;
        cur->HasDirty      = nxt->HasDirty;
        cur->NumDirtyRects = nxt->NumDirtyRects;
        memcpy(cur->DirtyRects, nxt->DirtyRects, sizeof(cur->DirtyRects));
    }

    HTN11_RESOURCE *rlast = (HTN11_RESOURCE *)(uintptr_t)pArgs->pResources[pArgs->Resources - 1u];
    if (rlast && rlast->Magic == HTN11_RESOURCE_MAGIC) {
        rlast->hKMResource   = hKM0;
        rlast->hAllocation   = hAl0;
        rlast->GpuVa         = va0;
        rlast->CpuPtr        = cpu0;
        rlast->FallbackBuf   = fb0;
        rlast->Lock2Ptr      = l2p0;
        rlast->IsLocked      = lck0;
        rlast->IsLock2       = lck20;
        rlast->WasPresented  = pres0;
        rlast->HasDirty      = hasD0;
        rlast->NumDirtyRects = numD0;
        memcpy(rlast->DirtyRects, dRect0, sizeof(rlast->DirtyRects));
    }
    return S_OK;
}

static HRESULT APIENTRY Htn11DxgiQueryResourceResidency(DXGI_DDI_ARG_QUERYRESOURCERESIDENCY *pArgs)
{
    if (!pArgs || !pArgs->pStatus) return E_INVALIDARG;
    for (SIZE_T i = 0; i < pArgs->Resources; i++) {
        pArgs->pStatus[i] = 1u; /* DXGI_DDI_RESIDENCY_FULLY_RESIDENT */
    }
    return S_OK;
}

static HRESULT APIENTRY Htn11DxgiGetGammaCaps(DXGI_DDI_ARG_GET_GAMMA_CONTROL_CAPS *pArgs)
{
    if (!pArgs || !pArgs->pGammaCapabilities) return E_INVALIDARG;
    /* DXGI_GAMMA_CONTROL_CAPABILITIES is 0x1014 bytes; zero = basic sRGB linear */
    memset(pArgs->pGammaCapabilities, 0, 24u);
    return S_OK;
}

static HRESULT APIENTRY Htn11DxgiGetMpoCaps(DXGI_DDI_ARG_GETMULTIPLANEOVERLAYCAPS *pArgs)
{
    if (!pArgs) return E_INVALIDARG;
    pArgs->MaxPlanes           = 1u;
    pArgs->NumCapabilityGroups = 0u;
    return S_OK;
}

/* =========================================================================
 * Video Sub-Device DDI (Full NEON-Accelerated D3D11/WDDM2.0 VideoProcessor)
 * ========================================================================= */
static int Htn11VpFormatSupported(uint32_t fmt, int isOutput)
{
    switch (fmt) {
    case 87u: case 88u: case 91u: case 93u: /* B8G8R8A8 / B8G8R8X8 */
    case 28u: case 29u:                     /* R8G8B8A8 */
    case 103u:                              /* NV12 */
        return 1;
    case 24u: case 100u: case 104u: case 107u: /* R10G10B10A2 / AYUV / P010 / YUY2 (input) */
        return isOutput ? 0 : 1;
    default:
        return 0;
    }
}

static void Htn11ParseD3dColorSpace(uint32_t cs, uint8_t *outBt709, uint8_t *outFullRange)
{
    uint8_t full = (cs == 0u || cs == 1u || cs == 6u || cs == 8u || cs == 10u ||
                    cs == 12u || cs == 14u || cs == 18u || cs == 23u) ? 1u : 0u;
    uint8_t bt709 = (cs == 9u || cs == 10u || cs == 11u || cs == 12u ||
                     cs == 13u || cs == 15u || cs == 16u || cs == 22u || cs == 23u) ? 1u : 0u;
    if (outBt709)     *outBt709     = bt709;
    if (outFullRange) *outFullRange = full;
}

static void APIENTRY Htn11VideoGetDecoderProfileCount(D3D10DDI_HDEVICE hDev, uint32_t *pCount)
{
    (void)hDev;
    if (pCount) *pCount = 0u;
}

static void APIENTRY Htn11VideoCheckDecoderFormat(
    D3D10DDI_HDEVICE hDev, const void *pGuid, uint32_t Format, BOOL *pSupported)
{
    (void)hDev; (void)pGuid; (void)Format;
    if (pSupported) *pSupported = FALSE;
}

static void APIENTRY Htn11VideoGetDecoderConfigCount(
    D3D10DDI_HDEVICE hDev, const void *pDesc, uint32_t *pCount)
{
    (void)hDev; (void)pDesc;
    if (pCount) *pCount = 0u;
}

static void APIENTRY Htn11VideoQueryCapabilities(
    D3D10DDI_HDEVICE hDev, uint32_t QueryType, uint32_t DataSize, void *pData)
{
    (void)hDev;
    if (!pData) return;
    if (QueryType == 4u && DataSize >= sizeof(D3DWDDM2_0DDI_VIDEO_CAPABILITY_DECODER_CAPS)) {
        /* D3DWDDM2_0DDI_VIDEO_CAPABILITY_QUERY_DECODER_CAPS -> UNSUPPORTED (0x8) */
        ((D3DWDDM2_0DDI_VIDEO_CAPABILITY_DECODER_CAPS *)pData)->Caps = 0x8u;
    } else if (QueryType == 2u && DataSize >= sizeof(D3DWDDM2_0DDI_VIDEO_CAPABILITY_DECODER_DOWNSAMPLING)) {
        D3DWDDM2_0DDI_VIDEO_CAPABILITY_DECODER_DOWNSAMPLING *ds =
            (D3DWDDM2_0DDI_VIDEO_CAPABILITY_DECODER_DOWNSAMPLING *)pData;
        ds->Supported = FALSE;
        ds->RealTime  = FALSE;
    } else if (QueryType == 5u && DataSize >= sizeof(D3DWDDM2_0DDI_VIDEO_CAPABILITY_DECODER_DOWNSAMPLE_OUTPUT_FORMAT)) {
        ((D3DWDDM2_0DDI_VIDEO_CAPABILITY_DECODER_DOWNSAMPLE_OUTPUT_FORMAT *)pData)->Supported = FALSE;
    }
}

static SIZE_T APIENTRY Htn11VideoCalcEnumSize(D3D10DDI_HDEVICE hDev, const void *pDesc)
{
    (void)hDev; (void)pDesc;
    return sizeof(HTN11_VP_ENUM);
}

static HRESULT APIENTRY Htn11VideoCreateEnum(
    D3D10DDI_HDEVICE hDev,
    const D3D11_1DDIARG_CREATEVIDEOPROCESSORENUM *pArgs,
    D3D11_1DDI_HVIDEOPROCESSORENUM hEnum,
    D3D11_1DDI_HRTVIDEOPROCESSORENUM hRTEnum)
{
    (void)hDev; (void)hRTEnum;
    HTN11_VP_ENUM *en = (HTN11_VP_ENUM *)hEnum.pDrvPrivate;
    if (!en || !pArgs) return E_INVALIDARG;
    memset(en, 0, sizeof(*en));
    en->Magic = HTN11_VPENUM_MAGIC;
    en->Desc  = pArgs->Desc;
    return S_OK;
}

static void APIENTRY Htn11VideoDestroyEnum(D3D10DDI_HDEVICE hDev, D3D11_1DDI_HVIDEOPROCESSORENUM hEnum)
{
    (void)hDev;
    HTN11_VP_ENUM *en = (HTN11_VP_ENUM *)hEnum.pDrvPrivate;
    if (en) en->Magic = 0u;
}

static void APIENTRY Htn11VideoCheckProcessorFormat(
    D3D10DDI_HDEVICE hDev, D3D11_1DDI_HVIDEOPROCESSORENUM hEnum, uint32_t Format, uint32_t *pFlags)
{
    (void)hDev; (void)hEnum;
    if (!pFlags) return;
    uint32_t fl = 0u;
    if (Htn11VpFormatSupported(Format, 0)) fl |= 0x1u; /* INPUT */
    if (Htn11VpFormatSupported(Format, 1)) fl |= 0x2u; /* OUTPUT */
    *pFlags = fl;
}

static void APIENTRY Htn11VideoGetProcessorCaps(
    D3D10DDI_HDEVICE hDev, D3D11_1DDI_HVIDEOPROCESSORENUM hEnum, void *pCaps)
{
    (void)hDev; (void)hEnum;
    if (!pCaps) return;
    /* D3D11_1DDI_VIDEO_PROCESSOR_CAPS is 9 UINT32s (36 bytes) */
    uint32_t *dw = (uint32_t *)pCaps;
    memset(dw, 0, 36u);
    dw[0] = 0x1Cu;  /* DeviceCaps: RGB_RANGE | YCbCr_MATRIX | NOMINAL_RANGE */
    dw[1] = 0x2C1u; /* FeatureCaps: ALPHA_FILL | ROTATION | ALPHA_STREAM | MIRROR */
    dw[2] = 0u;     /* FilterCaps */
    dw[3] = 0x3u;   /* InputFormatCaps: RGB_INTERLACED | RGB_PROCAMP */
    dw[6] = 1u;     /* RateConversionCapsCount */
    dw[7] = HTN11_VP_MAX_STREAMS; /* MaxInputStreams */
    dw[8] = HTN11_VP_MAX_STREAMS; /* MaxStreamStates */
}

static void APIENTRY Htn11VideoGetRateConvCaps(
    D3D10DDI_HDEVICE hDev, D3D11_1DDI_HVIDEOPROCESSORENUM hEnum, uint32_t Index, void *pCaps)
{
    (void)hDev; (void)hEnum; (void)Index;
    if (!pCaps) return;
    /* D3D11_1DDI_VIDEO_PROCESSOR_RATE_CONVERSION_CAPS is 5 UINT32s (20 bytes exact!) */
    uint32_t *dw = (uint32_t *)pCaps;
    memset(dw, 0, 20u);
    dw[2] = 0x3u; /* ConversionCaps: DEINTERLACE_BLEND | DEINTERLACE_BOB */
}

static void APIENTRY Htn11VideoGetFilterRange(
    D3D10DDI_HDEVICE hDev, D3D11_1DDI_HVIDEOPROCESSORENUM hEnum,
    uint32_t Filter, D3D11_1DDI_VIDEO_PROCESSOR_FILTER_RANGE *pRange)
{
    (void)hDev; (void)hEnum; (void)Filter;
    if (!pRange) return;
    pRange->Minimum    = 0;
    pRange->Maximum    = 100;
    pRange->Default    = 50;
    pRange->Multiplier = 1.0f;
}

static void APIENTRY Htn11VideoCheckFormatConversion(
    D3D10DDI_HDEVICE hDev,
    D3D11_1DDI_HVIDEOPROCESSORENUM hEnum,
    D3DWDDM2_0DDI_CHECK_VIDEO_PROCESSOR_FORMAT_CONVERSION *pConv)
{
    (void)hDev; (void)hEnum;
    if (!pConv) return;
    pConv->Supported = (Htn11VpFormatSupported(pConv->InputFormat, 0) &&
                        Htn11VpFormatSupported(pConv->OutputFormat, 1)) ? TRUE : FALSE;
}

static SIZE_T APIENTRY Htn11VideoCalcVpSize(D3D10DDI_HDEVICE hDev, const void *pArgs)
{
    (void)hDev; (void)pArgs;
    return sizeof(HTN11_VIDEO_PROCESSOR);
}

static HRESULT APIENTRY Htn11VideoCreateVp(
    D3D10DDI_HDEVICE hDev,
    const D3D11_1DDIARG_CREATEVIDEOPROCESSOR *pArgs,
    D3D11_1DDI_HVIDEOPROCESSOR hVp,
    D3D11_1DDI_HRTVIDEOPROCESSOR hRTVp)
{
    (void)hDev; (void)hRTVp;
    HTN11_VIDEO_PROCESSOR *vp = (HTN11_VIDEO_PROCESSOR *)hVp.pDrvPrivate;
    if (!vp) return E_INVALIDARG;
    memset(vp, 0, sizeof(*vp));
    vp->Magic       = HTN11_VP_MAGIC;
    vp->BgColor[3]  = 1.0f;
    vp->OutFullRange = 1u;
    vp->OutBt709    = 1u;
    uint8_t defBt709 = 1u;
    if (pArgs && pArgs->hVideoProcessorEnum.pDrvPrivate) {
        HTN11_VP_ENUM *en = (HTN11_VP_ENUM *)pArgs->hVideoProcessorEnum.pDrvPrivate;
        if (en->Magic == HTN11_VPENUM_MAGIC && en->Desc.InputHeight > 0u && en->Desc.InputHeight < 720u) {
            defBt709 = 0u;
        }
    }
    for (uint32_t i = 0u; i < HTN11_VP_MAX_STREAMS; i++) {
        vp->Streams[i].UseBt709 = defBt709;
        vp->Streams[i].Alpha    = 1.0f;
    }
    return S_OK;
}

static void APIENTRY Htn11VideoDestroyVp(D3D10DDI_HDEVICE hDev, D3D11_1DDI_HVIDEOPROCESSOR hVp)
{
    (void)hDev;
    HTN11_VIDEO_PROCESSOR *vp = (HTN11_VIDEO_PROCESSOR *)hVp.pDrvPrivate;
    if (vp) vp->Magic = 0u;
}

static SIZE_T APIENTRY Htn11VideoCalcInViewSize(D3D10DDI_HDEVICE hDev, const void *pArgs)
{
    (void)hDev; (void)pArgs;
    return sizeof(HTN11_VP_INPUT_VIEW);
}

static HRESULT APIENTRY Htn11VideoCreateInView(
    D3D10DDI_HDEVICE hDev,
    const D3D11_1DDIARG_CREATEVIDEOPROCESSORINPUTVIEW *pArgs,
    D3D11_1DDI_HVIDEOPROCESSORINPUTVIEW hView,
    D3D11_1DDI_HRTVIDEOPROCESSORINPUTVIEW hRTView)
{
    (void)hDev; (void)hRTView;
    HTN11_VP_INPUT_VIEW *v = (HTN11_VP_INPUT_VIEW *)hView.pDrvPrivate;
    if (!v || !pArgs) return E_INVALIDARG;
    memset(v, 0, sizeof(*v));
    v->Magic           = HTN11_VPIV_MAGIC;
    v->pRes            = (HTN11_RESOURCE *)pArgs->hDrvResource.pDrvPrivate;
    v->FourCC          = pArgs->FourCC;
    v->MipSlice        = pArgs->MipSlice;
    v->FirstArraySlice = pArgs->FirstArraySlice;
    v->ArraySize       = pArgs->ArraySize;
    return S_OK;
}

static void APIENTRY Htn11VideoDestroyInView(D3D10DDI_HDEVICE hDev, D3D11_1DDI_HVIDEOPROCESSORINPUTVIEW hView)
{
    (void)hDev;
    HTN11_VP_INPUT_VIEW *v = (HTN11_VP_INPUT_VIEW *)hView.pDrvPrivate;
    if (v) v->Magic = 0u;
}

static SIZE_T APIENTRY Htn11VideoCalcOutViewSize(D3D10DDI_HDEVICE hDev, const void *pArgs)
{
    (void)hDev; (void)pArgs;
    return sizeof(HTN11_VP_OUTPUT_VIEW);
}

static HRESULT APIENTRY Htn11VideoCreateOutView(
    D3D10DDI_HDEVICE hDev,
    const D3D11_1DDIARG_CREATEVIDEOPROCESSOROUTPUTVIEW *pArgs,
    D3D11_1DDI_HVIDEOPROCESSOROUTPUTVIEW hView,
    D3D11_1DDI_HRTVIDEOPROCESSOROUTPUTVIEW hRTView)
{
    (void)hDev; (void)hRTView;
    HTN11_VP_OUTPUT_VIEW *v = (HTN11_VP_OUTPUT_VIEW *)hView.pDrvPrivate;
    if (!v || !pArgs) return E_INVALIDARG;
    memset(v, 0, sizeof(*v));
    v->Magic           = HTN11_VPOV_MAGIC;
    v->pRes            = (HTN11_RESOURCE *)pArgs->hDrvResource.pDrvPrivate;
    v->MipSlice        = pArgs->MipSlice;
    v->FirstArraySlice = pArgs->FirstArraySlice;
    v->ArraySize       = pArgs->ArraySize;
    return S_OK;
}

static void APIENTRY Htn11VideoDestroyOutView(D3D10DDI_HDEVICE hDev, D3D11_1DDI_HVIDEOPROCESSOROUTPUTVIEW hView)
{
    (void)hDev;
    HTN11_VP_OUTPUT_VIEW *v = (HTN11_VP_OUTPUT_VIEW *)hView.pDrvPrivate;
    if (v) v->Magic = 0u;
}

static void APIENTRY Htn11VpSetOutputTargetRect(
    D3D10DDI_HDEVICE hDev, D3D11_1DDI_HVIDEOPROCESSOR hVp, BOOL Enable, const RECT *pRect)
{
    (void)hDev;
    HTN11_VIDEO_PROCESSOR *vp = (HTN11_VIDEO_PROCESSOR *)hVp.pDrvPrivate;
    if (!vp || vp->Magic != HTN11_VP_MAGIC) return;
    vp->HasTargetRect = (Enable && pRect) ? 1u : 0u;
    if (Enable && pRect) vp->TargetRect = *pRect;
}

static void APIENTRY Htn11VpSetOutputBgColor(
    D3D10DDI_HDEVICE hDev, D3D11_1DDI_HVIDEOPROCESSOR hVp, BOOL YCbCr, const D3D11_1DDI_VIDEO_COLOR *pColor)
{
    (void)hDev;
    HTN11_VIDEO_PROCESSOR *vp = (HTN11_VIDEO_PROCESSOR *)hVp.pDrvPrivate;
    if (!vp || vp->Magic != HTN11_VP_MAGIC || !pColor) return;
    vp->BgIsYCbCr = YCbCr ? 1u : 0u;
    vp->BgColor[0] = pColor->RGBA.R;
    vp->BgColor[1] = pColor->RGBA.G;
    vp->BgColor[2] = pColor->RGBA.B;
    vp->BgColor[3] = pColor->RGBA.A;
}

static void APIENTRY Htn11VpSetOutputColorSpace(
    D3D10DDI_HDEVICE hDev, D3D11_1DDI_HVIDEOPROCESSOR hVp, const uint32_t *pCs)
{
    (void)hDev;
    HTN11_VIDEO_PROCESSOR *vp = (HTN11_VIDEO_PROCESSOR *)hVp.pDrvPrivate;
    if (!vp || vp->Magic != HTN11_VP_MAGIC || !pCs) return;
    uint32_t v = *pCs;
    vp->OutFullRange = ((v & 2u) == 0u) ? 1u : 0u; /* RGB_Range: 0=full, 1=studio */
    vp->OutBt709     = ((v & 4u) != 0u) ? 1u : 0u; /* YCbCr_Matrix: 0=601, 1=709 */
}

static void APIENTRY Htn11VpSetOutputColorSpace1(
    D3D10DDI_HDEVICE hDev, D3D11_1DDI_HVIDEOPROCESSOR hVp, uint32_t ColorSpace)
{
    (void)hDev;
    HTN11_VIDEO_PROCESSOR *vp = (HTN11_VIDEO_PROCESSOR *)hVp.pDrvPrivate;
    if (!vp || vp->Magic != HTN11_VP_MAGIC) return;
    Htn11ParseD3dColorSpace(ColorSpace, &vp->OutBt709, &vp->OutFullRange);
}

static void APIENTRY Htn11VpSetStreamColorSpace(
    D3D10DDI_HDEVICE hDev, D3D11_1DDI_HVIDEOPROCESSOR hVp, uint32_t StreamIndex, const uint32_t *pCs)
{
    (void)hDev;
    HTN11_VIDEO_PROCESSOR *vp = (HTN11_VIDEO_PROCESSOR *)hVp.pDrvPrivate;
    if (!vp || vp->Magic != HTN11_VP_MAGIC || StreamIndex >= HTN11_VP_MAX_STREAMS || !pCs) return;
    uint32_t v = *pCs;
    vp->Streams[StreamIndex].UseBt709  = ((v & 4u) != 0u) ? 1u : 0u;
    vp->Streams[StreamIndex].FullRange = (((v >> 4) & 3u) == 2u) ? 1u : 0u; /* Nominal_Range: 2=0..255 */
}

static void APIENTRY Htn11VpSetStreamColorSpace1(
    D3D10DDI_HDEVICE hDev, D3D11_1DDI_HVIDEOPROCESSOR hVp, uint32_t StreamIndex, uint32_t ColorSpace)
{
    (void)hDev;
    HTN11_VIDEO_PROCESSOR *vp = (HTN11_VIDEO_PROCESSOR *)hVp.pDrvPrivate;
    if (!vp || vp->Magic != HTN11_VP_MAGIC || StreamIndex >= HTN11_VP_MAX_STREAMS) return;
    Htn11ParseD3dColorSpace(ColorSpace, &vp->Streams[StreamIndex].UseBt709, &vp->Streams[StreamIndex].FullRange);
}

static void APIENTRY Htn11VpSetStreamSourceRect(
    D3D10DDI_HDEVICE hDev, D3D11_1DDI_HVIDEOPROCESSOR hVp, uint32_t StreamIndex, BOOL Enable, const RECT *pRect)
{
    (void)hDev;
    HTN11_VIDEO_PROCESSOR *vp = (HTN11_VIDEO_PROCESSOR *)hVp.pDrvPrivate;
    if (!vp || vp->Magic != HTN11_VP_MAGIC || StreamIndex >= HTN11_VP_MAX_STREAMS) return;
    vp->Streams[StreamIndex].HasSrcRect = (Enable && pRect) ? 1u : 0u;
    if (Enable && pRect) vp->Streams[StreamIndex].SrcRect = *pRect;
}

static void APIENTRY Htn11VpSetStreamDestRect(
    D3D10DDI_HDEVICE hDev, D3D11_1DDI_HVIDEOPROCESSOR hVp, uint32_t StreamIndex, BOOL Enable, const RECT *pRect)
{
    (void)hDev;
    HTN11_VIDEO_PROCESSOR *vp = (HTN11_VIDEO_PROCESSOR *)hVp.pDrvPrivate;
    if (!vp || vp->Magic != HTN11_VP_MAGIC || StreamIndex >= HTN11_VP_MAX_STREAMS) return;
    vp->Streams[StreamIndex].HasDstRect = (Enable && pRect) ? 1u : 0u;
    if (Enable && pRect) vp->Streams[StreamIndex].DstRect = *pRect;
}

static void APIENTRY Htn11VpSetStreamAlpha(
    D3D10DDI_HDEVICE hDev, D3D11_1DDI_HVIDEOPROCESSOR hVp, uint32_t StreamIndex, BOOL Enable, float Alpha)
{
    (void)hDev;
    HTN11_VIDEO_PROCESSOR *vp = (HTN11_VIDEO_PROCESSOR *)hVp.pDrvPrivate;
    if (!vp || vp->Magic != HTN11_VP_MAGIC || StreamIndex >= HTN11_VP_MAX_STREAMS) return;
    vp->Streams[StreamIndex].HasAlpha = Enable ? 1u : 0u;
    vp->Streams[StreamIndex].Alpha    = Enable ? Alpha : 1.0f;
}

static void APIENTRY Htn11VpSetStreamRotation(
    D3D10DDI_HDEVICE hDev, D3D11_1DDI_HVIDEOPROCESSOR hVp, uint32_t StreamIndex, BOOL Enable, uint32_t Rotation)
{
    (void)hDev;
    HTN11_VIDEO_PROCESSOR *vp = (HTN11_VIDEO_PROCESSOR *)hVp.pDrvPrivate;
    if (!vp || vp->Magic != HTN11_VP_MAGIC || StreamIndex >= HTN11_VP_MAX_STREAMS) return;
    vp->Streams[StreamIndex].Rotation = (Enable && Rotation <= 3u) ? (uint8_t)Rotation : 0u;
}

static void APIENTRY Htn11VpSetStreamMirror(
    D3D10DDI_HDEVICE hDev, D3D11_1DDI_HVIDEOPROCESSOR hVp, uint32_t StreamIndex,
    BOOL Enable, BOOL FlipH, BOOL FlipV)
{
    (void)hDev;
    HTN11_VIDEO_PROCESSOR *vp = (HTN11_VIDEO_PROCESSOR *)hVp.pDrvPrivate;
    if (!vp || vp->Magic != HTN11_VP_MAGIC || StreamIndex >= HTN11_VP_MAX_STREAMS) return;
    vp->Streams[StreamIndex].FlipH = (Enable && FlipH) ? 1u : 0u;
    vp->Streams[StreamIndex].FlipV = (Enable && FlipV) ? 1u : 0u;
}

static HRESULT APIENTRY Htn11VideoGetBehaviorHints(
    D3D10DDI_HDEVICE hDev, D3D11_1DDI_HVIDEOPROCESSOR hVp,
    uint32_t OutW, uint32_t OutH, uint32_t OutFmt,
    uint32_t StreamCount, const void *pStreams, uint32_t *pBehaviorHints)
{
    (void)hDev; (void)hVp; (void)OutW; (void)OutH; (void)OutFmt; (void)StreamCount; (void)pStreams;
    if (pBehaviorHints) *pBehaviorHints = 0u;
    return S_OK;
}

typedef struct _HTN11_YUV_COEFFS {
    int16_t yOff, cY, cRV, cGU, cGV, cBU;
} HTN11_YUV_COEFFS;

static inline HTN11_YUV_COEFFS Htn11GetYuvCoeffs(int bt709, int fullRange)
{
    /* 6-bit fractional fixed-point (*64); combined with saturating int16 add -> exact [0,255] */
    if (fullRange) {
        if (bt709) return (HTN11_YUV_COEFFS){ 0,  64, 101, -12, -30, 119 };
        else       return (HTN11_YUV_COEFFS){ 0,  64,  90, -22, -46, 113 };
    }
    if (bt709) return (HTN11_YUV_COEFFS){ 16, 75, 115, -14, -34, 135 };
    return (HTN11_YUV_COEFFS){ 16, 75, 102, -25, -52, 129 };
}

static inline uint32_t Htn11YuvToPixel32(
    int32_t y8, int32_t u8, int32_t v8, uint32_t a8,
    const HTN11_YUV_COEFFS *c, int dstRgba)
{
    int32_t yy = (y8 - c->yOff) * c->cY + 32;
    int32_t uu = u8 - 128;
    int32_t vv = v8 - 128;
    int32_t r = (yy + c->cRV * vv) >> 6;
    int32_t g = (yy + c->cGU * uu + c->cGV * vv) >> 6;
    int32_t b = (yy + c->cBU * uu) >> 6;
    if (r < 0) r = 0; else if (r > 255) r = 255;
    if (g < 0) g = 0; else if (g > 255) g = 255;
    if (b < 0) b = 0; else if (b > 255) b = 255;
    return dstRgba
        ? ((a8 << 24) | ((uint32_t)b << 16) | ((uint32_t)g << 8) | (uint32_t)r)
        : ((a8 << 24) | ((uint32_t)r << 16) | ((uint32_t)g << 8) | (uint32_t)b);
}

#if defined(__aarch64__) && defined(__ARM_NEON)
/* Fast 8-pixel-wide ARM64 NEON NV12 -> BGRA/RGBA scanline converter (~0.6ms for 1080p) */
static void Htn11Nv12RowToRgb32Neon(
    uint8_t *dstBytes, const uint8_t *yRow, const uint8_t *uvRow,
    uint32_t count, const HTN11_YUV_COEFFS *c, int dstRgba)
{
    const int16x8_t vYOff = vdupq_n_s16(c->yOff);
    const int16x8_t v128  = vdupq_n_s16(128);
    const int16x8_t v32   = vdupq_n_s16(32);
    const uint8x8_t vA255 = vdup_n_u8(255u);
    uint32_t x = 0u;
    for (; x + 8u <= count; x += 8u) {
        uint8x8_t yU8 = vld1_u8(yRow + x);
        uint8x8_t uvRaw = vld1_u8(uvRow + x); /* U0,V0, U1,V1, U2,V2, U3,V3 */
        uint8x8x2_t uvDeint = vuzp_u8(uvRaw, uvRaw); /* val[0]=U0..U3,U0..U3; val[1]=V0..V3,V0..V3 */
        uint8x8x2_t uDup = vzip_u8(uvDeint.val[0], uvDeint.val[0]); /* U0,U0,U1,U1,U2,U2,U3,U3 */
        uint8x8x2_t vDup = vzip_u8(uvDeint.val[1], uvDeint.val[1]); /* V0,V0,V1,V1,V2,V2,V3,V3 */

        int16x8_t y16 = vsubq_s16(vreinterpretq_s16_u16(vmovl_u8(yU8)), vYOff);
        int16x8_t u16 = vsubq_s16(vreinterpretq_s16_u16(vmovl_u8(uDup.val[0])), v128);
        int16x8_t v16 = vsubq_s16(vreinterpretq_s16_u16(vmovl_u8(vDup.val[0])), v128);

        int16x8_t yTerm = vmulq_n_s16(y16, c->cY);
        int16x8_t rUv   = vmulq_n_s16(v16, c->cRV);
        int16x8_t gUv   = vmlaq_n_s16(vmulq_n_s16(u16, c->cGU), v16, c->cGV);
        int16x8_t bUv   = vmulq_n_s16(u16, c->cBU);

        uint8x8_t r8 = vqshrun_n_s16(vqaddq_s16(vqaddq_s16(yTerm, rUv), v32), 6);
        uint8x8_t g8 = vqshrun_n_s16(vqaddq_s16(vqaddq_s16(yTerm, gUv), v32), 6);
        uint8x8_t b8 = vqshrun_n_s16(vqaddq_s16(vqaddq_s16(yTerm, bUv), v32), 6);

        uint8x8x4_t out;
        out.val[0] = dstRgba ? r8 : b8;
        out.val[1] = g8;
        out.val[2] = dstRgba ? b8 : r8;
        out.val[3] = vA255;
        vst4_u8(dstBytes + (size_t)x * 4u, out);
    }
    uint32_t *dst32 = (uint32_t *)dstBytes;
    for (; x < count; x++) {
        uint32_t uvX = x & ~1u;
        dst32[x] = Htn11YuvToPixel32(yRow[x], uvRow[uvX], uvRow[uvX + 1u], 255u, c, dstRgba);
    }
}
#endif

static void Htn11VpBlitStreamToRgb32(
    uint8_t *dstBase, uint32_t dstPitch, int dstRgba,
    const HTN11_RESOURCE *srcRes, uint32_t srcMip, uint32_t srcSlice,
    const HTN11_VP_STREAM_STATE *st,
    int32_t clipX0, int32_t clipY0, int32_t clipX1, int32_t clipY1)
{
    uint8_t *srcBase = NULL;
    uint32_t srcW = 0u, srcH = 0u, srcPitch = 0u;
    if (!Htn11GetSubresourceSlice(srcRes, srcMip, srcSlice, &srcBase, &srcW, &srcH, &srcPitch)) return;
    if (srcW == 0u || srcH == 0u) return;

    int32_t sx0 = st->HasSrcRect ? st->SrcRect.left   : 0;
    int32_t sy0 = st->HasSrcRect ? st->SrcRect.top    : 0;
    int32_t sx1 = st->HasSrcRect ? st->SrcRect.right  : (int32_t)srcW;
    int32_t sy1 = st->HasSrcRect ? st->SrcRect.bottom : (int32_t)srcH;
    if (sx0 < 0) sx0 = 0; if (sy0 < 0) sy0 = 0;
    if (sx1 > (int32_t)srcW) sx1 = (int32_t)srcW;
    if (sy1 > (int32_t)srcH) sy1 = (int32_t)srcH;
    if (sx0 >= sx1 || sy0 >= sy1) return;

    int32_t dx0 = st->HasDstRect ? st->DstRect.left   : clipX0;
    int32_t dy0 = st->HasDstRect ? st->DstRect.top    : clipY0;
    int32_t dx1 = st->HasDstRect ? st->DstRect.right  : clipX1;
    int32_t dy1 = st->HasDstRect ? st->DstRect.bottom : clipY1;
    int32_t fullDw = dx1 - dx0;
    int32_t fullDh = dy1 - dy0;
    if (fullDw <= 0 || fullDh <= 0) return;

    int32_t rx0 = (dx0 > clipX0) ? dx0 : clipX0;
    int32_t ry0 = (dy0 > clipY0) ? dy0 : clipY0;
    int32_t rx1 = (dx1 < clipX1) ? dx1 : clipX1;
    int32_t ry1 = (dy1 < clipY1) ? dy1 : clipY1;
    if (rx0 >= rx1 || ry0 >= ry1) return;

    uint32_t srcSw = (uint32_t)(sx1 - sx0);
    uint32_t srcSh = (uint32_t)(sy1 - sy0);
    uint32_t fmt   = srcRes->Format;
    HTN11_YUV_COEFFS yc = Htn11GetYuvCoeffs(st->UseBt709 != 0u, st->FullRange != 0u);
    int useAlpha = (st->HasAlpha && st->Alpha < 0.996f);
    uint32_t aMul = useAlpha ? (uint32_t)Htn11FloatToU8(st->Alpha) : 255u;

#if defined(__aarch64__) && defined(__ARM_NEON)
    /* Ultra-fast 1:1 unrotated NV12 -> BGRA/RGBA NEON path */
    if (fmt == 103u && !useAlpha && st->Rotation == 0u && !st->FlipH && !st->FlipV &&
        srcSw == (uint32_t)fullDw && srcSh == (uint32_t)fullDh && ((sx0 & 1) == 0)) {
        const uint8_t *uvPlane = srcBase + (size_t)srcH * srcPitch;
        uint32_t spanW = (uint32_t)(rx1 - rx0);
        uint32_t srcOffX = (uint32_t)(sx0 + (rx0 - dx0));
        if ((srcOffX & 1u) == 0u) {
            for (int32_t y = ry0; y < ry1; y++) {
                uint32_t sy = (uint32_t)(sy0 + (y - dy0));
                const uint8_t *yRow  = srcBase + (size_t)sy * srcPitch + srcOffX;
                const uint8_t *uvRow = uvPlane + (size_t)(sy >> 1) * srcPitch + srcOffX;
                uint8_t *dRow = dstBase + (size_t)y * dstPitch + (size_t)rx0 * 4u;
                Htn11Nv12RowToRgb32Neon(dRow, yRow, uvRow, spanW, &yc, dstRgba);
            }
            return;
        }
    }
#endif

    const uint8_t *uvPlane = srcBase + (size_t)srcH * srcPitch;
    int srcRgba = Htn11IsRgbaFmt(fmt);
    uint64_t stepU = ((uint64_t)srcSw << 16) / (uint32_t)fullDw;
    uint64_t stepV = ((uint64_t)srcSh << 16) / (uint32_t)fullDh;

    /* Fast division-free scaled unrotated NV12 -> BGRA/RGBA path (common for windowed 1080p/4K video) */
    if (fmt == 103u && !useAlpha && st->Rotation == 0u && !st->FlipH && !st->FlipV) {
        uint64_t uStart = ((uint64_t)sx0 << 16) + (uint64_t)(rx0 - dx0) * stepU;
        for (int32_t y = ry0; y < ry1; y++) {
            uint32_t *dRow = (uint32_t *)(dstBase + (size_t)y * dstPitch);
            uint32_t vy = (uint32_t)sy0 + (uint32_t)(((uint64_t)(y - dy0) * stepV) >> 16);
            if (vy >= srcH) vy = srcH - 1u;
            const uint8_t *yRow  = srcBase + (size_t)vy * srcPitch;
            const uint8_t *uvRow = uvPlane + (size_t)(vy >> 1) * srcPitch;
            uint64_t uAcc = uStart;
            for (int32_t x = rx0; x < rx1; x++) {
                uint32_t ux = (uint32_t)(uAcc >> 16);
                uAcc += stepU;
                if (ux >= srcW) ux = srcW - 1u;
                uint32_t uvX = ux & ~1u;
                dRow[x] = Htn11YuvToPixel32(yRow[ux], uvRow[uvX], uvRow[uvX + 1u], 255u, &yc, dstRgba);
            }
        }
        return;
    }

    uint64_t stepU_rot = ((uint64_t)srcSw << 16) / (uint32_t)fullDh;
    uint64_t stepV_rot = ((uint64_t)srcSh << 16) / (uint32_t)fullDw;
    for (int32_t y = ry0; y < ry1; y++) {
        uint32_t *dRow = (uint32_t *)(dstBase + (size_t)y * dstPitch);
        uint32_t vIdx = (uint32_t)(y - dy0);
        if (st->FlipV) vIdx = (uint32_t)fullDh - 1u - vIdx;

        for (int32_t x = rx0; x < rx1; x++) {
            uint32_t uIdx = (uint32_t)(x - dx0);
            if (st->FlipH) uIdx = (uint32_t)fullDw - 1u - uIdx;

            uint32_t ux, vy;
            if (st->Rotation == 1u) { /* 90 CW */
                ux = (uint32_t)sx0 + (uint32_t)(((uint64_t)vIdx * stepU_rot) >> 16);
                vy = (uint32_t)sy0 + (uint32_t)(((uint64_t)((uint32_t)fullDw - 1u - uIdx) * stepV_rot) >> 16);
            } else if (st->Rotation == 2u) { /* 180 */
                ux = (uint32_t)sx0 + (uint32_t)(((uint64_t)((uint32_t)fullDw - 1u - uIdx) * stepU) >> 16);
                vy = (uint32_t)sy0 + (uint32_t)(((uint64_t)((uint32_t)fullDh - 1u - vIdx) * stepV) >> 16);
            } else if (st->Rotation == 3u) { /* 270 CW */
                ux = (uint32_t)sx0 + (uint32_t)(((uint64_t)((uint32_t)fullDh - 1u - vIdx) * stepU_rot) >> 16);
                vy = (uint32_t)sy0 + (uint32_t)(((uint64_t)uIdx * stepV_rot) >> 16);
            } else {
                ux = (uint32_t)sx0 + (uint32_t)(((uint64_t)uIdx * stepU) >> 16);
                vy = (uint32_t)sy0 + (uint32_t)(((uint64_t)vIdx * stepV) >> 16);
            }
            if (ux >= srcW) ux = srcW - 1u;
            if (vy >= srcH) vy = srcH - 1u;

            uint32_t px;
            if (fmt == 103u) { /* NV12 */
                const uint8_t *yRow  = srcBase + (size_t)vy * srcPitch;
                const uint8_t *uvRow = uvPlane + (size_t)(vy >> 1) * srcPitch;
                uint32_t uvX = ux & ~1u;
                px = Htn11YuvToPixel32(yRow[ux], uvRow[uvX], uvRow[uvX + 1u], 255u, &yc, dstRgba);
            } else if (fmt == 104u) { /* P010: 16-bit LE with 10-bit data in MSBs */
                const uint16_t *yRow  = (const uint16_t *)(srcBase + (size_t)vy * srcPitch);
                const uint16_t *uvRow = (const uint16_t *)(uvPlane + (size_t)(vy >> 1) * srcPitch);
                uint32_t uvX = ux & ~1u;
                px = Htn11YuvToPixel32(yRow[ux] >> 8, uvRow[uvX] >> 8, uvRow[uvX + 1u] >> 8, 255u, &yc, dstRgba);
            } else if (fmt == 107u) { /* YUY2: Y0 U0 Y1 V0 per 2 pixels */
                const uint8_t *pPair = srcBase + (size_t)vy * srcPitch + (size_t)(ux & ~1u) * 2u;
                int32_t yVal = (ux & 1u) ? pPair[2] : pPair[0];
                px = Htn11YuvToPixel32(yVal, pPair[1], pPair[3], 255u, &yc, dstRgba);
            } else if (fmt == 100u) { /* AYUV: V U Y A in memory */
                const uint8_t *p = srcBase + (size_t)vy * srcPitch + (size_t)ux * 4u;
                px = Htn11YuvToPixel32(p[2], p[1], p[0], p[3], &yc, dstRgba);
            } else if (fmt == 24u) { /* R10G10B10A2_UNORM */
                uint32_t raw = ((const uint32_t *)(srcBase + (size_t)vy * srcPitch))[ux];
                uint32_t r = (raw & 0x3FFu) >> 2;
                uint32_t g = ((raw >> 10) & 0x3FFu) >> 2;
                uint32_t b = ((raw >> 20) & 0x3FFu) >> 2;
                uint32_t a = ((raw >> 30) & 0x3u) * 85u;
                px = dstRgba ? ((a << 24) | (b << 16) | (g << 8) | r)
                             : ((a << 24) | (r << 16) | (g << 8) | b);
            } else { /* 32-bit BGRA / BGRX / RGBA */
                px = ((const uint32_t *)(srcBase + (size_t)vy * srcPitch))[ux];
                if (fmt == 88u || fmt == 93u) px |= 0xFF000000u;
                if ((srcRgba != 0) != (dstRgba != 0)) {
                    px = (px & 0xFF00FF00u) | ((px & 0x000000FFu) << 16) | ((px >> 16) & 0x000000FFu);
                }
            }

            if (useAlpha) {
                uint32_t dstPx = dRow[x];
                uint32_t ia = 255u - aMul;
                uint32_t c0 = ((px & 0xFFu) * aMul + (dstPx & 0xFFu) * ia + 128u) >> 8;
                uint32_t c1 = (((px >> 8) & 0xFFu) * aMul + ((dstPx >> 8) & 0xFFu) * ia + 128u) >> 8;
                uint32_t c2 = (((px >> 16) & 0xFFu) * aMul + ((dstPx >> 16) & 0xFFu) * ia + 128u) >> 8;
                dRow[x] = 0xFF000000u | (c2 << 16) | (c1 << 8) | c0;
            } else {
                dRow[x] = px;
            }
        }
    }
}

static HRESULT APIENTRY Htn11VideoProcessorBlt(
    D3D10DDI_HDEVICE hDev,
    D3D11_1DDI_HVIDEOPROCESSOR hVp,
    D3D11_1DDI_HVIDEOPROCESSOROUTPUTVIEW hOutputView,
    uint32_t OutputFrame,
    uint32_t StreamCount,
    const D3D11_1DDI_VIDEO_PROCESSOR_STREAM *pStreams)
{
    (void)hDev; (void)OutputFrame;
    HTN11_VIDEO_PROCESSOR *vp  = (HTN11_VIDEO_PROCESSOR *)hVp.pDrvPrivate;
    HTN11_VP_OUTPUT_VIEW  *ov  = (HTN11_VP_OUTPUT_VIEW  *)hOutputView.pDrvPrivate;
    if (!vp || vp->Magic != HTN11_VP_MAGIC || !ov || ov->Magic != HTN11_VPOV_MAGIC) return E_INVALIDARG;
    HTN11_RESOURCE *dst = ov->pRes;
    if (!dst || dst->Magic != HTN11_RESOURCE_MAGIC || !dst->CpuPtr) return S_OK;

    uint8_t *dstBase = NULL;
    uint32_t dstW = 0u, dstH = 0u, dstPitch = 0u;
    if (!Htn11GetSubresourceSlice(dst, ov->MipSlice, ov->FirstArraySlice, &dstBase, &dstW, &dstH, &dstPitch)) {
        return S_OK;
    }

    int32_t clipX0 = vp->HasTargetRect ? vp->TargetRect.left   : 0;
    int32_t clipY0 = vp->HasTargetRect ? vp->TargetRect.top    : 0;
    int32_t clipX1 = vp->HasTargetRect ? vp->TargetRect.right  : (int32_t)dstW;
    int32_t clipY1 = vp->HasTargetRect ? vp->TargetRect.bottom : (int32_t)dstH;
    if (clipX0 < 0) clipX0 = 0; if (clipY0 < 0) clipY0 = 0;
    if (clipX1 > (int32_t)dstW) clipX1 = (int32_t)dstW;
    if (clipY1 > (int32_t)dstH) clipY1 = (int32_t)dstH;
    if (clipX0 >= clipX1 || clipY0 >= clipY1) return S_OK;

    if (dst->Format == 103u && StreamCount > 0u && pStreams) {
        /* NV12 -> NV12 direct copy for pass-through video processing pipelines */
        for (uint32_t i = 0u; i < StreamCount && i < HTN11_VP_MAX_STREAMS; i++) {
            if (!pStreams[i].Enable) continue;
            HTN11_VP_INPUT_VIEW *iv = (HTN11_VP_INPUT_VIEW *)pStreams[i].hInputSurface.pDrvPrivate;
            if (!iv || iv->Magic != HTN11_VPIV_MAGIC || !iv->pRes || iv->pRes->Magic != HTN11_RESOURCE_MAGIC) continue;
            if (iv->pRes->Format == 103u) {
                Htn11CopySubresourceRect(dst, ov->MipSlice, ov->FirstArraySlice,
                                         (uint32_t)clipX0, (uint32_t)clipY0,
                                         (uint32_t)(clipX1 - clipX0), (uint32_t)(clipY1 - clipY0),
                                         iv->pRes, iv->MipSlice, iv->FirstArraySlice,
                                         0u, 0u, iv->pRes->Width, iv->pRes->Height);
            }
        }
        if (ov->MipSlice == 0u) Htn11MarkDirty(dst, clipX0, clipY0, clipX1, clipY1);
        return S_OK;
    }

    if (dst->Bpp != 4u) return S_OK;
    int dstRgba = Htn11IsRgbaFmt(dst->Format);

    /* Fill target rect with configured background color unless stream 0 covers it opaquely */
    int skipBg = 0;
    if (StreamCount == 1u && pStreams && pStreams[0].Enable && !vp->Streams[0].HasAlpha) {
        const HTN11_VP_STREAM_STATE *st0 = &vp->Streams[0];
        if (!st0->HasDstRect ||
            (st0->DstRect.left <= clipX0 && st0->DstRect.top <= clipY0 &&
             st0->DstRect.right >= clipX1 && st0->DstRect.bottom >= clipY1)) {
            skipBg = 1;
        }
    }
    if (!skipBg) {
        uint32_t bgPx;
        if (vp->BgIsYCbCr) {
            HTN11_YUV_COEFFS yc = Htn11GetYuvCoeffs(vp->OutBt709 != 0u, vp->OutFullRange != 0u);
            bgPx = Htn11YuvToPixel32(Htn11FloatToU8(vp->BgColor[0]),
                                     Htn11FloatToU8(vp->BgColor[1]),
                                     Htn11FloatToU8(vp->BgColor[2]),
                                     Htn11FloatToU8(vp->BgColor[3]), &yc, dstRgba);
        } else {
            bgPx = Htn11PackColor(dst->Format, vp->BgColor);
        }
        if ((uint64_t)(clipX1 - clipX0) * (uint64_t)(clipY1 - clipY0) >= 16384ULL) {
            Htn11ParallelFill32(dstBase, dstPitch, (uint32_t)clipX0, (uint32_t)clipY0,
                                (uint32_t)clipX1, (uint32_t)clipY1, bgPx);
        } else {
            for (int32_t y = clipY0; y < clipY1; y++) {
                uint32_t *row = (uint32_t *)(dstBase + (size_t)y * dstPitch);
                for (int32_t x = clipX0; x < clipX1; x++) row[x] = bgPx;
            }
        }
    }

    if (pStreams) {
        for (uint32_t i = 0u; i < StreamCount && i < HTN11_VP_MAX_STREAMS; i++) {
            if (!pStreams[i].Enable) continue;
            HTN11_VP_INPUT_VIEW *iv = (HTN11_VP_INPUT_VIEW *)pStreams[i].hInputSurface.pDrvPrivate;
            if (!iv || iv->Magic != HTN11_VPIV_MAGIC || !iv->pRes ||
                iv->pRes->Magic != HTN11_RESOURCE_MAGIC || !iv->pRes->CpuPtr) {
                continue;
            }
            Htn11VpBlitStreamToRgb32(
                dstBase, dstPitch, dstRgba,
                iv->pRes, iv->MipSlice, iv->FirstArraySlice,
                &vp->Streams[i], clipX0, clipY0, clipX1, clipY1);
        }
    }

    if (ov->MipSlice == 0u) Htn11MarkDirty(dst, clipX0, clipY0, clipX1, clipY1);
    return S_OK;
}

static HRESULT APIENTRY Htn11RetrieveSubObject(
    D3D10DDI_HDEVICE hDevice,
    uint32_t SubDeviceID,
    SIZE_T ParamSize,
    void *pParams,
    SIZE_T OutputParamSize,
    void *pOutputParamsBuffer)
{
    (void)OutputParamSize; (void)pOutputParamsBuffer;
    HTN11_DEVICE *dev = (HTN11_DEVICE *)hDevice.pDrvPrivate;
    if (!dev || dev->Magic != HTN11_DEVICE_MAGIC) return E_INVALIDARG;

    if (SubDeviceID == D3D11_1DDI_VIDEO_FUNCTIONS ||
        SubDeviceID == D3DWDDM2_0DDI_VIDEO_FUNCTIONS ||
        SubDeviceID == D3DWDDM2_1DDI_VIDEO_FUNCTIONS) {
        if (!pParams || ParamSize < sizeof(D3D11_1DDI_VIDEO_INPUT)) return E_INVALIDARG;
        D3D11_1DDI_VIDEO_INPUT *in = (D3D11_1DDI_VIDEO_INPUT *)pParams;
        if (!in->pVideoDeviceFuncs) return E_INVALIDARG;

        uint32_t nSlots = (SubDeviceID == D3DWDDM2_1DDI_VIDEO_FUNCTIONS) ? 96u :
                          (SubDeviceID == D3DWDDM2_0DDI_VIDEO_FUNCTIONS) ? 94u : 81u;
        void **tbl = (void **)in->pVideoDeviceFuncs;
        for (uint32_t i = 0; i < nSlots; i++) {
            tbl[i] = (void *)Htn11HrOk;
        }
        /* Exact slot indices verified from WDK d3d10umddi.h */
        tbl[0]  = (void *)Htn11VideoGetDecoderProfileCount;
        tbl[2]  = (void *)Htn11VideoCheckDecoderFormat;
        tbl[3]  = (void *)Htn11VideoGetDecoderConfigCount;
        tbl[5]  = (void *)Htn11VideoGetDecoderConfigCount; /* GetVideoDecoderBufferTypeCount */
        tbl[7]  = (void *)Htn11CalcSize64; /* CalcPrivateVideoDecoderSize */
        tbl[14] = (void *)Htn11VideoCalcEnumSize;
        tbl[15] = (void *)Htn11VideoCreateEnum;
        tbl[16] = (void *)Htn11VideoDestroyEnum;
        tbl[17] = (void *)Htn11VideoCheckProcessorFormat;
        tbl[18] = (void *)Htn11VideoGetProcessorCaps;
        tbl[19] = (void *)Htn11VideoGetRateConvCaps;
        tbl[21] = (void *)Htn11VideoGetFilterRange;
        tbl[22] = (void *)Htn11VideoCalcVpSize;
        tbl[23] = (void *)Htn11VideoCreateVp;
        tbl[24] = (void *)Htn11VideoDestroyVp;
        tbl[25] = (void *)Htn11VpSetOutputTargetRect;
        tbl[26] = (void *)Htn11VpSetOutputBgColor;
        tbl[27] = (void *)Htn11VpSetOutputColorSpace;
        tbl[34] = (void *)Htn11VpSetStreamColorSpace;
        tbl[36] = (void *)Htn11VpSetStreamSourceRect;
        tbl[37] = (void *)Htn11VpSetStreamDestRect;
        tbl[38] = (void *)Htn11VpSetStreamAlpha;
        tbl[47] = (void *)Htn11VideoProcessorBlt;
        tbl[48] = (void *)Htn11CalcSize64; /* CalcPrivateVideoDecoderOutputViewSize */
        tbl[51] = (void *)Htn11VideoCalcInViewSize;
        tbl[52] = (void *)Htn11VideoCreateInView;
        tbl[53] = (void *)Htn11VideoDestroyInView;
        tbl[54] = (void *)Htn11VideoCalcOutViewSize;
        tbl[55] = (void *)Htn11VideoCreateOutView;
        tbl[56] = (void *)Htn11VideoDestroyOutView;
        tbl[60] = (void *)Htn11CalcSize64; /* CalcPrivateCryptoSessionSize */
        tbl[71] = (void *)Htn11CalcSize64; /* CalcPrivateAuthenticatedChannelSize */
        tbl[79] = (void *)Htn11VpSetStreamRotation;
        if (nSlots >= 94u) {
            tbl[84] = (void *)Htn11VideoQueryCapabilities;
            tbl[85] = (void *)Htn11VideoCheckFormatConversion;
            tbl[88] = (void *)Htn11VpSetStreamMirror;
            tbl[89] = (void *)Htn11VpSetOutputColorSpace1;
            tbl[90] = (void *)Htn11VpSetStreamColorSpace1;
            tbl[92] = (void *)Htn11VideoGetBehaviorHints;
        }

        InterlockedIncrement(&dev->VideoSubCount);
        return S_OK;
    }

    return E_NOTIMPL;
}

/* =========================================================================
 * Adapter DDI: CalcPrivateDeviceSize, CreateDevice, GetSupportedVersions, GetCaps
 * ========================================================================= */
static SIZE_T APIENTRY Htn11CalcPrivateDeviceSize(
    D3D10DDI_HADAPTER hAdapter, const D3D10DDIARG_CALCPRIVATEDEVICESIZE *pArgs)
{
    (void)hAdapter; (void)pArgs;
    return sizeof(HTN11_DEVICE);
}

static HRESULT APIENTRY Htn11CreateDevice(
    D3D10DDI_HADAPTER hAdapter, D3D10DDIARG_CREATEDEVICE *pArgs)
{
    HTN11_ADAPTER *adp = (HTN11_ADAPTER *)hAdapter.pDrvPrivate;
    if (!adp || adp->Magic != HTN11_ADAPTER_MAGIC || !pArgs || !pArgs->hDrvDevice.pDrvPrivate) {
        return E_INVALIDARG;
    }

    HTN11_DEVICE *dev = (HTN11_DEVICE *)pArgs->hDrvDevice.pDrvPrivate;
    memset(dev, 0, sizeof(*dev));
    dev->Magic              = HTN11_DEVICE_MAGIC;
    dev->pAdapter           = adp;
    dev->hRTDevice          = pArgs->hRTDevice;
    dev->hRTCoreLayer       = pArgs->hRTCoreLayer;
    dev->pKTCallbacks       = pArgs->pKTCallbacks;
    dev->pDXGIBaseCallbacks = pArgs->DXGIBaseDDI.pDXGIBaseCallbacks;
    dev->pUMCallbacks       = pArgs->pUMCallbacks;
    dev->Interface          = pArgs->Interface;
    dev->Version            = pArgs->Version;
    dev->CreateFlags        = pArgs->Flags;
    {
        wchar_t exePath[260];
        DWORD n = GetModuleFileNameW(NULL, exePath, 260u);
        if (n >= 7u && n < 260u) {
            const wchar_t *p = exePath + n - 7u;
            if ((p[0] == L'd' || p[0] == L'D') && (p[1] == L'w' || p[1] == L'W') &&
                (p[2] == L'm' || p[2] == L'M') && p[3] == L'.' &&
                (p[4] == L'e' || p[4] == L'E') && (p[5] == L'x' || p[5] == L'X') &&
                (p[6] == L'e' || p[6] == L'E') &&
                (n == 7u || p[-1] == L'\\' || p[-1] == L'/')) {
                dev->IsDwm = 1u;
            }
        }
    }
    dev->BlendFactor[0]     = 1.0f;
    dev->BlendFactor[1]     = 1.0f;
    dev->BlendFactor[2]     = 1.0f;
    dev->BlendFactor[3]     = 1.0f;
    dev->Topology           = 4u; /* TRIANGLELIST */

    InterlockedIncrement(&adp->CreateDevCount);

    /* Create WDDM 2.0 paging queue (optional; enables MakeResidentCb) */
    if (dev->pKTCallbacks) {
        PFN_CB_CREATEPAGINGQUEUE pfnCPQ =
            (PFN_CB_CREATEPAGINGQUEUE)dev->pKTCallbacks->Slots[D3DDDI_CB_CREATEPAGINGQUEUECB];
        if (pfnCPQ) {
            D3DDDICB_CREATEPAGINGQUEUE pq;
            memset(&pq, 0, sizeof(pq));
            if (SUCCEEDED(pfnCPQ(dev->hRTDevice.handle, &pq))) {
                dev->hPagingQueue      = pq.hPagingQueue;
                dev->hPagingSync       = pq.hSyncObject;
                dev->pPagingFenceCpuVa = pq.FenceValueCPUVirtualAddress;
            }
        }

        /* Create primary WDDM context (Node 0) with 64-byte 'HTNC' private data */
        HAOTIAN_CONTEXT_PRIV ctxPriv;
        memset(&ctxPriv, 0, sizeof(ctxPriv));
        ctxPriv.Magic         = HAOTIAN_CTX_PRIV_MAGIC;
        ctxPriv.Version       = 1u;
        ctxPriv.NodeOrdinal   = 0u;
        ctxPriv.CreationFlags = pArgs->Flags;

        HRESULT ctxHr = E_NOTIMPL;
        PFN_CB_CREATECONTEXTVIRTUAL pfnCCV =
            (PFN_CB_CREATECONTEXTVIRTUAL)dev->pKTCallbacks->Slots[D3DDDI_CB_CREATECONTEXTVIRTUALCB];
        if (pfnCCV) {
            D3DDDICB_CREATECONTEXTVIRTUAL ccv;
            memset(&ccv, 0, sizeof(ccv));
            ccv.NodeOrdinal           = 0u;
            ccv.EngineAffinity        = 1u;
            ccv.Flags                 = 0u;
            ccv.pPrivateDriverData    = &ctxPriv;
            ccv.PrivateDriverDataSize = sizeof(ctxPriv);
            ctxHr = pfnCCV(dev->hRTDevice.handle, &ccv);
            if (SUCCEEDED(ctxHr)) dev->hContext = ccv.hContext;
        }
        if (!dev->hContext) {
            PFN_CB_CREATECONTEXT pfnCC =
                (PFN_CB_CREATECONTEXT)dev->pKTCallbacks->Slots[D3DDDI_CB_CREATECONTEXTCB];
            if (pfnCC) {
                D3DDDICB_CREATECONTEXT cc;
                memset(&cc, 0, sizeof(cc));
                cc.NodeOrdinal           = 0u;
                cc.EngineAffinity        = 1u;
                cc.Flags                 = 0u;
                cc.pPrivateDriverData    = &ctxPriv;
                cc.PrivateDriverDataSize = sizeof(ctxPriv);
                ctxHr = pfnCC(dev->hRTDevice.handle, &cc);
                if (SUCCEEDED(ctxHr)) dev->hContext = cc.hContext;
            }
        }
        dev->CtxHr = (uint32_t)ctxHr;
    }

    /* Populate exact WDK Device Function Table (verified against WDK d3d10umddi.h + qcdx11um850.dll @ 0x180017d68!):
     *   D3D10PSGP is NOT defined in retail d3d11.dll -> slots >= 103 shift down by 2!
     *   WDDM 2.0 R9 (0x000B0020): 168 slots (0x540 bytes: 0..167) — writing 170 overflows 16 bytes into d3d11!CDevice!
     *   WDDM 1.3    (0x000B0010/11): 164 slots (0x520 bytes: 0..163)
     *   D3D11.1     (0x000B000F):    155 slots (0x4d8 bytes: 0..154) */
    int isWddm20 = (pArgs->Interface >= D3DWDDM2_0_DDI_INTERFACE_VER);
    int isWddm13 = (pArgs->Interface >= D3DWDDM1_3_DDI_INTERFACE_VER);
    uint32_t nDevSlots = isWddm20 ? 168u : (isWddm13 ? 164u : 155u);
    if (pArgs->pDeviceFuncs) {
        void **f = (void **)pArgs->pDeviceFuncs;
        for (uint32_t i = 0; i < nDevSlots; i++) {
            f[i] = (void *)Htn11VoidNoop;
        }

        /* Exact slot assignments verified against retail d3d11.dll + qcdx11um850.dll (no D3D10PSGP!) */
        f[0]   = (void *)Htn11ResourceUpdateSubresourceUP; /* pfnDefaultConstantBufferUpdateSubresourceUP */
        f[1]   = (void *)Htn11VsSetConstantBuffers;
        f[2]   = (void *)Htn11PsSetShaderResources;
        f[3]   = (void *)Htn11PsSetShader;
        f[4]   = (void *)Htn11PsSetSamplers;
        f[5]   = (void *)Htn11VsSetShader;
        f[6]   = (void *)Htn11DrawIndexed;
        f[7]   = (void *)Htn11Draw;
        f[8]   = (void *)Htn11ResourceMap;                 /* pfnDynamicIABufferMapNoOverwrite */
        f[9]   = (void *)Htn11ResourceUnmap;               /* pfnDynamicIABufferUnmap */
        f[10]  = (void *)Htn11ResourceMap;                 /* pfnDynamicConstantBufferMapDiscard */
        f[11]  = (void *)Htn11ResourceMap;                 /* pfnDynamicIABufferMapDiscard */
        f[12]  = (void *)Htn11ResourceUnmap;               /* pfnDynamicConstantBufferUnmap */
        f[13]  = (void *)Htn11PsSetConstantBuffers;
        f[14]  = (void *)Htn11IaSetInputLayout;
        f[15]  = (void *)Htn11IaSetVertexBuffers;
        f[16]  = (void *)Htn11IaSetIndexBuffer;
        f[17]  = (void *)Htn11DrawIndexedInstanced;
        f[18]  = (void *)Htn11DrawInstanced;
        f[19]  = (void *)Htn11ResourceMap;                 /* pfnDynamicResourceMapDiscard */
        f[20]  = (void *)Htn11ResourceUnmap;               /* pfnDynamicResourceUnmap */
        f[23]  = (void *)Htn11IaSetTopology;
        f[24]  = (void *)Htn11ResourceMap;                 /* pfnStagingResourceMap */
        f[25]  = (void *)Htn11ResourceUnmap;               /* pfnStagingResourceUnmap */
        f[26]  = (void *)Htn11VsSetShaderResources;
        f[27]  = (void *)Htn11VsSetSamplers;
        f[30]  = (void *)Htn11SetRenderTargets;
        f[33]  = (void *)Htn11SetBlendState;
        f[35]  = (void *)Htn11SetRasterizerState;
        f[36]  = (void *)Htn11QueryEnd;
        f[37]  = (void *)Htn11QueryBegin;
        f[38]  = (void *)Htn11ResourceCopyRegion;
        f[39]  = (void *)Htn11ResourceUpdateSubresourceUP;
        f[42]  = (void *)Htn11SetViewports;
        f[43]  = (void *)Htn11SetScissorRects;
        f[44]  = (void *)Htn11ClearRenderTargetView;
        f[47]  = (void *)Htn11QueryGetData;
        f[48]  = isWddm20 ? (void *)Htn11FlushWddm20 : (void *)Htn11VoidNoop; /* pfnFlush (BOOL in WDDM 2.0!) */
        f[49]  = (void *)Htn11GenMips;
        f[50]  = (void *)Htn11ResourceCopy;
        f[51]  = (void *)Htn11ResourceResolveSubresource;
        f[52]  = (void *)Htn11ResourceMap;
        f[53]  = (void *)Htn11ResourceUnmap;
        f[54]  = (void *)Htn11ResourceIsStagingBusy;
        f[55]  = (void *)Htn11RelocateDeviceFuncs;
        f[56]  = (void *)Htn11CalcPrivateResourceSize;
        f[57]  = (void *)Htn11CalcPrivateOpenedResourceSize;
        f[58]  = (void *)Htn11CreateResource;
        f[59]  = (void *)Htn11OpenResource;
        f[60]  = (void *)Htn11DestroyResource;
        f[61]  = (void *)Htn11CalcPrivateSrvSize;
        f[62]  = (void *)Htn11CreateSrv;
        f[63]  = (void *)Htn11DestroySrv;
        f[64]  = (void *)Htn11CalcPrivateRtvSize;
        f[65]  = (void *)Htn11CreateRtv;
        f[66]  = (void *)Htn11DestroyRtv;
        f[67]  = (void *)Htn11CalcSize64;                  /* CalcPrivateDepthStencilViewSize */
        f[70]  = (void *)Htn11CalcPrivateElementLayoutSize;
        f[71]  = (void *)Htn11CreateElementLayout;
        f[72]  = (void *)Htn11DestroyElementLayout;
        f[73]  = (void *)Htn11CalcPrivateBlendStateSize;
        f[74]  = (void *)Htn11CreateBlendState;
        f[75]  = (void *)Htn11DestroyBlendState;
        f[76]  = (void *)Htn11CalcSize64;                  /* CalcPrivateDepthStencilStateSize */
        f[79]  = (void *)Htn11CalcPrivateRasterizerStateSize;
        f[80]  = (void *)Htn11CreateRasterizerState;
        f[81]  = (void *)Htn11DestroyRasterizerState;
        f[82]  = (void *)Htn11CalcPrivateShaderSize;
        f[83]  = (void *)Htn11CreateVertexShader;
        f[85]  = (void *)Htn11CreatePixelShader;
        f[86]  = (void *)Htn11CalcSize64;                  /* CalcPrivateGSWithSOSize */
        f[88]  = (void *)Htn11DestroyShader;
        f[89]  = (void *)Htn11CalcPrivateSamplerSize;
        f[90]  = (void *)Htn11CreateSampler;
        f[91]  = (void *)Htn11DestroySampler;
        f[92]  = (void *)Htn11CalcPrivateQuerySize;
        f[93]  = (void *)Htn11CreateQuery;
        f[94]  = (void *)Htn11DestroyQuery;
        f[95]  = (void *)Htn11CheckFormatSupport;
        f[96]  = isWddm13 ? (void *)Htn11CheckMsaaWddm13 : (void *)Htn11CheckMsaa11_1;
        f[97]  = (void *)Htn11CheckCounterInfo;
        f[99]  = (void *)Htn11DestroyDevice;
        f[101] = (void *)Htn11ResourceCopy;                /* pfnResourceConvert */
        f[102] = (void *)Htn11ResourceCopyRegion;          /* pfnResourceConvertRegion */
        /* Slots >= 103 (retail d3d11.dll without D3D10PSGP; matches qcdx11um850.dll 0x1806260e0!) */
        f[116] = (void *)Htn11CheckDeferredContextHandleSizes; /* 0x3a0 */
        f[117] = (void *)Htn11CalcDeferredContextHandleSize;   /* 0x3a8 */
        f[118] = (void *)Htn11CalcSize64;                      /* 0x3b0 CalcPrivateDeferredContextSize */
        f[121] = (void *)Htn11CalcSize64;                      /* 0x3c8 CalcPrivateCommandListSize */
        f[124] = (void *)Htn11CalcSize64;                      /* 0x3e0 CalcPrivateTessellationShaderSize */
        f[125] = (void *)Htn11PsSetShaderWithIfaces;           /* 0x3e8 PsSetShaderWithIfaces */
        f[126] = (void *)Htn11VsSetShaderWithIfaces;           /* 0x3f0 VsSetShaderWithIfaces */
        f[136] = (void *)Htn11CalcSize64;                      /* 0x440 CalcPrivateUnorderedAccessViewSize */
        f[147] = (void *)Htn11HrOk;                            /* 0x498 RecycleCreateCommandList */
        f[148] = (void *)Htn11HrOk;                            /* 0x4a0 RecycleCreateDeferredContext */
        f[152] = (void *)Htn11ResourceMap;                     /* 0x4c0 DynamicConstantBufferMapNoOverwrite */
        f[153] = (void *)Htn11CheckDirectFlipSupport;          /* 0x4c8 CheckDirectFlipSupport */
        f[154] = (void *)Htn11ClearView;                       /* 0x4d0 ClearView */
        if (isWddm20) {
            f[166] = (void *)Htn11HrNotImpl;                   /* 0x530 RetrieveShaderComment (matches qcdx11um850!) */
        }
    }

    /* Populate DXGI Base Functions (21 slots for DXGI 1.4 / WDDM 2.0, 18 slots for DXGI 1.3 / WDDM 1.3, 15 for DXGI 1.2) */
    if (pArgs->DXGIBaseDDI.pDXGIDDIBaseFunctions) {
        uint32_t nDxgi = isWddm20 ? 21u : (isWddm13 ? 18u : 15u);
        void **dx = (void **)pArgs->DXGIBaseDDI.pDXGIDDIBaseFunctions;
        for (uint32_t i = 0; i < nDxgi; i++) {
            dx[i] = (void *)Htn11HrOk;
        }
        dx[0]  = (void *)Htn11DxgiPresent;
        dx[1]  = (void *)Htn11DxgiGetGammaCaps;
        dx[4]  = (void *)Htn11DxgiQueryResourceResidency;
        dx[5]  = (void *)Htn11DxgiRotateResourceIdentities;
        dx[6]  = (void *)Htn11DxgiBlt;
        dx[8]  = (void *)Htn11DxgiBlt1;
        dx[11] = (void *)Htn11DxgiGetMpoCaps;
        dx[12] = (void *)Htn11HrNotImpl;                       /* GetMultiplaneOverlayGroupCaps */
        dx[14] = (void *)Htn11HrNotImpl;                       /* PresentMultiplaneOverlay */
        if (isWddm13) {
            dx[16] = (void *)Htn11DxgiPresent1;
            dx[17] = (void *)Htn11DxgiCheckPresentDurationSupport;
        }
        if (isWddm20) {
            dx[19] = (void *)Htn11HrNotImpl;                   /* CheckMultiplaneOverlayColorSpaceSupport */
            dx[20] = (void *)Htn11HrNotImpl;                   /* PresentMultiplaneOverlay1 */
        }
    }

    /* Register RetrieveSubObject for D3D11_CREATE_DEVICE_VIDEO_SUPPORT */
    if (pArgs->ppfnRetrieveSubObject) {
        *pArgs->ppfnRetrieveSubObject = Htn11RetrieveSubObject;
    }

    return S_OK;
}

static HRESULT APIENTRY Htn11CloseAdapter(D3D10DDI_HADAPTER hAdapter)
{
    HTN11_ADAPTER *adp = (HTN11_ADAPTER *)hAdapter.pDrvPrivate;
    if (adp && adp->Magic == HTN11_ADAPTER_MAGIC) {
        adp->Magic = 0u;
        free(adp);
    }
    return S_OK;
}

static HRESULT APIENTRY Htn11GetSupportedVersions(
    D3D10DDI_HADAPTER hAdapter, uint32_t *puEntries, uint64_t *pSupportedDDIInterfaceVersions)
{
    HTN11_ADAPTER *adp = (HTN11_ADAPTER *)hAdapter.pDrvPrivate;
    if (!puEntries) return E_INVALIDARG;
    if (adp && adp->Magic == HTN11_ADAPTER_MAGIC) {
        InterlockedIncrement(&adp->GetVerCount);
    }

    static const uint64_t kVersions[] = {
        D3DWDDM2_0_DDI_SUPPORTED,
        D3DWDDM1_3_R9_DDI_SUPPORTED,
        D3DWDDM1_3_DDI_SUPPORTED,
        D3D11_1_DDI_SUPPORTED
    };
    const uint32_t count = (uint32_t)(sizeof(kVersions) / sizeof(kVersions[0]));

    if (!pSupportedDDIInterfaceVersions) {
        *puEntries = count;
        return S_OK;
    }
    if (*puEntries < count) {
        *puEntries = count;
        return HRESULT_FROM_WIN32(ERROR_INSUFFICIENT_BUFFER);
    }
    memcpy(pSupportedDDIInterfaceVersions, kVersions, sizeof(kVersions));
    *puEntries = count;
    return S_OK;
}

static HRESULT APIENTRY Htn11GetCaps(
    D3D10DDI_HADAPTER hAdapter, const D3D10_2DDIARG_GETCAPS *pData)
{
    HTN11_ADAPTER *adp = (HTN11_ADAPTER *)hAdapter.pDrvPrivate;
    if (!pData || !pData->pData) return E_INVALIDARG;
    if (adp && adp->Magic == HTN11_ADAPTER_MAGIC) {
        InterlockedIncrement(&adp->GetCapsCount);
        InterlockedExchange(&adp->LastCapsType, (LONG)pData->Type);
    }

    switch (pData->Type) {
    case D3D11DDICAPS_THREADING:
        if (pData->DataSize < 4u) return E_INVALIDARG;
        *(uint32_t *)pData->pData = 0x1u; /* D3D11DDICAPS_FREETHREADED */
        return S_OK;

    case D3D11DDICAPS_SHADER:
        if (pData->DataSize < 4u) return E_INVALIDARG;
        /* Match Qualcomm qcdx11um850.dll (0x180010f94): Compute/Raw/Structured (0x02).
         * Setting reserved/FL12 bits here without full D3D11 FL12_1 DDIs causes d3d11.dll
         * to reject the adapter at GetCaps() before CalcPrivateDeviceSize (breaking DWM). */
        *(uint32_t *)pData->pData = 0x02u;
        return S_OK;

    case D3D11DDICAPS_3DPIPELINESUPPORT:
        if (pData->DataSize < 4u) return E_INVALIDARG;
        /* Exact match to Qualcomm qcdx11um850.dll (0x180010f50..0x180010f6c): FL 9_1..11_1 (0x7F).
         * DX12.1 (FL 12_1) is exposed natively via haotiand3d12.dll (D3D12 UMD). */
        *(uint32_t *)pData->pData = 0x7Fu;
        return S_OK;

    case D3D11_1DDICAPS_D3D11_OPTIONS:
        if (pData->DataSize < 8u) return E_INVALIDARG;
        /* Required by d3d11.dll @ 0x18003ebc8 ("FL11.1 driver doesn't support logic ops") & matches qcdx11um850.dll */
        ((uint32_t *)pData->pData)[0] = 1u; /* OutputMergerLogicOp = TRUE */
        ((uint32_t *)pData->pData)[1] = 0u; /* AssignDebugBinarySupport = FALSE */
        return S_OK;

    case D3D11_1DDICAPS_ARCHITECTURE_INFO:
        if (pData->DataSize < 4u) return E_INVALIDARG;
        *(uint32_t *)pData->pData = 1u; /* TileBasedDeferredRenderer = TRUE (Adreno 830 TBDR) */
        return S_OK;

    case D3D11_1DDICAPS_SHADER_MIN_PRECISION:
        if (pData->DataSize < 8u) return E_INVALIDARG;
        ((uint32_t *)pData->pData)[0] = 0x2u; /* 16-bit PS (matches qcdx11um850) */
        ((uint32_t *)pData->pData)[1] = 0x2u; /* 16-bit other stages */
        return S_OK;

    case D3DWDDM1_3DDICAPS_D3D11_OPTIONS1:
        if (pData->DataSize < 4u) return E_INVALIDARG;
        /* Exact match to Qualcomm qcdx11um850.dll (0x180011054): zero (no tiled resources) */
        memset(pData->pData, 0, pData->DataSize);
        return S_OK;

    case D3DWDDM2_0DDICAPS_D3D11_OPTIONS2:
        if (pData->DataSize < 4u) return E_INVALIDARG;
        /* Exact match to Qualcomm qcdx11um850.dll (0x18001112c): zero */
        memset(pData->pData, 0, pData->DataSize);
        return S_OK;

    case D3DWDDM1_3DDICAPS_MARKER:
        if (pData->DataSize < 4u) return E_INVALIDARG;
        *(uint32_t *)pData->pData = 0x1u; /* Matches qcdx11um850.dll (0x180011064) */
        return S_OK;

    case D3DWDDM2_0DDICAPS_MEMORY_ARCHITECTURE:
        if (pData->DataSize < 8u) return E_INVALIDARG;
        ((uint32_t *)pData->pData)[0] = 1u; /* UMA = TRUE */
        ((uint32_t *)pData->pData)[1] = 1u; /* CacheCoherent = TRUE */
        return S_OK;

    case D3DWDDM2_0DDICAPS_D3D11_OPTIONS3:
        if (pData->DataSize < 4u) return E_INVALIDARG;
        *(uint32_t *)pData->pData = 0u; /* VPAndRTArrayIndexFromAnyShaderFeedingRasterizer = FALSE */
        return S_OK;

    case D3DWDDM2_0DDICAPS_GPUVA_CAPS:
        if (pData->DataSize < 4u) return E_INVALIDARG;
        *(uint32_t *)pData->pData = (adp && adp->Priv.GpuVaBits >= 32u && adp->Priv.GpuVaBits <= 49u)
                                        ? adp->Priv.GpuVaBits : 40u;
        return S_OK;

    case D3DWDDM2_2DDICAPS_SHADERCACHE:
        if (pData->DataSize < 4u) return E_INVALIDARG;
        *(uint32_t *)pData->pData = 1u; /* Matches qcdx11um850.dll (0x1800111dc) */
        return S_OK;

    case D3DWDDM2_0DDICAPS_TEXTURE_LAYOUT:
    case D3DWDDM2_2DDICAPS_TEXTURE_LAYOUT:
        /* Exact match to Qualcomm qcdx11um850.dll (0x18001123c..0x180011298):
         * returns zeroed S_OK for 12-byte (3*u32) or 16-byte (4*u32) count queries, E_NOTIMPL otherwise. */
        if (pData->DataSize == 12u || pData->DataSize == 16u) {
            memset(pData->pData, 0, pData->DataSize);
            return S_OK;
        }
        return E_NOTIMPL;

    case D3DWDDM2_0DDICAPS_SWIZZLE_PATTERN:
    case D3DWDDM2_0DDICAPS_TEXTURE_LAYOUT1:
    case D3DWDDM2_2DDICAPS_SWIZZLE_PATTERN:
        /* Exact match to Qualcomm qcdx11um850.dll (returns E_NOTIMPL) */
        return E_NOTIMPL;

    default:
        return E_NOTIMPL;
    }
}

/* =========================================================================
 * Exported Entry Point: OpenAdapter10_2 (Matches Qualcomm qcdx11um850.dll)
 * ========================================================================= */
HRESULT APIENTRY OpenAdapter10_2(D3D10DDIARG_OPENADAPTER *pOpenData)
{
    if (!pOpenData || !pOpenData->pAdapterFuncs_2) return E_INVALIDARG;

    HTN11_ADAPTER *adp = (HTN11_ADAPTER *)calloc(1u, sizeof(HTN11_ADAPTER));
    if (!adp) return E_OUTOFMEMORY;

    adp->Magic             = HTN11_ADAPTER_MAGIC;
    adp->hRTAdapter        = pOpenData->hRTAdapter;
    adp->pAdapterCallbacks = pOpenData->pAdapterCallbacks;
    InterlockedIncrement(&g_OpenAdapterCount);
    adp->OpenCount = g_OpenAdapterCount;

    /* Query KMD private adapter info & emit early 'HO11' telemetry (matches qcdx11um850.dll) */
    Htn11QaiPing(adp, 0x31314F48u /* 'HO11' */, pOpenData->Interface, pOpenData->Version);
    if (adp->Priv.Magic != HAOTIAN_UMD_PRIV_MAGIC) {
        adp->Priv.Magic      = HAOTIAN_UMD_PRIV_MAGIC;
        adp->Priv.FbWidth    = 1440u;
        adp->Priv.FbHeight   = 3200u;
        adp->Priv.FbStride   = 1440u * 4u;
        adp->Priv.GpuVaBits  = 40u;
        adp->Priv.NumNodes   = 8u;
    }

    pOpenData->hAdapter.pDrvPrivate                 = adp;
    pOpenData->pAdapterFuncs_2->pfnCalcPrivateDeviceSize = Htn11CalcPrivateDeviceSize;
    pOpenData->pAdapterFuncs_2->pfnCreateDevice          = Htn11CreateDevice;
    pOpenData->pAdapterFuncs_2->pfnCloseAdapter          = Htn11CloseAdapter;
    pOpenData->pAdapterFuncs_2->pfnGetSupportedVersions  = Htn11GetSupportedVersions;
    pOpenData->pAdapterFuncs_2->pfnGetCaps               = Htn11GetCaps;
    return S_OK;
}

BOOL WINAPI DllMain(HINSTANCE hInst, DWORD reason, LPVOID reserved)
{
    (void)hInst; (void)reserved;
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(hInst);
    }
    return TRUE;
}
