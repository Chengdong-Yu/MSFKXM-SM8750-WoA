/* SPDX-License-Identifier: BSD-2-Clause-Patent
 *
 * haotiand3d11.h - Native DirectX 11 User-Mode Display Driver (UMD) ABI &
 *                  Qualcomm Adreno 830 KMD Shared Structures for Xiaomi 15 Pro.
 *
 * Strictly aligned to official WDK 10.0.16299.0 d3d10umddi.h (WDDM 2.0 / 11.1),
 * d3dumddi.h, dxgiddi.h, d3dukmdt.h, and Qualcomm qcdx11um850.dll.
 */
#ifndef HAOTIAND3D11_H
#define HAOTIAND3D11_H

#include <windows.h>
#include <stdint.h>
#include <stddef.h>

/* =========================================================================
 * Shared KMD <-> UMD Private Metadata (matches haotiangpu.h & haotiand3d12.h)
 * ========================================================================= */
typedef uint32_t D3DKMT_HANDLE;
typedef uint64_t D3DGPU_VIRTUAL_ADDRESS;
typedef uint64_t D3DGPU_SIZE_T;
typedef uint32_t D3DDDI_VIDEO_PRESENT_SOURCE_ID;

#define HAOTIAN_UMD_PRIV_MAGIC       0x554E5448u /* 'HTNU' */
#define HAOTIAN_ALLOC_PRIV_MAGIC     0x414E5448u /* 'HTNA' */
#define HAOTIAN_CTX_PRIV_MAGIC       0x434E5448u /* 'HTNC' */

typedef struct _HAOTIAN_CONTEXT_PRIV {
    uint32_t Magic;
    uint32_t Version;
    uint32_t NodeOrdinal;
    uint32_t QueueFlags;
    uint32_t CreationFlags;
    uint32_t Reserved[11];
} HAOTIAN_CONTEXT_PRIV;

_Static_assert(sizeof(HAOTIAN_CONTEXT_PRIV) == 0x40, "HAOTIAN_CONTEXT_PRIV must be 0x40 bytes");

typedef struct _HAOTIAN_UMD_ADAPTER_PRIV {
    uint32_t Magic;
    uint32_t Version;
    uint32_t WddmVersion;
    uint32_t ChipId;
    uint32_t NumNodes;
    uint32_t FbWidth;
    uint32_t FbHeight;
    uint32_t FbStride;
    uint32_t GpuVaBits;
    uint32_t GmemSize;
    uint32_t Reserved[6];
} HAOTIAN_UMD_ADAPTER_PRIV;

_Static_assert(sizeof(HAOTIAN_UMD_ADAPTER_PRIV) == 0x40, "HAOTIAN_UMD_ADAPTER_PRIV must be 0x40 bytes");

#define HAOTIAN_ALLOC_FLAG_PRIMARY    0x00000001u
#define HAOTIAN_ALLOC_FLAG_SHADOW     0x00000002u
#define HAOTIAN_ALLOC_FLAG_STAGING    0x00000004u
#define HAOTIAN_ALLOC_FLAG_GDI        0x00000008u
#define HAOTIAN_ALLOC_FLAG_CPUVISIBLE 0x00000010u
#define HAOTIAN_ALLOC_FLAG_CACHED     0x00000020u

typedef struct _HAOTIAN_ALLOC_PRIV {
    uint32_t Magic;
    uint32_t ResourceType;
    uint32_t Width;
    uint32_t Height;
    uint32_t Depth;
    uint32_t DxgiFormat;
    uint32_t Pitch;
    uint32_t Size;
    uint32_t MipLevels;
    uint32_t ArraySize;
    uint32_t SampleCount;
    uint32_t Flags;
    uint32_t VidPnSourceId;
    uint32_t RefreshNum;
    uint32_t RefreshDen;
    uint32_t Reserved;
} HAOTIAN_ALLOC_PRIV;

_Static_assert(sizeof(HAOTIAN_ALLOC_PRIV) == 0x40, "HAOTIAN_ALLOC_PRIV must be 0x40 bytes");

/* =========================================================================
 * KMD Escape Telemetry ABI (matches haotiangpu.h / a830_hw.c)
 * ========================================================================= */
#define HAOTIAN_GPU_ESC_MAGIC       0x48475055u
#define HAOTIAN_ESC_UMD11_DIAG      0x0009u
#define HAOTIAN_ESC_PRESENT_USERPTR 0x000Au
#define HAOTIAN_ESC_BOOST_HINT      0x000Bu

typedef struct _HAOTIAN_GPU_ESC_HDR {
    uint32_t Magic;
    uint32_t Op;
    uint32_t Status;
    uint32_t Reserved;
} HAOTIAN_GPU_ESC_HDR;

typedef struct _HAOTIAN_GPU_ESC_UMD11_DIAG {
    HAOTIAN_GPU_ESC_HDR Hdr;
    uint32_t OpenCount;
    uint32_t GetVerCount;
    uint32_t GetCapsCount;
    uint32_t LastCapsType;
    uint32_t CreateDevCount;
    uint32_t LastDevInterface;
    uint32_t LastDevFlags;
    uint32_t CtxHr;
    uint32_t VideoSubCount;
    uint32_t ResCreateCnt;
    uint32_t OpenResCnt;
    uint32_t DrawCnt;
    uint32_t PresentCnt;
    uint32_t BltCnt;
    uint32_t LastPresentHr;
    uint32_t LastDdiTag;
    uint32_t Lock2OkCnt;
    uint32_t Lock2FailCnt;
    uint32_t Lock2LastHr;
    uint32_t PresEscOkCnt;
    uint32_t FastDrawCnt;
    uint32_t IrDrawCnt;
    uint32_t LastIrInsns;
    uint32_t IrFailMask;
    uint32_t IrFailOps;
    uint32_t FastUs;
    uint32_t IrUs;
    uint32_t PresEscUs;
    uint32_t PresCbUs;
    uint32_t JitCompCnt;
    uint32_t JitDrawCnt;
    uint32_t IrFailOps2;
    uint32_t IrFailOps3;
    uint32_t PadDiag;
} HAOTIAN_GPU_ESC_UMD11_DIAG;

_Static_assert(sizeof(HAOTIAN_GPU_ESC_UMD11_DIAG) == 152u, "HAOTIAN_GPU_ESC_UMD11_DIAG must be 152 bytes");

typedef struct _HAOTIAN_GPU_ESC_PRESENT_USERPTR {
    HAOTIAN_GPU_ESC_HDR Hdr;
    uint64_t UserPtr;
    uint32_t SrcWidth;
    uint32_t SrcHeight;
    uint32_t SrcStride;
    uint32_t Format;            /* 0 = B8G8R8A8/X8, 1 = R8G8B8A8 */
    uint32_t NumDirtyRects;     /* 0 = full surface blit */
    uint32_t Flags;             /* bit0 = IsPrimary */
    int32_t  DirtyRects[16][4];
} HAOTIAN_GPU_ESC_PRESENT_USERPTR;

/* =========================================================================
 * Official WDK 10.0.16299.0 D3DDDI Kernel-Transition Callbacks & Structs
 * ========================================================================= */
typedef struct _D3DDDICB_QUERYADAPTERINFO {
    void    *pPrivateDriverData;
    uint32_t PrivateDriverDataSize;
} D3DDDICB_QUERYADAPTERINFO;

typedef struct _D3DDDICB_QUERYADAPTERINFO2 {
    uint32_t QueryType;
    void    *pPrivateDriverData;
    uint32_t PrivateDriverDataSize;
} D3DDDICB_QUERYADAPTERINFO2;

typedef struct _D3DDDI_ADAPTERCALLBACKS {
    HRESULT (APIENTRY *pfnQueryAdapterInfoCb)(HANDLE hAdapter, const D3DDDICB_QUERYADAPTERINFO *);
    HRESULT (APIENTRY *pfnGetMultisampleMethodListCb)(HANDLE hAdapter, void *);
    HRESULT (APIENTRY *pfnQueryAdapterInfoCb2)(HANDLE hAdapter, const D3DDDICB_QUERYADAPTERINFO2 *);
} D3DDDI_ADAPTERCALLBACKS;

typedef struct _D3DDDI_ALLOCATIONINFO2 {
    D3DKMT_HANDLE                  hAllocation;
    union {
        HANDLE                     hSection;
        const void                *pSystemMem;
    };
    void                          *pPrivateDriverData;
    uint32_t                       PrivateDriverDataSize;
    D3DDDI_VIDEO_PRESENT_SOURCE_ID VidPnSourceId;
    uint32_t                       Flags;
    D3DGPU_VIRTUAL_ADDRESS         GpuVirtualAddress;
    ULONG_PTR                      Reserved[6];
} D3DDDI_ALLOCATIONINFO2;

typedef struct _D3DDDI_OPENALLOCATIONINFO2 {
    D3DKMT_HANDLE          hAllocation;
    const void            *pPrivateDriverData;
    uint32_t               PrivateDriverDataSize;
    D3DGPU_VIRTUAL_ADDRESS GpuVirtualAddress;
    ULONG_PTR              Reserved[6];
} D3DDDI_OPENALLOCATIONINFO2;

typedef struct _D3DDDICB_ALLOCATE {
    const void             *pPrivateDriverData;
    uint32_t                PrivateDriverDataSize;
    HANDLE                  hResource;
    D3DKMT_HANDLE           hKMResource;
    uint32_t                NumAllocations;
    D3DDDI_ALLOCATIONINFO2 *pAllocationInfo2;
} D3DDDICB_ALLOCATE;

