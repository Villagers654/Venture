#!/usr/bin/env python3
"""Fetch, authenticate and build the approved LGPL media dependency."""
from pathlib import Path
import difflib
import hashlib
import json
import os
import shlex
import shutil
import subprocess
import sys
import tarfile
import re
import argparse

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT))
from tools import bootstrap
from tools.ffmpeg import dav1d, vaapi

LOCK_FILE = Path(__file__).with_name('ffmpeg.lock.json')
LOCK_HASH = hashlib.sha256(LOCK_FILE.read_bytes()).hexdigest()
LOCK = json.loads(LOCK_FILE.read_text())
# The build's target: the host (win32-x64, linux-x64, linux-arm64), or
# linux-arm64 cross-built from Windows or x64 Linux with the pinned sysroot
# (tools/linux_arm64/sysroot.py, --target linux-arm64).
HOST_TARGET = 'win32-x64' if os.name == 'nt' else (
    'linux-arm64' if bootstrap.ARM64_LINUX else sys.platform + '-x64')
TARGET = HOST_TARGET
# Independent of the configure flags. Include the dependencies selected by
# FFmpeg, and continue to reject every protocol, muxer, encoder and filter.
APPROVED = {
    'DEMUXER': 'MOV MATROSKA MPEGTS MPEGPS AVI ASF OGG FLV IVF MP3 FLAC AAC AC3 EAC3 DTS DTSHD TRUEHD '
               'H264 HEVC AV1 OBU MPEGVIDEO DV',
    'DECODER': 'AAC AAC_LATM MP1FLOAT MP2FLOAT MP3FLOAT OPUS VORBIS AC3 EAC3 FLAC ALAC DCA TRUEHD WMAV1 WMAV2 '
               'WMV1 WMV2 MSMPEG4V3 FLV VP6 VP6F PRORES DNXHD DVVIDEO FFV1 HUFFYUV '
               'H264 HEVC VP8 VP9 AV1 LIBDAV1D MPEG1VIDEO MPEG2VIDEO MPEG4 H263 MJPEG VC1 WMV3 THEORA VP3',
    'PARSER': 'MPEGAUDIO AAC AAC_LATM OPUS VORBIS AC3 FLAC DCA MLP AV1 H264 HEVC VP8 VP9 MPEGVIDEO '
              'MPEG4VIDEO H263 MJPEG VC1',
    'BSF': 'VP9_SUPERFRAME_SPLIT AV1_FRAME_MERGE',
    'HWACCEL': 'H264_VULKAN HEVC_VULKAN VP9_VULKAN AV1_VULKAN '
               'H264_NVDEC HEVC_NVDEC AV1_NVDEC VP9_NVDEC VP8_NVDEC MPEG1_NVDEC MPEG2_NVDEC '
               'MPEG4_NVDEC MJPEG_NVDEC VC1_NVDEC WMV3_NVDEC',
}
COMPONENTS = {f'CONFIG_{name}_{kind}' for kind, names in APPROVED.items() for name in names.split()}
LINUX_COMPONENTS = {'CONFIG_' + codec + '_VAAPI_HWACCEL'
                    for codec in ('H264','HEVC','VP9','VP8','AV1','MPEG2','MPEG4','H263','MJPEG','VC1','WMV3')}
WINDOWS_COMPONENTS = {'CONFIG_'+codec+'_'+entry+'_HWACCEL'
                      for codec in ('H264','HEVC','VP9','AV1','MPEG2','VC1','WMV3')
                      for entry in ('D3D11VA','D3D11VA2')}


def configure_target(target):
    """Select the build target; module state the functions below read."""
    global TARGET, BASE, COMPONENTS, WINDOWS_TARGET
    TARGET = target
    WINDOWS_TARGET = target == 'win32-x64'
    COMPONENTS = BASE_COMPONENTS | (WINDOWS_COMPONENTS if WINDOWS_TARGET else LINUX_COMPONENTS)
    BASE = bootstrap.TOOLCHAINS / ('ffmpeg-' + target + '-' + LOCK_HASH)


