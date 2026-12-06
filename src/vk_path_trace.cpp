#include "vk_path_trace.hpp"

#define VK_USE_PLATFORM_WIN32_KHR
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
// volk loads vulkan-1.dll at run time, so a machine without Vulkan still
// starts and simply keeps the OpenGL tracer. Its loader is compiled here,
// with the Win32 platform on, for the memory-sharing entry points.
#define VOLK_IMPLEMENTATION
#include <volk.h>

#include <algorithm>
#include <bit>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <functional>
#include <future>
#include <iterator>
#include <limits>
#include <stdexcept>
#include <vector>

// SPIR-V of src/shaders/path_trace_rq.comp, made by glslangValidator at
// build time: const uint32_t kPathTraceRq[].
#include "path_trace_rq.spv.h"

namespace formwright_gpu {
namespace {

// Vulkan's two longest structure-type names, short enough to fit a line.
constexpr auto kAccelFeaturesType =
    VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_FEATURES_KHR;
constexpr auto kAccelPropertiesType =
    VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_PROPERTIES_KHR;

constexpr auto kAccelInput =
    VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR;
constexpr auto kAccelBuildType =
    VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR;
constexpr auto kTriangleDataType =
    VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_TRIANGLES_DATA_KHR;
constexpr auto kInstanceDataType =
    VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_INSTANCES_DATA_KHR;

void check(VkResult result, const char *what) {
    if (result != VK_SUCCESS)
        throw std::runtime_error(std::string("Vulkan: ") + what + " failed (" +
                                 std::to_string(static_cast<int>(result)) +
                                 ")");
}

constexpr std::array<const char *, 4> kDeviceExtensions{
    VK_KHR_ACCELERATION_STRUCTURE_EXTENSION_NAME,
    VK_KHR_RAY_QUERY_EXTENSION_NAME,
    VK_KHR_DEFERRED_HOST_OPERATIONS_EXTENSION_NAME,
    VK_KHR_EXTERNAL_MEMORY_WIN32_EXTENSION_NAME};

// Memory is shared with GL by KMT handle: NVIDIA's GL answers an NT
// handle's import with GL_OUT_OF_MEMORY.
constexpr auto kHandleType =
    VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32_KMT_BIT;
constexpr GLenum kGlHandleType = GL_HANDLE_TYPE_OPAQUE_WIN32_KMT_EXT;

// Table bindings 1..9 in path_trace_rq.comp, in GpuScenePack's order.
constexpr std::size_t kTables = 9;
constexpr std::uint32_t kImageBinding = 10;
// The texel table is a storage buffer (see path_trace_rq.comp).
constexpr std::uint32_t kTexelsTable = 4;
constexpr std::uint32_t kParamsBinding = 13;
// The pass images, 14..20 (o_aov0..6 in path_trace_rq.comp).
constexpr std::uint32_t kAovBinding = 14;
constexpr std::uint32_t kAovImages = kFilmImages - kFilmBaseImages;

struct Buffer {
    VkBuffer buffer{};
    VkDeviceMemory memory{};
    VkDeviceSize size{};
    VkDeviceAddress address{};
};

struct Image {
    VkImage image{};
    VkImageView view{};
    VkDeviceMemory memory{};
    GLuint gl_memory{};
    GLuint texture{};
};

} // namespace

struct VkTracer::State {
    VkInstance instance{};
    VkPhysicalDevice physical{};
    VkDevice device{};
    std::uint32_t family{};
    VkQueue queue{};
    VkCommandPool pool{};
    VkCommandBuffer commands{};
    VkFence fence{};
    struct Slot {
        VkCommandBuffer commands{};
        VkFence fence{};
        VkSemaphore gl_ready{}, vk_done{};
        GLuint gl_ready_name{}, vk_done_name{};
        std::uint32_t samples{};
        std::uint64_t epoch{};
        bool timed{};
    };
    std::array<Slot, 2> slots{};
    std::size_t next_slot{};
    VkQueryPool timestamps{};
    std::uint32_t timestamp_bits{};
    float timestamp_period{};
    VkDeviceSize params_stride{sizeof(VkTraceParams)};
    double sample_ms{};
    std::uint64_t timing_epoch{};
    bool async_interop{};
    void init_interop();
    void release_interop();
    void collect_timing(std::size_t index, bool wait);
    void shared_barrier(VkCommandBuffer cb, bool acquire,
                        bool sampling_buffer);
    void submit_shared(
        const std::function<void(VkCommandBuffer, std::uint32_t)> &record,
        const VkTraceParams *parameters = nullptr);
    VkPhysicalDeviceMemoryProperties memory{};
    VkDeviceSize scratch_alignment{256};
    std::uint32_t max_texel_elements{};
    std::uint32_t max_storage_range{};
    std::string name;

    VkDescriptorSetLayout set_layout{};
    VkPipelineLayout pipeline_layout{};
    VkPipeline pipeline{};
    std::future<void> pipeline_build;
    double pipeline_seconds = -1.0;
    void build_pipeline();
    VkDescriptorPool descriptor_pool{};
    VkDescriptorSet set{};

    std::array<Buffer, kTables> tables{};
    std::array<UploadSnapshot, kTables> table_snapshots;
    UploadSnapshot geometry_snapshot, paint_snapshot;
    TraceUploadStats upload_stats;
    std::array<VkBufferView, kTables> views{};
    Buffer vertices, blas_buffer, tlas_buffer, instances;
    VkAccelerationStructureKHR blas{}, tlas{};
    Buffer params;
    Buffer sampling;
    GLuint sampling_gl_memory{}, sampling_gl_buffer{};
    void release_sampling();
    // Meshes' voxel paint (GpuScenePack::paint), binding 22.
    Buffer paint;
    void *params_map{};
    std::array<Image, kFilmImages> images{};
    std::uint32_t width{}, height{};

