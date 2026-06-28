#include "VoxelWorld/Survival.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cctype>
#include <cmath>
#include <fstream>
#include <iostream>
#include <limits>
#include <numeric>
#include <stdexcept>
#include <unordered_map>
#include <utility>

#include <glm/geometric.hpp>
#include <miniaudio.h>

namespace voxel {
namespace {

constexpr float kEpsilon = 0.0001f;
constexpr float kMiningTickSoundInterval = 0.35f;
constexpr float kHungerExhaustionThreshold = 10.0f;
constexpr float kStarvationIntervalSeconds = 4.0f;
constexpr float kRegenerationIntervalSeconds = 4.0f;
constexpr float kSafeFallDistance = 3.0f;
constexpr float kItemDespawnSeconds = 300.0f;
constexpr float kDistantItemUpdateDistanceSq = 96.0f * 96.0f;
constexpr float kDistantItemUpdateIntervalSeconds = 0.35f;
constexpr float kItemMergeRadius = 1.0f;
constexpr float kItemMergeIntervalSeconds = 0.25f;
constexpr float kItemTargetRadius = 0.45f;
constexpr float kAnimalHitFlashSeconds = 0.20f;
constexpr float kAnimalHitRecoilSeconds = 0.16f;
constexpr float kAnimalDamageInvulnerabilitySeconds = 0.42f;
constexpr float kAnimalKnockbackHorizontalImpulse = 3.2f;
constexpr float kAnimalKnockbackUpwardImpulse = 2.0f;
constexpr float kAnimalKnockbackDecayPerSecond = 7.5f;

std::uint32_t hash32(std::uint32_t x)
{
    x ^= x >> 16U;
    x *= 0x7feb352dU;
    x ^= x >> 15U;
    x *= 0x846ca68bU;
    x ^= x >> 16U;
    return x;
}

std::uint32_t hashCoords(int x, int z, std::uint32_t seed)
{
    std::uint32_t h = seed ^ 0x9e3779b9U;
    h ^= hash32(static_cast<std::uint32_t>(x) + 0x85ebca6bU);
    h = hash32(h ^ (static_cast<std::uint32_t>(z) + 0xc2b2ae35U));
    return h;
}

std::uint32_t hashCoords3(int x, int y, int z, std::uint32_t seed)
{
    return hash32(hashCoords(x, z, seed) ^ hash32(static_cast<std::uint32_t>(y) + 0x27d4eb2dU));
}
float clamp01(float value)
{
    return std::clamp(value, 0.0f, 1.0f);
}

float smoothstep(float edge0, float edge1, float value)
{
    const float t = clamp01((value - edge0) / std::max(kEpsilon, edge1 - edge0));
    return t * t * (3.0f - 2.0f * t);
}

float lerp(float a, float b, float t)
{
    return a + (b - a) * t;
}

bool isStarterSurfaceStonePatch(int x, int z)
{
    const int cx = kSurvivalWorldWidth / 2;
    const int cz = kSurvivalWorldDepth / 2;
    const int dx = x - cx;
    const int dz = z - cz;
    const float distance = glm::length(glm::vec2{static_cast<float>(dx), static_cast<float>(dz)});
    if (distance < static_cast<float>(kSpawnBuildableRadius + 4) || distance > static_cast<float>(kSpawnBuildableRadius + 18)) {
        return false;
    }
    const int adx = std::abs(dx);
    const int adz = std::abs(dz);
    const bool cardinalPatch = (adx >= 24 && adx <= 31 && adz <= 2) ||
                               (adz >= 24 && adz <= 31 && adx <= 2);
    const bool diagonalPatch = (adx >= 18 && adx <= 22 && adz >= 18 && adz <= 22 && ((adx + adz) % 3 != 0));
    return cardinalPatch || diagonalPatch;
}

float valueNoise(int x, int z, float scale, std::uint32_t seed)
{
    const float fx = static_cast<float>(x) * scale;
    const float fz = static_cast<float>(z) * scale;
    const int x0 = static_cast<int>(std::floor(fx));
    const int z0 = static_cast<int>(std::floor(fz));
    const float tx = smoothstep(0.0f, 1.0f, fx - static_cast<float>(x0));
    const float tz = smoothstep(0.0f, 1.0f, fz - static_cast<float>(z0));
    auto sample = [seed](int sx, int sz) {
        return static_cast<float>(hashCoords(sx, sz, seed) & 0xffffU) / 65535.0f;
    };
    const float a = lerp(sample(x0, z0), sample(x0 + 1, z0), tx);
    const float b = lerp(sample(x0, z0 + 1), sample(x0 + 1, z0 + 1), tx);
    return lerp(a, b, tz);
}

float fractalNoise(int x, int z, float scale, std::uint32_t seed, int octaves = 4)
{
    float amplitude = 1.0f;
    float frequency = scale;
    float total = 0.0f;
    float weight = 0.0f;
    for (int octave = 0; octave < octaves; ++octave) {
        total += valueNoise(x, z, frequency, seed + static_cast<std::uint32_t>(octave) * 0x9e3779b9U) * amplitude;
        weight += amplitude;
        amplitude *= 0.5f;
        frequency *= 2.0f;
    }
    return total / std::max(kEpsilon, weight);
}

TerrainRegion strongestRegion(const TerrainSample& sample)
{
    TerrainRegion region = TerrainRegion::Plains;
    float best = sample.plains;
    if (sample.hills > best) { region = TerrainRegion::Hills; best = sample.hills; }
    if (sample.mountains > best) { region = TerrainRegion::Mountains; best = sample.mountains; }
    if (sample.forest > best) { region = TerrainRegion::Forest; best = sample.forest; }
    if (sample.coast > best) { region = TerrainRegion::Coast; }
    return region;
}

std::array<AtlasTile, 6> makeTiles(AtlasTile px, AtlasTile nx, AtlasTile py, AtlasTile ny, AtlasTile pz, AtlasTile nz)
{
    return {px, nx, py, ny, pz, nz};
}

std::array<AtlasTile, 6> allTiles(AtlasTile tile)
{
    return makeTiles(tile, tile, tile, tile, tile, tile);
}

int faceIndexForNormal(const glm::ivec3& normal)
{
    if (normal.x > 0) {
        return 0;
    }
    if (normal.x < 0) {
        return 1;
    }
    if (normal.y > 0) {
        return 2;
    }
    if (normal.y < 0) {
        return 3;
    }
    if (normal.z > 0) {
        return 4;
    }
    return 5;
}

const std::array<BlockDefinition, 16>& blockDefinitionsStorage()
{
    static const std::array<BlockDefinition, 16> defs{{
        {BlockType::Air, "Air", false, false, false, false, false, true, RenderShape::Cube, 0.0f, ToolCategory::None, ToolTier::Hand, ItemId::None, allTiles(AtlasTile::Dirt), "", "", "", ""},
        {BlockType::Grass, "Çim Blok", true, true, true, false, false, false, RenderShape::Cube, 0.55f, ToolCategory::None, ToolTier::Hand, ItemId::GrassBlock, makeTiles(AtlasTile::GrassSide, AtlasTile::GrassSide, AtlasTile::GrassTop, AtlasTile::Dirt, AtlasTile::GrassSide, AtlasTile::GrassSide), "footstep_grass", "dirt_mine", "dirt_break", "dirt_place"},
        {BlockType::Dirt, "Toprak", true, true, true, false, false, false, RenderShape::Cube, 0.50f, ToolCategory::None, ToolTier::Hand, ItemId::DirtBlock, allTiles(AtlasTile::Dirt), "footstep_dirt", "dirt_mine", "dirt_break", "dirt_place"},
        {BlockType::Stone, "Taş", true, true, true, false, false, false, RenderShape::Cube, 3.00f, ToolCategory::Pickaxe, ToolTier::Wood, ItemId::StoneBlock, allTiles(AtlasTile::Stone), "footstep_stone", "stone_mine", "stone_break", "stone_place"},
        {BlockType::Sand, "Kum", true, true, true, false, false, false, RenderShape::Cube, 0.45f, ToolCategory::None, ToolTier::Hand, ItemId::SandBlock, allTiles(AtlasTile::Sand), "footstep_dirt", "sand_break", "sand_break", "sand_place"},
        {BlockType::Water, "Su", false, false, false, true, false, false, RenderShape::Liquid, 100.0f, ToolCategory::None, ToolTier::Hand, ItemId::None, allTiles(AtlasTile::Water), "", "", "", ""},
        {BlockType::Log, "Kütük", true, true, true, false, false, false, RenderShape::Cube, 1.40f, ToolCategory::Axe, ToolTier::Hand, ItemId::LogBlock, makeTiles(AtlasTile::LogSide, AtlasTile::LogSide, AtlasTile::LogTop, AtlasTile::LogTop, AtlasTile::LogSide, AtlasTile::LogSide), "footstep_stone", "wood_mine", "wood_break", "wood_place"},
        {BlockType::Leaves, "Yaprak", true, true, false, false, true, false, RenderShape::Cube, 0.25f, ToolCategory::None, ToolTier::Hand, ItemId::LeavesBlock, allTiles(AtlasTile::Leaves), "footstep_grass", "leaves_break", "leaves_break", "leaves_place"},
        {BlockType::Planks, "Tahta", true, true, true, false, false, false, RenderShape::Cube, 1.20f, ToolCategory::Axe, ToolTier::Hand, ItemId::PlanksBlock, allTiles(AtlasTile::Planks), "footstep_stone", "wood_mine", "wood_break", "wood_place"},
        {BlockType::Glass, "Cam", true, true, false, true, false, false, RenderShape::Cube, 0.30f, ToolCategory::None, ToolTier::Hand, ItemId::GlassBlock, allTiles(AtlasTile::Glass), "footstep_stone", "glass_break", "glass_break", "glass_place"},
        {BlockType::CraftingTable, "Çalışma Masası", true, true, true, false, false, false, RenderShape::Cube, 1.20f, ToolCategory::Axe, ToolTier::Hand, ItemId::CraftingTableBlock, makeTiles(AtlasTile::CraftingTableSide, AtlasTile::CraftingTableSide, AtlasTile::CraftingTableTop, AtlasTile::Planks, AtlasTile::CraftingTableSide, AtlasTile::CraftingTableSide), "footstep_stone", "wood_mine", "wood_break", "wood_place"},
        {BlockType::TallGrass, "Uzun Ot", false, false, false, false, true, true, RenderShape::CrossedPlant, 0.12f, ToolCategory::None, ToolTier::Hand, ItemId::None, allTiles(AtlasTile::TallGrass), "footstep_grass", "leaves_break", "leaves_break", "leaves_place"},
        {BlockType::FlowerRed, "Kırmızı Çiçek", false, false, false, false, true, true, RenderShape::CrossedPlant, 0.12f, ToolCategory::None, ToolTier::Hand, ItemId::FlowerRed, allTiles(AtlasTile::FlowerRed), "footstep_grass", "leaves_break", "leaves_break", "leaves_place"},
        {BlockType::FlowerYellow, "Sarı Çiçek", false, false, false, false, true, true, RenderShape::CrossedPlant, 0.12f, ToolCategory::None, ToolTier::Hand, ItemId::FlowerYellow, allTiles(AtlasTile::FlowerYellow), "footstep_grass", "leaves_break", "leaves_break", "leaves_place"},
        {BlockType::Wheat, "Buğday", false, false, false, false, true, true, RenderShape::CrossedPlant, 0.15f, ToolCategory::None, ToolTier::Hand, ItemId::Wheat, allTiles(AtlasTile::Wheat), "footstep_grass", "leaves_break", "leaves_break", "leaves_place"},
        {BlockType::Berries, "Orman Meyvesi", false, false, false, false, true, true, RenderShape::CrossedPlant, 0.12f, ToolCategory::None, ToolTier::Hand, ItemId::Berries, allTiles(AtlasTile::Berries), "footstep_grass", "leaves_break", "leaves_break", "leaves_place"},
    }};
    return defs;
}
const std::array<ItemDefinition, 27>& itemDefinitionsStorage()
{
    static const std::array<ItemDefinition, 27> defs{{
        {ItemId::None, "Empty", 0, std::nullopt, false, 0, 0, {}, 0, "slot_click"},
        {ItemId::GrassBlock, "Çim Blok", 64, BlockType::Grass, false, 0, 0, {}, 1, "dirt_place"},
        {ItemId::DirtBlock, "Toprak", 64, BlockType::Dirt, false, 0, 0, {}, 2, "dirt_place"},
        {ItemId::StoneBlock, "Taş", 64, BlockType::Stone, false, 0, 0, {}, 3, "stone_place"},
        {ItemId::SandBlock, "Kum", 64, BlockType::Sand, false, 0, 0, {}, 4, "sand_place"},
        {ItemId::LogBlock, "Kütük", 64, BlockType::Log, false, 0, 0, {}, 5, "wood_place"},
        {ItemId::LeavesBlock, "Yaprak", 64, BlockType::Leaves, false, 0, 0, {}, 6, "leaves_place"},
        {ItemId::PlanksBlock, "Tahta", 64, BlockType::Planks, false, 0, 0, {}, 7, "wood_place"},
        {ItemId::GlassBlock, "Cam", 64, BlockType::Glass, false, 0, 0, {}, 8, "glass_place"},
        {ItemId::CraftingTableBlock, "Çalışma Masası", 64, BlockType::CraftingTable, false, 0, 0, {}, 9, "wood_place"},
        {ItemId::FlowerRed, "Kırmızı Çiçek", 64, BlockType::FlowerRed, false, 0, 0, {}, 10, "leaves_place"},
        {ItemId::FlowerYellow, "Sarı Çiçek", 64, BlockType::FlowerYellow, false, 0, 0, {}, 11, "leaves_place"},
        {ItemId::Wheat, "Buğday", 64, BlockType::Wheat, true, 1, 0, {}, 12, "eat"},
        {ItemId::Stick, "Çubuk", 64, std::nullopt, false, 0, 0, {}, 13, "slot_click"},
        {ItemId::Bread, "Ekmek", 64, std::nullopt, true, 5, 0, {}, 14, "eat"},
        {ItemId::RawMutton, "Çiğ Koyun Eti", 64, std::nullopt, true, 2, 0, {}, 15, "eat"},
        {ItemId::RawBeef, "Çiğ Sığır Eti", 64, std::nullopt, true, 3, 0, {}, 16, "eat"},
        {ItemId::RawChicken, "Çiğ Tavuk Eti", 64, std::nullopt, true, 2, 0, {}, 17, "eat"},
        {ItemId::Wool, "Yün", 64, std::nullopt, false, 0, 0, {}, 18, "slot_click"},
        {ItemId::Feather, "Tüy", 64, std::nullopt, false, 0, 0, {}, 19, "slot_click"},
        {ItemId::WoodenPickaxe, "Tahta Kazma", 1, std::nullopt, false, 0, 0, {ToolCategory::Pickaxe, ToolTier::Wood, 3.0f, 2, 48}, 20, "slot_click"},
        {ItemId::WoodenAxe, "Tahta Balta", 1, std::nullopt, false, 0, 0, {ToolCategory::Axe, ToolTier::Wood, 2.6f, 3, 48}, 21, "slot_click"},
        {ItemId::WoodenSword, "Tahta Kılıç", 1, std::nullopt, false, 0, 0, {ToolCategory::Sword, ToolTier::Wood, 1.2f, 4, 48}, 22, "slot_click"},
        {ItemId::StonePickaxe, "Taş Kazma", 1, std::nullopt, false, 0, 0, {ToolCategory::Pickaxe, ToolTier::Stone, 5.0f, 3, 96}, 23, "slot_click"},
        {ItemId::StoneAxe, "Taş Balta", 1, std::nullopt, false, 0, 0, {ToolCategory::Axe, ToolTier::Stone, 4.2f, 4, 96}, 24, "slot_click"},
        {ItemId::StoneSword, "Taş Kılıç", 1, std::nullopt, false, 0, 0, {ToolCategory::Sword, ToolTier::Stone, 1.5f, 6, 96}, 25, "slot_click"},
        {ItemId::Berries, "Orman Meyvesi", 64, BlockType::Berries, true, 2, 0, {}, 26, "eat"},
    }};
    return defs;
}
int itemIndex(ItemId id)
{
    return static_cast<int>(id);
}

int blockIndex(BlockType type)
{
    return static_cast<int>(type);
}

bool tierAtLeast(ToolTier actual, ToolTier required)
{
    return static_cast<int>(actual) >= static_cast<int>(required);
}

bool stackValuesEqual(const ItemStack& lhs, const ItemStack& rhs)
{
    return lhs.id == rhs.id && lhs.count == rhs.count && lhs.durability == rhs.durability;
}

} // namespace

const BlockDefinition& BlockRegistry::get(BlockType type)
{
    const int index = blockIndex(type);
    const auto& defs = blockDefinitionsStorage();
    if (index < 0 || index >= static_cast<int>(defs.size())) {
        return defs[0];
    }
    return defs[static_cast<std::size_t>(index)];
}

const std::array<BlockDefinition, 16>& BlockRegistry::definitions()
{
    return blockDefinitionsStorage();
}

bool BlockRegistry::isCollidable(BlockType type)
{
    return get(type).collidable;
}

bool BlockRegistry::isReplaceable(BlockType type)
{
    return get(type).replaceable;
}

MeshLayer BlockRegistry::layer(BlockType type)
{
    const BlockDefinition& def = get(type);
    if (def.transparent) {
        return MeshLayer::Transparent;
    }
    if (def.alphaCutout) {
        return MeshLayer::Cutout;
    }
    return MeshLayer::Opaque;
}

AtlasTile BlockRegistry::tileForFace(BlockType type, const glm::ivec3& normal)
{
    return get(type).textureTiles[static_cast<std::size_t>(faceIndexForNormal(normal))];
}
bool isSupportDependentPlant(BlockType block)
{
    return block == BlockType::TallGrass || block == BlockType::FlowerRed ||
           block == BlockType::FlowerYellow || block == BlockType::Wheat ||
           block == BlockType::Berries;
}

bool isValidPlantSupport(BlockType support)
{
    return support == BlockType::Grass || support == BlockType::Dirt;
}

ItemStack dropStackForPlant(BlockType plant, std::uint32_t randomState)
{
    switch (plant) {
    case BlockType::FlowerRed:
        return ItemStack::withDefaultDurability(ItemId::FlowerRed, 1);
    case BlockType::FlowerYellow:
        return ItemStack::withDefaultDurability(ItemId::FlowerYellow, 1);
    case BlockType::Wheat:
        return ItemStack::withDefaultDurability(ItemId::Wheat, 1);
    case BlockType::Berries:
        return ItemStack::withDefaultDurability(ItemId::Berries, 1 + static_cast<int>(hash32(randomState) % 2U));
    case BlockType::TallGrass:
        return (hash32(randomState) % 5U) == 0U ? ItemStack::withDefaultDurability(ItemId::Wheat, 1) : ItemStack::empty();
    default:
        return ItemStack::empty();
    }
}

ItemId dropForPlant(BlockType plant, std::uint32_t randomState)
{
    return dropStackForPlant(plant, randomState).id;
}

const ItemDefinition& ItemRegistry::get(ItemId id)
{
    const int index = itemIndex(id);
    const auto& defs = itemDefinitionsStorage();
    if (index < 0 || index >= static_cast<int>(defs.size())) {
        return defs[0];
    }
    return defs[static_cast<std::size_t>(index)];
}

const std::array<ItemDefinition, 27>& ItemRegistry::definitions()
{
    return itemDefinitionsStorage();
}

ItemId ItemRegistry::itemForBlock(BlockType block)
{
    return BlockRegistry::get(block).droppedItem;
}

bool ItemRegistry::isTool(ItemId id)
{
    return get(id).tool.maxDurability > 0;
}

ItemStack ItemStack::empty()
{
    return {};
}

ItemStack ItemStack::withDefaultDurability(ItemId itemId, int itemCount)
{
    if (itemId == ItemId::None || itemCount <= 0) {
        return empty();
    }
    const ItemDefinition& def = ItemRegistry::get(itemId);
    ItemStack stack{itemId, std::min(itemCount, def.maxStackSize), 0};
    if (def.tool.maxDurability > 0) {
        stack.count = 1;
        stack.durability = def.tool.maxDurability;
    }
    return stack;
}

bool ItemStack::isEmpty() const
{
    return id == ItemId::None || count <= 0;
}

int ItemStack::maxStackSize() const
{
    return isEmpty() ? 0 : ItemRegistry::get(id).maxStackSize;
}

bool ItemStack::sameStackIdentity(const ItemStack& other) const
{
    if (isEmpty() || other.isEmpty() || id != other.id) {
        return false;
    }
    return durability == other.durability;
}

bool ItemStack::canMergeWith(const ItemStack& other) const
{
    return sameStackIdentity(other) && remainingCapacity() > 0;
}

bool ItemStack::isValid() const
{
    if (id == ItemId::None) {
        return count == 0 && durability == 0;
    }
    const ItemDefinition& def = ItemRegistry::get(id);
    if (count <= 0 || count > def.maxStackSize) {
        return false;
    }
    if (def.tool.maxDurability > 0) {
        return count == 1 && durability >= 0 && durability <= def.tool.maxDurability;
    }
    return durability == 0;
}

int ItemStack::remainingCapacity() const
{
    if (isEmpty()) {
        return 0;
    }
    return std::max(0, maxStackSize() - count);
}

int ItemStack::addFrom(ItemStack& source)
{
    if (source.isEmpty()) {
        return 0;
    }
    if (isEmpty()) {
        const int moved = std::min(source.maxStackSize(), source.count);
        if (moved <= 0) {
            return 0;
        }
        id = source.id;
        count = moved;
        durability = source.durability;
        source.count -= moved;
        if (source.count <= 0) {
            source = empty();
        }
        return moved;
    }
    if (!canMergeWith(source)) {
        return 0;
    }
    const int moved = std::min(remainingCapacity(), source.count);
    count += moved;
    source.count -= moved;
    if (source.count <= 0) {
        source = empty();
    }
    return moved;
}

ItemStack ItemStack::split(int requestedCount)
{
    if (isEmpty() || requestedCount <= 0) {
        return empty();
    }
    const int moved = std::min(requestedCount, count);
    ItemStack result{id, moved, durability};
    count -= moved;
    if (count <= 0) {
        *this = empty();
    }
    return result;
}

bool ItemStack::takeOne()
{
    if (isEmpty()) {
        return false;
    }
    --count;
    if (count <= 0) {
        *this = empty();
    }
    return true;
}

bool ItemStack::damageTool(int amount)
{
    if (amount <= 0 || isEmpty() || !ItemRegistry::isTool(id)) {
        return false;
    }
    durability = std::max(0, durability - amount);
    if (durability == 0) {
        *this = empty();
        return true;
    }
    return false;
}

Inventory::Inventory()
{
    slots_.fill(ItemStack::empty());
}

const ItemStack& Inventory::slot(int index) const
{
    return slots_.at(static_cast<std::size_t>(index));
}

ItemStack& Inventory::slot(int index)
{
    return slots_.at(static_cast<std::size_t>(index));
}

const std::array<ItemStack, Inventory::kTotalSlots>& Inventory::slots() const
{
    return slots_;
}

const ItemStack& Inventory::cursorStack() const
{
    return cursor_;
}

ItemStack& Inventory::cursorStack()
{
    return cursor_;
}

int Inventory::selectedHotbarSlot() const
{
    return selectedHotbarSlot_;
}

const ItemStack& Inventory::selectedStack() const
{
    return slots_[static_cast<std::size_t>(selectedHotbarSlot_)];
}

void Inventory::selectHotbarSlot(int index)
{
    selectedHotbarSlot_ = std::clamp(index, 0, kHotbarSlots - 1);
}

void Inventory::cycleHotbar(int delta)
{
    selectedHotbarSlot_ = (selectedHotbarSlot_ + delta) % kHotbarSlots;
    if (selectedHotbarSlot_ < 0) {
        selectedHotbarSlot_ += kHotbarSlots;
    }
}

std::uint64_t Inventory::revision() const
{
    return revision_;
}

void Inventory::markChanged()
{
    ++revision_;
}

ItemStack Inventory::addStack(ItemStack stack)
{
    if (stack.isEmpty()) {
        return ItemStack::empty();
    }
    const int requested = stack.count;
    for (ItemStack& slotStack : slots_) {
        if (!slotStack.isEmpty() && slotStack.canMergeWith(stack)) {
            slotStack.addFrom(stack);
            if (stack.isEmpty()) {
                markChanged();
                return ItemStack::empty();
            }
        }
    }
    for (ItemStack& slotStack : slots_) {
        if (slotStack.isEmpty()) {
            slotStack.addFrom(stack);
            if (stack.isEmpty()) {
                markChanged();
                return ItemStack::empty();
            }
        }
    }
    if (stack.count < requested) {
        markChanged();
    }
    return stack;
}

bool Inventory::removeItems(ItemId id, int count)
{
    if (id == ItemId::None || count <= 0) {
        return false;
    }
    int available = 0;
    for (const ItemStack& stack : slots_) {
        if (stack.id == id) {
            available += stack.count;
        }
    }
    if (available < count) {
        return false;
    }
    for (ItemStack& stack : slots_) {
        if (stack.id != id) {
            continue;
        }
        const int removed = std::min(count, stack.count);
        stack.count -= removed;
        count -= removed;
        if (stack.count <= 0) {
            stack = ItemStack::empty();
        }
        if (count == 0) {
            markChanged();
            return true;
        }
    }
    return true;
}

void Inventory::swapSlots(int a, int b)
{
    if (a == b) {
        return;
    }
    std::swap(slot(a), slot(b));
    markChanged();
}

void Inventory::handleSlotClick(int index, bool rightClick)
{
    handleStackClick(slot(index), rightClick);
}

void Inventory::handleStackClick(ItemStack& clicked, bool rightClick)
{
    const ItemStack beforeClicked = clicked;
    const ItemStack beforeCursor = cursor_;
    if (!rightClick) {
        if (cursor_.isEmpty()) {
            cursor_ = clicked;
            clicked = ItemStack::empty();
        } else if (clicked.isEmpty()) {
            clicked = cursor_;
            cursor_ = ItemStack::empty();
        } else if (clicked.sameStackIdentity(cursor_)) {
            clicked.addFrom(cursor_);
        } else {
            std::swap(clicked, cursor_);
        }
    } else if (cursor_.isEmpty()) {
        const int half = (clicked.count + 1) / 2;
        cursor_ = clicked.split(half);
    } else if (clicked.isEmpty()) {
        clicked = cursor_.split(1);
    } else if (clicked.sameStackIdentity(cursor_)) {
        if (clicked.remainingCapacity() > 0) {
            ItemStack one = cursor_.split(1);
            clicked.addFrom(one);
            if (!one.isEmpty()) {
                cursor_.addFrom(one);
            }
        }
    } else {
        std::swap(clicked, cursor_);
    }

    if (!stackValuesEqual(beforeClicked, clicked) || !stackValuesEqual(beforeCursor, cursor_)) {
        markChanged();
    }
}

ItemStack Inventory::closeCursorIntoInventory()
{
    if (cursor_.isEmpty()) {
        return ItemStack::empty();
    }
    cursor_ = addStack(cursor_);
    ItemStack leftover = cursor_;
    cursor_ = ItemStack::empty();
    markChanged();
    return leftover;
}

ItemStack Inventory::dropSelectedOne()
{
    ItemStack dropped = slots_[static_cast<std::size_t>(selectedHotbarSlot_)].split(1);
    if (!dropped.isEmpty()) {
        markChanged();
    }
    return dropped;
}

CraftingGrid::CraftingGrid(int gridWidth, int gridHeight)
    : width_(gridWidth), height_(gridHeight), slots_(static_cast<std::size_t>(gridWidth * gridHeight), ItemStack::empty())
{
}

int CraftingGrid::width() const
{
    return width_;
}

int CraftingGrid::height() const
{
    return height_;
}

const ItemStack& CraftingGrid::slot(int x, int y) const
{
    return slots_.at(static_cast<std::size_t>(y * width_ + x));
}

ItemStack& CraftingGrid::slot(int x, int y)
{
    return slots_.at(static_cast<std::size_t>(y * width_ + x));
}

const std::vector<ItemStack>& CraftingGrid::slots() const
{
    return slots_;
}

void CraftingGrid::setSlot(int x, int y, ItemStack stack)
{
    slot(x, y) = stack;
}

void CraftingGrid::clear()
{
    std::fill(slots_.begin(), slots_.end(), ItemStack::empty());
}

namespace {

struct TrimmedPattern {
    int width = 0;
    int height = 0;
    std::vector<ItemId> ids;
};

TrimmedPattern trimGrid(const CraftingGrid& grid)
{
    int minX = grid.width();
    int minY = grid.height();
    int maxX = -1;
    int maxY = -1;
    for (int y = 0; y < grid.height(); ++y) {
        for (int x = 0; x < grid.width(); ++x) {
            if (!grid.slot(x, y).isEmpty()) {
                minX = std::min(minX, x);
                minY = std::min(minY, y);
                maxX = std::max(maxX, x);
                maxY = std::max(maxY, y);
            }
        }
    }
    if (maxX < minX || maxY < minY) {
        return {};
    }
    TrimmedPattern pattern;
    pattern.width = maxX - minX + 1;
    pattern.height = maxY - minY + 1;
    pattern.ids.reserve(static_cast<std::size_t>(pattern.width * pattern.height));
    for (int y = minY; y <= maxY; ++y) {
        for (int x = minX; x <= maxX; ++x) {
            pattern.ids.push_back(grid.slot(x, y).id);
        }
    }
    return pattern;
}

bool patternMatches(const Recipe& recipe, const TrimmedPattern& input, bool mirrored)
{
    if (recipe.width != input.width || recipe.height != input.height) {
        return false;
    }
    for (int y = 0; y < recipe.height; ++y) {
        for (int x = 0; x < recipe.width; ++x) {
            const int rx = mirrored ? (recipe.width - 1 - x) : x;
            const ItemId expected = recipe.pattern[static_cast<std::size_t>(y * recipe.width + rx)];
            const ItemId actual = input.ids[static_cast<std::size_t>(y * input.width + x)];
            if (expected != actual) {
                return false;
            }
        }
    }
    return true;
}

Recipe shaped(int width, int height, std::initializer_list<ItemId> pattern, ItemStack output, bool mirror = false)
{
    return {width, height, std::vector<ItemId>(pattern), output, mirror};
}

} // namespace

RecipeBook RecipeBook::createDefault()
{
    RecipeBook book;
    const ItemId E = ItemId::None;
    book.addRecipe(shaped(1, 1, {ItemId::LogBlock}, ItemStack::withDefaultDurability(ItemId::PlanksBlock, 4)));
    book.addRecipe(shaped(1, 2, {ItemId::PlanksBlock, ItemId::PlanksBlock}, ItemStack::withDefaultDurability(ItemId::Stick, 4)));
    book.addRecipe(shaped(2, 2, {ItemId::PlanksBlock, ItemId::PlanksBlock,
                                 ItemId::PlanksBlock, ItemId::PlanksBlock}, ItemStack::withDefaultDurability(ItemId::CraftingTableBlock, 1)));
    book.addRecipe(shaped(3, 3, {ItemId::PlanksBlock, ItemId::PlanksBlock, ItemId::PlanksBlock,
                                 E, ItemId::Stick, E,
                                 E, ItemId::Stick, E}, ItemStack::withDefaultDurability(ItemId::WoodenPickaxe, 1)));
    book.addRecipe(shaped(3, 3, {ItemId::StoneBlock, ItemId::StoneBlock, ItemId::StoneBlock,
                                 E, ItemId::Stick, E,
                                 E, ItemId::Stick, E}, ItemStack::withDefaultDurability(ItemId::StonePickaxe, 1)));
    book.addRecipe(shaped(2, 3, {ItemId::PlanksBlock, ItemId::PlanksBlock,
                                 ItemId::PlanksBlock, ItemId::Stick,
                                 E, ItemId::Stick}, ItemStack::withDefaultDurability(ItemId::WoodenAxe, 1), true));
    book.addRecipe(shaped(2, 3, {ItemId::StoneBlock, ItemId::StoneBlock,
                                 ItemId::StoneBlock, ItemId::Stick,
                                 E, ItemId::Stick}, ItemStack::withDefaultDurability(ItemId::StoneAxe, 1), true));
    book.addRecipe(shaped(1, 3, {ItemId::PlanksBlock, ItemId::PlanksBlock, ItemId::Stick}, ItemStack::withDefaultDurability(ItemId::WoodenSword, 1)));
    book.addRecipe(shaped(1, 3, {ItemId::StoneBlock, ItemId::StoneBlock, ItemId::Stick}, ItemStack::withDefaultDurability(ItemId::StoneSword, 1)));
    book.addRecipe(shaped(3, 1, {ItemId::Wheat, ItemId::Wheat, ItemId::Wheat}, ItemStack::withDefaultDurability(ItemId::Bread, 1)));
    return book;
}

void RecipeBook::addRecipe(Recipe recipe)
{
    recipes_.push_back(std::move(recipe));
}

std::optional<Recipe> RecipeBook::match(const CraftingGrid& grid) const
{
    const TrimmedPattern input = trimGrid(grid);
    if (input.width == 0 || input.height == 0) {
        return std::nullopt;
    }
    for (const Recipe& recipe : recipes_) {
        if (patternMatches(recipe, input, false) || (recipe.mirror && patternMatches(recipe, input, true))) {
            return recipe;
        }
    }
    return std::nullopt;
}

std::optional<ItemStack> RecipeBook::outputFor(const CraftingGrid& grid) const
{
    const auto recipe = match(grid);
    if (!recipe) {
        return std::nullopt;
    }
    return recipe->output;
}

bool RecipeBook::craft(CraftingGrid& grid, Inventory& inventory) const
{
    const auto recipe = match(grid);
    if (!recipe) {
        return false;
    }

    ItemStack remaining = recipe->output;
    for (const ItemStack& slotStack : inventory.slots()) {
        if (remaining.isEmpty()) {
            break;
        }
        if (slotStack.isEmpty()) {
            remaining = ItemStack::empty();
            break;
        }
        if (slotStack.canMergeWith(remaining)) {
            remaining.count = std::max(0, remaining.count - slotStack.remainingCapacity());
            if (remaining.count == 0) {
                remaining = ItemStack::empty();
            }
        }
    }
    if (!remaining.isEmpty()) {
        return false;
    }

    ItemStack output = recipe->output;
    ItemStack leftover = inventory.addStack(output);
    if (!leftover.isEmpty()) {
        return false;
    }
    for (int y = 0; y < grid.height(); ++y) {
        for (int x = 0; x < grid.width(); ++x) {
            if (!grid.slot(x, y).isEmpty()) {
                grid.slot(x, y).takeOne();
            }
        }
    }
    return true;
}


bool RecipeBook::craftInto(CraftingGrid& grid, ItemStack& destination) const
{
    const auto recipe = match(grid);
    if (!recipe) {
        return false;
    }
    ItemStack output = recipe->output;
    if (!destination.isEmpty()) {
        if (!destination.canMergeWith(output) || destination.remainingCapacity() < output.count) {
            return false;
        }
    }
    if (destination.isEmpty()) {
        destination = output;
    } else {
        destination.addFrom(output);
    }
    for (int y = 0; y < grid.height(); ++y) {
        for (int x = 0; x < grid.width(); ++x) {
            if (!grid.slot(x, y).isEmpty()) {
                grid.slot(x, y).takeOne();
            }
        }
    }
    return true;
}
const std::vector<Recipe>& RecipeBook::recipes() const
{
    return recipes_;
}

bool operator==(const ChunkCoordinate& lhs, const ChunkCoordinate& rhs)
{
    return lhs.x == rhs.x && lhs.z == rhs.z;
}

bool operator!=(const ChunkCoordinate& lhs, const ChunkCoordinate& rhs)
{
    return !(lhs == rhs);
}

std::size_t ChunkCoordinateHash::operator()(const ChunkCoordinate& coord) const noexcept
{
    return static_cast<std::size_t>(hashCoords(coord.x, coord.z, 0x125eedU));
}

bool operator==(const WorldBlockPosition& lhs, const WorldBlockPosition& rhs)
{
    return lhs.x == rhs.x && lhs.y == rhs.y && lhs.z == rhs.z;
}

std::size_t WorldBlockPositionHash::operator()(const WorldBlockPosition& position) const noexcept
{
    return static_cast<std::size_t>(hashCoords3(position.x, position.y, position.z, 0x514e35U));
}

bool inSurvivalWorldBounds(int x, int y, int z)
{
    return x >= 0 && x < kSurvivalWorldWidth &&
           y >= 0 && y < kSurvivalWorldHeight &&
           z >= 0 && z < kSurvivalWorldDepth;
}

bool inSurvivalHorizontalBounds(int x, int z)
{
    return x >= 0 && x < kSurvivalWorldWidth && z >= 0 && z < kSurvivalWorldDepth;
}

ChunkCoordinate worldToChunk(int x, int z)
{
    return {x / kChunkWidth, z / kChunkDepth};
}

glm::ivec3 worldToLocal(int x, int y, int z)
{
    const int lx = ((x % kChunkWidth) + kChunkWidth) % kChunkWidth;
    const int lz = ((z % kChunkDepth) + kChunkDepth) % kChunkDepth;
    return {lx, y, lz};
}

WorldBlockPosition localToWorld(const ChunkCoordinate& chunk, int localX, int y, int localZ)
{
    return {chunk.x * kChunkWidth + localX, y, chunk.z * kChunkDepth + localZ};
}

TerrainGenerator::TerrainGenerator(std::uint32_t seed)
    : seed_(seed)
{
}

std::uint32_t TerrainGenerator::seed() const
{
    return seed_;
}

TerrainSample TerrainGenerator::sampleAt(int x, int z) const
{
    TerrainSample sample;
    if (!inSurvivalHorizontalBounds(x, z)) {
        sample.height = -1;
        return sample;
    }

    const float continental = fractalNoise(x, z, 0.00135f, seed_ ^ 0x434f4e54U, 5);
    const float selector = fractalNoise(x, z, 0.00220f, seed_ ^ 0x5245474eU, 4);
    const float hillStrength = fractalNoise(x, z, 0.00600f, seed_ ^ 0x48494c4cU, 4);
    const float ridgeRaw = fractalNoise(x, z, 0.00430f, seed_ ^ 0x4d4f554eU, 4);
    const float detail = fractalNoise(x, z, 0.03000f, seed_ ^ 0x44455441U, 3) - 0.5f;
    sample.moisture = fractalNoise(x, z, 0.00250f, seed_ ^ 0x4d4f4953U, 4);
    sample.forestDensity = clamp01((sample.moisture - 0.40f) * 1.8f + (fractalNoise(x, z, 0.0035f, seed_ ^ 0x464f5253U, 3) - 0.45f) * 1.1f);
    sample.vegetationDensity = clamp01(0.25f + sample.moisture * 0.55f + (fractalNoise(x, z, 0.0085f, seed_ ^ 0x56454745U, 3) - 0.5f) * 0.45f);

    const float coastBand = 1.0f - smoothstep(0.08f, 0.23f, std::abs(continental - 0.36f));
    sample.coast = clamp01(coastBand + smoothstep(0.0f, 0.25f, 0.30f - continental));
    sample.mountains = smoothstep(0.72f, 0.93f, selector) * smoothstep(0.44f, 0.70f, continental);
    sample.hills = smoothstep(0.38f, 0.70f, selector) * (1.0f - sample.mountains) * (1.0f - sample.coast * 0.65f);
    sample.forest = sample.forestDensity * (1.0f - sample.mountains * 0.80f) * (1.0f - sample.coast) * smoothstep(0.32f, 0.62f, continental);
    sample.plains = (1.0f - sample.hills * 0.55f) * (1.0f - sample.mountains) * (1.0f - sample.coast * 0.70f);

    float total = sample.plains + sample.hills + sample.mountains + sample.forest + sample.coast;
    if (total <= kEpsilon) {
        sample.plains = 1.0f;
        total = 1.0f;
    }
    sample.plains /= total;
    sample.hills /= total;
    sample.mountains /= total;
    sample.forest /= total;
    sample.coast /= total;

    const float plainsHeight = 32.0f + (fractalNoise(x, z, 0.0100f, seed_ ^ 0x504c414eU, 2) - 0.5f) * 2.0f;
    const float hillsHeight = 35.0f + hillStrength * 12.0f + detail * 2.5f;
    const float ridge = 1.0f - std::abs(ridgeRaw * 2.0f - 1.0f);
    const float mountainsHeight = 42.0f + std::pow(clamp01(ridge), 1.7f) * 30.0f + hillStrength * 8.0f;
    const float coastHeight = lerp(static_cast<float>(kSeaLevel - 3), static_cast<float>(kSeaLevel + 3), smoothstep(0.25f, 0.48f, continental)) + detail;
    const float forestHeight = lerp(plainsHeight, hillsHeight, 0.45f) + (sample.forestDensity - 0.5f) * 2.0f;

    float height = plainsHeight * sample.plains + hillsHeight * sample.hills + mountainsHeight * sample.mountains +
                   forestHeight * sample.forest + coastHeight * sample.coast;

    const glm::vec2 spawnDelta{static_cast<float>(x - kSurvivalWorldWidth / 2), static_cast<float>(z - kSurvivalWorldDepth / 2)};
    const float spawnDistance = glm::length(spawnDelta);
    const float spawnBlend = 1.0f - smoothstep(static_cast<float>(kSpawnBuildableRadius - 4), static_cast<float>(kSpawnBuildableRadius + 34), spawnDistance);
    const float spawnDetail = (fractalNoise(x, z, 0.045f, seed_ ^ 0x53504157U, 2) - 0.5f) * 1.4f;
    height = lerp(height, 32.0f + spawnDetail, spawnBlend);

    sample.height = std::clamp(static_cast<int>(std::round(height)), 21, kSurvivalWorldHeight - 14);
    sample.dominantRegion = strongestRegion(sample);
    return sample;
}

int TerrainGenerator::heightAt(int x, int z) const
{
    return sampleAt(x, z).height;
}

BlockType TerrainGenerator::baseBlockAt(int x, int y, int z) const
{
    if (!inSurvivalWorldBounds(x, y, z)) {
        return BlockType::Air;
    }
    const int height = heightAt(x, z);
    if (y > height) {
        return y <= kSeaLevel ? BlockType::Water : BlockType::Air;
    }
    const bool beach = height <= kSeaLevel + 2;
    if (y == height) {
        if (!beach && isStarterSurfaceStonePatch(x, z)) {
            return BlockType::Stone;
        }
        return beach ? BlockType::Sand : BlockType::Grass;
    }
    if (beach && y >= height - 2) {
        return BlockType::Sand;
    }
    if (y >= height - 3) {
        return BlockType::Dirt;
    }
    return BlockType::Stone;
}

bool TerrainGenerator::isSpawnProtected(int x, int z) const
{
    const int cx = kSurvivalWorldWidth / 2;
    const int cz = kSurvivalWorldDepth / 2;
    const glm::vec2 delta{static_cast<float>(x - cx), static_cast<float>(z - cz)};
    return glm::length(delta) <= static_cast<float>(kSpawnBuildableRadius);
}

glm::vec3 TerrainGenerator::safeSpawnPosition() const
{
    const int sx = kSurvivalWorldWidth / 2;
    const int sz = kSurvivalWorldDepth / 2;
    return {static_cast<float>(sx) + 0.5f, static_cast<float>(heightAt(sx, sz)) + 1.05f, static_cast<float>(sz) + 0.5f};
}

DecorationGenerator::DecorationGenerator(std::uint32_t seed)
    : seed_(seed ^ 0xdec0deU)
{
}

namespace {

constexpr int kTreeCandidateCellSize = 10;

struct TreeCandidate {
    bool valid = false;
    int x = 0;
    int z = 0;
    int baseY = 0;
    int trunkHeight = 0;
    int canopyRadius = 2;
};

TreeCandidate candidateForCell(int cellX, int cellZ, const TerrainGenerator& terrain, std::uint32_t seed)
{
    const std::uint32_t h = hashCoords(cellX, cellZ, seed);
    TreeCandidate candidate;
    candidate.x = cellX * kTreeCandidateCellSize + 2 + static_cast<int>((h >> 8U) % 6U);
    candidate.z = cellZ * kTreeCandidateCellSize + 2 + static_cast<int>((h >> 14U) % 6U);
    if (!inSurvivalHorizontalBounds(candidate.x, candidate.z) || terrain.isSpawnProtected(candidate.x, candidate.z)) {
        return {};
    }

    const TerrainSample sample = terrain.sampleAt(candidate.x, candidate.z);
    if (sample.dominantRegion == TerrainRegion::Coast || sample.mountains > 0.30f || sample.forestDensity < 0.18f) {
        return {};
    }
    const int ground = sample.height;
    if (ground <= kSeaLevel + 2 || terrain.baseBlockAt(candidate.x, ground, candidate.z) != BlockType::Grass) {
        return {};
    }

    const float probability = lerp(0.04f, 0.46f, sample.forestDensity) * (1.0f - sample.mountains * 0.75f) * (1.0f - sample.coast);
    if (static_cast<float>(h % 1000U) / 1000.0f >= probability) {
        return {};
    }

    candidate.baseY = ground + 1;
    const bool taller = ((h >> 20U) & 3U) == 0U;
    candidate.trunkHeight = taller ? 6 + static_cast<int>((h >> 23U) % 3U) : 4 + static_cast<int>((h >> 23U) % 2U);
    candidate.canopyRadius = taller ? 3 : 2;
    candidate.valid = true;
    return candidate;
}

} // namespace

BlockType DecorationGenerator::decorationAt(int x, int y, int z, const TerrainGenerator& terrain) const
{
    if (!inSurvivalWorldBounds(x, y, z) || terrain.isSpawnProtected(x, z)) {
        return BlockType::Air;
    }

    const int cellX = x / kTreeCandidateCellSize;
    const int cellZ = z / kTreeCandidateCellSize;
    for (int dz = -1; dz <= 1; ++dz) {
        for (int dx = -1; dx <= 1; ++dx) {
            const TreeCandidate tree = candidateForCell(cellX + dx, cellZ + dz, terrain, seed_);
            if (!tree.valid) {
                continue;
            }
            if (x == tree.x && z == tree.z && y >= tree.baseY && y < tree.baseY + tree.trunkHeight) {
                return BlockType::Log;
            }
            const int canopyCenterY = tree.baseY + tree.trunkHeight;
            const int dy = std::abs(y - canopyCenterY);
            const int adx = std::abs(x - tree.x);
            const int adz = std::abs(z - tree.z);
            if (dy <= 2 && adx <= tree.canopyRadius && adz <= tree.canopyRadius && adx + adz + dy <= tree.canopyRadius * 2 + 1) {
                if (!(adx == 0 && adz == 0 && y < canopyCenterY)) {
                    return BlockType::Leaves;
                }
            }
        }
    }

    const TerrainSample sample = terrain.sampleAt(x, z);
    const int ground = sample.height;
    if (ground > kSeaLevel + 1 && y == ground + 1 && terrain.baseBlockAt(x, ground, z) == BlockType::Grass &&
        isValidPlantSupport(terrain.baseBlockAt(x, ground, z)) && !hasTreeCandidateNear(x, z, terrain)) {
        const std::uint32_t h = hashCoords(x, z, seed_ ^ 0x51a7U);
        const float local = static_cast<float>(h % 1000U) / 1000.0f;
        const std::uint32_t patch = hashCoords(x / 5, z / 5, seed_ ^ 0xf10aU);
        const float vegetation = sample.vegetationDensity * (1.0f - sample.coast) * (1.0f - sample.mountains * 0.85f);
        const std::uint32_t berryPatch = hashCoords(x / 7, z / 7, seed_ ^ 0xb337U);
        const float berrySuitability = std::max(sample.forest, sample.plains) * (1.0f - sample.coast) * (1.0f - sample.mountains * 0.75f);
        if ((berryPatch % 53U) == 0U && local < std::min(0.50f, berrySuitability * 0.75f)) {
            return BlockType::Berries;
        }
        if ((patch % 37U) == 0U && local < 0.55f) {
            return ((patch >> 8U) & 1U) == 0U ? BlockType::FlowerRed : BlockType::FlowerYellow;
        }
        if ((patch % 91U) == 0U && local < 0.35f) {
            return BlockType::Wheat;
        }
        if (local < vegetation * 0.32f) {
            return BlockType::TallGrass;
        }
    }
    return BlockType::Air;
}
void DecorationGenerator::collectColumnDecorations(int x, int z, const TerrainGenerator& terrain, std::vector<std::pair<int, BlockType>>& out) const
{
    out.clear();
    if (!inSurvivalHorizontalBounds(x, z) || terrain.isSpawnProtected(x, z)) {
        return;
    }

    std::array<BlockType, kSurvivalWorldHeight> column{};
    column.fill(BlockType::Air);

    const int cellX = x / kTreeCandidateCellSize;
    const int cellZ = z / kTreeCandidateCellSize;
    for (int dz = -1; dz <= 1; ++dz) {
        for (int dx = -1; dx <= 1; ++dx) {
            const TreeCandidate tree = candidateForCell(cellX + dx, cellZ + dz, terrain, seed_);
            if (!tree.valid) {
                continue;
            }
            if (x == tree.x && z == tree.z) {
                const int minY = std::max(0, tree.baseY);
                const int maxY = std::min(kSurvivalWorldHeight, tree.baseY + tree.trunkHeight);
                for (int y = minY; y < maxY; ++y) {
                    if (column[static_cast<std::size_t>(y)] == BlockType::Air) {
                        column[static_cast<std::size_t>(y)] = BlockType::Log;
                    }
                }
            }

            const int canopyCenterY = tree.baseY + tree.trunkHeight;
            const int adx = std::abs(x - tree.x);
            const int adz = std::abs(z - tree.z);
            if (adx > tree.canopyRadius || adz > tree.canopyRadius) {
                continue;
            }
            const int minY = std::max(0, canopyCenterY - 2);
            const int maxY = std::min(kSurvivalWorldHeight - 1, canopyCenterY + 2);
            for (int y = minY; y <= maxY; ++y) {
                const int dy = std::abs(y - canopyCenterY);
                if (dy <= 2 && adx + adz + dy <= tree.canopyRadius * 2 + 1 && !(adx == 0 && adz == 0 && y < canopyCenterY) &&
                    column[static_cast<std::size_t>(y)] == BlockType::Air) {
                    column[static_cast<std::size_t>(y)] = BlockType::Leaves;
                }
            }
        }
    }

    const TerrainSample sample = terrain.sampleAt(x, z);
    const int ground = sample.height;
    const int plantY = ground + 1;
    if (plantY > 0 && plantY < kSurvivalWorldHeight && ground > kSeaLevel + 1 && terrain.baseBlockAt(x, ground, z) == BlockType::Grass &&
        isValidPlantSupport(terrain.baseBlockAt(x, ground, z)) && !hasTreeCandidateNear(x, z, terrain) && column[static_cast<std::size_t>(plantY)] == BlockType::Air) {
        const std::uint32_t h = hashCoords(x, z, seed_ ^ 0x51a7U);
        const float local = static_cast<float>(h % 1000U) / 1000.0f;
        const std::uint32_t patch = hashCoords(x / 5, z / 5, seed_ ^ 0xf10aU);
        const float vegetation = sample.vegetationDensity * (1.0f - sample.coast) * (1.0f - sample.mountains * 0.85f);
        const std::uint32_t berryPatch = hashCoords(x / 7, z / 7, seed_ ^ 0xb337U);
        const float berrySuitability = std::max(sample.forest, sample.plains) * (1.0f - sample.coast) * (1.0f - sample.mountains * 0.75f);
        if ((berryPatch % 53U) == 0U && local < std::min(0.50f, berrySuitability * 0.75f)) {
            column[static_cast<std::size_t>(plantY)] = BlockType::Berries;
        } else if ((patch % 37U) == 0U && local < 0.55f) {
            column[static_cast<std::size_t>(plantY)] = ((patch >> 8U) & 1U) == 0U ? BlockType::FlowerRed : BlockType::FlowerYellow;
        } else if ((patch % 91U) == 0U && local < 0.35f) {
            column[static_cast<std::size_t>(plantY)] = BlockType::Wheat;
        } else if (local < vegetation * 0.32f) {
            column[static_cast<std::size_t>(plantY)] = BlockType::TallGrass;
        }
    }

    for (int y = 0; y < kSurvivalWorldHeight; ++y) {
        const BlockType block = column[static_cast<std::size_t>(y)];
        if (block != BlockType::Air) {
            out.push_back({y, block});
        }
    }
}

bool DecorationGenerator::hasTreeCandidateNear(int x, int z, const TerrainGenerator& terrain) const
{
    const int cellX = x / kTreeCandidateCellSize;
    const int cellZ = z / kTreeCandidateCellSize;
    for (int dz = -1; dz <= 1; ++dz) {
        for (int dx = -1; dx <= 1; ++dx) {
            const TreeCandidate tree = candidateForCell(cellX + dx, cellZ + dz, terrain, seed_);
            if (tree.valid && std::abs(tree.x - x) <= 4 && std::abs(tree.z - z) <= 4) {
                return true;
            }
        }
    }
    return false;
}

Chunk::Chunk()
    : blocks_(static_cast<std::size_t>(kChunkWidth * kSurvivalWorldHeight * kChunkDepth), BlockType::Air),
      leafProvenance_(static_cast<std::size_t>(kChunkWidth * kSurvivalWorldHeight * kChunkDepth), LeafProvenance::None)
{
}

Chunk::Chunk(ChunkCoordinate coordinate)
    : coordinate_(coordinate),
      blocks_(static_cast<std::size_t>(kChunkWidth * kSurvivalWorldHeight * kChunkDepth), BlockType::Air),
      leafProvenance_(static_cast<std::size_t>(kChunkWidth * kSurvivalWorldHeight * kChunkDepth), LeafProvenance::None)
{
}

const ChunkCoordinate& Chunk::coordinate() const
{
    return coordinate_;
}

bool Chunk::inLocalBounds(int x, int y, int z) const
{
    return x >= 0 && x < kChunkWidth && y >= 0 && y < kSurvivalWorldHeight && z >= 0 && z < kChunkDepth;
}

BlockType Chunk::getLocal(int x, int y, int z) const
{
    if (!inLocalBounds(x, y, z)) {
        return BlockType::Air;
    }
    return blocks_[index(x, y, z)];
}

LeafProvenance Chunk::leafProvenanceLocal(int x, int y, int z) const
{
    if (!inLocalBounds(x, y, z)) {
        return LeafProvenance::None;
    }
    return leafProvenance_[index(x, y, z)];
}

bool Chunk::setLocal(int x, int y, int z, BlockType block, LeafProvenance leafProvenance)
{
    if (!inLocalBounds(x, y, z)) {
        return false;
    }
    const std::size_t idx = index(x, y, z);
    blocks_[idx] = block;
    leafProvenance_[idx] = block == BlockType::Leaves ? leafProvenance : LeafProvenance::None;
    markDirty();
    return true;
}

ChunkBlockData generateChunkBlockData(ChunkCoordinate coord, const TerrainGenerator& terrain, const DecorationGenerator& decorations)
{
    ChunkBlockData data;
    data.blocks.assign(static_cast<std::size_t>(kChunkWidth * kSurvivalWorldHeight * kChunkDepth), BlockType::Air);
    data.leafProvenance.assign(static_cast<std::size_t>(kChunkWidth * kSurvivalWorldHeight * kChunkDepth), LeafProvenance::None);
    std::vector<std::pair<int, BlockType>> columnDecorations;
    columnDecorations.reserve(16);
    auto localIndex = [](int x, int y, int z) {
        return static_cast<std::size_t>((z * kSurvivalWorldHeight + y) * kChunkWidth + x);
    };

    for (int z = 0; z < kChunkDepth; ++z) {
        for (int x = 0; x < kChunkWidth; ++x) {
            const WorldBlockPosition column = localToWorld(coord, x, 0, z);
            const TerrainSample sample = terrain.sampleAt(column.x, column.z);
            const int height = sample.height;
            const bool beach = height <= kSeaLevel + 2;
            for (int y = 0; y < kSurvivalWorldHeight; ++y) {
                BlockType block = BlockType::Air;
                if (y > height) {
                    block = y <= kSeaLevel ? BlockType::Water : BlockType::Air;
                } else if (y == height) {
                    block = (!beach && isStarterSurfaceStonePatch(column.x, column.z)) ? BlockType::Stone : (beach ? BlockType::Sand : BlockType::Grass);
                } else if (beach && y >= height - 2) {
                    block = BlockType::Sand;
                } else if (y >= height - 3) {
                    block = BlockType::Dirt;
                } else {
                    block = BlockType::Stone;
                }
                data.blocks[localIndex(x, y, z)] = block;
            }

            decorations.collectColumnDecorations(column.x, column.z, terrain, columnDecorations);
            for (const auto& decoration : columnDecorations) {
                const int y = decoration.first;
                if (y < 0 || y >= kSurvivalWorldHeight) {
                    continue;
                }
                const BlockType block = decoration.second;
                const std::size_t idx = localIndex(x, y, z);
                data.blocks[idx] = block;
                data.leafProvenance[idx] = block == BlockType::Leaves ? LeafProvenance::Natural : LeafProvenance::None;
            }
        }
    }
    return data;
}

void Chunk::generate(const TerrainGenerator& terrain, const DecorationGenerator& decorations)
{
    applyGeneratedData(generateChunkBlockData(coordinate_, terrain, decorations));
}

void Chunk::applyGeneratedData(ChunkBlockData data)
{
    if (data.blocks.size() == blocks_.size()) {
        blocks_ = std::move(data.blocks);
    }
    if (data.leafProvenance.size() == leafProvenance_.size()) {
        leafProvenance_ = std::move(data.leafProvenance);
    } else {
        leafProvenance_.assign(blocks_.size(), LeafProvenance::None);
    }
    generated_ = true;
    dirty_ = true;
    opaqueMeshDirty_ = true;
    transparentMeshDirty_ = true;
    ++generationRevision_;
    ++meshRevision_;
}

ChunkBlockData Chunk::blockDataCopy() const
{
    return {blocks_, leafProvenance_};
}
void Chunk::markDirty()
{
    ++meshRevision_;
    dirty_ = true;
    opaqueMeshDirty_ = true;
    transparentMeshDirty_ = true;
}

void Chunk::markMeshesClean(const MeshStats& opaqueStats, const MeshStats& transparentStats, const MeshStats& cutoutStats)
{
    opaqueStats_ = opaqueStats;
    transparentStats_ = transparentStats;
    cutoutStats_ = cutoutStats;
    dirty_ = false;
    opaqueMeshDirty_ = false;
    transparentMeshDirty_ = false;
}

bool Chunk::generated() const { return generated_; }
bool Chunk::dirty() const { return dirty_; }
bool Chunk::opaqueMeshDirty() const { return opaqueMeshDirty_; }
bool Chunk::transparentMeshDirty() const { return transparentMeshDirty_; }
int Chunk::generationRevision() const { return generationRevision_; }
int Chunk::meshRevision() const { return meshRevision_; }
MeshStats Chunk::opaqueMeshStats() const { return opaqueStats_; }
MeshStats Chunk::transparentMeshStats() const { return transparentStats_; }
MeshStats Chunk::cutoutMeshStats() const { return cutoutStats_; }

std::size_t Chunk::index(int x, int y, int z) const
{
    return static_cast<std::size_t>((z * kSurvivalWorldHeight + y) * kChunkWidth + x);
}

ChunkManager::ChunkManager(TerrainGenerator terrain, DecorationGenerator decorations)
    : terrain_(std::move(terrain)), decorations_(std::move(decorations))
{
}

const TerrainGenerator& ChunkManager::terrain() const { return terrain_; }
const DecorationGenerator& ChunkManager::decorations() const { return decorations_; }

std::vector<ChunkCoordinate> ChunkManager::desiredActiveList(const glm::vec3& playerPosition, int renderRadius) const
{
    const int radius = std::clamp(renderRadius, 0, kMaxRenderRadiusChunks);
    const ChunkCoordinate center = worldToChunk(static_cast<int>(std::floor(playerPosition.x)), static_cast<int>(std::floor(playerPosition.z)));
    std::vector<ChunkCoordinate> desired;
    desired.reserve(static_cast<std::size_t>((radius * 2 + 1) * (radius * 2 + 1)));
    for (int z = center.z - radius; z <= center.z + radius; ++z) {
        for (int x = center.x - radius; x <= center.x + radius; ++x) {
            const ChunkCoordinate coord{x, z};
            if (!validChunkCoordinate(coord)) {
                continue;
            }
            const int dx = x - center.x;
            const int dz = z - center.z;
            if (dx * dx + dz * dz <= radius * radius) {
                desired.push_back(coord);
            }
        }
    }
    std::sort(desired.begin(), desired.end(), [center](const ChunkCoordinate& a, const ChunkCoordinate& b) {
        const int adx = a.x - center.x;
        const int adz = a.z - center.z;
        const int bdx = b.x - center.x;
        const int bdz = b.z - center.z;
        const int da = adx * adx + adz * adz;
        const int db = bdx * bdx + bdz * bdz;
        if (da != db) {
            return da < db;
        }
        if (a.z != b.z) {
            return a.z < b.z;
        }
        return a.x < b.x;
    });
    return desired;
}

std::unordered_set<ChunkCoordinate, ChunkCoordinateHash> ChunkManager::desiredActiveSet(const glm::vec3& playerPosition, int renderRadius) const
{
    const std::vector<ChunkCoordinate> desiredList = desiredActiveList(playerPosition, renderRadius);
    std::unordered_set<ChunkCoordinate, ChunkCoordinateHash> desired;
    desired.insert(desiredList.begin(), desiredList.end());
    return desired;
}

int ChunkManager::updateActiveChunks(const glm::vec3& playerPosition, int renderRadius, int generationBudget)
{
    lastStats_.chunksGeneratedLastFrame = 0;
    const std::vector<ChunkCoordinate> desired = desiredActiveList(playerPosition, renderRadius);
    lastStats_.activeChunkTargets = static_cast<int>(desired.size());
    for (const ChunkCoordinate& coord : desired) {
        if (chunks_.find(coord) == chunks_.end()) {
            enqueueChunkIfNeeded(coord, generationQueue_, queuedGeneration_);
        }
    }

    const int budget = std::max(0, generationBudget);
    int generated = 0;
    while (!generationQueue_.empty() && generated < budget) {
        const ChunkCoordinate coord = generationQueue_.front();
        generationQueue_.erase(generationQueue_.begin());
        queuedGeneration_.erase(coord);
        if (!validChunkCoordinate(coord) || chunks_.find(coord) != chunks_.end()) {
            continue;
        }
        ensureChunk(coord);
        ++generated;
    }
    lastStats_.chunksGeneratedLastFrame = generated;
    lastStats_.generationQueueSize = static_cast<int>(generationQueue_.size());
    return generated;
}

int ChunkManager::unloadOutside(const glm::vec3& playerPosition, int retentionRadius)
{
    const int radius = std::max(0, retentionRadius);
    const ChunkCoordinate center = worldToChunk(static_cast<int>(std::floor(playerPosition.x)), static_cast<int>(std::floor(playerPosition.z)));
    int unloaded = 0;
    for (auto it = chunks_.begin(); it != chunks_.end();) {
        const int dx = it->first.x - center.x;
        const int dz = it->first.z - center.z;
        if (dx * dx + dz * dz > radius * radius) {
            queuedDirty_.erase(it->first);
            queuedGeneration_.erase(it->first);
            it = chunks_.erase(it);
            ++unloaded;
        } else {
            ++it;
        }
    }
    dirtyQueue_.erase(std::remove_if(dirtyQueue_.begin(), dirtyQueue_.end(), [this](ChunkCoordinate coord) {
        if (findChunk(coord) == nullptr) {
            queuedDirty_.erase(coord);
            return true;
        }
        return false;
    }), dirtyQueue_.end());
    return unloaded;
}

const Chunk* ChunkManager::findChunk(ChunkCoordinate coord) const
{
    const auto it = chunks_.find(coord);
    return it == chunks_.end() ? nullptr : &it->second;
}

Chunk* ChunkManager::findChunk(ChunkCoordinate coord)
{
    const auto it = chunks_.find(coord);
    return it == chunks_.end() ? nullptr : &it->second;
}

BlockType ChunkManager::getBlock(int x, int y, int z) const
{
    if (!inSurvivalWorldBounds(x, y, z)) {
        return BlockType::Air;
    }
    const WorldBlockPosition key{x, y, z};
    const auto mod = modifications_.find(key);
    if (mod != modifications_.end()) {
        return mod->second;
    }
    const ChunkCoordinate coord = worldToChunk(x, z);
    const Chunk* chunk = findChunk(coord);
    if (chunk != nullptr) {
        const glm::ivec3 local = worldToLocal(x, y, z);
        return chunk->getLocal(local.x, local.y, local.z);
    }
    return sampleGeneratedBlock(x, y, z);
}

BlockType ChunkManager::sampleGeneratedBlock(int x, int y, int z) const
{
    if (!inSurvivalWorldBounds(x, y, z)) {
        return BlockType::Air;
    }
    const WorldBlockPosition key{x, y, z};
    const auto mod = modifications_.find(key);
    if (mod != modifications_.end()) {
        return mod->second;
    }
    BlockType block = terrain_.baseBlockAt(x, y, z);
    const BlockType decoration = decorations_.decorationAt(x, y, z, terrain_);
    if (decoration != BlockType::Air) {
        block = decoration;
    }
    return block;
}

bool ChunkManager::setBlock(int x, int y, int z, BlockType block)
{
    LeafProvenance provenance = LeafProvenance::None;
    if (block == BlockType::Leaves) {
        provenance = LeafProvenance::PlayerPlaced;
    }
    return setBlockInternal(x, y, z, block, provenance, true);
}

LeafProvenance ChunkManager::leafProvenanceAt(int x, int y, int z) const
{
    if (!inSurvivalWorldBounds(x, y, z)) {
        return LeafProvenance::None;
    }
    const WorldBlockPosition key{x, y, z};
    const auto overrideIt = leafProvenanceOverrides_.find(key);
    if (overrideIt != leafProvenanceOverrides_.end()) {
        return overrideIt->second;
    }
    const ChunkCoordinate coord = worldToChunk(x, z);
    if (const Chunk* chunk = findChunk(coord)) {
        const glm::ivec3 local = worldToLocal(x, y, z);
        return chunk->leafProvenanceLocal(local.x, local.y, local.z);
    }
    return sampleGeneratedBlock(x, y, z) == BlockType::Leaves ? LeafProvenance::Natural : LeafProvenance::None;
}

void ChunkManager::enqueuePlantSupportCheck(WorldBlockPosition position)
{
    if (!inSurvivalWorldBounds(position.x, position.y, position.z)) {
        return;
    }
    if (queuedPlantSupport_.insert(position).second) {
        plantSupportQueue_.push_back(position);
    }
}

int ChunkManager::processPlantSupport(ItemEntitySystem* items, int budget)
{
    const int limit = std::max(0, budget);
    int processed = 0;
    while (!plantSupportQueue_.empty() && processed < limit) {
        const WorldBlockPosition position = plantSupportQueue_.front();
        plantSupportQueue_.erase(plantSupportQueue_.begin());
        queuedPlantSupport_.erase(position);
        ++processed;
        const BlockType plant = getBlock(position.x, position.y, position.z);
        if (!isSupportDependentPlant(plant)) {
            continue;
        }
        const BlockType support = getBlock(position.x, position.y - 1, position.z);
        if (isValidPlantSupport(support)) {
            continue;
        }
        ItemStack drop = dropStackForPlant(plant, hashCoords3(position.x, position.y, position.z, terrain_.seed()));
        (void)setBlockInternal(position.x, position.y, position.z, BlockType::Air, LeafProvenance::None, false);
        if (items != nullptr && !drop.isEmpty()) {
            (void)items->spawn(drop, glm::vec3{position.x + 0.5f, position.y + 0.35f, position.z + 0.5f});
        }
        enqueuePlantSupportCheck({position.x, position.y + 1, position.z});
    }
    lastStats_.plantChecksLastFrame = processed;
    lastStats_.plantSupportQueueSize = static_cast<int>(plantSupportQueue_.size());
    return processed;
}

void ChunkManager::enqueueLeafChecksNear(WorldBlockPosition position)
{
    for (int z = position.z - kLeafLogSupportRadius; z <= position.z + kLeafLogSupportRadius; ++z) {
        for (int y = position.y - kLeafLogSupportRadius; y <= position.y + kLeafLogSupportRadius; ++y) {
            for (int x = position.x - kLeafLogSupportRadius; x <= position.x + kLeafLogSupportRadius; ++x) {
                if (!inSurvivalWorldBounds(x, y, z)) {
                    continue;
                }
                const WorldBlockPosition leaf{x, y, z};
                if (getBlock(x, y, z) == BlockType::Leaves && leafProvenanceAt(x, y, z) == LeafProvenance::Natural && queuedLeafChecks_.insert(leaf).second) {
                    leafCheckQueue_.push_back(leaf);
                }
            }
        }
    }
}

bool ChunkManager::naturalLeafHasLogSupport(WorldBlockPosition position) const
{
    if (getBlock(position.x, position.y, position.z) != BlockType::Leaves || leafProvenanceAt(position.x, position.y, position.z) != LeafProvenance::Natural) {
        return false;
    }
    for (int z = position.z - kLeafLogSupportRadius; z <= position.z + kLeafLogSupportRadius; ++z) {
        for (int y = position.y - kLeafLogSupportRadius; y <= position.y + kLeafLogSupportRadius; ++y) {
            for (int x = position.x - kLeafLogSupportRadius; x <= position.x + kLeafLogSupportRadius; ++x) {
                if (!inSurvivalWorldBounds(x, y, z)) {
                    continue;
                }
                const int dx = x - position.x;
                const int dy = y - position.y;
                const int dz = z - position.z;
                if (dx * dx + dy * dy + dz * dz > kLeafLogSupportRadius * kLeafLogSupportRadius) {
                    continue;
                }
                if (getBlock(x, y, z) == BlockType::Log) {
                    return true;
                }
            }
        }
    }
    return false;
}

int ChunkManager::processLeafDecay(ItemEntitySystem* items, float deltaSeconds, int budget)
{
    const int limit = std::max(0, budget);
    const auto started = std::chrono::steady_clock::now();
    auto withinBudget = [&started]() {
        return std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now() - started).count() < 0.75f;
    };
    int processed = 0;
    while (!leafCheckQueue_.empty() && processed < limit && withinBudget()) {
        const WorldBlockPosition position = leafCheckQueue_.front();
        leafCheckQueue_.erase(leafCheckQueue_.begin());
        queuedLeafChecks_.erase(position);
        ++processed;
        if (getBlock(position.x, position.y, position.z) != BlockType::Leaves || leafProvenanceAt(position.x, position.y, position.z) != LeafProvenance::Natural) {
            pendingLeafDecay_.erase(position);
            continue;
        }
        if (naturalLeafHasLogSupport(position)) {
            pendingLeafDecay_.erase(position);
            continue;
        }
        pendingLeafDecay_.try_emplace(position, 0.75f);
    }

