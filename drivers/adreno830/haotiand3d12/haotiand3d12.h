/* SPDX-License-Identifier: BSD-2-Clause-Patent
 *
 * haotiand3d12.h - DirectX 12 User-Mode Display Driver (UMD) ABI & Qualcomm
 *                  Adreno 830 KMD Shared Structures for Xiaomi 15 Pro (SM8750).
 *
 * Strictly aligned to official WDK 10.0.16299.0 d3d12umddi.h (D3D12DDI_0033),
 * d3dumddi.h, dxgiddi.h, Qualcomm qcdx12um850.dll, and Windows 11 D3D12Core.dll.
 */
#ifndef HAOTIAND3D12_H
#define HAOTIAND3D12_H

#include <windows.h>
#include <stdint.h>
#include <stddef.h>

/* =========================================================================
 * Shared KMD <-> UMD Private Metadata (matches haotiangpu.h)
 * ========================================================================= */
typedef uint32_t D3DKMT_HANDLE;
typedef uint64_t D3DGPU_VIRTUAL_ADDRESS;
typedef uint64_t D3DGPU_SIZE_T;
typedef int32_t  HTN_NTSTATUS;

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
 * KMD Escape ABI (matches haotiangpu.h / a830_hw.c)
 * ========================================================================= */
#define HAOTIAN_GPU_ESC_MAGIC   0x48475055u
#define HAOTIAN_ESC_GET_INFO    0x0001u
#define HAOTIAN_ESC_UMD_DIAG    0x0008u
#define HAOTIAN_ESC_PRESENT_USERPTR 0x000Au

typedef struct _HAOTIAN_GPU_ESC_HDR {
    uint32_t Magic;
    uint32_t Op;
    uint32_t Status;
    uint32_t Reserved;
} HAOTIAN_GPU_ESC_HDR;

typedef struct _HAOTIAN_GPU_ESC_DIAG {
    HAOTIAN_GPU_ESC_HDR Hdr;
    uint32_t OpenCount;
    uint32_t GetVerCount;
    uint32_t GetCapsCount;
    uint32_t LastCapsType;
    uint32_t CreateDevCount;
    uint32_t FillTblMask;
    uint32_t LastCapsSize;
    uint32_t DevCoreTblSize;
    uint32_t QueueCreateCnt;
    uint32_t ResCreateCnt;
    uint32_t CmdExecCnt;
    uint32_t PresentCnt;
    uint32_t QueueErrHr;
    uint32_t OpenResCnt;
    uint32_t DrawCnt;
    uint32_t LastDdiTag;
} HAOTIAN_GPU_ESC_DIAG;

_Static_assert(sizeof(HAOTIAN_GPU_ESC_DIAG) == 80u, "HAOTIAN_GPU_ESC_DIAG must be 80 bytes");

typedef struct _HAOTIAN_GPU_ESC_PRESENT_USERPTR {
    HAOTIAN_GPU_ESC_HDR Hdr;
    uint64_t UserPtr;           /* Caller user-mode surface VA */
    uint32_t SrcWidth;
    uint32_t SrcHeight;
    uint32_t SrcStride;
    uint32_t Format;            /* 0 = B8G8R8A8/X8, 1 = R8G8B8A8 */
    uint32_t NumDirtyRects;     /* 0 = full surface blit */
    uint32_t Flags;             /* bit0 = IsPrimary, 0x80000000 = invalidate MDL cache */
    int32_t  DirtyRects[16][4]; /* up to 16 rects: left, top, right, bottom */
} HAOTIAN_GPU_ESC_PRESENT_USERPTR;

_Static_assert(sizeof(HAOTIAN_GPU_ESC_PRESENT_USERPTR) == 304u, "HAOTIAN_GPU_ESC_PRESENT_USERPTR must match KMD (304 bytes)");

/* =========================================================================
 * Official WDK D3DDDI Adapter & Device Kernel-Transition Callbacks
 * ========================================================================= */
typedef struct _D3DDDICB_QUERYADAPTERINFO {
    void    *pPrivateDriverData;
    uint32_t PrivateDriverDataSize;
} D3DDDICB_QUERYADAPTERINFO;

typedef struct _D3DDDI_ADAPTERCALLBACKS {
    HRESULT (APIENTRY *pfnQueryAdapterInfoCb)(HANDLE hAdapter, const D3DDDICB_QUERYADAPTERINFO *);
    HRESULT (APIENTRY *pfnGetMultisampleMethodListCb)(HANDLE hAdapter, void *);
} D3DDDI_ADAPTERCALLBACKS;

