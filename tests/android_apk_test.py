"""The Venture APK's packaging helpers (tools/android): the launcher icon drawn
from the logo's SVG, the version code, and check_apk's device-free checks on
synthetic APKs (missing entries, compressed or misaligned native libraries, no
signature block). The real APK is built by the android-arm64 preset and checked
by the same script in CI."""
from pathlib import Path
import hashlib
import ssl
import shutil
import subprocess
import struct
import sys
import tempfile
import re
import unittest
from unittest.mock import Mock, patch
import xml.etree.ElementTree as ET
import zipfile
import zlib

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / 'tools' / 'android'))
sys.path.insert(0, str(ROOT))
import build_apk  # noqa: E402
import check_apk  # noqa: E402
import platform_exports  # noqa: E402
import headset_installer  # noqa: E402
import headset_sweep  # noqa: E402
import headset_play_test  # noqa: E402


class HeadsetInstallerTest(unittest.TestCase):
    def test_installed_identity_is_bound_to_the_verified_store_package(self):
        matches = headset_installer.matches_store_package
        base = "example.game"
        test = base + ".venturetest"
        self.assertTrue(matches(base, base, base, False))
        self.assertTrue(matches(test, base, base, True))
        for package, original, network, isolated in (
                (test, base, base, False), (base, base, base, True), (test, base, test, True),
                (base, base, None, False), ("other.game", base, base, False),
                ("example.game;echo", "example.game;echo", "example.game;echo", False)):
            self.assertFalse(matches(package, original, network, isolated))

    def test_only_confirm_ventures_one_active_install(self):
        active = """Active install sessions:
  Session 42:
    mOriginalInstallerPackageName=org.venture_emu.venture installerPackageName=org.venture_emu.venture
    appPackageName=example.g
  ame other=true
    mCommitted=true mDestroyed=false
"""
        history = "Finalized install sessions:\nHistorical install sessions:\n" + active
        self.assertTrue(headset_installer.active_session(active.replace("Session ", "Active Session "), "example.game"))
        for dump, expected in [(active + history, True), (history, False), (active + active, False),
                               (active.replace("mCommitted=true", "mCommitted=false"), False),
                               (active.replace("org.venture_emu.venture", "another.app"), False),
                               (active.replace("example.g", "wrong.g") + history, False)]:
            self.assertEqual(headset_installer.active_session(dump, "example.game"), expected)
        self.assertFalse(headset_installer.active_session(active, "example.g"))

    def test_only_confirm_system_install(self):
        node = ('<node package="com.android.packageinstaller" resource-id="android:id/button1" text="Install" '
                'clickable="true" enabled="true" bounds="[20,10][40,30]"/>')
        self.assertEqual(headset_installer.install_button(node), (30, 20))
        self.assertEqual(headset_installer.install_button(node.replace("android:id", "com.android.packageinstaller:id")),
                         (30, 20))
        for xml in (node.replace("Install", "Update"), node.replace("true", "false"),
                    node.replace("android.packageinstaller", "example.game"), node.replace("button1", "button2"),
                    "<hierarchy>" + node * 2 + "</hierarchy>"):
            self.assertIsNone(headset_installer.install_button(xml))

    @patch.dict("os.environ", VENTURE_HEADSET_TEMPORARY_INSTALL_PERMISSION="1")
    def test_venture_install_permission_scoped_even_on_failure(self):
        shell = Mock(side_effect=["No operations.\nDefault mode: default", "", "REQUEST_INSTALL_PACKAGES: allow",
                                  "", "REQUEST_INSTALL_PACKAGES: default; time=0"])
        with self.assertRaisesRegex(ValueError, "interrupt"):
            with headset_installer.install_permission(shell):
                raise ValueError("interrupt")
        self.assertIn("REQUEST_INSTALL_PACKAGES default", shell.call_args_list[3].args[0])
        for mode in ("deny", "ignore", "unknown"):
            shell = Mock(return_value="REQUEST_INSTALL_PACKAGES: " + mode)
            with self.assertRaises(SystemExit), headset_installer.install_permission(shell):
                self.fail("Must preserve an explicit denial")
            self.assertEqual(shell.call_count, 1)

    def test_fatal_java_cause_only_reports_class(self):
        log = ("E/AndroidRuntime(55): Caused by: java.lang.RuntimeException: user data\n"
               "E/AndroidRuntime(55): Caused by: android.content.res.Resources$NotFoundException: private path")
        self.assertEqual(headset_sweep.android_exception_class(log), "android.content.res.Resources$NotFoundException")
        self.assertEqual(headset_sweep.android_exception_class("unknown"), "Android exception")

    def test_relaunch_matches_game_command_and_parent(self):
        owns = headset_installer.own_game_process
        for parent, name, allowed in (("zygote64", "example.game", True),
                                      ("zygote", "example.game", True),
                                      ("zygote64", "example.game:service", False),
                                      ("zygote64", "example.game --other", False),
                                      ("other", "example.game", False)):
            listing = f"PID PPID ARGS\n  12 1 {parent}\n  29 12 {name}\n"
            self.assertEqual(owns(listing, "29", "example.game"), allowed)
            self.assertFalse(owns(listing, "30", "example.game"))

    def test_cleanup_is_scoped_to_exact_apk_and_installer(self):
        owner = "package:example.game  installer=org.venture_emu.venture"
        path = "package:/data/app/~~abc=/example.game-AbC==/base.apk"
        for installer, digest, expected in [(owner, "abcd", True), (owner, "abce", False),
                                             (owner + ".other", "abcd", False)]:
            shell = Mock(side_effect=[installer, path, digest + "  /file"])
            self.assertEqual(headset_installer.installed_by_play(shell, "example.game", "abcd"), expected)


