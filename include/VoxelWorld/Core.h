#pragma once

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <vector>

#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>

namespace voxel {

constexpr int kWorldWidth = 32;
constexpr int kWorldHeight = 16;
constexpr int kWorldDepth = 32;
constexpr int kAtlasTileCount = 32;
constexpr int kAtlasTileSize = 16;
constexpr float kInteractionDistance = 6.0f;

enum class BlockType : std::uint8_t {
    Air = 0,
    Grass,
    Dirt,
    Stone,
    Sand,
    Water,
    Log,
    Leaves,
    Planks,
    Glass,
    CraftingTable,
    TallGrass,
    FlowerRed,
    FlowerYellow,
    Wheat,
    Berries
};

enum class AtlasTile : std::uint8_t {
    GrassTop = 0,
    GrassSide = 1,
    Dirt = 2,
    Stone = 3,
    Crystal = 4,
    Sand = 5,
    Water = 6,
    LogSide = 7,
    LogTop = 8,
    Leaves = 9,
    Planks = 10,
    Glass = 11,
    CraftingTableSide = 12,
    CraftingTableTop = 13,
    TallGrass = 14,
    FlowerRed = 15,
    FlowerYellow = 16,
    Wheat = 17,
    Crack0 = 18,
    Crack1 = 19,
    Crack2 = 20,
    Crack3 = 21,
    Crack4 = 22,
    Crack5 = 23,
    Crack6 = 24,
    Crack7 = 25,
    Crack8 = 26,
    Crack9 = 27,
    Berries = 28
};

struct VoxelCoord {
    int x = 0;
    int y = 0;
    int z = 0;
};

bool operator==(const VoxelCoord& lhs, const VoxelCoord& rhs);
bool operator!=(const VoxelCoord& lhs, const VoxelCoord& rhs);

glm::ivec3 toVec3(const VoxelCoord& coord);
VoxelCoord toCoord(const glm::ivec3& coord);
std::string blockName(BlockType type);
bool isSolid(BlockType type);

struct AABB {
    glm::vec3 min{0.0f};
    glm::vec3 max{0.0f};

    [[nodiscard]] bool overlaps(const AABB& other) const;
    [[nodiscard]] AABB translated(const glm::vec3& delta) const;
};

class World {
public:
    World();

    [[nodiscard]] bool inBounds(int x, int y, int z) const;
    [[nodiscard]] bool inBounds(const VoxelCoord& coord) const;
    [[nodiscard]] BlockType get(int x, int y, int z) const;
    [[nodiscard]] BlockType get(const VoxelCoord& coord) const;
    [[nodiscard]] bool set(int x, int y, int z, BlockType type);
    [[nodiscard]] bool set(const VoxelCoord& coord, BlockType type);
    [[nodiscard]] bool solidAt(int x, int y, int z) const;
    [[nodiscard]] bool solidAt(const VoxelCoord& coord) const;
    [[nodiscard]] AABB blockBounds(const VoxelCoord& coord) const;
    [[nodiscard]] int surfaceHeightAt(int x, int z) const;
    [[nodiscard]] glm::vec3 safeSpawnPosition() const;
    [[nodiscard]] const std::vector<BlockType>& blocks() const;

    void clear(BlockType fill = BlockType::Air);
    void generateDeterministicTerrain();

private:
    [[nodiscard]] std::size_t index(int x, int y, int z) const;

    std::vector<BlockType> blocks_;
};

struct MeshVertex {
    glm::vec3 position{0.0f};
    glm::vec3 normal{0.0f, 1.0f, 0.0f};
    glm::vec2 uv{0.0f};
};

struct MeshStats {
    std::uint32_t visibleFaceCount = 0;
    std::uint32_t vertexCount = 0;
    std::uint32_t indexCount = 0;
};

struct MeshData {
    std::vector<MeshVertex> vertices;
    std::vector<std::uint32_t> indices;
    MeshStats stats;
};

class VoxelMeshBuilder {
public:
    [[nodiscard]] static MeshData build(const World& world);
    [[nodiscard]] static MeshData buildUnitCube(AtlasTile tile);
    [[nodiscard]] static AtlasTile tileForFace(BlockType block, const glm::ivec3& normal);
};

struct RaycastHit {
    bool hit = false;
    VoxelCoord voxel{};
    VoxelCoord previousEmpty{};
    glm::ivec3 normal{0};
    float distance = 0.0f;
};

[[nodiscard]] RaycastHit raycastVoxels(const World& world,
                                       const glm::vec3& origin,
                                       const glm::vec3& direction,
                                       float maxDistance);

struct Camera {
    glm::vec3 position{0.0f, 4.0f, 0.0f};
    float yawDegrees = -90.0f;
    float pitchDegrees = 0.0f;
    float fieldOfViewDegrees = 70.0f;
    float aspectRatio = 16.0f / 9.0f;
    float nearPlane = 0.1f;
    float farPlane = 120.0f;
    float mouseSensitivity = 0.10f;

