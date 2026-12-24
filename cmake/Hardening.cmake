# Warning and hardening flags applied to every PortForge target (never to
# third-party code).
function(pf_harden target)
  if(WIN32)
    target_compile_definitions(${target} PRIVATE
      _WIN32_WINNT=0x0A00 WINVER=0x0A00 NTDDI_VERSION=0x0A000000
      WIN32_LEAN_AND_MEAN NOMINMAX UNICODE _UNICODE
      _CRT_SECURE_NO_WARNINGS _CRT_NONSTDC_NO_WARNINGS _WINSOCK_DEPRECATED_NO_WARNINGS)
  elseif(APPLE)
    target_compile_definitions(${target} PRIVATE _DARWIN_C_SOURCE)
  else()
    target_compile_definitions(${target} PRIVATE _GNU_SOURCE)
  endif()

  if(MSVC)
    target_compile_options(${target} PRIVATE /W4 /utf-8 /GS /sdl /guard:cf)
    target_link_options(${target} PRIVATE /DYNAMICBASE /NXCOMPAT /guard:cf)
    if(PF_WERROR)
      target_compile_options(${target} PRIVATE /WX)
    endif()
    if(PF_SANITIZE)
      target_compile_options(${target} PRIVATE /fsanitize=address)
    endif()
    return()
  endif()

  target_compile_options(${target} PRIVATE
    -Wall -Wextra -Wpedantic -Wshadow -Wformat=2 -Wstrict-prototypes
    -Wmissing-prototypes -Wpointer-arith -Wwrite-strings -Wvla
    -fstack-protector-strong -fno-strict-aliasing)
  if(CMAKE_C_COMPILER_ID MATCHES "Clang")
    target_compile_options(${target} PRIVATE -Wshorten-64-to-32)
  endif()
  if(PF_WERROR)
    target_compile_options(${target} PRIVATE -Werror)
  endif()

  if(PF_SANITIZE)
    target_compile_options(${target} PRIVATE
      -fsanitize=address,undefined -fno-sanitize-recover=undefined
      -fno-omit-frame-pointer -g)
    target_link_options(${target} PRIVATE -fsanitize=address,undefined)
  elseif(NOT WIN32)
    target_compile_options(${target} PRIVATE
      $<$<NOT:$<CONFIG:Debug>>:-U_FORTIFY_SOURCE -D_FORTIFY_SOURCE=2>)
  endif()

  if(NOT APPLE AND NOT PF_SANITIZE)
    target_link_options(${target} PRIVATE $<$<CONFIG:Release>:-s>) # no symbols in releases
  endif()

  if(MINGW)
    # Self-contained .exe: no libwinpthread / libgcc DLLs next to it.
    if(NOT PF_SANITIZE)
      target_link_options(${target} PRIVATE -static)
    endif()
    target_link_options(${target} PRIVATE
      -Wl,--dynamicbase -Wl,--nxcompat -Wl,--high-entropy-va)
  elseif(UNIX AND NOT APPLE)
    get_target_property(pf_type ${target} TYPE)
    if(pf_type STREQUAL "EXECUTABLE")
      target_link_options(${target} PRIVATE
        -pie -Wl,-z,relro -Wl,-z,now -Wl,-z,noexecstack)
    endif()
  endif()
endfunction()
