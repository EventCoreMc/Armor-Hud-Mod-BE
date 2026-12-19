#pragma once

#include "../Module.hpp"

#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <mutex>
#include <string>
#include <vector>

// uku3lig Armor Hud parity module for Bedrock.
// Single module: armor widget (4 armor pieces) plus main-hand / off-hand durability.
// No resource pack: all slot styles and empty icons use the game's built-in UI textures
// (rounded styles trim the hotbar slot textures with UVs); only the warning image is made in code.
class ArmorHudModule : public Module {
public:
    enum class Style { Hotbar = 0, RoundedCorners = 1, Rounded = 2, None = 3 };
    enum class WidgetShown { Always = 0, IfAnyPresent = 1, NotEmpty = 2, DamagedPieces = 3 };
    enum class OffhandSlotBehavior { AlwaysIgnore = 0, Adhere = 1, AlwaysLeaveSpace = 2 };
    enum class DurabilityDisplay { Bar = 0, Numeric = 1, Percentage = 2 };
    enum class Anchor { TopCenter = 0, Top = 1, VertCenter = 2, Bottom = 3, Hotbar = 4 };
    enum class Side { Left = 0, Right = 1 };
    enum class Orientation { Horizontal = 0, Vertical = 1 };

    ArmorHudModule();
    ~ArmorHudModule() override;

    void onInit() override;
    void onDisable() override;
    void onFrame() override;
    void onPoll() override;
    void onMenuRegistered() override;
    bool onMenuConfigChanged(std::string_view key, std::string_view value) override;
    void loadConfig(const nlohmann::json& j) override;
    void saveConfig(nlohmann::json& j) override;

    void renderNative(void* context, void* client);

private:
    struct Config {
        Style style = Style::Hotbar;
        WidgetShown widgetShown = WidgetShown::NotEmpty;
        OffhandSlotBehavior offhandSlotBehavior = OffhandSlotBehavior::Adhere;
        DurabilityDisplay durabilityDisplay = DurabilityDisplay::Bar;
        bool reversed = false;
        bool iconsShown = true;
        bool offHandDurability = true;
        bool mainHandDurability = false;
        Anchor anchor = Anchor::Hotbar;
        Side side = Side::Left;
        Orientation orientation = Orientation::Horizontal;
        int offsetX = 0;
        int offsetY = 0;
        bool playBreakSound = true;
        bool warningShown = true;
        int warningBobIntensity = 3;
        int minDurabilityValue = 20;
        double minDurabilityPercentage = 0.1;
    };

    struct TextSpec {
        std::string text;
        float xGui = 0.0f;
        float yTopGui = 0.0f;
        int align = 0; // 0 left, -1 right, -2 center
        std::uint32_t color = 0xFFFFFFFFu;
    };

    struct SoundSlot {
        bool hasItem = false;
        int damage = 0;
        int maxDamage = 0;
        std::uintptr_t item = 0;
    };

    struct WarningSpec {
        float xGui = 0.0f;
        float yGui = 0.0f;
    };

    struct FrameState {
        bool valid = false;
        bool hasPlayer = false;
        bool warningsNative = false;
        float originX = 0.0f;
        float originY = 0.0f;
        float scale = 0.0f;
        std::vector<TextSpec> texts;
        std::array<WarningSpec, 6> warnings{};
        int warningCount = 0;
        std::array<SoundSlot, 6> soundSlots{};
    };

    Config snapshotConfig() const;
    void maybePlayWarningSound(const Config& config, const FrameState& frame);
    void scheduleSchemaRefresh();

    mutable std::mutex m_configMutex;
    Config m_config;

    // Serializes schema updates and debounces slider changes so the menu is not rebuilt mid-drag.
    std::mutex m_schemaMutex;
    std::chrono::steady_clock::time_point m_schemaRefreshDeadline{};
    bool m_schemaRefreshPending = false;

    std::mutex m_frameMutex;
    FrameState m_frame;

    std::array<SoundSlot, 6> m_lastSoundSlots{};
    std::atomic<std::int64_t> m_lastSoundPollMs{0};
};
