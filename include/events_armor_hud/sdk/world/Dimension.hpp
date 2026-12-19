#pragma once

#include <events_armor_hud/sdk/Memory.hpp>
#include <events_armor_hud/sdk/Offsets.hpp>
#include <events_armor_hud/sdk/world/BlockSource.hpp>
#include <events_armor_hud/sdk/world/Weather.hpp>

namespace events_armor_hud::sdk {

class Dimension {
public:
    BlockSource* blockSource() { return field<BlockSource*>(this, offsets::Dimension::mBlockSource); }
    Weather* weather() { return field<Weather*>(this, offsets::Dimension::mWeather); }
};

}
