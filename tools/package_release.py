#!/usr/bin/env python3
"""Build a relocatable shipping layout from a completed build (no source at launch)."""
from __future__ import annotations
import argparse
import concurrent.futures
import platform
import fnmatch
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import socket
import subprocess
import sys
import struct
import zipfile

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT))
# Linked components, not build tools or tests. Nested licenses cover bundled code.
NOTICES = {
    "nlohmann_json": ["LICENSE.MIT"], "curl": ["COPYING"],
    "sdl3": ["LICENSE.txt"], "imgui": ["LICENSE.txt"],
    "freetype": ["docs/FTL.TXT", "LICENSE.TXT"], "webp": ["COPYING", "PATENTS"],
    "stb": ["LICENSE"], "nanosvg": ["LICENSE.txt"], "openxr_sdk": ["LICENSE"],
    "zlib": ["LICENSE"], "venture_zlib_ng": ["LICENSE.md"], "boost_headers": ["LICENSE_1_0.txt"],
    "fmt": ["LICENSE"], "mcl": ["LICENSE"], "xbyak": ["COPYRIGHT"], "robin_map": ["LICENSE"],
    "miniz": ["LICENSE"], "mimalloc": ["LICENSE"],
    "venture_astcenc": ["LICENSE.txt"], "utf8proc": ["LICENSE.md"],
    "venture_vulkan_headers": ["LICENSES/Apache-2.0.txt", "LICENSES/MIT.txt"], "venture_xr_headers": ["LICENSE"],
}
# Sources kept in the repository (xbyak carries Venture's dual-mapping change).
IN_TREE = {"xbyak": ROOT / "src/jit/xbyak"}
# ANGLE Vulkan backend: linked dependencies/headers, excluding its test suites,
# source generators, desktop GL and window-system backends, OpenCL and toolchain
# dependencies.
ANGLE_NOTICES = ("third_party/abseil-cpp/", "third_party/astc-encoder/src/LICENSE.txt",
                 "third_party/spirv-tools/src/LICENSE", "third_party/spirv-headers/src/LICENSE",
                 "third_party/vulkan-headers/src/LICENSE.md", "third_party/vulkan_memory_allocator/LICENSE.txt", "third_party/zlib/",
                 "third_party/perfetto/LICENSE", "src/third_party/volk/")


def copy(source, target):
    if not source.is_file():
        raise RuntimeError("Missing shipping file: " + str(source.relative_to(ROOT) if source.is_relative_to(ROOT) else source.name))
    target.parent.mkdir(parents=True, exist_ok=True)
    shutil.copy2(source, target)


def venture_version():
    """The full version (0.3.0-alpha.4) as CMakeLists.txt sets it: the release tag without its v."""
    text = (ROOT / "CMakeLists.txt").read_text(encoding="utf-8")
    version = re.search(r"project\(Venture VERSION ([0-9.]+)", text).group(1)
    suffix = re.search(r'set\(VENTURE_VERSION_SUFFIX "([^"]*)"\)', text).group(1)
    return f"{version}-{suffix}" if suffix else version


RELEASES = "https://github.com/Villagers654/Venture/releases/download"


def release_tag():
    """The release the layout's files are attached to. Release builds check out their tag,
    which is v<version> except for diagnostic builds (vdiag-signin-1 carries
    0.3.0-alpha.19.signin); VENTURE_RELEASE_TAG overrides."""
    if os.environ.get("VENTURE_RELEASE_TAG"):
        return os.environ["VENTURE_RELEASE_TAG"]
    expected = "v" + venture_version()
    try:
        tags = subprocess.run(["git", "-C", str(ROOT), "tag", "--points-at", "HEAD"], capture_output=True,
                              text=True, check=True).stdout.split()
    except (OSError, subprocess.CalledProcessError):
        return expected
    tags = [t for t in tags if t.startswith("v")]
    return expected if expected in tags or len(tags) != 1 else tags[0]


def layoutlib_component(output, windows):
    """Moves layoutlib/ out of the layout into its own release file, downloaded the first
    time a 2D app needs it (src/common/layoutlib_component.h), and records it in
    layoutlib.json. Returns the archive's path, beside the layout."""
    name = "Venture-layoutlib-windows64.zip" if windows else "Venture-layoutlib-linux-x86_64.zip"
    archive = output.parent / name
    archive.unlink(missing_ok=True)
    source = output / "layoutlib"
    with zipfile.ZipFile(archive, "w", zipfile.ZIP_DEFLATED, compresslevel=9) as out:
        for path in sorted(source.rglob("*")):
            if path.is_file():
                info = zipfile.ZipInfo(path.relative_to(output).as_posix(), (1980, 1, 1, 0, 0, 0))
                info.compress_type = zipfile.ZIP_DEFLATED
                info.external_attr = 0o644 << 16
                with path.open("rb") as data:
                    out.writestr(info, data.read(), compresslevel=9)
    for path in sorted(source.rglob("*"), key=lambda p: len(p.parts), reverse=True):
        path.unlink() if path.is_file() else path.rmdir()
    source.rmdir()
    digest = hashlib.sha256(archive.read_bytes()).hexdigest()
    (output / "layoutlib.json").write_text(json.dumps({
        "url": f"{RELEASES}/{release_tag()}/{name}", "sha256": digest,
        "size": archive.stat().st_size}, indent=2) + "\n")
    print(f"2D component: {archive} ({archive.stat().st_size / 1048576:.1f} MiB)")
    return archive


