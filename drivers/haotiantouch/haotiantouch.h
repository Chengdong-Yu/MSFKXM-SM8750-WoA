#ifndef HAOTIANTOUCH_H
#define HAOTIANTOUCH_H

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>

/* =========================================================================
 * Windows 11 ARM64 WDM / HIDCLASS ABI Definitions
 * All critical offsets are verified against device hidclass.sys (26100/26300)
 * and enforced via _Static_assert below.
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
typedef int64_t  LONG_PTR;
typedef uint64_t SIZE_T;
typedef void    *PVOID;
typedef void    *HANDLE;
typedef uint16_t WCHAR;
typedef UCHAR    KIRQL;
typedef ULONG_PTR KSPIN_LOCK;
typedef ULONG_PTR KAFFINITY;

#ifndef TRUE
#define TRUE  1
#define FALSE 0
#endif

#ifndef NULL
#define NULL ((void *)0)
#endif

#define NT_SUCCESS(s) ((NTSTATUS)(s) >= 0)

#define STATUS_SUCCESS                    ((NTSTATUS)0x00000000L)
#define STATUS_PENDING                    ((NTSTATUS)0x00000103L)
#define STATUS_MORE_PROCESSING_REQUIRED   ((NTSTATUS)0xC0000016L)
#define STATUS_UNSUCCESSFUL               ((NTSTATUS)0xC0000001L)
#define STATUS_NOT_IMPLEMENTED            ((NTSTATUS)0xC0000002L)
#define STATUS_INVALID_PARAMETER          ((NTSTATUS)0xC000000DL)
#define STATUS_NO_SUCH_DEVICE             ((NTSTATUS)0xC000000EL)
#define STATUS_INVALID_DEVICE_REQUEST     ((NTSTATUS)0xC0000010L)
#define STATUS_BUFFER_TOO_SMALL           ((NTSTATUS)0xC0000023L)
#define STATUS_INSUFFICIENT_RESOURCES     ((NTSTATUS)0xC000009AL)
#define STATUS_DEVICE_NOT_CONNECTED       ((NTSTATUS)0xC000009DL)
#define STATUS_NOT_SUPPORTED              ((NTSTATUS)0xC00000BBL)
#define STATUS_CANCELLED                  ((NTSTATUS)0xC0000120L)
#define STATUS_INVALID_BUFFER_SIZE        ((NTSTATUS)0xC0000206L)

#define IO_NO_INCREMENT 0

/* Major / Minor IRP codes */
#define IRP_MJ_CREATE                  0x00
#define IRP_MJ_CLOSE                   0x02
#define IRP_MJ_DEVICE_CONTROL          0x0E
#define IRP_MJ_INTERNAL_DEVICE_CONTROL 0x0F
#define IRP_MJ_POWER                   0x16
#define IRP_MJ_SYSTEM_CONTROL          0x17
#define IRP_MJ_PNP                     0x1B
#define IRP_MJ_MAXIMUM_FUNCTION        0x1B

#define IRP_MN_START_DEVICE            0x00
#define IRP_MN_QUERY_REMOVE_DEVICE     0x01
#define IRP_MN_REMOVE_DEVICE           0x02
#define IRP_MN_CANCEL_REMOVE_DEVICE    0x03
#define IRP_MN_STOP_DEVICE             0x04
#define IRP_MN_QUERY_STOP_DEVICE       0x05
#define IRP_MN_CANCEL_STOP_DEVICE      0x06
#define IRP_MN_QUERY_CAPABILITIES      0x09
#define IRP_MN_SURPRISE_REMOVAL        0x17

/* IO_STACK_LOCATION.Control flags */
#define SL_PENDING_RETURNED            0x01
#define SL_INVOKE_ON_CANCEL            0x20
#define SL_INVOKE_ON_SUCCESS           0x40
#define SL_INVOKE_ON_ERROR             0x80