typedef struct _D3DDDICB_DEALLOCATE {
    HANDLE               hResource;
    uint32_t             NumAllocations;
    const D3DKMT_HANDLE *HandleList;
} D3DDDICB_DEALLOCATE;

typedef struct _D3DDDICB_LOCK {
    D3DKMT_HANDLE          hAllocation;
    uint32_t               PrivateDriverData;
    uint32_t               NumPages;
    const uint32_t        *pPages;
    void                  *pData;
    uint32_t               Flags;
    D3DGPU_VIRTUAL_ADDRESS GpuVirtualAddress;
} D3DDDICB_LOCK;

typedef struct _D3DDDICB_UNLOCK {
    uint32_t             NumAllocations;
    const D3DKMT_HANDLE *phAllocations;
} D3DDDICB_UNLOCK;

typedef struct _D3DDDICB_LOCK2 {
    D3DKMT_HANDLE hAllocation;
    uint32_t      Flags;
    void         *pData;
} D3DDDICB_LOCK2;

typedef struct _D3DDDICB_UNLOCK2 {
    D3DKMT_HANDLE hAllocation;
} D3DDDICB_UNLOCK2;

typedef struct _D3DDDICB_ESCAPE {
    HANDLE   hDevice;
    uint32_t Flags;
    void    *pPrivateDriverData;
    uint32_t PrivateDriverDataSize;
    HANDLE   hContext;
} D3DDDICB_ESCAPE;

typedef struct _D3DDDICB_CREATECONTEXT {
    uint32_t               NodeOrdinal;
    uint32_t               EngineAffinity;
    uint32_t               Flags;
    void                  *pPrivateDriverData;
    uint32_t               PrivateDriverDataSize;
    HANDLE                 hContext;
    void                  *pCommandBuffer;
    uint32_t               CommandBufferSize;
    void                  *pAllocationList;
    uint32_t               AllocationListSize;
    void                  *pPatchLocationList;
    uint32_t               PatchLocationListSize;
    D3DGPU_VIRTUAL_ADDRESS CommandBuffer;
} D3DDDICB_CREATECONTEXT;

typedef struct _D3DDDICB_CREATECONTEXTVIRTUAL {
    uint32_t NodeOrdinal;
    uint32_t EngineAffinity;
    uint32_t Flags;
    void    *pPrivateDriverData;
    uint32_t PrivateDriverDataSize;
    HANDLE   hContext;
} D3DDDICB_CREATECONTEXTVIRTUAL;

typedef struct _D3DDDICB_DESTROYCONTEXT {
    HANDLE hContext;
} D3DDDICB_DESTROYCONTEXT;

typedef struct _D3DDDICB_CREATEPAGINGQUEUE {
    uint32_t      Priority;
    D3DKMT_HANDLE hPagingQueue;
    D3DKMT_HANDLE hSyncObject;
    void         *FenceValueCPUVirtualAddress;
    uint32_t      PhysicalAdapterIndex;
} D3DDDICB_CREATEPAGINGQUEUE;

typedef struct _D3DDDI_DESTROYPAGINGQUEUE {
    D3DKMT_HANDLE hPagingQueue;
} D3DDDI_DESTROYPAGINGQUEUE;

typedef struct _D3DDDI_MAKERESIDENT {
    D3DKMT_HANDLE        hPagingQueue;
    uint32_t             NumAllocations;
    const D3DKMT_HANDLE *AllocationList;
    const uint32_t      *PriorityList;
    uint32_t             Flags;
    uint64_t             PagingFenceValue;
    uint64_t             NumBytesToTrim;
} D3DDDI_MAKERESIDENT;

typedef struct _D3DDDICB_EVICT {
    uint32_t             NumAllocations;
    const D3DKMT_HANDLE *AllocationList;
    uint32_t             Flags;
    uint64_t             NumBytesToTrim;
} D3DDDICB_EVICT;

typedef struct _D3DDDI_MAPGPUVIRTUALADDRESS {
    D3DKMT_HANDLE          hPagingQueue;
    D3DGPU_VIRTUAL_ADDRESS BaseAddress;
    D3DGPU_VIRTUAL_ADDRESS MinimumAddress;
    D3DGPU_VIRTUAL_ADDRESS MaximumAddress;
    D3DKMT_HANDLE          hAllocation;
    D3DGPU_SIZE_T          OffsetInPages;
    D3DGPU_SIZE_T          SizeInPages;
    uint64_t               Protection;
    uint64_t               DriverProtection;
    uint32_t               Reserved0;
    uint64_t               Reserved1;
    D3DGPU_VIRTUAL_ADDRESS VirtualAddress;
    uint64_t               PagingFenceValue;
} D3DDDI_MAPGPUVIRTUALADDRESS;

/* Exact slot indices from WDK 10.0.16299.0 d3dumddi.h D3DDDI_DEVICECALLBACKS */
typedef struct _D3DDDI_DEVICECALLBACKS {
    void *Slots[62];
} D3DDDI_DEVICECALLBACKS;

#define D3DDDI_CB_ALLOCATECB               0u
#define D3DDDI_CB_DEALLOCATECB             1u
#define D3DDDI_CB_LOCKCB                   7u
#define D3DDDI_CB_UNLOCKCB                 8u
#define D3DDDI_CB_ESCAPECB                 9u
#define D3DDDI_CB_CREATECONTEXTCB          14u
#define D3DDDI_CB_DESTROYCONTEXTCB         15u
#define D3DDDI_CB_MAKERESIDENTCB           29u
#define D3DDDI_CB_EVICTCB                  30u
#define D3DDDI_CB_WAITFORSYNCOBJFROMCPUCB  31u
#define D3DDDI_CB_CREATEPAGINGQUEUECB      35u
#define D3DDDI_CB_DESTROYPAGINGQUEUECB     36u
#define D3DDDI_CB_LOCK2CB                  37u
#define D3DDDI_CB_UNLOCK2CB                38u
#define D3DDDI_CB_MAPGPUVIRTUALADDRESSCB   41u
#define D3DDDI_CB_CREATECONTEXTVIRTUALCB   44u

typedef struct _D3DDDICB_WAITFORSYNCHRONIZATIONOBJECTFROMCPU {
    uint32_t             ObjectCount;
    const D3DKMT_HANDLE *ObjectHandleArray;
    const uint64_t      *FenceValueArray;
    HANDLE               hAsyncEvent;
    uint32_t             Flags;
} D3DDDICB_WAITFORSYNCHRONIZATIONOBJECTFROMCPU;

typedef HRESULT (APIENTRY *PFN_CB_WAITFORSYNCFROMCPU)(HANDLE, const D3DDDICB_WAITFORSYNCHRONIZATIONOBJECTFROMCPU *);

typedef HRESULT (APIENTRY *PFN_CB_ALLOCATE)(HANDLE, D3DDDICB_ALLOCATE *);
typedef HRESULT (APIENTRY *PFN_CB_DEALLOCATE)(HANDLE, const D3DDDICB_DEALLOCATE *);
typedef HRESULT (APIENTRY *PFN_CB_LOCK)(HANDLE, D3DDDICB_LOCK *);
typedef HRESULT (APIENTRY *PFN_CB_UNLOCK)(HANDLE, const D3DDDICB_UNLOCK *);
typedef HRESULT (APIENTRY *PFN_CB_ESCAPE)(HANDLE, const D3DDDICB_ESCAPE *);
typedef HRESULT (APIENTRY *PFN_CB_CREATECONTEXT)(HANDLE, D3DDDICB_CREATECONTEXT *);
typedef HRESULT (APIENTRY *PFN_CB_DESTROYCONTEXT)(HANDLE, const D3DDDICB_DESTROYCONTEXT *);
typedef HRESULT (APIENTRY *PFN_CB_MAKERESIDENT)(HANDLE, D3DDDI_MAKERESIDENT *);
typedef HRESULT (APIENTRY *PFN_CB_EVICT)(HANDLE, D3DDDICB_EVICT *);
typedef HRESULT (APIENTRY *PFN_CB_CREATEPAGINGQUEUE)(HANDLE, D3DDDICB_CREATEPAGINGQUEUE *);
typedef HRESULT (APIENTRY *PFN_CB_DESTROYPAGINGQUEUE)(HANDLE, const D3DDDI_DESTROYPAGINGQUEUE *);
typedef HRESULT (APIENTRY *PFN_CB_LOCK2)(HANDLE, D3DDDICB_LOCK2 *);
typedef HRESULT (APIENTRY *PFN_CB_UNLOCK2)(HANDLE, const D3DDDICB_UNLOCK2 *);
typedef HRESULT (APIENTRY *PFN_CB_MAPGPUVA)(HANDLE, D3DDDI_MAPGPUVIRTUALADDRESS *);
typedef HRESULT (APIENTRY *PFN_CB_CREATECONTEXTVIRTUAL)(HANDLE, D3DDDICB_CREATECONTEXTVIRTUAL *);

/* =========================================================================
 * Official WDK 10.0.16299.0 D3D10/11/WDDM 2.0 UMD Handles & Structs
 * ========================================================================= */
