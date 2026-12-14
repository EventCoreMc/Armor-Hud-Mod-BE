#pragma once

#include <armor_durability_status/events/Event.hpp>

namespace armor_durability_status::events {

struct FrameEvent {
    static constexpr EventType type = EventType::Frame;
};

}
