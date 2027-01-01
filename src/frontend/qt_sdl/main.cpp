/*
    Copyright 2016-2026 melonDS team

    This file is part of melonDS.

    melonDS is free software: you can redistribute it and/or modify it under
    the terms of the GNU General Public License as published by the Free
    Software Foundation, either version 3 of the License, or (at your option)
    any later version.

    melonDS is distributed in the hope that it will be useful, but WITHOUT ANY
    WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS
    FOR A PARTICULAR PURPOSE. See the GNU General Public License for more details.

    You should have received a copy of the GNU General Public License along
    with melonDS. If not, see http://www.gnu.org/licenses/.
*/

#include <stdlib.h>
#include <time.h>
#include <stdio.h>
#include <string.h>

#include <optional>
#include <string>

#include <QApplication>
#include <QStyle>
#include <QMessageBox>
#include <QMenuBar>
#include <QFileDialog>
#include <QInputDialog>
#include <QPainter>
#include <QKeyEvent>
#include <QMimeData>
#include <QVector>
#include <QCommandLineParser>
#include <QStandardPaths>
#ifdef BUILD_VIDEO_SETTINGS_TESTS
#include <QTemporaryDir>
#include <QTimer>
#endif
#ifndef _WIN32
#include <QGuiApplication>
#include <QSocketNotifier>
#include <unistd.h>
#include <sys/socket.h>
#include <csignal>
#endif

#include <SDL2/SDL.h>

#include "OpenGLSupport.h"
#include "duckstation/gl/context.h"

#include "main.h"
#include "version.h"

#include "Config.h"

#include "EmuInstance.h"
#include "WideMelon.h"
#include "ArchiveUtil.h"
#include "CameraManager.h"
#include "MPInterface.h"
#include "Net.h"

#include "CLI.h"
#include "RendererTest.h"

#ifdef BUILD_VIDEO_SETTINGS_TESTS
int RunVideoSettingsTests(MainWindow* window);
#ifdef VULKANRENDERER_ENABLED
int RunVulkanWindowLifecycleTests(MainWindow* window);
#endif
#endif
#ifdef BUILD_NATIVE_CAPTURE_RENDERER_TESTS
int RunNativeCaptureRendererTests();
#ifdef VULKANRENDERER_ENABLED
int RunVulkanRasterTests(bool captureTexturesOnly);
int RunVulkanHighResolutionTests();
int RunVulkanSlowdownSettingsTests();
int RunVulkanSourceTintSettingsTests();
int RunVulkanEnhancedEngineATests();
int RunVulkanResolveSettingsTests();
int RunVulkanTextureChangeTests(bool neuralOnly=false);
int RunVulkanUpscaleTests(bool highResolution = false);
int RunVulkanCuNNyTests();
int RunVulkanOBJReconstructionTests();
int RunVulkanOBJFractionalTests();
int RunVulkanCachedOBJScaleTests();
int RunVulkanBackdropPreparationTests();
int RunVulkanBackdropCacheTests();
int RunVulkanLargeConnectedOBJTests(bool native);
int RunVulkanJoinedFractionalTests();
int RunVulkanLargeOBJReconstructionTests();
int RunVulkanLargeNeuralOBJNativeTests();
int RunVulkanLargeSquareOBJTests(bool native);
int RunVulkanArtworkRevisionReuseTests();
int RunVulkanBackdropSceneTests();
int RunVulkanOBJFractionalNativeTests();
int RunVulkanOBJModelTests();
int RunVulkanOBJNeuralMaskTests();
int RunVulkanOBJNeuralMaskNativeTests();
int RunVulkanOBJModelNativeTests();
int RunVulkanBGReconstructionTests();
int RunVulkanBGMaskTests();
int RunVulkanBGFractionalTests();
int RunVulkanCachedBGScaleTests();
int RunVulkanCachedBGPlacementTests();
int RunVulkanXBRZBGMaskPlacementTests();
int RunVulkanBGFractionalNativeTests();
int RunVulkanResolvedBlendNativeTests();
int RunVulkanBackdropNativeTests();
int RunVulkanCombinedFractionalNativeTests();
int RunVulkanBGNeuralMaskNativeTests();
int RunVulkanArtworkModelTests();
int RunVulkanTiledNativeLayerTests();
int RunVulkanNativeLayerUpscaleTests(bool strict);
int RunVulkanNativeLayerModelTests(bool strict);
int RunVulkanNative3DResolveTests(bool strict);
int RunVulkanNativeSceneTests();
int RunVulkanHybridTests(bool strict);
int RunVulkanHybridSettingsTests();
int RunVulkanPostprocessingTests();
int RunVulkanGuestCaptureTests();
int RunVulkanCaptureCompanionTests();
int RunVulkanScanoutTests();
int RunRendererClockProbe(int argc,char** argv);
int RunVulkanExpandedRasterTests();
int RunVulkanWideCutoutTests();
int RunVulkanWidePresentationTests();
int RunVulkanWideFrameIntegrationTests();
int RunVulkanOrdinaryLayerTests();
int RunVulkanNeuralLayerNativeTests();
int RunVulkanScanoutOrdinaryLayerTests();
int RunVulkanWideOBJReconstructionTests();
int RunVulkanWideConnectedOBJTests(bool native);
int RunVulkanXBRZMaskTests();
int RunVulkanXBRZOBJMaskTests();
int RunVulkanXBRZOBJMaskFractionalTests();
int RunVulkanXBRZOBJMaskNativeTests(bool,bool);
int RunVulkanXBRZArtworkTests();
int RunVulkanSplineArtworkTests();
int RunVulkanSplineMaskTests();
int RunVulkanSimpleMaskTests();
int RunVulkanNativeArtworkRGBTests();
int RunVulkanBackgroundRGBRoleTests();
int RunVulkanPremultipliedArtworkTests();
int RunVulkanPremultipliedOBJFractionalTests();
int RunVulkanPremultipliedOBJTests(bool strictBinary);
int RunVulkanPremultipliedBGTests(bool strictBinary);
int RunVulkanSharedArtworkSettingsTests(bool cachedRGB,bool background,bool premultipliedRGB=false,melonDS::u32 scale=2,bool mixed=false,bool companion=false,bool nnediRGB=false,bool bgBlendOrdinary=false,bool highRes=false,bool affineBGMask=false);
int RunVulkanHighResSceneSettingsTests();
int RunVulkanHighResLiveSettingsTests();
int RunVulkanSharedOrdinaryNNEDISettingsTests();
int RunVulkanSharedCompanionTextSettingsTests();
int RunVulkanSharedBGBlendOrdinarySettingsTests();
int RunVulkanSharedAffineBGEdgeSettingsTests();
int RunVulkanSharedHighScaleArtworkSettingsTests();
int RunVulkanResolvedOBJTests();
int RunVulkanResolvedOBJSceneTests(bool effects=false,bool backgroundBlend=false,bool live3D=false);
int RunVulkanMaskedEdgeSmoothingTests();
int RunVulkanMaskedBGSmoothingTests();
int RunVulkanCombinedEdgeSmoothingTests();
int RunVulkanAffineBGEdgeSmoothingTests();
int RunVulkanCompleteNativeStackTests();
int RunVulkanHybridCleanLegacyTests();
int RunVulkanCleanLegacySettingsTests();
int RunVulkanNativeStackSettingsTests();
int RunVulkanNativeForegroundSettingsTests();
int RunVulkanNative3DProducerSettingsTests();
int RunVulkanSharedLiveOBJSettingsTests();
int RunVulkanHybridHighScaleTests();
int RunVulkanHybridLateOrdinaryTests();
int RunVulkanOverlayTests();
int RunVulkanOverlayDebugTintTests();
int RunVulkanRawUnderlayTests(bool strict,bool singleChannel=false);
int RunVulkanRawUnderlaySettingsTests();
int RunVulkanOverlaySettingsTests();
int RunVulkanOBJSuperSamplingTests();
int RunVulkanMaterialOBJCompositionTests();
int RunVulkanHybridMaterialSettingsTests();
int RunVulkanBitmapOBJStackTests();
int RunVulkanScanoutBitmapOBJStackTests();
int RunVulkanCapturedUISettingsTests();
int RunVulkanScanoutCapturedUISettingsTests();
int RunVulkanCapturedUITransportTests();
int RunVulkanCapturedOBJUISettingsTests();
int RunVulkanScanoutCapturedOBJUISettingsTests();
int RunVulkanCapturedOBJUITransportTests();
int RunVulkanHybridPremultipliedBlendSettingsTests();
int RunVulkanSimpleOBJMaskTests();
int RunVulkanSimpleOBJMaskNativeTests();
int RunVulkanSimpleBGMaskNativeTests();
int RunVulkanSplineOBJMaskTests();
int RunVulkanSplineOBJMaskNativeTests();
int RunVulkanSplineBGMaskNativeTests();
int RunVulkanXBRZOBJTests();
int RunVulkanSplineOBJTests();
int RunVulkanSplineOBJNativeTests();
int RunVulkanXBRZBGNativeTests();
int RunVulkanXBRZBGMaskNativeTests(bool,bool);
int RunVulkanXBRZOBJNativeTests();
int RunVulkanBGContourNativeTests();
int RunVulkanBGModelNativeTests();
int RunVulkanSplineBGNativeTests();
int RunVulkanNeuralBGNativeTests();
int RunVulkanOBJReconstructionNativeTests();
int RunVulkanLayersTests();
int RunVulkanOBJSourceTests();
int RunVulkanFilteredOBJTests(bool exact = false);
int RunVulkanFilteredOBJNativeTests();
int RunVulkanConnectedOBJTests(bool native = false, bool assemblies = false);
int RunVulkanNestedOBJTests();
int BenchmarkVulkanConnectedOBJ(int mode = 0);
int RunVulkanBitmapTests();
int RunVulkanFilteredBGTests(bool fractional = false,melonDS::u32 onlyScale=0);
int RunVulkanFilteredBGNativeTests();
int RunVulkanTextBGTests(bool connectedSeams = false, bool exact = true);
int RunVulkanTextBGNativeTests();
int RunVulkanBitmapNativeTests();
int RunVulkanLargeBitmapNativeTests();
int RunVulkanTiledBGNativeTests();
int RunVulkanOBJTimingTests();
int RunVulkanOBJMosaicTests();
int RunVulkanOBJWindowTests();
int RunVulkanTextureCacheTests();
int RunVulkanCaptureInputLifetimeTests();
int RunVulkanTextureInsetTests();
int RunVulkanWindowHistoryTests(int qualification=0);
int RunVulkanWindowHistoryEncodingTests(int qualification=0);
int RunVulkanTextureMipTests(bool strictMulticolor);
int RunVulkanTextureAlphaMipTests(int mode);
int RunVulkanConnectedTextureTests(int diagnosticContextScale,bool legacy=false);
int RunVulkanDeferredTextureTests();
int RunVulkanDynamicCuNNyTests();
int RunVulkanTextureModelTests(int alphaMode=0,bool padTransparentRGB=true);
int RunVulkanTextureModelCacheTests();
int RunVulkanTextureAlphaCacheTests();
int RunVulkanTextureXbrzAlphaCacheTests();
int RunVulkanTextureNeuralAlphaCacheTests();
int RunVulkanScalarAlphaTests();
int RunVulkanTextureScalingTests(bool exact);
int RunVulkanBGMosaicTests();
int RunVulkanWindowTests();
int RunVulkanWindowIntervalTests();
int RunVulkanWindowSharpenTests(int mode=0);
int RunVulkanWindowMinificationDiagnostic();
int RunVulkanTexture2DTests();
int RunVulkanWindowEncodingTests(int mode=0);
#endif
#endif
#ifdef BUILD_GL_LIFETIME_TESTS
int RunGLRendererLifetimeTests(bool checkpointOnly);
int RunLCDRouteTests(int api, bool partial = false);
int RunGLScreenShaderTests();
#endif
#ifdef BUILD_JIT_TESTS
int RunJITRegressionTests(const char* group);
#endif

