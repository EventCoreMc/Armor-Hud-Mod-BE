#pragma once

#include <events_armor_hud/events/Event.hpp>
#include <string>

namespace events_armor_hud::events {

struct ContainerSlotSelectedEvent : Cancellable {
    static constexpr EventType type = EventType::ContainerSlotSelected;

    ContainerSlotSelectedEvent(void* screenController, const std::string& collection, int slot)
        : controller(screenController), collectionName(collection), index(slot) {}

    void* controller;
    const std::string& collectionName;
    int index;
    bool afterSelection = false;
};

}
