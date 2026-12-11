#ifndef HAOTIANSOC_H
#define HAOTIANSOC_H

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>

/* =========================================================================
 * Windows 11 ARM64 Standard WDM Function Driver ABI Definitions
 * ========================================================================= */

typedef int32_t  NTSTATUS;
typedef uint8_t  BOOLEAN;
typedef uint8_t  UCHAR;
typedef uint16_t USHORT;
typedef uint32_t ULONG;
typedef uint64_t ULONGLONG;
typedef int32_t  LONG;
typedef int64_t  LONGLONG;
typedef uint64_t ULONG_PTR;
typedef uint64_t SIZE_T;
typedef void    *PVOID;
typedef void    *HANDLE;
typedef uint16_t WCHAR;
typedef UCHAR    KIRQL;

#ifndef TRUE
#define TRUE  1
#define FALSE 0
#endif

#ifndef NULL
#define NULL ((void *)0)
#endif

#define NT_SUCCESS(s) ((NTSTATUS)(s) >= 0)

#define STATUS_SUCCESS                  ((NTSTATUS)0x00000000L)
#define STATUS_PENDING                  ((NTSTATUS)0x00000103L)
#define STATUS_MORE_PROCESSING_REQUIRED ((NTSTATUS)0xC0000016L)
#define STATUS_INVALID_DEVICE_REQUEST   ((NTSTATUS)0xC0000010L)
#define STATUS_BUFFER_TOO_SMALL         ((NTSTATUS)0xC0000023L)
#define STATUS_NO_SUCH_DEVICE           ((NTSTATUS)0xC000000EL)
#define STATUS_NOT_SUPPORTED            ((NTSTATUS)0xC00000BBL)

#define IO_NO_INCREMENT                 0
#define FILE_DEVICE_UNKNOWN             0x00000022u
#define FILE_DEVICE_SECURE_OPEN         0x00000100u
#define DO_DEVICE_INITIALIZING          0x00000080u
#define DO_POWER_PAGABLE                0x00002000u

#define IRP_MJ_CREATE                   0x00
#define IRP_MJ_CLOSE                    0x02
#define IRP_MJ_DEVICE_CONTROL           0x0E
#define IRP_MJ_POWER                    0x16
#define IRP_MJ_SYSTEM_CONTROL           0x17
#define IRP_MJ_PNP                      0x1B
#define IRP_MJ_MAXIMUM_FUNCTION         0x1B

#define IRP_MN_START_DEVICE             0x00
#define IRP_MN_QUERY_REMOVE_DEVICE      0x01
#define IRP_MN_REMOVE_DEVICE            0x02
#define IRP_MN_CANCEL_REMOVE_DEVICE     0x03
#define IRP_MN_STOP_DEVICE              0x04
#define IRP_MN_QUERY_STOP_DEVICE        0x05
#define IRP_MN_CANCEL_STOP_DEVICE       0x06
#define IRP_MN_SURPRISE_REMOVAL         0x17

#define SL_INVOKE_ON_CANCEL             0x20
#define SL_INVOKE_ON_SUCCESS            0x40
#define SL_INVOKE_ON_ERROR              0x80

#define MmNonCached                     0
#define NotificationEvent               0
#define Executive                       0
#define KernelMode                      0

#define DevicePropertyHardwareID        1u

#define CmResourceTypeInterrupt         2u
#define CmResourceTypeMemory            3u
#define CmResourceTypeMemoryLarge       7u

#define OBJ_CASE_INSENSITIVE            0x00000040u
#define OBJ_KERNEL_HANDLE               0x00000200u
#define KEY_ALL_ACCESS                  0x000F003Fu
#define REG_OPTION_NON_VOLATILE         0x00000000u
#define REG_DWORD                       4u

/* Public read-only query IOCTL: CTL_CODE(FILE_DEVICE_UNKNOWN, 0x800, METHOD_BUFFERED, FILE_READ_ACCESS) */
#define IOCTL_HAOTIAN_SOC_GET_INFO      0x00226000u

