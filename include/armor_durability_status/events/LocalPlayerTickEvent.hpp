#pragma once

#include <armor_durability_status/events/Event.hpp>

namespace armor_durability_status::sdk { class Player; }

namespace armor_durability_status::events {

struct LocalPlayerTickEvent {
    static constexpr EventType type = EventType::LocalPlayerTick;
    sdk::Player* player;
};

}
