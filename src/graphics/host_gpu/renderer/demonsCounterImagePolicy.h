#pragma once
namespace Libs::Graphics::DemonsCounterGate {
struct ImageFacts {
    bool requested_clear=false, requested_stencil=false, selected=false;
    bool ambiguous_selection=false, alias_conversion=false, current=false;
    bool storage=false, unique_region=false, storage_ready=false;
    bool native_depth=false, depth_safe=false;
};
// Read-only views need the same live owner the normal lookup would select,
// not a globally unique image region. Writes retain a unique current owner.
inline constexpr const char* ImageRefusal(const ImageFacts& f) {
    if(f.requested_clear)return "image_requested_metadata";
    if(f.requested_stencil)return "image_stencil";
    if(!f.selected)return "image_no_exact_owner";
    if(f.ambiguous_selection||f.alias_conversion)return "image_ambiguous";
    if(!f.current)return "image_dirty_owner";
    if(f.native_depth&&(!f.depth_safe||f.storage))return "image_depth";
    if(f.storage&&(!f.unique_region||!f.storage_ready))return "image_storage_owner";
    return nullptr;
}
}
