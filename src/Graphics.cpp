#include "VoxelWorld/Graphics.h"

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

#include <glad/glad.h>

#define GLFW_INCLUDE_NONE
#include <GLFW/glfw3.h>

#include <stb_image.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <unordered_set>
#include <unordered_map>
#include <thread>
#include <mutex>
#include <deque>
#include <condition_variable>
#include <cmath>
#include <cstddef>
#include <fstream>
#include <iostream>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <utility>
#include <vector>

#include <glm/gtc/type_ptr.hpp>


namespace voxel {

void logStartupCheckpoint(const char* checkpoint)
{
    using Clock = std::chrono::steady_clock;
    static const auto start = Clock::now();
    const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - start).count();
    std::cerr << "[startup] " << checkpoint << " elapsed=" << elapsed << "ms" << std::endl;
}

namespace {

constexpr int kRuntimeUiAtlasTileCount = 32;

struct FrameStageStat {
    double averageMs = 0.0;
    double recentMaxMs = 0.0;
    bool initialized = false;
    std::chrono::steady_clock::time_point nextWarning{};
};

std::mutex& profilerMutex()
{
    static std::mutex mutex;
    return mutex;
}

std::unordered_map<std::string, FrameStageStat>& profilerStats()
{
    static std::unordered_map<std::string, FrameStageStat> stats;
    return stats;
}

class FrameStageTimer {
public:
    explicit FrameStageTimer(const char* name)
        : name_(name), started_(std::chrono::steady_clock::now())
    {
    }

    ~FrameStageTimer()
    {
        const auto now = std::chrono::steady_clock::now();
        const double elapsedMs = std::chrono::duration<double, std::milli>(now - started_).count();
        std::lock_guard<std::mutex> lock(profilerMutex());
        FrameStageStat& stat = profilerStats()[name_];
        if (!stat.initialized) {
            stat.averageMs = elapsedMs;
            stat.recentMaxMs = elapsedMs;
            stat.nextWarning = now;
            stat.initialized = true;
        } else {
            stat.averageMs = stat.averageMs * 0.92 + elapsedMs * 0.08;
            stat.recentMaxMs = std::max(stat.recentMaxMs * 0.85, elapsedMs);
        }
        if (elapsedMs >= kFrameProfilerWarningMs && now >= stat.nextWarning) {
            std::cerr << "[perf] " << name_ << " took " << elapsedMs
                      << "ms avg=" << stat.averageMs
                      << "ms recentMax=" << stat.recentMaxMs << "ms\n";
            stat.nextWarning = now + std::chrono::seconds(1);
            stat.recentMaxMs = elapsedMs;
        }
    }

private:
    std::string name_;
    std::chrono::steady_clock::time_point started_;
};

struct AdaptiveWorkLimits {
    int completedResults = 1;
    int gpuUploads = 1;
};

AdaptiveWorkLimits adaptiveWorkLimits(float frameMs)
{
    if (frameMs < 12.0f) {
        return {4, 3};
    }
    if (frameMs < 18.0f) {
        return {2, 2};
    }
    return {1, 1};
}

bool validChunkForRuntime(ChunkCoordinate coord)
{
    return coord.x >= 0 && coord.x < kHorizontalChunkCount && coord.z >= 0 && coord.z < kHorizontalChunkCount;
}

bool itemStackValueEqual(const ItemStack& lhs, const ItemStack& rhs)
{
    return lhs.id == rhs.id && lhs.count == rhs.count && lhs.durability == rhs.durability;
}

std::string readTextFile(const std::filesystem::path& path)
{
    std::ifstream file(path, std::ios::binary);
    if (!file) {
        throw std::runtime_error("Cannot open shader file: " + path.string());
    }

    std::ostringstream stream;
    stream << file.rdbuf();
    std::string text = stream.str();
    if (text.empty()) {
        throw std::runtime_error("Shader file is empty: " + path.string());
    }
    return text;
}

std::string shaderInfoLog(unsigned int shader)
{
    int length = 0;
    glGetShaderiv(shader, GL_INFO_LOG_LENGTH, &length);
    if (length <= 1) {
        return {};
    }
    std::string log(static_cast<std::size_t>(length), '\0');
    glGetShaderInfoLog(shader, length, nullptr, log.data());
    return log;
}

std::string programInfoLog(unsigned int program)
{
    int length = 0;
    glGetProgramiv(program, GL_INFO_LOG_LENGTH, &length);
    if (length <= 1) {
        return {};
    }
    std::string log(static_cast<std::size_t>(length), '\0');
    glGetProgramInfoLog(program, length, nullptr, log.data());
    return log;
}

unsigned int compileShader(unsigned int type, const std::filesystem::path& path)
{
    const std::string source = readTextFile(path);
    const char* sourcePtr = source.c_str();
    const unsigned int shader = glCreateShader(type);
    glShaderSource(shader, 1, &sourcePtr, nullptr);
    glCompileShader(shader);

    int success = 0;
    glGetShaderiv(shader, GL_COMPILE_STATUS, &success);
    if (!success) {
        const std::string log = shaderInfoLog(shader);
        glDeleteShader(shader);
        throw std::runtime_error("Shader compile failed for " + path.string() + ":\n" + log);
    }
    return shader;
}

std::filesystem::path currentPath()
{
    std::error_code error;
    const auto path = std::filesystem::current_path(error);
    if (error) {
        return {};
    }
    return path;
}

std::filesystem::path weaklyCanonicalIfPossible(const std::filesystem::path& path)
{
    std::error_code error;
    const auto canonical = std::filesystem::weakly_canonical(path, error);
    if (error) {
        return path;
    }
    return canonical;
}

} // namespace

ResourceLocator::ResourceLocator(std::filesystem::path executableDirectory)
    : executableDirectory_(std::move(executableDirectory))
{
}

ResourceLocator ResourceLocator::fromExecutable()
{
#ifdef _WIN32
    std::array<char, MAX_PATH> buffer{};
    const DWORD length = GetModuleFileNameA(nullptr, buffer.data(), static_cast<DWORD>(buffer.size()));
    if (length == 0 || length >= buffer.size()) {
        return ResourceLocator{currentPath()};
    }
    return ResourceLocator{std::filesystem::path(buffer.data()).parent_path()};
#else
    return ResourceLocator{currentPath()};
#endif
}

std::filesystem::path ResourceLocator::resolve(const std::filesystem::path& relative) const
{
    const std::array<std::filesystem::path, 4> bases{
        executableDirectory_,
        currentPath(),
        executableDirectory_.parent_path(),
        currentPath().parent_path()};

    for (const auto& base : bases) {
        if (base.empty()) {
            continue;
        }
        const auto candidate = base / relative;
        if (std::filesystem::exists(candidate)) {
            return weaklyCanonicalIfPossible(candidate);
        }
    }

    throw std::runtime_error("Resource not found: " + relative.string());
}

const std::filesystem::path& ResourceLocator::executableDirectory() const
{
    return executableDirectory_;
}

ShaderProgram::~ShaderProgram()
{
    destroy();
}

void ShaderProgram::loadFromFiles(const std::filesystem::path& vertexPath, const std::filesystem::path& fragmentPath)
{
    destroy();
    const unsigned int vertex = compileShader(GL_VERTEX_SHADER, vertexPath);
    const unsigned int fragment = compileShader(GL_FRAGMENT_SHADER, fragmentPath);

    id_ = glCreateProgram();
    glAttachShader(id_, vertex);
    glAttachShader(id_, fragment);
    glLinkProgram(id_);

    glDeleteShader(vertex);
    glDeleteShader(fragment);

    int success = 0;
    glGetProgramiv(id_, GL_LINK_STATUS, &success);
    if (!success) {
        const std::string log = programInfoLog(id_);
        destroy();
        throw std::runtime_error("Shader link failed for " + vertexPath.string() + " and " + fragmentPath.string() + ":\n" + log);
    }
}

void ShaderProgram::destroy()
{
    if (id_ != 0) {
        glDeleteProgram(id_);
        id_ = 0;
    }
}

void ShaderProgram::use() const
{
    glUseProgram(id_);
}

void ShaderProgram::setInt(const std::string& name, int value) const
{
    glUniform1i(uniformLocation(name), value);
}

void ShaderProgram::setFloat(const std::string& name, float value) const
{
    glUniform1f(uniformLocation(name), value);
}

void ShaderProgram::setVec3(const std::string& name, const glm::vec3& value) const
{
    glUniform3fv(uniformLocation(name), 1, glm::value_ptr(value));
}

void ShaderProgram::setMat4(const std::string& name, const glm::mat4& value) const
{
    glUniformMatrix4fv(uniformLocation(name), 1, GL_FALSE, glm::value_ptr(value));
}

unsigned int ShaderProgram::id() const
{
    return id_;
}

int ShaderProgram::uniformLocation(const std::string& name) const
{
    const int location = glGetUniformLocation(id_, name.c_str());
    if (location < 0) {
        throw std::runtime_error("Missing shader uniform: " + name);
    }
    return location;
}

Texture2D::~Texture2D()
{
    destroy();
}

void Texture2D::loadFromFile(const std::filesystem::path& path)
{
    destroy();
    stbi_set_flip_vertically_on_load(false);

    int channels = 0;
    unsigned char* data = stbi_load(path.string().c_str(), &width_, &height_, &channels, STBI_rgb_alpha);
    if (data == nullptr) {
        throw std::runtime_error("Failed to load texture: " + path.string());
    }

    glGenTextures(1, &id_);
    glBindTexture(GL_TEXTURE_2D, id_);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, width_, height_, 0, GL_RGBA, GL_UNSIGNED_BYTE, data);
    glGenerateMipmap(GL_TEXTURE_2D);

    stbi_image_free(data);
}

void Texture2D::bind(unsigned int unit) const
{
    glActiveTexture(GL_TEXTURE0 + unit);
    glBindTexture(GL_TEXTURE_2D, id_);
}

void Texture2D::destroy()
{
    if (id_ != 0) {
        glDeleteTextures(1, &id_);
        id_ = 0;
    }
}

GlMesh::~GlMesh()
{
    destroy();
}
GlMesh::GlMesh(GlMesh&& other) noexcept
{
    *this = std::move(other);
}

GlMesh& GlMesh::operator=(GlMesh&& other) noexcept
{
    if (this != &other) {
        destroy();
        vao_ = other.vao_;
        vbo_ = other.vbo_;
        ebo_ = other.ebo_;
        indexCount_ = other.indexCount_;
        other.vao_ = 0;
        other.vbo_ = 0;
        other.ebo_ = 0;
        other.indexCount_ = 0;
    }
    return *this;
}

void GlMesh::upload(const MeshData& mesh)
{
    if (vao_ == 0) {
        glGenVertexArrays(1, &vao_);
        glGenBuffers(1, &vbo_);
        glGenBuffers(1, &ebo_);
    }

    indexCount_ = static_cast<std::uint32_t>(mesh.indices.size());
    glBindVertexArray(vao_);
    glBindBuffer(GL_ARRAY_BUFFER, vbo_);
    glBufferData(GL_ARRAY_BUFFER,
                 static_cast<GLsizeiptr>(mesh.vertices.size() * sizeof(MeshVertex)),
                 mesh.vertices.data(),
                 GL_STATIC_DRAW);

    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, ebo_);
    glBufferData(GL_ELEMENT_ARRAY_BUFFER,
                 static_cast<GLsizeiptr>(mesh.indices.size() * sizeof(std::uint32_t)),
                 mesh.indices.data(),
                 GL_STATIC_DRAW);

    glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, sizeof(MeshVertex), reinterpret_cast<void*>(offsetof(MeshVertex, position)));
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(1, 3, GL_FLOAT, GL_FALSE, sizeof(MeshVertex), reinterpret_cast<void*>(offsetof(MeshVertex, normal)));
    glEnableVertexAttribArray(1);
    glVertexAttribPointer(2, 2, GL_FLOAT, GL_FALSE, sizeof(MeshVertex), reinterpret_cast<void*>(offsetof(MeshVertex, uv)));
    glEnableVertexAttribArray(2);

    glBindVertexArray(0);
}

void GlMesh::draw() const
{
    if (vao_ == 0 || indexCount_ == 0) {
        return;
    }
    glBindVertexArray(vao_);
    glDrawElements(GL_TRIANGLES, static_cast<GLsizei>(indexCount_), GL_UNSIGNED_INT, nullptr);
    glBindVertexArray(0);
}

void GlMesh::destroy()
{
    if (ebo_ != 0) {
        glDeleteBuffers(1, &ebo_);
        ebo_ = 0;
    }
    if (vbo_ != 0) {
        glDeleteBuffers(1, &vbo_);
        vbo_ = 0;
    }
    if (vao_ != 0) {
        glDeleteVertexArrays(1, &vao_);
        vao_ = 0;
    }
    indexCount_ = 0;
}

std::uint32_t GlMesh::indexCount() const
{
    return indexCount_;
}

class ChunkWorker {
public:
    struct ChunkGenerationJob {
        ChunkCoordinate coord{};
        int generationRevision = 0;
        int priority = 0;
        TerrainGenerator terrain{};
        DecorationGenerator decorations{};
    };

    struct ChunkGenerationResult {
        ChunkCoordinate coord{};
        int generationRevision = 0;
        ChunkBlockData data{};
        std::vector<WorldBlockPosition> supportPlants;
    };

    struct ChunkMeshJob {
        ChunkCoordinate coord{};
        int meshRevision = 0;
        int priority = 0;
        ChunkMeshSnapshot snapshot{};
    };

    struct ChunkMeshResult {
        ChunkCoordinate coord{};
        int meshRevision = 0;
        int priority = 0;
        LayeredMeshData mesh{};
    };

    struct FailureResult {
        enum class JobType { Generation, Mesh } jobType = JobType::Generation;
        ChunkCoordinate coord{};
        int revision = 0;
        int priority = 0;
        std::string reason;
    };

    struct CompletedResult {
        enum class Type { Generation, Mesh, Failure } type = Type::Generation;
        ChunkGenerationResult generation{};
        ChunkMeshResult mesh{};
        FailureResult failure{};
    };

    struct Stats {
        int pendingGenerationJobs = 0;
        int pendingMeshJobs = 0;
        int completedResults = 0;
    };

    enum class EnqueueStatus { Accepted, Duplicate, Full };

    struct PendingJob {
        enum class Kind { Generation, Mesh } kind = Kind::Generation;
        ChunkCoordinate coord{};
        int priority = 0;
        ChunkGenerationJob generation{};
        ChunkMeshJob mesh{};
    };

