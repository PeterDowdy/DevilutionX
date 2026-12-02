#pragma once

#include <cstdint>

namespace devilution::hd {

/**
 * The physical memory the system can give a process now without swapping, in bytes (Linux: /proc/meminfo's MemAvailable; Windows:
 * GlobalMemoryStatusEx's ullAvailPhys); 0 where it isn't known. Cheap enough for every few frames.
 */
uint64_t AvailableSystemMemory();

} // namespace devilution::hd
