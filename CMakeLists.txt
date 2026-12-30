cmake_minimum_required(VERSION 3.22)

set(ANOMALY_RELEASE_VERSION "1.0.0" CACHE STRING
    "Release version used to configure Anomaly")
include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/anomaly_version.cmake")
anomaly_resolve_version("${ANOMALY_RELEASE_VERSION}"
    ANOMALY_PROJECT_VERSION ANOMALY_VERSION_STRING)
project(Anomaly VERSION "${ANOMALY_PROJECT_VERSION}" LANGUAGES C CXX)

set(GENERATED_DIR "${CMAKE_BINARY_DIR}/generated")
set(ANOMALY_GENERATED_INCLUDE_DIR "${GENERATED_DIR}/sdk-build/include")
set(ANOMALY_GENERATED_INSTALL_INCLUDE_DIR "${GENERATED_DIR}/sdk-install/include")
file(MAKE_DIRECTORY "${ANOMALY_GENERATED_INCLUDE_DIR}/anomaly/sdk")
file(MAKE_DIRECTORY "${ANOMALY_GENERATED_INSTALL_INCLUDE_DIR}/anomaly/sdk")
configure_file(
    "${CMAKE_SOURCE_DIR}/cmake/version.h.in"
    "${ANOMALY_GENERATED_INCLUDE_DIR}/anomaly/sdk/configured_version.h"
    @ONLY)
configure_file(
    "${CMAKE_SOURCE_DIR}/cmake/version.h.in"
    "${ANOMALY_GENERATED_INSTALL_INCLUDE_DIR}/anomaly/sdk/version.h"
    @ONLY)
# In-tree SDK consumers include headers through several internal targets; keep
# the configured release data available to the source-tree version header.
include_directories(BEFORE "${ANOMALY_GENERATED_INCLUDE_DIR}")
add_compile_definitions(ANOMALY_USE_CONFIGURED_VERSION=1)

if(NOT WIN32 OR NOT CMAKE_SIZEOF_VOID_P EQUAL 8)
    message(FATAL_ERROR "Anomaly currently targets Windows x64 only")
endif()

enable_language(ASM_MASM)

option(ANOMALY_ENABLE_MSVC_MP
    "Enable MSVC /MP multi-processor compilation (disable when using sccache/ccache)" ON)
option(ANOMALY_ENABLE_PLUGIN_PCH
    "Enable shared precompiled headers for builtin plugins (disable when using sccache/ccache)" ON)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
if(MSVC)
    # Enable intra-project multi-processor compilation across all C/C++ targets
    # and let MSBuild schedule cl.exe across projects within the global core budget.
    if(ANOMALY_ENABLE_MSVC_MP)
        add_compile_options($<$<COMPILE_LANGUAGE:C,CXX>:/MP>)
    endif()
    set(CMAKE_VS_GLOBALS "UseMultiToolTask=true;EnforceProcessCountAcrossBuilds=true")
    # Embed object debug info (/Z7) instead of sharing vc14x.pdb (/Zi) so parallel
    # compiles never contend on mspdbsrv.exe; link.exe /DEBUG still emits standalone PDBs.
    foreach(anomaly_z7_variable IN ITEMS
            CMAKE_C_FLAGS_DEBUG CMAKE_CXX_FLAGS_DEBUG
            CMAKE_C_FLAGS_RELWITHDEBINFO CMAKE_CXX_FLAGS_RELWITHDEBINFO)
        string(REPLACE "/Zi" "/Z7" ${anomaly_z7_variable} "${${anomaly_z7_variable}}")
    endforeach()
endif()
get_property(ANOMALY_IS_MULTI_CONFIG GLOBAL PROPERTY GENERATOR_IS_MULTI_CONFIG)
if(ANOMALY_IS_MULTI_CONFIG)
    set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin/$<CONFIG>")
    set(CMAKE_LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin/$<CONFIG>")
else()
    set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")
    set(CMAKE_LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")
endif()

# Development fixtures: the offline platform preview, the render fixtures and the
# plugin-side test harnesses. They belong to no release component, so the default
# build only produces the Runtime, Tools, SDK targets; enable them explicitly
# (`build.cmd fixtures`) when working on them.
option(ANOMALY_BUILD_TEST_FIXTURES
    "Build development fixtures (platform preview, render and plugin test harnesses)" OFF)

# Linker PDBs exist for the Symbols component alone, and no release publishes that
# component, so the default build does not produce them. `build.cmd symbols`
# (or -DANOMALY_BUILD_SYMBOLS=ON) enables both generation and packaging.
option(ANOMALY_BUILD_SYMBOLS
    "Generate and package linker PDBs for the release components" OFF)
if(NOT ANOMALY_BUILD_SYMBOLS)
    # RelWithDebInfo is the shipped configuration, so its debug information only
    # fed the Symbols component; Debug keeps /Z7 for local debugging.
    foreach(anomaly_debug_flag_variable IN ITEMS
            CMAKE_C_FLAGS_RELWITHDEBINFO CMAKE_CXX_FLAGS_RELWITHDEBINFO)
        string(REPLACE "/Zi" "" ${anomaly_debug_flag_variable}
            "${${anomaly_debug_flag_variable}}")
        string(REPLACE "/Z7" "" ${anomaly_debug_flag_variable}
            "${${anomaly_debug_flag_variable}}")
        string(STRIP "${${anomaly_debug_flag_variable}}"
            ${anomaly_debug_flag_variable})
    endforeach()
    foreach(anomaly_debug_link_variable IN ITEMS
            CMAKE_EXE_LINKER_FLAGS_RELWITHDEBINFO
            CMAKE_SHARED_LINKER_FLAGS_RELWITHDEBINFO
            CMAKE_MODULE_LINKER_FLAGS_RELWITHDEBINFO)
        string(REPLACE "/debug" "" ${anomaly_debug_link_variable}
            "${${anomaly_debug_link_variable}}")
        string(REPLACE "/INCREMENTAL" "" ${anomaly_debug_link_variable}
            "${${anomaly_debug_link_variable}}")
        string(STRIP "${${anomaly_debug_link_variable}}"
            ${anomaly_debug_link_variable})
        set(${anomaly_debug_link_variable}
            "${${anomaly_debug_link_variable}} /INCREMENTAL:NO /OPT:REF /OPT:ICF")
    endforeach()
endif()

include(GNUInstallDirs)
include(CMakePackageConfigHelpers)

add_library(anomaly_sdk INTERFACE)
add_library(Anomaly::sdk ALIAS anomaly_sdk)
set_target_properties(anomaly_sdk PROPERTIES EXPORT_NAME sdk)
target_compile_features(anomaly_sdk INTERFACE c_std_11 cxx_std_20)
target_compile_definitions(anomaly_sdk INTERFACE
    $<BUILD_INTERFACE:ANOMALY_USE_CONFIGURED_VERSION=1>)
target_include_directories(anomaly_sdk INTERFACE
    $<BUILD_INTERFACE:${ANOMALY_GENERATED_INCLUDE_DIR}>
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>)
include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/sdk/AnomalyPlugin.cmake")

# Populate dependencies directly instead of starting an MSBuild sub-build for each.
if(POLICY CMP0168)
    cmake_policy(SET CMP0168 NEW)
endif()
include(FetchContent)
FetchContent_Declare(
    imgui
    URL https://github.com/ocornut/imgui/archive/refs/tags/v1.91.9b.zip
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE
)
FetchContent_MakeAvailable(imgui)

FetchContent_Declare(
    minhook
    URL https://github.com/TsudaKageyu/minhook/archive/refs/tags/v1.3.4.zip
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE
)
FetchContent_MakeAvailable(minhook)

set(JSON_BuildTests OFF)
set(JSON_Install OFF)
set(JSON_MultipleHeaders OFF)
FetchContent_Declare(
    nlohmann_json
    URL https://github.com/nlohmann/json/releases/download/v3.11.3/json.tar.xz
    URL_HASH SHA256=d6c65aca6b1ed68e7a182f4757257b107ae403032760ed6ef121c9d55e81757d
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE
)
FetchContent_MakeAvailable(nlohmann_json)
unset(JSON_BuildTests)
unset(JSON_Install)
unset(JSON_MultipleHeaders)

set(JSON_VALIDATOR_INSTALL OFF)
set(JSON_VALIDATOR_BUILD_TESTS OFF)
set(JSON_VALIDATOR_BUILD_EXAMPLES OFF)
set(JSON_VALIDATOR_SHARED_LIBS OFF)
FetchContent_Declare(
    json_schema_validator
    URL https://github.com/pboettch/json-schema-validator/archive/refs/tags/2.3.0.tar.gz
    URL_HASH SHA256=2c00b50023c7d557cdaa71c0777f5bcff996c4efd7a539e58beaa4219fa2a5e1
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE
)
FetchContent_MakeAvailable(json_schema_validator)
unset(JSON_VALIDATOR_INSTALL)
unset(JSON_VALIDATOR_BUILD_TESTS)
unset(JSON_VALIDATOR_BUILD_EXAMPLES)
unset(JSON_VALIDATOR_SHARED_LIBS)

# miniz provides the ZIP inflate used to install Dalamud-style plugin packages.
FetchContent_Declare(
    miniz
    URL https://github.com/richgel999/miniz/releases/download/3.0.2/miniz-3.0.2.zip
    URL_HASH SHA256=ada38db0b703a56d3dd6d57bf84a9c5d664921d870d8fea4db153979fb5332c5
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE
)
FetchContent_MakeAvailable(miniz)
add_library(anomaly_miniz STATIC "${miniz_SOURCE_DIR}/miniz.c")
target_include_directories(anomaly_miniz PUBLIC "${miniz_SOURCE_DIR}")
if(MSVC)
    target_compile_options(anomaly_miniz PRIVATE /w)
endif()

# miniaudio decodes the HiFiVehicleMusic library and drives WASAPI/DirectSound;
# RtAudio supplies the ASIO host (built from source, its CMake project is skipped).
FetchContent_Declare(
    miniaudio
    URL https://github.com/mackron/miniaudio/archive/refs/tags/0.11.25.tar.gz
    URL_HASH SHA256=b900edcffe979816e2560a0580b9b1216d674b4f17fbadeca8f777a7f8ab0274
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE
    SOURCE_SUBDIR anomaly-no-cmake
)
FetchContent_Declare(
    rtaudio
    URL https://github.com/thestk/rtaudio/archive/refs/tags/6.0.1.tar.gz
    URL_HASH SHA256=7206c8b6cee43b474f43d64988fefaadfdcfc4264ed38d8de5f5d0e6ddb0a123
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE
    SOURCE_SUBDIR anomaly-no-cmake
)
FetchContent_MakeAvailable(miniaudio rtaudio)
add_library(anomaly_miniaudio STATIC "${miniaudio_SOURCE_DIR}/miniaudio.c")
target_include_directories(anomaly_miniaudio PUBLIC "${miniaudio_SOURCE_DIR}")
add_library(anomaly_rtaudio_asio STATIC
    "${rtaudio_SOURCE_DIR}/RtAudio.cpp"
    "${rtaudio_SOURCE_DIR}/include/asio.cpp"
    "${rtaudio_SOURCE_DIR}/include/asiodrivers.cpp"
    "${rtaudio_SOURCE_DIR}/include/asiolist.cpp"
    "${rtaudio_SOURCE_DIR}/include/iasiothiscallresolver.cpp")
target_include_directories(anomaly_rtaudio_asio PUBLIC
    "${rtaudio_SOURCE_DIR}" "${rtaudio_SOURCE_DIR}/include")
target_compile_definitions(anomaly_rtaudio_asio PUBLIC __WINDOWS_ASIO__)
target_link_libraries(anomaly_rtaudio_asio PUBLIC ole32 winmm user32 advapi32)
if(MSVC)
    target_compile_options(anomaly_miniaudio PRIVATE /w)
    target_compile_options(anomaly_rtaudio_asio PRIVATE /w)
endif()
# Monkey's Audio SDK decodes .ape for HiFiVehicleMusic (official SDK archive,
# built as a static library from its library sources; its CMake project is skipped).
FetchContent_Declare(
    monkeys_audio
    URL https://monkeysaudio.com/files/MAC_1327_SDK.zip
    URL_HASH SHA256=c47c6b36f6a7bd50d990f2eb36a70915c0074a7b9634be396c94464905e76686
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE
    SOURCE_SUBDIR anomaly-no-cmake
)
FetchContent_MakeAvailable(monkeys_audio)
set(ANOMALY_MONKEYS_AUDIO_INCLUDE_DIRS
    "${monkeys_audio_SOURCE_DIR}/Source/Shared" "${monkeys_audio_SOURCE_DIR}/Source/MACLib")
set(anomaly_monkeys_audio_sources)
foreach(anomaly_mac_source IN ITEMS
        Shared/BufferIO Shared/CharacterHelper Shared/CircleBuffer Shared/CPUFeatures Shared/CRC
        Shared/GlobalFunctions Shared/MemoryIO Shared/Semaphore Shared/Thread Shared/WholeFileIO
        Shared/WinFileIO
        MACLib/APECompress MACLib/APECompressCore MACLib/APECompressCreate MACLib/APEDecompress
        MACLib/APEDecompressCore MACLib/APEHeader MACLib/APEInfo MACLib/APELink MACLib/APETag
        MACLib/BitArray MACLib/FloatTransform MACLib/MACLib MACLib/MACProgressHelper MACLib/MD5
        MACLib/NewPredictor MACLib/NNFilter MACLib/NNFilterGeneric MACLib/NNFilterSSE2
        MACLib/NNFilterSSE4.1 MACLib/NNFilterAVX2 MACLib/NNFilterAVX512 MACLib/Prepare
        MACLib/UnBitArray MACLib/UnBitArrayBase MACLib/WAVInputSource MACLib/Interim
        MACLib/Old/NewPredictorOld MACLib/Old/AntiPredictorOld MACLib/Old/AntiPredictorExtraHighOld
        MACLib/Old/AntiPredictorFastOld MACLib/Old/AntiPredictorHighOld MACLib/Old/AntiPredictorNormalOld
        MACLib/Old/APEDecompressCoreOld MACLib/Old/APEDecompressOld MACLib/Old/UnBitArrayOld
        MACLib/Old/UnMACOld)
    list(APPEND anomaly_monkeys_audio_sources "${monkeys_audio_SOURCE_DIR}/Source/${anomaly_mac_source}.cpp")
endforeach()
# dsd2pcm converts DSD to PCM when neither native DSD nor DoP reaches the DAC.
FetchContent_Declare(
    dsd2pcm
    URL https://github.com/GiangLH/dsd2pcm/archive/354fcb539d11920980ecd88249954f883a3d16f4.tar.gz
    URL_HASH SHA256=bd01b056e8e82ddb6c6859cce4f359925cdee4459c8b2bc11d0ebe8a5599f2ba
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE
    SOURCE_SUBDIR anomaly-no-cmake
)
FetchContent_MakeAvailable(dsd2pcm)
add_library(anomaly_dsd2pcm STATIC "${dsd2pcm_SOURCE_DIR}/dsd2pcm.c")
target_include_directories(anomaly_dsd2pcm PUBLIC "${dsd2pcm_SOURCE_DIR}")
if(MSVC)
    target_compile_options(anomaly_dsd2pcm PRIVATE /w)
endif()
add_library(anomaly_monkeys_audio STATIC ${anomaly_monkeys_audio_sources})
# Kept private: the SDK headers (All.h, Thread.h, Version.h, ...) would shadow others.
target_include_directories(anomaly_monkeys_audio PRIVATE ${ANOMALY_MONKEYS_AUDIO_INCLUDE_DIRS})
target_compile_definitions(anomaly_monkeys_audio PRIVATE PLATFORM_WINDOWS UNICODE _UNICODE)
if(MSVC)
    target_compile_options(anomaly_monkeys_audio PRIVATE /w)
endif()

# Liquid glass shaders live in src/ui/shaders and are compiled at build time into
# bytecode headers, so the renderer never compiles HLSL at run time.
file(GLOB ANOMALY_GLASS_FXC_CANDIDATES
    "$ENV{ProgramFiles\(x86\)}/Windows Kits/10/bin/*/x64/fxc.exe")
list(SORT ANOMALY_GLASS_FXC_CANDIDATES COMPARE NATURAL ORDER DESCENDING)
set(ANOMALY_GLASS_FXC_HINTS "")
foreach(candidate IN LISTS ANOMALY_GLASS_FXC_CANDIDATES)
    get_filename_component(candidate_directory "${candidate}" DIRECTORY)
    list(APPEND ANOMALY_GLASS_FXC_HINTS "${candidate_directory}")
endforeach()
find_program(ANOMALY_GLASS_FXC fxc
    HINTS
        "${CMAKE_WINDOWS_KITS_10_DIR}/bin/${CMAKE_VS_WINDOWS_TARGET_PLATFORM_VERSION}/x64"
        ${ANOMALY_GLASS_FXC_HINTS}
    REQUIRED)
set(ANOMALY_GLASS_SHADER_DIR "${GENERATED_DIR}/anomaly/shaders")
file(MAKE_DIRECTORY "${ANOMALY_GLASS_SHADER_DIR}")
set(ANOMALY_GLASS_SHADER_HEADERS "")
function(anomaly_compile_glass_shader source entry profile variable)
    set(output "${ANOMALY_GLASS_SHADER_DIR}/${variable}.h")
    add_custom_command(
        OUTPUT "${output}"
        COMMAND "${ANOMALY_GLASS_FXC}" /nologo /O3 /Ges /T ${profile} /E ${entry}
                /Vn ${variable} /Fh "${output}" "${CMAKE_SOURCE_DIR}/${source}"
        DEPENDS "${CMAKE_SOURCE_DIR}/${source}"
        COMMENT "Compiling ${source} (${entry})"
        VERBATIM)
    set(ANOMALY_GLASS_SHADER_HEADERS ${ANOMALY_GLASS_SHADER_HEADERS} "${output}" PARENT_SCOPE)
endfunction()
anomaly_compile_glass_shader(src/ui/shaders/glass_pass.hlsl vs_full vs_4_0 kGlassFullScreenVs)
anomaly_compile_glass_shader(src/ui/shaders/glass_pass.hlsl ps_down ps_4_0 kGlassDownsamplePs)
anomaly_compile_glass_shader(src/ui/shaders/glass_pass.hlsl ps_blur ps_4_0 kGlassBlurPs)
anomaly_compile_glass_shader(src/ui/shaders/glass_surface.hlsl vs_quad vs_4_0 kGlassSurfaceVs)
anomaly_compile_glass_shader(src/ui/shaders/glass_surface.hlsl ps_glass ps_4_0 kGlassSurfacePs)

add_library(anomaly_imgui STATIC
    ${ANOMALY_GLASS_SHADER_HEADERS}
    src/ui/shaders/glass_pass.hlsl
    src/ui/shaders/glass_surface.hlsl
    src/ui/host_ui_service.cpp
    src/ui/liquid_glass.cpp
    src/render/liquid_glass_internal.cpp
    src/render/dx11/liquid_glass.cpp
    src/render/dx12/liquid_glass.cpp
    src/ui/platform_ui_theme.cpp
    "${imgui_SOURCE_DIR}/imgui.cpp"
    "${imgui_SOURCE_DIR}/imgui_draw.cpp"
    "${imgui_SOURCE_DIR}/imgui_tables.cpp"
    "${imgui_SOURCE_DIR}/imgui_widgets.cpp"
    "${imgui_SOURCE_DIR}/backends/imgui_impl_win32.cpp"
    "${imgui_SOURCE_DIR}/backends/imgui_impl_dx11.cpp"
    "${imgui_SOURCE_DIR}/backends/imgui_impl_dx12.cpp"
)
target_include_directories(anomaly_imgui PUBLIC "${imgui_SOURCE_DIR}"
    PRIVATE include src "${GENERATED_DIR}")
target_compile_definitions(anomaly_imgui PUBLIC UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX)
target_compile_options(anomaly_imgui PRIVATE /W3 /EHsc)
target_link_libraries(anomaly_imgui PUBLIC d3d11 d3d12 dxgi dxguid)
# The .hlsl files are listed for the IDE only; fxc builds them above.
set_source_files_properties(
    src/ui/shaders/glass_pass.hlsl src/ui/shaders/glass_surface.hlsl
    PROPERTIES HEADER_FILE_ONLY TRUE)

add_executable(proxy_generator tools/proxy_generator.cpp)
target_compile_definitions(proxy_generator PRIVATE UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX)

set(PROXY_DEF "${GENERATED_DIR}/dwmapi.def")
set(PROXY_ASM "${GENERATED_DIR}/dwmapi.asm")
set(PROXY_CPP "${GENERATED_DIR}/proxy_exports.cpp")
# This prefiltered 32px derivative keeps the one-level header texture close
# to its display size without imposing mip generation on generic UI assets.
file(TO_CMAKE_PATH "${CMAKE_SOURCE_DIR}/logo-header.png" ANOMALY_PLATFORM_LOGO_PATH)
file(TO_CMAKE_PATH "${CMAKE_SOURCE_DIR}/logo.png" ANOMALY_ESC_MENU_LOGO_PATH)
file(TO_CMAKE_PATH
    "${CMAKE_SOURCE_DIR}/apps/launcher/AnomalyLauncher.ico"
    ANOMALY_LAUNCHER_ICON_PATH)
set(PLATFORM_UI_RESOURCES_RC "${GENERATED_DIR}/platform_ui_resources.rc")
# The same artwork is compiled into the image's read-only data, because a core that is mapped without a
# loader cannot read its own resource directory once its headers are hidden. Generating it here keeps one
# source of truth: the PNGs above.
file(MAKE_DIRECTORY "${GENERATED_DIR}/anomaly")
set(ANOMALY_EMBEDDED_ARTWORK_HPP "${GENERATED_DIR}/anomaly/embedded_artwork.hpp")
if(NOT EXISTS "${ANOMALY_EMBEDDED_ARTWORK_HPP}" OR
   "${ANOMALY_PLATFORM_LOGO_PATH}" IS_NEWER_THAN "${ANOMALY_EMBEDDED_ARTWORK_HPP}" OR
   "${ANOMALY_ESC_MENU_LOGO_PATH}" IS_NEWER_THAN "${ANOMALY_EMBEDDED_ARTWORK_HPP}" OR
   "${CMAKE_SOURCE_DIR}/cmake/embedded_artwork.hpp.in" IS_NEWER_THAN "${ANOMALY_EMBEDDED_ARTWORK_HPP}")
    file(READ "${ANOMALY_PLATFORM_LOGO_PATH}" ANOMALY_PLATFORM_LOGO_HEX HEX)
    file(READ "${ANOMALY_ESC_MENU_LOGO_PATH}" ANOMALY_ESC_MENU_LOGO_HEX HEX)
    string(REGEX REPLACE "([0-9a-f][0-9a-f])" "0x\\1,"
        ANOMALY_PLATFORM_LOGO_BYTES "${ANOMALY_PLATFORM_LOGO_HEX}")
    string(REGEX REPLACE "([0-9a-f][0-9a-f])" "0x\\1,"
        ANOMALY_ESC_MENU_LOGO_BYTES "${ANOMALY_ESC_MENU_LOGO_HEX}")
    string(LENGTH "${ANOMALY_PLATFORM_LOGO_HEX}" ANOMALY_PLATFORM_LOGO_HEX_LENGTH)
    string(LENGTH "${ANOMALY_ESC_MENU_LOGO_HEX}" ANOMALY_ESC_MENU_LOGO_HEX_LENGTH)
    math(EXPR ANOMALY_PLATFORM_LOGO_COUNT "${ANOMALY_PLATFORM_LOGO_HEX_LENGTH} / 2")
    math(EXPR ANOMALY_ESC_MENU_LOGO_COUNT "${ANOMALY_ESC_MENU_LOGO_HEX_LENGTH} / 2")
    configure_file(
        "${CMAKE_SOURCE_DIR}/cmake/embedded_artwork.hpp.in"
        "${ANOMALY_EMBEDDED_ARTWORK_HPP}" @ONLY)
endif()
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
    "${ANOMALY_PLATFORM_LOGO_PATH}" "${ANOMALY_ESC_MENU_LOGO_PATH}")
set(LAUNCHER_RESOURCES_RC "${GENERATED_DIR}/AnomalyLauncher.rc")

file(MAKE_DIRECTORY "${GENERATED_DIR}")
set(ANOMALY_HOST_EN_US_CATALOG_FILE
    "${CMAKE_SOURCE_DIR}/locales/host/en-US.json")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
    "${ANOMALY_HOST_EN_US_CATALOG_FILE}")
