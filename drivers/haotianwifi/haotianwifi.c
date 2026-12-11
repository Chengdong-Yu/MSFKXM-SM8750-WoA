/* SPDX-License-Identifier: BSD-2-Clause-Patent
 *
 * haotianwifi.c - Windows 11 ARM64 NDIS 6.30 Native 802.11 Miniport Driver
 * for Qualcomm FastConnect 7900 / Peach v2 (WCN7861, PCI\VEN_17CB&DEV_110E)
 * on Xiaomi 15 Pro (haotian / SM8750-AB).
 */
#include "haotianwifi.h"

static NDIS_HANDLE g_MiniportDriverHandle = NULL;

/* =========================================================================
 * Freestanding Memory & Timing Utilities
 * ========================================================================= */
void WifiMemZero(void *dst, SIZE_T len) {
    volatile UCHAR *p = (volatile UCHAR *)dst;
    for (SIZE_T i = 0; i < len; i++) p[i] = 0;
}

void WifiMemCopy(void *dst, const void *src, SIZE_T len) {
    UCHAR *d = (UCHAR *)dst;
    const UCHAR *s = (const UCHAR *)src;
    for (SIZE_T i = 0; i < len; i++) d[i] = s[i];
}

int WifiMemCmp(const void *a, const void *b, SIZE_T len) {
    const UCHAR *pa = (const UCHAR *)a;
    const UCHAR *pb = (const UCHAR *)b;
    for (SIZE_T i = 0; i < len; i++) {
        if (pa[i] != pb[i]) return (int)pa[i] - (int)pb[i];
    }
    return 0;
}

void WifiSleepMs(ULONG ms) {
    LARGE_INTEGER interval;
    interval.QuadPart = -((LONGLONG)ms * 10000LL);
    KeDelayExecutionThread(KernelMode, FALSE, &interval);
}

/* =========================================================================
 * Registry Telemetry (HKLM\SYSTEM\CurrentControlSet\Services\haotianwifi\Debug)
 * ========================================================================= */
void WifiWriteDebugDword(const WCHAR *name, ULONG val) {
    UNICODE_STRING keyPath, valStr;
    OBJECT_ATTRIBUTES oa;
    HANDLE hKey = NULL;
    ULONG disp = 0;
    static const WCHAR kPath[] =
        L"\\Registry\\Machine\\SYSTEM\\CurrentControlSet\\Services\\haotianwifi\\Debug";

    RtlInitUnicodeString(&keyPath, kPath);
    WifiMemZero(&oa, sizeof(oa));
    oa.Length     = sizeof(oa);
    oa.ObjectName = &keyPath;
    oa.Attributes = OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE;
    if (!NT_SUCCESS(ZwCreateKey(&hKey, KEY_ALL_ACCESS, &oa, 0, NULL,
                                REG_OPTION_NON_VOLATILE, &disp))) {
        return;
    }
    RtlInitUnicodeString(&valStr, name);
    ZwSetValueKey(hKey, &valStr, 0, REG_DWORD, &val, sizeof(val));
    ZwFlushKey(hKey);
    ZwClose(hKey);
}

void WifiFlushTelemetry(PHAOTIAN_WIFI_ADAPTER ad) {
    WifiWriteDebugDword(L"InitStage",       ad->InitStage);
    WifiWriteDebugDword(L"PciVenDev",       ad->PciVenDev);
    WifiWriteDebugDword(L"PciCmdBefore",    ad->PciCmdBefore);
    WifiWriteDebugDword(L"PciCmdAfter",     ad->PciCmdAfter);
    WifiWriteDebugDword(L"Bar0PhysLo",      (ULONG)ad->Bar0Phys.u.LowPart);
    WifiWriteDebugDword(L"Bar0Len",         ad->Bar0Len);
    WifiWriteDebugDword(L"SocHwVer",        ad->SocHwVer);
    WifiWriteDebugDword(L"PreResetMhiVer",  ad->PreResetMhiVer);
    WifiWriteDebugDword(L"SwResetDone",     ad->SwResetDone);
    WifiWriteDebugDword(L"MhiRegLen",       ad->MhiRegLen);
    WifiWriteDebugDword(L"MhiVer",          ad->MhiVer);
    WifiWriteDebugDword(L"BhiOff",          ad->BhiOff);
    WifiWriteDebugDword(L"BhieOff",         ad->BhieOff);
    WifiWriteDebugDword(L"ChdbOff",         ad->ChdbOff);
    WifiWriteDebugDword(L"ErdbOff",         ad->ErdbOff);
    WifiWriteDebugDword(L"MhiCtrl",         ad->MhiCtrl);
    WifiWriteDebugDword(L"MhiStatus",       ad->MhiStatus);
    WifiWriteDebugDword(L"RawBar0_100",     ad->RawBar0_100);
    WifiWriteDebugDword(L"RawBar0_108",     ad->RawBar0_108);
    WifiWriteDebugDword(L"MhiExecEnv",      ad->MhiExecEnv);
    WifiWriteDebugDword(L"BhiStatus",       ad->BhiStatus);
    WifiWriteDebugDword(L"BhiErrCode",      ad->BhiErrCode);
    WifiWriteDebugDword(L"BhiErrDbg1",      ad->BhiErrDbg1);
    WifiWriteDebugDword(L"BhiErrDbg2",      ad->BhiErrDbg2);
    WifiWriteDebugDword(L"BhiErrDbg3",      ad->BhiErrDbg3);
    WifiWriteDebugDword(L"PostBhiVenDev",   ad->PostBhiVenDev);
    WifiWriteDebugDword(L"AmssFwLen",       ad->AmssFwLen);
    WifiWriteDebugDword(L"AmssFwPaLo",      ad->AmssFwPaLo);
    WifiWriteDebugDword(L"AmssFwPaHi",      ad->AmssFwPaHi);
    WifiWriteDebugDword(L"BhieStatus",      ad->BhieStatus);
    WifiWriteDebugDword(L"MhiMissionReady", ad->MhiMissionReady);
    WifiWriteDebugDword(L"MhiM1WakeCnt",    ad->MhiM1WakeCnt);
    WifiWriteDebugDword(L"QmiState",        ad->QmiState);
    WifiWriteDebugDword(L"QmiChipId",       ad->QmiChipId);
    WifiWriteDebugDword(L"QmiBoardId",      ad->QmiBoardId);
    WifiWriteDebugDword(L"QmiFwVer",        ad->QmiFwVer);
    WifiWriteDebugDword(L"QmiFwCapsLo",     ad->QmiFwCapsLo);
    WifiWriteDebugDword(L"QmiErrStage",     ad->QmiErrStage);
    WifiWriteDebugDword(L"QmiLastErr",      ad->QmiLastErr);
    WifiWriteDebugDword(L"OlCprCount",      ad->OlCprCount);
    WifiWriteDebugDword(L"TmeResult",       ad->TmeResult);
    WifiWriteDebugDword(L"CeReady",         ad->CeReady);
    WifiWriteDebugDword(L"HtcReady",        ad->HtcReady);
    WifiWriteDebugDword(L"WmiReady",        ad->WmiReady);
    WifiWriteDebugDword(L"IrqCount",        ad->IrqCount);
    WifiWriteDebugDword(L"ScanCount",       ad->ScanCount);
    WifiWriteDebugDword(L"BssCount",        ad->BssCount);
    WifiWriteDebugDword(L"ConnectState",    ad->ConnectState);
    WifiWriteDebugDword(L"OidTotalCount",   ad->OidTotalCount);
    WifiWriteDebugDword(L"OidDot11Count",   ad->OidDot11Count);
    WifiWriteDebugDword(L"OidLastDot11",    ad->OidLastDot11);
    WifiWriteDebugDword(L"OidLastFail",     ad->OidLastFail);
    WifiWriteDebugDword(L"OidLastFailType", ad->OidLastFailType);
    WifiWriteDebugDword(L"TxOk",            (ULONG)ad->TxOk);
    WifiWriteDebugDword(L"RxOk",            (ULONG)ad->RxOk);
}

/* =========================================================================
 * Supported OIDs & Static Native 802.11 Capabilities
 * ========================================================================= */
static NDIS_OID g_SupportedOids[] = {
    OID_GEN_SUPPORTED_LIST,
    OID_GEN_HARDWARE_STATUS,
    OID_GEN_MEDIA_SUPPORTED,
    OID_GEN_MEDIA_IN_USE,
    OID_GEN_MAXIMUM_LOOKAHEAD,
    OID_GEN_MAXIMUM_FRAME_SIZE,
    OID_GEN_LINK_SPEED,
    OID_GEN_TRANSMIT_BUFFER_SPACE,
    OID_GEN_RECEIVE_BUFFER_SPACE,
    OID_GEN_TRANSMIT_BLOCK_SIZE,
    OID_GEN_RECEIVE_BLOCK_SIZE,
    OID_GEN_VENDOR_ID,
    OID_GEN_VENDOR_DESCRIPTION,
    OID_GEN_CURRENT_PACKET_FILTER,
    OID_GEN_CURRENT_LOOKAHEAD,
    OID_GEN_DRIVER_VERSION,
    OID_GEN_MAXIMUM_TOTAL_SIZE,
    OID_GEN_MAC_OPTIONS,
    OID_GEN_MEDIA_CONNECT_STATUS,
    OID_GEN_MAXIMUM_SEND_PACKETS,
    OID_GEN_VENDOR_DRIVER_VERSION,
    OID_GEN_PHYSICAL_MEDIUM,
    0x00010117u, /* OID_GEN_SUPPORTED_GUIDS */
    OID_GEN_STATISTICS,
    OID_GEN_XMIT_OK,
    OID_GEN_RCV_OK,
    OID_GEN_XMIT_ERROR,
    OID_GEN_RCV_ERROR,
    OID_GEN_RCV_NO_BUFFER,
    OID_GEN_LINK_STATE,
    OID_GEN_INTERRUPT_MODERATION,
    OID_PNP_CAPABILITIES,
    OID_PNP_SET_POWER,
    OID_PNP_QUERY_POWER,
    OID_802_3_PERMANENT_ADDRESS,
    OID_802_3_CURRENT_ADDRESS,
    OID_802_3_MULTICAST_LIST,
    OID_802_3_MAXIMUM_LIST_SIZE,
    OID_DOT11_MPDU_MAX_LENGTH,
    OID_DOT11_OPERATION_MODE_CAPABILITY,
    OID_DOT11_CURRENT_OPERATION_MODE,
    OID_DOT11_CURRENT_PACKET_FILTER,
    OID_DOT11_SCAN_REQUEST,
    OID_DOT11_CURRENT_PHY_TYPE,
    OID_DOT11_RESET_REQUEST,
    OID_DOT11_NIC_POWER_STATE,
    0x0D010312u, /* OID_DOT11_OPTIONAL_CAPABILITY */
    0x0D010313u, /* OID_DOT11_CURRENT_OPTIONAL_CAPABILITY */
    OID_DOT11_STATION_ID,
    0x0D010315u, /* OID_DOT11_MEDIUM_OCCUPANCY_LIMIT */
    0x0D010316u, /* OID_DOT11_CF_POLLABLE */
    0x0D010319u, /* OID_DOT11_POWER_MGMT_MODE */
    OID_DOT11_OPERATIONAL_RATE_SET,
    OID_DOT11_BEACON_PERIOD,
    OID_DOT11_MAC_ADDRESS,
    OID_DOT11_RTS_THRESHOLD,
    OID_DOT11_FRAGMENTATION_THRESHOLD,
    OID_DOT11_SUPPORTED_PHY_TYPES,
    OID_DOT11_CURRENT_REG_DOMAIN,
    OID_DOT11_CURRENT_CHANNEL,
    OID_DOT11_SUPPORTED_DATA_RATES_VALUE,
    OID_DOT11_CURRENT_FREQUENCY,
    OID_DOT11_FREQUENCY_BANDS_SUPPORTED,
    OID_DOT11_COUNTRY_STRING,
    OID_DOT11_AUTO_CONFIG_ENABLED,
    OID_DOT11_ENUM_BSS_LIST,
    OID_DOT11_FLUSH_BSS_LIST,
    OID_DOT11_POWER_MGMT_REQUEST,
    OID_DOT11_DESIRED_SSID_LIST,
    OID_DOT11_EXCLUDED_MAC_ADDRESS_LIST,
    OID_DOT11_DESIRED_BSSID_LIST,
    OID_DOT11_DESIRED_BSS_TYPE,
    OID_DOT11_PMKID_LIST,
    OID_DOT11_CONNECT_REQUEST,
    OID_DOT11_EXCLUDE_UNENCRYPTED,
    OID_DOT11_STATISTICS,
    OID_DOT11_PRIVACY_EXEMPTION_LIST,
    OID_DOT11_ENABLED_AUTHENTICATION_ALGORITHM,
    OID_DOT11_SUPPORTED_UNICAST_ALGORITHM_PAIR,
    OID_DOT11_ENABLED_UNICAST_CIPHER_ALGORITHM,
    OID_DOT11_SUPPORTED_MULTICAST_ALGORITHM_PAIR,
    OID_DOT11_ENABLED_MULTICAST_CIPHER_ALGORITHM,
    OID_DOT11_CIPHER_DEFAULT_KEY_ID,
    OID_DOT11_CIPHER_DEFAULT_KEY,
    OID_DOT11_CIPHER_KEY_MAPPING_KEY,
    OID_DOT11_ENUM_ASSOCIATION_INFO,
    OID_DOT11_DISCONNECT_REQUEST,
    OID_DOT11_UNICAST_USE_GROUP_ENABLED,
    OID_DOT11_HARDWARE_PHY_STATE,
    OID_DOT11_DESIRED_PHY_LIST,
    OID_DOT11_CURRENT_PHY_ID,
    OID_DOT11_MEDIA_STREAMING_ENABLED,
    OID_DOT11_UNREACHABLE_DETECTION_THRESHOLD,
    OID_DOT11_ACTIVE_PHY_LIST,
    OID_DOT11_EXTSTA_CAPABILITY,
    OID_DOT11_DATA_RATE_MAPPING_TABLE,
    OID_DOT11_SUPPORTED_COUNTRY_OR_REGION_STRING,
    OID_DOT11_DESIRED_COUNTRY_OR_REGION_STRING,
    OID_DOT11_PORT_STATE_NOTIFICATION,
    OID_DOT11_SAFE_MODE_ENABLED,
    OID_DOT11_HIDDEN_NETWORK_ENABLED,
    OID_DOT11_ASSOCIATION_PARAMS,
};

