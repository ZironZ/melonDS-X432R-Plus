set (CMAKE_CXX_STANDARD 17)

include(FixInterfaceIncludes)

add_library(core STATIC
    ARCodeFile.cpp
    ARDatabaseDAT.cpp
    AREngine.cpp
    ARM.cpp
    ARM_InstrTable.h
    ARMInterpreter.cpp
    ARMInterpreter_ALU.cpp
    ARMInterpreter_Branch.cpp
    ARMInterpreter_LoadStore.cpp
    CP15.cpp
    CRC32.cpp
    DMA.cpp
    DMA_Timings.h
    DMA_Timings.cpp
    DSi.cpp
    DSi_AES.cpp
    DSi_Camera.cpp
    DSi_DSP.cpp
    DSi_I2C.cpp
    DSi_I2S.cpp
    DSi_NAND.cpp
    DSi_NDMA.cpp
    DSi_NWifi.cpp
    DSi_SD.cpp
    DSi_SPI_TSC.cpp
    FATIO.cpp
    FATStorage.cpp
    FIFO.h
    GBACart.cpp
    GBACartMotionPak.cpp
    MovieDetector.cpp
    GPU.cpp
    GPU_Soft.cpp
    NativeCapturePresentation.cpp
    GPU2D.cpp
    GPU2D_Soft.cpp
    GPU3D.cpp
    GPU3D_Soft.cpp
    GPU3D_Texcache.cpp
    GPU3D_Texcache.h
    WholeSceneCapturePolicy.cpp
    WholeSceneCapturePolicy.h
    WholeSceneCompositorInput.cpp
    WholeSceneCompositorInput.h
    LCDRouteShadow.cpp
    VRAMDisplayAuthority.cpp
    WholeSceneCoordinator.cpp
    WholeSceneCoordinator.h
    WholeSceneOutputPlan.cpp
    WholeSceneNativeProductLedger.cpp
    WholeSceneOutputPlan.h
    WholeSceneOBJBandPolicy.cpp
    WholeSceneOBJBandPolicy.h
    WholeSceneScalePolicy.cpp
    WholeSceneScalePolicy.h
    Mic.cpp
    NDS.cpp
    NDSCart.cpp
    Platform.h
    ROMList.h
    ROMList.cpp
    FreeBIOS.h
    FreeBIOS.cpp
    RTC.cpp
    Savestate.cpp
    SPI.cpp
    SPI_Firmware.cpp
    SPU.cpp
    types.h
    Utils.cpp
    Utils.h
    Wifi.cpp
    WifiAP.cpp

    DSP_HLE/UcodeBase.cpp
    DSP_HLE/AACUcode.cpp
    DSP_HLE/G711Ucode.cpp
    DSP_HLE/GraphicsUcode.cpp

    WideRomMatcher.cpp
    widescreen/PokemonGen5.cpp
    widescreen/Runtime.cpp
    NDSCart/CartCommon.cpp
    NDSCart/CartRetail.cpp
    NDSCart/CartRetailNAND.cpp
    NDSCart/CartRetailIR.cpp
    NDSCart/CartRetailBT.cpp
    NDSCart/CartSD.cpp
    NDSCart/CartHomebrew.cpp
    NDSCart/CartR4.cpp

    fatfs/ff.c
    fatfs/ffsystem.c
    fatfs/ffunicode.c
    fatfs/ffconf.h

    sha1/sha1.c
    tiny-AES-c/aes.c
    ShaderCache.cpp
    xxhash/xxhash.c
    xbrz/xbrz.cpp
    xbrz/xbrz.h
    xbrz/config.h

    blip-buf/blip_buf.c)

if (ENABLE_GDBSTUB)
    message(NOTICE "Enabling GDB stub")
    target_sources(core PRIVATE
        debug/GdbStub.cpp
        debug/GdbProto.cpp
        debug/GdbCmds.cpp
    )
endif()

if (ENABLE_OGLRENDERER OR ENABLE_VULKANRENDERER)
    add_subdirectory(OpenGL_shaders)
endif()

