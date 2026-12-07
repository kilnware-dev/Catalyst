# Catalyst Compiler

Catalyst is the C++ implementation of the Cinnabar compiler. Its first executable target uses the LLVM toolchain installed through vcpkg.

## Build

Set `VCPKG_ROOT` to the existing vcpkg checkout containing the `llvm` package. From an x64 Visual Studio Developer Command Prompt:

```powershell
cmake --preset debug
cmake --build .build/debug-ninja-x64
```

The compiler is `.build/debug-ninja-x64/Catalyst.exe`.

## Compile a program

The initial supported program is a parameterless `i32` function with `i32` locals initialized from integer literals and one return of an integer literal or local:

```cinnabar
fn main() -> i32 {
    i32 status = 0;
    return status;
}
```

Compile the included example:

```powershell
.\.build\debug-ninja-x64\Catalyst.exe .\examples\hello.cinna
```

This writes `hello.exe` beside the source file. Use `-o` to choose another output path:

```powershell
.\.build\debug-ninja-x64\Catalyst.exe .\examples\hello.cinna -o .\hello.exe
```
