# Provides the target pf_mbedtls: MbedTLS, pinned by SHA-256, linked statically.
#
# The archive is unpacked with a filter because its bundled ML-DSA examples are
# full of symbolic links, which an ordinary Windows user is not allowed to
# create. Nothing in PortForge needs them.
set(PF_MBEDTLS_VERSION "4.3.0")
set(PF_MBEDTLS_SHA256 "1c87cba094cb40f097ebe0eba440a74939b71dab4e1d0d566bc90749ff381d18")
set(PF_MBEDTLS_URL
    "https://github.com/Mbed-TLS/mbedtls/releases/download/mbedtls-${PF_MBEDTLS_VERSION}/mbedtls-${PF_MBEDTLS_VERSION}.tar.bz2"
    CACHE STRING "Where to download MbedTLS from (a file:// URL works offline)")

if(PF_MBEDTLS_SOURCE_DIR)
  set(pf_tls_src "${PF_MBEDTLS_SOURCE_DIR}")
else()
  set(pf_tls_root "${CMAKE_BINARY_DIR}/_deps")
  set(pf_tls_src "${pf_tls_root}/mbedtls-${PF_MBEDTLS_VERSION}")
  if(NOT EXISTS "${pf_tls_src}/.unpacked")
    set(pf_tls_archive "${pf_tls_root}/mbedtls-${PF_MBEDTLS_VERSION}.tar.bz2")
    message(STATUS "Downloading MbedTLS ${PF_MBEDTLS_VERSION}")
    file(DOWNLOAD "${PF_MBEDTLS_URL}" "${pf_tls_archive}"
         EXPECTED_HASH SHA256=${PF_MBEDTLS_SHA256} TLS_VERIFY ON)
    set(p "mbedtls-${PF_MBEDTLS_VERSION}")
    set(c "${p}/tf-psa-crypto")
    file(ARCHIVE_EXTRACT INPUT "${pf_tls_archive}" DESTINATION "${pf_tls_root}"
      PATTERNS
        "${p}/CMakeLists.txt" "${p}/LICENSE" "${p}/cmake/*" "${p}/include/*"
        "${p}/library/*" "${p}/framework/*" "${p}/pkgconfig/*" "${p}/scripts/*"
        "${p}/3rdparty/*" "${p}/doxygen/*" "${p}/*.cmake"
        "${c}/CMakeLists.txt" "${c}/LICENSE" "${c}/*.cmake" "${c}/doxygen/*" "${c}/cmake/*" "${c}/include/*"
        "${c}/core/*" "${c}/extras/*" "${c}/platform/*" "${c}/utilities/*"
        "${c}/framework/*" "${c}/pkgconfig/*" "${c}/scripts/*" "${c}/dispatch/*"
        "${c}/drivers/CMakeLists.txt" "${c}/drivers/driver.cmake" "${c}/drivers/builtin/*"
        "${c}/drivers/everest/*" "${c}/drivers/p256-m/*"
        "${c}/drivers/pqcp/CMakeLists.txt" "${c}/drivers/pqcp/include/*"
        "${c}/drivers/pqcp/src/*" "${c}/drivers/pqcp/mldsa-native/mldsa/*")
    file(TOUCH "${pf_tls_src}/.unpacked")
  endif()
endif()

# The server is multi-threaded, so the crypto layer needs real mutexes. MbedTLS
# ships them for pthreads; on Windows core/tls.c supplies SRW locks.
set(pf_tls_config "${CMAKE_CURRENT_SOURCE_DIR}/cmake/mbedtls")
set(TF_PSA_CRYPTO_USER_CONFIG_FILE "${pf_tls_config}/pf_crypto_config.h" CACHE FILEPATH "" FORCE)
set(MBEDTLS_USER_CONFIG_FILE "${pf_tls_config}/pf_tls_config.h" CACHE FILEPATH "" FORCE)
set(ENABLE_PROGRAMS OFF CACHE BOOL "" FORCE)
set(ENABLE_TESTING OFF CACHE BOOL "" FORCE)
set(MBEDTLS_FATAL_WARNINGS OFF CACHE BOOL "" FORCE)
set(GEN_FILES OFF CACHE BOOL "" FORCE)
set(INSTALL_MBEDTLS_HEADERS OFF CACHE BOOL "" FORCE)
include_directories(SYSTEM "${pf_tls_config}") # threading_alt.h
if(NOT MSVC)
  add_compile_options("-ffile-prefix-map=${pf_tls_src}/=mbedtls/")
endif()
# It asks for the rules of an old CMake, which would ignore our choice of the
# Visual C++ runtime and mix two of them in one program.
set(CMAKE_POLICY_DEFAULT_CMP0091 NEW)
add_subdirectory("${pf_tls_src}" "${CMAKE_BINARY_DIR}/mbedtls" EXCLUDE_FROM_ALL)

add_library(pf_mbedtls INTERFACE)
target_link_libraries(pf_mbedtls INTERFACE mbedtls mbedx509 tfpsacrypto)
target_include_directories(pf_mbedtls SYSTEM INTERFACE
  "${pf_tls_src}/include" "${pf_tls_src}/tf-psa-crypto/include" "${pf_tls_config}")
