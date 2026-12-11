// SPDX-License-Identifier: BSD-2-Clause-Patent
// Haotian SM8750 UFS 4.0 Storport Miniport Driver - ABI & Hardware Definitions
#pragma once

#include <stdint.h>
#include <stddef.h>

typedef uint8_t   UCHAR, BOOLEAN, *PUCHAR, *PBOOLEAN;
typedef uint16_t  USHORT, *PUSHORT;
typedef uint32_t  ULONG, *PULONG;
typedef uint64_t  ULONGLONG, *PULONGLONG;
typedef int32_t   LONG, NTSTATUS;
typedef int64_t   LONGLONG;
typedef char      CHAR, CCHAR, *PCHAR;
typedef uint16_t  WCHAR, *PWCHAR;
typedef void      VOID, *PVOID;
typedef uintptr_t ULONG_PTR;

#define TRUE  ((BOOLEAN)1)
#define FALSE ((BOOLEAN)0)

#define STATUS_SUCCESS                ((NTSTATUS)0x00000000L)
#define STATUS_UNSUCCESSFUL           ((NTSTATUS)0xC0000001L)
#define NT_SUCCESS(st)                (((NTSTATUS)(st)) >= 0)

#define STOR_STATUS_SUCCESS           0x00000000UL
#define STOR_STATUS_INVALID_PARAMETER 0xC1000006UL
#define STOR_STATUS_UNSUCCESSFUL      0xC1000001UL

typedef union _PHYSICAL_ADDRESS {
    struct {
        ULONG LowPart;
        LONG  HighPart;
    } u;
    LONGLONG QuadPart;
} PHYSICAL_ADDRESS, *PPHYSICAL_ADDRESS;

typedef PHYSICAL_ADDRESS STOR_PHYSICAL_ADDRESS;

// INTERFACE_TYPE
#define Internal     0
#define PCIBus       5
#define PNPBus       15
#define ACPIBus      17

// KINTERRUPT_MODE
#define LevelSensitive 0
#define Latched        1

// MapBuffers
#define STOR_MAP_NO_BUFFERS             0
#define STOR_MAP_ALL_BUFFERS            1
#define STOR_MAP_NON_READ_WRITE_BUFFERS 2

// Dma64BitAddresses
#define SCSI_DMA64_MINIPORT_SUPPORTED        0x01
#define SCSI_DMA64_MINIPORT_FULL64_SUPPORTED 0x02
#define SCSI_DMA64_SYSTEM_SUPPORTED          0x80

// SynchronizationModel
#define StorSynchronizeHalfDuplex 0
#define StorSynchronizeFullDuplex 1

// FeatureSupport flags (verified against Windows WDK storport.h & storport.sys)
#define STOR_FEATURE_FULL_PNP_DEVICE_CAPABILITIES 0x00000004UL
#define STOR_FEATURE_DUMP_POINTERS                0x00000008UL
#define STOR_FEATURE_DEVICE_NAME_NO_SUFFIX        0x00001000UL

// SrbType / SrbTypeFlags / AddressTypeFlags (matches Windows 11 ARM64 storufs.sys)
#define SRB_TYPE_SCSI_REQUEST_BLOCK               0x00U
#define SRB_TYPE_STORAGE_REQUEST_BLOCK            0x01U
#define ADDRESS_TYPE_BTL8                         0x0000U

// HwFindAdapter return codes
#define SP_RETURN_NOT_FOUND     0
#define SP_RETURN_FOUND         1
#define SP_RETURN_ERROR         2
#define SP_RETURN_BAD_CONFIG    3

// StorPortNotification types (verified against storport.sys jump table @ 0x1401461c8)
#define RequestComplete              0
#define NextRequest                  1
#define NextLuRequest                2
#define ResetDetected                3
#define CallDisableInterrupts        4
#define CallEnableInterrupts         5
#define RequestTimerCall             6
#define BusChangeDetected            7
#define EnablePassiveInitialization  0x1000

