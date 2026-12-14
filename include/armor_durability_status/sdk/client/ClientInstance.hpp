#pragma once

#include <armor_durability_status/Api.hpp>
#include <armor_durability_status/memory/Signatures.hpp>
#include <armor_durability_status/sdk/Functions.hpp>
#include <armor_durability_status/sdk/Memory.hpp>
#include <armor_durability_status/sdk/Offsets.hpp>
#include <armor_durability_status/sdk/render/LevelRenderer.hpp>
#include <armor_durability_status/sdk/world/Actor.hpp>
#include <armor_durability_status/sdk/world/BlockSource.hpp>

namespace armor_durability_status::sdk {

class ClientInstance {
public:
    static ClientInstance* current() {
        const auto* runtime = api::find();
        return api::compatible(runtime) && runtime->clientInstance ? runtime->clientInstance() : nullptr;
    }

    BlockSource* region() {
        using Function = BlockSource* (*)(ClientInstance*);
        const auto target = reinterpret_cast<Function>(memory::resolve(memory::SignatureId::ClientInstanceGetRegion));
        return target ? target(this) : nullptr;
    }

    void* minecraftGame() {
        using Function = void* (*)(ClientInstance*);
        const auto target = reinterpret_cast<Function>(memory::resolve(memory::SignatureId::ClientInstanceGetMinecraftGame));
        return target ? target(this) : nullptr;
    }
    LevelRenderer* levelRenderer() { return field<LevelRenderer*>(this, offsets::ClientInstance::mLevelRenderer); }

    Player* localPlayer(const api::ApiV1* runtime = nullptr) {
        using Function = Player*(*)(ClientInstance*);
        auto target = function<Function>(memory::SignatureId::ClientInstanceGetLocalPlayer, runtime);
        return target ? target(this) : nullptr;
    }

    void* packetSender(const api::ApiV1* runtime = nullptr) {
        using Function = void*(*)(ClientInstance*);
        auto target = function<Function>(memory::SignatureId::ClientInstanceGetPacketSender, runtime);
        return target ? target(this) : nullptr;
    }
};

}
