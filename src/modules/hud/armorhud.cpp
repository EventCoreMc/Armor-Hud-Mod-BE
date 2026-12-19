#include "armorhud.hpp"
#include "UkuHudSound.hpp"

#include "core/GameHooks.hpp"
#include "core/UiRenderPass.hpp"
#include "core/memory/Hooks.hpp"
#include "launcher/OverlayBridge.hpp"
#include "modules/ModuleRegistry.hpp"

#include <armor_durability_status/sdk/world/ActorEquipment.hpp>
#include <armor_durability_status/memory/Signatures.hpp>
#include <armor_durability_status/sdk/Offsets.hpp>
#include <armor_durability_status/sdk/input/MoveInput.hpp>
#include <pl/ModMenuConfig.hpp>
#include <pl/memory/Vtable.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <iomanip>
#include <memory>
#include <mutex>
#include <random>
#include <span>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {

// ---------------------------------------------------------------------------
// Layout constants (GUI units, same values as uku's Armor Hud)
// ---------------------------------------------------------------------------
constexpr float kStepGui = 20.0f;            // old slot cell width (horizontal step)
constexpr float kSizeGui = 22.0f;            // old slot cell height (and offhand box)
constexpr float kVerticalStepGui = 22.0f;    // old slot cell height (vertical step)
constexpr float kOffhandOffsetGui = 29.0f;
constexpr float kAttackIndicatorOffsetGui = 23.0f;
constexpr float kWarningSizeGui = 8.0f;
constexpr float kItemInsetXGui = 2.0f;
constexpr float kItemInsetYGui = 3.0f;
constexpr float kVanillaItemSize = 16.0f;
constexpr const char* kHotbarTexturePath = "textures/ui/hotbar_1";
constexpr std::array<const char*, 4> kHotbarPiecePaths{
    "textures/ui/hotbar_0",
    "textures/ui/hotbar_1",
    "textures/ui/hotbar_2",
    "textures/ui/hotbar_3"
};
constexpr const char* kHotbarStartCapPath = "textures/ui/hotbar_start_cap";
constexpr const char* kHotbarEndCapPath = "textures/ui/hotbar_end_cap";
constexpr float kHotbarSlotAlpha = 186.0f / 255.0f;
constexpr float kHotbarCapAlpha = 0.65f;
constexpr float kHotbarTileWidth = 20.0f;
constexpr float kHotbarTileHeight = 22.0f;
// Rounded styles trim the outer rows of the hotbar tiles with UV slices.
constexpr int kHotbarCornerRadius = 5;  // Rounded Corners
constexpr int kHotbarRoundedRadius = 6; // Rounded
constexpr const char* kArmorSlotOverlayPath = "textures/ui/armors_slot_overlay";
constexpr std::size_t kArmorSlotOverlayFrames = 4;
constexpr const char* kWarningImageId = "armor_durability_status.warn";
constexpr float kTextLineHeightGui = 9.0f;
constexpr float kTextSizeGui = 8.0f;
constexpr float kTextInkHeightGui = 7.0f;
// With minecraft.ttf in the overlay the digits' bottom sits ~0.636 em above the y we pass in.
constexpr float kFontBaselineShiftEm = 14.0f / 22.0f;
constexpr float kTextTopToBaselineGui = kTextInkHeightGui + kFontBaselineShiftEm * kTextSizeGui;
constexpr float kStackCountRightGui = 18.0f;
constexpr float kStackCountBottomGui = 15.67f;

// Bedrock touch hotbar geometry measured on device (9 slots + "..." button).
constexpr float kHotbarWidthGui = 203.0f;
constexpr float kHotbarHeightGui = 22.0f;
constexpr float kHotbarBottomMarginGui = 1.33f;
constexpr float kHotbarGapGui = 7.0f; // gap between hotbar edge and HUD/offhand slot
// HOTBAR_OFFSET in uku is half of the Java hotbar (91) + 7; adapt to Bedrock's hotbar width.
constexpr float kHotbarOffsetGui = kHotbarWidthGui * 0.5f + kHotbarGapGui;

constexpr std::size_t kArmorSlotCount = 4;
constexpr std::size_t kSoundSlotCount = 6;
constexpr std::size_t kFillingContainerItemsOffset = armor_durability_status::sdk::offsets::Inventory::FillingContainerItems;
constexpr std::size_t kItemStackSize = armor_durability_status::sdk::offsets::Inventory::ItemStackSize;
constexpr std::size_t kMaxContainerSlots = 64;
constexpr const char* kMinecraftLibrary = "libminecraftpe.so";

// Minecraft font for overlay text (resources/minecraft.ttf, embedded at build time by bin2c).
const unsigned char kMinecraftFont[] = {
#include "minecraft.ttf.h"
};
constexpr const char* kMinecraftFontId = "armor_durability_status.minecraft";
std::atomic_bool minecraftFontRegistered{false};
std::atomic_bool warningImageRegistered{false};

void ensureMinecraftFont() {
    if (minecraftFontRegistered.load(std::memory_order_acquire)) return;
    if (pl::modmenu::registerFont(kMinecraftFontId,
            std::span<const unsigned char>(kMinecraftFont, sizeof(kMinecraftFont)))) {
        minecraftFontRegistered.store(true, std::memory_order_release);
    }
}

// ---------------------------------------------------------------------------
// Small math / colour helpers
// ---------------------------------------------------------------------------
struct RectangleArea {
    float x0;
    float x1;
    float y0;
    float y1;
};

struct UiVec2 {
    float x;
    float y;
};

struct Color {
    float r;
    float g;
    float b;
    float a;
};

struct Rgb {
    std::uint8_t r;
    std::uint8_t g;
    std::uint8_t b;
};

struct HotbarGeometry {
    float left;
    float right;
    float top;
    float bottom;
};

HotbarGeometry hotbarGeometry(float guiWidth, float guiHeight) {
    const float left = (guiWidth - kHotbarWidthGui) * 0.5f;
    const float bottom = guiHeight - kHotbarBottomMarginGui;
    return {left, left + kHotbarWidthGui, bottom - kHotbarHeightGui, bottom};
}

Rgb hsvToRgb(float hue, float saturation, float value) {
    const float h = std::clamp(hue, 0.0f, 1.0f) * 6.0f;
    const int sector = static_cast<int>(h) % 6;
    const float f = h - static_cast<float>(static_cast<int>(h));
    const float g = value * (1.0f - saturation);
    const float mid = value * (1.0f - f * saturation);
    const float j = value * (1.0f - (1.0f - f) * saturation);
    float r = value, gg = g, b = g;
    switch (sector) {
        case 0: r = value; gg = j; b = g; break;
        case 1: r = mid; gg = value; b = g; break;
        case 2: r = g; gg = value; b = j; break;
        case 3: r = g; gg = mid; b = value; break;
        case 4: r = j; gg = g; b = value; break;
        default: r = value; gg = g; b = mid; break;
    }
    auto toByte = [](float c) {
        return static_cast<std::uint8_t>(std::clamp(std::lround(c * 255.0f), 0L, 255L));
    };
    return {toByte(r), toByte(gg), toByte(b)};
}

// Same as vanilla ItemStack#getBarColor: hue = remainingFraction / 3, red -> yellow -> green.
Rgb barColorRgb(int damage, int maxDamage) {
    if (maxDamage <= 0) return {0, 255, 0};
    const float remaining = std::clamp(static_cast<float>(maxDamage - damage) / static_cast<float>(maxDamage), 0.0f, 1.0f);
    return hsvToRgb(remaining / 3.0f, 1.0f, 1.0f);
}

std::uint32_t argbOpaque(Rgb rgb) {
    return 0xFF000000u | (static_cast<std::uint32_t>(rgb.r) << 16) |
           (static_cast<std::uint32_t>(rgb.g) << 8) | static_cast<std::uint32_t>(rgb.b);
}

Color colorFromRgb(Rgb rgb, float alpha = 1.0f) {
    return {rgb.r / 255.0f, rgb.g / 255.0f, rgb.b / 255.0f, alpha};
}

// Same as vanilla ItemStack#getBarWidth: round(13 - damage * 13 / maxDamage), clamped 0..13.
int barWidthPixels(int damage, int maxDamage) {
    if (maxDamage <= 0) return 0;
    const float f = 13.0f - (static_cast<float>(damage) * 13.0f / static_cast<float>(maxDamage));
    return std::clamp(static_cast<int>(std::lround(f)), 0, 13);
}

bool shouldShowWarning(bool hasItem, int damage, int maxDamage, double minPercentage, int minValue) {
    if (!hasItem || maxDamage <= 0) return false;
    const double percentage = 1.0 - (static_cast<double>(damage) / static_cast<double>(maxDamage));
    return percentage <= minPercentage || (maxDamage - damage) <= minValue;
}

// display: 0 = Bar, 1 = Numeric, 2 = Percentage
std::string durabilityText(int display, int damage, int maxDamage) {
    if (display == 1) {
        return std::to_string(maxDamage - damage);
    }
    if (display == 2) {
        if (damage == 0) return {};
        const double percentage = 1.0 - (static_cast<double>(damage) / static_cast<double>(maxDamage));
        return std::to_string(static_cast<int>(std::floor(percentage * 100.0))) + "%";
    }
    return {};
}

int randomBobOffset(int intensity) {
    if (intensity <= 0) return 0;
    thread_local std::mt19937 rng{std::random_device{}()};
    std::uniform_int_distribution<int> distribution(0, intensity - 1);
    return distribution(rng) - (intensity + 1) / 2;
}

bool validRectangle(const RectangleArea& area) {
    return std::isfinite(area.x0) && std::isfinite(area.x1) && std::isfinite(area.y0) && std::isfinite(area.y1) &&
           area.x1 > area.x0 && area.y1 > area.y0;
}

// ---------------------------------------------------------------------------
// String / token helpers
// ---------------------------------------------------------------------------
std::string_view trimView(std::string_view value) {
    while (!value.empty() && (value.front() == ' ' || value.front() == '\t' || value.front() == '\r' || value.front() == '\n')) value.remove_prefix(1);
    while (!value.empty() && (value.back() == ' ' || value.back() == '\t' || value.back() == '\r' || value.back() == '\n')) value.remove_suffix(1);
    return value;
}

bool parseBoolString(std::string_view value, bool& out) {
    value = trimView(value);
    if (value == "true" || value == "1" || value == "True" || value == "TRUE") { out = true; return true; }
    if (value == "false" || value == "0" || value == "False" || value == "FALSE") { out = false; return true; }
    return false;
}

bool parseIntString(std::string_view value, int& out) {
    value = trimView(value);
    if (value.empty()) return false;
    std::string copy(value);
    char* end = nullptr;
    const long parsed = std::strtol(copy.c_str(), &end, 10);
    if (end == copy.c_str()) return false;
    while (*end == ' ' || *end == '\t') ++end;
    if (*end != '\0') return false;
    if (parsed < -1000000L || parsed > 1000000L) return false;
    out = static_cast<int>(parsed);
    return true;
}

bool parseDoubleString(std::string_view value, double& out) {
    value = trimView(value);
    if (value.empty()) return false;
    std::string copy(value);
    char* end = nullptr;
    const double parsed = std::strtod(copy.c_str(), &end);
    if (end == copy.c_str() || !std::isfinite(parsed)) return false;
    while (*end == ' ' || *end == '\t') ++end;
    if (*end != '\0') return false;
    out = parsed;
    return true;
}

std::string formatDoubleValue(double value) {
    std::ostringstream out;
    out << std::fixed << std::setprecision(4) << value;
    std::string text = out.str();
    while (!text.empty() && text.back() == '0') text.pop_back();
    if (!text.empty() && text.back() == '.') text.pop_back();
    if (text.empty()) text = "0";
    return text;
}

bool isSliderConfigKey(std::string_view key) {
    return key == "offsetX" || key == "offsetY" || key == "warningBobIntensity" ||
           key == "minDurabilityValue" || key == "minDurabilityPercentage";
}

ArmorHudModule::Style parseStyleValue(std::string_view value, ArmorHudModule::Style fallback) {
    value = trimView(value);
    if (value == "hotbar") return ArmorHudModule::Style::Hotbar;
    if (value == "rounded_corners") return ArmorHudModule::Style::RoundedCorners;
    if (value == "rounded") return ArmorHudModule::Style::Rounded;
    if (value == "none") return ArmorHudModule::Style::None;
    return fallback;
}
const char* styleToken(ArmorHudModule::Style value) {
    switch (value) {
        case ArmorHudModule::Style::Hotbar: return "hotbar";
        case ArmorHudModule::Style::RoundedCorners: return "rounded_corners";
        case ArmorHudModule::Style::Rounded: return "rounded";
        case ArmorHudModule::Style::None: return "none";
    }
    return "hotbar";
}

