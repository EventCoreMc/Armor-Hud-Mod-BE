#include "core/Runtime.hpp"
#include <pl/Mod.hpp>

class EventsArmorHudMod {
public:
    static EventsArmorHudMod& instance() {
        static EventsArmorHudMod mod;
        return mod;
    }

    bool load(pl::mod::ModContext& context) { return events_armor_hud::core::Runtime::get().load(context); }
    bool enable(pl::mod::ModContext& context) { return events_armor_hud::core::Runtime::get().enable(context); }
    bool disable(pl::mod::ModContext& context) { return events_armor_hud::core::Runtime::get().disable(context); }
    bool unload(pl::mod::ModContext& context) { return events_armor_hud::core::Runtime::get().unload(context); }
};

PL_REGISTER_MOD(EventsArmorHudMod, EventsArmorHudMod::instance())
