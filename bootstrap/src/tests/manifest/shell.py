"""Interactive frontend integration; no daemon socket required.
Run: python shell.py /path/to/Catalyst [--native]
"""
import os
import pathlib
import subprocess
import sys
import tempfile
import time

exe = pathlib.Path(sys.argv[1]).resolve()
with tempfile.TemporaryDirectory(prefix="catalyst-shell-test-") as directory:
    root = pathlib.Path(directory)
    source = pathlib.Path(__file__).parent
    for name in ("cinnabar.yaml", "main.cb"):
        (root / name).write_bytes((source / name).read_bytes())
    env = os.environ.copy()
    env.update(TMPDIR=str(root), TEMP=str(root), TMP=str(root))
    commands = "list\nrun list\ncheck app\ncheck app-ir\nstats app\n"
    if "--native" in sys.argv[2:]:
        commands += "build app-ir\nbuild app\nrun app\n"
    commands += "exit\n"
    result = subprocess.run([str(exe), str(root / "cinnabar.yaml")], input=commands,
                            capture_output=True, text=True, env=env, timeout=60)
    assert result.returncode == 0, (result.stdout, result.stderr)
    assert "Catalyst" in result.stdout and "Example 0.1.0" in result.stdout
    assert "app-ir  llvm-ir" in result.stdout
    assert "state=ready" in result.stdout
    assert "validation_count=1" in result.stdout
    assert "Catalyst:" not in result.stderr, result.stderr
    if "--native" in sys.argv[2:]:
        assert (root / ".build/debug/app-ir/app-ir.ll").is_file()
        assert (root / ".build/debug/app" / ("app.exe" if os.name == "nt" else "app")).is_file()
        assert "process exited 0" in result.stdout
    print("PASS manifest shell: target listing, checking, cached status" +
          (", native build and run" if "--native" in sys.argv[2:] else ""))

    # Keep stdin open like a real interactive shell, then edit on disk.
    log = root / "shell.log"
    with log.open("w", encoding="utf-8") as output:
        process = subprocess.Popen([str(exe), str(root / "cinnabar.yaml")], stdin=subprocess.PIPE,
                                   stdout=output, stderr=output, env=env, text=True)
        def wait_for(needle, old_count=0):
            deadline = time.monotonic() + 10
            while time.monotonic() < deadline:
                text = log.read_text(encoding="utf-8", errors="replace")
                if text.count(needle) > old_count:
                    return text
                if process.poll() is not None:
                    raise AssertionError(text)
                time.sleep(.05)
            raise AssertionError("background diagnostic not observed: " + needle)
        try:
            completion = " compiled" if "--native" in sys.argv[2:] or "--marker" in sys.argv[2:] else " checked"
            checked = wait_for(completion)
            (root / "main.cb").write_text("fn main() -> i32 { return 0 }")
            wait_for(" failed")
            (root / "main.cb").write_bytes((source / "main.cb").read_bytes())
            wait_for(completion, checked.count(completion))
            process.stdin.write("exit\n")
            process.stdin.flush()
            assert process.wait(timeout=10) == 0
        finally:
            if process.poll() is None:
                process.terminate()
                process.wait(timeout=10)
        print("PASS manifest shell: automatic disk diagnostics and recovery")

# Only the manifest may be passed at startup, and omission uses cwd.
with tempfile.TemporaryDirectory(prefix="catalyst-default-manifest-") as directory:
    root = pathlib.Path(directory)
    (root / "cinnabar.yaml").write_text('version: "12-2026"\ntargets:\n  app:\n    entry: main.cb\n')
    (root / "main.cb").write_text('fn main() -> i32 { return 0; }')
    result = subprocess.run([str(exe)], cwd=root, input="list\nexit\n", capture_output=True, text=True, timeout=30)
    assert result.returncode == 0 and "app  executable" in result.stdout, result
    for args in (["main.cb"], ["--emit", "llvm-ir"], ["daemon", "start"], ["cinnabar.yaml", "--stats"]):
        result = subprocess.run([str(exe), *args], cwd=root, capture_output=True, text=True, timeout=10)
        assert result.returncode != 0 and "Usage:" in result.stderr, result
    print("PASS manifest-only startup and cwd default")