def install_name():
    return 'install' if WINDOWS_TARGET else 'install-posix'


def link_name():
    """.deps/ffmpeg for the host's own build; a cross target gets its own name."""
    return 'ffmpeg' if TARGET == HOST_TARGET else 'ffmpeg-' + TARGET


def library_names():
    return {'bin/avutil-60.dll', 'bin/swresample-6.dll', 'bin/avcodec-62.dll', 'bin/avformat-62.dll', 'bin/swscale-9.dll'} if WINDOWS_TARGET else {
        'lib/libavutil.so.60', 'lib/libswresample.so.6', 'lib/libavcodec.so.62', 'lib/libavformat.so.62', 'lib/libswscale.so.9'}


BASE_COMPONENTS = set(COMPONENTS)
configure_target(HOST_TARGET)


def validate_cache(base):
    """Verify published bytes without invoking configure, make or a compiler."""
    install = base / install_name()
    manifest = json.loads((install / 'venture-ffmpeg.json').read_text())
    if (manifest.get('lock_sha256') != LOCK_HASH or
        manifest['recipe']['signature_fingerprint'] != LOCK['fingerprint'] or
        manifest['recipe']['sha256'] != LOCK['sha256'] or
        manifest['recipe']['version'] != LOCK['version'] or
        manifest['recipe'].get('dav1d') != LOCK['dav1d'] or
        manifest['recipe'].get('nv_codec_headers') != LOCK['nv_codec_headers'] or
        manifest['recipe']['flags'][:len(LOCK['flags'])] != LOCK['flags'] or
        (WINDOWS_TARGET and manifest['recipe']['flags'][len(LOCK['flags'])+1:len(LOCK['flags'])+1+len(LOCK['windows_flags'])] != LOCK['windows_flags']) or
        (not WINDOWS_TARGET and (manifest['recipe'].get('libva') != LOCK['libva'] or
                                 manifest['recipe']['flags'][-len(LOCK['linux_flags']):] != LOCK['linux_flags'])) or
        manifest['recipe'].get('video_decode_patch') != LOCK['video_decode_patch'] or
        manifest['source_patches'] != ['video-decode.patch'] or
        set(manifest['components']) != COMPONENTS):
        raise RuntimeError('FFmpeg cache recipe does not match the pinned lock')
    expected = dict(manifest['artifacts'])
    if set(expected) != library_names() or not manifest['headers']:
        raise RuntimeError('Incomplete FFmpeg cache manifest')
    if not WINDOWS_TARGET:
        expected['share/licenses/libva.txt'] = LOCK['libva']['license_sha256']
        expected['share/licenses/vaapi.c'] = LOCK['libva']['loader_sha256']
    expected.update(manifest['headers'])
    for name, digest in LOCK['nv_codec_headers']['headers_sha256'].items():
        expected['include/ffnvcodec/' + name] = digest
    expected['share/licenses/dav1d.txt'] = LOCK['dav1d']['license_sha256']
    expected['share/licenses/video-decode.patch'] = LOCK['video_decode_patch']['patch_sha256']
    expected['share/licenses/nv-codec-headers.txt'] = LOCK['nv_codec_headers']['license_sha256']
    for name, digest in expected.items():
        path = install / name
        if not path.resolve().is_relative_to(install.resolve()) or hashlib.sha256(path.read_bytes()).hexdigest() != digest:
            raise RuntimeError('FFmpeg cache file changed: ' + name)
    for name, digest in [('archive/' + LOCK['url'].rsplit('/', 1)[-1], LOCK['sha256']),
                         ('signature/release.asc', LOCK['signature_sha256']),
                         ('key/release-key.asc', LOCK['key_sha256'])]:
        if hashlib.sha256((base / name).read_bytes()).hexdigest() != digest:
            raise RuntimeError('FFmpeg authenticated input changed: ' + name)
    return install


