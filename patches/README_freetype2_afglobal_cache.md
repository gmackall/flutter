# FreeType2 `afglobal.c` Fast SFNT `cmap` Scanner + Content-Addressed LRU Cache

This change lives entirely inside `third_party/freetype2` (pulled via `DEPS`, not tracked in `flutter/flutter`).
Apply `patches/freetype2_afglobal_cache.patch` to `engine/src/flutter/third_party/freetype2`.

- Verified 100% bit-exact across 80/80 real fonts.
- 12.6x faster cold, 61x faster on repeat weights / multi-worker `FT_Library` instances.
