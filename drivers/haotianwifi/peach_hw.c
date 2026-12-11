/* SPDX-License-Identifier: BSD-2-Clause-Patent
 *
 * peach_hw.c - Qualcomm Peach v2 (WCN7861, PCI 17cb:110e) Hardware Engine:
 *   - QCC2072/Peach dynamic BAR0 windowing (0x3278)
 *   - AOSS QMP OL-CPR dynamic PDC voltage votes
 *   - MHI v2 + BHI/BHIE firmware loading (amss20.bin)
 *   - QRTR v1 + QMI WLFW (0x0045:0x02) full Peach boot FSM
 *   - WCN7850 9-pipe Copy Engine + HTC + WMI scan/connect/key/TX/RX
 */
#include "haotianwifi.h"

/* =========================================================================
 * Low-level MMIO, Memory & Barrier Helpers
 * ========================================================================= */
static inline void WifiDmb(void) {
    __asm__ __volatile__("dmb sy" ::: "memory");
}

static inline uint32_t RawRead32(volatile uint8_t *base, ULONG off) {
    uint32_t v = *(volatile uint32_t *)(base + off);
    __asm__ __volatile__("dmb ld" ::: "memory");
    return v;
}

static inline void RawWrite32(volatile uint8_t *base, ULONG off, uint32_t v) {
    __asm__ __volatile__("dmb st" ::: "memory");
    *(volatile uint32_t *)(base + off) = v;
}

uint32_t PeachRead32(PHAOTIAN_WIFI_ADAPTER ad, ULONG reg) {
    if (!ad->Bar0Va) return 0xFFFFFFFFu;
    if (reg < PEACH_WINDOW_START) {
        return RawRead32(ad->Bar0Va, reg);
    }
    KIRQL irql = KeAcquireSpinLockRaiseToDpc(&ad->WindowLock);
    ULONG win = (reg >> PEACH_WINDOW_SHIFT) & PEACH_WINDOW_VALUE_MASK;
    if (ad->CachedWindow != win) {
        RawWrite32(ad->Bar0Va, PEACH_WINDOW_REG_ADDR, PEACH_WINDOW_ENABLE_BIT | win);
        (void)RawRead32(ad->Bar0Va, PEACH_WINDOW_REG_ADDR);
        ad->CachedWindow = win;
    }
    ULONG off = PEACH_WINDOW_START + (reg & PEACH_WINDOW_RANGE_MASK);
    uint32_t val = (off + 4u <= ad->Bar0Len) ? RawRead32(ad->Bar0Va, off) : 0xFFFFFFFFu;
    KeReleaseSpinLock(&ad->WindowLock, irql);
    return val;
}

void PeachWrite32(PHAOTIAN_WIFI_ADAPTER ad, ULONG reg, uint32_t val) {
    if (!ad->Bar0Va) return;
    if (reg < PEACH_WINDOW_START) {
        RawWrite32(ad->Bar0Va, reg, val);
        return;
    }
    KIRQL irql = KeAcquireSpinLockRaiseToDpc(&ad->WindowLock);
    ULONG win = (reg >> PEACH_WINDOW_SHIFT) & PEACH_WINDOW_VALUE_MASK;
    if (ad->CachedWindow != win) {
        RawWrite32(ad->Bar0Va, PEACH_WINDOW_REG_ADDR, PEACH_WINDOW_ENABLE_BIT | win);
        (void)RawRead32(ad->Bar0Va, PEACH_WINDOW_REG_ADDR);
        ad->CachedWindow = win;
    }
    ULONG off = PEACH_WINDOW_START + (reg & PEACH_WINDOW_RANGE_MASK);
    if (off + 4u <= ad->Bar0Len) {
        RawWrite32(ad->Bar0Va, off, val);
    }
    KeReleaseSpinLock(&ad->WindowLock, irql);
}

static BOOLEAN PeachAllocDma(HAOTIAN_DMA_BUF *buf, ULONG size, BOOLEAN low32) {
    PHYSICAL_ADDRESS lo, hi, bound;
    bound.QuadPart = 0;
    ULONG allocSz  = (size + 4095u) & ~4095u;
    if (allocSz == 0) allocSz = 4096u;
    /* Stock dtbo cnss_pci0_iommu_region_partition excludes [0..0x17FFFFFF] and
     * [0xB0000000..0xFFFFFFFF] (smmu_iova_ipa = 0xB0000000). On SM8750, allocating
     * at 0xF8163000 (>= 0xB0000000) caused Peach v2 PBL BhiErrCode = 0xEF0E0003!
     * Allocate inside [0x80000000..0xAFFFFFFF] first (valid Peach DMA window). */
    PVOID va = NULL;
    if (low32) {
        lo.QuadPart = 0x80000000LL;
        hi.QuadPart = 0xAFFFFFFFLL;
        va = MmAllocateContiguousMemorySpecifyCache(allocSz, lo, hi, bound, MmNonCached);
        if (!va) {
            lo.QuadPart = 0x18000000LL;
            hi.QuadPart = 0xAFFFFFFFLL;
            va = MmAllocateContiguousMemorySpecifyCache(allocSz, lo, hi, bound, MmNonCached);
        }
        if (!va) {
            lo.QuadPart = 0LL;
            hi.QuadPart = 0xFFFFFFFFLL;
            va = MmAllocateContiguousMemorySpecifyCache(allocSz, lo, hi, bound, MmNonCached);
        }
    }
    if (!va) {
        lo.QuadPart = 0LL;
        hi.QuadPart = 0xFFFFFFFFFLL;
        va = MmAllocateContiguousMemorySpecifyCache(allocSz, lo, hi, bound, MmNonCached);
    }
    if (!va) {
        WifiMemZero(buf, sizeof(*buf));
        return FALSE;
    }
    WifiMemZero(va, allocSz);
    buf->Va   = va;
    buf->Pa   = MmGetPhysicalAddress(va);
    buf->Size = allocSz;
    return TRUE;
}

static void PeachFreeDma(HAOTIAN_DMA_BUF *buf) {
    if (buf->Va) {
        MmFreeContiguousMemory(buf->Va);
    }
    WifiMemZero(buf, sizeof(*buf));
}

/* =========================================================================
 * Firmware File Loader (\SystemRoot\System32\drivers\haotian_fw\peach\<file>)
 * ========================================================================= */
static BOOLEAN PeachLoadFirmwareFile(const WCHAR *ntPath, PVOID *outBuf, ULONG *outLen) {
    UNICODE_STRING path;
    OBJECT_ATTRIBUTES oa;
    IO_STATUS_BLOCK iosb;
    HANDLE hFile = NULL;
    FILE_STANDARD_INFORMATION fsi;

    *outBuf = NULL;
    *outLen = 0;

    RtlInitUnicodeString(&path, ntPath);
    WifiMemZero(&oa, sizeof(oa));
    oa.Length     = sizeof(oa);
    oa.ObjectName = &path;
    oa.Attributes = OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE;

    NTSTATUS st = ZwCreateFile(&hFile, GENERIC_READ, &oa, &iosb, NULL, 0,
                               FILE_SHARE_READ, FILE_OPEN,
                               FILE_SYNCHRONOUS_IO_NONALERT | FILE_NON_DIRECTORY_FILE,
                               NULL, 0);
    if (!NT_SUCCESS(st) || !hFile) {
        return FALSE;
    }

    WifiMemZero(&fsi, sizeof(fsi));
    st = ZwQueryInformationFile(hFile, &iosb, &fsi, sizeof(fsi), FileStandardInformation);
    if (!NT_SUCCESS(st) || fsi.EndOfFile.QuadPart <= 0 || fsi.EndOfFile.QuadPart > (16LL * 1024 * 1024)) {
        ZwClose(hFile);
        return FALSE;
    }

    ULONG fileSize = (ULONG)fsi.EndOfFile.QuadPart;
    PVOID buf = ExAllocatePool2(0x0000000000000040ULL /* POOL_FLAG_NON_PAGED */, fileSize, 0x57464854u);
    if (!buf) {
        ZwClose(hFile);
        return FALSE;
    }

    LARGE_INTEGER off;
    off.QuadPart = 0;
    ULONG totalRead = 0;
    while (totalRead < fileSize) {
        ULONG chunk = fileSize - totalRead;
        st = ZwReadFile(hFile, NULL, NULL, NULL, &iosb,
                        (UCHAR *)buf + totalRead, chunk, &off, NULL);
        if (!NT_SUCCESS(st) || iosb.Information == 0) {
            break;
        }
        totalRead += (ULONG)iosb.Information;
        off.QuadPart = (LONGLONG)totalRead;
    }
    ZwClose(hFile);

    if (totalRead != fileSize) {
        ExFreePoolWithTag(buf, 0x57464854u);
        return FALSE;
    }
    *outBuf = buf;
    *outLen = fileSize;
    return TRUE;
}

/* =========================================================================
 * AOSS QMP OL-CPR Support (Matches HaotianPcieInitDxe & Linux pwrseq-qcom-wcn)
 * ========================================================================= */
#define QMP_MAGIC                0x4D41494Cu
#define QMP_DESC_MAGIC           0x00u
#define QMP_DESC_MCORE_MBOX_SIZE 0x34u
#define QMP_DESC_MCORE_MBOX_OFF  0x38u
#define IPCC_REG_SEND_ID         0x0Cu
#define IPCC_REG_RECV_ID         0x10u

static ULONG WifiStrLen(const char *s) {
    ULONG n = 0;
    while (s[n]) n++;
    return n;
}

static BOOLEAN WifiStrContains(const char *hay, const char *needle) {
    ULONG hl = WifiStrLen(hay), nl = WifiStrLen(needle);
    if (nl == 0 || nl > hl) return FALSE;
    for (ULONG i = 0; i + nl <= hl; i++) {
        if (WifiMemCmp(hay + i, needle, nl) == 0) return TRUE;
    }
    return FALSE;
}

static ULONG WifiFmtU32(char *dst, ULONG val) {
    char tmp[12];
    ULONG n = 0;
    if (val == 0) { dst[0] = '0'; return 1; }
    while (val > 0 && n < 10) {
        tmp[n++] = (char)('0' + (val % 10u));
        val /= 10u;
    }
    for (ULONG i = 0; i < n; i++) dst[i] = tmp[n - 1u - i];
    return n;
}

static BOOLEAN PeachQmpSendString(PHAOTIAN_WIFI_ADAPTER ad, const char *msg) {
    if (!ad->QmpVa) {
        PHYSICAL_ADDRESS pa;
        pa.QuadPart = (LONGLONG)HAOTIAN_AOSS_QMP_PHYS;
        ad->QmpVa = (volatile uint8_t *)MmMapIoSpace(pa, HAOTIAN_AOSS_QMP_SIZE, MmNonCached);
        pa.QuadPart = (LONGLONG)HAOTIAN_IPCC_MPROC_PHYS;
        ad->IpccVa = (volatile uint8_t *)MmMapIoSpace(pa, HAOTIAN_IPCC_MPROC_SIZE, MmNonCached);
    }
    if (!ad->QmpVa || !ad->IpccVa) return FALSE;
    if (RawRead32(ad->QmpVa, QMP_DESC_MAGIC) != QMP_MAGIC) return FALSE;

    ULONG mboxSz  = RawRead32(ad->QmpVa, QMP_DESC_MCORE_MBOX_SIZE);
    ULONG mboxOff = RawRead32(ad->QmpVa, QMP_DESC_MCORE_MBOX_OFF);
    ULONG len = WifiStrLen(msg);
    if (len == 0 || len >= 64u || mboxSz < 64u || mboxOff + 68u > HAOTIAN_AOSS_QMP_SIZE) {
        return FALSE;
    }

    UCHAR buf[64];
    WifiMemZero(buf, sizeof(buf));
    WifiMemCopy(buf, msg, len);
    ULONG padLen = (len + 1u + 3u) & ~3u;
    if (padLen > 64u) padLen = 64u;

    for (ULONG t = 0; t < 200u; t++) {
        if (RawRead32(ad->QmpVa, mboxOff) == 0u) break;
        KeStallExecutionProcessor(50);
    }
    if (RawRead32(ad->QmpVa, mboxOff) != 0u) return FALSE;

    /* Drain any pending IPCC RX tokens before ringing AOSS doorbell */
    for (ULONG d = 0; d < 16u; d++) {
        if (RawRead32(ad->IpccVa, IPCC_REG_RECV_ID) == 0xFFFFFFFFu) break;
    }

    for (ULONG i = 0; i < padLen; i += 4u) {
        uint32_t w = (uint32_t)buf[i] | ((uint32_t)buf[i + 1] << 8) |
                     ((uint32_t)buf[i + 2] << 16) | ((uint32_t)buf[i + 3] << 24);
        RawWrite32(ad->QmpVa, mboxOff + 4u + i, w);
    }
    WifiDmb();
    RawWrite32(ad->QmpVa, mboxOff, padLen);
    WifiDmb();
    RawWrite32(ad->IpccVa, IPCC_REG_SEND_ID, 0u);

    for (ULONG t = 0; t < 200u; t++) {
        if (RawRead32(ad->QmpVa, mboxOff) == 0u) return TRUE;
        KeStallExecutionProcessor(50);
    }
    return FALSE;
}

static void PeachQmpSendPdcVolt(PHAOTIAN_WIFI_ADAPTER ad, const char *ss, const char *rail,
                                const char *seq, ULONG mv) {
    char msg[64];
    ULONG pos = 0;
    const char *p1 = "{class: wlan_pdc, ss: ";
    const char *p2 = ", res: ";
    const char *p3 = ".v, ";
    const char *p4 = ": ";
    ULONG l;
    l = WifiStrLen(p1); WifiMemCopy(msg + pos, p1, l); pos += l;
    l = WifiStrLen(ss); WifiMemCopy(msg + pos, ss, l); pos += l;
    l = WifiStrLen(p2); WifiMemCopy(msg + pos, p2, l); pos += l;
    l = WifiStrLen(rail); WifiMemCopy(msg + pos, rail, l); pos += l;
    l = WifiStrLen(p3); WifiMemCopy(msg + pos, p3, l); pos += l;
    l = WifiStrLen(seq); WifiMemCopy(msg + pos, seq, l); pos += l;
    l = WifiStrLen(p4); WifiMemCopy(msg + pos, p4, l); pos += l;
    pos += WifiFmtU32(msg + pos, mv);
    msg[pos++] = '}';
    msg[pos] = '\0';
    if (PeachQmpSendString(ad, msg)) {
        ad->OlCprCount++;
    }
}

static ULONG PeachAdjustOlCprVolt(ULONG rawMv, ULONG irDrop) {
    ULONG r = (rawMv + 3u) & ~3u;
    if (r < 16u) return 0u;
    return (r - 16u) + irDrop;
}

/* Parse QMI CAP_RESP TLV 0x22 (ol_cpr_cfg) and send dynamic PDC votes */
static void PeachApplyOlCprTlv(PHAOTIAN_WIFI_ADAPTER ad, const UCHAR *tlv, ULONG tlvLen) {
    if (tlvLen < 1u) return;
    ULONG count = tlv[0];
    if (count > 16u) count = 16u;
    ULONG off = 1u;
    /* Each qmi_wlanfw_pmu_param_v01 = 32-byte pin_name + 4*u32 (48 bytes) */
    for (ULONG i = 0; i < count && off + 48u <= tlvLen; i++, off += 48u) {
        char pin[33];
        WifiMemCopy(pin, tlv + off, 32);
        pin[32] = '\0';
        ULONG wakeValid  = *(const uint32_t *)(tlv + off + 32);
        ULONG wakeVolt   = *(const uint32_t *)(tlv + off + 36);
        ULONG sleepValid = *(const uint32_t *)(tlv + off + 40);
        ULONG sleepVolt  = *(const uint32_t *)(tlv + off + 44);

        const char *rail = NULL;
        const char *ss   = "bb";
        if (WifiStrContains(pin, "dig") || WifiStrContains(pin, "DIG") ||
            WifiStrContains(pin, "s5f") || WifiStrContains(pin, "mx") || WifiStrContains(pin, "cx")) {
            rail = "s5f"; ss = "bb";
        } else if (WifiStrContains(pin, "aon") || WifiStrContains(pin, "AON") ||
                   WifiStrContains(pin, "s4d")) {
            rail = "s4d"; ss = "bb";
        } else if (WifiStrContains(pin, "rfa1p2") || WifiStrContains(pin, "1p2") ||
                   WifiStrContains(pin, "s7i")) {
            rail = "s7i"; ss = "rf";
        } else if (WifiStrContains(pin, "rfa1p8") || WifiStrContains(pin, "1p8") ||
                   WifiStrContains(pin, "s3g")) {
            rail = "s3g"; ss = "rf";
        }
        if (!rail) continue;

        if (wakeValid && wakeVolt >= 500u && wakeVolt <= 2200u) {
            ULONG adj = PeachAdjustOlCprVolt(wakeVolt, 30u);
            if (adj) PeachQmpSendPdcVolt(ad, ss, rail, "upval", adj);
        }
        if (sleepValid && sleepVolt >= 500u && sleepVolt <= 2200u) {
            ULONG adj = PeachAdjustOlCprVolt(sleepVolt, 10u);
            if (adj) PeachQmpSendPdcVolt(ad, ss, rail, "dwnval", adj);
        }
    }
}

/* =========================================================================
 * MHI v2 + BHI / BHIE Firmware Loading & Ring Setup
 * ========================================================================= */
static void MhiRingDb(PHAOTIAN_WIFI_ADAPTER ad, ULONG dbOff, uint64_t val) {
    WifiDmb();
    PeachWrite32(ad, dbOff + 4u, (uint32_t)(val >> 32));
    PeachWrite32(ad, dbOff + 0u, (uint32_t)(val & 0xFFFFFFFFu));
}

