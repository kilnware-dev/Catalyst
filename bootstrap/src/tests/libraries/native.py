"""Run with actual LLVM/LLD-backed Crucible; static and implicit shared libraries."""
import os
import pathlib
import subprocess
import sys
import tempfile

exe = pathlib.Path(sys.argv[1]).resolve()
with tempfile.TemporaryDirectory(prefix="crucible-native-lib-") as name:
    root = pathlib.Path(name)
    (root / "math.cb").write_text('module math { include "arithmetic.cb"; import "arithmetic.cb"; }')
    (root / "arithmetic.cb").write_text('export fn add(i32 a, i32 b) -> i32 { return a + b; }')
    (root / "app.cb").write_text('include <math>; import <math>; fn main() -> i32 { return add(2, 3); }')
    for kind in ("static", "shared"):
        (root / "cinnabar.yaml").write_text(f'version: "12-2026"\ndefault_target: math\ntargets:\n  math:\n    type: {kind}\n    entry: math.cb\n  app:\n    entry: app.cb\n')
        result = subprocess.run([str(exe)], cwd=root, input="build math\nbuild app\nrun app\nexit\n", capture_output=True, text=True, timeout=120)
        assert result.returncode == 0 and "process exited 5" in result.stdout, (result.stdout,result.stderr)
        assert b"math::add(i32;i32)->i32" in (root / ".build/debug/math/math.cbi").read_bytes()
        print("PASS native "+kind+" library and Cinnabar module import")

with tempfile.TemporaryDirectory(prefix="crucible-native-rich-") as name:
    root = pathlib.Path(name)
    (root / "library.cb").write_text('module data { include "api.cb"; import "api.cb"; }')
    (root / "api.cb").write_text('export class Marker {} export template<typename T> fn identity(T x) -> T { return x; } export fn answer() -> i32 { return 7; }')
    (root / "app.cb").write_text('include <data>; import <data>; fn main() -> i32 { i32 x = answer(); return identity(x); }')
    (root / "cinnabar.yaml").write_text('version: "2026.12"\ndefault_target: app\ntargets:\n  data:\n    type: static\n    entry: library.cb\n  app:\n    entry: app.cb\n')
    commands = "build app\nrun app\nprofile release\nbuild app\nrun app\nexit\n"
    result = subprocess.run([str(exe)],cwd=root,input=commands,capture_output=True,text=True,timeout=120)
    assert result.returncode == 0 and result.stdout.count("process exited 7") == 2, (result.stdout,result.stderr)
    for profile in ("debug","release"):
        assert (root / ".build" / profile / "data" / "data.cbi").read_bytes().startswith(b"CINNABAR-CBI-5\n")
    print("PASS native rich CBI and profile isolation")

with tempfile.TemporaryDirectory(prefix="crucible-native-c-") as name:
    root=pathlib.Path(name)
    (root/"main.cb").write_text('include "native.c"; extern "C" fn answer() -> i32; fn main() -> i32 { return answer(); }')
    (root/"native.c").write_text('int answer(void) { return 7; }')
    (root/"cinnabar.yaml").write_text('version: "2026.12"\nfrontends:\n  .c: clang\ntargets:\n  app:\n    entry: main.cb\n')
    result=subprocess.run([str(exe)],cwd=root,input="trust frontends\nbuild app\nrun app\nexit\n",capture_output=True,text=True,timeout=120)
    assert result.returncode==0 and "process exited 7" in result.stdout,(result.stdout,result.stderr)
    print("PASS native registered C source compiled by clang")

# Compile C and C++ into a Cinnabar static library, consume via CBI and call it.
with tempfile.TemporaryDirectory(prefix="crucible-native-mixed-") as name:
    root=pathlib.Path(name)
    (root/"native").mkdir()
    (root/"native/value.h").write_text('#define VALUE 5\n')
    (root/"native/a.c").write_text('#include "value.h"\nint c_value(void) { return VALUE; }\n')
    (root/"native/b.cpp").write_text('#include <string>\nextern "C" int cpp_value() { return static_cast<int>(std::string("abc").size()); }\n')
    (root/"library.cb").write_text('module mixed { include "api.cb"; import "api.cb"; }')
    (root/"api.cb").write_text('extern "C" fn c_value() -> i32; extern "C" fn cpp_value() -> i32; export fn value() -> i32 { return c_value() + cpp_value(); }')
    (root/"app.cb").write_text('include <mixed>; import <mixed>; fn main() -> i32 { return value(); }')
    (root/"cinnabar.yaml").write_text('version: "2026.12"\nfrontends:\n  .c: clang\n  .cpp: clang++\ndefault_target: app\ntargets:\n  mixed:\n    type: static\n    entry: library.cb\n    sources:\n      - native\n    include-paths:\n      - native\n  app:\n    entry: app.cb\n')
    result=subprocess.run([str(exe)],cwd=root,input="trust frontends\nbuild mixed\nbuild app\nrun app\nexit\n",capture_output=True,text=True,timeout=120)
    assert result.returncode==0 and "process exited 8" in result.stdout,(result.stdout,result.stderr)
    print("PASS native C/C++ sources in static Cinnabar library, consumed by CBI")