    ChunkWorker(int workerCount = 2)
    {
        const int count = std::clamp(workerCount, 1, 2);
        for (int i = 0; i < count; ++i) {
            workers_.emplace_back(&ChunkWorker::run, this);
        }
    }

    ~ChunkWorker()
    {
        stop();
    }

    ChunkWorker(const ChunkWorker&) = delete;
    ChunkWorker& operator=(const ChunkWorker&) = delete;

    EnqueueStatus enqueueGeneration(ChunkGenerationJob job)
    {
        std::lock_guard<std::mutex> lock(pendingMutex_);
        if (stopping_.load()) {
            return EnqueueStatus::Full;
        }
        if (activeGenerationJobs_.find(job.coord) != activeGenerationJobs_.end()) {
            (void)promotePendingJob(PendingJob::Kind::Generation, job.coord, job.priority);
            return EnqueueStatus::Duplicate;
        }
        if (pendingJobs_.size() >= static_cast<std::size_t>(kMaxChunkWorkerPendingJobs)) {
            return EnqueueStatus::Full;
        }
        PendingJob pending;
        pending.kind = PendingJob::Kind::Generation;
        pending.coord = job.coord;
        pending.priority = job.priority;
        pending.generation = std::move(job);
        activeGenerationJobs_.insert(pending.coord);
        pendingJobs_.push_back(std::move(pending));
        sortPendingJobs();
        pendingCondition_.notify_one();
        return EnqueueStatus::Accepted;
    }

    EnqueueStatus enqueueMesh(ChunkMeshJob job)
    {
        std::lock_guard<std::mutex> lock(pendingMutex_);
        if (stopping_.load()) {
            return EnqueueStatus::Full;
        }
        if (activeMeshJobs_.find(job.coord) != activeMeshJobs_.end()) {
            (void)promotePendingJob(PendingJob::Kind::Mesh, job.coord, job.priority);
            return EnqueueStatus::Duplicate;
        }
        if (pendingJobs_.size() >= static_cast<std::size_t>(kMaxChunkWorkerPendingJobs)) {
            return EnqueueStatus::Full;
        }
        PendingJob pending;
        pending.kind = PendingJob::Kind::Mesh;
        pending.coord = job.coord;
        pending.priority = job.priority;
        pending.mesh = std::move(job);
        activeMeshJobs_.insert(pending.coord);
        pendingJobs_.push_back(std::move(pending));
        sortPendingJobs();
        pendingCondition_.notify_one();
        return EnqueueStatus::Accepted;
    }

    std::vector<CompletedResult> takeCompleted(int maxCount, float budgetMs)
    {
        std::vector<CompletedResult> results;
        const int limit = std::max(0, maxCount);
        const auto started = std::chrono::steady_clock::now();
        while (static_cast<int>(results.size()) < limit) {
            const float elapsedMs = std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now() - started).count();
            if (elapsedMs >= budgetMs) {
                break;
            }
            std::unique_lock<std::mutex> lock(completedMutex_);
            if (completedResults_.empty()) {
                break;
            }
            results.push_back(std::move(completedResults_.front()));
            completedResults_.pop_front();
            lock.unlock();
            completedCondition_.notify_one();
        }
        return results;
    }

    Stats stats() const
    {
        Stats result;
        {
            std::lock_guard<std::mutex> lock(pendingMutex_);
            result.pendingGenerationJobs = static_cast<int>(activeGenerationJobs_.size());
            result.pendingMeshJobs = static_cast<int>(activeMeshJobs_.size());
        }
        {
            std::lock_guard<std::mutex> lock(completedMutex_);
            result.completedResults = static_cast<int>(completedResults_.size());
        }
        return result;
    }

    void stop()
    {
        stopping_.store(true);
        pendingCondition_.notify_all();
        completedCondition_.notify_all();
        for (std::thread& worker : workers_) {
            if (worker.joinable()) {
                worker.join();
            }
        }
    }

private:
    static std::vector<WorldBlockPosition> collectSupportPlants(ChunkCoordinate coord, const ChunkBlockData& data)
    {
        std::vector<WorldBlockPosition> supportPlants;
        for (int z = 0; z < kChunkDepth; ++z) {
            for (int x = 0; x < kChunkWidth; ++x) {
                for (int y = 1; y < kSurvivalWorldHeight; ++y) {
                    const std::size_t idx = static_cast<std::size_t>((z * kSurvivalWorldHeight + y) * kChunkWidth + x);
                    if (idx < data.blocks.size() && isSupportDependentPlant(data.blocks[idx])) {
                        supportPlants.push_back(localToWorld(coord, x, y, z));
                    }
                }
            }
        }
        return supportPlants;
    }

    bool promotePendingJob(PendingJob::Kind kind, ChunkCoordinate coord, int priority)
    {
        bool promoted = false;
        for (PendingJob& pending : pendingJobs_) {
            if (pending.kind == kind && pending.coord == coord && priority < pending.priority) {
                pending.priority = priority;
                if (kind == PendingJob::Kind::Generation) {
                    pending.generation.priority = priority;
                } else {
                    pending.mesh.priority = priority;
                }
                promoted = true;
            }
        }
        if (promoted) {
            sortPendingJobs();
        }
        return promoted;
    }
    void sortPendingJobs()
    {
        std::stable_sort(pendingJobs_.begin(), pendingJobs_.end(), [](const PendingJob& a, const PendingJob& b) {
            if (a.priority == b.priority) {
                return static_cast<int>(a.kind) < static_cast<int>(b.kind);
            }
            return a.priority < b.priority;
        });
    }

    void clearActiveJob(const PendingJob& job)
    {
        std::lock_guard<std::mutex> lock(pendingMutex_);
        if (job.kind == PendingJob::Kind::Generation) {
            activeGenerationJobs_.erase(job.coord);
        } else {
            activeMeshJobs_.erase(job.coord);
        }
    }

    void pushCompleted(CompletedResult result)
    {
        std::unique_lock<std::mutex> lock(completedMutex_);
        completedCondition_.wait(lock, [this] {
            return stopping_.load() || completedResults_.size() < static_cast<std::size_t>(kMaxChunkWorkerCompletedResults);
        });
        if (!stopping_.load()) {
            completedResults_.push_back(std::move(result));
        }
        lock.unlock();
        completedCondition_.notify_one();
    }

    void run()
    {
        while (true) {
            PendingJob job;
            {
                std::unique_lock<std::mutex> lock(pendingMutex_);
                pendingCondition_.wait(lock, [this] { return stopping_.load() || !pendingJobs_.empty(); });
                if (stopping_.load() && pendingJobs_.empty()) {
                    break;
                }
                job = std::move(pendingJobs_.front());
                pendingJobs_.pop_front();
            }

            try {
                if (job.kind == PendingJob::Kind::Generation) {
                    CompletedResult result;
                    result.type = CompletedResult::Type::Generation;
                    result.generation.coord = job.generation.coord;
                    result.generation.generationRevision = job.generation.generationRevision;
                    {
                        FrameStageTimer timer("chunk generation");
                        result.generation.data = generateChunkBlockData(job.generation.coord, job.generation.terrain, job.generation.decorations);
                    }
                    result.generation.supportPlants = collectSupportPlants(job.generation.coord, result.generation.data);
                    pushCompleted(std::move(result));
                } else {
                    CompletedResult result;
                    result.type = CompletedResult::Type::Mesh;
                    result.mesh.coord = job.mesh.coord;
                    result.mesh.meshRevision = job.mesh.meshRevision;
                    result.mesh.priority = job.mesh.priority;
                    {
                        FrameStageTimer timer("CPU mesh building");
                        result.mesh.mesh = ChunkMeshBuilder::build(job.mesh.snapshot);
                    }
                    pushCompleted(std::move(result));
                }
            } catch (const std::exception& error) {
                CompletedResult result;
                result.type = CompletedResult::Type::Failure;
                result.failure.jobType = job.kind == PendingJob::Kind::Generation ? FailureResult::JobType::Generation : FailureResult::JobType::Mesh;
                result.failure.coord = job.coord;
                result.failure.revision = job.kind == PendingJob::Kind::Generation ? job.generation.generationRevision : job.mesh.meshRevision;
                result.failure.priority = job.priority;
                result.failure.reason = error.what();
                pushCompleted(std::move(result));
            }
            clearActiveJob(job);
        }
    }

    mutable std::mutex pendingMutex_;
    mutable std::mutex completedMutex_;
    std::condition_variable pendingCondition_;
    std::condition_variable completedCondition_;
    std::deque<PendingJob> pendingJobs_;
    std::deque<CompletedResult> completedResults_;
    std::unordered_set<ChunkCoordinate, ChunkCoordinateHash> activeGenerationJobs_;
    std::unordered_set<ChunkCoordinate, ChunkCoordinateHash> activeMeshJobs_;
    std::atomic_bool stopping_{false};
    std::vector<std::thread> workers_;
};
Application::Application()
    : locator_(ResourceLocator::fromExecutable()),
      chunks_(),
      inventory_(),
      recipes_(RecipeBook::createDefault()),
      playerCrafting_(3, 3),
      tableCrafting_(3, 3),
      chunkWorker_(std::make_unique<ChunkWorker>(2))
{
    player_.resetTo(chunks_.terrain().safeSpawnPosition());
    previousPlayerPosition_ = player_.position();
    camera_.position = player_.eyePosition();
    camera_.farPlane = static_cast<float>((kMaxRenderRadiusChunks + 2) * kChunkWidth);
    for (const ItemStack& stack : starterInventory()) {
        (void)inventory_.addStack(stack);
    }
}

Application::~Application()
{
    cleanup();
}

int Application::run()
{
    try {
        initialize();
        logStartupCheckpoint("entering main loop");
        mainLoop();
        cleanup();
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "VoxelWorld error: " << error.what() << '\n';
        cleanup();
        return 1;
    }
}

void Application::framebufferCallback(GLFWwindow* window, int width, int height)
{
    auto* app = static_cast<Application*>(glfwGetWindowUserPointer(window));
    if (app == nullptr) {
        return;
    }
    app->width_ = std::max(1, width);
    app->height_ = std::max(1, height);
    glViewport(0, 0, app->width_, app->height_);
    app->camera_.setAspectRatio(static_cast<float>(app->width_) / static_cast<float>(app->height_));
}

void Application::mouseCallback(GLFWwindow* window, double x, double y)
{
    auto* app = static_cast<Application*>(glfwGetWindowUserPointer(window));
    if (app == nullptr || !app->cursorCaptured_) {
        return;
    }
    if (app->firstMouse_) {
        app->lastMouseX_ = x;
        app->lastMouseY_ = y;
        app->firstMouse_ = false;
        return;
    }
    const float xOffset = static_cast<float>(x - app->lastMouseX_);
    const float yOffset = static_cast<float>(app->lastMouseY_ - y);
    app->lastMouseX_ = x;
    app->lastMouseY_ = y;
    app->camera_.applyMouseDelta(xOffset, yOffset);
}

void Application::scrollCallback(GLFWwindow* window, double, double yOffset)
{
    auto* app = static_cast<Application*>(glfwGetWindowUserPointer(window));
    if (app != nullptr && !app->inventoryOpen_ && !app->tableOpen_) {
        app->pendingScrollY_ += yOffset;
    }
}

void Application::focusCallback(GLFWwindow* window, int focused)
{
    auto* app = static_cast<Application*>(glfwGetWindowUserPointer(window));
    if (app != nullptr && focused == 0) {
        app->previousLeftButton_ = false;
        app->previousRightButton_ = false;
        app->previousEKey_ = false;
        app->previousQKey_ = false;
        app->mining_.reset();
        app->firstMouse_ = true;
    }
}

namespace {

bool aabbIntersectsChunks(const ChunkManager& chunks, const AABB& bounds)
{
    if (bounds.min.x < 0.0f || bounds.max.x > static_cast<float>(kSurvivalWorldWidth) ||
        bounds.min.z < 0.0f || bounds.max.z > static_cast<float>(kSurvivalWorldDepth) ||
        bounds.min.y < 0.0f || bounds.max.y > static_cast<float>(kSurvivalWorldHeight)) {
        return true;
    }
    const int minX = static_cast<int>(std::floor(bounds.min.x));
    const int maxX = static_cast<int>(std::floor(bounds.max.x - 0.0001f));
    const int minY = std::max(0, static_cast<int>(std::floor(bounds.min.y)));
    const int maxY = std::min(kSurvivalWorldHeight - 1, static_cast<int>(std::floor(bounds.max.y - 0.0001f)));
    const int minZ = static_cast<int>(std::floor(bounds.min.z));
    const int maxZ = static_cast<int>(std::floor(bounds.max.z - 0.0001f));
    for (int z = minZ; z <= maxZ; ++z) {
        for (int y = minY; y <= maxY; ++y) {
            for (int x = minX; x <= maxX; ++x) {
                if (BlockRegistry::isCollidable(chunks.getBlock(x, y, z))) {
                    const glm::vec3 minCorner{static_cast<float>(x), static_cast<float>(y), static_cast<float>(z)};
                    if (AABB{minCorner, minCorner + glm::vec3{1.0f}}.overlaps(bounds)) {
                        return true;
                    }
                }
            }
        }
    }
    return false;
}

bool placementIntersectsPlayer(const Player& player, const WorldBlockPosition& pos)
{
    const glm::vec3 minCorner{static_cast<float>(pos.x), static_cast<float>(pos.y), static_cast<float>(pos.z)};
    return AABB{minCorner, minCorner + glm::vec3{1.0f}}.overlaps(player.bounds());
}

} // namespace

