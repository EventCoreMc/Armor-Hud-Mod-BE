#pragma once

namespace armor_durability_status::sdk::connectionLatency {

void initialize();
void setSampling(bool enabled);
int currentPing();

}