file(READ "${ANOMALY_HOST_EN_US_CATALOG_FILE}" ANOMALY_HOST_EN_US_CATALOG_JSON)
set(ANOMALY_HOST_EN_US_CATALOG_LITERALS "")
string(LENGTH "${ANOMALY_HOST_EN_US_CATALOG_JSON}"
    ANOMALY_HOST_EN_US_CATALOG_LENGTH)
set(ANOMALY_HOST_EN_US_CATALOG_OFFSET 0)
while(ANOMALY_HOST_EN_US_CATALOG_OFFSET LESS ANOMALY_HOST_EN_US_CATALOG_LENGTH)
    math(EXPR ANOMALY_HOST_EN_US_CATALOG_REMAINING
        "${ANOMALY_HOST_EN_US_CATALOG_LENGTH} - ${ANOMALY_HOST_EN_US_CATALOG_OFFSET}")
    if(ANOMALY_HOST_EN_US_CATALOG_REMAINING GREATER 8000)
        set(ANOMALY_HOST_EN_US_CATALOG_CHUNK_LENGTH 8000)
    else()
        set(ANOMALY_HOST_EN_US_CATALOG_CHUNK_LENGTH
            ${ANOMALY_HOST_EN_US_CATALOG_REMAINING})
    endif()
    string(SUBSTRING "${ANOMALY_HOST_EN_US_CATALOG_JSON}"
        ${ANOMALY_HOST_EN_US_CATALOG_OFFSET}
        ${ANOMALY_HOST_EN_US_CATALOG_CHUNK_LENGTH}
        ANOMALY_HOST_EN_US_CATALOG_CHUNK)
    string(APPEND ANOMALY_HOST_EN_US_CATALOG_LITERALS
        "    R\"anomaly_catalog(${ANOMALY_HOST_EN_US_CATALOG_CHUNK})anomaly_catalog\"\n")
    math(EXPR ANOMALY_HOST_EN_US_CATALOG_OFFSET
        "${ANOMALY_HOST_EN_US_CATALOG_OFFSET} + ${ANOMALY_HOST_EN_US_CATALOG_CHUNK_LENGTH}")
endwhile()
configure_file(
    "${CMAKE_SOURCE_DIR}/cmake/i18n_embedded_catalog.hpp.in"
    "${GENERATED_DIR}/anomaly/i18n_embedded_catalog.hpp"
    @ONLY)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
    "${CMAKE_SOURCE_DIR}/locales/host/en-US.json"
    "${CMAKE_SOURCE_DIR}/schemas/plugin-manifest.schema.json"
    "${CMAKE_SOURCE_DIR}/schemas/build-profile.schema.json"
    "${CMAKE_SOURCE_DIR}/schemas/repository-cache.schema.json"
    "${CMAKE_SOURCE_DIR}/schemas/repository-config.schema.json"
    "${CMAKE_SOURCE_DIR}/schemas/repository-index.schema.json"
    "${CMAKE_SOURCE_DIR}/logo-header.png"
    "${CMAKE_SOURCE_DIR}/logo.png"
    "${CMAKE_SOURCE_DIR}/apps/launcher/assets/mod-placeholder.png"
    "${CMAKE_SOURCE_DIR}/apps/launcher/assets/afdian-sponsor.png"
    "${CMAKE_SOURCE_DIR}/apps/launcher/assets/kofi.png"
    "${CMAKE_SOURCE_DIR}/apps/launcher/AnomalyLauncher.ico")
configure_file(
    "${CMAKE_SOURCE_DIR}/cmake/platform_ui_resources.rc.in"
    "${PLATFORM_UI_RESOURCES_RC}"
    @ONLY)
configure_file(
    "${CMAKE_SOURCE_DIR}/apps/launcher/AnomalyLauncher.rc.in"
    "${LAUNCHER_RESOURCES_RC}"
    @ONLY)
file(READ
    "${CMAKE_SOURCE_DIR}/schemas/plugin-manifest.schema.json"
    ANOMALY_PLUGIN_MANIFEST_SCHEMA_JSON)
configure_file(
    "${CMAKE_SOURCE_DIR}/cmake/plugin_manifest_schema.hpp.in"
    "${GENERATED_DIR}/plugin_manifest_schema.hpp"
    @ONLY)
file(READ
    "${CMAKE_SOURCE_DIR}/schemas/plugin-profile.schema.json"
    ANOMALY_PLUGIN_PROFILE_SCHEMA_JSON)
configure_file(
    "${CMAKE_SOURCE_DIR}/cmake/plugin_profile_schema.hpp.in"
    "${GENERATED_DIR}/plugin_profile_schema.hpp"
    @ONLY)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
    "${CMAKE_SOURCE_DIR}/schemas/plugin-profile.schema.json")
file(READ
    "${CMAKE_SOURCE_DIR}/schemas/build-profile.schema.json"
    ANOMALY_BUILD_PROFILE_SCHEMA_JSON)
configure_file(
    "${CMAKE_SOURCE_DIR}/cmake/build_profile_schema.hpp.in"
    "${GENERATED_DIR}/build_profile_schema.hpp"
    @ONLY)
file(READ
    "${CMAKE_SOURCE_DIR}/schemas/repository-index.schema.json"
    ANOMALY_REPOSITORY_INDEX_SCHEMA_JSON)
configure_file(
    "${CMAKE_SOURCE_DIR}/cmake/repository_index_schema.hpp.in"
    "${GENERATED_DIR}/repository_index_schema.hpp"
    @ONLY)
file(READ
    "${CMAKE_SOURCE_DIR}/schemas/repository-config.schema.json"
    ANOMALY_REPOSITORY_CONFIG_SCHEMA_JSON)
configure_file(
    "${CMAKE_SOURCE_DIR}/cmake/repository_config_schema.hpp.in"
    "${GENERATED_DIR}/repository_config_schema.hpp"
    @ONLY)
file(READ
    "${CMAKE_SOURCE_DIR}/schemas/repository-cache.schema.json"
    ANOMALY_REPOSITORY_CACHE_SCHEMA_JSON)
configure_file(
    "${CMAKE_SOURCE_DIR}/cmake/repository_cache_schema.hpp.in"
    "${GENERATED_DIR}/repository_cache_schema.hpp"
    @ONLY)
set(ANOMALY_SOURCE_COMMIT "")
set(ANOMALY_SOURCE_DIRTY true)
find_package(Git QUIET)
if(GIT_FOUND)
    execute_process(
        COMMAND "${GIT_EXECUTABLE}" rev-parse HEAD
        WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
        RESULT_VARIABLE ANOMALY_GIT_REVISION_RESULT
        OUTPUT_VARIABLE ANOMALY_SOURCE_COMMIT
        OUTPUT_STRIP_TRAILING_WHITESPACE
        ERROR_QUIET)
    execute_process(
        COMMAND "${GIT_EXECUTABLE}" status --porcelain --untracked-files=no
        WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
        RESULT_VARIABLE ANOMALY_GIT_STATUS_RESULT
        OUTPUT_VARIABLE ANOMALY_GIT_STATUS
        OUTPUT_STRIP_TRAILING_WHITESPACE
        ERROR_QUIET)
    if(ANOMALY_GIT_REVISION_RESULT EQUAL 0 AND
       ANOMALY_GIT_STATUS_RESULT EQUAL 0 AND
       ANOMALY_GIT_STATUS STREQUAL "")
        set(ANOMALY_SOURCE_DIRTY false)
    endif()
endif()
configure_file(
    "${CMAKE_SOURCE_DIR}/cmake/build_provenance.hpp.in"
    "${GENERATED_DIR}/build_provenance.hpp"
    @ONLY)

add_custom_command(
    OUTPUT "${PROXY_DEF}" "${PROXY_ASM}" "${PROXY_CPP}"
    COMMAND "${CMAKE_COMMAND}" -E make_directory "${GENERATED_DIR}"
    COMMAND $<TARGET_FILE:proxy_generator>
            "${CMAKE_SOURCE_DIR}/config/dwmapi.exports" "${GENERATED_DIR}"
    DEPENDS proxy_generator "${CMAKE_SOURCE_DIR}/config/dwmapi.exports"
    VERBATIM
)

add_library(ue5mem_memory STATIC
    src/platform/memory.cpp
    src/platform/pattern.cpp)
target_include_directories(ue5mem_memory PUBLIC include)
target_compile_definitions(
    ue5mem_memory PUBLIC UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX)
target_compile_options(ue5mem_memory PRIVATE /W4 /permissive- /EHsc)
target_link_libraries(ue5mem_memory PUBLIC Psapi)

add_library(anomaly_i18n STATIC src/i18n/i18n.cpp)
target_include_directories(
    anomaly_i18n PUBLIC include PRIVATE "${GENERATED_DIR}")
target_compile_definitions(
    anomaly_i18n PUBLIC UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX)
# The embedded catalog is a raw string literal holding UTF-8; without /utf-8 MSVC decodes it
# with the local code page and the bytes become ill-formed at parse time.
target_compile_options(anomaly_i18n PRIVATE /W4 /permissive- /EHsc /utf-8)
target_link_libraries(anomaly_i18n PRIVATE nlohmann_json::nlohmann_json)

add_library(anomaly_config STATIC src/platform/config.cpp)
target_include_directories(anomaly_config PUBLIC include)
target_compile_definitions(
    anomaly_config PUBLIC UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX)
target_compile_options(anomaly_config PRIVATE /W4 /permissive- /EHsc)
target_link_libraries(anomaly_config PUBLIC anomaly_i18n)

add_library(anomaly_telemetry STATIC src/services/telemetry.cpp)
target_include_directories(anomaly_telemetry PUBLIC include)
target_compile_definitions(anomaly_telemetry PRIVATE UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX)
target_compile_options(anomaly_telemetry PRIVATE /W4 /permissive- /EHsc)
target_link_libraries(anomaly_telemetry PRIVATE winhttp bcrypt shell32 ole32 nlohmann_json::nlohmann_json)

add_library(anomaly_bootstrap_client STATIC src/bootstrap/bootstrap_client.cpp)
target_include_directories(anomaly_bootstrap_client PUBLIC include)
target_compile_definitions(
    anomaly_bootstrap_client PUBLIC UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX)
target_compile_options(anomaly_bootstrap_client PRIVATE /W4 /permissive- /EHsc)

add_library(anomaly_internal_memory_services STATIC
    src/platform/module_memory_service.cpp
    src/platform/pattern_service.cpp)
target_include_directories(anomaly_internal_memory_services PUBLIC include)
target_compile_definitions(
    anomaly_internal_memory_services PUBLIC UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX)
target_compile_options(anomaly_internal_memory_services PRIVATE /W4 /permissive- /EHsc)
target_link_libraries(anomaly_internal_memory_services PUBLIC ue5mem_memory)

add_library(anomaly_build_profile STATIC src/game/ue5/build_profile.cpp)
target_include_directories(
    anomaly_build_profile PUBLIC include PRIVATE "${GENERATED_DIR}")
target_compile_definitions(
    anomaly_build_profile PUBLIC UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX)
target_compile_options(anomaly_build_profile PRIVATE /W4 /permissive- /EHsc)
target_link_libraries(
    anomaly_build_profile
    PRIVATE nlohmann_json::nlohmann_json nlohmann_json_schema_validator::validator
            ue5mem_memory bcrypt Version)

add_library(anomaly_udp_packet_parser STATIC src/diagnostics/udp_packet_parser.cpp)
target_include_directories(anomaly_udp_packet_parser PUBLIC include)
target_compile_definitions(
    anomaly_udp_packet_parser PUBLIC UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX)
target_compile_options(anomaly_udp_packet_parser PRIVATE /W4 /permissive- /EHsc)

add_library(anomaly_npcap_capture STATIC src/diagnostics/npcap_capture.cpp)
target_include_directories(anomaly_npcap_capture PUBLIC include)
target_compile_definitions(
    anomaly_npcap_capture PUBLIC UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX)
target_compile_options(anomaly_npcap_capture PRIVATE /W4 /permissive- /EHsc)
target_link_libraries(anomaly_npcap_capture PUBLIC Ws2_32)

add_library(anomaly_ue5_bit_reader STATIC src/game/ue5/ue5_bit_reader.cpp)
target_include_directories(anomaly_ue5_bit_reader PUBLIC include)
target_compile_definitions(
    anomaly_ue5_bit_reader PUBLIC UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX)
target_compile_options(anomaly_ue5_bit_reader PRIVATE /W4 /permissive- /EHsc)

add_library(
    anomaly_ue5_network_deserializer STATIC src/game/ue5/ue5_network_deserializer.cpp)
target_include_directories(anomaly_ue5_network_deserializer PUBLIC include)
target_compile_definitions(
    anomaly_ue5_network_deserializer PUBLIC UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX)
target_compile_options(anomaly_ue5_network_deserializer PRIVATE /W4 /permissive- /EHsc)
target_link_libraries(anomaly_ue5_network_deserializer PUBLIC anomaly_ue5_bit_reader)
target_link_libraries(anomaly_build_profile PUBLIC anomaly_ue5_network_deserializer)

add_library(anomaly_signature_updater STATIC src/services/signature_updater.cpp)
target_include_directories(anomaly_signature_updater PUBLIC include
    PRIVATE "${minhook_SOURCE_DIR}/src/hde")
target_compile_definitions(anomaly_signature_updater PUBLIC
    UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX)
target_compile_options(anomaly_signature_updater PRIVATE /W4 /permissive- /EHsc)
target_link_libraries(anomaly_signature_updater PUBLIC ue5mem_memory
    PRIVATE anomaly_reliable_storage minhook nlohmann_json::nlohmann_json)

add_library(anomaly_symbol_resolver STATIC src/game/ue5/symbol_resolver.cpp)
target_include_directories(anomaly_symbol_resolver PUBLIC include)
target_compile_definitions(
    anomaly_symbol_resolver PUBLIC UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX)
target_compile_options(anomaly_symbol_resolver PRIVATE /W4 /permissive- /EHsc)
target_link_libraries(
    anomaly_symbol_resolver PUBLIC anomaly_build_profile anomaly_internal_memory_services anomaly_artifact_crypto
    anomaly_signature_updater)

add_library(anomaly_ue5_ftext STATIC src/game/ue5/ue5_ftext.cpp)
target_include_directories(anomaly_ue5_ftext PUBLIC include)
target_compile_options(anomaly_ue5_ftext PRIVATE /W4 /permissive- /EHsc)
target_link_libraries(anomaly_ue5_ftext PUBLIC anomaly_symbol_resolver)

add_library(anomaly_ue5_reflection_query STATIC src/game/ue5/ue5_reflection_query.cpp)
target_include_directories(anomaly_ue5_reflection_query PUBLIC include)
target_compile_definitions(
    anomaly_ue5_reflection_query PUBLIC UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX)
target_compile_options(anomaly_ue5_reflection_query PRIVATE /W4 /permissive- /EHsc)
target_link_libraries(anomaly_ue5_reflection_query PUBLIC anomaly_symbol_resolver anomaly_ue5_ftext)

add_library(anomaly_ue5_network_profile STATIC src/game/ue5/ue5_network_profile.cpp)
target_include_directories(anomaly_ue5_network_profile PUBLIC include)
target_compile_definitions(
    anomaly_ue5_network_profile PUBLIC UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX)
target_compile_options(anomaly_ue5_network_profile PRIVATE /W4 /permissive- /EHsc)
target_link_libraries(
    anomaly_ue5_network_profile
    PUBLIC anomaly_symbol_resolver anomaly_ue5_network_deserializer)

add_library(anomaly_adapter_services STATIC
    src/game/ue5/adapter_service_registry.cpp
    src/game/ue5/ue5_assets.cpp
    src/game/ue5/ue5_pak.cpp
    src/game/ue5/ue5_cooked_properties.cpp
    src/game/ue5/ue5_cooked_schema.cpp
    src/game/ue5/ue5_mod_compatibility.cpp
    src/game/ue5/ue5_object_lookup.cpp
    src/game/ue5/ue5_process_event.cpp
    src/game/ue5/ue5_process_event_hook.cpp
    src/game/ue5/ue5_actor_process_event_hook.cpp
    src/game/ue5/ue5_damage_function_hook.cpp
    src/game/ue5/ue5_nte_adapter.cpp
    src/game/nte/nte_navigation_input_policy.cpp
    src/game/nte/nte_mod_compatibility.cpp
    src/game/nte/nte_ui_buttons.cpp
    src/game/ue5/game_tick_hook.cpp
    src/game/ue5/ue5_streaming_source_override.cpp
    src/game/ue5/ue5_outbound_bit_count_probe.cpp)
target_include_directories(anomaly_adapter_services PUBLIC include)
target_compile_definitions(
    anomaly_adapter_services PUBLIC UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX)
target_compile_options(anomaly_adapter_services PRIVATE /W4 /permissive- /EHsc /utf-8)
target_link_libraries(
    anomaly_adapter_services
    PUBLIC anomaly_symbol_resolver anomaly_hook_manager anomaly_minhook_backend anomaly_ue5_ftext
    PRIVATE anomaly_memory_files bcrypt)

add_library(anomaly_memory_files STATIC src/platform/memory_files.cpp)
target_include_directories(anomaly_memory_files PUBLIC include)
target_compile_definitions(anomaly_memory_files PUBLIC UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX)
target_compile_options(anomaly_memory_files PRIVATE /W4 /permissive- /EHsc)
target_link_libraries(anomaly_memory_files PUBLIC anomaly_minhook_backend)

add_library(anomaly_websocket_server STATIC src/platform/websocket_server.cpp)
target_include_directories(anomaly_websocket_server PUBLIC include)
target_compile_definitions(
    anomaly_websocket_server PUBLIC UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX)
target_compile_options(anomaly_websocket_server PRIVATE /W4 /permissive- /EHsc)
target_link_libraries(anomaly_websocket_server PUBLIC Ws2_32 bcrypt)

add_library(anomaly_web_server STATIC src/platform/web_server.cpp)
target_include_directories(anomaly_web_server PUBLIC include)
target_compile_definitions(
    anomaly_web_server PUBLIC UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX)
target_compile_options(anomaly_web_server PRIVATE /W4 /permissive- /EHsc)
target_link_libraries(anomaly_web_server PUBLIC anomaly_reliable_storage anomaly_plugin_runtime Ws2_32 bcrypt)

add_library(anomaly_nte_profile_runtime STATIC
    src/game/nte/nte_profile_runtime.cpp
    src/game/nte/nte_pak_signature_bypass.cpp)
target_include_directories(anomaly_nte_profile_runtime PUBLIC include)
target_compile_definitions(
    anomaly_nte_profile_runtime PUBLIC UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX)
target_compile_options(anomaly_nte_profile_runtime PRIVATE /W4 /permissive- /EHsc)
target_link_libraries(
    anomaly_nte_profile_runtime PUBLIC anomaly_adapter_services anomaly_ue5_reflection_query
    PRIVATE nlohmann_json::nlohmann_json)

# Runtime pak mod loading: discovers containers under the game's Paks directory, mounts them through
# the resolved FPakPlatformFile, and reconciles the mounted set with the directory (hot swap).
add_library(anomaly_pak_mod_runtime STATIC src/runtime/pak_mod_runtime.cpp)
target_include_directories(anomaly_pak_mod_runtime PUBLIC include)
target_compile_definitions(
    anomaly_pak_mod_runtime PUBLIC UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX)
target_compile_options(anomaly_pak_mod_runtime PRIVATE /W4 /permissive- /EHsc /utf-8)
target_link_libraries(
    anomaly_pak_mod_runtime PUBLIC anomaly_adapter_services
    PRIVATE nlohmann_json::nlohmann_json anomaly_pak_mod_catalog)

add_library(ue5mem_core STATIC
    src/diagnostics/analyzer.cpp
    src/diagnostics/diagnostic_pipe_service.cpp
    src/diagnostics/json.cpp
    src/diagnostics/pipe_server.cpp
    src/runtime/service_graph_diagnostics.cpp)
target_include_directories(ue5mem_core PUBLIC include)
target_compile_definitions(ue5mem_core PUBLIC UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX)
target_compile_options(ue5mem_core PRIVATE /W4 /permissive- /EHsc)
target_link_libraries(
    ue5mem_core
    PUBLIC anomaly_config anomaly_internal_memory_services ue5mem_memory Advapi32
    PRIVATE nlohmann_json::nlohmann_json)

add_library(anomaly_runtime_kernel STATIC src/runtime/runtime_session.cpp)
target_include_directories(anomaly_runtime_kernel PUBLIC include)
target_compile_definitions(
    anomaly_runtime_kernel PUBLIC UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX)
target_compile_options(anomaly_runtime_kernel PRIVATE /W4 /permissive- /EHsc)

add_library(anomaly_dispatcher STATIC src/runtime/dispatcher.cpp)
target_include_directories(anomaly_dispatcher PUBLIC include)
target_compile_definitions(
    anomaly_dispatcher PUBLIC UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX)
target_compile_options(anomaly_dispatcher PRIVATE /W4 /permissive- /EHsc)

add_library(anomaly_runtime_dispatchers STATIC src/runtime/runtime_dispatchers.cpp)
target_include_directories(anomaly_runtime_dispatchers PUBLIC include)
target_compile_definitions(
    anomaly_runtime_dispatchers PUBLIC UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX)
target_compile_options(anomaly_runtime_dispatchers PRIVATE /W4 /permissive- /EHsc)
target_link_libraries(anomaly_runtime_dispatchers PUBLIC anomaly_dispatcher)

add_library(anomaly_structured_logger STATIC
    src/services/log_retention.cpp
    src/services/structured_logger.cpp)
target_include_directories(anomaly_structured_logger PUBLIC include)
target_compile_definitions(
    anomaly_structured_logger PUBLIC UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX)
target_compile_options(anomaly_structured_logger PRIVATE /W4 /permissive- /EHsc)