typedef struct _D3DDDICB_ESCAPE {
    HANDLE   hDevice;
    uint32_t Flags;
    void    *pPrivateDriverData;
    uint32_t PrivateDriverDataSize;
    HANDLE   hContext;
} D3DDDICB_ESCAPE;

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

typedef struct _D3DDDICB_LOCK2 {
    D3DKMT_HANDLE hAllocation;
    uint32_t      Flags;
    void         *pData;
} D3DDDICB_LOCK2;

typedef struct _D3DDDICB_UNLOCK2 {
    D3DKMT_HANDLE hAllocation;
} D3DDDICB_UNLOCK2;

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

typedef struct _D3DDDI_OPENALLOCATIONINFO {
    D3DKMT_HANDLE hAllocation;
    const void   *pPrivateDriverData;
    uint32_t      PrivateDriverDataSize;
} D3DDDI_OPENALLOCATIONINFO;

/* Exact slot indices verified from WDK 10.0.16299.0 d3dumddi.h D3DDDI_DEVICECALLBACKS */
typedef struct _D3DDDI_DEVICECALLBACKS {
    void *Slots[62];
} D3DDDI_DEVICECALLBACKS;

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

typedef struct _D3DDDICB_WAITFORSYNCHRONIZATIONOBJECTFROMCPU {
    uint32_t             ObjectCount;
    const D3DKMT_HANDLE *ObjectHandleArray;
    const uint64_t      *FenceValueArray;
    HANDLE               hAsyncEvent;
    uint32_t             Flags;
} D3DDDICB_WAITFORSYNCHRONIZATIONOBJECTFROMCPU;

#define D3DDDI_CB_ESCAPECB               9u
#define D3DDDI_CB_MAKERESIDENTCB         29u
#define D3DDDI_CB_WAITFORSYNCOBJFROMCPUCB 31u
#define D3DDDI_CB_CREATEPAGINGQUEUECB    35u
#define D3DDDI_CB_DESTROYPAGINGQUEUECB   36u
#define D3DDDI_CB_LOCK2CB                37u
#define D3DDDI_CB_UNLOCK2CB              38u
#define D3DDDI_CB_MAPGPUVIRTUALADDRESSCB 41u

typedef HRESULT (APIENTRY *PFN_D3DDDI_ESCAPECB)(HANDLE hAdapter, const D3DDDICB_ESCAPE *);
typedef HRESULT (APIENTRY *PFN_D3DDDI_MAKERESIDENTCB)(HANDLE hDevice, D3DDDI_MAKERESIDENT *);
typedef HRESULT (APIENTRY *PFN_D3DDDI_WAITFORSYNCFROMCPU)(HANDLE hDevice, const D3DDDICB_WAITFORSYNCHRONIZATIONOBJECTFROMCPU *);
typedef HRESULT (APIENTRY *PFN_D3DDDI_CREATEPAGINGQUEUECB)(HANDLE hDevice, D3DDDICB_CREATEPAGINGQUEUE *);
typedef HRESULT (APIENTRY *PFN_D3DDDI_DESTROYPAGINGQUEUECB)(HANDLE hDevice, const D3DDDI_DESTROYPAGINGQUEUE *);
typedef HRESULT (APIENTRY *PFN_D3DDDI_LOCK2CB)(HANDLE hDevice, D3DDDICB_LOCK2 *);
typedef HRESULT (APIENTRY *PFN_D3DDDI_UNLOCK2CB)(HANDLE hDevice, const D3DDDICB_UNLOCK2 *);
typedef HRESULT (APIENTRY *PFN_D3DDDI_MAPGPUVACB)(HANDLE hDevice, D3DDDI_MAPGPUVIRTUALADDRESS *);

/* =========================================================================
 * Official WDK 10.0.16299.0 D3D12 UMD DDI Handles & Core Structures (0033)
 * ========================================================================= */
