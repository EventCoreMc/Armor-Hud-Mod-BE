#pragma once

#include <events_armor_hud/events/Event.hpp>

namespace events_armor_hud::sdk { class Player; }

namespace events_armor_hud::events {

struct LocalPlayerPreTickEvent {
    static constexpr EventType type = EventType::LocalPlayerPreTick;
    sdk::Player* player;
};

}