static DOT11_AUTH_CIPHER_PAIR g_UcastPairs[] = {
    { DOT11_AUTH_ALGO_80211_OPEN, DOT11_CIPHER_ALGO_NONE },
    { DOT11_AUTH_ALGO_RSNA_PSK,   DOT11_CIPHER_ALGO_CCMP },
    { DOT11_AUTH_ALGO_RSNA,       DOT11_CIPHER_ALGO_CCMP },
    { DOT11_AUTH_ALGO_WPA3_SAE,   DOT11_CIPHER_ALGO_CCMP },
    { DOT11_AUTH_ALGO_WPA3_SAE,   DOT11_CIPHER_ALGO_GCMP_256 },
    { DOT11_AUTH_ALGO_WPA_PSK,    DOT11_CIPHER_ALGO_TKIP },
    { DOT11_AUTH_ALGO_WPA_PSK,    DOT11_CIPHER_ALGO_CCMP },
};

static DOT11_AUTH_CIPHER_PAIR g_McastPairs[] = {
    { DOT11_AUTH_ALGO_80211_OPEN, DOT11_CIPHER_ALGO_NONE },
    { DOT11_AUTH_ALGO_RSNA_PSK,   DOT11_CIPHER_ALGO_CCMP },
    { DOT11_AUTH_ALGO_RSNA_PSK,   DOT11_CIPHER_ALGO_TKIP },
    { DOT11_AUTH_ALGO_RSNA,       DOT11_CIPHER_ALGO_CCMP },
    { DOT11_AUTH_ALGO_WPA3_SAE,   DOT11_CIPHER_ALGO_CCMP },
    { DOT11_AUTH_ALGO_WPA3_SAE,   DOT11_CIPHER_ALGO_GCMP_256 },
    { DOT11_AUTH_ALGO_WPA_PSK,    DOT11_CIPHER_ALGO_TKIP },
};

static DOT11_AUTH_CIPHER_PAIR g_McastMgmtPairs[] = {
    { DOT11_AUTH_ALGO_RSNA_PSK,   DOT11_CIPHER_ALGO_BIP },
    { DOT11_AUTH_ALGO_WPA3_SAE,   DOT11_CIPHER_ALGO_BIP },
};

static UCHAR g_SupportedCountries[2][3] = {
    { 'U', 'S', ' ' },
    { 'C', 'N', ' ' },
};
static DOT11_PHY_ATTRIBUTES g_PhyAttrs[2];
static DOT11_EXTSTA_ATTRIBUTES g_ExtStaAttrs;

/* =========================================================================
 * NDIS 6.30 Status & Receive Indications
 * ========================================================================= */
void WifiIndicateScanComplete(PHAOTIAN_WIFI_ADAPTER ad, NDIS_STATUS status) {
    NDIS_STATUS_INDICATION ind;
    WifiMemZero(&ind, sizeof(ind));
    ind.Header.Type      = NDIS_OBJECT_TYPE_STATUS_INDICATION;
    ind.Header.Revision  = NDIS_STATUS_INDICATION_REVISION_1;
    ind.Header.Size      = (USHORT)sizeof(ind);
    ind.SourceHandle     = ad->MiniportAdapterHandle;
    ind.StatusCode       = NDIS_STATUS_DOT11_SCAN_CONFIRM;
    ind.RequestId        = ad->PendingScanReqId;
    ind.StatusBuffer     = &status;
    ind.StatusBufferSize = sizeof(status);
    NdisMIndicateStatusEx(ad->MiniportAdapterHandle, &ind);
}

void WifiIndicateConnectionResult(PHAOTIAN_WIFI_ADAPTER ad, BOOLEAN ok) {
    /* DOT11_CONNECTION_COMPLETION_PARAMETERS (min 16 bytes) */
    struct {
        NDIS_OBJECT_HEADER Header;
        ULONG              uStatus;
    } connComp;
    WifiMemZero(&connComp, sizeof(connComp));
    connComp.Header.Type     = NDIS_OBJECT_TYPE_DEFAULT;
    connComp.Header.Revision = 1u;
    connComp.Header.Size     = (USHORT)sizeof(connComp);
    connComp.uStatus         = ok ? 0u : 1u;

    NDIS_STATUS_INDICATION ind;
    WifiMemZero(&ind, sizeof(ind));
    ind.Header.Type      = NDIS_OBJECT_TYPE_STATUS_INDICATION;
    ind.Header.Revision  = NDIS_STATUS_INDICATION_REVISION_1;
    ind.Header.Size      = (USHORT)sizeof(ind);
    ind.SourceHandle     = ad->MiniportAdapterHandle;
    ind.StatusCode       = NDIS_STATUS_DOT11_CONNECTION_COMPLETION;
    ind.StatusBuffer     = &connComp;
    ind.StatusBufferSize = sizeof(connComp);
    NdisMIndicateStatusEx(ad->MiniportAdapterHandle, &ind);

    /* Also indicate NDIS_STATUS_LINK_STATE */
    struct {
        NDIS_OBJECT_HEADER Header;
        ULONG              MediaConnectState;
        ULONG              MediaDuplexState;
        ULONG              Pad0;
        ULONG64            XmitLinkSpeed;
        ULONG64            RcvLinkSpeed;
        ULONG              PauseFunctions;
        ULONG              AutoNegotiationFlags;
    } linkState;
    WifiMemZero(&linkState, sizeof(linkState));
    linkState.Header.Type       = NDIS_OBJECT_TYPE_DEFAULT;
    linkState.Header.Revision   = 1u;
    linkState.Header.Size       = (USHORT)sizeof(linkState);
    linkState.MediaConnectState = ok ? MediaConnectStateConnected : MediaConnectStateDisconnected;
    linkState.MediaDuplexState  = MediaDuplexStateFull;
    linkState.XmitLinkSpeed     = ok ? 866700000ULL : 0ULL;
    linkState.RcvLinkSpeed      = ok ? 866700000ULL : 0ULL;

    WifiMemZero(&ind, sizeof(ind));
    ind.Header.Type      = NDIS_OBJECT_TYPE_STATUS_INDICATION;
    ind.Header.Revision  = NDIS_STATUS_INDICATION_REVISION_1;
    ind.Header.Size      = (USHORT)sizeof(ind);
    ind.SourceHandle     = ad->MiniportAdapterHandle;
    ind.StatusCode       = NDIS_STATUS_LINK_STATE;
    ind.StatusBuffer     = &linkState;
    ind.StatusBufferSize = sizeof(linkState);
    NdisMIndicateStatusEx(ad->MiniportAdapterHandle, &ind);
}

void WifiIndicateRxFrame(PHAOTIAN_WIFI_ADAPTER ad, const UCHAR *frame, ULONG len) {
    if (!ad->RxNblPool || ad->Paused || ad->Stopping || len == 0 || len > 2400u) return;
    PVOID buf = ExAllocatePool2(0x0000000000000040ULL, len, 0x58524854u);
    if (!buf) return;
    WifiMemCopy(buf, frame, len);

    PMDL mdl = NdisAllocateMdl(ad->MiniportAdapterHandle, buf, len);
    if (!mdl) {
        ExFreePoolWithTag(buf, 0x58524854u);
        return;
    }
    PNET_BUFFER_LIST nbl = NdisAllocateNetBufferAndNetBufferList(ad->RxNblPool, 0, 0, mdl, 0, len);
    if (!nbl) {
        NdisFreeMdl(mdl);
        ExFreePoolWithTag(buf, 0x58524854u);
        return;
    }
    nbl->SourceHandle        = ad->MiniportAdapterHandle;
    nbl->MiniportReserved[0] = buf;
    nbl->MiniportReserved[1] = mdl;
    ad->RxOk++;
    NdisMIndicateReceiveNetBufferLists(ad->MiniportAdapterHandle, nbl, 0u, 1u, 0u);
}

/* =========================================================================
 * Background Hardware Bring-Up, Scan, Connect & Event Worker Thread
 * ========================================================================= */
static VOID PeachWorkerThread(PVOID ctx) {
    PHAOTIAN_WIFI_ADAPTER ad = (PHAOTIAN_WIFI_ADAPTER)ctx;

    /* Allow Windows boot, NTFS mount/bootlog flush, and Winlogon to settle before Peach DMA */
    LARGE_INTEGER settle;
    settle.QuadPart = -30000000LL; /* 3000 ms */
    KeWaitForSingleObject(&ad->StopEvent, Executive, KernelMode, FALSE, &settle);
    if (ad->Stopping) {
        KeSetEvent(&ad->StopEvent, 0, FALSE);
        PsTerminateSystemThread(STATUS_SUCCESS);
        return;
    }

    /* Run full Peach v2 MHI/BHI/BHIE/QMI/CE/HTC/WMI bring-up asynchronously */
    PeachHwInitAndBoot(ad);

    LARGE_INTEGER waitSlice;
    waitSlice.QuadPart = -500000LL; /* 50 ms poll / wakeup slice */
    ULONG lastFlushedOids = 0u;
    ULONG idleTicks = 0u;

    while (!ad->Stopping) {
        KeWaitForSingleObject(&ad->WorkerEvent, Executive, KernelMode, FALSE, &waitSlice);
        KeClearEvent(&ad->WorkerEvent);
        if (ad->Stopping) break;

        idleTicks++;
        if ((idleTicks % 40u) == 0u && ad->OidTotalCount != lastFlushedOids) {
            lastFlushedOids = ad->OidTotalCount;
            WifiWriteDebugDword(L"OidTotalCount", ad->OidTotalCount);
            WifiWriteDebugDword(L"OidDot11Count", ad->OidDot11Count);
            WifiWriteDebugDword(L"OidLastDot11",  ad->OidLastDot11);
        }

        if (ad->ScanRequested) {
            ad->ScanRequested = FALSE;
            BOOLEAN started = PeachHwStartScan(ad);
            if (started) {
                for (ULONG i = 0; i < 15u && !ad->Stopping; i++) {
                    PeachHwPollEvents(ad);
                    WifiSleepMs(40);
                }
            }
            WifiIndicateScanComplete(ad, NDIS_STATUS_SUCCESS);
            WifiFlushTelemetry(ad);
        }

        if (ad->ConnectRequested) {
            ad->ConnectRequested = FALSE;
            BOOLEAN ok = PeachHwConnect(ad);
            WifiIndicateConnectionResult(ad, ok);
            WifiFlushTelemetry(ad);
        }

        if (ad->DisconnectRequested) {
            ad->DisconnectRequested = FALSE;
            PeachHwDisconnect(ad);
            WifiIndicateConnectionResult(ad, FALSE);
            WifiFlushTelemetry(ad);
        }

        PeachHwPollEvents(ad);
    }

    KeSetEvent(&ad->StopEvent, 0, FALSE);
    PsTerminateSystemThread(STATUS_SUCCESS);
}