/* Assert MHI device wake doorbell (channel 127 = CHDBOFF + 0x3F8, value = 1) ONCE per wake
 * cycle (guarded by ad->MhiWakeSet, matching stock mhi.ko mhi_assert_dev_wake 0x992c..0x9968). */
static void MhiAssertDevWake(PHAOTIAN_WIFI_ADAPTER ad) {
    if (ad->MhiWakeSet) return;
    if (ad->ChdbOff >= 0x40u && ad->ChdbOff + MHI_WAKE_DB_OFFSET + 8u <= PEACH_MAX_BAR_OFFSET) {
        MhiRingDb(ad, ad->ChdbOff + MHI_WAKE_DB_OFFSET, 1ULL);
        ad->MhiWakeSet = TRUE;
    }
}

/* Complete M1 -> M2 handshake (per stock mhi.ko mhi_pm_m1_transition 0x6ed0..0x6f28),
 * assert wake_db, and return Peach v2 to M0 active state if it entered M1 or M2. */
static BOOLEAN MhiEnsureM0(PHAOTIAN_WIFI_ADAPTER ad, BOOLEAN forceM1Ack) {
    MhiAssertDevWake(ad);
    ULONG st = PeachRead32(ad, MHI_MHISTATUS);
    ULONG mhiState = (st & MHISTATUS_MHISTATE_MASK) >> MHISTATUS_MHISTATE_SHIFT;
    if (!forceM1Ack && mhiState == MHI_STATE_M0) {
        return TRUE;
    }
    if (mhiState == 0xFFu || (st & MHISTATUS_SYSERR_MASK) != 0u) {
        ad->MhiCtrl   = PeachRead32(ad, MHI_MHICTRL);
        ad->MhiStatus = st;
        return FALSE;
    }
    if (forceM1Ack || mhiState == MHI_STATE_M1) {
        ad->MhiWakeSet = FALSE;
        PeachWrite32(ad, MHI_MHICTRL, (MHI_STATE_M2 << MHICTRL_MHISTATE_SHIFT));
        WifiDmb();
        WifiSleepMs(2);
    }
    ad->MhiWakeSet = FALSE;
    MhiAssertDevWake(ad);
    PeachWrite32(ad, MHI_MHICTRL, (MHI_STATE_M0 << MHICTRL_MHISTATE_SHIFT));
    WifiDmb();
    ad->MhiM1WakeCnt++;

    for (ULONG t = 0; t < 200u; t += 2u) {
        st = PeachRead32(ad, MHI_MHISTATUS);
        mhiState = (st & MHISTATUS_MHISTATE_MASK) >> MHISTATUS_MHISTATE_SHIFT;
        if (mhiState == MHI_STATE_M0) {
            ad->MhiCtrl   = PeachRead32(ad, MHI_MHICTRL);
            ad->MhiStatus = st;
            return TRUE;
        }
        WifiSleepMs(2);
    }
    ad->MhiCtrl   = PeachRead32(ad, MHI_MHICTRL);
    ad->MhiStatus = st;
    return FALSE;
}

/* Drain MHI Control Event Ring (ER0), updating ectx[0].Wp & ERDB[0] once after batch drain,
 * handling M1 sleep transitions immediately, and optionally capturing CMD_COMPLETION. */
static BOOLEAN MhiDrainCtrlEvents(PHAOTIAN_WIFI_ADAPTER ad, uint64_t waitCmdPa, ULONG *outCompDiag) {
    if (!ad->EvtRingBuf[0].Va || !ad->EvtCtxBuf.Va) return FALSE;
    MHI_RING_ELEMENT *ev0Ring = (MHI_RING_ELEMENT *)ad->EvtRingBuf[0].Va;
    MHI_EVT_CTX      *ectx    = (MHI_EVT_CTX *)ad->EvtCtxBuf.Va;
    ULONG nElems = ad->EvtRingElems[0] ? ad->EvtRingElems[0] : MHI_EVT_RING_ELEMENTS;
    BOOLEAN foundCmd = FALSE;
    uint64_t lastWp = 0ULL;

    WifiDmb();
    uint64_t devRp = ectx[0].Rp;
    for (ULONG guard = 0; guard < nElems; guard++) {
        ULONG eIdx = ad->EvtRingRp[0];
        uint64_t curPa = ectx[0].RBase + (uint64_t)eIdx * sizeof(MHI_RING_ELEMENT);
        if (curPa == devRp) break;

        MHI_RING_ELEMENT ev = ev0Ring[eIdx];
        ad->EvtRingRp[0] = (eIdx + 1u) % nElems;
        ectx[0].Wp = curPa;
        lastWp = curPa;

        ULONG evType = (ev.Info >> 16) & 0xFFu;
        ULONG evCode = (ev.Len >> 24) & 0xFFu;
        if (evType == MHI_PKT_TYPE_STATE_CHANGE_EVENT) {
            ULONG newState = (ev.Len >> 24) & 0xFFu;
            if (newState == MHI_STATE_M1 || newState == MHI_STATE_M2) {
                (void)MhiEnsureM0(ad, FALSE);
            }
        } else if (evType == MHI_PKT_TYPE_EE_CHANGE_EVENT) {
            ad->MhiExecEnv = (ev.Len >> 24) & 0xFFu;
        } else if (waitCmdPa != 0ULL && evType == MHI_PKT_TYPE_CMD_COMPLETION && ev.Ptr == waitCmdPa) {
            if (outCompDiag) *outCompDiag = (evCode << 16) | evType;
            foundCmd = TRUE;
        }
        WifiDmb();
        devRp = ectx[0].Rp;
    }
    if (lastWp != 0ULL) {
        WifiDmb();
        MhiRingDb(ad, ad->ErdbOff, lastWp);
    }
    return foundCmd;
}

static BOOLEAN MhiWaitExecEnv(PHAOTIAN_WIFI_ADAPTER ad, ULONG targetEe, ULONG timeoutMs) {
    for (ULONG t = 0; t < timeoutMs; t += 10u) {
        ULONG ee = PeachRead32(ad, ad->BhiOff + BHI_EXECENV);
        ad->MhiExecEnv = ee;
        if (ee == targetEe) return TRUE;
        WifiSleepMs(10);
    }
    return FALSE;
}

static BOOLEAN MhiInitMmioAndEnterM0(PHAOTIAN_WIFI_ADAPTER ad, BOOLEAN isAmss);
static void MhiArmEventRing(PHAOTIAN_WIFI_ADAPTER ad, ULONG idx);
static void PeachSwReset(PHAOTIAN_WIFI_ADAPTER ad);

