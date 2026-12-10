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

The executable is `.build/debug/Catalyst` (`Catalyst.exe` on Windows).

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
./.build/debug/Catalyst ./examples/hello.cb
```

`include "file.cb";` registers another source with the target, while
`import "file.cb";` makes that registered file's exported declarations visible.
Quoted paths are searched beside the containing source first, then in each
`-I`/`--source-path` directory in command-line order. Module imports expose the
interfaces assembled by imports in the module body. Library registration with
`include <library>;` is parsed but library resolution and linking are not yet
implemented.

On Windows:

```powershell
.\.build\debug\Catalyst.exe .\examples\hello.cb
```

To compile and run the module import example from the repository root:

```powershell
.\.build\debug\Catalyst.exe .\examples\module_import.cb -o .\.build\module_import.exe
.\.build\module_import.exe
```

By default, the compiler writes an executable beside the source file (`hello.exe` on Windows and `hello` on macOS or Linux). Pass `-o` to choose another output path:

```sh
./.build/debug/Catalyst ./examples/hello.cb -o ./hello
```

## Diagnostics

Diagnostics use a connected source frame by default. The first line keeps the `path(line,column): error ...` form so IDEs such as Visual Studio can navigate to the location. In a terminal, Catalyst colors the primary error span red and keeps the source and frame in the terminal's default foreground color.

Choose a rendering profile with `--diagnostics=rich`, `--diagnostics=compact`, `--diagnostics=plain`, or `--diagnostics=json`. Compact output contains only the IDE-compatible diagnostic line. Plain output uses an ASCII gutter. JSON emits one structured document when a diagnostic is reported.

Color is enabled automatically on terminals unless `NO_COLOR` is set. Use `--diagnostics-color=always` or `--diagnostics-color=never` to override that choice. `--diagnostics-width=<columns>` sets the source excerpt width, and `--diagnostics-ascii` selects ASCII frame characters. OSC 8 file links are enabled automatically in supported terminal emulators; `--diagnostics-hyperlinks=always` and `--diagnostics-hyperlinks=never` override detection.

Catalyst lowers programs to LLVM bitcode in memory, reads that bitcode back through LLVM's C++ API, and uses LLVM's native target backend to emit machine code. On Windows, it links executables in-process with LLD's COFF linker and uses the installed toolchain libraries from the environment; it does not launch `cl.exe`. On other platforms, it invokes the configured C++ toolchain's linker driver. Choose a `.bc` output path to keep the LLVM bitcode, or `.o`/`.obj` to write a native object file. Any other output path produces an executable for the host target.

## Bootstrapping `cb`

`src/` is the source tree for the compiler written in Cinnabar. It is intentionally separate from `bootstrap/`, which remains the C++ seed used to build the self-hosted compiler as the language gains the features needed for bootstrapping.

Build the current Cinnabar entry point with the C++ seed using:

```sh
cmake --build .build/debug --target CinnabarBootstrap
```

This writes `.build/debug/cinnabar-bootstrap` (with the platform executable suffix). The current entry point is only a smoke program; the next bootstrap work is to add source-file input and a lexer in Cinnabar.