ArmorHudModule::WidgetShown parseWidgetShownValue(std::string_view value, ArmorHudModule::WidgetShown fallback) {
    value = trimView(value);
    if (value == "always") return ArmorHudModule::WidgetShown::Always;
    if (value == "if_any_present") return ArmorHudModule::WidgetShown::IfAnyPresent;
    if (value == "not_empty") return ArmorHudModule::WidgetShown::NotEmpty;
    if (value == "damaged_pieces") return ArmorHudModule::WidgetShown::DamagedPieces;
    return fallback;
}
const char* widgetShownToken(ArmorHudModule::WidgetShown value) {
    switch (value) {
        case ArmorHudModule::WidgetShown::Always: return "always";
        case ArmorHudModule::WidgetShown::IfAnyPresent: return "if_any_present";
        case ArmorHudModule::WidgetShown::NotEmpty: return "not_empty";
        case ArmorHudModule::WidgetShown::DamagedPieces: return "damaged_pieces";
    }
    return "not_empty";
}

ArmorHudModule::OffhandSlotBehavior parseOffhandBehaviorValue(std::string_view value, ArmorHudModule::OffhandSlotBehavior fallback) {
    value = trimView(value);
    if (value == "always_ignore") return ArmorHudModule::OffhandSlotBehavior::AlwaysIgnore;
    if (value == "adhere") return ArmorHudModule::OffhandSlotBehavior::Adhere;
    if (value == "always_leave_space") return ArmorHudModule::OffhandSlotBehavior::AlwaysLeaveSpace;
    return fallback;
}
const char* offhandBehaviorToken(ArmorHudModule::OffhandSlotBehavior value) {
    switch (value) {
        case ArmorHudModule::OffhandSlotBehavior::AlwaysIgnore: return "always_ignore";
        case ArmorHudModule::OffhandSlotBehavior::Adhere: return "adhere";
        case ArmorHudModule::OffhandSlotBehavior::AlwaysLeaveSpace: return "always_leave_space";
    }
    return "adhere";
}

ArmorHudModule::DurabilityDisplay parseDurabilityDisplayValue(std::string_view value, ArmorHudModule::DurabilityDisplay fallback) {
    value = trimView(value);
    if (value == "bar") return ArmorHudModule::DurabilityDisplay::Bar;
    if (value == "numeric") return ArmorHudModule::DurabilityDisplay::Numeric;
    if (value == "percentage") return ArmorHudModule::DurabilityDisplay::Percentage;
    return fallback;
}
const char* durabilityDisplayToken(ArmorHudModule::DurabilityDisplay value) {
    switch (value) {
        case ArmorHudModule::DurabilityDisplay::Bar: return "bar";
        case ArmorHudModule::DurabilityDisplay::Numeric: return "numeric";
        case ArmorHudModule::DurabilityDisplay::Percentage: return "percentage";
    }
    return "bar";
}

ArmorHudModule::Anchor parseAnchorValue(std::string_view value, ArmorHudModule::Anchor fallback) {
    value = trimView(value);
    if (value == "top_center") return ArmorHudModule::Anchor::TopCenter;
    if (value == "top") return ArmorHudModule::Anchor::Top;
    if (value == "vertical_center") return ArmorHudModule::Anchor::VertCenter;
    if (value == "bottom") return ArmorHudModule::Anchor::Bottom;
    if (value == "hotbar") return ArmorHudModule::Anchor::Hotbar;
    return fallback;
}
const char* anchorToken(ArmorHudModule::Anchor value) {
    switch (value) {
        case ArmorHudModule::Anchor::TopCenter: return "top_center";
        case ArmorHudModule::Anchor::Top: return "top";
        case ArmorHudModule::Anchor::VertCenter: return "vertical_center";
        case ArmorHudModule::Anchor::Bottom: return "bottom";
        case ArmorHudModule::Anchor::Hotbar: return "hotbar";
    }
    return "hotbar";
}

ArmorHudModule::Side parseSideValue(std::string_view value, ArmorHudModule::Side fallback) {
    value = trimView(value);
    if (value == "left") return ArmorHudModule::Side::Left;
    if (value == "right") return ArmorHudModule::Side::Right;
    return fallback;
}
const char* sideToken(ArmorHudModule::Side value) {
    return value == ArmorHudModule::Side::Left ? "left" : "right";
}

ArmorHudModule::Orientation parseOrientationValue(std::string_view value, ArmorHudModule::Orientation fallback) {
    value = trimView(value);
    if (value == "horizontal") return ArmorHudModule::Orientation::Horizontal;
    if (value == "vertical") return ArmorHudModule::Orientation::Vertical;
    return fallback;
}
const char* orientationToken(ArmorHudModule::Orientation value) {
    return value == ArmorHudModule::Orientation::Horizontal ? "horizontal" : "vertical";
}

// ---------------------------------------------------------------------------
// Rendering primitives
// ---------------------------------------------------------------------------
class ScopedShaderColor {
public:
    explicit ScopedShaderColor(void* screenContext) {
        if (!screenContext) return;
        mHolder = *reinterpret_cast<std::byte**>(static_cast<std::byte*>(screenContext) +
            armor_durability_status::sdk::offsets::ScreenContext::mColorHolder);
        if (!mHolder) return;
        std::memcpy(mSaved.data(), mHolder, sizeof(mSaved));
        const std::array<float, 4> white{1.0f, 1.0f, 1.0f, 1.0f};
        std::memcpy(mHolder, white.data(), sizeof(white));
        markDirty();
    }

    ~ScopedShaderColor() {
        if (!mHolder) return;
        std::memcpy(mHolder, mSaved.data(), sizeof(mSaved));
        markDirty();
    }

    explicit operator bool() const { return mHolder != nullptr; }
    ScopedShaderColor(const ScopedShaderColor&) = delete;
    ScopedShaderColor& operator=(const ScopedShaderColor&) = delete;

private:
    void markDirty() {
        mHolder[armor_durability_status::sdk::offsets::ShaderColor::mDirty] = std::byte{1};
    }

    std::byte* mHolder = nullptr;
    std::array<float, 4> mSaved{};
};

struct ClientTexture {
    std::byte storage[24]{};
};

struct BedrockTextureData {
    ClientTexture clientTexture;
};

class ResourceLocation {
public:
    enum class FileSystem : int { UserPackage = 0 };
    FileSystem fileSystem = FileSystem::UserPackage;
    std::string path;
    std::uint64_t pathHash = 0;
    std::uint64_t fullHash = 0;

    explicit ResourceLocation(std::string_view value) : path(value) {
        constexpr std::uint64_t offset = 1469598103934665603ULL;
        constexpr std::uint64_t prime = 1099511628211ULL;
        std::uint64_t hash = offset;
        for (unsigned char ch : path) hash = static_cast<std::uint64_t>(ch) ^ (prime * hash);
        pathHash = hash;
        fullHash = pathHash ^ static_cast<std::uint64_t>(fileSystem);
    }
};

class TexturePtr {
public:
    std::shared_ptr<const BedrockTextureData> clientTexture;
    std::shared_ptr<ResourceLocation> resourceLocation;

    const ClientTexture& getClientTexture() const {
        static const ClientTexture empty{};
        return clientTexture ? clientTexture->clientTexture : empty;
    }
};

class HashedString {
public:
    std::uint64_t hash = 0;
    std::string value;
    mutable const HashedString* lastMatch = nullptr;

    explicit HashedString(const char* text) : value(text ? text : "") {
        if (value.empty()) return;
        constexpr std::uint64_t offset = 0xCBF29CE484222325ULL;
        constexpr std::uint64_t prime = 0x100000001B3ULL;
        std::uint64_t result = offset;
        for (char character : value) {
            result = static_cast<std::uint64_t>(static_cast<unsigned char>(character)) ^ (prime * result);
        }
        hash = result;
    }
};

using HudCameraRendererFn = void (*)(void*, void*, void*, void*, int);
using BaseActorRenderContextCtorFn = void (*)(void*, void*, void*, void*);
using NbtTreeFindFn = void* (*)(void*, const void*);
using ItemStackBaseGetRawNameIdFn = std::string (*)(void*);
using ItemRendererRenderGuiItemNewFn = std::uint64_t (*)(
    void*, void*, void*, unsigned int, unsigned char, std::uint64_t,
    float, float, float, float, float);

struct NbtTreeKey {
    const char* data;
    std::size_t len;
};

namespace mem = armor_durability_status::memory;
namespace offsets = armor_durability_status::sdk::offsets;

HudCameraRendererFn hudCameraRendererOriginal = nullptr;
BaseActorRenderContextCtorFn baseActorRenderContextCtor = nullptr;
NbtTreeFindFn nbtTreeFind = nullptr;
ItemStackBaseGetRawNameIdFn itemStackBaseGetRawNameId = nullptr;
ItemRendererRenderGuiItemNewFn itemRendererRenderGuiItemNew = nullptr;
std::vector<ArmorHudModule*> moduleInstances;
std::mutex moduleInstancesMutex;
armor_durability_status::hooks::Handle hudRendererHook = nullptr;

template <class Function>
Function resolveFunction(mem::SignatureId id) {
    return reinterpret_cast<Function>(mem::resolve(id));
}

void* getLocalPlayer(void* client) {
    using Fn = void* (*)(void*);
    const Fn fn = resolveFunction<Fn>(mem::SignatureId::ClientInstanceGetLocalPlayer);
    return client && fn ? fn(client) : nullptr;
}

void* getCarriedItem(void* player) {
    using Fn = void* (*)(void*);
    const Fn fn = resolveFunction<Fn>(mem::SignatureId::PlayerGetCarriedItem);
    return player && fn ? fn(player) : nullptr;
}

void* getMinecraftGame(void* client) {
    if (!client) return nullptr;
    using Fn = void* (*)(void*);
    const Fn fn = resolveFunction<Fn>(mem::SignatureId::ClientInstanceGetMinecraftGame);
    if (fn) {
        if (void* game = fn(client)) return game;
    }
    return *reinterpret_cast<void**>(reinterpret_cast<std::byte*>(client) +
        offsets::ShulkerPreview::ClientInstanceMinecraftGame);
}

void* getStackItem(void* stack) {
    if (!stack) return nullptr;
    void* counter = *reinterpret_cast<void**>(reinterpret_cast<std::byte*>(stack) +
        offsets::ShulkerPreview::ItemStackBaseItem);
    if (!counter) return nullptr;
    return *reinterpret_cast<void**>(reinterpret_cast<std::byte*>(counter) +
        offsets::ShulkerPreview::SharedCounterPointer);
}

short getMaxDamage(void* stack) {
    using Fn = short (*)(const void*);
    const Fn fn = resolveFunction<Fn>(mem::SignatureId::ItemGetMaxDamage);
    return stack && fn ? fn(stack) : 0;
}

unsigned int getItemAnimationFrame(void* item, void* localPlayer, void* stack) {
    if (!item || !localPlayer || !stack) return 0;
    using Fn = unsigned int (*)(void*, void*, int, void*, int);
    const Fn fn = resolveFunction<Fn>(mem::SignatureId::ItemGetAnimationFrameFor);
    return fn ? fn(item, localPlayer, 0, stack, 1) : 0;
}

RectangleArea getFullClippingRectangle(void* context) {
    using Fn = RectangleArea (*)(void*);
    const Fn fn = resolveFunction<Fn>(mem::SignatureId::MinecraftUIRenderContextGetFullClippingRectangle);
    return context && fn ? fn(context) : RectangleArea{};
}

TexturePtr getTexture(void* context, const ResourceLocation& location) {
    using Fn = TexturePtr (*)(void*, const ResourceLocation&, bool);
    const Fn fn = resolveFunction<Fn>(mem::SignatureId::MinecraftUIRenderContextGetTexture);
    return context && fn ? fn(context, location, false) : TexturePtr{};
}

void drawImage(void* context, const ClientTexture& texture, const UiVec2& position, const UiVec2& size,
               UiVec2 uv = {0.0f, 0.0f}, UiVec2 uvSize = {1.0f, 1.0f}) {
    using Fn = void (*)(void*, const ClientTexture&, const UiVec2&, const UiVec2&, const UiVec2&, const UiVec2&, bool);
    const Fn fn = resolveFunction<Fn>(mem::SignatureId::MinecraftUIRenderContextDrawImage);
    if (context && fn) fn(context, texture, position, size, uv, uvSize, false);
}