/* DEVICE_OBJECT.Flags */
#define DO_DEVICE_INITIALIZING         0x00000080
#define DO_POWER_PAGABLE               0x00002000

/* HIDCLASS IOCTLs (CTL_CODE(FILE_DEVICE_KEYBOARD=0x0B, fn, method, 0)) */
#define IOCTL_HID_GET_DEVICE_DESCRIPTOR 0x000B0003u
#define IOCTL_HID_GET_REPORT_DESCRIPTOR 0x000B0007u
#define IOCTL_HID_READ_REPORT           0x000B000Bu
#define IOCTL_HID_WRITE_REPORT          0x000B000Fu
#define IOCTL_HID_GET_STRING            0x000B0013u
#define IOCTL_HID_ACTIVATE_DEVICE       0x000B001Fu
#define IOCTL_HID_DEACTIVATE_DEVICE     0x000B0023u
#define IOCTL_HID_GET_DEVICE_ATTRIBUTES 0x000B0027u
#define IOCTL_HID_SET_FEATURE           0x000B0191u
#define IOCTL_HID_GET_FEATURE           0x000B0192u
#define IOCTL_HID_GET_INPUT_REPORT      0x000B01A2u

#define HID_STRING_ID_IMANUFACTURER     0x0Eu
#define HID_STRING_ID_IPRODUCT          0x0Fu
#define HID_STRING_ID_ISERIALNUMBER     0x10u

#define HID_REVISION                    1u
#define HID_HID_DESCRIPTOR_TYPE         0x21u
#define HID_REPORT_DESCRIPTOR_TYPE      0x22u

/* Kernel pool / memory / sync constants */
#define POOL_FLAG_NON_PAGED             0x0000000000000040ULL
#define MmNonCached                     0
#define NotificationEvent               0
#define SynchronizationEvent            1
#define Executive                       0
#define KernelMode                      0

#define OBJ_CASE_INSENSITIVE            0x00000040u
#define OBJ_KERNEL_HANDLE               0x00000200u
#define KEY_ALL_ACCESS                  0x000F003Fu
#define REG_OPTION_NON_VOLATILE         0x00000000u
#define REG_SZ                          1u
#define REG_DWORD                       4u

#define CmResourceTypeMemory            3u
#define CmResourceTypeMemoryLarge       7u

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

_Static_assert(sizeof(KEVENT) == 0x18, "KEVENT size mismatch");

struct _DEVICE_OBJECT;
struct _DRIVER_OBJECT;
struct _IRP;

typedef NTSTATUS (*PDRIVER_DISPATCH)(struct _DEVICE_OBJECT *, struct _IRP *);
typedef NTSTATUS (*PDRIVER_ADD_DEVICE)(struct _DRIVER_OBJECT *, struct _DEVICE_OBJECT *);
typedef void     (*PDRIVER_UNLOAD)(struct _DRIVER_OBJECT *);
typedef void     (*PDRIVER_CANCEL)(struct _DEVICE_OBJECT *, struct _IRP *);
typedef NTSTATUS (*PIO_COMPLETION_ROUTINE)(struct _DEVICE_OBJECT *, struct _IRP *, PVOID);
typedef void     (*PKSTART_ROUTINE)(PVOID);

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
_Static_assert(offsetof(DRIVER_OBJECT, DriverUnload) == 0x68, "DRIVER_OBJECT.DriverUnload");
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
            ULONG Raw[4]; /* 16-byte union (matches 64-bit Interrupt.Affinity KAFFINITY) */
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

_Static_assert(sizeof(CM_PARTIAL_RESOURCE_DESCRIPTOR) == 20, "CM_PARTIAL_RESOURCE_DESCRIPTOR must be 20B");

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

