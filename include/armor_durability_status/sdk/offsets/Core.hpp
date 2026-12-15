#pragma once

#include <cstddef>

namespace armor_durability_status::sdk::offsets {

namespace VTable {
inline constexpr std::size_t HudCameraRendererRender = 17;
}

namespace ClientInstance {
inline constexpr std::size_t UpdateSlot = 11;
inline constexpr std::size_t mGuiData = 0x658;
inline constexpr std::size_t mLevelRenderer = 0x1D0;
}

}