    const float dt = std::max(0.0f, deltaSeconds);
    for (auto it = pendingLeafDecay_.begin(); it != pendingLeafDecay_.end() && processed < limit && withinBudget();) {
        it->second -= dt;
        if (it->second > 0.0f) {
            ++it;
            continue;
        }
        const WorldBlockPosition position = it->first;
        it = pendingLeafDecay_.erase(it);
        ++processed;
        if (getBlock(position.x, position.y, position.z) != BlockType::Leaves || leafProvenanceAt(position.x, position.y, position.z) != LeafProvenance::Natural) {
            continue;
        }
        if (naturalLeafHasLogSupport(position)) {
            continue;
        }
        const bool dropsLeaf = (hashCoords3(position.x, position.y, position.z, terrain_.seed() ^ 0x1ea5U) % 16U) == 0U;
        (void)setBlockInternal(position.x, position.y, position.z, BlockType::Air, LeafProvenance::None, false);
        if (items != nullptr && dropsLeaf) {
            (void)items->spawn(ItemStack::withDefaultDurability(ItemId::LeavesBlock, 1), glm::vec3{position.x + 0.5f, position.y + 0.45f, position.z + 0.5f});
        }
    }
    lastStats_.leafChecksLastFrame = processed;
    lastStats_.leafDecayQueueSize = static_cast<int>(leafCheckQueue_.size() + pendingLeafDecay_.size());
    return processed;
}