_Static_assert(sizeof(IO_STACK_LOCATION) == 0x48, "IO_STACK_LOCATION must be 0x48");
_Static_assert(offsetof(IO_STACK_LOCATION, Parameters.DeviceIoControl.IoControlCode) == 0x18, "IoControlCode");
_Static_assert(offsetof(IO_STACK_LOCATION, Parameters.DeviceIoControl.Type3InputBuffer) == 0x20, "Type3InputBuffer");
_Static_assert(offsetof(IO_STACK_LOCATION, CompletionRoutine) == 0x38, "CompletionRoutine");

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
    PDRIVER_CANCEL  CancelRoutine;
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

_Static_assert(offsetof(IRP, IoStatus) == 0x30, "IRP.IoStatus");
_Static_assert(offsetof(IRP, CurrentLocation) == 0x43, "IRP.CurrentLocation");
_Static_assert(offsetof(IRP, Cancel) == 0x44, "IRP.Cancel");
_Static_assert(offsetof(IRP, CancelIrql) == 0x45, "IRP.CancelIrql");
_Static_assert(offsetof(IRP, CancelRoutine) == 0x68, "IRP.CancelRoutine");
_Static_assert(offsetof(IRP, UserBuffer) == 0x70, "IRP.UserBuffer");
_Static_assert(offsetof(IRP, Tail.Overlay.ListEntry) == 0xA8, "IRP.Tail.Overlay.ListEntry");
_Static_assert(offsetof(IRP, Tail.Overlay.CurrentStackLocation) == 0xB8, "IRP.CurrentStackLocation");

/* HIDCLASS structures (verified against hidclass.sys) */
typedef struct _HID_MINIDRIVER_REGISTRATION {
    ULONG           Revision;
    PDRIVER_OBJECT  DriverObject;
    PUNICODE_STRING RegistryPath;
    ULONG           DeviceExtensionSize;
    BOOLEAN         DevicesArePolled;
    UCHAR           Reserved[3];
} HID_MINIDRIVER_REGISTRATION, *PHID_MINIDRIVER_REGISTRATION;

_Static_assert(offsetof(HID_MINIDRIVER_REGISTRATION, DriverObject) == 0x08, "HID reg DriverObject");
_Static_assert(offsetof(HID_MINIDRIVER_REGISTRATION, DeviceExtensionSize) == 0x18, "HID reg ExtSize");
_Static_assert(offsetof(HID_MINIDRIVER_REGISTRATION, DevicesArePolled) == 0x1C, "HID reg Polled");

typedef struct _HID_DEVICE_EXTENSION {
    PDEVICE_OBJECT PhysicalDeviceObject;
    PDEVICE_OBJECT NextDeviceObject;
    PVOID          MiniDeviceExtension;
} HID_DEVICE_EXTENSION, *PHID_DEVICE_EXTENSION;

#pragma pack(push, 1)
typedef struct _HID_DESCRIPTOR {
    UCHAR  bLength;
    UCHAR  bDescriptorType;
    USHORT bcdHID;
    UCHAR  bCountry;
    UCHAR  bNumDescriptors;
    UCHAR  bReportType;
    USHORT wReportLength;
} HID_DESCRIPTOR, *PHID_DESCRIPTOR;
#pragma pack(pop)

_Static_assert(sizeof(HID_DESCRIPTOR) == 9, "HID_DESCRIPTOR must be 9B");

typedef struct _HID_DEVICE_ATTRIBUTES {
    ULONG  Size;
    USHORT VendorID;
    USHORT ProductID;
    USHORT VersionNumber;
    USHORT Reserved[11];
} HID_DEVICE_ATTRIBUTES, *PHID_DEVICE_ATTRIBUTES;

_Static_assert(sizeof(HID_DEVICE_ATTRIBUTES) == 0x20, "HID_DEVICE_ATTRIBUTES must be 0x20");

typedef struct _HID_XFER_PACKET {
    UCHAR *reportBuffer;
    ULONG  reportBufferLen;
    UCHAR  reportId;
} HID_XFER_PACKET, *PHID_XFER_PACKET;

