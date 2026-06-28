#include "VoxelWorld/Core.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <stdexcept>

namespace voxel {
namespace {

constexpr float kEpsilon = 0.0001f;

struct FaceDefinition {
    glm::ivec3 normal;
    std::array<glm::vec3, 4> corners;
};

const std::array<FaceDefinition, 6>& faceDefinitions()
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

std::array<glm::vec2, 4> atlasUvs(AtlasTile tile)
{
    const float tileWidth = 1.0f / static_cast<float>(kAtlasTileCount);
    const float minU = static_cast<float>(tile) * tileWidth;
    const float maxU = minU + tileWidth;
    return {{{minU, 0.0f}, {minU, 1.0f}, {maxU, 1.0f}, {maxU, 0.0f}}};
}

int terrainHeightFor(int x, int z)
{
    const int cx = kWorldWidth / 2;
    const int cz = kWorldDepth / 2;
    if (std::abs(x - cx) <= 3 && std::abs(z - cz) <= 3) {
        return 4;
    }

    const int wave = (x * 17 + z * 31 + x * z * 3 + (x - z) * (x - z)) % 5;
    return 3 + std::abs(wave);
}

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

void appendFace(MeshData& mesh, const glm::ivec3& block, const FaceDefinition& face, AtlasTile tile)
{
    if (mesh.vertices.size() > static_cast<std::size_t>(std::numeric_limits<std::uint32_t>::max() - 4U)) {
        throw std::overflow_error("Voxel mesh exceeded 32-bit index capacity.");
    }

    const auto uvs = atlasUvs(tile);
    const auto baseIndex = static_cast<std::uint32_t>(mesh.vertices.size());
    const glm::vec3 blockOffset{block};
    const glm::vec3 normal{face.normal};

    for (std::size_t i = 0; i < face.corners.size(); ++i) {
        mesh.vertices.push_back({blockOffset + face.corners[i], normal, uvs[i]});
    }

    mesh.indices.insert(mesh.indices.end(),
                        {baseIndex + 0U, baseIndex + 1U, baseIndex + 2U,
                         baseIndex + 0U, baseIndex + 2U, baseIndex + 3U});
    ++mesh.stats.visibleFaceCount;
}

} // namespace

bool operator==(const VoxelCoord& lhs, const VoxelCoord& rhs)
{
    return lhs.x == rhs.x && lhs.y == rhs.y && lhs.z == rhs.z;
}

bool operator!=(const VoxelCoord& lhs, const VoxelCoord& rhs)
{
    return !(lhs == rhs);
}

glm::ivec3 toVec3(const VoxelCoord& coord)
{
    return {coord.x, coord.y, coord.z};
}

VoxelCoord toCoord(const glm::ivec3& coord)
{
    return {coord.x, coord.y, coord.z};
}

std::string blockName(BlockType type)
{
    switch (type) {
    case BlockType::Air:
        return "Air";
    case BlockType::Grass:
        return "Çim Blok";
    case BlockType::Dirt:
        return "Toprak";
    case BlockType::Stone:
        return "Taş";
    case BlockType::Sand:
        return "Kum";
    case BlockType::Water:
        return "Su";
    case BlockType::Log:
        return "Kütük";
    case BlockType::Leaves:
        return "Yaprak";
    case BlockType::Planks:
        return "Tahta";
    case BlockType::Glass:
        return "Cam";
    case BlockType::CraftingTable:
        return "Çalışma Masası";
    case BlockType::TallGrass:
        return "Uzun Ot";
    case BlockType::FlowerRed:
        return "Kırmızı Çiçek";
    case BlockType::FlowerYellow:
        return "Sarı Çiçek";
    case BlockType::Wheat:
        return "Buğday";
    case BlockType::Berries:
        return "Orman Meyvesi";
    }
    return "Unknown";
}

bool isSolid(BlockType type)
{
    return type != BlockType::Air && type != BlockType::Water &&
           type != BlockType::TallGrass && type != BlockType::FlowerRed &&
           type != BlockType::FlowerYellow && type != BlockType::Wheat &&
           type != BlockType::Berries;
}

bool AABB::overlaps(const AABB& other) const
{
    return min.x < other.max.x && max.x > other.min.x &&
           min.y < other.max.y && max.y > other.min.y &&
           min.z < other.max.z && max.z > other.min.z;
}

AABB AABB::translated(const glm::vec3& delta) const
{
    return {min + delta, max + delta};
}

World::World()
    : blocks_(static_cast<std::size_t>(kWorldWidth * kWorldHeight * kWorldDepth), BlockType::Air)
{
}

bool World::inBounds(int x, int y, int z) const
{
    return x >= 0 && x < kWorldWidth &&
           y >= 0 && y < kWorldHeight &&
           z >= 0 && z < kWorldDepth;
}

bool World::inBounds(const VoxelCoord& coord) const
{
    return inBounds(coord.x, coord.y, coord.z);
}

BlockType World::get(int x, int y, int z) const
{
    if (!inBounds(x, y, z)) {
        return BlockType::Air;
    }
    return blocks_[index(x, y, z)];
}

BlockType World::get(const VoxelCoord& coord) const
{
    return get(coord.x, coord.y, coord.z);
}

bool World::set(int x, int y, int z, BlockType type)
{
    if (!inBounds(x, y, z)) {
        return false;
    }
    blocks_[index(x, y, z)] = type;
    return true;
}

bool World::set(const VoxelCoord& coord, BlockType type)
{
    return set(coord.x, coord.y, coord.z, type);
}

bool World::solidAt(int x, int y, int z) const
{
    return isSolid(get(x, y, z));
}

bool World::solidAt(const VoxelCoord& coord) const
{
    return solidAt(coord.x, coord.y, coord.z);
}

AABB World::blockBounds(const VoxelCoord& coord) const
{
    const glm::vec3 minCorner{coord.x, coord.y, coord.z};
    return {minCorner, minCorner + glm::vec3{1.0f}};
}

int World::surfaceHeightAt(int x, int z) const
{
    if (x < 0 || x >= kWorldWidth || z < 0 || z >= kWorldDepth) {
        return -1;
    }

    for (int y = kWorldHeight - 1; y >= 0; --y) {
        if (solidAt(x, y, z)) {
            return y;
        }
    }
    return -1;
}

glm::vec3 World::safeSpawnPosition() const
{
    const int sx = kWorldWidth / 2;
    const int sz = kWorldDepth / 2;
    const int surface = std::max(0, surfaceHeightAt(sx, sz));
    return {static_cast<float>(sx) + 0.5f, static_cast<float>(surface) + 1.02f, static_cast<float>(sz) + 0.5f};
}

const std::vector<BlockType>& World::blocks() const
{
    return blocks_;
}

void World::clear(BlockType fill)
{
    std::fill(blocks_.begin(), blocks_.end(), fill);
}

void World::generateDeterministicTerrain()
{
    clear();

    for (int z = 0; z < kWorldDepth; ++z) {
        for (int x = 0; x < kWorldWidth; ++x) {
            const int height = std::min(kWorldHeight - 3, terrainHeightFor(x, z));
            for (int y = 0; y <= height; ++y) {
                BlockType type = BlockType::Stone;
                if (y == height) {
                    type = BlockType::Grass;
                } else if (y >= height - 2) {
                    type = BlockType::Dirt;
                }
                (void)set(x, y, z, type);
            }
        }
    }
}

std::size_t World::index(int x, int y, int z) const
{
    return static_cast<std::size_t>((z * kWorldHeight + y) * kWorldWidth + x);
}

MeshData VoxelMeshBuilder::build(const World& world)
{
    MeshData mesh;
    mesh.vertices.reserve(8192);
    mesh.indices.reserve(12288);

    for (int z = 0; z < kWorldDepth; ++z) {
        for (int y = 0; y < kWorldHeight; ++y) {
            for (int x = 0; x < kWorldWidth; ++x) {
                const BlockType block = world.get(x, y, z);
                if (!isSolid(block)) {
                    continue;
                }

                const glm::ivec3 coord{x, y, z};
                for (const FaceDefinition& face : faceDefinitions()) {
                    const glm::ivec3 neighbor = coord + face.normal;
                    if (!world.solidAt(neighbor.x, neighbor.y, neighbor.z)) {
                        appendFace(mesh, coord, face, tileForFace(block, face.normal));
                    }
                }
            }
        }
    }

    mesh.stats.vertexCount = static_cast<std::uint32_t>(mesh.vertices.size());
    mesh.stats.indexCount = static_cast<std::uint32_t>(mesh.indices.size());
    return mesh;
}

MeshData VoxelMeshBuilder::buildUnitCube(AtlasTile tile)
{
    MeshData mesh;
    for (const FaceDefinition& face : faceDefinitions()) {
        appendFace(mesh, {0, 0, 0}, face, tile);
    }
    mesh.stats.vertexCount = static_cast<std::uint32_t>(mesh.vertices.size());
    mesh.stats.indexCount = static_cast<std::uint32_t>(mesh.indices.size());
    return mesh;
}

AtlasTile VoxelMeshBuilder::tileForFace(BlockType block, const glm::ivec3& normal)
{
    switch (block) {
    case BlockType::Grass:
        return normal.y > 0 ? AtlasTile::GrassTop : AtlasTile::GrassSide;
    case BlockType::Dirt:
        return AtlasTile::Dirt;
    case BlockType::Stone:
        return AtlasTile::Stone;
    case BlockType::Sand:
        return AtlasTile::Sand;
    case BlockType::Water:
        return AtlasTile::Water;
    case BlockType::Log:
        return normal.y == 0 ? AtlasTile::LogSide : AtlasTile::LogTop;
    case BlockType::Leaves:
        return AtlasTile::Leaves;
    case BlockType::Planks:
        return AtlasTile::Planks;
    case BlockType::Glass:
        return AtlasTile::Glass;
    case BlockType::CraftingTable:
        return normal.y > 0 ? AtlasTile::CraftingTableTop : AtlasTile::CraftingTableSide;
    case BlockType::TallGrass:
        return AtlasTile::TallGrass;
    case BlockType::FlowerRed:
        return AtlasTile::FlowerRed;
    case BlockType::FlowerYellow:
        return AtlasTile::FlowerYellow;
    case BlockType::Wheat:
        return AtlasTile::Wheat;
    case BlockType::Berries:
        return AtlasTile::Berries;
    case BlockType::Air:
        break;
    }
    return AtlasTile::Dirt;
}

RaycastHit raycastVoxels(const World& world,
                         const glm::vec3& origin,
                         const glm::vec3& direction,
                         float maxDistance)
{
    RaycastHit result;
    if (maxDistance <= 0.0f || glm::length(direction) <= kEpsilon) {
        return result;
    }

    const glm::vec3 dir = glm::normalize(direction);
    glm::ivec3 cell{static_cast<int>(std::floor(origin.x)),
                    static_cast<int>(std::floor(origin.y)),
                    static_cast<int>(std::floor(origin.z))};
    glm::ivec3 previous = cell;

    if (!world.inBounds(cell.x, cell.y, cell.z)) {
        return result;
    }

    if (world.solidAt(cell.x, cell.y, cell.z)) {
        result.hit = true;
        result.voxel = toCoord(cell);
        result.previousEmpty = toCoord(cell);
        result.normal = {0, 0, 0};
        result.distance = 0.0f;
        return result;
    }

    const glm::ivec3 step{sign(dir.x), sign(dir.y), sign(dir.z)};
    glm::vec3 tMax{
        firstBoundary(origin.x, cell.x, step.x, dir.x),
        firstBoundary(origin.y, cell.y, step.y, dir.y),
        firstBoundary(origin.z, cell.z, step.z, dir.z)};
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

        if (distance > maxDistance || !world.inBounds(cell.x, cell.y, cell.z)) {
            break;
        }

        if (world.solidAt(cell.x, cell.y, cell.z)) {
            result.hit = true;
            result.voxel = toCoord(cell);
            result.previousEmpty = toCoord(previous);
            result.normal = normal;
            result.distance = distance;
            return result;
        }
    }

