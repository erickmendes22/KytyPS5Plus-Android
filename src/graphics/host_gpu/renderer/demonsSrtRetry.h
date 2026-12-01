#pragma once
#include <cstdint>
namespace Libs::Graphics {
// Failed speculative walks must not tax every draw/dispatch. After a successful
// admission, return to full coverage. After repeated failures, probe at most
// once per 256 eligible calls; no correctness decision depends on this state.
class DemonsSrtRetry {
public:
    bool Ready(){if(!remaining)return true;--remaining;return false;}
    void Success(){failures=remaining=0;}
    void Failure(){if(failures<8)++failures;remaining=1u<<failures;}
private:
    uint32_t failures=0,remaining=0;
};
}