typedef struct _D3D12DDI_HRTADAPTER       { void *pDrvPrivate; } D3D12DDI_HRTADAPTER;
typedef struct _D3D12DDI_HADAPTER         { void *pDrvPrivate; } D3D12DDI_HADAPTER;
typedef struct _D3D12DDI_HRTDEVICE        { void *pDrvPrivate; } D3D12DDI_HRTDEVICE;
typedef struct _D3D12DDI_HDEVICE          { void *pDrvPrivate; } D3D12DDI_HDEVICE;
typedef struct _D3D12DDI_HRTTABLE         { void *pDrvPrivate; } D3D12DDI_HRTTABLE;
typedef struct _D3D12DDI_HCOMMANDQUEUE    { void *pDrvPrivate; } D3D12DDI_HCOMMANDQUEUE;
typedef struct _D3D12DDI_HRTCOMMANDQUEUE  { void *pDrvPrivate; } D3D12DDI_HRTCOMMANDQUEUE;
typedef struct _D3D12DDI_HCOMMANDALLOCATOR{ void *pDrvPrivate; } D3D12DDI_HCOMMANDALLOCATOR;
typedef struct _D3D12DDI_HCOMMANDLIST     { void *pDrvPrivate; } D3D12DDI_HCOMMANDLIST;
typedef struct _D3D12DDI_HRTCOMMANDLIST   { void *pDrvPrivate; } D3D12DDI_HRTCOMMANDLIST;
typedef struct _D3D12DDI_HHEAP            { void *pDrvPrivate; } D3D12DDI_HHEAP;
typedef struct _D3D12DDI_HRESOURCE        { void *pDrvPrivate; } D3D12DDI_HRESOURCE;
typedef struct _D3D12DDI_HRTRESOURCE      { void *pDrvPrivate; } D3D12DDI_HRTRESOURCE;
typedef struct _D3D12DDI_HFENCE           { void *pDrvPrivate; } D3D12DDI_HFENCE;
typedef struct _D3D12DDI_HDESCRIPTORHEAP  { void *pDrvPrivate; } D3D12DDI_HDESCRIPTORHEAP;
typedef struct _D3D12DDI_HRTPAGINGQUEUE   { void *pDrvPrivate; } D3D12DDI_HRTPAGINGQUEUE;
typedef struct _D3D12DDI_HPROTECTEDSESSION{ void *pDrvPrivate; } D3D12DDI_HPROTECTEDSESSION;

typedef struct _D3D12DDI_CPU_DESCRIPTOR_HANDLE { SIZE_T   ptr; } D3D12DDI_CPU_DESCRIPTOR_HANDLE;
typedef struct _D3D12DDI_GPU_DESCRIPTOR_HANDLE { uint64_t ptr; } D3D12DDI_GPU_DESCRIPTOR_HANDLE;

/* D3D12DDI_SUPPORTED_0033 = ((0x000C001E) << 32) | (3 << 16) */
#define D3D12DDI_SUPPORTED_0033          0x000C001E00030000ULL

/* D3D12DDI_TABLE_TYPE (WDK 10.0.16299.0 d3d12umddi.h) */
#define D3D12DDI_TABLE_TYPE_DEVICE_CORE           0u
#define D3D12DDI_TABLE_TYPE_COMMAND_LIST_3D       1u
#define D3D12DDI_TABLE_TYPE_COMMAND_QUEUE_3D      2u
#define D3D12DDI_TABLE_TYPE_DXGI                  3u
#define D3D12DDI_TABLE_TYPE_0020_EXTENDED_FEATURES 8u

/* D3D12DDICAPS_TYPE (WDK 10.0.16299.0 d3d12umddi.h) */
#define D3D12DDICAPS_TYPE_TEXTURE_LAYOUT          1000u
#define D3D12DDICAPS_TYPE_SWIZZLE_PATTERN         1001u
#define D3D12DDICAPS_TYPE_MEMORY_ARCHITECTURE     1002u
#define D3D12DDICAPS_TYPE_TEXTURE_LAYOUT_SETS     1003u
#define D3D12DDICAPS_TYPE_SHADER                  1004u
#define D3D12DDICAPS_TYPE_ARCHITECTURE_INFO       1005u
#define D3D12DDICAPS_TYPE_D3D12_OPTIONS           1006u
#define D3D12DDICAPS_TYPE_3DPIPELINESUPPORT       1007u
#define D3D12DDICAPS_TYPE_GPUVA_CAPS                         1009u
#define D3D12DDICAPS_TYPE_TEXTURE_LAYOUT1                    1010u
#define D3D12DDICAPS_TYPE_0011_SHADER_MODELS                 1012u
#define D3D12DDICAPS_TYPE_3DPIPELINESUPPORT1                 1020u
#define D3D12DDICAPS_TYPE_0030_PROTECTED_RES_SUPPORT         1057u
#define D3D12DDICAPS_TYPE_0022_CPU_PT_FALSE_POSITIVES        1059u
#define D3D12DDICAPS_TYPE_0022_TEXTURE_LAYOUT                1060u
#define D3D12DDICAPS_TYPE_0022_SWIZZLE_PATTERN               1061u
#define D3D12DDICAPS_TYPE_0023_UMD_QUEUE_PRIORITY            1062u
#define D3D12DDICAPS_TYPE_0081_3DPIPELINESUPPORT1            1074u
#define D3D12DDICAPS_TYPE_0070_MAX_CONSERV                   1088u