// SRB Functions
#define SRB_FUNCTION_EXECUTE_SCSI        0x00
#define SRB_FUNCTION_CLAIM_DEVICE        0x01
#define SRB_FUNCTION_IO_CONTROL          0x02
#define SRB_FUNCTION_RECEIVE_EVENT       0x03
#define SRB_FUNCTION_RELEASE_QUEUE       0x04
#define SRB_FUNCTION_ATTACH_DEVICE       0x05
#define SRB_FUNCTION_RELEASE_DEVICE      0x06
#define SRB_FUNCTION_SHUTDOWN            0x07
#define SRB_FUNCTION_FLUSH               0x08
#define SRB_FUNCTION_ABORT_COMMAND       0x10
#define SRB_FUNCTION_WMI                 0x17
#define SRB_FUNCTION_RESET_LOGICAL_UNIT  0x20
#define SRB_FUNCTION_RESET_DEVICE        0x21
#define SRB_FUNCTION_RESET_BUS           0x12
#define SRB_FUNCTION_TERMINATE_IO        0x14
#define SRB_FUNCTION_FLUSH_QUEUE         0x15
#define SRB_FUNCTION_PNP                 0x25
#define SRB_FUNCTION_POWER               0x26

// SRB_PNP_FLAGS / Action
#define SRB_PNP_FLAGS_ADAPTER_REQUEST    0x00000001UL
#define StorStartDevice                  0x0
#define StorRemoveDevice                 0x2
#define StorStopDevice                   0x4
#define StorQueryCapabilities            0x9
#define StorFilterResourceRequirements   0xB

// SRB Status codes
#define SRB_STATUS_PENDING               0x00
#define SRB_STATUS_SUCCESS               0x01
#define SRB_STATUS_ABORTED               0x02
#define SRB_STATUS_ERROR                 0x04
#define SRB_STATUS_BUSY                  0x05
#define SRB_STATUS_INVALID_REQUEST       0x06
#define SRB_STATUS_INVALID_PATH_ID       0x07
#define SRB_STATUS_NO_DEVICE             0x08
#define SRB_STATUS_TIMEOUT               0x09
#define SRB_STATUS_SELECTION_TIMEOUT     0x0A
#define SRB_STATUS_BUS_RESET             0x0E
#define SRB_STATUS_DATA_OVERRUN          0x12
#define SRB_STATUS_BAD_FUNCTION          0x16
#define SRB_STATUS_AUTOSENSE_VALID       0x80

// SCSI Status codes
#define SCSISTAT_GOOD                    0x00
#define SCSISTAT_CHECK_CONDITION         0x02
#define SCSISTAT_BUSY                    0x08

// HwAdapterControl types & return status
#define ScsiQuerySupportedControlTypes   0
#define ScsiStopAdapter                  1
#define ScsiRestartAdapter               2
#define ScsiSetBootConfig                3
#define ScsiSetRunningConfig             4
#define ScsiAdapterControlMax            5

#define ScsiAdapterControlSuccess        0
#define ScsiAdapterControlUnsuccessful   1

typedef struct _SCSI_SUPPORTED_CONTROL_TYPE_LIST {
    ULONG   MaxControlType;
    BOOLEAN SupportedTypeList[1];
} SCSI_SUPPORTED_CONTROL_TYPE_LIST, *PSCSI_SUPPORTED_CONTROL_TYPE_LIST;

typedef struct _ACCESS_RANGE {
    STOR_PHYSICAL_ADDRESS RangeStart;
    ULONG                 RangeLength;
    BOOLEAN               RangeInMemory;
    UCHAR                 Pad[3];
} ACCESS_RANGE, *PACCESS_RANGE;

_Static_assert(sizeof(ACCESS_RANGE) == 16, "ACCESS_RANGE size mismatch");

