#pragma once

#include "VoxelWorld/Core.h"

#include <array>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace voxel {

constexpr int kChunkWidth = 16;
constexpr int kChunkDepth = 16;
constexpr int kSurvivalWorldHeight = 96;
constexpr int kSurvivalWorldWidth = 2048;
constexpr int kSurvivalWorldDepth = 2048;
constexpr int kHorizontalChunkCount = 128;
constexpr int kDefaultRenderRadiusChunks = 4;
constexpr int kMaxRenderRadiusChunks = 8;
constexpr int kRetentionExtraChunks = 2;
constexpr int kCriticalReadyRadiusChunks = 2;
constexpr int kNearPriorityRadiusChunks = 2;
constexpr int kMaxChunkGenerationJobsPerFrame = 1;
constexpr int kMaxChunkMeshBuildsPerFrame = 1;
constexpr int kMaxChunkGpuUploadsPerFrame = 3;
constexpr int kMaxPlantSupportChecksPerFrame = 16;
constexpr int kMaxLeafDecayChecksPerFrame = 4;
constexpr int kLeafLogSupportRadius = 5;
constexpr int kMaxAnimalSpawnChunkChecksPerFrame = 1;
constexpr int kMaxStarterAnimalSpawnAttemptsPerFrame = 12;
constexpr int kMaxChunkWorkerPendingJobs = 192;
constexpr int kMaxChunkWorkerCompletedResults = 96;
constexpr float kChunkJobSchedulingBudgetMs = 0.5f;
constexpr float kChunkResultApplicationBudgetMs = 2.0f;
constexpr float kGpuUploadBudgetMs = 2.0f;
constexpr float kFrameProfilerWarningMs = 12.0f;
constexpr float kMaxSimulationDeltaSeconds = 0.05f;
constexpr float kAnimalDecisionIntervalSeconds = 0.14f;
constexpr int kMaxActiveAnimals = 16;
constexpr int kMaxActiveItemEntities = 96;
constexpr int kMaxAudioVoices = 24;
constexpr int kMaxUiStackCount = 64;
constexpr int kSeaLevel = 28;
constexpr int kSpawnBuildableRadius = 20;
constexpr int kTerrainRegionBlendRadius = 96;
constexpr float kSurvivalInteractionDistance = 6.0f;
constexpr float kAnimalAttackReach = 3.0f;
constexpr float kAttackCooldownSeconds = 0.45f;

struct SurvivalLimits {
    int renderRadius = kDefaultRenderRadiusChunks;
    int retentionRadius = kDefaultRenderRadiusChunks + kRetentionExtraChunks;
    int maxChunkGenerationJobsPerFrame = kMaxChunkGenerationJobsPerFrame;
    int maxChunkMeshBuildsPerFrame = kMaxChunkMeshBuildsPerFrame;
    int maxChunkGpuUploadsPerFrame = kMaxChunkGpuUploadsPerFrame;
    int maxPlantSupportChecksPerFrame = kMaxPlantSupportChecksPerFrame;
    int maxLeafDecayChecksPerFrame = kMaxLeafDecayChecksPerFrame;
    int maxActiveAnimals = kMaxActiveAnimals;
    int maxActiveItemEntities = kMaxActiveItemEntities;
    int maxAudioVoices = kMaxAudioVoices;
};

enum class ToolCategory : std::uint8_t {
    None = 0,
    Pickaxe,
    Axe,
    Sword
};

enum class ToolTier : std::uint8_t {
    Hand = 0,
    Wood,
    Stone
};

enum class RenderShape : std::uint8_t {
    Cube = 0,
    CrossedPlant,
    Liquid
};

enum class MeshLayer : std::uint8_t {
    Opaque = 0,
    Transparent,
    Cutout
};

enum class ItemId : std::uint16_t {
    None = 0,
    GrassBlock,
    DirtBlock,
    StoneBlock,
    SandBlock,
    LogBlock,
    LeavesBlock,
    PlanksBlock,
    GlassBlock,
    CraftingTableBlock,
    FlowerRed,
    FlowerYellow,
    Wheat,
    Stick,
    Bread,
    RawMutton,
    RawBeef,
    RawChicken,
    Wool,
    Feather,
    WoodenPickaxe,
    WoodenAxe,
    WoodenSword,
    StonePickaxe,
    StoneAxe,
    StoneSword,
    Berries
};