add_library(anomaly_crash_reporter STATIC src/diagnostics/crash_reporter.cpp)
target_include_directories(anomaly_crash_reporter PUBLIC include)
target_compile_definitions(
    anomaly_crash_reporter PUBLIC UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX)
target_compile_options(anomaly_crash_reporter PRIVATE /W4 /permissive- /EHsc)

add_library(anomaly_reliable_storage STATIC src/services/reliable_storage.cpp)
add_library(anomaly_pak_mod_catalog STATIC
    src/game/nte/mod_container.cpp
    src/game/nte/pak_mod_catalog.cpp
    src/game/nte/mod_group_names.cpp)
set_source_files_properties(
    src/game/nte/pak_mod_catalog.cpp
    src/game/nte/mod_group_names.cpp
    src/game/nte/mod_container.cpp
    PROPERTIES COMPILE_OPTIONS "/GL-")
target_include_directories(anomaly_pak_mod_catalog PUBLIC include)
target_compile_definitions(anomaly_pak_mod_catalog PUBLIC UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX)
target_compile_options(anomaly_pak_mod_catalog PRIVATE /W4 /permissive- /EHsc /utf-8)
target_link_libraries(anomaly_pak_mod_catalog PUBLIC anomaly_artifact_crypto anomaly_reliable_storage nlohmann_json::nlohmann_json)
target_include_directories(anomaly_reliable_storage PUBLIC include)
target_compile_definitions(
    anomaly_reliable_storage PUBLIC UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX)
target_compile_options(anomaly_reliable_storage PRIVATE /W4 /permissive- /EHsc)

add_library(anomaly_artifact_crypto STATIC src/repository/artifact_crypto.cpp)
target_include_directories(anomaly_artifact_crypto PUBLIC include)
target_compile_definitions(
    anomaly_artifact_crypto PUBLIC UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX)
target_compile_options(anomaly_artifact_crypto PRIVATE /W4 /permissive- /EHsc)
target_link_libraries(anomaly_artifact_crypto PUBLIC bcrypt)

add_library(anomaly_launcher_proxy STATIC src/launcher/proxy_installation.cpp)
target_include_directories(anomaly_launcher_proxy PUBLIC include)
target_compile_definitions(
    anomaly_launcher_proxy PUBLIC UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX)
target_compile_options(anomaly_launcher_proxy PRIVATE /W4 /permissive- /EHsc)
target_link_libraries(anomaly_launcher_proxy PUBLIC anomaly_artifact_crypto)

add_library(anomaly_launcher_configuration STATIC src/launcher/configuration.cpp)
target_include_directories(anomaly_launcher_configuration PUBLIC include)
target_compile_definitions(
    anomaly_launcher_configuration PUBLIC UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX)
target_compile_options(anomaly_launcher_configuration PRIVATE /W4 /permissive- /EHsc)
target_link_libraries(anomaly_launcher_configuration
    PRIVATE nlohmann_json::nlohmann_json Advapi32)

add_library(anomaly_manual_map STATIC
    src/launcher/import_procedure.cpp
    src/launcher/manual_map.cpp
    src/launcher/manual_map_remote.asm
    src/launcher/manual_map_hijack.asm
    src/launcher/manual_map_load_library.asm)
target_include_directories(anomaly_manual_map PUBLIC include)
target_compile_definitions(
    anomaly_manual_map PUBLIC UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX)
target_compile_options(anomaly_manual_map PRIVATE $<$<COMPILE_LANGUAGE:CXX>:/W4 /permissive- /EHsc>)
target_link_libraries(anomaly_manual_map PUBLIC Advapi32 Psapi)

# The NTEGameHook library that hides the official launcher's window and asks it to start the game is no
# longer part of this build: the launcher only ever loads it from the kAutoStartOfficialClient path in
# apps/launcher/main.cpp, that switch is off, so the DLL was built and shipped for nothing. Its source
# stays at src/launcher/hook/nte_game_hook.cpp without a build rule; bringing it back means adding the
# target here, in ANOMALY_RELEASE_PE_TARGETS and as a GameRuntime install component.

add_library(anomaly_semver STATIC src/plugin/semver.cpp)
target_include_directories(anomaly_semver PUBLIC include)
target_compile_definitions(
    anomaly_semver PUBLIC UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX)
target_compile_options(anomaly_semver PRIVATE /W4 /permissive- /EHsc)

# The launcher's own update check. It reads a GitHub release, decides whether that release is newer
# than this build, and publishes the downloaded package over the installation. It sits beside the
# proxy installer because it reuses that installer's list of files an update must not overwrite.
add_library(anomaly_launcher_release STATIC src/launcher/release_update.cpp)
target_include_directories(anomaly_launcher_release PUBLIC include)
target_compile_definitions(
    anomaly_launcher_release PUBLIC UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX)
target_compile_options(anomaly_launcher_release PRIVATE /W4 /permissive- /EHsc)
target_link_libraries(anomaly_launcher_release
    PUBLIC anomaly_launcher_proxy anomaly_semver
    PRIVATE nlohmann_json::nlohmann_json)

add_library(anomaly_plugin_manifest STATIC
    src/plugin/plugin_manifest.cpp
    src/plugin/plugin_capability_policy.cpp)
target_include_directories(
    anomaly_plugin_manifest PUBLIC include PRIVATE "${GENERATED_DIR}")
target_compile_definitions(
    anomaly_plugin_manifest PUBLIC UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX)
target_compile_options(anomaly_plugin_manifest PRIVATE /W4 /permissive- /EHsc)
target_link_libraries(
    anomaly_plugin_manifest
    PUBLIC anomaly_semver
    PRIVATE nlohmann_json::nlohmann_json nlohmann_json_schema_validator::validator)

add_library(anomaly_plugin_profile STATIC src/plugin/plugin_profile.cpp)
target_include_directories(anomaly_plugin_profile PUBLIC include PRIVATE "${GENERATED_DIR}")
target_compile_definitions(anomaly_plugin_profile PUBLIC UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX)
target_compile_options(anomaly_plugin_profile PRIVATE /W4 /permissive- /EHsc)
target_link_libraries(anomaly_plugin_profile
    PUBLIC anomaly_reliable_storage nlohmann_json::nlohmann_json
    PRIVATE nlohmann_json_schema_validator::validator)

add_library(anomaly_plugin_compatibility STATIC src/plugin/plugin_compatibility.cpp)
target_include_directories(anomaly_plugin_compatibility PUBLIC include)
target_compile_definitions(
    anomaly_plugin_compatibility PUBLIC UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX)
target_compile_options(anomaly_plugin_compatibility PRIVATE /W4 /permissive- /EHsc)
target_link_libraries(anomaly_plugin_compatibility PUBLIC anomaly_plugin_manifest)

add_library(anomaly_plugin_package STATIC src/plugin/plugin_package.cpp)
target_include_directories(anomaly_plugin_package PUBLIC include)
target_compile_definitions(
    anomaly_plugin_package PUBLIC UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX)
target_compile_options(anomaly_plugin_package PRIVATE /W4 /permissive- /EHsc)

add_library(anomaly_artifact_bundle STATIC src/repository/artifact_bundle.cpp)
target_include_directories(anomaly_artifact_bundle PUBLIC include)
target_compile_definitions(
    anomaly_artifact_bundle PUBLIC UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX)
target_compile_options(anomaly_artifact_bundle PRIVATE /W4 /permissive- /EHsc)
target_link_libraries(anomaly_artifact_bundle PUBLIC anomaly_artifact_crypto anomaly_plugin_package)

add_library(anomaly_repository_index STATIC src/repository/repository_index.cpp)
target_include_directories(
    anomaly_repository_index PUBLIC include PRIVATE "${GENERATED_DIR}")
target_compile_definitions(
    anomaly_repository_index PUBLIC UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX)
target_compile_options(anomaly_repository_index PRIVATE /W4 /permissive- /EHsc)
target_link_libraries(anomaly_repository_index
    PUBLIC anomaly_semver anomaly_artifact_crypto
    PRIVATE nlohmann_json::nlohmann_json nlohmann_json_schema_validator::validator)

add_library(anomaly_repository_configuration STATIC
    src/repository/repository_configuration.cpp)
target_include_directories(
    anomaly_repository_configuration PUBLIC include PRIVATE "${GENERATED_DIR}")
target_compile_definitions(
    anomaly_repository_configuration PUBLIC UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX)
target_compile_options(anomaly_repository_configuration PRIVATE /W4 /permissive- /EHsc)
target_link_libraries(anomaly_repository_configuration
    PUBLIC anomaly_repository_index
    PRIVATE nlohmann_json::nlohmann_json nlohmann_json_schema_validator::validator)

add_library(anomaly_repository_policy STATIC
    src/repository/repository_policy.cpp)
target_include_directories(
    anomaly_repository_policy PUBLIC include PRIVATE "${GENERATED_DIR}")
target_compile_definitions(
    anomaly_repository_policy PUBLIC UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX)
target_compile_options(anomaly_repository_policy PRIVATE /W4 /permissive- /EHsc)
target_link_libraries(anomaly_repository_policy
    PUBLIC anomaly_repository_configuration
    PRIVATE nlohmann_json::nlohmann_json nlohmann_json_schema_validator::validator)

add_library(anomaly_runtime_launch STATIC
    src/repository/runtime_launch.cpp)
target_include_directories(anomaly_runtime_launch PUBLIC include)
target_compile_definitions(
    anomaly_runtime_launch PUBLIC UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX)
target_compile_options(anomaly_runtime_launch PRIVATE /W4 /permissive- /EHsc)

add_library(anomaly_update_transaction STATIC src/repository/update_transaction.cpp)
target_include_directories(anomaly_update_transaction PUBLIC include)
target_compile_definitions(
    anomaly_update_transaction PUBLIC UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX)
target_compile_options(anomaly_update_transaction PRIVATE /W4 /permissive- /EHsc)
target_link_libraries(anomaly_update_transaction PUBLIC
    anomaly_repository_index anomaly_artifact_bundle anomaly_build_profile anomaly_plugin_manifest
    PRIVATE nlohmann_json::nlohmann_json)

add_library(anomaly_repository_network STATIC src/repository/repository_network.cpp)
target_include_directories(anomaly_repository_network PUBLIC include)
target_compile_definitions(
    anomaly_repository_network PUBLIC UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX)
target_compile_options(anomaly_repository_network PRIVATE /W4 /permissive- /EHsc)
target_link_libraries(anomaly_repository_network PUBLIC winhttp Shlwapi)

add_library(anomaly_repository_coordinator STATIC
    src/repository/repository_coordinator.cpp
    src/repository/plugin_repository_config.cpp
    src/repository/plugin_list.cpp
    src/repository/safe_zip.cpp)
target_include_directories(anomaly_repository_coordinator PUBLIC include)
target_compile_definitions(
    anomaly_repository_coordinator PUBLIC UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX)
target_compile_options(anomaly_repository_coordinator PRIVATE /W4 /permissive- /EHsc)
target_link_libraries(anomaly_repository_coordinator
    PUBLIC anomaly_repository_network anomaly_semver anomaly_miniz
        nlohmann_json::nlohmann_json
    PRIVATE anomaly_artifact_crypto anomaly_plugin_manifest anomaly_plugin_package)

add_library(anomaly_plugin_catalog STATIC src/plugin/plugin_catalog.cpp)
target_include_directories(anomaly_plugin_catalog PUBLIC include)
target_compile_definitions(
    anomaly_plugin_catalog PUBLIC UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX)
target_compile_options(anomaly_plugin_catalog PRIVATE /W4 /permissive- /EHsc)
target_link_libraries(
    anomaly_plugin_catalog PUBLIC anomaly_plugin_compatibility anomaly_plugin_package)

add_library(anomaly_plugin_dependency_resolver STATIC src/plugin/plugin_dependency_resolver.cpp)
target_include_directories(anomaly_plugin_dependency_resolver PUBLIC include)
target_compile_definitions(
    anomaly_plugin_dependency_resolver PUBLIC UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX)
target_compile_options(anomaly_plugin_dependency_resolver PRIVATE /W4 /permissive- /EHsc)
target_link_libraries(
    anomaly_plugin_dependency_resolver PUBLIC anomaly_plugin_catalog)

add_library(anomaly_plugin_enablement STATIC src/plugin/plugin_enablement.cpp)
target_include_directories(anomaly_plugin_enablement PUBLIC include)
target_compile_definitions(
    anomaly_plugin_enablement PUBLIC UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX)
target_compile_options(anomaly_plugin_enablement PRIVATE /W4 /permissive- /EHsc)
target_link_libraries(anomaly_plugin_enablement
    PUBLIC anomaly_plugin_catalog PRIVATE nlohmann_json::nlohmann_json)

add_library(anomaly_plugin_native_dependency STATIC src/plugin/plugin_native_dependency.cpp)
target_include_directories(anomaly_plugin_native_dependency PUBLIC include)
target_compile_definitions(
    anomaly_plugin_native_dependency PUBLIC UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX)
target_compile_options(anomaly_plugin_native_dependency PRIVATE /W4 /permissive- /EHsc)
target_link_libraries(anomaly_plugin_native_dependency PUBLIC Psapi)

add_library(anomaly_plugin_shadow STATIC
    src/plugin/plugin_shadow_store.cpp
    src/plugin/plugin_file_watcher.cpp
    src/plugin/plugin_config_watcher.cpp)
target_include_directories(anomaly_plugin_shadow PUBLIC include)
target_compile_definitions(
    anomaly_plugin_shadow PUBLIC UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX)
target_compile_options(anomaly_plugin_shadow PRIVATE /W4 /permissive- /EHsc)
target_link_libraries(
    anomaly_plugin_shadow PUBLIC anomaly_plugin_catalog anomaly_plugin_native_dependency)

add_library(anomaly_plugin_runtime STATIC
    src/plugin/ipc_registry.cpp
    src/plugin/plugin_scope.cpp
    src/plugin/plugin_runtime.cpp)
target_include_directories(anomaly_plugin_runtime PUBLIC include)
target_compile_definitions(
    anomaly_plugin_runtime PUBLIC UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX)
target_compile_options(anomaly_plugin_runtime PRIVATE /W4 /permissive- /EHsc)

add_library(anomaly_mcp_service STATIC src/services/mcp_service.cpp)
target_include_directories(anomaly_mcp_service PUBLIC include)
target_compile_definitions(anomaly_mcp_service PUBLIC UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX)
target_compile_options(anomaly_mcp_service PRIVATE /W4 /permissive- /EHsc)
target_link_libraries(anomaly_mcp_service PUBLIC anomaly_plugin_runtime nlohmann_json::nlohmann_json advapi32)

add_library(anomaly_ui_resources STATIC
    src/ui/input_service.cpp
    src/ui/ui_resource_decoder.cpp
    src/ui/ui_resource_registry.cpp)
target_include_directories(anomaly_ui_resources PUBLIC include)
target_compile_definitions(
    anomaly_ui_resources PUBLIC UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX)
target_compile_options(anomaly_ui_resources PRIVATE /W4 /permissive- /EHsc)
target_link_libraries(anomaly_ui_resources PUBLIC anomaly_plugin_runtime ole32 shell32)

add_library(anomaly_hook_manager STATIC src/hook/hook_manager.cpp)
target_include_directories(anomaly_hook_manager PUBLIC include)
target_compile_definitions(
    anomaly_hook_manager PUBLIC UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX)
target_compile_options(anomaly_hook_manager PRIVATE /W4 /permissive- /EHsc)
target_link_libraries(anomaly_hook_manager PUBLIC anomaly_plugin_runtime)

add_library(anomaly_ui_service STATIC src/ui/ui_service_registry.cpp)
target_include_directories(anomaly_ui_service PUBLIC include)
target_compile_definitions(
    anomaly_ui_service PUBLIC UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX)
target_compile_options(anomaly_ui_service PRIVATE /W4 /permissive- /EHsc)

add_library(anomaly_platform_ui_model STATIC src/ui/platform_ui_model.cpp)
target_include_directories(anomaly_platform_ui_model PUBLIC include)
target_compile_definitions(
    anomaly_platform_ui_model PUBLIC UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX)
target_compile_options(anomaly_platform_ui_model PRIVATE /W4 /permissive- /EHsc)
target_link_libraries(
    anomaly_platform_ui_model PUBLIC anomaly_plugin_dependency_resolver
    anomaly_plugin_enablement anomaly_repository_coordinator)

add_library(anomaly_platform_settings STATIC src/ui/platform_settings.cpp)
target_include_directories(anomaly_platform_settings PUBLIC include)
target_compile_definitions(
    anomaly_platform_settings PUBLIC UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX)
target_compile_options(anomaly_platform_settings PRIVATE /W4 /permissive- /EHsc)
target_link_libraries(
    anomaly_platform_settings PUBLIC anomaly_reliable_storage
    PRIVATE nlohmann_json::nlohmann_json)

# Theme layout geometry and parsing. It has no ImGui or D3D dependency so the
# launcher, the in-game shell and the standalone verification can share it.
add_library(anomaly_platform_ui_layout STATIC src/ui/platform_ui_layout.cpp)
target_include_directories(anomaly_platform_ui_layout PUBLIC include)
target_compile_definitions(
    anomaly_platform_ui_layout PUBLIC UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX)
target_compile_options(anomaly_platform_ui_layout PRIVATE /W4 /permissive- /EHsc)

# First-launch notice: Markdown parser shared by the host and the preview.
add_library(anomaly_platform_notice STATIC src/ui/platform_notice.cpp)
target_include_directories(anomaly_platform_notice PUBLIC include)
target_compile_definitions(
    anomaly_platform_notice PUBLIC UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX)
target_compile_options(anomaly_platform_notice PRIVATE /W4 /permissive- /EHsc)
target_link_libraries(anomaly_platform_notice PRIVATE winhttp)
target_link_libraries(
    anomaly_platform_ui_layout PRIVATE nlohmann_json::nlohmann_json)

add_library(anomaly_minhook_backend STATIC src/hook/minhook_backend.cpp)
target_include_directories(anomaly_minhook_backend PUBLIC include)
target_compile_definitions(
    anomaly_minhook_backend PUBLIC UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX)
target_compile_options(anomaly_minhook_backend PRIVATE /W4 /permissive- /EHsc)
target_link_libraries(anomaly_minhook_backend PUBLIC anomaly_hook_manager minhook)

add_library(anomaly_scoped_platform STATIC src/plugin/scoped_platform_services.cpp)
target_include_directories(anomaly_scoped_platform PUBLIC include)
target_compile_definitions(
    anomaly_scoped_platform PUBLIC UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX)
target_compile_options(anomaly_scoped_platform PRIVATE /W4 /permissive- /EHsc)
target_link_libraries(
    anomaly_scoped_platform
    PUBLIC anomaly_internal_memory_services anomaly_reliable_storage anomaly_minhook_backend
    anomaly_signature_updater anomaly_web_server
    PRIVATE nlohmann_json::nlohmann_json nlohmann_json_schema_validator::validator)

add_library(anomaly_service_graph STATIC src/runtime/service_graph.cpp)
target_include_directories(anomaly_service_graph PUBLIC include)
target_compile_definitions(
    anomaly_service_graph PUBLIC UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX)
target_compile_options(anomaly_service_graph PRIVATE /W4 /permissive- /EHsc)
target_link_libraries(
    anomaly_runtime_kernel PUBLIC anomaly_service_graph anomaly_runtime_dispatchers)

if(CMAKE_VERSION VERSION_GREATER_EQUAL "3.26")
    set(ANOMALY_COPY_DIR_CMD copy_directory_if_different)
else()
    set(ANOMALY_COPY_DIR_CMD copy_directory)
endif()

set(ANOMALY_STAGED_NTE_PROFILE_DIRECTORY
    "${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/Anomaly/profiles/nte")
add_custom_target(anomaly_stage_nte_profiles ALL
    COMMAND "${CMAKE_COMMAND}" -E ${ANOMALY_COPY_DIR_CMD}
            "${CMAKE_SOURCE_DIR}/profiles/nte"
            "${ANOMALY_STAGED_NTE_PROFILE_DIRECTORY}"
    COMMENT "Synchronizing bundled NTE Profiles"
    VERBATIM)

# Compile plugin_manager.cpp once and share across anomaly_core, anomaly_test_host,
# anomaly-platform-preview, and anomaly_ui_overlay_fixture (TLS-free for manual-mapped Core).
add_library(anomaly_plugin_manager STATIC src/plugin/plugin_manager.cpp)
target_include_directories(anomaly_plugin_manager PRIVATE include)
target_compile_definitions(anomaly_plugin_manager PRIVATE UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX)
target_compile_options(anomaly_plugin_manager PRIVATE /W4 /permissive- /EHsc /utf-8)
target_link_libraries(anomaly_plugin_manager PUBLIC
    ue5mem_core anomaly_plugin_shadow anomaly_plugin_dependency_resolver anomaly_plugin_enablement
    anomaly_adapter_services anomaly_plugin_runtime
    anomaly_structured_logger anomaly_scoped_platform anomaly_ui_resources anomaly_mcp_service
    anomaly_i18n anomaly_plugin_profile nlohmann_json::nlohmann_json)

add_library(anomaly_core SHARED
    src/runtime/core_main.cpp
    src/runtime/manual_map_exception.cpp
    src/ui/platform_host.cpp
    "${PLATFORM_UI_RESOURCES_RC}"
    src/render/embedded_bridge.cpp
    src/game/nte/nte_esc_menu_bridge.cpp
    src/render/dx12/embedded_discovery.cpp
    src/render/embedded_input.cpp
    src/render/embedded_renderer.cpp
    src/render/dx11/renderer.cpp
    src/render/dx12/renderer.cpp
    src/render/dx12/frame_aux.cpp
    src/render/dx12/frame_aux_payload.cpp
    src/render/embedded_ui_resource_render_backend.cpp
    src/render/dx11/ui_resource_backend.cpp
    src/render/dx12/ui_resource_backend.cpp
    src/ui/embedded_ui.cpp
)
set_target_properties(anomaly_core PROPERTIES
    OUTPUT_NAME "Anomaly.Core"
    PREFIX ""
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/Anomaly"
    LIBRARY_OUTPUT_DIRECTORY "${CMAKE_LIBRARY_OUTPUT_DIRECTORY}/Anomaly")
target_include_directories(anomaly_core PRIVATE include src "${GENERATED_DIR}")
target_compile_definitions(anomaly_core PRIVATE UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX)
target_compile_options(anomaly_core PRIVATE /W4 /permissive- /EHsc)

# The Core is manually mapped and cannot use MSVC's loader-managed TLS slot for
# function-local static guards. These targets initialize their process-scoped
# local statics on the lifecycle thread before publishing concurrent services.
set(ANOMALY_MANUAL_MAP_TLS_FREE_TARGETS
    anomaly_telemetry
    anomaly_pak_mod_catalog
    anomaly_memory_files
    anomaly_core
    anomaly_plugin_manager
    anomaly_i18n
    anomaly_adapter_services
    anomaly_imgui
    anomaly_nte_profile_runtime
    anomaly_pak_mod_runtime
    anomaly_plugin_manifest
    anomaly_plugin_profile
    anomaly_platform_notice
    anomaly_reliable_storage
    anomaly_repository_configuration
    anomaly_repository_index
    anomaly_repository_policy
    anomaly_service_graph
    anomaly_web_server
    anomaly_mcp_service
    nlohmann_json_schema_validator)