void fillRectangle(void* context, const RectangleArea& rect, const Color& color) {
    using Fn = void (*)(void*, const RectangleArea&, const Color&);
    const Fn fn = resolveFunction<Fn>(mem::SignatureId::MinecraftUIRenderContextFillRectangle);
    if (context && fn) fn(context, rect, color);
}

void flushImages(void* context, float alpha = 1.0f) {
    using Fn = void (*)(void*, const Color&, float, const HashedString&);
    const Fn fn = resolveFunction<Fn>(mem::SignatureId::MinecraftUIRenderContextFlushImages);
    if (!context || !fn) return;
    static const HashedString material("ui_flush");
    static constexpr Color color{1.0f, 1.0f, 1.0f, 1.0f};
    fn(context, color, alpha, material);
}

void setHudOpacity(void* context, float opacity) {
    if (!context) return;
    void* screenContext = *reinterpret_cast<void**>(reinterpret_cast<std::byte*>(context) +
        offsets::ShulkerPreview::MinecraftUIRenderContextScreenContext);
    if (!screenContext) return;
    auto* constantBuffers = *reinterpret_cast<std::byte**>(reinterpret_cast<std::byte*>(screenContext) +
        offsets::ScreenContext::mActorShaderConstants);
    if (!constantBuffers) return;
    auto* shaderConstantBuffer = *reinterpret_cast<std::byte**>(constantBuffers +
        offsets::ActorShaderConstants::mHudOpacity);
    if (!shaderConstantBuffer) return;
    auto* opacityPtr = *reinterpret_cast<float**>(shaderConstantBuffer + offsets::ShaderConstant::mData);
    if (!opacityPtr) return;
    if (*opacityPtr != opacity) {
        *opacityPtr = opacity;
        *reinterpret_cast<std::uint8_t*>(shaderConstantBuffer + offsets::ShaderConstant::mDirty) = 1;
    }
}

bool needsTextureOpacityPass(void* stack) {
    if (!stack || !itemStackBaseGetRawNameId) return false;
    const std::string name = itemStackBaseGetRawNameId(stack);
    return name == "leather_helmet" ||
           name == "leather_chestplate" ||
           name == "leather_leggings" ||
           name == "leather_boots" ||
           name == "firework_star" ||
           name == "leather_horse_armor";
}

void destroyBaseActorRenderContext(void* context) {
    using Fn = void (*)(void*);
    const Fn fn = resolveFunction<Fn>(mem::SignatureId::BaseActorRenderContextDtor);
    if (context && fn) fn(context);
}

std::size_t containerSize(void* container) {
    if (!container) return 0;
    auto* bytes = reinterpret_cast<std::byte*>(container);
    const auto begin = *reinterpret_cast<std::uintptr_t*>(bytes + kFillingContainerItemsOffset);
    const auto end = *reinterpret_cast<std::uintptr_t*>(bytes + kFillingContainerItemsOffset + sizeof(void*));
    if (!begin || end < begin) return 0;
    const auto span = end - begin;
    if (span % kItemStackSize != 0) return 0;
    const auto count = span / kItemStackSize;
    return count <= kMaxContainerSlots ? count : 0;
}

void* containerStack(void* container, std::size_t slot) {
    if (!container) return nullptr;
    auto* bytes = reinterpret_cast<std::byte*>(container);
    const auto begin = *reinterpret_cast<std::uintptr_t*>(bytes + kFillingContainerItemsOffset);
    const auto end = *reinterpret_cast<std::uintptr_t*>(bytes + kFillingContainerItemsOffset + sizeof(void*));
    if (!begin || end < begin) return nullptr;
    const auto span = end - begin;
    if (span % kItemStackSize != 0) return nullptr;
    const auto count = span / kItemStackSize;
    if (slot >= count || count > kMaxContainerSlots) return nullptr;
    return reinterpret_cast<void*>(begin + slot * kItemStackSize);
}

int getStackDamage(void* stack) {
    if (!stack || !nbtTreeFind) return 0;
    auto* stackBytes = reinterpret_cast<std::byte*>(stack);
    void* compound = *reinterpret_cast<void**>(stackBytes + offsets::ShulkerPreview::ItemStackBaseUserData);
    if (!compound) return 0;
    NbtTreeKey key{"Damage", 6};
    auto* compoundBytes = reinterpret_cast<std::byte*>(compound);
    void* treeRoot = compoundBytes + offsets::ShulkerPreview::CompoundTagTreeRoot;
    void* treeEnd = compoundBytes + offsets::ShulkerPreview::CompoundTagTreeEnd;
    void* node = nbtTreeFind(treeRoot, &key);
    if (!node || node == treeEnd) return 0;
    auto* nodeBytes = reinterpret_cast<std::byte*>(node);
    const auto type = *reinterpret_cast<const std::uint32_t*>(nodeBytes + offsets::ShulkerPreview::NbtNodeType);
    if (type != 2 && type != 3) return 0;
    if (type == 2) {
        const auto damage = *reinterpret_cast<const std::int16_t*>(nodeBytes + offsets::ShulkerPreview::NbtNodeNumericValue);
        return std::max(0, static_cast<int>(damage));
    }
    const auto damage = *reinterpret_cast<const std::int32_t*>(nodeBytes + offsets::ShulkerPreview::NbtNodeNumericValue);
    return std::max(0, static_cast<int>(damage));
}

bool isStackEnchanted(void* stack) {
    if (!stack || !nbtTreeFind) return false;
    auto* stackBytes = reinterpret_cast<std::byte*>(stack);
    void* compound = *reinterpret_cast<void**>(stackBytes + offsets::ShulkerPreview::ItemStackBaseUserData);
    if (!compound) return false;
    NbtTreeKey key{"ench", 4};
    auto* compoundBytes = reinterpret_cast<std::byte*>(compound);
    void* treeRoot = compoundBytes + offsets::ShulkerPreview::CompoundTagTreeRoot;
    void* treeEnd = compoundBytes + offsets::ShulkerPreview::CompoundTagTreeEnd;
    void* node = nbtTreeFind(treeRoot, &key);
    return node && node != treeEnd;
}

int getStackCount(void* stack) {
    if (!stack) return 0;
    auto* base = reinterpret_cast<std::byte*>(stack);
    if (!*reinterpret_cast<std::uint8_t*>(base + offsets::Inventory::ItemStackValid)) return 0;
    return *reinterpret_cast<std::uint8_t*>(base + offsets::Inventory::ItemStackCount);
}

ActorEquipmentComponent* getEquipment(void* player) {
    if (!player) return nullptr;
    auto* context = reinterpret_cast<EntityContext*>(
        reinterpret_cast<std::uintptr_t>(player) + offsets::Actor::mEntityContext);
    return context->tryGetComponent<ActorEquipmentComponent>();
}

int getSelectedHotbarSlot(void* player) {
    if (!player) return 0;
    auto* inventory = *reinterpret_cast<std::byte**>(static_cast<std::byte*>(player) + offsets::Inventory::PlayerInventory);
    if (!inventory) return 0;
    int slot = 0;
    std::memcpy(&slot, inventory + offsets::Inventory::SelectedSlot, sizeof(slot));
    if (slot < 0 || slot > 8) return 0;
    return slot;
}

// ---------------------------------------------------------------------------
// Code-drawn art
// ---------------------------------------------------------------------------

// Fallback panel used only if the built-in hotbar textures are missing.
// style: 0 = Hotbar fallback, 1 = Rounded Corners, 2 = Rounded.
void drawPanel(void* context, float nx, float ny, float widthGui, float heightGui, int style, bool vertical, int count) {
    if (widthGui <= 1.0f || heightGui <= 1.0f) return;
    const int iw = std::max(2, static_cast<int>(std::lround(widthGui)));
    const int ih = std::max(2, static_cast<int>(std::lround(heightGui)));
    const int radius = (style == 2) ? 4 : 3;
    const bool dividers = (style == 0 || style == 1);
    const Color border = {0.0f, 0.0f, 0.0f, 0.84f};
    const Color fill = (style == 2) ? Color{0.055f, 0.055f, 0.055f, 0.62f} : Color{0.045f, 0.045f, 0.045f, 0.58f};
    const Color highlight = {1.0f, 1.0f, 1.0f, 0.08f};
    const Color innerShadow = {0.0f, 0.0f, 0.0f, 0.24f};
    const Color divider = {0.0f, 0.0f, 0.0f, 0.34f};

    const int r = std::min(radius, std::min(iw / 2, ih / 2));
    auto rect = [&](float x0, float y0, float x1, float y1, const Color& color) {
        if (x1 > x0 && y1 > y0) fillRectangle(context, {nx + x0, nx + x1, ny + y0, ny + y1}, color);
    };

    // Rounded corner rows (1 px border outline).
    for (int row = 0; row < r; ++row) {
        const int inset = r - 1 - row;
        const float x0 = static_cast<float>(inset);
        const float x1 = static_cast<float>(iw - inset);
        rect(x0, static_cast<float>(row), x1, static_cast<float>(row + 1), border);
        rect(x0, static_cast<float>(ih - 1 - row), x1, static_cast<float>(ih - row), border);
    }
    const float midTop = static_cast<float>(r - 1);
    const float midBottom = static_cast<float>(ih - r + 1);
    if (midBottom > midTop) {
        rect(0.0f, midTop, static_cast<float>(iw), midBottom, border);
        rect(1.0f, midTop, static_cast<float>(iw - 1), midBottom, fill);
    }
    for (int row = 1; row < r; ++row) {
        const int inset = r - 1 - row;
        const float x0 = static_cast<float>(inset + 1);
        const float x1 = static_cast<float>(iw - inset - 1);
        if (x1 > x0) {
            rect(x0, static_cast<float>(row), x1, static_cast<float>(row + 1), fill);
            rect(x0, static_cast<float>(ih - 1 - row), x1, static_cast<float>(ih - row), fill);
        }
    }

    // Subtle inner top highlight and bottom shadow.
    if (ih >= 6 && iw >= 6) {
        const int inset = r > 1 ? r - 2 : 0;
        rect(static_cast<float>(inset + 1), 1.0f, static_cast<float>(iw - inset - 1), 2.0f, highlight);
        rect(static_cast<float>(inset + 1), static_cast<float>(ih - 2), static_cast<float>(iw - inset - 1), static_cast<float>(ih - 1), innerShadow);
    }

    if (dividers && count > 1) {
        if (!vertical) {
            for (int k = 1; k < count; ++k) {
                const float x = static_cast<float>(k) * kStepGui;
                if (x > 2.0f && x < static_cast<float>(iw) - 2.0f) {
                    rect(x, 2.0f, x + 1.0f, static_cast<float>(ih) - 2.0f, divider);
                }
            }
        } else {
            for (int k = 1; k < count; ++k) {
                const float y = static_cast<float>(k) * kVerticalStepGui;
                if (y > 2.0f && y < static_cast<float>(ih) - 2.0f) {
                    rect(2.0f, y, static_cast<float>(iw) - 2.0f, y + 1.0f, divider);
                }
            }
        }
    }
}

// Old fast method: Bedrock's built-in hotbar slot textures (no resource pack).
bool drawHotbarTiles(void* context, float ox, float oy, float stripX, float stripY, int count, bool vertical) {
    if (count <= 0) return false;
    bool drewAny = false;
    for (int i = 0; i < count; ++i) {
        const float cellX = stripX + (vertical ? 0.0f : kStepGui * static_cast<float>(i));
        const float cellY = stripY + (vertical ? kVerticalStepGui * static_cast<float>(i) : 0.0f);
        const int pathIndex = std::clamp(i, 0, 3);
        TexturePtr tex = getTexture(context, ResourceLocation(kHotbarPiecePaths[static_cast<std::size_t>(pathIndex)]));
        if (!tex.clientTexture) tex = getTexture(context, ResourceLocation(kHotbarTexturePath));
        if (!tex.clientTexture) continue;
        drawImage(context, tex.getClientTexture(), {ox + cellX, oy + cellY}, {kStepGui, kSizeGui});
        flushImages(context, kHotbarSlotAlpha);
        drewAny = true;
    }
    if (!drewAny) return false;
    if (!vertical) {
        TexturePtr startCap = getTexture(context, ResourceLocation(kHotbarStartCapPath));
        TexturePtr endCap = getTexture(context, ResourceLocation(kHotbarEndCapPath));
        if (startCap.clientTexture || endCap.clientTexture) {
            const float firstX = stripX;
            const float lastX = stripX + kStepGui * static_cast<float>(count);
            bool drewCap = false;
            if (startCap.clientTexture) {
                drawImage(context, startCap.getClientTexture(), {ox + firstX - 1.0f, oy + stripY}, {1.0f, kSizeGui});
                drewCap = true;
            }
            if (endCap.clientTexture) {
                drawImage(context, endCap.getClientTexture(), {ox + lastX, oy + stripY}, {1.0f, kSizeGui});
                drewCap = true;
            }
            if (drewCap) flushImages(context, kHotbarCapAlpha);
        }
    }
    return true;
}