    return result;
}

void Camera::applyMouseDelta(float xOffset, float yOffset)
{
    yawDegrees += xOffset * mouseSensitivity;
    pitchDegrees += yOffset * mouseSensitivity;
    pitchDegrees = std::clamp(pitchDegrees, -89.0f, 89.0f);
}

void Camera::setAspectRatio(float ratio)
{
    aspectRatio = std::max(0.1f, ratio);
}

glm::vec3 Camera::forward() const
{
    const float yaw = glm::radians(yawDegrees);
    const float pitch = glm::radians(pitchDegrees);
    glm::vec3 direction;
    direction.x = std::cos(yaw) * std::cos(pitch);
    direction.y = std::sin(pitch);
    direction.z = std::sin(yaw) * std::cos(pitch);
    return glm::normalize(direction);
}

glm::vec3 Camera::horizontalForward() const
{
    glm::vec3 flat = forward();
    flat.y = 0.0f;
    if (glm::length(flat) <= kEpsilon) {
        return {0.0f, 0.0f, -1.0f};
    }
    return glm::normalize(flat);
}

glm::vec3 Camera::right() const
{
    return glm::normalize(glm::cross(horizontalForward(), {0.0f, 1.0f, 0.0f}));
}

glm::mat4 Camera::viewMatrix() const
{
    return glm::lookAt(position, position + forward(), {0.0f, 1.0f, 0.0f});
}