/* =========================================================================
 * Inline WDM / List Helpers
 * ========================================================================= */

static inline void InitializeListHead(PLIST_ENTRY head) {
    head->Flink = head;
    head->Blink = head;
}

static inline BOOLEAN IsListEmpty(const LIST_ENTRY *head) {
    return (head->Flink == head) ? TRUE : FALSE;
}

static inline void InsertTailList(PLIST_ENTRY head, PLIST_ENTRY entry) {
    PLIST_ENTRY blink = head->Blink;
    entry->Flink = head;
    entry->Blink = blink;
    blink->Flink = entry;
    head->Blink  = entry;
}

static inline PLIST_ENTRY RemoveHeadList(PLIST_ENTRY head) {
    PLIST_ENTRY entry = head->Flink;
    PLIST_ENTRY next  = entry->Flink;
    head->Flink = next;
    next->Blink = head;
    return entry;
}

static inline void RemoveEntryList(PLIST_ENTRY entry) {
    PLIST_ENTRY blink = entry->Blink;
    PLIST_ENTRY flink = entry->Flink;
    blink->Flink = flink;
    flink->Blink = blink;
}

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
    PIO_STACK_LOCATION cur = IoGetCurrentIrpStackLocation(irp);
    PIO_STACK_LOCATION nxt = IoGetNextIrpStackLocation(irp);
    nxt->MajorFunction = cur->MajorFunction;
    nxt->MinorFunction = cur->MinorFunction;
    nxt->Flags         = cur->Flags;
    nxt->Parameters    = cur->Parameters;
    nxt->FileObject    = cur->FileObject;
}

static inline void IoSetCompletionRoutine(
    PIRP irp,
    PIO_COMPLETION_ROUTINE routine,
    PVOID ctx,
    BOOLEAN onSuccess,
    BOOLEAN onError,
    BOOLEAN onCancel
) {
    PIO_STACK_LOCATION nxt = IoGetNextIrpStackLocation(irp);
    nxt->CompletionRoutine = routine;
    nxt->Context           = ctx;
    nxt->Control           = 0;
    if (onSuccess) nxt->Control |= SL_INVOKE_ON_SUCCESS;
    if (onError)   nxt->Control |= SL_INVOKE_ON_ERROR;
    if (onCancel)  nxt->Control |= SL_INVOKE_ON_CANCEL;
}

static inline void IoMarkIrpPending(PIRP irp) {
    IoGetCurrentIrpStackLocation(irp)->Control |= SL_PENDING_RETURNED;
}

static inline PDRIVER_CANCEL IoSetCancelRoutine(PIRP irp, PDRIVER_CANCEL routine) {
    return __atomic_exchange_n(&irp->CancelRoutine, routine, __ATOMIC_SEQ_CST);
}

/* =========================================================================
 * Kernel Imports (ntoskrnl.exe + hidclass.sys)
 * ========================================================================= */

__declspec(dllimport) NTSTATUS HidRegisterMinidriver(PHID_MINIDRIVER_REGISTRATION Reg);

__declspec(dllimport) void     KeInitializeSpinLock(KSPIN_LOCK *Lock);
__declspec(dllimport) KIRQL    KeAcquireSpinLockRaiseToDpc(KSPIN_LOCK *Lock);
__declspec(dllimport) void     KeReleaseSpinLock(KSPIN_LOCK *Lock, KIRQL OldIrql);
__declspec(dllimport) void     KeInitializeEvent(PKEVENT Event, ULONG Type, BOOLEAN State);
__declspec(dllimport) LONG     KeSetEvent(PKEVENT Event, LONG Increment, BOOLEAN Wait);
__declspec(dllimport) void     KeClearEvent(PKEVENT Event);
__declspec(dllimport) NTSTATUS KeWaitForSingleObject(
    PVOID Object, ULONG WaitReason, int8_t WaitMode, BOOLEAN Alertable, PLARGE_INTEGER Timeout);