// Draws one UV-cropped part of a hotbar slot tile. Source values are in tile pixels
// (20x22), destination values are GUI units.
void drawHotbarSlice(void* context, const ClientTexture& texture,
                     float dstX, float dstY, float dstW, float dstH,
                     float srcX, float srcY, float srcW, float srcH) {
    if (dstW <= 0.0f || dstH <= 0.0f || srcW <= 0.0f || srcH <= 0.0f) return;
    drawImage(context, texture, {dstX, dstY}, {dstW, dstH},
              {srcX / kHotbarTileWidth, srcY / kHotbarTileHeight},
              {srcW / kHotbarTileWidth, srcH / kHotbarTileHeight});
}

bool getHotbarTile(void* context, int cell, ClientTexture& out) {
    const char* path = kHotbarPiecePaths[static_cast<std::size_t>(std::clamp(cell, 0, 3))];
    TexturePtr tex = getTexture(context, ResourceLocation(path));
    if (!tex.clientTexture) tex = getTexture(context, ResourceLocation(kHotbarTexturePath));
    if (!tex.clientTexture) return false;
    out = tex.getClientTexture();
    return true;
}

// Rounded style: one continuous rounded bar made from the hotbar slot texture.
// The outer rows of the left/right caps are trimmed with UV slices so the corners are
// rounded; the middle is one stretched band. One texture, one flush.
bool drawRoundedHotbarStrip(void* context, float ox, float oy, float x0, float y0, int count, bool vertical) {
    if (count <= 0) return false;
    TexturePtr tex = getTexture(context, ResourceLocation(kHotbarTexturePath));
    if (!tex.clientTexture) return false;
    const ClientTexture clientTex = tex.getClientTexture();
    constexpr int radius = kHotbarRoundedRadius;
    constexpr int cap = 8;
    constexpr int trimRows = radius - 1;
    const float ax = ox + x0;
    const float ay = oy + y0;
    const float tw = kHotbarTileWidth;
    const float th = kHotbarTileHeight;

    if (!vertical) {
        const float w = kStepGui * static_cast<float>(count);
        // Middle band (stretched horizontally across the strip).
        drawHotbarSlice(context, clientTex, ax + cap, ay, w - 2.0f * cap, th,
                        cap, 0.0f, tw - 2.0f * cap, th);
        for (int y = 0; y < trimRows; ++y) {
            const float inset = static_cast<float>(trimRows - y);
            const float sy = static_cast<float>(y);
            const float syB = th - 1.0f - sy;
            // Left cap: trim the top-left and bottom-left corners.
            drawHotbarSlice(context, clientTex, ax + inset, ay + sy, cap - inset, 1.0f,
                            inset, sy, cap - inset, 1.0f);
            drawHotbarSlice(context, clientTex, ax + inset, ay + syB, cap - inset, 1.0f,
                            inset, syB, cap - inset, 1.0f);
            // Right cap: trim the top-right and bottom-right corners.
            drawHotbarSlice(context, clientTex, ax + w - cap, ay + sy, cap - inset, 1.0f,
                            tw - cap, sy, cap - inset, 1.0f);
            drawHotbarSlice(context, clientTex, ax + w - cap, ay + syB, cap - inset, 1.0f,
                            tw - cap, syB, cap - inset, 1.0f);
        }
        const float bodyY = static_cast<float>(trimRows);
        const float bodyH = th - 2.0f * static_cast<float>(trimRows);
        drawHotbarSlice(context, clientTex, ax, ay + bodyY, cap, bodyH,
                        0.0f, bodyY, cap, bodyH);
        drawHotbarSlice(context, clientTex, ax + w - cap, ay + bodyY, cap, bodyH,
                        tw - cap, bodyY, cap, bodyH);
    } else {
        const float h = kVerticalStepGui * static_cast<float>(count);
        for (int y = 0; y < trimRows; ++y) {
            const float inset = static_cast<float>(trimRows - y);
            const float sy = static_cast<float>(y);
            const float syB = th - 1.0f - sy;
            const float dyB = ay + h - 1.0f - sy;
            drawHotbarSlice(context, clientTex, ax + inset, ay + sy, tw - 2.0f * inset, 1.0f,
                            inset, sy, tw - 2.0f * inset, 1.0f);
            drawHotbarSlice(context, clientTex, ax + inset, dyB, tw - 2.0f * inset, 1.0f,
                            inset, syB, tw - 2.0f * inset, 1.0f);
        }
        const float topFullY = static_cast<float>(trimRows);
        const float capFullH = static_cast<float>(cap - trimRows);
        drawHotbarSlice(context, clientTex, ax, ay + topFullY, tw, capFullH,
                        0.0f, topFullY, tw, capFullH);
        const float midSrcY = static_cast<float>(cap);
        const float midSrcH = th - 2.0f * static_cast<float>(cap);
        drawHotbarSlice(context, clientTex, ax, ay + cap, tw, h - 2.0f * cap,
                        0.0f, midSrcY, tw, midSrcH);
        const float bottomFullSrcY = th - static_cast<float>(cap);
        drawHotbarSlice(context, clientTex, ax, ay + h - cap, tw, capFullH,
                        0.0f, bottomFullSrcY, tw, capFullH);
    }
    flushImages(context, kHotbarSlotAlpha);
    return true;
}

// Rounded Corners style: the old per-cell hotbar tiles with rounded outer corners.
// Only the first and last cells are trimmed; middle cells stay full hotbar slots.
bool drawRoundedCornerHotbarTiles(void* context, float ox, float oy, float x0, float y0, int count, bool vertical) {
    if (count <= 0) return false;
    constexpr int radius = kHotbarCornerRadius;
    constexpr int trimRows = radius - 1;
    const float tw = kHotbarTileWidth;
    const float th = kHotbarTileHeight;
    const float ax = ox + x0;
    const float ay = oy + y0;
    const float bodyY = static_cast<float>(trimRows);
    const float bodyH = th - 2.0f * static_cast<float>(trimRows);

    if (count == 1) {
        ClientTexture tile{};
        if (!getHotbarTile(context, 0, tile)) return false;
        for (int y = 0; y < trimRows; ++y) {
            const float inset = static_cast<float>(trimRows - y);
            const float sy = static_cast<float>(y);
            const float syB = th - 1.0f - sy;
            drawHotbarSlice(context, tile, ax + inset, ay + sy, tw - 2.0f * inset, 1.0f,
                            inset, sy, tw - 2.0f * inset, 1.0f);
            drawHotbarSlice(context, tile, ax + inset, ay + syB, tw - 2.0f * inset, 1.0f,
                            inset, syB, tw - 2.0f * inset, 1.0f);
        }
        drawHotbarSlice(context, tile, ax, ay + bodyY, tw, bodyH, 0.0f, bodyY, tw, bodyH);
        flushImages(context, kHotbarSlotAlpha);
        return true;
    }

    if (!vertical) {
        // First cell: round the two left corners.
        ClientTexture first{};
        if (!getHotbarTile(context, 0, first)) return false;
        for (int y = 0; y < trimRows; ++y) {
            const float inset = static_cast<float>(trimRows - y);
            const float sy = static_cast<float>(y);
            const float syB = th - 1.0f - sy;
            drawHotbarSlice(context, first, ax + inset, ay + sy, tw - inset, 1.0f,
                            inset, sy, tw - inset, 1.0f);
            drawHotbarSlice(context, first, ax + inset, ay + syB, tw - inset, 1.0f,
                            inset, syB, tw - inset, 1.0f);
        }
        drawHotbarSlice(context, first, ax, ay + bodyY, tw, bodyH, 0.0f, bodyY, tw, bodyH);
        flushImages(context, kHotbarSlotAlpha);

        for (int cell = 1; cell < count - 1; ++cell) {
            ClientTexture mid{};
            if (!getHotbarTile(context, cell, mid)) continue;
            drawHotbarSlice(context, mid, ax + kStepGui * static_cast<float>(cell), ay, tw, th,
                            0.0f, 0.0f, tw, th);
            flushImages(context, kHotbarSlotAlpha);
        }

        // Last cell: round the two right corners.
        ClientTexture last{};
        if (!getHotbarTile(context, count - 1, last)) return false;
        const float lx = ax + kStepGui * static_cast<float>(count - 1);
        for (int y = 0; y < trimRows; ++y) {
            const float inset = static_cast<float>(trimRows - y);
            const float sy = static_cast<float>(y);
            const float syB = th - 1.0f - sy;
            drawHotbarSlice(context, last, lx, ay + sy, tw - inset, 1.0f,
                            0.0f, sy, tw - inset, 1.0f);
            drawHotbarSlice(context, last, lx, ay + syB, tw - inset, 1.0f,
                            0.0f, syB, tw - inset, 1.0f);
        }
        drawHotbarSlice(context, last, lx, ay + bodyY, tw, bodyH, 0.0f, bodyY, tw, bodyH);
        flushImages(context, kHotbarSlotAlpha);
        return true;
    }

    // Top cell: round the two top corners; lower rows stay full.
    ClientTexture top{};
    if (!getHotbarTile(context, 0, top)) return false;
    for (int y = 0; y < trimRows; ++y) {
        const float inset = static_cast<float>(trimRows - y);
        const float sy = static_cast<float>(y);
        drawHotbarSlice(context, top, ax + inset, ay + sy, tw - 2.0f * inset, 1.0f,
                        inset, sy, tw - 2.0f * inset, 1.0f);
    }
    drawHotbarSlice(context, top, ax, ay + bodyY, tw, th - bodyY, 0.0f, bodyY, tw, th - bodyY);
    flushImages(context, kHotbarSlotAlpha);

    for (int cell = 1; cell < count - 1; ++cell) {
        ClientTexture mid{};
        if (!getHotbarTile(context, cell, mid)) continue;
        drawHotbarSlice(context, mid, ax, ay + kVerticalStepGui * static_cast<float>(cell), tw, th,
                        0.0f, 0.0f, tw, th);
        flushImages(context, kHotbarSlotAlpha);
    }

    // Bottom cell: round the two bottom corners; upper rows stay full.
    ClientTexture bottom{};
    if (!getHotbarTile(context, count - 1, bottom)) return false;
    const float ly = ay + kVerticalStepGui * static_cast<float>(count - 1);
    drawHotbarSlice(context, bottom, ax, ly, tw, th - static_cast<float>(trimRows),
                    0.0f, 0.0f, tw, th - static_cast<float>(trimRows));
    for (int y = 0; y < trimRows; ++y) {
        const float inset = static_cast<float>(trimRows - y);
        const float syB = th - 1.0f - static_cast<float>(y);
        drawHotbarSlice(context, bottom, ax + inset, ly + syB, tw - 2.0f * inset, 1.0f,
                        inset, syB, tw - 2.0f * inset, 1.0f);
    }
    flushImages(context, kHotbarSlotAlpha);
    return true;
}

// uku's 8x8 warning icon (warn.png) reproduced as code pixel data.
// Palette: 0 transparent, 1 #9D0D0D, 2 #E4B9B9, 3 #DD3232, 4 #EABDBD,
// 5 #D22323, 6 #B90F0F, 7 #8C0B0B, 8 #740A0A.
constexpr std::uint8_t kWarningPixels[8][8] = {
    {0, 0, 1, 1, 1, 1, 0, 0},
    {0, 2, 3, 4, 5, 2, 7, 0},
    {1, 4, 5, 2, 6, 2, 6, 8},
    {1, 4, 6, 2, 6, 2, 6, 8},
    {1, 5, 6, 6, 6, 6, 6, 8},
    {1, 2, 6, 2, 6, 2, 6, 8},
    {0, 7, 6, 6, 6, 6, 8, 0},
    {0, 0, 8, 8, 8, 8, 0, 0},
};
constexpr Rgb kWarningPalette[9] = {
    {0, 0, 0},
    {157, 13, 13},
    {228, 185, 185},
    {221, 50, 50},
    {234, 189, 189},
    {210, 35, 35},
    {185, 15, 15},
    {140, 11, 11},
    {116, 10, 10},
};

