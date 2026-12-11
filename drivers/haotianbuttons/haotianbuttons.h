#ifndef HAOTIANBUTTONS_H
#define HAOTIANBUTTONS_H

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>

/* =========================================================================
 * Windows 11 ARM64 WDM / HIDCLASS ABI Definitions
 * Exact struct layouts verified against device hidclass.sys (26100/26300).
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
#define STATUS_INVALID_PARAMETER        ((NTSTATUS)0xC000000DL)
#define STATUS_INVALID_DEVICE_REQUEST   ((NTSTATUS)0xC0000010L)
#define STATUS_BUFFER_TOO_SMALL         ((NTSTATUS)0xC0000023L)
#define STATUS_DEVICE_NOT_CONNECTED     ((NTSTATUS)0xC000009DL)
#define STATUS_NOT_SUPPORTED            ((NTSTATUS)0xC00000BBL)
#define STATUS_CANCELLED                ((NTSTATUS)0xC0000120L)

#define IO_NO_INCREMENT 0

#define IRP_MJ_CREATE                   0x00
#define IRP_MJ_CLOSE                    0x02
#define IRP_MJ_DEVICE_CONTROL           0x0E
#define IRP_MJ_INTERNAL_DEVICE_CONTROL  0x0F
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

#define IRP_MN_WAIT_WAKE                0x00
#define IRP_MN_SET_POWER                0x02
#define IRP_MN_QUERY_POWER              0x03
#define ES_SYSTEM_REQUIRED              0x00000001u
#define ES_DISPLAY_REQUIRED             0x00000002u

#define SL_PENDING_RETURNED             0x01
#define SL_INVOKE_ON_CANCEL             0x20
#define SL_INVOKE_ON_SUCCESS            0x40
#define SL_INVOKE_ON_ERROR              0x80

#define DO_DEVICE_INITIALIZING          0x00000080

/* HIDCLASS IOCTLs */
#define IOCTL_HID_GET_DEVICE_DESCRIPTOR 0x000B0003u
#define IOCTL_HID_GET_REPORT_DESCRIPTOR 0x000B0007u
#define IOCTL_HID_READ_REPORT           0x000B000Bu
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

#define MmNonCached                     0
#define NotificationEvent               0
#define SynchronizationEvent            1
#define Executive                       0
#define KernelMode                      0

#define OBJ_CASE_INSENSITIVE            0x00000040u
#define OBJ_KERNEL_HANDLE               0x00000200u
#define KEY_ALL_ACCESS                  0x000F003Fu
#define REG_OPTION_NON_VOLATILE         0x00000000u
#define REG_DWORD                       4u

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

_Static_assert(offsetof(IRP, Tail.Overlay.ListEntry) == 0xA8, "IRP.ListEntry");
_Static_assert(offsetof(IRP, Tail.Overlay.CurrentStackLocation) == 0xB8, "IRP.CurrentStackLocation");

typedef struct _HID_MINIDRIVER_REGISTRATION {
    ULONG           Revision;
    PDRIVER_OBJECT  DriverObject;
    PUNICODE_STRING RegistryPath;
    ULONG           DeviceExtensionSize;
    BOOLEAN         DevicesArePolled;
    UCHAR           Reserved[3];
} HID_MINIDRIVER_REGISTRATION, *PHID_MINIDRIVER_REGISTRATION;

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

typedef struct _HID_BTN_REPORT {
    UCHAR ReportId;
    UCHAR Mask;
} HID_BTN_REPORT, *PHID_BTN_REPORT;
#pragma pack(pop)

_Static_assert(sizeof(HID_DESCRIPTOR) == 9, "HID_DESCRIPTOR size");
_Static_assert(sizeof(HID_BTN_REPORT) == 2, "HID_BTN_REPORT size");

typedef struct _HID_DEVICE_ATTRIBUTES {
    ULONG  Size;
    USHORT VendorID;
    USHORT ProductID;
    USHORT VersionNumber;
    USHORT Reserved[11];
} HID_DEVICE_ATTRIBUTES, *PHID_DEVICE_ATTRIBUTES;

typedef struct _HID_XFER_PACKET {
    UCHAR *reportBuffer;
    ULONG  reportBufferLen;
    UCHAR  reportId;
} HID_XFER_PACKET, *PHID_XFER_PACKET;