def tree(source, target):
    for path in sorted(source.rglob("*")):
        if path.is_file():
            copy(path, target / path.relative_to(source))


# Third-party files shipped as received: never modified, and only checked for
# this machine's paths and identity (their upstream build paths are not ours).
THIRD_PARTY = ("licenses/*", "java/asm/*", "java/dex2jar/*", "layoutlib/lib/*", "layoutlib/data/*",
               "layoutlib/licenses/*")


# Copied byte for byte from a hash-pinned archive (layoutlib's runtime JAR from
# Google's Maven): no build of this machine wrote them, so their contents cannot
# carry its paths or identity, and reading 250 MB of fonts and ICU data three
# ways took half a minute here and minutes on CI. Their names are still checked.
RECEIVED = ("layoutlib/lib/*", "layoutlib/data/*", "layoutlib/licenses/*")


def is_third_party(name, patterns=THIRD_PARTY):
    return any(fnmatch.fnmatchcase(name, pattern) for pattern in patterns)


def identity(build=None):
    """Paths, account names and host names of this machine that must not ship."""
    forbidden = [str(ROOT), str(Path.home())] + ([str(build), str(Path(build).resolve())] if build else [])
    users = [os.environ.get(name, "") for name in ("USERNAME", "USER", "LOGNAME")]
    hosts = [os.environ.get("COMPUTERNAME", "")]
    try:
        hosts.append(socket.gethostname())
    except OSError:
        pass
    # Generic names are not identities (and would match ordinary words).
    generic = {"", "localhost", "root", "runner", "runneradmin", "user", "admin", "ubuntu", "builder", "build"}
    users = sorted({u for u in users if u.lower() not in generic})
    hosts = sorted({h for h in hosts if h.lower() not in generic})
    shared = {"", "/", "\\", "/tmp", "/var/tmp"}  # a container's HOME may be a shared folder
    forbidden = sorted({f for f in forbidden if f.rstrip("/\\") not in shared and len(f) > 2})
    return forbidden, users, hosts


