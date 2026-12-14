#pragma once

#include <armor_durability_status/sdk/client/ClientInstance.hpp>

namespace armor_durability_status::core::terrain {

struct Build {
    sdk::RenderChunkBuilder* builder;
    const sdk::RenderChunkGeometry* geometry;
};

bool install();
const Build* current();
bool invalidateAll(sdk::ClientInstance* client);

}