static inline void InitializeListHead(PLIST_ENTRY h) { h->Flink = h; h->Blink = h; }
static inline BOOLEAN IsListEmpty(const LIST_ENTRY *h) { return (h->Flink == h) ? TRUE : FALSE; }
static inline void InsertTailList(PLIST_ENTRY h, PLIST_ENTRY e) {
    PLIST_ENTRY b = h->Blink;
    e->Flink = h; e->Blink = b; b->Flink = e; h->Blink = e;
}
static inline PLIST_ENTRY RemoveHeadList(PLIST_ENTRY h) {
    PLIST_ENTRY e = h->Flink; PLIST_ENTRY n = e->Flink;
    h->Flink = n; n->Blink = h; return e;
}
static inline void RemoveEntryList(PLIST_ENTRY e) {
    PLIST_ENTRY b = e->Blink; PLIST_ENTRY f = e->Flink;
    b->Flink = f; f->Blink = b;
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
static inline void IoMarkIrpPending(PIRP irp) {
    IoGetCurrentIrpStackLocation(irp)->Control |= SL_PENDING_RETURNED;
}
static inline PDRIVER_CANCEL IoSetCancelRoutine(PIRP irp, PDRIVER_CANCEL r) {
    return __atomic_exchange_n(&irp->CancelRoutine, r, __ATOMIC_SEQ_CST);
}

/* Kernel & HIDCLASS imports */
__declspec(dllimport) NTSTATUS HidRegisterMinidriver(PHID_MINIDRIVER_REGISTRATION Reg);
__declspec(dllimport) void     KeInitializeSpinLock(KSPIN_LOCK *Lock);
__declspec(dllimport) KIRQL    KeAcquireSpinLockRaiseToDpc(KSPIN_LOCK *Lock);
__declspec(dllimport) void     KeReleaseSpinLock(KSPIN_LOCK *Lock, KIRQL OldIrql);
__declspec(dllimport) void     KeInitializeEvent(PKEVENT Event, ULONG Type, BOOLEAN State);
__declspec(dllimport) LONG     KeSetEvent(PKEVENT Event, LONG Increment, BOOLEAN Wait);
__declspec(dllimport) NTSTATUS KeWaitForSingleObject(
    PVOID Object, ULONG WaitReason, int8_t WaitMode, BOOLEAN Alertable, PLARGE_INTEGER Timeout);
__declspec(dllimport) void     KeStallExecutionProcessor(ULONG MicroSeconds);
__declspec(dllimport) void     IofCompleteRequest(PIRP Irp, int8_t PriorityBoost);
__declspec(dllimport) NTSTATUS IofCallDriver(PDEVICE_OBJECT DeviceObject, PIRP Irp);
__declspec(dllimport) void     PoStartNextPowerIrp(PIRP Irp);
__declspec(dllimport) NTSTATUS PoCallDriver(PDEVICE_OBJECT DeviceObject, PIRP Irp);
__declspec(dllimport) void     PoSetSystemState(ULONG Flags);
__declspec(dllimport) void     IoReleaseCancelSpinLock(KIRQL Irql);
__declspec(dllimport) PVOID    MmMapIoSpace(PHYSICAL_ADDRESS PhysicalAddress, SIZE_T NumberOfBytes, ULONG CacheType);
__declspec(dllimport) void     MmUnmapIoSpace(PVOID BaseAddress, SIZE_T NumberOfBytes);
__declspec(dllimport) NTSTATUS PsCreateSystemThread(
    HANDLE *ThreadHandle, ULONG DesiredAccess, POBJECT_ATTRIBUTES ObjectAttributes,
    HANDLE ProcessHandle, PVOID ClientId, PKSTART_ROUTINE StartRoutine, PVOID StartContext);
__declspec(dllimport) NTSTATUS PsTerminateSystemThread(NTSTATUS ExitStatus);
__declspec(dllimport) NTSTATUS ObReferenceObjectByHandle(
    HANDLE Handle, ULONG DesiredAccess, PVOID ObjectType, int8_t AccessMode,
    PVOID *Object, PVOID HandleInformation);
__declspec(dllimport) void     ObfDereferenceObject(PVOID Object);
__declspec(dllimport) NTSTATUS ZwClose(HANDLE Handle);
__declspec(dllimport) NTSTATUS ZwCreateKey(
    HANDLE *KeyHandle, ULONG DesiredAccess, POBJECT_ATTRIBUTES ObjectAttributes,
    ULONG TitleIndex, PUNICODE_STRING Class, ULONG CreateOptions, ULONG *Disposition);
__declspec(dllimport) NTSTATUS ZwSetValueKey(
    HANDLE KeyHandle, PUNICODE_STRING ValueName, ULONG TitleIndex, ULONG Type, PVOID Data, ULONG DataSize);
__declspec(dllimport) void     RtlInitUnicodeString(PUNICODE_STRING Dest, const WCHAR *Src);

/* =========================================================================
 * SM8750 (Xiaomi 15 Pro / haotian) SPMI0 PMIC Arbiter v7 Hardware Constants
 * Verified directly from haotian.dts (qcom,spmi@c42d000) and SPMIDxe.efi:
 *   - core   = 0x0C400000 (size 0x3000): APID->PPID table at core + 0x2000 + 4*apid
 *   - obsrvr = 0x0C440000 (size 0x8000 for EE=0): 32-byte slot per APID (apid << 5)
 *       +0x00 CMD, +0x08 STATUS, +0x18 RDATA0
 *   - Power (kpdpwr) & Vol- (resin): PMK8550 SID 0, pon_hlos@1300 -> PPID 0x013
 *       INT_RT_STS (0x10): bit 7 = kpdpwr (Power), bit 6 = resin (Vol-)
 *   - Vol+ (gpio6): PM8550 SID 1, gpio6@8D00 -> PPID 0x18D
 *       INT_RT_STS (0x10): bit 0 = input level (active-low with pull-up)
 * ========================================================================= */
#define SPMI0_CORE_PHYS          0x0C400000ULL
#define SPMI0_CORE_SIZE          0x00003000u
#define SPMI0_OBSRVR_PHYS        0x0C440000ULL
#define SPMI0_OBSRVR_EE0_SIZE    0x00008000u
#define SPMI0_APID_TABLE_OFF     0x00002000u
#define SPMI0_MAX_APIDS          1024u

#define SPMI_OBSRVR_STRIDE       0x20u
#define SPMI_REG_CMD             0x00u
#define SPMI_REG_STATUS          0x08u
#define SPMI_REG_RDATA0          0x18u
#define SPMI_CMD_EXT_READL       1u

#define SPMI_PPID_PON_HLOS       0x013u /* PMK8550 SID 0, PID 0x13 (pon_hlos@1300) */
#define SPMI_PPID_PM8550_GPIO6   0x18Du /* PM8550  SID 1, PID 0x8D (gpio6@8d00) */
#define SPMI_PERIPH_INT_RT_STS   0x10u

#define PON_RT_KPDPWR_BIT        0x80u  /* Bit 7: Power button pressed */
#define PON_RT_RESIN_BIT         0x40u  /* Bit 6: Volume Down pressed */
#define GPIO_RT_LEVEL_BIT        0x01u  /* Bit 0: Volume Up active-low (0 = pressed) */

#define REPORTID_POWER           1u
#define REPORTID_VOLUME          2u
#define BTN_QUEUE_DEPTH          16u
#define INVALID_APID             0xFFFFFFFFu

typedef struct _HAOTIAN_BTN_EXT {
    PDEVICE_OBJECT     Fdo;
    PDEVICE_OBJECT     NextDevice;

    volatile uint8_t  *SpmiCoreVa;
    volatile uint8_t  *SpmiObsrvrVa;
    ULONG              PonApid;
    ULONG              VolUpApid;

    KSPIN_LOCK         QueueLock;
    LIST_ENTRY         PendingReadIrps;
    PIRP               PendingWakeIrp;
    HID_BTN_REPORT     ReportRing[BTN_QUEUE_DEPTH];
    ULONG              RingHead;
    ULONG              RingTail;
    ULONG              RingCount;

    KEVENT             StopEvent;
    HANDLE             ThreadHandle;
    PVOID              ThreadObj;
    volatile LONG      Stopping;

    UCHAR              LastPowerMask;
    UCHAR              LastVolMask;
    ULONG              DevicePowerState;
    ULONG              PowerIrpCount;
    ULONG              WaitWakeCount;
    ULONG              WakeDoneCount;
    ULONG              ReportDelivered;
    ULONG              ReportQueued;
    ULONG              PressCount;
} HAOTIAN_BTN_EXT, *PHAOTIAN_BTN_EXT;

#endif /* HAOTIANBUTTONS_H */
