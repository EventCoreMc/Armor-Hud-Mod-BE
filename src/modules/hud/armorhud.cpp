#include "armorhud.hpp"
#include "embedded/DurabilityBarAtlas.hpp"

namespace {
// Keep embedded atlas linked into the .so (source: assets/durability_bar_atlas.png)
[[maybe_unused]] const std::uint8_t* const kEmbeddedAtlas =
    armor_durability_status::embedded::DurabilityBarAtlasPng;
[[maybe_unused]] const std::size_t kEmbeddedAtlasSize =
    armor_durability_status::embedded::DurabilityBarAtlasSize;
}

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
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <mutex>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {

constexpr std::size_t SlotCount = 6;
constexpr std::size_t FillingContainerItemsOffset = armor_durability_status::sdk::offsets::Inventory::FillingContainerItems;
constexpr std::size_t ItemStackSize = armor_durability_status::sdk::offsets::Inventory::ItemStackSize;
constexpr std::size_t MaxContainerSlots = 64;
constexpr float VanillaItemSize = 16.0f;
constexpr float HotbarCellWidth = 20.0f;
constexpr float HotbarCellHeight = 22.0f;
constexpr float HotbarItemInsetX = 2.0f;
constexpr float HotbarItemInsetY = 3.0f;
constexpr const char* HotbarTexturePath = "textures/ui/hotbar_1";
constexpr std::array<const char*, 4> HotbarPiecePaths{
    "textures/ui/hotbar_0",
    "textures/ui/hotbar_1",
    "textures/ui/hotbar_2",
    "textures/ui/hotbar_3"
};
constexpr const char* HotbarStartCapPath = "textures/ui/hotbar_start_cap";
constexpr const char* HotbarEndCapPath = "textures/ui/hotbar_end_cap";
constexpr const char* MinecraftLibrary = "libminecraftpe.so";

// Vanilla hotbar tiles are ~73% opaque (hotbar_*.png alpha 186/255); the end caps use 0.65
// in hud_screen.json. Flush the mod tiles with these values so the slot backgrounds are
// see-through like the vanilla hotbar slots.
constexpr float HotbarSlotAlpha = 186.0f / 255.0f;
constexpr float HotbarCapAlpha = 0.65f;

// Fixed values, in GUI units: multiplied by the current GUI scale so everything follows it.
// (At GUI scale 3 these equal the old 48 px item, 22 px text, 6 px text gap and 20 px side gap.)
constexpr float SlotSizeGui = 16.0f;
constexpr float DurabilityTextSizeGui = 22.0f / 3.0f;
constexpr float DurabilityTextGapGui = 2.0f;
constexpr float AnchorSideGapGui = 20.0f / 3.0f;
constexpr float DefaultGuiScale = 3.0f;
// Vanilla stack count (measured from the game's own hotbar at GUI scale 3):
// 8 unit font (digits 7 units tall), right edge of the digits 17 units from the item's left edge
// (+1 unit of letter spacing in the text box), digit bottom 15.67 units below the item's top edge.
constexpr float StackCountSizeGui = 8.0f;
constexpr float StackCountRightGui = 18.0f;
constexpr float StackCountBottomGui = 15.67f;
// With minecraft.ttf in the overlay the digits' bottom sits about 0.64 em above the y we pass in
// (measured: 14 px at 22 px text), so the y is pushed down by that much to land the digits where we want.
constexpr float MinecraftFontBaselineShiftEm = 14.0f / 22.0f;

// Empty armor slot icons: 4 frames (helmet, chestplate, leggings, boots) in a 64x16 strip
constexpr const char* ArmorSlotOverlayPath = "textures/ui/armors_slot_overlay";
constexpr std::size_t ArmorSlotOverlayFrames = 4;

// Durability colors, index = filled pixels of the bar (0..13); same colors as durability_bar_atlas.png
constexpr std::uint8_t BarColorR[14] = {0, 255, 255, 255, 255, 255, 255, 255, 207, 175, 127, 95, 47, 15};
constexpr std::uint8_t BarColorG[14] = {0, 31, 63, 111, 143, 191, 223, 255, 255, 255, 255, 255, 255, 255};

// "Align With Hotbar": the armor HUD sits on the same row as the hotbar, to its left or right.
// Hotbar size is in GUI units (multiplied by the current GUI scale). Tweak if your hotbar differs.
// Measured on a phone screenshot: touch hotbar = 9 slots + "..." button, 203 units wide, 4 px above the bottom at scale 3.
constexpr float AnchorHotbarWidth = 203.0f;
constexpr float AnchorHotbarBottomMargin = 1.33f;  // gap between hotbar bottom and screen bottom
std::atomic<float> hudGuiScale{0.0f};              // surface px per GUI unit, set every frame in renderNative

float currentGuiScale() {
    const float scale = hudGuiScale.load(std::memory_order_acquire);
    return scale > 0.0f ? scale : DefaultGuiScale;
}

// Minecraft font for the durability text (resources/minecraft.ttf, embedded at build time by xmake's bin2c rule).
const unsigned char kMinecraftFont[] = {
#include "minecraft.ttf.h"
};
constexpr const char* MinecraftFontId = "armor_durability_status.minecraft";
std::atomic_bool minecraftFontRegistered{false};

void ensureMinecraftFont() {
    if (minecraftFontRegistered.load(std::memory_order_acquire)) return;
    if (pl::modmenu::registerFont(MinecraftFontId,
            std::span<const unsigned char>(kMinecraftFont, sizeof(kMinecraftFont)))) {
        minecraftFontRegistered.store(true, std::memory_order_release);
    }
}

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

// Reset the UI shader colour to white while the HUD textures are drawn. This keeps the
// texture's own alpha, so transparent pixels stay transparent instead of taking the tint
// left over from the previous UI element.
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

enum class ResourceFileSystem : int {
    UserPackage = 0
};

class ResourceLocation {
public:
    ResourceFileSystem fileSystem;
    std::string path;
    std::uint64_t pathHash;
    std::uint64_t fullHash;

    explicit ResourceLocation(std::string_view value)
        : fileSystem(ResourceFileSystem::UserPackage),
          path(value),
          pathHash(computeHash(path)),
          fullHash(pathHash ^ static_cast<std::uint64_t>(fileSystem)) {}

private:
    static std::uint64_t computeHash(std::string_view value) {
        constexpr std::uint64_t offset = 1469598103934665603ULL;
        constexpr std::uint64_t prime = 1099511628211ULL;
        std::uint64_t hash = offset;
        for (unsigned char ch : value) hash = static_cast<std::uint64_t>(ch) ^ (prime * hash);
        return hash;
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
    std::uint64_t hash;
    std::string value;
    mutable const HashedString* lastMatch;

    explicit HashedString(const char* text)
        : hash(computeHash(text ? std::string_view(text) : std::string_view())),
          value(text ? text : ""),
          lastMatch(nullptr) {}

private:
    static std::uint64_t computeHash(std::string_view text) {
        if (text.empty()) return 0;
        constexpr std::uint64_t offset = 0xCBF29CE484222325ULL;
        constexpr std::uint64_t prime = 0x100000001B3ULL;
        std::uint64_t result = offset;
        for (char character : text) {
            result = static_cast<std::uint64_t>(static_cast<unsigned char>(character)) ^ (prime * result);
        }
        return result;
    }
};

using HudCameraRendererFn = void (*)(void*, void*, void*, void*, int);
using BaseActorRenderContextCtorFn = void (*)(void*, void*, void*, void*);
struct NbtTreeKey {
    const char* data;
    std::size_t len;
};

using NbtTreeFindFn = void* (*)(void*, const NbtTreeKey*);
using ItemStackBaseGetRawNameIdFn = std::string (*)(void*);
using ItemRendererRenderGuiItemNewFn = std::uint64_t (*)(
    void*, void*, void*, unsigned int, unsigned char, std::uint64_t,
    float, float, float, float, float);

HudCameraRendererFn hudCameraRendererOriginal = nullptr;
BaseActorRenderContextCtorFn baseActorRenderContextCtor = nullptr;
NbtTreeFindFn nbtTreeFind = nullptr;
ItemStackBaseGetRawNameIdFn itemStackBaseGetRawNameId = nullptr;
ItemRendererRenderGuiItemNewFn itemRendererRenderGuiItemNew = nullptr;
// Published by the Hands module every layout pass so Armor can stack outside it
// when both are aligned to the same side of the hotbar. Width 0 = Hands hidden/disabled.
std::atomic<float> handsStripWidth{0.0f};
std::atomic<int> handsStripAlign{0};
std::vector<ArmorHudModule*> moduleInstances;
std::mutex moduleInstancesMutex;
armor_durability_status::hooks::Handle hudRendererHook = nullptr;

constexpr std::array<const char*, SlotCount> HudElementIds{
    "armor_durability_status.armorhud.helmet",
    "armor_durability_status.armorhud.chestplate",
    "armor_durability_status.armorhud.leggings",
    "armor_durability_status.armorhud.boots",
    "armor_durability_status.armorhud.offhand",
    "armor_durability_status.armorhud.mainhand"
};

constexpr std::array<const char*, SlotCount> HudElementNames{
    "Helmet", "Chestplate", "Leggings", "Boots", "Offhand", "Main Hand"
};

constexpr std::array<const char*, SlotCount> HudXKeys{
    "hudHelmetPosX", "hudChestplatePosX", "hudLeggingsPosX", "hudBootsPosX", "hudOffhandPosX", "hudMainhandPosX"
};

constexpr std::array<const char*, SlotCount> HudYKeys{
    "hudHelmetPosY", "hudChestplatePosY", "hudLeggingsPosY", "hudBootsPosY", "hudOffhandPosY", "hudMainhandPosY"
};

namespace mem = armor_durability_status::memory;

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
    return *reinterpret_cast<void**>(reinterpret_cast<std::byte*>(client) + armor_durability_status::sdk::offsets::ShulkerPreview::ClientInstanceMinecraftGame);
}

void* getStackItem(void* stack) {
    if (!stack) return nullptr;
    void* counter = *reinterpret_cast<void**>(reinterpret_cast<std::byte*>(stack) + armor_durability_status::sdk::offsets::ShulkerPreview::ItemStackBaseItem);
    if (!counter) return nullptr;
    return *reinterpret_cast<void**>(reinterpret_cast<std::byte*>(counter) + armor_durability_status::sdk::offsets::ShulkerPreview::SharedCounterPointer);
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
    void* screenContext = *reinterpret_cast<void**>(reinterpret_cast<std::byte*>(context) + armor_durability_status::sdk::offsets::ShulkerPreview::MinecraftUIRenderContextScreenContext);
    if (!screenContext) return;
    auto* constantBuffers = *reinterpret_cast<std::byte**>(reinterpret_cast<std::byte*>(screenContext) + armor_durability_status::sdk::offsets::ScreenContext::mActorShaderConstants);
    if (!constantBuffers) return;
    auto* shaderConstantBuffer = *reinterpret_cast<std::byte**>(constantBuffers + armor_durability_status::sdk::offsets::ActorShaderConstants::mHudOpacity);
    if (!shaderConstantBuffer) return;
    auto* opacityPtr = *reinterpret_cast<float**>(shaderConstantBuffer + armor_durability_status::sdk::offsets::ShaderConstant::mData);
    if (!opacityPtr) return;
    if (*opacityPtr != opacity) {
        *opacityPtr = opacity;
        *reinterpret_cast<std::uint8_t*>(shaderConstantBuffer + armor_durability_status::sdk::offsets::ShaderConstant::mDirty) = 1;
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

bool validRectangle(const RectangleArea& area) {
    return std::isfinite(area.x0) && std::isfinite(area.x1) && std::isfinite(area.y0) && std::isfinite(area.y1) &&
           area.x1 > area.x0 && area.y1 > area.y0;
}

void destroyBaseActorRenderContext(void* context) {
    using Fn = void (*)(void*);
    const Fn fn = resolveFunction<Fn>(mem::SignatureId::BaseActorRenderContextDtor);
    if (context && fn) fn(context);
}

std::size_t containerSize(void* container) {
    if (!container) return 0;
    auto* bytes = reinterpret_cast<std::byte*>(container);
    const auto begin = *reinterpret_cast<std::uintptr_t*>(bytes + FillingContainerItemsOffset);
    const auto end = *reinterpret_cast<std::uintptr_t*>(bytes + FillingContainerItemsOffset + sizeof(void*));
    if (!begin || end < begin) return 0;
    const auto span = end - begin;
    if (span % ItemStackSize != 0) return 0;
    const auto count = span / ItemStackSize;
    return count <= MaxContainerSlots ? count : 0;
}

void* containerStack(void* container, std::size_t slot) {
    if (!container) return nullptr;
    auto* bytes = reinterpret_cast<std::byte*>(container);
    const auto begin = *reinterpret_cast<std::uintptr_t*>(bytes + FillingContainerItemsOffset);
    const auto end = *reinterpret_cast<std::uintptr_t*>(bytes + FillingContainerItemsOffset + sizeof(void*));
    if (!begin || end < begin) return nullptr;
    const auto span = end - begin;
    if (span % ItemStackSize != 0) return nullptr;
    const auto count = span / ItemStackSize;
    if (slot >= count || count > MaxContainerSlots) return nullptr;
    return reinterpret_cast<void*>(begin + slot * ItemStackSize);
}

int getStackDamage(void* stack) {
    if (!stack || !nbtTreeFind) return 0;

    auto* stackBytes = reinterpret_cast<std::byte*>(stack);
    void* compound = *reinterpret_cast<void**>(
        stackBytes + armor_durability_status::sdk::offsets::ShulkerPreview::ItemStackBaseUserData);
    if (!compound) return 0;

    NbtTreeKey key{"Damage", 6};
    auto* compoundBytes = reinterpret_cast<std::byte*>(compound);
    void* treeRoot = compoundBytes + armor_durability_status::sdk::offsets::ShulkerPreview::CompoundTagTreeRoot;
    void* treeEnd = compoundBytes + armor_durability_status::sdk::offsets::ShulkerPreview::CompoundTagTreeEnd;
    void* node = nbtTreeFind(treeRoot, &key);
    if (!node || node == treeEnd) return 0;

    auto* nodeBytes = reinterpret_cast<std::byte*>(node);
    const auto type = *reinterpret_cast<const std::uint32_t*>(
        nodeBytes + armor_durability_status::sdk::offsets::ShulkerPreview::NbtNodeType);
    // TAG_Short = 2, TAG_Int = 3 (Damage can be either depending on version/stack)
    if (type != 2 && type != 3) return 0;

    if (type == 2) {
        const auto damage = *reinterpret_cast<const std::int16_t*>(
            nodeBytes + armor_durability_status::sdk::offsets::ShulkerPreview::NbtNodeNumericValue);
        return std::max(0, static_cast<int>(damage));
    }
    const auto damage = *reinterpret_cast<const std::int32_t*>(
        nodeBytes + armor_durability_status::sdk::offsets::ShulkerPreview::NbtNodeNumericValue);
    return std::max(0, static_cast<int>(damage));
}

// True when the stack carries an "ench" tag (used to draw the enchant glint).
bool isStackEnchanted(void* stack) {
    if (!stack || !nbtTreeFind) return false;
    auto* stackBytes = reinterpret_cast<std::byte*>(stack);
    void* compound = *reinterpret_cast<void**>(
        stackBytes + armor_durability_status::sdk::offsets::ShulkerPreview::ItemStackBaseUserData);
    if (!compound) return false;
    NbtTreeKey key{"ench", 4};
    auto* compoundBytes = reinterpret_cast<std::byte*>(compound);
    void* treeRoot = compoundBytes + armor_durability_status::sdk::offsets::ShulkerPreview::CompoundTagTreeRoot;
    void* treeEnd = compoundBytes + armor_durability_status::sdk::offsets::ShulkerPreview::CompoundTagTreeEnd;
    void* node = nbtTreeFind(treeRoot, &key);
    return node && node != treeEnd;
}

// Number of items in the stack (0 if the stack is not valid).
int getStackCount(void* stack) {
    if (!stack) return 0;
    auto* base = reinterpret_cast<std::byte*>(stack);
    if (!*reinterpret_cast<std::uint8_t*>(base + armor_durability_status::sdk::offsets::Inventory::ItemStackValid)) return 0;
    return *reinterpret_cast<std::uint8_t*>(base + armor_durability_status::sdk::offsets::Inventory::ItemStackCount);
}

ActorEquipmentComponent* getEquipment(void* player) {
    if (!player) return nullptr;
    auto* context = reinterpret_cast<EntityContext*>(
        reinterpret_cast<std::uintptr_t>(player) + armor_durability_status::sdk::offsets::Actor::mEntityContext);
    return context->tryGetComponent<ActorEquipmentComponent>();
}

std::array<void*, SlotCount> getHudStacks(void* player) {
    std::array<void*, SlotCount> stacks{};
    ActorEquipmentComponent* equipment = getEquipment(player);
    if (!equipment) return stacks;
    void* armor = equipment->armorContainer;
    void* hand = equipment->hand;
    if (containerSize(armor) >= 4) {
        stacks[0] = containerStack(armor, 0);
        stacks[1] = containerStack(armor, 1);
        stacks[2] = containerStack(armor, 2);
        stacks[3] = containerStack(armor, 3);
    }
    // Hand container is [mainhand, offhand] on current Bedrock builds → offhand = slot 1.
    // Main hand always comes from the player carried-item accessor (authoritative).
    if (containerSize(hand) >= 2) stacks[4] = containerStack(hand, 1);
    stacks[5] = getCarriedItem(player);
    return stacks;
}

// Fallback path: MinecraftUIRenderContext::finish runs for every screen. It is only used
// when the HudCameraRenderer vtable hook cannot be installed, so the HUD is not invisible.
void renderPass(void* context, void*) {
    if (!context || !armor_durability_status::launcher::isHudScreenOpen()) return;
    void* client = *reinterpret_cast<void**>(reinterpret_cast<std::byte*>(context) +
        armor_durability_status::sdk::offsets::ShulkerPreview::MinecraftUIRenderContextClient);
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

// HudCameraRenderer::render only runs for hud_screen, so drawing here keeps the HUD out of
// the inventory, pause menu, chat and other screens (same as the old version).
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

}

ArmorHudModule::ArmorHudModule(Group group)
    : Module(group == Group::Hands ? "Hands" : "Armor",
             group == Group::Hands
                 ? "Displays the offhand and main-hand items with their remaining durability."
                 : "Displays armor pieces with their remaining durability."),
      m_group(group) {
    // Armor keeps the id it had when it was called ArmorHUD so existing menu/HUD state still lines up.
    if (group == Group::Armor) moduleId = "armor_durability_status.ArmorHUD";
    // Default alignment: armor on the right of the hotbar, hands on the left, so they don't overlap.
    m_alignHotbar = group == Group::Hands ? 1 : 2;
    std::lock_guard lock(moduleInstancesMutex);
    moduleInstances.push_back(this);
}

ArmorHudModule::~ArmorHudModule() {
    bool last = false;
    {
        std::lock_guard lock(moduleInstancesMutex);
        moduleInstances.erase(std::remove(moduleInstances.begin(), moduleInstances.end(), this), moduleInstances.end());
        last = moduleInstances.empty();
    }
    if (last && hudRendererHook) {
        armor_durability_status::hooks::remove(hudRendererHook);
        hudRendererHook = nullptr;
        hudCameraRendererOriginal = nullptr;
    }
}

void ArmorHudModule::onInit() {
    ensureMinecraftFont();
    baseActorRenderContextCtor = reinterpret_cast<BaseActorRenderContextCtorFn>(
        armor_durability_status::memory::resolve(armor_durability_status::memory::SignatureId::BaseActorRenderContextCtor));
    nbtTreeFind = reinterpret_cast<NbtTreeFindFn>(
        armor_durability_status::memory::resolve(armor_durability_status::memory::SignatureId::NbtTreeFind));
    itemStackBaseGetRawNameId = reinterpret_cast<ItemStackBaseGetRawNameIdFn>(
        armor_durability_status::memory::resolve(armor_durability_status::memory::SignatureId::ItemStackBaseGetRawNameId));
    itemRendererRenderGuiItemNew = reinterpret_cast<ItemRendererRenderGuiItemNewFn>(
        armor_durability_status::memory::resolve(armor_durability_status::memory::SignatureId::ItemRendererRenderGuiItemNew));

    const std::uintptr_t hudRenderer = pl::memory::resolveVtableFunction(
        "17HudCameraRenderer",
        armor_durability_status::sdk::offsets::VTable::HudCameraRendererRender,
        MinecraftLibrary);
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

void ArmorHudModule::onMenuRegistered() {
    using namespace pl::modmenu;
    ConfigSchemaBuilder schema;
    schema.defaultCategory("config")
        .category("config", "Config", "Layout, hotbar alignment and remaining durability")
        .category("editor", "HUD Editor", "Placement and snapping while editing the HUD");

    auto node = [](std::string key, std::string title, std::string category, ConfigControlTypeV2 type) {
        ConfigNodeV2 value;
        value.id = key;
        value.key = std::move(key);
        value.title = std::move(title);
        value.category = std::move(category);
        value.type = type;
        return value;
    };
    auto section = [&](const char* id, const char* title, const char* category) {
        auto value = node(id, title, category, ConfigControlTypeV2::Section);
        value.key.clear();
        schema.node(std::move(value));
    };
    auto slider = [&](const char* key, std::string title, const char* category,
                      const char* sectionId, const char* min, const char* max,
                      const char* enabledKey = nullptr) {
        auto value = node(key, std::move(title), category, ConfigControlTypeV2::SliderFloat);
        value.section = sectionId;
        value.minValue = min;
        value.maxValue = max;
        value.step = "1";
        value.unit = " px";
        if (enabledKey) value.visibleWhen = {{enabledKey, ConfigConditionOpV2::Truthy, {}}};
        schema.node(std::move(value));
    };

    const bool hands = m_group == Group::Hands;

    section("group_layout", "Group Layout", "config");
    {
        auto orient = node("m_orientation", "Orientation", "config", ConfigControlTypeV2::Choice);
        orient.section = "group_layout";
        orient.choiceStyle = ConfigChoiceStyleV2::Chips;
        orient.options.push_back({"0", "Vertical", {}, "0"});
        orient.options.push_back({"1", "Horizontal", {}, "1"});
        orient.defaultValue = "0";
        schema.node(std::move(orient));
    }
    slider("m_spacing", "Spacing", "config", "group_layout", "0", "28");
    {
        auto rev = node("m_reversed", "Reversed Order", "config", ConfigControlTypeV2::Toggle);
        rev.section = "group_layout";
        rev.defaultValue = "false";
        schema.node(std::move(rev));
    }
    {
        auto col = node("m_collapseEmpty", "Collapse Empty Slots", "config", ConfigControlTypeV2::Toggle);
        col.section = "group_layout";
        col.defaultValue = "false";
        schema.node(std::move(col));
    }
    {
        auto align = node("m_alignHotbar", "Align With Hotbar", "config", ConfigControlTypeV2::Choice);
        align.section = "group_layout";
        align.description = "Places the HUD on the hotbar's row, 20 px to its left or right. Off uses the HUD Editor position.";
        align.choiceStyle = ConfigChoiceStyleV2::Segmented;
        align.options = {{"0", "Off"}, {"1", "Left"}, {"2", "Right"}};
        align.defaultValue = hands ? "1" : "2";
        schema.node(std::move(align));
    }
    {
        auto hotbarBackground = node("m_hotbarBackground", "Hotbar Background", "config", ConfigControlTypeV2::Toggle);
        hotbarBackground.section = "group_layout";
        hotbarBackground.defaultValue = "true";
        schema.node(std::move(hotbarBackground));
    }

    // Hands only: choose which hand slots are shown (Offhand / Main Hand).
    if (hands) {
        section("hand_slots", "Hands Displayed", "config");
        auto showSlots = node("hand_slots_group", "Hands Displayed", "config", ConfigControlTypeV2::ToggleGroup);
        showSlots.key.clear();
        showSlots.section = "hand_slots";
        showSlots.description = "Only the toggled hand slots are drawn. Turn one off to hide it completely.";
        showSlots.choiceStyle = ConfigChoiceStyleV2::Chips;
        showSlots.options = {
            {"m_offhandDurability", "Offhand", {}, "m_offhandDurability"},
            {"m_mainhandDurability", "Main Hand", {}, "m_mainhandDurability"}
        };
        schema.node(std::move(showSlots));
    }

    section("remaining_durability", "Remaining Durability", "config");
    {
        auto text = node("m_durabilityText", "Durability Text", "config", ConfigControlTypeV2::Choice);
        text.section = "remaining_durability";
        text.choiceStyle = ConfigChoiceStyleV2::Segmented;
        text.options = {{"0", "Off"}, {"1", "On"}};
        text.defaultValue = "1";
        schema.node(std::move(text));
    }
    {
        auto colored = node("m_coloredDurabilityText", "Coloured Durability Text", "config", ConfigControlTypeV2::Toggle);
        colored.section = "remaining_durability";
        colored.description = "Colours the number from green to red as the item wears down.";
        colored.defaultValue = "false";
        schema.node(std::move(colored));
    }

    auto help = node("editor_help", "Move Items In The HUD Editor", "editor", ConfigControlTypeV2::Info);
    help.key.clear();
    help.description = "Open the HUD Editor to drag the group. Dragging only applies while Align With Hotbar is Off.";
    schema.node(std::move(help));
    section("snapping", "Snapping", "editor");
    auto snapping = node("snap_targets", "Snap To", "editor", ConfigControlTypeV2::ToggleGroup);
    snapping.key.clear();
    snapping.section = "snapping";
    snapping.choiceStyle = ConfigChoiceStyleV2::Chips;
    snapping.options = {
        {"grid", "Grid", {}, "m_snapToGrid"},
        {"items", "Other Items", {}, "m_snapToElements"},
        {"center", "Screen Center", {}, "m_snapToScreenCenter"}
    };
    schema.node(std::move(snapping));
    slider("m_gridSize", "Grid Size", "editor", "snapping", "1", "100", "m_snapToGrid");
    slider("m_gridGap", "Gap Between Items", "editor", "snapping", "0", "100", "m_snapToElements");
    slider("m_snapThreshold", "Snap Distance", "editor", "snapping", "1", "100");

    pl::modmenu::setConfigSchemaJson(moduleId, schema.toJson());
}

void ArmorHudModule::onDisable() {
    if (m_group == Group::Hands) handsStripWidth.store(0.0f, std::memory_order_release);
    clearRuntime();
    pl::modmenu::submitDrawCommands(moduleId, std::span<const pl::modmenu::DrawCommand>{});
    pl::modmenu::submitHudEditorElements(moduleId, std::span<const pl::modmenu::HudEditorElement>{});
}


void ArmorHudModule::applyGroupLayout(ConfigSnapshot& config, const std::array<bool, 6>& hasItem) {
    std::array<std::size_t, SlotCount> order{};
    for (std::size_t i = 0; i < SlotCount; ++i) order[i] = i;
    if (config.reversed) {
        for (std::size_t i = 0; i < SlotCount / 2; ++i) std::swap(order[i], order[SlotCount - 1 - i]);
    }

    const bool vertical = config.orientation == 0;

    for (std::size_t i = 0; i < SlotCount; ++i) {
        config.slots[i].x = -10000.0f;
        config.slots[i].y = -10000.0f;
        if (config.uniformSize > 0.0f) config.slots[i].size = config.uniformSize;
    }

    // Measure the whole strip so it can be aligned to the hotbar.
    float totalW = 0.0f;
    float totalH = 0.0f;
    std::size_t tiles = 0;
    for (std::size_t i = 0; i < SlotCount; ++i) {
        const auto& slot = config.slots[i];
        if (!slot.enabled) continue;
        if (config.collapseEmpty && !hasItem[i]) continue;
        if (slot.size <= 0.0f) continue;
        const float cellW = slot.size * HotbarCellWidth / VanillaItemSize;
        const float cellH = slot.size * HotbarCellHeight / VanillaItemSize;
        const float gap = tiles > 0 ? config.spacing : 0.0f;
        if (vertical) {
            totalW = std::max(totalW, cellW);
            totalH += cellH + gap;
        } else {
            totalW += cellW + gap;
            totalH = std::max(totalH, cellH);
        }
        ++tiles;
    }

    if (config.hands) {
        handsStripWidth.store(tiles > 0 ? totalW : 0.0f, std::memory_order_release);
        handsStripAlign.store(config.alignHotbar, std::memory_order_release);
    }

    // Align With Hotbar (0 = off, 1 = left, 2 = right).
    // The strip sits on the hotbar's row, 20 px outside its left or right edge. The edge facing the
    // hotbar stays fixed, so with collapsed slots a left strip fills in from the right (next to the
    // hotbar) and a right strip fills in from the left (also next to the hotbar).
    // Horizontal strip: vertically centered on the hotbar. Vertical strip: bottom-aligned with it.
    const float guiScale = hudGuiScale.load(std::memory_order_acquire);
    const float sideGap = AnchorSideGapGui * guiScale;
    if (config.alignHotbar != 0 && guiScale > 0.0f && tiles > 0) {
        const pl::modmenu::HudSurfaceSize surface = pl::modmenu::getHudSurfaceSize();
        if (surface.width > 0.0f && surface.height > 0.0f) {
            const float hotbarLeft = (surface.width - AnchorHotbarWidth * guiScale) * 0.5f;
            const float hotbarRight = hotbarLeft + AnchorHotbarWidth * guiScale;
            const float hotbarHeight = HotbarCellHeight * guiScale;
            const float hotbarBottom = surface.height - AnchorHotbarBottomMargin * guiScale;
            const float hotbarTop = hotbarBottom - hotbarHeight;

            // Armor sits outside Hands when both are aligned to the same side of the hotbar.
            float stackOffset = 0.0f;
            if (!config.hands) {
                const float handsWidth = handsStripWidth.load(std::memory_order_acquire);
                if (handsWidth > 0.0f && handsStripAlign.load(std::memory_order_acquire) == config.alignHotbar) {
                    stackOffset = handsWidth + sideGap;
                }
            }

            const bool alignLeft = config.alignHotbar == 1;
            config.groupX = alignLeft ? hotbarLeft - sideGap - stackOffset - totalW
                                      : hotbarRight + sideGap + stackOffset;
            config.groupY = vertical ? hotbarBottom - totalH
                                     : hotbarTop + (hotbarHeight - totalH) * 0.5f;

            config.groupX = std::clamp(config.groupX, 0.0f, std::max(0.0f, surface.width - totalW));
            config.groupY = std::max(0.0f, config.groupY);
        }
    }

    // groupX/Y = top-left of the strip (matches the single HUD editor box).
    // Item icons sit inset inside each cell, same as hotbar item padding.
    float cursorX = config.groupX;
    float cursorY = config.groupY;
    bool started = false;

    for (std::size_t oi = 0; oi < SlotCount; ++oi) {
        const std::size_t i = order[oi];
        auto& slot = config.slots[i];
        if (!slot.enabled) continue;
        if (config.collapseEmpty && !hasItem[i]) continue;
        if (slot.size <= 0.0f) continue;

        // Same footprint whether or not the hotbar background is drawn,
        // so toggling it only hides the art and never changes size/spacing.
        const float cellW = slot.size * HotbarCellWidth / VanillaItemSize;
        const float cellH = slot.size * HotbarCellHeight / VanillaItemSize;
        const float insetX = slot.size * HotbarItemInsetX / VanillaItemSize;
        const float insetY = slot.size * HotbarItemInsetY / VanillaItemSize;

        // First tile: cursor is strip origin; item is inset inside the cell
        slot.x = cursorX + insetX;
        slot.y = cursorY + insetY;
        started = true;

        if (vertical) cursorY += cellH + config.spacing;
        else cursorX += cellW + config.spacing;
    }
    (void)started;
}

ArmorHudModule::ConfigSnapshot ArmorHudModule::snapshotConfig() const {
    std::lock_guard lock(m_configMutex);
    const bool armor = m_group == Group::Armor;
    const float guiScale = currentGuiScale();
    const float slotSize = SlotSizeGui * guiScale;

    ConfigSnapshot snapshot{};
    // enabled  = whether the slot is drawn for this module
    // durability = always true; the global Durability Text toggle controls the number
    // Hands: m_offhandDurability / m_mainhandDurability gate visibility of each hand slot
    snapshot.slots = std::array<SlotConfig, SlotCount>{
        SlotConfig{armor, true, hudHelmetPosX, hudHelmetPosY, slotSize},
        SlotConfig{armor, true, hudChestplatePosX, hudChestplatePosY, slotSize},
        SlotConfig{armor, true, hudLeggingsPosX, hudLeggingsPosY, slotSize},
        SlotConfig{armor, true, hudBootsPosX, hudBootsPosY, slotSize},
        SlotConfig{!armor && m_offhandDurability, true, hudOffhandPosX, hudOffhandPosY, slotSize},
        SlotConfig{!armor && m_mainhandDurability, true, hudMainhandPosX, hudMainhandPosY, slotSize}
    };
    snapshot.hotbarBackground = m_hotbarBackground;
    // Only the remaining durability number is shown.
    snapshot.showDamage = false;
    snapshot.showRemaining = true;
    snapshot.showMaxDurability = false;
    snapshot.showPercentage = false;
    snapshot.durabilityTextSize = DurabilityTextSizeGui * guiScale;
    // Horizontal -> above. Vertical -> right when aligned right of the hotbar, otherwise left.
    // (0 = right, 1 = left, 2 = below, 3 = above)
    snapshot.durabilityTextPosition = m_orientation == 1 ? 3 : (m_alignHotbar == 2 ? 0 : 1);
    snapshot.durabilityTextGap = DurabilityTextGapGui * guiScale;
    snapshot.textColor = 0xFFFFFFFFu;
    snapshot.gridSize = m_gridSize;
    snapshot.gridGap = m_gridGap;
    snapshot.snapThreshold = m_snapThreshold;
    snapshot.snapFlags =
        (m_snapToGrid ? pl::modmenu::HudSnapGrid : pl::modmenu::HudSnapNone) |
        (m_snapToElements ? pl::modmenu::HudSnapElements : pl::modmenu::HudSnapNone) |
        (m_snapToScreenCenter ? pl::modmenu::HudSnapScreenCenter : pl::modmenu::HudSnapNone);
    snapshot.groupX = armor ? hudHelmetPosX : hudOffhandPosX;
    snapshot.groupY = armor ? hudHelmetPosY : hudOffhandPosY;
    snapshot.orientation = m_orientation;
    snapshot.spacing = m_spacing;
    snapshot.reversed = m_reversed;
    snapshot.collapseEmpty = m_collapseEmpty;
    snapshot.uniformSize = slotSize;
    snapshot.alignHotbar = m_alignHotbar;
    snapshot.hands = !armor;
    snapshot.durabilityText = m_durabilityText != 0;
    snapshot.coloredDurabilityText = m_coloredDurabilityText;
    return snapshot;
}

void ArmorHudModule::clearRuntime() {
    for (auto& slot : m_runtime) {
        slot.hasItem.store(false, std::memory_order_release);
        slot.damage.store(0, std::memory_order_release);
        slot.maxDamage.store(0, std::memory_order_release);
        slot.count.store(0, std::memory_order_release);
    }
}

void ArmorHudModule::submitEditorElements(const ConfigSnapshot& config, const std::array<bool, 6>& hasItem) {
    // One move box for the whole armor HUD strip (not per-slot).
    // Size matches the drawn strip: slot height × full width, grows with spacing.
    std::array<std::size_t, SlotCount> order{};
    for (std::size_t i = 0; i < SlotCount; ++i) order[i] = i;
    if (config.reversed) {
        for (std::size_t i = 0; i < SlotCount / 2; ++i) std::swap(order[i], order[SlotCount - 1 - i]);
    }

    std::size_t tileCount = 0;
    float tileSize = config.uniformSize > 0.0f ? config.uniformSize : 48.0f;
    for (std::size_t oi = 0; oi < SlotCount; ++oi) {
        const std::size_t i = order[oi];
        const SlotConfig& slot = config.slots[i];
        if (!slot.enabled) continue;
        if (config.collapseEmpty && !hasItem[i]) continue;
        if (slot.size <= 0.0f) continue;
        if (tileCount == 0 && config.uniformSize <= 0.0f) tileSize = slot.size;
        ++tileCount;
    }

    std::vector<pl::modmenu::HudEditorElement> elements;
    if (tileCount == 0) {
        pl::modmenu::submitHudEditorElements(moduleId, elements);
        return;
    }

    const float cellW = tileSize * HotbarCellWidth / VanillaItemSize;
    const float cellH = tileSize * HotbarCellHeight / VanillaItemSize;
    const bool vertical = config.orientation == 0;
    const float totalW = vertical
        ? cellW
        : (static_cast<float>(tileCount) * cellW + static_cast<float>(tileCount - 1) * config.spacing);
    const float totalH = vertical
        ? (static_cast<float>(tileCount) * cellH + static_cast<float>(tileCount - 1) * config.spacing)
        : cellH;

    pl::modmenu::HudEditorElement element;
    const bool armorGroup = m_group == Group::Armor;
    element.elementId = armorGroup ? "armor_durability_status.armorhud.group" : "armor_durability_status.hands.group";
    element.displayName = armorGroup ? "Armor HUD" : "Hands HUD";
    // Group position is stored on the first slot's keys (helmet for Armor, offhand for Hands).
    element.positionKeyX = armorGroup ? "hudHelmetPosX" : "hudOffhandPosX";
    element.positionKeyY = armorGroup ? "hudHelmetPosY" : "hudOffhandPosY";
    element.x = config.groupX;
    element.y = config.groupY;
    element.width = std::max(1.0f, totalW);
    element.height = std::max(1.0f, totalH);
    element.gridSize = config.gridSize;
    element.snapThreshold = config.snapThreshold;
    element.gridGap = config.gridGap;
    element.snapFlags = config.snapFlags;
    elements.push_back(std::move(element));
    pl::modmenu::submitHudEditorElements(moduleId, elements);
}

void ArmorHudModule::renderNative(void* context, void* client) {
    if (!context || !client || !baseActorRenderContextCtor || !itemRendererRenderGuiItemNew) {
        clearRuntime();
        return;
    }

    void* localPlayer = getLocalPlayer(client);
    if (!localPlayer) {
        clearRuntime();
        return;
    }

    ConfigSnapshot config = snapshotConfig();
    const auto stacks = getHudStacks(localPlayer);
    std::array<bool, SlotCount> hasItems{};
    for (std::size_t i = 0; i < SlotCount; ++i) hasItems[i] = getStackItem(stacks[i]) != nullptr;
    const pl::modmenu::HudSurfaceSize surface = pl::modmenu::getHudSurfaceSize();
    const RectangleArea full = getFullClippingRectangle(context);
    const bool canRender = surface.width > 0.0f && surface.height > 0.0f && validRectangle(full);
    if (canRender) {
        const float scale = surface.width / (full.x1 - full.x0);
        if (std::isfinite(scale) && scale > 0.0f) hudGuiScale.store(scale, std::memory_order_release);
    }
    applyGroupLayout(config, hasItems);

    alignas(16) std::byte baseActorRenderContext[armor_durability_status::sdk::offsets::ShulkerPreview::BaseActorRenderContextStorageSize]{};
    void* itemRenderer = nullptr;
    void* screenContext = nullptr;
    if (canRender) {
        screenContext = *reinterpret_cast<void**>(reinterpret_cast<std::byte*>(context) + armor_durability_status::sdk::offsets::ShulkerPreview::MinecraftUIRenderContextScreenContext);
        void* game = getMinecraftGame(client);
        if (screenContext && game) {
            baseActorRenderContextCtor(baseActorRenderContext, screenContext, client, game);
            itemRenderer = *reinterpret_cast<void**>(baseActorRenderContext + armor_durability_status::sdk::offsets::ShulkerPreview::BaseActorRenderContextItemRenderer);
        }
    }
    ScopedShaderColor shaderColor(screenContext);

    const float uiWidth = full.x1 - full.x0;
    const float uiHeight = full.y1 - full.y0;
    bool renderedAny = false;

    if (config.hotbarBackground && canRender) {
        // Position-based tiles (NOT armor-piece-based):
        //   leftmost/topmost visible tile → hotbar_0
        //   next → hotbar_1, then hotbar_2, then hotbar_3 for the rest.
        // When collapse/reorder shifts pieces, art stays tied to strip index.
        std::array<std::size_t, SlotCount> order{};
        for (std::size_t i = 0; i < SlotCount; ++i) order[i] = i;
        if (config.reversed) {
            for (std::size_t i = 0; i < SlotCount / 2; ++i) std::swap(order[i], order[SlotCount - 1 - i]);
        }

        struct BgRect {
            float x;
            float y;
            float w;
            float h;
        };
        std::array<BgRect, SlotCount> rects{};
        std::size_t tileCount = 0;

        // Pass 1: collect visible tile rects in strip order only
        for (std::size_t oi = 0; oi < SlotCount; ++oi) {
            const std::size_t i = order[oi];
            const SlotConfig& slot = config.slots[i];
            if (!slot.enabled || slot.size <= 0.0f) continue;
            // Empty slots keep their tile unless empty slots are collapsed
            if (!getStackItem(stacks[i]) && config.collapseEmpty) continue;
            if (slot.x < -1000.0f || slot.y < -1000.0f) continue;

            const float x = full.x0 + slot.x * uiWidth / surface.width;
            const float y = full.y0 + slot.y * uiHeight / surface.height;
            const float width = slot.size * uiWidth / surface.width;
            const float height = slot.size * uiHeight / surface.height;
            const float iconSize = std::max(1.0f, std::min(width, height));
            const float backgroundWidth = iconSize * HotbarCellWidth / VanillaItemSize;
            const float backgroundHeight = iconSize * HotbarCellHeight / VanillaItemSize;
            const float backgroundX = x - iconSize * HotbarItemInsetX / VanillaItemSize;
            const float backgroundY = y - iconSize * HotbarItemInsetY / VanillaItemSize;
            if (!std::isfinite(backgroundX) || !std::isfinite(backgroundY) ||
                !std::isfinite(backgroundWidth) || !std::isfinite(backgroundHeight)) continue;

            rects[tileCount] = BgRect{backgroundX, backgroundY, backgroundWidth, backgroundHeight};
            ++tileCount;
        }

        // Pass 2: one tile → one path → draw → flush (no shared TexturePtr array)
        for (std::size_t tile = 0; tile < tileCount; ++tile) {
            const char* path = "textures/ui/hotbar_3";
            if (tile == 0) path = "textures/ui/hotbar_0";
            else if (tile == 1) path = "textures/ui/hotbar_1";
            else if (tile == 2) path = "textures/ui/hotbar_2";

            ResourceLocation location(path);
            TexturePtr tex = getTexture(context, location);
            if (!tex.clientTexture) {
                ResourceLocation fallback(HotbarTexturePath);
                tex = getTexture(context, fallback);
            }
            if (!tex.clientTexture) continue;

            const BgRect& rect = rects[tile];
            // Copy out ClientTexture before any further getTexture calls
            ClientTexture clientTex = tex.getClientTexture();
            drawImage(context, clientTex, {rect.x, rect.y}, {rect.w, rect.h});
            flushImages(context, HotbarSlotAlpha);
        }

        // Caps only with hotbar background on. Left=start, right=end.
        // spacing > 0: each slot; spacing == 0: whole strip ends only.
        TexturePtr startCapTexture = getTexture(context, ResourceLocation(HotbarStartCapPath));
        TexturePtr endCapTexture = getTexture(context, ResourceLocation(HotbarEndCapPath));
        if (tileCount > 0 && (startCapTexture.clientTexture || endCapTexture.clientTexture)) {
            const bool capsPerSlot = config.spacing > 0.0f;
            bool drewCap = false;
            // Vanilla: cell 20x22, cap 1x22 -> cap width scales with cell height
            auto capWidth = [](float cellH) { return std::max(1.0f, cellH * (1.0f / HotbarCellHeight)); };

            if (capsPerSlot) {
                for (std::size_t t = 0; t < tileCount; ++t) {
                    const BgRect& rect = rects[t];
                    const float w = capWidth(rect.h);
                    if (startCapTexture.clientTexture) {
                        drawImage(context, startCapTexture.getClientTexture(), {rect.x - w, rect.y}, {w, rect.h});
                        drewCap = true;
                    }
                    if (endCapTexture.clientTexture) {
                        drawImage(context, endCapTexture.getClientTexture(), {rect.x + rect.w, rect.y}, {w, rect.h});
                        drewCap = true;
                    }
                }
            } else {
                const BgRect& first = rects[0];
                const BgRect& last = rects[tileCount - 1];
                const float w0 = capWidth(first.h);
                const float w1 = capWidth(last.h);
                if (startCapTexture.clientTexture) {
                    drawImage(context, startCapTexture.getClientTexture(), {first.x - w0, first.y}, {w0, first.h});
                    drewCap = true;
                }
                if (endCapTexture.clientTexture) {
                    drawImage(context, endCapTexture.getClientTexture(), {last.x + last.w, last.y}, {w1, last.h});
                    drewCap = true;
                }
            }
            if (drewCap) flushImages(context, HotbarCapAlpha);
        }
    }

    // Empty armor slot icons: drawn above the hotbar tile and behind the item,
    // only while empty slots stay in the layout (collapse off).
    if (canRender && !config.collapseEmpty) {
        bool anyEmptyArmorSlot = false;
        for (std::size_t i = 0; i < ArmorSlotOverlayFrames; ++i) {
            if (config.slots[i].enabled && !getStackItem(stacks[i])) anyEmptyArmorSlot = true;
        }
        if (anyEmptyArmorSlot) {
            TexturePtr overlayTexture = getTexture(context, ResourceLocation(ArmorSlotOverlayPath));
            if (overlayTexture.clientTexture) {
                const ClientTexture overlayClientTexture = overlayTexture.getClientTexture();
                constexpr float frameWidth = 1.0f / static_cast<float>(ArmorSlotOverlayFrames);
                for (std::size_t i = 0; i < ArmorSlotOverlayFrames; ++i) {
                    const SlotConfig& slot = config.slots[i];
                    if (!slot.enabled || slot.size <= 0.0f || getStackItem(stacks[i])) continue;
                    if (slot.x < -1000.0f || slot.y < -1000.0f) continue;

                    const float x = full.x0 + slot.x * uiWidth / surface.width;
                    const float y = full.y0 + slot.y * uiHeight / surface.height;
                    const float width = slot.size * uiWidth / surface.width;
                    const float height = slot.size * uiHeight / surface.height;
                    const float iconSize = std::max(1.0f, std::min(width, height));
                    if (!std::isfinite(x) || !std::isfinite(y) || !std::isfinite(iconSize)) continue;

                    drawImage(context, overlayClientTexture, {x, y}, {iconSize, iconSize},
                              {static_cast<float>(i) * frameWidth, 0.0f}, {frameWidth, 1.0f});
                }
                flushImages(context);
            }
        }
    }

    if (itemRenderer && canRender && itemStackBaseGetRawNameId) {
        bool renderedTexturePass = false;
        setHudOpacity(context, 90.0f);
        for (std::size_t i = 0; i < SlotCount; ++i) {
            const SlotConfig& slot = config.slots[i];
            void* stack = stacks[i];
            void* item = getStackItem(stack);
            if (!slot.enabled || !item || slot.size <= 0.0f || !needsTextureOpacityPass(stack)) continue;

            const float x = full.x0 + slot.x * uiWidth / surface.width;
            const float y = full.y0 + slot.y * uiHeight / surface.height;
            const float width = slot.size * uiWidth / surface.width;
            const float height = slot.size * uiHeight / surface.height;
            const float iconSize = std::max(1.0f, std::min(width, height));
            if (!std::isfinite(x) || !std::isfinite(y) || !std::isfinite(iconSize)) continue;

            const unsigned int animationFrame = getItemAnimationFrame(item, localPlayer, stack);
            itemRendererRenderGuiItemNew(
                itemRenderer,
                baseActorRenderContext,
                stack,
                animationFrame,
                0,
                0,
                x,
                y,
                1.0f,
                20.0f,
                iconSize / VanillaItemSize);
            renderedTexturePass = true;
        }
        if (renderedTexturePass) flushImages(context);
        setHudOpacity(context, 1.0f);
    }

    for (std::size_t i = 0; i < SlotCount; ++i) {
        void* stack = stacks[i];
        void* item = getStackItem(stack);
        const bool hasItem = item != nullptr;
        int damage = 0;
        int maxDamage = 0;
        if (hasItem) {
            damage = std::max(0, getStackDamage(stack));
            maxDamage = std::max(0, static_cast<int>(getMaxDamage(stack)));
        }
        m_runtime[i].hasItem.store(hasItem, std::memory_order_release);
        m_runtime[i].damage.store(damage, std::memory_order_release);
        m_runtime[i].maxDamage.store(maxDamage, std::memory_order_release);
        m_runtime[i].count.store(hasItem ? getStackCount(stack) : 0, std::memory_order_release);

        const SlotConfig& slot = config.slots[i];
        if (!slot.enabled || !hasItem || !itemRenderer || !canRender || slot.size <= 0.0f) continue;

        const float x = full.x0 + slot.x * uiWidth / surface.width;
        const float y = full.y0 + slot.y * uiHeight / surface.height;
        const float width = slot.size * uiWidth / surface.width;
        const float height = slot.size * uiHeight / surface.height;
        const float iconSize = std::max(1.0f, std::min(width, height));
        if (!std::isfinite(x) || !std::isfinite(y) || !std::isfinite(iconSize)) continue;

        const unsigned int animationFrame = getItemAnimationFrame(item, localPlayer, stack);
        // Pass 1: the item itself, drawn normally (this always worked).
        itemRendererRenderGuiItemNew(
            itemRenderer,
            baseActorRenderContext,
            stack,
            animationFrame,
            0,
            0,
            x,
            y,
            1.0f,
            1.0f,
            iconSize / VanillaItemSize);
        // Pass 2: enchant glint. The enchanted version of the call only draws the glint layer, so
        // (like the game's own item helper) the item is drawn plain first, then again with the glint
        // flag and exactly the same position, opacity and scale so the glint lines up 1:1.
        if (isStackEnchanted(stack)) {
            itemRendererRenderGuiItemNew(
                itemRenderer,
                baseActorRenderContext,
                stack,
                animationFrame,
                1,
                0,
                x,
                y,
                1.0f,
                1.0f,
                iconSize / VanillaItemSize);
        }
        renderedAny = true;
    }

    // Finish all item / glint drawing first so nothing else can be drawn over the bars afterwards.
    if (itemRenderer) destroyBaseActorRenderContext(baseActorRenderContext);
    if (renderedAny) flushImages(context);

    // Durability bars (no textures), matches durability_bar_atlas.png.
    // Drawn LAST so they sit on the very top layer, above the items and the enchant glint.
    // 16x16 frame, 13x2 black track at (2,13), colored fill = top row, N px wide (N = 0..13).
    // N comes from the percentage of durability remaining. Hidden at full durability (vanilla).
    if (canRender) {
        bool drewBar = false;
        for (std::size_t i = 0; i < SlotCount; ++i) {
            const SlotConfig& slot = config.slots[i];
            if (!slot.enabled || slot.size <= 0.0f) continue;
            if (slot.x < -1000.0f || slot.y < -1000.0f) continue;

            void* stack = stacks[i];
            void* item = getStackItem(stack);
            if (!item) continue;

            const int maxDamage = std::max(0, static_cast<int>(getMaxDamage(stack)));
            if (maxDamage <= 0) continue;
            const int damage = std::clamp(getStackDamage(stack), 0, maxDamage);
            const int remaining = maxDamage - damage;
            // Full durability -> no bar (vanilla behaviour)
            if (remaining >= maxDamage) continue;

            // percentage remaining -> 0..13 filled pixels (= atlas frame)
            const int px = remaining > 0
                ? std::clamp(static_cast<int>(std::lround(remaining * 13.0 / maxDamage)), 1, 13)
                : 0;

            const float x = full.x0 + slot.x * uiWidth / surface.width;
            const float y = full.y0 + slot.y * uiHeight / surface.height;
            const float width = slot.size * uiWidth / surface.width;
            const float height = slot.size * uiHeight / surface.height;
            const float iconSize = std::max(1.0f, std::min(width, height));
            if (!std::isfinite(x) || !std::isfinite(y) || !std::isfinite(iconSize) || iconSize < 1.0f) continue;

            const float s = iconSize / VanillaItemSize; // one atlas pixel
            const float barX = x + 2.0f * s;
            const float barY = y + 13.0f * s;

            // Black track: 13x2 (top row + shadow row)
            fillRectangle(context, {barX, barX + 13.0f * s, barY, barY + 2.0f * s}, {0.0f, 0.0f, 0.0f, 1.0f});
            // Colored fill: top row only, px wide
            if (px > 0) {
                fillRectangle(context,
                    {barX, barX + static_cast<float>(px) * s, barY, barY + s},
                    {BarColorR[px] / 255.0f, BarColorG[px] / 255.0f, 0.0f, 1.0f});
            }
            drewBar = true;
        }
        if (drewBar) flushImages(context);
    }
}

void ArmorHudModule::onFrame() {
    if (!enabled) return;
    ensureMinecraftFont(); // retries until the overlay accepts the font

    ConfigSnapshot config = snapshotConfig();
    std::array<bool, SlotCount> hasItems{};
    for (std::size_t i = 0; i < SlotCount; ++i)
        hasItems[i] = m_runtime[i].hasItem.load(std::memory_order_acquire);
    applyGroupLayout(config, hasItems);
    submitEditorElements(config, hasItems);

    // Overlay text (stack counts + durability numbers) must only appear on the HUD screen,
    // not in the inventory, pause menu, chat, etc. Clear anything submitted earlier and stop.
    if (!armor_durability_status::launcher::isHudScreenOpen()) {
        pl::modmenu::submitDrawCommands(moduleId, std::span<const pl::modmenu::DrawCommand>{});
        return;
    }

    std::vector<pl::modmenu::DrawCommand> commands;
    commands.reserve(SlotCount * 2);

    for (std::size_t i = 0; i < SlotCount; ++i) {
        const SlotConfig& slot = config.slots[i];
        if (!slot.enabled) continue;

        const bool hasItem = m_runtime[i].hasItem.load(std::memory_order_acquire);
        const int damage = m_runtime[i].damage.load(std::memory_order_acquire);
        const int maxDamage = m_runtime[i].maxDamage.load(std::memory_order_acquire);
        // Stack count, bottom-right of the item (like the vanilla hotbar)
        const int stackCount = m_runtime[i].count.load(std::memory_order_acquire);
        if (hasItem && stackCount > 1) {
            pl::modmenu::DrawCommand count;
            count.type = pl::modmenu::DrawCommandType::Text;
            const float countScale = currentGuiScale();
            const float countSize = StackCountSizeGui * countScale;
            count.x = slot.x + StackCountRightGui * countScale;
            count.y = slot.y + StackCountBottomGui * countScale + MinecraftFontBaselineShiftEm * countSize;
            count.w = -1.0f; // right-aligned
            count.color = 0xFFFFFFFFu; // plain white like the vanilla count (not tinted by the durability colour)
            count.size = countSize;
            count.text = std::to_string(stackCount);
            if (minecraftFontRegistered.load(std::memory_order_acquire)) count.fontId = MinecraftFontId;
            commands.push_back(std::move(count));
        }

        if (!config.durabilityText || !slot.durability || !hasItem || maxDamage <= 0) continue;

        const int safeDamage = std::clamp(damage, 0, maxDamage);
        const int remaining = maxDamage - safeDamage;
        const int percentage = static_cast<int>(std::lround(remaining * 100.0 / maxDamage));
        std::string text;
        auto append = [&](const std::string& part) {
            if (!text.empty()) text += "  ";
            text += part;
        };
        if (config.showDamage) append(std::to_string(safeDamage) + " dmg");
        if (config.showRemaining && config.showMaxDurability) {
            append(std::to_string(remaining) + "/" + std::to_string(maxDamage));
        } else if (config.showRemaining) {
            append(std::to_string(remaining));
        } else if (config.showMaxDurability) {
            append(std::to_string(maxDamage) + " max");
        }
        if (config.showPercentage) append(std::to_string(percentage) + "%");
        if (text.empty()) continue;

        pl::modmenu::DrawCommand durability;
        durability.type = pl::modmenu::DrawCommandType::Text;
        const float backgroundLeft = slot.x - slot.size * HotbarItemInsetX / VanillaItemSize;
        const float backgroundTop = slot.y - slot.size * HotbarItemInsetY / VanillaItemSize;
        const float backgroundWidth = slot.size * HotbarCellWidth / VanillaItemSize;
        const float backgroundHeight = slot.size * HotbarCellHeight / VanillaItemSize;
        const float verticalCenterBaseline = backgroundTop + backgroundHeight * 0.5f + config.durabilityTextSize * 0.35f;
        if (config.durabilityTextPosition == 1) {
            durability.x = backgroundLeft - config.durabilityTextGap;
            durability.y = verticalCenterBaseline;
            durability.w = -1.0f;
        } else if (config.durabilityTextPosition == 2) {
            durability.x = backgroundLeft + backgroundWidth * 0.5f;
            durability.y = backgroundTop + backgroundHeight + config.durabilityTextGap + config.durabilityTextSize;
            durability.w = -2.0f;
        } else if (config.durabilityTextPosition == 3) {
            // Above: centered, baseline sits textGap above the top of the tile/item
            durability.x = backgroundLeft + backgroundWidth * 0.5f;
            durability.y = backgroundTop - config.durabilityTextGap;
            durability.w = -2.0f;
        } else {
            durability.x = backgroundLeft + backgroundWidth + config.durabilityTextGap;
            durability.y = verticalCenterBaseline;
            durability.w = 0.0f;
        }
        std::uint32_t durabilityColor = config.textColor;
        if (config.coloredDurabilityText) {
            // Same green -> red steps as the bar (index = filled bar pixels, at least 1)
            const int colorIndex = remaining > 0
                ? std::clamp(static_cast<int>(std::lround(remaining * 13.0 / maxDamage)), 1, 13)
                : 1;
            durabilityColor = 0xFF000000u |
                (static_cast<std::uint32_t>(BarColorR[colorIndex]) << 16) |
                (static_cast<std::uint32_t>(BarColorG[colorIndex]) << 8);
        }
        durability.color = durabilityColor;
        durability.size = config.durabilityTextSize;
        if (minecraftFontRegistered.load(std::memory_order_acquire)) durability.fontId = MinecraftFontId;
        durability.text = std::move(text);
        commands.push_back(std::move(durability));
    }

    pl::modmenu::submitDrawCommands(moduleId, commands);
}

void ArmorHudModule::loadConfig(const nlohmann::json& j) {
    Module::loadConfig(j);
    std::lock_guard lock(m_configMutex);

    auto loadPos = [&](const char* key, float& target) {
        if (j.contains(key)) target = std::clamp(j[key].get<float>(), 0.0f, 4000.0f);
    };
    auto loadFlag = [&](const char* key, bool& target) {
        if (j.contains(key)) target = j[key].get<bool>();
    };

    loadFlag("m_helmetDurability", m_helmetDurability);
    loadPos("hudHelmetPosX", hudHelmetPosX);
    loadPos("hudHelmetPosY", hudHelmetPosY);

    loadFlag("m_chestplateDurability", m_chestplateDurability);
    loadPos("hudChestplatePosX", hudChestplatePosX);
    loadPos("hudChestplatePosY", hudChestplatePosY);

    loadFlag("m_leggingsDurability", m_leggingsDurability);
    loadPos("hudLeggingsPosX", hudLeggingsPosX);
    loadPos("hudLeggingsPosY", hudLeggingsPosY);

    loadFlag("m_bootsDurability", m_bootsDurability);
    loadPos("hudBootsPosX", hudBootsPosX);
    loadPos("hudBootsPosY", hudBootsPosY);

    loadFlag("m_offhandDurability", m_offhandDurability);
    loadPos("hudOffhandPosX", hudOffhandPosX);
    loadPos("hudOffhandPosY", hudOffhandPosY);

    loadFlag("m_mainhandDurability", m_mainhandDurability);
    loadPos("hudMainhandPosX", hudMainhandPosX);
    loadPos("hudMainhandPosY", hudMainhandPosY);

    if (j.contains("m_alignHotbar")) {
        try {
            const auto& value = j["m_alignHotbar"];
            if (value.is_number_integer()) {
                m_alignHotbar = std::clamp(value.get<int>(), 0, 2);
            } else if (value.is_string()) {
                std::string text = value.get<std::string>();
                const std::size_t separator = text.find(',');
                if (separator != std::string::npos) text.resize(separator);
                m_alignHotbar = std::clamp(std::stoi(text), 0, 2);
            }
        } catch (...) {
        }
    }
    if (j.contains("m_durabilityText")) {
        try {
            const auto& value = j["m_durabilityText"];
            if (value.is_number_integer()) {
                m_durabilityText = std::clamp(value.get<int>(), 0, 1);
            } else if (value.is_string()) {
                std::string text = value.get<std::string>();
                const std::size_t separator = text.find(',');
                if (separator != std::string::npos) text.resize(separator);
                m_durabilityText = std::clamp(std::stoi(text), 0, 1);
            }
        } catch (...) {
        }
    }
    loadFlag("m_coloredDurabilityText", m_coloredDurabilityText);
    loadFlag("m_hotbarBackground", m_hotbarBackground);
    if (j.contains("m_orientation")) m_orientation = j["m_orientation"].get<int>() == 1 ? 1 : 0;
    if (j.contains("m_spacing")) m_spacing = std::clamp(j["m_spacing"].get<float>(), 0.0f, 28.0f);
    loadFlag("m_reversed", m_reversed);
    loadFlag("m_collapseEmpty", m_collapseEmpty);
    if (j.contains("m_gridSize")) m_gridSize = std::clamp(j["m_gridSize"].get<float>(), 1.0f, 100.0f);
    if (j.contains("m_gridGap")) m_gridGap = std::clamp(j["m_gridGap"].get<float>(), 0.0f, 100.0f);
    if (j.contains("m_snapThreshold")) m_snapThreshold = std::clamp(j["m_snapThreshold"].get<float>(), 1.0f, 100.0f);
    loadFlag("m_snapToGrid", m_snapToGrid);
    loadFlag("m_snapToElements", m_snapToElements);
    loadFlag("m_snapToScreenCenter", m_snapToScreenCenter);
}

void ArmorHudModule::saveConfig(nlohmann::json& j) {
    Module::saveConfig(j);
    std::lock_guard lock(m_configMutex);

    if (m_group == Group::Armor) {
        j["m_helmetDurability"] = m_helmetDurability;
        j["m_chestplateDurability"] = m_chestplateDurability;
        j["m_leggingsDurability"] = m_leggingsDurability;
        j["m_bootsDurability"] = m_bootsDurability;
    } else {
        j["m_offhandDurability"] = m_offhandDurability;
        j["m_mainhandDurability"] = m_mainhandDurability;
    }

    // Slot positions (the group origin is the first slot's position)
    j["hudHelmetPosX"] = hudHelmetPosX;
    j["hudHelmetPosY"] = hudHelmetPosY;
    j["hudChestplatePosX"] = hudChestplatePosX;
    j["hudChestplatePosY"] = hudChestplatePosY;
    j["hudLeggingsPosX"] = hudLeggingsPosX;
    j["hudLeggingsPosY"] = hudLeggingsPosY;
    j["hudBootsPosX"] = hudBootsPosX;
    j["hudBootsPosY"] = hudBootsPosY;
    j["hudOffhandPosX"] = hudOffhandPosX;
    j["hudOffhandPosY"] = hudOffhandPosY;
    j["hudMainhandPosX"] = hudMainhandPosX;
    j["hudMainhandPosY"] = hudMainhandPosY;

    j["m_alignHotbar"] = std::to_string(m_alignHotbar) + ",Off,Left,Right";
    j["m_durabilityText"] = std::to_string(m_durabilityText) + ",Off,On";
    j["m_coloredDurabilityText"] = m_coloredDurabilityText;
    j["m_hotbarBackground"] = m_hotbarBackground;
    j["m_orientation"] = m_orientation;
    j["m_spacing"] = m_spacing;
    j["m_reversed"] = m_reversed;
    j["m_collapseEmpty"] = m_collapseEmpty;
    j["m_gridSize"] = m_gridSize;
    j["m_gridGap"] = m_gridGap;
    j["m_snapThreshold"] = m_snapThreshold;
    j["m_snapToGrid"] = m_snapToGrid;
    j["m_snapToElements"] = m_snapToElements;
    j["m_snapToScreenCenter"] = m_snapToScreenCenter;
}