/* =========================================================================
 * MSI / Line Interrupt Handlers
 * ========================================================================= */
static BOOLEAN MiniportIsr(NDIS_HANDLE ctx, PBOOLEAN queueDpc, PULONG targetCpu) {
    PHAOTIAN_WIFI_ADAPTER ad = (PHAOTIAN_WIFI_ADAPTER)ctx;
    ad->IrqCount++;
    *queueDpc  = TRUE;
    *targetCpu = 0u;
    return TRUE;
}

static BOOLEAN MiniportMsgIsr(NDIS_HANDLE ctx, ULONG msgId, PBOOLEAN queueDpc, PULONG targetCpu) {
    (void)msgId;
    PHAOTIAN_WIFI_ADAPTER ad = (PHAOTIAN_WIFI_ADAPTER)ctx;
    ad->IrqCount++;
    *queueDpc  = TRUE;
    *targetCpu = 0u;
    return TRUE;
}

static VOID MiniportDpc(NDIS_HANDLE ctx, PVOID arg1, PVOID arg2, PVOID arg3) {
    (void)arg1; (void)arg2; (void)arg3;
    PHAOTIAN_WIFI_ADAPTER ad = (PHAOTIAN_WIFI_ADAPTER)ctx;
    KeSetEvent(&ad->WorkerEvent, 0, FALSE);
}

static VOID MiniportMsgDpc(NDIS_HANDLE ctx, ULONG msgId, PVOID arg1, PVOID arg2, PVOID arg3) {
    (void)msgId; (void)arg1; (void)arg2; (void)arg3;
    PHAOTIAN_WIFI_ADAPTER ad = (PHAOTIAN_WIFI_ADAPTER)ctx;
    KeSetEvent(&ad->WorkerEvent, 0, FALSE);
}

static VOID MiniportDisableInt(NDIS_HANDLE ctx) { (void)ctx; }
static VOID MiniportEnableInt(NDIS_HANDLE ctx)  { (void)ctx; }
static VOID MiniportDisableMsgInt(NDIS_HANDLE ctx, ULONG msgId) { (void)ctx; (void)msgId; }
static VOID MiniportEnableMsgInt(NDIS_HANDLE ctx, ULONG msgId)  { (void)ctx; (void)msgId; }

/* =========================================================================
 * NDIS 6.30 Miniport OID Handler (General + Native 802.11 ExtSTA)
 * ========================================================================= */
static NDIS_STATUS CopyOidResult(PNDIS_OID_REQUEST req, const void *src, ULONG len) {
    if (req->DATA.QUERY_INFORMATION.InformationBufferLength < len) {
        req->DATA.QUERY_INFORMATION.BytesNeeded = len;
        return NDIS_STATUS_BUFFER_TOO_SHORT;
    }
    WifiMemCopy(req->DATA.QUERY_INFORMATION.InformationBuffer, src, len);
    req->DATA.QUERY_INFORMATION.BytesWritten = len;
    return NDIS_STATUS_SUCCESS;
}

/* Shared builder for OID_DOT11_ENUM_BSS_LIST (0x0E010179), which Windows WlanSvc
 * issues as NdisRequestMethod (12) as well as NdisRequestQueryInformation. */
static NDIS_STATUS FillEnumBssList(
    PHAOTIAN_WIFI_ADAPTER ad, PVOID buf, ULONG bufLen,
    PULONG bytesWritten, PULONG bytesNeeded
) {
    typedef struct {
        ULONG uPhyId;
        ULONG PhySpecificInfo;
        UCHAR dot11BSSID[6];
        USHORT Pad0;
        ULONG dot11BSSType;
        LONG  lRSSI;
        ULONG uLinkQuality;
        BOOLEAN bInRegDomain;
        UCHAR Pad1;
        USHORT usBeaconPeriod;
        ULONGLONG ullTimestamp;
        ULONGLONG ullHostTimestamp;
        USHORT usCapabilityInformation;
        USHORT Pad2;
        ULONG uBufferLength;
    } DOT11_BSS_HDR;

    KIRQL irql = KeAcquireSpinLockRaiseToDpc(&ad->BssLock);
    ULONG totalBytes = 0;
    for (ULONG i = 0; i < MAX_BSS_ENTRIES; i++) {
        if (!ad->BssList[i].Valid) continue;
        ULONG entSz = ((ULONG)sizeof(DOT11_BSS_HDR) + ad->BssList[i].IeLen + 7u) & ~7u;
        totalBytes += entSz;
    }
    ULONG need = 12u + totalBytes;
    if (!buf || bufLen < need) {
        KeReleaseSpinLock(&ad->BssLock, irql);
        *bytesNeeded = need;
        return NDIS_STATUS_BUFFER_TOO_SHORT;
    }
    UCHAR *out = (UCHAR *)buf;
    NDIS_OBJECT_HEADER *oh = (NDIS_OBJECT_HEADER *)out;
    oh->Type = NDIS_OBJECT_TYPE_DEFAULT;
    oh->Revision = 1u;
    oh->Size = 12u;
    *(ULONG *)(out + 4u) = totalBytes;
    *(ULONG *)(out + 8u) = totalBytes;
    ULONG pos = 12u;
    for (ULONG i = 0; i < MAX_BSS_ENTRIES; i++) {
        if (!ad->BssList[i].Valid) continue;
        HAOTIAN_BSS_ENTRY *e = &ad->BssList[i];
        DOT11_BSS_HDR hdr;
        WifiMemZero(&hdr, sizeof(hdr));
        hdr.uPhyId = (e->FreqMhz >= 5000u) ? 1u : 0u;
        hdr.PhySpecificInfo = e->FreqMhz * 1000u;
        WifiMemCopy(hdr.dot11BSSID, e->Bssid, 6u);
        hdr.dot11BSSType = DOT11_BSS_TYPE_INFRASTRUCTURE;
        hdr.lRSSI = e->Rssi ? e->Rssi : -55;
        hdr.uLinkQuality = 80u;
        hdr.bInRegDomain = TRUE;
        hdr.usBeaconPeriod = e->BeaconPeriod;
        hdr.ullTimestamp = e->Timestamp;
        hdr.ullHostTimestamp = e->HostTime;
        hdr.usCapabilityInformation = e->Capability;
        hdr.uBufferLength = e->IeLen;
        WifiMemCopy(out + pos, &hdr, sizeof(hdr));
        WifiMemCopy(out + pos + sizeof(hdr), e->IeData, e->IeLen);
        pos += ((ULONG)sizeof(DOT11_BSS_HDR) + e->IeLen + 7u) & ~7u;
    }
    KeReleaseSpinLock(&ad->BssLock, irql);
    *bytesWritten = need;
    return NDIS_STATUS_SUCCESS;
}