#include "Net_PCap.h"
#include "Net_Slirp.h"

using namespace melonDS;

QString* systemThemeName;


QString emuDirectory;

const int kMaxEmuInstances = 16;
EmuInstance* emuInstances[kMaxEmuInstances];

CameraManager* camManager[2];
bool camStarted[2];

std::optional<LibPCap> pcap;
Net net;


QElapsedTimer sysTimer;


void NetInit()
{
    Config::Table cfg = Config::GetGlobalTable();
    if (cfg.GetBool("LAN.DirectMode"))
    {
        if (!pcap)
            pcap = LibPCap::New();

        if (pcap)
        {
            std::string devicename = cfg.GetString("LAN.Device");
            std::unique_ptr<Net_PCap> netPcap = pcap->Open(devicename, [](const u8* data, int len) {
                net.RXEnqueue(data, len);
            });

            if (netPcap)
            {
                net.SetDriver(std::move(netPcap));
            }
        }
    }
    else
    {
        net.SetDriver(std::make_unique<Net_Slirp>([](const u8* data, int len) {
            net.RXEnqueue(data, len);
        }));
    }
}


bool createEmuInstance()
{
    int id = -1;
    for (int i = 0; i < kMaxEmuInstances; i++)
    {
        if (!emuInstances[i])
        {
            id = i;
            break;
        }
    }

    if (id == -1)
        return false;

    auto inst = new EmuInstance(id);
    emuInstances[id] = inst;

    return true;
}

void deleteEmuInstance(int id)
{
    auto inst = emuInstances[id];
    if (!inst) return;

    delete inst;
    emuInstances[id] = nullptr;
}

void deleteAllEmuInstances(int first)
{
    for (int i = first; i < kMaxEmuInstances; i++)
        deleteEmuInstance(i);
}

int numEmuInstances()
{
    int ret = 0;

    for (int i = 0; i < kMaxEmuInstances; i++)
    {
        if (emuInstances[i])
            ret++;
    }

    return ret;
}


void broadcastInstanceCommand(int cmd, QVariant& param, int sourceinst)
{
    for (int i = 0; i < kMaxEmuInstances; i++)
    {
        if (i == sourceinst) continue;
        if (!emuInstances[i]) continue;

        emuInstances[i]->handleCommand(cmd, param);
    }
}


void pathInit()
{
    // First, check for the portable directory next to the executable.
    QString appdirpath = QCoreApplication::applicationDirPath();
    QString portablepath = appdirpath + QDir::separator() + "portable";

#if defined(__APPLE__)
    // On Apple platforms we may need to navigate outside an app bundle.
    // The executable directory would be "melonDS.app/Contents/MacOS", so we need to go a total of three steps up.
    QDir bundledir(appdirpath);
    if (bundledir.cd("..") && bundledir.cd("..") && bundledir.dirName().endsWith(".app") && bundledir.cd(".."))
    {
        portablepath = bundledir.absolutePath() + QDir::separator() + "portable";
    }
#endif

    QDir portabledir(portablepath);
    if (portabledir.exists())
    {
        emuDirectory = portabledir.absolutePath();
    }
    else
    {
        // If no overrides are specified, use the default path.
#if defined(__WIN32__) && defined(WIN32_PORTABLE)
        emuDirectory = appdirpath;
#else
        QString confdir;
        QDir config(QStandardPaths::writableLocation(QStandardPaths::ConfigLocation));
        config.mkdir("melonDS");
        confdir = config.absolutePath() + QDir::separator() + "melonDS";
        emuDirectory = confdir;
#endif
    }
}


