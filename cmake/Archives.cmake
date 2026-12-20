# Only library code is linked. No command-line programs, archive disk readers,
# disk writers, external filters or filesystem bindings are needed by the VFS.
bluebookos_source(bb_libarchive
  https://codeload.github.com/libarchive/libarchive/tar.gz/refs/tags/v3.8.5
  3877c692621d8fbe9512592cf824c98c4b393525ab96735616ff628086158777)
bluebookos_source(bb_zlib
  https://codeload.github.com/madler/zlib/tar.gz/refs/tags/v1.3.2
  b99a0b86c0ba9360ec7e78c4f1e43b1cbdf1e6936c8fa0f6835c0cd694a495a1)
bluebookos_source(bb_bzip2
  https://sourceware.org/pub/bzip2/bzip2-1.0.8.tar.gz
  ab5a03176ee106d3f0fa90e381da478ddae405918153cca248e682cd0c4a2269)
bluebookos_source(bb_xz
  https://codeload.github.com/tukaani-project/xz/tar.gz/refs/tags/v5.8.2
  f21fdf2c1ee004de30ca40377a273e3369186e6b7ab7b50a410eaa2e2bbefafb)
bluebookos_source(bb_mbedtls
  https://codeload.github.com/Mbed-TLS/mbedtls/tar.gz/refs/tags/mbedtls-3.6.5
  828ed5cde86688ff0c9de511cabd1598544006336759a75aa917cb2c58f1128f)

# Keep the third-party notices alongside the native and web build products.
configure_file("${bb_libarchive_DIR}/COPYING" libarchive-LICENSE.txt COPYONLY)
configure_file("${bb_mbedtls_DIR}/LICENSE" mbedtls-LICENSE.txt COPYONLY)
configure_file("${bb_zlib_DIR}/LICENSE" zlib-LICENSE.txt COPYONLY)
configure_file("${bb_bzip2_DIR}/LICENSE" bzip2-LICENSE.txt COPYONLY)
configure_file("${bb_xz_DIR}/COPYING.0BSD" liblzma-LICENSE.txt COPYONLY)

function(bluebookos_liblzma)
  set(BUILD_SHARED_LIBS OFF)
  set(BUILD_TESTING OFF)
  set(XZ_THREADS no CACHE STRING "Build single-threaded liblzma")
  foreach(feature NLS DOC TOOL_XZ TOOL_XZDEC TOOL_LZMADEC TOOL_LZMAINFO
                  TOOL_SCRIPTS EXTERNAL_SHA256)
    set(XZ_${feature} OFF)
  endforeach()
  add_subdirectory(${bb_xz_DIR} ${CMAKE_CURRENT_BINARY_DIR}/bb_liblzma EXCLUDE_FROM_ALL)
endfunction()
bluebookos_liblzma()

function(bluebookos_archive_omit name start end)
  file(READ "${bb_libarchive_DIR}/libarchive/archive_${name}.c" source)
  string(FIND "${source}" "${start}" first)
  string(FIND "${source}" "${end}" last)
  if(first LESS 0 OR last LESS first)
    message(FATAL_ERROR "Unexpected libarchive source layout in ${name}")
  endif()
  string(SUBSTRING "${source}" 0 ${first} prefix)
  string(SUBSTRING "${source}" ${last} -1 suffix)
  set(output "${CMAKE_CURRENT_BINARY_DIR}/generated/archive_${name}.c")
  file(GENERATE OUTPUT "${output}" CONTENT
       "/* Modified by BluebookOS for its memory-only VFS. See cmake/Archives.cmake. */\n${prefix}${suffix}")
  set(archive_codecs ${archive_codecs} "${output}" PARENT_SCOPE)
endfunction()