struct ToolDefinition {
    ToolCategory category = ToolCategory::None;
    ToolTier tier = ToolTier::Hand;
    float miningMultiplier = 1.0f;
    int attackDamage = 1;
    int maxDurability = 0;
};

struct BlockDefinition {
    BlockType id = BlockType::Air;
    const char* displayName = "Air";
    bool solid = false;
    bool collidable = false;
    bool opaque = false;
    bool transparent = false;
    bool alphaCutout = false;
    bool replaceable = true;
    RenderShape renderShape = RenderShape::Cube;
    float hardness = 0.0f;
    ToolCategory preferredTool = ToolCategory::None;
    ToolTier minimumTier = ToolTier::Hand;
    ItemId droppedItem = ItemId::None;
    std::array<AtlasTile, 6> textureTiles{};
    const char* footstepSound = "footstep_dirt";
    const char* miningSound = "dirt_mine";
    const char* breakSound = "dirt_break";
    const char* placementSound = "dirt_place";
};

class BlockRegistry {
public:
    [[nodiscard]] static const BlockDefinition& get(BlockType type);
    [[nodiscard]] static const std::array<BlockDefinition, 16>& definitions();
    [[nodiscard]] static bool isCollidable(BlockType type);
    [[nodiscard]] static bool isReplaceable(BlockType type);
    [[nodiscard]] static MeshLayer layer(BlockType type);
    [[nodiscard]] static AtlasTile tileForFace(BlockType type, const glm::ivec3& normal);
};

struct ItemDefinition {
    ItemId id = ItemId::None;
    const char* displayName = "Empty";
    int maxStackSize = 0;
    std::optional<BlockType> placeableBlock;
    bool edible = false;
    int hungerRestored = 0;
    int healthEffect = 0;
    ToolDefinition tool{};
    int iconTile = 0;
    const char* useSound = "slot_click";
};

class ItemRegistry {
public:
    [[nodiscard]] static const ItemDefinition& get(ItemId id);
    [[nodiscard]] static const std::array<ItemDefinition, 27>& definitions();
    [[nodiscard]] static ItemId itemForBlock(BlockType block);
    [[nodiscard]] static bool isTool(ItemId id);
};

struct ItemStack {
    ItemId id = ItemId::None;
    int count = 0;
    int durability = 0;

    [[nodiscard]] static ItemStack empty();
    [[nodiscard]] static ItemStack withDefaultDurability(ItemId id, int count);
    [[nodiscard]] bool isEmpty() const;
    [[nodiscard]] int maxStackSize() const;
    [[nodiscard]] bool sameStackIdentity(const ItemStack& other) const;
    [[nodiscard]] bool canMergeWith(const ItemStack& other) const;
    [[nodiscard]] bool isValid() const;
    [[nodiscard]] int remainingCapacity() const;
    int addFrom(ItemStack& source);
    [[nodiscard]] ItemStack split(int requestedCount);
    bool takeOne();
    bool damageTool(int amount = 1);
};

class Inventory {
public:
    static constexpr int kHotbarSlots = 9;
    static constexpr int kMainSlots = 27;
    static constexpr int kTotalSlots = kHotbarSlots + kMainSlots;

    Inventory();

    [[nodiscard]] const ItemStack& slot(int index) const;
    [[nodiscard]] ItemStack& slot(int index);
    [[nodiscard]] const std::array<ItemStack, kTotalSlots>& slots() const;
    [[nodiscard]] const ItemStack& cursorStack() const;
    [[nodiscard]] ItemStack& cursorStack();
    [[nodiscard]] int selectedHotbarSlot() const;
    [[nodiscard]] const ItemStack& selectedStack() const;
    void selectHotbarSlot(int index);
    void cycleHotbar(int delta);
    [[nodiscard]] std::uint64_t revision() const;
    void markChanged();
    ItemStack addStack(ItemStack stack);
    bool removeItems(ItemId id, int count);
    void swapSlots(int a, int b);
    void handleSlotClick(int index, bool rightClick);
    void handleStackClick(ItemStack& target, bool rightClick);
    ItemStack closeCursorIntoInventory();
    ItemStack dropSelectedOne();

private:
    std::array<ItemStack, kTotalSlots> slots_{};
    ItemStack cursor_{};
    int selectedHotbarSlot_ = 0;
    std::uint64_t revision_ = 0;
};

