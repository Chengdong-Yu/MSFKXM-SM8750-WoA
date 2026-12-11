/* SPDX-License-Identifier: BSD-2-Clause-Patent
 *
 * haotian_disp.c - Modular WDDM 2.0 Display Engine, 256-Byte E-EDID 1.4 + CTA-EXT,
 *                  Dynamic VRR (48-120 Hz), Multi-Resolution, & Rotation VidPN Module
 *                  for Xiaomi 15 Pro (SM8750, MONITOR\XMI8750).
 */

#include "haotiangpu.h"

typedef struct _HAOTIAN_RES_MODE {
    ULONG W;
    ULONG H;
} HAOTIAN_RES_MODE;

/* Portrait resolutions (9:20 native panel aspect ratio) */
static const HAOTIAN_RES_MODE kHaotianRes[] = {
    { 1440u, 3200u },
    { 1080u, 2400u },
    {  900u, 2000u },
    {  720u, 1600u },
};

/* Variable & stepped refresh rates (Hz) */
static const ULONG kHaotianRates[] = { 120u, 90u, 60u, 48u };

static void HaotianFillDtd(uint8_t dtd[18], ULONG w, ULONG h, ULONG hBlank, ULONG vBlank, ULONG hz)
{
    GpuMemZero(dtd, 18u);
    ULONG hTot = w + hBlank;
    ULONG vTot = h + vBlank;
    ULONG pclk10k = (ULONG)(((uint64_t)hTot * (uint64_t)vTot * (uint64_t)hz) / 10000ULL);
    if (pclk10k > 0xFFFFu) pclk10k = 0xFFFFu;
    if (pclk10k == 0u)     pclk10k = 1u;

    dtd[0]  = (uint8_t)(pclk10k & 0xFFu);
    dtd[1]  = (uint8_t)((pclk10k >> 8) & 0xFFu);
    dtd[2]  = (uint8_t)(w & 0xFFu);
    dtd[3]  = (uint8_t)(hBlank & 0xFFu);
    dtd[4]  = (uint8_t)((((w >> 8) & 0xFu) << 4) | ((hBlank >> 8) & 0xFu));
    dtd[5]  = (uint8_t)(h & 0xFFu);
    dtd[6]  = (uint8_t)(vBlank & 0xFFu);
    dtd[7]  = (uint8_t)((((h >> 8) & 0xFu) << 4) | ((vBlank >> 8) & 0xFu));
    dtd[8]  = 16u; /* H front porch = 16 */
    dtd[9]  = 16u; /* H sync width  = 16 */
    dtd[10] = 0x44u; /* V front porch = 4, V sync width = 4 */
    dtd[11] = 0x00u;
    /* Image size in mm: 220mm x 490mm (clean ~166 DPI -> 150-200% Windows scaling) */
    dtd[12] = (uint8_t)(220u & 0xFFu);
    dtd[13] = (uint8_t)(490u & 0xFFu);
    dtd[14] = (uint8_t)((((220u >> 8) & 0xFu) << 4) | ((490u >> 8) & 0xFu));
    dtd[15] = 0u;
    dtd[16] = 0u;
    dtd[17] = 0x1Eu; /* Digital separate sync +H +V */
}

/* Build 256-byte EDID 1.4 + CEA-861 CTA-EXT (MONITOR\XMI8750, 48-120 Hz VRR, 4 resolutions) */
void HaotianBuildEdid256(uint8_t *edid, ULONG w, ULONG h)
{
    static const char kName[13] = { 'X','i','a','o','m','i',' ','1','5',' ','P','r','o' };
    GpuMemZero(edid, 256u);

    /* Base EDID 1.4 header (Block 0: bytes 0..127) */
    edid[0] = 0x00; edid[1] = 0xFF; edid[2] = 0xFF; edid[3] = 0xFF;
    edid[4] = 0xFF; edid[5] = 0xFF; edid[6] = 0xFF; edid[7] = 0x00;
    /* Manufacturer 'XMI' = 0x61A9, Product 0x8750 -> PnP ID XMI8750 */
    edid[8]  = 0x61; edid[9]  = 0xA9;
    edid[10] = 0x50; edid[11] = 0x87;
    edid[12] = 0x01; edid[16] = 0x01; edid[17] = 0x24; /* Week 1, 2026 */
    edid[18] = 0x01; edid[19] = 0x04;                  /* EDID v1.4 */
    edid[20] = 0xA5;                                   /* Digital, 8-bit color depth, DisplayPort/DSI */
    edid[21] = 0x16; edid[22] = 0x31;                  /* 22cm x 49cm */
    edid[23] = 0x78;                                   /* Gamma 2.2 */
    edid[24] = 0x0B;                                   /* RGB + Preferred DTD1 + Continuous Freq (VRR) */
    edid[25] = 0xEE; edid[26] = 0x91; edid[27] = 0xA3; edid[28] = 0x54;
    edid[29] = 0x4C; edid[30] = 0x99; edid[31] = 0x26; edid[32] = 0x0F;
    edid[33] = 0x50; edid[34] = 0x54;
    for (ULONG i = 38u; i < 54u; i++) edid[i] = 0x01;

    /* DTD 1 (54..71): Native w x h @ 120 Hz (Preferred) */
    HaotianFillDtd(&edid[54], w, h, 64u, 32u, 120u);

    /* DTD 2 (72..89): Display Range Limits (1 - 120 Hz LTPO VRR, 1 - 405 kHz H, max 600 MHz) */
    edid[75] = 0xFDu;
    edid[76] = 0x08u; /* Max H rate offset +255 kHz */
    edid[77] = 1u;    /* Min V freq = 1 Hz (LTPO panel minimum) */
    edid[78] = 120u;  /* Max V freq = 120 Hz */
    edid[79] = 1u;    /* Min H freq = 1 kHz */
    edid[80] = 150u;  /* Max H freq = 150 + 255 = 405 kHz */
    edid[81] = 60u;   /* Max pixel clock = 600 MHz */
    edid[82] = 0x00u; /* Default GTF */
    edid[83] = 0x0Au;
    for (ULONG i = 84u; i < 90u; i++) edid[i] = 0x20u;

    /* DTD 3 (90..107): Monitor Name "Xiaomi 15 Pro" */
    edid[93] = 0xFCu;
    GpuMemCopy(&edid[95], kName, 13u);

    /* DTD 4 (108..125): Native w x h @ 60 Hz compatibility timing */
    HaotianFillDtd(&edid[108], w, h, 64u, 32u, 60u);

    edid[126] = 0x01u; /* 1 CEA-861 extension block follows */
    uint8_t sum0 = 0u;
    for (ULONG i = 0u; i < 127u; i++) sum0 = (uint8_t)(sum0 + edid[i]);
    edid[127] = (uint8_t)(0u - sum0);

    /* Block 1 (128..255): CEA-861 Extension v3 with 90/48 Hz + 1080p/900p/720p DTDs */
    edid[128] = 0x02u; /* CTA-861 Tag */
    edid[129] = 0x03u; /* Revision 3 */
    edid[130] = 0x04u; /* DTDs begin immediately at byte 128 + 4 = 132 */
    edid[131] = 0x00u; /* Pure RGB internal panel */

    HaotianFillDtd(&edid[132],     w,     h, 64u, 32u,  90u);
    HaotianFillDtd(&edid[150],     w,     h, 64u, 32u,  48u);
    HaotianFillDtd(&edid[168], 1080u, 2400u, 64u, 32u, 120u);
    HaotianFillDtd(&edid[186], 1080u, 2400u, 64u, 32u,  60u);
    HaotianFillDtd(&edid[204],  900u, 2000u, 64u, 32u, 120u);
    HaotianFillDtd(&edid[222],  720u, 1600u, 64u, 32u, 120u);

    uint8_t sum1 = 0u;
    for (ULONG i = 128u; i < 255u; i++) sum1 = (uint8_t)(sum1 + edid[i]);
    edid[255] = (uint8_t)(0u - sum1);
}

