"""Change half the code of a previously cached guest and reuse it on new CPUs."""
import os
import subprocess
import sys
import tempfile


def main(binary):
    with tempfile.TemporaryDirectory(prefix="venture-replacements-") as directory:
        for phase in ("seed", "change", "reopen"):
            env = dict(os.environ, VENTURE_JIT_PTC_DIR=directory, VENTURE_TEST_REPLACEMENT=phase)
            subprocess.run([binary, "--test-case=A64 portable replacement across CPUs", "--no-skip=true"],
                           env=env, check=True)


if __name__ == "__main__":
    main(sys.argv[1])
