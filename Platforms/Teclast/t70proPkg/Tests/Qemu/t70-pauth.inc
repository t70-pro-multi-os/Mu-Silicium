/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* This service is used only by the TCG PAuth configuration of t70-test.
 * QEMU carries out the ARM authentication instructions. The monitor keeps
 * privileged keys separate from the user keys selected by the XNU scheduler.
 */
enum {
    T70_PAC_INIT = 0xc2005400u,
    T70_PAC_DEFAULTS,
    T70_PAC_SET_ROP,
    T70_PAC_SET_JOP,
    T70_PAC_USER_SIGNING,
};

enum { T70_PAC_IA, T70_PAC_IB, T70_PAC_DA, T70_PAC_DB, T70_PAC_GA, T70_PAC_KEYS };

typedef struct {
    ARMPACKey user[T70_PAC_KEYS];
    ARMPACKey signing[T70_PAC_KEYS];
    uint64_t jop;
    uint64_t rop;
    bool ready;
    bool sign_user_data;
} T70PauthCPU;

typedef struct {
    uint8_t seed[32];
    ARMPACKey kernel[T70_PAC_KEYS];
    uint64_t default_jop;
    uint64_t default_rop;
    T70PauthCPU vcpu[T70_CPUS];
} T70PauthState;

static ARMPACKey t70_pauth_derive(const uint8_t seed[32], bool user,
                                 unsigned key, uint64_t selector)
{
    uint8_t input[24] = "T70 QEMU PAuth";
    uint8_t digest[32];
    uint8_t *output = digest;
    size_t n = sizeof(digest);
    QCryptoHmac *hmac = qcrypto_hmac_new(QCRYPTO_HASH_ALGO_SHA256,
                                        seed, 32, &error_fatal);
    ARMPACKey result;

    input[14] = user;
    input[15] = key;
    stq_le_p(input + 16, selector);
    qcrypto_hmac_bytes(hmac, (const char *)input, sizeof(input), &output, &n,
                       &error_fatal);
    qcrypto_hmac_free(hmac);
    result.lo = ldq_le_p(digest);
    result.hi = ldq_le_p(digest + 8);
    return result;
}

static void t70_pauth_user_keys(T70PauthState *state, T70PauthCPU *slot)
{
    for (unsigned k = 0; k < T70_PAC_KEYS; k++) {
        const uint64_t selector = k == T70_PAC_IB ? slot->rop : slot->jop;
        slot->user[k] = t70_pauth_derive(state->seed, true, k, selector);
    }
}

static void t70_pauth_select_keys(ARMCPU *cpu, void *opaque)
{
    T70PauthState *state = opaque;
    unsigned index = CPU(cpu)->cpu_index;
    T70PauthCPU *slot = &state->vcpu[index];
    CPUARMState *env = &cpu->env;
    unsigned el = arm_current_el(env);
    const ARMPACKey *keys;

    if (!slot->ready) {
        return;
    }
    keys = el == 0 ? slot->user :
        (el == 1 && slot->sign_user_data ? slot->signing : state->kernel);
    env->keys.apia = keys[T70_PAC_IA];
    env->keys.apib = keys[T70_PAC_IB];
    env->keys.apda = keys[T70_PAC_DA];
    env->keys.apdb = keys[T70_PAC_DB];
    env->keys.apga = keys[T70_PAC_GA];
}

static void t70_pauth_reset(T70PauthState *state)
{
    memset(state, 0, sizeof(*state));
    qcrypto_random_bytes(state->seed, sizeof(state->seed), &error_fatal);
    qcrypto_random_bytes(&state->default_jop, sizeof(state->default_jop),
                         &error_fatal);
    qcrypto_random_bytes(&state->default_rop, sizeof(state->default_rop),
                         &error_fatal);
    state->default_jop |= 1;
    state->default_rop |= 1;
    for (unsigned k = 0; k < T70_PAC_KEYS; k++) {
        state->kernel[k] = t70_pauth_derive(state->seed, false, k, 0);
    }
}

static bool t70_pauth_call(T70PauthState *state, CPUARMState *env)
{
    unsigned index = CPU(env_archcpu(env))->cpu_index;
    uint64_t *x = env->xregs;
    uint64_t fn = x[0];

    if (fn < T70_PAC_INIT || fn > T70_PAC_USER_SIGNING) {
        return false;
    }
    x[0] = UINT64_MAX;
    if (!state || arm_current_el(env) != 1 || index >= T70_CPUS) {
        return true;
    }

    T70PauthCPU *slot = &state->vcpu[index];
    if (!slot->ready && fn != T70_PAC_INIT) {
        return true;
    }
    switch (fn) {
    case T70_PAC_INIT:
        slot->sign_user_data = false;
        slot->ready = true;
        slot->jop = state->default_jop;
        slot->rop = state->default_rop;
        t70_pauth_user_keys(state, slot);
        break;
    case T70_PAC_DEFAULTS:
        x[2] = state->default_rop;
        x[3] = state->default_jop;
        break;
    case T70_PAC_SET_ROP:
        if (slot->sign_user_data) {
            return true;
        }
        slot->rop = x[1];
        slot->user[T70_PAC_IB] =
            t70_pauth_derive(state->seed, true, T70_PAC_IB, slot->rop);
        break;
    case T70_PAC_SET_JOP:
        if (slot->sign_user_data) {
            return true;
        }
        slot->jop = x[1];
        t70_pauth_user_keys(state, slot);
        break;
    case T70_PAC_USER_SIGNING:
        /* XNU signs user pointers on behalf of the task without changing
         * the privileged return-address key. The signing routine masks
         * IRQ/FIQ and uses direct calls throughout this critical section. */
        if (x[1] > 1 || (bool)x[1] == slot->sign_user_data ||
            (env->daif & (PSTATE_I | PSTATE_F)) != (PSTATE_I | PSTATE_F)) {
            return true;
        }
        if (x[1]) {
            memcpy(slot->signing, state->kernel, sizeof(slot->signing));
            for (unsigned k = 0; k < T70_PAC_KEYS; k++) {
                if (k != T70_PAC_IB) {
                    slot->signing[k] = t70_pauth_derive(state->seed, true,
                                                       k, x[2]);
                }
            }
        }
        slot->sign_user_data = x[1];
        break;
    }
    t70_pauth_select_keys(env_archcpu(env), state);
    x[0] = 0;
    return true;
}
