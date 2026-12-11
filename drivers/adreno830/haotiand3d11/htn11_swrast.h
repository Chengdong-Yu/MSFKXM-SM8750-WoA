/* SPDX-License-Identifier: BSD-2-Clause-Patent
 *
 * htn11_swrast.h - Native D3D11 SM4.0/SM5.0 DXBC Shader VM & Triangle Rasterizer
 *                  for Haotian Native DirectX 11 UMD (haotiand3d11.dll).
 *
 * Executes actual D3D11 vertex & pixel shader bytecode (SM4/SM5 tokenized format),
 * input assembler vertex/index fetch, viewport/scissor clipping, perspective-correct
 * attribute interpolation, 2D texture sampling (BGRA/RGBA/A8/R8/R16F/RGBA16F/BC1..3),
 * and full D3D11_1 Output Merger alpha/color blending.
 */
#ifndef HTN11_SWRAST_H
#define HTN11_SWRAST_H

#include "haotiand3d11.h"

/* =========================================================================
 * SM4/SM5 Bytecode Token Definitions (Official D3D11 Tokenized Program Format)
 * ========================================================================= */
#define SM4_OP_ADD                  0u
#define SM4_OP_AND                  1u
#define SM4_OP_BREAK                2u
#define SM4_OP_BREAKC               3u
#define SM4_OP_CALL                 4u
#define SM4_OP_CALLC                5u
#define SM4_OP_CASE                 6u
#define SM4_OP_CONTINUE             7u
#define SM4_OP_CONTINUEC            8u
#define SM4_OP_CUT                  9u
#define SM4_OP_DEFAULT              10u
#define SM4_OP_DERIV_RTX            11u
#define SM4_OP_DERIV_RTY            12u
#define SM4_OP_DISCARD              13u
#define SM4_OP_DIV                  14u
#define SM4_OP_DP2                  15u
#define SM4_OP_DP3                  16u
#define SM4_OP_DP4                  17u
#define SM4_OP_ELSE                 18u
#define SM4_OP_EMIT                 19u
#define SM4_OP_EMITTHENCUT          20u
#define SM4_OP_ENDIF                21u
#define SM4_OP_ENDLOOP              22u
#define SM4_OP_ENDSWITCH            23u
#define SM4_OP_EQ                   24u
#define SM4_OP_EXP                  25u
#define SM4_OP_FRC                  26u
#define SM4_OP_FTOI                 27u
#define SM4_OP_FTOU                 28u
#define SM4_OP_GE                   29u
#define SM4_OP_IADD                 30u
#define SM4_OP_IF                   31u
#define SM4_OP_IEQ                  32u
#define SM4_OP_IGE                  33u
#define SM4_OP_ILT                  34u
#define SM4_OP_IMAD                 35u
#define SM4_OP_IMAX                 36u
#define SM4_OP_IMIN                 37u
#define SM4_OP_IMUL                 38u
#define SM4_OP_INE                  39u
#define SM4_OP_INEG                 40u
#define SM4_OP_ISHL                 41u
#define SM4_OP_ISHR                 42u
#define SM4_OP_ITOF                 43u
#define SM4_OP_LABEL                44u
#define SM4_OP_LD                   45u
#define SM4_OP_LD_MS                46u
#define SM4_OP_LOG                  47u
#define SM4_OP_LOOP                 48u
#define SM4_OP_LT                   49u
#define SM4_OP_MAD                  50u
#define SM4_OP_MIN                  51u
#define SM4_OP_MAX                  52u
#define SM4_OP_CUSTOMDATA           53u
#define SM4_OP_MOV                  54u
#define SM4_OP_MOVC                 55u
#define SM4_OP_MUL                  56u
#define SM4_OP_NE                   57u
#define SM4_OP_NOP                  58u
#define SM4_OP_NOT                  59u
#define SM4_OP_OR                   60u
#define SM4_OP_RESINFO              61u
#define SM4_OP_RET                  62u
#define SM4_OP_RETC                 63u
#define SM4_OP_ROUND_NE             64u
#define SM4_OP_ROUND_NI             65u
#define SM4_OP_ROUND_PI             66u
#define SM4_OP_ROUND_Z              67u
#define SM4_OP_RSQ                  68u
#define SM4_OP_SAMPLE               69u
#define SM4_OP_SAMPLE_C             70u
#define SM4_OP_SAMPLE_C_LZ          71u
#define SM4_OP_SAMPLE_L             72u
#define SM4_OP_SAMPLE_D             73u
#define SM4_OP_SAMPLE_B             74u
#define SM4_OP_SQRT                 75u
#define SM4_OP_SWITCH               76u
#define SM4_OP_SINCOS               77u
#define SM4_OP_UDIV                 78u
#define SM4_OP_ULT                  79u
#define SM4_OP_UGE                  80u
#define SM4_OP_UMUL                 81u
#define SM4_OP_UMAD                 82u
#define SM4_OP_UMAX                 83u
#define SM4_OP_UMIN                 84u
#define SM4_OP_USHR                 85u
#define SM4_OP_UTOF                 86u
#define SM4_OP_XOR                  87u
#define SM4_OP_DCL_RESOURCE         88u
#define SM4_OP_DCL_CONSTANT_BUFFER  89u
#define SM4_OP_DCL_SAMPLER          90u
#define SM4_OP_DCL_INDEX_RANGE      91u
#define SM4_OP_DCL_GS_OUTPUT_TOP    92u
#define SM4_OP_DCL_GS_INPUT_PRIM    93u
#define SM4_OP_DCL_MAX_OUT_VTX      94u
#define SM4_OP_DCL_INPUT            95u
#define SM4_OP_DCL_INPUT_SGV        96u
#define SM4_OP_DCL_INPUT_SIV        97u
#define SM4_OP_DCL_INPUT_PS         98u
#define SM4_OP_DCL_INPUT_PS_SGV     99u
#define SM4_OP_DCL_INPUT_PS_SIV     100u
#define SM4_OP_DCL_OUTPUT           101u
#define SM4_OP_DCL_OUTPUT_SGV       102u
#define SM4_OP_DCL_OUTPUT_SIV       103u
#define SM4_OP_DCL_TEMPS            104u
#define SM4_OP_DCL_INDEXABLE_TEMP   105u
#define SM4_OP_DCL_GLOBAL_FLAGS     106u
#define SM5_OP_DERIV_RTX_COARSE     122u
#define SM5_OP_DERIV_RTX_FINE       123u
#define SM5_OP_DERIV_RTY_COARSE     124u
#define SM5_OP_DERIV_RTY_FINE       125u
#define SM5_OP_RCP                  129u
#define SM5_OP_F32TOF16             130u
#define SM5_OP_F16TOF32             131u
#define SM5_OP_BFREV                141u
#define SM5_OP_COUNTBITS            134u
#define SM5_OP_FIRSTBIT_HI          135u
#define SM5_OP_FIRSTBIT_LO          136u
#define SM5_OP_FIRSTBIT_SHI         137u
#define SM5_OP_UBFE                 138u
#define SM5_OP_IBFE                 139u
#define SM5_OP_BFI                  140u
#define SM5_OP_LD_STRUCTURED        167u
#define SM5_OP_DCL_RES_STRUCTURED   162u