glm::mat4 Camera::projectionMatrix() const
{
    return glm::perspective(glm::radians(fieldOfViewDegrees), aspectRatio, nearPlane, farPlane);
}

Player::Player() = default;

void Player::reset(const World& world)
{
    position_ = world.safeSpawnPosition();
    velocity_ = {0.0f, 0.0f, 0.0f};
    grounded_ = false;
}
void Player::resetTo(const glm::vec3& position)
{
    position_ = position;
    velocity_ = {0.0f, 0.0f, 0.0f};
    grounded_ = false;
}

void Player::update(const World& world, const InputMovement& input, float yawDegrees, float deltaSeconds)
{
    if (input.reset || position_.y < -8.0f) {
        reset(world);
    }

    const float dt = std::clamp(deltaSeconds, 0.0f, kMaxDeltaSeconds);
    grounded_ = onGround(world);

    if (input.jump && grounded_) {
        velocity_.y = kJumpSpeed;
        grounded_ = false;
    }

    const float yaw = glm::radians(yawDegrees);
    glm::vec3 forward{std::cos(yaw), 0.0f, std::sin(yaw)};
    if (glm::length(forward) <= kEpsilon) {
        forward = {0.0f, 0.0f, -1.0f};
    }
    forward = glm::normalize(forward);
    const glm::vec3 right = glm::normalize(glm::cross(forward, {0.0f, 1.0f, 0.0f}));

    glm::vec3 wish{0.0f};
    if (input.forward) {
        wish += forward;
    }
    if (input.back) {
        wish -= forward;
    }
    if (input.right) {
        wish += right;
    }
    if (input.left) {
        wish -= right;
    }

    if (glm::length(wish) > kEpsilon) {
        wish = glm::normalize(wish);
    }

    const glm::vec3 horizontal = wish * (kMoveSpeed * dt);
    moveAxis(world, 0, horizontal.x);
    moveAxis(world, 2, horizontal.z);

    velocity_.y += kGravity * dt;
    moveAxis(world, 1, velocity_.y * dt);
    grounded_ = onGround(world);

    if (position_.y < -8.0f) {
        reset(world);
    }
}
void Player::update(const InputMovement& input,
                    float yawDegrees,
                    float deltaSeconds,
                    const std::function<bool(const AABB&)>& collides,
                    const glm::vec2& horizontalBounds)
{
    update(input, yawDegrees, deltaSeconds, collides, horizontalBounds, false);
}