static NDIS_STATUS HandleQueryOid(PHAOTIAN_WIFI_ADAPTER ad, PNDIS_OID_REQUEST req) {
    NDIS_OID oid = req->DATA.QUERY_INFORMATION.Oid;
    ULONG u32 = 0;

    switch (oid) {
    case OID_GEN_SUPPORTED_LIST:
        return CopyOidResult(req, g_SupportedOids, sizeof(g_SupportedOids));
    case OID_GEN_HARDWARE_STATUS:
        u32 = 0u; /* NdisHardwareStatusReady */
        return CopyOidResult(req, &u32, 4u);
    case OID_GEN_MEDIA_SUPPORTED:
    case OID_GEN_MEDIA_IN_USE:
        u32 = NdisMediumNative802_11;
        return CopyOidResult(req, &u32, 4u);
    case OID_GEN_PHYSICAL_MEDIUM:
        u32 = NdisPhysicalMediumNative802_11;
        return CopyOidResult(req, &u32, 4u);
    case OID_GEN_MAXIMUM_LOOKAHEAD:
    case OID_GEN_CURRENT_LOOKAHEAD:
    case OID_GEN_MAXIMUM_FRAME_SIZE:
        u32 = 1500u;
        return CopyOidResult(req, &u32, 4u);
    case OID_GEN_MAXIMUM_TOTAL_SIZE:
        u32 = 2346u;
        return CopyOidResult(req, &u32, 4u);
    case OID_GEN_LINK_SPEED:
        u32 = 8667000u; /* 100 bps units -> 866.7 Mbps */
        return CopyOidResult(req, &u32, 4u);
    case OID_GEN_TRANSMIT_BUFFER_SPACE:
    case OID_GEN_RECEIVE_BUFFER_SPACE:
        u32 = 2346u * 64u;
        return CopyOidResult(req, &u32, 4u);
    case OID_GEN_TRANSMIT_BLOCK_SIZE:
    case OID_GEN_RECEIVE_BLOCK_SIZE:
        u32 = 1u;
        return CopyOidResult(req, &u32, 4u);
    case OID_GEN_VENDOR_ID:
        u32 = 0x0017CBu;
        return CopyOidResult(req, &u32, 4u);
    case OID_GEN_VENDOR_DESCRIPTION: {
        static const char desc[] = "Qualcomm FastConnect 7900 (Peach v2)";
        return CopyOidResult(req, desc, sizeof(desc));
    }
    case OID_GEN_DRIVER_VERSION: {
        USHORT ver = 0x061Eu; /* NDIS 6.30 */
        return CopyOidResult(req, &ver, 2u);
    }
    case OID_GEN_VENDOR_DRIVER_VERSION:
        u32 = 0x00010000u;
        return CopyOidResult(req, &u32, 4u);
    case OID_GEN_CURRENT_PACKET_FILTER:
    case OID_DOT11_CURRENT_PACKET_FILTER:
        return CopyOidResult(req, &ad->PacketFilter, 4u);
    case OID_GEN_MAC_OPTIONS:
        u32 = NDIS_MAC_OPTION_COPY_LOOKAHEAD_DATA | NDIS_MAC_OPTION_TRANSFERS_NOT_PEND |
              NDIS_MAC_OPTION_NO_LOOPBACK;
        return CopyOidResult(req, &u32, 4u);
    case OID_GEN_MEDIA_CONNECT_STATUS:
        u32 = ad->Connected ? 0u : 1u; /* NdisMediaStateConnected : Disconnected */
        return CopyOidResult(req, &u32, 4u);
    case OID_GEN_MAXIMUM_SEND_PACKETS:
        u32 = 64u;
        return CopyOidResult(req, &u32, 4u);
    case OID_GEN_XMIT_OK:
        return CopyOidResult(req, &ad->TxOk, 8u);
    case OID_GEN_RCV_OK:
        return CopyOidResult(req, &ad->RxOk, 8u);
    case OID_GEN_XMIT_ERROR:
        return CopyOidResult(req, &ad->TxErr, 8u);
    case OID_GEN_RCV_ERROR:
    case OID_GEN_RCV_NO_BUFFER:
        return CopyOidResult(req, &ad->RxErr, 8u);
    case OID_GEN_STATISTICS: {
        struct {
            NDIS_OBJECT_HEADER Header;
            ULONG SupportedStatistics;
            ULONG64 ifInDiscards, ifInErrors, ifHCInOctets, ifHCInUcastPkts;
            ULONG64 ifHCInMulticastPkts, ifHCInBroadcastPkts, ifHCOutOctets, ifHCOutUcastPkts;
            ULONG64 ifHCOutMulticastPkts, ifHCOutBroadcastPkts, ifOutErrors, ifOutDiscards;
            ULONG64 ifHCInUcastOctets, ifHCInMulticastOctets, ifHCInBroadcastOctets;
            ULONG64 ifHCOutUcastOctets, ifHCOutMulticastOctets, ifHCOutBroadcastOctets;
        } st;
        WifiMemZero(&st, sizeof(st));
        st.Header.Type     = NDIS_OBJECT_TYPE_DEFAULT;
        st.Header.Revision = 1u;
        st.Header.Size     = (USHORT)sizeof(st);
        st.SupportedStatistics = 0x000001FFu;
        st.ifHCInUcastPkts  = ad->RxOk;
        st.ifHCOutUcastPkts = ad->TxOk;
        return CopyOidResult(req, &st, sizeof(st));
    }
    case OID_GEN_INTERRUPT_MODERATION: {
        struct { NDIS_OBJECT_HEADER Header; ULONG Flags; ULONG InterruptModeration; } im;
        im.Header.Type = NDIS_OBJECT_TYPE_DEFAULT;
        im.Header.Revision = 1u;
        im.Header.Size = (USHORT)sizeof(im);
        im.Flags = 0u;
        im.InterruptModeration = 1u; /* NdisInterruptModerationNotSupported */
        return CopyOidResult(req, &im, sizeof(im));
    }
    case OID_802_3_PERMANENT_ADDRESS:
    case OID_DOT11_STATION_ID:
        return CopyOidResult(req, ad->PermanentMac, 6u);
    case OID_802_3_CURRENT_ADDRESS:
    case OID_DOT11_MAC_ADDRESS:
        return CopyOidResult(req, ad->CurrentMac, 6u);
    case OID_802_3_MAXIMUM_LIST_SIZE:
        u32 = 32u;
        return CopyOidResult(req, &u32, 4u);

    /* Native 802.11 Mandatory ExtSTA Query OIDs */
    case OID_DOT11_MPDU_MAX_LENGTH:
        u32 = 2346u;
        return CopyOidResult(req, &u32, 4u);
    case OID_DOT11_OPERATION_MODE_CAPABILITY: {
        struct { ULONG uReserved; ULONG uMajorVersion; ULONG uMinorVersion; ULONG uNumOfTXBuffers; ULONG uNumOfRXBuffers; ULONG uOpModeCapability; } cap;
        cap.uReserved = 0; cap.uMajorVersion = 2; cap.uMinorVersion = 0;
        cap.uNumOfTXBuffers = 64; cap.uNumOfRXBuffers = 64;
        cap.uOpModeCapability = DOT11_OPERATION_MODE_EXTENSIBLE_STATION;
        return CopyOidResult(req, &cap, sizeof(cap));
    }
    case OID_DOT11_CURRENT_OPERATION_MODE: {
        struct { ULONG uReserved; ULONG uCurrentOpMode; } mode;
        mode.uReserved = 0u;
        mode.uCurrentOpMode = ad->OpMode;
        return CopyOidResult(req, &mode, sizeof(mode));
    }
    case OID_DOT11_NIC_POWER_STATE: {
        BOOLEAN pwr = ad->RadioOn;
        return CopyOidResult(req, &pwr, sizeof(pwr));
    }
    case OID_DOT11_HARDWARE_PHY_STATE: {
        BOOLEAN hwOn = TRUE;
        return CopyOidResult(req, &hwOn, sizeof(hwOn));
    }
    case OID_DOT11_CURRENT_PHY_ID:
        return CopyOidResult(req, &ad->CurrentPhyId, 4u);
    case OID_DOT11_CURRENT_PHY_TYPE:
        u32 = (ad->CurrentPhyId == 0u) ? DOT11_PHY_TYPE_ERP : DOT11_PHY_TYPE_OFDM;
        return CopyOidResult(req, &u32, 4u);
    case OID_DOT11_SUPPORTED_PHY_TYPES: {
        struct { ULONG uNumOfEntries; ULONG uTotalNumOfEntries; ULONG PhyType[2]; } phys;
        phys.uNumOfEntries = 2u; phys.uTotalNumOfEntries = 2u;
        phys.PhyType[0] = DOT11_PHY_TYPE_ERP;
        phys.PhyType[1] = DOT11_PHY_TYPE_OFDM;
        return CopyOidResult(req, &phys, sizeof(phys));
    }
    case OID_DOT11_DESIRED_PHY_LIST:
    case OID_DOT11_ACTIVE_PHY_LIST: {
        struct { NDIS_OBJECT_HEADER Header; ULONG uNumOfEntries; ULONG uTotalNumOfEntries; ULONG PhyId[2]; } list;
        list.Header.Type = NDIS_OBJECT_TYPE_DEFAULT; list.Header.Revision = 1u; list.Header.Size = (USHORT)sizeof(list);
        list.uNumOfEntries = 2u; list.uTotalNumOfEntries = 2u;
        list.PhyId[0] = 0u; list.PhyId[1] = 1u;
        return CopyOidResult(req, &list, sizeof(list));
    }
    case OID_DOT11_CURRENT_CHANNEL:
    case OID_DOT11_CURRENT_FREQUENCY:
        return CopyOidResult(req, &ad->CurrentChannel, 4u);
    case OID_DOT11_FREQUENCY_BANDS_SUPPORTED:
        u32 = 0x03u; /* 2.4 GHz + 5 GHz */
        return CopyOidResult(req, &u32, 4u);
    case OID_DOT11_BEACON_PERIOD:
        u32 = 100u;
        return CopyOidResult(req, &u32, 4u);
    case OID_DOT11_RTS_THRESHOLD:
    case OID_DOT11_FRAGMENTATION_THRESHOLD:
        u32 = 2346u;
        return CopyOidResult(req, &u32, 4u);
    case OID_DOT11_DESIRED_BSS_TYPE:
        return CopyOidResult(req, &ad->DesiredBssType, 4u);
    case OID_DOT11_AUTO_CONFIG_ENABLED:
        u32 = 0x00000003u; /* PHY + MAC autoconfig */
        return CopyOidResult(req, &u32, 4u);
    case OID_DOT11_POWER_MGMT_REQUEST:
    case OID_DOT11_CIPHER_DEFAULT_KEY_ID:
        return CopyOidResult(req, &ad->DefaultKeyId, 4u);
    case OID_DOT11_EXCLUDE_UNENCRYPTED:
    case OID_DOT11_UNICAST_USE_GROUP_ENABLED:
    case OID_DOT11_MEDIA_STREAMING_ENABLED:
    case OID_DOT11_SAFE_MODE_ENABLED:
    case OID_DOT11_HIDDEN_NETWORK_ENABLED: {
        BOOLEAN f = FALSE;
        return CopyOidResult(req, &f, 1u);
    }
    case OID_DOT11_ENABLED_AUTHENTICATION_ALGORITHM: {
        struct { NDIS_OBJECT_HEADER Header; ULONG uNumOfEntries; ULONG uTotalNumOfEntries; ULONG Algo[1]; } a;
        a.Header.Type = NDIS_OBJECT_TYPE_DEFAULT; a.Header.Revision = 1u; a.Header.Size = (USHORT)sizeof(a);
        a.uNumOfEntries = 1u; a.uTotalNumOfEntries = 1u; a.Algo[0] = ad->AuthAlgo;
        return CopyOidResult(req, &a, sizeof(a));
    }
    case OID_DOT11_ENABLED_UNICAST_CIPHER_ALGORITHM: {
        struct { NDIS_OBJECT_HEADER Header; ULONG uNumOfEntries; ULONG uTotalNumOfEntries; ULONG Algo[1]; } c;
        c.Header.Type = NDIS_OBJECT_TYPE_DEFAULT; c.Header.Revision = 1u; c.Header.Size = (USHORT)sizeof(c);
        c.uNumOfEntries = 1u; c.uTotalNumOfEntries = 1u; c.Algo[0] = ad->UnicastCipher;
        return CopyOidResult(req, &c, sizeof(c));
    }
    case OID_DOT11_ENABLED_MULTICAST_CIPHER_ALGORITHM: {
        struct { NDIS_OBJECT_HEADER Header; ULONG uNumOfEntries; ULONG uTotalNumOfEntries; ULONG Algo[1]; } c;
        c.Header.Type = NDIS_OBJECT_TYPE_DEFAULT; c.Header.Revision = 1u; c.Header.Size = (USHORT)sizeof(c);
        c.uNumOfEntries = 1u; c.uTotalNumOfEntries = 1u; c.Algo[0] = ad->MulticastCipher;
        return CopyOidResult(req, &c, sizeof(c));
    }
    case OID_DOT11_SUPPORTED_UNICAST_ALGORITHM_PAIR: {
        ULONG need = (ULONG)(sizeof(NDIS_OBJECT_HEADER) + 8u + sizeof(g_UcastPairs));
        if (req->DATA.QUERY_INFORMATION.InformationBufferLength < need) {
            req->DATA.QUERY_INFORMATION.BytesNeeded = need;
            return NDIS_STATUS_BUFFER_TOO_SHORT;
        }
        DOT11_AUTH_CIPHER_PAIR_LIST *l = (DOT11_AUTH_CIPHER_PAIR_LIST *)req->DATA.QUERY_INFORMATION.InformationBuffer;
        l->Header.Type = NDIS_OBJECT_TYPE_DEFAULT; l->Header.Revision = 1u; l->Header.Size = (USHORT)need;
        l->uNumOfEntries = (ULONG)(sizeof(g_UcastPairs) / sizeof(g_UcastPairs[0]));
        l->uTotalNumOfEntries = l->uNumOfEntries;
        WifiMemCopy(l->AuthCipherPairs, g_UcastPairs, sizeof(g_UcastPairs));
        req->DATA.QUERY_INFORMATION.BytesWritten = need;
        return NDIS_STATUS_SUCCESS;
    }
    case OID_DOT11_SUPPORTED_MULTICAST_ALGORITHM_PAIR: {
        ULONG need = (ULONG)(sizeof(NDIS_OBJECT_HEADER) + 8u + sizeof(g_McastPairs));
        if (req->DATA.QUERY_INFORMATION.InformationBufferLength < need) {
            req->DATA.QUERY_INFORMATION.BytesNeeded = need;
            return NDIS_STATUS_BUFFER_TOO_SHORT;
        }
        DOT11_AUTH_CIPHER_PAIR_LIST *l = (DOT11_AUTH_CIPHER_PAIR_LIST *)req->DATA.QUERY_INFORMATION.InformationBuffer;
        l->Header.Type = NDIS_OBJECT_TYPE_DEFAULT; l->Header.Revision = 1u; l->Header.Size = (USHORT)need;
        l->uNumOfEntries = (ULONG)(sizeof(g_McastPairs) / sizeof(g_McastPairs[0]));
        l->uTotalNumOfEntries = l->uNumOfEntries;
        WifiMemCopy(l->AuthCipherPairs, g_McastPairs, sizeof(g_McastPairs));
        req->DATA.QUERY_INFORMATION.BytesWritten = need;
        return NDIS_STATUS_SUCCESS;
    }
    case OID_DOT11_EXTSTA_CAPABILITY: {
        struct {
            NDIS_OBJECT_HEADER Header;
            ULONG uScanSSIDListSize, uDesiredBSSIDListSize, uDesiredSSIDListSize;
            ULONG uExcludedMacAddressListSize, uPrivacyExemptionListSize;
            ULONG uKeyMappingTableSize, uDefaultKeyTableSize, uWEPKeyValueMaxLength;
            ULONG uPMKIDCacheSize, uMaxNumPerSTADefaultKeyTables;
        } cap;
        cap.Header.Type = NDIS_OBJECT_TYPE_DEFAULT; cap.Header.Revision = 1u; cap.Header.Size = (USHORT)sizeof(cap);
        cap.uScanSSIDListSize = 4; cap.uDesiredBSSIDListSize = 8; cap.uDesiredSSIDListSize = 1;
        cap.uExcludedMacAddressListSize = 4; cap.uPrivacyExemptionListSize = 32;
        cap.uKeyMappingTableSize = 32; cap.uDefaultKeyTableSize = 4; cap.uWEPKeyValueMaxLength = 13;
        cap.uPMKIDCacheSize = 16; cap.uMaxNumPerSTADefaultKeyTables = 16;
        return CopyOidResult(req, &cap, sizeof(cap));
    }
    case OID_DOT11_ENUM_BSS_LIST:
        return FillEnumBssList(
            ad,
            req->DATA.QUERY_INFORMATION.InformationBuffer,
            req->DATA.QUERY_INFORMATION.InformationBufferLength,
            &req->DATA.QUERY_INFORMATION.BytesWritten,
            &req->DATA.QUERY_INFORMATION.BytesNeeded
        );
    case OID_DOT11_STATISTICS: {
        UCHAR zeros[256];
        WifiMemZero(zeros, sizeof(zeros));
        NDIS_OBJECT_HEADER *oh = (NDIS_OBJECT_HEADER *)zeros;
        oh->Type = NDIS_OBJECT_TYPE_DEFAULT; oh->Revision = 1u; oh->Size = 256u;
        return CopyOidResult(req, zeros, sizeof(zeros));
    }
    case OID_GEN_LINK_STATE: {
        struct {
            NDIS_OBJECT_HEADER Header;
            ULONG              MediaConnectState;
            ULONG              MediaDuplexState;
            ULONG              Pad0;
            ULONG64            XmitLinkSpeed;
            ULONG64            RcvLinkSpeed;
            ULONG              PauseFunctions;
            ULONG              AutoNegotiationFlags;
        } ls;
        WifiMemZero(&ls, sizeof(ls));
        ls.Header.Type       = NDIS_OBJECT_TYPE_DEFAULT;
        ls.Header.Revision   = 1u;
        ls.Header.Size       = (USHORT)sizeof(ls);
        ls.MediaConnectState = ad->Connected ? MediaConnectStateConnected : MediaConnectStateDisconnected;
        ls.MediaDuplexState  = MediaDuplexStateFull;
        ls.XmitLinkSpeed     = ad->Connected ? 866700000ULL : 0ULL;
        ls.RcvLinkSpeed      = ad->Connected ? 866700000ULL : 0ULL;
        return CopyOidResult(req, &ls, sizeof(ls));
    }
    case OID_DOT11_CURRENT_REG_DOMAIN:
        u32 = 0x10u; /* DOT11_REG_DOMAIN_FCC */
        return CopyOidResult(req, &u32, 4u);
    case OID_DOT11_COUNTRY_STRING:
    case OID_DOT11_DESIRED_COUNTRY_OR_REGION_STRING: {
        static const UCHAR kCountry[3] = { 'U', 'S', ' ' };
        return CopyOidResult(req, kCountry, 3u);
    }
    case OID_DOT11_SUPPORTED_COUNTRY_OR_REGION_STRING: {
        struct {
            NDIS_OBJECT_HEADER Header;
            ULONG              uNumOfEntries;
            ULONG              uTotalNumOfEntries;
            UCHAR              Countries[2][3];
        } cl;
        WifiMemZero(&cl, sizeof(cl));
        cl.Header.Type     = NDIS_OBJECT_TYPE_DEFAULT;
        cl.Header.Revision = 1u;
        cl.Header.Size     = 12u;
        cl.uNumOfEntries   = 2u;
        cl.uTotalNumOfEntries = 2u;
        WifiMemCopy(cl.Countries, g_SupportedCountries, sizeof(g_SupportedCountries));
        return CopyOidResult(req, &cl, 18u);
    }
    case OID_DOT11_UNREACHABLE_DETECTION_THRESHOLD:
        u32 = 2000u;
        return CopyOidResult(req, &u32, 4u);
    case OID_DOT11_OPERATIONAL_RATE_SET: {
        struct { ULONG uRateSetLength; UCHAR ucRateSet[126]; UCHAR Pad[2]; } rs;
        static const UCHAR kRates[] = { 0x82, 0x84, 0x8B, 0x96, 12, 18, 24, 36, 48, 72, 96, 108 };
        WifiMemZero(&rs, sizeof(rs));
        rs.uRateSetLength = (ULONG)sizeof(kRates);
        WifiMemCopy(rs.ucRateSet, kRates, sizeof(kRates));
        return CopyOidResult(req, &rs, 132u);
    }
    case OID_DOT11_SUPPORTED_DATA_RATES_VALUE: {
        static const UCHAR kRates[] = { 2, 4, 11, 22, 12, 18, 24, 36, 48, 72, 96, 108 };
        if (req->DATA.QUERY_INFORMATION.InformationBufferLength >= 510u) {
            struct { UCHAR Tx[255]; UCHAR Rx[255]; } v2;
            WifiMemZero(&v2, sizeof(v2));
            WifiMemCopy(v2.Tx, kRates, sizeof(kRates));
            WifiMemCopy(v2.Rx, kRates, sizeof(kRates));
            return CopyOidResult(req, &v2, sizeof(v2));
        } else {
            struct { UCHAR Tx[8]; UCHAR Rx[8]; } v1;
            WifiMemZero(&v1, sizeof(v1));
            WifiMemCopy(v1.Tx, kRates, 8u);
            WifiMemCopy(v1.Rx, kRates, 8u);
            return CopyOidResult(req, &v1, sizeof(v1));
        }
    }
    case OID_DOT11_DATA_RATE_MAPPING_TABLE: {
        struct {
            NDIS_OBJECT_HEADER Header;
            ULONG              uDataRateMappingLength;
            struct { UCHAR Idx; UCHAR Flag; USHORT Val; } Entries[126];
        } tbl;
        static const USHORT kRates[] = { 2, 4, 11, 22, 12, 18, 24, 36, 48, 72, 96, 108 };
        WifiMemZero(&tbl, sizeof(tbl));
        tbl.Header.Type     = NDIS_OBJECT_TYPE_DEFAULT;
        tbl.Header.Revision = 1u;
        tbl.Header.Size     = (USHORT)sizeof(tbl);
        tbl.uDataRateMappingLength = (ULONG)(sizeof(kRates) / sizeof(kRates[0]));
        for (ULONG i = 0; i < tbl.uDataRateMappingLength; i++) {
            tbl.Entries[i].Idx  = (UCHAR)kRates[i];
            tbl.Entries[i].Flag = 0u;
            tbl.Entries[i].Val  = kRates[i];
        }
        return CopyOidResult(req, &tbl, sizeof(tbl));
    }
    case OID_DOT11_DESIRED_SSID_LIST: {
        struct {
            NDIS_OBJECT_HEADER Header;
            ULONG uNumOfEntries;
            ULONG uTotalNumOfEntries;
            DOT11_SSID Ssid;
        } sl;
        WifiMemZero(&sl, sizeof(sl));
        sl.Header.Type = NDIS_OBJECT_TYPE_DEFAULT; sl.Header.Revision = 1u; sl.Header.Size = (USHORT)sizeof(sl);
        sl.uNumOfEntries = 1u; sl.uTotalNumOfEntries = 1u;
        sl.Ssid = ad->DesiredSsid;
        return CopyOidResult(req, &sl, sizeof(sl));
    }
    case OID_DOT11_DESIRED_BSSID_LIST: {
        struct {
            NDIS_OBJECT_HEADER Header;
            ULONG uNumOfEntries;
            ULONG uTotalNumOfEntries;
            UCHAR Bssid[6];
        } bl;
        WifiMemZero(&bl, sizeof(bl));
        bl.Header.Type = NDIS_OBJECT_TYPE_DEFAULT; bl.Header.Revision = 1u; bl.Header.Size = (USHORT)sizeof(bl);
        bl.uNumOfEntries = 1u; bl.uTotalNumOfEntries = 1u;
        if (ad->HasDesiredBssid) {
            WifiMemCopy(bl.Bssid, ad->DesiredBssid, 6u);
        } else {
            for (ULONG i = 0; i < 6u; i++) bl.Bssid[i] = 0xFFu;
        }
        return CopyOidResult(req, &bl, sizeof(bl));
    }
    case OID_DOT11_EXCLUDED_MAC_ADDRESS_LIST:
    case OID_DOT11_PRIVACY_EXEMPTION_LIST:
    case OID_DOT11_PMKID_LIST:
    case OID_DOT11_ENUM_ASSOCIATION_INFO: {
        struct { NDIS_OBJECT_HEADER Header; ULONG uNumOfEntries; ULONG uTotalNumOfEntries; } ai;
        ai.Header.Type = NDIS_OBJECT_TYPE_DEFAULT; ai.Header.Revision = 1u; ai.Header.Size = (USHORT)sizeof(ai);
        ai.uNumOfEntries = 0u; ai.uTotalNumOfEntries = 0u;
        return CopyOidResult(req, &ai, sizeof(ai));
    }
    case 0x0D010112u: { /* OID_DOT11_SUPPORTED_POWER_LEVELS */
        struct { ULONG uNumOfSupportedPowerLevels; ULONG uTxPowerLevelValues[8]; } pl;
        WifiMemZero(&pl, sizeof(pl));
        pl.uNumOfSupportedPowerLevels = 1u;
        pl.uTxPowerLevelValues[0] = 100u;
        return CopyOidResult(req, &pl, sizeof(pl));
    }
    case 0x0D010113u: /* OID_DOT11_CURRENT_TX_POWER_LEVEL */
        u32 = 1u;
        return CopyOidResult(req, &u32, 4u);
    case 0x0D010105u: /* OID_DOT11_CURRENT_OPTIONAL_CAPABILITY */
        u32 = 0u;
        return CopyOidResult(req, &u32, 4u);
    case 0x0D010312u: /* OID_DOT11_OPTIONAL_CAPABILITY */
    case 0x0D010313u: { /* OID_DOT11_CURRENT_OPTIONAL_CAPABILITY (ext) */
        struct { ULONG uReserved; BOOLEAN b0, b1, b2, b3; } oc;
        WifiMemZero(&oc, sizeof(oc));
        return CopyOidResult(req, &oc, sizeof(oc));
    }
    case 0x0D010315u: /* OID_DOT11_MEDIUM_OCCUPANCY_LIMIT */
        u32 = 100u;
        return CopyOidResult(req, &u32, 4u);
    case 0x0D010316u: { /* OID_DOT11_CF_POLLABLE */
        BOOLEAN cfPoll = FALSE;
        return CopyOidResult(req, &cfPoll, sizeof(cfPoll));
    }
    case 0x0D010319u: { /* OID_DOT11_POWER_MGMT_MODE */
        struct { ULONG dot11PowerMode; ULONG uPowerSaveLevel; USHORT usListenInterval; USHORT usAID; BOOLEAN bReceiveDTIMs; UCHAR Pad[3]; } pm;
        WifiMemZero(&pm, sizeof(pm));
        pm.dot11PowerMode   = 1u; /* dot11_power_mode_active */
        pm.usListenInterval = 1u;
        pm.bReceiveDTIMs    = TRUE;
        return CopyOidResult(req, &pm, sizeof(pm));
    }
    case 0x0D010178u: { /* OID_DOT11_POWER_MGMT_MODE_AUTO_ENABLED */
        BOOLEAN autoPm = TRUE;
        return CopyOidResult(req, &autoPm, 1u);
    }
    case 0x00010117u: /* OID_GEN_SUPPORTED_GUIDS */
        req->DATA.QUERY_INFORMATION.BytesWritten = 0u;
        return NDIS_STATUS_SUCCESS;
    case OID_PNP_CAPABILITIES:
    case OID_PNP_QUERY_POWER:
        return NDIS_STATUS_SUCCESS;
    default:
        return NDIS_STATUS_NOT_SUPPORTED;
    }
}

