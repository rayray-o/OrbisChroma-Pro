#pragma once

#include <stdint.h>

// OpenOrbis documents scePadRead as returning zero on success. The count
// argument is an input capacity, not the success return value.
inline int32_t OrbisChromaPadReadSampleCount(int32_t result,
                                              int32_t requestedCount,
                                              int32_t maximumCount) {
    if (result != 0 || requestedCount <= 0 || requestedCount > maximumCount) {
        return 0;
    }
    return requestedCount;
}