class CraftingGrid {
public:
    CraftingGrid(int width, int height);
    [[nodiscard]] int width() const;
    [[nodiscard]] int height() const;
    [[nodiscard]] const ItemStack& slot(int x, int y) const;
    [[nodiscard]] ItemStack& slot(int x, int y);
    [[nodiscard]] const std::vector<ItemStack>& slots() const;
    void setSlot(int x, int y, ItemStack stack);
    void clear();

private:
    int width_ = 0;
    int height_ = 0;
    std::vector<ItemStack> slots_;
};

struct Recipe {
    int width = 0;
    int height = 0;
    std::vector<ItemId> pattern;
    ItemStack output;
    bool mirror = false;
};

class RecipeBook {
public:
    static RecipeBook createDefault();
    void addRecipe(Recipe recipe);
    [[nodiscard]] std::optional<Recipe> match(const CraftingGrid& grid) const;
    [[nodiscard]] std::optional<ItemStack> outputFor(const CraftingGrid& grid) const;
    bool craft(CraftingGrid& grid, Inventory& inventory) const;
    bool craftInto(CraftingGrid& grid, ItemStack& destination) const;
    [[nodiscard]] const std::vector<Recipe>& recipes() const;

private:
    std::vector<Recipe> recipes_;
};

struct ChunkCoordinate {
    int x = 0;
    int z = 0;
};

bool operator==(const ChunkCoordinate& lhs, const ChunkCoordinate& rhs);
bool operator!=(const ChunkCoordinate& lhs, const ChunkCoordinate& rhs);

struct ChunkCoordinateHash {
    std::size_t operator()(const ChunkCoordinate& coord) const noexcept;
};

struct WorldBlockPosition {
    int x = 0;
    int y = 0;
    int z = 0;
};

bool operator==(const WorldBlockPosition& lhs, const WorldBlockPosition& rhs);

struct WorldBlockPositionHash {
    std::size_t operator()(const WorldBlockPosition& position) const noexcept;
};

[[nodiscard]] bool inSurvivalWorldBounds(int x, int y, int z);
[[nodiscard]] bool inSurvivalHorizontalBounds(int x, int z);
[[nodiscard]] ChunkCoordinate worldToChunk(int x, int z);
[[nodiscard]] glm::ivec3 worldToLocal(int x, int y, int z);
[[nodiscard]] WorldBlockPosition localToWorld(const ChunkCoordinate& chunk, int localX, int y, int localZ);

enum class TerrainRegion : std::uint8_t {
    Plains = 0,
    Hills,
    Mountains,
    Forest,
    Coast
};

struct TerrainSample {
    int height = 0;
    TerrainRegion dominantRegion = TerrainRegion::Plains;
    float plains = 0.0f;
    float hills = 0.0f;
    float mountains = 0.0f;
    float forest = 0.0f;
    float coast = 0.0f;
    float moisture = 0.0f;
    float forestDensity = 0.0f;
    float vegetationDensity = 0.0f;
};

class TerrainGenerator {
public:
    explicit TerrainGenerator(std::uint32_t seed = 1306220090U);
    [[nodiscard]] std::uint32_t seed() const;
    [[nodiscard]] TerrainSample sampleAt(int x, int z) const;
    [[nodiscard]] int heightAt(int x, int z) const;
    [[nodiscard]] BlockType baseBlockAt(int x, int y, int z) const;
    [[nodiscard]] bool isSpawnProtected(int x, int z) const;
    [[nodiscard]] glm::vec3 safeSpawnPosition() const;

private:
    std::uint32_t seed_ = 0;
};

class DecorationGenerator {
public:
    explicit DecorationGenerator(std::uint32_t seed = 1306220090U);
    [[nodiscard]] BlockType decorationAt(int x, int y, int z, const TerrainGenerator& terrain) const;
    void collectColumnDecorations(int x, int z, const TerrainGenerator& terrain, std::vector<std::pair<int, BlockType>>& out) const;
    [[nodiscard]] bool hasTreeCandidateNear(int x, int z, const TerrainGenerator& terrain) const;

private:
    std::uint32_t seed_ = 0;
};

enum class LeafProvenance : std::uint8_t {
    None = 0,
    Natural,
    PlayerPlaced
};

struct ChunkBlockData {
    std::vector<BlockType> blocks;
    std::vector<LeafProvenance> leafProvenance;
};