static NDIS_STATUS HandleSetOid(PHAOTIAN_WIFI_ADAPTER ad, PNDIS_OID_REQUEST req) {
    NDIS_OID oid = req->DATA.SET_INFORMATION.Oid;
    PVOID buf = req->DATA.SET_INFORMATION.InformationBuffer;
    ULONG len = req->DATA.SET_INFORMATION.InformationBufferLength;
    req->DATA.SET_INFORMATION.BytesRead = len;

    switch (oid) {
    case OID_GEN_CURRENT_PACKET_FILTER:
    case OID_DOT11_CURRENT_PACKET_FILTER:
        if (len >= 4u) ad->PacketFilter = *(ULONG *)buf;
        return NDIS_STATUS_SUCCESS;
    case OID_DOT11_CURRENT_OPERATION_MODE:
        if (len >= 8u) ad->OpMode = *((ULONG *)buf + 1);
        return NDIS_STATUS_SUCCESS;
    case OID_DOT11_NIC_POWER_STATE:
        if (len >= 1u) ad->RadioOn = *(BOOLEAN *)buf;
        return NDIS_STATUS_SUCCESS;
    case OID_DOT11_CURRENT_PHY_ID:
        if (len >= 4u) ad->CurrentPhyId = *(ULONG *)buf;
        return NDIS_STATUS_SUCCESS;
    case OID_DOT11_DESIRED_BSS_TYPE:
        if (len >= 4u) ad->DesiredBssType = *(ULONG *)buf;
        return NDIS_STATUS_SUCCESS;
    case OID_DOT11_DESIRED_SSID_LIST:
        if (len >= sizeof(NDIS_OBJECT_HEADER) + 8u + sizeof(DOT11_SSID)) {
            const DOT11_SSID *s = (const DOT11_SSID *)((const UCHAR *)buf + sizeof(NDIS_OBJECT_HEADER) + 8u);
            if (s->uSSIDLength <= 32u) ad->DesiredSsid = *s;
        }
        return NDIS_STATUS_SUCCESS;
    case OID_DOT11_DESIRED_BSSID_LIST:
        if (len >= sizeof(NDIS_OBJECT_HEADER) + 8u + 6u) {
            const UCHAR *b = (const UCHAR *)buf + sizeof(NDIS_OBJECT_HEADER) + 8u;
            BOOLEAN isWild = (b[0]==0xFF && b[1]==0xFF && b[2]==0xFF && b[3]==0xFF && b[4]==0xFF && b[5]==0xFF);
            ad->HasDesiredBssid = !isWild;
            WifiMemCopy(ad->DesiredBssid, b, 6u);
        }
        return NDIS_STATUS_SUCCESS;
    case OID_DOT11_ENABLED_AUTHENTICATION_ALGORITHM:
        if (len >= sizeof(NDIS_OBJECT_HEADER) + 12u) {
            ad->AuthAlgo = *(const ULONG *)((const UCHAR *)buf + sizeof(NDIS_OBJECT_HEADER) + 8u);
        }
        return NDIS_STATUS_SUCCESS;
    case OID_DOT11_ENABLED_UNICAST_CIPHER_ALGORITHM:
        if (len >= sizeof(NDIS_OBJECT_HEADER) + 12u) {
            ad->UnicastCipher = *(const ULONG *)((const UCHAR *)buf + sizeof(NDIS_OBJECT_HEADER) + 8u);
        }
        return NDIS_STATUS_SUCCESS;
    case OID_DOT11_ENABLED_MULTICAST_CIPHER_ALGORITHM:
        if (len >= sizeof(NDIS_OBJECT_HEADER) + 12u) {
            ad->MulticastCipher = *(const ULONG *)((const UCHAR *)buf + sizeof(NDIS_OBJECT_HEADER) + 8u);
        }
        return NDIS_STATUS_SUCCESS;
    case OID_DOT11_CIPHER_DEFAULT_KEY_ID:
        if (len >= 4u) ad->DefaultKeyId = *(ULONG *)buf;
        return NDIS_STATUS_SUCCESS;
    case OID_DOT11_CIPHER_DEFAULT_KEY:
        if (len >= 24u) {
            ULONG kid = *(const ULONG *)((const UCHAR *)buf + 4u);
            ULONG klen = *(const ULONG *)((const UCHAR *)buf + 16u);
            if (klen <= 32u && 20u + klen <= len) {
                WifiMemCopy(ad->GroupKey, (const UCHAR *)buf + 20u, klen);
                ad->GroupKeyLen = klen;
                PeachHwInstallKey(ad, FALSE, kid, ad->GroupKey, klen);
            }
        }
        return NDIS_STATUS_SUCCESS;
    case OID_DOT11_CIPHER_KEY_MAPPING_KEY:
        if (len >= 32u) {
            ULONG klen = *(const ULONG *)((const UCHAR *)buf + 24u);
            if (klen <= 32u && 28u + klen <= len) {
                WifiMemCopy(ad->PairwiseKey, (const UCHAR *)buf + 28u, klen);
                ad->PairwiseKeyLen = klen;
                PeachHwInstallKey(ad, TRUE, 0u, ad->PairwiseKey, klen);
            }
        }
        return NDIS_STATUS_SUCCESS;
    case OID_DOT11_SCAN_REQUEST:
        ad->PendingScanReqId = req->RequestId;
        ad->ScanRequested = TRUE;
        KeSetEvent(&ad->WorkerEvent, 0, FALSE);
        return NDIS_STATUS_SUCCESS;
    case OID_DOT11_FLUSH_BSS_LIST: {
        KIRQL irql = KeAcquireSpinLockRaiseToDpc(&ad->BssLock);
        WifiMemZero(ad->BssList, sizeof(ad->BssList));
        ad->BssCount = 0u;
        KeReleaseSpinLock(&ad->BssLock, irql);
        return NDIS_STATUS_SUCCESS;
    }
    case OID_DOT11_CONNECT_REQUEST:
        ad->ConnectRequested = TRUE;
        KeSetEvent(&ad->WorkerEvent, 0, FALSE);
        return NDIS_STATUS_SUCCESS;
    case OID_DOT11_DISCONNECT_REQUEST:
        ad->DisconnectRequested = TRUE;
        KeSetEvent(&ad->WorkerEvent, 0, FALSE);
        return NDIS_STATUS_SUCCESS;
    case OID_DOT11_RESET_REQUEST:
    case OID_DOT11_AUTO_CONFIG_ENABLED:
    case OID_DOT11_POWER_MGMT_REQUEST:
    case OID_DOT11_EXCLUDED_MAC_ADDRESS_LIST:
    case OID_DOT11_EXCLUDE_UNENCRYPTED:
    case OID_DOT11_PRIVACY_EXEMPTION_LIST:
    case OID_DOT11_PMKID_LIST:
    case OID_DOT11_DESIRED_PHY_LIST:
    case OID_DOT11_UNICAST_USE_GROUP_ENABLED:
    case OID_DOT11_MEDIA_STREAMING_ENABLED:
    case OID_DOT11_UNREACHABLE_DETECTION_THRESHOLD:
    case OID_DOT11_PORT_STATE_NOTIFICATION:
    case OID_DOT11_SAFE_MODE_ENABLED:
    case OID_DOT11_HIDDEN_NETWORK_ENABLED:
    case OID_DOT11_ASSOCIATION_PARAMS:
    case OID_DOT11_DESIRED_COUNTRY_OR_REGION_STRING:
    case OID_GEN_CURRENT_LOOKAHEAD:
    case OID_802_3_MULTICAST_LIST:
    case OID_PNP_SET_POWER:
        return NDIS_STATUS_SUCCESS;
    default:
        return NDIS_STATUS_NOT_SUPPORTED;
    }
}

