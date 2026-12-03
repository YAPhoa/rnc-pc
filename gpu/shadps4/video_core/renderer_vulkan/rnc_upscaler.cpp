// SPDX-FileCopyrightText: Copyright 2026 IFreemz
// SPDX-FileCopyrightText: Copyright 2026 the rnc-pc contributors
// SPDX-License-Identifier: GPL-2.0-or-later
// rnc: temporal upscaler backends and the per-frame state (rnc_upscaler.h). The ffx-api wrapper
// follows eFMann/shadPS4-Bloodborne-DLSS-FSR vk_fsr_upscaler.cpp (GPL-2.0-or-later).

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <fstream>
#include <charconv>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cctype>
#include <mutex>
#include <deque>
#include <optional>
#include <span>
#include <string_view>
#include <vector>

#ifdef _WIN32
#include <windows.h>
#else
#include <dlfcn.h>
#endif

#include <fmt/format.h>

#include "common/logging/log.h"
#include "common/path_util.h"
#include "rnc_display_page.h"
#include "rnc_settings.h"
#include "rnc_sharpen.h"
#include "rnc_upscaler_math.h"
#include "rnc_upscaler_state.h"
#include "shader_recompiler/runtime_info.h"
#include "video_core/renderer_vulkan/rnc_sharpen_pass.h"
#include "video_core/renderer_vulkan/rnc_upscaler.h"
#include "video_core/renderer_vulkan/vk_frame_capture.h"
#include "video_core/renderer_vulkan/vk_gpu_profiler.h"
#include "video_core/texture_cache/host_compatibility.h"
#include "video_core/renderer_vulkan/vk_instance.h"
#include "video_core/renderer_vulkan/vk_runtime.h"
#include "video_core/renderer_vulkan/vk_scheduler.h"
#include "video_core/renderer_vulkan/vk_shader_util.h"
#include "video_core/host_shaders/rnc_upscale_prepare_comp.h"
#include "video_core/host_shaders/rnc_upscale_swap_comp.h"
#include "video_core/texture_cache/texture_cache.h"

#ifndef _WIN32
#define __declspec(x) // ffx_api.h marks its declarations dllexport
#endif
#include <ffx_api/ffx_upscale.h>
#include <ffx_api/vk/ffx_api_vk.h>
#ifndef _WIN32
#undef __declspec
#endif

#include "../../../dlss_bridge/rnc_dlss_bridge.h"
#include "../../../fsr4_addon/rnc_fsr4.h"

namespace Vulkan {

namespace RncLibrary {

std::filesystem::path ExecutableDirectory() {
#ifdef _WIN32
    wchar_t path[MAX_PATH];
    const DWORD n = GetModuleFileNameW(nullptr, path, MAX_PATH);
    return n && n < MAX_PATH ? std::filesystem::path{path}.parent_path() : std::filesystem::path{};
#else
    std::error_code ec;
    return std::filesystem::read_symlink("/proc/self/exe", ec).parent_path();
#endif
}

void* Load(const std::filesystem::path& path) {
#ifdef _WIN32
    return reinterpret_cast<void*>(LoadLibraryExW(
        path.c_str(), nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS));
#else
    return dlopen(path.c_str(), RTLD_NOW | RTLD_LOCAL);
#endif
}

void* Find(void* library, const char* name) {
    if (!library) return nullptr;
#ifdef _WIN32
    return reinterpret_cast<void*>(GetProcAddress(static_cast<HMODULE>(library), name));
#else
    return dlsym(library, name);
#endif
}

void Free(void* library) {
    if (!library) return;
#ifdef _WIN32
    FreeLibrary(static_cast<HMODULE>(library));
#else
    dlclose(library);
#endif
}

} // namespace RncLibrary

namespace {

// The upscaler's lines go to stdout in the runner's style, whatever the GPU log level.
template <typename... Args>
void Say(fmt::format_string<Args...> format, Args&&... args) {
    std::printf("Upscaler: %s\n", fmt::format(format, std::forward<Args>(args)...).c_str());
    std::fflush(stdout);
}

#ifdef _WIN32
constexpr char Fsr3Name[] = "amd_fidelityfx_vk.dll";
constexpr char AmdFsrLoader[] = "amd_fidelityfx_loader_vk.dll";
constexpr char Fsr4AddonName[] = "rnc_fsr4.dll";
constexpr char DlssBridgeName[] = "rnc_dlss.dll";
#else
constexpr char Fsr3Name[] = "libamd_fidelityfx_vk.so";
// AMD ships no Linux runtime of the FSR SDK 2.x: ffx-vk-linux
// (third_party/ffx-vk-linux) exports ffx-api and runs the SDK's Windows DLLs from its own folder.
constexpr char AmdFsrLoader[] = "libffx_vk_linux.so";
constexpr char Fsr4AddonName[] = "rnc_fsr4.so";
constexpr char DlssBridgeName[] = "rnc_dlss.so";
#endif
// The FSR SDK 2.4.0 DLLs in amd_fsr/ (tools/fetch_amd_fsr.py; on Windows the first is AmdFsrLoader).
constexpr std::array<const char*, 2> AmdFsrDlls{"amd_fidelityfx_loader_vk.dll", "amd_fidelityfx_upscaler_vk.dll"};

void FfxMessage(uint32_t type, const wchar_t* message) {
    const auto text = std::filesystem::path{message}.string();
    Say("FSR {}: {}", type == FFX_API_MESSAGE_TYPE_ERROR ? "error" : "warning", text);
}

VKAPI_ATTR VkResult VKAPI_CALL NoObjectName(VkDevice, const VkDebugUtilsObjectNameInfoEXT*) {
    return VK_SUCCESS;
}
VKAPI_ATTR void VKAPI_CALL NoLabel(VkCommandBuffer, const VkDebugUtilsLabelEXT*) {}
VKAPI_ATTR void VKAPI_CALL NoLabelEnd(VkCommandBuffer) {}
VKAPI_ATTR void VKAPI_CALL NoMarker(VkCommandBuffer, VkPipelineStageFlagBits, VkBuffer, VkDeviceSize,
                                    uint32_t) {}
VKAPI_ATTR void VKAPI_CALL NoMarker2(VkCommandBuffer, VkPipelineStageFlags2, VkBuffer, VkDeviceSize,
                                     uint32_t) {}

// The FidelityFX backend looks functions up by extension name and calls some without checking:
// the core name stands in for a missing KHR/EXT one, debug labels and AMD buffer markers get
// no-ops when the device lacks them (as eFMann's fork does).
VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL DeviceProcAddr(VkDevice device, const char* name) {
    const auto get = VULKAN_HPP_DEFAULT_DISPATCHER.vkGetDeviceProcAddr;
    if (auto function = get(device, name)) return function;
    const std::string_view view{name};
    for (const std::string_view suffix : {"KHR", "EXT"}) {
        if (view.ends_with(suffix)) {
            const std::string core{view.substr(0, view.size() - suffix.size())};
            if (auto function = get(device, core.c_str())) return function;
        }
    }
    if (view == "vkSetDebugUtilsObjectNameEXT") return reinterpret_cast<PFN_vkVoidFunction>(&NoObjectName);
    if (view == "vkCmdBeginDebugUtilsLabelEXT" || view == "vkCmdInsertDebugUtilsLabelEXT")
        return reinterpret_cast<PFN_vkVoidFunction>(&NoLabel);
    if (view == "vkCmdEndDebugUtilsLabelEXT") return reinterpret_cast<PFN_vkVoidFunction>(&NoLabelEnd);
    if (view == "vkCmdWriteBufferMarkerAMD") return reinterpret_cast<PFN_vkVoidFunction>(&NoMarker);
    if (view == "vkCmdWriteBufferMarker2AMD") return reinterpret_cast<PFN_vkVoidFunction>(&NoMarker2);
    // AMD FSR SDK 2.x asks for AMD's driver provider on every GPU; elsewhere it uses its own.
    if (view == "vkUpdateFfxApiProviderAMD") return nullptr;
    Say("FSR asked for Vulkan function {}, which the device lacks", name);
    return nullptr;
}

uint32_t SurfaceFormat(vk::Format format) {
    switch (format) {
    case vk::Format::eR8G8B8A8Unorm:
        return FFX_API_SURFACE_FORMAT_R8G8B8A8_UNORM;
    case vk::Format::eA2B10G10R10UnormPack32:
        return FFX_API_SURFACE_FORMAT_R10G10B10A2_UNORM;
    case vk::Format::eB10G11R11UfloatPack32:
        return FFX_API_SURFACE_FORMAT_R11G11B10_FLOAT;
    case vk::Format::eR32Sfloat:
    case vk::Format::eD32Sfloat:
        return FFX_API_SURFACE_FORMAT_R32_FLOAT;
    case vk::Format::eR16G16Sfloat:
        return FFX_API_SURFACE_FORMAT_R16G16_FLOAT;
    case vk::Format::eR16G16B16A16Sfloat:
        return FFX_API_SURFACE_FORMAT_R16G16B16A16_FLOAT;
    default:
        return FFX_API_SURFACE_FORMAT_UNKNOWN;
    }
}

FfxApiResource ToFfx(const UpscaleImage& image, bool writable) {
    FfxApiResource result{};
    result.resource = reinterpret_cast<void*>(static_cast<VkImage>(image.image));
    result.description.type = FFX_API_RESOURCE_TYPE_TEXTURE2D;
    result.description.format = SurfaceFormat(image.format);
    result.description.width = image.extent.width;
    result.description.height = image.extent.height;
    result.description.depth = 1;
    result.description.mipCount = 1;
    result.description.usage = writable ? FFX_API_RESOURCE_USAGE_UAV : FFX_API_RESOURCE_USAGE_READ_ONLY;
    result.state = writable ? FFX_API_RESOURCE_STATE_UNORDERED_ACCESS : FFX_API_RESOURCE_STATE_COMPUTE_READ;
    return result;
}

// Records with `record` into a command buffer of its own and waits for it on the graphics queue.
template <typename F>
bool SubmitAndWait(const Instance& instance, F&& record) {
    const vk::Device device = instance.GetDevice();
    auto [pr, pool] = device.createCommandPool({.flags = vk::CommandPoolCreateFlagBits::eTransient,
                                                .queueFamilyIndex = instance.GetGraphicsQueueFamilyIndex()});
    if (pr != vk::Result::eSuccess) return false;
    auto [ar, buffers] = device.allocateCommandBuffers(
        {.commandPool = pool, .level = vk::CommandBufferLevel::ePrimary, .commandBufferCount = 1});
    auto [fr, fence] = device.createFence({});
    bool ok = ar == vk::Result::eSuccess && fr == vk::Result::eSuccess;
    const vk::CommandBuffer cmd = ok ? buffers[0] : vk::CommandBuffer{};
    ok = ok && cmd.begin({.flags = vk::CommandBufferUsageFlagBits::eOneTimeSubmit}) == vk::Result::eSuccess;
    ok = ok && record(cmd);
    ok = ok && cmd.end() == vk::Result::eSuccess;
    if (ok) {
        const vk::SubmitInfo submit{.commandBufferCount = 1, .pCommandBuffers = &cmd};
        {
            std::scoped_lock lock{Scheduler::submit_mutex};
            ok = instance.GetGraphicsQueue().submit(submit, fence) == vk::Result::eSuccess;
        }
        ok = ok && device.waitForFences(fence, vk::True, UINT64_MAX) == vk::Result::eSuccess;
    }
    if (fr == vk::Result::eSuccess) device.destroyFence(fence);
    device.destroyCommandPool(pool);
    return ok;
}

// A device-local 2D image with a view, for a backend's probe (FfxBackend::Probe); empty on failure.
struct ProbeImage {
    vk::Device device;
    vk::Image image;
    vk::DeviceMemory memory;
    vk::ImageView view;
    vk::Format format;
    vk::Extent2D extent;
    ProbeImage(const Instance& instance, vk::Extent2D size, vk::Format f, vk::ImageUsageFlags usage)
        : device{instance.GetDevice()}, format{f}, extent{size} {
        auto [r, img] = device.createImage({.imageType = vk::ImageType::e2D, .format = f,
                                            .extent = {size.width, size.height, 1}, .mipLevels = 1,
                                            .arrayLayers = 1, .samples = vk::SampleCountFlagBits::e1,
                                            .tiling = vk::ImageTiling::eOptimal, .usage = usage});
        if (r != vk::Result::eSuccess) return;
        image = img;
        const auto req = device.getImageMemoryRequirements(image);
        const auto props = instance.GetPhysicalDevice().getMemoryProperties();
        u32 type = ~0u;
        for (u32 i = 0; i < props.memoryTypeCount && type == ~0u; ++i) {
            if ((req.memoryTypeBits >> i & 1) &&
                (props.memoryTypes[i].propertyFlags & vk::MemoryPropertyFlagBits::eDeviceLocal))
                type = i;
        }
        if (type == ~0u) return;
        auto [mr, m] = device.allocateMemory({.allocationSize = req.size, .memoryTypeIndex = type});
        if (mr != vk::Result::eSuccess) return;
        memory = m;
        if (device.bindImageMemory(image, memory, 0) != vk::Result::eSuccess) return;
        auto [vr, v] = device.createImageView({.image = image, .viewType = vk::ImageViewType::e2D, .format = f,
                                               .subresourceRange = {vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1}});
        if (vr == vk::Result::eSuccess) view = v;
    }
    ~ProbeImage() {
        if (view) device.destroyImageView(view);
        if (image) device.destroyImage(image);
        if (memory) device.freeMemory(memory);
    }
    explicit operator bool() const {
        return bool(view);
    }
};

// AMD FSR SDK 2.x numbers the Vulkan backend description FFX_API_MAKE_BACKEND_SUB_ID(VK, 0x03)
// and wants the upscaler API version chained (eFMann's fork: SDK 2.4.0, upscaler 4.1.2).
constexpr ffxStructType_t AmdFsrBackendVkType = 0x01000003u;
struct AmdFsrUpscaleVersionDesc {
    ffxCreateContextDescHeader header;
    uint32_t version;
};
constexpr ffxStructType_t AmdFsrUpscaleVersionType = 0x0001000bu;
constexpr uint32_t AmdFsrUpscalerVersion = (4u << 22) | (1u << 12) | 2u;
struct AmdFsrDeviceContext {
    VkDevice device;
    VkPhysicalDevice physical_device;
    PFN_vkGetDeviceProcAddr device_proc_addr;
};
constexpr u32 AmdVendorId = 0x1002;

// The newest FSR 4 version the AMD runtime offers on this GPU ("4.1.2"); empty when none.
// `offered` lists every upscaler version it has (for the log).
std::string NewestFsr4(PfnFfxQuery query, vk::Device device, vk::PhysicalDevice physical, std::string& offered) {
    AmdFsrDeviceContext context{device, physical, DeviceProcAddr};
    uint64_t count = 0;
    ffxQueryDescGetVersions versions{};
    versions.header.type = FFX_API_QUERY_DESC_TYPE_GET_VERSIONS;
    versions.createDescType = FFX_API_CREATE_CONTEXT_DESC_TYPE_UPSCALE;
    versions.device = &context;
    versions.outputCount = &count;
    if (query(nullptr, &versions.header) != FFX_API_RETURN_OK || count == 0) return {};
    std::vector<uint64_t> ids(count);
    std::vector<const char*> names(count);
    versions.versionIds = ids.data();
    versions.versionNames = names.data();
    if (query(nullptr, &versions.header) != FFX_API_RETURN_OK) return {};
    std::string newest;
    std::array<int, 3> newest_number{};
    for (const char* name : names) {
        if (!name) continue;
        const std::string_view text{name};
        offered += offered.empty() ? std::string{text} : ", " + std::string{text};
        std::array<int, 3> number{};
        size_t at = text.find_first_of("0123456789");
        for (int& part : number) {
            if (at == std::string_view::npos || at >= text.size()) break;
            std::from_chars(text.data() + at, text.data() + text.size(), part);
            at = text.find('.', at);
            at = at == std::string_view::npos ? at : at + 1;
        }
        if (number[0] >= 4 && number > newest_number) {
            newest_number = number;
            newest = fmt::format("{}.{}.{}", number[0], number[1], number[2]);
        }
    }
    return newest;
}

// FSR through ffx-api: FSR 3.1 (Fsr3: our libamd_fidelityfx_vk or AMD's SDK 1.1.4 DLL) or AMD's
// FSR SDK 2.4+ runtime (AmdFsr: FSR 4.1 where AMD offers it on the GPU).
class FfxBackend final : public UpscalerBackend {
public:
    enum class Runtime { Fsr3, AmdFsr };

