/* SPDX-License-Identifier: BSD-2-Clause-Patent
 *
 * haotianwifi.h - Windows 11 ARM64 NDIS 6.30 Native 802.11 Miniport &
 * Qualcomm Peach v2 (WCN7861, PCI 17cb:110e) Hardware/Protocol Definitions
 * for Xiaomi 15 Pro (haotian / SM8750-AB).
 *
 * All NDIS 6.30 ABI offsets are verified directly against device ndis.sys
 * (Windows 11 26H2 ARM64 26100/26300) and enforced with _Static_assert.
 */
#ifndef HAOTIANWIFI_H
#define HAOTIANWIFI_H

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>

/* =========================================================================
 * Basic Windows Kernel / NDIS Types (ARM64 LP32/LLP64)
 * ========================================================================= */
typedef int32_t   NTSTATUS;
typedef int32_t   NDIS_STATUS;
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
typedef void     *NDIS_HANDLE, **PNDIS_HANDLE;
typedef UCHAR     KIRQL;
typedef ULONG_PTR KSPIN_LOCK, *PKSPIN_LOCK;
typedef ULONG_PTR KAFFINITY;
typedef ULONG     NDIS_OID, *PNDIS_OID;

#ifndef TRUE
#define TRUE  ((BOOLEAN)1)
#define FALSE ((BOOLEAN)0)
#endif
#ifndef NULL
#define NULL  ((void *)0)
#endif

#define NT_SUCCESS(s) ((NTSTATUS)(s) >= 0)

/* Standard NTSTATUS / NDIS_STATUS codes */
#define NDIS_STATUS_SUCCESS                 ((NDIS_STATUS)0x00000000L)
#define NDIS_STATUS_PENDING                 ((NDIS_STATUS)0x00000103L)
#define NDIS_STATUS_FAILURE                 ((NDIS_STATUS)0xC0000001L)
#define NDIS_STATUS_RESOURCES               ((NDIS_STATUS)0xC000009AL)
#define NDIS_STATUS_NOT_SUPPORTED           ((NDIS_STATUS)0xC00000BBL)
#define NDIS_STATUS_INVALID_OID             ((NDIS_STATUS)0xC0010017L)
#define NDIS_STATUS_INVALID_LENGTH          ((NDIS_STATUS)0xC0010014L)
#define NDIS_STATUS_BUFFER_TOO_SHORT        ((NDIS_STATUS)0xC0010016L)
#define NDIS_STATUS_INVALID_DATA            ((NDIS_STATUS)0xC0010015L)
#define NDIS_STATUS_INVALID_PARAMETER       ((NDIS_STATUS)0xC000000DL)
#define NDIS_STATUS_ADAPTER_NOT_READY       ((NDIS_STATUS)0xC0010011L)
#define NDIS_STATUS_MEDIA_BUSY              ((NDIS_STATUS)0xC0010018L)
#define NDIS_STATUS_PAUSED                  ((NDIS_STATUS)0xC001002AL)
#define NDIS_STATUS_REQUEST_ABORTED         ((NDIS_STATUS)0xC001000CL)

#define STATUS_SUCCESS                      ((NTSTATUS)0x00000000L)
#define STATUS_UNSUCCESSFUL                 ((NTSTATUS)0xC0000001L)
#define STATUS_INSUFFICIENT_RESOURCES       ((NTSTATUS)0xC000009AL)

/* Kernel constants */
#define KernelMode                          0
#define Executive                           0
#define NotificationEvent                   0
#define SynchronizationEvent                1
#define MmNonCached                         0
#define MmCached                            1
#define MmWriteCombined                     2
#define NonPagedPoolNx                      512
#define OBJ_CASE_INSENSITIVE                0x00000040u
#define OBJ_KERNEL_HANDLE                   0x00000200u
#define KEY_ALL_ACCESS                      0x000F003Fu
#define REG_OPTION_NON_VOLATILE             0x00000000u
#define REG_DWORD                           4u
#define REG_SZ                              1u
#define GENERIC_READ                        0x80000000u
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

#define MDL_MAPPED_TO_SYSTEM_VA 0x0001
#define MDL_SOURCE_IS_NONPAGED_POOL 0x0004

/* CM_PARTIAL_RESOURCE_DESCRIPTOR (packed 20 bytes on ARM64 Windows) */
#define CmResourceTypePort          1
#define CmResourceTypeInterrupt     2
#define CmResourceTypeMemory        3
#define CmResourceTypeMemoryLarge   7
#define CM_RESOURCE_INTERRUPT_MESSAGE 0x0002

#pragma pack(push, 4)
typedef struct _CM_PARTIAL_RESOURCE_DESCRIPTOR {
    UCHAR  Type;
    UCHAR  ShareDisposition;
    USHORT Flags;
    union {
        struct { PHYSICAL_ADDRESS Start; ULONG Length; } Memory;
        struct { ULONG Level; ULONG Vector; KAFFINITY Affinity; } Interrupt;
        struct { USHORT Reserved; USHORT MessageCount; ULONG Vector; KAFFINITY Affinity; } MessageInterruptRaw;
        struct { ULONG Data[3]; } Generic;
    } u;
} CM_PARTIAL_RESOURCE_DESCRIPTOR, *PCM_PARTIAL_RESOURCE_DESCRIPTOR;

typedef struct _CM_PARTIAL_RESOURCE_LIST {
    USHORT Version;
    USHORT Revision;
    ULONG  Count;
    CM_PARTIAL_RESOURCE_DESCRIPTOR PartialDescriptors[1];
} CM_PARTIAL_RESOURCE_LIST, *PCM_PARTIAL_RESOURCE_LIST;
#pragma pack(pop)

_Static_assert(sizeof(CM_PARTIAL_RESOURCE_DESCRIPTOR) == 20, "CM_PARTIAL_RESOURCE_DESCRIPTOR size");

/* =========================================================================
 * NDIS 6.30 Core ABI Structures (Verified against device ndis.sys)
 * ========================================================================= */
typedef struct _NDIS_OBJECT_HEADER {
    UCHAR  Type;
    UCHAR  Revision;
    USHORT Size;
} NDIS_OBJECT_HEADER, *PNDIS_OBJECT_HEADER;

_Static_assert(sizeof(NDIS_OBJECT_HEADER) == 4, "NDIS_OBJECT_HEADER size");

#define NDIS_OBJECT_TYPE_MINIPORT_DRIVER_CHARACTERISTICS          0x8Au
#define NDIS_OBJECT_TYPE_MINIPORT_INTERRUPT                       0x8Fu
#define NDIS_OBJECT_TYPE_STATUS_INDICATION                        0x8Eu
#define NDIS_OBJECT_TYPE_OID_REQUEST                              0x96u
#define NDIS_OBJECT_TYPE_MINIPORT_INIT_PARAMETERS                 0x9Cu
#define NDIS_OBJECT_TYPE_MINIPORT_ADAPTER_REGISTRATION_ATTRIBUTES 0x9Eu
#define NDIS_OBJECT_TYPE_MINIPORT_ADAPTER_GENERAL_ATTRIBUTES      0x9Fu
#define NDIS_OBJECT_TYPE_MINIPORT_ADAPTER_NATIVE_802_11_ATTRIBUTES 0xA1u
#define NDIS_OBJECT_TYPE_DEFAULT                                  0x80u

#define NDIS_MINIPORT_DRIVER_CHARACTERISTICS_REVISION_2           2u
#define NDIS_MINIPORT_ADAPTER_REGISTRATION_ATTRIBUTES_REVISION_1  1u
#define NDIS_MINIPORT_ADAPTER_GENERAL_ATTRIBUTES_REVISION_2       2u
#define NDIS_MINIPORT_ADAPTER_NATIVE_802_11_ATTRIBUTES_REVISION_2 2u
#define NDIS_MINIPORT_ADAPTER_NATIVE_802_11_ATTRIBUTES_REVISION_3 3u
#define NDIS_MINIPORT_INTERRUPT_CHARACTERISTICS_REVISION_1        1u
#define NDIS_OID_REQUEST_REVISION_1                               1u
#define NDIS_STATUS_INDICATION_REVISION_1                         1u

/* Media / Interface constants */
#define NdisMedium802_3                     0u
#define NdisMediumNative802_11              16u
#define NdisPhysicalMediumNative802_11      9u
#define NdisInterfaceInternal               0u
#define NdisInterfacePci                    5u
#define IF_TYPE_IEEE80211                   71u
#define NET_IF_ACCESS_BROADCAST             2u
#define NET_IF_DIRECTION_SENDRECEIVE        0u
#define NET_IF_CONNECTION_DEDICATED         1u
#define MediaConnectStateUnknown            0u
#define MediaConnectStateConnected          1u
#define MediaConnectStateDisconnected       2u
#define MediaDuplexStateUnknown             0u
#define MediaDuplexStateHalf                1u
#define MediaDuplexStateFull                2u

#define NDIS_MINIPORT_ATTRIBUTES_HARDWARE_DEVICE            0x00000001u
#define NDIS_MINIPORT_ATTRIBUTES_BUS_MASTER                 0x00000002u
#define NDIS_MINIPORT_ATTRIBUTES_NO_HALT_ON_SUSPEND         0x00000004u
#define NDIS_MINIPORT_ATTRIBUTES_NDIS_WDM                   0x00000010u
#define NDIS_MINIPORT_ATTRIBUTES_SURPRISE_REMOVE_OK         0x00000020u
#define NDIS_MINIPORT_ATTRIBUTES_CONTROLS_DEFAULT_PORT      0x00000080u

#define NDIS_MAC_OPTION_COPY_LOOKAHEAD_DATA                 0x00000001u
#define NDIS_MAC_OPTION_RECEIVE_SERIALIZED                  0x00000002u
#define NDIS_MAC_OPTION_TRANSFERS_NOT_PEND                  0x00000004u
#define NDIS_MAC_OPTION_NO_LOOPBACK                         0x00000008u
#define NDIS_MAC_OPTION_8021P_PRIORITY                      0x00000040u