static BOOLEAN MhiLoadAmssBhiBhie(PHAOTIAN_WIFI_ADAPTER ad) {
    PVOID fwBuf = NULL;
    ULONG fwLen = 0;
    if (!PeachLoadFirmwareFile(
            L"\\SystemRoot\\System32\\drivers\\haotian_fw\\peach\\amss20.bin",
            &fwBuf, &fwLen)) {
        ad->QmiErrStage = 0x101u;
        return FALSE;
    }

    /* Allocate contiguous non-cached buffer for full AMSS image */
    ad->AmssFwLen = fwLen;
    if (!PeachAllocDma(&ad->AmssFwBuf, fwLen, TRUE)) {
        ExFreePoolWithTag(fwBuf, 0x57464854u);
        ad->QmiErrStage = 0x102u;
        return FALSE;
    }
    ad->AmssFwPaLo = (ULONG)(ad->AmssFwBuf.Pa.QuadPart & 0xFFFFFFFFULL);
    ad->AmssFwPaHi = (ULONG)((uint64_t)ad->AmssFwBuf.Pa.QuadPart >> 32);
    WifiWriteDebugDword(L"HwAmssFwLen",  fwLen);
    WifiWriteDebugDword(L"HwAmssFwPaLo", ad->AmssFwPaLo);
    WifiWriteDebugDword(L"HwAmssFwPaHi", ad->AmssFwPaHi);
    WifiMemCopy(ad->AmssFwBuf.Va, fwBuf, fwLen);
    ExFreePoolWithTag(fwBuf, 0x57464854u);
    WifiDmb();

    ULONG ee = PeachRead32(ad, ad->BhiOff + BHI_EXECENV);
    ad->MhiExecEnv = ee;
    if (ee == MHI_EE_AMSS) {
        ad->BhiStatus = BHI_STATUS_SUCCESS;
        ad->BhieStatus = (BHIE_TXVECSTATUS_STATUS_XFER_COMPL << BHIE_TXVECSTATUS_STATUS_SHIFT);
        return MhiInitMmioAndEnterM0(ad, TRUE);
    }

    /* Match stock mhi.ko mhi_prepare_for_power_up (0x1a90..0x1a9c):
     * Zero BHIE + 0x60..0x78 (28 bytes) before starting BHI firmware download. */
    if (ad->BhieOff >= 0x40u && ad->BhieOff + 0x80u < PEACH_MAX_BAR_OFFSET) {
        for (ULONG off = 0x60u; off < 0x7Cu; off += 4u) {
            PeachWrite32(ad, ad->BhieOff + off, 0u);
        }
    }

    /* Step 1: BHI upload of SBL segment — EXACT size from stock cnss2.ko
     * (cnss_pci_register_mhi 0x20bd8: mhi_cntrl->sbl_size = 0x80000 = 512 KiB
     * for non-0x1102 targets including Peach v2 0x110E; /vendor/image/peach/amss20.bin
     * puts AMSS Q6 ELF at 0x80000 and 0x40000..0x7FFFF is SBL tail padding). */
    const ULONG sblLimit = 0x80000u; /* 512 KiB */
    if (ee == MHI_EE_PBL) {
        /* Pre-BHI verification of GCC PCIe0 clocks, PARF BDF->SID table, and APPS_SMMU */
        {
            PHYSICAL_ADDRESS prePa;
            prePa.QuadPart = 0x00100000LL; /* GCC_BASE */
            volatile uint8_t *gccVa = (volatile uint8_t *)MmMapIoSpace(prePa, 0x80000u, MmNonCached);
            if (gccVa) {
                uint32_t slvPre  = RawRead32(gccVa, 0x6B020u);
                uint32_t mstrPre = RawRead32(gccVa, 0x6B030u);
                WifiWriteDebugDword(L"DbgGccSlvCbcrPre",  slvPre);
                WifiWriteDebugDword(L"DbgGccMstrCbcrPre", mstrPre);
                if ((slvPre & 0x80000000u) || (mstrPre & 0x80000000u)) {
                    uint32_t vote2 = RawRead32(gccVa, 0x52008u);
                    RawWrite32(gccVa, 0x52008u, vote2 | 3u);
                    WifiDmb();
                    WifiSleepMs(2);
                    WifiWriteDebugDword(L"DbgGccSlvCbcrPost",  RawRead32(gccVa, 0x6B020u));
                    WifiWriteDebugDword(L"DbgGccMstrCbcrPost", RawRead32(gccVa, 0x6B030u));
                }
                MmUnmapIoSpace((PVOID)gccVa, 0x80000u);
            }
            prePa.QuadPart = 0x01C00000LL; /* PCIE0_PARF_BASE */
            volatile uint8_t *parfVa = (volatile uint8_t *)MmMapIoSpace(prePa, 0x4000u, MmNonCached);
            if (parfVa) {
                uint32_t entry2054 = RawRead32(parfVa, 0x2054u);
                WifiWriteDebugDword(L"DbgParf2054Pre", entry2054);
                if (entry2054 == 0u) {
                    RawWrite32(parfVa, 0x2054u, 0x01000100u); /* BDF 01:00.0 -> SID offset 1 (0x1401) */
                }
                uint32_t cfg2c00 = RawRead32(parfVa, 0x2C00u);
                if ((cfg2c00 & 1u) == 0u) {
                    RawWrite32(parfVa, 0x2C00u, cfg2c00 | 1u);
                }
                MmUnmapIoSpace((PVOID)parfVa, 0x4000u);
            }
            prePa.QuadPart = 0x15000000LL; /* APPS_SMMU_BASE */
            volatile uint8_t *smmuVa = (volatile uint8_t *)MmMapIoSpace(prePa, 0x100000u, MmNonCached);
            if (smmuVa) {
                uint32_t idr1 = RawRead32(smmuVa, 0x0024u);
                uint32_t pageShift = (idr1 & (1u << 31)) ? 16u : 12u;
                uint32_t numPages  = 1u << (((idr1 >> 28) & 7u) + 1u);
                ULONG gr1Off  = 1u << pageShift;
                ULONG cb52Off = (numPages + 0x52u) << pageShift;
                WifiWriteDebugDword(L"DbgSmmuSmr7d",  RawRead32(smmuVa, 0x0800u + 0x7Du * 4u));
                WifiWriteDebugDword(L"DbgSmmuS2cr7d", RawRead32(smmuVa, 0x0C00u + 0x7Du * 4u));
                if (gr1Off + 0x52u * 4u + 4u <= 0x100000u) {
                    WifiWriteDebugDword(L"DbgCb52Cbar", RawRead32(smmuVa, gr1Off + 0x52u * 4u));
                }
                if (cb52Off + 0x100u <= 0x100000u) {
                    uint32_t sctlr = RawRead32(smmuVa, cb52Off + 0x00u);
                    WifiWriteDebugDword(L"DbgCb52SctlrPre", sctlr);
                    if (sctlr & 1u) {
                        RawWrite32(smmuVa, cb52Off + 0x00u, sctlr & ~1u);
                    }
                    /* Clear stale FSR before BHI DMA */
                    uint32_t fsr = RawRead32(smmuVa, cb52Off + 0x58u);
                    if (fsr) RawWrite32(smmuVa, cb52Off + 0x58u, fsr);
                }
                MmUnmapIoSpace((PVOID)smmuVa, 0x100000u);
            }
        }

        ULONG sblLen = (fwLen > sblLimit) ? sblLimit : fwLen;
        uint64_t pa = (uint64_t)ad->AmssFwBuf.Pa.QuadPart;
        BOOLEAN bhiOk = FALSE;

        for (ULONG attempt = 0u; attempt < 2u && !bhiOk; attempt++) {
            uint32_t intVec = 0xFFFFFFFFu;
            if (attempt == 1u) {
                /* Reset Peach SoC & re-read BHI offsets cleanly before fallback attempt */
                PeachSwReset(ad);
                ULONG newBhi  = PeachRead32(ad, MHI_BHI_OFF);
                ULONG newBhie = PeachRead32(ad, MHI_BHIE_OFF);
                if (newBhi >= 0x40u && newBhi < PEACH_MAX_BAR_OFFSET && (newBhi & 3u) == 0u) {
                    ad->BhiOff  = newBhi;
                    ad->BhieOff = newBhie;
                }
                if (ad->BhieOff >= 0x40u && ad->BhieOff + 0x80u < PEACH_MAX_BAR_OFFSET) {
                    for (ULONG off = 0x60u; off < 0x7Cu; off += 4u) {
                        PeachWrite32(ad, ad->BhieOff + off, 0u);
                    }
                }
                /* Retry with PARF_BDF_TO_SID_CFG bypass (BIT0=1 -> SID 0x1400 -> CB52) + no-MSI INTVEC */
                PHYSICAL_ADDRESS pPa;
                pPa.QuadPart = 0x01C00000LL;
                volatile uint8_t *parfVa = (volatile uint8_t *)MmMapIoSpace(pPa, 0x4000u, MmNonCached);
                if (parfVa) {
                    uint32_t cfg = RawRead32(parfVa, 0x2C00u);
                    RawWrite32(parfVa, 0x2C00u, cfg | 1u);
                    MmUnmapIoSpace((PVOID)parfVa, 0x4000u);
                }
            }
            /* Match stock mhi.ko mhi_fw_load_handler (0xb040..0xb098):
             * Clear BHI_STATUS (0x2C) = 0 before programming IMGADDR/IMGSIZE/IMGTXDB! */
            PeachWrite32(ad, ad->BhiOff + BHI_INTVEC, intVec);
            PeachWrite32(ad, ad->BhiOff + BHI_STATUS, 0u);
            PeachWrite32(ad, ad->BhiOff + BHI_IMGADDR_HIGH, (uint32_t)(pa >> 32));
            PeachWrite32(ad, ad->BhiOff + BHI_IMGADDR_LOW, (uint32_t)(pa & 0xFFFFFFFFu));
            PeachWrite32(ad, ad->BhiOff + BHI_IMGSIZE, sblLen);
            WifiDmb();
            PeachWrite32(ad, ad->BhiOff + BHI_IMGTXDB, 0x00001001u + attempt);
            WifiSleepMs(20);

            ULONG ffStreak = 0u;
            for (ULONG t = 0; t < 2500u; t += 10u) {
                ULONG st = PeachRead32(ad, ad->BhiOff + BHI_STATUS);
                ad->BhiStatus = st;
                if (st == 0xFFFFFFFFu && PeachRead32(ad, ad->BhiOff + BHI_EXECENV) == 0xFFFFFFFFu) {
                    ffStreak++;
                    if (ffStreak >= 20u) break;
                    WifiSleepMs(10);
                    continue;
                }
                ffStreak = 0u;
                ULONG code = (st & BHI_STATUS_MASK) >> BHI_STATUS_SHIFT;
                if (code == BHI_STATUS_SUCCESS) { bhiOk = TRUE; break; }
                if (code == BHI_STATUS_ERROR) break;
                WifiSleepMs(10);
            }
            if (attempt == 0u && !bhiOk) {
                WifiWriteDebugDword(L"BhiTry0Status",  ad->BhiStatus);
                WifiWriteDebugDword(L"BhiTry0ErrCode", PeachRead32(ad, ad->BhiOff + BHI_ERRCODE));
            }
            if (attempt == 1u) {
                WifiWriteDebugDword(L"BhiTry1Status",  ad->BhiStatus);
                WifiWriteDebugDword(L"BhiTry1ErrCode", PeachRead32(ad, ad->BhiOff + BHI_ERRCODE));
            }
        }
        if (!bhiOk) {
            ad->BhiErrCode = PeachRead32(ad, ad->BhiOff + BHI_ERRCODE);
            ad->BhiErrDbg1 = PeachRead32(ad, ad->BhiOff + BHI_ERRDBG1);
            ad->BhiErrDbg2 = PeachRead32(ad, ad->BhiOff + BHI_ERRDBG2);
            ad->BhiErrDbg3 = PeachRead32(ad, ad->BhiOff + BHI_ERRDBG3);
            ad->MhiCtrl    = PeachRead32(ad, MHI_MHICTRL);
            ad->MhiStatus  = PeachRead32(ad, MHI_MHISTATUS);
            if (ad->Cfg0Va) {
                ad->PostBhiVenDev = RawRead32(ad->Cfg0Va, 0x00u);
            }
            /* Dump stock cnss2.ko pci_bhi_debug registers (0x01E0E1C0..0x01E0E1E8) */
            WifiWriteDebugDword(L"DbgBhie0", PeachRead32(ad, 0x01E0E1C0u));
            WifiWriteDebugDword(L"DbgBhie1", PeachRead32(ad, 0x01E0E1C4u));
            WifiWriteDebugDword(L"DbgBhie2", PeachRead32(ad, 0x01E0E1C8u));
            WifiWriteDebugDword(L"DbgBhie3", PeachRead32(ad, 0x01E0E1CCu));
            WifiWriteDebugDword(L"DbgBhie4", PeachRead32(ad, 0x01E0E1D0u));
            WifiWriteDebugDword(L"DbgBhie5", PeachRead32(ad, 0x01E0E1D4u));
            WifiWriteDebugDword(L"DbgBhie6", PeachRead32(ad, 0x01E0E1D8u));
            WifiWriteDebugDword(L"DbgBhie7", PeachRead32(ad, 0x01E0E1DCu));
            WifiWriteDebugDword(L"DbgBhie8", PeachRead32(ad, 0x01E0E1E0u));
            WifiWriteDebugDword(L"DbgBhie9", PeachRead32(ad, 0x01E0E1E4u));
            WifiWriteDebugDword(L"DbgBhieA", PeachRead32(ad, 0x01E0E1E8u));
            /* Diagnostic snapshot of PCIe0 RC DBI, PARF, & apps_smmu GR0/CB52 */
            PHYSICAL_ADDRESS dbgPa;
            dbgPa.QuadPart = 0x40000000LL; /* PCIE0_DBI_BASE */
            volatile uint8_t *dbiVa = (volatile uint8_t *)MmMapIoSpace(dbgPa, 0x1000u, MmNonCached);
            if (dbiVa) {
                WifiWriteDebugDword(L"DbgRcCmd",    RawRead32(dbiVa, 0x04u));
                WifiWriteDebugDword(L"DbgRcBar0",   RawRead32(dbiVa, 0x10u));
                WifiWriteDebugDword(L"DbgRcBar1",   RawRead32(dbiVa, 0x14u));
                WifiWriteDebugDword(L"DbgRcMem",    RawRead32(dbiVa, 0x20u));
                WifiWriteDebugDword(L"DbgRcLnkSta", RawRead32(dbiVa, 0x80u));
                MmUnmapIoSpace((PVOID)dbiVa, 0x1000u);
            }
            dbgPa.QuadPart = 0x01C00000LL; /* PCIE0_PARF_BASE */
            volatile uint8_t *parfVa = (volatile uint8_t *)MmMapIoSpace(dbgPa, 0x4000u, MmNonCached);
            if (parfVa) {
                WifiWriteDebugDword(L"DbgParf000",  RawRead32(parfVa, 0x0000u));
                WifiWriteDebugDword(L"DbgParf1A8",  RawRead32(parfVa, 0x01A8u));
                WifiWriteDebugDword(L"DbgParf358",  RawRead32(parfVa, 0x0358u));
                WifiWriteDebugDword(L"DbgParf35C",  RawRead32(parfVa, 0x035Cu));
                WifiWriteDebugDword(L"DbgParf2054", RawRead32(parfVa, 0x2054u));
                WifiWriteDebugDword(L"DbgParf2C00", RawRead32(parfVa, 0x2C00u));
                MmUnmapIoSpace((PVOID)parfVa, 0x4000u);
            }
            dbgPa.QuadPart = 0x15000000LL; /* APPS_SMMU_BASE */
            volatile uint8_t *smmuVa = (volatile uint8_t *)MmMapIoSpace(dbgPa, 0x100000u, MmNonCached);
            if (smmuVa) {
                uint32_t idr1 = RawRead32(smmuVa, 0x0024u);
                uint32_t pageShift = (idr1 & (1u << 31)) ? 16u : 12u;
                uint32_t numPages  = 1u << (((idr1 >> 28) & 7u) + 1u);
                ULONG cb52Off = (numPages + 0x52u) << pageShift;
                WifiWriteDebugDword(L"DbgSmmuGfsr",    RawRead32(smmuVa, 0x0048u));
                WifiWriteDebugDword(L"DbgSmmuGfsynr1", RawRead32(smmuVa, 0x0054u));
                WifiWriteDebugDword(L"DbgSmmuSmr7c",   RawRead32(smmuVa, 0x0800u + 0x7Cu * 4u));
                WifiWriteDebugDword(L"DbgSmmuS2cr7c",  RawRead32(smmuVa, 0x0C00u + 0x7Cu * 4u));
                if (cb52Off + 0x100u <= 0x100000u) {
                    WifiWriteDebugDword(L"DbgSmmuCb52Sctlr",  RawRead32(smmuVa, cb52Off + 0x00u));
                    WifiWriteDebugDword(L"DbgSmmuCb52Fsr",    RawRead32(smmuVa, cb52Off + 0x58u));
                    WifiWriteDebugDword(L"DbgSmmuCb52FarLo",  RawRead32(smmuVa, cb52Off + 0x60u));
                    WifiWriteDebugDword(L"DbgSmmuCb52Fsynr0", RawRead32(smmuVa, cb52Off + 0x68u));
                }
                MmUnmapIoSpace((PVOID)smmuVa, 0x100000u);
            }
            ad->QmiErrStage = 0x103u;
            return FALSE;
        }
        MhiWaitExecEnv(ad, MHI_EE_SBL, 3000u);
        WifiWriteDebugDword(L"HwPostBhiSt", ad->BhiStatus);
        WifiWriteDebugDword(L"HwPostBhiEe", ad->MhiExecEnv);
    }

    /* Step 1.5: Match stock mhi.ko (mhi_fw_load_handler 0xb544 -> mhi_ready_state_transition):
     * Program MHI MMIO rings and transition to M0 in SBL before BHIE AMSS download! */
    if (!MhiInitMmioAndEnterM0(ad, FALSE)) {
        ad->QmiErrStage = 0x109u;
        WifiWriteDebugDword(L"HwSblM0Fail", 1u);
        return FALSE;
    }
    WifiWriteDebugDword(L"HwSblM0Ok", 1u);

    /* Step 2: BHIE TX vector table upload of remaining amss20.bin in 512 KiB segments.
     * Verified in stock cnss2.ko (cnss_pci_register_mhi 0x20d30..0x20d64) & mhi.ko (0xb474..0xb48c):
     * For Peach v2 (0x110E), skip_sbl=1 -> BHIE payload starts at amss20.bin + 0x40000! */
    ULONG bhieOffBytes = (fwLen > sblLimit) ? sblLimit : 0u;
    ULONG bhieLen      = fwLen - bhieOffBytes;
    ULONG segSz        = 524288u; /* 512 KiB (seg_len = 0x80000 in cnss2.ko) */
    ULONG numSegs      = (bhieLen + segSz - 1u) / segSz;
    ULONG vecBytes     = (numSegs + 1u) * (ULONG)sizeof(BHIE_VEC_ENTRY);
    if (!PeachAllocDma(&ad->BhieVecBuf, vecBytes, TRUE)) {
        ad->QmiErrStage = 0x104u;
        return FALSE;
    }
    BHIE_VEC_ENTRY *vec = (BHIE_VEC_ENTRY *)ad->BhieVecBuf.Va;
    uint64_t basePa = (uint64_t)ad->AmssFwBuf.Pa.QuadPart + (uint64_t)bhieOffBytes;
    for (ULONG i = 0; i < numSegs; i++) {
        ULONG off = i * segSz;
        ULONG rem = bhieLen - off;
        vec[i].PhysAddr = basePa + off;
        vec[i].Size     = (rem > segSz) ? segSz : rem;
    }
    WifiDmb();

    uint64_t vecPa = (uint64_t)ad->BhieVecBuf.Pa.QuadPart;
    WifiWriteDebugDword(L"HwBhieVecPaLo", (ULONG)(vecPa & 0xFFFFFFFFULL));
    WifiWriteDebugDword(L"HwBhieVecPaHi", (ULONG)(vecPa >> 32));
    PeachWrite32(ad, ad->BhieOff + BHIE_TXVECADDR_HIGH_OFFS, (uint32_t)(vecPa >> 32));
    PeachWrite32(ad, ad->BhieOff + BHIE_TXVECADDR_LOW_OFFS, (uint32_t)(vecPa & 0xFFFFFFFFu));
    PeachWrite32(ad, ad->BhieOff + BHIE_TXVECSIZE_OFFS, numSegs * (ULONG)sizeof(BHIE_VEC_ENTRY));
    WifiDmb();
    PeachWrite32(ad, ad->BhieOff + BHIE_TXVECDB_OFFS, 0x00002001u);

    BOOLEAN bhieOk = FALSE;
    for (ULONG t = 0; t < 8000u; t += 10u) {
        ULONG st = PeachRead32(ad, ad->BhieOff + BHIE_TXVECSTATUS_OFFS);
        ad->BhieStatus = st;
        ULONG bhieCode = (st & BHIE_TXVECSTATUS_STATUS_MASK) >> BHIE_TXVECSTATUS_STATUS_SHIFT;
        if (bhieCode == BHIE_TXVECSTATUS_STATUS_XFER_COMPL) {
            bhieOk = TRUE;
            break;
        }
        if (bhieCode == BHIE_TXVECSTATUS_STATUS_XFER_ERROR) {
            break;
        }
        if (PeachRead32(ad, ad->BhiOff + BHI_EXECENV) == MHI_EE_AMSS) {
            bhieOk = TRUE;
            break;
        }
        WifiSleepMs(10);
    }
    WifiWriteDebugDword(L"HwBhieDoneSt", ad->BhieStatus);
    WifiWriteDebugDword(L"HwBhieDoneEe", PeachRead32(ad, ad->BhiOff + BHI_EXECENV));
    if (!bhieOk) {
        ad->QmiErrStage = 0x105u;
        return FALSE;
    }

    if (!MhiWaitExecEnv(ad, MHI_EE_AMSS, 5000u)) {
        ad->QmiErrStage = 0x106u;
        WifiWriteDebugDword(L"HwAmssWaitEe", ad->MhiExecEnv);
        return FALSE;
    }
    /* Match stock mhi.ko (mhi_pm_st_worker 0x7630..0x76a4):
     * Re-read CHDB/ERDB offsets in AMSS, ensure M0, arm ONLY AMSS data/bw event rings
     * (ER1..ER2 — ER0 was already armed in SBL!), and drain ER0 so M1 is handled cleanly. */
    ad->ChdbOff = PeachRead32(ad, MHI_CHDBOFF);
    ad->ErdbOff = PeachRead32(ad, MHI_ERDBOFF);
    (void)MhiEnsureM0(ad, FALSE);
    /* Arm ONLY host-managed AMSS event rings ER1..ER2 (ER0 armed in SBL; ER3 is offload_channel=1). */
    for (ULONG i = 1u; i < 3u; i++) {
        MhiArmEventRing(ad, i);
    }
    WifiDmb();
    (void)MhiDrainCtrlEvents(ad, 0ULL, NULL);
    return TRUE;
}

static void MhiArmEventRing(PHAOTIAN_WIFI_ADAPTER ad, ULONG idx) {
    if (idx >= MHI_NUM_EVENT_RINGS || !ad->EvtCtxBuf.Va) return;
    MHI_EVT_CTX *ectx = (MHI_EVT_CTX *)ad->EvtCtxBuf.Va;
    ULONG nElems = ad->EvtRingElems[idx] ? ad->EvtRingElems[idx] : MHI_EVT_RING_ELEMENTS;
    uint64_t wp = ectx[idx].RBase + (uint64_t)(nElems - 1u) * sizeof(MHI_RING_ELEMENT);
    ectx[idx].Wp = wp;
    WifiDmb();
    MhiRingDb(ad, ad->ErdbOff + idx * 8u, wp);
}