void HaotianDispInitMode(PHAOTIAN_GPU_ADAPTER ad)
{
    if (!ad) return;
    ULONG w = ad->FbWidth  ? ad->FbWidth  : HAOTIAN_GOP_WIDTH;
    ULONG h = ad->FbHeight ? ad->FbHeight : HAOTIAN_GOP_HEIGHT;
    ad->ActiveSrcW      = w;
    ad->ActiveSrcH      = h;
    ad->ActiveRefreshHz = 120u;
    ad->ActiveRotation  = 1u; /* D3DKMDT_VPPR_IDENTITY */
    ad->ActiveScaling   = 1u; /* D3DKMDT_VPPS_IDENTITY */
    ad->FbShadowValid   = FALSE;
    ad->LastPresentQpc  = KeQueryPerformanceCounter(NULL).QuadPart;
}

static BOOLEAN HaotianIsKnownRes(ULONG w, ULONG h)
{
    for (ULONG i = 0; i < (ULONG)(sizeof(kHaotianRes) / sizeof(kHaotianRes[0])); i++) {
        if ((w == kHaotianRes[i].W && h == kHaotianRes[i].H) ||
            (w == kHaotianRes[i].H && h == kHaotianRes[i].W)) {
            return TRUE;
        }
    }
    return FALSE;
}

static NTSTATUS AddOneSourceMode(
    HANDLE hSrcSet,
    const DXGK_VIDPNSOURCEMODESET_INTERFACE *pSrcIfc,
    ULONG w, ULONG h, ULONG fmt)
{
    uint8_t *mode = NULL;
    NTSTATUS st = pSrcIfc->pfnCreateNewModeInfo(hSrcSet, (PVOID *)&mode);
    if (!NT_SUCCESS(st) || !mode) return st;
    *(uint32_t *)(mode + 0x04u) = 1u;     /* GRAPHICS */
    *(uint32_t *)(mode + 0x08u) = w;
    *(uint32_t *)(mode + 0x0Cu) = h;
    *(uint32_t *)(mode + 0x10u) = w;
    *(uint32_t *)(mode + 0x14u) = h;
    *(uint32_t *)(mode + 0x18u) = w * 4u; /* Stride */
    *(uint32_t *)(mode + 0x1Cu) = fmt;
    *(uint32_t *)(mode + 0x20u) = 3u;     /* SRGB */
    *(uint32_t *)(mode + 0x24u) = 1u;     /* DIRECT */
    st = pSrcIfc->pfnAddMode(hSrcSet, mode);
    if (!NT_SUCCESS(st)) {
        pSrcIfc->pfnReleaseModeInfo(hSrcSet, mode);
        if (st != STATUS_GRAPHICS_MODE_ALREADY_IN_MODESET) return st;
    }
    return STATUS_SUCCESS;
}

static ULONG NormalizeRotation(ULONG rot)
{
    if (rot >= 1u && rot <= 4u) return rot;
    if (rot >= 5u && rot <= 16u) return ((rot - 1u) & 3u) + 1u; /* ROTATE*_OFFSET{90,180,270} */
    return 0u;
}

static NTSTATUS AddAllSourceModes(
    HANDLE hSrcSet,
    const DXGK_VIDPNSOURCEMODESET_INTERFACE *pSrcIfc,
    ULONG rot)
{
    (void)rot;
    static const ULONG kFmts[2] = { 22u /* X8R8G8B8 */, 21u /* A8R8G8B8 */ };

    /* Under WDDM 1.3+/2.x Path-Independent Rotation (Offset0=1, SupportSmoothRotation=1),
     * matched to BasicDisplay.sys (0x14000ef48) & qcdxkm8480.sys (0x140724550):
     * source modes stay in panel-native orientation for all rotations; dxgkrnl exposes
     * swapped WxH DEVMODEs to Win32/Settings while DWM pre-rotates its primary surface. */
    for (ULONG r = 0; r < (ULONG)(sizeof(kHaotianRes) / sizeof(kHaotianRes[0])); r++) {
        for (ULONG f = 0; f < 2u; f++) {
            NTSTATUS st = AddOneSourceMode(hSrcSet, pSrcIfc, kHaotianRes[r].W, kHaotianRes[r].H, kFmts[f]);
            if (!NT_SUCCESS(st)) return st;
        }
    }
    return STATUS_SUCCESS;
}

static NTSTATUS HaotianQueryVidPnInterface(
    PHAOTIAN_GPU_ADAPTER ad,
    HANDLE hVidPn,
    const DXGK_VIDPN_INTERFACE **ppVidPn)
{
    PFN_DXGKCB_QUERYVIDPNINTERFACE pfnQuery =
        (PFN_DXGKCB_QUERYVIDPNINTERFACE)ad->DxgkInterface.DxgkCbQueryVidPnInterface;
    if (!pfnQuery || !hVidPn || !ppVidPn) return STATUS_INVALID_PARAMETER;
    /* Exact match to Qualcomm qcdxkm8480.sys (0x14072a808): try V2 first, fallback to V1 */
    NTSTATUS st = pfnQuery(hVidPn, 2u, (const void **)ppVidPn);
    if (!NT_SUCCESS(st) || !*ppVidPn) {
        st = pfnQuery(hVidPn, 1u, (const void **)ppVidPn);
    }
    return st;
}

