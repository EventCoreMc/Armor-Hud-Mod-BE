#pragma once

#include <events_armor_hud/Api.hpp>
#include <events_armor_hud/memory/Signatures.hpp>

namespace events_armor_hud::sdk {

template <class Function>
Function function(memory::SignatureId id, const api::ApiV1* runtime = nullptr) {
    if (!runtime) runtime = api::find();
    const auto address = api::resolve(id, runtime);
    return address ? reinterpret_cast<Function>(address) : nullptr;
}

}
