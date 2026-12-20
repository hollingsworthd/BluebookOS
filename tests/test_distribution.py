#!/usr/bin/env python3
"""Check release notices and linked libraries. Run after building both targets."""

import argparse
import csv
import re
import sys
from pathlib import Path

SOURCE = Path(__file__).resolve().parents[1]
MANIFEST = "dependency-sources.tsv"
# Keep this review list independent of CMake. Recheck notices for every pin change.
PINS = {
    "sokol": ("324c73c2e52e69809f9c242e75f0e572ca783a94f681cd4d27c0ec1f4b652c51", "sokol-LICENSE.txt"),
    "imgui": ("a5224bdc6804dd2d699b0d5c6302f84286f6bcdc6a057b98216df6cfea8d72c9", "imgui-LICENSE.txt"),
    "json": ("04022b05d806eb5ff73023c280b68697d12b93e1b7267a0b22a1a39ec7578069", "nlohmann-json-LICENSE.txt"),
    "sqlite": ("712a7d09d2a22652fb06a49af516e051979a3984adb067da86760e60ed51a7f5", "sqlite-NOTICE.txt"),
    "httplib": ("5186e8d120a018b376d890c9e623fcd78e236772970f225b362cecdd490a729a", "httplib-LICENSE.txt"),
    "{project}_quickjs": ("28bcd89aa3683fd2a946537e5ce3f11cc46b5cbf3383c7561aaef3df5ff9f1dd", "QuickJS-NG-LICENSE.txt"),
    "vterm": ("09156f43dd2128bd347cbeebe50d9a571d32c64e0cf18d211197946aff7226e0", "libvterm-LICENSE.txt"),
    "terminal_font": ("37061c06805ff41da20af69407634809b349d8b73508ef66b52390903b6abfd4", "JetBrainsMono-OFL.txt"),
    "bb_libarchive": ("3877c692621d8fbe9512592cf824c98c4b393525ab96735616ff628086158777", "libarchive-LICENSE.txt"),
    "bb_zlib": ("b99a0b86c0ba9360ec7e78c4f1e43b1cbdf1e6936c8fa0f6835c0cd694a495a1", "zlib-LICENSE.txt"),
    "bb_bzip2": ("ab5a03176ee106d3f0fa90e381da478ddae405918153cca248e682cd0c4a2269", "bzip2-LICENSE.txt"),
    "bb_xz": ("f21fdf2c1ee004de30ca40377a273e3369186e6b7ab7b50a410eaa2e2bbefafb", "liblzma-LICENSE.txt"),
    "bb_mbedtls": ("828ed5cde86688ff0c9de511cabd1598544006336759a75aa917cb2c58f1128f", "mbedtls-LICENSE.txt"),
    "bb_lzokay": ("e7d4ccb74e85ae9b1d1ff23280fff4d5eb75268de3802df70a66705b9e973196", "lzokay-LICENSE.txt"),
    "xterm": ("908e66e04af6c8dc6b00dd3b54de088e2e81e5ed866284fd6c2fb3c2d1c7a3f6", "web/vendor/xterm.LICENSE.txt"),
    "xterm_fit": ("26003b4517a132b64e4ff228fd88a5fda3fff5e606c76093f6dcff772e9ecec0", "web/vendor/xterm_fit.LICENSE.txt"),
    "xterm_links": ("bf463cfff1af4bb1903509830c62ed06bcd0589039f15ea5fba71d7bae5a86da", "web/vendor/xterm_links.LICENSE.txt"),
    "xterm_search": ("e9d0795c72f4de749ed996ad7868f0738b44f37cee1e483be81977cefd7f4f81", "web/vendor/xterm_search.LICENSE.txt"),
}
NATIVE_ONLY = {"httplib", "xterm", "xterm_fit", "xterm_links", "xterm_search"}
CREDITS = {
    "core-NOTICE.txt": ("Sean Barrett", "Hoehrmann", "Florian Loitsch", "Abseil", "Hedley",
                        "GLFW", "Ben Noordhuis"),
    "unicode-LICENSE.txt": ("UNICODE LICENSE V3", "authorization of the copyright holder"),
    "terminal-NOTICE.txt": ("JetBrains Mono NL Project Authors", "libtermkey", "Paul Evans", "Markus Kuhn"),
    "archive-NOTICE.txt": ("Apache-2.0 option for Mbed TLS", "0BSD", "NetBSD Foundation",
                           "Thomas Moestl", "PPMd", "Igor Pavlov", "Regents of the University of California"),
    "libarchive-compress-LICENSE.txt": ("1985, 1986", "Regents of the University of California"),
}
RUNTIME = ("Emscripten", "Node.js", "dlmalloc", "musl/COPYRIGHT", "compiler-rt/LICENSE.TXT",
           "libcxx/LICENSE.TXT", "libcxxabi/LICENSE.TXT", "regcomp.c", "qsort.c", "Arm Limited", "Sun Microsystems")
WEB = ("webpack", "Visual Studio Code", "WinJS", "Fabrice Bellard", "SourceLair", "Christopher Jeffrey",
       "UNICODE LICENSE V3")

WASM_LIBS = set("""libGL-webgl2-getprocaddr.a libc++.a libc++abi.a libc.a libclang_rt.builtins.a
                   libdlmalloc.a libemcc.a libnoexit.a libstubs.a""".split())
MAC_LIBS = {name + ".tbd" for name in """
    Cocoa AppKit Foundation CoreFoundation CoreGraphics CoreVideo QuartzCore Metal MetalKit
    libSystem libc++ libcommonCrypto libcompiler_rt libdispatch libdyld libm libobjc.A libpthread
    libsystem_blocks libsystem_c libsystem_info libsystem_kernel libsystem_m libsystem_malloc
    libsystem_pthread libunwind libutil""".split()}