void Application::initialize()
{
    if (!glfwInit()) {
        throw std::runtime_error("GLFW initialization failed.");
    }
    initializedGlfw_ = true;
    logStartupCheckpoint("glfw initialized");

    glfwWindowHint(GLFW_CONTEXT_VERSION_MAJOR, 3);
    glfwWindowHint(GLFW_CONTEXT_VERSION_MINOR, 3);
    glfwWindowHint(GLFW_OPENGL_PROFILE, GLFW_OPENGL_CORE_PROFILE);

    window_ = glfwCreateWindow(width_, height_, "VoxelWorld", nullptr, nullptr);
    if (window_ == nullptr) {
        throw std::runtime_error("GLFW window creation failed.");
    }
    logStartupCheckpoint("window created");

    glfwMakeContextCurrent(window_);
    glfwSetWindowUserPointer(window_, this);
    glfwSetFramebufferSizeCallback(window_, framebufferCallback);
    glfwSetCursorPosCallback(window_, mouseCallback);
    glfwSetScrollCallback(window_, scrollCallback);
    glfwSetWindowFocusCallback(window_, focusCallback);
    glfwSwapInterval(1);

    if (!gladLoadGLLoader(reinterpret_cast<GLADloadproc>(glfwGetProcAddress))) {
        throw std::runtime_error("GLAD loading failed.");
    }
    if (!GLAD_GL_VERSION_3_3) {
        throw std::runtime_error("OpenGL 3.3 Core entry points are unavailable.");
    }
    logStartupCheckpoint("glad loaded");

    glViewport(0, 0, width_, height_);
    glEnable(GL_DEPTH_TEST);
    glEnable(GL_CULL_FACE);
    glCullFace(GL_BACK);
    glFrontFace(GL_CCW);

    setCursorCaptured(true);
    camera_.setAspectRatio(static_cast<float>(width_) / static_cast<float>(height_));

    voxelShader_.loadFromFiles(locator_.resolve("shaders/voxel.vert"), locator_.resolve("shaders/voxel.frag"));
    lineShader_.loadFromFiles(locator_.resolve("shaders/line.vert"), locator_.resolve("shaders/line.frag"));
    crosshairShader_.loadFromFiles(locator_.resolve("shaders/crosshair.vert"), locator_.resolve("shaders/crosshair.frag"));
    uiShader_.loadFromFiles(locator_.resolve("shaders/ui.vert"), locator_.resolve("shaders/ui.frag"));
    atlas_.loadFromFile(locator_.resolve("assets/textures/world_atlas.tga"));
    uiAtlas_.loadFromFile(locator_.resolve("assets/textures/ui_atlas.tga"));
    animalAtlas_.loadFromFile(locator_.resolve("assets/textures/animal_atlas.tga"));
    if (!audio_.initialize(locator_.resolve("assets/audio"), true)) {
        std::cerr << "VoxelWorld warning: " << audio_.lastWarning() << '\n';
    }

    crystalMesh_.upload(VoxelMeshBuilder::buildUnitCube(AtlasTile::Crystal));
    createAnimalMeshes();
    createOutlineMesh();
    createCrosshairMesh();
    setupUiMeshResources();
    logStartupCheckpoint("resources loaded");
    prepareInitialWorldLoading();
}

void Application::mainLoop()
{
    float lastTime = static_cast<float>(glfwGetTime());
    while (!glfwWindowShouldClose(window_)) {
        FrameStageTimer totalTimer("total frame time");
        const float now = static_cast<float>(glfwGetTime());
        const float measuredDelta = now - lastTime;
        lastTime = now;
        const float simulationDelta = std::clamp(measuredDelta, 0.0f, kMaxSimulationDeltaSeconds);
        lastMeasuredFrameMs_ = measuredDelta * 1000.0f;
        performanceCounters_.frameDeltaMs = lastMeasuredFrameMs_;
        if (initialWorldReady_) {
            {
                FrameStageTimer timer("input/update");
                processInput(simulationDelta);
            }
        }
        {
            FrameStageTimer timer("rendering");
            render(now);
        }
        glfwSwapBuffers(window_);
        if (!firstFrameRendered_) {
            firstFrameRendered_ = true;
            logStartupCheckpoint("first frame rendered");
        }
        glfwPollEvents();
    }
}void Application::cleanup()
{
    if (chunkWorker_) { chunkWorker_->stop(); }
    pendingChunkMeshUploads_.clear();
    generationJobVersions_.clear();
    if (outlineEbo_ != 0) { glDeleteBuffers(1, &outlineEbo_); outlineEbo_ = 0; }
    if (outlineVbo_ != 0) { glDeleteBuffers(1, &outlineVbo_); outlineVbo_ = 0; }
    if (outlineVao_ != 0) { glDeleteVertexArrays(1, &outlineVao_); outlineVao_ = 0; }
    if (crosshairVbo_ != 0) { glDeleteBuffers(1, &crosshairVbo_); crosshairVbo_ = 0; }
    if (uiVbo_ != 0) { glDeleteBuffers(1, &uiVbo_); uiVbo_ = 0; uiVertexCapacity_ = 0; }
    if (uiVao_ != 0) { glDeleteVertexArrays(1, &uiVao_); uiVao_ = 0; }
    if (crosshairVao_ != 0) { glDeleteVertexArrays(1, &crosshairVao_); crosshairVao_ = 0; }
    for (auto& entry : chunkMeshes_) {
        entry.second.opaque.destroy();
        entry.second.transparent.destroy();
        entry.second.cutout.destroy();
    }
    chunkMeshes_.clear();
    crystalMesh_.destroy();
    for (GlMesh& mesh : animalMaterialMeshes_) {
        mesh.destroy();
    }
    atlas_.destroy();
    uiAtlas_.destroy();
    animalAtlas_.destroy();
    uiShader_.destroy();
    crosshairShader_.destroy();
    lineShader_.destroy();
    voxelShader_.destroy();
    audio_.shutdown();
    if (window_ != nullptr) { glfwDestroyWindow(window_); window_ = nullptr; }
    if (initializedGlfw_) { glfwTerminate(); initializedGlfw_ = false; }
}
void Application::processInput(float deltaSeconds)
{
    attackCooldownSeconds_ = std::max(0.0f, attackCooldownSeconds_ - deltaSeconds);
    const bool leftPressed = glfwGetMouseButton(window_, GLFW_MOUSE_BUTTON_LEFT) == GLFW_PRESS;
    const bool rightPressed = glfwGetMouseButton(window_, GLFW_MOUSE_BUTTON_RIGHT) == GLFW_PRESS;
    const bool leftEdge = leftPressed && !previousLeftButton_;
    const bool rightEdge = rightPressed && !previousRightButton_;
    const bool ePressed = glfwGetKey(window_, GLFW_KEY_E) == GLFW_PRESS;
    const bool qPressed = glfwGetKey(window_, GLFW_KEY_Q) == GLFW_PRESS;
    const bool eEdge = ePressed && !previousEKey_;
    const bool qEdge = qPressed && !previousQKey_;

    if (glfwGetKey(window_, GLFW_KEY_ESCAPE) == GLFW_PRESS) {
        if (inventoryOpen_ || tableOpen_) {
            closeOpenInventory();
            setCursorCaptured(true);
        } else {
            setCursorCaptured(false);
        }
        mining_.reset();
    }

    if (eEdge) {
        if (inventoryOpen_ || tableOpen_) {
            closeOpenInventory();
            setCursorCaptured(true);
            (void)audio_.play2D("inventory_close");
        } else {
            inventoryOpen_ = true;
            tableOpen_ = false;
            setCursorCaptured(false);
            (void)audio_.play2D("inventory_open");
        }
        mining_.reset();
    }

    if (inventoryOpen_ || tableOpen_) {
        const bool leftReleased = !leftPressed && previousLeftButton_;
        const bool rightReleased = !rightPressed && previousRightButton_;
        handleUiMouse(leftPressed, rightPressed, leftEdge, rightEdge, leftReleased, rightReleased);
        {
            FrameStageTimer timer("item update while UI open");
            itemEntities_.update(chunks_, inventory_, player_.position(), deltaSeconds);
        }
        currentTarget_ = selectTarget(chunks_, animals_, itemEntities_, camera_.position, camera_.forward());
        previousLeftButton_ = leftPressed;
        previousRightButton_ = rightPressed;
        previousEKey_ = ePressed;
        previousQKey_ = qPressed;
        return;
    }

    if (!cursorCaptured_) {
        if (leftPressed || rightPressed) {
            setCursorCaptured(true);
        }
        previousLeftButton_ = leftPressed;
        previousRightButton_ = rightPressed;
        previousEKey_ = ePressed;
        previousQKey_ = qPressed;
        return;
    }

    for (int i = 0; i < Inventory::kHotbarSlots; ++i) {
        if (glfwGetKey(window_, GLFW_KEY_1 + i) == GLFW_PRESS) {
            inventory_.selectHotbarSlot(i);
        }
    }
    if (pendingScrollY_ != 0.0) {
        inventory_.cycleHotbar(pendingScrollY_ > 0.0 ? -1 : 1);
        pendingScrollY_ = 0.0;
    }
    if (qEdge) {
        ItemStack dropped = inventory_.dropSelectedOne();
        if (!dropped.isEmpty()) {
            (void)itemEntities_.spawn(dropped, player_.eyePosition() + camera_.forward() * 0.8f, camera_.forward() * 2.5f);
        }
    }

    InputMovement input;
    input.forward = glfwGetKey(window_, GLFW_KEY_W) == GLFW_PRESS;
    input.back = glfwGetKey(window_, GLFW_KEY_S) == GLFW_PRESS;
    input.left = glfwGetKey(window_, GLFW_KEY_A) == GLFW_PRESS;
    input.right = glfwGetKey(window_, GLFW_KEY_D) == GLFW_PRESS;
    input.jump = glfwGetKey(window_, GLFW_KEY_SPACE) == GLFW_PRESS;
    input.reset = glfwGetKey(window_, GLFW_KEY_R) == GLFW_PRESS;
    if (input.reset || player_.position().y < -8.0f) {
        player_.resetTo(chunks_.terrain().safeSpawnPosition());
        health_.respawn();
        hunger_.restoreSafeMinimum();
        oxygen_.reset();
        cameraUnderwater_ = false;
        previousCameraUnderwater_ = false;
        mining_.reset();
    }

    const bool moving = input.forward || input.back || input.left || input.right;
    const bool sprinting = moving && !cameraUnderwater_ && glfwGetKey(window_, GLFW_KEY_LEFT_SHIFT) == GLFW_PRESS && hunger_.canSprint();
    const float oldY = player_.position().y;
    const float movementDt = sprinting ? deltaSeconds * 1.35f : deltaSeconds;
    previousCameraUnderwater_ = cameraUnderwater_;
    cameraUnderwater_ = cameraUnderwaterAt(chunks_, camera_.position);
    auto collides = [this](const AABB& bounds) { return aabbIntersectsChunks(chunks_, bounds); };
    player_.update(input, camera_.yawDegrees, movementDt, collides, {static_cast<float>(kSurvivalWorldWidth), static_cast<float>(kSurvivalWorldDepth)}, cameraUnderwater_);
    const glm::vec3 movementDelta = player_.position() - previousPlayerPosition_;
    if (glm::length(glm::vec2{movementDelta.x, movementDelta.z}) > 0.01f) {
        recentMovementDirection_ = glm::normalize(glm::vec3{movementDelta.x, 0.0f, movementDelta.z});
    }
    previousPlayerPosition_ = player_.position();
    camera_.position = player_.eyePosition();
    cameraUnderwater_ = cameraUnderwaterAt(chunks_, camera_.position);
    oxygen_.update(cameraUnderwater_, deltaSeconds, health_);
    if (!previousCameraUnderwater_ && cameraUnderwater_) {
        (void)audio_.play2D("water_enter");
    } else if (previousCameraUnderwater_ && !cameraUnderwater_) {
        (void)audio_.play2D("water_exit");
    }
    if (cameraUnderwater_ && moving) {
        waterSwimSoundTimer_ -= deltaSeconds;
        if (waterSwimSoundTimer_ <= 0.0f) {
            (void)audio_.play2D("water_swim", 0.45f);
            waterSwimSoundTimer_ = 0.75f;
        }
    } else {
        waterSwimSoundTimer_ = 0.0f;
    }
    if (cameraUnderwater_ && oxygen_.drowning()) {
        drowningSoundTimer_ -= deltaSeconds;
        if (drowningSoundTimer_ <= 0.0f) {
            (void)audio_.play2D("drowning", 0.7f);
            drowningSoundTimer_ = OxygenComponent::kDrowningIntervalSeconds;
        }
    } else {
        drowningSoundTimer_ = 0.0f;
    }

    fallDamage_.update(player_.grounded(), player_.position().y - oldY, health_);
    if (moving) {
        hunger_.addExhaustion(sprinting ? 0.010f : 0.003f);
    }
    if (input.jump && !cameraUnderwater_) {
        hunger_.addExhaustion(0.008f);
    }
    hunger_.update(deltaSeconds, health_);
    health_.update(deltaSeconds);

    selection_ = raycastChunks(chunks_, camera_.position, camera_.forward(), kSurvivalInteractionDistance);
    currentTarget_ = selectTarget(chunks_, animals_, itemEntities_, camera_.position, camera_.forward());
    const TargetResult& target = currentTarget_;

    ItemStack& selected = inventory_.slot(inventory_.selectedHotbarSlot());
    const ItemDefinition& selectedDef = ItemRegistry::get(selected.id);
    auto tryPlaceSelectedBlock = [&]() {
        if (!selection_.hit || !selectedDef.placeableBlock) {
            return false;
        }
        const WorldBlockPosition pos = selection_.previousEmpty;
        if (!inSurvivalWorldBounds(pos.x, pos.y, pos.z) ||
            !BlockRegistry::isReplaceable(chunks_.getBlock(pos.x, pos.y, pos.z)) ||
            placementIntersectsPlayer(player_, pos)) {
            return false;
        }
        if (!chunks_.setBlock(pos.x, pos.y, pos.z, *selectedDef.placeableBlock)) {
            return false;
        }
        if (selected.takeOne()) {
            inventory_.markChanged();
        }
        (void)audio_.playSpatial(BlockRegistry::get(*selectedDef.placeableBlock).placementSound, glm::vec3{pos.x, pos.y, pos.z}, camera_.position);
        return true;
    };
    auto collectNearDropOrSpawnRemainder = [&](ItemStack drop, const glm::vec3& position) {
        if (drop.isEmpty()) {
            return;
        }
        ItemStack leftover = drop;
        const glm::vec3 pickupDelta = position - player_.position();
        if (glm::dot(pickupDelta, pickupDelta) <= 1.75f * 1.75f) {
            leftover = inventory_.addStack(drop);
        }
        if (!leftover.isEmpty()) {
            (void)itemEntities_.spawn(leftover, position, glm::vec3{0.0f}, 0.0f);
        }
    };
    if (leftPressed && target.kind == TargetResult::Kind::Animal && attackCooldownSeconds_ <= 0.0f) {
        const int damage = std::max(1, ItemRegistry::get(selected.id).tool.attackDamage);
        if (animals_.attack(target.animalId, damage, player_.position())) {
            if (ItemRegistry::isTool(selected.id)) {
                (void)selected.damageTool(1);
                inventory_.markChanged();
            }
            hunger_.addExhaustion(0.12f);
            attackCooldownSeconds_ = kAttackCooldownSeconds;
            (void)audio_.playSpatial("sheep_hurt", player_.position(), camera_.position);
        }
        mining_.reset();
    } else if (target.kind == TargetResult::Kind::Block && selection_.hit) {
        if (leftEdge && selected.id == ItemId::Berries && tryPlaceSelectedBlock()) {
            mining_.reset();
        } else {
        const BlockType block = chunks_.getBlock(selection_.voxel.x, selection_.voxel.y, selection_.voxel.z);
        const bool completed = mining_.update(leftPressed, selection_.voxel, block, selected, deltaSeconds);
        if (completed) {
            if (mining_.canHarvest(block, selected)) {
                ItemStack drop = isSupportDependentPlant(block)
                    ? dropStackForPlant(block, static_cast<std::uint32_t>(selection_.voxel.x * 73856093 ^ selection_.voxel.y * 19349663 ^ selection_.voxel.z * 83492791))
                    : ItemStack::withDefaultDurability(BlockRegistry::get(block).droppedItem, 1);
                if (!drop.isEmpty()) {
                    collectNearDropOrSpawnRemainder(drop, glm::vec3{selection_.voxel.x + 0.5f, selection_.voxel.y + 0.5f, selection_.voxel.z + 0.5f});
                }
            }
            (void)chunks_.setBlock(selection_.voxel.x, selection_.voxel.y, selection_.voxel.z, BlockType::Air);
            if (ItemRegistry::isTool(selected.id)) {
                (void)selected.damageTool(1);
                inventory_.markChanged();
            }
            hunger_.addExhaustion(0.08f);
            (void)audio_.playSpatial(BlockRegistry::get(block).breakSound, glm::vec3{selection_.voxel.x, selection_.voxel.y, selection_.voxel.z}, camera_.position);
        }
        }
    } else {
        mining_.reset();
    }

    if (rightEdge) {
        if (selected.id == ItemId::Berries && selectedDef.edible && hunger_.hunger() < HungerComponent::kMaxHunger) {
            hunger_.eat(selectedDef, health_);
            if (selected.takeOne()) {
                inventory_.markChanged();
            }
            (void)audio_.play2D("eat");
        } else if (selection_.hit && chunks_.getBlock(selection_.voxel.x, selection_.voxel.y, selection_.voxel.z) == BlockType::CraftingTable) {
            tableOpen_ = true;
            inventoryOpen_ = false;
            setCursorCaptured(false);
            mining_.reset();
        } else if (selectedDef.edible && hunger_.hunger() < HungerComponent::kMaxHunger) {
            hunger_.eat(selectedDef, health_);
            if (selected.takeOne()) {
                inventory_.markChanged();
            }
            (void)audio_.play2D("eat");
        } else if (selection_.hit && selectedDef.placeableBlock) {
            (void)tryPlaceSelectedBlock();
        }
    }

    {
        FrameStageTimer timer("item update");
        itemEntities_.update(chunks_, inventory_, player_.position(), deltaSeconds);
    }
    {
        FrameStageTimer timer("plant and leaf processing");
        (void)chunks_.processPlantSupport(&itemEntities_, kMaxPlantSupportChecksPerFrame);
        (void)chunks_.processLeafDecay(&itemEntities_, deltaSeconds, kMaxLeafDecayChecksPerFrame);
    }
    {
        FrameStageTimer timer("animal update");
        if (firstFrameRendered_) {
            animals_.spawnForLoadedChunks(chunks_, player_.position());
        }
        animals_.update(chunks_, itemEntities_, player_.position(), deltaSeconds);
    }
    // Refresh target state after pickups and animal movement so labels/render UI use the current world-item remainder.
    currentTarget_ = selectTarget(chunks_, animals_, itemEntities_, camera_.position, camera_.forward());
    audio_.updateListener(camera_.position, camera_.forward());

    previousLeftButton_ = leftPressed;
    previousRightButton_ = rightPressed;
    previousEKey_ = ePressed;
    previousQKey_ = qPressed;
}