static BOOLEAN MhiInitMmioAndEnterM0(PHAOTIAN_WIFI_ADAPTER ad, BOOLEAN isAmss) {
    /* Exact event ring sizing from stock SM8750 cnss2.ko cnss_mhi_events[0..3]:
     * ER0=CTRL (32, MSI 1), ER1=DATA (256, MSI 2), ER2=BW_SCALE (32, MSI 1), ER3=DATA (256, MSI 2) */
    static const ULONG kErElems[MHI_NUM_EVENT_RINGS]  = { 32u, 256u, 32u, 256u };
    static const ULONG kErMsiVec[MHI_NUM_EVENT_RINGS] = {  1u,   2u,  1u,   2u };

    ad->MhiWakeSet = FALSE;

    /* Allocate MHI contexts & rings */
    if (!PeachAllocDma(&ad->ChanCtxBuf, MHI_MAX_CHANNELS * (ULONG)sizeof(MHI_CHAN_CTX), TRUE) ||
        !PeachAllocDma(&ad->EvtCtxBuf,  MHI_NUM_EVENT_RINGS * (ULONG)sizeof(MHI_EVT_CTX), TRUE) ||
        !PeachAllocDma(&ad->CmdCtxBuf,  (ULONG)sizeof(MHI_CMD_CTX), TRUE) ||
        !PeachAllocDma(&ad->CmdRingBuf, MHI_CMD_RING_ELEMENTS * (ULONG)sizeof(MHI_RING_ELEMENT), TRUE) ||
        !PeachAllocDma(&ad->IpcrTxRingBuf, MHI_IPCR_RING_ELEMENTS * (ULONG)sizeof(MHI_RING_ELEMENT), TRUE) ||
        !PeachAllocDma(&ad->IpcrRxRingBuf, MHI_IPCR_RING_ELEMENTS * (ULONG)sizeof(MHI_RING_ELEMENT), TRUE)) {
        return FALSE;
    }
    for (ULONG i = 0; i < MHI_NUM_EVENT_RINGS; i++) {
        ad->EvtRingElems[i] = kErElems[i];
        if (!PeachAllocDma(&ad->EvtRingBuf[i], kErElems[i] * (ULONG)sizeof(MHI_RING_ELEMENT), TRUE)) {
            return FALSE;
        }
    }
    for (ULONG i = 0; i < MHI_IPCR_RING_ELEMENTS; i++) {
        if (!PeachAllocDma(&ad->IpcrTxData[i], MHI_IPCR_BUF_SIZE, TRUE) ||
            !PeachAllocDma(&ad->IpcrRxData[i], MHI_IPCR_BUF_SIZE, TRUE)) {
            return FALSE;
        }
    }

    /* Configure Event Ring Contexts matching cnss_mhi_events[0..3] & mhi_init_dev_ctxt:
     * ER0..ER2 are host-managed (ErType=1); ER3 has offload_channel=1 so mhi_init_dev_ctxt
     * leaves ectx[3] zeroed (ErType=0) and never rings ERDB[3]. */
    MHI_EVT_CTX *ectx = (MHI_EVT_CTX *)ad->EvtCtxBuf.Va;
    for (ULONG i = 0; i < 3u; i++) {
        ectx[i].IntMod = 0u;
        ectx[i].ErType = 1u; /* MHI_ER_TYPE_VALID */
        ectx[i].MsiVec = kErMsiVec[i];
        ectx[i].RBase  = (uint64_t)ad->EvtRingBuf[i].Pa.QuadPart;
        ectx[i].RLen   = (uint64_t)kErElems[i] * sizeof(MHI_RING_ELEMENT);
        ectx[i].Rp     = ectx[i].RBase;
        ectx[i].Wp     = ectx[i].RBase;
        ad->EvtRingRp[i] = 0u;
    }

    /* Configure Command Ring Context */
    MHI_CMD_CTX *cctx = (MHI_CMD_CTX *)ad->CmdCtxBuf.Va;
    cctx->RBase = (uint64_t)ad->CmdRingBuf.Pa.QuadPart;
    cctx->RLen  = MHI_CMD_RING_ELEMENTS * sizeof(MHI_RING_ELEMENT);
    cctx->Rp    = cctx->RBase;
    cctx->Wp    = cctx->RBase;
    ad->CmdRingIdx = 0u;

    /* Configure Channel 20 (IPCR OUT / TX) & Channel 21 (IPCR IN / RX)
     * Exact match to stock mhi.ko mhi_init_dev_ctxt (0x4bc..0x4d4):
     * Before M0, chstate MUST be DISABLED (0) with brstmode=2 in [9:8] and RBase/RLen/Rp/Wp = 0;
     * mhi_init_chan_ctxt populates RBase/RLen/Rp/Wp and sets chstate=ENABLED (1) in AMSS. */
    MHI_CHAN_CTX *ch = (MHI_CHAN_CTX *)ad->ChanCtxBuf.Va;
    ch[MHI_CH_IPCR_OUT].ChState = 0x00000200u; /* DISABLED | (MHI_DB_BRST_DISABLE << 8) */
    ch[MHI_CH_IPCR_OUT].ChType  = 1u;          /* MHI_CH_TYPE_OUTBOUND (host -> device) */
    ch[MHI_CH_IPCR_OUT].ErIndex = 1u;
    ch[MHI_CH_IPCR_OUT].RBase   = 0ULL;
    ch[MHI_CH_IPCR_OUT].RLen    = 0ULL;
    ch[MHI_CH_IPCR_OUT].Rp      = 0ULL;
    ch[MHI_CH_IPCR_OUT].Wp      = 0ULL;

    ch[MHI_CH_IPCR_IN].ChState  = 0x00000200u; /* DISABLED | (MHI_DB_BRST_DISABLE << 8) */
    ch[MHI_CH_IPCR_IN].ChType   = 2u;          /* MHI_CH_TYPE_INBOUND (device -> host) */
    ch[MHI_CH_IPCR_IN].ErIndex  = 1u;
    ch[MHI_CH_IPCR_IN].RBase    = 0ULL;
    ch[MHI_CH_IPCR_IN].RLen     = 0ULL;
    ch[MHI_CH_IPCR_IN].Rp       = 0ULL;
    ch[MHI_CH_IPCR_IN].Wp       = 0ULL;

    /* Wait for MHICTRL.RESET == 0 and MHISTATUS.READY == 1 before programming base pointers */
    ULONG readySt = 0u, readyCtrl = 0u;
    for (ULONG t = 0; t < 3000u; t += 10u) {
        readyCtrl = PeachRead32(ad, MHI_MHICTRL);
        readySt   = PeachRead32(ad, MHI_MHISTATUS);
        if ((readyCtrl & MHICTRL_RESET_MASK) == 0u && (readySt & MHISTATUS_READY_MASK) != 0u) break;
        WifiSleepMs(10);
    }
    WifiWriteDebugDword(L"MhiPreReadySt",   readySt);
    WifiWriteDebugDword(L"MhiPreReadyCtrl", readyCtrl);

    ad->ChdbOff = PeachRead32(ad, MHI_CHDBOFF);
    ad->ErdbOff = PeachRead32(ad, MHI_ERDBOFF);

    uint64_t cca = (uint64_t)ad->ChanCtxBuf.Pa.QuadPart;
    uint64_t eca = (uint64_t)ad->EvtCtxBuf.Pa.QuadPart;
    uint64_t crc = (uint64_t)ad->CmdCtxBuf.Pa.QuadPart;

    uint32_t curCfg = PeachRead32(ad, MHI_CFG);
    WifiWriteDebugDword(L"MhiCfgOrig", curCfg);
    PeachWrite32(ad, MHI_CFG, (curCfg & 0x0000FFFFu) | (MHI_NUM_EVENT_RINGS << 16));
    PeachWrite32(ad, MHI_CCABAP_HIGHER, (uint32_t)(cca >> 32));
    PeachWrite32(ad, MHI_CCABAP_LOWER,  (uint32_t)(cca & 0xFFFFFFFFu));
    PeachWrite32(ad, MHI_ECABAP_HIGHER, (uint32_t)(eca >> 32));
    PeachWrite32(ad, MHI_ECABAP_LOWER,  (uint32_t)(eca & 0xFFFFFFFFu));
    PeachWrite32(ad, MHI_CRCBAP_HIGHER, (uint32_t)(crc >> 32));
    PeachWrite32(ad, MHI_CRCBAP_LOWER,  (uint32_t)(crc & 0xFFFFFFFFu));

    /* Set 32-bit MHI CTRL/DATA window [0..0xFFFFFFFF] when all buffers fit below 4 GiB
     * (matching stock Peach v2 32-bit IOVA geometry), expanding to 36-bit only if needed. */
    uint32_t limHi = 0u;
    if ((cca >> 32) || (eca >> 32) || (crc >> 32) || ((uint64_t)ad->CmdRingBuf.Pa.QuadPart >> 32) ||
        ((uint64_t)ad->IpcrTxRingBuf.Pa.QuadPart >> 32) || ((uint64_t)ad->IpcrRxRingBuf.Pa.QuadPart >> 32)) {
        limHi = 0x0000000Fu;
    }
    PeachWrite32(ad, MHI_CTRLBASE_HIGHER,  0u);
    PeachWrite32(ad, MHI_CTRLBASE_LOWER,   0u);
    PeachWrite32(ad, MHI_CTRLLIMIT_HIGHER, limHi);
    PeachWrite32(ad, MHI_CTRLLIMIT_LOWER,  0xFFFFFFFFu);
    PeachWrite32(ad, MHI_DATABASE_HIGHER,  0u);
    PeachWrite32(ad, MHI_DATABASE_LOWER,   0u);
    PeachWrite32(ad, MHI_DATALIMIT_HIGHER, limHi);
    PeachWrite32(ad, MHI_DATALIMIT_LOWER,  0xFFFFFFFFu);
    WifiDmb();

    /* Ring Event Ring doorbells BEFORE writing M0 state (matches mhi_ready_state_transition:
     * in SBL only ER0 is armed; in AMSS host-managed ER0..ER2 are armed, ER3 is offload). */
    ULONG initialErCount = isAmss ? 3u : 1u;
    for (ULONG i = 0; i < initialErCount; i++) {
        MhiArmEventRing(ad, i);
    }
    WifiDmb();

    /* Assert PCIe SoC wake & transition MHI -> M0 */
    PeachWrite32(ad, PEACH_PCIE_SOC_WAKE_REG, 1u);
    PeachWrite32(ad, MHI_MHICTRL, (MHI_STATE_M0 << MHICTRL_MHISTATE_SHIFT));

    BOOLEAN m0 = FALSE;
    ULONG lastSt = 0u;
    for (ULONG t = 0; t < 4000u; t += 10u) {
        lastSt = PeachRead32(ad, MHI_MHISTATUS);
        ULONG state = (lastSt & MHISTATUS_MHISTATE_MASK) >> MHISTATUS_MHISTATE_SHIFT;
        if (state == MHI_STATE_M0) { m0 = TRUE; break; }
        WifiSleepMs(10);
    }
    ad->MhiCtrl   = PeachRead32(ad, MHI_MHICTRL);
    ad->MhiStatus = lastSt;
    if (!m0) {
        WifiWriteDebugDword(L"MhiPostM0St",   ad->MhiStatus);
        WifiWriteDebugDword(L"MhiPostM0Ctrl", ad->MhiCtrl);
        return FALSE;
    }

    /* Assert wake_db (Ch 127) once M0 is active */
    MhiAssertDevWake(ad);
    return TRUE;
}

static BOOLEAN MhiStartIpcrChannels(PHAOTIAN_WIFI_ADAPTER ad) {
    /* Issue CMD_START_CHAN (type=18 / 0x12) for Ch 20 and Ch 21 once AMSS mission mode is up,
     * holding wake_db asserted and draining ER0 M1 state changes so doorbells never stall
     * (exact match to stock mhi.ko mhi_init_chan_ctxt, mhi_assert_dev_wake & mhi_ring_cmd_db). */
    MHI_RING_ELEMENT *cmdRing = (MHI_RING_ELEMENT *)ad->CmdRingBuf.Va;
    MHI_CMD_CTX      *cctx    = (MHI_CMD_CTX *)ad->CmdCtxBuf.Va;
    MHI_CHAN_CTX     *ch      = (MHI_CHAN_CTX *)ad->ChanCtxBuf.Va;
    ULONG chans[2] = { MHI_CH_IPCR_OUT, MHI_CH_IPCR_IN };

    /* Ensure device is awake in M0 and drain any boot M1/EE notifications on ER0 */
    PeachWrite32(ad, PEACH_PCIE_SOC_WAKE_REG, 1u);
    /* Let AMSS settle after ER1..ER3 arming before probing status & sending CMD_START_CHAN */
    WifiSleepMs(50);
    (void)MhiDrainCtrlEvents(ad, 0ULL, NULL);
    (void)MhiEnsureM0(ad, FALSE);
    {
        MHI_EVT_CTX *ectx = (MHI_EVT_CTX *)ad->EvtCtxBuf.Va;
        MHI_RING_ELEMENT *ev0 = (MHI_RING_ELEMENT *)ad->EvtRingBuf[0].Va;
        WifiWriteDebugDword(L"MhiAfterArmSt",  PeachRead32(ad, MHI_MHISTATUS));
        WifiWriteDebugDword(L"MhiAmssPreSt",   PeachRead32(ad, MHI_MHISTATUS));
        WifiWriteDebugDword(L"MhiAmssPreEe",   PeachRead32(ad, ad->BhiOff + BHI_EXECENV));
        WifiWriteDebugDword(L"MhiAmssChdbOff", ad->ChdbOff);
        WifiWriteDebugDword(L"MhiAmssErdbOff", ad->ErdbOff);
        WifiWriteDebugDword(L"MhiEr0RpDiff",   (ULONG)((ectx[0].Rp - ectx[0].RBase) / sizeof(MHI_RING_ELEMENT)));
        WifiWriteDebugDword(L"MhiEr0Evt0Info", ev0 ? ev0[0].Info : 0u);
        WifiWriteDebugDword(L"MhiEr0Evt0Len",  ev0 ? ev0[0].Len  : 0u);
        WifiWriteDebugDword(L"MhiEr0Evt1Info", ev0 ? ev0[1].Info : 0u);
        WifiWriteDebugDword(L"MhiEr0Evt1Len",  ev0 ? ev0[1].Len  : 0u);
        WifiWriteDebugDword(L"MhiEr0Evt2Info", ev0 ? ev0[2].Info : 0u);
        WifiWriteDebugDword(L"MhiEr0Evt2Len",  ev0 ? ev0[2].Len  : 0u);
        WifiWriteDebugDword(L"MhiCmdCrcPaLo",  (ULONG)(ad->CmdCtxBuf.Pa.QuadPart & 0xFFFFFFFFULL));
        WifiWriteDebugDword(L"MhiCmdRingPaLo", (ULONG)(ad->CmdRingBuf.Pa.QuadPart & 0xFFFFFFFFULL));
    }

    /* Populate Ch 20 & Ch 21 ring pointers and transition ChState to ENABLED (0x201)
     * right before CMD_START_CHAN (exact match to stock mhi.ko mhi_init_chan_ctxt 0xc50..0xc9c). */
    ch[MHI_CH_IPCR_OUT].RBase   = (uint64_t)ad->IpcrTxRingBuf.Pa.QuadPart;
    ch[MHI_CH_IPCR_OUT].RLen    = MHI_IPCR_RING_ELEMENTS * sizeof(MHI_RING_ELEMENT);
    ch[MHI_CH_IPCR_OUT].Rp      = ch[MHI_CH_IPCR_OUT].RBase;
    ch[MHI_CH_IPCR_OUT].Wp      = ch[MHI_CH_IPCR_OUT].RBase;
    ch[MHI_CH_IPCR_OUT].ChState = 0x00000201u;

    ch[MHI_CH_IPCR_IN].RBase    = (uint64_t)ad->IpcrRxRingBuf.Pa.QuadPart;
    ch[MHI_CH_IPCR_IN].RLen     = MHI_IPCR_RING_ELEMENTS * sizeof(MHI_RING_ELEMENT);
    ch[MHI_CH_IPCR_IN].Rp       = ch[MHI_CH_IPCR_IN].RBase;
    ch[MHI_CH_IPCR_IN].Wp       = ch[MHI_CH_IPCR_IN].RBase;
    ch[MHI_CH_IPCR_IN].ChState  = 0x00000201u;
    WifiDmb();

    BOOLEAN allOk = TRUE;
    for (ULONG i = 0; i < 2u; i++) {
        ULONG compDiag = 0xDEADu;
        for (ULONG retry = 0; retry < 2u && compDiag == 0xDEADu; retry++) {
            /* Never force M2 while in M0 (triggers MHI SYSERR 0xFF05); only ack M1 if in M1. */
            if (!MhiEnsureM0(ad, FALSE)) break;
            ULONG idx = ad->CmdRingIdx;
            uint64_t cmdPa = (uint64_t)ad->CmdRingBuf.Pa.QuadPart + (uint64_t)idx * sizeof(MHI_RING_ELEMENT);
            cmdRing[idx].Ptr  = 0;
            cmdRing[idx].Len  = 0;
            /* Verified in stock SM8750 mhi.ko (mhi_update_channel_state 0x5b00 & mhi_send_cmd 0x55d0):
             * 0x10 (16) = RESET_CHAN, 0x11 (17) = STOP_CHAN, 0x12 (18) = START_CHAN! */
            cmdRing[idx].Info = (chans[i] << 24) | (18u << 16); /* MHI_CMD_START_CHAN (0x12) */
            ad->CmdRingIdx = (idx + 1u) % MHI_CMD_RING_ELEMENTS;
            uint64_t newCmdWp = (uint64_t)ad->CmdRingBuf.Pa.QuadPart + (uint64_t)ad->CmdRingIdx * sizeof(MHI_RING_ELEMENT);
            cctx->Wp = newCmdWp;
            WifiDmb();
            MhiRingDb(ad, MHI_CRDB_LOWER, newCmdWp);

            for (ULONG t = 0; t < 1500u && compDiag == 0xDEADu; t += 2u) {
                if (MhiDrainCtrlEvents(ad, cmdPa, &compDiag)) break;
                WifiSleepMs(2);
            }
        }
        WifiWriteDebugDword((i == 0u) ? L"MhiCmdComp0" : L"MhiCmdComp1", compDiag);
        if (compDiag == 0xDEADu) allOk = FALSE;
    }
    WifiDmb();
    {
        MHI_EVT_CTX *ectx = (MHI_EVT_CTX *)ad->EvtCtxBuf.Va;
        MHI_RING_ELEMENT *ev0 = (MHI_RING_ELEMENT *)ad->EvtRingBuf[0].Va;
        ULONG postDiff = (ULONG)((ectx[0].Rp - ectx[0].RBase) / sizeof(MHI_RING_ELEMENT));
        WifiWriteDebugDword(L"MhiEr0PostRpDiff", postDiff);
        WifiWriteDebugDword(L"MhiPostCmdSt",     PeachRead32(ad, MHI_MHISTATUS));
        WifiWriteDebugDword(L"MhiPostCmdEe",     PeachRead32(ad, ad->BhiOff + BHI_EXECENV));
        WifiWriteDebugDword(L"MhiPostCmdBhiErr", PeachRead32(ad, ad->BhiOff + BHI_ERRCODE));
        WifiWriteDebugDword(L"MhiPostCmdBhiD1",  PeachRead32(ad, ad->BhiOff + BHI_ERRDBG1));
        WifiWriteDebugDword(L"MhiPostCmdBhiD2",  PeachRead32(ad, ad->BhiOff + BHI_ERRDBG2));
        if (ev0 && postDiff >= 4u) {
            WifiWriteDebugDword(L"MhiEr0Evt3Info",  ev0[3].Info);
            WifiWriteDebugDword(L"MhiEr0Evt3Len",   ev0[3].Len);
            WifiWriteDebugDword(L"MhiEr0Evt3PtrLo", (ULONG)(ev0[3].Ptr & 0xFFFFFFFFULL));
        }
    }
    WifiWriteDebugDword(L"MhiCmdRpDiff", (ULONG)((cctx->Rp - cctx->RBase) / sizeof(MHI_RING_ELEMENT)));
    WifiWriteDebugDword(L"MhiCh20State", ch[MHI_CH_IPCR_OUT].ChState);
    WifiWriteDebugDword(L"MhiCh21State", ch[MHI_CH_IPCR_IN].ChState);
    WifiWriteDebugDword(L"MhiM1WakeCnt", ad->MhiM1WakeCnt);
    if (!allOk) return FALSE;

    /* Pre-post RX buffers on Ch 21 (update ch[21].Wp BEFORE ringing CHDB) */
    (void)MhiEnsureM0(ad, FALSE);
    MHI_RING_ELEMENT *rxRing = (MHI_RING_ELEMENT *)ad->IpcrRxRingBuf.Va;
    for (ULONG i = 0; i < MHI_IPCR_RING_ELEMENTS - 1u; i++) {
        rxRing[i].Ptr  = (uint64_t)ad->IpcrRxData[i].Pa.QuadPart;
        rxRing[i].Len  = MHI_IPCR_BUF_SIZE;
        rxRing[i].Info = (2u << 16) | (1u << 8); /* TRB_TYPE_TRANSFER | IEOT */
    }
    ad->IpcrRxIdx = 0u;
    ad->IpcrTxIdx = 0u;
    uint64_t rxWp = (uint64_t)ad->IpcrRxRingBuf.Pa.QuadPart + (MHI_IPCR_RING_ELEMENTS - 1u) * sizeof(MHI_RING_ELEMENT);
    ch[MHI_CH_IPCR_IN].Wp = rxWp;
    WifiDmb();
    MhiRingDb(ad, ad->ChdbOff + MHI_CH_IPCR_IN * 8u, rxWp);

    ad->MhiMissionReady = 1u;
    return TRUE;
}

/* =========================================================================
 * MHI IPCR Transport (QRTR v1 Packets over Ch 20 TX / Ch 21 RX)
 * ========================================================================= */
