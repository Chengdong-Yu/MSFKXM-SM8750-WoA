/* SPDX-License-Identifier: BSD-2-Clause-Patent
 *
 * haotiangpu.h - Windows 11 ARM64 Full WDDM 2.0+ KMD & Adreno 830v2 (0x44050001)
 * Hardware/Escape ABI Definitions for Xiaomi 15 Pro (haotian / SM8750-AB).
 *
 * WDDM 2.0 DRIVER_INITIALIZATION_DATA (Version=0x5023, Size=0x340) offsets and
 * \Device\DxgKrnl IOCTL 0x0023003F are binary-verified against device dxgkrnl.sys.
 */
#ifndef HAOTIANGPU_H
#define HAOTIANGPU_H

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>

/* =========================================================================
 * Basic Windows Kernel / WDDM Types
 * ========================================================================= */
typedef int32_t   NTSTATUS;
typedef uint8_t   BOOLEAN, *PBOOLEAN;
typedef uint8_t   UCHAR, *PUCHAR;
typedef char      CHAR, CCHAR, *PCHAR;
typedef uint16_t  USHORT, *PUSHORT;
typedef uint16_t  WCHAR, *PWCHAR;
typedef uint32_t  ULONG, *PULONG;
typedef int32_t   LONG, *PLONG;
typedef uint64_t  ULONGLONG, ULONG64, *PULONG64;
typedef int64_t   LONGLONG;
typedef uint64_t  ULONG_PTR, SIZE_T;
typedef int64_t   LONG_PTR;
typedef void      VOID, *PVOID;
typedef void     *HANDLE;
typedef UCHAR     KIRQL;
typedef ULONG_PTR KSPIN_LOCK, *PKSPIN_LOCK;
typedef ULONG_PTR KAFFINITY;

#ifndef TRUE
#define TRUE  ((BOOLEAN)1)
#define FALSE ((BOOLEAN)0)
#endif
#ifndef NULL
#define NULL  ((void *)0)
#endif

#define NT_SUCCESS(s) ((NTSTATUS)(s) >= 0)

#define STATUS_SUCCESS                      ((NTSTATUS)0x00000000L)
#define STATUS_PENDING                      ((NTSTATUS)0x00000103L)
#define STATUS_ALREADY_COMPLETE             ((NTSTATUS)0x0000010AL)
#define STATUS_UNSUCCESSFUL                 ((NTSTATUS)0xC0000001L)
#define STATUS_NOT_IMPLEMENTED              ((NTSTATUS)0xC0000002L)
#define STATUS_INVALID_PARAMETER            ((NTSTATUS)0xC000000DL)
#define STATUS_INVALID_DEVICE_REQUEST       ((NTSTATUS)0xC0000010L)
#define STATUS_NO_MEMORY                    ((NTSTATUS)0xC0000017L)
#define STATUS_BUFFER_TOO_SMALL             ((NTSTATUS)0xC0000023L)
#define STATUS_INSUFFICIENT_RESOURCES       ((NTSTATUS)0xC000009AL)
#define STATUS_NOT_SUPPORTED                        ((NTSTATUS)0xC00000BBL)
#define STATUS_GRAPHICS_NO_MORE_ELEMENTS_IN_DATASET ((NTSTATUS)0xC01E0300L)
#define STATUS_GRAPHICS_NO_RECOMMENDED_FUNCTIONAL_VIDPN ((NTSTATUS)0xC01E0323L)
#define STATUS_GRAPHICS_MODE_ALREADY_IN_MODESET     ((NTSTATUS)0xC01E0314L)
#define STATUS_GRAPHICS_MONITOR_NO_MORE_DESCRIPTOR_DATA ((NTSTATUS)0xC01E0329L)
#define STATUS_GRAPHICS_DATASET_IS_EMPTY            ((NTSTATUS)0xC01E0342L)
#define STATUS_GRAPHICS_NO_PREFERRED_MODE           ((NTSTATUS)0xC01E031EL)

#define KernelMode                          0
#define UserMode                            1
#define Executive                           0
#define NotificationEvent                   0
#define SynchronizationEvent                1
#define MmNonCached                         0
#define MmCached                            1
#define MmWriteCombined                     2
#define POOL_FLAG_NON_PAGED                 0x0000000000000040ULL
#define OBJ_CASE_INSENSITIVE                0x00000040u
#define OBJ_KERNEL_HANDLE                   0x00000200u
#define KEY_ALL_ACCESS                      0x000F003Fu
#define REG_OPTION_NON_VOLATILE             0x00000000u
#define REG_DWORD                           4u
#define GENERIC_READ                        0x80000000u
#define FILE_READ_DATA                      0x00000001u
#define FILE_SHARE_READ                     0x00000001u
#define FILE_OPEN                           0x00000001u
#define FILE_SYNCHRONOUS_IO_NONALERT        0x00000020u
#define FILE_NON_DIRECTORY_FILE             0x00000040u
#define FileStandardInformation             5u

typedef union _LARGE_INTEGER {
    struct { ULONG LowPart; LONG HighPart; } u;
    LONGLONG QuadPart;
} LARGE_INTEGER, *PLARGE_INTEGER;

typedef LARGE_INTEGER PHYSICAL_ADDRESS, *PPHYSICAL_ADDRESS;

typedef struct _LUID {
    ULONG LowPart;
    LONG  HighPart;
} LUID, *PLUID;

typedef struct _UNICODE_STRING {
    USHORT Length;
    USHORT MaximumLength;
    PWCHAR Buffer;
} UNICODE_STRING, *PUNICODE_STRING;

typedef struct _OBJECT_ATTRIBUTES {
    ULONG           Length;
    HANDLE          RootDirectory;
    PUNICODE_STRING ObjectName;
    ULONG           Attributes;
    PVOID           SecurityDescriptor;
    PVOID           SecurityQualityOfService;
} OBJECT_ATTRIBUTES, *POBJECT_ATTRIBUTES;

typedef struct _IO_STATUS_BLOCK {
    union { NTSTATUS Status; PVOID Pointer; };
    ULONG_PTR Information;
} IO_STATUS_BLOCK, *PIO_STATUS_BLOCK;

typedef struct _FILE_STANDARD_INFORMATION {
    LARGE_INTEGER AllocationSize;
    LARGE_INTEGER EndOfFile;
    ULONG         NumberOfLinks;
    BOOLEAN       DeletePending;
    BOOLEAN       Directory;
    USHORT        Reserved;
} FILE_STANDARD_INFORMATION;

typedef struct _LIST_ENTRY {
    struct _LIST_ENTRY *Flink;
    struct _LIST_ENTRY *Blink;
} LIST_ENTRY, *PLIST_ENTRY;

typedef struct _DISPATCHER_HEADER {
    UCHAR Type;
    UCHAR Signalling;
    UCHAR Size;
    UCHAR Reserved;
    LONG  SignalState;
    LIST_ENTRY WaitListHead;
} DISPATCHER_HEADER;

typedef struct _KEVENT {
    DISPATCHER_HEADER Header;
} KEVENT, *PKEVENT;

typedef struct _MDL {
    struct _MDL *Next;
    int16_t      Size;
    int16_t      MdlFlags;
    uint32_t     AllocationProcessorNumber;
    PVOID        Process;
    PVOID        MappedSystemVa;
    PVOID        StartVa;
    ULONG        ByteCount;
    ULONG        ByteOffset;
} MDL, *PMDL;

#define CmResourceTypeInterrupt 2
#define CmResourceTypeMemory    3

#pragma pack(push, 4)
typedef struct _CM_PARTIAL_RESOURCE_DESCRIPTOR {
    UCHAR  Type;
    UCHAR  ShareDisposition;
    USHORT Flags;
    union {
        struct { PHYSICAL_ADDRESS Start; ULONG Length; } Memory;
        struct { ULONG Level; ULONG Vector; KAFFINITY Affinity; } Interrupt;
        struct { ULONG Data[3]; } Generic;
    } u;
} CM_PARTIAL_RESOURCE_DESCRIPTOR, *PCM_PARTIAL_RESOURCE_DESCRIPTOR;

typedef struct _CM_PARTIAL_RESOURCE_LIST {
    USHORT Version;
    USHORT Revision;
    ULONG  Count;
    CM_PARTIAL_RESOURCE_DESCRIPTOR PartialDescriptors[1];
} CM_PARTIAL_RESOURCE_LIST, *PCM_PARTIAL_RESOURCE_LIST;

typedef struct _CM_FULL_RESOURCE_DESCRIPTOR {
    ULONG InterfaceType;
    ULONG BusNumber;
    CM_PARTIAL_RESOURCE_LIST PartialResourceList;
} CM_FULL_RESOURCE_DESCRIPTOR;

typedef struct _CM_RESOURCE_LIST {
    ULONG Count;
    CM_FULL_RESOURCE_DESCRIPTOR List[1];
} CM_RESOURCE_LIST, *PCM_RESOURCE_LIST;
#pragma pack(pop)

/* =========================================================================
 * WDDM 2.0 (Version 0x5023) KMD Interfaces (Verified against dxgkrnl.sys)
 * ========================================================================= */
#define IOCTL_VIDEO_DXGK_INITIALIZE          0x0023003Fu
#define IOCTL_VIDEO_DXGK_INITIALIZE_DOD      0x00230043u
#define IOCTL_VIDEO_DXGK_INITIALIZE_V2       0x00230047u /* Win8/10/11 WDDM 1.2..3.2 displib.lib */
#define IOCTL_VIDEO_DXGK_UNINITIALIZE        0x0023004Bu
#define DXGKDDI_INTERFACE_VERSION_WDDM2_0    0x00005023u
#define DXGKDDI_INTERFACE_VERSION_WDDM2_7    0x0000C004u
#define DXGKDDI_WDDMv2_7                     0x00002700u
#define DXGKDDI_WDDMv2_9                     0x00002900u

/* DXGK_DISPLAY_DRIVERCAPS_EXTENSION bits (binary-verified dxgkrnl.sys 0x1401012dc..0x140101308) */
#define DXGK_DISPCAPS_EXT_VIRTUAL_MODE          0x00000002u /* bit 1: VirtualModeSupport */
#define DXGK_DISPCAPS_EXT_VIRTUAL_REFRESH_RATE  0x00000020u /* bit 5: VirtualRefreshRateSupport (DRR/VRR, requires WDDM 2.9 + bit 1) */

/* Binary-verified Win11 26H2 KMDDOD_INITIALIZATION_DATA (0x150 bytes, BasicDisplay.sys 0x1400140bc..0x1400141f8) */
typedef struct _KMDDOD_INITIALIZATION_DATA {
    ULONG Version;                                      /* +0x000 */
    ULONG Pad0;                                         /* +0x004 */
    PVOID DxgkDdiAddDevice;                             /* +0x008 */
    PVOID DxgkDdiStartDevice;                           /* +0x010 */
    PVOID DxgkDdiStopDevice;                            /* +0x018 */
    PVOID DxgkDdiRemoveDevice;                          /* +0x020 */
    PVOID DxgkDdiDispatchIoRequest;                     /* +0x028 */
    PVOID DxgkDdiInterruptRoutine;                      /* +0x030 */
    PVOID DxgkDdiDpcRoutine;                            /* +0x038 */
    PVOID DxgkDdiQueryChildRelations;                   /* +0x040 */
    PVOID DxgkDdiQueryChildStatus;                      /* +0x048 */
    PVOID DxgkDdiQueryDeviceDescriptor;                 /* +0x050 */
    PVOID DxgkDdiSetPowerState;                         /* +0x058 */
    PVOID DxgkDdiNotifyAcpiEvent;                       /* +0x060 */
    PVOID DxgkDdiResetDevice;                           /* +0x068 */
    PVOID DxgkDdiUnload;                                /* +0x070 */
    PVOID DxgkDdiQueryInterface;                        /* +0x078 */
    PVOID DxgkDdiControlEtwLogging;                     /* +0x080 */
    PVOID DxgkDdiQueryAdapterInfo;                      /* +0x088 */
    PVOID DxgkDdiSetPalette;                            /* +0x090 */
    PVOID DxgkDdiSetPointerPosition;                    /* +0x098 */
    PVOID DxgkDdiSetPointerShape;                       /* +0x0A0 */
    PVOID DxgkDdiEscape;                                /* +0x0A8 */
    PVOID DxgkDdiCollectDbgInfo;                        /* +0x0B0 */
    PVOID DxgkDdiIsSupportedVidPn;                      /* +0x0B8 */
    PVOID DxgkDdiRecommendFunctionalVidPn;              /* +0x0C0 */
    PVOID DxgkDdiEnumVidPnCofuncModality;               /* +0x0C8 */
    PVOID DxgkDdiSetVidPnSourceVisibility;              /* +0x0D0 */
    PVOID DxgkDdiCommitVidPn;                           /* +0x0D8 */
    PVOID DxgkDdiUpdateActiveVidPnPresentPath;          /* +0x0E0 */
    PVOID DxgkDdiRecommendMonitorModes;                 /* +0x0E8 */
    PVOID DxgkDdiReservedF0;                            /* +0x0F0 (NULL in BasicDisplay) */
    PVOID DxgkDdiQueryVidPnHWCapability;                /* +0x0F8 */
    PVOID DxgkDdiPresentDisplayOnly;                    /* +0x100 */
    PVOID DxgkDdiStopDeviceAndReleasePostDisplayOwnership; /* +0x108 */
    PVOID DxgkDdiSystemDisplayEnable;                   /* +0x110 */
    PVOID DxgkDdiSystemDisplayWrite;                    /* +0x118 */
    PVOID DxgkDdiGetChildContainerId;                   /* +0x120 */
    PVOID DxgkDdiControlInterrupt;                      /* +0x128 */
    PVOID DxgkDdiSetPowerComponentFState;               /* +0x130 */
    PVOID DxgkDdiPowerRuntimeControlRequest;            /* +0x138 */
    PVOID DxgkDdiNotifySurpriseRemoval;                 /* +0x140 */
    PVOID DxgkDdiReserved148;                           /* +0x148 */
} KMDDOD_INITIALIZATION_DATA, *PKMDDOD_INITIALIZATION_DATA;