void Application::renderAnimalPart(const glm::mat4& root, const glm::vec3& minCorner, const glm::vec3& size, int materialTile, float swingRadians) const
{
    const int tile = std::clamp(materialTile, 0, kAnimalAtlasMaterialCount - 1);
    glm::mat4 model = root;
    model = glm::translate(model, minCorner);
    if (std::abs(swingRadians) > 0.0001f) {
        const glm::vec3 pivot{size.x * 0.5f, size.y, size.z * 0.5f};
        model = glm::translate(model, pivot);
        model = glm::rotate(model, swingRadians, glm::vec3{0.0f, 0.0f, 1.0f});
        model = glm::translate(model, -pivot);
    }
    model = glm::scale(model, size);
    voxelShader_.setMat4("model", model);
    animalMaterialMeshes_[static_cast<std::size_t>(tile)].draw();
}

void Application::renderAnimalInstances(float timeSeconds) const
{
    const std::vector<AnimalRenderInstance> instances = animals_.renderInstances(camera_.position, camera_.farPlane);
    if (instances.empty()) {
        return;
    }
    animalAtlas_.bind(0);
    for (const AnimalRenderInstance& instance : instances) {
        glm::vec3 facing = instance.facing;
        facing.y = 0.0f;
        if (glm::length(facing) <= 0.001f) {
            facing = {1.0f, 0.0f, 0.0f};
        }
        facing = glm::normalize(facing);
        const float yaw = std::atan2(-facing.z, facing.x);
        glm::vec3 hitDirection = instance.hitDirection;
        hitDirection.y = 0.0f;
        if (glm::length(hitDirection) <= 0.001f) {
            hitDirection = -facing;
        }
        hitDirection = glm::normalize(hitDirection);
        const float flashStrength = std::clamp(instance.hitFlashStrength, 0.0f, 1.0f);
        const float recoilStrength = std::clamp(instance.hitRecoilStrength, 0.0f, 1.0f);
        const glm::vec3 recoilOffset = hitDirection * (0.10f * recoilStrength) + glm::vec3{0.0f, 0.045f * recoilStrength, 0.0f};
        voxelShader_.setVec3("tintColor", {1.0f, 0.10f, 0.10f});
        voxelShader_.setFloat("tintStrength", flashStrength * 0.65f);
        glm::mat4 root{1.0f};
        root = glm::translate(root, instance.position + recoilOffset);
        root = glm::rotate(root, yaw, glm::vec3{0.0f, 1.0f, 0.0f});
        root = glm::rotate(root, -0.12f * recoilStrength, glm::vec3{0.0f, 0.0f, 1.0f});
        root = glm::scale(root, instance.scale);
        const float moving = instance.speed > 0.05f ? 1.0f : 0.0f;
        const float phase = timeSeconds * 8.0f + static_cast<float>(instance.id % 17U);
        const float legSwing = std::sin(phase) * 0.35f * moving;
        const float headBob = std::sin(phase * 0.5f) * 0.035f * moving;

        if (instance.type == AnimalType::Sheep) {
            renderAnimalPart(root, {-0.55f, 0.42f, -0.34f}, {1.10f, 0.64f, 0.68f}, 0);
            renderAnimalPart(root, {0.36f, 0.72f + headBob, -0.24f}, {0.42f, 0.42f, 0.48f}, 1);
            renderAnimalPart(root, {-0.44f, 0.00f, -0.25f}, {0.16f, 0.48f, 0.16f}, 1, legSwing);
            renderAnimalPart(root, {-0.44f, 0.00f, 0.09f}, {0.16f, 0.48f, 0.16f}, 1, -legSwing);
            renderAnimalPart(root, {0.22f, 0.00f, -0.25f}, {0.16f, 0.48f, 0.16f}, 1, -legSwing);
            renderAnimalPart(root, {0.22f, 0.00f, 0.09f}, {0.16f, 0.48f, 0.16f}, 1, legSwing);
            renderAnimalPart(root, {-0.66f, 0.62f, -0.08f}, {0.14f, 0.16f, 0.16f}, 0);
        } else if (instance.type == AnimalType::Cow) {
            renderAnimalPart(root, {-0.68f, 0.46f, -0.34f}, {1.36f, 0.70f, 0.68f}, 2);
            renderAnimalPart(root, {-0.22f, 0.66f, -0.35f}, {0.34f, 0.36f, 0.08f}, 3);
            renderAnimalPart(root, {0.45f, 0.78f + headBob, -0.27f}, {0.48f, 0.46f, 0.54f}, 2);
            renderAnimalPart(root, {0.80f, 0.80f + headBob, -0.18f}, {0.20f, 0.20f, 0.36f}, 4);
            renderAnimalPart(root, {0.55f, 1.18f + headBob, -0.32f}, {0.14f, 0.12f, 0.12f}, 6);
            renderAnimalPart(root, {0.55f, 1.18f + headBob, 0.20f}, {0.14f, 0.12f, 0.12f}, 6);
            renderAnimalPart(root, {-0.52f, 0.00f, -0.25f}, {0.18f, 0.52f, 0.18f}, 2, legSwing);
            renderAnimalPart(root, {-0.52f, 0.00f, 0.07f}, {0.18f, 0.52f, 0.18f}, 2, -legSwing);
            renderAnimalPart(root, {0.34f, 0.00f, -0.25f}, {0.18f, 0.52f, 0.18f}, 2, -legSwing);
            renderAnimalPart(root, {0.34f, 0.00f, 0.07f}, {0.18f, 0.52f, 0.18f}, 2, legSwing);
        } else {
            const float wingSwing = std::sin(phase * 1.2f) * 0.18f * moving;
            renderAnimalPart(root, {-0.22f, 0.26f, -0.18f}, {0.44f, 0.42f, 0.36f}, 5);
            renderAnimalPart(root, {0.16f, 0.58f + headBob, -0.14f}, {0.28f, 0.28f, 0.28f}, 5);
            renderAnimalPart(root, {0.38f, 0.61f + headBob, -0.06f}, {0.16f, 0.10f, 0.12f}, 6);
            renderAnimalPart(root, {0.20f, 0.84f + headBob, -0.05f}, {0.16f, 0.08f, 0.10f}, 7);
            renderAnimalPart(root, {-0.12f, 0.00f, -0.10f}, {0.08f, 0.30f, 0.08f}, 6, legSwing);
            renderAnimalPart(root, {-0.12f, 0.00f, 0.02f}, {0.08f, 0.30f, 0.08f}, 6, -legSwing);
            renderAnimalPart(root, {-0.10f, 0.36f, -0.30f}, {0.28f, 0.24f, 0.08f}, 5, wingSwing);
            renderAnimalPart(root, {-0.10f, 0.36f, 0.22f}, {0.28f, 0.24f, 0.08f}, 5, -wingSwing);
            renderAnimalPart(root, {-0.38f, 0.42f, -0.10f}, {0.16f, 0.18f, 0.20f}, 5);
        }
    }
    voxelShader_.setFloat("tintStrength", 0.0f);
}
void Application::render(float timeSeconds)
{
    updateChunkMeshes();
    const glm::vec3 skyColor = cameraUnderwater_ ? glm::vec3{0.06f, 0.26f, 0.32f} : glm::vec3{0.52f, 0.74f, 0.92f};
    glClearColor(skyColor.r, skyColor.g, skyColor.b, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);

    const glm::mat4 view = camera_.viewMatrix();
    const glm::mat4 projection = camera_.projectionMatrix();
    const glm::vec3 fogColor = cameraUnderwater_ ? glm::vec3{0.03f, 0.22f, 0.28f} : glm::vec3{0.52f, 0.74f, 0.92f};

    voxelShader_.use();
    voxelShader_.setMat4("view", view);
    voxelShader_.setMat4("projection", projection);
    voxelShader_.setVec3("lightDirection", glm::normalize(glm::vec3{-0.45f, -1.0f, -0.25f}));
    voxelShader_.setFloat("ambientStrength", cameraUnderwater_ ? 0.18f : 0.34f);
    voxelShader_.setVec3("cameraPosition", camera_.position);
    float fogStart = static_cast<float>((kDefaultRenderRadiusChunks - 1) * kChunkWidth);
    float fogEnd = static_cast<float>((kDefaultRenderRadiusChunks + 1) * kChunkWidth);
    if (!cameraUnderwater_) {
        const int readyRadius = readyChunkRadius();
        if (readyRadius < kDefaultRenderRadiusChunks) {
            fogStart = std::max(8.0f, static_cast<float>(readyRadius * kChunkWidth + kChunkWidth / 2));
            fogEnd = std::max(fogStart + 8.0f, static_cast<float>((readyRadius + 2) * kChunkWidth));
        }
    }
    voxelShader_.setFloat("fogStart", cameraUnderwater_ ? 8.0f : fogStart);
    voxelShader_.setFloat("fogEnd", cameraUnderwater_ ? 42.0f : fogEnd);
    voxelShader_.setVec3("fogColor", fogColor);
    voxelShader_.setInt("atlasTexture", 0);
    voxelShader_.setVec3("tintColor", {1.0f, 0.10f, 0.10f});
    voxelShader_.setFloat("tintStrength", 0.0f);
    atlas_.bind(0);
    voxelShader_.setMat4("model", glm::mat4{1.0f});

    for (const auto& entry : chunkMeshes_) {
        entry.second.opaque.draw();
    }
    const GLboolean cullEnabled = glIsEnabled(GL_CULL_FACE);
    glDisable(GL_CULL_FACE);
    for (const auto& entry : chunkMeshes_) {
        entry.second.cutout.draw();
    }
    if (cullEnabled == GL_TRUE) {
        glEnable(GL_CULL_FACE);
    }
    renderAnimalInstances(timeSeconds);
    atlas_.bind(0);
    voxelShader_.setMat4("model", glm::mat4{1.0f});

    std::vector<std::pair<float, const ChunkGpuMeshes*>> transparent;
    transparent.reserve(chunkMeshes_.size());
    for (const auto& entry : chunkMeshes_) {
        const glm::vec3 center{entry.first.x * kChunkWidth + kChunkWidth * 0.5f, 0.0f, entry.first.z * kChunkDepth + kChunkDepth * 0.5f};
        transparent.push_back({glm::distance(glm::vec2{camera_.position.x, camera_.position.z}, glm::vec2{center.x, center.z}), &entry.second});
    }
    std::sort(transparent.begin(), transparent.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    glDepthMask(GL_FALSE);
    for (const auto& entry : transparent) {
        entry.second->transparent.draw();
    }
    glDepthMask(GL_TRUE);
    glDisable(GL_BLEND);

    const glm::vec3 spawn = chunks_.terrain().safeSpawnPosition();
    glm::mat4 crystalModel{1.0f};
    crystalModel = glm::translate(crystalModel, spawn + glm::vec3{5.0f, 3.0f + 0.4f * std::sin(timeSeconds), 5.0f});
    crystalModel = glm::rotate(crystalModel, timeSeconds, glm::normalize(glm::vec3{0.4f, 1.0f, 0.2f}));
    crystalModel = glm::scale(crystalModel, glm::vec3{0.85f + 0.15f * std::sin(timeSeconds * 2.0f)});
    voxelShader_.setMat4("model", crystalModel);
    crystalMesh_.draw();

    if (selection_.hit) {
        renderSelectionOutline();
    }
    renderCrosshair();
    {
        FrameStageTimer timer("UI rendering");
        renderUi(timeSeconds);
    }
}

void Application::setupUiMeshResources()
{
    glGenVertexArrays(1, &uiVao_);
    glGenBuffers(1, &uiVbo_);
    glBindVertexArray(uiVao_);
    glBindBuffer(GL_ARRAY_BUFFER, uiVbo_);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, sizeof(UiVertex), reinterpret_cast<void*>(offsetof(UiVertex, position)));
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(1, 4, GL_FLOAT, GL_FALSE, sizeof(UiVertex), reinterpret_cast<void*>(offsetof(UiVertex, color)));
    glEnableVertexAttribArray(1);
    glVertexAttribPointer(2, 2, GL_FLOAT, GL_FALSE, sizeof(UiVertex), reinterpret_cast<void*>(offsetof(UiVertex, uv)));
    glEnableVertexAttribArray(2);
    glVertexAttribPointer(3, 1, GL_FLOAT, GL_FALSE, sizeof(UiVertex), reinterpret_cast<void*>(offsetof(UiVertex, textured)));
    glEnableVertexAttribArray(3);
    glBindVertexArray(0);
}