def scan(layout, forbidden, users=(), hosts=(), third_party=THIRD_PARTY):
    """Raise when a file in layout leaks a build path or the packager's identity.

    Checks ASCII and both UTF-16 alignments of every file, its name and the
    entries of JARs and ZIPs. This machine's paths match as whole absolute
    paths (not preceded or followed by a path character, so /src does not match
    deps/fetch/sdl3-src/src/ and C:/x/Venture does not match C:/x/Venture-wt).
    Host names match as whole tokens; account names only in path or login
    context (dir/user, DOMAIN\\user, user@host), since short account names are
    often ordinary words in third-party data (public-suffix TLDs, translated
    Android resources). Any other build machine's paths (C:/Users/, /home/<u>/,
    .../build/) are rejected too, except in third-party files shipped as received.
    """
    # Each pattern goes with the literals one of which every match contains: a
    # substring test (memchr speed) decides whether the regex runs at all, and
    # whether the UTF-16 views need decoding. The regexes alone took 90% of
    # packaging time (minutes on CI) on files that hold none of the literals.
    own = []
    for value in forbidden:
        # A POSIX path only in its own form (\\root is a registry key, not /root).
        variants = {value} if value.startswith("/") else {value, value.replace("\\", "/"), value.replace("/", "\\")}
        for variant in variants:
            if variant:
                literal = variant.lower().encode()
                own.append((rb"(?<![a-z0-9._~-])" + re.escape(literal) + rb"(?![a-z0-9._~-])", (literal,)))
    token = lambda value, inner: rb"(?<![a-z0-9])" + inner(re.escape(value.lower().encode())) + rb"(?![a-z0-9])"
    own += [(token(value, lambda v: v), (value.lower().encode(),)) for value in sorted(set(hosts)) if value]
    own += [(token(value, lambda v: rb"(?:(?<=[/\\@])" + v + rb"|" + v + rb"(?=[/\\@]))"), (value.lower().encode(),))
            for value in sorted(set(users)) if value]
    drive = rb"(?<![a-z0-9])[a-z]:[/\\](?![/\\])"
    # A drive-rooted path through one of these directories holds /dir/ with either slash on each side.
    through = lambda *dirs: tuple(a + d + b for d in dirs for a in (b"/", b"\\") for b in (b"/", b"\\"))
    generic = [(drive + rb"(?:users|build|agent|workspace)[/\\]",
                tuple(a + d + b for d in (b"users", b"build", b"agent", b"workspace")
                      for a in (b":/", b":\\") for b in (b"/", b"\\"))),
               # LLVM's release libc++abi (the Linux arm64 sysroot's, linked
               # statically) names its sources by GitHub's public CI checkout.
               (rb"(?<![:/\\a-z0-9])/(?:home|users)/(?!runner/work/llvm-project/llvm-project/)[^/\x00\s]+/",
                (b"/home/", b"/users/")),
               (drive + rb"[^\x00\r\n]{0,512}[/\\](?:build|src|source|_work|out|\.deps)[/\\]",
                through(b"build", b"src", b"source", b"_work", b"out", b".deps"))]
    own = [(re.compile(p), anchors) for p, anchors in own]
    generic = [(re.compile(p), anchors) for p, anchors in generic]

    def wide(patterns):
        # The UTF-16 views lower-case after decoding: ASCII letters then match
        # whatever case the raw code units had (bytes.lower() covers that), and
        # U+212A KELVIN SIGN and U+0130 lower to "k" and "i" + a combining dot.
        anchors = [a for _, group in patterns for a in group]
        ascii_only = all(a.isascii() for a in anchors)
        risky = any(b"k" in a or b"i" in a for a in anchors)
        # One alternation finds whether any anchor occurs in a single pass, far
        # quicker than a substring search per anchor over a large buffer.
        either = lambda group: re.compile(b"|".join(re.escape(a) for a in sorted(set(group), key=len, reverse=True)))
        return (patterns, ascii_only, risky, either(a.decode().encode("utf-16le") for a in anchors if a.isascii()),
                either(anchors))

    only_own, everything = wide(own), wide(own + generic)

    def check(data, name, prepared):
        patterns, ascii_only, risky, wide_anchors, any_anchor = prepared
        lowered = data.lower()
        views = [lowered]
        # Decode both UTF-16 alignments only when the raw bytes can hold a match;
        # deleting NUL bytes would join unrelated C strings and misclassify URI
        # schemes as absolute Windows paths.
        if (not ascii_only or wide_anchors.search(lowered)
                or (risky and (b"\x2a\x21" in data or b"\x30\x01" in data))):
            views += [data[offset:].decode("utf-16le", errors="replace").lower().encode("utf-8") for offset in (0, 1)]
        for view in views:
            if ascii_only and not any_anchor.search(view):
                continue
            for pattern, group in patterns:
                if not any(a in view for a in group):
                    continue
                match = pattern.search(view)
                if match:
                    raise RuntimeError("Non-redistributable path or identity in %s: %r" % (name, match.group()[:120]))

    for path in sorted(Path(layout).rglob("*")):
        if not path.is_file():
            continue
        name = path.relative_to(layout).as_posix()
        patterns = only_own if is_third_party(name, third_party) else everything
        check(name.encode("utf-8"), name, everything)
        if is_third_party(name, RECEIVED):
            continue
        check(path.read_bytes(), name, patterns)
        if path.suffix.lower() in (".jar", ".zip"):
            with zipfile.ZipFile(path) as archive:
                entries = [(entry.filename, archive.read(entry)) for entry in archive.infolist()]
            # Tens of thousands of small class files: scan the archive's names and
            # contents as one buffer each. The separator ends every pattern, so a
            # match inside an entry is still found; entry by entry runs only on a
            # hit, to name the entry (or dismiss a match across two of them).
            names = b"\n".join(entry.encode("utf-8") for entry, _ in entries)
            contents = b"\n".join(data for _, data in entries)
            try:
                check(names, name, everything)
                check(contents, name, patterns)
            except RuntimeError:
                for entry, data in entries:
                    check(entry.encode("utf-8"), name + ":" + entry, everything)
                    check(data, name + ":" + entry, patterns)


