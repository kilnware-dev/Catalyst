# Catalyst Compiler

This is the beginning of the primary cinnabar compiler. It is implemented in C++ for now and will later be ported to cinnabar, once the language is a bit more mature. The cinnabar specification draft can be found in the cinnabar repository [here]([SD](https://www.github.com/kilnware-dev/Cinnabar)).
## Building
From an x64 Visual Studio Developer Command Prompt, configure the Debug and Release builds with:
```
cmake --preset debug
cmake --preset release
```

Then build with:
```
cmake --build .build/debug-ninja-x64
cmake --build .build/release-ninja-x64
```

You can then find the compiler at
```
./.build/debug-ninja-x64/Catalyst.exe
./.build/release-ninja-x64/Catalyst.exe
```