with tempfile.TemporaryDirectory(prefix="catalyst-vcpkg-provider-") as directory:
    root = pathlib.Path(directory)
    for name, contents in {
        "vcpkg/installed/vcpkg/info/zlib_1.3_x64-windows.list": "x64-windows/lib/zlib.lib\nx64-windows/bin/zlib1.dll\n",
        "vcpkg/installed/x64-windows/lib/zlib.lib": "native placeholder",
        "vcpkg/installed/x64-windows/bin/zlib1.dll": "runtime placeholder",
        "binding.cb": 'module compression { include "api.cb"; import "api.cb"; }',
        "api.cb": 'export extern "C" fn compressBound(u32 length) -> u32;',
        "main.cb": 'include <zlib>; import <compression>; fn main() -> u32 { return compressBound(1); }',
        "cinnabar.yaml": 'version: "12-2026"\nproviders:\n  - missing\n  - type: vcpkg\n    path: vcpkg/installed/x64-windows\ndefault_target: app\ntargets:\n  app:\n    entry: main.cb\n  zlib:\n    type: library-interface\n    entry: binding.cb\n',
    }.items():
        path = root / name
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(contents)
    # The fixture contains marker bytes, not real native libraries. Only
    # check the application; the binding itself must produce a real CBI.
    result = subprocess.run([str(exe)], cwd=root, input="check app\nexit\n", capture_output=True, text=True, timeout=30)
    assert result.returncode == 0, result
    assert (root / ".build/debug/zlib/zlib.cbi").is_file(), result
    assert "state=ready" in result.stdout and "error" not in result.stdout.lower(), result
    print("PASS automatic vcpkg interface generation and application semantic check")

with tempfile.TemporaryDirectory(prefix="catalyst-profiles-") as directory:
    root = pathlib.Path(directory)
    (root / "dependencies").mkdir()
    (root / "dependencies/api.cb").write_text('export fn value() -> i32 { return 0; }')
    (root / "main.cb").write_text('include "api.cb"; import "api.cb"; fn main() -> i32 { return value(); }')
    (root / "cinnabar.yaml").write_text('version: "2026.12"\ndefaults:\n  profile: debug\nprofiles:\n  debug:\n    optimization: O0\n  release:\n    optimization: O2\nproviders: []\ntargets:\n  app:\n    entry: main.cb\n    source-paths:\n      - dependencies\n')
    commands = "check app\nprofile release\ncheck app\nprofile list\n"
    if "--native" in sys.argv[2:]:
        commands += "build app\nprofile debug\nbuild app\n"
    result = subprocess.run([str(exe)],cwd=root,input=commands+"exit\n",capture_output=True,text=True,timeout=60)
    assert result.returncode == 0 and result.stdout.count("state=ready code=0") >= 2, result
    assert "release O2 [active]" in result.stdout, result
    if "--native" in sys.argv[2:]:
        for profile in ("debug","release"):
            assert (root / ".build" / profile / "app" / ("app.exe" if os.name == "nt" else "app")).is_file()
    print("PASS source search directory and live profile switch")

with tempfile.TemporaryDirectory(prefix="catalyst-provider-platform-") as directory:
    root = pathlib.Path(directory)
    (root / "libraries/math").mkdir(parents=True)
    (root / "libraries/math/main.cb").write_text('module mathematics { include "api.cb"; import "api.cb"; }')
    (root / "libraries/math/api.cb").write_text('export fn answer() -> i32 { return 7; }')
    (root / "main.cb").write_text('include <math>; import <mathematics>; fn main() -> i32 { return answer(); }')
    (root / "cinnabar.yaml").write_text('version: "2026.12"\noutput-directory: output\nplatforms:\n  host:\n    triple: host\n  alternate:\n    triple: host\n  incompatible:\n    triple: not-a-native-triple\nproviders:\n  - type: directory\n    path: libraries\ntargets:\n  app:\n    entry: main.cb\n')
    commands="check app\nplatform incompatible\nplatform alternate\ncheck app\nplatform list\n"
    if "--native" in sys.argv[2:]: commands+="build app\n"
    result=subprocess.run([str(exe)],cwd=root,input=commands+"exit\n",capture_output=True,text=True,timeout=60)
    assert result.returncode==0 and result.stdout.count("state=ready code=0")>=2,result
    assert "unsupported platform triple" in result.stderr and "alternate host [active]" in result.stdout,result
    assert str(root/"output"/"debug") in result.stdout,result
    if "--native" in sys.argv[2:]: assert (root/"output"/"debug"/"app"/("app.exe" if os.name=="nt" else "app")).is_file()
    print("PASS directory provider, source library, platform switching, custom output root")

