// SPDX-License-Identifier: BSD-2-Clause-Patent
// TpmBigNum math backend: OpenSSL BIGNUM arithmetic only. Elliptic-curve
// point arithmetic is done here on top of BIGNUM (BnToOsslLiteMath.c), so no
// OpenSSL EC_GROUP, RAND or error state is ever created. Every allocation
// made during a command is released before the command returns; the runtime
// driver relies on that when firmware memory is remapped by the OS.
#ifndef BN_TO_OSSL_LITE_MATH_H_
#define BN_TO_OSSL_LITE_MATH_H_

#define MATH_LIB_OSSL_LITE

#if !defined(MATH_LIB_TPMBIGNUM)
#  error this interface expects to be used from TpmBigNum
#endif

#include <BnValues.h>

// Opaque OpenSSL types; only BnToOsslLiteMath.c includes <openssl/bn.h>.
struct bignum_ctx;

typedef struct
{
    const TPMBN_ECC_CURVE_CONSTANTS* C;    // the TPM curve values
    struct bignum_ctx*               CTX;  // scratch numbers for this curve
} OSSL_LITE_CURVE_DATA;

typedef OSSL_LITE_CURVE_DATA bigCurveData;

TPM_INLINE const TPMBN_ECC_CURVE_CONSTANTS* AccessCurveConstants(
    const bigCurveData* E)
{
    return E->C;
}

#define MathLibSimulationEnd()

#endif  // BN_TO_OSSL_LITE_MATH_H_
