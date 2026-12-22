# EXP-1a: build only libmp3lame's portable encoder, with the same architecture,
# runtime and deployment target as Sonora. No system codec or executable required.
include(FetchContent)
FetchContent_Declare(sonora_lame
    URL https://deb.debian.org/debian/pool/main/l/lame/lame_3.100.orig.tar.gz
        https://downloads.sourceforge.net/project/lame/lame/3.100/lame-3.100.tar.gz
    URL_HASH SHA256=ddfe36cab873794038ae2c1210557ad34857a4b6bdc515785d1da9e175b1da1e
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE)
FetchContent_MakeAvailable(sonora_lame)

file(GLOB lame_sources "${sonora_lame_SOURCE_DIR}/libmp3lame/*.c")
add_library(sonora_lame STATIC ${lame_sources})
set_target_properties(sonora_lame PROPERTIES POSITION_INDEPENDENT_CODE ON)
target_include_directories(sonora_lame SYSTEM PUBLIC "${sonora_lame_SOURCE_DIR}/include")
target_include_directories(sonora_lame PRIVATE "${sonora_lame_SOURCE_DIR}/libmp3lame")
target_compile_definitions(sonora_lame PRIVATE
    LAME_LIBRARY_BUILD STDC_HEADERS HAVE_STDINT_H HAVE_ERRNO_H HAVE_FCNTL_H
    ieee754_float32_t=float _CRT_SECURE_NO_WARNINGS)
# Diagnostics in the upstream 3.100 C sources only.
if(CMAKE_C_COMPILER_ID MATCHES "Clang")
    target_compile_options(sonora_lame PRIVATE -Wno-absolute-value -Wno-tautological-pointer-compare -Wno-shift-negative-value)
endif()
