# Standard library contract

`std` builds a source-backed CBI without a native artifact. Generic code and
public typed adapters are retained in the interface. `runtime` is an independent
static target, linked explicitly by executable targets via `link-targets`.
The runtime has no source or interface dependency on std. Its internal C ABI
uses unique cinnabar_runtime_* names; allocation failure is translated by std.