foreach(target IN LISTS ANOMALY_MANUAL_MAP_TLS_FREE_TARGETS)
    target_compile_options(${target} PRIVATE $<$<COMPILE_LANGUAGE:CXX>:/Zc:threadSafeInit->)
endforeach()
target_link_libraries(
    anomaly_core PRIVATE
    bcrypt d3dcompiler
    anomaly_telemetry
    ue5mem_core anomaly_runtime_kernel anomaly_imgui anomaly_minhook_backend anomaly_ui_service
    anomaly_platform_ui_model
    anomaly_platform_settings
    anomaly_platform_ui_layout
    anomaly_platform_notice
    anomaly_plugin_manager
    anomaly_scoped_platform
    anomaly_plugin_shadow anomaly_plugin_dependency_resolver anomaly_plugin_enablement
    anomaly_nte_profile_runtime
    anomaly_pak_mod_runtime
    anomaly_websocket_server
    anomaly_web_server
    anomaly_repository_coordinator
    anomaly_crash_reporter
    anomaly_structured_logger anomaly_ui_resources anomaly_i18n anomaly_plugin_profile anomaly_mcp_service
    nlohmann_json::nlohmann_json)
add_dependencies(anomaly_core anomaly_stage_nte_profiles)
add_custom_command(TARGET anomaly_core POST_BUILD
    COMMAND "${CMAKE_COMMAND}" -E copy_if_different
            "${CMAKE_SOURCE_DIR}/CONTACT"
            "$<TARGET_FILE_DIR:anomaly_core>/CONTACT"
    COMMAND "${CMAKE_COMMAND}"
            "-DANOMALY_RUNTIME_ROOT=$<TARGET_FILE_DIR:anomaly_core>"
            -P "${CMAKE_SOURCE_DIR}/cmake/initialize_runtime_config.cmake"
    COMMAND "${CMAKE_COMMAND}" -E copy_if_different
            "${CMAKE_SOURCE_DIR}/config/repository.json"
            "$<TARGET_FILE_DIR:anomaly_core>/repository.json"
    COMMAND "${CMAKE_COMMAND}" -E copy_if_different
            "${CMAKE_SOURCE_DIR}/config/plugin-repositories.json"
            "$<TARGET_FILE_DIR:anomaly_core>/plugin-repositories.json"
    COMMAND "${CMAKE_COMMAND}" -E ${ANOMALY_COPY_DIR_CMD}
            "${CMAKE_SOURCE_DIR}/locales/host"
            "$<TARGET_FILE_DIR:anomaly_core>/locales/host"
    # The notice text ships as content, not as a compiled string.
    COMMAND "${CMAKE_COMMAND}" -E ${ANOMALY_COPY_DIR_CMD}
            "${CMAKE_SOURCE_DIR}/notices"
            "$<TARGET_FILE_DIR:anomaly_core>/notices"
    COMMAND "${CMAKE_COMMAND}" -E ${ANOMALY_COPY_DIR_CMD}
            "${CMAKE_SOURCE_DIR}/assets/fonts"
            "$<TARGET_FILE_DIR:anomaly_core>/assets/fonts"
    # Theme artwork and presets ship with the runtime too: the preview fixture
    # deploys them and the injected host resolves the same entry points.
    COMMAND "${CMAKE_COMMAND}" -E ${ANOMALY_COPY_DIR_CMD}
            "${CMAKE_SOURCE_DIR}/assets/images"
            "$<TARGET_FILE_DIR:anomaly_core>/assets/images"
    COMMAND "${CMAKE_COMMAND}" -E ${ANOMALY_COPY_DIR_CMD}
            "${CMAKE_SOURCE_DIR}/config/themes"
            "$<TARGET_FILE_DIR:anomaly_core>/config/themes")

add_library(dwmapi SHARED
    src/bootstrap/dwmapi/proxy_main.cpp
    "${PROXY_CPP}"
    "${PROXY_ASM}"
    "${PROXY_DEF}"
)
set_target_properties(dwmapi PROPERTIES
    OUTPUT_NAME dwmapi
    ARCHIVE_OUTPUT_NAME anomaly_dwmapi
    PREFIX "")
target_include_directories(dwmapi PRIVATE include "${GENERATED_DIR}")
target_compile_definitions(dwmapi PRIVATE UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX)
target_compile_options(dwmapi PRIVATE $<$<COMPILE_LANGUAGE:CXX>:/W4 /permissive- /EHsc>)
target_link_libraries(dwmapi PRIVATE anomaly_bootstrap_client anomaly_runtime_launch)
add_dependencies(dwmapi anomaly_core)

add_executable(anomaly_cli apps/cli/main.cpp)
set_target_properties(anomaly_cli PROPERTIES OUTPUT_NAME "anomaly-cli")
target_compile_definitions(anomaly_cli PRIVATE UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX)
target_compile_options(anomaly_cli PRIVATE /W4 /permissive- /EHsc)

add_executable(anomaly_inspect apps/cli/inspect_main.cpp)
set_target_properties(anomaly_inspect PROPERTIES OUTPUT_NAME "anomaly-inspect")
target_compile_definitions(anomaly_inspect PRIVATE UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX)
target_compile_options(anomaly_inspect PRIVATE /W4 /permissive- /EHsc)

add_executable(anomaly-profile apps/profile_tool/main.cpp)
target_include_directories(anomaly-profile PRIVATE include)
target_compile_definitions(
    anomaly-profile PRIVATE UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX)
target_compile_options(anomaly-profile PRIVATE /W4 /permissive- /EHsc)
target_link_libraries(anomaly-profile PRIVATE anomaly_build_profile)

add_executable(anomaly-plugin apps/plugin_tool/main.cpp)
set_target_properties(anomaly-plugin PROPERTIES OUTPUT_NAME "anomaly-plugin")
target_include_directories(anomaly-plugin PRIVATE include)
target_compile_definitions(anomaly-plugin PRIVATE UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX)
target_compile_options(anomaly-plugin PRIVATE /W4 /permissive- /EHsc)
target_link_libraries(anomaly-plugin PRIVATE
    anomaly_plugin_manifest anomaly_plugin_package anomaly_artifact_bundle bcrypt)

add_executable(anomaly_abi_snapshot apps/abi_snapshot/main.cpp)
set_target_properties(anomaly_abi_snapshot PROPERTIES OUTPUT_NAME "anomaly-abi-snapshot")
target_link_libraries(anomaly_abi_snapshot PRIVATE Anomaly::sdk)
target_compile_options(anomaly_abi_snapshot PRIVATE /W4 /permissive- /EHsc)

# Attaches the runtime core to a game that is already running. It shares the mapper the launcher uses,
# so the attach it performs is the same one the launcher's live-attach mode performs.
add_executable(anomaly_injector apps/injector/main.cpp)
set_target_properties(anomaly_injector PROPERTIES OUTPUT_NAME "anomaly-inject")
target_include_directories(anomaly_injector PRIVATE include)
target_compile_definitions(anomaly_injector PRIVATE UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX)
target_compile_options(anomaly_injector PRIVATE /W4 /permissive- /EHsc)
target_link_libraries(anomaly_injector PRIVATE anomaly_manual_map)

add_executable(anomaly_test_host apps/test_host/main.cpp)
set_target_properties(anomaly_test_host PROPERTIES OUTPUT_NAME "anomaly-test-host")
target_include_directories(anomaly_test_host PRIVATE include)
target_compile_definitions(anomaly_test_host PRIVATE UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX)
target_compile_options(anomaly_test_host PRIVATE /W4 /permissive- /EHsc)
target_link_libraries(anomaly_test_host PRIVATE
    anomaly_plugin_manager Psapi)