def remap_pe_source_names(path):
    """Remap prebuilt __FILE__ diagnostics without moving any bytes or suffixes.

    Our compiler prefix map cannot affect the prebuilt libc++abi archive. Its
    diagnostic literals live in .rdata. Preserve length, terminators, basename
    and every suffix offset (the linker may pool string suffixes).
    """
    data = bytearray(path.read_bytes())
    if data[:2] != b"MZ":
        return
    pe = struct.unpack_from("<I", data, 0x3c)[0]
    count = struct.unpack_from("<H", data, pe + 6)[0]
    headers = pe + 24 + struct.unpack_from("<H", data, pe + 20)[0]
    # LLVM strip removes DWARF/symbol tables, but preserves MSVC CodeView
    # records embedded in .rdata. Remove only those debug records; keep POGO,
    # reproducibility and extended DLL characteristics (including CET flags).
    optional_size = struct.unpack_from("<H", data, pe + 20)[0]
    if optional_size:
        optional = pe + 24
        magic = struct.unpack_from("<H", data, optional)[0]
        directories = optional + (112 if magic == 0x20b else 96)
        debug_rva, debug_size = struct.unpack_from("<II", data, directories + 6 * 8)
        for index in range(count):
            section = headers + index * 40
            virtual_size, virtual_address, raw_size, raw_offset = struct.unpack_from("<IIII", data, section + 8)
            if debug_rva and virtual_address <= debug_rva < virtual_address + raw_size:
                debug_offset = raw_offset + debug_rva - virtual_address
                for entry in range(debug_offset, debug_offset + debug_size, 28):
                    kind, size, rva, offset = struct.unpack_from("<IIII", data, entry + 12)
                    if kind == 2:
                        data[offset:offset + size] = b"\0" * size
                        data[entry:entry + 28] = b"\0" * 28
                break
    source = re.compile(rb"(?<![a-zA-Z0-9])(?:[a-zA-Z]:[/\\](?![/\\])|/(?:home|Users)/)[ -~]+?\.(?:cpp|cc|c|h|hpp)(?=\x00)")
    for index in range(count):
        header = headers + index * 40
        if data[header:header + 8].rstrip(b"\0") != b".rdata":
            continue
        size, offset = struct.unpack_from("<II", data, header + 16)
        for match in source.finditer(data[offset:offset + size]):
            value = match.group()
            prefix = max(value.rfind(b"/"), value.rfind(b"\\")) + 1
            # Relative diagnostic directory, with the original suffix intact.
            replacement = b"source/" + b"_" * (prefix - 8) + b"/"
            if prefix < 8:
                raise RuntimeError("Unexpected short source path")
            start = offset + match.start()
            data[start:start + prefix] = replacement
    path.write_bytes(data)


# DLLs that every supported Windows 10/11 x64 installation provides (Home,
# Pro, Enterprise, Education, LTSC and the N editions). Deliberately absent:
# MSVC runtimes (vcruntime*, msvcp*, concrt*, vccorlib*), debug CRTs, D3DX and
# d3dcompiler_* and Media Foundation / Windows Media (missing on N editions).
# Those must ship in the release layout or be loaded
# dynamically with a fallback.
WINDOWS_SYSTEM_DLLS = frozenset("""
advapi32 authz avrt bcrypt bcryptprimitives cabinet cfgmgr32 combase comctl32
comdlg32 credui crypt32 cryptbase cryptnet d2d1 d3d11 d3d12 d3d9 dbghelp dcomp
dhcpcsvc dinput8 dnsapi dsound dwmapi dwrite dxgi dxva2 gdi32 gdiplus glu32 hid
imagehlp imm32 iphlpapi kernel32 kernelbase ksuser mpr msimg32 msvcrt mswsock
ncrypt netapi32 normaliz ntdll ole32 oleacc oleaut32 opengl32 powrprof propsys
psapi rpcrt4 secur32 setupapi shcore shell32 shlwapi sspicli ucrtbase urlmon
user32 userenv usp10 uxtheme version wevtapi winhttp wininet winmm winspool.drv
wintrust wldap32 ws2_32 wsock32 wtsapi32 xinput1_4 xinput9_1_0
""".split())
# Installed by every Vulkan-capable GPU driver; Venture requires one.
GPU_DRIVER_DLLS = frozenset({"vulkan-1"})
# Directories, relative to the layout, whose DLLs a module may resolve against
# besides its own directory (the JRE loads its DLLs from its bin directories).
LAYOUT_DLL_DIRS = ("", "java/jdk/bin", "java/jdk/bin/server")


def is_os_provided(name):
    lower = name.lower()
    if lower.startswith(("api-ms-win-", "ext-ms-win-")):
        return True
    stem = lower[:-4] if lower.endswith(".dll") else lower
    return stem in WINDOWS_SYSTEM_DLLS or stem in GPU_DRIVER_DLLS


def pe_imports(path, readobj):
    """Return the regular and delay-loaded DLL imports of one PE file."""
    result = subprocess.run([str(readobj), "--coff-imports", str(path)], check=True, capture_output=True, text=True)
    return re.findall(r"^  Name: (.+)$", result.stdout, re.M)


