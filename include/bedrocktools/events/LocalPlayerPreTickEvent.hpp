#pragma once

#include <armor_durability_status/events/Event.hpp>

namespace armor_durability_status::sdk { class Player; }

namespace armor_durability_status::events {

struct LocalPlayerPreTickEvent {
    static constexpr EventType type = EventType::LocalPlayerPreTick;
    sdk::Player* player;
};

}
