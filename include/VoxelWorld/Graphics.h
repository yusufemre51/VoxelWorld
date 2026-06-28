#pragma once

#include <array>

#include <cstddef>
#include <deque>
#include <filesystem>
#include <memory>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "VoxelWorld/Core.h"
#include "VoxelWorld/Survival.h"

struct GLFWwindow;

namespace voxel {

void logStartupCheckpoint(const char* checkpoint);

class ChunkWorker;
constexpr int kAnimalAtlasMaterialCount = 8;

class ResourceLocator {
public:
    static ResourceLocator fromExecutable();

    [[nodiscard]] std::filesystem::path resolve(const std::filesystem::path& relative) const;
    [[nodiscard]] const std::filesystem::path& executableDirectory() const;

private:
    explicit ResourceLocator(std::filesystem::path executableDirectory);

    std::filesystem::path executableDirectory_;
};

class ShaderProgram {
public:
    ShaderProgram() = default;
    ~ShaderProgram();

    ShaderProgram(const ShaderProgram&) = delete;
    ShaderProgram& operator=(const ShaderProgram&) = delete;

    void loadFromFiles(const std::filesystem::path& vertexPath, const std::filesystem::path& fragmentPath);
    void destroy();
    void use() const;
    void setInt(const std::string& name, int value) const;
    void setFloat(const std::string& name, float value) const;
    void setVec3(const std::string& name, const glm::vec3& value) const;
    void setMat4(const std::string& name, const glm::mat4& value) const;
    [[nodiscard]] unsigned int id() const;

private:
    [[nodiscard]] int uniformLocation(const std::string& name) const;

    unsigned int id_ = 0;
};

class Texture2D {
public:
    Texture2D() = default;
    ~Texture2D();

    Texture2D(const Texture2D&) = delete;
    Texture2D& operator=(const Texture2D&) = delete;

    void loadFromFile(const std::filesystem::path& path);
    void bind(unsigned int unit) const;
    void destroy();

private:
    unsigned int id_ = 0;
    int width_ = 0;
    int height_ = 0;
};

class GlMesh {
public:
    GlMesh() = default;
    ~GlMesh();

    GlMesh(const GlMesh&) = delete;
    GlMesh& operator=(const GlMesh&) = delete;
    GlMesh(GlMesh&& other) noexcept;
    GlMesh& operator=(GlMesh&& other) noexcept;

    void upload(const MeshData& mesh);
    void draw() const;
    void destroy();
    [[nodiscard]] std::uint32_t indexCount() const;

private:
    unsigned int vao_ = 0;
    unsigned int vbo_ = 0;
    unsigned int ebo_ = 0;
    std::uint32_t indexCount_ = 0;
};

struct PendingChunkMeshUpload {
    ChunkCoordinate coord{};
    int meshRevision = 0;
    int priority = 0;
    LayeredMeshData mesh{};
};


enum class UiSlotTargetKind {
    None = 0,
    Inventory,
    Hotbar,
    Crafting,
    Output
};

struct UiSlotTarget {
    UiSlotTargetKind kind = UiSlotTargetKind::None;
    int index = -1;
};

enum class DragSourceKind {
    None = 0,
    Inventory,
    Crafting,
    Output
};

struct DragState {
    bool active = false;
    bool rightButton = false;
    bool fromOutput = false;
    bool outputFromTable = false;
    DragSourceKind sourceKind = DragSourceKind::None;
    int sourceIndex = -1;
    ItemStack stack{};
    std::unordered_set<int> rightVisitedTargets;
};
struct ChunkGpuMeshes {
    GlMesh opaque;
    GlMesh transparent;
    GlMesh cutout;
};

class Application {
public:
    Application();
    ~Application();

    Application(const Application&) = delete;
    Application& operator=(const Application&) = delete;