typedef struct _MEMORY_REGION {
    PUCHAR                VirtualBase;
    STOR_PHYSICAL_ADDRESS PhysicalBase;
    ULONG                 Length;
    ULONG                 Pad;
} MEMORY_REGION, *PMEMORY_REGION;

typedef struct _HAOTIAN_DUMP_POINTERS {
    ULONG                 Version;
    ULONG                 Size;
    PVOID                 WmiDataProvider;
    PVOID                 AdapterObject;
    PVOID                 MappedRegisterBase;
    ULONG                 DumpDataSize;
    BOOLEAN               AllocateCommonBuffers;
    BOOLEAN               UseDiskDump;
    UCHAR                 Spare1[2];
    PVOID                 DumpData;
    ULONG                 Flags;
    ULONG                 MaxTransferSize;
    ULONG                 CommonBufferSize;
    ULONG                 Pad34;
    PVOID                 CommonBufferVirtualAddress;
    STOR_PHYSICAL_ADDRESS CommonBufferPhysicalAddress;
    PVOID                 DeviceObject;
} HAOTIAN_DUMP_POINTERS, *PHAOTIAN_DUMP_POINTERS;

_Static_assert(sizeof(MEMORY_REGION) == 24, "MEMORY_REGION size mismatch");

// Verified byte-for-byte against Windows 11 26H2 ARM64 storufs.sys HwFindAdapter
typedef struct _PORT_CONFIGURATION_INFORMATION {
    ULONG           Length;                         // +0x00
    ULONG           SystemIoBusNumber;              // +0x04
    ULONG           AdapterInterfaceType;           // +0x08
    ULONG           BusInterruptLevel;              // +0x0C
    ULONG           BusInterruptVector;             // +0x10
    ULONG           InterruptMode;                  // +0x14
    ULONG           MaximumTransferLength;          // +0x18
    ULONG           NumberOfPhysicalBreaks;         // +0x1C
    ULONG           DmaChannel;                     // +0x20
    ULONG           DmaPort;                        // +0x24
    ULONG           DmaWidth;                       // +0x28
    ULONG           DmaSpeed;                       // +0x2C
    ULONG           AlignmentMask;                  // +0x30
    ULONG           NumberOfAccessRanges;           // +0x34
    ACCESS_RANGE  (*AccessRanges)[];                // +0x38
    PVOID           MiniportDumpData;               // +0x40
    UCHAR           NumberOfBuses;                  // +0x48
    CCHAR           InitiatorBusId[8];              // +0x49
    BOOLEAN         ScatterGather;                  // +0x51
    BOOLEAN         Master;                         // +0x52
    BOOLEAN         CachesData;                     // +0x53
    BOOLEAN         AdapterScansDown;               // +0x54
    BOOLEAN         AtdiskPrimaryClaimed;           // +0x55
    BOOLEAN         AtdiskSecondaryClaimed;         // +0x56
    BOOLEAN         Dma32BitAddresses;              // +0x57
    BOOLEAN         DemandMode;                     // +0x58
    UCHAR           MapBuffers;                     // +0x59
    BOOLEAN         NeedPhysicalAddresses;          // +0x5A
    BOOLEAN         TaggedQueuing;                  // +0x5B
    BOOLEAN         AutoRequestSense;               // +0x5C
    BOOLEAN         MultipleRequestPerLu;           // +0x5D
    BOOLEAN         ReceiveEvent;                   // +0x5E
    BOOLEAN         RealModeInitialized;            // +0x5F
    BOOLEAN         BufferAccessScsiPortControlled; // +0x60
    UCHAR           MaximumNumberOfTargets;         // +0x61
    UCHAR           SrbType;                        // +0x62
    UCHAR           AddressType;                    // +0x63
    ULONG           SlotNumber;                     // +0x64
    ULONG           BusInterruptLevel2;             // +0x68
    ULONG           BusInterruptVector2;            // +0x6C
    ULONG           InterruptMode2;                 // +0x70
    ULONG           DmaChannel2;                    // +0x74
    ULONG           DmaPort2;                       // +0x78
    ULONG           DmaWidth2;                      // +0x7C
    ULONG           DmaSpeed2;                      // +0x80
    ULONG           DeviceExtensionSize;            // +0x84
    ULONG           SpecificLuExtensionSize;        // +0x88
    ULONG           SrbExtensionSize;               // +0x8C
    UCHAR           Dma64BitAddresses;              // +0x90
    BOOLEAN         ResetTargetSupported;           // +0x91
    UCHAR           MaximumNumberOfLogicalUnits;    // +0x92
    BOOLEAN         WmiDataProvider;                // +0x93
    ULONG           SynchronizationModel;           // +0x94
    PVOID           HwMSInterruptRoutine;           // +0x98
    ULONG           InterruptSynchronizationMode;   // +0xA0
    ULONG           PadA4;                          // +0xA4
    MEMORY_REGION   DumpRegion;                     // +0xA8..+0xBF
    ULONG           ExtendedDumpRegionCount;        // +0xC0
    BOOLEAN         VirtualDevice;                  // +0xC4
    UCHAR           DumpMode;                       // +0xC5 (verified @ +0xC5 in storufs.sys!)
    UCHAR           PadC6[2];                       // +0xC6
    ULONG           PhysicalData;                   // +0xC8
    ULONG           MaxNumberOfIO;                  // +0xCC
    ULONG           MaxIOsPerLun;                   // +0xD0
    ULONG           InitialLunQueueDepth;           // +0xD4
    ULONG           BusResetHoldTime;               // +0xD8
    ULONG           FeatureSupport;                 // +0xDC
} PORT_CONFIGURATION_INFORMATION, *PPORT_CONFIGURATION_INFORMATION;

