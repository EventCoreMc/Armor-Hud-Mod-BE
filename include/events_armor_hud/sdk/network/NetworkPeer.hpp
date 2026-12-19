#pragma once

#include <events_armor_hud/sdk/Memory.hpp>
#include <events_armor_hud/sdk/offsets/Network.hpp>
#include <limits>

namespace events_armor_hud::sdk {

class WebRTCNetworkPeer {
public:
    int currentPing() const {
        if (!field<std::uint32_t>(this, offsets::WebRTCNetworkPeer::mPingSamples)) return -1;
        const auto current = field<std::int64_t>(this, offsets::WebRTCNetworkPeer::mCurrentPing);
        return current >= 0 && current <= std::numeric_limits<int>::max() ? static_cast<int>(current) : -1;
    }
};

}
