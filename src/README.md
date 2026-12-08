# Self-hosted compiler (`cb`)

This directory is reserved for the Cinnabar implementation of the compiler, written in Cinnabar and built by bootstrapping it with the compiler in `bootstrap/`.

Cinnabar source files use the `.cb` extension.

The C++ compiler in `bootstrap/` is the seed implementation. Keep it independent from the self-hosted compiler so the seed can build `src/` as the language gains the features needed for bootstrapping.