static NTSTATUS AddOneTargetMode(
    HANDLE hTgtSet,
    const DXGK_VIDPNTARGETMODESET_INTERFACE *pTgtIfc,
    ULONG vidPnVer,
    ULONG w, ULONG h, ULONG hz, BOOLEAN preferred)
{
    uint8_t *mode = NULL;
    NTSTATUS st = pTgtIfc->pfnCreateNewModeInfo(hTgtSet, (PVOID *)&mode);
    if (!NT_SUCCESS(st) || !mode) return st;
    *(uint32_t *)(mode + 0x08u) = 255u; /* VideoStandard = OTHER */
    *(uint32_t *)(mode + 0x0Cu) = w;
    *(uint32_t *)(mode + 0x10u) = h;
    *(uint32_t *)(mode + 0x14u) = w;
    *(uint32_t *)(mode + 0x18u) = h;
    *(uint32_t *)(mode + 0x1Cu) = hz;
    *(uint32_t *)(mode + 0x20u) = 1u;
    *(uint32_t *)(mode + 0x24u) = hz * h;
    *(uint32_t *)(mode + 0x28u) = 1u;
    *(uint64_t *)(mode + 0x30u) = (uint64_t)w * (uint64_t)h * (uint64_t)hz;
    *(uint32_t *)(mode + 0x38u) = 1u; /* PROGRESSIVE, VSyncFreqDivider=0 */
    /* WDDM 2.2+ D3DKMDT_WIRE_FORMAT_AND_PREFERENCE (+0x40), verified against qcdxkm8480.sys (0x140724b74 + 0x14079c9c0):
     * bits[1:0] = PreferredMode (1=PREFERRED, 2=NOTPREFERRED),
     * bits[7:2] = Rgb BPC bitmask (0x03 = 6bpc | 8bpc -> 0x0C).
     * Leaving Rgb=0 causes dxgkrnl WDDM 2.7 to reject all target modes with 0xC01E0306 (BugCheck 0x1A8 P1=0xA)! */
    *(uint32_t *)(mode + 0x40u) = (preferred ? 1u : 2u) | (0x03u << 2);
    if (vidPnVer >= 2u) {
        /* WDDM 2.9+ D3DKMDT_VIDPN_TARGET_MODE.MinimumVSyncFreq (+0x44/+0x48):
         * Expose full LTPO 1-120 Hz VRR / DRR floor (1/1 Hz) when VirtualRefreshRateSupport=1
         * (binary-verified dxgkrnl.sys 0x1403622a8..0x1403622e8 & 0x140376d98..0x140376e0c). */
        *(uint32_t *)(mode + 0x44u) = 1u;
        *(uint32_t *)(mode + 0x48u) = 1u;
    }
    st = pTgtIfc->pfnAddMode(hTgtSet, mode);
    if (!NT_SUCCESS(st)) {
        pTgtIfc->pfnReleaseModeInfo(hTgtSet, mode);
        if (st != STATUS_GRAPHICS_MODE_ALREADY_IN_MODESET) return st;
    }
    return STATUS_SUCCESS;
}

static NTSTATUS AddAllTargetModes(
    PHAOTIAN_GPU_ADAPTER ad,
    HANDLE hTgtSet,
    const DXGK_VIDPNTARGETMODESET_INTERFACE *pTgtIfc,
    ULONG vidPnVer)
{
    ULONG natW = ad->FbWidth  ? ad->FbWidth  : HAOTIAN_GOP_WIDTH;
    ULONG natH = ad->FbHeight ? ad->FbHeight : HAOTIAN_GOP_HEIGHT;

    for (ULONG r = 0; r < (ULONG)(sizeof(kHaotianRes) / sizeof(kHaotianRes[0])); r++) {
        for (ULONG v = 0; v < (ULONG)(sizeof(kHaotianRates) / sizeof(kHaotianRates[0])); v++) {
            BOOLEAN pref = (kHaotianRes[r].W == natW && kHaotianRes[r].H == natH && kHaotianRates[v] == 120u);
            NTSTATUS st = AddOneTargetMode(hTgtSet, pTgtIfc, vidPnVer, kHaotianRes[r].W, kHaotianRes[r].H, kHaotianRates[v], pref);
            if (!NT_SUCCESS(st)) return st;
        }
    }
    return STATUS_SUCCESS;
}

NTSTATUS HaotianDispIsSupportedVidPn(PVOID MiniportDeviceContext, PVOID pArgs)
{
    PHAOTIAN_GPU_ADAPTER ad = (PHAOTIAN_GPU_ADAPTER)MiniportDeviceContext;
    if (!ad || !pArgs) return STATUS_INVALID_PARAMETER;

    uint8_t *arg = (uint8_t *)pArgs;
    HANDLE hVidPn = *(HANDLE *)(arg + 0x00u);
    *(BOOLEAN *)(arg + 0x08u) = FALSE;
    if (!hVidPn) {
        *(BOOLEAN *)(arg + 0x08u) = TRUE;
        return STATUS_SUCCESS;
    }

    const DXGK_VIDPN_INTERFACE *pVidPn = NULL;
    NTSTATUS st = HaotianQueryVidPnInterface(ad, hVidPn, &pVidPn);
    if (!NT_SUCCESS(st) || !pVidPn) return st;

    HANDLE hTopo = NULL;
    const DXGK_VIDPNTOPOLOGY_INTERFACE *pTopo = NULL;
    st = pVidPn->pfnGetTopology(hVidPn, &hTopo, &pTopo);
    if (!NT_SUCCESS(st) || !pTopo) return st;

    SIZE_T numPaths = 0;
    st = pTopo->pfnGetNumPathsFromSource(hTopo, 0u, &numPaths);
    if (st == STATUS_GRAPHICS_DATASET_IS_EMPTY || (NT_SUCCESS(st) && numPaths == 0u)) {
        *(BOOLEAN *)(arg + 0x08u) = TRUE;
        return STATUS_SUCCESS;
    }
    if (!NT_SUCCESS(st) || numPaths > 1u) {
        return NT_SUCCESS(st) ? STATUS_SUCCESS : st;
    }

    const uint8_t *pPath = NULL;
    st = pTopo->pfnAcquireFirstPathInfo(hTopo, (const void **)&pPath);
    if (!NT_SUCCESS(st) || !pPath) return STATUS_SUCCESS;

    ULONG srcId = *(const uint32_t *)(pPath + 0x00u);
    ULONG tgtId = *(const uint32_t *)(pPath + 0x04u);
    ULONG pRot  = *(const uint32_t *)(pPath + 0x14u);
    pTopo->pfnReleasePathInfo(hTopo, pPath);

    {
        ULONG rBit = (pRot >= 1u && pRot <= 16u) ? (1u << pRot) : ((pRot == 0xFEu) ? (1u << 17) : (1u << 18));
        if ((ad->DispRotProbedMask & rBit) == 0u) {
            ad->DispRotProbedMask |= rBit;
            GpuWriteDebugDword(L"DispRotProbedMask", ad->DispRotProbedMask);
        }
    }

    BOOLEAN ok = TRUE;
    if (pRot != 0xFEu && NormalizeRotation(pRot) == 0u) {
        ok = FALSE;
    }
    HANDLE hSrcSet = NULL;
    const DXGK_VIDPNSOURCEMODESET_INTERFACE *pSrcIfc = NULL;
    if (ok && NT_SUCCESS(pVidPn->pfnAcquireSourceModeSet(hVidPn, srcId, &hSrcSet, &pSrcIfc)) && hSrcSet && pSrcIfc) {
        const uint8_t *pSrc = NULL;
        if (NT_SUCCESS(pSrcIfc->pfnAcquirePinnedModeInfo(hSrcSet, (const void **)&pSrc)) && pSrc) {
            ULONG sw = *(const uint32_t *)(pSrc + 0x08u);
            ULONG sh = *(const uint32_t *)(pSrc + 0x0Cu);
            /* Match BasicDisplay.sys & qcdxkm8480.sys: under WDDM PIR (Offset0=1), dxgkrnl
             * probes ROTATE90/270 with the native portrait source mode (1440x3200) pinned;
             * accept any known resolution without rejecting portrait-vs-rotation orientation. */
            if (!HaotianIsKnownRes(sw, sh)) {
                ok = FALSE;
            }
            pSrcIfc->pfnReleaseModeInfo(hSrcSet, pSrc);
        }
        pVidPn->pfnReleaseSourceModeSet(hVidPn, hSrcSet);
    }

    HANDLE hTgtSet = NULL;
    const DXGK_VIDPNTARGETMODESET_INTERFACE *pTgtIfc = NULL;
    if (ok && NT_SUCCESS(pVidPn->pfnAcquireTargetModeSet(hVidPn, tgtId, &hTgtSet, &pTgtIfc)) && hTgtSet && pTgtIfc) {
        const uint8_t *pTgt = NULL;
        if (NT_SUCCESS(pTgtIfc->pfnAcquirePinnedModeInfo(hTgtSet, (const void **)&pTgt)) && pTgt) {
            ULONG tw = *(const uint32_t *)(pTgt + 0x14u);
            ULONG th = *(const uint32_t *)(pTgt + 0x18u);
            if (!HaotianIsKnownRes(tw, th) || tw >= th) {
                ok = FALSE;
            }
            pTgtIfc->pfnReleaseModeInfo(hTgtSet, pTgt);
        }
        pVidPn->pfnReleaseTargetModeSet(hVidPn, hTgtSet);
    }

    *(BOOLEAN *)(arg + 0x08u) = ok;
    return STATUS_SUCCESS;
}

