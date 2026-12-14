#include <armor_durability_status/Api.hpp>
#include <armor_durability_status/events/EventBus.hpp>
#include <armor_durability_status/memory/Signatures.hpp>
#include "GameHooks.hpp"

namespace {
std::uintptr_t resolveSignature(std::uint16_t id) {
    if (id >= static_cast<std::uint16_t>(armor_durability_status::memory::SignatureId::Count)) return 0;
    return armor_durability_status::memory::resolve(static_cast<armor_durability_status::memory::SignatureId>(id));
}

armor_durability_status::sdk::ClientInstance* clientInstance() {
    return reinterpret_cast<armor_durability_status::sdk::ClientInstance*>(armor_durability_status::core::gamehooks::clientInstance());
}

std::uint64_t subscribe(armor_durability_status::events::EventType type, armor_durability_status::events::EventPriority priority, armor_durability_status::api::EventCallback callback, void* userData) {
    if (!callback) return 0;
    return armor_durability_status::events::bus().subscribeRaw(type, [type, callback, userData](void* payload) { callback(type, payload, userData); }, priority);
}

void unsubscribe(std::uint64_t subscription) {
    armor_durability_status::events::bus().unsubscribe(subscription);
}

const armor_durability_status::api::ApiV1 api{
    armor_durability_status::api::AbiVersion,
    sizeof(armor_durability_status::api::ApiV1),
    resolveSignature,
    clientInstance,
    subscribe,
    unsubscribe
};
}

extern "C" ARMOR_DURABILITY_STATUS_API const armor_durability_status::api::ApiV1* ArmorDurabilityStatus_GetApi(std::uint32_t version) {
    return version == armor_durability_status::api::AbiVersion ? &api : nullptr;
}
