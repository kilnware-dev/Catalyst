# Catalyst compiler

Catalyst is the C++ implementation of the Cinnabar compiler. Its first executable target uses LLVM and CLI11 installed through vcpkg.

The bootstrap compiler supports integer locals and returns, function parameters, C ABI declarations, string literals, and function calls. For example:

## Build

Requirements:

- CMake 3.25 or newer
- Ninja
- A C++23 compiler
- vcpkg, with `VCPKG_ROOT` set

Install LLVM, LLD on Windows, and CLI11 into the active classic-mode vcpkg triplet, then configure and build with:

```sh
cmake --preset debug
cmake --build .build/debug
```

The build produces the C++ seed compiler as `bootstrap.exe` and the Cinnabar compiler as `Catalyst.exe`. The `bootstrap` and `Catalyst` targets install their respective executables into `%KILNWARE_ROOT%\bin`. CMake requires `KILNWARE_ROOT` to be set.

## Compile a program

```cinnabar
extern "C" fn puts(const char* text);

fn main() -> i32 {
    puts("Hello world!");
    return 0;
}
```

Compile the included example on macOS or Linux:

```sh
./.build/debug/bootstrap ./examples/hello.cb
```

`include "file.cb";` registers another source with the target, while
`import "file.cb";` makes that registered file's exported declarations visible.
Quoted paths are searched beside the containing source first, then in each
`-I`/`--source-path` directory in command-line order. Module imports expose the
interfaces assembled by imports in the module body. Library registration with
`include <library>;` is parsed but library resolution and linking are not yet
implemented. A module name identifies an import interface; declarations keep
their namespace-qualified names, so this example uses `vector_types::Element`
and `size()` after importing `<std::vector>`.

On Windows:

```powershell
.\.build\debug\bootstrap.exe .\examples\hello.cb
```

From a Visual Studio Developer Command Prompt, compile and run the nested module
and class import example from the repository root:

```cmd
"%KILNWARE_ROOT%\bin\Catalyst.exe" examples\module_import.cb -o .build\module_import.exe
.build\module_import.exe
"%KILNWARE_ROOT%\bin\Catalyst.exe" examples\operator_assignment.cb -o .build\operator_assignment.exe
.build\operator_assignment.exe
```

By default, the compiler writes an executable beside the source file (`hello.exe` on Windows and `hello` on macOS or Linux). Pass `-o` to choose another output path:

```sh
./.build/debug/bootstrap ./examples/hello.cb -o ./hello
```

## Diagnostics

Diagnostics use a connected source frame by default. The first line keeps the `path(line,column): error ...` form so IDEs such as Visual Studio can navigate to the location. In a terminal, Catalyst colors the primary error span red and keeps the source and frame in the terminal's default foreground color.

Choose a rendering profile with `--diagnostics=rich`, `--diagnostics=compact`, `--diagnostics=plain`, or `--diagnostics=json`. Compact output contains only the IDE-compatible diagnostic line. Plain output uses an ASCII gutter. JSON emits one structured document when a diagnostic is reported.

Color is enabled automatically on terminals unless `NO_COLOR` is set. Use `--diagnostics-color=always` or `--diagnostics-color=never` to override that choice. `--diagnostics-width=<columns>` sets the source excerpt width, and `--diagnostics-ascii` selects ASCII frame characters. OSC 8 file links are enabled automatically in supported terminal emulators; `--diagnostics-hyperlinks=always` and `--diagnostics-hyperlinks=never` override detection.

Catalyst lowers programs to LLVM bitcode in memory, reads that bitcode back through LLVM's C++ API, and uses LLVM's native target backend to emit machine code. On Windows, it links executables in-process with LLD's COFF linker and uses the installed toolchain libraries from the environment; it does not launch `cl.exe`. On other platforms, it invokes the configured C++ toolchain's linker driver. Choose a `.bc` output path to keep the LLVM bitcode, or `.o`/`.obj` to write a native object file. Any other output path produces an executable for the host target.

## Self-hosting

`bootstrap/` contains the C++ seed compiler. `src/` contains Catalyst's Cinnabar implementation. Build/install each with `cmake --build .build/debug --target bootstrap` and `cmake --build .build/debug --target Catalyst`.

The Cinnabar implementation is currently a scaffold and is not yet a self-hosted compiler. Each milestone should be built with `bootstrap`, then the resulting `Catalyst` should be able to build the same sources.