    static std::unique_ptr<UpscalerBackend> Create(const Instance& instance, Runtime runtime) {
        const auto dir = RncLibrary::ExecutableDirectory();
        const auto path = runtime == Runtime::AmdFsr ? dir / "amd_fsr" / AmdFsrLoader : dir / Fsr3Name;
        const auto gpu = instance.GetPhysicalDevice().getProperties();
        if (runtime == Runtime::AmdFsr) {
            // AMD's runtime runs FSR 4 on AMD GPUs only; RNC_AMD_FSR_ANY_GPU=1 loads it anyway (to
            // check the loader on another GPU: it then offers no FSR 4 and the next one runs).
            const char* any = std::getenv("RNC_AMD_FSR_ANY_GPU");
            if (gpu.vendorID != AmdVendorId && !(any && any[0] == '1')) {
                Say("AMD FSR 4.1: AMD's runtime runs on AMD GPUs only, not on {}", gpu.deviceName.data());
                return {};
            }
            for (const char* dll : AmdFsrDlls) {
                if (!std::filesystem::is_regular_file(dir / "amd_fsr" / dll)) {
                    Say("AMD FSR 4.1: {} not found (python tools/fetch_amd_fsr.py)", (dir / "amd_fsr" / dll).string());
                    return {};
                }
            }
        }
        if (!std::filesystem::is_regular_file(path)) {
            Say("{} not found", path.string());
            return {};
        }
        // AMD FSR 4.1's network by what the device runs (as AMD's driver picks it): FP8 cooperative
        // matrices (RX 9000's network), else INT8 dot products (RX 7000's), else none.
        const char* force_int8 = std::getenv("RNC_AMD_FSR_INT8");
        const bool fp8 = instance.IsFloat8CooperativeMatrixEnabled() && !(force_int8 && force_int8[0] == '1');
        if (runtime == Runtime::AmdFsr && !fp8 && !instance.IsFsr4Capable()) {
            Say("AMD FSR 4.1: this device has neither FP8 cooperative matrices nor what the INT8 network needs (INT8 "
                "dot products, FP16, compute shader derivatives, quad subgroup operations)");
            return {};
        }
        auto b = std::unique_ptr<FfxBackend>{new FfxBackend};
        b->instance = &instance;
        b->network = runtime != Runtime::AmdFsr ? "" : fp8 ? "the GPU's own network" : "INT8 network";
        b->runtime = runtime;
        b->module = RncLibrary::Load(path);
        b->create = RncLibrary::Find<PfnFfxCreateContext>(b->module, "ffxCreateContext");
        b->destroy = RncLibrary::Find<PfnFfxDestroyContext>(b->module, "ffxDestroyContext");
        b->query = RncLibrary::Find<PfnFfxQuery>(b->module, "ffxQuery");
        b->dispatch = RncLibrary::Find<PfnFfxDispatch>(b->module, "ffxDispatch");
        if (!b->create || !b->destroy || !b->query || !b->dispatch) {
            Say("{} could not be loaded or lacks ffx-api", path.string());
            return {};
        }
#ifndef _WIN32
        if (runtime == Runtime::AmdFsr) {
            // ffx-vk-linux loads AMD's DLLs (PE images) into this process before any ffx-api call.
            using LoadFn = int (*)(const char*);
            using ErrorFn = const char* (*)();
            const auto load = RncLibrary::Find<LoadFn>(b->module, "ffxvkLoad");
            const auto error = RncLibrary::Find<ErrorFn>(b->module, "ffxvkError");
            if (!load || load((dir / "amd_fsr").c_str()) != 0) {
                Say("AMD FSR 4.1: ffx-vk-linux could not load AMD's DLLs: {}",
                    !load ? "no ffxvkLoad" : error && error() ? error() : "unknown error");
                return {};
            }
            b->error = error;
            // Without FP8 cooperative matrices on this device (RNC_AMD_FSR_INT8=1 as well), AMD's DLLs are
            // asked for the INT8 network where the GPU's own would be the FP8 one (before their first query).
            using Int8Fn = void (*)(int);
            if (const auto int8 = RncLibrary::Find<Int8Fn>(b->module, "ffxvkFsr4Int8")) int8(!fp8);
        }
#endif
        b->device = instance.GetDevice();
        b->physical = instance.GetPhysicalDevice();
        // Our build learns which optional features the device has (third_party/fidelityfx
        // rnc_ffx_features.cpp); AMD's DLL finds them itself.
        using SetFeatures = void (*)(VkBool32, VkBool32, VkBool32, VkBool32);
        if (const auto set = RncLibrary::Find<SetFeatures>(b->module, "rncFfxSetEnabledFeatures")) {
            set(instance.IsShaderFloat16Enabled(), instance.IsSubgroupSizeControlEnabled(), VK_FALSE,
                instance.IsSynchronization2Enabled());
        }
        if (runtime == Runtime::AmdFsr) {
            std::string offered;
            b->version = NewestFsr4(b->query, b->device, b->physical, offered);
            if (b->version.empty()) {
                // The DLL takes FSR 4 on RX 7000, RX 6000 and 890M-class GPUs (ASIC families 0x91,
                // 0x8F, 0x96); elsewhere it has FSR 3.1.6 only, and our FSR 3.1 runs instead.
                Say("AMD FSR 4.1: AMD's runtime offers no FSR 4 on {} (it offers: {})", gpu.deviceName.data(),
                    offered.empty() ? "nothing" : offered);
                return {};
            }
        }
        b->file = path.filename().string();
        return b;
    }

    ~FfxBackend() override {
        DestroyContext();
        RncLibrary::Free(module);
    }

    std::string Name() const override {
        return runtime == Runtime::AmdFsr ? fmt::format("AMD FSR {} ({}, {})", version, file, network)
                                          : fmt::format("FSR 3.1 ({})", file);
    }

    bool CreateContext(const UpscaleContextDesc& d) override {
        DestroyContext();
        ffxCreateBackendVKDesc backend{};
        backend.header.type =
            runtime == Runtime::AmdFsr ? AmdFsrBackendVkType : FFX_API_CREATE_CONTEXT_DESC_TYPE_BACKEND_VK;
        backend.vkDevice = device;
        backend.vkPhysicalDevice = physical;
        backend.vkDeviceProcAddr = DeviceProcAddr;
        AmdFsrUpscaleVersionDesc version_desc{};
        version_desc.header.type = AmdFsrUpscaleVersionType;
        version_desc.header.pNext = &backend.header;
        version_desc.version = AmdFsrUpscalerVersion;
        ffxCreateContextDescUpscale create{};
        create.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_UPSCALE;
        create.header.pNext = runtime == Runtime::AmdFsr ? &version_desc.header : &backend.header;
        create.flags = (d.hdr ? FFX_UPSCALE_ENABLE_HIGH_DYNAMIC_RANGE : FFX_UPSCALE_ENABLE_NON_LINEAR_COLORSPACE) |
                       (d.depth_inverted ? FFX_UPSCALE_ENABLE_DEPTH_INVERTED : 0u);
        create.maxRenderSize = {d.render.width, d.render.height};
        create.maxUpscaleSize = {d.output.width, d.output.height};
        create.fpMessage = FfxMessage;
        if (const auto result = create_ctx(create); result != FFX_API_RETURN_OK) {
            context = {};
            Say("{} context creation failed (ffx-api {}{})", Name(), result, Why());
            return false;
        }
        desc = d;
        ffxQueryGetProviderVersion provider{};
        provider.header.type = FFX_API_QUERY_DESC_TYPE_GET_PROVIDER_VERSION;
        query(&context, &provider.header);
        Say("{} context {}x{} -> {}x{} ({})", Name(), d.render.width,
                 d.render.height, d.output.width, d.output.height,
                 provider.versionName ? provider.versionName : "unknown version");
        return true;
    }

    void DestroyContext() override {
        if (context) destroy(&context, nullptr);
        context = {};
        desc.reset();
    }
    bool Sharpens() const override {
        return true; // FSR 3.1 and AMD FSR 4.1: enableSharpening + sharpness
    }

    // AMD FSR 4.1 makes its model (its shaders and pipelines) on the first dispatch, and AMD's DLL only
    // asserts when that fails: one upscale here, at 384x216 output, of images that hold nothing, and the
    // context goes. ffx-vk-linux fails the dispatch, its commands left out, when a shader cannot be made.
    bool Probe(const UpscaleContextDesc& d) override {
        if (runtime != Runtime::AmdFsr) return true;
        const vk::Extent2D out_size{384, 216};
        const float ratio = std::max(1.0f, float(d.output.width) / float(std::max(1u, d.render.width)));
        const vk::Extent2D in_size{std::max(1u, u32(out_size.width / ratio)), std::max(1u, u32(out_size.height / ratio))};
        UpscaleContextDesc probe = d;
        probe.render = in_size;
        probe.output = out_size;
        const auto started = std::chrono::steady_clock::now();
        if (!CreateContext(probe)) return false;
        using U = vk::ImageUsageFlagBits;
        const ProbeImage color{*instance, in_size, d.hdr ? vk::Format::eR16G16B16A16Sfloat : vk::Format::eA2B10G10R10UnormPack32,
                               U::eSampled | U::eStorage};
        const ProbeImage depth{*instance, in_size, vk::Format::eR32Sfloat, U::eSampled | U::eStorage};
        const ProbeImage motion{*instance, in_size, vk::Format::eR16G16Sfloat, U::eSampled | U::eStorage};
        const ProbeImage output{*instance, out_size, vk::Format::eR16G16B16A16Sfloat, U::eSampled | U::eStorage};
        bool evaluated = false;
        const bool ran = color && depth && motion && output && SubmitAndWait(*instance, [&](vk::CommandBuffer cmd) {
            const auto to = [](const ProbeImage& i, vk::ImageLayout layout, vk::AccessFlags access) {
                return vk::ImageMemoryBarrier{.srcAccessMask = {}, .dstAccessMask = access, .oldLayout = vk::ImageLayout::eUndefined,
                                              .newLayout = layout, .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                                              .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .image = i.image,
                                              .subresourceRange = {vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1}};
            };
            using L = vk::ImageLayout;
            using A = vk::AccessFlagBits;
            const std::array barriers{to(color, L::eShaderReadOnlyOptimal, A::eShaderRead),
                                      to(depth, L::eShaderReadOnlyOptimal, A::eShaderRead),
                                      to(motion, L::eShaderReadOnlyOptimal, A::eShaderRead),
                                      to(output, L::eGeneral, A::eShaderWrite)};
            cmd.pipelineBarrier(vk::PipelineStageFlagBits::eTopOfPipe, vk::PipelineStageFlagBits::eComputeShader, {}, {}, {},
                                barriers);
            const auto image = [](const ProbeImage& i, vk::ImageLayout layout) {
                return UpscaleImage{i.image, i.view, i.format, i.extent, layout};
            };
            UpscaleFrame f{};
            f.motion_scale_x = float(in_size.width);
            f.motion_scale_y = float(in_size.height);
            f.frame_ms = 16.7f;
            f.near_plane = 1.0f;
            f.far_plane = 0.1f;
            f.fov_y = 1.0f;
            f.reset = true;
            evaluated = Evaluate(cmd, image(color, L::eShaderReadOnlyOptimal), image(depth, L::eShaderReadOnlyOptimal),
                                 image(motion, L::eShaderReadOnlyOptimal), image(output, L::eGeneral), f);
            return true; // (submitted either way: what was recorded before a failure is whole)
        });
        DestroyContext();
        if (!ran || !evaluated) {
            Say("AMD FSR 4.1: the probe upscale failed{}", ran ? "" : " (its images or submission)");
            return false;
        }
        Say("AMD FSR 4.1: probe upscale {}x{} -> {}x{} ran ({} ms, its model made)", in_size.width, in_size.height,
            out_size.width, out_size.height,
            std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - started).count());
        return true;
    }

    bool Broken() const override {
        return broken;
    }

    bool Evaluate(vk::CommandBuffer command, const UpscaleImage& color, const UpscaleImage& depth,
                  const UpscaleImage& motion, const UpscaleImage& output, const UpscaleFrame& f) override {
        if (!context || !desc) return false;
        ffxDispatchDescUpscale d{};
        d.header.type = FFX_API_DISPATCH_DESC_TYPE_UPSCALE;
        d.commandList = static_cast<VkCommandBuffer>(command);
        d.color = ToFfx(color, false);
        d.depth = ToFfx(depth, false);
        d.motionVectors = ToFfx(motion, false);
        d.output = ToFfx(output, true);
        d.jitterOffset = {f.jitter_x, f.jitter_y};
        d.motionVectorScale = {f.motion_scale_x, f.motion_scale_y};
        d.renderSize = {color.extent.width, color.extent.height};
        d.upscaleSize = {output.extent.width, output.extent.height};
        // rnc: setting sharpness: FSR's own RCAS (amount 0..1; FSR maps it to 2 - 2 * amount stops).
        d.enableSharpening = f.sharpness > 0.0f;
        d.sharpness = f.sharpness;
        d.frameTimeDelta = f.frame_ms;
        d.preExposure = 1.0f;
        d.reset = f.reset;
        d.cameraNear = f.near_plane;
        d.cameraFar = f.far_plane;
        d.cameraFovAngleVertical = f.fov_y;
        d.viewSpaceToMetersFactor = 1.0f;
        d.flags = desc->hdr ? 0u : FFX_UPSCALE_FLAG_NON_LINEAR_COLOR_SRGB;
        if (const auto result = dispatch(&context, &d.header); result != FFX_API_RETURN_OK) {
            // ffx-vk-linux fails the dispatch, leaving out its commands, when AMD's shaders cannot be made
            // (FSR 4 makes its model on the first one): the runner falls back (RncUpscaler::Fallback).
            Say("{} dispatch failed (ffx-api {}{})", Name(), result, Why());
            broken = true;
            return false;
        }
        return true;
    }

private:
    FfxBackend() = default;
    ffxReturnCode_t create_ctx(ffxCreateContextDescUpscale& c) {
        return create(&context, &c.header, nullptr);
    }
    /// ffx-vk-linux's reason for the last failure (", ..."), empty without one.
    std::string Why() const {
        const char* text = error ? error() : nullptr;
        return text && text[0] ? fmt::format(": {}", text) : std::string{};
    }