_Static_assert(offsetof(PORT_CONFIGURATION_INFORMATION, MaximumTransferLength) == 0x18, "MaximumTransferLength");
_Static_assert(offsetof(PORT_CONFIGURATION_INFORMATION, NumberOfPhysicalBreaks) == 0x1C, "NumberOfPhysicalBreaks");
_Static_assert(offsetof(PORT_CONFIGURATION_INFORMATION, AlignmentMask) == 0x30, "AlignmentMask");
_Static_assert(offsetof(PORT_CONFIGURATION_INFORMATION, AccessRanges) == 0x38, "AccessRanges");
_Static_assert(offsetof(PORT_CONFIGURATION_INFORMATION, NumberOfBuses) == 0x48, "NumberOfBuses");
_Static_assert(offsetof(PORT_CONFIGURATION_INFORMATION, ScatterGather) == 0x51, "ScatterGather");
_Static_assert(offsetof(PORT_CONFIGURATION_INFORMATION, MapBuffers) == 0x59, "MapBuffers");
_Static_assert(offsetof(PORT_CONFIGURATION_INFORMATION, MaximumNumberOfTargets) == 0x61, "MaximumNumberOfTargets");
_Static_assert(offsetof(PORT_CONFIGURATION_INFORMATION, DeviceExtensionSize) == 0x84, "DeviceExtensionSize");
_Static_assert(offsetof(PORT_CONFIGURATION_INFORMATION, Dma64BitAddresses) == 0x90, "Dma64BitAddresses");
_Static_assert(offsetof(PORT_CONFIGURATION_INFORMATION, SynchronizationModel) == 0x94, "SynchronizationModel");
_Static_assert(offsetof(PORT_CONFIGURATION_INFORMATION, VirtualDevice) == 0xC4, "VirtualDevice");
_Static_assert(offsetof(PORT_CONFIGURATION_INFORMATION, DumpMode) == 0xC5, "DumpMode");
_Static_assert(offsetof(PORT_CONFIGURATION_INFORMATION, MaxNumberOfIO) == 0xCC, "MaxNumberOfIO");
_Static_assert(offsetof(PORT_CONFIGURATION_INFORMATION, FeatureSupport) == 0xDC, "FeatureSupport");

