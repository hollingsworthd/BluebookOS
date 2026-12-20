# The shell suspends during fetch and IDBFS synchronization.
target_compile_definitions(bluebookos PRIVATE SOKOL_GLES3)
target_link_options(bluebookos PRIVATE
  -sUSE_WEBGL2=1 -sFORCE_FILESYSTEM=1
  -sMODULARIZE=1 -sEXPORT_NAME=BluebookOSModule
  --embed-file "${CMAKE_SOURCE_DIR}/assets/bluebookos.uni@/assets/bluebookos.uni"
)
set_property(TARGET bluebookos APPEND PROPERTY LINK_DEPENDS "${CMAKE_SOURCE_DIR}/assets/bluebookos.uni")
configure_file(web/wasm.html index.html COPYONLY)
configure_file(assets/Wallpaper1.png assets/Wallpaper1.png COPYONLY)
configure_file(web/wasm.js wasm.js COPYONLY)
