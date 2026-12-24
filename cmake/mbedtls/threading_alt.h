/* Windows mutexes for MbedTLS; pthreads are used everywhere else. */
#ifndef PF_THREADING_ALT_H
#define PF_THREADING_ALT_H
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
typedef SRWLOCK mbedtls_platform_mutex_t;
typedef CONDITION_VARIABLE mbedtls_platform_condition_variable_t;
#endif
