#pragma once
#include <string_view>

namespace Libs::Graphics::AstroDepthArrayGrowth {
constexpr bool EnabledTitle(std::string_view title) noexcept {
    return title == "PPSA21564";
}

// CopyImage copies only common layers. Import the destination's guest/buffer
// data before overlaying that prefix. Restrict to identical single-mip depth
// planes: other format conversions, stencil and MSAA retain their old path.
template<class Info>
constexpr bool NeedsGuestImport(const Info& source, const Info& destination) noexcept {
    const auto src_layers = source.resources.layers;
    const auto dst_layers = destination.resources.layers;
    const auto slice = source.linear_slice_stride;
    return source.IsDepth() && destination.IsDepth() &&
           !source.HasStencil() && !destination.HasStencil() &&
           !source.IsVolume() && !destination.IsVolume() &&
           source.samples == 1 && destination.samples == 1 &&
           source.resources.levels == 1 && destination.resources.levels == 1 &&
           src_layers != 0 && dst_layers > src_layers &&
           source.data.address != 0 && source.data.address == destination.data.address &&
           source.type == destination.type && source.extent == destination.extent &&
           source.extent.depth == 1 && source.pixel_format == destination.pixel_format &&
           source.guest_format == destination.guest_format &&
           source.tile_mode == destination.tile_mode && source.pitch == destination.pitch &&
           source.bytes_per_block == destination.bytes_per_block &&
           source.bytes_per_block != 0 && slice != 0 &&
           slice == destination.linear_slice_stride &&
           source.tiled_slice_stride == destination.tiled_slice_stride &&
           source.data.size % src_layers == 0 && source.data.size / src_layers == slice &&
           destination.data.size % dst_layers == 0 && destination.data.size / dst_layers == slice;
}

// Upload after overlay would overwrite the GPU-authored prefix with stale RAM.
template<class Refresh, class Copy>
void ImportThenOverlay(bool needs_import, Refresh&& refresh, Copy&& copy) {
    if (needs_import) refresh();
    copy();
}
} // namespace Libs::Graphics::AstroDepthArrayGrowth
