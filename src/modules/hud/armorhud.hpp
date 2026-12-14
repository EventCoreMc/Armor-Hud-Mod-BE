#pragma once

#include "../Module.hpp"

#include <array>
#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>

// One class, two menu modules: "Armor" (helmet, chestplate, leggings, boots)
// and "Hands" (offhand, main hand). Both share the same options and rendering.
class ArmorHudModule : public Module {
public:
    enum class Group { Armor, Hands };

    explicit ArmorHudModule(Group group = Group::Armor);
    ~ArmorHudModule() override;

    void onInit() override;
    void onDisable() override;
    void onFrame() override;
    void onMenuRegistered() override;
    void loadConfig(const nlohmann::json& j) override;
    void saveConfig(nlohmann::json& j) override;

    void renderNative(void* context, void* client);

private:
    struct SlotConfig {
        bool enabled;
        bool durability;
        float x;
        float y;
        float size;
    };

    struct SlotRuntime {
        std::atomic_bool hasItem{false};
        std::atomic_int damage{0};
        std::atomic_int maxDamage{0};
        std::atomic_int count{0};
    };

    struct ConfigSnapshot {
        std::array<SlotConfig, 6> slots;
        bool hotbarBackground;
        bool showDamage;
        bool showRemaining;
        bool showMaxDurability;
        bool showPercentage;
        float durabilityTextSize;
        int durabilityTextPosition;
        float durabilityTextGap;
        std::uint32_t textColor;
        float gridSize;
        float gridGap;
        float snapThreshold;
        std::uint32_t snapFlags;
        float groupX;
        float groupY;
        int orientation;
        float spacing;
        bool reversed;
        bool collapseEmpty;
        float uniformSize;
        int alignHotbar; // 0 = off, 1 = left of hotbar, 2 = right of hotbar
        bool hands;      // true for the Hands module
        bool durabilityText;        // Durability Text: Off / On
        bool coloredDurabilityText; // colour the number green -> red
    };

    static void applyGroupLayout(ConfigSnapshot& config, const std::array<bool, 6>& hasItem);
    ConfigSnapshot snapshotConfig() const;
    void clearRuntime();
    void submitEditorElements(const ConfigSnapshot& config, const std::array<bool, 6>& hasItem);

    Group m_group;
    mutable std::mutex m_configMutex;
    std::array<SlotRuntime, 6> m_runtime;

    // Armor: slot positions only (armor pieces are always shown while the module is on).
    // Hands: m_offhandDurability / m_mainhandDurability control whether each hand slot is shown.
    // Durability *text* is controlled globally by m_durabilityText for both modules.
    // The group origin is the first slot of the group (helmet for Armor, offhand for Hands).
    bool m_helmetDurability = true; // unused for visibility (kept for config compatibility)
    float hudHelmetPosX = 24.0f;
    float hudHelmetPosY = 80.0f;

    bool m_chestplateDurability = true;
    float hudChestplatePosX = 24.0f;
    float hudChestplatePosY = 152.0f;

    bool m_leggingsDurability = true;
    float hudLeggingsPosX = 24.0f;
    float hudLeggingsPosY = 224.0f;

    bool m_bootsDurability = true;
    float hudBootsPosX = 24.0f;
    float hudBootsPosY = 296.0f;

    bool m_offhandDurability = true; // Hands: show Offhand slot
    float hudOffhandPosX = 24.0f;
    float hudOffhandPosY = 368.0f;

    bool m_mainhandDurability = true; // Hands: show Main Hand slot
    float hudMainhandPosX = 24.0f;
    float hudMainhandPosY = 440.0f;

    int m_orientation = 0;
    float m_spacing = 0.0f;
    bool m_reversed = false;
    bool m_collapseEmpty = false;
    int m_alignHotbar = 2;
    int m_durabilityText = 1;
    bool m_coloredDurabilityText = false;
    bool m_hotbarBackground = true;

    float m_gridSize = 16.0f;
    float m_gridGap = 4.0f;
    float m_snapThreshold = 12.0f;
    bool m_snapToGrid = true;
    bool m_snapToElements = true;
    bool m_snapToScreenCenter = true;
};
