#pragma once

namespace Libs::Graphics {
// Only for a node-based source map whose entries live for the cache lifetime.
// Rehash preserves node addresses. Shader resources are still resolved per draw.
template<class Map>
class LastSourceLookup {
    typename Map::value_type* last = nullptr;
public:
    typename Map::value_type* Find(Map& sources, const typename Map::key_type& key) {
        if (last && last->first == key) return last;
        const auto it = sources.find(key);
        last = it == sources.end() ? nullptr : &*it;
        return last;
    }
};
} // namespace Libs::Graphics
