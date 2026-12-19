#pragma once

#include <events_armor_hud/events/Event.hpp>

namespace events_armor_hud::sdk { class ClientInstance; }

namespace events_armor_hud::events {

struct ClientInstanceUpdateEvent {
    static constexpr EventType type = EventType::ClientInstanceUpdate;
    sdk::ClientInstance* clientInstance;
};

}
