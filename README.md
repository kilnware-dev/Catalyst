# Catalyst

Catalyst is the C++ seed compiler for Cinnabar. The seed compiler lives in `bootstrap/`; the planned self-hosted compiler, `cb`, will live in `src/`.

## Language specification and implementation status

The Cinnabar language specification is a working draft and describes a broader language than the seed compiler implements. This README documents the current compiler; it is not a replacement for the language specification.

The seed currently accepts parameterless functions with integer return types, integer locals initialized by integer literals, and returns of integer literals or local variables. Its integer type table includes `i08`, `i16`, `i32`, `i64`, `u08`, `u16`, `u32`, `u64`, `usize`, and `ptrdiff`. It checks that supported integer literals fit their declared type.

Function parameters, function calls, arithmetic expressions, negative integer literals, floating-point values, and user-defined types are not implemented in the seed. The language specification includes a wider set of types and constructs; their presence there does not imply seed compiler support.

## Build

Requirements:

- CMake 3.25 or newer
- Ninja
- A C++23 compiler
- vcpkg with `VCPKG_ROOT` set and LLVM installed for the active triplet

Configure and build the debug preset:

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

`src/` is reserved for the compiler written in Cinnabar. The C++ implementation in `bootstrap/` remains the seed used to build it as the language gains the required features.