if (ENABLE_OGLRENDERER)
    target_sources(core PRIVATE
        GPU_OpenGL.cpp
        GPU_OpenGL_Diagnostics.cpp
        GLFinalFrameCapture.cpp
        GPU_OpenGL_Widescreen.cpp
        GPU2D_OpenGL_CaptureAdapter.cpp
        GPU2D_OpenGL.cpp
        GPU2D_OpenGL_Reuse.cpp
        GPU2D_OpenGL_Diagnostics.cpp
        GPU2D_OpenGL_Reconstruction.cpp
        GPU3D_OpenGL.cpp
        GPU3D_Compute.cpp
        GPU3D_TexcacheOpenGL.cpp
        GPU3D_TexcacheOpenGL.h
        OpenGLSupport.cpp)

    target_compile_definitions(core PUBLIC OGLRENDERER_ENABLED)
endif()

if (ENABLE_VULKANRENDERER)
    if (CMAKE_SYSTEM_NAME STREQUAL "Linux")
        option(USE_SHADERC_COMBINED "Link the static shaderc compiler and SPIR-V backend" OFF)
    endif()
    if (WIN32 AND USE_VCPKG AND "vulkan" IN_LIST VCPKG_MANIFEST_FEATURES)
        # Windows resolves the system loader at runtime, including on ARM64.
        find_package(VulkanHeaders CONFIG REQUIRED)
        get_target_property(Vulkan_INCLUDE_DIRS Vulkan::Headers INTERFACE_INCLUDE_DIRECTORIES)
    else()
        find_package(Vulkan REQUIRED)
    endif()
    find_package(PkgConfig REQUIRED)
    set(shaderc_target PkgConfig::Shaderc)
    if (USE_VCPKG AND "vulkan" IN_LIST VCPKG_MANIFEST_FEATURES)
        # Get the cache version from the .pc file, but use the exported
        # target for the compiler's transitive static dependencies.
        pkg_check_modules(Shaderc REQUIRED shaderc)
        find_package(unofficial-shaderc CONFIG REQUIRED)
        set(shaderc_target unofficial::shaderc::shaderc)
    elseif (MINGW AND BUILD_STATIC)
        # MSYS2's shaderc_combined.pc omits the static compiler backends.
        # Resolve the archives for both the pack generator and runtime compiler.
        pkg_check_modules(Shaderc REQUIRED IMPORTED_TARGET shaderc_combined)
        foreach(dep IN ITEMS glslang SPIRV-Tools-opt SPIRV-Tools)
            find_library(Shaderc_${dep}_LIBRARY NAMES ${dep} HINTS ${Shaderc_LIBRARY_DIRS})
            if (NOT Shaderc_${dep}_LIBRARY)
                message(FATAL_ERROR "Static shaderc requires the ${dep} archive")
            endif()
            target_link_libraries(PkgConfig::Shaderc INTERFACE "${Shaderc_${dep}_LIBRARY}")
        endforeach()
    elseif (CMAKE_SYSTEM_NAME STREQUAL "Linux" AND USE_SHADERC_COMBINED)
        # Ubuntu's combined archive needs the distribution's SPIR-V backend.
        pkg_check_modules(Shaderc REQUIRED IMPORTED_TARGET shaderc_combined)
        pkg_check_modules(Spirv REQUIRED IMPORTED_TARGET spirv)
        target_link_libraries(PkgConfig::Shaderc INTERFACE SPIRV PkgConfig::Spirv)
    else()
        pkg_check_modules(Shaderc REQUIRED IMPORTED_TARGET shaderc)
        if (CMAKE_SYSTEM_NAME STREQUAL "NetBSD")
            # pkgsrc shaderc-2026.3nb2 leaves BitVector::Or unresolved. Only
            # the static SPIRV-Tools archive exports it. Use it after shaderc
            # for both the pack generator and the runtime compiler.
            find_library(Shaderc_SPIRV_TOOLS_ARCHIVE NAMES libSPIRV-Tools.a
                         HINTS ${Shaderc_LIBRARY_DIRS} REQUIRED)
            target_link_libraries(PkgConfig::Shaderc INTERFACE "${Shaderc_SPIRV_TOOLS_ARCHIVE}")
        endif()
    endif()

    # Native builds compile portable renderer programs once at build time.
    # A cross build can run the generator through its CMake host emulator, or
    # use the same source factories through the runtime compiler.
    if (NOT CMAKE_CROSSCOMPILING OR CMAKE_CROSSCOMPILING_EMULATOR)
        add_executable(vulkan-shader-pack ../tools/vulkan-shader-pack.cpp VulkanShaderPrograms.cpp VulkanCuNNyShaders.cpp)
        target_include_directories(vulkan-shader-pack PRIVATE ${Vulkan_INCLUDE_DIRS} "${CMAKE_CURRENT_SOURCE_DIR}" "${CMAKE_CURRENT_BINARY_DIR}")
        target_link_libraries(vulkan-shader-pack PRIVATE ${shaderc_target})
        pkg_check_modules(VulkanShaderZstd QUIET IMPORTED_TARGET libzstd)
        if (VulkanShaderZstd_FOUND)
            target_link_libraries(core PRIVATE PkgConfig::VulkanShaderZstd)
            target_link_libraries(vulkan-shader-pack PRIVATE PkgConfig::VulkanShaderZstd)
            target_compile_definitions(vulkan-shader-pack PRIVATE MELONDS_PACK_ZSTD)
            set_property(SOURCE VulkanSupport.cpp APPEND PROPERTY COMPILE_DEFINITIONS MELONDS_PACK_ZSTD)
        endif()
        add_dependencies(vulkan-shader-pack OpenGL_shaders)
        set(shader_pack "${CMAKE_CURRENT_BINARY_DIR}/VulkanShaderPack.h")
        add_custom_command(OUTPUT "${shader_pack}"
            COMMAND vulkan-shader-pack "${shader_pack}.tmp"
            COMMAND "${CMAKE_COMMAND}" -E rename "${shader_pack}.tmp" "${shader_pack}"
            DEPENDS vulkan-shader-pack VERBATIM)
        target_sources(core PRIVATE "${shader_pack}")
        set_property(SOURCE VulkanSupport.cpp APPEND PROPERTY COMPILE_DEFINITIONS MELONDS_VULKAN_SHADER_PACK)
    endif()

    target_sources(core PRIVATE
        GPU3D_Vulkan.cpp
        GPU3D_VulkanReconstruction.cpp
        GPU_VulkanScanout.cpp
        GPU_Vulkan_Widescreen.cpp
        VulkanFinalUpscale.cpp
        VulkanHybridCompositor.cpp
        VulkanTextureModelWorkspace.cpp
        VulkanTextureMipWorkspace.cpp
        VulkanTextureScaler.cpp
        VulkanShaderPrograms.cpp
        VulkanNNEDI3.cpp
        VulkanArtCNN.cpp
        VulkanArtCNNShaders.cpp
        VulkanCuNNy.cpp
        VulkanCuNNyShaders.cpp
        VulkanNativeReconstruction.cpp
        VulkanUpscaleShaders.cpp
        VulkanOBJSources.cpp
        VulkanResolvedOBJ.cpp
        VulkanArtworkFilter.cpp
        VulkanOBJReconstruction.cpp
        VulkanMaskedEdgeSmoothing.cpp
        VulkanArtworkPreparation.cpp
        VulkanArtworkMask.cpp
        VulkanNativeLayerUpscale.cpp
        VulkanNativeLayerResolve.cpp
        VulkanNativeLayerModel.cpp
        VulkanNative3DResolve.cpp
        VulkanBGModelWorkspace.cpp
        VulkanBGReconstruction.cpp
        VulkanBitmapSources.cpp
        VulkanScanoutPass.cpp
        VulkanMoviePresentation.cpp
        VulkanWidePresentation.cpp
        VulkanWideCapture.cpp
        VulkanWindowCompositor.cpp
        VulkanWindowHistory.cpp
        VulkanWindowPresenter.cpp
        VulkanSupport.cpp)
    target_include_directories(core SYSTEM PUBLIC ${Vulkan_INCLUDE_DIRS})
    if (WIN32)
        # The frontend must start even on machines without a Vulkan runtime.
        target_link_libraries(core PRIVATE dwmapi)
    else()
        target_link_libraries(core PRIVATE Vulkan::Vulkan)
    endif()

    if (WIN32 AND shaderc_target STREQUAL "PkgConfig::Shaderc" AND "shaderc_shared" IN_LIST Shaderc_LIBRARIES)
        # Keep the build-time generator linked normally. Stage the matching
        # optional compiler beside the executables, including the test runner.
        find_file(Shaderc_DLL NAMES libshaderc_shared.dll shaderc_shared.dll
            HINTS "${Shaderc_PREFIX}/bin" "${Shaderc_LIBDIR}/../bin")
        if (NOT Shaderc_DLL)
            message(FATAL_ERROR "Cannot locate the shaderc_shared runtime DLL")
        endif()
        get_filename_component(shaderc_dll_name "${Shaderc_DLL}" NAME)
        target_include_directories(core SYSTEM PRIVATE ${Shaderc_INCLUDE_DIRS})
        set_property(SOURCE VulkanSupport.cpp APPEND PROPERTY COMPILE_DEFINITIONS
            "MELONDS_SHADERC_DLL=L\"${shaderc_dll_name}\"")
        set(shaderc_stage_dir "${CMAKE_RUNTIME_OUTPUT_DIRECTORY}")
        if (CMAKE_CONFIGURATION_TYPES)
            string(APPEND shaderc_stage_dir "/$<CONFIG>")
        endif()
        add_custom_target(stage-shaderc
            COMMAND "${CMAKE_COMMAND}" -E make_directory "${shaderc_stage_dir}"
            COMMAND "${CMAKE_COMMAND}" -E copy_if_different "${Shaderc_DLL}" "${shaderc_stage_dir}"
            VERBATIM)
        add_dependencies(core stage-shaderc)
        if (TARGET vulkan-shader-pack)
            add_dependencies(vulkan-shader-pack stage-shaderc)
        endif()
    else()
        target_link_libraries(core PRIVATE ${shaderc_target})
    endif()
    set_property(SOURCE VulkanSupport.cpp APPEND PROPERTY COMPILE_DEFINITIONS
        "MELONDS_SHADERC_VERSION=\"${Shaderc_VERSION}\"")
    target_compile_definitions(core PUBLIC VULKANRENDERER_ENABLED)