class HeadsetSweepTest(unittest.TestCase):
    def test_fixed_pose_checks_each_released_eye_and_frame(self):
        samples = []
        for frame in range(1, 13):
            left = (10, 20, 30)[(frame - 1) % 3]
            right = (10, 30, 20)[(frame - 1) % 3]
            samples += [f"Test eye pixel frame={frame} eye=0 rgba={left},{frame + 10},51,255",
                        f"Test eye pixel frame={frame} eye=1 rgba={right},{frame + 10},204,255"]
        log = "\n".join(samples)
        self.assertEqual(headset_play_test.stereo_errors(log), [])
        for bad in (log.replace("10,11,51,255", "0,0,0,0"),
                    log.replace("30,13,51,255", "10,11,51,255"),
                    log.replace("10,11,204,255", "10,11,51,255"),
                    log.replace(samples[-1], "")):
            self.assertTrue(headset_play_test.stereo_errors(bad))

    def test_signed_headset_launch_markers(self):
        pimax = """E: meta-data (line=1)
           A: android:name(0x01010003)="com.pimax.vr.application.mode"
           A: android:value(0x01010024)="vr"
        """
        pico = pimax.replace("com.pimax.vr.application.mode", "pvr.app.type")
        categories = """
        E: category (line=2)
          A: android:name(0x01010003)="com.picovr.intent.category.VR"
        E: category (line=3)
          A: android:name(0x01010003)="org.khronos.openxr.intent.category.IMMERSIVE_HMD"
        """
        self.assertTrue(headset_sweep.launch_markers(pimax, "pimax"))
        self.assertTrue(headset_sweep.launch_markers(pico + categories, "pico"))
        self.assertFalse(headset_sweep.launch_markers(pimax + categories, "pico"))
        self.assertFalse(headset_sweep.launch_markers(pico, "pico"))
        self.assertFalse(headset_sweep.launch_markers(pico + categories, "pimax"))
        wrong = pimax.replace('="vr"', '="2d"')
        self.assertFalse(headset_sweep.launch_markers(wrong + "\n" + pico, "pimax"))

    @patch("headset_play_test.time.sleep")
    @patch("headset_play_test.adb_run")
    def test_adb_retries_only_a_local_daemon_connection_failure(self, run, sleep):
        refused = Mock(returncode=1, stdout="", stderr="* daemon still not running\n"
                       "error: cannot connect to daemon at tcp:5037: cannot connect to 127.0.0.1:5037")
        run.side_effect = [refused, Mock(returncode=0, stdout="ready")]
        self.assertEqual(headset_play_test.adb("get-state"), "ready")
        self.assertEqual(run.call_count, 2)
        sleep.assert_called_once()
        for failure in [Mock(returncode=1, stdout="", stderr="error: device offline"),
                        Mock(returncode=1, stdout="started", stderr=refused.stderr),
                        Mock(returncode=1, stdout="", stderr="error: closed")]:
            run.reset_mock()
            run.side_effect = [failure]
            with self.assertRaises(SystemExit):
                headset_play_test.adb("shell", "am start")
            self.assertEqual(run.call_count, 1)
        run.side_effect = [refused, refused]
        with self.assertRaises(SystemExit):
            headset_play_test.adb("get-state")

    @patch.dict("os.environ", {"VENTURE_REQUIRE_XR_FALLBACKS": "fixed"})
    def test_screen_uses_exact_local_definitions_across_dex_files(self):
        # A symbol reference in a different DEX is local only if the APK
        # actually defines the class. Neither a sibling nor a prefix qualifies.
        owner = b"com.meta.sandbox"
        local = owner + b".Renderer"
        other = local + b"Service"
        desc = b"L" + local.replace(b".", b"/") + b";"
        dex = bytearray(152)
        dex[:8] = b"dex\n035\0"
        struct.pack_into("<IIII", dex, 56, 1, 112, 1, 116)
        struct.pack_into("<II", dex, 96, 1, 120)
        struct.pack_into("<II", dex, 112, len(dex), 0)
        dex += bytes([len(desc)]) + desc + b"\0"
        literals = local + other
        header = struct.pack("<6I", 0xFAB11BAF, 29, 24, 16, 40, len(literals))
        metadata = header + struct.pack("<4I", len(local), 0, len(other), len(local)) + literals
        self.assertEqual(headset_sweep.local_metadata_classes(metadata, {local}), {40})
        self.assertEqual(headset_sweep.local_metadata_classes(metadata[:-1], {local}), set())
        packed = struct.pack("<10I", 0xFAB11BAF, 39, 32, 8, 2, 40, len(literals), len(literals), 0, len(local))
        self.assertEqual(headset_sweep.local_metadata_classes(packed + literals, {local}), {40})
        self.assertEqual(headset_sweep.local_metadata_classes(packed + literals, {other}), {40 + len(local)})
        corrupted = packed[:-4] + struct.pack("<I", len(literals) + 1)
        self.assertEqual(headset_sweep.local_metadata_classes(corrupted + literals, {local}), set())
        self.assertEqual(headset_sweep.local_metadata_classes(b"bad!" + metadata[4:], {local}), set())
        with tempfile.TemporaryDirectory() as temp:
            venture, game = Path(temp) / "venture.apk", Path(temp) / "game.apk"
            lib = "lib/arm64-v8a/libvrapi.so"
            marker = b"Test build: minimal OpenXR"
            with zipfile.ZipFile(venture, "w") as archive:
                archive.writestr("assets/game/" + lib, marker)
            for payload, rejection in [
                    (desc, False),
                    (bytes([len(owner)]) + owner + b"\0", False),
                    (b"prefix" + owner + b"\0", True),
                    (owner + b".External\0", True),
                    (b"Lcom/meta/sandbox/RendererService;", True),
                    (b"Lcom/meta/different/Renderer;", True)]:
                with self.subTest(payload=payload):
                    with zipfile.ZipFile(game, "w") as archive:
                        archive.writestr(lib, marker)
                        archive.writestr("classes.dex", payload)
                        archive.writestr("classes2.dex", dex)
                    result = headset_sweep.screen(game, "arm64-v8a", venture)
                    self.assertEqual(bool(result), rejection, result)

    def test_package_source_paths_do_not_whitelist_services(self):
        for folder in (b"Library/PackageCache/", b"C:\\src\\Library\\PackageCache\\"):
            path = folder + b"com.meta.demo-renderer@2.3.0/Runtime/Demo.cs"
            self.assertTrue(headset_sweep.package_cache_path(path, len(folder)))
            self.assertFalse(headset_sweep.package_cache_path(folder + b"com.meta.demo.Service", len(folder)))
        self.assertFalse(headset_sweep.package_cache_path(b"com.meta.demo@2.3.0/Runtime", 0))

    def test_dex_definitions_do_not_include_external_references(self):
        data = bytearray(160)
        data[:8] = b"dex\n035\0"
        struct.pack_into("<IIII", data, 56, 2, 112, 2, 120)
        struct.pack_into("<II", data, 96, 1, 128)
        local = b"Lcom/meta/sample/Activity;"
        external = b"Lcom/meta/service/Client;"
        struct.pack_into("<IIII", data, 112, 160, 162 + len(local), 0, 1)
        for descriptor in (local, external):
            data += bytes([len(descriptor)]) + descriptor + b"\0"
        self.assertEqual(headset_sweep.dex_classes(bytes(data)), {local})

    @patch.dict("os.environ", {"VENTURE_HEADSET_PICO": "1", "VENTURE_HEADSET_PIMAX": "0"})
    def test_standalone_runtime_profile(self):
        pico = headset_play_test.runtime_profile(True)
        self.assertEqual(pico["api_minor"], 1)
        self.assertEqual(pico["headset"], "pico")
        self.assertIn("XR_BD_controller_interaction", pico["extensions"])
        self.assertIn("XR_KHR_vulkan_enable2", pico["extensions"])
        self.assertNotIn("XR_META_touch_controller_plus", pico["extensions"])
        with patch.dict("os.environ", {"VENTURE_HEADSET_TRACKED_HANDS": "0"}):
            self.assertNotIn("XR_EXT_hand_tracking", headset_play_test.runtime_profile(True)["extensions"])
        with patch.dict("os.environ", {"VENTURE_HEADSET_TRACKED_HANDS": "1"}):
            self.assertIn("XR_EXT_hand_tracking", headset_play_test.runtime_profile(True)["extensions"])
        emulator = headset_play_test.runtime_profile(False)
        self.assertEqual(emulator["api_minor"], 0)
        self.assertNotIn("XR_KHR_vulkan_enable", emulator["extensions"])
        with patch.dict("os.environ", {"VENTURE_HEADSET_PICO": "0"}):
            minimal = headset_play_test.runtime_profile(True)
            self.assertEqual(minimal["api_minor"], 0)
            self.assertNotIn("XR_BD_controller_interaction", minimal["extensions"])
            self.assertIn("XR_KHR_vulkan_enable", minimal["extensions"])
        with patch.dict("os.environ", {"VENTURE_HEADSET_PIMAX": "1"}):
            with self.assertRaises(ValueError):
                headset_play_test.runtime_profile(True)
            with patch.dict("os.environ", {"VENTURE_HEADSET_PICO": "0"}):
                pimax = headset_play_test.runtime_profile(True)
                self.assertEqual(pimax["headset"], "pimax")
                self.assertEqual(pimax["api_minor"], 0)
                self.assertEqual(pimax["extensions"], minimal["extensions"])

    @patch.dict("os.environ", {"VENTURE_HEADSET_IDENTITY_ONLY": "1", "VENTURE_REQUIRE_XR_FALLBACKS": "fixed"})
    @patch("headset_sweep.time.sleep")
    def test_identity_requires_the_game_broker_reply(self, sleep):
        for line, expected in [
                ("Identity probe verified com.test.game signed out", "identity verified"),
                ("Identity probe verified com.other.game signed out", "identity rejected"),
                ("Identity probe error=-20005", "identity rejected"),
                ("Venture fixed pose stereo=300", "identity not verified")]:
            sleep.reset_mock()
            with self.subTest(line=line), patch("headset_sweep.time.monotonic", side_effect=lambda: sleep.call_count):
                shell = Mock(return_value="123")
                adb = Mock(return_value=line)
                status, _ = headset_sweep.observe("com.test.game", "Main", "/test", adb, shell, True, 2)
                self.assertEqual(status, expected)

    def test_runtime_audit_uses_only_game_bindings(self):
        dump = """  *APP* UID 10130 ProcessRecord{abcdef 643:com.meta.samples.Game/u0a130}
      - ConnectionRecord{111 u0 CR org.venture_emu.venture/.PlatformService:@aa flags=0x1}
        -> ContentProviderRecord{222 u0 com.meta.samples.Game/org.venture_emu.game.PlatformInit}
  mHomeProcess: ProcessRecord{fe542d5 3215:com.oculus.vrshell/u0a63}"""
        self.assertEqual(headset_sweep.game_connections(dump, 'com.meta.samples.Game', '643'),
                         (True, {'org.venture_emu.venture'}))
        self.assertFalse(headset_sweep.game_connections(dump, 'com.meta.samples.Game', '64')[0])
        foreign = "\n - ConnectionRecord{333 u0 CR com.oculus.horizon/.Service:@aa flags=0x1}"
        self.assertIn('com.oculus.horizon',
                      headset_sweep.game_connections(dump + foreign, 'com.meta.samples.Game', '643')[1])

    def test_runtime_audit_rejects_system_libraries(self):
        adb = Mock(return_value="I/VentureAudit(500): packaged libopenxr_loader.so\n"
                                "I/VentureAudit(500): external libossdk.oculus.so\n")
        evidence = set()
        self.assertEqual(headset_sweep.record_runtime_audit(adb, "500", "123.000", evidence),
                         "external libossdk.oculus.so")
        self.assertIn('packaged libopenxr_loader.so', evidence)
        self.assertIn('--pid', adb.call_args.args)

    def test_crash_diagnostics_are_scoped(self):
        traces = """pid: 44, tid: 55 >>> org.other.game <<<
#00 pc 0fa012 /system/lib64/liba.so
pid: 45, tid: 56 >>> org.my.game <<<
#00 pc 011122 /data/app/random/lib/arm64/libgame.so (Initialize+12)
*** *** ***
#01 pc 088844 /system/lib64/libother.so"""
        self.assertEqual(list(headset_sweep.crash_frames(traces, 'org.my.game')),
                         ['#00 libgame.so+0x011122 Initialize+12'])

    def test_partial_frame_recording(self):
        with tempfile.TemporaryDirectory() as temp:
            folder = Path(temp)
            (folder / "frames.jsonl").write_text(
                '{"end_time_ns":1}\n{"end_time_ns":10000001}\n{"end_time_ns":30000001}\n{"frame":')
            summary = headset_sweep.recording_summary(folder)
            self.assertIn("3 frame records", summary)
            self.assertIn("66.7 submissions/s", summary)
            self.assertIn("p95 interval 20.00 ms", summary)

    def test_display_ownership(self):
        windows = ("Display: mDisplayId=31\n  mTopFullscreenOpaqueWindowState=Window{abc u0 game/.Play}\n"
                   "Display: mDisplayId=0\n  mCurrentFocus=Window{def u0 dialog/.Main}\n")
        self.assertTrue(headset_sweep.owns_window(windows, "31", "game", "mTopFullscreenOpaqueWindowState"))
        self.assertFalse(headset_sweep.owns_window(windows, "31", "dialog", "mCurrentFocus"))
        self.assertFalse(headset_sweep.owns_window(windows, "3", "game", "mTopFullscreenOpaqueWindowState"))

    def test_early_native_crash(self):
        def shell(command, **kwargs):
            return "1234567890.000" if command.startswith("date") else ""

        adb = Mock(return_value="F/DEBUG : pid: 123 >>> game <<<")
        with patch.object(headset_sweep.time, "sleep"), patch.object(headset_sweep, "keep_display_awake"):
            self.assertEqual(headset_sweep.observe("game", ".Main", "/test", adb, shell, True, 3)[0], "crash")
        self.assertIn("1234567890.000", adb.call_args.args)

    def test_repeated_capture_review(self):
        with tempfile.TemporaryDirectory() as temp:
            folder = Path(temp)
            for frame in (450, 900, 1350):
                for eye in (0, 1):
                    (folder / f"frame-{frame:06}-layer-0-eye-{eye}.png").write_bytes(b"still")
            self.assertTrue(headset_sweep.repeated_captures(folder))
            (folder / "frame-001350-layer-0-eye-0.png").write_bytes(b"moving left")
            self.assertTrue(headset_sweep.repeated_captures(folder))
            (folder / "frame-001350-layer-0-eye-1.png").write_bytes(b"moving right")
            self.assertFalse(headset_sweep.repeated_captures(folder))
            (folder / "frame-001350-layer-1-quad.png").write_bytes(b"menu")
            self.assertFalse(headset_sweep.repeated_captures(folder))

    @staticmethod
    def capture(width, height, value=0):
        def chunk(label, data):
            return struct.pack(">I", len(data)) + label + data + struct.pack(">I", zlib.crc32(label + data))

        header = struct.pack(">IIBBBBB", width, height, 8, 0, 0, 0, 0)
        pixels = (b"\0" + bytes([value]) * width) * height
        return (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", header) + chunk(b"IDAT", zlib.compress(pixels)) +
                chunk(b"IEND", b""))

    def stereo_pair(self, folder):
        for eye in range(2):
            (folder / f"frame-000450-layer-0-eye-{eye}.png").write_bytes(self.capture(2, 2, eye))

    def test_performance_overlay_requires_updated_panels(self):
        with tempfile.TemporaryDirectory() as temp:
            folder = Path(temp)
            (folder / "frames.jsonl").write_text('{"end_time_ns":1,"layers":2}\n{"end_time_ns":2,"layers":2}\n')
            self.stereo_pair(folder)
            first = folder / "frame-000450-layer-1-quad.png"
            second = folder / "frame-000900-layer-1-quad.png"
            first.write_bytes(self.capture(960, 80))
            for other in (self.capture(320, 200), first.read_bytes(), self.capture(960, 80, 1)[:-4]):
                second.write_bytes(other)
                self.assertIn("performance overlay", headset_sweep.review_recording(folder, overlay=True)[1])
            second.write_bytes(self.capture(960, 80, 1))
            self.assertEqual(headset_sweep.review_recording(folder, overlay=True)[1], "")

    def test_frame_counts_alone_do_not_pass_a_recorded_run(self):
        with tempfile.TemporaryDirectory() as temp:
            folder = Path(temp)
            self.assertEqual(headset_sweep.review_recording(folder)[1], "missing frame recording")
            (folder / "frames.jsonl").write_text('{"end_time_ns":1,"layers":1}\n{"end_time_ns":2,"layers":1}\n')
            self.assertEqual(headset_sweep.review_recording(folder)[1], "missing stereo capture")
            self.stereo_pair(folder)
            (folder / "frame-000450-layer-0-eye-1.png").write_bytes(self.capture(2, 2)[:-5])
            self.assertEqual(headset_sweep.review_recording(folder)[1], "missing stereo capture")

    def test_empty_layers_at_end_of_recording(self):
        with tempfile.TemporaryDirectory() as temp:
            folder = Path(temp)
            frames = folder / "frames.jsonl"
            self.stereo_pair(folder)
            start = '{"end_time_ns":1,"layers":1}\n{"end_time_ns":2,"layers":0}\n'
            frames.write_text(start + '{"end_time_ns":5000000001,"layers":0}\n')
            self.assertEqual(headset_sweep.review_recording(folder)[1], "")
            frames.write_text(start + '{"end_time_ns":5000000002,"layers":0}\n{"frame":')
            self.assertEqual(headset_sweep.review_recording(folder)[1], "ended without layers")
            frames.write_text(start + '{"end_time_ns":6000000002,"layers":1}\n')
            self.assertEqual(headset_sweep.review_recording(folder)[1], "")

    def test_diagnostic_expansion_uses_actual_installed_id(self):
        name = headset_sweep.test_expansion_name
        original, installed = "com.example.game", "com.example.game.venturetest"
        for kind in ("main", "patch"):
            self.assertEqual(name(f"{kind}.62.{original}.obb", original, installed),
                             f"{kind}.62.{installed}.obb")
        for other in ("main.1.com.other.game.obb", "main.7.com.example.game.obb.bak",
                      "thing.bundle", "../main.1.com.example.game.obb", "main.1.com.example.game.obb;"):
            self.assertIsNone(name(other, original, installed))
        self.assertIsNone(name("main.1.com.example.game.obb", original, "com.other.game"))

    def test_unpaced_measurement_excludes_display_pacing(self):
        self.assertEqual(headset_sweep.unpaced_window("2:4", 6), (2, 4))
        for value in ("2:a", "1:70", "-1:2", "4:3", "1:3 && true", "2:99"):
            with self.assertRaises(ValueError):
                headset_sweep.unpaced_window(value, 100)
        with tempfile.TemporaryDirectory() as directory:
            folder = Path(directory)
            frames = folder / "frames.jsonl"
            self.stereo_pair(folder)
            rows = ['{"end_time_ns":1000000000,"layers":1,"paced":1}']
            for i in range(201):
                rows.append('{"end_time_ns":%d,"layers":1,"paced":0}' % (2000000000 + i * 10000000))
            frames.write_text("\n".join(rows) + "\n")
            summary, issue = headset_sweep.review_recording(folder, (2, 4))
            self.assertEqual(issue, "")
            self.assertIn("100.0 submissions/s, p95 10.00 ms (no compositor)", summary)
            self.assertIn("incomplete", headset_sweep.review_recording(folder, (2, 6))[1])

    def test_unity_exception_loop_blocks_stereo_success(self):
        line = "E/Unity: NullReferenceException: Object reference not set\n"
        self.assertFalse(headset_sweep.startup_failure(line))
        self.assertEqual(headset_sweep.startup_failure(line * 45 + "Venture fixed pose stereo=4800"),
                         "repeated Unity null reference")

    def test_rendering_does_not_clear_fatal_loading_error(self):
        logs = "Loading screen failed: System.NullReferenceException\nVenture fixed pose stereo=6600"
        self.assertEqual(headset_sweep.startup_failure(logs), "loading failed")
        self.assertEqual(headset_sweep.startup_failure("Venture fixed pose stereo=300"), "")
        self.assertEqual(headset_sweep.startup_failure(
            "Venture fixed pose stereo=2300\n[AuthenticationState] Timedout: True\nQuit requested"),
            "game sign-in timed out")
        self.assertEqual(headset_sweep.startup_failure(
            "[AuthenticationState] Timedout: False\n[AuthenticationState] EntitlementFailed: False"), "")

    def test_redirects_only_external_addresses_in_temporary_copy(self):
        with tempfile.TemporaryDirectory() as temp:
            source = Path(temp) / "source.apk"
            metadata = b"com.oculus.systemdrivercom.oculus.vrshell"
            with zipfile.ZipFile(source, "w") as archive:
                archive.writestr("assets/global-metadata.dat", metadata)
                archive.writestr("assets/content", metadata)
                archive.writestr("lib/arm64-v8a/libunity.so", b"com.oculus.systemactivities\0com/oculus/systemutils")
            copy = headset_sweep.offline_source(source, Path(temp))
            with zipfile.ZipFile(copy) as archive:
                self.assertEqual(archive.read("assets/global-metadata.dat"), b"vrx.oculus.systemdrivervrx.oculus.vrshell")
                self.assertEqual(archive.read("lib/arm64-v8a/libunity.so"),
                                 b"vrx.oculus.systemactivities\0com/oculus/systemutils")
                self.assertEqual(archive.read("assets/content"), metadata)
            with zipfile.ZipFile(source) as archive:
                self.assertEqual(archive.read("assets/global-metadata.dat"), metadata)

    @patch.dict("os.environ", {"VENTURE_REQUIRE_XR_FALLBACKS": "fixed"})
    def test_reject_mixed_runtime_build(self):
        with tempfile.TemporaryDirectory() as temp:
            apk = Path(temp) / "test.apk"
            with zipfile.ZipFile(apk, "w") as archive:
                archive.writestr("assets/game/lib/arm64-v8a/libopenxr_loader.so", b"Venture fixed pose runtime active")
            headset_sweep.verify_runtime(apk)
            with zipfile.ZipFile(apk, "a") as archive:
                archive.writestr("assets/game/lib/armeabi-v7a/libvrapi.so", b"physical")
            with self.assertRaises(SystemExit):
                headset_sweep.verify_runtime(apk)

    @patch.dict("os.environ", {"VENTURE_HEADSET_DISPLAY": "new", "VENTURE_REQUIRE_XR_FALLBACKS": "fixed"})
    def test_virtual_display_cleanup(self):
        shell = Mock(side_effect=["null", "", 'Display id 24: DisplayInfo{"Overlay #1", displayId 24}',
                                  "1920x1080/360,own_content_only", ""])
        with self.assertRaises(RuntimeError):
            with headset_sweep.test_display(shell):
                self.assertEqual(shell.call_args_list[1].args[0],
                                 "settings put global overlay_display_devices 1920x1080/360,own_content_only")
                self.assertEqual(headset_sweep.start_command(), "am start --display 24")
                raise RuntimeError("interrupted")
        shell.assert_called_with("settings delete global overlay_display_devices")
        shell = Mock(return_value="existing")
        with self.assertRaises(SystemExit):
            with headset_sweep.test_display(shell):
                self.fail("used another display")
        shell.assert_called_once_with("settings get global overlay_display_devices")

    @patch.dict("os.environ", {"VENTURE_QUEST_DESK_TEST": "1"})
    def test_desk_restores_after_failure(self):
        shell = Mock()
        with self.assertRaises(RuntimeError):
            with headset_sweep.desk_session(shell):
                raise RuntimeError("interrupted")
        commands = [call.args[0].split(".")[-1] for call in shell.call_args_list]
        self.assertEqual(commands, ["prox_close", "input keyevent KEYCODE_WAKEUP", "prox_far", "automation_disable"])

    def test_restricted_copy(self):
        with tempfile.TemporaryDirectory() as temp:
            venture, game = Path(temp) / "venture.apk", Path(temp) / "game.apk"
            lib = "lib/arm64-v8a/libvrapi.so"
            marker = b"Test build: minimal OpenXR"
            with zipfile.ZipFile(venture, "w") as archive:
                archive.writestr("assets/game/" + lib, marker)
            for code, binary, reason in [(b"com/oculus/Integration", marker, ""),
                                         (b"com.oculus.system", marker, "references"),
                                         (b"com/oculus/os", marker, "references"),
                                         (b"", marker + b"other", "unexpected")]:
                with zipfile.ZipFile(game, "w") as archive:
                    archive.writestr(lib, binary)
                    archive.writestr("classes.dex", code)
                result = headset_sweep.screen(game, "arm64-v8a", venture)
                if reason:
                    self.assertIn(reason, result)
                else:
                    self.assertEqual(result, "")

    def test_frame_report(self):
        for text in ("Frames submitted=1 xrEndFrame_errors=0", "Frames submitted=300 xrEndFrame_errors=1",
                     "frame timing, session 1 so far: 2 frames in 0.0 s", "instance created"):
            self.assertFalse(headset_sweep.frame_report(text)[0])
        for text in ("Frames submitted=1200 xrEndFrame_errors=0", "frame timing, session 2 ended: 151 frames in 2.1 s"):
            self.assertEqual(headset_sweep.frame_report(text), (True, text))

    def test_existing_package_or_obb_is_untouched(self):
        for replies in (["package:test.app"], ["", "present"]):
            bridge = Mock()
            status, _ = headset_sweep.launch("test.app", "Activity", "test.apk", [], False,
                                             bridge, Mock(side_effect=replies))
            self.assertTrue(status.startswith("existing"))
            bridge.assert_not_called()

    def test_uninstall_only_after_successful_install(self):
        bridge = Mock(side_effect=SystemExit("install failed"))
        with self.assertRaises(SystemExit):
            headset_sweep.launch("test.app", "Activity", "test.apk", [], False, bridge, Mock(return_value=""))
        bridge.assert_called_once_with("install", "-R", "test.apk")
        bridge = Mock()
        shell = Mock(side_effect=["", "", SystemExit("launch failed")])
        with self.assertRaises(SystemExit):
            headset_sweep.launch("test.app", "Activity", "test.apk", [], False, bridge, shell)
        bridge.assert_called_with("uninstall", "test.app")

    def test_newest_package_apk_only(self):
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp)
            for version in ("9", "10-123", "partial"):
                folder = root / "test.app" / version
                folder.mkdir(parents=True)
                (folder / "test.app.apk").touch()
                (folder / "other.apk").touch()
            newest = root / "test.app" / "10-123"
            self.assertEqual(list(headset_sweep.inventory(root)), [(newest / "test.app.apk", [])])
            locale = newest / "localization-assets-japanese(japan)(ja-jp)_assets_all.bundle"
            locale.touch()
            (newest.parent / "outside").touch()
            plan = newest / "plan.json"
            plan.write_text('{"files":[{"name":"' + locale.name + '","kind":"asset"},'
                            '{"name":"../outside","kind":"asset"}]}')
            self.assertEqual(list(headset_sweep.inventory(root)), [(newest / "test.app.apk", [plan, locale])])