void Player::update(const InputMovement& input,
                    float yawDegrees,
                    float deltaSeconds,
                    const std::function<bool(const AABB&)>& collides,
                    const glm::vec2& horizontalBounds,
                    bool inWater)
{
    const float dt = std::clamp(deltaSeconds, 0.0f, kMaxDeltaSeconds);
    grounded_ = onGround(collides);

    if (inWater) {
        if (input.jump) {
            velocity_.y = kWaterRiseSpeed;
        } else if (velocity_.y > kWaterSinkSpeed) {
            velocity_.y = std::max(kWaterSinkSpeed, velocity_.y + kWaterGravity * dt);
        }
    } else if (input.jump && grounded_) {
        velocity_.y = kJumpSpeed;
        grounded_ = false;
    }

    const float yaw = glm::radians(yawDegrees);
    glm::vec3 forward{std::cos(yaw), 0.0f, std::sin(yaw)};
    if (glm::length(forward) <= kEpsilon) {
        forward = {0.0f, 0.0f, -1.0f};
    }
    forward = glm::normalize(forward);
    const glm::vec3 right = glm::normalize(glm::cross(forward, {0.0f, 1.0f, 0.0f}));

    glm::vec3 wish{0.0f};
    if (input.forward) {
        wish += forward;
    }
    if (input.back) {
        wish -= forward;
    }
    if (input.right) {
        wish += right;
    }
    if (input.left) {
        wish -= right;
    }

    if (glm::length(wish) > kEpsilon) {
        wish = glm::normalize(wish);
    }

    const float speed = kMoveSpeed * (inWater ? kSwimSpeedRatio : 1.0f);
    const glm::vec3 horizontal = wish * (speed * dt);
    moveAxis(collides, 0, horizontal.x, horizontalBounds);
    moveAxis(collides, 2, horizontal.z, horizontalBounds);

    if (!inWater) {
        velocity_.y += kGravity * dt;
    }
    if (inWater) {
        velocity_.y = std::max(velocity_.y, kWaterMaxFallSpeed);
    }
    moveAxis(collides, 1, velocity_.y * dt, horizontalBounds);
    grounded_ = onGround(collides);
}