__declspec(dllimport) NTSTATUS KeDelayExecutionThread(int8_t WaitMode, BOOLEAN Alertable, PLARGE_INTEGER Interval);
__declspec(dllimport) void     KeStallExecutionProcessor(ULONG MicroSeconds);
__declspec(dllimport) void     KeQuerySystemTimePrecise(PLARGE_INTEGER CurrentTime);
__declspec(dllimport) void     IofCompleteRequest(PIRP Irp, int8_t PriorityBoost);
__declspec(dllimport) NTSTATUS IofCallDriver(PDEVICE_OBJECT DeviceObject, PIRP Irp);
__declspec(dllimport) void     PoStartNextPowerIrp(PIRP Irp);
__declspec(dllimport) NTSTATUS PoCallDriver(PDEVICE_OBJECT DeviceObject, PIRP Irp);
__declspec(dllimport) void     IoReleaseCancelSpinLock(KIRQL Irql);
__declspec(dllimport) PVOID    MmMapIoSpace(PHYSICAL_ADDRESS PhysicalAddress, SIZE_T NumberOfBytes, ULONG CacheType);
__declspec(dllimport) void     MmUnmapIoSpace(PVOID BaseAddress, SIZE_T NumberOfBytes);
__declspec(dllimport) PVOID    MmGetSystemRoutineAddress(PUNICODE_STRING SystemRoutineName);
__declspec(dllimport) NTSTATUS PsCreateSystemThread(
    HANDLE *ThreadHandle, ULONG DesiredAccess, POBJECT_ATTRIBUTES ObjectAttributes,
    HANDLE ProcessHandle, PVOID ClientId, PKSTART_ROUTINE StartRoutine, PVOID StartContext);
__declspec(dllimport) NTSTATUS PsTerminateSystemThread(NTSTATUS ExitStatus);
__declspec(dllimport) NTSTATUS ObReferenceObjectByHandle(
    HANDLE Handle, ULONG DesiredAccess, PVOID ObjectType, int8_t AccessMode,
    PVOID *Object, PVOID HandleInformation);
__declspec(dllimport) void     ObfDereferenceObject(PVOID Object);
__declspec(dllimport) NTSTATUS ZwClose(HANDLE Handle);
__declspec(dllimport) NTSTATUS ZwOpenKey(HANDLE *KeyHandle, ULONG DesiredAccess, POBJECT_ATTRIBUTES ObjectAttributes);
__declspec(dllimport) NTSTATUS ZwCreateKey(
    HANDLE *KeyHandle, ULONG DesiredAccess, POBJECT_ATTRIBUTES ObjectAttributes,
    ULONG TitleIndex, PUNICODE_STRING Class, ULONG CreateOptions, ULONG *Disposition);
__declspec(dllimport) NTSTATUS ZwSetValueKey(
    HANDLE KeyHandle, PUNICODE_STRING ValueName, ULONG TitleIndex, ULONG Type, PVOID Data, ULONG DataSize);
__declspec(dllimport) void     RtlInitUnicodeString(PUNICODE_STRING Dest, const WCHAR *Src);
__declspec(dllimport) ULONG    DbgPrint(const char *Format, ...);

/* =========================================================================
 * Xiaomi 15 Pro (haotian / SM8750) Hardware Constants
 * Verified directly from live_fdt.dtb, pinctrl-sun.ko, cmd-db, RpmhDxe.efi,
 * and synaptics_tcm2.ko.
 * ========================================================================= */

/* SM8750 TLMM (qcom,sun-tlmm): base 0x0F000000, size 0x00202000;
 * Pin N registers live at base + 0x100000 + N * 0x1000. */