void ChunkManager::markDirty(ChunkCoordinate coord)
{
    if (!validChunkCoordinate(coord)) {
        return;
    }
    if (Chunk* chunk = findChunk(coord)) {
        chunk->markDirty();
    }
    enqueueChunkIfNeeded(coord, dirtyQueue_, queuedDirty_);
}

std::vector<ChunkCoordinate> ChunkManager::takeDirtyChunks(int maxCount)
{
    std::vector<ChunkCoordinate> result;
    const int limit = std::max(0, maxCount);
    while (!dirtyQueue_.empty() && static_cast<int>(result.size()) < limit) {
        const ChunkCoordinate coord = dirtyQueue_.front();
        dirtyQueue_.erase(dirtyQueue_.begin());
        queuedDirty_.erase(coord);
        if (findChunk(coord) != nullptr) {
            result.push_back(coord);
        }
    }
    lastStats_.remeshQueueSize = static_cast<int>(dirtyQueue_.size());
    return result;
}

ChunkManagerStats ChunkManager::stats() const
{
    ChunkManagerStats stats = lastStats_;
    stats.loadedChunks = static_cast<int>(chunks_.size());
    stats.storedModifications = static_cast<int>(modifications_.size());
    stats.generationQueueSize = static_cast<int>(generationQueue_.size());
    stats.remeshQueueSize = static_cast<int>(dirtyQueue_.size());
    stats.plantSupportQueueSize = static_cast<int>(plantSupportQueue_.size());
    stats.leafDecayQueueSize = static_cast<int>(leafCheckQueue_.size() + pendingLeafDecay_.size());
    for (const auto& entry : chunks_) {
        if (entry.second.dirty()) {
            ++stats.dirtyChunks;
        }
    }
    return stats;
}