    Runtime runtime{};
    std::string version, file;
    void* module{};
    PfnFfxCreateContext create{};
    PfnFfxDestroyContext destroy{};
    PfnFfxQuery query{};
    PfnFfxDispatch dispatch{};
    const char* (*error)(){}; ///< ffx-vk-linux's ffxvkError (AMD FSR 4.1 on Linux)
    const Instance* instance{};
    std::string network;      ///< AMD FSR 4.1: which network the device's features asked for
    std::atomic<bool> broken{false}; ///< a dispatch failed (ffx-api): every later one does too (Broken)
    vk::Device device;
    vk::PhysicalDevice physical;
    ffxContext context{};
    std::optional<UpscaleContextDesc> desc;
};

} // namespace

std::unique_ptr<UpscalerBackend> CreateFsr3Backend(const Instance& instance) {
    return FfxBackend::Create(instance, FfxBackend::Runtime::Fsr3);
}

std::unique_ptr<UpscalerBackend> CreateAmdFsr4Backend(const Instance& instance) {
    return FfxBackend::Create(instance, FfxBackend::Runtime::AmdFsr);
}

// The FSR 4 add-on (fsr4/rnc_fsr4.{dll,so}, gpu/fsr4_addon): FSR 4's v07 INT8 model through
// FSR-Vulkan. Its passes need INT8 dot products, FP16 and compute shader derivatives (the device
// enables the last only when the add-on is installed: RncUpscalerWantsFsr4). It keeps per-frame
// resources in three frame slots, retired here by GPU tick (after the fork's vk_fsr4_addon.cpp),
// so it records on the GPU thread (Direct).
namespace {
constexpr char Fsr4ModelProbe[] = "fsr4_model_v07_i8_quality_initializers.bin";

std::filesystem::path Fsr4Directory() {
    return RncLibrary::ExecutableDirectory() / "fsr4";
}

// FSR-Vulkan's FfxSurfaceFormat values (they differ from ffx-api 1.1.4's).
uint32_t Fsr4Format(vk::Format format) {
    switch (format) {
    case vk::Format::eR16G16B16A16Sfloat: return 4;
    case vk::Format::eB10G11R11UfloatPack32: return 16; // 1.09's HDR scene
    case vk::Format::eA2B10G10R10UnormPack32: return 17;
    case vk::Format::eR16G16Sfloat: return 18;
    case vk::Format::eR32Sfloat: return 28;
    default: return 0;
    }
}

void Fsr4Log(int, const char* message) {
    Say("{}", message); // the add-on's messages begin with "FSR 4:"
}

class Fsr4AddonBackend final : public UpscalerBackend {
public:
    static std::unique_ptr<UpscalerBackend> Create(const Instance& instance) {
        const auto dir = Fsr4Directory();
        const auto path = dir / Fsr4AddonName;
        if (!std::filesystem::is_regular_file(path)) {
            Say("FSR 4 add-on: {} not found", path.string());
            return {};
        }
        if (!std::filesystem::is_regular_file(dir / Fsr4ModelProbe)) {
            Say("FSR 4 add-on: model files missing in {} (python tools/fetch_fsr4_models.py)", dir.string());
            return {};
        }
        if (!instance.IsFsr4Capable()) {
            Say("FSR 4 add-on: this GPU or driver lacks INT8 dot products, FP16, 8-bit storage or compute "
                "shader derivatives");
            return {};
        }
        auto b = std::unique_ptr<Fsr4AddonBackend>(new Fsr4AddonBackend);
        b->module = RncLibrary::Load(path);
        const auto get_api = RncLibrary::Find<RncFsr4GetApiFn>(b->module, "RncFsr4GetApi");
        b->api = get_api ? get_api() : nullptr;
        if (!b->api || b->api->abi != RNC_FSR4_ABI) {
            Say("FSR 4 add-on {}: {}", path.string(), !b->api ? "not loadable" : "another ABI version");
            return {};
        }
        b->api->Configure(dir.wstring().c_str(), Fsr4Log);
        if (!b->api->Initialize(static_cast<VkPhysicalDevice>(instance.GetPhysicalDevice()),
                                static_cast<VkDevice>(instance.GetDevice()))) {
            Say("FSR 4 add-on: initialisation failed");
            return {};
        }
        return b;
    }
    ~Fsr4AddonBackend() override {
        DestroyContext();
        RncLibrary::Free(module);
    }

    std::string Name() const override {
        return "FSR 4 add-on (v07 INT8 model)";
    }
    bool CreateContext(const UpscaleContextDesc& d) override {
        in_flight.clear();
        const RncFsr4Context c{d.render.width, d.render.height, d.output.width, d.output.height};
        if (!api->CreateContext(&c)) {
            Say("FSR 4 add-on: {}", api->Problem());
            return false;
        }
        hdr = d.hdr;
        return true;
    }
    void DestroyContext() override {
        in_flight.clear();
        if (api) api->ReleaseContext();
    }
    void Attach(Scheduler& scheduler_) override {
        scheduler = &scheduler_;
    }
    bool Direct() const override {
        return true;
    }
    bool Sharpens() const override {
        return true; // the model set's RCAS pass (rcas.spv), as FSR 3.1's
    }
    bool Evaluate(vk::CommandBuffer command, const UpscaleImage& color, const UpscaleImage& depth,
                  const UpscaleImage& motion, const UpscaleImage& output, const UpscaleFrame& f) override {
        if (!scheduler) return false;
        const auto image = [](const UpscaleImage& i) {
            return RncFsr4Image{static_cast<VkImage>(i.image), static_cast<VkImageView>(i.view),
                                static_cast<VkImageLayout>(i.layout), i.extent.width, i.extent.height,
                                Fsr4Format(i.format)};
        };
        const RncFsr4Evaluate e{image(color),     image(depth),     image(motion),  image(output),
                                f.jitter_x,       f.jitter_y,       f.motion_scale_x, f.motion_scale_y,
                                f.frame_ms,       f.near_plane,     f.far_plane,    f.fov_y,
                                f.reset ? 1 : 0,  hdr ? 2 : 0,      f.sharpness};
        Retire();
        const u64 id = next_frame++;
        auto result = api->Evaluate(static_cast<VkCommandBuffer>(command), &e, id);
        // Every slot in use: wait for the oldest frame (rare: three frames in flight).
        while (result == RNC_FSR4_BUSY && !in_flight.empty()) {
            scheduler->Wait(in_flight.front().second);
            Retire();
            result = api->Evaluate(static_cast<VkCommandBuffer>(command), &e, id);
        }
        if (result == RNC_FSR4_OK || result == RNC_FSR4_ABANDONED) in_flight.emplace_back(id, scheduler->CurrentTick());
        return result == RNC_FSR4_OK;
    }

private:
    Fsr4AddonBackend() = default;
    void Retire() {
        while (!in_flight.empty() && scheduler->IsFree(in_flight.front().second)) {
            api->Retire(in_flight.front().first);
            in_flight.pop_front();
        }
    }

    void* module{};
    const RncFsr4Api* api{};
    Scheduler* scheduler{};
    bool hdr = false;
    u64 next_frame = 1;
    std::deque<std::pair<u64, u64>> in_flight; ///< add-on frame id, scheduler tick
};
} // namespace

namespace {
// rnc: whether this run may switch to `backend`, so the instance and device are made ready for it:
// any backend, since the VIDEO page switches the upscaler live; only the setting's own candidates
// when RNC_UPSCALER sets it (the page's row is locked then).
bool MayPick(int backend) {
    if (!RncSettings::OverriddenBy("upscaler")) return true;
    for (const int candidate : RncUpscale::Candidates(RncSettings::Get().upscaler)) {
        if (candidate == backend) return true;
    }
    return false;
}
} // namespace

bool RncUpscalerWantsAmdFsr4() {
    const auto amd = RncLibrary::ExecutableDirectory() / "amd_fsr";
    return MayPick(RncUpscale::AmdFsr4) && std::filesystem::is_regular_file(amd / AmdFsrLoader) &&
           std::all_of(AmdFsrDlls.begin(), AmdFsrDlls.end(),
                       [&](const char* dll) { return std::filesystem::is_regular_file(amd / dll); });
}

bool RncUpscalerWantsFsr4() {
    // AMD's FSR 4.1 (amdfsr4, AMD's DLLs in amd_fsr/) uses the same features as the add-on.
    if (RncUpscalerWantsAmdFsr4()) return true;
    const auto dir = Fsr4Directory();
    return MayPick(RncUpscale::Fsr4) && std::filesystem::is_regular_file(dir / Fsr4AddonName) &&
           std::filesystem::is_regular_file(dir / Fsr4ModelProbe);
}

std::unique_ptr<UpscalerBackend> CreateFsr4AddonBackend(const Instance& instance) {
    return Fsr4AddonBackend::Create(instance);
}

// DLSS through the rnc_dlss bridge (gpu/dlss_bridge: MIT, built on its own with the NVIDIA DLSS
// SDK; NVIDIA's runtime nvngx_dlss.dll / libnvidia-ngx-dlss.so.* goes next to it, never in the
// repository). The bridge is loaded before the instance is created, so the instance and the
// device get NGX's extensions (vk_platform.cpp, vk_instance.cpp); NGX starts with the backend.
// The feature is created in CreateContext by a submission of its own, so that a failure falls
// back to FSR before the first frame. DLAA at the output size, DLSS below it: the sizes come
// from the context, whatever the output (1080p, or a 4K display).
namespace {
constexpr u32 NvidiaVendorId = 0x10de;

void BridgeLog(int warning, const char* message) {
    Say("DLSS: {}{}", warning ? "warning: " : "", message);
}

// The DLSS SDK names its Linux runtime after its version (libnvidia-ngx-dlss.so.310.4.0).
bool HasNgxRuntime(const std::filesystem::path& dir) {
#ifdef _WIN32
    return std::filesystem::is_regular_file(dir / "nvngx_dlss.dll");
#else
    std::error_code ec;
    for (const auto& entry : std::filesystem::directory_iterator{dir, ec}) {
        if (entry.path().filename().string().starts_with("libnvidia-ngx-dlss.so.") && entry.is_regular_file(ec))
            return true;
    }
    return false;
#endif
}

struct DlssBridge {
    const RncDlssApi* api{};
    bool instance_ok = false, device_ok = false, started = false, start_failed = false;
    std::string problem; ///< why DLSS cannot run, for the log
};

// The bridge and NVIDIA's runtime next to the executable, loaded and configured once (Configure
// only records paths: NGX starts in Initialize); nullptr with `problem` set when they cannot be.
const RncDlssApi* BridgeApi(std::string* problem) {
    static std::string why;
    static const RncDlssApi* const loaded = [] () -> const RncDlssApi* {
        const char* env = std::getenv("RNC_DLSS");
        if (env && env[0] == '0') {
            why = "turned off (RNC_DLSS=0)";
            return nullptr;
        }
        const auto dir = RncLibrary::ExecutableDirectory();
        const auto path = dir / DlssBridgeName;
        if (!std::filesystem::is_regular_file(path)) {
            why = fmt::format("{} not found", path.string());
            return nullptr;
        }
        if (!HasNgxRuntime(dir)) {
            why = fmt::format("NVIDIA's DLSS runtime ({}) not found in {}",
#ifdef _WIN32
                              "nvngx_dlss.dll",
#else
                              "libnvidia-ngx-dlss.so.*",
#endif
                              dir.string());
            return nullptr;
        }
        const auto get_api = RncLibrary::Find<RncDlssGetApiFn>(RncLibrary::Load(path), "RncDlssGetApi");
        const RncDlssApi* api = get_api ? get_api() : nullptr;
        if (!api || api->abi != RNC_DLSS_BRIDGE_ABI) {
            why = fmt::format("{}: {}", path.string(),
                              !api ? "not loadable" : "another ABI version (copy the one built with this runner)");
            return nullptr;
        }
        // NGX writes its logs and caches into a data folder: the log folder's dlss/.
        const auto data = Common::FS::GetUserPath(Common::FS::PathType::LogDir) / "dlss";
        std::error_code ec;
        std::filesystem::create_directories(data, ec);
        if (!api->Configure(dir.wstring().c_str(), data.wstring().c_str(), BridgeLog)) {
            why = "the bridge's configuration failed";
            return nullptr;
        }
        return api;
    }();
    if (problem) *problem = why;
    return loaded;
}

// Used for the device when this run may switch to DLSS (MayPick: unless RNC_UPSCALER sets another
// upscaler). Kept loaded: NGX holds threads once initialized.
DlssBridge& Bridge() {
    static DlssBridge bridge = [] {
        DlssBridge b;
        if (!MayPick(RncUpscale::Dlss)) {
            b.problem = "not asked for (RNC_UPSCALER)";
            return b;
        }
        b.api = BridgeApi(&b.problem);
        return b;
    }();
    return bridge;
}

bool HasExtension(const std::vector<vk::ExtensionProperties>& have, const VkExtensionProperties& want) {
    return std::any_of(have.begin(), have.end(), [&](const vk::ExtensionProperties& e) {
        return std::strcmp(e.extensionName.data(), want.extensionName) == 0 && e.specVersion >= want.specVersion;
    });
}

// The DLSS preset from RNC_DLSS_PRESET: a letter (A = 1 ...) or NGX's number; 0, the driver's
// choice, when unset.
u32 DlssPreset() {
    const char* v = std::getenv("RNC_DLSS_PRESET");
    if (!v || !v[0]) return 0;
    const char c = char(std::toupper(static_cast<unsigned char>(v[0])));
    return c >= 'A' && c <= 'Z' ? u32(c - 'A' + 1) : u32(std::max(0, std::atoi(v)));
}

class DlssBackend final : public UpscalerBackend {
public:
    static std::unique_ptr<UpscalerBackend> Create(const Instance& instance) {
        auto& bridge = Bridge();
        if (!bridge.api || !bridge.device_ok) {
            Say("DLSS: {}", !bridge.problem.empty() ? bridge.problem : "the device was created without NGX's extensions");
            return {};
        }
        if (!bridge.started && !bridge.start_failed) {
            // NGX may reserve address space too: kept out of the PS4 ranges like the device's.
            RncHoldLowAddressSpace([&] {
                bridge.started = bridge.api->Initialize(static_cast<VkInstance>(instance.GetInstance()),
                                                        static_cast<VkPhysicalDevice>(instance.GetPhysicalDevice()),
                                                        static_cast<VkDevice>(instance.GetDevice()),
                                                        VULKAN_HPP_DEFAULT_DISPATCHER.vkGetInstanceProcAddr,
                                                        VULKAN_HPP_DEFAULT_DISPATCHER.vkGetDeviceProcAddr) != 0;
            });
            bridge.start_failed = !bridge.started;
        }
        if (!bridge.started) {
            Say("DLSS: NGX could not start (see its message above: driver or GPU)");
            return {};
        }
        auto b = std::unique_ptr<DlssBackend>(new DlssBackend);
        b->instance = &instance;
        b->api = bridge.api;
        b->preset = DlssPreset();
        if (const char* v = std::getenv("RNC_DLSS_JITTER"); v && v[0] == '-') b->jitter_sign = -1.0f;
        return b;
    }
    // NGX is left to the process exit: the upscaler is a static and the device may be gone first.
    ~DlssBackend() override = default;