if(ANOMALY_BUILD_TEST_FIXTURES)
    enable_testing()
    add_executable(anomaly_launcher_mod_list_fixture apps/launcher/tests/mod_list_test.cpp)
    target_compile_options(anomaly_launcher_mod_list_fixture PRIVATE /W4 /permissive- /EHsc)
    target_link_libraries(anomaly_launcher_mod_list_fixture PRIVATE anomaly_imgui)
    add_test(NAME launcher_mod_list_scrollbar COMMAND anomaly_launcher_mod_list_fixture)
    add_executable(anomaly_better_tv_startup_fixture EXCLUDE_FROM_ALL
        plugins/BetterTV/tests/better_tv_startup_fixture.cpp plugins/BetterTV/audio_output.cpp
        plugins/BetterTV/bilibili_source.cpp plugins/BetterTV/media_prepare.cpp
        plugins/BetterTV/bilibili_api.cpp plugins/BetterTV/media_download.cpp
        plugins/BetterTV/media_validate.cpp plugins/BetterTV/http_client.cpp
        plugins/BetterTV/file_picker.cpp)
    target_include_directories(anomaly_better_tv_startup_fixture PRIVATE "${CMAKE_SOURCE_DIR}" include)
    target_compile_definitions(anomaly_better_tv_startup_fixture PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN UNICODE _UNICODE)
    target_compile_options(anomaly_better_tv_startup_fixture PRIVATE /utf-8 /EHsc)
    target_link_libraries(anomaly_better_tv_startup_fixture PRIVATE Anomaly::sdk nlohmann_json::nlohmann_json
        mfplay mfreadwrite mfplat mfuuid propsys ole32 xaudio2 shell32 uuid user32 winhttp bcrypt)
    add_test(NAME better_tv_startup_isolation COMMAND anomaly_better_tv_startup_fixture)
    add_executable(anomaly_better_tv_restore_fixture EXCLUDE_FROM_ALL
        plugins/BetterTV/tests/better_tv_restore_fixture.cpp plugins/BetterTV/audio_output.cpp
        plugins/BetterTV/bilibili_source.cpp plugins/BetterTV/media_prepare.cpp
        plugins/BetterTV/bilibili_api.cpp plugins/BetterTV/media_download.cpp
        plugins/BetterTV/media_validate.cpp plugins/BetterTV/http_client.cpp
        plugins/BetterTV/file_picker.cpp)
    target_include_directories(anomaly_better_tv_restore_fixture PRIVATE "${CMAKE_SOURCE_DIR}" include)
    target_compile_definitions(anomaly_better_tv_restore_fixture PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN UNICODE _UNICODE)
    target_compile_options(anomaly_better_tv_restore_fixture PRIVATE /utf-8 /EHsc)
    target_link_libraries(anomaly_better_tv_restore_fixture PRIVATE Anomaly::sdk nlohmann_json::nlohmann_json
        mfplay mfreadwrite mfplat mfuuid propsys ole32 xaudio2 shell32 uuid user32 winhttp bcrypt)
    add_test(NAME better_tv_restore COMMAND anomaly_better_tv_restore_fixture
        "${CMAKE_SOURCE_DIR}/plugins/BetterTV/profile/compatibility.profile.json")
    add_executable(anomaly_better_tv_picker_fixture EXCLUDE_FROM_ALL
        plugins/BetterTV/tests/better_tv_picker_fixture.cpp plugins/BetterTV/file_picker.cpp)
    target_include_directories(anomaly_better_tv_picker_fixture PRIVATE "${CMAKE_SOURCE_DIR}")
    target_compile_definitions(anomaly_better_tv_picker_fixture PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN UNICODE _UNICODE)
    target_compile_options(anomaly_better_tv_picker_fixture PRIVATE /utf-8 /EHsc)
    target_link_libraries(anomaly_better_tv_picker_fixture PRIVATE ole32 shell32 uuid user32)
    add_test(NAME better_tv_picker_lifecycle COMMAND anomaly_better_tv_picker_fixture)
    set_tests_properties(better_tv_picker_lifecycle PROPERTIES TIMEOUT 15)
    add_executable(anomaly_better_tv_audio_fixture EXCLUDE_FROM_ALL
        plugins/BetterTV/tests/better_tv_audio_fixture.cpp plugins/BetterTV/audio_output.cpp)
    target_include_directories(anomaly_better_tv_audio_fixture PRIVATE "${CMAKE_SOURCE_DIR}")
    target_compile_definitions(anomaly_better_tv_audio_fixture PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
    target_compile_options(anomaly_better_tv_audio_fixture PRIVATE /utf-8 /EHsc)
    target_link_libraries(anomaly_better_tv_audio_fixture PRIVATE mfplay mfreadwrite mfplat mfuuid propsys ole32 xaudio2)
    add_executable(anomaly_better_tv_link_fixture EXCLUDE_FROM_ALL
        plugins/BetterTV/tests/better_tv_link_fixture.cpp plugins/BetterTV/bilibili_source.cpp)
    target_include_directories(anomaly_better_tv_link_fixture PRIVATE "${CMAKE_SOURCE_DIR}")
    target_compile_definitions(anomaly_better_tv_link_fixture PRIVATE
        NOMINMAX WIN32_LEAN_AND_MEAN UNICODE _UNICODE)
    target_compile_options(anomaly_better_tv_link_fixture PRIVATE /utf-8 /W4 /permissive- /EHsc)
    target_link_libraries(anomaly_better_tv_link_fixture PRIVATE winhttp)
    add_test(NAME better_tv_bilibili_link COMMAND anomaly_better_tv_link_fixture)
    add_executable(anomaly_better_tv_prepare_fixture EXCLUDE_FROM_ALL
        plugins/BetterTV/tests/better_tv_prepare_fixture.cpp
        plugins/BetterTV/media_prepare.cpp plugins/BetterTV/bilibili_source.cpp
        plugins/BetterTV/bilibili_api.cpp plugins/BetterTV/media_download.cpp
        plugins/BetterTV/media_validate.cpp plugins/BetterTV/http_client.cpp)
    target_include_directories(anomaly_better_tv_prepare_fixture PRIVATE "${CMAKE_SOURCE_DIR}")
    target_compile_definitions(anomaly_better_tv_prepare_fixture PRIVATE
        NOMINMAX WIN32_LEAN_AND_MEAN UNICODE _UNICODE)
    target_compile_options(anomaly_better_tv_prepare_fixture PRIVATE /utf-8 /W4 /permissive- /EHsc)
    target_link_libraries(anomaly_better_tv_prepare_fixture PRIVATE
        nlohmann_json::nlohmann_json winhttp shell32 ole32 bcrypt
        mfplat mfreadwrite mfuuid)
    add_test(NAME better_tv_bilibili_prepare COMMAND anomaly_better_tv_prepare_fixture
        "${CMAKE_SOURCE_DIR}/plugins/BetterTV/tests/data")
    add_executable(anomaly_better_tv_bilibili_api_fixture EXCLUDE_FROM_ALL
        plugins/BetterTV/tests/better_tv_bilibili_api_fixture.cpp
        plugins/BetterTV/bilibili_api.cpp plugins/BetterTV/bilibili_source.cpp
        plugins/BetterTV/http_client.cpp)
    target_include_directories(anomaly_better_tv_bilibili_api_fixture PRIVATE "${CMAKE_SOURCE_DIR}")
    target_compile_definitions(anomaly_better_tv_bilibili_api_fixture PRIVATE
        NOMINMAX WIN32_LEAN_AND_MEAN UNICODE _UNICODE)
    target_compile_options(anomaly_better_tv_bilibili_api_fixture PRIVATE
        /utf-8 /W4 /permissive- /EHsc)
    target_link_libraries(anomaly_better_tv_bilibili_api_fixture PRIVATE winhttp bcrypt)
    add_test(NAME better_tv_bilibili_api COMMAND anomaly_better_tv_bilibili_api_fixture)
    add_executable(anomaly_better_tv_media_fixture EXCLUDE_FROM_ALL
        plugins/BetterTV/tests/better_tv_media_fixture.cpp
        plugins/BetterTV/media_download.cpp plugins/BetterTV/media_validate.cpp
        plugins/BetterTV/http_client.cpp)
    target_include_directories(anomaly_better_tv_media_fixture PRIVATE "${CMAKE_SOURCE_DIR}")
    target_compile_definitions(anomaly_better_tv_media_fixture PRIVATE
        NOMINMAX WIN32_LEAN_AND_MEAN UNICODE _UNICODE)
    target_compile_options(anomaly_better_tv_media_fixture PRIVATE
        /utf-8 /W4 /permissive- /EHsc)
    target_link_libraries(anomaly_better_tv_media_fixture PRIVATE
        winhttp shell32 ole32 mfplat mfreadwrite mfuuid)
    add_test(NAME better_tv_media COMMAND anomaly_better_tv_media_fixture
        "${CMAKE_SOURCE_DIR}/plugins/BetterTV/tests/data")
    add_test(NAME better_tv_video_localization COMMAND pwsh -NoProfile -File
        "${CMAKE_CURRENT_SOURCE_DIR}/tools/check_plugin_i18n.ps1" -Plugin BetterTV)
    add_executable(anomaly_ue5_assets_fixture
        apps/test_host/ue5_assets_fixture.cpp apps/test_host/ue5_assets_c_fixture.c)
    target_link_libraries(anomaly_ue5_assets_fixture PRIVATE anomaly_adapter_services Anomaly::sdk)
    target_compile_options(anomaly_ue5_assets_fixture PRIVATE /W4 /utf-8)
    target_compile_options(anomaly_ue5_assets_fixture PRIVATE $<$<COMPILE_LANGUAGE:CXX>:/EHsc>)
    add_test(NAME ue5_assets_contract COMMAND anomaly_ue5_assets_fixture
        "${CMAKE_SOURCE_DIR}/profiles/nte/nte-current.json")
    anomaly_add_plugin(anomaly_test_hook_lifecycle_plugin NO_RELEASE
        SOURCES apps/test_host/hook_lifecycle_fixture_plugin.cpp
        MANIFEST apps/test_host/hook_lifecycle_fixture_manifest.json
        PACKAGE_NAME HookLifecycleFixture
        OUTPUT_DIRECTORY "${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/fixtures/HookLifecycleFixture")
    add_dependencies(anomaly_test_host anomaly_test_hook_lifecycle_plugin)
    add_test(NAME plugin_hook_stop_order
        COMMAND anomaly_test_host --hook-stop-order-fixture --plugin
            "$<TARGET_FILE_DIR:anomaly_test_hook_lifecycle_plugin>")
    add_test(NAME plugin_enablement_drain
        COMMAND anomaly_test_host --enablement-drain-fixture --plugin
            "$<TARGET_FILE_DIR:anomaly_test_hook_lifecycle_plugin>")
    add_executable(anomaly_profile_compatibility_fixture apps/test_host/profile_compatibility_fixture.cpp)
    target_link_libraries(anomaly_profile_compatibility_fixture PRIVATE anomaly_symbol_resolver nlohmann_json::nlohmann_json)
    target_compile_options(anomaly_profile_compatibility_fixture PRIVATE /W4 /permissive- /EHsc /utf-8)
    add_test(NAME profile_compatibility COMMAND anomaly_profile_compatibility_fixture
        "${CMAKE_SOURCE_DIR}/profiles/nte/nte-current.json")
    add_executable(anomaly_d3d12_interop_fixture
        apps/render_fixture/d3d12_interop_fixture.cpp)
    target_include_directories(anomaly_d3d12_interop_fixture PRIVATE include src)
    target_compile_definitions(anomaly_d3d12_interop_fixture PRIVATE
        UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX)
    target_compile_options(anomaly_d3d12_interop_fixture PRIVATE /W4 /permissive- /EHsc)
    target_link_libraries(anomaly_d3d12_interop_fixture PRIVATE d3d12 dxgi user32)
    add_test(NAME d3d12_interop COMMAND anomaly_d3d12_interop_fixture)
    add_executable(anomaly-platform-preview WIN32 apps/platform_preview/main.cpp
        src/ui/platform_host.cpp
        "${PLATFORM_UI_RESOURCES_RC}")
    set_target_properties(anomaly-platform-preview PROPERTIES
        OUTPUT_NAME "anomaly-platform-preview")
    target_include_directories(anomaly-platform-preview PRIVATE include src "${GENERATED_DIR}" "")
    target_compile_definitions(anomaly-platform-preview PRIVATE
        UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX)
    target_compile_options(anomaly-platform-preview PRIVATE /W4 /permissive- /EHsc /utf-8)
    target_link_libraries(
        anomaly-platform-preview PRIVATE
        anomaly_plugin_manager anomaly_imgui
        anomaly_platform_ui_model anomaly_platform_settings anomaly_platform_ui_layout
        anomaly_platform_notice ole32 shell32 comdlg32)
    add_dependencies(anomaly-platform-preview anomaly_stage_nte_profiles)
endif()

include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/launcher_archive.cmake")

add_executable(anomaly_launcher WIN32
    apps/launcher/main.cpp
    apps/launcher/AnomalyLauncher.manifest
    "${LAUNCHER_RESOURCES_RC}")
set_target_properties(anomaly_launcher PROPERTIES OUTPUT_NAME "AnomalyLauncher")
target_link_libraries(anomaly_launcher PRIVATE winhttp anomaly_launcher_archive)
target_link_libraries(anomaly_launcher PRIVATE nlohmann_json::nlohmann_json anomaly_pak_mod_catalog)
target_link_libraries(anomaly_launcher PRIVATE advapi32)
# The launcher carries a few user-facing strings inline; /utf-8 keeps them valid.
target_compile_options(anomaly_launcher PRIVATE /utf-8)
target_include_directories(anomaly_launcher PRIVATE include)
target_compile_definitions(
    anomaly_launcher PRIVATE UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX)
target_compile_options(anomaly_launcher PRIVATE /W4 /permissive- /EHsc)
target_link_options(anomaly_launcher PRIVATE /MANIFESTUAC:NO /DELAYLOAD:dwmapi.dll)
target_link_libraries(anomaly_launcher PRIVATE
    anomaly_telemetry
    anomaly_config anomaly_imgui anomaly_launcher_configuration anomaly_launcher_proxy
    anomaly_launcher_release anomaly_manual_map
    anomaly_platform_notice anomaly_platform_settings anomaly_platform_ui_layout
    anomaly_runtime_launch anomaly_ui_resources
    ole32 shell32 delayimp dcomp)
# The runtime payload the launcher is installed with is complete without a plugin hook, so the launcher
# depends only on the pieces it actually loads.
add_dependencies(anomaly_launcher dwmapi anomaly_core)

option(ANOMALY_BUILD_SDK_EXAMPLES "Build the Anomaly 1.0 SDK example plugins" ON)
option(ANOMALY_BUILD_BUILTIN_PLUGINS "Build Anomaly bundled plugins" ON)
# Developer test plugin packages are neither built nor installed unless asked for. They
# install through the TestPlugins component alone, which no release component stages
# (`tools/package_release.ps1` installs GameRuntime, SDK and Tools), and building them
# would cost time on every default build. `build.cmd testplugins` turns both on.
option(ANOMALY_BUILD_TEST_PLUGINS
    "Build and install the developer test plugin packages" OFF)
set(ANOMALY_PLATFORM_PREVIEW_STAGE_COMMANDS
    COMMAND "${CMAKE_COMMAND}" -E make_directory
            "$<TARGET_FILE_DIR:anomaly-platform-preview>/Anomaly"
    COMMAND "${CMAKE_COMMAND}" -E copy_directory
            "${CMAKE_SOURCE_DIR}/locales/host"
            "$<TARGET_FILE_DIR:anomaly-platform-preview>/Anomaly/locales/host"
    COMMAND "${CMAKE_COMMAND}" -E copy_directory
            "${CMAKE_SOURCE_DIR}/notices"
            "$<TARGET_FILE_DIR:anomaly-platform-preview>/Anomaly/notices"
    COMMAND "${CMAKE_COMMAND}" -E copy_directory
            "${CMAKE_SOURCE_DIR}/assets/fonts"
            "$<TARGET_FILE_DIR:anomaly-platform-preview>/Anomaly/assets/fonts"
    COMMAND "${CMAKE_COMMAND}" -E copy_directory
            "${CMAKE_SOURCE_DIR}/assets/images"
            "$<TARGET_FILE_DIR:anomaly-platform-preview>/Anomaly/assets/images")

# Theme presets are shipped content, so the whole directory is deployed exactly
# like locales and artwork. `layout.json` is deliberately absent from the source
# directory: it is the shared document the running build creates the first time a
# background is changed, and it lives in the deployed tree only.
list(APPEND ANOMALY_PLATFORM_PREVIEW_STAGE_COMMANDS
    COMMAND "${CMAKE_COMMAND}" -E copy_directory
            "${CMAKE_SOURCE_DIR}/config/themes"
            "$<TARGET_FILE_DIR:anomaly-platform-preview>/Anomaly/config/themes")

if(ANOMALY_BUILD_SDK_EXAMPLES)
    # The SDK examples ship as sources in the SDK component; only NteCombatDemo is also a
    # runtime package, so the others are built without installing one.
    anomaly_add_plugin(anomaly_example_hello_ui C_ONLY NO_RELEASE
        SOURCES examples/hello_ui/plugin.c
        MANIFEST examples/hello_ui/manifest.json
        PACKAGE_NAME HelloUi
        OUTPUT_DIRECTORY "${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/sdk-examples/HelloUi")
    anomaly_add_plugin(anomaly_example_tick_counter NO_RELEASE
        SOURCES examples/tick_counter/plugin.cpp
        MANIFEST examples/tick_counter/manifest.json
        PACKAGE_NAME TickCounter
        OUTPUT_DIRECTORY "${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/sdk-examples/TickCounter")
    anomaly_add_plugin(anomaly_example_reliable_config NO_RELEASE
        SOURCES examples/reliable_config/plugin.cpp
        MANIFEST examples/reliable_config/manifest.json
        PACKAGE_NAME ReliableConfig
        OUTPUT_DIRECTORY "${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/sdk-examples/ReliableConfig")
    anomaly_add_plugin(anomaly_example_nte_inspector NO_RELEASE
        SOURCES examples/nte_inspector/plugin.cpp
        MANIFEST examples/nte_inspector/manifest.json
        PACKAGE_NAME NteInspector
        OUTPUT_DIRECTORY "${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/sdk-examples/NteInspector")
    anomaly_add_plugin(anomaly_example_nte_combat_demo
        SOURCES examples/nte_combat_demo/plugin.cpp
        MANIFEST examples/nte_combat_demo/manifest.json
        PACKAGE_NAME NteCombatDemo
        OUTPUT_DIRECTORY "${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/sdk-examples/NteCombatDemo")
    foreach(example_target IN ITEMS anomaly_example_hello_ui anomaly_example_tick_counter
            anomaly_example_reliable_config anomaly_example_nte_inspector
            anomaly_example_nte_combat_demo)
        target_compile_definitions(${example_target} PRIVATE UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX)
    endforeach()
endif()

# Client-side capture code is linked into each consumer. No host or plugin DLL dependency.
add_library(anomaly_camera_capture STATIC plugins/camera_capture.cpp)
add_library(Anomaly::camera_capture ALIAS anomaly_camera_capture)
set_target_properties(anomaly_camera_capture PROPERTIES EXPORT_NAME camera_capture)
target_link_libraries(anomaly_camera_capture PUBLIC Anomaly::sdk ole32)
target_compile_definitions(anomaly_camera_capture PRIVATE UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX)
target_compile_options(anomaly_camera_capture PRIVATE /utf-8)

if(ANOMALY_BUILD_BUILTIN_PLUGINS)
    anomaly_add_plugin(anomaly_builtin_nte_position
        SOURCES plugins/NtePosition/plugin.cpp
        MANIFEST plugins/NtePosition/manifest.json
        PACKAGE_NAME NtePosition
        OUTPUT_DIRECTORY "${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/builtin-plugins/NtePosition")
    anomaly_add_plugin(anomaly_builtin_nte_teleport
        SOURCES plugins/NteTeleport/plugin.cpp
        MANIFEST plugins/NteTeleport/manifest.json
        PACKAGE_NAME NteTeleport
        OUTPUT_DIRECTORY "${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/builtin-plugins/NteTeleport")
    anomaly_add_plugin(anomaly_builtin_nte_vehicle
        SOURCES plugins/NteVehicle/plugin.cpp plugins/NteVehicle/runtime.cpp
            plugins/NteVehicle/native_access.cpp plugins/NteVehicle/durability_guard.cpp
        MANIFEST plugins/NteVehicle/manifest.json
        PACKAGE_NAME NteVehicle
        OUTPUT_DIRECTORY "${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/builtin-plugins/NteVehicle")
    anomaly_add_plugin(anomaly_builtin_mod_manager
        SOURCES plugins/ModManager/plugin.cpp
        MANIFEST plugins/ModManager/manifest.json
        PACKAGE_NAME ModManager
        OUTPUT_DIRECTORY "${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/builtin-plugins/ModManager")
    target_compile_options(anomaly_builtin_mod_manager PRIVATE /utf-8)
    # The panel reads the Chinese category names its package ships in `assets/mod-groups.json`.
    target_link_libraries(anomaly_builtin_mod_manager PRIVATE nlohmann_json::nlohmann_json)
    anomaly_add_plugin(anomaly_builtin_night999
        SOURCES plugins/Night999/plugin.cpp
        MANIFEST plugins/Night999/manifest.json
        PACKAGE_NAME Night999
        OUTPUT_DIRECTORY "${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/builtin-plugins/Night999")
    anomaly_add_plugin(anomaly_builtin_godmode
        SOURCES plugins/GodMode/plugin.cpp
        MANIFEST plugins/GodMode/manifest.json
        PACKAGE_NAME GodMode
        OUTPUT_DIRECTORY "${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/builtin-plugins/GodMode")
    anomaly_add_plugin(anomaly_builtin_infinite_stamina
        SOURCES plugins/InfiniteStamina/plugin.cpp
        MANIFEST plugins/InfiniteStamina/manifest.json
        PACKAGE_NAME InfiniteStamina
        OUTPUT_DIRECTORY "${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/builtin-plugins/InfiniteStamina")
    anomaly_add_plugin(anomaly_builtin_nte_movement_hold TEST_PLUGIN
        SOURCES plugins/NteMovementHold/plugin.cpp
        MANIFEST plugins/NteMovementHold/manifest.json
        PACKAGE_NAME NteMovementHold
        OUTPUT_DIRECTORY "${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/builtin-plugins/NteMovementHold")
    anomaly_add_plugin(anomaly_builtin_nte_navigation TEST_PLUGIN
        SOURCES plugins/NteNavmeshDemo/plugin.cpp
        MANIFEST plugins/NteNavmeshDemo/manifest.json
        PACKAGE_NAME NteNavmeshDemo
        OUTPUT_DIRECTORY "${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/builtin-plugins/NteNavmeshDemo")
    anomaly_add_plugin(anomaly_builtin_nte_pickup_demo TEST_PLUGIN
        SOURCES plugins/NtePickupDemo/plugin.cpp
        MANIFEST plugins/NtePickupDemo/manifest.json
        PACKAGE_NAME NtePickupDemo
        OUTPUT_DIRECTORY "${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/builtin-plugins/NtePickupDemo")
    anomaly_add_plugin(anomaly_builtin_entity_esp
        SOURCES plugins/EntityESP/plugin.cpp
        MANIFEST plugins/EntityESP/manifest.json
        PACKAGE_NAME EntityESP
        OUTPUT_DIRECTORY "${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/builtin-plugins/EntityESP")
    anomaly_add_plugin(anomaly_builtin_memory_dump
        SOURCES plugins/MemoryDump/plugin.cpp
        MANIFEST plugins/MemoryDump/manifest.json
        PACKAGE_NAME MemoryDump
        OUTPUT_DIRECTORY "${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/builtin-plugins/MemoryDump")
    target_compile_options(anomaly_builtin_memory_dump PRIVATE /utf-8)

    anomaly_add_plugin(anomaly_builtin_training_dummy
        SOURCES plugins/TrainingDummy/plugin.cpp
        MANIFEST plugins/TrainingDummy/manifest.json
        PACKAGE_NAME TrainingDummy
        OUTPUT_DIRECTORY "${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/builtin-plugins/TrainingDummy")
    anomaly_add_plugin(anomaly_builtin_summon_lab
        SOURCES plugins/SummonLab/plugin.cpp
        MANIFEST plugins/SummonLab/manifest.json
        PACKAGE_NAME SummonLab
        OUTPUT_DIRECTORY "${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/builtin-plugins/SummonLab")
    target_link_libraries(anomaly_builtin_summon_lab PRIVATE nlohmann_json::nlohmann_json)
    target_compile_options(anomaly_builtin_summon_lab PRIVATE /utf-8)
    anomaly_add_plugin(anomaly_builtin_creative_mode
        SOURCES plugins/CreativeMode/plugin.cpp
        MANIFEST plugins/CreativeMode/manifest.json
        PACKAGE_NAME CreativeMode
        OUTPUT_DIRECTORY "${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/builtin-plugins/CreativeMode")
    target_link_libraries(anomaly_builtin_creative_mode PRIVATE nlohmann_json::nlohmann_json liblzma Cabinet windowscodecs ole32)
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
        "${CMAKE_SOURCE_DIR}/plugins/CreativeMode/assets/mcp-guide.md")
    file(READ "${CMAKE_SOURCE_DIR}/plugins/CreativeMode/assets/mcp-guide.md" ANOMALY_CREATIVE_MCP_GUIDE)
    # Split at section headings to stay below MSVC's 16 KiB per-literal limit.
    string(REPLACE "\n## " "\n)ANO_MCP_GUIDE\"\nR\"ANO_MCP_GUIDE(## "
        ANOMALY_CREATIVE_MCP_GUIDE "${ANOMALY_CREATIVE_MCP_GUIDE}")
    configure_file("${CMAKE_SOURCE_DIR}/plugins/CreativeMode/mcp_guide.hpp.in"
        "${CMAKE_CURRENT_BINARY_DIR}/creative_mcp_guide.hpp" @ONLY)
    target_include_directories(anomaly_builtin_creative_mode PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
    target_compile_options(anomaly_builtin_creative_mode PRIVATE /utf-8)

    anomaly_add_plugin(anomaly_builtin_camera_director
        SOURCES plugins/CameraDirector/plugin.cpp
        MANIFEST plugins/CameraDirector/manifest.json
        PACKAGE_NAME CameraDirector
        OUTPUT_DIRECTORY "${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/builtin-plugins/CameraDirector")
    target_link_libraries(anomaly_builtin_camera_director PRIVATE Anomaly::camera_capture nlohmann_json::nlohmann_json mfplat mfreadwrite mfuuid)
    target_compile_options(anomaly_builtin_camera_director PRIVATE /utf-8)

    anomaly_add_plugin(anomaly_builtin_better_photography
        SOURCES plugins/BetterPhotography/plugin.cpp
        MANIFEST plugins/BetterPhotography/manifest.json
        PACKAGE_NAME BetterPhotography
        OUTPUT_DIRECTORY "${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/builtin-plugins/BetterPhotography")
    target_link_libraries(anomaly_builtin_better_photography PRIVATE Anomaly::camera_capture nlohmann_json::nlohmann_json anomaly_miniz)
    target_compile_options(anomaly_builtin_better_photography PRIVATE /utf-8)
    anomaly_add_plugin(anomaly_builtin_auto_drive
        SOURCES plugins/AutoDrive/plugin.cpp
        MANIFEST plugins/AutoDrive/manifest.json
        PACKAGE_NAME AutoDrive
        OUTPUT_DIRECTORY "${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/builtin-plugins/AutoDrive")
    target_link_libraries(anomaly_builtin_auto_drive PRIVATE nlohmann_json::nlohmann_json)
    target_compile_options(anomaly_builtin_auto_drive PRIVATE /utf-8)
    anomaly_add_plugin(anomaly_builtin_object_inspector
        SOURCES plugins/ObjectInspector/plugin.cpp
        MANIFEST plugins/ObjectInspector/manifest.json
        PACKAGE_NAME ObjectInspector
        OUTPUT_DIRECTORY "${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/builtin-plugins/ObjectInspector")
    target_link_libraries(anomaly_builtin_object_inspector PRIVATE nlohmann_json::nlohmann_json)
    target_compile_options(anomaly_builtin_object_inspector PRIVATE /utf-8)
    anomaly_add_plugin(anomaly_builtin_health_display
        SOURCES plugins/HealthDisplay/plugin.cpp
        MANIFEST plugins/HealthDisplay/manifest.json
        PACKAGE_NAME HealthDisplay
        OUTPUT_DIRECTORY "${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/builtin-plugins/HealthDisplay")
    target_compile_options(anomaly_builtin_health_display PRIVATE /utf-8)
    # 开发者测试插件：只在 ANOMALY_BUILD_TEST_PLUGINS 打开时构建，并只随 TestPlugins 组件安装。
    anomaly_add_plugin(anomaly_builtin_mod_name_export TEST_PLUGIN
        SOURCES plugins/ModNameExport/plugin.cpp
        MANIFEST plugins/ModNameExport/manifest.json
        PACKAGE_NAME ModNameExport
        OUTPUT_DIRECTORY "${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/builtin-plugins/ModNameExport")
    anomaly_add_plugin(anomaly_builtin_pink_paw_heist_esp
        SOURCES
            plugins/PinkPawHeistESP/plugin.cpp
            plugins/PinkPawHeistESP/rob_bank_runtime.cpp
        MANIFEST plugins/PinkPawHeistESP/manifest.json
        PACKAGE_NAME PinkPawHeistESP
        OUTPUT_DIRECTORY "${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/builtin-plugins/PinkPawHeistESP")
    if(ANOMALY_BUILD_TEST_FIXTURES)
        add_executable(anomaly_pink_paw_bank_loop_fixture
            plugins/PinkPawHeistESP/tests/bank_loop_test.cpp
            plugins/PinkPawHeistESP/rob_bank_runtime.cpp)
        target_link_libraries(anomaly_pink_paw_bank_loop_fixture PRIVATE anomaly_sdk)
        target_include_directories(anomaly_pink_paw_bank_loop_fixture PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
        target_compile_options(anomaly_pink_paw_bank_loop_fixture PRIVATE /W4 /permissive- /EHsc /utf-8)
    endif()

    anomaly_add_plugin(anomaly_builtin_fake_uid
        SOURCES plugins/FakeUID/plugin.cpp
        MANIFEST plugins/FakeUID/manifest.json
        PACKAGE_NAME FakeUID
        OUTPUT_DIRECTORY "${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/builtin-plugins/FakeUID")
    anomaly_add_plugin(anomaly_builtin_camera_tools
        SOURCES plugins/CameraTools/plugin.cpp
        MANIFEST plugins/CameraTools/manifest.json
        PACKAGE_NAME CameraTools
        OUTPUT_DIRECTORY "${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/builtin-plugins/CameraTools")
    anomaly_add_plugin(anomaly_builtin_teleport_camera
        SOURCES plugins/TeleportCamera/plugin.cpp
        MANIFEST plugins/TeleportCamera/manifest.json
        PACKAGE_NAME TeleportCamera
        OUTPUT_DIRECTORY "${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/builtin-plugins/TeleportCamera")
    target_compile_options(anomaly_builtin_teleport_camera PRIVATE /utf-8)
    target_link_libraries(anomaly_builtin_teleport_camera PRIVATE anomaly_miniz)
    anomaly_add_plugin(anomaly_builtin_camera_blur_fix
        SOURCES plugins/CameraBlurFix/plugin.cpp
        MANIFEST plugins/CameraBlurFix/manifest.json
        PACKAGE_NAME CameraBlurFix
        OUTPUT_DIRECTORY "${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/builtin-plugins/CameraBlurFix")
    anomaly_add_plugin(anomaly_builtin_fps_unlocker
        SOURCES plugins/FpsUnlocker/plugin.cpp
        MANIFEST plugins/FpsUnlocker/manifest.json
        PACKAGE_NAME FpsUnlocker
        OUTPUT_DIRECTORY "${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/builtin-plugins/FpsUnlocker")
    target_compile_options(anomaly_builtin_fps_unlocker PRIVATE /utf-8)
    anomaly_add_plugin(anomaly_builtin_light_distance
        SOURCES plugins/LightDistance/plugin.cpp
        MANIFEST plugins/LightDistance/manifest.json
        PACKAGE_NAME LightDistance
        OUTPUT_DIRECTORY "${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/builtin-plugins/LightDistance")
    target_compile_options(anomaly_builtin_light_distance PRIVATE /utf-8)
    anomaly_add_plugin(anomaly_builtin_remote_shop
        SOURCES plugins/RemoteShop/plugin.cpp
        MANIFEST plugins/RemoteShop/manifest.json
        PACKAGE_NAME RemoteShop
        OUTPUT_DIRECTORY "${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/builtin-plugins/RemoteShop")
    target_compile_options(anomaly_builtin_remote_shop PRIVATE /utf-8 /W4 /EHsc)
    target_link_libraries(anomaly_builtin_remote_shop PRIVATE nlohmann_json::nlohmann_json windowscodecs ole32)
    anomaly_add_plugin(anomaly_builtin_better_pose
        SOURCES plugins/BetterPose/plugin.cpp plugins/BetterPose/blender_motion.hpp
        MANIFEST plugins/BetterPose/manifest.json
        PACKAGE_NAME BetterPose
        RESOURCE_DIRECTORIES data
        OUTPUT_DIRECTORY "${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/builtin-plugins/BetterPose")
    # MMD (VMD) -> Bip001 motion conversion. The Python converter in tools/mmd2bip is the
    # reference implementation; this is its C++ port, kept in a library because both the
    # BetterPose plugin (which converts in game) and the acceptance harness below need it.
    add_library(anomaly_mmd2bip_converter STATIC
        plugins/BetterPose/retarget/motion_builder.cpp)
    target_include_directories(anomaly_mmd2bip_converter PUBLIC plugins/BetterPose/retarget)
    target_compile_options(anomaly_mmd2bip_converter PRIVATE /W4 /permissive- /EHsc /utf-8)
    target_compile_definitions(anomaly_mmd2bip_converter PRIVATE
        WIN32_LEAN_AND_MEAN NOMINMAX)
    target_link_libraries(anomaly_mmd2bip_converter PUBLIC nlohmann_json::nlohmann_json)
    target_link_libraries(anomaly_builtin_better_pose PRIVATE anomaly_mmd2bip_converter winmm ws2_32)
    target_compile_options(anomaly_builtin_better_pose PRIVATE /utf-8)
    if(ANOMALY_BUILD_TEST_FIXTURES)
        add_executable(anomaly_better_pose_accessory_fixture
            plugins/BetterPose/tests/accessory_dynamics_test.cpp)
        target_compile_options(anomaly_better_pose_accessory_fixture PRIVATE /W4 /permissive- /EHsc)
        add_executable(anomaly_better_pose_blender_motion_fixture
            plugins/BetterPose/tests/blender_motion_test.cpp)
        target_compile_options(anomaly_better_pose_blender_motion_fixture PRIVATE
            /W4 /permissive- /EHsc /utf-8)
        target_include_directories(anomaly_better_pose_blender_motion_fixture PRIVATE
            plugins/BetterPose include)
        target_link_libraries(anomaly_better_pose_blender_motion_fixture PRIVATE
            nlohmann_json::nlohmann_json)
        add_executable(anomaly_better_pose_visibility_fixture
            plugins/BetterPose/tests/accessory_visibility_test.cpp)
        target_compile_options(anomaly_better_pose_visibility_fixture PRIVATE /W4 /permissive- /EHsc /utf-8)
        target_include_directories(anomaly_better_pose_visibility_fixture PRIVATE include)
        target_link_libraries(anomaly_better_pose_visibility_fixture PRIVATE
            anomaly_mmd2bip_converter winmm ws2_32 user32 ole32 shell32 uuid comdlg32 advapi32 shlwapi)
        add_executable(anomaly_better_pose_character_switch_fixture
            plugins/BetterPose/tests/character_switch_test.cpp)
        # This fixture includes plugins/BetterPose/plugin.cpp, so its object exceeds the default
        # section limit (C1128).
        target_compile_options(anomaly_better_pose_character_switch_fixture PRIVATE /W4 /permissive- /EHsc /utf-8 /bigobj)
        target_include_directories(anomaly_better_pose_character_switch_fixture PRIVATE include)
        target_link_libraries(anomaly_better_pose_character_switch_fixture PRIVATE
            anomaly_mmd2bip_converter winmm ws2_32 user32 ole32 shell32 uuid comdlg32 advapi32 shlwapi)
        add_executable(anomaly_better_pose_history_fixture
            plugins/BetterPose/tests/pose_history_test.cpp)
        target_compile_options(anomaly_better_pose_history_fixture PRIVATE /W4 /permissive- /EHsc /utf-8)
        add_executable(anomaly_better_pose_pose_document_fixture
            plugins/BetterPose/tests/pose_document_test.cpp)
        target_compile_options(anomaly_better_pose_pose_document_fixture PRIVATE /W4 /permissive- /EHsc /utf-8)
        add_executable(anomaly_better_pose_edit_history_fixture
            plugins/BetterPose/tests/edit_history_test.cpp)
        target_compile_options(anomaly_better_pose_edit_history_fixture PRIVATE /W4 /permissive- /EHsc /utf-8)
        add_executable(anomaly_better_pose_keyframe_fixture
            plugins/BetterPose/tests/keyframe_track_test.cpp)
        target_compile_options(anomaly_better_pose_keyframe_fixture PRIVATE /W4 /permissive- /EHsc /utf-8)
        add_executable(anomaly_better_pose_gizmo_fixture
            plugins/BetterPose/tests/rotation_gizmo_test.cpp)
        target_link_libraries(anomaly_better_pose_gizmo_fixture PRIVATE Anomaly::sdk)
        target_compile_options(anomaly_better_pose_gizmo_fixture PRIVATE /W4 /permissive- /EHsc /utf-8)
        add_executable(anomaly_better_pose_timeline_fixture
            plugins/BetterPose/tests/timeline_overlay_test.cpp)
        target_compile_options(anomaly_better_pose_timeline_fixture PRIVATE /W4 /permissive- /EHsc /utf-8)
        add_executable(anomaly_better_pose_limits_fixture
            plugins/BetterPose/tests/joint_limits_test.cpp)
        target_compile_options(anomaly_better_pose_limits_fixture PRIVATE /W4 /permissive- /EHsc /utf-8)
        add_executable(anomaly_better_pose_morph_fixture
            plugins/BetterPose/tests/morph_catalog_test.cpp)
        target_compile_options(anomaly_better_pose_morph_fixture PRIVATE /W4 /permissive- /EHsc /utf-8)
        add_executable(anomaly_better_pose_mirror_fixture
            plugins/BetterPose/tests/pose_mirror_test.cpp)
        target_compile_options(anomaly_better_pose_mirror_fixture PRIVATE /W4 /permissive- /EHsc /utf-8)
        add_executable(anomaly_better_pose_orbit_fixture
            plugins/BetterPose/tests/orbit_camera_test.cpp)
        target_compile_options(anomaly_better_pose_orbit_fixture PRIVATE /W4 /permissive- /EHsc /utf-8)
        add_executable(anomaly_better_pose_joint_drag_fixture
            plugins/BetterPose/tests/joint_drag_test.cpp)
        target_compile_options(anomaly_better_pose_joint_drag_fixture PRIVATE /W4 /permissive- /EHsc /utf-8)
        target_include_directories(anomaly_better_pose_joint_drag_fixture PRIVATE include)
        target_link_libraries(anomaly_better_pose_joint_drag_fixture PRIVATE
            anomaly_mmd2bip_converter winmm ws2_32 user32 ole32 shell32 uuid comdlg32 advapi32 shlwapi)
        add_executable(anomaly_better_pose_mmd_interpolation_fixture
            plugins/BetterPose/tests/mmd_interpolation_test.cpp)
        target_compile_options(anomaly_better_pose_mmd_interpolation_fixture PRIVATE
            /W4 /permissive- /EHsc /utf-8)
        target_link_libraries(anomaly_better_pose_mmd_interpolation_fixture PRIVATE
            anomaly_mmd2bip_converter)
        add_executable(anomaly_better_pose_standard_bone_fixture
            plugins/BetterPose/tests/standard_bone_retarget_test.cpp)
        target_compile_options(anomaly_better_pose_standard_bone_fixture PRIVATE
            /W4 /permissive- /EHsc /utf-8)
        target_link_libraries(anomaly_better_pose_standard_bone_fixture PRIVATE
            anomaly_mmd2bip_converter)
        add_executable(anomaly_better_pose_motion_amplitude_fixture
            plugins/BetterPose/tests/motion_amplitude_test.cpp)
        target_compile_options(anomaly_better_pose_motion_amplitude_fixture PRIVATE
            /W4 /permissive- /EHsc /utf-8)
        add_executable(anomaly_better_pose_motion_joint_fixture
            plugins/BetterPose/tests/motion_joint_calibration_test.cpp)
        target_compile_options(anomaly_better_pose_motion_joint_fixture PRIVATE
            /W4 /permissive- /EHsc /utf-8)
        add_executable(anomaly_better_pose_motion_travel_fixture
            plugins/BetterPose/tests/motion_travel_test.cpp)
        target_compile_options(anomaly_better_pose_motion_travel_fixture PRIVATE
            /W4 /permissive- /EHsc /utf-8)
        add_executable(anomaly_better_pose_endfield_reference_fixture
            plugins/BetterPose/tests/endfield_standard_reference_test.cpp)
        target_compile_options(anomaly_better_pose_endfield_reference_fixture PRIVATE
            /W4 /permissive- /EHsc /utf-8)
        target_link_libraries(anomaly_better_pose_endfield_reference_fixture PRIVATE
            nlohmann_json::nlohmann_json)
        add_executable(anomaly_better_pose_limb_calibration_fixture
            plugins/BetterPose/tests/limb_calibration_test.cpp)
        target_compile_options(anomaly_better_pose_limb_calibration_fixture PRIVATE
            /W4 /permissive- /EHsc /utf-8)
        target_include_directories(anomaly_better_pose_limb_calibration_fixture PRIVATE include)
        target_link_libraries(anomaly_better_pose_limb_calibration_fixture PRIVATE
            anomaly_mmd2bip_converter winmm ws2_32 user32 ole32 shell32 uuid comdlg32 advapi32 shlwapi)
        add_executable(anomaly_better_pose_t_pose_calibration_fixture
            plugins/BetterPose/tests/t_pose_calibration_test.cpp)
        target_compile_options(anomaly_better_pose_t_pose_calibration_fixture PRIVATE
            /W4 /permissive- /EHsc /utf-8)
        target_include_directories(anomaly_better_pose_t_pose_calibration_fixture PRIVATE include)
        target_link_libraries(anomaly_better_pose_t_pose_calibration_fixture PRIVATE
            anomaly_mmd2bip_converter winmm ws2_32 user32 ole32 shell32 uuid comdlg32 advapi32 shlwapi)
    endif()
    add_executable(anomaly_mmd2bip apps/mmd2bip/main.cpp)
    set_target_properties(anomaly_mmd2bip PROPERTIES OUTPUT_NAME "anomaly-mmd2bip")
    target_compile_options(anomaly_mmd2bip PRIVATE /W4 /permissive- /EHsc /utf-8)
    target_link_libraries(anomaly_mmd2bip PRIVATE anomaly_mmd2bip_converter)
    anomaly_add_plugin(anomaly_builtin_teleport_landmarks_probe TEST_PLUGIN
        SOURCES plugins/TeleportLandmarksProbe/plugin.cpp
        MANIFEST plugins/TeleportLandmarksProbe/manifest.json
        PACKAGE_NAME TeleportLandmarksProbe
        OUTPUT_DIRECTORY "${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/builtin-plugins/TeleportLandmarksProbe")
    anomaly_add_plugin(anomaly_builtin_map_spawn_exporter TEST_PLUGIN
        SOURCES plugins/MapSpawnExporter/plugin.cpp
        MANIFEST plugins/MapSpawnExporter/manifest.json
        PACKAGE_NAME MapSpawnExporter
        OUTPUT_DIRECTORY "${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/builtin-plugins/MapSpawnExporter")
    anomaly_add_plugin(anomaly_builtin_wallet_collector
        SOURCES plugins/WalletCollector/plugin.cpp
        MANIFEST plugins/WalletCollector/manifest.json
        PACKAGE_NAME WalletCollector
        OUTPUT_DIRECTORY "${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/builtin-plugins/WalletCollector")
    anomaly_add_plugin(anomaly_builtin_box_auto
        SOURCES plugins/BoxAuto/plugin.cpp
        MANIFEST plugins/BoxAuto/manifest.json
        PACKAGE_NAME BoxAuto
        OUTPUT_DIRECTORY "${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/builtin-plugins/BoxAuto")
    anomaly_add_plugin(anomaly_builtin_combat_box
        SOURCES plugins/CombatBox/plugin.cpp
        MANIFEST plugins/CombatBox/manifest.json
        PACKAGE_NAME CombatBox
        OUTPUT_DIRECTORY "${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/builtin-plugins/CombatBox")
    anomaly_add_plugin(anomaly_builtin_clone_enter
        SOURCES plugins/CloneEnter/plugin.cpp
        MANIFEST plugins/CloneEnter/manifest.json
        PACKAGE_NAME CloneEnter
        OUTPUT_DIRECTORY "${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/builtin-plugins/CloneEnter")
    # 自动日常：一条龙（打副本交给 Clone Enter 的 IPC）→ 一咖舍 → 两种奖励领取。
    anomaly_add_plugin(anomaly_builtin_auto_daily
        SOURCES
            plugins/AutoDaily/src/plugin.cpp
            plugins/AutoDaily/src/state.cpp
            plugins/AutoDaily/src/settings.cpp
            plugins/AutoDaily/src/profile_layout.cpp
            plugins/AutoDaily/src/game.cpp
            plugins/AutoDaily/src/dungeon.cpp
            plugins/AutoDaily/src/clone_enter.cpp
            plugins/AutoDaily/src/chain.cpp
            plugins/AutoDaily/src/i18n.cpp
        MANIFEST plugins/AutoDaily/manifest.json
        PACKAGE_NAME AutoDaily
        OUTPUT_DIRECTORY "${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/builtin-plugins/AutoDaily")
    anomaly_add_plugin(anomaly_builtin_scene_loader
        SOURCES plugins/SceneLoader/plugin.cpp
        MANIFEST plugins/SceneLoader/manifest.json
        PACKAGE_NAME SceneLoader
        OUTPUT_DIRECTORY "${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/builtin-plugins/SceneLoader")
    if(ANOMALY_BUILD_TEST_FIXTURES)
        add_executable(anomaly_scene_loader_fixture plugins/SceneLoader/tests.cpp)
        target_compile_features(anomaly_scene_loader_fixture PRIVATE cxx_std_20)
        target_compile_options(anomaly_scene_loader_fixture PRIVATE /W4 /permissive- /EHsc /utf-8)
        target_compile_definitions(anomaly_scene_loader_fixture PRIVATE
            SCENE_LOADER_ZH_CN_CATALOG="${CMAKE_SOURCE_DIR}/plugins/SceneLoader/locales/zh-CN.json")
    endif()

    # DamageDashboard 已归档：源码保留在 plugins/DamageDashboard（含 ARCHIVED.md），
    # 不再注册 target，因此不参与构建、打包与安装。

    # 战斗统计：插件只采集，呈现交给随包分发的独立 Overlay 进程（NteCombatTracker.exe）。
    # 采集引擎刻意不依赖 SDK，便于在没有插件 ABI 的情况下做单元验证。
    set(ANOMALY_NTE_COMBAT_DIR "plugins/NteCombatTracker")
    # 插件版本号只来自 manifest 的 version；生成的头文件让插件与 Overlay 共用同一份字符串。
    file(READ "${CMAKE_SOURCE_DIR}/${ANOMALY_NTE_COMBAT_DIR}/manifest.json"
        ANOMALY_NTE_COMBAT_MANIFEST_JSON)
    string(JSON ANOMALY_NTE_COMBAT_PLUGIN_VERSION GET
        "${ANOMALY_NTE_COMBAT_MANIFEST_JSON}" version)
    configure_file(
        "${CMAKE_SOURCE_DIR}/${ANOMALY_NTE_COMBAT_DIR}/cmake/plugin_version.hpp.in"
        "${CMAKE_CURRENT_BINARY_DIR}/generated/nte_combat_tracker/plugin_version.hpp"
        @ONLY)
    add_library(anomaly_nte_combat_engine STATIC
        ${ANOMALY_NTE_COMBAT_DIR}/src/account_identity.cpp
        ${ANOMALY_NTE_COMBAT_DIR}/src/attribute_color_map.cpp
        ${ANOMALY_NTE_COMBAT_DIR}/src/combat_cursor.cpp
        ${ANOMALY_NTE_COMBAT_DIR}/src/combat_stats_engine.cpp
        ${ANOMALY_NTE_COMBAT_DIR}/src/damage_log.cpp
        ${ANOMALY_NTE_COMBAT_DIR}/src/developer_diagnostics.cpp
        ${ANOMALY_NTE_COMBAT_DIR}/src/event_damage_source_resolver.cpp
        ${ANOMALY_NTE_COMBAT_DIR}/src/log_worker.cpp)
    target_include_directories(anomaly_nte_combat_engine PUBLIC
        "${CMAKE_SOURCE_DIR}/${ANOMALY_NTE_COMBAT_DIR}/src"
        "${CMAKE_CURRENT_BINARY_DIR}/generated/nte_combat_tracker")
    target_compile_definitions(anomaly_nte_combat_engine PRIVATE
        UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX)
    target_compile_options(anomaly_nte_combat_engine PRIVATE /W4 /permissive- /EHsc /utf-8)
    target_link_libraries(anomaly_nte_combat_engine PUBLIC
        bcrypt shell32 ole32 nlohmann_json::nlohmann_json)

    add_library(anomaly_nte_combat_protocol STATIC
        ${ANOMALY_NTE_COMBAT_DIR}/src/overlay_protocol.cpp)
    target_include_directories(anomaly_nte_combat_protocol PUBLIC
        "${CMAKE_SOURCE_DIR}/${ANOMALY_NTE_COMBAT_DIR}/src")
    target_compile_options(anomaly_nte_combat_protocol PRIVATE /W4 /permissive- /EHsc /utf-8)
    target_link_libraries(anomaly_nte_combat_protocol PUBLIC
        anomaly_nte_combat_engine nlohmann_json::nlohmann_json)

    add_library(anomaly_nte_combat_model STATIC
        ${ANOMALY_NTE_COMBAT_DIR}/src/app_settings.cpp
        ${ANOMALY_NTE_COMBAT_DIR}/src/combat_export.cpp
        ${ANOMALY_NTE_COMBAT_DIR}/src/history_reader.cpp
        ${ANOMALY_NTE_COMBAT_DIR}/src/overlay_model.cpp
        ${ANOMALY_NTE_COMBAT_DIR}/src/overlay_publish_policy.cpp
        ${ANOMALY_NTE_COMBAT_DIR}/src/overlay_text_catalog.cpp)
    target_include_directories(anomaly_nte_combat_model PUBLIC
        "${CMAKE_SOURCE_DIR}/${ANOMALY_NTE_COMBAT_DIR}/src")
    target_compile_options(anomaly_nte_combat_model PRIVATE /W4 /permissive- /EHsc /utf-8)
    target_link_libraries(anomaly_nte_combat_model PUBLIC anomaly_nte_combat_protocol)

    add_library(anomaly_nte_combat_native STATIC
        ${ANOMALY_NTE_COMBAT_DIR}/src/native_layout.cpp)
    target_include_directories(anomaly_nte_combat_native PUBLIC
        "${CMAKE_SOURCE_DIR}/${ANOMALY_NTE_COMBAT_DIR}/src")
    target_compile_definitions(anomaly_nte_combat_native PRIVATE
        UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX)
    target_compile_options(anomaly_nte_combat_native PRIVATE /W4 /permissive- /EHsc /utf-8)
    target_link_libraries(anomaly_nte_combat_native PUBLIC
        anomaly_nte_combat_engine Anomaly::sdk)

    # Overlay 是独立 GUI 进程：Direct2D/DirectWrite/WIC 自绘，不受宿主 ImGui 能力限制。
    # 文案目录来自 anomaly_nte_combat_model，Overlay 与离线夹具共用同一份实现。
    add_executable(anomaly_nte_combat_overlay WIN32
        ${ANOMALY_NTE_COMBAT_DIR}/src/overlay_app.cpp)
    target_compile_definitions(anomaly_nte_combat_overlay PRIVATE
        UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX)
    target_compile_options(anomaly_nte_combat_overlay PRIVATE /W4 /permissive- /EHsc /utf-8)
    target_link_libraries(anomaly_nte_combat_overlay PRIVATE
        anomaly_nte_combat_model d2d1 dwrite windowscodecs winhttp shell32 ole32 user32 gdi32)
    set_target_properties(anomaly_nte_combat_overlay PROPERTIES
        OUTPUT_NAME "NteCombatTracker"
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/builtin-plugins/NteCombatTracker")

    anomaly_add_plugin(anomaly_builtin_nte_combat_tracker
        SOURCES ${ANOMALY_NTE_COMBAT_DIR}/src/plugin.cpp
            ${CMAKE_SOURCE_DIR}/${ANOMALY_NTE_COMBAT_DIR}/src/character_attribute_source.cpp
        MANIFEST ${ANOMALY_NTE_COMBAT_DIR}/manifest.json
        PACKAGE_NAME NteCombatTracker
        BUNDLED_TARGETS anomaly_nte_combat_overlay
        OUTPUT_DIRECTORY "${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/builtin-plugins/NteCombatTracker")
    target_link_libraries(anomaly_builtin_nte_combat_tracker PRIVATE
        anomaly_nte_combat_model anomaly_nte_combat_native)

    if(ANOMALY_BUILD_TEST_FIXTURES)
        # 离线夹具：采集引擎/日志仓库 与 界面模型/协议/ABI 两组各自在没有游戏进程时验证。
        set(ANOMALY_NTE_COMBAT_TEST_SOURCE_DIR
            "${CMAKE_SOURCE_DIR}/${ANOMALY_NTE_COMBAT_DIR}")
        # One fixture executable per dependency group; each test source defines its
        # own entry point through NTE_TEST_GROUP and links the group's libraries.
        function(anomaly_nte_combat_test_fixture target test_name source libraries)
            add_executable(${target}
                "${ANOMALY_NTE_COMBAT_TEST_SOURCE_DIR}/tests/${source}")
            target_include_directories(${target} PRIVATE
                "${ANOMALY_NTE_COMBAT_TEST_SOURCE_DIR}/src")
            target_compile_options(${target} PRIVATE /W4 /permissive- /EHsc /utf-8)
            target_compile_definitions(${target} PRIVATE
                UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX
                NTE_TEST_SOURCE_DIR="${ANOMALY_NTE_COMBAT_TEST_SOURCE_DIR}")
            target_link_libraries(${target} PRIVATE ${libraries})
            add_test(NAME ${test_name} COMMAND ${target})
        endfunction()

        anomaly_nte_combat_test_fixture(anomaly_nte_combat_engine_fixture
            nte_engine nte_engine_tests.cpp
            "anomaly_nte_combat_engine;Anomaly::sdk;nlohmann_json::nlohmann_json")
        anomaly_nte_combat_test_fixture(anomaly_nte_combat_surface_fixture
            nte_surface nte_surface_tests.cpp
            "anomaly_nte_combat_model;anomaly_nte_combat_native;Anomaly::sdk;nlohmann_json::nlohmann_json;anomaly_plugin_profile;ue5mem_memory")
    endif()

    anomaly_add_plugin(anomaly_builtin_nte_free_fly
        SOURCES plugins/NteFreeFly/plugin.cpp
        MANIFEST plugins/NteFreeFly/manifest.json
        PACKAGE_NAME NteFreeFly
        OUTPUT_DIRECTORY "${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/builtin-plugins/NteFreeFly")
    target_link_libraries(anomaly_builtin_nte_free_fly PRIVATE nlohmann_json::nlohmann_json user32)
    anomaly_add_plugin(anomaly_builtin_vehicle_flight
        SOURCES plugins/VehicleFlight/plugin.cpp
        MANIFEST plugins/VehicleFlight/manifest.json
        PACKAGE_NAME VehicleFlight
        OUTPUT_DIRECTORY "${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/builtin-plugins/VehicleFlight")
    target_link_libraries(anomaly_builtin_vehicle_flight PRIVATE user32)
    anomaly_add_plugin(anomaly_builtin_autofish
        SOURCES plugins/AutoFish/plugin.cpp
        MANIFEST plugins/AutoFish/manifest.json
        PACKAGE_NAME AutoFish
        OUTPUT_DIRECTORY "${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/builtin-plugins/AutoFish")
    if(ANOMALY_BUILD_TEST_FIXTURES)
        add_executable(anomaly_autofish_fixture plugins/AutoFish/tests.cpp)
        target_compile_features(anomaly_autofish_fixture PRIVATE cxx_std_20)
        target_compile_options(anomaly_autofish_fixture PRIVATE /W4 /permissive- /EHsc /utf-8)
        add_executable(anomaly_autofish_persistence_fixture plugins/AutoFish/persistence_tests.cpp)
        target_link_libraries(anomaly_autofish_persistence_fixture PRIVATE Anomaly::sdk)
        target_compile_options(anomaly_autofish_persistence_fixture PRIVATE /W4 /permissive- /EHsc /utf-8)
    endif()
    anomaly_add_plugin(anomaly_builtin_better_map
        SOURCES plugins/BetterMap/plugin.cpp
        MANIFEST plugins/BetterMap/manifest.json
        PACKAGE_NAME BetterMap
        OUTPUT_DIRECTORY "${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/builtin-plugins/BetterMap")
    target_link_libraries(anomaly_builtin_better_map PRIVATE nlohmann_json::nlohmann_json)
    target_compile_options(anomaly_builtin_better_map PRIVATE /utf-8)
    anomaly_add_plugin(anomaly_builtin_autotaxi
        SOURCES plugins/Autotaxi/plugin.cpp
        MANIFEST plugins/Autotaxi/manifest.json
        PACKAGE_NAME Autotaxi
        OUTPUT_DIRECTORY "${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/builtin-plugins/Autotaxi")
    if(ANOMALY_BUILD_TEST_FIXTURES)
        add_executable(anomaly_autotaxi_policy_fixture plugins/Autotaxi/tests.cpp)
        target_compile_features(anomaly_autotaxi_policy_fixture PRIVATE cxx_std_20)
        target_compile_options(anomaly_autotaxi_policy_fixture PRIVATE /W4 /permissive- /EHsc /utf-8)
        add_test(NAME autotaxi_order_progress_and_settlement COMMAND anomaly_autotaxi_policy_fixture)
        foreach(suite IN ITEMS runtime profile encounter)
            add_executable(anomaly_autotaxi_${suite}_fixture plugins/Autotaxi/${suite}_tests.cpp)
            target_link_libraries(anomaly_autotaxi_${suite}_fixture PRIVATE
                Anomaly::sdk anomaly_plugin_profile ue5mem_memory)
            target_include_directories(anomaly_autotaxi_${suite}_fixture PRIVATE "${CMAKE_SOURCE_DIR}/apps/test_host")
            target_compile_features(anomaly_autotaxi_${suite}_fixture PRIVATE cxx_std_20)
            target_compile_options(anomaly_autotaxi_${suite}_fixture PRIVATE /W4 /permissive- /EHsc /utf-8)
            add_test(NAME autotaxi_${suite} COMMAND anomaly_autotaxi_${suite}_fixture)
        endforeach()
        add_test(NAME autotaxi_localization
            COMMAND pwsh -NoProfile -File "${CMAKE_CURRENT_SOURCE_DIR}/tools/check_plugin_i18n.ps1" -Plugin Autotaxi)
    endif()
    anomaly_add_plugin(anomaly_builtin_autoclaw
        SOURCES plugins/AutoClaw/plugin.cpp
        MANIFEST plugins/AutoClaw/manifest.json
        PACKAGE_NAME AutoClaw
        OUTPUT_DIRECTORY "${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/builtin-plugins/AutoClaw")
    if(ANOMALY_BUILD_TEST_FIXTURES)
        foreach(suite IN ITEMS runtime profile)
            if(suite STREQUAL "runtime")
                set(autoclaw_suite_source tests.cpp)
            else()
                set(autoclaw_suite_source profile_tests.cpp)
            endif()
            add_executable(anomaly_autoclaw_${suite}_fixture plugins/AutoClaw/${autoclaw_suite_source})
            target_link_libraries(anomaly_autoclaw_${suite}_fixture PRIVATE
                Anomaly::sdk anomaly_plugin_profile ue5mem_memory)
            target_include_directories(anomaly_autoclaw_${suite}_fixture PRIVATE "${CMAKE_SOURCE_DIR}/apps/test_host")
            target_compile_features(anomaly_autoclaw_${suite}_fixture PRIVATE cxx_std_20)
            target_compile_options(anomaly_autoclaw_${suite}_fixture PRIVATE /W4 /permissive- /EHsc /utf-8)
            add_test(NAME autoclaw_${suite} COMMAND anomaly_autoclaw_${suite}_fixture)
        endforeach()
        add_test(NAME autoclaw_localization
            COMMAND pwsh -NoProfile -File "${CMAKE_CURRENT_SOURCE_DIR}/tools/check_plugin_i18n.ps1" -Plugin AutoClaw)
    endif()
    anomaly_add_plugin(anomaly_builtin_skin_changer
        SOURCES plugins/SkinChanger/plugin.cpp plugins/SkinChanger/cosmetics.cpp
            plugins/SkinChanger/awakening.cpp plugins/SkinChanger/plates.cpp
            plugins/SkinChanger/vehicle.cpp plugins/SkinChanger/hud_theme.cpp
        MANIFEST plugins/SkinChanger/manifest.json
        PACKAGE_NAME SkinChanger
        OUTPUT_DIRECTORY "${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/builtin-plugins/SkinChanger")
    if(ANOMALY_BUILD_TEST_FIXTURES)
        add_executable(anomaly_skin_changer_fixture
            plugins/SkinChanger/cosmetics_tests.cpp)
        target_compile_features(anomaly_skin_changer_fixture PRIVATE cxx_std_20)
        target_compile_options(anomaly_skin_changer_fixture PRIVATE /W4 /permissive- /EHsc /utf-8)
        add_executable(anomaly_skin_changer_awakening_fixture
            plugins/SkinChanger/awakening_tests.cpp)
        target_compile_features(anomaly_skin_changer_awakening_fixture PRIVATE cxx_std_20)
        target_compile_options(anomaly_skin_changer_awakening_fixture PRIVATE /W4 /permissive- /EHsc /utf-8)
        add_executable(anomaly_skin_changer_plate_fixture plugins/SkinChanger/plate_tests.cpp)
        target_compile_features(anomaly_skin_changer_plate_fixture PRIVATE cxx_std_20)
        target_compile_options(anomaly_skin_changer_plate_fixture PRIVATE /W4 /permissive- /EHsc /utf-8)
        add_executable(anomaly_skin_changer_plate_follow_fixture plugins/SkinChanger/plate_follow_tests.cpp)
        target_link_libraries(anomaly_skin_changer_plate_follow_fixture PRIVATE Anomaly::sdk)
        target_compile_options(anomaly_skin_changer_plate_follow_fixture PRIVATE /W4 /permissive- /EHsc /utf-8)
        add_executable(anomaly_skin_changer_vehicle_fixture plugins/SkinChanger/vehicle_tests.cpp)
        target_compile_features(anomaly_skin_changer_vehicle_fixture PRIVATE cxx_std_20)
        target_compile_options(anomaly_skin_changer_vehicle_fixture PRIVATE /W4 /permissive- /EHsc /utf-8)
        foreach(suite IN ITEMS lifecycle cosmetics_runtime vehicle_runtime)
            add_executable(anomaly_skin_changer_${suite}_fixture
                plugins/SkinChanger/${suite}_tests.cpp)
            target_link_libraries(anomaly_skin_changer_${suite}_fixture PRIVATE
                Anomaly::sdk anomaly_plugin_profile ue5mem_memory)
            target_compile_features(anomaly_skin_changer_${suite}_fixture PRIVATE cxx_std_20)
            target_compile_options(anomaly_skin_changer_${suite}_fixture PRIVATE /W4 /permissive- /EHsc /utf-8)
            add_test(NAME skin_changer_${suite}
                COMMAND anomaly_skin_changer_${suite}_fixture)
        endforeach()
        target_sources(anomaly_skin_changer_lifecycle_fixture PRIVATE plugins/SkinChanger/hud_theme.cpp)
        add_test(NAME skin_changer_cosmetics COMMAND anomaly_skin_changer_fixture)
        foreach(suite IN ITEMS awakening plate plate_follow vehicle)
            add_test(NAME skin_changer_${suite}
                COMMAND anomaly_skin_changer_${suite}_fixture)
        endforeach()
        add_test(NAME skin_changer_localization
            COMMAND pwsh -NoProfile -File "${CMAKE_CURRENT_SOURCE_DIR}/tools/check_plugin_i18n.ps1" -Plugin SkinChanger)
    endif()

    add_library(anomaly_quick_ultimate_sequence STATIC
        plugins/QuickUltimate/sequence.cpp)
    target_include_directories(anomaly_quick_ultimate_sequence PUBLIC
        plugins/QuickUltimate)
    target_compile_options(anomaly_quick_ultimate_sequence PRIVATE
        /W4 /permissive- /EHsc)
    anomaly_add_plugin(anomaly_builtin_nte_quick_ultimate
        SOURCES plugins/QuickUltimate/plugin.cpp
        MANIFEST plugins/QuickUltimate/manifest.json
        PACKAGE_NAME QuickUltimate
        OUTPUT_DIRECTORY "${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/builtin-plugins/QuickUltimate")
    target_link_libraries(anomaly_builtin_nte_quick_ultimate PRIVATE
        anomaly_quick_ultimate_sequence user32)
    if(ANOMALY_BUILD_TEST_FIXTURES)
        add_executable(anomaly_quick_ultimate_sequence_fixture
            plugins/QuickUltimate/tests/sequence_test.cpp)
        target_compile_options(anomaly_quick_ultimate_sequence_fixture PRIVATE
            /W4 /permissive- /EHsc)
        target_link_libraries(anomaly_quick_ultimate_sequence_fixture PRIVATE
            anomaly_quick_ultimate_sequence)
    endif()
    # 共享自动战斗：插件是独立 DLL、不能互相调用，所以战斗逻辑放在静态库里由两边链接
    # （同 anomaly_mmd2bip_converter 的模式：一份源码，两个使用方）。
    add_library(anomaly_plugin_combat STATIC
        plugins/common/combat/auto_combat.cpp)
    target_include_directories(anomaly_plugin_combat PUBLIC plugins/common)
    # SDK 头（anomaly/sdk/...）只随 Anomaly::sdk 的 INTERFACE 包含目录传播；静态库自己也要编。
    target_link_libraries(anomaly_plugin_combat PUBLIC Anomaly::sdk)
    target_compile_options(anomaly_plugin_combat PRIVATE /W4 /permissive- /EHsc /utf-8)
    target_compile_definitions(anomaly_plugin_combat PRIVATE
        WIN32_LEAN_AND_MEAN NOMINMAX)
    target_link_libraries(anomaly_builtin_clone_enter PRIVATE anomaly_plugin_combat)
    target_link_libraries(anomaly_builtin_combat_box PRIVATE anomaly_plugin_combat)
    target_link_libraries(anomaly_builtin_night999 PRIVATE anomaly_plugin_combat)
    if(ANOMALY_BUILD_TEST_FIXTURES)
        add_executable(anomaly_combat_auto_fixture
            plugins/common/combat/tests/auto_combat_test.cpp)
        target_compile_options(anomaly_combat_auto_fixture PRIVATE /W4 /permissive- /EHsc /utf-8)
        target_link_libraries(anomaly_combat_auto_fixture PRIVATE anomaly_plugin_combat)
    endif()
    # 空无一人／Deserted：把人群密度的环境倍率与车辆生成器的数量旋钮压下去，
    # 一键让街上既没有行人也没有车；勾选时记下当前值当初始值，取消时还原。
    anomaly_add_plugin(anomaly_builtin_deserted
        SOURCES plugins/deserted/plugin.cpp
        MANIFEST plugins/deserted/manifest.json
        PACKAGE_NAME Deserted
        OUTPUT_DIRECTORY "${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/builtin-plugins/Deserted")
    # UI 按钮调试面板：anomaly.nte.ui-buttons 服务的消费者，功能全部在 Host。
    anomaly_add_plugin(anomaly_builtin_ui_buttons
        SOURCES plugins/UiButtons/plugin.cpp
        MANIFEST plugins/UiButtons/manifest.json
        PACKAGE_NAME UiButtons
        OUTPUT_DIRECTORY "${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/builtin-plugins/UiButtons")
    anomaly_add_plugin(anomaly_builtin_dll_loader
        SOURCES plugins/DllLoader/plugin.cpp
        MANIFEST plugins/DllLoader/manifest.json
        PACKAGE_NAME DllLoader
        OUTPUT_DIRECTORY "${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/builtin-plugins/DllLoader")
    anomaly_add_plugin(anomaly_builtin_time_accel
        SOURCES plugins/TimeAccel/plugin.cpp
        MANIFEST plugins/TimeAccel/manifest.json
        PACKAGE_NAME TimeAccel
        OUTPUT_DIRECTORY "${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/builtin-plugins/TimeAccel")
    anomaly_add_plugin(anomaly_builtin_time_of_day
        SOURCES plugins/TimeOfDay/plugin.cpp
        MANIFEST plugins/TimeOfDay/manifest.json
        PACKAGE_NAME TimeOfDay
        OUTPUT_DIRECTORY "${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/builtin-plugins/TimeOfDay")
    # 插件源码把中文直接写在字符串字面量里（非 locale），MSVC 需按 UTF-8 读源码并编码窄字符串。
    target_compile_options(anomaly_builtin_time_accel PRIVATE /utf-8)
    target_link_libraries(anomaly_builtin_fake_uid PRIVATE nlohmann_json::nlohmann_json)
    target_link_libraries(anomaly_builtin_camera_tools PRIVATE nlohmann_json::nlohmann_json)
    target_link_libraries(anomaly_builtin_better_pose PRIVATE nlohmann_json::nlohmann_json)
    target_link_libraries(anomaly_builtin_dll_loader PRIVATE nlohmann_json::nlohmann_json)
    anomaly_add_plugin(anomaly_builtin_hifi_vehicle_music
        SOURCES plugins/HiFiVehicleMusic/plugin.cpp plugins/HiFiVehicleMusic/audio_engine.cpp
            plugins/HiFiVehicleMusic/ape_decoder.cpp plugins/HiFiVehicleMusic/dsd_reader.cpp
            plugins/HiFiVehicleMusic/dsd_asio_output.cpp plugins/HiFiVehicleMusic/dsd_pcm_decoder.cpp
        MANIFEST plugins/HiFiVehicleMusic/manifest.json
        PACKAGE_NAME HiFiVehicleMusic
        OUTPUT_DIRECTORY "${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/builtin-plugins/HiFiVehicleMusic")
    anomaly_add_plugin(anomaly_builtin_better_tv
        SOURCES plugins/BetterTV/plugin.cpp plugins/BetterTV/audio_output.cpp
            plugins/BetterTV/bilibili_source.cpp plugins/BetterTV/media_prepare.cpp
            plugins/BetterTV/bilibili_api.cpp plugins/BetterTV/media_download.cpp
            plugins/BetterTV/media_validate.cpp plugins/BetterTV/http_client.cpp
            plugins/BetterTV/file_picker.cpp
        MANIFEST plugins/BetterTV/manifest.json
        PACKAGE_NAME BetterTV
        OUTPUT_DIRECTORY "${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/builtin-plugins/BetterTV")
    target_link_libraries(anomaly_builtin_better_tv PRIVATE
        nlohmann_json::nlohmann_json mfplay mfreadwrite mfplat mfuuid propsys ole32 xaudio2
        winhttp shell32 bcrypt)
    anomaly_add_plugin(anomaly_builtin_model_scale
        SOURCES plugins/ModelScale/plugin.cpp
        MANIFEST plugins/ModelScale/manifest.json
        PACKAGE_NAME ModelScale
        OUTPUT_DIRECTORY "${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/builtin-plugins/ModelScale")
    anomaly_add_plugin(anomaly_builtin_status_bar
        SOURCES plugins/StatusBar/plugin.cpp
        MANIFEST plugins/StatusBar/manifest.json
        PACKAGE_NAME StatusBar
        OUTPUT_DIRECTORY "${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/builtin-plugins/StatusBar")
    target_compile_options(anomaly_builtin_status_bar PRIVATE /utf-8)
    target_link_libraries(anomaly_builtin_status_bar PRIVATE pdh)
    if(ANOMALY_BUILD_TEST_FIXTURES)
        add_executable(anomaly_status_bar_fixture plugins/StatusBar/tests.cpp)
        target_link_libraries(anomaly_status_bar_fixture PRIVATE Anomaly::sdk pdh)
        target_compile_definitions(anomaly_status_bar_fixture PRIVATE
            UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX)
        target_compile_options(anomaly_status_bar_fixture PRIVATE /utf-8 /W4 /EHsc)
        add_test(NAME status_bar_window_overlay_and_localization
            COMMAND anomaly_status_bar_fixture)
        add_test(NAME status_bar_localization_catalog
            COMMAND pwsh -NoProfile -File
                "${CMAKE_CURRENT_SOURCE_DIR}/tools/check_plugin_i18n.ps1" -Plugin StatusBar)
        add_executable(anomaly_ui_overlay_fixture
            apps/test_host/ui_overlay_fixture.cpp)
        target_include_directories(anomaly_ui_overlay_fixture PRIVATE include)
        target_compile_definitions(anomaly_ui_overlay_fixture PRIVATE
            UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX)
        target_compile_options(anomaly_ui_overlay_fixture PRIVATE /utf-8 /W4 /permissive- /EHsc)
        target_link_libraries(anomaly_ui_overlay_fixture PRIVATE
            anomaly_plugin_manager)
        add_dependencies(anomaly_ui_overlay_fixture anomaly_builtin_status_bar)
        add_test(NAME status_bar_real_host_overlay
            COMMAND anomaly_ui_overlay_fixture "$<TARGET_FILE_DIR:anomaly_builtin_status_bar>")
    endif()
    # 奶龙换装：插件用 UE ProceduralMeshComponent 生成原生角色模型，源蒙皮与骨架绑定
    # 放在插件自己的 assets/mesh 下，由 anomaly_add_plugin 照常同步进包目录并随包安装。
    # 源码含中文 UI 文本与诊断，需要 /utf-8。
    anomaly_add_plugin(anomaly_builtin_nailong
        SOURCES plugins/Nailong/plugin.cpp
        MANIFEST plugins/Nailong/manifest.json
        PACKAGE_NAME Nailong
        OUTPUT_DIRECTORY "${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/builtin-plugins/Nailong")
    if(ANOMALY_BUILD_TEST_FIXTURES)
        # 离线夹具：只解析随包模型与骨架绑定，确认顶点、权重和骨数自洽，不需要游戏。
        add_executable(anomaly_nailong_model_fixture
            plugins/Nailong/tests/model_contract.cpp)
        target_compile_features(anomaly_nailong_model_fixture PRIVATE cxx_std_20)
        target_compile_options(anomaly_nailong_model_fixture PRIVATE /W4 /permissive- /EHsc /utf-8)
        add_test(NAME nailong_model_contract COMMAND anomaly_nailong_model_fixture
            "${CMAKE_CURRENT_SOURCE_DIR}/plugins/Nailong/assets/mesh/lod0_skinned.nlm")
    endif()
    anomaly_add_plugin(anomaly_builtin_equipment_manager
        SOURCES
            plugins/EquipmentManager/plugin.cpp
            plugins/EquipmentManager/operations.cpp
            plugins/EquipmentManager/game_bridge.cpp
            plugins/EquipmentManager/algorithm.cpp
            plugins/EquipmentManager/algorithm_multi.cpp
            plugins/EquipmentManager/algorithm_blueprint.cpp
            plugins/EquipmentManager/algorithm_rewind.cpp
            plugins/EquipmentManager/workspace_store.cpp
            plugins/EquipmentManager/account_archive.cpp
            plugins/EquipmentManager/avatar_images.cpp
            plugins/EquipmentManager/character_math.cpp
            plugins/EquipmentManager/progression_math.cpp
            plugins/EquipmentManager/warehouse_rules.cpp
            plugins/EquipmentManager/reference_stamina_model.cpp
            plugins/EquipmentManager/recommended_weights.cpp
        MANIFEST plugins/EquipmentManager/manifest.json
        PACKAGE_NAME EquipmentManager
        OUTPUT_DIRECTORY "${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/builtin-plugins/EquipmentManager")
    target_link_libraries(anomaly_builtin_equipment_manager PRIVATE nlohmann_json::nlohmann_json anomaly_miniz winsqlite3 bcrypt winhttp)
    target_compile_options(anomaly_builtin_equipment_manager PRIVATE /utf-8)

    anomaly_add_plugin(anomaly_builtin_character_studio
        SOURCES plugins/CharacterStudio/plugin.cpp
        MANIFEST plugins/CharacterStudio/manifest.json
        PACKAGE_NAME CharacterStudio
        OUTPUT_DIRECTORY "${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/builtin-plugins/CharacterStudio")
    target_compile_options(anomaly_builtin_character_studio PRIVATE /utf-8)
    target_compile_definitions(anomaly_builtin_character_studio PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)
    anomaly_add_plugin(anomaly_builtin_npc_summon
        SOURCES plugins/NpcSummon/plugin.cpp
        MANIFEST plugins/NpcSummon/manifest.json
        PACKAGE_NAME NpcSummon
        OUTPUT_DIRECTORY "${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/builtin-plugins/NpcSummon")
    target_link_libraries(anomaly_builtin_hifi_vehicle_music PRIVATE
        nlohmann_json::nlohmann_json anomaly_miniaudio anomaly_rtaudio_asio anomaly_monkeys_audio anomaly_dsd2pcm
        ole32 shell32 uuid avrt winmm winhttp)
    # Only the APE wrapper sees the Monkey's Audio headers and their defines.
    set_source_files_properties(plugins/HiFiVehicleMusic/ape_decoder.cpp PROPERTIES
        INCLUDE_DIRECTORIES "${ANOMALY_MONKEYS_AUDIO_INCLUDE_DIRS}"
        COMPILE_DEFINITIONS "PLATFORM_WINDOWS;UNICODE;_UNICODE")

    # Jelly uses the shared Profile packaging. The mapped plugin exports the C++ bridge.
    # _CxxThrowException 的 C++ 镜像导出异常桥，且不允许 loader 管理的静态 TLS：桥源码
    # 与 /Zc:threadSafeInit- 让同一个包在旧宿主上也能加载；新版 SDK 自带这两样
    # （ANOMALY_CXX_THROW_BRIDGE）时桥源码不再重复编译。
    anomaly_add_plugin(anomaly_builtin_jelly
        SOURCES
            plugins/Jelly/plugin.cpp
            plugins/Jelly/src/jelly_layout.cpp
            plugins/Jelly/src/jelly_selection.cpp
            plugins/Jelly/src/jelly_model.cpp
        MANIFEST plugins/Jelly/manifest.json
        PACKAGE_NAME Jelly
        OUTPUT_DIRECTORY "${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/builtin-plugins/Jelly")
    target_include_directories(anomaly_builtin_jelly PRIVATE plugins/Jelly/src "${PROJECT_SOURCE_DIR}/include")
    target_compile_definitions(anomaly_builtin_jelly PRIVATE
        UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX)
    target_compile_options(anomaly_builtin_jelly PRIVATE /utf-8 /Zc:threadSafeInit-)
    if(NOT ANOMALY_CXX_THROW_BRIDGE)
        target_sources(anomaly_builtin_jelly PRIVATE plugins/Jelly/src/plugin_cxx_throw_bridge.cpp)
    endif()
    if(ANOMALY_BUILD_TEST_FIXTURES)
        # 离线夹具：纯逻辑与合成 UE 镜像，不需要游戏、运行中的宿主或网络。
        add_executable(anomaly_jelly_logic_fixture
            plugins/Jelly/tests/main.cpp
            plugins/Jelly/tests/test_logic.cpp
            plugins/Jelly/tests/test_model.cpp
            plugins/Jelly/src/jelly_layout.cpp
            plugins/Jelly/src/jelly_selection.cpp
            plugins/Jelly/src/jelly_model.cpp)
        target_link_libraries(anomaly_jelly_logic_fixture PRIVATE anomaly_plugin_profile ue5mem_memory)
        target_include_directories(anomaly_jelly_logic_fixture PRIVATE plugins/Jelly/src "${PROJECT_SOURCE_DIR}/include")
        target_compile_definitions(anomaly_jelly_logic_fixture PRIVATE
            WIN32_LEAN_AND_MEAN NOMINMAX)
        target_compile_options(anomaly_jelly_logic_fixture PRIVATE /W4 /permissive- /EHsc /utf-8)
    endif()

    anomaly_add_plugin(anomaly_builtin_haunted_house
        SOURCES plugins/HauntedHouse/plugin.cpp
        MANIFEST plugins/HauntedHouse/manifest.json
        PACKAGE_NAME HauntedHouse
        OUTPUT_DIRECTORY "${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/builtin-plugins/HauntedHouse")
    target_link_libraries(anomaly_builtin_haunted_house PRIVATE nlohmann_json::nlohmann_json)

    anomaly_add_plugin(anomaly_builtin_volleyball_win
        SOURCES plugins/VolleyballWin/plugin.cpp
        MANIFEST plugins/VolleyballWin/manifest.json
        PACKAGE_NAME VolleyballWin
        OUTPUT_DIRECTORY "${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/builtin-plugins/VolleyballWin")
    target_link_libraries(anomaly_builtin_volleyball_win PRIVATE nlohmann_json::nlohmann_json)

    anomaly_add_plugin(anomaly_builtin_body_module_lab
        SOURCES
            plugins/BodyModuleLab/plugin.cpp
            plugins/BodyModuleLab/src/i18n.cpp
            plugins/BodyModuleLab/src/native_panel.cpp
            plugins/BodyModuleLab/src/pose_hook.cpp
            plugins/BodyModuleLab/core/body_groups.cpp
            plugins/BodyModuleLab/core/bone_parts.cpp
            plugins/BodyModuleLab/core/camera.cpp
            plugins/BodyModuleLab/core/character_memory.cpp
            plugins/BodyModuleLab/core/character_names.cpp
            plugins/BodyModuleLab/core/hand_settings.cpp
            plugins/BodyModuleLab/core/history.cpp
            plugins/BodyModuleLab/core/looks.cpp
            plugins/BodyModuleLab/core/mirror.cpp
            plugins/BodyModuleLab/core/morph_sort.cpp
            plugins/BodyModuleLab/core/morphs.cpp
            plugins/BodyModuleLab/core/presets.cpp
            plugins/BodyModuleLab/core/proportions.cpp
            plugins/BodyModuleLab/core/registry.cpp
            plugins/BodyModuleLab/core/resolver.cpp
            plugins/BodyModuleLab/core/rig_names.cpp
            plugins/BodyModuleLab/core/sculpt.cpp
            plugins/BodyModuleLab/core/share_code.cpp
            plugins/BodyModuleLab/core/symmetry.cpp
        MANIFEST plugins/BodyModuleLab/manifest.json
        PACKAGE_NAME BodyModuleLab
        OUTPUT_DIRECTORY "${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/builtin-plugins/BodyModuleLab")
    target_include_directories(anomaly_builtin_body_module_lab PRIVATE
        plugins/BodyModuleLab
        plugins/BodyModuleLab/src)
    target_link_libraries(anomaly_builtin_body_module_lab PRIVATE user32 shell32)
    if(MSVC)
        target_compile_options(anomaly_builtin_body_module_lab PRIVATE /wd4100 /wd4244 /wd4267)
    endif()

    # Test packages exist only when ANOMALY_BUILD_TEST_PLUGINS is on, so every list that
    # reaches their targets is built from the targets that actually exist.
    set(ANOMALY_BUILTIN_PLUGIN_TARGETS
        anomaly_builtin_equipment_manager
        anomaly_builtin_mod_manager
        anomaly_builtin_nte_position anomaly_builtin_nte_teleport anomaly_builtin_nte_vehicle
        anomaly_builtin_entity_esp anomaly_builtin_pink_paw_heist_esp
        anomaly_builtin_fake_uid anomaly_builtin_camera_tools anomaly_builtin_teleport_camera
        anomaly_builtin_camera_blur_fix anomaly_builtin_better_pose anomaly_builtin_fps_unlocker
        anomaly_builtin_light_distance
        anomaly_builtin_remote_shop
        anomaly_builtin_haunted_house anomaly_builtin_volleyball_win
        anomaly_builtin_wallet_collector anomaly_builtin_box_auto anomaly_builtin_combat_box
        anomaly_builtin_clone_enter anomaly_builtin_auto_daily anomaly_builtin_creative_mode anomaly_builtin_camera_director
        anomaly_builtin_better_photography anomaly_builtin_scene_loader
        anomaly_builtin_auto_drive
        anomaly_builtin_nte_quick_ultimate
        anomaly_builtin_nte_free_fly anomaly_builtin_vehicle_flight
        anomaly_builtin_skin_changer anomaly_builtin_ui_buttons
        anomaly_builtin_dll_loader anomaly_builtin_hifi_vehicle_music
        anomaly_builtin_model_scale anomaly_builtin_status_bar anomaly_builtin_autofish anomaly_builtin_autotaxi
        anomaly_builtin_autoclaw anomaly_builtin_character_studio anomaly_builtin_better_map
        anomaly_builtin_deserted anomaly_builtin_jelly anomaly_builtin_night999
        anomaly_builtin_npc_summon anomaly_builtin_training_dummy
        anomaly_builtin_summon_lab anomaly_builtin_health_display anomaly_builtin_memory_dump anomaly_builtin_nailong
        anomaly_builtin_better_tv anomaly_builtin_nte_combat_tracker anomaly_builtin_godmode anomaly_builtin_time_of_day
        anomaly_builtin_infinite_stamina anomaly_builtin_object_inspector anomaly_builtin_time_accel
        anomaly_builtin_body_module_lab)

    if(ANOMALY_BUILD_TEST_PLUGINS)
        list(APPEND ANOMALY_BUILTIN_PLUGIN_TARGETS
            anomaly_builtin_nte_movement_hold
            anomaly_builtin_nte_navigation anomaly_builtin_nte_pickup_demo
            anomaly_builtin_teleport_landmarks_probe
            anomaly_builtin_map_spawn_exporter
            anomaly_builtin_mod_name_export)
        target_link_libraries(anomaly_builtin_mod_name_export PRIVATE nlohmann_json::nlohmann_json)
        target_compile_options(anomaly_builtin_mod_name_export PRIVATE /utf-8)
    endif()
    foreach(builtin_target IN LISTS ANOMALY_BUILTIN_PLUGIN_TARGETS)
        target_include_directories(${builtin_target} PRIVATE "${CMAKE_SOURCE_DIR}")
        target_compile_definitions(${builtin_target} PRIVATE
            UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX)
        if(MSVC)
            target_compile_options(${builtin_target} PRIVATE /utf-8)
        endif()
    endforeach()
    if(MSVC AND ANOMALY_ENABLE_PLUGIN_PCH)
        # Shared precompiled headers for in-tree builtin plugins (omitting <windows.h>
        # so plugins that include <winsock2.h> first never hit header ordering conflicts).
        set(ANOMALY_PLUGIN_PCH_STUB "${GENERATED_DIR}/anomaly_plugin_pch_stub.cpp")
        if(NOT EXISTS "${ANOMALY_PLUGIN_PCH_STUB}")
            file(WRITE "${ANOMALY_PLUGIN_PCH_STUB}" "namespace { int anomaly_pch_stub = 0; }\n")
        endif()
        add_library(anomaly_pch_plugin_std STATIC "${ANOMALY_PLUGIN_PCH_STUB}")
        target_link_libraries(anomaly_pch_plugin_std PRIVATE Anomaly::sdk)
        target_include_directories(anomaly_pch_plugin_std PRIVATE "${CMAKE_SOURCE_DIR}")
        target_compile_definitions(anomaly_pch_plugin_std PRIVATE
            UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX)
        target_compile_options(anomaly_pch_plugin_std PRIVATE /W4 /permissive- /EHsc /utf-8)
        target_precompile_headers(anomaly_pch_plugin_std PRIVATE
            $<$<COMPILE_LANGUAGE:CXX>:<algorithm>>
            $<$<COMPILE_LANGUAGE:CXX>:<array>>
            $<$<COMPILE_LANGUAGE:CXX>:<atomic>>
            $<$<COMPILE_LANGUAGE:CXX>:<chrono>>
            $<$<COMPILE_LANGUAGE:CXX>:<cstdint>>
            $<$<COMPILE_LANGUAGE:CXX>:<cstring>>
            $<$<COMPILE_LANGUAGE:CXX>:<filesystem>>
            $<$<COMPILE_LANGUAGE:CXX>:<map>>
            $<$<COMPILE_LANGUAGE:CXX>:<memory>>
            $<$<COMPILE_LANGUAGE:CXX>:<mutex>>
            $<$<COMPILE_LANGUAGE:CXX>:<optional>>
            $<$<COMPILE_LANGUAGE:CXX>:<set>>
            $<$<COMPILE_LANGUAGE:CXX>:<string>>
            $<$<COMPILE_LANGUAGE:CXX>:<string_view>>
            $<$<COMPILE_LANGUAGE:CXX>:<unordered_map>>
            $<$<COMPILE_LANGUAGE:CXX>:<unordered_set>>
            $<$<COMPILE_LANGUAGE:CXX>:<vector>>
            $<$<COMPILE_LANGUAGE:CXX>:<anomaly/sdk/cpp.hpp>>
            $<$<COMPILE_LANGUAGE:CXX>:<anomaly/sdk/localization.hpp>>
            $<$<COMPILE_LANGUAGE:CXX>:<anomaly/sdk/profile.hpp>>)

        add_library(anomaly_pch_plugin_json STATIC "${ANOMALY_PLUGIN_PCH_STUB}")
        target_link_libraries(anomaly_pch_plugin_json PRIVATE Anomaly::sdk nlohmann_json::nlohmann_json)
        target_include_directories(anomaly_pch_plugin_json PRIVATE "${CMAKE_SOURCE_DIR}")
        target_compile_definitions(anomaly_pch_plugin_json PRIVATE
            UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX)
        target_compile_options(anomaly_pch_plugin_json PRIVATE /W4 /permissive- /EHsc /utf-8)
        target_precompile_headers(anomaly_pch_plugin_json PRIVATE
            $<$<COMPILE_LANGUAGE:CXX>:<algorithm>>
            $<$<COMPILE_LANGUAGE:CXX>:<array>>
            $<$<COMPILE_LANGUAGE:CXX>:<atomic>>
            $<$<COMPILE_LANGUAGE:CXX>:<chrono>>
            $<$<COMPILE_LANGUAGE:CXX>:<cstdint>>
            $<$<COMPILE_LANGUAGE:CXX>:<cstring>>
            $<$<COMPILE_LANGUAGE:CXX>:<filesystem>>
            $<$<COMPILE_LANGUAGE:CXX>:<map>>
            $<$<COMPILE_LANGUAGE:CXX>:<memory>>
            $<$<COMPILE_LANGUAGE:CXX>:<mutex>>
            $<$<COMPILE_LANGUAGE:CXX>:<optional>>
            $<$<COMPILE_LANGUAGE:CXX>:<set>>
            $<$<COMPILE_LANGUAGE:CXX>:<string>>
            $<$<COMPILE_LANGUAGE:CXX>:<string_view>>
            $<$<COMPILE_LANGUAGE:CXX>:<unordered_map>>
            $<$<COMPILE_LANGUAGE:CXX>:<unordered_set>>
            $<$<COMPILE_LANGUAGE:CXX>:<vector>>
            $<$<COMPILE_LANGUAGE:CXX>:<anomaly/sdk/cpp.hpp>>
            $<$<COMPILE_LANGUAGE:CXX>:<anomaly/sdk/localization.hpp>>
            $<$<COMPILE_LANGUAGE:CXX>:<anomaly/sdk/profile.hpp>>
            $<$<COMPILE_LANGUAGE:CXX>:<nlohmann/json.hpp>>)

        foreach(builtin_target IN LISTS ANOMALY_BUILTIN_PLUGIN_TARGETS)
            # Skip multi-TU plugins with custom compile options from shared single-TU PCH.
            if(builtin_target STREQUAL "anomaly_builtin_jelly" OR builtin_target STREQUAL "anomaly_builtin_body_module_lab")
                continue()
            endif()
            get_target_property(builtin_links ${builtin_target} LINK_LIBRARIES)
            if(builtin_links MATCHES "nlohmann_json")
                target_precompile_headers(${builtin_target} REUSE_FROM anomaly_pch_plugin_json)
            else()
                target_precompile_headers(${builtin_target} REUSE_FROM anomaly_pch_plugin_std)
            endif()
        endforeach()
    endif()
    add_dependencies(anomaly_test_host ${ANOMALY_BUILTIN_PLUGIN_TARGETS})
endif()

if(TARGET anomaly-platform-preview)
    # Use the package metadata owned by the installation rules. NO_RELEASE examples
    # and TestPlugins do not belong to the GameRuntime preview.
    get_property(preview_candidates GLOBAL PROPERTY ANOMALY_RELEASE_PLUGIN_TARGETS)
    set(ANOMALY_PREVIEW_PACKAGE_NAMES)
    set(ANOMALY_PREVIEW_PACKAGE_COMMANDS "")
    set(preview_plugin_targets)
    foreach(preview_plugin IN LISTS preview_candidates)
        get_target_property(preview_component ${preview_plugin} ANOMALY_PACKAGE_INSTALL_COMPONENT)
        if(NOT preview_component STREQUAL "GameRuntime")
            continue()
        endif()
        list(APPEND preview_plugin_targets ${preview_plugin})
        get_target_property(preview_name ${preview_plugin} ANOMALY_PACKAGE_NAME)
        get_target_property(preview_manifest ${preview_plugin} ANOMALY_PACKAGE_MANIFEST)
        get_target_property(preview_resources ${preview_plugin} ANOMALY_PACKAGE_RESOURCE_DIRECTORIES)
        get_target_property(preview_bundled_targets ${preview_plugin} ANOMALY_PACKAGE_BUNDLED_TARGETS)
        get_filename_component(preview_source "${preview_manifest}" DIRECTORY)
        list(APPEND ANOMALY_PREVIEW_PACKAGE_NAMES "${preview_name}")
        string(APPEND ANOMALY_PREVIEW_PACKAGE_COMMANDS
            "file(COPY_FILE [==[$<TARGET_FILE:${preview_plugin}>]==] \"\${preview_plugins}/${preview_name}/plugin.dll\" ONLY_IF_DIFFERENT)\n"
            "file(COPY_FILE [==[${preview_manifest}]==] \"\${preview_plugins}/${preview_name}/manifest.json\" ONLY_IF_DIFFERENT)\n")
        foreach(preview_resource IN LISTS preview_resources)
            string(APPEND ANOMALY_PREVIEW_PACKAGE_COMMANDS
                "file(COPY [==[${preview_source}/${preview_resource}]==] DESTINATION \"\${preview_plugins}/${preview_name}\")\n")
        endforeach()
        foreach(preview_bundled_target IN LISTS preview_bundled_targets)
            string(APPEND ANOMALY_PREVIEW_PACKAGE_COMMANDS
                "file(COPY_FILE [==[$<TARGET_FILE:${preview_bundled_target}>]==] \"\${preview_plugins}/${preview_name}/$<TARGET_FILE_NAME:${preview_bundled_target}>\" ONLY_IF_DIFFERENT)\n")
        endforeach()
    endforeach()
    configure_file(cmake/stage_platform_preview.cmake.in
        "${GENERATED_DIR}/stage_platform_preview.cmake.in" @ONLY)
    file(GENERATE OUTPUT "${GENERATED_DIR}/stage_platform_preview-$<CONFIG>.cmake"
        INPUT "${GENERATED_DIR}/stage_platform_preview.cmake.in")
    # A custom target also runs when only JSON/assets changed or the executable is
    # already current; POST_BUILD alone leaves those resources stale.
    add_custom_target(anomaly_stage_platform_preview
        COMMAND "${CMAKE_COMMAND}" -E make_directory
                "$<TARGET_FILE_DIR:anomaly-platform-preview>/Anomaly"
        COMMAND "${CMAKE_COMMAND}"
                "-DANOMALY_PREVIEW_ROOT=$<TARGET_FILE_DIR:anomaly-platform-preview>/Anomaly"
                -P "${GENERATED_DIR}/stage_platform_preview-$<CONFIG>.cmake"
        ${ANOMALY_PLATFORM_PREVIEW_STAGE_COMMANDS}
        DEPENDS ${preview_plugin_targets}
        VERBATIM)
    add_dependencies(anomaly-platform-preview anomaly_stage_platform_preview)
endif()

set(ANOMALY_RELEASE_PE_TARGETS
    dwmapi anomaly_core anomaly_launcher anomaly_cli)
get_property(ANOMALY_RELEASE_PLUGIN_TARGETS GLOBAL PROPERTY ANOMALY_RELEASE_PLUGIN_TARGETS)
list(REMOVE_DUPLICATES ANOMALY_RELEASE_PLUGIN_TARGETS)
foreach(runtime_plugin_target IN LISTS ANOMALY_RELEASE_PLUGIN_TARGETS)
    if(TARGET ${runtime_plugin_target})
        list(APPEND ANOMALY_RELEASE_PE_TARGETS ${runtime_plugin_target})
    endif()
endforeach()
if(MSVC AND ANOMALY_BUILD_SYMBOLS)
    # Keep the CodeView record embedded in each published PE independent of the
    # build-machine directory. The full PDB remains in the Symbols component.
    foreach(release_target IN LISTS ANOMALY_RELEASE_PE_TARGETS)
        target_link_options(${release_target} PRIVATE
            "/PDBALTPATH:$<TARGET_PDB_FILE_NAME:${release_target}>")
    endforeach()
endif()

install(TARGETS dwmapi
    RUNTIME DESTINATION . COMPONENT GameRuntime
    LIBRARY DESTINATION . COMPONENT GameRuntime)
install(TARGETS anomaly_launcher
    RUNTIME DESTINATION . COMPONENT GameRuntime)
install(TARGETS anomaly_core
    RUNTIME DESTINATION Anomaly COMPONENT GameRuntime
    LIBRARY DESTINATION Anomaly COMPONENT GameRuntime)
# Plugin packages install themselves: `anomaly_add_plugin` emits the package rules for
# `Anomaly/plugins/<PackageName>` in the GameRuntime component, or in the opt-in
# TestPlugins component for TEST_PLUGIN packages, so a registered plugin cannot be
# missing from the runtime tree.
install(FILES CONTACT config/anomaly.ini config/repository.json config/plugin-repositories.json
    DESTINATION Anomaly COMPONENT GameRuntime)
install(DIRECTORY locales/host
    DESTINATION Anomaly/locales COMPONENT GameRuntime)
install(DIRECTORY notices
    DESTINATION Anomaly COMPONENT GameRuntime)
install(FILES assets/fonts/NotoSansCJKsc-Regular.ttf
    DESTINATION Anomaly/assets/fonts COMPONENT GameRuntime)
# Theme artwork and presets ship with the package: the game runtime and the
# launcher both resolve `assets/images/...` and `config/themes/...` against the
# same `Anomaly/` root. Users replace or extend these with their own files.
install(DIRECTORY assets/images/
    DESTINATION Anomaly/assets/images COMPONENT GameRuntime)
# The category-name table the mods page shows and files category folders under. A user override
# lives in `Anomaly/config/mod-groups.json`, so extending a name never edits the package.
install(DIRECTORY assets/mod-groups/
    DESTINATION Anomaly/assets/mod-groups COMPONENT GameRuntime)
install(DIRECTORY config/themes/
    DESTINATION Anomaly/config/themes COMPONENT GameRuntime)
install(CODE [[
    file(REMOVE_RECURSE
        "$ENV{DESTDIR}${CMAKE_INSTALL_PREFIX}/Anomaly/profiles/nte")
]] COMPONENT GameRuntime)
install(DIRECTORY profiles/
    DESTINATION Anomaly/profiles COMPONENT GameRuntime)
install(TARGETS anomaly_cli
    RUNTIME DESTINATION . COMPONENT Tools)
# The layout editor is one offline HTML file: it needs no runtime, no network and
# no build step, so it ships as data next to the command line tools.
install(FILES tools/theme_layout_editor/index.html
    DESTINATION theme-editor COMPONENT Tools)
# Ship the MCP adapter as a Python project; users provide Python and dependencies.
install(FILES tools/anomaly_mcp/server.py tools/anomaly_mcp/pyproject.toml
    tools/anomaly_mcp/README.md
    DESTINATION anomaly-mcp COMPONENT Tools)
install(TARGETS anomaly_sdk EXPORT AnomalySDKTargets COMPONENT SDK)
install(TARGETS anomaly_camera_capture EXPORT AnomalySDKTargets
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR} COMPONENT SDK)
install(FILES
    include/anomaly/creative_mode_ipc.hpp
    include/anomaly/plugin_camera_capture.hpp
    include/anomaly/plugin_camera_model.hpp
    include/anomaly/plugin_capture_clock.hpp
    include/anomaly/plugin_capture_picker.hpp
    include/anomaly/plugin_ue5_reflection.hpp
    include/anomaly/plugin_world_map.hpp
    DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}/anomaly COMPONENT SDK)
install(EXPORT AnomalySDKTargets
    FILE AnomalySDKTargets.cmake
    NAMESPACE Anomaly::
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/AnomalySDK
    COMPONENT SDK)
install(DIRECTORY include/anomaly/sdk/
    DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}/anomaly/sdk COMPONENT SDK
    PATTERN "version.h" EXCLUDE)
