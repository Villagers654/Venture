"""Exercise the installer preferences against the packaged launcher in isolation."""
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile


with tempfile.TemporaryDirectory() as data:
    settings = Path(data) / "settings.json"

    def disable_lookups():
        return subprocess.run([sys.argv[1], "--setup-offline-imports"],
                              env=dict(os.environ, VENTURE_DATA_DIR=data), timeout=30).returncode

    if disable_lookups() or json.loads(settings.read_text()) != {"lookupImportsOnline": False}:
        sys.exit("Import opt-out failed")
    settings.write_text('{"checkForUpdates":false,"theme":"dark"}')
    if disable_lookups() or json.loads(settings.read_text()) != {
            "checkForUpdates": False, "lookupImportsOnline": False, "theme": "dark"}:
        sys.exit("Import opt-out did not preserve existing settings")
    settings.write_text("{")
    if not disable_lookups() or settings.read_text() != "{":
        sys.exit("Damaged preferences were overwritten")