    std::string Name() const override {
        return fmt::format("{} (rnc_dlss bridge)", dlaa ? "DLAA" : "DLSS");
    }
    bool CreateContext(const UpscaleContextDesc& d) override {
        DestroyContext();
        dlaa = d.render.width >= d.output.width && d.render.height >= d.output.height;
        const RncDlssFeature feature{d.render.width,
                                     d.render.height,
                                     d.output.width,
                                     d.output.height,
                                     RncUpscale::DlssQuality(d.render.width, d.output.width),
                                     d.depth_inverted ? 1 : 0,
                                     preset,
                                     d.hdr ? 1 : 0};
        has_feature = Submit([&](vk::CommandBuffer cmd) { return api->CreateFeature(cmd, &feature) != 0; });
        if (!has_feature) Say("DLSS: the feature could not be created ({}x{} -> {}x{})", d.render.width,
                              d.render.height, d.output.width, d.output.height);
        return has_feature;
    }
    void DestroyContext() override {
        if (has_feature) api->ReleaseFeature();
        has_feature = false;
    }
    bool Evaluate(vk::CommandBuffer command, const UpscaleImage& color, const UpscaleImage& depth,
                  const UpscaleImage& motion, const UpscaleImage& output, const UpscaleFrame& f) override {
        if (!has_feature) return false;
        // NGX wants the inputs in SHADER_READ_ONLY_OPTIMAL and the output in GENERAL (RecordUpscale).
        const auto image = [](const UpscaleImage& i) {
            return RncDlssImage{static_cast<VkImage>(i.image),
                                static_cast<VkImageView>(i.view),
                                {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1},
                                static_cast<VkFormat>(i.format),
                                i.extent.width,
                                i.extent.height};
        };
        const RncDlssEvaluate e{image(color),         image(depth),           image(motion),
                                image(output),        f.jitter_x * jitter_sign, f.jitter_y * jitter_sign,
                                f.motion_scale_x,     f.motion_scale_y,       f.reset ? 1 : 0,
                                f.frame_ms};
        if (api->Evaluate(static_cast<VkCommandBuffer>(command), &e)) return true;
        if (!failed_once) Say("DLSS: evaluation failed (frame not upscaled)");
        failed_once = true;
        return false;
    }

private:
    DlssBackend() = default;
    template <typename F>
    bool Submit(F&& record) {
        return SubmitAndWait(*instance, std::forward<F>(record));
    }

    const Instance* instance{};
    const RncDlssApi* api{};
    u32 preset = 0;
    float jitter_sign = 1.0f;
    bool dlaa = false, has_feature = false, failed_once = false;
};
} // namespace

#ifndef _WIN32
extern "C" void runtime_memory_hold_low(void (*fn)(void*), void* arg);
#endif
void RncHoldLowAddressSpace(const std::function<void()>& fn) {
#ifdef _WIN32
    fn(); // the Windows runtime reserves the PS4 range up front
#else
    runtime_memory_hold_low([](void* f) { (*static_cast<const std::function<void()>*>(f))(); },
                            const_cast<void*>(static_cast<const void*>(&fn)));
#endif
}

void RncDlssInstanceExtensions(std::vector<const char*>& extensions) {
    auto& b = Bridge();
    if (!b.api) return;
    uint32_t count = 0;
    const VkExtensionProperties* required = nullptr;
    if (!b.api->InstanceExtensions(&count, &required)) {
        b.problem = "NGX's instance extension query failed";
        return;
    }
    const auto [r, have] = vk::enumerateInstanceExtensionProperties();
    for (uint32_t i = 0; i < count; ++i) {
        if (r != vk::Result::eSuccess || !HasExtension(have, required[i])) {
            b.problem = fmt::format("the Vulkan instance lacks {}", required[i].extensionName);
            return;
        }
    }
    for (uint32_t i = 0; i < count; ++i) {
        const std::string_view name{required[i].extensionName};
        if (std::none_of(extensions.begin(), extensions.end(), [&](const char* e) { return name == e; }))
            extensions.push_back(required[i].extensionName);
    }
    b.instance_ok = true;
}

std::vector<const char*> RncDlssDeviceExtensions(vk::Instance instance, vk::PhysicalDevice physical,
                                                 const std::vector<std::string>& available) {
    auto& b = Bridge();
    b.device_ok = false;
    if (!b.api || !b.instance_ok) return {};
    // DLSS is NVIDIA's (RTX GPUs): on any other GPU the choice goes on to FSR.
    if (physical.getProperties().vendorID != NvidiaVendorId) {
        b.problem = "DLSS needs an NVIDIA RTX GPU";
        return {};
    }
    uint32_t count = 0;
    const VkExtensionProperties* required = nullptr;
    if (!b.api->DeviceExtensions(static_cast<VkInstance>(instance), static_cast<VkPhysicalDevice>(physical), &count,
                                 &required)) {
        b.problem = "this GPU or driver cannot run DLSS (see NGX's message above)";
        return {};
    }
    std::vector<const char*> names;
    for (uint32_t i = 0; i < count; ++i) {
        if (std::find(available.begin(), available.end(), required[i].extensionName) == available.end()) {
            b.problem = fmt::format("the device lacks {}", required[i].extensionName);
            return {};
        }
        names.push_back(required[i].extensionName);
    }
    b.device_ok = true;
    return names;
}

bool RncDlssSupported(vk::Instance instance, vk::PhysicalDevice physical) {
    if (physical.getProperties().vendorID != NvidiaVendorId) return false;
    auto& b = Bridge();
    if (b.api) return b.instance_ok && b.device_ok; // asked for: what the device creation found
    // Not asked for at this start: NGX's own support query (no NGX start, nothing enabled).
    static std::mutex mutex;
    static int known = -1;
    std::scoped_lock lock{mutex};
    if (known < 0) {
        known = 0;
        const RncDlssApi* api = BridgeApi(nullptr);
        uint32_t count = 0;
        const VkExtensionProperties* required = nullptr;
        if (api && api->DeviceExtensions(static_cast<VkInstance>(instance), static_cast<VkPhysicalDevice>(physical),
                                         &count, &required)) {
            const auto [r, have] = physical.enumerateDeviceExtensionProperties();
            known = r == vk::Result::eSuccess &&
                    std::all_of(required, required + count, [&](const VkExtensionProperties& e) { return HasExtension(have, e); });
        }
        LOG_INFO(Render_Vulkan, "Upscaler: DLSS {} on this GPU (NGX's support query)",
                 known ? "is supported" : "is not supported");
    }
    return known == 1;
}

std::unique_ptr<UpscalerBackend> CreateDlssBackend(const Instance& instance) {
    return DlssBackend::Create(instance);
}

RncUpscaler& RncUpscaler::Get() {
    static RncUpscaler upscaler;
    return upscaler;
}

namespace {
bool Flag(const char* name) {
    const char* v = std::getenv(name);
    return v && v[0] && v[0] != '0';
}
// "x,y" from the environment, or the fallback.
std::array<float, 2> Pair(const char* name, std::array<float, 2> fallback) {
    const char* v = std::getenv(name);
    if (!v || !v[0]) return fallback;
    std::array<float, 2> r = fallback;
    std::sscanf(v, "%f,%f", &r[0], &r[1]);
    return r;
}
std::atomic<bool> bound_color{false}; ///< the draw being bound samples the tone map's output
std::atomic<bool> bound_mid{false};   ///< the draw being bound samples the horizontal scale's output
std::chrono::steady_clock::time_point last_frame_time;
float frame_ms = 33.3f;
} // namespace

void RncUpscaler::Init(const Instance& instance_) {
    const auto& s = RncSettings::Get();
    instance = &instance_;
    handled = s.upscaler.load(std::memory_order_relaxed);
    trace = Flag("RNC_UPSCALER_TRACE");
    if (const char* v = std::getenv("RNC_UPSCALER_TRACE"); v && std::string_view{v} == "2") trace_every = true;
    jitter_test = Flag("RNC_UPSCALER_JITTER_TEST");
    if (const char* v = std::getenv("RNC_UPSCALER_APPLY"); v && v[0] == '0') apply_allowed = false;
    if (const char* v = std::getenv("RNC_UPSCALER_NATIVE_HDR"); v && v[0] == '0') native_hdr_allowed = false;
    apply_enabled = apply_allowed;
    if (const char* v = std::getenv("RNC_UPSCALER_DUMP"); v && v[0]) dump_frames = std::max(0, std::atoi(v));
    // The output is the game's display buffer size (display descriptor 0x1907be0: 1920x1080 as
    // the game ships, output_resolution through src/runtime_render_size.c), set here only; every
    // backend takes it from the context. The render size goes to RenderBuffers the same way, once:
    // the game sizes its render targets at start, so a live switch keeps this size.
    output = {u32(s.output_width), u32(s.output_height)};
    const auto size = RncUpscale::StartRenderSize({output.width, output.height}, handled, s.upscale_ratio);
    render = {size.width, size.height};
    CheckAvailable();
    const bool started = handled != RncUpscale::Off && Start(handled);
    if (!started) render = output; // nothing upscales: the game keeps its own size
    phases = RncUpscale::JitterPhases(render.width, output.width);
    // 1.00's scene has no jitter of its own: vertex shaders get it only when built with it, so a
    // start without an upscaler cannot turn one on later (1.09 jitters its own projection).
    jitter_built = started;
    if (started) Shader::ClipJitter::enabled = true;
    RncUpscale::State::can_turn_on = RncUpscale::CanSwitchTo(RncUpscale::Dlss, RncUpscale::build, jitter_built);
    RncUpscale::State::game_width = render.width;
    RncUpscale::State::game_height = render.height;
    RncUpscale::State::handled = handled; // the VIDEO page's ANTI-ALIASING row: running_backend is the outcome
    if (handled == RncUpscale::Off) return;
    if (!started) {
        Say("upscaler={}: no backend could start; rendering as before", RncUpscale::BackendKeys[handled]);
        return;
    }
    Say("{} ready (upscaler={}): render {}x{} -> {}x{}, {} jitter phases; applied to the picture: {}{}{}{}",
        backend->Name(), RncUpscale::BackendKeys[handled], render.width, render.height, output.width,
        output.height, phases,
        !apply_enabled ? "no (RNC_UPSCALER_APPLY=0)"
        : render.width >= output.width ? "once its passes are found (native AA)" : "once its passes are found",
        jitter_test ? "; RNC_UPSCALER_JITTER_TEST: scene draws jittered" : "",
        trace ? "; RNC_UPSCALER_TRACE: passes logged" : "",
        dump_frames ? fmt::format("; RNC_UPSCALER_DUMP: {} frames", dump_frames) : "");
}

bool RncUpscaler::Start(int setting) {
    // LDR colour (the tone map's 2_10_10_10 output, film grain included) and reversed-Z depth
    // (camera pass: 1 = near 0.1, 0 = far 1000), from captures. RNC_UPSCALER_DEPTH_INVERTED=0 and
    // RNC_UPSCALER_HDR=1 are there to try the other settings.
    const char* inverted = std::getenv("RNC_UPSCALER_DEPTH_INVERTED");
    // 1.09 at the output size takes the HDR scene (NativeHdr): its context is made for it at once.
    const UpscaleContextDesc desc{render, output, Flag("RNC_UPSCALER_HDR") || NativeHdr(), !inverted || inverted[0] != '0'};
    // The first candidate that loads and creates a context (each logs why it cannot). A backend is
    // made once: one that could not load is not tried again, one that loaded keeps its runtime.
    for (const int candidate : RncUpscale::Candidates(setting)) {
        if (failed[candidate]) {
            Say("{} failed earlier in this run: not tried again", RncUpscale::BackendNames[candidate]);
            continue;
        }
        if (!Available(candidate)) {
            Say("{} does not run on this PC (the start's check above says why)", RncUpscale::BackendNames[candidate]);
            continue;
        }
        auto& b = made[candidate];
        if (!b && !tried[candidate]) {
            tried[candidate] = true;
            Say("trying {}", RncUpscale::BackendNames[candidate]);
            switch (candidate) {
            case RncUpscale::Dlss: b = CreateDlssBackend(*instance); break;
            case RncUpscale::Fsr4: b = CreateFsr4AddonBackend(*instance); break;
            case RncUpscale::AmdFsr4: b = CreateAmdFsr4Backend(*instance); break;
            case RncUpscale::Fsr3: b = CreateFsr3Backend(*instance); break;
            default: break;
            }
            if (b && scheduler) b->Attach(*scheduler);
        }
        if (!b) continue;
        if (b->CreateContext(desc)) {
            backend = b.get();
            current = candidate;
            context = desc;
            RncSharpen::running_backend = candidate; // which pass sharpens (gpu/shim/rnc_sharpen.h)
            running = true;
            return true;
        }
        Say("{} cannot create a context", b->Name());
    }
    return false;
}

