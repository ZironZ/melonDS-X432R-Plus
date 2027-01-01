include(CMakeDependentOption)

include(FixInterfaceIncludes)

set(SOURCES_QT_SDL
    main.cpp
    main_shaders.h
    Screen.cpp
    ScreenCapture.cpp
    Window.cpp
    GraphicsPreparationNotice.cpp
    EmuInstance.cpp
    EmuInstanceAudio.cpp
    EmuInstanceInput.cpp
    EmuThread.cpp
    RendererBackend.cpp
    CheatImportDialog.cpp
    CheatsDialog.cpp
    Config.cpp
    DateTimeDialog.cpp
    EmuSettingsDialog.cpp
    PowerManagement/PowerManagementDialog.cpp
    PowerManagement/resources/battery.qrc
    InputConfig/InputConfigDialog.cpp
    InputConfig/MapButton.h
    InputConfig/resources/ds.qrc
    VideoSettingsDialog.cpp
    VideoSettingsLayout.cpp
    WholeScene2DDebugExport.cpp
    WholeScene2DDebugDialog.cpp
    TextureScalingDebugDialog.cpp
    CameraSettingsDialog.cpp
    AudioSettingsDialog.cpp
    FirmwareSettingsDialog.cpp
    PathSettingsDialog.cpp
    MPSettingsDialog.cpp
    WifiSettingsDialog.cpp
    InterfaceSettingsDialog.cpp
    ROMInfoDialog.cpp
    RAMInfoDialog.cpp
    TitleManagerDialog.cpp
    OSD_shaders.h
    font.h
    Platform.cpp
    Platform_AAC.cpp
    QPathInput.h
    SaveManager.cpp
    CameraManager.cpp
    AboutDialog.cpp
    AboutDialog.h
    AboutDialog.ui
    ARCodeQDecl.h

    ArchiveUtil.h
    ArchiveUtil.cpp

    ../ScreenLayout.cpp
    ../mic_blow.h

    ../glad/glad.c
    ../duckstation/gl/context.cpp

    ${CMAKE_SOURCE_DIR}/res/melon.qrc

    CLI.h
    CLI.cpp

    RendererTest.h
    RendererTest.cpp
    RendererTestEnvironment.h
    RendererTestEnvironment.cpp
    RendererTestAssertions.h
    RendererTestAssertions.cpp

    LANDialog.cpp
    NetplayDialog.cpp
)

option(USE_QT6 "Use Qt 6 instead of Qt 5" ON)

if (USE_QT6)
    find_package(Qt6 COMPONENTS Core Gui Widgets Network Multimedia OpenGL OpenGLWidgets Svg REQUIRED)
    set(QT_LINK_LIBS Qt6::Core Qt6::Gui Qt6::Widgets Qt6::Network Qt6::Multimedia Qt6::OpenGL Qt6::OpenGLWidgets)
else()
    find_package(Qt5 COMPONENTS Core Gui Widgets Network Multimedia Svg REQUIRED)
    set(QT_LINK_LIBS Qt5::Core Qt5::Gui Qt5::Widgets Qt5::Network Qt5::Multimedia)
endif()

set(CMAKE_AUTOMOC ON)
set(CMAKE_AUTOUIC ON)
set(CMAKE_AUTORCC ON)

find_package(Threads REQUIRED)
find_package(PkgConfig REQUIRED)

if (BUILD_STATIC)
    list(APPEND PKG_CONFIG_EXECUTABLE "--static")
endif()

pkg_check_modules(SDL2 REQUIRED IMPORTED_TARGET sdl2)
pkg_check_modules(LibArchive REQUIRED IMPORTED_TARGET libarchive)
pkg_check_modules(Zstd REQUIRED IMPORTED_TARGET libzstd)
pkg_check_modules(Faad REQUIRED IMPORTED_TARGET faad2)

fix_interface_includes(PkgConfig::SDL2 PkgConfig::LibArchive)

add_compile_definitions(ARCHIVE_SUPPORT_ENABLED)

add_executable(melonDS ${SOURCES_QT_SDL})

add_subdirectory("../../net"
    ${CMAKE_BINARY_DIR}/net)

target_link_libraries(melonDS PRIVATE net-utils)

if (WIN32)
    target_link_libraries(melonDS PUBLIC opengl32)

    target_sources(melonDS PRIVATE
        ../duckstation/gl/context_wgl.cpp

        ../glad/glad_wgl.c
    )

    if (MINGW AND CMAKE_HOST_SYSTEM_NAME STREQUAL "Linux")
        set_property(TARGET melonDS PROPERTY AUTORCC_OPTIONS "--no-zstd")
    endif()

    if (BUILD_STATIC)
        find_package(SDL2 CONFIG COMPONENTS SDL2main)
        if (TARGET SDL2::SDL2main)
            target_link_libraries(melonDS PRIVATE SDL2::SDL2main)
        endif()
    endif()
elseif (APPLE)
    if (NOT USE_QT6)
        find_library(COCOA_LIB Cocoa)
        target_link_libraries(melonDS PRIVATE ${COCOA_LIB})
    endif()
    find_library(OPENGL_LIB OpenGL)
    target_link_libraries(melonDS PRIVATE ${OPENGL_LIB})
    target_sources(melonDS PRIVATE
        ../duckstation/gl/context_agl.mm
    )
    set_source_files_properties(
        ../duckstation/gl/context_agl.mm
        PROPERTIES COMPILE_OPTIONS "-Wno-deprecated-declarations"
    )
else()
    find_package(X11 REQUIRED)
    find_package(EGL REQUIRED)

    option(ENABLE_WAYLAND "Enable Wayland support" ON)

    if (ENABLE_WAYLAND)
        # we only need ECM for Wayland
        # so we only require it from here
        find_package(ECM REQUIRED NO_MODULE)
        list(APPEND CMAKE_MODULE_PATH "${ECM_MODULE_PATH}")

        find_package(Wayland REQUIRED Client)

        target_compile_definitions(melonDS PRIVATE WAYLAND_ENABLED)

        target_sources(melonDS PRIVATE
            ../duckstation/gl/context_egl_wayland.cpp
        )
    endif()

    target_sources(melonDS PRIVATE
        ../duckstation/gl/context_egl.cpp
        ../duckstation/gl/context_egl_x11.cpp
        ../duckstation/gl/context_glx.cpp
        ../duckstation/gl/x11_window.cpp

        ../glad/glad_egl.c
        ../glad/glad_glx.c
    )
    target_link_libraries(melonDS PRIVATE "${X11_LIBRARIES}" "${EGL_LIBRARIES}")
    target_include_directories(melonDS PRIVATE "${X11_INCLUDE_DIR}")
    add_compile_definitions(QAPPLICATION_CLASS=QApplication)
endif()


if (BUILD_STATIC)
    qt_import_plugins(melonDS INCLUDE Qt::QSvgPlugin)
    if (WIN32 AND USE_QT6)
        qt_import_plugins(melonDS INCLUDE Qt::QModernWindowsStylePlugin)
    endif()
    if (USE_VCPKG AND UNIX AND NOT APPLE)
        pkg_check_modules(ALSA REQUIRED IMPORTED_TARGET alsa)
        target_link_libraries(melonDS PRIVATE PkgConfig::ALSA)
    elseif (NOT APPLE)
        target_link_options(melonDS PRIVATE -static)
    endif()
endif()

target_include_directories(melonDS PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}"
    "${CMAKE_CURRENT_SOURCE_DIR}/..")

if (USE_QT6)
    if (UNIX AND NOT APPLE)
        if (NOT TARGET Qt6::GuiPrivate)
            find_package(Qt6 REQUIRED COMPONENTS GuiPrivate)
        endif()
        target_link_libraries(melonDS PRIVATE Qt6::GuiPrivate)
    endif()
    target_include_directories(melonDS PUBLIC ${Qt6Gui_PRIVATE_INCLUDE_DIRS})
else()
    target_include_directories(melonDS PUBLIC ${Qt5Gui_PRIVATE_INCLUDE_DIRS})
endif()
target_link_libraries(melonDS PRIVATE core)
target_link_libraries(melonDS PRIVATE PkgConfig::SDL2 PkgConfig::LibArchive PkgConfig::Zstd PkgConfig::Faad)
target_link_libraries(melonDS PRIVATE ${QT_LINK_LIBS} ${CMAKE_DL_LIBS})

if (WIN32)
    option(PORTABLE "Make a portable build that looks for its configuration in the current directory" ON)

    if (PORTABLE)
        target_compile_definitions(melonDS PRIVATE WIN32_PORTABLE)
    endif()

    string(REPLACE . , MELON_RC_VERSION "${MELONDS_FORK_VERSION}.0")
    configure_file("${CMAKE_SOURCE_DIR}/res/melon.rc.in" "${CMAKE_BINARY_DIR}/res/melon.rc")
    target_sources(melonDS PUBLIC "${CMAKE_BINARY_DIR}/res/melon.rc")
    target_include_directories(melonDS PRIVATE "${CMAKE_BINARY_DIR}/res")

    if (${ARCHITECTURE} STREQUAL x86_64)
        set(WIN32_ARCHITECTURE amd64)
    elseif (${ARCHITECTURE} STREQUAL x86)
        set(WIN32_ARCHITECTURE x86)
    elseif (${ARCHITECTURE} MATCHES "ARM(64)?")
        string(TOLOWER "${ARCHITECTURE}" WIN32_ARCHITECTURE)
    endif()


    target_link_libraries(melonDS PRIVATE ws2_32 iphlpapi)
    set_target_properties(melonDS PROPERTIES WIN32_EXECUTABLE $<IF:$<CONFIG:Debug>,OFF,ON>)

    if (MINGW)
        configure_file("${CMAKE_SOURCE_DIR}/res/xp.manifest.in" "${CMAKE_BINARY_DIR}/res/xp.manifest")
    else()
        # Work around faad2 unconditionally linking libm even on Windows
        if (USE_VCPKG)
            add_library(m STATIC)
            target_link_libraries(melonDS PUBLIC m)
        endif()
    endif()
endif()

if (APPLE)
    # Copy icon into the bundle
    set(RESOURCE_FILES "${CMAKE_SOURCE_DIR}/res/melon.icns")
    target_sources(melonDS PUBLIC "${RESOURCE_FILES}")

    set_target_properties(melonDS PROPERTIES
        MACOSX_BUNDLE true
        MACOSX_BUNDLE_INFO_PLIST ${CMAKE_SOURCE_DIR}/res/melon.plist.in
        OUTPUT_NAME melonDS
        RESOURCE "${RESOURCE_FILES}")


    option(MACOS_BUNDLE_LIBS "Bundle libraries with the app on macOS" OFF)
    option(MACOS_BUILD_DMG "Build DMG image of the macOS application bundle" OFF)

    if (MACOS_BUNDLE_LIBS)
        if (MACOS_BUILD_DMG)
            set(DMGARG "--dmg")
        endif()
        add_custom_command(TARGET melonDS POST_BUILD
            COMMAND ${CMAKE_SOURCE_DIR}/tools/mac-libs.rb ${DMGARG} ${CMAKE_BINARY_DIR}
            COMMENT "Bundling macOS libraries...")
    endif()