endif()

if (ENABLE_JIT)
    enable_language(ASM)

    target_sources(core PRIVATE
        ARM_InstrInfo.cpp

        ARMJIT.cpp
        ARMJIT_Memory.cpp
        ARMJIT_Global.cpp

        dolphin/CommonFuncs.cpp)
    
    if (WIN32)
        # Required for memory mapping-related functions introduced in Windows 8
        target_compile_definitions(core PRIVATE -D_WIN32_WINNT=_WIN32_WINNT_WIN8)
        target_link_libraries(core PRIVATE onecore)
    endif()

    if (CMAKE_SYSTEM_NAME STREQUAL "OpenBSD")
        target_link_options(core PUBLIC -Wl,-z,wxneeded)
    endif()

    if (ARCHITECTURE STREQUAL x86_64)
        target_sources(core PRIVATE
            dolphin/x64ABI.cpp
            dolphin/x64CPUDetect.cpp
            dolphin/x64Emitter.cpp

            ARMJIT_x64/ARMJIT_Compiler.cpp
            ARMJIT_x64/ARMJIT_ALU.cpp
            ARMJIT_x64/ARMJIT_LoadStore.cpp
            ARMJIT_x64/ARMJIT_Branch.cpp

            ARMJIT_x64/ARMJIT_Linkage.S)
    endif()
    if (ARCHITECTURE STREQUAL ARM64)
        target_sources(core PRIVATE
            dolphin/Arm64Emitter.cpp
            dolphin/MathUtil.cpp

            ARMJIT_A64/ARMJIT_Compiler.cpp
            ARMJIT_A64/ARMJIT_ALU.cpp
            ARMJIT_A64/ARMJIT_LoadStore.cpp
            ARMJIT_A64/ARMJIT_Branch.cpp

            ARMJIT_A64/ARMJIT_Linkage.S)
    endif()