const std::unordered_map<ChunkCoordinate, Chunk, ChunkCoordinateHash>& ChunkManager::loadedChunks() const
{
    return chunks_;
}

const std::unordered_map<WorldBlockPosition, BlockType, WorldBlockPositionHash>& ChunkManager::modifications() const
{
    return modifications_;
}

bool ChunkManager::applyGeneratedChunkData(ChunkCoordinate coord, ChunkBlockData data, const std::vector<WorldBlockPosition>& supportPlants)
{
    if (!validChunkCoordinate(coord)) {
        return false;
    }
    auto [it, inserted] = chunks_.emplace(coord, Chunk{coord});
    Chunk& chunk = it->second;
    chunk.applyGeneratedData(std::move(data));

    for (const auto& mod : modifications_) {
        const WorldBlockPosition& pos = mod.first;
        if (worldToChunk(pos.x, pos.z) != coord) {
            continue;
        }
        const glm::ivec3 local = worldToLocal(pos.x, pos.y, pos.z);
        LeafProvenance provenance = LeafProvenance::None;
        if (mod.second == BlockType::Leaves) {
            const auto provenanceIt = leafProvenanceOverrides_.find(pos);
            provenance = provenanceIt == leafProvenanceOverrides_.end() ? LeafProvenance::PlayerPlaced : provenanceIt->second;
        }
        (void)chunk.setLocal(local.x, local.y, local.z, mod.second, provenance);
    }

    for (const WorldBlockPosition& plant : supportPlants) {
        enqueuePlantSupportCheck(plant);
    }
    enqueueChunkIfNeeded(coord, dirtyQueue_, queuedDirty_);
    lastStats_.generationQueueSize = static_cast<int>(generationQueue_.size());
    lastStats_.remeshQueueSize = static_cast<int>(dirtyQueue_.size());
    return inserted || chunk.generated();
}

std::optional<ChunkMeshSnapshot> ChunkManager::buildMeshSnapshot(ChunkCoordinate coord) const
{
    const Chunk* chunk = findChunk(coord);
    if (chunk == nullptr || !chunk->generated()) {
        return std::nullopt;
    }
    ChunkMeshSnapshot snapshot;
    snapshot.coord = coord;
    snapshot.data = chunk->blockDataCopy();
    snapshot.terrain = terrain_;
    snapshot.decorations = decorations_;
    const int minX = coord.x * kChunkWidth - 1;
    const int maxX = coord.x * kChunkWidth + kChunkWidth;
    const int minZ = coord.z * kChunkDepth - 1;
    const int maxZ = coord.z * kChunkDepth + kChunkDepth;
    for (const auto& mod : modifications_) {
        const WorldBlockPosition& pos = mod.first;
        if (pos.x < minX || pos.x > maxX || pos.z < minZ || pos.z > maxZ) {
            continue;
        }
        LeafProvenance provenance = LeafProvenance::None;
        if (mod.second == BlockType::Leaves) {
            const auto provenanceIt = leafProvenanceOverrides_.find(pos);
            provenance = provenanceIt == leafProvenanceOverrides_.end() ? LeafProvenance::PlayerPlaced : provenanceIt->second;
        }
        snapshot.modifications.push_back({pos, mod.second, provenance});
    }
    return snapshot;
}

int ChunkManager::meshRevisionFor(ChunkCoordinate coord) const
{
    const Chunk* chunk = findChunk(coord);
    return chunk == nullptr ? -1 : chunk->meshRevision();
}
Chunk& ChunkManager::ensureChunk(ChunkCoordinate coord)
{
    if (!validChunkCoordinate(coord)) {
        throw std::out_of_range("Chunk coordinate outside bounded world.");
    }
    auto [it, inserted] = chunks_.emplace(coord, Chunk{coord});
    Chunk& chunk = it->second;
    if (inserted || !chunk.generated()) {
        chunk.generate(terrain_, decorations_);
        for (const auto& mod : modifications_) {
            const WorldBlockPosition& pos = mod.first;
            if (worldToChunk(pos.x, pos.z) == coord) {
                const glm::ivec3 local = worldToLocal(pos.x, pos.y, pos.z);
                LeafProvenance provenance = LeafProvenance::None;
                if (mod.second == BlockType::Leaves) {
                    const auto provenanceIt = leafProvenanceOverrides_.find(pos);
                    provenance = provenanceIt == leafProvenanceOverrides_.end() ? LeafProvenance::PlayerPlaced : provenanceIt->second;
                }
                (void)chunk.setLocal(local.x, local.y, local.z, mod.second, provenance);
            }
        }
        for (int z = 0; z < kChunkDepth; ++z) {
            for (int x = 0; x < kChunkWidth; ++x) {
                for (int y = 1; y < kSurvivalWorldHeight; ++y) {
                    const WorldBlockPosition plant = localToWorld(coord, x, y, z);
                    if (isSupportDependentPlant(chunk.getLocal(x, y, z))) {
                        enqueuePlantSupportCheck(plant);
                    }
                }
            }
        }
        markDirty(coord);
    }
    return chunk;
}

void ChunkManager::markEdgeNeighboursDirty(int x, int z, ChunkCoordinate owner)
{
    const glm::ivec3 local = worldToLocal(x, 0, z);
    if (local.x == 0) {
        markDirty({owner.x - 1, owner.z});
    }
    if (local.x == kChunkWidth - 1) {
        markDirty({owner.x + 1, owner.z});
    }
    if (local.z == 0) {
        markDirty({owner.x, owner.z - 1});
    }
    if (local.z == kChunkDepth - 1) {
        markDirty({owner.x, owner.z + 1});
    }
}

bool ChunkManager::validChunkCoordinate(ChunkCoordinate coord) const
{
    return coord.x >= 0 && coord.x < kHorizontalChunkCount && coord.z >= 0 && coord.z < kHorizontalChunkCount;
}

bool ChunkManager::setBlockInternal(int x, int y, int z, BlockType block, LeafProvenance leafProvenance, bool enqueueDependencies)
{
    if (!inSurvivalWorldBounds(x, y, z)) {
        return false;
    }
    if (isSupportDependentPlant(block) && !isValidPlantSupport(getBlock(x, y - 1, z))) {
        return false;
    }
    const BlockType previous = getBlock(x, y, z);
    const LeafProvenance previousProvenance = previous == BlockType::Leaves ? leafProvenanceAt(x, y, z) : LeafProvenance::None;
    const LeafProvenance storedProvenance = block == BlockType::Leaves ? leafProvenance : LeafProvenance::None;
    if (previous == block && previousProvenance == storedProvenance) {
        return false;
    }

    const WorldBlockPosition key{x, y, z};
    modifications_[key] = block;
    if (block == BlockType::Leaves) {
        leafProvenanceOverrides_[key] = storedProvenance == LeafProvenance::None ? LeafProvenance::PlayerPlaced : storedProvenance;
    } else {
        leafProvenanceOverrides_.erase(key);
    }

    const ChunkCoordinate coord = worldToChunk(x, z);
    if (Chunk* chunk = findChunk(coord)) {
        const glm::ivec3 local = worldToLocal(x, y, z);
        const LeafProvenance chunkProvenance = block == BlockType::Leaves ? leafProvenanceOverrides_[key] : LeafProvenance::None;
        (void)chunk->setLocal(local.x, local.y, local.z, block, chunkProvenance);
    }
    markDirty(coord);
    markEdgeNeighboursDirty(x, z, coord);

    if (enqueueDependencies) {
        enqueuePlantSupportCheck({x, y + 1, z});
        if (isSupportDependentPlant(previous)) {
            enqueuePlantSupportCheck({x, y + 1, z});
        }
        if (previous == BlockType::Log || block == BlockType::Log) {
            enqueueLeafChecksNear(key);
        }
    }
    return true;
}