#define HAOTIAN_SOC_MAX_BARS            8u

typedef union _LARGE_INTEGER {
    struct {
        ULONG LowPart;
        LONG  HighPart;
    };
    LONGLONG QuadPart;
} LARGE_INTEGER, *PLARGE_INTEGER;

typedef LARGE_INTEGER PHYSICAL_ADDRESS;

typedef struct _LIST_ENTRY {
    struct _LIST_ENTRY *Flink;
    struct _LIST_ENTRY *Blink;
} LIST_ENTRY, *PLIST_ENTRY;

typedef struct _UNICODE_STRING {
    USHORT Length;
    USHORT MaximumLength;
    WCHAR *Buffer;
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
    union {
        NTSTATUS Status;
        PVOID    Pointer;
    };
    ULONG_PTR Information;
} IO_STATUS_BLOCK, *PIO_STATUS_BLOCK;

typedef struct _KEVENT {
    ULONG      Lock;
    LONG       SignalState;
    LIST_ENTRY WaitListHead;
} KEVENT, *PKEVENT;

_Static_assert(sizeof(KEVENT) == 0x18, "KEVENT size");

struct _DEVICE_OBJECT;
struct _DRIVER_OBJECT;
struct _IRP;

typedef NTSTATUS (*PDRIVER_DISPATCH)(struct _DEVICE_OBJECT *, struct _IRP *);
typedef NTSTATUS (*PDRIVER_ADD_DEVICE)(struct _DRIVER_OBJECT *, struct _DEVICE_OBJECT *);
typedef void     (*PDRIVER_UNLOAD)(struct _DRIVER_OBJECT *);
typedef NTSTATUS (*PIO_COMPLETION_ROUTINE)(struct _DEVICE_OBJECT *, struct _IRP *, PVOID);

typedef struct _DRIVER_EXTENSION {
    struct _DRIVER_OBJECT *DriverObject;
    PDRIVER_ADD_DEVICE     AddDevice;
    ULONG                  Count;
    UNICODE_STRING         ServiceKeyName;
} DRIVER_EXTENSION, *PDRIVER_EXTENSION;

typedef struct _DRIVER_OBJECT {
    int16_t           Type;
    int16_t           Size;
    struct _DEVICE_OBJECT *DeviceObject;
    ULONG             Flags;
    PVOID             DriverStart;
    ULONG             DriverSize;
    PVOID             DriverSection;
    PDRIVER_EXTENSION DriverExtension;
    UNICODE_STRING    DriverName;
    PUNICODE_STRING   HardwareDatabase;
    PVOID             FastIoDispatch;
    PVOID             DriverInit;
    PVOID             DriverStartIo;
    PDRIVER_UNLOAD    DriverUnload;
    PDRIVER_DISPATCH  MajorFunction[IRP_MJ_MAXIMUM_FUNCTION + 1];
} DRIVER_OBJECT, *PDRIVER_OBJECT;

_Static_assert(offsetof(DRIVER_OBJECT, DriverExtension) == 0x30, "DRIVER_OBJECT.DriverExtension");
_Static_assert(offsetof(DRIVER_OBJECT, MajorFunction) == 0x70, "DRIVER_OBJECT.MajorFunction");

typedef struct _DEVICE_OBJECT {
    int16_t                Type;
    USHORT                 Size;
    LONG                   ReferenceCount;
    PDRIVER_OBJECT         DriverObject;
    struct _DEVICE_OBJECT *NextDevice;
    struct _DEVICE_OBJECT *AttachedDevice;
    struct _IRP           *CurrentIrp;
    PVOID                  Timer;
    ULONG                  Flags;
    ULONG                  Characteristics;
    PVOID                  Vpb;
    PVOID                  DeviceExtension;
    ULONG                  DeviceType;
    int8_t                 StackSize;
} DEVICE_OBJECT, *PDEVICE_OBJECT;