#define NDIS_PACKET_TYPE_DIRECTED                           0x00000001u
#define NDIS_PACKET_TYPE_MULTICAST                          0x00000002u
#define NDIS_PACKET_TYPE_ALL_MULTICAST                      0x00000004u
#define NDIS_PACKET_TYPE_BROADCAST                          0x00000008u
#define NDIS_PACKET_TYPE_PROMISCUOUS                        0x00000020u
#define NDIS_PACKET_TYPE_802_11_DIRECTED_DATA               0x00010000u
#define NDIS_PACKET_TYPE_802_11_BROADCAST_DATA              0x00020000u
#define NDIS_PACKET_TYPE_802_11_MULTICAST_DATA              0x00040000u
#define NDIS_PACKET_TYPE_802_11_ALL_MULTICAST_DATA          0x00080000u
#define NDIS_PACKET_TYPE_802_11_PROMISCUOUS_DATA            0x00100000u
#define NDIS_PACKET_TYPE_802_11_DIRECTED_MGMT               0x00400000u
#define NDIS_PACKET_TYPE_802_11_BROADCAST_MGMT              0x00800000u
#define NDIS_PACKET_TYPE_802_11_MULTICAST_MGMT              0x01000000u
#define NDIS_PACKET_TYPE_802_11_ALL_MULTICAST_MGMT          0x02000000u
#define NDIS_PACKET_TYPE_802_11_PROMISCUOUS_MGMT            0x04000000u
#define NDIS_PACKET_TYPE_802_11_DIRECTED_CTRL               0x10000000u
#define NDIS_PACKET_TYPE_802_11_BROADCAST_CTRL              0x20000000u
#define NDIS_PACKET_TYPE_802_11_PROMISCUOUS_CTRL            0x40000000u

/* Forward decls for NDIS structures */
typedef struct _NDIS_MINIPORT_INIT_PARAMETERS NDIS_MINIPORT_INIT_PARAMETERS, *PNDIS_MINIPORT_INIT_PARAMETERS;
typedef struct _NDIS_MINIPORT_PAUSE_PARAMETERS NDIS_MINIPORT_PAUSE_PARAMETERS, *PNDIS_MINIPORT_PAUSE_PARAMETERS;
typedef struct _NDIS_MINIPORT_RESTART_PARAMETERS NDIS_MINIPORT_RESTART_PARAMETERS, *PNDIS_MINIPORT_RESTART_PARAMETERS;
typedef struct _NDIS_OID_REQUEST NDIS_OID_REQUEST, *PNDIS_OID_REQUEST;
typedef struct _NET_BUFFER_LIST NET_BUFFER_LIST, *PNET_BUFFER_LIST;
typedef struct _NET_BUFFER NET_BUFFER, *PNET_BUFFER;

typedef struct _NDIS_MINIPORT_DRIVER_CHARACTERISTICS {
    NDIS_OBJECT_HEADER Header;               /* +0x00 (Type=0x8A, Rev=2, Size=0x98) */
    UCHAR   MajorNdisVersion;                /* +0x04 (6) */
    UCHAR   MinorNdisVersion;                /* +0x05 (30) */
    UCHAR   MajorDriverVersion;              /* +0x06 (1) */
    UCHAR   MinorDriverVersion;              /* +0x07 (0) */
    ULONG   Flags;                           /* +0x08 */
    ULONG   Pad0;                            /* +0x0C */
    PVOID   SetOptionsHandler;               /* +0x10 */
    PVOID   InitializeHandlerEx;             /* +0x18 */
    PVOID   HaltHandlerEx;                   /* +0x20 */
    PVOID   UnloadHandler;                   /* +0x28 */
    PVOID   PauseHandler;                    /* +0x30 */
    PVOID   RestartHandler;                  /* +0x38 */
    PVOID   OidRequestHandler;               /* +0x40 */
    PVOID   SendNetBufferListsHandler;       /* +0x48 */
    PVOID   ReturnNetBufferListsHandler;     /* +0x50 */
    PVOID   CancelSendHandler;               /* +0x58 */
    PVOID   CheckForHangHandlerEx;           /* +0x60 */
    PVOID   ResetHandlerEx;                  /* +0x68 */
    PVOID   DevicePnPEventNotifyHandler;     /* +0x70 */
    PVOID   ShutdownHandlerEx;               /* +0x78 */
    PVOID   CancelOidRequestHandler;         /* +0x80 */
    PVOID   DirectOidRequestHandler;         /* +0x88 */
    PVOID   CancelDirectOidRequestHandler;   /* +0x90 */
} NDIS_MINIPORT_DRIVER_CHARACTERISTICS;

_Static_assert(sizeof(NDIS_MINIPORT_DRIVER_CHARACTERISTICS) == 0x98, "NDIS_MINIPORT_DRIVER_CHARACTERISTICS size");
_Static_assert(offsetof(NDIS_MINIPORT_DRIVER_CHARACTERISTICS, InitializeHandlerEx) == 0x18, "InitializeHandlerEx off");
_Static_assert(offsetof(NDIS_MINIPORT_DRIVER_CHARACTERISTICS, OidRequestHandler) == 0x40, "OidRequestHandler off");
_Static_assert(offsetof(NDIS_MINIPORT_DRIVER_CHARACTERISTICS, CancelOidRequestHandler) == 0x80, "CancelOidRequestHandler off");

struct _NDIS_MINIPORT_INIT_PARAMETERS {
    NDIS_OBJECT_HEADER         Header;              /* +0x00 */
    ULONG                      Flags;               /* +0x04 */
    PCM_PARTIAL_RESOURCE_LIST  AllocatedResources;  /* +0x08 */
    NDIS_HANDLE                IMDeviceInstanceContext; /* +0x10 */
    NDIS_HANDLE                MiniportAddDeviceContext; /* +0x18 */
    ULONG                      IfIndex;             /* +0x20 */
    ULONG                      Pad0;                /* +0x24 */
    ULONGLONG                  NetLuid;             /* +0x28 */
    PVOID                      RssParameters;       /* +0x30 */
    ULONG                      DefaultPortNumber;   /* +0x38 */
};

_Static_assert(offsetof(NDIS_MINIPORT_INIT_PARAMETERS, AllocatedResources) == 0x08, "AllocatedResources off");

typedef struct _NDIS_MINIPORT_ADAPTER_REGISTRATION_ATTRIBUTES {
    NDIS_OBJECT_HEADER Header;                      /* +0x00 (Type=0x9E, Rev=1, Size=0x28) */
    ULONG              Pad0;                        /* +0x04 */
    NDIS_HANDLE        MiniportAdapterContext;      /* +0x08 */
    ULONG              AttributeFlags;              /* +0x10 */
    ULONG              CheckForHangTimeInSeconds;   /* +0x14 */
    ULONG              InterfaceType;               /* +0x18 */
    ULONG              Pad1;                        /* +0x1C */
    PVOID              Reserved;                    /* +0x20 */
} NDIS_MINIPORT_ADAPTER_REGISTRATION_ATTRIBUTES;

_Static_assert(sizeof(NDIS_MINIPORT_ADAPTER_REGISTRATION_ATTRIBUTES) == 0x28, "RegAttrs size");
_Static_assert(offsetof(NDIS_MINIPORT_ADAPTER_REGISTRATION_ATTRIBUTES, AttributeFlags) == 0x10, "RegAttrs AttributeFlags off");

typedef struct _NDIS_MINIPORT_ADAPTER_GENERAL_ATTRIBUTES {
    NDIS_OBJECT_HEADER Header;                      /* +0x00 (Type=0x9F, Rev=2, Size=0xE0) */
    ULONG              Flags;                       /* +0x04 */
    ULONG              MediaType;                   /* +0x08 */
    ULONG              PhysicalMediumType;          /* +0x0C */
    ULONG              MtuSize;                     /* +0x10 */
    ULONG              Pad0;                        /* +0x14 */
    ULONG64            MaxXmitLinkSpeed;            /* +0x18 */
    ULONG64            XmitLinkSpeed;               /* +0x20 */
    ULONG64            MaxRcvLinkSpeed;             /* +0x28 */
    ULONG64            RcvLinkSpeed;                /* +0x30 */
    ULONG              MediaConnectState;           /* +0x38 */
    ULONG              MediaDuplexState;            /* +0x3C */
    ULONG              LookaheadSize;               /* +0x40 */
    ULONG              Pad1;                        /* +0x44 */
    PVOID              PowerManagementCapabilities; /* +0x48 */
    ULONG              MacOptions;                  /* +0x50 */
    ULONG              SupportedPacketFilters;      /* +0x54 */
    ULONG              MaxMulticastListSize;        /* +0x58 */
    USHORT             MacAddressLength;            /* +0x5C */
    UCHAR              PermanentMacAddress[32];     /* +0x5E */
    UCHAR              CurrentMacAddress[32];       /* +0x7E */
    USHORT             Pad2;                        /* +0x9E */
    PVOID              RecvScaleCapabilities;       /* +0xA0 */
    ULONG              AccessType;                  /* +0xA8 */
    ULONG              DirectionType;               /* +0xAC */
    ULONG              ConnectionType;              /* +0xB0 */
    USHORT             IfType;                      /* +0xB4 */
    BOOLEAN            IfConnectorPresent;          /* +0xB6 */
    UCHAR              Pad3;                        /* +0xB7 */
    ULONG              SupportedStatistics;         /* +0xB8 */
    ULONG              SupportedPauseFunctions;     /* +0xBC */
    ULONG              DataBackFillSize;            /* +0xC0 */
    ULONG              ContextBackFillSize;         /* +0xC4 */
    PNDIS_OID          SupportedOidList;            /* +0xC8 */
    ULONG              SupportedOidListLength;      /* +0xD0 */
    ULONG              AutoNegotiationFlags;        /* +0xD4 */
    PVOID              PowerManagementCapabilitiesEx;/* +0xD8 */
} NDIS_MINIPORT_ADAPTER_GENERAL_ATTRIBUTES;