_Static_assert(sizeof(KMDDOD_INITIALIZATION_DATA) == 0x150, "KMDDOD_INITIALIZATION_DATA must be 0x150 bytes");
_Static_assert(offsetof(KMDDOD_INITIALIZATION_DATA, DxgkDdiRemoveDevice) == 0x020, "KMDOD Remove off");
_Static_assert(offsetof(KMDDOD_INITIALIZATION_DATA, DxgkDdiQueryChildRelations) == 0x040, "KMDOD ChildRel off");
_Static_assert(offsetof(KMDDOD_INITIALIZATION_DATA, DxgkDdiSetPowerState) == 0x058, "KMDOD SetPower off");
_Static_assert(offsetof(KMDDOD_INITIALIZATION_DATA, DxgkDdiResetDevice) == 0x068, "KMDOD Reset off");
_Static_assert(offsetof(KMDDOD_INITIALIZATION_DATA, DxgkDdiUnload) == 0x070, "KMDOD Unload off");
_Static_assert(offsetof(KMDDOD_INITIALIZATION_DATA, DxgkDdiQueryAdapterInfo) == 0x088, "KMDOD QAI off");
_Static_assert(offsetof(KMDDOD_INITIALIZATION_DATA, DxgkDdiEscape) == 0x0A8, "KMDOD Escape off");
_Static_assert(offsetof(KMDDOD_INITIALIZATION_DATA, DxgkDdiRecommendFunctionalVidPn) == 0x0C0, "KMDOD RecFuncVidPn off");
_Static_assert(offsetof(KMDDOD_INITIALIZATION_DATA, DxgkDdiQueryVidPnHWCapability) == 0x0F8, "KMDOD QueryVidPnHWCaps off");
_Static_assert(offsetof(KMDDOD_INITIALIZATION_DATA, DxgkDdiPresentDisplayOnly) == 0x100, "KMDOD PresentDisplayOnly off");
_Static_assert(offsetof(KMDDOD_INITIALIZATION_DATA, DxgkDdiStopDeviceAndReleasePostDisplayOwnership) == 0x108, "KMDOD StopRelease off");
_Static_assert(offsetof(KMDDOD_INITIALIZATION_DATA, DxgkDdiSystemDisplayEnable) == 0x110, "KMDOD SysDispEnable off");
_Static_assert(offsetof(KMDDOD_INITIALIZATION_DATA, DxgkDdiSystemDisplayWrite) == 0x118, "KMDOD SysDispWrite off");

typedef struct _DRIVER_INITIALIZATION_DATA {
    ULONG Version;                                      /* +0x000 */
    ULONG Pad0;                                         /* +0x004 */
    PVOID DxgkDdiAddDevice;                             /* +0x008 */
    PVOID DxgkDdiStartDevice;                           /* +0x010 */
    PVOID DxgkDdiStopDevice;                            /* +0x018 */
    PVOID DxgkDdiRemoveDevice;                          /* +0x020 */
    PVOID DxgkDdiDispatchIoRequest;                     /* +0x028 */
    PVOID DxgkDdiInterruptRoutine;                      /* +0x030 */
    PVOID DxgkDdiDpcRoutine;                            /* +0x038 */
    PVOID DxgkDdiQueryChildRelations;                   /* +0x040 */
    PVOID DxgkDdiQueryChildStatus;                      /* +0x048 */
    PVOID DxgkDdiQueryDeviceDescriptor;                 /* +0x050 */
    PVOID DxgkDdiSetPowerState;                         /* +0x058 */
    PVOID DxgkDdiNotifyAcpiEvent;                       /* +0x060 */
    PVOID DxgkDdiResetDevice;                           /* +0x068 */
    PVOID DxgkDdiUnload;                                /* +0x070 */
    PVOID DxgkDdiQueryInterface;                        /* +0x078 */
    PVOID DxgkDdiControlEtwLogging;                     /* +0x080 */
    PVOID DxgkDdiQueryAdapterInfo;                      /* +0x088 */
    PVOID DxgkDdiCreateDevice;                          /* +0x090 */
    PVOID DxgkDdiCreateAllocation;                      /* +0x098 */
    PVOID DxgkDdiDestroyAllocation;                     /* +0x0A0 */
    PVOID DxgkDdiDescribeAllocation;                    /* +0x0A8 */
    PVOID DxgkDdiGetStandardAllocationDriverData;       /* +0x0B0 */
    PVOID DxgkDdiAcquireSwizzlingRange;                 /* +0x0B8 */
    PVOID DxgkDdiReleaseSwizzlingRange;                 /* +0x0C0 */
    PVOID DxgkDdiPatch;                                 /* +0x0C8 */
    PVOID DxgkDdiSubmitCommand;                         /* +0x0D0 */
    PVOID DxgkDdiPreemptCommand;                        /* +0x0D8 */
    PVOID DxgkDdiBuildPagingBuffer;                     /* +0x0E0 */
    PVOID DxgkDdiSetPalette;                            /* +0x0E8 */
    PVOID DxgkDdiSetPointerPosition;                    /* +0x0F0 */
    PVOID DxgkDdiSetPointerShape;                       /* +0x0F8 */
    PVOID DxgkDdiResetFromTimeout;                      /* +0x100 */
    PVOID DxgkDdiRestartFromTimeout;                    /* +0x108 */
    PVOID DxgkDdiEscape;                                /* +0x110 */
    PVOID DxgkDdiCollectDbgInfo;                        /* +0x118 */
    PVOID DxgkDdiQueryCurrentFence;                     /* +0x120 */
    PVOID DxgkDdiIsSupportedVidPn;                      /* +0x128 */
    PVOID DxgkDdiRecommendFunctionalVidPn;              /* +0x130 */
    PVOID DxgkDdiEnumVidPnCofuncModality;               /* +0x138 */
    PVOID DxgkDdiSetVidPnSourceAddress;                 /* +0x140 */
    PVOID DxgkDdiSetVidPnSourceVisibility;              /* +0x148 */
    PVOID DxgkDdiCommitVidPn;                           /* +0x150 */
    PVOID DxgkDdiUpdateActiveVidPnPresentPath;          /* +0x158 */
    PVOID DxgkDdiRecommendMonitorModes;                 /* +0x160 */
    PVOID DxgkDdiRecommendVidPnTopology;                /* +0x168 */
    PVOID DxgkDdiGetScanLine;                           /* +0x170 */
    PVOID DxgkDdiStopCapture;                           /* +0x178 */
    PVOID DxgkDdiControlInterrupt;                      /* +0x180 */
    PVOID DxgkDdiCreateOverlay;                         /* +0x188 */
    PVOID DxgkDdiDestroyDevice;                         /* +0x190 */
    PVOID DxgkDdiOpenAllocation;                        /* +0x198 */
    PVOID DxgkDdiCloseAllocation;                       /* +0x1A0 */
    PVOID DxgkDdiRender;                                /* +0x1A8 */
    PVOID DxgkDdiPresent;                               /* +0x1B0 */
    PVOID DxgkDdiUpdateOverlay;                         /* +0x1B8 */
    PVOID DxgkDdiFlipOverlay;                           /* +0x1C0 */
    PVOID DxgkDdiDestroyOverlay;                        /* +0x1C8 */
    PVOID DxgkDdiCreateContext;                         /* +0x1D0 -> DXGADAPTER +0x308 (0x2002) */
    PVOID DxgkDdiDestroyContext;                        /* +0x1D8 -> DXGADAPTER +0x310 (0x2002) */
    PVOID DxgkDdiLinkDevice;                            /* +0x1E0 */
    PVOID DxgkDdiSetDisplayPrivateDriverFormat;         /* +0x1E8 -> DXGADAPTER +0x318 (0x2002) */
    PVOID DxgkDdiDescribePageTable;                     /* +0x1F0 */
    PVOID DxgkDdiUpdatePageTable;                       /* +0x1F8 */
    PVOID DxgkDdiUpdatePageDirectory;                   /* +0x200 */
    PVOID DxgkDdiMovePageDirectory;                     /* +0x208 */
    PVOID DxgkDdiSubmitRender;                          /* +0x210 (dispmprt.h) */
    PVOID DxgkDdiCreateAllocation2;                     /* +0x218 (dispmprt.h) */
    PVOID DxgkDdiRenderKm;                              /* +0x220 -> DXGADAPTER +0x320 (0x2002) */
    PVOID Reserved;                                     /* +0x228 (MUST BE NULL per Microsoft dispmprt.h!) */
    PVOID DxgkDdiQueryVidPnHWCapability;                /* +0x230 (dispmprt.h & qcdxkm8480.sys) */
    PVOID DxgkDdiSetPowerComponentFState;               /* +0x238 -> DXGADAPTER +0x348 (0x3005) */
    PVOID DxgkDdiQueryDependentEngineGroup;             /* +0x240 -> DXGADAPTER +0x328 (0x3000) */
    PVOID DxgkDdiQueryEngineStatus;                     /* +0x248 -> DXGADAPTER +0x330 (0x3000) */
    PVOID DxgkDdiResetEngine;                           /* +0x250 -> DXGADAPTER +0x338 (0x3000) */
    PVOID DxgkDdiStopDeviceAndReleasePostDisplayOwnership; /* +0x258 */
    PVOID DxgkDdiSystemDisplayEnable;                   /* +0x260 */
    PVOID DxgkDdiSystemDisplayWrite;                    /* +0x268 */
    PVOID DxgkDdiCancelCommand;                         /* +0x270 -> DXGADAPTER +0x360 (0x3004) */
    PVOID DxgkDdiGetChildContainerId;                   /* +0x278 (dispmprt.h) */
    PVOID DxgkDdiPowerRuntimeControlRequest;            /* +0x280 -> DXGADAPTER +0x350 (0x3005) */
    PVOID DxgkDdiSetVidPnSourceAddressWithMultiPlaneOverlay; /* +0x288 -> DXGADAPTER +0x368 (0x300b) */
    PVOID DxgkDdiNotifySurpriseRemoval;                 /* +0x290 (dispmprt.h; NULL in qcdxkm8480) */
    PVOID DxgkDdiGetNodeMetadata;                       /* +0x298 -> DXGADAPTER +0x370 (0x4000) */
    PVOID DxgkDdiSetPowerPState;                        /* +0x2A0 (dispmprt.h; reserved/NULL) */
    PVOID DxgkDdiControlInterrupt2;                     /* +0x2A8 (dispmprt.h & qcdxkm8480.sys) */
    PVOID DxgkDdiCheckMultiPlaneOverlaySupport;         /* +0x2B0 -> DXGADAPTER +0x388 (0x4000) */
    PVOID DxgkDdiCalibrateGpuClock;                     /* +0x2B8 -> DXGADAPTER +0x390 (0x4002) */
    PVOID DxgkDdiFormatHistoryBuffer;                   /* +0x2C0 -> DXGADAPTER +0x398 (0x4002) */
    PVOID DxgkDdiRenderGdi;                             /* +0x2C8 -> DXGADAPTER +0x3a0 (0x5000) */
    PVOID DxgkDdiSubmitCommandVirtual;                  /* +0x2D0 -> DXGADAPTER +0x3a8 (0x5000) */
    PVOID DxgkDdiSetRootPageTable;                      /* +0x2D8 -> DXGADAPTER +0x3b0 (0x5000) */
    PVOID DxgkDdiGetRootPageTableSize;                  /* +0x2E0 -> DXGADAPTER +0x3b8 (0x5000) */
    PVOID DxgkDdiMapCpuHostAperture;                    /* +0x2E8 -> DXGADAPTER +0x3c0 (0x5000) */
    PVOID DxgkDdiUnmapCpuHostAperture;                  /* +0x2F0 -> DXGADAPTER +0x3c8 (0x5000) */
    PVOID DxgkDdiCheckMultiPlaneOverlaySupport2;        /* +0x2F8 -> DXGADAPTER +0x3e0 (0x5000) */
    PVOID DxgkDdiCreateProcess;                         /* +0x300 -> DXGADAPTER +0x3d0 (0x5000) */
    PVOID DxgkDdiDestroyProcess;                        /* +0x308 -> DXGADAPTER +0x3d8 (0x5000) */
    PVOID DxgkDdiSetVidPnSourceAddressWithMultiPlaneOverlay2; /* +0x310 -> DXGADAPTER +0x3e8 (0x5000) */
    PVOID DxgkDdiReserved_318;                          /* +0x318 (NULL in qcdxkm850 & BasicRender) */
    PVOID DxgkDdiReserved_320;                          /* +0x320 (NULL in qcdxkm850 & BasicRender) */
    PVOID DxgkDdiPowerRuntimeSetDeviceHandle;           /* +0x328 (dispmprt.h) */
    PVOID DxgkDdiSetStablePowerState;                   /* +0x330 -> DXGADAPTER +0x3f0 (0x5008) */
    PVOID DxgkDdiSetVideoProtectedRegion;               /* +0x338 -> DXGADAPTER +0x3f8 (0x5008) */
    /* WDDM 2.1 (0x6003) .. WDDM 2.7 (0xC004) — verified against Microsoft dispmprt.h & qcdxkm8480.sys */
    PVOID DxgkDdiCheckMultiPlaneOverlaySupport3;        /* +0x340 (WDDM 2.1) */
    PVOID DxgkDdiSetVidPnSourceAddressWithMultiPlaneOverlay3; /* +0x348 (WDDM 2.1) */
    PVOID DxgkDdiPostMultiPlaneOverlayPresent;          /* +0x350 (WDDM 2.1) */
    PVOID DxgkDdiValidateUpdateAllocationProperty;      /* +0x358 (WDDM 2.1) */
    PVOID DxgkDdiControlModeBehavior;                   /* +0x360 (WDDM 2.1) */
    PVOID DxgkDdiUpdateMonitorLinkInfo;                 /* +0x368 (WDDM 2.1) */
    PVOID DxgkDdiCreateHwContext;                       /* +0x370 (WDDM 2.2) */
    PVOID DxgkDdiDestroyHwContext;                      /* +0x378 (WDDM 2.2) */
    PVOID DxgkDdiCreateHwQueue;                         /* +0x380 (WDDM 2.2) */
    PVOID DxgkDdiDestroyHwQueue;                        /* +0x388 (WDDM 2.2) */
    PVOID DxgkDdiSubmitCommandToHwQueue;                /* +0x390 (WDDM 2.2) */
    PVOID DxgkDdiSwitchToHwContextList;                 /* +0x398 (WDDM 2.2) */
    PVOID DxgkDdiResetHwEngine;                         /* +0x3A0 (WDDM 2.2) */
    PVOID DxgkDdiCreatePeriodicFrameNotification;       /* +0x3A8 (WDDM 2.2) */
    PVOID DxgkDdiDestroyPeriodicFrameNotification;      /* +0x3B0 (WDDM 2.2) */
    PVOID DxgkDdiSetTimingsFromVidPn;                   /* +0x3B8 (WDDM 2.2) */
    PVOID DxgkDdiSetTargetGamma;                        /* +0x3C0 (WDDM 2.2) */
    PVOID DxgkDdiSetTargetContentType;                  /* +0x3C8 (WDDM 2.2) */
    PVOID DxgkDdiSetTargetAnalogCopyProtection;         /* +0x3D0 (WDDM 2.2) */
    PVOID DxgkDdiSetTargetAdjustedColorimetry;          /* +0x3D8 (WDDM 2.2) */
    PVOID DxgkDdiDisplayDetectControl;                  /* +0x3E0 (WDDM 2.2) */
    PVOID DxgkDdiQueryConnectionChange;                 /* +0x3E8 (WDDM 2.2) */
    PVOID DxgkDdiExchangePreStartInfo;                  /* +0x3F0 (WDDM 2.2) */
    PVOID DxgkDdiGetMultiPlaneOverlayCaps;              /* +0x3F8 (WDDM 2.2) */
    PVOID DxgkDdiGetPostCompositionCaps;                /* +0x400 (WDDM 2.2) */
    PVOID DxgkDdiUpdateHwContextState;                  /* +0x408 (WDDM 2.3) */
    PVOID DxgkDdiCreateProtectedSession;                /* +0x410 (WDDM 2.3) */
    PVOID DxgkDdiDestroyProtectedSession;               /* +0x418 (WDDM 2.3) */
    PVOID DxgkDdiSetSchedulingLogBuffer;                /* +0x420 (WDDM 2.4) */
    PVOID DxgkDdiSetupPriorityBands;                    /* +0x428 (WDDM 2.4) */
    PVOID DxgkDdiNotifyFocusPresent;                    /* +0x430 (WDDM 2.4) */
    PVOID DxgkDdiSetContextSchedulingProperties;        /* +0x438 (WDDM 2.4) */
    PVOID DxgkDdiSuspendContext;                        /* +0x440 (WDDM 2.4) */
    PVOID DxgkDdiResumeContext;                         /* +0x448 (WDDM 2.4) */
    PVOID DxgkDdiSetVirtualMachineData;                 /* +0x450 (WDDM 2.4) */
    PVOID DxgkDdiBeginExclusiveAccess;                  /* +0x458 (WDDM 2.4) */
    PVOID DxgkDdiEndExclusiveAccess;                    /* +0x460 (WDDM 2.4) */
    PVOID DxgkDdiQueryDiagnosticTypesSupport;           /* +0x468 (WDDM 2.4) */
    PVOID DxgkDdiControlDiagnosticReporting;            /* +0x470 (WDDM 2.4) */
    PVOID DxgkDdiResumeHwEngine;                        /* +0x478 (WDDM 2.4) */
    PVOID DxgkDdiSignalMonitoredFence;                  /* +0x480 (WDDM 2.5) */
    PVOID DxgkDdiPresentToHwQueue;                      /* +0x488 (WDDM 2.5) */
    PVOID DxgkDdiValidateSubmitCommand;                 /* +0x490 (WDDM 2.5) */
    PVOID DxgkDdiSetTargetAdjustedColorimetry2;         /* +0x498 (WDDM 2.5) */
    PVOID DxgkDdiSetTrackedWorkloadPowerLevel;          /* +0x4A0 (WDDM 2.5) */
    PVOID DxgkDdiSaveMemoryForHotUpdate;                /* +0x4A8 (WDDM 2.6) */
    PVOID DxgkDdiRestoreMemoryForHotUpdate;             /* +0x4B0 (WDDM 2.6) */
    PVOID DxgkDdiCollectDiagnosticInfo;                 /* +0x4B8 (WDDM 2.6/2.7 required) */
    PVOID Reserved3;                                    /* +0x4C0 (WDDM 2.6) */
    PVOID DxgkDdiControlInterrupt3;                     /* +0x4C8 (WDDM 2.7) */
} DRIVER_INITIALIZATION_DATA, *PDRIVER_INITIALIZATION_DATA;