// Which backends run here, once at start (before the setting's start): each backend's own checks
// (files, GPU vendor, the device features its passes need, its runtime's own support query), made
// where cheap; AMD FSR 4.1 is also made and runs a probe upscale (FfxBackend::Probe), kept for its
// start. Only those the setting may pick (RNC_UPSCALER locks it to one and its fallbacks).
void RncUpscaler::CheckAvailable() {
    std::string summary;
    for (int b = RncUpscale::Fsr3; b < RncUpscale::BackendCount; ++b) {
        bool ok = MayPick(b) && RncUpscalerInstalled(b, instance->GetVendorID());
        if (MayPick(b) && !ok)
            Say("{}: not installed{}", RncUpscale::BackendNames[b],
                b == RncUpscale::AmdFsr4 ? " (amd_fsr/), or not an AMD GPU"
                : b == RncUpscale::Dlss  ? " (the DLSS bridge and NVIDIA's runtime), or not an NVIDIA GPU"
                : b == RncUpscale::Fsr4  ? " (fsr4/ with its model files)"
                                         : "");
        if (ok && b == RncUpscale::Fsr4 && !instance->IsFsr4Capable()) {
            Say("FSR 4 add-on: this GPU or driver lacks INT8 dot products, FP16, 8-bit storage or compute shader "
                "derivatives");
            ok = false;
        }
        if (ok && b == RncUpscale::Dlss) ok = RncDlssSupported(instance->GetInstance(), instance->GetPhysicalDevice());
        if (ok && b == RncUpscale::AmdFsr4) {
            // The probe runs AMD's code in this process: a driver it crashes on would end every start
            // before the menu. A marker names the driver while the probe runs; one left over means the
            // last probe took the process down, so skip it until the driver changes.
            namespace fs = std::filesystem;
            std::error_code ec;
            const auto cache = Common::FS::GetUserPath(Common::FS::PathType::CacheDir);
            const auto marker = cache / "amdfsr4-probe";
            const auto driver = fmt::format("{} {:#x}", vk::to_string(instance->GetDriverID()), instance->GetDriverVersion());
            std::string crashed;
            if (std::ifstream in{marker}; in) std::getline(in, crashed);
            if (!crashed.empty() && crashed == driver) {
                Say("{}: its check crashed the last start with this driver ({}); skipped (delete {} to try again)",
                    RncUpscale::BackendNames[b], driver, marker.string());
                ok = false;
            } else {
                fs::create_directories(cache, ec);
                if (std::ofstream out{marker, std::ios::trunc}; out) out << driver << '\n' << std::flush;
                tried[b] = true;
                Say("checking {}", RncUpscale::BackendNames[b]);
                made[b] = CreateAmdFsr4Backend(*instance);
                const UpscaleContextDesc desc{render, output, Flag("RNC_UPSCALER_HDR") || NativeHdr(), true};
                ok = made[b] && made[b]->Probe(desc);
                if (!ok) made[b].reset();
                fs::remove(marker, ec);
            }
        }
        available[b] = ok;
        summary += fmt::format("{}{} {}", summary.empty() ? "" : ", ", RncUpscale::BackendKeys[b], ok ? "yes" : "no");
    }
    Say("runs on this PC: {}", summary);
}

bool RncUpscaler::Available(int b) const {
    return b == RncUpscale::Off || b == RncUpscale::Auto ||
           (b > RncUpscale::Auto && b < RncUpscale::BackendCount && available[b].load(std::memory_order_relaxed));
}

bool RncUpscalerAvailable(int backend) {
    return RncUpscaler::Get().Available(backend);
}

void RncUpscaler::Fallback() {
    if (!Running() || current <= RncUpscale::Auto || current >= RncUpscale::BackendCount) return;
    failed[current] = true;
    available[current] = false;
    RncDisplayPage::UpscalersChanged(); // the VIDEO page lists it no more
    Say("{} failed while running; falling back to the next upscaler for upscaler={}", backend->Name(),
        RncUpscale::BackendKeys[std::clamp(handled, 0, RncUpscale::BackendCount - 1)]);
    // As a switch (to the setting as it is now): the failed backend's context goes, the next candidate starts.
    Switch();
}

bool RncUpscaler::SwitchWanted() const {
    return RncSettings::Get().upscaler.load(std::memory_order_relaxed) != handled;
}

void RncUpscaler::ClearFrame() {
    seen = 0;
    seen_detail.clear();
    depth_votes.clear();
    velocity = color = hdr_color = hdr_target = scene_depth = last_scene_depth = scale_mid = {};
    taa_scene = taa_out = {};
    taa_extra_count = 0;
    packed = upscaled = skipping = horz_seen = vert_seen = upsample_seen = false;
    native_pending = display_seen = apply_frame = false;
    scene_since_display = opened_at_display = false;
    native_hdr_used = native_upscaled = taa_scene_bound = sharpen_reads_out = false;
    native_said = -1;
    camera_slots = 0;
    bound_color = bound_mid = false;
    reset_next = true;
}

void RncUpscaler::Switch() {
    const int want = RncSettings::Get().upscaler.load(std::memory_order_relaxed);
    handled = want;
    // Told to the VIDEO page on every way out, once running_backend holds the outcome.
    struct Publish {
        int value;
        ~Publish() { RncUpscale::State::handled = value; }
    } publish{want};
    if (!scheduler) return;
    const auto key = RncUpscale::BackendKeys[std::clamp(want, 0, RncUpscale::BackendCount - 1)];
    if (!RncUpscale::CanSwitchTo(want, RncUpscale::build, jitter_built)) {
        // The VIDEO page saves it for the next start instead (RncUpscale::State::can_turn_on).
        Say("upscaler={} needs a restart: this start built its vertex shaders without the jitter", key);
        return;
    }
    const bool was = Running();
    const std::string from = was ? backend->Name() : std::string("off");
    // The running context's work, and the recording thread's lambdas that name its backend, are
    // done before it goes (Finish submits the recorded commands and waits for the GPU).
    scheduler->Finish();
    if (backend) backend->DestroyContext();
    backend = nullptr;
    current = RncUpscale::Off;
    running = false;
    RncSharpen::running_backend = RncUpscale::Off;
    if (want != RncUpscale::Off && MakeResources() && Start(want)) {
        apply_enabled = apply_allowed;
        // From off the passes are found again first (one frame with the game's own AA); between
        // backends the frame goes on and only the history starts over (reset on its first upscale).
        if (!was) ClearFrame();
        reset_next = true;
        native_said = -1; // the native path says again which backend runs it
        Say("switched from {} to {} (upscaler={}): render {}x{} -> {}x{}, history reset", from, backend->Name(), key,
            render.width, render.height, output.width, output.height);
        return;
    }
    // None: the game's own passes come back (its anti-aliasing and scale-up), texture-set memos too.
    ClearFrame();
    if (want == RncUpscale::Off) Say("switched from {} to off: the game's own anti-aliasing", from);
    else Say("upscaler={}: no backend could start; the game's own anti-aliasing", key);
}

bool RncUpscaler::MakeImage(OwnImage& image, vk::Extent2D extent, vk::Format format, vk::ImageUsageFlags usage) {
    const vk::Device device = instance->GetDevice();
    const vk::ImageCreateInfo info{.imageType = vk::ImageType::e2D,
                                   .format = format,
                                   .extent = {extent.width, extent.height, 1},
                                   .mipLevels = 1,
                                   .arrayLayers = 1,
                                   .samples = vk::SampleCountFlagBits::e1,
                                   .tiling = vk::ImageTiling::eOptimal,
                                   .usage = usage};
    auto [r, img] = device.createImage(info);
    if (r != vk::Result::eSuccess) return false;
    const auto req = device.getImageMemoryRequirements(img);
    const auto props = instance->GetPhysicalDevice().getMemoryProperties();
    u32 type = ~0u;
    for (u32 i = 0; i < props.memoryTypeCount && type == ~0u; ++i) {
        if ((req.memoryTypeBits >> i & 1) && (props.memoryTypes[i].propertyFlags & vk::MemoryPropertyFlagBits::eDeviceLocal))
            type = i;
    }
    auto [mr, memory] = device.allocateMemory({.allocationSize = req.size, .memoryTypeIndex = type});
    if (type == ~0u || mr != vk::Result::eSuccess || device.bindImageMemory(img, memory, 0) != vk::Result::eSuccess)
        return false;
    auto [vr, view] = device.createImageView(
        {.image = img,
         .viewType = vk::ImageViewType::e2D,
         .format = format,
         .subresourceRange = {vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1}});
    if (vr != vk::Result::eSuccess) return false;
    image = {img, memory, view, extent, format, vk::ImageLayout::eUndefined};
    return true;
}

namespace {
// A buffer of `size` bytes: device-local for the depth copy, host-visible for dumps.
bool MakeBuffer(const Instance& instance, u64 size, bool host, vk::Buffer& buffer, vk::DeviceMemory& memory) {
    const vk::Device device = instance.GetDevice();
    auto [r, b] = device.createBuffer(
        {.size = size, .usage = vk::BufferUsageFlagBits::eTransferSrc | vk::BufferUsageFlagBits::eTransferDst});
    if (r != vk::Result::eSuccess) return false;
    const auto req = device.getBufferMemoryRequirements(b);
    const auto props = instance.GetPhysicalDevice().getMemoryProperties();
    const auto want = host ? vk::MemoryPropertyFlagBits::eHostVisible | vk::MemoryPropertyFlagBits::eHostCoherent
                           : vk::MemoryPropertyFlags{vk::MemoryPropertyFlagBits::eDeviceLocal};
    u32 type = ~0u;
    for (u32 i = 0; i < props.memoryTypeCount && type == ~0u; ++i) {
        if ((req.memoryTypeBits >> i & 1) && (props.memoryTypes[i].propertyFlags & want) == want) type = i;
    }
    if (type == ~0u) return false;
    auto [mr, m] = device.allocateMemory({.allocationSize = req.size, .memoryTypeIndex = type});
    if (mr != vk::Result::eSuccess || device.bindBufferMemory(b, m, 0) != vk::Result::eSuccess) return false;
    buffer = b;
    memory = m;
    return true;
}

// Bytes per texel of the formats the upscaler's images use (4 for the rest).
u64 TexelBytes(vk::Format format) {
    switch (format) {
    case vk::Format::eR8Unorm: return 1;
    case vk::Format::eR8G8Unorm: case vk::Format::eR16Sfloat: case vk::Format::eR16Unorm: return 2;
    case vk::Format::eR16G16B16A16Sfloat: case vk::Format::eR16G16B16A16Unorm: case vk::Format::eR32G32Sfloat: return 8;
    case vk::Format::eR32G32B32A32Sfloat: return 16;
    default: return 4;
    }
}

vk::ImageAspectFlags CopyAspect(const VideoCore::Image& image) {
    return image.info.props.is_depth ? vk::ImageAspectFlagBits::eDepth : vk::ImageAspectFlagBits::eColor;
}
} // namespace

void RncUpscaler::Attach(Scheduler& scheduler_, Runtime& runtime_, VideoCore::TextureCache& texture_cache_) {
    scheduler = &scheduler_;
    runtime = &runtime_;
    texture_cache = &texture_cache_;
    for (auto& b : made) {
        if (b) b->Attach(scheduler_);
    }
    if (Running()) apply_enabled = apply_allowed && MakeResources();
}

bool RncUpscaler::MakeResources() {
    if (resources) return resources_ok;
    resources = true;
    using U = vk::ImageUsageFlagBits;
    resources_ok = MakeImage(depth_copy, render, vk::Format::eR32Sfloat, U::eSampled | U::eStorage | U::eTransferSrc) &&
                   MakeImage(motion, render, vk::Format::eR16G16Sfloat, U::eSampled | U::eStorage | U::eTransferSrc) &&
                   MakeImage(out_image, output, vk::Format::eR16G16B16A16Sfloat,
                             U::eSampled | U::eStorage | U::eTransferSrc) &&
                   MakePrepare();
    if (!resources_ok) Say("cannot create its images or its prepare pass; not applied to the picture");
    if (dump_frames) {
        dump_size = u64(output.width) * output.height * 8;
        if (!MakeBuffer(*instance, dump_size, true, dump_buffer, dump_memory)) dump_frames = 0;
    }
    return resources_ok;
}

// The prepare pass (rnc_upscale_prepare.comp): push descriptors, as the renderer's own HLE
// shaders use, and 128 bytes of push constants (the Vulkan minimum).
bool RncUpscaler::MakePrepare() {
    const vk::Device device = instance->GetDevice();
    if (instance->MaxPushDescriptors() < 4) return false;
    using D = vk::DescriptorType;
    const auto binding = [](u32 index, D type) {
        return vk::DescriptorSetLayoutBinding{
            .binding = index, .descriptorType = type, .descriptorCount = 1, .stageFlags = vk::ShaderStageFlagBits::eCompute};
    };
    const std::array bindings{binding(0, D::eCombinedImageSampler), binding(1, D::eCombinedImageSampler),
                              binding(2, D::eStorageImage), binding(3, D::eStorageImage)};
    auto [lr, set_layout] = device.createDescriptorSetLayout({.flags = vk::DescriptorSetLayoutCreateFlagBits::ePushDescriptorKHR,
                                                              .bindingCount = u32(bindings.size()),
                                                              .pBindings = bindings.data()});
    if (lr != vk::Result::eSuccess) return false;
    prepare_set_layout = set_layout;
    const vk::PushConstantRange range{.stageFlags = vk::ShaderStageFlagBits::eCompute, .offset = 0, .size = 128};
    auto [pr, layout] = device.createPipelineLayout(
        {.setLayoutCount = 1, .pSetLayouts = &prepare_set_layout, .pushConstantRangeCount = 1, .pPushConstantRanges = &range});
    if (pr != vk::Result::eSuccess) return false;
    prepare_layout = layout;
    const auto make = [&](std::span<const u32> code, vk::Pipeline& out) {
        const auto module = CompileSPV(code, device);
        auto [cr, pipeline] = device.createComputePipeline(
            {}, {.stage = {.stage = vk::ShaderStageFlagBits::eCompute, .module = module, .pName = "main"},
                 .layout = prepare_layout});
        device.destroyShaderModule(module);
        out = pipeline;
        return cr == vk::Result::eSuccess;
    };
    if (!make(RNC_UPSCALE_PREPARE_COMP, prepare_pipeline) || !make(RNC_UPSCALE_SWAP_COMP, swap_pipeline)) return false;
    auto [sr, sampler] = device.createSampler({.magFilter = vk::Filter::eNearest,
                                               .minFilter = vk::Filter::eNearest,
                                               .mipmapMode = vk::SamplerMipmapMode::eNearest,
                                               .addressModeU = vk::SamplerAddressMode::eClampToEdge,
                                               .addressModeV = vk::SamplerAddressMode::eClampToEdge,
                                               .addressModeW = vk::SamplerAddressMode::eClampToEdge,
                                               .maxLod = 0.0f});
    if (sr != vk::Result::eSuccess) return false;
    nearest = sampler;
    // The upscale is copied into the display buffer by a blit (format conversion).
    const auto props = instance->GetPhysicalDevice().getFormatProperties(vk::Format::eA2B10G10R10UnormPack32);
    return bool(props.optimalTilingFeatures & vk::FormatFeatureFlagBits::eBlitDst);
}

vk::ImageView RncUpscaler::View(VideoCore::Image& image) {
    // The texture cache frees an image's views with it (DeleteImage, after the GPU is done). A view
    // cache of our own, keyed by the vk::Image handle, kept views of freed images: a new image that
    // got a freed one's handle (level loads unmap and remake render targets) was then read through
    // the old view. Depth: a D32 format makes the view take the image's own depth format and aspect.
    VideoCore::ImageViewInfo info{};
    info.format = image.info.props.is_depth ? vk::Format::eD32Sfloat : image.info.pixel_format;
    return *image.FindView(info, false).image_view;
}

bool RncUpscaler::Ready() const {
    return apply_frame && color && velocity && scene_depth;
}

