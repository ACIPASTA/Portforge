/* Appended to MbedTLS's default crypto configuration. */
#define MBEDTLS_THREADING_C
#ifdef _WIN32
#define MBEDTLS_THREADING_ALT /* SRW locks, see threading_alt.h and src/core/tls.c */
#else
#define MBEDTLS_THREADING_PTHREAD
#endif
