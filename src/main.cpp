#include "core/Runtime.hpp"
#include <pl/Mod.hpp>

class ArmorDurabilityStatusMod {
public:
    static ArmorDurabilityStatusMod& instance() {
        static ArmorDurabilityStatusMod mod;
        return mod;
    }

    bool load(pl::mod::ModContext& context) { return armor_durability_status::core::Runtime::get().load(context); }
    bool enable(pl::mod::ModContext& context) { return armor_durability_status::core::Runtime::get().enable(context); }
    bool disable(pl::mod::ModContext& context) { return armor_durability_status::core::Runtime::get().disable(context); }
    bool unload(pl::mod::ModContext& context) { return armor_durability_status::core::Runtime::get().unload(context); }
};

PL_REGISTER_MOD(ArmorDurabilityStatusMod, ArmorDurabilityStatusMod::instance())
