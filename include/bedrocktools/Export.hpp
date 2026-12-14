#pragma once

#if defined(__GNUC__) || defined(__clang__)
#define ARMOR_DURABILITY_STATUS_API __attribute__((visibility("default")))
#else
#define ARMOR_DURABILITY_STATUS_API
#endif