struct ChunkModificationSnapshot {
    WorldBlockPosition position{};
    BlockType block = BlockType::Air;
    LeafProvenance leafProvenance = LeafProvenance::None;
};

struct ChunkMeshSnapshot {
    ChunkCoordinate coord{};
    ChunkBlockData data{};
    TerrainGenerator terrain{};
    DecorationGenerator decorations{};
    std::vector<ChunkModificationSnapshot> modifications;
};

[[nodiscard]] ChunkBlockData generateChunkBlockData(ChunkCoordinate coord, const TerrainGenerator& terrain, const DecorationGenerator& decorations);
[[nodiscard]] bool isSupportDependentPlant(BlockType block);
[[nodiscard]] bool isValidPlantSupport(BlockType support);
[[nodiscard]] ItemStack dropStackForPlant(BlockType plant, std::uint32_t randomState = 0);
[[nodiscard]] ItemId dropForPlant(BlockType plant, std::uint32_t randomState = 0);

class ItemEntitySystem;

class Chunk {
public:
    Chunk();
    explicit Chunk(ChunkCoordinate coordinate);

    [[nodiscard]] const ChunkCoordinate& coordinate() const;
    [[nodiscard]] bool inLocalBounds(int x, int y, int z) const;
    [[nodiscard]] BlockType getLocal(int x, int y, int z) const;
    [[nodiscard]] LeafProvenance leafProvenanceLocal(int x, int y, int z) const;
    bool setLocal(int x, int y, int z, BlockType block, LeafProvenance leafProvenance = LeafProvenance::None);
    void generate(const TerrainGenerator& terrain, const DecorationGenerator& decorations);
    void applyGeneratedData(ChunkBlockData data);
    [[nodiscard]] ChunkBlockData blockDataCopy() const;
    void markDirty();
    void markMeshesClean(const MeshStats& opaqueStats, const MeshStats& transparentStats, const MeshStats& cutoutStats);
    [[nodiscard]] bool generated() const;
    [[nodiscard]] bool dirty() const;
    [[nodiscard]] bool opaqueMeshDirty() const;
    [[nodiscard]] bool transparentMeshDirty() const;
    [[nodiscard]] int generationRevision() const;
    [[nodiscard]] int meshRevision() const;
    [[nodiscard]] MeshStats opaqueMeshStats() const;
    [[nodiscard]] MeshStats transparentMeshStats() const;
    [[nodiscard]] MeshStats cutoutMeshStats() const;

private:
    [[nodiscard]] std::size_t index(int x, int y, int z) const;

    ChunkCoordinate coordinate_{};
    std::vector<BlockType> blocks_;
    std::vector<LeafProvenance> leafProvenance_;
    bool generated_ = false;
    bool dirty_ = true;
    bool opaqueMeshDirty_ = true;
    bool transparentMeshDirty_ = true;
    int generationRevision_ = 0;
    int meshRevision_ = 0;
    MeshStats opaqueStats_{};
    MeshStats transparentStats_{};
    MeshStats cutoutStats_{};
};

struct ChunkManagerStats {
    int loadedChunks = 0;
    int dirtyChunks = 0;
    int activeChunkTargets = 0;
    int storedModifications = 0;
    int generationQueueSize = 0;
    int remeshQueueSize = 0;
    int plantSupportQueueSize = 0;
    int leafDecayQueueSize = 0;
    int chunksGeneratedLastFrame = 0;
    int plantChecksLastFrame = 0;
    int leafChecksLastFrame = 0;
};

class ChunkManager {
public:
    ChunkManager(TerrainGenerator terrain = TerrainGenerator{}, DecorationGenerator decorations = DecorationGenerator{});

