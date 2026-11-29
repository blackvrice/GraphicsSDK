#include "VulkanFrameSlots.hpp"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <iomanip>
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace {

using namespace gfx::frame_slots_experiment;

constexpr std::uint32_t kWidth = 257;
constexpr std::uint32_t kHeight = 129;

struct Counters {
    std::uint64_t assertions{};
    std::uint64_t rejections{};
    std::uint64_t bytesVerified{};
    std::uint64_t framesVerified{};
};

void check(bool cond, const std::string& msg, Counters& c) {
    if (!cond) throw std::runtime_error(msg);
    ++c.assertions;
}

FrameExpectation frameColor(std::uint64_t frameIdx) {
    return FrameExpectation{
        frameIdx,
        {
            static_cast<std::uint8_t>((frameIdx * 37u + 13u) & 0xFFu),
            static_cast<std::uint8_t>((frameIdx * 73u + 59u) & 0xFFu),
            static_cast<std::uint8_t>((frameIdx * 109u + 197u) & 0xFFu),
            255u
        }
    };
}

struct VulkanRuntime {
    HMODULE module{};
    PFN_vkGetInstanceProcAddr getInstanceProcAddr{};
    PFN_vkEnumerateInstanceLayerProperties enumerateInstanceLayerProperties{};
    PFN_vkCreateInstance createInstance{};
    PFN_vkDestroyInstance destroyInstance{};
    PFN_vkEnumeratePhysicalDevices enumeratePhysicalDevices{};
    PFN_vkGetPhysicalDeviceProperties getPhysicalDeviceProperties{};
    PFN_vkGetPhysicalDeviceMemoryProperties getPhysicalDeviceMemoryProperties{};
    PFN_vkGetPhysicalDeviceQueueFamilyProperties getPhysicalDeviceQueueFamilyProperties{};
    PFN_vkCreateDevice createDevice{};
    PFN_vkGetDeviceProcAddr getDeviceProcAddr{};
    PFN_vkCreateDebugUtilsMessengerEXT createDebugMessenger{};
    PFN_vkDestroyDebugUtilsMessengerEXT destroyDebugMessenger{};

    VkInstance instance{VK_NULL_HANDLE};
    VkDebugUtilsMessengerEXT messenger{VK_NULL_HANDLE};
    std::atomic<std::uint64_t> validationErrors{0};
    bool validationEnabled{false};

    static VKAPI_ATTR VkBool32 VKAPI_CALL debugCallback(
        VkDebugUtilsMessageSeverityFlagBitsEXT severity,
        VkDebugUtilsMessageTypeFlagsEXT,
        const VkDebugUtilsMessengerCallbackDataEXT* data,
        void* userData) {
        auto* self = static_cast<VulkanRuntime*>(userData);
        if (severity >= VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT) {
            self->validationErrors.fetch_add(1, std::memory_order_relaxed);
            std::cerr << "[VVL ERROR] " << (data && data->pMessage ? data->pMessage : "(null)") << "\n";
        }
        return VK_FALSE;
    }

    explicit VulkanRuntime(bool enableValidation) : validationEnabled(enableValidation) {
        module = LoadLibraryA("vulkan-1.dll");
        if (!module) throw std::runtime_error("Failed to load vulkan-1.dll");
        getInstanceProcAddr = reinterpret_cast<PFN_vkGetInstanceProcAddr>(
            GetProcAddress(module, "vkGetInstanceProcAddr"));
        auto loadGlobal = [&](const char* name) {
            auto p = getInstanceProcAddr(VK_NULL_HANDLE, name);
            if (!p) throw std::runtime_error(std::string("Missing global proc: ") + name);
            return p;
        };
        enumerateInstanceLayerProperties = reinterpret_cast<PFN_vkEnumerateInstanceLayerProperties>(loadGlobal("vkEnumerateInstanceLayerProperties"));
        createInstance = reinterpret_cast<PFN_vkCreateInstance>(loadGlobal("vkCreateInstance"));

        std::vector<const char*> layers, exts;
        if (validationEnabled) {
            std::uint32_t cnt = 0;
            enumerateInstanceLayerProperties(&cnt, nullptr);
            std::vector<VkLayerProperties> props(cnt);
            enumerateInstanceLayerProperties(&cnt, props.data());
            bool found = false;
            for (const auto& lp : props) {
                if (std::string_view(lp.layerName) == "VK_LAYER_KHRONOS_validation") { found = true; break; }
            }
            if (!found) throw std::runtime_error("VK_LAYER_KHRONOS_validation not found");
            layers.push_back("VK_LAYER_KHRONOS_validation");
            exts.push_back(VK_EXT_DEBUG_UTILS_EXTENSION_NAME);
        }

        VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
        app.pApplicationName = "gfx_vulkan_frame_slots_candidate";
        app.apiVersion = VK_API_VERSION_1_1;

        VkValidationFeatureEnableEXT enables[] = {VK_VALIDATION_FEATURE_ENABLE_SYNCHRONIZATION_VALIDATION_EXT};
        VkValidationFeaturesEXT vf{VK_STRUCTURE_TYPE_VALIDATION_FEATURES_EXT};
        vf.enabledValidationFeatureCount = 1;
        vf.pEnabledValidationFeatures = enables;

        VkInstanceCreateInfo ici{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
        ici.pApplicationInfo = &app;
        ici.enabledLayerCount = static_cast<std::uint32_t>(layers.size());
        ici.ppEnabledLayerNames = layers.data();
        ici.enabledExtensionCount = static_cast<std::uint32_t>(exts.size());
        ici.ppEnabledExtensionNames = exts.data();
        if (validationEnabled) ici.pNext = &vf;

        if (createInstance(&ici, nullptr, &instance) != VK_SUCCESS) throw std::runtime_error("vkCreateInstance failed");

        auto loadInst = [&](const char* name) {
            auto p = getInstanceProcAddr(instance, name);
            if (!p) throw std::runtime_error(std::string("Missing inst proc: ") + name);
            return p;
        };
        destroyInstance = reinterpret_cast<PFN_vkDestroyInstance>(loadInst("vkDestroyInstance"));
        enumeratePhysicalDevices = reinterpret_cast<PFN_vkEnumeratePhysicalDevices>(loadInst("vkEnumeratePhysicalDevices"));
        getPhysicalDeviceProperties = reinterpret_cast<PFN_vkGetPhysicalDeviceProperties>(loadInst("vkGetPhysicalDeviceProperties"));
        getPhysicalDeviceMemoryProperties = reinterpret_cast<PFN_vkGetPhysicalDeviceMemoryProperties>(loadInst("vkGetPhysicalDeviceMemoryProperties"));
        getPhysicalDeviceQueueFamilyProperties = reinterpret_cast<PFN_vkGetPhysicalDeviceQueueFamilyProperties>(loadInst("vkGetPhysicalDeviceQueueFamilyProperties"));
        createDevice = reinterpret_cast<PFN_vkCreateDevice>(loadInst("vkCreateDevice"));
        getDeviceProcAddr = reinterpret_cast<PFN_vkGetDeviceProcAddr>(loadInst("vkGetDeviceProcAddr"));

        if (validationEnabled) {
            createDebugMessenger = reinterpret_cast<PFN_vkCreateDebugUtilsMessengerEXT>(loadInst("vkCreateDebugUtilsMessengerEXT"));
            destroyDebugMessenger = reinterpret_cast<PFN_vkDestroyDebugUtilsMessengerEXT>(loadInst("vkDestroyDebugUtilsMessengerEXT"));
            VkDebugUtilsMessengerCreateInfoEXT mci{VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT};
            mci.messageSeverity = VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT;
            mci.messageType = VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT |
                              VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT |
                              VK_DEBUG_UTILS_MESSAGE_TYPE_PERFORMANCE_BIT_EXT;
            mci.pfnUserCallback = debugCallback;
            mci.pUserData = this;
            if (createDebugMessenger(instance, &mci, nullptr, &messenger) != VK_SUCCESS) {
                throw std::runtime_error("vkCreateDebugUtilsMessengerEXT failed");
            }
        }
    }

    ~VulkanRuntime() {
        if (messenger && destroyDebugMessenger) destroyDebugMessenger(instance, messenger, nullptr);
        if (instance && destroyInstance) destroyInstance(instance, nullptr);
        if (module) FreeLibrary(module);
    }
};

struct DeviceContext {
    VkPhysicalDeviceProperties props{};
    VkPhysicalDeviceMemoryProperties memProps{};
    std::uint32_t queueFamily{UINT32_MAX};
    VkDevice device{VK_NULL_HANDLE};
    VkQueue queue{VK_NULL_HANDLE};
    VulkanSlotDispatch vk{};
    PFN_vkDestroyDevice destroyDevice{};
    PFN_vkGetDeviceQueue getDeviceQueue{};
    PFN_vkDeviceWaitIdle deviceWaitIdle{};

    DeviceContext(VulkanRuntime& rt, VkPhysicalDevice phys) {
        rt.getPhysicalDeviceProperties(phys, &props);
        rt.getPhysicalDeviceMemoryProperties(phys, &memProps);
        std::uint32_t qCount = 0;
        rt.getPhysicalDeviceQueueFamilyProperties(phys, &qCount, nullptr);
        std::vector<VkQueueFamilyProperties> qProps(qCount);
        rt.getPhysicalDeviceQueueFamilyProperties(phys, &qCount, qProps.data());
        for (std::uint32_t i = 0; i < qCount; ++i) {
            if (qProps[i].queueCount > 0 && (qProps[i].queueFlags & VK_QUEUE_GRAPHICS_BIT)) {
                queueFamily = i;
                break;
            }
        }
        if (queueFamily == UINT32_MAX) throw std::runtime_error("No graphics queue family");
        float prio = 1.0f;
        VkDeviceQueueCreateInfo qci{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
        qci.queueFamilyIndex = queueFamily;
        qci.queueCount = 1;
        qci.pQueuePriorities = &prio;
        VkDeviceCreateInfo dci{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
        dci.queueCreateInfoCount = 1;
        dci.pQueueCreateInfos = &qci;
        if (rt.createDevice(phys, &dci, nullptr, &device) != VK_SUCCESS) throw std::runtime_error("vkCreateDevice failed");

        auto load = [&](const char* name) {
            auto p = rt.getDeviceProcAddr(device, name);
            if (!p) throw std::runtime_error(std::string("Missing dev proc: ") + name);
            return p;
        };
        vk.createCommandPool = reinterpret_cast<PFN_vkCreateCommandPool>(load("vkCreateCommandPool"));
        vk.destroyCommandPool = reinterpret_cast<PFN_vkDestroyCommandPool>(load("vkDestroyCommandPool"));
        vk.resetCommandPool = reinterpret_cast<PFN_vkResetCommandPool>(load("vkResetCommandPool"));
        vk.allocateCommandBuffers = reinterpret_cast<PFN_vkAllocateCommandBuffers>(load("vkAllocateCommandBuffers"));
        vk.freeCommandBuffers = reinterpret_cast<PFN_vkFreeCommandBuffers>(load("vkFreeCommandBuffers"));
        vk.beginCommandBuffer = reinterpret_cast<PFN_vkBeginCommandBuffer>(load("vkBeginCommandBuffer"));
        vk.endCommandBuffer = reinterpret_cast<PFN_vkEndCommandBuffer>(load("vkEndCommandBuffer"));
        vk.createFence = reinterpret_cast<PFN_vkCreateFence>(load("vkCreateFence"));
        vk.destroyFence = reinterpret_cast<PFN_vkDestroyFence>(load("vkDestroyFence"));
        vk.waitForFences = reinterpret_cast<PFN_vkWaitForFences>(load("vkWaitForFences"));
        vk.resetFences = reinterpret_cast<PFN_vkResetFences>(load("vkResetFences"));
        vk.createImage = reinterpret_cast<PFN_vkCreateImage>(load("vkCreateImage"));
        vk.destroyImage = reinterpret_cast<PFN_vkDestroyImage>(load("vkDestroyImage"));
        vk.getImageMemoryRequirements = reinterpret_cast<PFN_vkGetImageMemoryRequirements>(load("vkGetImageMemoryRequirements"));
        vk.bindImageMemory = reinterpret_cast<PFN_vkBindImageMemory>(load("vkBindImageMemory"));
        vk.createBuffer = reinterpret_cast<PFN_vkCreateBuffer>(load("vkCreateBuffer"));
        vk.destroyBuffer = reinterpret_cast<PFN_vkDestroyBuffer>(load("vkDestroyBuffer"));
        vk.getBufferMemoryRequirements = reinterpret_cast<PFN_vkGetBufferMemoryRequirements>(load("vkGetBufferMemoryRequirements"));
        vk.bindBufferMemory = reinterpret_cast<PFN_vkBindBufferMemory>(load("vkBindBufferMemory"));
        vk.allocateMemory = reinterpret_cast<PFN_vkAllocateMemory>(load("vkAllocateMemory"));
        vk.freeMemory = reinterpret_cast<PFN_vkFreeMemory>(load("vkFreeMemory"));
        vk.mapMemory = reinterpret_cast<PFN_vkMapMemory>(load("vkMapMemory"));
        vk.unmapMemory = reinterpret_cast<PFN_vkUnmapMemory>(load("vkUnmapMemory"));
        vk.invalidateMappedMemoryRanges = reinterpret_cast<PFN_vkInvalidateMappedMemoryRanges>(load("vkInvalidateMappedMemoryRanges"));
        vk.cmdPipelineBarrier = reinterpret_cast<PFN_vkCmdPipelineBarrier>(load("vkCmdPipelineBarrier"));
        vk.cmdClearColorImage = reinterpret_cast<PFN_vkCmdClearColorImage>(load("vkCmdClearColorImage"));
        vk.cmdCopyImageToBuffer = reinterpret_cast<PFN_vkCmdCopyImageToBuffer>(load("vkCmdCopyImageToBuffer"));
        vk.queueSubmit = reinterpret_cast<PFN_vkQueueSubmit>(load("vkQueueSubmit"));

        destroyDevice = reinterpret_cast<PFN_vkDestroyDevice>(load("vkDestroyDevice"));
        getDeviceQueue = reinterpret_cast<PFN_vkGetDeviceQueue>(load("vkGetDeviceQueue"));
        deviceWaitIdle = reinterpret_cast<PFN_vkDeviceWaitIdle>(load("vkDeviceWaitIdle"));
        getDeviceQueue(device, queueFamily, 0, &queue);
    }

    ~DeviceContext() {
        if (device) {
            deviceWaitIdle(device);
            destroyDevice(device, nullptr);
        }
    }
};

void runCorrectnessAndLifetimeSuite(DeviceContext& ctx, Counters& c) {
    // 1. 슬롯 1, 2, 4 각각에 대해 P6-OPT-11 동일 프레임(257x129 RGBA8) 13프레임 전체 픽셀 검증 + 계약 경계 확인.
    for (std::uint32_t slotCount : {1u, 2u, 4u}) {
        VulkanFrameSlotRing ring(ctx.device, ctx.memProps, ctx.queueFamily, ctx.vk, slotCount, kWidth, kHeight);
        // 미제출 슬롯 wait 거부 확인.
        std::uint64_t dummyBytes = 0;
        auto badWait = ring.waitAndRetireSlot(0, true, dummyBytes);
        check(!badWait && badWait.error() == SlotError::slotNotSubmitted, "Reject wait on idle slot", c);
        ++c.rejections;

        constexpr std::uint64_t kFrames = 13;
        for (std::uint64_t f = 0; f < kFrames; ++f) {
            const std::uint32_t slot = static_cast<std::uint32_t>(f % slotCount);
            if (ring.isSlotInFlight(slot)) {
                // in-flight 슬롯 조기 재기록 거부 확인 (첫 순환 1회).
                if (f == slotCount) {
                    auto earlyRec = ring.recordFrame(slot, frameColor(f));
                    check(!earlyRec && earlyRec.error() == SlotError::slotInFlight, "Reject record on in-flight slot", c);
                    ++c.rejections;
                }
                auto retired = ring.waitAndRetireSlot(slot, true, c.bytesVerified);
                check(retired.has_value() && *retired, "Full-pixel RGBA8 match on slot reuse", c);
                ++c.framesVerified;
            }
            check(ring.recordFrame(slot, frameColor(f)).has_value(), "recordFrame", c);
            check(ring.submitSlot(slot, ctx.queue).has_value(), "submitSlot", c);
        }

        // 남은 in-flight 슬롯 제출 순서대로 drain.
        const std::uint64_t firstRemaining = (kFrames >= slotCount) ? (kFrames - slotCount) : 0;
        for (std::uint64_t f = firstRemaining; f < kFrames; ++f) {
            const std::uint32_t slot = static_cast<std::uint32_t>(f % slotCount);
            auto retired = ring.waitAndRetireSlot(slot, true, c.bytesVerified);
            check(retired.has_value() && *retired, "Full-pixel RGBA8 match on final drain", c);
            ++c.framesVerified;
        }

        const auto& st = ring.stats();
        check(st.currentOutstanding == 0, "Zero outstanding after drain", c);
        check(st.maxOutstanding == slotCount, "Observed exact maxOutstanding == slotCount", c);
        check(st.framesSubmitted == kFrames && st.framesRetired == kFrames, "Exact submit/retire count", c);
        check(st.poolResets == kFrames && st.fenceWaits == kFrames, "Exact pool reset & fence wait count", c);

        ring.retire();
        auto afterRetire = ring.recordFrame(0, frameColor(99));
        check(!afterRetire && afterRetire.error() == SlotError::retired, "Reject record after retire", c);
        ++c.rejections;
        check(ring.stats().nativeAllocCalls == ring.stats().nativeFreeCalls, "Exact alloc == free after retire", c);
    }
    std::cout << "  [" << ctx.props.deviceName << "] slots 1/2/4 full-pixel & lifetime suite PASS\n";
}

double median(std::vector<double> v) {
    std::sort(v.begin(), v.end());
    const std::size_t n = v.size();
    return (n % 2 == 1) ? v[n / 2] : 0.5 * (v[n / 2 - 1] + v[n / 2]);
}

void runBenchmark(DeviceContext& ctx) {
    using Clock = std::chrono::steady_clock;
    auto us = [](auto dt) { return std::chrono::duration<double, std::micro>(dt).count(); };
    auto ms = [](auto dt) { return std::chrono::duration<double, std::milli>(dt).count(); };

    constexpr std::uint64_t kWarmup = 13;
    constexpr std::uint64_t kMeasure = 121;

    std::cout << "=== Frame-Slots Benchmark GPU: " << ctx.props.deviceName << " ===\n";
    std::cout << std::fixed << std::setprecision(2);

    for (std::uint32_t slotCount : {1u, 2u, 4u}) {
        VulkanFrameSlotRing ring(ctx.device, ctx.memProps, ctx.queueFamily, ctx.vk, slotCount, kWidth, kHeight);
        std::uint64_t verifiedBytes = 0;

        // 13프레임 워밍업 + drain.
        for (std::uint64_t f = 0; f < kWarmup; ++f) {
            const std::uint32_t slot = static_cast<std::uint32_t>(f % slotCount);
            if (ring.isSlotInFlight(slot)) {
                auto ok = ring.waitAndRetireSlot(slot, true, verifiedBytes);
                if (!ok || !*ok) throw std::runtime_error("Warmup pixel mismatch");
            }
            if (!ring.recordFrame(slot, frameColor(f)) || !ring.submitSlot(slot, ctx.queue)) {
                throw std::runtime_error("Warmup record/submit failed");
            }
        }
        for (std::uint64_t f = kWarmup - std::min<std::uint64_t>(kWarmup, slotCount); f < kWarmup; ++f) {
            auto ok = ring.waitAndRetireSlot(static_cast<std::uint32_t>(f % slotCount), true, verifiedBytes);
            if (!ok || !*ok) throw std::runtime_error("Warmup drain mismatch");
        }

        std::vector<double> recUs, subUs, waitVerifyUs;
        recUs.reserve(kMeasure);
        subUs.reserve(kMeasure);
        waitVerifyUs.reserve(kMeasure);

        const std::uint64_t baseAlloc = ring.stats().nativeAllocCalls;
        const auto tTotal0 = Clock::now();
        for (std::uint64_t f = 0; f < kMeasure; ++f) {
            const std::uint32_t slot = static_cast<std::uint32_t>(f % slotCount);
            if (ring.isSlotInFlight(slot)) {
                const auto tw0 = Clock::now();
                auto ok = ring.waitAndRetireSlot(slot, true, verifiedBytes);
                const auto tw1 = Clock::now();
                if (!ok || !*ok) throw std::runtime_error("Measure pixel mismatch");
                waitVerifyUs.push_back(us(tw1 - tw0));
            }
            const auto tr0 = Clock::now();
            if (!ring.recordFrame(slot, frameColor(kWarmup + f))) throw std::runtime_error("recordFrame failed");
            const auto tr1 = Clock::now();
            if (!ring.submitSlot(slot, ctx.queue)) throw std::runtime_error("submitSlot failed");
            const auto ts1 = Clock::now();
            recUs.push_back(us(tr1 - tr0));
            subUs.push_back(us(ts1 - tr1));
        }
        for (std::uint64_t f = kMeasure - slotCount; f < kMeasure; ++f) {
            const auto tw0 = Clock::now();
            auto ok = ring.waitAndRetireSlot(static_cast<std::uint32_t>(f % slotCount), true, verifiedBytes);
            const auto tw1 = Clock::now();
            if (!ok || !*ok) throw std::runtime_error("Final drain pixel mismatch");
            waitVerifyUs.push_back(us(tw1 - tw0));
        }
        const auto tTotal1 = Clock::now();
        const std::uint64_t perFrameAllocs = ring.stats().nativeAllocCalls - baseAlloc;

        std::cout << "  slots=" << slotCount
                  << " total_121f_ms=" << ms(tTotal1 - tTotal0)
                  << " record_us=" << median(recUs)
                  << " submit_us=" << median(subUs)
                  << " wait_verify_us=" << median(waitVerifyUs)
                  << " per_frame_allocs=" << perFrameAllocs
                  << " device_kib=" << (static_cast<double>(ring.stats().totalDeviceBytes) / 1024.0)
                  << "\n";
        ring.retire();
    }
}

} // namespace

int main(int argc, char** argv) {
    bool validation = false;
    bool benchmark = false;
    for (int i = 1; i < argc; ++i) {
        const std::string_view arg(argv[i]);
        if (arg == "--validation") validation = true;
        else if (arg == "--benchmark") benchmark = true;
    }

    try {
        VulkanRuntime rt(validation);
        std::uint32_t devCount = 0;
        rt.enumeratePhysicalDevices(rt.instance, &devCount, nullptr);
        std::vector<VkPhysicalDevice> physDevices(devCount);
        rt.enumeratePhysicalDevices(rt.instance, &devCount, physDevices.data());

        Counters counters{};
        std::uint32_t gpus = 0;
        for (VkPhysicalDevice phys : physDevices) {
            VkPhysicalDeviceProperties props{};
            rt.getPhysicalDeviceProperties(phys, &props);
            if (props.deviceType == VK_PHYSICAL_DEVICE_TYPE_CPU) continue;

            DeviceContext ctx(rt, phys);
            if (benchmark) runBenchmark(ctx);
            else runCorrectnessAndLifetimeSuite(ctx, counters);
            ++gpus;
        }
        if (gpus == 0) {
            std::cerr << "FAIL: No physical Vulkan GPU found\n";
            return 1;
        }
        if (validation) {
            const auto errs = rt.validationErrors.load(std::memory_order_relaxed);
            if (errs != 0) {
                std::cerr << "FAIL: validationErrors=" << errs << "\n";
                return 1;
            }
            std::cout << "PASS validationErrorCount=0\n";
        }
        if (!benchmark) {
            std::cout << "PASS vulkan_frame_slots_candidate: gpus=" << gpus
                      << " frames=" << counters.framesVerified
                      << " assertions=" << counters.assertions
                      << " rejections=" << counters.rejections
                      << " bytesVerified=" << counters.bytesVerified << "\n";
        }
        return 0;
    } catch (const std::exception& e) {
        std::cerr << "FAIL: " << e.what() << "\n";
        return 1;
    }
}