void ChunkManager::enqueueChunkIfNeeded(ChunkCoordinate coord,
                                        std::vector<ChunkCoordinate>& queue,
                                        std::unordered_set<ChunkCoordinate, ChunkCoordinateHash>& queuedSet)
{
    if (!validChunkCoordinate(coord)) {
        return;
    }
    if (queuedSet.insert(coord).second) {
        queue.push_back(coord);
    }
}
namespace {

struct FaceDefinition {
    glm::ivec3 normal;
    std::array<glm::vec3, 4> corners;
};

const std::array<FaceDefinition, 6>& survivalFaces()
{
    static const std::array<FaceDefinition, 6> faces{{
        {{1, 0, 0}, {{{1, 0, 0}, {1, 1, 0}, {1, 1, 1}, {1, 0, 1}}}},
        {{-1, 0, 0}, {{{0, 0, 0}, {0, 0, 1}, {0, 1, 1}, {0, 1, 0}}}},
        {{0, 1, 0}, {{{0, 1, 0}, {0, 1, 1}, {1, 1, 1}, {1, 1, 0}}}},
        {{0, -1, 0}, {{{0, 0, 0}, {1, 0, 0}, {1, 0, 1}, {0, 0, 1}}}},
        {{0, 0, 1}, {{{0, 0, 1}, {1, 0, 1}, {1, 1, 1}, {0, 1, 1}}}},
        {{0, 0, -1}, {{{0, 0, 0}, {0, 1, 0}, {1, 1, 0}, {1, 0, 0}}}},
    }};
    return faces;
}

std::array<glm::vec2, 4> survivalAtlasUvs(AtlasTile tile)
{
    const float tileWidth = 1.0f / static_cast<float>(kAtlasTileCount);
    const float minU = static_cast<float>(tile) * tileWidth;
    const float maxU = minU + tileWidth;
    return {{{minU, 0.0f}, {minU, 1.0f}, {maxU, 1.0f}, {maxU, 0.0f}}};
}

void appendSurvivalFace(MeshData& mesh, const glm::vec3& block, const FaceDefinition& face, AtlasTile tile, float topScale = 1.0f)
{
    const auto uvs = survivalAtlasUvs(tile);
    const std::uint32_t base = static_cast<std::uint32_t>(mesh.vertices.size());
    for (std::size_t i = 0; i < face.corners.size(); ++i) {
        glm::vec3 corner = face.corners[i];
        if (corner.y > 0.5f) {
            corner.y *= topScale;
        }
        mesh.vertices.push_back({block + corner, glm::vec3{face.normal}, uvs[i]});
    }
    mesh.indices.insert(mesh.indices.end(), {base, base + 1U, base + 2U, base, base + 2U, base + 3U});
    ++mesh.stats.visibleFaceCount;
}

void appendPlantQuad(MeshData& mesh, const glm::vec3& block, AtlasTile tile, bool diagonal)
{
    const auto uvs = survivalAtlasUvs(tile);
    const std::uint32_t base = static_cast<std::uint32_t>(mesh.vertices.size());
    const float inset = 0.08f;
    std::array<glm::vec3, 4> corners{};
    if (diagonal) {
        corners = {{{inset, 0.0f, inset}, {inset, 1.0f, inset}, {1.0f - inset, 1.0f, 1.0f - inset}, {1.0f - inset, 0.0f, 1.0f - inset}}};
    } else {
        corners = {{{1.0f - inset, 0.0f, inset}, {1.0f - inset, 1.0f, inset}, {inset, 1.0f, 1.0f - inset}, {inset, 0.0f, 1.0f - inset}}};
    }
    for (std::size_t i = 0; i < corners.size(); ++i) {
        mesh.vertices.push_back({block + corners[i], {0.0f, 1.0f, 0.0f}, uvs[i]});
    }
    mesh.indices.insert(mesh.indices.end(), {base, base + 1U, base + 2U, base, base + 2U, base + 3U,
                                             base + 2U, base + 1U, base, base + 3U, base + 2U, base});
    mesh.stats.visibleFaceCount += 2;
}

bool shouldDrawFace(BlockType current, BlockType neighbour)
{
    const BlockDefinition& currentDef = BlockRegistry::get(current);
    const BlockDefinition& nextDef = BlockRegistry::get(neighbour);
    if (neighbour == BlockType::Air || nextDef.replaceable) {
        return true;
    }
    if (current == BlockType::Water && neighbour == BlockType::Water) {
        return false;
    }
    if (currentDef.opaque && !nextDef.opaque) {
        return true;
    }
    if (!currentDef.opaque && neighbour == BlockType::Air) {
        return true;
    }
    if (currentDef.alphaCutout && neighbour != current) {
        return !nextDef.opaque;
    }
    if (currentDef.transparent && neighbour != current) {
        return !nextDef.opaque;
    }
    return false;
}

BlockType snapshotBlockAt(const ChunkMeshSnapshot& snapshot, int x, int y, int z)
{
    if (!inSurvivalWorldBounds(x, y, z)) {
        return BlockType::Air;
    }
    const ChunkCoordinate coord = worldToChunk(x, z);
    if (coord == snapshot.coord) {
        const glm::ivec3 local = worldToLocal(x, y, z);
        if (local.x >= 0 && local.x < kChunkWidth && local.y >= 0 && local.y < kSurvivalWorldHeight && local.z >= 0 && local.z < kChunkDepth) {
            const std::size_t idx = static_cast<std::size_t>((local.z * kSurvivalWorldHeight + local.y) * kChunkWidth + local.x);
            if (idx < snapshot.data.blocks.size()) {
                return snapshot.data.blocks[idx];
            }
        }
    }
    for (const ChunkModificationSnapshot& mod : snapshot.modifications) {
        if (mod.position.x == x && mod.position.y == y && mod.position.z == z) {
            return mod.block;
        }
    }
    BlockType block = snapshot.terrain.baseBlockAt(x, y, z);
    const BlockType decoration = snapshot.decorations.decorationAt(x, y, z, snapshot.terrain);
    if (decoration != BlockType::Air) {
        block = decoration;
    }
    return block;
}

} // namespace

LayeredMeshData ChunkMeshBuilder::build(const ChunkManager& chunks, ChunkCoordinate coord)
{
    const std::optional<ChunkMeshSnapshot> snapshot = chunks.buildMeshSnapshot(coord);
    return snapshot ? build(*snapshot) : LayeredMeshData{};
}

LayeredMeshData ChunkMeshBuilder::build(const ChunkMeshSnapshot& snapshot)
{
    LayeredMeshData result;
    for (int z = 0; z < kChunkDepth; ++z) {
        for (int y = 0; y < kSurvivalWorldHeight; ++y) {
            for (int x = 0; x < kChunkWidth; ++x) {
                const WorldBlockPosition world = localToWorld(snapshot.coord, x, y, z);
                const BlockType block = snapshotBlockAt(snapshot, world.x, world.y, world.z);
                if (block == BlockType::Air) {
                    continue;
                }
                const BlockDefinition& def = BlockRegistry::get(block);
                const glm::vec3 worldPos{static_cast<float>(world.x), static_cast<float>(world.y), static_cast<float>(world.z)};
                if (def.renderShape == RenderShape::CrossedPlant) {
                    appendPlantQuad(result.cutout, worldPos, def.textureTiles[0], true);
                    appendPlantQuad(result.cutout, worldPos, def.textureTiles[0], false);
                    continue;
                }
                MeshData& target = BlockRegistry::layer(block) == MeshLayer::Transparent ? result.transparent :
                                   (BlockRegistry::layer(block) == MeshLayer::Cutout ? result.cutout : result.opaque);
                for (const FaceDefinition& face : survivalFaces()) {
                    const int nx = world.x + face.normal.x;
                    const int ny = world.y + face.normal.y;
                    const int nz = world.z + face.normal.z;
                    const BlockType neighbour = snapshotBlockAt(snapshot, nx, ny, nz);
                    if (shouldDrawFace(block, neighbour)) {
                        appendSurvivalFace(target, worldPos, face, BlockRegistry::tileForFace(block, face.normal), def.renderShape == RenderShape::Liquid ? 0.88f : 1.0f);
                    }
                }
            }
        }
    }
    result.opaque.stats.vertexCount = static_cast<std::uint32_t>(result.opaque.vertices.size());
    result.opaque.stats.indexCount = static_cast<std::uint32_t>(result.opaque.indices.size());
    result.transparent.stats.vertexCount = static_cast<std::uint32_t>(result.transparent.vertices.size());
    result.transparent.stats.indexCount = static_cast<std::uint32_t>(result.transparent.indices.size());
    result.cutout.stats.vertexCount = static_cast<std::uint32_t>(result.cutout.vertices.size());
    result.cutout.stats.indexCount = static_cast<std::uint32_t>(result.cutout.indices.size());
    return result;
}

namespace {

int sign(float value)
{
    if (value > 0.0f) {
        return 1;
    }
    if (value < 0.0f) {
        return -1;
    }
    return 0;
}

float firstBoundary(float origin, int cell, int step, float direction)
{
    if (step > 0) {
        return (static_cast<float>(cell + 1) - origin) / direction;
    }
    if (step < 0) {
        return (origin - static_cast<float>(cell)) / -direction;
    }
    return std::numeric_limits<float>::infinity();
}

float deltaBoundary(float direction)
{
    if (std::abs(direction) <= kEpsilon) {
        return std::numeric_limits<float>::infinity();
    }
    return std::abs(1.0f / direction);
}

} // namespace

ChunkRaycastHit raycastChunks(const ChunkManager& chunks, const glm::vec3& origin, const glm::vec3& direction, float maxDistance)
{
    ChunkRaycastHit result;
    if (maxDistance <= 0.0f || glm::length(direction) <= kEpsilon) {
        return result;
    }
    const glm::vec3 dir = glm::normalize(direction);
    glm::ivec3 cell{static_cast<int>(std::floor(origin.x)), static_cast<int>(std::floor(origin.y)), static_cast<int>(std::floor(origin.z))};
    glm::ivec3 previous = cell;
    if (!inSurvivalWorldBounds(cell.x, cell.y, cell.z)) {
        return result;
    }
    if (BlockRegistry::isCollidable(chunks.getBlock(cell.x, cell.y, cell.z))) {
        result.hit = true;
        result.voxel = {cell.x, cell.y, cell.z};
        result.previousEmpty = result.voxel;
        return result;
    }
    const glm::ivec3 step{sign(dir.x), sign(dir.y), sign(dir.z)};
    glm::vec3 tMax{firstBoundary(origin.x, cell.x, step.x, dir.x), firstBoundary(origin.y, cell.y, step.y, dir.y), firstBoundary(origin.z, cell.z, step.z, dir.z)};
    const glm::vec3 tDelta{deltaBoundary(dir.x), deltaBoundary(dir.y), deltaBoundary(dir.z)};
    float distance = 0.0f;
    glm::ivec3 normal{0};
    while (distance <= maxDistance) {
        previous = cell;
        if (tMax.x <= tMax.y && tMax.x <= tMax.z) {
            cell.x += step.x;
            distance = tMax.x;
            tMax.x += tDelta.x;
            normal = {-step.x, 0, 0};
        } else if (tMax.y <= tMax.z) {
            cell.y += step.y;
            distance = tMax.y;
            tMax.y += tDelta.y;
            normal = {0, -step.y, 0};
        } else {
            cell.z += step.z;
            distance = tMax.z;
            tMax.z += tDelta.z;
            normal = {0, 0, -step.z};
        }
        if (distance > maxDistance || !inSurvivalWorldBounds(cell.x, cell.y, cell.z)) {
            break;
        }
        if (BlockRegistry::isCollidable(chunks.getBlock(cell.x, cell.y, cell.z))) {
            result.hit = true;
            result.voxel = {cell.x, cell.y, cell.z};
            result.previousEmpty = {previous.x, previous.y, previous.z};
            result.normal = normal;
            result.distance = distance;
            return result;
        }
    }
    return result;
}

void MiningController::reset()
{
    target_.reset();
    progressSeconds_ = 0.0f;
    requiredSeconds_ = 0.0f;
}

float MiningController::durationFor(BlockType block, const ItemStack& tool) const
{
    const BlockDefinition& blockDef = BlockRegistry::get(block);
    if (block == BlockType::Air || blockDef.hardness <= 0.0f) {
        return 0.0f;
    }
    float multiplier = 1.0f;
    const ItemDefinition& itemDef = ItemRegistry::get(tool.id);
    if (!tool.isEmpty() && itemDef.tool.category == blockDef.preferredTool && tierAtLeast(itemDef.tool.tier, blockDef.minimumTier)) {
        multiplier = itemDef.tool.miningMultiplier;
    } else if (blockDef.preferredTool != ToolCategory::None) {
        multiplier = 0.45f;
    }
    return std::clamp(blockDef.hardness / multiplier, 0.10f, 4.00f);
}

bool MiningController::canHarvest(BlockType block, const ItemStack& tool) const
{
    const BlockDefinition& blockDef = BlockRegistry::get(block);
    if (blockDef.droppedItem == ItemId::None) {
        return false;
    }
    if (blockDef.minimumTier == ToolTier::Hand || blockDef.preferredTool == ToolCategory::None) {
        return true;
    }
    const ItemDefinition& itemDef = ItemRegistry::get(tool.id);
    return !tool.isEmpty() && itemDef.tool.category == blockDef.preferredTool && tierAtLeast(itemDef.tool.tier, blockDef.minimumTier);
}

bool MiningController::update(bool held, const std::optional<WorldBlockPosition>& target, BlockType block, const ItemStack& tool, float deltaSeconds)
{
    if (!held || !target || block == BlockType::Air) {
        reset();
        return false;
    }
    if (!target_ || !(*target_ == *target)) {
        target_ = target;
        progressSeconds_ = 0.0f;
        requiredSeconds_ = durationFor(block, tool);
    }
    progressSeconds_ += std::max(0.0f, deltaSeconds);
    if (requiredSeconds_ <= 0.0f || progressSeconds_ >= requiredSeconds_) {
        reset();
        return true;
    }
    (void)kMiningTickSoundInterval;
    return false;
}

int MiningController::crackStage() const
{
    if (!target_ || requiredSeconds_ <= 0.0f) {
        return -1;
    }
    return std::clamp(static_cast<int>((progressSeconds_ / requiredSeconds_) * 10.0f), 0, 9);
}

float MiningController::progress01() const
{
    if (!target_ || requiredSeconds_ <= 0.0f) {
        return 0.0f;
    }
    return std::clamp(progressSeconds_ / requiredSeconds_, 0.0f, 1.0f);
}

std::optional<WorldBlockPosition> MiningController::target() const
{
    return target_;
}

int HealthComponent::health() const { return health_; }
bool HealthComponent::alive() const { return health_ > 0; }
float HealthComponent::damageAnimationSeconds() const { return damageAnimationSeconds_; }

bool HealthComponent::damage(int amount, const std::string& source)
{
    if (amount <= 0 || invulnerabilitySeconds_ > 0.0f || !alive()) {
        return false;
    }
    health_ = std::max(0, health_ - amount);
    invulnerabilitySeconds_ = 0.65f;
    damageAnimationSeconds_ = 0.35f;
    if (health_ == 0) {
        lastDeathCause_ = source;
        respawn();
    }
    return true;
}

void HealthComponent::heal(int amount)
{
    if (amount > 0) {
        health_ = std::min(kMaxHealth, health_ + amount);
    }
}

void HealthComponent::update(float deltaSeconds)
{
    const float dt = std::max(0.0f, deltaSeconds);
    invulnerabilitySeconds_ = std::max(0.0f, invulnerabilitySeconds_ - dt);
    damageAnimationSeconds_ = std::max(0.0f, damageAnimationSeconds_ - dt);
}

void HealthComponent::respawn()
{
    health_ = kMaxHealth;
    invulnerabilitySeconds_ = 0.0f;
    damageAnimationSeconds_ = 0.0f;
}

const std::string& HealthComponent::lastDeathCause() const
{
    return lastDeathCause_;
}

int HungerComponent::hunger() const { return hunger_; }
float HungerComponent::exhaustion() const { return exhaustion_; }
bool HungerComponent::canSprint() const { return hunger_ > 6; }

void HungerComponent::addExhaustion(float amount)
{
    exhaustion_ += std::max(0.0f, amount);
    while (exhaustion_ >= kHungerExhaustionThreshold) {
        exhaustion_ -= kHungerExhaustionThreshold;
        hunger_ = std::max(0, hunger_ - 1);
    }
}

void HungerComponent::eat(const ItemDefinition& food, HealthComponent& health)
{
    if (!food.edible) {
        return;
    }
    hunger_ = std::min(kMaxHunger, hunger_ + food.hungerRestored);
    if (food.healthEffect > 0) {
        health.heal(food.healthEffect);
    }
}

void HungerComponent::update(float deltaSeconds, HealthComponent& health)
{
    const float dt = std::max(0.0f, deltaSeconds);
    if (hunger_ >= 18 && health.health() < HealthComponent::kMaxHealth) {
        regenerationTimer_ += dt;
        if (regenerationTimer_ >= kRegenerationIntervalSeconds) {
            regenerationTimer_ = 0.0f;
            health.heal(1);
            addExhaustion(1.0f);
        }
    } else {
        regenerationTimer_ = 0.0f;
    }

    if (hunger_ == 0) {
        starvationTimer_ += dt;
        if (starvationTimer_ >= kStarvationIntervalSeconds) {
            starvationTimer_ = 0.0f;
            (void)health.damage(1, "starvation");
        }
    } else {
        starvationTimer_ = 0.0f;
    }
}

void HungerComponent::restoreSafeMinimum()
{
    hunger_ = std::max(hunger_, 8);
    exhaustion_ = 0.0f;
}

void FallDamageTracker::update(bool grounded, float verticalDelta, HealthComponent& health)
{
    if (!grounded && verticalDelta < 0.0f) {
        fallDistance_ += -verticalDelta;
    }
    if (grounded && !wasGrounded_) {
        if (fallDistance_ > kSafeFallDistance) {
            const int damageAmount = static_cast<int>(std::floor(fallDistance_ - kSafeFallDistance));
            (void)health.damage(std::max(1, damageAmount), "fall");
        }
        fallDistance_ = 0.0f;
    }
    if (grounded && wasGrounded_) {
        fallDistance_ = 0.0f;
    }
    wasGrounded_ = grounded;
}

float FallDamageTracker::fallDistance() const
{
    return fallDistance_;
}

bool ItemEntitySystem::spawn(ItemStack stack, const glm::vec3& position, const glm::vec3& velocity, float pickupDelaySeconds)
{
    if (stack.isEmpty()) {
        return false;
    }
    for (ItemEntity& entity : entities_) {
        if (entity.alive && entity.stack.canMergeWith(stack) && glm::distance(entity.position, position) < 2.0f) {
            entity.stack.addFrom(stack);
            entity.pickupDelaySeconds = std::min(entity.pickupDelaySeconds, std::max(0.0f, pickupDelaySeconds));
            if (stack.isEmpty()) {
                return true;
            }
        }
    }
    if (activeCount() >= kMaxActiveItemEntities) {
        std::cerr << "VoxelWorld warning: item entity cap reached; drop rejected.\n";
        return false;
    }
    entities_.push_back({nextId_++, stack, position, velocity, std::max(0.0f, pickupDelaySeconds), 0.0f, 0.0f, 0.0f, true});
    return true;
}