# The standard library must be consumed through its generated CBI and archive.
if sys.platform.startswith("linux") or os.name == "nt":
    import shutil
    with tempfile.TemporaryDirectory(prefix="crucible-native-std-") as name:
        root = pathlib.Path(name)
        repo = pathlib.Path(__file__).resolve().parents[4]
        shutil.copytree(repo / "libs/std", root / "std")
        shutil.copytree(repo / "libs/cbrt", root / "cbrt")
        if os.name == "nt":
            shutil.copytree(repo / "libs/windows", root / "windows")
        source = (repo / "tests/containers/bytes.cb").read_text()
        (root / "app.cb").write_text(source)
        (root / "cinnabar.yaml").write_text('version: "2026.12"\ndefault_target: app\ntargets:\n  std:\n    type: library-interface\n    entry: std/main.cb\n  cbrt:\n    type: static\n    entry: cbrt/main.cb\n  app:\n    entry: app.cb\n')
        if os.name == "nt":
            with (root / "cinnabar.yaml").open("a") as manifest:
                manifest.write("  windows:\n    type: static\n    entry: windows/main.cb\n")
        result = subprocess.run([str(exe)], cwd=root, input="build cbrt\nbuild std\nbuild app\nrun app\nexit\n", capture_output=True, text=True, timeout=120)
        assert result.returncode == 0 and "process exited 0" in result.stdout and "ok" in result.stdout.splitlines(), (result.stdout, result.stderr)
        output = root / ".build/debug/std"
        assert (output / "std.cbi").is_file()
        assert not any(p.suffix in (".lib", ".a") for p in output.iterdir())
        assert any(p.suffix in (".lib", ".a") for p in (root / ".build/debug/cbrt").iterdir())
        print("PASS independent std interface and cbrt archive")

# A linked implementation supplies the layout of an exported forward declaration.
with tempfile.TemporaryDirectory(prefix="crucible-type-completion-") as name:
    root = pathlib.Path(name)
    (root / "api.cb").write_text('module api { include "decl.cb"; import "decl.cb"; }')
    (root / "decl.cb").write_text('export class Handle;')
    (root / "runtime.cb").write_text('include <api>; module runtime { include "impl.cb"; import "impl.cb"; }')
    (root / "impl.cb").write_text('import <api>; export class Handle { i32 value; }')
    (root / "app.cb").write_text('include <api>; import <api>; fn main() -> i32 { return (i32)sizeof(Handle); }')
    (root / "cinnabar.yaml").write_text('version: "2026.12"\ndefault_target: app\ntargets:\n  api:\n    type: library-interface\n    entry: api.cb\n  runtime:\n    type: static\n    entry: runtime.cb\n  app:\n    entry: app.cb\n    link-targets:\n      - runtime\n')
    result = subprocess.run([str(exe)], cwd=root, input="build app\nrun app\nexit\n", capture_output=True, text=True, timeout=120)
    assert result.returncode == 0 and "process exited 4" in result.stdout, (result.stdout, result.stderr)
    print("PASS linked runtime type completion")

# A named concept is preserved even in an interface exporting no functions.
with tempfile.TemporaryDirectory(prefix="crucible-named-concept-") as name:
    root = pathlib.Path(name)
    (root / "library.cb").write_text('module constraints { include "api.cb"; import "api.cb"; }')
    (root / "api.cb").write_text('export template<T> concept readable { fn T::read(this) -> i32; }')
    (root / "app.cb").write_text('include <constraints>; import <constraints>; class Value { fn read(this) -> i32 { return 7; } } template<typename T> requires readable<T> fn apply(T& value) -> i32 { return value.read(); } fn main() -> i32 { Value value; return apply(value); }')
    (root / "cinnabar.yaml").write_text('version: "2026.12"\ndefault_target: app\ntargets:\n  constraints:\n    type: library-interface\n    entry: library.cb\n  app:\n    entry: app.cb\n')
    result = subprocess.run([str(exe)], cwd=root, input="build constraints\nbuild app\nrun app\nexit\n", capture_output=True, text=True, timeout=120)
    assert result.returncode == 0 and "process exited 7" in result.stdout, (result.stdout, result.stderr)
    assert (root / ".build/debug/constraints/constraints.cbi").read_bytes().startswith(b"CINNABAR-CBI-5\n")
    print("PASS exported named concept through CBI")
