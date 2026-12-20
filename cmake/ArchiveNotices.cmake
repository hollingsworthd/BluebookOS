# libarchive's COPYING is a template. Reproduce the notices on the files
# actually used by BluebookOS, including attributions inside two C sources.
function(bluebookos_archive_notices)
  set(text [=[Archive, compression and checksum components

BluebookOS uses the Apache-2.0 option for Mbed TLS (md5, sha1, sha512,
sha3, platform_util and their headers). Copyright The Mbed TLS Contributors.
The upstream license file includes both license options.

This software includes liblzma from XZ Utils under 0BSD.
Copyright (C) The XZ Utils authors and contributors.
BluebookOS does not use the XZ command-line programs or scripts.

zlib is distributed under the zlib license.
Copyright (C) 1995-2026 Jean-loup Gailly and Mark Adler.
libbzip2 is distributed under the bzip2 license.
Copyright (C) 1996-2019 Julian R Seward.
LZOkay is distributed under the MIT license.
Copyright (c) 2018 Jack Andersen.
BluebookOS adapts LZOkay for alignment and WASM32 bounds checks.

The accompanying license files contain the full component terms.

libarchive
==========

The build omits filesystem helpers, platform filename normalization
and the general writer dispatch table from the generated source files.
archive_string_composition.h derives its composition table from Unicode
6.0.0 UnicodeData.txt. See the accompanying Unicode license.

]=])

  # Source names, including the three generated variants, map directly to
  # upstream filenames. Headers are the union of native and WASM Ninja deps.
  get_target_property(sources bluebookos_archives SOURCES)
  set(files archive.h archive_acl_private.h archive_cryptor_private.h
      archive_digest_private.h archive_endian.h archive_entry.h archive_entry_locale.h
      archive_entry_private.h archive_hmac_private.h archive_platform.h
      archive_ppmd8_private.h archive_ppmd_private.h archive_private.h
      archive_random_private.h archive_rb.h archive_read_private.h archive_string.h
      archive_string_composition.h archive_time_private.h archive_write_private.h
      archive_write_set_format_private.h)
  foreach(source IN LISTS sources)
    get_filename_component(name "${source}" NAME)
    if(name MATCHES "^archive_.*[.]c$")
      list(APPEND files "${name}")
    endif()
  endforeach()
  list(SORT files)
  set(keys)
  foreach(name IN LISTS files)
    set(path "${bb_libarchive_DIR}/libarchive/${name}")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${path}")
    file(READ "${path}" source)
    set(starts 0)
    # The separate .Z filter notice is shipped by Archives.cmake.
    if(name STREQUAL "archive_entry.c")
      string(FIND "${source}" "/*-\n * Copyright (c) 1993" regents)
      list(APPEND starts ${regents})
    elseif(name STREQUAL "archive_ppmd8.c")
      string(FIND "${source}" "/* Ppmd8Dec.c" decoder)
      list(APPEND starts ${decoder})
    endif()
    foreach(start IN LISTS starts)
      if(start LESS 0)
        message(FATAL_ERROR "Missing embedded notice in ${name}")
      endif()
      string(SUBSTRING "${source}" ${start} -1 body)
      string(FIND "${body}" "*/" end)
      math(EXPR length "${end} + 2")
      string(SUBSTRING "${body}" 0 ${length} notice)
      if(NOT notice MATCHES "Copyright|Public domain")
        message(FATAL_ERROR "Review upstream license text in ${name}")
      endif()
      # Group byte-identical notices without changing their wording.
      string(SHA256 key "${notice}")
      if(NOT key IN_LIST keys)
        list(APPEND keys "${key}")
        set(notice_${key} "${notice}")
      endif()
      string(APPEND names_${key} "${name}\n")
    endforeach()
  endforeach()
  foreach(key IN LISTS keys)
    string(APPEND text "${names_${key}}\n${notice_${key}}\n\n")
  endforeach()
  file(CONFIGURE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/archive-NOTICE.txt"
       CONTENT "${text}" @ONLY)
endfunction()

bluebookos_archive_notices()