_Static_assert(sizeof(DRIVER_INITIALIZATION_DATA) == 0x4D0, "WDDM 2.7 DRIVER_INITIALIZATION_DATA must be 0x4D0 bytes");
_Static_assert(offsetof(DRIVER_INITIALIZATION_DATA, DxgkDdiUpdateMonitorLinkInfo) == 0x368, "UpdateMonitorLinkInfo off");
_Static_assert(offsetof(DRIVER_INITIALIZATION_DATA, DxgkDdiSetTargetAdjustedColorimetry) == 0x3D8, "SetTargetAdjColor off");
_Static_assert(offsetof(DRIVER_INITIALIZATION_DATA, DxgkDdiSetTargetAdjustedColorimetry2) == 0x498, "SetTargetAdjColor2 off");
_Static_assert(offsetof(DRIVER_INITIALIZATION_DATA, DxgkDdiCollectDiagnosticInfo) == 0x4B8, "CollectDiagnosticInfo off");
_Static_assert(offsetof(DRIVER_INITIALIZATION_DATA, DxgkDdiControlInterrupt3) == 0x4C8, "ControlInterrupt3 off");
_Static_assert(offsetof(DRIVER_INITIALIZATION_DATA, DxgkDdiAddDevice) == 0x008, "AddDevice off");
_Static_assert(offsetof(DRIVER_INITIALIZATION_DATA, DxgkDdiUnload) == 0x070, "Unload off");
_Static_assert(offsetof(DRIVER_INITIALIZATION_DATA, DxgkDdiQueryAdapterInfo) == 0x088, "QueryAdapterInfo off");
_Static_assert(offsetof(DRIVER_INITIALIZATION_DATA, DxgkDdiEscape) == 0x110, "Escape off");
_Static_assert(offsetof(DRIVER_INITIALIZATION_DATA, DxgkDdiRenderKm) == 0x220, "RenderKm off");
_Static_assert(offsetof(DRIVER_INITIALIZATION_DATA, Reserved) == 0x228, "Reserved off");
_Static_assert(offsetof(DRIVER_INITIALIZATION_DATA, DxgkDdiQueryVidPnHWCapability) == 0x230, "QueryVidPnHWCaps off");
_Static_assert(offsetof(DRIVER_INITIALIZATION_DATA, DxgkDdiQueryDependentEngineGroup) == 0x240, "QueryDepEngine off");
_Static_assert(offsetof(DRIVER_INITIALIZATION_DATA, DxgkDdiQueryEngineStatus) == 0x248, "QueryEngineStatus off");
_Static_assert(offsetof(DRIVER_INITIALIZATION_DATA, DxgkDdiResetEngine) == 0x250, "ResetEngine off");
_Static_assert(offsetof(DRIVER_INITIALIZATION_DATA, DxgkDdiCancelCommand) == 0x270, "CancelCommand off");
_Static_assert(offsetof(DRIVER_INITIALIZATION_DATA, DxgkDdiGetChildContainerId) == 0x278, "GetChildContainerId off");
_Static_assert(offsetof(DRIVER_INITIALIZATION_DATA, DxgkDdiNotifySurpriseRemoval) == 0x290, "NotifySurpriseRemoval off");
_Static_assert(offsetof(DRIVER_INITIALIZATION_DATA, DxgkDdiGetNodeMetadata) == 0x298, "GetNodeMetadata off");
_Static_assert(offsetof(DRIVER_INITIALIZATION_DATA, DxgkDdiSetPowerPState) == 0x2A0, "SetPowerPState off");
_Static_assert(offsetof(DRIVER_INITIALIZATION_DATA, DxgkDdiControlInterrupt2) == 0x2A8, "ControlInterrupt2 off");
_Static_assert(offsetof(DRIVER_INITIALIZATION_DATA, DxgkDdiSetTimingsFromVidPn) == 0x3B8, "SetTimingsFromVidPn off");
_Static_assert(offsetof(DRIVER_INITIALIZATION_DATA, DxgkDdiDisplayDetectControl) == 0x3E0, "DisplayDetectControl off");
_Static_assert(offsetof(DRIVER_INITIALIZATION_DATA, DxgkDdiQueryConnectionChange) == 0x3E8, "QueryConnectionChange off");
_Static_assert(offsetof(DRIVER_INITIALIZATION_DATA, DxgkDdiExchangePreStartInfo) == 0x3F0, "ExchangePreStartInfo off");
_Static_assert(offsetof(DRIVER_INITIALIZATION_DATA, DxgkDdiCalibrateGpuClock) == 0x2B8, "CalibrateGpuClock off");
_Static_assert(offsetof(DRIVER_INITIALIZATION_DATA, DxgkDdiSubmitCommandVirtual) == 0x2D0, "SubmitCommandVirtual off");
_Static_assert(offsetof(DRIVER_INITIALIZATION_DATA, DxgkDdiCreateProcess) == 0x300, "CreateProcess off");
_Static_assert(offsetof(DRIVER_INITIALIZATION_DATA, DxgkDdiDestroyProcess) == 0x308, "DestroyProcess off");
_Static_assert(offsetof(DRIVER_INITIALIZATION_DATA, DxgkDdiSetStablePowerState) == 0x330, "SetStablePowerState off");

/* DXGKRNL_INTERFACE (passed to DxgkDdiStartDevice; EVERY offset binary-verified
 * against Win11 26H2 ARM64 BasicDisplay.sys & BasicRender.sys!) */