install(FILES "${ANOMALY_GENERATED_INSTALL_INCLUDE_DIR}/anomaly/sdk/version.h"
    DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}/anomaly/sdk COMPONENT SDK)
install(FILES schemas/plugin-manifest.schema.json schemas/plugin-profile.schema.json schemas/build-profile.schema.json
    schemas/repository-config.schema.json
    schemas/repository-index.schema.json schemas/plugin-enablement.schema.json
    DESTINATION ${CMAKE_INSTALL_DATADIR}/anomaly/schemas COMPONENT SDK)
install(FILES abi/anomaly-sdk-v1-windows-x64.json
    DESTINATION ${CMAKE_INSTALL_DATADIR}/anomaly/abi COMPONENT SDK)
set(ANOMALY_SDK_EXAMPLES_DESTINATION "${CMAKE_INSTALL_DATADIR}/anomaly/examples")
install(FILES examples/CMakeLists.txt examples/README.md
    DESTINATION ${ANOMALY_SDK_EXAMPLES_DESTINATION} COMPONENT SDK)
install(FILES examples/hello_ui/plugin.c examples/hello_ui/manifest.json
    DESTINATION ${ANOMALY_SDK_EXAMPLES_DESTINATION}/hello_ui COMPONENT SDK)
install(DIRECTORY examples/hello_ui/locales
    DESTINATION ${ANOMALY_SDK_EXAMPLES_DESTINATION}/hello_ui COMPONENT SDK)
