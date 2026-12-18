"""Build the Linux VA-API and DRM dispatch code, without linking host drivers."""
from pathlib import Path
import hashlib
import os
import shutil
import subprocess


def build(base, spec, env, target_flags):
    from tools import bootstrap
    tree = base / 'libva'
    if not tree.exists():
        bootstrap.download('libva', spec, tree)
    major, minor, micro = spec['version'].split('.')
    version = (tree / 'va/va_version.h.in').read_text(encoding='utf-8')
    for name, value in (('MAJOR_', major), ('MINOR_', minor), ('MICRO_', micro), ('', spec['version'])):
        version = version.replace(f'@VA_API_{name}VERSION@', value)
    include = tree / 'include/va'
    include.mkdir(exist_ok=True, parents=True)
    for header in (tree / 'va').glob('*.h'):
        shutil.copyfile(header, include / header.name)
    shutil.copyfile(tree / 'va/drm/va_drm.h', include / 'va_drm.h')
    (include / 'va_version.h').write_text(version, encoding='utf-8')
    loader = Path(__file__).with_name('vaapi.c')
    if hashlib.sha256(loader.read_bytes()).hexdigest() != spec['loader_sha256']:
        raise RuntimeError('VA-API loader does not match the FFmpeg recipe')
    # libdrm-dev headers are part of the Linux build baseline and cross sysroot.
    drm = '../sysroot/usr/include/libdrm' if target_flags else '/usr/include/libdrm'
    cflags = ['-I../libva/include', '-I' + drm]
    subprocess.run(['clang', *target_flags, '-O2', '-fPIC', '-fvisibility=hidden', *cflags, '-c',
                    str(loader), '-o', 'vaapi.o'], cwd=tree, env=env, check=True)
    subprocess.run(['llvm-ar', 'rcs', 'libventure_va.a', 'vaapi.o'], cwd=tree, env=env, check=True)
    # FFmpeg probes all three interfaces separately. Use this same private
    # archive for each one and leave pkg-config's search isolated from the host.
    pc_dir = tree / 'pkgconfig'
    pc_dir.mkdir(exist_ok=True)
    for name in ('libva', 'libva-drm', 'libdrm'):
        (pc_dir / (name + '.pc')).write_text(
            f'Name: {name}\nDescription: optional {name} dispatch\nVersion: {spec["version"]}\n'
            f'Cflags: {" ".join(cflags)}\nLibs: -L../libva -lventure_va -ldl\n', encoding='utf-8')
    env['PKG_CONFIG_LIBDIR'] += os.pathsep + pc_dir.as_posix()


def install(base, prefix):
    shutil.copytree(base / 'libva/include/va', prefix / 'include/va', dirs_exist_ok=True)
    notices = prefix / 'share/licenses'
    shutil.copyfile(Path(__file__).resolve().parents[2] / 'LICENSES/libva.txt', notices / 'libva.txt')
    shutil.copyfile(Path(__file__).with_name('vaapi.c'), notices / 'vaapi.c')