void setMPInterface(MPInterfaceType type)
{
    // switch to the requested MP interface
    MPInterface::Set(type);

    // set receive timeout
    // TODO: different settings per interface?
    MPInterface::Get().SetRecvTimeout(Config::GetGlobalTable().GetInt("MP.RecvTimeout"));

    // update UI appropriately
    // TODO: decide how to deal with multi-window when it becomes a thing
    for (int i = 0; i < kMaxEmuInstances; i++)
    {
        EmuInstance* inst = emuInstances[i];
        if (!inst) continue;

        MainWindow* win = inst->getMainWindow();
        if (win) win->updateMPInterface(type);
    }
}



MelonApplication::MelonApplication(int& argc, char** argv)
    : QApplication(argc, argv)
{
#if !defined(Q_OS_APPLE)
    setWindowIcon(QIcon(":/melon-icon"));
    #if defined(Q_OS_UNIX)
        setDesktopFileName(QString("net.kuribo64.melonDS"));
    #endif
#endif
}

// TODO: ROM loading should be moved to EmuInstance
// especially so the preloading below and in main() can be done in a nicer fashion

bool MelonApplication::event(QEvent *event)
{
    if (event->type() == QEvent::FileOpen)
    {
        EmuInstance* inst = emuInstances[0];
        MainWindow* win = inst->getMainWindow();
        QFileOpenEvent *openEvent = static_cast<QFileOpenEvent*>(event);

        const QStringList file = win->splitArchivePath(openEvent->file(), true);
        win->preloadROMs(file, {}, true);
    }

    return QApplication::event(event);
}

#ifndef _WIN32
static void signalHandler(int signal)
{
    std::signal(signal, SIG_DFL);
    qApp->quit();
}
#endif