static BOOLEAN MhiIpcrSend(PHAOTIAN_WIFI_ADAPTER ad, const void *data, ULONG len) {
    if (!ad->MhiMissionReady || len == 0 || len > MHI_IPCR_BUF_SIZE) return FALSE;
    (void)MhiDrainCtrlEvents(ad, 0ULL, NULL);
    (void)MhiEnsureM0(ad, FALSE);
    ULONG idx = ad->IpcrTxIdx;
    WifiMemCopy(ad->IpcrTxData[idx].Va, data, len);
    WifiDmb();

    MHI_RING_ELEMENT *txRing = (MHI_RING_ELEMENT *)ad->IpcrTxRingBuf.Va;
    MHI_CHAN_CTX     *ch     = (MHI_CHAN_CTX *)ad->ChanCtxBuf.Va;
    txRing[idx].Ptr  = (uint64_t)ad->IpcrTxData[idx].Pa.QuadPart;
    txRing[idx].Len  = len;
    txRing[idx].Info = (2u << 16) | (1u << 8); /* TRANSFER | IEOT */

    ad->IpcrTxIdx = (idx + 1u) % MHI_IPCR_RING_ELEMENTS;
    uint64_t txWp = (uint64_t)ad->IpcrTxRingBuf.Pa.QuadPart + (uint64_t)ad->IpcrTxIdx * sizeof(MHI_RING_ELEMENT);
    ch[MHI_CH_IPCR_OUT].Wp = txWp;
    WifiDmb();
    MhiRingDb(ad, ad->ChdbOff + MHI_CH_IPCR_OUT * 8u, txWp);
    return TRUE;
}

static BOOLEAN MhiIpcrPollRecv(PHAOTIAN_WIFI_ADAPTER ad, UCHAR *outBuf, ULONG maxLen,
                               ULONG *outLen, ULONG timeoutMs) {
    MHI_RING_ELEMENT *evRing = (MHI_RING_ELEMENT *)ad->EvtRingBuf[1].Va;
    MHI_EVT_CTX      *ectx   = (MHI_EVT_CTX *)ad->EvtCtxBuf.Va;
    MHI_CHAN_CTX     *ch     = (MHI_CHAN_CTX *)ad->ChanCtxBuf.Va;
    uint64_t rxBase = (uint64_t)ad->IpcrRxRingBuf.Pa.QuadPart;

    for (ULONG t = 0; t < timeoutMs; t += 2u) {
        (void)MhiDrainCtrlEvents(ad, 0ULL, NULL);
        WifiDmb();
        uint64_t devRp = ectx[1].Rp;
        ULONG curIdx = ad->EvtRingRp[1];
        uint64_t curPa = ectx[1].RBase + curIdx * sizeof(MHI_RING_ELEMENT);
        if (curPa != devRp) {
            MHI_RING_ELEMENT ev = evRing[curIdx];
            ULONG nElems1 = ad->EvtRingElems[1] ? ad->EvtRingElems[1] : MHI_EVT_RING_ELEMENTS;
            ad->EvtRingRp[1] = (curIdx + 1u) % nElems1;
            ectx[1].Wp = curPa;
            WifiDmb();
            MhiRingDb(ad, ad->ErdbOff + 8u, curPa);

            ULONG evType = (ev.Info >> 16) & 0xFFu;
            ULONG chId   = (ev.Info >> 24) & 0xFFu;
            if (evType == MHI_PKT_TYPE_TX_EVENT && chId == MHI_CH_IPCR_IN) {
                ULONG rxLen = ev.Len & 0xFFFFu;
                ULONG slot = (ULONG)((ev.Ptr - rxBase) / sizeof(MHI_RING_ELEMENT));
                if (slot < MHI_IPCR_RING_ELEMENTS && rxLen > 0) {
                    ULONG copyLen = (rxLen < maxLen) ? rxLen : maxLen;
                    WifiMemCopy(outBuf, ad->IpcrRxData[slot].Va, copyLen);
                    *outLen = copyLen;
                    /* Re-post consumed RX slot (update ch[21].Wp BEFORE CHDB) */
                    uint64_t newRxWp = rxBase + ((slot + 1u) % MHI_IPCR_RING_ELEMENTS) * sizeof(MHI_RING_ELEMENT);
                    ch[MHI_CH_IPCR_IN].Wp = newRxWp;
                    WifiDmb();
                    MhiRingDb(ad, ad->ChdbOff + MHI_CH_IPCR_IN * 8u, newRxWp);
                    return TRUE;
                }
            }
            continue;
        }
        WifiSleepMs(2);
    }
    return FALSE;
}

static BOOLEAN QrtrSendPacket(PHAOTIAN_WIFI_ADAPTER ad, ULONG type, ULONG dstNode, ULONG dstPort,
                              const void *payload, ULONG payloadLen) {
    ULONG alignedLen = (payloadLen + 3u) & ~3u;
    ULONG total = (ULONG)sizeof(QRTR_HDR_V1) + alignedLen;
    if (total > MHI_IPCR_BUF_SIZE) return FALSE;

    UCHAR *pkt = (UCHAR *)ExAllocatePool2(0x0000000000000040ULL, total, 0x54525148u);
    if (!pkt) return FALSE;
    WifiMemZero(pkt, total);

    QRTR_HDR_V1 *hdr = (QRTR_HDR_V1 *)pkt;
    hdr->Version   = QRTR_PROTO_VER_1;
    hdr->Type      = type;
    hdr->SrcNodeId = QRTR_HOST_NODE_ID;
    hdr->SrcPortId = (type == QRTR_TYPE_DATA) ? QRTR_HOST_CLIENT_PORT : QRTR_PORT_CTRL;
    hdr->ConfirmRx = 0u;
    hdr->Size      = payloadLen;
    hdr->DstNodeId = dstNode;
    hdr->DstPortId = dstPort;
    if (payloadLen > 0 && payload) {
        WifiMemCopy(pkt + sizeof(QRTR_HDR_V1), payload, payloadLen);
    }

    BOOLEAN ok = MhiIpcrSend(ad, pkt, total);
    ExFreePoolWithTag(pkt, 0x54525148u);
    return ok;
}

/* =========================================================================
 * QMI Wire TLV Encoder / Decoder & Peach WLFW Boot Sequence
 * ========================================================================= */
static ULONG QmiAppendTlv(UCHAR *buf, ULONG off, UCHAR type, const void *val, USHORT len) {
    buf[off] = type;
    buf[off + 1] = (UCHAR)(len & 0xFFu);
    buf[off + 2] = (UCHAR)((len >> 8) & 0xFFu);
    if (len > 0 && val) WifiMemCopy(buf + off + 3u, val, len);
    return off + 3u + len;
}

static ULONG QmiAppendU8(UCHAR *buf, ULONG off, UCHAR type, UCHAR v) {
    return QmiAppendTlv(buf, off, type, &v, 1u);
}

static ULONG QmiAppendU32(UCHAR *buf, ULONG off, UCHAR type, uint32_t v) {
    return QmiAppendTlv(buf, off, type, &v, 4u);
}

static ULONG QmiAppendU64(UCHAR *buf, ULONG off, UCHAR type, uint64_t v) {
    return QmiAppendTlv(buf, off, type, &v, 8u);
}

static BOOLEAN QmiFindTlv(const UCHAR *tlvs, ULONG tlvsLen, UCHAR wantType,
                          const UCHAR **outData, USHORT *outLen) {
    ULONG pos = 0;
    while (pos + 3u <= tlvsLen) {
        UCHAR  t = tlvs[pos];
        USHORT l = (USHORT)tlvs[pos + 1] | ((USHORT)tlvs[pos + 2] << 8);
        if (pos + 3u + l > tlvsLen) break;
        if (t == wantType) {
            *outData = tlvs + pos + 3u;
            *outLen  = l;
            return TRUE;
        }
        pos += 3u + l;
    }
    return FALSE;
}

static BOOLEAN QmiParseResult(const UCHAR *tlvs, ULONG tlvsLen, USHORT *outRes, USHORT *outErr) {
    const UCHAR *d = NULL;
    USHORT l = 0;
    if (!QmiFindTlv(tlvs, tlvsLen, 0x02u, &d, &l) || l < 4u) return FALSE;
    *outRes = (USHORT)d[0] | ((USHORT)d[1] << 8);
    *outErr = (USHORT)d[2] | ((USHORT)d[3] << 8);
    return TRUE;
}

static BOOLEAN QmiSendAndWaitResp(PHAOTIAN_WIFI_ADAPTER ad, USHORT msgId,
                                  const UCHAR *reqTlvs, ULONG reqTlvLen,
                                  UCHAR *respTlvs, ULONG maxRespLen, ULONG *respTlvLen,
                                  USHORT *qmiResult, USHORT *qmiError) {
    ULONG pktLen = 7u + reqTlvLen;
    UCHAR *tx = (UCHAR *)ExAllocatePool2(0x0000000000000040ULL, pktLen, 0x4D514854u);
    UCHAR *rx = (UCHAR *)ExAllocatePool2(0x0000000000000040ULL, MHI_IPCR_BUF_SIZE, 0x4D514854u);
    if (!tx || !rx) {
        if (tx) ExFreePoolWithTag(tx, 0x4D514854u);
        if (rx) ExFreePoolWithTag(rx, 0x4D514854u);
        return FALSE;
    }

    USHORT txn = ++ad->QmiTxnId;
    tx[0] = QMI_REQUEST;
    tx[1] = (UCHAR)(txn & 0xFFu);
    tx[2] = (UCHAR)((txn >> 8) & 0xFFu);
    tx[3] = (UCHAR)(msgId & 0xFFu);
    tx[4] = (UCHAR)((msgId >> 8) & 0xFFu);
    tx[5] = (UCHAR)(reqTlvLen & 0xFFu);
    tx[6] = (UCHAR)((reqTlvLen >> 8) & 0xFFu);
    if (reqTlvLen > 0) WifiMemCopy(tx + 7u, reqTlvs, reqTlvLen);

    BOOLEAN sent = QrtrSendPacket(ad, QRTR_TYPE_DATA, ad->WlfwNode, ad->WlfwPort, tx, pktLen);
    ExFreePoolWithTag(tx, 0x4D514854u);
    if (!sent) {
        ExFreePoolWithTag(rx, 0x4D514854u);
        return FALSE;
    }

    BOOLEAN got = FALSE;
    for (ULONG tries = 0; tries < 25u; tries++) {
        ULONG rxLen = 0;
        if (!MhiIpcrPollRecv(ad, rx, MHI_IPCR_BUF_SIZE, &rxLen, 200u)) continue;
        if (rxLen < sizeof(QRTR_HDR_V1) + 7u) continue;
        QRTR_HDR_V1 *qh = (QRTR_HDR_V1 *)rx;
        if (qh->Type != QRTR_TYPE_DATA) continue;
        const UCHAR *qm = rx + sizeof(QRTR_HDR_V1);
        ULONG qmLen = qh->Size;
        if (qmLen < 7u) continue;
        UCHAR  qType = qm[0];
        USHORT qTxn  = (USHORT)qm[1] | ((USHORT)qm[2] << 8);
        USHORT qMsg  = (USHORT)qm[3] | ((USHORT)qm[4] << 8);
        USHORT qLen  = (USHORT)qm[5] | ((USHORT)qm[6] << 8);
        if (qType == QMI_RESPONSE && qTxn == txn && qMsg == msgId) {
            ULONG copy = (qLen < maxRespLen) ? qLen : maxRespLen;
            if (respTlvs && copy > 0) WifiMemCopy(respTlvs, qm + 7u, copy);
            if (respTlvLen) *respTlvLen = copy;
            USHORT res = 0, err = 0;
            QmiParseResult(qm + 7u, qLen, &res, &err);
            if (qmiResult) *qmiResult = res;
            if (qmiError)  *qmiError  = err;
            got = TRUE;
            break;
        }
    }
    ExFreePoolWithTag(rx, 0x4D514854u);
    return got;
}

static BOOLEAN QmiWaitIndication(PHAOTIAN_WIFI_ADAPTER ad, USHORT wantMsgId,
                                 UCHAR *outTlvs, ULONG maxLen, ULONG *outLen, ULONG timeoutMs) {
    UCHAR *rx = (UCHAR *)ExAllocatePool2(0x0000000000000040ULL, MHI_IPCR_BUF_SIZE, 0x4D514854u);
    if (!rx) return FALSE;
    BOOLEAN got = FALSE;
    ULONG elapsed = 0;
    while (elapsed < timeoutMs) {
        ULONG rxLen = 0;
        if (!MhiIpcrPollRecv(ad, rx, MHI_IPCR_BUF_SIZE, &rxLen, 100u)) {
            elapsed += 100u;
            continue;
        }
        if (rxLen < sizeof(QRTR_HDR_V1) + 7u) continue;
        QRTR_HDR_V1 *qh = (QRTR_HDR_V1 *)rx;
        if (qh->Type != QRTR_TYPE_DATA) continue;
        const UCHAR *qm = rx + sizeof(QRTR_HDR_V1);
        if (qh->Size < 7u) continue;
        USHORT qMsg = (USHORT)qm[3] | ((USHORT)qm[4] << 8);
        USHORT qLen = (USHORT)qm[5] | ((USHORT)qm[6] << 8);
        if (qm[0] == QMI_INDICATION && qMsg == wantMsgId) {
            ULONG copy = (qLen < maxLen) ? qLen : maxLen;
            if (outTlvs && copy > 0) WifiMemCopy(outTlvs, qm + 7u, copy);
            if (outLen) *outLen = copy;
            got = TRUE;
            break;
        }
    }
    ExFreePoolWithTag(rx, 0x4D514854u);
    return got;
}

static BOOLEAN QmiUploadChunkedFile(PHAOTIAN_WIFI_ADAPTER ad, USHORT msgId, ULONG bdfType,
                                    const WCHAR *ntPath) {
    PVOID fw = NULL;
    ULONG fwLen = 0;
    if (!PeachLoadFirmwareFile(ntPath, &fw, &fwLen)) return FALSE;

    UCHAR *tlvs = (UCHAR *)ExAllocatePool2(0x0000000000000040ULL, 6400u, 0x4D514854u);
    if (!tlvs) {
        ExFreePoolWithTag(fw, 0x57464854u);
        return FALSE;
    }

    BOOLEAN ok = TRUE;
    ULONG rem = fwLen;
    ULONG segId = 0;
    const UCHAR *ptr = (const UCHAR *)fw;
    while (rem > 0) {
        ULONG chunk = (rem > QMI_MAX_BDF_CHUNK) ? QMI_MAX_BDF_CHUNK : rem;
        UCHAR isEnd = (rem == chunk) ? 1u : 0u;
        ULONG off = 0;
        if (msgId == QMI_WLFW_BDF_DOWNLOAD_REQ) {
            off = QmiAppendU8(tlvs, off, 0x01u, 1u); /* valid */
            off = QmiAppendU32(tlvs, off, 0x10u, bdfType);
            off = QmiAppendU32(tlvs, off, 0x11u, (bdfType == QMI_BDF_TYPE_ELF) ? 0u : 0u); /* file_id */
            off = QmiAppendU32(tlvs, off, 0x12u, fwLen);
            off = QmiAppendU32(tlvs, off, 0x13u, segId);
            /* TLV 0x14: 2-byte length prefix + bytes */
            tlvs[off]     = 0x14u;
            tlvs[off + 1] = (UCHAR)((chunk + 2u) & 0xFFu);
            tlvs[off + 2] = (UCHAR)(((chunk + 2u) >> 8) & 0xFFu);
            tlvs[off + 3] = (UCHAR)(chunk & 0xFFu);
            tlvs[off + 4] = (UCHAR)((chunk >> 8) & 0xFFu);
            WifiMemCopy(tlvs + off + 5u, ptr, chunk);
            off += 5u + chunk;
            off = QmiAppendU8(tlvs, off, 0x15u, isEnd);
            off = QmiAppendU8(tlvs, off, 0x16u, 1u); /* bdf_type_valid */
        } else {
            /* QMI_WLFW_QDSS_TRACE_CONFIG_DOWNLOAD_REQ_V01 (0x0044) */
            off = QmiAppendU32(tlvs, off, 0x10u, rem);
            off = QmiAppendU32(tlvs, off, 0x11u, segId);
            tlvs[off]     = 0x12u;
            tlvs[off + 1] = (UCHAR)((chunk + 2u) & 0xFFu);
            tlvs[off + 2] = (UCHAR)(((chunk + 2u) >> 8) & 0xFFu);
            tlvs[off + 3] = (UCHAR)(chunk & 0xFFu);
            tlvs[off + 4] = (UCHAR)((chunk >> 8) & 0xFFu);
            WifiMemCopy(tlvs + off + 5u, ptr, chunk);
            off += 5u + chunk;
            off = QmiAppendU8(tlvs, off, 0x13u, isEnd);
        }

        USHORT res = 1, err = 0;
        if (!QmiSendAndWaitResp(ad, msgId, tlvs, off, NULL, 0, NULL, &res, &err) || res != 0u) {
            ad->QmiLastErr = err;
            ok = FALSE;
            break;
        }
        ptr += chunk;
        rem -= chunk;
        segId++;
    }

    ExFreePoolWithTag(tlvs, 0x4D514854u);
    ExFreePoolWithTag(fw, 0x57464854u);
    return ok;
}