ANDROID = '{http://schemas.android.com/apk/res/android}'


def write_apk(path, entries, sign=True):
    """A zip with page-aligned stored libraries (as zipalign -P 16 leaves them)
    and, with sign, a stand-in v2 signing block before the central directory."""
    with zipfile.ZipFile(path, 'w') as z:
        for name, (data, method) in entries.items():
            info = zipfile.ZipInfo(name)
            info.compress_type = method
            if method == zipfile.ZIP_STORED and name.endswith('.so'):
                # Pad the extra field so the data starts on a 16 KiB boundary.
                offset = z.fp.tell() + 30 + len(name.encode())
                pad = (-offset - 4) % check_apk.PAGE
                info.extra = struct.pack('<HH', 0xD935, pad) + b'\0' * pad
            z.writestr(info, data)
    if not sign:
        return
    data = bytearray(path.read_bytes())
    eocd = data.rfind(b'PK\x05\x06')
    central = struct.unpack('<I', data[eocd + 16:eocd + 20])[0]
    block = struct.pack('<Q', 24) + struct.pack('<Q', 24) + check_apk.SIGNING_BLOCK_MAGIC
    data[central:central] = block
    struct.pack_into('<I', data, eocd + len(block) + 16, central + len(block))
    path.write_bytes(bytes(data))


