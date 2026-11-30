#pragma once
// The host test uses Windows' SHA-256 implementation; firmware uses mbedTLS.
// clang-format off
#include <windows.h>
#include <bcrypt.h>
// clang-format on
struct mbedtls_sha256_context {
  BCRYPT_ALG_HANDLE alg = nullptr;
  BCRYPT_HASH_HANDLE hash = nullptr;
};
inline void mbedtls_sha256_init(mbedtls_sha256_context* c) { *c = {}; }
inline int mbedtls_sha256_starts(mbedtls_sha256_context* c, int) {
  if (BCryptOpenAlgorithmProvider(&c->alg, BCRYPT_SHA256_ALGORITHM, nullptr, 0)) return -1;
  return BCryptCreateHash(c->alg, &c->hash, nullptr, 0, nullptr, 0, 0);
}
inline int mbedtls_sha256_update(mbedtls_sha256_context* c, const unsigned char* bytes, size_t length) {
  return BCryptHashData(c->hash, const_cast<PUCHAR>(bytes), static_cast<ULONG>(length), 0);
}
inline int mbedtls_sha256_finish(mbedtls_sha256_context* c, unsigned char* out) {
  return BCryptFinishHash(c->hash, out, 32, 0);
}
inline void mbedtls_sha256_free(mbedtls_sha256_context* c) {
  if (c->hash) BCryptDestroyHash(c->hash);
  if (c->alg) BCryptCloseAlgorithmProvider(c->alg, 0);
}