endif()

if (UNIX AND NOT APPLE)
    foreach(SIZE 16 32 48 64 128 256)
        install(FILES ${CMAKE_SOURCE_DIR}/res/icon/melon_${SIZE}x${SIZE}.png
            DESTINATION ${CMAKE_INSTALL_PREFIX}/share/icons/hicolor/${SIZE}x${SIZE}/apps
            RENAME net.kuribo64.melonDS.png)
    endforeach()

    install(FILES ${CMAKE_SOURCE_DIR}/res/net.kuribo64.melonDS.desktop DESTINATION ${CMAKE_INSTALL_PREFIX}/share/applications)
    install(TARGETS melonDS BUNDLE DESTINATION ${CMAKE_BINARY_DIR} RUNTIME DESTINATION ${CMAKE_INSTALL_PREFIX}/bin)

    if (NOT USE_QT6)
        set_target_properties(melonDS PROPERTIES
            INTERPROCEDURAL_OPTIMIZATION OFF
            INTERPROCEDURAL_OPTIMIZATION_RELEASE OFF)
    endif()
elseif(APPLE)
    install(TARGETS melonDS BUNDLE DESTINATION "${CMAKE_INSTALL_PREFIX}/Applications")
endif()

# Screen presentation uses OpenGL independently of the emulated GPU backend.
set(MELONDS_GL_HEADER \"frontend/glad/glad.h\" CACHE STRING "Path to a header that contains OpenGL function and type declarations.")
target_compile_definitions(melonDS PUBLIC MELONDS_GL_HEADER=${MELONDS_GL_HEADER})
target_compile_definitions(core PUBLIC MELONDS_GL_HEADER=${MELONDS_GL_HEADER})
if (ENABLE_OGLRENDERER)
    target_compile_definitions(melonDS PUBLIC OGLRENDERER_ENABLED)
else()
    target_sources(melonDS PRIVATE "${CMAKE_SOURCE_DIR}/src/OpenGLSupport.cpp")
endif()

option(BUILD_DEBUG_EXPORT_TESTS "Build debug export writer tests" OFF)
option(BUILD_JIT_TESTS "Build synthetic JIT regression tests" ${BUILD_DEBUG_EXPORT_TESTS})
if (BUILD_JIT_TESTS AND ENABLE_JIT)
    target_sources(melonDS PRIVATE "${CMAKE_SOURCE_DIR}/test/jit/JITRegressionTests.cpp")
    target_compile_definitions(melonDS PRIVATE BUILD_JIT_TESTS)
    enable_testing()
    set(jit_test_groups literals invalidation branches instances faults irq-return)
    if (ARCHITECTURE STREQUAL ARM64)
        list(APPEND jit_test_groups multiply)
    endif()
    if (WIN32)
        list(APPEND jit_test_groups windows-faults)
    endif()
    foreach(group IN LISTS jit_test_groups)
        add_test(NAME jit-${group} COMMAND melonDS --test-jit-regressions=${group})
        set_tests_properties(jit-${group} PROPERTIES TIMEOUT 180)
    endforeach()
endif()
if (BUILD_DEBUG_EXPORT_TESTS OR BUILD_RENDERER_SHADER_TESTS)
    target_sources(melonDS PRIVATE "${CMAKE_SOURCE_DIR}/test/renderer/VideoSettingsTests.cpp")
    target_compile_definitions(melonDS PRIVATE BUILD_VIDEO_SETTINGS_TESTS)
    if (WIN32 OR APPLE)
        target_sources(melonDS PRIVATE "${CMAKE_SOURCE_DIR}/test/renderer/DesktopOpenGLProbe.cpp")
    endif()
    set(video_settings_platform offscreen)
    if (APPLE)
        # The static macOS bundle ships only the Cocoa platform plugin.
        set(video_settings_platform cocoa)
    elseif (BUILD_STATIC AND TARGET Qt::QOffscreenIntegrationPlugin)
        qt_import_plugins(melonDS INCLUDE Qt::QOffscreenIntegrationPlugin)
    endif()
    add_test(NAME video-settings-tests COMMAND melonDS --test-video-settings)
    if (ENABLE_VULKANRENDERER)
        target_sources(melonDS PRIVATE "${CMAKE_SOURCE_DIR}/test/renderer/VulkanWindowLifecycleTests.cpp")
        if (WIN32)
            if (CMAKE_OBJDUMP)
                add_test(NAME vulkan-optional-imports COMMAND "${CMAKE_COMMAND}"
                    "-DOBJDUMP=${CMAKE_OBJDUMP}" "-DAPP=$<TARGET_FILE:melonDS>"
                    -P "${CMAKE_SOURCE_DIR}/test/renderer/CheckVulkanImports.cmake")
            endif()
            foreach(scenario IN ITEMS normal wide)
                add_test(NAME vulkan-unavailable-${scenario} COMMAND melonDS --test-video-settings)
                set_tests_properties(vulkan-unavailable-${scenario} PROPERTIES TIMEOUT 30 ENVIRONMENT
                    "QT_QPA_PLATFORM=offscreen;SDL_AUDIODRIVER=dummy;SDL_VIDEODRIVER=dummy;MELONDS_TEST_NO_VULKAN=1;VK_DRIVER_FILES=${CMAKE_CURRENT_BINARY_DIR}/missing-vulkan-icd.json")
            endforeach()
            set_tests_properties(vulkan-unavailable-wide PROPERTIES SKIP_RETURN_CODE 77)
            set_property(TEST vulkan-unavailable-wide APPEND PROPERTY ENVIRONMENT "WIDEMELON_VIEW_WIDTH=342")
            add_test(NAME vulkan-window-lifecycle-tests COMMAND melonDS --test-vulkan-window-lifecycle)
            add_test(NAME vulkan-window-dpi-tests COMMAND melonDS --test-vulkan-window-lifecycle)
            set_tests_properties(vulkan-window-lifecycle-tests vulkan-window-dpi-tests PROPERTIES
                TIMEOUT 90 SKIP_RETURN_CODE 77 ENVIRONMENT "SDL_AUDIODRIVER=dummy;SDL_VIDEODRIVER=dummy;QT_QPA_PLATFORM=windows")
            set_property(TEST vulkan-window-dpi-tests APPEND PROPERTY ENVIRONMENT "QT_SCALE_FACTOR=1.5")
            add_test(NAME vulkan-window-fallback-gl COMMAND melonDS --test-vulkan-window-lifecycle)
            set_tests_properties(vulkan-window-fallback-gl PROPERTIES TIMEOUT 45 SKIP_RETURN_CODE 77 ENVIRONMENT
                "SDL_AUDIODRIVER=dummy;SDL_VIDEODRIVER=dummy;QT_QPA_PLATFORM=windows;MELONDS_TEST_VULKAN_FALLBACK=1;MELONDS_TEST_MISSING_ICD=${CMAKE_CURRENT_BINARY_DIR}/missing-vulkan-icd.json")
            add_test(NAME vulkan-live-wide-window-lifecycle-tests COMMAND melonDS --test-vulkan-window-lifecycle)
            add_test(NAME vulkan-live-wide-window-dpi-tests COMMAND melonDS --test-vulkan-window-lifecycle)
            set_tests_properties(vulkan-live-wide-window-lifecycle-tests vulkan-live-wide-window-dpi-tests PROPERTIES
                TIMEOUT 90 SKIP_RETURN_CODE 77 ENVIRONMENT
                "SDL_AUDIODRIVER=dummy;SDL_VIDEODRIVER=dummy;QT_QPA_PLATFORM=windows;WIDEMELON_VIEW_WIDTH=342")
            set_property(TEST vulkan-live-wide-window-dpi-tests APPEND PROPERTY ENVIRONMENT "QT_SCALE_FACTOR=1.5")
        elseif (APPLE)
            # Only the Vulkan loader consults VK_DRIVER_FILES. Directly
            # linked MoltenVK cannot simulate driver loss with a missing ICD.
            set(cocoa_scenarios lifecycle)
            if (NOT Vulkan_LIBRARY MATCHES "MoltenVK")
                list(APPEND cocoa_scenarios fallback)
            endif()
            foreach(scenario IN LISTS cocoa_scenarios)
                set(test_name vulkan-window-cocoa-${scenario})
                add_test(NAME ${test_name} COMMAND melonDS --test-vulkan-window-lifecycle)
                set_tests_properties(${test_name} PROPERTIES TIMEOUT 90 SKIP_RETURN_CODE 77
                    ENVIRONMENT "QT_QPA_PLATFORM=cocoa;SDL_AUDIODRIVER=dummy")
            endforeach()
            if (TEST vulkan-window-cocoa-fallback)
                set_property(TEST vulkan-window-cocoa-fallback APPEND PROPERTY ENVIRONMENT
                    MELONDS_TEST_VULKAN_FALLBACK=1 "MELONDS_TEST_MISSING_ICD=${CMAKE_CURRENT_BINARY_DIR}/missing-vulkan-icd.json")
            endif()
        elseif (CMAKE_SYSTEM_NAME STREQUAL "Linux")
            set(window_platforms xcb)
            if (ENABLE_WAYLAND)
                list(APPEND window_platforms wayland)
            endif()
            foreach(platform IN LISTS window_platforms)
                if (platform STREQUAL "xcb")
                    set(display_var DISPLAY)
                else()
                    set(display_var WAYLAND_DISPLAY)
                endif()
                foreach(scenario IN ITEMS lifecycle fallback)
                    set(test_name vulkan-window-${platform}-${scenario})
                    add_test(NAME ${test_name} COMMAND sh -c
                        "test -n \"$${display_var}\" || exit 77; exec \"$0\" --test-vulkan-window-lifecycle" $<TARGET_FILE:melonDS>)
                    set_tests_properties(${test_name} PROPERTIES TIMEOUT 90 SKIP_RETURN_CODE 77
                        ENVIRONMENT "QT_QPA_PLATFORM=${platform};SDL_AUDIODRIVER=dummy;SDL_VIDEODRIVER=dummy")
                    if (scenario STREQUAL "fallback")
                        set_property(TEST ${test_name} APPEND PROPERTY ENVIRONMENT
                            MELONDS_TEST_VULKAN_FALLBACK=1 "MELONDS_TEST_MISSING_ICD=${CMAKE_CURRENT_BINARY_DIR}/missing-vulkan-icd.json")
                    endif()
                endforeach()
            endforeach()
        endif()
    endif()
    set_tests_properties(video-settings-tests PROPERTIES TIMEOUT 30
        ENVIRONMENT "QT_QPA_PLATFORM=${video_settings_platform};SDL_AUDIODRIVER=dummy;SDL_VIDEODRIVER=dummy")
    if (WIN32 AND ENABLE_OGLRENDERER)
        add_test(NAME video-settings-no-gl-compute COMMAND melonDS --test-video-settings)
        set_tests_properties(video-settings-no-gl-compute PROPERTIES TIMEOUT 30
            ENVIRONMENT "QT_QPA_PLATFORM=windows;SDL_AUDIODRIVER=dummy;SDL_VIDEODRIVER=dummy;MELONDS_TEST_NO_GL_COMPUTE=1")
    endif()
    add_executable(emu-thread-command-tests
        "${CMAKE_SOURCE_DIR}/test/renderer/EmuThreadCommandTests.cpp")
    target_include_directories(emu-thread-command-tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
    target_link_libraries(emu-thread-command-tests PRIVATE ${QT_LINK_LIBS})
    add_test(NAME emu-thread-command-tests COMMAND emu-thread-command-tests)
    add_test(NAME emu-thread-command-negative-control COMMAND emu-thread-command-tests --shared-reply)
    set_tests_properties(emu-thread-command-tests emu-thread-command-negative-control PROPERTIES TIMEOUT 10)
    set_tests_properties(emu-thread-command-negative-control PROPERTIES WILL_FAIL TRUE)
    add_executable(renderer-test-environment-tests
        "${CMAKE_SOURCE_DIR}/test/renderer/RendererTestEnvironmentTests.cpp"
        RendererTestEnvironment.cpp)
    target_include_directories(renderer-test-environment-tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
    target_link_libraries(renderer-test-environment-tests PRIVATE ${QT_LINK_LIBS})
    enable_testing()
    add_test(NAME renderer-test-environment-tests COMMAND renderer-test-environment-tests)
endif()
if (ENABLE_VULKANRENDERER)
    target_sources(melonDS PRIVATE ScreenVulkan.cpp ScreenVulkan.h)
    if (APPLE)
        target_sources(melonDS PRIVATE ScreenVulkanMac.mm)
        target_link_libraries(melonDS PRIVATE "-framework QuartzCore" "-framework AppKit")
    endif()
endif()

if (BUILD_RENDERER_SHADER_TESTS)
    target_sources(melonDS PRIVATE "${CMAKE_SOURCE_DIR}/test/renderer/NativeCaptureRendererTests.cpp")
    target_compile_definitions(melonDS PRIVATE BUILD_NATIVE_CAPTURE_RENDERER_TESTS)
    add_test(NAME native-capture-renderer-tests COMMAND melonDS --test-native-capture)
    if (ENABLE_VULKANRENDERER)
        target_sources(melonDS PRIVATE "${CMAKE_SOURCE_DIR}/test/renderer/VulkanRasterTests.cpp"
            "${CMAKE_SOURCE_DIR}/test/renderer/VulkanArtCNNTests.cpp"
            "${CMAKE_SOURCE_DIR}/test/renderer/VulkanCuNNyTests.cpp"
            "${CMAKE_SOURCE_DIR}/test/renderer/VulkanOBJReconstructionTests.cpp"
            "${CMAKE_SOURCE_DIR}/test/renderer/VulkanResolvedOBJTests.cpp"
            "${CMAKE_SOURCE_DIR}/test/renderer/VulkanMaskedEdgeSmoothingTests.cpp"
            "${CMAKE_SOURCE_DIR}/test/renderer/VulkanOBJFractionalTests.cpp"
            "${CMAKE_SOURCE_DIR}/test/renderer/VulkanHybridMaterialTests.cpp"
            "${CMAKE_SOURCE_DIR}/test/renderer/VulkanGuestCaptureTests.cpp"
            "${CMAKE_SOURCE_DIR}/test/renderer/VulkanScanoutTests.cpp"
            "${CMAKE_SOURCE_DIR}/test/renderer/VulkanCapturedUITests.cpp"
            "${CMAKE_SOURCE_DIR}/test/renderer/VulkanCapturedOBJUITests.cpp"
            "${CMAKE_SOURCE_DIR}/test/renderer/VulkanOBJMosaicTests.cpp"
            "${CMAKE_SOURCE_DIR}/test/renderer/VulkanOBJWindowTests.cpp"
            "${CMAKE_SOURCE_DIR}/test/renderer/VulkanBackdropPreparationTests.cpp"
            "${CMAKE_SOURCE_DIR}/test/renderer/VulkanBackdropCacheTests.cpp"
            "${CMAKE_SOURCE_DIR}/test/renderer/VulkanBackdropSceneTests.cpp"
            "${CMAKE_SOURCE_DIR}/test/renderer/VulkanJoinedFractionalTests.cpp"
            "${CMAKE_SOURCE_DIR}/test/renderer/VulkanBGReconstructionTests.cpp"
            "${CMAKE_SOURCE_DIR}/test/renderer/VulkanBGMaskTests.cpp"
            "${CMAKE_SOURCE_DIR}/test/renderer/VulkanLayersTests.cpp"
            "${CMAKE_SOURCE_DIR}/test/renderer/VulkanOrdinaryLayerNativeTests.cpp"
            "${CMAKE_SOURCE_DIR}/test/renderer/VulkanConnectedOBJTests.cpp"
            "${CMAKE_SOURCE_DIR}/test/renderer/VulkanBitmapTests.cpp"
            "${CMAKE_SOURCE_DIR}/test/renderer/VulkanTextureCacheTests.cpp"
            "${CMAKE_SOURCE_DIR}/test/renderer/VulkanTextureInsetTests.cpp"
            "${CMAKE_SOURCE_DIR}/test/renderer/VulkanConnectedTextureTests.cpp"
            "${CMAKE_SOURCE_DIR}/test/renderer/VulkanTextureScalingTests.cpp"
            "${CMAKE_SOURCE_DIR}/test/renderer/VulkanWindowTests.cpp")
        set_property(SOURCE "${CMAKE_SOURCE_DIR}/test/renderer/VulkanRasterTests.cpp"
            "${CMAKE_SOURCE_DIR}/test/renderer/VulkanArtCNNTests.cpp"
            "${CMAKE_SOURCE_DIR}/test/renderer/VulkanCuNNyTests.cpp"
            "${CMAKE_SOURCE_DIR}/test/renderer/VulkanOBJReconstructionTests.cpp"
            "${CMAKE_SOURCE_DIR}/test/renderer/VulkanResolvedOBJTests.cpp"
            "${CMAKE_SOURCE_DIR}/test/renderer/VulkanMaskedEdgeSmoothingTests.cpp"
            "${CMAKE_SOURCE_DIR}/test/renderer/VulkanLayersTests.cpp"
            "${CMAKE_SOURCE_DIR}/test/renderer/VulkanOrdinaryLayerNativeTests.cpp"
            "${CMAKE_SOURCE_DIR}/test/renderer/VulkanConnectedOBJTests.cpp"
            "${CMAKE_SOURCE_DIR}/test/renderer/VulkanOBJMosaicTests.cpp"
            "${CMAKE_SOURCE_DIR}/test/renderer/VulkanOBJWindowTests.cpp"
            "${CMAKE_SOURCE_DIR}/test/renderer/VulkanBitmapTests.cpp" APPEND PROPERTY
            COMPILE_DEFINITIONS VULKAN_TEST_SHADER_DIR="${CMAKE_SOURCE_DIR}/src/OpenGL_shaders")
        set_property(SOURCE "${CMAKE_SOURCE_DIR}/test/renderer/VulkanBGMaskTests.cpp" APPEND PROPERTY
            COMPILE_DEFINITIONS VULKAN_TEST_SHADER_DIR="${CMAKE_SOURCE_DIR}/src/OpenGL_shaders")
        set_property(SOURCE "${CMAKE_SOURCE_DIR}/test/renderer/VulkanTextureScalingTests.cpp" APPEND PROPERTY
            COMPILE_DEFINITIONS VULKAN_TEST_SHADER_DIR="${CMAKE_SOURCE_DIR}/src/OpenGL_shaders")
        add_test(NAME vulkan-raster-tests COMMAND melonDS --test-vulkan-raster)
        add_test(NAME vulkan-source-tint-settings-tests COMMAND melonDS --test-vulkan-source-tint-settings)
        set_tests_properties(vulkan-source-tint-settings-tests PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 240)
        add_test(NAME vulkan-slowdown-settings-tests COMMAND melonDS --test-vulkan-slowdown-settings)
        set_tests_properties(vulkan-slowdown-settings-tests PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 240)
        add_test(NAME vulkan-high-resolution-tests COMMAND melonDS --test-vulkan-high-resolution)
        set_tests_properties(vulkan-high-resolution-tests PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 180)
        add_test(NAME vulkan-high-resolution-model-tests COMMAND melonDS --test-vulkan-high-resolution-models)
        set_tests_properties(vulkan-high-resolution-model-tests PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 180)
        add_test(NAME vulkan-enhanced-engine-a-tests COMMAND melonDS --test-vulkan-enhanced-engine-a)
        set_tests_properties(vulkan-enhanced-engine-a-tests PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 120)
        add_test(NAME vulkan-resolve-settings-tests COMMAND melonDS --test-vulkan-resolve-settings)
        set_tests_properties(vulkan-resolve-settings-tests PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 180)
        add_test(NAME vulkan-capture-texture-tests COMMAND melonDS --test-vulkan-capture-textures)
        add_test(NAME vulkan-upscale-tests COMMAND melonDS --test-vulkan-upscale)
        add_test(NAME vulkan-cunny-tests COMMAND melonDS --test-vulkan-cunny)
        add_test(NAME vulkan-obj-model-native-tests COMMAND melonDS --test-vulkan-obj-models-native)
        set_tests_properties(vulkan-obj-model-native-tests PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 300)
        add_test(NAME vulkan-obj-neural-mask-tests COMMAND melonDS --test-vulkan-obj-neural-mask)
        set_tests_properties(vulkan-obj-neural-mask-tests PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 300)
        add_test(NAME vulkan-obj-neural-mask-native-tests COMMAND melonDS --test-vulkan-obj-neural-mask-native)
        set_tests_properties(vulkan-obj-neural-mask-native-tests PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 300)
        add_test(NAME vulkan-obj-model-tests COMMAND melonDS --test-vulkan-obj-models)
        set_tests_properties(vulkan-obj-model-tests PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 300)
        add_test(NAME vulkan-obj-reconstruction-tests COMMAND melonDS --test-vulkan-obj-reconstruction)
        add_test(NAME vulkan-neural-bg-native-tests COMMAND melonDS --test-vulkan-neural-bg-native)
        set_tests_properties(vulkan-neural-bg-native-tests PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 300)
        add_test(NAME vulkan-bg-model-native-tests COMMAND melonDS --test-vulkan-bg-model-native)
        set_tests_properties(vulkan-bg-model-native-tests PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 600)
        add_test(NAME vulkan-bg-contour-native-tests COMMAND melonDS --test-vulkan-bg-contour-native)
        set_tests_properties(vulkan-bg-contour-native-tests PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 300)
        target_sources(melonDS PRIVATE "${CMAKE_SOURCE_DIR}/test/renderer/VulkanNativeLayerUpscaleTests.cpp")
        set_property(SOURCE "${CMAKE_SOURCE_DIR}/test/renderer/VulkanNativeLayerUpscaleTests.cpp" APPEND PROPERTY
            COMPILE_DEFINITIONS VULKAN_TEST_SHADER_DIR="${CMAKE_SOURCE_DIR}/src/OpenGL_shaders")
        add_test(NAME vulkan-ordinary-layer-tests COMMAND melonDS --test-vulkan-ordinary-layers)
        target_sources(melonDS PRIVATE "${CMAKE_SOURCE_DIR}/test/renderer/VulkanNative3DResolveTests.cpp")
        set_property(SOURCE "${CMAKE_SOURCE_DIR}/test/renderer/VulkanNative3DResolveTests.cpp" APPEND PROPERTY
            COMPILE_DEFINITIONS VULKAN_TEST_SHADER_DIR="${CMAKE_SOURCE_DIR}/src/OpenGL_shaders")
        add_test(NAME vulkan-native-3d-resolve-tests COMMAND melonDS --test-vulkan-native-3d-resolve-qualification)
        target_sources(melonDS PRIVATE "${CMAKE_SOURCE_DIR}/test/renderer/VulkanNativeSceneTests.cpp")
        add_test(NAME vulkan-native-scene-tests COMMAND melonDS --test-vulkan-native-scene)
        target_sources(melonDS PRIVATE "${CMAKE_SOURCE_DIR}/test/renderer/VulkanHybridTests.cpp")
        set_property(SOURCE "${CMAKE_SOURCE_DIR}/test/renderer/VulkanHybridTests.cpp" APPEND PROPERTY COMPILE_DEFINITIONS
            VULKAN_TEST_SHADER_DIR="${CMAKE_SOURCE_DIR}/src/OpenGL_shaders"
            VULKAN_TEST_REFERENCE_DIR="${CMAKE_SOURCE_DIR}/test/renderer/reference")
        add_test(NAME vulkan-hybrid-tests COMMAND melonDS --test-vulkan-hybrid)
        set_tests_properties(vulkan-hybrid-tests PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 180)
        add_test(NAME vulkan-hybrid-settings-tests COMMAND melonDS --test-vulkan-hybrid-settings)
        set_tests_properties(vulkan-hybrid-settings-tests PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 180)
        target_sources(melonDS PRIVATE "${CMAKE_SOURCE_DIR}/test/renderer/VulkanPostprocessingTests.cpp")
        target_sources(melonDS PRIVATE "${CMAKE_SOURCE_DIR}/test/renderer/RendererClockProbe.cpp")
        add_test(NAME vulkan-clock-probe-smoke COMMAND melonDS --test-renderer-clocks vulkan reuse 0.05 noqueries)
        set_tests_properties(vulkan-clock-probe-smoke PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 30)
        if (ENABLE_OGLRENDERER)
            add_test(NAME opengl-clock-probe-smoke COMMAND melonDS --test-renderer-clocks gl block 0.05 noqueries)
            set_tests_properties(opengl-clock-probe-smoke PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 30)
        endif()
        set_property(SOURCE "${CMAKE_SOURCE_DIR}/test/renderer/VulkanPostprocessingTests.cpp" APPEND PROPERTY
            COMPILE_DEFINITIONS VULKAN_TEST_SHADER_DIR="${CMAKE_SOURCE_DIR}/src/OpenGL_shaders")
        add_test(NAME vulkan-gpu-scanout-tests COMMAND melonDS --test-vulkan-gpu-scanout)
        set_tests_properties(vulkan-gpu-scanout-tests PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 240)
        add_test(NAME vulkan-guest-capture-tests COMMAND melonDS --test-vulkan-guest-capture)
        set_tests_properties(vulkan-guest-capture-tests PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 240)
        add_test(NAME vulkan-scanout-capture-companion-tests COMMAND melonDS --test-vulkan-scanout-capture-companion)
        set_tests_properties(vulkan-scanout-capture-companion-tests PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 90)
        add_test(NAME vulkan-postprocessing-tests COMMAND melonDS --test-vulkan-postprocessing)
        target_sources(melonDS PRIVATE "${CMAKE_SOURCE_DIR}/test/renderer/VulkanExpandedRasterTests.cpp")
        add_test(NAME vulkan-expanded-raster-tests COMMAND melonDS --test-vulkan-expanded-raster)
        add_test(NAME vulkan-wide-cutout-tests COMMAND melonDS --test-vulkan-wide-cutout)
        set_tests_properties(vulkan-wide-cutout-tests PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 180)
        target_sources(melonDS PRIVATE "${CMAKE_SOURCE_DIR}/test/renderer/VulkanWidePresentationTests.cpp")
        target_sources(melonDS PRIVATE "${CMAKE_SOURCE_DIR}/test/renderer/VulkanWideFrameTests.cpp")
        add_test(NAME vulkan-wide-presentation-tests COMMAND melonDS --test-vulkan-wide-presentation)
        add_test(NAME vulkan-wide-frame-tests COMMAND melonDS --test-vulkan-wide-frame)
        set_tests_properties(vulkan-wide-presentation-tests vulkan-wide-frame-tests PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 300)
        set_tests_properties(vulkan-expanded-raster-tests PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 300)
        set_tests_properties(vulkan-postprocessing-tests PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 300)
        set_tests_properties(vulkan-native-scene-tests PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 120)
        set_tests_properties(vulkan-native-3d-resolve-tests PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 300)
        set_tests_properties(vulkan-ordinary-layer-tests PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 300)
        add_test(NAME vulkan-tiled-native-layer-tests COMMAND melonDS --test-vulkan-tiled-native-layers)
        set_tests_properties(vulkan-tiled-native-layer-tests PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 120)
        add_test(NAME vulkan-native-layer-upscale-tests COMMAND melonDS --test-vulkan-native-layer-upscale-qualification)
        set_tests_properties(vulkan-native-layer-upscale-tests PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 300)
        target_sources(melonDS PRIVATE "${CMAKE_SOURCE_DIR}/test/renderer/VulkanNativeLayerModelTests.cpp")
        set_property(SOURCE "${CMAKE_SOURCE_DIR}/test/renderer/VulkanNativeLayerModelTests.cpp" APPEND PROPERTY
            COMPILE_DEFINITIONS VULKAN_TEST_SHADER_DIR="${CMAKE_SOURCE_DIR}/src/OpenGL_shaders")
        add_test(NAME vulkan-native-layer-model-tests COMMAND melonDS --test-vulkan-native-layer-models-qualification)
        set_tests_properties(vulkan-native-layer-model-tests PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 300)
        add_test(NAME vulkan-neural-layer-native-tests COMMAND melonDS --test-vulkan-neural-layer-native)
        add_test(NAME vulkan-scanout-ordinary-layer-tests COMMAND melonDS --test-vulkan-scanout-ordinary-layers)
        set_tests_properties(vulkan-scanout-ordinary-layer-tests PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 180)
        set_tests_properties(vulkan-neural-layer-native-tests PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 300)
        add_test(NAME vulkan-wide-obj-reconstruction-tests COMMAND melonDS --test-vulkan-wide-obj-reconstruction)
        add_test(NAME vulkan-wide-connected-obj-tests COMMAND melonDS --test-vulkan-wide-connected-obj)
        add_test(NAME vulkan-wide-connected-obj-native-tests COMMAND melonDS --test-vulkan-wide-connected-obj-native)
        set_tests_properties(vulkan-wide-obj-reconstruction-tests vulkan-wide-connected-obj-tests vulkan-wide-connected-obj-native-tests
            PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 300)
        target_sources(melonDS PRIVATE "${CMAKE_SOURCE_DIR}/test/renderer/VulkanArtworkModelTests.cpp")
        set_property(SOURCE "${CMAKE_SOURCE_DIR}/test/renderer/VulkanArtworkModelTests.cpp" APPEND PROPERTY
            COMPILE_DEFINITIONS VULKAN_TEST_SHADER_DIR="${CMAKE_SOURCE_DIR}/src/OpenGL_shaders")
        add_test(NAME vulkan-xbrz-bg-native-tests COMMAND melonDS --test-vulkan-xbrz-bg-native)
        add_test(NAME vulkan-xbrz-obj-native-tests COMMAND melonDS --test-vulkan-xbrz-obj-native)
        set_tests_properties(vulkan-xbrz-bg-native-tests vulkan-xbrz-obj-native-tests PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 300)
        add_test(NAME vulkan-spline-bg-native-tests COMMAND melonDS --test-vulkan-spline-bg-native)
        set_tests_properties(vulkan-spline-bg-native-tests PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 180)
        add_test(NAME vulkan-spline-obj-mask-native-tests COMMAND melonDS --test-vulkan-spline-obj-mask-native)
        add_test(NAME vulkan-spline-bg-mask-native-tests COMMAND melonDS --test-vulkan-spline-bg-mask-native)
        set_tests_properties(vulkan-spline-obj-mask-native-tests vulkan-spline-bg-mask-native-tests PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 180)
        add_test(NAME vulkan-obj-supersampling-tests COMMAND melonDS --test-vulkan-obj-supersampling)
        set_tests_properties(vulkan-obj-supersampling-tests PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 180)
        add_test(NAME vulkan-shared-bg-settings-tests COMMAND melonDS --test-vulkan-shared-bg-settings)
        add_test(NAME vulkan-shared-cached-bg-settings-tests COMMAND melonDS --test-vulkan-shared-cached-bg-settings)
        set_tests_properties(vulkan-shared-bg-settings-tests vulkan-shared-cached-bg-settings-tests PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 240)
        add_test(NAME vulkan-shared-cached-artwork-settings-tests COMMAND melonDS --test-vulkan-shared-cached-artwork-settings)
        set_tests_properties(vulkan-shared-cached-artwork-settings-tests PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 240)
        add_test(NAME vulkan-shared-artwork-settings-tests COMMAND melonDS --test-vulkan-shared-artwork-settings)
        set_tests_properties(vulkan-shared-artwork-settings-tests PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 240)
        add_test(NAME vulkan-shared-high-scale-artwork-settings-tests COMMAND melonDS --test-vulkan-shared-high-scale-artwork-settings)
        set_tests_properties(vulkan-shared-high-scale-artwork-settings-tests PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 600)
        add_test(NAME vulkan-hybrid-high-scale-tests COMMAND melonDS --test-vulkan-hybrid-high-scale)
        set_tests_properties(vulkan-hybrid-high-scale-tests PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 240)
        add_test(NAME vulkan-hybrid-late-ordinary-tests COMMAND melonDS --test-vulkan-hybrid-late-ordinary)
        add_test(NAME vulkan-overlay-tests COMMAND melonDS --test-vulkan-overlay)
        add_test(NAME vulkan-overlay-settings-tests COMMAND melonDS --test-vulkan-overlay-settings)
        set_tests_properties(vulkan-overlay-settings-tests PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 240)
        set_tests_properties(vulkan-overlay-tests PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 240)
        if(ENABLE_OGLRENDERER)
            add_test(NAME vulkan-overlay-debug-tint-tests COMMAND melonDS --test-vulkan-overlay-debug-tint)
            set_tests_properties(vulkan-overlay-debug-tint-tests PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 180)
            add_test(NAME vulkan-raw-underlay-tests COMMAND melonDS --test-vulkan-raw-underlay)
            set_tests_properties(vulkan-raw-underlay-tests PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 300)
        endif()
        add_test(NAME vulkan-raw-underlay-settings-tests COMMAND melonDS --test-vulkan-raw-underlay-settings)
        set_tests_properties(vulkan-raw-underlay-settings-tests PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 480)
        set_tests_properties(vulkan-hybrid-late-ordinary-tests PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 180)
        add_test(NAME vulkan-resolved-obj-tests COMMAND melonDS --test-vulkan-resolved-obj)
        set_tests_properties(vulkan-resolved-obj-tests PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 300)
        add_test(NAME vulkan-resolved-obj-scene-tests COMMAND melonDS --test-vulkan-resolved-obj-scene)
        add_test(NAME vulkan-resolved-obj-background-blend-tests COMMAND melonDS --test-vulkan-resolved-obj-background-blend)
        set_tests_properties(vulkan-resolved-obj-background-blend-tests PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 180)
        add_test(NAME vulkan-resolved-obj-effects-tests COMMAND melonDS --test-vulkan-resolved-obj-effects)
        set_tests_properties(vulkan-resolved-obj-effects-tests PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 240)
        set_tests_properties(vulkan-resolved-obj-scene-tests PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 180)
        add_test(NAME vulkan-masked-edge-smoothing-tests COMMAND melonDS --test-vulkan-masked-edge-smoothing)
        add_test(NAME vulkan-combined-edge-smoothing-tests COMMAND melonDS --test-vulkan-combined-edge-smoothing)
        set_tests_properties(vulkan-combined-edge-smoothing-tests PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 300)
        add_test(NAME vulkan-affine-bg-edge-smoothing-tests COMMAND melonDS --test-vulkan-affine-bg-edge-smoothing)
        set_tests_properties(vulkan-affine-bg-edge-smoothing-tests PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 180)
        add_test(NAME vulkan-masked-bg-smoothing-tests COMMAND melonDS --test-vulkan-masked-bg-smoothing)
        add_test(NAME vulkan-complete-native-stack-tests COMMAND melonDS --test-vulkan-complete-native-stack)
        add_test(NAME vulkan-hybrid-clean-legacy-tests COMMAND melonDS --test-vulkan-hybrid-clean-legacy)
        add_test(NAME vulkan-native-3d-producer-settings-tests COMMAND melonDS --test-vulkan-native-3d-producer-settings)
        set_tests_properties(vulkan-native-3d-producer-settings-tests PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 600)
        add_test(NAME vulkan-shared-live-obj-settings-tests COMMAND melonDS --test-vulkan-shared-live-obj-settings)
        set_tests_properties(vulkan-shared-live-obj-settings-tests PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 420)
        add_test(NAME vulkan-highres-scene-settings-tests COMMAND melonDS --test-vulkan-highres-scene-settings)
        set_tests_properties(vulkan-highres-scene-settings-tests PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 300)
        add_test(NAME vulkan-highres-live-settings-tests COMMAND melonDS --test-vulkan-highres-live-settings)
        set_tests_properties(vulkan-highres-live-settings-tests PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 420)
        add_test(NAME vulkan-material-obj-composition-tests COMMAND melonDS --test-vulkan-material-obj-composition)
        set_tests_properties(vulkan-material-obj-composition-tests PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 300)
        add_test(NAME vulkan-hybrid-material-settings-tests COMMAND melonDS --test-vulkan-hybrid-material-settings)
        set_tests_properties(vulkan-hybrid-material-settings-tests PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 600)
        add_test(NAME vulkan-bitmap-obj-stack-tests COMMAND melonDS --test-vulkan-bitmap-obj-stack)
        set_tests_properties(vulkan-bitmap-obj-stack-tests PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 180)
        add_test(NAME vulkan-scanout-bitmap-obj-stack-tests COMMAND melonDS --test-vulkan-scanout-bitmap-obj-stack)
        set_tests_properties(vulkan-scanout-bitmap-obj-stack-tests PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 180)
        add_test(NAME vulkan-captured-ui-settings-tests COMMAND melonDS --test-vulkan-captured-ui-settings)
        add_test(NAME vulkan-scanout-captured-ui-settings-tests COMMAND melonDS --test-vulkan-scanout-captured-ui-settings)
        set_tests_properties(vulkan-scanout-captured-ui-settings-tests PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 180)
        set_tests_properties(vulkan-captured-ui-settings-tests PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 480)
        add_test(NAME vulkan-captured-ui-transport-tests COMMAND melonDS --test-vulkan-captured-ui-transport)
        set_tests_properties(vulkan-captured-ui-transport-tests PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 300)
        add_test(NAME vulkan-captured-obj-ui-settings-tests COMMAND melonDS --test-vulkan-captured-obj-ui-settings)
        add_test(NAME vulkan-scanout-captured-obj-ui-settings-tests COMMAND melonDS --test-vulkan-scanout-captured-obj-ui-settings)
        set_tests_properties(vulkan-scanout-captured-obj-ui-settings-tests PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 180)
        set_tests_properties(vulkan-captured-obj-ui-settings-tests PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 480)
        add_test(NAME vulkan-captured-obj-ui-transport-tests COMMAND melonDS --test-vulkan-captured-obj-ui-transport)
        set_tests_properties(vulkan-captured-obj-ui-transport-tests PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 300)
        add_test(NAME vulkan-hybrid-premultiplied-blend-settings-tests COMMAND melonDS --test-vulkan-hybrid-premultiplied-blend-settings)
        set_tests_properties(vulkan-hybrid-premultiplied-blend-settings-tests PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 240)
        add_test(NAME vulkan-resolved-obj-live-scene-tests COMMAND melonDS --test-vulkan-resolved-obj-live-scene)
        set_tests_properties(vulkan-resolved-obj-live-scene-tests PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 180)
        add_test(NAME vulkan-native-stack-settings-tests COMMAND melonDS --test-vulkan-native-stack-settings)
        set_tests_properties(vulkan-native-stack-settings-tests PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 300)
        add_test(NAME vulkan-native-foreground-settings-tests COMMAND melonDS --test-vulkan-native-foreground-settings)
        set_tests_properties(vulkan-native-foreground-settings-tests PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 300)
        add_test(NAME vulkan-clean-legacy-settings-tests COMMAND melonDS --test-vulkan-clean-legacy-settings)
        set_tests_properties(vulkan-clean-legacy-settings-tests PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 240)
        set_tests_properties(vulkan-hybrid-clean-legacy-tests PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 240)
        set_tests_properties(vulkan-complete-native-stack-tests PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 300)
        set_tests_properties(vulkan-masked-bg-smoothing-tests PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 180)
        set_tests_properties(vulkan-masked-edge-smoothing-tests PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 180)
        add_test(NAME vulkan-shared-mixed-artwork-settings-tests COMMAND melonDS --test-vulkan-shared-mixed-artwork-settings)
        add_test(NAME vulkan-shared-ordinary-bg-settings-tests COMMAND melonDS --test-vulkan-shared-ordinary-bg-settings)
        add_test(NAME vulkan-shared-ordinary-nnedi-settings-tests COMMAND melonDS --test-vulkan-shared-ordinary-nnedi-settings)
        set_tests_properties(vulkan-shared-ordinary-nnedi-settings-tests PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 300)
        set_tests_properties(vulkan-shared-mixed-artwork-settings-tests vulkan-shared-ordinary-bg-settings-tests PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 240)
        add_test(NAME vulkan-premultiplied-obj-tests COMMAND melonDS --test-vulkan-premultiplied-obj)
        add_test(NAME vulkan-premultiplied-bg-tests COMMAND melonDS --test-vulkan-premultiplied-bg)
        set_tests_properties(vulkan-premultiplied-obj-tests vulkan-premultiplied-bg-tests PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 240)
        add_test(NAME vulkan-premultiplied-obj-fractional-tests COMMAND melonDS --test-vulkan-premultiplied-obj-fractional)
        set_tests_properties(vulkan-premultiplied-obj-fractional-tests PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 180)
        add_test(NAME vulkan-shared-premultiplied-artwork-settings-tests COMMAND melonDS --test-vulkan-shared-premultiplied-artwork-settings)
        add_test(NAME vulkan-shared-premultiplied-bg-settings-tests COMMAND melonDS --test-vulkan-shared-premultiplied-bg-settings)
        set_tests_properties(vulkan-shared-premultiplied-artwork-settings-tests vulkan-shared-premultiplied-bg-settings-tests PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 240)
        add_test(NAME vulkan-premultiplied-artwork-tests COMMAND melonDS --test-vulkan-premultiplied-artwork)
        set_tests_properties(vulkan-premultiplied-artwork-tests PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 180)
        add_test(NAME vulkan-native-artwork-rgb-tests COMMAND melonDS --test-vulkan-native-artwork-rgb)
        add_test(NAME vulkan-bg-rgb-role-tests COMMAND melonDS --test-vulkan-bg-rgb-roles)
        set_tests_properties(vulkan-bg-rgb-role-tests PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 240)
        add_test(NAME vulkan-shared-bg-blend-ordinary-settings-tests COMMAND melonDS --test-vulkan-shared-bg-blend-ordinary-settings)
        set_tests_properties(vulkan-shared-bg-blend-ordinary-settings-tests PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 240)
        add_test(NAME vulkan-shared-affine-bg-edge-settings-tests COMMAND melonDS --test-vulkan-shared-affine-bg-edge-settings)
        set_tests_properties(vulkan-shared-affine-bg-edge-settings-tests PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 360)
        add_test(NAME vulkan-shared-companion-text-settings-tests COMMAND melonDS --test-vulkan-shared-companion-text-settings)
        set_tests_properties(vulkan-shared-companion-text-settings-tests PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 240)
        set_tests_properties(vulkan-native-artwork-rgb-tests PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 180)
        add_test(NAME vulkan-simple-mask-tests COMMAND melonDS --test-vulkan-simple-masks)
        add_test(NAME vulkan-simple-obj-mask-tests COMMAND melonDS --test-vulkan-simple-obj-masks)
        add_test(NAME vulkan-simple-obj-mask-native-tests COMMAND melonDS --test-vulkan-simple-obj-mask-native)
        add_test(NAME vulkan-simple-bg-mask-native-tests COMMAND melonDS --test-vulkan-simple-bg-mask-native)
        set_tests_properties(vulkan-simple-mask-tests vulkan-simple-obj-mask-tests vulkan-simple-obj-mask-native-tests vulkan-simple-bg-mask-native-tests PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 240)
        add_test(NAME vulkan-spline-mask-tests COMMAND melonDS --test-vulkan-spline-masks)
        add_test(NAME vulkan-spline-obj-mask-tests COMMAND melonDS --test-vulkan-spline-obj-masks)
        set_tests_properties(vulkan-spline-mask-tests vulkan-spline-obj-mask-tests PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 300)
        add_test(NAME vulkan-spline-artwork-tests COMMAND melonDS --test-vulkan-spline-artwork)
        set_tests_properties(vulkan-spline-artwork-tests PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 300)
        add_test(NAME vulkan-xbrz-artwork-tests COMMAND melonDS --test-vulkan-xbrz-artwork)
        add_test(NAME vulkan-spline-obj-native-tests COMMAND melonDS --test-vulkan-spline-obj-native)
        set_tests_properties(vulkan-spline-obj-native-tests PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 180)
        add_test(NAME vulkan-spline-obj-tests COMMAND melonDS --test-vulkan-spline-obj)
        set_tests_properties(vulkan-spline-obj-tests PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 300)
        add_test(NAME vulkan-xbrz-obj-tests COMMAND melonDS --test-vulkan-xbrz-obj)
        set_tests_properties(vulkan-xbrz-artwork-tests vulkan-xbrz-obj-tests PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 300)
        foreach(mask_fixture bg-mask bg-mask-fractional text-mask text-mask-fractional obj-mask obj-mask-fractional large-obj-mask large-obj-mask-fractional)
            add_test(NAME vulkan-xbrz-${mask_fixture}-native-tests COMMAND melonDS --test-vulkan-xbrz-${mask_fixture}-native)
            set_tests_properties(vulkan-xbrz-${mask_fixture}-native-tests PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 300)
        endforeach()
        add_test(NAME vulkan-xbrz-obj-mask-fractional-tests COMMAND melonDS --test-vulkan-xbrz-obj-mask-fractional)
        set_tests_properties(vulkan-xbrz-obj-mask-fractional-tests PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 300)
        add_test(NAME vulkan-xbrz-mask-tests COMMAND melonDS --test-vulkan-xbrz-masks)
        add_test(NAME vulkan-xbrz-obj-mask-tests COMMAND melonDS --test-vulkan-xbrz-obj-masks)
        set_tests_properties(vulkan-xbrz-mask-tests vulkan-xbrz-obj-mask-tests PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 300)
        add_test(NAME vulkan-artwork-model-tests COMMAND melonDS --test-vulkan-artwork-models)
        set_tests_properties(vulkan-artwork-model-tests PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 300)
        target_sources(melonDS PRIVATE "${CMAKE_SOURCE_DIR}/test/renderer/VulkanBGFractionalTests.cpp")
        add_test(NAME vulkan-bg-neural-mask-native-tests COMMAND melonDS --test-vulkan-bg-neural-mask-native)
        set_tests_properties(vulkan-bg-neural-mask-native-tests PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 300)
        add_test(NAME vulkan-bg-fractional-native-tests COMMAND melonDS --test-vulkan-bg-fractional-native)
        target_sources(melonDS PRIVATE "${CMAKE_SOURCE_DIR}/test/renderer/VulkanResolvedBlendNativeTests.cpp")
        add_test(NAME vulkan-backdrop-native-tests COMMAND melonDS --test-vulkan-backdrop-native)
        add_test(NAME vulkan-combined-fractional-native-tests COMMAND melonDS --test-vulkan-combined-fractional-native)
        set_tests_properties(vulkan-backdrop-native-tests vulkan-combined-fractional-native-tests PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 300)
        add_test(NAME vulkan-resolved-bg-blend-native-tests COMMAND melonDS --test-vulkan-resolved-bg-blend-native)
        set_tests_properties(vulkan-resolved-bg-blend-native-tests PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 300)
        set_tests_properties(vulkan-bg-fractional-native-tests PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 300)
        add_test(NAME vulkan-xbrz-bg-mask-placement-tests COMMAND melonDS --test-vulkan-xbrz-bg-mask-placement)
        set_tests_properties(vulkan-xbrz-bg-mask-placement-tests PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 300)
        add_test(NAME vulkan-cached-bg-placement-tests COMMAND melonDS --test-vulkan-cached-bg-placement)
        set_tests_properties(vulkan-cached-bg-placement-tests PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 300)
        add_test(NAME vulkan-cached-bg-scale-tests COMMAND melonDS --test-vulkan-cached-bg-scale)
        set_tests_properties(vulkan-cached-bg-scale-tests PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 300)
        add_test(NAME vulkan-bg-fractional-tests COMMAND melonDS --test-vulkan-bg-fractional)
        add_test(NAME vulkan-cached-obj-scale-tests COMMAND melonDS --test-vulkan-cached-obj-scale)
        set_tests_properties(vulkan-cached-obj-scale-tests PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 300)
        add_test(NAME vulkan-obj-fractional-tests COMMAND melonDS --test-vulkan-obj-fractional)
        add_test(NAME vulkan-backdrop-preparation-tests COMMAND melonDS --test-vulkan-backdrop-preparation)
        add_test(NAME vulkan-backdrop-cache-tests COMMAND melonDS --test-vulkan-backdrop-cache)
        add_test(NAME vulkan-backdrop-scene-tests COMMAND melonDS --test-vulkan-backdrop-scenes)
        set_tests_properties(vulkan-backdrop-scene-tests PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 300)
        set_tests_properties(vulkan-backdrop-cache-tests PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 300)
        set_tests_properties(vulkan-backdrop-preparation-tests PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 60)
        add_test(NAME vulkan-obj-fractional-native-tests COMMAND melonDS --test-vulkan-obj-fractional-native)
        set_tests_properties(vulkan-obj-fractional-native-tests PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 300)
        set_tests_properties(vulkan-obj-fractional-tests PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 300)
        set_tests_properties(vulkan-bg-fractional-tests PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 300)
        add_test(NAME vulkan-bg-mask-tests COMMAND melonDS --test-vulkan-bg-mask)
        set_tests_properties(vulkan-bg-mask-tests PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 300)
        add_test(NAME vulkan-bg-reconstruction-tests COMMAND melonDS --test-vulkan-bg-reconstruction)
        set_tests_properties(vulkan-bg-reconstruction-tests PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 300)
        set_tests_properties(vulkan-obj-reconstruction-tests PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 300)
        add_test(NAME vulkan-obj-reconstruction-native-tests COMMAND melonDS --test-vulkan-obj-reconstruction-native)
        set_tests_properties(vulkan-obj-reconstruction-native-tests PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 300)
        add_test(NAME vulkan-layers-tests COMMAND melonDS --test-vulkan-layers)
        add_test(NAME vulkan-obj-mosaic-tests COMMAND melonDS --test-vulkan-obj-mosaic)
        set_tests_properties(vulkan-obj-mosaic-tests PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 180)
        add_test(NAME vulkan-obj-window-tests COMMAND melonDS --test-vulkan-obj-window)
        set_tests_properties(vulkan-obj-window-tests PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 180)
        add_test(NAME vulkan-texture-inset-tests COMMAND melonDS --test-vulkan-texture-inset)
        set_tests_properties(vulkan-texture-inset-tests PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 180)
        add_test(NAME vulkan-texture-mips-tests COMMAND melonDS --test-vulkan-texture-mips)
        set_tests_properties(vulkan-texture-mips-tests PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 300)
        add_test(NAME vulkan-native-alpha-mip-tests COMMAND melonDS --test-vulkan-native-alpha-mips)
        set_tests_properties(vulkan-native-alpha-mip-tests PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 180)
        add_test(NAME vulkan-scaled-alpha-mip-tests COMMAND melonDS --test-vulkan-scaled-alpha-mips)
        set_tests_properties(vulkan-scaled-alpha-mip-tests PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 300)
        add_test(NAME vulkan-atlas-crop-tests COMMAND melonDS --test-vulkan-atlas-crops)
        set_tests_properties(vulkan-atlas-crop-tests PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 300)
        add_test(NAME vulkan-connected-texture-tests COMMAND melonDS --test-vulkan-connected-textures)
        set_tests_properties(vulkan-connected-texture-tests PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 300)
        foreach(af_mode IN ITEMS manual hardware)
            add_test(NAME vulkan-${af_mode}-af-tests COMMAND melonDS --test-vulkan-${af_mode}-af)
            set_tests_properties(vulkan-${af_mode}-af-tests PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 600)
        endforeach()
        add_test(NAME vulkan-texture-margin-tests COMMAND melonDS --test-vulkan-texture-margins)
        set_tests_properties(vulkan-texture-margin-tests PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 300)
        add_test(NAME vulkan-source-mip-no-alpha-tests COMMAND melonDS --test-vulkan-source-mips-no-alpha)
        set_tests_properties(vulkan-source-mip-no-alpha-tests PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 300)
        add_test(NAME vulkan-source-mip-tests COMMAND melonDS --test-vulkan-source-mips)
        add_test(NAME vulkan-source-mip-overrides-tests COMMAND melonDS --test-vulkan-source-mip-overrides)
        add_test(NAME vulkan-cropped-source-mip-tests COMMAND melonDS --test-vulkan-cropped-source-mips)
        add_test(NAME vulkan-many-atlas-variants-tests COMMAND melonDS --test-vulkan-many-atlas-variants)
        add_test(NAME vulkan-native-texture-filter-tests COMMAND melonDS --test-vulkan-native-texture-filter)
        add_test(NAME vulkan-legacy-texture-alpha-tests COMMAND melonDS --test-vulkan-legacy-texture-alpha)
        add_test(NAME vulkan-legacy-alpha-mip-fallback-tests COMMAND melonDS --test-vulkan-legacy-alpha-mip-fallback)
        add_test(NAME vulkan-legacy-source-mip-fallback-tests COMMAND melonDS --test-vulkan-legacy-source-mip-fallback)
        set_tests_properties(vulkan-legacy-alpha-mip-fallback-tests vulkan-legacy-source-mip-fallback-tests PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 300)
        add_test(NAME vulkan-legacy-connected-texture-tests COMMAND melonDS --test-vulkan-legacy-connected-textures)
        set_tests_properties(vulkan-legacy-connected-texture-tests PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 300)
        set_tests_properties(vulkan-legacy-texture-alpha-tests PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 300)
        set_tests_properties(vulkan-native-texture-filter-tests PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 300)
        set_tests_properties(vulkan-many-atlas-variants-tests PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 300)
        set_tests_properties(vulkan-cropped-source-mip-tests PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 300)
        set_tests_properties(vulkan-source-mip-overrides-tests PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 300)
        set_tests_properties(vulkan-source-mip-tests PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 300)
        add_test(NAME vulkan-texture-unpadded-model-tests COMMAND melonDS --test-vulkan-texture-unpadded-models)
        set_tests_properties(vulkan-texture-unpadded-model-tests PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 300)
        add_test(NAME vulkan-obj-source-tests COMMAND melonDS --test-vulkan-obj-sources)
        add_test(NAME vulkan-filtered-obj-tests COMMAND melonDS --test-vulkan-filtered-obj)
        set_tests_properties(vulkan-filtered-obj-tests PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 180)
        add_test(NAME vulkan-filtered-obj-native-tests COMMAND melonDS --test-vulkan-filtered-obj-native)
        set_tests_properties(vulkan-filtered-obj-native-tests PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 120)
        add_test(NAME vulkan-large-connected-obj-tests COMMAND melonDS --test-vulkan-large-connected-obj)
        add_test(NAME vulkan-large-obj-reconstruction-tests COMMAND melonDS --test-vulkan-large-obj-reconstruction)
        add_test(NAME vulkan-large-neural-obj-native-tests COMMAND melonDS --test-vulkan-large-neural-obj-native)
        add_test(NAME vulkan-large-square-obj-tests COMMAND melonDS --test-vulkan-large-square-obj)
        add_test(NAME vulkan-artwork-revision-reuse-tests COMMAND melonDS --test-vulkan-artwork-revision-reuse)
        set_tests_properties(vulkan-artwork-revision-reuse-tests PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 120)
        add_test(NAME vulkan-large-square-obj-native-tests COMMAND melonDS --test-vulkan-large-square-obj-native)
        set_tests_properties(vulkan-large-square-obj-tests vulkan-large-square-obj-native-tests PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 300)
        set_tests_properties(vulkan-large-obj-reconstruction-tests vulkan-large-neural-obj-native-tests PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 300)
        add_test(NAME vulkan-joined-fractional-tests COMMAND melonDS --test-vulkan-joined-fractional)
        set_tests_properties(vulkan-joined-fractional-tests PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 300)
        add_test(NAME vulkan-large-connected-obj-native-tests COMMAND melonDS --test-vulkan-large-connected-obj-native)
        set_tests_properties(vulkan-large-connected-obj-tests vulkan-large-connected-obj-native-tests PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 300)
        add_test(NAME vulkan-connected-obj-tests COMMAND melonDS --test-vulkan-connected-obj)
        add_test(NAME vulkan-connected-obj-native-tests COMMAND melonDS --test-vulkan-connected-obj-native)
        set_tests_properties(vulkan-connected-obj-tests vulkan-connected-obj-native-tests PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 300)
        add_test(NAME vulkan-sprite-assemblies-tests COMMAND melonDS --test-vulkan-sprite-assemblies)
        add_test(NAME vulkan-sprite-assemblies-native-tests COMMAND melonDS --test-vulkan-sprite-assemblies-native)
        set_tests_properties(vulkan-sprite-assemblies-tests vulkan-sprite-assemblies-native-tests PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 300)
        add_test(NAME vulkan-nested-obj-tests COMMAND melonDS --test-vulkan-nested-obj)
        set_tests_properties(vulkan-nested-obj-tests PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 300)
        add_test(NAME vulkan-bitmap-tests COMMAND melonDS --test-vulkan-bitmaps)
        add_test(NAME vulkan-text-bg-tests COMMAND melonDS --test-vulkan-text-bg)
        set_tests_properties(vulkan-text-bg-tests PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 180)
        add_test(NAME vulkan-connected-bg-tests COMMAND melonDS --test-vulkan-connected-bg)
        set_tests_properties(vulkan-connected-bg-tests PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 180)
        add_test(NAME vulkan-text-bg-native-tests COMMAND melonDS --test-vulkan-text-bg-native)
        set_tests_properties(vulkan-text-bg-native-tests PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 180)
        if (ENABLE_OGLRENDERER)
            add_test(NAME vulkan-filtered-bg-tests COMMAND melonDS --test-vulkan-filtered-bg)
            set_tests_properties(vulkan-filtered-bg-tests PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 300)
        endif()
        add_test(NAME vulkan-bitmap-native-tests COMMAND melonDS --test-vulkan-bitmap-native)
        add_test(NAME vulkan-filtered-bg-native-tests COMMAND melonDS --test-vulkan-filtered-bg-native)
        set_tests_properties(vulkan-filtered-bg-native-tests PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 180)
        add_test(NAME vulkan-large-bitmap-native-tests COMMAND melonDS --test-vulkan-large-bitmap-native)
        add_test(NAME vulkan-tiled-bg-native-tests COMMAND melonDS --test-vulkan-tiled-bg-native)
        add_test(NAME vulkan-obj-timing-tests COMMAND melonDS --test-vulkan-obj-timing)
        target_sources(melonDS PRIVATE "${CMAKE_SOURCE_DIR}/test/renderer/VulkanDynamicCuNNyTests.cpp" "${CMAKE_SOURCE_DIR}/test/renderer/VulkanTextureModelTests.cpp")
        add_test(NAME vulkan-dynamic-cunny-tests COMMAND melonDS --test-vulkan-dynamic-cunny)
        if (TARGET vulkan-shader-pack)
            set_property(SOURCE "${CMAKE_SOURCE_DIR}/test/renderer/VulkanTextureModelTests.cpp" APPEND PROPERTY
                COMPILE_DEFINITIONS VULKAN_TEST_SHADER_PACK)
        endif()
        add_test(NAME vulkan-texture-model-tests COMMAND melonDS --test-vulkan-texture-models)
        target_sources(melonDS PRIVATE "${CMAKE_SOURCE_DIR}/test/renderer/VulkanScalarAlphaTests.cpp")
        add_test(NAME vulkan-scalar-alpha-tests COMMAND melonDS --test-vulkan-scalar-alpha)
        set_tests_properties(vulkan-scalar-alpha-tests PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 300)
        add_test(NAME vulkan-texture-neural-alpha-tests COMMAND melonDS --test-vulkan-texture-neural-alpha)
        add_test(NAME vulkan-texture-neural-alpha-cache-tests COMMAND melonDS --test-vulkan-texture-neural-alpha-cache)
        set_tests_properties(vulkan-texture-neural-alpha-tests vulkan-texture-neural-alpha-cache-tests PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 300)
        add_test(NAME vulkan-texture-xbrz-material-alpha-tests COMMAND melonDS --test-vulkan-texture-xbrz-alpha)
        add_test(NAME vulkan-texture-xbrz-alpha-cache-tests COMMAND melonDS --test-vulkan-texture-xbrz-alpha-cache)
        set_tests_properties(vulkan-texture-xbrz-material-alpha-tests vulkan-texture-xbrz-alpha-cache-tests PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 300)
        add_test(NAME vulkan-texture-alpha-cache-tests COMMAND melonDS --test-vulkan-texture-alpha-cache)
        set_tests_properties(vulkan-texture-alpha-cache-tests PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 300)
        add_test(NAME vulkan-texture-spline-alpha-tests COMMAND melonDS --test-vulkan-texture-spline-alpha)
        set_tests_properties(vulkan-texture-spline-alpha-tests PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 300)
        add_test(NAME vulkan-texture-model-cache-tests COMMAND melonDS --test-vulkan-texture-model-cache)
        set_tests_properties(vulkan-dynamic-cunny-tests vulkan-texture-model-tests vulkan-texture-model-cache-tests PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 300)
        add_test(NAME vulkan-texture-cache-tests COMMAND melonDS --test-vulkan-texture-cache)
        add_test(NAME vulkan-capture-input-lifetime-tests COMMAND melonDS --test-vulkan-capture-input-lifetime)
        set_tests_properties(vulkan-capture-input-lifetime-tests PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 120)
        target_sources(melonDS PRIVATE "${CMAKE_SOURCE_DIR}/test/renderer/VulkanDeferredTextureTests.cpp")
        target_sources(melonDS PRIVATE "${CMAKE_SOURCE_DIR}/test/renderer/VulkanTextureChangeTests.cpp")
        add_test(NAME vulkan-texture-change-tests COMMAND melonDS --test-vulkan-texture-changes)
        set_tests_properties(vulkan-texture-change-tests PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 180)
        add_test(NAME vulkan-texture-change-model-tests COMMAND melonDS --test-vulkan-texture-change-model)
        set_tests_properties(vulkan-texture-change-model-tests PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 180)
        add_test(NAME vulkan-deferred-texture-tests COMMAND melonDS --test-vulkan-deferred-textures)
        set_tests_properties(vulkan-deferred-texture-tests PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 300)
        add_test(NAME vulkan-texture-scaling-tests COMMAND melonDS --test-vulkan-texture-scaling)
        set_tests_properties(vulkan-texture-scaling-tests PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 180)
        add_test(NAME vulkan-bg-mosaic-tests COMMAND melonDS --test-vulkan-bg-mosaic)
        add_test(NAME vulkan-window-tests COMMAND melonDS --test-vulkan-window)
        target_sources(melonDS PRIVATE "${CMAKE_SOURCE_DIR}/test/renderer/VulkanWindowSharpenTests.cpp")
        target_sources(melonDS PRIVATE "${CMAKE_SOURCE_DIR}/test/renderer/VulkanWindowHistoryTests.cpp")
        set_property(SOURCE "${CMAKE_SOURCE_DIR}/test/renderer/VulkanWindowHistoryTests.cpp" APPEND PROPERTY
            COMPILE_DEFINITIONS SCREEN_SHADER_REFERENCE="${CMAKE_SOURCE_DIR}/test/renderer/reference/ScreenFS-before-shared-sharpen.glsl")
        add_test(NAME vulkan-window-history-tests COMMAND melonDS --test-vulkan-window-history)
        set_tests_properties(vulkan-window-history-tests PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 180)
        add_test(NAME vulkan-window-combined-effects-tests COMMAND melonDS --test-vulkan-window-combined-effects)
        set_tests_properties(vulkan-window-combined-effects-tests PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 240)
        set_property(SOURCE "${CMAKE_SOURCE_DIR}/test/renderer/VulkanWindowSharpenTests.cpp" APPEND PROPERTY
            COMPILE_DEFINITIONS SCREEN_SHADER_REFERENCE="${CMAKE_SOURCE_DIR}/test/renderer/reference/ScreenFS-before-shared-sharpen.glsl")
        add_test(NAME vulkan-window-sharpen-tests COMMAND melonDS --test-vulkan-window-sharpen)
        add_test(NAME vulkan-window-fractional-nearest-sharpen-tests COMMAND melonDS --test-vulkan-window-fractional-nearest-sharpen)
        add_test(NAME vulkan-window-fractional-sharpen-tests COMMAND melonDS --test-vulkan-window-fractional-sharpen)
        add_test(NAME vulkan-window-linear-sharpen-tests COMMAND melonDS --test-vulkan-window-linear-sharpen)
        add_test(NAME vulkan-window-encoding-tests COMMAND melonDS --test-vulkan-window-encoding)
        set_tests_properties(vulkan-window-encoding-tests PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 120)
        target_sources(melonDS PRIVATE "${CMAKE_SOURCE_DIR}/test/renderer/VulkanTexture2DTests.cpp")
        add_test(NAME vulkan-texture-2d-tests COMMAND melonDS --test-vulkan-texture-2d)
        set_tests_properties(vulkan-texture-2d-tests PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 120)
        set_tests_properties(vulkan-window-sharpen-tests vulkan-window-fractional-nearest-sharpen-tests PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 120)
        set_tests_properties(vulkan-window-linear-sharpen-tests vulkan-window-fractional-sharpen-tests PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 120)
        set_tests_properties(vulkan-raster-tests vulkan-capture-texture-tests vulkan-upscale-tests vulkan-cunny-tests vulkan-layers-tests
            vulkan-obj-source-tests vulkan-obj-timing-tests
            vulkan-bitmap-tests vulkan-bitmap-native-tests
            vulkan-texture-cache-tests
            vulkan-bg-mosaic-tests
            PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 120)
        set_tests_properties(vulkan-large-bitmap-native-tests PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 180)
        set_tests_properties(vulkan-tiled-bg-native-tests PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 300)
        set_tests_properties(vulkan-bitmap-tests PROPERTIES TIMEOUT 300)
    endif()
    if (ENABLE_OGLRENDERER)
        target_sources(melonDS PRIVATE "${CMAKE_SOURCE_DIR}/test/renderer/GLRendererLifetimeTests.cpp"
            "${CMAKE_SOURCE_DIR}/test/renderer/LCDRouteTests.cpp")
        foreach(api classic compute vulkan)
            add_test(NAME lcd-partial-${api} COMMAND melonDS --test-lcd-partial-${api})
            set_tests_properties(lcd-partial-${api} PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 120)
            add_test(NAME lcd-routes-${api} COMMAND melonDS --test-lcd-routes-${api})
            set_tests_properties(lcd-routes-${api} PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 120)
        endforeach()
        target_sources(melonDS PRIVATE "${CMAKE_SOURCE_DIR}/test/renderer/ScreenShaderTests.cpp")
        set_property(SOURCE "${CMAKE_SOURCE_DIR}/test/renderer/ScreenShaderTests.cpp" APPEND PROPERTY
            COMPILE_DEFINITIONS SCREEN_SHADER_REFERENCE="${CMAKE_SOURCE_DIR}/test/renderer/reference/ScreenFS-before-shared-sharpen.glsl")
        target_compile_definitions(melonDS PRIVATE BUILD_GL_LIFETIME_TESTS)
        add_test(NAME gl-renderer-lifetime-tests COMMAND melonDS --test-gl-lifetime)
        add_test(NAME checkpoint-feedback-tests COMMAND melonDS --test-checkpoint-feedback)
        add_test(NAME gl-screen-shader-tests COMMAND melonDS --test-gl-screen-shader)
        set_tests_properties(gl-screen-shader-tests PROPERTIES TIMEOUT 60)
    endif()
    add_executable(widescreen-capture-tests
        "${CMAKE_SOURCE_DIR}/test/renderer/WidescreenCaptureTests.cpp" ../glad/glad.c)
    target_compile_definitions(widescreen-capture-tests PRIVATE
        FINAL_PASS_VERTEX_SHADER="${CMAKE_SOURCE_DIR}/src/OpenGL_shaders/FinalPassVS.glsl")
    target_include_directories(widescreen-capture-tests PRIVATE
        "${CMAKE_SOURCE_DIR}/src" "${CMAKE_SOURCE_DIR}/src/frontend")
    target_link_libraries(widescreen-capture-tests PRIVATE ${QT_LINK_LIBS})
    add_test(NAME widescreen-capture-tests COMMAND widescreen-capture-tests)
    add_executable(rectangular-widescreen-tests
        "${CMAKE_SOURCE_DIR}/test/renderer/RectangularWidescreenTests.cpp" ../glad/glad.c)
    target_include_directories(rectangular-widescreen-tests PRIVATE
        "${CMAKE_SOURCE_DIR}/src" "${CMAKE_SOURCE_DIR}/src/frontend")
    target_link_libraries(rectangular-widescreen-tests PRIVATE ${QT_LINK_LIBS})
    add_test(NAME rectangular-widescreen-tests COMMAND rectangular-widescreen-tests)
    add_test(NAME rectangular-corner-negative-control COMMAND rectangular-widescreen-tests --broken-corner)
    set_tests_properties(rectangular-corner-negative-control PROPERTIES WILL_FAIL TRUE)
    add_test(NAME rectangular-repair-metadata-negative-control COMMAND rectangular-widescreen-tests --broken-repair-metadata)
    set_tests_properties(rectangular-repair-metadata-negative-control PROPERTIES WILL_FAIL TRUE)
    add_executable(screen-capture-tests
        "${CMAKE_SOURCE_DIR}/test/renderer/ScreenCaptureTests.cpp"
        ScreenCapture.cpp ../glad/glad.c)
    target_include_directories(screen-capture-tests PRIVATE
        "${CMAKE_SOURCE_DIR}/src" "${CMAKE_SOURCE_DIR}/src/frontend" "${CMAKE_CURRENT_SOURCE_DIR}")
    target_link_libraries(screen-capture-tests PRIVATE ${QT_LINK_LIBS})
    add_test(NAME screen-capture-tests COMMAND screen-capture-tests)
    add_executable(compute-dispatch-tests "${CMAKE_SOURCE_DIR}/test/renderer/ComputeDispatchTests.cpp")
    target_link_libraries(compute-dispatch-tests PRIVATE ${QT_LINK_LIBS})
    add_test(NAME compute-dispatch-tests COMMAND compute-dispatch-tests)
    add_test(NAME compute-dispatch-negative-control COMMAND compute-dispatch-tests --broken-index)
    set_tests_properties(compute-dispatch-negative-control PROPERTIES WILL_FAIL TRUE)
    add_executable(compute-widescreen-tests "${CMAKE_SOURCE_DIR}/test/renderer/ComputeWidescreenTests.cpp")
    target_link_libraries(compute-widescreen-tests PRIVATE ${QT_LINK_LIBS})
    add_test(NAME compute-widescreen-tests COMMAND compute-widescreen-tests)
    add_test(NAME compute-wide-center-negative-control COMMAND compute-widescreen-tests --broken-center)
    add_test(NAME compute-wide-center-y-negative-control COMMAND compute-widescreen-tests --broken-center-y)
    add_test(NAME compute-wide-padding-negative-control COMMAND compute-widescreen-tests --broken-padding)
    # A shader compile or GL context failure must never satisfy a negative control.
    set_tests_properties(compute-wide-center-negative-control compute-wide-center-y-negative-control
        PROPERTIES PASS_REGULAR_EXPRESSION "FAIL: native center is exact on both axes")
    set_tests_properties(compute-wide-padding-negative-control
        PROPERTIES PASS_REGULAR_EXPRESSION "FAIL: coarse clear tail and guard")
    add_executable(nnedi3-coverage-tests
        "${CMAKE_SOURCE_DIR}/test/renderer/NNEDI3CoverageTests.cpp"
        "${CMAKE_SOURCE_DIR}/test/renderer/NNEDI3CompositionDiagnostic.cpp"
        "${CMAKE_SOURCE_DIR}/test/renderer/TextureScaleRegionTests.cpp"
        "${CMAKE_SOURCE_DIR}/test/renderer/ScalerAlphaFusionTests.cpp")
    target_link_libraries(nnedi3-coverage-tests PRIVATE ${QT_LINK_LIBS})
    target_compile_definitions(nnedi3-coverage-tests PRIVATE SHADER_SOURCE_DIR="${CMAKE_SOURCE_DIR}/src/OpenGL_shaders")
    enable_testing()
    add_test(NAME nnedi3-coverage-tests COMMAND nnedi3-coverage-tests)
    add_test(NAME texture-scale-region-tests COMMAND nnedi3-coverage-tests --test-edge-regions)
    add_test(NAME scaler-alpha-fusion-tests COMMAND nnedi3-coverage-tests --test-scaler-alpha-fusion)
    add_test(NAME texture-scale-region-negative-control COMMAND nnedi3-coverage-tests --test-edge-regions --corrupt-edge-origin)
    set_tests_properties(texture-scale-region-negative-control PROPERTIES WILL_FAIL TRUE)
    add_test(NAME nnedi3-coverage-negative-control COMMAND nnedi3-coverage-tests --unbounded)
    set_tests_properties(nnedi3-coverage-negative-control PROPERTIES WILL_FAIL TRUE)
    add_executable(opaque-obj-assembly-tests
        "${CMAKE_SOURCE_DIR}/test/renderer/OpaqueOBJAssemblyTests.cpp"
        "${CMAKE_SOURCE_DIR}/test/renderer/ResolvedOBJMergeTests.cpp"
        "${CMAKE_SOURCE_DIR}/test/renderer/EnhancedBGSamplingTests.cpp")
    target_link_libraries(opaque-obj-assembly-tests PRIVATE ${QT_LINK_LIBS})
    target_compile_definitions(opaque-obj-assembly-tests PRIVATE SHADER_SOURCE_DIR="${CMAKE_SOURCE_DIR}/src/OpenGL_shaders")
    add_test(NAME opaque-obj-assembly-tests COMMAND opaque-obj-assembly-tests)
    add_test(NAME three-sprite-affine-stack-negative-control COMMAND opaque-obj-assembly-tests --drop-second-affine)
    set_tests_properties(three-sprite-affine-stack-negative-control PROPERTIES WILL_FAIL TRUE)
    add_test(NAME affine-ordinary-overlap-negative-control COMMAND opaque-obj-assembly-tests --drop-ordinary-under-affine)
    set_tests_properties(affine-ordinary-overlap-negative-control PROPERTIES WILL_FAIL TRUE)
    add_test(NAME presentation-coverage-rounding-negative-control COMMAND opaque-obj-assembly-tests --broken-coverage-rounding)
    set_tests_properties(presentation-coverage-rounding-negative-control PROPERTIES WILL_FAIL TRUE)
    add_test(NAME enhanced-bg-domain-negative-control COMMAND opaque-obj-assembly-tests --broken-bg-domain)
    add_test(NAME enhanced-bg-wrap-negative-control COMMAND opaque-obj-assembly-tests --broken-bg-wrap)
    set_tests_properties(enhanced-bg-domain-negative-control enhanced-bg-wrap-negative-control PROPERTIES WILL_FAIL TRUE)
    add_test(NAME resolved-obj-boundary-negative-control COMMAND opaque-obj-assembly-tests --legacy-obj-boundary)
    set_tests_properties(resolved-obj-boundary-negative-control PROPERTIES WILL_FAIL TRUE)
    add_test(NAME resolved-obj-special-boundary-negative-control COMMAND opaque-obj-assembly-tests --opaque-only-obj-boundary)
    set_tests_properties(resolved-obj-special-boundary-negative-control PROPERTIES WILL_FAIL TRUE)
    add_test(NAME opaque-obj-assembly-spline-rgb-negative-control COMMAND opaque-obj-assembly-tests --clipped-spline-rgb)
    set_tests_properties(opaque-obj-assembly-spline-rgb-negative-control PROPERTIES WILL_FAIL TRUE)
endif()

if (BUILD_DEBUG_EXPORT_TESTS)
    add_executable(debug-export-tests
        "${CMAKE_SOURCE_DIR}/test/debug-export/DebugExportTests.cpp"
        WholeScene2DDebugExport.cpp)
    target_include_directories(debug-export-tests PRIVATE "${CMAKE_SOURCE_DIR}/src" "${CMAKE_CURRENT_SOURCE_DIR}")
    target_link_libraries(debug-export-tests PRIVATE ${QT_LINK_LIBS})
    enable_testing()
    add_test(NAME debug-export-tests COMMAND debug-export-tests)
    add_test(NAME debug-export-shutdown COMMAND debug-export-tests --shutdown-test)
endif()