typedef struct _D3D10DDI_HRTADAPTER           { HANDLE handle; } D3D10DDI_HRTADAPTER;
typedef struct _D3D10DDI_HADAPTER             { void *pDrvPrivate; } D3D10DDI_HADAPTER;
typedef struct _D3D10DDI_HRTDEVICE            { HANDLE handle; } D3D10DDI_HRTDEVICE;
typedef struct _D3D10DDI_HDEVICE              { void *pDrvPrivate; } D3D10DDI_HDEVICE;
typedef struct _D3D10DDI_HRTCORELAYER         { HANDLE handle; } D3D10DDI_HRTCORELAYER;
typedef struct _D3D10DDI_HRTRESOURCE          { HANDLE handle; } D3D10DDI_HRTRESOURCE;
typedef struct _D3D10DDI_HRESOURCE            { void *pDrvPrivate; } D3D10DDI_HRESOURCE;
typedef struct _D3D10DDI_HKMRESOURCE          { uint32_t handle; } D3D10DDI_HKMRESOURCE;
typedef struct _D3D10DDI_HRENDERTARGETVIEW    { void *pDrvPrivate; } D3D10DDI_HRENDERTARGETVIEW;
typedef struct _D3D10DDI_HRTRENDERTARGETVIEW  { HANDLE handle; } D3D10DDI_HRTRENDERTARGETVIEW;
typedef struct _D3D10DDI_HSHADERRESOURCEVIEW  { void *pDrvPrivate; } D3D10DDI_HSHADERRESOURCEVIEW;
typedef struct _D3D10DDI_HRTSHADERRESOURCEVIEW{ HANDLE handle; } D3D10DDI_HRTSHADERRESOURCEVIEW;
typedef struct _D3D10DDI_HDEPTHSTENCILVIEW    { void *pDrvPrivate; } D3D10DDI_HDEPTHSTENCILVIEW;
typedef struct _D3D10DDI_HRTDEPTHSTENCILVIEW  { HANDLE handle; } D3D10DDI_HRTDEPTHSTENCILVIEW;
typedef struct _D3D11DDI_HUNORDEREDACCESSVIEW { void *pDrvPrivate; } D3D11DDI_HUNORDEREDACCESSVIEW;
typedef struct _D3D11DDI_HRTUNORDEREDACCESSVIEW{ HANDLE handle; } D3D11DDI_HRTUNORDEREDACCESSVIEW;
typedef struct _D3D10DDI_HBLENDSTATE          { void *pDrvPrivate; } D3D10DDI_HBLENDSTATE;
typedef struct _D3D10DDI_HRTBLENDSTATE        { HANDLE handle; } D3D10DDI_HRTBLENDSTATE;
typedef struct _D3D10DDI_HRASTERIZERSTATE     { void *pDrvPrivate; } D3D10DDI_HRASTERIZERSTATE;
typedef struct _D3D10DDI_HRTRASTERIZERSTATE   { HANDLE handle; } D3D10DDI_HRTRASTERIZERSTATE;
typedef struct _D3D10DDI_HELEMENTLAYOUT       { void *pDrvPrivate; } D3D10DDI_HELEMENTLAYOUT;
typedef struct _D3D10DDI_HRTELEMENTLAYOUT     { HANDLE handle; } D3D10DDI_HRTELEMENTLAYOUT;
typedef struct _D3D10DDI_HSHADER              { void *pDrvPrivate; } D3D10DDI_HSHADER;
typedef struct _D3D10DDI_HRTSHADER            { HANDLE handle; } D3D10DDI_HRTSHADER;
typedef struct _D3D10DDI_HSAMPLER             { void *pDrvPrivate; } D3D10DDI_HSAMPLER;
typedef struct _D3D10DDI_HRTSAMPLER           { HANDLE handle; } D3D10DDI_HRTSAMPLER;
typedef struct _D3D10DDI_HQUERY               { void *pDrvPrivate; } D3D10DDI_HQUERY;
typedef struct _D3D10DDI_HRTQUERY             { HANDLE handle; } D3D10DDI_HRTQUERY;

typedef UINT_PTR DXGI_DDI_HDEVICE;
typedef UINT_PTR DXGI_DDI_HRESOURCE;

/* Supported DDI versions (exact match to Qualcomm qcdx11um850.dll & d3d11.dll 0x18000a930) */
#define D3D11_1_DDI_INTERFACE_VERSION  0x000B000Fu
#define D3DWDDM1_3_DDI_INTERFACE_VER   0x000B0010u
#define D3DWDDM2_0_DDI_INTERFACE_VER   0x000B0020u

#define D3DWDDM2_0_DDI_SUPPORTED       0x000B002000090000ULL
#define D3DWDDM1_3_R9_DDI_SUPPORTED    0x000B001100090000ULL
#define D3DWDDM1_3_DDI_SUPPORTED       0x000B001000010000ULL
#define D3D11_1_DDI_SUPPORTED          0x000B000F0000000AULL

/* SubDevice IDs for RetrieveSubObject */
#define D3D11_1DDI_VIDEO_FUNCTIONS     2u
#define D3DWDDM2_0DDI_VIDEO_FUNCTIONS  3u
#define D3DWDDM2_1DDI_VIDEO_FUNCTIONS  5u

/* D3D10_2DDICAPS_TYPE */
#define D3D11DDICAPS_THREADING                     128u
#define D3D11DDICAPS_SHADER                        129u
#define D3D11DDICAPS_3DPIPELINESUPPORT             130u
#define D3D11_1DDICAPS_D3D11_OPTIONS               131u
#define D3D11_1DDICAPS_ARCHITECTURE_INFO           132u
#define D3D11_1DDICAPS_SHADER_MIN_PRECISION        134u
#define D3DWDDM1_3DDICAPS_D3D11_OPTIONS1           136u
#define D3DWDDM1_3DDICAPS_MARKER                   137u
#define D3DWDDM2_0DDICAPS_D3D11_OPTIONS2           143u
#define D3DWDDM2_0DDICAPS_MEMORY_ARCHITECTURE      145u
#define D3DWDDM2_0DDICAPS_TEXTURE_LAYOUT           149u
#define D3DWDDM2_0DDICAPS_SWIZZLE_PATTERN          150u
#define D3DWDDM2_0DDICAPS_D3D11_OPTIONS3           152u
#define D3DWDDM2_0DDICAPS_GPUVA_CAPS               153u
#define D3DWDDM2_0DDICAPS_TEXTURE_LAYOUT1          154u
#define D3DWDDM2_2DDICAPS_SHADERCACHE              155u
#define D3DWDDM2_2DDICAPS_TEXTURE_LAYOUT           156u
#define D3DWDDM2_2DDICAPS_SWIZZLE_PATTERN          157u

typedef struct _D3D10_2DDIARG_GETCAPS {
    uint32_t Type;
    void    *pInfo;
    void    *pData;
    uint32_t DataSize;
} D3D10_2DDIARG_GETCAPS;

/* DXGI DDI structs */
#define D3DDDI_MAX_BROADCAST_CONTEXT 64u

typedef struct _DXGIDDICB_PRESENT {
    D3DKMT_HANDLE  hSrcAllocation;
    D3DKMT_HANDLE  hDstAllocation;
    void          *pDXGIContext;
    HANDLE         hContext;
    uint32_t       BroadcastContextCount;
    HANDLE         BroadcastContext[D3DDDI_MAX_BROADCAST_CONTEXT];
    D3DKMT_HANDLE *BroadcastSrcAllocation;
    D3DKMT_HANDLE *BroadcastDstAllocation;
    uint32_t       PrivateDriverDataSize;
    void          *pPrivateDriverData;
    uint8_t        bOptimizeForComposition;
    uint8_t        Pad[3];
    int32_t        SyncIntervalOverrideValid;
    uint32_t       SyncIntervalOverride;
} DXGIDDICB_PRESENT;

typedef HRESULT (APIENTRY *PFNDDXGIDDI_PRESENTCB)(HANDLE hDevice, DXGIDDICB_PRESENT *);

typedef struct _DXGI_DDI_BASE_CALLBACKS {
    PFNDDXGIDDI_PRESENTCB pfnPresentCb;
    void                 *pfnPresentMultiplaneOverlayCb;
    void                 *pfnPresentMultiplaneOverlay1Cb;
} DXGI_DDI_BASE_CALLBACKS;

typedef struct _DXGI_DDI_BASE_ARGS {
    DXGI_DDI_BASE_CALLBACKS *pDXGIBaseCallbacks;
    void                    *pDXGIDDIBaseFunctions; /* DXGI1_4_DDI_BASE_FUNCTIONS* or DXGI1_2* */
} DXGI_DDI_BASE_ARGS;

typedef struct _DXGI_DDI_MODE_DESC {
    uint32_t Width;
    uint32_t Height;
    uint32_t Format;
    uint32_t RefreshNum;
    uint32_t RefreshDen;
    uint32_t ScanlineOrdering;
    uint32_t Rotation;
    uint32_t Scaling;
} DXGI_DDI_MODE_DESC;

typedef struct _DXGI_DDI_PRIMARY_DESC {
    uint32_t                       Flags;
    D3DDDI_VIDEO_PRESENT_SOURCE_ID VidPnSourceId;
    DXGI_DDI_MODE_DESC             ModeDesc;
    uint32_t                       DriverFlags;
} DXGI_DDI_PRIMARY_DESC;

typedef struct _DXGI_DDI_ARG_PRESENT {
    DXGI_DDI_HDEVICE   hDevice;
    DXGI_DDI_HRESOURCE hSurfaceToPresent;
    uint32_t           SrcSubResourceIndex;
    DXGI_DDI_HRESOURCE hDstResource;
    uint32_t           DstSubResourceIndex;
    void              *pDXGIContext;
    uint32_t           Flags;
    uint32_t           FlipInterval;
} DXGI_DDI_ARG_PRESENT;