    int run();

private:
    static void framebufferCallback(GLFWwindow* window, int width, int height);
    static void mouseCallback(GLFWwindow* window, double x, double y);
    static void scrollCallback(GLFWwindow* window, double xOffset, double yOffset);
    static void focusCallback(GLFWwindow* window, int focused);

    void initialize();
    void mainLoop();
    void cleanup();
    void processInput(float deltaSeconds);
    void render(float timeSeconds);
    const std::vector<ChunkCoordinate>& activeChunkOrder(int renderRadius);
    [[nodiscard]] std::vector<ChunkCoordinate> criticalChunkList() const;
    [[nodiscard]] bool isCriticalChunk(ChunkCoordinate coord) const;
    [[nodiscard]] int chunkPriority(ChunkCoordinate coord, int renderRadius) const;
    [[nodiscard]] int criticalReadyCount() const;
    [[nodiscard]] bool criticalChunksReady() const;
    [[nodiscard]] int readyChunkRadius() const;
    void scheduleChunkJobs(int renderRadius);
    void collectChunkWorkerResults(int maxCount, float budgetMs);
    void setupUiMeshResources();
    void prepareInitialWorldLoading();
    void updateChunkMeshes();
    enum class VisibleChunkStage { Missing, QueuedForGeneration, Generated, QueuedForMesh, QueuedForUpload, Uploaded };
    struct VisibleChunkProgress {
        VisibleChunkStage stage = VisibleChunkStage::Missing;
        int revision = 0;
        int retryCount = 0;
        double stageStartedSeconds = 0.0;
        double lastDiagnosticSeconds = 0.0;
    };
    [[nodiscard]] VisibleChunkStage visibleChunkStage(ChunkCoordinate coord, int& revision) const;
    void updateVisibleChunkWatchdog(int renderRadius);
    int uploadPendingChunkMeshes(int maxCount, float budgetMs);
    void createOutlineMesh();
    void createCrosshairMesh();
    void createAnimalMeshes();
    void renderSelectionOutline() const;
    void renderCrosshair() const;
    void renderAnimalInstances(float timeSeconds) const;
    void renderAnimalPart(const glm::mat4& root, const glm::vec3& minCorner, const glm::vec3& size, int materialTile, float swingRadians = 0.0f) const;
    void renderUi(float timeSeconds);
    void appendLoadingOverlay(std::vector<UiQuad>& quads) const;
    void appendStackIconQuads(std::vector<UiQuad>& quads, const ItemStack& stack, glm::vec2 min, glm::vec2 max) const;
    void appendDragVisuals(std::vector<UiQuad>& quads) const;
    void appendItemTooltip(std::vector<UiQuad>& quads) const;
    void appendWorldItemLabel(std::vector<UiQuad>& quads) const;
    void renderUiQuads(const std::vector<UiQuad>& quads);
    bool inventorySlotAt(double mouseX, double mouseY, int& slotIndex) const;
    bool hotbarSlotAt(double mouseX, double mouseY, int& slotIndex) const;
    [[nodiscard]] UiSlotTarget uiSlotTargetAt(double mouseX, double mouseY) const;
    [[nodiscard]] int targetKey(const UiSlotTarget& target) const;
    [[nodiscard]] bool canDropHeldStackOn(const UiSlotTarget& target) const;
    [[nodiscard]] const ItemStack* stackForTarget(const UiSlotTarget& target) const;
    ItemStack* stackForTarget(const UiSlotTarget& target);
    void handleUiMouse(bool leftPressed, bool rightPressed, bool leftEdge, bool rightEdge, bool leftReleased, bool rightReleased);
    void beginLeftDrag(const UiSlotTarget& target);
    void finishLeftDrag(const UiSlotTarget& target);
    void beginRightDrag(const UiSlotTarget& target);
    void placeOneFromDrag(const UiSlotTarget& target);
    void cancelDragToSourceOrInventory();
    void clearDrag();
    bool craftOutputIntoTarget(const UiSlotTarget& target);
    bool craftingSlotAt(double mouseX, double mouseY, int& slotIndex, bool& outputSlot) const;
    void closeCraftingGrid(CraftingGrid& grid);
    void closeOpenInventory();
    void setCursorCaptured(bool captured);

