#pragma once

#include <armor_durability_status/events/Event.hpp>

namespace armor_durability_status::sdk { class ClientInstance; }

namespace armor_durability_status::events {

struct ClientInstanceUpdateEvent {
    static constexpr EventType type = EventType::ClientInstanceUpdate;
    sdk::ClientInstance* clientInstance;
};

}