const std::vector<ChunkCoordinate>& Application::activeChunkOrder(int renderRadius)
{
    const ChunkCoordinate center = worldToChunk(static_cast<int>(std::floor(player_.position().x)), static_cast<int>(std::floor(player_.position().z)));
    if (cachedActiveRenderRadius_ != renderRadius || cachedActiveCenter_ != center || cachedActiveLoadingState_ != !initialWorldReady_) {
        cachedActiveRenderRadius_ = renderRadius;
        cachedActiveCenter_ = center;
        cachedActiveLoadingState_ = !initialWorldReady_;
        cachedActiveOrder_.clear();
        for (int dz = -renderRadius; dz <= renderRadius; ++dz) {
            for (int dx = -renderRadius; dx <= renderRadius; ++dx) {
                const ChunkCoordinate coord{center.x + dx, center.z + dz};
                if (validChunkForRuntime(coord)) {
                    cachedActiveOrder_.push_back(coord);
                }
            }
        }
        std::stable_sort(cachedActiveOrder_.begin(), cachedActiveOrder_.end(), [this, renderRadius](ChunkCoordinate a, ChunkCoordinate b) {
            return chunkPriority(a, renderRadius) < chunkPriority(b, renderRadius);
        });
    }
    return cachedActiveOrder_;
}

std::vector<ChunkCoordinate> Application::criticalChunkList() const
{
    const ChunkCoordinate center = worldToChunk(static_cast<int>(std::floor(player_.position().x)), static_cast<int>(std::floor(player_.position().z)));
    std::vector<ChunkCoordinate> result;
    for (int dz = -kCriticalReadyRadiusChunks; dz <= kCriticalReadyRadiusChunks; ++dz) {
        for (int dx = -kCriticalReadyRadiusChunks; dx <= kCriticalReadyRadiusChunks; ++dx) {
            const ChunkCoordinate coord{center.x + dx, center.z + dz};
            if (validChunkForRuntime(coord)) {
                result.push_back(coord);
            }
        }
    }
    std::stable_sort(result.begin(), result.end(), [center](ChunkCoordinate a, ChunkCoordinate b) {
        const int da = (a.x - center.x) * (a.x - center.x) + (a.z - center.z) * (a.z - center.z);
        const int db = (b.x - center.x) * (b.x - center.x) + (b.z - center.z) * (b.z - center.z);
        return da < db;
    });
    return result;
}

bool Application::isCriticalChunk(ChunkCoordinate coord) const
{
    return std::find(criticalChunks_.begin(), criticalChunks_.end(), coord) != criticalChunks_.end();
}

int Application::chunkPriority(ChunkCoordinate coord, int renderRadius) const
{
    const ChunkCoordinate center = cachedActiveCenter_;
    const int dx = coord.x - center.x;
    const int dz = coord.z - center.z;
    const int distanceSq = dx * dx + dz * dz;
    const int bandRadius = std::max(std::abs(dx), std::abs(dz));
    int base = 30000;
    if (bandRadius <= 1) {
        base = 0;
    } else if (bandRadius <= kNearPriorityRadiusChunks) {
        base = 1000;
    } else if (bandRadius <= renderRadius) {
        base = 20000;
    }
    glm::vec3 direction{static_cast<float>(dx), 0.0f, static_cast<float>(dz)};
    int aheadBias = 0;
    if (glm::length(direction) > 0.01f) {
        direction = glm::normalize(direction);
        glm::vec3 forward = camera_.forward();
        forward.y = 0.0f;
        if (glm::length(forward) > 0.01f) {
            aheadBias -= static_cast<int>(std::max(0.0f, glm::dot(glm::normalize(forward), direction)) * 250.0f);
        }
        if (glm::length(recentMovementDirection_) > 0.01f) {
            aheadBias -= static_cast<int>(std::max(0.0f, glm::dot(glm::normalize(recentMovementDirection_), direction)) * 250.0f);
        }
    }
    return base + distanceSq * 16 + aheadBias;
}

int Application::criticalReadyCount() const
{
    int ready = 0;
    for (const ChunkCoordinate coord : criticalChunks_) {
        const Chunk* chunk = chunks_.findChunk(coord);
        const auto meshIt = chunkMeshes_.find(coord);
        if (chunk != nullptr && chunk->generated() && !chunk->dirty() && meshIt != chunkMeshes_.end()) {
            ++ready;
        }
    }
    return ready;
}

bool Application::criticalChunksReady() const
{
    return !criticalChunks_.empty() && criticalReadyCount() == static_cast<int>(criticalChunks_.size());
}

int Application::readyChunkRadius() const
{
    const ChunkCoordinate center = worldToChunk(static_cast<int>(std::floor(player_.position().x)), static_cast<int>(std::floor(player_.position().z)));
    int readyRadius = 0;
    for (int radius = 0; radius <= kDefaultRenderRadiusChunks; ++radius) {
        bool radiusReady = true;
        for (int dz = -radius; dz <= radius && radiusReady; ++dz) {
            for (int dx = -radius; dx <= radius; ++dx) {
                const ChunkCoordinate coord{center.x + dx, center.z + dz};
                if (!validChunkForRuntime(coord)) {
                    continue;
                }
                const Chunk* chunk = chunks_.findChunk(coord);
                const auto meshIt = chunkMeshes_.find(coord);
                if (chunk == nullptr || !chunk->generated() || chunk->dirty() || meshIt == chunkMeshes_.end()) {
                    radiusReady = false;
                    break;
                }
            }
        }
        if (!radiusReady) {
            break;
        }
        readyRadius = radius;
    }
    return readyRadius;
}

void Application::scheduleChunkJobs(int renderRadius)
{
    FrameStageTimer timer("chunk scheduling");
    if (!chunkWorker_) {
        return;
    }
    const auto started = std::chrono::steady_clock::now();
    const std::vector<ChunkCoordinate>& desired = activeChunkOrder(renderRadius);
    auto elapsedMs = [&started]() {
        return std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now() - started).count();
    };

    for (const ChunkCoordinate& coord : desired) {
        if (elapsedMs() >= kChunkJobSchedulingBudgetMs) {
            break;
        }
        if (chunks_.findChunk(coord) != nullptr) {
            continue;
        }
        if (generationJobVersions_.find(coord) != generationJobVersions_.end()) {
            continue;
        }
        const int revision = nextChunkJobRevision_++;
        ChunkWorker::ChunkGenerationJob job;
        job.coord = coord;
        job.generationRevision = revision;
        job.priority = chunkPriority(coord, renderRadius);
        job.terrain = chunks_.terrain();
        job.decorations = chunks_.decorations();
        const ChunkWorker::EnqueueStatus status = chunkWorker_->enqueueGeneration(std::move(job));
        if (status == ChunkWorker::EnqueueStatus::Accepted) {
            generationJobVersions_[coord] = revision;
        }
    }

    const std::vector<ChunkCoordinate> dirty = chunks_.takeDirtyChunks(initialWorldReady_ ? 4 : 9);
    for (const ChunkCoordinate& coord : dirty) {
        if (elapsedMs() >= kChunkJobSchedulingBudgetMs) {
            chunks_.markDirty(coord);
            break;
        }
        std::optional<ChunkMeshSnapshot> snapshot = chunks_.buildMeshSnapshot(coord);
        if (!snapshot) {
            continue;
        }
        ChunkWorker::ChunkMeshJob job;
        job.coord = coord;
        job.meshRevision = chunks_.meshRevisionFor(coord);
        job.priority = chunkPriority(coord, renderRadius);
        job.snapshot = std::move(*snapshot);
        const ChunkWorker::EnqueueStatus status = chunkWorker_->enqueueMesh(std::move(job));
        if (status == ChunkWorker::EnqueueStatus::Full) {
            chunks_.markDirty(coord);
        }
    }
}

void Application::collectChunkWorkerResults(int maxCount, float budgetMs)
{
    FrameStageTimer timer("completed CPU result application");
    performanceCounters_.chunksGeneratedThisFrame = 0;
    performanceCounters_.meshesBuiltThisFrame = 0;
    if (!chunkWorker_) {
        return;
    }
    std::vector<ChunkWorker::CompletedResult> results = chunkWorker_->takeCompleted(maxCount, budgetMs);
    auto resultCoord = [](const ChunkWorker::CompletedResult& result) {
        if (result.type == ChunkWorker::CompletedResult::Type::Generation) {
            return result.generation.coord;
        }
        if (result.type == ChunkWorker::CompletedResult::Type::Mesh) {
            return result.mesh.coord;
        }
        return result.failure.coord;
    };
    std::stable_sort(results.begin(), results.end(), [this, &resultCoord](const ChunkWorker::CompletedResult& a, const ChunkWorker::CompletedResult& b) {
        return chunkPriority(resultCoord(a), kDefaultRenderRadiusChunks) < chunkPriority(resultCoord(b), kDefaultRenderRadiusChunks);
    });
    const ChunkCoordinate center = worldToChunk(static_cast<int>(std::floor(player_.position().x)), static_cast<int>(std::floor(player_.position().z)));
    const int retention = kDefaultRenderRadiusChunks + kRetentionExtraChunks;
    for (ChunkWorker::CompletedResult& result : results) {
        if (result.type == ChunkWorker::CompletedResult::Type::Failure) {
            if (result.failure.jobType == ChunkWorker::FailureResult::JobType::Generation) {
                const auto expected = generationJobVersions_.find(result.failure.coord);
                if (expected != generationJobVersions_.end() && expected->second == result.failure.revision) {
                    generationJobVersions_.erase(expected);
                    std::cerr << "[chunk-worker] generation failed coord=(" << result.failure.coord.x << ',' << result.failure.coord.z
                              << ") revision=" << result.failure.revision << " reason=" << result.failure.reason << '\n';
                }
            } else {
                Chunk* failedChunk = chunks_.findChunk(result.failure.coord);
                if (failedChunk != nullptr && failedChunk->meshRevision() == result.failure.revision) {
                    chunks_.markDirty(result.failure.coord);
                    std::cerr << "[chunk-worker] mesh failed coord=(" << result.failure.coord.x << ',' << result.failure.coord.z
                              << ") revision=" << result.failure.revision << " reason=" << result.failure.reason << '\n';
                }
            }
            continue;
        }
        if (result.type == ChunkWorker::CompletedResult::Type::Generation) {
            const auto expected = generationJobVersions_.find(result.generation.coord);
            if (expected == generationJobVersions_.end() || expected->second != result.generation.generationRevision) {
                continue;
            }
            generationJobVersions_.erase(expected);
            const int dx = result.generation.coord.x - center.x;
            const int dz = result.generation.coord.z - center.z;
            if (dx * dx + dz * dz > retention * retention || chunks_.findChunk(result.generation.coord) != nullptr) {
                continue;
            }
            ChunkBlockData data = std::move(result.generation.data);
            if (chunks_.applyGeneratedChunkData(result.generation.coord, std::move(data), result.generation.supportPlants)) {
                ++performanceCounters_.chunksGeneratedThisFrame;
            }
        } else {
            if (chunks_.findChunk(result.mesh.coord) == nullptr || chunks_.meshRevisionFor(result.mesh.coord) != result.mesh.meshRevision) {
                continue;
            }
            if (pendingChunkMeshUploads_.size() < static_cast<std::size_t>(kMaxChunkWorkerCompletedResults)) {
                PendingChunkMeshUpload upload{result.mesh.coord, result.mesh.meshRevision, result.mesh.priority, std::move(result.mesh.mesh)};
                auto pos = std::find_if(pendingChunkMeshUploads_.begin(), pendingChunkMeshUploads_.end(), [&upload](const PendingChunkMeshUpload& existing) {
                    return upload.priority < existing.priority;
                });
                pendingChunkMeshUploads_.insert(pos, std::move(upload));
                ++performanceCounters_.meshesBuiltThisFrame;
            }
        }
    }
}

void Application::prepareInitialWorldLoading()
{
    criticalChunks_ = criticalChunkList();
    initialWorldReady_ = false;
    loadingReadyChunks_ = 0;
    cachedActiveRenderRadius_ = -1;
}

Application::VisibleChunkStage Application::visibleChunkStage(ChunkCoordinate coord, int& revision) const
{
    revision = 0;
    const Chunk* chunk = chunks_.findChunk(coord);
    const auto meshIt = chunkMeshes_.find(coord);
    if (chunk != nullptr && chunk->generated() && !chunk->dirty() && meshIt != chunkMeshes_.end()) {
        revision = chunk->meshRevision();
        return VisibleChunkStage::Uploaded;
    }
    const auto uploadIt = std::find_if(pendingChunkMeshUploads_.begin(), pendingChunkMeshUploads_.end(), [coord](const PendingChunkMeshUpload& upload) {
        return upload.coord == coord;
    });
    if (uploadIt != pendingChunkMeshUploads_.end()) {
        revision = uploadIt->meshRevision;
        return VisibleChunkStage::QueuedForUpload;
    }
    if (chunk != nullptr && chunk->generated()) {
        revision = chunk->meshRevision();
        return chunk->dirty() ? VisibleChunkStage::QueuedForMesh : VisibleChunkStage::Generated;
    }
    const auto generationIt = generationJobVersions_.find(coord);
    if (generationIt != generationJobVersions_.end()) {
        revision = generationIt->second;
        return VisibleChunkStage::QueuedForGeneration;
    }
    return VisibleChunkStage::Missing;
}