void ItemEntitySystem::update(const ChunkManager& chunks, Inventory& inventory, const glm::vec3& playerPosition, float deltaSeconds)
{
    const float dt = std::max(0.0f, deltaSeconds);
    for (ItemEntity& entity : entities_) {
        if (!entity.alive) {
            continue;
        }
        entity.ageSeconds += dt;
        entity.pickupDelaySeconds = std::max(0.0f, entity.pickupDelaySeconds - dt);
        entity.bobPhase += dt * 3.0f;
        const glm::vec3 playerDelta = entity.position - playerPosition;
        const float playerDistanceSq = glm::dot(playerDelta, playerDelta);
        if (entity.ageSeconds >= kItemDespawnSeconds) {
            entity.alive = false;
            continue;
        }
        if (playerDistanceSq > kDistantItemUpdateDistanceSq) {
            entity.distantUpdateTimer = std::max(0.0f, entity.distantUpdateTimer - dt);
            if (entity.distantUpdateTimer > 0.0f) {
                continue;
            }
            entity.distantUpdateTimer = kDistantItemUpdateIntervalSeconds + static_cast<float>(entity.id % 5U) * 0.05f;
        } else {
            entity.distantUpdateTimer = 0.0f;
        }

        entity.velocity.y -= 18.0f * dt;
        entity.position += entity.velocity * dt;
        const int bx = static_cast<int>(std::floor(entity.position.x));
        const int by = static_cast<int>(std::floor(entity.position.y - 0.05f));
        const int bz = static_cast<int>(std::floor(entity.position.z));
        const int ground = chunks.terrain().heightAt(bx, bz);
        if (ground >= 0 && entity.position.y < static_cast<float>(ground) + 1.05f) {
            entity.position.y = static_cast<float>(ground) + 1.05f;
            entity.velocity.y = 0.0f;
        } else if (BlockRegistry::isCollidable(chunks.getBlock(bx, by, bz))) {
            entity.position.y = static_cast<float>(by + 1) + 0.05f;
            entity.velocity.y = 0.0f;
        }
        const glm::vec3 pickupDelta = entity.position - playerPosition;
        if (entity.pickupDelaySeconds <= 0.0f && glm::dot(pickupDelta, pickupDelta) <= 1.45f * 1.45f) {
            const ItemId itemId = entity.stack.id;
            const int requested = entity.stack.count;
            ItemStack leftover = inventory.addStack(entity.stack);
            const int remaining = leftover.isEmpty() ? 0 : leftover.count;
            const int accepted = std::max(0, requested - remaining);
            entity.stack = leftover;
            if (accepted > 0) {
                static auto nextPickupLog = std::chrono::steady_clock::time_point{};
                const auto now = std::chrono::steady_clock::now();
                if (now >= nextPickupLog) {
                    std::cerr << "[pickup] item=" << static_cast<int>(itemId)
                              << " requested=" << requested
                              << " accepted=" << accepted
                              << " remaining=" << remaining
                              << " revision=" << inventory.revision() << '\n';
                    nextPickupLog = now + std::chrono::milliseconds(250);
                }
            } else if (requested > 0) {
                static auto nextFullLog = std::chrono::steady_clock::time_point{};
                const auto now = std::chrono::steady_clock::now();
                if (now >= nextFullLog) {
                    std::cerr << "[pickup] inventory-full item=" << static_cast<int>(itemId)
                              << " remaining=" << requested << '\n';
                    nextFullLog = now + std::chrono::milliseconds(750);
                }
            }
            if (entity.stack.isEmpty()) {
                entity.alive = false;
            }
        }
    }

    mergeTimerSeconds_ -= dt;
    if (mergeTimerSeconds_ <= 0.0f) {
        mergeNearbyEntities();
        mergeTimerSeconds_ = kItemMergeIntervalSeconds;
    }
    entities_.erase(std::remove_if(entities_.begin(), entities_.end(), [](const ItemEntity& entity) { return !entity.alive || entity.stack.isEmpty(); }), entities_.end());
}

void ItemEntitySystem::mergeNearbyEntities()
{
    const float cellSize = kItemMergeRadius;
    const float radiusSq = kItemMergeRadius * kItemMergeRadius;
    auto cellCoord = [cellSize](float value) {
        return static_cast<int>(std::floor(value / cellSize));
    };
    auto cellKey = [](int x, int y, int z) {
        return (static_cast<std::int64_t>(x) * 73856093LL) ^
               (static_cast<std::int64_t>(y) * 19349663LL) ^
               (static_cast<std::int64_t>(z) * 83492791LL);
    };

    std::unordered_map<std::int64_t, std::vector<std::size_t>> cells;
    cells.reserve(entities_.size());
    for (std::size_t i = 0; i < entities_.size(); ++i) {
        const ItemEntity& entity = entities_[i];
        if (!entity.alive || entity.stack.isEmpty()) {
            continue;
        }
        const int cx = cellCoord(entity.position.x);
        const int cy = cellCoord(entity.position.y);
        const int cz = cellCoord(entity.position.z);
        cells[cellKey(cx, cy, cz)].push_back(i);
    }

    for (std::size_t i = 0; i < entities_.size(); ++i) {
        ItemEntity& a = entities_[i];
        if (!a.alive || a.stack.isEmpty() || a.stack.remainingCapacity() <= 0) {
            continue;
        }
        const int cx = cellCoord(a.position.x);
        const int cy = cellCoord(a.position.y);
        const int cz = cellCoord(a.position.z);
        for (int dz = -1; dz <= 1; ++dz) {
            for (int dy = -1; dy <= 1; ++dy) {
                for (int dx = -1; dx <= 1; ++dx) {
                    const auto it = cells.find(cellKey(cx + dx, cy + dy, cz + dz));
                    if (it == cells.end()) {
                        continue;
                    }
                    for (const std::size_t j : it->second) {
                        if (j <= i) {
                            continue;
                        }
                        ItemEntity& b = entities_[j];
                        if (!b.alive || b.stack.isEmpty() || !a.stack.canMergeWith(b.stack)) {
                            continue;
                        }
                        const glm::vec3 delta = a.position - b.position;
                        if (glm::dot(delta, delta) > radiusSq) {
                            continue;
                        }
                        (void)a.stack.addFrom(b.stack);
                        if (b.stack.isEmpty()) {
                            b.alive = false;
                        }
                        if (a.stack.remainingCapacity() <= 0) {
                            break;
                        }
                    }
                }
            }
        }
    }
}

std::optional<ItemEntityTarget> ItemEntitySystem::nearestAlongRay(const glm::vec3& origin, const glm::vec3& direction, float maxDistance) const
{
    if (glm::length(direction) <= kEpsilon) {
        return std::nullopt;
    }
    const glm::vec3 dir = glm::normalize(direction);
    const float radiusSq = kItemTargetRadius * kItemTargetRadius;
    std::optional<ItemEntityTarget> best;
    for (const ItemEntity& entity : entities_) {
        if (!entity.alive || entity.stack.isEmpty()) {
            continue;
        }
        const glm::vec3 toItem = entity.position - origin;
        const float along = glm::dot(toItem, dir);
        if (along < 0.0f || along > maxDistance) {
            continue;
        }
        const glm::vec3 closest = origin + dir * along;
        const glm::vec3 offRay = entity.position - closest;
        if (glm::dot(offRay, offRay) > radiusSq) {
            continue;
        }
        if (!best || along < best->distance) {
            best = ItemEntityTarget{entity.id, entity.stack, along};
        }
    }
    return best;
}

const std::vector<ItemEntity>& ItemEntitySystem::entities() const
{
    return entities_;
}

int ItemEntitySystem::activeCount() const
{
    return static_cast<int>(std::count_if(entities_.begin(), entities_.end(), [](const ItemEntity& entity) { return entity.alive; }));
}

AnimalManager::AnimalManager(std::uint32_t seed)
    : seed_(seed ^ 0xa11a1U)
{
}

void AnimalManager::spawnForLoadedChunks(const ChunkManager& chunks, const glm::vec3& playerPosition)
{
    ensureStarterPopulation(chunks, playerPosition);
    if (!starterPopulationAttempted_) {
        return;
    }
    int queuedThisFrame = 0;
    for (const auto& entry : chunks.loadedChunks()) {
        if (static_cast<int>(animals_.size()) >= kMaxActiveAnimals || queuedThisFrame >= kMaxAnimalSpawnChunkChecksPerFrame) {
            break;
        }
        if (!alreadySpawned(entry.first) && queuedSpawnChunks_.insert(entry.first).second) {
            spawnQueue_.push_back(entry.first);
            ++queuedThisFrame;
        }
    }
    int processed = 0;
    while (!spawnQueue_.empty() && processed < kMaxAnimalSpawnChunkChecksPerFrame && static_cast<int>(animals_.size()) < kMaxActiveAnimals) {
        const ChunkCoordinate coord = spawnQueue_.front();
        spawnQueue_.erase(spawnQueue_.begin());
        queuedSpawnChunks_.erase(coord);
        (void)trySpawnInChunk(chunks, coord, playerPosition);
        ++processed;
    }
}

void AnimalManager::update(const ChunkManager& chunks, ItemEntitySystem& items, const glm::vec3& playerPosition, float deltaSeconds)
{
    const float dt = std::max(0.0f, deltaSeconds);
    for (Animal& animal : animals_) {
        animal.invulnerabilityTimer = std::max(0.0f, animal.invulnerabilityTimer - dt);
        animal.hurtTimer = std::max(0.0f, animal.hurtTimer - dt);
        animal.hitFlashRemaining = std::max(0.0f, animal.hitFlashRemaining - dt);
        animal.hitRecoilRemaining = std::max(0.0f, animal.hitRecoilRemaining - dt);
        if (animal.state == AnimalState::Dead) {
            if (!animal.dropsSpawned) {
                for (const ItemStack& drop : dropsFor(animal.type, animal.randomState)) {
                    (void)items.spawn(drop, animal.position, {0.0f, 2.2f, 0.0f});
                }
                animal.dropsSpawned = true;
            }
            animal.deathTimer += dt;
            continue;
        }

        animal.aiDecisionTimer -= dt;
        if (animal.aiDecisionTimer <= 0.0f) {
            animal.aiDecisionTimer = kAnimalDecisionIntervalSeconds;
            animal.stateTimer -= kAnimalDecisionIntervalSeconds;
            if (animal.state == AnimalState::Hurt && animal.hurtTimer <= 0.0f) {
                animal.state = AnimalState::Flee;
                animal.stateTimer = 2.0f;
            }
            if (animal.stateTimer <= 0.0f) {
                if (animal.state == AnimalState::Idle) {
                    animal.state = AnimalState::Wander;
                    animal.randomState = hash32(animal.randomState ^ static_cast<std::uint32_t>(animal.id * 2654435761ULL));
                    const float angle = static_cast<float>(animal.randomState % 628U) / 100.0f;
                    animal.wanderDirection = glm::normalize(glm::vec3{std::cos(angle), 0.0f, std::sin(angle)});
                    animal.stateTimer = 1.5f + static_cast<float>((animal.randomState >> 8U) % 200U) / 100.0f;
                } else {
                    animal.state = AnimalState::Idle;
                    animal.stateTimer = 1.0f;
                }
            }
        }

        glm::vec3 desired{0.0f};
        if (animal.state == AnimalState::Wander) {
            desired = animal.wanderDirection * 1.0f;
        } else if (animal.state == AnimalState::Flee) {
            glm::vec3 away = animal.position - playerPosition;
            away.y = 0.0f;
            if (glm::length(away) <= kEpsilon) {
                away = animal.facing;
            }
            desired = glm::normalize(away) * 2.5f;
        }
        if (animal.hitRecoilRemaining > 0.0f) {
            desired *= 0.25f;
        }
        animal.velocity.x = desired.x + animal.knockbackVelocity.x;
        animal.velocity.z = desired.z + animal.knockbackVelocity.z;
        animal.velocity.y -= 18.0f * dt;
        glm::vec3 next = animal.position + animal.velocity * dt;
        next.x = std::clamp(next.x, 1.0f, static_cast<float>(kSurvivalWorldWidth - 2));
        next.z = std::clamp(next.z, 1.0f, static_cast<float>(kSurvivalWorldDepth - 2));
        const int ground = chunks.terrain().heightAt(static_cast<int>(next.x), static_cast<int>(next.z));
        if (next.y <= static_cast<float>(ground + 1)) {
            next.y = static_cast<float>(ground + 1);
            animal.velocity.y = 0.0f;
        }
        const int bodyX = static_cast<int>(std::floor(next.x));
        const int bodyZ = static_cast<int>(std::floor(next.z));
        const float animalHeight = animal.type == AnimalType::Chicken ? 0.8f : 1.25f;
        const int bodyY = static_cast<int>(std::floor(next.y + 0.15f));
        const int headY = static_cast<int>(std::floor(next.y + animalHeight - 0.05f));
        const BlockType foot = chunks.getBlock(bodyX, ground, bodyZ);
        const bool bodyBlocked = BlockRegistry::isCollidable(chunks.getBlock(bodyX, bodyY, bodyZ)) ||
                                 (headY != bodyY && BlockRegistry::isCollidable(chunks.getBlock(bodyX, headY, bodyZ)));
        if (foot == BlockType::Water || bodyBlocked) {
            animal.wanderDirection = -animal.wanderDirection;
            animal.state = AnimalState::Idle;
            animal.stateTimer = 0.5f;
            animal.velocity.x = 0.0f;
            animal.velocity.z = 0.0f;
            animal.knockbackVelocity.x = 0.0f;
            animal.knockbackVelocity.z = 0.0f;
        } else {
            animal.position = next;
        }
        const float knockbackDecay = std::exp(-kAnimalKnockbackDecayPerSecond * dt);
        animal.knockbackVelocity.x *= knockbackDecay;
        animal.knockbackVelocity.z *= knockbackDecay;
        if (glm::length(glm::vec2{animal.knockbackVelocity.x, animal.knockbackVelocity.z}) < 0.03f) {
            animal.knockbackVelocity.x = 0.0f;
            animal.knockbackVelocity.z = 0.0f;
        }
        if (glm::length(desired) > kEpsilon) {
            animal.facing = glm::normalize(glm::vec3{desired.x, 0.0f, desired.z});
        }
        animal.bounds = {{animal.position.x - 0.35f, animal.position.y, animal.position.z - 0.35f},
                         {animal.position.x + 0.35f, animal.position.y + (animal.type == AnimalType::Chicken ? 0.8f : 1.25f), animal.position.z + 0.35f}};
    }
    const float retentionDistance = static_cast<float>((kDefaultRenderRadiusChunks + kRetentionExtraChunks + 4) * kChunkWidth);
    animals_.erase(std::remove_if(animals_.begin(), animals_.end(), [playerPosition, retentionDistance](const Animal& animal) {
        if (animal.state == AnimalState::Dead && animal.deathTimer > 1.5f) {
            return true;
        }
        const glm::vec2 delta{animal.position.x - playerPosition.x, animal.position.z - playerPosition.z};
        return glm::length(delta) > retentionDistance;
    }), animals_.end());
}

bool AnimalManager::attack(std::uint64_t id, int damage, const glm::vec3& attackerPosition)
{
    Animal* animal = findAnimal(id);
    if (animal == nullptr || animal->state == AnimalState::Dead || animal->invulnerabilityTimer > 0.0f) {
        return false;
    }
    const int appliedDamage = std::max(1, damage);
    animal->health = std::max(0, animal->health - appliedDamage);
    animal->invulnerabilityTimer = kAnimalDamageInvulnerabilitySeconds;
    animal->hurtTimer = kAnimalHitFlashSeconds;
    animal->hitFlashRemaining = kAnimalHitFlashSeconds;
    animal->hitRecoilRemaining = kAnimalHitRecoilSeconds;
    animal->state = animal->health == 0 ? AnimalState::Dead : AnimalState::Hurt;
    animal->stateTimer = animal->hitRecoilRemaining;
    glm::vec3 away = animal->position - attackerPosition;
    away.y = 0.0f;
    if (glm::length(away) <= kEpsilon) {
        away = glm::length(animal->facing) > kEpsilon ? animal->facing : glm::vec3{1.0f, 0.0f, 0.0f};
    }
    const glm::vec3 direction = glm::normalize(away);
    animal->lastHitDirection = direction;
    const float damageBonus = std::min(1.0f, static_cast<float>(appliedDamage) * 0.08f);
    animal->knockbackVelocity += direction * (kAnimalKnockbackHorizontalImpulse + damageBonus);
    animal->velocity.y = std::max(animal->velocity.y, kAnimalKnockbackUpwardImpulse);
    return true;
}

std::vector<ItemStack> AnimalManager::dropsFor(AnimalType type, std::uint32_t randomState) const
{
    switch (type) {
    case AnimalType::Sheep:
        return {ItemStack::withDefaultDurability(ItemId::RawMutton, 1 + static_cast<int>(hash32(randomState ^ 0x51eeU) % 2U)),
                ItemStack::withDefaultDurability(ItemId::Wool, 1)};
    case AnimalType::Cow:
        return {ItemStack::withDefaultDurability(ItemId::RawBeef, 1 + static_cast<int>(hash32(randomState ^ 0xc0aaU) % 3U))};
    case AnimalType::Chicken:
        return {ItemStack::withDefaultDurability(ItemId::RawChicken, 1),
                ItemStack::withDefaultDurability(ItemId::Feather, 1 + static_cast<int>(hash32(randomState ^ 0xfea7U) % 2U))};
    }
    return {};
}

const std::vector<Animal>& AnimalManager::animals() const { return animals_; }
std::vector<Animal>& AnimalManager::animals() { return animals_; }

Animal* AnimalManager::findAnimal(std::uint64_t id)
{
    auto it = std::find_if(animals_.begin(), animals_.end(), [id](const Animal& animal) { return animal.id == id; });
    return it == animals_.end() ? nullptr : &(*it);
}

const Animal* AnimalManager::findAnimal(std::uint64_t id) const
{
    auto it = std::find_if(animals_.begin(), animals_.end(), [id](const Animal& animal) { return animal.id == id; });
    return it == animals_.end() ? nullptr : &(*it);
}

AnimalSpawnSummary AnimalManager::nearbyStarterPopulation() const
{
    return starterPopulation_;
}

std::vector<AnimalRenderInstance> AnimalManager::renderInstances(const glm::vec3& cameraPosition, float maxDistance) const
{
    std::vector<AnimalRenderInstance> instances;
    const float maxDistanceSq = maxDistance * maxDistance;
    for (const Animal& animal : animals_) {
        if (animal.state == AnimalState::Dead) {
            continue;
        }
        const glm::vec3 delta = animal.position - cameraPosition;
        if (glm::dot(delta, delta) > maxDistanceSq) {
            continue;
        }
        glm::vec3 scale{0.72f, 0.72f, 0.72f};
        if (animal.type == AnimalType::Cow) {
            scale = {0.95f, 0.90f, 0.95f};
        } else if (animal.type == AnimalType::Chicken) {
            scale = {0.42f, 0.52f, 0.42f};
        }
        const float flashStrength = std::clamp(animal.hitFlashRemaining / kAnimalHitFlashSeconds, 0.0f, 1.0f);
        const float recoilStrength = std::clamp(animal.hitRecoilRemaining / kAnimalHitRecoilSeconds, 0.0f, 1.0f);
        instances.push_back({animal.id, animal.type, animal.position, scale, animal.hurtTimer > 0.0f, animal.facing, glm::length(glm::vec2{animal.velocity.x, animal.velocity.z}), flashStrength, recoilStrength, animal.lastHitDirection});
    }
    return instances;
}

void AnimalManager::ensureStarterPopulation(const ChunkManager& chunks, const glm::vec3& playerPosition)
{
    if (starterPopulationAttempted_ || static_cast<int>(animals_.size()) >= kMaxActiveAnimals) {
        return;
    }
    const glm::vec3 spawn = chunks.terrain().safeSpawnPosition();
    const std::array<std::pair<AnimalType, int>, 3> targets{{
        {AnimalType::Sheep, 2},
        {AnimalType::Cow, 2},
        {AnimalType::Chicken, 3},
    }};
    auto acceptedFor = [this](AnimalType type) {
        switch (type) {
        case AnimalType::Sheep:
            return starterPopulation_.sheep;
        case AnimalType::Cow:
            return starterPopulation_.cows;
        case AnimalType::Chicken:
            return starterPopulation_.chickens;
        }
        return 0;
    };

    int attemptsThisFrame = 0;
    while (starterTargetIndex_ < static_cast<int>(targets.size()) && attemptsThisFrame < kMaxStarterAnimalSpawnAttemptsPerFrame && static_cast<int>(animals_.size()) < kMaxActiveAnimals) {
        const auto& target = targets[static_cast<std::size_t>(starterTargetIndex_)];
        if (acceptedFor(target.first) >= target.second || starterAttemptsForCurrentTarget_ >= 192) {
            ++starterTargetIndex_;
            starterAttemptsForCurrentTarget_ = 0;
            continue;
        }

        const int attempt = starterAttemptsForCurrentTarget_++;
        ++attemptsThisFrame;
        const std::uint32_t h = hash32(seed_ ^ static_cast<std::uint32_t>(target.second * 31 + static_cast<int>(target.first) * 971 + attempt * 65537));
        const float angle = static_cast<float>(h % 6283U) / 1000.0f;
        const float radius = 30.0f + static_cast<float>((h >> 12U) % 41U);
        const int x = static_cast<int>(std::round(spawn.x + std::cos(angle) * radius));
        const int z = static_cast<int>(std::round(spawn.z + std::sin(angle) * radius));
        (void)trySpawnAnimalAt(chunks, target.first, x, z, h, playerPosition, true);
    }
    if (starterTargetIndex_ >= static_cast<int>(targets.size())) {
        starterPopulationAttempted_ = true;
    }
}