#define D3D12DDI_SHADER_MODEL_5_1_RELEASE_0011               0x00050015u
#define D3D12DDI_SHADER_MODEL_6_0_RELEASE_0011               0x00060005u

typedef struct _D3D12DDI_SHADER_MODELS_DATA_0011 {
    uint32_t *pNumShaderModelsSupported;
    uint32_t *pShaderModelsSupported;
} D3D12DDI_SHADER_MODELS_DATA_0011;

typedef struct _D3D12DDI_ROW_MAJOR_LAYOUT_SUB_CAPS {
    uint16_t MaxElementSize;
    uint16_t BaseOffsetAlignment;
    uint16_t PitchAlignment;
    uint16_t DepthPitchAlignment;
} D3D12DDI_ROW_MAJOR_LAYOUT_SUB_CAPS;

typedef struct _D3D12DDI_ROW_MAJOR_LAYOUT_CAPS {
    D3D12DDI_ROW_MAJOR_LAYOUT_SUB_CAPS SubCaps[2];
    uint32_t                           Flags;
} D3D12DDI_ROW_MAJOR_LAYOUT_CAPS;

_Static_assert(sizeof(D3D12DDI_ROW_MAJOR_LAYOUT_CAPS) == 20u, "ROW_MAJOR_LAYOUT_CAPS must be 20 bytes");

#define D3D12DDI_3DPIPELINELEVEL_11_0             10u
#define D3D12DDI_3DPIPELINELEVEL_11_1             11u
#define D3D12DDI_3DPIPELINELEVEL_12_0             12u
#define D3D12DDI_3DPIPELINELEVEL_12_1             13u

/* Resource & Texture Layout enums */
#define D3D12DDI_RT_BUFFER                        1u
#define D3D12DDI_RT_TEXTURE1D                     2u
#define D3D12DDI_RT_TEXTURE2D                     3u
#define D3D12DDI_RT_TEXTURE3D                     4u

#define D3D12DDI_TL_UNDEFINED                     0u
#define D3D12DDI_TL_ROW_MAJOR                     1u

#define D3D12DDI_RL_UNDEFINED                     0u
#define D3D12DDI_RL_PLACED_PHYSICAL_PITCHED       1u
#define D3D12DDI_RL_PLACED_VIRTUAL_PITCHED        2u
#define D3D12DDI_RL_SELECT_SUBRESOURCE            0x40u

#define D3D12DDI_HT_HEAP                          25u
#define D3D12DDI_HT_0012_RESOURCE                 34u

/* D3D12DDI_ALLOCATION_INFO_0022 & D3D12DDICB_ALLOCATE_0022 (WDK exact) */
typedef struct _D3D12DDI_ALLOCATION_INFO_0022 {
    D3DKMT_HANDLE          hAllocation;
    const void            *pSystemMem;
    void                  *pPrivateDriverData;
    uint32_t               PrivateDriverDataSize;
    uint32_t               VidPnSourceId;
    uint32_t               Flags;
    D3DGPU_VIRTUAL_ADDRESS GpuVirtualAddress;
    uint32_t               Priority;
    ULONG_PTR              Reserved[5];
} D3D12DDI_ALLOCATION_INFO_0022;

typedef struct _D3D12DDICB_ALLOCATE_0022 {
    const void                   *pPrivateDriverData;
    uint32_t                      PrivateDriverDataSize;
    HANDLE                        hResource;
    D3DKMT_HANDLE                 hKMResource;
    uint32_t                      NumAllocations;
    D3D12DDI_ALLOCATION_INFO_0022 *pAllocationInfo;
} D3D12DDICB_ALLOCATE_0022;

typedef struct _D3D12DDICB_DEALLOCATE_0022 {
    HANDLE               hResource;
    uint32_t             NumAllocations;
    const D3DKMT_HANDLE *HandleList;
    uint32_t             Flags;
} D3D12DDICB_DEALLOCATE_0022;