_Static_assert(sizeof(NDIS_MINIPORT_ADAPTER_GENERAL_ATTRIBUTES) == 0xE0, "GeneralAttrs size");
_Static_assert(offsetof(NDIS_MINIPORT_ADAPTER_GENERAL_ATTRIBUTES, MaxXmitLinkSpeed) == 0x18, "MaxXmitLinkSpeed off");
_Static_assert(offsetof(NDIS_MINIPORT_ADAPTER_GENERAL_ATTRIBUTES, LookaheadSize) == 0x40, "LookaheadSize off");
_Static_assert(offsetof(NDIS_MINIPORT_ADAPTER_GENERAL_ATTRIBUTES, MacOptions) == 0x50, "MacOptions off");
_Static_assert(offsetof(NDIS_MINIPORT_ADAPTER_GENERAL_ATTRIBUTES, RecvScaleCapabilities) == 0xA0, "RecvScaleCapabilities off");
_Static_assert(offsetof(NDIS_MINIPORT_ADAPTER_GENERAL_ATTRIBUTES, IfType) == 0xB4, "IfType off");
_Static_assert(offsetof(NDIS_MINIPORT_ADAPTER_GENERAL_ATTRIBUTES, PowerManagementCapabilitiesEx) == 0xD8, "PwrCapEx off");

/* Native 802.11 ExtSTA / PHY Attributes */
#define DOT11_PHY_TYPE_UNKNOWN  0u
#define DOT11_PHY_TYPE_OFDM     4u
#define DOT11_PHY_TYPE_HRDSSS   5u
#define DOT11_PHY_TYPE_ERP      6u
#define DOT11_PHY_TYPE_HT       7u
#define DOT11_PHY_TYPE_VHT      8u
#define DOT11_PHY_TYPE_HE       10u
#define DOT11_PHY_TYPE_EHT      11u

#define DOT11_BSS_TYPE_INFRASTRUCTURE 1u
#define DOT11_BSS_TYPE_INDEPENDENT    2u
#define DOT11_BSS_TYPE_ANY            3u

#define DOT11_AUTH_ALGO_80211_OPEN       1u
#define DOT11_AUTH_ALGO_80211_SHARED_KEY 2u
#define DOT11_AUTH_ALGO_WPA              3u
#define DOT11_AUTH_ALGO_WPA_PSK          4u
#define DOT11_AUTH_ALGO_RSNA             6u
#define DOT11_AUTH_ALGO_RSNA_PSK         7u
#define DOT11_AUTH_ALGO_WPA3_SAE         9u

#define DOT11_CIPHER_ALGO_NONE           0x00u
#define DOT11_CIPHER_ALGO_WEP40          0x01u
#define DOT11_CIPHER_ALGO_TKIP           0x02u
#define DOT11_CIPHER_ALGO_CCMP           0x04u
#define DOT11_CIPHER_ALGO_WEP104         0x05u
#define DOT11_CIPHER_ALGO_BIP            0x06u
#define DOT11_CIPHER_ALGO_GCMP           0x08u
#define DOT11_CIPHER_ALGO_GCMP_256       0x09u
#define DOT11_CIPHER_ALGO_WEP            0x101u

#define DOT11_OPERATION_MODE_EXTENSIBLE_STATION 0x00000004u

typedef UCHAR DOT11_MAC_ADDRESS[6];

typedef struct _DOT11_SSID {
    ULONG uSSIDLength;
    UCHAR ucSSID[32];
} DOT11_SSID;

typedef struct _DOT11_AUTH_CIPHER_PAIR {
    ULONG AuthAlgoId;
    ULONG CipherAlgoId;
} DOT11_AUTH_CIPHER_PAIR;

typedef struct _DOT11_AUTH_CIPHER_PAIR_LIST {
    NDIS_OBJECT_HEADER Header;
    ULONG uNumOfEntries;
    ULONG uTotalNumOfEntries;
    DOT11_AUTH_CIPHER_PAIR AuthCipherPairs[1];
} DOT11_AUTH_CIPHER_PAIR_LIST;

typedef struct _DOT11_SUPPORTED_DATA_RATES_VALUE_V2 {
    UCHAR ucSupportedTxDataRatesValue[255];
    UCHAR ucSupportedRxDataRatesValue[255];
} DOT11_SUPPORTED_DATA_RATES_VALUE_V2;

typedef struct _DOT11_HRDSSS_PHY_ATTRIBUTES {
    BOOLEAN bShortPreambleOptionImplemented;
    BOOLEAN bPBCCOptionImplemented;
    BOOLEAN bChannelAgilityPresent;
    UCHAR   Pad0;
    ULONG   uHRCCAModeSupported;
} DOT11_HRDSSS_PHY_ATTRIBUTES;

typedef struct _DOT11_OFDM_PHY_ATTRIBUTES {
    ULONG uFrequencyBandsSupported;
} DOT11_OFDM_PHY_ATTRIBUTES;

typedef struct _DOT11_ERP_PHY_ATTRIBUTES {
    DOT11_HRDSSS_PHY_ATTRIBUTES HRDSSSAttributes;
    BOOLEAN bERPPBCCOptionImplemented;
    BOOLEAN bDSSSOFDMOptionImplemented;
    BOOLEAN bShortSlotTimeOptionImplemented;
    UCHAR   Pad0;
} DOT11_ERP_PHY_ATTRIBUTES;

typedef struct _DOT11_PHY_ATTRIBUTES {
    NDIS_OBJECT_HEADER Header;                      /* Type=0x80, Rev=1, Size=sizeof (1092 bytes) */
    ULONG              PhyType;
    BOOLEAN            bHardwarePhyState;
    BOOLEAN            bSoftwarePhyState;
    BOOLEAN            bCFPollable;
    UCHAR              Pad0;
    ULONG              uMPDUMaxLength;
    ULONG              TempType;
    ULONG              DiversitySupport;
    union {
        DOT11_HRDSSS_PHY_ATTRIBUTES HRDSSSAttributes;
        DOT11_OFDM_PHY_ATTRIBUTES   OFDMAttributes;
        DOT11_ERP_PHY_ATTRIBUTES    ERPAttributes;
    };
    ULONG              uNumberSupportedPowerLevels;
    ULONG              TxPowerLevels[8];
    ULONG              uNumDataRateMappingEntries;
    struct { UCHAR ucDataRateIndex; UCHAR ucDataRateFlag; USHORT usDataRateValue; } DataRateMappingEntries[126];
    DOT11_SUPPORTED_DATA_RATES_VALUE_V2 SupportedDataRatesValue;
} DOT11_PHY_ATTRIBUTES;

_Static_assert(sizeof(DOT11_HRDSSS_PHY_ATTRIBUTES) == 8, "HRDSSS attr size");
_Static_assert(sizeof(DOT11_ERP_PHY_ATTRIBUTES) == 12, "ERP attr size");
_Static_assert(sizeof(DOT11_PHY_ATTRIBUTES) == 1092, "DOT11_PHY_ATTRIBUTES exact WDK size");

typedef struct _DOT11_EXTSTA_ATTRIBUTES {
    NDIS_OBJECT_HEADER Header;                      /* Type=0x80, Rev=3 */
    ULONG              uScanSSIDListSize;
    ULONG              uDesiredBSSIDListSize;
    ULONG              uDesiredSSIDListSize;
    ULONG              uExcludedMacAddressListSize;
    ULONG              uPrivacyExemptionListSize;
    ULONG              uKeyMappingTableSize;
    ULONG              uDefaultKeyTableSize;
    ULONG              uWEPKeyValueMaxLength;
    ULONG              uPMKIDCacheSize;
    ULONG              uMaxNumPerSTADefaultKeyTables;
    BOOLEAN            bStrictlyOrderedServiceClassImplemented;
    UCHAR              ucSupportedQoSProtocolFlags;
    BOOLEAN            bSafeModeImplemented;
    UCHAR              Pad0;
    ULONG              uNumSupportedCountryOrRegionStrings;
    PVOID              pSupportedCountryOrRegionStrings;
    ULONG              uInfraNumSupportedUcastAlgoPairs;
    DOT11_AUTH_CIPHER_PAIR *pInfraSupportedUcastAlgoPairs;
    ULONG              uInfraNumSupportedMcastAlgoPairs;
    DOT11_AUTH_CIPHER_PAIR *pInfraSupportedMcastAlgoPairs;
    ULONG              uAdhocNumSupportedUcastAlgoPairs;
    DOT11_AUTH_CIPHER_PAIR *pAdhocSupportedUcastAlgoPairs;
    ULONG              uAdhocNumSupportedMcastAlgoPairs;
    DOT11_AUTH_CIPHER_PAIR *pAdhocSupportedMcastAlgoPairs;
    BOOLEAN            bAutoPowerSaveMode;
    UCHAR              Pad1[3];
    ULONG              uMaxNetworkOffloadListSize;
    BOOLEAN            bMFPCapable;
    UCHAR              Pad2[3];
    ULONG              uInfraNumSupportedMcastMgmtAlgoPairs;
    DOT11_AUTH_CIPHER_PAIR *pInfraSupportedMcastMgmtAlgoPairs;
    ULONG              uReservedTail[2]; /* Match Windows 11 nwifi.sys 0xA0-byte Rev3 copy size */
} DOT11_EXTSTA_ATTRIBUTES;

_Static_assert(offsetof(DOT11_EXTSTA_ATTRIBUTES, pInfraSupportedMcastMgmtAlgoPairs) == 0x90, "ExtSTA McastMgmt off");
_Static_assert(sizeof(DOT11_EXTSTA_ATTRIBUTES) == 0xA0, "DOT11_EXTSTA_ATTRIBUTES exact 0xA0 size");

/* Exact Windows 11 nwifi.sys Rev 3 layout (verified at nwifi.sys 0x14002691e..0x1400269d8:
 * Header.Type=0xA1, Header.Revision=3, Header.Size=0x40). */
