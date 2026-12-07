# Catalyst Compiler

This is the beginning of the primary cinnabar compiler. It is implemented in C++ for now and will later be ported to cinnabar, once the language is a bit more mature. The cinnabar specification draft can be found in the cinnabar repository [here]([SD](https://www.github.com/kilnware-dev/Cinnabar)).
## Building
Run either:
```
cmake --preset debug
cmake --preset release
```

Then build with:
```
cmake --build .build/debug
cmake --build .build/release
```

You can then find the compiler at
```
./.build/debug/Catalyst
./.build/release/Catalyst
```