/* Exact 14-slot D3D12DDI_CORELAYER_DEVICECALLBACKS_0022 (WDK d3d12umddi.h) */
typedef struct _D3D12DDI_CORELAYER_DEVICECALLBACKS_0022 {
    void    (APIENTRY *pfnSetErrorCb)(D3D12DDI_HRTDEVICE, HRESULT);
    void    (APIENTRY *pfnSetCommandListErrorCb)(D3D12DDI_HRTCOMMANDLIST, HRESULT);
    void    (APIENTRY *pfnSetCommandListDDITableCb)(D3D12DDI_HRTCOMMANDLIST, D3D12DDI_HRTTABLE);
    HRESULT (APIENTRY *pfnCreateContextCb)(D3D12DDI_HRTCOMMANDQUEUE, void *);
    HRESULT (APIENTRY *pfnCreateContextVirtualCb)(D3D12DDI_HRTCOMMANDQUEUE, D3DDDICB_CREATECONTEXTVIRTUAL *);
    HRESULT (APIENTRY *pfnDestroyContextCb)(D3D12DDI_HRTCOMMANDQUEUE, const D3DDDICB_DESTROYCONTEXT *);
    HRESULT (APIENTRY *pfnCreatePagingQueueCb)(D3D12DDI_HRTCOMMANDQUEUE, void *);
    HRESULT (APIENTRY *pfnDestroyPagingQueueCb)(D3D12DDI_HRTCOMMANDQUEUE, const void *);
    HRESULT (APIENTRY *pfnMakeResidentCb)(D3D12DDI_HRTDEVICE, D3D12DDI_HRTPAGINGQUEUE, D3DDDI_MAKERESIDENT *);
    HRESULT (APIENTRY *pfnEvictCb)(D3D12DDI_HRTDEVICE, const D3DDDICB_EVICT *);
    HRESULT (APIENTRY *pfnReclaimAllocations2Cb)(D3D12DDI_HRTDEVICE, D3D12DDI_HRTPAGINGQUEUE, void *);
    HRESULT (APIENTRY *pfnOfferAllocationsCb)(D3D12DDI_HRTDEVICE, const void *);
    HRESULT (APIENTRY *pfnAllocateCb)(D3D12DDI_HRTDEVICE, D3D12DDICB_ALLOCATE_0022 *);
    HRESULT (APIENTRY *pfnDeallocateCb)(D3D12DDI_HRTDEVICE, const D3D12DDICB_DEALLOCATE_0022 *);
} D3D12DDI_CORELAYER_DEVICECALLBACKS_0022;

typedef struct _D3D12DDIARG_CALCPRIVATEDEVICESIZE {
    uint32_t Interface;
    uint32_t Version;
    uint32_t Flags;
} D3D12DDIARG_CALCPRIVATEDEVICESIZE;

typedef struct _D3D12DDIARG_GETCAPS {
    uint32_t Type;
    uint32_t Pad0;
    void    *pInfo;
    void    *pData;
    uint32_t DataSize;
    uint32_t Pad1;
} D3D12DDIARG_GETCAPS;

typedef struct _D3D12DDI_TABLE_REQUEST {
    uint32_t Type;
    uint32_t NumTables;
} D3D12DDI_TABLE_REQUEST;

typedef struct _D3D12DDIARG_CREATEDEVICE_0003 {
    D3D12DDI_HRTDEVICE                             hRTDevice;
    uint32_t                                       Interface;
    uint32_t                                       Version;
    const D3DDDI_DEVICECALLBACKS                  *pKTCallbacks;
    D3D12DDI_HDEVICE                               hDrvDevice;
    const D3D12DDI_CORELAYER_DEVICECALLBACKS_0022 *p12UMCallbacks;
    uint32_t                                       Flags;
} D3D12DDIARG_CREATEDEVICE_0003;

typedef struct _D3D12DDI_ADAPTERFUNCS {
    SIZE_T  (APIENTRY *pfnCalcPrivateDeviceSize)(D3D12DDI_HADAPTER, const D3D12DDIARG_CALCPRIVATEDEVICESIZE *);
    HRESULT (APIENTRY *pfnCreateDevice)(D3D12DDI_HADAPTER, const D3D12DDIARG_CREATEDEVICE_0003 *);
    HRESULT (APIENTRY *pfnCloseAdapter)(D3D12DDI_HADAPTER);
    HRESULT (APIENTRY *pfnGetSupportedVersions)(D3D12DDI_HADAPTER, uint32_t *, uint64_t *);
    HRESULT (APIENTRY *pfnGetCaps)(D3D12DDI_HADAPTER, const D3D12DDIARG_GETCAPS *);
    HRESULT (APIENTRY *pfnGetOptionalDdiTables)(D3D12DDI_HADAPTER, uint32_t *, D3D12DDI_TABLE_REQUEST *);
    HRESULT (APIENTRY *pfnFillDdiTable)(D3D12DDI_HADAPTER, uint32_t TableType, void *pTable,
                                        SIZE_T TableSize, uint32_t TableNum, D3D12DDI_HRTTABLE hRTTable);
    void    (APIENTRY *pfnDestroyDevice)(D3D12DDI_HDEVICE);
} D3D12DDI_ADAPTERFUNCS;