def elf(machine):
    """An ELF header with the class and machine check_apk reads."""
    return b'\x7fELF' + bytes([1 if machine == 40 else 2]) + b'\0' * 13 + struct.pack('<H', machine)


def complete_entries():
    stored, deflated = zipfile.ZIP_STORED, zipfile.ZIP_DEFLATED
    a64, a32 = elf(183), elf(40)
    return {
        'AndroidManifest.xml': (b'manifest', deflated),
        'resources.arsc': (b'table', stored),
        'res/xml/network_security_config.xml': (b'config', deflated),
        'res/raw/isrg_root_yr.pem': (b'cert', deflated),
        'classes.dex': (b'dex\n035', deflated),
        'lib/arm64-v8a/libventure.so': (b'\x7fELF' + b'\0' * 100, stored),
        'assets/game/lib/arm64-v8a/libopenxr_loader.so': (a64, stored),
        'assets/quest_layer/libventure_quest_layer.so': (b'\x7fELF', deflated),
        'assets/quest_layer/venture_quest_layer.json': (b'{}', deflated),
        'assets/game/classes.dex': (b'dex\n035', deflated),
        'assets/player/AndroidManifest.xml': (b'manifest', deflated),
        'assets/player/classes.dex': (b'dex\n035', deflated),
        'assets/game/lib/arm64-v8a/libovrplatformloader.so': (a64, deflated),
        'assets/game/lib/arm64-v8a/libvrapi.so': (a64, deflated),
        'assets/game/lib/arm64-v8a/libventure_gles.so': (a64, deflated),
        'assets/game/lib/arm64-v8a/libhzos.meta.so': (a64, deflated),
        'assets/game/lib/arm64-v8a/libvrintegrationloader.so': (a64, deflated),
        'assets/game/platform_alias.so': (a64, deflated),
        'assets/game/meta/com.oculus.os.dex': (b'dex\n035', deflated),
        'assets/game/meta/horizonos.supplement.hzplatformclientcore.dex': (b'dex\n035', deflated),
        'assets/game/lib/armeabi-v7a/libovrplatformloader.so': (a32, deflated),
        'assets/game/lib/armeabi-v7a/libvrapi.so': (a32, deflated),
        'assets/game/lib/armeabi-v7a/libventure_gles.so': (a32, deflated),
        'assets/game/lib/armeabi-v7a/libvrintegrationloader.so': (a32, deflated),
        'assets/game/lib/armeabi-v7a/libventure_legacy_abi.so': (a32, deflated),
        'assets/game/lib/armeabi-v7a/platform_alias.so': (a32, deflated),
        'assets/game/lib/armeabi-v7a/libopenxr_loader.so': (a32, deflated),
        'assets/game/lib/armeabi-v7a/libventure_quest_layer.so': (a32, deflated),
    }