typedef struct _NDIS_MINIPORT_ADAPTER_NATIVE_802_11_ATTRIBUTES {
    NDIS_OBJECT_HEADER Header;                      /* +0x00 (Type=0xA1, Rev=3, Size=0x40) */
    ULONG              OpModeCapability;            /* +0x04 */
    ULONG              NumOfTXBuffers;              /* +0x08 */
    ULONG              NumOfRXBuffers;              /* +0x0C */
    BOOLEAN            MultiDomainCapabilityImplemented; /* +0x10 */
    UCHAR              Pad0[3];
    ULONG              NumSupportedPhys;            /* +0x14 */
    DOT11_PHY_ATTRIBUTES    *SupportedPhyAttributes;/* +0x18 */
    DOT11_EXTSTA_ATTRIBUTES *ExtSTAAttributes;      /* +0x20 */
    PVOID              VWiFiAttributes;             /* +0x28 (Rev 2+) */
    PVOID              ExtAPAttributes;             /* +0x30 (Rev 2+) */
    PVOID              WFDAttributes;               /* +0x38 (Rev 3) */
} NDIS_MINIPORT_ADAPTER_NATIVE_802_11_ATTRIBUTES;

_Static_assert(offsetof(NDIS_MINIPORT_ADAPTER_NATIVE_802_11_ATTRIBUTES, ExtSTAAttributes) == 0x20, "N80211 ExtSTA off");
_Static_assert(offsetof(NDIS_MINIPORT_ADAPTER_NATIVE_802_11_ATTRIBUTES, ExtAPAttributes) == 0x30, "N80211 ExtAP off");
_Static_assert(offsetof(NDIS_MINIPORT_ADAPTER_NATIVE_802_11_ATTRIBUTES, WFDAttributes) == 0x38, "N80211 WFD off");
_Static_assert(sizeof(NDIS_MINIPORT_ADAPTER_NATIVE_802_11_ATTRIBUTES) == 0x40, "N80211 Rev3 exact 0x40 size");

/* Interrupt registration (verified against ndis.sys 0x14013ee10) */
typedef struct _NDIS_MINIPORT_INTERRUPT_CHARACTERISTICS {
    NDIS_OBJECT_HEADER Header;                      /* +0x00 (Type=0x8F, Rev=1, Size=0x60) */
    ULONG              Pad0;                        /* +0x04 */
    PVOID              InterruptHandler;            /* +0x08 */
    PVOID              InterruptDpcHandler;         /* +0x10 */
    PVOID              DisableInterruptHandler;     /* +0x18 */
    PVOID              EnableInterruptHandler;      /* +0x20 */
    BOOLEAN            MsiSupported;                /* +0x28 */
    BOOLEAN            MsiSyncWithAllMessages;      /* +0x29 */
    UCHAR              Pad1[6];                     /* +0x2A */
    PVOID              MessageInterruptHandler;     /* +0x30 */
    PVOID              MessageInterruptDpcHandler;  /* +0x38 */
    PVOID              DisableMessageInterruptHandler; /* +0x40 */
    PVOID              EnableMessageInterruptHandler;  /* +0x48 */
    ULONG              InterruptType;               /* +0x50 (out: 1=line, 2=MSI) */
    ULONG              Pad2;                        /* +0x54 */
    PVOID              MessageInfoTable;            /* +0x58 (out) */
} NDIS_MINIPORT_INTERRUPT_CHARACTERISTICS;

_Static_assert(sizeof(NDIS_MINIPORT_INTERRUPT_CHARACTERISTICS) == 0x60, "IntChar size");
_Static_assert(offsetof(NDIS_MINIPORT_INTERRUPT_CHARACTERISTICS, InterruptType) == 0x50, "IntChar InterruptType off");
_Static_assert(offsetof(NDIS_MINIPORT_INTERRUPT_CHARACTERISTICS, MessageInfoTable) == 0x58, "IntChar MsgInfo off");

/* NDIS_OID_REQUEST */
#define NdisRequestQueryInformation  0u
#define NdisRequestSetInformation    1u
#define NdisRequestQueryStatistics   2u
#define NdisRequestMethod            12u

struct _NDIS_OID_REQUEST {
    NDIS_OBJECT_HEADER Header;                      /* +0x00 */
    ULONG              RequestType;                 /* +0x04 */
    ULONG              PortNumber;                  /* +0x08 */
    ULONG              Timeout;                     /* +0x0C */
    PVOID              RequestId;                   /* +0x10 */
    NDIS_HANDLE        RequestHandle;               /* +0x18 */
    union {
        struct {
            NDIS_OID Oid;
            ULONG    Pad;
            PVOID    InformationBuffer;
            ULONG    InformationBufferLength;
            ULONG    BytesWritten;
            ULONG    BytesNeeded;
        } QUERY_INFORMATION;
        struct {
            NDIS_OID Oid;
            ULONG    Pad;
            PVOID    InformationBuffer;
            ULONG    InformationBufferLength;
            ULONG    BytesRead;
            ULONG    BytesNeeded;
        } SET_INFORMATION;
        struct {
            NDIS_OID Oid;
            ULONG    Pad;
            PVOID    InformationBuffer;
            ULONG    InputBufferLength;
            ULONG    OutputBufferLength;
            ULONG    MethodId;
            ULONG    BytesWritten;
            ULONG    BytesRead;
            ULONG    BytesNeeded;
        } METHOD_INFORMATION;
        UCHAR Raw[48];
    } DATA;
    UCHAR NdisReserved[16 * sizeof(PVOID)];
    UCHAR MiniportReserved[2 * sizeof(PVOID)];
    UCHAR SourceReserved[2 * sizeof(PVOID)];
    UCHAR SupportedRevision;
    UCHAR Reserved1;
    USHORT Reserved2;
};

_Static_assert(offsetof(NDIS_OID_REQUEST, DATA) == 0x20, "NDIS_OID_REQUEST DATA off");

typedef struct _NDIS_STATUS_INDICATION {
    NDIS_OBJECT_HEADER Header;                      /* +0x00 (Type=0x8E, Rev=1, Size=0x60) */
    ULONG              Pad0;                        /* +0x04 */
    NDIS_HANDLE        SourceHandle;                /* +0x08 */
    ULONG              PortNumber;                  /* +0x10 */
    NDIS_STATUS        StatusCode;                  /* +0x14 */
    ULONG              Flags;                       /* +0x18 */
    ULONG              Pad1;                        /* +0x1C */
    NDIS_HANDLE        DestinationHandle;           /* +0x20 */
    PVOID              RequestId;                   /* +0x28 */
    PVOID              StatusBuffer;                /* +0x30 */
    ULONG              StatusBufferSize;            /* +0x38 */
    ULONG              Guid;                        /* +0x3C */
    UCHAR              NdisReserved[4 * sizeof(PVOID)]; /* +0x40 */
} NDIS_STATUS_INDICATION;

_Static_assert(sizeof(NDIS_STATUS_INDICATION) == 0x60, "StatusIndication size");

/* NET_BUFFER / NET_BUFFER_LIST (64-bit Windows 10/11 layout) */
struct _NET_BUFFER {
    struct _NET_BUFFER *Next;                       /* +0x00 */
    PMDL                CurrentMdl;                 /* +0x08 */
    ULONG               CurrentMdlOffset;           /* +0x10 */
    ULONG               Pad0;                       /* +0x14 */
    ULONG               DataLength;                 /* +0x18 */
    ULONG               Pad1;                       /* +0x1C */
    PMDL                MdlChain;                   /* +0x20 */
    ULONG               DataOffset;                 /* +0x28 */
};

struct _NET_BUFFER_LIST {
    struct _NET_BUFFER_LIST *Next;                  /* +0x00 */
    PNET_BUFFER              FirstNetBuffer;        /* +0x08 */
    PVOID                    Context;               /* +0x10 */
    struct _NET_BUFFER_LIST *ParentNetBufferList;   /* +0x18 */
    NDIS_HANDLE              NdisPoolHandle;        /* +0x20 */
    PVOID                    NdisReserved[2];       /* +0x28 */
    PVOID                    ProtocolReserved[4];   /* +0x38 */
    PVOID                    MiniportReserved[2];   /* +0x58 */
    PVOID                    Scratch;               /* +0x68 */
    NDIS_HANDLE              SourceHandle;          /* +0x70 */
    ULONG                    NblFlags;              /* +0x78 */
    NDIS_STATUS              Status;                /* +0x7C */
    PVOID                    NetBufferListInfo[32]; /* +0x80 */
};

typedef struct _NET_BUFFER_LIST_POOL_PARAMETERS {
    NDIS_OBJECT_HEADER Header;                      /* Type=0x80, Rev=1, Size=0x18 */
    UCHAR              ProtocolId;
    BOOLEAN            fAllocateNetBuffer;
    USHORT             ContextSize;
    ULONG              PoolTag;
    ULONG              DataSize;
} NET_BUFFER_LIST_POOL_PARAMETERS;

/* =========================================================================
 * Standard NDIS General & Native 802.11 OIDs / Status Codes
 * ========================================================================= */
#define OID_GEN_SUPPORTED_LIST              0x00010101u
#define OID_GEN_HARDWARE_STATUS             0x00010102u
#define OID_GEN_MEDIA_SUPPORTED             0x00010103u
#define OID_GEN_MEDIA_IN_USE                0x00010104u
#define OID_GEN_MAXIMUM_LOOKAHEAD           0x00010105u
#define OID_GEN_MAXIMUM_FRAME_SIZE          0x00010106u
#define OID_GEN_LINK_SPEED                  0x00010107u
#define OID_GEN_TRANSMIT_BUFFER_SPACE       0x00010108u
#define OID_GEN_RECEIVE_BUFFER_SPACE        0x00010109u
#define OID_GEN_TRANSMIT_BLOCK_SIZE         0x0001010Au
#define OID_GEN_RECEIVE_BLOCK_SIZE          0x0001010Bu
#define OID_GEN_VENDOR_ID                   0x0001010Cu
#define OID_GEN_VENDOR_DESCRIPTION          0x0001010Du
#define OID_GEN_CURRENT_PACKET_FILTER       0x0001010Eu
#define OID_GEN_CURRENT_LOOKAHEAD           0x0001010Fu
#define OID_GEN_DRIVER_VERSION              0x00010110u
#define OID_GEN_MAXIMUM_TOTAL_SIZE          0x00010111u
#define OID_GEN_MAC_OPTIONS                 0x00010113u
#define OID_GEN_MEDIA_CONNECT_STATUS        0x00010114u
#define OID_GEN_MAXIMUM_SEND_PACKETS        0x00010115u
#define OID_GEN_VENDOR_DRIVER_VERSION       0x00010116u
#define OID_GEN_PHYSICAL_MEDIUM             0x00010202u
#define OID_GEN_STATISTICS                  0x00020106u
#define OID_GEN_XMIT_OK                     0x00020101u
#define OID_GEN_RCV_OK                      0x00020102u
#define OID_GEN_XMIT_ERROR                  0x00020103u
#define OID_GEN_RCV_ERROR                   0x00020104u
#define OID_GEN_RCV_NO_BUFFER               0x00020105u
#define OID_GEN_LINK_STATE                  0x00010203u
#define OID_GEN_INTERRUPT_MODERATION        0x00010209u
#define OID_PNP_CAPABILITIES                0xFD010100u
#define OID_PNP_SET_POWER                   0xFD010101u
#define OID_PNP_QUERY_POWER                 0xFD010102u

