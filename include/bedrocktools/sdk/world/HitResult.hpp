#pragma once

#include <armor_durability_status/sdk/Memory.hpp>
#include <armor_durability_status/sdk/Offsets.hpp>
#include <armor_durability_status/sdk/Types.hpp>

namespace armor_durability_status::sdk {

class HitResult {
public:
    int type() const { return field<int>(this, offsets::HitResult::mType); }
    const Vec3& startPosition() const { return field<Vec3>(this, offsets::HitResult::mStartPos); }
    const Vec3& position() const { return field<Vec3>(this, offsets::HitResult::mPos); }
};

}