class BuildApkHelpers(unittest.TestCase):
    def test_version_code(self):
        self.assertEqual(build_apk.version_code('0.2.5'), 2005)
        self.assertEqual(build_apk.version_code('1.12.3'), 1012003)
        self.assertEqual(build_apk.version_code('0.3'), 3000)

    def test_icon_from_logo(self):
        xml = build_apk.vector_drawable(ROOT / 'src/launcher/assets/venture.svg')
        root = ET.fromstring(xml)
        self.assertEqual(root.tag, 'vector')
        self.assertEqual(root.get(ANDROID + 'viewportWidth'), '200')
        group = root.find('group')
        self.assertEqual(group.get(ANDROID + 'translateX'), '-28')
        self.assertEqual(group.get(ANDROID + 'translateY'), '-29')
        paths = group.findall('path')
        self.assertEqual(len(paths), 4)
        self.assertEqual(paths[0].get(ANDROID + 'fillColor'), '#0A4FA3')
        self.assertTrue(paths[0].get(ANDROID + 'pathData').startswith('M40 103'))


class CheckApk(unittest.TestCase):
    def setUp(self):
        self.dir = tempfile.TemporaryDirectory(prefix='venture-apk-test-')
        self.apk = Path(self.dir.name) / 'venture.apk'

    def tearDown(self):
        self.dir.cleanup()

    def test_complete_apk_passes(self):
        write_apk(self.apk, complete_entries())
        self.assertEqual(check_apk.check(self.apk), [])

    def test_missing_entry(self):
        entries = complete_entries()
        del entries['classes.dex']
        write_apk(self.apk, entries)
        self.assertIn('missing classes.dex', check_apk.check(self.apk))

    def test_missing_player_bootstrap(self):
        for name in ('assets/player/AndroidManifest.xml', 'assets/player/classes.dex'):
            with self.subTest(name=name):
                entries = complete_entries()
                del entries[name]
                write_apk(self.apk, entries)
                self.assertIn(f'missing {name}', check_apk.check(self.apk))

    def test_missing_gles_library(self):
        for abi in ('arm64-v8a', 'armeabi-v7a'):
            with self.subTest(abi=abi):
                entries = complete_entries()
                name = f'assets/game/lib/{abi}/libventure_gles.so'
                del entries[name]
                write_apk(self.apk, entries)
                self.assertIn(f'missing {name}', check_apk.check(self.apk))

    def test_compressed_library(self):
        entries = complete_entries()
        entries['lib/arm64-v8a/libventure.so'] = (b'\x7fELF' * 100, zipfile.ZIP_DEFLATED)
        write_apk(self.apk, entries)
        problems = check_apk.check(self.apk)
        self.assertIn('lib/arm64-v8a/libventure.so must be stored uncompressed', problems)

    def test_other_abi_refused(self):
        entries = complete_entries()
        entries['lib/x86_64/libventure.so'] = (b'\x7fELF', zipfile.ZIP_STORED)
        write_apk(self.apk, entries)
        self.assertIn('lib/x86_64/libventure.so: the APK carries arm64-v8a only', check_apk.check(self.apk))

    def test_headset_check_needs_uncompressed_loader(self):
        entries = complete_entries()
        name = 'assets/game/lib/arm64-v8a/libopenxr_loader.so'
        entries[name] = (elf(183), zipfile.ZIP_DEFLATED)
        write_apk(self.apk, entries)
        self.assertIn(f'{name} must be stored uncompressed', check_apk.check(self.apk))

    def test_launcher_excludes_xr_entry_library(self):
        entries = complete_entries()
        entries['lib/arm64-v8a/libopenxr_loader.so'] = (elf(183), zipfile.ZIP_STORED)
        write_apk(self.apk, entries)
        self.assertTrue(any('2D launcher' in problem for problem in check_apk.check(self.apk)))

    def test_misaligned_library(self):
        entries = complete_entries()
        with zipfile.ZipFile(self.apk, 'w') as z:
            for name, (data, method) in entries.items():
                z.writestr(zipfile.ZipInfo(name), data, compress_type=method)
        self.assertIn('assets/game/lib/arm64-v8a/libopenxr_loader.so is not aligned to 16 KiB', check_apk.check(self.apk))
        self.assertIn('lib/arm64-v8a/libventure.so is not aligned to 16 KiB', check_apk.check(self.apk))

    def test_unsigned(self):
        write_apk(self.apk, complete_entries(), sign=False)
        self.assertIn('no APK signature block (v2/v3)', check_apk.check(self.apk))

    def test_layoutlib_refused(self):
        # The desktop-only 2D stack (docs/design/layoutlib.md) never ships in the APK.
        stored, deflated = zipfile.ZIP_STORED, zipfile.ZIP_DEFLATED
        for name, data, method in (
                ('lib/arm64-v8a/libandroid_runtime.so', elf(183), stored),
                ('assets/layoutlib/layoutlib.jar', b'PK', deflated),
                ('assets/venture-framework-2d.jar', b'PK', deflated),
                ('classes2.dex', b'dex 035 Lcom/android/layoutlib/bridge/Bridge;', deflated),
                ('assets/game/classes.dex', b'dex 035 Lcom/venture/runtime/layoutlib/Panel;', deflated)):
            with self.subTest(name=name):
                entries = complete_entries()
                entries[name] = (data, method)
                write_apk(self.apk, entries)
                problems = check_apk.check(self.apk)
                self.assertTrue(any(p.startswith(name + ':') and 'layoutlib is desktop only' in p for p in problems),
                                problems)

    def test_game_library_of_the_wrong_abi(self):
        entries = complete_entries()
        entries['assets/game/lib/armeabi-v7a/libvrapi.so'] = (elf(183), zipfile.ZIP_DEFLATED)
        entries['assets/game/lib/x86/libvrapi.so'] = (elf(3), zipfile.ZIP_DEFLATED)
        write_apk(self.apk, entries)
        problems = check_apk.check(self.apk)
        self.assertIn('assets/game/lib/armeabi-v7a/libvrapi.so is not an armeabi-v7a library', problems)
        self.assertIn('assets/game/lib/x86/libvrapi.so: no game libraries for x86', problems)