endif()

target_include_directories(core INTERFACE "${CMAKE_CURRENT_SOURCE_DIR}")

option(MELONDS_EMBED_BUILD_INFO "Embed detailed build info into the binary" OFF)
set(MELONDS_GIT_BRANCH "$ENV{MELONDS_GIT_BRANCH}" CACHE STRING "The Git branch used for this build")
set(MELONDS_GIT_HASH "$ENV{MELONDS_GIT_HASH}" CACHE STRING "The hash of the Git commit")
set(MELONDS_BUILD_PROVIDER "$ENV{MELONDS_BUILD_PROVIDER}" CACHE STRING "The name of the provider of this build")

if (MELONDS_EMBED_BUILD_INFO)
    target_compile_definitions(core PUBLIC MELONDS_EMBED_BUILD_INFO)
    if (NOT MELONDS_GIT_BRANCH OR NOT MELONDS_GIT_HASH OR NOT MELONDS_BUILD_PROVIDER)
        message(FATAL_ERROR "When embedding build information, all fields must be filled out. See src/CMakeLists.txt.")
    endif()
endif()

configure_file("${CMAKE_CURRENT_SOURCE_DIR}/version.h.in" "${CMAKE_CURRENT_BINARY_DIR}/version.h")
target_sources(core PUBLIC "${CMAKE_CURRENT_BINARY_DIR}/version.h")
target_include_directories(core PUBLIC "${CMAKE_CURRENT_BINARY_DIR}")

