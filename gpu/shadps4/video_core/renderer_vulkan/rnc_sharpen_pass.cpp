// SPDX-License-Identifier: GPL-2.0-or-later
// rnc: the runner's standalone sharpening (rnc_sharpen_pass.h).

#include <algorithm>
#include <array>
#include <string>
#include <utility>
#include <cstdio>
#include <cstdlib>

#include <fmt/format.h>

#include "rnc_settings.h"
#include "rnc_sharpen.h" // gpu/shim: the page's status
#include "rnc_upscaler_math.h"
#include "video_core/host_shaders/rnc_rcas_comp.h"
#include "video_core/renderer_vulkan/rnc_sharpen_pass.h"
#include "video_core/renderer_vulkan/vk_gpu_profiler.h"
#include "video_core/renderer_vulkan/vk_instance.h"
#include "video_core/renderer_vulkan/vk_runtime.h"
#include "video_core/renderer_vulkan/vk_scheduler.h"
#include "video_core/renderer_vulkan/vk_shader_util.h"
#include "video_core/texture_cache/image.h"

#include <vk_mem_alloc.h>

namespace Vulkan {

namespace {
// The pass's lines go to stdout in the runner's style, as the upscaler's do.
template <typename... Args>
void Say(fmt::format_string<Args...> format, Args&&... args) {
    std::printf("Sharpen: %s\n", fmt::format(format, std::forward<Args>(args)...).c_str());
    std::fflush(stdout);
}

bool Trace() {
    static const bool on = [] {
        const char* v = std::getenv("RNC_UPSCALER_TRACE");
        return v && v[0] && v[0] != '0';
    }();
    return on;
}
} // namespace

extern "C" int rnc_debug_mode(void); // gpu/rnc_gpu.h

void RncSharpenPass::PollDebugFile() {
    static const char* file = [] () -> const char* {
        const char* path = std::getenv("RNC_SHARPNESS_FILE");
        return path && path[0] && rnc_debug_mode() ? path : nullptr;
    }();
    static u32 flips = 0;
    if (!file || ++flips % 15) return; // a few times a second
    FILE* f = std::fopen(file, "r");
    if (!f) return;
    char text[32] = {};
    const size_t n = std::fread(text, 1, sizeof(text) - 1, f);
    std::fclose(f);
    if (std::remove(file) != 0) return;
    std::string value(text, n);
    value.erase(value.find_last_not_of(" \t\r\n") + 1);
    RncSettings::Parse(RncSettings::Get(), "sharpness", value); // as a settings page sets a live key
    Say("sharpness {} (debug: RNC_SHARPNESS_FILE)", RncSettings::Get().sharpness.load());
}

RncSharpenPass& RncSharpenPass::Get() {
    static RncSharpenPass sharpen;
    return sharpen;
}

// The pass: push descriptors (as the upscaler's prepare pass) for the source and the output, 8 bytes
// of push constants. Needs nothing beyond Vulkan 1.3 and VK_KHR_push_descriptor, which the renderer
// already uses: works on every GPU the runner runs on.
void RncSharpenPass::Init(const Instance& instance_, Scheduler& scheduler_, Runtime& runtime_) {
    instance = &instance_;
    scheduler = &scheduler_;
    runtime = &runtime_;
    const vk::Device device = instance->GetDevice();
    const auto fail = [&](const char* why) {
        ::RncSharpen::standalone_ready = false;
        Say("the RCAS pass cannot run on this GPU ({}): only an FSR upscaler sharpens", why);
    };
    if (instance->MaxPushDescriptors() < 2) return fail("no push descriptors");
    using D = vk::DescriptorType;
    const std::array bindings{
        vk::DescriptorSetLayoutBinding{.binding = 0, .descriptorType = D::eCombinedImageSampler, .descriptorCount = 1,
                                       .stageFlags = vk::ShaderStageFlagBits::eCompute},
        vk::DescriptorSetLayoutBinding{.binding = 1, .descriptorType = D::eStorageImage, .descriptorCount = 1,
                                       .stageFlags = vk::ShaderStageFlagBits::eCompute}};
    auto [lr, set] = device.createDescriptorSetLayout({.flags = vk::DescriptorSetLayoutCreateFlagBits::ePushDescriptorKHR,
                                                       .bindingCount = u32(bindings.size()),
                                                       .pBindings = bindings.data()});
    if (lr != vk::Result::eSuccess) return fail("descriptor set layout");
    set_layout = set;
    const vk::PushConstantRange range{.stageFlags = vk::ShaderStageFlagBits::eCompute, .offset = 0, .size = 8};
    auto [pr, pipeline_layout] = device.createPipelineLayout(
        {.setLayoutCount = 1, .pSetLayouts = &set_layout, .pushConstantRangeCount = 1, .pPushConstantRanges = &range});
    if (pr != vk::Result::eSuccess) return fail("pipeline layout");
    layout = pipeline_layout;
    const auto module = CompileSPV(RNC_RCAS_COMP, device);
    auto [cr, compute] = device.createComputePipeline(
        {}, {.stage = {.stage = vk::ShaderStageFlagBits::eCompute, .module = module, .pName = "main"}, .layout = layout});
    device.destroyShaderModule(module);
    if (cr != vk::Result::eSuccess) return fail("compute pipeline");
    auto [sr, nearest] = device.createSampler({.magFilter = vk::Filter::eNearest,
                                               .minFilter = vk::Filter::eNearest,
                                               .mipmapMode = vk::SamplerMipmapMode::eNearest,
                                               .addressModeU = vk::SamplerAddressMode::eClampToEdge,
                                               .addressModeV = vk::SamplerAddressMode::eClampToEdge,
                                               .addressModeW = vk::SamplerAddressMode::eClampToEdge,
                                               .maxLod = 0.0f});
    if (sr != vk::Result::eSuccess) return fail("sampler");
    // The output is RGBA16F (a storage and blit-source format every Vulkan GPU has) and goes back by a
    // blit, which converts it to the target's format.
    const auto out_features = instance->GetPhysicalDevice().getFormatProperties(vk::Format::eR16G16B16A16Sfloat);
    if (!(out_features.optimalTilingFeatures & vk::FormatFeatureFlagBits::eStorageImage) ||
        !(out_features.optimalTilingFeatures & vk::FormatFeatureFlagBits::eBlitSrc))
        return fail("RGBA16F storage");
    sampler = nearest;
    pipeline = compute;
    const auto status = ::RncSharpen::Current();
    Say("sharpness {} (0-10, live); {}", status.level, status.note);
}

int RncSharpenPass::Level() const {
    if (!Ready()) return 0;
    return std::clamp(RncSettings::Get().sharpness.load(std::memory_order_relaxed), RncUpscale::SharpnessMin,
                      RncUpscale::SharpnessMax);
}

bool RncSharpenPass::Prepare(vk::Extent2D extent) {
    if (output.image && output.extent == extent) return true;
    const vk::Device device = instance->GetDevice();
    if (output.image) {
        scheduler->Finish(); // the old one may still be read by a blit in flight
        device.destroyImageView(output.view);
        vmaDestroyImage(instance->GetAllocator(), static_cast<VkImage>(output.image), output.allocation);
        output = {};
    }
    const vk::ImageCreateInfo info{.imageType = vk::ImageType::e2D,
                                   .format = vk::Format::eR16G16B16A16Sfloat,
                                   .extent = {extent.width, extent.height, 1},
                                   .mipLevels = 1,
                                   .arrayLayers = 1,
                                   .samples = vk::SampleCountFlagBits::e1,
                                   .tiling = vk::ImageTiling::eOptimal,
                                   .usage = vk::ImageUsageFlagBits::eStorage | vk::ImageUsageFlagBits::eTransferSrc};
    const VkImageCreateInfo raw = static_cast<VkImageCreateInfo>(info);
    const VmaAllocationCreateInfo alloc{.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE};
    VkImage image{};
    if (vmaCreateImage(instance->GetAllocator(), &raw, &alloc, &image, &output.allocation, nullptr) != VK_SUCCESS) {
        Say("cannot allocate its {}x{} image", extent.width, extent.height);
        return false;
    }
    output.image = vk::Image{image};
    auto [vr, view] = device.createImageView({.image = output.image,
                                              .viewType = vk::ImageViewType::e2D,
                                              .format = vk::Format::eR16G16B16A16Sfloat,
                                              .subresourceRange = {vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1}});
    if (vr != vk::Result::eSuccess) {
        vmaDestroyImage(instance->GetAllocator(), image, output.allocation);
        output = {};
        return false;
    }
    output.view = view;
    output.extent = extent;
    return true;
}

RncSharpenPass::Pass RncSharpenPass::For(int level, bool hdr) const {
    return {pipeline, layout, sampler, output.image, output.view, output.extent, RncUpscale::RcasScale(level), hdr ? 1u : 0u};
}

void RncSharpenPass::Pass::Record(vk::CommandBuffer cmd, vk::ImageView source, vk::ImageLayout source_layout) const {
    using S = vk::PipelineStageFlagBits2;
    using A = vk::AccessFlagBits2;
    const auto barrier = [&](S src_stage, A src, S dst_stage, A dst, vk::ImageLayout from, vk::ImageLayout to) {
        const vk::ImageMemoryBarrier2 b{.srcStageMask = src_stage,
                                        .srcAccessMask = src,
                                        .dstStageMask = dst_stage,
                                        .dstAccessMask = dst,
                                        .oldLayout = from,
                                        .newLayout = to,
                                        .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                                        .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                                        .image = output,
                                        .subresourceRange = {vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1}};
        cmd.pipelineBarrier2(vk::DependencyInfo{.imageMemoryBarrierCount = 1, .pImageMemoryBarriers = &b});
    };
    // The previous frame's copy out of it is done before it is overwritten (contents discarded).
    barrier(S::eAllCommands, A::eNone, S::eComputeShader, A::eShaderWrite, vk::ImageLayout::eUndefined,
            vk::ImageLayout::eGeneral);
    const vk::DescriptorImageInfo in{sampler, source, source_layout};
    const vk::DescriptorImageInfo out{{}, output_view, vk::ImageLayout::eGeneral};
    const std::array writes{
        vk::WriteDescriptorSet{.dstBinding = 0, .descriptorCount = 1, .descriptorType = vk::DescriptorType::eCombinedImageSampler,
                               .pImageInfo = &in},
        vk::WriteDescriptorSet{.dstBinding = 1, .descriptorCount = 1, .descriptorType = vk::DescriptorType::eStorageImage,
                               .pImageInfo = &out}};
    const struct {
        float scale;
        u32 hdr;
    } push{scale, hdr};
    cmd.bindPipeline(vk::PipelineBindPoint::eCompute, pipeline);
    cmd.pushDescriptorSetKHR(vk::PipelineBindPoint::eCompute, layout, 0, writes);
    cmd.pushConstants(layout, vk::ShaderStageFlagBits::eCompute, 0, sizeof(push), &push);
    cmd.dispatch((extent.width + 7) / 8, (extent.height + 7) / 8, 1);
    barrier(S::eComputeShader, A::eShaderWrite, S::eBlit, A::eTransferRead, vk::ImageLayout::eGeneral,
            vk::ImageLayout::eTransferSrcOptimal);
}

void RncSharpenPass::OnDraw(u64 ps_hash, bool display, VideoCore::Image* target) {
    if (RncUpscale::Classify(ps_hash) == RncUpscale::Pass::ToneMap) tone_mapped = true;
    if (!display || !target || !tone_mapped || !RncUpscale::IsScenePresent(ps_hash)) return;
    tone_mapped = false;
    const u32 hash = u32(ps_hash);
    if (std::find(std::begin(logged), std::end(logged), hash) == std::end(logged)) {
        if (u32* free = std::find(std::begin(logged), std::end(logged), 0u); free != std::end(logged)) *free = hash;
        Say("RCAS in place after ps {:08x} into the {}x{} display buffer ({}), before the HUD", hash,
            target->info.size.width, target->info.size.height, vk::to_string(target->info.pixel_format));
    }
    static u64 passes = 0;
    if (!InPlace(*target)) return;
    if (Trace() && ++passes % 600 == 1) Say("{} in-place passes so far", passes);
}

// The display buffer the scene was just written to: sampled into the pass's output, then copied back
// over it (a blit: format conversion, the alpha kept), all before the HUD's first draw.
bool RncSharpenPass::InPlace(VideoCore::Image& image) {
    const int level = Level();
    if (level <= 0) return false;
    const vk::Format format = image.info.pixel_format;
    static std::array<std::pair<vk::Format, bool>, 8> blit_dst{};
    bool can_blit = false, known = false;
    for (auto& [f, ok] : blit_dst) {
        if (f == format) can_blit = ok, known = true;
    }
    if (!known) {
        can_blit = bool(instance->GetPhysicalDevice().getFormatProperties(format).optimalTilingFeatures &
                        vk::FormatFeatureFlagBits::eBlitDst);
        for (auto& entry : blit_dst) {
            if (entry.first == vk::Format::eUndefined) {
                entry = {format, can_blit};
                break;
            }
        }
        if (!can_blit) Say("this GPU cannot copy into a {} display buffer (blit); not sharpened", vk::to_string(format));
    }
    using U = vk::ImageUsageFlagBits;
    if (!can_blit || !(image.usage_flags & U::eSampled) || !(image.usage_flags & U::eTransferDst)) return false;
    const vk::Extent2D extent{image.info.size.width, image.info.size.height};
    if (!Prepare(extent)) return false;
    if (auto* profiler = GpuProfiler::Get()) {
        profiler->Mark(0x5C41E1ull, [] { return std::string{"sharpen: standalone RCAS + copy (no upscaler)"}; });
    }
    VideoCore::ImageViewInfo view_info{};
    view_info.format = format;
    const vk::ImageView source = *image.FindView(view_info).image_view;
    const bool hdr = format == vk::Format::eR16G16B16A16Sfloat || format == vk::Format::eB10G11R11UfloatPack32;
    const Pass pass = For(level, hdr);
    using S = vk::PipelineStageFlagBits2;
    using A = vk::AccessFlagBits2;
    scheduler->EndRendering();
    runtime->Transit(&image, vk::ImageLayout::eShaderReadOnlyOptimal, S::eComputeShader, A::eShaderRead);
    runtime->FlushBarriers();
    scheduler->Record([pass, source](vk::CommandBuffer cmd) {
        pass.Record(cmd, source, vk::ImageLayout::eShaderReadOnlyOptimal);
    });
    runtime->Transit(&image, vk::ImageLayout::eTransferDstOptimal, S::eBlit, A::eTransferWrite);
    runtime->FlushBarriers();
    scheduler->Record([src = pass.output, dst = image.GetImage(), extent](vk::CommandBuffer cmd) {
        const vk::ImageSubresourceLayers layers{vk::ImageAspectFlagBits::eColor, 0, 0, 1};
        const std::array<vk::Offset3D, 2> whole{vk::Offset3D{0, 0, 0},
                                                vk::Offset3D{s32(extent.width), s32(extent.height), 1}};
        const vk::ImageBlit region{.srcSubresource = layers, .srcOffsets = whole, .dstSubresource = layers, .dstOffsets = whole};
        cmd.blitImage(src, vk::ImageLayout::eTransferSrcOptimal, dst, vk::ImageLayout::eTransferDstOptimal, region,
                      vk::Filter::eNearest);
    });
    return true;
}

} // namespace Vulkan