NTSTATUS HaotianDispRecommendFunctionalVidPn(PVOID MiniportDeviceContext, PVOID pArgs)
{
    (void)MiniportDeviceContext; (void)pArgs;
    return STATUS_GRAPHICS_NO_RECOMMENDED_FUNCTIONAL_VIDPN;
}

NTSTATUS HaotianDispEnumVidPnCofuncModality(PVOID MiniportDeviceContext, PVOID pArgs)
{
    PHAOTIAN_GPU_ADAPTER ad = (PHAOTIAN_GPU_ADAPTER)MiniportDeviceContext;
    if (!ad || !pArgs) return STATUS_INVALID_PARAMETER;

    uint8_t *arg = (uint8_t *)pArgs;
    HANDLE hVidPn    = *(HANDLE   *)(arg + 0x00u);
    ULONG  pivotType = *(uint32_t *)(arg + 0x08u);
    ULONG  pivotSrc  = *(uint32_t *)(arg + 0x0Cu);
    ULONG  pivotTgt  = *(uint32_t *)(arg + 0x10u);

    const DXGK_VIDPN_INTERFACE *pVidPn = NULL;
    NTSTATUS st = HaotianQueryVidPnInterface(ad, hVidPn, &pVidPn);
    if (!NT_SUCCESS(st) || !pVidPn) return st;

    HANDLE hTopo = NULL;
    const DXGK_VIDPNTOPOLOGY_INTERFACE *pTopo = NULL;
    st = pVidPn->pfnGetTopology(hVidPn, &hTopo, &pTopo);
    if (!NT_SUCCESS(st) || !pTopo) return st;

    const uint8_t *pPath = NULL;
    st = pTopo->pfnAcquireFirstPathInfo(hTopo, (const void **)&pPath);
    if (st == STATUS_GRAPHICS_DATASET_IS_EMPTY) return STATUS_SUCCESS;
    if (!NT_SUCCESS(st)) return st;

    while (pPath) {
        ULONG srcId = *(const uint32_t *)(pPath + 0x00u);
        ULONG tgtId = *(const uint32_t *)(pPath + 0x04u);
        ULONG scl   = *(const uint32_t *)(pPath + 0x0Cu);
        ULONG rot   = *(const uint32_t *)(pPath + 0x14u);

        /* Log distinct pivotType / rotation probes once for diagnostics */
        {
            ULONG pBit = (pivotType < 16u) ? (1u << pivotType) : (1u << 16);
            if ((ad->DispCofuncPivotMask & pBit) == 0u) {
                ad->DispCofuncPivotMask |= pBit;
                GpuWriteDebugDword(L"DispCofuncPivotMask", ad->DispCofuncPivotMask);
            }
            ULONG rBit = (rot >= 1u && rot <= 16u) ? (1u << rot) : ((rot == 0xFEu) ? (1u << 17) : (1u << 18));
            if ((ad->DispCofuncRotMask & rBit) == 0u) {
                ad->DispCofuncRotMask |= rBit;
                GpuWriteDebugDword(L"DispCofuncRotMask", ad->DispCofuncRotMask);
            }
        }

        /* Per Microsoft WDDM 1.3+ Path-Independent Rotation (PIR) specification & qcdxkm8480.sys:
         * On WDDM >= 0x4003 (ours is WDDM 2.0 = 0x5023), the primary path MUST have Offset0 = 1
         * (bit 4 = 0x10) and Offset90/180/270 = 0; clearing Offset0 triggers BugCheck 0x113
         * (VIDEO_DXGKRNL_FATAL_ERROR) when test-signing is enabled!
         * Also match qcdxkm8480.sys (0x140724180..0x140724cf4): skip updating when pinned or pivot. */
        BOOLEAN sclPinned = (scl >= 1u && scl <= 5u);
        BOOLEAN rotPinned = (rot >= 1u && rot <= 16u);
        BOOLEAN updPath = FALSE;
        uint8_t localPath[0x168];
        GpuMemCopy(localPath, pPath, sizeof(localPath));
        if (!sclPinned && !(pivotType == 3u && pivotSrc == srcId && pivotTgt == tgtId)) {
            *(uint32_t *)(localPath + 0x10u) = 0x0Fu; /* Identity|Centered|Stretched|AspectRatioCenteredMax */
            updPath = TRUE;
        }
        if (!rotPinned && !(pivotType == 4u && pivotSrc == srcId && pivotTgt == tgtId)) {
            *(uint32_t *)(localPath + 0x18u) = (*(uint32_t *)(localPath + 0x18u) & ~0xFFu) | 0x1Fu;
            /* Identity|Rotate90|Rotate180|Rotate270|Offset0 (Offset90/180/270 = 0) */
            updPath = TRUE;
        }
        if (updPath) {
            (void)pTopo->pfnUpdatePathSupportInfo(hTopo, localPath);
        }

        /* Source Mode Set */
        HANDLE hSrcSet = NULL;
        const DXGK_VIDPNSOURCEMODESET_INTERFACE *pSrcIfc = NULL;
        st = pVidPn->pfnAcquireSourceModeSet(hVidPn, srcId, &hSrcSet, &pSrcIfc);
        if (NT_SUCCESS(st) && hSrcSet && pSrcIfc) {
            const void *pPinned = NULL;
            NTSTATUS pinSt = pSrcIfc->pfnAcquirePinnedModeInfo(hSrcSet, &pPinned);
            if (NT_SUCCESS(pinSt) && pPinned) {
                pSrcIfc->pfnReleaseModeInfo(hSrcSet, pPinned);
            } else if (!(pivotType == 1u && pivotSrc == srcId)) {
                pVidPn->pfnReleaseSourceModeSet(hVidPn, hSrcSet);
                hSrcSet = NULL;
                HANDLE hNewSrc = NULL;
                const DXGK_VIDPNSOURCEMODESET_INTERFACE *pNewSrcIfc = NULL;
                if (NT_SUCCESS(pVidPn->pfnCreateNewSourceModeSet(hVidPn, srcId, &hNewSrc, &pNewSrcIfc)) && hNewSrc) {
                    if (NT_SUCCESS(AddAllSourceModes(hNewSrc, pNewSrcIfc, rot))) {
                        if (!NT_SUCCESS(pVidPn->pfnAssignSourceModeSet(hVidPn, srcId, hNewSrc))) {
                            pVidPn->pfnReleaseSourceModeSet(hVidPn, hNewSrc);
                        }
                    } else {
                        pVidPn->pfnReleaseSourceModeSet(hVidPn, hNewSrc);
                    }
                }
            }
            if (hSrcSet) pVidPn->pfnReleaseSourceModeSet(hVidPn, hSrcSet);
        }

        /* Target Mode Set */
        HANDLE hTgtSet = NULL;
        const DXGK_VIDPNTARGETMODESET_INTERFACE *pTgtIfc = NULL;
        st = pVidPn->pfnAcquireTargetModeSet(hVidPn, tgtId, &hTgtSet, &pTgtIfc);
        if (NT_SUCCESS(st) && hTgtSet && pTgtIfc) {
            const void *pPinned = NULL;
            NTSTATUS pinSt = pTgtIfc->pfnAcquirePinnedModeInfo(hTgtSet, &pPinned);
            if (NT_SUCCESS(pinSt) && pPinned) {
                pTgtIfc->pfnReleaseModeInfo(hTgtSet, pPinned);
            } else if (!(pivotType == 2u && pivotTgt == tgtId)) {
                pVidPn->pfnReleaseTargetModeSet(hVidPn, hTgtSet);
                hTgtSet = NULL;
                HANDLE hNewTgt = NULL;
                const DXGK_VIDPNTARGETMODESET_INTERFACE *pNewTgtIfc = NULL;
                if (NT_SUCCESS(pVidPn->pfnCreateNewTargetModeSet(hVidPn, tgtId, &hNewTgt, &pNewTgtIfc)) && hNewTgt) {
                    if (NT_SUCCESS(AddAllTargetModes(ad, hNewTgt, pNewTgtIfc, pVidPn->Version))) {
                        if (!NT_SUCCESS(pVidPn->pfnAssignTargetModeSet(hVidPn, tgtId, hNewTgt))) {
                            pVidPn->pfnReleaseTargetModeSet(hVidPn, hNewTgt);
                        }
                    } else {
                        pVidPn->pfnReleaseTargetModeSet(hVidPn, hNewTgt);
                    }
                }
            }
            if (hTgtSet) pVidPn->pfnReleaseTargetModeSet(hVidPn, hTgtSet);
        }

        const uint8_t *pNext = NULL;
        NTSTATUS nxtSt = pTopo->pfnAcquireNextPathInfo(hTopo, pPath, (const void **)&pNext);
        pTopo->pfnReleasePathInfo(hTopo, pPath);
        pPath = NT_SUCCESS(nxtSt) ? pNext : NULL;
    }
    return STATUS_SUCCESS;
}