typedef struct _DXGKRNL_INTERFACE {
    ULONG  Size;                              /* +0x00 */
    ULONG  Version;                           /* +0x04 */
    HANDLE DeviceHandle;                      /* +0x08 */
    PVOID  DxgkCbEvalAcpiMethod;              /* +0x10 */
    PVOID  DxgkCbGetDeviceInformation;        /* +0x18 */
    PVOID  DxgkCbIndicateChildStatus;         /* +0x20 */
    PVOID  DxgkCbReserved28;                  /* +0x28 */
    PVOID  DxgkCbQueueDpc;                    /* +0x30 */
    PVOID  DxgkCbQueryServices;               /* +0x38 */
    PVOID  DxgkCbReserved40;                  /* +0x40 */
    PVOID  DxgkCbSynchronizeExecution;        /* +0x48 */
    PVOID  DxgkCbReserved50;                  /* +0x50 */
    PVOID  DxgkCbReserved58;                  /* +0x58 */
    PVOID  DxgkCbReserved60;                  /* +0x60 */
    PVOID  DxgkCbReserved68;                  /* +0x68 */
    PVOID  DxgkCbReserved70;                  /* +0x70 */
    PVOID  DxgkCbReserved78;                  /* +0x78 */
    PVOID  DxgkCbNotifyInterrupt;             /* +0x80 */
    PVOID  DxgkCbNotifyDpc;                   /* +0x88 */
    PVOID  DxgkCbQueryVidPnInterface;         /* +0x90 (verified BasicDisplay 0x140010220) */
    PVOID  DxgkCbQueryMonitorInterface;       /* +0x98 */
    PVOID  DxgkCbGetHandledStatus;            /* +0xA0 */
    PVOID  DxgkCbReservedA8;                  /* +0xA8 */
    PVOID  DxgkCbReservedB0;                  /* +0xB0 */
    PVOID  DxgkCbReservedB8;                  /* +0xB8 */
    PVOID  DxgkCbReservedC0;                  /* +0xC0 */
    PVOID  DxgkCbReservedC8;                  /* +0xC8 */
    PVOID  DxgkCbReservedD0;                  /* +0xD0 */
    PVOID  DxgkCbAcquirePostDisplayOwnership; /* +0xD8 (verified BasicDisplay 0x14000d068) */
    PVOID  DxgkCbReservedE0;                  /* +0xE0 */
    PVOID  DxgkCbReservedE8;                  /* +0xE8 */
    PVOID  DxgkCbReservedF0;                  /* +0xF0 */
    PVOID  DxgkCbReservedF8;                  /* +0xF8 */
    PVOID  DxgkCbReserved100;                 /* +0x100 */
    PVOID  DxgkCbReserved108;                 /* +0x108 */
    PVOID  DxgkCbReserved110;                 /* +0x110 */
    PVOID  DxgkCbReserved118;                 /* +0x118 */
    PVOID  DxgkCbAcquireHandleData;           /* +0x120 (verified BasicRender 0x140002f3c) */
    PVOID  DxgkCbReleaseHandleData;           /* +0x128 (verified BasicRender 0x140002f90) */
    PVOID  DxgkCbReserved130;                 /* +0x130 */
} DXGKRNL_INTERFACE, *PDXGKRNL_INTERFACE;

_Static_assert(offsetof(DXGKRNL_INTERFACE, DeviceHandle) == 0x08, "DeviceHandle off");
_Static_assert(offsetof(DXGKRNL_INTERFACE, DxgkCbGetDeviceInformation) == 0x18, "GetDevInfo off");
_Static_assert(offsetof(DXGKRNL_INTERFACE, DxgkCbIndicateChildStatus) == 0x20, "IndChild off");
_Static_assert(offsetof(DXGKRNL_INTERFACE, DxgkCbQueueDpc) == 0x30, "QueueDpc off");
_Static_assert(offsetof(DXGKRNL_INTERFACE, DxgkCbQueryServices) == 0x38, "QuerySvc off");
_Static_assert(offsetof(DXGKRNL_INTERFACE, DxgkCbSynchronizeExecution) == 0x48, "SyncExec off");
_Static_assert(offsetof(DXGKRNL_INTERFACE, DxgkCbNotifyInterrupt) == 0x80, "NotifyInt off");
_Static_assert(offsetof(DXGKRNL_INTERFACE, DxgkCbNotifyDpc) == 0x88, "NotifyDpc off");
_Static_assert(offsetof(DXGKRNL_INTERFACE, DxgkCbQueryVidPnInterface) == 0x90, "QueryVidPn off");
_Static_assert(offsetof(DXGKRNL_INTERFACE, DxgkCbAcquirePostDisplayOwnership) == 0xD8, "AcqPostDisp off");
_Static_assert(offsetof(DXGKRNL_INTERFACE, DxgkCbAcquireHandleData) == 0x120, "AcqHandleData off");
_Static_assert(offsetof(DXGKRNL_INTERFACE, DxgkCbReleaseHandleData) == 0x128, "RelHandleData off");

typedef struct _DXGKARGCB_GETHANDLEDATA {
    ULONG hObject;
    ULONG Type;  /* 1 = DXGK_HANDLE_ALLOCATION */
    ULONG Flags;
} DXGKARGCB_GETHANDLEDATA;

typedef struct _DXGKCB_RELEASEHANDLEDATA {
    PVOID ReleaseObject;
    ULONG Type;
    ULONG Pad0;
} DXGKCB_RELEASEHANDLEDATA;

typedef PVOID (*PFN_DXGKCB_ACQUIRE_HANDLE_DATA)(
    const DXGKARGCB_GETHANDLEDATA *pGetHandleData,
    DXGKCB_RELEASEHANDLEDATA *pReleaseHandleData);
typedef VOID (*PFN_DXGKCB_RELEASE_HANDLE_DATA)(
    DXGKCB_RELEASEHANDLEDATA ReleaseHandleData);

typedef struct _DXGK_DISPLAY_INFORMATION {
    ULONG            Width;         /* +0x00 */
    ULONG            Height;        /* +0x04 */
    ULONG            Pitch;         /* +0x08 */
    ULONG            ColorFormat;   /* +0x0C (D3DDDIFMT_X8R8G8B8 = 22, A8R8G8B8 = 21) */
    PHYSICAL_ADDRESS PhysicAddress; /* +0x10 */
    ULONG            TargetId;      /* +0x18 */
    ULONG            AcpiId;        /* +0x1C */
} DXGK_DISPLAY_INFORMATION, *PDXGK_DISPLAY_INFORMATION;

_Static_assert(sizeof(DXGK_DISPLAY_INFORMATION) == 0x20, "DXGK_DISPLAY_INFORMATION must be 32 bytes");

typedef BOOLEAN (*PFN_DXGK_SYNC_ROUTINE)(PVOID Context);
typedef NTSTATUS (*PFN_DXGKCB_SYNCHRONIZE_EXECUTION)(
    HANDLE DeviceHandle, PFN_DXGK_SYNC_ROUTINE SynchronizeRoutine,
    PVOID Context, ULONG MessageNumber, PBOOLEAN ReturnValue);
typedef VOID (*PFN_DXGKCB_NOTIFY_INTERRUPT)(HANDLE DeviceHandle, PVOID NotifyData);
typedef BOOLEAN (*PFN_DXGKCB_QUEUE_DPC)(HANDLE DeviceHandle);
typedef VOID (*PFN_DXGKCB_NOTIFY_DPC)(HANDLE DeviceHandle);
typedef NTSTATUS (*PFN_DXGKCB_ACQUIRE_POST_DISPLAY_OWNERSHIP)(
    HANDLE DeviceHandle, PDXGK_DISPLAY_INFORMATION DisplayInfo);
typedef NTSTATUS (*PFN_DXGKCB_QUERYVIDPNINTERFACE)(
    HANDLE hVidPn, ULONG VidPnInterfaceVersion, const void **ppVidPnInterface);

#define DXGK_INTERRUPT_DMA_COMPLETED                      1u
#define DXGK_INTERRUPT_DMA_PREEMPTED                      2u
#define DXGK_INTERRUPT_CRTC_VSYNC                         3u
#define DXGK_INTERRUPT_CRTC_VSYNC_WITH_MPO                7u
#define DXGK_INTERRUPT_CRTC_VSYNC_WITH_MPO2              10u
#define HAOTIAN_FENCE_QUEUE_LEN      128u
#define HAOTIAN_NUM_NODES            8u /* Matches qcdxkm850 / qcdxkm8480 8-node 3D+Video topology */

#define HAOTIAN_UMD_PRIV_MAGIC       0x554E5448u /* 'HTNU' */
#define HAOTIAN_ALLOC_PRIV_MAGIC     0x414E5448u /* 'HTNA' */

/* Shared KMD -> UMD adapter metadata returned by DXGKQAITYPE_UMDRIVERPRIVATE */
typedef struct _HAOTIAN_UMD_ADAPTER_PRIV {
    uint32_t Magic;           /* HAOTIAN_UMD_PRIV_MAGIC */
    uint32_t Version;         /* 1 */
    uint32_t WddmVersion;     /* 0x2000 (WDDM 2.0) */
    uint32_t ChipId;          /* 0x44050001 (Adreno 830v2) */
    uint32_t NumNodes;        /* 8 (Qualcomm 3D + Video topology) */
    uint32_t FbWidth;         /* 1440 */
    uint32_t FbHeight;        /* 3200 */
    uint32_t FbStride;        /* 5760 */
    uint32_t GpuVaBits;       /* 39 */
    uint32_t GmemSize;        /* 12 MiB */
    uint32_t Reserved[6];
} HAOTIAN_UMD_ADAPTER_PRIV, *PHAOTIAN_UMD_ADAPTER_PRIV;

_Static_assert(sizeof(HAOTIAN_UMD_ADAPTER_PRIV) == 0x40, "HAOTIAN_UMD_ADAPTER_PRIV must be 0x40 bytes");

/* Clean 64-byte Qualcomm-style allocation private data shared between haotiand3d12.dll and haotiangpu.sys */
#define HAOTIAN_ALLOC_FLAG_PRIMARY    0x00000001u
#define HAOTIAN_ALLOC_FLAG_SHADOW     0x00000002u
#define HAOTIAN_ALLOC_FLAG_STAGING    0x00000004u
#define HAOTIAN_ALLOC_FLAG_GDI        0x00000008u
#define HAOTIAN_ALLOC_FLAG_CPUVISIBLE 0x00000010u
#define HAOTIAN_ALLOC_FLAG_CACHED     0x00000020u

typedef struct _HAOTIAN_ALLOC_PRIV {
    uint32_t Magic;           /* +0x00: HAOTIAN_ALLOC_PRIV_MAGIC ('HTNA') */
    uint32_t ResourceType;    /* +0x04: 1=Buffer, 3=Texture2D/Surface */
    uint32_t Width;           /* +0x08 */
    uint32_t Height;          /* +0x0C */
    uint32_t Depth;           /* +0x10 */
    uint32_t DxgiFormat;      /* +0x14: DXGI_FORMAT (87=BGRA8, 88=BGRX8, 28=RGBA8, etc.) */
    uint32_t Pitch;           /* +0x18: RowPitch in bytes */
    uint32_t Size;            /* +0x1C: Total byte size (page-aligned in KMD) */
    uint32_t MipLevels;       /* +0x20 */
    uint32_t ArraySize;       /* +0x24 */
    uint32_t SampleCount;     /* +0x28 */
    uint32_t Flags;           /* +0x2C: HAOTIAN_ALLOC_FLAG_* */
    uint32_t VidPnSourceId;   /* +0x30 */
    uint32_t RefreshNum;      /* +0x34 */
    uint32_t RefreshDen;      /* +0x38 */
    uint32_t Reserved;        /* +0x3C */
} HAOTIAN_ALLOC_PRIV, *PHAOTIAN_ALLOC_PRIV;

_Static_assert(sizeof(HAOTIAN_ALLOC_PRIV) == 0x40, "HAOTIAN_ALLOC_PRIV must be 0x40 bytes");

typedef struct _HAOTIAN_FENCE_WORK {
    ULONG InterruptType;
    ULONG FenceId;
    ULONG NodeOrdinal;
    ULONG Extra; /* EngineOrdinal for DMA_COMPLETED; LastCompletedFenceId for DMA_PREEMPTED */
} HAOTIAN_FENCE_WORK;

typedef struct _DXGK_DEVICE_INFO {
    PVOID              MiniportDeviceContext;
    PVOID              PhysicalDeviceObject;
    UNICODE_STRING     DeviceRegistryPath;
    PCM_RESOURCE_LIST  TranslatedResourceList;
    LARGE_INTEGER      SystemMemorySize;
    PHYSICAL_ADDRESS   HighestPhysicalAddress;
    PHYSICAL_ADDRESS   AgpApertureBase;
    SIZE_T             AgpApertureSize;
    ULONG              DockingState;
} DXGK_DEVICE_INFO, *PDXGK_DEVICE_INFO;

typedef struct _DXGK_START_INFO {
    ULONG RequiredDmaQueueEntry;
    UCHAR AdapterGuid[16];
    LUID  AdapterLuid;
} DXGK_START_INFO, *PDXGK_START_INFO;