def provision(rebuild=False):
    """One serialized build per lock; each worktree gets only a junction."""
    bootstrap.TOOLCHAINS.mkdir(parents=True, exist_ok=True)
    with bootstrap.cache_lock(BASE.with_suffix('.lock')):
        manifest = BASE / install_name() / 'venture-ffmpeg.json'
        if rebuild or not manifest.exists():
            print('[ffmpeg] building shared pinned dependency', flush=True)
            build_dependency()
        try:
            validate_cache(BASE)
        except (OSError, ValueError, KeyError, RuntimeError) as error:
            raise RuntimeError('Invalid FFmpeg cache; run python tools/bootstrap.py --ffmpeg: ' + str(error)) from error
        link = bootstrap.DEPS / link_name()
        bootstrap.DEPS.mkdir(parents=True, exist_ok=True)
        if os.path.lexists(link):
            if link.is_symlink() or link.is_junction():
                if link.resolve() == BASE.resolve():
                    print('[ffmpeg] reused verified shared cache', flush=True)
                    return link
                if link.is_symlink():
                    link.unlink()
                else:
                    os.rmdir(link)  # Remove the junction itself, never its target.
            else:
                # Old local builds can contain acceptance evidence. Preserve all
                # bytes; never migrate them into the shared dependency cache.
                saved = link.with_name('ffmpeg-local-before-shared')
                if saved.exists() or link.resolve() != bootstrap.DEPS.resolve() / 'ffmpeg':
                    raise RuntimeError('Refusing to replace an unexpected local FFmpeg directory')
                link.rename(saved)
                print('[ffmpeg] preserved previous local directory', flush=True)
        bootstrap.junction(link, BASE)
        print('[ffmpeg] linked verified shared cache', flush=True)
        return link


def shell_path(path):
    value = str(Path(path).absolute()).replace('\\', '/')
    return '/' + value[0].lower() + value[2:] if os.name == 'nt' else value


def fetch_file(name, url, sha, filename):
    dest = BASE / name
    if not dest.exists():
        bootstrap.download(name, dict(url=url, sha256=sha, file=filename), dest)
    result = dest / filename
    if hashlib.sha256(result.read_bytes()).hexdigest() != sha:
        raise RuntimeError(f'{name}: cached SHA-256 mismatch')
    return result


def verify_source(archive, source):
    expected = {}
    with tarfile.open(archive) as bundle:
        for member in bundle.getmembers():
            if not member.isfile():
                continue
            relative = Path(member.name).relative_to(LOCK['strip'])
            target = source / relative
            if target.is_symlink() or target.is_junction() or not target.resolve().is_relative_to(source.resolve()):
                raise RuntimeError('Linked or escaping FFmpeg source file')
            digest = hashlib.sha256(bundle.extractfile(member).read()).hexdigest()
            with target.open('rb') as stream:
                if hashlib.file_digest(stream, 'sha256').hexdigest() != digest:
                    raise RuntimeError('Pinned FFmpeg source changed: '+relative.as_posix())
            expected[relative.as_posix()] = digest
    actual = set()
    pending = [source]
    while pending:
        directory = pending.pop()
        if directory.is_symlink() or directory.is_junction():
            raise RuntimeError('Linked FFmpeg source directory')
        for entry in directory.iterdir():
            if entry.is_dir():
                pending.append(entry)
            else:
                actual.add(entry.relative_to(source).as_posix())
    if actual != set(expected):
        raise RuntimeError('Unexpected files in pinned FFmpeg source tree')
    return hashlib.sha256(json.dumps(expected, sort_keys=True).encode()).hexdigest()


def git_bash():
    """Git for Windows' bash. A bare 'bash' can resolve to System32's WSL launcher (Windows searches System32
    before PATH), which has no distribution on CI runners."""
    git = shutil.which('git')
    if git:
        for root in list(Path(git).resolve().parents)[:3]:
            if (root/'usr/bin/bash.exe').exists():
                return root/'usr/bin/bash.exe'
    found = shutil.which('bash')
    if found and 'system32' not in found.lower():
        return Path(found)
    raise RuntimeError('FFmpeg needs Git for Windows bash')