int main(int argc, char** argv)
{
    sysTimer.start();
    srand(time(nullptr));

    for (int i = 0; i < kMaxEmuInstances; i++)
        emuInstances[i] = nullptr;

    qputenv("QT_SCALE_FACTOR", "1");

#if defined(_WIN32)
#if QT_VERSION_MAJOR == 6
    // Allow using the system dark theme palette on Windows
    qputenv("QT_QPA_PLATFORM", "windows:darkmode=2");
#endif

    // argc and argv are passed as UTF8 by SDL's WinMain function
    // QT checks for the original value in local encoding though
    // to see whether it is unmodified to activate its hack that
    // retrieves the unicode value via CommandLineToArgvW.
    argc = __argc;
    argv = __argv;

    // Check whether we are already attached to an output stream.
    HANDLE outputHandle = GetStdHandle(STD_OUTPUT_HANDLE);
    if (!outputHandle || (outputHandle == INVALID_HANDLE_VALUE))
    {
        // If started from terminal, attach and output logs to it.
        if (AttachConsole(ATTACH_PARENT_PROCESS))
        {
            freopen("CONOUT$", "a", stdout);
            freopen("CONOUT$", "a", stderr);
        }
        else
        {
            // Otherwise, discard log output.
            freopen("NUL:", "w", stdout);
            freopen("NUL:", "w", stderr);
        }
    }
#else
    std::signal(SIGINT, signalHandler);
    std::signal(SIGTERM, signalHandler);
#endif

    printf("melonDS " MELONDS_VERSION "\n");
    printf(MELONDS_URL "\n");

    // easter egg - not worth checking other cases for something so dumb
    if (argc != 0 && (!strcasecmp(argv[0], "derpDS") || !strcasecmp(argv[0], "./derpDS")))
        printf("did you just call me a derp???\n");

#ifdef BUILD_JIT_TESTS
    // Synthetic CPU tests need no window, settings, audio, or user game files.
    for (int i = 1; i < argc; ++i)
        if (!strncmp(argv[i], "--test-jit-regressions=", 23))
            return RunJITRegressionTests(argv[i] + 23);
#endif
#ifdef BUILD_NATIVE_CAPTURE_RENDERER_TESTS
    for (int i = 1; i < argc; ++i)
    {
        if (!strcmp(argv[i], "--test-native-capture"))
            return RunNativeCaptureRendererTests();
#ifdef VULKANRENDERER_ENABLED
        if (!strcmp(argv[i], "--test-vulkan-raster"))
            return RunVulkanRasterTests(false);
        if (!strcmp(argv[i], "--test-vulkan-source-tint-settings"))return RunVulkanSourceTintSettingsTests();
        if (!strcmp(argv[i], "--test-vulkan-slowdown-settings"))return RunVulkanSlowdownSettingsTests();
        if (!strcmp(argv[i], "--test-vulkan-high-resolution"))
            return RunVulkanHighResolutionTests();
        if (!strcmp(argv[i], "--test-vulkan-enhanced-engine-a"))
            return RunVulkanEnhancedEngineATests();
        if (!strcmp(argv[i], "--test-vulkan-resolve-settings"))
            return RunVulkanResolveSettingsTests();
        if (!strcmp(argv[i], "--test-vulkan-texture-changes"))
            return RunVulkanTextureChangeTests();
        if (!strcmp(argv[i], "--test-vulkan-texture-change-model"))
            return RunVulkanTextureChangeTests(true);
        if (!strcmp(argv[i], "--test-vulkan-capture-textures"))
            return RunVulkanRasterTests(true);
        if (!strcmp(argv[i], "--test-vulkan-upscale"))
            return RunVulkanUpscaleTests();
        if (!strcmp(argv[i], "--test-vulkan-high-resolution-models"))
            return RunVulkanUpscaleTests(true);
        if (!strcmp(argv[i], "--test-vulkan-cunny"))
            return RunVulkanCuNNyTests();
        if (!strcmp(argv[i], "--test-vulkan-obj-models-native"))
            return RunVulkanOBJModelNativeTests();
        if (!strcmp(argv[i], "--test-vulkan-obj-neural-mask"))
            return RunVulkanOBJNeuralMaskTests();
        if (!strcmp(argv[i], "--test-vulkan-obj-neural-mask-native"))
            return RunVulkanOBJNeuralMaskNativeTests();
        if (!strcmp(argv[i], "--test-vulkan-obj-models"))
            return RunVulkanOBJModelTests();
        if (!strcmp(argv[i], "--test-vulkan-obj-reconstruction"))
            return RunVulkanOBJReconstructionTests();
        if (!strcmp(argv[i], "--test-vulkan-neural-bg-native"))
            return RunVulkanNeuralBGNativeTests();
        if (!strcmp(argv[i], "--test-vulkan-bg-model-native"))
            return RunVulkanBGModelNativeTests();
        if (!strcmp(argv[i], "--test-vulkan-bg-contour-native"))
            return RunVulkanBGContourNativeTests();
        if (!strcmp(argv[i], "--test-vulkan-xbrz-bg-native"))
            return RunVulkanXBRZBGNativeTests();
        if (!strcmp(argv[i], "--test-vulkan-xbrz-obj-native"))
            return RunVulkanXBRZOBJNativeTests();
        if (!strcmp(argv[i], "--test-vulkan-spline-bg-native"))
            return RunVulkanSplineBGNativeTests();
        if (!strcmp(argv[i], "--test-vulkan-spline-obj-mask-native"))return RunVulkanSplineOBJMaskNativeTests();
        if (!strcmp(argv[i], "--test-vulkan-spline-bg-mask-native"))return RunVulkanSplineBGMaskNativeTests();
        if (!strcmp(argv[i], "--test-vulkan-obj-supersampling"))return RunVulkanOBJSuperSamplingTests();
        if (!strcmp(argv[i], "--test-vulkan-shared-cached-artwork-settings"))return RunVulkanSharedArtworkSettingsTests(true,false);
        if (!strcmp(argv[i], "--test-vulkan-shared-bg-settings"))return RunVulkanSharedArtworkSettingsTests(false,true);
        if (!strcmp(argv[i], "--test-vulkan-shared-cached-bg-settings"))return RunVulkanSharedArtworkSettingsTests(true,true);
        if (!strcmp(argv[i], "--test-vulkan-shared-premultiplied-artwork-settings"))return RunVulkanSharedArtworkSettingsTests(true,false,true);
        if (!strcmp(argv[i], "--test-vulkan-shared-premultiplied-bg-settings"))return RunVulkanSharedArtworkSettingsTests(true,true,true);
        if (!strcmp(argv[i], "--test-vulkan-shared-artwork-settings"))return RunVulkanSharedArtworkSettingsTests(false,false);
        if (!strcmp(argv[i], "--test-vulkan-shared-high-scale-artwork-settings"))return RunVulkanSharedHighScaleArtworkSettingsTests();
        if (!strcmp(argv[i], "--test-vulkan-resolved-obj"))return RunVulkanResolvedOBJTests();
        if (!strcmp(argv[i], "--test-vulkan-resolved-obj-scene"))return RunVulkanResolvedOBJSceneTests();
        if (!strcmp(argv[i], "--test-vulkan-resolved-obj-live-scene"))return RunVulkanResolvedOBJSceneTests(false,false,true);
        if (!strcmp(argv[i], "--test-vulkan-resolved-obj-background-blend"))return RunVulkanResolvedOBJSceneTests(false,true);
        if (!strcmp(argv[i], "--test-vulkan-resolved-obj-effects"))return RunVulkanResolvedOBJSceneTests(true);
        if (!strcmp(argv[i], "--test-vulkan-masked-edge-smoothing"))return RunVulkanMaskedEdgeSmoothingTests();
        if (!strcmp(argv[i], "--test-vulkan-combined-edge-smoothing"))return RunVulkanCombinedEdgeSmoothingTests();
        if (!strcmp(argv[i], "--test-vulkan-affine-bg-edge-smoothing"))return RunVulkanAffineBGEdgeSmoothingTests();
        if (!strcmp(argv[i], "--test-vulkan-masked-bg-smoothing"))return RunVulkanMaskedBGSmoothingTests();
        if (!strcmp(argv[i], "--test-vulkan-complete-native-stack"))return RunVulkanCompleteNativeStackTests();
        if (!strcmp(argv[i], "--test-vulkan-hybrid-clean-legacy"))return RunVulkanHybridCleanLegacyTests();
        if (!strcmp(argv[i], "--test-vulkan-native-3d-producer-settings"))return RunVulkanNative3DProducerSettingsTests();
        if (!strcmp(argv[i], "--test-vulkan-shared-live-obj-settings"))return RunVulkanSharedLiveOBJSettingsTests();
        if (!strcmp(argv[i], "--test-vulkan-native-stack-settings"))return RunVulkanNativeStackSettingsTests();
        if (!strcmp(argv[i], "--test-vulkan-native-foreground-settings"))return RunVulkanNativeForegroundSettingsTests();
        if (!strcmp(argv[i], "--test-vulkan-clean-legacy-settings"))return RunVulkanCleanLegacySettingsTests();
        if (!strcmp(argv[i], "--test-vulkan-shared-mixed-artwork-settings"))return RunVulkanSharedArtworkSettingsTests(false,false,false,2,true);
        if (!strcmp(argv[i], "--test-vulkan-shared-ordinary-bg-settings"))return RunVulkanSharedArtworkSettingsTests(true,true,false,4,true);
        if (!strcmp(argv[i], "--test-vulkan-shared-ordinary-nnedi-settings"))return RunVulkanSharedOrdinaryNNEDISettingsTests();
        if (!strcmp(argv[i], "--test-vulkan-shared-bg-blend-ordinary-settings"))return RunVulkanSharedBGBlendOrdinarySettingsTests();
        if (!strcmp(argv[i], "--test-vulkan-shared-affine-bg-edge-settings"))return RunVulkanSharedAffineBGEdgeSettingsTests();
        if (!strcmp(argv[i], "--test-vulkan-highres-scene-settings"))return RunVulkanHighResSceneSettingsTests();
        if (!strcmp(argv[i], "--test-vulkan-highres-live-settings"))return RunVulkanHighResLiveSettingsTests();
        if (!strcmp(argv[i], "--test-vulkan-material-obj-composition"))return RunVulkanMaterialOBJCompositionTests();
        if (!strcmp(argv[i], "--test-vulkan-hybrid-material-settings"))return RunVulkanHybridMaterialSettingsTests();
        if (!strcmp(argv[i], "--test-vulkan-bitmap-obj-stack")) return RunVulkanBitmapOBJStackTests();
        if (!strcmp(argv[i], "--test-vulkan-scanout-bitmap-obj-stack")) return RunVulkanScanoutBitmapOBJStackTests();
        if (!strcmp(argv[i], "--test-vulkan-captured-ui-settings"))return RunVulkanCapturedUISettingsTests();
        if (!strcmp(argv[i], "--test-vulkan-scanout-captured-ui-settings"))return RunVulkanScanoutCapturedUISettingsTests();
        if (!strcmp(argv[i], "--test-vulkan-captured-ui-transport"))return RunVulkanCapturedUITransportTests();
        if (!strcmp(argv[i], "--test-vulkan-captured-obj-ui-settings"))return RunVulkanCapturedOBJUISettingsTests();
        if (!strcmp(argv[i], "--test-vulkan-scanout-captured-obj-ui-settings"))return RunVulkanScanoutCapturedOBJUISettingsTests();
        if (!strcmp(argv[i], "--test-vulkan-captured-obj-ui-transport"))return RunVulkanCapturedOBJUITransportTests();
        if (!strcmp(argv[i], "--test-vulkan-hybrid-premultiplied-blend-settings"))return RunVulkanHybridPremultipliedBlendSettingsTests();
        if (!strcmp(argv[i], "--test-vulkan-shared-companion-text-settings"))return RunVulkanSharedCompanionTextSettingsTests();
        if (!strcmp(argv[i], "--test-vulkan-hybrid-high-scale"))return RunVulkanHybridHighScaleTests();
        if (!strcmp(argv[i], "--test-vulkan-hybrid-late-ordinary"))return RunVulkanHybridLateOrdinaryTests();
        if (!strcmp(argv[i], "--test-vulkan-overlay"))return RunVulkanOverlayTests();
        if (!strcmp(argv[i], "--test-vulkan-overlay-debug-tint"))return RunVulkanOverlayDebugTintTests();
        if (!strcmp(argv[i], "--test-vulkan-raw-underlay"))return RunVulkanRawUnderlayTests(false);
        if (!strcmp(argv[i], "--test-vulkan-raw-underlay-strict"))return RunVulkanRawUnderlayTests(true);
        if (!strcmp(argv[i], "--test-vulkan-raw-underlay-single-channel"))return RunVulkanRawUnderlayTests(false,true);
        if (!strcmp(argv[i], "--test-vulkan-raw-underlay-settings"))return RunVulkanRawUnderlaySettingsTests();
        if (!strcmp(argv[i], "--test-vulkan-overlay-settings"))return RunVulkanOverlaySettingsTests();
        if (!strcmp(argv[i], "--test-vulkan-premultiplied-obj-strict"))return RunVulkanPremultipliedOBJTests(true);
        if (!strcmp(argv[i], "--test-vulkan-premultiplied-bg-strict"))return RunVulkanPremultipliedBGTests(true);
        if (!strcmp(argv[i], "--test-vulkan-premultiplied-obj"))return RunVulkanPremultipliedOBJTests(false);
        if (!strcmp(argv[i], "--test-vulkan-premultiplied-bg"))return RunVulkanPremultipliedBGTests(false);
        if (!strcmp(argv[i], "--test-vulkan-premultiplied-obj-material-strict"))return RunVulkanPremultipliedOBJFractionalTests();
        if (!strcmp(argv[i], "--test-vulkan-premultiplied-obj-fractional"))return RunVulkanPremultipliedOBJFractionalTests();
        if (!strcmp(argv[i], "--test-vulkan-premultiplied-artwork"))return RunVulkanPremultipliedArtworkTests();
        if (!strcmp(argv[i], "--test-vulkan-native-artwork-rgb"))return RunVulkanNativeArtworkRGBTests();
        if (!strcmp(argv[i], "--test-vulkan-bg-rgb-roles"))return RunVulkanBackgroundRGBRoleTests();
        if (!strcmp(argv[i], "--test-vulkan-simple-masks"))return RunVulkanSimpleMaskTests();
        if (!strcmp(argv[i], "--test-vulkan-simple-obj-masks"))return RunVulkanSimpleOBJMaskTests();
        if (!strcmp(argv[i], "--test-vulkan-simple-obj-mask-native"))return RunVulkanSimpleOBJMaskNativeTests();
        if (!strcmp(argv[i], "--test-vulkan-simple-bg-mask-native"))return RunVulkanSimpleBGMaskNativeTests();
        if (!strcmp(argv[i], "--test-vulkan-spline-masks"))return RunVulkanSplineMaskTests();
        if (!strcmp(argv[i], "--test-vulkan-spline-obj-masks"))return RunVulkanSplineOBJMaskTests();
        if (!strcmp(argv[i], "--test-vulkan-spline-artwork"))
            return RunVulkanSplineArtworkTests();
        if (!strcmp(argv[i], "--test-vulkan-xbrz-artwork"))
            return RunVulkanXBRZArtworkTests();
        if (!strcmp(argv[i], "--test-vulkan-spline-obj-native"))
            return RunVulkanSplineOBJNativeTests();
        if (!strcmp(argv[i], "--test-vulkan-spline-obj"))
            return RunVulkanSplineOBJTests();
        if (!strcmp(argv[i], "--test-vulkan-xbrz-obj"))
            return RunVulkanXBRZOBJTests();
        if (!strcmp(argv[i], "--test-vulkan-xbrz-obj-mask-native"))return RunVulkanXBRZOBJMaskNativeTests(false,false);
        if (!strcmp(argv[i], "--test-vulkan-xbrz-obj-mask-fractional-native"))return RunVulkanXBRZOBJMaskNativeTests(false,true);
        if (!strcmp(argv[i], "--test-vulkan-xbrz-large-obj-mask-native"))return RunVulkanXBRZOBJMaskNativeTests(true,false);
        if (!strcmp(argv[i], "--test-vulkan-xbrz-large-obj-mask-fractional-native"))return RunVulkanXBRZOBJMaskNativeTests(true,true);
        if (!strcmp(argv[i], "--test-vulkan-xbrz-bg-mask-native"))return RunVulkanXBRZBGMaskNativeTests(false,false);
        if (!strcmp(argv[i], "--test-vulkan-xbrz-bg-mask-fractional-native"))return RunVulkanXBRZBGMaskNativeTests(false,true);
        if (!strcmp(argv[i], "--test-vulkan-xbrz-text-mask-native"))return RunVulkanXBRZBGMaskNativeTests(true,false);
        if (!strcmp(argv[i], "--test-vulkan-xbrz-text-mask-fractional-native"))return RunVulkanXBRZBGMaskNativeTests(true,true);
        if (!strcmp(argv[i], "--test-vulkan-xbrz-obj-mask-fractional"))return RunVulkanXBRZOBJMaskFractionalTests();
        if (!strcmp(argv[i], "--test-vulkan-xbrz-masks"))return RunVulkanXBRZMaskTests();
        if (!strcmp(argv[i], "--test-vulkan-xbrz-obj-masks"))return RunVulkanXBRZOBJMaskTests();
        if (!strcmp(argv[i], "--test-vulkan-ordinary-layers")) return RunVulkanOrdinaryLayerTests();
        if (!strcmp(argv[i], "--test-vulkan-native-3d-resolve")) return RunVulkanNative3DResolveTests(true);
        if (!strcmp(argv[i], "--test-vulkan-native-scene")) return RunVulkanNativeSceneTests();
        if (!strcmp(argv[i], "--test-vulkan-hybrid")) return RunVulkanHybridTests(false);
        if (!strcmp(argv[i], "--test-vulkan-hybrid-strict")) return RunVulkanHybridTests(true);
        if (!strcmp(argv[i], "--test-vulkan-hybrid-settings")) return RunVulkanHybridSettingsTests();
        if (!strcmp(argv[i], "--test-vulkan-gpu-scanout")) return RunVulkanScanoutTests();
        if (!strcmp(argv[i], "--test-vulkan-guest-capture")) return RunVulkanGuestCaptureTests();
        if (!strcmp(argv[i], "--test-vulkan-scanout-guest-capture")) return RunVulkanGuestCaptureTests();
        if (!strcmp(argv[i], "--test-vulkan-scanout-capture-companion")) return RunVulkanCaptureCompanionTests();
        if (!strcmp(argv[i], "--test-vulkan-postprocessing")) return RunVulkanPostprocessingTests();
        if (!strcmp(argv[i], "--test-renderer-clocks")) return RunRendererClockProbe(argc-i-1,argv+i+1);
        if (!strcmp(argv[i], "--test-vulkan-expanded-raster")) return RunVulkanExpandedRasterTests();
        if (!strcmp(argv[i], "--test-vulkan-wide-cutout")) return RunVulkanWideCutoutTests();
        if (!strcmp(argv[i], "--test-vulkan-wide-presentation")) return RunVulkanWidePresentationTests();
        if (!strcmp(argv[i], "--test-vulkan-wide-frame")) return RunVulkanWideFrameIntegrationTests();
        if (!strcmp(argv[i], "--test-vulkan-native-3d-resolve-qualification")) return RunVulkanNative3DResolveTests(false);
        if (!strcmp(argv[i], "--test-vulkan-tiled-native-layers")) return RunVulkanTiledNativeLayerTests();
        if (!strcmp(argv[i], "--test-vulkan-native-layer-upscale-qualification")) return RunVulkanNativeLayerUpscaleTests(false);
        if (!strcmp(argv[i], "--test-vulkan-native-layer-upscale"))return RunVulkanNativeLayerUpscaleTests(true);
        if (!strcmp(argv[i], "--test-vulkan-native-layer-models-qualification"))return RunVulkanNativeLayerModelTests(false);
        if (!strcmp(argv[i], "--test-vulkan-native-layer-models"))return RunVulkanNativeLayerModelTests(true);
        if (!strcmp(argv[i], "--test-vulkan-neural-layer-native"))return RunVulkanNeuralLayerNativeTests();
        if (!strcmp(argv[i], "--test-vulkan-scanout-ordinary-layers"))return RunVulkanScanoutOrdinaryLayerTests();
        if (!strcmp(argv[i], "--test-vulkan-wide-obj-reconstruction"))return RunVulkanWideOBJReconstructionTests();
        if (!strcmp(argv[i], "--test-vulkan-wide-connected-obj"))return RunVulkanWideConnectedOBJTests(false);
        if (!strcmp(argv[i], "--test-vulkan-wide-connected-obj-native"))return RunVulkanWideConnectedOBJTests(true);
        if (!strcmp(argv[i], "--test-vulkan-artwork-models"))
            return RunVulkanArtworkModelTests();
        if (!strcmp(argv[i], "--test-vulkan-bg-neural-mask-native"))
            return RunVulkanBGNeuralMaskNativeTests();
        if (!strcmp(argv[i], "--test-vulkan-bg-fractional-native"))
            return RunVulkanBGFractionalNativeTests();
        if (!strcmp(argv[i], "--test-vulkan-backdrop-native"))
            return RunVulkanBackdropNativeTests();
        if (!strcmp(argv[i], "--test-vulkan-combined-fractional-native"))
            return RunVulkanCombinedFractionalNativeTests();
        if (!strcmp(argv[i], "--test-vulkan-resolved-bg-blend-native"))
            return RunVulkanResolvedBlendNativeTests();
        if (!strcmp(argv[i], "--test-vulkan-xbrz-bg-mask-placement"))
            return RunVulkanXBRZBGMaskPlacementTests();
        if (!strcmp(argv[i], "--test-vulkan-cached-bg-placement"))
            return RunVulkanCachedBGPlacementTests();
        if (!strcmp(argv[i], "--test-vulkan-cached-bg-scale"))
            return RunVulkanCachedBGScaleTests();
        if (!strcmp(argv[i], "--test-vulkan-bg-fractional"))
            return RunVulkanBGFractionalTests();
        if (!strcmp(argv[i], "--test-vulkan-cached-obj-scale"))
            return RunVulkanCachedOBJScaleTests();
        if (!strcmp(argv[i], "--test-vulkan-obj-fractional"))
            return RunVulkanOBJFractionalTests();
        if (!strcmp(argv[i], "--test-vulkan-backdrop-preparation"))
            return RunVulkanBackdropPreparationTests();
        if (!strcmp(argv[i], "--test-vulkan-large-connected-obj"))
            return RunVulkanLargeConnectedOBJTests(false);
        if (!strcmp(argv[i], "--test-vulkan-large-obj-reconstruction"))
            return RunVulkanLargeOBJReconstructionTests();
        if (!strcmp(argv[i], "--test-vulkan-large-neural-obj-native"))
            return RunVulkanLargeNeuralOBJNativeTests();
        if (!strcmp(argv[i], "--test-vulkan-large-square-obj"))
            return RunVulkanLargeSquareOBJTests(false);
        if (!strcmp(argv[i], "--test-vulkan-artwork-revision-reuse"))
            return RunVulkanArtworkRevisionReuseTests();
        if (!strcmp(argv[i], "--test-vulkan-large-square-obj-native"))
            return RunVulkanLargeSquareOBJTests(true);
        if (!strcmp(argv[i], "--test-vulkan-joined-fractional"))
            return RunVulkanJoinedFractionalTests();
        if (!strcmp(argv[i], "--test-vulkan-large-connected-obj-native"))
            return RunVulkanLargeConnectedOBJTests(true);
        if (!strcmp(argv[i], "--test-vulkan-backdrop-cache"))
            return RunVulkanBackdropCacheTests();
        if (!strcmp(argv[i], "--test-vulkan-backdrop-scenes"))
            return RunVulkanBackdropSceneTests();
        if (!strcmp(argv[i], "--test-vulkan-obj-fractional-native"))
            return RunVulkanOBJFractionalNativeTests();
        if (!strcmp(argv[i], "--test-vulkan-bg-mask"))
            return RunVulkanBGMaskTests();
        if (!strcmp(argv[i], "--test-vulkan-bg-reconstruction"))
            return RunVulkanBGReconstructionTests();
        if (!strcmp(argv[i], "--test-vulkan-obj-reconstruction-native"))
            return RunVulkanOBJReconstructionNativeTests();
        if (!strcmp(argv[i], "--test-vulkan-layers"))
            return RunVulkanLayersTests();
        if (!strcmp(argv[i], "--test-vulkan-obj-sources"))
            return RunVulkanOBJSourceTests();
        if (!strcmp(argv[i], "--test-vulkan-filtered-obj"))
            return RunVulkanFilteredOBJTests();
        if (!strcmp(argv[i], "--test-vulkan-filtered-obj-exact"))
            return RunVulkanFilteredOBJTests(true);
        if (!strcmp(argv[i], "--test-vulkan-filtered-obj-native"))
            return RunVulkanFilteredOBJNativeTests();
        if (!strcmp(argv[i], "--test-vulkan-connected-obj"))
            return RunVulkanConnectedOBJTests();
        if (!strcmp(argv[i], "--test-vulkan-connected-obj-native"))
            return RunVulkanConnectedOBJTests(true);
        if (!strcmp(argv[i], "--test-vulkan-sprite-assemblies"))
            return RunVulkanConnectedOBJTests(false,true);
        if (!strcmp(argv[i], "--test-vulkan-sprite-assemblies-native"))
            return RunVulkanConnectedOBJTests(true,true);
        if (!strcmp(argv[i], "--test-vulkan-nested-obj"))
            return RunVulkanNestedOBJTests();
        if (!strcmp(argv[i], "--benchmark-vulkan-connected-obj"))
            return BenchmarkVulkanConnectedOBJ();
        if (!strcmp(argv[i], "--benchmark-vulkan-sprite-assemblies"))
            return BenchmarkVulkanConnectedOBJ(1);
        if (!strcmp(argv[i], "--benchmark-vulkan-nested-obj"))
            return BenchmarkVulkanConnectedOBJ(2);
        if (!strcmp(argv[i], "--test-vulkan-bitmaps"))
            return RunVulkanBitmapTests();
        if (!strcmp(argv[i], "--test-vulkan-filtered-bg"))
            return RunVulkanFilteredBGTests();
        if (!strcmp(argv[i], "--test-vulkan-filtered-bg-3x"))
            return RunVulkanFilteredBGTests(true);
        if (!strcmp(argv[i], "--test-vulkan-filtered-bg-8x"))return RunVulkanFilteredBGTests(false,8);
        if (!strcmp(argv[i], "--test-vulkan-filtered-bg-native"))
            return RunVulkanFilteredBGNativeTests();
        if (!strcmp(argv[i], "--test-vulkan-text-bg"))
            return RunVulkanTextBGTests();
        if (!strcmp(argv[i], "--test-vulkan-connected-bg"))
            return RunVulkanTextBGTests(true,false);
        if (!strcmp(argv[i], "--test-vulkan-connected-bg-exact"))
            return RunVulkanTextBGTests(true);
        if (!strcmp(argv[i], "--test-vulkan-text-bg-native"))
            return RunVulkanTextBGNativeTests();
        if (!strcmp(argv[i], "--test-vulkan-bitmap-native"))
            return RunVulkanBitmapNativeTests();
        if (!strcmp(argv[i], "--test-vulkan-large-bitmap-native"))
            return RunVulkanLargeBitmapNativeTests();
        if (!strcmp(argv[i], "--test-vulkan-tiled-bg-native"))
            return RunVulkanTiledBGNativeTests();
        if (!strcmp(argv[i], "--test-vulkan-obj-timing"))
            return RunVulkanOBJTimingTests();
        if (!strcmp(argv[i], "--test-vulkan-obj-mosaic"))
            return RunVulkanOBJMosaicTests();
        if (!strcmp(argv[i], "--test-vulkan-obj-window"))
            return RunVulkanOBJWindowTests();
        if (!strcmp(argv[i], "--test-vulkan-texture-inset"))
            return RunVulkanTextureInsetTests();
        if (!strcmp(argv[i], "--test-vulkan-window-history"))
            return RunVulkanWindowHistoryTests();
        if (!strcmp(argv[i], "--diagnose-vulkan-window-combined-effects"))return RunVulkanWindowHistoryTests(2);
        if (!strcmp(argv[i], "--test-vulkan-window-combined-effects"))return RunVulkanWindowHistoryTests(1);
        if (!strcmp(argv[i], "--test-vulkan-window-history-encoding"))
            return RunVulkanWindowHistoryEncodingTests();
        if (!strcmp(argv[i], "--test-vulkan-window-combined-encoding"))return RunVulkanWindowHistoryEncodingTests(1);
        if (!strcmp(argv[i], "--diagnose-vulkan-window-combined-encoding"))return RunVulkanWindowHistoryEncodingTests(2);
        if (!strcmp(argv[i], "--test-vulkan-texture-mips"))
            return RunVulkanTextureMipTests(false);
        if (!strcmp(argv[i], "--test-vulkan-native-alpha-mips"))
            return RunVulkanTextureAlphaMipTests(0);
        if (!strcmp(argv[i], "--test-vulkan-manual-af"))
            return RunVulkanTextureAlphaMipTests(15);
        if (!strcmp(argv[i], "--test-vulkan-hardware-af"))
            return RunVulkanTextureAlphaMipTests(16);
        if (!strcmp(argv[i], "--test-vulkan-scaled-alpha-mips"))
            return RunVulkanTextureAlphaMipTests(1);
        if (!strcmp(argv[i], "--test-vulkan-atlas-crops"))
            return RunVulkanTextureAlphaMipTests(2);
        if (!strcmp(argv[i], "--diagnose-vulkan-connected-context-3x"))
            return RunVulkanConnectedTextureTests(3);
        if (!strcmp(argv[i], "--diagnose-vulkan-connected-context-4x"))
            return RunVulkanConnectedTextureTests(4);
        if (!strcmp(argv[i], "--test-vulkan-connected-textures"))
            return RunVulkanConnectedTextureTests(0);
        if (!strcmp(argv[i], "--test-vulkan-legacy-connected-textures"))return RunVulkanConnectedTextureTests(0,true);
        if (!strcmp(argv[i], "--test-vulkan-texture-margins"))
            return RunVulkanTextureAlphaMipTests(4);
        if (!strcmp(argv[i], "--test-vulkan-source-mips-no-alpha"))
            return RunVulkanTextureAlphaMipTests(5);
        if (!strcmp(argv[i], "--test-vulkan-source-mips"))
            return RunVulkanTextureAlphaMipTests(3);
        if (!strcmp(argv[i], "--test-vulkan-source-mip-overrides"))return RunVulkanTextureAlphaMipTests(6);
        if (!strcmp(argv[i], "--diagnose-vulkan-cropped-source-mips-strict"))return RunVulkanTextureAlphaMipTests(13);
        if (!strcmp(argv[i], "--diagnose-vulkan-unpadded-texture-strict"))return RunVulkanTextureAlphaMipTests(14);
        if (!strcmp(argv[i], "--test-vulkan-cropped-source-mips"))return RunVulkanTextureAlphaMipTests(7);
        if (!strcmp(argv[i], "--test-vulkan-many-atlas-variants"))return RunVulkanTextureAlphaMipTests(8);
        if (!strcmp(argv[i], "--test-vulkan-native-texture-filter"))return RunVulkanTextureAlphaMipTests(9);
        if (!strcmp(argv[i], "--test-vulkan-legacy-texture-alpha"))return RunVulkanTextureAlphaMipTests(10);
        if (!strcmp(argv[i], "--test-vulkan-legacy-alpha-mip-fallback"))return RunVulkanTextureAlphaMipTests(11);
        if (!strcmp(argv[i], "--test-vulkan-legacy-source-mip-fallback"))return RunVulkanTextureAlphaMipTests(12);
        if (!strcmp(argv[i], "--test-vulkan-texture-unpadded-models"))
            return RunVulkanTextureModelTests(0,false);
        if (!strcmp(argv[i], "--diagnose-vulkan-texture-mips-multicolor"))
            return RunVulkanTextureMipTests(true);
        if (!strcmp(argv[i], "--test-vulkan-dynamic-cunny"))
            return RunVulkanDynamicCuNNyTests();
        if (!strcmp(argv[i], "--test-vulkan-scalar-alpha"))
            return RunVulkanScalarAlphaTests();
        if (!strcmp(argv[i], "--test-vulkan-texture-neural-alpha-cache"))
            return RunVulkanTextureNeuralAlphaCacheTests();
        if (!strcmp(argv[i], "--test-vulkan-texture-neural-alpha"))
            return RunVulkanTextureModelTests(2);
        if (!strcmp(argv[i], "--test-vulkan-texture-xbrz-alpha-cache"))
            return RunVulkanTextureXbrzAlphaCacheTests();
        if (!strcmp(argv[i], "--test-vulkan-texture-xbrz-alpha"))
            return RunVulkanTextureModelTests(3);
        if (!strcmp(argv[i], "--test-vulkan-texture-alpha-cache"))
            return RunVulkanTextureAlphaCacheTests();
        if (!strcmp(argv[i], "--test-vulkan-texture-spline-alpha"))
            return RunVulkanTextureModelTests(true);
        if (!strcmp(argv[i], "--test-vulkan-texture-models"))
            return RunVulkanTextureModelTests();
        if (!strcmp(argv[i], "--test-vulkan-texture-model-cache"))
            return RunVulkanTextureModelCacheTests();
        if (!strcmp(argv[i], "--test-vulkan-texture-cache"))
            return RunVulkanTextureCacheTests();
        if (!strcmp(argv[i], "--test-vulkan-capture-input-lifetime"))
            return RunVulkanCaptureInputLifetimeTests();
        if (!strcmp(argv[i], "--test-vulkan-deferred-textures"))
            return RunVulkanDeferredTextureTests();
        if (!strcmp(argv[i], "--test-vulkan-texture-scaling"))
            return RunVulkanTextureScalingTests(false);
        if (!strcmp(argv[i], "--test-vulkan-texture-scaling-exact"))
            return RunVulkanTextureScalingTests(true);
        if (!strcmp(argv[i], "--test-vulkan-bg-mosaic"))
            return RunVulkanBGMosaicTests();
        if (!strcmp(argv[i], "--test-vulkan-window-intervals"))return RunVulkanWindowIntervalTests();
        if (!strcmp(argv[i], "--test-vulkan-window"))
            return RunVulkanWindowTests();
        if (!strcmp(argv[i], "--test-vulkan-window-sharpen"))return RunVulkanWindowSharpenTests();
        if (!strcmp(argv[i], "--diagnose-vulkan-window-minification"))return RunVulkanWindowMinificationDiagnostic();
        if (!strcmp(argv[i], "--diagnose-vulkan-window-linear-sharpen"))return RunVulkanWindowSharpenTests(1);
        if (!strcmp(argv[i], "--test-vulkan-window-linear-sharpen"))return RunVulkanWindowSharpenTests(2);
        if (!strcmp(argv[i], "--test-vulkan-window-fractional-nearest-sharpen"))return RunVulkanWindowSharpenTests(5);
        if (!strcmp(argv[i], "--test-vulkan-window-fractional-sharpen"))return RunVulkanWindowSharpenTests(4);
        if (!strcmp(argv[i], "--diagnose-vulkan-window-fractional-sharpen"))return RunVulkanWindowSharpenTests(3);
        if (!strcmp(argv[i], "--test-vulkan-texture-2d"))return RunVulkanTexture2DTests();
        if (!strcmp(argv[i], "--test-vulkan-window-encoding"))return RunVulkanWindowEncodingTests();
        if (!strcmp(argv[i], "--test-vulkan-window-linear-encoding"))return RunVulkanWindowEncodingTests(1);
        if (!strcmp(argv[i], "--diagnose-vulkan-window-linear-encoding"))return RunVulkanWindowEncodingTests(2);
#endif
    }
#endif
    MelonApplication melon(argc, argv);
#ifdef BUILD_GL_LIFETIME_TESTS
    // The synthetic lifetime test needs Qt and a GL context, but no user config,
    // ROM, audio device, or emulator window.
    if (melon.arguments().contains("--test-lcd-partial-classic")) return RunLCDRouteTests(1, true);
    if (melon.arguments().contains("--test-lcd-partial-compute")) return RunLCDRouteTests(2, true);
    if (melon.arguments().contains("--test-lcd-partial-vulkan")) return RunLCDRouteTests(3, true);
    if (melon.arguments().contains("--test-lcd-routes-classic")) return RunLCDRouteTests(1);
    if (melon.arguments().contains("--test-lcd-routes-compute")) return RunLCDRouteTests(2);
    if (melon.arguments().contains("--test-lcd-routes-vulkan")) return RunLCDRouteTests(3);
    if (melon.arguments().contains("--test-gl-lifetime"))
        return RunGLRendererLifetimeTests(false);
    if (melon.arguments().contains("--test-checkpoint-feedback"))
        return RunGLRendererLifetimeTests(true);
    if (melon.arguments().contains("--test-gl-screen-shader"))
        return RunGLScreenShaderTests();
#endif
    pathInit();

    CLI::CommandLineOptions* options = CLI::ManageArgs(melon);
#ifdef BUILD_VIDEO_SETTINGS_TESTS
    std::unique_ptr<QTemporaryDir> videoSettingsDirectory;
    if (options->videoSettingsTest || options->vulkanWindowLifecycleTest)
    {
        videoSettingsDirectory = std::make_unique<QTemporaryDir>();
        if (!videoSettingsDirectory->isValid())
            return 1;
        emuDirectory = videoSettingsDirectory->path();
    }
#endif

    // http://stackoverflow.com/questions/14543333/joystick-wont-work-using-sdl
    SDL_SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS, "1");

    SDL_SetHint(SDL_HINT_APP_NAME, "melonDS");

    if (SDL_Init(SDL_INIT_HAPTIC) < 0)
    {
        printf("SDL couldn't init rumble\n");
    }
    if (SDL_Init(SDL_INIT_JOYSTICK) < 0)
    {
        printf("SDL couldn't init joystick\n");
    }
    if (SDL_Init(SDL_INIT_SENSOR) < 0)
    {
        printf("SDL couldn't init motion sensors\n");
    }
    if (SDL_Init(SDL_INIT_AUDIO) < 0)
    {
        const char* err = SDL_GetError();
        QString errorStr = "Failed to initialize SDL. This could indicate an issue with your audio driver.\n\nThe error was: ";
        errorStr += err;

        QMessageBox::critical(nullptr, "melonDS", errorStr);
        return 1;
    }

    SDL_JoystickEventState(SDL_ENABLE);

    SDL_InitSubSystem(SDL_INIT_VIDEO);
    SDL_EnableScreenSaver(); SDL_DisableScreenSaver();

    if (!Config::Load())
        QMessageBox::critical(nullptr,
                              "melonDS",
                              "Unable to write to config.\nPlease check the write permissions of the folder you placed melonDS in.");