    [[nodiscard]] const TerrainGenerator& terrain() const;
    [[nodiscard]] const DecorationGenerator& decorations() const;
    [[nodiscard]] std::unordered_set<ChunkCoordinate, ChunkCoordinateHash> desiredActiveSet(const glm::vec3& playerPosition, int renderRadius) const;
    [[nodiscard]] std::vector<ChunkCoordinate> desiredActiveList(const glm::vec3& playerPosition, int renderRadius) const;
    int updateActiveChunks(const glm::vec3& playerPosition, int renderRadius, int generationBudget = kMaxChunkGenerationJobsPerFrame);
    int unloadOutside(const glm::vec3& playerPosition, int retentionRadius);
    [[nodiscard]] const Chunk* findChunk(ChunkCoordinate coord) const;
    [[nodiscard]] Chunk* findChunk(ChunkCoordinate coord);
    [[nodiscard]] BlockType getBlock(int x, int y, int z) const;
    [[nodiscard]] BlockType sampleGeneratedBlock(int x, int y, int z) const;
    bool setBlock(int x, int y, int z, BlockType block);
    [[nodiscard]] LeafProvenance leafProvenanceAt(int x, int y, int z) const;
    void enqueuePlantSupportCheck(WorldBlockPosition position);
    int processPlantSupport(ItemEntitySystem* items, int budget = kMaxPlantSupportChecksPerFrame);
    void enqueueLeafChecksNear(WorldBlockPosition position);
    int processLeafDecay(ItemEntitySystem* items, float deltaSeconds, int budget = kMaxLeafDecayChecksPerFrame);
    [[nodiscard]] bool naturalLeafHasLogSupport(WorldBlockPosition position) const;
    void markDirty(ChunkCoordinate coord);
    [[nodiscard]] std::vector<ChunkCoordinate> takeDirtyChunks(int maxCount);
    [[nodiscard]] ChunkManagerStats stats() const;
    [[nodiscard]] const std::unordered_map<ChunkCoordinate, Chunk, ChunkCoordinateHash>& loadedChunks() const;
    [[nodiscard]] const std::unordered_map<WorldBlockPosition, BlockType, WorldBlockPositionHash>& modifications() const;
    bool applyGeneratedChunkData(ChunkCoordinate coord, ChunkBlockData data, const std::vector<WorldBlockPosition>& supportPlants);
    [[nodiscard]] std::optional<ChunkMeshSnapshot> buildMeshSnapshot(ChunkCoordinate coord) const;
    [[nodiscard]] int meshRevisionFor(ChunkCoordinate coord) const;

private:
    Chunk& ensureChunk(ChunkCoordinate coord);
    void markEdgeNeighboursDirty(int x, int z, ChunkCoordinate owner);
    [[nodiscard]] bool validChunkCoordinate(ChunkCoordinate coord) const;
    bool setBlockInternal(int x, int y, int z, BlockType block, LeafProvenance leafProvenance, bool enqueueDependencies);
    void enqueueChunkIfNeeded(ChunkCoordinate coord, std::vector<ChunkCoordinate>& queue, std::unordered_set<ChunkCoordinate, ChunkCoordinateHash>& queuedSet);

    TerrainGenerator terrain_;
    DecorationGenerator decorations_;
    std::unordered_map<ChunkCoordinate, Chunk, ChunkCoordinateHash> chunks_;
    std::unordered_map<WorldBlockPosition, BlockType, WorldBlockPositionHash> modifications_;
    std::unordered_map<WorldBlockPosition, LeafProvenance, WorldBlockPositionHash> leafProvenanceOverrides_;
    std::vector<ChunkCoordinate> generationQueue_;
    std::unordered_set<ChunkCoordinate, ChunkCoordinateHash> queuedGeneration_;
    std::vector<ChunkCoordinate> dirtyQueue_;
    std::unordered_set<ChunkCoordinate, ChunkCoordinateHash> queuedDirty_;
    std::vector<WorldBlockPosition> plantSupportQueue_;
    std::unordered_set<WorldBlockPosition, WorldBlockPositionHash> queuedPlantSupport_;
    std::vector<WorldBlockPosition> leafCheckQueue_;
    std::unordered_set<WorldBlockPosition, WorldBlockPositionHash> queuedLeafChecks_;
    std::unordered_map<WorldBlockPosition, float, WorldBlockPositionHash> pendingLeafDecay_;
    ChunkManagerStats lastStats_{};
};

struct LayeredMeshData {
    MeshData opaque;
    MeshData transparent;
    MeshData cutout;
};

class ChunkMeshBuilder {
public:
    [[nodiscard]] static LayeredMeshData build(const ChunkManager& chunks, ChunkCoordinate coord);
    [[nodiscard]] static LayeredMeshData build(const ChunkMeshSnapshot& snapshot);
};

struct ChunkRaycastHit {
    bool hit = false;
    WorldBlockPosition voxel{};
    WorldBlockPosition previousEmpty{};
    glm::ivec3 normal{0};
    float distance = 0.0f;
};

