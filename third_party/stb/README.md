# stb (vendored single-header libraries)

Upstream: https://github.com/nothings/stb

Fetched: 2026-12-16 from `master` via `raw.githubusercontent.com`.

| File | Version | Upstream URL | sha256 |
|---|---|---|---|
| `stb_truetype.h` | v1.28 | https://raw.githubusercontent.com/nothings/stb/master/stb_truetype.h | `428cfe93520f2aed5e413a220b0db5bba5b17e2ebe5a64e4a8efa9eeeb67ec5f` |
| `stb_vorbis.c` | v1.25 | https://raw.githubusercontent.com/nothings/stb/master/stb_vorbis.c | `97a8febc738e6a29fafc8d8bc557c7f17ad3db7ba6544485f59395cc6008b764` |

License: Public Domain / MIT (see the license block at the end of each header).

Usage in Talos:

- `stb_truetype.h` is compiled through `src/jni/cocos_text_m2.cpp`
  (`#define STB_TRUETYPE_IMPLEMENTATION` in that single translation unit only).
- `stb_vorbis.c` is `#include`d by `src/audio/m4_sound_m4.c` (do not add it as a
  separate CMake source).

Do not edit these files; update by re-fetching from upstream and refreshing the
sha256 table above.