install(FILES examples/tick_counter/plugin.cpp examples/tick_counter/manifest.json
    DESTINATION ${ANOMALY_SDK_EXAMPLES_DESTINATION}/tick_counter COMPONENT SDK)
install(FILES examples/reliable_config/plugin.cpp examples/reliable_config/manifest.json
    DESTINATION ${ANOMALY_SDK_EXAMPLES_DESTINATION}/reliable_config COMPONENT SDK)
install(FILES examples/nte_inspector/plugin.cpp examples/nte_inspector/manifest.json
    DESTINATION ${ANOMALY_SDK_EXAMPLES_DESTINATION}/nte_inspector COMPONENT SDK)
install(FILES examples/nte_combat_demo/plugin.cpp examples/nte_combat_demo/manifest.json
    DESTINATION ${ANOMALY_SDK_EXAMPLES_DESTINATION}/nte_combat_demo COMPONENT SDK)
configure_package_config_file(
    cmake/sdk/AnomalySDKConfig.cmake.in
    "${CMAKE_CURRENT_BINARY_DIR}/AnomalySDKConfig.cmake"
    INSTALL_DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/AnomalySDK)
write_basic_package_version_file(
    "${CMAKE_CURRENT_BINARY_DIR}/AnomalySDKConfigVersion.cmake"
    VERSION ${PROJECT_VERSION}
    COMPATIBILITY SameMajorVersion)
