#include "armorhud.hpp"

#include "core/GameHooks.hpp"
#include "core/UiRenderPass.hpp"
#include "core/memory/Hooks.hpp"
#include "launcher/OverlayBridge.hpp"
#include "modules/ModuleRegistry.hpp"

#include <events_armor_hud/sdk/world/ActorEquipment.hpp>
#include <events_armor_hud/memory/Signatures.hpp>
#include <events_armor_hud/sdk/Offsets.hpp>
#include <events_armor_hud/sdk/input/MoveInput.hpp>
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
constexpr float kStepGui = 20.0f;            // slot pitch along a horizontal strip
constexpr float kSizeGui = 22.0f;            // slot cross size (horizontal height, offhand box)
constexpr float kVerticalStepGui = 20.0f;    // slot pitch along a vertical strip (dissected tile body)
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
constexpr float kHotbarTileWidth = 20.0f;
constexpr float kHotbarTileHeight = 22.0f;
// Hotbar slot tile (20x22): opaque frame around the 16x16 middle (x 2..17, y 3..18).
// The middle colour and alpha are the tile texture's own (39,37,5 at alpha 186/255),
// the same transparency the vanilla hotbar slot shows.
constexpr float kHotbarInteriorX0 = 2.0f;
constexpr float kHotbarInteriorX1 = 18.0f;
constexpr float kHotbarInteriorY0 = 3.0f;
constexpr float kHotbarInteriorY1 = 19.0f;
constexpr float kHotbarInteriorAlpha = 186.0f / 255.0f;
constexpr const char* kArmorSlotOverlayPath = "textures/ui/armors_slot_overlay";
constexpr std::size_t kArmorSlotOverlayFrames = 4;
constexpr int kDurabilityBarMaxPixels = 13;
constexpr int kDurabilityBarRows = 2;
constexpr int kDurabilityBarStageCount = kDurabilityBarMaxPixels + 1;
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
constexpr std::size_t kFillingContainerItemsOffset = events_armor_hud::sdk::offsets::Inventory::FillingContainerItems;
constexpr std::size_t kItemStackSize = events_armor_hud::sdk::offsets::Inventory::ItemStackSize;
constexpr std::size_t kMaxContainerSlots = 64;
constexpr const char* kMinecraftLibrary = "libminecraftpe.so";

// Minecraft font for overlay text (resources/minecraft.ttf, embedded at build time by bin2c).
const unsigned char kMinecraftFont[] = {
#include "minecraft.ttf.h"
};
constexpr const char* kMinecraftFontId = "events_armor_hud.minecraft";
std::atomic_bool minecraftFontRegistered{false};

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

// Flat fill colors for the 14 durability bar states (0..13 filled pixels),
// matching the reference bar strip: red -> orange -> yellow -> green.
constexpr std::array<Rgb, kDurabilityBarStageCount> kDurabilityBarFillColors{{
    {0, 0, 0},
    {255, 31, 0},
    {255, 63, 0},
    {255, 111, 0},
    {255, 143, 0},
    {255, 191, 0},
    {255, 223, 0},
    {255, 255, 0},
    {207, 255, 0},
    {175, 255, 0},
    {127, 255, 0},
    {95, 255, 0},
    {47, 255, 0},
    {15, 255, 0},
}};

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
    if (value == "rounded_corners" || value == "rounded") return ArmorHudModule::Style::RoundedCorners;
    if (value == "none") return ArmorHudModule::Style::None;
    return fallback;
}
const char* styleToken(ArmorHudModule::Style value) {
    switch (value) {
        case ArmorHudModule::Style::Hotbar: return "hotbar";
        case ArmorHudModule::Style::RoundedCorners: return "rounded_corners";
        case ArmorHudModule::Style::None: return "none";
    }
    return "hotbar";
}