#define HAOTIAN_TLMM_PHYS_BASE    0x0F000000ULL
#define HAOTIAN_TLMM_SIZE         0x00202000u
#define HAOTIAN_TLMM_TILE_OFF     0x00100000u
#define HAOTIAN_TLMM_PIN_STRIDE   0x00001000u
#define TLMM_REG_CTL              0x00u
#define TLMM_REG_IO               0x04u

/* TLMM_GPIO_CFG bitfields (Qualcomm TLMM v2, verified from pinctrl-sun.ko) */
#define TLMM_PULL_NONE            (0u << 0)
#define TLMM_PULL_DOWN            (1u << 0)
#define TLMM_PULL_UP              (3u << 0)
#define TLMM_FUNC_GPIO            (0u << 2)
#define TLMM_DRV_2MA              (0u << 6)
#define TLMM_DRV_4MA              (1u << 6)
#define TLMM_DRV_6MA              (2u << 6)
#define TLMM_DRV_8MA              (3u << 6)
#define TLMM_OE                   (1u << 9)
#define TLMM_CTL_CFG_MASK         0x03FFu
#define TLMM_EGPIO_PRESENT        (1u << 11)
#define TLMM_EGPIO_ENABLE         (1u << 12) /* 1 = APPS TLMM owns pin; 0 = remote EGPIO */
#define TLMM_IO_IN_BIT            (1u << 0)
#define TLMM_IO_OUT_BIT           (1u << 1)

/* Touch GPIO pin numbers (verified from live_fdt.dtb & pinctrl-sun.ko) */
#define PIN_SPI_MISO              32u  /* qup1_se0_l0 */
#define PIN_SPI_MOSI              33u  /* qup1_se0_l1 */
#define PIN_SPI_SCLK              34u  /* qup1_se0_l2 */
#define PIN_SPI_CS                35u  /* qup1_se0_l3 */
#define PIN_TOUCH_AVDD_EN         114u /* 0x72: touch_avdd_vreg active-high */
#define PIN_TOUCH_RESET           161u /* 0xA1: active-low reset */
#define PIN_TOUCH_ATTN            162u /* 0xA2: active-low ATTN/IRQ */

/* SM8750 APPS RSC DRV2 (16500000.rsc/drv@2 -> 0x16520000, verified in RpmhDxe.efi) */
#define HAOTIAN_RSC_DRV2_PHYS     0x16520000ULL
#define HAOTIAN_RSC_DRV2_SIZE     0x00010000u
#define RSC_DRV_IRQ_ENABLE        0x0D00u
#define RSC_DRV_IRQ_STATUS        0x0D04u
#define RSC_DRV_IRQ_CLEAR         0x0D08u
#define RSC_TCS_DISTANCE          0x02A0u
#define RSC_ACTIVE_TCS_ID         3u    /* channel@0: wake=0..2, active=3..4 */
#define RSC_TCS_WAIT_CMPL(t)      (0x0D20u + (t) * RSC_TCS_DISTANCE)
#define RSC_TCS_CONTROL(t)        (0x0D24u + (t) * RSC_TCS_DISTANCE)
#define RSC_TCS_STATUS(t)         (0x0D28u + (t) * RSC_TCS_DISTANCE)
#define RSC_TCS_CMD_ENABLE(t)     (0x0D2Cu + (t) * RSC_TCS_DISTANCE)
#define RSC_TCS_CMD_MSGID(t, c)   (0x0D34u + (t) * RSC_TCS_DISTANCE + (c) * 0x18u)
#define RSC_TCS_CMD_ADDR(t, c)    (0x0D38u + (t) * RSC_TCS_DISTANCE + (c) * 0x18u)
#define RSC_TCS_CMD_DATA(t, c)    (0x0D3Cu + (t) * RSC_TCS_DISTANCE + (c) * 0x18u)

#define RSC_CTL_AMC_MODE_EN       (1u << 16)
#define RSC_CTL_AMC_MODE_TRIGGER  (1u << 24)
#define RSC_MSGID_WRITE_RESP_8B   0x00010108u

