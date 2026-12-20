# BluebookOS source and dependencies

The project license is in [LICENSE](LICENSE). BluebookOS's command dispatcher and applet implementations live in [src/kernel](src/kernel). The `busybox` name selects an in-process compatibility command. The build does not download, compile or launch the BusyBox project. The [BusyBox manual](https://busybox.net/downloads/BusyBox.html) was used as a command reference. Independently implemented commands can have different flags and limits.

CMake fetches the following third-party source archives or assets into the build area. The build writes the URL and expected SHA-256 of each configured download to `dependency-sources.tsv`. A local FetchContent source override reuses a directory and skips the download. The manifest records the declared pins in that case. It does not attest to the contents of a local override.

| Component | Used for | Upstream notice or license |
| --- | --- | --- |
| Dear ImGui, docking revision 59cd7caf | Desktop UI | MIT |
| Sokol, revision 01538378 | Windowing, graphics and ImGui integration | zlib/libpng |
| nlohmann/json 3.11.3 | JSON | MIT |
| SQLite 3.46.0 | Virtual filesystem, version store and plugin cache | Public domain dedication in sqlite3.h |
| cpp-httplib 0.15.0 | Native HTTP client and server | MIT |
| QuickJS-NG 0.18.0 | JavaScript compiler and runtime | MIT |
| libvterm 0.3.3 | Desktop terminal emulation | MIT |
| JetBrains Mono NL 2.304 | Embedded font | SIL Open Font License 1.1 |
| xterm.js 6.0.0 with fit 0.11.0, web-links 0.12.0 and search 0.16.0 | Web terminal | MIT |
| libarchive 3.8.5 | In-memory archive formats | BSD and individual file notices including UC Regents |
| zlib 1.3.2 | DEFLATE and checksums | zlib |
| bzip2 1.0.8 | Bzip2 codec | bzip2 license |
| liblzma from XZ Utils 5.8.2 | XZ and LZMA codecs | 0BSD |
| LZOkay, revision 3827d213 | LZO1X codec | MIT |
| Mbed TLS 3.6.5 | Digest functions | Apache-2.0 option under upstream dual license |

[Archives.cmake](cmake/Archives.cmake) generates reduced libarchive translation units in the build directory to omit host file and format-dispatch code. [Lzop.cmake](cmake/Lzop.cmake) generates a modified LZOkay translation unit for unaligned access and bounds checks. Those generated units are derived from the listed upstream sources. [TerminalEmulator.cmake](cmake/TerminalEmulator.cmake) embeds the font bytes, and [WebTerminal.cmake](cmake/WebTerminal.cmake) copies upstream browser bundles into the native web root.

## Embedded and transitive components

BluebookOS uses the [Apache License 2.0](https://www.apache.org/licenses/LICENSE-2.0). Each third-party component retains its own terms. The review covers the source selections and runtime libraries in the macOS arm64 and WebAssembly builds. No copyleft-only component was identified in those selections.

| Area | Included material and license choices |
| --- | --- |
| Core and UI | ImGui's stb headers use the MIT option. The stb decompressor is public domain. Sokol credits GLFW under zlib/libpng. The build disables ImGui's default fonts and legacy glyph ranges. The original [JetBrains Mono NL](https://github.com/JetBrains/JetBrainsMono) binary is embedded unchanged under [SIL OFL 1.1](https://openfontlicense.org/open-font-license-official-text/). |
| JavaScript and JSON | QuickJS-NG's Unicode tables use the [Unicode License v3](https://www.unicode.org/license.txt). nlohmann/json includes MIT-licensed UTF-8 and Grisu2 code, parts of Abseil under Apache-2.0 and Hedley under CC0. |
| Terminal | libvterm includes libtermkey code under MIT and Markus Kuhn's character-width code under its permissive notice. The browser distributions include xterm.js, webpack bootstrap code, Visual Studio Code and WinJS utilities under MIT, plus character-width and Unicode data. The build recovers credits from the pinned source maps. |
| Archive formats | The build retains the notices of the selected libarchive sources and headers, including NetBSD, UC Regents, and embedded PPMd credits. It uses the 0BSD liblzma library from XZ Utils and the [Apache-2.0 option for Mbed TLS](https://github.com/Mbed-TLS/mbedtls/blob/mbedtls-3.6.5/LICENSE). The upstream Mbed TLS license file lists both options. |
| WebAssembly runtime | [Emscripten](https://emscripten.org/docs/introducing_emscripten/emscripten_license.html) uses the MIT option. The runtime includes Node.js path utilities, WebGL, IDBFS, musl with individual regex, sort and math notices, public-domain dlmalloc, and compiler-rt, libc++ and libc++abi under Apache-2.0 with LLVM exceptions. |

## Checking a release

Build and install both targets as described in the [README](README.md). Run the following check from the repository root.

```sh
python3 -B tests/test_distribution.py build/native build/wasm --dist build/dist
```

The check compares source pins, attribution text and linked libraries against the review inventory. The native linker maps and WebAssembly `runtime-objects.tsv` in the build directories show which libraries were selected. Recheck the underlying sources and applicable notices when changing a dependency, compiler, SDK, platform or link configuration.

Ship the complete CMake install directory, including `licenses.txt`, `LICENSE`, `THIRD_PARTY.md`, `dependency-sources.tsv` and any web vendor notices. The browser serves its bundle at `/licenses.txt`. Build caches, downloaded source trees and SDKs contain additional components outside this distribution.

System libraries supplied by the operating system, separately installed nginx, external model services, test tools, user assets and generated plugins have separate provenance. The dependency review does not establish authorship of project assets or licensing of future model output.
