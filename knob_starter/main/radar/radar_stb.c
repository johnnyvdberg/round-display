/* radar_stb.c — stb_image (public domain, nothings.org; stb_image.h v2.34 as published), built here
 * for the radar's aircraft photos (radar_photo.c: baseline and progressive JPEG; the photos are
 * progressive, which the ESP-IDF decoders can't read) and its rain radar's tiles (radar_wx.c: PNG),
 * nothing else, no files, in PSRAM. Compiled
 * without warnings (CMakeLists.txt): the library is kept as published. */
#include <stdlib.h>
#ifdef ESP_PLATFORM
#include "esp_heap_caps.h"
#define STBI_MALLOC(sz)       heap_caps_malloc((sz), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)
#define STBI_REALLOC(p, sz)   heap_caps_realloc((p), (sz), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)
#define STBI_FREE(p)          heap_caps_free(p)
#endif
#define STBI_ONLY_JPEG
#define STBI_ONLY_PNG
#define STBI_NO_STDIO
#define STBI_NO_LINEAR
#define STBI_NO_HDR
#define STBI_NO_SIMD
#define STBI_MAX_DIMENSIONS 4096
#define STB_IMAGE_IMPLEMENTATION
#include "stb_image.h"