static NDIS_STATUS MiniportOidRequest(NDIS_HANDLE ctx, PNDIS_OID_REQUEST req) {
    PHAOTIAN_WIFI_ADAPTER ad = (PHAOTIAN_WIFI_ADAPTER)ctx;
    NDIS_OID oid = 0u;
    NDIS_STATUS st = NDIS_STATUS_NOT_SUPPORTED;

    ad->OidTotalCount++;
    if (req->RequestType == NdisRequestQueryInformation ||
        req->RequestType == NdisRequestQueryStatistics) {
        oid = req->DATA.QUERY_INFORMATION.Oid;
        st = HandleQueryOid(ad, req);
    } else if (req->RequestType == NdisRequestSetInformation) {
        oid = req->DATA.SET_INFORMATION.Oid;
        st = HandleSetOid(ad, req);
    } else if (req->RequestType == NdisRequestMethod) {
        oid = req->DATA.METHOD_INFORMATION.Oid;
        if (oid == OID_DOT11_RESET_REQUEST) {
            ad->Connected = FALSE;
            if (req->DATA.METHOD_INFORMATION.OutputBufferLength >= 8u) {
                struct { ULONG uStatusType; NDIS_STATUS ndisStatus; } ind;
                ind.uStatusType = 4u; /* DOT11_STATUS_RESET_CONFIRM */
                ind.ndisStatus  = NDIS_STATUS_SUCCESS;
                WifiMemCopy(req->DATA.METHOD_INFORMATION.InformationBuffer, &ind, sizeof(ind));
                req->DATA.METHOD_INFORMATION.BytesWritten = (ULONG)sizeof(ind);
                st = NDIS_STATUS_SUCCESS;
            } else {
                req->DATA.METHOD_INFORMATION.BytesNeeded = 8u;
                st = NDIS_STATUS_BUFFER_TOO_SHORT;
            }
        } else if (oid == OID_DOT11_ENUM_BSS_LIST) {
            req->DATA.METHOD_INFORMATION.BytesRead = req->DATA.METHOD_INFORMATION.InputBufferLength;
            st = FillEnumBssList(
                ad,
                req->DATA.METHOD_INFORMATION.InformationBuffer,
                req->DATA.METHOD_INFORMATION.OutputBufferLength,
                &req->DATA.METHOD_INFORMATION.BytesWritten,
                &req->DATA.METHOD_INFORMATION.BytesNeeded
            );
        }
    }

    if ((oid & 0xFF000000u) == 0x0D000000u || (oid & 0xFF000000u) == 0x0E000000u) {
        ad->OidDot11Count++;
        ad->OidLastDot11 = oid;
    }
    /* Capture first 16 distinct OIDs received for NDIS / WlanSvc bring-up telemetry */
    {
        static ULONG s_SeenOids[16] = { 0 };
        static ULONG s_SeenCnt = 0u;
        static const WCHAR *const kSeenNames[16] = {
            L"OidSeen0",  L"OidSeen1",  L"OidSeen2",  L"OidSeen3",
            L"OidSeen4",  L"OidSeen5",  L"OidSeen6",  L"OidSeen7",
            L"OidSeen8",  L"OidSeen9",  L"OidSeen10", L"OidSeen11",
            L"OidSeen12", L"OidSeen13", L"OidSeen14", L"OidSeen15"
        };
        if (oid != 0u && s_SeenCnt < 16u) {
            BOOLEAN dup = FALSE;
            for (ULONG i = 0; i < s_SeenCnt; i++) {
                if (s_SeenOids[i] == oid) { dup = TRUE; break; }
            }
            if (!dup) {
                ULONG idx = s_SeenCnt++;
                s_SeenOids[idx] = oid;
                WifiWriteDebugDword(kSeenNames[idx], oid);
            }
        }
    }
    if (st != NDIS_STATUS_SUCCESS && st != NDIS_STATUS_BUFFER_TOO_SHORT) {
        ad->OidLastFail     = oid;
        ad->OidLastFailType = req->RequestType;
        if (ad->OidDiagWrites < 8u) {
            ad->OidDiagWrites++;
            WifiWriteDebugDword(L"OidTotalCount",   ad->OidTotalCount);
            WifiWriteDebugDword(L"OidDot11Count",   ad->OidDot11Count);
            WifiWriteDebugDword(L"OidLastDot11",    ad->OidLastDot11);
            WifiWriteDebugDword(L"OidLastFail",     ad->OidLastFail);
            WifiWriteDebugDword(L"OidLastFailType", ad->OidLastFailType);
        }
    } else if (ad->OidDot11Count == 1u || ad->OidDot11Count == 10u || ad->OidDot11Count == 30u) {
        WifiWriteDebugDword(L"OidTotalCount", ad->OidTotalCount);
        WifiWriteDebugDword(L"OidDot11Count", ad->OidDot11Count);
        WifiWriteDebugDword(L"OidLastDot11",  ad->OidLastDot11);
    }
    return st;
}

static VOID MiniportCancelOidRequest(NDIS_HANDLE ctx, PVOID reqId) {
    (void)ctx; (void)reqId;
}

/* =========================================================================
 * NDIS 6.30 TX / RX Data Path
 * ========================================================================= */
static VOID MiniportSendNetBufferLists(NDIS_HANDLE ctx, PNET_BUFFER_LIST nblList,
                                       ULONG portNum, ULONG sendFlags) {
    (void)portNum;
    PHAOTIAN_WIFI_ADAPTER ad = (PHAOTIAN_WIFI_ADAPTER)ctx;
    UCHAR txBuf[2400];

    for (PNET_BUFFER_LIST nbl = nblList; nbl != NULL; nbl = nbl->Next) {
        NDIS_STATUS st = ad->Paused ? NDIS_STATUS_PAUSED : NDIS_STATUS_SUCCESS;
        if (st == NDIS_STATUS_SUCCESS) {
            for (PNET_BUFFER nb = nbl->FirstNetBuffer; nb != NULL; nb = nb->Next) {
                ULONG total = nb->DataLength;
                if (total > 0 && total <= sizeof(txBuf)) {
                    ULONG copied = 0;
                    PMDL mdl = nb->CurrentMdl;
                    ULONG mdlOff = nb->CurrentMdlOffset;
                    while (mdl && copied < total) {
                        PVOID sysVa = (mdl->MdlFlags & (MDL_MAPPED_TO_SYSTEM_VA | MDL_SOURCE_IS_NONPAGED_POOL))
                            ? mdl->MappedSystemVa
                            : MmMapLockedPagesSpecifyCache(mdl, KernelMode, MmCached, NULL, FALSE, 16u);
                        if (!sysVa) break;
                        ULONG avail = (mdl->ByteCount > mdlOff) ? (mdl->ByteCount - mdlOff) : 0u;
                        ULONG take = (total - copied < avail) ? (total - copied) : avail;
                        if (take > 0) {
                            WifiMemCopy(txBuf + copied, (const UCHAR *)sysVa + mdlOff, take);
                            copied += take;
                        }
                        mdlOff = 0u;
                        mdl = mdl->Next;
                    }
                    if (copied > 0 && PeachHwSendFrame(ad, txBuf, copied)) {
                        ad->TxOk++;
                    } else {
                        ad->TxErr++;
                    }
                }
            }
        }
        nbl->Status = st;
    }
    NdisMSendNetBufferListsComplete(ad->MiniportAdapterHandle, nblList, sendFlags & 1u);
}

static VOID MiniportReturnNetBufferLists(NDIS_HANDLE ctx, PNET_BUFFER_LIST nblList, ULONG flags) {
    (void)ctx; (void)flags;
    PNET_BUFFER_LIST cur = nblList;
    while (cur) {
        PNET_BUFFER_LIST nxt = cur->Next;
        PVOID buf = cur->MiniportReserved[0];
        PMDL  mdl = (PMDL)cur->MiniportReserved[1];
        NdisFreeNetBufferList(cur);
        if (mdl) NdisFreeMdl(mdl);
        if (buf) ExFreePoolWithTag(buf, 0x58524854u);
        cur = nxt;
    }
}

