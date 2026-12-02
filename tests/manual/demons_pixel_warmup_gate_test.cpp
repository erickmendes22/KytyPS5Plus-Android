#include "graphics/host_gpu/renderer/demonsPixelWarmupGate.h"
#include <cassert>
#include <cstdint>
using namespace Libs::Graphics::DemonsPixelWarmup;
int main() {
    Gate gate;
    constexpr uint64_t compositor = 0x3265b01ed00a5c01ull;
    int calls = 0;
    bool ready = false;
    auto complete = [&](uint64_t tick) { ++calls; assert(tick == 71); return ready; };
    assert(!gate.CanOmit(Target, complete) && calls == 0);
    assert(!gate.Record(compositor, 70));
    assert(gate.Record(Target, 71));
    assert(!gate.Record(Target, 72));
    assert(!gate.CanOmit(compositor, complete) && calls == 0);
    assert(!gate.CanOmit(Target, complete) && calls == 1);
    ready = true;
    assert(gate.CanOmit(Target, complete) && calls == 2);
    ready = false;
    assert(gate.CanOmit(Target, complete) && calls == 2);
    assert(!gate.CanOmit(compositor, complete) && calls == 2);
    Gate next;
    assert(!next.CanOmit(Target, complete) && calls == 2);
}
