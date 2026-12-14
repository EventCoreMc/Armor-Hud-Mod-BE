#pragma once

#include <armor_durability_status/Api.hpp>
#include <armor_durability_status/memory/Signatures.hpp>

namespace armor_durability_status::sdk {

template <class Function>
Function function(memory::SignatureId id, const api::ApiV1* runtime = nullptr) {
    if (!runtime) runtime = api::find();
    const auto address = api::resolve(id, runtime);
    return address ? reinterpret_cast<Function>(address) : nullptr;
}

}
