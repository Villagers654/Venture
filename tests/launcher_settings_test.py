"""Exercise the real settings command in fresh processes, without accounts/devices."""
import json
import os
import platform
from pathlib import Path
import socket
import subprocess
import sys
import tempfile
import zipfile

binary = str(Path(sys.argv[1]).resolve())
probe = Path(binary).with_name("venture_passthrough_launch_probe" + Path(binary).suffix)
with tempfile.TemporaryDirectory(prefix="venture-settings-cli-") as temporary:
    root = Path(temporary)
    (root / "settings.json").write_text(json.dumps({"checkForUpdates": False, "addGamesToSteam": False}))
    env = dict(os.environ, VENTURE_DATA_DIR=temporary)
    def command(*args):
        result = subprocess.run([binary, "--offline", "--json", *args], env=env,
                                capture_output=True, text=True, timeout=30)
        assert result.returncode == 0, result.stdout + result.stderr
        return json.loads(result.stdout)
    def run(*args):
        return command("settings", *args)
    assert run()["passthrough"] is True  # on by default
    assert run()["cache-folder"] == "default"
    cache = root / "Venture files"
    run("set", "cache-folder", str(cache))
    assert Path(run()["cache-folder"]) == cache
    assert Path(json.loads((root / "settings.json").read_text())["cacheDirectory"]) == cache
    assert (cache / ".venture-cache").is_dir()
    assert not list((cache / ".venture-cache").iterdir())
    rejected = subprocess.run([binary, "--offline", "--json", "settings", "set", "cache-folder",
                               str(root / "settings.json")], env=env, capture_output=True, text=True, timeout=30)
    assert rejected.returncode != 0 and Path(run()["cache-folder"]) == cache
    run("set", "cache-folder", "default")
    assert run()["cache-folder"] == "default"
    assert "cacheDirectory" not in json.loads((root / "settings.json").read_text())
    frame = sys.platform == "linux" and platform.machine() == "aarch64"
    assert run()["mirror"] == ("off" if frame else "cropped") and run()["mirror-eye"] == "left"
    run("set", "mirror-eye", "right")
    run("set", "mirror", "full")
    assert run()["mirror"] == "full" and run()["mirror-eye"] == "right"
    saved = json.loads((root / "settings.json").read_text())["display"]
    assert saved["mirror"] == "full" and saved["mirrorEye"] == "right"
    run("set", "mirror-eye", "left")
    assert json.loads((root / "settings.json").read_text())["display"]["mirrorEye"] == "left"
    # The game's audio on the PC: off by default (older settings have no key).
    assert run()["pc-audio"] == "off"
    run("set", "pc-audio", "on")
    assert run()["pc-audio"] == "on"
    assert json.loads((root / "settings.json").read_text())["display"]["pcAudio"] == "on"
    run("set", "pc-audio", "off")
    assert json.loads((root / "settings.json").read_text())["display"]["pcAudio"] == "off"
    bad = subprocess.run([binary, "--offline", "--json", "settings", "set", "pc-audio", "loud"], env=env,
                         capture_output=True, text=True, timeout=30)
    assert bad.returncode != 0 and run()["pc-audio"] == "off"
    install = root / "games" / "org.venture.passthrough" / "1"
    install.mkdir(parents=True)
    with zipfile.ZipFile(install / "fixture.apk", "w") as apk:
        apk.writestr("AndroidManifest.xml", bytes.fromhex("0300080008000000"))
    (install / "plan.json").write_text(json.dumps({
        "source": "import", "package": "org.venture.passthrough", "versionCode": 1,
        "files": [{"name": "fixture.apk", "kind": "apk", "size": (install / "fixture.apk").stat().st_size}],
    }))
    run("set", "games-folder", str(root / "games"))
    env["VENTURE_RUNTIME"] = str(probe)  # the runtime is not a setting; development names another one
    for value in ("off", "on", "off"):
        run("set", "passthrough", value)
        assert run()["passthrough"] == (value == "on")
        saved = json.loads((root / "settings.json").read_text())
        assert saved["mixedReality"] == (value == "on") and "passthrough" not in saved
        assert saved["checkForUpdates"] is False and saved["addGamesToSteam"] is False
        # Contradictory inherited values must lose to the explicit launch setting.
        env["VENTURE_PASSTHROUGH"] = "0" if value == "on" else "1"
        result = command("play", "org.venture.passthrough", "--as", "local")
        assert result["exitCode"] == 0, result
        assert json.loads((install / "launch-options.json").read_text())["passthrough"] == ("1" if value == "on" else "0")
    # VENTURE_PC_AUDIO reaches the runtime: the global choice, then a game's own over it.
    def launched_pc_audio():
        env["VENTURE_PC_AUDIO"] = "inherited"  # the launcher's value wins
        result = command("play", "org.venture.passthrough", "--as", "local")
        assert result["exitCode"] == 0, result
        return json.loads((install / "launch-options.json").read_text())["pcAudio"]
    assert launched_pc_audio() == "off"
    run("set", "pc-audio", "on")
    assert launched_pc_audio() == "on"
    run("set", "pc-audio", "off")
    settings = json.loads((root / "settings.json").read_text())
    settings["gameDisplay"] = {"org.venture.passthrough": {"pcAudio": "on"}}
    (root / "settings.json").write_text(json.dumps(settings))
    assert launched_pc_audio() == "on"
    env.pop("VENTURE_PC_AUDIO")
    # VENTURE_STATS_OVERLAY reaches the runtime: off by default, the global choice, then a game's own.
    def launched_overlay():
        env["VENTURE_STATS_OVERLAY"] = "inherited"  # the launcher's value wins
        result = command("play", "org.venture.passthrough", "--as", "local")
        assert result["exitCode"] == 0, result
        return json.loads((install / "launch-options.json").read_text())["overlay"]
    assert launched_overlay() == "off"
    run("set", "overlay", "on")
    assert launched_overlay() == "on"
    run("set", "overlay", "off")
    settings = json.loads((root / "settings.json").read_text())
    settings["gameDisplay"] = {"org.venture.passthrough": {"overlay": "on"}}
    (root / "settings.json").write_text(json.dumps(settings))
    assert launched_overlay() == "on"
    env.pop("VENTURE_STATS_OVERLAY")
    # VENTURE_TEXTURE_COMPRESSION(_THRESHOLD) reach the runtime: the global choice, then a
    # game's own over it. Always is the runtime's default and sets neither.
    env.pop("VENTURE_TEXTURE_COMPRESSION", None)
    env.pop("VENTURE_TEXTURE_COMPRESSION_THRESHOLD", None)
    def launched_textures(compression, threshold, game):
        settings = json.loads((root / "settings.json").read_text())
        settings["textureCompression"], settings["textureCompressionThreshold"] = compression, threshold
        settings["gameDisplay"] = {"org.venture.passthrough": game}
        (root / "settings.json").write_text(json.dumps(settings))
        result = command("play", "org.venture.passthrough", "--as", "local")
        assert result["exitCode"] == 0, result
        options = json.loads((install / "launch-options.json").read_text())
        return options["textureCompression"], options["textureCompressionThreshold"]
    assert launched_textures(0, 50, {}) == ("missing", "missing")
    assert launched_textures(1, 75, {}) == ("auto", "75")
    assert launched_textures(2, 50, {}) == ("never", "missing")
    assert launched_textures(2, 50, {"textureCompression": "always"}) == ("missing", "missing")
    assert launched_textures(0, 50, {"textureCompression": "never"}) == ("never", "missing")
    assert launched_textures(0, 25, {"textureCompression": "auto"}) == ("auto", "25")
    assert launched_textures(2, 25, {"textureCompression": "auto", "textureCompressionThreshold": 90}) == ("auto", "90")
    # Older settings, without a game's choice, load and launch unchanged.
    assert launched_textures(1, 50, {"pcAudio": "on"}) == ("auto", "50")
    settings = json.loads((root / "settings.json").read_text())
    assert settings["textureCompression"] == 1 and settings["textureCompressionThreshold"] == 50
    # A one-shot launch must finish its backup before the CLI exits.
    saves = root / "data/users/local/org.venture.passthrough/files"
    saves.mkdir(parents=True, exist_ok=True)
    (saves / "slot").write_text("first")
    backups = root / "data/save-backups/local/org.venture.passthrough"
    assert not backups.exists()
    settings["saveBackupDays"] = {"local/org.venture.passthrough": 1}
    (root / "settings.json").write_text(json.dumps(settings))
    command("play", "org.venture.passthrough", "--as", "local")
    (saves / "slot").write_text("second")
    command("play", "org.venture.passthrough", "--as", "local")
    copies = list(backups.glob("* automatic/private/files/slot"))
    assert len(copies) == 1 and copies[0].read_text() == "first"
    run("set", "steam-frame-passthrough", "on")  # legacy command remains usable
    assert run()["passthrough"] is True