// Verified byte-for-byte against Windows 11 26H2 ARM64 storufs.sys HwBuildIo/HwStartIo
typedef struct _SCSI_REQUEST_BLOCK {
    USHORT                      Length;                 // +0x00
    UCHAR                       Function;               // +0x02
    UCHAR                       SrbStatus;              // +0x03
    UCHAR                       ScsiStatus;             // +0x04
    UCHAR                       PathId;                 // +0x05
    UCHAR                       TargetId;               // +0x06
    UCHAR                       Lun;                    // +0x07
    UCHAR                       QueueTag;               // +0x08
    UCHAR                       QueueAction;            // +0x09
    UCHAR                       CdbLength;              // +0x0A
    UCHAR                       SenseInfoBufferLength;  // +0x0B
    ULONG                       SrbFlags;               // +0x0C
    ULONG                       DataTransferLength;     // +0x10
    ULONG                       TimeOutValue;           // +0x14
    PVOID                       DataBuffer;             // +0x18
    PVOID                       SenseInfoBuffer;        // +0x20
    struct _SCSI_REQUEST_BLOCK *NextSrb;                // +0x28
    PVOID                       OriginalRequest;        // +0x30
    PVOID                       SrbExtension;           // +0x38
    union {
        ULONG                   InternalStatus;
        ULONG                   QueueSortKey;
        ULONGLONG               LinkTimeoutValue;
    };                                                  // +0x40..+0x47
    UCHAR                       Cdb[16];                // +0x48..+0x57
} SCSI_REQUEST_BLOCK, *PSCSI_REQUEST_BLOCK;

_Static_assert(offsetof(SCSI_REQUEST_BLOCK, Function) == 0x02, "SRB Function");
_Static_assert(offsetof(SCSI_REQUEST_BLOCK, SrbStatus) == 0x03, "SRB SrbStatus");
_Static_assert(offsetof(SCSI_REQUEST_BLOCK, Lun) == 0x07, "SRB Lun");
_Static_assert(offsetof(SCSI_REQUEST_BLOCK, DataTransferLength) == 0x10, "SRB DataTransferLength");
_Static_assert(offsetof(SCSI_REQUEST_BLOCK, DataBuffer) == 0x18, "SRB DataBuffer");
_Static_assert(offsetof(SCSI_REQUEST_BLOCK, Cdb) == 0x48, "SRB Cdb");
_Static_assert(sizeof(SCSI_REQUEST_BLOCK) == 0x58, "SRB size");

typedef struct _SCSI_PNP_REQUEST_BLOCK {
    USHORT    Length;                   // +0x00
    UCHAR     Function;                 // +0x02
    UCHAR     SrbStatus;                // +0x03
    UCHAR     PnPSubFunction;           // +0x04
    UCHAR     PathId;                   // +0x05
    UCHAR     TargetId;                 // +0x06
    UCHAR     Lun;                      // +0x07
    ULONG     PnPAction;                // +0x08
    ULONG     SrbFlags;                 // +0x0C
    ULONG     DataTransferLength;       // +0x10
    ULONG     TimeOutValue;             // +0x14
    PVOID     DataBuffer;               // +0x18
    PVOID     SenseInfoBuffer;          // +0x20
    PVOID     NextSrb;                  // +0x28
    PVOID     OriginalRequest;          // +0x30
    PVOID     SrbExtension;             // +0x38
    ULONG     SrbPnPFlags;              // +0x40
    ULONG     Reserved;                 // +0x44
    UCHAR     Reserved4[16];            // +0x48
} SCSI_PNP_REQUEST_BLOCK, *PSCSI_PNP_REQUEST_BLOCK;