[[nodiscard]] ChunkRaycastHit raycastChunks(const ChunkManager& chunks,
                                            const glm::vec3& origin,
                                            const glm::vec3& direction,
                                            float maxDistance);

class MiningController {
public:
    void reset();
    [[nodiscard]] float durationFor(BlockType block, const ItemStack& tool) const;
    [[nodiscard]] bool canHarvest(BlockType block, const ItemStack& tool) const;
    bool update(bool held, const std::optional<WorldBlockPosition>& target, BlockType block, const ItemStack& tool, float deltaSeconds);
    [[nodiscard]] int crackStage() const;
    [[nodiscard]] float progress01() const;
    [[nodiscard]] std::optional<WorldBlockPosition> target() const;

private:
    std::optional<WorldBlockPosition> target_;
    float progressSeconds_ = 0.0f;
    float requiredSeconds_ = 0.0f;
};

class HealthComponent {
public:
    static constexpr int kMaxHealth = 20;

    [[nodiscard]] int health() const;
    [[nodiscard]] bool alive() const;
    [[nodiscard]] float damageAnimationSeconds() const;
    bool damage(int amount, const std::string& source);
    void heal(int amount);
    void update(float deltaSeconds);
    void respawn();
    [[nodiscard]] const std::string& lastDeathCause() const;

private:
    int health_ = kMaxHealth;
    float invulnerabilitySeconds_ = 0.0f;
    float damageAnimationSeconds_ = 0.0f;
    std::string lastDeathCause_;
};

class HungerComponent {
public:
    static constexpr int kMaxHunger = 20;

    [[nodiscard]] int hunger() const;
    [[nodiscard]] float exhaustion() const;
    [[nodiscard]] bool canSprint() const;
    void addExhaustion(float amount);
    void eat(const ItemDefinition& food, HealthComponent& health);
    void update(float deltaSeconds, HealthComponent& health);
    void restoreSafeMinimum();

private:
    int hunger_ = kMaxHunger;
    float exhaustion_ = 0.0f;
    float regenerationTimer_ = 0.0f;
    float starvationTimer_ = 0.0f;
};

class FallDamageTracker {
public:
    void update(bool grounded, float verticalDelta, HealthComponent& health);
    [[nodiscard]] float fallDistance() const;

private:
    float fallDistance_ = 0.0f;
    bool wasGrounded_ = true;
};

struct ItemEntity {
    std::uint64_t id = 0;
    ItemStack stack{};
    glm::vec3 position{0.0f};
    glm::vec3 velocity{0.0f};
    float pickupDelaySeconds = 0.4f;
    float ageSeconds = 0.0f;
    float bobPhase = 0.0f;
    float distantUpdateTimer = 0.0f;
    bool alive = true;
};

struct ItemEntityTarget {
    std::uint64_t id = 0;
    ItemStack stack{};
    float distance = 0.0f;
};

class ItemEntitySystem {
public:
    bool spawn(ItemStack stack, const glm::vec3& position, const glm::vec3& velocity = glm::vec3{0.0f}, float pickupDelaySeconds = 0.4f);
    void update(const ChunkManager& chunks, Inventory& inventory, const glm::vec3& playerPosition, float deltaSeconds);
    [[nodiscard]] std::optional<ItemEntityTarget> nearestAlongRay(const glm::vec3& origin, const glm::vec3& direction, float maxDistance) const;
    [[nodiscard]] const std::vector<ItemEntity>& entities() const;
    [[nodiscard]] int activeCount() const;

private:
    void mergeNearbyEntities();

    std::uint64_t nextId_ = 1;
    float mergeTimerSeconds_ = 0.0f;
    std::vector<ItemEntity> entities_;
};

enum class AnimalType : std::uint8_t {
    Sheep = 0,
    Cow,
    Chicken
};

enum class AnimalState : std::uint8_t {
    Idle = 0,
    Wander,
    Flee,
    Hurt,
    Dead
};

struct AnimalRenderInstance {
    std::uint64_t id = 0;
    AnimalType type = AnimalType::Sheep;
    glm::vec3 position{0.0f};
    glm::vec3 scale{1.0f};
    bool hurt = false;
    glm::vec3 facing{1.0f, 0.0f, 0.0f};
    float speed = 0.0f;
    float hitFlashStrength = 0.0f;
    float hitRecoilStrength = 0.0f;
    glm::vec3 hitDirection{1.0f, 0.0f, 0.0f};
};