    ~State();
    std::uint32_t memory_type(std::uint32_t bits,
                              VkMemoryPropertyFlags flags) const;
    Buffer make_buffer(VkDeviceSize size, VkBufferUsageFlags usage,
                       VkMemoryPropertyFlags flags);
    void destroy(Buffer &b);
    void destroy(Image &image);
    void run(const std::function<void(VkCommandBuffer)> &record);
    Buffer device_buffer(const void *data, VkDeviceSize size,
                         VkBufferUsageFlags usage);
    void release_scene();
    void release_acceleration();
    void release_images();
};

std::uint32_t VkTracer::State::memory_type(std::uint32_t bits,
                                           VkMemoryPropertyFlags flags) const {
    for (std::uint32_t i = 0; i < memory.memoryTypeCount; ++i)
        if ((bits & (1U << i)) != 0 &&
            (memory.memoryTypes[i].propertyFlags & flags) == flags)
            return i;
    throw std::runtime_error("Vulkan: no suitable memory type");
}

Buffer VkTracer::State::make_buffer(VkDeviceSize size,
                                    VkBufferUsageFlags usage,
                                    VkMemoryPropertyFlags flags) {
    Buffer b;
    b.size = std::max<VkDeviceSize>(size, 16);
    VkBufferCreateInfo info{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    info.size = b.size;
    info.usage = usage;
    info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    check(vkCreateBuffer(device, &info, nullptr, &b.buffer), "buffer");
    VkMemoryRequirements needs{};
    vkGetBufferMemoryRequirements(device, b.buffer, &needs);
    VkMemoryAllocateFlagsInfo address_flags{
        VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO};
    address_flags.flags = VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT;
    VkMemoryAllocateInfo alloc{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    const bool addressed =
        (usage & VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT) != 0;
    alloc.pNext = addressed ? &address_flags : nullptr;
    alloc.allocationSize = needs.size;
    alloc.memoryTypeIndex = memory_type(needs.memoryTypeBits, flags);
    if (vkAllocateMemory(device, &alloc, nullptr, &b.memory) != VK_SUCCESS) {
        vkDestroyBuffer(device, b.buffer, nullptr);
        throw std::runtime_error("Vulkan: out of GPU memory");
    }
    check(vkBindBufferMemory(device, b.buffer, b.memory, 0), "bind buffer");
    if (addressed) {
        VkBufferDeviceAddressInfo where{
            VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO};
        where.buffer = b.buffer;
        b.address = vkGetBufferDeviceAddress(device, &where);
    }
    return b;
}

void VkTracer::State::destroy(Buffer &b) {
    if (b.buffer != VK_NULL_HANDLE)
        vkDestroyBuffer(device, b.buffer, nullptr);
    if (b.memory != VK_NULL_HANDLE)
        vkFreeMemory(device, b.memory, nullptr);
    b = {};
}

void VkTracer::State::destroy(Image &image) {
    // GL lets go of the memory before Vulkan frees it.
    if (image.texture != 0)
        glDeleteTextures(1, &image.texture);
    if (image.gl_memory != 0)
        glDeleteMemoryObjectsEXT(1, &image.gl_memory);
    if (image.view != VK_NULL_HANDLE)
        vkDestroyImageView(device, image.view, nullptr);
    if (image.image != VK_NULL_HANDLE)
        vkDestroyImage(device, image.image, nullptr);
    if (image.memory != VK_NULL_HANDLE)
        vkFreeMemory(device, image.memory, nullptr);
    image = {};
}

void VkTracer::State::init_interop() {
    const auto semaphore = [&](VkSemaphore &vk, GLuint &gl) {
        VkExportSemaphoreCreateInfo exported{
            VK_STRUCTURE_TYPE_EXPORT_SEMAPHORE_CREATE_INFO};
        exported.handleTypes =
            VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_OPAQUE_WIN32_BIT;
        VkSemaphoreCreateInfo info{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
        info.pNext = &exported;
        check(vkCreateSemaphore(device, &info, nullptr, &vk),
              "interop semaphore");
        VkSemaphoreGetWin32HandleInfoKHR handle_info{
            VK_STRUCTURE_TYPE_SEMAPHORE_GET_WIN32_HANDLE_INFO_KHR};
        handle_info.semaphore = vk;
        handle_info.handleType =
            VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_OPAQUE_WIN32_BIT;
        HANDLE handle{};
        check(vkGetSemaphoreWin32HandleKHR(device, &handle_info, &handle),
              "export semaphore");
        glGenSemaphoresEXT(1, &gl);
        glImportSemaphoreWin32HandleEXT(gl, GL_HANDLE_TYPE_OPAQUE_WIN32_EXT,
                                        handle);
        // NT semaphore handles stay caller-owned after GL import.
        CloseHandle(handle);
        if (glGetError() != GL_NO_ERROR)
            throw std::runtime_error(
                "OpenGL could not import a Vulkan semaphore");
    };
    for (auto &slot : slots) {
        VkCommandBufferAllocateInfo commands_info{
            VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
        commands_info.commandPool = pool;
        commands_info.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        commands_info.commandBufferCount = 1;
        check(vkAllocateCommandBuffers(device, &commands_info, &slot.commands),
              "trace slot commands");
        VkFenceCreateInfo info{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
        info.flags = VK_FENCE_CREATE_SIGNALED_BIT;
        check(vkCreateFence(device, &info, nullptr, &slot.fence),
              "trace slot fence");
        semaphore(slot.gl_ready, slot.gl_ready_name);
        semaphore(slot.vk_done, slot.vk_done_name);
    }
    VkQueryPoolCreateInfo queries{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
    queries.queryType = VK_QUERY_TYPE_TIMESTAMP;
    queries.queryCount = static_cast<std::uint32_t>(slots.size() * 2);
    check(vkCreateQueryPool(device, &queries, nullptr, &timestamps),
          "trace timestamps");
}

void VkTracer::State::release_interop() {
    for (auto &slot : slots) {
        if (slot.gl_ready_name)
            glDeleteSemaphoresEXT(1, &slot.gl_ready_name);
        if (slot.vk_done_name)
            glDeleteSemaphoresEXT(1, &slot.vk_done_name);
        if (slot.gl_ready)
            vkDestroySemaphore(device, slot.gl_ready, nullptr);
        if (slot.vk_done)
            vkDestroySemaphore(device, slot.vk_done, nullptr);
        if (slot.fence)
            vkDestroyFence(device, slot.fence, nullptr);
        slot = {};
    }
    if (timestamps)
        vkDestroyQueryPool(device, timestamps, nullptr);
    timestamps = VK_NULL_HANDLE;
}

void VkTracer::State::collect_timing(std::size_t index, bool wait) {
    auto &slot = slots[index];
    if (!slot.samples || slot.timed || slot.epoch != timing_epoch)
        return;
    if (wait)
        check(vkWaitForFences(device, 1, &slot.fence, VK_TRUE, UINT64_MAX),
              "wait for trace timing");
    else if (vkGetFenceStatus(device, slot.fence) != VK_SUCCESS)
        return;
    std::uint64_t ticks[2]{};
    const auto result = vkGetQueryPoolResults(
        device, timestamps, static_cast<std::uint32_t>(index * 2), 2,
        sizeof(ticks), ticks, sizeof(std::uint64_t), VK_QUERY_RESULT_64_BIT);
    check(result, "trace timestamp results");
    const auto mask = timestamp_bits >= 64
                          ? ~std::uint64_t{0}
                          : (std::uint64_t{1} << timestamp_bits) - 1;
    const auto elapsed = (ticks[1] - ticks[0]) & mask;
    sample_ms =
        static_cast<double>(elapsed) * timestamp_period / (1e6 * slot.samples);
    slot.timed = true;
}

void VkTracer::State::shared_barrier(VkCommandBuffer cb, bool acquire,
                                     bool sampling_buffer) {
    if (!async_interop) {
        VkMemoryBarrier memory_barrier{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
        memory_barrier.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT;
        memory_barrier.dstAccessMask =
            VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
        vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                             VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 1,
                             &memory_barrier, 0, nullptr, 0, nullptr);
        return;
    }
    std::array<VkImageMemoryBarrier, kFilmImages> barriers{};
    std::uint32_t count{};
    for (const auto &image : images) {
        if (!image.image)
            continue;
        auto &barrier = barriers[count++];
        barrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
        barrier.srcAccessMask =
            acquire ? 0
                    : VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
        barrier.dstAccessMask =
            acquire ? VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT
                    : 0;
        barrier.oldLayout = barrier.newLayout = VK_IMAGE_LAYOUT_GENERAL;
        barrier.srcQueueFamilyIndex =
            acquire ? VK_QUEUE_FAMILY_EXTERNAL : family;
        barrier.dstQueueFamilyIndex =
            acquire ? family : VK_QUEUE_FAMILY_EXTERNAL;
        barrier.image = image.image;
        barrier.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    }
    VkBufferMemoryBarrier buffer_barrier{
        VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER};
    buffer_barrier.srcAccessMask = acquire ? 0 : VK_ACCESS_SHADER_READ_BIT;
    buffer_barrier.dstAccessMask = acquire ? VK_ACCESS_SHADER_READ_BIT : 0;
    buffer_barrier.srcQueueFamilyIndex =
        acquire ? VK_QUEUE_FAMILY_EXTERNAL : family;
    buffer_barrier.dstQueueFamilyIndex =
        acquire ? family : VK_QUEUE_FAMILY_EXTERNAL;
    buffer_barrier.buffer = sampling.buffer;
    buffer_barrier.size = VK_WHOLE_SIZE;
    // Scene uploads and AS builds also write private Vulkan buffers. Their
    // writes need visibility in addition to external image/mask ownership.
    VkMemoryBarrier uploads{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    uploads.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT;
    uploads.dstAccessMask =
        VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
    vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                         acquire ? VK_PIPELINE_STAGE_ALL_COMMANDS_BIT
                                 : VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,
                         0, acquire ? 1U : 0U, acquire ? &uploads : nullptr,
                         sampling_buffer ? 1U : 0U,
                         sampling_buffer ? &buffer_barrier : nullptr, count,
                         barriers.data());
}

void VkTracer::State::submit_shared(
    const std::function<void(VkCommandBuffer, std::uint32_t)> &record,
    const VkTraceParams *parameters) {
    if (!async_interop) {
        glFinish();
        if (parameters)
            std::memcpy(params_map, parameters, sizeof(*parameters));
        run([&](VkCommandBuffer cb) {
            shared_barrier(cb, true, false);
            record(cb, 0);
            shared_barrier(cb, false, false);
        });
        return;
    }
    auto &slot = slots[next_slot];
    check(vkWaitForFences(device, 1, &slot.fence, VK_TRUE, UINT64_MAX),
          "reuse trace slot");
    collect_timing(next_slot, false);
    const auto offset = static_cast<std::uint32_t>(params_stride * next_slot);
    if (parameters)
        std::memcpy(static_cast<std::byte *>(params_map) + offset, parameters,
                    sizeof(*parameters));
    slot.samples = parameters ? std::max(parameters->batch, 1U) : 0;
    slot.epoch = timing_epoch;
    slot.timed = false;
    check(vkResetCommandBuffer(slot.commands, 0), "reset trace commands");
    VkCommandBufferBeginInfo begin{
        VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    check(vkBeginCommandBuffer(slot.commands, &begin), "begin trace commands");
    const auto query = static_cast<std::uint32_t>(next_slot * 2);
    vkCmdResetQueryPool(slot.commands, timestamps, query, 2);
    vkCmdWriteTimestamp(slot.commands, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                        timestamps, query);
    const bool shared_sampling = parameters && sampling_gl_buffer != 0;
    shared_barrier(slot.commands, true, shared_sampling);
    record(slot.commands, offset);
    shared_barrier(slot.commands, false, shared_sampling);
    vkCmdWriteTimestamp(slot.commands, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,
                        timestamps, query + 1);
    check(vkEndCommandBuffer(slot.commands), "end trace commands");
    std::array<GLuint, kFilmImages> textures{};
    std::array<GLenum, kFilmImages> layouts{};
    GLuint count{};
    for (const auto &image : images) {
        if (!image.image)
            continue;
        textures[count] = image.texture;
        layouts[count++] = GL_LAYOUT_GENERAL_EXT;
    }
    const GLuint buffers = shared_sampling ? 1U : 0U;
    glSignalSemaphoreEXT(slot.gl_ready_name, buffers, &sampling_gl_buffer,
                         count, textures.data(), layouts.data());
    if (glGetError() != GL_NO_ERROR)
        throw std::runtime_error("GL/Vulkan semaphore signal failed");
    // SignalSemaphoreEXT flushes GL before Vulkan waits on the signal.
    const VkPipelineStageFlags stage = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
    VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    submit.waitSemaphoreCount = 1;
    submit.pWaitSemaphores = &slot.gl_ready;
    submit.pWaitDstStageMask = &stage;
    submit.commandBufferCount = 1;
    submit.pCommandBuffers = &slot.commands;
    submit.signalSemaphoreCount = 1;
    submit.pSignalSemaphores = &slot.vk_done;
    check(vkResetFences(device, 1, &slot.fence), "reset trace fence");
    check(vkQueueSubmit(queue, 1, &submit, slot.fence), "submit trace");
    glWaitSemaphoreEXT(slot.vk_done_name, buffers, &sampling_gl_buffer, count,
                       textures.data(), layouts.data());
    glFlush();
    if (glGetError() != GL_NO_ERROR)
        throw std::runtime_error("GL/Vulkan semaphore wait failed");
    next_slot = (next_slot + 1) % slots.size();
}

// Records, submits and waits: every use here is either a one-off upload or
// a pass the caller waits for anyway.
void VkTracer::State::run(const std::function<void(VkCommandBuffer)> &record) {
    check(vkResetCommandBuffer(commands, 0), "reset commands");
    VkCommandBufferBeginInfo begin{
        VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    check(vkBeginCommandBuffer(commands, &begin), "begin commands");
    record(commands);
    check(vkEndCommandBuffer(commands), "end commands");
    VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    submit.commandBufferCount = 1;
    submit.pCommandBuffers = &commands;
    check(vkResetFences(device, 1, &fence), "reset fence");
    check(vkQueueSubmit(queue, 1, &submit, fence), "submit");
    check(vkWaitForFences(device, 1, &fence, VK_TRUE, UINT64_MAX),
          "wait for the GPU");
}

// A device-local buffer holding `data`, copied through a staging buffer
// in pieces so the staging memory stays small.
Buffer VkTracer::State::device_buffer(const void *data, VkDeviceSize size,
                                      VkBufferUsageFlags usage) {
    Buffer target = make_buffer(size, usage | VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                                VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    if (size == 0 || data == nullptr)
        return target;
    constexpr VkDeviceSize kPiece = 64ULL << 20U;
    Buffer staging =
        make_buffer(std::min(size, kPiece), VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                    VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                        VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    void *mapped = nullptr;
    check(vkMapMemory(device, staging.memory, 0, VK_WHOLE_SIZE, 0, &mapped),
          "map staging");
    const auto *bytes = static_cast<const std::uint8_t *>(data);
    for (VkDeviceSize at = 0; at < size; at += kPiece) {
        const VkDeviceSize n = std::min(kPiece, size - at);
        std::memcpy(mapped, bytes + at, static_cast<std::size_t>(n));
        run([&](VkCommandBuffer cb) {
            VkBufferCopy copy{0, at, n};
            vkCmdCopyBuffer(cb, staging.buffer, target.buffer, 1, &copy);
        });
    }
    vkUnmapMemory(device, staging.memory);
    destroy(staging);
    return target;
}

void VkTracer::State::release_acceleration() {
    if (tlas != VK_NULL_HANDLE)
        vkDestroyAccelerationStructureKHR(device, tlas, nullptr);
    if (blas != VK_NULL_HANDLE)
        vkDestroyAccelerationStructureKHR(device, blas, nullptr);
    tlas = blas = VK_NULL_HANDLE;
    destroy(vertices);
    destroy(blas_buffer);
    destroy(tlas_buffer);
    destroy(instances);
    geometry_snapshot.forget();
}

void VkTracer::State::release_scene() {
    release_acceleration();
    for (auto &view : views) {
        if (view != VK_NULL_HANDLE)
            vkDestroyBufferView(device, view, nullptr);
        view = VK_NULL_HANDLE;
    }
    for (auto &table : tables)
        destroy(table);
    destroy(paint);
    for (auto &snapshot : table_snapshots)
        snapshot.forget();
    paint_snapshot.forget();
}

void VkTracer::State::release_images() {
    for (auto &image : images)
        destroy(image);
    width = height = 0;
}

VkTracer::State::~State() {
    if (pipeline_build.valid())
        pipeline_build.wait();
    if (device != VK_NULL_HANDLE) {
        glFinish();
        vkDeviceWaitIdle(device);
        release_interop();
        release_images();
        release_scene();
        destroy(params);
        release_sampling();
        if (pipeline != VK_NULL_HANDLE)
            vkDestroyPipeline(device, pipeline, nullptr);
        if (pipeline_layout != VK_NULL_HANDLE)
            vkDestroyPipelineLayout(device, pipeline_layout, nullptr);
        if (descriptor_pool != VK_NULL_HANDLE)
            vkDestroyDescriptorPool(device, descriptor_pool, nullptr);
        if (set_layout != VK_NULL_HANDLE)
            vkDestroyDescriptorSetLayout(device, set_layout, nullptr);
        if (fence != VK_NULL_HANDLE)
            vkDestroyFence(device, fence, nullptr);
        if (pool != VK_NULL_HANDLE)
            vkDestroyCommandPool(device, pool, nullptr);
        vkDestroyDevice(device, nullptr);
    }
    if (instance != VK_NULL_HANDLE)
        vkDestroyInstance(instance, nullptr);
}

VkTracer::VkTracer() : s_(std::make_unique<State>()) {}
VkTracer::~VkTracer() = default;

const std::string &VkTracer::device_name() const { return s_->name; }

std::size_t VkTracer::max_texels() const { return s_->max_storage_range / 4; }

namespace {
std::filesystem::path &pipeline_cache_path() {
    static std::filesystem::path path;
    return path;
}
} // namespace

void VkTracer::set_pipeline_cache(std::filesystem::path path) {
    pipeline_cache_path() = std::move(path);
}

double VkTracer::pipeline_seconds() const { return s_->pipeline_seconds; }

void VkTracer::State::build_pipeline() {
    const auto start = std::chrono::steady_clock::now();
    // The last session's compiled pipeline, if any. The driver checks the
    // data's header against itself and ignores data from another driver or
    // GPU, so a stale file only costs the compile it would have cost anyway.
    const auto cache_path = pipeline_cache_path();
    std::vector<char> cached;
    if (!cache_path.empty()) {
        std::ifstream in(cache_path, std::ios::binary);
        cached.assign(std::istreambuf_iterator<char>(in),
                      std::istreambuf_iterator<char>());
    }
    VkPipelineCacheCreateInfo cache_info{
        VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO};
    cache_info.initialDataSize = cached.size();
    cache_info.pInitialData = cached.empty() ? nullptr : cached.data();
    VkPipelineCache cache{};
    if (vkCreatePipelineCache(device, &cache_info, nullptr, &cache) !=
        VK_SUCCESS) {
        cache_info.initialDataSize = 0;
        cache_info.pInitialData = nullptr;
        if (vkCreatePipelineCache(device, &cache_info, nullptr, &cache) !=
            VK_SUCCESS)
            cache = VK_NULL_HANDLE;
    }
    VkShaderModuleCreateInfo module_info{
        VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
    module_info.codeSize = sizeof(kPathTraceRq);
    module_info.pCode = kPathTraceRq;
    VkShaderModule module{};
    check(vkCreateShaderModule(device, &module_info, nullptr, &module),
          "shader module");
    VkComputePipelineCreateInfo pipeline_info{
        VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
    pipeline_info.stage.sType =
        VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    pipeline_info.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
    pipeline_info.stage.module = module;
    pipeline_info.stage.pName = "main";
    pipeline_info.layout = pipeline_layout;
    const VkResult made = vkCreateComputePipelines(
        device, cache, 1, &pipeline_info, nullptr, &pipeline);
    vkDestroyShaderModule(device, module, nullptr);
    if (cache != VK_NULL_HANDLE) {
        if (made == VK_SUCCESS && !cache_path.empty()) {
            std::size_t size = 0;
            if (vkGetPipelineCacheData(device, cache, &size, nullptr) ==
                    VK_SUCCESS &&
                size > 0) {
                std::vector<char> data(size);
                if (vkGetPipelineCacheData(device, cache, &size,
                                           data.data()) == VK_SUCCESS) {
                    std::error_code ignored;
                    std::filesystem::create_directories(
                        cache_path.parent_path(), ignored);
                    const auto temp =
                        std::filesystem::path(cache_path).concat(".tmp");
                    {
                        std::ofstream out(temp, std::ios::binary);
                        out.write(data.data(),
                                  static_cast<std::streamsize>(size));
                    }
                    std::filesystem::rename(temp, cache_path, ignored);
                }
            }
        }
        vkDestroyPipelineCache(device, cache, nullptr);
    }
    check(made, "compute pipeline");
    pipeline_seconds =
        std::chrono::duration<double>(std::chrono::steady_clock::now() - start)
            .count();
}

bool VkTracer::building() const {
    return s_->pipeline_build.valid() &&
           s_->pipeline_build.wait_for(std::chrono::seconds(0)) !=
               std::future_status::ready;
}

bool VkTracer::ready(std::string &error) {
    if (s_->pipeline_build.valid()) {
        if (s_->pipeline_build.wait_for(std::chrono::seconds(0)) !=
            std::future_status::ready)
            return false;
        try {
            s_->pipeline_build.get();
        } catch (const std::exception &e) {
            error = e.what();
            return false;
        }
    }
    return s_->pipeline != VK_NULL_HANDLE;
}

namespace {

bool has_extension(VkPhysicalDevice physical, const char *name) {
    std::uint32_t count{};
    vkEnumerateDeviceExtensionProperties(physical, nullptr, &count, nullptr);
    std::vector<VkExtensionProperties> available(count);
    vkEnumerateDeviceExtensionProperties(physical, nullptr, &count,
                                         available.data());
    return std::any_of(
        available.begin(), available.end(), [&](const auto &extension) {
            return std::strcmp(extension.extensionName, name) == 0;
        });
}

bool has_extensions(VkPhysicalDevice physical) {
    std::uint32_t count = 0;
    vkEnumerateDeviceExtensionProperties(physical, nullptr, &count, nullptr);
    std::vector<VkExtensionProperties> available(count);
    vkEnumerateDeviceExtensionProperties(physical, nullptr, &count,
                                         available.data());
    for (const char *wanted : kDeviceExtensions) {
        const bool found =
            std::any_of(available.begin(), available.end(),
                        [&](const VkExtensionProperties &e) {
                            return std::strcmp(e.extensionName, wanted) == 0;
                        });
        if (!found)
            return false;
    }
    return true;
}

} // namespace

// NOLINTNEXTLINE(readability-function-size)
std::unique_ptr<VkTracer> VkTracer::create(std::string &error,
                                           bool asynchronous) {
    try {
        if (!GLEW_EXT_memory_object || !GLEW_EXT_memory_object_win32)
            throw std::runtime_error(
                "this OpenGL driver cannot share memory with Vulkan");
        if (volkInitialize() != VK_SUCCESS)
            throw std::runtime_error("no Vulkan driver");
        // The GPU the GL context runs on; Vulkan must trace on the same one
        // for the images to be shared.
        std::array<GLubyte, GL_UUID_SIZE_EXT> gl_uuid{};
        glGetUnsignedBytei_vEXT(GL_DEVICE_UUID_EXT, 0, gl_uuid.data());

        std::unique_ptr<VkTracer> tracer(new VkTracer());
        auto &s = *tracer->s_;
        VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
        app.pApplicationName = "Formwright";
        app.apiVersion = VK_API_VERSION_1_2;
        VkInstanceCreateInfo instance_info{
            VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
        instance_info.pApplicationInfo = &app;
        check(vkCreateInstance(&instance_info, nullptr, &s.instance),
              "create instance");
        volkLoadInstance(s.instance);

        std::uint32_t count = 0;
        vkEnumeratePhysicalDevices(s.instance, &count, nullptr);
        std::vector<VkPhysicalDevice> physicals(count);
        vkEnumeratePhysicalDevices(s.instance, &count, physicals.data());
        bool gpu_found = false;
        for (const auto physical : physicals) {
            VkPhysicalDeviceIDProperties ids{
                VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES};
            VkPhysicalDeviceProperties2 props{
                VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2};
            props.pNext = &ids;
            vkGetPhysicalDeviceProperties2(physical, &props);
            if (std::memcmp(ids.deviceUUID, gl_uuid.data(), VK_UUID_SIZE) != 0)
                continue;
            gpu_found = true;
            s.name = props.properties.deviceName;
            if (props.properties.apiVersion < VK_API_VERSION_1_2 ||
                !has_extensions(physical))
                continue;
            s.physical = physical;
            s.max_texel_elements =
                props.properties.limits.maxTexelBufferElements;
            s.max_storage_range =
                props.properties.limits.maxStorageBufferRange;
        }
        if (!gpu_found)
            throw std::runtime_error("Vulkan does not see the OpenGL GPU");
        if (s.physical == VK_NULL_HANDLE)
            throw std::runtime_error(s.name + " has no ray-tracing hardware");

        VkPhysicalDeviceRayQueryFeaturesKHR ray_query{
            VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_QUERY_FEATURES_KHR};
        VkPhysicalDeviceAccelerationStructureFeaturesKHR accel{
            kAccelFeaturesType};
        accel.pNext = &ray_query;
        VkPhysicalDeviceBufferDeviceAddressFeatures address{
            VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_BUFFER_DEVICE_ADDRESS_FEATURES};
        address.pNext = &accel;
        VkPhysicalDeviceFeatures2 features{
            VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
        features.pNext = &address;
        vkGetPhysicalDeviceFeatures2(s.physical, &features);
        if (!ray_query.rayQuery || !accel.accelerationStructure ||
            !address.bufferDeviceAddress)
            throw std::runtime_error(s.name + " has no ray-tracing hardware");
        // Only what the tracer uses is switched on.
        ray_query = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_QUERY_FEATURES_KHR};
        ray_query.rayQuery = VK_TRUE;
        accel = {kAccelFeaturesType};
        accel.accelerationStructure = VK_TRUE;
        accel.pNext = &ray_query;
        address = {
            VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_BUFFER_DEVICE_ADDRESS_FEATURES};
        address.bufferDeviceAddress = VK_TRUE;
        address.pNext = &accel;
        features = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
        features.pNext = &address;

        VkPhysicalDeviceAccelerationStructurePropertiesKHR accel_props{
            kAccelPropertiesType};
        VkPhysicalDeviceProperties2 props{
            VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2};
        props.pNext = &accel_props;
        vkGetPhysicalDeviceProperties2(s.physical, &props);
        s.scratch_alignment = std::max<VkDeviceSize>(
            accel_props.minAccelerationStructureScratchOffsetAlignment, 1);

        vkGetPhysicalDeviceQueueFamilyProperties(s.physical, &count, nullptr);
        std::vector<VkQueueFamilyProperties> families(count);
        vkGetPhysicalDeviceQueueFamilyProperties(s.physical, &count,
                                                 families.data());
        bool family_found = false;
        for (std::uint32_t i = 0; i < count && !family_found; ++i)
            if ((families[i].queueFlags & VK_QUEUE_COMPUTE_BIT) != 0) {
                s.family = i;
                family_found = true;
            }
        if (!family_found)
            throw std::runtime_error("Vulkan: no compute queue");
        s.timestamp_bits = families[s.family].timestampValidBits;
        s.timestamp_period = props.properties.limits.timestampPeriod;
        const auto alignment = std::max<VkDeviceSize>(
            props.properties.limits.minUniformBufferOffsetAlignment, 1);
        s.params_stride =
            (sizeof(VkTraceParams) + alignment - 1) / alignment * alignment;
        s.async_interop =
            GLEW_EXT_semaphore && GLEW_EXT_semaphore_win32 &&
            s.timestamp_bits > 0 &&
            GetEnvironmentVariableA("FORMWRIGHT_TRACE_SYNC", nullptr, 0) == 0 &&
            has_extension(s.physical,
                          VK_KHR_EXTERNAL_SEMAPHORE_WIN32_EXTENSION_NAME);
        if (s.async_interop) {
            VkPhysicalDeviceExternalSemaphoreInfo external{
                VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_SEMAPHORE_INFO};
            external.handleType =
                VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_OPAQUE_WIN32_BIT;
            VkExternalSemaphoreProperties supported{
                VK_STRUCTURE_TYPE_EXTERNAL_SEMAPHORE_PROPERTIES};
            vkGetPhysicalDeviceExternalSemaphoreProperties(
                s.physical, &external, &supported);
            s.async_interop =
                (supported.externalSemaphoreFeatures &
                 VK_EXTERNAL_SEMAPHORE_FEATURE_EXPORTABLE_BIT) != 0;
        }
        std::vector<const char *> extensions(kDeviceExtensions.begin(),
                                             kDeviceExtensions.end());
        if (s.async_interop)
            extensions.push_back(
                VK_KHR_EXTERNAL_SEMAPHORE_WIN32_EXTENSION_NAME);
        const float priority = 1.F;
        VkDeviceQueueCreateInfo queue_info{
            VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
        queue_info.queueFamilyIndex = s.family;
        queue_info.queueCount = 1;
        queue_info.pQueuePriorities = &priority;
        VkDeviceCreateInfo device_info{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
        device_info.pNext = &features;
        device_info.queueCreateInfoCount = 1;
        device_info.pQueueCreateInfos = &queue_info;
        device_info.enabledExtensionCount =
            static_cast<std::uint32_t>(extensions.size());
        device_info.ppEnabledExtensionNames = extensions.data();
        check(vkCreateDevice(s.physical, &device_info, nullptr, &s.device),
              "create device");
        volkLoadDevice(s.device);
        vkGetDeviceQueue(s.device, s.family, 0, &s.queue);
        vkGetPhysicalDeviceMemoryProperties(s.physical, &s.memory);

        VkCommandPoolCreateInfo pool_info{
            VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
        pool_info.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
        pool_info.queueFamilyIndex = s.family;
        check(vkCreateCommandPool(s.device, &pool_info, nullptr, &s.pool),
              "command pool");
        VkCommandBufferAllocateInfo command_info{
            VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
        command_info.commandPool = s.pool;
        command_info.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        command_info.commandBufferCount = 1;
        check(vkAllocateCommandBuffers(s.device, &command_info, &s.commands),
              "command buffer");
        VkFenceCreateInfo fence_info{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
        check(vkCreateFence(s.device, &fence_info, nullptr, &s.fence),
              "fence");

        std::vector<VkDescriptorSetLayoutBinding> bindings;
        const auto bind = [&](std::uint32_t at, VkDescriptorType type) {
            VkDescriptorSetLayoutBinding b{};
            b.binding = at;
            b.descriptorType = type;
            b.descriptorCount = 1;
            b.stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
            bindings.push_back(b);
        };
        bind(0, VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR);
        for (std::uint32_t i = 0; i < kTables; ++i)
            bind(1 + i, i == kTexelsTable
                            ? VK_DESCRIPTOR_TYPE_STORAGE_BUFFER
                            : VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER);
        for (std::uint32_t i = 0; i < 3; ++i)
            bind(kImageBinding + i, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE);
        bind(kParamsBinding, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC);
        bind(21, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER);
        bind(22, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER);
        for (std::uint32_t i = 0; i < kAovImages; ++i)
            bind(kAovBinding + i, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE);
        VkDescriptorSetLayoutCreateInfo layout_info{
            VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
        layout_info.bindingCount = static_cast<std::uint32_t>(bindings.size());
        layout_info.pBindings = bindings.data();
        check(vkCreateDescriptorSetLayout(s.device, &layout_info, nullptr,
                                          &s.set_layout),
              "descriptor layout");
        VkPipelineLayoutCreateInfo pipeline_layout_info{
            VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
        pipeline_layout_info.setLayoutCount = 1;
        pipeline_layout_info.pSetLayouts = &s.set_layout;
        check(vkCreatePipelineLayout(s.device, &pipeline_layout_info, nullptr,
                                     &s.pipeline_layout),
              "pipeline layout");
        const std::array<VkDescriptorPoolSize, 5> sizes{{
            {VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR, 1},
            {VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER, kTables - 1},
            {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 3},
            {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, kFilmImages},
            {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, 1},
        }};
        VkDescriptorPoolCreateInfo pool_sizes{
            VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
        pool_sizes.maxSets = 1;
        pool_sizes.poolSizeCount = static_cast<std::uint32_t>(sizes.size());
        pool_sizes.pPoolSizes = sizes.data();
        check(vkCreateDescriptorPool(s.device, &pool_sizes, nullptr,
                                     &s.descriptor_pool),
              "descriptor pool");
        VkDescriptorSetAllocateInfo set_info{
            VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
        set_info.descriptorPool = s.descriptor_pool;
        set_info.descriptorSetCount = 1;
        set_info.pSetLayouts = &s.set_layout;
        check(vkAllocateDescriptorSets(s.device, &set_info, &s.set),
              "descriptor set");

        s.params = s.make_buffer(s.params_stride * s.slots.size(),
                                 VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT,
                                 VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                                     VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
        check(vkMapMemory(s.device, s.params.memory, 0, VK_WHOLE_SIZE, 0,
                          &s.params_map),
              "map parameters");
        VkDescriptorBufferInfo params_info{s.params.buffer, 0,
                                           sizeof(VkTraceParams)};
        VkWriteDescriptorSet write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
        write.dstSet = s.set;
        write.dstBinding = kParamsBinding;
        write.descriptorCount = 1;
        write.descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC;
        write.pBufferInfo = &params_info;
        vkUpdateDescriptorSets(s.device, 1, &write, 0, nullptr);
        if (s.async_interop) {
            try {
                s.init_interop();
            } catch (const std::exception &) {
                s.release_interop();
                s.async_interop = false;
                while (glGetError() != GL_NO_ERROR) {
                }
            }
        }
        const std::array<std::uint32_t, 1> initial_mask{0};
        tracer->sampling_mask(initial_mask);
        if (asynchronous) {
            auto *state = &s;
            s.pipeline_build = std::async(
                std::launch::async, [state] { state->build_pipeline(); });
        } else
            s.build_pipeline();
        return tracer;
    } catch (const std::exception &e) {
        error = e.what();
        return nullptr;
    }
}

// NOLINTNEXTLINE(readability-function-size)
void VkTracer::upload(const dcc::TraceScene &scene,
                      const dcc::trace::GpuScenePack &pack) {
    (void)scene;
    auto &s = *s_;
    vkDeviceWaitIdle(s.device);
    const bool rebuild = s.tlas == VK_NULL_HANDLE ||
                         !s.geometry_snapshot.matches(
                             pack.triangles.data(),
                             pack.triangles.size() * sizeof(std::uint32_t));
    if (rebuild)
        s.release_acceleration();

    // The tables, as the OpenGL tracer reads them, minus the BVH.
    struct Table {
        const void *data;
        std::size_t bytes;
        VkFormat format;
        std::size_t texel;
    };
    const auto words = [](const std::vector<std::uint32_t> &v) {
        return v.size() * sizeof(std::uint32_t);
    };
    const std::array<Table, kTables> tables{{
        {pack.triangles.data(), words(pack.triangles),
         VK_FORMAT_R32G32B32A32_UINT, 16},
        {pack.shading.data(), words(pack.shading), VK_FORMAT_R32G32B32A32_UINT,
         16},
        {pack.materials.data(), words(pack.materials),
         VK_FORMAT_R32G32B32A32_UINT, 16},
        {pack.texture_table.data(), words(pack.texture_table),
         VK_FORMAT_R32G32B32A32_UINT, 16},
        {pack.texels.data(), pack.texels.size(), VK_FORMAT_R8G8B8A8_UNORM, 4},
        {pack.lights.data(), words(pack.lights), VK_FORMAT_R32G32B32A32_UINT,
         16},
        {pack.environment.data(), words(pack.environment),
         VK_FORMAT_R32G32B32A32_UINT, 16},
        {pack.marginal_cdf.data(), words(pack.marginal_cdf),
         VK_FORMAT_R32_UINT, 4},
        {pack.row_cdf.data(), words(pack.row_cdf), VK_FORMAT_R32_UINT, 4},
    }};
    static const std::array<std::uint32_t, 4> kZero{};
    std::array<VkBufferView, kTables> views{};
    for (std::size_t i = 0; i < kTables; ++i) {
        const auto &t = tables[i];
        // An empty table is one zero texel, as in the OpenGL tracer.
        const void *data = t.bytes == 0 ? kZero.data() : t.data;
        const std::size_t bytes = t.bytes == 0 ? t.texel : t.bytes;
        if (s.table_snapshots[i].matches(data, bytes)) {
            views[i] = s.views[i];
            continue;
        }
        if (s.views[i] != VK_NULL_HANDLE)
            vkDestroyBufferView(s.device, s.views[i], nullptr);
        s.views[i] = VK_NULL_HANDLE;
        s.destroy(s.tables[i]);
        ++s.upload_stats.table_uploads;
        s.table_snapshots[i].remember(data, bytes);
        if (i == kTexelsTable) {
            if (bytes > s.max_storage_range)
                throw std::runtime_error(
                    "textures are larger than this GPU's Vulkan buffer limit");
            s.tables[i] = s.device_buffer(data, bytes,
                                          VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);
            continue;
        }
        if (bytes / t.texel > s.max_texel_elements)
            throw std::runtime_error(
                "scene is larger than this GPU's Vulkan buffer limit");
        s.tables[i] = s.device_buffer(
            data, bytes, VK_BUFFER_USAGE_UNIFORM_TEXEL_BUFFER_BIT);
        VkBufferViewCreateInfo view{VK_STRUCTURE_TYPE_BUFFER_VIEW_CREATE_INFO};
        view.buffer = s.tables[i].buffer;
        view.format = t.format;
        view.range = VK_WHOLE_SIZE;
        check(vkCreateBufferView(s.device, &view, nullptr, &s.views[i]),
              "table view");
        views[i] = s.views[i];
    }
    {
        // The voxel paint: a storage buffer, as its size follows the paint
        // rather than a texel format's limits. One zero word when none.
        static const std::array<std::uint32_t, 1> kNone{};
        const bool any = !pack.paint.empty();
        const std::size_t bytes =
            any ? pack.paint.size() * sizeof(std::uint32_t) : sizeof kNone;
        if (bytes > s.max_storage_range)
            throw std::runtime_error(
                "voxel paint is larger than this GPU's Vulkan buffer limit");
        const void *data = any ? pack.paint.data() : kNone.data();
        if (!s.paint_snapshot.matches(data, bytes)) {
            s.destroy(s.paint);
            s.paint = s.device_buffer(data, bytes,
                                      VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);
            s.paint_snapshot.remember(data, bytes);
            ++s.upload_stats.table_uploads;
        }
        const VkDescriptorBufferInfo info{s.paint.buffer, 0, bytes};
        VkWriteDescriptorSet write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
        write.dstSet = s.set;
        write.dstBinding = 22;
        write.descriptorCount = 1;
        write.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        write.pBufferInfo = &info;
        vkUpdateDescriptorSets(s.device, 1, &write, 0, nullptr);
    }

    if (rebuild) {
        // Triangles as three vertices each, in trace order: the primitive
        // index a query returns is then the shading index.
        const std::size_t count = pack.triangles.size() / 12;
        std::vector<float> positions;
        positions.reserve(std::max<std::size_t>(count, 1) * 9);
        const auto word = [&](std::size_t i) {
            return std::bit_cast<float>(pack.triangles[i]);
        };
        for (std::size_t t = 0; t < count; ++t) {
            const std::size_t at = t * 12;
            const float v0[3]{word(at), word(at + 1), word(at + 2)};
            const float e1[3]{word(at + 4), word(at + 5), word(at + 6)};
            const float e2[3]{word(at + 8), word(at + 9), word(at + 10)};
            positions.insert(positions.end(), {v0[0], v0[1], v0[2]});
            positions.insert(positions.end(),
                             {v0[0] + e1[0], v0[1] + e1[1], v0[2] + e1[2]});
            positions.insert(positions.end(),
                             {v0[0] + e2[0], v0[1] + e2[1], v0[2] + e2[2]});
        }
        // An empty scene still needs a structure to bind; the shader never
        // queries it (triangle_count is 0).
        if (count == 0)
            positions.assign(9, 0.F);
        const auto primitives =
            static_cast<std::uint32_t>(std::max<std::size_t>(count, 1));
        s.vertices = s.device_buffer(
            positions.data(), positions.size() * sizeof(float),
            kAccelInput | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT);
        positions = {};

        const auto build = [&](VkAccelerationStructureTypeKHR type,
                               const VkAccelerationStructureGeometryKHR
                                   &geometry,
                               std::uint32_t primitive_count, Buffer &storage,
                               VkAccelerationStructureKHR &structure) {
            VkAccelerationStructureBuildGeometryInfoKHR info{kAccelBuildType};
            info.type = type;
            info.flags =
                VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_TRACE_BIT_KHR;
            info.mode = VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR;
            info.geometryCount = 1;
            info.pGeometries = &geometry;
            VkAccelerationStructureBuildSizesInfoKHR sizes{
                VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_SIZES_INFO_KHR};
            vkGetAccelerationStructureBuildSizesKHR(
                s.device, VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR,
                &info, &primitive_count, &sizes);
            storage = s.make_buffer(
                sizes.accelerationStructureSize,
                VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_STORAGE_BIT_KHR |
                    VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT,
                VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
            VkAccelerationStructureCreateInfoKHR create{
                VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_CREATE_INFO_KHR};
            create.buffer = storage.buffer;
            create.size = sizes.accelerationStructureSize;
            create.type = type;
            check(vkCreateAccelerationStructureKHR(s.device, &create, nullptr,
                                                   &structure),
                  "acceleration structure");
            Buffer scratch =
                s.make_buffer(sizes.buildScratchSize + s.scratch_alignment,
                              VK_BUFFER_USAGE_STORAGE_BUFFER_BIT |
                                  VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT,
                              VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
            info.dstAccelerationStructure = structure;
            info.scratchData.deviceAddress =
                (scratch.address + s.scratch_alignment - 1) /
                s.scratch_alignment * s.scratch_alignment;
            VkAccelerationStructureBuildRangeInfoKHR range{};
            range.primitiveCount = primitive_count;
            const VkAccelerationStructureBuildRangeInfoKHR *ranges = &range;
            s.run([&](VkCommandBuffer cb) {
                vkCmdBuildAccelerationStructuresKHR(cb, 1, &info, &ranges);
            });
            s.destroy(scratch);
        };

        VkAccelerationStructureGeometryKHR triangles{
            VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR};
        triangles.geometryType = VK_GEOMETRY_TYPE_TRIANGLES_KHR;
        triangles.flags = VK_GEOMETRY_OPAQUE_BIT_KHR;
        auto &tri = triangles.geometry.triangles;
        tri.sType = kTriangleDataType;
        tri.vertexFormat = VK_FORMAT_R32G32B32_SFLOAT;
        tri.vertexData.deviceAddress = s.vertices.address;
        tri.vertexStride = sizeof(float) * 3;
        tri.maxVertex = primitives * 3 - 1;
        tri.indexType = VK_INDEX_TYPE_NONE_KHR;
        build(VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR, triangles,
              primitives, s.blas_buffer, s.blas);
        // The triangles are in world space already: one instance, unmoved.
        s.destroy(s.vertices);

        VkAccelerationStructureDeviceAddressInfoKHR blas_where{
            VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_DEVICE_ADDRESS_INFO_KHR};
        blas_where.accelerationStructure = s.blas;
        VkAccelerationStructureInstanceKHR instance{};
        instance.transform.matrix[0][0] = 1.F;
        instance.transform.matrix[1][1] = 1.F;
        instance.transform.matrix[2][2] = 1.F;
        instance.mask = 0xFF;
        instance.flags = VK_GEOMETRY_INSTANCE_FORCE_OPAQUE_BIT_KHR;
        instance.accelerationStructureReference =
            vkGetAccelerationStructureDeviceAddressKHR(s.device, &blas_where);
        s.instances = s.device_buffer(
            &instance, sizeof(instance),
            kAccelInput | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT);
        VkAccelerationStructureGeometryKHR instances{
            VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR};
        instances.geometryType = VK_GEOMETRY_TYPE_INSTANCES_KHR;
        instances.geometry.instances.sType = kInstanceDataType;
        instances.geometry.instances.data.deviceAddress = s.instances.address;
        build(VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR, instances, 1,
              s.tlas_buffer, s.tlas);

        s.geometry_snapshot.remember(pack.triangles.data(),
                                     pack.triangles.size() *
                                         sizeof(std::uint32_t),
                                     std::numeric_limits<std::size_t>::max());
        ++s.upload_stats.acceleration_builds;
    } else {
        ++s.upload_stats.acceleration_reuses;
    }

    VkWriteDescriptorSetAccelerationStructureKHR accel_write{
        VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET_ACCELERATION_STRUCTURE_KHR};
    accel_write.accelerationStructureCount = 1;
    accel_write.pAccelerationStructures = &s.tlas;
    std::vector<VkWriteDescriptorSet> writes;
    VkWriteDescriptorSet write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
    write.dstSet = s.set;
    write.dstBinding = 0;
    write.descriptorCount = 1;
    write.descriptorType = VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR;
    write.pNext = &accel_write;
    writes.push_back(write);
    const VkDescriptorBufferInfo texels{s.tables[kTexelsTable].buffer, 0,
                                        VK_WHOLE_SIZE};
    for (std::uint32_t i = 0; i < kTables; ++i) {
        VkWriteDescriptorSet table{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
        table.dstSet = s.set;
        table.dstBinding = 1 + i;
        table.descriptorCount = 1;
        if (i == kTexelsTable) {
            table.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
            table.pBufferInfo = &texels;
        } else {
            table.descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER;
            table.pTexelBufferView = &views[i];
        }
        writes.push_back(table);
    }
    vkUpdateDescriptorSets(s.device, static_cast<std::uint32_t>(writes.size()),
                           writes.data(), 0, nullptr);
}

TraceUploadStats VkTracer::upload_stats() const { return s_->upload_stats; }

// NOLINTNEXTLINE(readability-function-size)
std::array<GLuint, kFilmImages>
VkTracer::resize(std::uint32_t width, std::uint32_t height, bool passes) {
    auto &s = *s_;
    glFinish();
    vkDeviceWaitIdle(s.device);
    s.release_images();
    const std::size_t count = passes ? kFilmImages : kFilmBaseImages;
    std::array<VkDescriptorImageInfo, kFilmImages> infos{};
    std::array<GLuint, kFilmImages> names{};
    for (std::size_t i = 0; i < count; ++i) {
        auto &image = s.images[i];
        VkExternalMemoryImageCreateInfo external{
            VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO};
        external.handleTypes = kHandleType;
        VkImageCreateInfo info{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
        info.pNext = &external;
        info.imageType = VK_IMAGE_TYPE_2D;
        info.format = VK_FORMAT_R32G32B32A32_SFLOAT;
        info.extent = {width, height, 1};
        info.mipLevels = 1;
        info.arrayLayers = 1;
        info.samples = VK_SAMPLE_COUNT_1_BIT;
        info.tiling = VK_IMAGE_TILING_OPTIMAL;
        info.usage = VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT |
                     VK_IMAGE_USAGE_TRANSFER_DST_BIT |
                     VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
                     VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
        info.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        check(vkCreateImage(s.device, &info, nullptr, &image.image), "image");
        VkMemoryRequirements needs{};
        vkGetImageMemoryRequirements(s.device, image.image, &needs);
        // Not a dedicated allocation: NVIDIA's GL rejects importing those
        // with GL_OUT_OF_MEMORY.
        VkExportMemoryAllocateInfo exported{
            VK_STRUCTURE_TYPE_EXPORT_MEMORY_ALLOCATE_INFO};
        exported.handleTypes = kHandleType;
        VkMemoryAllocateInfo alloc{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
        alloc.pNext = &exported;
        alloc.allocationSize = needs.size;
        alloc.memoryTypeIndex = s.memory_type(
            needs.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        check(vkAllocateMemory(s.device, &alloc, nullptr, &image.memory),
              "image memory");
        check(vkBindImageMemory(s.device, image.image, image.memory, 0),
              "bind image");
        VkImageViewCreateInfo view{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
        view.image = image.image;
        view.viewType = VK_IMAGE_VIEW_TYPE_2D;
        view.format = info.format;
        view.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        check(vkCreateImageView(s.device, &view, nullptr, &image.view),
              "image view");

        // The same memory, as a GL texture.
        VkMemoryGetWin32HandleInfoKHR handle_info{
            VK_STRUCTURE_TYPE_MEMORY_GET_WIN32_HANDLE_INFO_KHR};
        handle_info.memory = image.memory;
        handle_info.handleType = kHandleType;
        HANDLE handle{};
        check(vkGetMemoryWin32HandleKHR(s.device, &handle_info, &handle),
              "export image memory");
        // Errors left by earlier GL calls are not this import's.
        while (glGetError() != GL_NO_ERROR) {
        }
        const auto gl_check = [](const char *what) {
            const GLenum e = glGetError();
            if (e != GL_NO_ERROR)
                throw std::runtime_error(
                    std::string(
                        "OpenGL could not import the Vulkan images: ") +
                    what + " (0x" +
                    [&] {
                        char hex[16];
                        std::snprintf(hex, sizeof hex, "%04x", e);
                        return std::string(hex);
                    }() +
                    ")");
        };
        glCreateMemoryObjectsEXT(1, &image.gl_memory);
        gl_check("memory object");
        glImportMemoryWin32HandleEXT(image.gl_memory, needs.size,
                                     kGlHandleType, handle);
        // A KMT handle is not a kernel object and is not closed.
        gl_check("import");
        glGenTextures(1, &image.texture);
        glBindTexture(GL_TEXTURE_2D, image.texture);
        glTexStorageMem2DEXT(GL_TEXTURE_2D, 1, GL_RGBA32F,
                             static_cast<GLsizei>(width),
                             static_cast<GLsizei>(height), image.gl_memory, 0);
        gl_check("texture storage");
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        glBindTexture(GL_TEXTURE_2D, 0);
        names[i] = image.texture;
        infos[i] = {VK_NULL_HANDLE, image.view, VK_IMAGE_LAYOUT_GENERAL};
    }
    // General layout for good: the shader and GL both use them as they are.
    s.run([&](VkCommandBuffer cb) {
        std::array<VkImageMemoryBarrier, kFilmImages> barriers{};
        for (std::size_t i = 0; i < count; ++i) {
            auto &b = barriers[i];
            b.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
            b.dstAccessMask =
                VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
            b.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
            b.newLayout = VK_IMAGE_LAYOUT_GENERAL;
            b.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            b.image = s.images[i].image;
            b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        }
        vkCmdPipelineBarrier(
            cb, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
            VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 0, nullptr, 0, nullptr,
            static_cast<std::uint32_t>(count), barriers.data());
        if (s.async_interop)
            s.shared_barrier(cb, false, false);
    });
    // Without passes their bindings show the radiance image, which the
    // shader then never writes through them.
    for (std::size_t i = count; i < kFilmImages; ++i)
        infos[i] = infos[0];
    std::array<VkWriteDescriptorSet, kFilmImages> writes{};
    for (std::uint32_t i = 0; i < kFilmImages; ++i) {
        auto &w = writes[i];
        w.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        w.dstSet = s.set;
        w.dstBinding =
            i < kFilmBaseImages
                ? kImageBinding + i
                : kAovBinding +
                      (i - static_cast<std::uint32_t>(kFilmBaseImages));
        w.descriptorCount = 1;
        w.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
        w.pImageInfo = &infos[i];
    }
    vkUpdateDescriptorSets(s.device, kFilmImages, writes.data(), 0, nullptr);
    s.width = width;
    s.height = height;
    return names;
}

void VkTracer::clear() {
    auto &s = *s_;
    if (s.width == 0)
        return;
    ++s.timing_epoch;
    s.sample_ms = 0;
    s.submit_shared([&](VkCommandBuffer cb, std::uint32_t) {
        const VkClearColorValue zero{};
        const VkImageSubresourceRange range{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0,
                                            1};
        for (const auto &image : s.images)
            if (image.image != VK_NULL_HANDLE)
                vkCmdClearColorImage(cb, image.image, VK_IMAGE_LAYOUT_GENERAL,
                                     &zero, 1, &range);
    });
}

void VkTracer::environment(std::span<const std::uint32_t> data) {
    auto &s = *s_;
    constexpr std::size_t table = 6; // descriptor binding 7: t_env
    static constexpr std::array<std::uint32_t, 4> zero{};
    if (data.empty())
        data = zero;
    const std::size_t bytes = data.size_bytes();
    if (bytes / 16 > s.max_texel_elements)
        throw std::runtime_error(
            "camera sky exceeds Vulkan texel buffer limit");
    auto buffer = s.device_buffer(data.data(), bytes,
                                  VK_BUFFER_USAGE_UNIFORM_TEXEL_BUFFER_BIT);
    VkBufferViewCreateInfo info{VK_STRUCTURE_TYPE_BUFFER_VIEW_CREATE_INFO};
    info.buffer = buffer.buffer;
    info.format = VK_FORMAT_R32G32B32A32_UINT;
    info.range = VK_WHOLE_SIZE;
    VkBufferView view{};
    check(vkCreateBufferView(s.device, &info, nullptr, &view),
          "camera sky view");
    VkWriteDescriptorSet write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
    write.dstSet = s.set;
    write.dstBinding = 7;
    write.descriptorCount = 1;
    write.descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER;
    write.pTexelBufferView = &view;
    vkUpdateDescriptorSets(s.device, 1, &write, 0, nullptr);
    vkDestroyBufferView(s.device, s.views[table], nullptr);
    s.destroy(s.tables[table]);
    s.tables[table] = buffer;
    s.views[table] = view;
    s.table_snapshots[table].forget();
}

void VkTracer::sampling_mask(std::span<const std::uint32_t> stopped_at) {
    auto &s = *s_;
    const auto bytes = stopped_at.size_bytes();
    if (bytes == 0 || bytes > s.max_storage_range)
        throw std::invalid_argument("adaptive mask exceeds device range");
    s.release_sampling();
    s.sampling = s.make_buffer(bytes, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
                               VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                                   VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    void *mapped = nullptr;
    check(
        vkMapMemory(s.device, s.sampling.memory, 0, VK_WHOLE_SIZE, 0, &mapped),
        "map sampling mask");
    std::memcpy(mapped, stopped_at.data(), bytes);
    vkUnmapMemory(s.device, s.sampling.memory);
    const VkDescriptorBufferInfo info{s.sampling.buffer, 0, bytes};
    VkWriteDescriptorSet write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
    write.dstSet = s.set;
    write.dstBinding = 21;
    write.descriptorCount = 1;
    write.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    write.pBufferInfo = &info;
    vkUpdateDescriptorSets(s.device, 1, &write, 0, nullptr);
}

void VkTracer::State::release_sampling() {
    if (sampling_gl_buffer)
        glDeleteBuffers(1, &sampling_gl_buffer);
    if (sampling_gl_memory)
        glDeleteMemoryObjectsEXT(1, &sampling_gl_memory);
    sampling_gl_buffer = sampling_gl_memory = 0;
    destroy(sampling);
}

void VkTracer::sampling_mask_gpu(GLuint texture, std::uint32_t width,
                                 std::uint32_t height) {
    auto &s = *s_;
    const VkDeviceSize bytes =
        VkDeviceSize{width} * height * sizeof(std::uint32_t);
    if (!bytes || bytes > s.max_storage_range)
        throw std::invalid_argument("adaptive mask exceeds device range");
    GLint pack{}, alignment{}, previous_texture{};
    glGetIntegerv(GL_PIXEL_PACK_BUFFER_BINDING, &pack);
    glGetIntegerv(GL_PACK_ALIGNMENT, &alignment);
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &previous_texture);
    if (!s.sampling_gl_buffer || s.sampling.size != bytes) {
        glFinish();
        s.release_sampling();
        s.sampling.size = bytes;
        VkExternalMemoryBufferCreateInfo external{
            VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_BUFFER_CREATE_INFO};
        external.handleTypes = kHandleType;
        VkBufferCreateInfo info{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
        info.pNext = &external;
        info.size = bytes;
        info.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
        check(vkCreateBuffer(s.device, &info, nullptr, &s.sampling.buffer),
              "shared sampling buffer");
        VkMemoryRequirements needs{};
        vkGetBufferMemoryRequirements(s.device, s.sampling.buffer, &needs);
        VkExportMemoryAllocateInfo exported{
            VK_STRUCTURE_TYPE_EXPORT_MEMORY_ALLOCATE_INFO};
        exported.handleTypes = kHandleType;
        VkMemoryAllocateInfo alloc{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
        alloc.pNext = &exported;
        alloc.allocationSize = needs.size;
        alloc.memoryTypeIndex = s.memory_type(
            needs.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        check(vkAllocateMemory(s.device, &alloc, nullptr, &s.sampling.memory),
              "sampling buffer memory");
        check(vkBindBufferMemory(s.device, s.sampling.buffer,
                                 s.sampling.memory, 0),
              "bind sampling buffer");
        VkMemoryGetWin32HandleInfoKHR handle_info{
            VK_STRUCTURE_TYPE_MEMORY_GET_WIN32_HANDLE_INFO_KHR};
        handle_info.memory = s.sampling.memory;
        handle_info.handleType = kHandleType;
        HANDLE handle{};
        check(vkGetMemoryWin32HandleKHR(s.device, &handle_info, &handle),
              "export sampling buffer");
        glCreateMemoryObjectsEXT(1, &s.sampling_gl_memory);
        glImportMemoryWin32HandleEXT(s.sampling_gl_memory, needs.size,
                                     kGlHandleType, handle);
        glGenBuffers(1, &s.sampling_gl_buffer);
        glBindBuffer(GL_PIXEL_PACK_BUFFER, s.sampling_gl_buffer);
        glBufferStorageMemEXT(GL_PIXEL_PACK_BUFFER,
                              static_cast<GLsizeiptr>(bytes),
                              s.sampling_gl_memory, 0);
        if (glGetError() != GL_NO_ERROR)
            throw std::runtime_error(
                "OpenGL could not import the adaptive sampling buffer");
        const VkDescriptorBufferInfo buffer_info{s.sampling.buffer, 0, bytes};
        VkWriteDescriptorSet write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
        write.dstSet = s.set;
        write.dstBinding = 21;
        write.descriptorCount = 1;
        write.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        write.pBufferInfo = &buffer_info;
        vkUpdateDescriptorSets(s.device, 1, &write, 0, nullptr);
    }
    glBindTexture(GL_TEXTURE_2D, texture);
    glBindBuffer(GL_PIXEL_PACK_BUFFER, s.sampling_gl_buffer);
    glPixelStorei(GL_PACK_ALIGNMENT, 4);
    // With the shared pixel-pack buffer bound this is a GPU copy, never a
    // CPU film readback. The next dispatch's GL/Vulkan handoff orders it.
    glGetTexImage(GL_TEXTURE_2D, 0, GL_RED_INTEGER, GL_UNSIGNED_INT, nullptr);
    const auto copy_error = glGetError();
    glBindBuffer(GL_PIXEL_PACK_BUFFER, static_cast<GLuint>(pack));
    glPixelStorei(GL_PACK_ALIGNMENT, alignment);
    glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(previous_texture));
    if (copy_error != GL_NO_ERROR)
        throw std::runtime_error("Adaptive sampling GPU copy: GL error " +
                                 std::to_string(copy_error));
}

void VkTracer::dispatch(const VkTraceParams &parameters) {
    auto &s = *s_;
    if (s.width == 0 || s.tlas == VK_NULL_HANDLE)
        return;
    s.submit_shared(
        [&](VkCommandBuffer cb, std::uint32_t offset) {
            vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, s.pipeline);
            vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE,
                                    s.pipeline_layout, 0, 1, &s.set, 1,
                                    &offset);
            vkCmdDispatch(cb, (s.width + 7) / 8, (s.height + 7) / 8, 1);
        },
        &parameters);
}

bool VkTracer::asynchronous_interop() const { return s_->async_interop; }

double VkTracer::sample_milliseconds(bool wait) {
    auto &s = *s_;
    if (!s.async_interop)
        return 0;
    for (std::size_t i = 0; i < s.slots.size(); ++i)
        s.collect_timing(i, wait && s.sample_ms == 0);
    return s.sample_ms;
}

} // namespace formwright_gpu
