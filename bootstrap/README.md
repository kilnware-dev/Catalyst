# Crucible bootstrap compiler

The existing C++ compiler is the stage-0 compiler. The repository root contains the Cinnabar compiler sources (`src/`), the standard library sources (`std/`), and the project manifest (`cinnabar.yaml`).

From the repository root, configure with `cmake --preset debug`, then build with `cmake --build .build/debug`. The compiler is in `.build/debug/bootstrap`; put that directory on the development shell's PATH. Run tests with `ctest --test-dir .build/debug --output-on-failure`. The existing standalone `bootstrap/` CMake entry point remains supported. On other toolchains, configure directly with `cmake -S . -B .build/local` and supply the dependency/toolchain settings appropriate to your installation. From the repository root, start `crucible` without arguments, or pass the manifest path. Crucible builds/watches the local library targets and the default application. `run` uses a current successful artifact; it does not compile one.

## Project model

There are three separate responsibilities: a target owns build inputs, a provider locates a named library, and a frontend turns a registered source file into a compilable unit. A provider search directory is not a source root and isn't built wholesale.

```yaml
version: "2026.12"
project:
  name: example
output-directory: .build
default_target: app
defaults:
  platform: host
  profile: debug
platforms:
  host:
    triple: host
profiles:
  debug:
    optimization: O0
  release:
    optimization: O2
providers:
  - type: directory
    path: libraries
  # - type: vcpkg
  #   path: C:/vcpkg/installed/x64-windows-static
frontends:
  .c: clang
  .cpp: clang++
targets:
  math:
    type: static
    entry: math/main.cb
    sources:
      - math/native
    include-paths:
      - math/native/include
  app:
    type: executable
    entry: src/main.cb
```

`entry` remains the Cinnabar entry/registration file. `sources` optionally registers individual files or recursively enumerates opted-in directories. It includes `.cb` and configured foreign translation units; recognized native headers are tracked but not compiled. Directory enumeration is deterministic and ignores dot-prefixed entries and child symlinks. `include-paths` are native header search directories and are watched for supported header extensions. `source-paths` remains a separate, optional quoted Cinnabar registration search path. A `.cb` file is not automatically visible simply because it is registered: the language's import rules still apply.

External compiler executables receive a Clang-compatible compile-to-object command line, native target triple, optimization profile, native include paths, and an isolated source/output file. C and C++ source units are not Cinnabar imports. Call them through manually declared `extern "C"` functions; use a C ABI shim for C++ code. Native objects go into the selected executable, shared library or static archive. Before executing external compilers, use `trust frontends` in the shell; authorization is for the current session only. Unix linking uses the configured C++ compiler driver; Windows uses the existing MSVC-compatible LLD/CRT setup.

## Library resolution

`include <name>` registers a library and `import <module>` exposes its exported declarations. Local project library targets take precedence and are built in dependency order, independent of target spelling. A cycle is diagnosed. An ordered provider list is searched next (platform-specific providers precede global providers).

A directory provider supports these layouts:

| Form | Example | Resolution |
| --- | --- | --- |
| Source library | `libraries/math/main.cb` or `libraries/math.cb` | Compile the registered source closure into the consuming target. |
| Compiled library | `libraries/math/math.cbi` next to `math.lib`/`math.a` or shared library artifacts | Validate the descriptor and artifact fingerprint, use exported modules and link the native artifact. |
| Native binding | `libraries/zlib/binding.cb` | Compile a handwritten Cinnabar interface and query native providers for the package `zlib`. |

A CBI takes precedence over source within the same provider. Multiple competing candidates within one provider are an error. For source packages that should be compiled once into their own archive rather than into consumers, define a local static/shared target. Generated files always belong under the configured output directory, not the provider source directories.

A native binding can consist of `binding.cb` (`module compression { include "api.cb"; import "api.cb"; }`) and `api.cb` (`export extern "C" fn compressBound(u32 n) -> u32;`). The consumer only needs `include <zlib>; import <compression>;`. For a package whose port name differs from the Cinnabar identifier, add a plain text `native-package` file next to `binding.cb` containing the port name. There is no root-level dependency list. A native binding can resolve conventional native files in directory providers or installed vcpkg package records. The vcpkg resolver reads package file lists and installed dependency metadata, collects link and runtime artifacts in dependency order, and contributes the package's native include directory. It never downloads or executes a package manager. Existing `library-interface` targets remain supported for explicit single-library adapters and manual artifact selection.

CBI-1 simple and CBI-2 rich descriptors are still readable. CBI-3 records native package requirements as names when a compiled Cinnabar library consumes a native binding, so the final consumer resolves them through its configured providers. Rich interfaces retain class/layout/template source and resolved import edges. Private compiled dependency modules are visible in their producer's scope, not globally in consumer code. Concrete precompiled functions use native symbols; generic bodies are instantiated as needed.

## Live builds and outputs

`list`, `run list`, `build`, `run`, `stats`, `profile list`, `profile release`, `platform list`, and `platform host` are interactive commands. The compiler automatically builds on source changes and tracks directory membership, Cinnabar inputs, native translation units, configured header directories, resolved native files, and package status/file lists. Executable products are published under `.build/<profile>/<target>/.generations/<generation>/` by default, with runtime companions alongside the executable. `run` selects the current successful generation and never overwrites an earlier executable product. Old executable generations are retained on disk; automatic reclamation and durable leases are not implemented yet. Library and CBI outputs retain the legacy flat layout until generation-aware library resolution is implemented. Debug uses O0 and release O2; debug information emission and foreign target triples are not yet supported.

## Scope and limitations

This is a stage-0 implementation, not a fully portable package manager or a replacement for CMake. Vcpkg's installed-file records do not encode every package's precise exported CMake target flags, system library requirements, runtime selection, or library subset. The native binding resolver uses the selected triplet's ordinary release library/bin directories for both optimization profiles; choose a triplet compatible with the bootstrap CRT. Complex ports requiring package-specific build/link metadata need further work. Header tracking covers opted-in source/include directories, not arbitrary system headers or the full compiler-generated header dependency graph. CBI-3 native package names do not constitute a version lock. Whole external-module re-exports from rich CBI remain restricted. Independent external project manifests/source packages are not automatically built as separate targets. Native LLVM/Clang/LLD execution, C++ runtime linkage and shared-library deployment must be verified on a real toolchain; frontend/IR marker tests do not establish native binary correctness.