# Keep the authenticated tree pristine. Both adjustments are specific to
# the pinned decoder, and are shipped together as a reproducible diff.
DECODE_UNITS = ('libavcodec/av1dec.c', 'libavutil/hwcontext_vulkan.c')


def decode_patch(source, build):
    changes = []
    pin = LOCK['video_decode_patch']
    for name in DECODE_UNITS:
        original = (source / name).read_text(encoding='utf-8')
        if name == 'libavcodec/av1dec.c':
            # FFmpeg 8.1.4 reuses an undersized AV1 session on a sequence
            # change. See FFmpeg 51538457af0 and PR 24980.
            addition = Path(__file__).with_name('av1_reconfigure.inc').read_text(encoding='utf-8')
            header = '        case AV1_OBU_SEQUENCE_HEADER:\n'
            modified = original.replace(header, header + addition)
        else:
            # VUID-VkImageCreateInfo-pNext-06811: decoder allocations have
            # narrower capabilities than the same formats used for filtering.
            addition = Path(__file__).with_name('vulkan_decode.inc').read_text(encoding='utf-8')
            header = '    /* Defaults */\n    if (!hwctx->nb_layers)'
            modified = original.replace(header, addition.rstrip() + '\n\n' + header)
            modified = modified.replace('if (!is_lone_dpb && !drm_mod_with_video)',
                                        'if (!decode_target && !is_lone_dpb && !drm_mod_with_video)')
        if hashlib.sha256(modified.encode()).hexdigest() != pin['source_sha256'][name]:
            raise RuntimeError(f'Unexpected patched FFmpeg source: {name}')
        changes.extend(difflib.unified_diff(original.splitlines(True), modified.splitlines(True),
                                            'a/' + name, 'b/' + name))
        overlay = build / name
        overlay.parent.mkdir(exist_ok=True)
        if not overlay.exists() or overlay.read_bytes() != modified.encode():
            overlay.write_bytes(modified.encode())
    patch = ''.join(changes).encode()
    if hashlib.sha256(patch).hexdigest() != pin['patch_sha256']:
        raise RuntimeError('Unexpected FFmpeg decode patch')
    return patch


def verify_decode_objects(build):
    # If VPATH picked the upstream source, the binary still links but
    # reintroduces unsafe hardware surface reuse.
    for name in DECODE_UNITS:
        unit = build / name
        deps = unit.with_suffix('.d')
        inputs = deps.read_text(encoding='utf-8').replace('\\\n', ' ').split()
        if [(build / path).resolve() for path in inputs if Path(path).name == unit.name] != [unit.resolve()]:
            raise RuntimeError(f'FFmpeg did not compile patched {name}')


