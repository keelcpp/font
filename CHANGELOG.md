# Changelog

All notable changes to `keelcpp/font` are documented in this file.

## [1.1.1] - 2026-11-30

### Fixed
- **Clean moved-from & self-aliasing state on `FontFace` (`keel/font.h`, `src/font.cpp`)**:
  - Defined explicit `FontFace(FontFace&&)` and `FontFace::operator=(FontFace&&)` that reset the moved-from source (`m_data = {}`, `m_valid = false`, and cleared metadata/caches) so a moved-from `FontFace` never retains `is_valid() == true` or a dangling `bytes()` slice into the destination's owned buffer.
  - Hardened `FontFace::load` against self-aliasing (`face.load(face.bytes(), new_face_index)` on an owned `.ttc`) and ensured failed `load(...)` calls clear `m_data` instead of retaining a partial view.

## [1.1.0] - 2026-11-30

### Added
- **Optional font byte ownership (`keel/font.h`, `src/font.cpp`)**:
  - `FontFace::from_owned(Array<u8> bytes, u32 face_index = 0u, Allocator* alloc = nullptr)`, `FontFace::load_owned(...)`, and `FontFace::from_file(StringRef path, u32 face_index = 0u, Allocator* alloc = nullptr)`.
  - `FontFace::owns_data()` and `FontFace::bytes()` accessors (zero allocation overhead when using non-owning `from_bytes` / `load`).

### CMake
- Switched `keel_fontConfigVersion.cmake` compatibility policy from `SameMinorVersion` to `SameMajorVersion`.