_Static_assert(sizeof(D3D12DDI_ADAPTERFUNCS) == 0x40, "D3D12DDI_ADAPTERFUNCS must be 0x40 bytes");

typedef struct _D3D12DDIARG_OPENADAPTER {
    D3D12DDI_HRTADAPTER            hRTAdapter;
    D3D12DDI_HADAPTER              hAdapter;
    const D3DDDI_ADAPTERCALLBACKS *pAdapterCallbacks;
    D3D12DDI_ADAPTERFUNCS         *pAdapterFuncs;
} D3D12DDIARG_OPENADAPTER;

/* =========================================================================
 * D3D12DDI_0033 Resource, Heap, Queue, CommandList, Present Structs
 * ========================================================================= */
typedef struct _D3D12DDI_HEAP_AND_RESOURCE_SIZES {
    SIZE_T Heap;
    SIZE_T Resource;
} D3D12DDI_HEAP_AND_RESOURCE_SIZES;

typedef struct _D3D12DDIARG_HRESOURCE_PLACEMENT {
    D3D12DDI_HRESOURCE hResource;
    uint64_t           Offset;
} D3D12DDIARG_HRESOURCE_PLACEMENT;

typedef struct _D3D12DDIARG_BUFFER_PLACEMENT {
    D3D12DDIARG_HRESOURCE_PLACEMENT UMD;
} D3D12DDIARG_BUFFER_PLACEMENT;

typedef struct _D3D12DDIARG_ROW_MAJOR_RESOURCE_LAYOUT {
    uint32_t RowPitch;
    uint32_t SlicePitch;
} D3D12DDIARG_ROW_MAJOR_RESOURCE_LAYOUT;

typedef struct _D3D12DDIARG_CREATEHEAP_0001 {
    uint64_t ByteSize;
    uint64_t Alignment;
    uint32_t MemoryPool;
    uint32_t CPUPageProperty;
    uint32_t Flags;
    uint32_t CreationNodeMask;
    uint32_t VisibleNodeMask;
} D3D12DDIARG_CREATEHEAP_0001;

typedef struct _D3D12DDIARG_CREATERESOURCE_0003 {
    D3D12DDIARG_BUFFER_PLACEMENT                 ReuseBufferGPUVA;
    uint32_t                                     ResourceType;
    uint64_t                                     Width;
    uint32_t                                     Height;
    uint16_t                                     DepthOrArraySize;
    uint16_t                                     MipLevels;
    uint32_t                                     Format;
    uint32_t                                     SampleCount;
    uint32_t                                     SampleQuality;
    uint32_t                                     Layout;
    uint32_t                                     Flags;
    uint32_t                                     InitialResourceState;
    const D3D12DDIARG_ROW_MAJOR_RESOURCE_LAYOUT *pRowMajorLayout;
} D3D12DDIARG_CREATERESOURCE_0003;

typedef struct _D3D12DDI_RESOURCE_ALLOCATION_INFO_0022 {
    uint64_t ResourceDataSize;
    uint64_t AdditionalDataHeaderSize;
    uint64_t AdditionalDataSize;
    uint32_t ResourceDataAlignment;
    uint32_t AdditionalDataHeaderAlignment;
    uint32_t AdditionalDataAlignment;
    uint32_t Layout;
    uint8_t  MipLevelSwizzleTransition[5];
    uint8_t  PlaneSliceSwizzleTransition[2];
} D3D12DDI_RESOURCE_ALLOCATION_INFO_0022;

typedef struct _D3D12DDI_SUBRESOURCE_INFO {
    uint64_t Offset;
    uint64_t RowStride;
    uint64_t DepthStride;
    uint16_t RowBytePreSwizzleOffset;
    uint16_t ColumnPreSwizzleOffset;
    uint16_t DepthPreSwizzleOffset;
} D3D12DDI_SUBRESOURCE_INFO;

typedef struct _D3D12DDIARG_OPENHEAP_0003 {
    uint32_t                   NumAllocations;
    D3DDDI_OPENALLOCATIONINFO *pOpenAllocationInfo;
    D3DKMT_HANDLE              hKMResource;
    void                      *pPrivateDriverData;
    uint32_t                   PrivateDriverDataSize;
    uint32_t                   InitialResourceState;
} D3D12DDIARG_OPENHEAP_0003;

typedef struct _D3D12DDI_HANDLE_AND_TYPE {
    void    *Handle;
    uint32_t Type;
} D3D12DDI_HANDLE_AND_TYPE;