void Application::updateVisibleChunkWatchdog(int renderRadius)
{
    const double now = window_ != nullptr ? glfwGetTime() : 0.0;
    const double timeoutSeconds = initialWorldReady_ ? 3.0 : 2.0;
    const int maxRetries = 3;
    const ChunkCoordinate center = worldToChunk(static_cast<int>(std::floor(player_.position().x)), static_cast<int>(std::floor(player_.position().z)));
    auto stageName = [](VisibleChunkStage stage) {
        switch (stage) {
        case VisibleChunkStage::Missing: return "Missing";
        case VisibleChunkStage::QueuedForGeneration: return "QueuedForGeneration";
        case VisibleChunkStage::Generated: return "Generated";
        case VisibleChunkStage::QueuedForMesh: return "QueuedForMesh";
        case VisibleChunkStage::QueuedForUpload: return "QueuedForUpload";
        case VisibleChunkStage::Uploaded: return "Uploaded";
        }
        return "Unknown";
    };

    std::unordered_set<ChunkCoordinate, ChunkCoordinateHash> visible;
    for (int dz = -renderRadius; dz <= renderRadius; ++dz) {
        for (int dx = -renderRadius; dx <= renderRadius; ++dx) {
            const ChunkCoordinate coord{center.x + dx, center.z + dz};
            if (!validChunkForRuntime(coord)) {
                continue;
            }
            visible.insert(coord);
            int revision = 0;
            const VisibleChunkStage stage = visibleChunkStage(coord, revision);
            VisibleChunkProgress& progress = visibleChunkProgress_[coord];
            if (progress.stage != stage || progress.revision != revision || progress.stageStartedSeconds <= 0.0) {
                progress.stage = stage;
                progress.revision = revision;
                progress.stageStartedSeconds = now;
                if (stage == VisibleChunkStage::Uploaded) {
                    progress.retryCount = 0;
                }
                continue;
            }
            if (stage == VisibleChunkStage::Uploaded || now - progress.stageStartedSeconds < timeoutSeconds) {
                continue;
            }
            if (progress.retryCount < maxRetries) {
                if (stage == VisibleChunkStage::Missing || stage == VisibleChunkStage::QueuedForGeneration) {
                    generationJobVersions_.erase(coord);
                } else if (stage == VisibleChunkStage::QueuedForUpload) {
                    pendingChunkMeshUploads_.erase(std::remove_if(pendingChunkMeshUploads_.begin(), pendingChunkMeshUploads_.end(), [coord](const PendingChunkMeshUpload& upload) {
                        return upload.coord == coord;
                    }), pendingChunkMeshUploads_.end());
                    chunks_.markDirty(coord);
                } else {
                    chunks_.markDirty(coord);
                }
                ++progress.retryCount;
                progress.stageStartedSeconds = now;
                progress.lastDiagnosticSeconds = now;
                std::cerr << "[chunk-watchdog] coord=(" << coord.x << ',' << coord.z
                          << ") stuckState=" << stageName(stage)
                          << " revision=" << revision
                          << " retry=" << progress.retryCount << '/' << maxRetries << '\n';
            } else if (now - progress.lastDiagnosticSeconds > 5.0) {
                progress.lastDiagnosticSeconds = now;
                std::cerr << "[chunk-watchdog] coord=(" << coord.x << ',' << coord.z
                          << ") retryLimit state=" << stageName(stage)
                          << " revision=" << revision << '\n';
            }
        }
    }

    for (auto it = visibleChunkProgress_.begin(); it != visibleChunkProgress_.end();) {
        if (visible.find(it->first) == visible.end()) {
            it = visibleChunkProgress_.erase(it);
        } else {
            ++it;
        }
    }
}
void Application::updateChunkMeshes()
{
    const int renderRadius = initialWorldReady_ ? kDefaultRenderRadiusChunks : kCriticalReadyRadiusChunks;
    (void)chunks_.unloadOutside(player_.position(), kDefaultRenderRadiusChunks + kRetentionExtraChunks);
    updateVisibleChunkWatchdog(renderRadius);
    scheduleChunkJobs(renderRadius);
    const AdaptiveWorkLimits limits = adaptiveWorkLimits(lastMeasuredFrameMs_);
    const int resultLimit = initialWorldReady_ ? limits.completedResults : std::max(limits.completedResults, 4);
    const int uploadLimit = initialWorldReady_ ? limits.gpuUploads : std::max(limits.gpuUploads, 3);
    collectChunkWorkerResults(resultLimit, kChunkResultApplicationBudgetMs);
    for (auto it = chunkMeshes_.begin(); it != chunkMeshes_.end();) {
        if (chunks_.findChunk(it->first) == nullptr) {
            it->second.opaque.destroy();
            it->second.transparent.destroy();
            it->second.cutout.destroy();
            it = chunkMeshes_.erase(it);
        } else {
            ++it;
        }
    }
    const int uploaded = uploadPendingChunkMeshes(uploadLimit, kGpuUploadBudgetMs);
    loadingReadyChunks_ = criticalReadyCount();
    if (!initialWorldReady_ && criticalChunksReady()) {
        initialWorldReady_ = true;
        cachedActiveRenderRadius_ = -1;
        logStartupCheckpoint("minimal world ready");
    }
    const ChunkManagerStats chunkStats = chunks_.stats();
    const ChunkWorker::Stats workerStats = chunkWorker_ ? chunkWorker_->stats() : ChunkWorker::Stats{};
    performanceCounters_.loadedChunks = chunkStats.loadedChunks;
    performanceCounters_.generationQueueSize = workerStats.pendingGenerationJobs;
    performanceCounters_.meshQueueSize = workerStats.pendingMeshJobs;
    performanceCounters_.uploadQueueSize = static_cast<int>(pendingChunkMeshUploads_.size());
    performanceCounters_.gpuUploadsThisFrame = uploaded;
    performanceCounters_.activeAnimals = static_cast<int>(animals_.animals().size());
    performanceCounters_.activeItemEntities = itemEntities_.activeCount();
}

int Application::uploadPendingChunkMeshes(int maxCount, float budgetMs)
{
    FrameStageTimer timer("GPU upload");
    int uploaded = 0;
    const auto started = std::chrono::steady_clock::now();
    while (!pendingChunkMeshUploads_.empty() && uploaded < std::max(0, maxCount)) {
        const float elapsedMs = std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now() - started).count();
        if (elapsedMs >= budgetMs) {
            break;
        }
        PendingChunkMeshUpload upload = std::move(pendingChunkMeshUploads_.front());
        pendingChunkMeshUploads_.pop_front();
        Chunk* chunk = chunks_.findChunk(upload.coord);
        if (chunk == nullptr || chunk->meshRevision() != upload.meshRevision) {
            continue;
        }
        ChunkGpuMeshes& gpu = chunkMeshes_[upload.coord];
        gpu.opaque.upload(upload.mesh.opaque);
        gpu.transparent.upload(upload.mesh.transparent);
        gpu.cutout.upload(upload.mesh.cutout);
        chunk->markMeshesClean(upload.mesh.opaque.stats, upload.mesh.transparent.stats, upload.mesh.cutout.stats);
        ++uploaded;
    }
    return uploaded;
}
namespace {

MeshData buildAnimalMaterialCube(int tile)
{
    struct AnimalFace {
        glm::ivec3 normal;
        std::array<glm::vec3, 4> corners;
    };
    static const std::array<AnimalFace, 6> faces{{
        {{1, 0, 0}, {{{1, 0, 0}, {1, 1, 0}, {1, 1, 1}, {1, 0, 1}}}},
        {{-1, 0, 0}, {{{0, 0, 0}, {0, 0, 1}, {0, 1, 1}, {0, 1, 0}}}},
        {{0, 1, 0}, {{{0, 1, 0}, {0, 1, 1}, {1, 1, 1}, {1, 1, 0}}}},
        {{0, -1, 0}, {{{0, 0, 0}, {1, 0, 0}, {1, 0, 1}, {0, 0, 1}}}},
        {{0, 0, 1}, {{{0, 0, 1}, {1, 0, 1}, {1, 1, 1}, {0, 1, 1}}}},
        {{0, 0, -1}, {{{0, 0, 0}, {0, 1, 0}, {1, 1, 0}, {1, 0, 0}}}},
    }};
    const int clamped = std::clamp(tile, 0, kAnimalAtlasMaterialCount - 1);
    const float tileWidth = 1.0f / static_cast<float>(kAnimalAtlasMaterialCount);
    const float minU = static_cast<float>(clamped) * tileWidth;
    const float maxU = minU + tileWidth;
    const std::array<glm::vec2, 4> uvs{{{minU, 0.0f}, {minU, 1.0f}, {maxU, 1.0f}, {maxU, 0.0f}}};
    MeshData mesh;
    for (const AnimalFace& face : faces) {
        const std::uint32_t base = static_cast<std::uint32_t>(mesh.vertices.size());
        for (std::size_t i = 0; i < face.corners.size(); ++i) {
            mesh.vertices.push_back({face.corners[i], glm::vec3{face.normal}, uvs[i]});
        }
        mesh.indices.insert(mesh.indices.end(), {base, base + 1U, base + 2U, base, base + 2U, base + 3U});
        ++mesh.stats.visibleFaceCount;
    }
    mesh.stats.vertexCount = static_cast<std::uint32_t>(mesh.vertices.size());
    mesh.stats.indexCount = static_cast<std::uint32_t>(mesh.indices.size());
    return mesh;
}

} // namespace

void Application::createAnimalMeshes()
{
    for (int tile = 0; tile < kAnimalAtlasMaterialCount; ++tile) {
        animalMaterialMeshes_[static_cast<std::size_t>(tile)].upload(buildAnimalMaterialCube(tile));
    }
}
void Application::createOutlineMesh()
{
    const std::array<float, 24> vertices{0.0f,0.0f,0.0f, 1.0f,0.0f,0.0f, 1.0f,1.0f,0.0f, 0.0f,1.0f,0.0f, 0.0f,0.0f,1.0f, 1.0f,0.0f,1.0f, 1.0f,1.0f,1.0f, 0.0f,1.0f,1.0f};
    const std::array<std::uint32_t, 24> indices{0,1,1,2,2,3,3,0, 4,5,5,6,6,7,7,4, 0,4,1,5,2,6,3,7};
    glGenVertexArrays(1, &outlineVao_);
    glGenBuffers(1, &outlineVbo_);
    glGenBuffers(1, &outlineEbo_);
    glBindVertexArray(outlineVao_);
    glBindBuffer(GL_ARRAY_BUFFER, outlineVbo_);
    glBufferData(GL_ARRAY_BUFFER, static_cast<GLsizeiptr>(vertices.size() * sizeof(float)), vertices.data(), GL_STATIC_DRAW);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, outlineEbo_);
    glBufferData(GL_ELEMENT_ARRAY_BUFFER, static_cast<GLsizeiptr>(indices.size() * sizeof(std::uint32_t)), indices.data(), GL_STATIC_DRAW);
    glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, 3 * sizeof(float), nullptr);
    glEnableVertexAttribArray(0);
    glBindVertexArray(0);
}

void Application::createCrosshairMesh()
{
    const std::array<float, 8> vertices{-0.018f, 0.0f, 0.018f, 0.0f, 0.0f, -0.032f, 0.0f, 0.032f};
    glGenVertexArrays(1, &crosshairVao_);
    glGenBuffers(1, &crosshairVbo_);
    glBindVertexArray(crosshairVao_);
    glBindBuffer(GL_ARRAY_BUFFER, crosshairVbo_);
    glBufferData(GL_ARRAY_BUFFER, static_cast<GLsizeiptr>(vertices.size() * sizeof(float)), vertices.data(), GL_STATIC_DRAW);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 2 * sizeof(float), nullptr);
    glEnableVertexAttribArray(0);
    glBindVertexArray(0);
}

void Application::renderSelectionOutline() const
{
    const glm::vec3 offset{static_cast<float>(selection_.voxel.x) - 0.005f, static_cast<float>(selection_.voxel.y) - 0.005f, static_cast<float>(selection_.voxel.z) - 0.005f};
    glm::mat4 model{1.0f};
    model = glm::translate(model, offset);
    model = glm::scale(model, glm::vec3{1.01f});
    lineShader_.use();
    lineShader_.setMat4("view", camera_.viewMatrix());
    lineShader_.setMat4("projection", camera_.projectionMatrix());
    lineShader_.setMat4("model", model);
    lineShader_.setVec3("lineColor", {0.05f, 0.05f, 0.05f});
    glLineWidth(2.0f);
    glBindVertexArray(outlineVao_);
    glDrawElements(GL_LINES, 24, GL_UNSIGNED_INT, nullptr);
    glBindVertexArray(0);
    glLineWidth(1.0f);
}

void Application::renderCrosshair() const
{
    const GLboolean depthEnabled = glIsEnabled(GL_DEPTH_TEST);
    const GLboolean cullEnabled = glIsEnabled(GL_CULL_FACE);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_CULL_FACE);
    crosshairShader_.use();
    crosshairShader_.setVec3("lineColor", {0.0f, 0.0f, 0.0f});
    glBindVertexArray(crosshairVao_);
    glDrawArrays(GL_LINES, 0, 4);
    glBindVertexArray(0);
    if (depthEnabled == GL_TRUE) { glEnable(GL_DEPTH_TEST); }
    if (cullEnabled == GL_TRUE) { glEnable(GL_CULL_FACE); }
}

void Application::appendStackIconQuads(std::vector<UiQuad>& quads, const ItemStack& stack, glm::vec2 min, glm::vec2 max) const
{
    if (stack.isEmpty()) {
        return;
    }
    const ItemDefinition& def = ItemRegistry::get(stack.id);
    const float tileWidth = 1.0f / static_cast<float>(kRuntimeUiAtlasTileCount);
    UiQuad icon;
    icon.min = min;
    icon.max = max;
    icon.color = {1.0f, 1.0f, 1.0f, 1.0f};
    icon.uvMin = {def.iconTile * tileWidth, 0.0f};
    icon.uvMax = {icon.uvMin.x + tileWidth, 1.0f};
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
        UiQuad back;
        back.min = {min.x + 3.0f, max.y - 5.0f};
        back.max = {max.x - 3.0f, max.y - 3.0f};
        back.color = {0.08f, 0.06f, 0.04f, 0.92f};
        back.kind = UiQuadKind::Bar;
        quads.push_back(back);
        UiQuad fill = back;
        fill.max.x = fill.min.x + (back.max.x - back.min.x) * ratio;
        fill.color = {0.28f, 0.92f, 0.35f, 0.96f};
        quads.push_back(fill);
    }
}