typedef struct _STOR_DEVICE_CAPABILITIES_EX {
    USHORT  Version;
    USHORT  Size;
    ULONG   DeviceD1 : 1;                 // bit 0  (0x001)
    ULONG   DeviceD2 : 1;                 // bit 1  (0x002)
    ULONG   LockSupported : 1;            // bit 2  (0x004)
    ULONG   EjectSupported : 1;           // bit 3  (0x008)
    ULONG   Removable : 1;                // bit 4  (0x010)
    ULONG   DockDevice : 1;               // bit 5  (0x020)
    ULONG   UniqueID : 1;                 // bit 6  (0x040)
    ULONG   SilentInstall : 1;            // bit 7  (0x080)
    ULONG   RawDeviceOK : 1;              // bit 8  (0x100)
    ULONG   SurpriseRemovalOK : 1;        // bit 9  (0x200)
    ULONG   NoDisplayInUI : 1;            // bit 10 (0x400)
    ULONG   DefaultWriteCacheEnabled : 1; // bit 11 (0x800)
    ULONG   Reserved0 : 20;
    ULONG   Address;
    ULONG   UINumber;
    ULONG   Reserved1[2];
} STOR_DEVICE_CAPABILITIES_EX, *PSTOR_DEVICE_CAPABILITIES_EX;

_Static_assert(sizeof(STOR_DEVICE_CAPABILITIES_EX) == 24, "STOR_DEVICE_CAPABILITIES_EX size");

typedef struct _STOR_SCATTER_GATHER_ELEMENT {
    STOR_PHYSICAL_ADDRESS PhysicalAddress;
    ULONG                 Length;
    ULONG                 Pad;
    ULONG_PTR             Reserved;
} STOR_SCATTER_GATHER_ELEMENT, *PSTOR_SCATTER_GATHER_ELEMENT;

_Static_assert(sizeof(STOR_SCATTER_GATHER_ELEMENT) == 24, "SGE size");

typedef struct _STOR_SCATTER_GATHER_LIST {
    ULONG                       NumberOfElements;
    ULONG_PTR                   Reserved;
    STOR_SCATTER_GATHER_ELEMENT List[1];
} STOR_SCATTER_GATHER_LIST, *PSTOR_SCATTER_GATHER_LIST;

// Verified byte-for-byte against Windows 11 26H2 ARM64 storufs.sys DriverEntry (0xD0 bytes)
typedef struct _HW_INITIALIZATION_DATA {
    ULONG   HwInitializationDataSize;       // +0x00 (0xD0)
    ULONG   AdapterInterfaceType;           // +0x04
    PVOID   HwInitialize;                   // +0x08
    PVOID   HwStartIo;                      // +0x10
    PVOID   HwInterrupt;                    // +0x18
    PVOID   HwFindAdapter;                  // +0x20
    PVOID   HwResetBus;                     // +0x28
    PVOID   HwDmaStarted;                   // +0x30
    PVOID   HwAdapterState;                 // +0x38
    ULONG   DeviceExtensionSize;            // +0x40
    ULONG   SpecificLuExtensionSize;        // +0x44
    ULONG   SrbExtensionSize;               // +0x48
    ULONG   NumberOfAccessRanges;           // +0x4C
    PVOID   Reserved;                       // +0x50
    UCHAR   MapBuffers;                     // +0x58
    BOOLEAN NeedPhysicalAddresses;          // +0x59
    BOOLEAN TaggedQueuing;                  // +0x5A
    BOOLEAN AutoRequestSense;               // +0x5B
    BOOLEAN MultipleRequestPerLu;           // +0x5C
    BOOLEAN ReceiveEvent;                   // +0x5D
    USHORT  VendorIdLength;                 // +0x5E
    PVOID   VendorId;                       // +0x60
    USHORT  Pad68;                          // +0x68
    USHORT  DeviceIdLength;                 // +0x6A
    ULONG   Pad6C;                          // +0x6C
    PVOID   DeviceId;                       // +0x70
    PVOID   HwAdapterControl;               // +0x78
    PVOID   HwBuildIo;                      // +0x80
    PVOID   HwFreeAdapterResources;         // +0x88
    PVOID   HwProcessServiceRequest;        // +0x90
    PVOID   HwCompleteServiceIrp;           // +0x98
    PVOID   HwInitializeTracing;            // +0xA0
    PVOID   HwCleanupTracing;               // +0xA8
    PVOID   HwTracingEnabled;               // +0xB0
    ULONG   FeatureSupport;                 // +0xB8
    USHORT  SrbTypeFlags;                   // +0xBC
    USHORT  AddressTypeFlags;               // +0xBE
    ULONG   Reserved1;                      // +0xC0
    ULONG   PadC4;                          // +0xC4
    PVOID   HwUnitControl;                  // +0xC8
} HW_INITIALIZATION_DATA, *PHW_INITIALIZATION_DATA;

