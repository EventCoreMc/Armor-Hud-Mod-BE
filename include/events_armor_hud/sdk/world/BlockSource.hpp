#pragma once

#include <events_armor_hud/memory/Signatures.hpp>
#include <events_armor_hud/sdk/Memory.hpp>
#include <events_armor_hud/sdk/Offsets.hpp>
#include <events_armor_hud/sdk/Types.hpp>

namespace events_armor_hud::sdk {

class LevelChunk;

class BlockSource {
public:
    int dimensionId() {
        using Function = int (*)(BlockSource*);
        const auto target = reinterpret_cast<Function>(memory::resolve(memory::SignatureId::BlockSourceGetDimensionId));
        return target ? target(this) : -1;
    }

    int minHeight() const { return field<std::int16_t>(this, offsets::BlockSource::mMinHeight); }
    int maxHeight() const { return field<std::int16_t>(this, offsets::BlockSource::mMaxHeight); }

    LevelChunk* chunk(const ChunkPos& position) {
        using Function = LevelChunk* (*)(BlockSource*, const ChunkPos&);
        const auto target = reinterpret_cast<Function>(memory::resolve(memory::SignatureId::BlockSourceGetChunk));
        return target ? target(this, position) : nullptr;
    }
};

}