void Application::appendLoadingOverlay(std::vector<UiQuad>& quads) const
{
    if (initialWorldReady_) {
        return;
    }
    const float w = static_cast<float>(width_);
    const float h = static_cast<float>(height_);
    UiQuad shade;
    shade.min = {0.0f, 0.0f};
    shade.max = {w, h};
    shade.color = {0.02f, 0.025f, 0.03f, 0.62f};
    shade.kind = UiQuadKind::Overlay;
    quads.push_back(shade);
    const float panelW = 300.0f;
    const float x0 = (w - panelW) * 0.5f;
    const float y0 = h * 0.50f;
    UiQuad panel;
    panel.min = {x0, y0};
    panel.max = {x0 + panelW, y0 + 176.0f};
    panel.color = {0.06f, 0.07f, 0.08f, 0.92f};
    panel.kind = UiQuadKind::Panel;
    quads.push_back(panel);
    const int total = std::max(1, static_cast<int>(criticalChunks_.size()));
    const std::string title = "Dünya yükleniyor...";
    const std::string progress = "Hazır chunk: " + std::to_string(loadingReadyChunks_) + " / " + std::to_string(total);
    appendUiText(quads, title, {x0 + 18.0f, y0 + 14.0f}, 1.35f, {0.94f, 0.96f, 0.90f, 1.0f}, true);
    appendUiText(quads, progress, {x0 + 18.0f, y0 + 34.0f}, 1.15f, {0.74f, 0.88f, 0.98f, 1.0f}, true);
    const float ratio = std::clamp(static_cast<float>(loadingReadyChunks_) / static_cast<float>(total), 0.0f, 1.0f);
    UiQuad barBack;
    barBack.min = {x0 + 18.0f, y0 + 58.0f};
    barBack.max = {x0 + panelW - 18.0f, y0 + 68.0f};
    barBack.color = {0.10f, 0.11f, 0.12f, 0.95f};
    barBack.kind = UiQuadKind::Bar;
    quads.push_back(barBack);
    UiQuad barFill = barBack;
    barFill.max.x = barFill.min.x + (barBack.max.x - barBack.min.x) * ratio;
    barFill.color = {0.38f, 0.72f, 0.95f, 0.98f};
    quads.push_back(barFill);
    const float cell = 16.0f;
    const float gap = 5.0f;
    const float gridW = 5.0f * cell + 4.0f * gap;
    const float gx = (w - gridW) * 0.5f;
    for (int i = 0; i < 25; ++i) {
        UiQuad cellQuad;
        cellQuad.min = {gx + (i % 5) * (cell + gap), y0 + 78.0f + (i / 5) * (cell + 2.0f)};
        cellQuad.max = cellQuad.min + glm::vec2{cell, cell};
        cellQuad.color = i < loadingReadyChunks_ ? glm::vec4{0.42f, 0.86f, 0.55f, 0.96f} : glm::vec4{0.18f, 0.20f, 0.22f, 0.92f};
        cellQuad.kind = UiQuadKind::Slot;
        quads.push_back(cellQuad);
    }
}

void Application::appendDragVisuals(std::vector<UiQuad>& quads) const
{
    if (!(inventoryOpen_ || tableOpen_)) {
        return;
    }
    double mx = 0.0;
    double my = 0.0;
    if (window_ != nullptr) {
        glfwGetCursorPos(window_, &mx, &my);
    }
    const UiSlotTarget target = uiSlotTargetAt(mx, my);
    auto slotRect = [this](const UiSlotTarget& slotTarget, glm::vec2& min, glm::vec2& max) {
        const float panelW = 456.0f;
        const float panelH = 340.0f;
        const float x0 = (static_cast<float>(width_) - panelW) * 0.5f;
        const float y0 = (static_cast<float>(height_) - panelH) * 0.5f;
        const float slot = 34.0f;
        if (slotTarget.kind == UiSlotTargetKind::Inventory && slotTarget.index >= 0 && slotTarget.index < Inventory::kTotalSlots) {
            const int col = slotTarget.index % 9;
            const int row = slotTarget.index / 9;
            min = {x0 + 36.0f + col * slot, y0 + 158.0f + row * slot};
            max = min + glm::vec2{30.0f, 30.0f};
            return true;
        }
        if (slotTarget.kind == UiSlotTargetKind::Hotbar && slotTarget.index >= 0 && slotTarget.index < Inventory::kHotbarSlots) {
            const float hotbarSlot = 36.0f;
            const float startX = (static_cast<float>(width_) - hotbarSlot * Inventory::kHotbarSlots) * 0.5f;
            min = {startX + slotTarget.index * hotbarSlot, static_cast<float>(height_) - 48.0f};
            max = min + glm::vec2{hotbarSlot - 2.0f, hotbarSlot - 2.0f};
            return true;
        }
        if (slotTarget.kind == UiSlotTargetKind::Crafting) {
            const CraftingGrid& grid = tableOpen_ ? tableCrafting_ : playerCrafting_;
            if (slotTarget.index >= 0 && slotTarget.index < grid.width() * grid.height()) {
                const int x = slotTarget.index % grid.width();
                const int y = slotTarget.index / grid.width();
                min = {x0 + 42.0f + x * slot, y0 + 38.0f + y * slot};
                max = min + glm::vec2{30.0f, 30.0f};
                return true;
            }
        }
        if (slotTarget.kind == UiSlotTargetKind::Output) {
            min = {x0 + 250.0f, y0 + 45.0f};
            max = min + glm::vec2{34.0f, 34.0f};
            return true;
        }
        return false;
    };

    glm::vec2 slotMin{0.0f};
    glm::vec2 slotMax{0.0f};
    if (slotRect(target, slotMin, slotMax)) {
        UiQuad hover;
        hover.min = slotMin;
        hover.max = slotMax;
        hover.color = drag_.active ? (canDropHeldStackOn(target) ? glm::vec4{0.36f, 0.86f, 0.50f, 0.24f} : glm::vec4{0.90f, 0.18f, 0.16f, 0.28f})
                                   : glm::vec4{1.0f, 1.0f, 1.0f, target.kind == UiSlotTargetKind::Output ? 0.20f : 0.14f};
        hover.kind = UiQuadKind::Overlay;
        quads.push_back(hover);
    } else if (drag_.active) {
        UiQuad invalid;
        invalid.min = {static_cast<float>(mx) - 18.0f, static_cast<float>(my) - 18.0f};
        invalid.max = {static_cast<float>(mx) + 18.0f, static_cast<float>(my) + 18.0f};
        invalid.color = {0.90f, 0.18f, 0.16f, 0.25f};
        invalid.kind = UiQuadKind::Overlay;
        quads.push_back(invalid);
    }
    if (drag_.active) {
        appendStackIconQuads(quads, drag_.stack, {static_cast<float>(mx) - 15.0f, static_cast<float>(my) - 15.0f}, {static_cast<float>(mx) + 15.0f, static_cast<float>(my) + 15.0f});
    }
}


void Application::appendItemTooltip(std::vector<UiQuad>& quads) const
{
    if (!(inventoryOpen_ || tableOpen_)) {
        return;
    }
    double mx = 0.0;
    double my = 0.0;
    if (window_ != nullptr) {
        glfwGetCursorPos(window_, &mx, &my);
    }
    const UiSlotTarget target = uiSlotTargetAt(mx, my);
    ItemStack previewStack = ItemStack::empty();
    if (target.kind == UiSlotTargetKind::Output) {
        const CraftingGrid& grid = tableOpen_ ? tableCrafting_ : playerCrafting_;
        previewStack = recipes_.outputFor(grid).value_or(ItemStack::empty());
    } else if (const ItemStack* stack = stackForTarget(target)) {
        previewStack = *stack;
    }
    if (previewStack.isEmpty() && drag_.active) {
        previewStack = drag_.stack;
    }
    const std::string label = formatItemStackLabel(previewStack, true, true);
    if (label.empty()) {
        return;
    }
    const float scale = 1.45f;
    const glm::vec2 textSize = measureUiText(label, scale);
    glm::vec2 min{static_cast<float>(mx) + 14.0f, static_cast<float>(my) + 14.0f};
    min.x = std::min(min.x, static_cast<float>(width_) - textSize.x - 14.0f);
    min.y = std::min(min.y, static_cast<float>(height_) - textSize.y - 14.0f);
    min.x = std::max(6.0f, min.x);
    min.y = std::max(6.0f, min.y);
    UiQuad back;
    back.min = min - glm::vec2{6.0f, 5.0f};
    back.max = min + textSize + glm::vec2{6.0f, 5.0f};
    back.color = {0.02f, 0.025f, 0.03f, 0.88f};
    back.kind = UiQuadKind::Overlay;
    quads.push_back(back);
    appendUiText(quads, label, min, scale, {0.96f, 0.94f, 0.82f, 1.0f}, true);
}

void Application::appendWorldItemLabel(std::vector<UiQuad>& quads) const
{
    if (inventoryOpen_ || tableOpen_ || currentTarget_.kind != TargetResult::Kind::Item) {
        return;
    }
    const std::string label = formatItemStackLabel(currentTarget_.itemStack, true, ItemRegistry::isTool(currentTarget_.itemStack.id));
    if (label.empty()) {
        return;
    }
    const float scale = 1.45f;
    const glm::vec2 textSize = measureUiText(label, scale);
    glm::vec2 min{static_cast<float>(width_) * 0.5f - textSize.x * 0.5f, static_cast<float>(height_) * 0.5f + 22.0f};
    min.x = std::clamp(min.x, 6.0f, static_cast<float>(width_) - textSize.x - 6.0f);
    min.y = std::clamp(min.y, 6.0f, static_cast<float>(height_) - textSize.y - 6.0f);
    UiQuad back;
    back.min = min - glm::vec2{6.0f, 5.0f};
    back.max = min + textSize + glm::vec2{6.0f, 5.0f};
    back.color = {0.02f, 0.025f, 0.03f, 0.72f};
    back.kind = UiQuadKind::Overlay;
    quads.push_back(back);
    appendUiText(quads, label, min, scale, {0.96f, 0.94f, 0.82f, 1.0f}, true);
}

void Application::renderUi(float)
{
    HudSnapshot snapshot = hud_.snapshot(health_, hunger_, inventory_, mining_, oxygen_, cameraUnderwater_, inventoryOpen_ || tableOpen_);
    snapshot.performance = performanceCounters_;
    snapshot.performanceVisible = true;
    std::vector<UiQuad> quads = ui_.buildHudQuads(snapshot, width_, height_);
    if (inventoryOpen_ || tableOpen_) {
        std::vector<UiQuad> inventoryQuads = ui_.buildInventoryQuads(inventory_, tableOpen_ ? tableCrafting_ : playerCrafting_, width_, height_);
        quads.insert(quads.end(), inventoryQuads.begin(), inventoryQuads.end());
    }
    appendLoadingOverlay(quads);
    appendWorldItemLabel(quads);
    appendDragVisuals(quads);
    appendItemTooltip(quads);
    renderUiQuads(quads);
}

void Application::renderUiQuads(const std::vector<UiQuad>& quads)
{
    uiVertices_.clear();
    uiVertices_.reserve(quads.size() * 6U);
    for (const UiQuad& q : quads) {
        const UiVertex a{q.min, q.color, q.uvMin, q.textured ? 1.0f : 0.0f};
        const UiVertex b{{q.max.x, q.min.y}, q.color, {q.uvMax.x, q.uvMin.y}, q.textured ? 1.0f : 0.0f};
        const UiVertex c{q.max, q.color, q.uvMax, q.textured ? 1.0f : 0.0f};
        const UiVertex d{{q.min.x, q.max.y}, q.color, {q.uvMin.x, q.uvMax.y}, q.textured ? 1.0f : 0.0f};
        uiVertices_.insert(uiVertices_.end(), {a, b, c, a, c, d});
    }
    if (uiVertices_.empty()) {
        return;
    }

    glBindVertexArray(uiVao_);
    glBindBuffer(GL_ARRAY_BUFFER, uiVbo_);
    if (uiVertices_.size() > uiVertexCapacity_) {
        uiVertexCapacity_ = uiVertices_.size();
        glBufferData(GL_ARRAY_BUFFER, static_cast<GLsizeiptr>(uiVertexCapacity_ * sizeof(UiVertex)), uiVertices_.data(), GL_DYNAMIC_DRAW);
    } else {
        glBufferSubData(GL_ARRAY_BUFFER, 0, static_cast<GLsizeiptr>(uiVertices_.size() * sizeof(UiVertex)), uiVertices_.data());
    }

    const GLboolean depthEnabled = glIsEnabled(GL_DEPTH_TEST);
    const GLboolean cullEnabled = glIsEnabled(GL_CULL_FACE);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_CULL_FACE);
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    uiShader_.use();
    uiShader_.setFloat("screenWidth", static_cast<float>(width_));
    uiShader_.setFloat("screenHeight", static_cast<float>(height_));
    uiShader_.setInt("uiTexture", 0);
    uiAtlas_.bind(0);
    glDrawArrays(GL_TRIANGLES, 0, static_cast<GLsizei>(uiVertices_.size()));
    glDisable(GL_BLEND);
    if (depthEnabled == GL_TRUE) { glEnable(GL_DEPTH_TEST); }
    if (cullEnabled == GL_TRUE) { glEnable(GL_CULL_FACE); }
    glBindVertexArray(0);
}

bool Application::inventorySlotAt(double mouseX, double mouseY, int& slotIndex) const
{
    const float panelW = 456.0f;
    const float panelH = 340.0f;
    const float x0 = (static_cast<float>(width_) - panelW) * 0.5f;
    const float y0 = (static_cast<float>(height_) - panelH) * 0.5f;
    const float slot = 34.0f;
    for (int i = 0; i < Inventory::kTotalSlots; ++i) {
        const int col = i % 9;
        const int row = i / 9;
        const float sx = x0 + 36.0f + col * slot;
        const float sy = y0 + 158.0f + row * slot;
        if (mouseX >= sx && mouseX <= sx + 30.0f && mouseY >= sy && mouseY <= sy + 30.0f) {
            slotIndex = i;
            return true;
        }
    }
    return false;
}

