#pragma once

#if defined(__GNUC__) || defined(__clang__)
#define EVENTS_ARMOR_HUD_API __attribute__((visibility("default")))
#else
#define EVENTS_ARMOR_HUD_API
#endif