bool RncUpscaler::NativeHdr() const {
    return RncUpscale::NativeHdr(RncUpscale::build, {render.width, render.height}, {output.width, output.height},
                                 native_hdr_allowed);
}

RncUpscaler::DrawResult RncUpscaler::OnDraw(const Draw& d) {
    // The next frame's scene begins: a depth-tested draw into a render-size depth target (UI
    // passes into small targets between the scale-up and the HUD belong to the frame before).
    // 1.09's VelocityGen also opens a frame: a scene of few draws (the front end's) may draw it
    // before any depth-tested one.
    const auto pass = RncUpscale::Classify(d.ps_hash);
    // 1.09 at the output size: the tone map wrote the display buffer itself; the upscale replaces
    // it in place before the next draw (the HUD's, or the next frame's first: before Advance).
    if (native_pending && pass != RncUpscale::Pass::ToneMap) {
        native_pending = false;
        if (Ready() && !upscaled && !native_hdr_used && !RecordUpscale(color, false) && skipping)
            Say("upscale failed after the temporal AA was left out (frame {})", frame);
    }
    const bool scene_draw = (d.depth_test && d.depth_id && d.depth == render) || pass == RncUpscale::Pass::VelocityGen;
    if (scene_draw || pass == RncUpscale::Pass::PackVelocity) scene_since_display = true;
    if (display_seen && !opened_at_display && scene_draw) {
        const u32 slots = camera_slots; // VelocityGen's constants (bound before this) are the new frame's
        Advance();
        if (!Running()) return {}; // switched off at the frame boundary: the game's own passes from here
        if (pass == RncUpscale::Pass::VelocityGen) camera_slots = slots;
    }
    if (pass != RncUpscale::Pass::None && (trace || FrameCapture::IsRecording())) {
        const u32 bit = 1u << u32(pass);
        if (!(seen & bit)) {
            seen |= bit;
            const auto line = fmt::format("{} ps {:08x} {}x{} fmt {}", RncUpscale::Name(pass), u32(d.ps_hash),
                                          d.color.width, d.color.height, vk::to_string(d.color_format));
            seen_detail += seen_detail.empty() ? line : "; " + line;
            if (FrameCapture::IsRecording()) FrameCapture::Note(("\n  upscaler: " + line).c_str());
        }
    }
    // Scene depth: the render-size depth target most depth-tested draws use before the post passes.
    if (!packed && d.depth_test && d.depth_id && d.depth == render) {
        auto it = std::find_if(depth_votes.begin(), depth_votes.end(), [&](const auto& v) { return v.first == d.depth_id; });
        if (it == depth_votes.end()) depth_votes.emplace_back(d.depth_id, 1);
        else ++it->second;
    }
    DrawResult result;
    if (pass == RncUpscale::Pass::PackVelocity) {
        EndScene();
    } else if (pass == RncUpscale::Pass::ToneMap && d.color_id && d.color == render) {
        color = d.color_id;
        color_swap = d.swap_rb;
        if (RncUpscale::build == 1 && d.display && d.color == output) native_pending = vert_seen = true;
    } else if (pass == RncUpscale::Pass::VelocityGen && d.color_id && d.color == render) {
        velocity = d.color_id; // RG16F, current - previous in render pixels (camera + objects)
    }
    // The picture path (RncUpscale::ClassifyScale): the scale-up's two passes, or at native size
    // SMAA's blend and the copy into the display buffer.
    // The horizontal pass's output counts only in the frame that drew it (1.09's front end samples
    // an old one into the display buffer).
    const bool samples_color = bound_color.exchange(false), samples_mid = bound_mid.exchange(false) && horz_seen;
    if (packed && color && d.color_id) {
        const auto role = RncUpscale::ClassifyScale(samples_color, samples_mid, d.display,
                                                    {d.color.width, d.color.height}, {render.width, render.height},
                                                    {output.width, output.height},
                                                    RncUpscale::IsPicturePass(d.ps_hash));
        if (role == RncUpscale::ScaleRole::First) {
            horz_seen = true;
            scale_mid = d.color_id;
            skipping = Ready();
            result.skip = skipping;
        } else if (role == RncUpscale::ScaleRole::Final && !vert_seen) {
            vert_seen = true;
            if ((skipping || (samples_color && Ready())) && !upscaled) {
                result.skip = RecordUpscale(d.color_id, d.swap_rb != color_swap);
                if (!result.skip && skipping) Say("upscale failed after SMAA was left out (frame {})", frame);
            }
        }
    }
    // Jitter: scene geometry (depth-tested draws into the scene depth, not full-screen quads)
    // before the post passes, while the upscaler applies or in the jitter test.
    // 1.09 jitters its own projection for its temporal AA (game_jitter): nothing added.
    if (RncUpscale::build == 1) return result;
    if (!(jitter_test || apply_frame) || packed || !d.depth_test || !d.depth_id || d.depth_id != last_scene_depth ||
        d.depth != render || RncUpscale::ScreenSpaceVs(d.vs_hash))
        return result;
    const auto offset = RncUpscale::ClipOffset({jitter[0], jitter[1]}, d.xscale, d.yscale);
    result.clip_offset = {offset.x, offset.y};
    return result;
}

void RncUpscaler::EndScene() {
    if (packed) return;
    packed = true;
    scene_depth = {};
    u32 best = 0;
    for (const auto& [id, votes] : depth_votes) {
        if (votes > best) best = votes, scene_depth = id;
    }
}

void RncUpscaler::OnBound(VideoCore::ImageId id, bool storage, u64 stage_hash, vk::Format view_format,
                          vk::Extent2D view_size) {
    if (!id) return;
    if (RncUpscale::IsTaaUpsample(stage_hash)) {
        const auto& info = texture_cache->GetImage(id).info;
        const vk::Extent2D size{info.size.width, info.size.height};
        if (info.pixel_format == vk::Format::eB10G11R11UfloatPack32) {
            if (!storage && size == render) hdr_color = id;
            if (storage && size == output) hdr_target = id;
        }
    }
    // 1.09 native (NativeHdr): the temporal AA samples the scene and writes its output; its sharpen
    // writes the scene, which names the scene for the frames after.
    if (NativeHdr() && (RncUpscale::IsTaaApply(stage_hash) ||
                        RncUpscale::Classify(stage_hash) == RncUpscale::Pass::TaaResolve)) {
        // (taa_scene is only compared, never looked up: the texture cache may have freed it since.)
        const auto& info = texture_cache->GetImage(id).info;
        const bool scene_like = info.size.width == output.width && info.size.height == output.height &&
                                info.pixel_format == vk::Format::eB10G11R11UfloatPack32;
        // The binding's own view: the cached image may be another 32-bit format or larger.
        const bool view_like = view_size == output && view_format == vk::Format::eB10G11R11UfloatPack32;
        if (trace && trace_every)
            taa_binds += fmt::format(" [{:08x} {} {} view {}x{} {} image {}x{} {}{}{}]", u32(stage_hash),
                                     storage ? "st" : "smp", Where(id), view_size.width, view_size.height,
                                     vk::to_string(view_format), info.size.width, info.size.height,
                                     vk::to_string(info.pixel_format), id == taa_scene ? " scene" : "",
                                     id == taa_out ? " taa_out" : "");
        if (RncUpscale::IsTaaApply(stage_hash)) {
            if (!storage && id == taa_scene) taa_scene_bound = true;
            if (storage && scene_like) {
                if (taa_out && taa_out != id) AddTaaExtra(taa_out); // an earlier output stays written
                taa_out = id;
            } else if (storage && view_like) {
                AddTaaExtra(id);
            }
        } else if (storage && scene_like) {
            taa_scene = id;
        } else if (!storage && taa_out &&
                   (id == taa_out ||
                    std::find(taa_extra.begin(), taa_extra.begin() + taa_extra_count, id) !=
                        taa_extra.begin() + taa_extra_count)) {
            sharpen_reads_out = true;
        }
    }
    if (storage) return;
    if (color && id == color) bound_color = true;
    if (scale_mid && id == scale_mid) bound_mid = true;
    // The motion: the render-size RG8 image pack velocity reads (camera + object passes).
    if (RncUpscale::Classify(stage_hash) == RncUpscale::Pass::PackVelocity) {
        const auto& info = texture_cache->GetImage(id).info;
        if (info.pixel_format == vk::Format::eR8G8Unorm && info.size.width == render.width &&
            info.size.height == render.height)
            velocity = id;
    }
}

void RncUpscaler::OnDispatch(u64 cs_hash, u32 x, u32 y, u32 z) {
    const auto pass = RncUpscale::Classify(cs_hash);
    if (pass == RncUpscale::Pass::TemporalAa) EndScene(); // 1.09: the scene's draws are done
    if (pass == RncUpscale::Pass::None || !(trace || FrameCapture::IsRecording())) return;
    const u32 bit = 1u << u32(pass);
    if (seen & bit) return;
    seen |= bit;
    const auto line = fmt::format("{} cs {:08x} groups {}x{}x{}", RncUpscale::Name(pass), u32(cs_hash), x, y, z);
    seen_detail += seen_detail.empty() ? line : "; " + line;
    if (FrameCapture::IsRecording()) FrameCapture::Note(("\n  upscaler: " + line).c_str());
}

bool RncUpscaler::SkipDispatch(u64 cs_hash) {
    const auto pass = RncUpscale::Classify(cs_hash);
    // 1.09: its temporal AA (and the copy of its output back into the scene) is what the upscaler
    // replaces; the tone map's colour comes later, so motion and depth decide.
    if (pass == RncUpscale::Pass::TemporalAa) EndScene(); // the scene's draws are done
    // Below a 4K display the temporal AA scales up: the upscale writes its output instead, and
    // its copy into the scene (TaaResolve) runs as before.
    if (RncUpscale::IsTaaUpsample(cs_hash)) {
        upsample_seen = true;
        if (!(apply_frame && velocity && scene_depth && hdr_color && hdr_target) || upscaled) return false;
        skipping = RecordUpscale(hdr_target, false);
        return skipping;
    }
    if (pass == RncUpscale::Pass::TaaResolve && upsample_seen) return false;
    // 1.09 native (NativeHdr): the upscale takes the temporal AA's place on the HDR scene; its
    // sharpen then writes the result into the scene, and the bloom and tone map come after. Once
    // that applied, a frame without its inputs keeps the game's temporal AA (no LDR upscale after
    // the tone map: switching the context's colour drains the GPU).
    if (NativeHdr() && (RncUpscale::IsTaaApply(cs_hash) || pass == RncUpscale::Pass::TaaResolve)) {
        if (pass == RncUpscale::Pass::TaaResolve && (native_upscaled || native_hdr_used)) {
            // RNC_UPSCALER_TRACE=2: an upscaled frame whose sharpen reads none of the images the
            // upscale wrote; each pattern of bindings once (capped).
            if (trace && trace_every && native_upscaled && !sharpen_reads_out) {
                static std::vector<std::string> seen_binds;
                std::string key = taa_binds;
                if (seen_binds.size() < 64 && std::find(seen_binds.begin(), seen_binds.end(), key) == seen_binds.end()) {
                    seen_binds.push_back(std::move(key));
                    Say("frame {}: the sharpen reads none of the upscale's images; bindings:{}", frame, taa_binds);
                }
            }
            return false;
        }
        if (pass != RncUpscale::Pass::TaaResolve && apply_frame && velocity && scene_depth && taa_scene_bound &&
            taa_out && !upscaled) {
            hdr_color = taa_scene;
            hdr_target = taa_out;
            if (RecordUpscale(taa_out, false)) {
                native_hdr_used = native_upscaled = skipping = true;
                CopyToTaaExtras();
                return true;
            }
            hdr_color = hdr_target = {};
            return false;
        }
        if (native_hdr_used) return false;
    }
    if (pass == RncUpscale::Pass::TemporalAa || pass == RncUpscale::Pass::TaaResolve) {
        const bool skip = apply_frame && velocity && scene_depth;
        skipping |= skip;
        return skip;
    }
    if (!Ready()) return false;
    return pass == RncUpscale::Pass::SmaaEdges || pass == RncUpscale::Pass::SmaaWeights ||
           pass == RncUpscale::Pass::SmaaPrepare || pass == RncUpscale::Pass::SmaaApply;
}

void RncUpscaler::AddTaaExtra(VideoCore::ImageId id) {
    if (id == taa_out || taa_extra_count == taa_extra.size()) return;
    if (std::find(taa_extra.begin(), taa_extra.begin() + taa_extra_count, id) != taa_extra.begin() + taa_extra_count)
        return;
    taa_extra[taa_extra_count++] = id;
}

// rnc: 1.09 native, right after the upscale wrote taa_out: the temporal AA's other storage images
// (taa_extra) get the same picture, bit for bit (copyImage: one 32-bit compatibility class), so the
// sharpen reads this frame's upscale whichever of them it samples. Without it, after a galactic map
// trip the sharpen sampled, every other frame, an image only the game's own AA had written (the
// last cutscene's picture): the flicker.
void RncUpscaler::CopyToTaaExtras() {
    if (!taa_extra_count) return;
    using S = vk::PipelineStageFlagBits2;
    using A = vk::AccessFlagBits2;
    runtime->FlushBarriers(); // the binding's own transitions first: barriers in one batch do not chain
    auto& from = texture_cache->GetImage(taa_out);
    bool from_ready = false;
    for (u32 i = 0; i < taa_extra_count; ++i) {
        auto& to = texture_cache->GetImage(taa_extra[i]);
        const bool fits = to.info.size.width >= output.width && to.info.size.height >= output.height &&
                          VideoCore::IsVulkanFormatCompatible(from.info.pixel_format, to.info.pixel_format);
        if (!fits) {
            if (trace) Say("frame {}: the temporal AA's image {} ({}x{} {}) cannot take the upscale", frame,
                           Where(taa_extra[i]), to.info.size.width, to.info.size.height,
                           vk::to_string(to.info.pixel_format));
            continue;
        }
        if (!from_ready) runtime->Transit(&from, vk::ImageLayout::eTransferSrcOptimal, S::eCopy, A::eTransferRead);
        from_ready = true;
        runtime->Transit(&to, vk::ImageLayout::eTransferDstOptimal, S::eCopy, A::eTransferWrite);
        runtime->FlushBarriers();
        scheduler->EndRendering();
        const vk::Image src = from.GetImage(), dst = to.GetImage();
        const vk::ImageSubresourceLayers layers{vk::ImageAspectFlagBits::eColor, 0, 0, 1};
        const vk::ImageCopy region{.srcSubresource = layers, .srcOffset = {}, .dstSubresource = layers, .dstOffset = {},
                                   .extent = {output.width, output.height, 1}};
        scheduler->Record([=](vk::CommandBuffer cmd) {
            cmd.copyImage(src, vk::ImageLayout::eTransferSrcOptimal, dst, vk::ImageLayout::eTransferDstOptimal, region);
        });
        // As the skipped temporal AA left it: a storage image.
        runtime->Transit(&to, vk::ImageLayout::eGeneral, S::eAllCommands, A::eShaderRead | A::eShaderWrite);
        runtime->FlushBarriers();
        if (extra_copies++ == 0 || (trace && extra_copies % 600 == 0))
            Say("the temporal AA writes {} too ({}x{} {}, the upscale wrote {}): the upscale is copied there "
                "(frame {}, {} so far)",
                Where(taa_extra[i]), to.info.size.width, to.info.size.height, vk::to_string(to.info.pixel_format),
                Where(taa_out), frame, extra_copies);
    }
}