/* Operand Types (D3D10_SB_OPERAND_TYPE) */
#define SM4_OPERAND_TEMP            0u
#define SM4_OPERAND_INPUT           1u
#define SM4_OPERAND_OUTPUT          2u
#define SM4_OPERAND_INDEXABLE_TEMP  3u
#define SM4_OPERAND_IMMEDIATE32     4u
#define SM4_OPERAND_IMMEDIATE64     5u
#define SM4_OPERAND_SAMPLER         6u
#define SM4_OPERAND_RESOURCE        7u
#define SM4_OPERAND_CONSTANT_BUFFER 8u
#define SM4_OPERAND_IMMEDIATE_CB    9u
#define SM4_OPERAND_LABEL           10u
#define SM4_OPERAND_PRIM_ID         11u
#define SM4_OPERAND_OUTPUT_DEPTH    12u
#define SM4_OPERAND_NULL            13u
#define SM4_OPERAND_RASTERIZER      14u
#define SM4_OPERAND_OUT_COV_MASK    15u

#define HTN11_MAX_REGS              32u
#define HTN11_MAX_TEMPS             64u
#define HTN11_MAX_IDX_TEMP_LEN      128u
#define HTN11_MAX_ICB_VECS          256u
#define HTN11_MAX_VTX_CACHE         16384u

typedef struct _HTN11_VEC4 {
    union {
        float    f[4];
        int32_t  i[4];
        uint32_t u[4];
    };
} HTN11_VEC4;

void Htn11SwRastDraw(
    HTN11_DEVICE *dev,
    int isIndexed,
    uint32_t count,
    uint32_t startLoc,
    int32_t baseVertex,
    uint32_t instanceCount,
    uint32_t startInstance);

void Htn11ParseShaderBytecode(
    HTN11_SHADER *sh,
    const uint32_t *pCode,
    const D3D10DDIARG_STAGE_IO_SIGNATURES *pSigs);

void Htn11FreeShaderIR(HTN11_SHADER *sh);

void Htn11SwRastFreeDeviceScratch(HTN11_DEVICE *dev);

void Htn11ParallelFill32(
    uint8_t *dstBase, uint32_t dstPitch,
    uint32_t x0, uint32_t y0, uint32_t x1, uint32_t y1,
    uint32_t px);

void Htn11ParallelCopyRect(
    uint8_t *dstBase, uint32_t dstPitch, uint32_t dx, uint32_t dy,
    const uint8_t *srcBase, uint32_t srcPitch, uint32_t sx, uint32_t sy,
    uint32_t w, uint32_t h, uint32_t bpp, int swapRB);

#endif /* HTN11_SWRAST_H */