install(FILES
    "${CMAKE_CURRENT_BINARY_DIR}/AnomalySDKConfig.cmake"
    "${CMAKE_CURRENT_BINARY_DIR}/AnomalySDKConfigVersion.cmake"
    cmake/sdk/AnomalyPlugin.cmake
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/AnomalySDK COMPONENT SDK)
set(ANOMALY_THIRD_PARTY_LICENSE_FILES
    third_party/licenses/imgui-LICENSE.txt
    third_party/licenses/minhook-LICENSE.txt
    third_party/licenses/nlohmann-json-LICENSE.txt
    third_party/licenses/json-schema-validator-LICENSE.txt
    third_party/licenses/noto-sans-cjk-LICENSE.txt
    third_party/licenses/miniaudio-LICENSE.txt
    third_party/licenses/rtaudio-LICENSE.txt
    third_party/licenses/monkeys-audio-LICENSE.txt
    third_party/licenses/dsd2pcm-LICENSE.txt
    third_party/licenses/libarchive-LICENSE.txt
    third_party/licenses/liblzma-LICENSE.txt
    third_party/licenses/zlib-LICENSE.txt)
set(ANOMALY_RELEASE_COMPONENTS GameRuntime SDK Tools)
if(ANOMALY_BUILD_SYMBOLS)
    list(APPEND ANOMALY_RELEASE_COMPONENTS Symbols)
endif()
foreach(anomaly_release_component IN LISTS ANOMALY_RELEASE_COMPONENTS)
    install(FILES LICENSE NOTICE
        DESTINATION . COMPONENT ${anomaly_release_component})
    install(FILES ${ANOMALY_THIRD_PARTY_LICENSE_FILES}
        DESTINATION third_party/licenses COMPONENT ${anomaly_release_component})
endforeach()
if(ANOMALY_BUILD_SYMBOLS)
    foreach(symbol_target IN LISTS ANOMALY_RELEASE_PE_TARGETS)
        install(FILES "$<TARGET_PDB_FILE:${symbol_target}>"
            DESTINATION symbols COMPONENT Symbols)
    endforeach()
endif()

if(ANOMALY_BUILD_TEST_FIXTURES AND ANOMALY_BUILD_BUILTIN_PLUGINS)
    foreach(profile_fixture IN ITEMS
        anomaly_skin_changer_plate_follow_fixture
        anomaly_combat_auto_fixture
        anomaly_better_pose_visibility_fixture
        anomaly_better_pose_character_switch_fixture
        anomaly_better_pose_joint_drag_fixture
        anomaly_better_pose_limb_calibration_fixture
        anomaly_better_pose_t_pose_calibration_fixture
)
        target_link_libraries(${profile_fixture} PRIVATE anomaly_plugin_profile ue5mem_memory)
    endforeach()
endif()