static BOOLEAN QmiLoadDmaImageAndSend(PHAOTIAN_WIFI_ADAPTER ad, USHORT msgId,
                                      const WCHAR *ntPath, HAOTIAN_DMA_BUF *dmaBuf,
                                      BOOLEAN isTmeLite) {
    PVOID fw = NULL;
    ULONG fwLen = 0;
    if (!PeachLoadFirmwareFile(ntPath, &fw, &fwLen)) return FALSE;
    if (!PeachAllocDma(dmaBuf, fwLen, TRUE)) {
        ExFreePoolWithTag(fw, 0x57464854u);
        return FALSE;
    }
    WifiMemCopy(dmaBuf->Va, fw, fwLen);
    ExFreePoolWithTag(fw, 0x57464854u);
    WifiDmb();

    UCHAR tlvs[64];
    ULONG off = 0;
    if (isTmeLite) {
        off = QmiAppendU32(tlvs, off, 0x01u, 0u); /* WLFW_TME_LITE_PATCH_FILE_V01 */
        off = QmiAppendU64(tlvs, off, 0x02u, (uint64_t)dmaBuf->Pa.QuadPart);
        off = QmiAppendU32(tlvs, off, 0x03u, fwLen);
    } else {
        off = QmiAppendU64(tlvs, off, 0x01u, (uint64_t)dmaBuf->Pa.QuadPart);
        off = QmiAppendU32(tlvs, off, 0x02u, fwLen);
    }

    USHORT res = 1, err = 0;
    if (!QmiSendAndWaitResp(ad, msgId, tlvs, off, NULL, 0, NULL, &res, &err)) {
        return FALSE;
    }
    if (isTmeLite) {
        ad->TmeResult = ((ULONG)res << 16) | err;
        if (res != 0u && err == QMI_ERR_HARDWARE_RESTRICTED) {
            /* Stock-compatible non-fatal TME power-on result on Peach */
            return TRUE;
        }
    }
    if (res != 0u) {
        ad->QmiLastErr = err;
        return FALSE;
    }
    return TRUE;
}

/* WCN7850 / Peach target CE config (9 pipes) & 14-entry svc_to_ce_map for QMI_WLFW_WLAN_CFG_REQ */
typedef struct _QMI_CE_PIPE_CFG {
    uint32_t PipeNum;
    uint32_t PipeDir;
    uint32_t NEntries;
    uint32_t NBytesMax;
    uint32_t Flags;
} QMI_CE_PIPE_CFG;

typedef struct _QMI_SVC_TO_CE_MAP {
    uint32_t ServiceId;
    uint32_t PipeDir;
    uint32_t PipeNum;
} QMI_SVC_TO_CE_MAP;

static const QMI_CE_PIPE_CFG g_PeachTargetCeCfg[PEACH_CE_COUNT] = {
    { 0, 1,  16, 2048, 0x02 }, /* CE0: host->tgt HTC ctrl */
    { 1, 2,  32, 2048, 0x02 }, /* CE1: tgt->host HTC ctrl */
    { 2, 2,  32, 2048, 0x02 }, /* CE2: tgt->host WMI */
    { 3, 1,  32, 2048, 0x02 }, /* CE3: host->tgt WMI */
    { 4, 1, 256,  256, 0x06 }, /* CE4: host->tgt HTT */
    { 5, 2,  32, 2048, 0x02 }, /* CE5: tgt->host HTT/Misc */
    { 6, 1,  16, 2048, 0x02 }, /* CE6: reserved */
    { 7, 1,   2, 2048, 0x02 }, /* CE7: reserved */
    { 8, 2,  32, 2048, 0x02 }, /* CE8: reserved */
};

static const QMI_SVC_TO_CE_MAP g_PeachSvcMap[14] = {
    { 0x0001, 1, 0 }, { 0x0001, 2, 1 }, /* HTC CTRL */
    { 0x0100, 1, 3 }, { 0x0100, 2, 2 }, /* WMI CTRL */
    { 0x0101, 1, 3 }, { 0x0101, 2, 2 }, /* WMI DATA BE */
    { 0x0102, 1, 3 }, { 0x0102, 2, 2 }, /* WMI DATA BK */
    { 0x0103, 1, 3 }, { 0x0103, 2, 2 }, /* WMI DATA VI */
    { 0x0104, 1, 3 }, { 0x0104, 2, 2 }, /* WMI DATA VO */
    { 0x0300, 1, 4 }, { 0x0300, 2, 5 }, /* HTT DATA */
};

static BOOLEAN PeachRunQmiBootFsm(PHAOTIAN_WIFI_ADAPTER ad) {
    /* 1. QRTR HELLO (full 20-byte qrtr_ctrl_pkt) + NEW_LOOKUP for WLFW (0x0045, inst 0x02) */
    QRTR_CTRL_PKT ctrl;
    WifiMemZero(&ctrl, sizeof(ctrl));
    ctrl.Cmd = QRTR_TYPE_HELLO;
    QrtrSendPacket(ad, QRTR_TYPE_HELLO, QRTR_NODE_BCAST, QRTR_PORT_CTRL, &ctrl, (ULONG)sizeof(ctrl));

    WifiMemZero(&ctrl, sizeof(ctrl));
    ctrl.Cmd = QRTR_TYPE_NEW_LOOKUP;
    ctrl.Server.Service  = QMI_WLFW_SERVICE_ID;
    ctrl.Server.Instance = QMI_WLFW_SERVICE_INS_PEACH;
    QrtrSendPacket(ad, QRTR_TYPE_NEW_LOOKUP, QRTR_NODE_BCAST, QRTR_PORT_CTRL, &ctrl, (ULONG)sizeof(ctrl));

    UCHAR *rx = (UCHAR *)ExAllocatePool2(0x0000000000000040ULL, MHI_IPCR_BUF_SIZE, 0x4D514854u);
    if (!rx) return FALSE;

    BOOLEAN foundWlfw = FALSE;
    for (ULONG t = 0; t < 40u; t++) {
        ULONG rxLen = 0;
        if (!MhiIpcrPollRecv(ad, rx, MHI_IPCR_BUF_SIZE, &rxLen, 100u)) continue;
        if (rxLen < sizeof(QRTR_HDR_V1) + 4u) continue;
        QRTR_HDR_V1 *qh = (QRTR_HDR_V1 *)rx;
        if (qh->Type == QRTR_TYPE_HELLO) {
            /* Echo 20-byte HELLO so remote QRTR NS broadcasts NEW_SERVER entries */
            WifiMemZero(&ctrl, sizeof(ctrl));
            ctrl.Cmd = QRTR_TYPE_HELLO;
            QrtrSendPacket(ad, QRTR_TYPE_HELLO, qh->SrcNodeId, QRTR_PORT_CTRL, &ctrl, (ULONG)sizeof(ctrl));
            continue;
        }
        if (qh->Type == QRTR_TYPE_NEW_SERVER && qh->Size >= 20u) {
            const QRTR_CTRL_PKT *cp = (const QRTR_CTRL_PKT *)(rx + sizeof(QRTR_HDR_V1));
            if (cp->Server.Service == QMI_WLFW_SERVICE_ID) {
                ad->WlfwNode = cp->Server.Node;
                ad->WlfwPort = cp->Server.Port;
                foundWlfw = TRUE;
                break;
            }
        }
    }
    if (!foundWlfw) {
        MHI_EVT_CTX      *ectx = (MHI_EVT_CTX *)ad->EvtCtxBuf.Va;
        MHI_CHAN_CTX     *ch   = (MHI_CHAN_CTX *)ad->ChanCtxBuf.Va;
        MHI_RING_ELEMENT *er0  = (MHI_RING_ELEMENT *)ad->EvtRingBuf[0].Va;
        MHI_RING_ELEMENT *er1  = (MHI_RING_ELEMENT *)ad->EvtRingBuf[1].Va;
        WifiDmb();
        WifiWriteDebugDword(L"MhiEr0Idx",    ad->EvtRingRp[0]);
        WifiWriteDebugDword(L"MhiEr1Idx",    ad->EvtRingRp[1]);
        WifiWriteDebugDword(L"MhiEr0Word3",  er0[0].Info);
        WifiWriteDebugDword(L"MhiEr1Word3",  er1[0].Info);
        WifiWriteDebugDword(L"MhiEr1RpDiff", (ULONG)(ectx[1].Rp - ectx[1].RBase));
        WifiWriteDebugDword(L"MhiCh21RpDiff",(ULONG)(ch[MHI_CH_IPCR_IN].Rp - ch[MHI_CH_IPCR_IN].RBase));
        WifiWriteDebugDword(L"MhiCh20RpDiff",(ULONG)(ch[MHI_CH_IPCR_OUT].Rp - ch[MHI_CH_IPCR_OUT].RBase));
        ExFreePoolWithTag(rx, 0x4D514854u);
        ad->QmiErrStage = 0x201u;
        return FALSE;
    }
    ad->QmiState = 1u;

    /* 2. QMI_WLFW_IND_REGISTER_REQ (0x0020) */
    UCHAR tlvs[1024];
    ULONG off = 0;
    off = QmiAppendU8(tlvs, off, 0x10u, 1u); /* fw_ready_enable */
    off = QmiAppendU8(tlvs, off, 0x12u, 1u); /* msa_ready_enable */
    off = QmiAppendU8(tlvs, off, 0x13u, 1u); /* pin_connect_result_enable */
    off = QmiAppendU8(tlvs, off, 0x19u, 1u); /* request_mem_enable */
    off = QmiAppendU8(tlvs, off, 0x1Au, 1u); /* fw_mem_ready_enable */
    USHORT res = 1, err = 0;
    if (!QmiSendAndWaitResp(ad, QMI_WLFW_IND_REGISTER_REQ, tlvs, off, NULL, 0, NULL, &res, &err) || res != 0u) {
        ExFreePoolWithTag(rx, 0x4D514854u);
        ad->QmiErrStage = 0x202u; ad->QmiLastErr = err;
        return FALSE;
    }
    ad->QmiState = 2u;

    /* 3. QMI_WLFW_HOST_CAP_REQ (0x0034) */
    off = 0;
    off = QmiAppendU32(tlvs, off, 0x10u, 1u); /* num_clients */
    off = QmiAppendU32(tlvs, off, 0x11u, 0u); /* wake_msi */
    off = QmiAppendU64(tlvs, off, 0x1Bu, QMI_CNSS_FEATURE_PEACH);
    if (!QmiSendAndWaitResp(ad, QMI_WLFW_HOST_CAP_REQ, tlvs, off, NULL, 0, NULL, &res, &err) || res != 0u) {
        ExFreePoolWithTag(rx, 0x4D514854u);
        ad->QmiErrStage = 0x203u; ad->QmiLastErr = err;
        return FALSE;
    }
    ad->QmiState = 3u;

    /* 4. Wait for QMI_WLFW_REQUEST_MEM_IND (0x0035) and allocate DMA chunks */
    ULONG indLen = 0;
    if (QmiWaitIndication(ad, QMI_WLFW_REQUEST_MEM_IND, rx, MHI_IPCR_BUF_SIZE, &indLen, 4000u)) {
        const UCHAR *segTlv = NULL;
        USHORT segLen = 0;
        if (QmiFindTlv(rx, indLen, 0x01u, &segTlv, &segLen) && segLen >= 1u) {
            ULONG cnt = segTlv[0];
            if (cnt > MAX_QMI_MEM_CHUNKS) cnt = MAX_QMI_MEM_CHUNKS;
            ad->NumTargetMemChunks = cnt;
            /* Respond with TLV 0x01: count(u8) + cnt * {u64 addr, u32 type, u32 size} */
            UCHAR memResp[1 + MAX_QMI_MEM_CHUNKS * 16];
            memResp[0] = (UCHAR)cnt;
            ULONG roff = 1u;
            for (ULONG i = 0; i < cnt && (1u + (i + 1u) * 8u) <= segLen; i++) {
                uint32_t mSize = *(const uint32_t *)(segTlv + 1u + i * 8u);
                uint32_t mType = *(const uint32_t *)(segTlv + 1u + i * 8u + 4u);
                ad->TargetMemSizes[i] = mSize;
                ad->TargetMemTypes[i] = mType;
                PeachAllocDma(&ad->TargetMemBufs[i], mSize, TRUE);
                uint64_t pa = (uint64_t)ad->TargetMemBufs[i].Pa.QuadPart;
                WifiMemCopy(memResp + roff, &pa, 8u);
                WifiMemCopy(memResp + roff + 8u, &mType, 4u);
                WifiMemCopy(memResp + roff + 12u, &mSize, 4u);
                roff += 16u;
            }
            off = QmiAppendTlv(tlvs, 0u, 0x01u, memResp, (USHORT)roff);
            if (!QmiSendAndWaitResp(ad, QMI_WLFW_RESPOND_MEM_REQ, tlvs, off, NULL, 0, NULL, &res, &err) || res != 0u) {
                ExFreePoolWithTag(rx, 0x4D514854u);
                ad->QmiErrStage = 0x204u; ad->QmiLastErr = err;
                return FALSE;
            }
            QmiWaitIndication(ad, QMI_WLFW_FW_MEM_READY_IND, rx, MHI_IPCR_BUF_SIZE, &indLen, 4000u);
        }
    }
    ad->QmiState = 4u;

    /* 5. QMI_WLFW_CAP_REQ (0x0024) + Peach OL-CPR dynamic PDC voltage votes (TLV 0x22) */
    ULONG capLen = 0;
    if (!QmiSendAndWaitResp(ad, QMI_WLFW_CAP_REQ, NULL, 0u, rx, MHI_IPCR_BUF_SIZE, &capLen, &res, &err) || res != 0u) {
        ExFreePoolWithTag(rx, 0x4D514854u);
        ad->QmiErrStage = 0x205u; ad->QmiLastErr = err;
        return FALSE;
    }
    const UCHAR *d = NULL;
    USHORT l = 0;
    if (QmiFindTlv(rx, capLen, 0x10u, &d, &l) && l >= 4u) ad->QmiChipId = *(const uint32_t *)d;
    if (QmiFindTlv(rx, capLen, 0x11u, &d, &l) && l >= 4u) ad->QmiBoardId = *(const uint32_t *)d;
    if (QmiFindTlv(rx, capLen, 0x13u, &d, &l) && l >= 4u) ad->QmiFwVer = *(const uint32_t *)d;
    uint64_t fwCaps = 0;
    if (QmiFindTlv(rx, capLen, 0x1Au, &d, &l) && l >= 8u) {
        WifiMemCopy(&fwCaps, d, 8u);
        ad->QmiFwCapsLo = (ULONG)(fwCaps & 0xFFFFFFFFu);
    }
    if (QmiFindTlv(rx, capLen, 0x22u, &d, &l)) {
        PeachApplyOlCprTlv(ad, d, l);
    }
    ad->QmiState = 5u;

    /* 6. QMI_WLFW_TME_LITE_INFO_REQ (0x005B) - tmel_peach_20.elf */
    if (!QmiLoadDmaImageAndSend(ad, QMI_WLFW_TME_LITE_INFO_REQ,
            L"\\SystemRoot\\System32\\drivers\\haotian_fw\\peach\\tmel_peach_20.elf",
            &ad->TmeMemBuf, TRUE)) {
        ExFreePoolWithTag(rx, 0x4D514854u);
        ad->QmiErrStage = 0x206u;
        return FALSE;
    }
    ad->QmiState = 6u;

    /* 7. QMI_WLFW_BDF_DOWNLOAD_REQ - API 1 REGDB (regdb_xiaomi.bin) */
    if (!QmiUploadChunkedFile(ad, QMI_WLFW_BDF_DOWNLOAD_REQ, QMI_BDF_TYPE_REGDB,
            L"\\SystemRoot\\System32\\drivers\\haotian_fw\\peach\\regdb_xiaomi.bin")) {
        ExFreePoolWithTag(rx, 0x4D514854u);
        ad->QmiErrStage = 0x207u;
        return FALSE;
    }
    ad->QmiState = 7u;

    /* 8. QMI_WLFW_BDF_DOWNLOAD_REQ - API 1 Board Data ELF (bd_o2.elf) */
    if (!QmiUploadChunkedFile(ad, QMI_WLFW_BDF_DOWNLOAD_REQ, QMI_BDF_TYPE_ELF,
            L"\\SystemRoot\\System32\\drivers\\haotian_fw\\peach\\bd_o2.elf")) {
        ExFreePoolWithTag(rx, 0x4D514854u);
        ad->QmiErrStage = 0x208u;
        return FALSE;
    }
    ad->QmiState = 8u;

    /* 9. QMI_WLFW_M3_INFO_REQ (0x003C) - phy_ucode20.elf */
    if (!QmiLoadDmaImageAndSend(ad, QMI_WLFW_M3_INFO_REQ,
            L"\\SystemRoot\\System32\\drivers\\haotian_fw\\peach\\phy_ucode20.elf",
            &ad->M3MemBuf, FALSE)) {
        ExFreePoolWithTag(rx, 0x4D514854u);
        ad->QmiErrStage = 0x209u;
        return FALSE;
    }
    ad->QmiState = 9u;

    /* 10. Optional QMI_WLFW_AUX_UC_INFO_REQ (0x004E) if fw_caps & BIT(2) */
    if (fwCaps & QMI_WLANFW_AUX_UC_SUPPORT_BIT) {
        if (!QmiLoadDmaImageAndSend(ad, QMI_WLFW_AUX_UC_INFO_REQ,
                L"\\SystemRoot\\System32\\drivers\\haotian_fw\\peach\\aux_ucode20.elf",
                &ad->AuxUcMemBuf, FALSE)) {
            ExFreePoolWithTag(rx, 0x4D514854u);
            ad->QmiErrStage = 0x20Au;
            return FALSE;
        }
    }
    ad->QmiState = 10u;

    /* 11. QMI_WLFW_QDSS_CFG_DOWNLOAD_REQ (0x0044) - qdss_trace_config_v2.cfg */
    if (!QmiUploadChunkedFile(ad, QMI_WLFW_QDSS_CFG_DOWNLOAD_REQ, 0u,
            L"\\SystemRoot\\System32\\drivers\\haotian_fw\\peach\\qdss_trace_config_v2.cfg")) {
        ExFreePoolWithTag(rx, 0x4D514854u);
        ad->QmiErrStage = 0x20Bu;
        return FALSE;
    }
    ad->QmiState = 11u;

    /* 12. QMI_WLFW_WLAN_CFG_REQ (0x0021) - WCN7850 9-pipe CE & 14-entry svc map */
    off = 0;
    off = QmiAppendU8(tlvs, off, 0x10u, 1u); /* host_version valid */
    UCHAR ceBlob[1 + sizeof(g_PeachTargetCeCfg)];
    ceBlob[0] = (UCHAR)PEACH_CE_COUNT;
    WifiMemCopy(ceBlob + 1u, g_PeachTargetCeCfg, sizeof(g_PeachTargetCeCfg));
    off = QmiAppendTlv(tlvs, off, 0x11u, ceBlob, (USHORT)sizeof(ceBlob));
    UCHAR svcBlob[1 + sizeof(g_PeachSvcMap)];
    svcBlob[0] = 14u;
    WifiMemCopy(svcBlob + 1u, g_PeachSvcMap, sizeof(g_PeachSvcMap));
    off = QmiAppendTlv(tlvs, off, 0x12u, svcBlob, (USHORT)sizeof(svcBlob));
    if (!QmiSendAndWaitResp(ad, QMI_WLFW_WLAN_CFG_REQ, tlvs, off, NULL, 0, NULL, &res, &err) || res != 0u) {
        ExFreePoolWithTag(rx, 0x4D514854u);
        ad->QmiErrStage = 0x20Cu; ad->QmiLastErr = err;
        return FALSE;
    }
    ad->QmiState = 12u;

    /* 13. QMI_WLFW_WLAN_MODE_REQ (0x0022, MISSION=0) -> wait FW_READY_IND (0x0038) */
    off = 0;
    off = QmiAppendU32(tlvs, off, 0x01u, QMI_WLAN_MODE_MISSION);
    off = QmiAppendU8(tlvs, off, 0x10u, 1u); /* hw_debug = 0/1 */
    if (!QmiSendAndWaitResp(ad, QMI_WLFW_WLAN_MODE_REQ, tlvs, off, NULL, 0, NULL, &res, &err) || res != 0u) {
        ExFreePoolWithTag(rx, 0x4D514854u);
        ad->QmiErrStage = 0x20Du; ad->QmiLastErr = err;
        return FALSE;
    }
    if (!QmiWaitIndication(ad, QMI_WLFW_FW_READY_IND, rx, MHI_IPCR_BUF_SIZE, &indLen, 5000u)) {
        ExFreePoolWithTag(rx, 0x4D514854u);
        ad->QmiErrStage = 0x20Eu;
        return FALSE;
    }
    ExFreePoolWithTag(rx, 0x4D514854u);
    ad->QmiState = 13u;
    return TRUE;
}