// Code-generated RGBA warning image, registered with the overlay once.
// This replaces dozens of per-pixel native rectangles with one cached overlay image.
std::array<std::uint8_t, 8 * 8 * 4> buildWarningRgba() {
    std::array<std::uint8_t, 8 * 8 * 4> pixels{};
    for (int y = 0; y < 8; ++y) {
        for (int x = 0; x < 8; ++x) {
            const std::uint8_t index = kWarningPixels[y][x];
            if (index == 0) continue;
            const Rgb color = kWarningPalette[index];
            const std::size_t offset = static_cast<std::size_t>((y * 8 + x) * 4);
            pixels[offset] = color.r;
            pixels[offset + 1] = color.g;
            pixels[offset + 2] = color.b;
            pixels[offset + 3] = 255;
        }
    }
    return pixels;
}

void ensureWarningImage() {
    if (warningImageRegistered.load(std::memory_order_acquire)) return;
    static const std::array<std::uint8_t, 8 * 8 * 4> pixels = buildWarningRgba();
    if (pl::modmenu::registerImage(kWarningImageId,
            std::span<const unsigned char>(pixels.data(), pixels.size()), 8, 8)) {
        warningImageRegistered.store(true, std::memory_order_release);
    }
}

// Fallback only used if the overlay cannot register images.
void drawWarningIcon(void* context, float nx, float ny) {
    for (int row = 0; row < 8; ++row) {
        int col = 0;
        while (col < 8) {
            const std::uint8_t index = kWarningPixels[row][col];
            if (index == 0) { ++col; continue; }
            int end = col + 1;
            while (end < 8 && kWarningPixels[row][end] == index) ++end;
            fillRectangle(context,
                {nx + static_cast<float>(col), nx + static_cast<float>(end), ny + static_cast<float>(row), ny + static_cast<float>(row + 1)},
                colorFromRgb(kWarningPalette[index], 1.0f));
            col = end;
        }
    }
}

// ---------------------------------------------------------------------------
// Runtime item info
// ---------------------------------------------------------------------------
struct ArmorInfo {
    int piece = 0;
    void* stack = nullptr;
    void* item = nullptr;
    bool hasItem = false;
    int damage = 0;
    int maxDamage = 0;
    int count = 0;
};

// Old fast method: vanilla empty armor-slot icons from Bedrock's built-in strip texture.
bool drawEmptyArmorIcons(void* context, float ox, float oy, float stripX, float stripY,
                         const std::array<ArmorInfo, kArmorSlotCount>& entries, int entryCount, bool vertical) {
    if (entryCount <= 0) return false;
    TexturePtr overlay = getTexture(context, ResourceLocation(kArmorSlotOverlayPath));
    if (!overlay.clientTexture) return false;
    const ClientTexture clientTex = overlay.getClientTexture();
    constexpr float frameWidth = 1.0f / static_cast<float>(kArmorSlotOverlayFrames);
    bool drewAny = false;
    for (int i = 0; i < entryCount; ++i) {
        const ArmorInfo& entry = entries[static_cast<std::size_t>(i)];
        if (entry.hasItem || entry.piece < 0 || entry.piece >= 4) continue;
        const float slotX = stripX + (vertical ? 0.0f : kStepGui * static_cast<float>(i));
        const float slotY = stripY + (vertical ? kVerticalStepGui * static_cast<float>(i) : 0.0f);
        drawImage(context, clientTex,
                  {ox + slotX + kItemInsetXGui, oy + slotY + kItemInsetYGui},
                  {kVanillaItemSize, kVanillaItemSize},
                  {static_cast<float>(entry.piece) * frameWidth, 0.0f}, {frameWidth, 1.0f});
        drewAny = true;
    }
    return drewAny;
}

struct HandInfo {
    void* stack = nullptr;
    void* item = nullptr;
    bool hasItem = false;
    int damage = 0;
    int maxDamage = 0;
};

// ---------------------------------------------------------------------------
// Hooks
// ---------------------------------------------------------------------------
void renderPass(void* context, void*) {
    if (!context || !armor_durability_status::launcher::isHudScreenOpen()) return;
    void* client = *reinterpret_cast<void**>(reinterpret_cast<std::byte*>(context) +
        offsets::ShulkerPreview::MinecraftUIRenderContextClient);
    if (!client) return;
    void* knownClient = armor_durability_status::core::gamehooks::clientInstance();
    if (knownClient && knownClient != client) return;
    ArmorHudModule* instances[8]{};
    std::size_t count = 0;
    {
        std::lock_guard lock(moduleInstancesMutex);
        for (auto* instance : moduleInstances) {
            if (count < 8) instances[count++] = instance;
        }
    }
    for (std::size_t i = 0; i < count; ++i) {
        if (instances[i] && instances[i]->enabled) instances[i]->renderNative(context, client);
    }
}

void hudCameraRendererDetour(void* self, void* context, void* client, void* owner, int pass) {
    if (hudCameraRendererOriginal) hudCameraRendererOriginal(self, context, client, owner, pass);
    if (!context || !client || !armor_durability_status::launcher::isHudScreenOpen()) return;
    ArmorHudModule* instances[8]{};
    std::size_t count = 0;
    {
        std::lock_guard lock(moduleInstancesMutex);
        for (auto* instance : moduleInstances) {
            if (count < 8) instances[count++] = instance;
        }
    }
    for (std::size_t i = 0; i < count; ++i) {
        if (instances[i] && instances[i]->enabled) instances[i]->renderNative(context, client);
    }
}

} // namespace

// ===========================================================================
// ArmorHudModule
// ===========================================================================
ArmorHudModule::ArmorHudModule()
    : Module("Armor HUD", "Displays armor and hand durability on the HUD.") {
    // Keep the old module id so launcher menu toggle state still lines up.
    moduleId = "armor_durability_status.ArmorHUD";
    masterEnabled = true;
    keybindActive = true;
    hideInHudEditor = true;
    updateEnabledState();
    {
        std::lock_guard lock(moduleInstancesMutex);
        moduleInstances.push_back(this);
    }
}

ArmorHudModule::~ArmorHudModule() {
    bool last = false;
    {
        std::lock_guard lock(moduleInstancesMutex);
        moduleInstances.erase(std::remove(moduleInstances.begin(), moduleInstances.end(), this), moduleInstances.end());
        last = moduleInstances.empty();
    }
    if (last) {
        if (hudRendererHook) {
            armor_durability_status::hooks::remove(hudRendererHook);
            hudRendererHook = nullptr;
            hudCameraRendererOriginal = nullptr;
        }
    }
}

void ArmorHudModule::onInit() {
    ensureMinecraftFont();
    ensureWarningImage();
    baseActorRenderContextCtor = reinterpret_cast<BaseActorRenderContextCtorFn>(
        mem::resolve(mem::SignatureId::BaseActorRenderContextCtor));
    nbtTreeFind = reinterpret_cast<NbtTreeFindFn>(mem::resolve(mem::SignatureId::NbtTreeFind));
    itemStackBaseGetRawNameId = reinterpret_cast<ItemStackBaseGetRawNameIdFn>(
        mem::resolve(mem::SignatureId::ItemStackBaseGetRawNameId));
    itemRendererRenderGuiItemNew = reinterpret_cast<ItemRendererRenderGuiItemNewFn>(
        mem::resolve(mem::SignatureId::ItemRendererRenderGuiItemNew));

    const std::uintptr_t hudRenderer = pl::memory::resolveVtableFunction(
        "17HudCameraRenderer", offsets::VTable::HudCameraRendererRender, kMinecraftLibrary);
    if (hudRenderer && !hudRendererHook) {
        hudRendererHook = armor_durability_status::hooks::install(
            reinterpret_cast<void*>(hudRenderer),
            reinterpret_cast<void*>(hudCameraRendererDetour),
            reinterpret_cast<void**>(&hudCameraRendererOriginal));
    }
    if (!hudRendererHook) {
        armor_durability_status::core::uirender::subscribe(renderPass);
    }
}

ArmorHudModule::Config ArmorHudModule::snapshotConfig() const {
    std::lock_guard lock(m_configMutex);
    return m_config;
}

void ArmorHudModule::onDisable() {
    {
        std::lock_guard lock(m_frameMutex);
        m_frame = FrameState{};
    }
    pl::modmenu::submitDrawCommands(moduleId, std::span<const pl::modmenu::DrawCommand>{});
    pl::modmenu::submitHudEditorElements(moduleId, std::span<const pl::modmenu::HudEditorElement>{});
}

void ArmorHudModule::onMenuRegistered() {
    using namespace pl::modmenu;
    std::lock_guard schemaLock(m_schemaMutex);
    m_schemaRefreshPending = false;
    const Config cfg = snapshotConfig();
    const bool enabledNow = masterEnabled;
    const int keybindNow = keybind;

    ConfigSchemaBuilder schema;
    schema.defaultCategory("style")
        .category("style", "Style", "Appearance, visibility and durability display")
        .category("position", "Position", "Where the armor HUD sits on screen")
        .category("warning", "Warning", "Low durability warning and breaking sound");

    auto makeNode = [&](const char* key, const char* title, const char* category, ConfigControlTypeV2 type,
                        const char* description = "") {
        ConfigNodeV2 node;
        node.id = key;
        node.key = key;
        node.category = category;
        node.title = title;
        node.description = description;
        node.type = type;
        return node;
    };
    auto addNode = [&](ConfigNodeV2 node, std::string defaultValue, std::string currentValue) {
        node.defaultValue = std::move(defaultValue);
        node.currentValue = std::move(currentValue);
        node.hasCurrentValue = true;
        schema.node(std::move(node));
    };
    auto boolString = [](bool value) { return std::string(value ? "true" : "false"); };
    auto addToggle = [&](const char* key, const char* title, const char* category, bool defaultValue, bool current,
                         const char* description = "") {
        auto node = makeNode(key, title, category, ConfigControlTypeV2::Toggle, description);
        addNode(std::move(node), boolString(defaultValue), boolString(current));
    };
    auto addChoice = [&](const char* key, const char* title, const char* category, const char* defaultValue,
                         const char* currentValue, std::vector<ConfigOptionV2> options,
                         const char* description = "") {
        auto node = makeNode(key, title, category, ConfigControlTypeV2::Choice, description);
        node.choiceStyle = options.size() > 3 ? ConfigChoiceStyleV2::Dropdown : ConfigChoiceStyleV2::Segmented;
        node.options = std::move(options);
        addNode(std::move(node), defaultValue, currentValue);
    };
    auto addIntSlider = [&](const char* key, const char* title, const char* category, int minValue, int maxValue,
                            int defaultValue, int currentValue, const char* description = "") {
        auto node = makeNode(key, title, category, ConfigControlTypeV2::SliderInt, description);
        node.minValue = std::to_string(minValue);
        node.maxValue = std::to_string(maxValue);
        node.step = "1";
        addNode(std::move(node), std::to_string(defaultValue), std::to_string(currentValue));
    };

    // Style tab (same order and labels as uku's StyleTab).
    addToggle("enabled", "Enabled", "style", true, enabledNow);
    addChoice("style", "Style", "style", "hotbar", styleToken(cfg.style),
              {{"hotbar", "Hotbar"}, {"rounded_corners", "Rounded Corners"}, {"rounded", "Rounded"}, {"none", "None"}});
    addChoice("widgetShown", "Show Widget", "style", "not_empty", widgetShownToken(cfg.widgetShown),
              {{"always", "Always"}, {"if_any_present", "If Any Present"}, {"not_empty", "Not Empty"}, {"damaged_pieces", "Damaged Pieces"}},
              "Which armor pieces keep the widget visible");
    addChoice("offhandSlotBehavior", "Offhand Slot", "style", "adhere", offhandBehaviorToken(cfg.offhandSlotBehavior),
              {{"always_ignore", "Always Ignore"}, {"adhere", "Adhere"}, {"always_leave_space", "Always Leave Space"}},
              "Reserve hotbar space for the offhand slot");
    addChoice("durabilityDisplay", "Durability Display", "style", "bar", durabilityDisplayToken(cfg.durabilityDisplay),
              {{"bar", "Bar"}, {"numeric", "Numeric"}, {"percentage", "Percentage"}});
    addToggle("reversed", "Reversed", "style", false, cfg.reversed);
    addToggle("iconsShown", "Show Icons", "style", true, cfg.iconsShown);
    addToggle("offHandDurability", "Show Offhand Durability", "style", true, cfg.offHandDurability);
    addToggle("mainHandDurability", "Show Main Hand Durability", "style", false, cfg.mainHandDurability);
    {
        auto node = makeNode("keybind", "Toggle Armor Hud", "style", ConfigControlTypeV2::Keybind,
                             "Key that toggles the HUD");
        addNode(std::move(node), "0", std::to_string(keybindNow));
    }

    // Position tab.
    addChoice("anchor", "Anchor", "position", "hotbar", anchorToken(cfg.anchor),
              {{"top_center", "Top Center"}, {"top", "Top"}, {"vertical_center", "Vertical Center"}, {"bottom", "Bottom"}, {"hotbar", "Hotbar"}});
    addChoice("side", "Side", "position", "left", sideToken(cfg.side), {{"left", "Left"}, {"right", "Right"}});
    addChoice("orientation", "Orientation", "position", "horizontal", orientationToken(cfg.orientation),
              {{"horizontal", "Horizontal"}, {"vertical", "Vertical"}});
    addIntSlider("offsetX", "X Offset", "position", -1000, 1000, 0, cfg.offsetX);
    addIntSlider("offsetY", "Y Offset", "position", -1000, 1000, 0, cfg.offsetY);

    // Warning tab.
    addToggle("playBreakSound", "Play Breaking Sound", "warning", true, cfg.playBreakSound);
    addToggle("warningShown", "Show Warning", "warning", true, cfg.warningShown);
    addIntSlider("warningBobIntensity", "Icon Bob Intensity", "warning", 0, 20, 3, cfg.warningBobIntensity);
    addIntSlider("minDurabilityValue", "Min Durability", "warning", 0, 1000, 20, cfg.minDurabilityValue);
    {
        auto node = makeNode("minDurabilityPercentage", "Min Durability", "warning", ConfigControlTypeV2::SliderFloat,
                             "Show warnings at or below this durability fraction (0.1 = 10%)");
        node.minValue = "0";
        node.maxValue = "1";
        node.step = "0.01";
        addNode(std::move(node), "0.1", formatDoubleValue(cfg.minDurabilityPercentage));
    }

    pl::modmenu::setConfigSchemaJson(moduleId, schema.toJson());
}