/* DXGK_QUERYADAPTERINFOTYPE enum values (binary-verified against BasicRender.sys) */
#define DXGKQAITYPE_UMDRIVERPRIVATE            0u
#define DXGKQAITYPE_DRIVERCAPS                 1u
#define DXGKQAITYPE_QUERYSEGMENT               2u
#define DXGKQAITYPE_QUERYSEGMENT2              4u
#define DXGKQAITYPE_QUERYSEGMENT3              5u
#define DXGKQAITYPE_NUMPOWERCOMPONENTS         6u
#define DXGKQAITYPE_POWERCOMPONENTINFO         7u
#define DXGKQAITYPE_PREFERREDGPUNODE           8u
#define DXGKQAITYPE_HISTORYBUFFERPRECISION    10u
#define DXGKQAITYPE_QUERYSEGMENT4             11u
#define DXGKQAITYPE_SEGMENTMEMORYSTATE        12u
#define DXGKQAITYPE_GPUMMUCAPS                13u
#define DXGKQAITYPE_PAGETABLELEVELDESC        14u
#define DXGKQAITYPE_PHYSICALADAPTERCAPS       15u
#define DXGKQAITYPE_DISPLAY_DRIVERCAPS_EXT    16u
#define DXGKQAITYPE_QUERYCOLORIMETRYOVERRIDES 19u
#define DXGKQAITYPE_ADAPTERPERFDATA           24u
#define DXGKQAITYPE_ADAPTERPERFDATACAPS       25u
#define DXGKQAITYPE_NODEPERFDATA              26u
#define DXGKQAITYPE_GPUVERSION                27u
#define DXGKQAITYPE_DEVICE_TYPE_CAPS          28u
#define DXGKQAITYPE_WDDMDEVICECAPS            29u

typedef struct _DXGKARG_QUERYADAPTERINFO {
    ULONG  Type;
    PVOID  pInputData;
    ULONG  InputDataSize;
    ULONG  Pad0;
    PVOID  pOutputData;
    ULONG  OutputDataSize;
    ULONG  Flags;
} DXGKARG_QUERYADAPTERINFO, *PDXGKARG_QUERYADAPTERINFO;

typedef struct _DXGKARG_ESCAPE {
    HANDLE hDevice;
    ULONG  Flags;
    ULONG  Pad0;
    PVOID  pPrivateDriverData;
    ULONG  PrivateDriverDataSize;
    ULONG  Pad1;
    HANDLE hContext;
} DXGKARG_ESCAPE, *PDXGKARG_ESCAPE;

/* Exact 28-byte (0x1C) DXGK_CHILD_DESCRIPTOR (binary-verified BasicDisplay.sys 0x14000c860) */
typedef struct _DXGK_CHILD_DESCRIPTOR {
    ULONG   ChildDeviceType;             /* +0x00: 1 = TypeVideoOutput */
    ULONG   InterfaceTechnology;         /* +0x04: 0x80000000 = D3DKMDT_VOT_INTERNAL */
    ULONG   MonitorOrientationAwareness; /* +0x08: 1 = D3DKMDT_MOA_NONE */
    BOOLEAN SupportsSdtvModes;           /* +0x0C: FALSE */
    UCHAR   Pad0[3];                     /* +0x0D */
    ULONG   HpdAwareness;                /* +0x10: 1 = HpdAwarenessAlwaysConnected */
    ULONG   AcpiUid;                     /* +0x14 */
    ULONG   ChildUid;                    /* +0x18 */
} DXGK_CHILD_DESCRIPTOR, *PDXGK_CHILD_DESCRIPTOR;

_Static_assert(sizeof(DXGK_CHILD_DESCRIPTOR) == 0x1C, "DXGK_CHILD_DESCRIPTOR must be 28 bytes");

typedef struct _DXGK_CHILD_STATUS {
    ULONG Type;                 /* 1 = StatusConnection */
    ULONG ChildUid;
    union {
        struct { BOOLEAN Connected; } HotPlug;
        struct { UCHAR CurrentRotation; } Rotation;
        ULONG Raw;
    };
} DXGK_CHILD_STATUS, *PDXGK_CHILD_STATUS;

typedef struct _DXGK_DEVICE_DESCRIPTOR {
    ULONG DescriptorOffset;
    ULONG DescriptorLength;
    PVOID DescriptorBuffer;
} DXGK_DEVICE_DESCRIPTOR, *PDXGK_DEVICE_DESCRIPTOR;

/* VidPN VTable Interfaces (all offsets binary-verified against BasicDisplay.sys!) */
typedef struct _DXGK_VIDPNTOPOLOGY_INTERFACE {
    NTSTATUS (*pfnGetNumPaths)(HANDLE hTopology, SIZE_T *pNumPaths);                                  /* +0x00 */
    NTSTATUS (*pfnGetNumPathsFromSource)(HANDLE hTopology, ULONG SourceId, SIZE_T *pNumPaths);        /* +0x08 */
    NTSTATUS (*pfnEnumPathTargetsFromSource)(HANDLE hTopology, ULONG SourceId, SIZE_T Idx, ULONG *pT);/* +0x10 */
    NTSTATUS (*pfnGetPathSourceFromTarget)(HANDLE hTopology, ULONG TargetId, ULONG *pSourceId);       /* +0x18 */
    NTSTATUS (*pfnAcquirePathInfo)(HANDLE hTopology, ULONG SrcId, ULONG TgtId, const void **ppPath);  /* +0x20 */
    NTSTATUS (*pfnAcquireFirstPathInfo)(HANDLE hTopology, const void **ppFirstPath);                  /* +0x28 */
    NTSTATUS (*pfnAcquireNextPathInfo)(HANDLE hTopology, const void *pPath, const void **ppNextPath); /* +0x30 */
    NTSTATUS (*pfnUpdatePathSupportInfo)(HANDLE hTopology, const void *pPath);                        /* +0x38 */
    NTSTATUS (*pfnReleasePathInfo)(HANDLE hTopology, const void *pPath);                              /* +0x40 */
    NTSTATUS (*pfnCreateNewPathInfo)(HANDLE hTopology, PVOID *ppNewPath);                             /* +0x48 */
    NTSTATUS (*pfnAddPath)(HANDLE hTopology, PVOID pNewPath);                                         /* +0x50 */
    NTSTATUS (*pfnRemovePath)(HANDLE hTopology, ULONG SrcId, ULONG TgtId);                            /* +0x58 */
} DXGK_VIDPNTOPOLOGY_INTERFACE;

typedef struct _DXGK_VIDPNSOURCEMODESET_INTERFACE {
    NTSTATUS (*pfnGetNumModes)(HANDLE hModeSet, SIZE_T *pNumModes);                                   /* +0x00 */
    NTSTATUS (*pfnAcquireFirstModeInfo)(HANDLE hModeSet, const void **ppMode);                        /* +0x08 */
    NTSTATUS (*pfnAcquireNextModeInfo)(HANDLE hModeSet, const void *pCur, const void **ppNext);       /* +0x10 */
    NTSTATUS (*pfnAcquirePinnedModeInfo)(HANDLE hModeSet, const void **ppPinnedMode);                 /* +0x18 */
    NTSTATUS (*pfnReleaseModeInfo)(HANDLE hModeSet, const void *pMode);                               /* +0x20 */
    NTSTATUS (*pfnCreateNewModeInfo)(HANDLE hModeSet, PVOID *ppNewMode);                              /* +0x28 */
    NTSTATUS (*pfnAddMode)(HANDLE hModeSet, PVOID pNewMode);                                          /* +0x30 */
    NTSTATUS (*pfnPinMode)(HANDLE hModeSet, ULONG ModeId);                                            /* +0x38 */
} DXGK_VIDPNSOURCEMODESET_INTERFACE;

typedef struct _DXGK_VIDPNTARGETMODESET_INTERFACE {
    NTSTATUS (*pfnGetNumModes)(HANDLE hModeSet, SIZE_T *pNumModes);                                   /* +0x00 */
    NTSTATUS (*pfnAcquireFirstModeInfo)(HANDLE hModeSet, const void **ppMode);                        /* +0x08 */
    NTSTATUS (*pfnAcquireNextModeInfo)(HANDLE hModeSet, const void *pCur, const void **ppNext);       /* +0x10 */
    NTSTATUS (*pfnAcquirePinnedModeInfo)(HANDLE hModeSet, const void **ppPinnedMode);                 /* +0x18 */
    NTSTATUS (*pfnReleaseModeInfo)(HANDLE hModeSet, const void *pMode);                               /* +0x20 */
    NTSTATUS (*pfnCreateNewModeInfo)(HANDLE hModeSet, PVOID *ppNewMode);                              /* +0x28 */
    NTSTATUS (*pfnAddMode)(HANDLE hModeSet, PVOID pNewMode);                                          /* +0x30 */
    NTSTATUS (*pfnPinMode)(HANDLE hModeSet, ULONG ModeId);                                            /* +0x38 */
} DXGK_VIDPNTARGETMODESET_INTERFACE;

typedef struct _DXGK_MONITORSOURCEMODESET_INTERFACE {
    NTSTATUS (*pfnGetNumModes)(HANDLE hModeSet, SIZE_T *pNumModes);                                   /* +0x00 */
    NTSTATUS (*pfnAcquirePreferredModeInfo)(HANDLE hModeSet, const void **ppMode);                    /* +0x08 */
    NTSTATUS (*pfnAcquireFirstModeInfo)(HANDLE hModeSet, const void **ppMode);                        /* +0x10 */
    NTSTATUS (*pfnAcquireNextModeInfo)(HANDLE hModeSet, const void *pCur, const void **ppNext);       /* +0x18 */
    NTSTATUS (*pfnCreateNewModeInfo)(HANDLE hModeSet, PVOID *ppNewMode);                              /* +0x20 */
    NTSTATUS (*pfnAddMode)(HANDLE hModeSet, PVOID pNewMode);                                          /* +0x28 */
    NTSTATUS (*pfnReleaseModeInfo)(HANDLE hModeSet, const void *pMode);                               /* +0x30 */
} DXGK_MONITORSOURCEMODESET_INTERFACE;

typedef struct _DXGK_VIDPN_INTERFACE {
    ULONG Version;                                                                                    /* +0x00 */
    ULONG Pad0;                                                                                       /* +0x04 */
    NTSTATUS (*pfnGetTopology)(HANDLE hVidPn, HANDLE *phTopo, const DXGK_VIDPNTOPOLOGY_INTERFACE **ppIface); /* +0x08 */
    NTSTATUS (*pfnAcquireSourceModeSet)(HANDLE hVidPn, ULONG SrcId, HANDLE *phSet, const DXGK_VIDPNSOURCEMODESET_INTERFACE **ppIface); /* +0x10 */
    NTSTATUS (*pfnReleaseSourceModeSet)(HANDLE hVidPn, HANDLE hSet);                                  /* +0x18 */
    NTSTATUS (*pfnCreateNewSourceModeSet)(HANDLE hVidPn, ULONG SrcId, HANDLE *phSet, const DXGK_VIDPNSOURCEMODESET_INTERFACE **ppIface); /* +0x20 */
    NTSTATUS (*pfnAssignSourceModeSet)(HANDLE hVidPn, ULONG SrcId, HANDLE hSet);                      /* +0x28 */
    NTSTATUS (*pfnAssignMultisamplingMethodSet)(HANDLE hVidPn, ULONG SrcId, SIZE_T n, const VOID *p); /* +0x30 */
    NTSTATUS (*pfnAcquireTargetModeSet)(HANDLE hVidPn, ULONG TgtId, HANDLE *phSet, const DXGK_VIDPNTARGETMODESET_INTERFACE **ppIface); /* +0x38 */
    NTSTATUS (*pfnReleaseTargetModeSet)(HANDLE hVidPn, HANDLE hSet);                                  /* +0x40 */
    NTSTATUS (*pfnCreateNewTargetModeSet)(HANDLE hVidPn, ULONG TgtId, HANDLE *phSet, const DXGK_VIDPNTARGETMODESET_INTERFACE **ppIface); /* +0x48 */
    NTSTATUS (*pfnAssignTargetModeSet)(HANDLE hVidPn, ULONG TgtId, HANDLE hSet);                      /* +0x50 */
} DXGK_VIDPN_INTERFACE;

/* =========================================================================
 * Shared KMD <-> UMD Escape Protocol (Used by Turnip Vulkan & DirectX 12 UMD)
 * ========================================================================= */
#define HAOTIAN_GPU_ESC_MAGIC       0x48475055u /* 'HGPU' */
#define HAOTIAN_ESC_GET_INFO        0x0001u
#define HAOTIAN_ESC_BO_ALLOC        0x0002u
#define HAOTIAN_ESC_BO_FREE         0x0003u
#define HAOTIAN_ESC_SUBMIT_IB       0x0004u
#define HAOTIAN_ESC_WAIT_FENCE      0x0005u
#define HAOTIAN_ESC_PRESENT_FB      0x0006u
#define HAOTIAN_ESC_REG_READ        0x0007u
#define HAOTIAN_ESC_UMD_DIAG        0x0008u
#define HAOTIAN_ESC_UMD11_DIAG      0x0009u
#define HAOTIAN_ESC_PRESENT_USERPTR 0x000Au
#define HAOTIAN_ESC_BOOST_HINT      0x000Bu

