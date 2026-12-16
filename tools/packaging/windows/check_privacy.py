"""Exercise the installer preferences against the packaged launcher in isolation."""
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile


with tempfile.TemporaryDirectory() as data:
    settings = Path(data) / "settings.json"

    def apply(updates, imports):
        return subprocess.run([sys.argv[1], "--setup-privacy", updates, imports],
                              env=dict(os.environ, VENTURE_DATA_DIR=data), timeout=30).returncode

    if apply("0", "0") or settings.exists():
        sys.exit("Default installation changed settings")
    if apply("1", "0") or json.loads(settings.read_text()) != {"checkForUpdates": False}:
        sys.exit("Update opt-out failed")
    settings.write_text('{"checkForUpdates":false,"theme":"dark"}')
    if apply("0", "1") or json.loads(settings.read_text()) != {
            "checkForUpdates": False, "lookupImportsOnline": False, "theme": "dark"}:
        sys.exit("Import opt-out did not preserve existing settings")
    settings.write_text("{")
    if not apply("1", "1") or settings.read_text() != "{":
        sys.exit("Damaged preferences were overwritten")