def import_report(layout, readobj):
    """Map each PE in the layout to (imports, imports neither OS-provided nor shipped)."""
    layout = Path(layout)
    # Windows resolves DLL names case-insensitively; this also runs on Linux.
    shipped = {}
    for path in layout.rglob("*"):
        if path.is_file():
            shipped.setdefault(path.parent, set()).add(path.name.lower())
    report = {}
    binaries = [path for path in sorted(layout.rglob("*")) if path.is_file() and path.suffix.lower() in (".exe", ".dll")]
    with concurrent.futures.ThreadPoolExecutor(os.cpu_count()) as pool:
        all_imports = list(pool.map(lambda path: pe_imports(path, readobj), binaries))
    for path, imports in zip(binaries, all_imports):
        directories = [path.parent] + [layout / d for d in LAYOUT_DLL_DIRS]
        missing = [name for name in imports if not is_os_provided(name)
                   and not any(name.lower() in shipped.get(d, ()) for d in directories)]
        report[path.relative_to(layout).as_posix()] = (imports, missing)
    return report


def check_imports(layout, readobj):
    """Reject PE imports that are neither shipped nor guaranteed by Windows.

    Independent of the build machine: a DLL present in the packager's System32
    (an SDK, Visual Studio or driver install) is not evidence that end users
    have it.
    """
    problems = [name + " in " + module for module, (_, missing) in import_report(layout, readobj).items() for name in missing]
    if problems:
        raise RuntimeError("Unresolved import " + "; ".join(problems))


def configured_sources(build):
    """Honor the same source overrides that supplied the linked dependency."""
    cache = build / "CMakeCache.txt"
    result = {}
    shared = {}
    if cache.is_file():
        for line in cache.read_text(encoding="utf-8").splitlines():
            key, separator, value = line.partition("=")
            if separator and value and key.startswith("FETCHCONTENT_SOURCE_DIR_"):
                name = key.partition(":")[0].removeprefix("FETCHCONTENT_SOURCE_DIR_").lower()
                result[name] = Path(value)
            elif separator and value and key.startswith("VENTURE_FETCH_SOURCE_DIR_"):
                # The shared source cache (cmake/FetchCache.cmake); an explicit override wins.
                shared[key.partition(":")[0].removeprefix("VENTURE_FETCH_SOURCE_DIR_").lower()] = Path(value)
            elif separator and value and key.partition(":")[0] == "FETCHCONTENT_BASE_DIR":
                result[None] = Path(value)
    return {**shared, **result}


def headless_jre(build, jdk):
    """The runtime's JVM is always headless (-Djava.awt.headless=true). Drop the
    X11 and ALSA bridges (they link libX11/libasound, which a Wayland desktop
    need not have) and give it bundled fonts with a static font configuration,
    so text renders without fontconfig or installed fonts."""
    for name in ("libawt_xawt.so", "libjawt.so", "libsplashscreen.so", "libjsound.so"):
        (jdk / "lib" / name).unlink(missing_ok=True)
    fetched = configured_sources(build)
    fonts = fetched.get("dejavu_fonts", fetched.get(None, ROOT / ".deps/fetch") / "dejavu_fonts-src")
    for name in ("DejaVuSans.ttf", "DejaVuSans-Bold.ttf"):
        copy(fonts / "ttf" / name, jdk / "lib/fonts" / name)
    copy(ROOT / "tools/dex/fontconfig.properties", jdk / "lib/fontconfig.properties")
    copy(fonts / "LICENSE", jdk.parent.parent / "licenses/dejavu-fonts/LICENSE")


def cmake_target(build):
    """(CMAKE_SYSTEM_NAME, CMAKE_SYSTEM_PROCESSOR) of a build tree: a cross
    build (cmake/toolchains/linux-arm64.cmake) packages for its target."""
    # CMake records the target in CMakeFiles/<version>/CMakeSystem.cmake.
    text = "".join(path.read_text(encoding="utf-8") for path in sorted((build / "CMakeFiles").glob("*/CMakeSystem.cmake")))
    system = re.search(r'^set\(CMAKE_SYSTEM_NAME "(.*)"\)$', text, re.M)
    processor = re.search(r'^set\(CMAKE_SYSTEM_PROCESSOR "(.*)"\)$', text, re.M)
    host = ("Windows", "AMD64") if os.name == "nt" else (platform.system(), platform.machine())
    return (system.group(1) if system else host[0], processor.group(1) if processor else host[1])