NTSTATUS HaotianDispCommitVidPn(PVOID MiniportDeviceContext, PVOID pArgs)
{
    PHAOTIAN_GPU_ADAPTER ad = (PHAOTIAN_GPU_ADAPTER)MiniportDeviceContext;
    if (!ad || !pArgs) return STATUS_INVALID_PARAMETER;

    HANDLE hVidPn = *(HANDLE *)pArgs;
    const DXGK_VIDPN_INTERFACE *pVidPn = NULL;
    if (hVidPn && NT_SUCCESS(HaotianQueryVidPnInterface(ad, hVidPn, &pVidPn)) && pVidPn) {
            HANDLE hTopo = NULL;
            const DXGK_VIDPNTOPOLOGY_INTERFACE *pTopo = NULL;
            if (NT_SUCCESS(pVidPn->pfnGetTopology(hVidPn, &hTopo, &pTopo)) && pTopo) {
                const uint8_t *pPath = NULL;
                if (NT_SUCCESS(pTopo->pfnAcquireFirstPathInfo(hTopo, (const void **)&pPath)) && pPath) {
                    ULONG srcId = *(const uint32_t *)(pPath + 0x00u);
                    ULONG tgtId = *(const uint32_t *)(pPath + 0x04u);
                    ULONG scl   = *(const uint32_t *)(pPath + 0x0Cu);
                    ULONG rot   = *(const uint32_t *)(pPath + 0x14u);
                    ULONG normRot = NormalizeRotation(rot);
                    if (scl >= 1u && scl <= 4u) ad->ActiveScaling  = scl;
                    if (normRot != 0u)          ad->ActiveRotation = normRot;
                    pTopo->pfnReleasePathInfo(hTopo, pPath);

                    HANDLE hSrcSet = NULL;
                    const DXGK_VIDPNSOURCEMODESET_INTERFACE *pSrcIfc = NULL;
                    if (NT_SUCCESS(pVidPn->pfnAcquireSourceModeSet(hVidPn, srcId, &hSrcSet, &pSrcIfc)) && hSrcSet && pSrcIfc) {
                        const uint8_t *pSrc = NULL;
                        if (NT_SUCCESS(pSrcIfc->pfnAcquirePinnedModeInfo(hSrcSet, (const void **)&pSrc)) && pSrc) {
                            ULONG sw = *(const uint32_t *)(pSrc + 0x08u);
                            ULONG sh = *(const uint32_t *)(pSrc + 0x0Cu);
                            if (sw > 0u && sh > 0u) {
                                ad->ActiveSrcW = sw;
                                ad->ActiveSrcH = sh;
                            }
                            pSrcIfc->pfnReleaseModeInfo(hSrcSet, pSrc);
                        }
                        pVidPn->pfnReleaseSourceModeSet(hVidPn, hSrcSet);
                    }

                    HANDLE hTgtSet = NULL;
                    const DXGK_VIDPNTARGETMODESET_INTERFACE *pTgtIfc = NULL;
                    if (NT_SUCCESS(pVidPn->pfnAcquireTargetModeSet(hVidPn, tgtId, &hTgtSet, &pTgtIfc)) && hTgtSet && pTgtIfc) {
                        const uint8_t *pTgt = NULL;
                        if (NT_SUCCESS(pTgtIfc->pfnAcquirePinnedModeInfo(hTgtSet, (const void **)&pTgt)) && pTgt) {
                            ULONG num = *(const uint32_t *)(pTgt + 0x1Cu);
                            ULONG den = *(const uint32_t *)(pTgt + 0x20u);
                            ULONG hz  = (den > 0u) ? (num / den) : num;
                            if (hz >= 1u && hz <= 120u) {
                                ad->ActiveRefreshHz = hz;
                            }
                            pTgtIfc->pfnReleaseModeInfo(hTgtSet, pTgt);
                        }
                        pVidPn->pfnReleaseTargetModeSet(hVidPn, hTgtSet);
                    }
                }
            }
    }

    ad->CommitVidPnCalled++;
    ad->FbShadowValid = FALSE;
    ad->LastPresentQpc = KeQueryPerformanceCounter(NULL).QuadPart;
    KeSetEvent(&ad->FlipEvent, 0, FALSE);
    GpuWriteDebugDword(L"CommitVidPnCalled", ad->CommitVidPnCalled);
    GpuWriteDebugDword(L"ActiveSrcW",        ad->ActiveSrcW);
    GpuWriteDebugDword(L"ActiveSrcH",        ad->ActiveSrcH);
    GpuWriteDebugDword(L"ActiveRefreshHz",   ad->ActiveRefreshHz);
    GpuWriteDebugDword(L"ActiveRotation",    ad->ActiveRotation);
    return STATUS_SUCCESS;
}

