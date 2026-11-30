# SPDX-License-Identifier: MIT
# rnc: libamd_fidelityfx_vk.so (amd_fidelityfx_vk.dll on Windows), the FSR 3.1 upscaler behind
# AMD's ffx-api, built from the vendored MIT sources (VENDOR.txt): ffx-api of the FidelityFX SDK
# v1.1.4 with a provider list of the FSR 3.1 upscaler only (rnc/rnc_ffx_provider.cpp), over the
# SDK's FSR 3.1.4 upscaler and Vulkan backend as made portable by FireBurn's FSR-Vulkan, with its
# pre-generated SPIR-V permutation tables. The runner loads it at run time (rnc_upscaler.cpp) from
# its own folder; on Windows AMD's signed DLL of SDK 1.1.4 can stand in for it.
# Only the upscaler: no frame generation, no swapchain, no optical flow.

add_library(amd_fidelityfx_vk SHARED
    rnc/rnc_ffx_provider.cpp
    rnc/rnc_ffx_features.cpp
    ffx-api/src/backends.cpp
    ffx-api/src/ffx_api.cpp
    ffx-api/src/validation.cpp
    ffx-api/src/ffx_provider_fsr3upscale.cpp
    sdk/src/backends/vk/ffx_vk.cpp
    sdk/src/shared/ffx_assert.cpp
    sdk/src/shared/ffx_message.cpp
    sdk/src/shared/ffx_object_management.cpp
    sdk/src/shared/ffx_breadcrumbs_list.cpp
    sdk/src/components/fsr3upscaler/ffx_fsr3upscaler.cpp
    sdk/src/backends/shared/ffx_shader_blobs.cpp
    sdk/src/backends/shared/blob_accessors/ffx_fsr3upscaler_shaderblobs.cpp)

# ffx-api includes the SDK headers both as FidelityFX/ and FidelityFx/ (fine on Windows' file
# systems, not on Linux): a link with the second spelling.
set(RNC_FFX_CASE_LINKS "${CMAKE_CURRENT_BINARY_DIR}/case_links")
if (NOT WIN32)
    file(MAKE_DIRECTORY "${RNC_FFX_CASE_LINKS}")
    if (NOT EXISTS "${RNC_FFX_CASE_LINKS}/FidelityFx")
        file(CREATE_LINK "${CMAKE_CURRENT_SOURCE_DIR}/sdk/include/FidelityFX"
             "${RNC_FFX_CASE_LINKS}/FidelityFx" SYMBOLIC)
    endif()
endif()

target_include_directories(amd_fidelityfx_vk PRIVATE
    ffx-api/include ffx-api/src sdk/include "${RNC_FFX_CASE_LINKS}" sdk/src/shared
    sdk/src/components sdk/src/backends/shared sdk/src/backends/shared/blob_accessors
    generated/vk/fsr3upscaler)
target_compile_definitions(amd_fidelityfx_vk PRIVATE
    FFX_BACKEND_VK FFX_FSR3UPSCALER=1 FFXDLL_VERSION_MAJOR=1 FFXDLL_VERSION_MINOR=0
    FFXDLL_VERSION_PATCH=1 CI_PIPELINE_ID=0)
set_target_properties(amd_fidelityfx_vk PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON
    CXX_VISIBILITY_PRESET hidden POSITION_INDEPENDENT_CODE ON)
if (WIN32)
    set_target_properties(amd_fidelityfx_vk PROPERTIES PREFIX "") # amd_fidelityfx_vk.dll, AMD's name
endif()
# AMD's sources use MSVC integer suffixes and CRT helpers; their own warnings are not ours.
target_compile_options(amd_fidelityfx_vk PRIVATE
    "SHELL:-include \"${CMAKE_CURRENT_SOURCE_DIR}/rnc/rnc_ffx_compat.h\"" -fms-extensions -w)
target_link_libraries(amd_fidelityfx_vk PRIVATE Vulkan::Vulkan)
if (WIN32)
    target_link_options(amd_fidelityfx_vk PRIVATE -static-libstdc++ -static-libgcc)
else()
    # Only ffx-api's five entry points and rncFfxSetEnabledFeatures; Vulkan comes from the host's
    # device (vkGetDeviceProcAddr) and the loader the runner already has.
    file(CONFIGURE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/exports.map" CONTENT
         "{ global: ffxCreateContext; ffxDestroyContext; ffxConfigure; ffxQuery; ffxDispatch; rncFfxSetEnabledFeatures; local: *; };")
    target_link_options(amd_fidelityfx_vk PRIVATE -Wl,--no-undefined -Wl,--exclude-libs,ALL
        "-Wl,--version-script=${CMAKE_CURRENT_BINARY_DIR}/exports.map")
endif()