def static_runtime_notices(build, output):
    """Notices for system libraries linked statically by the Linux baseline
    toolchain (cmake/toolchains/linux-baseline.cmake): OpenSSL and libc++.
    A cross build's sysroot carries no documentation: its OpenSSL 3 is
    Apache-2.0 and its libc++ is LLVM's (Apache-2.0 with LLVM exceptions)."""
    cache = (build / "CMakeCache.txt").read_text(encoding="utf-8") if (build / "CMakeCache.txt").is_file() else ""
    # A cross build (cmake/toolchains/linux-arm64.cmake) links from a sysroot.
    sysroot = re.search(r"^CMAKE_TOOLCHAIN_FILE:\w+=.*/linux-arm64\.cmake$", cache, re.M)
    crypto = re.search(r"^OPENSSL_CRYPTO_LIBRARY:FILEPATH=(.*)$", cache, re.M)
    if crypto and crypto.group(1).endswith(".a"):
        candidates = [Path("/usr/share/doc") / name / "copyright" for name in ("libssl-dev", "libssl3", "openssl")]
        candidates.append(Path(crypto.group(1)).parent.parent / "share/doc/openssl/LICENSE.txt")
        if sysroot:
            candidates.append(ROOT / "LICENSES/Apache-2.0.txt")
        source = next((p for p in candidates if p.is_file()), None)
        if source is None:
            raise RuntimeError("OpenSSL is linked statically but its license was not found")
        copy(source, output / "licenses/openssl" / ("LICENSE.txt" if source.suffix == ".txt" else "copyright"))
    if "-static-libstdc++" in cache and "-stdlib=libc++" in cache:
        llvm = sorted(Path("/usr/share/doc").glob("libc++*-dev/copyright"))
        if llvm:
            copy(llvm[-1], output / "licenses/llvm-runtime/copyright")
        elif sysroot:
            copy(ROOT / "tools/release-notices/llvm/LICENSE.txt", output / "licenses/llvm-runtime/LICENSE.txt")
        else:
            raise RuntimeError("libc++ is linked statically but its license was not found")


