"""Exercise a large offline library through the real launcher and SDL renderer."""
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile


def run(root, view):
    report = root / f"report-{view}.json"
    env = dict(os.environ, VENTURE_DATA_DIR=str(root), SDL_VIDEO_DRIVER="dummy",
               SDL_RENDER_DRIVER="software", SDL_AUDIO_DRIVER="dummy")
    subprocess.run([sys.argv[1], "--offline", "--language", "en", "--smoke-size", "1380x880",
                    "--smoke-view", view, "--smoke-seconds", "2", "--smoke-report", str(report)],
                   env=env, check=True, timeout=45)
    result = json.loads(report.read_text(encoding="utf-8"))
    print(view, result)
    return result


with tempfile.TemporaryDirectory(prefix="venture-library-") as temporary:
    root = Path(temporary)
    account = dict(key="000000000001", accountId="7770000", signedIn=False)
    (root / "accounts").mkdir()
    (root / "accounts/index.json").write_text(json.dumps(
        dict(version=2, accounts=[account], primary=account["key"])))
    (root / "settings.json").write_text(json.dumps(
        dict(checkForUpdates=False, addGamesToSteam=False)))
    games = [dict(id=str(1000000000000000 + i), name=f"Game {i:04d}",
                  accountId=account["accountId"], owned=True) for i in range(537)]
    (root / "library.json").write_text(json.dumps(dict(version=1, games=games)))

    # A direct jump to the last, incomplete row should load its one cover
    # and skip all the covers between the first and last screens.
    art = root / "cache/art"
    art.mkdir(parents=True)
    image = (Path(__file__).parent / "data/steam-art.png").read_bytes()
    for game in games[100:400] + games[-1:]:
        (art / (game["id"] + ".image")).write_bytes(image)

    result = run(root, "library-end")
    assert result["games"] == len(games), result
    assert result["artworkTextures"] == 1, result
    assert result["artworkPrepared"] == 1, result
    # Bound real drawing work independently of the speed of the CI machine.
    assert 0 < result["drawVertices"] < 40000, result

    # A fully illustrated grid should decode slightly ahead of the viewport
    # without uploading those extra rows to SDL.
    for game in games:
        (art / (game["id"] + ".image")).write_bytes(image)
    result = run(root, "library")
    assert result["games"] == len(games), result
    assert 0 < result["artworkTextures"] < result["artworkPrepared"] < 48, result
    assert 0 < result["drawVertices"] < 40000, result

    # Paused jobs share the same images. Offscreen entries should use no
    # textures, text vertices or button geometry.
    jobs = [dict(appId=g["id"], name=g["name"], root=str(root / "games")) for g in games]
    (root / "downloads.json").write_text(json.dumps(dict(version=2, jobs=jobs)))
    result = run(root, "downloads")
    assert 0 < result["artworkTextures"] == result["artworkPrepared"] < 16, result

    # An installed game's cover follows its installation. The offline library
    # must still find it on the next start without a profile copy.
    (root / "downloads.json").unlink()
    title = games[0]["id"]
    install = root / "games/com.venture.cover/1"
    install.mkdir(parents=True)
    (install / "base.apk").write_bytes(b"fixture")
    (install / "plan.json").write_text(json.dumps(dict(
        appId=title, binaryId="45678", versionCode=1, package="com.venture.cover",
        files=[dict(id="45678", kind="apk", name="base.apk", size=7)])))
    (root / "library.json").write_text(json.dumps(dict(version=1, games=games[:1])))
    for _ in range(2):
        result = run(root, "library")
        assert result["installed"] == result["artworkTextures"] == 1, result
        assert (install / ".venture-cache/art" / (title + ".image")).read_bytes() == image
        assert not (art / (title + ".image")).exists()
        assert (art / (games[1]["id"] + ".image")).exists()
    assert 0 < result["drawVertices"] < 40000, result