// Collapsing slots toggle: on (true) = Not Empty, off (false) = Always.
// Old string values are still accepted so existing config files keep working.
ArmorHudModule::WidgetShown parseWidgetShownValue(std::string_view value, ArmorHudModule::WidgetShown fallback) {
    value = trimView(value);
    if (value == "always" || value == "false" || value == "0") return ArmorHudModule::WidgetShown::Always;
    if (value == "not_empty" || value == "if_any_present" || value == "damaged_pieces" ||
        value == "true" || value == "1") {
        return ArmorHudModule::WidgetShown::NotEmpty;
    }
    return fallback;
}
const char* widgetShownToken(ArmorHudModule::WidgetShown value) {
    switch (value) {
        case ArmorHudModule::WidgetShown::Always: return "always";
        case ArmorHudModule::WidgetShown::NotEmpty: return "not_empty";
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
            events_armor_hud::sdk::offsets::ScreenContext::mColorHolder);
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
        mHolder[events_armor_hud::sdk::offsets::ShaderColor::mDirty] = std::byte{1};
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
        // FNV-1a offset basis used by the game's ResourceLocation constructor
        // (0xCBF29CE484222325). A wrong hash makes texture lookups fail.
        constexpr std::uint64_t offset = 0xCBF29CE484222325ULL;
        constexpr std::uint64_t prime = 0x100000001B3ULL;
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

// Engine layout (0x30 bytes): uint64 hash, string storage (libc++ std::string,
// 24 bytes), uint32 kind at +0x20 (0 = std::string), padding, pointer at +0x28.
class HashedString {
public:
    std::uint64_t hash = 0;
    std::string value;
    std::uint32_t kind = 0;
    std::uint32_t reserved = 0;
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

namespace mem = events_armor_hud::memory;
namespace offsets = events_armor_hud::sdk::offsets;

HudCameraRendererFn hudCameraRendererOriginal = nullptr;
BaseActorRenderContextCtorFn baseActorRenderContextCtor = nullptr;
NbtTreeFindFn nbtTreeFind = nullptr;
ItemStackBaseGetRawNameIdFn itemStackBaseGetRawNameId = nullptr;
ItemRendererRenderGuiItemNewFn itemRendererRenderGuiItemNew = nullptr;
std::vector<ArmorHudModule*> moduleInstances;
std::mutex moduleInstancesMutex;
events_armor_hud::hooks::Handle hudRendererHook = nullptr;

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

void fillRectangle(void* context, const RectangleArea& rect, const Color& color, float alpha = 1.0f) {
    using Fn = void (*)(void*, const RectangleArea&, const Color&, float);
    const Fn fn = resolveFunction<Fn>(mem::SignatureId::MinecraftUIRenderContextFillRectangle);
    if (context && fn) fn(context, rect, color, alpha);
}

void flushImages(void* context, float alpha = 1.0f) {
    using Fn = void (*)(void*, const Color&, float, const HashedString&);
    const Fn fn = resolveFunction<Fn>(mem::SignatureId::MinecraftUIRenderContextFlushImages);
    if (!context || !fn) return;
    // An empty name makes the engine pick its default UI image material
    // ("ui_textured_and_glcolor"); "ui_flush" is not a material in 1.26.70.
    static const HashedString material("");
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

// Hotbar-look fallback: if the built-in slot textures cannot be loaded, each
// slot is drawn with solid rectangles copied from the 20x22 hotbar slot tile:
// black cap rows, gray frame bands and the dark-yellow middle at alpha 186/255.
void drawHotbarFallbackCell(void* context, float nx, float ny, float srcX, float srcY, float w, float h) {
    if (w <= 0.0f || h <= 0.0f) return;
    const float dx = nx - srcX;
    const float dy = ny - srcY;
    const float fx0 = srcX;
    const float fy0 = srcY;
    const float fx1 = srcX + w;
    const float fy1 = srcY + h;
    auto band = [&](float x0, float y0, float x1, float y1, const Color& color) {
        x0 = std::max(x0, fx0);
        x1 = std::min(x1, fx1);
        y0 = std::max(y0, fy0);
        y1 = std::min(y1, fy1);
        if (x1 > x0 && y1 > y0) fillRectangle(context, {dx + x0, dx + x1, dy + y0, dy + y1}, color, color.a);
    };
    constexpr float kLight = 150.0f / 255.0f;
    constexpr float kDark = 93.0f / 255.0f;
    constexpr float kMid = 126.0f / 255.0f;
    const Color black{0.0f, 0.0f, 0.0f, 1.0f};
    const Color light{kLight, kLight, kLight, 1.0f};
    const Color dark{kDark, kDark, kDark, 1.0f};
    const Color mid{kMid, kMid, kMid, 1.0f};
    band(0.0f, 0.0f, 20.0f, 1.0f, black);
    band(0.0f, 1.0f, 20.0f, 2.0f, light);
    band(0.0f, 2.0f, 20.0f, 3.0f, dark);
    band(0.0f, 3.0f, 1.0f, 19.0f, light);
    band(1.0f, 3.0f, 2.0f, 19.0f, dark);
    band(18.0f, 3.0f, 19.0f, 19.0f, mid);
    band(19.0f, 3.0f, 20.0f, 19.0f, dark);
    band(0.0f, 19.0f, 20.0f, 20.0f, mid);
    band(0.0f, 20.0f, 20.0f, 21.0f, dark);
    band(0.0f, 21.0f, 20.0f, 22.0f, black);
    const float ix0 = std::max(kHotbarInteriorX0, fx0);
    const float ix1 = std::min(kHotbarInteriorX1, fx1);
    const float iy0 = std::max(kHotbarInteriorY0, fy0);
    const float iy1 = std::min(kHotbarInteriorY1, fy1);
    if (ix1 > ix0 && iy1 > iy0) {
        constexpr Color kInteriorColor{39.0f / 255.0f, 37.0f / 255.0f, 5.0f / 255.0f, 1.0f};
        fillRectangle(context, {dx + ix0, dx + ix1, dy + iy0, dy + iy1}, kInteriorColor, kHotbarInteriorAlpha);
    }
}

void drawHotbarFallback(void* context, float nx, float ny, int count, bool vertical, bool roundedCorners) {
    if (count <= 0) return;
    const float tw = kHotbarTileWidth;
    const float th = kHotbarTileHeight;
    if (!vertical) {
        for (int cell = 0; cell < count; ++cell) {
            float srcX = 0.0f;
            float dstX = nx + kStepGui * static_cast<float>(cell);
            float w = tw;
            if (roundedCorners) {
                if (count == 1) {
                    srcX = 2.0f;
                    dstX += 2.0f;
                    w = tw - 4.0f;
                } else if (cell == 0) {
                    srcX = 2.0f;
                    dstX += 2.0f;
                    w = tw - 2.0f;
                } else if (cell == count - 1) {
                    w = tw - 2.0f;
                }
            }
            drawHotbarFallbackCell(context, dstX, ny, srcX, 0.0f, w, th);
        }
        return;
    }
    for (int cell = 0; cell < count; ++cell) {
        float srcY = 1.0f;
        float dstY = ny + 1.0f + kVerticalStepGui * static_cast<float>(cell);
        float h = th - 2.0f;
        if (roundedCorners) {
            if (count == 1) {
                srcY = 3.0f;
                dstY = ny + 3.0f;
                h = th - 4.0f;
            } else if (cell == 0) {
                srcY = 3.0f;
                dstY = ny + 3.0f;
                h = th - 4.0f;
            } else if (cell == count - 1) {
                h = th - 4.0f;
            }
        } else if (count == 1) {
            srcY = 0.0f;
            dstY = ny;
            h = th;
        } else if (cell == 0) {
            srcY = 0.0f;
            dstY = ny;
            h = th - 1.0f;
        } else if (cell == count - 1) {
            h = th - 1.0f;
        }
        drawHotbarFallbackCell(context, nx, dstY, 0.0f, srcY, tw, h);
    }
}

// Draws one UV-cropped part of a hotbar slot tile. Source values are in tile pixels
// (20x22), destination values are GUI units (absolute, origin already added).
void drawHotbarSlice(void* context, const ClientTexture& texture,
                     float dstX, float dstY, float dstW, float dstH,
                     float srcX, float srcY, float srcW, float srcH) {
    if (dstW <= 0.0f || dstH <= 0.0f || srcW <= 0.0f || srcH <= 0.0f) return;
    drawImage(context, texture, {dstX, dstY}, {dstW, dstH},
              {srcX / kHotbarTileWidth, srcY / kHotbarTileHeight},
              {srcW / kHotbarTileWidth, srcH / kHotbarTileHeight});
}

// Draws one hotbar tile cell (tile pixels srcX/srcY/w/h, drawn 1:1) with an opaque
// frame from the texture and its middle filled by fillRectangle at the hotbar's own
// middle alpha. The tile's translucent middle pixels are never drawn from the
// texture, so the middle is as transparent as the vanilla hotbar slot even when
// the image flush does not blend texture alpha.
void drawHotbarCell(void* context, const ClientTexture& tile,
                    float dstX, float dstY, float srcX, float srcY, float w, float h) {
    if (w <= 0.0f || h <= 0.0f) return;
    const float sx0 = srcX;
    const float sx1 = srcX + w;
    const float sy0 = srcY;
    const float sy1 = srcY + h;
    const float dx = dstX - srcX;
    const float dy = dstY - srcY;
    auto slice = [&](float x0, float y0, float x1, float y1) {
        if (x1 <= x0 || y1 <= y0) return;
        drawHotbarSlice(context, tile, dx + x0, dy + y0, x1 - x0, y1 - y0, x0, y0, x1 - x0, y1 - y0);
    };
    const float ix0 = std::max(sx0, kHotbarInteriorX0);
    const float ix1 = std::min(sx1, kHotbarInteriorX1);
    const float iy0 = std::max(sy0, kHotbarInteriorY0);
    const float iy1 = std::min(sy1, kHotbarInteriorY1);
    // Frame rows above/below the middle (includes the black cap rows) and the
    // frame columns beside the middle.
    slice(sx0, sy0, sx1, iy0);
    slice(sx0, iy1, sx1, sy1);
    slice(sx0, iy0, ix0, iy1);
    slice(ix1, iy0, sx1, iy1);
    if (ix1 > ix0 && iy1 > iy0) {
        constexpr Color kInteriorColor{39.0f / 255.0f, 37.0f / 255.0f, 5.0f / 255.0f, 1.0f};
        fillRectangle(context, {dx + ix0, dx + ix1, dy + iy0, dy + iy1},
                      kInteriorColor, kHotbarInteriorAlpha);
    }
}

// Cached engine texture handles for the built-in hotbar slots, caps and the
// empty-armor overlay. Missing entries are requested again on later frames
// until the engine returns a valid texture, then reused (no per-frame lookups).
struct BuiltinTextures {
    std::array<TexturePtr, 4> tiles{};
    TexturePtr startCap{};
    TexturePtr endCap{};
    TexturePtr armorOverlay{};
};

BuiltinTextures& builtinTextures() {
    static BuiltinTextures textures;
    return textures;
}

const ClientTexture* getHotbarTile(void* context, int cell) {
    BuiltinTextures& textures = builtinTextures();
    const std::size_t index = static_cast<std::size_t>(std::clamp(cell, 0, 3));
    TexturePtr& tile = textures.tiles[index];
    if (!tile.clientTexture) tile = getTexture(context, ResourceLocation(kHotbarPiecePaths[index]));
    if (!tile.clientTexture) tile = getTexture(context, ResourceLocation(kHotbarTexturePath));
    if (!tile.clientTexture) return nullptr;
    return &tile.getClientTexture();
}

const ClientTexture* getHotbarCap(void* context, bool end) {
    TexturePtr& cap = end ? builtinTextures().endCap : builtinTextures().startCap;
    if (!cap.clientTexture) {
        cap = getTexture(context, ResourceLocation(end ? kHotbarEndCapPath : kHotbarStartCapPath));
    }
    if (!cap.clientTexture) return nullptr;
    return &cap.getClientTexture();
}

const ClientTexture* getArmorSlotOverlay(void* context) {
    TexturePtr& overlay = builtinTextures().armorOverlay;
    if (!overlay.clientTexture) overlay = getTexture(context, ResourceLocation(kArmorSlotOverlayPath));
    if (!overlay.clientTexture) return nullptr;
    return &overlay.getClientTexture();
}

// Old fast method: Bedrock's built-in hotbar slot textures (no resource pack).
// Tiles and caps are queued as image draws and flushed once; each tile's frame
// comes opaque from the texture and its middle is filled at the hotbar's own
// dark-yellow transparency (see drawHotbarCell).
// Horizontal: tiles side by side with the start/end caps on the left/right ends.
// Vertical: each 20x22 tile is dissected; the black top row (0) and bottom row (21)
// stay only on the first and last slot so interior slots connect into one strip.
// The start/end caps are stretched along the left/right sides to frame the strip.
bool drawHotbarTiles(void* context, float ox, float oy, float stripX, float stripY, int count, bool vertical) {
    if (count <= 0) return false;
    const float ax = ox + stripX;
    const float ay = oy + stripY;
    const float tw = kHotbarTileWidth;
    const float th = kHotbarTileHeight;
    bool drewAny = false;
    if (vertical) {
        for (int cell = 0; cell < count; ++cell) {
            const ClientTexture* tile = getHotbarTile(context, cell);
            if (!tile) continue;
            float srcY = 1.0f;
            float dstY = ay + 1.0f + kVerticalStepGui * static_cast<float>(cell);
            float h = th - 2.0f; // rows 1..20: no black caps between slots
            if (count == 1) {
                srcY = 0.0f;
                dstY = ay;
                h = th;
            } else if (cell == 0) {
                srcY = 0.0f;
                dstY = ay;
                h = th - 1.0f; // keeps the top cap row 0
            } else if (cell == count - 1) {
                h = th - 1.0f; // keeps the bottom cap row 21
            }
            drawHotbarCell(context, *tile, ax, dstY, 0.0f, srcY, tw, h);
            drewAny = true;
        }
        if (!drewAny) return false;
        const float bgHeight = kVerticalStepGui * static_cast<float>(count) + 2.0f;
        if (const ClientTexture* startCap = getHotbarCap(context, false)) {
            drawImage(context, *startCap, {ax - 1.0f, ay}, {1.0f, bgHeight});
        }
        if (const ClientTexture* endCap = getHotbarCap(context, true)) {
            drawImage(context, *endCap, {ax + tw, ay}, {1.0f, bgHeight});
        }
        flushImages(context);
        return true;
    }
    for (int i = 0; i < count; ++i) {
        const ClientTexture* tile = getHotbarTile(context, i);
        if (!tile) continue;
        drawHotbarCell(context, *tile, ax + kStepGui * static_cast<float>(i), ay, 0.0f, 0.0f, tw, th);
        drewAny = true;
    }
    if (!drewAny) return false;
    if (const ClientTexture* startCap = getHotbarCap(context, false)) {
        drawImage(context, *startCap, {ax - 1.0f, ay}, {1.0f, kSizeGui});
    }
    if (const ClientTexture* endCap = getHotbarCap(context, true)) {
        drawImage(context, *endCap, {ax + kStepGui * static_cast<float>(count), ay}, {1.0f, kSizeGui});
    }
    flushImages(context);
    return true;
}

template <typename AddRect>
void addOffhandHorizontalCaps(float ax, float ay, int count, AddRect&& addRect);
template <typename AddRect>
void addOffhandVerticalCaps(float ax, float ay, int count, AddRect&& addRect);

// Offhand Slot style: hotbar cells in the middle with rounded 3 px corners from
// Minecraft Java's 22x22 offhand slot sprite on the outer ends. The corner pixels
// are collected as overlay rectangles so no per-pixel native draw calls are made.
template <typename AddRect>
bool drawRoundedCornerHotbarTiles(void* context, float ox, float oy, float x0, float y0, int count, bool vertical,
                                  AddRect&& addRect) {
    if (count <= 0) return false;
    const float tw = kHotbarTileWidth;
    const float th = kHotbarTileHeight;
    const float ax = ox + x0;
    const float ay = oy + y0;

    if (!vertical) {
        bool drewAny = false;
        for (int cell = 0; cell < count; ++cell) {
            const ClientTexture* tile = getHotbarTile(context, cell);
            if (!tile) continue;
            const float cellX = ax + kStepGui * static_cast<float>(cell);
            float srcX = 0.0f;
            float dstX = cellX;
            float w = tw;
            if (count == 1) {
                srcX = 2.0f;
                dstX = cellX + 2.0f;
                w = tw - 4.0f;
            } else if (cell == 0) {
                srcX = 2.0f;
                dstX = cellX + 2.0f;
                w = tw - 2.0f;
            } else if (cell == count - 1) {
                w = tw - 2.0f;
            }
            drawHotbarCell(context, *tile, dstX, ay, srcX, 0.0f, w, th);
            drewAny = true;
        }
        if (!drewAny) return false;
        flushImages(context);
        addOffhandHorizontalCaps(x0, y0, count, addRect);
        return true;
    }

    // Vertical strip: 22 GUI units wide (tiles + 1 px black cap columns on both
    // sides) and 20*count + 2 high. Tiles are dissected into 20-row cells; the
    // top/bottom black rows are replaced by the rotated Java offhand caps.
    bool drewAny = false;
    for (int cell = 0; cell < count; ++cell) {
        const ClientTexture* tile = getHotbarTile(context, cell);
        if (!tile) continue;
        float srcY = 1.0f;
        float dstY = ay + 1.0f + kVerticalStepGui * static_cast<float>(cell);
        float h = th - 2.0f; // rows 1..20
        if (count == 1) {
            srcY = 3.0f;
            dstY = ay + 3.0f;
            h = th - 4.0f; // rows 3..20
        } else if (cell == 0) {
            srcY = 3.0f;
            dstY = ay + 3.0f;
            h = th - 4.0f; // rows 3..20
        } else if (cell == count - 1) {
            h = th - 4.0f; // rows 1..18
        }
        drawHotbarCell(context, *tile, ax, dstY, 0.0f, srcY, tw, h);
        drewAny = true;
    }
    if (!drewAny) return false;
    const float midHeight = kVerticalStepGui * static_cast<float>(count) - 4.0f;
    if (midHeight > 0.0f) {
        if (const ClientTexture* startCap = getHotbarCap(context, false)) {
            drawImage(context, *startCap, {ax - 1.0f, ay + 3.0f}, {1.0f, midHeight});
        }
        if (const ClientTexture* endCap = getHotbarCap(context, true)) {
            drawImage(context, *endCap, {ax + tw, ay + 3.0f}, {1.0f, midHeight});
        }
    }
    flushImages(context);
    addOffhandVerticalCaps(x0, y0, count, addRect);
    return true;
}

// Minecraft Java's 22x22 offhand slot sprite (hotbar_offhand_left), packed as
// 0xAARRGGBB. The Offhand Slot style draws its rounded corner caps from this
// pixel data in code, so the corners match the Java offhand slot.
constexpr std::uint32_t kOffhandSlotPixels[22][22] = {
    {0x00000000, 0x0D000000, 0xFF000000, 0xFF000000, 0xFF000000, 0xFF000000, 0xFF000000, 0xFF000000, 0xFF000000, 0xFF000000, 0xFF000000, 0xFF000000, 0xFF000000, 0xFF010101, 0xFF020202, 0xFF020202, 0xFF030303, 0xFF040404, 0xFF050505, 0xF1060606, 0x0B000000, 0x00000000},
    {0x0B000000, 0xF4090909, 0xFFC5C5C5, 0xFFA5A5A5, 0xFFA5A5A5, 0xFF909090, 0xFF919191, 0xFFA7A7A7, 0xFF919191, 0xFF939393, 0xFF939393, 0xFF939393, 0xFF929292, 0xFF929292, 0xFF929292, 0xFF929292, 0xFF919191, 0xFF919191, 0xFF919191, 0xFF8B8B8B, 0xF3040404, 0x0D000000},
    {0xF2070707, 0xFFA1A1A1, 0xFF616161, 0xFF5F5F5F, 0xFF5F5F5F, 0xFF676767, 0xFF5D5D5D, 0xFF5E5E5E, 0xFF626262, 0xFF5A5A5A, 0xFF5C5C5C, 0xFF5A5A5A, 0xFE5C5C5C, 0xFE595959, 0xFD5C5C5C, 0xFD656565, 0xFD606060, 0xFC585858, 0xFC5B5B5B, 0xFF6F6F6F, 0xFF595959, 0xFF000000},
    {0xFF060606, 0xFFA8A8A8, 0xFC636363, 0xBC070707, 0xBB070707, 0xBB060606, 0xBB050505, 0xBA050505, 0xBA050505, 0xBA040404, 0xBA040404, 0xBA0A0A04, 0xBA040404, 0xBA080904, 0xBA040404, 0xBA040404, 0xBA040404, 0xBA050504, 0xBC0A0A09, 0xFF727272, 0xFF5C5C5C, 0xFF000000},
    {0xFF040404, 0xFF929292, 0xFC5E5E5E, 0xBA040404, 0xBA1A1C04, 0xBA262404, 0xBA262404, 0xBA191A04, 0xBA262405, 0xBA272406, 0xBA2D290A, 0xBA272405, 0xBA262405, 0xBA262305, 0xBA161804, 0xBA272505, 0xBA272505, 0xBA272505, 0xBC2A280A, 0xFF7C7C7C, 0xFF535353, 0xFF000000},
    {0xFF040404, 0xFFA8A8A8, 0xFD5B5B5B, 0xBA040404, 0xBA262404, 0xBA272505, 0xBA272505, 0xBA262404, 0xBA252404, 0xBA272505, 0xBA272505, 0xBA262404, 0xBA252404, 0xBA252404, 0xBA292506, 0xBA272505, 0xBA272505, 0xBA272505, 0xBB292609, 0xFF7D7D7D, 0xFF5A5A5A, 0xFF000000},
    {0xFF020202, 0xFF939393, 0xFD656565, 0xBA040404, 0xBA272505, 0xBA2B2707, 0xBA262404, 0xBA191A04, 0xBA262404, 0xBA252404, 0xBA252404, 0xBA272505, 0xBA2A2607, 0xBA2B2707, 0xBA272505, 0xBA272505, 0xBA272505, 0xBA2B2808, 0xBB292708, 0xFF7D7D7D, 0xFF585858, 0xFF000000},
    {0xFF020202, 0xFF929292, 0xFD5C5C5C, 0xBA040404, 0xBA2B2707, 0xBA2D2A09, 0xBA262404, 0xBA1B1D04, 0xBA272505, 0xBA272505, 0xBA272505, 0xBA262405, 0xBA202205, 0xBA2D290A, 0xBA272505, 0xBA272505, 0xBA272505, 0xBA2D2A09, 0xBB282607, 0xFF7D7D7D, 0xFF5B5B5B, 0xFF000000},
    {0xFF010101, 0xFF929292, 0xFE5C5C5C, 0xBA040404, 0xBA272505, 0xBA2A2607, 0xBA272505, 0xBA2D290A, 0xBA272505, 0xBA272505, 0xBA272505, 0xBA272505, 0xBA272505, 0xBA272505, 0xBA272505, 0xBA272505, 0xBA272505, 0xBA262404, 0xBA1E2106, 0xFF7D7D7D, 0xFF5C5C5C, 0xFF000000},
    {0xFF000000, 0xFF929292, 0xFE5C5C5C, 0xBA040404, 0xBA272505, 0xBA272505, 0xBA272405, 0xBA272505, 0xBA262404, 0xBA1D2004, 0xBA262404, 0xBA1B1D04, 0xBA272505, 0xBA262405, 0xBA272505, 0xBA292506, 0xBA262404, 0xBA161804, 0xBA272505, 0xFF7D7D7D, 0xFF5F5F5F, 0xFF000000},
    {0xFF000000, 0xFF939393, 0xFF5F5F5F, 0xBA040404, 0xBA272505, 0xBA292506, 0xBA1B1D04, 0xBA272505, 0xBA272505, 0xBA272406, 0xBA202205, 0xBA272505, 0xBA2D290A, 0xBA222205, 0xBA262404, 0xBA272505, 0xBA252404, 0xBA2D290A, 0xBA272505, 0xFF7E7E7E, 0xFF616161, 0xFF000000},
    {0xFF000000, 0xFF939393, 0xFF5D5D5D, 0xBA040404, 0xBA1D2004, 0xBA272406, 0xBA262404, 0xBA292506, 0xBA2B2707, 0xBA252404, 0xBA252404, 0xBA262404, 0xBA272505, 0xBA272505, 0xBA1B1D04, 0xBA272505, 0xBA272405, 0xBA252404, 0xBA272505, 0xFF898989, 0xFF5D5D5D, 0xFF000000},
    {0xFF000000, 0xFF939393, 0xFF5D5D5D, 0xBA040404, 0xBA292406, 0xBA272405, 0xBA272505, 0xBA272505, 0xBA1B1D04, 0xBA272505, 0xBA2D2A09, 0xBA252404, 0xBA272505, 0xBA272505, 0xBA272505, 0xBA2B2707, 0xBA262305, 0xBA272505, 0xBA2D2A09, 0xFF737373, 0xFF5C5C5C, 0xFF000000},
    {0xFF000000, 0xFF919191, 0xFF666666, 0xBA060605, 0xBA262405, 0xBA272505, 0xBA1B1D04, 0xBA292406, 0xBA262405, 0xBA272505, 0xBA272505, 0xBA272505, 0xBA292506, 0xBA262405, 0xBA272505, 0xBA272405, 0xBA191A04, 0xBA262404, 0xBA272405, 0xFE7D7D7D, 0xFF5A5A5A, 0xFF000000},
    {0xFF000000, 0xFF919191, 0xFF676767, 0xBA070705, 0xBA262404, 0xBA272505, 0xBA262404, 0xBA292506, 0xBA292506, 0xBA272505, 0xBA272505, 0xBA272405, 0xBA272405, 0xBA1B1D04, 0xBA262405, 0xBA262405, 0xBA2B2707, 0xBA191A04, 0xBA262404, 0xFE7D7D7C, 0xFF5D5D5D, 0xFF010101},
    {0xFF000000, 0xFF909090, 0xFF5E5E5E, 0xBB050505, 0xBA2D2A09, 0xBA272505, 0xBA1D2004, 0xBA262405, 0xBA1B1D04, 0xBA262404, 0xBA252404, 0xBA262404, 0xBA272505, 0xBA202205, 0xBA292506, 0xBA252404, 0xBA1B1D04, 0xBA202204, 0xBA262405, 0xFD797978, 0xFF5B5B5B, 0xFF010101},
    {0xFF000000, 0xFF909090, 0xFF5E5E5E, 0xBB060606, 0xBA262405, 0xBA2D2A09, 0xBA262505, 0xBA292506, 0xBA262405, 0xBA252404, 0xBA262404, 0xBA272505, 0xBA292506, 0xBA272505, 0xBA272505, 0xBA272505, 0xBA272505, 0xBA272505, 0xBA272405, 0xFD7C7C7C, 0xFF676767, 0xFF020202},
    {0xFF000000, 0xFF8E8E8E, 0xFF5E5E5E, 0xBB070707, 0xBA262404, 0xBA272505, 0xBA272505, 0xBA272505, 0xBA272505, 0xBA272505, 0xBA272505, 0xBA272505, 0xBA272505, 0xBA2F2B0D, 0xBA262405, 0xBA272405, 0xBA272505, 0xBA272505, 0xBA272405, 0xFD7C7C7B, 0xFF5D5D5D, 0xFF020202},
    {0xFF000000, 0xFF8E8E8E, 0xFF5E5E5E, 0xBC070707, 0xBA252304, 0xBA272505, 0xBA191A04, 0xBA242304, 0xBA262404, 0xBA1B1D04, 0xBA262404, 0xBA272405, 0xBA272505, 0xBA282607, 0xBB181A06, 0xBB282609, 0xBB292708, 0xBC2B290A, 0xBC2B290A, 0xFC7D7D7D, 0xFF5E5E5E, 0xFF020202},
    {0xFF000000, 0xFF8D8D8D, 0xFF707070, 0xFC7A7A7A, 0xFD7C7C7B, 0xFD7C7C7C, 0xFD7C7C7C, 0xFE7D7D7C, 0xFE7D7D7D, 0xFF7E7E7E, 0xFF7E7E7E, 0xFF7E7E7E, 0xFF888888, 0xFF838383, 0xFF7D7D7D, 0xFF7D7D7D, 0xFF707070, 0xFF868686, 0xFF7F7F7F, 0xFF7C7C7C, 0xFF5A5A5A, 0xF1030303},
    {0x0C000000, 0xF4060606, 0xFF636363, 0xFF5E5E5E, 0xFF5D5D5D, 0xFF606060, 0xFF5D5D5D, 0xFF5D5D5D, 0xFF626262, 0xFF626262, 0xFF5D5D5D, 0xFF5A5A5A, 0xFF5C5C5C, 0xFF656565, 0xFF5B5B5B, 0xFF5B5B5B, 0xFF636363, 0xFF5A5A5A, 0xFF595959, 0xFF595959, 0xF3030303, 0x0A000000},
    {0x00000000, 0x0A000000, 0xF2030303, 0xFF020202, 0xFF020202, 0xFF010101, 0xFF010101, 0xFF010101, 0xFF000000, 0xFF000000, 0xFF000000, 0xFF000000, 0xFF000000, 0xFF000000, 0xFF000000, 0xFF000000, 0xFF000000, 0xFF000000, 0xFF000000, 0xFF000000, 0x0C000000, 0x00000000},
};

// Adds one horizontal run of equal pixels from a cap row, skipping transparent pixels.
template <typename AddRect>
void addOffhandCapRow(int row, int firstCol, int columns, float startX, float y, AddRect&& addRect) {
    int col = 0;
    while (col < columns) {
        const std::uint32_t color = kOffhandSlotPixels[row][firstCol + col];
        if ((color >> 24) == 0) { ++col; continue; }
        int end = col + 1;
        while (end < columns && kOffhandSlotPixels[row][firstCol + end] == color) ++end;
        addRect(startX + static_cast<float>(col), y, static_cast<float>(end - col), 1.0f, color);
        col = end;
    }
}

template <typename AddRect>
void addOffhandHorizontalCaps(float ax, float ay, int count, AddRect&& addRect) {
    const float leftX = ax - 1.0f;
    const float rightX = ax + kStepGui * static_cast<float>(count) - 2.0f;
    for (int row = 0; row < 22; ++row) {
        addOffhandCapRow(row, 0, 3, leftX, ay + static_cast<float>(row), addRect);
        addOffhandCapRow(row, 19, 3, rightX, ay + static_cast<float>(row), addRect);
    }
}

// Vertical strips: the Java offhand caps are rotated 90 degrees into full-width
// 22 px by 3 px bands on the top and bottom ends, so the four corners round off
// exactly like the horizontal Offhand Slot background.
template <typename AddRect>
void addOffhandVerticalCaps(float ax, float ay, int count, AddRect&& addRect) {
    const float leftX = ax - 1.0f;
    const float topY = ay;
    const float bottomY = ay + kVerticalStepGui * static_cast<float>(count) - 1.0f;
    for (int capRow = 0; capRow < 3; ++capRow) {
        for (int side = 0; side < 2; ++side) {
            const float y = (side == 0 ? topY : bottomY) + static_cast<float>(capRow);
            const int sourceCol = side == 0 ? capRow : 19 + capRow;
            int j = 0;
            while (j < 22) {
                const std::uint32_t color = kOffhandSlotPixels[21 - j][sourceCol];
                if ((color >> 24) == 0) { ++j; continue; }
                int end = j + 1;
                while (end < 22 && kOffhandSlotPixels[21 - end][sourceCol] == color) ++end;
                addRect(leftX + static_cast<float>(j), y, static_cast<float>(end - j), 1.0f, color);
                j = end;
            }
        }
    }
}

// 32x32 warning icon art drawn in code inside the 8x8 GUI-unit box. It is a
// code copy of assets/warning_art.png: a rounded bright-red (#DD3232) badge
// with a dark-red (#B90F0F) field and a white/pale-pink exclamation mark.
// Palette: 0 transparent, 1 #DD3232, 2 #B90F0F, 3 #FFDBDB, 4 #FFE8E8.
constexpr int kWarningArtSize = 32;
constexpr float kWarningPixelGui = kWarningSizeGui / static_cast<float>(kWarningArtSize);
constexpr std::uint8_t kWarningPixels[kWarningArtSize][kWarningArtSize] = {
    {0,0,0,0,0,0,0,0,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,0,0,0,0,0,0,0,0},
    {0,0,0,0,0,0,0,0,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,0,0,0,0,0,0,0,0},
    {0,0,0,0,0,0,0,0,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,0,0,0,0,0,0,0,0},
    {0,0,0,0,0,0,0,0,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,0,0,0,0,0,0,0,0},
    {0,0,0,0,1,1,1,1,2,2,2,2,2,2,2,2,2,2,2,2,2,2,2,2,1,1,1,1,0,0,0,0},
    {0,0,0,0,1,1,1,1,2,2,2,2,2,2,2,2,2,2,2,2,2,2,2,2,1,1,1,1,0,0,0,0},
    {0,0,0,0,1,1,1,1,2,2,2,2,2,2,3,3,3,3,2,2,2,2,2,2,1,1,1,1,0,0,0,0},
    {0,0,0,0,1,1,1,1,2,2,2,2,2,2,3,3,3,3,2,2,2,2,2,2,1,1,1,1,0,0,0,0},
    {1,1,1,1,2,2,2,2,2,2,2,2,2,2,3,3,4,4,2,2,2,2,2,2,2,2,2,2,1,1,1,1},
    {1,1,1,1,2,2,2,2,2,2,2,2,2,2,3,3,4,4,2,2,2,2,2,2,2,2,2,2,1,1,1,1},
    {1,1,1,1,2,2,2,2,2,2,2,2,2,2,3,3,4,4,2,2,2,2,2,2,2,2,2,2,1,1,1,1},
    {1,1,1,1,2,2,2,2,2,2,2,2,2,2,3,3,4,4,2,2,2,2,2,2,2,2,2,2,1,1,1,1},
    {1,1,1,1,2,2,2,2,2,2,2,2,2,2,3,3,4,4,2,2,2,2,2,2,2,2,2,2,1,1,1,1},
    {1,1,1,1,2,2,2,2,2,2,2,2,2,2,3,3,4,4,2,2,2,2,2,2,2,2,2,2,1,1,1,1},
    {1,1,1,1,2,2,2,2,2,2,2,2,2,2,3,3,4,4,2,2,2,2,2,2,2,2,2,2,1,1,1,1},
    {1,1,1,1,2,2,2,2,2,2,2,2,2,2,3,3,4,4,2,2,2,2,2,2,2,2,2,2,1,1,1,1},
    {1,1,1,1,2,2,2,2,2,2,2,2,2,2,3,3,4,4,2,2,2,2,2,2,2,2,2,2,1,1,1,1},
    {1,1,1,1,2,2,2,2,2,2,2,2,2,2,3,3,4,4,2,2,2,2,2,2,2,2,2,2,1,1,1,1},
    {1,1,1,1,2,2,2,2,2,2,2,2,2,2,2,2,2,2,2,2,2,2,2,2,2,2,2,2,1,1,1,1},
    {1,1,1,1,2,2,2,2,2,2,2,2,2,2,2,2,2,2,2,2,2,2,2,2,2,2,2,2,1,1,1,1},
    {1,1,1,1,2,2,2,2,2,2,2,2,2,2,2,2,2,2,2,2,2,2,2,2,2,2,2,2,1,1,1,1},
    {1,1,1,1,2,2,2,2,2,2,2,2,2,2,2,2,2,2,2,2,2,2,2,2,2,2,2,2,1,1,1,1},
    {1,1,1,1,2,2,2,2,2,2,2,2,2,2,3,3,4,4,2,2,2,2,2,2,2,2,2,2,1,1,1,1},
    {1,1,1,1,2,2,2,2,2,2,2,2,2,2,3,3,4,4,2,2,2,2,2,2,2,2,2,2,1,1,1,1},
    {0,0,0,0,1,1,1,1,2,2,2,2,2,2,3,3,3,3,2,2,2,2,2,2,1,1,1,1,0,0,0,0},
    {0,0,0,0,1,1,1,1,2,2,2,2,2,2,3,3,3,3,2,2,2,2,2,2,1,1,1,1,0,0,0,0},
    {0,0,0,0,1,1,1,1,2,2,2,2,2,2,2,2,2,2,2,2,2,2,2,2,1,1,1,1,0,0,0,0},
    {0,0,0,0,1,1,1,1,2,2,2,2,2,2,2,2,2,2,2,2,2,2,2,2,1,1,1,1,0,0,0,0},
    {0,0,0,0,0,0,0,0,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,0,0,0,0,0,0,0,0},
    {0,0,0,0,0,0,0,0,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,0,0,0,0,0,0,0,0},
    {0,0,0,0,0,0,0,0,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,0,0,0,0,0,0,0,0},
    {0,0,0,0,0,0,0,0,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,0,0,0,0,0,0,0,0},
};
constexpr std::uint32_t kWarningPalette[5] = {
    0x00000000u,
    0xFFDD3232u,
    0xFFB90F0Fu,
    0xFFFFDBDBu,
    0xFFFFE8E8u,
};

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
    const ClientTexture* overlay = getArmorSlotOverlay(context);
    if (!overlay) return false;
    constexpr float frameWidth = 1.0f / static_cast<float>(kArmorSlotOverlayFrames);
    bool drewAny = false;
    for (int i = 0; i < entryCount; ++i) {
        const ArmorInfo& entry = entries[static_cast<std::size_t>(i)];
        if (entry.hasItem || entry.piece < 0 || entry.piece >= 4) continue;
        const float slotX = stripX + (vertical ? 0.0f : kStepGui * static_cast<float>(i));
        const float slotY = stripY + (vertical ? kVerticalStepGui * static_cast<float>(i) : 0.0f);
        drawImage(context, *overlay,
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
    if (!context || !events_armor_hud::launcher::isHudScreenOpen()) return;
    void* client = *reinterpret_cast<void**>(reinterpret_cast<std::byte*>(context) +
        offsets::ShulkerPreview::MinecraftUIRenderContextClient);
    if (!client) return;
    void* knownClient = events_armor_hud::core::gamehooks::clientInstance();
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
    if (!context || !client || !events_armor_hud::launcher::isHudScreenOpen()) return;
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
    moduleId = "events_armor_hud.ArmorHUD";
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
            events_armor_hud::hooks::remove(hudRendererHook);
            hudRendererHook = nullptr;
            hudCameraRendererOriginal = nullptr;
        }
    }
}

void ArmorHudModule::onInit() {
    ensureMinecraftFont();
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
        hudRendererHook = events_armor_hud::hooks::install(
            reinterpret_cast<void*>(hudRenderer),
            reinterpret_cast<void*>(hudCameraRendererDetour),
            reinterpret_cast<void**>(&hudCameraRendererOriginal));
    }
    if (!hudRendererHook) {
        events_armor_hud::core::uirender::subscribe(renderPass);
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
        .category("style", "Background", "Appearance, visibility and durability display")
        .category("position", "Position", "Where the armor HUD sits on screen")
        .category("warning", "Warning", "Low durability warning");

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

    // Background tab.
    addToggle("enabled", "Enabled", "style", true, enabledNow);
    addChoice("style", "Background", "style", "hotbar", styleToken(cfg.style),
              {{"hotbar", "Hotbar"}, {"rounded_corners", "Offhand Slot"}, {"none", "None"}});
    addToggle("widgetShown", "Collapsing slots", "style", true, cfg.widgetShown == WidgetShown::NotEmpty,
              "On shows only slots with armor pieces, off shows all slots");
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
    if (j.contains("widgetShown")) {
        if (j["widgetShown"].is_boolean()) {
            m_config.widgetShown = j["widgetShown"].get<bool>() ? WidgetShown::NotEmpty : WidgetShown::Always;
        } else if (readString("widgetShown", text)) {
            m_config.widgetShown = parseWidgetShownValue(text, m_config.widgetShown);
        }
    }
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
    switch (config.widgetShown) {
        case WidgetShown::Always:
            for (const auto& piece : armor) addEntry(piece);
            break;
        case WidgetShown::NotEmpty:
            for (const auto& piece : armor) if (piece.hasItem) addEntry(piece);
            break;
    }
    if (config.reversed) std::reverse(entries.begin(), entries.begin() + entryCount);

    const bool widgetVisible = entryCount > 0;
    float widgetX = 0.0f;
    float widgetY = 0.0f;
    float widgetWidth = 0.0f;
    float widgetHeight = 0.0f;

    if (widgetVisible) {
        // Horizontal footprint: 20x22 cells, 20 px step. Vertical footprint: 20 px
        // tile width with 20 px step, and the background is 20*count + 2 high.
        widgetWidth = vertical ? kStepGui : kStepGui * static_cast<float>(entryCount);
        widgetHeight = vertical ? kVerticalStepGui * static_cast<float>(entryCount) + 2.0f : kSizeGui;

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
                widgetX = (guiWidth - widgetWidth) * 0.5f;
                break;
            case Anchor::Top:
            case Anchor::VertCenter:
            case Anchor::Bottom:
                widgetX = (config.side == Side::Left) ? 0.0f : guiWidth - widgetWidth;
                break;
            case Anchor::Hotbar:
                widgetX = guiWidth * 0.5f + (kHotbarOffsetGui + addedHotbarOffset) * sideMultiplier +
                          widgetWidth * sideOffsetMultiplier;
                break;
        }
        widgetX += static_cast<float>(config.offsetX) * sideMultiplier;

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
    std::array<ItemDraw, 4> itemDraws{};
    int itemDrawCount = 0;
    frame.texts.reserve(24);
    auto addWarning = [&](float xGui, float yGui) {
        if (frame.warningCount < static_cast<int>(frame.warnings.size())) {
            frame.warnings[static_cast<std::size_t>(frame.warningCount++)] = {xGui, yGui};
        }
    };
    auto addCornerRect = [&](float xGui, float yGui, float wGui, float hGui, std::uint32_t color) {
        if (frame.cornerCount < static_cast<int>(frame.corners.size())) {
            frame.corners[static_cast<std::size_t>(frame.cornerCount++)] = {xGui, yGui, wGui, hGui, color};
        }
    };

    // Draw the old-style slot background and empty-slot icons first (behind items).
    bool drewBackgroundFill = false;
    bool drewBackgroundImages = false;
    if (widgetVisible) {
        if (config.style == Style::Hotbar) {
            if (!drawHotbarTiles(context, ox, oy, widgetX, widgetY, entryCount, vertical)) {
                drawHotbarFallback(context, ox + widgetX, oy + widgetY, entryCount, vertical, false);
                drewBackgroundFill = true;
            }
        } else if (config.style == Style::RoundedCorners) {
            if (!drawRoundedCornerHotbarTiles(context, ox, oy, widgetX, widgetY, entryCount, vertical, addCornerRect)) {
                drawHotbarFallback(context, ox + widgetX, oy + widgetY, entryCount, vertical, true);
                if (vertical) {
                    addOffhandVerticalCaps(widgetX, widgetY, entryCount, addCornerRect);
                } else {
                    addOffhandHorizontalCaps(widgetX, widgetY, entryCount, addCornerRect);
                }
                drewBackgroundFill = true;
            }
        }
        const bool drawEmptySlots = config.iconsShown && config.widgetShown == WidgetShown::Always;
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
                frame.barCount < static_cast<int>(frame.bars.size())) {
                frame.bars[static_cast<std::size_t>(frame.barCount++)] = {
                    itemX + 2.0f, itemY + 13.0f,
                    barWidthPixels(entry.damage, entry.maxDamage)};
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

    // Offhand Slot caps, durability bars and warning icons are drawn as overlay rectangles in onFrame().

    {
        std::lock_guard lock(m_frameMutex);
        m_frame = std::move(frame);
    }
}

// ---------------------------------------------------------------------------
// Overlay text (single submission per frame)
// ---------------------------------------------------------------------------
void ArmorHudModule::onFrame() {
    if (!enabled) return;
    ensureMinecraftFont();

    if (!events_armor_hud::launcher::isHudScreenOpen()) {
        pl::modmenu::submitDrawCommands(moduleId, std::span<const pl::modmenu::DrawCommand>{});
        return;
    }

    FrameState frame;
    {
        std::lock_guard lock(m_frameMutex);
        frame = m_frame;
    }

    if (!frame.valid || frame.scale <= 0.0f) {
        pl::modmenu::submitDrawCommands(moduleId, std::span<const pl::modmenu::DrawCommand>{});
        return;
    }

    const float scale = frame.scale;
    const float fontSize = kTextSizeGui * scale;
    const bool fontReady = minecraftFontRegistered.load(std::memory_order_acquire);
    std::vector<pl::modmenu::DrawCommand> commands;
    commands.reserve(frame.texts.size() + static_cast<std::size_t>(frame.warningCount) * 192 +
                     static_cast<std::size_t>(frame.barCount) * 2 + static_cast<std::size_t>(frame.cornerCount));
    if (frame.cornerCount > 0) {
        // Offhand Slot corner caps: Java offhand slot pixels drawn as batched
        // overlay rectangles snapped to whole pixels (no per-pixel native calls).
        for (int i = 0; i < frame.cornerCount; ++i) {
            const CornerSpec& corner = frame.corners[static_cast<std::size_t>(i)];
            const float x0 = std::round((frame.originX + corner.xGui) * scale);
            const float y0 = std::round((frame.originY + corner.yGui) * scale);
            const float x1 = std::round((frame.originX + corner.xGui + corner.wGui) * scale);
            const float y1 = std::round((frame.originY + corner.yGui + corner.hGui) * scale);
            if (x1 <= x0 || y1 <= y0) continue;
            pl::modmenu::DrawCommand pixel;
            pixel.type = pl::modmenu::DrawCommandType::RectFilled;
            pixel.color = corner.color;
            pixel.x = x0;
            pixel.y = y0;
            pixel.w = x1 - x0;
            pixel.h = y1 - y0;
            commands.push_back(std::move(pixel));
        }
    }
    if (frame.barCount > 0) {
        // Flat 13x2 pixel bar built from code rectangles: black track plus a
        // colored top row for the filled pixels, one GUI pixel per texel.
        const float barWidthPx = std::max(1.0f, std::round(static_cast<float>(kDurabilityBarMaxPixels) * scale));
        const float texelPx = std::max(1.0f, std::round(scale));
        const float barHeightPx = texelPx * static_cast<float>(kDurabilityBarRows);
        for (int i = 0; i < frame.barCount; ++i) {
            const BarSpec& bar = frame.bars[static_cast<std::size_t>(i)];
            const int filled = std::clamp(bar.width, 0, kDurabilityBarMaxPixels);
            const float bx = std::round((frame.originX + bar.xGui) * scale);
            const float by = std::round((frame.originY + bar.yGui) * scale);
            pl::modmenu::DrawCommand track;
            track.type = pl::modmenu::DrawCommandType::RectFilled;
            track.color = 0xFF000000u;
            track.x = bx;
            track.y = by;
            track.w = barWidthPx;
            track.h = barHeightPx;
            commands.push_back(std::move(track));
            if (filled > 0) {
                const float fillWidthPx = std::min(barWidthPx,
                    std::max(1.0f, std::round(static_cast<float>(filled) * scale)));
                pl::modmenu::DrawCommand fill;
                fill.type = pl::modmenu::DrawCommandType::RectFilled;
                fill.color = argbOpaque(kDurabilityBarFillColors[static_cast<std::size_t>(filled)]);
                fill.x = bx;
                fill.y = by;
                fill.w = fillWidthPx;
                fill.h = texelPx;
                commands.push_back(std::move(fill));
            }
        }
    }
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
    if (frame.warningCount > 0) {
        // 32x32 warning icon built from code rectangles in the 8x8 GUI-unit box,
        // snapped to whole pixels so bobbing moves clean pixel steps with no blur.
        for (int i = 0; i < frame.warningCount; ++i) {
            const WarningSpec& warning = frame.warnings[static_cast<std::size_t>(i)];
            const float wx = frame.originX + warning.xGui;
            const float wy = frame.originY + warning.yGui;
            for (int row = 0; row < kWarningArtSize; ++row) {
                const float y0 = std::round((wy + static_cast<float>(row) * kWarningPixelGui) * scale);
                const float y1 = std::round((wy + static_cast<float>(row + 1) * kWarningPixelGui) * scale);
                if (y1 <= y0) continue;
                int col = 0;
                while (col < kWarningArtSize) {
                    const std::uint8_t index = kWarningPixels[row][col];
                    if (index == 0) { ++col; continue; }
                    int end = col + 1;
                    while (end < kWarningArtSize && kWarningPixels[row][end] == index) ++end;
                    const float x0 = std::round((wx + static_cast<float>(col) * kWarningPixelGui) * scale);
                    const float x1 = std::round((wx + static_cast<float>(end) * kWarningPixelGui) * scale);
                    if (x1 > x0) {
                        pl::modmenu::DrawCommand pixel;
                        pixel.type = pl::modmenu::DrawCommandType::RectFilled;
                        pixel.color = kWarningPalette[index];
                        pixel.x = x0;
                        pixel.y = y0;
                        pixel.w = x1 - x0;
                        pixel.h = y1 - y0;
                        commands.push_back(std::move(pixel));
                    }
                    col = end;
                }
            }
        }
    }
    pl::modmenu::submitDrawCommands(moduleId, commands);
}