def package(build, output, angle, strip, readobj):
    if output.exists():
        for current, dirs, files in os.walk(output, followlinks=False):
            for name in dirs + files:
                path = Path(current) / name
                if path.is_symlink() or (hasattr(path, "is_junction") and path.is_junction()):
                    raise RuntimeError("Output must not contain links")
        # Never recursively delete or traverse a junction. Only our manifest may
        # authorize replacement of individual files in an existing layout.
        manifest = output / "release-files.json"
        if not manifest.is_file():
            raise RuntimeError("Output exists without a release manifest; choose a fresh directory")
        previous = json.loads(manifest.read_text())
        actual = {p.relative_to(output).as_posix() for p in output.rglob("*") if p.is_file()}
        if actual != set(previous["files"]) | {manifest.name}:
            raise RuntimeError("Output contains untracked files; choose a fresh directory")
        for name in previous["files"]:
            path = output / name
            if path.is_symlink() or not path.resolve().is_relative_to(output.resolve()):
                raise RuntimeError("Output must not contain links")
            path.unlink()
        manifest.unlink()
        for directory in sorted((p for p in output.rglob("*") if p.is_dir()), key=lambda p: len(p.parts), reverse=True):
            directory.rmdir()
    output.mkdir(parents=True, exist_ok=True)
    bin_dir = build / "bin"
    system, processor = cmake_target(build)
    windows = system == "Windows"
    host_windows = os.name == "nt"
    suffix = ".exe" if windows else ""
    names = ["venture" + suffix, "venture-cli" + suffix, "venture-runtime" + suffix, "venture-framework.jar",
             "venture-java-bridge.jar"]
    if windows:
        names += ["libEGL.dll", "libGLESv2.dll", "eye-scale-titles.json", "steam-portraits.json"]
    elif angle:
        names += ["libEGL.so", "libGLESv2.so"]
    names += ["avutil-60.dll", "swresample-6.dll", "avcodec-62.dll", "avformat-62.dll", "swscale-9.dll"] if windows else [
        "libavutil.so.60", "libswresample.so.6", "libavcodec.so.62", "libavformat.so.62", "libswscale.so.9"]
    if not windows:
        names.append("libsqlite3.so.0")
    for name in names:
        source = bin_dir / name
        if not windows and name in ("libEGL.so", "libGLESv2.so") and not source.is_file():
            source = angle / "bin" / name
        copy(source, output / name)
    # Android 2D apps' framework (docs/design/layoutlib.md): layoutlib with its
    # natives, data and licenses, on hosts that build it (x86_64).
    if (bin_dir / "venture-framework-2d.jar").is_file():
        copy(bin_dir / "venture-framework-2d.jar", output / "venture-framework-2d.jar")
        # What the 2D side adds, read when a game dies without it; ships in the
        # main download so it works before the component is downloaded.
        copy(bin_dir / "android-2d-index.txt", output / "android-2d-index.txt")
        tree(bin_dir / "layoutlib", output / "layoutlib")
    copy(bin_dir / "LICENSES/LGPL-2.1.txt", output / "licenses/ffmpeg/LGPL-2.1.txt")
    copy(bin_dir / "venture-ffmpeg.json", output / "licenses/ffmpeg/venture-ffmpeg.json")
    # FFmpeg's source is offered from the same place as the downloads (LGPL-2.1
    # section 6(d)): each release carries the pinned upstream archive and its
    # signature as assets, instead of an 11 MB copy in every package.
    recipe = json.loads((bin_dir / "venture-ffmpeg.json").read_text())["recipe"]
    for key, notice in (("dav1d", "dav1d.txt"), ("nv_codec_headers", "nv-codec-headers.txt"),
                        ("libva", "libva.txt"), ("libva", "vaapi.c"),
                        ("video_decode_patch", "video-decode.patch")):
        if key in recipe:
            copy(bin_dir / "LICENSES" / notice, output / "licenses/ffmpeg" / notice)
    (output / "licenses/ffmpeg/SOURCE.txt").write_text(
        f"FFmpeg {recipe['version']}, built with the configuration in venture-ffmpeg.json.\n\n"
        "The upstream source archive is attached to every Venture release\n"
        f"as Venture-source-ffmpeg-{recipe['version']}.tar.xz with FFmpeg's signature (.asc):\n"
        "https://github.com/Villagers654/Venture/releases\n\n"
        f"SHA-256 {recipe['sha256']}\n"
        f"Upstream: https://ffmpeg.org/releases/ffmpeg-{recipe['version']}.tar.xz\n"
        + ("Apply video-decode.patch with patch -p1 in the extracted source tree before building.\n"
           if "video_decode_patch" in recipe else "")
        + ("The Linux build includes the optional VA-API loader in vaapi.c.\n" if "libva" in recipe else ""),
        encoding="utf-8")
    if windows:
        copy(bin_dir / "java/venture-java.exe", output / "java/venture-java.exe")
    agent = "java/agent/venture-jvmti-agent" + (".dll" if windows else ".so")
    copy(bin_dir / agent, output / agent)
    for name in ("dex/classes", "asm"):
        tree(bin_dir / "java" / name, output / "java" / name)
    # jdeps follows all compiled driver classes and recursively resolves the
    # reachable library classes. This excludes dex2jar's unused CLI/tool jars.
    jdeps = ROOT / ".deps/jdk/bin" / ("jdeps.exe" if host_windows else "jdeps")
    cp = os.pathsep.join([str(bin_dir / "java/asm/asm.jar"), str(bin_dir / "java/dex2jar/lib/*")])
    dependencies = subprocess.run([str(jdeps), "--multi-release", "21", "--recursive",
        "--class-path", cp, str(bin_dir / "java/dex/classes")],
        check=True, capture_output=True, text=True).stdout
    if " -> not found" in dependencies:
        raise RuntimeError("Converter has unresolved Java dependencies")
    jars = {Path(line.split(" -> ", 1)[1].strip()) for line in dependencies.splitlines()
            if " -> " in line and not line.startswith(" ") and line.rstrip().endswith(".jar")}
    if not jars:
        raise RuntimeError("jdeps found no converter dependencies")
    for jar in sorted(jars):
        if jar.parent == bin_dir / "java/dex2jar/lib":
            copy(jar, output / "java/dex2jar/lib" / jar.name)
    for name in ("LICENSE.txt", "NOTICE.txt"):
        copy(bin_dir / "java/dex2jar" / name, output / "java/dex2jar" / name)
    copy(bin_dir / "java/android-32.hierarchy.tsv", output / "java/android-32.hierarchy.tsv")
    # The JRE for the target: the host's jlink with the target JDK's modules
    # (the same release) for a Linux arm64 cross build.
    jre = [sys.executable, str(ROOT / "tools/dex/make_jre.py"), str(output / "java/jdk")]
    if system == "Linux" and processor in ("aarch64", "arm64") and platform.machine().lower() not in ("aarch64", "arm64"):
        jre += ["--jdk", str(ROOT / ".deps/jdk-linux-aarch64")]
    subprocess.run(jre, check=True)
    # jlink links each module's legal notices to java.base's copies on POSIX.
    # The layout must stay link-free (repackaging and runtime bundles reject
    # links), so materialize them as regular files.
    for path in sorted((output / "java/jdk").rglob("*")):
        if path.is_symlink():
            target = path.resolve()
            if not path.is_file() or not target.is_relative_to((output / "java/jdk").resolve()):
                raise RuntimeError(f"JDK link escapes the image: {path}")
            path.unlink()
            shutil.copy2(target, path)
    if not windows:
        headless_jre(build, output / "java/jdk")
    # jlink retains the JNI import archive, although embedding/launching the
    # JVM loads its DLL. Import archives and symbols are development files.
    for path in (output / "java/jdk").rglob("*"):
        if path.is_file() and path.suffix.lower() in (".lib", ".a", ".pdb"):
            path.unlink()
    if windows:
        # Windows 10 and later always load their own Universal CRT, never an
        # application's copy (ucrtbase.dll and its api-ms-win-crt-* forwarders,
        # 2 MB); the JVM never shows a splash screen (splashscreen.dll).
        for path in (output / "java/jdk/bin").iterdir():
            name = path.name.lower()
            if name in ("ucrtbase.dll", "splashscreen.dll") or name.startswith("api-ms-win-"):
                path.unlink()
    # Native binaries are copied, then stripped; the build retains its symbols.
    # layoutlib's natives are Google's release builds, shipped as published.
    def strip_one(path):
        subprocess.run([str(strip), "--strip-all", str(path)], check=True)
        if windows:
            remap_pe_source_names(path)
    natives = [path for path in sorted(output.rglob("*")) if not path.is_relative_to(output / "layoutlib")
               and path.is_file() and (path.suffix in (".dll", ".exe") or (not windows and (".so" in path.name or path.name in ("venture", "venture-cli", "venture-runtime", "java"))))]
    with concurrent.futures.ThreadPoolExecutor(os.cpu_count()) as pool:
        list(pool.map(strip_one, natives))
    copy(ROOT / "LICENSE", output / "LICENSE")
    copy(ROOT / "LICENSES/MIT.txt", output / "licenses/venture/MIT.txt")
    copy(ROOT / "LICENSES/0BSD.txt", output / "licenses/venture/0BSD.txt")
    copy(ROOT / "LICENSES/THIRD_PARTY_NOTICES.md", output / "licenses/THIRD_PARTY_NOTICES.md")
    tree(ROOT / "tools/release-notices", output / "licenses")
    # The framework JAR already carries AOSP's NOTICE and Apache license.
    for relative, name in (("src/runtime/java/framework/org/kxml2/io/KXmlParser.java", "kxml2.txt"),
                           ("src/runtime/hle/libc/strings_errors.cpp", "bionic.txt"),
                           ("src/runtime/hle/libc/ctype_unicode.h", "unicode.txt")):
        source = (ROOT / relative).read_text()
        (output / "licenses" / name).write_text(source[:source.index("*/") + 2] + "\n")
    if windows:
        copy(ROOT / ".deps/llvm-mingw/LICENSE.TXT", output / "licenses/llvm-runtime/LICENSE.TXT")
    else:
        static_runtime_notices(build, output)
    dependency_sources = configured_sources(build)
    for component, files in NOTICES.items():
        fetched = dependency_sources.get(None, ROOT / ".deps/fetch") / (component + "-src")
        source_root = IN_TREE.get(component) or dependency_sources.get(component, fetched)
        for name in files:
            copy(source_root / name, output / "licenses" / component / name)
    for relative in ("src/bdf/bdflib.c", "src/pcf/pcfread.c", "src/base/fthash.c", "src/autofit/ft-hb-ft.c"):
        source = (dependency_sources.get("freetype", dependency_sources.get(None, ROOT / ".deps/fetch") / "freetype-src") / relative).read_text()
        notice = next(block for block in re.findall(r"/\*.*?\*/", source, re.S)
                      if "Copyright" in block and "Permission" in block)
        (output / "licenses/freetype" / (Path(relative).stem + ".txt")).write_text(notice + "\n")
    copy(ROOT / "src/runtime/hle/vulkan/shaders/LICENSE.gfxstream", output / "licenses/gfxstream/LICENSE")
    if angle:
        copy(angle / "LICENSE", output / "licenses/angle/LICENSE")
        index = json.loads((angle / "licenses/INDEX.json").read_text())
        for source, name in index.items():
            if source.startswith(ANGLE_NOTICES):
                copy(angle / "licenses" / name, output / "licenses/angle" / source)
    if windows:
        check_imports(output, readobj)
    scan(output, *identity(build))
    if (output / "layoutlib").is_dir():
        layoutlib_component(output, windows)
    files = {p.relative_to(output).as_posix(): {"bytes": p.stat().st_size, "sha256": hashlib.sha256(p.read_bytes()).hexdigest()}
             for p in sorted(output.rglob("*")) if p.is_file()}
    # Already-shipped ZIP and tarball updaters only move paths in a JSON array.
    # Keep the integrity records separately for signing and installer verification.
    manifest = {"files": list(files), "metadata": files}
    (output / "release-files.json").write_text(json.dumps(manifest, indent=2) + "\n")
    print(f"Release layout: {len(files) + 1} files, {sum(v['bytes'] for v in files.values()) / 1048576:.1f} MiB")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build", type=Path, required=True)
    parser.add_argument("--output", type=Path)
    parser.add_argument("--angle", type=Path, required=True,
                        help="installed ANGLE; 'none' leaves it out (a Linux layout for testing the launcher: games need it)")
    parser.add_argument("--strip", type=Path, required=True)
    parser.add_argument("--readobj", type=Path)
    args = parser.parse_args()
    output = args.output or ROOT / "dist" / ("Venture-win64" if os.name == "nt" else "Venture-linux64")
    angle = None if str(args.angle) == "none" else args.angle.resolve()
    if angle is None and cmake_target(args.build.resolve())[0] == "Windows":
        raise SystemExit("--angle none: Windows layouts always ship ANGLE")
    package(args.build.resolve(), output.resolve(), angle, args.strip, args.readobj)


if __name__ == "__main__":
    main()