/* WDDM 2.3+ required replacement for DxgkDdiCommitVidPn (verified against Microsoft d3dkmddi.h
 * & Snapdragon X2 Elite qcdxkm8480.sys 0x140727710..0x140727918):
 * DXGKARG_SETTIMINGSFROMVIDPN:
 *   +0x00 HANDLE hFunctionalVidPn
 *   +0x08 UINT   SetFlags
 *   +0x10 UINT  *pResultsFlags
 *   +0x18 UINT   PathCount
 *   +0x20 DXGK_SET_TIMING_PATH_INFO *pSetTimingPathInfo (flat array, stride 0x38 = 56 bytes)
 * DXGK_SET_TIMING_PATH_INFO (0x38 bytes):
 *   +0x00 VidPnTargetId, +0x04 OutputWireColorSpace, +0x08 SelectedWireFormat,
 *   +0x0C InputFlags, +0x10 OutputFlags,
 *   +0x18 TargetState (DXGK_CONNECTION_CHANGE: +0x18 ConnectionChangeId(8B),
 *                      +0x20 TargetId:24 | ConnectionStatus:4 | Reserved:4, +0x24..+0x2F union(12B)),
 *   +0x30 DiagnosticInfo(4B) */
NTSTATUS HaotianDispSetTimingsFromVidPn(PVOID MiniportDeviceContext, PVOID pSetTimings)
{
    PHAOTIAN_GPU_ADAPTER ad = (PHAOTIAN_GPU_ADAPTER)MiniportDeviceContext;
    if (!ad || !pSetTimings) return STATUS_INVALID_PARAMETER;

    uint8_t *arg = (uint8_t *)pSetTimings;
    HANDLE hFunctionalVidPn = *(HANDLE *)(arg + 0x00u);
    uint32_t setFlags       = *(uint32_t *)(arg + 0x08u);
    uint32_t *pResultsFlags = *(uint32_t **)(arg + 0x10u);
    uint32_t pathCount      = *(uint32_t *)(arg + 0x18u);
    uint8_t *pPaths         = *(uint8_t **)(arg + 0x20u);

    /* Apply VidPN source/target modes, scaling & rotation state using our CommitVidPn logic */
    if (hFunctionalVidPn) {
        (void)HaotianDispCommitVidPn(MiniportDeviceContext, &hFunctionalVidPn);
    }

    if (pResultsFlags) {
        *pResultsFlags = 0u; /* No ConnectionStatusChanges / NeedVidPnReevaluation */
    }
    static uint64_t s_ConnChangeSeq = 1ULL;
    if (pPaths && pathCount > 0u && pathCount <= 16u) {
        for (uint32_t i = 0; i < pathCount; i++) {
            uint8_t *pi = pPaths + (SIZE_T)i * 0x38u;
            uint32_t targetId = *(uint32_t *)(pi + 0x00u);
            /* Exact match to Qualcomm qcdxkm8480.sys (0x140727c08..0x140727e28):
             * - OutputFlags (+0x10) = 0
             * - TargetState.ConnectionChangeId (+0x18) = monotonic non-zero ID
             * - TargetState.TargetId[23:0] | ConnectionStatus[27:24] = 14 (0xE = LinkConfigurationSucceeded!)
             * - TargetState.MonitorConnect.BaseTargetType (+0x24) = 0x80000000 (D3DKMDT_VOT_INTERNAL)
             * - DiagnosticInfo (+0x30) = 0 */
            *(uint32_t *)(pi + 0x10u) = 0u;
            *(uint64_t *)(pi + 0x18u) = s_ConnChangeSeq++;
            *(uint32_t *)(pi + 0x20u) = (targetId & 0x00FFFFFFu) | (14u << 24);
            *(uint32_t *)(pi + 0x24u) = 0x80000000u; /* D3DKMDT_VOT_INTERNAL */
            *(uint32_t *)(pi + 0x28u) = 0u;
            *(uint32_t *)(pi + 0x2Cu) = 0u;
            *(uint32_t *)(pi + 0x30u) = 0u;
        }
    }

    static ULONG s_SetTimingsCnt = 0u;
    s_SetTimingsCnt++;
    if (s_SetTimingsCnt <= 4u) {
        GpuWriteDebugDword(L"SetTimingsCalled",  s_SetTimingsCnt);
        GpuWriteDebugDword(L"SetTimingsInFlags", setFlags);
        GpuWriteDebugDword(L"SetTimingsPathCnt", pathCount);
        if (pPaths && pathCount > 0u) {
            GpuWriteDebugDword(L"SetTimingsPath0Wire",    *(uint32_t *)(pPaths + 0x08u));
            GpuWriteDebugDword(L"SetTimingsPath0InFlags", *(uint32_t *)(pPaths + 0x0Cu));
        }
    }
    return STATUS_SUCCESS;
}

NTSTATUS HaotianDispUpdateActiveVidPnPresentPath(PVOID MiniportDeviceContext, PVOID pArgs)
{
    PHAOTIAN_GPU_ADAPTER ad = (PHAOTIAN_GPU_ADAPTER)MiniportDeviceContext;
    if (!ad || !pArgs) return STATUS_INVALID_PARAMETER;
    const uint8_t *pPath = (const uint8_t *)pArgs;
    ULONG scl = *(const uint32_t *)(pPath + 0x0Cu);
    ULONG rot = NormalizeRotation(*(const uint32_t *)(pPath + 0x14u));
    if (scl >= 1u && scl <= 4u) ad->ActiveScaling  = scl;
    if (rot != 0u)              ad->ActiveRotation = rot;
    ad->FbShadowValid  = FALSE;
    ad->LastPresentQpc = KeQueryPerformanceCounter(NULL).QuadPart;
    GpuWriteDebugDword(L"ActiveRotation", ad->ActiveRotation);
    return STATUS_SUCCESS;
}

