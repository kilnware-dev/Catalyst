# Catalyst compiler

Catalyst is the C++ seed compiler for Cinnabar. The seed compiler lives under `bootstrap/` and links to LLVM directly. The future self-hosted Cinnabar compiler, `cb`, belongs under `src/`.

The seed currently handles parameterless functions, integer locals initialized by integer literals, and returns of integer literals or locals. It supports `i08`, `i16`, `i32`, `i64`, `u08`, `u16`, `u32`, `u64`, `usize`, and `ptrdiff`. Integer widths, signedness, and literal range checks are described in one shared type table. Floating-point types, calls, arithmetic, and user-defined types are not implemented yet.

Catalyst writes LLVM bitcode (`.bc`) directly through LLVM's C++ API. It does not invoke Clang or write an intermediate textual LLVM IR file.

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

By default, the compiler writes `hello.bc` beside the source file. Use `-o` to choose another output path:

```sh
./.build/bootstrap-debug/Catalyst ./examples/hello.cb -o ./hello.bc
```

The output is LLVM bitcode for the host target. A later toolchain step can turn it into an object file or executable.

## Bootstrapping `cb`

`src/` is the source tree for the compiler written in Cinnabar. It is intentionally separate from `bootstrap/`, which remains the C++ seed used to build the self-hosted compiler as Cinnabar gains the required language features.
