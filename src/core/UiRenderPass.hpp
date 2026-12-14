#pragma once

namespace armor_durability_status::core::uirender {

using Callback = void (*)(void*, void*);
bool subscribe(Callback callback);

}
