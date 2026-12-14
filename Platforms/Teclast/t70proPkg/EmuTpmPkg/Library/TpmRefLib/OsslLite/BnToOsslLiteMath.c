// SPDX-License-Identifier: BSD-2-Clause-Patent
// TpmBigNum backend on OpenSSL BIGNUM. Integer functions follow the shape of
// the ms-tpm-20-ref OpenSSL backend (cryptolibs/Ossl/BnToOsslMath.c, BSD-2,
// Copyright Microsoft Corporation, see LICENSE-ms-tpm-20-ref.txt). The elliptic
// curve functions are new: Jacobian coordinates over BIGNUM, so OpenSSL's EC,
// RAND (blinding) and error state are never used.
//
// Contract with the runtime driver: every BN_CTX and BIGNUM made here is freed
// before the function returns; nothing is cached between calls.
#include "TpmBigNum.h"

#if defined(EMU_TPM_FIRMWARE)
// Matches the configuration OpensslLib is compiled with (CrtLibSupport.h).
#  define CONFIG_HEADER_BN_H
#  define SIXTY_FOUR_BIT
#endif
#include <openssl/bn.h>

#ifdef MATH_LIB_OSSL_LITE

// OpenSSL 1.1 and later keep BIGNUM opaque; the layout has not changed since
// 1.1.0 and is checked at start-up by BnMathLibraryCompatibilityCheck().
struct bignum_st
{
    BN_ULONG* d;
    int       top;
    int       dmax;
    int       neg;
    int       flags;
};

typedef char OsslLiteWordCheck[sizeof(BN_ULONG) == sizeof(crypt_uword_t) ? 1 : -1];

// A read-only BIGNUM view of a TPM number. The TPM keeps the words; OpenSSL
// must never resize or free them.
static const BIGNUM* View(BIGNUM* view, bigConst value)
{
    int top;
    if(value == NULL)
        FAIL(FATAL_ERROR_PARAMETER);
    top = (int)value->size;
    while(top > 0 && value->d[top - 1] == 0)
        top--;
    view->d     = (BN_ULONG*)&value->d[0];
    view->top   = top;
    view->dmax  = (int)value->allocated;
    view->neg   = 0;
    view->flags = BN_FLG_STATIC_DATA;
    return view;
}

static BOOL ToTpm(bigNum out, const BIGNUM* in)
{
    int i;
    if(out == NULL)
        return TRUE;
    if(in == NULL || in->neg || (unsigned)in->top > BnGetAllocated(out))
        return FALSE;
    for(i = 0; i < in->top; i++)
        out->d[i] = (crypt_uword_t)in->d[i];
    BnSetTop(out, (crypt_uword_t)in->top);
    return TRUE;
}

// A context with one frame started; NULL only when memory is exhausted.
static BN_CTX* Enter(void)
{
    BN_CTX* ctx = BN_CTX_new();
    if(ctx == NULL)
        FAIL(FATAL_ERROR_ALLOCATION);
    BN_CTX_start(ctx);
    return ctx;
}

static void Leave(BN_CTX* ctx)
{
    BN_CTX_end(ctx);
    BN_CTX_free(ctx);
}

static BIGNUM* Temp(BN_CTX* ctx)
{
    BIGNUM* bn = BN_CTX_get(ctx);
    if(bn == NULL)
        FAIL(FATAL_ERROR_ALLOCATION);
    return bn;
}

LIB_EXPORT int BnSupportLibInit(void)
{
    return TRUE;
}

#if LIBRARY_COMPATIBILITY_CHECK
BOOL BnMathLibraryCompatibilityCheck(void)
{
    static const BYTE test[] = {0x1F, 0x1E, 0x1D, 0x1C, 0x1B, 0x1A, 0x19, 0x18,
                                0x17, 0x16, 0x15, 0x14, 0x13, 0x12, 0x11, 0x10,
                                0x0F, 0x0E, 0x0D, 0x0C, 0x0B, 0x0A, 0x09, 0x08,
                                0x07, 0x06, 0x05, 0x04, 0x03, 0x02, 0x01, 0x00};
    BN_CTX*       ctx  = Enter();
    BIGNUM*       ossl = Temp(ctx);
    BOOL          OK   = TRUE;
    crypt_uword_t i;
    BN_VAR(tpm, sizeof(test) * 8);
    BnFromBytes(tpm, test, sizeof(test));
    if(BN_bin2bn(test, sizeof(test), ossl) == NULL || ossl->top != (int)tpm->size)
        OK = FALSE;
    for(i = 0; OK && i < tpm->size; i++)
        OK = (ossl->d[i] == tpm->d[i]);
    Leave(ctx);
    return OK;
}
#endif

