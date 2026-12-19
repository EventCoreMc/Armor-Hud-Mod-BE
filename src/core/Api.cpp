#include <events_armor_hud/Api.hpp>
#include <events_armor_hud/events/EventBus.hpp>
#include <events_armor_hud/memory/Signatures.hpp>
#include "GameHooks.hpp"

namespace {
std::uintptr_t resolveSignature(std::uint16_t id) {
    if (id >= static_cast<std::uint16_t>(events_armor_hud::memory::SignatureId::Count)) return 0;
    return events_armor_hud::memory::resolve(static_cast<events_armor_hud::memory::SignatureId>(id));
}

events_armor_hud::sdk::ClientInstance* clientInstance() {
    return reinterpret_cast<events_armor_hud::sdk::ClientInstance*>(events_armor_hud::core::gamehooks::clientInstance());
}

std::uint64_t subscribe(events_armor_hud::events::EventType type, events_armor_hud::events::EventPriority priority, events_armor_hud::api::EventCallback callback, void* userData) {
    if (!callback) return 0;
    return events_armor_hud::events::bus().subscribeRaw(type, [type, callback, userData](void* payload) { callback(type, payload, userData); }, priority);
}

void unsubscribe(std::uint64_t subscription) {
    events_armor_hud::events::bus().unsubscribe(subscription);
}

const events_armor_hud::api::ApiV1 api{
    events_armor_hud::api::AbiVersion,
    sizeof(events_armor_hud::api::ApiV1),
    resolveSignature,
    clientInstance,
    subscribe,
    unsubscribe
};
}

extern "C" EVENTS_ARMOR_HUD_API const events_armor_hud::api::ApiV1* EventsArmorHud_GetApi(std::uint32_t version) {
    return version == events_armor_hud::api::AbiVersion ? &api : nullptr;
}
