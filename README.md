# Catalyst compiler

Catalyst is the C++ implementation of the Cinnabar compiler. Its first executable target uses the LLVM toolchain installed through vcpkg.

The initial supported program is a parameterless `i32` function with `i32` locals initialized from integer literals and one return of an integer literal or local:

## Build

Requirements:

- CMake 3.25 or newer
- Ninja
- A C++23 compiler
- vcpkg, with `VCPKG_ROOT` set

Install LLVM into the active classic-mode vcpkg triplet, then configure and build with:

```sh
cmake --preset debug
cmake --build .build/bootstrap-debug
```

The executable is `.build/bootstrap-debug/Catalyst` (`Catalyst.exe` on Windows).

## Compile a program

```cinnabar
fn main() -> i32 {
    i32 status = 0;
    return status;
}
```

Compile the included example on macOS or Linux:

```sh
./.build/bootstrap-debug/Catalyst ./examples/hello.cb
```

On Windows:

```powershell
.\.build\bootstrap-debug\Catalyst.exe .\examples\hello.cb
```

By default, the compiler writes an executable beside the source file (`hello.exe` on Windows and `hello` on macOS or Linux). Pass `-o` to choose another output path:

```sh
./.build/bootstrap-debug/Catalyst ./examples/hello.cb -o ./hello
```

Catalyst lowers programs to LLVM bitcode in memory, reads that bitcode back through LLVM's C++ API, and uses LLVM's native target backend to emit machine code. It invokes the configured C++ toolchain's linker driver to create an executable; it does not invoke Clang to compile source or transform bitcode. Choose a `.bc` output path to keep the LLVM bitcode, or `.o`/`.obj` to write a native object file. Any other output path produces an executable for the host target.

## Bootstrapping `cb`

`src/` is the source tree for the compiler written in Cinnabar. It is intentionally separate from `bootstrap/`, which remains the C++ seed used to build the self-hosted compiler as the language gains the features needed for bootstrapping.