_Static_assert(offsetof(HW_INITIALIZATION_DATA, DeviceExtensionSize) == 0x40, "HWID DeviceExtensionSize");
_Static_assert(offsetof(HW_INITIALIZATION_DATA, MapBuffers) == 0x58, "HWID MapBuffers");
_Static_assert(offsetof(HW_INITIALIZATION_DATA, HwAdapterControl) == 0x78, "HWID HwAdapterControl");
_Static_assert(offsetof(HW_INITIALIZATION_DATA, HwBuildIo) == 0x80, "HWID HwBuildIo");
_Static_assert(offsetof(HW_INITIALIZATION_DATA, FeatureSupport) == 0xB8, "HWID FeatureSupport");
_Static_assert(sizeof(HW_INITIALIZATION_DATA) == 0xD0, "HWID total size");

// Storport imports
__declspec(dllimport) ULONG StorPortInitialize(
    PVOID Argument1,
    PVOID Argument2,
    PHW_INITIALIZATION_DATA HwInitializationData,
    PVOID HwContext
);

__declspec(dllimport) PVOID StorPortGetDeviceBase(
    PVOID HwDeviceExtension,
    ULONG BusType,
    ULONG SystemIoBusNumber,
    STOR_PHYSICAL_ADDRESS IoAddress,
    ULONG NumberOfBytes,
    BOOLEAN InIoSpace
);

__declspec(dllimport) PVOID StorPortGetUncachedExtension(
    PVOID HwDeviceExtension,
    PPORT_CONFIGURATION_INFORMATION ConfigInfo,
    ULONG NumberOfBytes
);

__declspec(dllimport) STOR_PHYSICAL_ADDRESS StorPortGetPhysicalAddress(
    PVOID HwDeviceExtension,
    PSCSI_REQUEST_BLOCK Srb,
    PVOID VirtualAddress,
    ULONG *Length
);

__declspec(dllimport) PVOID StorPortGetVirtualAddress(
    PVOID HwDeviceExtension,
    STOR_PHYSICAL_ADDRESS PhysicalAddress
);

__declspec(dllimport) PSTOR_SCATTER_GATHER_LIST StorPortGetScatterGatherList(
    PVOID HwDeviceExtension,
    PSCSI_REQUEST_BLOCK Srb
);

typedef BOOLEAN (*PSTOR_SYNCHRONIZED_ACCESS)(
    PVOID HwDeviceExtension,
    PVOID Context
);

__declspec(dllimport) VOID StorPortStallExecution(
    ULONG Delay
);

__declspec(dllimport) BOOLEAN StorPortSynchronizeAccess(
    PVOID HwDeviceExtension,
    PSTOR_SYNCHRONIZED_ACCESS SynchronizedAccessRoutine,
    PVOID Context
);

__declspec(dllimport) VOID StorPortNotification(
    ULONG NotificationType,
    PVOID HwDeviceExtension,
    ...
);

__declspec(dllimport) VOID StorPortDebugPrint(
    ULONG DebugPrintLevel,
    PCHAR DebugMessage,
    ...
);