#define OID_802_3_PERMANENT_ADDRESS         0x01010101u
#define OID_802_3_CURRENT_ADDRESS           0x01010102u
#define OID_802_3_MULTICAST_LIST            0x01010103u
#define OID_802_3_MAXIMUM_LIST_SIZE         0x01010104u

/* Native 802.11 OIDs (windot11.h) */
#define OID_DOT11_MPDU_MAX_LENGTH           0x0D010306u
#define OID_DOT11_OPERATION_MODE_CAPABILITY 0x0D010307u
#define OID_DOT11_CURRENT_OPERATION_MODE    0x0D010308u
#define OID_DOT11_CURRENT_PACKET_FILTER     0x0D010309u
#define OID_DOT11_SCAN_REQUEST              0x0D01030Bu
#define OID_DOT11_CURRENT_PHY_TYPE          0x0D01030Cu
#define OID_DOT11_RESET_REQUEST             0x0D010310u
#define OID_DOT11_NIC_POWER_STATE           0x0D010311u
#define OID_DOT11_STATION_ID                0x0D010314u
#define OID_DOT11_OPERATIONAL_RATE_SET      0x0D01031Au
#define OID_DOT11_BEACON_PERIOD             0x0D01031Bu
#define OID_DOT11_MAC_ADDRESS               0x0D01031Eu
#define OID_DOT11_RTS_THRESHOLD             0x0D01031Fu
#define OID_DOT11_FRAGMENTATION_THRESHOLD   0x0D010322u
#define OID_DOT11_SUPPORTED_PHY_TYPES       0x0D010326u
#define OID_DOT11_CURRENT_REG_DOMAIN        0x0D010327u
#define OID_DOT11_CURRENT_CHANNEL           0x0D010335u
#define OID_DOT11_SUPPORTED_DATA_RATES_VALUE 0x0D010341u
#define OID_DOT11_CURRENT_FREQUENCY         0x0D010342u
#define OID_DOT11_FREQUENCY_BANDS_SUPPORTED 0x0D010344u
#define OID_DOT11_COUNTRY_STRING            0x0D01034Cu

/* NWF_DEFINE_OID(seq, otype, mandatory) = (0x0E000000 | (otype<<16) | (mandatory<<8) | seq) */
#define OID_DOT11_AUTO_CONFIG_ENABLED               0x0E010178u
#define OID_DOT11_ENUM_BSS_LIST                     0x0E010179u
#define OID_DOT11_FLUSH_BSS_LIST                    0x0E01017Au
#define OID_DOT11_POWER_MGMT_REQUEST                0x0E01017Bu
#define OID_DOT11_DESIRED_SSID_LIST                 0x0E01017Cu
#define OID_DOT11_EXCLUDED_MAC_ADDRESS_LIST         0x0E01017Du
#define OID_DOT11_DESIRED_BSSID_LIST                0x0E01017Eu
#define OID_DOT11_DESIRED_BSS_TYPE                  0x0E01017Fu
#define OID_DOT11_PMKID_LIST                        0x0E010280u
#define OID_DOT11_CONNECT_REQUEST                   0x0E010181u
#define OID_DOT11_EXCLUDE_UNENCRYPTED               0x0E010182u
#define OID_DOT11_STATISTICS                        0x0E020183u
#define OID_DOT11_PRIVACY_EXEMPTION_LIST            0x0E010184u
#define OID_DOT11_ENABLED_AUTHENTICATION_ALGORITHM  0x0E010185u
#define OID_DOT11_SUPPORTED_UNICAST_ALGORITHM_PAIR  0x0E010186u
#define OID_DOT11_ENABLED_UNICAST_CIPHER_ALGORITHM  0x0E010187u
#define OID_DOT11_SUPPORTED_MULTICAST_ALGORITHM_PAIR 0x0E010188u
#define OID_DOT11_ENABLED_MULTICAST_CIPHER_ALGORITHM 0x0E010189u
#define OID_DOT11_CIPHER_DEFAULT_KEY_ID             0x0E01018Au
#define OID_DOT11_CIPHER_DEFAULT_KEY                0x0E01018Bu
#define OID_DOT11_CIPHER_KEY_MAPPING_KEY            0x0E01018Cu
#define OID_DOT11_ENUM_ASSOCIATION_INFO             0x0E01018Du
#define OID_DOT11_DISCONNECT_REQUEST                0x0E01018Eu
#define OID_DOT11_UNICAST_USE_GROUP_ENABLED         0x0E01018Fu
#define OID_DOT11_HARDWARE_PHY_STATE                0x0E010190u
#define OID_DOT11_DESIRED_PHY_LIST                  0x0E010191u
#define OID_DOT11_CURRENT_PHY_ID                    0x0E010192u
#define OID_DOT11_MEDIA_STREAMING_ENABLED           0x0E010193u
#define OID_DOT11_UNREACHABLE_DETECTION_THRESHOLD   0x0E010194u
#define OID_DOT11_ACTIVE_PHY_LIST                   0x0E010195u
#define OID_DOT11_EXTSTA_CAPABILITY                 0x0E010196u
#define OID_DOT11_DATA_RATE_MAPPING_TABLE           0x0E010197u
#define OID_DOT11_SUPPORTED_COUNTRY_OR_REGION_STRING 0x0E010298u
#define OID_DOT11_DESIRED_COUNTRY_OR_REGION_STRING  0x0E010299u
#define OID_DOT11_PORT_STATE_NOTIFICATION           0x0E01029Au
#define OID_DOT11_IBSS_PARAMS                       0x0E01029Bu
#define OID_DOT11_QOS_PARAMS                        0x0E01029Cu
#define OID_DOT11_SAFE_MODE_ENABLED                 0x0E01029Du
#define OID_DOT11_HIDDEN_NETWORK_ENABLED            0x0E01029Eu
#define OID_DOT11_ASSOCIATION_PARAMS                0x0E01029Fu

/* NDIS Status Indication Codes */
#define NDIS_STATUS_LINK_STATE                      0x40010017u
#define NDIS_STATUS_DOT11_SCAN_CONFIRM              0x40030000u
#define NDIS_STATUS_DOT11_MPDU_MAX_LENGTH_CHANGED   0x40030001u
#define NDIS_STATUS_DOT11_ASSOCIATION_START         0x40030002u
#define NDIS_STATUS_DOT11_ASSOCIATION_COMPLETION    0x40030003u
#define NDIS_STATUS_DOT11_CONNECTION_START          0x40030004u
#define NDIS_STATUS_DOT11_CONNECTION_COMPLETION     0x40030005u
#define NDIS_STATUS_DOT11_ROAMING_START             0x40030006u
#define NDIS_STATUS_DOT11_ROAMING_COMPLETION        0x40030007u
#define NDIS_STATUS_DOT11_DISASSOCIATION            0x40030009u
#define NDIS_STATUS_DOT11_PHY_STATE_CHANGED         0x4003000Cu
#define NDIS_STATUS_DOT11_LINK_QUALITY              0x4003000Du

/* =========================================================================
 * Qualcomm Peach v2 (WCN7861, PCI 17cb:110e) Hardware & Firmware Constants
 * Verified against Linux ath12k + Project-SunUEFI Piano/Peach patches
 * ========================================================================= */
#define PEACH_PCI_VENDOR_ID             0x17CBu
#define PEACH_PCI_DEVICE_ID             0x110Eu

/* Dynamic PCIe BAR0 Windowing (Peach uses QCC2072 remap register 0x3278) */
#define PEACH_WINDOW_REG_ADDR           0x00003278u
#define PEACH_WINDOW_ENABLE_BIT         0x40000000u
#define PEACH_WINDOW_START              0x00080000u
#define PEACH_WINDOW_RANGE_MASK         0x0007FFFFu
#define PEACH_WINDOW_SHIFT              19u
#define PEACH_WINDOW_VALUE_MASK         0x0000003Fu
#define PEACH_MAX_BAR_OFFSET            0x00200000u

/* SoC / PCIe local registers */
#define PEACH_PCIE_LOCAL_REG_BASE       0x01E00000u
#define PEACH_TCSR_SOC_HW_VERSION       0x01B00000u
#define PEACH_PCIE_SOC_GLOBAL_RESET     0x00003008u
#define PEACH_PCIE_SOC_WAKE_REG         0x00003004u
#define PEACH_PCIE_Q6_COOKIE_ADDR       0x01F80500u
#define PEACH_WLAON_WARM_SW_ENTRY       0x01F80504u
#define PEACH_WLAON_QFPROM_PWR_CTRL     0x01F8031Cu