#define HAOTIAN_GPU_MAX_BOS         512u
#define HAOTIAN_GPU_MAX_IBS         16u

typedef struct _HAOTIAN_GPU_ESC_HDR {
    uint32_t Magic;
    uint32_t Op;
    uint32_t Status;
    uint32_t Reserved;
} HAOTIAN_GPU_ESC_HDR;

typedef struct _HAOTIAN_GPU_ESC_INFO {
    HAOTIAN_GPU_ESC_HDR Hdr;
    uint32_t ChipId;            /* 0x44050001 (Adreno 830v2) */
    uint32_t GmuChipId;         /* 0x08000100 */
    uint32_t GmemSize;          /* 12 MiB */
    uint32_t MaxSlices;         /* 3 */
    uint32_t SpeedBin;
    uint32_t MaxFreqMhz;
    uint32_t GpuReady;
    uint32_t GmuReady;
    uint32_t SqeReady;
    uint32_t SelfTestOk;
    uint32_t FbWidth;           /* 1440 */
    uint32_t FbHeight;          /* 3200 */
    uint32_t FbStride;          /* 1440 * 4 */
    uint32_t LastCompletedFence;
    uint64_t GmemBase;          /* 0x01000000 */
    uint64_t VaStart;           /* 0x000100000000 */
    uint64_t VaSize;            /* 0x000800000000 */
} HAOTIAN_GPU_ESC_INFO;

typedef struct _HAOTIAN_GPU_ESC_BO_ALLOC {
    HAOTIAN_GPU_ESC_HDR Hdr;
    uint64_t Size;
    uint32_t Flags;             /* bit 0: cached, bit 1: map_user */
    uint32_t Handle;            /* out */
    uint64_t GpuVa;             /* out */
    uint64_t CpuVa;             /* out (user-mode VA in caller process) */
    uint64_t PhysAddr;          /* out (diagnostic) */
} HAOTIAN_GPU_ESC_BO_ALLOC;

typedef struct _HAOTIAN_GPU_ESC_BO_FREE {
    HAOTIAN_GPU_ESC_HDR Hdr;
    uint32_t Handle;
    uint32_t Reserved;
} HAOTIAN_GPU_ESC_BO_FREE;

typedef struct _HAOTIAN_GPU_IB_DESC {
    uint64_t GpuVa;
    uint32_t Dwords;
    uint32_t Flags;
} HAOTIAN_GPU_IB_DESC;

typedef struct _HAOTIAN_GPU_ESC_SUBMIT {
    HAOTIAN_GPU_ESC_HDR Hdr;
    uint32_t NumIbs;
    uint32_t FenceOut;
    HAOTIAN_GPU_IB_DESC Ibs[HAOTIAN_GPU_MAX_IBS];
} HAOTIAN_GPU_ESC_SUBMIT;

typedef struct _HAOTIAN_GPU_ESC_WAIT {
    HAOTIAN_GPU_ESC_HDR Hdr;
    uint32_t Fence;
    uint32_t TimeoutMs;
    uint32_t CompletedFence;
    uint32_t Reserved;
} HAOTIAN_GPU_ESC_WAIT;

typedef struct _HAOTIAN_GPU_ESC_PRESENT {
    HAOTIAN_GPU_ESC_HDR Hdr;
    uint32_t SrcBoHandle;
    uint32_t SrcOffset;
    uint32_t SrcWidth;
    uint32_t SrcHeight;
    uint32_t SrcStride;
    uint32_t DstX;
    uint32_t DstY;
    uint32_t Format;            /* 0 = B8G8R8A8, 1 = R8G8B8A8 */
} HAOTIAN_GPU_ESC_PRESENT;

typedef struct _HAOTIAN_GPU_ESC_PRESENT_USERPTR {
    HAOTIAN_GPU_ESC_HDR Hdr;
    uint64_t UserPtr;           /* Caller user-mode surface VA */
    uint32_t SrcWidth;
    uint32_t SrcHeight;
    uint32_t SrcStride;
    uint32_t Format;            /* 0 = B8G8R8A8/X8, 1 = R8G8B8A8 */
    uint32_t NumDirtyRects;     /* 0 = full surface blit */
    uint32_t Flags;             /* bit0 = IsPrimary */
    int32_t  DirtyRects[16][4]; /* up to 16 rects: left, top, right, bottom */
} HAOTIAN_GPU_ESC_PRESENT_USERPTR;

/* =========================================================================
 * SM8750 / Adreno 830v2 Hardware Constants (Verified from Mesa 27.0 XML & DT)
 * ========================================================================= */
#define A830_CHIP_ID                    0x44050001u
#define A830_GMU_CHIP_ID                0x08000100u
#define A830_GMEM_SIZE                  (12u * 1024u * 1024u)
#define A830_MAX_SLICES                 3u

/* Physical MMIO bases (mapped from ACPI\HTN0830 _CRS or known SM8750 map) */
#define A830_GPU_BASE_PHYS              0x03D00000ULL
#define A830_GPU_MAP_SIZE               0x000A0000u /* covers GPU, GXCLKCTL, GMU, GPUCC, CX_MISC */
#define A830_GXCLKCTL_OFF               0x00064000u /* 0x03D64000 */
#define A830_GMU_BASE_OFF               0x0006C000u /* 0x03D6C000 */
#define A830_GPUCC_OFF                  0x00090000u /* 0x03D90000 */
#define A830_CX_MISC_OFF                0x0009E000u /* 0x03D9E000 */
#define A830_SMMU_BASE_PHYS             0x03DA0000ULL
#define A830_SMMU_SIZE                  0x00040000u
#define A830_GCC_VOTE0_BASE_PHYS        0x00152000ULL
#define A830_GCC_VOTE0_SIZE             0x00001000u
#define A830_GCC_GPU_BASE_PHYS          0x00171000ULL
#define A830_GCC_GPU_SIZE               0x00001000u
#define A830_QFPROM_BASE_PHYS           0x221C8000ULL
#define A830_QFPROM_SIZE                0x00001000u
#define A830_APPS_RSC_PHYS              0x16520000ULL
#define A830_APPS_RSC_SIZE              0x00010000u
#define HAOTIAN_GOP_FB_PHYS             0xFC800000ULL
#define HAOTIAN_GOP_WIDTH               1440u
#define HAOTIAN_GOP_HEIGHT              3200u
#define HAOTIAN_GOP_STRIDE              (1440u * 4u)
#define HAOTIAN_GOP_FB_SIZE             (HAOTIAN_GOP_STRIDE * HAOTIAN_GOP_HEIGHT)
#define HAOTIAN_GOP_VRAM_SIZE           0x02400000u /* 36 MiB inside 43 MiB splash_region (0xFC800000..0xFF2FFFFF) */

/* RPMh ARC / BCM addresses from haotian live_cmd_db.txt */
#define RPMH_ARC_CX_LVL                 0x30000u
#define RPMH_ARC_MX_LVL                 0x30010u
#define RPMH_ARC_GFX_LVL                0x30050u
#define RPMH_ARC_GMXC_LVL               0x300D0u
#define RPMH_BCM_MC0                    0x50000u
#define RPMH_BCM_SH0                    0x50004u
#define RPMH_BCM_ACV                    0x50068u

/* GCC GPU vote bits (0x00152000) & CBCR offsets inside 0x00171000 (verified from gcc-sun.ko) */
#define GCC_GPU_GPLL0_CLK_SRC_BIT       (1u << 15)
#define GCC_GPU_GPLL0_DIV_CLK_SRC_BIT   (1u << 16)
#define GCC_QMIP_GPU_AHB_CBCR           0x008u
#define GCC_GPU_GEMNOC_GFX_CBCR         0x010u
#define GCC_DDRSS_GPU_AXI_CBCR          0x150u

/* GPUCC (0x03D90000) & GX_CLKCTL (0x03D64000) offsets (verified from gpucc-sun.ko) */
#define GX_CLKCTL_GX_GDSCR              0x0000u
#define GPU_CC_HLOS1_VOTE_SMMU_CBCR     0x7000u
#define GPU_CC_PROBE_CBCR_9004          0x9004u
#define GPU_CC_PROBE_CBCR_9008          0x9008u
#define GPU_CC_GX_GMU_CBCR              0x9060u
#define GPU_CC_PROBE_CBCR_9064          0x9064u
#define GPU_CC_GX_ACCU_SHIFT_CBCR       0x9070u
#define GPU_CC_CX_GDSCR                 0x9080u
#define GPU_CC_CX_CLAMP_IO_CTRL         0x9094u
#define GPU_CC_AHB_CBCR                 0x90BCu
#define GPU_CC_PROBE_CBCR_90CC          0x90CCu
#define GPU_CC_CX_GMU_CBCR              0x90D4u
#define GPU_CC_CXO_CBCR                 0x90E4u
#define GPU_CC_HUB_CX_INT_CBCR          0x90E8u
#define GPU_CC_MEMNOC_GFX_CBCR          0x90F4u
#define GPU_CC_CX_ACCU_SHIFT_CBCR       0x910Cu
#define GPU_CC_DPM_CBCR                 0x9110u
#define GPU_CC_PROBE_CBCR_93A4          0x93A4u
#define GPU_CC_PROBE_CBCR_93A8          0x93A8u
#define GPU_CC_HUB_AON_CBCR             0x93E8u

/* CP_PROTECT bitfield encoding (verified from a6xx_enums.xml a6x_cp_protect) */
#define A6XX_PROTECT_RDONLY(off, cnt)   ((((uint32_t)(cnt) & 0x1FFFu) << 18) | ((uint32_t)(off) & 0x3FFFFu))
#define A6XX_PROTECT_NORDWR(off, cnt)   ((1u << 31) | A6XX_PROTECT_RDONLY((off), (cnt)))

/* Adreno A8XX Register DWORD indices (byte offset = reg << 2) */
#define REG_A8XX_RBBM_GBIF_CLIENT_QOS_CNTL      0x00008u
#define REG_A8XX_RBBM_GBIF_HALT                 0x0000Au
#define REG_A8XX_RBBM_GBIF_HALT_ACK             0x0000Bu
#define REG_A8XX_RBBM_WAIT_IDLE_CLOCKS_CNTL     0x00010u
#define REG_A8XX_RBBM_WAIT_IDLE_CLOCKS_CNTL2    0x00011u
#define REG_A8XX_RBBM_STATUS                    0x00012u
#define REG_A8XX_RBBM_INT_CLEAR_CMD             0x00061u
#define REG_A8XX_RBBM_INT_0_MASK                0x00062u
#define REG_A8XX_RBBM_INT_0_STATUS              0x0006Au
#define REG_A8XX_RBBM_SW_RESET_CMD              0x00073u
#define REG_A8XX_RBBM_CGC_P2S_CNTL              0x0009Du
#define REG_A8XX_RBBM_NC_MODE_CNTL              0x00440u
#define REG_A8XX_RBBM_SLICE_NC_MODE_CNTL        0x005ECu
#define REG_A8XX_CP_RB_BASE                     0x00800u
#define REG_A8XX_CP_RB_CNTL                     0x00802u
#define REG_A8XX_CP_RB_RPTR_ADDR                0x00804u
#define REG_A8XX_CP_RB_RPTR                     0x00806u
#define REG_A8XX_CP_RB_WPTR                     0x00807u
#define REG_A8XX_CP_SMMU_STREAM_ID_LPAC         0x00814u
#define REG_A8XX_CP_SQE_CNTL                    0x00815u
#define REG_A8XX_CP_SQE_INSTR_BASE              0x00816u
#define REG_A8XX_CP_AQE_INSTR_BASE_0            0x00818u
#define REG_A8XX_CP_PROTECT_CNTL_PIPE           0x0084Eu
#define REG_A8XX_CP_PROTECT_GLOBAL(i)           (0x00850u + (i))
#define REG_A8XX_CP_INTERRUPT_STATUS_MASK_GLOBAL 0x008B6u
#define REG_A8XX_VSC_KMD_DBG_ECO_CNTL           0x00DF0u
#define REG_A6XX_UCHE_MODE_CNTL                 0x00E01u
#define REG_A8XX_UCHE_VARB_IDLE_TIMEOUT         0x00E10u
#define REG_A8XX_UCHE_GBIF_GX_CONFIG            0x00E12u
#define REG_A8XX_UCHE_HW_DBG_CNTL               0x00E16u
#define REG_A8XX_UCHE_CCHE_MODE_CNTL            0x00F01u
#define REG_A8XX_UCHE_CCHE_CACHE_WAYS           0x00F02u
#define REG_A8XX_GRAS_DBG_ECO_CNTL              0x08702u
#define REG_A7XX_RB_CCU_DBG_ECO_CNTL            0x08E06u
#define REG_A7XX_RB_CCU_CNTL                    0x08E07u
#define REG_A8XX_RB_GC_GMEM_PROTECT             0x08E09u
#define REG_A8XX_RB_RESOLVE_PREFETCH_CNTL       0x08F01u
#define REG_A8XX_RB_CMP_DBG_ECO_CNTL            0x08F02u
#define REG_A8XX_VPC_FLATSHADE_MODE_CNTL        0x09741u
#define REG_A6XX_PC_AUTO_VERTEX_STRIDE          0x09E0Au
#define REG_A8XX_PC_VIS_STREAM_CNTL             0x09E0Du
#define REG_A8XX_PC_CHICKEN_BITS_3              0x09E22u
#define REG_A8XX_PC_CHICKEN_BITS_4              0x09E23u
#define REG_A8XX_PC_CHICKEN_BITS_1              0x09E50u
#define REG_A8XX_PC_CONTEXT_SWITCH_STABILIZE_1  0x09E64u
#define REG_A8XX_PC_CHICKEN_BITS_2              0x09F20u
#define REG_A7XX_VFD_DBG_ECO_CNTL               0x0A600u
#define REG_A8XX_VFD_CB_BV_THRESHOLD            0x0A639u
#define REG_A8XX_VFD_CB_BR_THRESHOLD            0x0A63Au
#define REG_A8XX_VFD_CB_BUSY_REQ_CNT            0x0A63Bu
#define REG_A8XX_VFD_CB_LP_REQ_CNT              0x0A63Cu
#define REG_A7XX_SP_CHICKEN_BITS_1              0x0AE08u
#define REG_A7XX_SP_CHICKEN_BITS_2              0x0AE09u
#define REG_A7XX_SP_CHICKEN_BITS_3              0x0AE0Au
#define REG_A6XX_SP_PERFCTR_SHADER_MASK         0x0AE0Fu
#define REG_A7XX_SP_HLSQ_TIMEOUT_THRESHOLD_DP   0x0AE6Bu
#define REG_A6XX_TPL1_DBG_ECO_CNTL              0x0B600u
#define REG_A6XX_TPL1_DBG_ECO_CNTL1             0x0B602u

