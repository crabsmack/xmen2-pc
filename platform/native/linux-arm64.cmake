# GCC's ARM64 cross-compiler as Debian and Ubuntu package it, with the multiarch SDL2 (libsdl2-dev:arm64):
# `xmen2check.py native-build --arch arm64`, docs/NOTES.md "Linux on ARM64".
set(CMAKE_SYSTEM_NAME Linux)
set(CMAKE_SYSTEM_PROCESSOR aarch64)
set(CMAKE_C_COMPILER aarch64-linux-gnu-gcc)
set(CMAKE_CXX_COMPILER aarch64-linux-gnu-g++)
set(CMAKE_LIBRARY_ARCHITECTURE aarch64-linux-gnu)
# char is unsigned on ARM; the C (the engine's libraries included) was written and proven where it is signed
set(CMAKE_C_FLAGS_INIT "-fsigned-char")
set(CMAKE_CXX_FLAGS_INIT "-fsigned-char")
