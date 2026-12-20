# LZO1X only. The LZOP envelope and I/O belong to the VFS applet.
bluebookos_source(bb_lzokay
  https://codeload.github.com/AxioDL/lzokay/tar.gz/3827d2139dae9c962fec388ba6bb64fc3d263169
  e7d4ccb74e85ae9b1d1ff23280fff4d5eb75268de3802df70a66705b9e973196)
configure_file("${bb_lzokay_DIR}/LICENSE" lzokay-LICENSE.txt COPYONLY)

# LZO offsets may start on odd byte boundaries. Use an alignment-safe load on
# both native and WASM without changing the fetched sources.
file(READ "${bb_lzokay_DIR}/lzokay.cpp" lzokay_source)
string(REPLACE "*reinterpret_cast<const uint16_t*>(p)"
       "[] (const uint8_t* b) { uint16_t v; std::memcpy(&v, b, sizeof(v)); return v; }(p)"
       lzokay_source "${lzokay_source}")
# Malformed variable-length runs can describe almost 4 GiB. Compare against
# bytes remaining before advancing a pointer so WASM32 arithmetic cannot wrap.
foreach(ptr inp outp)
  string(REPLACE "${ptr} + (count) > ${ptr}_end"
         "(count) > std::size_t(${ptr}_end - ${ptr})"
         lzokay_source "${lzokay_source}")
endforeach()
file(GENERATE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/generated/bb_lzokay.cpp"
     CONTENT "/* Modified by BluebookOS for unaligned reads and WASM32 bounds checks. */\n${lzokay_source}")
add_library(bluebookos_lzop STATIC "${CMAKE_CURRENT_BINARY_DIR}/generated/bb_lzokay.cpp")
target_include_directories(bluebookos_lzop PUBLIC "${bb_lzokay_DIR}")
target_link_libraries(bluebookos_lzop PUBLIC bluebookos_archives)
if(EMSCRIPTEN)
  target_compile_options(bluebookos_lzop PRIVATE -Oz)
endif()