struct AnimalSpawnSummary {
    int sheep = 0;
    int cows = 0;
    int chickens = 0;
};
struct Animal {
    std::uint64_t id = 0;
    AnimalType type = AnimalType::Sheep;
    glm::vec3 position{0.0f};
    glm::vec3 velocity{0.0f};
    glm::vec3 facing{1.0f, 0.0f, 0.0f};
    AABB bounds{};
    int health = 0;
    int maxHealth = 0;
    AnimalState state = AnimalState::Idle;
    float stateTimer = 0.0f;
    glm::vec3 wanderDirection{1.0f, 0.0f, 0.0f};
    float hurtTimer = 0.0f;
    float invulnerabilityTimer = 0.0f;
    float hitFlashRemaining = 0.0f;
    float hitRecoilRemaining = 0.0f;
    glm::vec3 knockbackVelocity{0.0f};
    glm::vec3 lastHitDirection{1.0f, 0.0f, 0.0f};
    float deathTimer = 0.0f;
    std::uint32_t randomState = 0;
    bool dropsSpawned = false;
    float aiDecisionTimer = 0.0f;
};

class AnimalManager {
public:
    explicit AnimalManager(std::uint32_t seed = 1306220090U);
    void spawnForLoadedChunks(const ChunkManager& chunks, const glm::vec3& playerPosition);
    void update(const ChunkManager& chunks, ItemEntitySystem& items, const glm::vec3& playerPosition, float deltaSeconds);
    bool attack(std::uint64_t id, int damage, const glm::vec3& attackerPosition);
    [[nodiscard]] std::vector<ItemStack> dropsFor(AnimalType type, std::uint32_t randomState) const;
    [[nodiscard]] const std::vector<Animal>& animals() const;
    [[nodiscard]] std::vector<Animal>& animals();
    [[nodiscard]] Animal* findAnimal(std::uint64_t id);
    [[nodiscard]] const Animal* findAnimal(std::uint64_t id) const;
    [[nodiscard]] AnimalSpawnSummary nearbyStarterPopulation() const;
    [[nodiscard]] std::vector<AnimalRenderInstance> renderInstances(const glm::vec3& cameraPosition, float maxDistance) const;

private:
    void ensureStarterPopulation(const ChunkManager& chunks, const glm::vec3& playerPosition);
    bool trySpawnInChunk(const ChunkManager& chunks, ChunkCoordinate coord, const glm::vec3& playerPosition);
    bool trySpawnAnimalAt(const ChunkManager& chunks, AnimalType type, int x, int z, std::uint32_t randomState, const glm::vec3& playerPosition, bool starter);
    [[nodiscard]] bool alreadySpawned(ChunkCoordinate coord) const;
    [[nodiscard]] Animal createAnimal(AnimalType type, const glm::vec3& position, std::uint32_t randomState);

    std::uint32_t seed_ = 0;
    std::uint64_t nextId_ = 1;
    std::vector<Animal> animals_;
    std::unordered_set<ChunkCoordinate, ChunkCoordinateHash> spawnedChunks_;
    std::vector<ChunkCoordinate> spawnQueue_;
    std::unordered_set<ChunkCoordinate, ChunkCoordinateHash> queuedSpawnChunks_;
    AnimalSpawnSummary starterPopulation_{};
    bool starterPopulationAttempted_ = false;
    int starterTargetIndex_ = 0;
    int starterAttemptsForCurrentTarget_ = 0;
};

struct TargetResult {
    enum class Kind {
        None,
        Block,
        Animal,
        Item
    } kind = Kind::None;
    WorldBlockPosition block{};
    std::uint64_t animalId = 0;
    std::uint64_t itemEntityId = 0;
    ItemStack itemStack{};
    float distance = 0.0f;
};

[[nodiscard]] TargetResult selectTarget(const ChunkManager& chunks,
                                        const AnimalManager& animals,
                                        const glm::vec3& origin,
                                        const glm::vec3& direction);
[[nodiscard]] TargetResult selectTarget(const ChunkManager& chunks,
                                        const AnimalManager& animals,
                                        const ItemEntitySystem& items,
                                        const glm::vec3& origin,
                                        const glm::vec3& direction);

struct AudioAssetInfo {
    std::string id;
    std::filesystem::path relativePath;
    bool spatial = false;
};