LIB_EXPORT BOOL BnModMult(bigNum result, bigConst op1, bigConst op2, bigConst modulus)
{
    BN_CTX* ctx = Enter();
    BIGNUM  v1, v2, vm;
    BIGNUM* r  = Temp(ctx);
    BOOL    OK = BN_mod_mul(r, View(&v1, op1), View(&v2, op2), View(&vm, modulus), ctx)
              && ToTpm(result, r);
    Leave(ctx);
    return OK;
}

LIB_EXPORT BOOL BnMult(bigNum result, bigConst multiplicand, bigConst multiplier)
{
    BN_CTX* ctx = Enter();
    BIGNUM  va, vb;
    BIGNUM* r  = Temp(ctx);
    BOOL    OK = BN_mul(r, View(&va, multiplicand), View(&vb, multiplier), ctx)
              && ToTpm(result, r);
    Leave(ctx);
    return OK;
}

LIB_EXPORT BOOL BnDiv(
    bigNum quotient, bigNum remainder, bigConst dividend, bigConst divisor)
{
    BN_CTX* ctx;
    BIGNUM  vd, vs;
    BIGNUM *q, *r;
    BOOL    OK;
    if(BnEqualZero(divisor))
        FAIL(FATAL_ERROR_DIVIDE_ZERO);
    ctx = Enter();
    q   = Temp(ctx);
    r   = Temp(ctx);
    OK  = BN_div(q, r, View(&vd, dividend), View(&vs, divisor), ctx)
         && ToTpm(quotient, q) && ToTpm(remainder, r);
    Leave(ctx);
    return OK;
}

#if ALG_RSA
LIB_EXPORT BOOL BnGcd(bigNum gcd, bigConst number1, bigConst number2)
{
    BN_CTX* ctx = Enter();
    BIGNUM  v1, v2;
    BIGNUM* r  = Temp(ctx);
    BOOL    OK = BN_gcd(r, View(&v1, number1), View(&v2, number2), ctx) && ToTpm(gcd, r);
    Leave(ctx);
    return OK;
}

LIB_EXPORT BOOL BnModExp(
    bigNum result, bigConst number, bigConst exponent, bigConst modulus)
{
    BN_CTX* ctx = Enter();
    BIGNUM  vn, ve, vm;
    BIGNUM* r = Temp(ctx);
    BOOL    OK;
    View(&ve, exponent);
    View(&vm, modulus);
    // Private exponents only ever meet odd moduli (RSA n, p, q); use the
    // constant-time ladder there. Even moduli take OpenSSL's generic path.
    if(BN_is_odd(&vm))
        ve.flags |= BN_FLG_CONSTTIME;
    OK = BN_mod_exp(r, View(&vn, number), &ve, &vm, ctx) && ToTpm(result, r);
    Leave(ctx);
    return OK;
}
#endif  // ALG_RSA

LIB_EXPORT BOOL BnModInverse(bigNum result, bigConst number, bigConst modulus)
{
    BN_CTX* ctx = Enter();
    BIGNUM  vn, vm;
    BIGNUM* r  = Temp(ctx);
    BOOL    OK = BN_mod_inverse(r, View(&vn, number), View(&vm, modulus), ctx) != NULL
              && ToTpm(result, r);
    Leave(ctx);
    return OK;
}

#if ALG_ECC
// Jacobian point (X/Z^2, Y/Z^3); Z == 0 is the point at infinity.
typedef struct
{
    BIGNUM* X;
    BIGNUM* Y;
    BIGNUM* Z;
} JPOINT;

typedef struct
{
    BN_CTX*       ctx;
    const BIGNUM* p;
    const BIGNUM* a;
    BIGNUM        vp, va;
} FIELD;

static void JInit(JPOINT* P, BN_CTX* ctx)
{
    P->X = Temp(ctx);
    P->Y = Temp(ctx);
    P->Z = Temp(ctx);
}

static BOOL JCopy(JPOINT* R, const JPOINT* P)
{
    return BN_copy(R->X, P->X) && BN_copy(R->Y, P->Y) && BN_copy(R->Z, P->Z);
}

static BOOL JFromAffine(JPOINT* R, pointConst S)
{
    BIGNUM vx, vy;
    return BN_copy(R->X, View(&vx, S->x)) && BN_copy(R->Y, View(&vy, S->y))
           && BN_one(R->Z);
}

#  define MUL(r, x, y) BN_mod_mul((r), (x), (y), F->p, F->ctx)
#  define SQR(r, x)    BN_mod_sqr((r), (x), F->p, F->ctx)
#  define ADD(r, x, y) BN_mod_add((r), (x), (y), F->p, F->ctx)
#  define SUB(r, x, y) BN_mod_sub((r), (x), (y), F->p, F->ctx)

