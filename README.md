# Lerp Calculator

Pure C++23 Basic, Scientific, and Programmer Calculator (`lerp-calc`) built on LerpKit, with `tst_calc_core` unit tests.

## Dependencies
- [LerpKit](https://github.com/thelerp/lerpkit) (`find_package(LerpKit 1.0 REQUIRED)`)
- Extra dependencies: None (pure C++23 + LerpKit)

## Build & Install

```bash
cmake -S . -B build -G Ninja \
  -DCMAKE_INSTALL_PREFIX="$HOME/.local" \
  -DCMAKE_PREFIX_PATH="$HOME/.local"
cmake --build build -j"$(nproc)"
cmake --install build --prefix "$HOME/.local"
```

## Tests

```bash
ctest --test-dir build --output-on-failure
```