bool AnimalManager::trySpawnInChunk(const ChunkManager& chunks, ChunkCoordinate coord, const glm::vec3& playerPosition)
{
    if (alreadySpawned(coord)) {
        return false;
    }
    spawnedChunks_.insert(coord);
    const std::uint32_t h = hashCoords(coord.x, coord.z, seed_);
    if ((h % 100U) > 22U) {
        return false;
    }
    const int x = coord.x * kChunkWidth + 2 + static_cast<int>((h >> 8U) % 12U);
    const int z = coord.z * kChunkDepth + 2 + static_cast<int>((h >> 12U) % 12U);
    const AnimalType type = static_cast<AnimalType>((h >> 20U) % 3U);
    return trySpawnAnimalAt(chunks, type, x, z, h, playerPosition, false);
}

bool AnimalManager::trySpawnAnimalAt(const ChunkManager& chunks,
                                     AnimalType type,
                                     int x,
                                     int z,
                                     std::uint32_t randomState,
                                     const glm::vec3& playerPosition,
                                     bool starter)
{
    if (static_cast<int>(animals_.size()) >= kMaxActiveAnimals || !inSurvivalHorizontalBounds(x, z) || chunks.terrain().isSpawnProtected(x, z)) {
        return false;
    }
    const int ground = chunks.terrain().heightAt(x, z);
    if (ground <= kSeaLevel + 1) {
        return false;
    }
    const glm::vec3 position{static_cast<float>(x) + 0.5f, static_cast<float>(ground) + 1.0f, static_cast<float>(z) + 0.5f};
    if (glm::distance(position, playerPosition) < 8.0f) {
        return false;
    }
    if (chunks.getBlock(x, ground, z) != BlockType::Grass || chunks.getBlock(x, ground + 1, z) != BlockType::Air || chunks.getBlock(x, ground + 2, z) != BlockType::Air) {
        return false;
    }
    for (const Animal& existing : animals_) {
        const glm::vec2 delta{existing.position.x - position.x, existing.position.z - position.z};
        if (glm::length(delta) < 2.0f && existing.type == type) {
            return false;
        }
    }
    animals_.push_back(createAnimal(type, position, randomState));
    if (starter) {
        if (type == AnimalType::Sheep) {
            ++starterPopulation_.sheep;
        } else if (type == AnimalType::Cow) {
            ++starterPopulation_.cows;
        } else {
            ++starterPopulation_.chickens;
        }
    }
    return true;
}

bool AnimalManager::alreadySpawned(ChunkCoordinate coord) const
{
    return spawnedChunks_.find(coord) != spawnedChunks_.end();
}

Animal AnimalManager::createAnimal(AnimalType type, const glm::vec3& position, std::uint32_t randomState)
{
    Animal animal;
    animal.id = nextId_++;
    animal.type = type;
    animal.position = position;
    animal.randomState = randomState;
    animal.maxHealth = type == AnimalType::Cow ? 10 : (type == AnimalType::Chicken ? 4 : 8);
    animal.health = animal.maxHealth;
    animal.state = AnimalState::Idle;
    animal.stateTimer = 1.0f;
    animal.bounds = {{position.x - 0.35f, position.y, position.z - 0.35f}, {position.x + 0.35f, position.y + (type == AnimalType::Chicken ? 0.8f : 1.25f), position.z + 0.35f}};
    return animal;
}
namespace {

std::optional<float> intersectRayAabb(const glm::vec3& origin, const glm::vec3& dir, const AABB& box)
{
    float tmin = 0.0f;
    float tmax = std::numeric_limits<float>::max();
    for (int axis = 0; axis < 3; ++axis) {
        if (std::abs(dir[axis]) < kEpsilon) {
            if (origin[axis] < box.min[axis] || origin[axis] > box.max[axis]) {
                return std::nullopt;
            }
            continue;
        }
        const float inv = 1.0f / dir[axis];
        float t1 = (box.min[axis] - origin[axis]) * inv;
        float t2 = (box.max[axis] - origin[axis]) * inv;
        if (t1 > t2) {
            std::swap(t1, t2);
        }
        tmin = std::max(tmin, t1);
        tmax = std::min(tmax, t2);
        if (tmin > tmax) {
            return std::nullopt;
        }
    }
    return tmin;
}

} // namespace

TargetResult selectTarget(const ChunkManager& chunks, const AnimalManager& animals, const glm::vec3& origin, const glm::vec3& direction)
{
    TargetResult result;
    if (glm::length(direction) <= kEpsilon) {
        return result;
    }
    const glm::vec3 dir = glm::normalize(direction);
    float nearestAnimalDistance = std::numeric_limits<float>::max();
    std::uint64_t nearestAnimal = 0;
    for (const Animal& animal : animals.animals()) {
        if (animal.state == AnimalState::Dead) {
            continue;
        }
        const auto hit = intersectRayAabb(origin, dir, animal.bounds);
        if (hit && *hit <= kAnimalAttackReach && *hit < nearestAnimalDistance) {
            nearestAnimalDistance = *hit;
            nearestAnimal = animal.id;
        }
    }
    const ChunkRaycastHit blockHit = raycastChunks(chunks, origin, dir, kSurvivalInteractionDistance);
    if (nearestAnimal != 0 && (!blockHit.hit || nearestAnimalDistance <= blockHit.distance)) {
        result.kind = TargetResult::Kind::Animal;
        result.animalId = nearestAnimal;
        result.distance = nearestAnimalDistance;
        return result;
    }
    if (blockHit.hit) {
        result.kind = TargetResult::Kind::Block;
        result.block = blockHit.voxel;
        result.distance = blockHit.distance;
    }
    return result;
}

TargetResult selectTarget(const ChunkManager& chunks, const AnimalManager& animals, const ItemEntitySystem& items, const glm::vec3& origin, const glm::vec3& direction)
{
    TargetResult result;
    if (glm::length(direction) <= kEpsilon) {
        return result;
    }
    const glm::vec3 dir = glm::normalize(direction);
    const ChunkRaycastHit blockHit = raycastChunks(chunks, origin, dir, kSurvivalInteractionDistance);
    float bestDistance = blockHit.hit ? blockHit.distance : std::numeric_limits<float>::max();
    if (blockHit.hit) {
        result.kind = TargetResult::Kind::Block;
        result.block = blockHit.voxel;
        result.distance = blockHit.distance;
    }

    for (const Animal& animal : animals.animals()) {
        if (animal.state == AnimalState::Dead) {
            continue;
        }
        const auto hit = intersectRayAabb(origin, dir, animal.bounds);
        if (hit && *hit <= kAnimalAttackReach && *hit < bestDistance) {
            bestDistance = *hit;
            result.kind = TargetResult::Kind::Animal;
            result.animalId = animal.id;
            result.itemEntityId = 0;
            result.itemStack = ItemStack::empty();
            result.distance = *hit;
        }
    }

    const std::optional<ItemEntityTarget> item = items.nearestAlongRay(origin, dir, kSurvivalInteractionDistance);
    if (item && item->distance < bestDistance) {
        result.kind = TargetResult::Kind::Item;
        result.block = {};
        result.animalId = 0;
        result.itemEntityId = item->id;
        result.itemStack = item->stack;
        result.distance = item->distance;
    }
    return result;
}

namespace {

std::vector<AudioAssetInfo> buildAudioInfos()
{
    return {
        {"footstep_grass", "footstep_grass.wav", true}, {"footstep_dirt", "footstep_dirt.wav", true}, {"footstep_stone", "footstep_stone.wav", true},
        {"jump", "jump.wav", false}, {"land", "land.wav", false}, {"hurt", "hurt.wav", false}, {"eat", "eat.wav", false},
        {"item_pickup", "item_pickup.wav", false}, {"inventory_open", "inventory_open.wav", false}, {"inventory_close", "inventory_close.wav", false},
        {"dirt_mine", "dirt_mine.wav", true}, {"dirt_break", "dirt_break.wav", true}, {"dirt_place", "dirt_place.wav", true},
        {"stone_mine", "stone_mine.wav", true}, {"stone_break", "stone_break.wav", true}, {"stone_place", "stone_place.wav", true},
        {"wood_mine", "wood_mine.wav", true}, {"wood_break", "wood_break.wav", true}, {"wood_place", "wood_place.wav", true},
        {"leaves_break", "leaves_break.wav", true}, {"leaves_place", "leaves_place.wav", true}, {"sand_break", "sand_break.wav", true}, {"sand_place", "sand_place.wav", true},
        {"glass_break", "glass_break.wav", true}, {"glass_place", "glass_place.wav", true},
        {"sheep_idle", "sheep_idle.wav", true}, {"sheep_hurt", "sheep_hurt.wav", true}, {"cow_idle", "cow_idle.wav", true}, {"cow_hurt", "cow_hurt.wav", true},
        {"chicken_idle", "chicken_idle.wav", true}, {"chicken_hurt", "chicken_hurt.wav", true}, {"slot_click", "slot_click.wav", false},
        {"crafting_result", "crafting_result.wav", false}, {"tool_break", "tool_break.wav", false},
        {"water_enter", "water_enter.wav", false}, {"water_exit", "water_exit.wav", false}, {"water_swim", "water_swim.wav", false}, {"drowning", "drowning.wav", false}
    };
}

} // namespace

struct AudioEngine::Impl {
    ma_engine engine{};
    bool engineInitialized = false;
    bool playbackRequested = false;
    std::string warning;
    std::filesystem::path directory;
    std::unordered_map<std::string, AudioAssetInfo> soundMap;
    std::vector<std::unique_ptr<ma_sound>> activeSounds;

    void prune()
    {
        activeSounds.erase(std::remove_if(activeSounds.begin(), activeSounds.end(), [](const std::unique_ptr<ma_sound>& sound) {
            if (sound == nullptr) {
                return true;
            }
            if (ma_sound_at_end(sound.get())) {
                ma_sound_uninit(sound.get());
                return true;
            }
            return false;
        }), activeSounds.end());
    }
};

AudioEngine::AudioEngine()
    : impl_(std::make_unique<Impl>())
{
}

AudioEngine::~AudioEngine()
{
    shutdown();
}

bool AudioEngine::initialize(const std::filesystem::path& audioDirectory, bool enablePlayback)
{
    shutdown();
    impl_ = std::make_unique<Impl>();
    impl_->directory = audioDirectory;
    for (const AudioAssetInfo& info : buildAudioInfos()) {
        impl_->soundMap.emplace(info.id, info);
        const auto path = audioDirectory / info.relativePath;
        if (!std::filesystem::exists(path) || std::filesystem::file_size(path) == 0U) {
            impl_->warning = "Missing or empty sound asset: " + path.string();
            if (enablePlayback) {
                return false;
            }
        }
    }
    impl_->playbackRequested = enablePlayback;
    if (!enablePlayback) {
        return true;
    }
    if (ma_engine_init(nullptr, &impl_->engine) != MA_SUCCESS) {
        impl_->warning = "miniaudio engine initialization failed; audio disabled.";
        impl_->engineInitialized = false;
        return false;
    }
    impl_->engineInitialized = true;
    return true;
}

void AudioEngine::shutdown()
{
    if (!impl_) {
        return;
    }
    for (auto& sound : impl_->activeSounds) {
        if (sound) {
            ma_sound_uninit(sound.get());
        }
    }
    impl_->activeSounds.clear();
    if (impl_->engineInitialized) {
        ma_engine_uninit(&impl_->engine);
        impl_->engineInitialized = false;
    }
}

bool AudioEngine::enabled() const
{
    return impl_ && impl_->engineInitialized;
}

std::string AudioEngine::lastWarning() const
{
    return impl_ ? impl_->warning : std::string{};
}

int AudioEngine::activeVoices() const
{
    if (!impl_) {
        return 0;
    }
    const_cast<Impl*>(impl_.get())->prune();
    return static_cast<int>(impl_->activeSounds.size());
}

const std::unordered_map<std::string, AudioAssetInfo>& AudioEngine::soundMap() const
{
    return impl_->soundMap;
}

bool AudioEngine::play2D(const std::string& id, float volume)
{
    if (!enabled()) {
        return false;
    }
    impl_->prune();
    if (static_cast<int>(impl_->activeSounds.size()) >= kMaxAudioVoices) {
        return false;
    }
    const auto it = impl_->soundMap.find(id);
    if (it == impl_->soundMap.end()) {
        impl_->warning = "Unknown sound id: " + id;
        return false;
    }
    auto sound = std::make_unique<ma_sound>();
    const auto path = impl_->directory / it->second.relativePath;
    if (ma_sound_init_from_file(&impl_->engine, path.string().c_str(), 0, nullptr, nullptr, sound.get()) != MA_SUCCESS) {
        impl_->warning = "Failed to load sound: " + path.string();
        return false;
    }
    ma_sound_set_spatialization_enabled(sound.get(), MA_FALSE);
    ma_sound_set_volume(sound.get(), std::clamp(volume, 0.0f, 1.0f));
    ma_sound_start(sound.get());
    impl_->activeSounds.push_back(std::move(sound));
    return true;
}

bool AudioEngine::playSpatial(const std::string& id, const glm::vec3& position, const glm::vec3& listener, float volume)
{
    if (!enabled()) {
        return false;
    }
    impl_->prune();
    if (static_cast<int>(impl_->activeSounds.size()) >= kMaxAudioVoices) {
        return false;
    }
    const auto it = impl_->soundMap.find(id);
    if (it == impl_->soundMap.end()) {
        impl_->warning = "Unknown sound id: " + id;
        return false;
    }
    auto sound = std::make_unique<ma_sound>();
    const auto path = impl_->directory / it->second.relativePath;
    if (ma_sound_init_from_file(&impl_->engine, path.string().c_str(), 0, nullptr, nullptr, sound.get()) != MA_SUCCESS) {
        impl_->warning = "Failed to load sound: " + path.string();
        return false;
    }
    const float distance = glm::distance(position, listener);
    const float attenuated = std::clamp(volume / (1.0f + 0.06f * distance * distance), 0.0f, 1.0f);
    ma_sound_set_spatialization_enabled(sound.get(), MA_TRUE);
    ma_sound_set_position(sound.get(), position.x, position.y, position.z);
    ma_sound_set_rolloff(sound.get(), 1.0f);
    ma_sound_set_volume(sound.get(), attenuated);
    ma_sound_start(sound.get());
    impl_->activeSounds.push_back(std::move(sound));
    return true;
}

void AudioEngine::updateListener(const glm::vec3& position, const glm::vec3& forward)
{
    if (!enabled()) {
        return;
    }
    ma_engine_listener_set_position(&impl_->engine, 0, position.x, position.y, position.z);
    ma_engine_listener_set_direction(&impl_->engine, 0, forward.x, forward.y, forward.z);
}

int OxygenComponent::bubbles() const
{
    return static_cast<int>(std::ceil((std::clamp(oxygenSeconds_, 0.0f, kBreathSeconds) / kBreathSeconds) * static_cast<float>(kMaxBubbles)));
}

float OxygenComponent::oxygenSeconds() const
{
    return oxygenSeconds_;
}

bool OxygenComponent::drowning() const
{
    return oxygenSeconds_ <= 0.0f;
}

bool OxygenComponent::visible(bool cameraUnderwater) const
{
    return cameraUnderwater || oxygenSeconds_ < kBreathSeconds;
}

void OxygenComponent::update(bool cameraUnderwater, float deltaSeconds, HealthComponent& health)
{
    const float dt = std::max(0.0f, deltaSeconds);
    if (cameraUnderwater) {
        oxygenSeconds_ = std::max(0.0f, oxygenSeconds_ - dt);
        if (oxygenSeconds_ <= 0.0f) {
            drowningTimer_ += dt;
            while (drowningTimer_ >= kDrowningIntervalSeconds) {
                drowningTimer_ -= kDrowningIntervalSeconds;
                health.damage(2, "drowning");
            }
        } else {
            drowningTimer_ = 0.0f;
        }
    } else {
        oxygenSeconds_ = std::min(kBreathSeconds, oxygenSeconds_ + dt * 2.5f);
        drowningTimer_ = 0.0f;
    }
}

void OxygenComponent::reset()
{
    oxygenSeconds_ = kBreathSeconds;
    drowningTimer_ = 0.0f;
}

bool cameraUnderwaterAt(const ChunkManager& chunks, const glm::vec3& cameraPosition)
{
    const int x = static_cast<int>(std::floor(cameraPosition.x));
    const int y = static_cast<int>(std::floor(cameraPosition.y));
    const int z = static_cast<int>(std::floor(cameraPosition.z));
    if (!inSurvivalWorldBounds(x, y, z)) {
        return false;
    }
    const BlockType block = chunks.getBlock(x, y, z);
    if (block != BlockType::Water) {
        return false;
    }
    return cameraPosition.y <= static_cast<float>(y) + 0.88f;
}