/* GMU Register DWORD indices (relative to GPU base 0x03D00000!) */
#define REG_A6XX_GMU_CM3_ITCM_START             0x1B400u
#define REG_A6XX_GMU_CM3_DTCM_START             0x1C400u
#define REG_A6XX_GMU_ICACHE_CONFIG              0x1F400u
#define REG_A6XX_GMU_DCACHE_CONFIG              0x1F401u
#define REG_A6XX_GMU_SYS_BUS_CONFIG             0x1F40Fu
#define REG_A6XX_GMU_CM3_SYSRESET               0x1F800u
#define REG_A6XX_GMU_CM3_BOOT_CONFIG            0x1F801u
#define REG_A6XX_GMU_CM3_FW_INIT_RESULT         0x1F81Cu
#define REG_A6XX_GMU_HFI_QTBL_INFO              0x1F984u
#define REG_A6XX_GMU_HFI_QTBL_ADDR              0x1F985u
#define REG_A6XX_GMU_HFI_CTRL_INIT              0x1F986u
#define REG_A6XX_GMU_GMU2HOST_INTR_CLR          0x1F991u
#define REG_A6XX_GMU_GMU2HOST_INTR_INFO         0x1F992u
#define REG_A6XX_GMU_GMU2HOST_INTR_MASK         0x1F993u
#define REG_A6XX_GMU_HOST2GMU_INTR_SET          0x1F994u
#define REG_A8XX_GMU_GENERAL_1                  0x1F9C1u
#define REG_A8XX_GMU_GENERAL_6                  0x1F9C6u
#define REG_A8XX_GMU_GENERAL_7                  0x1F9C7u
#define REG_A6XX_GPU_GMU_AO_GMU_CGC_MODE_CNTL   0x23B09u
#define REG_A6XX_GPU_GMU_AO_GPU_CX_BUSY_STATUS  0x23B0Cu
#define REG_A6XX_GPU_GMU_AO_AHB_FENCE_CTRL      0x23B10u

/* PM4 Type-7 Packet Helper (odd parity on opcode & count per Adreno A6xx/A7xx/A8xx) */
#define CP_NOP                      0x10u
#define CP_INDIRECT_BUFFER_PFE      0x3Fu
#define CP_EVENT_WRITE              0x46u
#define CP_MEM_WRITE                0x3Du
#define CP_WAIT_MEM_WRITES          0x12u
#define CP_WAIT_FOR_IDLE            0x26u
#define A830_RING_DWORDS            8192u /* 32 KiB ringbuffer */

/* =========================================================================
 * Driver Adapter Context
 * ========================================================================= */
typedef struct _HAOTIAN_GPU_DMA {
    PVOID            Va;
    PHYSICAL_ADDRESS Pa;
    ULONG            Size;
    PMDL             Mdl;
} HAOTIAN_GPU_DMA;

typedef struct _HAOTIAN_GPU_BO {
    BOOLEAN          InUse;
    uint32_t         Handle;
    uint64_t         GpuVa;
    PVOID            UserVa;
    PVOID            OwnerProcess;
    HAOTIAN_GPU_DMA  Dma;
} HAOTIAN_GPU_BO;

#define HAOTIAN_MDL_CACHE_SLOTS 8u
typedef struct _HAOTIAN_MDL_CACHE_SLOT {
    PVOID    OwnerProcess;
    uint64_t UserPtr;
    ULONG    TotalBytes;
    ULONG    CacheType;
    PMDL     Mdl;
    PVOID    KernelVa;
    ULONG    LastUseTick;
} HAOTIAN_MDL_CACHE_SLOT;

/* SM8750-AB (Pakala) CPUCP v2 + ARM SCMI Protocol 0x13 (Performance Domain Management) */
#define HAOTIAN_SCMI_SHMEM_PA       0x17B4E000ULL
#define HAOTIAN_SCMI_SHMEM_SIZE     0x1000u
#define HAOTIAN_CPUCP_TX_PA         0x17830000ULL
#define HAOTIAN_CPUCP_TX_SIZE       0x1000u
#define HAOTIAN_CPUCP_TX_DB0_OFF    0x0104u

typedef struct _HAOTIAN_GPU_ADAPTER {
    PVOID              PhysicalDeviceObject;
    DXGKRNL_INTERFACE  DxgkInterface;
    DXGK_DEVICE_INFO   DeviceInfo;
    LUID               AdapterLuid;

    /* Mapped hardware regions */
    volatile uint8_t  *GpuVa;      /* 0x03D00000 len 0xA0000 */
    volatile uint8_t  *SmmuVa;     /* 0x03DA0000 len 0x40000 */
    volatile uint8_t  *GccVote0Va; /* 0x00152000 len 0x1000 (GCC_VOTE_0 GPLL0 GPU vote) */
    volatile uint8_t  *GccGpuVa;   /* 0x00171000 len 0x1000 */
    volatile uint8_t  *QfpromVa;   /* 0x221C8000 len 0x1000 */
    volatile uint8_t  *RscVa;      /* 0x16520000 len 0x10000 */
    volatile uint8_t  *ScmiShmemVa;/* 0x17B4E000 len 0x1000 (SM8750 SCMI shmem@0) */
    volatile uint8_t  *CpucpTxVa;  /* 0x17830000 len 0x1000 (SM8750 qcom,cpucp-v2 TX) */
    volatile uint8_t  *FbVa;       /* 0xFC800000 UEFI GOP scanout (mapped in DdiStartDevice) */
    uint8_t           *FbShadow;   /* WB-cached shadow of FbVa for fast 64B diff-skip & rotation */
    BOOLEAN            FbShadowValid;
    PHYSICAL_ADDRESS   FbPhys;
    ULONG              FbWidth;
    ULONG              FbHeight;
    ULONG              FbStride;
    ULONG              FbSize;
    ULONG              FbFormat;   /* D3DDDIFMT_X8R8G8B8 = 22, A8R8G8B8 = 21 */
    ULONG              FbMapSize;
    ULONG              PostDisplayAcpiId;
    uint64_t           CurrentScanoutPa;
    volatile ULONG     PendingFlipOffset;
    volatile BOOLEAN   VsyncEnabled;
    HANDLE             VsyncThreadHandle;
    PVOID              VsyncThreadObj;
    KEVENT             FlipEvent;
    uint32_t           VsyncNotifyBuf[20];
    ULONG              VsyncCount;
    ULONG              SetSrcAddrCount;
    ULONG              CommitVidPnCalled;

    /* Display Mode, Dynamic VRR (48-120 Hz) & Hardware/Tiled Rotation State */
    ULONG              ActiveSrcW;
    ULONG              ActiveSrcH;
    ULONG              ActiveRefreshHz;
    ULONG              ActiveRotation; /* D3DKMDT_VPPR_IDENTITY=1, 90=2, 180=3, 270=4 */
    ULONG              ActiveScaling;  /* D3DKMDT_VPPS_IDENTITY=1, CENTERED=2, STRETCHED=3 */
    volatile int64_t   LastPresentQpc;
    ULONG              EscPresFullCnt;
    ULONG              EscPresDirtyCnt;
    ULONG              EscPresWrittenKB;
    KEVENT             MdlCacheMutex;
    HAOTIAN_MDL_CACHE_SLOT MdlCache[HAOTIAN_MDL_CACHE_SLOTS];
    ULONG              MdlCacheTick;
    ULONG              EscMdlHits;
    ULONG              EscMdlMisses;
    ULONG              DispRotProbedMask;
    ULONG              DispCofuncRotMask;
    ULONG              DispCofuncPivotMask;
    KEVENT             ScmiMutex;
    BOOLEAN            CpuFreqBoosted;
    ULONG              CpuFreqLevel;      /* 0=Idle, 1=Cruise, 2=Burst */
    BOOLEAN            HighResTimerActive;
    ULONG              MonitorPowerState; /* PowerDeviceD0=1, D2=3, D3=4 for ChildUid 0 */
    ULONG              CpuBoostHintCnt;
    ULONG              CpuScmiToken;
    ULONG              CpuScmiVer;
    ULONG              CpuScmiStatus;
    ULONG              CpuDom0BootLvl;
    ULONG              CpuDom1BootLvl;
    ULONG              CpuDom0CurLvl;
    ULONG              CpuDom1CurLvl;
    ULONG              CpuDom0BoostLvl;
    ULONG              CpuDom1BoostLvl;
    ULONG              CpuDom0CruiseLvl;
    ULONG              CpuDom1CruiseLvl;
    ULONG              CpuDom0IdleLvl;
    ULONG              CpuDom1IdleLvl;
    ULONG              CpuScmiNumDom;
    ULONG              CpuDomMaxLvl[8];
    ULONG              CpuDomIdleLvl[8];
    ULONG              CpuDom2BootLvl;
    ULONG              CpuDom2CurLvl;
    ULONG              CpuBoostUpCnt;
    ULONG              CpuBoostDownCnt;
    ULONG              CpuPrimePreUs;
    ULONG              CpuPrimePostUs;
    ULONG              CpuPerfPreUs;
    ULONG              CpuPerfPostUs;

    /* Command Ringbuffer, Microcode & Shared Fence Page */
    HAOTIAN_GPU_DMA    RingDma;
    HAOTIAN_GPU_DMA    FenceDma;   /* [0]=RPTR shadow, [1]=last completed fence */
    HAOTIAN_GPU_DMA    SqeDma;
    HAOTIAN_GPU_DMA    AqeDma;
    HAOTIAN_GPU_DMA    GmuMemDma;
    HAOTIAN_GPU_DMA    GmuPtDma;   /* ARMv8 4KB LPAE page tables for GMU SID 5 */
    ULONG              RingWptr;
    ULONG              NextFence;
    ULONG              CompletedFence;
    ULONG              NodeCompletedFence[HAOTIAN_NUM_NODES];
    ULONG              GmuBootErr;
    ULONG              RpmhOkMask;
    KSPIN_LOCK         RpmhLock;
    KSPIN_LOCK         SubmitLock;
    KSPIN_LOCK         BoLock;

    /* Async HW bring-up worker thread (never stalls DdiStartDevice) */
    HANDLE             WorkerThreadHandle;
    PVOID              WorkerThreadObj;
    KEVENT             StopEvent;
    BOOLEAN            Stopping;

    /* Async WDDM VidSch fence/preempt completion worker (aligned to qcdxkm8480.sys) */
    HANDLE             FenceThreadHandle;
    PVOID              FenceThreadObj;
    KEVENT             FenceEvent;
    KEVENT             FenceDrainedEvent;
    KSPIN_LOCK         FenceLock;
    HAOTIAN_FENCE_WORK FenceQueue[HAOTIAN_FENCE_QUEUE_LEN];
    ULONG              FenceHead;
    ULONG              FenceTail;
    uint32_t           FenceNotifyBuf[20]; /* 0x50-byte DXGKARGCB_NOTIFY_INTERRUPT_DATA */

    /* BO & GPUVA Allocator */
    uint64_t           NextGpuVa;
    uint32_t           NextBoHandle;
    HAOTIAN_GPU_BO     Bos[HAOTIAN_GPU_MAX_BOS];

    /* Display state */
    BOOLEAN            SourceVisible;
    BOOLEAN            DisplayBlanked;
    ULONG              DispBlankCount;
    ULONG              PowerState;
    volatile LONG      EscPresentActive;

    /* 4-core parallel kernel scanout blit workers (caller + 3 helpers for >=256-row blits) */
    HANDLE             BlitThreadHandles[3];
    PVOID              BlitThreadObjs[3];
    KEVENT             BlitStartEvents[3];
    KEVENT             BlitDoneEvent;
    volatile LONG      BlitWorkersReady;
    volatile LONG      BlitRemaining;
    volatile LONG      BlitCurY;
    LONG               BlitEndY;
    ULONG              BlitPinY0;
    ULONG              BlitPinY1;
    ULONG              BlitSrcW;
    ULONG              BlitSrcH;
    ULONG              BlitSrcS;
    ULONG              BlitFbS;
    ULONG              BlitX0;
    ULONG              BlitWidth;
    ULONG              BlitFormat;
    ULONG              BlitRot;
    BOOLEAN            BlitUseDiff;
    BOOLEAN            BlitScaled;
    const UCHAR       *BlitSrcBase;
    volatile ULONG     BlitWrittenBytes;
    ULONG              EscPresTotalUs;
    ULONG              EscPresMaxUs;
    struct {
        struct _HAOTIAN_GPU_ADAPTER *Ad;
        ULONG Idx;
    } BlitCtx[3];

    /* Telemetry / Diagnostics */
    ULONG              InitStage;
    ULONG              SpeedBin;
    ULONG              GccClkMask;
    ULONG              CxGdscVal;
    ULONG              GxGdscVal;
    ULONG              GpuccClkMask;
    ULONG              SmmuIdr0;
    ULONG              SmmuIdr1;
    ULONG              RbbmChipId;
    ULONG              RbbmStatus;
    ULONG              GmuFwInitResult;
    ULONG              GmuBootOk;
    ULONG              SmmuOk;
    ULONG              SqeBootOk;
    ULONG              SelfTestOk;
    ULONG              SubmitsCount;
    ULONG              EscapesCount;
    ULONG              PresentsCount;
    ULONG              IrqCount;
} HAOTIAN_GPU_ADAPTER, *PHAOTIAN_GPU_ADAPTER;