/* RPMh VRM address for pm_humu_l12 (IOVDD 1.8V), verified from /sys/kernel/debug/cmd-db */
#define VRM_ADDR_LDOB12_VOLT      0x00040B00u /* mV (1800) */
#define VRM_ADDR_LDOB12_EN        0x00040B04u /* 1 = enable */
#define VRM_ADDR_LDOB12_MODE      0x00040B08u /* 7 = PMIC5 HPM/NPM */

/* Synaptics TouchComm v1 (S3910P) protocol constants */
#define TCM_V1_MARKER             0xA5u
#define TCM_V1_END_MARKER         0x5Au
#define TCM_STATUS_IDLE           0x00u
#define TCM_STATUS_OK             0x01u
#define TCM_STATUS_CONTINUED_READ 0x03u
#define TCM_REPORT_IDENTIFY       0x10u
#define TCM_REPORT_TOUCH          0x11u
#define TCM_REPORT_RAW_THP        0xC0u

#define TCM_CMD_IDENTIFY                  0x02u
#define TCM_CMD_RESET                     0x04u
#define TCM_CMD_ENABLE_REPORT             0x05u
#define TCM_CMD_DISABLE_REPORT            0x06u
#define TCM_CMD_RUN_APPLICATION_FW        0x14u
#define TCM_CMD_GET_APPLICATION_INFO      0x20u
#define TCM_CMD_SET_DYNAMIC_CONFIG        0x24u
#define TCM_CMD_GET_TOUCH_REPORT_CONFIG   0x25u
#define TCM_CMD_ENTER_DEEP_SLEEP          0x2Cu
#define TCM_CMD_EXIT_DEEP_SLEEP           0x2Du

/* Dynamic config IDs (verified in syna_dev_enter_normal_sensing) */
#define TCM_DC_ENABLE_WAKEUP_GESTURE_MODE 0x09u

#define TCM_MODE_APPLICATION      0x01u

/* TCM Touch Report Entity Codes (verified in syna_tcm_parse_touch_report) */
#define TOUCH_END                     0x00u
#define TOUCH_FOREACH_ACTIVE_OBJECT   0x01u
#define TOUCH_FOREACH_OBJECT          0x02u
#define TOUCH_FOREACH_END             0x03u
#define TOUCH_PAD_TO_NEXT_BYTE        0x04u
#define TOUCH_OBJECT_N_INDEX          0x06u
#define TOUCH_OBJECT_N_CLASSIFICATION 0x07u
#define TOUCH_OBJECT_N_X_POSITION     0x08u
#define TOUCH_OBJECT_N_Y_POSITION     0x09u
#define TOUCH_NUM_OF_ACTIVE_OBJECTS   0x18u

/* Display & Multi-Touch Geometry (verified from live_fdt.dtb & /sys/.../info) */
#define HAOTIAN_MAX_X             1439u
#define HAOTIAN_MAX_Y             3199u
#define HAOTIAN_MAX_CONTACTS      10u

/* HID Report IDs */
#define REPORTID_TOUCH            0x01u
#define REPORTID_MAX_COUNT        0x02u
#define REPORTID_THQA_CERT        0x03u

#pragma pack(push, 1)
typedef struct _HID_TOUCH_CONTACT {
    UCHAR  Flags;     /* bit 0 = Tip Switch, bit 1 = In Range */
    UCHAR  ContactId; /* 0..9 */
    USHORT X;         /* 0..1439 */
    USHORT Y;         /* 0..3199 */
} HID_TOUCH_CONTACT;

typedef struct _HID_TOUCH_REPORT {
    UCHAR             ReportId;
    HID_TOUCH_CONTACT Contacts[HAOTIAN_MAX_CONTACTS];
    USHORT            ScanTime;
    UCHAR             ContactCount;
} HID_TOUCH_REPORT;
#pragma pack(pop)