class PlatformExports(unittest.TestCase):
    def test_every_loader_export_and_handler(self):
        names = platform_exports.export_names(ROOT)
        self.assertEqual(names, sorted(set(names)))
        coverage = [line.split('\t', 1)[0] for line in
                    (ROOT / 'tests/runtime/ovrplatform_coverage.txt').read_text(encoding='utf-8').splitlines()
                    if line and not line.startswith('#') and not line.startswith('name\t')]
        self.assertTrue(set(coverage) <= set(names))
        for name in ('ovr_PlatformInitializeAndroid', 'ovr_IsPlatformInitialized', 'ovrID_ToString'):
            self.assertIn(name, names)
        self.assertTrue(all(n.startswith('ovr') for n in names))  # tools match src/android_game exports.map

    def test_32_bit_signatures(self):
        # The armeabi-v7a library converts each call by these (android_game/platform/a32_call.h).
        table = platform_exports.signatures(ROOT)
        self.assertEqual(table['ovr_PopMessage'], 'w')
        self.assertEqual(table['ovr_Message_GetType'], 'wu')
        self.assertEqual(table['ovr_GetLoggedInUserID'], 'I')
        self.assertEqual(table['ovrKeyValuePair_makeString'], 'Cuu')
        self.assertEqual(table['ovr_PlatformInitializeAndroidAsynchronous'], 'Iuuu')
        self.assertEqual(table['ovr_PlatformInitializeAndroidAsynchronousWithOptions'], 'IuuuKu')
        self.assertEqual(table['ovr_Log_NewEvent'], 'vuPu')
        self.assertEqual(table['ovr_Matchmaking_Browse'], 'IuQ')
        self.assertEqual(table['ovr_MatchmakingOptions_SetEnqueueDataSettingsDouble'], 'vuud')
        names = set(platform_exports.export_names(ROOT))
        self.assertTrue(set(table) <= names)
        self.assertGreater(len(table), 900)
        # Records the conversion does not rebuild leave the export without one.
        self.assertNotIn('ovr_Platform_InitializeStandaloneOculus', table)
        for signature in table.values():
            self.assertRegex(signature, r'^[vwBIfdC][iuIfdPKQ]*$')