typedef struct _DXGI_DDI_ARG_PRESENTSURFACE {
    DXGI_DDI_HRESOURCE hSurface;
    uint32_t           SubResourceIndex;
} DXGI_DDI_ARG_PRESENTSURFACE;

typedef struct _DXGI_DDI_ARG_PRESENT1 {
    DXGI_DDI_HDEVICE                   hDevice;
    const DXGI_DDI_ARG_PRESENTSURFACE *phSurfacesToPresent;
    uint32_t                           SurfacesToPresent;
    DXGI_DDI_HRESOURCE                 hDstResource;
    uint32_t                           DstSubResourceIndex;
    void                              *pDXGIContext;
    uint32_t                           Flags;
    uint32_t                           FlipInterval;
    uint32_t                           Reserved;
    const RECT                        *pDirtyRects;
    uint32_t                           DirtyRects;
    uint32_t                           BackBufferMultiplicity;
} DXGI_DDI_ARG_PRESENT1;

typedef struct _DXGI_DDI_ARG_BLT {
    DXGI_DDI_HDEVICE   hDevice;
    DXGI_DDI_HRESOURCE hDstResource;
    uint32_t           DstSubresource;
    uint32_t           DstLeft;
    uint32_t           DstTop;
    uint32_t           DstRight;
    uint32_t           DstBottom;
    DXGI_DDI_HRESOURCE hSrcResource;
    uint32_t           SrcSubresource;
    uint32_t           Flags;
    uint32_t           Rotate;
} DXGI_DDI_ARG_BLT;

typedef struct _DXGI_DDI_ARG_BLT1 {
    DXGI_DDI_HDEVICE   hDevice;
    DXGI_DDI_HRESOURCE hDstResource;
    uint32_t           DstSubresource;
    uint32_t           DstLeft;
    uint32_t           DstTop;
    uint32_t           DstRight;
    uint32_t           DstBottom;
    DXGI_DDI_HRESOURCE hSrcResource;
    uint32_t           SrcSubresource;
    uint32_t           SrcLeft;
    uint32_t           SrcTop;
    uint32_t           SrcRight;
    uint32_t           SrcBottom;
    uint32_t           Flags;
    uint32_t           Rotate;
} DXGI_DDI_ARG_BLT1;

typedef struct _DXGI_DDI_ARG_ROTATE_RESOURCE_IDENTITIES {
    DXGI_DDI_HDEVICE          hDevice;
    const DXGI_DDI_HRESOURCE *pResources;
    uint32_t                  Resources;
} DXGI_DDI_ARG_ROTATE_RESOURCE_IDENTITIES;

typedef struct _DXGI_DDI_ARG_QUERYRESOURCERESIDENCY {
    DXGI_DDI_HDEVICE          hDevice;
    const DXGI_DDI_HRESOURCE *pResources;
    uint32_t                 *pStatus;
    SIZE_T                    Resources;
} DXGI_DDI_ARG_QUERYRESOURCERESIDENCY;

typedef struct _DXGI_DDI_ARG_GET_GAMMA_CONTROL_CAPS {
    DXGI_DDI_HDEVICE hDevice;
    void            *pGammaCapabilities;
} DXGI_DDI_ARG_GET_GAMMA_CONTROL_CAPS;

typedef struct _DXGI_DDI_ARG_SETDISPLAYMODE {
    DXGI_DDI_HDEVICE   hDevice;
    DXGI_DDI_HRESOURCE hResource;
    uint32_t           SubResourceIndex;
} DXGI_DDI_ARG_SETDISPLAYMODE;

typedef struct _DXGI_DDI_ARG_GETMULTIPLANEOVERLAYCAPS {
    DXGI_DDI_HDEVICE hDevice;
    uint32_t         VidPnSourceId;
    uint32_t         MaxPlanes;
    uint32_t         NumCapabilityGroups;
} DXGI_DDI_ARG_GETMULTIPLANEOVERLAYCAPS;

/* Binary-verified against Qualcomm qcdx11um850.dll @ 0x180040a10..0x180040af0 */
typedef struct _DXGI_DDI_ARG_CHECKPRESENTDURATIONSUPPORT {
    DXGI_DDI_HDEVICE hDevice;                /* +0x00 */
    uint32_t         VidPnSourceId;          /* +0x08 */
    uint32_t         DesiredPresentDuration; /* +0x0C (in 100ns units) */
    uint32_t         ClosestSmallerDuration; /* +0x10 [out] */
    uint32_t         ClosestLargerDuration;  /* +0x14 [out] */
} DXGI_DDI_ARG_CHECKPRESENTDURATIONSUPPORT;

/* Adapter & Device Creation structs */
typedef HRESULT (APIENTRY *PFND3D10DDI_RETRIEVESUBOBJECT)(
    D3D10DDI_HDEVICE, uint32_t SubDeviceID, SIZE_T ParamSize, void *pParams,
    SIZE_T OutputParamSize, void *pOutputParamsBuffer);

typedef struct _D3D10DDI_CORELAYER_DEVICECALLBACKS {
    void (APIENTRY *pfnSetErrorCb)(D3D10DDI_HRTCORELAYER, HRESULT);
    void *Rest[40];
} D3D10DDI_CORELAYER_DEVICECALLBACKS;

typedef struct _D3D10DDIARG_CREATEDEVICE {
    D3D10DDI_HRTDEVICE                  hRTDevice;
    uint32_t                            Interface;
    uint32_t                            Version;
    const D3DDDI_DEVICECALLBACKS       *pKTCallbacks;
    void                               *pDeviceFuncs;
    D3D10DDI_HDEVICE                    hDrvDevice;
    DXGI_DDI_BASE_ARGS                  DXGIBaseDDI;
    D3D10DDI_HRTCORELAYER               hRTCoreLayer;
    const D3D10DDI_CORELAYER_DEVICECALLBACKS *pUMCallbacks;
    uint32_t                            Flags;
    PFND3D10DDI_RETRIEVESUBOBJECT      *ppfnRetrieveSubObject;
} D3D10DDIARG_CREATEDEVICE;

typedef struct _D3D10DDIARG_CALCPRIVATEDEVICESIZE {
    uint32_t Interface;
    uint32_t Version;
    uint32_t Flags;
} D3D10DDIARG_CALCPRIVATEDEVICESIZE;

typedef struct _D3D10_2DDI_ADAPTERFUNCS {
    SIZE_T  (APIENTRY *pfnCalcPrivateDeviceSize)(D3D10DDI_HADAPTER, const D3D10DDIARG_CALCPRIVATEDEVICESIZE *);
    HRESULT (APIENTRY *pfnCreateDevice)(D3D10DDI_HADAPTER, D3D10DDIARG_CREATEDEVICE *);
    HRESULT (APIENTRY *pfnCloseAdapter)(D3D10DDI_HADAPTER);
    HRESULT (APIENTRY *pfnGetSupportedVersions)(D3D10DDI_HADAPTER, uint32_t *, uint64_t *);
    HRESULT (APIENTRY *pfnGetCaps)(D3D10DDI_HADAPTER, const D3D10_2DDIARG_GETCAPS *);
} D3D10_2DDI_ADAPTERFUNCS;

typedef struct _D3D10DDIARG_OPENADAPTER {
    D3D10DDI_HRTADAPTER           hRTAdapter;
    D3D10DDI_HADAPTER             hAdapter;
    uint32_t                      Interface;
    uint32_t                      Version;
    const D3DDDI_ADAPTERCALLBACKS *pAdapterCallbacks;
    D3D10_2DDI_ADAPTERFUNCS      *pAdapterFuncs_2;
} D3D10DDIARG_OPENADAPTER;

/* Resource, Subresource, View, State, Query structs */
#define D3D10DDIRESOURCE_BUFFER      1u
#define D3D10DDIRESOURCE_TEXTURE1D   2u
#define D3D10DDIRESOURCE_TEXTURE2D   3u
#define D3D10DDIRESOURCE_TEXTURE3D   4u
#define D3D10DDIRESOURCE_TEXTURECUBE 5u
#define D3D11DDIRESOURCE_BUFFEREX    6u

#define D3D10_DDI_USAGE_DEFAULT      0u
#define D3D10_DDI_USAGE_IMMUTABLE    1u
#define D3D10_DDI_USAGE_DYNAMIC      2u
#define D3D10_DDI_USAGE_STAGING      3u

#define D3D10_DDI_BIND_PRESENT       0x00000080u

typedef struct _D3D10DDI_MIPINFO {
    uint32_t TexelWidth;
    uint32_t TexelHeight;
    uint32_t TexelDepth;
    uint32_t PhysicalWidth;
    uint32_t PhysicalHeight;
    uint32_t PhysicalDepth;
} D3D10DDI_MIPINFO;

typedef struct _D3D10_DDIARG_SUBRESOURCE_UP {
    void    *pSysMem;
    uint32_t SysMemPitch;
    uint32_t SysMemSlicePitch;
} D3D10_DDIARG_SUBRESOURCE_UP;

typedef struct _D3D10DDI_MAPPED_SUBRESOURCE {
    void    *pData;
    uint32_t RowPitch;
    uint32_t DepthPitch;
} D3D10DDI_MAPPED_SUBRESOURCE;