    void applyMouseDelta(float xOffset, float yOffset);
    void setAspectRatio(float ratio);
    [[nodiscard]] glm::vec3 forward() const;
    [[nodiscard]] glm::vec3 horizontalForward() const;
    [[nodiscard]] glm::vec3 right() const;
    [[nodiscard]] glm::mat4 viewMatrix() const;
    [[nodiscard]] glm::mat4 projectionMatrix() const;
};

struct InputMovement {
    bool forward = false;
    bool back = false;
    bool left = false;
    bool right = false;
    bool jump = false;
    bool reset = false;
};

class Player {
public:
    Player();

    void reset(const World& world);
    void resetTo(const glm::vec3& position);
    void update(const World& world, const InputMovement& input, float yawDegrees, float deltaSeconds);
    void update(const InputMovement& input,
                float yawDegrees,
                float deltaSeconds,
                const std::function<bool(const AABB&)>& collides,
                const glm::vec2& horizontalBounds);
    void update(const InputMovement& input,
                float yawDegrees,
                float deltaSeconds,
                const std::function<bool(const AABB&)>& collides,
                const glm::vec2& horizontalBounds,
                bool inWater);

    [[nodiscard]] glm::vec3 position() const;
    [[nodiscard]] glm::vec3 velocity() const;
    [[nodiscard]] glm::vec3 eyePosition() const;
    [[nodiscard]] AABB bounds() const;
    [[nodiscard]] AABB boundsAt(const glm::vec3& position) const;
    [[nodiscard]] bool grounded() const;

    static constexpr float kRadius = 0.32f;
    static constexpr float kHeight = 1.80f;
    static constexpr float kEyeHeight = 1.62f;
    static constexpr float kMoveSpeed = 5.0f;
    static constexpr float kGravity = -22.0f;
    static constexpr float kJumpSpeed = 8.0f;
    static constexpr float kSwimSpeedRatio = 0.68f;
    static constexpr float kWaterGravity = -4.5f;
    static constexpr float kWaterRiseSpeed = 3.2f;
    static constexpr float kWaterSinkSpeed = -0.85f;
    static constexpr float kWaterMaxFallSpeed = -3.0f;
    static constexpr float kMaxDeltaSeconds = 0.05f;

private:
    [[nodiscard]] bool collidesAt(const World& world, const glm::vec3& position) const;
    [[nodiscard]] bool collidesAt(const std::function<bool(const AABB&)>& collides, const glm::vec3& position) const;
    [[nodiscard]] bool onGround(const World& world) const;
    [[nodiscard]] bool onGround(const std::function<bool(const AABB&)>& collides) const;
    void moveAxis(const World& world, int axis, float amount);
    void moveAxis(const std::function<bool(const AABB&)>& collides, int axis, float amount, const glm::vec2& horizontalBounds);
    void clampHorizontalBounds();
    void clampHorizontalBounds(const glm::vec2& horizontalBounds);

    glm::vec3 position_{0.0f};
    glm::vec3 velocity_{0.0f};
    bool grounded_ = false;
};

enum class EditStatus {
    Changed,
    OutOfBounds,
    MissingTarget,
    OccupiedDestination,
    PlayerIntersection
};

struct EditResult {
    EditStatus status = EditStatus::MissingTarget;
    bool changed = false;
};

[[nodiscard]] EditResult removeBlock(World& world, const VoxelCoord& target);
[[nodiscard]] EditResult placeBlock(World& world,
                                    const VoxelCoord& target,
                                    BlockType type,
                                    const AABB& playerBounds);

[[nodiscard]] bool aabbIntersectsWorld(const World& world, const AABB& bounds);
[[nodiscard]] glm::mat4 crystalModelMatrix(float timeSeconds);

} // namespace voxel