bool ArmorHudModule::onMenuConfigChanged(std::string_view key, std::string_view value) {
    if (key == "enabled") {
        bool enabledValue = false;
        if (parseBoolString(value, enabledValue)) {
            {
                std::lock_guard lock(m_schemaMutex);
                setMasterEnabled(enabledValue);
            }
            onMenuRegistered();
        }
        return true;
    }
    if (key == "keybind") {
        int code = 0;
        if (parseIntString(value, code)) {
            {
                std::lock_guard lock(m_schemaMutex);
                keybind = code;
            }
            onMenuRegistered();
        }
        return true;
    }

    {
        std::lock_guard lock(m_configMutex);
        auto updateBool = [&](bool& field) {
            bool parsed = false;
            if (parseBoolString(value, parsed)) field = parsed;
        };
        auto updateInt = [&](int& field, int lo, int hi) {
            int parsed = 0;
            if (parseIntString(value, parsed)) field = std::clamp(parsed, lo, hi);
        };
        auto updateDouble = [&](double& field, double lo, double hi) {
            double parsed = 0.0;
            if (parseDoubleString(value, parsed)) field = std::clamp(parsed, lo, hi);
        };

        if (key == "style") {
            m_config.style = parseStyleValue(value, m_config.style);
        } else if (key == "widgetShown") {
            m_config.widgetShown = parseWidgetShownValue(value, m_config.widgetShown);
        } else if (key == "offhandSlotBehavior") {
            m_config.offhandSlotBehavior = parseOffhandBehaviorValue(value, m_config.offhandSlotBehavior);
        } else if (key == "durabilityDisplay") {
            m_config.durabilityDisplay = parseDurabilityDisplayValue(value, m_config.durabilityDisplay);
        } else if (key == "reversed") {
            updateBool(m_config.reversed);
        } else if (key == "iconsShown") {
            updateBool(m_config.iconsShown);
        } else if (key == "offHandDurability") {
            updateBool(m_config.offHandDurability);
        } else if (key == "mainHandDurability") {
            updateBool(m_config.mainHandDurability);
        } else if (key == "anchor") {
            m_config.anchor = parseAnchorValue(value, m_config.anchor);
        } else if (key == "side") {
            m_config.side = parseSideValue(value, m_config.side);
        } else if (key == "orientation") {
            m_config.orientation = parseOrientationValue(value, m_config.orientation);
        } else if (key == "offsetX") {
            updateInt(m_config.offsetX, -1000, 1000);
        } else if (key == "offsetY") {
            updateInt(m_config.offsetY, -1000, 1000);
        } else if (key == "playBreakSound") {
            updateBool(m_config.playBreakSound);
        } else if (key == "warningShown") {
            updateBool(m_config.warningShown);
        } else if (key == "warningBobIntensity") {
            updateInt(m_config.warningBobIntensity, 0, 20);
        } else if (key == "minDurabilityValue") {
            updateInt(m_config.minDurabilityValue, 0, 1000);
        } else if (key == "minDurabilityPercentage") {
            updateDouble(m_config.minDurabilityPercentage, 0.0, 1.0);
        } else {
            return false;
        }
    }

    // Publish the new values back to the menu schema. Slider changes are debounced
    // so the menu does not rebuild and cancel the slider while it is being dragged.
    if (isSliderConfigKey(key)) scheduleSchemaRefresh();
    else onMenuRegistered();
    return true;
}

void ArmorHudModule::scheduleSchemaRefresh() {
    std::lock_guard lock(m_schemaMutex);
    m_schemaRefreshPending = true;
    m_schemaRefreshDeadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(180);
}

void ArmorHudModule::onPoll() {
    bool refresh = false;
    {
        std::lock_guard lock(m_schemaMutex);
        if (m_schemaRefreshPending && std::chrono::steady_clock::now() >= m_schemaRefreshDeadline) {
            m_schemaRefreshPending = false;
            refresh = true;
        }
    }
    if (refresh) onMenuRegistered();
}

void ArmorHudModule::loadConfig(const nlohmann::json& j) {
    Module::loadConfig(j);
    std::lock_guard lock(m_configMutex);

    auto readBool = [&](const char* key, bool& target) {
        if (!j.contains(key)) return;
        const auto& value = j[key];
        if (value.is_boolean()) {
            target = value.get<bool>();
        } else if (value.is_number_integer()) {
            target = value.get<int>() != 0;
        } else if (value.is_string()) {
            bool parsed = false;
            if (parseBoolString(value.get<std::string>(), parsed)) target = parsed;
        }
    };
    auto readInt = [&](const char* key, int& target, int lo, int hi) {
        if (!j.contains(key)) return;
        const auto& value = j[key];
        if (value.is_number_integer()) {
            target = std::clamp(value.get<int>(), lo, hi);
        } else if (value.is_number_float()) {
            target = std::clamp(static_cast<int>(std::lround(value.get<double>())), lo, hi);
        } else if (value.is_string()) {
            int parsed = 0;
            if (parseIntString(value.get<std::string>(), parsed)) target = std::clamp(parsed, lo, hi);
        }
    };
    auto readDouble = [&](const char* key, double& target, double lo, double hi) {
        if (!j.contains(key)) return;
        const auto& value = j[key];
        if (value.is_number()) {
            target = std::clamp(value.get<double>(), lo, hi);
        } else if (value.is_string()) {
            double parsed = 0.0;
            if (parseDoubleString(value.get<std::string>(), parsed)) target = std::clamp(parsed, lo, hi);
        }
    };
    auto readString = [&](const char* key, std::string& target) {
        if (!j.contains(key) || !j[key].is_string()) return false;
        target = j[key].get<std::string>();
        return true;
    };

    std::string text;
    if (readString("style", text)) m_config.style = parseStyleValue(text, m_config.style);
    if (readString("widgetShown", text)) m_config.widgetShown = parseWidgetShownValue(text, m_config.widgetShown);
    if (readString("offhandSlotBehavior", text)) m_config.offhandSlotBehavior = parseOffhandBehaviorValue(text, m_config.offhandSlotBehavior);
    if (readString("durabilityDisplay", text)) m_config.durabilityDisplay = parseDurabilityDisplayValue(text, m_config.durabilityDisplay);
    readBool("reversed", m_config.reversed);
    readBool("iconsShown", m_config.iconsShown);
    readBool("offHandDurability", m_config.offHandDurability);
    readBool("mainHandDurability", m_config.mainHandDurability);
    if (readString("anchor", text)) m_config.anchor = parseAnchorValue(text, m_config.anchor);
    if (readString("side", text)) m_config.side = parseSideValue(text, m_config.side);
    if (readString("orientation", text)) m_config.orientation = parseOrientationValue(text, m_config.orientation);
    readInt("offsetX", m_config.offsetX, -1000, 1000);
    readInt("offsetY", m_config.offsetY, -1000, 1000);
    readBool("playBreakSound", m_config.playBreakSound);
    readBool("warningShown", m_config.warningShown);
    readInt("warningBobIntensity", m_config.warningBobIntensity, 0, 20);
    readInt("minDurabilityValue", m_config.minDurabilityValue, 0, 1000);
    readDouble("minDurabilityPercentage", m_config.minDurabilityPercentage, 0.0, 1.0);

    // Migration from the old split Armor/Hands module config keys.
    if (!j.contains("orientation") && j.contains("m_orientation")) {
        const auto& value = j["m_orientation"];
        if (value.is_number_integer()) {
            m_config.orientation = value.get<int>() == 1 ? Orientation::Horizontal : Orientation::Vertical;
        } else if (value.is_string()) {
            const std::string old = value.get<std::string>();
            if (old == "1" || old == "horizontal" || old == "Horizontal") m_config.orientation = Orientation::Horizontal;
            else if (old == "0" || old == "vertical" || old == "Vertical") m_config.orientation = Orientation::Vertical;
        }
    }
    if (!j.contains("reversed")) {
        readBool("m_reversed", m_config.reversed);
    }
    if (!j.contains("anchor") && !j.contains("side") && j.contains("m_alignHotbar")) {
        int align = 2;
        const auto& value = j["m_alignHotbar"];
        if (value.is_number_integer()) {
            align = value.get<int>();
        } else if (value.is_string()) {
            std::string old = value.get<std::string>();
            const auto comma = old.find(',');
            if (comma != std::string::npos) old.resize(comma);
            int parsed = 0;
            if (parseIntString(old, parsed)) align = parsed;
        }
        m_config.anchor = Anchor::Hotbar;
        m_config.side = (align == 2) ? Side::Right : Side::Left;
    }
    if (!j.contains("durabilityDisplay") && j.contains("m_durabilityText")) {
        int oldText = 1;
        const auto& value = j["m_durabilityText"];
        if (value.is_number_integer()) {
            oldText = value.get<int>();
        } else if (value.is_string()) {
            std::string old = value.get<std::string>();
            const auto comma = old.find(',');
            if (comma != std::string::npos) old.resize(comma);
            int parsed = 0;
            if (parseIntString(old, parsed)) oldText = parsed;
        }
        m_config.durabilityDisplay = (oldText != 0) ? DurabilityDisplay::Numeric : DurabilityDisplay::Bar;
    }
    if (!j.contains("style") && j.contains("m_hotbarBackground") && j["m_hotbarBackground"].is_boolean()) {
        if (!j["m_hotbarBackground"].get<bool>()) m_config.style = Style::None;
    }
    if (!j.contains("offHandDurability")) readBool("m_offhandDurability", m_config.offHandDurability);
    if (!j.contains("mainHandDurability")) readBool("m_mainhandDurability", m_config.mainHandDurability);
}

void ArmorHudModule::saveConfig(nlohmann::json& j) {
    Module::saveConfig(j);
    std::lock_guard lock(m_configMutex);
    j["style"] = styleToken(m_config.style);
    j["widgetShown"] = widgetShownToken(m_config.widgetShown);
    j["offhandSlotBehavior"] = offhandBehaviorToken(m_config.offhandSlotBehavior);
    j["durabilityDisplay"] = durabilityDisplayToken(m_config.durabilityDisplay);
    j["reversed"] = m_config.reversed;
    j["iconsShown"] = m_config.iconsShown;
    j["offHandDurability"] = m_config.offHandDurability;
    j["mainHandDurability"] = m_config.mainHandDurability;
    j["anchor"] = anchorToken(m_config.anchor);
    j["side"] = sideToken(m_config.side);
    j["orientation"] = orientationToken(m_config.orientation);
    j["offsetX"] = m_config.offsetX;
    j["offsetY"] = m_config.offsetY;
    j["playBreakSound"] = m_config.playBreakSound;
    j["warningShown"] = m_config.warningShown;
    j["warningBobIntensity"] = m_config.warningBobIntensity;
    j["minDurabilityValue"] = m_config.minDurabilityValue;
    j["minDurabilityPercentage"] = m_config.minDurabilityPercentage;
}

