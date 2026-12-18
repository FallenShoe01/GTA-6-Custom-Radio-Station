#pragma once
// TEST ONLY (real station research): records the game's own sound output (process loopback of this
// process) and keeps the energy of each 10 ms block, so the plugin can tell by itself whether a test
// sound it plays is heard.

#include <cstddef>
#include <vector>

namespace fm {

using LogFn = void (*)(const char* fmt, ...);

struct EnergyBlock {
    double t_ms;   // capture time of the block's first frame (gcap_now_ms clock)
    float e;       // mean square of the block, both channels
};

void gcap_start(LogFn log);
bool gcap_ok();                 // the recording runs
double gcap_now_ms();           // the clock the blocks use (QueryPerformanceCounter, ms)
// Blocks with from_ms <= t_ms < to_ms (the last ~30 s are kept).
void gcap_blocks(double from_ms, double to_ms, std::vector<EnergyBlock>& out);

} // namespace fm