NTSTATUS HaotianDispRecommendMonitorModes(PVOID MiniportDeviceContext, PVOID pArgs)
{
    PHAOTIAN_GPU_ADAPTER ad = (PHAOTIAN_GPU_ADAPTER)MiniportDeviceContext;
    if (!ad || !pArgs) return STATUS_INVALID_PARAMETER;

    uint8_t *arg = (uint8_t *)pArgs;
    HANDLE hSet = *(HANDLE *)(arg + 0x08u);
    const DXGK_MONITORSOURCEMODESET_INTERFACE *pIfc =
        *(const DXGK_MONITORSOURCEMODESET_INTERFACE **)(arg + 0x10u);
    if (!hSet || !pIfc) return STATUS_INVALID_PARAMETER;

    ULONG natW = ad->FbWidth  ? ad->FbWidth  : HAOTIAN_GOP_WIDTH;
    ULONG natH = ad->FbHeight ? ad->FbHeight : HAOTIAN_GOP_HEIGHT;

    for (ULONG r = 0; r < (ULONG)(sizeof(kHaotianRes) / sizeof(kHaotianRes[0])); r++) {
        for (ULONG v = 0; v < (ULONG)(sizeof(kHaotianRates) / sizeof(kHaotianRates[0])); v++) {
            ULONG w = kHaotianRes[r].W;
            ULONG h = kHaotianRes[r].H;
            ULONG hz = kHaotianRates[v];
            uint8_t *mode = NULL;
            NTSTATUS st = pIfc->pfnCreateNewModeInfo(hSet, (PVOID *)&mode);
            if (!NT_SUCCESS(st) || !mode) return st;

            *(uint32_t *)(mode + 0x08u) = 255u;
            *(uint32_t *)(mode + 0x0Cu) = w;
            *(uint32_t *)(mode + 0x10u) = h;
            *(uint32_t *)(mode + 0x14u) = w;
            *(uint32_t *)(mode + 0x18u) = h;
            *(uint32_t *)(mode + 0x1Cu) = hz;
            *(uint32_t *)(mode + 0x20u) = 1u;
            *(uint32_t *)(mode + 0x24u) = hz * h;
            *(uint32_t *)(mode + 0x28u) = 1u;
            *(uint64_t *)(mode + 0x30u) = (uint64_t)w * (uint64_t)h * (uint64_t)hz;
            *(uint32_t *)(mode + 0x38u) = 1u;
            *(uint32_t *)(mode + 0x40u) = 2u;   /* SRGB */
            *(uint32_t *)(mode + 0x44u) = 8u;
            *(uint32_t *)(mode + 0x48u) = 8u;
            *(uint32_t *)(mode + 0x4Cu) = 8u;
            *(uint32_t *)(mode + 0x50u) = 8u;
            *(uint32_t *)(mode + 0x54u) = 5u;   /* DRIVER */
            *(uint32_t *)(mode + 0x58u) = (w == natW && h == natH && hz == 120u) ? 1u : 2u;

            st = pIfc->pfnAddMode(hSet, mode);
            if (!NT_SUCCESS(st)) {
                pIfc->pfnReleaseModeInfo(hSet, mode);
                if (st != STATUS_GRAPHICS_MODE_ALREADY_IN_MODESET) return st;
            }
        }
    }
    return STATUS_SUCCESS;
}

NTSTATUS HaotianDispQueryVidPnHWCapability(PVOID MiniportDeviceContext, PVOID pArgs)
{
    (void)MiniportDeviceContext;
    if (!pArgs) return STATUS_INVALID_PARAMETER;
    /* Per Microsoft WDDM D3DKMDT_VIDPN_HW_CAPABILITY spec:
     * 0 = display pipeline natively handles rotation, scaling, cloning, color conversion
     * (setting DriverRotation=1 signals software fallback like BasicDisplay). */
    uint8_t *arg = (uint8_t *)pArgs;
    *(uint32_t *)(arg + 0x10u) &= ~0x3Fu;
    return STATUS_SUCCESS;
}

static BOOLEAN DispVsyncNotifyCb(PVOID Context)
{
    PHAOTIAN_GPU_ADAPTER ad = (PHAOTIAN_GPU_ADAPTER)Context;
    PFN_DXGKCB_NOTIFY_INTERRUPT pfnNotify =
        (PFN_DXGKCB_NOTIFY_INTERRUPT)ad->DxgkInterface.DxgkCbNotifyInterrupt;
    PFN_DXGKCB_QUEUE_DPC pfnQueueDpc =
        (PFN_DXGKCB_QUEUE_DPC)ad->DxgkInterface.DxgkCbQueueDpc;
    if (pfnNotify && ad->DxgkInterface.DeviceHandle) {
        pfnNotify(ad->DxgkInterface.DeviceHandle, ad->VsyncNotifyBuf);
    }
    if (pfnQueueDpc && ad->DxgkInterface.DeviceHandle) {
        return pfnQueueDpc(ad->DxgkInterface.DeviceHandle);
    }
    return TRUE;
}

/* Dynamic LTPO 1-120 Hz VRR VSync pacing loop:
 * Active: full ActiveRefreshHz (up to 120 Hz); steps down smoothly 120 -> 60 -> 24 -> 10 Hz
 * while VSync is requested, and drops to 1 Hz when VSync is disabled in deep idle.
 * Any Present / Flip / ControlInterrupt(Enable) / PointerPosition wakes FlipEvent immediately. */