static VOID MiniportCancelSend(NDIS_HANDLE ctx, PVOID cancelId) { (void)ctx; (void)cancelId; }
static NDIS_STATUS MiniportPause(NDIS_HANDLE ctx, PNDIS_MINIPORT_PAUSE_PARAMETERS p) {
    (void)p;
    ((PHAOTIAN_WIFI_ADAPTER)ctx)->Paused = TRUE;
    static ULONG s_PauseCnt = 0u;
    s_PauseCnt++;
    if (s_PauseCnt <= 2u) WifiWriteDebugDword(L"MiniportPauseCalled", s_PauseCnt);
    return NDIS_STATUS_SUCCESS;
}
static NDIS_STATUS MiniportRestart(NDIS_HANDLE ctx, PNDIS_MINIPORT_RESTART_PARAMETERS p) {
    (void)p;
    ((PHAOTIAN_WIFI_ADAPTER)ctx)->Paused = FALSE;
    static ULONG s_RestartCnt = 0u;
    s_RestartCnt++;
    if (s_RestartCnt <= 2u) {
        WifiWriteDebugDword(L"MiniportRestartCalled", s_RestartCnt);
    }
    return NDIS_STATUS_SUCCESS;
}
static BOOLEAN MiniportCheckForHang(NDIS_HANDLE ctx) { (void)ctx; return FALSE; }
static NDIS_STATUS MiniportReset(NDIS_HANDLE ctx, PBOOLEAN addressingReset) {
    (void)ctx;
    *addressingReset = FALSE;
    return NDIS_STATUS_SUCCESS;
}
static VOID MiniportDevicePnPEvent(NDIS_HANDLE ctx, PVOID pnpEvent) {
    (void)ctx;
    static ULONG s_PnpCnt = 0u;
    s_PnpCnt++;
    if (s_PnpCnt <= 4u && pnpEvent) {
        /* NET_DEVICE_PNP_EVENT: +0x00 Header (4B), +0x04 PortNumber (4B), +0x08 DevicePnPEvent (4B) */
        WifiWriteDebugDword(L"MiniportPnpEvent", *(const ULONG *)((const UCHAR *)pnpEvent + 8u));
    }
}
static VOID MiniportShutdown(NDIS_HANDLE ctx, ULONG action) { (void)ctx; (void)action; }

/* =========================================================================
 * MiniportInitializeEx & MiniportHaltEx
 * ========================================================================= */
static void InitNative80211StaticAttributes(void) {
    WifiMemZero(g_PhyAttrs, sizeof(g_PhyAttrs));
    for (ULONG i = 0; i < 2u; i++) {
        g_PhyAttrs[i].Header.Type         = NDIS_OBJECT_TYPE_DEFAULT;
        g_PhyAttrs[i].Header.Revision     = 1u;
        g_PhyAttrs[i].Header.Size         = (USHORT)sizeof(DOT11_PHY_ATTRIBUTES);
        g_PhyAttrs[i].PhyType             = (i == 0u) ? DOT11_PHY_TYPE_ERP : DOT11_PHY_TYPE_OFDM;
        g_PhyAttrs[i].bHardwarePhyState   = TRUE;
        g_PhyAttrs[i].bSoftwarePhyState   = TRUE;
        g_PhyAttrs[i].uMPDUMaxLength      = 2346u;
        g_PhyAttrs[i].TempType            = 1u;
        g_PhyAttrs[i].DiversitySupport    = 3u;
        if (i == 0u) {
            g_PhyAttrs[i].ERPAttributes.HRDSSSAttributes.bShortPreambleOptionImplemented = TRUE;
            g_PhyAttrs[i].ERPAttributes.HRDSSSAttributes.uHRCCAModeSupported = 1u;
            g_PhyAttrs[i].ERPAttributes.bShortSlotTimeOptionImplemented = TRUE;
        } else {
            g_PhyAttrs[i].OFDMAttributes.uFrequencyBandsSupported = 0x1Fu;
        }
        g_PhyAttrs[i].uNumberSupportedPowerLevels = 1u;
        g_PhyAttrs[i].TxPowerLevels[0]    = 100u;
        static const UCHAR rates[] = { 2, 4, 11, 22, 12, 18, 24, 36, 48, 72, 96, 108 };
        g_PhyAttrs[i].uNumDataRateMappingEntries = (ULONG)sizeof(rates);
        for (ULONG r = 0; r < sizeof(rates); r++) {
            g_PhyAttrs[i].DataRateMappingEntries[r].ucDataRateIndex = rates[r];
            g_PhyAttrs[i].DataRateMappingEntries[r].ucDataRateFlag  = 0u;
            g_PhyAttrs[i].DataRateMappingEntries[r].usDataRateValue = (USHORT)rates[r];
            g_PhyAttrs[i].SupportedDataRatesValue.ucSupportedTxDataRatesValue[r] = rates[r];
            g_PhyAttrs[i].SupportedDataRatesValue.ucSupportedRxDataRatesValue[r] = rates[r];
        }
    }

    WifiMemZero(&g_ExtStaAttrs, sizeof(g_ExtStaAttrs));
    g_ExtStaAttrs.Header.Type                     = NDIS_OBJECT_TYPE_DEFAULT;
    g_ExtStaAttrs.Header.Revision                 = 3u;
    g_ExtStaAttrs.Header.Size                     = (USHORT)sizeof(DOT11_EXTSTA_ATTRIBUTES);
    g_ExtStaAttrs.uScanSSIDListSize               = 4u;
    g_ExtStaAttrs.uDesiredBSSIDListSize           = 8u;
    g_ExtStaAttrs.uDesiredSSIDListSize            = 1u;
    g_ExtStaAttrs.uExcludedMacAddressListSize     = 4u;
    g_ExtStaAttrs.uPrivacyExemptionListSize       = 32u;
    g_ExtStaAttrs.uKeyMappingTableSize            = 32u;
    g_ExtStaAttrs.uDefaultKeyTableSize            = 4u;
    g_ExtStaAttrs.uWEPKeyValueMaxLength           = 13u;
    g_ExtStaAttrs.uPMKIDCacheSize                 = 16u;
    g_ExtStaAttrs.uMaxNumPerSTADefaultKeyTables   = 16u;
    g_ExtStaAttrs.uNumSupportedCountryOrRegionStrings = 2u;
    g_ExtStaAttrs.pSupportedCountryOrRegionStrings    = g_SupportedCountries;
    g_ExtStaAttrs.uInfraNumSupportedUcastAlgoPairs = (ULONG)(sizeof(g_UcastPairs) / sizeof(g_UcastPairs[0]));
    g_ExtStaAttrs.pInfraSupportedUcastAlgoPairs    = g_UcastPairs;
    g_ExtStaAttrs.uInfraNumSupportedMcastAlgoPairs = (ULONG)(sizeof(g_McastPairs) / sizeof(g_McastPairs[0]));
    g_ExtStaAttrs.pInfraSupportedMcastAlgoPairs    = g_McastPairs;
    g_ExtStaAttrs.uAdhocNumSupportedUcastAlgoPairs = 1u;
    g_ExtStaAttrs.pAdhocSupportedUcastAlgoPairs    = &g_UcastPairs[0];
    g_ExtStaAttrs.uAdhocNumSupportedMcastAlgoPairs = 1u;
    g_ExtStaAttrs.pAdhocSupportedMcastAlgoPairs    = &g_McastPairs[0];
    g_ExtStaAttrs.bAutoPowerSaveMode               = TRUE;
    g_ExtStaAttrs.bMFPCapable                      = TRUE;
    g_ExtStaAttrs.uInfraNumSupportedMcastMgmtAlgoPairs = (ULONG)(sizeof(g_McastMgmtPairs) / sizeof(g_McastMgmtPairs[0]));
    g_ExtStaAttrs.pInfraSupportedMcastMgmtAlgoPairs    = g_McastMgmtPairs;
}

