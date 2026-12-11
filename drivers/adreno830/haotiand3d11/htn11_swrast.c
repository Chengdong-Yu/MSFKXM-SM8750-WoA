/* SPDX-License-Identifier: BSD-2-Clause-Patent
 *
 * htn11_swrast.c - Native D3D11 SM4.0/SM5.0 Pre-decoded IR Shader VM,
 *                  2D Fast-Path Scanline Rasterizer & 8-Core Worker Pool
 *                  for Haotian Native DirectX 11 UMD (haotiand3d11.dll).
 */
#include "htn11_swrast.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>
#if defined(__aarch64__) && defined(__ARM_NEON)
#include <arm_neon.h>
#endif

/* =========================================================================
 * Pre-decoded Compact Shader IR Structures
 * ========================================================================= */
#define HTN11_OPND_NEG     0x01u
#define HTN11_OPND_ABS     0x02u
#define HTN11_OPND_IDSWZ   0x04u
#define HTN11_OPND_REL0     0x08u
#define HTN11_OPND_REL1     0x10u
#define HTN11_OPND_REL1_DIV 0x20u /* Per-lane divergent relative CB index in ARM64 JIT */

typedef struct _HTN11_OPND {
    uint8_t  type;
    uint8_t  mask;
    uint8_t  flags;
    uint8_t  swz[4];
    uint8_t  relType;
    uint8_t  relComp;
    uint16_t idx0;
    uint16_t idx1;
    uint16_t relReg;
} HTN11_OPND;

typedef struct _HTN11_INSN {
    uint16_t   op;
    uint16_t   jumpTarget;
    uint8_t    sat;
    uint8_t    testNz;
    uint8_t    retType;
    uint8_t    pad;
    int8_t     texOffU;
    int8_t     texOffV;
    HTN11_OPND dst;
    HTN11_OPND dst2;
    HTN11_OPND src[3];
} HTN11_INSN;

/* =========================================================================
 * Scalar / Half-Float Helpers
 * ========================================================================= */
static inline float Clamp01(float x)
{
    if (x != x || x <= 0.0f) return 0.0f;
    if (x >= 1.0f) return 1.0f;
    return x;
}

static inline int32_t FastFloorF(float f)
{
    int32_t i = (int32_t)f;
    return (f < (float)i) ? (i - 1) : i;
}

static inline uint32_t Div255Round(uint32_t x)
{
    uint32_t t = x + 128u;
    return (t + (t >> 8)) >> 8;
}

/* Precomputed 8-bit Linear<->sRGB LUTs for dwmcore.dll PS#03/#04/#05 FastPaths 6/7/8 */
static uint8_t g_LinToSrgbLut[256];
static uint8_t g_SrgbToLinLut[256];
static volatile int g_GammaLutsReady = 0;

static void InitGammaLuts(void)
{
    if (g_GammaLutsReady) return;
    for (uint32_t i = 0u; i < 256u; i++) {
        double x = (double)i / 255.0;
        double s = (x <= 0.0031308) ? (12.92 * x) : (1.055 * pow(x, 1.0 / 2.4) - 0.055);
        long si = lround(s * 255.0);
        if (si < 0) si = 0; else if (si > 255) si = 255;
        g_LinToSrgbLut[i] = (uint8_t)si;

        double l = (x <= 0.04045) ? (x / 12.92) : pow((x + 0.055) / 1.055, 2.4);
        long li = lround(l * 255.0);
        if (li < 0) li = 0; else if (li > 255) li = 255;
        g_SrgbToLinLut[i] = (uint8_t)li;
    }
    g_GammaLutsReady = 1;
}

static inline float HalfToFloat(uint16_t h)
{
    uint32_t s = (uint32_t)(h & 0x8000u) << 16;
    uint32_t e = (h >> 10) & 0x1Fu;
    uint32_t m = h & 0x3FFu;
    uint32_t f;
    if (e == 0u) {
        if (m == 0u) {
            f = s;
        } else {
            e = 127u - 14u;
            while ((m & 0x400u) == 0u) { m <<= 1; e--; }
            m &= 0x3FFu;
            f = s | (e << 23) | (m << 13);
        }
    } else if (e == 31u) {
        f = s | 0x7F800000u | (m << 13);
    } else {
        f = s | ((e + 112u) << 23) | (m << 13);
    }
    float out;
    memcpy(&out, &f, sizeof(out));
    return out;
}

static inline uint16_t FloatToHalf(float fv)
{
    uint32_t x;
    memcpy(&x, &fv, sizeof(x));
    uint16_t s = (uint16_t)((x >> 16) & 0x8000u);
    int32_t  e = (int32_t)((x >> 23) & 0xFFu) - 127 + 15;
    uint32_t m = x & 0x7FFFFFu;
    if (e <= 0) return s;
    if (e >= 31) return (uint16_t)(s | 0x7C00u);
    return (uint16_t)(s | ((uint16_t)e << 10) | (uint16_t)(m >> 13));
}

/* =========================================================================
 * Raw Operand Decoder (Used ONLY once at Shader Creation!)
 * ========================================================================= */
typedef struct _IR_BUILD_CTX {
    HTN11_INSN *insns;
    uint32_t    nInsns;
    uint32_t    capInsns;
    HTN11_VEC4 *imms;
    uint32_t    nImms;
    uint32_t    capImms;
} IR_BUILD_CTX;

static uint16_t AddImmVec4(IR_BUILD_CTX *ctx, const uint32_t imm[4])
{
    if (ctx->nImms >= ctx->capImms) {
        uint32_t newCap = ctx->capImms ? (ctx->capImms * 2u) : 32u;
        HTN11_VEC4 *p = (HTN11_VEC4 *)realloc(ctx->imms, (size_t)newCap * sizeof(HTN11_VEC4));
        if (!p) return 0u;
        ctx->imms = p;
        ctx->capImms = newCap;
    }
    uint32_t idx = ctx->nImms++;
    memcpy(ctx->imms[idx].u, imm, 16u);
    return (uint16_t)(idx & 0xFFFFu);
}

static uint32_t DecodeOperandRaw(
    IR_BUILD_CTX *ctx,
    const uint32_t *code,
    uint32_t pos,
    uint32_t limit,
    HTN11_OPND *op)
{
    memset(op, 0, sizeof(*op));
    if (pos >= limit) return limit;
    uint32_t tok = code[pos++];

    uint32_t numComp = tok & 0x3u;
    uint32_t selMode = (tok >> 2) & 0x3u;
    op->type         = (uint8_t)((tok >> 12) & 0xFFu);
    uint32_t idxDim  = (tok >> 20) & 0x3u;
    uint32_t ext     = (tok >> 31) & 1u;

    if (numComp == 2u) { /* 4-component */
        if (selMode == 0u) {
            op->mask = (uint8_t)((tok >> 4) & 0xFu);
            op->swz[0] = 0u; op->swz[1] = 1u; op->swz[2] = 2u; op->swz[3] = 3u;
        } else if (selMode == 1u) {
            op->mask = 0xFu;
            op->swz[0] = (uint8_t)((tok >> 4)  & 0x3u);
            op->swz[1] = (uint8_t)((tok >> 6)  & 0x3u);
            op->swz[2] = (uint8_t)((tok >> 8)  & 0x3u);
            op->swz[3] = (uint8_t)((tok >> 10) & 0x3u);
        } else {
            uint8_t c = (uint8_t)((tok >> 4) & 0x3u);
            op->mask = (uint8_t)(1u << c);
            op->swz[0] = c; op->swz[1] = c; op->swz[2] = c; op->swz[3] = c;
        }
    } else if (numComp == 1u) {
        op->mask = 0x1u;
    }

    if (op->swz[0] == 0u && op->swz[1] == 1u && op->swz[2] == 2u && op->swz[3] == 3u) {
        op->flags |= HTN11_OPND_IDSWZ;
    }

    while (ext && pos < limit) {
        uint32_t et = code[pos++];
        uint32_t etType = et & 0x3Fu;
        if (etType == 1u) { /* D3D10_SB_EXTENDED_OPERAND_MODIFIER */
            uint32_t mod = (et >> 6) & 0xFFu;
            if (mod == 1u || mod == 3u) op->flags |= HTN11_OPND_NEG;
            if (mod == 2u || mod == 3u) op->flags |= HTN11_OPND_ABS;
        }
        ext = (et >> 31) & 1u;
    }

    if (op->type == SM4_OPERAND_IMMEDIATE32) {
        uint32_t imm[4] = { 0u, 0u, 0u, 0u };
        uint32_t n = (numComp == 2u) ? 4u : 1u;
        for (uint32_t i = 0; i < n && pos < limit; i++) {
            imm[i] = code[pos++];
        }
        if (n == 1u) {
            imm[1] = imm[0]; imm[2] = imm[0]; imm[3] = imm[0];
        }
        op->idx0 = AddImmVec4(ctx, imm);
        return pos;
    }
    if (op->type == SM4_OPERAND_IMMEDIATE64) {
        uint32_t n = (numComp == 2u) ? 8u : 2u;
        pos = (pos + n <= limit) ? (pos + n) : limit;
        return pos;
    }

    uint32_t idxVals[3] = { 0u, 0u, 0u };
    for (uint32_t d = 0; d < idxDim && d < 3u; d++) {
        uint32_t rep = (tok >> (22u + d * 3u)) & 0x7u;
        if (rep == 0u) { /* IMM32 */
            idxVals[d] = (pos < limit) ? code[pos++] : 0u;
        } else if (rep == 1u) { /* IMM64 */
            idxVals[d] = (pos < limit) ? code[pos] : 0u;
            pos = (pos + 2u <= limit) ? (pos + 2u) : limit;
        } else if (rep == 2u || rep == 3u || rep == 4u) { /* RELATIVE, IMM32_PLUS_RELATIVE, or IMM64_PLUS_RELATIVE */
            uint32_t baseIdx = 0u;
            if (rep == 3u && pos < limit) {
                baseIdx = code[pos++];
            } else if (rep == 4u) {
                baseIdx = (pos < limit) ? code[pos] : 0u;
                pos = (pos + 2u <= limit) ? (pos + 2u) : limit;
            }
            HTN11_OPND rel;
            pos = DecodeOperandRaw(ctx, code, pos, limit, &rel);
            idxVals[d]  = baseIdx;
            op->relType = rel.type;
            op->relReg  = rel.idx0;
            op->relComp = rel.swz[0];
            if (d == 0u) op->flags |= HTN11_OPND_REL0;
            else if (d == 1u) op->flags |= HTN11_OPND_REL1;
        }
    }
    op->idx0 = (uint16_t)(idxVals[0] & 0xFFFFu);
    op->idx1 = (uint16_t)(idxVals[1] & 0xFFFFu);
    return pos;
}

static int IsIdentNoMod(const HTN11_OPND *op)
{
    return ((op->flags & (HTN11_OPND_IDSWZ | HTN11_OPND_NEG | HTN11_OPND_ABS |
                          HTN11_OPND_REL0 | HTN11_OPND_REL1)) == HTN11_OPND_IDSWZ);
}

static int IsScalarSwzNoMod(const HTN11_OPND *op, uint8_t *outComp)
{
    if (op->flags & (HTN11_OPND_NEG | HTN11_OPND_ABS | HTN11_OPND_REL0 | HTN11_OPND_REL1))
        return 0;
    if (op->swz[0] == op->swz[1] && op->swz[0] == op->swz[2] && op->swz[0] == op->swz[3] &&
        op->swz[0] < 4u) {
        if (outComp) *outComp = op->swz[0];
        return 1;
    }
    return 0;
}

static int IsIdentOrScalarNoMod(const HTN11_OPND *op, int *isScalar, uint8_t *outComp)
{
    if (IsIdentNoMod(op)) {
        if (isScalar) *isScalar = 0;
        if (outComp) *outComp = 0u;
        return 1;
    }
    if (IsScalarSwzNoMod(op, outComp)) {
        if (isScalar) *isScalar = 1;
        return 1;
    }
    return 0;
}

static int IsXyzNoMod(const HTN11_OPND *op)
{
    return (!(op->flags & (HTN11_OPND_NEG | HTN11_OPND_ABS | HTN11_OPND_REL0 | HTN11_OPND_REL1)) &&
            op->swz[0] == 0u && op->swz[1] == 1u && op->swz[2] == 2u);
}

static int IsXyzOrScalarNoMod(const HTN11_OPND *op, int *isScalar, uint8_t *outComp)
{
    if (op->flags & (HTN11_OPND_NEG | HTN11_OPND_ABS | HTN11_OPND_REL0 | HTN11_OPND_REL1))
        return 0;
    if (op->swz[0] == 0u && op->swz[1] == 1u && op->swz[2] == 2u) {
        if (isScalar) *isScalar = 0;
        if (outComp) *outComp = 0u;
        return 1;
    }
    if (op->swz[0] == op->swz[1] && op->swz[0] == op->swz[2] && op->swz[0] < 4u) {
        if (isScalar) *isScalar = 1;
        if (outComp) *outComp = op->swz[0];
        return 1;
    }
    return 0;
}

static int IsImmOneW(const HTN11_OPND *op, const HTN11_VEC4 *imms)
{
    return (op->type == SM4_OPERAND_IMMEDIATE32 && imms &&
            !(op->flags & (HTN11_OPND_NEG | HTN11_OPND_ABS)) &&
            imms[op->idx0].u[op->swz[3] & 3u] == 0x3F800000u);
}

static int MatchTexMulOperands(
    HTN11_SHADER *sh,
    const HTN11_INSN *mulIns,
    const HTN11_VEC4 *imms,
    uint16_t tmpReg,
    uint8_t sampleMask,
    const uint8_t resSwz[4],
    uint8_t uvReg, uint8_t texSlot, uint8_t sampSlot, int uvZw,
    uint8_t baseFlags, int xyzOnly)
{
    if (!mulIns || mulIns->op != SM4_OP_MUL) return 0;
    const HTN11_OPND *a = &mulIns->src[0];
    const HTN11_OPND *b = &mulIns->src[1];
    for (int perm = 0; perm < 2; perm++) {
        const HTN11_OPND *tOp = (perm == 0) ? a : b;
        const HTN11_OPND *cOp = (perm == 0) ? b : a;
        int tSc = 0, cSc = 0;
        uint8_t tComp = 0u, cComp = 0u;
        int tOk = xyzOnly ? IsXyzOrScalarNoMod(tOp, &tSc, &tComp)
                          : IsIdentOrScalarNoMod(tOp, &tSc, &tComp);
        if (!tOk || tOp->type != SM4_OPERAND_TEMP || tOp->idx0 != tmpReg) continue;
        if (tSc) {
            if ((baseFlags & 1u) || !(sampleMask & (1u << tComp))) continue;
            tComp = resSwz[tComp];
        } else {
            uint8_t reqMask = (xyzOnly || (baseFlags & 1u)) ? 0x7u : 0xFu;
            if ((sampleMask & reqMask) != reqMask) continue;
            int swzOk = 1;
            for (uint32_t lane = 0u; lane < (reqMask == 0x7u ? 3u : 4u); lane++) {
                if (resSwz[lane] != lane) { swzOk = 0; break; }
            }
            if (!swzOk) continue;
        }
        uint8_t flags = baseFlags;
        if (tSc) flags |= 2u;

        /* Allow identity, scalar broadcast, or arbitrary 4-lane swizzle (bit4=cFullSwz) on multiplier */
        if (cOp->flags & (HTN11_OPND_NEG | HTN11_OPND_ABS | HTN11_OPND_REL0 | HTN11_OPND_REL1))
            continue;
        int cOk = xyzOnly ? IsXyzOrScalarNoMod(cOp, &cSc, &cComp)
                          : IsIdentOrScalarNoMod(cOp, &cSc, &cComp);
        int cFullSwz = 0;
        if (!cOk) {
            uint32_t nLanes = xyzOnly ? 3u : 4u;
            int lanesOk = 1;
            for (uint32_t lane = 0u; lane < nLanes; lane++) {
                if (cOp->swz[lane] >= 4u) { lanesOk = 0; break; }
            }
            if (!lanesOk) continue;
            uint8_t s3 = xyzOnly ? 3u : (cOp->swz[3] & 3u);
            cComp = (uint8_t)((cOp->swz[0] & 3u) | ((cOp->swz[1] & 3u) << 2) |
                              ((cOp->swz[2] & 3u) << 4) | (s3 << 6));
            cFullSwz = 1;
        }
        if (cOp->type == SM4_OPERAND_INPUT && cOp->idx0 < HTN11_MAX_REGS) {
            if (cSc) flags |= 8u;
            if (cFullSwz) flags |= 0x10u;
            sh->FastPath     = 3u;
            sh->FastUvReg    = uvReg;
            sh->FastTexSlot  = texSlot;
            sh->FastSampSlot = sampSlot;
            sh->FastColorReg = (uint8_t)cOp->idx0;
            sh->FastTexSwz   = tComp;
            sh->FastColorSwz = cComp;
            sh->FastFlags    = (uint8_t)(flags | (uvZw ? 4u : 0u));
            return 1;
        }
        if (cOp->type == SM4_OPERAND_CONSTANT_BUFFER && cOp->idx0 < 14u && cOp->idx1 < 256u) {
            if (cSc) flags |= 8u;
            if (cFullSwz) flags |= 0x10u;
            sh->FastPath     = 5u;
            sh->FastUvReg    = uvReg;
            sh->FastTexSlot  = texSlot;
            sh->FastSampSlot = sampSlot;
            sh->FastColorReg = (uint8_t)cOp->idx0;
            sh->FastCbVec    = (uint16_t)cOp->idx1;
            sh->FastTexSwz   = tComp;
            sh->FastColorSwz = cComp;
            sh->FastFlags    = (uint8_t)(flags | (uvZw ? 4u : 0u));
            return 1;
        }
        if (cOp->type == SM4_OPERAND_IMMEDIATE32 && imms) {
            if (cSc) flags |= 8u;
            if (cFullSwz) flags |= 0x10u;
            sh->FastPath     = 16u;
            sh->FastUvReg    = uvReg;
            sh->FastTexSlot  = texSlot;
            sh->FastSampSlot = sampSlot;
            sh->FastCbVec    = (uint16_t)cOp->idx0;
            sh->FastTexSwz   = tComp;
            sh->FastColorSwz = cComp;
            sh->FastFlags    = (uint8_t)(flags | (uvZw ? 4u : 0u));
            return 1;
        }
    }
    return 0;
}

static int IsSampleOp(uint16_t op)
{
    return (op == SM4_OP_SAMPLE || op == SM4_OP_SAMPLE_L ||
            op == SM4_OP_SAMPLE_B || op == SM4_OP_SAMPLE_D);
}

static int CheckSampleResourceSwz(const HTN11_OPND *resOp, uint8_t dstMask, uint8_t outResSwz[4])
{
    if (resOp->type != SM4_OPERAND_RESOURCE || resOp->idx0 >= 16u ||
        (resOp->flags & (HTN11_OPND_NEG | HTN11_OPND_ABS | HTN11_OPND_REL0 | HTN11_OPND_REL1)))
        return 0;
    for (uint32_t c = 0u; c < 4u; c++) {
        if (resOp->swz[c] >= 4u) return 0;
        if (outResSwz) outResSwz[c] = resOp->swz[c];
        else if ((dstMask & (1u << c)) && resOp->swz[c] != c) return 0;
    }
    return 1;
}

static int CheckSampleInsnEx(
    const HTN11_INSN *ins,
    uint8_t *outUvReg,
    uint8_t *outTexSlot,
    uint8_t *outSampSlot,
    int *outUvZw,
    uint8_t outResSwz[4])
{
    if (!IsSampleOp(ins->op) || ins->texOffU != 0 || ins->texOffV != 0) return 0;
    if (ins->src[0].type != SM4_OPERAND_INPUT ||
        (ins->src[0].flags & (HTN11_OPND_NEG | HTN11_OPND_ABS | HTN11_OPND_REL0)) ||
        ins->src[0].idx0 >= HTN11_MAX_REGS) return 0;
    int uvXy = (ins->src[0].swz[0] == 0u && ins->src[0].swz[1] == 1u);
    int uvZw = (ins->src[0].swz[0] == 2u && ins->src[0].swz[1] == 3u);
    if (!uvXy && !uvZw) return 0;
    if (!CheckSampleResourceSwz(&ins->src[1], ins->dst.mask, outResSwz)) return 0;
    if (ins->src[2].type != SM4_OPERAND_SAMPLER || ins->src[2].idx0 >= 16u) return 0;
    *outUvReg    = (uint8_t)ins->src[0].idx0;
    *outTexSlot  = (uint8_t)ins->src[1].idx0;
    *outSampSlot = (uint8_t)ins->src[2].idx0;
    *outUvZw     = uvZw;
    return 1;
}

static int CheckSampleInsn(
    const HTN11_INSN *ins,
    uint8_t *outUvReg,
    uint8_t *outTexSlot,
    uint8_t *outSampSlot,
    int *outUvZw)
{
    return CheckSampleInsnEx(ins, outUvReg, outTexSlot, outSampSlot, outUvZw, NULL);
}

/* Match either direct `sample r, vIn.(xy|zw), tS, sM` (consumed=1, divComp=0) OR
 * projective-UV `div rT.(xy|zw), vIn.(xy|zw), vIn.cc; sample r, rT.(xy|zw), tS, sM`
 * (consumed=2, divComp=c+1) emitted by DWM/D2D1 shaders (e.g. 0x450e450e / 0x003e3838). */
static int CheckMaybeDivSampleEx(
    const HTN11_INSN *insns,
    uint32_t idx,
    uint32_t nInsns,
    uint32_t *outConsumed,
    uint8_t *outUvReg,
    uint8_t *outTexSlot,
    uint8_t *outSampSlot,
    int *outUvZw,
    uint8_t *outDivComp,
    uint8_t outResSwz[4])
{
    if (idx >= nInsns) return 0;
    if (CheckSampleInsnEx(&insns[idx], outUvReg, outTexSlot, outSampSlot, outUvZw, outResSwz)) {
        *outConsumed = 1u;
        *outDivComp  = 0u;
        return 1;
    }
    if (idx + 1u >= nInsns) return 0;
    const HTN11_INSN *d = &insns[idx];
    const HTN11_INSN *s = &insns[idx + 1u];
    if (d->op != SM4_OP_DIV || d->sat || d->dst.type != SM4_OPERAND_TEMP) return 0;
    uint32_t c0, c1;
    if (d->dst.mask == 0x3u)      { c0 = 0u; c1 = 1u; }
    else if (d->dst.mask == 0xCu) { c0 = 2u; c1 = 3u; }
    else return 0;

    if (d->src[0].type != SM4_OPERAND_INPUT || d->src[1].type != SM4_OPERAND_INPUT ||
        d->src[0].idx0 >= HTN11_MAX_REGS || d->src[1].idx0 != d->src[0].idx0 ||
        (d->src[0].flags & (HTN11_OPND_NEG | HTN11_OPND_ABS | HTN11_OPND_REL0)) ||
        (d->src[1].flags & (HTN11_OPND_NEG | HTN11_OPND_ABS | HTN11_OPND_REL0))) return 0;
    int uvXy = (d->src[0].swz[c0] == 0u && d->src[0].swz[c1] == 1u);
    int uvZw = (d->src[0].swz[c0] == 2u && d->src[0].swz[c1] == 3u);
    if (!uvXy && !uvZw) return 0;
    uint8_t dc = d->src[1].swz[c0];
    if (dc >= 4u || d->src[1].swz[c1] != dc) return 0;

    if (!IsSampleOp(s->op) || s->texOffU != 0 || s->texOffV != 0) return 0;
    if (s->src[0].type != SM4_OPERAND_TEMP || s->src[0].idx0 != d->dst.idx0 ||
        (s->src[0].flags & (HTN11_OPND_NEG | HTN11_OPND_ABS | HTN11_OPND_REL0)) ||
        s->src[0].swz[0] != c0 || s->src[0].swz[1] != c1) return 0;
    if (!CheckSampleResourceSwz(&s->src[1], s->dst.mask, outResSwz)) return 0;
    if (s->src[2].type != SM4_OPERAND_SAMPLER || s->src[2].idx0 >= 16u) return 0;

    *outConsumed = 2u;
    *outUvReg    = (uint8_t)d->src[0].idx0;
    *outTexSlot  = (uint8_t)s->src[1].idx0;
    *outSampSlot = (uint8_t)s->src[2].idx0;
    *outUvZw     = uvZw;
    *outDivComp  = (uint8_t)(dc + 1u);
    return 1;
}

static int CheckMaybeDivSample(
    const HTN11_INSN *insns,
    uint32_t idx,
    uint32_t nInsns,
    uint32_t *outConsumed,
    uint8_t *outUvReg,
    uint8_t *outTexSlot,
    uint8_t *outSampSlot,
    int *outUvZw,
    uint8_t *outDivComp)
{
    return CheckMaybeDivSampleEx(insns, idx, nInsns, outConsumed,
                                 outUvReg, outTexSlot, outSampSlot, outUvZw, outDivComp, NULL);
}

static int EncodeConstOrInputOp(
    const HTN11_OPND *op,
    const HTN11_VEC4 *imms,
    uint8_t *outType,   /* 1=imm32, 2=cb, 3=input */
    uint8_t *outSlot,
    uint16_t *outVec,
    int *outScalar,
    uint8_t *outComp)
{
    if (!IsIdentOrScalarNoMod(op, outScalar, outComp)) return 0;
    if (op->type == SM4_OPERAND_IMMEDIATE32 && imms) {
        *outType = 1u;
        *outSlot = 0u;
        *outVec  = op->idx0;
        return 1;
    }
    if (op->type == SM4_OPERAND_CONSTANT_BUFFER && op->idx0 < 14u && op->idx1 < 256u) {
        *outType = 2u;
        *outSlot = (uint8_t)op->idx0;
        *outVec  = op->idx1;
        return 1;
    }
    if (op->type == SM4_OPERAND_INPUT && op->idx0 < HTN11_MAX_REGS) {
        *outType = 3u;
        *outSlot = (uint8_t)op->idx0;
        *outVec  = 0u;
        return 1;
    }
    return 0;
}

static int EncodeAlphaWOp(
    const HTN11_OPND *op,
    const HTN11_VEC4 *imms,
    uint8_t *outType,   /* 1=imm32, 2=cb, 3=input */
    uint8_t *outSlot,
    uint16_t *outVec,
    uint8_t *outComp)
{
    if (op->flags & (HTN11_OPND_NEG | HTN11_OPND_ABS | HTN11_OPND_REL0 | HTN11_OPND_REL1))
        return 0;
    uint8_t comp = op->swz[3];
    if (comp >= 4u) return 0;
    if (op->type == SM4_OPERAND_IMMEDIATE32 && imms) {
        *outType = 1u;
        *outSlot = 0u;
        *outVec  = op->idx0;
        *outComp = comp;
        return 1;
    }
    if (op->type == SM4_OPERAND_CONSTANT_BUFFER && op->idx0 < 14u && op->idx1 < 256u) {
        *outType = 2u;
        *outSlot = (uint8_t)op->idx0;
        *outVec  = op->idx1;
        *outComp = comp;
        return 1;
    }
    if (op->type == SM4_OPERAND_INPUT && op->idx0 < HTN11_MAX_REGS) {
        *outType = 3u;
        *outSlot = (uint8_t)op->idx0;
        *outVec  = 0u;
        *outComp = comp;
        return 1;
    }
    return 0;
}

/* Match one half (+ or -) of an unrolled DWM symmetric 1D Gaussian blur tap:
 *   MAD rPos.xy, [-]cb0[cbIdx].xy, v1.zw, v0.xy
 *   [if clamped: MAX rPos.xy, rPos.xy, v2.xy; MIN rPos.xy, rPos.xy, v2.zw]
 *   SAMPLE rSample.xyzw, rPos.xy, t0.xyzw, s0 */
static int MatchBlur18Half(
    const HTN11_INSN *insns, uint32_t base, int clamped, int expectNeg,
    uint16_t *ioCbIdx, uint16_t *outSampleReg)
{
    const HTN11_INSN *m = &insns[base];
    uint8_t expectFlags = expectNeg ? HTN11_OPND_NEG : 0u;
    if (m->op != SM4_OP_MAD || m->sat ||
        m->dst.type != SM4_OPERAND_TEMP || m->dst.mask != 0x3u ||
        m->src[0].type != SM4_OPERAND_CONSTANT_BUFFER || m->src[0].idx0 != 0u ||
        (m->src[0].flags & (HTN11_OPND_NEG | HTN11_OPND_ABS | HTN11_OPND_REL0 | HTN11_OPND_REL1)) != expectFlags ||
        m->src[0].swz[0] != 0u || m->src[0].swz[1] != 1u ||
        m->src[1].type != SM4_OPERAND_INPUT || m->src[1].idx0 != 1u ||
        (m->src[1].flags & (HTN11_OPND_NEG | HTN11_OPND_ABS)) != 0u ||
        m->src[1].swz[0] != 2u || m->src[1].swz[1] != 3u ||
        m->src[2].type != SM4_OPERAND_INPUT || m->src[2].idx0 != 0u ||
        (m->src[2].flags & (HTN11_OPND_NEG | HTN11_OPND_ABS)) != 0u ||
        m->src[2].swz[0] != 0u || m->src[2].swz[1] != 1u) {
        return 0;
    }
    if (!expectNeg) {
        *ioCbIdx = m->src[0].idx1;
    } else if (m->src[0].idx1 != *ioCbIdx) {
        return 0;
    }
    uint16_t rPos = m->dst.idx0;
    uint32_t sIdx = base + 1u;
    if (clamped) {
        const HTN11_INSN *mx = &insns[base + 1u];
        const HTN11_INSN *mn = &insns[base + 2u];
        if (mx->op != SM4_OP_MAX || mx->sat ||
            mx->dst.type != SM4_OPERAND_TEMP || mx->dst.idx0 != rPos || mx->dst.mask != 0x3u ||
            mx->src[0].type != SM4_OPERAND_TEMP || mx->src[0].idx0 != rPos ||
            mx->src[0].swz[0] != 0u || mx->src[0].swz[1] != 1u ||
            mx->src[1].type != SM4_OPERAND_INPUT || mx->src[1].idx0 != 2u ||
            mx->src[1].swz[0] != 0u || mx->src[1].swz[1] != 1u ||
            mn->op != SM4_OP_MIN || mn->sat ||
            mn->dst.type != SM4_OPERAND_TEMP || mn->dst.idx0 != rPos || mn->dst.mask != 0x3u ||
            mn->src[0].type != SM4_OPERAND_TEMP || mn->src[0].idx0 != rPos ||
            mn->src[0].swz[0] != 0u || mn->src[0].swz[1] != 1u ||
            mn->src[1].type != SM4_OPERAND_INPUT || mn->src[1].idx0 != 2u ||
            mn->src[1].swz[0] != 2u || mn->src[1].swz[1] != 3u) {
            return 0;
        }
        sIdx = base + 3u;
    }
    const HTN11_INSN *smp = &insns[sIdx];
    if (smp->op != SM4_OP_SAMPLE || smp->sat || smp->texOffU != 0 || smp->texOffV != 0 ||
        smp->dst.type != SM4_OPERAND_TEMP || smp->dst.mask != 0xFu ||
        smp->src[0].type != SM4_OPERAND_TEMP || smp->src[0].idx0 != rPos ||
        smp->src[0].swz[0] != 0u || smp->src[0].swz[1] != 1u ||
        smp->src[1].type != SM4_OPERAND_RESOURCE || smp->src[1].idx0 != 0u ||
        !IsIdentNoMod(&smp->src[1]) ||
        smp->src[2].type != SM4_OPERAND_SAMPLER || smp->src[2].idx0 != 0u) {
        return 0;
    }
    *outSampleReg = smp->dst.idx0;
    return 1;
}

/* Match all 16 unrolled DWM symmetric 1D Gaussian blur shaders (T=1..8, clamped & unclamped). */
static int MatchUnrolledBlur18PS(
    const HTN11_INSN *insns, uint32_t nInsns, uint32_t *outTaps, int *outClamped)
{
    if (nInsns < 7u || nInsns > 81u || insns[nInsns - 1u].op != SM4_OP_RET ||
        insns[0].op != SM4_OP_MAD) {
        return 0;
    }
    int clamped = (insns[1].op == SM4_OP_MAX) ? 1 : 0;
    uint32_t stride = clamped ? 10u : 6u;
    if (((nInsns - 1u) % stride) != 0u) return 0;
    uint32_t nTaps = (nInsns - 1u) / stride;
    if (nTaps < 1u || nTaps > 8u) return 0;

    uint32_t usedMask = 0u;
    uint16_t accReg = 0u;
    for (uint32_t t = 0u; t < nTaps; t++) {
        uint32_t b = t * stride;
        uint16_t cbIdx = 0u, rA = 0u, rB = 0u;
        if (!MatchBlur18Half(insns, b, clamped, 0, &cbIdx, &rA)) return 0;
        if (!MatchBlur18Half(insns, b + (clamped ? 4u : 2u), clamped, 1, &cbIdx, &rB)) return 0;
        if (cbIdx >= nTaps || (usedMask & (1u << cbIdx))) return 0;
        usedMask |= (1u << cbIdx);

        const HTN11_INSN *add = &insns[b + (clamped ? 8u : 4u)];
        const HTN11_INSN *cmb = &insns[b + (clamped ? 9u : 5u)];
        if (add->op != SM4_OP_ADD || add->sat ||
            add->dst.type != SM4_OPERAND_TEMP || add->dst.mask != 0xFu ||
            add->src[0].type != SM4_OPERAND_TEMP || !IsIdentNoMod(&add->src[0]) ||
            add->src[1].type != SM4_OPERAND_TEMP || !IsIdentNoMod(&add->src[1])) {
            return 0;
        }
        if (!((add->src[0].idx0 == rA && add->src[1].idx0 == rB) ||
              (add->src[0].idx0 == rB && add->src[1].idx0 == rA))) {
            return 0;
        }
        uint16_t rSum = add->dst.idx0;
        uint8_t wComp = 0u;
        uint32_t expectOp = (t == 0u) ? SM4_OP_MUL : SM4_OP_MAD;
        if (cmb->op != expectOp || cmb->sat || cmb->dst.mask != 0xFu ||
            cmb->src[0].type != SM4_OPERAND_TEMP || cmb->src[0].idx0 != rSum || !IsIdentNoMod(&cmb->src[0]) ||
            cmb->src[1].type != SM4_OPERAND_CONSTANT_BUFFER || cmb->src[1].idx0 != 0u ||
            cmb->src[1].idx1 != cbIdx || !IsScalarSwzNoMod(&cmb->src[1], &wComp) || wComp != 2u) {
            return 0;
        }
        if (t > 0u) {
            if (cmb->src[2].type != SM4_OPERAND_TEMP || cmb->src[2].idx0 != accReg ||
                !IsIdentNoMod(&cmb->src[2])) {
                return 0;
            }
        }
        if (t + 1u < nTaps) {
            if (cmb->dst.type != SM4_OPERAND_TEMP) return 0;
            accReg = cmb->dst.idx0;
        } else {
            if (cmb->dst.type != SM4_OPERAND_OUTPUT || cmb->dst.idx0 != 0u) return 0;
        }
    }
    if (usedMask != ((1u << nTaps) - 1u)) return 0;
    *outTaps = nTaps;
    *outClamped = clamped;
    return 1;
}

/* Match one half (+offset or -offset) of DWM's mirror-wrap 1D Gaussian blur shader
 * (dwmcore @0x3d534c..@0x3e1e94). First half of tap 0 includes the 2 bounds setup ops
 * (ADD size = v2.zw - v2.xy; ADD period = size + size); all subsequent halves omit them. */
static int MatchMirrorBlur18Half(
    const HTN11_INSN *insns, uint32_t b, int hasBoundsSetup, int isNeg,
    uint16_t *ioCbIdx, uint16_t *outReg)
{
    const HTN11_INSN *mad = &insns[b];
    if (mad->op != SM4_OP_MAD || mad->sat ||
        mad->dst.type != SM4_OPERAND_TEMP || mad->dst.mask != 0x3u ||
        mad->src[0].type != SM4_OPERAND_CONSTANT_BUFFER || mad->src[0].idx0 != 0u ||
        (mad->src[0].flags & (HTN11_OPND_ABS | HTN11_OPND_REL0 | HTN11_OPND_REL1)) ||
        mad->src[0].swz[0] != 0u || mad->src[0].swz[1] != 1u ||
        mad->src[1].type != SM4_OPERAND_INPUT || mad->src[1].idx0 != 1u ||
        (mad->src[1].flags & (HTN11_OPND_NEG | HTN11_OPND_ABS | HTN11_OPND_REL0)) ||
        mad->src[1].swz[0] != 2u || mad->src[1].swz[1] != 3u ||
        mad->src[2].type != SM4_OPERAND_INPUT || mad->src[2].idx0 != 0u ||
        (mad->src[2].flags & (HTN11_OPND_NEG | HTN11_OPND_ABS | HTN11_OPND_REL0)) ||
        mad->src[2].swz[0] != 0u || mad->src[2].swz[1] != 1u) {
        return 0;
    }
    int neg = (mad->src[0].flags & HTN11_OPND_NEG) ? 1 : 0;
    if (neg != isNeg) return 0;
    if (!isNeg) *ioCbIdx = mad->src[0].idx1;
    else if (mad->src[0].idx1 != *ioCbIdx) return 0;

    if (insns[b + 1u].op != SM4_OP_ADD) return 0;
    uint32_t f = b + (hasBoundsSetup ? 4u : 2u);
    if (hasBoundsSetup && (insns[b + 2u].op != SM4_OP_ADD || insns[b + 3u].op != SM4_OP_ADD)) {
        return 0;
    }
    /* Exact 7-insn triangle-wave mirror fold: DIV, GE, FRC, MOVC, MUL, ADD, ADD + SAMPLE */
    if (insns[f + 0u].op != SM4_OP_DIV  || insns[f + 1u].op != SM4_OP_GE   ||
        insns[f + 2u].op != SM4_OP_FRC  || insns[f + 3u].op != SM4_OP_MOVC ||
        insns[f + 4u].op != SM4_OP_MUL  || insns[f + 5u].op != SM4_OP_ADD  ||
        insns[f + 6u].op != SM4_OP_ADD) {
        return 0;
    }
    const HTN11_INSN *smp = &insns[f + 7u];
    if (smp->op != SM4_OP_SAMPLE || smp->sat || smp->texOffU != 0 || smp->texOffV != 0 ||
        smp->dst.type != SM4_OPERAND_TEMP || smp->dst.mask != 0xFu ||
        smp->src[1].type != SM4_OPERAND_RESOURCE || smp->src[1].idx0 != 0u || !IsIdentNoMod(&smp->src[1]) ||
        smp->src[2].type != SM4_OPERAND_SAMPLER || smp->src[2].idx0 != 0u) {
        return 0;
    }
    *outReg = smp->dst.idx0;
    return 1;
}

/* Match all 8 unrolled DWM mirror-wrap 1D Gaussian blur shaders (T=1..8, nInsns = 22*T + 3). */
static int MatchUnrolledMirrorBlur18PS(const HTN11_INSN *insns, uint32_t nInsns, uint32_t *outTaps)
{
    if (nInsns < 25u || nInsns > 179u || ((nInsns - 3u) % 22u) != 0u ||
        insns[nInsns - 1u].op != SM4_OP_RET || insns[0].op != SM4_OP_MAD) {
        return 0;
    }
    uint32_t nTaps = (nInsns - 3u) / 22u;
    if (nTaps < 1u || nTaps > 8u) return 0;

    uint32_t usedMask = 0u;
    uint16_t accReg = 0u;
    uint32_t pos = 0u;
    for (uint32_t t = 0u; t < nTaps; t++) {
        uint16_t cbIdx = 0u, rA = 0u, rB = 0u;
        int setup = (t == 0u) ? 1 : 0;
        if (!MatchMirrorBlur18Half(insns, pos, setup, 0, &cbIdx, &rA)) return 0;
        pos += setup ? 12u : 10u;
        if (!MatchMirrorBlur18Half(insns, pos, 0, 1, &cbIdx, &rB)) return 0;
        pos += 10u;
        if (cbIdx >= nTaps || (usedMask & (1u << cbIdx))) return 0;
        usedMask |= (1u << cbIdx);

        const HTN11_INSN *add = &insns[pos];
        const HTN11_INSN *cmb = &insns[pos + 1u];
        pos += 2u;
        if (add->op != SM4_OP_ADD || add->sat ||
            add->dst.type != SM4_OPERAND_TEMP || add->dst.mask != 0xFu ||
            add->src[0].type != SM4_OPERAND_TEMP || !IsIdentNoMod(&add->src[0]) ||
            add->src[1].type != SM4_OPERAND_TEMP || !IsIdentNoMod(&add->src[1])) {
            return 0;
        }
        if (!((add->src[0].idx0 == rA && add->src[1].idx0 == rB) ||
              (add->src[0].idx0 == rB && add->src[1].idx0 == rA))) {
            return 0;
        }
        uint16_t rSum = add->dst.idx0;
        uint8_t wComp = 0u;
        uint32_t expectOp = (t == 0u) ? SM4_OP_MUL : SM4_OP_MAD;
        if (cmb->op != expectOp || cmb->sat || cmb->dst.mask != 0xFu ||
            cmb->src[0].type != SM4_OPERAND_TEMP || cmb->src[0].idx0 != rSum || !IsIdentNoMod(&cmb->src[0]) ||
            cmb->src[1].type != SM4_OPERAND_CONSTANT_BUFFER || cmb->src[1].idx0 != 0u ||
            cmb->src[1].idx1 != cbIdx || !IsScalarSwzNoMod(&cmb->src[1], &wComp) || wComp != 2u) {
            return 0;
        }
        if (t > 0u) {
            if (cmb->src[2].type != SM4_OPERAND_TEMP || cmb->src[2].idx0 != accReg ||
                !IsIdentNoMod(&cmb->src[2])) {
                return 0;
            }
        }
        if (t + 1u < nTaps) {
            if (cmb->dst.type != SM4_OPERAND_TEMP) return 0;
            accReg = cmb->dst.idx0;
        } else {
            if (cmb->dst.type != SM4_OPERAND_OUTPUT || cmb->dst.idx0 != 0u) return 0;
        }
    }
    if (pos + 1u != nInsns || usedMask != ((1u << nTaps) - 1u)) return 0;
    *outTaps = nTaps;
    return 1;
}

/* Match DWM's 2 standalone 6x6 16-phase separable Lanczos/Bicubic resampler shaders:
 *   - Variant 0 (dwmcore @0x3cdf70, 38 insns): dynamic weight table in cb0[2..97].xy
 *   - Variant 1 (dwmcore @0x3ce5e0, 134 insns): 96 baked filter weights in x0[0..95].x
 * Both previously failed ARM64 JIT and ran 36-tap scalar VM (multi-second DWM stalls). */
static int MatchResample6x6PS(
    HTN11_SHADER *sh, const HTN11_INSN *insns, uint32_t nInsns, const HTN11_VEC4 *imms)
{
    if (!imms) return 0;
    /* Variant 0: 38-insn dynamic CB 6x6 resampler (@0x3cdf70) */
    if (nInsns == 38u &&
        insns[0].op == SM4_OP_ITOF && insns[0].src[0].type == SM4_OPERAND_CONSTANT_BUFFER &&
        insns[0].src[0].idx0 == 0u && insns[0].src[0].idx1 == 1u &&
        insns[1].op == SM4_OP_MUL && insns[1].src[1].type == SM4_OPERAND_INPUT &&
        insns[1].src[1].idx0 == 1u && insns[1].src[1].swz[0] == 2u && insns[1].src[1].swz[1] == 3u &&
        insns[2].op == SM4_OP_ROUND_NI && insns[3].op == SM4_OP_MUL &&
        insns[4].op == SM4_OP_DIV && insns[5].op == SM4_OP_ROUND_Z &&
        insns[6].op == SM4_OP_ADD && insns[7].op == SM4_OP_MUL &&
        insns[7].src[1].type == SM4_OPERAND_IMMEDIATE32 &&
        imms[insns[7].src[1].idx0].f[0] == 16.0f &&
        insns[8].op == SM4_OP_ROUND_NI && insns[9].op == SM4_OP_ITOF &&
        insns[10].op == SM4_OP_ADD && insns[11].op == SM4_OP_ADD &&
        insns[12].op == SM4_OP_FTOI &&
        insns[16].op == SM4_OP_LOOP && insns[17].op == SM4_OP_IGE &&
        insns[17].src[1].type == SM4_OPERAND_IMMEDIATE32 &&
        imms[insns[17].src[1].idx0].u[0] == 6u &&
        insns[23].op == SM4_OP_LOOP && insns[24].op == SM4_OP_IGE &&
        insns[24].src[1].type == SM4_OPERAND_IMMEDIATE32 &&
        imms[insns[24].src[1].idx0].u[0] == 6u &&
        insns[27].op == SM4_OP_LD && insns[27].src[1].type == SM4_OPERAND_RESOURCE &&
        insns[27].src[1].idx0 == 0u &&
        insns[29].op == SM4_OP_MUL && insns[29].src[1].type == SM4_OPERAND_CONSTANT_BUFFER &&
        insns[29].src[1].idx0 == 0u && insns[29].src[1].idx1 == 2u &&
        insns[30].op == SM4_OP_MAD && insns[30].src[1].type == SM4_OPERAND_CONSTANT_BUFFER &&
        insns[30].src[1].idx0 == 0u && insns[30].src[1].idx1 == 2u &&
        insns[36].op == SM4_OP_MOV && insns[36].dst.type == SM4_OPERAND_OUTPUT &&
        insns[36].dst.idx0 == 0u && insns[37].op == SM4_OP_RET) {
        sh->FastPath     = 19u;
        sh->FastUvReg    = 1u;
        sh->FastTexSlot  = 0u;
        sh->FastSampSlot = 0u;
        sh->FastFlags    = 4u; /* uvZw (v1.zw), Variant 0 (CB0[2..97]) */
        return 1;
    }

    /* Variant 1: 134-insn baked x0[96] 6x6 resampler (@0x3ce5e0) */
    if (nInsns == 134u &&
        insns[96].op == SM4_OP_MUL && insns[96].src[0].type == SM4_OPERAND_INPUT &&
        insns[96].src[0].idx0 == 1u && insns[96].src[0].swz[0] == 2u && insns[96].src[0].swz[1] == 3u &&
        insns[97].op == SM4_OP_ROUND_NI && insns[98].op == SM4_OP_MUL &&
        insns[99].op == SM4_OP_DIV && insns[100].op == SM4_OP_ROUND_Z &&
        insns[101].op == SM4_OP_ADD && insns[102].op == SM4_OP_MUL &&
        insns[102].src[1].type == SM4_OPERAND_IMMEDIATE32 &&
        imms[insns[102].src[1].idx0].f[0] == 16.0f &&
        insns[103].op == SM4_OP_ROUND_NI && insns[104].op == SM4_OP_ADD &&
        insns[105].op == SM4_OP_ADD && insns[106].op == SM4_OP_FTOI &&
        insns[110].op == SM4_OP_LOOP && insns[111].op == SM4_OP_IGE &&
        insns[111].src[1].type == SM4_OPERAND_IMMEDIATE32 &&
        imms[insns[111].src[1].idx0].u[0] == 6u &&
        insns[118].op == SM4_OP_LOOP && insns[119].op == SM4_OP_IGE &&
        insns[119].src[1].type == SM4_OPERAND_IMMEDIATE32 &&
        imms[insns[119].src[1].idx0].u[0] == 6u &&
        insns[122].op == SM4_OP_LD && insns[122].src[1].type == SM4_OPERAND_RESOURCE &&
        insns[122].src[1].idx0 == 0u &&
        insns[125].op == SM4_OP_MUL && insns[126].op == SM4_OP_MAD &&
        insns[132].op == SM4_OP_MOV && insns[132].dst.type == SM4_OPERAND_OUTPUT &&
        insns[132].dst.idx0 == 0u && insns[133].op == SM4_OP_RET) {
        for (uint32_t k = 0u; k < 96u; k++) {
            if (insns[k].op != SM4_OP_MOV ||
                insns[k].dst.type != SM4_OPERAND_INDEXABLE_TEMP ||
                insns[k].dst.idx0 != 0u || insns[k].dst.idx1 != k ||
                insns[k].src[0].type != SM4_OPERAND_IMMEDIATE32 ||
                insns[k].src[0].idx0 >= sh->NumImms) {
                return 0;
            }
        }
        float *w = (float *)malloc(96u * sizeof(float));
        if (!w) return 0;
        for (uint32_t k = 0u; k < 96u; k++) {
            w[k] = imms[insns[k].src[0].idx0].f[0];
        }
        sh->ResampWeights = w;
        sh->FastPath      = 19u;
        sh->FastUvReg     = 1u;
        sh->FastTexSlot   = 0u;
        sh->FastSampSlot  = 0u;
        sh->FastFlags     = 5u; /* uvZw (v1.zw) | bit0 = baked x0[96] weights */
        return 1;
    }
    return 0;
}

static void ClassifyFastPathPS(HTN11_SHADER *sh, const HTN11_INSN *insns, uint32_t nInsns, const HTN11_VEC4 *imms)
{
    if (!sh || sh->Stage != 0u || !insns || nInsns < 2u) return;

    uint8_t uvReg = 0u, texSlot = 0u, sampSlot = 0u;
    int uvZw = 0;

    /* FastPath 1 / 4 / 9: SOLID_IN / SOLID_CB / SOLID_IMM ->
     *   mov[_sat] o0.xyzw, src; ret
     *   mov rT.xyzw, src; mov[_sat] o0.xyzw, rT.xyzw; ret */
    if ((nInsns == 2u || nInsns == 3u) && insns[nInsns - 1u].op == SM4_OP_RET &&
        insns[0].op == SM4_OP_MOV && insns[0].dst.mask == 0xFu) {
        int dstOk = (nInsns == 2u)
            ? (insns[0].dst.type == SM4_OPERAND_OUTPUT && insns[0].dst.idx0 == 0u)
            : (insns[0].dst.type == SM4_OPERAND_TEMP &&
               insns[1].op == SM4_OP_MOV && insns[1].dst.type == SM4_OPERAND_OUTPUT &&
               insns[1].dst.idx0 == 0u && insns[1].dst.mask == 0xFu &&
               insns[1].src[0].type == SM4_OPERAND_TEMP && insns[1].src[0].idx0 == insns[0].dst.idx0 &&
               IsIdentNoMod(&insns[1].src[0]));
        if (dstOk) {
            int isSc = 0;
            uint8_t comp = 0u;
            if (insns[0].src[0].type == SM4_OPERAND_INPUT &&
                IsIdentOrScalarNoMod(&insns[0].src[0], &isSc, &comp) &&
                insns[0].src[0].idx0 < HTN11_MAX_REGS) {
                sh->FastPath     = 1u;
                sh->FastColorReg = (uint8_t)insns[0].src[0].idx0;
                sh->FastFlags    = isSc ? 8u : 0u;
                sh->FastColorSwz = comp;
                return;
            }
            if (insns[0].src[0].type == SM4_OPERAND_CONSTANT_BUFFER &&
                IsIdentOrScalarNoMod(&insns[0].src[0], &isSc, &comp) &&
                insns[0].src[0].idx0 < 14u && insns[0].src[0].idx1 < 256u) {
                sh->FastPath     = 4u;
                sh->FastTexSlot  = (uint8_t)insns[0].src[0].idx0;
                sh->FastUvReg    = (uint8_t)insns[0].src[0].idx1;
                sh->FastFlags    = isSc ? 8u : 0u;
                sh->FastColorSwz = comp;
                return;
            }
            if (insns[0].src[0].type == SM4_OPERAND_IMMEDIATE32 && imms &&
                IsIdentOrScalarNoMod(&insns[0].src[0], &isSc, &comp)) {
                sh->FastPath     = 9u;
                sh->FastCbVec    = (uint16_t)insns[0].src[0].idx0;
                sh->FastFlags    = isSc ? 8u : 0u;
                sh->FastColorSwz = comp;
                return;
            }
        }
    }

    /* FastPath 13: SOLID_MUL ->
     *   mul[_sat] o0.xyzw, opA, opB; ret
     *   mul rT.xyzw, opA, opB; mov[_sat] o0.xyzw, rT.xyzw; ret */
    if ((nInsns == 2u || nInsns == 3u) && insns[nInsns - 1u].op == SM4_OP_RET &&
        insns[0].op == SM4_OP_MUL && insns[0].dst.mask == 0xFu) {
        int dstOk = (nInsns == 2u)
            ? (insns[0].dst.type == SM4_OPERAND_OUTPUT && insns[0].dst.idx0 == 0u)
            : (insns[0].dst.type == SM4_OPERAND_TEMP &&
               insns[1].op == SM4_OP_MOV && insns[1].dst.type == SM4_OPERAND_OUTPUT &&
               insns[1].dst.idx0 == 0u && insns[1].dst.mask == 0xFu &&
               insns[1].src[0].type == SM4_OPERAND_TEMP && insns[1].src[0].idx0 == insns[0].dst.idx0 &&
               IsIdentNoMod(&insns[1].src[0]));
        if (dstOk) {
            uint8_t tA = 0u, sA = 0u, cA = 0u, tB = 0u, sB = 0u, cB = 0u;
            uint16_t vA = 0u, vB = 0u;
            int scA = 0, scB = 0;
            if (EncodeConstOrInputOp(&insns[0].src[0], imms, &tA, &sA, &vA, &scA, &cA) &&
                EncodeConstOrInputOp(&insns[0].src[1], imms, &tB, &sB, &vB, &scB, &cB)) {
                /* Put INPUT first if present so FastColorReg holds input reg and Aux holds const */
                if (tA != 3u && tB == 3u) {
                    uint8_t tt = tA; tA = tB; tB = tt;
                    uint8_t ts = sA; sA = sB; sB = ts;
                    uint16_t tv = vA; vA = vB; vB = tv;
                    int tsc = scA; scA = scB; scB = tsc;
                    uint8_t tc = cA; cA = cB; cB = tc;
                }
                if (tB == 1u || tB == 2u || tB == 3u) {
                    sh->FastPath     = 13u;
                    sh->FastTexSlot  = tA;   /* opA type: 1=imm, 2=cb, 3=input */
                    sh->FastColorReg = sA;   /* opA slot/reg */
                    sh->FastCbVec    = vA;   /* opA vecIdx */
                    sh->FastTexSwz   = cA;   /* opA scalar comp */
                    sh->FastAuxType  = tB;   /* opB type: 1=imm, 2=cb, 3=input */
                    sh->FastAuxSlot  = sB;   /* opB slot/reg */
                    sh->FastAuxVec   = vB;   /* opB vecIdx */
                    sh->FastColorSwz = cB;   /* opB scalar comp */
                    sh->FastFlags    = (uint8_t)((scA ? 2u : 0u) | (scB ? 8u : 0u));
                    return;
                }
            }
        }
    }

    /* FastPath 2 / 11 / 12 / 3 / 5 / 16 / 14 / 15: single-texture shaders, supporting
     * both direct UV (`sample`) and projective 2D UV (`div` + `sample`), plus non-identity
     * resource swizzles such as `t0.xyzx` (RGB-only sample) and `t0.wxxx` (A8/R8 mask). */
    uint32_t sc0 = 0u;
    uint8_t divComp0 = 0u;
    uint8_t resSwz[4] = { 0u, 1u, 2u, 3u };
    if (CheckMaybeDivSampleEx(insns, 0u, nInsns, &sc0, &uvReg, &texSlot, &sampSlot, &uvZw, &divComp0, resSwz)) {
        const HTN11_INSN *sIns = &insns[sc0 - 1u];
        uint32_t sN = nInsns - (sc0 - 1u);
        uint8_t sMask = sIns[0].dst.mask;
        int resRgbId  = (resSwz[0] == 0u && resSwz[1] == 1u && resSwz[2] == 2u);
        int resRgbaId = (resRgbId && resSwz[3] == 3u);
        sh->FastDivComp0 = divComp0;

        /* FastPath 2: TEX_ONLY -> [div;] sample[_l] o0.xyzw, ..., tS, sM; ret */
        if (sN == 2u && sIns[1].op == SM4_OP_RET && resRgbaId &&
            sIns[0].dst.type == SM4_OPERAND_OUTPUT && sIns[0].dst.idx0 == 0u &&
            sMask == 0xFu) {
            sh->FastPath     = 2u;
            sh->FastUvReg    = uvReg;
            sh->FastTexSlot  = texSlot;
            sh->FastSampSlot = sampSlot;
            sh->FastFlags    = uvZw ? 4u : 0u;
            return;
        }

        /* FastPath 11 (3-insn): [div;] sample o0.(xyz|xyzw); mov[_sat] o0.w, alphaSrc; ret */
        if (sN == 3u && sIns[2].op == SM4_OP_RET && resRgbId &&
            sIns[0].dst.type == SM4_OPERAND_OUTPUT && sIns[0].dst.idx0 == 0u &&
            (sMask == 0x7u || sMask == 0xFu) &&
            sIns[1].op == SM4_OP_MOV && sIns[1].dst.type == SM4_OPERAND_OUTPUT &&
            sIns[1].dst.idx0 == 0u && sIns[1].dst.mask == 0x8u) {
            uint8_t aType = 0u, aSlot = 0u, aComp = 0u;
            uint16_t aVec = 0u;
            if (EncodeAlphaWOp(&sIns[1].src[0], imms, &aType, &aSlot, &aVec, &aComp)) {
                sh->FastPath     = 11u;
                sh->FastUvReg    = uvReg;
                sh->FastTexSlot  = texSlot;
                sh->FastSampSlot = sampSlot;
                sh->FastAuxType  = aType;
                sh->FastAuxSlot  = aSlot;
                sh->FastAuxVec   = aVec;
                sh->FastColorSwz = aComp;
                sh->FastFlags    = (uint8_t)(1u | (uvZw ? 4u : 0u));
                return;
            }
        }

        /* FastPath 12 (3-insn): [div;] sample r0.<mask>; mov[_sat] o0.xyzw, r0.(xyzw|scalar); ret */
        if (sN == 3u && sIns[2].op == SM4_OP_RET &&
            sIns[0].dst.type == SM4_OPERAND_TEMP && sMask != 0u &&
            sIns[1].op == SM4_OP_MOV &&
            sIns[1].dst.type == SM4_OPERAND_OUTPUT && sIns[1].dst.idx0 == 0u &&
            sIns[1].dst.mask == 0xFu &&
            sIns[1].src[0].type == SM4_OPERAND_TEMP && sIns[1].src[0].idx0 == sIns[0].dst.idx0) {
            int isSc = 0;
            uint8_t tComp = 0u;
            if (IsIdentOrScalarNoMod(&sIns[1].src[0], &isSc, &tComp)) {
                int maskOk = isSc ? ((sMask & (1u << tComp)) != 0u) : (sMask == 0xFu && resRgbaId);
                if (maskOk) {
                    sh->FastPath     = 12u;
                    sh->FastUvReg    = uvReg;
                    sh->FastTexSlot  = texSlot;
                    sh->FastSampSlot = sampSlot;
                    sh->FastTexSwz   = isSc ? resSwz[tComp] : 0u;
                    sh->FastFlags    = (uint8_t)((isSc ? 2u : 0u) | (uvZw ? 4u : 0u));
                    return;
                }
            }
        }

        /* FastPath 11 (4-insn): [div;] sample r0.(xyz|xyzw); mov o0.xyz/r0.w; mov o0.w/o0.xyzw; ret */
        if (sN == 4u && sIns[3].op == SM4_OP_RET && resRgbId &&
            sIns[0].dst.type == SM4_OPERAND_TEMP && (sMask == 0x7u || sMask == 0xFu)) {
            uint16_t tmpReg = sIns[0].dst.idx0;
            uint8_t aType = 0u, aSlot = 0u, aComp = 0u;
            uint16_t aVec = 0u;
            if (sIns[1].op == SM4_OP_MOV && sIns[1].dst.type == SM4_OPERAND_OUTPUT &&
                sIns[1].dst.idx0 == 0u && sIns[1].dst.mask == 0x7u &&
                sIns[1].src[0].type == SM4_OPERAND_TEMP && sIns[1].src[0].idx0 == tmpReg &&
                IsXyzNoMod(&sIns[1].src[0]) &&
                sIns[2].op == SM4_OP_MOV && sIns[2].dst.type == SM4_OPERAND_OUTPUT &&
                sIns[2].dst.idx0 == 0u && sIns[2].dst.mask == 0x8u &&
                EncodeAlphaWOp(&sIns[2].src[0], imms, &aType, &aSlot, &aVec, &aComp)) {
                sh->FastPath     = 11u;
                sh->FastUvReg    = uvReg;
                sh->FastTexSlot  = texSlot;
                sh->FastSampSlot = sampSlot;
                sh->FastAuxType  = aType;
                sh->FastAuxSlot  = aSlot;
                sh->FastAuxVec   = aVec;
                sh->FastColorSwz = aComp;
                sh->FastFlags    = (uint8_t)(1u | (uvZw ? 4u : 0u));
                return;
            }
            if (sIns[1].op == SM4_OP_MOV && sIns[1].dst.type == SM4_OPERAND_TEMP &&
                sIns[1].dst.idx0 == tmpReg && sIns[1].dst.mask == 0x8u &&
                EncodeAlphaWOp(&sIns[1].src[0], imms, &aType, &aSlot, &aVec, &aComp) &&
                sIns[2].op == SM4_OP_MOV && sIns[2].dst.type == SM4_OPERAND_OUTPUT &&
                sIns[2].dst.idx0 == 0u && sIns[2].dst.mask == 0xFu &&
                sIns[2].src[0].type == SM4_OPERAND_TEMP && sIns[2].src[0].idx0 == tmpReg &&
                IsIdentNoMod(&sIns[2].src[0])) {
                sh->FastPath     = 11u;
                sh->FastUvReg    = uvReg;
                sh->FastTexSlot  = texSlot;
                sh->FastSampSlot = sampSlot;
                sh->FastAuxType  = aType;
                sh->FastAuxSlot  = aSlot;
                sh->FastAuxVec   = aVec;
                sh->FastColorSwz = aComp;
                sh->FastFlags    = (uint8_t)(1u | (uvZw ? 4u : 0u));
                return;
            }
        }

        /* FastPath 3 / 5 / 16 (TEX_MUL), FastPath 14 (TEX_MAD), FastPath 15 (TEX_ADD) */
        if ((sN >= 3u && sN <= 5u) && sIns[sN - 1u].op == SM4_OP_RET &&
            sIns[0].dst.type == SM4_OPERAND_TEMP && sMask != 0u) {
            uint16_t tmpReg = sIns[0].dst.idx0;
            uint8_t  flags  = 0u;
            const HTN11_INSN *opIns = NULL;
            int opWritesTemp = 0;

            if (sN == 3u) {
                opIns = &sIns[1];
            } else if (sN == 4u) {
                if (sIns[1].op == SM4_OP_MOV && sIns[1].dst.type == SM4_OPERAND_TEMP &&
                    sIns[1].dst.idx0 == tmpReg && sIns[1].dst.mask == 0x8u &&
                    IsImmOneW(&sIns[1].src[0], imms)) {
                    flags |= 1u;
                    opIns = &sIns[2];
                } else if (sIns[1].dst.type == SM4_OPERAND_TEMP && sIns[1].dst.mask == 0xFu &&
                           sIns[2].op == SM4_OP_MOV && sIns[2].dst.type == SM4_OPERAND_OUTPUT &&
                           sIns[2].dst.idx0 == 0u && sIns[2].dst.mask == 0xFu &&
                           sIns[2].src[0].type == SM4_OPERAND_TEMP && sIns[2].src[0].idx0 == sIns[1].dst.idx0 &&
                           IsIdentNoMod(&sIns[2].src[0])) {
                    /* Covers both full RGBA sample and single-channel mask sample (e.g. r0.x / r0.w) */
                    opIns = &sIns[1];
                    opWritesTemp = 1;
                } else if (sIns[1].op == SM4_OP_MUL && sIns[1].dst.mask == 0x7u && sIns[2].op == SM4_OP_MOV) {
                    if (sMask == 0xFu && resRgbaId &&
                        sIns[1].dst.type == SM4_OPERAND_TEMP && sIns[1].dst.idx0 == tmpReg &&
                        sIns[2].dst.type == SM4_OPERAND_OUTPUT && sIns[2].dst.idx0 == 0u && sIns[2].dst.mask == 0xFu &&
                        sIns[2].src[0].type == SM4_OPERAND_TEMP && sIns[2].src[0].idx0 == tmpReg &&
                        IsIdentNoMod(&sIns[2].src[0])) {
                        if (MatchTexMulOperands(sh, &sIns[1], imms, tmpReg, sMask, resSwz, uvReg, texSlot, sampSlot, uvZw, 0x40u, 1))
                            return;
                    } else if (sIns[1].dst.type == SM4_OPERAND_OUTPUT && sIns[1].dst.idx0 == 0u &&
                               sIns[2].dst.type == SM4_OPERAND_OUTPUT && sIns[2].dst.idx0 == 0u && sIns[2].dst.mask == 0x8u) {
                        uint8_t aType = 0u, aSlot = 0u, aComp = 0u;
                        uint16_t aVec = 0u;
                        if (sMask == 0xFu && resRgbaId &&
                            sIns[2].src[0].type == SM4_OPERAND_TEMP && sIns[2].src[0].idx0 == tmpReg &&
                            !(sIns[2].src[0].flags & (HTN11_OPND_NEG | HTN11_OPND_ABS)) &&
                            sIns[2].src[0].swz[3] == 3u) {
                            if (MatchTexMulOperands(sh, &sIns[1], imms, tmpReg, sMask, resSwz, uvReg, texSlot, sampSlot, uvZw, 0x40u, 1))
                                return;
                        } else if (IsImmOneW(&sIns[2].src[0], imms)) {
                            if (MatchTexMulOperands(sh, &sIns[1], imms, tmpReg, sMask, resSwz, uvReg, texSlot, sampSlot, uvZw, 0x41u, 1))
                                return;
                        } else if (EncodeAlphaWOp(&sIns[2].src[0], imms, &aType, &aSlot, &aVec, &aComp)) {
                            /* DWM opaque surface with opacity/tint: mul o0.xyz, r0.xyz, C; mov o0.w, alphaSrc ->
                             * encode as alphaMode=1 (tex.a=1.0) + cf[3]=alphaSrc so NEON BlendTint*Span handles it! */
                            if (MatchTexMulOperands(sh, &sIns[1], imms, tmpReg, sMask, resSwz, uvReg, texSlot, sampSlot, uvZw, 0x61u, 1)) {
                                sh->FastAuxType  = aType;
                                sh->FastAuxSlot  = aSlot;
                                sh->FastAuxVec   = aVec;
                                sh->FastTintSlot = aComp;
                                return;
                            }
                        }
                    }
                } else if (sMask == 0xFu && resRgbaId && sIns[1].op == SM4_OP_MUL &&
                           sIns[1].dst.mask == 0x8u && sIns[2].op == SM4_OP_MOV) {
                    int dstAlphaOk =
                        (sIns[1].dst.type == SM4_OPERAND_TEMP && sIns[1].dst.idx0 == tmpReg &&
                         sIns[2].dst.type == SM4_OPERAND_OUTPUT && sIns[2].dst.idx0 == 0u && sIns[2].dst.mask == 0xFu &&
                         sIns[2].src[0].type == SM4_OPERAND_TEMP && sIns[2].src[0].idx0 == tmpReg &&
                         IsIdentNoMod(&sIns[2].src[0])) ||
                        (sIns[1].dst.type == SM4_OPERAND_OUTPUT && sIns[1].dst.idx0 == 0u &&
                         sIns[2].dst.type == SM4_OPERAND_OUTPUT && sIns[2].dst.idx0 == 0u && sIns[2].dst.mask == 0x7u &&
                         sIns[2].src[0].type == SM4_OPERAND_TEMP && sIns[2].src[0].idx0 == tmpReg &&
                         IsXyzNoMod(&sIns[2].src[0]));
                    if (dstAlphaOk) {
                        for (int perm = 0; perm < 2; perm++) {
                            const HTN11_OPND *tOp = &sIns[1].src[perm];
                            const HTN11_OPND *aOp = &sIns[1].src[1 - perm];
                            if (tOp->type == SM4_OPERAND_TEMP && tOp->idx0 == tmpReg &&
                                !(tOp->flags & (HTN11_OPND_NEG | HTN11_OPND_ABS)) && tOp->swz[3] == 3u) {
                                uint8_t aType = 0u, aSlot = 0u, aComp = 0u;
                                uint16_t aVec = 0u;
                                if (EncodeAlphaWOp(aOp, imms, &aType, &aSlot, &aVec, &aComp)) {
                                    sh->FastPath     = (aType == 3u) ? 3u : ((aType == 2u) ? 5u : 16u);
                                    sh->FastUvReg    = uvReg;
                                    sh->FastTexSlot  = texSlot;
                                    sh->FastSampSlot = sampSlot;
                                    sh->FastColorReg = aSlot;
                                    sh->FastCbVec    = aVec;
                                    sh->FastTexSwz   = 0u;
                                    sh->FastColorSwz = aComp;
                                    sh->FastFlags    = (uint8_t)(0x88u | (uvZw ? 4u : 0u));
                                    return;
                                }
                            }
                        }
                    }
                }
            } else if (sN == 5u) {
                if (sIns[1].op == SM4_OP_MOV && sIns[1].dst.type == SM4_OPERAND_TEMP &&
                    sIns[1].dst.idx0 == tmpReg && sIns[1].dst.mask == 0x8u &&
                    IsImmOneW(&sIns[1].src[0], imms) &&
                    sIns[2].dst.type == SM4_OPERAND_TEMP && sIns[2].dst.mask == 0xFu &&
                    sIns[3].op == SM4_OP_MOV && sIns[3].dst.type == SM4_OPERAND_OUTPUT &&
                    sIns[3].dst.idx0 == 0u && sIns[3].dst.mask == 0xFu &&
                    sIns[3].src[0].type == SM4_OPERAND_TEMP && sIns[3].src[0].idx0 == sIns[2].dst.idx0 &&
                    IsIdentNoMod(&sIns[3].src[0])) {
                    flags |= 1u;
                    opIns = &sIns[2];
                    opWritesTemp = 1;
                } else if (sIns[1].op == SM4_OP_MUL && sIns[1].dst.type == SM4_OPERAND_TEMP &&
                           sIns[1].dst.idx0 == tmpReg && sIns[1].dst.mask == 0x7u &&
                           sIns[2].op == SM4_OP_MOV && sIns[2].dst.type == SM4_OPERAND_TEMP &&
                           sIns[2].dst.idx0 == tmpReg && sIns[2].dst.mask == 0x8u &&
                           sIns[3].op == SM4_OP_MOV && sIns[3].dst.type == SM4_OPERAND_OUTPUT &&
                           sIns[3].dst.idx0 == 0u && sIns[3].dst.mask == 0xFu &&
                           sIns[3].src[0].type == SM4_OPERAND_TEMP && sIns[3].src[0].idx0 == tmpReg &&
                           IsIdentNoMod(&sIns[3].src[0])) {
                    uint8_t aType = 0u, aSlot = 0u, aComp = 0u;
                    uint16_t aVec = 0u;
                    if (IsImmOneW(&sIns[2].src[0], imms)) {
                        if (MatchTexMulOperands(sh, &sIns[1], imms, tmpReg, sMask, resSwz, uvReg, texSlot, sampSlot, uvZw, 0x41u, 1))
                            return;
                    } else if (EncodeAlphaWOp(&sIns[2].src[0], imms, &aType, &aSlot, &aVec, &aComp)) {
                        if (MatchTexMulOperands(sh, &sIns[1], imms, tmpReg, sMask, resSwz, uvReg, texSlot, sampSlot, uvZw, 0x61u, 1)) {
                            sh->FastAuxType  = aType;
                            sh->FastAuxSlot  = aSlot;
                            sh->FastAuxVec   = aVec;
                            sh->FastTintSlot = aComp;
                            return;
                        }
                    }
                }
            }

            int opDstOk = opIns && (opWritesTemp
                ? (opIns->dst.type == SM4_OPERAND_TEMP && opIns->dst.mask == 0xFu)
                : (opIns->dst.type == SM4_OPERAND_OUTPUT && opIns->dst.idx0 == 0u && opIns->dst.mask == 0xFu));

            if (opDstOk && opIns->op == SM4_OP_MUL) {
                if (MatchTexMulOperands(sh, opIns, imms, tmpReg, sMask, resSwz, uvReg, texSlot, sampSlot, uvZw, flags, 0))
                    return;
            }
            if (opDstOk && (sMask == 0xFu || (flags & 1u)) && (resRgbaId || ((flags & 1u) && resRgbId)) && opIns->op == SM4_OP_MAD) {
                for (int perm = 0; perm < 2; perm++) {
                    const HTN11_OPND *tOp = &opIns->src[perm];
                    const HTN11_OPND *mOp = &opIns->src[1 - perm];
                    const HTN11_OPND *aOp = &opIns->src[2];
                    int tSc = 0, mSc = 0, aSc = 0;
                    uint8_t tComp = 0u, mType = 0u, mSlot = 0u, mComp = 0u;
                    uint8_t aType = 0u, aSlot = 0u, aComp = 0u;
                    uint16_t mVec = 0u, aVec = 0u;
                    if (tOp->type == SM4_OPERAND_TEMP && tOp->idx0 == tmpReg &&
                        IsIdentOrScalarNoMod(tOp, &tSc, &tComp) && (!tSc || flags == 0u) &&
                        EncodeConstOrInputOp(mOp, imms, &mType, &mSlot, &mVec, &mSc, &mComp) &&
                        EncodeConstOrInputOp(aOp, imms, &aType, &aSlot, &aVec, &aSc, &aComp) &&
                        (mType == 1u || mType == 2u) && (aType == 1u || aType == 2u)) {
                        if (tSc) flags |= 2u;
                        if (mSc) flags |= 8u;
                        if (aSc) flags |= 16u;
                        if (mType == 2u) flags |= 32u;
                        sh->FastPath     = 14u;
                        sh->FastUvReg    = uvReg;
                        sh->FastTexSlot  = texSlot;
                        sh->FastSampSlot = sampSlot;
                        sh->FastColorReg = mSlot;
                        sh->FastCbVec    = mVec;
                        sh->FastTexSwz   = (uint8_t)((tComp & 3u) | ((mComp & 3u) << 2));
                        sh->FastAuxType  = aType;
                        sh->FastAuxSlot  = aSlot;
                        sh->FastAuxVec   = aVec;
                        sh->FastColorSwz = aComp;
                        sh->FastFlags    = (uint8_t)(flags | (uvZw ? 4u : 0u));
                        return;
                    }
                }
            }
            if (opDstOk && (sMask == 0xFu || (flags & 1u)) && (resRgbaId || ((flags & 1u) && resRgbId)) && opIns->op == SM4_OP_ADD) {
                for (int perm = 0; perm < 2; perm++) {
                    const HTN11_OPND *tOp = &opIns->src[perm];
                    const HTN11_OPND *aOp = &opIns->src[1 - perm];
                    int tSc = 0, aSc = 0;
                    uint8_t tComp = 0u, aType = 0u, aSlot = 0u, aComp = 0u;
                    uint16_t aVec = 0u;
                    if (tOp->type == SM4_OPERAND_TEMP && tOp->idx0 == tmpReg &&
                        IsIdentOrScalarNoMod(tOp, &tSc, &tComp) && (!tSc || flags == 0u) &&
                        EncodeConstOrInputOp(aOp, imms, &aType, &aSlot, &aVec, &aSc, &aComp) &&
                        (aType == 1u || aType == 2u)) {
                        if (tSc) flags |= 2u;
                        if (aSc) flags |= 16u;
                        sh->FastPath     = 15u;
                        sh->FastUvReg    = uvReg;
                        sh->FastTexSlot  = texSlot;
                        sh->FastSampSlot = sampSlot;
                        sh->FastTexSwz   = tComp;
                        sh->FastAuxType  = aType;
                        sh->FastAuxSlot  = aSlot;
                        sh->FastAuxVec   = aVec;
                        sh->FastColorSwz = aComp;
                        sh->FastFlags    = (uint8_t)(flags | (uvZw ? 4u : 0u));
                        return;
                    }
                }
            }
        }
        sh->FastDivComp0 = 0u;
    }

    /* FastPath 11 (reversed 3-insn): mov o0.w, alphaSrc; sample o0.xyz; ret */
    if (nInsns == 3u && insns[2].op == SM4_OP_RET &&
        insns[0].op == SM4_OP_MOV && insns[0].dst.type == SM4_OPERAND_OUTPUT &&
        insns[0].dst.idx0 == 0u && insns[0].dst.mask == 0x8u &&
        insns[1].dst.type == SM4_OPERAND_OUTPUT && insns[1].dst.idx0 == 0u &&
        insns[1].dst.mask == 0x7u &&
        CheckSampleInsn(&insns[1], &uvReg, &texSlot, &sampSlot, &uvZw)) {
        uint8_t aType = 0u, aSlot = 0u, aComp = 0u;
        uint16_t aVec = 0u;
        if (EncodeAlphaWOp(&insns[0].src[0], imms, &aType, &aSlot, &aVec, &aComp)) {
            sh->FastPath     = 11u;
            sh->FastUvReg    = uvReg;
            sh->FastTexSlot  = texSlot;
            sh->FastSampSlot = sampSlot;
            sh->FastAuxType  = aType;
            sh->FastAuxSlot  = aSlot;
            sh->FastAuxVec   = aVec;
            sh->FastColorSwz = aComp;
            sh->FastFlags    = (uint8_t)(1u | (uvZw ? 4u : 0u));
            return;
        }
    }

    /* FastPath 17 (2-texture DWM rounded-corner / opacity-mask composite, with optional tint
     * and optional projective UV `div` before each `sample`, covering 0x38384545 & 0x450e450e):
     *   [div;] sample rA; [div;] sample rB; mul (o0|rM), ...; [mul (o0|rD), ...;] [mov o0, rD;] ret */
    {
        uint32_t c0 = 0u, c1 = 0u;
        uint8_t uvReg2 = 0u, texSlot2 = 0u, sampSlot2 = 0u, dComp0 = 0u, dComp1 = 0u;
        int uvZw2 = 0;
        if (CheckMaybeDivSample(insns, 0u, nInsns, &c0, &uvReg, &texSlot, &sampSlot, &uvZw, &dComp0) &&
            CheckMaybeDivSample(insns, c0, nInsns, &c1, &uvReg2, &texSlot2, &sampSlot2, &uvZw2, &dComp1)) {
            uint32_t post  = c0 + c1;
            uint32_t postN = (nInsns > post) ? (nInsns - post) : 0u;
            const HTN11_INSN *s0 = &insns[c0 - 1u];
            const HTN11_INSN *s1 = &insns[post - 1u];
            if (postN >= 2u && postN <= 4u && insns[nInsns - 1u].op == SM4_OP_RET &&
                s0->dst.type == SM4_OPERAND_TEMP && s1->dst.type == SM4_OPERAND_TEMP &&
                s1->dst.idx0 != s0->dst.idx0 && insns[post].op == SM4_OP_MUL) {
                uint16_t rA = s0->dst.idx0, rB = s1->dst.idx0;
                uint8_t mA = s0->dst.mask,  mB = s1->dst.mask;
                int hasSecondMul = ((postN == 3u && insns[post + 1u].op == SM4_OP_MUL) ||
                                    (postN == 4u && insns[post + 1u].op == SM4_OP_MUL && insns[post + 2u].op == SM4_OP_MOV));
                int trailingMov  = ((postN == 3u && insns[post + 1u].op == SM4_OP_MOV) ||
                                    (postN == 4u && insns[post + 2u].op == SM4_OP_MOV));
                const HTN11_INSN *finalMul = hasSecondMul ? &insns[post + 1u] : &insns[post];
                int dstOk = 0;
                if (!trailingMov) {
                    dstOk = (finalMul->dst.type == SM4_OPERAND_OUTPUT && finalMul->dst.idx0 == 0u && finalMul->dst.mask == 0xFu);
                } else {
                    const HTN11_INSN *mv = &insns[nInsns - 2u];
                    dstOk = (finalMul->dst.type == SM4_OPERAND_TEMP && finalMul->dst.mask == 0xFu &&
                             mv->op == SM4_OP_MOV && mv->dst.type == SM4_OPERAND_OUTPUT &&
                             mv->dst.idx0 == 0u && mv->dst.mask == 0xFu &&
                             mv->src[0].type == SM4_OPERAND_TEMP && mv->src[0].idx0 == finalMul->dst.idx0 &&
                             IsIdentNoMod(&mv->src[0]));
                }
                if (dstOk && !hasSecondMul) {
                    for (int perm = 0; perm < 2; perm++) {
                        const HTN11_OPND *o0 = &insns[post].src[perm];
                        const HTN11_OPND *o1 = &insns[post].src[1 - perm];
                        int sc0l = 0, sc1l = 0;
                        uint8_t comp0 = 0u, comp1 = 0u;
                        if (o0->type == SM4_OPERAND_TEMP && o1->type == SM4_OPERAND_TEMP &&
                            ((o0->idx0 == rA && o1->idx0 == rB) || (o0->idx0 == rB && o1->idx0 == rA)) &&
                            IsIdentOrScalarNoMod(o0, &sc0l, &comp0) && IsIdentOrScalarNoMod(o1, &sc1l, &comp1) &&
                            (!sc0l || !sc1l)) {
                            int swapAB = (o0->idx0 == rB) ? (!sc0l) : (sc0l);
                            uint8_t fullMask = swapAB ? mB : mA;
                            uint8_t secMask  = swapAB ? mA : mB;
                            int secSc = swapAB ? ((o0->idx0 == rA) ? sc0l : sc1l) : ((o0->idx0 == rB) ? sc0l : sc1l);
                            uint8_t secComp = swapAB ? ((o0->idx0 == rA) ? comp0 : comp1) : ((o0->idx0 == rB) ? comp0 : comp1);
                            if (fullMask == 0xFu && ((!secSc && secMask == 0xFu) || (secSc && (secMask & (1u << secComp))))) {
                                sh->FastPath     = 17u;
                                sh->FastUvReg    = swapAB ? uvReg2   : uvReg;
                                sh->FastTexSlot  = swapAB ? texSlot2 : texSlot;
                                sh->FastSampSlot = swapAB ? sampSlot2: sampSlot;
                                sh->FastColorReg = swapAB ? uvReg    : uvReg2;
                                sh->FastAuxSlot  = swapAB ? texSlot  : texSlot2;
                                sh->FastAuxType  = swapAB ? sampSlot : sampSlot2;
                                sh->FastTexSwz   = secComp;
                                sh->FastTintType = 0u;
                                sh->FastDivComp0 = swapAB ? dComp1   : dComp0;
                                sh->FastDivComp1 = swapAB ? dComp0   : dComp1;
                                sh->FastFlags    = (uint8_t)((secSc ? 2u : 0u) |
                                                             ((swapAB ? uvZw2 : uvZw)  ? 4u : 0u) |
                                                             ((swapAB ? uvZw  : uvZw2) ? 8u : 0u));
                                return;
                            }
                        }
                    }
                } else if (dstOk && hasSecondMul && insns[post].dst.type == SM4_OPERAND_TEMP && insns[post].dst.mask == 0xFu) {
                    uint16_t rM = insns[post].dst.idx0;
                    const HTN11_OPND *m1a = &insns[post].src[0], *m1b = &insns[post].src[1];
                    const HTN11_OPND *m2a = &insns[post + 1u].src[0], *m2b = &insns[post + 1u].src[1];
                    const HTN11_OPND *opA = NULL, *opB = NULL, *opC = NULL;
                    int ok3 = 0;
                    if (((m1a->type == SM4_OPERAND_TEMP && m1a->idx0 == rA && m1b->type == SM4_OPERAND_TEMP && m1b->idx0 == rB) ||
                         (m1a->type == SM4_OPERAND_TEMP && m1a->idx0 == rB && m1b->type == SM4_OPERAND_TEMP && m1b->idx0 == rA))) {
                        opA = (m1a->idx0 == rA) ? m1a : m1b;
                        opB = (m1a->idx0 == rA) ? m1b : m1a;
                        if (m2a->type == SM4_OPERAND_TEMP && m2a->idx0 == rM && IsIdentNoMod(m2a)) { opC = m2b; ok3 = 1; }
                        else if (m2b->type == SM4_OPERAND_TEMP && m2b->idx0 == rM && IsIdentNoMod(m2b)) { opC = m2a; ok3 = 1; }
                    }
                    if (!ok3) {
                        const HTN11_OPND *otherOp = NULL;
                        if (m2a->type == SM4_OPERAND_TEMP && m2a->idx0 == rM && IsIdentNoMod(m2a)) otherOp = m2b;
                        else if (m2b->type == SM4_OPERAND_TEMP && m2b->idx0 == rM && IsIdentNoMod(m2b)) otherOp = m2a;
                        if (otherOp && otherOp->type == SM4_OPERAND_TEMP && (otherOp->idx0 == rA || otherOp->idx0 == rB)) {
                            uint16_t firstR = (otherOp->idx0 == rA) ? rB : rA;
                            if (m1a->type == SM4_OPERAND_TEMP && m1a->idx0 == firstR) {
                                opA = (firstR == rA) ? m1a : otherOp;
                                opB = (firstR == rA) ? otherOp : m1a;
                                opC = m1b;
                                ok3 = 1;
                            } else if (m1b->type == SM4_OPERAND_TEMP && m1b->idx0 == firstR) {
                                opA = (firstR == rA) ? m1b : otherOp;
                                opB = (firstR == rA) ? otherOp : m1b;
                                opC = m1a;
                                ok3 = 1;
                            }
                        }
                    }
                    if (ok3 && opA && opB && opC) {
                        int scA = 0, scB = 0, scC = 0;
                        uint8_t cA = 0u, cB = 0u, cC = 0u, tType = 0u, tSlot = 0u;
                        uint16_t tVec = 0u;
                        if (IsIdentOrScalarNoMod(opA, &scA, &cA) && IsIdentOrScalarNoMod(opB, &scB, &cB) &&
                            (!scA || !scB) &&
                            EncodeConstOrInputOp(opC, imms, &tType, &tSlot, &tVec, &scC, &cC) &&
                            tSlot < 32u) {
                            int swapAB = scA ? 1 : 0;
                            uint8_t fullMask = swapAB ? mB : mA;
                            uint8_t secMask  = swapAB ? mA : mB;
                            int secSc = swapAB ? scA : scB;
                            uint8_t secComp = swapAB ? cA : cB;
                            if (fullMask == 0xFu && ((!secSc && secMask == 0xFu) || (secSc && (secMask & (1u << secComp))))) {
                                sh->FastPath     = 17u;
                                sh->FastUvReg    = swapAB ? uvReg2    : uvReg;
                                sh->FastTexSlot  = swapAB ? texSlot2  : texSlot;
                                sh->FastSampSlot = swapAB ? sampSlot2 : sampSlot;
                                sh->FastColorReg = swapAB ? uvReg     : uvReg2;
                                sh->FastAuxSlot  = swapAB ? texSlot   : texSlot2;
                                sh->FastAuxType  = swapAB ? sampSlot  : sampSlot2;
                                sh->FastTexSwz   = secComp;
                                sh->FastTintType = tType;
                                sh->FastTintSlot = (uint8_t)((tSlot & 0x1Fu) | ((cC & 3u) << 5) | (scC ? 0x80u : 0u));
                                sh->FastTintVec  = tVec;
                                sh->FastDivComp0 = swapAB ? dComp1    : dComp0;
                                sh->FastDivComp1 = swapAB ? dComp0    : dComp1;
                                sh->FastFlags    = (uint8_t)((secSc ? 2u : 0u) |
                                                             ((swapAB ? uvZw2 : uvZw)  ? 4u : 0u) |
                                                             ((swapAB ? uvZw  : uvZw2) ? 8u : 0u));
                                return;
                            }
                        }
                    }
                }
            }
        }
    }

    /* FastPath 6/7/8: dwmcore.dll PS#03 (Lin->sRGB, 13 insns), PS#04 (sRGB->Lin, 14 insns),
     * PS#05 (Unpremul + Lin->sRGB + Premul, 18 insns) */
    if (CheckSampleInsn(&insns[0], &uvReg, &texSlot, &sampSlot, &uvZw) &&
        insns[nInsns - 1u].op == SM4_OP_RET && imms) {
        if (nInsns == 13u && insns[1].op == SM4_OP_DIV &&
            insns[1].src[1].type == SM4_OPERAND_CONSTANT_BUFFER &&
            !(insns[1].src[1].flags & (HTN11_OPND_REL0 | HTN11_OPND_REL1)) &&
            insns[1].src[1].idx0 < 14u && insns[1].src[1].idx1 < 256u &&
            insns[3].op == SM4_OP_LOG && insns[4].op == SM4_OP_MUL &&
            insns[4].src[1].type == SM4_OPERAND_IMMEDIATE32 &&
            imms[insns[4].src[1].idx0].u[0] == 0x3ED55555u && insns[5].op == SM4_OP_EXP) {
            InitGammaLuts();
            sh->FastPath     = 6u; /* Lin->sRGB */
            sh->FastUvReg    = uvReg;
            sh->FastTexSlot  = texSlot;
            sh->FastSampSlot = sampSlot;
            sh->FastColorReg = (uint8_t)insns[1].src[1].idx0;
            sh->FastCbVec    = (uint16_t)insns[1].src[1].idx1;
            sh->FastFlags    = (uint8_t)((insns[1].src[1].swz[0] & 3u) | (uvZw ? 4u : 0u));
            return;
        }
        if (nInsns == 14u && insns[3].op == SM4_OP_LOG && insns[4].op == SM4_OP_MUL &&
            insns[4].src[1].type == SM4_OPERAND_IMMEDIATE32 &&
            imms[insns[4].src[1].idx0].u[0] == 0x4019999Au && insns[5].op == SM4_OP_EXP &&
            insns[12].op == SM4_OP_MUL && insns[12].src[1].type == SM4_OPERAND_CONSTANT_BUFFER &&
            !(insns[12].src[1].flags & (HTN11_OPND_REL0 | HTN11_OPND_REL1)) &&
            insns[12].src[1].idx0 < 14u && insns[12].src[1].idx1 < 256u) {
            InitGammaLuts();
            sh->FastPath     = 7u; /* sRGB->Lin */
            sh->FastUvReg    = uvReg;
            sh->FastTexSlot  = texSlot;
            sh->FastSampSlot = sampSlot;
            sh->FastColorReg = (uint8_t)insns[12].src[1].idx0;
            sh->FastCbVec    = (uint16_t)insns[12].src[1].idx1;
            sh->FastFlags    = (uint8_t)((insns[12].src[1].swz[0] & 3u) | (uvZw ? 4u : 0u));
            return;
        }
        if (nInsns == 18u && insns[2].op == SM4_OP_DIV && insns[5].op == SM4_OP_DIV &&
            insns[5].src[1].type == SM4_OPERAND_CONSTANT_BUFFER &&
            !(insns[5].src[1].flags & (HTN11_OPND_REL0 | HTN11_OPND_REL1)) &&
            insns[5].src[1].idx0 < 14u && insns[5].src[1].idx1 < 256u &&
            insns[6].op == SM4_OP_LOG && insns[7].op == SM4_OP_MUL &&
            insns[7].src[1].type == SM4_OPERAND_IMMEDIATE32 &&
            imms[insns[7].src[1].idx0].u[0] == 0x3ED55555u && insns[8].op == SM4_OP_EXP &&
            insns[15].op == SM4_OP_MUL) {
            InitGammaLuts();
            sh->FastPath     = 8u; /* Unpremul + Lin->sRGB + Premul */
            sh->FastUvReg    = uvReg;
            sh->FastTexSlot  = texSlot;
            sh->FastSampSlot = sampSlot;
            sh->FastColorReg = (uint8_t)insns[5].src[1].idx0;
            sh->FastCbVec    = (uint16_t)insns[5].src[1].idx1;
            sh->FastFlags    = (uint8_t)((insns[5].src[1].swz[0] & 3u) | (uvZw ? 4u : 0u));
            return;
        }
    }

    /* FastPath 10: D2D_SAMPLE_MAD (d2d1.dll PS#003) ->
     * mov_sat r0.xy, vA.xy; mad r0.xy, r0.xy, vB.xy, vA.zw; sample o0.xyzw, r0.xy, tS, sM; ret */
    if (nInsns == 4u && insns[0].op == SM4_OP_MOV && insns[1].op == SM4_OP_MAD &&
        IsSampleOp(insns[2].op) && insns[3].op == SM4_OP_RET &&
        insns[0].sat && !insns[1].sat &&
        insns[2].texOffU == 0 && insns[2].texOffV == 0 &&
        insns[0].dst.type == SM4_OPERAND_TEMP && insns[0].dst.mask == 0x3u &&
        insns[0].src[0].type == SM4_OPERAND_INPUT &&
        !(insns[0].src[0].flags & (HTN11_OPND_NEG | HTN11_OPND_ABS | HTN11_OPND_REL0)) &&
        insns[0].src[0].swz[0] == 0u && insns[0].src[0].swz[1] == 1u &&
        insns[0].src[0].idx0 < HTN11_MAX_REGS &&
        insns[1].dst.type == SM4_OPERAND_TEMP && insns[1].dst.idx0 == insns[0].dst.idx0 && insns[1].dst.mask == 0x3u &&
        insns[1].src[0].type == SM4_OPERAND_TEMP && insns[1].src[0].idx0 == insns[0].dst.idx0 &&
        !(insns[1].src[0].flags & (HTN11_OPND_NEG | HTN11_OPND_ABS)) &&
        insns[1].src[0].swz[0] == 0u && insns[1].src[0].swz[1] == 1u &&
        insns[1].src[1].type == SM4_OPERAND_INPUT &&
        !(insns[1].src[1].flags & (HTN11_OPND_NEG | HTN11_OPND_ABS | HTN11_OPND_REL0)) &&
        insns[1].src[1].swz[0] == 0u && insns[1].src[1].swz[1] == 1u &&
        insns[1].src[1].idx0 < HTN11_MAX_REGS &&
        insns[1].src[2].type == SM4_OPERAND_INPUT && insns[1].src[2].idx0 == insns[0].src[0].idx0 &&
        !(insns[1].src[2].flags & (HTN11_OPND_NEG | HTN11_OPND_ABS | HTN11_OPND_REL0)) &&
        insns[1].src[2].swz[0] == 2u && insns[1].src[2].swz[1] == 3u &&
        insns[2].dst.type == SM4_OPERAND_OUTPUT && insns[2].dst.idx0 == 0u && insns[2].dst.mask == 0xFu &&
        insns[2].src[0].type == SM4_OPERAND_TEMP && insns[2].src[0].idx0 == insns[0].dst.idx0 &&
        !(insns[2].src[0].flags & (HTN11_OPND_NEG | HTN11_OPND_ABS)) &&
        insns[2].src[0].swz[0] == 0u && insns[2].src[0].swz[1] == 1u &&
        insns[2].src[1].type == SM4_OPERAND_RESOURCE && IsIdentNoMod(&insns[2].src[1]) &&
        insns[2].src[1].idx0 < 16u &&
        insns[2].src[2].type == SM4_OPERAND_SAMPLER && insns[2].src[2].idx0 < 16u) {
        sh->FastPath     = 10u;
        sh->FastUvReg    = (uint8_t)insns[0].src[0].idx0;
        sh->FastColorReg = (uint8_t)insns[1].src[1].idx0;
        sh->FastTexSlot  = (uint8_t)insns[2].src[1].idx0;
        sh->FastSampSlot = (uint8_t)insns[2].src[2].idx0;
        sh->FastFlags    = 0u;
        return;
    }

    /* FastPath 18: DWM symmetric separable 1D Gaussian blur (dwmcore @0x3e867c clamped 112-insn & @0x3dd008 unclamped)
     *   0: mov r0.xyzw, l(0,0,0,0)
     *   1: mov r1.x, cb0[0].w
     *   2: loop
     *   3: ige r1.y, l(8), r1.x
     *   4: breakc_nz r1.y
     *   5: iadd r1.y, -r1.x, cb0[0].w
     *   6: mad r1.zw, cb0[r1.y].xxxy, v1.zzzw, v0.xxxy
     *   7..9: [max r1.zw, r1.zzzw, v2.xxxy; min r1.zw, r1.zzzw, v2.zzzw;] sample r2.xyzw, r1.zwzz, t0.xyzw, s0
     *   ...
     *   N-2: add o0.xyzw, r0.xyzw, r2.xyzw
     *   N-1: ret */
    if (nInsns >= 70u && nInsns <= 140u &&
        insns[0].op == SM4_OP_MOV && insns[0].dst.type == SM4_OPERAND_TEMP && insns[0].dst.idx0 == 0u && insns[0].dst.mask == 0xFu &&
        insns[0].src[0].type == SM4_OPERAND_IMMEDIATE32 && imms &&
        imms[insns[0].src[0].idx0].u[0] == 0u && imms[insns[0].src[0].idx0].u[1] == 0u &&
        imms[insns[0].src[0].idx0].u[2] == 0u && imms[insns[0].src[0].idx0].u[3] == 0u &&
        insns[1].op == SM4_OP_MOV && insns[1].dst.type == SM4_OPERAND_TEMP && insns[1].dst.idx0 == 1u &&
        insns[1].src[0].type == SM4_OPERAND_CONSTANT_BUFFER && insns[1].src[0].idx0 == 0u && insns[1].src[0].idx1 == 0u && insns[1].src[0].swz[0] == 3u &&
        insns[2].op == SM4_OP_LOOP &&
        insns[3].op == SM4_OP_IGE &&
        insns[4].op == SM4_OP_BREAKC && insns[4].testNz == 1u &&
        insns[5].op == SM4_OP_IADD &&
        insns[6].op == SM4_OP_MAD &&
        insns[6].src[0].type == SM4_OPERAND_CONSTANT_BUFFER && insns[6].src[0].idx0 == 0u && (insns[6].src[0].flags & HTN11_OPND_REL1) &&
        insns[6].src[1].type == SM4_OPERAND_INPUT && insns[6].src[1].idx0 == 1u &&
        insns[6].src[2].type == SM4_OPERAND_INPUT && insns[6].src[2].idx0 == 0u &&
        insns[nInsns - 1u].op == SM4_OP_RET &&
        insns[nInsns - 2u].op == SM4_OP_ADD &&
        insns[nInsns - 2u].dst.type == SM4_OPERAND_OUTPUT && insns[nInsns - 2u].dst.idx0 == 0u && insns[nInsns - 2u].dst.mask == 0xFu) {
        int clamped = (insns[7].op == SM4_OP_MAX && insns[8].op == SM4_OP_MIN &&
                       insns[7].src[1].type == SM4_OPERAND_INPUT && insns[7].src[1].idx0 == 2u &&
                       insns[8].src[1].type == SM4_OPERAND_INPUT && insns[8].src[1].idx0 == 2u &&
                       insns[9].op == SM4_OP_SAMPLE && insns[9].src[1].type == SM4_OPERAND_RESOURCE &&
                       insns[9].src[1].idx0 == 0u && insns[9].src[2].type == SM4_OPERAND_SAMPLER && insns[9].src[2].idx0 == 0u);
        int unclamped = (!clamped && insns[7].op == SM4_OP_SAMPLE && insns[7].src[1].type == SM4_OPERAND_RESOURCE &&
                         insns[7].src[1].idx0 == 0u && insns[7].src[2].type == SM4_OPERAND_SAMPLER && insns[7].src[2].idx0 == 0u);
        if (clamped || unclamped) {
            sh->FastPath     = 18u;
            sh->FastUvReg    = 0u;
            sh->FastTexSlot  = 0u;
            sh->FastSampSlot = 0u;
            sh->FastFlags    = clamped ? 1u : 0u;
            return;
        }
    }

    /* FastPath 18 (looped mirror-wrap): DWM symmetric 1D Gaussian blur with mirror bounds
     * (dwmcore @0x3e3918, 222 insns). Bit 3 (8u) of FastFlags enables mirror-wrap in Blur18. */
    if (nInsns >= 180u && nInsns <= 260u &&
        insns[0].op == SM4_OP_ADD && insns[1].op == SM4_OP_ADD &&
        insns[2].op == SM4_OP_MOV && insns[2].src[0].type == SM4_OPERAND_IMMEDIATE32 && imms &&
        imms[insns[2].src[0].idx0].u[0] == 0u && imms[insns[2].src[0].idx0].u[3] == 0u &&
        insns[3].op == SM4_OP_MOV &&
        insns[3].src[0].type == SM4_OPERAND_CONSTANT_BUFFER &&
        insns[3].src[0].idx0 == 0u && insns[3].src[0].idx1 == 0u && insns[3].src[0].swz[0] == 3u &&
        insns[4].op == SM4_OP_LOOP && insns[5].op == SM4_OP_IGE &&
        insns[6].op == SM4_OP_BREAKC && insns[6].testNz == 1u &&
        insns[7].op == SM4_OP_IADD &&
        insns[8].op == SM4_OP_MAD &&
        insns[8].src[0].type == SM4_OPERAND_CONSTANT_BUFFER && insns[8].src[0].idx0 == 0u &&
        (insns[8].src[0].flags & HTN11_OPND_REL1) &&
        insns[8].src[1].type == SM4_OPERAND_INPUT && insns[8].src[1].idx0 == 1u &&
        insns[8].src[2].type == SM4_OPERAND_INPUT && insns[8].src[2].idx0 == 0u &&
        insns[9].op == SM4_OP_ADD && insns[10].op == SM4_OP_DIV && insns[11].op == SM4_OP_GE &&
        insns[12].op == SM4_OP_FRC && insns[13].op == SM4_OP_MOVC && insns[14].op == SM4_OP_MUL &&
        insns[15].op == SM4_OP_ADD && insns[16].op == SM4_OP_ADD &&
        insns[17].op == SM4_OP_SAMPLE && insns[17].src[1].type == SM4_OPERAND_RESOURCE &&
        insns[17].src[1].idx0 == 0u && insns[17].src[2].type == SM4_OPERAND_SAMPLER &&
        insns[17].src[2].idx0 == 0u &&
        insns[nInsns - 1u].op == SM4_OP_RET && insns[nInsns - 2u].op == SM4_OP_ADD &&
        insns[nInsns - 2u].dst.type == SM4_OPERAND_OUTPUT && insns[nInsns - 2u].dst.idx0 == 0u &&
        insns[nInsns - 2u].dst.mask == 0xFu) {
        sh->FastPath     = 18u;
        sh->FastUvReg    = 0u;
        sh->FastTexSlot  = 0u;
        sh->FastSampSlot = 0u;
        sh->FastFlags    = 8u; /* bit3 = mirror-wrap bounds from v2 */
        return;
    }

    /* FastPath 18 (unrolled): DWM 1..8 tap-pair symmetric 1D Gaussian blur shaders
     * (unclamped, clamped, and mirror-wrap @0x3d534c..@0x3e1e94).
     * Bit 1 (2u) = compile-time tapCnt in FastCbVec; bit 0 (1u) = clamp; bit 3 (8u) = mirror. */
    {
        uint32_t unrolledTaps = 0u;
        int unrolledClamped = 0;
        if (MatchUnrolledBlur18PS(insns, nInsns, &unrolledTaps, &unrolledClamped)) {
            sh->FastPath     = 18u;
            sh->FastUvReg    = 0u;
            sh->FastTexSlot  = 0u;
            sh->FastSampSlot = 0u;
            sh->FastCbVec    = (uint16_t)unrolledTaps;
            sh->FastFlags    = (uint8_t)((unrolledClamped ? 1u : 0u) | 2u);
            return;
        }
        if (MatchUnrolledMirrorBlur18PS(insns, nInsns, &unrolledTaps)) {
            sh->FastPath     = 18u;
            sh->FastUvReg    = 0u;
            sh->FastTexSlot  = 0u;
            sh->FastSampSlot = 0u;
            sh->FastCbVec    = (uint16_t)unrolledTaps;
            sh->FastFlags    = (uint8_t)(2u | 8u);
            return;
        }
    }

    /* FastPath 19: DWM 6x6 16-phase separable Lanczos/Bicubic resampler (@0x3cdf70 / @0x3ce5e0) */
    if (MatchResample6x6PS(sh, insns, nInsns, imms)) {
        return;
    }
}

#if defined(__aarch64__) && defined(__ARM_NEON) && defined(_WIN32)
static void Htn11JitCompilePS4(HTN11_SHADER *sh, const uint8_t *divIfFlags);
#endif

void Htn11FreeShaderIR(HTN11_SHADER *sh)
{
    if (!sh) return;
#if defined(_WIN32)
    if (sh->JitCode) {
        VirtualFree(sh->JitCode, 0u, MEM_RELEASE);
        sh->JitCode = NULL;
        sh->JitSize = 0u;
    }
#endif
    if (sh->Insns)         { free(sh->Insns);         sh->Insns         = NULL; }
    if (sh->Imms)          { free(sh->Imms);          sh->Imms          = NULL; }
    if (sh->ResampWeights) { free(sh->ResampWeights); sh->ResampWeights = NULL; }
    sh->NumInsns = 0u;
    sh->NumImms  = 0u;
}

/* =========================================================================
 * Shader Bytecode Pre-Parser & IR Compiler
 * ========================================================================= */
#define CF_IF     1u
#define CF_LOOP   2u
#define CF_SWITCH 3u

typedef struct _CF_ENTRY {
    uint8_t  type;
    uint32_t openInsn;
    uint32_t elseInsn;
} CF_ENTRY;

typedef struct _CF_FIXUP {
    uint32_t insnIdx;
    uint32_t depth;
    uint8_t  kind; /* 1=break, 2=continue */
} CF_FIXUP;

void Htn11ParseShaderBytecode(
    HTN11_SHADER *sh,
    const uint32_t *pCode,
    const D3D10DDIARG_STAGE_IO_SIGNATURES *pSigs)
{
    if (!sh || !pCode) return;
    uint32_t totalDw = pCode[1];
    if (totalDw < 2u || totalDw > 131072u) return;

    sh->Code = (uint32_t *)malloc((size_t)totalDw * sizeof(uint32_t));
    if (!sh->Code) return;
    memcpy(sh->Code, pCode, (size_t)totalDw * sizeof(uint32_t));
    sh->NumDwords      = totalDw;
    sh->PosReg         = 0xFFu;
    sh->VertIdReg      = 0xFFu;
    sh->InstIdReg      = 0xFFu;
    sh->IsFrontFaceReg = 0xFFu;
    sh->NumTemps       = 8u;
    sh->MaxInReg       = 0u;
    sh->MaxOutReg      = 0u;
    memset(sh->InterpMode, 0, sizeof(sh->InterpMode));

    if (pSigs) {
        if (pSigs->pInputSignature && pSigs->NumInputSignatureEntries <= 64u) {
            for (uint32_t i = 0; i < pSigs->NumInputSignatureEntries; i++) {
                uint32_t sv  = pSigs->pInputSignature[i].SystemValue;
                uint32_t reg = pSigs->pInputSignature[i].Register;
                if (reg < HTN11_MAX_REGS) {
                    if (reg + 1u > sh->MaxInReg) sh->MaxInReg = reg + 1u;
                    if (sv == 1u && sh->Stage == 0u) sh->PosReg = reg;
                    if (sv == 6u && sh->Stage == 1u) sh->VertIdReg = reg;
                    if (sv == 8u && sh->Stage == 1u) sh->InstIdReg = reg;
                    if (sv == 9u && sh->Stage == 0u) sh->IsFrontFaceReg = reg;
                }
            }
        }
        if (pSigs->pOutputSignature && pSigs->NumOutputSignatureEntries <= 64u) {
            for (uint32_t i = 0; i < pSigs->NumOutputSignatureEntries; i++) {
                uint32_t sv  = pSigs->pOutputSignature[i].SystemValue;
                uint32_t reg = pSigs->pOutputSignature[i].Register;
                if (reg < HTN11_MAX_REGS) {
                    if (reg + 1u > sh->MaxOutReg) sh->MaxOutReg = reg + 1u;
                    if (sv == 1u && sh->Stage == 1u) sh->PosReg = reg;
                }
            }
        }
    }

    IR_BUILD_CTX ctx;
    memset(&ctx, 0, sizeof(ctx));
    CF_ENTRY cfStack[32];
    uint32_t cfDepth = 0u;
    CF_FIXUP fixups[256];
    uint32_t nFixups = 0u;

    uint32_t pc = 2u;
    uint32_t firstExec = totalDw;
    while (pc < totalDw) {
        uint32_t tok = sh->Code[pc];
        uint32_t op  = tok & 0x7FFu;
        uint32_t len = (tok >> 24) & 0x7Fu;
        if (op == SM4_OP_CUSTOMDATA) {
            if (pc + 1u >= totalDw) break;
            len = sh->Code[pc + 1u];
            uint32_t ctype = (tok >> 11) & 0x1FFFFFu;
            if (ctype == 3u && len >= 2u && pc + len <= totalDw) {
                uint32_t nFlt = len - 2u;
                uint32_t nVec = (nFlt + 3u) / 4u;
                if (nVec > 0u && nVec <= HTN11_MAX_ICB_VECS) {
                    sh->IcbData = (float *)calloc((size_t)nVec * 4u, sizeof(float));
                    if (sh->IcbData) {
                        memcpy(sh->IcbData, &sh->Code[pc + 2u], (size_t)nFlt * sizeof(uint32_t));
                        sh->IcbVecCount = nVec;
                    }
                }
            }
            if (len < 2u) break;
            pc += len;
            continue;
        }
        if (len == 0u || pc + len > totalDw) break;
        uint32_t nextPc = pc + len;

        if (op == SM4_OP_DCL_TEMPS && len >= 2u) {
            uint32_t nt = sh->Code[pc + 1u];
            if (nt > HTN11_MAX_TEMPS) nt = HTN11_MAX_TEMPS;
            sh->NumTemps = nt;
            pc = nextPc;
            continue;
        } else if (op == SM4_OP_DCL_INPUT_PS || op == SM4_OP_DCL_INPUT_PS_SIV || op == SM4_OP_DCL_INPUT_PS_SGV) {
            uint32_t interp = (tok >> 11) & 0xFu;
            if (len >= 3u) {
                uint32_t reg = sh->Code[pc + 2u];
                if (reg < HTN11_MAX_REGS) {
                    if (reg + 1u > sh->MaxInReg) sh->MaxInReg = reg + 1u;
                    if (interp == 1u) sh->InterpMode[reg] = 1u;
                    else if (interp == 4u || interp == 5u || interp == 7u) sh->InterpMode[reg] = 2u;
                    if (op == SM4_OP_DCL_INPUT_PS_SIV && len >= 4u && (sh->Code[pc + 3u] & 0xFFFFu) == 1u) {
                        sh->PosReg = reg;
                    } else if (op == SM4_OP_DCL_INPUT_PS_SGV && len >= 4u && (sh->Code[pc + 3u] & 0xFFFFu) == 9u) {
                        sh->IsFrontFaceReg = reg;
                    }
                }
            }
            pc = nextPc;
            continue;
        } else if (op == SM4_OP_DCL_INPUT_SGV && len >= 4u) {
            uint32_t reg = sh->Code[pc + 2u];
            uint32_t sv  = sh->Code[pc + 3u] & 0xFFFFu;
            if (reg < HTN11_MAX_REGS) {
                if (reg + 1u > sh->MaxInReg) sh->MaxInReg = reg + 1u;
                if (sv == 6u) sh->VertIdReg = reg;
                if (sv == 8u) sh->InstIdReg = reg;
            }
            pc = nextPc;
            continue;
        } else if (op == SM4_OP_DCL_OUTPUT_SIV && len >= 4u) {
            uint32_t reg = sh->Code[pc + 2u];
            if (reg < HTN11_MAX_REGS) {
                if (reg + 1u > sh->MaxOutReg) sh->MaxOutReg = reg + 1u;
                if ((sh->Code[pc + 3u] & 0xFFFFu) == 1u) sh->PosReg = reg;
            }
            pc = nextPc;
            continue;
        } else if (op == SM4_OP_DCL_OUTPUT && len >= 3u) {
            uint32_t reg = sh->Code[pc + 2u];
            if (reg < HTN11_MAX_REGS && reg + 1u > sh->MaxOutReg) sh->MaxOutReg = reg + 1u;
            pc = nextPc;
            continue;
        } else if (op == SM4_OP_DCL_INPUT && len >= 3u) {
            uint32_t reg = sh->Code[pc + 2u];
            if (reg < HTN11_MAX_REGS && reg + 1u > sh->MaxInReg) sh->MaxInReg = reg + 1u;
            pc = nextPc;
            continue;
        } else if ((op >= SM4_OP_DCL_RESOURCE && op <= SM4_OP_DCL_GLOBAL_FLAGS) ||
                   op == SM5_OP_DCL_RES_STRUCTURED) {
            pc = nextPc;
            continue;
        }

        if (firstExec == totalDw) firstExec = pc;

        /* Append decoded IR instruction */
        if (ctx.nInsns >= ctx.capInsns) {
            uint32_t newCap = ctx.capInsns ? (ctx.capInsns * 2u) : 64u;
            HTN11_INSN *p = (HTN11_INSN *)realloc(ctx.insns, (size_t)newCap * sizeof(HTN11_INSN));
            if (!p) break;
            ctx.insns = p;
            ctx.capInsns = newCap;
        }
        uint32_t insnIdx = ctx.nInsns++;
        HTN11_INSN *ins = &ctx.insns[insnIdx];
        memset(ins, 0, sizeof(*ins));
        ins->op      = (uint16_t)op;
        ins->sat     = (uint8_t)((tok >> 13) & 1u);
        ins->testNz  = (uint8_t)((tok >> 18) & 1u);
        ins->retType = (uint8_t)((tok >> 11) & 0x3u);

        uint32_t pos = pc + 1u;
        uint32_t ext = (tok >> 31) & 1u;
        while (ext && pos < nextPc) {
            uint32_t et = sh->Code[pos++];
            if ((et & 0x3Fu) == 1u) {
                int32_t ou = (int32_t)((et >> 9) & 0xFu);
                int32_t ov = (int32_t)((et >> 13) & 0xFu);
                if (ou & 8) ou -= 16;
                if (ov & 8) ov -= 16;
                ins->texOffU = (int8_t)ou;
                ins->texOffV = (int8_t)ov;
            }
            ext = (et >> 31) & 1u;
        }

        switch (op) {
        case SM4_OP_RETC:
        case SM4_OP_DISCARD:
        case SM4_OP_IF:
        case SM4_OP_BREAKC:
        case SM4_OP_CONTINUEC:
            pos = DecodeOperandRaw(&ctx, sh->Code, pos, nextPc, &ins->src[0]);
            break;

        case SM4_OP_MOV:
        case SM4_OP_FRC:
        case SM4_OP_ROUND_NE:
        case SM4_OP_ROUND_NI:
        case SM4_OP_ROUND_PI:
        case SM4_OP_ROUND_Z:
        case SM4_OP_SQRT:
        case SM4_OP_RSQ:
        case SM5_OP_RCP:
        case SM4_OP_EXP:
        case SM4_OP_LOG:
        case SM4_OP_FTOI:
        case SM4_OP_FTOU:
        case SM4_OP_ITOF:
        case SM4_OP_UTOF:
        case SM5_OP_F16TOF32:
        case SM5_OP_F32TOF16:
        case SM4_OP_NOT:
        case SM4_OP_INEG:
        case SM4_OP_DERIV_RTX:
        case SM4_OP_DERIV_RTY:
        case SM5_OP_DERIV_RTX_COARSE:
        case SM5_OP_DERIV_RTX_FINE:
        case SM5_OP_DERIV_RTY_COARSE:
        case SM5_OP_DERIV_RTY_FINE:
        case SM5_OP_COUNTBITS:
        case SM5_OP_BFREV:
        case SM5_OP_FIRSTBIT_HI:
        case SM5_OP_FIRSTBIT_LO:
        case SM5_OP_FIRSTBIT_SHI:
            pos = DecodeOperandRaw(&ctx, sh->Code, pos, nextPc, &ins->dst);
            pos = DecodeOperandRaw(&ctx, sh->Code, pos, nextPc, &ins->src[0]);
            break;

        case SM4_OP_SINCOS:
            pos = DecodeOperandRaw(&ctx, sh->Code, pos, nextPc, &ins->dst);
            pos = DecodeOperandRaw(&ctx, sh->Code, pos, nextPc, &ins->dst2);
            pos = DecodeOperandRaw(&ctx, sh->Code, pos, nextPc, &ins->src[0]);
            break;

        case SM4_OP_ADD:
        case SM4_OP_MUL:
        case SM4_OP_DIV:
        case SM4_OP_DP2:
        case SM4_OP_DP3:
        case SM4_OP_DP4:
        case SM4_OP_MIN:
        case SM4_OP_MAX:
        case SM4_OP_EQ:
        case SM4_OP_NE:
        case SM4_OP_LT:
        case SM4_OP_GE:
        case SM4_OP_AND:
        case SM4_OP_OR:
        case SM4_OP_XOR:
        case SM4_OP_IADD:
        case SM4_OP_ISHL:
        case SM4_OP_ISHR:
        case SM4_OP_USHR:
        case SM4_OP_IEQ:
        case SM4_OP_INE:
        case SM4_OP_IGE:
        case SM4_OP_ILT:
        case SM4_OP_UGE:
        case SM4_OP_ULT:
        case SM4_OP_IMAX:
        case SM4_OP_IMIN:
        case SM4_OP_UMAX:
        case SM4_OP_UMIN:
        case SM4_OP_LD:
        case SM4_OP_LD_MS:
        case SM4_OP_RESINFO:
            pos = DecodeOperandRaw(&ctx, sh->Code, pos, nextPc, &ins->dst);
            pos = DecodeOperandRaw(&ctx, sh->Code, pos, nextPc, &ins->src[0]);
            pos = DecodeOperandRaw(&ctx, sh->Code, pos, nextPc, &ins->src[1]);
            break;

        case SM4_OP_IMUL:
        case SM4_OP_UMUL:
        case SM4_OP_UDIV:
            pos = DecodeOperandRaw(&ctx, sh->Code, pos, nextPc, &ins->dst);
            pos = DecodeOperandRaw(&ctx, sh->Code, pos, nextPc, &ins->dst2);
            pos = DecodeOperandRaw(&ctx, sh->Code, pos, nextPc, &ins->src[0]);
            pos = DecodeOperandRaw(&ctx, sh->Code, pos, nextPc, &ins->src[1]);
            break;

        case SM4_OP_MOVC:
        case SM4_OP_MAD:
        case SM4_OP_IMAD:
        case SM4_OP_UMAD:
        case SM4_OP_SAMPLE:
        case SM4_OP_SAMPLE_L:
        case SM4_OP_SAMPLE_B:
        case SM4_OP_SAMPLE_D:
        case SM5_OP_LD_STRUCTURED:
        case SM5_OP_UBFE:
        case SM5_OP_IBFE:
            pos = DecodeOperandRaw(&ctx, sh->Code, pos, nextPc, &ins->dst);
            pos = DecodeOperandRaw(&ctx, sh->Code, pos, nextPc, &ins->src[0]);
            pos = DecodeOperandRaw(&ctx, sh->Code, pos, nextPc, &ins->src[1]);
            pos = DecodeOperandRaw(&ctx, sh->Code, pos, nextPc, &ins->src[2]);
            if (op == SM4_OP_SAMPLE_L && pos < nextPc) {
                pos = DecodeOperandRaw(&ctx, sh->Code, pos, nextPc, &ins->dst2);
            }
            break;

        case SM5_OP_BFI:
            pos = DecodeOperandRaw(&ctx, sh->Code, pos, nextPc, &ins->dst);
            pos = DecodeOperandRaw(&ctx, sh->Code, pos, nextPc, &ins->src[0]);
            pos = DecodeOperandRaw(&ctx, sh->Code, pos, nextPc, &ins->src[1]);
            pos = DecodeOperandRaw(&ctx, sh->Code, pos, nextPc, &ins->src[2]);
            pos = DecodeOperandRaw(&ctx, sh->Code, pos, nextPc, &ins->dst2);
            break;

        default:
            break;
        }

        /* Patch structured control-flow targets (nested IF / LOOP / BREAK / CONTINUE) */
        if (op == SM4_OP_IF && cfDepth < 32u) {
            cfStack[cfDepth].type     = CF_IF;
            cfStack[cfDepth].openInsn = insnIdx;
            cfStack[cfDepth].elseInsn = 0xFFFFFFFFu;
            cfDepth++;
        } else if (op == SM4_OP_ELSE && cfDepth > 0u && cfStack[cfDepth - 1u].type == CF_IF) {
            uint32_t ifIdx = cfStack[cfDepth - 1u].openInsn;
            ctx.insns[ifIdx].jumpTarget = (uint16_t)(insnIdx + 1u);
            cfStack[cfDepth - 1u].elseInsn = insnIdx;
        } else if (op == SM4_OP_ENDIF && cfDepth > 0u && cfStack[cfDepth - 1u].type == CF_IF) {
            CF_ENTRY e = cfStack[--cfDepth];
            uint16_t tgt = (uint16_t)(insnIdx + 1u);
            if (e.elseInsn != 0xFFFFFFFFu) {
                ctx.insns[e.elseInsn].jumpTarget = tgt;
            } else {
                ctx.insns[e.openInsn].jumpTarget = tgt;
            }
        } else if (op == SM4_OP_LOOP && cfDepth < 32u) {
            cfStack[cfDepth].type     = CF_LOOP;
            cfStack[cfDepth].openInsn = insnIdx;
            cfStack[cfDepth].elseInsn = 0xFFFFFFFFu;
            cfDepth++;
        } else if (op == SM4_OP_SWITCH && cfDepth < 32u) {
            cfStack[cfDepth].type     = CF_SWITCH;
            cfStack[cfDepth].openInsn = insnIdx;
            cfStack[cfDepth].elseInsn = 0xFFFFFFFFu;
            cfDepth++;
        } else if ((op == SM4_OP_BREAK || op == SM4_OP_BREAKC) && nFixups < 256u) {
            for (int32_t d = (int32_t)cfDepth - 1; d >= 0; d--) {
                if (cfStack[d].type == CF_LOOP || cfStack[d].type == CF_SWITCH) {
                    fixups[nFixups].insnIdx = insnIdx;
                    fixups[nFixups].depth   = (uint32_t)d;
                    fixups[nFixups].kind    = 1u;
                    nFixups++;
                    break;
                }
            }
        } else if ((op == SM4_OP_CONTINUE || op == SM4_OP_CONTINUEC) && nFixups < 256u) {
            for (int32_t d = (int32_t)cfDepth - 1; d >= 0; d--) {
                if (cfStack[d].type == CF_LOOP) {
                    fixups[nFixups].insnIdx = insnIdx;
                    fixups[nFixups].depth   = (uint32_t)d;
                    fixups[nFixups].kind    = 2u;
                    nFixups++;
                    break;
                }
            }
        } else if ((op == SM4_OP_ENDLOOP || op == SM4_OP_ENDSWITCH) && cfDepth > 0u) {
            uint32_t d = --cfDepth;
            CF_ENTRY e = cfStack[d];
            uint16_t loopStart = (uint16_t)(e.openInsn + 1u);
            uint16_t afterEnd  = (uint16_t)(insnIdx + 1u);
            if (op == SM4_OP_ENDLOOP) {
                ctx.insns[insnIdx].jumpTarget = loopStart;
            } else {
                ctx.insns[e.openInsn].jumpTarget = afterEnd;
            }
            for (uint32_t f = 0; f < nFixups; f++) {
                if (fixups[f].depth == d) {
                    ctx.insns[fixups[f].insnIdx].jumpTarget = (fixups[f].kind == 1u) ? afterEnd : loopStart;
                    fixups[f].depth = 0xFFFFFFFFu;
                }
            }
        }

        pc = nextPc;
    }

    sh->StartPc = (firstExec < totalDw) ? firstExec : 2u;
    if (sh->Stage == 1u && sh->PosReg == 0xFFu) sh->PosReg = 0u;
    if (sh->MaxOutReg == 0u) sh->MaxOutReg = 4u;

    sh->Insns    = ctx.insns;
    sh->NumInsns = ctx.nInsns;
    sh->Imms     = ctx.imms;
    sh->NumImms  = ctx.nImms;

    if (sh->Stage == 0u && ctx.insns && ctx.nInsns > 0u) {
        ClassifyFastPathPS(sh, ctx.insns, ctx.nInsns, ctx.imms);

        /* Static uniformity analysis (2 passes for loops) to enable native ARM64 NEON JIT
         * for DWM's separable Gaussian blur, bicubic resampling, and uniform-CF shaders! */
        uint8_t uniT[32][4];
        memset(uniT, 1, sizeof(uniT));
        for (int pass = 0; pass < 2; pass++) {
            uint8_t cfDivStack[32];
            uint32_t cfD = 0u, divDepth = 0u;
            for (uint32_t k = 0u; k < ctx.nInsns; k++) {
                const HTN11_INSN *in = &ctx.insns[k];
                if (in->op == SM4_OP_IF) {
                    const HTN11_OPND *c = &in->src[0];
                    int cUni = 1;
                    if (c->type == SM4_OPERAND_INPUT || c->type == SM4_OPERAND_INDEXABLE_TEMP) cUni = 0;
                    else if (c->type == SM4_OPERAND_TEMP) {
                        uint32_t ch = (c->flags & HTN11_OPND_IDSWZ) ? 0u : (c->swz[0] & 3u);
                        if (c->idx0 >= 32u || !uniT[c->idx0][ch]) cUni = 0;
                    }
                    if ((c->flags & HTN11_OPND_REL1) &&
                        (c->relType != SM4_OPERAND_TEMP || c->relReg >= 32u || !uniT[c->relReg][c->relComp & 3u])) {
                        cUni = 0;
                    }
                    uint8_t isDiv = cUni ? 0u : 1u;
                    if (cfD < 32u) cfDivStack[cfD++] = isDiv;
                    if (isDiv) divDepth++;
                    continue;
                } else if (in->op == SM4_OP_ENDIF) {
                    if (cfD > 0u && cfDivStack[--cfD]) divDepth--;
                    continue;
                }
                int hasDst1 = (in->dst.type == SM4_OPERAND_TEMP && in->dst.idx0 < 32u);
                int hasDst2 = ((in->op == SM4_OP_SINCOS || in->op == SM4_OP_IMUL ||
                                in->op == SM4_OP_UMUL || in->op == SM4_OP_UDIV) &&
                               in->dst2.type == SM4_OPERAND_TEMP && in->dst2.idx0 < 32u);
                if (!hasDst1 && !hasDst2) continue;
                int opAlwaysDiv = (in->op == SM4_OP_SAMPLE || in->op == SM4_OP_SAMPLE_L ||
                                   in->op == SM4_OP_SAMPLE_B || in->op == SM4_OP_SAMPLE_D ||
                                   in->op == SM4_OP_LD || in->op == SM4_OP_LD_MS ||
                                   in->op == SM4_OP_DERIV_RTX || in->op == SM4_OP_DERIV_RTY ||
                                   in->op == SM5_OP_DERIV_RTX_COARSE || in->op == SM5_OP_DERIV_RTX_FINE ||
                                   in->op == SM5_OP_DERIV_RTY_COARSE || in->op == SM5_OP_DERIV_RTY_FINE);
                int isDot = (in->op == SM4_OP_DP2 || in->op == SM4_OP_DP3 || in->op == SM4_OP_DP4);
                int nSrc = 0;
                if (in->op == SM4_OP_MOV || in->op == SM4_OP_FRC || in->op == SM4_OP_SQRT ||
                    in->op == SM4_OP_RSQ || in->op == SM5_OP_RCP || in->op == SM4_OP_EXP ||
                    in->op == SM4_OP_LOG || in->op == SM4_OP_SINCOS || in->op == SM4_OP_FTOI ||
                    in->op == SM4_OP_FTOU || in->op == SM4_OP_ITOF || in->op == SM4_OP_UTOF ||
                    in->op == SM4_OP_NOT || in->op == SM4_OP_INEG || in->op == SM5_OP_COUNTBITS ||
                    in->op == SM4_OP_ROUND_NE ||
                    in->op == SM4_OP_ROUND_NI || in->op == SM4_OP_ROUND_PI || in->op == SM4_OP_ROUND_Z) nSrc = 1;
                else if (in->op == SM4_OP_MAD || in->op == SM4_OP_MOVC ||
                         in->op == SM4_OP_IMAD || in->op == SM4_OP_UMAD) nSrc = 3;
                else if (in->op == SM4_OP_RESINFO) nSrc = 1;
                else if (!opAlwaysDiv) nSrc = 2;

                int dotUni = 1;
                if (isDot && !divDepth) {
                    int nT = (in->op == SM4_OP_DP2) ? 2 : ((in->op == SM4_OP_DP3) ? 3 : 4);
                    for (int s = 0; s < 2 && dotUni; s++) {
                        const HTN11_OPND *so = &in->src[s];
                        if (so->type == SM4_OPERAND_INPUT || so->type == SM4_OPERAND_INDEXABLE_TEMP) dotUni = 0;
                        else if (so->type == SM4_OPERAND_TEMP) {
                            for (int t = 0; t < nT; t++) {
                                uint32_t sc = (so->flags & HTN11_OPND_IDSWZ) ? (uint32_t)t : (so->swz[t] & 3u);
                                if (so->idx0 >= 32u || !uniT[so->idx0][sc]) dotUni = 0;
                            }
                        } else if ((so->flags & HTN11_OPND_REL1) &&
                                   (so->relType != SM4_OPERAND_TEMP || so->relReg >= 32u || !uniT[so->relReg][so->relComp & 3u])) {
                            dotUni = 0;
                        }
                    }
                }
                uint32_t chkMask = (hasDst1 ? in->dst.mask : 0u) | (hasDst2 ? in->dst2.mask : 0u);
                for (int ch = 0; ch < 4; ch++) {
                    if (!(chkMask & (1u << ch))) continue;
                    int u = (divDepth == 0u && !opAlwaysDiv) ? 1 : 0;
                    if (isDot) {
                        u = (divDepth == 0u) ? dotUni : 0;
                    } else if (u) {
                        for (int s = 0; s < nSrc && u; s++) {
                            const HTN11_OPND *so = &in->src[s];
                            if (so->type == SM4_OPERAND_INPUT || so->type == SM4_OPERAND_INDEXABLE_TEMP) u = 0;
                            else if (so->type == SM4_OPERAND_TEMP) {
                                uint32_t sc = (so->flags & HTN11_OPND_IDSWZ) ? (uint32_t)ch : (so->swz[ch] & 3u);
                                if (so->idx0 >= 32u || !uniT[so->idx0][sc]) u = 0;
                            } else if ((so->flags & HTN11_OPND_REL1) &&
                                       (so->relType != SM4_OPERAND_TEMP || so->relReg >= 32u || !uniT[so->relReg][so->relComp & 3u])) {
                                u = 0;
                            }
                        }
                    }
                    if (!u) {
                        if (hasDst1 && (in->dst.mask & (1u << ch)))  uniT[in->dst.idx0][ch] = 0u;
                        if (hasDst2 && (in->dst2.mask & (1u << ch))) uniT[in->dst2.idx0][ch] = 0u;
                    }
                }
            }
        }

        /* Classify branchless SoA VM eligibility & expanded native ARM64 NEON JIT eligibility
         * (including predicated 4-lane divergent IF/ELSE/ENDIF up to nesting depth 2). */
        int bl = (sh->NumTemps <= 32u && ctx.nInsns <= 1024u) ? 1 : 0;
        int canJit = bl;
        uint8_t jitFlags = 0u;
        uint8_t divIfFlags[1024];
        uint8_t chkIfStack[32];
        uint32_t chkIfDepth = 0u, chkDivDepth = 0u;
        if (canJit && ctx.nInsns > 0u) memset(divIfFlags, 0, ctx.nInsns);
        for (uint32_t k = 0; k < ctx.nInsns && (bl || canJit); k++) {
            const HTN11_INSN *in = &ctx.insns[k];
            int isIntOp = 0;
            int jitOnly = 0;
            int nSrcChk = 3;
            switch (in->op) {
            case SM4_OP_RET:
                if (chkDivDepth > 0u) canJit = 0;
                nSrcChk = 0;
                break;
            case SM4_OP_NOP: case SM4_OP_MOV: case SM4_OP_MOVC:
            case SM4_OP_ADD: case SM4_OP_MUL: case SM4_OP_MAD: case SM4_OP_DIV:
            case SM4_OP_DP2: case SM4_OP_DP3: case SM4_OP_DP4:
            case SM4_OP_MIN: case SM4_OP_MAX:
            case SM4_OP_EQ:  case SM4_OP_NE:  case SM4_OP_LT:  case SM4_OP_GE:
            case SM4_OP_FRC: case SM4_OP_ROUND_NE: case SM4_OP_ROUND_NI:
            case SM4_OP_ROUND_PI: case SM4_OP_ROUND_Z:
            case SM4_OP_SQRT: case SM4_OP_RSQ: case SM5_OP_RCP:
            case SM4_OP_EXP:  case SM4_OP_LOG:
            case SM4_OP_FTOI:
            case SM4_OP_SAMPLE: case SM4_OP_SAMPLE_L: case SM4_OP_SAMPLE_B: case SM4_OP_SAMPLE_D:
            case SM4_OP_DERIV_RTX: case SM4_OP_DERIV_RTY:
            case SM5_OP_DERIV_RTX_COARSE: case SM5_OP_DERIV_RTX_FINE:
            case SM5_OP_DERIV_RTY_COARSE: case SM5_OP_DERIV_RTY_FINE:
                break;
            case SM4_OP_AND: case SM4_OP_OR: case SM4_OP_XOR: case SM4_OP_NOT:
            case SM4_OP_IADD: case SM4_OP_ITOF: case SM4_OP_UTOF:
                isIntOp = 1;
                break;
            case SM4_OP_IGE: case SM4_OP_ILT: case SM4_OP_IEQ: case SM4_OP_INE:
            case SM4_OP_UGE: case SM4_OP_ULT:
            case SM4_OP_IMAX: case SM4_OP_IMIN: case SM4_OP_UMAX: case SM4_OP_UMIN:
            case SM4_OP_IMAD: case SM4_OP_UMAD:
            case SM4_OP_ISHL: case SM4_OP_ISHR: case SM4_OP_USHR:
            case SM4_OP_INEG:
            case SM5_OP_COUNTBITS:
                isIntOp = 1;
                jitOnly = 1;
                break;
            case SM4_OP_FTOU:
            case SM4_OP_LD:
            case SM4_OP_LD_MS:
            case SM4_OP_RESINFO:
                jitOnly = 1;
                break;
            case SM4_OP_SINCOS:
                jitOnly = 1;
                nSrcChk = 1;
                if ((in->dst2.type == SM4_OPERAND_OUTPUT && in->dst2.idx0 >= 2u) ||
                    (in->dst2.flags & (HTN11_OPND_REL0 | HTN11_OPND_REL1)) ||
                    in->dst2.type == SM4_OPERAND_INDEXABLE_TEMP) {
                    canJit = 0;
                }
                break;
            case SM4_OP_DISCARD:
                jitOnly = 1;
                jitFlags |= 2u;
                nSrcChk = 1;
                break;
            case SM4_OP_LOOP: case SM4_OP_ENDLOOP:
            case SM4_OP_BREAK: case SM4_OP_CONTINUE:
                jitOnly = 1;
                jitFlags |= 1u;
                nSrcChk = 0;
                if (chkDivDepth > 0u) canJit = 0;
                break;
            case SM4_OP_ELSE:
                jitOnly = 1;
                jitFlags |= 1u;
                nSrcChk = 0;
                if (chkIfDepth == 0u) canJit = 0;
                break;
            case SM4_OP_ENDIF:
                jitOnly = 1;
                jitFlags |= 1u;
                nSrcChk = 0;
                if (chkIfDepth == 0u) canJit = 0;
                else if (chkIfStack[--chkIfDepth]) chkDivDepth--;
                break;
            case SM4_OP_IF: case SM4_OP_BREAKC: case SM4_OP_CONTINUEC: case SM4_OP_RETC: {
                jitOnly = 1;
                jitFlags |= 1u;
                nSrcChk = 1;
                const HTN11_OPND *c = &in->src[0];
                int cUni = 1;
                if (c->type == SM4_OPERAND_INPUT || c->type == SM4_OPERAND_INDEXABLE_TEMP) cUni = 0;
                else if (c->type == SM4_OPERAND_TEMP) {
                    uint32_t ch = (c->flags & HTN11_OPND_IDSWZ) ? 0u : (c->swz[0] & 3u);
                    if (c->idx0 >= 32u || !uniT[c->idx0][ch]) cUni = 0;
                }
                if ((c->flags & HTN11_OPND_REL1) &&
                    (c->relType != SM4_OPERAND_TEMP || c->relReg >= 32u || !uniT[c->relReg][c->relComp & 3u])) {
                    cUni = 0;
                }
                if (in->op == SM4_OP_IF) {
                    if (chkIfDepth >= 32u) {
                        canJit = 0;
                    } else if (cUni) {
                        chkIfStack[chkIfDepth++] = 0u;
                    } else if (chkDivDepth < 2u) {
                        chkIfStack[chkIfDepth++] = 1u;
                        chkDivDepth++;
                        divIfFlags[k] = 1u;
                        jitFlags |= 8u;
                    } else {
                        canJit = 0;
                    }
                } else if (!cUni || chkDivDepth > 0u) {
                    canJit = 0;
                }
                break;
            }
            default:
                bl = 0;
                canJit = 0;
                break;
            }
            if (jitOnly) bl = 0;
            if (in->dst.type == SM4_OPERAND_OUTPUT && in->dst.idx0 >= 2u) { bl = 0; canJit = 0; }
            if ((in->dst.flags & (HTN11_OPND_REL0 | HTN11_OPND_REL1)) ||
                in->dst.type == SM4_OPERAND_INDEXABLE_TEMP) { bl = 0; canJit = 0; }
            for (int s = 0; s < nSrcChk && (bl || canJit); s++) {
                const HTN11_OPND *so = &in->src[s];
                if (so->type == SM4_OPERAND_INDEXABLE_TEMP || (so->flags & HTN11_OPND_REL0)) {
                    bl = 0; canJit = 0;
                } else if (so->flags & HTN11_OPND_REL1) {
                    bl = 0;
                    jitFlags |= 4u;
                    if (so->type != SM4_OPERAND_CONSTANT_BUFFER || so->idx0 >= 14u ||
                        so->relType != SM4_OPERAND_TEMP || so->relReg >= 32u) {
                        canJit = 0;
                    } else if (!uniT[so->relReg][so->relComp & 3u]) {
                        ((HTN11_OPND *)so)->flags |= HTN11_OPND_REL1_DIV;
                    }
                }
                if (isIntOp && (so->flags & HTN11_OPND_NEG)) bl = 0;
            }
        }
        if (chkIfDepth != 0u) canJit = 0;
        sh->IsBranchless = (uint8_t)bl;
        sh->JitFlags     = canJit ? jitFlags : 0u;
#if defined(__aarch64__) && defined(__ARM_NEON) && defined(_WIN32)
        /* Always JIT-compile JIT-compatible pixel shaders, including FastPath != 0 shaders,
         * so any runtime FastPath fallback (e.g. tint/const/bounds) executes on ARM64 NEON JIT
         * instead of falling back to the slow C bytecode interpreter. */
        if (canJit) {
            Htn11JitCompilePS4(sh, (jitFlags & 8u) ? divIfFlags : NULL);
        }
#endif
    }
}

/* =========================================================================
 * Texture Sampling & Surface Read/Write Helpers
 * ========================================================================= */
static uint32_t FormatElemBytes(uint32_t fmt)
{
    switch (fmt) {
    case 1u: case 2u: case 3u: case 4u:
        return 16u;
    case 5u: case 6u: case 7u: case 8u:
        return 12u;
    case 9u: case 10u: case 11u: case 12u: case 13u: case 14u:
    case 15u: case 16u: case 17u: case 18u:
        return 8u;
    case 48u: case 49u: case 50u: case 51u: case 52u:
    case 53u: case 54u: case 55u: case 56u: case 57u: case 58u: case 59u:
    case 85u: case 86u: case 115u:
        return 2u;
    case 60u: case 61u: case 62u: case 63u: case 64u: case 65u:
        return 1u;
    default:
        return 4u;
    }
}

static void DecodePixelFormat(
    const uint8_t *p, uint32_t fmt, uint32_t fallbackBpp, HTN11_VEC4 *out)
{
    out->f[0] = 0.0f; out->f[1] = 0.0f; out->f[2] = 0.0f; out->f[3] = 1.0f;
    switch (fmt) {
    case 87u: case 91u: { /* B8G8R8A8_UNORM / SRGB */
        uint32_t px;
        memcpy(&px, p, 4u);
        out->f[0] = (float)((px >> 16) & 0xFFu) * (1.0f / 255.0f);
        out->f[1] = (float)((px >> 8)  & 0xFFu) * (1.0f / 255.0f);
        out->f[2] = (float)( px        & 0xFFu) * (1.0f / 255.0f);
        out->f[3] = (float)((px >> 24) & 0xFFu) * (1.0f / 255.0f);
        break;
    }
    case 88u: case 93u: { /* B8G8R8X8_UNORM / SRGB */
        uint32_t px;
        memcpy(&px, p, 4u);
        out->f[0] = (float)((px >> 16) & 0xFFu) * (1.0f / 255.0f);
        out->f[1] = (float)((px >> 8)  & 0xFFu) * (1.0f / 255.0f);
        out->f[2] = (float)( px        & 0xFFu) * (1.0f / 255.0f);
        out->f[3] = 1.0f;
        break;
    }
    case 28u: case 29u: { /* R8G8B8A8_UNORM / SRGB */
        uint32_t px;
        memcpy(&px, p, 4u);
        out->f[0] = (float)( px        & 0xFFu) * (1.0f / 255.0f);
        out->f[1] = (float)((px >> 8)  & 0xFFu) * (1.0f / 255.0f);
        out->f[2] = (float)((px >> 16) & 0xFFu) * (1.0f / 255.0f);
        out->f[3] = (float)((px >> 24) & 0xFFu) * (1.0f / 255.0f);
        break;
    }
    case 30u:
        out->u[0] = p[0]; out->u[1] = p[1]; out->u[2] = p[2]; out->u[3] = p[3];
        break;
    case 32u: {
        const int8_t *sp = (const int8_t *)p;
        out->i[0] = sp[0]; out->i[1] = sp[1]; out->i[2] = sp[2]; out->i[3] = sp[3];
        break;
    }
    case 24u: {
        uint32_t px;
        memcpy(&px, p, 4u);
        out->f[0] = (float)( px        & 0x3FFu) * (1.0f / 1023.0f);
        out->f[1] = (float)((px >> 10) & 0x3FFu) * (1.0f / 1023.0f);
        out->f[2] = (float)((px >> 20) & 0x3FFu) * (1.0f / 1023.0f);
        out->f[3] = (float)((px >> 30) & 0x3u)   * (1.0f / 3.0f);
        break;
    }
    case 65u:
        out->f[0] = 0.0f; out->f[1] = 0.0f; out->f[2] = 0.0f;
        out->f[3] = (float)p[0] * (1.0f / 255.0f);
        break;
    case 61u:
        out->f[0] = (float)p[0] * (1.0f / 255.0f);
        out->f[1] = 0.0f; out->f[2] = 0.0f; out->f[3] = 1.0f;
        break;
    case 62u:
        out->u[0] = p[0]; out->u[1] = 0u; out->u[2] = 0u; out->u[3] = 0u;
        break;
    case 64u:
        out->i[0] = *(const int8_t *)p; out->u[1] = 0u; out->u[2] = 0u; out->u[3] = 0u;
        break;
    case 49u:
        out->f[0] = (float)p[0] * (1.0f / 255.0f);
        out->f[1] = (float)p[1] * (1.0f / 255.0f);
        out->f[2] = 0.0f; out->f[3] = 1.0f;
        break;
    case 50u:
        out->u[0] = p[0]; out->u[1] = p[1]; out->u[2] = 0u; out->u[3] = 0u;
        break;
    case 56u: {
        uint16_t v; memcpy(&v, p, 2u);
        out->f[0] = (float)v * (1.0f / 65535.0f);
        out->f[1] = 0.0f; out->f[2] = 0.0f; out->f[3] = 1.0f;
        break;
    }
    case 57u: {
        uint16_t v; memcpy(&v, p, 2u);
        out->u[0] = v; out->u[1] = 0u; out->u[2] = 0u; out->u[3] = 0u;
        break;
    }
    case 59u: {
        int16_t v; memcpy(&v, p, 2u);
        out->i[0] = v; out->u[1] = 0u; out->u[2] = 0u; out->u[3] = 0u;
        break;
    }
    case 54u: {
        uint16_t v; memcpy(&v, p, 2u);
        out->f[0] = HalfToFloat(v);
        out->f[1] = 0.0f; out->f[2] = 0.0f; out->f[3] = 1.0f;
        break;
    }
    case 41u:
        memcpy(&out->f[0], p, 4u);
        out->f[1] = 0.0f; out->f[2] = 0.0f; out->f[3] = 1.0f;
        break;
    case 42u: case 43u:
        memcpy(&out->u[0], p, 4u);
        out->u[1] = 0u; out->u[2] = 0u; out->u[3] = 0u;
        break;
    case 34u: {
        uint16_t v[2]; memcpy(v, p, 4u);
        out->f[0] = HalfToFloat(v[0]); out->f[1] = HalfToFloat(v[1]);
        out->f[2] = 0.0f; out->f[3] = 1.0f;
        break;
    }
    case 35u: {
        uint16_t v[2]; memcpy(v, p, 4u);
        out->f[0] = (float)v[0] * (1.0f / 65535.0f); out->f[1] = (float)v[1] * (1.0f / 65535.0f);
        out->f[2] = 0.0f; out->f[3] = 1.0f;
        break;
    }
    case 36u: {
        uint16_t v[2]; memcpy(v, p, 4u);
        out->u[0] = v[0]; out->u[1] = v[1]; out->u[2] = 0u; out->u[3] = 0u;
        break;
    }
    case 38u: {
        int16_t v[2]; memcpy(v, p, 4u);
        out->i[0] = v[0]; out->i[1] = v[1]; out->u[2] = 0u; out->u[3] = 0u;
        break;
    }
    case 16u:
        memcpy(out->f, p, 8u);
        out->f[2] = 0.0f; out->f[3] = 1.0f;
        break;
    case 17u: case 18u:
        memcpy(out->u, p, 8u);
        out->u[2] = 0u; out->u[3] = 1u;
        break;
    case 10u: {
        uint16_t v[4]; memcpy(v, p, 8u);
        for (int k = 0; k < 4; k++) out->f[k] = HalfToFloat(v[k]);
        break;
    }
    case 11u: {
        uint16_t v[4]; memcpy(v, p, 8u);
        for (int k = 0; k < 4; k++) out->f[k] = (float)v[k] * (1.0f / 65535.0f);
        break;
    }
    case 12u: {
        uint16_t v[4]; memcpy(v, p, 8u);
        for (int k = 0; k < 4; k++) out->u[k] = v[k];
        break;
    }
    case 14u: {
        int16_t v[4]; memcpy(v, p, 8u);
        for (int k = 0; k < 4; k++) out->i[k] = v[k];
        break;
    }
    case 2u:
        memcpy(out->f, p, 16u);
        break;
    case 3u: case 4u:
        memcpy(out->u, p, 16u);
        break;
    case 85u: {
        uint16_t px; memcpy(&px, p, 2u);
        out->f[0] = (float)((px >> 11) & 0x1Fu) * (1.0f / 31.0f);
        out->f[1] = (float)((px >> 5)  & 0x3Fu) * (1.0f / 63.0f);
        out->f[2] = (float)( px        & 0x1Fu) * (1.0f / 31.0f);
        out->f[3] = 1.0f;
        break;
    }
    default:
        if (fallbackBpp == 4u) {
            uint32_t px; memcpy(&px, p, 4u);
            out->f[0] = (float)((px >> 16) & 0xFFu) * (1.0f / 255.0f);
            out->f[1] = (float)((px >> 8)  & 0xFFu) * (1.0f / 255.0f);
            out->f[2] = (float)( px        & 0xFFu) * (1.0f / 255.0f);
            out->f[3] = (float)((px >> 24) & 0xFFu) * (1.0f / 255.0f);
        }
        break;
    }
}

static void ReadTexelSub(
    const HTN11_RESOURCE *tex, uint32_t mip, uint32_t slice,
    uint32_t viewFmt, int32_t x, int32_t y, HTN11_VEC4 *out)
{
    uint8_t *base = NULL;
    uint32_t w = 0u, h = 0u, pitch = 0u;
    if (!Htn11GetSubresourceSliceView(tex, mip, slice, viewFmt, &base, &w, &h, &pitch) || w == 0u || h == 0u) {
        out->f[0] = 0.0f; out->f[1] = 0.0f; out->f[2] = 0.0f; out->f[3] = 1.0f;
        return;
    }
    if (x < 0) x = 0;
    if (y < 0) y = 0;
    if ((uint32_t)x >= w) x = (int32_t)w - 1;
    if ((uint32_t)y >= h) y = (int32_t)h - 1;

    uint32_t fmt = viewFmt ? viewFmt : tex->Format;
    if (fmt == 87u || fmt == 91u) {
        uint32_t px = ((const uint32_t *)(base + (size_t)y * pitch))[x];
        out->f[0] = (float)((px >> 16) & 0xFFu) * (1.0f / 255.0f);
        out->f[1] = (float)((px >> 8)  & 0xFFu) * (1.0f / 255.0f);
        out->f[2] = (float)( px        & 0xFFu) * (1.0f / 255.0f);
        out->f[3] = (float)((px >> 24) & 0xFFu) * (1.0f / 255.0f);
        return;
    }
    if (fmt == 88u || fmt == 93u) {
        uint32_t px = ((const uint32_t *)(base + (size_t)y * pitch))[x];
        out->f[0] = (float)((px >> 16) & 0xFFu) * (1.0f / 255.0f);
        out->f[1] = (float)((px >> 8)  & 0xFFu) * (1.0f / 255.0f);
        out->f[2] = (float)( px        & 0xFFu) * (1.0f / 255.0f);
        out->f[3] = 1.0f;
        return;
    }
    uint32_t bpp = fmt ? FormatElemBytes(fmt) : (tex->Bpp ? tex->Bpp : 4u);
    const uint8_t *p = base + (size_t)y * pitch + (size_t)x * bpp;
    DecodePixelFormat(p, fmt, tex->Bpp, out);
}



static void ReadBufferElement(const HTN11_SRV *srv, int32_t elemIdx, HTN11_VEC4 *out)
{
    out->u[0] = 0u; out->u[1] = 0u; out->u[2] = 0u; out->u[3] = 0u;
    if (!srv || !srv->pRes || !srv->pRes->CpuPtr) return;
    if (elemIdx < 0) return;
    if (srv->NumElements > 0u && (uint32_t)elemIdx >= srv->NumElements) return;

    uint32_t fmt = srv->Format ? srv->Format : srv->pRes->Format;
    uint32_t stride = FormatElemBytes(fmt);
    if (stride == 0u) stride = 4u;
    uint64_t byteOff = ((uint64_t)srv->MostDetailedMip + (uint64_t)(uint32_t)elemIdx) * stride;
    if (byteOff + stride > srv->pRes->TotalSize) return;

    DecodePixelFormat((const uint8_t *)srv->pRes->CpuPtr + byteOff, fmt, stride, out);
}

static inline int32_t ApplyAddressMode(int32_t coord, int32_t dim, uint32_t mode)
{
    if (dim <= 1) return 0;
    if (mode == 1u) {
        int32_t r = coord % dim;
        return (r < 0) ? (r + dim) : r;
    } else if (mode == 2u) {
        int32_t p = dim * 2;
        int32_t r = coord % p;
        if (r < 0) r += p;
        return (r < dim) ? r : (p - 1 - r);
    }
    if (coord < 0) return 0;
    if (coord >= dim) return dim - 1;
    return coord;
}

static void SampleTex2DSub(
    const HTN11_RESOURCE *tex,
    uint32_t mip, uint32_t slice,
    uint32_t viewFmt,
    const HTN11_SAMPLER *samp,
    float u, float v,
    float out[4])
{
    out[0] = 0.0f; out[1] = 0.0f; out[2] = 0.0f; out[3] = 1.0f;
    uint8_t *subBase = NULL;
    uint32_t subW = 0u, subH = 0u, subPitch = 0u;
    if (!Htn11GetSubresourceSliceView(tex, mip, slice, viewFmt, &subBase, &subW, &subH, &subPitch) || subW == 0u || subH == 0u) return;

    uint32_t addrU = (samp && samp->Magic == HTN11_SAMPLER_MAGIC) ? samp->AddressU : 3u;
    uint32_t addrV = (samp && samp->Magic == HTN11_SAMPLER_MAGIC) ? samp->AddressV : 3u;
    int linear = (samp && samp->Magic == HTN11_SAMPLER_MAGIC) ? ((samp->Filter & 0x15u) != 0u) : 1;

    int32_t w = (int32_t)subW;
    int32_t h = (int32_t)subH;

    if (addrU == 4u && (u < 0.0f || u > 1.0f)) {
        memcpy(out, samp->BorderColor, 16u);
        return;
    }
    if (addrV == 4u && (v < 0.0f || v > 1.0f)) {
        memcpy(out, samp->BorderColor, 16u);
        return;
    }

    uint32_t fmt = viewFmt ? viewFmt : tex->Format;
    if (fmt == 87u || fmt == 91u || fmt == 88u || fmt == 93u || fmt == 28u || fmt == 29u) {
        int isRgba  = (fmt == 28u || fmt == 29u);
        int noAlpha = (fmt == 88u || fmt == 93u);
        const uint8_t *base = subBase;
        uint32_t pitch = subPitch;

        if (!linear) {
            int32_t ix = ApplyAddressMode(FastFloorF(u * (float)w), w, addrU);
            int32_t iy = ApplyAddressMode(FastFloorF(v * (float)h), h, addrV);
            uint32_t px = ((const uint32_t *)(base + (size_t)iy * pitch))[ix];
            if (isRgba) {
                out[0] = (float)( px        & 0xFFu) * (1.0f / 255.0f);
                out[1] = (float)((px >> 8)  & 0xFFu) * (1.0f / 255.0f);
                out[2] = (float)((px >> 16) & 0xFFu) * (1.0f / 255.0f);
                out[3] = (float)((px >> 24) & 0xFFu) * (1.0f / 255.0f);
            } else {
                out[0] = (float)((px >> 16) & 0xFFu) * (1.0f / 255.0f);
                out[1] = (float)((px >> 8)  & 0xFFu) * (1.0f / 255.0f);
                out[2] = (float)( px        & 0xFFu) * (1.0f / 255.0f);
                out[3] = noAlpha ? 1.0f : ((float)((px >> 24) & 0xFFu) * (1.0f / 255.0f));
            }
            return;
        }

        float fx = u * (float)w - 0.5f;
        float fy = v * (float)h - 0.5f;
        int32_t x0 = FastFloorF(fx);
        int32_t y0 = FastFloorF(fy);
        float wx = fx - (float)x0;
        float wy = fy - (float)y0;
        int32_t ix0, ix1, iy0, iy1;
        if ((uint32_t)x0 < (uint32_t)(w - 1) && (uint32_t)y0 < (uint32_t)(h - 1)) {
            ix0 = x0; ix1 = x0 + 1;
            iy0 = y0; iy1 = y0 + 1;
        } else if (addrU >= 3u && addrV >= 3u) {
            ix0 = (x0 < 0) ? 0 : ((x0 >= w) ? (w - 1) : x0);
            ix1 = (x0 + 1 < 0) ? 0 : ((x0 + 1 >= w) ? (w - 1) : (x0 + 1));
            iy0 = (y0 < 0) ? 0 : ((y0 >= h) ? (h - 1) : y0);
            iy1 = (y0 + 1 < 0) ? 0 : ((y0 + 1 >= h) ? (h - 1) : (y0 + 1));
        } else {
            ix0 = ApplyAddressMode(x0, w, addrU);
            ix1 = ApplyAddressMode(x0 + 1, w, addrU);
            iy0 = ApplyAddressMode(y0, h, addrV);
            iy1 = ApplyAddressMode(y0 + 1, h, addrV);
        }

        const uint32_t *r0 = (const uint32_t *)(base + (size_t)iy0 * pitch);
        const uint32_t *r1 = (const uint32_t *)(base + (size_t)iy1 * pitch);
        uint32_t p00 = r0[ix0], p10 = r0[ix1], p01 = r1[ix0], p11 = r1[ix1];

        if ((p00 == p10 && p00 == p01 && p00 == p11) || (wx == 0.0f && wy == 0.0f)) {
            if (isRgba) {
                out[0] = (float)( p00        & 0xFFu) * (1.0f / 255.0f);
                out[1] = (float)((p00 >> 8)  & 0xFFu) * (1.0f / 255.0f);
                out[2] = (float)((p00 >> 16) & 0xFFu) * (1.0f / 255.0f);
                out[3] = (float)((p00 >> 24) & 0xFFu) * (1.0f / 255.0f);
            } else {
                out[0] = (float)((p00 >> 16) & 0xFFu) * (1.0f / 255.0f);
                out[1] = (float)((p00 >> 8)  & 0xFFu) * (1.0f / 255.0f);
                out[2] = (float)( p00        & 0xFFu) * (1.0f / 255.0f);
                out[3] = noAlpha ? 1.0f : ((float)((p00 >> 24) & 0xFFu) * (1.0f / 255.0f));
            }
            return;
        }

        float w00 = (1.0f - wx) * (1.0f - wy) * (1.0f / 255.0f);
        float w10 = wx * (1.0f - wy) * (1.0f / 255.0f);
        float w01 = (1.0f - wx) * wy * (1.0f / 255.0f);
        float w11 = wx * wy * (1.0f / 255.0f);
#if defined(__aarch64__) && defined(__ARM_NEON)
        uint32x2_t pair0 = { p00, p10 };
        uint32x2_t pair1 = { p01, p11 };
        uint16x8_t a16 = vmovl_u8(vreinterpret_u8_u32(pair0));
        uint16x8_t b16 = vmovl_u8(vreinterpret_u8_u32(pair1));
        float32x4_t f00 = vcvtq_f32_u32(vmovl_u16(vget_low_u16(a16)));
        float32x4_t f10 = vcvtq_f32_u32(vmovl_u16(vget_high_u16(a16)));
        float32x4_t f01 = vcvtq_f32_u32(vmovl_u16(vget_low_u16(b16)));
        float32x4_t f11 = vcvtq_f32_u32(vmovl_u16(vget_high_u16(b16)));
        float32x4_t res = vmlaq_n_f32(vmlaq_n_f32(vmlaq_n_f32(vmulq_n_f32(f00, w00), f10, w10), f01, w01), f11, w11);
        float tmp[4];
        vst1q_f32(tmp, res);
        if (isRgba) {
            out[0] = tmp[0]; out[1] = tmp[1]; out[2] = tmp[2]; out[3] = tmp[3];
        } else {
            out[0] = tmp[2]; out[1] = tmp[1]; out[2] = tmp[0]; out[3] = noAlpha ? 1.0f : tmp[3];
        }
#else
        if (isRgba) {
            out[0] = (float)( p00        & 0xFFu) * w00 + (float)( p10        & 0xFFu) * w10 + (float)( p01        & 0xFFu) * w01 + (float)( p11        & 0xFFu) * w11;
            out[1] = (float)((p00 >> 8)  & 0xFFu) * w00 + (float)((p10 >> 8)  & 0xFFu) * w10 + (float)((p01 >> 8)  & 0xFFu) * w01 + (float)((p11 >> 8)  & 0xFFu) * w11;
            out[2] = (float)((p00 >> 16) & 0xFFu) * w00 + (float)((p10 >> 16) & 0xFFu) * w10 + (float)((p01 >> 16) & 0xFFu) * w01 + (float)((p11 >> 16) & 0xFFu) * w11;
            out[3] = (float)((p00 >> 24) & 0xFFu) * w00 + (float)((p10 >> 24) & 0xFFu) * w10 + (float)((p01 >> 24) & 0xFFu) * w01 + (float)((p11 >> 24) & 0xFFu) * w11;
        } else {
            out[0] = (float)((p00 >> 16) & 0xFFu) * w00 + (float)((p10 >> 16) & 0xFFu) * w10 + (float)((p01 >> 16) & 0xFFu) * w01 + (float)((p11 >> 16) & 0xFFu) * w11;
            out[1] = (float)((p00 >> 8)  & 0xFFu) * w00 + (float)((p10 >> 8)  & 0xFFu) * w10 + (float)((p01 >> 8)  & 0xFFu) * w01 + (float)((p11 >> 8)  & 0xFFu) * w11;
            out[2] = (float)( p00        & 0xFFu) * w00 + (float)( p10        & 0xFFu) * w10 + (float)( p01        & 0xFFu) * w01 + (float)( p11        & 0xFFu) * w11;
            out[3] = noAlpha ? 1.0f : ((float)((p00 >> 24) & 0xFFu) * w00 + (float)((p10 >> 24) & 0xFFu) * w10 + (float)((p01 >> 24) & 0xFFu) * w01 + (float)((p11 >> 24) & 0xFFu) * w11);
        }
#endif
        return;
    }

    if (fmt == 65u || fmt == 61u) {
        const uint8_t *base = subBase;
        uint32_t pitch = subPitch;
        float val;
        if (!linear) {
            int32_t ix = ApplyAddressMode(FastFloorF(u * (float)w), w, addrU);
            int32_t iy = ApplyAddressMode(FastFloorF(v * (float)h), h, addrV);
            val = (float)(base + (size_t)iy * pitch)[ix] * (1.0f / 255.0f);
        } else {
            float fx = u * (float)w - 0.5f, fy = v * (float)h - 0.5f;
            int32_t x0 = FastFloorF(fx), y0 = FastFloorF(fy);
            float wx = fx - (float)x0, wy = fy - (float)y0;
            int32_t ix0 = ApplyAddressMode(x0, w, addrU), ix1 = ApplyAddressMode(x0 + 1, w, addrU);
            int32_t iy0 = ApplyAddressMode(y0, h, addrV), iy1 = ApplyAddressMode(y0 + 1, h, addrV);
            const uint8_t *r0 = base + (size_t)iy0 * pitch, *r1 = base + (size_t)iy1 * pitch;
            val = ((float)r0[ix0] * (1.0f - wx) * (1.0f - wy) +
                   (float)r0[ix1] * wx * (1.0f - wy) +
                   (float)r1[ix0] * (1.0f - wx) * wy +
                   (float)r1[ix1] * wx * wy) * (1.0f / 255.0f);
        }
        if (fmt == 65u) { out[0] = 0.0f; out[1] = 0.0f; out[2] = 0.0f; out[3] = val; }
        else            { out[0] = val;  out[1] = 0.0f; out[2] = 0.0f; out[3] = 1.0f; }
        return;
    }

    HTN11_VEC4 c00, c10, c01, c11;
    if (!linear) {
        int32_t ix = ApplyAddressMode(FastFloorF(u * (float)w), w, addrU);
        int32_t iy = ApplyAddressMode(FastFloorF(v * (float)h), h, addrV);
        ReadTexelSub(tex, mip, slice, viewFmt, ix, iy, &c00);
        memcpy(out, c00.f, 16u);
        return;
    }

    float fx = u * (float)w - 0.5f;
    float fy = v * (float)h - 0.5f;
    int32_t x0 = FastFloorF(fx);
    int32_t y0 = FastFloorF(fy);
    float wx = fx - (float)x0;
    float wy = fy - (float)y0;
    int32_t ix0 = ApplyAddressMode(x0, w, addrU);
    int32_t ix1 = ApplyAddressMode(x0 + 1, w, addrU);
    int32_t iy0 = ApplyAddressMode(y0, h, addrV);
    int32_t iy1 = ApplyAddressMode(y0 + 1, h, addrV);

    if (ix0 == ix1 && iy0 == iy1) {
        ReadTexelSub(tex, mip, slice, viewFmt, ix0, iy0, &c00);
        memcpy(out, c00.f, 16u);
        return;
    }

    ReadTexelSub(tex, mip, slice, viewFmt, ix0, iy0, &c00);
    ReadTexelSub(tex, mip, slice, viewFmt, ix1, iy0, &c10);
    ReadTexelSub(tex, mip, slice, viewFmt, ix0, iy1, &c01);
    ReadTexelSub(tex, mip, slice, viewFmt, ix1, iy1, &c11);
    float w00 = (1.0f - wx) * (1.0f - wy);
    float w10 = wx * (1.0f - wy);
    float w01 = (1.0f - wx) * wy;
    float w11 = wx * wy;
    for (int k = 0; k < 4; k++) {
        out[k] = c00.f[k] * w00 + c10.f[k] * w10 + c01.f[k] * w01 + c11.f[k] * w11;
    }
}



/* =========================================================================
 * Pre-decoded IR VM Execution Engine
 * ========================================================================= */
typedef struct _SM4_VM {
    const HTN11_DEVICE  *dev;
    const HTN11_SHADER  *sh;
    const HTN11_VEC4    *imms;
    uint32_t             numImms;
    const HTN11_VEC4    *cbPtr[14];
    uint32_t             cbMaxVec[14];
    const HTN11_SRV     *srvs[16];
    const HTN11_SAMPLER *samps[16];
    HTN11_VEC4           r[HTN11_MAX_TEMPS];
    HTN11_VEC4           in[HTN11_MAX_REGS];
    HTN11_VEC4           out[HTN11_MAX_REGS];
    HTN11_VEC4           xTemp[HTN11_MAX_IDX_TEMP_LEN];
    int                  discarded;
} SM4_VM;

static inline void InitVmBindings(SM4_VM *vm, const HTN11_DEVICE *dev, const HTN11_SHADER *sh)
{
    vm->dev     = dev;
    vm->sh      = sh;
    vm->imms    = sh ? (const HTN11_VEC4 *)sh->Imms : NULL;
    vm->numImms = sh ? sh->NumImms : 0u;
    int isVs    = (sh && sh->Stage == 1u);
    for (uint32_t i = 0; i < 14u; i++) {
        const HTN11_RESOURCE *cb = isVs ? dev->BoundVsCb[i] : dev->BoundPsCb[i];
        uint32_t firstConst      = isVs ? dev->VsCbFirst[i] : dev->PsCbFirst[i];
        if (cb && cb->Magic == HTN11_RESOURCE_MAGIC && cb->CpuPtr && cb->TotalSize >= 16u) {
            uint32_t totalVecs = cb->TotalSize >> 4;
            if (firstConst < totalVecs) {
                vm->cbPtr[i]    = (const HTN11_VEC4 *)((const uint8_t *)cb->CpuPtr + (size_t)firstConst * 16u);
                vm->cbMaxVec[i] = totalVecs - firstConst;
            } else {
                vm->cbPtr[i]    = NULL;
                vm->cbMaxVec[i] = 0u;
            }
        } else {
            vm->cbPtr[i]    = NULL;
            vm->cbMaxVec[i] = 0u;
        }
    }
    for (uint32_t i = 0; i < 16u; i++) {
        const HTN11_SRV *srv = isVs ? dev->BoundVsSrv[i] : dev->BoundPsSrv[i];
        vm->srvs[i]  = (srv && srv->Magic == HTN11_SRV_MAGIC && srv->pRes && srv->pRes->Magic == HTN11_RESOURCE_MAGIC) ? srv : NULL;
        const HTN11_SAMPLER *samp = isVs ? dev->BoundVsSamplers[i] : dev->BoundPsSamplers[i];
        vm->samps[i] = (samp && samp->Magic == HTN11_SAMPLER_MAGIC) ? samp : NULL;
    }
}

static inline uint32_t ResolveRelVal(const SM4_VM *vm, const HTN11_OPND *op, uint32_t baseIdx)
{
    int32_t rel = 0;
    if (op->relType == SM4_OPERAND_TEMP && op->relReg < HTN11_MAX_TEMPS) {
        rel = vm->r[op->relReg].i[op->relComp];
    } else if (op->relType == SM4_OPERAND_INPUT && op->relReg < HTN11_MAX_REGS) {
        rel = vm->in[op->relReg].i[op->relComp];
    }
    return (uint32_t)((int32_t)baseIdx + rel);
}

static inline HTN11_VEC4 ReadOpndRaw(const SM4_VM *vm, const HTN11_OPND *op)
{
    HTN11_VEC4 v;
    v.u[0] = 0u; v.u[1] = 0u; v.u[2] = 0u; v.u[3] = 0u;

    uint32_t i0 = (op->flags & HTN11_OPND_REL0) ? ResolveRelVal(vm, op, op->idx0) : op->idx0;

    switch (op->type) {
    case SM4_OPERAND_TEMP:
        if (i0 < HTN11_MAX_TEMPS) {
            v = vm->r[i0];
            if (op->flags & HTN11_OPND_IDSWZ) return v;
        }
        break;
    case SM4_OPERAND_INPUT:
        if (i0 < HTN11_MAX_REGS) {
            v = vm->in[i0];
            if (op->flags & HTN11_OPND_IDSWZ) return v;
        }
        break;
    case SM4_OPERAND_OUTPUT:
        if (i0 < HTN11_MAX_REGS) {
            v = vm->out[i0];
            if (op->flags & HTN11_OPND_IDSWZ) return v;
        }
        break;
    case SM4_OPERAND_IMMEDIATE32: {
        if (vm->imms && i0 < vm->numImms) return vm->imms[i0];
        return v;
    }
    case SM4_OPERAND_CONSTANT_BUFFER: {
        uint32_t vec = (op->flags & HTN11_OPND_REL1) ? ResolveRelVal(vm, op, op->idx1) : op->idx1;
        if (i0 < 14u && vec < vm->cbMaxVec[i0]) {
            v = vm->cbPtr[i0][vec];
        }
        if (op->flags & HTN11_OPND_IDSWZ) return v;
        break;
    }
    case SM4_OPERAND_INDEXABLE_TEMP: {
        uint32_t elem = (op->flags & HTN11_OPND_REL1) ? ResolveRelVal(vm, op, op->idx1) : op->idx1;
        if (elem < HTN11_MAX_IDX_TEMP_LEN) v = vm->xTemp[elem];
        if (op->flags & HTN11_OPND_IDSWZ) return v;
        break;
    }
    case SM4_OPERAND_IMMEDIATE_CB:
        if (vm->sh->IcbData && i0 < vm->sh->IcbVecCount) {
            memcpy(v.f, &vm->sh->IcbData[i0 * 4u], 16u);
        }
        if (op->flags & HTN11_OPND_IDSWZ) return v;
        break;
    default:
        return v;
    }

    HTN11_VEC4 r;
    r.u[0] = v.u[op->swz[0]];
    r.u[1] = v.u[op->swz[1]];
    r.u[2] = v.u[op->swz[2]];
    r.u[3] = v.u[op->swz[3]];
    return r;
}

static inline HTN11_VEC4 ReadOpndF(const SM4_VM *vm, const HTN11_OPND *op)
{
    if (__builtin_expect(op->flags == HTN11_OPND_IDSWZ, 1)) {
        if (op->type == SM4_OPERAND_TEMP && op->idx0 < HTN11_MAX_TEMPS) return vm->r[op->idx0];
        if (op->type == SM4_OPERAND_CONSTANT_BUFFER && op->idx0 < 14u && op->idx1 < vm->cbMaxVec[op->idx0]) {
            return vm->cbPtr[op->idx0][op->idx1];
        }
        if (op->type == SM4_OPERAND_INPUT && op->idx0 < HTN11_MAX_REGS) return vm->in[op->idx0];
        if (op->type == SM4_OPERAND_IMMEDIATE32 && vm->imms && op->idx0 < vm->numImms) return vm->imms[op->idx0];
    }
    HTN11_VEC4 r = ReadOpndRaw(vm, op);
#if defined(__aarch64__) && defined(__ARM_NEON)
    if (op->flags & (HTN11_OPND_ABS | HTN11_OPND_NEG)) {
        float32x4_t vf = vld1q_f32(r.f);
        if (op->flags & HTN11_OPND_ABS) vf = vabsq_f32(vf);
        if (op->flags & HTN11_OPND_NEG) vf = vnegq_f32(vf);
        vst1q_f32(r.f, vf);
    }
#else
    if (op->flags & HTN11_OPND_ABS) {
        for (int k = 0; k < 4; k++) r.f[k] = fabsf(r.f[k]);
    }
    if (op->flags & HTN11_OPND_NEG) {
        for (int k = 0; k < 4; k++) r.f[k] = -r.f[k];
    }
#endif
    return r;
}

static inline HTN11_VEC4 ReadOpndI(const SM4_VM *vm, const HTN11_OPND *op)
{
    HTN11_VEC4 r = ReadOpndRaw(vm, op);
    if (op->flags & HTN11_OPND_NEG) {
        for (int k = 0; k < 4; k++) r.i[k] = -r.i[k];
    }
    return r;
}

static inline void WriteOpnd(SM4_VM *vm, const HTN11_OPND *dst, HTN11_VEC4 val, int sat)
{
    if (__builtin_expect(!sat && dst->mask == 0xFu && dst->type == SM4_OPERAND_TEMP && dst->idx0 < HTN11_MAX_TEMPS, 1)) {
        vm->r[dst->idx0] = val;
        return;
    }
    if (sat) {
#if defined(__aarch64__) && defined(__ARM_NEON)
        float32x4_t vf = vld1q_f32(val.f);
        vf = vminq_f32(vmaxq_f32(vf, vdupq_n_f32(0.0f)), vdupq_n_f32(1.0f));
        vst1q_f32(val.f, vf);
#else
        for (int k = 0; k < 4; k++) val.f[k] = Clamp01(val.f[k]);
#endif
    }
    HTN11_VEC4 *target = NULL;
    if (dst->type == SM4_OPERAND_TEMP && dst->idx0 < HTN11_MAX_TEMPS) {
        target = &vm->r[dst->idx0];
    } else if (dst->type == SM4_OPERAND_OUTPUT && dst->idx0 < HTN11_MAX_REGS) {
        target = &vm->out[dst->idx0];
    } else if (dst->type == SM4_OPERAND_INDEXABLE_TEMP) {
        uint32_t elem = (dst->flags & HTN11_OPND_REL1) ? ResolveRelVal(vm, dst, dst->idx1) : dst->idx1;
        if (elem < HTN11_MAX_IDX_TEMP_LEN) target = &vm->xTemp[elem];
    }
    if (!target) return;
    if (dst->mask == 0xFu) {
        *target = val;
        return;
    }
    for (int k = 0; k < 4; k++) {
        if (dst->mask & (1u << k)) target->u[k] = val.u[k];
    }
}

static void ExecuteShader(SM4_VM *vm)
{
    const HTN11_SHADER *sh = vm->sh;
    const HTN11_INSN *insns = (const HTN11_INSN *)sh->Insns;
    uint32_t nInsns = sh->NumInsns;
    if (!insns || nInsns == 0u) return;

    uint32_t ip = 0u;
    uint32_t steps = 0u;
    const uint32_t maxSteps = 16384u;

    while (ip < nInsns && steps++ < maxSteps) {
        const HTN11_INSN *ins = &insns[ip];
        uint32_t nextIp = ip + 1u;

        switch (ins->op) {
        case SM4_OP_NOP:
        case SM4_OP_ENDIF:
        case SM4_OP_LOOP:
        case SM4_OP_ENDSWITCH:
            break;

        case SM4_OP_RET:
            return;

        case SM4_OP_RETC: {
            HTN11_VEC4 cv = ReadOpndRaw(vm, &ins->src[0]);
            if ((cv.u[0] != 0u) == (int)ins->testNz) return;
            break;
        }

        case SM4_OP_DISCARD: {
            HTN11_VEC4 cv = ReadOpndRaw(vm, &ins->src[0]);
            if ((cv.u[0] != 0u) == (int)ins->testNz) {
                vm->discarded = 1;
                return;
            }
            break;
        }

        case SM4_OP_IF: {
            HTN11_VEC4 cv = ReadOpndRaw(vm, &ins->src[0]);
            if ((cv.u[0] != 0u) != (int)ins->testNz) nextIp = ins->jumpTarget;
            break;
        }

        case SM4_OP_ELSE:
        case SM4_OP_BREAK:
        case SM4_OP_CONTINUE:
        case SM4_OP_ENDLOOP:
        case SM4_OP_SWITCH:
            nextIp = ins->jumpTarget;
            break;

        case SM4_OP_BREAKC:
        case SM4_OP_CONTINUEC: {
            HTN11_VEC4 cv = ReadOpndRaw(vm, &ins->src[0]);
            if ((cv.u[0] != 0u) == (int)ins->testNz) nextIp = ins->jumpTarget;
            break;
        }

        case SM4_OP_MOV:
            WriteOpnd(vm, &ins->dst, ReadOpndF(vm, &ins->src[0]), ins->sat);
            break;

        case SM4_OP_MOVC: {
            HTN11_VEC4 cv = ReadOpndRaw(vm, &ins->src[0]);
            HTN11_VEC4 a  = ReadOpndF(vm, &ins->src[1]);
            HTN11_VEC4 b  = ReadOpndF(vm, &ins->src[2]);
            HTN11_VEC4 out;
#if defined(__aarch64__) && defined(__ARM_NEON)
            uint32x4_t mask = vmvnq_u32(vceqq_u32(vld1q_u32(cv.u), vdupq_n_u32(0u)));
            vst1q_u32(out.u, vbslq_u32(mask, vld1q_u32(a.u), vld1q_u32(b.u)));
#else
            for (int k = 0; k < 4; k++) out.u[k] = cv.u[k] ? a.u[k] : b.u[k];
#endif
            WriteOpnd(vm, &ins->dst, out, ins->sat);
            break;
        }

        case SM4_OP_ADD: {
            HTN11_VEC4 a = ReadOpndF(vm, &ins->src[0]), b = ReadOpndF(vm, &ins->src[1]), out;
#if defined(__aarch64__) && defined(__ARM_NEON)
            vst1q_f32(out.f, vaddq_f32(vld1q_f32(a.f), vld1q_f32(b.f)));
#else
            for (int k = 0; k < 4; k++) out.f[k] = a.f[k] + b.f[k];
#endif
            WriteOpnd(vm, &ins->dst, out, ins->sat);
            break;
        }

        case SM4_OP_MUL: {
            HTN11_VEC4 a = ReadOpndF(vm, &ins->src[0]), b = ReadOpndF(vm, &ins->src[1]), out;
#if defined(__aarch64__) && defined(__ARM_NEON)
            vst1q_f32(out.f, vmulq_f32(vld1q_f32(a.f), vld1q_f32(b.f)));
#else
            for (int k = 0; k < 4; k++) out.f[k] = a.f[k] * b.f[k];
#endif
            WriteOpnd(vm, &ins->dst, out, ins->sat);
            break;
        }

        case SM4_OP_MAD: {
            HTN11_VEC4 a = ReadOpndF(vm, &ins->src[0]), b = ReadOpndF(vm, &ins->src[1]), c = ReadOpndF(vm, &ins->src[2]), out;
#if defined(__aarch64__) && defined(__ARM_NEON)
            vst1q_f32(out.f, vfmaq_f32(vld1q_f32(c.f), vld1q_f32(a.f), vld1q_f32(b.f)));
#else
            for (int k = 0; k < 4; k++) out.f[k] = a.f[k] * b.f[k] + c.f[k];
#endif
            WriteOpnd(vm, &ins->dst, out, ins->sat);
            break;
        }

        case SM4_OP_DIV: {
            HTN11_VEC4 a = ReadOpndF(vm, &ins->src[0]), b = ReadOpndF(vm, &ins->src[1]), out;
#if defined(__aarch64__) && defined(__ARM_NEON)
            float32x4_t vb = vld1q_f32(b.f);
            uint32x4_t nz  = vmvnq_u32(vceqq_f32(vb, vdupq_n_f32(0.0f)));
            float32x4_t sb = vbslq_f32(nz, vb, vdupq_n_f32(1.0f));
            vst1q_f32(out.f, vbslq_f32(nz, vdivq_f32(vld1q_f32(a.f), sb), vdupq_n_f32(0.0f)));
#else
            for (int k = 0; k < 4; k++) out.f[k] = (b.f[k] != 0.0f) ? (a.f[k] / b.f[k]) : 0.0f;
#endif
            WriteOpnd(vm, &ins->dst, out, ins->sat);
            break;
        }

        case SM4_OP_DP2:
        case SM4_OP_DP3:
        case SM4_OP_DP4: {
            HTN11_VEC4 a = ReadOpndF(vm, &ins->src[0]), b = ReadOpndF(vm, &ins->src[1]), out;
#if defined(__aarch64__) && defined(__ARM_NEON)
            float32x4_t p = vmulq_f32(vld1q_f32(a.f), vld1q_f32(b.f));
            float sum = vgetq_lane_f32(p, 0) + vgetq_lane_f32(p, 1);
            if (ins->op >= SM4_OP_DP3) sum += vgetq_lane_f32(p, 2);
            if (ins->op == SM4_OP_DP4) sum += vgetq_lane_f32(p, 3);
            vst1q_f32(out.f, vdupq_n_f32(sum));
#else
            float sum = a.f[0] * b.f[0] + a.f[1] * b.f[1];
            if (ins->op >= SM4_OP_DP3) sum += a.f[2] * b.f[2];
            if (ins->op == SM4_OP_DP4) sum += a.f[3] * b.f[3];
            out.f[0] = sum; out.f[1] = sum; out.f[2] = sum; out.f[3] = sum;
#endif
            WriteOpnd(vm, &ins->dst, out, ins->sat);
            break;
        }

        case SM4_OP_MIN:
        case SM4_OP_MAX: {
            HTN11_VEC4 a = ReadOpndF(vm, &ins->src[0]), b = ReadOpndF(vm, &ins->src[1]), out;
#if defined(__aarch64__) && defined(__ARM_NEON)
            vst1q_f32(out.f, (ins->op == SM4_OP_MIN)
                ? vminq_f32(vld1q_f32(a.f), vld1q_f32(b.f))
                : vmaxq_f32(vld1q_f32(a.f), vld1q_f32(b.f)));
#else
            for (int k = 0; k < 4; k++) {
                out.f[k] = (ins->op == SM4_OP_MIN) ? ((a.f[k] < b.f[k]) ? a.f[k] : b.f[k])
                                                   : ((a.f[k] > b.f[k]) ? a.f[k] : b.f[k]);
            }
#endif
            WriteOpnd(vm, &ins->dst, out, ins->sat);
            break;
        }

        case SM4_OP_EQ:
        case SM4_OP_NE:
        case SM4_OP_LT:
        case SM4_OP_GE: {
            HTN11_VEC4 a = ReadOpndF(vm, &ins->src[0]), b = ReadOpndF(vm, &ins->src[1]), out;
#if defined(__aarch64__) && defined(__ARM_NEON)
            float32x4_t va = vld1q_f32(a.f), vb = vld1q_f32(b.f);
            uint32x4_t res;
            if (ins->op == SM4_OP_EQ)      res = vceqq_f32(va, vb);
            else if (ins->op == SM4_OP_NE) res = vmvnq_u32(vceqq_f32(va, vb));
            else if (ins->op == SM4_OP_LT) res = vcltq_f32(va, vb);
            else                           res = vcgeq_f32(va, vb);
            vst1q_u32(out.u, res);
#else
            for (int k = 0; k < 4; k++) {
                int res = 0;
                if (ins->op == SM4_OP_EQ) res = (a.f[k] == b.f[k]);
                else if (ins->op == SM4_OP_NE) res = (a.f[k] != b.f[k]);
                else if (ins->op == SM4_OP_LT) res = (a.f[k] <  b.f[k]);
                else                           res = (a.f[k] >= b.f[k]);
                out.u[k] = res ? 0xFFFFFFFFu : 0u;
            }
#endif
            WriteOpnd(vm, &ins->dst, out, 0);
            break;
        }

        case SM4_OP_FRC:
        case SM4_OP_ROUND_NE:
        case SM4_OP_ROUND_NI:
        case SM4_OP_ROUND_PI:
        case SM4_OP_ROUND_Z:
        case SM4_OP_SQRT:
        case SM4_OP_RSQ:
        case SM5_OP_RCP:
        case SM4_OP_EXP:
        case SM4_OP_LOG: {
            HTN11_VEC4 a = ReadOpndF(vm, &ins->src[0]), out;
            uint32_t op = ins->op;
#if defined(__aarch64__) && defined(__ARM_NEON)
            if (op == SM4_OP_FRC) {
                float32x4_t va = vld1q_f32(a.f);
                vst1q_f32(out.f, vsubq_f32(va, vrndmq_f32(va)));
            } else if (op == SM4_OP_ROUND_NI) {
                vst1q_f32(out.f, vrndmq_f32(vld1q_f32(a.f)));
            } else if (op == SM4_OP_ROUND_PI) {
                vst1q_f32(out.f, vrndpq_f32(vld1q_f32(a.f)));
            } else if (op == SM4_OP_ROUND_Z) {
                vst1q_f32(out.f, vrndq_f32(vld1q_f32(a.f)));
            } else if (op == SM4_OP_ROUND_NE) {
                vst1q_f32(out.f, vrndnq_f32(vld1q_f32(a.f)));
            } else if (op == SM4_OP_SQRT) {
                float32x4_t va = vmaxq_f32(vld1q_f32(a.f), vdupq_n_f32(0.0f));
                vst1q_f32(out.f, vsqrtq_f32(va));
            } else if (op == SM5_OP_RCP) {
                float32x4_t va = vld1q_f32(a.f);
                uint32x4_t nz  = vmvnq_u32(vceqq_f32(va, vdupq_n_f32(0.0f)));
                float32x4_t sa = vbslq_f32(nz, va, vdupq_n_f32(1.0f));
                vst1q_f32(out.f, vbslq_f32(nz, vdivq_f32(vdupq_n_f32(1.0f), sa), vdupq_n_f32(0.0f)));
            } else if (op == SM4_OP_RSQ) {
                float32x4_t va = vld1q_f32(a.f);
                uint32x4_t pos = vcgtq_f32(va, vdupq_n_f32(0.0f));
                float32x4_t sa = vbslq_f32(pos, va, vdupq_n_f32(1.0f));
                vst1q_f32(out.f, vbslq_f32(pos, vdivq_f32(vdupq_n_f32(1.0f), vsqrtq_f32(sa)), vdupq_n_f32(0.0f)));
            } else {
                for (int k = 0; k < 4; k++) {
                    float x = a.f[k];
                    if (op == SM4_OP_EXP) out.f[k] = exp2f(x);
                    else                  out.f[k] = (x > 0.0f) ? log2f(x) : -128.0f;
                }
            }
#else
            for (int k = 0; k < 4; k++) {
                float x = a.f[k];
                if (op == SM4_OP_FRC)           out.f[k] = x - floorf(x);
                else if (op == SM4_OP_ROUND_NI) out.f[k] = floorf(x);
                else if (op == SM4_OP_ROUND_PI) out.f[k] = ceilf(x);
                else if (op == SM4_OP_ROUND_Z)  out.f[k] = truncf(x);
                else if (op == SM4_OP_ROUND_NE) out.f[k] = nearbyintf(x);
                else if (op == SM4_OP_SQRT)     out.f[k] = (x > 0.0f) ? sqrtf(x) : 0.0f;
                else if (op == SM4_OP_RSQ)      out.f[k] = (x > 0.0f) ? (1.0f / sqrtf(x)) : 0.0f;
                else if (op == SM5_OP_RCP)      out.f[k] = (x != 0.0f) ? (1.0f / x) : 0.0f;
                else if (op == SM4_OP_EXP)      out.f[k] = exp2f(x);
                else                            out.f[k] = (x > 0.0f) ? log2f(x) : -128.0f;
            }
#endif
            WriteOpnd(vm, &ins->dst, out, ins->sat);
            break;
        }

        case SM4_OP_SINCOS: {
            HTN11_VEC4 a = ReadOpndF(vm, &ins->src[0]), sv, cv;
            for (int k = 0; k < 4; k++) { sv.f[k] = sinf(a.f[k]); cv.f[k] = cosf(a.f[k]); }
            if (ins->dst.type  != SM4_OPERAND_NULL) WriteOpnd(vm, &ins->dst, sv, ins->sat);
            if (ins->dst2.type != SM4_OPERAND_NULL) WriteOpnd(vm, &ins->dst2, cv, ins->sat);
            break;
        }

        case SM4_OP_FTOI:
        case SM4_OP_FTOU:
        case SM4_OP_ITOF:
        case SM4_OP_UTOF:
        case SM5_OP_F16TOF32:
        case SM5_OP_F32TOF16: {
            uint32_t op = ins->op;
            HTN11_VEC4 a = (op == SM4_OP_FTOI || op == SM4_OP_FTOU || op == SM5_OP_F32TOF16)
                               ? ReadOpndF(vm, &ins->src[0]) : ReadOpndI(vm, &ins->src[0]);
            HTN11_VEC4 out;
            for (int k = 0; k < 4; k++) {
                if (op == SM4_OP_FTOI)          out.i[k] = (int32_t)a.f[k];
                else if (op == SM4_OP_FTOU)     out.u[k] = (a.f[k] > 0.0f) ? (uint32_t)a.f[k] : 0u;
                else if (op == SM4_OP_ITOF)     out.f[k] = (float)a.i[k];
                else if (op == SM4_OP_UTOF)     out.f[k] = (float)a.u[k];
                else if (op == SM5_OP_F16TOF32) out.f[k] = HalfToFloat((uint16_t)a.u[k]);
                else                            out.u[k] = (uint32_t)FloatToHalf(a.f[k]);
            }
            WriteOpnd(vm, &ins->dst, out, (op == SM4_OP_ITOF || op == SM4_OP_UTOF) ? ins->sat : 0);
            break;
        }

        case SM4_OP_AND:
        case SM4_OP_OR:
        case SM4_OP_XOR:
        case SM4_OP_IADD:
        case SM4_OP_ISHL:
        case SM4_OP_ISHR:
        case SM4_OP_USHR:
        case SM4_OP_IEQ:
        case SM4_OP_INE:
        case SM4_OP_IGE:
        case SM4_OP_ILT:
        case SM4_OP_UGE:
        case SM4_OP_ULT:
        case SM4_OP_IMAX:
        case SM4_OP_IMIN:
        case SM4_OP_UMAX:
        case SM4_OP_UMIN: {
            HTN11_VEC4 a = ReadOpndI(vm, &ins->src[0]), b = ReadOpndI(vm, &ins->src[1]), out;
            uint32_t op = ins->op;
            for (int k = 0; k < 4; k++) {
                switch (op) {
                case SM4_OP_AND:  out.u[k] = a.u[k] & b.u[k]; break;
                case SM4_OP_OR:   out.u[k] = a.u[k] | b.u[k]; break;
                case SM4_OP_XOR:  out.u[k] = a.u[k] ^ b.u[k]; break;
                case SM4_OP_IADD: out.i[k] = a.i[k] + b.i[k]; break;
                case SM4_OP_ISHL: out.u[k] = a.u[k] << (b.u[k] & 31u); break;
                case SM4_OP_ISHR: out.i[k] = a.i[k] >> (b.u[k] & 31u); break;
                case SM4_OP_USHR: out.u[k] = a.u[k] >> (b.u[k] & 31u); break;
                case SM4_OP_IEQ:  out.u[k] = (a.i[k] == b.i[k]) ? 0xFFFFFFFFu : 0u; break;
                case SM4_OP_INE:  out.u[k] = (a.i[k] != b.i[k]) ? 0xFFFFFFFFu : 0u; break;
                case SM4_OP_IGE:  out.u[k] = (a.i[k] >= b.i[k]) ? 0xFFFFFFFFu : 0u; break;
                case SM4_OP_ILT:  out.u[k] = (a.i[k] <  b.i[k]) ? 0xFFFFFFFFu : 0u; break;
                case SM4_OP_UGE:  out.u[k] = (a.u[k] >= b.u[k]) ? 0xFFFFFFFFu : 0u; break;
                case SM4_OP_ULT:  out.u[k] = (a.u[k] <  b.u[k]) ? 0xFFFFFFFFu : 0u; break;
                case SM4_OP_IMAX: out.i[k] = (a.i[k] > b.i[k]) ? a.i[k] : b.i[k]; break;
                case SM4_OP_IMIN: out.i[k] = (a.i[k] < b.i[k]) ? a.i[k] : b.i[k]; break;
                case SM4_OP_UMAX: out.u[k] = (a.u[k] > b.u[k]) ? a.u[k] : b.u[k]; break;
                default:          out.u[k] = (a.u[k] < b.u[k]) ? a.u[k] : b.u[k]; break;
                }
            }
            WriteOpnd(vm, &ins->dst, out, 0);
            break;
        }

        case SM4_OP_NOT:
        case SM4_OP_INEG: {
            HTN11_VEC4 a = ReadOpndRaw(vm, &ins->src[0]), out;
            for (int k = 0; k < 4; k++) {
                out.u[k] = (ins->op == SM4_OP_NOT) ? (~a.u[k]) : (uint32_t)(-a.i[k]);
            }
            WriteOpnd(vm, &ins->dst, out, 0);
            break;
        }

        case SM4_OP_IMAD:
        case SM4_OP_UMAD: {
            HTN11_VEC4 a = ReadOpndI(vm, &ins->src[0]), b = ReadOpndI(vm, &ins->src[1]), c = ReadOpndI(vm, &ins->src[2]), out;
            for (int k = 0; k < 4; k++) out.u[k] = a.u[k] * b.u[k] + c.u[k];
            WriteOpnd(vm, &ins->dst, out, 0);
            break;
        }

        case SM4_OP_IMUL:
        case SM4_OP_UMUL: {
            HTN11_VEC4 a = ReadOpndI(vm, &ins->src[0]), b = ReadOpndI(vm, &ins->src[1]), hi, lo;
            for (int k = 0; k < 4; k++) {
                uint64_t p = (ins->op == SM4_OP_IMUL) ? (uint64_t)((int64_t)a.i[k] * (int64_t)b.i[k])
                                                      : ((uint64_t)a.u[k] * (uint64_t)b.u[k]);
                lo.u[k] = (uint32_t)(p & 0xFFFFFFFFULL);
                hi.u[k] = (uint32_t)(p >> 32);
            }
            if (ins->dst.type  != SM4_OPERAND_NULL) WriteOpnd(vm, &ins->dst,  hi, 0);
            if (ins->dst2.type != SM4_OPERAND_NULL) WriteOpnd(vm, &ins->dst2, lo, 0);
            break;
        }

        case SM4_OP_UDIV: {
            HTN11_VEC4 a = ReadOpndI(vm, &ins->src[0]), b = ReadOpndI(vm, &ins->src[1]), q, r;
            for (int k = 0; k < 4; k++) {
                if (b.u[k] != 0u) { q.u[k] = a.u[k] / b.u[k]; r.u[k] = a.u[k] % b.u[k]; }
                else { q.u[k] = 0xFFFFFFFFu; r.u[k] = 0xFFFFFFFFu; }
            }
            if (ins->dst.type  != SM4_OPERAND_NULL) WriteOpnd(vm, &ins->dst,  q, 0);
            if (ins->dst2.type != SM4_OPERAND_NULL) WriteOpnd(vm, &ins->dst2, r, 0);
            break;
        }

        case SM4_OP_DERIV_RTX:
        case SM4_OP_DERIV_RTY:
        case SM5_OP_DERIV_RTX_COARSE:
        case SM5_OP_DERIV_RTX_FINE:
        case SM5_OP_DERIV_RTY_COARSE:
        case SM5_OP_DERIV_RTY_FINE: {
            HTN11_VEC4 zero = { { { 0.0f, 0.0f, 0.0f, 0.0f } } };
            WriteOpnd(vm, &ins->dst, zero, 0);
            break;
        }

        case SM4_OP_SAMPLE:
        case SM4_OP_SAMPLE_L:
        case SM4_OP_SAMPLE_B:
        case SM4_OP_SAMPLE_D: {
            HTN11_VEC4 uv = ReadOpndF(vm, &ins->src[0]);
            uint32_t tSlot = ins->src[1].idx0;
            uint32_t sSlot = ins->src[2].idx0;
            const HTN11_SRV *srv = (tSlot < 16u) ? vm->srvs[tSlot] : NULL;
            const HTN11_SAMPLER *samp = (sSlot < 16u) ? vm->samps[sSlot] : NULL;
            HTN11_VEC4 raw = { { { 0.0f, 0.0f, 0.0f, 1.0f } } }, out;
            if (srv) {
                uint32_t mip = srv->MostDetailedMip;
                if (ins->op == SM4_OP_SAMPLE_L && ins->dst2.type != 0u) {
                    HTN11_VEC4 lodV = ReadOpndF(vm, &ins->dst2);
                    int32_t lodI = (lodV.f[0] > 0.0f) ? (int32_t)(lodV.f[0] + 0.5f) : 0;
                    mip += (uint32_t)lodI;
                }
                uint32_t slice = srv->FirstArraySlice;
                uint32_t subW = 0u, subH = 0u;
                if (Htn11GetSubresourceSliceView(srv->pRes, mip, slice, srv->Format, NULL, &subW, &subH, NULL)) {
                    float u = uv.f[0] + (subW ? ((float)ins->texOffU / (float)subW) : 0.0f);
                    float v = uv.f[1] + (subH ? ((float)ins->texOffV / (float)subH) : 0.0f);
                    SampleTex2DSub(srv->pRes, mip, slice, srv->Format, samp, u, v, raw.f);
                }
            }
            if (ins->src[1].flags & HTN11_OPND_IDSWZ) {
                out = raw;
            } else {
                for (int k = 0; k < 4; k++) out.u[k] = raw.u[ins->src[1].swz[k]];
            }
            WriteOpnd(vm, &ins->dst, out, ins->sat);
            break;
        }

        case SM4_OP_LD:
        case SM4_OP_LD_MS: {
            HTN11_VEC4 xy = ReadOpndI(vm, &ins->src[0]);
            uint32_t tSlot = ins->src[1].idx0;
            const HTN11_SRV *srv = (tSlot < 16u)
                ? ((sh->Stage == 1u) ? vm->dev->BoundVsSrv[tSlot] : vm->dev->BoundPsSrv[tSlot]) : NULL;
            HTN11_VEC4 raw = { { { 0.0f, 0.0f, 0.0f, 0.0f } } }, out;
            if (srv && srv->Magic == HTN11_SRV_MAGIC && srv->pRes && srv->pRes->Magic == HTN11_RESOURCE_MAGIC) {
                int isBuf = (srv->Dimension == D3D10DDIRESOURCE_BUFFER ||
                             srv->Dimension == D3D11DDIRESOURCE_BUFFEREX ||
                             srv->pRes->Dimension == D3D10DDIRESOURCE_BUFFER ||
                             srv->pRes->Dimension == D3D11DDIRESOURCE_BUFFEREX);
                if (isBuf) {
                    ReadBufferElement(srv, xy.i[0], &raw);
                } else {
                    int is1D = (srv->Dimension == D3D10DDIRESOURCE_TEXTURE1D ||
                                srv->pRes->Dimension == D3D10DDIRESOURCE_TEXTURE1D);
                    int32_t mipOff = (ins->op == SM4_OP_LD) ? (is1D ? xy.i[1] : xy.i[2]) : 0;
                    if (mipOff < 0) mipOff = 0;
                    uint32_t mip = srv->MostDetailedMip + (uint32_t)mipOff;
                    uint32_t slice = srv->FirstArraySlice;
                    uint32_t subW = 0u, subH = 0u;
                    if (Htn11GetSubresourceSliceView(srv->pRes, mip, slice, srv->Format, NULL, &subW, &subH, NULL)) {
                        int32_t lx = xy.i[0] + ins->texOffU;
                        int32_t ly = is1D ? 0 : (xy.i[1] + ins->texOffV);
                        if (lx >= 0 && ly >= 0 && (uint32_t)lx < subW && (uint32_t)ly < subH) {
                            ReadTexelSub(srv->pRes, mip, slice, srv->Format, lx, ly, &raw);
                        }
                    }
                }
            }
            if (ins->src[1].flags & HTN11_OPND_IDSWZ) {
                out = raw;
            } else {
                for (int k = 0; k < 4; k++) out.u[k] = raw.u[ins->src[1].swz[k]];
            }
            WriteOpnd(vm, &ins->dst, out, ins->sat);
            break;
        }

        case SM4_OP_RESINFO: {
            HTN11_VEC4 mipV = ReadOpndI(vm, &ins->src[0]);
            uint32_t tSlot = ins->src[1].idx0;
            const HTN11_SRV *srv = (tSlot < 16u)
                ? ((sh->Stage == 1u) ? vm->dev->BoundVsSrv[tSlot] : vm->dev->BoundPsSrv[tSlot]) : NULL;
            uint32_t w = 1u, h = 1u, dp = 1u, mips = 1u;
            if (srv && srv->Magic == HTN11_SRV_MAGIC && srv->pRes && srv->pRes->Magic == HTN11_RESOURCE_MAGIC) {
                int isBuf = (srv->Dimension == D3D10DDIRESOURCE_BUFFER ||
                             srv->Dimension == D3D11DDIRESOURCE_BUFFEREX ||
                             srv->pRes->Dimension == D3D10DDIRESOURCE_BUFFER ||
                             srv->pRes->Dimension == D3D11DDIRESOURCE_BUFFEREX);
                if (isBuf) {
                    w = srv->NumElements ? srv->NumElements : srv->pRes->Width;
                } else {
                    uint32_t qMip = srv->MostDetailedMip + (uint32_t)(mipV.i[0] > 0 ? mipV.i[0] : 0);
                    Htn11GetSubresourceSliceView(srv->pRes, qMip, srv->FirstArraySlice, srv->Format, NULL, &w, &h, NULL);
                    dp = srv->pRes->Depth;
                    mips = srv->pRes->MipLevels;
                }
            }
            HTN11_VEC4 raw, out;
            if (ins->retType == 2u) {
                raw.u[0] = w; raw.u[1] = h; raw.u[2] = dp; raw.u[3] = mips;
            } else if (ins->retType == 1u) {
                raw.f[0] = w ? (1.0f / (float)w) : 0.0f;
                raw.f[1] = h ? (1.0f / (float)h) : 0.0f;
                raw.f[2] = dp ? (1.0f / (float)dp) : 0.0f;
                raw.f[3] = (float)mips;
            } else {
                raw.f[0] = (float)w; raw.f[1] = (float)h; raw.f[2] = (float)dp; raw.f[3] = (float)mips;
            }
            for (int k = 0; k < 4; k++) out.u[k] = raw.u[ins->src[1].swz[k]];
            WriteOpnd(vm, &ins->dst, out, 0);
            break;
        }

        case SM5_OP_COUNTBITS: {
            HTN11_VEC4 a = ReadOpndRaw(vm, &ins->src[0]), out;
            for (int k = 0; k < 4; k++) out.u[k] = (uint32_t)__builtin_popcount(a.u[k]);
            WriteOpnd(vm, &ins->dst, out, 0);
            break;
        }

        case SM5_OP_BFREV: {
            HTN11_VEC4 a = ReadOpndRaw(vm, &ins->src[0]), out;
            for (int k = 0; k < 4; k++) {
                uint32_t x = a.u[k], r = 0u;
                for (int b = 0; b < 32; b++) { r = (r << 1) | (x & 1u); x >>= 1; }
                out.u[k] = r;
            }
            WriteOpnd(vm, &ins->dst, out, 0);
            break;
        }

        case SM5_OP_FIRSTBIT_HI: {
            HTN11_VEC4 a = ReadOpndRaw(vm, &ins->src[0]), out;
            for (int k = 0; k < 4; k++) {
                out.u[k] = a.u[k] ? (uint32_t)__builtin_clz(a.u[k]) : 0xFFFFFFFFu;
            }
            WriteOpnd(vm, &ins->dst, out, 0);
            break;
        }

        case SM5_OP_FIRSTBIT_LO: {
            HTN11_VEC4 a = ReadOpndRaw(vm, &ins->src[0]), out;
            for (int k = 0; k < 4; k++) {
                out.u[k] = a.u[k] ? (uint32_t)__builtin_ctz(a.u[k]) : 0xFFFFFFFFu;
            }
            WriteOpnd(vm, &ins->dst, out, 0);
            break;
        }

        case SM5_OP_FIRSTBIT_SHI: {
            HTN11_VEC4 a = ReadOpndI(vm, &ins->src[0]), out;
            for (int k = 0; k < 4; k++) {
                uint32_t v = (a.i[k] < 0) ? (~a.u[k]) : a.u[k];
                out.u[k] = v ? (uint32_t)__builtin_clz(v) : 0xFFFFFFFFu;
            }
            WriteOpnd(vm, &ins->dst, out, 0);
            break;
        }

        case SM5_OP_UBFE:
        case SM5_OP_IBFE: {
            HTN11_VEC4 w = ReadOpndRaw(vm, &ins->src[0]);
            HTN11_VEC4 o = ReadOpndRaw(vm, &ins->src[1]);
            HTN11_VEC4 s = ReadOpndRaw(vm, &ins->src[2]), out;
            for (int k = 0; k < 4; k++) {
                uint32_t width = w.u[k] & 0x1Fu, off = o.u[k] & 0x1Fu;
                if (width == 0u) {
                    out.u[k] = 0u;
                } else if (width + off < 32u) {
                    if (ins->op == SM5_OP_IBFE) {
                        out.i[k] = ((int32_t)(s.u[k] << (32u - width - off))) >> (32u - width);
                    } else {
                        out.u[k] = (s.u[k] >> off) & ((1u << width) - 1u);
                    }
                } else {
                    out.u[k] = (ins->op == SM5_OP_IBFE) ? (uint32_t)(s.i[k] >> off) : (s.u[k] >> off);
                }
            }
            WriteOpnd(vm, &ins->dst, out, 0);
            break;
        }

        case SM5_OP_BFI: {
            HTN11_VEC4 w  = ReadOpndRaw(vm, &ins->src[0]);
            HTN11_VEC4 o  = ReadOpndRaw(vm, &ins->src[1]);
            HTN11_VEC4 s2 = ReadOpndRaw(vm, &ins->src[2]);
            HTN11_VEC4 s3 = ReadOpndRaw(vm, &ins->dst2), out;
            for (int k = 0; k < 4; k++) {
                uint32_t width = w.u[k] & 0x1Fu, off = o.u[k] & 0x1Fu;
                uint32_t mask = ((width == 0u) ? 0u : ((width + off <= 32u) ? (((1ULL << width) - 1ULL) << off) : (~0u << off)));
                out.u[k] = ((s2.u[k] << off) & mask) | (s3.u[k] & ~mask);
            }
            WriteOpnd(vm, &ins->dst, out, 0);
            break;
        }

        case SM5_OP_LD_STRUCTURED: {
            HTN11_VEC4 iv = ReadOpndI(vm, &ins->src[0]);
            HTN11_VEC4 ov = ReadOpndI(vm, &ins->src[1]);
            uint32_t tSlot = ins->src[2].idx0;
            const HTN11_SRV *srv = (tSlot < 16u)
                ? ((sh->Stage == 1u) ? vm->dev->BoundVsSrv[tSlot] : vm->dev->BoundPsSrv[tSlot]) : NULL;
            HTN11_VEC4 raw = { { { 0.0f, 0.0f, 0.0f, 0.0f } } }, out;
            if (srv && srv->Magic == HTN11_SRV_MAGIC && srv->pRes && srv->pRes->Magic == HTN11_RESOURCE_MAGIC && srv->pRes->CpuPtr) {
                uint32_t stride = srv->pRes->ByteStride ? srv->pRes->ByteStride : 16u;
                uint64_t byteOff = ((uint64_t)srv->MostDetailedMip + (uint64_t)iv.u[0]) * stride + (uint64_t)ov.u[0];
                for (uint32_t k = 0; k < 4u; k++) {
                    if (byteOff + (uint64_t)k * 4u + 4u <= srv->pRes->TotalSize) {
                        memcpy(&raw.u[k], (const uint8_t *)srv->pRes->CpuPtr + byteOff + (size_t)k * 4u, 4u);
                    }
                }
            }
            for (int k = 0; k < 4; k++) out.u[k] = raw.u[ins->src[2].swz[k]];
            WriteOpnd(vm, &ins->dst, out, 0);
            break;
        }

        default:
            break;
        }

        ip = nextIp;
    }
}

#if defined(__aarch64__) && defined(__ARM_NEON)
/* =========================================================================
 * 4-Pixel-Wide SoA ARM64 NEON SIMD Shader VM + Native ARM64 JIT Compiler
 * Executes 4 horizontal pixels in parallel, using vectorized IEEE-754 NEON
 * SoA texture sampling & fast NEON exp2/log2 polynomials.
 * ========================================================================= */
typedef struct _SM4_VM4_TEX {
    const uint8_t *base;
    uint32_t       pitch;
    int32_t        w;
    int32_t        h;
    float          wf;
    float          hf;
    float          invW;
    float          invH;
    uint8_t        fastKind; /* 0=fallback, 1=BGRA, 2=BGRX, 3=RGBA, 4=A8, 5=R8, 6=R8G8, 7=RGBA16F */
    uint8_t        pad[3];
} SM4_VM4_TEX;

typedef struct _SM4_VM4_SAMP {
    uint8_t addrU;
    uint8_t addrV;
    uint8_t linear;
    uint8_t isBorder;
    float   borderColor[4];
} SM4_VM4_SAMP;

typedef struct _SM4_VM4 {
    const HTN11_DEVICE  *dev;
    const HTN11_SHADER  *sh;
    const HTN11_VEC4    *imms;
    uint32_t             numImms;
    const HTN11_VEC4    *cbPtr[14];
    uint32_t             cbMaxVec[14];
    const HTN11_SRV     *srvs[16];
    const HTN11_SAMPLER *samps[16];
    uint32x4_t           discardMask;
    uint32x4_t           execMask[2];
    uint32x4_t           ifCond[2];
    float32x4_t          jitIo[4];
    float32x4_t          jitIo2[4];
    float32x4_t          r[32][4];
    float32x4_t          in[HTN11_MAX_REGS][4];
    float32x4_t          out[2][4];
    SM4_VM4_TEX          texCache[16];
    SM4_VM4_SAMP         sampCache[16];
} SM4_VM4;

typedef void (*PFN_HTN11_JIT_PS4)(SM4_VM4 *vm);

static inline void InitVm4Bindings(SM4_VM4 *vm, const HTN11_DEVICE *dev, const HTN11_SHADER *sh)
{
    vm->dev     = dev;
    vm->sh      = sh;
    vm->imms    = sh ? (const HTN11_VEC4 *)sh->Imms : NULL;
    vm->numImms = sh ? sh->NumImms : 0u;
    for (uint32_t i = 0; i < 14u; i++) {
        const HTN11_RESOURCE *cb = dev->BoundPsCb[i];
        uint32_t firstConst      = dev->PsCbFirst[i];
        if (cb && cb->Magic == HTN11_RESOURCE_MAGIC && cb->CpuPtr && cb->TotalSize >= 16u) {
            uint32_t totalVecs = cb->TotalSize >> 4;
            if (firstConst < totalVecs) {
                vm->cbPtr[i]    = (const HTN11_VEC4 *)((const uint8_t *)cb->CpuPtr + (size_t)firstConst * 16u);
                vm->cbMaxVec[i] = totalVecs - firstConst;
            } else {
                vm->cbPtr[i]    = NULL;
                vm->cbMaxVec[i] = 0u;
            }
        } else {
            vm->cbPtr[i]    = NULL;
            vm->cbMaxVec[i] = 0u;
        }
    }
    for (uint32_t i = 0; i < 16u; i++) {
        const HTN11_SRV *srv = dev->BoundPsSrv[i];
        vm->srvs[i]  = (srv && srv->Magic == HTN11_SRV_MAGIC && srv->pRes && srv->pRes->Magic == HTN11_RESOURCE_MAGIC) ? srv : NULL;
        const HTN11_SAMPLER *samp = dev->BoundPsSamplers[i];
        vm->samps[i] = (samp && samp->Magic == HTN11_SAMPLER_MAGIC) ? samp : NULL;

        SM4_VM4_TEX *tc = &vm->texCache[i];
        tc->base = NULL; tc->pitch = 0u; tc->w = 0; tc->h = 0;
        tc->wf = 0.0f; tc->hf = 0.0f; tc->invW = 0.0f; tc->invH = 0.0f; tc->fastKind = 0u;
        if (vm->srvs[i]) {
            uint8_t *sb = NULL; uint32_t sw = 0u, shh = 0u, sp = 0u;
            uint32_t fmt = vm->srvs[i]->Format ? vm->srvs[i]->Format : vm->srvs[i]->pRes->Format;
            if (Htn11GetSubresourceSliceView(vm->srvs[i]->pRes, vm->srvs[i]->MostDetailedMip,
                                             vm->srvs[i]->FirstArraySlice, fmt,
                                             &sb, &sw, &shh, &sp) && sw > 0u && shh > 0u) {
                tc->base  = sb;
                tc->pitch = sp;
                tc->w     = (int32_t)sw;
                tc->h     = (int32_t)shh;
                tc->wf    = (float)sw;
                tc->hf    = (float)shh;
                tc->invW  = 1.0f / tc->wf;
                tc->invH  = 1.0f / tc->hf;
                if (fmt == 87u || fmt == 91u)      tc->fastKind = 1u; /* BGRA */
                else if (fmt == 88u || fmt == 93u) tc->fastKind = 2u; /* BGRX */
                else if (fmt == 28u || fmt == 29u) tc->fastKind = 3u; /* RGBA */
                else if (fmt == 65u)               tc->fastKind = 4u; /* A8_UNORM */
                else if (fmt == 61u)               tc->fastKind = 5u; /* R8_UNORM / NV12 Y */
                else if (fmt == 49u)               tc->fastKind = 6u; /* R8G8_UNORM / NV12 UV */
                else if (fmt == 10u)               tc->fastKind = 7u; /* R16G16B16A16_FLOAT */
            }
        }
        SM4_VM4_SAMP *sc = &vm->sampCache[i];
        if (vm->samps[i]) {
            sc->addrU    = (uint8_t)vm->samps[i]->AddressU;
            sc->addrV    = (uint8_t)vm->samps[i]->AddressV;
            sc->linear   = (uint8_t)((vm->samps[i]->Filter & 0x15u) != 0u);
            sc->isBorder = (uint8_t)(sc->addrU == 4u || sc->addrV == 4u);
            sc->borderColor[0] = vm->samps[i]->BorderColor[0];
            sc->borderColor[1] = vm->samps[i]->BorderColor[1];
            sc->borderColor[2] = vm->samps[i]->BorderColor[2];
            sc->borderColor[3] = vm->samps[i]->BorderColor[3];
        } else {
            sc->addrU    = 3u;
            sc->addrV    = 3u;
            sc->linear   = 1u;
            sc->isBorder = 0u;
            sc->borderColor[0] = 0.0f; sc->borderColor[1] = 0.0f;
            sc->borderColor[2] = 0.0f; sc->borderColor[3] = 0.0f;
        }
    }
}

static inline float32x4_t Htn11FastExp2_4(float32x4_t x)
{
    x = vminq_f32(vmaxq_f32(x, vdupq_n_f32(-126.0f)), vdupq_n_f32(126.0f));
    float32x4_t xi = vrndmq_f32(x);
    float32x4_t f  = vsubq_f32(x, xi);
    int32x4_t   ei = vshlq_n_s32(vaddq_s32(vcvtq_s32_f32(xi), vdupq_n_s32(127)), 23);
    float32x4_t p2 = vreinterpretq_f32_s32(ei);
    float32x4_t p  = vfmaq_f32(vdupq_n_f32(0.0520323f), f, vdupq_n_f32(0.0135557f));
    p = vfmaq_f32(vdupq_n_f32(0.2413797f), f, p);
    p = vfmaq_f32(vdupq_n_f32(0.6930321f), f, p);
    p = vfmaq_f32(vdupq_n_f32(1.0f),       f, p);
    return vmulq_f32(p2, p);
}

static inline float32x4_t Htn11FastLog2_4(float32x4_t x)
{
    uint32x4_t  pos = vcgtq_f32(x, vdupq_n_f32(0.0f));
    float32x4_t sx  = vbslq_f32(pos, x, vdupq_n_f32(1.0f));
    int32x4_t   ix  = vreinterpretq_s32_f32(sx);
    float32x4_t e   = vcvtq_f32_s32(vsubq_s32(vshrq_n_s32(ix, 23), vdupq_n_s32(127)));
    float32x4_t m   = vreinterpretq_f32_s32(
                          vorrq_s32(vandq_s32(ix, vdupq_n_s32(0x007FFFFF)), vdupq_n_s32(0x3F800000)));
    float32x4_t one = vdupq_n_f32(1.0f);
    float32x4_t t   = vdivq_f32(vsubq_f32(m, one), vaddq_f32(m, one));
    float32x4_t t2  = vmulq_f32(t, t);
    float32x4_t p   = vfmaq_f32(vdupq_n_f32(0.57707802f), t2, vdupq_n_f32(0.41219858f));
    p = vfmaq_f32(vdupq_n_f32(0.96179669f), t2, p);
    p = vfmaq_f32(vdupq_n_f32(2.88539008f), t2, p);
    float32x4_t res = vfmaq_f32(e, t, p);
    return vbslq_f32(pos, res, vdupq_n_f32(-128.0f));
}

static inline void Unpack4Pix32SoA(
    uint32x4_t v, int isRgba, int noAlpha,
    float32x4_t *oR, float32x4_t *oG, float32x4_t *oB, float32x4_t *oA)
{
    const uint32x4_t mFF = vdupq_n_u32(0xFFu);
    float32x4_t c0 = vcvtq_f32_u32(vandq_u32(v, mFF));
    float32x4_t c1 = vcvtq_f32_u32(vandq_u32(vshrq_n_u32(v, 8), mFF));
    float32x4_t c2 = vcvtq_f32_u32(vandq_u32(vshrq_n_u32(v, 16), mFF));
    *oR = isRgba ? c0 : c2;
    *oG = c1;
    *oB = isRgba ? c2 : c0;
    *oA = noAlpha ? vdupq_n_f32(255.0f) : vcvtq_f32_u32(vshrq_n_u32(v, 24));
}

/* Shared boundary address-mode resolver for 4-lane bilinear non-32-bit NEON samplers */
static inline void SampleTex2D4_ResolveEdge4(
    const int32_t x0[4], const int32_t y0[4], int32_t w, int32_t h,
    uint32_t addrU, uint32_t addrV,
    int32_t ix0[4], int32_t ix1[4], int32_t iy0[4], int32_t iy1[4])
{
    for (int i = 0; i < 4; i++) {
        if (addrU >= 3u) {
            ix0[i] = (x0[i] < 0) ? 0 : ((x0[i] >= w) ? (w - 1) : x0[i]);
            ix1[i] = (x0[i] + 1 < 0) ? 0 : ((x0[i] + 1 >= w) ? (w - 1) : (x0[i] + 1));
        } else {
            ix0[i] = ApplyAddressMode(x0[i], w, addrU);
            ix1[i] = ApplyAddressMode(x0[i] + 1, w, addrU);
        }
        if (addrV >= 3u) {
            iy0[i] = (y0[i] < 0) ? 0 : ((y0[i] >= h) ? (h - 1) : y0[i]);
            iy1[i] = (y0[i] + 1 < 0) ? 0 : ((y0[i] + 1 >= h) ? (h - 1) : (y0[i] + 1));
        } else {
            iy0[i] = ApplyAddressMode(y0[i], h, addrV);
            iy1[i] = ApplyAddressMode(y0[i] + 1, h, addrV);
        }
    }
}

/* Vectorized 4-pixel NEON sampler for A8_UNORM (fastKind=4) & R8_UNORM / NV12 Y (fastKind=5) */
static void SampleTex2D4_8Bit(
    const SM4_VM4_TEX *tc, uint32_t addrU, uint32_t addrV, int linear,
    float32x4_t uVec, float32x4_t vVec, float32x4_t out[4])
{
    const float32x4_t vZero   = vdupq_n_f32(0.0f);
    const float32x4_t vOne    = vdupq_n_f32(1.0f);
    const float32x4_t vInv255 = vdupq_n_f32(1.0f / 255.0f);
    const uint8_t *base = tc->base;
    uint32_t pitch = tc->pitch;
    int32_t w = tc->w, h = tc->h;
    float32x4_t val;

    if (!linear) {
        int32x4_t ixv = vcvtq_s32_f32(vrndmq_f32(vmulq_n_f32(uVec, tc->wf)));
        int32x4_t iyv = vcvtq_s32_f32(vrndmq_f32(vmulq_n_f32(vVec, tc->hf)));
        if (addrU >= 3u && addrV >= 3u) {
            ixv = vminq_s32(vmaxq_s32(ixv, vdupq_n_s32(0)), vdupq_n_s32(w - 1));
            iyv = vminq_s32(vmaxq_s32(iyv, vdupq_n_s32(0)), vdupq_n_s32(h - 1));
        }
        int32_t ix[4], iy[4];
        vst1q_s32(ix, ixv);
        vst1q_s32(iy, iyv);
        if (addrU < 3u) { for (int i = 0; i < 4; i++) ix[i] = ApplyAddressMode(ix[i], w, addrU); }
        if (addrV < 3u) { for (int i = 0; i < 4; i++) iy[i] = ApplyAddressMode(iy[i], h, addrV); }
        uint32_t tmp[4] = {
            base[(size_t)iy[0] * pitch + (size_t)ix[0]],
            base[(size_t)iy[1] * pitch + (size_t)ix[1]],
            base[(size_t)iy[2] * pitch + (size_t)ix[2]],
            base[(size_t)iy[3] * pitch + (size_t)ix[3]]
        };
        val = vmulq_f32(vcvtq_f32_u32(vld1q_u32(tmp)), vInv255);
    } else {
        float32x4_t fx  = vfmaq_n_f32(vdupq_n_f32(-0.5f), uVec, tc->wf);
        float32x4_t fy  = vfmaq_n_f32(vdupq_n_f32(-0.5f), vVec, tc->hf);
        float32x4_t flx = vrndmq_f32(fx);
        float32x4_t fly = vrndmq_f32(fy);
        float32x4_t wx  = vsubq_f32(fx, flx);
        float32x4_t wy  = vsubq_f32(fy, fly);
        int32x4_t   x0v = vcvtq_s32_f32(flx);
        int32x4_t   y0v = vcvtq_s32_f32(fly);
        int32_t x0[4], y0[4];
        vst1q_s32(x0, x0v);
        vst1q_s32(y0, y0v);

        uint32_t p00[4], p10[4], p01[4], p11[4];
        int minX0 = vminvq_s32(x0v), maxX0 = vmaxvq_s32(x0v);
        int minY0 = vminvq_s32(y0v), maxY0 = vmaxvq_s32(y0v);
        if (minX0 >= 0 && maxX0 + 1 < w && minY0 >= 0 && maxY0 + 1 < h) {
            if (minY0 == maxY0) {
                const uint8_t *r0 = base + (size_t)minY0 * pitch;
                const uint8_t *r1 = base + (size_t)(minY0 + 1) * pitch;
                for (int i = 0; i < 4; i++) {
                    int32_t xi = x0[i];
                    p00[i] = r0[xi]; p10[i] = r0[xi + 1];
                    p01[i] = r1[xi]; p11[i] = r1[xi + 1];
                }
            } else {
                for (int i = 0; i < 4; i++) {
                    const uint8_t *r0 = base + (size_t)y0[i] * pitch;
                    const uint8_t *r1 = base + (size_t)(y0[i] + 1) * pitch;
                    int32_t xi = x0[i];
                    p00[i] = r0[xi]; p10[i] = r0[xi + 1];
                    p01[i] = r1[xi]; p11[i] = r1[xi + 1];
                }
            }
        } else {
            int32_t ix0[4], ix1[4], iy0[4], iy1[4];
            SampleTex2D4_ResolveEdge4(x0, y0, w, h, addrU, addrV, ix0, ix1, iy0, iy1);
            for (int i = 0; i < 4; i++) {
                const uint8_t *r0 = base + (size_t)iy0[i] * pitch;
                const uint8_t *r1 = base + (size_t)iy1[i] * pitch;
                p00[i] = r0[ix0[i]]; p10[i] = r0[ix1[i]];
                p01[i] = r1[ix0[i]]; p11[i] = r1[ix1[i]];
            }
        }
        uint32x4_t v00 = vld1q_u32(p00);
        uint32x4_t v10 = vld1q_u32(p10);
        uint32x4_t v01 = vld1q_u32(p01);
        uint32x4_t v11 = vld1q_u32(p11);
        uint32x4_t diff = vorrq_u32(vorrq_u32(veorq_u32(v00, v10), veorq_u32(v00, v01)), veorq_u32(v00, v11));
        if (vmaxvq_u32(diff) == 0u) {
            val = vmulq_f32(vcvtq_f32_u32(v00), vInv255);
        } else {
            float32x4_t f00 = vcvtq_f32_u32(v00), f10 = vcvtq_f32_u32(v10);
            float32x4_t f01 = vcvtq_f32_u32(v01), f11 = vcvtq_f32_u32(v11);
            float32x4_t ft  = vfmaq_f32(f00, vsubq_f32(f10, f00), wx);
            float32x4_t fb  = vfmaq_f32(f01, vsubq_f32(f11, f01), wx);
            val = vmulq_f32(vfmaq_f32(ft, vsubq_f32(fb, ft), wy), vInv255);
        }
    }

    if (tc->fastKind == 4u) { /* A8_UNORM */
        out[0] = vZero; out[1] = vZero; out[2] = vZero; out[3] = val;
    } else {                  /* R8_UNORM / NV12 Y */
        out[0] = val;   out[1] = vZero; out[2] = vZero; out[3] = vOne;
    }
}

/* Vectorized 4-pixel NEON sampler for R8G8_UNORM / NV12 UV (fastKind=6) */
static void SampleTex2D4_RG8(
    const SM4_VM4_TEX *tc, uint32_t addrU, uint32_t addrV, int linear,
    float32x4_t uVec, float32x4_t vVec, float32x4_t out[4])
{
    const float32x4_t vZero   = vdupq_n_f32(0.0f);
    const float32x4_t vOne    = vdupq_n_f32(1.0f);
    const float32x4_t vInv255 = vdupq_n_f32(1.0f / 255.0f);
    const uint32x4_t  mFF     = vdupq_n_u32(0xFFu);
    const uint8_t *base = tc->base;
    uint32_t pitch = tc->pitch;
    int32_t w = tc->w, h = tc->h;

    if (!linear) {
        int32x4_t ixv = vcvtq_s32_f32(vrndmq_f32(vmulq_n_f32(uVec, tc->wf)));
        int32x4_t iyv = vcvtq_s32_f32(vrndmq_f32(vmulq_n_f32(vVec, tc->hf)));
        if (addrU >= 3u && addrV >= 3u) {
            ixv = vminq_s32(vmaxq_s32(ixv, vdupq_n_s32(0)), vdupq_n_s32(w - 1));
            iyv = vminq_s32(vmaxq_s32(iyv, vdupq_n_s32(0)), vdupq_n_s32(h - 1));
        }
        int32_t ix[4], iy[4];
        vst1q_s32(ix, ixv);
        vst1q_s32(iy, iyv);
        if (addrU < 3u) { for (int i = 0; i < 4; i++) ix[i] = ApplyAddressMode(ix[i], w, addrU); }
        if (addrV < 3u) { for (int i = 0; i < 4; i++) iy[i] = ApplyAddressMode(iy[i], h, addrV); }
        uint32_t tmp[4] = {
            ((const uint16_t *)(base + (size_t)iy[0] * pitch))[ix[0]],
            ((const uint16_t *)(base + (size_t)iy[1] * pitch))[ix[1]],
            ((const uint16_t *)(base + (size_t)iy[2] * pitch))[ix[2]],
            ((const uint16_t *)(base + (size_t)iy[3] * pitch))[ix[3]]
        };
        uint32x4_t vp = vld1q_u32(tmp);
        out[0] = vmulq_f32(vcvtq_f32_u32(vandq_u32(vp, mFF)), vInv255);
        out[1] = vmulq_f32(vcvtq_f32_u32(vshrq_n_u32(vp, 8)), vInv255);
        out[2] = vZero;
        out[3] = vOne;
        return;
    }

    float32x4_t fx  = vfmaq_n_f32(vdupq_n_f32(-0.5f), uVec, tc->wf);
    float32x4_t fy  = vfmaq_n_f32(vdupq_n_f32(-0.5f), vVec, tc->hf);
    float32x4_t flx = vrndmq_f32(fx);
    float32x4_t fly = vrndmq_f32(fy);
    float32x4_t wx  = vsubq_f32(fx, flx);
    float32x4_t wy  = vsubq_f32(fy, fly);
    int32x4_t   x0v = vcvtq_s32_f32(flx);
    int32x4_t   y0v = vcvtq_s32_f32(fly);
    int32_t x0[4], y0[4];
    vst1q_s32(x0, x0v);
    vst1q_s32(y0, y0v);

    uint32_t p00[4], p10[4], p01[4], p11[4];
    int minX0 = vminvq_s32(x0v), maxX0 = vmaxvq_s32(x0v);
    int minY0 = vminvq_s32(y0v), maxY0 = vmaxvq_s32(y0v);
    if (minX0 >= 0 && maxX0 + 1 < w && minY0 >= 0 && maxY0 + 1 < h) {
        if (minY0 == maxY0) {
            const uint16_t *r0 = (const uint16_t *)(base + (size_t)minY0 * pitch);
            const uint16_t *r1 = (const uint16_t *)(base + (size_t)(minY0 + 1) * pitch);
            for (int i = 0; i < 4; i++) {
                int32_t xi = x0[i];
                p00[i] = r0[xi]; p10[i] = r0[xi + 1];
                p01[i] = r1[xi]; p11[i] = r1[xi + 1];
            }
        } else {
            for (int i = 0; i < 4; i++) {
                const uint16_t *r0 = (const uint16_t *)(base + (size_t)y0[i] * pitch);
                const uint16_t *r1 = (const uint16_t *)(base + (size_t)(y0[i] + 1) * pitch);
                int32_t xi = x0[i];
                p00[i] = r0[xi]; p10[i] = r0[xi + 1];
                p01[i] = r1[xi]; p11[i] = r1[xi + 1];
            }
        }
    } else {
        int32_t ix0[4], ix1[4], iy0[4], iy1[4];
        SampleTex2D4_ResolveEdge4(x0, y0, w, h, addrU, addrV, ix0, ix1, iy0, iy1);
        for (int i = 0; i < 4; i++) {
            const uint16_t *r0 = (const uint16_t *)(base + (size_t)iy0[i] * pitch);
            const uint16_t *r1 = (const uint16_t *)(base + (size_t)iy1[i] * pitch);
            p00[i] = r0[ix0[i]]; p10[i] = r0[ix1[i]];
            p01[i] = r1[ix0[i]]; p11[i] = r1[ix1[i]];
        }
    }

    uint32x4_t v00 = vld1q_u32(p00);
    uint32x4_t v10 = vld1q_u32(p10);
    uint32x4_t v01 = vld1q_u32(p01);
    uint32x4_t v11 = vld1q_u32(p11);
    uint32x4_t diff = vorrq_u32(vorrq_u32(veorq_u32(v00, v10), veorq_u32(v00, v01)), veorq_u32(v00, v11));
    if (vmaxvq_u32(diff) == 0u) {
        out[0] = vmulq_f32(vcvtq_f32_u32(vandq_u32(v00, mFF)), vInv255);
        out[1] = vmulq_f32(vcvtq_f32_u32(vshrq_n_u32(v00, 8)), vInv255);
    } else {
        float32x4_t r00 = vcvtq_f32_u32(vandq_u32(v00, mFF)), r10 = vcvtq_f32_u32(vandq_u32(v10, mFF));
        float32x4_t r01 = vcvtq_f32_u32(vandq_u32(v01, mFF)), r11 = vcvtq_f32_u32(vandq_u32(v11, mFF));
        float32x4_t rt  = vfmaq_f32(r00, vsubq_f32(r10, r00), wx);
        float32x4_t rb  = vfmaq_f32(r01, vsubq_f32(r11, r01), wx);
        out[0] = vmulq_f32(vfmaq_f32(rt, vsubq_f32(rb, rt), wy), vInv255);

        float32x4_t g00 = vcvtq_f32_u32(vshrq_n_u32(v00, 8)), g10 = vcvtq_f32_u32(vshrq_n_u32(v10, 8));
        float32x4_t g01 = vcvtq_f32_u32(vshrq_n_u32(v01, 8)), g11 = vcvtq_f32_u32(vshrq_n_u32(v11, 8));
        float32x4_t gt  = vfmaq_f32(g00, vsubq_f32(g10, g00), wx);
        float32x4_t gb  = vfmaq_f32(g01, vsubq_f32(g11, g01), wx);
        out[1] = vmulq_f32(vfmaq_f32(gt, vsubq_f32(gb, gt), wy), vInv255);
    }
    out[2] = vZero;
    out[3] = vOne;
}

/* Vectorized 4-pixel hardware FP16->FP32 NEON sampler for R16G16B16A16_FLOAT (fastKind=7) */
static void SampleTex2D4_RGBA16F(
    const SM4_VM4_TEX *tc, uint32_t addrU, uint32_t addrV, int linear,
    float32x4_t uVec, float32x4_t vVec, float32x4_t out[4])
{
    const uint8_t *base = tc->base;
    uint32_t pitch = tc->pitch;
    int32_t w = tc->w, h = tc->h;
    float32x4_t px[4];

    if (!linear) {
        int32x4_t ixv = vcvtq_s32_f32(vrndmq_f32(vmulq_n_f32(uVec, tc->wf)));
        int32x4_t iyv = vcvtq_s32_f32(vrndmq_f32(vmulq_n_f32(vVec, tc->hf)));
        if (addrU >= 3u && addrV >= 3u) {
            ixv = vminq_s32(vmaxq_s32(ixv, vdupq_n_s32(0)), vdupq_n_s32(w - 1));
            iyv = vminq_s32(vmaxq_s32(iyv, vdupq_n_s32(0)), vdupq_n_s32(h - 1));
        }
        int32_t ix[4], iy[4];
        vst1q_s32(ix, ixv);
        vst1q_s32(iy, iyv);
        if (addrU < 3u) { for (int i = 0; i < 4; i++) ix[i] = ApplyAddressMode(ix[i], w, addrU); }
        if (addrV < 3u) { for (int i = 0; i < 4; i++) iy[i] = ApplyAddressMode(iy[i], h, addrV); }
        if (iy[0] == iy[1] && iy[0] == iy[2] && iy[0] == iy[3] &&
            ix[1] == ix[0] + 1 && ix[2] == ix[0] + 2 && ix[3] == ix[0] + 3) {
            uint16x4x4_t h4 = vld4_u16((const uint16_t *)(base + (size_t)iy[0] * pitch) + (size_t)ix[0] * 4u);
            out[0] = vcvt_f32_f16(vreinterpret_f16_u16(h4.val[0]));
            out[1] = vcvt_f32_f16(vreinterpret_f16_u16(h4.val[1]));
            out[2] = vcvt_f32_f16(vreinterpret_f16_u16(h4.val[2]));
            out[3] = vcvt_f32_f16(vreinterpret_f16_u16(h4.val[3]));
            return;
        }
        for (int i = 0; i < 4; i++) {
            const uint16_t *p = (const uint16_t *)(base + (size_t)iy[i] * pitch) + (size_t)ix[i] * 4u;
            px[i] = vcvt_f32_f16(vreinterpret_f16_u16(vld1_u16(p)));
        }
    } else {
        float32x4_t fx  = vfmaq_n_f32(vdupq_n_f32(-0.5f), uVec, tc->wf);
        float32x4_t fy  = vfmaq_n_f32(vdupq_n_f32(-0.5f), vVec, tc->hf);
        float32x4_t flx = vrndmq_f32(fx);
        float32x4_t fly = vrndmq_f32(fy);
        float wxa[4], wya[4];
        vst1q_f32(wxa, vsubq_f32(fx, flx));
        vst1q_f32(wya, vsubq_f32(fy, fly));
        int32x4_t x0v = vcvtq_s32_f32(flx);
        int32x4_t y0v = vcvtq_s32_f32(fly);
        int32_t x0[4], y0[4];
        vst1q_s32(x0, x0v);
        vst1q_s32(y0, y0v);

        int32_t ix0[4], ix1[4], iy0[4], iy1[4];
        if (vminvq_s32(x0v) >= 0 && vmaxvq_s32(x0v) + 1 < w &&
            vminvq_s32(y0v) >= 0 && vmaxvq_s32(y0v) + 1 < h) {
            for (int i = 0; i < 4; i++) {
                ix0[i] = x0[i]; ix1[i] = x0[i] + 1;
                iy0[i] = y0[i]; iy1[i] = y0[i] + 1;
            }
        } else {
            SampleTex2D4_ResolveEdge4(x0, y0, w, h, addrU, addrV, ix0, ix1, iy0, iy1);
        }
        for (int i = 0; i < 4; i++) {
            const uint16_t *r0 = (const uint16_t *)(base + (size_t)iy0[i] * pitch);
            const uint16_t *r1 = (const uint16_t *)(base + (size_t)iy1[i] * pitch);
            float32x4_t c00 = vcvt_f32_f16(vreinterpret_f16_u16(vld1_u16(r0 + (size_t)ix0[i] * 4u)));
            float32x4_t c10 = vcvt_f32_f16(vreinterpret_f16_u16(vld1_u16(r0 + (size_t)ix1[i] * 4u)));
            float32x4_t c01 = vcvt_f32_f16(vreinterpret_f16_u16(vld1_u16(r1 + (size_t)ix0[i] * 4u)));
            float32x4_t c11 = vcvt_f32_f16(vreinterpret_f16_u16(vld1_u16(r1 + (size_t)ix1[i] * 4u)));
            float32x4_t ct  = vfmaq_n_f32(c00, vsubq_f32(c10, c00), wxa[i]);
            float32x4_t cb  = vfmaq_n_f32(c01, vsubq_f32(c11, c01), wxa[i]);
            px[i] = vfmaq_n_f32(ct, vsubq_f32(cb, ct), wya[i]);
        }
    }

    /* Register-only 4x4 AoS -> SoA transpose */
    float32x4_t t0 = vtrn1q_f32(px[0], px[1]);
    float32x4_t t1 = vtrn2q_f32(px[0], px[1]);
    float32x4_t t2 = vtrn1q_f32(px[2], px[3]);
    float32x4_t t3 = vtrn2q_f32(px[2], px[3]);
    out[0] = vreinterpretq_f32_f64(vtrn1q_f64(vreinterpretq_f64_f32(t0), vreinterpretq_f64_f32(t2)));
    out[1] = vreinterpretq_f32_f64(vtrn1q_f64(vreinterpretq_f64_f32(t1), vreinterpretq_f64_f32(t3)));
    out[2] = vreinterpretq_f32_f64(vtrn2q_f64(vreinterpretq_f64_f32(t0), vreinterpretq_f64_f32(t2)));
    out[3] = vreinterpretq_f32_f64(vtrn2q_f64(vreinterpretq_f64_f32(t1), vreinterpretq_f64_f32(t3)));
}

/* Vectorized 4-pixel-wide IEEE-754 ARM64 NEON SoA texture sampler (25x faster blur/acrylic/YUV SAMPLE!) */
static void SampleTex2D4_SoA(
    const SM4_VM4 *vm, uint32_t tSlot, uint32_t sSlot,
    int8_t texOffU, int8_t texOffV,
    float32x4_t uVec, float32x4_t vVec,
    float32x4_t out[4])
{
    const float32x4_t vZero = vdupq_n_f32(0.0f);
    const float32x4_t vOne  = vdupq_n_f32(1.0f);
    if (tSlot >= 16u) {
        out[0] = vZero; out[1] = vZero; out[2] = vZero; out[3] = vOne;
        return;
    }
    const SM4_VM4_TEX *tc = &vm->texCache[tSlot];
    if (!tc->base) {
        out[0] = vZero; out[1] = vZero; out[2] = vZero; out[3] = vOne;
        return;
    }
    const SM4_VM4_SAMP *sc = (sSlot < 16u) ? &vm->sampCache[sSlot] : NULL;
    int32_t w = tc->w;
    int32_t h = tc->h;
    if (texOffU != 0) uVec = vaddq_f32(uVec, vdupq_n_f32((float)texOffU * tc->invW));
    if (texOffV != 0) vVec = vaddq_f32(vVec, vdupq_n_f32((float)texOffV * tc->invH));

    uint32_t addrU = sc ? (uint32_t)sc->addrU : 3u;
    uint32_t addrV = sc ? (uint32_t)sc->addrV : 3u;
    int linear     = sc ? (int)sc->linear : 1;

    /* Fast NEON paths: 1..3=BGRA/BGRX/RGBA, 4..5=A8/R8(NV12 Y), 6=R8G8(NV12 UV), 7=RGBA16F */
    if (tc->fastKind != 0u) {
        int borderOut = 0;
        if (sc && sc->isBorder) {
            float padU = linear ? (0.5f * tc->invW) : 0.0f;
            float padV = linear ? (0.5f * tc->invH) : 0.0f;
            if (addrU == 4u && (vminvq_f32(uVec) < padU || vmaxvq_f32(uVec) > 1.0f - padU)) borderOut = 1;
            if (addrV == 4u && (vminvq_f32(vVec) < padV || vmaxvq_f32(vVec) > 1.0f - padV)) borderOut = 1;
        }
        if (!borderOut) {
            if (tc->fastKind == 4u || tc->fastKind == 5u) {
                SampleTex2D4_8Bit(tc, addrU, addrV, linear, uVec, vVec, out);
                return;
            }
            if (tc->fastKind == 6u) {
                SampleTex2D4_RG8(tc, addrU, addrV, linear, uVec, vVec, out);
                return;
            }
            if (tc->fastKind == 7u) {
                SampleTex2D4_RGBA16F(tc, addrU, addrV, linear, uVec, vVec, out);
                return;
            }
            int isRgba  = (tc->fastKind == 3u);
            int noAlpha = (tc->fastKind == 2u);
            const uint8_t *base = tc->base;
            uint32_t pitch = tc->pitch;
            const float32x4_t vInv255 = vdupq_n_f32(1.0f / 255.0f);

            if (!linear) {
                int32x4_t ixv = vcvtq_s32_f32(vrndmq_f32(vmulq_n_f32(uVec, tc->wf)));
                int32x4_t iyv = vcvtq_s32_f32(vrndmq_f32(vmulq_n_f32(vVec, tc->hf)));
                if (addrU >= 3u && addrV >= 3u) {
                    ixv = vminq_s32(vmaxq_s32(ixv, vdupq_n_s32(0)), vdupq_n_s32(w - 1));
                    iyv = vminq_s32(vmaxq_s32(iyv, vdupq_n_s32(0)), vdupq_n_s32(h - 1));
                }
                int32_t ix[4], iy[4];
                vst1q_s32(ix, ixv);
                vst1q_s32(iy, iyv);
                if (addrU < 3u) { for (int i = 0; i < 4; i++) ix[i] = ApplyAddressMode(ix[i], w, addrU); }
                if (addrV < 3u) { for (int i = 0; i < 4; i++) iy[i] = ApplyAddressMode(iy[i], h, addrV); }
                uint32x4_t vp;
                if (iy[0] == iy[1] && iy[0] == iy[2] && iy[0] == iy[3] &&
                    ix[1] == ix[0] + 1 && ix[2] == ix[0] + 2 && ix[3] == ix[0] + 3) {
                    vp = vld1q_u32((const uint32_t *)(base + (size_t)iy[0] * pitch) + ix[0]);
                } else {
                    uint32_t tmp[4] = {
                        ((const uint32_t *)(base + (size_t)iy[0] * pitch))[ix[0]],
                        ((const uint32_t *)(base + (size_t)iy[1] * pitch))[ix[1]],
                        ((const uint32_t *)(base + (size_t)iy[2] * pitch))[ix[2]],
                        ((const uint32_t *)(base + (size_t)iy[3] * pitch))[ix[3]]
                    };
                    vp = vld1q_u32(tmp);
                }
                float32x4_t r, g, b, a;
                Unpack4Pix32SoA(vp, isRgba, noAlpha, &r, &g, &b, &a);
                out[0] = vmulq_f32(r, vInv255);
                out[1] = vmulq_f32(g, vInv255);
                out[2] = vmulq_f32(b, vInv255);
                out[3] = noAlpha ? vOne : vmulq_f32(a, vInv255);
                return;
            }

            float32x4_t fx  = vfmaq_n_f32(vdupq_n_f32(-0.5f), uVec, tc->wf);
            float32x4_t fy  = vfmaq_n_f32(vdupq_n_f32(-0.5f), vVec, tc->hf);
            float32x4_t flx = vrndmq_f32(fx);
            float32x4_t fly = vrndmq_f32(fy);
            float32x4_t wx  = vsubq_f32(fx, flx);
            float32x4_t wy  = vsubq_f32(fy, fly);
            int32x4_t   x0v = vcvtq_s32_f32(flx);
            int32x4_t   y0v = vcvtq_s32_f32(fly);
            int32_t x0[4], y0[4];
            vst1q_s32(x0, x0v);
            vst1q_s32(y0, y0v);

            uint32_t p00[4], p10[4], p01[4], p11[4];
            int minX0 = vminvq_s32(x0v), maxX0 = vmaxvq_s32(x0v);
            int minY0 = vminvq_s32(y0v), maxY0 = vmaxvq_s32(y0v);
            if (minX0 >= 0 && maxX0 + 1 < w && minY0 >= 0 && maxY0 + 1 < h) {
                int contigRow = (minY0 == maxY0 &&
                                 x0[1] == x0[0] + 1 && x0[2] == x0[0] + 2 && x0[3] == x0[0] + 3);
                /* 1D-aligned separable blur fast paths: cut memory loads & unpacks by 2x-4x! */
                float maxWy = vmaxvq_f32(wy);
                float maxWx = vmaxvq_f32(wx);
                if (maxWy < 1e-4f) {
                    const uint32_t *r0 = (const uint32_t *)(base + (size_t)minY0 * pitch);
                    uint32x4_t v00, v10;
                    if (contigRow) {
                        v00 = vld1q_u32(r0 + x0[0]);
                        if (maxWx < 1e-4f) {
                            float32x4_t r, g, b, a;
                            Unpack4Pix32SoA(v00, isRgba, noAlpha, &r, &g, &b, &a);
                            out[0] = vmulq_f32(r, vInv255);
                            out[1] = vmulq_f32(g, vInv255);
                            out[2] = vmulq_f32(b, vInv255);
                            out[3] = noAlpha ? vOne : vmulq_f32(a, vInv255);
                            return;
                        }
                        v10 = vld1q_u32(r0 + x0[0] + 1);
                    } else {
                        if (minY0 == maxY0) {
                            for (int i = 0; i < 4; i++) {
                                int32_t xi = x0[i];
                                p00[i] = r0[xi];
                                p10[i] = r0[xi + 1];
                            }
                        } else {
                            for (int i = 0; i < 4; i++) {
                                const uint32_t *ri = (const uint32_t *)(base + (size_t)y0[i] * pitch);
                                p00[i] = ri[x0[i]];
                                p10[i] = ri[x0[i] + 1];
                            }
                        }
                        v00 = vld1q_u32(p00);
                        if (maxWx < 1e-4f) {
                            float32x4_t r, g, b, a;
                            Unpack4Pix32SoA(v00, isRgba, noAlpha, &r, &g, &b, &a);
                            out[0] = vmulq_f32(r, vInv255);
                            out[1] = vmulq_f32(g, vInv255);
                            out[2] = vmulq_f32(b, vInv255);
                            out[3] = noAlpha ? vOne : vmulq_f32(a, vInv255);
                            return;
                        }
                        v10 = vld1q_u32(p10);
                    }
                    float32x4_t r00, g00, b00, a00, r10, g10, b10, a10;
                    Unpack4Pix32SoA(v00, isRgba, noAlpha, &r00, &g00, &b00, &a00);
                    Unpack4Pix32SoA(v10, isRgba, noAlpha, &r10, &g10, &b10, &a10);
                    out[0] = vmulq_f32(vfmaq_f32(r00, vsubq_f32(r10, r00), wx), vInv255);
                    out[1] = vmulq_f32(vfmaq_f32(g00, vsubq_f32(g10, g00), wx), vInv255);
                    out[2] = vmulq_f32(vfmaq_f32(b00, vsubq_f32(b10, b00), wx), vInv255);
                    out[3] = noAlpha ? vOne : vmulq_f32(vfmaq_f32(a00, vsubq_f32(a10, a00), wx), vInv255);
                    return;
                }
                if (maxWx < 1e-4f) {
                    uint32x4_t v00, v01;
                    if (contigRow) {
                        const uint32_t *r0 = (const uint32_t *)(base + (size_t)minY0 * pitch);
                        const uint32_t *r1 = (const uint32_t *)(base + (size_t)(minY0 + 1) * pitch);
                        v00 = vld1q_u32(r0 + x0[0]);
                        v01 = vld1q_u32(r1 + x0[0]);
                    } else {
                        if (minY0 == maxY0) {
                            const uint32_t *r0 = (const uint32_t *)(base + (size_t)minY0 * pitch);
                            const uint32_t *r1 = (const uint32_t *)(base + (size_t)(minY0 + 1) * pitch);
                            for (int i = 0; i < 4; i++) {
                                int32_t xi = x0[i];
                                p00[i] = r0[xi];
                                p01[i] = r1[xi];
                            }
                        } else {
                            for (int i = 0; i < 4; i++) {
                                int32_t xi = x0[i], yi = y0[i];
                                p00[i] = ((const uint32_t *)(base + (size_t)yi * pitch))[xi];
                                p01[i] = ((const uint32_t *)(base + (size_t)(yi + 1) * pitch))[xi];
                            }
                        }
                        v00 = vld1q_u32(p00);
                        v01 = vld1q_u32(p01);
                    }
                    float32x4_t r00, g00, b00, a00, r01, g01, b01, a01;
                    Unpack4Pix32SoA(v00, isRgba, noAlpha, &r00, &g00, &b00, &a00);
                    Unpack4Pix32SoA(v01, isRgba, noAlpha, &r01, &g01, &b01, &a01);
                    out[0] = vmulq_f32(vfmaq_f32(r00, vsubq_f32(r01, r00), wy), vInv255);
                    out[1] = vmulq_f32(vfmaq_f32(g00, vsubq_f32(g01, g00), wy), vInv255);
                    out[2] = vmulq_f32(vfmaq_f32(b00, vsubq_f32(b01, b00), wy), vInv255);
                    out[3] = noAlpha ? vOne : vmulq_f32(vfmaq_f32(a00, vsubq_f32(a01, a00), wy), vInv255);
                    return;
                }
                if (contigRow) {
                    const uint32_t *r0 = (const uint32_t *)(base + (size_t)minY0 * pitch) + x0[0];
                    const uint32_t *r1 = (const uint32_t *)(base + (size_t)(minY0 + 1) * pitch) + x0[0];
                    uint32x4_t v00 = vld1q_u32(r0);
                    uint32x4_t v10 = vld1q_u32(r0 + 1);
                    uint32x4_t v01 = vld1q_u32(r1);
                    uint32x4_t v11 = vld1q_u32(r1 + 1);
                    uint32x4_t diff = vorrq_u32(vorrq_u32(veorq_u32(v00, v10), veorq_u32(v00, v01)), veorq_u32(v00, v11));
                    if (vmaxvq_u32(diff) == 0u) {
                        float32x4_t r, g, b, a;
                        Unpack4Pix32SoA(v00, isRgba, noAlpha, &r, &g, &b, &a);
                        out[0] = vmulq_f32(r, vInv255);
                        out[1] = vmulq_f32(g, vInv255);
                        out[2] = vmulq_f32(b, vInv255);
                        out[3] = noAlpha ? vOne : vmulq_f32(a, vInv255);
                        return;
                    }
                    float32x4_t r00, g00, b00, a00, r10, g10, b10, a10;
                    float32x4_t r01, g01, b01, a01, r11, g11, b11, a11;
                    Unpack4Pix32SoA(v00, isRgba, noAlpha, &r00, &g00, &b00, &a00);
                    Unpack4Pix32SoA(v10, isRgba, noAlpha, &r10, &g10, &b10, &a10);
                    Unpack4Pix32SoA(v01, isRgba, noAlpha, &r01, &g01, &b01, &a01);
                    Unpack4Pix32SoA(v11, isRgba, noAlpha, &r11, &g11, &b11, &a11);
                    float32x4_t rt = vfmaq_f32(r00, vsubq_f32(r10, r00), wx);
                    float32x4_t rb = vfmaq_f32(r01, vsubq_f32(r11, r01), wx);
                    out[0] = vmulq_f32(vfmaq_f32(rt, vsubq_f32(rb, rt), wy), vInv255);
                    float32x4_t gt = vfmaq_f32(g00, vsubq_f32(g10, g00), wx);
                    float32x4_t gb = vfmaq_f32(g01, vsubq_f32(g11, g01), wx);
                    out[1] = vmulq_f32(vfmaq_f32(gt, vsubq_f32(gb, gt), wy), vInv255);
                    float32x4_t bt = vfmaq_f32(b00, vsubq_f32(b10, b00), wx);
                    float32x4_t bb = vfmaq_f32(b01, vsubq_f32(b11, b01), wx);
                    out[2] = vmulq_f32(vfmaq_f32(bt, vsubq_f32(bb, bt), wy), vInv255);
                    if (noAlpha) {
                        out[3] = vOne;
                    } else {
                        float32x4_t at = vfmaq_f32(a00, vsubq_f32(a10, a00), wx);
                        float32x4_t ab = vfmaq_f32(a01, vsubq_f32(a11, a01), wx);
                        out[3] = vmulq_f32(vfmaq_f32(at, vsubq_f32(ab, at), wy), vInv255);
                    }
                    return;
                }
                if (minY0 == maxY0) {
                    /* Ultra-hot horizontal blur/scanline path: all 4 pixels share the exact same 2 rows! */
                    const uint32_t *r0 = (const uint32_t *)(base + (size_t)minY0 * pitch);
                    const uint32_t *r1 = (const uint32_t *)(base + (size_t)(minY0 + 1) * pitch);
                    for (int i = 0; i < 4; i++) {
                        int32_t xi = x0[i];
                        p00[i] = r0[xi]; p10[i] = r0[xi + 1];
                        p01[i] = r1[xi]; p11[i] = r1[xi + 1];
                    }
                } else {
                    for (int i = 0; i < 4; i++) {
                        int32_t xi = x0[i], yi = y0[i];
                        const uint32_t *r0 = (const uint32_t *)(base + (size_t)yi * pitch);
                        const uint32_t *r1 = (const uint32_t *)(base + (size_t)(yi + 1) * pitch);
                        p00[i] = r0[xi]; p10[i] = r0[xi + 1];
                        p01[i] = r1[xi]; p11[i] = r1[xi + 1];
                    }
                }
            } else {
                for (int i = 0; i < 4; i++) {
                    int32_t ix0, ix1, iy0, iy1;
                    if (addrU >= 3u) {
                        ix0 = (x0[i] < 0) ? 0 : ((x0[i] >= w) ? (w - 1) : x0[i]);
                        ix1 = (x0[i] + 1 < 0) ? 0 : ((x0[i] + 1 >= w) ? (w - 1) : (x0[i] + 1));
                    } else {
                        ix0 = ApplyAddressMode(x0[i], w, addrU);
                        ix1 = ApplyAddressMode(x0[i] + 1, w, addrU);
                    }
                    if (addrV >= 3u) {
                        iy0 = (y0[i] < 0) ? 0 : ((y0[i] >= h) ? (h - 1) : y0[i]);
                        iy1 = (y0[i] + 1 < 0) ? 0 : ((y0[i] + 1 >= h) ? (h - 1) : (y0[i] + 1));
                    } else {
                        iy0 = ApplyAddressMode(y0[i], h, addrV);
                        iy1 = ApplyAddressMode(y0[i] + 1, h, addrV);
                    }
                    const uint32_t *r0 = (const uint32_t *)(base + (size_t)iy0 * pitch);
                    const uint32_t *r1 = (const uint32_t *)(base + (size_t)iy1 * pitch);
                    p00[i] = r0[ix0]; p10[i] = r0[ix1];
                    p01[i] = r1[ix0]; p11[i] = r1[ix1];
                }
            }

            uint32x4_t v00 = vld1q_u32(p00);
            uint32x4_t v10 = vld1q_u32(p10);
            uint32x4_t v01 = vld1q_u32(p01);
            uint32x4_t v11 = vld1q_u32(p11);

            /* Flat-region early out: skip 3 corners & bilinear math when all 4 corners are identical! */
            uint32x4_t diff = vorrq_u32(vorrq_u32(veorq_u32(v00, v10), veorq_u32(v00, v01)), veorq_u32(v00, v11));
            if (vmaxvq_u32(diff) == 0u) {
                float32x4_t r, g, b, a;
                Unpack4Pix32SoA(v00, isRgba, noAlpha, &r, &g, &b, &a);
                out[0] = vmulq_f32(r, vInv255);
                out[1] = vmulq_f32(g, vInv255);
                out[2] = vmulq_f32(b, vInv255);
                out[3] = noAlpha ? vOne : vmulq_f32(a, vInv255);
                return;
            }

            float32x4_t r00, g00, b00, a00, r10, g10, b10, a10;
            float32x4_t r01, g01, b01, a01, r11, g11, b11, a11;
            Unpack4Pix32SoA(v00, isRgba, noAlpha, &r00, &g00, &b00, &a00);
            Unpack4Pix32SoA(v10, isRgba, noAlpha, &r10, &g10, &b10, &a10);
            Unpack4Pix32SoA(v01, isRgba, noAlpha, &r01, &g01, &b01, &a01);
            Unpack4Pix32SoA(v11, isRgba, noAlpha, &r11, &g11, &b11, &a11);

            float32x4_t rt = vfmaq_f32(r00, vsubq_f32(r10, r00), wx);
            float32x4_t rb = vfmaq_f32(r01, vsubq_f32(r11, r01), wx);
            out[0] = vmulq_f32(vfmaq_f32(rt, vsubq_f32(rb, rt), wy), vInv255);

            float32x4_t gt = vfmaq_f32(g00, vsubq_f32(g10, g00), wx);
            float32x4_t gb = vfmaq_f32(g01, vsubq_f32(g11, g01), wx);
            out[1] = vmulq_f32(vfmaq_f32(gt, vsubq_f32(gb, gt), wy), vInv255);

            float32x4_t bt = vfmaq_f32(b00, vsubq_f32(b10, b00), wx);
            float32x4_t bb = vfmaq_f32(b01, vsubq_f32(b11, b01), wx);
            out[2] = vmulq_f32(vfmaq_f32(bt, vsubq_f32(bb, bt), wy), vInv255);

            if (noAlpha) {
                out[3] = vOne;
            } else {
                float32x4_t at = vfmaq_f32(a00, vsubq_f32(a10, a00), wx);
                float32x4_t ab = vfmaq_f32(a01, vsubq_f32(a11, a01), wx);
                out[3] = vmulq_f32(vfmaq_f32(at, vsubq_f32(ab, at), wy), vInv255);
            }
            return;
        }
    }

    /* Fallback for exotic formats (A8/R8/FP16/BC1..3/R10G10B10A2) or BORDER out-of-range */
    const HTN11_SRV *srv = vm->srvs[tSlot];
    if (!srv || !srv->pRes) {
        out[0] = vZero; out[1] = vZero; out[2] = vZero; out[3] = vOne;
        return;
    }
    const HTN11_RESOURCE *tex = srv->pRes;
    const HTN11_SAMPLER *samp = (sSlot < 16u) ? vm->samps[sSlot] : NULL;
    float uArr[4], vArr[4], px[16];
    vst1q_f32(uArr, uVec);
    vst1q_f32(vArr, vVec);
    SampleTex2DSub(tex, srv->MostDetailedMip, srv->FirstArraySlice, srv->Format, samp, uArr[0], vArr[0], &px[0]);
    SampleTex2DSub(tex, srv->MostDetailedMip, srv->FirstArraySlice, srv->Format, samp, uArr[1], vArr[1], &px[4]);
    SampleTex2DSub(tex, srv->MostDetailedMip, srv->FirstArraySlice, srv->Format, samp, uArr[2], vArr[2], &px[8]);
    SampleTex2DSub(tex, srv->MostDetailedMip, srv->FirstArraySlice, srv->Format, samp, uArr[3], vArr[3], &px[12]);
    float32x4x4_t raw = vld4q_f32(px);
    out[0] = raw.val[0]; out[1] = raw.val[1]; out[2] = raw.val[2]; out[3] = raw.val[3];
}

static void Htn11JitSample4(SM4_VM4 *vm, uint32_t tSlot, uint32_t sSlot, uint32_t offPacked)
{
    int8_t offU = (int8_t)(offPacked & 0xFFu);
    int8_t offV = (int8_t)((offPacked >> 8) & 0xFFu);
    SampleTex2D4_SoA(vm, tSlot, sSlot, offU, offV, vm->jitIo[0], vm->jitIo[1], vm->jitIo);
}

static void Htn11JitExp2_4(SM4_VM4 *vm, uint32_t slot)
{
    vm->jitIo[slot & 3u] = Htn11FastExp2_4(vm->jitIo[slot & 3u]);
}

static void Htn11JitLog2_4(SM4_VM4 *vm, uint32_t slot)
{
    vm->jitIo[slot & 3u] = Htn11FastLog2_4(vm->jitIo[slot & 3u]);
}

static void Htn11JitLd4(SM4_VM4 *vm, uint32_t tSlot, uint32_t offPacked)
{
    int8_t offU = (int8_t)(offPacked & 0xFFu);
    int8_t offV = (int8_t)((offPacked >> 8) & 0xFFu);
    int32_t xs[4], ys[4], ms[4];
    vst1q_s32(xs, vreinterpretq_s32_f32(vm->jitIo[0]));
    vst1q_s32(ys, vreinterpretq_s32_f32(vm->jitIo[1]));
    vst1q_s32(ms, vreinterpretq_s32_f32(vm->jitIo[2]));

    /* Fast NEON mip-0 path via pre-cached SM4_VM4_TEX (accelerates D2D1 18-LD / ClearType shaders) */
    if (tSlot < 16u && (ms[0] | ms[1] | ms[2] | ms[3]) == 0) {
        const SM4_VM4_TEX *tc = &vm->texCache[tSlot];
        if (tc->base && tc->fastKind >= 1u && tc->fastKind <= 5u) {
            const uint8_t *base = tc->base;
            uint32_t pitch = tc->pitch;
            int32_t w = tc->w, h = tc->h;
            const float32x4_t vInv255 = vdupq_n_f32(1.0f / 255.0f);
            if (tc->fastKind <= 3u) {
                uint32_t pix[4] = { 0u, 0u, 0u, 0u };
                uint32_t valid[4] = { 0u, 0u, 0u, 0u };
                for (int i = 0; i < 4; i++) {
                    int32_t lx = xs[i] + offU, ly = ys[i] + offV;
                    if ((uint32_t)lx < (uint32_t)w && (uint32_t)ly < (uint32_t)h) {
                        pix[i]   = ((const uint32_t *)(base + (size_t)ly * pitch))[lx];
                        valid[i] = 0xFFFFFFFFu;
                    }
                }
                float32x4_t r, g, b, a;
                Unpack4Pix32SoA(vld1q_u32(pix), tc->fastKind == 3u, tc->fastKind == 2u, &r, &g, &b, &a);
                uint32x4_t vmMask = vld1q_u32(valid);
                vm->jitIo[0] = vmulq_f32(r, vInv255);
                vm->jitIo[1] = vmulq_f32(g, vInv255);
                vm->jitIo[2] = vmulq_f32(b, vInv255);
                vm->jitIo[3] = vreinterpretq_f32_u32(vandq_u32(
                    vreinterpretq_u32_f32((tc->fastKind == 2u) ? vdupq_n_f32(1.0f) : vmulq_f32(a, vInv255)),
                    vmMask));
                return;
            } else {
                uint32_t raw8[4] = { 0u, 0u, 0u, 0u };
                uint32_t valid[4] = { 0u, 0u, 0u, 0u };
                for (int i = 0; i < 4; i++) {
                    int32_t lx = xs[i] + offU, ly = ys[i] + offV;
                    if ((uint32_t)lx < (uint32_t)w && (uint32_t)ly < (uint32_t)h) {
                        raw8[i]  = base[(size_t)ly * pitch + (size_t)lx];
                        valid[i] = 0xFFFFFFFFu;
                    }
                }
                float32x4_t vf = vmulq_f32(vcvtq_f32_u32(vld1q_u32(raw8)), vInv255);
                const float32x4_t vZ = vdupq_n_f32(0.0f);
                if (tc->fastKind == 4u) {
                    vm->jitIo[0] = vZ; vm->jitIo[1] = vZ; vm->jitIo[2] = vZ; vm->jitIo[3] = vf;
                } else {
                    uint32x4_t vmMask = vld1q_u32(valid);
                    vm->jitIo[0] = vf; vm->jitIo[1] = vZ; vm->jitIo[2] = vZ;
                    vm->jitIo[3] = vreinterpretq_f32_u32(vandq_u32(vreinterpretq_u32_f32(vdupq_n_f32(1.0f)), vmMask));
                }
                return;
            }
        }
    }

    const HTN11_SRV *srv = (tSlot < 16u) ? vm->srvs[tSlot] : NULL;
    float outPx[16];
    memset(outPx, 0, sizeof(outPx));
    if (srv && srv->pRes && srv->pRes->Magic == HTN11_RESOURCE_MAGIC) {
        int isBuf = (srv->Dimension == D3D10DDIRESOURCE_BUFFER ||
                     srv->Dimension == D3D11DDIRESOURCE_BUFFEREX ||
                     srv->pRes->Dimension == D3D10DDIRESOURCE_BUFFER ||
                     srv->pRes->Dimension == D3D11DDIRESOURCE_BUFFEREX);
        int is1D  = (srv->Dimension == D3D10DDIRESOURCE_TEXTURE1D ||
                     srv->pRes->Dimension == D3D10DDIRESOURCE_TEXTURE1D);
        for (int i = 0; i < 4; i++) {
            HTN11_VEC4 v = { { { 0.0f, 0.0f, 0.0f, 0.0f } } };
            if (isBuf) {
                ReadBufferElement(srv, xs[i], &v);
            } else {
                int32_t mipOff = is1D ? ys[i] : ms[i];
                if (mipOff < 0) mipOff = 0;
                uint32_t mip = srv->MostDetailedMip + (uint32_t)mipOff;
                uint32_t subW = 0u, subH = 0u;
                if (Htn11GetSubresourceSliceView(srv->pRes, mip, srv->FirstArraySlice, srv->Format, NULL, &subW, &subH, NULL)) {
                    int32_t lx = xs[i] + offU;
                    int32_t ly = is1D ? 0 : (ys[i] + offV);
                    if (lx >= 0 && ly >= 0 && (uint32_t)lx < subW && (uint32_t)ly < subH) {
                        ReadTexelSub(srv->pRes, mip, srv->FirstArraySlice, srv->Format, lx, ly, &v);
                    }
                }
            }
            memcpy(&outPx[i * 4], v.f, 16u);
        }
    }
    float32x4x4_t raw = vld4q_f32(outPx);
    vm->jitIo[0] = raw.val[0]; vm->jitIo[1] = raw.val[1];
    vm->jitIo[2] = raw.val[2]; vm->jitIo[3] = raw.val[3];
}

static void Htn11JitResInfo4(SM4_VM4 *vm, uint32_t tSlot, uint32_t retType)
{
    int32_t mipIn = vgetq_lane_s32(vreinterpretq_s32_f32(vm->jitIo[0]), 0);
    const HTN11_SRV *srv = (tSlot < 16u) ? vm->srvs[tSlot] : NULL;
    uint32_t w = 1u, h = 1u, dp = 1u, mips = 1u;
    if (srv && srv->pRes && srv->pRes->Magic == HTN11_RESOURCE_MAGIC) {
        int isBuf = (srv->Dimension == D3D10DDIRESOURCE_BUFFER ||
                     srv->Dimension == D3D11DDIRESOURCE_BUFFEREX ||
                     srv->pRes->Dimension == D3D10DDIRESOURCE_BUFFER ||
                     srv->pRes->Dimension == D3D11DDIRESOURCE_BUFFEREX);
        if (isBuf) {
            w = srv->NumElements ? srv->NumElements : srv->pRes->Width;
        } else {
            uint32_t qMip = srv->MostDetailedMip + (uint32_t)(mipIn > 0 ? mipIn : 0);
            Htn11GetSubresourceSliceView(srv->pRes, qMip, srv->FirstArraySlice, srv->Format, NULL, &w, &h, NULL);
            dp = srv->pRes->Depth;
            mips = srv->pRes->MipLevels;
        }
    }
    if (retType == 2u) {
        vm->jitIo[0] = vreinterpretq_f32_u32(vdupq_n_u32(w));
        vm->jitIo[1] = vreinterpretq_f32_u32(vdupq_n_u32(h));
        vm->jitIo[2] = vreinterpretq_f32_u32(vdupq_n_u32(dp));
        vm->jitIo[3] = vreinterpretq_f32_u32(vdupq_n_u32(mips));
    } else if (retType == 1u) {
        vm->jitIo[0] = vdupq_n_f32(w ? (1.0f / (float)w) : 0.0f);
        vm->jitIo[1] = vdupq_n_f32(h ? (1.0f / (float)h) : 0.0f);
        vm->jitIo[2] = vdupq_n_f32(dp ? (1.0f / (float)dp) : 0.0f);
        vm->jitIo[3] = vdupq_n_f32((float)mips);
    } else {
        vm->jitIo[0] = vdupq_n_f32((float)w);
        vm->jitIo[1] = vdupq_n_f32((float)h);
        vm->jitIo[2] = vdupq_n_f32((float)dp);
        vm->jitIo[3] = vdupq_n_f32((float)mips);
    }
}

static void Htn11JitSinCos4(SM4_VM4 *vm, uint32_t mask)
{
    for (int k = 0; k < 4; k++) {
        if (!(mask & (1u << k))) continue;
        float a[4], sv[4], cv[4];
        vst1q_f32(a, vm->jitIo[k]);
        for (int i = 0; i < 4; i++) {
            sv[i] = sinf(a[i]);
            cv[i] = cosf(a[i]);
        }
        vm->jitIo[k]  = vld1q_f32(sv);
        vm->jitIo2[k] = vld1q_f32(cv);
    }
}

static const void * const g_Htn11JitHelpers[6] = {
    (const void *)Htn11JitSample4,
    (const void *)Htn11JitExp2_4,
    (const void *)Htn11JitLog2_4,
    (const void *)Htn11JitLd4,
    (const void *)Htn11JitResInfo4,
    (const void *)Htn11JitSinCos4,
};

static inline float32x4_t ReadOpnd4Ch(const SM4_VM4 *vm, const HTN11_OPND *op, int ch, int applyMods)
{
    uint32_t s = (op->flags & HTN11_OPND_IDSWZ) ? (uint32_t)ch : (uint32_t)op->swz[ch];
    float32x4_t v = vdupq_n_f32(0.0f);
    switch (op->type) {
    case SM4_OPERAND_TEMP:
        if (op->idx0 < 32u) v = vm->r[op->idx0][s];
        break;
    case SM4_OPERAND_INPUT:
        if (op->idx0 < HTN11_MAX_REGS) v = vm->in[op->idx0][s];
        break;
    case SM4_OPERAND_OUTPUT:
        if (op->idx0 < 2u) v = vm->out[op->idx0][s];
        break;
    case SM4_OPERAND_IMMEDIATE32:
        if (vm->imms && op->idx0 < vm->numImms) v = vdupq_n_f32(vm->imms[op->idx0].f[ch]);
        break;
    case SM4_OPERAND_CONSTANT_BUFFER:
        if (op->idx0 < 14u && op->idx1 < vm->cbMaxVec[op->idx0]) {
            v = vdupq_n_f32(vm->cbPtr[op->idx0][op->idx1].f[s]);
        }
        break;
    case SM4_OPERAND_IMMEDIATE_CB:
        if (vm->sh->IcbData && op->idx0 < vm->sh->IcbVecCount) {
            v = vdupq_n_f32(vm->sh->IcbData[op->idx0 * 4u + s]);
        }
        break;
    default:
        break;
    }
    if (applyMods) {
        if (op->flags & HTN11_OPND_ABS) v = vabsq_f32(v);
        if (op->flags & HTN11_OPND_NEG) v = vnegq_f32(v);
    }
    return v;
}

/* Commit buffered 4-channel results AFTER all reads (eliminates in-place cross-channel swizzle hazards!) */
static inline void CommitOpnd4(SM4_VM4 *vm, const HTN11_OPND *dst, const float32x4_t res[4], int sat)
{
    uint32_t mask = dst->mask;
    float32x4_t *target = NULL;
    if (dst->type == SM4_OPERAND_TEMP && dst->idx0 < 32u) {
        target = vm->r[dst->idx0];
    } else if (dst->type == SM4_OPERAND_OUTPUT && dst->idx0 < 2u) {
        target = vm->out[dst->idx0];
    }
    if (!target) return;
    if (sat) {
        const float32x4_t vZero = vdupq_n_f32(0.0f);
        const float32x4_t vOne  = vdupq_n_f32(1.0f);
        for (int k = 0; k < 4; k++) {
            if (mask & (1u << k)) target[k] = vminq_f32(vmaxq_f32(res[k], vZero), vOne);
        }
    } else {
        for (int k = 0; k < 4; k++) {
            if (mask & (1u << k)) target[k] = res[k];
        }
    }
}

static void ExecuteShader4(SM4_VM4 *vm)
{
    const HTN11_SHADER *sh = vm->sh;
    const HTN11_INSN *insns = (const HTN11_INSN *)sh->Insns;
    uint32_t nInsns = sh->NumInsns;
    const float32x4_t vZero = vdupq_n_f32(0.0f);
    const float32x4_t vOne  = vdupq_n_f32(1.0f);

    for (uint32_t ip = 0u; ip < nInsns; ip++) {
        const HTN11_INSN *ins = &insns[ip];
        uint32_t mask = ins->dst.mask;
        int sat = ins->sat;
        float32x4_t out4[4];

        switch (ins->op) {
        case SM4_OP_NOP:
            break;

        case SM4_OP_RET:
            return;

        case SM4_OP_MOV:
            for (int k = 0; k < 4; k++) {
                if (mask & (1u << k)) out4[k] = ReadOpnd4Ch(vm, &ins->src[0], k, 1);
            }
            CommitOpnd4(vm, &ins->dst, out4, sat);
            break;

        case SM4_OP_MOVC:
            for (int k = 0; k < 4; k++) {
                if (mask & (1u << k)) {
                    uint32x4_t cv = vreinterpretq_u32_f32(ReadOpnd4Ch(vm, &ins->src[0], k, 0));
                    uint32x4_t m  = vmvnq_u32(vceqq_u32(cv, vdupq_n_u32(0u)));
                    float32x4_t a = ReadOpnd4Ch(vm, &ins->src[1], k, 1);
                    float32x4_t b = ReadOpnd4Ch(vm, &ins->src[2], k, 1);
                    out4[k] = vbslq_f32(m, a, b);
                }
            }
            CommitOpnd4(vm, &ins->dst, out4, sat);
            break;

        case SM4_OP_ADD:
            for (int k = 0; k < 4; k++) {
                if (mask & (1u << k)) {
                    out4[k] = vaddq_f32(ReadOpnd4Ch(vm, &ins->src[0], k, 1), ReadOpnd4Ch(vm, &ins->src[1], k, 1));
                }
            }
            CommitOpnd4(vm, &ins->dst, out4, sat);
            break;

        case SM4_OP_MUL:
            for (int k = 0; k < 4; k++) {
                if (mask & (1u << k)) {
                    out4[k] = vmulq_f32(ReadOpnd4Ch(vm, &ins->src[0], k, 1), ReadOpnd4Ch(vm, &ins->src[1], k, 1));
                }
            }
            CommitOpnd4(vm, &ins->dst, out4, sat);
            break;

        case SM4_OP_MAD:
            for (int k = 0; k < 4; k++) {
                if (mask & (1u << k)) {
                    float32x4_t a = ReadOpnd4Ch(vm, &ins->src[0], k, 1);
                    float32x4_t b = ReadOpnd4Ch(vm, &ins->src[1], k, 1);
                    float32x4_t c = ReadOpnd4Ch(vm, &ins->src[2], k, 1);
                    out4[k] = vfmaq_f32(c, a, b);
                }
            }
            CommitOpnd4(vm, &ins->dst, out4, sat);
            break;

        case SM4_OP_DIV:
            for (int k = 0; k < 4; k++) {
                if (mask & (1u << k)) {
                    float32x4_t a  = ReadOpnd4Ch(vm, &ins->src[0], k, 1);
                    float32x4_t b  = ReadOpnd4Ch(vm, &ins->src[1], k, 1);
                    uint32x4_t  nz = vmvnq_u32(vceqq_f32(b, vZero));
                    float32x4_t sb = vbslq_f32(nz, b, vOne);
                    out4[k] = vbslq_f32(nz, vdivq_f32(a, sb), vZero);
                }
            }
            CommitOpnd4(vm, &ins->dst, out4, sat);
            break;

        case SM4_OP_DP2:
        case SM4_OP_DP3:
        case SM4_OP_DP4: {
            float32x4_t sum = vmulq_f32(ReadOpnd4Ch(vm, &ins->src[0], 0, 1), ReadOpnd4Ch(vm, &ins->src[1], 0, 1));
            sum = vfmaq_f32(sum, ReadOpnd4Ch(vm, &ins->src[0], 1, 1), ReadOpnd4Ch(vm, &ins->src[1], 1, 1));
            if (ins->op >= SM4_OP_DP3) {
                sum = vfmaq_f32(sum, ReadOpnd4Ch(vm, &ins->src[0], 2, 1), ReadOpnd4Ch(vm, &ins->src[1], 2, 1));
            }
            if (ins->op == SM4_OP_DP4) {
                sum = vfmaq_f32(sum, ReadOpnd4Ch(vm, &ins->src[0], 3, 1), ReadOpnd4Ch(vm, &ins->src[1], 3, 1));
            }
            out4[0] = out4[1] = out4[2] = out4[3] = sum;
            CommitOpnd4(vm, &ins->dst, out4, sat);
            break;
        }

        case SM4_OP_MIN:
        case SM4_OP_MAX:
            for (int k = 0; k < 4; k++) {
                if (mask & (1u << k)) {
                    float32x4_t a = ReadOpnd4Ch(vm, &ins->src[0], k, 1);
                    float32x4_t b = ReadOpnd4Ch(vm, &ins->src[1], k, 1);
                    out4[k] = (ins->op == SM4_OP_MIN) ? vminq_f32(a, b) : vmaxq_f32(a, b);
                }
            }
            CommitOpnd4(vm, &ins->dst, out4, sat);
            break;

        case SM4_OP_EQ:
        case SM4_OP_NE:
        case SM4_OP_LT:
        case SM4_OP_GE:
            for (int k = 0; k < 4; k++) {
                if (mask & (1u << k)) {
                    float32x4_t a = ReadOpnd4Ch(vm, &ins->src[0], k, 1);
                    float32x4_t b = ReadOpnd4Ch(vm, &ins->src[1], k, 1);
                    uint32x4_t res;
                    if (ins->op == SM4_OP_EQ)      res = vceqq_f32(a, b);
                    else if (ins->op == SM4_OP_NE) res = vmvnq_u32(vceqq_f32(a, b));
                    else if (ins->op == SM4_OP_LT) res = vcltq_f32(a, b);
                    else                           res = vcgeq_f32(a, b);
                    out4[k] = vreinterpretq_f32_u32(res);
                }
            }
            CommitOpnd4(vm, &ins->dst, out4, 0);
            break;

        case SM4_OP_FRC:
        case SM4_OP_ROUND_NE:
        case SM4_OP_ROUND_NI:
        case SM4_OP_ROUND_PI:
        case SM4_OP_ROUND_Z:
        case SM4_OP_SQRT:
        case SM4_OP_RSQ:
        case SM5_OP_RCP:
        case SM4_OP_EXP:
        case SM4_OP_LOG: {
            uint32_t op = ins->op;
            for (int k = 0; k < 4; k++) {
                if (!(mask & (1u << k))) continue;
                float32x4_t a = ReadOpnd4Ch(vm, &ins->src[0], k, 1);
                if (op == SM4_OP_FRC)           out4[k] = vsubq_f32(a, vrndmq_f32(a));
                else if (op == SM4_OP_ROUND_NI) out4[k] = vrndmq_f32(a);
                else if (op == SM4_OP_ROUND_PI) out4[k] = vrndpq_f32(a);
                else if (op == SM4_OP_ROUND_Z)  out4[k] = vrndq_f32(a);
                else if (op == SM4_OP_ROUND_NE) out4[k] = vrndnq_f32(a);
                else if (op == SM4_OP_SQRT)     out4[k] = vsqrtq_f32(vmaxq_f32(a, vZero));
                else if (op == SM5_OP_RCP) {
                    uint32x4_t nz  = vmvnq_u32(vceqq_f32(a, vZero));
                    float32x4_t sa = vbslq_f32(nz, a, vOne);
                    out4[k] = vbslq_f32(nz, vdivq_f32(vOne, sa), vZero);
                } else if (op == SM4_OP_RSQ) {
                    uint32x4_t pos = vcgtq_f32(a, vZero);
                    float32x4_t sa = vbslq_f32(pos, a, vOne);
                    out4[k] = vbslq_f32(pos, vdivq_f32(vOne, vsqrtq_f32(sa)), vZero);
                } else if (op == SM4_OP_EXP) {
                    out4[k] = Htn11FastExp2_4(a);
                } else {
                    out4[k] = Htn11FastLog2_4(a);
                }
            }
            CommitOpnd4(vm, &ins->dst, out4, sat);
            break;
        }

        case SM4_OP_AND:
        case SM4_OP_OR:
        case SM4_OP_XOR:
        case SM4_OP_IADD:
            for (int k = 0; k < 4; k++) {
                if (!(mask & (1u << k))) continue;
                uint32x4_t a = vreinterpretq_u32_f32(ReadOpnd4Ch(vm, &ins->src[0], k, 0));
                uint32x4_t b = vreinterpretq_u32_f32(ReadOpnd4Ch(vm, &ins->src[1], k, 0));
                uint32x4_t r;
                if (ins->op == SM4_OP_AND)       r = vandq_u32(a, b);
                else if (ins->op == SM4_OP_OR)   r = vorrq_u32(a, b);
                else if (ins->op == SM4_OP_XOR)  r = veorq_u32(a, b);
                else                             r = vaddq_u32(a, b);
                out4[k] = vreinterpretq_f32_u32(r);
            }
            CommitOpnd4(vm, &ins->dst, out4, 0);
            break;

        case SM4_OP_NOT:
            for (int k = 0; k < 4; k++) {
                if (mask & (1u << k)) {
                    uint32x4_t a = vreinterpretq_u32_f32(ReadOpnd4Ch(vm, &ins->src[0], k, 0));
                    out4[k] = vreinterpretq_f32_u32(vmvnq_u32(a));
                }
            }
            CommitOpnd4(vm, &ins->dst, out4, 0);
            break;

        case SM4_OP_FTOI:
        case SM4_OP_ITOF:
        case SM4_OP_UTOF:
            for (int k = 0; k < 4; k++) {
                if (!(mask & (1u << k))) continue;
                if (ins->op == SM4_OP_FTOI) {
                    float32x4_t a = ReadOpnd4Ch(vm, &ins->src[0], k, 1);
                    out4[k] = vreinterpretq_f32_s32(vcvtq_s32_f32(a));
                } else if (ins->op == SM4_OP_ITOF) {
                    int32x4_t a = vreinterpretq_s32_f32(ReadOpnd4Ch(vm, &ins->src[0], k, 0));
                    out4[k] = vcvtq_f32_s32(a);
                } else {
                    uint32x4_t a = vreinterpretq_u32_f32(ReadOpnd4Ch(vm, &ins->src[0], k, 0));
                    out4[k] = vcvtq_f32_u32(a);
                }
            }
            CommitOpnd4(vm, &ins->dst, out4, (ins->op == SM4_OP_FTOI) ? 0 : sat);
            break;

        case SM4_OP_DERIV_RTX:
        case SM4_OP_DERIV_RTY:
        case SM5_OP_DERIV_RTX_COARSE:
        case SM5_OP_DERIV_RTX_FINE:
        case SM5_OP_DERIV_RTY_COARSE:
        case SM5_OP_DERIV_RTY_FINE:
            out4[0] = out4[1] = out4[2] = out4[3] = vZero;
            CommitOpnd4(vm, &ins->dst, out4, 0);
            break;

        case SM4_OP_SAMPLE:
        case SM4_OP_SAMPLE_L:
        case SM4_OP_SAMPLE_B:
        case SM4_OP_SAMPLE_D: {
            float32x4_t uVec = ReadOpnd4Ch(vm, &ins->src[0], 0, 1);
            float32x4_t vVec = ReadOpnd4Ch(vm, &ins->src[0], 1, 1);
            float32x4_t raw[4];
            SampleTex2D4_SoA(vm, ins->src[1].idx0, ins->src[2].idx0, ins->texOffU, ins->texOffV, uVec, vVec, raw);
            if (ins->src[1].flags & HTN11_OPND_IDSWZ) {
                CommitOpnd4(vm, &ins->dst, raw, sat);
            } else {
                for (int k = 0; k < 4; k++) {
                    if (mask & (1u << k)) out4[k] = raw[ins->src[1].swz[k]];
                }
                CommitOpnd4(vm, &ins->dst, out4, sat);
            }
            break;
        }

        default:
            break;
        }
    }
}

#ifdef _WIN32
/* =========================================================================
 * Native ARM64 NEON Machine-Code JIT Compiler for Branchless Pixel Shaders
 * All instruction encodings verified against llvm-mc-18 -triple=aarch64.
 * Calling convention: void JitPS4(SM4_VM4 *vm) [x0 = vm].
 * Uses ONLY caller-saved NEON v0..v7, v16..v29 (never clobbers d8..d15).
 * ========================================================================= */
typedef struct _JIT_BUF {
    uint32_t *code;
    uint32_t  len;
    uint32_t  cap;
    int       err;
    uint32_t  divDepth; /* active divergent IF nesting depth (0..2) */
} JIT_BUF;

static inline uint32_t JitF32Bits(float f)
{
    uint32_t u;
    memcpy(&u, &f, 4u);
    return u;
}

static inline void JitEmit(JIT_BUF *b, uint32_t insn)
{
    if (b->err) return;
    if (b->len >= b->cap) {
        uint32_t nCap = b->cap ? (b->cap * 2u) : 1024u;
        uint32_t *p = (uint32_t *)realloc(b->code, (size_t)nCap * sizeof(uint32_t));
        if (!p) { b->err = 1; return; }
        b->code = p;
        b->cap  = nCap;
    }
    b->code[b->len++] = insn;
}

static inline void JitEmitAddImm64(JIT_BUF *b, uint32_t rd, uint32_t rn, uint32_t imm)
{
    if (imm == 0u) {
        if (rd != rn) JitEmit(b, 0xAA0003E0u | (rn << 16) | rd); /* mov xD, xN */
        return;
    }
    if (imm & 0xFFF000u) {
        JitEmit(b, 0x91400000u | (((imm >> 12) & 0xFFFu) << 10) | (rn << 5) | rd);
        rn = rd;
    }
    if (imm & 0xFFFu) {
        JitEmit(b, 0x91000000u | ((imm & 0xFFFu) << 10) | (rn << 5) | rd);
    }
}

static inline void JitEmitMovImm32(JIT_BUF *b, uint32_t rd, uint32_t imm)
{
    JitEmit(b, 0x52800000u | ((imm & 0xFFFFu) << 5) | rd);
    if (imm >> 16) {
        JitEmit(b, 0x72A00000u | (((imm >> 16) & 0xFFFFu) << 5) | rd);
    }
}

static inline void JitEmitMovImm64(JIT_BUF *b, uint32_t rd, uint64_t imm)
{
    JitEmit(b, 0xD2800000u | ((uint32_t)(imm & 0xFFFFu) << 5) | rd);
    if ((imm >> 16) & 0xFFFFu) JitEmit(b, 0xF2A00000u | ((uint32_t)((imm >> 16) & 0xFFFFu) << 5) | rd);
    if ((imm >> 32) & 0xFFFFu) JitEmit(b, 0xF2C00000u | ((uint32_t)((imm >> 32) & 0xFFFFu) << 5) | rd);
    if ((imm >> 48) & 0xFFFFu) JitEmit(b, 0xF2E00000u | ((uint32_t)((imm >> 48) & 0xFFFFu) << 5) | rd);
}

static inline void JitEmitLoadFloatImm(JIT_BUF *b, uint32_t vd, uint32_t bits)
{
    if (bits == 0x00000000u) {
        JitEmit(b, 0x4F000400u | vd); /* movi vD.4s, #0 */
    } else if (bits == 0x3F800000u) {
        JitEmit(b, 0x4F03F600u | vd); /* fmov vD.4s, #1.0 */
    } else {
        JitEmitMovImm32(b, 9u, bits);
        JitEmit(b, 0x4E040C00u | (9u << 5) | vd); /* dup vD.4s, w9 */
    }
}

/* applyMods: 0=raw, 1=float(abs/neg), 2=int(two's complement neg) */
static void JitEmitLoadOpndCh(
    JIT_BUF *b, const HTN11_SHADER *sh, const HTN11_VEC4 *imms,
    const HTN11_OPND *op, int ch, uint32_t vd, int applyMods, uint16_t maxCb[14])
{
    uint32_t s = (op->flags & HTN11_OPND_IDSWZ) ? (uint32_t)ch : (uint32_t)op->swz[ch];
    switch (op->type) {
    case SM4_OPERAND_TEMP:
        if (op->idx0 < 32u) {
            uint32_t off16 = (op->idx0 * 64u + s * 16u) >> 4;
            JitEmit(b, 0x3DC00000u | (off16 << 10) | (20u << 5) | vd); /* ldr qD, [x20, #off] */
        } else {
            JitEmit(b, 0x4F000400u | vd);
        }
        break;
    case SM4_OPERAND_INPUT:
        if (op->idx0 < HTN11_MAX_REGS) {
            uint32_t off16 = (op->idx0 * 64u + s * 16u) >> 4;
            JitEmit(b, 0x3DC00000u | (off16 << 10) | (21u << 5) | vd); /* ldr qD, [x21, #off] */
        } else {
            JitEmit(b, 0x4F000400u | vd);
        }
        break;
    case SM4_OPERAND_OUTPUT:
        if (op->idx0 < 2u) {
            uint32_t off16 = (op->idx0 * 64u + s * 16u) >> 4;
            JitEmit(b, 0x3DC00000u | (off16 << 10) | (22u << 5) | vd); /* ldr qD, [x22, #off] */
        } else {
            JitEmit(b, 0x4F000400u | vd);
        }
        break;
    case SM4_OPERAND_IMMEDIATE32:
        if (imms && op->idx0 < sh->NumImms) {
            uint32_t bits = imms[op->idx0].u[ch];
            if (applyMods == 1) {
                if (op->flags & HTN11_OPND_ABS) bits &= 0x7FFFFFFFu;
                if (op->flags & HTN11_OPND_NEG) bits ^= 0x80000000u;
            } else if (applyMods == 2 && (op->flags & HTN11_OPND_NEG)) {
                bits = (uint32_t)(-(int32_t)bits);
            }
            JitEmitLoadFloatImm(b, vd, bits);
            return;
        }
        JitEmit(b, 0x4F000400u | vd);
        return;
    case SM4_OPERAND_IMMEDIATE_CB:
        if (sh->IcbData && op->idx0 < sh->IcbVecCount) {
            uint32_t bits;
            memcpy(&bits, &sh->IcbData[op->idx0 * 4u + s], 4u);
            if (applyMods == 1) {
                if (op->flags & HTN11_OPND_ABS) bits &= 0x7FFFFFFFu;
                if (op->flags & HTN11_OPND_NEG) bits ^= 0x80000000u;
            } else if (applyMods == 2 && (op->flags & HTN11_OPND_NEG)) {
                bits = (uint32_t)(-(int32_t)bits);
            }
            JitEmitLoadFloatImm(b, vd, bits);
            return;
        }
        JitEmit(b, 0x4F000400u | vd);
        return;
    case SM4_OPERAND_CONSTANT_BUFFER:
        if (op->idx0 < 14u && (op->flags & HTN11_OPND_REL1)) {
            if (op->relType != SM4_OPERAND_TEMP || op->relReg >= 32u) { b->err = 1; return; }
            uint32_t relBaseOff4 = (op->relReg * 64u + (uint32_t)(op->relComp & 3u) * 16u) >> 2;
            uint32_t cbMaxOff4 = ((uint32_t)offsetof(SM4_VM4, cbMaxVec) + op->idx0 * 4u) >> 2;
            if (op->flags & HTN11_OPND_REL1_DIV) {
                /* Per-lane non-uniform CB gather: loads 4 independent lanes with OOB-zero guard */
                JitEmit(b, 0xB9400000u | (cbMaxOff4 << 10) | (19u << 5) | 11u); /* ldr w11, [x19, #cbMaxVecOff] */
                uint32_t cbBaseReg = 26u;
                if (op->idx0 != 0u) {
                    uint32_t cbPtrOff8 = ((uint32_t)offsetof(SM4_VM4, cbPtr) + op->idx0 * 8u) >> 3;
                    JitEmit(b, 0xF9400000u | (cbPtrOff8 << 10) | (19u << 5) | 13u); /* ldr x13, [x19, #cbPtrOff] */
                    cbBaseReg = 13u;
                }
                for (uint32_t lane = 0u; lane < 4u; lane++) {
                    JitEmit(b, 0xB9400000u | ((relBaseOff4 + lane) << 10) | (20u << 5) | 10u); /* ldr w10, [x20, #off+lane*4] */
                    if (op->idx1 > 0u) {
                        if (op->idx1 < 4096u) {
                            JitEmit(b, 0x11000000u | ((op->idx1 & 0xFFFu) << 10) | (10u << 5) | 10u);
                        } else {
                            JitEmitMovImm32(b, 12u, op->idx1);
                            JitEmit(b, 0x0B0C014Au); /* add w10, w10, w12 */
                        }
                    }
                    JitEmit(b, 0x6B0B015Fu); /* cmp w10, w11 */
                    uint32_t bHsPos = b->len;
                    JitEmit(b, 0x54000002u); /* b.hs oob_lane */
                    JitEmit(b, 0x8B2A5000u | (cbBaseReg << 5) | 9u); /* add x9, xBase, w10, uxtw #4 */
                    JitEmit(b, 0xB9400000u | (s << 10) | (9u << 5) | 12u); /* ldr w12, [x9, #s*4] */
                    uint32_t bDonePos = b->len;
                    JitEmit(b, 0x14000000u); /* b ins_lane */
                    if (!b->err) {
                        int32_t oobRel = (int32_t)(b->len - bHsPos);
                        b->code[bHsPos] |= (((uint32_t)oobRel & 0x7FFFFu) << 5);
                    }
                    JitEmit(b, 0x5280000Cu); /* movz w12, #0 */
                    if (!b->err) {
                        int32_t doneRel = (int32_t)(b->len - bDonePos);
                        b->code[bDonePos] |= ((uint32_t)doneRel & 0x03FFFFFFu);
                    }
                    uint32_t imm5 = (lane << 3) | 4u;
                    JitEmit(b, 0x4E001C00u | (imm5 << 16) | (12u << 5) | vd); /* ins vD.s[lane], w12 */
                }
            } else {
                JitEmit(b, 0xB9400000u | (relBaseOff4 << 10) | (20u << 5) | 10u); /* ldr w10, [x20, #relOff] */
                if (op->idx1 > 0u) {
                    if (op->idx1 < 4096u) {
                        JitEmit(b, 0x11000000u | ((op->idx1 & 0xFFFu) << 10) | (10u << 5) | 10u); /* add w10, w10, #idx1 */
                    } else {
                        JitEmitMovImm32(b, 11u, op->idx1);
                        JitEmit(b, 0x0B0B014Au); /* add w10, w10, w11 */
                    }
                }
                JitEmit(b, 0xB9400000u | (cbMaxOff4 << 10) | (19u << 5) | 11u); /* ldr w11, [x19, #cbMaxVecOff] */
                JitEmit(b, 0x6B0B015Fu); /* cmp w10, w11 */
                uint32_t bHsPos = b->len;
                JitEmit(b, 0x54000002u); /* b.hs oob_zero */
                if (op->idx0 == 0u) {
                    JitEmit(b, 0x8B2A5349u); /* add x9, x26, w10, uxtw #4 (cached cbPtr[0]) */
                } else {
                    uint32_t cbPtrOff8 = ((uint32_t)offsetof(SM4_VM4, cbPtr) + op->idx0 * 8u) >> 3;
                    JitEmit(b, 0xF9400000u | (cbPtrOff8 << 10) | (19u << 5) | 9u); /* ldr x9, [x19, #cbPtrOff] */
                    JitEmit(b, 0x8B2A5129u); /* add x9, x9, w10, uxtw #4 */
                }
                if (s > 0u) JitEmitAddImm64(b, 9u, 9u, s * 4u);
                JitEmit(b, 0x4D40C800u | (9u << 5) | vd); /* ld1r {vD.4s}, [x9] */
                uint32_t bDonePos = b->len;
                JitEmit(b, 0x14000000u); /* b done */
                if (!b->err) {
                    int32_t oobRel = (int32_t)(b->len - bHsPos);
                    b->code[bHsPos] |= (((uint32_t)oobRel & 0x7FFFFu) << 5);
                }
                JitEmit(b, 0x4F000400u | vd); /* movi vD.4s, #0 */
                if (!b->err) {
                    int32_t doneRel = (int32_t)(b->len - bDonePos);
                    b->code[bDonePos] |= ((uint32_t)doneRel & 0x03FFFFFFu);
                }
            }
        } else if (op->idx0 < 14u && op->idx1 < 256u) {
            uint16_t need = (uint16_t)(op->idx1 + 1u);
            if (need > maxCb[op->idx0]) maxCb[op->idx0] = need;
            uint32_t elemOff = op->idx1 * 16u + s * 4u;
            if (op->idx0 == 0u) {
                if (elemOff == 0u) {
                    JitEmit(b, 0x4D40C800u | (26u << 5) | vd); /* ld1r {vD.4s}, [x26] */
                } else {
                    JitEmitAddImm64(b, 9u, 26u, elemOff);
                    JitEmit(b, 0x4D40C800u | (9u << 5) | vd); /* ld1r {vD.4s}, [x9] */
                }
            } else {
                uint32_t cbPtrOff8 = ((uint32_t)offsetof(SM4_VM4, cbPtr) + op->idx0 * 8u) >> 3;
                JitEmit(b, 0xF9400000u | (cbPtrOff8 << 10) | (19u << 5) | 9u); /* ldr x9, [x19, #cbPtrOff] */
                if (elemOff > 0u) JitEmitAddImm64(b, 9u, 9u, elemOff);
                JitEmit(b, 0x4D40C800u | (9u << 5) | vd); /* ld1r {vD.4s}, [x9] */
            }
        } else {
            b->err = 1;
            return;
        }
        break;
    default:
        b->err = 1;
        return;
    }
    if (applyMods == 1) {
        if (op->flags & HTN11_OPND_ABS) JitEmit(b, 0x4EA0F800u | (vd << 5) | vd); /* fabs vD.4s, vD.4s */
        if (op->flags & HTN11_OPND_NEG) JitEmit(b, 0x6EA0F800u | (vd << 5) | vd); /* fneg vD.4s, vD.4s */
    } else if (applyMods == 2) {
        if (op->flags & HTN11_OPND_NEG) JitEmit(b, 0x6EA0B800u | (vd << 5) | vd); /* neg vD.4s, vD.4s */
    }
}

static void JitEmitCommitDst(JIT_BUF *b, const HTN11_OPND *dst, uint32_t mask, int sat, int broadcastV20)
{
    uint32_t baseReg;
    if (dst->type == SM4_OPERAND_TEMP && dst->idx0 < 32u) baseReg = 20u;
    else if (dst->type == SM4_OPERAND_OUTPUT && dst->idx0 < 2u) baseReg = 22u;
    else return;

    if (sat) {
        JitEmit(b, 0x4F000400u | 28u); /* movi v28.4s, #0 */
        JitEmit(b, 0x4F03F600u | 29u); /* fmov v29.4s, #1.0 */
        if (broadcastV20) {
            JitEmit(b, 0x4E20C400u | (28u << 16) | (20u << 5) | 20u); /* fmaxnm v20, v20, v28 */
            JitEmit(b, 0x4EA0C400u | (29u << 16) | (20u << 5) | 20u); /* fminnm v20, v20, v29 */
        } else {
            for (int k = 0; k < 4; k++) {
                if (mask & (1u << k)) {
                    uint32_t vr = 20u + (uint32_t)k;
                    JitEmit(b, 0x4E20C400u | (28u << 16) | (vr << 5) | vr);
                    JitEmit(b, 0x4EA0C400u | (29u << 16) | (vr << 5) | vr);
                }
            }
        }
    }
    if (b->divDepth > 0u) {
        /* Predicated writeback inside divergent IF/ELSE: blend only active lanes via bsl. */
        uint32_t emOff16 = ((uint32_t)offsetof(SM4_VM4, execMask) + (b->divDepth - 1u) * 16u) >> 4;
        JitEmit(b, 0x3DC00000u | (emOff16 << 10) | (19u << 5) | 28u); /* ldr q28, [x19, #execMask] */
        for (int k = 0; k < 4; k++) {
            if (mask & (1u << k)) {
                uint32_t vr = broadcastV20 ? 20u : (20u + (uint32_t)k);
                uint32_t off16 = (dst->idx0 * 64u + (uint32_t)k * 16u) >> 4;
                JitEmit(b, 0x3DC00000u | (off16 << 10) | (baseReg << 5) | 29u); /* ldr q29, [base, #off] */
                JitEmit(b, 0x4EA01C00u | (28u << 16) | (28u << 5) | 24u);       /* mov v24.16b, v28.16b */
                JitEmit(b, 0x6E601C00u | (29u << 16) | (vr << 5) | 24u);        /* bsl v24, vR, v29 */
                JitEmit(b, 0x3D800000u | (off16 << 10) | (baseReg << 5) | 24u); /* str q24, [base, #off] */
            }
        }
        return;
    }
    for (int k = 0; k < 4; k++) {
        if (mask & (1u << k)) {
            uint32_t vr = broadcastV20 ? 20u : (20u + (uint32_t)k);
            uint32_t off16 = (dst->idx0 * 64u + (uint32_t)k * 16u) >> 4;
            JitEmit(b, 0x3D800000u | (off16 << 10) | (baseReg << 5) | vr); /* str qR, [base, #off] */
        }
    }
}

/* Inline 4-lane ARM64 NEON exp2 matching Htn11FastExp2_4 bit-for-bit (zero C calls / spills). */
static void JitEmitInlineExp2(
    JIT_BUF *b, const HTN11_SHADER *sh, const HTN11_VEC4 *imms,
    const HTN11_OPND *src0, uint32_t mask, uint16_t maxCb[14])
{
    JitEmitLoadFloatImm(b, 1u,  JitF32Bits(-126.0f));
    JitEmitLoadFloatImm(b, 2u,  JitF32Bits(126.0f));
    JitEmitLoadFloatImm(b, 3u,  127u);
    JitEmitLoadFloatImm(b, 4u,  JitF32Bits(0.0520323f));
    JitEmitLoadFloatImm(b, 5u,  JitF32Bits(0.0135557f));
    JitEmitLoadFloatImm(b, 6u,  JitF32Bits(0.2413797f));
    JitEmitLoadFloatImm(b, 7u,  JitF32Bits(0.6930321f));
    JitEmit(b, 0x4F03F600u | 16u); /* fmov v16.4s, #1.0 */
    for (int k = 0; k < 4; k++) {
        if (!(mask & (1u << k))) continue;
        uint32_t vd = 20u + (uint32_t)k;
        JitEmitLoadOpndCh(b, sh, imms, src0, k, 0u, 1, maxCb);
        JitEmit(b, 0x4E20C400u | (1u  << 16) | (0u  << 5) | 0u);  /* fmaxnm v0, v0, -126 */
        JitEmit(b, 0x4EA0C400u | (2u  << 16) | (0u  << 5) | 0u);  /* fminnm v0, v0, 126 */
        JitEmit(b, 0x4E219800u | (0u  << 5)  | 24u);              /* frintm v24, v0 (xi) */
        JitEmit(b, 0x4EA0D400u | (24u << 16) | (0u  << 5) | 25u); /* fsub v25, v0, v24 (f) */
        JitEmit(b, 0x4EA1B800u | (24u << 5)  | 26u);              /* fcvtzs v26, v24 */
        JitEmit(b, 0x4EA08400u | (3u  << 16) | (26u << 5) | 26u); /* add v26, v26, 127 */
        JitEmit(b, 0x4F375400u | (26u << 5)  | 26u);              /* shl v26, v26, #23 (p2) */
        JitEmit(b, 0x4EA01C00u | (4u  << 16) | (4u  << 5) | 27u); /* mov v27, c3 */
        JitEmit(b, 0x4E20CC00u | (5u  << 16) | (25u << 5) | 27u); /* fmla v27, f, c4 */
        JitEmit(b, 0x4EA01C00u | (6u  << 16) | (6u  << 5) | 24u); /* mov v24, c2 */
        JitEmit(b, 0x4E20CC00u | (27u << 16) | (25u << 5) | 24u); /* fmla v24, f, v27 */
        JitEmit(b, 0x4EA01C00u | (7u  << 16) | (7u  << 5) | 27u); /* mov v27, c1 */
        JitEmit(b, 0x4E20CC00u | (24u << 16) | (25u << 5) | 27u); /* fmla v27, f, v24 */
        JitEmit(b, 0x4EA01C00u | (16u << 16) | (16u << 5) | 24u); /* mov v24, 1.0 */
        JitEmit(b, 0x4E20CC00u | (27u << 16) | (25u << 5) | 24u); /* fmla v24, f, v27 */
        JitEmit(b, 0x6E20DC00u | (24u << 16) | (26u << 5) | vd);  /* fmul vD, p2, p */
    }
}

/* Inline 4-lane ARM64 NEON log2 matching Htn11FastLog2_4 bit-for-bit (zero C calls / spills). */
static void JitEmitInlineLog2(
    JIT_BUF *b, const HTN11_SHADER *sh, const HTN11_VEC4 *imms,
    const HTN11_OPND *src0, uint32_t mask, uint16_t maxCb[14])
{
    JitEmit(b, 0x4F03F600u | 1u); /* fmov v1.4s, #1.0 (also 0x3F800000) */
    JitEmitLoadFloatImm(b, 2u,  127u);
    JitEmitLoadFloatImm(b, 3u,  0x007FFFFFu);
    JitEmitLoadFloatImm(b, 4u,  JitF32Bits(0.57707802f));
    JitEmitLoadFloatImm(b, 5u,  JitF32Bits(0.41219858f));
    JitEmitLoadFloatImm(b, 6u,  JitF32Bits(0.96179669f));
    JitEmitLoadFloatImm(b, 7u,  JitF32Bits(2.88539008f));
    JitEmitLoadFloatImm(b, 16u, JitF32Bits(-128.0f));
    for (int k = 0; k < 4; k++) {
        if (!(mask & (1u << k))) continue;
        uint32_t vd = 20u + (uint32_t)k;
        JitEmitLoadOpndCh(b, sh, imms, src0, k, 0u, 1, maxCb);
        JitEmit(b, 0x4EA0C800u | (0u  << 5)  | vd);               /* fcmgt vD, v0, #0.0 (pos) */
        JitEmit(b, 0x4EA01C00u | (vd  << 16) | (vd  << 5) | 25u); /* mov v25, vD */
        JitEmit(b, 0x6E601C00u | (1u  << 16) | (0u  << 5) | 25u); /* bsl v25, v0, 1.0 (sx) */
        JitEmit(b, 0x4F290400u | (25u << 5)  | 26u);              /* sshr v26, v25, #23 */
        JitEmit(b, 0x6EA08400u | (2u  << 16) | (26u << 5) | 26u); /* sub v26, v26, 127 */
        JitEmit(b, 0x4E21D800u | (26u << 5)  | 26u);              /* scvtf v26, v26 (e) */
        JitEmit(b, 0x4E201C00u | (3u  << 16) | (25u << 5) | 27u); /* and v27, v25, 0x007FFFFF */
        JitEmit(b, 0x4EA01C00u | (1u  << 16) | (27u << 5) | 27u); /* orr v27, v27, 0x3F800000 (m) */
        JitEmit(b, 0x4EA0D400u | (1u  << 16) | (27u << 5) | 28u); /* fsub v28, m, 1.0 */
        JitEmit(b, 0x4E20D400u | (1u  << 16) | (27u << 5) | 29u); /* fadd v29, m, 1.0 */
        JitEmit(b, 0x6E20FC00u | (29u << 16) | (28u << 5) | 28u); /* fdiv v28, v28, v29 (t) */
        JitEmit(b, 0x6E20DC00u | (28u << 16) | (28u << 5) | 29u); /* fmul v29, t, t (t2) */
        JitEmit(b, 0x4EA01C00u | (4u  << 16) | (4u  << 5) | 27u); /* mov v27, c1 */
        JitEmit(b, 0x4E20CC00u | (5u  << 16) | (29u << 5) | 27u); /* fmla v27, t2, c2 */
        JitEmit(b, 0x4EA01C00u | (6u  << 16) | (6u  << 5) | 25u); /* mov v25, c0 */
        JitEmit(b, 0x4E20CC00u | (27u << 16) | (29u << 5) | 25u); /* fmla v25, t2, v27 */
        JitEmit(b, 0x4EA01C00u | (7u  << 16) | (7u  << 5) | 27u); /* mov v27, 2.88539008 */
        JitEmit(b, 0x4E20CC00u | (25u << 16) | (29u << 5) | 27u); /* fmla v27, t2, v25 */
        JitEmit(b, 0x4E20CC00u | (27u << 16) | (28u << 5) | 26u); /* fmla v26, t, p (res) */
        JitEmit(b, 0x6E601C00u | (16u << 16) | (26u << 5) | vd);  /* bsl vD, res, -128.0 */
    }
}

typedef struct _JIT_PATCH {
    uint32_t codeIdx;
    uint16_t targetIp;
    uint8_t  kind; /* 0 = B imm26, 1 = CBZ/CBNZ/B.cond imm19 */
} JIT_PATCH;

static void Htn11JitCompilePS4(HTN11_SHADER *sh, const uint8_t *divIfFlags)
{
    _Static_assert(offsetof(SM4_VM4, jitIo2) == offsetof(SM4_VM4, jitIo) + 64u,
                   "SM4_VM4.jitIo2 must immediately follow jitIo");
    if (!sh || !sh->Insns || sh->NumInsns == 0u || sh->NumInsns > 1024u) return;
    const HTN11_INSN *insns = (const HTN11_INSN *)sh->Insns;
    const HTN11_VEC4 *imms  = (const HTN11_VEC4 *)sh->Imms;
    uint16_t maxCb[14];
    memset(maxCb, 0, sizeof(maxCb));

    uint32_t *insnPos = (uint32_t *)calloc(1025u, sizeof(uint32_t));
    JIT_PATCH *patches = (JIT_PATCH *)calloc(1024u, sizeof(JIT_PATCH));
    if (!insnPos || !patches) {
        free(insnPos);
        free(patches);
        return;
    }
    uint32_t nPatches = 0u;
    uint8_t  jitIfDivStack[32];
    uint32_t jitIfDepth = 0u;

    JIT_BUF buf;
    memset(&buf, 0, sizeof(buf));

    /* Prologue: save x29,x30,x19..x26 (80-byte aligned frame) and load base pointers */
    JitEmit(&buf, 0xA9BB7BFDu); /* stp x29, x30, [sp, #-80]! */
    JitEmit(&buf, 0x910003FDu); /* mov x29, sp */
    JitEmit(&buf, 0xA90153F3u); /* stp x19, x20, [sp, #16] */
    JitEmit(&buf, 0xA9025BF5u); /* stp x21, x22, [sp, #32] */
    JitEmit(&buf, 0xA90363F7u); /* stp x23, x24, [sp, #48] */
    JitEmit(&buf, 0xA9046BF9u); /* stp x25, x26, [sp, #64] */
    JitEmit(&buf, 0xAA0003F3u); /* mov x19, x0 */
    JitEmitAddImm64(&buf, 20u, 19u, (uint32_t)offsetof(SM4_VM4, r));
    JitEmitAddImm64(&buf, 21u, 19u, (uint32_t)offsetof(SM4_VM4, in));
    JitEmitAddImm64(&buf, 22u, 19u, (uint32_t)offsetof(SM4_VM4, out));
    JitEmitAddImm64(&buf, 23u, 19u, (uint32_t)offsetof(SM4_VM4, jitIo));
    JitEmitMovImm64(&buf, 24u, (uint64_t)(uintptr_t)g_Htn11JitHelpers);
    JitEmit(&buf, 0x52800019u); /* movz w25, #0 (loop iteration guard) */
    {
        uint32_t cb0Off8 = (uint32_t)offsetof(SM4_VM4, cbPtr) >> 3;
        JitEmit(&buf, 0xF9400000u | (cb0Off8 << 10) | (19u << 5) | 26u); /* ldr x26, [x19, #cbPtr[0]] */
    }

    for (uint32_t ip = 0u; ip < sh->NumInsns && !buf.err; ip++) {
        insnPos[ip] = buf.len;
        const HTN11_INSN *ins = &insns[ip];
        uint32_t mask = ins->dst.mask;
        int sat = ins->sat;

        switch (ins->op) {
        case SM4_OP_NOP:
        case SM4_OP_LOOP:
            break;

        case SM4_OP_ENDIF:
            if (jitIfDepth == 0u) { buf.err = 1; break; }
            if (jitIfDivStack[--jitIfDepth]) buf.divDepth--;
            break;

        case SM4_OP_RET:
            if (buf.divDepth > 0u) { buf.err = 1; break; }
            if (ip + 1u < sh->NumInsns) {
                if (nPatches >= 1024u) { buf.err = 1; break; }
                patches[nPatches].codeIdx  = buf.len;
                patches[nPatches].targetIp = (uint16_t)sh->NumInsns;
                patches[nPatches].kind     = 0u;
                nPatches++;
                JitEmit(&buf, 0x14000000u); /* b epilogue */
            }
            break;

        case SM4_OP_ELSE:
            if (ins->jumpTarget > sh->NumInsns || nPatches >= 1024u || jitIfDepth == 0u) {
                buf.err = 1; break;
            }
            if (jitIfDivStack[jitIfDepth - 1u]) {
                uint32_t slot = buf.divDepth - 1u;
                uint32_t icOff16 = ((uint32_t)offsetof(SM4_VM4, ifCond)   + slot * 16u) >> 4;
                uint32_t emOff16 = ((uint32_t)offsetof(SM4_VM4, execMask) + slot * 16u) >> 4;
                JitEmit(&buf, 0x3DC00000u | (icOff16 << 10) | (19u << 5) | 24u); /* ldr q24, [x19, #ifCond] */
                if (slot == 0u) {
                    JitEmit(&buf, 0x6E205800u | (24u << 5) | 25u); /* mvn v25.16b, v24.16b */
                } else {
                    uint32_t pOff16 = (uint32_t)offsetof(SM4_VM4, execMask) >> 4;
                    JitEmit(&buf, 0x3DC00000u | (pOff16 << 10) | (19u << 5) | 28u); /* ldr q28, [x19, #execMask[0]] */
                    JitEmit(&buf, 0x4E601C00u | (24u << 16) | (28u << 5) | 25u);    /* bic v25.16b, v28.16b, v24.16b */
                }
                JitEmit(&buf, 0x3D800000u | (emOff16 << 10) | (19u << 5) | 25u); /* str q25, [x19, #execMask] */
                JitEmit(&buf, 0x6EB0A800u | (25u << 5) | 24u);                   /* umaxv s24, v25.4s */
                JitEmit(&buf, 0x0E043C00u | (24u << 5) | 9u);                    /* umov w9, v24.s[0] */
                patches[nPatches].codeIdx  = buf.len;
                patches[nPatches].targetIp = ins->jumpTarget;
                patches[nPatches].kind     = 1u;
                nPatches++;
                JitEmit(&buf, 0x34000009u); /* cbz w9, afterEndif (skip ELSE if 0 lanes active) */
            } else {
                patches[nPatches].codeIdx  = buf.len;
                patches[nPatches].targetIp = ins->jumpTarget;
                patches[nPatches].kind     = 0u;
                nPatches++;
                JitEmit(&buf, 0x14000000u); /* b jumpTarget */
            }
            break;

        case SM4_OP_BREAK:
        case SM4_OP_CONTINUE:
            if (buf.divDepth > 0u || ins->jumpTarget > sh->NumInsns || nPatches >= 1024u) {
                buf.err = 1; break;
            }
            patches[nPatches].codeIdx  = buf.len;
            patches[nPatches].targetIp = ins->jumpTarget;
            patches[nPatches].kind     = 0u;
            nPatches++;
            JitEmit(&buf, 0x14000000u); /* b jumpTarget */
            break;

        case SM4_OP_ENDLOOP:
            if (buf.divDepth > 0u || ins->jumpTarget > sh->NumInsns || nPatches + 2u > 1024u) {
                buf.err = 1; break;
            }
            JitEmit(&buf, 0x11000739u); /* add w25, w25, #1 */
            JitEmit(&buf, 0x7120033Fu); /* cmp w25, #2048 */
            patches[nPatches].codeIdx  = buf.len;
            patches[nPatches].targetIp = (uint16_t)sh->NumInsns;
            patches[nPatches].kind     = 1u;
            nPatches++;
            JitEmit(&buf, 0x54000002u); /* b.hs epilogue */
            patches[nPatches].codeIdx  = buf.len;
            patches[nPatches].targetIp = ins->jumpTarget;
            patches[nPatches].kind     = 0u;
            nPatches++;
            JitEmit(&buf, 0x14000000u); /* b loopStart */
            break;

        case SM4_OP_IF:
        case SM4_OP_BREAKC:
        case SM4_OP_CONTINUEC:
        case SM4_OP_RETC: {
            uint16_t tgt = (ins->op == SM4_OP_RETC) ? (uint16_t)sh->NumInsns : ins->jumpTarget;
            if (tgt > sh->NumInsns || nPatches >= 1024u) { buf.err = 1; break; }
            if (ins->op != SM4_OP_IF && buf.divDepth > 0u) { buf.err = 1; break; }
            if (ins->op == SM4_OP_IF) {
                int isDiv = (divIfFlags && divIfFlags[ip]) ? 1 : 0;
                if (jitIfDepth >= 32u || (isDiv && buf.divDepth >= 2u)) { buf.err = 1; break; }
                jitIfDivStack[jitIfDepth++] = (uint8_t)isDiv;
                if (isDiv) {
                    uint32_t slot = buf.divDepth++;
                    uint32_t icOff16 = ((uint32_t)offsetof(SM4_VM4, ifCond)   + slot * 16u) >> 4;
                    uint32_t emOff16 = ((uint32_t)offsetof(SM4_VM4, execMask) + slot * 16u) >> 4;
                    JitEmitLoadOpndCh(&buf, sh, imms, &ins->src[0], 0, 0u, 0, maxCb);
                    JitEmit(&buf, 0x4EA09800u | (0u << 5) | 24u); /* cmeq v24, v0, #0 */
                    if (ins->testNz) {
                        JitEmit(&buf, 0x6E205800u | (24u << 5) | 24u); /* mvn v24, v24 (nz mask) */
                    }
                    JitEmit(&buf, 0x3D800000u | (icOff16 << 10) | (19u << 5) | 24u); /* str q24, [x19, #ifCond] */
                    uint32_t activeReg = 24u;
                    if (slot > 0u) {
                        uint32_t pOff16 = (uint32_t)offsetof(SM4_VM4, execMask) >> 4;
                        JitEmit(&buf, 0x3DC00000u | (pOff16 << 10) | (19u << 5) | 28u); /* ldr q28, [x19, #execMask[0]] */
                        JitEmit(&buf, 0x4E201C00u | (24u << 16) | (28u << 5) | 25u);    /* and v25, v28, v24 */
                        activeReg = 25u;
                    }
                    JitEmit(&buf, 0x3D800000u | (emOff16 << 10) | (19u << 5) | activeReg); /* str qAct, [x19, #execMask] */
                    JitEmit(&buf, 0x6EB0A800u | (activeReg << 5) | 24u);                   /* umaxv s24, vAct.4s */
                    JitEmit(&buf, 0x0E043C00u | (24u << 5) | 9u);                          /* umov w9, v24.s[0] */
                    /* If an ELSE exists at (tgt - 1), jump to ELSE so it evaluates ~ifCond; else skip to after ENDIF. */
                    int hasElse = (tgt > 0u && tgt <= sh->NumInsns && insns[tgt - 1u].op == SM4_OP_ELSE);
                    patches[nPatches].codeIdx  = buf.len;
                    patches[nPatches].targetIp = hasElse ? (uint16_t)(tgt - 1u) : tgt;
                    patches[nPatches].kind     = 1u;
                    nPatches++;
                    JitEmit(&buf, 0x34000009u); /* cbz w9, elseOrEndif (skip THEN if 0 lanes active) */
                    break;
                }
            }
            JitEmitLoadOpndCh(&buf, sh, imms, &ins->src[0], 0, 0u, 0, maxCb);
            JitEmit(&buf, 0x0E043C09u); /* umov w9, v0.s[0] */
            /* IF skips body when condition is FALSE; BREAKC/CONTINUEC/RETC jump when condition is TRUE */
            int jumpOnNz = (ins->op == SM4_OP_IF) ? (!ins->testNz) : (ins->testNz != 0u);
            patches[nPatches].codeIdx  = buf.len;
            patches[nPatches].targetIp = tgt;
            patches[nPatches].kind     = 1u;
            nPatches++;
            JitEmit(&buf, (jumpOnNz ? 0x35000009u : 0x34000009u)); /* cbnz/cbz w9, tgt */
            break;
        }

        case SM4_OP_DISCARD: {
            if (nPatches >= 1024u) { buf.err = 1; break; }
            JitEmitLoadOpndCh(&buf, sh, imms, &ins->src[0], 0, 0u, 0, maxCb);
            JitEmit(&buf, 0x4EA09800u | (0u << 5) | 24u); /* cmeq v24, v0, #0 */
            if (ins->testNz) {
                JitEmit(&buf, 0x6E205800u | (24u << 5) | 24u); /* mvn v24, v24 (nz mask) */
            }
            if (buf.divDepth > 0u) {
                uint32_t emOff16 = ((uint32_t)offsetof(SM4_VM4, execMask) + (buf.divDepth - 1u) * 16u) >> 4;
                JitEmit(&buf, 0x3DC00000u | (emOff16 << 10) | (19u << 5) | 29u); /* ldr q29, [x19, #execMask] */
                JitEmit(&buf, 0x4E201C00u | (29u << 16) | (24u << 5) | 24u);     /* and v24, v24, v29 */
            }
            uint32_t dmOff16 = (uint32_t)offsetof(SM4_VM4, discardMask) >> 4;
            JitEmit(&buf, 0x3DC00000u | (dmOff16 << 10) | (19u << 5) | 28u); /* ldr q28, [x19, #dmOff] */
            JitEmit(&buf, 0x4EA01C00u | (24u << 16) | (28u << 5) | 28u);     /* orr v28.16b, v28, v24 */
            JitEmit(&buf, 0x3D800000u | (dmOff16 << 10) | (19u << 5) | 28u); /* str q28, [x19, #dmOff] */
            JitEmit(&buf, 0x6EB1A800u | (28u << 5) | 24u);                   /* uminv s24, v28.4s */
            JitEmit(&buf, 0x0E043C00u | (24u << 5) | 9u);                    /* umov w9, v24.s[0] */
            patches[nPatches].codeIdx  = buf.len;
            patches[nPatches].targetIp = (uint16_t)sh->NumInsns;
            patches[nPatches].kind     = 1u;
            nPatches++;
            JitEmit(&buf, 0x35000009u); /* cbnz w9, epilogue (all 4 lanes discarded) */
            break;
        }

        case SM4_OP_MOV:
            for (int k = 0; k < 4; k++) {
                if (mask & (1u << k)) {
                    JitEmitLoadOpndCh(&buf, sh, imms, &ins->src[0], k, 20u + (uint32_t)k, 1, maxCb);
                }
            }
            JitEmitCommitDst(&buf, &ins->dst, mask, sat, 0);
            break;

        case SM4_OP_MOVC:
            for (int k = 0; k < 4; k++) {
                if (!(mask & (1u << k))) continue;
                uint32_t vd = 20u + (uint32_t)k;
                JitEmitLoadOpndCh(&buf, sh, imms, &ins->src[0], k, 0u,  0, maxCb);
                JitEmitLoadOpndCh(&buf, sh, imms, &ins->src[1], k, 4u,  1, maxCb);
                JitEmitLoadOpndCh(&buf, sh, imms, &ins->src[2], k, 16u, 1, maxCb);
                JitEmit(&buf, 0x4EA09800u | (0u << 5) | vd);               /* cmeq vD, v0, #0 */
                JitEmit(&buf, 0x6E205800u | (vd << 5) | vd);               /* mvn vD, vD (nz mask) */
                JitEmit(&buf, 0x6E601C00u | (16u << 16) | (4u << 5) | vd); /* bsl vD, v4, v16 */
            }
            JitEmitCommitDst(&buf, &ins->dst, mask, sat, 0);
            break;

        case SM4_OP_ADD:
        case SM4_OP_MUL:
        case SM4_OP_MIN:
        case SM4_OP_MAX:
            for (int k = 0; k < 4; k++) {
                if (!(mask & (1u << k))) continue;
                uint32_t vd = 20u + (uint32_t)k;
                JitEmitLoadOpndCh(&buf, sh, imms, &ins->src[0], k, 0u, 1, maxCb);
                JitEmitLoadOpndCh(&buf, sh, imms, &ins->src[1], k, 4u, 1, maxCb);
                uint32_t opEnc = (ins->op == SM4_OP_ADD) ? 0x4E20D400u :
                                 (ins->op == SM4_OP_MUL) ? 0x6E20DC00u :
                                 (ins->op == SM4_OP_MIN) ? 0x4EA0C400u : 0x4E20C400u;
                JitEmit(&buf, opEnc | (4u << 16) | (0u << 5) | vd);
            }
            JitEmitCommitDst(&buf, &ins->dst, mask, sat, 0);
            break;

        case SM4_OP_MAD:
            for (int k = 0; k < 4; k++) {
                if (!(mask & (1u << k))) continue;
                uint32_t vd = 20u + (uint32_t)k;
                JitEmitLoadOpndCh(&buf, sh, imms, &ins->src[0], k, 0u, 1, maxCb);
                JitEmitLoadOpndCh(&buf, sh, imms, &ins->src[1], k, 4u, 1, maxCb);
                JitEmitLoadOpndCh(&buf, sh, imms, &ins->src[2], k, vd, 1, maxCb);
                JitEmit(&buf, 0x4E20CC00u | (4u << 16) | (0u << 5) | vd); /* fmla vD, v0, v4 */
            }
            JitEmitCommitDst(&buf, &ins->dst, mask, sat, 0);
            break;

        case SM4_OP_DIV:
            JitEmit(&buf, 0x4F000400u | 28u); /* movi v28.4s, #0 */
            JitEmit(&buf, 0x4F03F600u | 29u); /* fmov v29.4s, #1.0 */
            for (int k = 0; k < 4; k++) {
                if (!(mask & (1u << k))) continue;
                uint32_t vd = 20u + (uint32_t)k;
                JitEmitLoadOpndCh(&buf, sh, imms, &ins->src[0], k, 0u, 1, maxCb);
                JitEmitLoadOpndCh(&buf, sh, imms, &ins->src[1], k, 4u, 1, maxCb);
                JitEmit(&buf, 0x4EA0D800u | (4u << 5) | 24u);              /* fcmeq v24, v4, #0.0 */
                JitEmit(&buf, 0x6E205800u | (24u << 5) | 24u);             /* mvn v24, v24 (nz) */
                JitEmit(&buf, 0x4EA01C00u | (24u << 16) | (24u << 5) | 25u); /* mov v25, v24 */
                JitEmit(&buf, 0x6E601C00u | (29u << 16) | (4u << 5) | 25u);  /* bsl v25, v4, v29 (sb) */
                JitEmit(&buf, 0x6E20FC00u | (25u << 16) | (0u << 5) | 25u);  /* fdiv v25, v0, v25 */
                JitEmit(&buf, 0x6E601C00u | (28u << 16) | (25u << 5) | 24u); /* bsl v24, v25, v28 */
                JitEmit(&buf, 0x4EA01C00u | (24u << 16) | (24u << 5) | vd);  /* mov vD, v24 */
            }
            JitEmitCommitDst(&buf, &ins->dst, mask, sat, 0);
            break;

        case SM4_OP_DP2:
        case SM4_OP_DP3:
        case SM4_OP_DP4: {
            int nTerms = (ins->op == SM4_OP_DP2) ? 2 : ((ins->op == SM4_OP_DP3) ? 3 : 4);
            JitEmitLoadOpndCh(&buf, sh, imms, &ins->src[0], 0, 0u, 1, maxCb);
            JitEmitLoadOpndCh(&buf, sh, imms, &ins->src[1], 0, 4u, 1, maxCb);
            JitEmit(&buf, 0x6E20DC00u | (4u << 16) | (0u << 5) | 20u); /* fmul v20, v0, v4 */
            for (int t = 1; t < nTerms; t++) {
                JitEmitLoadOpndCh(&buf, sh, imms, &ins->src[0], t, 0u, 1, maxCb);
                JitEmitLoadOpndCh(&buf, sh, imms, &ins->src[1], t, 4u, 1, maxCb);
                JitEmit(&buf, 0x4E20CC00u | (4u << 16) | (0u << 5) | 20u); /* fmla v20, v0, v4 */
            }
            JitEmitCommitDst(&buf, &ins->dst, mask, sat, 1);
            break;
        }

        case SM4_OP_EQ:
        case SM4_OP_NE:
        case SM4_OP_LT:
        case SM4_OP_GE:
            for (int k = 0; k < 4; k++) {
                if (!(mask & (1u << k))) continue;
                uint32_t vd = 20u + (uint32_t)k;
                JitEmitLoadOpndCh(&buf, sh, imms, &ins->src[0], k, 0u, 1, maxCb);
                JitEmitLoadOpndCh(&buf, sh, imms, &ins->src[1], k, 4u, 1, maxCb);
                if (ins->op == SM4_OP_EQ) {
                    JitEmit(&buf, 0x4E20E400u | (4u << 16) | (0u << 5) | vd); /* fcmeq vD, v0, v4 */
                } else if (ins->op == SM4_OP_NE) {
                    JitEmit(&buf, 0x4E20E400u | (4u << 16) | (0u << 5) | vd); /* fcmeq vD, v0, v4 */
                    JitEmit(&buf, 0x6E205800u | (vd << 5) | vd);              /* mvn vD, vD */
                } else if (ins->op == SM4_OP_LT) {
                    JitEmit(&buf, 0x6EA0E400u | (0u << 16) | (4u << 5) | vd); /* fcmgt vD, v4, v0 */
                } else {
                    JitEmit(&buf, 0x6E20E400u | (4u << 16) | (0u << 5) | vd); /* fcmge vD, v0, v4 */
                }
            }
            JitEmitCommitDst(&buf, &ins->dst, mask, 0, 0);
            break;

        case SM4_OP_FRC:
        case SM4_OP_ROUND_NE:
        case SM4_OP_ROUND_NI:
        case SM4_OP_ROUND_PI:
        case SM4_OP_ROUND_Z:
        case SM4_OP_SQRT:
        case SM4_OP_RSQ:
        case SM5_OP_RCP:
            if (ins->op == SM4_OP_SQRT || ins->op == SM4_OP_RSQ || ins->op == SM5_OP_RCP) {
                JitEmit(&buf, 0x4F000400u | 28u); /* movi v28.4s, #0 */
                if (ins->op != SM4_OP_SQRT) JitEmit(&buf, 0x4F03F600u | 29u); /* fmov v29.4s, #1.0 */
            }
            for (int k = 0; k < 4; k++) {
                if (!(mask & (1u << k))) continue;
                uint32_t vd = 20u + (uint32_t)k;
                JitEmitLoadOpndCh(&buf, sh, imms, &ins->src[0], k, 0u, 1, maxCb);
                if (ins->op == SM4_OP_FRC) {
                    JitEmit(&buf, 0x4E219800u | (0u << 5) | 24u);              /* frintm v24, v0 */
                    JitEmit(&buf, 0x4EA0D400u | (24u << 16) | (0u << 5) | vd); /* fsub vD, v0, v24 */
                } else if (ins->op == SM4_OP_ROUND_NI) {
                    JitEmit(&buf, 0x4E219800u | (0u << 5) | vd);
                } else if (ins->op == SM4_OP_ROUND_PI) {
                    JitEmit(&buf, 0x4EA18800u | (0u << 5) | vd);
                } else if (ins->op == SM4_OP_ROUND_Z) {
                    JitEmit(&buf, 0x4EA19800u | (0u << 5) | vd);
                } else if (ins->op == SM4_OP_ROUND_NE) {
                    JitEmit(&buf, 0x4E218800u | (0u << 5) | vd);
                } else if (ins->op == SM4_OP_SQRT) {
                    JitEmit(&buf, 0x4E20C400u | (28u << 16) | (0u << 5) | 24u); /* fmaxnm v24, v0, v28 */
                    JitEmit(&buf, 0x6EA1F800u | (24u << 5) | vd);               /* fsqrt vD, v24 */
                } else if (ins->op == SM5_OP_RCP) {
                    JitEmit(&buf, 0x4EA0D800u | (0u << 5) | 24u);                /* fcmeq v24, v0, #0.0 */
                    JitEmit(&buf, 0x6E205800u | (24u << 5) | 24u);               /* mvn v24, v24 */
                    JitEmit(&buf, 0x4EA01C00u | (24u << 16) | (24u << 5) | 25u); /* mov v25, v24 */
                    JitEmit(&buf, 0x6E601C00u | (29u << 16) | (0u << 5) | 25u);  /* bsl v25, v0, v29 */
                    JitEmit(&buf, 0x6E20FC00u | (25u << 16) | (29u << 5) | 25u); /* fdiv v25, v29, v25 */
                    JitEmit(&buf, 0x6E601C00u | (28u << 16) | (25u << 5) | 24u); /* bsl v24, v25, v28 */
                    JitEmit(&buf, 0x4EA01C00u | (24u << 16) | (24u << 5) | vd);
                } else { /* SM4_OP_RSQ */
                    JitEmit(&buf, 0x4EA0C800u | (0u << 5) | 24u);                /* fcmgt v24, v0, #0.0 */
                    JitEmit(&buf, 0x4EA01C00u | (24u << 16) | (24u << 5) | 25u); /* mov v25, v24 */
                    JitEmit(&buf, 0x6E601C00u | (29u << 16) | (0u << 5) | 25u);  /* bsl v25, v0, v29 */
                    JitEmit(&buf, 0x6EA1F800u | (25u << 5) | 25u);               /* fsqrt v25, v25 */
                    JitEmit(&buf, 0x6E20FC00u | (25u << 16) | (29u << 5) | 25u); /* fdiv v25, v29, v25 */
                    JitEmit(&buf, 0x6E601C00u | (28u << 16) | (25u << 5) | 24u); /* bsl v24, v25, v28 */
                    JitEmit(&buf, 0x4EA01C00u | (24u << 16) | (24u << 5) | vd);
                }
            }
            JitEmitCommitDst(&buf, &ins->dst, mask, sat, 0);
            break;

        case SM4_OP_EXP:
            JitEmitInlineExp2(&buf, sh, imms, &ins->src[0], mask, maxCb);
            JitEmitCommitDst(&buf, &ins->dst, mask, sat, 0);
            break;

        case SM4_OP_LOG:
            JitEmitInlineLog2(&buf, sh, imms, &ins->src[0], mask, maxCb);
            JitEmitCommitDst(&buf, &ins->dst, mask, sat, 0);
            break;

        case SM4_OP_AND:
        case SM4_OP_OR:
        case SM4_OP_XOR:
        case SM4_OP_IADD:
        case SM4_OP_IGE:
        case SM4_OP_ILT:
        case SM4_OP_IEQ:
        case SM4_OP_INE:
        case SM4_OP_UGE:
        case SM4_OP_ULT:
        case SM4_OP_IMAX:
        case SM4_OP_IMIN:
        case SM4_OP_UMAX:
        case SM4_OP_UMIN:
            for (int k = 0; k < 4; k++) {
                if (!(mask & (1u << k))) continue;
                uint32_t vd = 20u + (uint32_t)k;
                JitEmitLoadOpndCh(&buf, sh, imms, &ins->src[0], k, 0u, 2, maxCb);
                JitEmitLoadOpndCh(&buf, sh, imms, &ins->src[1], k, 4u, 2, maxCb);
                if (ins->op == SM4_OP_ILT) {
                    JitEmit(&buf, 0x4EA03400u | (0u << 16) | (4u << 5) | vd); /* cmgt vD, v4, v0 */
                } else if (ins->op == SM4_OP_ULT) {
                    JitEmit(&buf, 0x6EA03400u | (0u << 16) | (4u << 5) | vd); /* cmhi vD, v4, v0 */
                } else if (ins->op == SM4_OP_INE) {
                    JitEmit(&buf, 0x6EA08C00u | (4u << 16) | (0u << 5) | vd); /* cmeq vD, v0, v4 */
                    JitEmit(&buf, 0x6E205800u | (vd << 5) | vd);              /* mvn vD, vD */
                } else {
                    uint32_t opEnc = (ins->op == SM4_OP_AND)  ? 0x4E201C00u :
                                     (ins->op == SM4_OP_OR)   ? 0x4EA01C00u :
                                     (ins->op == SM4_OP_XOR)  ? 0x6E201C00u :
                                     (ins->op == SM4_OP_IADD) ? 0x4EA08400u :
                                     (ins->op == SM4_OP_IGE)  ? 0x4EA03C00u :
                                     (ins->op == SM4_OP_IEQ)  ? 0x6EA08C00u :
                                     (ins->op == SM4_OP_UGE)  ? 0x6EA03C00u :
                                     (ins->op == SM4_OP_IMAX) ? 0x4EA06400u :
                                     (ins->op == SM4_OP_IMIN) ? 0x4EA06C00u :
                                     (ins->op == SM4_OP_UMAX) ? 0x6EA06400u : 0x6EA06C00u;
                    JitEmit(&buf, opEnc | (4u << 16) | (0u << 5) | vd);
                }
            }
            JitEmitCommitDst(&buf, &ins->dst, mask, 0, 0);
            break;

        case SM4_OP_IMAD:
        case SM4_OP_UMAD:
            for (int k = 0; k < 4; k++) {
                if (!(mask & (1u << k))) continue;
                uint32_t vd = 20u + (uint32_t)k;
                JitEmitLoadOpndCh(&buf, sh, imms, &ins->src[0], k, 0u, 2, maxCb);
                JitEmitLoadOpndCh(&buf, sh, imms, &ins->src[1], k, 4u, 2, maxCb);
                JitEmitLoadOpndCh(&buf, sh, imms, &ins->src[2], k, vd, 2, maxCb);
                JitEmit(&buf, 0x4EA09400u | (4u << 16) | (0u << 5) | vd); /* mla vD.4s, v0.4s, v4.4s */
            }
            JitEmitCommitDst(&buf, &ins->dst, mask, 0, 0);
            break;

        case SM4_OP_ISHL:
        case SM4_OP_ISHR:
        case SM4_OP_USHR:
            JitEmitLoadFloatImm(&buf, 28u, 31u); /* mask & 31 */
            for (int k = 0; k < 4; k++) {
                if (!(mask & (1u << k))) continue;
                uint32_t vd = 20u + (uint32_t)k;
                JitEmitLoadOpndCh(&buf, sh, imms, &ins->src[0], k, 0u, 2, maxCb);
                JitEmitLoadOpndCh(&buf, sh, imms, &ins->src[1], k, 4u, 2, maxCb);
                JitEmit(&buf, 0x4E201C00u | (28u << 16) | (4u << 5) | 4u); /* and v4, v4, #31 */
                if (ins->op != SM4_OP_ISHL) {
                    JitEmit(&buf, 0x6EA0B800u | (4u << 5) | 4u); /* neg v4.4s, v4.4s */
                }
                uint32_t sEnc = (ins->op == SM4_OP_USHR) ? 0x6EA04400u : 0x4EA04400u; /* ushl / sshl */
                JitEmit(&buf, sEnc | (4u << 16) | (0u << 5) | vd);
            }
            JitEmitCommitDst(&buf, &ins->dst, mask, 0, 0);
            break;

        case SM4_OP_NOT:
        case SM4_OP_INEG:
        case SM5_OP_COUNTBITS:
            for (int k = 0; k < 4; k++) {
                if (!(mask & (1u << k))) continue;
                uint32_t vd = 20u + (uint32_t)k;
                JitEmitLoadOpndCh(&buf, sh, imms, &ins->src[0], k, 0u, 2, maxCb);
                if (ins->op == SM5_OP_COUNTBITS) {
                    JitEmit(&buf, 0x4E205800u | (0u  << 5) | 24u); /* cnt v24.16b, v0.16b */
                    JitEmit(&buf, 0x6E202800u | (24u << 5) | 24u); /* uaddlp v24.8h, v24.16b */
                    JitEmit(&buf, 0x6E602800u | (24u << 5) | vd);  /* uaddlp vD.4s, v24.8h */
                } else {
                    uint32_t uEnc = (ins->op == SM4_OP_NOT) ? 0x6E205800u : 0x6EA0B800u; /* mvn / neg */
                    JitEmit(&buf, uEnc | (0u << 5) | vd);
                }
            }
            JitEmitCommitDst(&buf, &ins->dst, mask, 0, 0);
            break;

        case SM4_OP_FTOI:
        case SM4_OP_FTOU:
        case SM4_OP_ITOF:
        case SM4_OP_UTOF:
            for (int k = 0; k < 4; k++) {
                if (!(mask & (1u << k))) continue;
                uint32_t vd = 20u + (uint32_t)k;
                int isFtoInt = (ins->op == SM4_OP_FTOI || ins->op == SM4_OP_FTOU);
                JitEmitLoadOpndCh(&buf, sh, imms, &ins->src[0], k, 0u, isFtoInt ? 1 : 2, maxCb);
                uint32_t opEnc = (ins->op == SM4_OP_FTOI) ? 0x4EA1B800u :
                                 (ins->op == SM4_OP_FTOU) ? 0x6EA1B800u :
                                 (ins->op == SM4_OP_ITOF) ? 0x4E21D800u : 0x6E21D800u;
                JitEmit(&buf, opEnc | (0u << 5) | vd);
            }
            JitEmitCommitDst(&buf, &ins->dst, mask, (ins->op == SM4_OP_FTOI || ins->op == SM4_OP_FTOU) ? 0 : sat, 0);
            break;

        case SM4_OP_DERIV_RTX:
        case SM4_OP_DERIV_RTY:
        case SM5_OP_DERIV_RTX_COARSE:
        case SM5_OP_DERIV_RTX_FINE:
        case SM5_OP_DERIV_RTY_COARSE:
        case SM5_OP_DERIV_RTY_FINE:
            JitEmit(&buf, 0x4F000400u | 20u); /* movi v20.4s, #0 */
            JitEmitCommitDst(&buf, &ins->dst, mask, 0, 1);
            break;

        case SM4_OP_SAMPLE:
        case SM4_OP_SAMPLE_L:
        case SM4_OP_SAMPLE_B:
        case SM4_OP_SAMPLE_D: {
            uint32_t offPacked = ((uint32_t)(uint8_t)ins->texOffU) | (((uint32_t)(uint8_t)ins->texOffV) << 8);
            JitEmitLoadOpndCh(&buf, sh, imms, &ins->src[0], 0, 0u, 1, maxCb);
            JitEmitLoadOpndCh(&buf, sh, imms, &ins->src[0], 1, 1u, 1, maxCb);
            JitEmit(&buf, 0x3D800000u | (0u << 10) | (23u << 5) | 0u);  /* str q0, [x23, #0] */
            JitEmit(&buf, 0x3D800000u | (1u << 10) | (23u << 5) | 1u);  /* str q1, [x23, #16] */
            JitEmit(&buf, 0xAA1303E0u);                                 /* mov x0, x19 */
            JitEmit(&buf, 0x52800000u | ((ins->src[1].idx0 & 0xFFFFu) << 5) | 1u); /* movz w1, #tSlot */
            JitEmit(&buf, 0x52800000u | ((ins->src[2].idx0 & 0xFFFFu) << 5) | 2u); /* movz w2, #sSlot */
            JitEmit(&buf, 0x52800000u | ((offPacked & 0xFFFFu) << 5) | 3u);        /* movz w3, #offPacked */
            JitEmit(&buf, 0xF9400000u | (0u << 10) | (24u << 5) | 9u);  /* ldr x9, [x24, #0] */
            JitEmit(&buf, 0xD63F0000u | (9u << 5));                     /* blr x9 */
            for (int k = 0; k < 4; k++) {
                if (!(mask & (1u << k))) continue;
                uint32_t ch = (ins->src[1].flags & HTN11_OPND_IDSWZ) ? (uint32_t)k : (uint32_t)ins->src[1].swz[k];
                JitEmit(&buf, 0x3DC00000u | (ch << 10) | (23u << 5) | (20u + (uint32_t)k));
            }
            JitEmitCommitDst(&buf, &ins->dst, mask, sat, 0);
            break;
        }

        case SM4_OP_LD:
        case SM4_OP_LD_MS: {
            uint32_t offPacked = ((uint32_t)(uint8_t)ins->texOffU) | (((uint32_t)(uint8_t)ins->texOffV) << 8);
            JitEmitLoadOpndCh(&buf, sh, imms, &ins->src[0], 0, 0u, 2, maxCb);
            JitEmitLoadOpndCh(&buf, sh, imms, &ins->src[0], 1, 1u, 2, maxCb);
            if (ins->op == SM4_OP_LD_MS) {
                JitEmit(&buf, 0x4F000400u | 2u); /* movi v2.4s, #0 (MS textures always use mip 0) */
            } else {
                JitEmitLoadOpndCh(&buf, sh, imms, &ins->src[0], 2, 2u, 2, maxCb);
            }
            JitEmit(&buf, 0x3D800000u | (0u << 10) | (23u << 5) | 0u);  /* str q0, [x23, #0] */
            JitEmit(&buf, 0x3D800000u | (1u << 10) | (23u << 5) | 1u);  /* str q1, [x23, #16] */
            JitEmit(&buf, 0x3D800000u | (2u << 10) | (23u << 5) | 2u);  /* str q2, [x23, #32] */
            JitEmit(&buf, 0xAA1303E0u);                                 /* mov x0, x19 */
            JitEmit(&buf, 0x52800000u | ((ins->src[1].idx0 & 0xFFFFu) << 5) | 1u); /* movz w1, #tSlot */
            JitEmit(&buf, 0x52800000u | ((offPacked & 0xFFFFu) << 5) | 2u);        /* movz w2, #offPacked */
            JitEmit(&buf, 0xF9400000u | (3u << 10) | (24u << 5) | 9u);  /* ldr x9, [x24, #24] */
            JitEmit(&buf, 0xD63F0000u | (9u << 5));                     /* blr x9 */
            for (int k = 0; k < 4; k++) {
                if (!(mask & (1u << k))) continue;
                uint32_t ch = (ins->src[1].flags & HTN11_OPND_IDSWZ) ? (uint32_t)k : (uint32_t)ins->src[1].swz[k];
                JitEmit(&buf, 0x3DC00000u | (ch << 10) | (23u << 5) | (20u + (uint32_t)k));
            }
            JitEmitCommitDst(&buf, &ins->dst, mask, sat, 0);
            break;
        }

        case SM4_OP_SINCOS: {
            uint32_t mSin = (ins->dst.type  != SM4_OPERAND_NULL) ? ins->dst.mask  : 0u;
            uint32_t mCos = (ins->dst2.type != SM4_OPERAND_NULL) ? ins->dst2.mask : 0u;
            uint32_t mAll = mSin | mCos;
            if (mAll == 0u) break;
            for (int k = 0; k < 4; k++) {
                if (!(mAll & (1u << k))) continue;
                JitEmitLoadOpndCh(&buf, sh, imms, &ins->src[0], k, 0u, 1, maxCb);
                JitEmit(&buf, 0x3D800000u | ((uint32_t)k << 10) | (23u << 5) | 0u); /* str q0, [x23, #k*16] */
            }
            JitEmit(&buf, 0xAA1303E0u);                                    /* mov x0, x19 */
            JitEmit(&buf, 0x52800000u | ((mAll & 0xFu) << 5) | 1u);        /* movz w1, #mAll */
            JitEmit(&buf, 0xF9400000u | (5u << 10) | (24u << 5) | 9u);     /* ldr x9, [x24, #40] */
            JitEmit(&buf, 0xD63F0000u | (9u << 5));                        /* blr x9 */
            if (mSin) {
                for (int k = 0; k < 4; k++) {
                    if (!(mSin & (1u << k))) continue;
                    JitEmit(&buf, 0x3DC00000u | ((uint32_t)k << 10) | (23u << 5) | (20u + (uint32_t)k));
                }
                JitEmitCommitDst(&buf, &ins->dst, mSin, sat, 0);
            }
            if (mCos) {
                for (int k = 0; k < 4; k++) {
                    if (!(mCos & (1u << k))) continue;
                    JitEmit(&buf, 0x3DC00000u | ((uint32_t)(4 + k) << 10) | (23u << 5) | (20u + (uint32_t)k));
                }
                JitEmitCommitDst(&buf, &ins->dst2, mCos, sat, 0);
            }
            break;
        }

        case SM4_OP_RESINFO: {
            JitEmitLoadOpndCh(&buf, sh, imms, &ins->src[0], 0, 0u, 2, maxCb);
            JitEmit(&buf, 0x3D800000u | (0u << 10) | (23u << 5) | 0u);  /* str q0, [x23, #0] */
            JitEmit(&buf, 0xAA1303E0u);                                 /* mov x0, x19 */
            JitEmit(&buf, 0x52800000u | ((ins->src[1].idx0 & 0xFFFFu) << 5) | 1u); /* movz w1, #tSlot */
            JitEmit(&buf, 0x52800000u | ((ins->retType & 0x3u) << 5) | 2u);        /* movz w2, #retType */
            JitEmit(&buf, 0xF9400000u | (4u << 10) | (24u << 5) | 9u);  /* ldr x9, [x24, #32] */
            JitEmit(&buf, 0xD63F0000u | (9u << 5));                     /* blr x9 */
            for (int k = 0; k < 4; k++) {
                if (!(mask & (1u << k))) continue;
                uint32_t ch = (ins->src[1].flags & HTN11_OPND_IDSWZ) ? (uint32_t)k : (uint32_t)ins->src[1].swz[k];
                JitEmit(&buf, 0x3DC00000u | (ch << 10) | (23u << 5) | (20u + (uint32_t)k));
            }
            JitEmitCommitDst(&buf, &ins->dst, mask, 0, 0);
            break;
        }

        default:
            buf.err = 1;
            break;
        }
    }

    insnPos[sh->NumInsns] = buf.len;
    JitEmit(&buf, 0xA9446BF9u); /* ldp x25, x26, [sp, #64] */
    JitEmit(&buf, 0xA94363F7u); /* ldp x23, x24, [sp, #48] */
    JitEmit(&buf, 0xA9425BF5u); /* ldp x21, x22, [sp, #32] */
    JitEmit(&buf, 0xA94153F3u); /* ldp x19, x20, [sp, #16] */
    JitEmit(&buf, 0xA8C57BFDu); /* ldp x29, x30, [sp], #80 */
    JitEmit(&buf, 0xD65F03C0u); /* ret */

    /* Patch all forward & backward branch targets */
    for (uint32_t p = 0u; p < nPatches && !buf.err; p++) {
        uint32_t from = patches[p].codeIdx;
        uint32_t to   = insnPos[patches[p].targetIp];
        int32_t  rel  = (int32_t)to - (int32_t)from;
        if (patches[p].kind == 0u) {
            if (rel < -(1 << 25) || rel >= (1 << 25)) { buf.err = 1; break; }
            buf.code[from] |= ((uint32_t)rel & 0x03FFFFFFu);
        } else {
            if (rel < -(1 << 18) || rel >= (1 << 18)) { buf.err = 1; break; }
            buf.code[from] |= (((uint32_t)rel & 0x7FFFFu) << 5);
        }
    }

    if (!buf.err && buf.code && buf.len > 0u) {
        SIZE_T byteSz = (SIZE_T)buf.len * sizeof(uint32_t);
        void *execMem = VirtualAlloc(NULL, byteSz, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
        if (execMem) {
            memcpy(execMem, buf.code, byteSz);
            DWORD oldProt = 0u;
            if (VirtualProtect(execMem, byteSz, PAGE_EXECUTE_READ, &oldProt)) {
                FlushInstructionCache(GetCurrentProcess(), execMem, byteSz);
                sh->JitCode = execMem;
                sh->JitSize = (uint32_t)byteSz;
                memcpy(sh->JitMaxCbIdx, maxCb, sizeof(maxCb));
            } else {
                VirtualFree(execMem, 0u, MEM_RELEASE);
            }
        }
    }
    if (buf.code) free(buf.code);
    free(insnPos);
    free(patches);
}
#endif
#endif

/* =========================================================================
 * Input Assembler Vertex Fetch
 * ========================================================================= */
static void FetchVertexAttribute(const uint8_t *ptr, uint32_t fmt, HTN11_VEC4 *out)
{
    out->f[0] = 0.0f; out->f[1] = 0.0f; out->f[2] = 0.0f; out->f[3] = 1.0f;
    switch (fmt) {
    case 2u:
        memcpy(out->f, ptr, 16u); break;
    case 3u: case 4u:
        memcpy(out->u, ptr, 16u); break;
    case 6u:
        memcpy(out->f, ptr, 12u); break;
    case 16u:
        memcpy(out->f, ptr, 8u); break;
    case 17u: case 18u:
        memcpy(out->u, ptr, 8u); break;
    case 41u:
        memcpy(out->f, ptr, 4u); break;
    case 42u: case 43u:
        memcpy(out->u, ptr, 4u); break;
    case 28u:
        out->f[0] = (float)ptr[0] * (1.0f / 255.0f);
        out->f[1] = (float)ptr[1] * (1.0f / 255.0f);
        out->f[2] = (float)ptr[2] * (1.0f / 255.0f);
        out->f[3] = (float)ptr[3] * (1.0f / 255.0f);
        break;
    case 87u:
        out->f[0] = (float)ptr[2] * (1.0f / 255.0f);
        out->f[1] = (float)ptr[1] * (1.0f / 255.0f);
        out->f[2] = (float)ptr[0] * (1.0f / 255.0f);
        out->f[3] = (float)ptr[3] * (1.0f / 255.0f);
        break;
    case 30u:
        out->u[0] = ptr[0]; out->u[1] = ptr[1]; out->u[2] = ptr[2]; out->u[3] = ptr[3];
        break;
    case 10u: {
        const uint16_t *p = (const uint16_t *)ptr;
        for (int k = 0; k < 4; k++) out->f[k] = HalfToFloat(p[k]);
        break;
    }
    case 11u: {
        const uint16_t *p = (const uint16_t *)ptr;
        for (int k = 0; k < 4; k++) out->f[k] = (float)p[k] * (1.0f / 65535.0f);
        break;
    }
    case 12u: {
        const uint16_t *p = (const uint16_t *)ptr;
        for (int k = 0; k < 4; k++) out->u[k] = p[k];
        break;
    }
    case 13u: {
        const int16_t *p = (const int16_t *)ptr;
        for (int k = 0; k < 4; k++) out->f[k] = (float)p[k] * (1.0f / 32767.0f);
        break;
    }
    case 14u: {
        const int16_t *p = (const int16_t *)ptr;
        for (int k = 0; k < 4; k++) out->i[k] = p[k];
        break;
    }
    case 34u: {
        const uint16_t *p = (const uint16_t *)ptr;
        out->f[0] = HalfToFloat(p[0]); out->f[1] = HalfToFloat(p[1]);
        break;
    }
    case 35u: {
        const uint16_t *p = (const uint16_t *)ptr;
        out->f[0] = (float)p[0] * (1.0f / 65535.0f); out->f[1] = (float)p[1] * (1.0f / 65535.0f);
        break;
    }
    case 36u: {
        const uint16_t *p = (const uint16_t *)ptr;
        out->u[0] = p[0]; out->u[1] = p[1];
        break;
    }
    case 37u: {
        const int16_t *p = (const int16_t *)ptr;
        out->f[0] = (float)p[0] * (1.0f / 32767.0f); out->f[1] = (float)p[1] * (1.0f / 32767.0f);
        break;
    }
    case 38u: {
        const int16_t *p = (const int16_t *)ptr;
        out->i[0] = p[0]; out->i[1] = p[1];
        break;
    }
    default:
        memcpy(out->f, ptr, 4u);
        break;
    }
}

typedef struct _RAST_VTX {
    float      sx, sy, sz, invW;
    HTN11_VEC4 attr[HTN11_MAX_REGS];
} RAST_VTX;

static void RunVertexShader(
    SM4_VM *vm,
    const HTN11_DEVICE *dev,
    uint32_t vtxIdx,
    uint32_t instIdx,
    float vpX, float vpY, float vpW, float vpH,
    RAST_VTX *outV)
{
    uint32_t nTemps = dev->BoundVs->NumTemps;
    if (nTemps > HTN11_MAX_TEMPS) nTemps = HTN11_MAX_TEMPS;
    if (nTemps > 0u) memset(vm->r, 0, (size_t)nTemps * sizeof(HTN11_VEC4));
    uint32_t nIn = dev->BoundVs->MaxInReg;
    if (nIn > HTN11_MAX_REGS) nIn = HTN11_MAX_REGS;
    if (nIn > 0u) memset(vm->in, 0, (size_t)nIn * sizeof(HTN11_VEC4));
    uint32_t nOut = dev->BoundVs->MaxOutReg;
    if (nOut > HTN11_MAX_REGS) nOut = HTN11_MAX_REGS;
    if (nOut > 0u) memset(vm->out, 0, (size_t)nOut * sizeof(HTN11_VEC4));
    vm->discarded = 0;

    if (dev->BoundLayout && dev->BoundLayout->Magic == HTN11_LAYOUT_MAGIC) {
        for (uint32_t e = 0; e < dev->BoundLayout->NumElements; e++) {
            const D3D10DDIARG_INPUT_ELEMENT_DESC *el = &dev->BoundLayout->Elements[e];
            uint32_t slot = el->InputSlot;
            uint32_t reg  = el->InputRegister;
            if (slot >= 16u || reg >= HTN11_MAX_REGS) continue;
            const HTN11_RESOURCE *vb = dev->BoundVb[slot];
            if (!vb || vb->Magic != HTN11_RESOURCE_MAGIC || !vb->CpuPtr) continue;
            uint32_t idx = (el->InputSlotClass == 1u)
                ? (el->InstanceDataStepRate ? (instIdx / el->InstanceDataStepRate) : 0u)
                : vtxIdx;
            uint64_t off = (uint64_t)dev->VbOffset[slot] + (uint64_t)idx * dev->VbStride[slot] + el->AlignedByteOffset;
            if (off + 4u <= vb->TotalSize) {
                FetchVertexAttribute((const uint8_t *)vb->CpuPtr + off, el->Format, &vm->in[reg]);
            }
        }
    }

    if (dev->BoundVs->VertIdReg < HTN11_MAX_REGS) {
        vm->in[dev->BoundVs->VertIdReg].u[0] = vtxIdx;
    }
    if (dev->BoundVs->InstIdReg < HTN11_MAX_REGS) {
        vm->in[dev->BoundVs->InstIdReg].u[0] = instIdx;
    }

    ExecuteShader(vm);

    uint32_t posReg = (dev->BoundVs->PosReg < HTN11_MAX_REGS) ? dev->BoundVs->PosReg : 0u;
    float cx = vm->out[posReg].f[0];
    float cy = vm->out[posReg].f[1];
    float cz = vm->out[posReg].f[2];
    float cw = vm->out[posReg].f[3];
    if (fabsf(cw) < 1e-7f) cw = 1.0f;
    float invW = 1.0f / cw;

    outV->sx   = vpX + (cx * invW * 0.5f + 0.5f) * vpW;
    outV->sy   = vpY + (0.5f - cy * invW * 0.5f) * vpH;
    outV->sz   = cz * invW;
    outV->invW = invW;

    for (uint32_t i = 0; i < nOut; i++) {
        outV->attr[i] = vm->out[i];
    }
}

/* =========================================================================
 * Output Merger Blending & Pixel Store
 * ========================================================================= */
static void EvalBlendFactor(
    uint32_t factor,
    const float src[4],
    const float src1[4],
    const float dst[4],
    const float bf[4],
    float out[4])
{
    switch (factor) {
    case 1u: out[0] = 0.0f; out[1] = 0.0f; out[2] = 0.0f; out[3] = 0.0f; break;
    case 2u: out[0] = 1.0f; out[1] = 1.0f; out[2] = 1.0f; out[3] = 1.0f; break;
    case 3u: out[0] = src[0]; out[1] = src[1]; out[2] = src[2]; out[3] = src[3]; break;
    case 4u: out[0] = 1.0f - src[0]; out[1] = 1.0f - src[1]; out[2] = 1.0f - src[2]; out[3] = 1.0f - src[3]; break;
    case 5u: out[0] = src[3]; out[1] = src[3]; out[2] = src[3]; out[3] = src[3]; break;
    case 6u: out[0] = 1.0f - src[3]; out[1] = 1.0f - src[3]; out[2] = 1.0f - src[3]; out[3] = 1.0f - src[3]; break;
    case 7u: out[0] = dst[3]; out[1] = dst[3]; out[2] = dst[3]; out[3] = dst[3]; break;
    case 8u: out[0] = 1.0f - dst[3]; out[1] = 1.0f - dst[3]; out[2] = 1.0f - dst[3]; out[3] = 1.0f - dst[3]; break;
    case 9u: out[0] = dst[0]; out[1] = dst[1]; out[2] = dst[2]; out[3] = dst[3]; break;
    case 10u: out[0] = 1.0f - dst[0]; out[1] = 1.0f - dst[1]; out[2] = 1.0f - dst[2]; out[3] = 1.0f - dst[3]; break;
    case 11u: {
        float f = (src[3] < (1.0f - dst[3])) ? src[3] : (1.0f - dst[3]);
        out[0] = f; out[1] = f; out[2] = f; out[3] = 1.0f;
        break;
    }
    case 14u: out[0] = bf[0]; out[1] = bf[1]; out[2] = bf[2]; out[3] = bf[3]; break;
    case 15u: out[0] = 1.0f - bf[0]; out[1] = 1.0f - bf[1]; out[2] = 1.0f - bf[2]; out[3] = 1.0f - bf[3]; break;
    case 16u: out[0] = src1[0]; out[1] = src1[1]; out[2] = src1[2]; out[3] = src1[3]; break;
    case 17u: out[0] = 1.0f - src1[0]; out[1] = 1.0f - src1[1]; out[2] = 1.0f - src1[2]; out[3] = 1.0f - src1[3]; break;
    case 18u: out[0] = src1[3]; out[1] = src1[3]; out[2] = src1[3]; out[3] = src1[3]; break;
    case 19u: out[0] = 1.0f - src1[3]; out[1] = 1.0f - src1[3]; out[2] = 1.0f - src1[3]; out[3] = 1.0f - src1[3]; break;
    default:  out[0] = 1.0f; out[1] = 1.0f; out[2] = 1.0f; out[3] = 1.0f; break;
    }
}

static inline float ApplyBlendOp(uint32_t op, float s, float d)
{
    switch (op) {
    case 2u: return s - d;
    case 3u: return d - s;
    case 4u: return (s < d) ? s : d;
    case 5u: return (s > d) ? s : d;
    default: return s + d;
    }
}

static inline void WriteRtPixelSub(
    HTN11_RESOURCE *rt,
    uint32_t rtMip, uint32_t rtSlice,
    uint8_t *base, uint32_t rtPitch,
    uint32_t fmt,
    int32_t x, int32_t y,
    const float src[4],
    const float src1[4],
    const HTN11_BLEND_STATE *bs,
    const float bf[4])
{
    uint8_t writeMask = 0xFu;

    /* Fast path for 32-bit BGRA/BGRX/RGBA surfaces with full write mask */
    int isBgra = (fmt == 87u || fmt == 88u || fmt == 91u || fmt == 93u);
    int isRgba = (fmt == 28u || fmt == 29u);
    if ((isBgra || isRgba) && (!bs || bs->Magic != HTN11_BLEND_MAGIC ||
        (!bs->BlendEnable && bs->WriteMask == 0xFu))) {
        uint32_t r8 = (uint32_t)(Clamp01(src[0]) * 255.0f + 0.5f);
        uint32_t g8 = (uint32_t)(Clamp01(src[1]) * 255.0f + 0.5f);
        uint32_t b8 = (uint32_t)(Clamp01(src[2]) * 255.0f + 0.5f);
        uint32_t a8 = (uint32_t)(Clamp01(src[3]) * 255.0f + 0.5f);
        ((uint32_t *)(base + (size_t)y * rtPitch))[x] = isBgra
            ? ((a8 << 24) | (r8 << 16) | (g8 << 8) | b8)
            : ((a8 << 24) | (b8 << 16) | (g8 << 8) | r8);
        return;
    }

    float finalC[4] = { src[0], src[1], src[2], src[3] };
    if (bs && bs->Magic == HTN11_BLEND_MAGIC) {
        writeMask = bs->WriteMask;
        if (writeMask == 0u) return;
        if (bs->BlendEnable) {
            if ((isBgra || isRgba) && writeMask == 0xFu &&
                bs->BlendOp == 1u && bs->BlendOpAlpha == 1u &&
                (bs->SrcBlend == 2u || bs->SrcBlend == 5u) && bs->DestBlend == 6u &&
                (bs->SrcBlendAlpha == 2u || bs->SrcBlendAlpha == 5u) && bs->DestBlendAlpha == 6u) {
                float sr = Clamp01(src[0]);
                float sg = Clamp01(src[1]);
                float sb = Clamp01(src[2]);
                float a  = Clamp01(src[3]);
                if (a <= 0.002f && (bs->SrcBlend == 5u || (sr <= 0.002f && sg <= 0.002f && sb <= 0.002f))) {
                    return;
                }
                uint32_t *dstPtr = &((uint32_t *)(base + (size_t)y * rtPitch))[x];
                if (a >= 0.998f) {
                    uint32_t r8 = (uint32_t)(sr * 255.0f + 0.5f);
                    uint32_t g8 = (uint32_t)(sg * 255.0f + 0.5f);
                    uint32_t b8 = (uint32_t)(sb * 255.0f + 0.5f);
                    *dstPtr = isBgra ? (0xFF000000u | (r8 << 16) | (g8 << 8) | b8)
                                     : (0xFF000000u | (b8 << 16) | (g8 << 8) | r8);
                    return;
                }
                uint32_t dpx = *dstPtr;
                float invA = 1.0f - a;
                float dr = (float)(isBgra ? ((dpx >> 16) & 0xFFu) : (dpx & 0xFFu)) * (1.0f / 255.0f);
                float dg = (float)((dpx >> 8) & 0xFFu) * (1.0f / 255.0f);
                float db = (float)(isBgra ? (dpx & 0xFFu) : ((dpx >> 16) & 0xFFu)) * (1.0f / 255.0f);
                float da = (float)((dpx >> 24) & 0xFFu) * (1.0f / 255.0f);
                float sf  = (bs->SrcBlend == 5u) ? a : 1.0f;
                float sfa = (bs->SrcBlendAlpha == 5u) ? a : 1.0f;
                uint32_t r8 = (uint32_t)(Clamp01(sr * sf + dr * invA) * 255.0f + 0.5f);
                uint32_t g8 = (uint32_t)(Clamp01(sg * sf + dg * invA) * 255.0f + 0.5f);
                uint32_t b8 = (uint32_t)(Clamp01(sb * sf + db * invA) * 255.0f + 0.5f);
                uint32_t a8 = (uint32_t)(Clamp01(a * sfa + da * invA) * 255.0f + 0.5f);
                *dstPtr = isBgra ? ((a8 << 24) | (r8 << 16) | (g8 << 8) | b8)
                                 : ((a8 << 24) | (b8 << 16) | (g8 << 8) | r8);
                return;
            }

            HTN11_VEC4 dstVec = { { { 0.0f, 0.0f, 0.0f, 0.0f } } };
            int needDstRead = 1;
            if (writeMask == 0xFu && bs->BlendOp == 1u && bs->BlendOpAlpha == 1u) {
                if (bs->DestBlend == 1u && bs->DestBlendAlpha == 1u) {
                    needDstRead = 0;
                } else if (bs->DestBlend == 6u && bs->DestBlendAlpha == 6u) {
                    if (src[3] >= 0.998f) {
                        needDstRead = 0;
                    } else if (src[3] <= 0.002f &&
                               (bs->SrcBlend == 5u ||
                                (bs->SrcBlend == 2u && src[0] <= 0.002f && src[1] <= 0.002f && src[2] <= 0.002f)) &&
                               (bs->SrcBlendAlpha == 2u || bs->SrcBlendAlpha == 5u)) {
                        return;
                    }
                }
            }
            if (needDstRead) ReadTexelSub(rt, rtMip, rtSlice, fmt, x, y, &dstVec);
            float sf[4], df[4], sfa[4], dfa[4];
            EvalBlendFactor(bs->SrcBlend,      src, src1, dstVec.f, bf, sf);
            EvalBlendFactor(bs->DestBlend,     src, src1, dstVec.f, bf, df);
            EvalBlendFactor(bs->SrcBlendAlpha, src, src1, dstVec.f, bf, sfa);
            EvalBlendFactor(bs->DestBlendAlpha,src, src1, dstVec.f, bf, dfa);
            finalC[0] = ApplyBlendOp(bs->BlendOp,      src[0] * sf[0],  dstVec.f[0] * df[0]);
            finalC[1] = ApplyBlendOp(bs->BlendOp,      src[1] * sf[1],  dstVec.f[1] * df[1]);
            finalC[2] = ApplyBlendOp(bs->BlendOp,      src[2] * sf[2],  dstVec.f[2] * df[2]);
            finalC[3] = ApplyBlendOp(bs->BlendOpAlpha, src[3] * sfa[3], dstVec.f[3] * dfa[3]);
        }
        if (writeMask != 0xFu) {
            HTN11_VEC4 dstVec;
            ReadTexelSub(rt, rtMip, rtSlice, fmt, x, y, &dstVec);
            for (int k = 0; k < 4; k++) {
                if (!(writeMask & (1u << k))) finalC[k] = dstVec.f[k];
            }
        }
    }

    uint32_t r8 = (uint32_t)(Clamp01(finalC[0]) * 255.0f + 0.5f);
    uint32_t g8 = (uint32_t)(Clamp01(finalC[1]) * 255.0f + 0.5f);
    uint32_t b8 = (uint32_t)(Clamp01(finalC[2]) * 255.0f + 0.5f);
    uint32_t a8 = (uint32_t)(Clamp01(finalC[3]) * 255.0f + 0.5f);

    switch (fmt) {
    case 87u: case 88u: case 91u: case 93u:
        ((uint32_t *)(base + (size_t)y * rtPitch))[x] =
            (a8 << 24) | (r8 << 16) | (g8 << 8) | b8;
        break;
    case 28u: case 29u:
        ((uint32_t *)(base + (size_t)y * rtPitch))[x] =
            (a8 << 24) | (b8 << 16) | (g8 << 8) | r8;
        break;
    case 24u: {
        uint32_t r10 = (uint32_t)(Clamp01(finalC[0]) * 1023.0f + 0.5f);
        uint32_t g10 = (uint32_t)(Clamp01(finalC[1]) * 1023.0f + 0.5f);
        uint32_t b10 = (uint32_t)(Clamp01(finalC[2]) * 1023.0f + 0.5f);
        uint32_t a2  = (uint32_t)(Clamp01(finalC[3]) * 3.0f    + 0.5f);
        ((uint32_t *)(base + (size_t)y * rtPitch))[x] =
            (a2 << 30) | (b10 << 20) | (g10 << 10) | r10;
        break;
    }
    case 65u:
        (base + (size_t)y * rtPitch)[x] = (uint8_t)a8;
        break;
    case 61u:
        (base + (size_t)y * rtPitch)[x] = (uint8_t)r8;
        break;
    case 49u:
        ((uint16_t *)(base + (size_t)y * rtPitch))[x] = (uint16_t)r8 | ((uint16_t)g8 << 8);
        break;
    case 54u:
        ((uint16_t *)(base + (size_t)y * rtPitch))[x] = FloatToHalf(finalC[0]);
        break;
    case 56u:
        ((uint16_t *)(base + (size_t)y * rtPitch))[x] = (uint16_t)(Clamp01(finalC[0]) * 65535.0f + 0.5f);
        break;
    case 41u:
        ((float *)(base + (size_t)y * rtPitch))[x] = finalC[0];
        break;
    case 10u: {
        uint16_t *p = (uint16_t *)(base + (size_t)y * rtPitch) + (size_t)x * 4u;
        p[0] = FloatToHalf(finalC[0]); p[1] = FloatToHalf(finalC[1]);
        p[2] = FloatToHalf(finalC[2]); p[3] = FloatToHalf(finalC[3]);
        break;
    }
    case 11u: {
        uint16_t *p = (uint16_t *)(base + (size_t)y * rtPitch) + (size_t)x * 4u;
        p[0] = (uint16_t)(Clamp01(finalC[0]) * 65535.0f + 0.5f);
        p[1] = (uint16_t)(Clamp01(finalC[1]) * 65535.0f + 0.5f);
        p[2] = (uint16_t)(Clamp01(finalC[2]) * 65535.0f + 0.5f);
        p[3] = (uint16_t)(Clamp01(finalC[3]) * 65535.0f + 0.5f);
        break;
    }
    case 2u: {
        float *p = (float *)(base + (size_t)y * rtPitch) + (size_t)x * 4u;
        p[0] = finalC[0]; p[1] = finalC[1]; p[2] = finalC[2]; p[3] = finalC[3];
        break;
    }
    default:
        if (rt->Bpp == 4u) {
            ((uint32_t *)(base + (size_t)y * rtPitch))[x] =
                (a8 << 24) | (r8 << 16) | (g8 << 8) | b8;
        }
        break;
    }
}

#if defined(__aarch64__) && defined(__ARM_NEON)
static inline void WriteRtPixels4Sub(
    HTN11_RESOURCE *rt,
    uint32_t rtMip, uint32_t rtSlice,
    uint8_t *rtBase, uint32_t rtPitch,
    uint32_t fmt,
    int32_t x,
    int32_t y,
    const float32x4_t out0[4],
    const float32x4_t out1[4],
    uint32x4_t discardMask,
    const HTN11_BLEND_STATE *bs,
    const float bf[4])
{
    int hasDisc = (vmaxvq_u32(discardMask) != 0u);
    if (hasDisc && vminvq_u32(discardMask) != 0u) return;
    int isBgra = (fmt == 87u || fmt == 88u || fmt == 91u || fmt == 93u);
    int isRgba = (fmt == 28u || fmt == 29u);
    int blendEn = (bs && bs->Magic == HTN11_BLEND_MAGIC) ? bs->BlendEnable : 0;
    uint8_t wMask = (bs && bs->Magic == HTN11_BLEND_MAGIC) ? bs->WriteMask : 0xFu;
    if (wMask == 0u) return;

    if (!hasDisc && (isBgra || isRgba) && wMask == 0xFu &&
        (!blendEn ||
         (bs->BlendOp == 1u && bs->BlendOpAlpha == 1u &&
          (bs->SrcBlend == 2u || bs->SrcBlend == 5u) && bs->DestBlend == 6u &&
          (bs->SrcBlendAlpha == 2u || bs->SrcBlendAlpha == 5u) && bs->DestBlendAlpha == 6u))) {
        const float32x4_t vZero = vdupq_n_f32(0.0f);
        const float32x4_t vOne  = vdupq_n_f32(1.0f);
        const float32x4_t v255  = vdupq_n_f32(255.0f);
        const float32x4_t vHalf = vdupq_n_f32(0.5f);

        /* D3D11 UNORM RT blending clamps shader outputs to [0, 1] before blend factors (prevents invA < 0) */
        float32x4_t r = vminq_f32(vmaxq_f32(out0[0], vZero), vOne);
        float32x4_t g = vminq_f32(vmaxq_f32(out0[1], vZero), vOne);
        float32x4_t b = vminq_f32(vmaxq_f32(out0[2], vZero), vOne);
        float32x4_t a = vminq_f32(vmaxq_f32(out0[3], vZero), vOne);
        uint32_t *dstPtr = &((uint32_t *)(rtBase + (size_t)y * rtPitch))[x];

        if (blendEn) {
            /* Fast skip if all 4 pixels are transparent */
            if (vmaxvq_f32(a) <= 0.002f) {
                if (bs->SrcBlend == 5u ||
                    (vmaxvq_f32(r) <= 0.002f && vmaxvq_f32(g) <= 0.002f && vmaxvq_f32(b) <= 0.002f)) {
                    return;
                }
            }
            if (vminvq_f32(a) < 0.998f) {
                uint32x4_t dpx = vld1q_u32(dstPtr);
                const uint32x4_t mFF = vdupq_n_u32(0xFFu);
                const float32x4_t vInv255 = vdupq_n_f32(1.0f / 255.0f);
                float32x4_t d0 = vmulq_f32(vcvtq_f32_u32(vandq_u32(dpx, mFF)), vInv255);
                float32x4_t d1 = vmulq_f32(vcvtq_f32_u32(vandq_u32(vshrq_n_u32(dpx, 8), mFF)), vInv255);
                float32x4_t d2 = vmulq_f32(vcvtq_f32_u32(vandq_u32(vshrq_n_u32(dpx, 16), mFF)), vInv255);
                float32x4_t d3 = vmulq_f32(vcvtq_f32_u32(vshrq_n_u32(dpx, 24)), vInv255);
                float32x4_t dr = isBgra ? d2 : d0;
                float32x4_t dg = d1;
                float32x4_t db = isBgra ? d0 : d2;
                float32x4_t da = d3;
                float32x4_t invA = vsubq_f32(vOne, a);
                if (bs->SrcBlend == 5u) {
                    r = vfmaq_f32(vmulq_f32(dr, invA), r, a);
                    g = vfmaq_f32(vmulq_f32(dg, invA), g, a);
                    b = vfmaq_f32(vmulq_f32(db, invA), b, a);
                } else {
                    r = vminq_f32(vfmaq_f32(r, dr, invA), vOne);
                    g = vminq_f32(vfmaq_f32(g, dg, invA), vOne);
                    b = vminq_f32(vfmaq_f32(b, db, invA), vOne);
                }
                if (bs->SrcBlendAlpha == 5u) {
                    a = vfmaq_f32(vmulq_f32(da, invA), a, a);
                } else {
                    a = vminq_f32(vfmaq_f32(a, da, invA), vOne);
                }
            } else {
                a = vOne;
            }
        }

        uint32x4_t r8 = vcvtq_u32_f32(vfmaq_f32(vHalf, r, v255));
        uint32x4_t g8 = vcvtq_u32_f32(vfmaq_f32(vHalf, g, v255));
        uint32x4_t b8 = vcvtq_u32_f32(vfmaq_f32(vHalf, b, v255));
        uint32x4_t a8 = vcvtq_u32_f32(vfmaq_f32(vHalf, a, v255));
        uint32x4_t cLo = isBgra ? b8 : r8;
        uint32x4_t cHi = isBgra ? r8 : b8;
        uint32x4_t packed = vorrq_u32(vorrq_u32(cLo, vshlq_n_u32(g8, 8)),
                                      vorrq_u32(vshlq_n_u32(cHi, 16), vshlq_n_u32(a8, 24)));
        vst1q_u32(dstPtr, packed);
        return;
    }

    /* Fast NEON hardware FP16 store for opaque RGBA16F (DWM HDR/blur intermediate RTs) */
    if (!hasDisc && !blendEn && fmt == 10u && wMask == 0xFu) {
        uint16x4x4_t rgba16 = { {
            vreinterpret_u16_f16(vcvt_f16_f32(out0[0])),
            vreinterpret_u16_f16(vcvt_f16_f32(out0[1])),
            vreinterpret_u16_f16(vcvt_f16_f32(out0[2])),
            vreinterpret_u16_f16(vcvt_f16_f32(out0[3]))
        } };
        vst4_u16((uint16_t *)(rtBase + (size_t)y * rtPitch) + (size_t)x * 4u, rgba16);
        return;
    }

    /* Fast NEON store for opaque R8_UNORM / A8_UNORM (masks & NV12 Y-plane RTs) */
    if (!hasDisc && !blendEn && (fmt == 61u || fmt == 65u) && wMask == 0xFu) {
        float32x4_t ch = (fmt == 65u) ? out0[3] : out0[0];
        ch = vminq_f32(vmaxq_f32(ch, vdupq_n_f32(0.0f)), vdupq_n_f32(1.0f));
        uint32x4_t u32 = vcvtq_u32_f32(vfmaq_f32(vdupq_n_f32(0.5f), ch, vdupq_n_f32(255.0f)));
        uint8_t *dst8 = rtBase + (size_t)y * rtPitch + x;
        dst8[0] = (uint8_t)vgetq_lane_u32(u32, 0);
        dst8[1] = (uint8_t)vgetq_lane_u32(u32, 1);
        dst8[2] = (uint8_t)vgetq_lane_u32(u32, 2);
        dst8[3] = (uint8_t)vgetq_lane_u32(u32, 3);
        return;
    }

    /* Fallback for non-BGRA/RGBA formats, partial discards, or exotic blend states */
    float s0[16], s1[16];
    uint32_t dMask[4];
    float32x4x4_t t0 = { { out0[0], out0[1], out0[2], out0[3] } };
    float32x4x4_t t1 = { { out1[0], out1[1], out1[2], out1[3] } };
    vst4q_f32(s0, t0);
    vst4q_f32(s1, t1);
    vst1q_u32(dMask, discardMask);
    for (int i = 0; i < 4; i++) {
        if (!dMask[i]) {
            WriteRtPixelSub(rt, rtMip, rtSlice, rtBase, rtPitch, fmt, x + i, y,
                            &s0[i * 4], &s1[i * 4], bs, bf);
        }
    }
}
#endif

/* =========================================================================
 * Analytical Triangle Span Clipping, Fast-Path Scanline Rasterizer & 8-Core Pool
 * ========================================================================= */
typedef struct _TRI_JOB {
    const HTN11_DEVICE *dev;
    HTN11_RESOURCE     *rt;
    uint8_t            *rtBase;
    uint32_t            rtPitch;
    uint32_t            rtMip;
    uint32_t            rtSlice;
    uint32_t            rtFmt;
    int32_t             clipX0, clipX1, clipY0, clipY1;
    const RAST_VTX     *v0, *v1, *v2;
    float               x0, y0, x1, y1, x2, y2;
    float               minXf, minYf, maxXf, maxYf, absArea;
    float               sign, invAbsArea;
    float               dw0dx, dw1dx, dw2dx;
    int                 isFront;
    int                 isAffine2D;
    uint8_t             isRect;
    uint32_t            nAttrs;
    float               dAttrDx[HTN11_MAX_REGS][4];
    float               dAttrDy[HTN11_MAX_REGS][4];
    /* FastPath metadata (only valid when useFast == 1) */
    int                 useFast;
    uint32_t            failReason;    /* Diagnostic bitmask when useFast == 0 */
    uint8_t             fastKind;      /* 1=SOLID/Gouraud, 2=TEX_ONLY, 3=TEX_MUL, 6..8=Gamma, 14=TEX_MAD, 17=TEX2_MUL */
    uint8_t             fastFlags;     /* bit0=forceAlpha1, bit1=texScalarSwz, bit2=uvZw, bit3=colorScalarSwz, bit6=rgbOnlyMul, bit7=alphaOnlyMul */
    uint8_t             blendMode;     /* 0=opaque, 1=ONE/INV_SRC_ALPHA, 2=SRC_ALPHA/INV_SRC_ALPHA, 3=Universal */
    uint8_t             srcAlphaOne;   /* 1 if SrcBlendAlpha==ONE */
    uint8_t             rtIsRgba;
    uint8_t             texIsRgba;
    uint8_t             texNoAlpha;
    uint8_t             texLinear;
    uint8_t             texFmt8;       /* 0=32bpp, 1=A8_UNORM, 2=R8_UNORM */
    uint8_t             constColor;
    uint8_t             texSwz;        /* Scalar component index for texScalarSwz (0..3) */
    uint8_t             colSwz;        /* Scalar component index for colorScalarSwz (0..3) */
    uint8_t             alphaMode;     /* 0=normal, 1=force 255, 2=force alphaVal */
    uint8_t             alphaVal;      /* Forced alpha byte for alphaMode==2 */
    uint8_t             addrU;         /* 1=WRAP, 2=MIRROR, 3=CLAMP, 4=BORDER, 5=MIRROR_ONCE */
    uint8_t             addrV;
    uint8_t             borderC8[4];   /* Sampler BorderColor in 0..255 RGBA */
    /* Secondary texture metadata for fastKind == 17 (2-texture mask/rounded-corner composite) */
    uint8_t             tex2IsRgba;
    uint8_t             tex2NoAlpha;
    uint8_t             tex2Linear;
    uint8_t             tex2Fmt8;
    uint8_t             addrU2;
    uint8_t             addrV2;
    uint8_t             uv2Reg;
    uint8_t             border2C8[4];
    const HTN11_RESOURCE *tex2;
    const uint8_t      *tex2Base;
    uint32_t            tex2Pitch, tex2W, tex2H;
    /* Universal blend state (used when blendMode == 3) */
    uint8_t             blendEnable;
    uint8_t             writeMask;
    uint8_t             srcBlend;
    uint8_t             destBlend;
    uint8_t             blendOp;
    uint8_t             srcBlendA;
    uint8_t             destBlendA;
    uint8_t             blendOpA;
    uint8_t             bf8[4];        /* BlendFactor in 0..255 RGBA */
    uint32_t            c8[4];         /* Constant RGBA color in 0..255 */
    int32_t             madMul[4];     /* 8.8 fixed-point scale for fastKind==14 (256=1.0) */
    int32_t             madAdd[4];     /* 8.8 fixed-point byte bias for fastKind==14 (256*255=1.0) */
    uint8_t             colReg, uvReg;
    float               uvScaleU, uvScaleV, uvBiasU, uvBiasV;
    float               uv2ScaleU, uv2ScaleV;
    const HTN11_RESOURCE *tex;
    const uint8_t      *texBase;
    uint32_t            texPitch, texW, texH;
    /* Separable symmetric 1D Gaussian blur metadata for fastKind == 18 (dwmcore @0x3e867c / @0x3dd008 / @0x3e3918) */
    const HTN11_VEC4   *blurCb0;
    uint32_t            blurTapCount;
    float               blurScaleU, blurScaleV;
    float               blurMinU, blurMinV, blurMaxU, blurMaxV;
    /* Separable 6x6 16-phase Lanczos/Bicubic resampler metadata for fastKind == 19 (@0x3cdf70 / @0x3ce5e0) */
    const float        *resampW;
    float               resampDstW, resampDstH;
    float               resampSrcW, resampSrcH;
    float               resampOrigX, resampOrigY;
} TRI_JOB;

#if defined(__GNUC__) || defined(__clang__)
#define HTN11_NOINLINE __attribute__((noinline))
#else
#define HTN11_NOINLINE
#endif

#define HTN11_MAX_BATCH_JOBS 64u

/* Per-worker / per-draw heap scratch for IR VM state and Blur18 tap tables.
 * Keeping these off the call stack prevents __chkstk stack overflows (0xc00000fd)
 * when dwm.exe invokes D3D11 from deep WinUI 3 / D2D1 / DComp call stacks. */
typedef struct _HTN11_BAND_SCRATCH {
    union {
        struct {
#if defined(__aarch64__) && defined(__ARM_NEON)
            SM4_VM4     vm4;
            float32x4_t vAttr[HTN11_MAX_REGS][4];
            float32x4_t vStep4[HTN11_MAX_REGS][4];
#endif
            SM4_VM      psVm;
            float       curAttr[HTN11_MAX_REGS][4];
        } ir;
        struct {
            const uint32_t *vR0[128];
            const uint32_t *vR1[128];
            float           vW0[128];
            float           vW1[128];
            int32_t         hDx[128];
            float           hW0[128];
            float           hW1[128];
            float           offU[64];
            float           offV[64];
            float           wt[64];
            uint8_t         isCenter[64];
            float           rowR[4096];
            float           rowG[4096];
            float           rowB[4096];
            float           rowA[4096];
        } blur;
        struct {
            float           rowR[4096];
            float           rowG[4096];
            float           rowB[4096];
            float           rowA[4096];
        } resamp;
    } u;
} HTN11_BAND_SCRATCH;

/* Lazily allocated per-device heap scratch for Htn11SwRastDraw (~136 KiB off stack). */
typedef struct _HTN11_DRAW_SCRATCH {
    HTN11_BAND_SCRATCH band;
    SM4_VM             vsVm;
    RAST_VTX           vbuf[64];
    TRI_JOB            jobs[HTN11_MAX_BATCH_JOBS];
#ifdef _WIN32
    volatile LONG      inUse;
#endif
} HTN11_DRAW_SCRATCH;

void Htn11SwRastFreeDeviceScratch(HTN11_DEVICE *dev)
{
    if (dev && dev->DrawScratch) {
        free(dev->DrawScratch);
        dev->DrawScratch = NULL;
    }
}

static inline void ClipSpanEdge(float wStart, float dwdx, int32_t minX, int32_t *lx, int32_t *rx)
{
    const float eps = -1e-5f;
    if (dwdx > 1e-12f) {
        int32_t k = (int32_t)ceilf((eps - wStart) / dwdx - 1e-6f);
        if (k < 0) k = 0;
        int32_t nx = minX + k;
        if (nx > *lx) *lx = nx;
    } else if (dwdx < -1e-12f) {
        int32_t k = (int32_t)floorf((eps - wStart) / dwdx + 1e-6f) + 1;
        int32_t nx = minX + k;
        if (nx < *rx) *rx = nx;
    } else if (wStart < eps) {
        *rx = *lx;
    }
}

static inline uint32_t PackPix32(uint32_t r, uint32_t g, uint32_t b, uint32_t a, int rgba)
{
    return rgba ? ((a << 24) | (b << 16) | (g << 8) | r)
                : ((a << 24) | (r << 16) | (g << 8) | b);
}

static inline void EvalBlendFactor8(
    uint32_t factor,
    uint32_t sr, uint32_t sg, uint32_t sb, uint32_t sa,
    uint32_t dr, uint32_t dg, uint32_t db, uint32_t da,
    const uint8_t bf[4],
    uint32_t out[4])
{
    switch (factor) {
    case 1u:  out[0] = 0u; out[1] = 0u; out[2] = 0u; out[3] = 0u; break;
    case 2u:  out[0] = 255u; out[1] = 255u; out[2] = 255u; out[3] = 255u; break;
    case 3u:  out[0] = sr; out[1] = sg; out[2] = sb; out[3] = sa; break;
    case 4u:  out[0] = 255u - sr; out[1] = 255u - sg; out[2] = 255u - sb; out[3] = 255u - sa; break;
    case 5u:  out[0] = sa; out[1] = sa; out[2] = sa; out[3] = sa; break;
    case 6u:  out[0] = 255u - sa; out[1] = 255u - sa; out[2] = 255u - sa; out[3] = 255u - sa; break;
    case 7u:  out[0] = da; out[1] = da; out[2] = da; out[3] = da; break;
    case 8u:  out[0] = 255u - da; out[1] = 255u - da; out[2] = 255u - da; out[3] = 255u - da; break;
    case 9u:  out[0] = dr; out[1] = dg; out[2] = db; out[3] = da; break;
    case 10u: out[0] = 255u - dr; out[1] = 255u - dg; out[2] = 255u - db; out[3] = 255u - da; break;
    case 11u: {
        uint32_t f = (sa < (255u - da)) ? sa : (255u - da);
        out[0] = f; out[1] = f; out[2] = f; out[3] = 255u;
        break;
    }
    case 14u: out[0] = bf[0]; out[1] = bf[1]; out[2] = bf[2]; out[3] = bf[3]; break;
    case 15u: out[0] = 255u - bf[0]; out[1] = 255u - bf[1]; out[2] = 255u - bf[2]; out[3] = 255u - bf[3]; break;
    default:  out[0] = 255u; out[1] = 255u; out[2] = 255u; out[3] = 255u; break;
    }
}

static inline uint32_t ApplyBlendOp8(uint32_t op, uint32_t s, uint32_t d)
{
    int32_t r;
    switch (op) {
    case 2u: r = (int32_t)s - (int32_t)d; break;
    case 3u: r = (int32_t)d - (int32_t)s; break;
    case 4u: return (s < d) ? s : d;
    case 5u: return (s > d) ? s : d;
    default: r = (int32_t)s + (int32_t)d; break;
    }
    if (r < 0) return 0u;
    if (r > 255) return 255u;
    return (uint32_t)r;
}

static inline void StoreBlendGeneral32(
    uint32_t *dstPtr, uint32_t sr, uint32_t sg, uint32_t sb, uint32_t sa,
    const TRI_JOB *j)
{
    uint8_t wm = j->writeMask;
    uint8_t rtRgba = j->rtIsRgba;
    if (wm == 0u) return;
    if (!j->blendEnable) {
        if (wm == 0x7u) {
            uint32_t p = PackPix32(sr, sg, sb, 0u, rtRgba);
            *dstPtr = (*dstPtr & 0xFF000000u) | (p & 0x00FFFFFFu);
            return;
        }
        uint32_t d = *dstPtr;
        uint32_t dr = rtRgba ? (d & 0xFFu) : ((d >> 16) & 0xFFu);
        uint32_t dg = (d >> 8) & 0xFFu;
        uint32_t db = rtRgba ? ((d >> 16) & 0xFFu) : (d & 0xFFu);
        uint32_t da = (d >> 24) & 0xFFu;
        *dstPtr = PackPix32((wm & 1u) ? sr : dr, (wm & 2u) ? sg : dg,
                            (wm & 4u) ? sb : db, (wm & 8u) ? sa : da, rtRgba);
        return;
    }
    uint32_t d = *dstPtr;
    uint32_t dr = rtRgba ? (d & 0xFFu) : ((d >> 16) & 0xFFu);
    uint32_t dg = (d >> 8) & 0xFFu;
    uint32_t db = rtRgba ? ((d >> 16) & 0xFFu) : (d & 0xFFu);
    uint32_t da = (d >> 24) & 0xFFu;
    uint32_t sf[4], df[4], sfa[4], dfa[4];
    EvalBlendFactor8(j->srcBlend,   sr, sg, sb, sa, dr, dg, db, da, j->bf8, sf);
    EvalBlendFactor8(j->destBlend,  sr, sg, sb, sa, dr, dg, db, da, j->bf8, df);
    EvalBlendFactor8(j->srcBlendA,  sr, sg, sb, sa, dr, dg, db, da, j->bf8, sfa);
    EvalBlendFactor8(j->destBlendA, sr, sg, sb, sa, dr, dg, db, da, j->bf8, dfa);
    uint32_t or_ = (wm & 1u) ? ApplyBlendOp8(j->blendOp,  Div255Round(sr * sf[0]),  Div255Round(dr * df[0]))  : dr;
    uint32_t og_ = (wm & 2u) ? ApplyBlendOp8(j->blendOp,  Div255Round(sg * sf[1]),  Div255Round(dg * df[1]))  : dg;
    uint32_t ob_ = (wm & 4u) ? ApplyBlendOp8(j->blendOp,  Div255Round(sb * sf[2]),  Div255Round(db * df[2]))  : db;
    uint32_t oa_ = (wm & 8u) ? ApplyBlendOp8(j->blendOpA, Div255Round(sa * sfa[3]), Div255Round(da * dfa[3])) : da;
    *dstPtr = PackPix32(or_, og_, ob_, oa_, rtRgba);
}

static inline void StoreBlendPix32Job(
    uint32_t *dstPtr, uint32_t sr, uint32_t sg, uint32_t sb, uint32_t sa,
    const TRI_JOB *j)
{
    uint8_t blendMode = j->blendMode;
    uint8_t rtRgba = j->rtIsRgba;
    if (blendMode == 0u) {
        *dstPtr = PackPix32(sr, sg, sb, sa, rtRgba);
        return;
    }
    if (blendMode == 3u) {
        StoreBlendGeneral32(dstPtr, sr, sg, sb, sa, j);
        return;
    }
    if (sa == 255u) {
        *dstPtr = PackPix32(sr, sg, sb, 255u, rtRgba);
        return;
    }
    if (sa == 0u && (blendMode == 2u || (sr == 0u && sg == 0u && sb == 0u))) {
        return;
    }
    uint32_t d = *dstPtr;
    uint32_t dr = rtRgba ? (d & 0xFFu) : ((d >> 16) & 0xFFu);
    uint32_t dg = (d >> 8) & 0xFFu;
    uint32_t db = rtRgba ? ((d >> 16) & 0xFFu) : (d & 0xFFu);
    uint32_t da = (d >> 24) & 0xFFu;
    uint32_t invA = 255u - sa;
    uint32_t or_, og_, ob_, oa_;
    if (blendMode == 1u) {
        or_ = sr + Div255Round(dr * invA);
        og_ = sg + Div255Round(dg * invA);
        ob_ = sb + Div255Round(db * invA);
    } else {
        or_ = Div255Round(sr * sa + dr * invA);
        og_ = Div255Round(sg * sa + dg * invA);
        ob_ = Div255Round(sb * sa + db * invA);
    }
    oa_ = (j->srcAlphaOne ? sa : Div255Round(sa * sa)) + Div255Round(da * invA);
    if (or_ > 255u) or_ = 255u;
    if (og_ > 255u) og_ = 255u;
    if (ob_ > 255u) ob_ = 255u;
    if (oa_ > 255u) oa_ = 255u;
    *dstPtr = PackPix32(or_, og_, ob_, oa_, rtRgba);
}

static inline uint64_t UnpackSWAR64(uint32_t px)
{
    return ((uint64_t)(px & 0x00FF00FFu)) | (((uint64_t)(px & 0xFF00FF00u)) << 24);
}

static inline uint32_t PackSWAR64(uint64_t v)
{
    return (uint32_t)((v & 0x00FF00FFULL) | ((v >> 24) & 0xFF00FF00ULL));
}

static inline uint32_t BlendPremulSWAR32(uint32_t s, uint32_t d)
{
    uint32_t sa = s >> 24;
    if (sa == 255u) return s;
    if (s == 0u) return d;
    uint32_t invA = 255u - sa;
    uint64_t d64  = UnpackSWAR64(d);
    uint64_t p    = d64 * invA + 0x0080008000800080ULL;
    uint64_t dScl = ((p + ((p >> 8) & 0x00FF00FF00FF00FFULL)) >> 8) & 0x00FF00FF00FF00FFULL;
    uint64_t sum  = UnpackSWAR64(s) + dScl;
    uint64_t hi   = sum & 0x0100010001000100ULL;
    return PackSWAR64((sum | (hi - (hi >> 8))) & 0x00FF00FF00FF00FFULL);
}

static inline uint32_t MulChanByteSWAR32(uint64_t c64, uint32_t s)
{
    uint64_t p = c64 * s + 0x0080008000800080ULL;
    uint64_t r = ((p + ((p >> 8) & 0x00FF00FF00FF00FFULL)) >> 8) & 0x00FF00FF00FF00FFULL;
    return PackSWAR64(r);
}

static inline uint32_t ClampByteI32(int32_t v)
{
    if (v <= 0) return 0u;
    if (v >= 255) return 255u;
    return (uint32_t)v;
}

static inline void ShadeAndStoreRgbaJob(
    uint32_t *dstPtr, uint32_t tr, uint32_t tg, uint32_t tb, uint32_t ta,
    uint32_t c0, uint32_t c1, uint32_t c2, uint32_t c3,
    int mulOne, uint8_t isGamma, uint8_t texScalarSwz,
    const TRI_JOB *j)
{
    if (j->alphaMode == 1u) ta = 255u;
    else if (j->alphaMode == 2u) ta = j->alphaVal;

    if (isGamma) {
        if (j->fastKind == 6u) {
            tr = g_LinToSrgbLut[tr]; tg = g_LinToSrgbLut[tg]; tb = g_LinToSrgbLut[tb];
        } else if (j->fastKind == 7u) {
            tr = g_SrgbToLinLut[tr]; tg = g_SrgbToLinLut[tg]; tb = g_SrgbToLinLut[tb];
        } else {
            if (ta == 0u) { tr = tg = tb = 0u; }
            else if (ta == 255u) { tr = g_LinToSrgbLut[tr]; tg = g_LinToSrgbLut[tg]; tb = g_LinToSrgbLut[tb]; }
            else {
                uint32_t ur = (tr * 255u + (ta >> 1)) / ta; if (ur > 255u) ur = 255u;
                uint32_t ug = (tg * 255u + (ta >> 1)) / ta; if (ug > 255u) ug = 255u;
                uint32_t ub = (tb * 255u + (ta >> 1)) / ta; if (ub > 255u) ub = 255u;
                tr = Div255Round((uint32_t)g_LinToSrgbLut[ur] * ta);
                tg = Div255Round((uint32_t)g_LinToSrgbLut[ug] * ta);
                tb = Div255Round((uint32_t)g_LinToSrgbLut[ub] * ta);
            }
        }
    } else if (j->fastKind == 14u) {
        if (texScalarSwz) {
            uint32_t tv = (j->texSwz == 0u) ? tr : (j->texSwz == 1u) ? tg : (j->texSwz == 2u) ? tb : ta;
            tr = tg = tb = ta = tv;
        }
        tr = ClampByteI32(((int32_t)tr * j->madMul[0] + j->madAdd[0] + 128) >> 8);
        tg = ClampByteI32(((int32_t)tg * j->madMul[1] + j->madAdd[1] + 128) >> 8);
        tb = ClampByteI32(((int32_t)tb * j->madMul[2] + j->madAdd[2] + 128) >> 8);
        ta = ClampByteI32(((int32_t)ta * j->madMul[3] + j->madAdd[3] + 128) >> 8);
    } else if (texScalarSwz) {
        uint32_t tv = (j->texSwz == 0u) ? tr : (j->texSwz == 1u) ? tg : (j->texSwz == 2u) ? tb : ta;
        if (mulOne) {
            tr = tg = tb = ta = tv;
        } else {
            tr = Div255Round(tv * c0);
            tg = Div255Round(tv * c1);
            tb = Div255Round(tv * c2);
            ta = Div255Round(tv * c3);
        }
    } else if (!mulOne) {
        tr = Div255Round(tr * c0);
        tg = Div255Round(tg * c1);
        tb = Div255Round(tb * c2);
        ta = Div255Round(ta * c3);
    }
    StoreBlendPix32Job(dstPtr, tr, tg, tb, ta, j);
}

static inline void StoreSampled32Job(
    uint32_t *dstPtr, uint32_t tpx,
    uint32_t c0, uint32_t c1, uint32_t c2, uint32_t c3,
    int mulOne, uint8_t isGamma, uint8_t texScalarSwz,
    const TRI_JOB *j)
{
    uint32_t tr, tg, tb, ta;
    if (j->texFmt8 == 1u) {
        tr = 0u; tg = 0u; tb = 0u; ta = (tpx & 0xFFu);
    } else if (j->texFmt8 == 2u) {
        tr = tpx & 0xFFu; tg = 0u; tb = 0u; ta = 255u;
    } else {
        tr = j->texIsRgba ? (tpx & 0xFFu) : ((tpx >> 16) & 0xFFu);
        tg = (tpx >> 8) & 0xFFu;
        tb = j->texIsRgba ? ((tpx >> 16) & 0xFFu) : (tpx & 0xFFu);
        ta = j->texNoAlpha ? 255u : ((tpx >> 24) & 0xFFu);
    }
    ShadeAndStoreRgbaJob(dstPtr, tr, tg, tb, ta, c0, c1, c2, c3, mulOne, isGamma, texScalarSwz, j);
}

static inline int32_t ApplyAddressModeFast(int32_t coord, int32_t dim, uint8_t mode)
{
    if (dim <= 1) return 0;
    if (mode == 1u) {
        int32_t r = coord % dim;
        return (r < 0) ? (r + dim) : r;
    } else if (mode == 2u) {
        int32_t p = dim * 2;
        int32_t r = coord % p;
        if (r < 0) r += p;
        return (r < dim) ? r : (p - 1 - r);
    } else if (mode == 5u) {
        if (coord < 0) coord = -1 - coord;
        return (coord >= dim) ? (dim - 1) : coord;
    }
    if (coord < 0) return 0;
    if (coord >= dim) return dim - 1;
    return coord;
}

#if defined(__aarch64__) && defined(__ARM_NEON)
static inline uint32_t BilinearSampleNeon32(
    const uint32_t *tr0, const uint32_t *tr1, int32_t x0,
    uint32_t wx, uint32_t wy)
{
    uint64_t pair0, pair1;
    memcpy(&pair0, tr0 + x0, 8u);
    if (wy == 0u) {
        uint32_t p00 = (uint32_t)pair0;
        uint32_t p10 = (uint32_t)(pair0 >> 32);
        if (wx == 0u || p00 == p10) return p00;
        uint8x8_t v0 = vreinterpret_u8_u32(vdup_n_u32(p00));
        uint8x8_t v1 = vreinterpret_u8_u32(vdup_n_u32(p10));
        uint16x8_t sum = vmlal_u8(vmull_u8(v0, vdup_n_u8((uint8_t)(256u - wx))),
                                  v1, vdup_n_u8((uint8_t)wx));
        uint8x8_t r8 = vrshrn_n_u16(sum, 8);
        return vget_lane_u32(vreinterpret_u32_u8(r8), 0);
    }
    memcpy(&pair1, tr1 + x0, 8u);
    if (pair0 == pair1 && (uint32_t)pair0 == (uint32_t)(pair0 >> 32)) {
        return (uint32_t)pair0;
    }
    uint8x8_t row0 = vreinterpret_u8_u64(vdup_n_u64(pair0));
    uint8x8_t row1 = vreinterpret_u8_u64(vdup_n_u64(pair1));
    uint16x8_t vVert = vmlal_u8(vmull_u8(row0, vdup_n_u8((uint8_t)(256u - wy))),
                                row1, vdup_n_u8((uint8_t)wy));
    uint32x4_t sum = vmlal_n_u16(vmull_n_u16(vget_low_u16(vVert), (uint16_t)(256u - wx)),
                                 vget_high_u16(vVert), (uint16_t)wx);
    uint16x4_t res16 = vrshrn_n_u32(sum, 16);
    uint8x8_t  res8  = vmovn_u16(vcombine_u16(res16, res16));
    return vget_lane_u32(vreinterpret_u32_u8(res8), 0);
}

/* 4-pixel-wide ARM64 NEON bilinear sample + optional premul/opaque blend (HiDPI window scaling) */
static inline void BilinearSpan4Neon32(
    uint32_t *dst, const uint32_t *tr0, const uint32_t *tr1,
    int32_t fx0, int32_t duStep, uint32_t wy, uint8_t bm)
{
    int32_t x0 = fx0 >> 16;
    int32_t fx1 = fx0 + duStep; int32_t x1 = fx1 >> 16;
    int32_t fx2 = fx1 + duStep; int32_t x2 = fx2 >> 16;
    int32_t fx3 = fx2 + duStep; int32_t x3 = fx3 >> 16;

    uint32_t p00_0 = tr0[x0], p10_0 = tr0[x0 + 1], p01_0 = tr1[x0], p11_0 = tr1[x0 + 1];
    uint32_t p00_1 = tr0[x1], p10_1 = tr0[x1 + 1], p01_1 = tr1[x1], p11_1 = tr1[x1 + 1];
    uint32_t p00_2 = tr0[x2], p10_2 = tr0[x2 + 1], p01_2 = tr1[x2], p11_2 = tr1[x2 + 1];
    uint32_t p00_3 = tr0[x3], p10_3 = tr0[x3 + 1], p01_3 = tr1[x3], p11_3 = tr1[x3 + 1];

    uint32x4_t v00 = { p00_0, p00_1, p00_2, p00_3 };
    uint32x4_t v10 = { p10_0, p10_1, p10_2, p10_3 };
    uint32x4_t v01 = { p01_0, p01_1, p01_2, p01_3 };
    uint32x4_t v11 = { p11_0, p11_1, p11_2, p11_3 };

    uint16_t wx0 = (uint16_t)((fx0 >> 8) & 0xFFu);
    uint16_t wx1 = (uint16_t)((fx1 >> 8) & 0xFFu);
    uint16_t wx2 = (uint16_t)((fx2 >> 8) & 0xFFu);
    uint16_t wx3 = (uint16_t)((fx3 >> 8) & 0xFFu);

    uint8x16_t b00 = vreinterpretq_u8_u32(v00);
    uint8x16_t b10 = vreinterpretq_u8_u32(v10);
    uint8x16_t b01 = vreinterpretq_u8_u32(v01);
    uint8x16_t b11 = vreinterpretq_u8_u32(v11);

    uint16x8_t vlLo, vlHi, vrLo, vrHi;
    if (wy == 0u) {
        /* Avoid (uint8_t)(256u - 0u) == 0 wraparound that produced solid black horizontal stripes! */
        vlLo = vshll_n_u8(vget_low_u8(b00), 8);
        vlHi = vshll_n_u8(vget_high_u8(b00), 8);
        vrLo = vshll_n_u8(vget_low_u8(b10), 8);
        vrHi = vshll_n_u8(vget_high_u8(b10), 8);
    } else {
        uint8x8_t vWy  = vdup_n_u8((uint8_t)wy);
        uint8x8_t vIwy = vdup_n_u8((uint8_t)(256u - wy));
        /* Vertical blend for left (00/01) and right (10/11) columns across all 4 pixels (16 bytes) */
        vlLo = vmlal_u8(vmull_u8(vget_low_u8(b00),  vIwy), vget_low_u8(b01),  vWy);
        vlHi = vmlal_u8(vmull_u8(vget_high_u8(b00), vIwy), vget_high_u8(b01), vWy);
        vrLo = vmlal_u8(vmull_u8(vget_low_u8(b10),  vIwy), vget_low_u8(b11),  vWy);
        vrHi = vmlal_u8(vmull_u8(vget_high_u8(b10), vIwy), vget_high_u8(b11), vWy);
    }

    /* Horizontal blend per pixel */
    uint32x4_t s0 = vmlal_n_u16(vmull_n_u16(vget_low_u16(vlLo),  (uint16_t)(256u - wx0)), vget_low_u16(vrLo),  wx0);
    uint32x4_t s1 = vmlal_n_u16(vmull_n_u16(vget_high_u16(vlLo), (uint16_t)(256u - wx1)), vget_high_u16(vrLo), wx1);
    uint32x4_t s2 = vmlal_n_u16(vmull_n_u16(vget_low_u16(vlHi),  (uint16_t)(256u - wx2)), vget_low_u16(vrHi),  wx2);
    uint32x4_t s3 = vmlal_n_u16(vmull_n_u16(vget_high_u16(vlHi), (uint16_t)(256u - wx3)), vget_high_u16(vrHi), wx3);

    uint8x8_t r01 = vmovn_u16(vcombine_u16(vrshrn_n_u32(s0, 16), vrshrn_n_u32(s1, 16)));
    uint8x8_t r23 = vmovn_u16(vcombine_u16(vrshrn_n_u32(s2, 16), vrshrn_n_u32(s3, 16)));
    uint32x4_t res = vreinterpretq_u32_u8(vcombine_u8(r01, r23));

    if (bm == 0u) {
        vst1q_u32(dst, res);
    } else {
        if (vmaxvq_u32(res) == 0u) return;
        if (vminvq_u32(vshrq_n_u32(res, 24)) == 255u) {
            vst1q_u32(dst, res);
            return;
        }
        static const uint8_t kAlphaIdx[16] = { 3,3,3,3, 7,7,7,7, 11,11,11,11, 15,15,15,15 };
        uint8x16_t s8    = vreinterpretq_u8_u32(res);
        uint8x16_t sa8   = vqtbl1q_u8(s8, vld1q_u8(kAlphaIdx));
        uint8x16_t invA8 = vsubq_u8(vdupq_n_u8(255u), sa8);
        uint8x16_t d8    = vreinterpretq_u8_u32(vld1q_u32(dst));
        const uint16x8_t v128 = vdupq_n_u16(128u);
        uint16x8_t pLo = vaddq_u16(vmull_u8(vget_low_u8(d8),  vget_low_u8(invA8)),  v128);
        uint16x8_t pHi = vaddq_u16(vmull_u8(vget_high_u8(d8), vget_high_u8(invA8)), v128);
        uint8x8_t  oLo = vshrn_n_u16(vaddq_u16(pLo, vshrq_n_u16(pLo, 8)), 8);
        uint8x8_t  oHi = vshrn_n_u16(vaddq_u16(pHi, vshrq_n_u16(pHi, 8)), 8);
        vst1q_u32(dst, vreinterpretq_u32_u8(vqaddq_u8(s8, vcombine_u8(oLo, oHi))));
    }
}
#endif

static inline void FillSolid32Span(uint32_t *dst, int32_t n, uint32_t packed)
{
    int32_t k = 0;
#if defined(__aarch64__) && defined(__ARM_NEON)
    uint32x4_t v = vdupq_n_u32(packed);
    for (; k + 16 <= n; k += 16) {
        vst1q_u32(dst + k + 0,  v);
        vst1q_u32(dst + k + 4,  v);
        vst1q_u32(dst + k + 8,  v);
        vst1q_u32(dst + k + 12, v);
    }
    for (; k + 4 <= n; k += 4) vst1q_u32(dst + k, v);
#else
    uint64_t packed64 = ((uint64_t)packed << 32) | (uint64_t)packed;
    if (k < n && ((((uintptr_t)&dst[k]) & 7u) != 0u)) dst[k++] = packed;
    uint64_t *dst64 = (uint64_t *)&dst[k];
    int32_t nPairs = (n - k) >> 1;
    for (int32_t p = 0; p < nPairs; p++) dst64[p] = packed64;
    k += nPairs << 1;
#endif
    for (; k < n; k++) dst[k] = packed;
}

static inline void CopyAlpha1Span(uint32_t *dst, const uint32_t *src, int32_t n)
{
    int32_t k = 0;
#if defined(__aarch64__) && defined(__ARM_NEON)
    uint32x4_t vMask = vdupq_n_u32(0xFF000000u);
    for (; k + 4 <= n; k += 4) vst1q_u32(dst + k, vorrq_u32(vld1q_u32(src + k), vMask));
#endif
    for (; k < n; k++) dst[k] = src[k] | 0xFF000000u;
}

static inline void CopySwapRbSpan(uint32_t *dst, const uint32_t *src, int32_t n, int forceA1)
{
    int32_t k = 0;
#if defined(__aarch64__) && defined(__ARM_NEON)
    uint8x16_t vA = vdupq_n_u8(0xFFu);
    for (; k + 16 <= n; k += 16) {
        uint8x16x4_t v = vld4q_u8((const uint8_t *)(src + k));
        uint8x16_t t = v.val[0]; v.val[0] = v.val[2]; v.val[2] = t;
        if (forceA1) v.val[3] = vA;
        vst4q_u8((uint8_t *)(dst + k), v);
    }
#endif
    uint32_t aOr = forceA1 ? 0xFF000000u : 0u;
    for (; k < n; k++) {
        uint32_t s = src[k];
        dst[k] = ((s & 0xFF00FF00u) | ((s & 0xFFu) << 16) | ((s >> 16) & 0xFFu)) | aOr;
    }
}

static inline void BlendPremulSpan(uint32_t *dst, const uint32_t *src, int32_t n, int swapRb)
{
    int32_t k = 0;
#if defined(__aarch64__) && defined(__ARM_NEON)
    const uint8x8_t v255  = vdup_n_u8(255u);
    const uint16x8_t v128 = vdupq_n_u16(128u);
    for (; k + 8 <= n; k += 8) {
        uint8x8x4_t s = vld4_u8((const uint8_t *)(src + k));
        if (swapRb) {
            uint8x8_t t = s.val[0]; s.val[0] = s.val[2]; s.val[2] = t;
        }
        uint8x8_t anyZero = vorr_u8(vorr_u8(s.val[0], s.val[1]), vorr_u8(s.val[2], s.val[3]));
        if (vmaxv_u8(anyZero) == 0u) continue;
        if (vminv_u8(s.val[3]) == 255u) {
            vst4_u8((uint8_t *)(dst + k), s);
            continue;
        }
        uint8x8x4_t d = vld4_u8((const uint8_t *)(dst + k));
        uint8x8_t invA = vsub_u8(v255, s.val[3]);
        for (int c = 0; c < 4; c++) {
            uint16x8_t p = vaddq_u16(vmull_u8(d.val[c], invA), v128);
            p = vaddq_u16(p, vshrq_n_u16(p, 8));
            d.val[c] = vqadd_u8(s.val[c], vshrn_n_u16(p, 8));
        }
        vst4_u8((uint8_t *)(dst + k), d);
    }
#endif
    for (; k < n; k++) {
        uint32_t s = src[k];
        if (s != 0u) {
            if (swapRb) s = (s & 0xFF00FF00u) | ((s & 0xFFu) << 16) | ((s >> 16) & 0xFFu);
            dst[k] = BlendPremulSWAR32(s, dst[k]);
        }
    }
}

static inline void BlendSolidPremulSpan(uint32_t *dst, int32_t n, uint32_t sPacked)
{
    uint32_t sa = sPacked >> 24;
    uint32_t invA = 255u - sa;
    int32_t k = 0;
#if defined(__aarch64__) && defined(__ARM_NEON)
    const uint8x8_t vInvA = vdup_n_u8((uint8_t)invA);
    const uint16x8_t v128 = vdupq_n_u16(128u);
    const uint8x8_t vs0 = vdup_n_u8((uint8_t)(sPacked & 0xFFu));
    const uint8x8_t vs1 = vdup_n_u8((uint8_t)((sPacked >> 8) & 0xFFu));
    const uint8x8_t vs2 = vdup_n_u8((uint8_t)((sPacked >> 16) & 0xFFu));
    const uint8x8_t vs3 = vdup_n_u8((uint8_t)(sa & 0xFFu));
    for (; k + 8 <= n; k += 8) {
        uint8x8x4_t d = vld4_u8((const uint8_t *)(dst + k));
        uint16x8_t p0 = vaddq_u16(vmull_u8(d.val[0], vInvA), v128);
        uint16x8_t p1 = vaddq_u16(vmull_u8(d.val[1], vInvA), v128);
        uint16x8_t p2 = vaddq_u16(vmull_u8(d.val[2], vInvA), v128);
        uint16x8_t p3 = vaddq_u16(vmull_u8(d.val[3], vInvA), v128);
        d.val[0] = vqadd_u8(vs0, vshrn_n_u16(vaddq_u16(p0, vshrq_n_u16(p0, 8)), 8));
        d.val[1] = vqadd_u8(vs1, vshrn_n_u16(vaddq_u16(p1, vshrq_n_u16(p1, 8)), 8));
        d.val[2] = vqadd_u8(vs2, vshrn_n_u16(vaddq_u16(p2, vshrq_n_u16(p2, 8)), 8));
        d.val[3] = vqadd_u8(vs3, vshrn_n_u16(vaddq_u16(p3, vshrq_n_u16(p3, 8)), 8));
        vst4_u8((uint8_t *)(dst + k), d);
    }
#endif
    (void)invA;
    for (; k < n; k++) dst[k] = BlendPremulSWAR32(sPacked, dst[k]);
}

/* Bit-exact ARM64 NEON straight-alpha (SRC_ALPHA / INV_SRC_ALPHA) span blender (bm == 2u).
 * Because sa + (255 - sa) == 255, sr*sa + dr*invA <= 65025, so 16-bit Div255Round never overflows. */
static inline void BlendStraightSpan(
    uint32_t *dst, const uint32_t *src, int32_t n,
    int swapRb, int forceA1, uint8_t sa1, const TRI_JOB *j)
{
    int32_t k = 0;
#if defined(__aarch64__) && defined(__ARM_NEON)
    const uint8x8_t v255  = vdup_n_u8(255u);
    const uint16x8_t v128 = vdupq_n_u16(128u);
    for (; k + 8 <= n; k += 8) {
        uint8x8x4_t s = vld4_u8((const uint8_t *)(src + k));
        if (swapRb) {
            uint8x8_t t = s.val[0]; s.val[0] = s.val[2]; s.val[2] = t;
        }
        if (forceA1) {
            s.val[3] = v255;
            vst4_u8((uint8_t *)(dst + k), s);
            continue;
        }
        uint8x8_t sa = s.val[3];
        if (vmaxv_u8(sa) == 0u) continue;
        if (vminv_u8(sa) == 255u) {
            vst4_u8((uint8_t *)(dst + k), s);
            continue;
        }
        uint8x8x4_t d = vld4_u8((const uint8_t *)(dst + k));
        uint8x8_t invA = vsub_u8(v255, sa);
        for (int c = 0; c < 3; c++) {
            uint16x8_t sum = vmlal_u8(vmull_u8(s.val[c], sa), d.val[c], invA);
            uint16x8_t p   = vaddq_u16(sum, v128);
            d.val[c] = vshrn_n_u16(vaddq_u16(p, vshrq_n_u16(p, 8)), 8);
        }
        uint16x8_t daP = vaddq_u16(vmull_u8(d.val[3], invA), v128);
        uint8x8_t  daS = vshrn_n_u16(vaddq_u16(daP, vshrq_n_u16(daP, 8)), 8);
        uint8x8_t  saTerm = sa;
        if (!sa1) {
            uint16x8_t saP = vaddq_u16(vmull_u8(sa, sa), v128);
            saTerm = vshrn_n_u16(vaddq_u16(saP, vshrq_n_u16(saP, 8)), 8);
        }
        d.val[3] = vqadd_u8(saTerm, daS);
        vst4_u8((uint8_t *)(dst + k), d);
    }
#else
    (void)swapRb; (void)forceA1; (void)sa1;
#endif
    for (; k < n; k++) {
        StoreSampled32Job(&dst[k], src[k], 255u, 255u, 255u, 255u, 1, 0u, 0u, j);
    }
}

static inline void BlendSolidStraightSpan(
    uint32_t *dst, int32_t n,
    uint32_t sr, uint32_t sg, uint32_t sb, uint32_t sa,
    uint8_t rtRgba, uint8_t sa1, const TRI_JOB *j)
{
    if (sa == 0u) return;
    if (sa == 255u) {
        FillSolid32Span(dst, n, PackPix32(sr, sg, sb, 255u, rtRgba));
        return;
    }
    int32_t k = 0;
#if defined(__aarch64__) && defined(__ARM_NEON)
    uint32_t c0 = rtRgba ? sr : sb;
    uint32_t c1 = sg;
    uint32_t c2 = rtRgba ? sb : sr;
    uint32_t invA = 255u - sa;
    const uint8x8_t  vInvA = vdup_n_u8((uint8_t)invA);
    const uint16x8_t v128  = vdupq_n_u16(128u);
    const uint16x8_t vs0   = vdupq_n_u16((uint16_t)(c0 * sa + 128u));
    const uint16x8_t vs1   = vdupq_n_u16((uint16_t)(c1 * sa + 128u));
    const uint16x8_t vs2   = vdupq_n_u16((uint16_t)(c2 * sa + 128u));
    const uint8x8_t  vSaT  = vdup_n_u8((uint8_t)(sa1 ? sa : Div255Round(sa * sa)));
    for (; k + 8 <= n; k += 8) {
        uint8x8x4_t d = vld4_u8((const uint8_t *)(dst + k));
        uint16x8_t p0 = vmlal_u8(vs0, d.val[0], vInvA);
        uint16x8_t p1 = vmlal_u8(vs1, d.val[1], vInvA);
        uint16x8_t p2 = vmlal_u8(vs2, d.val[2], vInvA);
        uint16x8_t p3 = vaddq_u16(vmull_u8(d.val[3], vInvA), v128);
        d.val[0] = vshrn_n_u16(vaddq_u16(p0, vshrq_n_u16(p0, 8)), 8);
        d.val[1] = vshrn_n_u16(vaddq_u16(p1, vshrq_n_u16(p1, 8)), 8);
        d.val[2] = vshrn_n_u16(vaddq_u16(p2, vshrq_n_u16(p2, 8)), 8);
        d.val[3] = vqadd_u8(vSaT, vshrn_n_u16(vaddq_u16(p3, vshrq_n_u16(p3, 8)), 8));
        vst4_u8((uint8_t *)(dst + k), d);
    }
#else
    (void)rtRgba; (void)sa1;
#endif
    for (; k < n; k++) StoreBlendPix32Job(&dst[k], sr, sg, sb, sa, j);
}

static inline void BlendMaskA8PremulSpan(
    uint32_t *dst, const uint8_t *src8, int32_t n,
    uint32_t c0, uint32_t c1, uint32_t c2, uint32_t c3,
    uint32_t cPacked, uint64_t c64, uint8_t rtRgba)
{
    int32_t k = 0;
#if defined(__aarch64__) && defined(__ARM_NEON)
    const uint8x8_t v255  = vdup_n_u8(255u);
    const uint16x8_t v128 = vdupq_n_u16(128u);
    const uint8x8_t vc0 = vdup_n_u8((uint8_t)(rtRgba ? c0 : c2));
    const uint8x8_t vc1 = vdup_n_u8((uint8_t)c1);
    const uint8x8_t vc2 = vdup_n_u8((uint8_t)(rtRgba ? c2 : c0));
    const uint8x8_t vc3 = vdup_n_u8((uint8_t)c3);
    for (; k + 8 <= n; k += 8) {
        uint8x8_t ta = vld1_u8(src8 + k);
        if (vmaxv_u8(ta) == 0u) continue;
        uint16x8_t q0 = vaddq_u16(vmull_u8(vc0, ta), v128);
        uint16x8_t q1 = vaddq_u16(vmull_u8(vc1, ta), v128);
        uint16x8_t q2 = vaddq_u16(vmull_u8(vc2, ta), v128);
        uint16x8_t q3 = vaddq_u16(vmull_u8(vc3, ta), v128);
        uint8x8_t s0 = vshrn_n_u16(vaddq_u16(q0, vshrq_n_u16(q0, 8)), 8);
        uint8x8_t s1 = vshrn_n_u16(vaddq_u16(q1, vshrq_n_u16(q1, 8)), 8);
        uint8x8_t s2 = vshrn_n_u16(vaddq_u16(q2, vshrq_n_u16(q2, 8)), 8);
        uint8x8_t s3 = vshrn_n_u16(vaddq_u16(q3, vshrq_n_u16(q3, 8)), 8);
        uint8x8_t invA = vsub_u8(v255, s3);
        uint8x8x4_t d = vld4_u8((const uint8_t *)(dst + k));
        uint16x8_t p0 = vaddq_u16(vmull_u8(d.val[0], invA), v128);
        uint16x8_t p1 = vaddq_u16(vmull_u8(d.val[1], invA), v128);
        uint16x8_t p2 = vaddq_u16(vmull_u8(d.val[2], invA), v128);
        uint16x8_t p3 = vaddq_u16(vmull_u8(d.val[3], invA), v128);
        d.val[0] = vqadd_u8(s0, vshrn_n_u16(vaddq_u16(p0, vshrq_n_u16(p0, 8)), 8));
        d.val[1] = vqadd_u8(s1, vshrn_n_u16(vaddq_u16(p1, vshrq_n_u16(p1, 8)), 8));
        d.val[2] = vqadd_u8(s2, vshrn_n_u16(vaddq_u16(p2, vshrq_n_u16(p2, 8)), 8));
        d.val[3] = vqadd_u8(s3, vshrn_n_u16(vaddq_u16(p3, vshrq_n_u16(p3, 8)), 8));
        vst4_u8((uint8_t *)(dst + k), d);
    }
#else
    (void)c0; (void)c1; (void)c2; (void)c3; (void)rtRgba;
#endif
    for (; k < n; k++) {
        uint32_t ta = (uint32_t)src8[k];
        if (ta == 0u) continue;
        uint32_t s = (ta == 255u) ? cPacked : MulChanByteSWAR32(c64, ta);
        dst[k] = BlendPremulSWAR32(s, dst[k]);
    }
}

static inline void BlendTintPremulSpan(
    uint32_t *dst, const uint32_t *src, int32_t n,
    uint32_t c0, uint32_t c1, uint32_t c2, uint32_t c3,
    int swapRb, uint8_t forceA1, uint8_t texRgba, uint8_t rtRgba,
    const TRI_JOB *j)
{
    int32_t k = 0;
    (void)texRgba;
#if defined(__aarch64__) && defined(__ARM_NEON)
    const uint8x8_t v255  = vdup_n_u8(255u);
    const uint16x8_t v128 = vdupq_n_u16(128u);
    const uint8x8_t vc0 = vdup_n_u8((uint8_t)(rtRgba ? c0 : c2));
    const uint8x8_t vc1 = vdup_n_u8((uint8_t)c1);
    const uint8x8_t vc2 = vdup_n_u8((uint8_t)(rtRgba ? c2 : c0));
    const uint8x8_t vc3 = vdup_n_u8((uint8_t)c3);
    for (; k + 8 <= n; k += 8) {
        uint8x8x4_t t = vld4_u8((const uint8_t *)(src + k));
        if (swapRb) {
            uint8x8_t tmp = t.val[0]; t.val[0] = t.val[2]; t.val[2] = tmp;
        }
        if (forceA1) t.val[3] = v255;
        uint8x8_t anyZero = vorr_u8(vorr_u8(t.val[0], t.val[1]), vorr_u8(t.val[2], t.val[3]));
        if (vmaxv_u8(anyZero) == 0u) continue;
        uint16x8_t q0 = vaddq_u16(vmull_u8(t.val[0], vc0), v128);
        uint16x8_t q1 = vaddq_u16(vmull_u8(t.val[1], vc1), v128);
        uint16x8_t q2 = vaddq_u16(vmull_u8(t.val[2], vc2), v128);
        uint16x8_t q3 = vaddq_u16(vmull_u8(t.val[3], vc3), v128);
        uint8x8_t s0 = vshrn_n_u16(vaddq_u16(q0, vshrq_n_u16(q0, 8)), 8);
        uint8x8_t s1 = vshrn_n_u16(vaddq_u16(q1, vshrq_n_u16(q1, 8)), 8);
        uint8x8_t s2 = vshrn_n_u16(vaddq_u16(q2, vshrq_n_u16(q2, 8)), 8);
        uint8x8_t s3 = vshrn_n_u16(vaddq_u16(q3, vshrq_n_u16(q3, 8)), 8);
        if (vminv_u8(s3) == 255u) {
            uint8x8x4_t o = { { s0, s1, s2, s3 } };
            vst4_u8((uint8_t *)(dst + k), o);
            continue;
        }
        uint8x8_t invA = vsub_u8(v255, s3);
        uint8x8x4_t d = vld4_u8((const uint8_t *)(dst + k));
        uint16x8_t p0 = vaddq_u16(vmull_u8(d.val[0], invA), v128);
        uint16x8_t p1 = vaddq_u16(vmull_u8(d.val[1], invA), v128);
        uint16x8_t p2 = vaddq_u16(vmull_u8(d.val[2], invA), v128);
        uint16x8_t p3 = vaddq_u16(vmull_u8(d.val[3], invA), v128);
        d.val[0] = vqadd_u8(s0, vshrn_n_u16(vaddq_u16(p0, vshrq_n_u16(p0, 8)), 8));
        d.val[1] = vqadd_u8(s1, vshrn_n_u16(vaddq_u16(p1, vshrq_n_u16(p1, 8)), 8));
        d.val[2] = vqadd_u8(s2, vshrn_n_u16(vaddq_u16(p2, vshrq_n_u16(p2, 8)), 8));
        d.val[3] = vqadd_u8(s3, vshrn_n_u16(vaddq_u16(p3, vshrq_n_u16(p3, 8)), 8));
        vst4_u8((uint8_t *)(dst + k), d);
    }
#else
    (void)swapRb; (void)forceA1; (void)texRgba; (void)rtRgba;
#endif
    for (; k < n; k++) {
        StoreSampled32Job(&dst[k], src[k], c0, c1, c2, c3, 0, 0u, 0u, j);
    }
}

static inline void BlendTintOpaqueSpan(
    uint32_t *dst, const uint32_t *src, int32_t n,
    uint32_t c0, uint32_t c1, uint32_t c2, uint32_t c3,
    int swapRb, uint8_t forceA1, uint8_t rtRgba, const TRI_JOB *j)
{
    int32_t k = 0;
#if defined(__aarch64__) && defined(__ARM_NEON)
    const uint8x8_t v255  = vdup_n_u8(255u);
    const uint16x8_t v128 = vdupq_n_u16(128u);
    const uint8x8_t vc0 = vdup_n_u8((uint8_t)(rtRgba ? c0 : c2));
    const uint8x8_t vc1 = vdup_n_u8((uint8_t)c1);
    const uint8x8_t vc2 = vdup_n_u8((uint8_t)(rtRgba ? c2 : c0));
    const uint8x8_t vc3 = vdup_n_u8((uint8_t)c3);
    for (; k + 8 <= n; k += 8) {
        uint8x8x4_t t = vld4_u8((const uint8_t *)(src + k));
        if (swapRb) {
            uint8x8_t tmp = t.val[0]; t.val[0] = t.val[2]; t.val[2] = tmp;
        }
        if (forceA1) t.val[3] = v255;
        uint16x8_t q0 = vaddq_u16(vmull_u8(t.val[0], vc0), v128);
        uint16x8_t q1 = vaddq_u16(vmull_u8(t.val[1], vc1), v128);
        uint16x8_t q2 = vaddq_u16(vmull_u8(t.val[2], vc2), v128);
        uint16x8_t q3 = vaddq_u16(vmull_u8(t.val[3], vc3), v128);
        t.val[0] = vshrn_n_u16(vaddq_u16(q0, vshrq_n_u16(q0, 8)), 8);
        t.val[1] = vshrn_n_u16(vaddq_u16(q1, vshrq_n_u16(q1, 8)), 8);
        t.val[2] = vshrn_n_u16(vaddq_u16(q2, vshrq_n_u16(q2, 8)), 8);
        t.val[3] = vshrn_n_u16(vaddq_u16(q3, vshrq_n_u16(q3, 8)), 8);
        vst4_u8((uint8_t *)(dst + k), t);
    }
#else
    (void)swapRb; (void)forceA1; (void)rtRgba;
#endif
    for (; k < n; k++) {
        StoreSampled32Job(&dst[k], src[k], c0, c1, c2, c3, 0, 0u, 0u, j);
    }
}

static inline void BlendTintStraightSpan(
    uint32_t *dst, const uint32_t *src, int32_t n,
    uint32_t c0, uint32_t c1, uint32_t c2, uint32_t c3,
    int swapRb, uint8_t forceA1, uint8_t rtRgba, uint8_t sa1, const TRI_JOB *j)
{
    int32_t k = 0;
#if defined(__aarch64__) && defined(__ARM_NEON)
    const uint8x8_t v255  = vdup_n_u8(255u);
    const uint16x8_t v128 = vdupq_n_u16(128u);
    const uint8x8_t vc0 = vdup_n_u8((uint8_t)(rtRgba ? c0 : c2));
    const uint8x8_t vc1 = vdup_n_u8((uint8_t)c1);
    const uint8x8_t vc2 = vdup_n_u8((uint8_t)(rtRgba ? c2 : c0));
    const uint8x8_t vc3 = vdup_n_u8((uint8_t)c3);
    for (; k + 8 <= n; k += 8) {
        uint8x8x4_t t = vld4_u8((const uint8_t *)(src + k));
        if (swapRb) {
            uint8x8_t tmp = t.val[0]; t.val[0] = t.val[2]; t.val[2] = tmp;
        }
        if (forceA1) t.val[3] = v255;
        uint16x8_t q3 = vaddq_u16(vmull_u8(t.val[3], vc3), v128);
        uint8x8_t  sa = vshrn_n_u16(vaddq_u16(q3, vshrq_n_u16(q3, 8)), 8);
        if (vmaxv_u8(sa) == 0u) continue;
        uint16x8_t q0 = vaddq_u16(vmull_u8(t.val[0], vc0), v128);
        uint16x8_t q1 = vaddq_u16(vmull_u8(t.val[1], vc1), v128);
        uint16x8_t q2 = vaddq_u16(vmull_u8(t.val[2], vc2), v128);
        uint8x8_t  s0 = vshrn_n_u16(vaddq_u16(q0, vshrq_n_u16(q0, 8)), 8);
        uint8x8_t  s1 = vshrn_n_u16(vaddq_u16(q1, vshrq_n_u16(q1, 8)), 8);
        uint8x8_t  s2 = vshrn_n_u16(vaddq_u16(q2, vshrq_n_u16(q2, 8)), 8);
        if (vminv_u8(sa) == 255u) {
            uint8x8x4_t o = { { s0, s1, s2, sa } };
            vst4_u8((uint8_t *)(dst + k), o);
            continue;
        }
        uint8x8x4_t d = vld4_u8((const uint8_t *)(dst + k));
        uint8x8_t invA = vsub_u8(v255, sa);
        uint16x8_t p0 = vaddq_u16(vmlal_u8(vmull_u8(s0, sa), d.val[0], invA), v128);
        uint16x8_t p1 = vaddq_u16(vmlal_u8(vmull_u8(s1, sa), d.val[1], invA), v128);
        uint16x8_t p2 = vaddq_u16(vmlal_u8(vmull_u8(s2, sa), d.val[2], invA), v128);
        d.val[0] = vshrn_n_u16(vaddq_u16(p0, vshrq_n_u16(p0, 8)), 8);
        d.val[1] = vshrn_n_u16(vaddq_u16(p1, vshrq_n_u16(p1, 8)), 8);
        d.val[2] = vshrn_n_u16(vaddq_u16(p2, vshrq_n_u16(p2, 8)), 8);
        uint16x8_t daP = vaddq_u16(vmull_u8(d.val[3], invA), v128);
        uint8x8_t  daS = vshrn_n_u16(vaddq_u16(daP, vshrq_n_u16(daP, 8)), 8);
        uint8x8_t  saTerm = sa;
        if (!sa1) {
            uint16x8_t saP = vaddq_u16(vmull_u8(sa, sa), v128);
            saTerm = vshrn_n_u16(vaddq_u16(saP, vshrq_n_u16(saP, 8)), 8);
        }
        d.val[3] = vqadd_u8(saTerm, daS);
        vst4_u8((uint8_t *)(dst + k), d);
    }
#else
    (void)swapRb; (void)forceA1; (void)rtRgba; (void)sa1;
#endif
    for (; k < n; k++) {
        StoreSampled32Job(&dst[k], src[k], c0, c1, c2, c3, 0, 0u, 0u, j);
    }
}

/* NEON 8-pixel TEX_MAD (fastKind==14) span for opaque (bm==0) and premul (bm==1 && sa1==1) */
static inline void BlendMadSpan(
    uint32_t *dst, const uint32_t *src, int32_t n,
    int swapRb, uint8_t forceA1, uint8_t rtRgba, uint8_t bm, const TRI_JOB *j)
{
    int32_t k = 0;
#if defined(__aarch64__) && defined(__ARM_NEON)
    int32_t m0 = rtRgba ? j->madMul[0] : j->madMul[2];
    int32_t m1 = j->madMul[1];
    int32_t m2 = rtRgba ? j->madMul[2] : j->madMul[0];
    int32_t m3 = j->madMul[3];
    int32_t a0 = (rtRgba ? j->madAdd[0] : j->madAdd[2]) + 128;
    int32_t a1 = j->madAdd[1] + 128;
    int32_t a2 = (rtRgba ? j->madAdd[2] : j->madAdd[0]) + 128;
    int32_t a3 = j->madAdd[3] + 128;
    if (m0 >= -32768 && m0 <= 32767 && m1 >= -32768 && m1 <= 32767 &&
        m2 >= -32768 && m2 <= 32767 && m3 >= -32768 && m3 <= 32767) {
        const uint8x8_t  v255 = vdup_n_u8(255u);
        const uint16x8_t v128 = vdupq_n_u16(128u);
        const int16x4_t  vm0  = vdup_n_s16((int16_t)m0);
        const int16x4_t  vm1  = vdup_n_s16((int16_t)m1);
        const int16x4_t  vm2  = vdup_n_s16((int16_t)m2);
        const int16x4_t  vm3  = vdup_n_s16((int16_t)m3);
        const int32x4_t  va0  = vdupq_n_s32(a0);
        const int32x4_t  va1  = vdupq_n_s32(a1);
        const int32x4_t  va2  = vdupq_n_s32(a2);
        const int32x4_t  va3  = vdupq_n_s32(a3);
        for (; k + 8 <= n; k += 8) {
            uint8x8x4_t t = vld4_u8((const uint8_t *)(src + k));
            if (swapRb) {
                uint8x8_t tmp = t.val[0]; t.val[0] = t.val[2]; t.val[2] = tmp;
            }
            if (forceA1) t.val[3] = v255;
            int16x8_t t0 = vreinterpretq_s16_u16(vmovl_u8(t.val[0]));
            int16x8_t t1 = vreinterpretq_s16_u16(vmovl_u8(t.val[1]));
            int16x8_t t2 = vreinterpretq_s16_u16(vmovl_u8(t.val[2]));
            int16x8_t t3 = vreinterpretq_s16_u16(vmovl_u8(t.val[3]));
            int32x4_t r0L = vshrq_n_s32(vmlal_s16(va0, vget_low_s16(t0),  vm0), 8);
            int32x4_t r0H = vshrq_n_s32(vmlal_s16(va0, vget_high_s16(t0), vm0), 8);
            int32x4_t r1L = vshrq_n_s32(vmlal_s16(va1, vget_low_s16(t1),  vm1), 8);
            int32x4_t r1H = vshrq_n_s32(vmlal_s16(va1, vget_high_s16(t1), vm1), 8);
            int32x4_t r2L = vshrq_n_s32(vmlal_s16(va2, vget_low_s16(t2),  vm2), 8);
            int32x4_t r2H = vshrq_n_s32(vmlal_s16(va2, vget_high_s16(t2), vm2), 8);
            int32x4_t r3L = vshrq_n_s32(vmlal_s16(va3, vget_low_s16(t3),  vm3), 8);
            int32x4_t r3H = vshrq_n_s32(vmlal_s16(va3, vget_high_s16(t3), vm3), 8);
            uint8x8_t s0 = vqmovun_s16(vcombine_s16(vqmovn_s32(r0L), vqmovn_s32(r0H)));
            uint8x8_t s1 = vqmovun_s16(vcombine_s16(vqmovn_s32(r1L), vqmovn_s32(r1H)));
            uint8x8_t s2 = vqmovun_s16(vcombine_s16(vqmovn_s32(r2L), vqmovn_s32(r2H)));
            uint8x8_t s3 = vqmovun_s16(vcombine_s16(vqmovn_s32(r3L), vqmovn_s32(r3H)));
            if (bm == 0u || vminv_u8(s3) == 255u) {
                uint8x8x4_t o = { { s0, s1, s2, s3 } };
                vst4_u8((uint8_t *)(dst + k), o);
            } else {
                uint8x8_t invA = vsub_u8(v255, s3);
                uint8x8x4_t d = vld4_u8((const uint8_t *)(dst + k));
                uint16x8_t p0 = vaddq_u16(vmull_u8(d.val[0], invA), v128);
                uint16x8_t p1 = vaddq_u16(vmull_u8(d.val[1], invA), v128);
                uint16x8_t p2 = vaddq_u16(vmull_u8(d.val[2], invA), v128);
                uint16x8_t p3 = vaddq_u16(vmull_u8(d.val[3], invA), v128);
                d.val[0] = vqadd_u8(s0, vshrn_n_u16(vaddq_u16(p0, vshrq_n_u16(p0, 8)), 8));
                d.val[1] = vqadd_u8(s1, vshrn_n_u16(vaddq_u16(p1, vshrq_n_u16(p1, 8)), 8));
                d.val[2] = vqadd_u8(s2, vshrn_n_u16(vaddq_u16(p2, vshrq_n_u16(p2, 8)), 8));
                d.val[3] = vqadd_u8(s3, vshrn_n_u16(vaddq_u16(p3, vshrq_n_u16(p3, 8)), 8));
                vst4_u8((uint8_t *)(dst + k), d);
            }
        }
    }
#else
    (void)swapRb; (void)forceA1; (void)rtRgba; (void)bm;
#endif
    for (; k < n; k++) {
        StoreSampled32Job(&dst[k], src[k], 255u, 255u, 255u, 255u, 1, 0u, 0u, j);
    }
}

/* 8-pixel-wide ARM64 NEON 2-texture mask + optional tint span blender (FastKind 17:
 * DWM rounded-corner / opacity-mask + tint composite, 0x38384545!) */
static inline void BlendTex2MaskNeonSpan(
    uint32_t *dst,
    const uint32_t *src0,
    const uint8_t *src1,
    int32_t n,
    int sc1, uint8_t swz1,
    int hasTint, uint32_t c0, uint32_t c1, uint32_t c2, uint32_t c3,
    const TRI_JOB *j)
{
    int32_t k = 0;
    uint8_t rtRgba = j->rtIsRgba;
    int swap0 = (j->texIsRgba != rtRgba);
    uint8_t noA0 = j->texNoAlpha;
    uint8_t fmt1 = j->tex2Fmt8;
    int swap1 = (j->tex2IsRgba != rtRgba);
    uint8_t noA1 = j->tex2NoAlpha;
    uint8_t bm = j->blendMode;
    uint8_t sa1 = j->srcAlphaOne;
#if defined(__aarch64__) && defined(__ARM_NEON)
    const uint8x8_t  v255 = vdup_n_u8(255u);
    const uint8x8_t  v0   = vdup_n_u8(0u);
    const uint16x8_t v128 = vdupq_n_u16(128u);
    const uint8x8_t  vc0  = vdup_n_u8((uint8_t)(rtRgba ? c0 : c2));
    const uint8x8_t  vc1  = vdup_n_u8((uint8_t)c1);
    const uint8x8_t  vc2  = vdup_n_u8((uint8_t)(rtRgba ? c2 : c0));
    const uint8x8_t  vc3  = vdup_n_u8((uint8_t)c3);
    for (; k + 8 <= n; k += 8) {
        uint8x8_t s0, s1, s2, s3;
        if (sc1) {
            uint8x8_t mv;
            if (fmt1 == 1u) {
                mv = (swz1 == 3u) ? vld1_u8(src1 + k) : v0;
            } else if (fmt1 == 2u) {
                mv = (swz1 == 0u) ? vld1_u8(src1 + k) : ((swz1 == 3u) ? v255 : v0);
            } else {
                uint8x8x4_t m = vld4_u8(src1 + (size_t)k * 4u);
                if (swz1 == 0u)      mv = j->tex2IsRgba ? m.val[0] : m.val[2];
                else if (swz1 == 1u) mv = m.val[1];
                else if (swz1 == 2u) mv = j->tex2IsRgba ? m.val[2] : m.val[0];
                else                 mv = noA1 ? v255 : m.val[3];
            }
            if (vmaxv_u8(mv) == 0u) {
                if (bm == 0u) {
                    vst1q_u32(dst + k,     vdupq_n_u32(0u));
                    vst1q_u32(dst + k + 4, vdupq_n_u32(0u));
                }
                continue;
            }
            uint8x8x4_t t = vld4_u8((const uint8_t *)(src0 + k));
            if (swap0) { uint8x8_t tmp = t.val[0]; t.val[0] = t.val[2]; t.val[2] = tmp; }
            if (noA0) t.val[3] = v255;
            if (vminv_u8(mv) == 255u) {
                s0 = t.val[0]; s1 = t.val[1]; s2 = t.val[2]; s3 = t.val[3];
            } else {
                uint16x8_t q0 = vaddq_u16(vmull_u8(t.val[0], mv), v128);
                uint16x8_t q1 = vaddq_u16(vmull_u8(t.val[1], mv), v128);
                uint16x8_t q2 = vaddq_u16(vmull_u8(t.val[2], mv), v128);
                uint16x8_t q3 = vaddq_u16(vmull_u8(t.val[3], mv), v128);
                s0 = vshrn_n_u16(vaddq_u16(q0, vshrq_n_u16(q0, 8)), 8);
                s1 = vshrn_n_u16(vaddq_u16(q1, vshrq_n_u16(q1, 8)), 8);
                s2 = vshrn_n_u16(vaddq_u16(q2, vshrq_n_u16(q2, 8)), 8);
                s3 = vshrn_n_u16(vaddq_u16(q3, vshrq_n_u16(q3, 8)), 8);
            }
        } else {
            uint8x8x4_t t = vld4_u8((const uint8_t *)(src0 + k));
            if (swap0) { uint8x8_t tmp = t.val[0]; t.val[0] = t.val[2]; t.val[2] = tmp; }
            if (noA0) t.val[3] = v255;
            uint8x8x4_t m;
            if (fmt1 == 1u) {
                m.val[0] = v0; m.val[1] = v0; m.val[2] = v0; m.val[3] = vld1_u8(src1 + k);
            } else if (fmt1 == 2u) {
                uint8x8_t r8 = vld1_u8(src1 + k);
                m.val[0] = rtRgba ? r8 : v0; m.val[1] = v0; m.val[2] = rtRgba ? v0 : r8; m.val[3] = v255;
            } else {
                m = vld4_u8(src1 + (size_t)k * 4u);
                if (swap1) { uint8x8_t tmp = m.val[0]; m.val[0] = m.val[2]; m.val[2] = tmp; }
                if (noA1) m.val[3] = v255;
            }
            uint16x8_t q0 = vaddq_u16(vmull_u8(t.val[0], m.val[0]), v128);
            uint16x8_t q1 = vaddq_u16(vmull_u8(t.val[1], m.val[1]), v128);
            uint16x8_t q2 = vaddq_u16(vmull_u8(t.val[2], m.val[2]), v128);
            uint16x8_t q3 = vaddq_u16(vmull_u8(t.val[3], m.val[3]), v128);
            s0 = vshrn_n_u16(vaddq_u16(q0, vshrq_n_u16(q0, 8)), 8);
            s1 = vshrn_n_u16(vaddq_u16(q1, vshrq_n_u16(q1, 8)), 8);
            s2 = vshrn_n_u16(vaddq_u16(q2, vshrq_n_u16(q2, 8)), 8);
            s3 = vshrn_n_u16(vaddq_u16(q3, vshrq_n_u16(q3, 8)), 8);
        }
        if (hasTint) {
            uint16x8_t q0 = vaddq_u16(vmull_u8(s0, vc0), v128);
            uint16x8_t q1 = vaddq_u16(vmull_u8(s1, vc1), v128);
            uint16x8_t q2 = vaddq_u16(vmull_u8(s2, vc2), v128);
            uint16x8_t q3 = vaddq_u16(vmull_u8(s3, vc3), v128);
            s0 = vshrn_n_u16(vaddq_u16(q0, vshrq_n_u16(q0, 8)), 8);
            s1 = vshrn_n_u16(vaddq_u16(q1, vshrq_n_u16(q1, 8)), 8);
            s2 = vshrn_n_u16(vaddq_u16(q2, vshrq_n_u16(q2, 8)), 8);
            s3 = vshrn_n_u16(vaddq_u16(q3, vshrq_n_u16(q3, 8)), 8);
        }
        if (bm == 0u || (bm != 3u && vminv_u8(s3) == 255u)) {
            uint8x8x4_t o = { { s0, s1, s2, s3 } };
            vst4_u8((uint8_t *)(dst + k), o);
        } else if (bm == 1u && sa1 == 1u) {
            uint8x8_t anyNz = vorr_u8(vorr_u8(s0, s1), vorr_u8(s2, s3));
            if (vmaxv_u8(anyNz) == 0u) continue;
            uint8x8_t invA = vsub_u8(v255, s3);
            uint8x8x4_t d = vld4_u8((const uint8_t *)(dst + k));
            uint16x8_t p0 = vaddq_u16(vmull_u8(d.val[0], invA), v128);
            uint16x8_t p1 = vaddq_u16(vmull_u8(d.val[1], invA), v128);
            uint16x8_t p2 = vaddq_u16(vmull_u8(d.val[2], invA), v128);
            uint16x8_t p3 = vaddq_u16(vmull_u8(d.val[3], invA), v128);
            d.val[0] = vqadd_u8(s0, vshrn_n_u16(vaddq_u16(p0, vshrq_n_u16(p0, 8)), 8));
            d.val[1] = vqadd_u8(s1, vshrn_n_u16(vaddq_u16(p1, vshrq_n_u16(p1, 8)), 8));
            d.val[2] = vqadd_u8(s2, vshrn_n_u16(vaddq_u16(p2, vshrq_n_u16(p2, 8)), 8));
            d.val[3] = vqadd_u8(s3, vshrn_n_u16(vaddq_u16(p3, vshrq_n_u16(p3, 8)), 8));
            vst4_u8((uint8_t *)(dst + k), d);
        } else {
            if (vmaxv_u8(s3) == 0u) continue;
            uint8x8_t invA = vsub_u8(v255, s3);
            uint8x8x4_t d = vld4_u8((const uint8_t *)(dst + k));
            uint16x8_t p0 = vaddq_u16(vmlal_u8(vmull_u8(s0, s3), d.val[0], invA), v128);
            uint16x8_t p1 = vaddq_u16(vmlal_u8(vmull_u8(s1, s3), d.val[1], invA), v128);
            uint16x8_t p2 = vaddq_u16(vmlal_u8(vmull_u8(s2, s3), d.val[2], invA), v128);
            uint16x8_t daP = vaddq_u16(vmull_u8(d.val[3], invA), v128);
            uint8x8_t  daS = vshrn_n_u16(vaddq_u16(daP, vshrq_n_u16(daP, 8)), 8);
            uint8x8_t  saT = s3;
            if (!sa1) {
                uint16x8_t saP = vaddq_u16(vmull_u8(s3, s3), v128);
                saT = vshrn_n_u16(vaddq_u16(saP, vshrq_n_u16(saP, 8)), 8);
            }
            d.val[0] = vshrn_n_u16(vaddq_u16(p0, vshrq_n_u16(p0, 8)), 8);
            d.val[1] = vshrn_n_u16(vaddq_u16(p1, vshrq_n_u16(p1, 8)), 8);
            d.val[2] = vshrn_n_u16(vaddq_u16(p2, vshrq_n_u16(p2, 8)), 8);
            d.val[3] = vqadd_u8(saT, daS);
            vst4_u8((uint8_t *)(dst + k), d);
        }
    }
#else
    (void)swap0; (void)swap1; (void)bm; (void)sa1;
#endif
    for (; k < n; k++) {
        uint32_t px0 = src0[k];
        uint32_t r0  = j->texIsRgba ? (px0 & 0xFFu) : ((px0 >> 16) & 0xFFu);
        uint32_t g0  = (px0 >> 8) & 0xFFu;
        uint32_t bl0 = j->texIsRgba ? ((px0 >> 16) & 0xFFu) : (px0 & 0xFFu);
        uint32_t a0  = noA0 ? 255u : ((px0 >> 24) & 0xFFu);
        uint32_t r1, g1, bl1, a1;
        if (fmt1 == 1u) { r1 = 0u; g1 = 0u; bl1 = 0u; a1 = src1[k]; }
        else if (fmt1 == 2u) { r1 = src1[k]; g1 = 0u; bl1 = 0u; a1 = 255u; }
        else {
            uint32_t px1 = ((const uint32_t *)src1)[k];
            r1  = j->tex2IsRgba ? (px1 & 0xFFu) : ((px1 >> 16) & 0xFFu);
            g1  = (px1 >> 8) & 0xFFu;
            bl1 = j->tex2IsRgba ? ((px1 >> 16) & 0xFFu) : (px1 & 0xFFu);
            a1  = noA1 ? 255u : ((px1 >> 24) & 0xFFu);
        }
        if (sc1) {
            uint32_t mv = (swz1 == 0u) ? r1 : (swz1 == 1u) ? g1 : (swz1 == 2u) ? bl1 : a1;
            if (mv == 0u) { r0 = g0 = bl0 = a0 = 0u; }
            else if (mv != 255u) {
                r0 = Div255Round(r0 * mv); g0 = Div255Round(g0 * mv);
                bl0 = Div255Round(bl0 * mv); a0 = Div255Round(a0 * mv);
            }
        } else {
            r0 = Div255Round(r0 * r1); g0 = Div255Round(g0 * g1);
            bl0 = Div255Round(bl0 * bl1); a0 = Div255Round(a0 * a1);
        }
        if (hasTint) {
            r0 = Div255Round(r0 * c0); g0 = Div255Round(g0 * c1);
            bl0 = Div255Round(bl0 * c2); a0 = Div255Round(a0 * c3);
        }
        StoreBlendPix32Job(&dst[k], r0, g0, bl0, a0, j);
    }
}

static inline void SampleFastTex17Pix(
    const uint8_t *base, uint32_t pitch, int32_t tw, int32_t th,
    int32_t fx, int32_t fy, int useLinear,
    uint8_t fmt8, uint8_t isRgba, uint8_t noAlpha,
    uint8_t addrU, uint8_t addrV, const uint8_t borderC8[4],
    uint32_t *oR, uint32_t *oG, uint32_t *oB, uint32_t *oA)
{
    if (!useLinear) {
        if ((addrU == 4u && (fx < 0 || fx > (tw << 16))) ||
            (addrV == 4u && (fy < 0 || fy > (th << 16)))) {
            *oR = borderC8[0]; *oG = borderC8[1]; *oB = borderC8[2]; *oA = borderC8[3];
            return;
        }
        int32_t ix = ApplyAddressModeFast(fx >> 16, tw, addrU);
        int32_t iy = ApplyAddressModeFast(fy >> 16, th, addrV);
        const uint8_t *tr = base + (size_t)iy * pitch;
        if (fmt8 == 1u) { *oR = 0u; *oG = 0u; *oB = 0u; *oA = tr[ix]; }
        else if (fmt8 == 2u) { *oR = tr[ix]; *oG = 0u; *oB = 0u; *oA = 255u; }
        else {
            uint32_t px = ((const uint32_t *)tr)[ix];
            *oR = isRgba ? (px & 0xFFu) : ((px >> 16) & 0xFFu);
            *oG = (px >> 8) & 0xFFu;
            *oB = isRgba ? ((px >> 16) & 0xFFu) : (px & 0xFFu);
            *oA = noAlpha ? 255u : ((px >> 24) & 0xFFu);
        }
        return;
    }
    int32_t fxTex = fx + 32768;
    int32_t fyTex = fy + 32768;
    if ((addrU == 4u && (fxTex < 0 || fxTex > (tw << 16))) ||
        (addrV == 4u && (fyTex < 0 || fyTex > (th << 16)))) {
        *oR = borderC8[0]; *oG = borderC8[1]; *oB = borderC8[2]; *oA = borderC8[3];
        return;
    }
    int32_t x0 = fx >> 16, y0 = fy >> 16;
    uint32_t wx = (uint32_t)((fx >> 8) & 0xFFu);
    uint32_t wy = (uint32_t)((fy >> 8) & 0xFFu);
    int32_t ix0 = ApplyAddressModeFast(x0, tw, addrU), ix1 = ApplyAddressModeFast(x0 + 1, tw, addrU);
    int32_t iy0 = ApplyAddressModeFast(y0, th, addrV), iy1 = ApplyAddressModeFast(y0 + 1, th, addrV);
    uint32_t iwx = 256u - wx, iwy = 256u - wy;
    uint32_t w00 = iwx * iwy, w10 = wx * iwy, w01 = iwx * wy, w11 = wx * wy;
    if (fmt8) {
        const uint8_t *r0 = base + (size_t)iy0 * pitch;
        const uint8_t *r1 = base + (size_t)iy1 * pitch;
        uint32_t v8 = (r0[ix0] * w00 + r0[ix1] * w10 + r1[ix0] * w01 + r1[ix1] * w11 + 32768u) >> 16;
        if (fmt8 == 1u) { *oR = 0u; *oG = 0u; *oB = 0u; *oA = v8; }
        else            { *oR = v8; *oG = 0u; *oB = 0u; *oA = 255u; }
        return;
    }
    const uint32_t *tr0 = (const uint32_t *)(base + (size_t)iy0 * pitch);
    const uint32_t *tr1 = (const uint32_t *)(base + (size_t)iy1 * pitch);
    uint32_t p00 = tr0[ix0], p10 = tr0[ix1], p01 = tr1[ix0], p11 = tr1[ix1];
    if (p00 == p10 && p00 == p01 && p00 == p11) {
        *oR = isRgba ? (p00 & 0xFFu) : ((p00 >> 16) & 0xFFu);
        *oG = (p00 >> 8) & 0xFFu;
        *oB = isRgba ? ((p00 >> 16) & 0xFFu) : (p00 & 0xFFu);
        *oA = noAlpha ? 255u : ((p00 >> 24) & 0xFFu);
        return;
    }
    if (isRgba) {
        *oR = (( p00        & 0xFFu) * w00 + ( p10        & 0xFFu) * w10 + ( p01        & 0xFFu) * w01 + ( p11        & 0xFFu) * w11 + 32768u) >> 16;
        *oB = (((p00 >> 16) & 0xFFu) * w00 + ((p10 >> 16) & 0xFFu) * w10 + ((p01 >> 16) & 0xFFu) * w01 + ((p11 >> 16) & 0xFFu) * w11 + 32768u) >> 16;
    } else {
        *oR = (((p00 >> 16) & 0xFFu) * w00 + ((p10 >> 16) & 0xFFu) * w10 + ((p01 >> 16) & 0xFFu) * w01 + ((p11 >> 16) & 0xFFu) * w11 + 32768u) >> 16;
        *oB = (( p00        & 0xFFu) * w00 + ( p10        & 0xFFu) * w10 + ( p01        & 0xFFu) * w01 + ( p11        & 0xFFu) * w11 + 32768u) >> 16;
    }
    *oG = (((p00 >> 8)  & 0xFFu) * w00 + ((p10 >> 8)  & 0xFFu) * w10 + ((p01 >> 8)  & 0xFFu) * w01 + ((p11 >> 8)  & 0xFFu) * w11 + 32768u) >> 16;
    *oA = noAlpha ? 255u :
          ((((p00 >> 24) & 0xFFu) * w00 + ((p10 >> 24) & 0xFFu) * w10 + ((p01 >> 24) & 0xFFu) * w01 + ((p11 >> 24) & 0xFFu) * w11 + 32768u) >> 16);
}

static inline uint32_t ApplyGammaFastPix(uint32_t tpx, uint8_t fastKind, uint8_t texRgba, uint8_t noAlpha, uint8_t rtRgba)
{
    uint32_t tr = texRgba ? (tpx & 0xFFu) : ((tpx >> 16) & 0xFFu);
    uint32_t tg = (tpx >> 8) & 0xFFu;
    uint32_t tb = texRgba ? ((tpx >> 16) & 0xFFu) : (tpx & 0xFFu);
    uint32_t ta = noAlpha ? 255u : ((tpx >> 24) & 0xFFu);
    if (fastKind == 6u) {
        tr = g_LinToSrgbLut[tr];
        tg = g_LinToSrgbLut[tg];
        tb = g_LinToSrgbLut[tb];
    } else if (fastKind == 7u) {
        tr = g_SrgbToLinLut[tr];
        tg = g_SrgbToLinLut[tg];
        tb = g_SrgbToLinLut[tb];
    } else {
        if (ta == 0u) return 0u;
        if (ta == 255u) {
            tr = g_LinToSrgbLut[tr];
            tg = g_LinToSrgbLut[tg];
            tb = g_LinToSrgbLut[tb];
        } else {
            uint32_t ur = (tr * 255u + (ta >> 1)) / ta; if (ur > 255u) ur = 255u;
            uint32_t ug = (tg * 255u + (ta >> 1)) / ta; if (ug > 255u) ug = 255u;
            uint32_t ub = (tb * 255u + (ta >> 1)) / ta; if (ub > 255u) ub = 255u;
            tr = Div255Round((uint32_t)g_LinToSrgbLut[ur] * ta);
            tg = Div255Round((uint32_t)g_LinToSrgbLut[ug] * ta);
            tb = Div255Round((uint32_t)g_LinToSrgbLut[ub] * ta);
        }
    }
    return PackPix32(tr, tg, tb, ta, rtRgba);
}

static inline void StoreBlur4Pix32(
    uint32_t *dst,
    float32x4_t r, float32x4_t g, float32x4_t b, float32x4_t a,
    const TRI_JOB *j)
{
    const float32x4_t vZero = vdupq_n_f32(0.0f);
    const float32x4_t v255  = vdupq_n_f32(255.0f);
    const float32x4_t vHalf = vdupq_n_f32(0.5f);
    r = vminq_f32(vmaxq_f32(r, vZero), v255);
    g = vminq_f32(vmaxq_f32(g, vZero), v255);
    b = vminq_f32(vmaxq_f32(b, vZero), v255);
    a = vminq_f32(vmaxq_f32(a, vZero), v255);
    if (j->blendMode == 0u) {
        uint32x4_t ur = vcvtq_u32_f32(vaddq_f32(r, vHalf));
        uint32x4_t ug = vcvtq_u32_f32(vaddq_f32(g, vHalf));
        uint32x4_t ub = vcvtq_u32_f32(vaddq_f32(b, vHalf));
        uint32x4_t ua = vcvtq_u32_f32(vaddq_f32(a, vHalf));
        uint32x4_t p = j->rtIsRgba
            ? vorrq_u32(vorrq_u32(ur, vshlq_n_u32(ug, 8)), vorrq_u32(vshlq_n_u32(ub, 16), vshlq_n_u32(ua, 24)))
            : vorrq_u32(vorrq_u32(ub, vshlq_n_u32(ug, 8)), vorrq_u32(vshlq_n_u32(ur, 16), vshlq_n_u32(ua, 24)));
        vst1q_u32(dst, p);
        return;
    }
    if (j->blendMode == 1u || j->blendMode == 2u) {
        const float32x4_t vInv255 = vdupq_n_f32(1.0f / 255.0f);
        if (vmaxvq_f32(a) <= 0.5f) {
            if (j->blendMode == 2u ||
                (vmaxvq_f32(r) <= 0.5f && vmaxvq_f32(g) <= 0.5f && vmaxvq_f32(b) <= 0.5f)) {
                return;
            }
        }
        if (vminvq_f32(a) < 254.5f) {
            uint32x4_t dpx = vld1q_u32(dst);
            float32x4_t dr, dg, db, da;
            Unpack4Pix32SoA(dpx, (int)j->rtIsRgba, 0, &dr, &dg, &db, &da);
            float32x4_t af   = vmulq_f32(a, vInv255);
            float32x4_t invA = vsubq_f32(vdupq_n_f32(1.0f), af);
            if (j->blendMode == 2u) {
                r = vfmaq_f32(vmulq_f32(dr, invA), r, af);
                g = vfmaq_f32(vmulq_f32(dg, invA), g, af);
                b = vfmaq_f32(vmulq_f32(db, invA), b, af);
            } else {
                r = vminq_f32(vfmaq_f32(r, dr, invA), v255);
                g = vminq_f32(vfmaq_f32(g, dg, invA), v255);
                b = vminq_f32(vfmaq_f32(b, db, invA), v255);
            }
            if (j->srcAlphaOne) {
                a = vminq_f32(vfmaq_f32(a, da, invA), v255);
            } else {
                a = vminq_f32(vfmaq_f32(vmulq_f32(da, invA), a, af), v255);
            }
        } else {
            a = v255;
        }
        uint32x4_t ur = vcvtq_u32_f32(vaddq_f32(r, vHalf));
        uint32x4_t ug = vcvtq_u32_f32(vaddq_f32(g, vHalf));
        uint32x4_t ub = vcvtq_u32_f32(vaddq_f32(b, vHalf));
        uint32x4_t ua = vcvtq_u32_f32(vaddq_f32(a, vHalf));
        uint32x4_t p = j->rtIsRgba
            ? vorrq_u32(vorrq_u32(ur, vshlq_n_u32(ug, 8)), vorrq_u32(vshlq_n_u32(ub, 16), vshlq_n_u32(ua, 24)))
            : vorrq_u32(vorrq_u32(ub, vshlq_n_u32(ug, 8)), vorrq_u32(vshlq_n_u32(ur, 16), vshlq_n_u32(ua, 24)));
        vst1q_u32(dst, p);
        return;
    }
    uint32x4_t ur = vcvtq_u32_f32(vaddq_f32(r, vHalf));
    uint32x4_t ug = vcvtq_u32_f32(vaddq_f32(g, vHalf));
    uint32x4_t ub = vcvtq_u32_f32(vaddq_f32(b, vHalf));
    uint32x4_t ua = vcvtq_u32_f32(vaddq_f32(a, vHalf));
    uint32_t rr[4], gg[4], bb[4], aa[4];
    vst1q_u32(rr, ur); vst1q_u32(gg, ug); vst1q_u32(bb, ub); vst1q_u32(aa, ua);
    for (int k = 0; k < 4; k++) {
        StoreBlendPix32Job(&dst[k], rr[k], gg[k], bb[k], aa[k], j);
    }
}

static inline void UnpackPix32F(uint32_t p, int isRgba, int noAlpha, float out[4])
{
    float c0 = (float)(p & 0xFFu);
    float c1 = (float)((p >> 8) & 0xFFu);
    float c2 = (float)((p >> 16) & 0xFFu);
    out[0] = isRgba ? c0 : c2;
    out[1] = c1;
    out[2] = isRgba ? c2 : c0;
    out[3] = noAlpha ? 255.0f : (float)((p >> 24) & 0xFFu);
}

static inline int32_t ClampOrAddr(int32_t idx, int32_t dim, uint8_t addr)
{
    if (addr >= 3u) return (idx < 0) ? 0 : ((idx >= dim) ? (dim - 1) : idx);
    return ApplyAddressMode(idx, dim, addr);
}

static inline void SampleBlur32Scalar(
    const uint8_t *base, uint32_t pitch, int32_t tw, int32_t th,
    float u, float v, int linear, int isRgba, int noAlpha,
    uint8_t addrU, uint8_t addrV, float out[4])
{
    if (!linear) {
        int32_t ix = ClampOrAddr((int32_t)floorf(u * (float)tw), tw, addrU);
        int32_t iy = ClampOrAddr((int32_t)floorf(v * (float)th), th, addrV);
        uint32_t p = ((const uint32_t *)(base + (size_t)iy * pitch))[ix];
        UnpackPix32F(p, isRgba, noAlpha, out);
        return;
    }
    float fx = u * (float)tw - 0.5f;
    float fy = v * (float)th - 0.5f;
    float flx = floorf(fx), fly = floorf(fy);
    float wx = fx - flx, wy = fy - fly;
    int32_t x0 = ClampOrAddr((int32_t)flx, tw, addrU);
    int32_t x1 = ClampOrAddr((int32_t)flx + 1, tw, addrU);
    int32_t y0 = ClampOrAddr((int32_t)fly, th, addrV);
    int32_t y1 = ClampOrAddr((int32_t)fly + 1, th, addrV);
    const uint32_t *r0 = (const uint32_t *)(base + (size_t)y0 * pitch);
    const uint32_t *r1 = (const uint32_t *)(base + (size_t)y1 * pitch);
    float p00[4], p10[4], p01[4], p11[4];
    UnpackPix32F(r0[x0], isRgba, noAlpha, p00);
    UnpackPix32F(r0[x1], isRgba, noAlpha, p10);
    UnpackPix32F(r1[x0], isRgba, noAlpha, p01);
    UnpackPix32F(r1[x1], isRgba, noAlpha, p11);
    for (int c = 0; c < 4; c++) {
        float top = p00[c] + (p10[c] - p00[c]) * wx;
        float bot = p01[c] + (p11[c] - p01[c]) * wx;
        out[c] = top + (bot - top) * wy;
    }
}

/* Exact triangle-wave mirror fold matching dwmcore mirror-wrap blur (@0x3d534c..@0x3e3918). */
static inline float MirrorUvCoord(float uv, float lo, float hi)
{
    if (uv >= lo && uv <= hi) return uv;
    float sz = hi - lo;
    if (sz <= 1e-7f) return lo;
    float per = sz + sz;
    float t = (uv - lo) / per;
    float ft = fabsf(t);
    ft = ft - floorf(ft);
    if (t < 0.0f) ft = -ft;
    float m = fabsf(per * ft);
    return hi - fabsf(m - sz);
}

static inline float BoundBlurUv(float uv, float lo, float hi, int boundMode)
{
    if (boundMode == 1) {
        if (uv < lo) return lo;
        if (uv > hi) return hi;
        return uv;
    }
    if (boundMode == 2) return MirrorUvCoord(uv, lo, hi);
    return uv;
}

/* Shared scalar pixel evaluator for FastKind 18 (margins, tails, and non-1:1 / 2D fallback).
 * boundMode: 0=unclamped, 1=clamped, 2=mirror-wrap. */
static inline void StoreBlur18ScalarPix(
    uint32_t *dstPtr, const uint8_t *b0, uint32_t p0, int32_t tw, int32_t th,
    float cu, float cv, const float *offU, const float *offV, const float *wt,
    const uint8_t *isCenter, uint32_t nTaps, int boundMode,
    float minU, float maxU, float minV, float maxV,
    int linear, int isRgba, int noAlpha, uint8_t addrU, uint8_t addrV,
    const TRI_JOB *j)
{
    float acc[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
    for (uint32_t t = 0u; t < nTaps; t++) {
        float up = BoundBlurUv(cu + offU[t], minU, maxU, boundMode);
        float vp = BoundBlurUv(cv + offV[t], minV, maxV, boundMode);
        float sp[4];
        SampleBlur32Scalar(b0, p0, tw, th, up, vp, linear, isRgba, noAlpha, addrU, addrV, sp);
        if (isCenter[t]) {
            float w2 = wt[t] * 2.0f;
            for (int c = 0; c < 4; c++) acc[c] += sp[c] * w2;
        } else {
            float um = BoundBlurUv(cu - offU[t], minU, maxU, boundMode);
            float vm = BoundBlurUv(cv - offV[t], minV, maxV, boundMode);
            float sm[4];
            SampleBlur32Scalar(b0, p0, tw, th, um, vm, linear, isRgba, noAlpha, addrU, addrV, sm);
            float wv = wt[t];
            for (int c = 0; c < 4; c++) acc[c] += (sp[c] + sm[c]) * wv;
        }
    }
    uint32_t cr = (uint32_t)(Clamp01(acc[0] * (1.0f / 255.0f)) * 255.0f + 0.5f);
    uint32_t cg = (uint32_t)(Clamp01(acc[1] * (1.0f / 255.0f)) * 255.0f + 0.5f);
    uint32_t cb = (uint32_t)(Clamp01(acc[2] * (1.0f / 255.0f)) * 255.0f + 0.5f);
    uint32_t ca = (uint32_t)(Clamp01(acc[3] * (1.0f / 255.0f)) * 255.0f + 0.5f);
    StoreBlendPix32Job(dstPtr, cr, cg, cb, ca, j);
}

/* NEON 4-pixel-wide rasterizer for DWM symmetric separable 1D Gaussian blur (FastKind 18). */
static HTN11_NOINLINE void RasterizeBlur18Band(
    const TRI_JOB *j, uint8_t *rtBase, uint32_t rtPitch,
    int32_t bandY0, int32_t bandY1, HTN11_BAND_SCRATCH *scratch)
{
    const HTN11_RESOURCE *t0 = j->tex;
    const uint8_t *b0 = j->texBase ? j->texBase : (const uint8_t *)t0->CpuPtr;
    uint32_t p0  = j->texPitch ? j->texPitch : t0->RowPitch;
    int32_t  tw  = (int32_t)(j->texW ? j->texW : t0->Width);
    int32_t  th  = (int32_t)(j->texH ? j->texH : t0->Height);
    int isRgba   = (int)j->texIsRgba;
    int noAlpha  = (int)j->texNoAlpha;
    int linear   = (int)j->texLinear;
    int boundMode = (j->fastFlags & 8u) ? 2 : ((j->fastFlags & 1u) ? 1 : 0);
    uint8_t addrU = j->addrU, addrV = j->addrV;
    int32_t minX = j->clipX0, maxX = j->clipX1;

    uint32_t nTaps = j->blurTapCount;
    const HTN11_VEC4 *cb0 = j->blurCb0;
    float   *offU     = scratch->u.blur.offU;
    float   *offV     = scratch->u.blur.offV;
    float   *wt       = scratch->u.blur.wt;
    uint8_t *isCenter = scratch->u.blur.isCenter;
    int allHoriz = 1, allVert = 1;
    float maxAbsOffU = 0.0f;
    float sumWt = 0.0f;
    for (uint32_t t = 0u; t < nTaps; t++) {
        float ou = cb0[t].f[0] * j->blurScaleU;
        float ov = cb0[t].f[1] * j->blurScaleV;
        offU[t] = ou;
        offV[t] = ov;
        wt[t]   = cb0[t].f[2];
        sumWt  += cb0[t].f[2] * 2.0f;
        float au = fabsf(ou), av = fabsf(ov);
        if (au > maxAbsOffU) maxAbsOffU = au;
        if (av > 1e-7f) allHoriz = 0;
        if (au > 1e-7f) allVert  = 0;
        isCenter[t] = (au < 1e-7f && av < 1e-7f) ? 1u : 0u;
    }

    float dudx = j->dAttrDx[0][0], dvdx = j->dAttrDx[0][1];
    float dudy = j->dAttrDy[0][0], dvdy = j->dAttrDy[0][1];
    float u0   = j->v0->attr[0].f[0], v0 = j->v0->attr[0].f[1];
    float dudxPix = dudx * (float)tw, dvdxPix = dvdx * (float)th;
    int isRowAligned = (linear && addrU >= 3u && addrV >= 3u && fabsf(dvdxPix) < 1e-6f);
    int is1to1X = (isRowAligned && fabsf(dudxPix - 1.0f) < 1e-6f);
    const float32x4_t vNoAlpha = vdupq_n_f32(sumWt * 255.0f);
    const float32x4_t vLane03  = { 0.0f, 1.0f, 2.0f, 3.0f };

    float minU = j->blurMinU, maxU = j->blurMaxU;
    float minV = j->blurMinV, maxV = j->blurMaxV;

    for (int32_t py = bandY0; py < bandY1; py++) {
        float fy = (float)py + 0.5f;
        int32_t lx = minX, rx = maxX;
        if (!j->isRect) {
            float fx0 = (float)minX + 0.5f;
            float w0 = ((fx0 - j->x1) * (j->y2 - j->y1) - (fy - j->y1) * (j->x2 - j->x1)) * j->sign;
            float w1 = ((fx0 - j->x2) * (j->y0 - j->y2) - (fy - j->y2) * (j->x0 - j->x2)) * j->sign;
            float w2 = ((fx0 - j->x0) * (j->y1 - j->y0) - (fy - j->y0) * (j->x1 - j->x0)) * j->sign;
            ClipSpanEdge(w0, j->dw0dx, minX, &lx, &rx);
            ClipSpanEdge(w1, j->dw1dx, minX, &lx, &rx);
            ClipSpanEdge(w2, j->dw2dx, minX, &lx, &rx);
            if (lx >= rx) continue;
        }
        float dx0 = ((float)lx + 0.5f) - j->x0, dy0 = fy - j->y0;
        float uStart = u0 + dx0 * dudx + dy0 * dudy;
        float vStart = v0 + dx0 * dvdx + dy0 * dvdy;
        uint32_t *dstRow = (uint32_t *)(rtBase + (size_t)py * rtPitch);

        /* Fast NEON Path 1: Vertical 1D Gaussian Blur (1:1, subpixel-shifted, AND scaled!) */
        if (isRowAligned && allVert) {
            const uint32_t **vR0 = scratch->u.blur.vR0;
            const uint32_t **vR1 = scratch->u.blur.vR1;
            float *vW0 = scratch->u.blur.vW0;
            float *vW1 = scratch->u.blur.vW1;
            uint32_t nEnt = 0u;
            for (uint32_t t = 0u; t < nTaps; t++) {
                int nSides = isCenter[t] ? 1 : 2;
                float wVal = isCenter[t] ? (wt[t] * 2.0f) : wt[t];
                for (int s = 0; s < nSides; s++) {
                    float sv = BoundBlurUv(vStart + (s == 0 ? offV[t] : -offV[t]), minV, maxV, boundMode);
                    float sy = sv * (float)th - 0.5f;
                    float fly = floorf(sy);
                    int32_t iy0 = (int32_t)fly;
                    int32_t iy1 = iy0 + 1;
                    if (iy0 < 0) iy0 = 0; else if (iy0 >= th) iy0 = th - 1;
                    if (iy1 < 0) iy1 = 0; else if (iy1 >= th) iy1 = th - 1;
                    float wy = sy - fly;
                    vR0[nEnt] = (const uint32_t *)(b0 + (size_t)iy0 * p0);
                    vR1[nEnt] = (const uint32_t *)(b0 + (size_t)iy1 * p0);
                    if (wy < 1e-4f || iy0 == iy1) {
                        vW0[nEnt] = wVal;
                        vW1[nEnt] = 0.0f;
                    } else {
                        vW0[nEnt] = wVal * (1.0f - wy);
                        vW1[nEnt] = wVal * wy;
                    }
                    nEnt++;
                }
            }
            if (is1to1X) {
                float fxStart  = uStart * (float)tw - 0.5f;
                float flxStart = floorf(fxStart);
                float wxSpan   = fxStart - flxStart;
                int32_t ixStart = (int32_t)flxStart;
                int hasWx = (wxSpan >= 1e-4f);
                int32_t px = lx;
                while (px < rx) {
                    int32_t ix = ixStart + (px - lx);
                    int canNeon4 = (px + 4 <= rx && ix >= 0 && ix + (hasWx ? 5 : 4) <= tw);
                    if (canNeon4 && boundMode != 0) {
                        float uL = uStart + (float)(px - lx) * dudx;
                        float uR = uL + 3.0f * dudx;
                        if (uL < minU || uR > maxU) canNeon4 = 0;
                    }
                    if (canNeon4) {
                        float32x4_t accR = vdupq_n_f32(0.0f), accG = accR, accB = accR;
                        float32x4_t accA = noAlpha ? vNoAlpha : accR;
                        if (!hasWx) {
                            for (uint32_t k = 0u; k < nEnt; k++) {
                                float32x4_t r0, g0, bl0, a0;
                                Unpack4Pix32SoA(vld1q_u32(vR0[k] + ix), isRgba, noAlpha, &r0, &g0, &bl0, &a0);
                                float w0k = vW0[k];
                                accR = vfmaq_n_f32(accR, r0,  w0k);
                                accG = vfmaq_n_f32(accG, g0,  w0k);
                                accB = vfmaq_n_f32(accB, bl0, w0k);
                                if (!noAlpha) accA = vfmaq_n_f32(accA, a0, w0k);
                                float w1k = vW1[k];
                                if (w1k != 0.0f) {
                                    float32x4_t r1, g1, bl1, a1;
                                    Unpack4Pix32SoA(vld1q_u32(vR1[k] + ix), isRgba, noAlpha, &r1, &g1, &bl1, &a1);
                                    accR = vfmaq_n_f32(accR, r1,  w1k);
                                    accG = vfmaq_n_f32(accG, g1,  w1k);
                                    accB = vfmaq_n_f32(accB, bl1, w1k);
                                    if (!noAlpha) accA = vfmaq_n_f32(accA, a1, w1k);
                                }
                            }
                        } else {
                            float omWx = 1.0f - wxSpan;
                            for (uint32_t k = 0u; k < nEnt; k++) {
                                float w0k = vW0[k];
                                float w0a = w0k * omWx, w0b = w0k * wxSpan;
                                float32x4_t r0, g0, bl0, a0, r1, g1, bl1, a1;
                                Unpack4Pix32SoA(vld1q_u32(vR0[k] + ix),     isRgba, noAlpha, &r0, &g0, &bl0, &a0);
                                Unpack4Pix32SoA(vld1q_u32(vR0[k] + ix + 1), isRgba, noAlpha, &r1, &g1, &bl1, &a1);
                                accR = vfmaq_n_f32(vfmaq_n_f32(accR, r0, w0a),  r1,  w0b);
                                accG = vfmaq_n_f32(vfmaq_n_f32(accG, g0, w0a),  g1,  w0b);
                                accB = vfmaq_n_f32(vfmaq_n_f32(accB, bl0, w0a), bl1, w0b);
                                if (!noAlpha) accA = vfmaq_n_f32(vfmaq_n_f32(accA, a0, w0a), a1, w0b);
                                float w1k = vW1[k];
                                if (w1k != 0.0f) {
                                    float w1a = w1k * omWx, w1b = w1k * wxSpan;
                                    Unpack4Pix32SoA(vld1q_u32(vR1[k] + ix),     isRgba, noAlpha, &r0, &g0, &bl0, &a0);
                                    Unpack4Pix32SoA(vld1q_u32(vR1[k] + ix + 1), isRgba, noAlpha, &r1, &g1, &bl1, &a1);
                                    accR = vfmaq_n_f32(vfmaq_n_f32(accR, r0, w1a),  r1,  w1b);
                                    accG = vfmaq_n_f32(vfmaq_n_f32(accG, g0, w1a),  g1,  w1b);
                                    accB = vfmaq_n_f32(vfmaq_n_f32(accB, bl0, w1a), bl1, w1b);
                                    if (!noAlpha) accA = vfmaq_n_f32(vfmaq_n_f32(accA, a0, w1a), a1, w1b);
                                }
                            }
                        }
                        StoreBlur4Pix32(&dstRow[px], accR, accG, accB, accA, j);
                        px += 4;
                    } else {
                        float cu = uStart + (float)(px - lx) * dudx;
                        StoreBlur18ScalarPix(&dstRow[px], b0, p0, tw, th, cu, vStart,
                                             offU, offV, wt, isCenter, nTaps, boundMode,
                                             minU, maxU, minV, maxV, linear, isRgba, noAlpha, addrU, addrV, j);
                        px++;
                    }
                }
                continue;
            }
            /* Scaled Vertical 1D Gaussian Blur (e.g. half/quarter-res Acrylic backdrop!):
             * Row pointers & vertical weights are already precomputed; compute X coords once per 4 px! */
            int32_t px = lx;
            while (px < rx) {
                if (px + 4 <= rx) {
                    float u0p = uStart + (float)(px - lx) * dudx;
                    float32x4_t uVec = vfmaq_n_f32(vdupq_n_f32(u0p), vLane03, dudx);
                    int inBounds = 1;
                    if (boundMode != 0) {
                        if (vminvq_f32(uVec) < minU || vmaxvq_f32(uVec) > maxU) inBounds = 0;
                    }
                    if (inBounds) {
                        float32x4_t fxv = vfmaq_n_f32(vdupq_n_f32(-0.5f), uVec, (float)tw);
                        float32x4_t flv = vrndmq_f32(fxv);
                        float32x4_t wxv = vsubq_f32(fxv, flv);
                        float32x4_t omW = vsubq_f32(vdupq_n_f32(1.0f), wxv);
                        int32x4_t ix0v  = vcvtq_s32_f32(flv);
                        int32x4_t ix1v  = vaddq_s32(ix0v, vdupq_n_s32(1));
                        ix0v = vminq_s32(vmaxq_s32(ix0v, vdupq_n_s32(0)), vdupq_n_s32(tw - 1));
                        ix1v = vminq_s32(vmaxq_s32(ix1v, vdupq_n_s32(0)), vdupq_n_s32(tw - 1));
                        int32_t ix0[4], ix1[4];
                        vst1q_s32(ix0, ix0v);
                        vst1q_s32(ix1, ix1v);
                        float32x4_t accR = vdupq_n_f32(0.0f), accG = accR, accB = accR;
                        float32x4_t accA = noAlpha ? vNoAlpha : accR;
                        for (uint32_t k = 0u; k < nEnt; k++) {
                            const uint32_t *rr0 = vR0[k];
                            uint32_t p0[4] = { rr0[ix0[0]], rr0[ix0[1]], rr0[ix0[2]], rr0[ix0[3]] };
                            uint32_t p1[4] = { rr0[ix1[0]], rr0[ix1[1]], rr0[ix1[2]], rr0[ix1[3]] };
                            float32x4_t r0, g0, bl0, a0, r1, g1, bl1, a1;
                            Unpack4Pix32SoA(vld1q_u32(p0), isRgba, noAlpha, &r0, &g0, &bl0, &a0);
                            Unpack4Pix32SoA(vld1q_u32(p1), isRgba, noAlpha, &r1, &g1, &bl1, &a1);
                            float32x4_t wa = vmulq_n_f32(omW, vW0[k]);
                            float32x4_t wb = vmulq_n_f32(wxv, vW0[k]);
                            accR = vfmaq_f32(vfmaq_f32(accR, r0, wa),  r1,  wb);
                            accG = vfmaq_f32(vfmaq_f32(accG, g0, wa),  g1,  wb);
                            accB = vfmaq_f32(vfmaq_f32(accB, bl0, wa), bl1, wb);
                            if (!noAlpha) accA = vfmaq_f32(vfmaq_f32(accA, a0, wa), a1, wb);
                            float w1k = vW1[k];
                            if (w1k != 0.0f) {
                                const uint32_t *rr1 = vR1[k];
                                uint32_t q0[4] = { rr1[ix0[0]], rr1[ix0[1]], rr1[ix0[2]], rr1[ix0[3]] };
                                uint32_t q1[4] = { rr1[ix1[0]], rr1[ix1[1]], rr1[ix1[2]], rr1[ix1[3]] };
                                Unpack4Pix32SoA(vld1q_u32(q0), isRgba, noAlpha, &r0, &g0, &bl0, &a0);
                                Unpack4Pix32SoA(vld1q_u32(q1), isRgba, noAlpha, &r1, &g1, &bl1, &a1);
                                wa = vmulq_n_f32(omW, w1k);
                                wb = vmulq_n_f32(wxv, w1k);
                                accR = vfmaq_f32(vfmaq_f32(accR, r0, wa),  r1,  wb);
                                accG = vfmaq_f32(vfmaq_f32(accG, g0, wa),  g1,  wb);
                                accB = vfmaq_f32(vfmaq_f32(accB, bl0, wa), bl1, wb);
                                if (!noAlpha) accA = vfmaq_f32(vfmaq_f32(accA, a0, wa), a1, wb);
                            }
                        }
                        StoreBlur4Pix32(&dstRow[px], accR, accG, accB, accA, j);
                        px += 4;
                        continue;
                    }
                }
                float cu = uStart + (float)(px - lx) * dudx;
                StoreBlur18ScalarPix(&dstRow[px], b0, p0, tw, th, cu, vStart,
                                     offU, offV, wt, isCenter, nTaps, boundMode,
                                     minU, maxU, minV, maxV, linear, isRgba, noAlpha, addrU, addrV, j);
                px++;
            }
            continue;
        }

        /* Fast NEON Path 2: Horizontal 1D Gaussian Blur (1:1, subpixel-shifted, AND scaled!).
         * Unpack & vertically pre-filter the needed source scanline ONCE into L1D float row buffers
         * so 15-tap convolution runs pure float NEON vld1q_f32 + vfmaq_n_f32 (15x fewer unpacks!). */
        if (isRowAligned && allHoriz && tw <= 4096) {
            float sv = BoundBlurUv(vStart, minV, maxV, boundMode);
            float sy = sv * (float)th - 0.5f;
            float fly = floorf(sy);
            float wySpan = sy - fly;
            int32_t iy0 = (int32_t)fly;
            int32_t iy1 = iy0 + 1;
            if (iy0 < 0) iy0 = 0; else if (iy0 >= th) iy0 = th - 1;
            if (iy1 < 0) iy1 = 0; else if (iy1 >= th) iy1 = th - 1;
            const uint32_t *srcRow0 = (const uint32_t *)(b0 + (size_t)iy0 * p0);
            const uint32_t *srcRow1 = (const uint32_t *)(b0 + (size_t)iy1 * p0);
            int hasWy = (wySpan >= 1e-4f && iy0 != iy1);

            int32_t ux0 = 0, ux1 = tw;
            if (boundMode != 2) {
                float uEnd = uStart + (float)(rx - 1 - lx) * dudx;
                float uLo  = ((uStart < uEnd) ? uStart : uEnd) - maxAbsOffU;
                float uHi  = ((uStart > uEnd) ? uStart : uEnd) + maxAbsOffU;
                ux0 = (int32_t)floorf(uLo * (float)tw - 0.5f) - 1;
                ux1 = (int32_t)floorf(uHi * (float)tw - 0.5f) + 3;
                if (ux0 < 0) ux0 = 0;
                if (ux1 > tw) ux1 = tw;
            }
            float *rowR = scratch->u.blur.rowR;
            float *rowG = scratch->u.blur.rowG;
            float *rowB = scratch->u.blur.rowB;
            float *rowA = scratch->u.blur.rowA;
            int32_t ux = ux0;
            if (!hasWy) {
                for (; ux + 4 <= ux1; ux += 4) {
                    float32x4_t r0, g0, bl0, a0;
                    Unpack4Pix32SoA(vld1q_u32(srcRow0 + ux), isRgba, noAlpha, &r0, &g0, &bl0, &a0);
                    vst1q_f32(rowR + ux, r0);
                    vst1q_f32(rowG + ux, g0);
                    vst1q_f32(rowB + ux, bl0);
                    if (!noAlpha) vst1q_f32(rowA + ux, a0);
                }
                for (; ux < ux1; ux++) {
                    float c[4];
                    UnpackPix32F(srcRow0[ux], isRgba, noAlpha, c);
                    rowR[ux] = c[0]; rowG[ux] = c[1]; rowB[ux] = c[2];
                    if (!noAlpha) rowA[ux] = c[3];
                }
            } else {
                for (; ux + 4 <= ux1; ux += 4) {
                    float32x4_t r0, g0, bl0, a0, r1, g1, bl1, a1;
                    Unpack4Pix32SoA(vld1q_u32(srcRow0 + ux), isRgba, noAlpha, &r0, &g0, &bl0, &a0);
                    Unpack4Pix32SoA(vld1q_u32(srcRow1 + ux), isRgba, noAlpha, &r1, &g1, &bl1, &a1);
                    vst1q_f32(rowR + ux, vfmaq_n_f32(r0,  vsubq_f32(r1,  r0),  wySpan));
                    vst1q_f32(rowG + ux, vfmaq_n_f32(g0,  vsubq_f32(g1,  g0),  wySpan));
                    vst1q_f32(rowB + ux, vfmaq_n_f32(bl0, vsubq_f32(bl1, bl0), wySpan));
                    if (!noAlpha) vst1q_f32(rowA + ux, vfmaq_n_f32(a0, vsubq_f32(a1, a0), wySpan));
                }
                for (; ux < ux1; ux++) {
                    float c0[4], c1[4];
                    UnpackPix32F(srcRow0[ux], isRgba, noAlpha, c0);
                    UnpackPix32F(srcRow1[ux], isRgba, noAlpha, c1);
                    rowR[ux] = c0[0] + (c1[0] - c0[0]) * wySpan;
                    rowG[ux] = c0[1] + (c1[1] - c0[1]) * wySpan;
                    rowB[ux] = c0[2] + (c1[2] - c0[2]) * wySpan;
                    if (!noAlpha) rowA[ux] = c0[3] + (c1[3] - c0[3]) * wySpan;
                }
            }

            if (is1to1X) {
                float fxStart = uStart * (float)tw - 0.5f;
                int32_t ixStart = (int32_t)floorf(fxStart);
                int32_t *hDx = scratch->u.blur.hDx;
                float   *hW0 = scratch->u.blur.hW0;
                float   *hW1 = scratch->u.blur.hW1;
                int32_t minDx = 0x7FFFFFFF, maxDx = -0x7FFFFFFF;
                uint32_t nEnt = 0u;
                for (uint32_t t = 0u; t < nTaps; t++) {
                    int nSides = isCenter[t] ? 1 : 2;
                    float wVal = isCenter[t] ? (wt[t] * 2.0f) : wt[t];
                    for (int s = 0; s < nSides; s++) {
                        float fxTap = fxStart + (s == 0 ? offU[t] : -offU[t]) * (float)tw;
                        float flTap = floorf(fxTap);
                        int32_t dx = (int32_t)flTap - ixStart;
                        float wx = fxTap - flTap;
                        if (dx < minDx) minDx = dx;
                        if (dx > maxDx) maxDx = dx;
                        hDx[nEnt] = dx;
                        if (wx < 1e-4f) {
                            hW0[nEnt] = wVal;
                            hW1[nEnt] = 0.0f;
                        } else {
                            hW0[nEnt] = wVal * (1.0f - wx);
                            hW1[nEnt] = wVal * wx;
                        }
                        nEnt++;
                    }
                }
                int32_t px = lx;
                while (px < rx) {
                    int32_t baseX = ixStart + (px - lx);
                    int canNeon4 = (px + 4 <= rx && baseX + minDx >= ux0 && baseX + maxDx + 5 <= ux1);
                    if (canNeon4 && boundMode != 0) {
                        float uL = uStart + (float)(px - lx) * dudx;
                        float uR = uL + 3.0f * dudx;
                        if (uL - maxAbsOffU < minU || uR + maxAbsOffU > maxU) canNeon4 = 0;
                    }
                    if (canNeon4) {
                        float32x4_t accR = vdupq_n_f32(0.0f), accG = accR, accB = accR;
                        float32x4_t accA = noAlpha ? vNoAlpha : accR;
                        for (uint32_t k = 0u; k < nEnt; k++) {
                            int32_t tx = baseX + hDx[k];
                            float w0k = hW0[k];
                            accR = vfmaq_n_f32(accR, vld1q_f32(rowR + tx), w0k);
                            accG = vfmaq_n_f32(accG, vld1q_f32(rowG + tx), w0k);
                            accB = vfmaq_n_f32(accB, vld1q_f32(rowB + tx), w0k);
                            if (!noAlpha) accA = vfmaq_n_f32(accA, vld1q_f32(rowA + tx), w0k);
                            float w1k = hW1[k];
                            if (w1k != 0.0f) {
                                accR = vfmaq_n_f32(accR, vld1q_f32(rowR + tx + 1), w1k);
                                accG = vfmaq_n_f32(accG, vld1q_f32(rowG + tx + 1), w1k);
                                accB = vfmaq_n_f32(accB, vld1q_f32(rowB + tx + 1), w1k);
                                if (!noAlpha) accA = vfmaq_n_f32(accA, vld1q_f32(rowA + tx + 1), w1k);
                            }
                        }
                        StoreBlur4Pix32(&dstRow[px], accR, accG, accB, accA, j);
                        px += 4;
                    } else {
                        float cu = uStart + (float)(px - lx) * dudx;
                        StoreBlur18ScalarPix(&dstRow[px], b0, p0, tw, th, cu, vStart,
                                             offU, offV, wt, isCenter, nTaps, boundMode,
                                             minU, maxU, minV, maxV, linear, isRgba, noAlpha, addrU, addrV, j);
                        px++;
                    }
                }
                continue;
            }
            /* Scaled Horizontal 1D Gaussian Blur using L1D-cached unpacked float row buffers! */
            float *hOffPx = scratch->u.blur.hW0;
            float *hWtTap = scratch->u.blur.hW1;
            uint32_t nEnt = 0u;
            for (uint32_t t = 0u; t < nTaps; t++) {
                int nSides = isCenter[t] ? 1 : 2;
                float wVal = isCenter[t] ? (wt[t] * 2.0f) : wt[t];
                for (int s = 0; s < nSides; s++) {
                    hOffPx[nEnt] = (s == 0 ? offU[t] : -offU[t]) * (float)tw;
                    hWtTap[nEnt] = wVal;
                    nEnt++;
                }
            }
            int32_t px = lx;
            while (px < rx) {
                if (px + 4 <= rx) {
                    float u0p = uStart + (float)(px - lx) * dudx;
                    float u3p = u0p + 3.0f * dudx;
                    float uLo = (u0p < u3p ? u0p : u3p) - maxAbsOffU;
                    float uHi = (u0p > u3p ? u0p : u3p) + maxAbsOffU;
                    int canNeon4 = 1;
                    if (boundMode != 0 && (uLo < minU || uHi > maxU)) canNeon4 = 0;
                    if (canNeon4) {
                        float32x4_t fxBase = vfmaq_n_f32(vdupq_n_f32(u0p * (float)tw - 0.5f), vLane03, dudxPix);
                        float32x4_t accR = vdupq_n_f32(0.0f), accG = accR, accB = accR;
                        float32x4_t accA = noAlpha ? vNoAlpha : accR;
                        int32x4_t vMinIx = vdupq_n_s32(ux0);
                        int32x4_t vMaxIx = vdupq_n_s32(ux1 - 1);
                        for (uint32_t k = 0u; k < nEnt; k++) {
                            float32x4_t fxv = vaddq_f32(fxBase, vdupq_n_f32(hOffPx[k]));
                            float32x4_t flv = vrndmq_f32(fxv);
                            float32x4_t wxv = vsubq_f32(fxv, flv);
                            float32x4_t omW = vsubq_f32(vdupq_n_f32(1.0f), wxv);
                            int32x4_t ix0v  = vminq_s32(vmaxq_s32(vcvtq_s32_f32(flv), vMinIx), vMaxIx);
                            int32x4_t ix1v  = vminq_s32(vmaxq_s32(vaddq_s32(ix0v, vdupq_n_s32(1)), vMinIx), vMaxIx);
                            int32_t i0[4], i1[4];
                            vst1q_s32(i0, ix0v);
                            vst1q_s32(i1, ix1v);
                            float32x4_t wa = vmulq_n_f32(omW, hWtTap[k]);
                            float32x4_t wb = vmulq_n_f32(wxv, hWtTap[k]);
                            float32x4_t r0 = { rowR[i0[0]], rowR[i0[1]], rowR[i0[2]], rowR[i0[3]] };
                            float32x4_t r1 = { rowR[i1[0]], rowR[i1[1]], rowR[i1[2]], rowR[i1[3]] };
                            float32x4_t g0 = { rowG[i0[0]], rowG[i0[1]], rowG[i0[2]], rowG[i0[3]] };
                            float32x4_t g1 = { rowG[i1[0]], rowG[i1[1]], rowG[i1[2]], rowG[i1[3]] };
                            float32x4_t bA = { rowB[i0[0]], rowB[i0[1]], rowB[i0[2]], rowB[i0[3]] };
                            float32x4_t bB = { rowB[i1[0]], rowB[i1[1]], rowB[i1[2]], rowB[i1[3]] };
                            accR = vfmaq_f32(vfmaq_f32(accR, r0, wa), r1, wb);
                            accG = vfmaq_f32(vfmaq_f32(accG, g0, wa), g1, wb);
                            accB = vfmaq_f32(vfmaq_f32(accB, bA, wa), bB, wb);
                            if (!noAlpha) {
                                float32x4_t a0 = { rowA[i0[0]], rowA[i0[1]], rowA[i0[2]], rowA[i0[3]] };
                                float32x4_t a1 = { rowA[i1[0]], rowA[i1[1]], rowA[i1[2]], rowA[i1[3]] };
                                accA = vfmaq_f32(vfmaq_f32(accA, a0, wa), a1, wb);
                            }
                        }
                        StoreBlur4Pix32(&dstRow[px], accR, accG, accB, accA, j);
                        px += 4;
                        continue;
                    }
                }
                float cu = uStart + (float)(px - lx) * dudx;
                StoreBlur18ScalarPix(&dstRow[px], b0, p0, tw, th, cu, vStart,
                                     offU, offV, wt, isCenter, nTaps, boundMode,
                                     minU, maxU, minV, maxV, linear, isRgba, noAlpha, addrU, addrV, j);
                px++;
            }
            continue;
        }

        /* General exact blur fallback (scaled, rotated, point-filtered, or 2D offsets) */
        for (int32_t px = lx; px < rx; px++) {
            float cu = uStart + (float)(px - lx) * dudx;
            float cv = vStart + (float)(px - lx) * dvdx;
            StoreBlur18ScalarPix(&dstRow[px], b0, p0, tw, th, cu, cv,
                                 offU, offV, wt, isCenter, nTaps, boundMode,
                                 minU, maxU, minV, maxV, linear, isRgba, noAlpha, addrU, addrV, j);
        }
    }
}

/* Compute exact SM4 16-phase resampler coordinates matching dwmcore @0x3cdf70 & @0x3ce5e0. */
static inline void ComputeResamp6x6Coord(
    float uv, float dstDim, float srcDim, float orig, int32_t *outBase, int32_t *outPhase)
{
    float p = floorf(uv * dstDim);
    float sp = (p * srcDim) / dstDim;
    float ip = truncf(sp);
    float ph = floorf((sp - ip) * 16.0f);
    *outPhase = (int32_t)ph;
    *outBase  = (int32_t)(ip + orig - 2.0f);
}

/* Load 6 filter weights for a 16-phase axis (0 if phase OOB, matching SM4 CB/x0 bounds). */
static inline void LoadResamp6Weights(const TRI_JOB *j, int axisY, int32_t phase, float wOut[6])
{
    if ((uint32_t)phase >= 16u) {
        for (int k = 0; k < 6; k++) wOut[k] = 0.0f;
        return;
    }
    uint32_t base = (uint32_t)phase * 6u;
    if (j->resampW) {
        for (int k = 0; k < 6; k++) wOut[k] = j->resampW[base + (uint32_t)k];
    } else {
        const HTN11_VEC4 *cb = j->blurCb0 + 2u + base;
        int comp = axisY ? 1 : 0;
        for (int k = 0; k < 6; k++) wOut[k] = cb[k].f[comp];
    }
}

/* NEON separable 6x6 16-phase Lanczos/Bicubic resampler (FastKind 19, dwmcore @0x3cdf70 / @0x3ce5e0).
 * Convolves 6 source rows vertically ONCE per scanline via 4-wide NEON into scratch->u.resamp,
 * cutting 36 texel loads/pixel down to 6 vertical loads/4px + 6 horizontal FMAs/px (~150x faster!). */
static HTN11_NOINLINE void RasterizeResample6x6Band(
    const TRI_JOB *j, uint8_t *rtBase, uint32_t rtPitch,
    int32_t bandY0, int32_t bandY1, HTN11_BAND_SCRATCH *scratch)
{
    const HTN11_RESOURCE *t0 = j->tex;
    const uint8_t *b0 = j->texBase ? j->texBase : (const uint8_t *)t0->CpuPtr;
    uint32_t p0  = j->texPitch ? j->texPitch : t0->RowPitch;
    int32_t  tw  = (int32_t)(j->texW ? j->texW : t0->Width);
    int32_t  th  = (int32_t)(j->texH ? j->texH : t0->Height);
    int isRgba   = (int)j->texIsRgba;
    int noAlpha  = (int)j->texNoAlpha;
    int32_t minX = j->clipX0, maxX = j->clipX1;

    float dstW = j->resampDstW, dstH = j->resampDstH;
    float srcW = j->resampSrcW, srcH = j->resampSrcH;
    float origX = j->resampOrigX, origY = j->resampOrigY;
    float dudx = j->dAttrDx[1][2], dvdx = j->dAttrDx[1][3];
    float dudy = j->dAttrDy[1][2], dvdy = j->dAttrDy[1][3];
    float u0   = j->v0->attr[1].f[2], v0 = j->v0->attr[1].f[3];
    int axisAlignedY = (fabsf(dvdx) < 1e-6f);

    float *rowR = scratch->u.resamp.rowR;
    float *rowG = scratch->u.resamp.rowG;
    float *rowB = scratch->u.resamp.rowB;
    float *rowA = scratch->u.resamp.rowA;

    for (int32_t py = bandY0; py < bandY1; py++) {
        float fy = (float)py + 0.5f;
        int32_t lx = minX, rx = maxX;
        if (!j->isRect) {
            float fx0 = (float)minX + 0.5f;
            float w0 = ((fx0 - j->x1) * (j->y2 - j->y1) - (fy - j->y1) * (j->x2 - j->x1)) * j->sign;
            float w1 = ((fx0 - j->x2) * (j->y0 - j->y2) - (fy - j->y2) * (j->x0 - j->x2)) * j->sign;
            float w2 = ((fx0 - j->x0) * (j->y1 - j->y0) - (fy - j->y0) * (j->x1 - j->x0)) * j->sign;
            ClipSpanEdge(w0, j->dw0dx, minX, &lx, &rx);
            ClipSpanEdge(w1, j->dw1dx, minX, &lx, &rx);
            ClipSpanEdge(w2, j->dw2dx, minX, &lx, &rx);
            if (lx >= rx) continue;
        }
        float dx0 = ((float)lx + 0.5f) - j->x0, dy0 = fy - j->y0;
        float uStart = u0 + dx0 * dudx + dy0 * dudy;
        float vStart = v0 + dx0 * dvdx + dy0 * dvdy;
        uint32_t *dstRow = (uint32_t *)(rtBase + (size_t)py * rtPitch);

        if (axisAlignedY) {
            int32_t baseY = 0, phaseY = 0;
            ComputeResamp6x6Coord(vStart, dstH, srcH, origY, &baseY, &phaseY);
            float wy[6];
            LoadResamp6Weights(j, 1, phaseY, wy);

            /* Determine active horizontal source range [sx0, sx1) needed by this scanline */
            int32_t bxL = 0, bxR = 0, phTmp = 0;
            ComputeResamp6x6Coord(uStart, dstW, srcW, origX, &bxL, &phTmp);
            ComputeResamp6x6Coord(uStart + (float)(rx - 1 - lx) * dudx, dstW, srcW, origX, &bxR, &phTmp);
            int32_t sx0 = (bxL < bxR) ? bxL : bxR;
            int32_t sx1 = ((bxL > bxR) ? bxL : bxR) + 6;
            if (sx0 < 0) sx0 = 0;
            if (sx1 > tw) sx1 = tw;
            int32_t spanW = sx1 - sx0;

            if (spanW > 0 && spanW <= 4096) {
                const uint32_t *sRows[6];
                float wRows[6];
                int nActiveY = 0;
                for (int r = 0; r < 6; r++) {
                    int32_t sy = baseY + r;
                    if (sy >= 0 && sy < th && wy[r] != 0.0f) {
                        sRows[nActiveY] = (const uint32_t *)(b0 + (size_t)sy * p0) + sx0;
                        wRows[nActiveY] = wy[r];
                        nActiveY++;
                    }
                }
                if (nActiveY == 0) {
                    for (int32_t px = lx; px < rx; px++) {
                        StoreBlendPix32Job(&dstRow[px], 0u, 0u, 0u, 0u, j);
                    }
                    continue;
                }

                /* Pass 1: NEON 4-wide vertical 6-tap convolution over [sx0, sx1) */
                int32_t sx = 0;
#if defined(__aarch64__) && defined(__ARM_NEON)
                for (; sx + 4 <= spanW; sx += 4) {
                    float32x4_t aR = vdupq_n_f32(0.0f), aG = aR, aB = aR, aA = aR;
                    for (int k = 0; k < nActiveY; k++) {
                        uint32x4_t vp = vld1q_u32(sRows[k] + sx);
                        float32x4_t r0, g0, b0v, al0;
                        Unpack4Pix32SoA(vp, isRgba, noAlpha, &r0, &g0, &b0v, &al0);
                        float wk = wRows[k];
                        aR = vfmaq_n_f32(aR, r0,  wk);
                        aG = vfmaq_n_f32(aG, g0,  wk);
                        aB = vfmaq_n_f32(aB, b0v, wk);
                        aA = vfmaq_n_f32(aA, al0, wk);
                    }
                    vst1q_f32(&rowR[sx], aR);
                    vst1q_f32(&rowG[sx], aG);
                    vst1q_f32(&rowB[sx], aB);
                    vst1q_f32(&rowA[sx], aA);
                }
#endif
                for (; sx < spanW; sx++) {
                    float aR = 0.0f, aG = 0.0f, aB = 0.0f, aA = 0.0f;
                    for (int k = 0; k < nActiveY; k++) {
                        float sp[4];
                        UnpackPix32F(sRows[k][sx], isRgba, noAlpha, sp);
                        float wk = wRows[k];
                        aR += sp[0] * wk; aG += sp[1] * wk; aB += sp[2] * wk; aA += sp[3] * wk;
                    }
                    rowR[sx] = aR; rowG[sx] = aG; rowB[sx] = aB; rowA[sx] = aA;
                }

                /* Pass 2: 6-tap horizontal convolution for each output pixel */
                for (int32_t px = lx; px < rx; px++) {
                    float cu = uStart + (float)(px - lx) * dudx;
                    int32_t baseX = 0, phaseX = 0;
                    ComputeResamp6x6Coord(cu, dstW, srcW, origX, &baseX, &phaseX);
                    float wx[6];
                    LoadResamp6Weights(j, 0, phaseX, wx);
                    float aR = 0.0f, aG = 0.0f, aB = 0.0f, aA = 0.0f;
                    int32_t rel = baseX - sx0;
                    if (rel >= 0 && rel + 6 <= spanW) {
                        for (int c = 0; c < 6; c++) {
                            float wk = wx[c];
                            aR += rowR[rel + c] * wk;
                            aG += rowG[rel + c] * wk;
                            aB += rowB[rel + c] * wk;
                            aA += rowA[rel + c] * wk;
                        }
                    } else {
                        for (int c = 0; c < 6; c++) {
                            int32_t idx = rel + c;
                            if (idx >= 0 && idx < spanW) {
                                float wk = wx[c];
                                aR += rowR[idx] * wk;
                                aG += rowG[idx] * wk;
                                aB += rowB[idx] * wk;
                                aA += rowA[idx] * wk;
                            }
                        }
                    }
                    uint32_t cr = (uint32_t)(Clamp01(aR * (1.0f / 255.0f)) * 255.0f + 0.5f);
                    uint32_t cg = (uint32_t)(Clamp01(aG * (1.0f / 255.0f)) * 255.0f + 0.5f);
                    uint32_t cb = (uint32_t)(Clamp01(aB * (1.0f / 255.0f)) * 255.0f + 0.5f);
                    uint32_t ca = (uint32_t)(Clamp01(aA * (1.0f / 255.0f)) * 255.0f + 0.5f);
                    StoreBlendPix32Job(&dstRow[px], cr, cg, cb, ca, j);
                }
                continue;
            }
        }

        /* Exact general fallback (rotated UV or source span > 4096 px) */
        for (int32_t px = lx; px < rx; px++) {
            float cu = uStart + (float)(px - lx) * dudx;
            float cv = vStart + (float)(px - lx) * dvdx;
            int32_t baseX = 0, phaseX = 0, baseY = 0, phaseY = 0;
            ComputeResamp6x6Coord(cu, dstW, srcW, origX, &baseX, &phaseX);
            ComputeResamp6x6Coord(cv, dstH, srcH, origY, &baseY, &phaseY);
            float wx[6], wy[6];
            LoadResamp6Weights(j, 0, phaseX, wx);
            LoadResamp6Weights(j, 1, phaseY, wy);
            float aR = 0.0f, aG = 0.0f, aB = 0.0f, aA = 0.0f;
            for (int r = 0; r < 6; r++) {
                int32_t sy = baseY + r;
                if (sy < 0 || sy >= th || wy[r] == 0.0f) continue;
                const uint32_t *sr = (const uint32_t *)(b0 + (size_t)sy * p0);
                float rR = 0.0f, rG = 0.0f, rB = 0.0f, rA = 0.0f;
                for (int c = 0; c < 6; c++) {
                    int32_t sx = baseX + c;
                    if (sx < 0 || sx >= tw || wx[c] == 0.0f) continue;
                    float sp[4];
                    UnpackPix32F(sr[sx], isRgba, noAlpha, sp);
                    float wxc = wx[c];
                    rR += sp[0] * wxc; rG += sp[1] * wxc; rB += sp[2] * wxc; rA += sp[3] * wxc;
                }
                float wyr = wy[r];
                aR += rR * wyr; aG += rG * wyr; aB += rB * wyr; aA += rA * wyr;
            }
            uint32_t cr = (uint32_t)(Clamp01(aR * (1.0f / 255.0f)) * 255.0f + 0.5f);
            uint32_t cg = (uint32_t)(Clamp01(aG * (1.0f / 255.0f)) * 255.0f + 0.5f);
            uint32_t cb = (uint32_t)(Clamp01(aB * (1.0f / 255.0f)) * 255.0f + 0.5f);
            uint32_t ca = (uint32_t)(Clamp01(aA * (1.0f / 255.0f)) * 255.0f + 0.5f);
            StoreBlendPix32Job(&dstRow[px], cr, cg, cb, ca, j);
        }
    }
}

static HTN11_NOINLINE void RasterizeTriangleFastBand(
    const TRI_JOB *j, int32_t bandY0, int32_t bandY1, HTN11_BAND_SCRATCH *scratch)
{
    uint8_t *rtBase   = j->rtBase ? j->rtBase : (uint8_t *)j->rt->CpuPtr;
    uint32_t rtPitch  = j->rtPitch ? j->rtPitch : j->rt->RowPitch;
    int32_t  minX     = j->clipX0;
    int32_t  maxX     = j->clipX1;
    uint8_t  bm       = j->blendMode;
    uint8_t  sa1      = j->srcAlphaOne;
    uint8_t  rtRgba   = j->rtIsRgba;
    uint8_t  fastKind = j->fastKind;

    /* Fast solid color span when constant vertex color, CB, or immediate */
    if (fastKind == 1u && j->constColor) {
        uint32_t packed = PackPix32(j->c8[0], j->c8[1], j->c8[2], j->c8[3], rtRgba);
        if ((bm == 1u || bm == 2u) && packed == 0u && (bm == 2u || j->c8[3] == 0u)) return;
        for (int32_t py = bandY0; py < bandY1; py++) {
            int32_t lx = minX, rx = maxX;
            if (!j->isRect) {
                float fy  = (float)py + 0.5f;
                float fx0 = (float)minX + 0.5f;
                float w0 = ((fx0 - j->x1) * (j->y2 - j->y1) - (fy - j->y1) * (j->x2 - j->x1)) * j->sign;
                float w1 = ((fx0 - j->x2) * (j->y0 - j->y2) - (fy - j->y2) * (j->x0 - j->x2)) * j->sign;
                float w2 = ((fx0 - j->x0) * (j->y1 - j->y0) - (fy - j->y0) * (j->x1 - j->x0)) * j->sign;
                ClipSpanEdge(w0, j->dw0dx, minX, &lx, &rx);
                ClipSpanEdge(w1, j->dw1dx, minX, &lx, &rx);
                ClipSpanEdge(w2, j->dw2dx, minX, &lx, &rx);
                if (lx >= rx) continue;
            }
            uint32_t *row = (uint32_t *)(rtBase + (size_t)py * rtPitch);
            if (bm == 0u || ((bm == 1u || bm == 2u) && j->c8[3] == 255u)) {
                FillSolid32Span(&row[lx], rx - lx, packed);
            } else if (bm == 1u && sa1 == 1u) {
                BlendSolidPremulSpan(&row[lx], rx - lx, packed);
            } else if (bm == 2u) {
                BlendSolidStraightSpan(&row[lx], rx - lx, j->c8[0], j->c8[1], j->c8[2], j->c8[3], rtRgba, sa1, j);
            } else {
                for (int32_t px = lx; px < rx; px++) {
                    StoreBlendPix32Job(&row[px], j->c8[0], j->c8[1], j->c8[2], j->c8[3], j);
                }
            }
        }
        return;
    }

    if (fastKind == 1u) {
        /* Smooth Gouraud-shaded solid triangle (supports optional scalar swizzle & mul scale) */
        uint32_t cReg = j->colReg;
        int colSc = (j->fastFlags & 8u) ? 1 : 0;
        uint32_t sc = j->colSwz & 3u;
        float baseR = j->v0->attr[cReg].f[colSc ? sc : 0u];
        float baseG = j->v0->attr[cReg].f[colSc ? sc : 1u];
        float baseB = j->v0->attr[cReg].f[colSc ? sc : 2u];
        float baseA = j->v0->attr[cReg].f[colSc ? sc : 3u];
        float dRdx = j->dAttrDx[cReg][colSc ? sc : 0u], dGdx = j->dAttrDx[cReg][colSc ? sc : 1u];
        float dBdx = j->dAttrDx[cReg][colSc ? sc : 2u], dAdx = j->dAttrDx[cReg][colSc ? sc : 3u];
        float dRdy = j->dAttrDy[cReg][colSc ? sc : 0u], dGdy = j->dAttrDy[cReg][colSc ? sc : 1u];
        float dBdy = j->dAttrDy[cReg][colSc ? sc : 2u], dAdy = j->dAttrDy[cReg][colSc ? sc : 3u];
        int hasScale = (j->madMul[0] != 256 || j->madMul[1] != 256 || j->madMul[2] != 256 || j->madMul[3] != 256);
        float s0 = (float)j->madMul[0] * (1.0f / 256.0f), s1 = (float)j->madMul[1] * (1.0f / 256.0f);
        float s2 = (float)j->madMul[2] * (1.0f / 256.0f), s3 = (float)j->madMul[3] * (1.0f / 256.0f);
        for (int32_t py = bandY0; py < bandY1; py++) {
            float fy = (float)py + 0.5f;
            int32_t lx = minX, rx = maxX;
            if (!j->isRect) {
                float fx0 = (float)minX + 0.5f;
                float w0 = ((fx0 - j->x1) * (j->y2 - j->y1) - (fy - j->y1) * (j->x2 - j->x1)) * j->sign;
                float w1 = ((fx0 - j->x2) * (j->y0 - j->y2) - (fy - j->y2) * (j->x0 - j->x2)) * j->sign;
                float w2 = ((fx0 - j->x0) * (j->y1 - j->y0) - (fy - j->y0) * (j->x1 - j->x0)) * j->sign;
                ClipSpanEdge(w0, j->dw0dx, minX, &lx, &rx);
                ClipSpanEdge(w1, j->dw1dx, minX, &lx, &rx);
                ClipSpanEdge(w2, j->dw2dx, minX, &lx, &rx);
                if (lx >= rx) continue;
            }
            float dx0 = ((float)lx + 0.5f) - j->x0;
            float dy0 = fy - j->y0;
            float cr = baseR + dx0 * dRdx + dy0 * dRdy;
            float cg = baseG + dx0 * dGdx + dy0 * dGdy;
            float cb = baseB + dx0 * dBdx + dy0 * dBdy;
            float ca = baseA + dx0 * dAdx + dy0 * dAdy;
            uint32_t *row = (uint32_t *)(rtBase + (size_t)py * rtPitch);
            for (int32_t px = lx; px < rx; px++, cr += dRdx, cg += dGdx, cb += dBdx, ca += dAdx) {
                float fr = hasScale ? (cr * s0) : cr;
                float fg = hasScale ? (cg * s1) : cg;
                float fb = hasScale ? (cb * s2) : cb;
                float fa = hasScale ? (ca * s3) : ca;
                uint32_t sr = (uint32_t)(Clamp01(fr) * 255.0f + 0.5f);
                uint32_t sg = (uint32_t)(Clamp01(fg) * 255.0f + 0.5f);
                uint32_t sb = (uint32_t)(Clamp01(fb) * 255.0f + 0.5f);
                uint32_t sa = (uint32_t)(Clamp01(fa) * 255.0f + 0.5f);
                StoreBlendPix32Job(&row[px], sr, sg, sb, sa, j);
            }
        }
        return;
    }

    /* FastKind 17: 2-texture composite (DWM rounded-corner / opacity mask + optional tint, 0x38384545) */
    if (fastKind == 17u) {
        const HTN11_RESOURCE *t0 = j->tex, *t1 = j->tex2;
        const uint8_t *b0 = j->texBase  ? j->texBase  : (const uint8_t *)t0->CpuPtr;
        const uint8_t *b1 = j->tex2Base ? j->tex2Base : (const uint8_t *)t1->CpuPtr;
        uint32_t p0 = j->texPitch  ? j->texPitch  : t0->RowPitch;
        uint32_t p1 = j->tex2Pitch ? j->tex2Pitch : t1->RowPitch;
        int32_t tw0 = (int32_t)(j->texW  ? j->texW  : t0->Width);
        int32_t th0 = (int32_t)(j->texH  ? j->texH  : t0->Height);
        int32_t tw1 = (int32_t)(j->tex2W ? j->tex2W : t1->Width);
        int32_t th1 = (int32_t)(j->tex2H ? j->tex2H : t1->Height);
        uint32_t u0c = (j->fastFlags & 4u) ? 2u : 0u, v0c = u0c + 1u;
        uint32_t u1c = (j->fastFlags & 8u) ? 2u : 0u, v1c = u1c + 1u;
        uint32_t ur0 = j->uvReg, ur1 = j->uv2Reg;
        float sc0U = (float)tw0 * j->uvScaleU,  sc0V = (float)th0 * j->uvScaleV;
        float sc1U = (float)tw1 * j->uv2ScaleU, sc1V = (float)th1 * j->uv2ScaleV;
        float du0x = j->dAttrDx[ur0][u0c] * sc0U, dv0x = j->dAttrDx[ur0][v0c] * sc0V;
        float du0y = j->dAttrDy[ur0][u0c] * sc0U, dv0y = j->dAttrDy[ur0][v0c] * sc0V;
        float bu0  = j->v0->attr[ur0].f[u0c] * sc0U, bv0 = j->v0->attr[ur0].f[v0c] * sc0V;
        float du1x = j->dAttrDx[ur1][u1c] * sc1U, dv1x = j->dAttrDx[ur1][v1c] * sc1V;
        float du1y = j->dAttrDy[ur1][u1c] * sc1U, dv1y = j->dAttrDy[ur1][v1c] * sc1V;
        float bu1  = j->v0->attr[ur1].f[u1c] * sc1U, bv1 = j->v0->attr[ur1].f[v1c] * sc1V;
        int32_t du0Step = (int32_t)llroundf(du0x * 65536.0f), dv0Step = (int32_t)llroundf(dv0x * 65536.0f);
        int32_t du1Step = (int32_t)llroundf(du1x * 65536.0f), dv1Step = (int32_t)llroundf(dv1x * 65536.0f);
        int sc1 = (j->fastFlags & 2u) ? 1 : 0;
        uint8_t swz1 = j->texSwz & 3u;
        uint32_t tc0 = j->c8[0], tc1 = j->c8[1], tc2 = j->c8[2], tc3 = j->c8[3];
        int hasTint = (tc0 != 255u || tc1 != 255u || tc2 != 255u || tc3 != 255u);
        int useLin0 = j->texLinear ? 1 : 0;
        if (useLin0 && fabsf(du0x - 1.0f) < 1e-4f && fabsf(dv0x) < 1e-4f &&
            fabsf(du0y) < 1e-4f && fabsf(dv0y - 1.0f) < 1e-4f) {
            float offU = bu0 - j->x0, offV = bv0 - j->y0;
            if (fabsf(offU - roundf(offU)) < 0.01f && fabsf(offV - roundf(offV)) < 0.01f) useLin0 = 0;
        }
        int useLin1 = j->tex2Linear ? 1 : 0;
        if (useLin1 && fabsf(du1x - 1.0f) < 1e-4f && fabsf(dv1x) < 1e-4f &&
            fabsf(du1y) < 1e-4f && fabsf(dv1y - 1.0f) < 1e-4f) {
            float offU = bu1 - j->x0, offV = bv1 - j->y0;
            if (fabsf(offU - roundf(offU)) < 0.01f && fabsf(offV - roundf(offV)) < 0.01f) useLin1 = 0;
        }
        int canNeon17 = (!useLin0 && !useLin1 && !j->texFmt8 &&
                         du0Step == 65536 && dv0Step == 0 && du1Step == 65536 && dv1Step == 0 &&
                         (bm == 0u || (bm == 1u && sa1 == 1u) || bm == 2u));
        float bias0 = useLin0 ? -0.5f : 0.0f;
        float bias1 = useLin1 ? -0.5f : 0.0f;
        for (int32_t py = bandY0; py < bandY1; py++) {
            float fy = (float)py + 0.5f;
            int32_t lx = minX, rx = maxX;
            if (!j->isRect) {
                float fx0 = (float)minX + 0.5f;
                float w0 = ((fx0 - j->x1) * (j->y2 - j->y1) - (fy - j->y1) * (j->x2 - j->x1)) * j->sign;
                float w1 = ((fx0 - j->x2) * (j->y0 - j->y2) - (fy - j->y2) * (j->x0 - j->x2)) * j->sign;
                float w2 = ((fx0 - j->x0) * (j->y1 - j->y0) - (fy - j->y0) * (j->x1 - j->x0)) * j->sign;
                ClipSpanEdge(w0, j->dw0dx, minX, &lx, &rx);
                ClipSpanEdge(w1, j->dw1dx, minX, &lx, &rx);
                ClipSpanEdge(w2, j->dw2dx, minX, &lx, &rx);
                if (lx >= rx) continue;
            }
            float dx0 = ((float)lx + 0.5f) - j->x0, dy0 = fy - j->y0;
            int32_t fx0 = (int32_t)llroundf((bu0 + dx0 * du0x + dy0 * du0y + bias0) * 65536.0f);
            int32_t fy0 = (int32_t)llroundf((bv0 + dx0 * dv0x + dy0 * dv0y + bias0) * 65536.0f);
            int32_t fx1 = (int32_t)llroundf((bu1 + dx0 * du1x + dy0 * du1y + bias1) * 65536.0f);
            int32_t fy1 = (int32_t)llroundf((bv1 + dx0 * dv1x + dy0 * dv1y + bias1) * 65536.0f);
            uint32_t *row = (uint32_t *)(rtBase + (size_t)py * rtPitch);
            if (canNeon17) {
                int32_t ix0 = fx0 >> 16, iy0 = fy0 >> 16;
                int32_t ix1 = fx1 >> 16, iy1 = fy1 >> 16;
                int32_t spanN = rx - lx;
                if (iy0 >= 0 && iy0 < th0 && iy1 >= 0 && iy1 < th1 &&
                    ix0 >= 0 && ix0 + spanN <= tw0 && ix1 >= 0 && ix1 + spanN <= tw1) {
                    const uint32_t *r0Ptr = (const uint32_t *)(b0 + (size_t)iy0 * p0) + ix0;
                    const uint8_t  *r1Ptr = (b1 + (size_t)iy1 * p1) + (j->tex2Fmt8 ? (size_t)ix1 : (size_t)ix1 * 4u);
                    BlendTex2MaskNeonSpan(&row[lx], r0Ptr, r1Ptr, spanN, sc1, swz1,
                                          hasTint, tc0, tc1, tc2, tc3, j);
                    continue;
                }
            }
            for (int32_t px = lx; px < rx; px++, fx0 += du0Step, fy0 += dv0Step, fx1 += du1Step, fy1 += dv1Step) {
                uint32_t r0, g0, bl0, a0, r1, g1, bl1, a1;
                SampleFastTex17Pix(b0, p0, tw0, th0, fx0, fy0, useLin0, j->texFmt8, j->texIsRgba, j->texNoAlpha,
                                   j->addrU, j->addrV, j->borderC8, &r0, &g0, &bl0, &a0);
                SampleFastTex17Pix(b1, p1, tw1, th1, fx1, fy1, useLin1, j->tex2Fmt8, j->tex2IsRgba, j->tex2NoAlpha,
                                   j->addrU2, j->addrV2, j->border2C8, &r1, &g1, &bl1, &a1);
                if (sc1) {
                    uint32_t mv = (swz1 == 0u) ? r1 : (swz1 == 1u) ? g1 : (swz1 == 2u) ? bl1 : a1;
                    if (mv == 0u) { r0 = g0 = bl0 = a0 = 0u; }
                    else if (mv != 255u) {
                        r0 = Div255Round(r0 * mv); g0 = Div255Round(g0 * mv);
                        bl0 = Div255Round(bl0 * mv); a0 = Div255Round(a0 * mv);
                    }
                } else {
                    r0 = Div255Round(r0 * r1); g0 = Div255Round(g0 * g1);
                    bl0 = Div255Round(bl0 * bl1); a0 = Div255Round(a0 * a1);
                }
                if (hasTint) {
                    r0 = Div255Round(r0 * tc0); g0 = Div255Round(g0 * tc1);
                    bl0 = Div255Round(bl0 * tc2); a0 = Div255Round(a0 * tc3);
                }
                StoreBlendPix32Job(&row[px], r0, g0, bl0, a0, j);
            }
        }
        return;
    }

    /* FastKind 18: DWM symmetric separable 1D Gaussian blur (unclamped, clamped, mirror-wrap) */
    if (fastKind == 18u) {
        RasterizeBlur18Band(j, rtBase, rtPitch, bandY0, bandY1, scratch);
        return;
    }

    /* FastKind 19: DWM 6x6 16-phase separable Lanczos/Bicubic resampler (@0x3cdf70 / @0x3ce5e0) */
    if (fastKind == 19u) {
        RasterizeResample6x6Band(j, rtBase, rtPitch, bandY0, bandY1, scratch);
        return;
    }

    /* FastKind 2 (TEX_ONLY/MOV/ALPHA), 3 (TEX_MUL), 6/7/8 (Gamma LUTs), 14 (TEX_MAD/ADD) */
    const HTN11_RESOURCE *tex = j->tex;
    const uint8_t *texBase = j->texBase  ? j->texBase  : (const uint8_t *)tex->CpuPtr;
    uint32_t texPitch     = j->texPitch  ? j->texPitch : tex->RowPitch;
    int32_t  tw           = (int32_t)(j->texW ? j->texW : tex->Width);
    int32_t  th           = (int32_t)(j->texH ? j->texH : tex->Height);
    uint32_t uvReg        = j->uvReg;
    uint8_t  texRgba      = j->texIsRgba;
    uint8_t  texNoAlpha   = j->texNoAlpha;
    uint8_t  texFmt8      = j->texFmt8;
    uint8_t  isGamma      = (fastKind >= 6u && fastKind <= 8u) ? 1u : 0u;
    uint8_t  isMad        = (fastKind == 14u) ? 1u : 0u;
    uint8_t  alphaMode    = isGamma ? 0u : j->alphaMode;
    uint8_t  forceA1      = (alphaMode == 1u) ? 1u : 0u;
    uint8_t  texScalarSwz = (!isGamma && (j->fastFlags & 2u)) ? 1u : 0u;
    uint8_t  swzWwww      = (texScalarSwz && j->texSwz == 3u) ? 1u : 0u;
    uint8_t  addrU        = j->addrU;
    uint8_t  addrV        = j->addrV;
    int      varColor     = (fastKind == 3u && !j->constColor) ? 1 : 0;
    uint32_t c0 = j->c8[0], c1 = j->c8[1], c2 = j->c8[2], c3 = j->c8[3];
    int      mulOne       = isGamma || isMad || (fastKind == 2u) ||
                            (!varColor && !texScalarSwz && c0 == 255u && c1 == 255u && c2 == 255u && c3 == 255u);
    uint32_t cPacked      = PackPix32(c0, c1, c2, c3, rtRgba);
    uint64_t c64          = UnpackSWAR64(cPacked);

    uint32_t uComp = (j->fastFlags & 4u) ? 2u : 0u;
    uint32_t vComp = uComp + 1u;
    float scU = (float)tw * j->uvScaleU;
    float scV = (float)th * j->uvScaleV;
    float dudxTex = j->dAttrDx[uvReg][uComp] * scU;
    float dvdxTex = j->dAttrDx[uvReg][vComp] * scV;
    float dudyTex = j->dAttrDy[uvReg][uComp] * scU;
    float dvdyTex = j->dAttrDy[uvReg][vComp] * scV;
    float baseUTex = (j->v0->attr[uvReg].f[uComp] * j->uvScaleU + j->uvBiasU) * (float)tw;
    float baseVTex = (j->v0->attr[uvReg].f[vComp] * j->uvScaleV + j->uvBiasV) * (float)th;

    /* Per-vertex color interpolation parameters when fastKind==3 && !constColor */
    uint32_t cReg = j->colReg;
    int colSc = (j->fastFlags & 8u) ? 1 : 0;
    uint32_t colC0 = colSc ? (j->colSwz & 3u) : 0u;
    uint32_t colC1 = colSc ? (j->colSwz & 3u) : 1u;
    uint32_t colC2 = colSc ? (j->colSwz & 3u) : 2u;
    uint32_t colC3 = colSc ? (j->colSwz & 3u) : 3u;
    float cBase0 = varColor ? j->v0->attr[cReg].f[colC0] : 0.0f;
    float cBase1 = varColor ? j->v0->attr[cReg].f[colC1] : 0.0f;
    float cBase2 = varColor ? j->v0->attr[cReg].f[colC2] : 0.0f;
    float cBase3 = varColor ? j->v0->attr[cReg].f[colC3] : 0.0f;
    float dc0dx = varColor ? j->dAttrDx[cReg][colC0] : 0.0f, dc1dx = varColor ? j->dAttrDx[cReg][colC1] : 0.0f;
    float dc2dx = varColor ? j->dAttrDx[cReg][colC2] : 0.0f, dc3dx = varColor ? j->dAttrDx[cReg][colC3] : 0.0f;
    float dc0dy = varColor ? j->dAttrDy[cReg][colC0] : 0.0f, dc1dy = varColor ? j->dAttrDy[cReg][colC1] : 0.0f;
    float dc2dy = varColor ? j->dAttrDy[cReg][colC2] : 0.0f, dc3dy = varColor ? j->dAttrDy[cReg][colC3] : 0.0f;
    if (varColor && (j->fastFlags & 0x40u)) { cBase3 = 1.0f; dc3dx = 0.0f; dc3dy = 0.0f; }
    if (varColor && (j->fastFlags & 0x80u)) {
        cBase0 = cBase1 = cBase2 = 1.0f;
        dc0dx = dc1dx = dc2dx = dc0dy = dc1dy = dc2dy = 0.0f;
    }

    /* 16.16 fixed-point texture steps for texel coordinates */
    int32_t duStep = (int32_t)llroundf(dudxTex * 65536.0f);
    int32_t dvStep = (int32_t)llroundf(dvdxTex * 65536.0f);
    int     useLinear = j->texLinear ? 1 : 0;
    if (useLinear && fabsf(dudxTex - 1.0f) < 1e-4f && fabsf(dvdxTex) < 1e-4f &&
        fabsf(dudyTex) < 1e-4f && fabsf(dvdyTex - 1.0f) < 1e-4f) {
        float offU = baseUTex - j->x0;
        float offV = baseVTex - j->y0;
        if (fabsf(offU - roundf(offU)) < 0.01f && fabsf(offV - roundf(offV)) < 0.01f) {
            useLinear = 0; /* 1:1 texel-aligned copy */
        }
    }
    int isAligned1to1 = (!useLinear && !varColor && dvStep == 0 && duStep == 65536 &&
                         (addrU == 3u || addrU == 4u) && (addrV == 3u || addrV == 4u));

    for (int32_t py = bandY0; py < bandY1; py++) {
        float fy = (float)py + 0.5f;
        int32_t lx = minX, rx = maxX;
        if (!j->isRect) {
            float fx0 = (float)minX + 0.5f;
            float w0 = ((fx0 - j->x1) * (j->y2 - j->y1) - (fy - j->y1) * (j->x2 - j->x1)) * j->sign;
            float w1 = ((fx0 - j->x2) * (j->y0 - j->y2) - (fy - j->y2) * (j->x0 - j->x2)) * j->sign;
            float w2 = ((fx0 - j->x0) * (j->y1 - j->y0) - (fy - j->y0) * (j->x1 - j->x0)) * j->sign;
            ClipSpanEdge(w0, j->dw0dx, minX, &lx, &rx);
            ClipSpanEdge(w1, j->dw1dx, minX, &lx, &rx);
            ClipSpanEdge(w2, j->dw2dx, minX, &lx, &rx);
            if (lx >= rx) continue;
        }

        float dx0 = ((float)lx + 0.5f) - j->x0;
        float dy0 = fy - j->y0;
        float uStart = baseUTex + dx0 * dudxTex + dy0 * dudyTex;
        float vStart = baseVTex + dx0 * dvdxTex + dy0 * dvdyTex;
        uint32_t *row = (uint32_t *)(rtBase + (size_t)py * rtPitch);

        if (isAligned1to1) {
            /* 1:1 horizontally aligned scanline fast path (CLAMP & BORDER both hit NEON interior!) */
            int32_t ix = (int32_t)llroundf(uStart * 65536.0f) >> 16;
            int32_t iy = (int32_t)llroundf(vStart * 65536.0f) >> 16;
            if (addrV == 4u && (iy < 0 || iy >= th)) {
                for (int32_t px = lx; px < rx; px++) {
                    ShadeAndStoreRgbaJob(&row[px], j->borderC8[0], j->borderC8[1], j->borderC8[2], j->borderC8[3],
                                         c0, c1, c2, c3, mulOne, isGamma, texScalarSwz, j);
                }
                continue;
            }
            if (iy < 0) iy = 0; else if (iy >= th) iy = th - 1;
            const uint8_t *texRow8 = texBase + (size_t)iy * texPitch;
            const uint32_t *texRow32 = (const uint32_t *)texRow8;

            int32_t px = lx;
            if (ix < 0) {
                int32_t cnt = -ix;
                if (cnt > rx - px) cnt = rx - px;
                if (addrU == 4u) {
                    for (int32_t k = 0; k < cnt; k++) {
                        ShadeAndStoreRgbaJob(&row[px + k], j->borderC8[0], j->borderC8[1], j->borderC8[2], j->borderC8[3],
                                             c0, c1, c2, c3, mulOne, isGamma, texScalarSwz, j);
                    }
                } else {
                    uint32_t edgePx = texFmt8 ? (uint32_t)texRow8[0] : texRow32[0];
                    if (isGamma) {
                        uint32_t gp = ApplyGammaFastPix(edgePx, fastKind, texRgba, texNoAlpha, rtRgba);
                        if (bm == 0u) {
                            for (int32_t k = 0; k < cnt; k++) row[px + k] = gp;
                        } else if (bm == 1u && sa1 == 1u) {
                            BlendSolidPremulSpan(&row[px], cnt, gp);
                        } else {
                            uint32_t gr = rtRgba ? (gp & 0xFFu) : ((gp >> 16) & 0xFFu);
                            uint32_t gg = (gp >> 8) & 0xFFu;
                            uint32_t gb = rtRgba ? ((gp >> 16) & 0xFFu) : (gp & 0xFFu);
                            uint32_t ga = (gp >> 24) & 0xFFu;
                            for (int32_t k = 0; k < cnt; k++) StoreBlendPix32Job(&row[px + k], gr, gg, gb, ga, j);
                        }
                    } else {
                        for (int32_t k = 0; k < cnt; k++) {
                            StoreSampled32Job(&row[px + k], edgePx, c0, c1, c2, c3, mulOne, 0u, texScalarSwz, j);
                        }
                    }
                }
                px += cnt;
                ix += cnt;
            }
            if (px < rx && ix < tw) {
                int32_t n = tw - ix;
                if (n > rx - px) n = rx - px;
                uint32_t *dst = &row[px];
                if (isGamma && !texFmt8) {
                    const uint32_t *src = texRow32 + ix;
                    if (bm == 0u) {
                        for (int32_t k = 0; k < n; k++) dst[k] = ApplyGammaFastPix(src[k], fastKind, texRgba, texNoAlpha, rtRgba);
                    } else if (bm == 1u && sa1 == 1u) {
                        for (int32_t k = 0; k < n; k++) {
                            uint32_t gp = ApplyGammaFastPix(src[k], fastKind, texRgba, texNoAlpha, rtRgba);
                            dst[k] = BlendPremulSWAR32(gp, dst[k]);
                        }
                    } else {
                        for (int32_t k = 0; k < n; k++) {
                            uint32_t gp = ApplyGammaFastPix(src[k], fastKind, texRgba, texNoAlpha, rtRgba);
                            uint32_t gr = rtRgba ? (gp & 0xFFu) : ((gp >> 16) & 0xFFu);
                            uint32_t gg = (gp >> 8) & 0xFFu;
                            uint32_t gb = rtRgba ? ((gp >> 16) & 0xFFu) : (gp & 0xFFu);
                            uint32_t ga = (gp >> 24) & 0xFFu;
                            StoreBlendPix32Job(&dst[k], gr, gg, gb, ga, j);
                        }
                    }
                } else if (!isMad && !texFmt8 && mulOne && !texScalarSwz && alphaMode <= 1u && texRgba == rtRgba) {
                    const uint32_t *src = texRow32 + ix;
                    if (bm == 0u && !forceA1 && !texNoAlpha) {
                        memcpy(dst, src, (size_t)n * 4u);
                    } else if (bm == 0u || ((bm == 1u || bm == 2u) && sa1 == 1u && (forceA1 || texNoAlpha))) {
                        CopyAlpha1Span(dst, src, n);
                    } else if (bm == 1u && sa1 == 1u) {
                        BlendPremulSpan(dst, src, n, 0);
                    } else if (bm == 2u) {
                        BlendStraightSpan(dst, src, n, 0, (forceA1 || texNoAlpha) ? 1 : 0, sa1, j);
                    } else {
                        for (int32_t k = 0; k < n; k++) {
                            StoreSampled32Job(&dst[k], src[k], c0, c1, c2, c3, 1, 0u, 0u, j);
                        }
                    }
                } else if (!isMad && !texFmt8 && mulOne && !texScalarSwz && alphaMode <= 1u && texRgba != rtRgba) {
                    const uint32_t *src = texRow32 + ix;
                    if (bm == 0u) {
                        CopySwapRbSpan(dst, src, n, (forceA1 || texNoAlpha) ? 1 : 0);
                    } else if ((bm == 1u || bm == 2u) && sa1 == 1u && (forceA1 || texNoAlpha)) {
                        CopySwapRbSpan(dst, src, n, 1);
                    } else if (bm == 1u && sa1 == 1u) {
                        BlendPremulSpan(dst, src, n, 1);
                    } else if (bm == 2u) {
                        BlendStraightSpan(dst, src, n, 1, (forceA1 || texNoAlpha) ? 1 : 0, sa1, j);
                    } else {
                        for (int32_t k = 0; k < n; k++) {
                            StoreSampled32Job(&dst[k], src[k], c0, c1, c2, c3, 1, 0u, 0u, j);
                        }
                    }
                } else if (!isMad && swzWwww && bm == 1u && sa1 == 1u && alphaMode <= 1u && texFmt8 != 2u) {
                    if (texFmt8 == 1u) {
                        const uint8_t *src8 = texRow8 + ix;
                        if (forceA1) {
                            BlendSolidPremulSpan(dst, n, cPacked);
                        } else {
                            BlendMaskA8PremulSpan(dst, src8, n, c0, c1, c2, c3, cPacked, c64, rtRgba);
                        }
                    } else {
                        const uint32_t *src = texRow32 + ix;
                        for (int32_t k = 0; k < n; k++) {
                            uint32_t ta = (forceA1 || texNoAlpha) ? 255u : (src[k] >> 24);
                            if (ta == 0u) continue;
                            uint32_t s = (ta == 255u) ? cPacked : MulChanByteSWAR32(c64, ta);
                            dst[k] = BlendPremulSWAR32(s, dst[k]);
                        }
                    }
                } else if (!isMad && texScalarSwz && j->texSwz == 0u && texFmt8 == 2u && bm == 1u && sa1 == 1u && alphaMode == 0u) {
                    /* R8_UNORM glyph/opacity mask with .xxxx swizzle -> same NEON mask kernel! */
                    BlendMaskA8PremulSpan(dst, texRow8 + ix, n, c0, c1, c2, c3, cPacked, c64, rtRgba);
                } else if (!isMad && !texFmt8 && !mulOne && !texScalarSwz && alphaMode <= 1u && bm == 0u) {
                    BlendTintOpaqueSpan(dst, texRow32 + ix, n, c0, c1, c2, c3,
                                        (texRgba != rtRgba), (forceA1 || texNoAlpha) ? 1u : 0u, rtRgba, j);
                } else if (!isMad && !texFmt8 && !mulOne && !texScalarSwz && alphaMode <= 1u && bm == 1u && sa1 == 1u) {
                    BlendTintPremulSpan(dst, texRow32 + ix, n, c0, c1, c2, c3,
                                        (texRgba != rtRgba), (forceA1 || texNoAlpha) ? 1u : 0u, texRgba, rtRgba, j);
                } else if (!isMad && !texFmt8 && !mulOne && !texScalarSwz && alphaMode <= 1u && bm == 2u) {
                    BlendTintStraightSpan(dst, texRow32 + ix, n, c0, c1, c2, c3,
                                          (texRgba != rtRgba), (forceA1 || texNoAlpha) ? 1u : 0u, rtRgba, sa1, j);
                } else if (isMad && !texFmt8 && !texScalarSwz && alphaMode <= 1u && (bm == 0u || (bm == 1u && sa1 == 1u))) {
                    BlendMadSpan(dst, texRow32 + ix, n, (texRgba != rtRgba),
                                 (forceA1 || texNoAlpha) ? 1u : 0u, rtRgba, bm, j);
                } else if (texFmt8) {
                    const uint8_t *src8 = texRow8 + ix;
                    for (int32_t k = 0; k < n; k++) {
                        StoreSampled32Job(&dst[k], (uint32_t)src8[k], c0, c1, c2, c3, mulOne, 0u, texScalarSwz, j);
                    }
                } else {
                    const uint32_t *src = texRow32 + ix;
                    for (int32_t k = 0; k < n; k++) {
                        StoreSampled32Job(&dst[k], src[k], c0, c1, c2, c3, mulOne, 0u, texScalarSwz, j);
                    }
                }
                px += n;
            }
            if (px < rx) {
                if (addrU == 4u) {
                    for (; px < rx; px++) {
                        ShadeAndStoreRgbaJob(&row[px], j->borderC8[0], j->borderC8[1], j->borderC8[2], j->borderC8[3],
                                             c0, c1, c2, c3, mulOne, isGamma, texScalarSwz, j);
                    }
                } else {
                    uint32_t edgePx = texFmt8 ? (uint32_t)texRow8[tw - 1] : texRow32[tw - 1];
                    if (isGamma) {
                        uint32_t gp = ApplyGammaFastPix(edgePx, fastKind, texRgba, texNoAlpha, rtRgba);
                        if (bm == 0u) {
                            for (; px < rx; px++) row[px] = gp;
                        } else if (bm == 1u && sa1 == 1u) {
                            BlendSolidPremulSpan(&row[px], rx - px, gp);
                        } else {
                            uint32_t gr = rtRgba ? (gp & 0xFFu) : ((gp >> 16) & 0xFFu);
                            uint32_t gg = (gp >> 8) & 0xFFu;
                            uint32_t gb = rtRgba ? ((gp >> 16) & 0xFFu) : (gp & 0xFFu);
                            uint32_t ga = (gp >> 24) & 0xFFu;
                            for (; px < rx; px++) StoreBlendPix32Job(&row[px], gr, gg, gb, ga, j);
                        }
                    } else {
                        for (; px < rx; px++) {
                            StoreSampled32Job(&row[px], edgePx, c0, c1, c2, c3, mulOne, 0u, texScalarSwz, j);
                        }
                    }
                }
            }
        } else if (!useLinear) {
            /* Nearest-texel path (arbitrary orientation/scale, all address modes, optional per-vertex color) */
            int32_t fx = (int32_t)llroundf(uStart * 65536.0f);
            int32_t fyFixed = (int32_t)llroundf(vStart * 65536.0f);
            float vc0 = cBase0 + dx0 * dc0dx + dy0 * dc0dy;
            float vc1 = cBase1 + dx0 * dc1dx + dy0 * dc1dy;
            float vc2 = cBase2 + dx0 * dc2dx + dy0 * dc2dy;
            float vc3 = cBase3 + dx0 * dc3dx + dy0 * dc3dy;
            for (int32_t px = lx; px < rx; px++, fx += duStep, fyFixed += dvStep) {
                uint32_t lc0 = c0, lc1 = c1, lc2 = c2, lc3 = c3;
                if (varColor) {
                    lc0 = (uint32_t)(Clamp01(vc0) * 255.0f + 0.5f);
                    lc1 = (uint32_t)(Clamp01(vc1) * 255.0f + 0.5f);
                    lc2 = (uint32_t)(Clamp01(vc2) * 255.0f + 0.5f);
                    lc3 = (uint32_t)(Clamp01(vc3) * 255.0f + 0.5f);
                    vc0 += dc0dx; vc1 += dc1dx; vc2 += dc2dx; vc3 += dc3dx;
                }
                int32_t ix = fx >> 16;
                int32_t iy = fyFixed >> 16;
                if ((addrU == 4u && (fx < 0 || fx > (tw << 16))) ||
                    (addrV == 4u && (fyFixed < 0 || fyFixed > (th << 16)))) {
                    ShadeAndStoreRgbaJob(&row[px], j->borderC8[0], j->borderC8[1], j->borderC8[2], j->borderC8[3],
                                         lc0, lc1, lc2, lc3, mulOne, isGamma, texScalarSwz, j);
                    continue;
                }
                ix = ApplyAddressModeFast(ix, tw, addrU);
                iy = ApplyAddressModeFast(iy, th, addrV);
                const uint8_t *tRow = texBase + (size_t)iy * texPitch;
                uint32_t tpx = texFmt8 ? (uint32_t)tRow[ix] : ((const uint32_t *)tRow)[ix];
                if (isGamma && !texFmt8) {
                    uint32_t gp = ApplyGammaFastPix(tpx, fastKind, texRgba, texNoAlpha, rtRgba);
                    if (bm == 0u) row[px] = gp;
                    else if (bm == 1u && sa1 == 1u) row[px] = BlendPremulSWAR32(gp, row[px]);
                    else {
                        uint32_t gr = rtRgba ? (gp & 0xFFu) : ((gp >> 16) & 0xFFu);
                        uint32_t gg = (gp >> 8) & 0xFFu;
                        uint32_t gb = rtRgba ? ((gp >> 16) & 0xFFu) : (gp & 0xFFu);
                        uint32_t ga = (gp >> 24) & 0xFFu;
                        StoreBlendPix32Job(&row[px], gr, gg, gb, ga, j);
                    }
                } else {
                    StoreSampled32Job(&row[px], tpx, lc0, lc1, lc2, lc3, mulOne, 0u, texScalarSwz, j);
                }
            }
        } else if (dvStep == 0 && !texFmt8) {
            /* ARM64 NEON Horizontal-Axis Bilinear Scanline Path (HiDPI scaling) */
            int32_t fx = (int32_t)llroundf((uStart - 0.5f) * 65536.0f);
            int32_t fyFixed = (int32_t)llroundf((vStart - 0.5f) * 65536.0f);
            int32_t fyTex = fyFixed + 32768;
            if (addrV == 4u && (fyTex < 0 || fyTex > (th << 16))) {
                float vc0 = cBase0 + dx0 * dc0dx + dy0 * dc0dy;
                float vc1 = cBase1 + dx0 * dc1dx + dy0 * dc1dy;
                float vc2 = cBase2 + dx0 * dc2dx + dy0 * dc2dy;
                float vc3 = cBase3 + dx0 * dc3dx + dy0 * dc3dy;
                for (int32_t px = lx; px < rx; px++) {
                    uint32_t lc0 = c0, lc1 = c1, lc2 = c2, lc3 = c3;
                    if (varColor) {
                        lc0 = (uint32_t)(Clamp01(vc0) * 255.0f + 0.5f);
                        lc1 = (uint32_t)(Clamp01(vc1) * 255.0f + 0.5f);
                        lc2 = (uint32_t)(Clamp01(vc2) * 255.0f + 0.5f);
                        lc3 = (uint32_t)(Clamp01(vc3) * 255.0f + 0.5f);
                        vc0 += dc0dx; vc1 += dc1dx; vc2 += dc2dx; vc3 += dc3dx;
                    }
                    ShadeAndStoreRgbaJob(&row[px], j->borderC8[0], j->borderC8[1], j->borderC8[2], j->borderC8[3],
                                         lc0, lc1, lc2, lc3, mulOne, isGamma, texScalarSwz, j);
                }
                continue;
            }
            int32_t y0 = fyFixed >> 16;
            uint32_t wy = (uint32_t)((fyFixed >> 8) & 0xFFu);
            uint32_t iwy = 256u - wy;
            int32_t iy0 = ApplyAddressModeFast(y0, th, addrV);
            int32_t iy1 = ApplyAddressModeFast(y0 + 1, th, addrV);
            const uint32_t *tr0 = (const uint32_t *)(texBase + (size_t)iy0 * texPitch);
            const uint32_t *tr1 = (const uint32_t *)(texBase + (size_t)iy1 * texPitch);
            int directPx = (mulOne && !isGamma && !isMad && !texScalarSwz && !varColor &&
                            alphaMode == 0u && !texNoAlpha && texRgba == rtRgba &&
                            (bm == 0u || (bm == 1u && sa1 == 1u)));
            float vc0 = cBase0 + dx0 * dc0dx + dy0 * dc0dy;
            float vc1 = cBase1 + dx0 * dc1dx + dy0 * dc1dy;
            float vc2 = cBase2 + dx0 * dc2dx + dy0 * dc2dy;
            float vc3 = cBase3 + dx0 * dc3dx + dy0 * dc3dy;
            for (int32_t px = lx; px < rx; px++, fx += duStep) {
#if defined(__aarch64__) && defined(__ARM_NEON)
                if (directPx && duStep > 0 && px + 4 <= rx) {
                    int32_t x0v = fx >> 16;
                    int32_t x3v = (fx + duStep * 3) >> 16;
                    if (x0v >= 0 && x3v + 1 < tw) {
                        if ((px & 15) == 0 && x3v + 16 < tw) {
                            __builtin_prefetch(tr0 + x3v + 16, 0, 1);
                            __builtin_prefetch(tr1 + x3v + 16, 0, 1);
                        }
                        BilinearSpan4Neon32(&row[px], tr0, tr1, fx, duStep, wy, bm);
                        px += 3;
                        fx += duStep * 3;
                        continue;
                    }
                }
#endif
                uint32_t lc0 = c0, lc1 = c1, lc2 = c2, lc3 = c3;
                if (varColor) {
                    lc0 = (uint32_t)(Clamp01(vc0) * 255.0f + 0.5f);
                    lc1 = (uint32_t)(Clamp01(vc1) * 255.0f + 0.5f);
                    lc2 = (uint32_t)(Clamp01(vc2) * 255.0f + 0.5f);
                    lc3 = (uint32_t)(Clamp01(vc3) * 255.0f + 0.5f);
                    vc0 += dc0dx; vc1 += dc1dx; vc2 += dc2dx; vc3 += dc3dx;
                }
                int32_t x0 = fx >> 16;
                uint32_t wx = (uint32_t)((fx >> 8) & 0xFFu);
                if ((uint32_t)x0 < (uint32_t)(tw - 1)) {
#if defined(__aarch64__) && defined(__ARM_NEON)
                    if ((px & 15) == 0 && x0 + 16 < tw) {
                        __builtin_prefetch(tr0 + x0 + 16, 0, 1);
                        __builtin_prefetch(tr1 + x0 + 16, 0, 1);
                    }
                    uint32_t bpx = BilinearSampleNeon32(tr0, tr1, x0, wx, wy);
                    if (directPx) {
                        if (bm == 0u) row[px] = bpx;
                        else row[px] = BlendPremulSWAR32(bpx, row[px]);
                    } else {
                        StoreSampled32Job(&row[px], bpx, lc0, lc1, lc2, lc3, mulOne, isGamma, texScalarSwz, j);
                    }
                    continue;
#else
                    uint32_t p00 = tr0[x0], p10 = tr0[x0 + 1], p01 = tr1[x0], p11 = tr1[x0 + 1];
                    uint32_t tr, tg, tb, ta;
                    if (p00 == p10 && p00 == p01 && p00 == p11) {
                        tr = texRgba ? (p00 & 0xFFu) : ((p00 >> 16) & 0xFFu);
                        tg = (p00 >> 8) & 0xFFu;
                        tb = texRgba ? ((p00 >> 16) & 0xFFu) : (p00 & 0xFFu);
                        ta = texNoAlpha ? 255u : ((p00 >> 24) & 0xFFu);
                    } else {
                        uint32_t iwx = 256u - wx;
                        uint32_t w00 = iwx * iwy, w10 = wx * iwy, w01 = iwx * wy, w11 = wx * wy;
                        if (texRgba) {
                            tr = (( p00        & 0xFFu) * w00 + ( p10        & 0xFFu) * w10 + ( p01        & 0xFFu) * w01 + ( p11        & 0xFFu) * w11 + 32768u) >> 16;
                            tb = (((p00 >> 16) & 0xFFu) * w00 + ((p10 >> 16) & 0xFFu) * w10 + ((p01 >> 16) & 0xFFu) * w01 + ((p11 >> 16) & 0xFFu) * w11 + 32768u) >> 16;
                        } else {
                            tr = (((p00 >> 16) & 0xFFu) * w00 + ((p10 >> 16) & 0xFFu) * w10 + ((p01 >> 16) & 0xFFu) * w01 + ((p11 >> 16) & 0xFFu) * w11 + 32768u) >> 16;
                            tb = (( p00        & 0xFFu) * w00 + ( p10        & 0xFFu) * w10 + ( p01        & 0xFFu) * w01 + ( p11        & 0xFFu) * w11 + 32768u) >> 16;
                        }
                        tg = (((p00 >> 8)  & 0xFFu) * w00 + ((p10 >> 8)  & 0xFFu) * w10 + ((p01 >> 8)  & 0xFFu) * w01 + ((p11 >> 8)  & 0xFFu) * w11 + 32768u) >> 16;
                        ta = texNoAlpha ? 255u :
                             ((((p00 >> 24) & 0xFFu) * w00 + ((p10 >> 24) & 0xFFu) * w10 + ((p01 >> 24) & 0xFFu) * w01 + ((p11 >> 24) & 0xFFu) * w11 + 32768u) >> 16);
                    }
                    (void)directPx;
                    ShadeAndStoreRgbaJob(&row[px], tr, tg, tb, ta, lc0, lc1, lc2, lc3, mulOne, isGamma, texScalarSwz, j);
                    continue;
#endif
                }
                int32_t fxTex = fx + 32768;
                if (addrU == 4u && (fxTex < 0 || fxTex > (tw << 16))) {
                    ShadeAndStoreRgbaJob(&row[px], j->borderC8[0], j->borderC8[1], j->borderC8[2], j->borderC8[3],
                                         lc0, lc1, lc2, lc3, mulOne, isGamma, texScalarSwz, j);
                    continue;
                }
                int32_t ix0 = ApplyAddressModeFast(x0, tw, addrU);
                int32_t ix1 = ApplyAddressModeFast(x0 + 1, tw, addrU);
                uint32_t p00 = tr0[ix0], p10 = tr0[ix1], p01 = tr1[ix0], p11 = tr1[ix1];
                uint32_t tr, tg, tb, ta;
                if (p00 == p10 && p00 == p01 && p00 == p11) {
                    tr = texRgba ? (p00 & 0xFFu) : ((p00 >> 16) & 0xFFu);
                    tg = (p00 >> 8) & 0xFFu;
                    tb = texRgba ? ((p00 >> 16) & 0xFFu) : (p00 & 0xFFu);
                    ta = texNoAlpha ? 255u : ((p00 >> 24) & 0xFFu);
                } else {
                    uint32_t iwx = 256u - wx;
                    uint32_t w00 = iwx * iwy, w10 = wx * iwy, w01 = iwx * wy, w11 = wx * wy;
                    if (texRgba) {
                        tr = (( p00        & 0xFFu) * w00 + ( p10        & 0xFFu) * w10 + ( p01        & 0xFFu) * w01 + ( p11        & 0xFFu) * w11 + 32768u) >> 16;
                        tb = (((p00 >> 16) & 0xFFu) * w00 + ((p10 >> 16) & 0xFFu) * w10 + ((p01 >> 16) & 0xFFu) * w01 + ((p11 >> 16) & 0xFFu) * w11 + 32768u) >> 16;
                    } else {
                        tr = (((p00 >> 16) & 0xFFu) * w00 + ((p10 >> 16) & 0xFFu) * w10 + ((p01 >> 16) & 0xFFu) * w01 + ((p11 >> 16) & 0xFFu) * w11 + 32768u) >> 16;
                        tb = (( p00        & 0xFFu) * w00 + ( p10        & 0xFFu) * w10 + ( p01        & 0xFFu) * w01 + ( p11        & 0xFFu) * w11 + 32768u) >> 16;
                    }
                    tg = (((p00 >> 8)  & 0xFFu) * w00 + ((p10 >> 8)  & 0xFFu) * w10 + ((p01 >> 8)  & 0xFFu) * w01 + ((p11 >> 8)  & 0xFFu) * w11 + 32768u) >> 16;
                    ta = texNoAlpha ? 255u :
                         ((((p00 >> 24) & 0xFFu) * w00 + ((p10 >> 24) & 0xFFu) * w10 + ((p01 >> 24) & 0xFFu) * w01 + ((p11 >> 24) & 0xFFu) * w11 + 32768u) >> 16);
                }
                ShadeAndStoreRgbaJob(&row[px], tr, tg, tb, ta, lc0, lc1, lc2, lc3, mulOne, isGamma, texScalarSwz, j);
            }
        } else {
            /* General fixed-point bilinear path (rotated/skewed, 8bpp masks, all address modes) */
            int32_t fx = (int32_t)llroundf((uStart - 0.5f) * 65536.0f);
            int32_t fyFixed = (int32_t)llroundf((vStart - 0.5f) * 65536.0f);
            float vc0 = cBase0 + dx0 * dc0dx + dy0 * dc0dy;
            float vc1 = cBase1 + dx0 * dc1dx + dy0 * dc1dy;
            float vc2 = cBase2 + dx0 * dc2dx + dy0 * dc2dy;
            float vc3 = cBase3 + dx0 * dc3dx + dy0 * dc3dy;
            for (int32_t px = lx; px < rx; px++, fx += duStep, fyFixed += dvStep) {
                uint32_t lc0 = c0, lc1 = c1, lc2 = c2, lc3 = c3;
                if (varColor) {
                    lc0 = (uint32_t)(Clamp01(vc0) * 255.0f + 0.5f);
                    lc1 = (uint32_t)(Clamp01(vc1) * 255.0f + 0.5f);
                    lc2 = (uint32_t)(Clamp01(vc2) * 255.0f + 0.5f);
                    lc3 = (uint32_t)(Clamp01(vc3) * 255.0f + 0.5f);
                    vc0 += dc0dx; vc1 += dc1dx; vc2 += dc2dx; vc3 += dc3dx;
                }
                int32_t fxTex = fx + 32768;
                int32_t fyTex = fyFixed + 32768;
                if ((addrU == 4u && (fxTex < 0 || fxTex > (tw << 16))) ||
                    (addrV == 4u && (fyTex < 0 || fyTex > (th << 16)))) {
                    ShadeAndStoreRgbaJob(&row[px], j->borderC8[0], j->borderC8[1], j->borderC8[2], j->borderC8[3],
                                         lc0, lc1, lc2, lc3, mulOne, isGamma, texScalarSwz, j);
                    continue;
                }
                int32_t x0 = fx >> 16;
                int32_t y0 = fyFixed >> 16;
                uint32_t wx = (uint32_t)((fx >> 8) & 0xFFu);
                uint32_t wy = (uint32_t)((fyFixed >> 8) & 0xFFu);
                int32_t ix0 = ApplyAddressModeFast(x0, tw, addrU);
                int32_t ix1 = ApplyAddressModeFast(x0 + 1, tw, addrU);
                int32_t iy0 = ApplyAddressModeFast(y0, th, addrV);
                int32_t iy1 = ApplyAddressModeFast(y0 + 1, th, addrV);

                uint32_t tr, tg, tb, ta;
                if (texFmt8) {
                    const uint8_t *r0 = texBase + (size_t)iy0 * texPitch;
                    const uint8_t *r1 = texBase + (size_t)iy1 * texPitch;
                    uint32_t iwx = 256u - wx, iwy = 256u - wy;
                    uint32_t v8 = (r0[ix0] * (iwx * iwy) + r0[ix1] * (wx * iwy) +
                                   r1[ix0] * (iwx * wy)  + r1[ix1] * (wx * wy) + 32768u) >> 16;
                    if (texFmt8 == 1u) {
                        tr = 0u; tg = 0u; tb = 0u; ta = v8;
                    } else {
                        tr = v8; tg = 0u; tb = 0u; ta = 255u;
                    }
                } else {
                    const uint32_t *tr0 = (const uint32_t *)(texBase + (size_t)iy0 * texPitch);
                    const uint32_t *tr1 = (const uint32_t *)(texBase + (size_t)iy1 * texPitch);
                    uint32_t p00 = tr0[ix0], p10 = tr0[ix1], p01 = tr1[ix0], p11 = tr1[ix1];
                    if (p00 == p10 && p00 == p01 && p00 == p11) {
                        tr = texRgba ? (p00 & 0xFFu) : ((p00 >> 16) & 0xFFu);
                        tg = (p00 >> 8) & 0xFFu;
                        tb = texRgba ? ((p00 >> 16) & 0xFFu) : (p00 & 0xFFu);
                        ta = texNoAlpha ? 255u : ((p00 >> 24) & 0xFFu);
                    } else {
                        uint32_t iwx = 256u - wx, iwy = 256u - wy;
                        uint32_t w00 = iwx * iwy, w10 = wx * iwy, w01 = iwx * wy, w11 = wx * wy;
                        if (texRgba) {
                            tr = (( p00        & 0xFFu) * w00 + ( p10        & 0xFFu) * w10 + ( p01        & 0xFFu) * w01 + ( p11        & 0xFFu) * w11 + 32768u) >> 16;
                            tb = (((p00 >> 16) & 0xFFu) * w00 + ((p10 >> 16) & 0xFFu) * w10 + ((p01 >> 16) & 0xFFu) * w01 + ((p11 >> 16) & 0xFFu) * w11 + 32768u) >> 16;
                        } else {
                            tr = (((p00 >> 16) & 0xFFu) * w00 + ((p10 >> 16) & 0xFFu) * w10 + ((p01 >> 16) & 0xFFu) * w01 + ((p11 >> 16) & 0xFFu) * w11 + 32768u) >> 16;
                            tb = (( p00        & 0xFFu) * w00 + ( p10        & 0xFFu) * w10 + ( p01        & 0xFFu) * w01 + ( p11        & 0xFFu) * w11 + 32768u) >> 16;
                        }
                        tg = (((p00 >> 8)  & 0xFFu) * w00 + ((p10 >> 8)  & 0xFFu) * w10 + ((p01 >> 8)  & 0xFFu) * w01 + ((p11 >> 8)  & 0xFFu) * w11 + 32768u) >> 16;
                        ta = texNoAlpha ? 255u :
                             ((((p00 >> 24) & 0xFFu) * w00 + ((p10 >> 24) & 0xFFu) * w10 + ((p01 >> 24) & 0xFFu) * w01 + ((p11 >> 24) & 0xFFu) * w11 + 32768u) >> 16);
                    }
                }
                ShadeAndStoreRgbaJob(&row[px], tr, tg, tb, ta, lc0, lc1, lc2, lc3, mulOne, isGamma, texScalarSwz, j);
            }
        }
    }
}

static inline void EnsureScalarPsVmInit(
    SM4_VM *psVm, int *inited, const HTN11_DEVICE *dev,
    const HTN11_SHADER *ps, const TRI_JOB *j, uint32_t nAttrs)
{
    if (*inited) return;
    *inited = 1;
    InitVmBindings(psVm, dev, ps);
    for (uint32_t a = 0u; a < nAttrs; a++) {
        if (a == ps->IsFrontFaceReg) {
            psVm->in[a].u[0] = j->isFront ? 0xFFFFFFFFu : 0u;
        } else if (ps->InterpMode[a] == 1u) {
            psVm->in[a] = j->v0->attr[a];
        }
    }
}

static HTN11_NOINLINE void RasterizeTriangleIRBand(
    const TRI_JOB *j, int32_t bandY0, int32_t bandY1, HTN11_BAND_SCRATCH *scratch)
{
    const HTN11_DEVICE *dev = j->dev;
    const HTN11_SHADER *ps  = dev->BoundPs;
    uint32_t nAttrs         = j->nAttrs;
    int32_t  minX           = j->clipX0;
    int32_t  maxX           = j->clipX1;

    SM4_VM *psVm     = &scratch->u.ir.psVm;
    int psVmInited   = 0;
    uint8_t *rtBase  = j->rtBase  ? j->rtBase  : (uint8_t *)j->rt->CpuPtr;
    uint32_t rtPitch = j->rtPitch ? j->rtPitch : j->rt->RowPitch;
#if defined(__aarch64__) && defined(__ARM_NEON)
    SM4_VM4 *vm4 = &scratch->u.ir.vm4;
    int useVm4 = (j->isAffine2D && (ps->IsBranchless || ps->JitCode != NULL)) ? 1 : 0;
    typedef void (*PFN_HTN11_JIT_PS4)(SM4_VM4 *vm);
    PFN_HTN11_JIT_PS4 jitFn = NULL;
    const float32x4_t vZero4  = vdupq_n_f32(0.0f);
    const float32x4_t vOne4   = vdupq_n_f32(1.0f);
    const uint32x4_t  vZeroU4 = vdupq_n_u32(0u);
    if (useVm4) {
        InitVm4Bindings(vm4, dev, ps);
#ifdef _WIN32
        if (ps->JitCode) {
            int cbOk = 1;
            for (uint32_t s = 0u; s < 14u; s++) {
                if (ps->JitMaxCbIdx[s] > 0u &&
                    (!vm4->cbPtr[s] || vm4->cbMaxVec[s] < ps->JitMaxCbIdx[s])) {
                    cbOk = 0;
                    break;
                }
            }
            if (cbOk) jitFn = (PFN_HTN11_JIT_PS4)ps->JitCode;
        }
#endif
        if (!jitFn && !ps->IsBranchless) useVm4 = 0;
    }
    if (useVm4) {
        vm4->discardMask = vZeroU4;
        vm4->out[1][0] = vZero4; vm4->out[1][1] = vZero4; vm4->out[1][2] = vZero4; vm4->out[1][3] = vOne4;
        for (uint32_t a = 0; a < nAttrs; a++) {
            if (a == ps->IsFrontFaceReg) {
                uint32x4_t ff = vdupq_n_u32(j->isFront ? 0xFFFFFFFFu : 0u);
                vm4->in[a][0] = vreinterpretq_f32_u32(ff);
                vm4->in[a][1] = vZero4; vm4->in[a][2] = vZero4; vm4->in[a][3] = vZero4;
            } else if (ps->InterpMode[a] == 1u) {
                vm4->in[a][0] = vdupq_n_f32(j->v0->attr[a].f[0]);
                vm4->in[a][1] = vdupq_n_f32(j->v0->attr[a].f[1]);
                vm4->in[a][2] = vdupq_n_f32(j->v0->attr[a].f[2]);
                vm4->in[a][3] = vdupq_n_f32(j->v0->attr[a].f[3]);
            }
        }
    }
#endif

    /* Build compact active-interpolated-attribute list outside the pixel loop */
    uint32_t activeAttrs[HTN11_MAX_REGS];
    uint32_t nActive = 0u;
    int hasPosReg = (ps->PosReg < nAttrs);
    for (uint32_t a = 0; a < nAttrs; a++) {
        if (a != ps->IsFrontFaceReg && ps->InterpMode[a] != 1u && a != ps->PosReg) {
            activeAttrs[nActive++] = a;
        }
    }

    float (*curAttr)[4] = scratch->u.ir.curAttr;
#if defined(__aarch64__) && defined(__ARM_NEON)
    float32x4_t (*vAttr)[4]  = scratch->u.ir.vAttr;
    float32x4_t (*vStep4)[4] = scratch->u.ir.vStep4;
#endif

    for (int32_t py = bandY0; py < bandY1; py++) {
        float fy = (float)py + 0.5f;
        int32_t lx = minX, rx = maxX;
        float w0 = 0.0f, w1 = 0.0f, w2 = 0.0f;
        if (!j->isRect) {
            float fx0 = (float)minX + 0.5f;
            w0 = ((fx0 - j->x1) * (j->y2 - j->y1) - (fy - j->y1) * (j->x2 - j->x1)) * j->sign;
            w1 = ((fx0 - j->x2) * (j->y0 - j->y2) - (fy - j->y2) * (j->x0 - j->x2)) * j->sign;
            w2 = ((fx0 - j->x0) * (j->y1 - j->y0) - (fy - j->y0) * (j->x1 - j->x0)) * j->sign;
            ClipSpanEdge(w0, j->dw0dx, minX, &lx, &rx);
            ClipSpanEdge(w1, j->dw1dx, minX, &lx, &rx);
            ClipSpanEdge(w2, j->dw2dx, minX, &lx, &rx);
            if (lx >= rx) continue;
            if (!j->isAffine2D) {
                float stepLx = (float)(lx - minX);
                w0 += stepLx * j->dw0dx;
                w1 += stepLx * j->dw1dx;
                w2 += stepLx * j->dw2dx;
            }
        }

        if (j->isAffine2D) {
            float dx0 = ((float)lx + 0.5f) - j->x0;
            float dy0 = fy - j->y0;
            for (uint32_t ai = 0; ai < nActive; ai++) {
                uint32_t a = activeAttrs[ai];
                curAttr[a][0] = j->v0->attr[a].f[0] + dx0 * j->dAttrDx[a][0] + dy0 * j->dAttrDy[a][0];
                curAttr[a][1] = j->v0->attr[a].f[1] + dx0 * j->dAttrDx[a][1] + dy0 * j->dAttrDy[a][1];
                curAttr[a][2] = j->v0->attr[a].f[2] + dx0 * j->dAttrDx[a][2] + dy0 * j->dAttrDy[a][2];
                curAttr[a][3] = j->v0->attr[a].f[3] + dx0 * j->dAttrDx[a][3] + dy0 * j->dAttrDy[a][3];
            }
            int32_t px = lx;
#if defined(__aarch64__) && defined(__ARM_NEON)
            if (useVm4 && (rx - lx) >= 4) {
                const float32x4_t vLane03 = { 0.0f, 1.0f, 2.0f, 3.0f };
                const float32x4_t vPxOff  = { 0.5f, 1.5f, 2.5f, 3.5f };
                const float32x4_t vFy4    = vdupq_n_f32(fy);
                const float32x4_t vSz4    = vdupq_n_f32(j->v0->sz);
                const float32x4_t vInvW4  = vdupq_n_f32(j->v0->invW);
                for (uint32_t ai = 0; ai < nActive; ai++) {
                    uint32_t a = activeAttrs[ai];
                    for (int k = 0; k < 4; k++) {
                        float step = j->dAttrDx[a][k];
                        vAttr[a][k]  = vfmaq_n_f32(vdupq_n_f32(curAttr[a][k]), vLane03, step);
                        vStep4[a][k] = vdupq_n_f32(step * 4.0f);
                    }
                }
                int psHasDiscard = ((ps->JitFlags & 2u) != 0u);
                int psHasOut1    = (ps->MaxOutReg > 1u);
                for (; px + 4 <= rx; px += 4) {
                    if (hasPosReg) {
                        uint32_t pr = ps->PosReg;
                        vm4->in[pr][0] = vaddq_f32(vdupq_n_f32((float)px), vPxOff);
                        vm4->in[pr][1] = vFy4;
                        vm4->in[pr][2] = vSz4;
                        vm4->in[pr][3] = vInvW4;
                    }
                    for (uint32_t ai = 0; ai < nActive; ai++) {
                        uint32_t a = activeAttrs[ai];
                        vm4->in[a][0] = vAttr[a][0]; vAttr[a][0] = vaddq_f32(vAttr[a][0], vStep4[a][0]);
                        vm4->in[a][1] = vAttr[a][1]; vAttr[a][1] = vaddq_f32(vAttr[a][1], vStep4[a][1]);
                        vm4->in[a][2] = vAttr[a][2]; vAttr[a][2] = vaddq_f32(vAttr[a][2], vStep4[a][2]);
                        vm4->in[a][3] = vAttr[a][3]; vAttr[a][3] = vaddq_f32(vAttr[a][3], vStep4[a][3]);
                    }
                    if (psHasDiscard) vm4->discardMask = vZeroU4;
                    vm4->out[0][0] = vZero4; vm4->out[0][1] = vZero4; vm4->out[0][2] = vZero4; vm4->out[0][3] = vOne4;
                    if (psHasOut1) {
                        vm4->out[1][0] = vZero4; vm4->out[1][1] = vZero4; vm4->out[1][2] = vZero4; vm4->out[1][3] = vOne4;
                    }
                    if (jitFn) jitFn(vm4);
                    else       ExecuteShader4(vm4);
                    WriteRtPixels4Sub(j->rt, j->rtMip, j->rtSlice, rtBase, rtPitch, j->rtFmt,
                                      px, py, vm4->out[0], vm4->out[1], vm4->discardMask,
                                      dev->pBlendState, dev->BlendFactor);
                }
                if (px < rx) {
                    float adv = (float)(px - lx);
                    for (uint32_t ai = 0; ai < nActive; ai++) {
                        uint32_t a = activeAttrs[ai];
                        curAttr[a][0] += adv * j->dAttrDx[a][0];
                        curAttr[a][1] += adv * j->dAttrDx[a][1];
                        curAttr[a][2] += adv * j->dAttrDx[a][2];
                        curAttr[a][3] += adv * j->dAttrDx[a][3];
                    }
                }
            }
#endif
            if (px < rx) EnsureScalarPsVmInit(psVm, &psVmInited, dev, ps, j, nAttrs);
            for (; px < rx; px++) {
                psVm->discarded = 0;
                if (hasPosReg) {
                    uint32_t pr = ps->PosReg;
                    psVm->in[pr].f[0] = (float)px + 0.5f;
                    psVm->in[pr].f[1] = fy;
                    psVm->in[pr].f[2] = j->v0->sz;
                    psVm->in[pr].f[3] = j->v0->invW;
                }
                for (uint32_t ai = 0; ai < nActive; ai++) {
                    uint32_t a = activeAttrs[ai];
                    psVm->in[a].f[0] = curAttr[a][0]; curAttr[a][0] += j->dAttrDx[a][0];
                    psVm->in[a].f[1] = curAttr[a][1]; curAttr[a][1] += j->dAttrDx[a][1];
                    psVm->in[a].f[2] = curAttr[a][2]; curAttr[a][2] += j->dAttrDx[a][2];
                    psVm->in[a].f[3] = curAttr[a][3]; curAttr[a][3] += j->dAttrDx[a][3];
                }
                psVm->out[0].f[0] = 0.0f; psVm->out[0].f[1] = 0.0f; psVm->out[0].f[2] = 0.0f; psVm->out[0].f[3] = 1.0f;
                psVm->out[1].f[0] = 0.0f; psVm->out[1].f[1] = 0.0f; psVm->out[1].f[2] = 0.0f; psVm->out[1].f[3] = 1.0f;
                ExecuteShader(psVm);
                if (!psVm->discarded) {
                    WriteRtPixelSub(j->rt, j->rtMip, j->rtSlice, rtBase, rtPitch, j->rtFmt,
                                    px, py, psVm->out[0].f, psVm->out[1].f, dev->pBlendState, dev->BlendFactor);
                }
            }
        } else {
            if (lx < rx) EnsureScalarPsVmInit(psVm, &psVmInited, dev, ps, j, nAttrs);
            for (int32_t px = lx; px < rx; px++, w0 += j->dw0dx, w1 += j->dw1dx, w2 += j->dw2dx) {
                float b0 = w0 * j->invAbsArea;
                float b1 = w1 * j->invAbsArea;
                float b2 = w2 * j->invAbsArea;
                float iw0 = b0 * j->v0->invW;
                float iw1 = b1 * j->v1->invW;
                float iw2 = b2 * j->v2->invW;
                float iwSum = iw0 + iw1 + iw2;
                float perspScale = (iwSum > 1e-8f) ? (1.0f / iwSum) : 1.0f;

                psVm->discarded = 0;
                for (uint32_t a = 0; a < nAttrs; a++) {
                    if (a == ps->PosReg) {
                        psVm->in[a].f[0] = (float)px + 0.5f;
                        psVm->in[a].f[1] = fy;
                        psVm->in[a].f[2] = b0 * j->v0->sz + b1 * j->v1->sz + b2 * j->v2->sz;
                        psVm->in[a].f[3] = iwSum;
                    } else if (ps->InterpMode[a] == 2u) {
                        for (int k = 0; k < 4; k++) {
                            psVm->in[a].f[k] = b0 * j->v0->attr[a].f[k] + b1 * j->v1->attr[a].f[k] + b2 * j->v2->attr[a].f[k];
                        }
                    } else if (a != ps->IsFrontFaceReg && ps->InterpMode[a] != 1u) {
                        for (int k = 0; k < 4; k++) {
                            psVm->in[a].f[k] = (iw0 * j->v0->attr[a].f[k] + iw1 * j->v1->attr[a].f[k] + iw2 * j->v2->attr[a].f[k]) * perspScale;
                        }
                    }
                }
                psVm->out[0].f[0] = 0.0f; psVm->out[0].f[1] = 0.0f; psVm->out[0].f[2] = 0.0f; psVm->out[0].f[3] = 1.0f;
                psVm->out[1].f[0] = 0.0f; psVm->out[1].f[1] = 0.0f; psVm->out[1].f[2] = 0.0f; psVm->out[1].f[3] = 1.0f;
                ExecuteShader(psVm);
                if (!psVm->discarded) {
                    WriteRtPixelSub(j->rt, j->rtMip, j->rtSlice, rtBase, rtPitch, j->rtFmt,
                                    px, py, psVm->out[0].f, psVm->out[1].f, dev->pBlendState, dev->BlendFactor);
                }
            }
        }
    }
}

static inline void ExecuteTriBand(
    const TRI_JOB *j, int32_t y0, int32_t y1, HTN11_BAND_SCRATCH *scratch)
{
    if (y0 >= y1) return;
    if (j->useFast) RasterizeTriangleFastBand(j, y0, y1, scratch);
    else            RasterizeTriangleIRBand(j, y0, y1, scratch);
}

#ifdef _WIN32
#define HTN11_NUM_WORKERS 7u
#define HTN11_TOTAL_BANDS (HTN11_NUM_WORKERS + 1u)

#ifdef __aarch64__
#define HTN_YIELD() __asm__ __volatile__("yield" ::: "memory")
#else
#define HTN_YIELD() ((void)0)
#endif
static volatile LONG     g_PoolInitState     = 0;
static CRITICAL_SECTION  g_PoolCs;
static HANDLE            g_WorkEvents[HTN11_NUM_WORKERS];
static volatile LONG     g_WorkerSleeping[HTN11_NUM_WORKERS];
static volatile LONG     g_WorkerWantGen[HTN11_NUM_WORKERS];
static HANDLE            g_DoneEvent         = NULL;
static volatile LONG     g_DoneRemaining     = 0;
static volatile LONG     g_SubmitterSleeping = 0;
static HTN11_BAND_SCRATCH *g_BandScratch     = NULL;
static const TRI_JOB    *g_CurJobs[HTN11_MAX_BATCH_JOBS];
static uint32_t          g_NumCurJobs        = 0u;
static uint32_t          g_OpKind            = 0u; /* 0=TRI, 1=FILL32, 2=COPY_RECT */
static uint8_t          *g_ParDstBase        = NULL;
static const uint8_t    *g_ParSrcBase        = NULL;
static uint32_t          g_ParDstPitch       = 0u;
static uint32_t          g_ParSrcPitch       = 0u;
static uint32_t          g_ParDx             = 0u;
static uint32_t          g_ParDy             = 0u;
static uint32_t          g_ParSx             = 0u;
static uint32_t          g_ParSy             = 0u;
static uint32_t          g_ParW              = 0u;
static uint32_t          g_ParBpp            = 4u;
static uint32_t          g_ParFillPx         = 0u;
static int               g_ParSwapRb         = 0;
static volatile LONG     g_TileCurY          = 0;
static int32_t           g_TileEndY          = 0;
static int32_t           g_TileStep          = 32;

/* Lock-free dynamic row-tile work-stealing: fast Prime cores automatically grab more tiles,
 * and preempted/busy cores never cause tail-wait stalls across all 8 cores! */
static void ExecuteTileLoop(uint32_t slotIdx)
{
    HTN11_BAND_SCRATCH *scratch = &g_BandScratch[slotIdx];
    int32_t endY = g_TileEndY;
    int32_t step = g_TileStep;
    uint32_t op  = g_OpKind;
    for (;;) {
        int32_t bY0 = (int32_t)InterlockedExchangeAdd(&g_TileCurY, (LONG)step);
        if (bY0 >= endY) break;
        int32_t bY1 = bY0 + step;
        if (bY1 > endY) bY1 = endY;
        if (op == 1u) {
            uint8_t *dstBase = g_ParDstBase;
            uint32_t pitch   = g_ParDstPitch;
            uint32_t dx      = g_ParDx;
            int32_t  w       = (int32_t)g_ParW;
            uint32_t px      = g_ParFillPx;
            for (int32_t y = bY0; y < bY1; y++) {
                uint32_t *row = (uint32_t *)(dstBase + (size_t)y * pitch) + dx;
                FillSolid32Span(row, w, px);
            }
        } else if (op == 2u) {
            uint8_t       *dstBase = g_ParDstBase;
            const uint8_t *srcBase = g_ParSrcBase;
            uint32_t dstPitch = g_ParDstPitch;
            uint32_t srcPitch = g_ParSrcPitch;
            uint32_t dx = g_ParDx, dy = g_ParDy, sx = g_ParSx, sy = g_ParSy;
            uint32_t w = g_ParW, bpp = g_ParBpp;
            int swapRb = g_ParSwapRb;
            size_t rowBytes = (size_t)w * (size_t)bpp;
            for (int32_t ly = bY0; ly < bY1; ly++) {
                if (swapRb && bpp == 4u) {
                    uint32_t       *dRow = (uint32_t *)(dstBase + (size_t)(dy + (uint32_t)ly) * dstPitch) + dx;
                    const uint32_t *sRow = (const uint32_t *)(srcBase + (size_t)(sy + (uint32_t)ly) * srcPitch) + sx;
                    CopySwapRbSpan(dRow, sRow, (int32_t)w, 0);
                } else {
                    uint8_t       *dRow = dstBase + (size_t)(dy + (uint32_t)ly) * dstPitch + (size_t)dx * bpp;
                    const uint8_t *sRow = srcBase + (size_t)(sy + (uint32_t)ly) * srcPitch + (size_t)sx * bpp;
                    memcpy(dRow, sRow, rowBytes);
                }
            }
        } else {
            uint32_t nJobs = g_NumCurJobs;
            for (uint32_t k = 0u; k < nJobs; k++) {
                const TRI_JOB *job = g_CurJobs[k];
                if (!job) continue;
                int32_t y0 = (bY0 > job->clipY0) ? bY0 : job->clipY0;
                int32_t y1 = (bY1 < job->clipY1) ? bY1 : job->clipY1;
                if (y0 < y1) ExecuteTriBand(job, y0, y1, scratch);
            }
        }
    }
}

static DWORD WINAPI SwRastWorkerProc(LPVOID param)
{
    uint32_t idx = (uint32_t)(uintptr_t)param;
    LONG localGen = 0;
    for (;;) {
        LONG nextGen = localGen + 1;
        int spun = 0;
        while (InterlockedCompareExchange(&g_WorkerWantGen[idx], 0, 0) < nextGen) {
            if (++spun < 256) {
                HTN_YIELD();
            } else {
                InterlockedExchange(&g_WorkerSleeping[idx], 1);
                if (InterlockedCompareExchange(&g_WorkerWantGen[idx], 0, 0) >= nextGen) {
                    InterlockedExchange(&g_WorkerSleeping[idx], 0);
                    break;
                }
                if (WaitForSingleObject(g_WorkEvents[idx], INFINITE) != WAIT_OBJECT_0) return 0;
                InterlockedExchange(&g_WorkerSleeping[idx], 0);
            }
        }
        localGen = nextGen;
        ExecuteTileLoop(idx);
        if (InterlockedDecrement(&g_DoneRemaining) == 0) {
            if (InterlockedCompareExchange(&g_SubmitterSleeping, 0, 0) != 0) {
                SetEvent(g_DoneEvent);
            }
        }
    }
    return 0;
}

static HANDLE        g_WorkerHandles[HTN11_NUM_WORKERS];
static volatile LONG g_WorkerPrioDwm = 0;

static int InitSwRastPool(int isDwm)
{
    LONG state = InterlockedCompareExchange(&g_PoolInitState, 1, 0);
    if (state == 0) {
        InitializeCriticalSection(&g_PoolCs);
        g_DoneEvent = CreateEventW(NULL, FALSE, FALSE, NULL);
        g_BandScratch = (HTN11_BAND_SCRATCH *)calloc(HTN11_TOTAL_BANDS, sizeof(HTN11_BAND_SCRATCH));
        int ok = (g_DoneEvent != NULL && g_BandScratch != NULL);
        for (uint32_t i = 0; i < HTN11_NUM_WORKERS; i++) {
            g_WorkEvents[i] = CreateEventW(NULL, FALSE, FALSE, NULL);
            if (!g_WorkEvents[i]) ok = 0;
        }
        /* Dynamic 8-core work-stealing pool (up to 7 helpers + submitter = all 8 Oryon cores).
         * Small draws wake only 2-5 workers; full-screen Blur/Acrylic/IR bursts all 8 cores
         * for race-to-sleep smoothness, then sleeps immediately between frames. */
        int initPrio = isDwm ? THREAD_PRIORITY_ABOVE_NORMAL : THREAD_PRIORITY_NORMAL;
        if (ok) {
            for (uint32_t i = 0; i < HTN11_NUM_WORKERS; i++) {
                HANDLE th = CreateThread(NULL, 256u * 1024u, SwRastWorkerProc,
                                         (LPVOID)(uintptr_t)i, 0x00010000u, NULL);
                if (th) {
                    (void)SetThreadPriority(th, initPrio);
                    g_WorkerHandles[i] = th;
                } else {
                    ok = 0;
                }
            }
            if (isDwm && ok) InterlockedExchange(&g_WorkerPrioDwm, 1);
        }
        InterlockedExchange(&g_PoolInitState, ok ? 2 : -1);
    } else if (state == 1) {
        while (InterlockedCompareExchange(&g_PoolInitState, 2, 2) == 1) Sleep(0);
    }
    return (g_PoolInitState == 2);
}

static inline void DispatchTileWork(int32_t yStart, int32_t yEnd, int32_t tileStep, uint32_t maxWorkers)
{
    uint32_t nw = (maxWorkers > HTN11_NUM_WORKERS) ? HTN11_NUM_WORKERS : maxWorkers;
    if (nw == 0u) nw = 1u;
    g_TileEndY = yEnd;
    g_TileStep = tileStep;
    InterlockedExchange(&g_TileCurY, (LONG)yStart);
    InterlockedExchange(&g_DoneRemaining, (LONG)nw);
    for (uint32_t i = 0; i < nw; i++) {
        InterlockedIncrement(&g_WorkerWantGen[i]);
        if (InterlockedCompareExchange(&g_WorkerSleeping[i], 0, 0) != 0) {
            SetEvent(g_WorkEvents[i]);
        }
    }
    ExecuteTileLoop(HTN11_NUM_WORKERS);
    int waitSpun = 0;
    while (InterlockedCompareExchange(&g_DoneRemaining, 0, 0) > 0) {
        if (++waitSpun < 256) {
            HTN_YIELD();
        } else {
            ResetEvent(g_DoneEvent);
            InterlockedExchange(&g_SubmitterSleeping, 1);
            if (InterlockedCompareExchange(&g_DoneRemaining, 0, 0) > 0) {
                WaitForSingleObject(g_DoneEvent, INFINITE);
            }
            InterlockedExchange(&g_SubmitterSleeping, 0);
            break;
        }
    }
}
#endif

static int ReadFastConstVec4(
    const HTN11_DEVICE *dev,
    const HTN11_SHADER *ps,
    uint8_t opType,   /* 1=imm32, 2=cb */
    uint8_t slot,
    uint16_t vecIdx,
    int swzMode,      /* 0=identity, 1=scalar broadcast, 2=packed 4x2-bit swizzle */
    uint8_t comp,
    float out[4])
{
    const float *src = NULL;
    if (opType == 1u) {
        const HTN11_VEC4 *imms = (const HTN11_VEC4 *)ps->Imms;
        if (!imms || vecIdx >= ps->NumImms) return 0;
        src = imms[vecIdx].f;
    } else if (opType == 2u) {
        if (slot >= 14u) return 0;
        const HTN11_RESOURCE *cb = dev->BoundPsCb[slot];
        uint32_t firstVec = dev->PsCbFirst[slot];
        uint64_t byteOff = ((uint64_t)firstVec + (uint64_t)vecIdx) * 16ULL;
        if (!cb || cb->Magic != HTN11_RESOURCE_MAGIC || !cb->CpuPtr || byteOff + 16ULL > cb->TotalSize) return 0;
        src = (const float *)((const uint8_t *)cb->CpuPtr + byteOff);
    } else {
        return 0;
    }
    if (swzMode == 1) {
        float v = src[comp & 3u];
        out[0] = v; out[1] = v; out[2] = v; out[3] = v;
    } else if (swzMode == 2) {
        out[0] = src[comp & 3u];
        out[1] = src[(comp >> 2) & 3u];
        out[2] = src[(comp >> 4) & 3u];
        out[3] = src[(comp >> 6) & 3u];
    } else {
        memcpy(out, src, 16u);
    }
    return 1;
}

static int EvalFastAlphaScalar(
    const HTN11_DEVICE *dev,
    const HTN11_SHADER *ps,
    const RAST_VTX *v0, const RAST_VTX *v1, const RAST_VTX *v2,
    uint8_t auxType, uint8_t auxSlot, uint16_t auxVec, uint8_t auxComp,
    float *outAv)
{
    if (auxType == 1u || auxType == 2u) {
        float tmp[4];
        if (!ReadFastConstVec4(dev, ps, auxType, auxSlot, auxVec, 1, auxComp, tmp)) return 0;
        *outAv = tmp[0];
        return 1;
    }
    if (auxType == 3u) {
        uint32_t ar = auxSlot, ac = auxComp & 3u;
        float a0 = v0->attr[ar].f[ac], a1 = v1->attr[ar].f[ac], a2 = v2->attr[ar].f[ac];
        if (fabsf(a0 - a1) > 1e-4f || fabsf(a0 - a2) > 1e-4f) return 0;
        *outAv = a0;
        return 1;
    }
    return 0;
}

/* Verify a projective-UV divisor component (1-based) is constant and non-zero across the triangle
 * and fold 1/w into the affine UV scale factors. Returns 1 on success, 0 if perspective-varying. */
static int ApplyConstProjDiv(
    const RAST_VTX *v0, const RAST_VTX *v1, const RAST_VTX *v2,
    uint32_t reg, uint8_t divComp1Based, float *scaleU, float *scaleV)
{
    uint32_t dc = (uint32_t)(divComp1Based - 1u) & 3u;
    float w0 = v0->attr[reg].f[dc];
    float w1 = v1->attr[reg].f[dc];
    float w2 = v2->attr[reg].f[dc];
    float tol = 1e-4f * (1.0f + fabsf(w0));
    if (fabsf(w0) <= 1e-6f || fabsf(w0 - w1) > tol || fabsf(w0 - w2) > tol) return 0;
    float invW = 1.0f / w0;
    *scaleU *= invW;
    *scaleV *= invW;
    return 1;
}

static int SetupTriJob(
    const HTN11_DEVICE *dev,
    HTN11_RESOURCE *rt,
    uint8_t *rtBase, uint32_t rtPitch, uint32_t rtMip, uint32_t rtSlice,
    uint32_t rtFmt,
    int32_t clipX0, int32_t clipY0, int32_t clipX1, int32_t clipY1,
    const RAST_VTX *v0, const RAST_VTX *v1, const RAST_VTX *v2,
    TRI_JOB *outJob)
{
    const HTN11_SHADER *ps = dev->BoundPs;
    if (!ps || !ps->Insns) return 0;
    if (dev->pBlendState && dev->pBlendState->Magic == HTN11_BLEND_MAGIC && dev->pBlendState->WriteMask == 0u) {
        return 0;
    }

    float x0 = v0->sx, y0 = v0->sy;
    float x1 = v1->sx, y1 = v1->sy;
    float x2 = v2->sx, y2 = v2->sy;

    float area = (x1 - x0) * (y2 - y0) - (y1 - y0) * (x2 - x0);
    if (fabsf(area) < 1e-5f) return 0;

    int isFront = (area > 0.0f);
    if (dev->pRastState && dev->pRastState->Magic == HTN11_RAST_MAGIC) {
        if (dev->pRastState->FrontCCW) isFront = !isFront;
        if (dev->pRastState->CullMode == 2u && isFront)  return 0;
        if (dev->pRastState->CullMode == 3u && !isFront) return 0;
    }

    float minXf = x0; if (x1 < minXf) minXf = x1; if (x2 < minXf) minXf = x2;
    float maxXf = x0; if (x1 > maxXf) maxXf = x1; if (x2 > maxXf) maxXf = x2;
    float minYf = y0; if (y1 < minYf) minYf = y1; if (y2 < minYf) minYf = y2;
    float maxYf = y0; if (y1 > maxYf) maxYf = y1; if (y2 > maxYf) maxYf = y2;

    int32_t minX = (int32_t)floorf(minXf);
    int32_t maxX = (int32_t)ceilf(maxXf);
    int32_t minY = (int32_t)floorf(minYf);
    int32_t maxY = (int32_t)ceilf(maxYf);
    if (minX < clipX0) minX = clipX0;
    if (minY < clipY0) minY = clipY0;
    if (maxX > clipX1) maxX = clipX1;
    if (maxY > clipY1) maxY = clipY1;
    if (minX >= maxX || minY >= maxY) return 0;

    TRI_JOB *job = outJob;
    job->dev        = dev;
    job->rt         = rt;
    job->rtBase     = rtBase;
    job->rtPitch    = rtPitch;
    job->rtMip      = rtMip;
    job->rtSlice    = rtSlice;
    job->rtFmt      = rtFmt;
    job->clipX0     = minX;
    job->clipX1     = maxX;
    job->clipY0     = minY;
    job->clipY1     = maxY;
    job->v0         = v0;
    job->v1         = v1;
    job->v2         = v2;
    job->x0 = x0; job->y0 = y0;
    job->x1 = x1; job->y1 = y1;
    job->x2 = x2; job->y2 = y2;
    job->minXf      = minXf;
    job->minYf      = minYf;
    job->maxXf      = maxXf;
    job->maxYf      = maxYf;
    job->absArea    = fabsf(area);
    job->isFront    = isFront;
    job->isRect     = 0u;
    job->sign       = (area > 0.0f) ? -1.0f : 1.0f;
    job->invAbsArea = fabsf(1.0f / area);
    job->dw0dx      = (y2 - y1) * job->sign;
    job->dw1dx      = (y0 - y2) * job->sign;
    job->dw2dx      = (y1 - y0) * job->sign;

    uint32_t nAttrs = ps->MaxInReg;
    if (dev->BoundVs && dev->BoundVs->MaxOutReg > nAttrs) nAttrs = dev->BoundVs->MaxOutReg;
    if (nAttrs > HTN11_MAX_REGS) nAttrs = HTN11_MAX_REGS;
    job->nAttrs = nAttrs;

    job->isAffine2D = (fabsf(v0->invW - v1->invW) < 1e-5f && fabsf(v0->invW - v2->invW) < 1e-5f &&
                       fabsf(v0->sz - v1->sz) < 1e-5f && fabsf(v0->sz - v2->sz) < 1e-5f);
    if (job->isAffine2D) {
        float invA = 1.0f / area;
        float e01x = x1 - x0, e01y = y1 - y0;
        float e02x = x2 - x0, e02y = y2 - y0;
        for (uint32_t a = 0; a < nAttrs; a++) {
            if (a != ps->PosReg && a != ps->IsFrontFaceReg && ps->InterpMode[a] != 1u) {
                for (int k = 0; k < 4; k++) {
                    float df1 = v1->attr[a].f[k] - v0->attr[a].f[k];
                    float df2 = v2->attr[a].f[k] - v0->attr[a].f[k];
                    job->dAttrDx[a][k] = (df1 * e02y - df2 * e01y) * invA;
                    job->dAttrDy[a][k] = (e01x * df2 - e02x * df1) * invA;
                }
            }
        }
    }

    /* Try pure-integer / NEON scanline fast path for 2D affine BGRA/RGBA quads */
    job->useFast     = 0;
    job->failReason  = 0u;
    job->fastKind    = 0u;
    job->fastFlags   = 0u;
    job->blendMode   = 0u;
    job->srcAlphaOne = 1u;
    job->rtIsRgba    = 0u;
    job->texIsRgba   = 0u;
    job->texNoAlpha  = 0u;
    job->texLinear   = 0u;
    job->texFmt8     = 0u;
    job->constColor  = 0u;
    job->texSwz      = 0u;
    job->colSwz      = 0u;
    job->alphaMode   = 0u;
    job->alphaVal    = 255u;
    job->addrU       = 3u;
    job->addrV       = 3u;
    job->blendEnable = 0u;
    job->writeMask   = 0xFu;
    job->srcBlend    = 2u;
    job->destBlend   = 1u;
    job->blendOp     = 1u;
    job->srcBlendA   = 2u;
    job->destBlendA  = 1u;
    job->blendOpA    = 1u;
    job->colReg      = 0u;
    job->uvReg       = 0u;
    job->uvScaleU    = 1.0f;
    job->uvScaleV    = 1.0f;
    job->uvBiasU     = 0.0f;
    job->uvBiasV     = 0.0f;
    job->uv2ScaleU   = 1.0f;
    job->uv2ScaleV   = 1.0f;
    job->tex         = NULL;
    job->tex2        = NULL;
    job->tex2IsRgba  = 0u;
    job->tex2NoAlpha = 0u;
    job->tex2Linear  = 0u;
    job->tex2Fmt8    = 0u;
    job->addrU2      = 3u;
    job->addrV2      = 3u;
    job->uv2Reg      = 0u;
    memset(job->border2C8, 0, sizeof(job->border2C8));
    memset(job->borderC8, 0, sizeof(job->borderC8));
    memset(job->bf8, 0, sizeof(job->bf8));
    memset(job->c8, 0, sizeof(job->c8));
    for (int k = 0; k < 4; k++) { job->madMul[k] = 256; job->madAdd[k] = 0; }

    int rtBgra = (rtFmt == 87u || rtFmt == 88u || rtFmt == 91u || rtFmt == 93u);
    int rtRgba = (rtFmt == 28u || rtFmt == 29u);
    if (ps->FastPath == 0u) { job->failReason |= 0x01u; return 1; }
    if (!job->isAffine2D)   { job->failReason |= 0x02u; return 1; }
    if (!rtBgra && !rtRgba) { job->failReason |= 0x04u; return 1; }

    const HTN11_BLEND_STATE *bs = dev->pBlendState;
    uint8_t bm = 0xFFu, sa1 = 1u;
    if (!bs || bs->Magic != HTN11_BLEND_MAGIC) {
        bm = 0u;
    } else if (!bs->BlendEnable) {
        if (bs->WriteMask == 0xFu) {
            bm = 0u;
        } else {
            bm = 3u;
            job->blendEnable = 0u;
            job->writeMask   = bs->WriteMask;
        }
    } else if (bs->WriteMask == 0xFu && bs->BlendOp == 1u && bs->BlendOpAlpha == 1u &&
               bs->DestBlend == 6u && bs->DestBlendAlpha == 6u &&
               (bs->SrcBlend == 2u || bs->SrcBlend == 5u) &&
               (bs->SrcBlendAlpha == 2u || bs->SrcBlendAlpha == 5u)) {
        bm  = (bs->SrcBlend == 2u) ? 1u : 2u;
        sa1 = (bs->SrcBlendAlpha == 2u) ? 1u : 0u;
    } else if (bs->SrcBlend <= 15u && bs->DestBlend <= 15u &&
               bs->SrcBlendAlpha <= 15u && bs->DestBlendAlpha <= 15u) {
        bm = 3u;
        job->blendEnable = 1u;
        job->writeMask   = bs->WriteMask;
        job->srcBlend    = bs->SrcBlend;
        job->destBlend   = bs->DestBlend;
        job->blendOp     = bs->BlendOp;
        job->srcBlendA   = bs->SrcBlendAlpha;
        job->destBlendA  = bs->DestBlendAlpha;
        job->blendOpA    = bs->BlendOpAlpha;
        for (int k = 0; k < 4; k++) {
            job->bf8[k] = (uint8_t)(Clamp01(dev->BlendFactor[k]) * 255.0f + 0.5f);
        }
    }
    if (bm == 0xFFu) { job->failReason |= 0x08u; return 1; }

    int ok = 1;
    uint8_t fp = ps->FastPath;
    if (fp == 1u || fp == 4u || fp == 9u || fp == 13u) job->fastKind = 1u;
    else if (fp == 2u || fp == 10u || fp == 11u || fp == 12u) job->fastKind = 2u;
    else if (fp == 3u || fp == 5u || fp == 16u) job->fastKind = 3u;
    else if (fp == 14u || fp == 15u) job->fastKind = 14u;
    else job->fastKind = fp; /* 6, 7, 8, 17 */

    job->fastFlags   = ps->FastFlags;
    job->blendMode   = bm;
    job->srcAlphaOne = sa1;
    job->rtIsRgba    = (uint8_t)rtRgba;
    job->colReg      = ps->FastColorReg;
    job->uvReg       = ps->FastUvReg;
    job->texSwz      = (fp == 14u) ? (ps->FastTexSwz & 3u) : ps->FastTexSwz;
    job->colSwz      = ps->FastColorSwz;
    job->alphaMode   = (fp < 6u || (fp >= 11u && fp != 18u && fp != 19u)) ? ((ps->FastFlags & 1u) ? 1u : 0u) : 0u;
    job->alphaVal    = 255u;

    if (fp == 9u) {
        float cf[4];
        if (ReadFastConstVec4(dev, ps, 1u, 0u, ps->FastCbVec, (ps->FastFlags & 8u) ? 1 : 0, ps->FastColorSwz, cf)) {
            job->constColor = 1u;
            for (int k = 0; k < 4; k++) {
                job->c8[k] = (uint32_t)(Clamp01(cf[k]) * 255.0f + 0.5f);
            }
        } else {
            ok = 0; job->failReason |= 0x10u;
        }
    } else if (fp == 4u) {
        float cf[4];
        if (ReadFastConstVec4(dev, ps, 2u, ps->FastTexSlot, ps->FastUvReg, (ps->FastFlags & 8u) ? 1 : 0, ps->FastColorSwz, cf)) {
            job->constColor = 1u;
            for (int k = 0; k < 4; k++) {
                job->c8[k] = (uint32_t)(Clamp01(cf[k]) * 255.0f + 0.5f);
            }
        } else {
            ok = 0; job->failReason |= 0x10u;
        }
    } else if (fp == 13u) {
        /* SOLID_MUL: opA * opB */
        uint8_t tA = ps->FastTexSlot, tB = ps->FastAuxType;
        int scA = (ps->FastFlags & 2u) ? 1 : 0;
        int scB = (ps->FastFlags & 8u) ? 1 : 0;
        float fB[4] = { 1.0f, 1.0f, 1.0f, 1.0f };
        int bConst = (tB == 1u || tB == 2u);
        if (bConst) {
            if (!ReadFastConstVec4(dev, ps, tB, ps->FastAuxSlot, ps->FastAuxVec, scB, ps->FastColorSwz, fB)) {
                ok = 0; job->failReason |= 0x10u;
            }
        }
        if (ok && tA == 3u) {
            uint32_t rA = ps->FastColorReg;
            int allConst = 1;
            float res0[4] = { 0, 0, 0, 0 };
            for (int k = 0; k < 4; k++) {
                uint32_t ca = scA ? (ps->FastTexSwz & 3u) : (uint32_t)k;
                float a0 = v0->attr[rA].f[ca], a1 = v1->attr[rA].f[ca], a2 = v2->attr[rA].f[ca];
                float b0, b1, b2;
                if (bConst) {
                    b0 = b1 = b2 = fB[k];
                } else {
                    uint32_t cb = scB ? (ps->FastColorSwz & 3u) : (uint32_t)k;
                    b0 = v0->attr[ps->FastAuxSlot].f[cb];
                    b1 = v1->attr[ps->FastAuxSlot].f[cb];
                    b2 = v2->attr[ps->FastAuxSlot].f[cb];
                }
                float p0 = a0 * b0, p1 = a1 * b1, p2 = a2 * b2;
                if (fabsf(p0 - p1) > 1e-4f || fabsf(p0 - p2) > 1e-4f) allConst = 0;
                res0[k] = p0;
            }
            if (allConst) {
                job->constColor = 1u;
                for (int k = 0; k < 4; k++) job->c8[k] = (uint32_t)(Clamp01(res0[k]) * 255.0f + 0.5f);
            } else if (bConst) {
                job->constColor = 0u;
                job->colReg     = rA;
                job->colSwz     = ps->FastTexSwz;
                job->fastFlags  = scA ? 8u : 0u;
                for (int k = 0; k < 4; k++) job->madMul[k] = (int32_t)llroundf(fB[k] * 256.0f);
            } else {
                ok = 0; job->failReason |= 0x10u;
            }
        } else if (ok) {
            float fA[4];
            if (bConst && ReadFastConstVec4(dev, ps, tA, ps->FastColorReg, ps->FastCbVec, scA, ps->FastTexSwz, fA)) {
                job->constColor = 1u;
                for (int k = 0; k < 4; k++) job->c8[k] = (uint32_t)(Clamp01(fA[k] * fB[k]) * 255.0f + 0.5f);
            } else {
                ok = 0; job->failReason |= 0x10u;
            }
        }
    } else if (fp == 10u) {
        uint32_t ar = ps->FastUvReg;
        uint32_t br = ps->FastColorReg;
        float u0 = v0->attr[ar].f[0], u1 = v1->attr[ar].f[0], u2 = v2->attr[ar].f[0];
        float w0 = v0->attr[ar].f[1], w1 = v1->attr[ar].f[1], w2 = v2->attr[ar].f[1];
        float z0 = v0->attr[ar].f[2], z1 = v1->attr[ar].f[2], z2 = v2->attr[ar].f[2];
        float t0 = v0->attr[ar].f[3], t1 = v1->attr[ar].f[3], t2 = v2->attr[ar].f[3];
        float bx0 = v0->attr[br].f[0], bx1 = v1->attr[br].f[0], bx2 = v2->attr[br].f[0];
        float by0 = v0->attr[br].f[1], by1 = v1->attr[br].f[1], by2 = v2->attr[br].f[1];
        if (u0 >= 0.0f && u0 <= 1.0f && u1 >= 0.0f && u1 <= 1.0f && u2 >= 0.0f && u2 <= 1.0f &&
            w0 >= 0.0f && w0 <= 1.0f && w1 >= 0.0f && w1 <= 1.0f && w2 >= 0.0f && w2 <= 1.0f &&
            fabsf(bx0 - bx1) < 1e-4f && fabsf(bx0 - bx2) < 1e-4f &&
            fabsf(by0 - by1) < 1e-4f && fabsf(by0 - by2) < 1e-4f &&
            fabsf(z0 - z1) < 1e-4f && fabsf(z0 - z2) < 1e-4f &&
            fabsf(t0 - t1) < 1e-4f && fabsf(t0 - t2) < 1e-4f) {
            job->uvScaleU = bx0;
            job->uvScaleV = by0;
            job->uvBiasU  = z0;
            job->uvBiasV  = t0;
        } else {
            ok = 0; job->failReason |= 0x80u;
        }
    } else if (fp == 11u) {
        /* TEX_FORCE_ALPHA: evaluate constant alpha override from imm/cb/v */
        float av = 1.0f;
        if (!EvalFastAlphaScalar(dev, ps, v0, v1, v2,
                                 ps->FastAuxType, ps->FastAuxSlot, ps->FastAuxVec, ps->FastColorSwz, &av)) {
            ok = 0; job->failReason |= 0x10u;
        }
        if (ok) {
            uint32_t ab = (uint32_t)(Clamp01(av) * 255.0f + 0.5f);
            if (ab == 255u) {
                job->alphaMode = 1u;
                job->alphaVal  = 255u;
            } else {
                job->alphaMode = 2u;
                job->alphaVal  = (uint8_t)ab;
            }
        }
    } else if (fp == 5u || fp == 16u) {
        float cf[4];
        uint8_t srcType = (fp == 5u) ? 2u : 1u;
        int swzMode = (ps->FastFlags & 0x10u) ? 2 : ((ps->FastFlags & 8u) ? 1 : 0);
        if (ReadFastConstVec4(dev, ps, srcType, ps->FastColorReg, ps->FastCbVec,
                              swzMode, ps->FastColorSwz, cf)) {
            if (ps->FastFlags & 0x40u) cf[3] = 1.0f;
            if (ps->FastFlags & 0x80u) { cf[0] = 1.0f; cf[1] = 1.0f; cf[2] = 1.0f; }
            if (ps->FastFlags & 0x20u) {
                float av = 1.0f;
                if (!EvalFastAlphaScalar(dev, ps, v0, v1, v2,
                                         ps->FastAuxType, ps->FastAuxSlot, ps->FastAuxVec, ps->FastTintSlot, &av)) {
                    ok = 0; job->failReason |= 0x10u;
                } else {
                    cf[3] = av;
                }
            }
            if (ok) {
                job->constColor = 1u;
                int outOfUnit = 0, outOfMad = 0;
                for (int k = 0; k < 4; k++) {
                    if (cf[k] < -0.004f || cf[k] > 1.004f) {
                        outOfUnit = 1;
                        if (cf[k] < -127.0f || cf[k] > 127.0f) outOfMad = 1;
                    }
                }
                if (!outOfUnit) {
                    for (int k = 0; k < 4; k++) {
                        job->c8[k] = (uint32_t)(Clamp01(cf[k]) * 255.0f + 0.5f);
                    }
                } else if (!outOfMad) {
                    /* Seamlessly promote HDR / SDR-boost / signed const multiplier to NEON TEX_MAD! */
                    job->fastKind = 14u;
                    for (int k = 0; k < 4; k++) {
                        job->madMul[k] = (int32_t)llroundf(cf[k] * 256.0f);
                        job->madAdd[k] = 0;
                    }
                } else {
                    ok = 0; job->failReason |= 0x10u;
                }
            }
        } else {
            ok = 0; job->failReason |= 0x10u;
        }
    } else if (fp == 14u || fp == 15u) {
        float mf[4] = { 1.0f, 1.0f, 1.0f, 1.0f };
        float af[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
        if (fp == 14u) {
            uint8_t mType = (ps->FastFlags & 32u) ? 2u : 1u;
            uint8_t mComp = (ps->FastTexSwz >> 2) & 3u;
            if (!ReadFastConstVec4(dev, ps, mType, ps->FastColorReg, ps->FastCbVec,
                                   (ps->FastFlags & 8u) ? 1 : 0, mComp, mf)) {
                ok = 0; job->failReason |= 0x10u;
            }
        }
        if (ok && !ReadFastConstVec4(dev, ps, ps->FastAuxType, ps->FastAuxSlot, ps->FastAuxVec,
                                     (ps->FastFlags & 16u) ? 1 : 0, ps->FastColorSwz, af)) {
            ok = 0; job->failReason |= 0x10u;
        }
        if (ok) {
            for (int k = 0; k < 4; k++) {
                job->madMul[k] = (int32_t)llroundf(mf[k] * 256.0f);
                job->madAdd[k] = (int32_t)llroundf(af[k] * 255.0f * 256.0f);
            }
        }
    } else if (fp == 1u || fp == 3u) {
        uint32_t cr = ps->FastColorReg;
        int colSc   = (ps->FastFlags & 8u) ? 1 : 0;
        int colFull = (fp == 3u && (ps->FastFlags & 0x10u)) ? 1 : 0;
        float auxAv = 1.0f;
        int hasAuxA = (fp == 3u && (ps->FastFlags & 0x20u)) ? 1 : 0;
        if (hasAuxA && !EvalFastAlphaScalar(dev, ps, v0, v1, v2,
                                            ps->FastAuxType, ps->FastAuxSlot, ps->FastAuxVec, ps->FastTintSlot, &auxAv)) {
            ok = 0; job->failReason |= 0x10u;
        }
        job->constColor = 1u;
        float cf[4];
        int outOfUnit = 0, outOfMad = 0;
        for (int k = 0; k < 4; k++) {
            float f0, f1, f2;
            if (hasAuxA && k == 3) {
                f0 = f1 = f2 = auxAv;
            } else if (fp == 3u && (ps->FastFlags & 0x40u) && k == 3) {
                f0 = f1 = f2 = 1.0f;
            } else if (fp == 3u && (ps->FastFlags & 0x80u) && k < 3) {
                f0 = f1 = f2 = 1.0f;
            } else {
                uint32_t cc = colFull ? ((ps->FastColorSwz >> (k * 2)) & 3u)
                                      : (colSc ? (ps->FastColorSwz & 3u) : (uint32_t)k);
                f0 = v0->attr[cr].f[cc]; f1 = v1->attr[cr].f[cc]; f2 = v2->attr[cr].f[cc];
            }
            if (fabsf(f0 - f1) > 1e-4f || fabsf(f0 - f2) > 1e-4f) job->constColor = 0u;
            if (f0 < -0.004f || f0 > 1.004f || f1 < -0.004f || f1 > 1.004f || f2 < -0.004f || f2 > 1.004f) {
                outOfUnit = 1;
                if (f0 < -127.0f || f0 > 127.0f) outOfMad = 1;
            }
            cf[k] = f0;
            job->c8[k] = (uint32_t)(Clamp01(f0) * 255.0f + 0.5f);
        }
        if ((colFull || hasAuxA) && !job->constColor) {
            ok = 0; job->failReason |= 0x10u;
        }
        /* fp == 1u (SOLID_IN) writes UNORM8 directly (const uses Clamp01, Gouraud clamps per pixel).
         * fp == 3u (TEX_MUL_IN) with const color outside [0,1] promotes cleanly to TEX_MAD! */
        if (fp == 3u && outOfUnit) {
            if (job->constColor && !outOfMad) {
                job->fastKind = 14u;
                for (int k = 0; k < 4; k++) {
                    job->madMul[k] = (int32_t)llroundf(cf[k] * 256.0f);
                    job->madAdd[k] = 0;
                }
            } else {
                ok = 0; job->failReason |= 0x10u;
            }
        }
    } else if (fp == 17u) {
        job->uv2Reg = ps->FastColorReg;
        job->constColor = 1u;
        job->c8[0] = 255u; job->c8[1] = 255u; job->c8[2] = 255u; job->c8[3] = 255u;
        if (ps->FastTintType == 1u || ps->FastTintType == 2u) {
            uint8_t tSlot = ps->FastTintSlot & 0x1Fu;
            uint8_t tComp = (ps->FastTintSlot >> 5) & 3u;
            int tSc = (ps->FastTintSlot & 0x80u) ? 1 : 0;
            float cf[4];
            if (ReadFastConstVec4(dev, ps, ps->FastTintType, tSlot, ps->FastTintVec, tSc, tComp, cf)) {
                int outOfUnit = 0;
                for (int k = 0; k < 4; k++) {
                    if (cf[k] < -0.004f || cf[k] > 1.004f) outOfUnit = 1;
                    job->c8[k] = (uint32_t)(Clamp01(cf[k]) * 255.0f + 0.5f);
                }
                if (outOfUnit) { ok = 0; job->failReason |= 0x10u; }
            } else {
                ok = 0; job->failReason |= 0x10u;
            }
        } else if (ps->FastTintType == 3u) {
            uint32_t cr = ps->FastTintSlot & 0x1Fu;
            uint8_t tComp = (ps->FastTintSlot >> 5) & 3u;
            int tSc = (ps->FastTintSlot & 0x80u) ? 1 : 0;
            int allConst = 1, outOfUnit = 0;
            for (int k = 0; k < 4; k++) {
                uint32_t cc = tSc ? (uint32_t)tComp : (uint32_t)k;
                float f0 = v0->attr[cr].f[cc], f1 = v1->attr[cr].f[cc], f2 = v2->attr[cr].f[cc];
                if (fabsf(f0 - f1) > 1e-4f || fabsf(f0 - f2) > 1e-4f) allConst = 0;
                if (f0 < -0.004f || f0 > 1.004f) outOfUnit = 1;
                job->c8[k] = (uint32_t)(Clamp01(f0) * 255.0f + 0.5f);
            }
            if (!allConst || outOfUnit) { ok = 0; job->failReason |= 0x10u; }
        }
        const HTN11_SRV *srv2 = dev->BoundPsSrv[ps->FastAuxSlot];
        const HTN11_SAMPLER *samp2 = dev->BoundPsSamplers[ps->FastAuxType];
        if (ok && (!srv2 || srv2->Magic != HTN11_SRV_MAGIC || !srv2->pRes ||
            srv2->pRes->Magic != HTN11_RESOURCE_MAGIC || !srv2->pRes->CpuPtr ||
            srv2->pRes->Width == 0u || srv2->pRes->Height == 0u)) {
            ok = 0; job->failReason |= 0x20u;
        } else if (ok) {
            uint32_t tFmt2 = srv2->Format ? srv2->Format : srv2->pRes->Format;
            uint32_t addrU2 = (samp2 && samp2->Magic == HTN11_SAMPLER_MAGIC) ? samp2->AddressU : 3u;
            uint32_t addrV2 = (samp2 && samp2->Magic == HTN11_SAMPLER_MAGIC) ? samp2->AddressV : 3u;
            int tBgra2 = (tFmt2 == 87u || tFmt2 == 88u || tFmt2 == 91u || tFmt2 == 93u);
            int tRgba2 = (tFmt2 == 28u || tFmt2 == 29u);
            int tA8_2  = (tFmt2 == 65u);
            int tR8_2  = (tFmt2 == 61u);
            if (tBgra2 || tRgba2 || tA8_2 || tR8_2) {
                uint8_t *tb2 = NULL; uint32_t tw2 = 0u, th2 = 0u, tp2 = 0u;
                if (!Htn11GetSubresourceSliceView(srv2->pRes, srv2->MostDetailedMip, srv2->FirstArraySlice, tFmt2,
                                                  &tb2, &tw2, &th2, &tp2) || tw2 == 0u || th2 == 0u) {
                    ok = 0; job->failReason |= 0x20u;
                } else {
                    job->tex2        = srv2->pRes;
                    job->tex2Base    = tb2;
                    job->tex2Pitch   = tp2;
                    job->tex2W       = tw2;
                    job->tex2H       = th2;
                    job->tex2IsRgba  = (uint8_t)tRgba2;
                    job->tex2Fmt8    = tA8_2 ? 1u : (tR8_2 ? 2u : 0u);
                    job->tex2NoAlpha = (uint8_t)(tFmt2 == 88u || tFmt2 == 93u || tR8_2);
                    job->tex2Linear  = (samp2 && samp2->Magic == HTN11_SAMPLER_MAGIC) ? (uint8_t)((samp2->Filter & 0x15u) != 0u) : 1u;
                    job->addrU2      = (uint8_t)((addrU2 >= 1u && addrU2 <= 5u) ? addrU2 : 3u);
                    job->addrV2      = (uint8_t)((addrV2 >= 1u && addrV2 <= 5u) ? addrV2 : 3u);
                    if (samp2 && samp2->Magic == HTN11_SAMPLER_MAGIC) {
                        for (int k = 0; k < 4; k++) {
                            job->border2C8[k] = (uint8_t)(Clamp01(samp2->BorderColor[k]) * 255.0f + 0.5f);
                        }
                    }
                }
            } else {
                ok = 0; job->failReason |= 0x20u;
            }
        }
    } else if (fp >= 6u && fp <= 8u) {
        uint32_t cbSlot = ps->FastColorReg;
        uint32_t vecIdx = ps->FastCbVec;
        uint32_t comp   = ps->FastFlags & 3u;
        const HTN11_RESOURCE *cb = (cbSlot < 14u) ? dev->BoundPsCb[cbSlot] : NULL;
        uint32_t firstVec = (cbSlot < 14u) ? dev->PsCbFirst[cbSlot] : 0u;
        uint64_t byteOff = ((uint64_t)firstVec + (uint64_t)vecIdx) * 16ULL;
        if (cb && cb->Magic == HTN11_RESOURCE_MAGIC && cb->CpuPtr && byteOff + 16ULL <= cb->TotalSize) {
            const float *cf = (const float *)((const uint8_t *)cb->CpuPtr + byteOff);
            if (fabsf(cf[comp] - 1.0f) >= 1e-4f) { ok = 0; job->failReason |= 0x80u; }
        } else {
            ok = 0; job->failReason |= 0x80u;
        }
    } else if (fp == 18u) {
        const HTN11_RESOURCE *cb = dev->BoundPsCb[0];
        uint32_t firstVec = dev->PsCbFirst[0];
        if (!cb || cb->Magic != HTN11_RESOURCE_MAGIC || !cb->CpuPtr || cb->TotalSize < 16u ||
            firstVec >= (cb->TotalSize >> 4) || job->nAttrs <= 1u) {
            ok = 0; job->failReason |= 0x10u;
        } else {
            const HTN11_VEC4 *cbPtr = (const HTN11_VEC4 *)((const uint8_t *)cb->CpuPtr + (size_t)firstVec * 16u);
            uint32_t maxVec = (cb->TotalSize >> 4) - firstVec;
            int32_t tapCnt  = (ps->FastFlags & 2u) ? (int32_t)ps->FastCbVec : (int32_t)cbPtr[0].u[3];
            if (tapCnt <= 0 || tapCnt > 64 || (uint32_t)tapCnt > maxVec) {
                ok = 0; job->failReason |= 0x10u;
            } else {
                float su0 = v0->attr[1].f[2], sv0 = v0->attr[1].f[3];
                if (fabsf(su0 - v1->attr[1].f[2]) > 1e-5f || fabsf(su0 - v2->attr[1].f[2]) > 1e-5f ||
                    fabsf(sv0 - v1->attr[1].f[3]) > 1e-5f || fabsf(sv0 - v2->attr[1].f[3]) > 1e-5f) {
                    ok = 0; job->failReason |= 0x10u;
                } else {
                    job->blurCb0      = cbPtr;
                    job->blurTapCount = (uint32_t)tapCnt;
                    job->blurScaleU   = su0;
                    job->blurScaleV   = sv0;
                    if (ps->FastFlags & (1u | 8u)) {
                        if (job->nAttrs <= 2u ||
                            fabsf(v0->attr[2].f[0] - v1->attr[2].f[0]) > 1e-5f || fabsf(v0->attr[2].f[0] - v2->attr[2].f[0]) > 1e-5f ||
                            fabsf(v0->attr[2].f[1] - v1->attr[2].f[1]) > 1e-5f || fabsf(v0->attr[2].f[1] - v2->attr[2].f[1]) > 1e-5f ||
                            fabsf(v0->attr[2].f[2] - v1->attr[2].f[2]) > 1e-5f || fabsf(v0->attr[2].f[2] - v2->attr[2].f[2]) > 1e-5f ||
                            fabsf(v0->attr[2].f[3] - v1->attr[2].f[3]) > 1e-5f || fabsf(v0->attr[2].f[3] - v2->attr[2].f[3]) > 1e-5f) {
                            ok = 0; job->failReason |= 0x10u;
                        } else {
                            job->blurMinU = v0->attr[2].f[0];
                            job->blurMinV = v0->attr[2].f[1];
                            job->blurMaxU = v0->attr[2].f[2];
                            job->blurMaxV = v0->attr[2].f[3];
                        }
                    }
                }
            }
        }
    } else if (fp == 19u) {
        const HTN11_RESOURCE *cb = dev->BoundPsCb[0];
        uint32_t firstVec = dev->PsCbFirst[0];
        int isBaked = (ps->FastFlags & 1u) ? 1 : 0;
        uint32_t needVec = isBaked ? 2u : 98u;
        if (!cb || cb->Magic != HTN11_RESOURCE_MAGIC || !cb->CpuPtr ||
            firstVec + needVec > (cb->TotalSize >> 4) || job->nAttrs <= 1u ||
            (isBaked && !ps->ResampWeights)) {
            ok = 0; job->failReason |= 0x10u;
        } else {
            const HTN11_VEC4 *cbPtr = (const HTN11_VEC4 *)((const uint8_t *)cb->CpuPtr + (size_t)firstVec * 16u);
            float dw, dh, sw, shf, ox, oy;
            if (isBaked) {
                dw  = cbPtr[1].f[0]; dh  = cbPtr[1].f[1];
                sw  = cbPtr[0].f[2]; shf = cbPtr[0].f[3];
                ox  = cbPtr[0].f[0]; oy  = cbPtr[0].f[1];
            } else {
                dw  = (float)cbPtr[1].i[2]; dh  = (float)cbPtr[1].i[3];
                sw  = (float)cbPtr[1].i[0]; shf = (float)cbPtr[1].i[1];
                ox  = (float)cbPtr[0].i[0]; oy  = (float)cbPtr[0].i[1];
            }
            if (fabsf(dw) < 1e-6f || fabsf(dh) < 1e-6f) {
                ok = 0; job->failReason |= 0x10u;
            } else {
                job->blurCb0     = cbPtr;
                job->resampW     = isBaked ? ps->ResampWeights : NULL;
                job->resampDstW  = dw;  job->resampDstH  = dh;
                job->resampSrcW  = sw;  job->resampSrcH  = shf;
                job->resampOrigX = ox;  job->resampOrigY = oy;
            }
        }
    }

    if (ok && ps->FastDivComp0 > 0u) {
        if (!ApplyConstProjDiv(v0, v1, v2, ps->FastUvReg, ps->FastDivComp0,
                               &job->uvScaleU, &job->uvScaleV)) {
            ok = 0; job->failReason |= 0x80u;
        }
    }
    if (ok && fp == 17u && ps->FastDivComp1 > 0u) {
        if (!ApplyConstProjDiv(v0, v1, v2, ps->FastColorReg, ps->FastDivComp1,
                               &job->uv2ScaleU, &job->uv2ScaleV)) {
            ok = 0; job->failReason |= 0x80u;
        }
    }

    int needsTex = (job->fastKind != 1u);
    if (ok && needsTex) {
        const HTN11_SRV *srv = dev->BoundPsSrv[ps->FastTexSlot];
        const HTN11_SAMPLER *samp = dev->BoundPsSamplers[ps->FastSampSlot];
        if (!srv || srv->Magic != HTN11_SRV_MAGIC || !srv->pRes ||
            srv->pRes->Magic != HTN11_RESOURCE_MAGIC || !srv->pRes->CpuPtr ||
            srv->pRes->Width == 0u || srv->pRes->Height == 0u) {
            ok = 0; job->failReason |= 0x20u;
        } else {
            uint32_t tFmt = srv->Format ? srv->Format : srv->pRes->Format;
            uint32_t addrU = (samp && samp->Magic == HTN11_SAMPLER_MAGIC) ? samp->AddressU : 3u;
            uint32_t addrV = (samp && samp->Magic == HTN11_SAMPLER_MAGIC) ? samp->AddressV : 3u;
            int isGammaFp = (fp >= 6u && fp <= 8u);
            int isBlurFp  = (fp == 18u || fp == 19u);
            int tBgra = (tFmt == 87u || tFmt == 88u || tFmt == 91u || tFmt == 93u);
            int tRgba = (tFmt == 28u || tFmt == 29u);
            int tA8   = (!isGammaFp && !isBlurFp && tFmt == 65u);
            int tR8   = (!isGammaFp && !isBlurFp && tFmt == 61u);
            if ((tBgra || tRgba || tA8 || tR8) && (fp != 18u || (addrU != 4u && addrV != 4u))) {
                uint8_t *tb = NULL; uint32_t tw = 0u, th = 0u, tp = 0u;
                if (!Htn11GetSubresourceSliceView(srv->pRes, srv->MostDetailedMip, srv->FirstArraySlice, tFmt,
                                                  &tb, &tw, &th, &tp) || tw == 0u || th == 0u) {
                    ok = 0; job->failReason |= 0x20u;
                } else {
                    job->tex        = srv->pRes;
                    job->texBase    = tb;
                    job->texPitch   = tp;
                    job->texW       = tw;
                    job->texH       = th;
                    job->texIsRgba  = (uint8_t)tRgba;
                    job->texFmt8    = tA8 ? 1u : (tR8 ? 2u : 0u);
                    job->texNoAlpha = (uint8_t)(tFmt == 88u || tFmt == 93u || tR8);
                    job->texLinear  = (samp && samp->Magic == HTN11_SAMPLER_MAGIC) ? (uint8_t)((samp->Filter & 0x15u) != 0u) : 1u;
                    job->addrU      = (uint8_t)((addrU >= 1u && addrU <= 5u) ? addrU : 3u);
                    job->addrV      = (uint8_t)((addrV >= 1u && addrV <= 5u) ? addrV : 3u);
                    if (samp && samp->Magic == HTN11_SAMPLER_MAGIC) {
                        for (int k = 0; k < 4; k++) {
                            job->borderC8[k] = (uint8_t)(Clamp01(samp->BorderColor[k]) * 255.0f + 0.5f);
                        }
                    }
                }
            } else {
                ok = 0; job->failReason |= 0x20u;
            }
        }
    }
    if (ok) job->useFast = 1;
    return 1;
}

static int IsVertexOnBoxCorners(float x, float y, float x0, float y0, float x1, float y1)
{
    int onX = (fabsf(x - x0) < 1e-3f || fabsf(x - x1) < 1e-3f);
    int onY = (fabsf(y - y0) < 1e-3f || fabsf(y - y1) < 1e-3f);
    return onX && onY;
}

static int AttrPlanesMatch(const TRI_JOB *a, const TRI_JOB *b, uint32_t reg, uint32_t cFirst, uint32_t cCount)
{
    float dx = b->x0 - a->x0;
    float dy = b->y0 - a->y0;
    for (uint32_t c = cFirst; c < cFirst + cCount; c++) {
        if (fabsf(a->dAttrDx[reg][c] - b->dAttrDx[reg][c]) > 1e-4f) return 0;
        if (fabsf(a->dAttrDy[reg][c] - b->dAttrDy[reg][c]) > 1e-4f) return 0;
        float pred = a->v0->attr[reg].f[c] + dx * a->dAttrDx[reg][c] + dy * a->dAttrDy[reg][c];
        if (fabsf(pred - b->v0->attr[reg].f[c]) > 1e-3f) return 0;
    }
    return 1;
}

/* Merge adjacent 2-triangle axis-aligned quads into a single isRect==1 job (both FastPath and
 * 2D affine IR shaders!) so every scanline skips all 3 edge equations and ClipSpanEdge divisions! */
static int TryMergeRectJobs(
    TRI_JOB *a, const TRI_JOB *b,
    int32_t vpClipX0, int32_t vpClipY0, int32_t vpClipX1, int32_t vpClipY1)
{
    if (a->useFast != b->useFast || !a->isAffine2D || !b->isAffine2D || a->isRect) return 0;
    if (fabsf(a->minXf - b->minXf) > 1e-3f || fabsf(a->minYf - b->minYf) > 1e-3f ||
        fabsf(a->maxXf - b->maxXf) > 1e-3f || fabsf(a->maxYf - b->maxYf) > 1e-3f) {
        return 0;
    }
    float x0 = a->minXf, y0 = a->minYf, x1 = a->maxXf, y1 = a->maxYf;
    float rectArea = (x1 - x0) * (y1 - y0);
    if (rectArea <= 1e-3f || fabsf((a->absArea + b->absArea) - rectArea) > (rectArea * 1e-3f + 1e-2f)) {
        return 0;
    }
    if (!IsVertexOnBoxCorners(a->x0, a->y0, x0, y0, x1, y1) ||
        !IsVertexOnBoxCorners(a->x1, a->y1, x0, y0, x1, y1) ||
        !IsVertexOnBoxCorners(a->x2, a->y2, x0, y0, x1, y1) ||
        !IsVertexOnBoxCorners(b->x0, b->y0, x0, y0, x1, y1) ||
        !IsVertexOnBoxCorners(b->x1, b->y1, x0, y0, x1, y1) ||
        !IsVertexOnBoxCorners(b->x2, b->y2, x0, y0, x1, y1)) {
        return 0;
    }
    if (!a->useFast) {
        const HTN11_SHADER *ps = a->dev ? a->dev->BoundPs : NULL;
        if (!ps || a->isFront != b->isFront || a->nAttrs != b->nAttrs) return 0;
        for (uint32_t attr = 0u; attr < a->nAttrs; attr++) {
            if (attr == ps->PosReg || attr == ps->IsFrontFaceReg) continue;
            if (ps->InterpMode[attr] == 1u) {
                if (memcmp(a->v0->attr[attr].u, b->v0->attr[attr].u, 16u) != 0) return 0;
            } else if (!AttrPlanesMatch(a, b, attr, 0u, 4u)) {
                return 0;
            }
        }
    } else {
        if (a->fastKind != b->fastKind || a->constColor != b->constColor ||
            a->blendMode != b->blendMode || a->alphaMode != b->alphaMode || a->alphaVal != b->alphaVal) {
            return 0;
        }
        if (a->fastKind == 1u && a->constColor) {
            if (a->c8[0] != b->c8[0] || a->c8[1] != b->c8[1] || a->c8[2] != b->c8[2] || a->c8[3] != b->c8[3])
                return 0;
        } else if (a->fastKind == 1u) {
            if (!AttrPlanesMatch(a, b, a->colReg, 0u, 4u)) return 0;
        } else {
            uint32_t u0c = (a->fastFlags & 4u) ? 2u : 0u;
            if (!AttrPlanesMatch(a, b, a->uvReg, u0c, 2u)) return 0;
            if (a->fastKind == 3u && a->constColor) {
                if (a->c8[0] != b->c8[0] || a->c8[1] != b->c8[1] || a->c8[2] != b->c8[2] || a->c8[3] != b->c8[3])
                    return 0;
            } else if (a->fastKind == 3u) {
                if (!AttrPlanesMatch(a, b, a->colReg, 0u, 4u)) return 0;
            } else if (a->fastKind == 14u) {
                if (memcmp(a->madMul, b->madMul, sizeof(a->madMul)) != 0 ||
                    memcmp(a->madAdd, b->madAdd, sizeof(a->madAdd)) != 0) return 0;
            } else if (a->fastKind == 17u) {
                uint32_t u1c = (a->fastFlags & 8u) ? 2u : 0u;
                if (!AttrPlanesMatch(a, b, a->uv2Reg, u1c, 2u)) return 0;
                if (fabsf(a->uv2ScaleU - b->uv2ScaleU) > 1e-4f || fabsf(a->uv2ScaleV - b->uv2ScaleV) > 1e-4f)
                    return 0;
                if (a->c8[0] != b->c8[0] || a->c8[1] != b->c8[1] || a->c8[2] != b->c8[2] || a->c8[3] != b->c8[3])
                    return 0;
            } else if (a->fastKind == 18u) {
                if (a->blurCb0 != b->blurCb0 || a->blurTapCount != b->blurTapCount ||
                    fabsf(a->blurScaleU - b->blurScaleU) > 1e-5f || fabsf(a->blurScaleV - b->blurScaleV) > 1e-5f)
                    return 0;
                if ((a->fastFlags & (1u | 8u)) &&
                    (fabsf(a->blurMinU - b->blurMinU) > 1e-5f || fabsf(a->blurMinV - b->blurMinV) > 1e-5f ||
                     fabsf(a->blurMaxU - b->blurMaxU) > 1e-5f || fabsf(a->blurMaxV - b->blurMaxV) > 1e-5f))
                    return 0;
            } else if (a->fastKind == 19u) {
                if (a->blurCb0 != b->blurCb0 || a->resampW != b->resampW ||
                    a->resampDstW != b->resampDstW || a->resampDstH != b->resampDstH ||
                    a->resampSrcW != b->resampSrcW || a->resampSrcH != b->resampSrcH ||
                    a->resampOrigX != b->resampOrigX || a->resampOrigY != b->resampOrigY)
                    return 0;
            }
            if (fabsf(a->uvScaleU - b->uvScaleU) > 1e-4f || fabsf(a->uvScaleV - b->uvScaleV) > 1e-4f ||
                fabsf(a->uvBiasU - b->uvBiasU) > 1e-4f || fabsf(a->uvBiasV - b->uvBiasV) > 1e-4f) {
                return 0;
            }
        }
    }
    /* Exact D3D11 top-left fill rule bounds for axis-aligned rectangle [x0, x1) x [y0, y1) */
    int32_t rx0 = (int32_t)ceilf(x0 - 0.5f);
    int32_t rx1 = (int32_t)ceilf(x1 - 0.5f);
    int32_t ry0 = (int32_t)ceilf(y0 - 0.5f);
    int32_t ry1 = (int32_t)ceilf(y1 - 0.5f);
    if (rx0 < vpClipX0) rx0 = vpClipX0;
    if (ry0 < vpClipY0) ry0 = vpClipY0;
    if (rx1 > vpClipX1) rx1 = vpClipX1;
    if (ry1 > vpClipY1) ry1 = vpClipY1;
    a->clipX0 = rx0;
    a->clipX1 = rx1;
    a->clipY0 = ry0;
    a->clipY1 = ry1;
    a->isRect = 1u;
    return 1;
}

static void SubmitTriJobs(const TRI_JOB *jobs, uint32_t nJobs, HTN11_BAND_SCRATCH *syncScratch)
{
    if (nJobs == 0u) return;
#ifdef _WIN32
    int32_t uMinY = jobs[0].clipY0, uMaxY = jobs[0].clipY1;
    int64_t totalBox = (int64_t)(jobs[0].clipX1 - jobs[0].clipX0) * (int64_t)(jobs[0].clipY1 - jobs[0].clipY0);
    int hasIR   = !jobs[0].useFast;
    int hasBlur = (jobs[0].useFast && (jobs[0].fastKind == 18u || jobs[0].fastKind == 19u));
    int isDwm   = (jobs[0].dev && jobs[0].dev->IsDwm) ? 1 : 0;
    for (uint32_t k = 1u; k < nJobs; k++) {
        if (jobs[k].clipY0 < uMinY) uMinY = jobs[k].clipY0;
        if (jobs[k].clipY1 > uMaxY) uMaxY = jobs[k].clipY1;
        totalBox += (int64_t)(jobs[k].clipX1 - jobs[k].clipX0) * (int64_t)(jobs[k].clipY1 - jobs[k].clipY0);
        if (!jobs[k].useFast) hasIR = 1;
        else if (jobs[k].fastKind == 18u || jobs[k].fastKind == 19u) hasBlur = 1;
    }
    int32_t uRows = uMaxY - uMinY;
    /* Keep multi-core parallelization responsive for IR/blur passes and medium-to-large FastPath layers */
    int64_t minBox  = hasIR ? 2048 : (hasBlur ? 8192 : 32768);
    int32_t minRows = hasIR ? 8    : (hasBlur ? 16   : 32);
    if (totalBox >= minBox && uRows >= minRows && InitSwRastPool(isDwm) && TryEnterCriticalSection(&g_PoolCs)) {
        uint32_t batchCount = (nJobs > HTN11_MAX_BATCH_JOBS) ? HTN11_MAX_BATCH_JOBS : nJobs;
        for (uint32_t k = 0u; k < batchCount; k++) g_CurJobs[k] = &jobs[k];
        g_OpKind = 0u;
        g_NumCurJobs = batchCount;
        int32_t tileStep = (hasIR || hasBlur) ? ((uRows >= 128) ? 16 : 8) : ((uRows >= 256) ? 32 : 16);
        uint32_t wantWorkers = HTN11_NUM_WORKERS;
        if (!hasIR && !hasBlur) {
            if (totalBox < 98304 || uRows < 64)       wantWorkers = 3u;
            else if (totalBox < 262144 || uRows < 128) wantWorkers = 5u;
        } else if (totalBox < 24576 || uRows < 32) {
            wantWorkers = 3u;
        } else if (totalBox < 65536 || uRows < 48) {
            wantWorkers = 5u;
        }
        DispatchTileWork(uMinY, uMaxY, tileStep, wantWorkers);
        for (uint32_t k = 0u; k < batchCount; k++) g_CurJobs[k] = NULL;
        g_NumCurJobs = 0u;
        LeaveCriticalSection(&g_PoolCs);
        return;
    }
#endif
    for (uint32_t k = 0u; k < nJobs; k++) {
        ExecuteTriBand(&jobs[k], jobs[k].clipY0, jobs[k].clipY1, syncScratch);
    }
}

/* =========================================================================
 * Public Entry: Full D3D11 Draw / DrawIndexed / Instanced Execution
 * ========================================================================= */
void Htn11SwRastDraw(
    HTN11_DEVICE *dev,
    int isIndexed,
    uint32_t count,
    uint32_t startLoc,
    int32_t baseVertex,
    uint32_t instanceCount,
    uint32_t startInstance)
{
    if (!dev || count == 0u || instanceCount == 0u) return;

    HTN11_RTV *rtv = dev->BoundRtv[0];
    if (!rtv || rtv->Magic != HTN11_RTV_MAGIC || !rtv->pRes) return;
    HTN11_RESOURCE *rt = rtv->pRes;
    if (rt->Magic != HTN11_RESOURCE_MAGIC || !rt->CpuPtr) return;
    if (!dev->BoundVs || dev->BoundVs->Magic != HTN11_SHADER_MAGIC || !dev->BoundVs->Insns) return;
    if (!dev->BoundPs || dev->BoundPs->Magic != HTN11_SHADER_MAGIC || !dev->BoundPs->Insns) return;

    uint32_t rtFmt = rtv->Format ? rtv->Format : rt->Format;
    uint8_t *rtBase = NULL;
    uint32_t rtW = 0u, rtH = 0u, rtPitch = 0u;
    if (!Htn11GetSubresourceSliceView(rt, rtv->MipSlice, rtv->FirstArraySlice, rtFmt,
                                      &rtBase, &rtW, &rtH, &rtPitch) || rtW == 0u || rtH == 0u) return;

    float vpX = 0.0f, vpY = 0.0f, vpW = (float)rtW, vpH = (float)rtH;
    if (dev->NumViewports > 0u && dev->Viewports[0].Width > 0.0f && dev->Viewports[0].Height > 0.0f) {
        vpX = dev->Viewports[0].TopLeftX;
        vpY = dev->Viewports[0].TopLeftY;
        vpW = dev->Viewports[0].Width;
        vpH = dev->Viewports[0].Height;
    }

    int32_t clipX0 = (int32_t)floorf(vpX);
    int32_t clipY0 = (int32_t)floorf(vpY);
    int32_t clipX1 = (int32_t)ceilf(vpX + vpW);
    int32_t clipY1 = (int32_t)ceilf(vpY + vpH);
    if (clipX0 < 0) clipX0 = 0;
    if (clipY0 < 0) clipY0 = 0;
    if (clipX1 > (int32_t)rtW) clipX1 = (int32_t)rtW;
    if (clipY1 > (int32_t)rtH) clipY1 = (int32_t)rtH;

    int scissorOn = (dev->pRastState && dev->pRastState->Magic == HTN11_RAST_MAGIC)
                        ? dev->pRastState->ScissorEnable : 0;
    if (scissorOn && dev->NumScissors > 0u) {
        if (dev->Scissors[0].left   > clipX0) clipX0 = dev->Scissors[0].left;
        if (dev->Scissors[0].top    > clipY0) clipY0 = dev->Scissors[0].top;
        if (dev->Scissors[0].right  < clipX1) clipX1 = dev->Scissors[0].right;
        if (dev->Scissors[0].bottom < clipY1) clipY1 = dev->Scissors[0].bottom;
    }
    if (clipX0 >= clipX1 || clipY0 >= clipY1) return;

    uint32_t topo  = dev->Topology ? dev->Topology : 4u;

    const uint8_t *ibData = NULL;
    uint32_t ibStride = 2u;
    uint32_t ibMaxElems = 0u;
    if (isIndexed) {
        if (!dev->BoundIb || dev->BoundIb->Magic != HTN11_RESOURCE_MAGIC || !dev->BoundIb->CpuPtr) return;
        ibStride = (dev->IbFormat == 42u) ? 4u : 2u;
        if (dev->IbOffset < dev->BoundIb->TotalSize) {
            ibData     = (const uint8_t *)dev->BoundIb->CpuPtr + dev->IbOffset;
            ibMaxElems = (dev->BoundIb->TotalSize - dev->IbOffset) / ibStride;
        } else {
            return;
        }
    }

    if (count > HTN11_MAX_VTX_CACHE) count = HTN11_MAX_VTX_CACHE;
    if (instanceCount > 512u) instanceCount = 512u;

    HTN11_DRAW_SCRATCH *sc = (HTN11_DRAW_SCRATCH *)dev->DrawScratch;
    if (!sc) {
        HTN11_DRAW_SCRATCH *fresh = (HTN11_DRAW_SCRATCH *)calloc(1u, sizeof(HTN11_DRAW_SCRATCH));
        if (!fresh) return;
#ifdef _WIN32
        if (InterlockedCompareExchangePointer(&dev->DrawScratch, fresh, NULL) != NULL) {
            free(fresh);
            sc = (HTN11_DRAW_SCRATCH *)dev->DrawScratch;
        } else {
            sc = fresh;
        }
#else
        dev->DrawScratch = fresh;
        sc = fresh;
#endif
    }
    int ownedTempSc = 0;
#ifdef _WIN32
    if (InterlockedCompareExchange(&sc->inUse, 1, 0) != 0) {
        sc = (HTN11_DRAW_SCRATCH *)calloc(1u, sizeof(HTN11_DRAW_SCRATCH));
        if (!sc) return;
        ownedTempSc = 1;
    }
#endif

    RAST_VTX *vbuf = (count <= 64u) ? sc->vbuf : (RAST_VTX *)malloc((size_t)count * sizeof(RAST_VTX));
    if (!vbuf) {
        if (ownedTempSc) free(sc);
#ifdef _WIN32
        else InterlockedExchange(&sc->inUse, 0);
#endif
        return;
    }

#ifdef _WIN32
    static int64_t s_QpcFreq = 0;
    int wantTiming = (dev->PresentCnt < 300);
    LARGE_INTEGER drawT0;
    drawT0.QuadPart = 0;
    if (wantTiming) {
        if (s_QpcFreq == 0) {
            LARGE_INTEGER f;
            if (QueryPerformanceFrequency(&f) && f.QuadPart > 0) s_QpcFreq = f.QuadPart;
            else s_QpcFreq = 1;
        }
        QueryPerformanceCounter(&drawT0);
    }
    uint32_t drawAnyFast = 0u, drawAnyIr = 0u;
#endif

    int32_t dX0 = (int32_t)rtW, dY0 = (int32_t)rtH;
    int32_t dX1 = 0, dY1 = 0;

    SM4_VM *vsVm = &sc->vsVm;
    InitVmBindings(vsVm, dev, dev->BoundVs);

    for (uint32_t inst = 0; inst < instanceCount; inst++) {
        uint32_t instId = startInstance + inst;
        uint32_t vcIdx[4] = { 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu };
        uint32_t vcPos[4] = { 0u, 0u, 0u, 0u };
        uint32_t vcNext   = 0u;
        for (uint32_t i = 0; i < count; i++) {
            uint32_t vIdx;
            if (isIndexed) {
                uint32_t ibPos = startLoc + i;
                if (ibPos >= ibMaxElems) vIdx = 0u;
                else if (ibStride == 4u) vIdx = ((const uint32_t *)ibData)[ibPos];
                else                     vIdx = ((const uint16_t *)ibData)[ibPos];
                vIdx = (uint32_t)((int32_t)vIdx + baseVertex);
                int hit = 0;
                for (uint32_t c = 0u; c < 4u; c++) {
                    if (vcIdx[c] == vIdx) {
                        vbuf[i] = vbuf[vcPos[c]];
                        hit = 1;
                        break;
                    }
                }
                if (hit) continue;
                RunVertexShader(vsVm, dev, vIdx, instId, vpX, vpY, vpW, vpH, &vbuf[i]);
                vcIdx[vcNext] = vIdx;
                vcPos[vcNext] = i;
                vcNext = (vcNext + 1u) & 3u;
            } else {
                vIdx = startLoc + i;
                RunVertexShader(vsVm, dev, vIdx, instId, vpX, vpY, vpW, vpH, &vbuf[i]);
            }
        }

        TRI_JOB *jobs = sc->jobs;
        uint32_t nBatch = 0u;
        uint32_t anyFast = 0u, anyIr = 0u;
        uint32_t failMask = 0u;
        if (topo == 4u) {
            for (uint32_t i = 0; i + 2u < count; i += 3u) {
                if (SetupTriJob(dev, rt, rtBase, rtPitch, rtv->MipSlice, rtv->FirstArraySlice,
                                rtFmt, clipX0, clipY0, clipX1, clipY1,
                                &vbuf[i], &vbuf[i + 1u], &vbuf[i + 2u], &jobs[nBatch])) {
                    if (jobs[nBatch].useFast) anyFast = 1u;
                    else { anyIr = 1u; failMask |= jobs[nBatch].failReason; }
                    if (jobs[nBatch].clipX0 < dX0) dX0 = jobs[nBatch].clipX0;
                    if (jobs[nBatch].clipY0 < dY0) dY0 = jobs[nBatch].clipY0;
                    if (jobs[nBatch].clipX1 > dX1) dX1 = jobs[nBatch].clipX1;
                    if (jobs[nBatch].clipY1 > dY1) dY1 = jobs[nBatch].clipY1;
                    if (nBatch > 0u && TryMergeRectJobs(&jobs[nBatch - 1u], &jobs[nBatch],
                                                        clipX0, clipY0, clipX1, clipY1)) {
                        if (jobs[nBatch - 1u].clipX0 >= jobs[nBatch - 1u].clipX1 ||
                            jobs[nBatch - 1u].clipY0 >= jobs[nBatch - 1u].clipY1) {
                            nBatch--;
                        }
                    } else {
                        nBatch++;
                    }
                    if (nBatch == HTN11_MAX_BATCH_JOBS) {
                        SubmitTriJobs(jobs, nBatch, &sc->band);
                        nBatch = 0u;
                    }
                }
            }
        } else if (topo == 5u) {
            for (uint32_t i = 0; i + 2u < count; i++) {
                const RAST_VTX *va = &vbuf[i];
                const RAST_VTX *vb = ((i & 1u) == 0u) ? &vbuf[i + 1u] : &vbuf[i + 2u];
                const RAST_VTX *vc = ((i & 1u) == 0u) ? &vbuf[i + 2u] : &vbuf[i + 1u];
                if (SetupTriJob(dev, rt, rtBase, rtPitch, rtv->MipSlice, rtv->FirstArraySlice,
                                rtFmt, clipX0, clipY0, clipX1, clipY1,
                                va, vb, vc, &jobs[nBatch])) {
                    if (jobs[nBatch].useFast) anyFast = 1u;
                    else { anyIr = 1u; failMask |= jobs[nBatch].failReason; }
                    if (jobs[nBatch].clipX0 < dX0) dX0 = jobs[nBatch].clipX0;
                    if (jobs[nBatch].clipY0 < dY0) dY0 = jobs[nBatch].clipY0;
                    if (jobs[nBatch].clipX1 > dX1) dX1 = jobs[nBatch].clipX1;
                    if (jobs[nBatch].clipY1 > dY1) dY1 = jobs[nBatch].clipY1;
                    if (nBatch > 0u && TryMergeRectJobs(&jobs[nBatch - 1u], &jobs[nBatch],
                                                        clipX0, clipY0, clipX1, clipY1)) {
                        if (jobs[nBatch - 1u].clipX0 >= jobs[nBatch - 1u].clipX1 ||
                            jobs[nBatch - 1u].clipY0 >= jobs[nBatch - 1u].clipY1) {
                            nBatch--;
                        }
                    } else {
                        nBatch++;
                    }
                    if (nBatch == HTN11_MAX_BATCH_JOBS) {
                        SubmitTriJobs(jobs, nBatch, &sc->band);
                        nBatch = 0u;
                    }
                }
            }
        }
        if (nBatch > 0u) SubmitTriJobs(jobs, nBatch, &sc->band);
        if (anyFast) {
            dev->FastDrawCnt++;
#ifdef _WIN32
            drawAnyFast = 1u;
#endif
        }
        if (anyIr) {
            dev->IrDrawCnt++;
#ifdef _WIN32
            drawAnyIr = 1u;
            if (dev->BoundPs->JitCode) dev->JitDrawCnt++;
#endif
            dev->LastIrInsns = (LONG)dev->BoundPs->NumInsns;
            dev->IrFailMask |= (LONG)failMask;
            if (dev->BoundPs->FastPath == 0u && dev->BoundPs->Insns) {
                const HTN11_INSN *pi = (const HTN11_INSN *)dev->BoundPs->Insns;
                uint32_t ops0 = 0u, ops1 = 0u, ops2 = 0u;
                uint32_t n = dev->BoundPs->NumInsns;
                for (uint32_t k = 0u; k < n && k < 12u; k++) {
                    uint32_t b = (uint32_t)(pi[k].op & 0xFFu) << ((k & 3u) * 8u);
                    if (k < 4u)      ops0 |= b;
                    else if (k < 8u) ops1 |= b;
                    else             ops2 |= b;
                }
                /* For <=4-insn unclassified PS, pack operand metadata into unused ops1/ops2 */
                if (n == 4u) {
                    ops1 = (uint32_t)(pi[0].dst.mask & 0xFu) |
                           ((uint32_t)(pi[0].dst.type & 0xFu) << 4) |
                           ((uint32_t)(pi[1].dst.mask & 0xFu) << 8) |
                           ((uint32_t)(pi[1].dst.type & 0xFu) << 12) |
                           ((uint32_t)(pi[2].dst.mask & 0xFu) << 16) |
                           ((uint32_t)(pi[2].dst.type & 0xFu) << 20) |
                           ((uint32_t)(pi[1].src[0].type & 0xFu) << 24) |
                           ((uint32_t)(pi[1].src[1].type & 0xFu) << 28);
                    ops2 = (uint32_t)(pi[0].src[1].swz[0] & 3u) |
                           ((uint32_t)(pi[0].src[1].swz[1] & 3u) << 2) |
                           ((uint32_t)(pi[0].src[1].swz[2] & 3u) << 4) |
                           ((uint32_t)(pi[0].src[1].swz[3] & 3u) << 6) |
                           ((uint32_t)(pi[2].src[0].type & 0xFu) << 8) |
                           ((uint32_t)(pi[0].src[0].type & 0xFu) << 12) |
                           ((uint32_t)(pi[1].src[1].flags & 0xFu) << 16) |
                           ((uint32_t)(pi[2].src[0].flags & 0xFu) << 20) |
                           ((pi[0].texOffU || pi[0].texOffV) ? (1u << 24) : 0u);
                }
                dev->IrFailOps  = (LONG)ops0;
                dev->IrFailOps2 = (LONG)ops1;
                dev->IrFailOps3 = (LONG)ops2;
            }
        }
    }

#ifdef _WIN32
    if (wantTiming && (drawAnyFast || drawAnyIr)) {
        LARGE_INTEGER drawT1;
        QueryPerformanceCounter(&drawT1);
        int64_t dt = drawT1.QuadPart - drawT0.QuadPart;
        if (dt > 0) {
            LONG us = (LONG)((dt * 1000000LL) / s_QpcFreq);
            if (drawAnyIr) dev->IrUs += us;
            else           dev->FastUs += us;
        }
    }
#endif

    if (dX0 < dX1 && dY0 < dY1) {
        Htn11MarkDirty(rt, dX0, dY0, dX1, dY1);
    }

    if (vbuf != sc->vbuf) free(vbuf);
    if (ownedTempSc) free(sc);
#ifdef _WIN32
    else InterlockedExchange(&sc->inUse, 0);
#endif
}

void Htn11ParallelFill32(
    uint8_t *dstBase, uint32_t dstPitch,
    uint32_t x0, uint32_t y0, uint32_t x1, uint32_t y1,
    uint32_t px)
{
    if (!dstBase || x1 <= x0 || y1 <= y0) return;
    uint32_t w = x1 - x0;
#ifdef _WIN32
    uint32_t h = y1 - y0;
    if ((uint64_t)w * (uint64_t)h >= 32768ULL && h >= 64u &&
        InitSwRastPool(0) && TryEnterCriticalSection(&g_PoolCs)) {
        g_OpKind      = 1u;
        g_ParDstBase  = dstBase;
        g_ParDstPitch = dstPitch;
        g_ParDx       = x0;
        g_ParW        = w;
        g_ParFillPx   = px;
        DispatchTileWork((int32_t)y0, (int32_t)y1, 32, (h >= 256u) ? HTN11_NUM_WORKERS : 5u);
        g_OpKind = 0u;
        LeaveCriticalSection(&g_PoolCs);
        return;
    }
#endif
    for (uint32_t y = y0; y < y1; y++) {
        uint32_t *row = (uint32_t *)(dstBase + (size_t)y * dstPitch) + x0;
        FillSolid32Span(row, (int32_t)w, px);
    }
}

void Htn11ParallelCopyRect(
    uint8_t *dstBase, uint32_t dstPitch, uint32_t dx, uint32_t dy,
    const uint8_t *srcBase, uint32_t srcPitch, uint32_t sx, uint32_t sy,
    uint32_t w, uint32_t h, uint32_t bpp, int swapRB)
{
    if (!dstBase || !srcBase || w == 0u || h == 0u || bpp == 0u) return;
#ifdef _WIN32
    if (dstBase != srcBase && (uint64_t)w * (uint64_t)h >= 32768ULL && h >= 64u &&
        InitSwRastPool(0) && TryEnterCriticalSection(&g_PoolCs)) {
        g_OpKind      = 2u;
        g_ParDstBase  = dstBase;
        g_ParSrcBase  = srcBase;
        g_ParDstPitch = dstPitch;
        g_ParSrcPitch = srcPitch;
        g_ParDx       = dx;
        g_ParDy       = dy;
        g_ParSx       = sx;
        g_ParSy       = sy;
        g_ParW        = w;
        g_ParBpp      = bpp;
        g_ParSwapRb   = swapRB;
        DispatchTileWork(0, (int32_t)h, 32, (h >= 256u) ? HTN11_NUM_WORKERS : 5u);
        g_OpKind = 0u;
        LeaveCriticalSection(&g_PoolCs);
        return;
    }
#endif
    size_t rowBytes = (size_t)w * (size_t)bpp;
    for (uint32_t y = 0; y < h; y++) {
        if (swapRB && bpp == 4u) {
            uint32_t       *dRow = (uint32_t *)(dstBase + (size_t)(dy + y) * dstPitch) + dx;
            const uint32_t *sRow = (const uint32_t *)(srcBase + (size_t)(sy + y) * srcPitch) + sx;
            CopySwapRbSpan(dRow, sRow, (int32_t)w, 0);
        } else {
            uint8_t       *dRow = dstBase + (size_t)(dy + y) * dstPitch + (size_t)dx * bpp;
            const uint8_t *sRow = srcBase + (size_t)(sy + y) * srcPitch + (size_t)sx * bpp;
            memmove(dRow, sRow, rowBytes);
        }
    }
}