bool Application::hotbarSlotAt(double mouseX, double mouseY, int& slotIndex) const
{
    const float slot = 36.0f;
    const float startX = (static_cast<float>(width_) - slot * Inventory::kHotbarSlots) * 0.5f;
    const float y = static_cast<float>(height_) - 48.0f;
    for (int i = 0; i < Inventory::kHotbarSlots; ++i) {
        const float sx = startX + i * slot;
        if (mouseX >= sx && mouseX <= sx + slot - 2.0f && mouseY >= y && mouseY <= y + slot - 2.0f) {
            slotIndex = i;
            return true;
        }
    }
    return false;
}

bool Application::craftingSlotAt(double mouseX, double mouseY, int& slotIndex, bool& outputSlot) const
{
    const CraftingGrid& grid = tableOpen_ ? tableCrafting_ : playerCrafting_;
    const float panelW = 456.0f;
    const float panelH = 340.0f;
    const float x0 = (static_cast<float>(width_) - panelW) * 0.5f;
    const float y0 = (static_cast<float>(height_) - panelH) * 0.5f;
    const float slot = 34.0f;
    outputSlot = false;
    for (int y = 0; y < grid.height(); ++y) {
        for (int x = 0; x < grid.width(); ++x) {
            const float sx = x0 + 42.0f + x * slot;
            const float sy = y0 + 38.0f + y * slot;
            if (mouseX >= sx && mouseX <= sx + 30.0f && mouseY >= sy && mouseY <= sy + 30.0f) {
                slotIndex = y * grid.width() + x;
                return true;
            }
        }
    }
    const float ox = x0 + 250.0f;
    const float oy = y0 + 45.0f;
    if (mouseX >= ox && mouseX <= ox + 34.0f && mouseY >= oy && mouseY <= oy + 34.0f) {
        slotIndex = -1;
        outputSlot = true;
        return true;
    }
    return false;
}

UiSlotTarget Application::uiSlotTargetAt(double mouseX, double mouseY) const
{
    int inventorySlot = -1;
    if (inventorySlotAt(mouseX, mouseY, inventorySlot)) {
        return {UiSlotTargetKind::Inventory, inventorySlot};
    }
    int craftingSlot = -1;
    bool outputSlot = false;
    if (craftingSlotAt(mouseX, mouseY, craftingSlot, outputSlot)) {
        return {outputSlot ? UiSlotTargetKind::Output : UiSlotTargetKind::Crafting, craftingSlot};
    }
    int hotbarSlot = -1;
    if (hotbarSlotAt(mouseX, mouseY, hotbarSlot)) {
        return {UiSlotTargetKind::Hotbar, hotbarSlot};
    }
    return {};
}

int Application::targetKey(const UiSlotTarget& target) const
{
    return static_cast<int>(target.kind) * 1000 + target.index;
}

const ItemStack* Application::stackForTarget(const UiSlotTarget& target) const
{
    if (target.kind == UiSlotTargetKind::Inventory && target.index >= 0 && target.index < Inventory::kTotalSlots) {
        return &inventory_.slot(target.index);
    }
    if (target.kind == UiSlotTargetKind::Hotbar && target.index >= 0 && target.index < Inventory::kHotbarSlots) {
        return &inventory_.slot(target.index);
    }
    if (target.kind == UiSlotTargetKind::Crafting) {
        const CraftingGrid& grid = tableOpen_ ? tableCrafting_ : playerCrafting_;
        if (target.index >= 0 && target.index < grid.width() * grid.height()) {
            return &grid.slot(target.index % grid.width(), target.index / grid.width());
        }
    }
    return nullptr;
}
ItemStack* Application::stackForTarget(const UiSlotTarget& target)
{
    if (target.kind == UiSlotTargetKind::Inventory && target.index >= 0 && target.index < Inventory::kTotalSlots) {
        return &inventory_.slot(target.index);
    }
    if (target.kind == UiSlotTargetKind::Hotbar && target.index >= 0 && target.index < Inventory::kHotbarSlots) {
        return &inventory_.slot(target.index);
    }
    if (target.kind == UiSlotTargetKind::Crafting) {
        CraftingGrid& grid = tableOpen_ ? tableCrafting_ : playerCrafting_;
        if (target.index >= 0 && target.index < grid.width() * grid.height()) {
            return &grid.slot(target.index % grid.width(), target.index / grid.width());
        }
    }
    return nullptr;
}

bool Application::canDropHeldStackOn(const UiSlotTarget& target) const
{
    if (!drag_.active) {
        return false;
    }
    if (drag_.fromOutput) {
        return target.kind == UiSlotTargetKind::Inventory || target.kind == UiSlotTargetKind::Hotbar || target.kind == UiSlotTargetKind::Output;
    }
    return target.kind == UiSlotTargetKind::Inventory || target.kind == UiSlotTargetKind::Hotbar || target.kind == UiSlotTargetKind::Crafting;
}

void Application::clearDrag()
{
    drag_ = DragState{};
}

void Application::beginLeftDrag(const UiSlotTarget& target)
{
    if (target.kind == UiSlotTargetKind::Output) {
        CraftingGrid& grid = tableOpen_ ? tableCrafting_ : playerCrafting_;
        const std::optional<ItemStack> output = recipes_.outputFor(grid);
        if (output && !output->isEmpty()) {
            drag_.active = true;
            drag_.rightButton = false;
            drag_.fromOutput = true;
            drag_.outputFromTable = tableOpen_;
            drag_.sourceKind = DragSourceKind::Output;
            drag_.sourceIndex = -1;
            drag_.stack = *output;
        }
        return;
    }
    ItemStack* source = stackForTarget(target);
    if (source == nullptr || source->isEmpty()) {
        return;
    }
    drag_.active = true;
    drag_.rightButton = false;
    drag_.fromOutput = false;
    drag_.sourceKind = (target.kind == UiSlotTargetKind::Inventory || target.kind == UiSlotTargetKind::Hotbar) ? DragSourceKind::Inventory : DragSourceKind::Crafting;
    drag_.sourceIndex = target.index;
    drag_.stack = *source;
    *source = ItemStack::empty();
    if (drag_.sourceKind == DragSourceKind::Inventory) {
        inventory_.markChanged();
    }
}

void Application::cancelDragToSourceOrInventory()
{
    if (!drag_.active || drag_.fromOutput) {
        clearDrag();
        return;
    }
    ItemStack remaining = drag_.stack;
    UiSlotTarget sourceTarget;
    sourceTarget.kind = drag_.sourceKind == DragSourceKind::Inventory ? UiSlotTargetKind::Inventory :
                        (drag_.sourceKind == DragSourceKind::Crafting ? UiSlotTargetKind::Crafting : UiSlotTargetKind::None);
    sourceTarget.index = drag_.sourceIndex;
    if (ItemStack* source = stackForTarget(sourceTarget)) {
        const ItemStack beforeSource = *source;
        if (source->isEmpty()) {
            *source = remaining;
            remaining = ItemStack::empty();
        } else if (source->canMergeWith(remaining)) {
            source->addFrom(remaining);
        }
        if (sourceTarget.kind == UiSlotTargetKind::Inventory && !itemStackValueEqual(beforeSource, *source)) {
            inventory_.markChanged();
        }
    }
    if (!remaining.isEmpty()) {
        remaining = inventory_.addStack(remaining);
    }
    drag_.stack = remaining;
    if (drag_.stack.isEmpty()) {
        clearDrag();
    }
}

void Application::finishLeftDrag(const UiSlotTarget& target)
{
    if (!drag_.active) {
        return;
    }
    if (drag_.fromOutput) {
        if (target.kind == UiSlotTargetKind::Output) {
            CraftingGrid& grid = drag_.outputFromTable ? tableCrafting_ : playerCrafting_;
            if (recipes_.craft(grid, inventory_)) {
                (void)audio_.play2D("crafting_result");
            }
        } else if (craftOutputIntoTarget(target)) {
            (void)audio_.play2D("crafting_result");
        }
        clearDrag();
        return;
    }
    ItemStack* destination = stackForTarget(target);
    if (destination == nullptr) {
        cancelDragToSourceOrInventory();
        return;
    }
    const bool destinationIsInventory = target.kind == UiSlotTargetKind::Inventory || target.kind == UiSlotTargetKind::Hotbar;
    const ItemStack beforeDestination = *destination;
    if (destination->isEmpty()) {
        *destination = drag_.stack;
        clearDrag();
    } else if (destination->sameStackIdentity(drag_.stack)) {
        destination->addFrom(drag_.stack);
        if (drag_.stack.isEmpty()) {
            clearDrag();
        } else {
            drag_.sourceKind = DragSourceKind::None;
            drag_.sourceIndex = -1;
        }
    } else {
        std::swap(*destination, drag_.stack);
        if (drag_.stack.isEmpty()) {
            clearDrag();
        } else {
            drag_.sourceKind = DragSourceKind::None;
            drag_.sourceIndex = -1;
        }
    }
    if (destinationIsInventory && !itemStackValueEqual(beforeDestination, *destination)) {
        inventory_.markChanged();
    }
}

void Application::beginRightDrag(const UiSlotTarget& target)
{
    if (!drag_.active) {
        if (target.kind == UiSlotTargetKind::Output) {
            CraftingGrid& grid = tableOpen_ ? tableCrafting_ : playerCrafting_;
            if (recipes_.craft(grid, inventory_)) {
                (void)audio_.play2D("crafting_result");
            }
            return;
        }
        ItemStack* source = stackForTarget(target);
        if (source == nullptr || source->isEmpty()) {
            return;
        }
        const int half = (source->count + 1) / 2;
        drag_.active = true;
        drag_.rightButton = true;
        drag_.fromOutput = false;
        drag_.sourceKind = (target.kind == UiSlotTargetKind::Inventory || target.kind == UiSlotTargetKind::Hotbar) ? DragSourceKind::Inventory : DragSourceKind::Crafting;
        drag_.sourceIndex = target.index;
        drag_.stack = source->split(half);
        if (drag_.sourceKind == DragSourceKind::Inventory) {
            inventory_.markChanged();
        }
        drag_.rightVisitedTargets.insert(targetKey(target));
        return;
    }
    placeOneFromDrag(target);
}

void Application::placeOneFromDrag(const UiSlotTarget& target)
{
    if (!drag_.active || drag_.stack.isEmpty() || drag_.fromOutput || !canDropHeldStackOn(target)) {
        return;
    }
    const int key = targetKey(target);
    if (!drag_.rightVisitedTargets.insert(key).second) {
        return;
    }
    ItemStack* destination = stackForTarget(target);
    if (destination == nullptr) {
        return;
    }
    const bool destinationIsInventory = target.kind == UiSlotTargetKind::Inventory || target.kind == UiSlotTargetKind::Hotbar;
    const ItemStack beforeDestination = *destination;
    if (destination->isEmpty()) {
        *destination = drag_.stack.split(1);
    } else if (destination->canMergeWith(drag_.stack) && destination->remainingCapacity() > 0) {
        ItemStack one = drag_.stack.split(1);
        destination->addFrom(one);
        if (!one.isEmpty()) {
            drag_.stack.addFrom(one);
        }
    }
    if (destinationIsInventory && !itemStackValueEqual(beforeDestination, *destination)) {
        inventory_.markChanged();
    }
    if (drag_.stack.isEmpty()) {
        clearDrag();
    }
}

bool Application::craftOutputIntoTarget(const UiSlotTarget& target)
{
    if (!drag_.active || !drag_.fromOutput || (target.kind != UiSlotTargetKind::Inventory && target.kind != UiSlotTargetKind::Hotbar)) {
        return false;
    }
    CraftingGrid& grid = drag_.outputFromTable ? tableCrafting_ : playerCrafting_;
    const std::optional<ItemStack> output = recipes_.outputFor(grid);
    if (!output || output->id != drag_.stack.id || output->count != drag_.stack.count) {
        return false;
    }
    ItemStack& destination = inventory_.slot(target.index);
    if (recipes_.craftInto(grid, destination)) {
        inventory_.markChanged();
        return true;
    }
    return false;
}
void Application::handleUiMouse(bool leftPressed, bool rightPressed, bool leftEdge, bool rightEdge, bool leftReleased, bool rightReleased)
{
    double mx = 0.0;
    double my = 0.0;
    glfwGetCursorPos(window_, &mx, &my);
    const UiSlotTarget target = uiSlotTargetAt(mx, my);
    if (leftEdge) {
        if (drag_.active && !drag_.rightButton) {
            finishLeftDrag(target);
        } else if (!drag_.active) {
            beginLeftDrag(target);
        }
    }
    if (rightEdge) {
        beginRightDrag(target);
    }
    if (rightPressed && drag_.active && drag_.rightButton) {
        placeOneFromDrag(target);
    }
    if (leftReleased && drag_.active && !drag_.rightButton) {
        finishLeftDrag(target);
    }
    if (rightReleased && drag_.active && drag_.rightButton) {
        drag_.rightButton = false;
        drag_.rightVisitedTargets.clear();
    }
    (void)leftPressed;
}

void Application::closeCraftingGrid(CraftingGrid& grid)
{
    for (int y = 0; y < grid.height(); ++y) {
        for (int x = 0; x < grid.width(); ++x) {
            ItemStack& stack = grid.slot(x, y);
            if (stack.isEmpty()) {
                continue;
            }
            ItemStack leftover = inventory_.addStack(stack);
            if (!leftover.isEmpty()) {
                (void)itemEntities_.spawn(leftover, player_.position() + camera_.forward());
            }
            stack = ItemStack::empty();
        }
    }
}

void Application::closeOpenInventory()
{
    if (drag_.active) {
        if (!drag_.fromOutput) {
            ItemStack leftover = inventory_.addStack(drag_.stack);
            if (!leftover.isEmpty()) {
                (void)itemEntities_.spawn(leftover, player_.position() + camera_.forward());
            }
        }
        clearDrag();
    }
    closeCraftingGrid(playerCrafting_);
    closeCraftingGrid(tableCrafting_);
    ItemStack leftover = inventory_.closeCursorIntoInventory();
    if (!leftover.isEmpty()) {
        (void)itemEntities_.spawn(leftover, player_.position() + camera_.forward());
    }
    inventoryOpen_ = false;
    tableOpen_ = false;
}
void Application::setCursorCaptured(bool captured)
{
    if (window_ == nullptr) {
        return;
    }
    cursorCaptured_ = captured;
    firstMouse_ = true;
    glfwSetInputMode(window_, GLFW_CURSOR, captured ? GLFW_CURSOR_DISABLED : GLFW_CURSOR_NORMAL);
}

} // namespace voxel