set(BUILD_SHARED_LIBS OFF)
add_subdirectory(teakra EXCLUDE_FROM_ALL)
# Workaround for building teakra with -O0 on Windows either failing or hanging forever
target_compile_options(teakra PRIVATE "$<$<CONFIG:DEBUG>:-Og>")
target_link_libraries(core PRIVATE teakra)

if (NOT MSVC)
    # MSVC has its own compiler flag syntax; if we ever support it,
    # be sure to add equivalent flags here.

    target_compile_options(core PUBLIC -fwrapv)

    target_compile_options(core PRIVATE "$<$<COMPILE_LANGUAGE:CXX>:-Wno-invalid-offsetof>")
    # These warnings are excessive, and are only triggered in the ARMJIT code
    # (which is fundamentally non-portable, so this is fine)
endif()

# Fix xxhash compile errors when using -Og
# See https://github.com/Cyan4973/xxHash/blob/136cc1f8fe4d5ea62a7c16c8424d4fa5158f6d68/README.md?plain=1#L159-L163
target_compile_definitions(core PRIVATE $<$<CONFIG:DEBUG>:XXH_NO_INLINE_HINTS=1>)

find_library(m MATH_LIBRARY)

if (MATH_LIBRARY)
    target_link_libraries(core PRIVATE ${MATH_LIBRARY})
endif()

if (ENABLE_JIT)
    target_compile_definitions(core PUBLIC JIT_ENABLED)

    if (ENABLE_JIT_PROFILING)
        include(../cmake/FindVTune.cmake)
        add_definitions(-DJIT_PROFILING_ENABLED)
    endif()
endif()

if (WIN32)
    target_link_libraries(core PRIVATE ole32 comctl32 wsock32 ws2_32)

    if (NOT MINGW)
        find_path(DIRENT_INCLUDE_DIRS "dirent.h")
        target_include_directories(core PUBLIC ${DIRENT_INCLUDE_DIRS})
    endif()
elseif(NOT APPLE AND NOT HAIKU)
    check_library_exists(rt shm_open "" NEED_LIBRT)
    if (NEED_LIBRT)
        target_link_libraries(core PRIVATE rt)
    endif()
elseif(HAIKU)
    target_link_libraries(core PRIVATE network)
endif()

if (ENABLE_JIT_PROFILING)
    target_include_directories(core PRIVATE "${VTUNE_INCLUDE_DIR}")
    target_link_libraries(core PRIVATE "${VTUNE_LIBRARY}")
endif()

#if(CMAKE_BUILD_TYPE MATCHES "Debug")
#  set(
#    CMAKE_C_FLAGS
#    "${CMAKE_C_FLAGS} -fsanitize=undefined -fsanitize=address"
#  )
#  target_link_options(core
#    BEFORE PUBLIC -fsanitize=undefined PUBLIC -fsanitize=address
#  )
#endif()