glm::vec3 Player::position() const
{
    return position_;
}

glm::vec3 Player::velocity() const
{
    return velocity_;
}

glm::vec3 Player::eyePosition() const
{
    return position_ + glm::vec3{0.0f, kEyeHeight, 0.0f};
}

AABB Player::bounds() const
{
    return boundsAt(position_);
}

AABB Player::boundsAt(const glm::vec3& position) const
{
    return {{position.x - kRadius, position.y, position.z - kRadius},
            {position.x + kRadius, position.y + kHeight, position.z + kRadius}};
}

bool Player::grounded() const
{
    return grounded_;
}

bool Player::collidesAt(const World& world, const glm::vec3& position) const
{
    return aabbIntersectsWorld(world, boundsAt(position));
}
bool Player::collidesAt(const std::function<bool(const AABB&)>& collides, const glm::vec3& position) const
{
    return collides(boundsAt(position));
}

bool Player::onGround(const World& world) const
{
    const AABB probe = bounds().translated({0.0f, -0.04f, 0.0f});
    return aabbIntersectsWorld(world, probe);
}
bool Player::onGround(const std::function<bool(const AABB&)>& collides) const
{
    const AABB probe = bounds().translated({0.0f, -0.04f, 0.0f});
    return collides(probe);
}

void Player::moveAxis(const World& world, int axis, float amount)
{
    if (std::abs(amount) <= kEpsilon) {
        return;
    }

    const int steps = std::max(1, static_cast<int>(std::ceil(std::abs(amount) / 0.15f)));
    const float stepAmount = amount / static_cast<float>(steps);

    for (int i = 0; i < steps; ++i) {
        glm::vec3 next = position_;
        next[axis] += stepAmount;

        if (axis != 1) {
            next.x = std::clamp(next.x, kRadius, static_cast<float>(kWorldWidth) - kRadius);
            next.z = std::clamp(next.z, kRadius, static_cast<float>(kWorldDepth) - kRadius);
        }

        if (collidesAt(world, next)) {
            if (axis == 1) {
                if (stepAmount < 0.0f) {
                    grounded_ = true;
                }
                velocity_.y = 0.0f;
            }
            break;
        }

        position_ = next;
    }

    clampHorizontalBounds();
}