/* =========================================================================
 * WCN7850 / Peach Copy Engine (CE0..CE5) + HTC + WMI Transport
 * ========================================================================= */
typedef struct _CE_SRNG_DESC {
    uint32_t AddrLo;
    uint32_t AddrHi;
    uint32_t Meta;
    uint32_t Length;
} CE_SRNG_DESC;

static BOOLEAN PeachInitCeRings(PHAOTIAN_WIFI_ADAPTER ad) {
    for (ULONG p = 0; p < 6u; p++) {
        if (!PeachAllocDma(&ad->CeRingBuf[p], PEACH_CE_RING_ENTRIES * (ULONG)sizeof(CE_SRNG_DESC), TRUE) ||
            !PeachAllocDma(&ad->CeDataBuf[p], PEACH_CE_RING_ENTRIES * PEACH_CE_BUF_SIZE, TRUE)) {
            return FALSE;
        }
        ad->CeWriteIdx[p] = 0u;
        ad->CeReadIdx[p]  = 0u;

        ULONG base = PEACH_CE_BASE_ADDR + p * PEACH_CE_STRIDE;
        uint64_t ringPa = (uint64_t)ad->CeRingBuf[p].Pa.QuadPart;
        PeachWrite32(ad, base + 0x00u, (uint32_t)(ringPa & 0xFFFFFFFFu));
        PeachWrite32(ad, base + 0x04u, (uint32_t)(ringPa >> 32));
        PeachWrite32(ad, base + 0x08u, PEACH_CE_RING_ENTRIES);

        /* Pre-populate RX pipes (CE1 HTC RX, CE2 WMI RX, CE5 HTT RX) */
        if (p == 1u || p == 2u || p == 5u) {
            CE_SRNG_DESC *d = (CE_SRNG_DESC *)ad->CeRingBuf[p].Va;
            uint64_t dataPa = (uint64_t)ad->CeDataBuf[p].Pa.QuadPart;
            for (ULONG i = 0; i < PEACH_CE_RING_ENTRIES - 1u; i++) {
                d[i].AddrLo = (uint32_t)((dataPa + i * PEACH_CE_BUF_SIZE) & 0xFFFFFFFFu);
                d[i].AddrHi = (uint32_t)((dataPa + i * PEACH_CE_BUF_SIZE) >> 32);
                d[i].Meta   = i;
                d[i].Length = PEACH_CE_BUF_SIZE;
            }
            ad->CeWriteIdx[p] = PEACH_CE_RING_ENTRIES - 1u;
            WifiDmb();
            PeachWrite32(ad, base + 0x10u, ad->CeWriteIdx[p]); /* HP */
        }
    }
    ad->CeReady = 1u;
    return TRUE;
}

static BOOLEAN PeachCeSend(PHAOTIAN_WIFI_ADAPTER ad, ULONG pipe, const void *buf, ULONG len) {
    if (!ad->CeReady || pipe >= 6u || len == 0 || len > PEACH_CE_BUF_SIZE) return FALSE;
    ULONG idx = ad->CeWriteIdx[pipe];
    UCHAR *slot = (UCHAR *)ad->CeDataBuf[pipe].Va + idx * PEACH_CE_BUF_SIZE;
    WifiMemCopy(slot, buf, len);
    WifiDmb();

    uint64_t slotPa = (uint64_t)ad->CeDataBuf[pipe].Pa.QuadPart + idx * PEACH_CE_BUF_SIZE;
    CE_SRNG_DESC *d = (CE_SRNG_DESC *)ad->CeRingBuf[pipe].Va;
    d[idx].AddrLo = (uint32_t)(slotPa & 0xFFFFFFFFu);
    d[idx].AddrHi = (uint32_t)(slotPa >> 32);
    d[idx].Meta   = idx;
    d[idx].Length = len;

    ad->CeWriteIdx[pipe] = (idx + 1u) % PEACH_CE_RING_ENTRIES;
    WifiDmb();
    if (ad->MhiMissionReady) {
        (void)MhiEnsureM0(ad, FALSE);
    }
    PeachWrite32(ad, PEACH_CE_BASE_ADDR + pipe * PEACH_CE_STRIDE + 0x10u, ad->CeWriteIdx[pipe]);
    return TRUE;
}

static BOOLEAN PeachHtcSendMsg(PHAOTIAN_WIFI_ADAPTER ad, ULONG pipe, UCHAR epId,
                               const void *payload, ULONG len) {
    if (len + 8u > PEACH_CE_BUF_SIZE) return FALSE;
    UCHAR frame[PEACH_CE_BUF_SIZE];
    frame[0] = epId;
    frame[1] = 0u; /* flags */
    frame[2] = (UCHAR)(len & 0xFFu);
    frame[3] = (UCHAR)((len >> 8) & 0xFFu);
    frame[4] = 0u; frame[5] = 0u; frame[6] = 0u; frame[7] = 0u;
    if (len > 0 && payload) WifiMemCopy(frame + 8u, payload, len);
    return PeachCeSend(ad, pipe, frame, len + 8u);
}

static BOOLEAN PeachWmiSendCmd(PHAOTIAN_WIFI_ADAPTER ad, uint32_t cmdId,
                               const void *body, ULONG bodyLen) {
    if (bodyLen + 4u > PEACH_CE_BUF_SIZE - 8u) return FALSE;
    UCHAR pkt[PEACH_CE_BUF_SIZE - 8u];
    WifiMemCopy(pkt, &cmdId, 4u);
    if (bodyLen > 0 && body) WifiMemCopy(pkt + 4u, body, bodyLen);
    return PeachHtcSendMsg(ad, 3u /* CE3 WMI TX */, (UCHAR)ad->WmiEndpointId, pkt, 4u + bodyLen);
}

static BOOLEAN PeachInitHtcAndWmi(PHAOTIAN_WIFI_ADAPTER ad) {
    /* Connect HTC WMI_CONTROL (0x0100) and HTT_DATA (0x0300) services over CE0 */
    uint32_t connWmi[4] = { HTC_MSG_CONNECT_SERVICE_ID, HTC_SVC_ID_WMI_CONTROL, 0, 0 };
    PeachHtcSendMsg(ad, 0u, 0u, connWmi, sizeof(connWmi));
    WifiSleepMs(20);
    ad->WmiEndpointId = 1u;

    uint32_t connHtt[4] = { HTC_MSG_CONNECT_SERVICE_ID, HTC_SVC_ID_HTT_DATA, 0, 0 };
    PeachHtcSendMsg(ad, 0u, 0u, connHtt, sizeof(connHtt));
    WifiSleepMs(20);
    ad->HttEndpointId = 2u;

    uint32_t setupDone[4] = { HTC_MSG_SETUP_COMPLETE_EX_ID, 0, 0, 0 };
    PeachHtcSendMsg(ad, 0u, 0u, setupDone, sizeof(setupDone));
    WifiSleepMs(20);
    ad->HtcReady = 1u;

    /* Send WMI_INIT_CMDID with default STA resource config */
    uint32_t wmiInit[16];
    WifiMemZero(wmiInit, sizeof(wmiInit));
    wmiInit[0] = 4u;   /* num_vdevs */
    wmiInit[1] = 32u;  /* num_peers */
    wmiInit[2] = 64u;  /* num_tids */
    wmiInit[3] = 2u;   /* num_active_peers */
    PeachWmiSendCmd(ad, WMI_INIT_CMDID, wmiInit, sizeof(wmiInit));
    WifiSleepMs(30);

    /* Create STA vdev 0 using adapter MAC address */
    uint32_t vdevCreate[8];
    WifiMemZero(vdevCreate, sizeof(vdevCreate));
    vdevCreate[0] = 0u; /* vdev_id = 0 */
    vdevCreate[1] = 2u; /* WMI_VDEV_TYPE_STA */
    vdevCreate[2] = 0u; /* subtype = 0 */
    WifiMemCopy(&vdevCreate[3], ad->CurrentMac, 6u);
    PeachWmiSendCmd(ad, WMI_VDEV_CREATE_CMDID, vdevCreate, sizeof(vdevCreate));
    ad->WmiReady = 1u;
    return TRUE;
}

/* =========================================================================
 * 802.11 Management Beacon/Probe-Response Parser & BSS Cache Updater
 * ========================================================================= */
static void PeachProcessMgmtRx(PHAOTIAN_WIFI_ADAPTER ad, const UCHAR *frame, ULONG len,
                               ULONG freqMhz, LONG rssi) {
    if (len < 36u) return; /* 24-byte 802.11 hdr + 12-byte fixed beacon/probe fields */
    UCHAR fc0 = frame[0];
    UCHAR ftype = (fc0 >> 2) & 0x03u;
    UCHAR fsub  = (fc0 >> 4) & 0x0Fu;
    if (ftype != 0u || (fsub != 8u && fsub != 5u)) return; /* Beacon(8) or ProbeResp(5) */

    const UCHAR *bssid = frame + 16u;
    ULONGLONG ts = 0;
    WifiMemCopy(&ts, frame + 24u, 8u);
    USHORT beaconInt = (USHORT)frame[32] | ((USHORT)frame[33] << 8);
    USHORT capInfo   = (USHORT)frame[34] | ((USHORT)frame[35] << 8);
    const UCHAR *ies = frame + 36u;
    ULONG ieLen      = len - 36u;
    if (ieLen > MAX_BSS_IE_LEN) ieLen = MAX_BSS_IE_LEN;

    /* Extract SSID IE (tag 0) */
    UCHAR ssid[32];
    UCHAR ssidLen = 0;
    WifiMemZero(ssid, sizeof(ssid));
    ULONG pos = 0;
    while (pos + 2u <= ieLen) {
        UCHAR tag = ies[pos];
        UCHAR tlen = ies[pos + 1];
        if (pos + 2u + tlen > ieLen) break;
        if (tag == 0u && tlen <= 32u) {
            ssidLen = tlen;
            WifiMemCopy(ssid, ies + pos + 2u, tlen);
            break;
        }
        pos += 2u + tlen;
    }

    LARGE_INTEGER now;
    KeQuerySystemTimePrecise(&now);

    KIRQL irql = KeAcquireSpinLockRaiseToDpc(&ad->BssLock);
    ULONG slot = MAX_BSS_ENTRIES;
    for (ULONG i = 0; i < MAX_BSS_ENTRIES; i++) {
        if (ad->BssList[i].Valid && WifiMemCmp(ad->BssList[i].Bssid, bssid, 6u) == 0) {
            slot = i;
            break;
        }
        if (!ad->BssList[i].Valid && slot == MAX_BSS_ENTRIES) {
            slot = i;
        }
    }
    if (slot < MAX_BSS_ENTRIES) {
        HAOTIAN_BSS_ENTRY *e = &ad->BssList[slot];
        if (!e->Valid) ad->BssCount++;
        e->Valid        = TRUE;
        WifiMemCopy(e->Bssid, bssid, 6u);
        e->SsidLen      = ssidLen;
        WifiMemCopy(e->Ssid, ssid, 32u);
        e->FreqMhz      = freqMhz ? freqMhz : 2412u;
        e->Channel      = (e->FreqMhz >= 5180u) ? ((e->FreqMhz - 5000u) / 5u)
                                                : ((e->FreqMhz >= 2412u) ? ((e->FreqMhz - 2407u) / 5u) : 1u);
        e->Rssi         = rssi;
        e->Capability   = capInfo;
        e->BeaconPeriod = beaconInt ? beaconInt : 100u;
        e->Timestamp    = ts;
        e->HostTime     = (ULONGLONG)now.QuadPart;
        e->IeLen        = ieLen;
        WifiMemCopy(e->IeData, ies, ieLen);
    }
    KeReleaseSpinLock(&ad->BssLock, irql);
}

/* =========================================================================
 * Peach PCI Command & SW Reset Sequence
 * Modeled on Linux ath12k_pci_sw_reset + patch 0490 (Bus Master fencing)
 * and stock Xiaomi 15 Pro cnss2.ko cnss_pci_set_wlaon_pwr_ctrl (0x1e62c).
 * ========================================================================= */
static uint16_t PeachReadPciCmd(PHAOTIAN_WIFI_ADAPTER ad) {
    if (ad->Cfg0Va) {
        return (uint16_t)(RawRead32(ad->Cfg0Va, 0x04u) & 0xFFFFu);
    }
    uint16_t cmd = 0;
    NdisMGetBusData(ad->MiniportAdapterHandle, 0, 0x04u, &cmd, 2u);
    return cmd;
}

static void PeachWritePciCmd(PHAOTIAN_WIFI_ADAPTER ad, uint16_t cmd) {
    if (ad->Cfg0Va) {
        uint32_t cur = RawRead32(ad->Cfg0Va, 0x04u);
        RawWrite32(ad->Cfg0Va, 0x04u, (cur & 0xFFFF0000u) | (uint32_t)cmd);
        (void)RawRead32(ad->Cfg0Va, 0x04u);
    } else {
        NdisMSetBusData(ad->MiniportAdapterHandle, 0, 0x04u, &cmd, 2u);
    }
}

static void PeachSetWlaonPwrCtrl(PHAOTIAN_WIFI_ADAPTER ad, BOOLEAN enable) {
    uint32_t val = PeachRead32(ad, PEACH_WLAON_QFPROM_PWR_CTRL);
    if (val == 0xFFFFFFFFu) return;
    /* Exact bit manipulation from stock cnss2.ko cnss_pci_set_wlaon_pwr_ctrl (0x1e718):
     * clear bits 0 and 2 (& ~0x5), then insert enable into bit 0. */
    val = (val & ~0x5u) | (enable ? 1u : 0u);
    PeachWrite32(ad, PEACH_WLAON_QFPROM_PWR_CTRL, val);
    if (enable) {
        WifiSleepMs(2);
    }
}

static void PeachSwReset(PHAOTIAN_WIFI_ADAPTER ad) {
    /* 1. Fence PCI Bus Master before reset (patch 0490), keep MEM + INTx Disable */
    uint16_t cmd = PeachReadPciCmd(ad);
    ad->PciCmdBefore = cmd;
    uint16_t fenced = (uint16_t)((cmd | (ad->Cfg0Va ? 0x0402u : 0x0002u)) & ~0x0004u);
    PeachWritePciCmd(ad, fenced);
    WifiSleepMs(5);

    /* 2. Configure WLAON power control & clear warm-entry cookies */
    PeachSetWlaonPwrCtrl(ad, TRUE);
    PeachWrite32(ad, PEACH_PCIE_Q6_COOKIE_ADDR, 0u);
    PeachWrite32(ad, PEACH_WLAON_WARM_SW_ENTRY, 0u);

    /* 3. Pulse PCIE_SOC_GLOBAL_RESET (0x3008) matching ath12k_pci_soc_global_reset */
    PeachWrite32(ad, PEACH_PCIE_SOC_GLOBAL_RESET, 1u);
    WifiSleepMs(20);
    PeachWrite32(ad, PEACH_PCIE_SOC_GLOBAL_RESET, 0u);
    WifiSleepMs(20);
    ad->CachedWindow = 0xFFFFFFFFu;

    /* 4. Assert MHICTRL.RESET and poll until PBL/RESET/READY */
    PeachWrite32(ad, MHI_MHICTRL, MHICTRL_RESET_MASK);
    for (ULONG t = 0; t < 1000u; t += 20u) {
        uint32_t ctrl = PeachRead32(ad, MHI_MHICTRL);
        uint32_t st   = PeachRead32(ad, MHI_MHISTATUS);
        uint32_t bhi  = PeachRead32(ad, MHI_BHI_OFF);
        ad->MhiCtrl   = ctrl;
        ad->MhiStatus = st;
        if (ctrl != 0xFFFFFFFFu && (ctrl & MHICTRL_RESET_MASK) == 0u) {
            uint32_t mhiState = (st & MHISTATUS_MHISTATE_MASK) >> MHISTATUS_MHISTATE_SHIFT;
            if (bhi >= 0x40u && bhi < PEACH_MAX_BAR_OFFSET && (bhi & 3u) == 0u) {
                uint32_t ee = PeachRead32(ad, bhi + BHI_EXECENV);
                if (ee == MHI_EE_PBL &&
                    (mhiState == MHI_STATE_RESET || mhiState == MHI_STATE_READY)) {
                    ad->SwResetDone = 2u; /* Full confirmed PBL + RESET/READY */
                    break;
                }
            }
            if (t >= 100u) {
                ad->SwResetDone = 1u; /* MHICTRL.RESET cleared */
                break;
            }
        }
        WifiSleepMs(20);
    }

    /* 5. Re-enable PCI Bus Master after confirmed reset (patch 0490) */
    uint16_t live = (uint16_t)(fenced | 0x0006u | (ad->Cfg0Va ? 0x0400u : 0u));
    PeachWritePciCmd(ad, live);
    ad->PciCmdAfter = PeachReadPciCmd(ad);
    WifiSleepMs(5);
}