_Static_assert(sizeof(HID_TOUCH_CONTACT) == 6, "HID_TOUCH_CONTACT must be 6B");
_Static_assert(sizeof(HID_TOUCH_REPORT) == 64, "HID_TOUCH_REPORT must be 64B");

typedef struct _TOUCH_SLOT_STATE {
    BOOLEAN Active;
    USHORT  X;
    USHORT  Y;
} TOUCH_SLOT_STATE;

#define REPORT_QUEUE_DEPTH 16u
#define TCM_MAX_CONFIG_LEN 128u
#define TCM_MAX_PACKET_LEN 512u

typedef struct _HAOTIAN_TOUCH_EXT {
    PDEVICE_OBJECT   Fdo;
    PDEVICE_OBJECT   NextDevice;

    /* Mapped hardware regions */
    volatile uint8_t *TlmmBase;
    ULONG             TlmmSize;
    volatile uint8_t *RscBase;
    ULONG             RscSize;

    /* Worker thread lifecycle */
    PVOID            WorkerThreadObj;
    KEVENT           StopEvent;
    volatile LONG    Stopping;

    /* HID read IRP queue + buffered report ring */
    KSPIN_LOCK       QueueLock;
    LIST_ENTRY       PendingReadIrps;
    HID_TOUCH_REPORT ReportRing[REPORT_QUEUE_DEPTH];
    ULONG            RingHead;
    ULONG            RingTail;
    ULONG            RingCount;

    /* Synaptics TCM v1 controller state */
    UCHAR            TcmFwMode;
    BOOLEAN          TcmCrcChecked;
    BOOLEAN          TcmHasCrc;
    ULONG            TcmBuildId;
    USHORT           MaxX;
    USHORT           MaxY;
    ULONG            TouchConfigLen;
    UCHAR            TouchConfig[TCM_MAX_CONFIG_LEN];
    TOUCH_SLOT_STATE PrevSlots[HAOTIAN_MAX_CONTACTS];

    /* Scratch SPI buffers (owned exclusively by worker thread) */
    UCHAR            SpiTxBuf[TCM_MAX_PACKET_LEN + 16];
    UCHAR            SpiRxBuf[TCM_MAX_PACKET_LEN + 16];

    /* Telemetry counters written to registry Debug key */
    ULONG            InitStage;
    ULONG            RpmhStatus;
    ULONG            IdentifyOk;
    ULONG            AppInfoOk;
    ULONG            ExitSleepOk;
    ULONG            DynCfgOk;
    ULONG            TouchReportCount;
    ULONG            IrpCompletedCount;
    ULONG            LastX;
    ULONG            LastY;
    ULONG            LastContacts;
    ULONG            Gpio32CtlInit;
    ULONG            AttnLevelInit;
    ULONG            FirstSpiHdr;
    ULONG            ContSpiHdr;
    ULONG            TouchConfig0;
    ULONG            TouchConfig1;
    ULONG            TouchConfig2;
    ULONG            TouchConfig3;
    ULONG            LastCmdFail;
    ULONG            RawAttnCount;
    ULONG            RawTouchPktCount;
    ULONG            LastReportHdr;
    ULONG            RawTouch0;
    ULONG            RawTouch1;
    volatile LONG    ReadIrpCount;
    volatile LONG    FeatureIrpCount;
    volatile LONG    LastFeatureId;
    volatile LONG    IoctlMask;
} HAOTIAN_TOUCH_EXT, *PHAOTIAN_TOUCH_EXT;

static inline PHAOTIAN_TOUCH_EXT GetTouchExt(PDEVICE_OBJECT devObj) {
    PHID_DEVICE_EXTENSION hidExt = (PHID_DEVICE_EXTENSION)devObj->DeviceExtension;
    return (PHAOTIAN_TOUCH_EXT)hidExt->MiniDeviceExtension;
}

#endif /* HAOTIANTOUCH_H */