with tempfile.TemporaryDirectory(prefix="catalyst-extension-dispatch-") as directory:
    root = pathlib.Path(directory)
    (root / "main.cb").write_text('include "helper.cc"; extern "C" fn answer() -> i32; fn main() -> i32 { return answer(); }')
    (root / "helper.cc").write_text('extern "C" int answer() { return 7; }')
    (root / "cinnabar.yaml").write_text('version: "2026.12"\nfrontends:\n  .cc: clang++\ntargets:\n  app:\n    entry: main.cb\n')
    result = subprocess.run([str(exe)],cwd=root,input="check app\nexit\n",capture_output=True,text=True,timeout=30)
    assert result.returncode==0 and "state=ready code=0" in result.stdout, result
    print("PASS extension mapping for a non-C foreign translation unit")

with tempfile.TemporaryDirectory(prefix="catalyst-native-sources-") as directory:
    root = pathlib.Path(directory)
    (root / "native").mkdir()
    (root / "main.cb").write_text('extern "C" fn answer() -> i32; fn main() -> i32 { return answer(); }')
    (root / "native/answer.cpp").write_text('extern "C" int answer() { return 7; }')
    (root / "native/extra.c").write_text('int extra(void) { return 0; }')
    (root / "native/config.h").write_text('#define ANSWER 7')
    (root / "cinnabar.yaml").write_text('version: "2026.12"\nfrontends:\n  .c: clang\n  .cpp: clang++\ntargets:\n  app:\n    entry: main.cb\n    sources:\n      - native\n    include-paths:\n      - native\n')
    result = subprocess.run([str(exe)],cwd=root,input="check app\nexit\n",capture_output=True,text=True,timeout=30)
    assert result.returncode==0 and "state=ready code=0" in result.stdout, result
    print("PASS mixed C/C++ target sources without Cinnabar source inclusion")

# Marker emitter or native backend required for actual library publication.
if "--native" in sys.argv[2:] or "--marker" in sys.argv[2:]:
    with tempfile.TemporaryDirectory(prefix="catalyst-build-graph-") as directory:
        root=pathlib.Path(directory)
        for name, contents in {
            "zzz.cb": 'module zzz { include "zzz_api.cb"; import "zzz_api.cb"; }',
            "zzz_api.cb": 'export fn baseValue() -> i32 { return 7; }',
            "aaa.cb": 'include <zzz>; module aaa { include "aaa_api.cb"; import "aaa_api.cb"; }',
            "aaa_api.cb": 'import <zzz>; export fn value() -> i32 { return baseValue(); }',
            "main.cb": 'include <aaa>; import <aaa>; fn main() -> i32 { return value(); }',
            "cinnabar.yaml": 'version: "2026.12"\ndefault_target: app\ntargets:\n  aaa:\n    type: static\n    entry: aaa.cb\n  zzz:\n    type: static\n    entry: zzz.cb\n  app:\n    entry: main.cb\n',
        }.items():(root/name).write_text(contents)
        result=subprocess.run([str(exe)],cwd=root,input="check app\nexit\n",capture_output=True,text=True,timeout=60)
        assert result.returncode==0 and "state=ready code=0" in result.stdout,result
        for library in ("aaa","zzz"):assert (root/".build"/"debug"/library/(library+".cbi")).is_file(),result
        assert result.stdout.find(str(root/".build/debug/zzz")) < result.stdout.find(str(root/".build/debug/aaa")),result
        print("PASS library graph schedules dependencies before consumers, independent of target name")
