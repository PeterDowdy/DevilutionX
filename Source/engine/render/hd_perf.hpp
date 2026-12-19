#pragma once

/**
 * Frame timers for profiling the render loop (DEVILUTIONX_PERF_LOG=<file>): off without the variable, and then each timer costs one branch.
 * Every presented frame appends one CSV line: the frame, the scene the HD showcase named ("scene <name>"), the milliseconds of each phase below,
 * the whole frame (from the end of the last present to the end of this one), what the HD layer loaded during it, and the resident image bytes.
 */

#include <chrono>
#include <cstdint>
#include <string_view>

namespace devilution::hd::perf {

enum Phase : uint8_t {
	DrawView, ///< DrawView: the game view into the 8-bit surface (tiles, props, sprites, tracking)
	DrawUi,   ///< the rest of DrawAndBlit before DrawMain: panels, belt, flasks, info box, cursor
	DrawMain, ///< DrawMain: the 8-bit blits to the output surface
	Collect,  ///< hd::Collect: letting go of images (memory)
	Spawn,    ///< Compose: starting the worker threads (until thread 0 begins)
	Prepare,  ///< Compose: PrepareRows (stale pixels, the draws' sums), slowest band
	Merge,    ///< Compose: PrepareGrades (merging the bands' sums, making the grades)
	Rows,     ///< Compose: ComposeRows, until every band is done
	Overlays, ///< Compose: effect layers
	Icons,    ///< Compose: UI pack icons
	Dump,     ///< DEVILUTIONX_HD_DUMP writes
	Upload,   ///< SDL_UpdateTexture of the HD frame
	Copy,     ///< SDL_RenderCopy of the HD frame
	Flip,     ///< SDL_RenderPresent
	Wait,     ///< (pipelined) the main thread waiting for the frame being composed
	Snap,     ///< (pipelined) copying what composing the frame reads (hd.cpp TakeSnapshot)
	Edges,    ///< Compose: edge smoothing between pillars (EdgeBlockRows, EdgeWriteRows)
	PhaseCount
};

extern bool On;

void Add(Phase phase, std::chrono::steady_clock::time_point since);
void AddMs(Phase phase, double ms);

class Timer {
public:
	explicit Timer(Phase phase)
	    : phase_(phase)
	{
		if (On) start_ = std::chrono::steady_clock::now();
	}
	~Timer()
	{
		if (On) Add(phase_, start_);
	}
	Timer(const Timer &) = delete;
	Timer &operator=(const Timer &) = delete;

private:
	Phase phase_;
	std::chrono::steady_clock::time_point start_;
};

/** Reads DEVILUTIONX_PERF_LOG (once). */
void Init();
/** The scene the frames from now on belong to. */
void SetScene(std::string_view name);
/** After a frame was presented: writes its line. ``loads``, ``loadMs``: images loaded so far and the time spent; ``bytes``: resident. */
void EndFrame(uint64_t loads, double loadMs, uint64_t bytes, uint64_t unloads);

} // namespace devilution::hd::perf
