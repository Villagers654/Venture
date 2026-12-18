"""Build the CPU AV1 decoder statically into libavcodec, including its SIMD."""
import os
from pathlib import Path
import subprocess
import sys
import tarfile
import tempfile

from tools import bootstrap


def build(base: Path, lock: dict, env: dict, cross: bool) -> str:
    if not (base / 'dav1d').exists():
        bootstrap.download('dav1d', lock['dav1d'], base / 'dav1d')
    if not (base / 'meson').exists():
        # Meson's test fixtures contain symlinks and exceed Windows MAX_PATH.
        spec = lock['meson']
        if not (base / 'meson-archive').exists():
            bootstrap.download('meson', dict(spec, file='meson.tar.gz', strip=''), base / 'meson-archive')
        with tarfile.open(base / 'meson-archive/meson.tar.gz') as archive, tempfile.TemporaryDirectory(dir=base) as tmp:
            prefix = spec['strip'] + '/'
            modules = [member for member in archive if member.isfile() and
                       (member.name == prefix + 'meson.py' or member.name.startswith(prefix + 'mesonbuild/'))]
            archive.extractall(tmp, members=modules, filter='data')
            (Path(tmp) / spec['strip']).rename(base / 'meson')

    pkg_config = 'pkg-config'
    if os.name == 'nt':
        pkg_config = '../pkgconf.exe'
        if not (base / 'pkgconf.exe').exists():
            if not (base / 'pkgconf').exists():
                bootstrap.download('pkgconf', lock['windows_pkgconf'], base / 'pkgconf')
            build_pkgconf(base / 'pkgconf', base / 'llvm-mingw/bin', base, env)

    # Do not pick up any host libraries, especially in a cross build.
    prefix = base / 'dav1d-prefix'
    env.pop('PKG_CONFIG_PATH', None)
    env['PKG_CONFIG_LIBDIR'] = (prefix / 'lib/pkgconfig').as_posix()
    meson_env = dict(env, CC='clang', AR='llvm-ar')
    meson_env['PATH'] = os.pathsep.join((str(bootstrap.DEPS / 'ninja'), str(base / 'nasm'), env['PATH']))
    install_prefix = str(prefix)
    if cross and os.name == 'nt':
        # The target's absolute paths are POSIX. pkgconf relocates the
        # installed .pc file to the Windows staging directory.
        install_prefix = '/' + prefix.name
        meson_env['DESTDIR'] = str(base)
    if not (base / 'dav1d-build/build.ninja').exists():
        args = [sys.executable, 'meson/meson.py', 'setup', 'dav1d-build', 'dav1d',
                '--prefix=' + install_prefix, '--libdir=lib', '--default-library=static',
                '--buildtype=release', '--wrap-mode=nodownload', '-Denable_tests=false',
                '-Denable_tools=false', '-Denable_examples=false', '-Denable_docs=false']
        if cross:
            (base / 'dav1d-cross.ini').write_text(
                "[binaries]\n"
                "c = ['clang', '--target=aarch64-linux-gnu', '--sysroot=" + (base / 'sysroot').as_posix() +
                "']\nar = 'llvm-ar'\nstrip = 'llvm-strip'\n"
                "[built-in options]\nc_link_args = ['-fuse-ld=lld']\n"
                "[host_machine]\nsystem = 'linux'\ncpu_family = 'aarch64'\ncpu = 'aarch64'\nendian = 'little'\n"
                "[properties]\nneeds_exe_wrapper = true\n", encoding='utf-8')
            args += ['--cross-file', 'dav1d-cross.ini']
        subprocess.run(args, cwd=base, env=meson_env, check=True)
    subprocess.run(['ninja', '-C', 'dav1d-build', '-j4', 'install'], cwd=base, env=meson_env, check=True)
    return pkg_config


def build_pkgconf(pkgconf: Path, bin_dir: Path, staging: Path, env: dict) -> None:
    """Build a host pkgconf with no default search path. The caller sets PKG_CONFIG_LIBDIR."""
    (pkgconf / "libpkgconf" / "config.h").write_text(
        '#define PACKAGE_NAME "pkgconf"\n#define PACKAGE_VERSION "1.8.0"\n'
        '#define PACKAGE_BUGREPORT "https://todo.sr.ht/~kaniini/pkgconf"\n#define HAVE_STRNDUP 1\n'
        '#define SYSTEM_LIBDIR "/usr/lib"\n#define SYSTEM_INCLUDEDIR "/usr/include"\n'
        '#define PKG_DEFAULT_PATH ""\n#define PERSONALITY_PATH ""\n', encoding="utf-8", newline="\n")
    library = sorted(str(path) for path in (pkgconf / "libpkgconf").glob("*.c"))
    cli = [str(pkgconf / "cli" / name) for name in ("main.c", "getopt_long.c", "renderer-msvc.c")]
    subprocess.run([str(bin_dir / "clang.exe"), "-O2", "-static", "-w", "-DPKGCONFIG_IS_STATIC", "-DLIBPKGCONF_EXPORT",
                    "-I", str(pkgconf), "-I", str(pkgconf / "libpkgconf"), *library, *cli,
                    "-o", str(staging / "pkgconf.exe")], check=True, env=env)