LINUX_LIBS = set("""libGL.so libX11.so libXext.so libXcursor.so libXi.so libxcb.so libstdc++.so
    libm.so libmvec.so libgcc_s.so libc.so libpthread.so libdl.so librt.so libgcc.a libgcc_eh.a
    libc_nonshared.a libpthread_nonshared.a libpthread.a libdl.a ld-linux-x86-64.so ld-linux-aarch64.so""".split())


def check(condition, message):
    if not condition:
        raise ValueError(message)


def linked(root, project, wasm):
    common = {"liblzma.a"} | {f"lib{project}_{part}.a" for part in ("archives", "js", "kernel", "lzop", "sqlite")}
    terminal = f"lib{project}_terminal.a"
    if wasm:
        with (root / "runtime-objects.tsv").open(encoding="utf-8") as stream:
            rows = csv.reader(stream, delimiter="\t", quoting=csv.QUOTE_NONE)
            check(next(rows, []) == ["reference", "extracted", "symbol"], "unexpected runtime-objects.tsv header")
            libs = set()
            for row in rows:
                check(len(row) == 3 and ".a(" in row[1], f"unrecognized runtime extraction {row}")
                libs.add(Path(row[1].split("(")[0]).name)
        allowed = common | {terminal} | WASM_LIBS
        check(libs == allowed, f"review runtime library changes {sorted(libs ^ allowed)}")
        return

    maps = list(root.glob("*-link.map"))
    check(len(maps) == 2, "expected two native link maps")
    all_libs = set()
    for path in maps:
        # Apple maps may contain non-UTF8 strings in the symbol table.
        text = path.read_text(errors="replace").split("# Sections:", 1)[0]
        names = set(re.findall(r"(?:^|[/\s])([\w.+-]+\.(?:a|so|tbd|dylib))(?:\.\d+)*(?=[\s(]|$)", text))
        check(common <= names, f"{path} missing {sorted(common - names)}")
        all_libs.update(names)
    unknown = all_libs - common - {terminal} - MAC_LIBS - LINUX_LIBS
    check(not unknown, f"review linked libraries {sorted(unknown)}")
    check(terminal in all_libs, "missing terminal library in link maps")


def verify(root, dist):
    cache = (root / "CMakeCache.txt").read_text()
    match = re.search(r"^CMAKE_PROJECT_NAME:STATIC=(.+)$", cache, re.M)
    check(match, "missing CMake project name")
    project = match.group(1)
    wasm = bool(re.search(r"^EMSCRIPTEN:\w+=(1|ON|TRUE)$", cache, re.M))
    expected = {key.format(project=project): value for key, value in PINS.items()
                if not (wasm and key in NATIVE_ONLY)}
    notices = {file for _, file in expected.values()}
    with (root / MANIFEST).open(encoding="utf-8") as stream:
        rows = csv.reader(stream, delimiter="\t")
        check(next(rows, []) == ["component", "sha256", "url"], "unexpected dependency manifest header")
        for name, digest, url in rows:
            check(name in expected, f"review unknown or duplicate dependency {name}")
            check(digest == expected.pop(name)[0] and url.startswith("https://"), f"review changed pin {name}")
        check(not expected, f"missing pins {sorted(expected)}")

    credits = CREDITS.copy()
    credits["wasm-runtime-NOTICE.txt" if wasm else "web/vendor/xterm.LICENSE.txt"] = RUNTIME if wasm else WEB
    if not wasm:
        credits["core-NOTICE.txt"] += ("Marcin Kolny", "Yuji Hirose")
    project_license = next((p for p in root.glob("*-LICENSE.txt") if p.name.lower() == project + "-license.txt"), None)
    check(project_license, "missing project license")
    check(project_license.read_bytes() == (SOURCE / "LICENSE").read_bytes(), "project license mismatch")
    check((root / "THIRD_PARTY.md").read_bytes() == (SOURCE / "THIRD_PARTY.md").read_bytes(), "stale THIRD_PARTY.md")
    installed = {name: root / name for name in ("licenses.txt", MANIFEST, "THIRD_PARTY.md")}
    installed["LICENSE"] = SOURCE / "LICENSE"
    bundle = (root / "licenses.txt").read_bytes()
    for name in notices | credits.keys() | {MANIFEST, project_license.name, "THIRD_PARTY.md"}:
        data = (root / name).read_bytes()
        section = f"============ {name} ============\n\n".encode() + data + b"\n\n"
        check(len(data.strip()) > 100 and section in bundle,
              f"missing or incomplete {name} in licenses.txt")
        for credit in credits.get(name, ()):
            check(credit.encode() in data, f"missing {credit} in {name}")
        if name.startswith("web/"):
            installed[name] = root / name
    if not wasm:
        check((root / "web/licenses.txt").read_bytes() == bundle, "stale web/licenses.txt")
        installed["web/licenses.txt"] = root / "licenses.txt"
    linked(root, project, wasm)
    if dist:
        packages = [p.parent for p in dist.rglob(MANIFEST) if p.read_bytes() == (root / MANIFEST).read_bytes()]
        check(packages, f"no matching installed manifest in {dist}")
        for package in packages:
            for name, source in installed.items():
                check((package / name).read_bytes() == source.read_bytes(), f"stale {package / name}")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("builds", nargs="+", type=Path)
    parser.add_argument("--dist", type=Path, help="also verify matching installed packages")
    args = parser.parse_args()
    failed = False
    for build in args.builds:
        try:
            verify(build, args.dist)
            print(f"{build}: distribution checks passed")
        except (OSError, ValueError, csv.Error) as error:
            print(f"{build}: {error}", file=sys.stderr)
            failed = True
    return int(failed)


if __name__ == "__main__":
    sys.exit(main())
