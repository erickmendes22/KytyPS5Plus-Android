#include "common/perfStats.h"
// These standalone materialization fixtures have no guest PM4 recorder.
namespace Common::PerfStats { uint32_t CurrentPm4Opcode() { return 0; } }