typedef struct _D3D10_DDI_BOX {
    int32_t left;
    int32_t top;
    int32_t front;
    int32_t right;
    int32_t bottom;
    int32_t back;
} D3D10_DDI_BOX;

typedef struct _D3D10_DDI_VIEWPORT {
    float TopLeftX;
    float TopLeftY;
    float Width;
    float Height;
    float MinDepth;
    float MaxDepth;
} D3D10_DDI_VIEWPORT;

typedef struct _D3D11DDIARG_CREATERESOURCE {
    const D3D10DDI_MIPINFO            *pMipInfoList;
    const D3D10_DDIARG_SUBRESOURCE_UP *pInitialDataUP;
    uint32_t                           ResourceDimension;
    uint32_t                           Usage;
    uint32_t                           BindFlags;
    uint32_t                           MapFlags;
    uint32_t                           MiscFlags;
    uint32_t                           Format;
    uint32_t                           SampleCount;
    uint32_t                           SampleQuality;
    uint32_t                           MipLevels;
    uint32_t                           ArraySize;
    DXGI_DDI_PRIMARY_DESC             *pPrimaryDesc;
    uint32_t                           ByteStride;
    uint32_t                           DecoderBufferType;
    uint32_t                           TextureLayout;
} D3D11DDIARG_CREATERESOURCE;

typedef struct _D3D10DDIARG_OPENRESOURCE {
    uint32_t                    NumAllocations;
    D3DDDI_OPENALLOCATIONINFO2 *pOpenAllocationInfo2;
    D3D10DDI_HKMRESOURCE        hKMResource;
    void                       *pPrivateDriverData;
    uint32_t                    PrivateDriverDataSize;
} D3D10DDIARG_OPENRESOURCE;

typedef struct _D3DWDDM2_0DDIARG_CREATERENDERTARGETVIEW {
    D3D10DDI_HRESOURCE hDrvResource;
    uint32_t           Format;
    uint32_t           ResourceDimension;
    uint32_t           Param0; /* MipSlice / FirstElement */
    uint32_t           Param1; /* FirstArraySlice / NumElements */
    uint32_t           Param2; /* ArraySize */
    uint32_t           Param3; /* PlaneSlice */
} D3DWDDM2_0DDIARG_CREATERENDERTARGETVIEW;

typedef struct _D3DWDDM2_0DDIARG_CREATESHADERRESOURCEVIEW {
    D3D10DDI_HRESOURCE hDrvResource;
    uint32_t           Format;
    uint32_t           ResourceDimension;
    uint32_t           Param0; /* MostDetailedMip / FirstElement */
    uint32_t           Param1; /* FirstArraySlice / NumElements */
    uint32_t           Param2; /* MipLevels */
    uint32_t           Param3; /* ArraySize */
    uint32_t           Param4; /* PlaneSlice */
} D3DWDDM2_0DDIARG_CREATESHADERRESOURCEVIEW;

typedef struct _D3D10DDIARG_INPUT_ELEMENT_DESC {
    uint32_t InputSlot;
    uint32_t AlignedByteOffset;
    uint32_t Format;
    uint32_t InputSlotClass;       /* 0 = PER_VERTEX, 1 = PER_INSTANCE */
    uint32_t InstanceDataStepRate;
    uint32_t InputRegister;
} D3D10DDIARG_INPUT_ELEMENT_DESC;

typedef struct _D3D10DDIARG_CREATEELEMENTLAYOUT {
    const D3D10DDIARG_INPUT_ELEMENT_DESC *pVertexElements;
    uint32_t                              NumElements;
} D3D10DDIARG_CREATEELEMENTLAYOUT;

typedef struct _D3D10_DDI_SAMPLER_DESC {
    uint32_t Filter;
    uint32_t AddressU;
    uint32_t AddressV;
    uint32_t AddressW;
    float    MipLODBias;
    uint32_t MaxAnisotropy;
    uint32_t ComparisonFunc;
    float    BorderColor[4];
    float    MinLOD;
    float    MaxLOD;
} D3D10_DDI_SAMPLER_DESC;

typedef struct _D3D11_1_DDI_RENDER_TARGET_BLEND_DESC {
    int32_t  BlendEnable;
    int32_t  LogicOpEnable;
    uint32_t SrcBlend;
    uint32_t DestBlend;
    uint32_t BlendOp;
    uint32_t SrcBlendAlpha;
    uint32_t DestBlendAlpha;
    uint32_t BlendOpAlpha;
    uint32_t LogicOp;
    uint8_t  RenderTargetWriteMask;
    uint8_t  Pad[3];
} D3D11_1_DDI_RENDER_TARGET_BLEND_DESC;

typedef struct _D3D11_1_DDI_BLEND_DESC {
    int32_t                              AlphaToCoverageEnable;
    int32_t                              IndependentBlendEnable;
    D3D11_1_DDI_RENDER_TARGET_BLEND_DESC RenderTarget[8];
} D3D11_1_DDI_BLEND_DESC;

typedef struct _D3D11_1_DDI_RASTERIZER_DESC {
    uint32_t FillMode;
    uint32_t CullMode;
    int32_t  FrontCounterClockwise;
    int32_t  DepthBias;
    float    DepthBiasClamp;
    float    SlopeScaledDepthBias;
    int32_t  DepthClipEnable;
    int32_t  ScissorEnable;
    int32_t  MultisampleEnable;
    int32_t  AntialiasedLineEnable;
    uint32_t ForcedSampleCount;
} D3D11_1_DDI_RASTERIZER_DESC;

typedef struct _D3D10DDIARG_SIGNATURE_ENTRY {
    uint32_t SystemValue;
    uint32_t Register;
    uint8_t  Mask;
    uint8_t  Stream;
    uint8_t  Pad[2];
    uint32_t RegisterComponentType;
    uint32_t MinPrecision;
} D3D10DDIARG_SIGNATURE_ENTRY;

typedef struct _D3D10DDIARG_STAGE_IO_SIGNATURES {
    const D3D10DDIARG_SIGNATURE_ENTRY *pInputSignature;
    uint32_t                           NumInputSignatureEntries;
    const D3D10DDIARG_SIGNATURE_ENTRY *pOutputSignature;
    uint32_t                           NumOutputSignatureEntries;
} D3D10DDIARG_STAGE_IO_SIGNATURES;

typedef struct _D3D10DDIARG_CREATEQUERY {
    uint32_t Query;
    uint32_t MiscFlags;
} D3D10DDIARG_CREATEQUERY;

typedef struct _D3D11_1DDI_VIDEO_INPUT {
    int32_t Relocate;
    void   *pVideoDeviceFuncs;
} D3D11_1DDI_VIDEO_INPUT;

/* Video Processor / Decoder DDI Handle & Struct Definitions (WDK d3d10umddi.h) */
typedef struct _D3D11_1DDI_HVIDEOPROCESSORENUM       { void *pDrvPrivate; } D3D11_1DDI_HVIDEOPROCESSORENUM;
typedef struct _D3D11_1DDI_HRTVIDEOPROCESSORENUM     { void *handle;      } D3D11_1DDI_HRTVIDEOPROCESSORENUM;
typedef struct _D3D11_1DDI_HVIDEOPROCESSOR           { void *pDrvPrivate; } D3D11_1DDI_HVIDEOPROCESSOR;
typedef struct _D3D11_1DDI_HRTVIDEOPROCESSOR         { void *handle;      } D3D11_1DDI_HRTVIDEOPROCESSOR;
typedef struct _D3D11_1DDI_HVIDEOPROCESSORINPUTVIEW  { void *pDrvPrivate; } D3D11_1DDI_HVIDEOPROCESSORINPUTVIEW;
typedef struct _D3D11_1DDI_HRTVIDEOPROCESSORINPUTVIEW{ void *handle;      } D3D11_1DDI_HRTVIDEOPROCESSORINPUTVIEW;
typedef struct _D3D11_1DDI_HVIDEOPROCESSOROUTPUTVIEW { void *pDrvPrivate; } D3D11_1DDI_HVIDEOPROCESSOROUTPUTVIEW;
typedef struct _D3D11_1DDI_HRTVIDEOPROCESSOROUTPUTVIEW{ void *handle;     } D3D11_1DDI_HRTVIDEOPROCESSOROUTPUTVIEW;

typedef struct _D3D11_1DDI_VIDEO_PROCESSOR_CONTENT_DESC {
    uint32_t InputFrameFormat;
    uint32_t InputFrameRateNum;
    uint32_t InputFrameRateDen;
    uint32_t InputWidth;
    uint32_t InputHeight;
    uint32_t OutputFrameRateNum;
    uint32_t OutputFrameRateDen;
    uint32_t OutputWidth;
    uint32_t OutputHeight;
    uint32_t Usage;
} D3D11_1DDI_VIDEO_PROCESSOR_CONTENT_DESC;

typedef struct _D3D11_1DDIARG_CREATEVIDEOPROCESSORENUM {
    D3D11_1DDI_VIDEO_PROCESSOR_CONTENT_DESC Desc;
} D3D11_1DDIARG_CREATEVIDEOPROCESSORENUM;

typedef struct _D3D11_1DDIARG_CREATEVIDEOPROCESSOR {
    D3D11_1DDI_HVIDEOPROCESSORENUM hVideoProcessorEnum;
    uint32_t                       RateConversionCapsIndex;
} D3D11_1DDIARG_CREATEVIDEOPROCESSOR;