void Player::clampHorizontalBounds()
{
    position_.x = std::clamp(position_.x, kRadius, static_cast<float>(kWorldWidth) - kRadius);
    position_.z = std::clamp(position_.z, kRadius, static_cast<float>(kWorldDepth) - kRadius);
}
void Player::moveAxis(const std::function<bool(const AABB&)>& collides, int axis, float amount, const glm::vec2& horizontalBounds)
{
    if (std::abs(amount) <= kEpsilon) {
        return;
    }

    const int steps = std::max(1, static_cast<int>(std::ceil(std::abs(amount) / 0.15f)));
    const float stepAmount = amount / static_cast<float>(steps);

    for (int i = 0; i < steps; ++i) {
        glm::vec3 next = position_;
        next[axis] += stepAmount;

        if (axis != 1) {
            next.x = std::clamp(next.x, kRadius, horizontalBounds.x - kRadius);
            next.z = std::clamp(next.z, kRadius, horizontalBounds.y - kRadius);
        }

        if (collidesAt(collides, next)) {
            if (axis == 1) {
                if (stepAmount < 0.0f) {
                    grounded_ = true;
                }
                velocity_.y = 0.0f;
            }
            break;
        }

        position_ = next;
    }

    clampHorizontalBounds(horizontalBounds);
}

void Player::clampHorizontalBounds(const glm::vec2& horizontalBounds)
{
    position_.x = std::clamp(position_.x, kRadius, horizontalBounds.x - kRadius);
    position_.z = std::clamp(position_.z, kRadius, horizontalBounds.y - kRadius);
}

EditResult removeBlock(World& world, const VoxelCoord& target)
{
    if (!world.inBounds(target)) {
        return {EditStatus::OutOfBounds, false};
    }
    if (!world.solidAt(target)) {
        return {EditStatus::MissingTarget, false};
    }
    (void)world.set(target, BlockType::Air);
    return {EditStatus::Changed, true};
}

EditResult placeBlock(World& world,
                      const VoxelCoord& target,
                      BlockType type,
                      const AABB& playerBounds)
{
    if (!world.inBounds(target)) {
        return {EditStatus::OutOfBounds, false};
    }
    if (world.get(target) != BlockType::Air) {
        return {EditStatus::OccupiedDestination, false};
    }
    if (world.blockBounds(target).overlaps(playerBounds)) {
        return {EditStatus::PlayerIntersection, false};
    }
    (void)world.set(target, type);
    return {EditStatus::Changed, true};
}

bool aabbIntersectsWorld(const World& world, const AABB& bounds)
{
    if (bounds.min.x < 0.0f || bounds.max.x > static_cast<float>(kWorldWidth) ||
        bounds.min.z < 0.0f || bounds.max.z > static_cast<float>(kWorldDepth) ||
        bounds.min.y < 0.0f) {
        return true;
    }

    const int minX = static_cast<int>(std::floor(bounds.min.x));
    const int maxX = static_cast<int>(std::floor(bounds.max.x - kEpsilon));
    const int minY = std::max(0, static_cast<int>(std::floor(bounds.min.y)));
    const int maxY = std::min(kWorldHeight - 1, static_cast<int>(std::floor(bounds.max.y - kEpsilon)));
    const int minZ = static_cast<int>(std::floor(bounds.min.z));
    const int maxZ = static_cast<int>(std::floor(bounds.max.z - kEpsilon));

    for (int z = minZ; z <= maxZ; ++z) {
        for (int y = minY; y <= maxY; ++y) {
            for (int x = minX; x <= maxX; ++x) {
                if (world.solidAt(x, y, z) && world.blockBounds({x, y, z}).overlaps(bounds)) {
                    return true;
                }
            }
        }
    }
    return false;
}

glm::mat4 crystalModelMatrix(float timeSeconds)
{
    const glm::vec3 position{23.5f, 7.0f, 23.5f};
    const float pulse = 0.85f + 0.15f * std::sin(timeSeconds * 2.0f);
    glm::mat4 model{1.0f};
    model = glm::translate(model, position);
    model = glm::rotate(model, timeSeconds, glm::normalize(glm::vec3{0.4f, 1.0f, 0.2f}));
    model = glm::scale(model, glm::vec3{pulse});
    return model;
}

} // namespace voxel