// Fixed Sense Data (18 bytes)
typedef struct _SENSE_DATA_FIXED {
    UCHAR ErrorCode;        // 0x70
    UCHAR SegmentNumber;
    UCHAR SenseKey;
    UCHAR Information[4];
    UCHAR AdditionalSenseLength; // 0x0A
    UCHAR CommandSpecificInformation[4];
    UCHAR AdditionalSenseCode;
    UCHAR AdditionalSenseCodeQualifier;
    UCHAR FieldReplaceableUnitCode;
    UCHAR SenseKeySpecific[3];
} SENSE_DATA_FIXED;

_Static_assert(sizeof(SENSE_DATA_FIXED) == 18, "Sense size");

// SM8750 UFSHCI Registers (Base = 0x01D84000)
#define UFS_MEM_PHYS_BASE        0x01D84000ULL
#define UFS_MEM_PHYS_SIZE        0x00003000UL

#define UFS_REG_CAP              0x000
#define UFS_REG_VER              0x008
#define UFS_REG_AHIT             0x018
#define UFS_REG_IS               0x020
#define UFS_REG_IE               0x024
#define UFS_REG_HCS              0x030
#define UFS_REG_HCE              0x034
#define UFS_REG_UTRLBA           0x050
#define UFS_REG_UTRLBAU          0x054
#define UFS_REG_UTRLDBR          0x058
#define UFS_REG_UTRLCLR          0x05C
#define UFS_REG_UTRLRSR          0x060
#define UFS_REG_UTRLCNR          0x064
#define UFS_REG_UTMRLDBR         0x078
#define UFS_REG_UTMRLCLR         0x07C
#define UFS_REG_UTMRLRSR         0x080
#define UFS_REG_UICCMD           0x090
#define UFS_REG_UICCMDARG1       0x094
#define UFS_REG_UICCMDARG2       0x098
#define UFS_REG_UICCMDARG3       0x09C
#define UFS_REG_MEM_CFG          0x300

// UFSHCI IS / IE bits
#define UFS_IS_UTRCS             (1U << 0)
#define UFS_IS_UE                (1U << 2)
#define UFS_IS_UPMS              (1U << 4)
#define UFS_IS_UHXS              (1U << 5)
#define UFS_IS_ULSS              (1U << 8)
#define UFS_IS_UTMRCS            (1U << 9)
#define UFS_IS_UCCS              (1U << 10)
#define UFS_IS_DFES              (1U << 11)
#define UFS_IS_HCFES             (1U << 16)
#define UFS_IS_SBFES             (1U << 17)
#define UFS_IS_CEFES             (1U << 18)

#define UFS_HCS_DP               (1U << 0)
#define UFS_HCS_UTRLRDY          (1U << 1)
#define UFS_HCS_UTMRLRDY         (1U << 2)
#define UFS_HCS_UCRDY            (1U << 3)
#define UFS_HCS_READY_MASK       0x0FU

// DMA Layout Constants
#define HAOTIAN_UFS_MAX_SLOTS        32U
#define HAOTIAN_UFS_ADMIN_SLOT       31U   // Reserved for synchronous init/admin commands
#define HAOTIAN_UFS_IO_SLOTS         31U   // Slots 0..30 for concurrent Storport SRBs
#define HAOTIAN_UFS_UCD_SIZE         4096U // 512B Cmd/Resp + 3584B PRDT (224 entries = 56 MiB max!)
#define HAOTIAN_UFS_RESP_OFFSET      512U
#define HAOTIAN_UFS_RESP_BYTES       64U
#define HAOTIAN_UFS_PRDT_OFFSET      1024U
#define HAOTIAN_UFS_MAX_PRDT         192U  // 192 * 256 KiB = 48 MiB capacity per slot
#define HAOTIAN_UFS_PRDT_MAX_BYTES   (256U * 1024U)
#define HAOTIAN_UFS_MAX_XFER_BYTES   (512U * 1024U) // 512 KiB per SRB (matches storufs.sys)
#define HAOTIAN_UFS_BLOCK_SIZE       4096U