#ifdef BUILD_VIDEO_SETTINGS_TESTS
    if (options->videoSettingsTest || options->vulkanWindowLifecycleTest)
    {
        auto cfg = Config::GetGlobalTable();
        cfg.SetInt("3D.Renderer", qEnvironmentVariableIsSet("MELONDS_TEST_NO_VULKAN")
            ? renderer3D_Vulkan : renderer3D_Software);
        cfg.SetInt("3D.GL.WidescreenWidth", 256);
        cfg.SetInt("3D.GL.WidescreenHeight", 192);
        cfg.SetBool("3D.GL.WidescreenCustom", false);
    }
#endif
    WideMelon::Configure(Config::GetGlobalTable().GetInt("3D.GL.WidescreenWidth"),
        Config::GetGlobalTable().GetInt("3D.GL.WidescreenDisplay"),
        Config::GetGlobalTable().GetInt("3D.GL.WidescreenHeight"),
        Config::GetGlobalTable().GetBool("3D.GL.WidescreenExtendWindows"),
        Config::GetGlobalTable().GetBool("3D.GL.WidescreenExpandNarrowBorders"),
        Config::GetGlobalTable().GetBool("3D.GL.WidescreenCustom"),
        Config::GetGlobalTable().GetInt("3D.GL.WidescreenAspectWidth"),
        Config::GetGlobalTable().GetInt("3D.GL.WidescreenAspectHeight"),
        Config::GetGlobalTable().GetInt("3D.GL.WidescreenFOVPercent"),
        Config::GetGlobalTable().GetInt("3D.GL.WidescreenMethod"),
        Config::GetGlobalTable().GetInt("3D.GL.WidescreenPatchAspectWidth"),
        Config::GetGlobalTable().GetInt("3D.GL.WidescreenPatchAspectHeight"),
        Config::GetGlobalTable().GetBool("3D.GL.WidescreenGameFixes"),
        Config::GetGlobalTable().GetBool("3D.GL.WidescreenLoadWiderMaps"));

    camStarted[0] = false;
    camStarted[1] = false;
    camManager[0] = new CameraManager(0, 640, 480, true);
    camManager[1] = new CameraManager(1, 640, 480, true);

    systemThemeName = new QString(QApplication::style()->objectName());

    {
        Config::Table cfg = Config::GetGlobalTable();
        QString uitheme = cfg.GetQString("UITheme");
        if (!uitheme.isEmpty())
        {
            QApplication::setStyle(uitheme);
        }
    }

    // fix for Wayland OpenGL glitches
    QGuiApplication::setAttribute(Qt::AA_NativeWindows, false);
    QGuiApplication::setAttribute(Qt::AA_DontCreateNativeWidgetSiblings, true);

    // default MP interface type is local MP
    // this will be changed if a LAN or netplay session is initiated
    setMPInterface(MPInterface_Local);

    NetInit();

    createEmuInstance();