static NDIS_STATUS MiniportInitializeEx(NDIS_HANDLE adapterHandle, NDIS_HANDLE driverCtx,
                                        PNDIS_MINIPORT_INIT_PARAMETERS initParams) {
    (void)driverCtx;
    PHAOTIAN_WIFI_ADAPTER ad = (PHAOTIAN_WIFI_ADAPTER)ExAllocatePool2(
        0x0000000000000040ULL, sizeof(HAOTIAN_WIFI_ADAPTER), 0x46574854u);
    if (!ad) return NDIS_STATUS_RESOURCES;
    WifiMemZero(ad, sizeof(*ad));

    ad->MiniportAdapterHandle = adapterHandle;
    ad->InitStage             = 1u;
    ad->OpMode                = DOT11_OPERATION_MODE_EXTENSIBLE_STATION;
    ad->DesiredBssType        = DOT11_BSS_TYPE_INFRASTRUCTURE;
    ad->AuthAlgo              = DOT11_AUTH_ALGO_RSNA_PSK;
    ad->UnicastCipher         = DOT11_CIPHER_ALGO_CCMP;
    ad->MulticastCipher       = DOT11_CIPHER_ALGO_CCMP;
    ad->RadioOn               = TRUE;
    ad->CurrentChannel        = 1u;

    /* Locally-administered default MAC (overridden by WMI_READY OTP MAC when available) */
    static const UCHAR kDefMac[6] = { 0x02, 0x15, 0x87, 0x50, 0x78, 0x61 };
    WifiMemCopy(ad->PermanentMac, kDefMac, 6u);
    WifiMemCopy(ad->CurrentMac,   kDefMac, 6u);

    KeInitializeSpinLock(&ad->WindowLock);
    KeInitializeSpinLock(&ad->BssLock);
    KeInitializeEvent(&ad->WorkerEvent, NotificationEvent, FALSE);
    KeInitializeEvent(&ad->StopEvent, NotificationEvent, FALSE);

    NdisMGetDeviceProperty(adapterHandle, &ad->PhysicalDeviceObject, &ad->DeviceObject, NULL, NULL, NULL);

    /* Extract BAR0 MMIO (first memory resource) and optional ACPI CFG0 (second memory resource) */
    if (initParams && initParams->AllocatedResources) {
        PCM_PARTIAL_RESOURCE_LIST rl = initParams->AllocatedResources;
        for (ULONG i = 0; i < rl->Count; i++) {
            PCM_PARTIAL_RESOURCE_DESCRIPTOR d = &rl->PartialDescriptors[i];
            if (d->Type == CmResourceTypeMemory) {
                if (ad->Bar0Phys.QuadPart == 0) {
                    ad->Bar0Phys = d->u.Memory.Start;
                    ad->Bar0Len  = d->u.Memory.Length;
                } else if (ad->Cfg0Phys.QuadPart == 0) {
                    ad->Cfg0Phys = d->u.Memory.Start;
                    ad->Cfg0Len  = d->u.Memory.Length;
                }
            }
        }
    }
    if (ad->Bar0Phys.QuadPart != 0 && ad->Bar0Len > 0) {
        ad->Bar0Va = (volatile uint8_t *)MmMapIoSpace(ad->Bar0Phys, ad->Bar0Len, MmNonCached);
    }
    if (ad->Cfg0Phys.QuadPart != 0 && ad->Cfg0Len >= 0x100u) {
        ad->Cfg0Va = (volatile uint8_t *)MmMapIoSpace(ad->Cfg0Phys, ad->Cfg0Len, MmNonCached);
    }

    /* 1. Registration attributes */
    NDIS_MINIPORT_ADAPTER_REGISTRATION_ATTRIBUTES reg;
    WifiMemZero(&reg, sizeof(reg));
    reg.Header.Type               = NDIS_OBJECT_TYPE_MINIPORT_ADAPTER_REGISTRATION_ATTRIBUTES;
    reg.Header.Revision           = NDIS_MINIPORT_ADAPTER_REGISTRATION_ATTRIBUTES_REVISION_1;
    reg.Header.Size               = (USHORT)sizeof(reg);
    reg.MiniportAdapterContext    = ad;
    reg.AttributeFlags            = NDIS_MINIPORT_ATTRIBUTES_HARDWARE_DEVICE |
                                    NDIS_MINIPORT_ATTRIBUTES_BUS_MASTER |
                                    NDIS_MINIPORT_ATTRIBUTES_NO_HALT_ON_SUSPEND |
                                    NDIS_MINIPORT_ATTRIBUTES_SURPRISE_REMOVE_OK;
    reg.CheckForHangTimeInSeconds = 0u;
    reg.InterfaceType             = ad->Cfg0Va ? NdisInterfaceInternal : NdisInterfacePci;
    NDIS_STATUS st = NdisMSetMiniportAttributes(adapterHandle, &reg);
    if (st != NDIS_STATUS_SUCCESS) {
        ad->QmiErrStage = 0x901u; ad->QmiLastErr = (ULONG)st;
        WifiFlushTelemetry(ad);
        ExFreePoolWithTag(ad, 0x46574854u);
        return st;
    }

    /* 2. General attributes (Native 802.11) */
    NDIS_MINIPORT_ADAPTER_GENERAL_ATTRIBUTES gen;
    WifiMemZero(&gen, sizeof(gen));
    gen.Header.Type            = NDIS_OBJECT_TYPE_MINIPORT_ADAPTER_GENERAL_ATTRIBUTES;
    gen.Header.Revision        = NDIS_MINIPORT_ADAPTER_GENERAL_ATTRIBUTES_REVISION_2;
    gen.Header.Size            = (USHORT)sizeof(gen);
    gen.MediaType              = NdisMediumNative802_11;
    gen.PhysicalMediumType     = NdisPhysicalMediumNative802_11;
    gen.MtuSize                = 1500u;
    gen.MaxXmitLinkSpeed       = 2402000000ULL;
    gen.MaxRcvLinkSpeed        = 2402000000ULL;
    gen.XmitLinkSpeed          = 866700000ULL;
    gen.RcvLinkSpeed           = 866700000ULL;
    gen.MediaConnectState      = MediaConnectStateDisconnected;
    gen.MediaDuplexState       = MediaDuplexStateFull;
    gen.LookaheadSize          = 1500u;
    gen.MacOptions             = NDIS_MAC_OPTION_COPY_LOOKAHEAD_DATA |
                                 NDIS_MAC_OPTION_TRANSFERS_NOT_PEND |
                                 NDIS_MAC_OPTION_NO_LOOPBACK;
    gen.SupportedPacketFilters = NDIS_PACKET_TYPE_DIRECTED | NDIS_PACKET_TYPE_MULTICAST |
                                 NDIS_PACKET_TYPE_ALL_MULTICAST | NDIS_PACKET_TYPE_BROADCAST |
                                 NDIS_PACKET_TYPE_PROMISCUOUS |
                                 NDIS_PACKET_TYPE_802_11_DIRECTED_DATA | NDIS_PACKET_TYPE_802_11_BROADCAST_DATA |
                                 NDIS_PACKET_TYPE_802_11_MULTICAST_DATA | NDIS_PACKET_TYPE_802_11_ALL_MULTICAST_DATA |
                                 NDIS_PACKET_TYPE_802_11_PROMISCUOUS_DATA |
                                 NDIS_PACKET_TYPE_802_11_DIRECTED_MGMT | NDIS_PACKET_TYPE_802_11_BROADCAST_MGMT |
                                 NDIS_PACKET_TYPE_802_11_MULTICAST_MGMT | NDIS_PACKET_TYPE_802_11_ALL_MULTICAST_MGMT |
                                 NDIS_PACKET_TYPE_802_11_PROMISCUOUS_MGMT |
                                 NDIS_PACKET_TYPE_802_11_DIRECTED_CTRL | NDIS_PACKET_TYPE_802_11_BROADCAST_CTRL |
                                 NDIS_PACKET_TYPE_802_11_PROMISCUOUS_CTRL;
    gen.MaxMulticastListSize   = 32u;
    gen.MacAddressLength       = 6u;
    WifiMemCopy(gen.PermanentMacAddress, ad->PermanentMac, 6u);
    WifiMemCopy(gen.CurrentMacAddress,   ad->CurrentMac,   6u);
    gen.AccessType             = NET_IF_ACCESS_BROADCAST;
    gen.DirectionType          = NET_IF_DIRECTION_SENDRECEIVE;
    gen.ConnectionType         = NET_IF_CONNECTION_DEDICATED;
    gen.IfType                 = IF_TYPE_IEEE80211;
    gen.IfConnectorPresent     = TRUE;
    gen.SupportedStatistics    = 0x000001FFu;
    gen.SupportedOidList       = g_SupportedOids;
    gen.SupportedOidListLength = sizeof(g_SupportedOids);

    st = NdisMSetMiniportAttributes(adapterHandle, &gen);
    if (st != NDIS_STATUS_SUCCESS) {
        ad->QmiErrStage = 0x902u; ad->QmiLastErr = (ULONG)st;
        WifiFlushTelemetry(ad);
        ExFreePoolWithTag(ad, 0x46574854u);
        return st;
    }

    /* 3. Native 802.11 ExtSTA attributes */
    InitNative80211StaticAttributes();
    NDIS_MINIPORT_ADAPTER_NATIVE_802_11_ATTRIBUTES n80211;
    WifiMemZero(&n80211, sizeof(n80211));
    n80211.Header.Type            = NDIS_OBJECT_TYPE_MINIPORT_ADAPTER_NATIVE_802_11_ATTRIBUTES;
    n80211.Header.Revision        = NDIS_MINIPORT_ADAPTER_NATIVE_802_11_ATTRIBUTES_REVISION_3;
    n80211.Header.Size            = (USHORT)sizeof(n80211);
    n80211.OpModeCapability       = DOT11_OPERATION_MODE_EXTENSIBLE_STATION;
    n80211.NumOfTXBuffers         = 64u;
    n80211.NumOfRXBuffers         = 64u;
    n80211.MultiDomainCapabilityImplemented = TRUE;
    n80211.NumSupportedPhys       = 2u;
    n80211.SupportedPhyAttributes = g_PhyAttrs;
    n80211.ExtSTAAttributes       = &g_ExtStaAttrs;
    NDIS_STATUS n80211St = NdisMSetMiniportAttributes(adapterHandle, &n80211);
    WifiWriteDebugDword(L"Native80211AttrSt", (ULONG)n80211St);

    /* 4. Allocate RX NET_BUFFER_LIST pool */
    NET_BUFFER_LIST_POOL_PARAMETERS poolP;
    WifiMemZero(&poolP, sizeof(poolP));
    poolP.Header.Type        = NDIS_OBJECT_TYPE_DEFAULT;
    poolP.Header.Revision    = 1u;
    poolP.Header.Size        = (USHORT)sizeof(poolP);
    poolP.fAllocateNetBuffer = TRUE;
    poolP.PoolTag            = 0x504E4854u;
    ad->RxNblPool = NdisAllocateNetBufferListPool(adapterHandle, &poolP);

    /* 5. Register MSI / INTx interrupt only in PCI mode (ACPI mode is poll-driven with INTx masked) */
    if (!ad->Cfg0Va) {
        NDIS_MINIPORT_INTERRUPT_CHARACTERISTICS intr;
        WifiMemZero(&intr, sizeof(intr));
        intr.Header.Type                    = NDIS_OBJECT_TYPE_MINIPORT_INTERRUPT;
        intr.Header.Revision                = NDIS_MINIPORT_INTERRUPT_CHARACTERISTICS_REVISION_1;
        intr.Header.Size                    = (USHORT)sizeof(intr);
        intr.InterruptHandler               = (PVOID)MiniportIsr;
        intr.InterruptDpcHandler            = (PVOID)MiniportDpc;
        intr.DisableInterruptHandler        = (PVOID)MiniportDisableInt;
        intr.EnableInterruptHandler         = (PVOID)MiniportEnableInt;
        intr.MsiSupported                   = TRUE;
        intr.MsiSyncWithAllMessages         = TRUE;
        intr.MessageInterruptHandler        = (PVOID)MiniportMsgIsr;
        intr.MessageInterruptDpcHandler     = (PVOID)MiniportMsgDpc;
        intr.DisableMessageInterruptHandler = (PVOID)MiniportDisableMsgInt;
        intr.EnableMessageInterruptHandler  = (PVOID)MiniportEnableMsgInt;
        (void)NdisMRegisterInterruptEx(adapterHandle, ad, &intr, &ad->InterruptHandle);
    }

    /* 6. Launch background bring-up & event worker thread (never stalls PnP) */
    static ULONG s_InitCnt = 0u;
    s_InitCnt++;
    WifiWriteDebugDword(L"MiniportInitCount", s_InitCnt);
    ad->InitStage = 5u;
    if (s_InitCnt == 1u) {
        WifiFlushTelemetry(ad);
    }
    if (NT_SUCCESS(PsCreateSystemThread(&ad->WorkerThreadHandle, 0x001F03FFu, NULL, NULL, NULL,
                                        (PVOID)PeachWorkerThread, ad))) {
        ObReferenceObjectByHandle(ad->WorkerThreadHandle, 0x00100000u, NULL, KernelMode,
                                  &ad->WorkerThreadObj, NULL);
    }

    return NDIS_STATUS_SUCCESS;
}

static VOID MiniportHaltEx(NDIS_HANDLE ctx, ULONG haltAction) {
    (void)haltAction;
    static ULONG s_HaltCnt = 0u;
    s_HaltCnt++;
    WifiWriteDebugDword(L"MiniportHaltCount", s_HaltCnt);
    PHAOTIAN_WIFI_ADAPTER ad = (PHAOTIAN_WIFI_ADAPTER)ctx;
    if (!ad) return;
    ad->Stopping = TRUE;
    KeSetEvent(&ad->StopEvent, 0, FALSE);
    KeSetEvent(&ad->WorkerEvent, 0, FALSE);
    if (ad->WorkerThreadObj) {
        KeWaitForSingleObject(ad->WorkerThreadObj, Executive, KernelMode, FALSE, NULL);
        ObfDereferenceObject(ad->WorkerThreadObj);
        ad->WorkerThreadObj = NULL;
    }
    if (ad->WorkerThreadHandle) {
        ZwClose(ad->WorkerThreadHandle);
        ad->WorkerThreadHandle = NULL;
    }
    if (ad->InterruptHandle) {
        NdisMDeregisterInterruptEx(ad->InterruptHandle);
        ad->InterruptHandle = NULL;
    }
    if (ad->RxNblPool) {
        NdisFreeNetBufferListPool(ad->RxNblPool);
        ad->RxNblPool = NULL;
    }
    PeachHwShutdown(ad);
    ExFreePoolWithTag(ad, 0x46574854u);
}

static VOID MiniportUnload(PVOID driverObj) {
    (void)driverObj;
    if (g_MiniportDriverHandle) {
        NdisMDeregisterMiniportDriver(g_MiniportDriverHandle);
        g_MiniportDriverHandle = NULL;
    }
}

NTSTATUS DriverEntry(PVOID DriverObject, PUNICODE_STRING RegistryPath) {
    NDIS_MINIPORT_DRIVER_CHARACTERISTICS ch;
    WifiMemZero(&ch, sizeof(ch));
    ch.Header.Type                  = NDIS_OBJECT_TYPE_MINIPORT_DRIVER_CHARACTERISTICS;
    ch.Header.Revision              = NDIS_MINIPORT_DRIVER_CHARACTERISTICS_REVISION_2;
    ch.Header.Size                  = (USHORT)sizeof(ch);
    ch.MajorNdisVersion             = 6u;
    ch.MinorNdisVersion             = 30u;
    ch.MajorDriverVersion           = 1u;
    ch.MinorDriverVersion           = 0u;
    ch.InitializeHandlerEx          = (PVOID)MiniportInitializeEx;
    ch.HaltHandlerEx                = (PVOID)MiniportHaltEx;
    ch.UnloadHandler                = (PVOID)MiniportUnload;
    ch.PauseHandler                 = (PVOID)MiniportPause;
    ch.RestartHandler               = (PVOID)MiniportRestart;
    ch.OidRequestHandler            = (PVOID)MiniportOidRequest;
    ch.SendNetBufferListsHandler    = (PVOID)MiniportSendNetBufferLists;
    ch.ReturnNetBufferListsHandler  = (PVOID)MiniportReturnNetBufferLists;
    ch.CancelSendHandler            = (PVOID)MiniportCancelSend;
    ch.CheckForHangHandlerEx        = (PVOID)MiniportCheckForHang;
    ch.ResetHandlerEx               = (PVOID)MiniportReset;
    ch.DevicePnPEventNotifyHandler  = (PVOID)MiniportDevicePnPEvent;
    ch.ShutdownHandlerEx            = (PVOID)MiniportShutdown;
    ch.CancelOidRequestHandler      = (PVOID)MiniportCancelOidRequest;
    ch.DirectOidRequestHandler      = (PVOID)MiniportOidRequest;
    ch.CancelDirectOidRequestHandler = (PVOID)MiniportCancelOidRequest;

    WifiWriteDebugDword(L"DriverEntryCalled", 1u);
    WifiWriteDebugDword(L"WifiBuildRev", 202612104u);
    NDIS_STATUS st = NdisMRegisterMiniportDriver(DriverObject, RegistryPath, NULL, &ch,
                                                 &g_MiniportDriverHandle);
    WifiWriteDebugDword(L"DriverEntryStatus", (ULONG)st);
    return st;
}
