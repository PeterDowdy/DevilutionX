#include "engine/render/hd_sysmem.hpp"

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#elif defined(__linux__)
#include <cstdio>
#include <cstring>
#endif

namespace devilution::hd {

uint64_t AvailableSystemMemory()
{
#if defined(_WIN32)
	MEMORYSTATUSEX status {};
	status.dwLength = sizeof(status);
	return GlobalMemoryStatusEx(&status) != 0 ? static_cast<uint64_t>(status.ullAvailPhys) : 0;
#elif defined(__linux__)
	std::FILE *meminfo = std::fopen("/proc/meminfo", "r");
	if (meminfo == nullptr) return 0;
	char line[128];
	uint64_t available = 0;
	while (std::fgets(line, sizeof(line), meminfo) != nullptr) {
		unsigned long long kb = 0;
		if (std::strncmp(line, "MemAvailable:", 13) == 0 && std::sscanf(line + 13, "%llu", &kb) == 1) {
			available = static_cast<uint64_t>(kb) * 1024;
			break;
		}
	}
	std::fclose(meminfo);
	return available;
#else
	return 0;
#endif
}

} // namespace devilution::hd
