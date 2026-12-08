# Catalyst compiler

Catalyst is the C++ implementation of the Cinnabar compiler. Its first executable target uses the LLVM toolchain installed through vcpkg.

The bootstrap compiler supports integer locals and returns, function parameters, C ABI declarations, string literals, and function calls. For example:

## Build

Requirements:

- CMake 3.25 or newer
- Ninja
- A C++23 compiler
- vcpkg, with `VCPKG_ROOT` set

Install LLVM into the active classic-mode vcpkg triplet, then configure and build with:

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

On Windows:

```powershell
.\.build\debug\Catalyst.exe .\examples\hello.cb
```

By default, the compiler writes an executable beside the source file (`hello.exe` on Windows and `hello` on macOS or Linux). Pass `-o` to choose another output path:

```sh
./.build/debug/Catalyst ./examples/hello.cb -o ./hello
```

Catalyst lowers programs to LLVM bitcode in memory, reads that bitcode back through LLVM's C++ API, and uses LLVM's native target backend to emit machine code. On Windows, it links executables in-process with LLD's COFF linker and uses the installed toolchain libraries from the environment; it does not launch `cl.exe`. On other platforms, it invokes the configured C++ toolchain's linker driver. Choose a `.bc` output path to keep the LLVM bitcode, or `.o`/`.obj` to write a native object file. Any other output path produces an executable for the host target.

## Bootstrapping `cb`

`src/` is the source tree for the compiler written in Cinnabar. It is intentionally separate from `bootstrap/`, which remains the C++ seed used to build the self-hosted compiler as the language gains the features needed for bootstrapping.