/* =========================================================================
 * Public Peach Hardware Operations
 * ========================================================================= */
BOOLEAN PeachHwInitAndBoot(PHAOTIAN_WIFI_ADAPTER ad) {
    ad->InitStage = 10u;
    ad->CachedWindow = 0xFFFFFFFFu;

    /* Read PCI config VEN/DEV & ensure Memory Space is active */
    uint32_t venDev = 0;
    if (ad->Cfg0Va) {
        venDev = RawRead32(ad->Cfg0Va, 0x00u);
    } else {
        NdisMGetBusData(ad->MiniportAdapterHandle, 0 /* PCI_WHICHSPACE_CONFIG */, 0x00u, &venDev, 4u);
    }
    ad->PciVenDev = venDev;
    WifiWriteDebugDword(L"InitStage", 10u);
    WifiWriteDebugDword(L"PciVenDev", venDev);

    if (!ad->Bar0Va || venDev == 0u || venDev == 0xFFFFFFFFu) {
        ad->QmiErrStage = 0x001u;
        WifiFlushTelemetry(ad);
        return FALSE;
    }

    /* Snapshot pre-reset registers for diagnostics */
    ad->PreResetMhiVer = PeachRead32(ad, MHI_VER);
    ad->RawBar0_100    = PeachRead32(ad, 0x100u);
    ad->RawBar0_108    = PeachRead32(ad, 0x108u);
    uint32_t preBhi    = PeachRead32(ad, MHI_BHI_OFF);
    uint32_t preBhie   = PeachRead32(ad, MHI_BHIE_OFF);
    uint32_t preEe     = (preBhi >= 0x40u && preBhi < PEACH_MAX_BAR_OFFSET && (preBhi & 3u) == 0u)
                         ? PeachRead32(ad, preBhi + BHI_EXECENV) : 0xFFFFFFFFu;

    /* Match stock cnss2.ko: if UEFI already cold-booted Peach cleanly into PBL/AMSS
     * with valid BHI/BHIE offsets, do NOT pulse PCIE_SOC_GLOBAL_RESET (0x3008);
     * only ensure WLAON power control and PCI MEM + BusMaster + INTx Disable are active. */
    if (preBhi >= 0x40u && preBhi < PEACH_MAX_BAR_OFFSET &&
        preBhie >= 0x40u && preBhie < PEACH_MAX_BAR_OFFSET &&
        (preEe == MHI_EE_PBL || preEe == MHI_EE_AMSS)) {
        uint16_t cmd = PeachReadPciCmd(ad);
        ad->PciCmdBefore = cmd;
        uint16_t live = (uint16_t)(cmd | 0x0006u | (ad->Cfg0Va ? 0x0400u : 0u));
        PeachWritePciCmd(ad, live);
        ad->PciCmdAfter = PeachReadPciCmd(ad);
        PeachSetWlaonPwrCtrl(ad, TRUE);
        ad->SwResetDone = 3u; /* Cold PBL already clean, skipped global reset */
    } else {
        PeachSwReset(ad);
    }

    /* Read SoC HW version & MHI capability offsets post-reset */
    ad->SocHwVer  = PeachRead32(ad, PEACH_TCSR_SOC_HW_VERSION);
    ad->MhiRegLen = PeachRead32(ad, MHI_REGLEN);
    ad->MhiVer    = PeachRead32(ad, MHI_VER);
    ad->BhiOff    = PeachRead32(ad, MHI_BHI_OFF);
    ad->BhieOff   = PeachRead32(ad, MHI_BHIE_OFF);
    ad->ChdbOff   = PeachRead32(ad, MHI_CHDBOFF);
    ad->ErdbOff   = PeachRead32(ad, MHI_ERDBOFF);
    ad->MhiCtrl   = PeachRead32(ad, MHI_MHICTRL);
    ad->MhiStatus = PeachRead32(ad, MHI_MHISTATUS);
    ad->InitStage = 20u;
    WifiFlushTelemetry(ad);

    /* Validate BHI offset (mhi.ko keys on BHIOFF rather than MHIVER).
     * Never attempt BHI writes if BhiOff is 0, unaligned, or outside BAR0. */
    if (ad->BhiOff < 0x40u || ad->BhiOff >= PEACH_MAX_BAR_OFFSET || (ad->BhiOff & 3u) != 0u) {
        ad->QmiErrStage = 0x002u;
        WifiFlushTelemetry(ad);
        return FALSE;
    }

    /* Step A: Load amss20.bin via BHI + BHIE and wait for AMSS EE */
    ad->InitStage = 30u;
    if (!MhiLoadAmssBhiBhie(ad)) {
        WifiFlushTelemetry(ad);
        return FALSE;
    }

    /* Step B: Open IPCR channels 20/21 in AMSS mission mode (M0 already active) */
    ad->InitStage = 40u;
    if (!MhiStartIpcrChannels(ad)) {
        ad->QmiErrStage = 0x110u;
        WifiFlushTelemetry(ad);
        return FALSE;
    }
    WifiFlushTelemetry(ad);

    /* Step C: Execute full Peach QRTR + QMI WLFW boot FSM */
    ad->InitStage = 50u;
    if (!PeachRunQmiBootFsm(ad)) {
        WifiFlushTelemetry(ad);
        return FALSE;
    }
    WifiFlushTelemetry(ad);

    /* Step D: Initialize WCN7850 9-pipe CE + HTC + WMI */
    ad->InitStage = 60u;
    if (!PeachInitCeRings(ad) || !PeachInitHtcAndWmi(ad)) {
        ad->QmiErrStage = 0x301u;
        WifiFlushTelemetry(ad);
        return FALSE;
    }

    ad->InitStage = 100u;
    WifiFlushTelemetry(ad);
    return TRUE;
}

void PeachHwShutdown(PHAOTIAN_WIFI_ADAPTER ad) {
    if (ad->MhiMissionReady && ad->WlfwPort) {
        UCHAR tlvs[16];
        ULONG off = QmiAppendU32(tlvs, 0u, 0x01u, QMI_WLAN_MODE_OFF);
        QmiSendAndWaitResp(ad, QMI_WLFW_WLAN_MODE_REQ, tlvs, off, NULL, 0, NULL, NULL, NULL);
    }
    for (ULONG i = 0; i < 6u; i++) {
        PeachFreeDma(&ad->CeRingBuf[i]);
        PeachFreeDma(&ad->CeDataBuf[i]);
    }
    for (ULONG i = 0; i < MAX_QMI_MEM_CHUNKS; i++) PeachFreeDma(&ad->TargetMemBufs[i]);
    PeachFreeDma(&ad->TmeMemBuf);
    PeachFreeDma(&ad->M3MemBuf);
    PeachFreeDma(&ad->AuxUcMemBuf);
    for (ULONG i = 0; i < MHI_IPCR_RING_ELEMENTS; i++) {
        PeachFreeDma(&ad->IpcrTxData[i]);
        PeachFreeDma(&ad->IpcrRxData[i]);
    }
    PeachFreeDma(&ad->IpcrTxRingBuf);
    PeachFreeDma(&ad->IpcrRxRingBuf);
    for (ULONG i = 0; i < MHI_NUM_EVENT_RINGS; i++) {
        PeachFreeDma(&ad->EvtRingBuf[i]);
    }
    PeachFreeDma(&ad->CmdRingBuf);
    PeachFreeDma(&ad->CmdCtxBuf);
    PeachFreeDma(&ad->EvtCtxBuf);
    PeachFreeDma(&ad->ChanCtxBuf);
    PeachFreeDma(&ad->BhieVecBuf);
    PeachFreeDma(&ad->AmssFwBuf);
    if (ad->QmpVa)  { MmUnmapIoSpace((PVOID)ad->QmpVa,  HAOTIAN_AOSS_QMP_SIZE);   ad->QmpVa  = NULL; }
    if (ad->IpccVa) { MmUnmapIoSpace((PVOID)ad->IpccVa, HAOTIAN_IPCC_MPROC_SIZE); ad->IpccVa = NULL; }
    if (ad->Cfg0Va) { MmUnmapIoSpace((PVOID)ad->Cfg0Va, ad->Cfg0Len);             ad->Cfg0Va = NULL; }
    if (ad->Bar0Va) { MmUnmapIoSpace((PVOID)ad->Bar0Va, ad->Bar0Len);             ad->Bar0Va = NULL; }
}

BOOLEAN PeachHwStartScan(PHAOTIAN_WIFI_ADAPTER ad) {
    ad->ScanCount++;
    if (!ad->WmiReady) return FALSE;
    uint32_t scanCmd[16];
    WifiMemZero(scanCmd, sizeof(scanCmd));
    scanCmd[0] = ad->ScanCount; /* scan_id */
    scanCmd[1] = 0u;            /* vdev_id */
    scanCmd[2] = 40u;           /* dwell_time_active ms */
    scanCmd[3] = 110u;          /* dwell_time_passive ms */
    scanCmd[4] = 3000u;         /* max_scan_time ms */
    return PeachWmiSendCmd(ad, WMI_START_SCAN_CMDID, scanCmd, sizeof(scanCmd));
}

BOOLEAN PeachHwConnect(PHAOTIAN_WIFI_ADAPTER ad) {
    if (!ad->WmiReady) return FALSE;
    /* Locate matching BSS from cache */
    UCHAR bssid[6];
    ULONG freq = 2412u;
    BOOLEAN found = FALSE;

    KIRQL irql = KeAcquireSpinLockRaiseToDpc(&ad->BssLock);
    for (ULONG i = 0; i < MAX_BSS_ENTRIES; i++) {
        if (!ad->BssList[i].Valid) continue;
        if (ad->HasDesiredBssid && WifiMemCmp(ad->BssList[i].Bssid, ad->DesiredBssid, 6u) == 0) {
            WifiMemCopy(bssid, ad->BssList[i].Bssid, 6u);
            freq = ad->BssList[i].FreqMhz;
            found = TRUE;
            break;
        }
        if (ad->DesiredSsid.uSSIDLength > 0 &&
            ad->BssList[i].SsidLen == ad->DesiredSsid.uSSIDLength &&
            WifiMemCmp(ad->BssList[i].Ssid, ad->DesiredSsid.ucSSID, ad->DesiredSsid.uSSIDLength) == 0) {
            WifiMemCopy(bssid, ad->BssList[i].Bssid, 6u);
            freq = ad->BssList[i].FreqMhz;
            found = TRUE;
            break;
        }
    }
    KeReleaseSpinLock(&ad->BssLock, irql);
    if (!found) return FALSE;

    uint32_t startCmd[12];
    WifiMemZero(startCmd, sizeof(startCmd));
    startCmd[0] = 0u;    /* vdev_id */
    startCmd[1] = freq;  /* channel mhz */
    PeachWmiSendCmd(ad, WMI_VDEV_START_REQUEST_CMDID, startCmd, sizeof(startCmd));

    uint32_t peerCmd[6];
    WifiMemZero(peerCmd, sizeof(peerCmd));
    peerCmd[0] = 0u;
    WifiMemCopy(&peerCmd[1], bssid, 6u);
    PeachWmiSendCmd(ad, WMI_PEER_CREATE_CMDID, peerCmd, sizeof(peerCmd));

    uint32_t assocCmd[8];
    WifiMemZero(assocCmd, sizeof(assocCmd));
    assocCmd[0] = 0u;
    WifiMemCopy(&assocCmd[1], bssid, 6u);
    PeachWmiSendCmd(ad, WMI_PEER_ASSOC_CMDID, assocCmd, sizeof(assocCmd));

    uint32_t upCmd[6];
    WifiMemZero(upCmd, sizeof(upCmd));
    upCmd[0] = 0u;
    upCmd[1] = 1u; /* assoc_id */
    WifiMemCopy(&upCmd[2], bssid, 6u);
    PeachWmiSendCmd(ad, WMI_VDEV_UP_CMDID, upCmd, sizeof(upCmd));

    ad->Connected    = TRUE;
    ad->ConnectState = 2u;
    return TRUE;
}

BOOLEAN PeachHwDisconnect(PHAOTIAN_WIFI_ADAPTER ad) {
    ad->Connected    = FALSE;
    ad->ConnectState = 0u;
    if (!ad->WmiReady) return TRUE;
    uint32_t vdevId = 0u;
    PeachWmiSendCmd(ad, WMI_VDEV_DOWN_CMDID, &vdevId, sizeof(vdevId));
    PeachWmiSendCmd(ad, WMI_VDEV_STOP_CMDID, &vdevId, sizeof(vdevId));
    return TRUE;
}

BOOLEAN PeachHwInstallKey(PHAOTIAN_WIFI_ADAPTER ad, BOOLEAN pairwise, ULONG keyId,
                          const UCHAR *key, ULONG keyLen) {
    if (!ad->WmiReady || !key || keyLen > 32u) return FALSE;
    uint32_t cmd[16];
    WifiMemZero(cmd, sizeof(cmd));
    cmd[0] = 0u; /* vdev_id */
    cmd[1] = pairwise ? 0x01u : 0x02u;
    cmd[2] = keyId;
    cmd[3] = keyLen;
    WifiMemCopy(&cmd[4], key, keyLen);
    return PeachWmiSendCmd(ad, WMI_VDEV_INSTALL_KEY_CMDID, cmd, sizeof(cmd));
}

BOOLEAN PeachHwSendFrame(PHAOTIAN_WIFI_ADAPTER ad, const UCHAR *data, ULONG len) {
    if (!ad->WmiReady || !data || len == 0 || len > PEACH_CE_BUF_SIZE - 16u) return FALSE;
    /* Route 802.11 data/mgmt frames via CE4 (HTT DATA TX) */
    return PeachHtcSendMsg(ad, 4u, (UCHAR)ad->HttEndpointId, data, len);
}

void PeachHwPollEvents(PHAOTIAN_WIFI_ADAPTER ad) {
    if (ad->MhiMissionReady) {
        (void)MhiDrainCtrlEvents(ad, 0ULL, NULL);
    }
    if (!ad->CeReady) return;
    if (ad->MhiMissionReady && !MhiEnsureM0(ad, FALSE)) return;
    /* Drain CE2 (WMI RX) and CE5 (HTT RX) completed descriptors */
    ULONG rxPipes[2] = { 2u, 5u };
    for (ULONG k = 0; k < 2u; k++) {
        ULONG p = rxPipes[k];
        ULONG base = PEACH_CE_BASE_ADDR + p * PEACH_CE_STRIDE;
        ULONG tp = PeachRead32(ad, base + 0x14u) % PEACH_CE_RING_ENTRIES;
        while (ad->CeReadIdx[p] != tp) {
            ULONG idx = ad->CeReadIdx[p];
            CE_SRNG_DESC *d = (CE_SRNG_DESC *)ad->CeRingBuf[p].Va;
            ULONG pktLen = d[idx].Length;
            UCHAR *buf = (UCHAR *)ad->CeDataBuf[p].Va + idx * PEACH_CE_BUF_SIZE;
            if (pktLen > 12u && pktLen <= PEACH_CE_BUF_SIZE) {
                const UCHAR *htcPayload = buf + 8u;
                ULONG htcLen = pktLen - 8u;
                if (p == 2u && htcLen >= 4u) {
                    uint32_t evId = *(const uint32_t *)htcPayload;
                    if (evId == WMI_MGMT_RX_EVENTID && htcLen > 24u) {
                        uint32_t freq = *(const uint32_t *)(htcPayload + 8u);
                        int32_t  rssi = *(const int32_t *)(htcPayload + 12u);
                        PeachProcessMgmtRx(ad, htcPayload + 20u, htcLen - 20u, freq, rssi);
                    }
                } else if (p == 5u && htcLen > 24u) {
                    WifiIndicateRxFrame(ad, htcPayload, htcLen);
                }
            }
            /* Repost descriptor */
            d[idx].Length = PEACH_CE_BUF_SIZE;
            ad->CeReadIdx[p] = (idx + 1u) % PEACH_CE_RING_ENTRIES;
            ad->CeWriteIdx[p] = (ad->CeWriteIdx[p] + 1u) % PEACH_CE_RING_ENTRIES;
            PeachWrite32(ad, base + 0x10u, ad->CeWriteIdx[p]);
        }
    }
}