def build_dependency():
    BASE.mkdir(parents=True, exist_ok=True)
    # Use the existing downloader inside the shared toolchain cache.
    # Reuse the already authenticated archive rather than refetching it.
    previous_cache = bootstrap.DOWNLOAD_CACHE
    bootstrap.DOWNLOAD_CACHE = BASE / 'downloads'
    bootstrap.DOWNLOAD_CACHE.mkdir(exist_ok=True)
    filename = LOCK['url'].rsplit('/', 1)[-1]
    previous = previous_cache / filename
    cached = bootstrap.DOWNLOAD_CACHE / filename
    if not cached.exists() and previous.exists():
        if hashlib.sha256(previous.read_bytes()).hexdigest() != LOCK['sha256']:
            raise RuntimeError('Previous FFmpeg archive cache changed')
        shutil.copy2(previous, cached)
    archive = fetch_file('archive', LOCK['url'], LOCK['sha256'], filename)
    if not cached.exists():
        shutil.copy2(archive, cached)
    source = BASE / 'source'
    if not source.exists():
        bootstrap.download('ffmpeg', LOCK, source)
    if hashlib.sha256(archive.read_bytes()).hexdigest() != LOCK['sha256']:
        raise RuntimeError('FFmpeg archive SHA-256 mismatch')
    signature = fetch_file('signature', LOCK['url']+'.asc', LOCK['signature_sha256'], 'release.asc')
    key = fetch_file('key', LOCK['key_url'], LOCK['key_sha256'], 'release-key.asc')
    gpg, gpgv = shutil.which('gpg'), shutil.which('gpgv')
    if not gpg or not gpgv:
        raise RuntimeError('GnuPG (gpg and gpgv) is required to verify the pinned FFmpeg release')
    keyring = BASE / 'keyring'; keyring.mkdir(exist_ok=True)
    # Git's GnuPG (MSYS) expects POSIX paths; native Windows GnuPG (e.g. Gpg4win) expects native paths.
    msys_gpg = os.name == 'nt' and (Path(gpg).resolve().parent / 'msys-2.0.dll').exists()
    msys_gpgv = os.name == 'nt' and (Path(gpgv).resolve().parent / 'msys-2.0.dll').exists()
    gp_gpg = lambda p: shell_path(p) if msys_gpg else str(p)
    gp_gpgv = lambda p: shell_path(p) if msys_gpgv else str(p)
    # gpgv verifies against only the hash-pinned public key. No user keyring,
    # trust database or gpg-agent/socket is needed in the long hash-keyed path.
    public_keyring = keyring / 'release.gpg'
    subprocess.run([gpg, '--batch', '--yes', '--dearmor', '--output', gp_gpg(public_keyring), gp_gpg(key)],
                   check=True, capture_output=True)
    verified = subprocess.run([gpgv, '--homedir', gp_gpgv(keyring), '--keyring', gp_gpgv(public_keyring),
                               '--status-fd', '1', gp_gpgv(signature), gp_gpgv(archive)],
                              check=True, capture_output=True, text=True)
    if '[GNUPG:] VALIDSIG '+LOCK['fingerprint']+' ' not in verified.stdout:
        raise RuntimeError('FFmpeg signature fingerprint mismatch')
    source_tree_hash = verify_source(archive, source)
    # Vulkan Video hwaccels compile against the same pinned Vulkan-Headers the
    # runtime fetches; FFmpeg loads the Vulkan loader itself at run time.
    # Only include/ is extracted, without the archive's long top directory:
    # the full tree exceeds MAX_PATH under the hash-keyed cache directory.
    headers_spec = LOCK['vulkan_headers']
    headers_archive = fetch_file('vulkan-headers-archive', headers_spec['url'], headers_spec['sha256'],
                                 'vulkan-headers.tar.gz')
    vulkan_headers = BASE / 'vulkan-headers'
    if not vulkan_headers.exists():
        staging = BASE / 'vulkan-headers.staging'
        shutil.rmtree(staging, ignore_errors=True)
        prefix = headers_spec['strip'] + '/include/'
        with tarfile.open(headers_archive) as bundle:
            members = []
            for member in bundle.getmembers():
                if member.name.startswith(prefix) and (member.isfile() or member.isdir()):
                    member.name = 'include/' + member.name[len(prefix):]
                    members.append(member)
            bundle.extractall(staging, members=members, filter='data')
        staging.rename(vulkan_headers)
    if not (vulkan_headers / 'include/vulkan/vulkan.h').exists():
        raise RuntimeError('Pinned Vulkan-Headers are incomplete')
    build =BASE / ('build-windows' if WINDOWS_TARGET else 'build-posix'); build.mkdir(exist_ok=True)
    source_link = build / 'src'
    if not source_link.exists():
        bootstrap.junction(source_link, source)
    if source_link.resolve() != source.resolve():
        raise RuntimeError('FFmpeg source junction points outside the pinned source')
    install = BASE / install_name()
    # Native mingw32-make needs Windows/relative paths, not MSYS /c/... paths.
    native_path = lambda p: str(Path(p).absolute()).replace('\\', '/')
    # Configure embeds these arguments in each DLL. Relative paths preserve
    # reproducibility without publishing a developer's workspace identity.
    flags = list(LOCK['flags']) + ['--prefix=../'+install.name]
    env = dict(os.environ)
    make_flags = []
    if TARGET != HOST_TARGET:
        # linux-arm64 cross build: clang for aarch64-linux-gnu against the pinned
        # sysroot, linked by lld; the sysroot is reached through a junction so the
        # configuration embedded in the libraries holds no workspace path.
        sysroot = ROOT / '.deps/linux-arm64-sysroot'
        if not (sysroot / '.venture-sysroot.ok').exists():
            raise RuntimeError('Missing the Linux arm64 sysroot: run py -3 tools/linux_arm64/sysroot.py')
        sysroot_link = BASE / 'sysroot'
        if not sysroot_link.exists():
            bootstrap.junction(sysroot_link, sysroot.resolve())
        if sysroot_link.resolve() != sysroot.resolve():
            raise RuntimeError('FFmpeg sysroot junction differs from the pinned sysroot')
        target_flags = '--target=aarch64-linux-gnu --sysroot=../sysroot'
        flags += ['--target-os=linux', '--arch=aarch64', '--enable-cross-compile',
                  '--extra-cflags='+target_flags, '--extra-ldflags='+target_flags+' -fuse-ld=lld']
    if os.name == 'nt':
        if WINDOWS_TARGET:
            # Keep FFmpeg's runtime-dispatched SIMD for software decode and
            # pixel conversion. NASM is a build tool only.
            nasm = BASE / 'nasm'
            spec = LOCK['windows_nasm']
            if not nasm.exists():
                bootstrap.download('nasm', spec, nasm)
            if hashlib.sha256((nasm / 'nasm.exe').read_bytes()).hexdigest() != spec['exe_sha256']:
                raise RuntimeError('Pinned NASM executable changed')
            flags += LOCK['windows_flags']
        tools = ROOT / '.deps/llvm-mingw/bin'
        compiler_link = BASE / 'llvm-mingw'
        if not compiler_link.exists():
            bootstrap.junction(compiler_link, tools.parent.resolve())
        if compiler_link.resolve() != tools.parent.resolve():
            raise RuntimeError('FFmpeg compiler junction differs from the pinned toolchain')
        if WINDOWS_TARGET:
            flags += ['--target-os=mingw32', '--arch=x86_64', '--enable-cross-compile']
        tool_flags = [('cc','clang'), ('cxx','clang++'), ('ld','clang'), ('host-cc','clang'), ('ar','llvm-ar'),
                      ('nm','llvm-nm'), ('ranlib','llvm-ranlib'), ('strip','llvm-strip')]
        if WINDOWS_TARGET:
            tool_flags.insert(4, ('windres', 'llvm-windres'))
        for flag, tool in tool_flags:
            flags += ['--'+flag+'=../llvm-mingw/bin/'+tool+'.exe']
        bash = git_bash()
        shell = bash.parent
        env['PATH'] = str(tools)+os.pathsep+str(shell)+os.pathsep+env['PATH']
        import ctypes
        buffer = ctypes.create_unicode_buffer(32768)
        if not ctypes.windll.kernel32.GetShortPathNameW(str(shell/'sh.exe'), buffer, len(buffer)):
            raise RuntimeError('Cannot resolve the configure shell for GNU Make')
        # The codec object list exceeds the Windows shell's 8191 character
        # limit, including on Linux cross builds. Make can write the linker
        # arguments directly instead of using a long shell echo. Only write
        # when LINK is called (not when Make exports its variables).
        make_flags = ['SHELL='+buffer.value.replace('\\', '/'), 'RESPONSE_FILES=no',
                      'LINK=$(if $(1),$(file >$@.objs,$(1))$(LD) @$@.objs)']
        if WINDOWS_TARGET:
            # The DLL export command takes the same list.
            make_flags += ['SLIB_CREATE_DEF_CMD=$$(file >$$@.exports.sh,'
                           'EXTERN_PREFIX="$(EXTERN_PREFIX)" AR="$(AR_CMD)" NM="$(NM_CMD)" '
                           'sh $(SRC_PATH)/compat/windows/makedef $(SUBDIR)lib$(NAME).ver '
                           '$(OBJS) > $$(@:$(SLIBSUF)=.def))sh $$@.exports.sh']
        make = str(tools/'mingw32-make.exe')
    else:
        flags += ['--cc=clang', '--cxx=clang++', '--host-cc=clang']
        make = 'make'
        bash = 'bash'
    flags += ['--pkg-config=' + dav1d.build(BASE, LOCK, env, TARGET != HOST_TARGET)]
    # The headers supply the dynamic driver loader. No CUDA SDK or driver is
    # needed to build or start Venture, including on non-NVIDIA hosts.
    nv_headers = BASE / 'nv-codec-headers'
    if not nv_headers.exists():
        bootstrap.download('nv-codec-headers', LOCK['nv_codec_headers'], nv_headers)
    # libavcodec and Venture both load driver entry points dynamically.
    # Publish the same verified ABI declarations for both builds.
    nv_include = nv_headers / 'include/ffnvcodec'
    for name, digest in LOCK['nv_codec_headers']['headers_sha256'].items():
        if hashlib.sha256((nv_include / name).read_bytes()).hexdigest() != digest:
            raise RuntimeError('Pinned nv-codec-headers file changed: ' + name)
    pc_dir = nv_headers / 'lib/pkgconfig'
    pc_dir.mkdir(parents=True, exist_ok=True)
    pc = (nv_headers / 'ffnvcodec.pc.in').read_text()
    (pc_dir / 'ffnvcodec.pc').write_text(pc.replace('@@PREFIX@@', '${pcfiledir}/../..'))
    env['PKG_CONFIG_LIBDIR'] += os.pathsep + pc_dir.as_posix()
    if not WINDOWS_TARGET:
        vaapi.build(BASE, LOCK['libva'], env, target_flags.split() if TARGET != HOST_TARGET else [])
        flags += LOCK['linux_flags']
    recipe = dict(version=LOCK['version'], sha256=LOCK['sha256'], flags=flags, dav1d=LOCK['dav1d'],
                  video_decode_patch=LOCK['video_decode_patch'],
                  nv_codec_headers=LOCK['nv_codec_headers'], signature_fingerprint=LOCK['fingerprint'])
    if not WINDOWS_TARGET:
        recipe['libva'] = LOCK['libva']
    marker = build / 'venture-build-recipe.json'
    if marker.exists() and json.loads(marker.read_text())!=recipe:
        raise RuntimeError('FFmpeg recipe changed; use a fresh owned build directory')
    command = ' '.join(shlex.quote(x) for x in ['src/configure', *flags])
    if not (build/'config.h').exists():
        subprocess.run([str(bash), '-c', command], cwd=build, env=env, check=True)
        marker.write_text(json.dumps(recipe, indent=2)+'\n')
    patch = decode_patch(source, build)
    # Make resolves the local sources before VPATH. Their quoted includes
    # still need the original sibling headers.
    for unit in map(Path, DECODE_UNITS):
        make_flags.append(f'--eval={unit.with_suffix(".o").as_posix()}: CFLAGS += -iquote src/{unit.parent}')
    subprocess.run([make, *make_flags, '-j4'], cwd=build, env=env, check=True)
    verify_decode_objects(build)
    subprocess.run([make, *make_flags, 'install'], cwd=build, env=env, check=True)
    (install / 'include/ffnvcodec').mkdir(exist_ok=True, parents=True)
    for name in LOCK['nv_codec_headers']['headers_sha256']:
        shutil.copyfile(nv_include / name, install / 'include/ffnvcodec' / name)
    (install / 'share/licenses').mkdir(exist_ok=True, parents=True)
    (install / 'share/licenses/video-decode.patch').write_bytes(patch)
    shutil.copyfile(BASE / 'dav1d/COPYING', install / 'share/licenses/dav1d.txt')
    if not WINDOWS_TARGET:
        vaapi.install(BASE, install)
    shutil.copyfile(ROOT / 'LICENSES/nv-codec-headers.txt', install / 'share/licenses/nv-codec-headers.txt')
    config = (build/'config.h').read_text()
    if TARGET.endswith('-x64') and '#define HAVE_X86ASM 1' not in config:
        raise RuntimeError('Missing x86 assembly in FFmpeg (NASM required)')
    for name in ['GPL', 'NONFREE', 'VERSION3']:
        if '#define CONFIG_'+name+' 0' not in config:
            raise RuntimeError('Unapproved FFmpeg license configuration: '+name)
    if '#define FFMPEG_LICENSE "LGPL version 2.1 or later"' not in config:
        raise RuntimeError('Unexpected generated FFmpeg license')
    components = (build/'config_components.h').read_text().splitlines()
    enabled = [line.split()[1] for line in components if line.endswith(' 1')]
    restricted = [name for name in enabled if name.endswith(('_DECODER','_DEMUXER','_PARSER',
                  '_ENCODER','_MUXER','_PROTOCOL','_BSF','_FILTER','_HWACCEL'))]
    if set(restricted) != COMPONENTS:
        raise RuntimeError('Unapproved FFmpeg components: '+repr(restricted))
    names = sorted(library_names())
    artifacts = {name:hashlib.sha256((install/name).read_bytes()).hexdigest() for name in names}
    imports = {}
    if WINDOWS_TARGET:
        for name in names:
            report = subprocess.check_output([str(tools/'llvm-readobj.exe'), '--coff-imports',
                str(install/name)], text=True)
            dependencies = re.findall(r'^  Name: (.+)$', report, re.MULTILINE)
            allowed = {'avutil-60.dll','swresample-6.dll','avcodec-62.dll','avformat-62.dll','kernel32.dll','bcrypt.dll'}
            if any(d.lower() not in allowed and not d.lower().startswith('api-ms-win-crt-') for d in dependencies):
                raise RuntimeError('Unexpected FFmpeg DLL dependency: '+name+' imports '+repr(dependencies))
            imports[name] = dependencies
    headers = {p.relative_to(install).as_posix(): hashlib.sha256(p.read_bytes()).hexdigest()
               for p in (install/'include').rglob('*.h')}
    published = install/'venture-ffmpeg.json'
    pending = published.with_suffix('.json.pending')
    pending.write_text(json.dumps(dict(lock_sha256=LOCK_HASH,
        recipe=recipe, components=restricted, headers=headers,
        artifacts=artifacts, imports=imports, source_url=LOCK['url'],
        source_tree_sha256=source_tree_hash, source_patches=['video-decode.patch']), indent=2)+'\n')
    pending.replace(published)
    print('Verified LGPL FFmpeg build:', install, flush=True)


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    action = parser.add_mutually_exclusive_group()
    action.add_argument('--rebuild', action='store_true')
    action.add_argument('--cached-install', action='store_true',
                        help='print the verified install path if available, without building or changing links')
    parser.add_argument('--target', choices=sorted({HOST_TARGET, 'linux-arm64'}), default=HOST_TARGET,
                        help='build target (default: the host); linux-arm64 cross-builds with the pinned sysroot')
    arguments = parser.parse_args()
    configure_target(arguments.target)
    if arguments.cached_install:
        if (BASE / install_name() / 'venture-ffmpeg.json').is_file():
            print(validate_cache(BASE).as_posix())
    else:
        provision(arguments.rebuild)