typedef struct _D3D12DDIARG_MAKERESIDENT_0001 {
    uint32_t                        NumAdapters;
    const D3D12DDI_HRTPAGINGQUEUE  *pRTPagingQueue;
    uint32_t                        NumObjects;
    const D3D12DDI_HANDLE_AND_TYPE *pObjects;
    uint32_t                        Flags;
    uint64_t                       *pPagingFenceValue;
    uint32_t                        WaitMask;
} D3D12DDIARG_MAKERESIDENT_0001;

typedef struct _D3D12DDIARG_EVICT {
    uint32_t                        NumObjects;
    const D3D12DDI_HANDLE_AND_TYPE *pObjects;
    uint32_t                        Flags;
} D3D12DDIARG_EVICT;

typedef struct _D3D12DDIARG_CREATECOMMANDQUEUE_0023 {
    uint32_t QueueFlags;
    uint32_t NodeMask;
    uint32_t QueueCreationFlags;
} D3D12DDIARG_CREATECOMMANDQUEUE_0023;

typedef struct _D3D12DDIARG_CREATE_COMMAND_LIST_0001 {
    D3D12DDI_HCOMMANDLIST      hDrvCommandList;
    D3D12DDI_HRTCOMMANDLIST    hRTCommandList;
    D3D12DDI_HCOMMANDALLOCATOR hDrvCommandAllocator;
    uint32_t                   Type;
    uint32_t                   QueueFlags;
    uint64_t                   ID;
    uint32_t                   CommandListFlags;
    uint32_t                   NodeMask;
} D3D12DDIARG_CREATE_COMMAND_LIST_0001;

typedef struct _D3D12DDIARG_CREATE_DESCRIPTOR_HEAP_0001 {
    uint32_t Type;
    uint32_t NumDescriptors;
    uint32_t Flags;
    uint32_t NodeMask;
} D3D12DDIARG_CREATE_DESCRIPTOR_HEAP_0001;

typedef struct _D3D12DDIARG_CREATE_RENDER_TARGET_VIEW_0002 {
    D3D12DDI_HRESOURCE hDrvResource;
    uint32_t           Format;
    uint32_t           ResourceDimension;
    uint32_t           Data[4];
} D3D12DDIARG_CREATE_RENDER_TARGET_VIEW_0002;

typedef struct _D3D12DDIARG_CREATE_SHADER_RESOURCE_VIEW_0002 {
    D3D12DDI_HRESOURCE hDrvResource;
    uint32_t           Format;
    uint32_t           ResourceDimension;
    uint32_t           Shader4ComponentMapping;
    uint64_t           UnionData[4];
} D3D12DDIARG_CREATE_SHADER_RESOURCE_VIEW_0002;

typedef struct _D3D12DDIARG_CREATE_CONSTANT_BUFFER_VIEW {
    D3DGPU_VIRTUAL_ADDRESS BufferLocation;
    uint32_t               SizeInBytes;
    uint32_t               Padding;
} D3D12DDIARG_CREATE_CONSTANT_BUFFER_VIEW;

typedef struct _D3D12DDIARG_CREATE_UNORDERED_ACCESS_VIEW_0002 {
    D3D12DDI_HRESOURCE hDrvResource;
    uint32_t           Format;
    uint32_t           ResourceDimension;
    uint64_t           UnionData[5];
} D3D12DDIARG_CREATE_UNORDERED_ACCESS_VIEW_0002;

typedef struct _D3D12DDIARG_CREATE_DEPTH_STENCIL_VIEW {
    D3D12DDI_HRESOURCE hDrvResource;
    uint32_t           Format;
    uint32_t           ResourceDimension;
    uint32_t           Flags;
    uint32_t           Data[4];
} D3D12DDIARG_CREATE_DEPTH_STENCIL_VIEW;

typedef struct _D3D12DDI_FENCE_PLACEMENT {
    D3DGPU_VIRTUAL_ADDRESS BaseAddress;
} D3D12DDI_FENCE_PLACEMENT;

typedef struct _D3D12DDI_FENCE {
    D3D12DDI_FENCE_PLACEMENT FenceValue;
    uint32_t                 Flags;
    uint32_t                 Pad;
} D3D12DDI_FENCE;

typedef struct _D3D12DDIARG_CREATE_FENCE {
    uint32_t        FenceCount;
    uint32_t        Pad;
    D3D12DDI_FENCE *Fences;
} D3D12DDIARG_CREATE_FENCE;

typedef struct _D3D12DDI_VIEWPORT {
    float TopLeftX;
    float TopLeftY;
    float Width;
    float Height;
    float MinDepth;
    float MaxDepth;
} D3D12DDI_VIEWPORT;

