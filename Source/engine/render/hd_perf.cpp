#include "engine/render/hd_perf.hpp"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <fstream>
#include <string>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

namespace devilution::hd::perf {

bool On = false;

namespace {

double Ms[PhaseCount] {};
std::string Scene = "-";
FILE *Out = nullptr;
uint64_t FrameNo = 0;
uint64_t LastLoads = 0, LastUnloads = 0;
double LastLoadMs = 0;
bool Started = false;
std::chrono::steady_clock::time_point LastEnd;
double LastCpuMs = 0;

/** CPU time the whole process has used (all threads), ms: under a loaded machine a frame's wall time says little, its CPU time more. */
double ProcessCpuMs()
{
#ifdef _WIN32
	FILETIME created, exited, kernel, user;
	if (GetProcessTimes(GetCurrentProcess(), &created, &exited, &kernel, &user) == 0) return 0;
	const auto ticks = [](const FILETIME &t) { return (static_cast<uint64_t>(t.dwHighDateTime) << 32) | t.dwLowDateTime; };
	return static_cast<double>(ticks(kernel) + ticks(user)) / 10000.0; // (100 ns ticks)
#elif defined(CLOCK_PROCESS_CPUTIME_ID)
	timespec ts {};
	clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &ts);
	return ts.tv_sec * 1000.0 + ts.tv_nsec / 1e6;
#else
	return static_cast<double>(std::clock()) * 1000.0 / CLOCKS_PER_SEC;
#endif
}

constexpr const char *Names[PhaseCount] = { "drawview", "drawui", "drawmain", "collect", "spawn", "prepare", "merge", "rows", "overlays", "icons", "dump",
	"upload", "copy", "flip", "wait", "snap", "edges" };

long RssKb()
{
	std::ifstream status("/proc/self/statm");
	long pages = 0, resident = 0;
	status >> pages >> resident;
	return resident * 4;
}

} // namespace

void Init()
{
	static bool done = false;
	if (done) return;
	done = true;
	const char *file = std::getenv("DEVILUTIONX_PERF_LOG");
	if (file == nullptr || *file == '\0') return;
	Out = std::fopen(file, "w");
	if (Out == nullptr) return;
	On = true;
	std::fputs("frame,scene", Out);
	for (const char *name : Names)
		std::fprintf(Out, ",%s", name);
	std::fputs(",frame_ms,loads,load_ms,unloads,hd_bytes,rss_kb,cpu_ms\n", Out);
}

void Add(Phase phase, std::chrono::steady_clock::time_point since)
{
	Ms[phase] += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - since).count();
}

void AddMs(Phase phase, double ms)
{
	Ms[phase] += ms;
}

void SetScene(std::string_view name)
{
	Scene = std::string(name);
	if (Out != nullptr) std::fflush(Out);
}

void EndFrame(uint64_t loads, double loadMs, uint64_t bytes, uint64_t unloads)
{
	if (!On) return;
	const auto now = std::chrono::steady_clock::now();
	const double frame = Started ? std::chrono::duration<double, std::milli>(now - LastEnd).count() : 0;
	Started = true;
	LastEnd = now;
	std::fprintf(Out, "%llu,%s", static_cast<unsigned long long>(FrameNo++), Scene.c_str());
	for (double &ms : Ms) {
		std::fprintf(Out, ",%.3f", ms);
		ms = 0;
	}
	const double cpu = ProcessCpuMs();
	std::fprintf(Out, ",%.3f,%llu,%.3f,%llu,%llu,%ld,%.3f\n", frame, static_cast<unsigned long long>(loads - LastLoads), loadMs - LastLoadMs,
	    static_cast<unsigned long long>(unloads - LastUnloads), static_cast<unsigned long long>(bytes), (FrameNo % 30 == 1) ? RssKb() : -1L,
	    Started && LastCpuMs > 0 ? cpu - LastCpuMs : 0.0);
	LastCpuMs = cpu;
	LastLoads = loads;
	LastLoadMs = loadMs;
	LastUnloads = unloads;
}

} // namespace devilution::hd::perf