// R = 2P (R may be P).
static BOOL JDouble(const FIELD* F, JPOINT* R, const JPOINT* P)
{
    BIGNUM *xx, *yy, *yyyy, *zz, *s, *m, *t;
    BOOL    OK;
    if(BN_is_zero(P->Z) || BN_is_zero(P->Y))
        return BN_zero(R->Z), TRUE;
    BN_CTX_start(F->ctx);
    xx   = Temp(F->ctx);
    yy   = Temp(F->ctx);
    yyyy = Temp(F->ctx);
    zz   = Temp(F->ctx);
    s    = Temp(F->ctx);
    m    = Temp(F->ctx);
    t    = Temp(F->ctx);
    OK   = SQR(xx, P->X) && SQR(yy, P->Y) && SQR(yyyy, yy) && SQR(zz, P->Z)
         // S = 4*X*YY
         && MUL(s, P->X, yy) && ADD(s, s, s) && ADD(s, s, s)
         // M = 3*XX + a*ZZ^2
         && SQR(t, zz) && MUL(t, t, F->a) && ADD(m, xx, xx) && ADD(m, m, xx)
         && ADD(m, m, t)
         // Z3 = 2*Y*Z (before Y and Z are overwritten)
         && MUL(t, P->Y, P->Z) && ADD(R->Z, t, t)
         // X3 = M^2 - 2S
         && SQR(t, m) && SUB(t, t, s) && SUB(R->X, t, s)
         // Y3 = M*(S - X3) - 8*YYYY
         && SUB(t, s, R->X) && MUL(t, m, t) && ADD(yyyy, yyyy, yyyy)
         && ADD(yyyy, yyyy, yyyy) && ADD(yyyy, yyyy, yyyy) && SUB(R->Y, t, yyyy);
    BN_CTX_end(F->ctx);
    return OK;
}

// R = P + Q (R may alias either input).
static BOOL JAdd(const FIELD* F, JPOINT* R, const JPOINT* P, const JPOINT* Q)
{
    BIGNUM *z1z1, *z2z2, *u1, *u2, *s1, *s2, *h, *r, *hh, *hhh, *v, *t;
    BOOL    OK;
    if(BN_is_zero(P->Z))
        return JCopy(R, Q);
    if(BN_is_zero(Q->Z))
        return JCopy(R, P);
    BN_CTX_start(F->ctx);
    z1z1 = Temp(F->ctx);
    z2z2 = Temp(F->ctx);
    u1   = Temp(F->ctx);
    u2   = Temp(F->ctx);
    s1   = Temp(F->ctx);
    s2   = Temp(F->ctx);
    h    = Temp(F->ctx);
    r    = Temp(F->ctx);
    hh   = Temp(F->ctx);
    hhh  = Temp(F->ctx);
    v    = Temp(F->ctx);
    t    = Temp(F->ctx);
    OK   = SQR(z1z1, P->Z) && SQR(z2z2, Q->Z) && MUL(u1, P->X, z2z2)
         && MUL(u2, Q->X, z1z1) && MUL(s1, P->Y, Q->Z) && MUL(s1, s1, z2z2)
         && MUL(s2, Q->Y, P->Z) && MUL(s2, s2, z1z1);
    if(OK && BN_cmp(u1, u2) == 0)
    {
        // Same x: either P == Q (double) or P == -Q (infinity).
        if(BN_cmp(s1, s2) == 0)
            OK = JDouble(F, R, P);
        else
            BN_zero(R->Z);
        BN_CTX_end(F->ctx);
        return OK;
    }
    OK = OK && SUB(h, u2, u1) && SUB(r, s2, s1) && SQR(hh, h) && MUL(hhh, h, hh)
         && MUL(v, u1, hh)
         // Z3 = Z1*Z2*H (inputs are still intact here)
         && MUL(t, P->Z, Q->Z) && MUL(R->Z, t, h)
         // X3 = R^2 - HHH - 2V
         && SQR(t, r) && SUB(t, t, hhh) && SUB(t, t, v) && SUB(R->X, t, v)
         // Y3 = R*(V - X3) - S1*HHH
         && SUB(t, v, R->X) && MUL(t, r, t) && MUL(s1, s1, hhh) && SUB(R->Y, t, s1);
    BN_CTX_end(F->ctx);
    return OK;
}

// R = [d]P, left to right. R must not alias P.
static BOOL JMult(const FIELD* F, JPOINT* R, const JPOINT* P, const BIGNUM* d)
{
    int bit;
    BN_zero(R->Z);
    for(bit = BN_num_bits(d) - 1; bit >= 0; bit--)
    {
        if(!JDouble(F, R, R))
            return FALSE;
        if(BN_is_bit_set(d, bit) && !JAdd(F, R, R, P))
            return FALSE;
    }
    return TRUE;
}

