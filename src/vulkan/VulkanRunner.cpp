#include "../core/Trace.h"
// Headless Vulkan 1.3 compute runner (tests / measurements only). Loads Vulkan dynamically through
// the vendored volk meta-loader; never linked into CyNebyr::Core.

#include "cynebyr/vulkan/VulkanRunner.h"
#include "../core/Prelude.h"

#include <volk.h>

#include <algorithm>
#include <cstring>
#include <fstream>

namespace cynebyr::vkr {
namespace {

#define CYN_VK(expr)                                                                                             \
    do {                                                                                                         \
        const VkResult cyn_r_ = (expr);                                                                          \
        if (cyn_r_ != VK_SUCCESS) {                                                                              \
            return Status::error(StatusCode::GpuError, std::string(#expr) + " failed: " + std::to_string(cyn_r_)); \
        }                                                                                                        \
    } while (0)

struct Buffer {
    VkBuffer buffer = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    u64 size = 0;
    BufferKind kind = BufferKind::Storage;
    void* mapped = nullptr;
};

struct Layout {
    VkDescriptorSetLayout setLayout = VK_NULL_HANDLE;
    VkPipelineLayout pipelineLayout = VK_NULL_HANDLE;
    std::vector<LayoutBinding> bindings;
};

struct Pipeline {
    VkPipeline pipeline = VK_NULL_HANDLE;
    u32 layout = 0;
};

struct BindingSet {
    VkDescriptorSet set = VK_NULL_HANDLE;
    u32 layout = 0;
};

} // namespace

struct VulkanRunner::Impl {
    RunnerConfig config{};
    RunnerInfo info{};
    VkInstance instance = VK_NULL_HANDLE;
    VkDebugUtilsMessengerEXT messenger = VK_NULL_HANDLE;
    VkPhysicalDevice physical = VK_NULL_HANDLE;
    VkDevice device = VK_NULL_HANDLE;
    VkQueue queue = VK_NULL_HANDLE;
    u32 queueFamily = 0;
    VkCommandPool pool = VK_NULL_HANDLE;
    VkCommandBuffer cmd = VK_NULL_HANDLE;
    VkFence fence = VK_NULL_HANDLE;
    VkDescriptorPool descriptorPool = VK_NULL_HANDLE;
    VkQueryPool queryPool = VK_NULL_HANDLE;
    VkPhysicalDeviceMemoryProperties memory{};
    std::vector<Buffer> buffers;
    std::vector<Layout> layouts;
    std::vector<Pipeline> pipelines;
    std::vector<BindingSet> sets;
    std::vector<u64> timestamps;
    u32 timestampCount = 0; // contiguous timestamps written by the current submission
    Buffer staging{};
    bool recording = false;
    u32 errors = 0;
    u32 warnings = 0;
    u32 loaderWarnings = 0;
    std::vector<std::string> messages;

    static VKAPI_ATTR VkBool32 VKAPI_CALL debugCallback(VkDebugUtilsMessageSeverityFlagBitsEXT severity,
                                                        VkDebugUtilsMessageTypeFlagsEXT type,
                                                        const VkDebugUtilsMessengerCallbackDataEXT* data, void* user) {
        auto* self = static_cast<Impl*>(user);
        // Validation / performance messages come from the layers; "general" messages come from the
        // loader (e.g. registry probing for implicit layers) and only count when they are errors.
        const bool fromLayers = (type & (VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT |
                                         VK_DEBUG_UTILS_MESSAGE_TYPE_PERFORMANCE_BIT_EXT)) != 0;
        if ((severity & VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT) != 0) {
            ++self->errors;
        } else if ((severity & VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT) != 0) {
            if (fromLayers) {
                ++self->warnings;
            } else {
                ++self->loaderWarnings;
            }
        } else {
            return VK_FALSE;
        }
        if (self->messages.size() < 64 && data != nullptr && data->pMessage != nullptr) {
            self->messages.emplace_back(data->pMessage);
        }
        return VK_FALSE;
    }

    [[nodiscard]] i32 findMemory(u32 typeBits, VkMemoryPropertyFlags props) const {
        for (u32 i = 0; i < memory.memoryTypeCount; ++i) {
            if ((typeBits & (1u << i)) != 0 && (memory.memoryTypes[i].propertyFlags & props) == props) {
                return static_cast<i32>(i);
            }
        }
        return -1;
    }

    Status makeBuffer(u64 bytes, BufferKind kind, Buffer& out) {
        VkBufferCreateInfo bi{};
        bi.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
        bi.size = std::max<u64>(bytes, 16);
        bi.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
        if (kind == BufferKind::Uniform) {
            bi.usage |= VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT;
        } else {
            bi.usage |= VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT;
        }
        bi.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        CYN_VK(vkCreateBuffer(device, &bi, nullptr, &out.buffer));
        VkMemoryRequirements req{};
        vkGetBufferMemoryRequirements(device, out.buffer, &req);
        const bool host = kind != BufferKind::Storage;
        const VkMemoryPropertyFlags props = host ? (VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)
                                                 : VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
        const i32 type = findMemory(req.memoryTypeBits, props);
        if (type < 0) {
            return Status::error(StatusCode::GpuError, "no suitable memory type");
        }
        VkMemoryAllocateInfo ai{};
        ai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
        ai.allocationSize = req.size;
        ai.memoryTypeIndex = static_cast<u32>(type);
        CYN_VK(vkAllocateMemory(device, &ai, nullptr, &out.memory));
        CYN_VK(vkBindBufferMemory(device, out.buffer, out.memory, 0));
        out.size = bi.size;
        out.kind = kind;
        if (host) {
            CYN_VK(vkMapMemory(device, out.memory, 0, VK_WHOLE_SIZE, 0, &out.mapped));
        }
        return Status::ok();
    }

    void freeBuffer(Buffer& b) {
        if (b.mapped != nullptr) {
            vkUnmapMemory(device, b.memory);
        }
        if (b.buffer != VK_NULL_HANDLE) {
            vkDestroyBuffer(device, b.buffer, nullptr);
        }
        if (b.memory != VK_NULL_HANDLE) {
            vkFreeMemory(device, b.memory, nullptr);
        }
        b = Buffer{};
    }

    Status ensureStaging(u64 bytes) {
        if (staging.size >= bytes) {
            return Status::ok();
        }
        freeBuffer(staging);
        return makeBuffer(std::max<u64>(bytes, 1u << 20), BufferKind::StorageHostVisible, staging);
    }

    void memoryBarrier(VkCommandBuffer c) {
        VkMemoryBarrier2 mb{};
        mb.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2;
        mb.srcStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_2_TRANSFER_BIT;
        mb.srcAccessMask = VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT | VK_ACCESS_2_TRANSFER_WRITE_BIT;
        mb.dstStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_2_DRAW_INDIRECT_BIT |
                          VK_PIPELINE_STAGE_2_TRANSFER_BIT;
        mb.dstAccessMask = VK_ACCESS_2_SHADER_STORAGE_READ_BIT | VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT |
                           VK_ACCESS_2_UNIFORM_READ_BIT | VK_ACCESS_2_INDIRECT_COMMAND_READ_BIT |
                           VK_ACCESS_2_TRANSFER_READ_BIT | VK_ACCESS_2_TRANSFER_WRITE_BIT;
        VkDependencyInfo di{};
        di.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO;
        di.memoryBarrierCount = 1;
        di.pMemoryBarriers = &mb;
        vkCmdPipelineBarrier2(c, &di);
    }

    Status oneShot(const auto& record) {
        VkCommandBufferAllocateInfo ai{};
        ai.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
        ai.commandPool = pool;
        ai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        ai.commandBufferCount = 1;
        VkCommandBuffer c = VK_NULL_HANDLE;
        CYN_VK(vkAllocateCommandBuffers(device, &ai, &c));
        VkCommandBufferBeginInfo bi{};
        bi.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
        bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        CYN_VK(vkBeginCommandBuffer(c, &bi));
        memoryBarrier(c);
        record(c);
        memoryBarrier(c);
        // Make transfer writes visible to the host.
        VkMemoryBarrier2 hb{};
        hb.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2;
        hb.srcStageMask = VK_PIPELINE_STAGE_2_TRANSFER_BIT;
        hb.srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
        hb.dstStageMask = VK_PIPELINE_STAGE_2_HOST_BIT;
        hb.dstAccessMask = VK_ACCESS_2_HOST_READ_BIT;
        VkDependencyInfo di{};
        di.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO;
        di.memoryBarrierCount = 1;
        di.pMemoryBarriers = &hb;
        vkCmdPipelineBarrier2(c, &di);
        CYN_VK(vkEndCommandBuffer(c));
        VkSubmitInfo si{};
        si.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
        si.commandBufferCount = 1;
        si.pCommandBuffers = &c;
        CYN_VK(vkResetFences(device, 1, &fence));
        CYN_VK(vkQueueSubmit(queue, 1, &si, fence));
        CYN_VK(vkWaitForFences(device, 1, &fence, VK_TRUE, UINT64_MAX));
        vkFreeCommandBuffers(device, pool, 1, &c);
        return Status::ok();
    }
};

VulkanRunner::VulkanRunner() : impl_(std::make_unique<Impl>()) {}
VulkanRunner::~VulkanRunner() { shutdown(); }

bool VulkanRunner::initialized() const noexcept { return impl_->device != VK_NULL_HANDLE; }
const RunnerInfo& VulkanRunner::info() const noexcept { return impl_->info; }
u32 VulkanRunner::validationErrors() const noexcept { return impl_->errors; }
u32 VulkanRunner::validationWarnings() const noexcept { return impl_->warnings; }
u32 VulkanRunner::loaderWarnings() const noexcept { return impl_->loaderWarnings; }
const std::vector<std::string>& VulkanRunner::validationMessages() const noexcept { return impl_->messages; }

Status VulkanRunner::initialize(const RunnerConfig& config) {
    CYN_TRACE_SCOPE("CyNebyr.VulkanRunner.initialize");
    Impl& m = *impl_;
    m.config = config;
    CYN_VK(volkInitialize());
    if (volkGetInstanceVersion() < VK_API_VERSION_1_3) {
        return Status::error(StatusCode::Unsupported, "Vulkan 1.3 loader required");
    }

    // ---- instance (+ validation layer & debug utils when available) ----
    u32 layerCount = 0;
    vkEnumerateInstanceLayerProperties(&layerCount, nullptr);
    std::vector<VkLayerProperties> layers(layerCount);
    vkEnumerateInstanceLayerProperties(&layerCount, layers.data());
    bool haveValidation = false;
    for (const VkLayerProperties& l : layers) {
        haveValidation = haveValidation || std::strcmp(l.layerName, "VK_LAYER_KHRONOS_validation") == 0;
    }
    if (config.requireValidation && !haveValidation) {
        return Status::error(StatusCode::Unsupported, "VK_LAYER_KHRONOS_validation not available (set VK_ADD_LAYER_PATH)");
    }
    const bool useValidation = config.enableValidation && haveValidation;
    u32 extCount = 0;
    vkEnumerateInstanceExtensionProperties(nullptr, &extCount, nullptr);
    std::vector<VkExtensionProperties> exts(extCount);
    vkEnumerateInstanceExtensionProperties(nullptr, &extCount, exts.data());
    bool haveDebugUtils = false;
    for (const VkExtensionProperties& e : exts) {
        haveDebugUtils = haveDebugUtils || std::strcmp(e.extensionName, VK_EXT_DEBUG_UTILS_EXTENSION_NAME) == 0;
    }

    VkApplicationInfo app{};
    app.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
    app.pApplicationName = "CyNebyrVulkanRunner";
    app.pEngineName = "CyNebyr";
    app.apiVersion = VK_API_VERSION_1_3;
    std::vector<const char*> enabledLayers;
    std::vector<const char*> enabledExts;
    if (useValidation) {
        enabledLayers.push_back("VK_LAYER_KHRONOS_validation");
    }
    if (haveDebugUtils) {
        enabledExts.push_back(VK_EXT_DEBUG_UTILS_EXTENSION_NAME);
    }
    VkValidationFeatureEnableEXT syncFeature = VK_VALIDATION_FEATURE_ENABLE_SYNCHRONIZATION_VALIDATION_EXT;
    VkValidationFeaturesEXT features{};
    features.sType = VK_STRUCTURE_TYPE_VALIDATION_FEATURES_EXT;
    features.enabledValidationFeatureCount = 1;
    features.pEnabledValidationFeatures = &syncFeature;
    VkDebugUtilsMessengerCreateInfoEXT dci{};
    dci.sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT;
    dci.messageSeverity = VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT;
    dci.messageType = VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT |
                      VK_DEBUG_UTILS_MESSAGE_TYPE_PERFORMANCE_BIT_EXT;
    dci.pfnUserCallback = &Impl::debugCallback;
    dci.pUserData = &m;
    if (useValidation && config.synchronizationValidation) {
        features.pNext = haveDebugUtils ? &dci : nullptr;
    }
    VkInstanceCreateInfo ici{};
    ici.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
    ici.pApplicationInfo = &app;
    ici.enabledLayerCount = static_cast<u32>(enabledLayers.size());
    ici.ppEnabledLayerNames = enabledLayers.data();
    ici.enabledExtensionCount = static_cast<u32>(enabledExts.size());
    ici.ppEnabledExtensionNames = enabledExts.data();
    if (useValidation && config.synchronizationValidation) {
        ici.pNext = &features;
    } else if (haveDebugUtils) {
        ici.pNext = &dci;
    }
    CYN_VK(vkCreateInstance(&ici, nullptr, &m.instance));
    volkLoadInstance(m.instance);
    if (haveDebugUtils) {
        CYN_VK(vkCreateDebugUtilsMessengerEXT(m.instance, &dci, nullptr, &m.messenger));
    }
    m.info.validation = useValidation;
    m.info.synchronizationValidation = useValidation && config.synchronizationValidation;

    // ---- physical device: prefer a discrete GPU with Vulkan 1.3 and a compute queue ----
    u32 devCount = 0;
    vkEnumeratePhysicalDevices(m.instance, &devCount, nullptr);
    std::vector<VkPhysicalDevice> devices(devCount);
    vkEnumeratePhysicalDevices(m.instance, &devCount, devices.data());
    i32 bestScore = -1;
    for (VkPhysicalDevice pd : devices) {
        VkPhysicalDeviceProperties props{};
        vkGetPhysicalDeviceProperties(pd, &props);
        if (props.apiVersion < VK_API_VERSION_1_3) {
            continue;
        }
        u32 qfCount = 0;
        vkGetPhysicalDeviceQueueFamilyProperties(pd, &qfCount, nullptr);
        std::vector<VkQueueFamilyProperties> qfs(qfCount);
        vkGetPhysicalDeviceQueueFamilyProperties(pd, &qfCount, qfs.data());
        for (u32 q = 0; q < qfCount; ++q) {
            if ((qfs[q].queueFlags & VK_QUEUE_COMPUTE_BIT) == 0 || qfs[q].timestampValidBits == 0) {
                continue;
            }
            const i32 score = props.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU ? 2 : 1;
            if (score > bestScore) {
                bestScore = score;
                m.physical = pd;
                m.queueFamily = q;
                m.info.deviceName = props.deviceName;
                m.info.apiVersion = props.apiVersion;
                m.info.vendorId = props.vendorID;
                m.info.timestampPeriodNs = props.limits.timestampPeriod;
            }
            break;
        }
    }
    if (m.physical == VK_NULL_HANDLE) {
        return Status::error(StatusCode::Unsupported, "no Vulkan 1.3 device with a compute queue");
    }
    vkGetPhysicalDeviceMemoryProperties(m.physical, &m.memory);

    // ---- device: synchronization2 + scalar block layout (Vulkan 1.3 / 1.2 core features) ----
    VkPhysicalDeviceVulkan12Features f12{};
    f12.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES;
    VkPhysicalDeviceVulkan13Features f13{};
    f13.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES;
    f12.pNext = &f13;
    VkPhysicalDeviceFeatures2 avail{};
    avail.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
    avail.pNext = &f12;
    vkGetPhysicalDeviceFeatures2(m.physical, &avail);
    if (f13.synchronization2 == VK_FALSE || f12.scalarBlockLayout == VK_FALSE) {
        return Status::error(StatusCode::Unsupported, "synchronization2 / scalarBlockLayout required");
    }
    VkPhysicalDeviceVulkan12Features e12{};
    e12.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES;
    VkPhysicalDeviceVulkan13Features e13{};
    e13.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES;
    e12.scalarBlockLayout = VK_TRUE;
    e12.hostQueryReset = f12.hostQueryReset;
    e13.synchronization2 = VK_TRUE;
    e13.maintenance4 = f13.maintenance4;
    e12.pNext = &e13;
    VkPhysicalDeviceFeatures2 enabled{};
    enabled.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
    enabled.pNext = &e12;

    u32 devExtCount = 0;
    vkEnumerateDeviceExtensionProperties(m.physical, nullptr, &devExtCount, nullptr);
    std::vector<VkExtensionProperties> devExts(devExtCount);
    vkEnumerateDeviceExtensionProperties(m.physical, nullptr, &devExtCount, devExts.data());
    for (const VkExtensionProperties& e : devExts) {
        m.info.rayQuery = m.info.rayQuery || std::strcmp(e.extensionName, VK_KHR_RAY_QUERY_EXTENSION_NAME) == 0;
    }

    const f32 priority = 1.0f;
    VkDeviceQueueCreateInfo qci{};
    qci.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
    qci.queueFamilyIndex = m.queueFamily;
    qci.queueCount = 1;
    qci.pQueuePriorities = &priority;
    VkDeviceCreateInfo dci2{};
    dci2.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
    dci2.pNext = &enabled;
    dci2.queueCreateInfoCount = 1;
    dci2.pQueueCreateInfos = &qci;
    CYN_VK(vkCreateDevice(m.physical, &dci2, nullptr, &m.device));
    volkLoadDevice(m.device);
    vkGetDeviceQueue(m.device, m.queueFamily, 0, &m.queue);

    VkCommandPoolCreateInfo pci{};
    pci.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
    pci.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    pci.queueFamilyIndex = m.queueFamily;
    CYN_VK(vkCreateCommandPool(m.device, &pci, nullptr, &m.pool));
    VkCommandBufferAllocateInfo cai{};
    cai.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
    cai.commandPool = m.pool;
    cai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    cai.commandBufferCount = 1;
    CYN_VK(vkAllocateCommandBuffers(m.device, &cai, &m.cmd));
    VkFenceCreateInfo fci{};
    fci.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
    CYN_VK(vkCreateFence(m.device, &fci, nullptr, &m.fence));

    const VkDescriptorPoolSize sizes[] = {{VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 4096}, {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1024}};
    VkDescriptorPoolCreateInfo dpi{};
    dpi.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
    dpi.maxSets = 512;
    dpi.poolSizeCount = 2;
    dpi.pPoolSizes = sizes;
    CYN_VK(vkCreateDescriptorPool(m.device, &dpi, nullptr, &m.descriptorPool));

    VkQueryPoolCreateInfo qpi{};
    qpi.sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO;
    qpi.queryType = VK_QUERY_TYPE_TIMESTAMP;
    qpi.queryCount = config.maxTimestamps;
    CYN_VK(vkCreateQueryPool(m.device, &qpi, nullptr, &m.queryPool));
    m.timestamps.assign(config.maxTimestamps, 0);
    return Status::ok();
}

void VulkanRunner::shutdown() noexcept {
    Impl& m = *impl_;
    if (m.device != VK_NULL_HANDLE) {
        vkDeviceWaitIdle(m.device);
        for (Pipeline& p : m.pipelines) {
            vkDestroyPipeline(m.device, p.pipeline, nullptr);
        }
        for (Layout& l : m.layouts) {
            vkDestroyPipelineLayout(m.device, l.pipelineLayout, nullptr);
            vkDestroyDescriptorSetLayout(m.device, l.setLayout, nullptr);
        }
        for (Buffer& b : m.buffers) {
            m.freeBuffer(b);
        }
        m.freeBuffer(m.staging);
        vkDestroyQueryPool(m.device, m.queryPool, nullptr);
        vkDestroyDescriptorPool(m.device, m.descriptorPool, nullptr);
        vkDestroyFence(m.device, m.fence, nullptr);
        vkDestroyCommandPool(m.device, m.pool, nullptr);
        vkDestroyDevice(m.device, nullptr);
        m.device = VK_NULL_HANDLE;
    }
    m.pipelines.clear();
    m.layouts.clear();
    m.buffers.clear();
    m.sets.clear();
    if (m.messenger != VK_NULL_HANDLE) {
        vkDestroyDebugUtilsMessengerEXT(m.instance, m.messenger, nullptr);
        m.messenger = VK_NULL_HANDLE;
    }
    if (m.instance != VK_NULL_HANDLE) {
        vkDestroyInstance(m.instance, nullptr);
        m.instance = VK_NULL_HANDLE;
    }
}

BufferId VulkanRunner::createBuffer(u64 bytes, BufferKind kind, const char* debugName) {
    CYN_TRACE_SCOPE("CyNebyr.VulkanRunner.createBuffer");
    Impl& m = *impl_;
    Buffer b;
    if (!m.makeBuffer(bytes, kind, b)) {
        return {};
    }
    if (debugName != nullptr && vkSetDebugUtilsObjectNameEXT != nullptr && m.messenger != VK_NULL_HANDLE) {
        VkDebugUtilsObjectNameInfoEXT ni{};
        ni.sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_OBJECT_NAME_INFO_EXT;
        ni.objectType = VK_OBJECT_TYPE_BUFFER;
        ni.objectHandle = reinterpret_cast<u64>(b.buffer);
        ni.pObjectName = debugName;
        vkSetDebugUtilsObjectNameEXT(m.device, &ni);
    }
    if (kind == BufferKind::Storage) {
        // Zero-initialise device-local storage.
        const VkBuffer vb = b.buffer;
        const u64 size = b.size;
        (void)m.oneShot([&](VkCommandBuffer c) { vkCmdFillBuffer(c, vb, 0, size, 0u); });
    } else {
        std::memset(b.mapped, 0, b.size);
    }
    m.buffers.push_back(b);
    return {static_cast<u32>(m.buffers.size() - 1)};
}

void* VulkanRunner::mapped(BufferId id) noexcept {
    return id.valid() && id.value < impl_->buffers.size() ? impl_->buffers[id.value].mapped : nullptr;
}

u64 VulkanRunner::bufferSize(BufferId id) const noexcept {
    return id.valid() && id.value < impl_->buffers.size() ? impl_->buffers[id.value].size : 0;
}

Status VulkanRunner::upload(BufferId id, const void* data, u64 bytes, u64 offset) {
    CYN_TRACE_SCOPE("CyNebyr.VulkanRunner.upload");
    Impl& m = *impl_;
    if (!id.valid() || id.value >= m.buffers.size() || offset + bytes > m.buffers[id.value].size) {
        return Status::error(StatusCode::InvalidArgument, "upload out of range");
    }
    Buffer& b = m.buffers[id.value];
    if (b.mapped != nullptr) {
        std::memcpy(static_cast<u8*>(b.mapped) + offset, data, bytes);
        return Status::ok();
    }
    Status s = m.ensureStaging(bytes);
    if (!s) {
        return s;
    }
    std::memcpy(m.staging.mapped, data, bytes);
    const VkBuffer src = m.staging.buffer;
    return m.oneShot([&](VkCommandBuffer c) {
        VkBufferCopy region{0, offset, bytes};
        vkCmdCopyBuffer(c, src, b.buffer, 1, &region);
    });
}

Status VulkanRunner::download(BufferId id, void* data, u64 bytes, u64 offset) {
    CYN_TRACE_SCOPE("CyNebyr.VulkanRunner.download");
    Impl& m = *impl_;
    if (!id.valid() || id.value >= m.buffers.size() || offset + bytes > m.buffers[id.value].size) {
        return Status::error(StatusCode::InvalidArgument, "download out of range");
    }
    Buffer& b = m.buffers[id.value];
    if (b.mapped != nullptr) {
        std::memcpy(data, static_cast<const u8*>(b.mapped) + offset, bytes);
        return Status::ok();
    }
    Status s = m.ensureStaging(bytes);
    if (!s) {
        return s;
    }
    const VkBuffer dst = m.staging.buffer;
    s = m.oneShot([&](VkCommandBuffer c) {
        VkBufferCopy region{offset, 0, bytes};
        vkCmdCopyBuffer(c, b.buffer, dst, 1, &region);
    });
    if (s) {
        std::memcpy(data, m.staging.mapped, bytes);
    }
    return s;
}

LayoutId VulkanRunner::createLayout(const std::vector<LayoutBinding>& bindings) {
    Impl& m = *impl_;
    std::vector<VkDescriptorSetLayoutBinding> vb;
    for (const LayoutBinding& b : bindings) {
        VkDescriptorSetLayoutBinding d{};
        d.binding = b.binding;
        d.descriptorType = b.uniform ? VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER : VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        d.descriptorCount = 1;
        d.stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
        vb.push_back(d);
    }
    Layout l;
    l.bindings = bindings;
    VkDescriptorSetLayoutCreateInfo li{};
    li.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
    li.bindingCount = static_cast<u32>(vb.size());
    li.pBindings = vb.data();
    if (vkCreateDescriptorSetLayout(m.device, &li, nullptr, &l.setLayout) != VK_SUCCESS) {
        return {};
    }
    VkPipelineLayoutCreateInfo pli{};
    pli.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    pli.setLayoutCount = 1;
    pli.pSetLayouts = &l.setLayout;
    if (vkCreatePipelineLayout(m.device, &pli, nullptr, &l.pipelineLayout) != VK_SUCCESS) {
        return {};
    }
    m.layouts.push_back(l);
    return {static_cast<u32>(m.layouts.size() - 1)};
}

Status VulkanRunner::createComputePipeline(LayoutId layout, const std::filesystem::path& spirv,
                                           const std::string& entryPoint, PipelineId& out) {
    CYN_TRACE_SCOPE("CyNebyr.VulkanRunner.createComputePipeline");
    Impl& m = *impl_;
    if (!layout.valid() || layout.value >= m.layouts.size()) {
        return Status::error(StatusCode::InvalidArgument, "invalid layout");
    }
    std::ifstream f(spirv, std::ios::binary | std::ios::ate);
    if (!f) {
        return Status::error(StatusCode::IoError, "cannot read " + spirv.string());
    }
    const std::streamsize size = f.tellg();
    std::vector<u32> code(static_cast<std::size_t>(size + 3) / 4);
    f.seekg(0);
    f.read(reinterpret_cast<char*>(code.data()), size);
    VkShaderModuleCreateInfo smi{};
    smi.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
    smi.codeSize = static_cast<std::size_t>(size);
    smi.pCode = code.data();
    VkShaderModule module = VK_NULL_HANDLE;
    CYN_VK(vkCreateShaderModule(m.device, &smi, nullptr, &module));
    VkComputePipelineCreateInfo cpi{};
    cpi.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
    cpi.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    cpi.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
    cpi.stage.module = module;
    cpi.stage.pName = entryPoint.c_str();
    cpi.layout = m.layouts[layout.value].pipelineLayout;
    Pipeline p;
    p.layout = layout.value;
    const VkResult r = vkCreateComputePipelines(m.device, VK_NULL_HANDLE, 1, &cpi, nullptr, &p.pipeline);
    vkDestroyShaderModule(m.device, module, nullptr);
    if (r != VK_SUCCESS) {
        return Status::error(StatusCode::GpuError, "vkCreateComputePipelines failed for " + entryPoint);
    }
    m.pipelines.push_back(p);
    out = {static_cast<u32>(m.pipelines.size() - 1)};
    return Status::ok();
}

BindingSetId VulkanRunner::createBindingSet(LayoutId layout, const std::vector<BufferBinding>& buffers) {
    Impl& m = *impl_;
    if (!layout.valid() || layout.value >= m.layouts.size()) {
        return {};
    }
    const Layout& l = m.layouts[layout.value];
    VkDescriptorSetAllocateInfo ai{};
    ai.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
    ai.descriptorPool = m.descriptorPool;
    ai.descriptorSetCount = 1;
    ai.pSetLayouts = &l.setLayout;
    BindingSet s;
    s.layout = layout.value;
    if (vkAllocateDescriptorSets(m.device, &ai, &s.set) != VK_SUCCESS) {
        return {};
    }
    std::vector<VkDescriptorBufferInfo> infos(buffers.size());
    std::vector<VkWriteDescriptorSet> writes;
    for (std::size_t i = 0; i < buffers.size(); ++i) {
        const BufferBinding& bb = buffers[i];
        if (!bb.buffer.valid() || bb.buffer.value >= m.buffers.size()) {
            return {};
        }
        bool uniform = false;
        bool found = false;
        for (const LayoutBinding& lb : l.bindings) {
            if (lb.binding == bb.binding) {
                uniform = lb.uniform;
                found = true;
            }
        }
        if (!found) {
            continue;
        }
        infos[i] = {m.buffers[bb.buffer.value].buffer, 0, VK_WHOLE_SIZE};
        VkWriteDescriptorSet w{};
        w.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        w.dstSet = s.set;
        w.dstBinding = bb.binding;
        w.descriptorCount = 1;
        w.descriptorType = uniform ? VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER : VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        w.pBufferInfo = &infos[i];
        writes.push_back(w);
    }
    vkUpdateDescriptorSets(m.device, static_cast<u32>(writes.size()), writes.data(), 0, nullptr);
    m.sets.push_back(s);
    return {static_cast<u32>(m.sets.size() - 1)};
}

void VulkanRunner::begin() {
    Impl& m = *impl_;
    vkResetCommandBuffer(m.cmd, 0);
    VkCommandBufferBeginInfo bi{};
    bi.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    vkBeginCommandBuffer(m.cmd, &bi);
    vkCmdResetQueryPool(m.cmd, m.queryPool, 0, m.config.maxTimestamps);
    m.timestampCount = 0;
    m.memoryBarrier(m.cmd); // host writes (UBO) / previous submissions -> this frame
    m.recording = true;
}

void VulkanRunner::dispatch(PipelineId pipeline, BindingSetId set, u32 x, u32 y, u32 z) {
    Impl& m = *impl_;
    const Pipeline& p = m.pipelines[pipeline.value];
    vkCmdBindPipeline(m.cmd, VK_PIPELINE_BIND_POINT_COMPUTE, p.pipeline);
    vkCmdBindDescriptorSets(m.cmd, VK_PIPELINE_BIND_POINT_COMPUTE, m.layouts[p.layout].pipelineLayout, 0, 1,
                            &m.sets[set.value].set, 0, nullptr);
    vkCmdDispatch(m.cmd, x, y, z);
}

void VulkanRunner::dispatchIndirect(PipelineId pipeline, BindingSetId set, BufferId args, u64 offset) {
    Impl& m = *impl_;
    const Pipeline& p = m.pipelines[pipeline.value];
    vkCmdBindPipeline(m.cmd, VK_PIPELINE_BIND_POINT_COMPUTE, p.pipeline);
    vkCmdBindDescriptorSets(m.cmd, VK_PIPELINE_BIND_POINT_COMPUTE, m.layouts[p.layout].pipelineLayout, 0, 1,
                            &m.sets[set.value].set, 0, nullptr);
    vkCmdDispatchIndirect(m.cmd, m.buffers[args.value].buffer, offset);
}

void VulkanRunner::barrier() { impl_->memoryBarrier(impl_->cmd); }

void VulkanRunner::copyBuffer(BufferId src, BufferId dst, u64 bytes, u64 srcOffset, u64 dstOffset) {
    Impl& m = *impl_;
    VkBufferCopy region{srcOffset, dstOffset, bytes};
    vkCmdCopyBuffer(m.cmd, m.buffers[src.value].buffer, m.buffers[dst.value].buffer, 1, &region);
}

void VulkanRunner::fillBuffer(BufferId dst, u32 value) {
    Impl& m = *impl_;
    vkCmdFillBuffer(m.cmd, m.buffers[dst.value].buffer, 0, VK_WHOLE_SIZE, value);
}

void VulkanRunner::timestamp(u32 index) {
    Impl& m = *impl_;
    if (index < m.config.maxTimestamps) {
        vkCmdWriteTimestamp2(m.cmd, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, m.queryPool, index);
        m.timestampCount = std::max(m.timestampCount, index + 1);
    }
}

Status VulkanRunner::submitAndWait() {
    CYN_TRACE_SCOPE("CyNebyr.VulkanRunner.submitAndWait");
    Impl& m = *impl_;
    if (!m.recording) {
        return Status::error(StatusCode::InvalidArgument, "begin() was not called");
    }
    m.recording = false;
    VkMemoryBarrier2 hb{};
    hb.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2;
    hb.srcStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    hb.srcAccessMask = VK_ACCESS_2_MEMORY_WRITE_BIT;
    hb.dstStageMask = VK_PIPELINE_STAGE_2_HOST_BIT;
    hb.dstAccessMask = VK_ACCESS_2_HOST_READ_BIT;
    VkDependencyInfo di{};
    di.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO;
    di.memoryBarrierCount = 1;
    di.pMemoryBarriers = &hb;
    vkCmdPipelineBarrier2(m.cmd, &di);
    CYN_VK(vkEndCommandBuffer(m.cmd));
    VkSubmitInfo si{};
    si.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    si.commandBufferCount = 1;
    si.pCommandBuffers = &m.cmd;
    CYN_VK(vkResetFences(m.device, 1, &m.fence));
    CYN_VK(vkQueueSubmit(m.queue, 1, &si, m.fence));
    CYN_VK(vkWaitForFences(m.device, 1, &m.fence, VK_TRUE, UINT64_MAX));
    if (m.timestampCount > 0) {
        // Timestamps are written contiguously from index 0 by the callers.
        CYN_VK(vkGetQueryPoolResults(m.device, m.queryPool, 0, m.timestampCount, m.timestampCount * sizeof(u64),
                                     m.timestamps.data(), sizeof(u64), VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT));
    }
    return Status::ok();
}

f64 VulkanRunner::elapsedMs(u32 beginIndex, u32 endIndex) const {
    const Impl& m = *impl_;
    if (beginIndex >= m.timestamps.size() || endIndex >= m.timestamps.size()) {
        return 0.0;
    }
    return static_cast<f64>(m.timestamps[endIndex] - m.timestamps[beginIndex]) * m.info.timestampPeriodNs * 1e-6;
}

} // namespace cynebyr::vkr