_Static_assert(offsetof(DEVICE_OBJECT, Flags) == 0x30, "DEVICE_OBJECT.Flags");
_Static_assert(offsetof(DEVICE_OBJECT, DeviceExtension) == 0x40, "DEVICE_OBJECT.DeviceExtension");

#pragma pack(push, 4)
typedef struct _CM_PARTIAL_RESOURCE_DESCRIPTOR {
    UCHAR  Type;
    UCHAR  ShareDisposition;
    USHORT Flags;
    union {
        struct {
            PHYSICAL_ADDRESS Start;
            ULONG            Length;
        } Memory;
        struct {
            ULONG Raw[4];
        } Generic;
    } u;
} CM_PARTIAL_RESOURCE_DESCRIPTOR, *PCM_PARTIAL_RESOURCE_DESCRIPTOR;

typedef struct _CM_PARTIAL_RESOURCE_LIST {
    USHORT Version;
    USHORT Revision;
    ULONG  Count;
    CM_PARTIAL_RESOURCE_DESCRIPTOR PartialDescriptors[1];
} CM_PARTIAL_RESOURCE_LIST, *PCM_PARTIAL_RESOURCE_LIST;

typedef struct _CM_FULL_RESOURCE_DESCRIPTOR {
    ULONG                    InterfaceType;
    ULONG                    BusNumber;
    CM_PARTIAL_RESOURCE_LIST PartialResourceList;
} CM_FULL_RESOURCE_DESCRIPTOR, *PCM_FULL_RESOURCE_DESCRIPTOR;

typedef struct _CM_RESOURCE_LIST {
    ULONG                       Count;
    CM_FULL_RESOURCE_DESCRIPTOR List[1];
} CM_RESOURCE_LIST, *PCM_RESOURCE_LIST;
#pragma pack(pop)

_Static_assert(sizeof(CM_PARTIAL_RESOURCE_DESCRIPTOR) == 20, "CM_PARTIAL_RESOURCE_DESCRIPTOR size");

typedef struct _IO_STACK_LOCATION {
    UCHAR MajorFunction;
    UCHAR MinorFunction;
    UCHAR Flags;
    UCHAR Control;
    union {
        struct {
            ULONG  OutputBufferLength;
            ULONG  Pad0;
            ULONG  InputBufferLength;
            ULONG  Pad1;
            ULONG  IoControlCode;
            ULONG  Pad2;
            PVOID  Type3InputBuffer;
        } DeviceIoControl;
        struct {
            PCM_RESOURCE_LIST AllocatedResources;
            PCM_RESOURCE_LIST AllocatedResourcesTranslated;
        } StartDevice;
        struct {
            PVOID Argument1;
            PVOID Argument2;
            PVOID Argument3;
            PVOID Argument4;
        } Others;
    } Parameters;
    PDEVICE_OBJECT         DeviceObject;
    PVOID                  FileObject;
    PIO_COMPLETION_ROUTINE CompletionRoutine;
    PVOID                  Context;
} IO_STACK_LOCATION, *PIO_STACK_LOCATION;

_Static_assert(sizeof(IO_STACK_LOCATION) == 0x48, "IO_STACK_LOCATION size");

typedef struct _IRP {
    int16_t         Type;
    USHORT          Size;
    PVOID           MdlAddress;
    ULONG           Flags;
    union {
        struct _IRP *MasterIrp;
        LONG         IrpCount;
        PVOID        SystemBuffer;
    } AssociatedIrp;
    LIST_ENTRY      ThreadListEntry;
    IO_STATUS_BLOCK IoStatus;
    int8_t          RequestorMode;
    BOOLEAN         PendingReturned;
    int8_t          StackCount;
    int8_t          CurrentLocation;
    BOOLEAN         Cancel;
    KIRQL           CancelIrql;
    int8_t          ApcEnvironment;
    UCHAR           AllocationFlags;
    PVOID           UserIosb;
    PVOID           UserEvent;
    union {
        struct {
            PVOID UserApcRoutine;
            PVOID UserApcContext;
        } AsynchronousParameters;
        LARGE_INTEGER AllocationSize;
    } Overlay;
    PVOID           CancelRoutine;
    PVOID           UserBuffer;
    union {
        struct {
            PVOID              DriverContext[4];
            PVOID              Thread;
            PVOID              AuxiliaryBuffer;
            LIST_ENTRY         ListEntry;
            PIO_STACK_LOCATION CurrentStackLocation;
            PVOID              OriginalFileObject;
        } Overlay;
    } Tail;
} IRP, *PIRP;