typedef struct _D3D11_1DDIARG_CREATEVIDEOPROCESSORINPUTVIEW {
    D3D10DDI_HRESOURCE             hDrvResource;
    D3D11_1DDI_HVIDEOPROCESSORENUM hDrvVideoProcessorEnum;
    uint32_t                       FourCC;
    uint32_t                       MipSlice;
    uint32_t                       FirstArraySlice;
    uint32_t                       ArraySize;
} D3D11_1DDIARG_CREATEVIDEOPROCESSORINPUTVIEW;

typedef struct _D3D11_1DDIARG_CREATEVIDEOPROCESSOROUTPUTVIEW {
    D3D10DDI_HRESOURCE             hDrvResource;
    D3D11_1DDI_HVIDEOPROCESSORENUM hDrvVideoProcessorEnum;
    uint32_t                       MipSlice;
    uint32_t                       FirstArraySlice;
    uint32_t                       ArraySize;
} D3D11_1DDIARG_CREATEVIDEOPROCESSOROUTPUTVIEW;

typedef struct _D3D11_1DDI_VIDEO_COLOR_RGBA {
    float R, G, B, A;
} D3D11_1DDI_VIDEO_COLOR_RGBA;

typedef struct _D3D11_1DDI_VIDEO_COLOR_YCbCrA {
    float Y, Cb, Cr, A;
} D3D11_1DDI_VIDEO_COLOR_YCbCrA;

typedef struct _D3D11_1DDI_VIDEO_COLOR {
    union {
        D3D11_1DDI_VIDEO_COLOR_YCbCrA YCbCr;
        D3D11_1DDI_VIDEO_COLOR_RGBA   RGBA;
    };
} D3D11_1DDI_VIDEO_COLOR;

typedef struct _D3D11_1DDI_VIDEO_PROCESSOR_FILTER_RANGE {
    int32_t Minimum;
    int32_t Maximum;
    int32_t Default;
    float   Multiplier;
} D3D11_1DDI_VIDEO_PROCESSOR_FILTER_RANGE;

typedef struct _D3D11_1DDI_VIDEO_PROCESSOR_STREAM {
    BOOL                                  Enable;
    uint32_t                              OutputIndex;
    uint32_t                              InputFrameOrField;
    uint32_t                              PastFrames;
    uint32_t                              FutureFrames;
    D3D11_1DDI_HVIDEOPROCESSORINPUTVIEW  *pPastSurfaces;
    D3D11_1DDI_HVIDEOPROCESSORINPUTVIEW   hInputSurface;
    D3D11_1DDI_HVIDEOPROCESSORINPUTVIEW  *pFutureSurfaces;
    D3D11_1DDI_HVIDEOPROCESSORINPUTVIEW  *pPastSurfacesRight;
    D3D11_1DDI_HVIDEOPROCESSORINPUTVIEW   hInputSurfaceRight;
    D3D11_1DDI_HVIDEOPROCESSORINPUTVIEW  *pFutureSurfacesRight;
} D3D11_1DDI_VIDEO_PROCESSOR_STREAM;

typedef struct _D3DWDDM2_0DDI_CHECK_VIDEO_PROCESSOR_FORMAT_CONVERSION {
    uint32_t InputFormat;
    uint32_t InputColorSpace;
    uint32_t OutputFormat;
    uint32_t OutputColorSpace;
    BOOL     Supported;
} D3DWDDM2_0DDI_CHECK_VIDEO_PROCESSOR_FORMAT_CONVERSION;

typedef struct _D3DWDDM2_0DDI_VIDEO_CAPABILITY_DECODER_CAPS {
    uint8_t     DecodeProfile[16];
    uint32_t    SampleWidth;
    uint32_t    SampleHeight;
    uint32_t    FrameRateNum;
    uint32_t    FrameRateDen;
    uint32_t    BitRate;
    const void *pCryptoType;
    uint32_t    Caps;
} D3DWDDM2_0DDI_VIDEO_CAPABILITY_DECODER_CAPS;

typedef struct _D3DWDDM2_0DDI_VIDEO_CAPABILITY_DECODER_DOWNSAMPLING {
    const void *pInputDesc;
    uint32_t    InputColorSpace;
    const void *pInputConfig;
    const void *pFrameRate;
    const void *pOutputDesc;
    uint32_t    OutputColorSpace;
    BOOL        Supported;
    BOOL        RealTime;
} D3DWDDM2_0DDI_VIDEO_CAPABILITY_DECODER_DOWNSAMPLING;

typedef struct _D3DWDDM2_0DDI_VIDEO_CAPABILITY_DECODER_DOWNSAMPLE_OUTPUT_FORMAT {
    uint8_t  DecodeProfile[16];
    uint32_t Format;
    BOOL     Supported;
} D3DWDDM2_0DDI_VIDEO_CAPABILITY_DECODER_DOWNSAMPLE_OUTPUT_FORMAT;

/* Format Support bits (WDK d3d10umddi.h) */
#define D3D10_DDI_FORMAT_SUPPORT_SHADER_SAMPLE            0x00000001u
#define D3D10_DDI_FORMAT_SUPPORT_RENDERTARGET             0x00000002u
#define D3D10_DDI_FORMAT_SUPPORT_BLENDABLE                0x00000004u
#define D3D10_DDI_FORMAT_SUPPORT_MULTISAMPLE_RENDERTARGET 0x00000008u
#define D3D10_DDI_FORMAT_SUPPORT_MULTISAMPLE_LOAD         0x00000010u
#define D3D11_1DDI_FORMAT_SUPPORT_DECODER_OUTPUT          0x00000020u
#define D3D11_1DDI_FORMAT_SUPPORT_VIDEO_PROCESSOR_OUTPUT  0x00000040u
#define D3D11_1DDI_FORMAT_SUPPORT_VIDEO_PROCESSOR_INPUT   0x00000080u
#define D3D11_1DDI_FORMAT_SUPPORT_VERTEX_BUFFER           0x00000100u
#define D3D11_1DDI_FORMAT_SUPPORT_UAV_WRITES              0x00000200u
#define D3D11_1DDI_FORMAT_SUPPORT_CAPTURE                 0x00000400u
#define D3DWDDM2_0DDI_FORMAT_SUPPORT_TYPED_UAV_LOAD       0x00000800u

/* =========================================================================
 * Internal Driver Objects
 * ========================================================================= */
#define HTN11_ADAPTER_MAGIC  0x31314148u /* 'HA11' */
#define HTN11_DEVICE_MAGIC   0x31314448u /* 'HD11' */
#define HTN11_RESOURCE_MAGIC 0x31315248u /* 'HR11' */
#define HTN11_RTV_MAGIC      0x31315452u /* 'RT11' */
#define HTN11_SRV_MAGIC      0x31315253u /* 'SR11' */
#define HTN11_QUERY_MAGIC    0x31315148u /* 'HQ11' */
#define HTN11_BLEND_MAGIC    0x31314C42u /* 'BL11' */
#define HTN11_RAST_MAGIC     0x31315352u /* 'RS11' */
#define HTN11_LAYOUT_MAGIC   0x31314C49u /* 'IL11' */
#define HTN11_SHADER_MAGIC   0x31314853u /* 'SH11' */
#define HTN11_SAMPLER_MAGIC  0x31314D53u /* 'SM11' */
#define HTN11_VPENUM_MAGIC   0x31314556u /* 'VE11' */
#define HTN11_VP_MAGIC       0x31315056u /* 'VP11' */
#define HTN11_VPIV_MAGIC     0x31314956u /* 'VI11' */
#define HTN11_VPOV_MAGIC     0x31314F56u /* 'VO11' */

typedef struct _HTN11_ADAPTER {
    uint32_t                      Magic;
    D3D10DDI_HRTADAPTER           hRTAdapter;
    const D3DDDI_ADAPTERCALLBACKS *pAdapterCallbacks;
    HAOTIAN_UMD_ADAPTER_PRIV      Priv;
    volatile LONG                 OpenCount;
    volatile LONG                 GetVerCount;
    volatile LONG                 GetCapsCount;
    volatile LONG                 LastCapsType;
    volatile LONG                 CreateDevCount;
} HTN11_ADAPTER;

struct _HTN11_DEVICE;

#define HTN11_MAX_MIPS 16u

typedef struct _HTN11_RESOURCE {
    uint32_t              Magic;
    struct _HTN11_DEVICE *pDevice;
    D3D10DDI_HRTRESOURCE  hRTResource;
    D3DKMT_HANDLE         hKMResource;
    D3DKMT_HANDLE         hAllocation;
    D3DGPU_VIRTUAL_ADDRESS GpuVa;
    HAOTIAN_ALLOC_PRIV    AllocPriv;
    uint32_t              Dimension;
    uint32_t              Usage;
    uint32_t              BindFlags;
    uint32_t              MapFlags;
    uint32_t              MiscFlags;
    uint32_t              Format;
    uint32_t              Width;
    uint32_t              Height;
    uint32_t              Depth;
    uint32_t              MipLevels;
    uint32_t              ArraySize;
    uint32_t              SampleCount;
    uint32_t              Bpp;
    uint32_t              RowPitch;
    uint32_t              SlicePitch;
    uint32_t              TotalSize;
    uint32_t              ByteStride;
    uint32_t              ArraySliceStride;
    uint32_t              MipOffset[HTN11_MAX_MIPS];
    uint32_t              MipPitch[HTN11_MAX_MIPS];
    uint32_t              MipWidth[HTN11_MAX_MIPS];
    uint32_t              MipHeight[HTN11_MAX_MIPS];
    void                 *CpuPtr;
    void                 *FallbackBuf;
    void                 *Lock2Ptr;
    uint8_t               IsLocked;
    uint8_t               IsLock2;
    uint8_t               IsPrimary;
    uint8_t               IsOpened;
    uint8_t               HasDirty;
    uint8_t               HasPrevDirty;
    uint8_t               WasPresented;
    uint8_t               NumDirtyRects;
    uint8_t               NumPrevDirtyRects;
    uint8_t               PrimaryFlags;    /* DXGI_DDI_PRIMARY_* flags (bit1 = NONPREROTATED) */
    uint8_t               PrimaryRotation; /* DXGI_DDI_MODE_ROTATION (1=ID, 2=90, 3=180, 4=270) */
    uint8_t               PadRes;
    int32_t               DirtyRects[8][4];
    int32_t               PrevDirtyRects[8][4];
} HTN11_RESOURCE;

