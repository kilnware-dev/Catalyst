"""Exercise the actual foreground daemon and framed local IPC.

Run: python integration.py /path/to/Catalyst [--native]
Use --native only with a real LLVM/LLD-backed compiler.
"""
import os
import pathlib
import re
import subprocess
import sys
import tempfile
import time

exe = pathlib.Path(sys.argv[1]).resolve()
native = "--native" in sys.argv[2:]
with tempfile.TemporaryDirectory(prefix="catalyst-it-") as directory:
    root = pathlib.Path(directory)
    env = os.environ.copy()
    # Linux Unix-domain socket path must be short; private temp root for test.
    env.update(TMPDIR=str(root), TEMP=str(root), TMP=str(root))
    entry = root / "main.cb"
    sibling = root / "sibling.cb"
    editor = root / "unsaved.txt"
    good = 'fn main() -> i32 { return 0; }'
    bad = 'fn main() -> i32 { return 0 }'
    entry.write_text(good)

    def cli(*args):
        return subprocess.run([str(exe), *map(str, args)], env=env,
                              capture_output=True, text=True, timeout=30)

    def call(*args, expected=0):
        result = cli(*args)
        assert result.returncode == expected, (args, result.returncode, result.stdout, result.stderr)
        return result.stdout

    def revision(output):
        return re.search(r"revision=(\d+)", output).group(1)

    def ready(previous=None, code=0):
        deadline = time.monotonic() + 10
        while time.monotonic() < deadline:
            result = cli("daemon", "stats", "test")
            if ("state=ready" in result.stdout and
                    (previous is None or revision(result.stdout) != previous)):
                assert result.returncode == code, (result.stdout, result.stderr)
                return result.stdout
            time.sleep(.05)
        raise AssertionError("automatic background validation did not publish")

    def start():
        process = subprocess.Popen([str(exe), "daemon", "start"], env=env,
                                   stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
        for _ in range(100):
            if cli("daemon", "status").returncode == 0:
                return process
            if process.poll() is not None:
                raise RuntimeError(process.communicate())
            time.sleep(.05)
        process.kill()
        raise RuntimeError("daemon did not start")

    daemon = start()
    try:
        # Same-user duplicate server must be rejected.
        assert cli("daemon", "start").returncode != 0
        opened = call("daemon", "open", "test", entry)
        initial = ready()
        rev = revision(initial)
        assert revision(opened) == rev
        assert "files parsed: 1" in initial
        entry.write_text(bad)
        invalid = ready(rev, 1)
        assert "unexpected" in invalid.lower()
        invalid_rev = revision(invalid)
        entry.write_text(good)
        latest = ready(invalid_rev)
        rev = revision(latest)
        # Editor content is independent of disk and stale mutations rejected.
        editor.write_text(bad)
        updated = call("daemon", "update", "test", rev, entry, 1, editor)
        updated_rev = revision(updated)
        assert cli("daemon", "update", "test", rev, entry, 2, editor).returncode == 2
        assert cli("daemon", "update", "test", updated_rev, entry, 3, editor).returncode == 2
        ready(code=1)
        editor.write_text(good)
        second = call("daemon", "update", "test", updated_rev, entry, 2, editor)
        third = call("daemon", "close-document", "test", revision(second), entry, 3)
        latest = ready()
        assert revision(third) == revision(latest)
        # A missing include becomes valid after disk creation, and invalid
        # again on deletion, without a manual check/build.
        entry.write_text('include "sibling.cb"; ' + good)
        missing = ready(revision(latest), 1)
        sibling.write_text('fn helper() -> i32 { return 1; }')
        registered = ready(revision(missing))
        assert "files parsed: 2" in registered
        sibling.unlink()
        removed = ready(revision(registered), 1)
        entry.write_text(good)
        final = ready(revision(removed))
        assert "files parsed: 1" in final
        assert call("check", "test", revision(final)).startswith("revision=")
        if native:
            artifact = call("build", "test", revision(final))
            assert "artifact=" in artifact
            second_build = call("build", "test", revision(final))
            assert re.search(r"artifact=(.+)", artifact).group(1) == re.search(r"artifact=(.+)", second_build).group(1)
            call("run", "test", revision(final))
            entry.write_text(bad)
            failed = ready(revision(final), 1)
            result = cli("run", "test", revision(failed))
            assert result.returncode != 0 and "artifact=" not in result.stdout
        call("daemon", "stop")
        assert daemon.wait(timeout=10) == 0
    finally:
        if daemon.poll() is None:
            daemon.terminate()
            daemon.wait(timeout=10)
        out, err = daemon.communicate()
        print(out, err)
    # Restart establishes a new process and does not restore stale projects.
    restarted = start()
    try:
        assert cli("daemon", "stats", "test").returncode == 2
        call("daemon", "stop")
        assert restarted.wait(timeout=10) == 0
    finally:
        if restarted.poll() is None:
            restarted.terminate()
            restarted.wait(timeout=10)
    print("PASS daemon integration: background diagnostics, stale updates, overlays, registration, stop/restart")