function(bluebookos_archive_library)
  set(archive_codecs)
  foreach(unit adler32 crc32 deflate inflate inffast inftrees trees zutil)
    list(APPEND archive_codecs ${bb_zlib_DIR}/${unit}.c)
  endforeach()
  foreach(unit bzlib blocksort compress crctable decompress huffman randtable)
    list(APPEND archive_codecs ${bb_bzip2_DIR}/${unit}.c)
  endforeach()
  foreach(unit md5 sha1 sha512 sha3 platform_util)
    list(APPEND archive_codecs ${bb_mbedtls_DIR}/library/${unit}.c)
  endforeach()
  foreach(unit acl check_magic cryptor digest entry entry_sparse entry_xattr
               hmac ppmd8 rb read read_add_passphrase read_open_memory
               read_support_filter_compress read_support_filter_rpm read_support_format_raw
               read_support_format_ar read_support_format_cpio
               read_support_format_tar read_support_format_zip
               string_sprintf time virtual write
               write_set_format_ar write_set_format_cpio_newc
               write_set_format_pax write_set_format_ustar)
    list(APPEND archive_codecs ${bb_libarchive_DIR}/libarchive/archive_${unit}.c)
  endforeach()

  # The format-independent error routine shares a file with a dispatch table
  # that would pull every writer into the link (including disk-backed ISO).
  # Retain the upstream includes, license and routine in the build directory.
  bluebookos_archive_omit(write_set_format "/* A table" "void\n__archive_write_entry_filetype_unsupported")
  # Omit temporary files and descriptor helpers. No selected format uses them.
  bluebookos_archive_omit(util "/*\n * Create a temporary file" "#if ARCHIVE_VERSION_NUMBER < 4000000\n/*\n * Utility")
  # Disable host filesystem Unicode normalization. VFS names have byte identity.
  bluebookos_archive_omit(string "/*\n\t * Set a flag for Unicode NFD" "#if defined(HAVE_ICONV)\n\tsc->cd_w =")

  # The .Z reader also carries a UC Regents notice.
  file(READ "${bb_libarchive_DIR}/libarchive/archive_read_support_filter_compress.c" compress_source)
  string(FIND "${compress_source}" "#include" first_include)
  string(SUBSTRING "${compress_source}" 0 ${first_include} compress_notice)
  file(GENERATE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/libarchive-compress-LICENSE.txt"
       CONTENT "${compress_notice}")

  add_library(bluebookos_archives STATIC ${archive_codecs})
  target_include_directories(bluebookos_archives PUBLIC
    ${bb_libarchive_DIR}/libarchive ${bb_zlib_DIR} ${bb_bzip2_DIR}
    ${bb_mbedtls_DIR}/include ${bb_xz_DIR}/src/liblzma/api)
  target_link_libraries(bluebookos_archives PUBLIC liblzma)
  if(EMSCRIPTEN)
    target_compile_options(bluebookos_archives PRIVATE -Oz)
    target_compile_options(liblzma PRIVATE -Oz)
  endif()

  # Configure only the portable C/POSIX subset shared by native and Emscripten.
  file(GENERATE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/generated/bb_archive_config.h"
    CONTENT [=[
#define __LIBARCHIVE_CONFIG_H_INCLUDED
#include <limits.h>
#include <stdlib.h>
#include <unistd.h>
/* The VFS always uses UTF-8, independent of the process locale. */
#define HAVE_NL_LANGINFO 1
#define nl_langinfo(item) "UTF-8"
/* Reject oversized metadata allocations before the applet sees the entry.
 * In particular, GNU ar permits a 1 GiB filename table in its header. */
#define BB_ARCHIVE_LIMIT (64u * 1024 * 1024)
static inline void *bb_alloc(size_t n) {
    return n <= BB_ARCHIVE_LIMIT ? malloc(n) : NULL;
}
static inline void *bb_calloc(size_t n, size_t s) {
    return !s || n <= BB_ARCHIVE_LIMIT / s ? calloc(n, s) : NULL;
}
static inline void *bb_realloc(void *p, size_t n) {
    return n <= BB_ARCHIVE_LIMIT ? realloc(p, n) : NULL;
}
#define malloc bb_alloc
#define calloc bb_calloc
#define realloc bb_realloc
]=])
  target_include_directories(bluebookos_archives PRIVATE ${CMAKE_CURRENT_BINARY_DIR}/generated)
  target_compile_definitions(bluebookos_archives PRIVATE
    PLATFORM_CONFIG_H="bb_archive_config.h"
    HAVE_SYS_TYPES_H HAVE_SYS_STAT_H HAVE_ERRNO_H HAVE_FCNTL_H HAVE_STDLIB_H
    HAVE_UNISTD_H HAVE_STDINT_H HAVE_INTTYPES_H HAVE_STRING_H HAVE_WCHAR_H
    HAVE_WCSCPY HAVE_WCSLEN HAVE_STRNLEN HAVE_TIME_H HAVE_GMTIME_R HAVE_LOCALTIME_R
    HAVE_WMEMCPY HAVE_WMEMMOVE HAVE_MBRTOWC HAVE_WCRTOMB
    HAVE_ZLIB_H HAVE_LIBZ HAVE_BZLIB_H HAVE_LIBBZ2 BZ_NO_STDIO)
  foreach(limit SIZE_MAX SSIZE_MAX UINT32_MAX INT32_MIN INT32_MAX UINT64_MAX
                INT64_MIN INT64_MAX UINTMAX_MAX INTMAX_MIN INTMAX_MAX)
    target_compile_definitions(bluebookos_archives PRIVATE HAVE_DECL_${limit})
  endforeach()
endfunction()
bluebookos_archive_library()
