#include <events_armor_hud/events/EventBus.hpp>

namespace events_armor_hud::events {

EventBus& bus() {
    static EventBus instance;
    return instance;
}

}