    struct UiVertex {
        glm::vec2 position;
        glm::vec4 color;
        glm::vec2 uv;
        float textured = 0.0f;
    };

    GLFWwindow* window_ = nullptr;
    int width_ = 1280;
    int height_ = 720;
    bool initializedGlfw_ = false;
    bool cursorCaptured_ = true;
    bool firstMouse_ = true;
    double lastMouseX_ = 0.0;
    double lastMouseY_ = 0.0;
    bool previousLeftButton_ = false;
    bool previousRightButton_ = false;
    bool previousEKey_ = false;
    bool previousQKey_ = false;
    double pendingScrollY_ = 0.0;
    bool inventoryOpen_ = false;
    bool tableOpen_ = false;
    float attackCooldownSeconds_ = 0.0f;
    float waterSwimSoundTimer_ = 0.0f;
    float drowningSoundTimer_ = 0.0f;
    bool cameraUnderwater_ = false;
    bool previousCameraUnderwater_ = false;
    bool firstFrameRendered_ = false;
    bool initialWorldReady_ = false;
    int loadingReadyChunks_ = 0;
    float lastMeasuredFrameMs_ = 16.0f;
    glm::vec3 previousPlayerPosition_{0.0f};
    glm::vec3 recentMovementDirection_{0.0f};
    ChunkCoordinate cachedActiveCenter_{-1, -1};
    int cachedActiveRenderRadius_ = -1;
    std::vector<ChunkCoordinate> cachedActiveOrder_;
    bool cachedActiveLoadingState_ = true;
    std::vector<ChunkCoordinate> criticalChunks_;
    DragState drag_;
    TargetResult currentTarget_{};

    ResourceLocator locator_;
    ChunkManager chunks_;
    Inventory inventory_;
    RecipeBook recipes_;
    CraftingGrid playerCrafting_;
    CraftingGrid tableCrafting_;
    MiningController mining_;
    HealthComponent health_;
    HungerComponent hunger_;
    FallDamageTracker fallDamage_;
    OxygenComponent oxygen_;
    ItemEntitySystem itemEntities_;
    AnimalManager animals_;
    AudioEngine audio_;
    HudController hud_;
    UiRenderer ui_;
    Player player_;
    Camera camera_;
    ChunkRaycastHit selection_;
    PerformanceCounters performanceCounters_{};
    std::unique_ptr<ChunkWorker> chunkWorker_;
    std::deque<PendingChunkMeshUpload> pendingChunkMeshUploads_;
    std::unordered_map<ChunkCoordinate, int, ChunkCoordinateHash> generationJobVersions_;
    std::unordered_map<ChunkCoordinate, VisibleChunkProgress, ChunkCoordinateHash> visibleChunkProgress_;
    int nextChunkJobRevision_ = 1;
    std::unordered_map<ChunkCoordinate, ChunkGpuMeshes, ChunkCoordinateHash> chunkMeshes_;
    GlMesh crystalMesh_;
    std::array<GlMesh, kAnimalAtlasMaterialCount> animalMaterialMeshes_;
    Texture2D atlas_;
    Texture2D uiAtlas_;
    Texture2D animalAtlas_;
    ShaderProgram voxelShader_;
    ShaderProgram lineShader_;
    ShaderProgram crosshairShader_;
    ShaderProgram uiShader_;
    unsigned int outlineVao_ = 0;
    unsigned int outlineVbo_ = 0;
    unsigned int outlineEbo_ = 0;
    unsigned int crosshairVao_ = 0;
    unsigned int crosshairVbo_ = 0;
    unsigned int uiVao_ = 0;
    unsigned int uiVbo_ = 0;
    std::size_t uiVertexCapacity_ = 0;
    std::vector<UiVertex> uiVertices_;
};

} // namespace voxel