class AudioEngine {
public:
    AudioEngine();
    ~AudioEngine();
    AudioEngine(const AudioEngine&) = delete;
    AudioEngine& operator=(const AudioEngine&) = delete;

    bool initialize(const std::filesystem::path& audioDirectory, bool enablePlayback);
    void shutdown();
    [[nodiscard]] bool enabled() const;
    [[nodiscard]] std::string lastWarning() const;
    [[nodiscard]] int activeVoices() const;
    [[nodiscard]] const std::unordered_map<std::string, AudioAssetInfo>& soundMap() const;
    bool play2D(const std::string& id, float volume = 1.0f);
    bool playSpatial(const std::string& id, const glm::vec3& position, const glm::vec3& listener, float volume = 1.0f);
    void updateListener(const glm::vec3& position, const glm::vec3& forward);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

class OxygenComponent {
public:
    static constexpr int kMaxBubbles = 10;
    static constexpr float kBreathSeconds = 18.0f;
    static constexpr float kDrowningIntervalSeconds = 1.4f;

    [[nodiscard]] int bubbles() const;
    [[nodiscard]] float oxygenSeconds() const;
    [[nodiscard]] bool drowning() const;
    [[nodiscard]] bool visible(bool cameraUnderwater) const;
    void update(bool cameraUnderwater, float deltaSeconds, HealthComponent& health);
    void reset();

private:
    float oxygenSeconds_ = kBreathSeconds;
    float drowningTimer_ = 0.0f;
};

[[nodiscard]] bool cameraUnderwaterAt(const ChunkManager& chunks, const glm::vec3& cameraPosition);

struct PerformanceCounters {
    float frameDeltaMs = 0.0f;
    int loadedChunks = 0;
    int generationQueueSize = 0;
    int meshQueueSize = 0;
    int uploadQueueSize = 0;
    int chunksGeneratedThisFrame = 0;
    int meshesBuiltThisFrame = 0;
    int gpuUploadsThisFrame = 0;
    int activeAnimals = 0;
    int activeItemEntities = 0;
};
struct HudSnapshot {
    int health = HealthComponent::kMaxHealth;
    int hunger = HungerComponent::kMaxHunger;
    int selectedHotbarSlot = 0;
    std::array<ItemStack, Inventory::kHotbarSlots> hotbar{};
    float miningProgress = 0.0f;
    int oxygenBubbles = OxygenComponent::kMaxBubbles;
    bool oxygenVisible = false;
    bool cameraUnderwater = false;
    bool inventoryOpen = false;
    std::uint64_t inventoryRevision = 0;
    PerformanceCounters performance{};
    bool performanceVisible = false;
};

class HudController {
public:
    [[nodiscard]] HudSnapshot snapshot(const HealthComponent& health,
                                       const HungerComponent& hunger,
                                       const Inventory& inventory,
                                       const MiningController& mining,
                                       const OxygenComponent& oxygen,
                                       bool cameraUnderwater,
                                       bool inventoryOpen) const;
};

enum class UiQuadKind : std::uint8_t {
    Panel = 0,
    Slot,
    Icon,
    Text,
    Bar,
    Overlay
};

struct UiQuad {
    glm::vec2 min{0.0f};
    glm::vec2 max{0.0f};
    glm::vec4 color{1.0f};
    glm::vec2 uvMin{0.0f};
    glm::vec2 uvMax{1.0f};
    bool textured = false;
    UiQuadKind kind = UiQuadKind::Panel;
};

class UiRenderer {
public:
    [[nodiscard]] std::vector<UiQuad> buildHudQuads(const HudSnapshot& snapshot, int width, int height) const;
    [[nodiscard]] std::vector<UiQuad> buildInventoryQuads(const Inventory& inventory, const CraftingGrid& grid, int width, int height) const;
};

[[nodiscard]] glm::vec2 measureUiText(const std::string& text, float scale);
void appendUiText(std::vector<UiQuad>& quads, const std::string& text, glm::vec2 origin, float scale, glm::vec4 color, bool shadow = true);
[[nodiscard]] std::string formatItemStackLabel(const ItemStack& stack, bool includeCount, bool includeDurability);

[[nodiscard]] const std::vector<ItemStack>& starterInventory();
[[nodiscard]] const std::vector<std::string>& requiredAudioAssetIds();
[[nodiscard]] const std::vector<std::filesystem::path>& requiredCrackAssetPaths();

} // namespace voxel