static inline int Htn11IsPlanarYuvFormat(uint32_t fmt)
{
    return (fmt == 103u /* NV12 */ || fmt == 104u /* P010 */);
}

/* Resolve CPU pointer, dimensions, and pitch for any (mip, arraySlice) subresource. */
static inline int Htn11GetSubresourceSlice(
    const HTN11_RESOURCE *res,
    uint32_t mip,
    uint32_t slice,
    uint8_t **outPtr,
    uint32_t *outW,
    uint32_t *outH,
    uint32_t *outPitch)
{
    if (!res || res->Magic != HTN11_RESOURCE_MAGIC || !res->CpuPtr) return 0;
    uint32_t mips   = res->MipLevels ? res->MipLevels : 1u;
    uint32_t slices = res->ArraySize ? res->ArraySize : 1u;
    if (mips > HTN11_MAX_MIPS) mips = HTN11_MAX_MIPS;
    if (mip >= mips) mip = mips - 1u;
    if (slice >= slices) slice = slices - 1u;

    uint32_t w = res->MipWidth[mip]  ? res->MipWidth[mip]  : (res->Width  ? res->Width  : 1u);
    uint32_t h = res->MipHeight[mip] ? res->MipHeight[mip] : (res->Height ? res->Height : 1u);
    uint32_t p = res->MipPitch[mip]  ? res->MipPitch[mip]  : res->RowPitch;
    uint64_t sliceStride = res->ArraySliceStride ? (uint64_t)res->ArraySliceStride : (uint64_t)res->SlicePitch;
    uint64_t off = (uint64_t)slice * sliceStride + (uint64_t)res->MipOffset[mip];
    if (off >= res->TotalSize) return 0;

    if (outPtr)   *outPtr   = (uint8_t *)res->CpuPtr + (size_t)off;
    if (outW)     *outW     = w;
    if (outH)     *outH     = h;
    if (outPitch) *outPitch = p;
    return 1;
}

/* View-aware subresource slice resolver supporting NV12 (R8_UNORM=Y, R8G8_UNORM=UV)
 * and P010 (R16_UNORM=Y, R16G16_UNORM=UV) planar chroma views. */
static inline int Htn11GetSubresourceSliceView(
    const HTN11_RESOURCE *res,
    uint32_t mip,
    uint32_t slice,
    uint32_t viewFmt,
    uint8_t **outPtr,
    uint32_t *outW,
    uint32_t *outH,
    uint32_t *outPitch)
{
    uint8_t *base = NULL;
    uint32_t w = 0u, h = 0u, p = 0u;
    if (!Htn11GetSubresourceSlice(res, mip, slice, &base, &w, &h, &p)) return 0;
    int isUvPlane = (res->Format == 103u && (viewFmt == 49u || viewFmt == 50u)) ||
                    (res->Format == 104u && (viewFmt == 35u || viewFmt == 36u));
    if (isUvPlane) {
        uint64_t uvOff = (uint64_t)p * (uint64_t)h;
        uint64_t baseOff = (uint64_t)(uintptr_t)(base - (uint8_t *)res->CpuPtr);
        if (baseOff + uvOff >= res->TotalSize) return 0;
        base += (size_t)uvOff;
        w = (w + 1u) >> 1;
        h = (h + 1u) >> 1;
        if (w == 0u) w = 1u;
        if (h == 0u) h = 1u;
    }
    if (outPtr)   *outPtr   = base;
    if (outW)     *outW     = w;
    if (outH)     *outH     = h;
    if (outPitch) *outPitch = p;
    return 1;
}

static inline void Htn11MarkDirty(HTN11_RESOURCE *res, int32_t x0, int32_t y0, int32_t x1, int32_t y1)
{
    if (!res || res->Magic != HTN11_RESOURCE_MAGIC) return;
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 > (int32_t)res->Width)  x1 = (int32_t)res->Width;
    if (y1 > (int32_t)res->Height) y1 = (int32_t)res->Height;
    if (x0 >= x1 || y0 >= y1) return;

    res->HasDirty = 1u;
    /* Merge with an existing overlapping or nearby (<=32px gap) dirty rect */
    for (uint32_t i = 0; i < (uint32_t)res->NumDirtyRects; i++) {
        int32_t *r = res->DirtyRects[i];
        if (x0 <= r[2] + 32 && x1 + 32 >= r[0] && y0 <= r[3] + 32 && y1 + 32 >= r[1]) {
            if (x0 < r[0]) r[0] = x0;
            if (y0 < r[1]) r[1] = y0;
            if (x1 > r[2]) r[2] = x1;
            if (y1 > r[3]) r[3] = y1;
            return;
        }
    }
    if (res->NumDirtyRects < 8u) {
        int32_t *r = res->DirtyRects[res->NumDirtyRects++];
        r[0] = x0; r[1] = y0; r[2] = x1; r[3] = y1;
        return;
    }
    /* All 8 slots full: merge into the slot minimizing area growth */
    uint32_t bestIdx = 0u;
    int64_t bestGrowth = 0x7FFFFFFFFFFFFFFFLL;
    for (uint32_t i = 0; i < 8u; i++) {
        int32_t *r = res->DirtyRects[i];
        int32_t ux0 = (x0 < r[0]) ? x0 : r[0];
        int32_t uy0 = (y0 < r[1]) ? y0 : r[1];
        int32_t ux1 = (x1 > r[2]) ? x1 : r[2];
        int32_t uy1 = (y1 > r[3]) ? y1 : r[3];
        int64_t oldArea = (int64_t)(r[2] - r[0]) * (int64_t)(r[3] - r[1]);
        int64_t newArea = (int64_t)(ux1 - ux0) * (int64_t)(uy1 - uy0);
        int64_t growth  = newArea - oldArea;
        if (growth < bestGrowth) {
            bestGrowth = growth;
            bestIdx = i;
        }
    }
    int32_t *br = res->DirtyRects[bestIdx];
    if (x0 < br[0]) br[0] = x0;
    if (y0 < br[1]) br[1] = y0;
    if (x1 > br[2]) br[2] = x1;
    if (y1 > br[3]) br[3] = y1;
}

typedef struct _HTN11_RTV {
    uint32_t        Magic;
    HTN11_RESOURCE *pRes;
    uint32_t        Format;
    uint32_t        MipSlice;
    uint32_t        FirstArraySlice;
} HTN11_RTV;

typedef struct _HTN11_SRV {
    uint32_t        Magic;
    HTN11_RESOURCE *pRes;
    uint32_t        Format;
    uint32_t        Dimension;
    uint32_t        MostDetailedMip;
    uint32_t        MipLevels;
    uint32_t        FirstArraySlice;
    uint32_t        NumElements;
    uint32_t        Flags;
} HTN11_SRV;

typedef struct _HTN11_QUERY {
    uint32_t Magic;
    uint32_t QueryType;
    uint32_t Completed;
} HTN11_QUERY;

typedef struct _HTN11_BLEND_STATE {
    uint32_t Magic;
    uint8_t  BlendEnable;
    uint8_t  SrcBlend;
    uint8_t  DestBlend;
    uint8_t  BlendOp;
    uint8_t  SrcBlendAlpha;
    uint8_t  DestBlendAlpha;
    uint8_t  BlendOpAlpha;
    uint8_t  WriteMask;
} HTN11_BLEND_STATE;

typedef struct _HTN11_RASTERIZER_STATE {
    uint32_t Magic;
    uint8_t  CullMode;
    uint8_t  FrontCCW;
    uint8_t  ScissorEnable;
    uint8_t  Pad;
} HTN11_RASTERIZER_STATE;

typedef struct _HTN11_INPUT_LAYOUT {
    uint32_t                       Magic;
    uint32_t                       NumElements;
    D3D10DDIARG_INPUT_ELEMENT_DESC Elements[32];
} HTN11_INPUT_LAYOUT;

typedef struct _HTN11_SAMPLER {
    uint32_t Magic;
    uint32_t Filter;
    uint32_t AddressU;
    uint32_t AddressV;
    float    BorderColor[4];
} HTN11_SAMPLER;

