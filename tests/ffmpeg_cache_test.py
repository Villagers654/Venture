"""Shared provisioning and cleanup must never rebuild a valid cache or follow links."""
import hashlib
import json
import os
from pathlib import Path
import sys
import tempfile
import subprocess
import shutil
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from tools import bootstrap
from tools.ffmpeg import build_ffmpeg as ffmpeg
from tools.remove_worktree import remove_tree


class CacheTest(unittest.TestCase):
    def test_compiler_uses_patched_decoders(self):
        with tempfile.TemporaryDirectory() as tmp:
            build = Path(tmp)
            for unit in map(Path, ffmpeg.DECODE_UNITS):
                deps = (build / unit).with_suffix('.d')
                deps.parent.mkdir(exist_ok=True)
                deps.write_text(f'{unit.stem}.o: {unit.as_posix()} \\\n  src/config.h\n')
            ffmpeg.verify_decode_objects(build)
            for unit in map(Path, ffmpeg.DECODE_UNITS):
                deps = (build / unit).with_suffix('.d')
                text = deps.read_text()
                deps.write_text(text.replace(': ', ': src/'))
                with self.assertRaisesRegex(RuntimeError, unit.name):
                    ffmpeg.verify_decode_objects(build)
                deps.write_text(text)

    def test_cache_corruption_is_not_accepted(self):
        with tempfile.TemporaryDirectory() as tmp:
            base = Path(tmp)
            install = base / ('install' if os.name == 'nt' else 'install-posix')
            install.mkdir()
            names = ['bin/avutil-60.dll', 'bin/swresample-6.dll', 'bin/avcodec-62.dll', 'bin/avformat-62.dll', 'bin/swscale-9.dll'] if os.name == 'nt' else [
                'lib/libavutil.so.60', 'lib/libswresample.so.6', 'lib/libavcodec.so.62', 'lib/libavformat.so.62', 'lib/libswscale.so.9']
            hashes = {}
            for name in names + ['include/libavcodec/avcodec.h']:
                path = install / name
                path.parent.mkdir(parents=True, exist_ok=True)
                path.write_bytes(b'fixture')
                hashes[name] = hashlib.sha256(path.read_bytes()).hexdigest()
            manifest = dict(lock_sha256=ffmpeg.LOCK_HASH, source_patches=['video-decode.patch'], recipe=dict(sha256=ffmpeg.LOCK['sha256'],
                video_decode_patch=ffmpeg.LOCK['video_decode_patch'],
                version=ffmpeg.LOCK['version'], flags=ffmpeg.LOCK['flags']+['--prefix=../install']+(ffmpeg.LOCK['windows_flags'] if os.name=='nt' else ffmpeg.LOCK['linux_flags']),
                dav1d=ffmpeg.LOCK['dav1d'], nv_codec_headers=ffmpeg.LOCK['nv_codec_headers'],
                signature_fingerprint=ffmpeg.LOCK['fingerprint']), components=sorted(ffmpeg.COMPONENTS),
                artifacts={n: hashes[n] for n in names}, headers={'include/libavcodec/avcodec.h': hashes['include/libavcodec/avcodec.h']})
            if os.name != 'nt':
                manifest['recipe']['libva'] = ffmpeg.LOCK['libva']
            (install / 'venture-ffmpeg.json').write_text(json.dumps(manifest))
            (install / names[0]).write_bytes(b'corrupt')
            with self.assertRaisesRegex(RuntimeError, 'cache file changed'):
                ffmpeg.validate_cache(base)


if __name__ == '__main__':
    unittest.main()
