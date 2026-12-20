# Pinned browser assets live only in the build output. The web shell needs no
# package manager, CDN access or third-party scripts at install time.
bluebookos_source(xterm
  https://registry.npmjs.org/@xterm/xterm/-/xterm-6.0.0.tgz
  908e66e04af6c8dc6b00dd3b54de088e2e81e5ed866284fd6c2fb3c2d1c7a3f6)
bluebookos_source(xterm_fit
  https://registry.npmjs.org/@xterm/addon-fit/-/addon-fit-0.11.0.tgz
  26003b4517a132b64e4ff228fd88a5fda3fff5e606c76093f6dcff772e9ecec0)
bluebookos_source(xterm_links
  https://registry.npmjs.org/@xterm/addon-web-links/-/addon-web-links-0.12.0.tgz
  bf463cfff1af4bb1903509830c62ed06bcd0589039f15ea5fba71d7bae5a86da)
bluebookos_source(xterm_search
  https://registry.npmjs.org/@xterm/addon-search/-/addon-search-0.16.0.tgz
  e9d0795c72f4de749ed996ad7868f0738b44f37cee1e483be81977cefd7f4f81)

set(BLUEBOOKOS_WEB_ROOT "${CMAKE_CURRENT_BINARY_DIR}/web")
configure_file(assets/bluebookos.uni assets/bluebookos.uni COPYONLY)
configure_file(assets/Wallpaper1.png assets/Wallpaper1.png COPYONLY)
configure_file(web/index.html "${BLUEBOOKOS_WEB_ROOT}/index.html" COPYONLY)
configure_file(web/terminal.js "${BLUEBOOKOS_WEB_ROOT}/terminal.js" COPYONLY)
configure_file("${xterm_DIR}/css/xterm.css" "${BLUEBOOKOS_WEB_ROOT}/vendor/xterm.css" COPYONLY)
configure_file("${xterm_DIR}/lib/xterm.js" "${BLUEBOOKOS_WEB_ROOT}/vendor/xterm.js" COPYONLY)
configure_file("${xterm_fit_DIR}/lib/addon-fit.js" "${BLUEBOOKOS_WEB_ROOT}/vendor/addon-fit.js" COPYONLY)
configure_file("${xterm_links_DIR}/lib/addon-web-links.js" "${BLUEBOOKOS_WEB_ROOT}/vendor/addon-web-links.js" COPYONLY)
configure_file("${xterm_search_DIR}/lib/addon-search.js" "${BLUEBOOKOS_WEB_ROOT}/vendor/addon-search.js" COPYONLY)