namespace {

constexpr int kUiAtlasTileCount = 32;
constexpr float kUiIconInset = 5.0f;

std::pair<glm::vec2, glm::vec2> uiIconUvs(int tile)
{
    const int clamped = std::clamp(tile, 0, kUiAtlasTileCount - 1);
    const float tileWidth = 1.0f / static_cast<float>(kUiAtlasTileCount);
    const float minU = static_cast<float>(clamped) * tileWidth;
    return {{minU, 0.0f}, {minU + tileWidth, 1.0f}};
}

void pushQuad(std::vector<UiQuad>& quads, glm::vec2 min, glm::vec2 max, glm::vec4 color, UiQuadKind kind = UiQuadKind::Panel)
{
    UiQuad quad;
    quad.min = min;
    quad.max = max;
    quad.color = color;
    quad.kind = kind;
    quads.push_back(quad);
}

void pushIcon(std::vector<UiQuad>& quads, const ItemStack& stack, glm::vec2 min, glm::vec2 max)
{
    if (stack.isEmpty()) {
        return;
    }
    const ItemDefinition& def = ItemRegistry::get(stack.id);
    const auto [uvMin, uvMax] = uiIconUvs(def.iconTile);
    UiQuad icon;
    icon.min = min + glm::vec2{kUiIconInset};
    icon.max = max - glm::vec2{kUiIconInset};
    icon.color = {1.0f, 1.0f, 1.0f, 1.0f};
    icon.uvMin = uvMin;
    icon.uvMax = uvMax;
    icon.textured = true;
    icon.kind = UiQuadKind::Icon;
    quads.push_back(icon);
    if (stack.count > 1) {
        const std::string countText = std::to_string(stack.count);
        const float scale = 1.35f;
        const glm::vec2 size = measureUiText(countText, scale);
        appendUiText(quads, countText, {max.x - size.x - 2.0f, max.y - size.y - 2.0f}, scale, {0.98f, 0.96f, 0.78f, 1.0f}, true);
    }
    if (ItemRegistry::isTool(stack.id)) {
        const int maxDurability = std::max(1, def.tool.maxDurability);
        const float ratio = std::clamp(static_cast<float>(stack.durability) / static_cast<float>(maxDurability), 0.0f, 1.0f);
        pushQuad(quads, {min.x + 4.0f, max.y - 5.0f}, {max.x - 4.0f, max.y - 3.0f}, {0.10f, 0.08f, 0.06f, 0.90f}, UiQuadKind::Bar);
        pushQuad(quads, {min.x + 4.0f, max.y - 5.0f}, {min.x + 4.0f + (max.x - min.x - 8.0f) * ratio, max.y - 3.0f}, {0.28f, 0.92f, 0.35f, 0.95f}, UiQuadKind::Bar);
    }
}

void pushSlot(std::vector<UiQuad>& quads, glm::vec2 min, float size, bool selected, const ItemStack& stack)
{
    const glm::vec2 max = min + glm::vec2{size};
    pushQuad(quads, min, max, selected ? glm::vec4{1.0f, 0.91f, 0.34f, 0.90f} : glm::vec4{0.08f, 0.09f, 0.10f, 0.88f}, UiQuadKind::Slot);
    pushQuad(quads, min + glm::vec2{2.0f}, max - glm::vec2{2.0f}, stack.isEmpty() ? glm::vec4{0.14f, 0.15f, 0.16f, 0.92f} : glm::vec4{0.23f, 0.25f, 0.22f, 0.94f}, UiQuadKind::Slot);
    pushIcon(quads, stack, min, max);
}

void pushDigit(std::vector<UiQuad>& quads, glm::vec2 origin, int digit, float scale, glm::vec4 color)
{
    static constexpr std::array<std::array<const char*, 5>, 10> kDigits{{
        {{"111", "101", "101", "101", "111"}},
        {{"010", "110", "010", "010", "111"}},
        {{"111", "001", "111", "100", "111"}},
        {{"111", "001", "111", "001", "111"}},
        {{"101", "101", "111", "001", "001"}},
        {{"111", "100", "111", "001", "111"}},
        {{"111", "100", "111", "101", "111"}},
        {{"111", "001", "001", "001", "001"}},
        {{"111", "101", "111", "101", "111"}},
        {{"111", "101", "111", "001", "111"}},
    }};
    const int clamped = std::clamp(digit, 0, 9);
    for (int y = 0; y < 5; ++y) {
        for (int x = 0; x < 3; ++x) {
            if (kDigits[static_cast<std::size_t>(clamped)][static_cast<std::size_t>(y)][x] == '1') {
                const glm::vec2 min = origin + glm::vec2{static_cast<float>(x) * scale, static_cast<float>(y) * scale};
                pushQuad(quads, min, min + glm::vec2{scale * 0.82f}, color, UiQuadKind::Text);
            }
        }
    }
}

void pushCounterValue(std::vector<UiQuad>& quads, glm::vec2 origin, int value, glm::vec4 color)
{
    const int clamped = std::clamp(value, 0, 9999);
    int divisor = 1000;
    bool started = false;
    float x = origin.x;
    while (divisor > 0) {
        const int digit = (clamped / divisor) % 10;
        if (digit != 0 || started || divisor == 1) {
            pushDigit(quads, {x, origin.y}, digit, 1.45f, color);
            x += 5.4f;
            started = true;
        }
        divisor /= 10;
    }
}


char32_t decodeNextUtf8(const std::string& text, std::size_t& offset)
{
    const unsigned char lead = static_cast<unsigned char>(text[offset++]);
    if (lead < 0x80U) {
        return static_cast<char32_t>(lead);
    }
    auto continuation = [&text, &offset]() -> unsigned char {
        if (offset >= text.size()) {
            return 0;
        }
        const unsigned char ch = static_cast<unsigned char>(text[offset]);
        if ((ch & 0xc0U) != 0x80U) {
            return 0;
        }
        ++offset;
        return static_cast<unsigned char>(ch & 0x3fU);
    };
    if ((lead & 0xe0U) == 0xc0U) {
        return static_cast<char32_t>(((lead & 0x1fU) << 6U) | continuation());
    }
    if ((lead & 0xf0U) == 0xe0U) {
        return static_cast<char32_t>(((lead & 0x0fU) << 12U) | (continuation() << 6U) | continuation());
    }
    if ((lead & 0xf8U) == 0xf0U) {
        return static_cast<char32_t>(((lead & 0x07U) << 18U) | (continuation() << 12U) | (continuation() << 6U) | continuation());
    }
    return U'?';
}

char32_t normalizeUiGlyph(char32_t ch)
{
    if (ch == U'i') {
        return U'\u0130';
    }
    if (ch >= U'a' && ch <= U'z') {
        return ch - U'a' + U'A';
    }
    switch (ch) {
    case U'\u00E7': return U'\u00C7';
    case U'\u011F': return U'\u011E';
    case U'\u0131': return U'I';
    case U'i': return U'\u0130';
    case U'\u00F6': return U'\u00D6';
    case U'\u015F': return U'\u015E';
    case U'\u00FC': return U'\u00DC';
    default: return ch;
    }
}

std::array<const char*, 7> glyphRows(char32_t ch)
{
    const char32_t glyph = normalizeUiGlyph(ch);
    switch (glyph) {
    case U'0': return {"01110", "10001", "10011", "10101", "11001", "10001", "01110"};
    case U'1': return {"00100", "01100", "00100", "00100", "00100", "00100", "01110"};
    case U'2': return {"01110", "10001", "00001", "00010", "00100", "01000", "11111"};
    case U'3': return {"11110", "00001", "00001", "01110", "00001", "00001", "11110"};
    case U'4': return {"00010", "00110", "01010", "10010", "11111", "00010", "00010"};
    case U'5': return {"11111", "10000", "10000", "11110", "00001", "00001", "11110"};
    case U'6': return {"01110", "10000", "10000", "11110", "10001", "10001", "01110"};
    case U'7': return {"11111", "00001", "00010", "00100", "01000", "01000", "01000"};
    case U'8': return {"01110", "10001", "10001", "01110", "10001", "10001", "01110"};
    case U'9': return {"01110", "10001", "10001", "01111", "00001", "00001", "01110"};
    case U'A': return {"01110", "10001", "10001", "11111", "10001", "10001", "10001"};
    case U'B': return {"11110", "10001", "10001", "11110", "10001", "10001", "11110"};
    case U'C': return {"01111", "10000", "10000", "10000", "10000", "10000", "01111"};
    case U'D': return {"11110", "10001", "10001", "10001", "10001", "10001", "11110"};
    case U'E': return {"11111", "10000", "10000", "11110", "10000", "10000", "11111"};
    case U'F': return {"11111", "10000", "10000", "11110", "10000", "10000", "10000"};
    case U'G': return {"01111", "10000", "10000", "10011", "10001", "10001", "01111"};
    case U'H': return {"10001", "10001", "10001", "11111", "10001", "10001", "10001"};
    case U'I': return {"11111", "00100", "00100", "00100", "00100", "00100", "11111"};
    case U'J': return {"00111", "00010", "00010", "00010", "00010", "10010", "01100"};
    case U'K': return {"10001", "10010", "10100", "11000", "10100", "10010", "10001"};
    case U'L': return {"10000", "10000", "10000", "10000", "10000", "10000", "11111"};
    case U'M': return {"10001", "11011", "10101", "10101", "10001", "10001", "10001"};
    case U'N': return {"10001", "11001", "10101", "10011", "10001", "10001", "10001"};
    case U'O': return {"01110", "10001", "10001", "10001", "10001", "10001", "01110"};
    case U'P': return {"11110", "10001", "10001", "11110", "10000", "10000", "10000"};
    case U'Q': return {"01110", "10001", "10001", "10001", "10101", "10010", "01101"};
    case U'R': return {"11110", "10001", "10001", "11110", "10100", "10010", "10001"};
    case U'S': return {"01111", "10000", "10000", "01110", "00001", "00001", "11110"};
    case U'T': return {"11111", "00100", "00100", "00100", "00100", "00100", "00100"};
    case U'U': return {"10001", "10001", "10001", "10001", "10001", "10001", "01110"};
    case U'V': return {"10001", "10001", "10001", "10001", "10001", "01010", "00100"};
    case U'W': return {"10001", "10001", "10001", "10101", "10101", "10101", "01010"};
    case U'X': return {"10001", "10001", "01010", "00100", "01010", "10001", "10001"};
    case U'Y': return {"10001", "10001", "01010", "00100", "00100", "00100", "00100"};
    case U'Z': return {"11111", "00001", "00010", "00100", "01000", "10000", "11111"};
    case U'\u00C7': return {"01111", "10000", "10000", "10000", "10000", "01111", "00100"};
    case U'\u011E': return {"01010", "00100", "01111", "10000", "10011", "10001", "01111"};
    case U'\u0130': return {"00100", "00000", "11111", "00100", "00100", "00100", "11111"};
    case U'\u00D6': return {"01010", "00000", "01110", "10001", "10001", "10001", "01110"};
    case U'\u015E': return {"01111", "10000", "10000", "01110", "00001", "11110", "00100"};
    case U'\u00DC': return {"01010", "00000", "10001", "10001", "10001", "10001", "01110"};
    case U'/': return {"00001", "00010", "00010", "00100", "01000", "01000", "10000"};
    case U':': return {"00000", "00100", "00100", "00000", "00100", "00100", "00000"};
    case U'-': return {"00000", "00000", "00000", "11111", "00000", "00000", "00000"};
    default: return {"00000", "00000", "00000", "00000", "00000", "00000", "00000"};
    }
}

void appendUiTextGlyphs(std::vector<UiQuad>& quads, const std::string& text, glm::vec2 origin, float scale, glm::vec4 color)
{
    glm::vec2 cursor = origin;
    const float charAdvance = 6.0f * scale;
    const float lineAdvance = 8.0f * scale;
    for (std::size_t offset = 0; offset < text.size();) {
        const char32_t ch = decodeNextUtf8(text, offset);
        if (ch == U'\n') {
            cursor.x = origin.x;
            cursor.y += lineAdvance;
            continue;
        }
        if (ch == U' ') {
            cursor.x += 4.0f * scale;
            continue;
        }
        const std::array<const char*, 7> rows = glyphRows(ch);
        for (int y = 0; y < 7; ++y) {
            for (int x = 0; x < 5; ++x) {
                if (rows[static_cast<std::size_t>(y)][x] != '1') {
                    continue;
                }
                const glm::vec2 min = cursor + glm::vec2{static_cast<float>(x) * scale, static_cast<float>(y) * scale};
                pushQuad(quads, min, min + glm::vec2{scale * 0.86f}, color, UiQuadKind::Text);
            }
        }
        cursor.x += charAdvance;
    }
}
void pushPerformanceCounter(std::vector<UiQuad>& quads, int row, int value, glm::vec4 color)
{
    const float y = 10.0f + static_cast<float>(row) * 10.0f;
    pushQuad(quads, {10.0f, y + 1.0f}, {15.0f, y + 6.0f}, color, UiQuadKind::Bar);
    pushCounterValue(quads, {20.0f, y}, value, {0.86f, 0.91f, 0.88f, 0.92f});
}

void pushPerformanceCounters(std::vector<UiQuad>& quads, const PerformanceCounters& counters)
{
    pushQuad(quads, {7.0f, 7.0f}, {72.0f, 110.0f}, {0.02f, 0.025f, 0.03f, 0.55f}, UiQuadKind::Overlay);
    pushPerformanceCounter(quads, 0, static_cast<int>(std::round(counters.frameDeltaMs)), {0.48f, 0.78f, 1.0f, 0.95f});
    pushPerformanceCounter(quads, 1, counters.loadedChunks, {0.52f, 0.86f, 0.38f, 0.95f});
    pushPerformanceCounter(quads, 2, counters.generationQueueSize, {0.96f, 0.78f, 0.28f, 0.95f});
    pushPerformanceCounter(quads, 3, counters.meshQueueSize, {0.95f, 0.52f, 0.38f, 0.95f});
    pushPerformanceCounter(quads, 4, counters.uploadQueueSize, {0.88f, 0.58f, 0.95f, 0.95f});
    pushPerformanceCounter(quads, 5, counters.chunksGeneratedThisFrame, {0.66f, 0.72f, 1.0f, 0.95f});
    pushPerformanceCounter(quads, 6, counters.meshesBuiltThisFrame, {0.98f, 0.66f, 0.44f, 0.95f});
    pushPerformanceCounter(quads, 7, counters.gpuUploadsThisFrame, {0.82f, 0.62f, 1.0f, 0.95f});
    pushPerformanceCounter(quads, 8, counters.activeAnimals, {0.74f, 0.90f, 0.58f, 0.95f});
    pushPerformanceCounter(quads, 9, counters.activeItemEntities, {0.96f, 0.92f, 0.62f, 0.95f});
}
} // namespace


glm::vec2 measureUiText(const std::string& text, float scale)
{
    float width = 0.0f;
    float lineWidth = 0.0f;
    int lines = 1;
    for (std::size_t offset = 0; offset < text.size();) {
        const char32_t ch = decodeNextUtf8(text, offset);
        if (ch == U'\n') {
            width = std::max(width, lineWidth);
            lineWidth = 0.0f;
            ++lines;
            continue;
        }
        lineWidth += (ch == U' ') ? 4.0f * scale : 6.0f * scale;
    }
    width = std::max(width, lineWidth);
    return {width, static_cast<float>(lines) * 8.0f * scale - scale};
}

void appendUiText(std::vector<UiQuad>& quads, const std::string& text, glm::vec2 origin, float scale, glm::vec4 color, bool shadow)
{
    if (text.empty() || scale <= 0.0f) {
        return;
    }
    if (shadow) {
        appendUiTextGlyphs(quads, text, origin + glm::vec2{scale, scale}, scale, {0.0f, 0.0f, 0.0f, color.a});
    }
    appendUiTextGlyphs(quads, text, origin, scale, color);
}

std::string formatItemStackLabel(const ItemStack& stack, bool includeCount, bool includeDurability)
{
    if (stack.isEmpty()) {
        return {};
    }
    const ItemDefinition& def = ItemRegistry::get(stack.id);
    std::string label = def.displayName;
    if (includeCount && !ItemRegistry::isTool(stack.id) && stack.count > 1) {
        label += " x" + std::to_string(stack.count);
    }
    if (includeDurability && ItemRegistry::isTool(stack.id)) {
        label += "\nDayanıklılık: " + std::to_string(stack.durability) + " / " + std::to_string(std::max(1, def.tool.maxDurability));
    }
    return label;
}

HudSnapshot HudController::snapshot(const HealthComponent& health,
                                    const HungerComponent& hunger,
                                    const Inventory& inventory,
                                    const MiningController& mining,
                                    const OxygenComponent& oxygen,
                                    bool cameraUnderwater,
                                    bool inventoryOpen) const
{
    HudSnapshot snap;
    snap.health = health.health();
    snap.hunger = hunger.hunger();
    snap.selectedHotbarSlot = inventory.selectedHotbarSlot();
    snap.inventoryRevision = inventory.revision();
    for (int i = 0; i < Inventory::kHotbarSlots; ++i) {
        snap.hotbar[static_cast<std::size_t>(i)] = inventory.slot(i);
    }
    snap.miningProgress = mining.progress01();
    snap.oxygenBubbles = oxygen.bubbles();
    snap.oxygenVisible = oxygen.visible(cameraUnderwater);
    snap.cameraUnderwater = cameraUnderwater;
    snap.inventoryOpen = inventoryOpen;
    return snap;
}

std::vector<UiQuad> UiRenderer::buildHudQuads(const HudSnapshot& snapshot, int width, int height) const
{
    std::vector<UiQuad> quads;
    const float slot = 36.0f;
    const float startX = (static_cast<float>(width) - slot * Inventory::kHotbarSlots) * 0.5f;
    const float y = static_cast<float>(height) - 48.0f;
    if (snapshot.cameraUnderwater) {
        pushQuad(quads, {0.0f, 0.0f}, {static_cast<float>(width), static_cast<float>(height)}, {0.05f, 0.28f, 0.34f, 0.22f}, UiQuadKind::Overlay);
    }
    if (snapshot.performanceVisible) {
        pushPerformanceCounters(quads, snapshot.performance);
    }
    for (int i = 0; i < Inventory::kHotbarSlots; ++i) {
        pushSlot(quads, {startX + i * slot, y}, slot - 2.0f, i == snapshot.selectedHotbarSlot, snapshot.hotbar[static_cast<std::size_t>(i)]);
    }
    for (int i = 0; i < 10; ++i) {
        pushQuad(quads, {18.0f + i * 18.0f, static_cast<float>(height) - 88.0f}, {32.0f + i * 18.0f, static_cast<float>(height) - 74.0f}, i * 2 < snapshot.health ? glm::vec4{0.85f, 0.05f, 0.08f, 0.95f} : glm::vec4{0.18f, 0.03f, 0.04f, 0.75f}, UiQuadKind::Bar);
        pushQuad(quads, {18.0f + i * 18.0f, static_cast<float>(height) - 108.0f}, {32.0f + i * 18.0f, static_cast<float>(height) - 94.0f}, i * 2 < snapshot.hunger ? glm::vec4{0.95f, 0.55f, 0.12f, 0.95f} : glm::vec4{0.20f, 0.10f, 0.03f, 0.75f}, UiQuadKind::Bar);
    }
    if (snapshot.oxygenVisible) {
        for (int i = 0; i < OxygenComponent::kMaxBubbles; ++i) {
            pushQuad(quads, {18.0f + i * 18.0f, static_cast<float>(height) - 130.0f}, {32.0f + i * 18.0f, static_cast<float>(height) - 116.0f}, i < snapshot.oxygenBubbles ? glm::vec4{0.33f, 0.78f, 0.95f, 0.92f} : glm::vec4{0.04f, 0.18f, 0.24f, 0.70f}, UiQuadKind::Bar);
        }
    }
    if (snapshot.miningProgress > 0.0f) {
        pushQuad(quads, {static_cast<float>(width) * 0.5f - 42.0f, static_cast<float>(height) * 0.5f + 28.0f}, {static_cast<float>(width) * 0.5f - 42.0f + 84.0f * snapshot.miningProgress, static_cast<float>(height) * 0.5f + 34.0f}, {0.05f, 0.05f, 0.05f, 0.85f}, UiQuadKind::Bar);
    }
    return quads;
}

std::vector<UiQuad> UiRenderer::buildInventoryQuads(const Inventory& inventory, const CraftingGrid& grid, int width, int height) const
{
    std::vector<UiQuad> quads;
    const float panelW = 456.0f;
    const float panelH = 340.0f;
    const float x0 = (static_cast<float>(width) - panelW) * 0.5f;
    const float y0 = (static_cast<float>(height) - panelH) * 0.5f;
    pushQuad(quads, {x0, y0}, {x0 + panelW, y0 + panelH}, {0.06f, 0.07f, 0.08f, 0.92f}, UiQuadKind::Panel);
    const float slot = 34.0f;
    for (int i = 0; i < Inventory::kTotalSlots; ++i) {
        const int col = i % 9;
        const int row = i / 9;
        pushSlot(quads, {x0 + 36.0f + col * slot, y0 + 158.0f + row * slot}, 30.0f, i == inventory.selectedHotbarSlot(), inventory.slot(i));
    }
    for (int y = 0; y < grid.height(); ++y) {
        for (int x = 0; x < grid.width(); ++x) {
            pushSlot(quads, {x0 + 42.0f + x * slot, y0 + 38.0f + y * slot}, 30.0f, false, grid.slot(x, y));
        }
    }
    const RecipeBook book = RecipeBook::createDefault();
    const std::optional<ItemStack> output = book.outputFor(grid);
    pushQuad(quads, {x0 + 178.0f, y0 + 58.0f}, {x0 + 220.0f, y0 + 64.0f}, {0.72f, 0.72f, 0.62f, 0.88f}, UiQuadKind::Text);
    pushQuad(quads, {x0 + 214.0f, y0 + 50.0f}, {x0 + 230.0f, y0 + 72.0f}, {0.72f, 0.72f, 0.62f, 0.88f}, UiQuadKind::Text);
    pushSlot(quads, {x0 + 250.0f, y0 + 45.0f}, 34.0f, false, output.value_or(ItemStack::empty()));
    if (!inventory.cursorStack().isEmpty()) {
        pushIcon(quads, inventory.cursorStack(), {x0 + panelW - 48.0f, y0 + 18.0f}, {x0 + panelW - 14.0f, y0 + 52.0f});
    }
    return quads;
}

const std::vector<ItemStack>& starterInventory()
{
    static const std::vector<ItemStack> stacks{
        ItemStack::withDefaultDurability(ItemId::WoodenPickaxe, 1),
        ItemStack::withDefaultDurability(ItemId::WoodenAxe, 1),
        ItemStack::withDefaultDurability(ItemId::Bread, 3),
        ItemStack::withDefaultDurability(ItemId::DirtBlock, 16),
        ItemStack::withDefaultDurability(ItemId::PlanksBlock, 16),
        ItemStack::withDefaultDurability(ItemId::LogBlock, 8),
        ItemStack::withDefaultDurability(ItemId::FlowerRed, 2),
        ItemStack::withDefaultDurability(ItemId::LeavesBlock, 8),
    };
    return stacks;
}
const std::vector<std::string>& requiredAudioAssetIds()
{
    static const std::vector<std::string> ids = [] {
        std::vector<std::string> result;
        for (const AudioAssetInfo& info : buildAudioInfos()) {
            result.push_back(info.id);
        }
        return result;
    }();
    return ids;
}

const std::vector<std::filesystem::path>& requiredCrackAssetPaths()
{
    static const std::vector<std::filesystem::path> paths = {
        "textures/cracks/crack_0.tga", "textures/cracks/crack_1.tga", "textures/cracks/crack_2.tga", "textures/cracks/crack_3.tga", "textures/cracks/crack_4.tga",
        "textures/cracks/crack_5.tga", "textures/cracks/crack_6.tga", "textures/cracks/crack_7.tga", "textures/cracks/crack_8.tga", "textures/cracks/crack_9.tga"
    };
    return paths;
}

} // namespace voxel

