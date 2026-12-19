#pragma once

namespace events_armor_hud::core::uirender {

using Callback = void (*)(void*, void*);
bool subscribe(Callback callback);

}
