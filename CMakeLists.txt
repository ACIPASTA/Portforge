cmake_minimum_required(VERSION 3.20)

# ---------------------------------------------------------------------------
# Version: the VERSION file is the only place it is written down. The release
# workflow overrides it from the Git tag with -DPF_VERSION=X.Y.Z.
# ---------------------------------------------------------------------------
file(STRINGS "${CMAKE_CURRENT_SOURCE_DIR}/VERSION" PF_FILE_VERSION LIMIT_COUNT 1)
set(PF_VERSION "${PF_FILE_VERSION}" CACHE STRING "PortForge version (SemVer)")
if(NOT PF_VERSION MATCHES "^([0-9]+)\\.([0-9]+)\\.([0-9]+)(-[0-9A-Za-z.-]+)?$")
  message(FATAL_ERROR "PF_VERSION '${PF_VERSION}' is not a semantic version")
endif()
set(PF_VERSION_MAJOR "${CMAKE_MATCH_1}")
set(PF_VERSION_MINOR "${CMAKE_MATCH_2}")
set(PF_VERSION_PATCH "${CMAKE_MATCH_3}")

project(PortForge
  VERSION "${PF_VERSION_MAJOR}.${PF_VERSION_MINOR}.${PF_VERSION_PATCH}"
  DESCRIPTION "Lightweight, crash-resilient local web development stack"
  LANGUAGES C)

option(PF_ENABLE_TLS   "Build the HTTPS layer (MbedTLS)" ON)
option(PF_BUILD_TESTS  "Build the test suite" ON)
option(PF_BUILD_TRAY   "Build the Windows tray controller" ON)
option(PF_WERROR       "Treat compiler warnings as errors" OFF)
option(PF_SANITIZE     "Build with AddressSanitizer and UndefinedBehaviorSanitizer" OFF)
set(PF_MBEDTLS_SOURCE_DIR "" CACHE PATH "Use this unpacked MbedTLS tree instead of downloading it")

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

# A single self-contained .exe: no VC++ redistributable needed.
if(MSVC)
  set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
endif()

# No path of the build computer ends up in the programs.
if(NOT MSVC)
  add_compile_options("-ffile-prefix-map=${CMAKE_BINARY_DIR}/=build/" "-ffile-prefix-map=${CMAKE_SOURCE_DIR}/=")
endif()

list(APPEND CMAKE_MODULE_PATH "${CMAKE_CURRENT_SOURCE_DIR}/cmake")
include(Hardening)
include(EmbedPanel)

configure_file(include/portforge/version.h.in
               "${CMAKE_CURRENT_BINARY_DIR}/generated/portforge/version.h" @ONLY)

# ---------------------------------------------------------------------------
# Core library: everything except main() and the tray.
# ---------------------------------------------------------------------------
file(GLOB PF_CORE_SOURCES CONFIGURE_DEPENDS
  src/core/*.c src/bridges/*.c src/supervisor/*.c src/db/*.c
  src/net/*.c src/debug/*.c src/admin/*.c)
if(WIN32)
  list(APPEND PF_CORE_SOURCES src/pal/pal_win32.c)
else()
  list(APPEND PF_CORE_SOURCES src/pal/pal_posix.c)
endif()

pf_embed_panel("${CMAKE_CURRENT_SOURCE_DIR}/panel"
               "${CMAKE_CURRENT_BINARY_DIR}/generated/panel_assets.c")

add_library(pf_core STATIC ${PF_CORE_SOURCES}
            "${CMAKE_CURRENT_BINARY_DIR}/generated/panel_assets.c")
target_include_directories(pf_core PUBLIC
  include src "${CMAKE_CURRENT_BINARY_DIR}/generated")
pf_harden(pf_core)

if(WIN32)
  target_link_libraries(pf_core PUBLIC ws2_32 iphlpapi bcrypt psapi advapi32 shell32 user32)
else()
  set(THREADS_PREFER_PTHREAD_FLAG ON)
  find_package(Threads REQUIRED)
  target_link_libraries(pf_core PUBLIC Threads::Threads)
endif()

if(PF_ENABLE_TLS)
  include(MbedTLS)
  target_link_libraries(pf_core PRIVATE pf_mbedtls)
  target_compile_definitions(pf_core PUBLIC PF_HAVE_TLS=1)
endif()

# ---------------------------------------------------------------------------
# Programs
# ---------------------------------------------------------------------------
add_executable(portforge src/main.c)
target_link_libraries(portforge PRIVATE pf_core)
pf_harden(portforge)

if(WIN32)
  target_sources(portforge PRIVATE src/winservice.c)
  configure_file(src/tray/portforge.rc.in "${CMAKE_CURRENT_BINARY_DIR}/generated/portforge.rc" @ONLY)
  configure_file(src/tray/portforge.ico "${CMAKE_CURRENT_BINARY_DIR}/generated/portforge.ico" COPYONLY)
  configure_file(src/tray/portforge.manifest "${CMAKE_CURRENT_BINARY_DIR}/generated/portforge.manifest" COPYONLY)
  target_sources(portforge PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/generated/portforge.rc")
  if(MSVC) # the resource file brings its own manifest
    target_link_options(portforge PRIVATE /MANIFEST:NO)
  endif()
  if(PF_BUILD_TRAY)
    add_executable(portforge-tray WIN32 src/tray/tray.c
                   "${CMAKE_CURRENT_BINARY_DIR}/generated/portforge.rc")
    target_link_libraries(portforge-tray PRIVATE pf_core)
    pf_harden(portforge-tray)
    if(MSVC)
      target_link_options(portforge-tray PRIVATE /MANIFEST:NO)
    elseif(MINGW)
      target_link_options(portforge-tray PRIVATE -municode)
    endif()
  endif()
endif()

if(PF_BUILD_TESTS)
  enable_testing()
  add_subdirectory(tests)
endif()

# ---------------------------------------------------------------------------
# Install layout (used by the packaging scripts)
# ---------------------------------------------------------------------------
include(GNUInstallDirs)
install(TARGETS portforge RUNTIME DESTINATION "${CMAKE_INSTALL_BINDIR}")
if(TARGET portforge-tray)
  install(TARGETS portforge-tray RUNTIME DESTINATION "${CMAKE_INSTALL_BINDIR}")
endif()
install(FILES LICENSE README.md README.tr.md CHANGELOG.md SECURITY.md THIRD_PARTY_NOTICES.md
        DESTINATION "${CMAKE_INSTALL_DOCDIR}")
install(FILES config/portforge.ini.example
        DESTINATION "${CMAKE_INSTALL_DATADIR}/portforge")