class VrApiExports(unittest.TestCase):
    def test_native_library_exports_what_the_pc_runtime_serves(self):
        # libvrapi.so on a headset and the PC runtime's libvrapi.so serve the same entry points.
        register = (ROOT / 'src/runtime/hle/vrapi/register.cpp').read_text(encoding='utf-8')
        served = set(re.findall(r'VENTURE_VRAPI\((vrapi_\w+)\)', register))
        served |= set(re.findall(r'manual\("(vrapi_\w+)"', register))
        served |= set(re.findall(r'"(vrapi_\w+)"', register[register.index('for (auto name : {"vrapi_CreateAndroidSurface'):]))
        served |= set(re.findall(r'"(_Z\d+vrapi_\w+)"', register))
        served.add('vrapi_SetTrackingTransform')
        exported = (ROOT / 'src/android_game/vrapi/exports.map').read_text(encoding='utf-8')
        exported = set(re.findall(r'^\s+(\w+);$', exported, re.M))
        self.assertEqual(exported, served)
        source = (ROOT / 'src/android_game/vrapi/exports.cpp').read_text(encoding='utf-8')
        for name in exported:
            self.assertIn(name + '(', source)
        # The 64-bit-only forms (records with pointers) have ILP32 ones for the
        # armeabi-v7a library, and nothing else does.
        lp64 = ''.join(re.findall(r'#if defined\(__LP64__\)(.*?)#endif', source, re.S))
        guarded = set(re.findall(r'VENTURE_VRAPI_EXPORT [^(]*?\b(vrapi_\w+)\(', lp64))
        ilp32 = (ROOT / 'src/android_game/vrapi/exports_ilp32.cpp').read_text(encoding='utf-8')
        self.assertEqual(set(re.findall(r'VENTURE_VRAPI_EXPORT [^(]*?\b(vrapi_\w+)\(', ilp32)), guarded)
        self.assertIn('vrapi_SubmitFrame2', guarded)


