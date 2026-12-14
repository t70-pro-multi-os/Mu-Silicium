/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * The Montgomery and secure-heap code refer to OpenSSL's thread locks. The
 * object that defines them also brings in the library context, providers
 * and their global state, which this engine never uses: it calls the BN,
 * hash and AES routines directly and never caches a Montgomery context
 * under a lock. These stubs end that chain and stop the engine if a lock
 * is ever taken. Linked as an object, like OsslErrStub.c.
 */

void abort(void) __attribute__((noreturn));

void *CRYPTO_THREAD_lock_new(void);
int CRYPTO_THREAD_read_lock(void *Lock);
int CRYPTO_THREAD_write_lock(void *Lock);
int CRYPTO_THREAD_unlock(void *Lock);
void CRYPTO_THREAD_lock_free(void *Lock);

void *CRYPTO_THREAD_lock_new(void)
{
  abort();
}

int CRYPTO_THREAD_read_lock(void *Lock)
{
  (void)Lock;
  abort();
}

int CRYPTO_THREAD_write_lock(void *Lock)
{
  (void)Lock;
  abort();
}

int CRYPTO_THREAD_unlock(void *Lock)
{
  (void)Lock;
  abort();
}

void CRYPTO_THREAD_lock_free(void *Lock)
{
  (void)Lock;
}