#ifdef BUILD_VIDEO_SETTINGS_TESTS
    if (options->videoSettingsTest || options->vulkanWindowLifecycleTest)
    {
        QTimer::singleShot(0, [&melon, options] {
            int result;
#ifdef VULKANRENDERER_ENABLED
            if (options->vulkanWindowLifecycleTest)
                result = RunVulkanWindowLifecycleTests(emuInstances[0]->getMainWindow());
            else
#endif
                result = RunVideoSettingsTests(emuInstances[0]->getMainWindow());
            deleteAllEmuInstances();
            melon.exit(result);
        });
    }
#endif

    RendererTestRunner* rendererTest = nullptr;
    if (options->rendererTestPath.has_value())
    {
        QString errorstr;
        rendererTest = RendererTestRunner::fromManifest(*options->rendererTestPath, errorstr);
        if (!rendererTest)
        {
            printf("[renderer-test] %s\n", errorstr.toUtf8().constData());
            deleteAllEmuInstances();
            return 1;
        }
        emuInstances[0]->rendererTest = rendererTest;
    }

    {
        MainWindow* win = emuInstances[0]->getMainWindow();
        bool memberSyntaxUsed = false;
        const auto prepareRomPath = [&](const std::optional<QString> &romPath,
                                        const std::optional<QString> &romArchivePath) -> QStringList
        {
            if (!romPath.has_value())
                return {};

            if (romArchivePath.has_value())
                return {*romPath, *romArchivePath};

            const QStringList path = win->splitArchivePath(*romPath, true);
            if (path.size() > 1) memberSyntaxUsed = true;
            return path;
        };

        QStringList dsfile = prepareRomPath(options->dsRomPath, options->dsRomArchivePath);
        const QStringList gbafile = prepareRomPath(options->gbaRomPath, options->gbaRomArchivePath);

        if (memberSyntaxUsed) printf("Warning: use the a.zip|b.nds format at your own risk!\n");

        bool boot = options->boot;
        if (rendererTest)
        {
            // The manifest's ROM overrides any positional argument, and the
            // run always boots.
            dsfile = QStringList{rendererTest->romPath()};
            boot = true;
            rendererTest->begin(emuInstances[0]);
        }

        win->preloadROMs(dsfile, gbafile, boot);

        if (options->fullscreen)
            win->toggleFullscreen();
    }

    int ret = melon.exec();

    if (rendererTest && rendererTest->failed() && ret == 0)
        ret = 2;

    delete options;

    // if we get here, all the existing emu instances should have been deleted already
    // but with this we make extra sure they are all deleted
    deleteAllEmuInstances();

    delete rendererTest;

    delete camManager[0];
    delete camManager[1];

    Config::Save();

    SDL_Quit();
    return ret;
}