// ---------------------------------------------------------------------------
// Native rendering (panels, icons, items, bars, warnings)
// ---------------------------------------------------------------------------
void ArmorHudModule::renderNative(void* context, void* client) {
    FrameState frame;
    if (!context || !client || !baseActorRenderContextCtor || !itemRendererRenderGuiItemNew) {
        std::lock_guard lock(m_frameMutex);
        m_frame = std::move(frame);
        return;
    }

    void* localPlayer = getLocalPlayer(client);
    if (!localPlayer) {
        std::lock_guard lock(m_frameMutex);
        m_frame = std::move(frame);
        return;
    }

    frame.hasPlayer = true;
    const Config config = snapshotConfig();
    const pl::modmenu::HudSurfaceSize surface = pl::modmenu::getHudSurfaceSize();
    const RectangleArea full = getFullClippingRectangle(context);
    const bool canRender = surface.width > 0.0f && surface.height > 0.0f && validRectangle(full);
    const float guiWidth = full.x1 - full.x0;
    const float guiHeight = full.y1 - full.y0;
    float scale = 0.0f;
    if (canRender && guiWidth > 0.0f) scale = surface.width / guiWidth;

    ActorEquipmentComponent* equipment = getEquipment(localPlayer);
    std::array<ArmorInfo, kArmorSlotCount> armor{};
    for (std::size_t i = 0; i < kArmorSlotCount; ++i) {
        ArmorInfo& info = armor[i];
        info.piece = static_cast<int>(i);
        if (equipment) {
            void* container = equipment->armorContainer;
            if (containerSize(container) > i) info.stack = containerStack(container, i);
        }
        info.item = getStackItem(info.stack);
        info.hasItem = info.item != nullptr;
        if (info.hasItem) {
            info.maxDamage = std::max(0, static_cast<int>(getMaxDamage(info.stack)));
            info.damage = info.maxDamage > 0 ? std::clamp(getStackDamage(info.stack), 0, info.maxDamage) : 0;
            info.count = getStackCount(info.stack);
        }
    }

    HandInfo offhand;
    HandInfo mainHand;
    if (equipment && containerSize(equipment->hand) >= 2) {
        offhand.stack = containerStack(equipment->hand, 1);
    }
    mainHand.stack = getCarriedItem(localPlayer);
    auto fillHand = [](HandInfo& hand) {
        hand.item = getStackItem(hand.stack);
        hand.hasItem = hand.item != nullptr;
        if (hand.hasItem) {
            hand.maxDamage = std::max(0, static_cast<int>(getMaxDamage(hand.stack)));
            hand.damage = hand.maxDamage > 0 ? std::clamp(getStackDamage(hand.stack), 0, hand.maxDamage) : 0;
        }
    };
    fillHand(offhand);
    fillHand(mainHand);

    std::array<SoundSlot, kSoundSlotCount> soundSlots{};
    for (std::size_t i = 0; i < kArmorSlotCount; ++i) {
        soundSlots[i] = {armor[i].hasItem, armor[i].damage, armor[i].maxDamage,
                         reinterpret_cast<std::uintptr_t>(armor[i].item)};
    }
    soundSlots[4] = {mainHand.hasItem, mainHand.damage, mainHand.maxDamage,
                     reinterpret_cast<std::uintptr_t>(mainHand.item)};
    soundSlots[5] = {offhand.hasItem, offhand.damage, offhand.maxDamage,
                     reinterpret_cast<std::uintptr_t>(offhand.item)};
    frame.soundSlots = soundSlots;

    if (!canRender) {
        std::lock_guard lock(m_frameMutex);
        m_frame = std::move(frame);
        return;
    }

    frame.valid = true;
    frame.originX = full.x0;
    frame.originY = full.y0;
    frame.scale = scale;

    const HotbarGeometry hotbar = hotbarGeometry(guiWidth, guiHeight);
    const float hudBottom = hotbar.bottom;
    const bool anchorTop = (config.anchor == Anchor::Top || config.anchor == Anchor::TopCenter);
    const Side extrasSide = (config.anchor == Anchor::Hotbar) ? config.side
                                                              : (config.side == Side::Left ? Side::Right : Side::Left);
    const bool vertical = (config.orientation == Orientation::Vertical);

    auto showWarning = [&](bool hasItem, int damage, int maxDamage) {
        return shouldShowWarning(hasItem, damage, maxDamage, config.minDurabilityPercentage, config.minDurabilityValue);
    };

    // Filter armor pieces like ArmorHudMod#getArmorItems.
    std::array<ArmorInfo, kArmorSlotCount> entries{};
    int entryCount = 0;
    auto addEntry = [&](const ArmorInfo& piece) {
        if (entryCount < static_cast<int>(entries.size())) entries[static_cast<std::size_t>(entryCount++)] = piece;
    };
    bool anyArmorPresent = false;
    for (const auto& piece : armor) anyArmorPresent = anyArmorPresent || piece.hasItem;
    switch (config.widgetShown) {
        case WidgetShown::Always:
            for (const auto& piece : armor) addEntry(piece);
            break;
        case WidgetShown::IfAnyPresent:
            if (anyArmorPresent) for (const auto& piece : armor) addEntry(piece);
            break;
        case WidgetShown::NotEmpty:
            for (const auto& piece : armor) if (piece.hasItem) addEntry(piece);
            break;
        case WidgetShown::DamagedPieces:
            for (const auto& piece : armor) if (showWarning(piece.hasItem, piece.damage, piece.maxDamage)) addEntry(piece);
            break;
    }
    if (config.reversed) std::reverse(entries.begin(), entries.begin() + entryCount);

    const bool widgetVisible = entryCount > 0;
    float widgetX = 0.0f;
    float widgetY = 0.0f;
    float widgetWidth = 0.0f;
    float widgetHeight = 0.0f;

    if (widgetVisible) {
        // Old slot-cell footprint: 20x22 cells, 20 px horizontal step, 22 px vertical step.
        widgetWidth = vertical ? kStepGui : kStepGui * static_cast<float>(entryCount);
        widgetHeight = vertical ? kVerticalStepGui * static_cast<float>(entryCount) : kSizeGui;

        float sideMultiplier = 1.0f;
        float sideOffsetMultiplier = 0.0f;
        if ((config.anchor == Anchor::Hotbar && config.side == Side::Left) ||
            (config.anchor != Anchor::Hotbar && config.side == Side::Right)) {
            sideMultiplier = -1.0f;
            sideOffsetMultiplier = -1.0f;
        }

        // Bedrock is treated as right-handed; the attack indicator branch is not available.
        float addedHotbarOffset = 0.0f;
        const bool sideArmIsMainArm = (config.side == Side::Right);
        switch (config.offhandSlotBehavior) {
            case OffhandSlotBehavior::AlwaysIgnore:
                addedHotbarOffset = 0.0f;
                break;
            case OffhandSlotBehavior::AlwaysLeaveSpace:
                addedHotbarOffset = sideArmIsMainArm ? kAttackIndicatorOffsetGui : kOffhandOffsetGui;
                break;
            case OffhandSlotBehavior::Adhere:
                if (!sideArmIsMainArm && offhand.hasItem) addedHotbarOffset = kOffhandOffsetGui;
                break;
        }

        switch (config.anchor) {
            case Anchor::TopCenter:
                widgetX = (guiWidth - widgetWidth) * 0.5f + static_cast<float>(config.offsetX) * sideMultiplier;
                break;
            case Anchor::Top:
            case Anchor::VertCenter:
            case Anchor::Bottom:
                widgetX = (config.side == Side::Left)
                    ? static_cast<float>(config.offsetX)
                    : guiWidth - widgetWidth - static_cast<float>(config.offsetX);
                break;
            case Anchor::Hotbar:
                widgetX = guiWidth * 0.5f + (kHotbarOffsetGui + addedHotbarOffset) * sideMultiplier +
                          widgetWidth * sideOffsetMultiplier;
                break;
        }

        switch (config.anchor) {
            case Anchor::Bottom:
            case Anchor::Hotbar:
                widgetY = hudBottom - widgetHeight - static_cast<float>(config.offsetY);
                break;
            case Anchor::Top:
            case Anchor::TopCenter:
                widgetY = static_cast<float>(config.offsetY);
                break;
            case Anchor::VertCenter:
                widgetY = (guiHeight - widgetHeight) * 0.5f + static_cast<float>(config.offsetY);
                break;
        }

    }

    const float ox = full.x0;
    const float oy = full.y0;
    void* screenContext = *reinterpret_cast<void**>(reinterpret_cast<std::byte*>(context) +
        offsets::ShulkerPreview::MinecraftUIRenderContextScreenContext);
    ScopedShaderColor shaderColor(screenContext);

    struct ItemDraw {
        void* stack;
        void* item;
        float xGui;
        float yGui;
        unsigned int animationFrame;
    };
    struct BarDraw {
        float xGui;
        float yGui;
        int width;
        Rgb color;
    };
    std::array<ItemDraw, 4> itemDraws{};
    int itemDrawCount = 0;
    std::array<BarDraw, 4> barDraws{};
    int barDrawCount = 0;
    frame.texts.reserve(24);
    frame.warningsNative = !warningImageRegistered.load(std::memory_order_acquire);
    auto addWarning = [&](float xGui, float yGui) {
        if (frame.warningCount < static_cast<int>(frame.warnings.size())) {
            frame.warnings[static_cast<std::size_t>(frame.warningCount++)] = {xGui, yGui};
        }
    };

    // Draw the old-style slot background and empty-slot icons first (behind items).
    bool drewBackgroundFill = false;
    bool drewBackgroundImages = false;
    if (widgetVisible) {
        if (config.style == Style::Hotbar) {
            if (!drawHotbarTiles(context, ox, oy, widgetX, widgetY, entryCount, vertical)) {
                drawPanel(context, ox + widgetX, oy + widgetY, widgetWidth, widgetHeight, 0, vertical, entryCount);
                drewBackgroundFill = true;
            }
        } else if (config.style == Style::RoundedCorners) {
            if (!drawRoundedCornerHotbarTiles(context, ox, oy, widgetX, widgetY, entryCount, vertical)) {
                drawPanel(context, ox + widgetX, oy + widgetY, widgetWidth, widgetHeight, 1, vertical, entryCount);
                drewBackgroundFill = true;
            }
        } else if (config.style == Style::Rounded) {
            if (!drawRoundedHotbarStrip(context, ox, oy, widgetX, widgetY, entryCount, vertical)) {
                drawPanel(context, ox + widgetX, oy + widgetY, widgetWidth, widgetHeight, 2, vertical, entryCount);
                drewBackgroundFill = true;
            }
        }
        const bool drawEmptySlots = config.iconsShown &&
            (config.widgetShown == WidgetShown::Always || config.widgetShown == WidgetShown::IfAnyPresent);
        if (drawEmptySlots) {
            drewBackgroundImages = drawEmptyArmorIcons(context, ox, oy, widgetX, widgetY, entries, entryCount, vertical);
        }
    }
    if (drewBackgroundFill || drewBackgroundImages) flushImages(context);

    // Plan armor slot contents and build overlay text / warning specs.
    for (int i = 0; i < entryCount; ++i) {
        const ArmorInfo& entry = entries[static_cast<std::size_t>(i)];
        const float fi = static_cast<float>(i);
        const float slotX = widgetX + (vertical ? 0.0f : kStepGui * fi);
        const float slotY = widgetY + (vertical ? kVerticalStepGui * fi : 0.0f);
        const float itemX = slotX + kItemInsetXGui;
        const float itemY = slotY + kItemInsetYGui;

        if (entry.hasItem) {
            if (itemRendererRenderGuiItemNew && itemStackBaseGetRawNameId &&
                itemDrawCount < static_cast<int>(itemDraws.size())) {
                itemDraws[static_cast<std::size_t>(itemDrawCount++)] = {entry.stack, entry.item, itemX, itemY,
                                     getItemAnimationFrame(entry.item, localPlayer, entry.stack)};
            }
            if (entry.count > 1) {
                TextSpec countText;
                countText.text = std::to_string(entry.count);
                countText.xGui = itemX + kStackCountRightGui;
                countText.yTopGui = itemY + (kStackCountBottomGui - kTextInkHeightGui);
                countText.align = -1;
                countText.color = 0xFFFFFFFFu;
                frame.texts.push_back(std::move(countText));
            }
            if (entry.maxDamage > 0 && entry.damage > 0 &&
                barDrawCount < static_cast<int>(barDraws.size())) {
                barDraws[static_cast<std::size_t>(barDrawCount++)] = {itemX + 2.0f, itemY + 13.0f,
                                    barWidthPixels(entry.damage, entry.maxDamage),
                                    barColorRgb(entry.damage, entry.maxDamage)};
            }
        }

        float x = slotX;
        float y = slotY;
        if (anchorTop && !vertical) {
            y += kSizeGui;
        } else if (extrasSide == Side::Right && vertical) {
            x += kStepGui;
        }

        if (config.durabilityDisplay != DurabilityDisplay::Bar && entry.hasItem && entry.maxDamage > 0) {
            const std::string dura = durabilityText(static_cast<int>(config.durabilityDisplay), entry.damage, entry.maxDamage);
            const std::uint32_t color = argbOpaque(barColorRgb(entry.damage, entry.maxDamage));
            if (!vertical) {
                if (!anchorTop) y -= kTextLineHeightGui;
                if (!dura.empty()) {
                    TextSpec spec;
                    spec.text = dura;
                    spec.xGui = x + kStepGui * 0.5f;
                    spec.yTopGui = y;
                    spec.align = -2;
                    spec.color = color;
                    frame.texts.push_back(std::move(spec));
                }
                if (anchorTop) y += kTextLineHeightGui;
            } else {
                const float textWidth = 6.0f * static_cast<float>(dura.size()) + 2.0f;
                constexpr float textY = 6.0f;
                if (extrasSide == Side::Left) x -= textWidth;
                if (!dura.empty()) {
                    TextSpec spec;
                    spec.text = dura;
                    spec.xGui = x + 1.0f;
                    spec.yTopGui = y + textY;
                    spec.align = 0;
                    spec.color = color;
                    frame.texts.push_back(std::move(spec));
                }
                if (extrasSide == Side::Right) x += textWidth;
            }
        }

        if (config.warningShown && showWarning(entry.hasItem, entry.damage, entry.maxDamage)) {
            const int intensity = std::max(0, config.warningBobIntensity);
            if (intensity != 0) y += static_cast<float>(randomBobOffset(intensity));
            if (!vertical) {
                if (!anchorTop) y -= kWarningSizeGui + 2.0f;
                const float warnX = x + (kStepGui - kWarningSizeGui) * 0.5f;
                addWarning(warnX, y + 1.0f);
            } else {
                if (extrasSide == Side::Left) x -= kWarningSizeGui + 2.0f;
                const float warnY = y + (kSizeGui - kWarningSizeGui) * 0.5f;
                addWarning(x + 1.0f, warnY);
            }
        }
    }

    // Off-hand durability text + warning (right-handed layout).
    if (offhand.hasItem && offhand.maxDamage > 0 && config.offHandDurability) {
        const float offX = hotbar.left - kOffhandOffsetGui;
        float offY = hudBottom - kSizeGui;
        if (config.durabilityDisplay != DurabilityDisplay::Bar) {
            const std::string dura = durabilityText(static_cast<int>(config.durabilityDisplay), offhand.damage, offhand.maxDamage);
            offY -= kTextLineHeightGui;
            if (!dura.empty()) {
                TextSpec spec;
                spec.text = dura;
                spec.xGui = offX + kSizeGui * 0.5f;
                spec.yTopGui = offY;
                spec.align = -2;
                spec.color = argbOpaque(barColorRgb(offhand.damage, offhand.maxDamage));
                frame.texts.push_back(std::move(spec));
            }
        }
        if (config.warningShown && showWarning(offhand.hasItem, offhand.damage, offhand.maxDamage)) {
            const int intensity = std::max(0, config.warningBobIntensity);
            if (intensity != 0) offY += static_cast<float>(randomBobOffset(intensity));
            offY -= kWarningSizeGui + 2.0f;
            const float warnX = offX + (kSizeGui - kWarningSizeGui) * 0.5f;
            addWarning(warnX, offY + 1.0f);
        }
    }

    // Main-hand durability text with outline (no warning icon, like uku).
    if (mainHand.hasItem && mainHand.maxDamage > 0 && config.mainHandDurability &&
        config.durabilityDisplay != DurabilityDisplay::Bar) {
        const int selectedSlot = getSelectedHotbarSlot(localPlayer);
        const float centerX = hotbar.left + static_cast<float>(selectedSlot) * kStepGui + 11.0f;
        const float topY = hudBottom - kSizeGui - 1.0f;
        const std::string dura = durabilityText(static_cast<int>(config.durabilityDisplay), mainHand.damage, mainHand.maxDamage);
        if (!dura.empty()) {
            const std::uint32_t color = argbOpaque(barColorRgb(mainHand.damage, mainHand.maxDamage));
            auto addText = [&](float dx, float dy, std::uint32_t textColor) {
                TextSpec spec;
                spec.text = dura;
                spec.xGui = centerX + dx;
                spec.yTopGui = topY + dy;
                spec.align = -2;
                spec.color = textColor;
                frame.texts.push_back(std::move(spec));
            };
            addText(1.0f, 0.0f, 0xFF000000u);
            addText(-1.0f, 0.0f, 0xFF000000u);
            addText(0.0f, 1.0f, 0xFF000000u);
            addText(0.0f, -1.0f, 0xFF000000u);
            addText(0.0f, 0.0f, color);
        }
    }

    // Draw item icons (with leather/firework opacity pass and enchant glint pass).
    alignas(16) std::byte baseActorRenderContext[offsets::ShulkerPreview::BaseActorRenderContextStorageSize]{};
    if (itemDrawCount > 0 && screenContext && itemStackBaseGetRawNameId) {
        void* game = getMinecraftGame(client);
        void* itemRenderer = nullptr;
        if (game) {
            baseActorRenderContextCtor(baseActorRenderContext, screenContext, client, game);
            itemRenderer = *reinterpret_cast<void**>(baseActorRenderContext + offsets::ShulkerPreview::BaseActorRenderContextItemRenderer);
        }
        if (itemRenderer) {
            bool renderedTexturePass = false;
            setHudOpacity(context, 90.0f);
            for (int i = 0; i < itemDrawCount; ++i) {
                const ItemDraw& draw = itemDraws[static_cast<std::size_t>(i)];
                if (!needsTextureOpacityPass(draw.stack)) continue;
                itemRendererRenderGuiItemNew(
                    itemRenderer, baseActorRenderContext, draw.stack, draw.animationFrame,
                    0, 0, ox + draw.xGui, oy + draw.yGui, 1.0f, 20.0f, 1.0f);
                renderedTexturePass = true;
            }
            if (renderedTexturePass) flushImages(context);
            setHudOpacity(context, 1.0f);

            bool renderedAny = false;
            for (int i = 0; i < itemDrawCount; ++i) {
                const ItemDraw& draw = itemDraws[static_cast<std::size_t>(i)];
                itemRendererRenderGuiItemNew(
                    itemRenderer, baseActorRenderContext, draw.stack, draw.animationFrame,
                    0, 0, ox + draw.xGui, oy + draw.yGui, 1.0f, 1.0f, 1.0f);
                if (isStackEnchanted(draw.stack)) {
                    itemRendererRenderGuiItemNew(
                        itemRenderer, baseActorRenderContext, draw.stack, draw.animationFrame,
                        1, 0, ox + draw.xGui, oy + draw.yGui, 1.0f, 1.0f, 1.0f);
                }
                renderedAny = true;
            }
            if (renderedAny) flushImages(context);
            destroyBaseActorRenderContext(baseActorRenderContext);
        }
    }

    // Vanilla-style durability bars (13x2 black track at item +2,+13; colored 13x1 fill).
    for (int i = 0; i < barDrawCount; ++i) {
        const BarDraw& bar = barDraws[static_cast<std::size_t>(i)];
        const float bx = ox + bar.xGui;
        const float by = oy + bar.yGui;
        fillRectangle(context, {bx, bx + 13.0f, by, by + 2.0f}, {0.0f, 0.0f, 0.0f, 1.0f});
        if (bar.width > 0) {
            fillRectangle(context, {bx, bx + static_cast<float>(bar.width), by, by + 1.0f},
                          colorFromRgb(bar.color, 1.0f));
        }
    }

    // Warning icons: overlay image when available, otherwise native fallback.
    bool drewNativeWarnings = false;
    if (frame.warningsNative) {
        for (int i = 0; i < frame.warningCount; ++i) {
            const WarningSpec& warning = frame.warnings[static_cast<std::size_t>(i)];
            drawWarningIcon(context, ox + warning.xGui, oy + warning.yGui);
            drewNativeWarnings = true;
        }
    }
    if (barDrawCount > 0 || drewNativeWarnings) flushImages(context);

    {
        std::lock_guard lock(m_frameMutex);
        m_frame = std::move(frame);
    }
}