void HaotianDispVsyncLoop(PHAOTIAN_GPU_ADAPTER ad)
{
    if (!ad) return;
    /* Elevate display VSync/flip pacing thread to real-time priority (24) */
    (void)KeSetPriorityThread(KeGetCurrentThread(), 24);
    LARGE_INTEGER freq;
    freq.QuadPart = 0;
    (void)KeQueryPerformanceCounter(&freq);
    int64_t qpcFreq = (freq.QuadPart > 0) ? freq.QuadPart : 19200000LL;
    int64_t idle60Thresh     = qpcFreq;               /* 1.0s -> 60 Hz */
    int64_t idle24Thresh     = (qpcFreq * 5LL) / 2LL; /* 2.5s -> 24 Hz (releases 1ms timer) */
    int64_t idleMinThresh    = qpcFreq * 5LL;         /* 5.0s -> 10 Hz (active VSync) / 1 Hz (LTPO deep idle) */
    int64_t boostBurstThresh = (qpcFreq * 3LL) / 2LL; /* 1.5s Burst OPP after active presentation/draw */
    int64_t boostIdleThresh  = (qpcFreq * 7LL) / 2LL; /* 3.5s Cruise -> Idle OPP */
    int64_t lastVsyncQpc = KeQueryPerformanceCounter(NULL).QuadPart;
    int64_t nextQpc = lastVsyncQpc;

    while (!ad->Stopping) {
        /* Modern Standby / display-off (D2/D3 or blanked): park cleanly with zero timer wakeups until D0 */
        if (ad->DisplayBlanked || ad->PowerState > 1u || ad->MonitorPowerState > 1u) {
            GpuSetHighResTimer(ad, FALSE);
            if (ad->CpuDom0BoostLvl != 0u && ad->CpuFreqLevel != 0u) {
                A830CpuFreqSetLevel(ad, 0u);
            }
            (void)KeWaitForSingleObject(&ad->FlipEvent, Executive, KernelMode, FALSE, NULL);
            lastVsyncQpc = KeQueryPerformanceCounter(NULL).QuadPart;
            nextQpc = lastVsyncQpc;
            continue;
        }

        ULONG baseHz = ad->ActiveRefreshHz ? ad->ActiveRefreshHz : 120u;
        if (baseHz < 1u)   baseHz = 1u;
        if (baseHz > 120u) baseHz = 120u;

        int64_t nowQpc = KeQueryPerformanceCounter(NULL).QuadPart;
        int64_t idleTicks = nowQpc - ad->LastPresentQpc;
        ULONG effHz = baseHz;
        if (idleTicks > idleMinThresh) {
            ULONG floorHz = ad->VsyncEnabled ? 10u : 1u;
            if (effHz > floorHz) effHz = floorHz;
        } else if (idleTicks > idle24Thresh) {
            if (effHz > 24u) effHz = 24u;
        } else if (idleTicks > idle60Thresh) {
            if (effHz > 60u) effHz = 60u;
        }
        /* Dynamically hold 1ms timer resolution ONLY at 60-120Hz; release in <=24Hz LTPO idle
         * so Windows enters deep ACPI _LPI retention (Oryon.C4 / Cluster.CL5) cleanly. */
        GpuSetHighResTimer(ad, (effHz >= 60u) ? TRUE : FALSE);

        /* 3-tier on-demand CPU DVFS: Burst (<1.5s) -> Cruise (<3.5s) -> cool Idle (>=3.5s) */
        if (ad->CpuDom0BoostLvl != 0u) {
            ULONG wantLvl = (idleTicks < boostBurstThresh) ? 2u
                          : ((idleTicks < boostIdleThresh) ? 1u : 0u);
            if (wantLvl != ad->CpuFreqLevel) {
                A830CpuFreqSetLevel(ad, wantLvl);
            }
        }

        int64_t frameTicks = qpcFreq / (int64_t)effHz;
        if (frameTicks < 1) frameTicks = 1;
        nextQpc += frameTicks;
        if (nextQpc < nowQpc - frameTicks || nextQpc > nowQpc + frameTicks * 2LL) {
            nextQpc = nowQpc + frameTicks;
        }

        while (!ad->Stopping) {
            nowQpc = KeQueryPerformanceCounter(NULL).QuadPart;
            int64_t remTicks = nextQpc - nowQpc;
            if (remTicks <= 0) break;
            /* Convert QPC ticks to negative 100ns units; wait full slice (up to 1.0s in 1 Hz
             * LTPO deep idle) on FlipEvent so idle power stays minimal yet wakes in 0ms on activity. */
            LONGLONG wait100ns = (remTicks * 10000000LL) / qpcFreq;
            LONGLONG maxSlice  = (effHz <= 10u) ? 10000000LL : 2500000LL;
            if (wait100ns > maxSlice) wait100ns = maxSlice;
            if (wait100ns >= 10000LL) {
                LARGE_INTEGER rel;
                rel.QuadPart = -wait100ns;
                NTSTATUS wst = KeWaitForSingleObject(&ad->FlipEvent, Executive, KernelMode, FALSE, &rel);
                if (ad->Stopping) break;
                if (wst == STATUS_SUCCESS) {
                    /* Flip/Present/VSyncEnable/Pointer woke LTPO VRR: immediately boost CPU and
                     * clamp nextQpc to ActiveRefreshHz cadence so we wake in 0ms from deep idle
                     * without ever exceeding baseHz VSync rate during rapid input events. */
                    nowQpc = KeQueryPerformanceCounter(NULL).QuadPart;
                    ad->LastPresentQpc = nowQpc;
                    if (ad->CpuDom0BoostLvl != 0u && ad->CpuFreqLevel < 2u) {
                        A830CpuFreqSetLevel(ad, 2u);
                    }
                    ULONG wakeHz = ad->ActiveRefreshHz ? ad->ActiveRefreshHz : 120u;
                    if (wakeHz < 1u)   wakeHz = 1u;
                    if (wakeHz > 120u) wakeHz = 120u;
                    int64_t minTicks = qpcFreq / (int64_t)wakeHz;
                    if (minTicks < 1) minTicks = 1;
                    int64_t earliestQpc = lastVsyncQpc + minTicks;
                    if (nowQpc >= earliestQpc) {
                        nextQpc = nowQpc;
                        break;
                    }
                    if (nextQpc > earliestQpc) nextQpc = earliestQpc;
                }
            } else if (wait100ns > 0) {
                LARGE_INTEGER rel;
                rel.QuadPart = -wait100ns;
                (void)KeDelayExecutionThread(KernelMode, FALSE, &rel);
                break;
            } else {
                break;
            }
        }
        if (ad->Stopping) break;
        lastVsyncQpc = KeQueryPerformanceCounter(NULL).QuadPart;

        /* Blit Segment 2 secondary buffer flip to 0xFC800000 if pending */
        ULONG off = ad->PendingFlipOffset;
        if (off > 0u && ad->FbVa && ad->FbSize > 0u &&
            (uint64_t)off + (uint64_t)ad->FbSize <= (uint64_t)ad->FbMapSize) {
            ad->PendingFlipOffset = 0u;
            const volatile uint64_t *src = (const volatile uint64_t *)(ad->FbVa + off);
            volatile uint64_t *dst       = (volatile uint64_t *)ad->FbVa;
            SIZE_T qwords = ad->FbSize >> 3;
            for (SIZE_T i = 0; i < qwords; i++) {
                dst[i] = src[i];
            }
            ad->LastPresentQpc = KeQueryPerformanceCounter(NULL).QuadPart;
            ad->PresentsCount++;
        }

        if (ad->VsyncEnabled && ad->DxgkInterface.DeviceHandle &&
            ad->DxgkInterface.DxgkCbSynchronizeExecution) {
            uint64_t scanPa = ad->CurrentScanoutPa ? ad->CurrentScanoutPa : (uint64_t)ad->FbPhys.QuadPart;
            GpuMemZero(ad->VsyncNotifyBuf, sizeof(ad->VsyncNotifyBuf));
            ad->VsyncNotifyBuf[0] = DXGK_INTERRUPT_CRTC_VSYNC;
            ad->VsyncNotifyBuf[2] = 0u;
            *(uint64_t *)(&ad->VsyncNotifyBuf[4]) = scanPa;
            ad->VsyncNotifyBuf[6] = 1u;

            PFN_DXGKCB_SYNCHRONIZE_EXECUTION pfnSync =
                (PFN_DXGKCB_SYNCHRONIZE_EXECUTION)ad->DxgkInterface.DxgkCbSynchronizeExecution;
            BOOLEAN retVal = FALSE;
            NTSTATUS st = pfnSync(ad->DxgkInterface.DeviceHandle, DispVsyncNotifyCb, ad, 0u, &retVal);
            if (!NT_SUCCESS(st)) {
                KIRQL fbIrql = KeAcquireSpinLockRaiseToDpc(&ad->SubmitLock);
                (void)DispVsyncNotifyCb(ad);
                KeReleaseSpinLock(&ad->SubmitLock, fbIrql);
            }
            ad->VsyncCount++;
            if (ad->VsyncCount == 1u) {
                GpuWriteDebugDword(L"VsyncFirstOk", 1u);
            }
        }
    }
    PsTerminateSystemThread(STATUS_SUCCESS);
}
