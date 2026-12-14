#include <armor_durability_status/events/EventBus.hpp>

namespace armor_durability_status::events {

EventBus& bus() {
    static EventBus instance;
    return instance;
}

}