void ArmorHudModule::maybePlayWarningSound(const Config& config, const FrameState& frame) {
    // uku updates its lastStacks only while Play Breaking Sound is enabled.
    if (!config.playBreakSound || !frame.hasPlayer) return;
    using namespace std::chrono;
    const std::int64_t now = duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count();
    std::int64_t last = m_lastSoundPollMs.load(std::memory_order_acquire);
    if (now - last < 50) return;
    if (!m_lastSoundPollMs.compare_exchange_strong(last, now, std::memory_order_acq_rel)) return;

    for (std::size_t i = 0; i < kSoundSlotCount; ++i) {
        const SoundSlot previous = m_lastSoundSlots[i];
        const SoundSlot current = frame.soundSlots[i];
        m_lastSoundSlots[i] = current;
        if (previous.damage == current.damage) continue;
        if (!shouldShowWarning(current.hasItem, current.damage, current.maxDamage,
                               config.minDurabilityPercentage, config.minDurabilityValue)) {
            continue;
        }
        const bool isArmor = i < kArmorSlotCount;
        const bool isMainHand = (i == 4);
        const bool isOffHand = (i == 5);
        const bool mainHandDifferentItem = isMainHand && previous.item != current.item;
        const bool allowedByConfig = isArmor ||
            (isMainHand && config.mainHandDurability) ||
            (isOffHand && config.offHandDurability);
        if (!mainHandDifferentItem && allowedByConfig) {
            armor_durability_status::hud::playWarningSound();
            break;
        }
    }
}

// ---------------------------------------------------------------------------
// Overlay text (single submission per frame)
// ---------------------------------------------------------------------------
void ArmorHudModule::onFrame() {
    if (!enabled) return;
    ensureMinecraftFont();
    ensureWarningImage();

    if (!armor_durability_status::launcher::isHudScreenOpen()) {
        pl::modmenu::submitDrawCommands(moduleId, std::span<const pl::modmenu::DrawCommand>{});
        return;
    }

    const Config config = snapshotConfig();
    FrameState frame;
    {
        std::lock_guard lock(m_frameMutex);
        frame = m_frame;
    }

    maybePlayWarningSound(config, frame);

    if (!frame.valid || frame.scale <= 0.0f) {
        pl::modmenu::submitDrawCommands(moduleId, std::span<const pl::modmenu::DrawCommand>{});
        return;
    }

    const float scale = frame.scale;
    const float fontSize = kTextSizeGui * scale;
    const bool fontReady = minecraftFontRegistered.load(std::memory_order_acquire);
    std::vector<pl::modmenu::DrawCommand> commands;
    commands.reserve(frame.texts.size() + static_cast<std::size_t>(frame.warningCount));
    for (const auto& spec : frame.texts) {
        if (spec.text.empty()) continue;
        pl::modmenu::DrawCommand command;
        command.type = pl::modmenu::DrawCommandType::Text;
        command.text = spec.text;
        command.size = fontSize;
        command.x = (frame.originX + spec.xGui) * scale;
        command.y = (frame.originY + spec.yTopGui + kTextTopToBaselineGui) * scale;
        command.w = static_cast<float>(spec.align);
        command.color = spec.color;
        if (fontReady) command.fontId = kMinecraftFontId;
        commands.push_back(std::move(command));
    }
    if (!frame.warningsNative && frame.warningCount > 0) {
        const float warningPx = std::round(kWarningSizeGui * scale);
        for (int i = 0; i < frame.warningCount; ++i) {
            const WarningSpec& warning = frame.warnings[static_cast<std::size_t>(i)];
            pl::modmenu::DrawCommand command;
            command.type = pl::modmenu::DrawCommandType::Image;
            command.imageId = kWarningImageId;
            command.x = std::round((frame.originX + warning.xGui) * scale);
            command.y = std::round((frame.originY + warning.yGui) * scale);
            command.w = warningPx;
            command.h = warningPx;
            commands.push_back(std::move(command));
        }
    }
    pl::modmenu::submitDrawCommands(moduleId, commands);
}