/* =========================================================================
 * Imported Kernel Functions (ntoskrnl.exe)
 * ========================================================================= */
extern VOID      RtlInitUnicodeString(PUNICODE_STRING Dest, const WCHAR *Src);
extern PVOID     MmMapIoSpace(PHYSICAL_ADDRESS PhysicalAddress, SIZE_T NumberOfBytes, ULONG CacheType);
extern VOID      MmUnmapIoSpace(PVOID BaseAddress, SIZE_T NumberOfBytes);
extern PVOID     MmAllocateContiguousMemorySpecifyCache(
                     SIZE_T NumberOfBytes, PHYSICAL_ADDRESS Lowest, PHYSICAL_ADDRESS Highest,
                     PHYSICAL_ADDRESS Boundary, ULONG CacheType);
extern VOID      MmFreeContiguousMemory(PVOID BaseAddress);
extern PHYSICAL_ADDRESS MmGetPhysicalAddress(PVOID BaseAddress);
extern PMDL      IoAllocateMdl(PVOID VirtualAddress, ULONG Length, BOOLEAN SecondaryBuffer,
                     BOOLEAN ChargeQuota, PVOID Irp);
extern VOID      IoFreeMdl(PMDL Mdl);
extern VOID      MmBuildMdlForNonPagedPool(PMDL MemoryDescriptorList);
extern VOID      MmProbeAndLockPages(PMDL MemoryDescriptorList, CCHAR AccessMode, ULONG Operation);
extern VOID      MmUnlockPages(PMDL MemoryDescriptorList);
extern PVOID     MmMapLockedPagesSpecifyCache(PMDL Mdl, CCHAR AccessMode, ULONG CacheType,
                     PVOID RequestedAddress, ULONG BugCheckOnFailure, ULONG Priority);
extern VOID      MmUnmapLockedPages(PVOID BaseAddress, PMDL MemoryDescriptorList);
extern PVOID     IoGetCurrentProcess(VOID);
extern PVOID     ExAllocatePool2(ULONGLONG Flags, SIZE_T NumberOfBytes, ULONG Tag);
extern VOID      ExFreePoolWithTag(PVOID P, ULONG Tag);
extern ULONG     ExSetTimerResolution(ULONG DesiredTime, BOOLEAN SetResolution);
extern VOID      KeInitializeSpinLock(PKSPIN_LOCK SpinLock);
extern LARGE_INTEGER KeQueryPerformanceCounter(PLARGE_INTEGER PerformanceFrequency);
extern KIRQL     KeAcquireSpinLockRaiseToDpc(PKSPIN_LOCK SpinLock);
extern VOID      KeReleaseSpinLock(PKSPIN_LOCK SpinLock, KIRQL NewIrql);
extern VOID      KeInitializeEvent(PKEVENT Event, ULONG Type, BOOLEAN State);
extern LONG      KeResetEvent(PKEVENT Event);
extern LONG      KeSetEvent(PKEVENT Event, LONG Increment, BOOLEAN Wait);
extern NTSTATUS  KeWaitForSingleObject(PVOID Object, ULONG WaitReason, CCHAR WaitMode,
                     BOOLEAN Alertable, PLARGE_INTEGER Timeout);
extern NTSTATUS  KeDelayExecutionThread(CCHAR WaitMode, BOOLEAN Alertable, PLARGE_INTEGER Interval);
extern PVOID     KeGetCurrentThread(VOID);
extern LONG      KeSetPriorityThread(PVOID Thread, LONG Priority);
extern KAFFINITY KeSetSystemAffinityThreadEx(KAFFINITY Affinity);
extern VOID      KeRevertToUserAffinityThreadEx(KAFFINITY Affinity);
extern VOID      KeStallExecutionProcessor(ULONG MicroSeconds);
extern NTSTATUS  PsCreateSystemThread(HANDLE *ThreadHandle, ULONG DesiredAccess,
                     POBJECT_ATTRIBUTES ObjectAttributes, HANDLE ProcessHandle,
                     PVOID ClientId, PVOID StartRoutine, PVOID StartContext);
extern NTSTATUS  PsTerminateSystemThread(NTSTATUS ExitStatus);
extern NTSTATUS  ObReferenceObjectByHandle(HANDLE Handle, ULONG DesiredAccess, PVOID ObjectType,
                     CCHAR AccessMode, PVOID *Object, PVOID HandleInfo);
extern NTSTATUS  IoGetDeviceObjectPointer(PUNICODE_STRING ObjectName, ULONG DesiredAccess,
                     PVOID *FileObject, PVOID *DeviceObject);
extern PVOID     IoBuildDeviceIoControlRequest(ULONG IoControlCode, PVOID DeviceObject,
                     PVOID InputBuffer, ULONG InputBufferLength,
                     PVOID OutputBuffer, ULONG OutputBufferLength,
                     BOOLEAN InternalDeviceIoControl, PKEVENT Event, PIO_STATUS_BLOCK IoStatusBlock);
extern NTSTATUS  IofCallDriver(PVOID DeviceObject, PVOID Irp);
extern VOID      ObfDereferenceObject(PVOID Object);
extern LONG_PTR  ObfReferenceObject(PVOID Object);
extern NTSTATUS  ZwCreateKey(HANDLE *KeyHandle, ULONG DesiredAccess, POBJECT_ATTRIBUTES ObjectAttributes,
                     ULONG TitleIndex, PUNICODE_STRING Class, ULONG CreateOptions, PULONG Disposition);
extern NTSTATUS  ZwSetValueKey(HANDLE KeyHandle, PUNICODE_STRING ValueName, ULONG TitleIndex,
                     ULONG Type, PVOID Data, ULONG DataSize);
extern NTSTATUS  ZwFlushKey(HANDLE KeyHandle);
extern NTSTATUS  ZwCreateFile(HANDLE *FileHandle, ULONG DesiredAccess, POBJECT_ATTRIBUTES ObjectAttributes,
                     PIO_STATUS_BLOCK IoStatusBlock, PLARGE_INTEGER AllocationSize, ULONG FileAttributes,
                     ULONG ShareAccess, ULONG CreateDisposition, ULONG CreateOptions,
                     PVOID EaBuffer, ULONG EaLength);
extern NTSTATUS  ZwQueryInformationFile(HANDLE FileHandle, PIO_STATUS_BLOCK IoStatusBlock,
                     PVOID FileInformation, ULONG Length, ULONG FileInformationClass);
extern NTSTATUS  ZwReadFile(HANDLE FileHandle, HANDLE Event, PVOID ApcRoutine, PVOID ApcContext,
                     PIO_STATUS_BLOCK IoStatusBlock, PVOID Buffer, ULONG Length,
                     PLARGE_INTEGER ByteOffset, PULONG Key);
extern NTSTATUS  ZwClose(HANDLE Handle);

/* =========================================================================
 * Internal Helpers & Adreno 830 Hardware Engine Prototypes (a830_hw.c)
 * ========================================================================= */
void     GpuMemZero(void *dst, SIZE_T len);
void     GpuMemCopy(void *dst, const void *src, SIZE_T len);
void     GpuSleepMs(ULONG ms);
void     GpuWriteDebugDword(const WCHAR *name, ULONG val);
void     GpuFlushTelemetry(PHAOTIAN_GPU_ADAPTER ad);
void     GpuSetHighResTimer(PHAOTIAN_GPU_ADAPTER ad, BOOLEAN enable);

BOOLEAN  A830HwInit(PHAOTIAN_GPU_ADAPTER ad);
void     A830HwShutdown(PHAOTIAN_GPU_ADAPTER ad);
void     A830CpuFreqInit(PHAOTIAN_GPU_ADAPTER ad);
void     A830CpuFreqSetLevel(PHAOTIAN_GPU_ADAPTER ad, ULONG level);
void     A830CpuFreqSetBoost(PHAOTIAN_GPU_ADAPTER ad, BOOLEAN boost);
void     A830CpuFreqVerify10s(PHAOTIAN_GPU_ADAPTER ad);
void     A830CpuFreqShutdown(PHAOTIAN_GPU_ADAPTER ad);
void     A830FlushMdlCache(PHAOTIAN_GPU_ADAPTER ad, PVOID targetProcess);
void     A830StartBlitWorkers(PHAOTIAN_GPU_ADAPTER ad);
void     A830StopBlitWorkers(PHAOTIAN_GPU_ADAPTER ad);
NTSTATUS A830HandleEscape(PHAOTIAN_GPU_ADAPTER ad, PVOID buf, ULONG len);
BOOLEAN  A830HandleInterrupt(PHAOTIAN_GPU_ADAPTER ad);
void     A830PresentBufferToFb(PHAOTIAN_GPU_ADAPTER ad, const UCHAR *src,
                               ULONG srcW, ULONG srcH, ULONG srcStride,
                               ULONG dstX, ULONG dstY, ULONG format);
void     A830SetDisplayBlanked(PHAOTIAN_GPU_ADAPTER ad, BOOLEAN blank);

/* Display Engine & Monitor Module (haotian_disp.c) */
void     HaotianBuildEdid256(uint8_t *edid, ULONG w, ULONG h);
void     HaotianDispInitMode(PHAOTIAN_GPU_ADAPTER ad);
void     HaotianDispVsyncLoop(PHAOTIAN_GPU_ADAPTER ad);
NTSTATUS HaotianDispIsSupportedVidPn(PVOID MiniportDeviceContext, PVOID pIsSupportedVidPn);
NTSTATUS HaotianDispRecommendFunctionalVidPn(PVOID MiniportDeviceContext, PVOID pRecommendFunctionalVidPn);
NTSTATUS HaotianDispEnumVidPnCofuncModality(PVOID MiniportDeviceContext, PVOID pEnumCofuncModality);
NTSTATUS HaotianDispCommitVidPn(PVOID MiniportDeviceContext, PVOID pCommitVidPn);
NTSTATUS HaotianDispSetTimingsFromVidPn(PVOID MiniportDeviceContext, PVOID pSetTimings);
NTSTATUS HaotianDispUpdateActiveVidPnPresentPath(PVOID MiniportDeviceContext, PVOID pUpdateActiveVidPnPresentPath);
NTSTATUS HaotianDispRecommendMonitorModes(PVOID MiniportDeviceContext, PVOID pRecommendMonitorModes);
NTSTATUS HaotianDispQueryVidPnHWCapability(PVOID MiniportDeviceContext, PVOID pVidPnHWCaps);

#endif /* HAOTIANGPU_H */