# A command that needs nothing from Meta looks up no store pages, online too: any connection would come to this proxy.
with tempfile.TemporaryDirectory(prefix="venture-local-cli-") as temporary, socket.create_server(("127.0.0.1", 0)) as proxy:
    root = Path(temporary)
    (root / "settings.json").write_text(json.dumps({"checkForUpdates": False, "addGamesToSteam": False}))
    install = root / "games" / "org.venture.store" / "1"
    install.mkdir(parents=True)
    (install / "fixture.apk").write_bytes(b"base")
    (install / "plan.json").write_text(json.dumps({
        "appId": "1000000000000001", "binaryId": "2000000000000001", "package": "org.venture.store", "version": "1",
        "versionCode": 1, "files": [{"id": "2000000000000001", "name": "fixture.apk", "kind": "apk", "size": 4}],
    }))
    env = dict(os.environ, VENTURE_DATA_DIR=temporary, HTTPS_PROXY=f"http://127.0.0.1:{proxy.getsockname()[1]}")
    result = subprocess.run([binary, "--json", "uninstall", "org.venture.store", "--yes"], env=env,
                            capture_output=True, text=True, timeout=120)
    assert result.returncode == 0 and not install.exists(), result.stdout + result.stderr
    proxy.setblocking(False)
    try:
        connection, _ = proxy.accept()
    except BlockingIOError:
        pass
    else:
        connection.close()
        raise AssertionError("uninstalling a game connected to the network")
print("PASS saved mixed reality, PC audio, performance overlay and texture compression settings and actual launcher-to-child environment")