bool RncUpscaler::SkipGameAa(u64 cs_hash) {
    if (RncSettings::Get().anti_aliasing.load(std::memory_order_relaxed) != RncUpscale::AaOff) return false;
    const bool at_output = render.width >= output.width && render.height >= output.height;
    if (!RncUpscale::SkipGameAa(cs_hash, RncUpscale::build, at_output)) return false;
    static bool said = false;
    if (!said) Say("anti_aliasing=off: the game's SMAA is left out (cs {:08x})", u32(cs_hash));
    said = true;
    return true;
}

bool RncUpscaler::UseContext(bool hdr) {
    if (context.hdr == hdr) return true;
    auto desc = context;
    desc.hdr = hdr;
    scheduler->Finish(); // the old context's work is done before it goes
    if (backend->CreateContext(desc)) {
        context = desc;
        reset_next = true;
        Say("{} context remade for {} colour", backend->Name(), hdr ? "HDR (the temporal AA's scene)" : "LDR");
        return true;
    }
    Say("{} cannot make a context for {} colour; not applied to the picture", backend->Name(), hdr ? "HDR" : "LDR");
    apply_enabled = false;
    backend->CreateContext(context); // back to the one that worked
    return false;
}

bool RncUpscaler::RecordUpscale(VideoCore::ImageId target, bool swap_rb) {
    // 1.09 below a 4K display, or at it (NativeHdr): the temporal AA's HDR scene, into its
    // output-size target.
    const bool hdr = hdr_color && target == hdr_target;
    if (hdr) {
        static const bool blit_ok = bool(instance->GetPhysicalDevice()
                                             .getFormatProperties(vk::Format::eB10G11R11UfloatPack32)
                                             .optimalTilingFeatures & vk::FormatFeatureFlagBits::eBlitDst);
        if (!blit_ok) {
            static bool said = false;
            if (!said) Say("this GPU cannot copy into the HDR scene (B10G11R11 blit); not applied to the picture");
            said = true;
            return false;
        }
    }
    if (!UseContext(hdr)) return false;
    auto& c = texture_cache->GetImage(hdr ? hdr_color : color);
    auto& v = texture_cache->GetImage(velocity);
    auto& z = texture_cache->GetImage(scene_depth);
    auto& t = texture_cache->GetImage(target);
    if (t.info.size.width != output.width || t.info.size.height != output.height) return false;
    // 1.09 at the output size: the colour is the display buffer itself (read, then overwritten).
    const bool in_place = target == color;
    const vk::ImageView depth_view = View(z);
    const vk::ImageView velocity_view = View(v);
    if (!depth_view || !velocity_view) return false;
    upscaled = true;
    using S = vk::PipelineStageFlagBits2;
    using A = vk::AccessFlagBits2;
    runtime->Transit(&c, vk::ImageLayout::eShaderReadOnlyOptimal, S::eComputeShader, A::eShaderRead);
    runtime->Transit(&v, vk::ImageLayout::eShaderReadOnlyOptimal, S::eComputeShader, A::eShaderRead);
    runtime->Transit(&z, vk::ImageLayout::eShaderReadOnlyOptimal, S::eComputeShader, A::eShaderRead);
    if (!in_place) runtime->Transit(&t, vk::ImageLayout::eTransferDstOptimal, S::eBlit, A::eTransferWrite);
    runtime->FlushBarriers();
    scheduler->EndRendering();
    const vk::ImageLayout z_layout = z.backing->state.layout, v_layout = v.backing->state.layout;
    const vk::Image display = t.GetImage();
    const bool reset = reset_next || last_upscale_frame + 1 != frame;
    reset_next = false;
    last_upscale_frame = frame;
    // MVs are written in UV units (prepare pass): scaled to render pixels.
    const auto mv = Pair("RNC_UPSCALER_MV_SCALE", {float(render.width), float(render.height)});
    // FSR wants near > far with inverted depth (ffx_fsr3upscaler.cpp, its debug checker).
    const auto& jit = RncUpscale::build == 1 ? game_jitter : jitter;
    UpscaleFrame f{jit[0], jit[1], mv[0], mv[1], frame_ms, far_plane, near_plane, fov_y, reset};
    // rnc: setting sharpness (live, this frame's): the backend's own RCAS (FSR), else the runner's RCAS
    // pass on the upscaled image before its copy (DLSS/DLAA have no sharpening). 0: neither runs.
    auto& sharpen = RncSharpenPass::Get();
    const int level = std::clamp(RncSettings::Get().sharpness.load(std::memory_order_relaxed),
                                 RncUpscale::SharpnessMin, RncUpscale::SharpnessMax);
    f.sharpness = backend->Sharpens() ? RncUpscale::SharpnessAmount(level) : 0.0f;
    const bool rcas = !backend->Sharpens() && sharpen.Level() > 0 && sharpen.Prepare(output);
    const RncSharpenPass::Pass rcas_pass = rcas ? sharpen.For(level, hdr) : RncSharpenPass::Pass{};
    const vk::ImageView color_view = View(c);
    if (!color_view) return false;
    const UpscaleImage color_in{c.GetImage(), color_view, c.info.pixel_format, render, c.backing->state.layout};
    const UpscaleImage motion_in{motion.image, motion.view, motion.format, render};
    const UpscaleImage depth_in{depth_copy.image, depth_copy.view, depth_copy.format, render};
    const UpscaleImage out{out_image.image, out_image.view, out_image.format, output, vk::ImageLayout::eGeneral};
    // The camera pass's constants (push constants: m0-m3, ray, proj, size, lin).
    std::array<float, 32> push{};
    const bool have_camera = camera_slots == 3;
    std::copy(camera.begin(), camera.end(), push.begin());
    push[24] = have_camera ? camera[24] : float(render.width);
    push[25] = have_camera ? camera[25] : float(render.height);
    push[28] = linear[0];
    push[29] = linear[1];
    push[30] = have_camera && RncUpscale::build != 1 ? 1.0f : 0.0f;
    push[31] = RncUpscale::build == 1 ? 1.0f : 0.0f; // 1.09: RG16F motion in pixels
    const vk::ImageLayout out_layout = out_image.layout;
    out_image.layout = rcas ? vk::ImageLayout::eGeneral : vk::ImageLayout::eTransferSrcOptimal;
    auto* b = backend;
    auto* evaluate_failed_flag = &evaluate_failed;
    const vk::Pipeline pipeline = prepare_pipeline, swap = swap_rb ? swap_pipeline : vk::Pipeline{};
    const vk::PipelineLayout layout = prepare_layout;
    const vk::Sampler sampler = nearest;
    const vk::Extent2D r = render, o = output;
    const auto record = [=](vk::CommandBuffer cmd) {
        const vk::ImageSubresourceRange color_range{vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1};
        const auto barrier = [&](vk::Image image, vk::PipelineStageFlags2 src_stage, vk::AccessFlags2 src,
                                 vk::PipelineStageFlags2 dst_stage, vk::AccessFlags2 dst, vk::ImageLayout from,
                                 vk::ImageLayout to) {
            return vk::ImageMemoryBarrier2{.srcStageMask = src_stage,
                                           .srcAccessMask = src,
                                           .dstStageMask = dst_stage,
                                           .dstAccessMask = dst,
                                           .oldLayout = from,
                                           .newLayout = to,
                                           .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                                           .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                                           .image = image,
                                           .subresourceRange = color_range};
        };
        const auto barriers = [&](std::span<const vk::ImageMemoryBarrier2> images) {
            cmd.pipelineBarrier2(vk::DependencyInfo{.imageMemoryBarrierCount = u32(images.size()),
                                                    .pImageMemoryBarriers = images.data()});
        };
        // Depth -> R32F and the game's motion -> RG16F UV offsets (previous contents discarded).
        const std::array to_write{
            barrier(depth_in.image, S::eAllCommands, A::eNone, S::eComputeShader, A::eShaderWrite,
                    vk::ImageLayout::eUndefined, vk::ImageLayout::eGeneral),
            barrier(motion_in.image, S::eAllCommands, A::eNone, S::eComputeShader, A::eShaderWrite,
                    vk::ImageLayout::eUndefined, vk::ImageLayout::eGeneral)};
        barriers(to_write);
        const vk::DescriptorImageInfo depth_info{sampler, depth_view, z_layout};
        const vk::DescriptorImageInfo velocity_info{sampler, velocity_view, v_layout};
        const vk::DescriptorImageInfo depth_out{{}, depth_in.view, vk::ImageLayout::eGeneral};
        const vk::DescriptorImageInfo motion_out{{}, motion_in.view, vk::ImageLayout::eGeneral};
        const auto write = [](u32 binding, vk::DescriptorType type, const vk::DescriptorImageInfo* info) {
            return vk::WriteDescriptorSet{
                .dstBinding = binding, .descriptorCount = 1, .descriptorType = type, .pImageInfo = info};
        };
        const std::array writes{write(0, vk::DescriptorType::eCombinedImageSampler, &depth_info),
                                write(1, vk::DescriptorType::eCombinedImageSampler, &velocity_info),
                                write(2, vk::DescriptorType::eStorageImage, &depth_out),
                                write(3, vk::DescriptorType::eStorageImage, &motion_out)};
        cmd.bindPipeline(vk::PipelineBindPoint::eCompute, pipeline);
        cmd.pushDescriptorSetKHR(vk::PipelineBindPoint::eCompute, layout, 0, writes);
        cmd.pushConstants(layout, vk::ShaderStageFlagBits::eCompute, 0, sizeof(push), push.data());
        cmd.dispatch((r.width + 7) / 8, (r.height + 7) / 8, 1);
        const std::array ready{
            barrier(depth_in.image, S::eComputeShader, A::eShaderWrite, S::eComputeShader, A::eShaderRead,
                    vk::ImageLayout::eGeneral, vk::ImageLayout::eShaderReadOnlyOptimal),
            barrier(motion_in.image, S::eComputeShader, A::eShaderWrite, S::eComputeShader, A::eShaderRead,
                    vk::ImageLayout::eGeneral, vk::ImageLayout::eShaderReadOnlyOptimal),
            barrier(out.image, S::eAllCommands, A::eTransferRead, S::eComputeShader, A::eShaderWrite, out_layout,
                    vk::ImageLayout::eGeneral)};
        barriers(ready);
        if (!b->Evaluate(cmd, color_in, depth_in, motion_in, out, f) && b->Broken())
            evaluate_failed_flag->store(true, std::memory_order_relaxed); // Advance falls back
        if (swap) {
            // The display buffer keeps red and blue the other way round (its target is swizzled).
            const auto rw = barrier(out.image, S::eAllCommands, A::eShaderWrite, S::eComputeShader,
                                    A::eShaderRead | A::eShaderWrite, vk::ImageLayout::eGeneral, vk::ImageLayout::eGeneral);
            barriers({&rw, 1});
            const vk::DescriptorImageInfo picture{{}, out.view, vk::ImageLayout::eGeneral};
            const auto picture_write = write(3, vk::DescriptorType::eStorageImage, &picture);
            cmd.bindPipeline(vk::PipelineBindPoint::eCompute, swap);
            cmd.pushDescriptorSetKHR(vk::PipelineBindPoint::eCompute, layout, 0, picture_write);
            cmd.dispatch((o.width + 7) / 8, (o.height + 7) / 8, 1);
        }
        // The upscale replaces the vertical pass's output; the HUD is drawn over it later.
        vk::Image copy_from = out.image;
        if (rcas) {
            // rnc: sharpened by the runner's RCAS (rnc_sharpen_pass.h); the copy takes its output.
            const auto to_read = barrier(out.image, S::eAllCommands, A::eShaderWrite, S::eComputeShader, A::eShaderRead,
                                         vk::ImageLayout::eGeneral, vk::ImageLayout::eGeneral);
            barriers({&to_read, 1});
            rcas_pass.Record(cmd, out.view, vk::ImageLayout::eGeneral);
            copy_from = rcas_pass.output;
        } else {
            const auto to_copy = barrier(out.image, S::eAllCommands, A::eShaderWrite, S::eBlit, A::eTransferRead,
                                         vk::ImageLayout::eGeneral, vk::ImageLayout::eTransferSrcOptimal);
            barriers({&to_copy, 1});
        }
        const vk::ImageSubresourceLayers layers{vk::ImageAspectFlagBits::eColor, 0, 0, 1};
        const std::array<vk::Offset3D, 2> whole{vk::Offset3D{0, 0, 0}, vk::Offset3D{s32(o.width), s32(o.height), 1}};
        const vk::ImageBlit region{.srcSubresource = layers, .srcOffsets = whole, .dstSubresource = layers, .dstOffsets = whole};
        // In place (1.09 native): the colour leaves its read layout for the copy and returns to it.
        const auto display_to = barrier(display, S::eAllCommands, A::eShaderRead, S::eBlit, A::eTransferWrite,
                                        vk::ImageLayout::eShaderReadOnlyOptimal, vk::ImageLayout::eTransferDstOptimal);
        if (in_place) barriers({&display_to, 1});
        cmd.blitImage(copy_from, vk::ImageLayout::eTransferSrcOptimal, display, vk::ImageLayout::eTransferDstOptimal,
                      region, vk::Filter::eNearest);
        const auto display_back = barrier(display, S::eBlit, A::eTransferWrite, S::eAllCommands,
                                          A::eShaderRead | A::eShaderWrite | A::eColorAttachmentWrite,
                                          vk::ImageLayout::eTransferDstOptimal, vk::ImageLayout::eShaderReadOnlyOptimal);
        if (in_place) barriers({&display_back, 1});
    };
    // RNC_GPU_PROFILE: the upscale (prepare, upscaler, swap, copy) as its own label; with the runner's
    // RCAS another one (the difference is the RCAS pass's cost).
    if (auto* profiler = GpuProfiler::Get()) {
        if (rcas) profiler->Mark(0x5C41E2ull, [&] { return "upscaler: prepare + " + b->Name() + " + RCAS + copy"; });
        else profiler->Mark(0x5C41E0ull, [&] { return "upscaler: prepare + " + b->Name() + " + copy"; });
    }
    // A backend with per-frame state of its own (FSR 4 add-on) records on this thread.
    if (b->Direct()) record(scheduler->CommandBuffer());
    else scheduler->Record(record);
    if (trace && frame % 300 == 1) {
        Say("upscale recorded: frame {}, jitter {:.3f},{:.3f}, mv scale {},{}, camera {} near {} far {} fov {:.3f}{}{}{}{}",
            frame, jit[0], jit[1], mv[0], mv[1], have_camera ? "found" : "not found", near_plane, far_plane,
            fov_y, swap_rb ? ", red/blue swapped" : "", reset ? ", reset" : "", hdr ? ", HDR scene" : "",
            level ? fmt::format(", sharpness {} ({})", level, rcas ? "runner's RCAS" : f.sharpness > 0 ? "backend RCAS" : "none")
                  : std::string{});
    }
    return true;
}

