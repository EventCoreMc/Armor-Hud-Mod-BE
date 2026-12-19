#pragma once

#include <events_armor_hud/events/Event.hpp>

namespace events_armor_hud::events {

struct FrameEvent {
    static constexpr EventType type = EventType::Frame;
};

}