_Static_assert(offsetof(IRP, Tail.Overlay.CurrentStackLocation) == 0xB8, "IRP.CurrentStackLocation");

static inline PIO_STACK_LOCATION IoGetCurrentIrpStackLocation(PIRP irp) {
    return irp->Tail.Overlay.CurrentStackLocation;
}
static inline PIO_STACK_LOCATION IoGetNextIrpStackLocation(PIRP irp) {
    return irp->Tail.Overlay.CurrentStackLocation - 1;
}
static inline void IoSkipCurrentIrpStackLocation(PIRP irp) {
    irp->CurrentLocation++;
    irp->Tail.Overlay.CurrentStackLocation++;
}
static inline void IoCopyCurrentIrpStackLocationToNext(PIRP irp) {
    PIO_STACK_LOCATION c = IoGetCurrentIrpStackLocation(irp);
    PIO_STACK_LOCATION n = IoGetNextIrpStackLocation(irp);
    n->MajorFunction = c->MajorFunction;
    n->MinorFunction = c->MinorFunction;
    n->Flags         = c->Flags;
    n->Parameters    = c->Parameters;
    n->FileObject    = c->FileObject;
}
static inline void IoSetCompletionRoutine(
    PIRP irp, PIO_COMPLETION_ROUTINE r, PVOID ctx,
    BOOLEAN onSuccess, BOOLEAN onError, BOOLEAN onCancel
) {
    PIO_STACK_LOCATION n = IoGetNextIrpStackLocation(irp);
    n->CompletionRoutine = r;
    n->Context           = ctx;
    n->Control           = (UCHAR)((onSuccess ? SL_INVOKE_ON_SUCCESS : 0) |
                                   (onError   ? SL_INVOKE_ON_ERROR   : 0) |
                                   (onCancel  ? SL_INVOKE_ON_CANCEL  : 0));
}

/* Kernel imports (ntoskrnl.exe) */
__declspec(dllimport) NTSTATUS IoCreateDevice(
    PDRIVER_OBJECT DriverObject, ULONG DeviceExtensionSize, PUNICODE_STRING DeviceName,
    ULONG DeviceType, ULONG DeviceCharacteristics, BOOLEAN Exclusive, PDEVICE_OBJECT *DeviceObject);
__declspec(dllimport) void     IoDeleteDevice(PDEVICE_OBJECT DeviceObject);
__declspec(dllimport) PDEVICE_OBJECT IoAttachDeviceToDeviceStack(
    PDEVICE_OBJECT SourceDevice, PDEVICE_OBJECT TargetDevice);
__declspec(dllimport) void     IoDetachDevice(PDEVICE_OBJECT TargetDevice);
__declspec(dllimport) NTSTATUS IoGetDeviceProperty(
    PDEVICE_OBJECT DeviceObject, ULONG DeviceProperty, ULONG BufferLength,
    PVOID PropertyBuffer, ULONG *ResultLength);
__declspec(dllimport) void     IofCompleteRequest(PIRP Irp, int8_t PriorityBoost);
__declspec(dllimport) NTSTATUS IofCallDriver(PDEVICE_OBJECT DeviceObject, PIRP Irp);
__declspec(dllimport) void     PoStartNextPowerIrp(PIRP Irp);
__declspec(dllimport) NTSTATUS PoCallDriver(PDEVICE_OBJECT DeviceObject, PIRP Irp);
__declspec(dllimport) void     KeInitializeEvent(PKEVENT Event, ULONG Type, BOOLEAN State);
__declspec(dllimport) LONG     KeSetEvent(PKEVENT Event, LONG Increment, BOOLEAN Wait);
__declspec(dllimport) NTSTATUS KeWaitForSingleObject(
    PVOID Object, ULONG WaitReason, int8_t WaitMode, BOOLEAN Alertable, PLARGE_INTEGER Timeout);