void RncUpscaler::OnConstants(u64 stage_hash, u32 slot, const void* data, u64 size) {
    // Camera velocity pass PS 3effce92: slot 1 floats 0-27 = reprojection
    // rows, view ray, ViewToScreen, size and limit; slot 0 floats 108-109 = linear depth.
    if (!RncUpscale::IsCameraPass(stage_hash)) return;
    const auto* f = static_cast<const float*>(data);
    // 1.09 VelocityGen (PS 2a0823d9): slot 1 = PSVelocityGenCB, 24 floats (the same reprojection
    // rows, view ray and unjittered ViewToScreen); slot 0 = the per-viewport constants: linear
    // depth at 108-109, the render size at 120-121, the jittered ViewToScreen offset at 38-39.
    const bool gen = RncUpscale::Classify(stage_hash) == RncUpscale::Pass::VelocityGen;
    if (gen && slot == 1 && size >= 24 * sizeof(float)) {
        std::memcpy(camera.data(), f, 24 * sizeof(float));
        camera_slots |= 2;
        if (RncUpscale::IsCameraCut(camera.data())) {
            if (trace && !reset_next) Say("camera cut (frame {}): history reset", frame);
            reset_next = true;
        }
    } else if (gen && slot == 0 && size >= 122 * sizeof(float)) {
        linear = {f[108], f[109]};
        camera[24] = f[120];
        camera[25] = f[121];
        game_jitter = {(f[38] - 0.5f) * f[120], (f[39] - 0.5f) * f[121]};
        camera_slots |= 1;
    } else if (gen) {
    } else if (slot == 1 && size >= sizeof(camera)) {
        std::memcpy(camera.data(), f, sizeof(camera));
        camera_slots |= 2;
        // A camera cut (scene change, respawn, cutscene shot): the upscale starts over.
        if (RncUpscale::IsCameraCut(camera.data())) {
            if (trace && !reset_next) Say("camera cut (frame {}): history reset", frame);
            reset_next = true;
        }
    } else if (slot == 0 && size >= 110 * sizeof(float)) {
        linear = {f[108], f[109]};
        camera_slots |= 1;
    }
    if (camera_slots == 3) {
        const auto cam = RncUpscale::CameraFrom(linear[0], linear[1], camera[21]);
        if (cam.near_plane > 0.0f && cam.far_plane > cam.near_plane && cam.far_plane < 1e7f) {
            near_plane = cam.near_plane;
            far_plane = cam.far_plane;
        }
        if (cam.fov_y > 0.05f && cam.fov_y < 3.0f) fov_y = cam.fov_y;
    }
}

void RncUpscaler::Dump() {
    // RNC_UPSCALER_DUMP: the images of one frame as raw files (RNC_UPSCALER_DUMP_DIR, else
    // /tmp/rnc-pc-upscaler): f<frame>_<role>_<w>x<h>_<format>.raw, rows tightly packed.
    const char* env = std::getenv("RNC_UPSCALER_DUMP_DIR");
    const std::filesystem::path dir = env && env[0] ? env : "/tmp/rnc-pc-upscaler";
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    const auto write = [&](const char* role, vk::Extent2D e, vk::Format format, u64 texel) {
        scheduler->Finish();
        void* mapped = nullptr;
        if (instance->GetDevice().mapMemory(dump_memory, 0, VK_WHOLE_SIZE, {}, &mapped) != vk::Result::eSuccess) return;
        const auto name = fmt::format("f{}_{}_{}x{}_{}.raw", frame, role, e.width, e.height, vk::to_string(format));
        std::ofstream file(dir / name, std::ios::binary);
        file.write(static_cast<const char*>(mapped), std::streamsize(u64(e.width) * e.height * texel));
        instance->GetDevice().unmapMemory(dump_memory);
        Say("dumped {}", (dir / name).string());
    };
    const vk::Buffer dst = dump_buffer;
    const auto save = [&](const char* role, VideoCore::ImageId id) {
        if (!id) return;
        auto& image = texture_cache->GetImage(id);
        const vk::Extent2D e{image.info.size.width, image.info.size.height};
        if (u64(e.width) * e.height * 8 > dump_size) return;
        runtime->Transit(&image, vk::ImageLayout::eTransferSrcOptimal, vk::PipelineStageFlagBits2::eTransfer,
                         vk::AccessFlagBits2::eTransferRead);
        runtime->FlushBarriers();
        scheduler->EndRendering();
        const vk::Image src = image.GetImage();
        const vk::ImageAspectFlags aspect = CopyAspect(image);
        scheduler->Record([=](vk::CommandBuffer cmd) {
            cmd.copyImageToBuffer(src, vk::ImageLayout::eTransferSrcOptimal, dst,
                                  vk::BufferImageCopy{.imageSubresource = {aspect, 0, 0, 1},
                                                      .imageExtent = {e.width, e.height, 1}});
        });
        write(role, e, image.info.pixel_format, image.info.props.is_depth ? 4 : TexelBytes(image.info.pixel_format));
    };
    // The prepare pass's motion (UV offsets), when this frame was upscaled.
    const auto save_own = [&](const char* role, OwnImage& image) {
        scheduler->EndRendering();
        const vk::Image src = image.image;
        const vk::Extent2D e = image.extent;
        const vk::ImageLayout from = image.layout == vk::ImageLayout::eUndefined ? vk::ImageLayout::eShaderReadOnlyOptimal : image.layout;
        scheduler->Record([=](vk::CommandBuffer cmd) {
            const vk::ImageMemoryBarrier2 b{.srcStageMask = vk::PipelineStageFlagBits2::eAllCommands,
                                            .srcAccessMask = vk::AccessFlagBits2::eMemoryWrite,
                                            .dstStageMask = vk::PipelineStageFlagBits2::eTransfer,
                                            .dstAccessMask = vk::AccessFlagBits2::eTransferRead,
                                            .oldLayout = from,
                                            .newLayout = vk::ImageLayout::eTransferSrcOptimal,
                                            .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                                            .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                                            .image = src,
                                            .subresourceRange = {vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1}};
            cmd.pipelineBarrier2(vk::DependencyInfo{.imageMemoryBarrierCount = 1, .pImageMemoryBarriers = &b});
            cmd.copyImageToBuffer(src, vk::ImageLayout::eTransferSrcOptimal, dst,
                                  vk::BufferImageCopy{.imageSubresource = {vk::ImageAspectFlagBits::eColor, 0, 0, 1},
                                                      .imageExtent = {e.width, e.height, 1}});
        });
        image.layout = vk::ImageLayout::eTransferSrcOptimal;
        write(role, e, image.format, TexelBytes(image.format));
    };
    save("velocity", velocity);
    save("color", color);
    save("depth", scene_depth);
    if (upscaled) {
        save_own("motion", motion);
        save_own("output", out_image);
    }
    if (camera_slots == 3) {
        std::ofstream file(dir / fmt::format("f{}_camera.txt", frame));
        for (const float v : camera) file << v << ' ';
        file << '\n' << linear[0] << ' ' << linear[1] << '\n';
    }
}

// A display pass starts (a draw into a display buffer: the scale-up, then the HUD): the frame's
// images stay until the next frame's scene begins (OnDraw), or until the next display pass when
// no scene was drawn since the last one (menus, videos; also the first menu frame after gameplay,
// whose state is the last scene's).
// Without a backend it is called only for a switch the VIDEO page asked for (SwitchWanted).
void RncUpscaler::OnFrame() {
    opened_at_display = false;
    if (!Running()) Switch();
    else if (display_seen && !scene_since_display) {
        Advance();
        opened_at_display = true;
    }
    scene_since_display = false;
    if (Running()) display_seen = true;
}

// For the trace: an image's guest address (as frame captures list it), or "no".
std::string RncUpscaler::Where(VideoCore::ImageId id) const {
    if (!id) return "no";
    return fmt::format("{:#x}", texture_cache->GetImage(id).info.guest_address);
}

// 1.09 native (NativeHdr), at the end of a frame: says when the upscale (re)takes the temporal AA's
// place and when a frame keeps the game's own (with the inputs it lacked); changes only, capped.
void RncUpscaler::SayNative() {
    if (!NativeHdr() || !Running() || !apply_enabled) return;
    static const bool every_frame = [] { const char* v = std::getenv("RNC_UPSCALER_TRACE"); return v && v[0] == '2'; }();
    if (trace && (every_frame || frame % 600 < 16))
        Say("frame {}: jitter {:.3f},{:.3f}, native {}, scene {}, output {}, sharpen reads it {}", frame, game_jitter[0],
            game_jitter[1], native_upscaled, taa_scene_bound ? "bound" : "no", Where(taa_out), sharpen_reads_out);
    const int state = native_upscaled ? 1 : 0;
    if (state == native_said || (native_said < 0 && !state && !apply_frame)) return;
    native_said = state;
    if (++native_lines > 40) return;
    if (state)
        Say("native AA on the HDR scene, where the game's temporal AA runs (before the bloom, lens flare and tone "
            "map): {} from frame {}", backend->Name(), frame);
    else
        Say("native AA on the HDR scene: frame {} keeps the game's temporal AA (applying {}, motion {}, depth {}, "
            "scene bound {}, output {}, upscaled {})",
            frame, apply_frame, bool(velocity), bool(scene_depth), taa_scene_bound, bool(taa_out), upscaled);
    if (native_lines == 40) Say("native AA on the HDR scene: further changes not logged");
}

void RncUpscaler::Advance() {
    display_seen = false;
    const auto now = std::chrono::steady_clock::now();
    if (frame) frame_ms = std::clamp(std::chrono::duration<float, std::milli>(now - last_frame_time).count(), 1.0f, 200.0f);
    last_frame_time = now;
    // RNC_UPSCALER_DUMP_TRIGGER: the dumps wait until that file exists (it is then removed).
    static const char* dump_trigger = std::getenv("RNC_UPSCALER_DUMP_TRIGGER");
    if (dump_trigger && dump_trigger[0] && !dump_armed && dump_frames > 0) {
        std::error_code ec;
        dump_armed = std::filesystem::remove(dump_trigger, ec);
    }
    if (dump_frames > 0 && (dump_armed || !dump_trigger || !dump_trigger[0]) && packed && velocity && color) {
        Dump();
        --dump_frames;
    }
    if (trace && (seen != logged || frame % 600 == 0)) {
        Say("passes this frame: {}{}", seen_detail.empty() ? "none" : seen_detail,
            fmt::format("; scene depth {}, motion {}, colour {}, scale-up {}{}, camera {}, upscaled {}",
                        Where(scene_depth), Where(velocity), Where(upsample_seen ? hdr_color : color), horz_seen ? "horizontal " : "",
                        vert_seen ? "vertical" : "no", camera_slots == 3 ? "yes" : "no", upscaled));
        logged = seen;
    }
    SayNative();
    const bool was_applying = apply_frame;
    if (trace && was_applying && !upscaled && frame % 60 < 4)
        Say("frame {} not upscaled: colour {}, motion {}, depth {}, scale-up {}{}, packed {}, skipped {}", frame,
            Where(color), Where(velocity), Where(scene_depth), horz_seen ? "horizontal " : "", vert_seen ? "vertical" : "no",
            packed, skipping);
    // Substitute next frame when this one had every input and the whole scale-up (so the
    // horizontal pass is only left out when its vertical pass follows).
    const bool picture = upsample_seen ? hdr_color && hdr_target
                                       : (taa_scene_bound && taa_out) || (!native_hdr_used && color && vert_seen);
    apply_frame = apply_enabled && packed && velocity && scene_depth && picture && (was_applying ? upscaled : true);
    if (apply_frame != was_applying || (was_applying && !upscaled)) {
        Say("{} the picture (frame {})", apply_frame ? "upscaling" : "not upscaling", frame);
    }
    ++frame;
    const auto j = RncUpscale::JitterOffset(frame, phases);
    jitter = {j.x, j.y};
    last_scene_depth = scene_depth;
    seen = 0;
    seen_detail.clear();
    depth_votes.clear();
    velocity = color = hdr_color = hdr_target = taa_out = {};
    taa_extra_count = 0;
    taa_binds.clear();
    packed = upscaled = skipping = horz_seen = vert_seen = upsample_seen = false;
    native_upscaled = taa_scene_bound = sharpen_reads_out = false;
    camera_slots = 0;
    bound_color = bound_mid = false;
    // The running backend failed (Evaluate): the next candidate, between frames. Else the VIDEO page
    // changed the upscaler: between frames, before the next one's passes.
    if (evaluate_failed.exchange(false, std::memory_order_relaxed)) Fallback();
    else if (SwitchWanted()) Switch();
}
} // namespace Vulkan

// rnc: the render size for the game's RenderBuffers (src/runtime_render_size.c), fixed for the run by
// RncUpscaler::Init: 0 when no upscaler started or it renders at the output size.
extern "C" int rnc_upscale_render_size(int* width, int* height) {
    const auto& u = Vulkan::RncUpscaler::Get();
    const auto size = u.RenderSize();
    if (!size.width || !size.height || (size.width >= u.OutputSize().width && size.height >= u.OutputSize().height))
        return 0;
    *width = int(size.width);
    *height = int(size.height);
    return 1;
}

// rnc: the Display page's upscaler choices (rnc_upscaler.h): the files each backend loads, as its
// own start checks them, and the GPU vendor DLSS (NVIDIA) and AMD FSR 4.1 (AMD) need.
bool Vulkan::RncUpscalerInstalled(int backend, uint32_t vendor_id) {
    namespace fs = std::filesystem;
    const auto dir = RncLibrary::ExecutableDirectory();
    switch (backend) {
    case RncUpscale::Off:
    case RncUpscale::Auto: return true;
    case RncUpscale::Fsr3: return fs::is_regular_file(dir / Fsr3Name);
    case RncUpscale::Fsr4:
        return fs::is_regular_file(Fsr4Directory() / Fsr4AddonName) && fs::is_regular_file(Fsr4Directory() / Fsr4ModelProbe);
    case RncUpscale::AmdFsr4:
        return vendor_id == 0x1002 && fs::is_regular_file(dir / "amd_fsr" / AmdFsrLoader) &&
               std::all_of(AmdFsrDlls.begin(), AmdFsrDlls.end(),
                           [&](const char* dll) { return fs::is_regular_file(dir / "amd_fsr" / dll); });
    case RncUpscale::Dlss:
        return vendor_id == NvidiaVendorId && fs::is_regular_file(dir / DlssBridgeName) && HasNgxRuntime(dir);
    default: return false;
    }
}
