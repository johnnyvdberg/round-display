/* radar_mem.h — where the radar keeps its data: PSRAM on the knob (nothing of it is needed
 * fast enough for internal RAM, and all of it goes when the radar exits), the heap on the host. */
#pragma once
#include <stdlib.h>
#ifdef ESP_PLATFORM
#include "esp_heap_caps.h"
#define RADAR_CALLOC(n, size) heap_caps_calloc((n), (size), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)
#define RADAR_FREE(p)         heap_caps_free(p)
#else
#define RADAR_CALLOC(n, size) calloc((n), (size))
#define RADAR_FREE(p)         free(p)
#endif