__declspec(dllimport) PVOID    MmMapIoSpace(PHYSICAL_ADDRESS PhysicalAddress, SIZE_T NumberOfBytes, ULONG CacheType);
__declspec(dllimport) void     MmUnmapIoSpace(PVOID BaseAddress, SIZE_T NumberOfBytes);
__declspec(dllimport) NTSTATUS ZwClose(HANDLE Handle);
__declspec(dllimport) NTSTATUS ZwCreateKey(
    HANDLE *KeyHandle, ULONG DesiredAccess, POBJECT_ATTRIBUTES ObjectAttributes,
    ULONG TitleIndex, PUNICODE_STRING Class, ULONG CreateOptions, ULONG *Disposition);
__declspec(dllimport) NTSTATUS ZwSetValueKey(
    HANDLE KeyHandle, PUNICODE_STRING ValueName, ULONG TitleIndex, ULONG Type, PVOID Data, ULONG DataSize);
__declspec(dllimport) void     RtlInitUnicodeString(PUNICODE_STRING Dest, const WCHAR *Src);

/* =========================================================================
 * Device Descriptor & Runtime Extension
 * ========================================================================= */
typedef enum _HAOTIAN_SOC_DEV_KIND {
    SOC_DEV_UNKNOWN = 0,
    SOC_DEV_USB0,    /* HTN0A60: USB 3.2 DWC3 + SSUSB */
    SOC_DEV_SPMI,    /* HTN0C40: SPMI PMIC Arbiter v7 */
    SOC_DEV_IPCC,    /* HTN0406: IPCC + AOSS QMP */
    SOC_DEV_ADSP,    /* HTN0300: Hexagon ADSP */
    SOC_DEV_NSP0,    /* HTN3230: Hexagon CDSP / NPU */
    SOC_DEV_VID0,    /* HTN0AA0: Iris Video Codec v2 */
    SOC_DEV_TSEN,    /* HTN0C22: TSENS v2 Thermal Sensors */
    SOC_DEV_CPCP,    /* HTN1783: CPUCP v2 + SCMI */
    SOC_DEV_BTHU,    /* HTN0898: Bluetooth GENI HSUART */
    SOC_DEV_QUP0,    /* HTN09C0: QUPv3 GENI Wrapper */
    SOC_DEV_MMU0     /* HTN1500: APPS SMMU-500 */
} HAOTIAN_SOC_DEV_KIND;

typedef struct _HAOTIAN_SOC_INFO {
    ULONG Kind;
    ULONG BarCount;
    ULONG IrqCount;
    ULONG Bar0PhysLo;
    ULONG Bar0Len;
    ULONG HwId0;
    ULONG HwId1;
    ULONG Extra0;
    ULONG Extra1;
} HAOTIAN_SOC_INFO, *PHAOTIAN_SOC_INFO;

typedef struct _HAOTIAN_SOC_EXT {
    PDEVICE_OBJECT       Fdo;
    PDEVICE_OBJECT       Pdo;
    PDEVICE_OBJECT       NextDevice;

    HAOTIAN_SOC_DEV_KIND Kind;
    const WCHAR         *DebugSubkey;

    ULONG                BarCount;
    ULONG                IrqCount;
    PHYSICAL_ADDRESS     BarPhys[HAOTIAN_SOC_MAX_BARS];
    ULONG                BarLen[HAOTIAN_SOC_MAX_BARS];
    volatile uint8_t    *BarVa[HAOTIAN_SOC_MAX_BARS];

    HAOTIAN_SOC_INFO     Info;
} HAOTIAN_SOC_EXT, *PHAOTIAN_SOC_EXT;

#endif /* HAOTIANSOC_H */
