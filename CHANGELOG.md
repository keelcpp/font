# Changelog

All notable changes to `keelcpp/font` are documented in this file.

## [1.1.0] - 2026-11-30

### Added
- **Optional font byte ownership (`keel/font.h`, `src/font.cpp`)**:
  - `FontFace::from_owned(Array<u8> bytes, u32 face_index = 0u, Allocator* alloc = nullptr)`, `FontFace::load_owned(...)`, and `FontFace::from_file(StringRef path, u32 face_index = 0u, Allocator* alloc = nullptr)`.
  - `FontFace::owns_data()` and `FontFace::bytes()` accessors (zero allocation overhead when using non-owning `from_bytes` / `load`).

### CMake
- Switched `keel_fontConfigVersion.cmake` compatibility policy from `SameMinorVersion` to `SameMajorVersion`.
