#pragma once
#include <algorithm>
#include <cstdint>

namespace Libs::Graphics::TextureMipViewPolicy {
struct StoredView {
    uint32_t levels=0,base=0,count=0;
    [[nodiscard]] constexpr explicit operator bool() const {return count!=0;}
};
// A sampled view may advertise LAST_LEVEL beyond the physical MAX_MIP
// chain (observed in Yotei). Only stored mips can be bound in Vulkan.
// Do not invent a storage mip, change MSAA sample counts, or move a view
// whose BASE_LEVEL has no stored backing.
[[nodiscard]] constexpr StoredView ClampStoredReadView(uint32_t base,uint32_t last,
    uint32_t max_mip,bool written,bool multisampled) {
    if(written || multisampled || base>last || base>max_mip || last<=max_mip ||
       max_mip>=16 || last>=16) return {};
    return {max_mip+1u,base,max_mip-base+1u};
}
[[nodiscard]] constexpr uint32_t ClampRelativeMinLod(uint32_t relative,uint32_t count) {
    return count==0?0u:std::min(relative,(count-1u)*256u);
}
}
