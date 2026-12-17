#include "engines/talos_engine_packs.hpp"

/* Metadata-only descriptor: APK detection routes SDL APKs through the registry so
 * talos_runtime rejects them with a single generic "not implemented" message.
 * Full SDL runtime support is a follow-up built through this same seam. */
extern const talos_engine_desc_t g_sdl_engine_desc = {
    "sdl",
    "SDL",
    M2_RUNTIME_SDL,
    APK_ENGINE_SDL,
    0,
    "org/libsdl/app/SDLActivity",
    nullptr,
    0,
    nullptr,
    nullptr,
    nullptr,
    nullptr,
    nullptr,
    nullptr,
};