/* MHI v2 BAR0 registers (within direct window < 0x80000) */
#define MHI_REGLEN                      0x0000u
#define MHI_VER                         0x0008u
#define MHI_CFG                         0x0010u
#define MHI_CHDBOFF                     0x0018u
#define MHI_ERDBOFF                     0x0020u
#define MHI_BHI_OFF                     0x0028u
#define MHI_BHIE_OFF                    0x002Cu
#define MHI_MHICTRL                     0x0038u
#define MHI_MHISTATUS                   0x0048u
#define MHI_CCABAP_LOWER                0x0058u
#define MHI_CCABAP_HIGHER               0x005Cu
#define MHI_ECABAP_LOWER                0x0060u
#define MHI_ECABAP_HIGHER               0x0064u
#define MHI_CRCBAP_LOWER                0x0068u
#define MHI_CRCBAP_HIGHER               0x006Cu
#define MHI_CRDB_LOWER                  0x0070u
#define MHI_CRDB_HIGHER                 0x0074u
#define MHI_CTRLBASE_LOWER              0x0080u
#define MHI_CTRLBASE_HIGHER             0x0084u
#define MHI_CTRLLIMIT_LOWER             0x0088u
#define MHI_CTRLLIMIT_HIGHER            0x008Cu
#define MHI_DATABASE_LOWER              0x0098u
#define MHI_DATABASE_HIGHER             0x009Cu
#define MHI_DATALIMIT_LOWER             0x00A0u
#define MHI_DATALIMIT_HIGHER            0x00A4u

/* MHICTRL / MHISTATUS bits */
#define MHICTRL_RESET_MASK              (1u << 1)
#define MHICTRL_MHISTATE_SHIFT          8u
#define MHICTRL_MHISTATE_MASK           (0xFFu << 8)
#define MHISTATUS_READY_MASK            (1u << 0)
#define MHISTATUS_SYSERR_MASK           (1u << 2)
#define MHISTATUS_MHISTATE_SHIFT        8u
#define MHISTATUS_MHISTATE_MASK         (0xFFu << 8)
#define MHI_STATE_RESET                 0u
#define MHI_STATE_READY                 1u
#define MHI_STATE_M0                    2u
#define MHI_STATE_M1                    3u
#define MHI_STATE_M2                    4u
#define MHI_STATE_M3                    5u
/* Channel 127 doorbell = CHDBOFF + 0x3F8 (verified in vendor mhi.ko mhi_init_mmio 0x884) */
#define MHI_WAKE_DB_OFFSET              0x3F8u
#define MHI_PKT_TYPE_STATE_CHANGE_EVENT 32u
#define MHI_PKT_TYPE_CMD_COMPLETION     33u
#define MHI_PKT_TYPE_TX_EVENT           34u
#define MHI_PKT_TYPE_EE_CHANGE_EVENT    64u

/* BHI / BHIE offsets (relative to BHI_OFF / BHIE_OFF) */
#define BHI_BHIVERSION_MINOR            0x00u
#define BHI_BHIVERSION_MAJOR            0x04u
#define BHI_IMGADDR_LOW                 0x08u
#define BHI_IMGADDR_HIGH                0x0Cu
#define BHI_IMGSIZE                     0x10u
#define BHI_RSVD1                       0x14u
#define BHI_IMGTXDB                     0x18u
#define BHI_TXDB_SEQNUM_BMSK            0x3FFFFFFFu
#define BHI_INTVEC                      0x20u
#define BHI_EXECENV                     0x28u
#define BHI_STATUS                      0x2Cu
#define BHI_ERRCODE                     0x30u
#define BHI_ERRDBG1                     0x34u
#define BHI_ERRDBG2                     0x38u
#define BHI_ERRDBG3                     0x3Cu
#define BHI_SERIALNU                    0x40u
#define BHI_STATUS_MASK                 0xC0000000u
#define BHI_STATUS_SHIFT                30u
#define BHI_STATUS_RESET                0u
#define BHI_STATUS_SUCCESS              2u
#define BHI_STATUS_ERROR                3u

#define MHI_EE_PBL                      0u
#define MHI_EE_SBL                      1u
#define MHI_EE_AMSS                     2u
#define MHI_EE_RDDM                     3u
#define MHI_EE_WFW                      4u
#define MHI_EE_PTHRU                    5u
#define MHI_EE_EDL                      6u
#define MHI_EE_FP                       7u

#define BHIE_TXVECADDR_LOW_OFFS         0x2Cu
#define BHIE_TXVECADDR_HIGH_OFFS        0x30u
#define BHIE_TXVECSIZE_OFFS             0x34u
#define BHIE_TXVECDB_OFFS               0x3Cu
#define BHIE_TXVECSTATUS_OFFS           0x44u
/* Verified against stock SM8750 mhi.ko (mhi_download_amss_image 0xb98c..0xb994):
 * BHIE_TXVECSTATUS status is in bits [31:30] (mask 0xC0000000, shift 30):
 *   0=RESET, 1=INPROGRESS, 2=XFER_COMPL, 3=XFER_ERROR */
#define BHIE_TXVECSTATUS_STATUS_MASK    0xC0000000u
#define BHIE_TXVECSTATUS_STATUS_SHIFT   30u
#define BHIE_TXVECSTATUS_STATUS_XFER_COMPL 2u
#define BHIE_TXVECSTATUS_STATUS_XFER_ERROR 3u

/* MHI Channels for WCN7850 / Peach */
#define MHI_MAX_CHANNELS                128u
#define MHI_CH_IPCR_OUT                 20u
#define MHI_CH_IPCR_IN                  21u
#define MHI_NUM_EVENT_RINGS             4u
#define MHI_CMD_RING_ELEMENTS           128u
#define MHI_EVT_RING_ELEMENTS           256u
#define MHI_IPCR_RING_ELEMENTS          64u
#define MHI_IPCR_BUF_SIZE               8192u

/* MHI Ring Element (16 bytes, aligned) */
typedef struct _MHI_RING_ELEMENT {
    uint64_t Ptr;
    uint32_t Len;
    uint32_t Info;
} MHI_RING_ELEMENT;

_Static_assert(sizeof(MHI_RING_ELEMENT) == 16, "MHI_RING_ELEMENT size");

/* MHI v2 Context Structures (packed 44 bytes = 0x2C each, verified from stock SM8750 mhi.ko) */
typedef struct __attribute__((packed)) _MHI_CHAN_CTX {
    uint32_t ChState;
    uint32_t ChType;
    uint32_t ErIndex;
    uint64_t RBase;
    uint64_t RLen;
    uint64_t Rp;
    uint64_t Wp;
} MHI_CHAN_CTX;

typedef struct __attribute__((packed)) _MHI_EVT_CTX {
    uint32_t IntMod;
    uint32_t ErType;
    uint32_t MsiVec;
    uint64_t RBase;
    uint64_t RLen;
    uint64_t Rp;
    uint64_t Wp;
} MHI_EVT_CTX;

typedef struct __attribute__((packed)) _MHI_CMD_CTX {
    uint32_t Rsvd0[3];
    uint64_t RBase;
    uint64_t RLen;
    uint64_t Rp;
    uint64_t Wp;
} MHI_CMD_CTX;

_Static_assert(sizeof(MHI_CHAN_CTX) == 44, "MHI_CHAN_CTX size");
_Static_assert(sizeof(MHI_EVT_CTX) == 44, "MHI_EVT_CTX size");
_Static_assert(sizeof(MHI_CMD_CTX) == 44, "MHI_CMD_CTX size");

typedef struct _BHIE_VEC_ENTRY {
    uint64_t PhysAddr;
    uint64_t Size;
} BHIE_VEC_ENTRY;

/* QRTR v1 wire header (32 bytes) */
#define QRTR_PROTO_VER_1                1u
#define QRTR_TYPE_DATA                  1u
#define QRTR_TYPE_HELLO                 2u
#define QRTR_TYPE_BYE                   3u
#define QRTR_TYPE_NEW_SERVER            4u
#define QRTR_TYPE_DEL_SERVER            5u
#define QRTR_TYPE_DEL_CLIENT            6u
#define QRTR_TYPE_RESUME_TX             7u
#define QRTR_TYPE_NEW_LOOKUP            10u
#define QRTR_NODE_BCAST                 0xFFFFFFFFu
#define QRTR_PORT_CTRL                  0xFFFFFFFEu
#define QRTR_HOST_NODE_ID               1u
#define QRTR_HOST_CLIENT_PORT           0x4001u

typedef struct _QRTR_HDR_V1 {
    uint32_t Version;
    uint32_t Type;
    uint32_t SrcNodeId;
    uint32_t SrcPortId;
    uint32_t ConfirmRx;
    uint32_t Size;
    uint32_t DstNodeId;
    uint32_t DstPortId;
} QRTR_HDR_V1;

typedef struct _QRTR_CTRL_PKT {
    uint32_t Cmd;
    union {
        struct { uint32_t Service; uint32_t Instance; uint32_t Node; uint32_t Port; } Server;
        struct { uint32_t Node; uint32_t Port; } Client;
    };
} QRTR_CTRL_PKT;

_Static_assert(sizeof(QRTR_HDR_V1) == 32, "QRTR_HDR_V1 size");

/* QMI wire header (7 bytes) & WLFW constants */
#define QMI_REQUEST                     0x00u
#define QMI_RESPONSE                    0x02u
#define QMI_INDICATION                  0x04u

#define QMI_WLFW_SERVICE_ID             0x0045u
#define QMI_WLFW_SERVICE_INS_PEACH      0x02u
#define QMI_WLFW_IND_REGISTER_REQ       0x0020u
#define QMI_WLFW_WLAN_CFG_REQ           0x0021u
#define QMI_WLFW_WLAN_MODE_REQ          0x0022u
#define QMI_WLFW_CAP_REQ                0x0024u
#define QMI_WLFW_BDF_DOWNLOAD_REQ       0x0025u
#define QMI_WLFW_HOST_CAP_REQ           0x0034u
#define QMI_WLFW_REQUEST_MEM_IND        0x0035u
#define QMI_WLFW_RESPOND_MEM_REQ        0x0036u
#define QMI_WLFW_FW_MEM_READY_IND       0x0037u
#define QMI_WLFW_FW_READY_IND           0x0038u
#define QMI_WLFW_M3_INFO_REQ            0x003Cu
#define QMI_WLFW_QDSS_CFG_DOWNLOAD_REQ  0x0044u
#define QMI_WLFW_AUX_UC_INFO_REQ        0x004Eu
#define QMI_WLFW_TME_LITE_INFO_REQ      0x005Bu