// Write the affine form of P into R; FALSE (and R->z = 0) for infinity.
static BOOL JToTpm(const FIELD* F, bigPoint R, const JPOINT* P)
{
    BIGNUM *zi, *zi2, *x, *y;
    BOOL    OK;
    if(BN_is_zero(P->Z))
    {
        BnSetWord(R->z, 0);
        return FALSE;
    }
    BN_CTX_start(F->ctx);
    zi  = Temp(F->ctx);
    zi2 = Temp(F->ctx);
    x   = Temp(F->ctx);
    y   = Temp(F->ctx);
    OK  = BN_mod_inverse(zi, P->Z, F->p, F->ctx) != NULL && SQR(zi2, zi)
         && MUL(x, P->X, zi2) && MUL(zi2, zi2, zi) && MUL(y, P->Y, zi2)
         && ToTpm(R->x, x) && ToTpm(R->y, y);
    BN_CTX_end(F->ctx);
    if(!OK)
        FAIL(FATAL_ERROR_INTERNAL);
    BnSetWord(R->z, 1);
    return TRUE;
}

#  undef MUL
#  undef SQR
#  undef ADD
#  undef SUB

static void FieldInit(FIELD* F, const bigCurveData* E)
{
    F->ctx = E->CTX;
    F->p   = View(&F->vp, E->C->prime);
    F->a   = View(&F->va, E->C->a);
}

LIB_EXPORT bigCurveData* BnCurveInitialize(bigCurveData* E, TPM_ECC_CURVE curveId)
{
    const TPMBN_ECC_CURVE_CONSTANTS* C = BnGetCurveData(curveId);
    if(C == NULL || E == NULL)
        return NULL;
    E->C   = C;
    E->CTX = BN_CTX_new();
    if(E->CTX == NULL)
        FAIL(FATAL_ERROR_ALLOCATION);
    return E;
}

LIB_EXPORT void BnCurveFree(bigCurveData* E)
{
    if(E != NULL && E->CTX != NULL)
    {
        BN_CTX_free(E->CTX);
        E->CTX = NULL;
    }
}

LIB_EXPORT BOOL BnEccModMult(bigPoint R, pointConst S, bigConst d, const bigCurveData* E)
{
    FIELD  F;
    JPOINT P, Q;
    BIGNUM vd;
    BOOL   OK;
    FieldInit(&F, E);
    if(S == NULL)
        S = (pointConst) & (AccessCurveConstants(E)->base);
    BN_CTX_start(F.ctx);
    JInit(&P, F.ctx);
    JInit(&Q, F.ctx);
    OK = JFromAffine(&P, S) && JMult(&F, &Q, &P, View(&vd, d));
    if(!OK)
        FAIL(FATAL_ERROR_INTERNAL);
    OK = JToTpm(&F, R, &Q);
    BN_CTX_end(F.ctx);
    return OK;
}

LIB_EXPORT BOOL BnEccModMult2(bigPoint            R,
                              pointConst          S,
                              bigConst            d,
                              pointConst          Q,
                              bigConst            u,
                              const bigCurveData* E)
{
    FIELD  F;
    JPOINT P1, P2, A, B;
    BIGNUM vd, vu;
    BOOL   OK;
    FieldInit(&F, E);
    if(S == NULL)
        S = (pointConst) & (AccessCurveConstants(E)->base);
    BN_CTX_start(F.ctx);
    JInit(&P1, F.ctx);
    JInit(&P2, F.ctx);
    JInit(&A, F.ctx);
    JInit(&B, F.ctx);
    OK = JFromAffine(&P1, S) && JFromAffine(&P2, Q) && JMult(&F, &A, &P1, View(&vd, d))
         && JMult(&F, &B, &P2, View(&vu, u)) && JAdd(&F, &A, &A, &B);
    if(!OK)
        FAIL(FATAL_ERROR_INTERNAL);
    OK = JToTpm(&F, R, &A);
    BN_CTX_end(F.ctx);
    return OK;
}

LIB_EXPORT BOOL BnEccAdd(bigPoint R, pointConst S, pointConst Q, const bigCurveData* E)
{
    FIELD  F;
    JPOINT A, B;
    BOOL   OK;
    FieldInit(&F, E);
    BN_CTX_start(F.ctx);
    JInit(&A, F.ctx);
    JInit(&B, F.ctx);
    OK = JFromAffine(&A, S) && JFromAffine(&B, Q) && JAdd(&F, &A, &A, &B);
    if(!OK)
        FAIL(FATAL_ERROR_INTERNAL);
    OK = JToTpm(&F, R, &A);
    BN_CTX_end(F.ctx);
    return OK;
}
#endif  // ALG_ECC

#endif  // MATH_LIB_OSSL_LITE