class ManifestPermissions(unittest.TestCase):
    """The APK declares only the permissions it uses. Its own files live in
    app-specific storage (no permission); runtime permissions are asked at
    the moment they are needed (Permissions.request), and broad storage access
    is never declared."""

    # Install-time permissions (normal, signature or app-op): no runtime dialog.
    NORMAL = {
        'org.venture_emu.venture.permission.PLAY',
        'android.permission.INTERNET',
        'android.permission.WAKE_LOCK',
        'android.permission.FOREGROUND_SERVICE',
        'android.permission.FOREGROUND_SERVICE_DATA_SYNC',
        'android.permission.ACCESS_NETWORK_STATE',
        'android.permission.REQUEST_INSTALL_PACKAGES',
        'android.permission.REQUEST_DELETE_PACKAGES',
        'android.permission.QUERY_ALL_PACKAGES',
        'android.permission.VIBRATE',
        'org.khronos.openxr.permission.OPENXR',
        'org.khronos.openxr.permission.OPENXR_SYSTEM',
    }
    # Runtime permissions, each with the newest API level that needs it
    # (None: every level).
    RUNTIME = {'android.permission.WRITE_EXTERNAL_STORAGE': 29}
    NEVER = {
        'android.permission.MANAGE_EXTERNAL_STORAGE',
        'android.permission.READ_EXTERNAL_STORAGE',
        'android.permission.READ_MEDIA_IMAGES',
        'android.permission.READ_MEDIA_VIDEO',
        'android.permission.READ_MEDIA_AUDIO',
    }

    def setUp(self):
        self.root = ET.parse(ROOT / 'src/android_app/AndroidManifest.xml').getroot()
        self.java = ''.join(p.read_text(encoding='utf-8')
                            for p in (ROOT / 'src/android_app/java').rglob('*.java'))

    def permissions(self):
        return {e.get(ANDROID + 'name'): e for e in self.root.findall('uses-permission')}

    def test_private_headset_components(self):
        app = self.root.find('application')
        service = next(e for e in app.findall('service') if e.get(ANDROID + 'name') == '.DownloadService')
        self.assertEqual(service.get(ANDROID + 'foregroundServiceType'), 'dataSync')
        self.assertEqual(service.get(ANDROID + 'exported'), 'false')
        activity = next(e for e in app.findall('activity') if e.get(ANDROID + 'name') == '.PicoSignInActivity')
        self.assertEqual(activity.get(ANDROID + 'exported'), 'false')

    @unittest.skipUnless(shutil.which('javac') and shutil.which('java'), 'JDK required')
    def test_pico_sign_in_navigation(self):
        with tempfile.TemporaryDirectory() as work:
            subprocess.run(['javac', '-d', work,
                            ROOT / 'src/android_app/java/org/venture_emu/venture/SignInOrigin.java',
                            ROOT / 'tests/android/SignInOriginTest.java'], check=True)
            subprocess.run(['java', '-cp', work, 'org.venture_emu.venture.SignInOriginTest'], check=True)

    @unittest.skipUnless(shutil.which('javac') and shutil.which('java'), 'JDK required')
    def test_native_exit_reports_only_the_crashing_threads_known_libraries(self):
        with tempfile.TemporaryDirectory() as work:
            subprocess.run(['javac', '-d', work, ROOT / 'src/android_app/player/NativeExit.java',
                            ROOT / 'tests/android/NativeExitTest.java'], check=True)
            subprocess.run(['java', '-ea', '-cp', work, 'org.venture_emu.play.NativeExitTest'],
                           check=True, timeout=20)

    @unittest.skipUnless(shutil.which('javac') and shutil.which('java'), 'JDK required')
    def test_expansion_space_includes_temporary_copies_and_skips_current_files(self):
        with tempfile.TemporaryDirectory() as work:
            subprocess.run(['javac', '-d', work,
                            ROOT / 'src/android_app/java/org/venture_emu/venture/ExpansionCopy.java',
                            ROOT / 'src/android_app/java/org/venture_emu/venture/PlayerSpace.java',
                            ROOT / 'tests/android/ExpansionCopyTest.java'], check=True)
            subprocess.run(['java', '-ea', '-cp', work, 'org.venture_emu.venture.ExpansionCopyTest', work], check=True)

    @unittest.skipUnless(shutil.which('javac') and shutil.which('java'), 'JDK required')
    def test_player_exit_history_is_scoped_to_each_launch(self):
        with tempfile.TemporaryDirectory() as work:
            subprocess.run(['javac', '-d', work,
                            ROOT / 'src/android_app/java/org/venture_emu/venture/PlayerExits.java',
                            ROOT / 'tests/android/PlayerExitsTest.java'], check=True)
            subprocess.run(['java', '-ea', '-cp', work, 'org.venture_emu.venture.PlayerExitsTest'], check=True, timeout=20)

    def test_report_service_trust_is_scoped_to_dpaste(self):
        app = self.root.find('application')
        self.assertEqual(app.get(ANDROID + 'networkSecurityConfig'), '@xml/network_security_config')
        res = ROOT / 'src/android_app/res'
        config = ET.parse(res / 'xml/network_security_config.xml').getroot()
        self.assertEqual([node.tag for node in config], ['domain-config'])
        rule = config.find('domain-config')
        self.assertEqual(rule.get('cleartextTrafficPermitted'), 'false')
        self.assertEqual([(d.text, d.get('includeSubdomains')) for d in rule.iter('domain')],
                         [('dpaste.com', 'false')])
        self.assertCountEqual([c.get('src') for c in rule.findall('trust-anchors/certificates')],
                              ['system', '@raw/isrg_root_yr'])
        cert = ssl.PEM_cert_to_DER_cert((res / 'raw/isrg_root_yr.pem').read_text(encoding='ascii'))
        self.assertEqual(hashlib.sha256(cert).hexdigest(),
                         'e57b7e6f150c419102e8d5c055729ff967b9d1a829bf00cec89ca604ebf4a86f')

    def test_launcher_default_panel(self):
        app = self.root.find('application')
        self.assertEqual(app.get(ANDROID + 'resizeableActivity'), 'true')
        activity = next(a for a in app.findall('activity') if a.get(ANDROID + 'name') == '.VentureActivity')
        layout = activity.find('layout')
        self.assertEqual(layout.get(ANDROID + 'defaultWidth'), '1024dp')
        self.assertEqual(layout.get(ANDROID + 'defaultHeight'), '640dp')

    def test_player_components_require_ventures_signature_and_have_no_launcher_icon(self):
        permission = 'org.venture_emu.venture.permission.PLAY'
        self.assertIn(permission, self.permissions())
        self.assertEqual([(p.get(ANDROID + 'name'), p.get(ANDROID + 'protectionLevel'))
                          for p in self.root.findall('permission')], [(permission, 'signature')])
        player = ET.parse(ROOT / 'src/android_app/player/AndroidManifest.xml').getroot()
        self.assertIsNone(player.get(ANDROID + 'sharedUserId'))
        self.assertNotEqual(self.root.get('package'), player.get('package'))
        self.assertEqual([p.get(ANDROID + 'name') for p in player.findall('uses-permission')],
                         ['android.permission.INTERNET'])
        app = player.find('application')
        self.assertEqual(app.get(ANDROID + 'allowBackup'), 'false')
        self.assertNotEqual(app.get(ANDROID + 'debuggable'), 'true')
        self.assertNotIn('android.intent.category.LAUNCHER',
                         [c.get(ANDROID + 'name') for c in app.iter('category')])
        exported = [(c.tag, c.get(ANDROID + 'process'), c.get(ANDROID + 'permission'))
                    for c in app if c.get(ANDROID + 'exported') == 'true']
        self.assertCountEqual(exported, [('activity', ':game', permission), ('provider', ':stage', permission)])
        self.assertEqual(app.find('activity').get(ANDROID + 'process'), ':game')

    def test_only_known_permissions(self):
        declared = self.permissions()
        self.assertFalse(set(declared) & self.NEVER)
        self.assertEqual(set(declared) - self.NORMAL - set(self.RUNTIME), set())

    def test_runtime_permissions_are_bounded_and_requested(self):
        declared = self.permissions()
        for name, max_sdk in self.RUNTIME.items():
            if name not in declared:
                continue
            if max_sdk is not None:
                self.assertEqual(declared[name].get(ANDROID + 'maxSdkVersion'), str(max_sdk), name)
            short = name.rsplit('.', 1)[1]
            self.assertRegex(self.java, r'Permissions\.request\(\s*android\.Manifest\.permission\.' + short,
                             f'{name} is declared but never asked for')

    def test_legacy_storage_only_where_the_storage_permission_is(self):
        # Android 10 reads requestLegacyExternalStorage; the storage
        # permission that goes with it ends at API 29.
        application = self.root.find('application')
        self.assertEqual(application.get(ANDROID + 'requestLegacyExternalStorage'), 'true')
        self.assertIn('android.permission.WRITE_EXTERNAL_STORAGE', self.permissions())

    def test_first_install_worker_is_private_and_checks_the_current_grant(self):
        providers = [p for p in self.root.findall("application/provider") if p.get(ANDROID + "name") == ".ExpansionFiles"]
        self.assertEqual(len(providers), 1)
        self.assertEqual(providers[0].get(ANDROID + "process"), ":expansions")
        self.assertEqual(providers[0].get(ANDROID + "exported"), "false")
        worker = (ROOT / "src/android_app/java/org/venture_emu/venture/ExpansionFiles.java").read_text(encoding="utf-8")
        for check in ("Binder.getCallingUid() != Process.myUid()", "canRequestPackageInstalls()", "GameKey.signs("):
            self.assertLess(worker.index(check), worker.index("Installer.copyFiles("))

    def test_obb_access_follows_the_android_version(self):
        installer = (ROOT / 'src/android_app/java/org/venture_emu/venture/Installer.java').read_text(encoding='utf-8')
        body = installer[installer.index('static boolean hasObbAccess'):]
        body = body[:body.index('\n    }\n')]
        self.assertIn('SDK_INT >= 30', body)
        self.assertIn('canRequestPackageInstalls', body)
        self.assertIn('WRITE_EXTERNAL_STORAGE', body)
        # The package is its own path component under the system's OBB root.
        folder = installer[installer.index('static File obbFolder'):]
        folder = folder[:folder.index('\n    }\n')]
        self.assertIn('getObbDir()', folder)
        self.assertIn('new File(root, packageName)', folder)
        copy = installer[installer.index('static String copyObbs'):]
        self.assertLess(copy.index('obbAccess()'), copy.index('mkdirs'))
        # The game's expansion files are copied after the install asked for
        # the install permission (headset_play.cpp).
        play = (ROOT / 'src/launcher/platform/android/headset_play.cpp').read_text(encoding='utf-8')
        play = play[play.index('void play('):]
        self.assertIn('auto target = plan;', play)
        self.assertIn('target.package = android::player_package(plan.package);', play)
        self.assertIn('auto package = target.package;', play)
        install = play.index('"install", "(')
        self.assertIn('player ? android::player_expansions(plan)', play)
        expansions = play.index('copy_expansions(package, files, {}, expansion_names)')
        self.assertLess(install, expansions)
        self.assertIn('text(env, package)', play[install:expansions])
        # A failed copy or launch must leave the first permission prompt pending.
        launch = play.index('check(call("launch"')
        self.assertLess(expansions, launch)
        self.assertLess(launch, play.index('paths::atomic_write(permissions_file(data, package), *pending_permissions)'))


if __name__ == '__main__':
    unittest.main()