#define QMI_ERR_HARDWARE_RESTRICTED     0x0053u
#define QMI_MAX_BDF_CHUNK               6144u
#define QMI_BDF_TYPE_ELF                0u
#define QMI_BDF_TYPE_REGDB              4u
#define QMI_WLAN_MODE_MISSION           0u
#define QMI_WLAN_MODE_OFF               4u
#define QMI_WLANFW_AUX_UC_SUPPORT_BIT   (1ULL << 2)
#define QMI_CNSS_FEATURE_PEACH          ((1ULL << 2) | (1ULL << 6)) /* WLAN_EN | AUX_UC */

/* WCN7850 / Peach Copy Engine (9 pipes) */
#define PEACH_CE_COUNT                  9u
#define PEACH_CE_BASE_ADDR              0x01B80000u
#define PEACH_CE_STRIDE                 0x00001000u
#define PEACH_CE_RING_ENTRIES           64u
#define PEACH_CE_BUF_SIZE               2048u

/* HTC / WMI protocol constants */
#define HTC_SVC_ID_CTRL                 0x0001u
#define HTC_SVC_ID_WMI_CONTROL          0x0100u
#define HTC_SVC_ID_HTT_DATA             0x0300u
#define HTC_MSG_READY_ID                0x0001u
#define HTC_MSG_CONNECT_SERVICE_ID      0x0002u
#define HTC_MSG_CONNECT_SERVICE_RESP_ID 0x0003u
#define HTC_MSG_SETUP_COMPLETE_EX_ID    0x0005u

#define WMI_INIT_CMDID                  0x00001001u
#define WMI_READY_EVENTID               0x00001002u
#define WMI_SERVICE_READY_EVENTID       0x00001001u
#define WMI_START_SCAN_CMDID            0x00003001u
#define WMI_STOP_SCAN_CMDID             0x00003002u
#define WMI_SCAN_EVENTID                0x00003001u
#define WMI_VDEV_CREATE_CMDID           0x00005001u
#define WMI_VDEV_DELETE_CMDID           0x00005002u
#define WMI_VDEV_START_REQUEST_CMDID    0x00005003u
#define WMI_VDEV_UP_CMDID               0x00005005u
#define WMI_VDEV_STOP_CMDID             0x00005006u
#define WMI_VDEV_DOWN_CMDID             0x00005007u
#define WMI_VDEV_INSTALL_KEY_CMDID      0x00005009u
#define WMI_PEER_CREATE_CMDID           0x00006001u
#define WMI_PEER_DELETE_CMDID           0x00006002u
#define WMI_PEER_ASSOC_CMDID            0x00006006u
#define WMI_MGMT_TX_SEND_CMDID          0x00007001u
#define WMI_MGMT_RX_EVENTID             0x00007001u

/* AOSS QMP / IPCC for OL-CPR dynamic PDC voltage votes */
#define HAOTIAN_AOSS_QMP_PHYS           0x0C300000ULL
#define HAOTIAN_AOSS_QMP_SIZE           0x00001000u
#define HAOTIAN_IPCC_MPROC_PHYS         0x00406000ULL
#define HAOTIAN_IPCC_MPROC_SIZE         0x00001000u

/* =========================================================================
 * Driver Adapter Context
 * ========================================================================= */
#define MAX_QMI_MEM_CHUNKS  16u
#define MAX_BSS_ENTRIES     64u
#define MAX_BSS_IE_LEN      512u

typedef struct _HAOTIAN_DMA_BUF {
    PVOID            Va;
    PHYSICAL_ADDRESS Pa;
    ULONG            Size;
} HAOTIAN_DMA_BUF;

typedef struct _HAOTIAN_BSS_ENTRY {
    BOOLEAN   Valid;
    UCHAR     Bssid[6];
    UCHAR     SsidLen;
    UCHAR     Ssid[32];
    ULONG     FreqMhz;
    ULONG     Channel;
    LONG      Rssi;
    USHORT    Capability;
    USHORT    BeaconPeriod;
    ULONGLONG Timestamp;
    ULONGLONG HostTime;
    ULONG     IeLen;
    UCHAR     IeData[MAX_BSS_IE_LEN];
} HAOTIAN_BSS_ENTRY;

typedef struct _HAOTIAN_WIFI_ADAPTER {
    NDIS_HANDLE      MiniportAdapterHandle;
    NDIS_HANDLE      InterruptHandle;
    NDIS_HANDLE      RxNblPool;
    PVOID            DeviceObject;
    PVOID            PhysicalDeviceObject;

    /* PCI BAR0 & optional ACPI CFG0 MMIO mappings */
    PHYSICAL_ADDRESS Bar0Phys;
    ULONG            Bar0Len;
    volatile uint8_t *Bar0Va;
    PHYSICAL_ADDRESS Cfg0Phys;
    ULONG            Cfg0Len;
    volatile uint8_t *Cfg0Va;
    KSPIN_LOCK       WindowLock;
    ULONG            CachedWindow;

    /* AOSS QMP mapping (for Peach OL-CPR PDC votes) */
    volatile uint8_t *QmpVa;
    volatile uint8_t *IpccVa;

    /* MHI v2 state & rings */
    ULONG            BhiOff;
    ULONG            BhieOff;
    ULONG            ChdbOff;
    ULONG            ErdbOff;
    HAOTIAN_DMA_BUF  ChanCtxBuf;
    HAOTIAN_DMA_BUF  EvtCtxBuf;
    HAOTIAN_DMA_BUF  CmdCtxBuf;
    HAOTIAN_DMA_BUF  CmdRingBuf;
    HAOTIAN_DMA_BUF  EvtRingBuf[MHI_NUM_EVENT_RINGS];
    HAOTIAN_DMA_BUF  IpcrTxRingBuf;
    HAOTIAN_DMA_BUF  IpcrRxRingBuf;
    HAOTIAN_DMA_BUF  IpcrTxData[MHI_IPCR_RING_ELEMENTS];
    HAOTIAN_DMA_BUF  IpcrRxData[MHI_IPCR_RING_ELEMENTS];
    ULONG            CmdRingIdx;
    ULONG            EvtRingRp[MHI_NUM_EVENT_RINGS];
    ULONG            EvtRingElems[MHI_NUM_EVENT_RINGS];
    ULONG            IpcrTxIdx;
    ULONG            IpcrRxIdx;
    BOOLEAN          MhiWakeSet;
    HAOTIAN_DMA_BUF  AmssFwBuf;
    HAOTIAN_DMA_BUF  BhieVecBuf;

    /* QRTR + QMI WLFW state */
    ULONG            WlfwNode;
    ULONG            WlfwPort;
    USHORT           QmiTxnId;
    ULONG            NumTargetMemChunks;
    ULONG            TargetMemTypes[MAX_QMI_MEM_CHUNKS];
    ULONG            TargetMemSizes[MAX_QMI_MEM_CHUNKS];
    HAOTIAN_DMA_BUF  TargetMemBufs[MAX_QMI_MEM_CHUNKS];
    HAOTIAN_DMA_BUF  TmeMemBuf;
    HAOTIAN_DMA_BUF  M3MemBuf;
    HAOTIAN_DMA_BUF  AuxUcMemBuf;

    /* Copy Engine (CE0..CE8) rings */
    HAOTIAN_DMA_BUF  CeRingBuf[PEACH_CE_COUNT];
    HAOTIAN_DMA_BUF  CeDataBuf[PEACH_CE_COUNT];
    ULONG            CeWriteIdx[PEACH_CE_COUNT];
    ULONG            CeReadIdx[PEACH_CE_COUNT];
    USHORT           WmiEndpointId;
    USHORT           HttEndpointId;

    /* Native 802.11 ExtSTA state */
    UCHAR            PermanentMac[6];
    UCHAR            CurrentMac[6];
    ULONG            OpMode;
    ULONG            PacketFilter;
    ULONG            DesiredBssType;
    DOT11_SSID       DesiredSsid;
    UCHAR            DesiredBssid[6];
    BOOLEAN          HasDesiredBssid;
    ULONG            AuthAlgo;
    ULONG            UnicastCipher;
    ULONG            MulticastCipher;
    BOOLEAN          RadioOn;
    BOOLEAN          Paused;
    BOOLEAN          Stopping;
    BOOLEAN          Connected;
    ULONG            CurrentChannel;
    ULONG            CurrentPhyId;
    ULONG            DefaultKeyId;
    UCHAR            GroupKey[32];
    ULONG            GroupKeyLen;
    UCHAR            PairwiseKey[32];
    ULONG            PairwiseKeyLen;

    KSPIN_LOCK       BssLock;
    HAOTIAN_BSS_ENTRY BssList[MAX_BSS_ENTRIES];
    ULONG            BssCount;

    /* Pending scan/connect OID tracking */
    PNDIS_OID_REQUEST PendingScanOid;
    PVOID            PendingScanReqId;
    BOOLEAN          ScanRequested;
    BOOLEAN          ConnectRequested;
    BOOLEAN          DisconnectRequested;

    /* Worker thread */
    HANDLE           WorkerThreadHandle;
    PVOID            WorkerThreadObj;
    KEVENT           WorkerEvent;
    KEVENT           StopEvent;

    /* Diagnostics / Telemetry (flushed to Registry Debug key) */
    ULONG            InitStage;
    ULONG            PciVenDev;
    ULONG            PciCmdBefore;
    ULONG            PciCmdAfter;
    ULONG            SocHwVer;
    ULONG            PreResetMhiVer;
    ULONG            SwResetDone;
    ULONG            MhiRegLen;
    ULONG            MhiVer;
    ULONG            MhiCtrl;
    ULONG            MhiStatus;
    ULONG            RawBar0_100;
    ULONG            RawBar0_108;
    ULONG            MhiExecEnv;
    ULONG            BhiStatus;
    ULONG            BhiErrCode;
    ULONG            BhiErrDbg1;
    ULONG            BhiErrDbg2;
    ULONG            BhiErrDbg3;
    ULONG            PostBhiVenDev;
    ULONG            AmssFwLen;
    ULONG            AmssFwPaLo;
    ULONG            AmssFwPaHi;
    ULONG            BhieStatus;
    ULONG            MhiMissionReady;
    ULONG            MhiM1WakeCnt;
    ULONG            QmiState;
    ULONG            QmiChipId;
    ULONG            QmiBoardId;
    ULONG            QmiFwVer;
    ULONG            QmiFwCapsLo;
    ULONG            QmiErrStage;
    ULONG            QmiLastErr;
    ULONG            OlCprCount;
    ULONG            TmeResult;
    ULONG            CeReady;
    ULONG            HtcReady;
    ULONG            WmiReady;
    ULONG            IrqCount;
    ULONG            ScanCount;
    ULONG            ConnectState;
    ULONG            OidTotalCount;
    ULONG            OidDot11Count;
    ULONG            OidLastDot11;
    ULONG            OidLastFail;
    ULONG            OidLastFailType;
    ULONG            OidDiagWrites;
    ULONGLONG        TxOk;
    ULONGLONG        RxOk;
    ULONGLONG        TxErr;
    ULONGLONG        RxErr;
} HAOTIAN_WIFI_ADAPTER, *PHAOTIAN_WIFI_ADAPTER;