typedef struct _HTN11_SHADER {
    uint32_t  Magic;
    uint32_t  Stage;             /* 0 = PS, 1 = VS */
    uint32_t *Code;              /* Owned copy of tokenized SM4/5 DWORDs */
    uint32_t  NumDwords;
    uint32_t  StartPc;           /* First executable instruction DWORD index (past header/dcls) */
    uint32_t  NumTemps;
    uint32_t  PosReg;            /* Output reg index of SV_Position (VS) or Input reg (PS), 0xFF if none */
    uint32_t  VertIdReg;         /* Input reg index of SV_VertexID (VS), 0xFF if none */
    uint32_t  InstIdReg;         /* Input reg index of SV_InstanceID (VS), 0xFF if none */
    uint32_t  IsFrontFaceReg;    /* Input reg index of SV_IsFrontFace (PS), 0xFF if none */
    uint32_t  MaxInReg;
    uint32_t  MaxOutReg;
    uint8_t   InterpMode[32];    /* 0=linear, 1=constant(nointerp), 2=noperspective */
    float    *IcbData;           /* Immediate constant buffer (4 floats per vec) */
    uint32_t  IcbVecCount;
    void     *Insns;             /* Pre-decoded compact IR instructions (HTN11_INSN *) */
    uint32_t  NumInsns;
    void     *Imms;              /* Pre-decoded IMMEDIATE32 4-float constants (HTN11_VEC4 *) */
    uint32_t  NumImms;
    uint8_t   FastPath;          /* 0=IR VM, 1..15 = specialized NEON fast paths */
    uint8_t   FastTexSlot;
    uint8_t   FastSampSlot;
    uint8_t   FastUvReg;
    uint8_t   FastColorReg;
    uint8_t   FastFlags;         /* bit0=forceAlpha1, bit1=texScalarSwz, bit2=uvZw, bit3=colorScalarSwz, bit4=immColor, bit5=cbColor */
    uint16_t  FastCbVec;         /* Constant buffer vector or immediate index */
    uint8_t   FastTexSwz;        /* Scalar component index for texSwz (0=x..3=w) */
    uint8_t   FastColorSwz;      /* Scalar component index for color/cb scalar swz (0=x..3=w) */
    uint8_t   FastAuxSlot;       /* Secondary CB/Imm/Input slot (e.g. MAD addend / alpha override) */
    uint8_t   FastAuxType;       /* 0=none, 1=imm32, 2=cb, 3=input */
    uint16_t  FastAuxVec;        /* Secondary vector/imm index */
    uint8_t   FastTintType;      /* FastPath 17 optional tint: 0=none, 1=imm32, 2=cb, 3=input */
    uint8_t   FastTintSlot;      /* FastPath 17 tint slot/reg (bit7 = scalar swz, bits6..5 = swz) */
    uint16_t  FastTintVec;       /* FastPath 17 tint CB/Imm vec index */
    uint8_t   IsBranchless;      /* 1 if shader IR can run in 4-pixel-wide SoA NEON SIMD mode */
    uint8_t   JitFlags;          /* bit0=hasUniformCF, bit1=hasDiscard, bit2=hasRelCb */
    uint8_t   FastDivComp0;      /* Projective UV0 divisor component+1 (0=none, 1..4=x..w) */
    uint8_t   FastDivComp1;      /* Projective UV1 divisor component+1 (0=none, 1..4=x..w) */
    void     *JitCode;           /* Executable ARM64 NEON machine code for 4-pixel SoA PS */
    uint32_t  JitSize;
    uint16_t  JitMaxCbIdx[14];   /* Max CB vector index+1 referenced per slot (0 = unused) */
    float    *ResampWeights;     /* Baked 16x6=96 filter weights for FastPath 19 (@0x3ce5e0) */
} HTN11_SHADER;

typedef struct _HTN11_DEVICE {
    uint32_t                                  Magic;
    HTN11_ADAPTER                            *pAdapter;
    D3D10DDI_HRTDEVICE                        hRTDevice;
    D3D10DDI_HRTCORELAYER                     hRTCoreLayer;
    const D3DDDI_DEVICECALLBACKS             *pKTCallbacks;
    const DXGI_DDI_BASE_CALLBACKS            *pDXGIBaseCallbacks;
    const D3D10DDI_CORELAYER_DEVICECALLBACKS *pUMCallbacks;
    uint32_t                                  Interface;
    uint32_t                                  Version;
    uint32_t                                  CreateFlags;
    uint8_t                                   IsDwm;
    uint8_t                                   DevPad[3];
    HANDLE                                    hContext;
    D3DKMT_HANDLE                             hPagingQueue;
    D3DKMT_HANDLE                             hPagingSync;
    void                                     *pPagingFenceCpuVa;
    uint32_t                                  CtxHr;
    /* Bound pipeline state */
    HTN11_RTV                                *BoundRtv[8];
    uint32_t                                  NumRtv;
    HTN11_SRV                                *BoundPsSrv[16];
    HTN11_SRV                                *BoundVsSrv[16];
    HTN11_RESOURCE                           *BoundVsCb[14];
    uint32_t                                  VsCbFirst[14];
    uint32_t                                  VsCbNum[14];
    HTN11_RESOURCE                           *BoundPsCb[14];
    uint32_t                                  PsCbFirst[14];
    uint32_t                                  PsCbNum[14];
    HTN11_SAMPLER                            *BoundPsSamplers[16];
    HTN11_SAMPLER                            *BoundVsSamplers[16];
    HTN11_SHADER                             *BoundVs;
    HTN11_SHADER                             *BoundPs;
    HTN11_INPUT_LAYOUT                       *BoundLayout;
    HTN11_RESOURCE                           *BoundVb[16];
    uint32_t                                  VbStride[16];
    uint32_t                                  VbOffset[16];
    HTN11_RESOURCE                           *BoundIb;
    uint32_t                                  IbFormat;
    uint32_t                                  IbOffset;
    D3D10_DDI_VIEWPORT                        Viewports[16];
    uint32_t                                  NumViewports;
    RECT                                      Scissors[16];
    uint32_t                                  NumScissors;
    HTN11_BLEND_STATE                        *pBlendState;
    float                                     BlendFactor[4];
    HTN11_RASTERIZER_STATE                   *pRastState;
    uint32_t                                  Topology;
    /* Telemetry counters */
    volatile LONG                             VideoSubCount;
    volatile LONG                             ResCreateCnt;
    volatile LONG                             OpenResCnt;
    volatile LONG                             DrawCnt;
    volatile LONG                             PresentCnt;
    volatile LONG                             BltCnt;
    volatile LONG                             LastPresentHr;
    volatile LONG                             LastDdiTag;
    volatile LONG                             Lock2OkCnt;
    volatile LONG                             Lock2FailCnt;
    volatile LONG                             Lock2LastHr;
    volatile LONG                             PresEscOkCnt;
    volatile LONG                             FastDrawCnt;
    volatile LONG                             IrDrawCnt;
    volatile LONG                             LastIrInsns;
    volatile LONG                             IrFailMask;
    volatile LONG                             IrFailOps;
    volatile LONG                             IrFailOps2;
    volatile LONG                             IrFailOps3;
    volatile LONG                             FastUs;
    volatile LONG                             IrUs;
    volatile LONG                             PresEscUs;
    volatile LONG                             PresCbUs;
    volatile LONG                             JitCompCnt;
    volatile LONG                             JitDrawCnt;
    /* 2-frame device-level dirty-rect ring for triple-buffered FlipEx swapchains */
    int32_t                                   HistDirty[2][8][4];
    uint8_t                                   HistDirtyCnt[2];
    uint8_t                                   HistDirtyValid[2];
    uint64_t                                  LastBoostTick64; /* Pre-draw idle boost tracking (ms) */
    void                                     *DrawScratch; /* Heap-backed SW rasterizer scratch (prevents DWM stack overflow) */
} HTN11_DEVICE;

#define HTN11_VP_MAX_STREAMS 8u

typedef struct _HTN11_VP_ENUM {
    uint32_t                                Magic;
    D3D11_1DDI_VIDEO_PROCESSOR_CONTENT_DESC Desc;
} HTN11_VP_ENUM;

typedef struct _HTN11_VP_INPUT_VIEW {
    uint32_t        Magic;
    HTN11_RESOURCE *pRes;
    uint32_t        FourCC;
    uint32_t        MipSlice;
    uint32_t        FirstArraySlice;
    uint32_t        ArraySize;
} HTN11_VP_INPUT_VIEW;

typedef struct _HTN11_VP_OUTPUT_VIEW {
    uint32_t        Magic;
    HTN11_RESOURCE *pRes;
    uint32_t        MipSlice;
    uint32_t        FirstArraySlice;
    uint32_t        ArraySize;
} HTN11_VP_OUTPUT_VIEW;

typedef struct _HTN11_VP_STREAM_STATE {
    uint8_t  HasSrcRect;
    uint8_t  HasDstRect;
    uint8_t  Rotation;     /* 0=ID, 1=90, 2=180, 3=270 */
    uint8_t  FlipH;
    uint8_t  FlipV;
    uint8_t  UseBt709;     /* 0=BT.601, 1=BT.709 */
    uint8_t  FullRange;    /* 0=studio (16..235), 1=full (0..255) */
    uint8_t  HasAlpha;
    RECT     SrcRect;
    RECT     DstRect;
    float    Alpha;
} HTN11_VP_STREAM_STATE;

typedef struct _HTN11_VIDEO_PROCESSOR {
    uint32_t              Magic;
    uint8_t               HasTargetRect;
    uint8_t               BgIsYCbCr;
    uint8_t               OutFullRange;
    uint8_t               OutBt709;
    RECT                  TargetRect;
    float                 BgColor[4];
    HTN11_VP_STREAM_STATE Streams[HTN11_VP_MAX_STREAMS];
} HTN11_VIDEO_PROCESSOR;

#endif /* HAOTIAND3D11_H */