typedef struct _D3D12DDI_VERTEX_BUFFER_VIEW {
    D3DGPU_VIRTUAL_ADDRESS BufferLocation;
    uint32_t               SizeInBytes;
    uint32_t               StrideInBytes;
} D3D12DDI_VERTEX_BUFFER_VIEW;

typedef struct _D3D12DDI_INDEX_BUFFER_VIEW {
    D3DGPU_VIRTUAL_ADDRESS BufferLocation;
    uint32_t               SizeInBytes;
    uint32_t               Format;
} D3D12DDI_INDEX_BUFFER_VIEW;

typedef struct _D3D12DDIARG_FENCE_OPERATION {
    D3D12DDI_HFENCE Fence;
    uint64_t        Value;
    uint32_t        PhysicalAdapterMask;
} D3D12DDIARG_FENCE_OPERATION;

typedef struct _D3D12DDI_ARG_PRESENTSURFACE {
    D3D12DDI_HRESOURCE hSurface;
    uint32_t           SubResourceIndex;
} D3D12DDI_ARG_PRESENTSURFACE;

typedef struct _D3D12DDIARG_PRESENT_0001 {
    const D3D12DDI_ARG_PRESENTSURFACE *phSurfacesToPresent;
    uint32_t                           SurfacesToPresent;
    D3D12DDI_HRESOURCE                 hDstResource;
    uint32_t                           DstSubResourceIndex;
    uint32_t                           Flags;
    uint32_t                           FlipInterval;
    uint32_t                           VidPnSourceID;
    const RECT                        *pDirtyRects;
    uint32_t                           DirtyRects;
    uint32_t                           PrivateDriverDataSize;
    void                              *pPrivateDriverData;
    BOOL                               OptimizeForComposition;
} D3D12DDIARG_PRESENT_0001;

typedef struct _D3D12DDI_PRESENT_0028 {
    D3DKMT_HANDLE hSrcAllocation;
    D3DKMT_HANDLE hDstAllocation;
    HANDLE        hContext;
    uint32_t      BroadcastContextCount;
    HANDLE        BroadcastContext[64];
    D3DKMT_HANDLE BroadcastSrcAllocation[64];
    D3DKMT_HANDLE BroadcastDstAllocation[64];
    BOOL          AddedGpuWork;
    uint32_t      BackBufferMultiplicity;
    BOOL          SyncIntervalOverrideValid;
    uint32_t      SyncIntervalOverride;
} D3D12DDI_PRESENT_0028;

typedef struct _D3D12DDIARG_BLT {
    D3D12DDI_HRESOURCE hDstResource;
    uint32_t           DstSubresource;
    uint32_t           DstLeft;
    uint32_t           DstTop;
    uint32_t           DstRight;
    uint32_t           DstBottom;
    D3D12DDI_HRESOURCE hSrcResource;
    uint32_t           SrcSubresource;
    uint32_t           SrcLeft;
    uint32_t           SrcTop;
    uint32_t           SrcRight;
    uint32_t           SrcBottom;
    uint32_t           Flags;
    uint32_t           Rotate;
} D3D12DDIARG_BLT;

typedef struct _D3D12DDIARG_PLACED_RESOURCE {
    uint32_t    Layout;
    const void *pLayout;
} D3D12DDIARG_PLACED_RESOURCE;

typedef struct _D3D12DDIARG_PHYSICAL_SUBRESOURCE_PITCHED_LAYOUT {
    uint32_t Format;
    uint32_t PhysicalWidth;
    uint32_t PhysicalHeight;
    uint32_t PhysicalDepth;
    uint32_t Pitch;
    uint32_t SlicePitch;
} D3D12DDIARG_PHYSICAL_SUBRESOURCE_PITCHED_LAYOUT;

typedef struct _D3D12DDIARG_VIRTUAL_SUBRESOURCE_PITCHED_LAYOUT {
    uint32_t Format;
    uint32_t VirtualWidth;
    uint32_t VirtualHeight;
    uint32_t VirtualDepth;
    uint32_t PhysicalWidth;
    uint32_t PhysicalHeight;
    uint32_t PhysicalDepth;
    uint32_t Pitch;
    uint32_t SlicePitch;
} D3D12DDIARG_VIRTUAL_SUBRESOURCE_PITCHED_LAYOUT;

typedef struct _D3D12DDI_BOX {
    LONG Left;
    LONG Top;
    LONG Front;
    LONG Right;
    LONG Bottom;
    LONG Back;
} D3D12DDI_BOX;

#endif /* HAOTIAND3D12_H */