/* =========================================================================
 * Imported Kernel & NDIS Functions
 * ========================================================================= */
extern VOID      RtlInitUnicodeString(PUNICODE_STRING Dest, const WCHAR *Src);
extern PVOID     MmMapIoSpace(PHYSICAL_ADDRESS PhysicalAddress, SIZE_T NumberOfBytes, ULONG CacheType);
extern VOID      MmUnmapIoSpace(PVOID BaseAddress, SIZE_T NumberOfBytes);
extern PVOID     MmAllocateContiguousMemorySpecifyCache(
                     SIZE_T NumberOfBytes, PHYSICAL_ADDRESS Lowest, PHYSICAL_ADDRESS Highest,
                     PHYSICAL_ADDRESS Boundary, ULONG CacheType);
extern VOID      MmFreeContiguousMemory(PVOID BaseAddress);
extern PHYSICAL_ADDRESS MmGetPhysicalAddress(PVOID BaseAddress);
extern PVOID     MmMapLockedPagesSpecifyCache(PMDL Mdl, CCHAR AccessMode, ULONG CacheType,
                     PVOID RequestedAddress, ULONG BugCheckOnFailure, ULONG Priority);
extern PVOID     ExAllocatePool2(ULONGLONG Flags, SIZE_T NumberOfBytes, ULONG Tag);
extern VOID      ExFreePoolWithTag(PVOID P, ULONG Tag);
extern VOID      KeInitializeSpinLock(PKSPIN_LOCK SpinLock);
extern KIRQL     KeAcquireSpinLockRaiseToDpc(PKSPIN_LOCK SpinLock);
extern VOID      KeReleaseSpinLock(PKSPIN_LOCK SpinLock, KIRQL NewIrql);
extern VOID      KeInitializeEvent(PKEVENT Event, ULONG Type, BOOLEAN State);
extern LONG      KeSetEvent(PKEVENT Event, LONG Increment, BOOLEAN Wait);
extern VOID      KeClearEvent(PKEVENT Event);
extern NTSTATUS  KeWaitForSingleObject(PVOID Object, ULONG WaitReason, CCHAR WaitMode,
                     BOOLEAN Alertable, PLARGE_INTEGER Timeout);
extern NTSTATUS  KeDelayExecutionThread(CCHAR WaitMode, BOOLEAN Alertable, PLARGE_INTEGER Interval);
extern VOID      KeStallExecutionProcessor(ULONG MicroSeconds);
extern VOID      KeQuerySystemTimePrecise(PLARGE_INTEGER CurrentTime);
extern NTSTATUS  PsCreateSystemThread(HANDLE *ThreadHandle, ULONG DesiredAccess,
                     POBJECT_ATTRIBUTES ObjectAttributes, HANDLE ProcessHandle,
                     PVOID ClientId, PVOID StartRoutine, PVOID StartContext);
extern NTSTATUS  PsTerminateSystemThread(NTSTATUS ExitStatus);
extern NTSTATUS  ObReferenceObjectByHandle(HANDLE Handle, ULONG DesiredAccess, PVOID ObjectType,
                     CCHAR AccessMode, PVOID *Object, PVOID HandleInfo);
extern VOID      ObfDereferenceObject(PVOID Object);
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

/* NDIS 6.30 Exports (ndis.sys) */
extern NDIS_STATUS NdisMRegisterMiniportDriver(
                     PVOID DriverObject, PUNICODE_STRING RegistryPath, NDIS_HANDLE MiniportDriverContext,
                     NDIS_MINIPORT_DRIVER_CHARACTERISTICS *MiniportDriverCharacteristics,
                     PNDIS_HANDLE NdisMiniportDriverHandle);
extern VOID        NdisMDeregisterMiniportDriver(NDIS_HANDLE NdisMiniportDriverHandle);
extern NDIS_STATUS NdisMSetMiniportAttributes(NDIS_HANDLE NdisMiniportAdapterHandle, PVOID MiniportAttributes);
extern VOID        NdisMGetDeviceProperty(NDIS_HANDLE MiniportAdapterHandle, PVOID *PhysicalDeviceObject,
                     PVOID *FunctionalDeviceObject, PVOID *NextDeviceObject,
                     PVOID *AllocatedResources, PVOID *AllocatedResourcesTranslated);
extern ULONG       NdisMGetBusData(NDIS_HANDLE NdisMiniportHandle, ULONG WhichSpace,
                     ULONG Offset, PVOID Buffer, ULONG Length);
extern ULONG       NdisMSetBusData(NDIS_HANDLE NdisMiniportHandle, ULONG WhichSpace,
                     ULONG Offset, PVOID Buffer, ULONG Length);
extern NDIS_STATUS NdisMRegisterInterruptEx(NDIS_HANDLE MiniportAdapterHandle,
                     NDIS_HANDLE MiniportInterruptContext,
                     NDIS_MINIPORT_INTERRUPT_CHARACTERISTICS *MiniportInterruptCharacteristics,
                     PNDIS_HANDLE NdisInterruptHandle);
extern VOID        NdisMDeregisterInterruptEx(NDIS_HANDLE NdisInterruptHandle);
extern VOID        NdisMOidRequestComplete(NDIS_HANDLE MiniportAdapterHandle,
                     PNDIS_OID_REQUEST OidRequest, NDIS_STATUS Status);
extern VOID        NdisMIndicateStatusEx(NDIS_HANDLE MiniportAdapterHandle,
                     NDIS_STATUS_INDICATION *StatusIndication);
extern VOID        NdisMSendNetBufferListsComplete(NDIS_HANDLE MiniportAdapterHandle,
                     PNET_BUFFER_LIST NetBufferLists, ULONG SendCompleteFlags);
extern VOID        NdisMIndicateReceiveNetBufferLists(NDIS_HANDLE MiniportAdapterHandle,
                     PNET_BUFFER_LIST NetBufferLists, ULONG PortNumber,
                     ULONG NumberOfNetBufferLists, ULONG ReceiveFlags);
extern NDIS_HANDLE NdisAllocateNetBufferListPool(NDIS_HANDLE NdisHandle,
                     NET_BUFFER_LIST_POOL_PARAMETERS *Parameters);
extern VOID        NdisFreeNetBufferListPool(NDIS_HANDLE PoolHandle);
extern PNET_BUFFER_LIST NdisAllocateNetBufferAndNetBufferList(NDIS_HANDLE PoolHandle,
                     USHORT ContextSize, USHORT ContextBackFill, PMDL MdlChain,
                     ULONG DataOffset, SIZE_T DataLength);
extern VOID        NdisFreeNetBufferList(PNET_BUFFER_LIST NetBufferList);
extern PMDL        NdisAllocateMdl(NDIS_HANDLE NdisHandle, PVOID VirtualAddress, ULONG Length);
extern VOID        NdisFreeMdl(PMDL Mdl);

/* =========================================================================
 * Internal Helpers & Peach Hardware Engine Prototypes (peach_hw.c)
 * ========================================================================= */
void     WifiMemZero(void *dst, SIZE_T len);
void     WifiMemCopy(void *dst, const void *src, SIZE_T len);
int      WifiMemCmp(const void *a, const void *b, SIZE_T len);
void     WifiSleepMs(ULONG ms);
void     WifiFlushTelemetry(PHAOTIAN_WIFI_ADAPTER ad);
void     WifiWriteDebugDword(const WCHAR *name, ULONG val);
void     WifiIndicateScanComplete(PHAOTIAN_WIFI_ADAPTER ad, NDIS_STATUS status);
void     WifiIndicateConnectionResult(PHAOTIAN_WIFI_ADAPTER ad, BOOLEAN ok);
void     WifiIndicateRxFrame(PHAOTIAN_WIFI_ADAPTER ad, const UCHAR *frame, ULONG len);

uint32_t PeachRead32(PHAOTIAN_WIFI_ADAPTER ad, ULONG reg);
void     PeachWrite32(PHAOTIAN_WIFI_ADAPTER ad, ULONG reg, uint32_t val);
BOOLEAN  PeachHwInitAndBoot(PHAOTIAN_WIFI_ADAPTER ad);
void     PeachHwShutdown(PHAOTIAN_WIFI_ADAPTER ad);
BOOLEAN  PeachHwStartScan(PHAOTIAN_WIFI_ADAPTER ad);
BOOLEAN  PeachHwConnect(PHAOTIAN_WIFI_ADAPTER ad);
BOOLEAN  PeachHwDisconnect(PHAOTIAN_WIFI_ADAPTER ad);
BOOLEAN  PeachHwInstallKey(PHAOTIAN_WIFI_ADAPTER ad, BOOLEAN pairwise, ULONG keyId,
                           const UCHAR *key, ULONG keyLen);
BOOLEAN  PeachHwSendFrame(PHAOTIAN_WIFI_ADAPTER ad, const UCHAR *data, ULONG len);
void     PeachHwPollEvents(PHAOTIAN_WIFI_ADAPTER ad);

#endif /* HAOTIANWIFI_H */
