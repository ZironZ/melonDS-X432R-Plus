// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later

#include <cstdio>
#include <algorithm>
#include <array>

#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QDir>
#include <QGroupBox>
#include <QLayout>
#include <QMap>
#include <QTabWidget>
#include <QStandardItemModel>
#include <QStringList>
#include <QSpinBox>
#include <QSlider>
#include <QPushButton>

#include "Config.h"
#include "EmuInstance.h"
#include "RendererBackend.h"
#include "RendererSettings.h"
#include "TextureAF.h"
#include "VideoSettingsDialog.h"
#include "Window.h"
#include "WideMelon.h"
#include "widescreen/PokemonGen5.h"
#ifdef VULKANRENDERER_ENABLED
#include "GPU3D_Vulkan.h"
#include "GPU_VulkanScanout.h"
#include "GPU_Soft.h"
#include "NDS.h"
#include "ScreenVulkan.h"
#endif

namespace
{

bool Check(bool condition, const char* message)
{
    if (!condition)
        std::fprintf(stderr, "Video settings: %s\n", message);
    return condition;
}

bool CheckHelpWrapping(VideoSettingsDialog& dialog)
{
    const auto wrapped = [](const QString& text) {
        const QString prefix = QStringLiteral("<qt><table width=\"360\"");
        return text.startsWith(prefix) && text.count(prefix) == 1;
    };
    for (const char* name : {"sbVSyncInterval", "label_2", "btnRecommendedDefaults",
             "cbReadable3DTextureCache", "cb3DTextureScalingSourceMips", "cb3DTextureScalingLegacyAlphaHandling"})
    {
        auto* widget = dialog.findChild<QWidget*>(name);
        if (!widget || !wrapped(widget->toolTip()) || !wrapped(widget->whatsThis()))
        {
            std::fprintf(stderr, "Video settings: missing or incorrectly wrapped help for %s\n", name);
            return false;
        }
    }
    for (auto* combo : dialog.findChildren<QComboBox*>())
    {
        for (int i = 0; i < combo->count(); ++i)
        {
            const QString tip = combo->itemData(i, Qt::ToolTipRole).toString();
            if (tip.isEmpty() && combo->itemData(i, Qt::WhatsThisRole).toString().isEmpty()) continue;
            if (!wrapped(tip) || tip != combo->itemData(i, Qt::WhatsThisRole).toString())
            {
                std::fprintf(stderr, "Video settings: incorrectly wrapped help for %s item %d\n",
                             qPrintable(combo->objectName()), i);
                return false;
            }
        }
    }
    return true;
}

#ifdef VULKANRENDERER_ENABLED
bool TestUnavailableVulkan(MainWindow* window)
{
    auto* instance = window->getEmuInstance();
    auto& cfg = instance->getGlobalConfig();
    if (qEnvironmentVariableIsSet("MELONDS_TEST_NO_VULKAN"))
    {
        if (!Check(cfg.GetInt("3D.Renderer") == renderer3D_Vulkan &&
                   cfg.GetInt("Screen.DisplayMethod") == Config::DisplayAutomatic,
                   "the saved Vulkan preference survives startup")) return false;
    }
    else
    {
        cfg.SetInt("3D.Renderer", renderer3D_Vulkan);
        window->updateVideoSettings(true);
    }
    const bool wide = WideMelon::NeedsPresentation();
    if (!Check(!instance->usesVulkanPresentation() && !window->hasVulkanPresentation() &&
               instance->usesOpenGL() == wide &&
               RendererBackend::AvailableRenderer(renderer3D_Vulkan) == renderer3D_Software,
               "a stale Vulkan preference uses an available display and renderer")) return false;
    VideoSettingsDialog dialog(window);
    dialog.setAttribute(Qt::WA_DeleteOnClose, false);
    auto* selector = dialog.findChild<QComboBox*>("cbxVideoRenderer");
    if (!selector) return false;
    if (!CheckHelpWrapping(dialog)) return false;
    const int index = selector->findData(renderer3D_Vulkan);
    const auto* model = qobject_cast<QStandardItemModel*>(selector->model());
    if (!Check(index >= 0 && model && !model->item(index)->isEnabled() &&
               !model->item(index)->toolTip().isEmpty() &&
               selector->currentData().toInt() == (wide ? renderer3D_OpenGL : renderer3D_Software),
               "unavailable Vulkan is explained and the actual fallback is selected")) return false;
#ifdef OGLRENDERER_ENABLED
    if (!wide)
    {
        selector->setCurrentIndex(selector->findData(renderer3D_OpenGL));
        if (!Check(cfg.GetInt("3D.Renderer") == renderer3D_OpenGL,
                   "OpenGL remains selectable without Vulkan")) return false;
    }
#endif
    dialog.reject();
    return Check(cfg.GetInt("3D.Renderer") == renderer3D_Vulkan && !instance->usesVulkanPresentation(),
                 "cancel retains the saved preference without retrying the failed driver");
}

bool TestVulkanBackendSelection()
{
    auto nds = std::make_unique<melonDS::NDS>();
    if (!Check(melonDS::RendererSettings{}.VulkanHighResolutionCapture,
               "Vulkan retains high-resolution captures by default")) return false;
    constexpr auto flag = "MELONDS_VULKAN_GPU_SCANOUT";
    const auto saved = qgetenv(flag);

    qunsetenv(flag);
    const auto defaultRenderer = RendererBackend::Create(*nds, renderer3D_Vulkan);
    const bool forced = qputenv(flag, "0");
    const auto overrideRenderer = RendererBackend::Create(*nds, renderer3D_Vulkan);
    if (saved.isNull()) qunsetenv(flag);
    else qputenv(flag, saved);

    const auto softwareRenderer = RendererBackend::Create(*nds, renderer3D_Software);
    bool ok = Check(dynamic_cast<melonDS::VulkanScanoutRenderer*>(defaultRenderer.get()),
                    "normal Vulkan selects GPU scanout");
    ok &= Check(forced && dynamic_cast<melonDS::VulkanScanoutRenderer*>(overrideRenderer.get()),
                "a stale environment override cannot change the Vulkan backend");
    ok &= Check(dynamic_cast<melonDS::SoftRenderer*>(softwareRenderer.get()),
                "the independent Software backend remains available");
    return ok;
}
#endif

bool TestSharedSettingsMigration()
{
    using S=melonDS::RendererSettings;
    toml::value data=toml::table();Config::Table cfg(data, "");
    cfg.SetInt("3D.Renderer",renderer3D_Vulkan);
    cfg.SetInt("3D.GL.ScaleFactor",8);
    cfg.SetBool("3D.GL.TextureScaling",false);
    cfg.SetInt("3D.GL.TextureScalingAlgorithm",int(S::GLScaleAlgorithm::XBRZ));
    cfg.SetInt("3D.GL.TextureScalingAlpha",0);
    cfg.SetBool("3D.GL.TextureScalingDeferred",false);
    cfg.SetInt("3D.Vulkan.RasterScale",3);
    cfg.SetBool("3D.Vulkan.Spline36Textures",true);
    cfg.SetInt("3D.Vulkan.TextureAlgorithm",int(S::GLScaleAlgorithm::ArtCNN));
    cfg.SetInt("3D.Vulkan.TextureAlpha",2);
    cfg.SetBool("3D.Vulkan.DeferredTextures",true);
    cfg.SetBool("3D.GL.TextureFilterSmart2D",false);
    cfg.SetBool("3D.Vulkan.Smart2DFiltering",true);
    Config::MigrateSharedRendererSettings(cfg);
    if(!Check(cfg.GetInt("3D.SharedSettingsVersion")==1&&cfg.GetInt("3D.GL.ScaleFactor")==3&&
        cfg.GetBool("3D.GL.TextureScaling")&&cfg.GetInt("3D.GL.TextureScalingAlgorithm")==int(S::GLScaleAlgorithm::ArtCNN)&&
        cfg.GetInt("3D.GL.TextureScalingAlpha")==2&&cfg.GetBool("3D.GL.TextureScalingDeferred"),
        "migration preserves the selected Vulkan backend's conflicting preferences"))return false;
    if(!Check(!cfg.GetBool("3D.GL.TextureFilterSmart2D"),
        "the retired Vulkan texture override does not replace the shared choice"))return false;
    cfg.SetInt("3D.GL.ScaleFactor",6);cfg.SetInt("3D.GL.TextureScalingAlpha",3);
    cfg.SetInt("3D.Vulkan.RasterScale",1);cfg.SetInt("3D.Vulkan.TextureAlpha",0);
    Config::MigrateSharedRendererSettings(cfg);
    if(!Check(cfg.GetInt("3D.GL.ScaleFactor")==6&&cfg.GetInt("3D.GL.TextureScalingAlpha")==3&&
        cfg.GetInt("3D.Vulkan.RasterScale")==1,
        "completed migration never reapplies stale legacy values and retains rollback keys"))return false;

    toml::value glData=toml::table();Config::Table gl(glData, "");
    gl.SetInt("3D.Renderer",renderer3D_OpenGLCompute);
    gl.SetInt("3D.GL.ScaleFactor",8);gl.SetBool("3D.GL.TextureScaling",true);
    gl.SetInt("3D.GL.TextureScalingAlgorithm",int(S::GLScaleAlgorithm::CuNNy4x32));
    gl.SetBool("3D.GL.TextureScalingSpline36Alpha",true);
    gl.SetInt("3D.Vulkan.RasterScale",2);gl.SetInt("3D.Vulkan.TextureAlpha",3);
    Config::MigrateSharedRendererSettings(gl);
    if(!Check(gl.GetInt("3D.GL.ScaleFactor")==8&&gl.GetBool("3D.GL.TextureScaling")&&
        gl.GetInt("3D.GL.TextureScalingAlgorithm")==int(S::GLScaleAlgorithm::CuNNy4x32)&&
        gl.GetInt("3D.GL.TextureScalingAlpha")==int(S::TextureAlpha::Spline36),
        "OpenGL migration keeps its settings and historical alpha migration"))return false;
    gl.SetInt("3D.GL.TextureScalingAlpha",int(S::TextureAlpha::NNEDI3));
    gl.SetInt("3D.GL.WholeScene2DScaleAlgorithm", int(S::GLScaleAlgorithm::ArtCNN));
    Config::ConstrainVideoSettings(gl,false);
    if(!Check(gl.GetInt("3D.GL.TextureScalingAlgorithm")==int(S::GLScaleAlgorithm::CuNNy4x32)&&
        gl.GetInt("3D.GL.TextureScalingAlpha")==int(S::TextureAlpha::NNEDI3),
        "lack of OpenGL compute support does not erase shared texture preferences"))return false;
    if (!Check(gl.GetInt("3D.GL.WholeScene2DScaleAlgorithm") == int(S::GLScaleAlgorithm::ArtCNN),
               "limited GL retains the requested screen algorithm")) return false;
    S effective{};effective.TextureScaling.Algorithm=S::GLScaleAlgorithm::CuNNy4x32;
    effective.WholeScene2D.Algorithm = S::GLScaleAlgorithm::ArtCNN;
    effective.TextureScaling.Alpha=S::TextureAlpha::NNEDI3;effective.ApplyComputeShaderSupport(false);
    if(!Check(effective.WholeScene2D.Algorithm==S::GLScaleAlgorithm::Spline36 && effective.TextureScaling.Algorithm==S::GLScaleAlgorithm::Spline36&&
        effective.TextureScaling.Alpha==S::TextureAlpha::Bilinear,
        "OpenGL uses supported screen and texture algorithms at execution"))return false;

    toml::value freshData=toml::table();Config::Table fresh(freshData, "");
    Config::MigrateSharedRendererSettings(fresh);
    S lighting{};
    if (!Check(!lighting.SSAO && lighting.EffectiveSSAOStrength() == 0.0f,
               "SSAO is opt-in")) return false;
    lighting.SSAO = true;
    if (!Check(lighting.SSAOStrength == 100 && lighting.EffectiveSSAOStrength() == 0.5f,
               "100% preserves the earlier 50% shading")) return false;
    lighting.SSAOStrength = 150;
    if (!Check(lighting.EffectiveSSAOStrength() == 0.75f,
               "150% preserves the earlier 75% shading")) return false;
    lighting.SSAOStrength = 401;
    if (!Check(lighting.EffectiveSSAOStrength() == 2.0f,
               "SSAO clamps to four times the default")) return false;
    if (!Check(fresh.GetInt("3D.GL.CutsceneScaler") == S::CutsceneAuto &&
               !fresh.GetBool("3D.GL.CutsceneTextures"),
               "new configurations use Auto for cutscenes and ordinary scaling for 3D surfaces")) return false;
    return Check(fresh.GetInt("3D.GL.ScaleFactor")==1&&!fresh.GetBool("3D.GL.TextureScaling")&&
        fresh.GetInt("3D.GL.TextureScalingAlpha")==0,"fresh shared settings keep the native defaults");
}

bool TestWiderMapControls(MainWindow* window)
{
    VideoSettingsDialog dialog(window);
    dialog.setAttribute(Qt::WA_DeleteOnClose, false);
    auto* method = dialog.findChild<QComboBox*>("widescreenMethod");
    auto* ratio = dialog.findChild<QComboBox*>("widescreenMode");
    auto* advanced = dialog.findChild<QCheckBox*>("cbAdvancedVideoSettings");
    auto* fixes = dialog.findChild<QCheckBox*>("widescreenGameFixes");
    auto* maps = dialog.findChild<QCheckBox*>("widescreenLoadWiderMaps");
    auto* tabs = dialog.findChild<QTabWidget*>("videoSettingsTabs");
    auto* page = dialog.findChild<QWidget*>("videoWidescreenPage");
    if (!Check(method && ratio && advanced && fixes && maps && tabs && page, "widescreen controls exist")) return false;

    dialog.show();
    advanced->setChecked(true);
    tabs->setCurrentWidget(page);
    method->setCurrentIndex(method->findData(WideMelon::Renderer));
    ratio->setCurrentIndex(ratio->findData(342));
    fixes->setChecked(false);
    QApplication::processEvents();
    if (!Check(maps->isVisible() && maps->y() > fixes->y() && maps->x() > fixes->x(),
               "the map checkbox is indented beneath game-specific fixes")) return false;
    if (!Check(fixes->isEnabled() && !maps->isEnabled(), "maps require game-specific fixes")) return false;
    fixes->setChecked(true);
    if (!Check(maps->isEnabled(), "checking fixes immediately enables maps")) return false;
    maps->setChecked(true);
    fixes->setChecked(false);
    if (!Check(!maps->isEnabled() && maps->isChecked(), "retain the inactive map preference")) return false;
    fixes->setChecked(true);
    ratio->setCurrentIndex(ratio->findData(256));
    if (!Check(!fixes->isEnabled() && !maps->isEnabled(), "4:3 disables both widescreen fixes")) return false;
    ratio->setCurrentIndex(ratio->findData(342));
    if (!Check(maps->isEnabled() && maps->isChecked(), "expanded view restores the map preference")) return false;
    if (!Check(fixes->toolTip().startsWith(QStringLiteral("<qt><table width=\"360\"")) &&
               fixes->toolTip() == fixes->whatsThis(),
               "refreshing widescreen controls preserves wrapped hover and context help")) return false;
    method->setCurrentIndex(method->findData(WideMelon::Off));
    if (!Check(fixes->isHidden() && maps->isHidden(), "hide both options outside expanded view")) return false;
    dialog.reject();

    const auto saved = WideMelon::CurrentConfiguration();
    auto view = saved;
    view.Method = WideMelon::Renderer;
    view.Width = 342;
    view.WiderMaps = true;
    view.CompatibilityFixes = false;
    const auto hooks = melonDS::WideGamePatches::PokemonMapHooks(melonDS::PokemonWideMap::White2);
    WideMelon::ApplyConfiguration(view);
    const bool inactive = !hooks.EnabledAtBoot();
    view.CompatibilityFixes = true;
    WideMelon::ApplyConfiguration(view);
    const bool active = hooks.EnabledAtBoot();
    WideMelon::ApplyConfiguration(saved);
    return Check(inactive && active, "the boot hook respects the parent setting");
}

bool TestSharedScreenControls(MainWindow* window)
{
#ifdef VULKANRENDERER_ENABLED
    using S = melonDS::RendererSettings;
    auto& cfg = window->getEmuInstance()->getGlobalConfig();
    VideoSettingsDialog dialog(window);
    dialog.setAttribute(Qt::WA_DeleteOnClose, false);
    dialog.show();
    auto* tabs = dialog.findChild<QTabWidget*>("videoSettingsTabs");
    auto* renderer = dialog.findChild<QComboBox*>("cbxVideoRenderer");
    auto* screen = dialog.findChild<QWidget*>("videoScreenPage");
    auto* experiments = dialog.findChild<QWidget*>("videoExperimentsPage");
    auto* vulkanGroup = dialog.findChild<QGroupBox*>("groupVulkanScene");
    auto* enabled = dialog.findChild<QCheckBox*>("cbWholeScene2DScale");
    auto* mode = dialog.findChild<QComboBox*>("cbxWholeScene2DScaleMode");
    auto* algorithm = dialog.findChild<QComboBox*>("cbxWholeScene2DScaleAlgorithm");
    auto* advanced = dialog.findChild<QCheckBox*>("cbAdvancedVideoSettings");
    auto* affine = dialog.findChild<QGroupBox*>("groupAffine");
    auto* highCapture = dialog.findChild<QCheckBox*>("cbVulkanHighResolutionCapture");
    auto* native3D = dialog.findChild<QCheckBox*>("cbWholeScene2DScaleFinalUpscaleRender3DNative");
    auto* downsample = dialog.findChild<QComboBox*>("cbxWholeScene2DScaleFinalUpscale3DFilter");
    auto* resolution = dialog.findChild<QComboBox*>("cbxGLResolution");
    auto* coverage = dialog.findChild<QCheckBox*>("cbWholeScene2DScaleFinalUpscale3DCoverageAware");
    auto* split = dialog.findChild<QCheckBox*>("cbWholeScene2DScaleFinalUpscale3DSplitSemantics");
    auto* sharpen = dialog.findChild<QCheckBox*>("cbWholeScene2DScaleFinalUpscale3DSharpenSplitCoverage");
    if (!Check(tabs && renderer && screen && experiments && vulkanGroup && enabled && mode && algorithm && advanced &&
        affine && highCapture && native3D && downsample &&
        resolution && coverage && split && sharpen,
        "common screen controls and Vulkan experiments exist")) return false;
    auto* slowdown = dialog.findChild<QComboBox*>("cbxWholeScene2DScaleFragmentationFallback");
    if (!slowdown) return false;
    const bool glEnabled = cfg.GetBool("3D.GL.WholeScene2DScale");
    const int glMode = cfg.GetInt("3D.GL.WholeScene2DScaleMode");
    const int glAlgorithm = cfg.GetInt("3D.GL.WholeScene2DScaleAlgorithm");
    const bool glNative = cfg.GetBool("3D.GL.WholeScene2DScaleFinalUpscaleRender3DNative");
    const std::array<const char*,4> assistKeys{"3D.GL.WholeScene2DScaleHybridWindowEdgeAssist",
        "3D.GL.WholeScene2DScaleHybridTarget2AlphaBlendAssist","3D.GL.WholeScene2DScaleHybridNativeEffectGuard",
        "3D.GL.WholeScene2DScaleHybridForeground2DBase"};
    std::array<bool,4> originalAssists;
    for(std::size_t i=0;i<assistKeys.size();++i)originalAssists[i]=cfg.GetBool(assistKeys[i]);
    const auto capture = [&](const char* name) {
        const QString path = qEnvironmentVariable("MELONDS_VIDEO_SETTINGS_CAPTURE_DIR");
        if (path.isEmpty()) return true;
        QDir directory(path);
        QApplication::processEvents();
        return directory.mkpath(".") && dialog.grab().save(directory.filePath(QString::fromLatin1(name)));
    };
    renderer->setCurrentIndex(renderer->findData(renderer3D_Vulkan));
    resolution->setCurrentIndex(1); // 2x: qualified basic Hybrid.
    advanced->setChecked(false);
    auto* texturePage = dialog.findChild<QWidget*>("videoTexturesPage");
    auto* ssao = dialog.findChild<QCheckBox*>("cbSSAO");
    auto* atlas = dialog.findChild<QCheckBox*>("cb3DTexture2DAtlasProtection");
    auto* filter = dialog.findChild<QComboBox*>("cbx3DTextureAnisotropy");
    auto* upscale = dialog.findChild<QCheckBox*>("cb3DTextureScaling");
    if (!Check(texturePage && ssao && atlas && filter && upscale, "3D enhancement controls exist")) return false;
    tabs->setCurrentWidget(texturePage);
    auto* lighting = ssao->parentWidget();
    auto* sections = lighting->parentWidget()->layout();
    if (!Check(sections && sections->indexOf(lighting) == sections->count() - 1,
               "Lighting follows all texture controls")) return false;
    auto* strength = lighting->findChild<QSlider*>("sliderSSAOStrength");
    if (!Check(strength && !strength->isVisible(), "SSAO strength starts hidden in 3D Lighting")) return false;
    ssao->click();
    if (!Check(ssao->isChecked() && !strength->isVisible(), "Basic settings show only the SSAO toggle")) return false;
    advanced->setChecked(true);
    if (!Check(strength->isVisible() && lighting->layout()->indexOf(strength->parentWidget()) ==
               lighting->layout()->indexOf(ssao) + 1, "Advanced settings show strength below the SSAO toggle") ||
        !capture("textures-vulkan-ssao.png")) return false;
    advanced->setChecked(false);
    if (!Check(ssao->isChecked() && !strength->isVisible(), "Hiding strength keeps SSAO enabled")) return false;
    ssao->click();
    const int savedAnisotropy = filter->currentIndex();
    const bool savedUpscale = upscale->isChecked();
    filter->setCurrentIndex(filter->findData(1));
    upscale->setChecked(false);
    if (!Check(atlas->parentWidget()->isHidden(), "hide the entire seams section without texture enhancements") ||
        !capture("textures-vulkan-basic.png")) return false;
    filter->setCurrentIndex(filter->findData(4));
    if (!Check(atlas->isVisible() && atlas->isEnabled(), "filtering alone restores seams options")) return false;
    filter->setCurrentIndex(filter->findData(1));
    upscale->setChecked(true);
    if (!Check(atlas->isVisible() && atlas->isEnabled(), "upscaling alone restores seams options")) return false;
    filter->setCurrentIndex(savedAnisotropy);
    upscale->setChecked(savedUpscale);
    tabs->setCurrentWidget(screen);
    enabled->setChecked(true);
    mode->setCurrentIndex(mode->findData(int(S::WholeScene2DScaleMode::FinalNativeUpscale)));
    if (!Check(enabled->isVisible() && mode->isVisible() && mode->count()==2 && algorithm->isVisible() &&
        cfg.GetBool("3D.GL.WholeScene2DScale"),
        "common Postprocessing selection requests the completed-screen Vulkan path")) return false;
    if (!Check(experiments->isAncestorOf(vulkanGroup) && vulkanGroup->isAncestorOf(highCapture) &&
        tabs->indexOf(experiments) < 0 && !dialog.findChild<QWidget*>("videoVulkanPage"),
        "Vulkan controls are grouped under advanced Experiments")) return false;
    for (const char* removed : {"cbVulkanEngineAPresentation", "cbVulkanFinalNativeUpscale", "cbxVulkanFinalUpscaleAlgorithm",
             "cbVulkanOrdinaryLayers", "cbxVulkanOrdinaryLayerAlgorithm", "cbVulkanFinal3DResolve", "cbVulkanSmart2DFiltering"})
        if (!Check(!dialog.findChild<QWidget*>(removed), "superseded Vulkan controls are absent")) return false;
    for (int i = 0; i < mode->count(); ++i)
    {
        if (mode->itemData(i).toInt() == int(S::WholeScene2DScaleMode::FinalNativeUpscale) ||
            mode->itemData(i).toInt() == int(S::WholeScene2DScaleMode::LegacyNativeUpscale) ||
            mode->itemData(i).toInt() == int(S::WholeScene2DScaleMode::HighResCompositor) ||
            mode->itemData(i).toInt() == int(S::WholeScene2DScaleMode::OverlayOperatorUpscale) ||
            mode->itemData(i).toInt() == int(S::WholeScene2DScaleMode::ConservativeHybridUpscale)) continue;
        if (!Check(!mode->model()->flags(mode->model()->index(i, 0)).testFlag(Qt::ItemIsEnabled) &&
            !mode->itemData(i, Qt::ToolTipRole).toString().isEmpty(),
            "unsupported OpenGL modes are disabled with an explanation")) return false;
    }
    advanced->setChecked(true);
    if (!Check(mode->count()==5, "advanced mode exposes all five shared screen methods")) return false;
    mode->setCurrentIndex(mode->findData(int(S::WholeScene2DScaleMode::ConservativeHybridUpscale)));
    auto* movie = dialog.findChild<QComboBox*>("cbxCutsceneScaler");
    auto* diagnostics = dialog.findChild<QGroupBox*>("groupRendererExperiments");
    auto* half = dialog.findChild<QCheckBox*>("cbCNNHalf");
    auto* vectors = dialog.findChild<QCheckBox*>("cbCuNNyVectors");
    if (!Check(movie && diagnostics && half && vectors && affine->isVisible() && movie->isVisible(),
               "advanced Hybrid shows sprite and cutscene sections")) return false;
    resolution->setCurrentIndex(0);
    if (!Check(affine->isHidden() && movie->parentWidget()->isHidden(), "native Vulkan hides inactive sections")) return false;
    resolution->setCurrentIndex(1);
    enabled->setChecked(false);
    if (!Check(affine->isHidden() && movie->parentWidget()->isHidden(), "screen scaling off hides both sections") ||
        !capture("screen-vulkan-disabled.png")) return false;
    tabs->setCurrentWidget(experiments);
    auto* experimental = qobject_cast<QGroupBox*>(half->parentWidget());
    if (!Check(experimental && experimental->isVisible() && experimental == vectors->parentWidget() &&
               diagnostics->isHidden(), "FP16 controls share a separate box and empty diagnostics stay hidden") ||
        !capture("screen-vulkan-no-diagnostics.png")) return false;
    enabled->setChecked(true);
    if (!Check(diagnostics->isVisible(), "diagnostics return with screen upscaling")) return false;
    tabs->setCurrentWidget(screen);
    if (!Check(affine->isVisible() && movie->isVisible(), "Hybrid sections return with screen upscaling")) return false;
    if (!CheckHelpWrapping(dialog)) return false;
    const int previousPolicy = slowdown->currentIndex();
    for (int i=0;i<slowdown->count();++i)
    {
        slowdown->setCurrentIndex(i);
        if (!Check(slowdown->isEnabled() && slowdown->model()->flags(slowdown->model()->index(i,0)).testFlag(Qt::ItemIsEnabled) &&
            renderer->currentData().toInt()==renderer3D_Vulkan &&
            cfg.GetInt("3D.GL.WholeScene2DScaleFragmentationFallback")==slowdown->itemData(i).toInt(),
            "Hybrid slowdown choice must remain selectable and round-trip on Vulkan")) return false;
    }
    slowdown->setCurrentIndex(previousPolicy);
    mode->setCurrentIndex(mode->findData(int(S::WholeScene2DScaleMode::HighResCompositor)));
    const int finalFallback=slowdown->findData(int(S::WholeScene2DFragmentationFallback::FinalNative));
    if (!Check(!slowdown->model()->flags(slowdown->model()->index(finalFallback,0)).testFlag(Qt::ItemIsEnabled),
        "final-native guard requires Hybrid")) return false;
    algorithm->setCurrentIndex(algorithm->findData(int(S::GLScaleAlgorithm::Spline36)));
    auto* noWrap=dialog.findChild<QCheckBox*>("cbWholeScene2DScaleNoWrapFilterTaps");
    const bool originalNoWrap=cfg.GetBool("3D.GL.WholeScene2DScaleNoWrapFilterTaps");
    if(!Check(mode->currentData().toInt()==1&&
        cfg.GetInt("3D.GL.WholeScene2DScaleMode")==mode->currentData().toInt()&&noWrap&&!noWrap->isHidden()&&noWrap->isEnabled()&&
        !downsample->isEnabled()&&native3D->isHidden()&&!affine->isVisible(),
        "High-resolution Compositor shares its real source controls and suspends unrelated policies"))return false;
    noWrap->setChecked(false);noWrap->setChecked(true);
    if(!Check(cfg.GetBool("3D.GL.WholeScene2DScaleNoWrapFilterTaps"),"source wrap-tap control writes the shared preference"))return false;
    algorithm->setCurrentIndex(algorithm->findData(int(S::GLScaleAlgorithm::CuNNy4x32)));
    if(!Check(!noWrap->isEnabled(),"non-Spline36 High-resolution mode uses GL's nearest source policy"))return false;
    algorithm->setCurrentIndex(algorithm->findData(int(S::GLScaleAlgorithm::Spline36)));
    resolution->setCurrentIndex(4);
    if(!Check(mode->currentData().toInt()==1&&noWrap->isEnabled()&&!mode->toolTip().isEmpty()&&
        mode->model()->flags(mode->model()->index(mode->findData(1),0)).testFlag(Qt::ItemIsEnabled),
        "5x keeps High-resolution Compositor and its wrap control available"))return false;
    resolution->setCurrentIndex(1);
    if(!Check(noWrap->isEnabled(),"returning to 2x restores source filtering controls"))return false;
    noWrap->setChecked(originalNoWrap);
    advanced->setChecked(true);
    mode->setCurrentIndex(mode->findData(int(S::WholeScene2DScaleMode::LegacyNativeUpscale)));
    auto* boundary=dialog.findChild<QCheckBox*>("cbWholeScene2DScaleSourceBoundaryGuard");
    auto* tint=dialog.findChild<QCheckBox*>("cbWholeScene2DScaleDebugTint");
    auto* readable=dialog.findChild<QCheckBox*>("cbReadable3DTextureCache");
    if (!Check(readable && !readable->isEnabled() && readable->toolTip().contains("Classic"),
        "Vulkan explains the Classic-only readable cache")) return false;
    for (auto choice : {S::WholeScene2DScaleMode::FinalNativeUpscale,S::WholeScene2DScaleMode::HighResCompositor,
            S::WholeScene2DScaleMode::OverlayOperatorUpscale,S::WholeScene2DScaleMode::ConservativeHybridUpscale,
            S::WholeScene2DScaleMode::LegacyNativeUpscale}) {
        mode->setCurrentIndex(mode->findData(int(choice)));
        if (!Check(tint && tint->isEnabled(),"all five common modes expose their source diagnostic"))return false;
    }
    if(!Check(tint&&tint->isEnabled()&&!tint->toolTip().isEmpty(),"Native Stack exposes its actual source diagnostic"))return false;
    tint->setChecked(true);
    if(!Check(cfg.GetInt("3D.GL.WholeScene2DScaleMode")==0&&cfg.GetInt("3D.GL.WholeScene2DScaleMode")==mode->currentData().toInt(),
        "Native Stack must update the shared mode")||
        !Check(boundary&&!boundary->isHidden()&&boundary->isEnabled(),"Native Stack exposes the working boundary control on its Compatibility tab")||
        !Check(!downsample->isEnabled(),"Native Stack uses sharp live 3D rather than downsampling"))return false;
    auto* completedScreen=dialog.findChild<QCheckBox*>("cbWholeScene2DScaleExactFinalFallback");
    if(!Check(completedScreen&&completedScreen->isEnabled()&&!completedScreen->isHidden()&&!completedScreen->toolTip().isEmpty(),
        "Native Stack exposes the completed-screen blending consumer"))return false;
    const bool savedCompleted=completedScreen->isChecked();completedScreen->setChecked(!savedCompleted);
    if(!Check(cfg.GetBool("3D.GL.WholeScene2DScaleExactFinalFallback")==!savedCompleted,
        "completed-screen checkbox must write the common preference"))return false;
    completedScreen->setChecked(savedCompleted);
    auto* foreground=dialog.findChild<QCheckBox*>("cbWholeScene2DScaleForegroundOverlay");
    if(!Check(foreground&&foreground->isEnabled()&&!foreground->isHidden()&&!foreground->toolTip().isEmpty(),
        "Native Stack exposes the completed foreground comparison"))return false;
    const bool savedForeground=foreground->isChecked();foreground->setChecked(!savedForeground);
    if(!Check(cfg.GetBool("3D.GL.WholeScene2DScaleForegroundOverlay")==!savedForeground,
        "foreground checkbox must write the common preference"))return false;
    foreground->setChecked(savedForeground);
    mode->setCurrentIndex(mode->findData(int(S::WholeScene2DScaleMode::OverlayOperatorUpscale)));
    if(!Check(tint->isEnabled()&&cfg.GetBool("3D.GL.WholeScene2DScaleDebugTint")&&!tint->toolTip().isEmpty(),
        "Overlay coloring uses the shared diagnostic preference"))return false;
    auto* rawUnderlay=dialog.findChild<QCheckBox*>("cbWholeScene2DScaleOverlayLegacyUnderlay");
    if(!Check(rawUnderlay&&!rawUnderlay->isHidden()&&rawUnderlay->isEnabled()&&!rawUnderlay->toolTip().isEmpty(),
        "Overlay exposes the raw-underlay comparison with its own help"))return false;
    const bool rawSaved=rawUnderlay->isChecked();rawUnderlay->setChecked(!rawSaved);
    if(!Check(cfg.GetBool("3D.GL.WholeScene2DScaleOverlayLegacyUnderlay")==!rawSaved,
        "raw-underlay writes the existing shared preference"))return false;
    rawUnderlay->setChecked(rawSaved);
    advanced->setChecked(false);
    if(!Check(cfg.GetInt("3D.GL.WholeScene2DScaleMode")==int(S::WholeScene2DScaleMode::OverlayOperatorUpscale)&&
        cfg.GetInt("3D.GL.WholeScene2DScaleMode")==mode->currentData().toInt(),
        "Overlay selects the common native endpoint path"))return false;
    resolution->setCurrentIndex(resolution->findData(1));
    if(!Check(cfg.GetInt("3D.GL.WholeScene2DScaleMode")==int(S::WholeScene2DScaleMode::OverlayOperatorUpscale)&&
        !mode->model()->flags(mode->model()->index(mode->findData(int(S::WholeScene2DScaleMode::OverlayOperatorUpscale)),0)).testFlag(Qt::ItemIsEnabled),
        "native resolution retains Overlay intent and disables its unavailable enhanced mode"))return false;
    resolution->setCurrentIndex(resolution->findData(4));
    mode->setCurrentIndex(mode->findData(int(S::WholeScene2DScaleMode::ConservativeHybridUpscale)));
    if(!Check(cfg.GetInt("3D.GL.WholeScene2DScaleMode")==int(S::WholeScene2DScaleMode::ConservativeHybridUpscale)&&
        cfg.GetInt("3D.GL.WholeScene2DScaleMode")==mode->currentData().toInt()&&
        enabled->isChecked(),"basic Hybrid stores shared scene intent"))return false;
    advanced->setChecked(true);
    tabs->setCurrentWidget(dialog.findChild<QWidget*>("videoExperimentsPage"));
    const std::array<const char*,4> assists{"cbWholeScene2DScaleHybridWindowEdgeAssist","cbWholeScene2DScaleHybridTarget2AlphaBlendAssist",
        "cbWholeScene2DScaleHybridNativeEffectGuard","cbWholeScene2DScaleHybridForeground2DBase"};
    for(auto name:assists){auto* control=dialog.findChild<QCheckBox*>(name);
        if(!Check(control&&control->isVisible()&&control->isEnabled()&&!control->toolTip().isEmpty(),
            "qualified Hybrid assist has an explained shared control"))return false;
        control->setChecked(false);control->setChecked(true);
    }
    if(!Check(std::all_of(assistKeys.begin(),assistKeys.end(),[&](const char* key){return cfg.GetBool(key);}),
        "shared Hybrid assists write the existing renderer-consumed preferences"))return false;
    for(auto name:{"cbWholeScene2DScaleOverlayLegacyUnderlay"}){
        auto* control=dialog.findChild<QCheckBox*>(name);
        if(!Check(control&&control->isVisible()&&control->isEnabled()&&!control->toolTip().isEmpty(),
            "qualified Hybrid raw-underlay comparison has an explained shared control"))return false;
    }
    auto* clean=dialog.findChild<QCheckBox*>("cbWholeScene2DScaleHybridCleanLegacyCandidate");
    if(!Check(tint&&tint->isVisible()&&tint->isEnabled()&&!tint->toolTip().isEmpty(),"qualified Hybrid source diagnostic uses the shared explained control"))return false;
    tint->setChecked(true);
    if(!Check(cfg.GetBool("3D.GL.WholeScene2DScaleDebugTint"),"source diagnostic writes the existing shared preference"))return false;
    tint->setChecked(false);
    if(!Check(clean&&clean->isVisible()&&clean->isEnabled()&&!clean->toolTip().isEmpty(),
        "shared clean native-stack candidate control has no enabled Vulkan consumer"))return false;
    auto* highres=dialog.findChild<QCheckBox*>("cbWholeScene2DScaleHybridStrictAffineHighRes");
    auto* source=dialog.findChild<QCheckBox*>("cbWholeScene2DScaleHybridStrictAffineSourceEnhancement");
    auto* alpha=dialog.findChild<QComboBox*>("cbxAffineAlphaReconstruction");
    auto* sampling=dialog.findChild<QComboBox*>("cbxAffineSampling");
    auto* capturedUI=dialog.findChild<QCheckBox*>("cbWholeScene2DScaleCaptureBacked");
    tabs->setCurrentWidget(screen);
    if(!Check(highres&&source&&alpha&&sampling&&highres->isEnabled(),"Vulkan exposes the shared geometry control"))return false;
    auto* captureWriter=dialog.findChild<QCheckBox*>("cbVulkanHighResolutionCapture");
    captureWriter->setChecked(true);
    highres->setChecked(false);
    if (!Check(highres->isVisible() && !alpha->isVisible() && !sampling->isVisible(),
               "keep the sprite switch and hide unavailable sampling options")) return false;
    if(!Check(capturedUI&&capturedUI->isEnabled()&&!capturedUI->toolTip().isEmpty(),"capture enhancement is independent of affine reconstruction"))return false;
    captureWriter->setChecked(false);
    if(!Check(!capturedUI->isEnabled(),"capture enhancement needs a high-resolution capture producer"))return false;
    captureWriter->setChecked(true);
    if(!Check(!source->isEnabled()&&!alpha->isEnabled()&&!sampling->isEnabled(),"shared source options require high-resolution geometry"))return false;
    highres->setChecked(true);source->setChecked(true);
    const bool captureProducer=cfg.GetBool("3D.Vulkan.HighResolutionCapture");
    if(!Check(capturedUI->isEnabled(),"qualified Hybrid exposes its shared captured-UI reader"))return false;
    capturedUI->setChecked(false);capturedUI->setChecked(true);
    if(!Check(cfg.GetBool("3D.GL.WholeScene2DScaleCaptureBacked")&&cfg.GetBool("3D.Vulkan.HighResolutionCapture")==captureProducer,
        "captured UI writes the shared reader preference independently of the capture producer"))return false;
    if(!Check(source->isVisible()&&alpha->isVisible()&&sampling->isVisible()&&
        source->isEnabled()&&alpha->isEnabled()&&sampling->isEnabled(),"qualified Vulkan sources show and enable shared coverage and sampling controls"))return false;
    for(auto name:{"cbWholeScene2DScaleHybridStrictAffineConnectedSources","cbWholeScene2DScaleHybridStrictAffineOpaqueAssemblies","cbWholeScene2DScaleHybridStrictAffineMaskedOBJMLAA"})
        if(!Check(dialog.findChild<QCheckBox*>(name)->isVisible(),"Vulkan advanced assembly and edge controls must be visible"))return false;
    const int nnediIndex=alpha->findData(int(S::AffineAlphaReconstruction::NNEDI3));
    if(!Check(nnediIndex>=0&&alpha->model()->flags(alpha->model()->index(nnediIndex,0)).testFlag(Qt::ItemIsEnabled),
        "explicit NNEDI3 transparency must be selectable on Vulkan without OpenGL Compute"))return false;
    for(int value=0;value<6;++value){alpha->setCurrentIndex(alpha->findData(value));
        if(!Check(cfg.GetInt("3D.GL.HybridAffineAlpha")==value,"shared Vulkan alpha choices retain the common serialized policy"))return false;}
    for(int value=0;value<2;++value){sampling->setCurrentIndex(sampling->findData(value));
        if(!Check(cfg.GetInt("3D.GL.HybridAffineSampling")==value,"Vulkan sampling writes the shared preference"))return false;}
    source->setChecked(false);
    auto* companionText=dialog.findChild<QCheckBox*>("cbWholeScene2DScaleHybridStrictAffineTopTextBG");
    if(!Check(companionText&&companionText->isEnabled(),"ordinary companion text RGB is independent of affine artwork upscaling"))return false;
    source->setChecked(true);
    for(auto name:{"cbWholeScene2DScaleHybridStrictAffineMaskedOBJMLAA"}){
        auto* control=dialog.findChild<QCheckBox*>(name);
        if(!Check(control&&control->isEnabled()&&!control->toolTip().isEmpty(),"qualified final smoothing uses the shared control and explains its fallback scope"))return false;
    }
    auto* premultiplied=dialog.findChild<QCheckBox*>("cbNNEDI3PremultipliedRGB");
    const int savedAlgorithm=algorithm->currentData().toInt();
    algorithm->setCurrentIndex(algorithm->findData(int(S::GLScaleAlgorithm::NNEDI3)));
    alpha->setCurrentIndex(alpha->findData(int(S::AffineAlphaReconstruction::NNEDI3)));
    if(!Check(premultiplied&&premultiplied->isEnabled(),"matching NNEDI3 enables shared premultiplied RGB"))return false;
    premultiplied->setChecked(false);premultiplied->setChecked(true);
    if(!Check(!capturedUI->isEnabled()&&cfg.GetBool("3D.GL.WholeScene2DScaleCaptureBacked"),"active premultiplied RGB suspends captured UI without erasing intent"))return false;
    if(!Check(cfg.GetBool("3D.GL.HybridNNEDI3PremultipliedRGB"),"shared premultiplied control writes its renderer preference"))return false;
    alpha->setCurrentIndex(alpha->findData(int(S::AffineAlphaReconstruction::Bilinear)));
    if(!Check(capturedUI->isEnabled(),"inactive saved premultiplied preference does not disable captured UI"))return false;
    if(!Check(!premultiplied->isEnabled()&&cfg.GetBool("3D.GL.HybridNNEDI3PremultipliedRGB"),"other alpha policies preserve inactive premultiplied preference"))return false;
    alpha->setCurrentIndex(alpha->findData(int(S::AffineAlphaReconstruction::Automatic)));
    if(!Check(premultiplied->isEnabled(),"automatic NNEDI3 coverage enables premultiplied color"))return false;
    algorithm->setCurrentIndex(algorithm->findData(savedAlgorithm));
    if(!capture("screen-vulkan-hybrid-options.png"))return false;
    tabs->setCurrentWidget(screen);
    if(!capture("screen-vulkan-hybrid.png"))return false;
    resolution->setCurrentIndex(4); // 5x keeps Hybrid and common source controls.
    if(!Check(capturedUI->isEnabled()&&cfg.GetBool("3D.GL.WholeScene2DScaleCaptureBacked"),"higher-scale capture reader remains available"))return false;
    const int hybrid=mode->findData(int(S::WholeScene2DScaleMode::ConservativeHybridUpscale));
    if(!Check(cfg.GetInt("3D.GL.WholeScene2DScaleMode")==4&&mode->currentData().toInt()==4&&
        mode->model()->flags(mode->model()->index(hybrid,0)).testFlag(Qt::ItemIsEnabled)&&
        !mode->toolTip().isEmpty()&&dialog.findChild<QCheckBox*>(assists[0])->isEnabled()&&affine->isEnabled(),
        "higher Hybrid output scale preserves its shared controls"))return false;
    resolution->setCurrentIndex(0); // 1x retains intent and uses Postprocessing.
    if(!Check(mode->currentData().toInt()==4&&!dialog.findChild<QCheckBox*>(assists[0])->isEnabled(),
        "native resolution retains inactive Hybrid preference"))return false;
    resolution->setCurrentIndex(3); // 4x reactivates the saved mode.
    if(!Check(mode->currentData().toInt()==4&&dialog.findChild<QCheckBox*>(assists[0])->isEnabled(),
        "return to qualified scale restores Hybrid and its assist controls"))return false;
    {
        const auto originalView = WideMelon::CurrentConfiguration();
        auto wide = originalView;
        wide.Width = 342;
        wide.Method = WideMelon::Renderer;
        WideMelon::ApplyConfiguration(wide);
        bool available = true;
        for (auto choice : {S::WholeScene2DScaleMode::FinalNativeUpscale,
                            S::WholeScene2DScaleMode::OverlayOperatorUpscale,
                            S::WholeScene2DScaleMode::ConservativeHybridUpscale})
        {
            mode->setCurrentIndex(mode->findData(int(choice)));
            available &= !native3D->isHidden() && native3D->isEnabled();
        }
        WideMelon::ApplyConfiguration(originalView);
        if (!Check(available, "expanded view exposes native 3D in all three supported modes")) return false;
    }
    mode->setCurrentIndex(mode->findData(int(S::WholeScene2DScaleMode::FinalNativeUpscale)));
    if(!Check(cfg.GetInt("3D.GL.WholeScene2DScaleMode")==2&&!dialog.findChild<QCheckBox*>(assists[0])->isEnabled(),
        "Postprocessing selection retires Hybrid intent and inactive assist controls"))return false;
    advanced->setChecked(false);
    for (int i = 0; i < algorithm->count(); ++i)
    {
        if (!Check(algorithm->model()->flags(algorithm->model()->index(i, 0)).testFlag(Qt::ItemIsEnabled),
            "Vulkan screen models do not require OpenGL compute availability")) return false;
        algorithm->setCurrentIndex(i);
        if (!Check(cfg.GetInt("3D.GL.WholeScene2DScaleAlgorithm") == algorithm->currentData().toInt(),
            "the shared algorithm control saves the selected filter")) return false;
    }
    if (!Check(affine->isHidden() && !affine->isEnabled(),
        "Postprocessing hides Hybrid sprite controls")) return false;
    if (!Check(native3D->isEnabled() && !native3D->toolTip().isEmpty(),
        "completed-screen modes expose the real native-3D producer choice")) return false;
    native3D->setChecked(true);
    if (!Check(ssao->isEnabled(), "Postprocessing can shade a native-resolution 3D input")) return false;
    if(!Check(cfg.GetBool("3D.GL.WholeScene2DScaleFinalUpscaleRender3DNative")&&
        enabled->isChecked()&&mode->currentData().toInt()==2&&
        !downsample->isEnabled()&&!coverage->isEnabled()&&!split->isEnabled()&&!sharpen->isEnabled(),
        "native-3D shares its preference, preserves the screen mode and suspends high-resolution resolve tuning"))return false;
    native3D->setChecked(false);
    if (!capture("screen-vulkan.png")) return false;
    advanced->setChecked(true);
    tabs->setCurrentWidget(dialog.findChild<QWidget*>("videoCompatibilityPage"));
    resolution->setCurrentIndex(3); // 4x
    if (!Check(downsample->isVisible() && downsample->isEnabled() && coverage->isEnabled(),
        "shared resolve tuning is available for the Vulkan consumer")) return false;
    auto* legacyFilter=dialog.findChild<QCheckBox*>("cbWholeScene2DScaleLegacyFilteredCapture");
    if (!Check(legacyFilter && capturedUI->isVisible() && capturedUI->isEnabled(),
               "Postprocessing can enable capture without switching back to Hybrid")) return false;
    const bool savedFilter=legacyFilter->isChecked();
    legacyFilter->setChecked(true);
    capturedUI->click();
    if (!Check(!cfg.GetBool("3D.GL.WholeScene2DScaleCaptureBacked") && !legacyFilter->isEnabled() &&
               legacyFilter->isChecked(), "capture off suspends legacy filtering without losing the preference")) return false;
    capturedUI->click();
    if (!Check(cfg.GetBool("3D.GL.WholeScene2DScaleCaptureBacked") && legacyFilter->isEnabled() &&
               cfg.GetBool("3D.GL.WholeScene2DScaleLegacyFilteredCapture"), "capture restores legacy filtering")) return false;
    highCapture->setChecked(false);
    if (!Check(!capturedUI->isEnabled() && !legacyFilter->isEnabled() && capturedUI->isChecked(),
               "Vulkan Postprocessing needs a high-resolution capture producer")) return false;
    highCapture->setChecked(true);
    if (!Check(capturedUI->isEnabled() && legacyFilter->isEnabled(), "restoring the producer reactivates both controls")) return false;
    legacyFilter->setChecked(savedFilter);
    coverage->setChecked(false); coverage->setChecked(true);
    split->setChecked(false);
    if (!Check(sharpen->isHidden() && !sharpen->isEnabled(), "coverage sharpening depends on split semantics")) return false;
    split->setChecked(true); sharpen->setChecked(true);
    downsample->setCurrentIndex(downsample->findData(int(S::FinalUpscale3DDownsampleFilter::Linear)));
    resolution->setCurrentIndex(2); // 3x: the center-sample Linear resolve remains selectable.
    const int linear = downsample->findData(int(S::FinalUpscale3DDownsampleFilter::Linear));
    if (!Check(downsample->model()->flags(downsample->model()->index(linear, 0)).testFlag(Qt::ItemIsEnabled) &&
        cfg.GetInt("3D.GL.WholeScene2DScaleFinalUpscale3DFilter") == int(S::FinalUpscale3DDownsampleFilter::Linear) &&
        cfg.GetBool("3D.GL.WholeScene2DScaleFinalUpscale3DCoverageAware") &&
        cfg.GetBool("3D.GL.WholeScene2DScaleFinalUpscale3DSharpenSplitCoverage"),
        "3x Linear remains selectable with coverage and split semantics")) return false;
    resolution->setCurrentIndex(0);
    if (!Check(!downsample->isEnabled(), "native raster does not expose inactive resolve tuning")) return false;
    resolution->setCurrentIndex(3);
    if (!Check(downsample->isEnabled() &&
        downsample->model()->flags(downsample->model()->index(linear, 0)).testFlag(Qt::ItemIsEnabled),
        "returning to a qualified scale restores filter availability")) return false;
    native3D->setChecked(glNative);
    if (!capture("screen-vulkan-resolve.png")) return false;
    tabs->setCurrentWidget(dialog.findChild<QWidget*>("videoExperimentsPage"));
    if (!capture("screen-vulkan-resolve-coverage.png")) return false;
    tabs->setCurrentWidget(screen);
    const int sharedModel = algorithm->currentData().toInt();
    const int sharedMode = mode->currentData().toInt();
    if (!Check(cfg.GetBool("3D.GL.WholeScene2DScale") &&
        cfg.GetInt("3D.GL.WholeScene2DScaleMode") == sharedMode &&
        cfg.GetInt("3D.GL.WholeScene2DScaleAlgorithm") == sharedModel &&
        cfg.GetBool("3D.GL.WholeScene2DScaleFinalUpscaleRender3DNative") == glNative,
        "The shared controls preserve the shared named mode and algorithm")) return false;
    tabs->setCurrentWidget(experiments);
    if (!Check(highCapture->isVisible() && highCapture->isChecked(), "Advanced Vulkan options default to high-resolution capture")) return false;
    advanced->setChecked(false);
    if (!CheckHelpWrapping(dialog)) return false;
    if (!Check(!highCapture->isVisible() && vulkanGroup->isHidden(), "basic Vulkan settings hide the experiments group")) return false;
    auto* splitting = dialog.findChild<QCheckBox*>("cbBetterPolygons");
    renderer->setCurrentIndex(renderer->findData(renderer3D_Software));
    if (!Check(splitting && splitting->isHidden(), "Software hides improved polygon splitting")) return false;
    renderer->setCurrentIndex(renderer->findData(renderer3D_Vulkan));
    advanced->setChecked(true);
    if (!Check(splitting->isHidden(), "Vulkan hides improved polygon splitting")) return false;
    tabs->setCurrentWidget(experiments);
    if (!Check(highCapture->isVisible(), "switching back restores the capture option")) return false;
    if (!capture("screen-vulkan-options.png")) return false;
#ifdef OGLRENDERER_ENABLED
    const int gl = renderer->findData(renderer3D_OpenGL);
    if (gl >= 0)
    {
        const int compute=renderer->findData(renderer3D_OpenGLCompute);
        if (compute>=0 && window->supportsComputeShaders()) {
            renderer->setCurrentIndex(compute);
            if (!Check(splitting->isHidden(), "Compute hides improved polygon splitting")) return false;
            if (!Check(!readable->isEnabled(),"Compute shares the readable-cache restriction")) return false;
        }
        renderer->setCurrentIndex(gl);
        tabs->setCurrentWidget(dialog.findChild<QWidget*>("videoCompatibilityPage"));
        if (!Check(splitting->isVisible() && splitting->isEnabled(),
                   "Classic exposes improved polygon splitting in Compatibility")) return false;
        if (!Check(readable->isEnabled(),"Classic OpenGL owns the readable-cache diagnostic")) return false;
        tabs->setCurrentWidget(screen);
        if (!Check(vulkanGroup->isHidden() && enabled->isChecked() &&
            mode->currentData().toInt() == sharedMode && algorithm->currentData().toInt() == sharedModel,
            "switching to OpenGL restores its common controls and hides the Vulkan group")) return false;
        algorithm->setCurrentIndex(algorithm->findData(int(S::GLScaleAlgorithm::XBRZ)));
        mode->setCurrentIndex(mode->findData(int(S::WholeScene2DScaleMode::ConservativeHybridUpscale)));
        enabled->setChecked(false);
        if (!Check(!diagnostics->isHidden() && affine->isHidden() && movie->parentWidget()->isHidden(),
                   "Classic retains its texture cache diagnostic without screen upscaling")) return false;
        renderer->setCurrentIndex(renderer->findData(renderer3D_Vulkan));
        if (!Check(splitting->isHidden(), "Leaving Classic hides improved polygon splitting")) return false;
        if (!Check(!enabled->isChecked() && mode->currentData().toInt() == int(S::WholeScene2DScaleMode::ConservativeHybridUpscale),
                   "OpenGL disable carries over to Vulkan and retains Hybrid")) return false;
        enabled->setChecked(true);
        if (!Check(algorithm->currentData().toInt() == int(S::GLScaleAlgorithm::XBRZ),
                   "re-enabling Vulkan uses the shared filter")) return false;
        QWidget* const spriteControls[] = {
            highres, source, alpha, sampling, premultiplied,
            dialog.findChild<QWidget*>("cbWholeScene2DScaleHybridStrictAffineConnectedSources"),
            dialog.findChild<QWidget*>("cbWholeScene2DScaleHybridStrictAffineOpaqueAssemblies"),
            dialog.findChild<QWidget*>("cbWholeScene2DScaleHybridStrictAffineMaskedOBJMLAA")
        };
        QStringList sharedHelp;
        for (int backend : {gl, compute, renderer->findData(renderer3D_Vulkan)})
        {
            if (backend < 0) continue;
            renderer->setCurrentIndex(backend);
            if (!Check(enabled->isChecked() && mode->currentData().toInt() == int(S::WholeScene2DScaleMode::ConservativeHybridUpscale) &&
                       algorithm->currentData().toInt() == int(S::GLScaleAlgorithm::XBRZ),
                       "named screen settings carry across all hardware backends")) return false;
            QStringList descriptions;
            for (QWidget* control : spriteControls)
            {
                if (!Check(control && !control->toolTip().isEmpty() && control->toolTip()==control->whatsThis() &&
                           !descriptions.contains(control->toolTip()), "each sprite and background option needs its own help")) return false;
                descriptions.append(control->toolTip());
            }
            if (sharedHelp.isEmpty()) sharedHelp=descriptions;
            if (!Check(sharedHelp==descriptions, "sprite and background help must survive renderer changes")) return false;
        }
        using Mode = S::WholeScene2DScaleMode;
        const QString algorithmHelp=algorithm->toolTip();
        mode->setCurrentIndex(mode->findData(int(Mode::HighResCompositor)));
        mode->setCurrentIndex(mode->findData(int(Mode::FinalNativeUpscale)));
        if (!Check(!algorithmHelp.isEmpty() && algorithm->toolTip()==algorithmHelp,
                   "leaving High-resolution Compositor preserves algorithm-specific help")) return false;

        // Switch in both directions without changing the algorithm. Blocked
        // combo signals used to leave the previous renderer's help in place.
        const auto checkScreenControls = [&](S::WholeScene2DScaleMode method, bool native) {
            mode->setCurrentIndex(mode->findData(int(method)));
            native3D->setChecked(native);
            QMap<QString, QString> reference;
            for (int backend : {gl, compute, renderer->findData(renderer3D_Vulkan), gl})
            {
                if (backend < 0) continue;
                renderer->setCurrentIndex(backend);
                if (!Check(mode->currentData().toInt()==int(method) && !mode->toolTip().isEmpty() &&
                           mode->toolTip()==mode->currentData(Qt::ToolTipRole).toString(),
                           "mode and dropdown help follow the selected method")) return false;
                QStringList descriptions;
                for (auto* control : dialog.findChildren<QWidget*>())
                {
                    const QString name=control->objectName();
                    if (!name.contains("WholeScene2DScale") ||
                        !(qobject_cast<QCheckBox*>(control) || qobject_cast<QComboBox*>(control))) continue;
                    const QString help=control->toolTip();
                    if (!control->isHidden())
                    {
                        if (!Check(!help.isEmpty() && help==control->whatsThis() && !descriptions.contains(help),
                                   qPrintable(name+" needs distinct hover and context help"))) return false;
                        descriptions.append(help);
                    }
                    const QString state=control->isHidden() ? QStringLiteral("hidden") :
                        QString::number(control->isEnabled())+help;
                    if (!reference.contains(name)) reference.insert(name,state);
                    else if (!Check(reference.value(name)==state,
                        qPrintable(QString("%1 differs on %2 in %3").arg(name,renderer->currentText(),mode->currentText())))) return false;
                }
            }
            return true;
        };
        for (auto method : {Mode::ConservativeHybridUpscale, Mode::LegacyNativeUpscale,
                            Mode::OverlayOperatorUpscale, Mode::HighResCompositor, Mode::FinalNativeUpscale})
        {
            if (!checkScreenControls(method,false)) return false;
            if (!Check(affine->isHidden()==(method!=Mode::ConservativeHybridUpscale) &&
                       downsample->isHidden()!=S::SupportsNative3DProducer(method),
                       "only applicable sprite and downsample groups are shown")) return false;
        }
        if (!checkScreenControls(Mode::FinalNativeUpscale,true) ||
            !Check(downsample->isHidden() && coverage->isHidden() && split->isHidden() && sharpen->isHidden(),
                   "native 3D hides downsampling and coverage controls")) return false;
        native3D->setChecked(glNative);
        mode->setCurrentIndex(mode->findData(int(Mode::ConservativeHybridUpscale)));
        renderer->setCurrentIndex(gl);
        advanced->setChecked(false);
        if (!capture("screen-opengl.png")) return false;
    }
#endif
    // A config saved with the retired custom path must reopen on the shared mode and filter.
    cfg.SetInt("3D.Renderer", renderer3D_Vulkan);
    cfg.SetBool("3D.Vulkan.OrdinaryLayerReconstruction", true);
    cfg.SetInt("3D.Vulkan.FinalUpscaleAlgorithm", int(S::GLScaleAlgorithm::Spline36));
    cfg.SetInt("3D.GL.WholeScene2DScaleMode", int(S::WholeScene2DScaleMode::FinalNativeUpscale));
    cfg.SetInt("3D.GL.WholeScene2DScaleAlgorithm", int(S::GLScaleAlgorithm::CuNNy4x32));
    VideoSettingsDialog reopened(window);
    reopened.setAttribute(Qt::WA_DeleteOnClose, false);
    if (!Check(reopened.findChild<QComboBox*>("cbxWholeScene2DScaleMode")->currentData().toInt() ==
            int(S::WholeScene2DScaleMode::FinalNativeUpscale) &&
        reopened.findChild<QComboBox*>("cbxWholeScene2DScaleAlgorithm")->currentData().toInt() ==
            int(S::GLScaleAlgorithm::CuNNy4x32), "reopening ignores retired Vulkan overrides")) return false;
    reopened.reject();
    dialog.reject();
    if(!Check(cfg.GetInt("3D.GL.WholeScene2DScaleMode")==glMode && cfg.GetInt("3D.GL.WholeScene2DScaleAlgorithm")==glAlgorithm &&
              cfg.GetBool("3D.GL.WholeScene2DScale")==glEnabled,"Cancel restores the opening Vulkan scene intent"))return false;
    for(std::size_t i=0;i<assistKeys.size();++i)if(!Check(cfg.GetBool(assistKeys[i])==originalAssists[i],
        "Cancel restores shared Hybrid assist preferences"))return false;
#else
    Q_UNUSED(window);
#endif
    return true;
}

bool TestVulkanRecommendedSettings(MainWindow* window)
{
#ifdef VULKANRENDERER_ENABLED
    using S=melonDS::RendererSettings;
    auto& cfg=window->getEmuInstance()->getGlobalConfig();auto& view=window->getWindowConfig();
    VideoSettingsDialog restore(window);restore.setAttribute(Qt::WA_DeleteOnClose,false);
    for (auto method : {Config::DisplayAutomatic, Config::DisplayOpenGL, Config::DisplayQt}){
        cfg.SetInt("3D.Renderer",renderer3D_Vulkan);cfg.SetInt("Screen.DisplayMethod", method);
        cfg.SetInt("3D.GL.ScaleFactor",3);cfg.SetInt("3D.GL.TextureAnisotropy",1);
        cfg.SetInt("3D.SSAOStrengthPercent", 84);
        cfg.SetBool("3D.GL.WholeScene2DScale",false);
        cfg.SetInt("3D.GL.WholeScene2DScaleMode",int(S::WholeScene2DScaleMode::HighResCompositor));
        cfg.SetInt("3D.GL.WholeScene2DScaleAlgorithm",int(S::GLScaleAlgorithm::CuNNy4x32));
        cfg.SetBool("3D.GL.TextureScaling",true);cfg.SetInt("3D.GL.TextureScalingAlgorithm",int(S::GLScaleAlgorithm::NNEDI3));
        cfg.SetBool("3D.Vulkan.HighResolutionCapture",false);
        cfg.SetInt("3D.Vulkan.ArtworkAlgorithm",int(S::GLScaleAlgorithm::CuNNy4x32));
        view.SetBool("ScreenFilter",false);const bool sharpen=view.GetBool("ScreenSharpen"),ghost=view.GetBool("ScreenLCDGhosting");
        VideoSettingsDialog dialog(window);dialog.setAttribute(Qt::WA_DeleteOnClose,false);dialog.show();
        auto* preset=dialog.findChild<QPushButton*>("btnRecommendedDefaults");
        if(!Check(preset&&preset->isEnabled(),"Vulkan recommended settings must be available"))return false;
        preset->click();QApplication::processEvents();
        if (!Check(cfg.GetInt("3D.SSAOStrengthPercent") == 100 &&
                   dialog.findChild<QSlider*>("sliderSSAOStrength")->value() == 100,
                   "Recommended restores 100% SSAO strength")) return false;
        if(!Check(cfg.GetInt("3D.Renderer")==renderer3D_Vulkan&&cfg.GetInt("Screen.DisplayMethod")==method&&
            cfg.GetInt("3D.GL.ScaleFactor")==4&&cfg.GetInt("3D.GL.TextureAnisotropy")==4&&
            !cfg.GetBool("3D.GL.TextureScaling")&&cfg.GetInt("3D.GL.TextureScalingAlgorithm")==int(S::GLScaleAlgorithm::NNEDI3)&&
            cfg.GetBool("3D.Vulkan.HighResolutionCapture"),
            "recommended settings do not activate Vulkan's actual 4x Hybrid/filter/capture consumers"))return false;
        for(const char* key:{"3D.GL.WholeScene2DScaleHybridCleanLegacyCandidate","3D.GL.WholeScene2DScaleHybridWindowEdgeAssist",
            "3D.GL.WholeScene2DScaleHybridTarget2AlphaBlendAssist","3D.GL.WholeScene2DScaleHybridForeground2DBase",
            "3D.GL.WholeScene2DScaleHybridStrictAffineHighRes","3D.GL.WholeScene2DScaleHybridStrictAffineSourceEnhancement",
            "3D.GL.WholeScene2DScaleHybridStrictAffineConnectedSources","3D.GL.WholeScene2DScaleHybridStrictAffineOpaqueAssemblies",
            "3D.GL.WholeScene2DScaleHybridStrictAffineTopTextBG"})if(!Check(cfg.GetBool(key),"recommended shared Hybrid/source preference is missing"))return false;
        if(!Check(!cfg.GetBool("3D.GL.WholeScene2DScaleSourceBoundaryGuard")&&
            !cfg.GetBool("3D.GL.WholeScene2DScaleHybridStrictAffineMaskedOBJMLAA")&&cfg.GetInt("3D.GL.HybridAffineAlpha")==5&&
            cfg.GetInt("3D.GL.HybridAffineSampling")==0&&view.GetBool("ScreenFilter")&&
            view.GetBool("ScreenSharpen")==sharpen&&view.GetBool("ScreenLCDGhosting")==ghost&&
            cfg.GetBool("3D.GL.WholeScene2DScale")&&cfg.GetInt("3D.GL.WholeScene2DScaleMode")==4&&
            cfg.GetInt("3D.GL.WholeScene2DScaleAlgorithm")==int(S::GLScaleAlgorithm::Spline36)&&
            cfg.GetInt("3D.Vulkan.ArtworkAlgorithm")==int(S::GLScaleAlgorithm::CuNNy4x32),
            "preset overwrites inactive backend/model/presenter preferences or misses source defaults"))return false;
        auto* mode=dialog.findChild<QComboBox*>("cbxWholeScene2DScaleMode");
        auto* enabled=dialog.findChild<QCheckBox*>("cbWholeScene2DScale");
        if(!Check(mode&&mode->currentData().toInt()==4&&enabled&&enabled->isChecked()&&
            dialog.findChild<QCheckBox*>("cbVulkanHighResolutionCapture")->isChecked(),
            "preset widgets disagree with saved Vulkan intent"))return false;
        dialog.reject();
        if(!Check(cfg.GetInt("3D.GL.ScaleFactor")==3&&cfg.GetInt("3D.GL.TextureAnisotropy")==1&&
            cfg.GetBool("3D.GL.TextureScaling")&&!cfg.GetBool("3D.GL.WholeScene2DScale")&&
            !cfg.GetBool("3D.Vulkan.HighResolutionCapture")&&
            !view.GetBool("ScreenFilter"),
            "Cancel fails to restore the complete opening Vulkan preset intent"))return false;
    }
    restore.reject();
#else
    Q_UNUSED(window);
#endif
    return true;
}
}

static bool TestCutsceneComputeOptions(MainWindow* window)
{
    using Settings = melonDS::RendererSettings;
    auto& cfg = window->getEmuInstance()->getGlobalConfig();
    const char* key = "3D.GL.CutsceneScaler";
    const char* texturesKey = "3D.GL.CutsceneTextures";
    const bool originalTextures = cfg.GetBool(texturesKey);
    cfg.SetBool(texturesKey, true);
    const int original = cfg.GetInt(key);
    const int saved = Settings::CutsceneScalerIndex(Settings::GLScaleAlgorithm::ArtCNNDN);
    cfg.SetInt(key, saved);
    VideoSettingsDialog dialog(window);
    dialog.setAttribute(Qt::WA_DeleteOnClose, false);
    auto* renderer = dialog.findChild<QComboBox*>("cbxVideoRenderer");
    auto* movie = dialog.findChild<QComboBox*>("cbxCutsceneScaler");
    auto* textures = dialog.findChild<QCheckBox*>("cbCutsceneTextures");
    auto* preset = dialog.findChild<QPushButton*>("btnRecommendedDefaults");
    auto* scene = dialog.findChild<QComboBox*>("cbxWholeScene2DScaleAlgorithm");
    if (!Check(renderer && movie && scene && textures && preset && textures->isChecked() &&
               movie->count() == scene->count() + 2, "cutscene scaler and texture choices")) return false;
    const auto verify = [&](int backend, bool glCompute) {
        renderer->setCurrentIndex(renderer->findData(backend));
        if (!QMetaObject::invokeMethod(&dialog, "configureComputeOptions", Qt::DirectConnection, Q_ARG(bool, glCompute)))
            return false;
        if (!CheckHelpWrapping(dialog)) return false;
        for (int i = 0; i < movie->count(); ++i)
        {
            const int value = movie->itemData(i).toInt();
            const auto algorithm = Settings::CutsceneAlgorithm(value);
            const bool enabled = glCompute || backend == renderer3D_Vulkan || !Settings::ScaleAlgorithmRequiresCompute(algorithm);
            if (!Check(movie->model()->flags(movie->model()->index(i, 0)).testFlag(Qt::ItemIsEnabled) == enabled &&
                       movie->itemData(i, Qt::ToolTipRole).toString().isEmpty() == enabled,
                       "cutscene scaler availability and tooltip follow device support")) return false;
            if (value && value != Settings::CutsceneAuto && !Check(movie->itemText(i) == scene->itemText(scene->findData(int(algorithm))),
                                "cutscene scaler label matches the Hybrid scaler label")) return false;
        }
        return Check(movie->currentData().toInt() == saved && cfg.GetInt(key) == saved,
                     "changing capability preserves the selected cutscene scaler");
    };
    bool ok = verify(renderer3D_OpenGL, false) && verify(renderer3D_OpenGL, true);
    if (RendererBackend::VulkanAvailable())
        ok = ok && verify(renderer3D_Vulkan, false) && verify(renderer3D_OpenGL, false);
    movie->setCurrentIndex(movie->findData(Settings::CutsceneAuto));
    ok = ok && Check(movie->currentText() == "Auto" && cfg.GetInt(key) == Settings::CutsceneAuto,
                     "Auto is available and saves a distinct selection");
    textures->setChecked(false);
    ok = ok && Check(!cfg.GetBool(texturesKey) && cfg.GetInt(key) == Settings::CutsceneAuto,
                     "disabling video textures preserves the selected scaler");
    movie->setCurrentIndex(movie->findData(0));
    ok = ok && Check(!textures->isEnabledTo(movie->parentWidget()), "video texture control follows scaler Off");
    movie->setCurrentIndex(movie->findData(saved));
    ok = ok && Check(textures->isEnabledTo(movie->parentWidget()) && !textures->isChecked(),
                     "re-enabling cutscenes preserves the video texture preference");
    for (int i = 0; i < scene->count(); ++i)
    {
        const auto algorithm = Settings::GetScaleAlgorithm(scene->itemData(i).toInt());
        ok = ok && Check(Settings::ResolveCutsceneScaler(Settings::CutsceneAuto, algorithm) ==
                         Settings::CutsceneScalerIndex(algorithm) &&
                         Settings::ResolveCutsceneScaler(saved, algorithm) == saved &&
                         Settings::ResolveCutsceneScaler(0, algorithm) == 0,
                         "only Auto follows the active Hybrid algorithm");
    }
    const auto verifyPreset = [&](int backend) {
        renderer->setCurrentIndex(renderer->findData(backend));
        textures->setChecked(true);
        movie->setCurrentIndex(movie->findData(0));
        auto* half = dialog.findChild<QCheckBox*>("cbCNNHalf");
        auto* vectors = dialog.findChild<QCheckBox*>("cbCuNNyVectors");
        if (!half || !vectors) return false;
        half->setChecked(true);
        vectors->setChecked(true);
        preset->click();
        if (!Check(!half->isChecked() && !cfg.GetBool("3D.GL.CNNHalf") && !vectors->isChecked() &&
                   !vectors->isEnabled() && !cfg.GetBool("3D.GL.CuNNyVectors"), "Recommended restores FP32")) return false;
        return Check(movie->currentData().toInt() == Settings::CutsceneAuto &&
                     cfg.GetInt(key) == Settings::CutsceneAuto &&
                     textures->isEnabledTo(movie->parentWidget()) && !textures->isChecked() &&
                     !cfg.GetBool(texturesKey), "Recommended enables Auto and leaves video on 3D surfaces opt-in");
    };
    ok = ok && verifyPreset(renderer3D_OpenGL);
    if (RendererBackend::VulkanAvailable())
        ok = ok && verifyPreset(renderer3D_Vulkan);
    dialog.reject();
    ok = ok && Check(cfg.GetBool(texturesKey) && cfg.GetInt(key) == saved,
                     "Cancel restores the original cutscene scaler and video texture preference");
    cfg.SetBool(texturesKey, originalTextures);
    cfg.SetInt(key, original);
    return ok;
}

static bool TestAFPolicy()
{
    using namespace melonDS::TextureAF;
    Filter filter;
    if (!Check(filter.Implementation == Mode::Automatic, "automatic AF default")) return false;
    Output out{};
    if (!Check(Evaluate(out)==Result::Inconclusive,"empty AF readback")) return false;
    for (int i=0; i<Width*Height; ++i)
    {
        const int group=(i%Width)/8;
        auto& pixel=out[i];
        pixel={0,128,32,255};
        if (i>=Width*Height/2) pixel[2]=224;
        // Deliberately model the directional probes as plain trilinear.
        if (group==2 || group==3 || group>=6) pixel[0]=96;
    }
    if (!Check(Evaluate(out)==Result::Passed,"soft directional filtering is allowed")) return false;
    auto swapped=out;
    for(auto& p:swapped) p[2]=p[2]==32 ? 224 : 32;
    if (!Check(Evaluate(swapped)==Result::WrongLayer,"detect wrong texture array layer")) return false;
    for(int i=0; i<Width*Height; ++i)
    {
        const int group=(i%Width)/8;
        out[i][0]=(group==0 || group==2) ? 0 : 96;
    }
    if (!Check(Evaluate(out)==Result::WrongGradient,"detect implicit gradients in explicit lookup")) return false;
    int calls=0;
    auto probe=[&] { ++calls; return Evaluate(out); };
    filter.Anisotropy=8;
    if(!Check(Select(filter,16,"test-failure",probe)==8 &&
              Select(filter,16,"test-failure",probe)==8 && calls==1,
              "cache the failed AF test")) return false;
    filter.Implementation=Mode::Hardware;
    if(!Check(!Select(filter,16,"test-failure",probe),"hardware overrides a cached failure")) return false;
    filter.Implementation=Mode::Manual;
    if(!Check(Select(filter,1,"test-manual",probe)==8,"manual without driver support")) return false;
    filter.Implementation=Mode::Automatic;
    if(!Check(!Select(filter,1,"test-unsupported",probe),"unsupported driver keeps trilinear")) return false;
    filter.Anisotropy=Filter::Trilinear;
    if(!Check(!Select(filter,16,"test-trilinear",probe) && calls==1,"skip AF probe when inactive")) return false;
    filter.Anisotropy=8;
    out={};
    return Check(!Select(filter,16,"test-inconclusive",probe) && calls==2,
                 "inconclusive readback keeps driver AF");
}

int RunVideoSettingsTests(MainWindow* window)
{
    if (!TestAFPolicy()) return 1;
    if (!TestSharedSettingsMigration()) return 1;
#ifdef VULKANRENDERER_ENABLED
    if (!TestVulkanBackendSelection()) return 1;
    const bool requireUnavailable = qEnvironmentVariableIsSet("MELONDS_TEST_NO_VULKAN");
    if (!RendererBackend::VulkanAvailable())
        return TestUnavailableVulkan(window) && TestCutsceneComputeOptions(window) ? 0 : 1;
    if (!Check(!requireUnavailable, "the missing Vulkan driver control must fail the probe")) return 1;
#endif
    if (!TestCutsceneComputeOptions(window)) return 1;
    if (!TestWiderMapControls(window)) return 1;
    if (!TestSharedScreenControls(window)) return 1;
    if (!TestVulkanRecommendedSettings(window)) return 1;
    auto& cfg = window->getEmuInstance()->getGlobalConfig();
    const int originalMethod = cfg.GetInt("Screen.DisplayMethod");
    const bool originalSmart2D=cfg.GetBool("3D.GL.TextureFilterSmart2D");
    const int originalAF=cfg.GetInt("3D.GL.AFImplementation");
    const bool originalLegacyAlpha=cfg.GetBool("3D.GL.TextureScalingLegacyAlphaHandling");
    const bool originalChangePolicy=cfg.GetBool("3D.GL.TextureScalingFrequentChangePolicy");
    const bool originalScreenFilter=window->getWindowConfig().GetBool("ScreenFilter");
    VideoSettingsDialog dialog(window);
    dialog.setAttribute(Qt::WA_DeleteOnClose, false);
    int updates = 0;
    int recreates = 0;
    QObject::connect(&dialog, &VideoSettingsDialog::updateVideoSettings,
                     [&updates,&recreates](bool recreate) { ++updates; recreates += recreate; });
    dialog.show();
    QApplication::processEvents();

    auto* renderer = dialog.findChild<QComboBox*>("cbxVideoRenderer");
    auto* resolution = dialog.findChild<QComboBox*>("cbxGLResolution");
    auto* finalUpscale = dialog.findChild<QCheckBox*>("cbWholeScene2DScale");
    auto* algorithm = dialog.findChild<QComboBox*>("cbxWholeScene2DScaleAlgorithm");
    auto* capture = dialog.findChild<QCheckBox*>("cbVulkanHighResolutionCapture");
    auto* textureAlpha=dialog.findChild<QComboBox*>("cbxTextureAlpha");
    auto* textureAlgorithm=dialog.findChild<QComboBox*>("cbx3DTextureScalingAlgorithm");
    auto* textures = dialog.findChild<QCheckBox*>("cb3DTextureScaling");
    auto* deferredTextures=dialog.findChild<QCheckBox*>("cb3DTextureScalingDeferred");
    auto* smart2D=dialog.findChild<QCheckBox*>("cb3DTextureFilterSmart2D");
    auto* display = dialog.findChild<QComboBox*>("cbxDisplayMethod");
    if (!Check(renderer && resolution && finalUpscale && algorithm && capture && textures && deferredTextures && textureAlgorithm && textureAlpha && display,
               "renderer controls exist in the tabbed dialog"))
        return 1;

    const int vulkan = renderer->findData(renderer3D_Vulkan);
    if(!Check(smart2D,"smart texture fill control exists"))return 1;
#ifdef VULKANRENDERER_ENABLED
    if (!Check(vulkan >= 0, "Vulkan is reachable through the renderer selector"))
        return 1;
    if (!Check(resolution->findData(4) >= 0 &&
               algorithm->findData(static_cast<int>(melonDS::RendererSettings::GLScaleAlgorithm::XBRZ)) >= 0 &&
               algorithm->findData(static_cast<int>(melonDS::RendererSettings::GLScaleAlgorithm::NNEDI3)) >= 0,
               "Vulkan resolution and filter choices carry their backend settings values"))
        return 1;
    renderer->setCurrentIndex(vulkan);
    auto* forceAA=dialog.findChild<QCheckBox*>("cbGLMSAA");
    if(!Check(forceAA&&forceAA->isVisible()&&forceAA->isEnabled(),"Vulkan exposes the Compute-style DS AA switch"))return 1;
    forceAA->setChecked(true);
    if(!Check(cfg.GetBool("3D.GL.MSAA")&&cfg.GetInt("3D.Renderer")==renderer3D_Vulkan,"AA changes preserve the selected Vulkan renderer"))return 1;
    forceAA->setChecked(false);
    if (!Check(cfg.GetInt("3D.Renderer") == renderer3D_Vulkan &&
               resolution->isVisible() && !capture->isVisible(),
               "selecting Vulkan exposes its active controls"))
        return 1;
    if (!Check(!capture->isEnabled(), "scaled capture is inactive at native resolution"))
        return 1;
    auto* ssao = dialog.findChild<QCheckBox*>("cbSSAO");
    auto* strength = dialog.findChild<QSlider*>("sliderSSAOStrength");
    if (!Check(strength && strength->value() == 100 && strength->minimum() == 0 &&
               strength->maximum() == 400 && !strength->isVisible() && cfg.GetInt("3D.SSAOStrengthPercent") == 100,
               "SSAO strength defaults to 100% and stays hidden while unavailable")) return 1;
    if (!Check(ssao && !ssao->isChecked() && ssao->isEnabled() && !cfg.GetBool("3D.SSAO"),
               "SSAO defaults off and is available at native resolution")) return 1;
    auto* textureFilter=dialog.findChild<QComboBox*>("cbx3DTextureAnisotropy");
    if(!Check(textureFilter&&textureFilter->isEnabled()&&!textures->isEnabled(),
        "native Vulkan enables texture filtering independently of texture upscaling"))return 1;
    auto* changePolicy=dialog.findChild<QCheckBox*>("cb3DTextureScalingFrequentChangePolicy");
    if(!Check(changePolicy&&!changePolicy->isEnabled(),"native resolution leaves texture churn inactive"))return 1;
    resolution->setCurrentIndex(resolution->findData(2));textures->setChecked(true);
    const int trilinear=textureFilter->findData(melonDS::RendererSettings::TextureFilterSettings::Trilinear);
    auto* mipDepth=dialog.findChild<QComboBox*>("cbx3DTextureFilterMipDepth");
    if(!Check(trilinear>=0 && mipDepth,"trilinear option and mip selector present"))return 1;
    textureFilter->setCurrentIndex(trilinear);
    if(!Check(cfg.GetInt("3D.GL.TextureAnisotropy")==0 && mipDepth->isEnabled(),
        "trilinear saves independently of off and enables mip controls"))return 1;
    auto* implementation=dialog.findChild<QComboBox*>("cbxAFImplementation");
    if(!Check(implementation && implementation->count()==3 && !implementation->isEnabled(),
        "trilinear leaves the AF implementation inactive"))return 1;
    textureFilter->setCurrentIndex(textureFilter->findData(8));
    if(!Check(implementation->isEnabled(),"AF enables the implementation selector"))return 1;
    for(int mode : {1,2,0})
    {
        implementation->setCurrentIndex(mode);
        if(!Check(cfg.GetInt("3D.GL.AFImplementation")==mode && cfg.GetInt("3D.GL.TextureAnisotropy")==8,
            "implementation and anisotropy level are independent"))return 1;
    }
    textureFilter->setCurrentIndex(textureFilter->findData(1));
    if(!Check(changePolicy->isEnabled(),"qualified unfiltered Vulkan texture churn is shared"))return 1;
    changePolicy->setChecked(true);
    textureFilter->setCurrentIndex(textureFilter->findData(4));
    if(!Check(changePolicy->isEnabled()&&!changePolicy->toolTip().isEmpty()&&
        cfg.GetBool("3D.GL.TextureScalingFrequentChangePolicy"),
        "gradient filtering keeps the changing-texture policy selectable"))return 1;
    resolution->setCurrentIndex(0);textures->setChecked(false);
#ifdef _WIN32
    auto* general = dialog.findChild<QWidget*>("videoGeneralPage");
    dialog.findChild<QTabWidget*>("videoSettingsTabs")->setCurrentWidget(general);
    if (!Check(general && general->isAncestorOf(display) && display->isVisible() &&
               display->isEnabled() && display->currentIndex() == originalMethod,
               "General shows the saved display method")) return 1;
    const int beforeChange = recreates;
    display->setCurrentIndex(Config::DisplayQt);
    if (!Check(cfg.GetInt("Screen.DisplayMethod") == Config::DisplayQt && recreates == beforeChange + 1,
               "switching from native Vulkan to Qt recreates the window")) return 1;
#ifdef OGLRENDERER_ENABLED
    for (int backend : {renderer3D_OpenGL, renderer3D_OpenGLCompute})
    {
        const int index = renderer->findData(backend);
        const bool enabled = backend != renderer3D_OpenGLCompute || window->supportsComputeShaders();
        if (!Check(index >= 0 && renderer->model()->flags(renderer->model()->index(index, 0)).testFlag(Qt::ItemIsEnabled) == enabled,
                   "OpenGL renderer choices follow device support")) return 1;
        if (!enabled) continue;
        renderer->setCurrentIndex(index);
        if (!Check(cfg.GetInt("3D.Renderer") == backend && !display->isEnabled() &&
                   display->currentText() == "OpenGL (required)" &&
                   cfg.GetInt("Screen.DisplayMethod") == Config::DisplayQt,
                   "the OpenGL renderers require OpenGL and retain the Qt preference")) return 1;
    }
    renderer->setCurrentIndex(vulkan);
    if (!Check(display->isEnabled() && display->currentIndex() == Config::DisplayQt,
               "returning to Vulkan restores the Qt override")) return 1;
#endif
    display->setCurrentIndex(Config::DisplayAutomatic);
    {
        auto* vsync = dialog.findChild<QCheckBox*>("cbVSync");
        if (!Check(vsync && vsync->isEnabled(), "automatic Vulkan presentation supports VSync")) return 1;
        auto* filter=dialog.findChild<QCheckBox*>("cbScreenFiltering");
        auto* sharpen=dialog.findChild<QComboBox*>("cbxScreenSharpening");
        auto* ghosting=dialog.findChild<QComboBox*>("cbxScreenGhosting");
        auto* interval=dialog.findChild<QSpinBox*>("sbVSyncInterval");
        if(!Check(filter&&sharpen&&ghosting&&interval&&filter->isEnabled()&&
            sharpen->isEnabled()&&ghosting->isEnabled(),
            "native Vulkan final-image controls do not require the OpenGL fallback"))return 1;
        filter->click();
        if(!Check(window->getWindowConfig().GetBool("ScreenFilter")!=originalScreenFilter,
            "enabled native screen filtering updates the shared window preference"))return 1;
        renderer->setCurrentIndex(renderer->findData(renderer3D_Software));
        if(!Check(!vsync->isEnabled()&&!filter->isEnabled(),
            "software without a GPU presenter disables presentation controls"))return 1;
        renderer->setCurrentIndex(vulkan);
        if(!Check(vsync->isEnabled()&&filter->isEnabled(),
            "renderer switches refresh native presentation availability"))return 1;
        interval->setValue(3);
        vsync->setChecked(true);
        const int savedInterval=cfg.GetInt("Screen.VSyncInterval");
        if(!Check(interval->isEnabled()&&interval->value()==3&&
            cfg.GetInt("Screen.VSyncInterval")==savedInterval,
            "native Vulkan stores the selected presentation interval"))return 1;
#ifdef OGLRENDERER_ENABLED
        display->setCurrentIndex(Config::DisplayOpenGL);
        if(!Check(interval->isEnabled(),"OpenGL presenter restores the shared VSync interval control"))return 1;
        display->setCurrentIndex(Config::DisplayAutomatic);
        if(!Check(interval->isEnabled(),"returning to native Vulkan retains the interval control"))return 1;
#endif
        vsync->setChecked(false);
        resolution->setCurrentIndex(resolution->findData(4));
        if(!Check(!interval->isEnabled(),"refreshing settings keeps the interval inactive when VSync is off"))return 1;
        resolution->setCurrentIndex(resolution->findData(1));
    }
#else
    if (!Check(window->getEmuInstance()->usesVulkanPresentation() == ScreenPanelVulkan::supportsPlatform(),
               "automatic Vulkan follows the active Qt platform")) return 1;
#endif
    resolution->setCurrentIndex(resolution->findData(4));
    finalUpscale->setChecked(true);
    algorithm->setCurrentIndex(algorithm->findData(
        static_cast<int>(melonDS::RendererSettings::GLScaleAlgorithm::XBRZ)));
    capture->setChecked(true);
    dialog.findChild<QTabWidget*>("videoSettingsTabs")->setCurrentWidget(dialog.findChild<QWidget*>("videoTexturesPage"));
    if (!Check(textures->isVisible() && textures->isEnabled(), "cached texture scaling is available on the textures tab at enhanced resolution")) return 1;
    if(!Check(!textureAlgorithm->isEnabled()&&textureAlgorithm->count()==6,"all texture models are visible and require texture enhancement"))return 1;
    if(!Check(!textureAlpha->isEnabled()&&textureAlpha->count()==4,"independent supported alpha choices are visible"))return 1;
    textures->setChecked(true);
    if(!Check(!dialog.findChild<QCheckBox*>("cb3DTextureScalingQualityAlphaHandling"),
              "redundant transparent-edge padding option is absent"))return 1;
    auto* legacyAlpha=dialog.findChild<QCheckBox*>("cb3DTextureScalingLegacyAlphaHandling");
    auto* alphaMips=dialog.findChild<QCheckBox*>("cb3DTextureFilterMipmapAlphaHandling");
    auto* sourceMips=dialog.findChild<QCheckBox*>("cb3DTextureScalingSourceMips");
    if(!Check(legacyAlpha&&alphaMips&&sourceMips,"legacy texture alpha controls exist"))return 1;
    const bool savedAlphaMips=alphaMips->isChecked(),savedSourceMips=sourceMips->isChecked();
    alphaMips->setChecked(false);sourceMips->setChecked(false);textureAlpha->setCurrentIndex(0);
    textureAlgorithm->setCurrentIndex(textureAlgorithm->findData(int(melonDS::RendererSettings::GLScaleAlgorithm::Spline36)));
    if(!Check(legacyAlpha->isEnabled(),"qualified Vulkan legacy alpha is available"))return 1;
    legacyAlpha->setChecked(true);
    if(!Check(cfg.GetBool("3D.GL.TextureScalingLegacyAlphaHandling"),"shared legacy alpha preference round trip"))return 1;
    textureAlgorithm->setCurrentIndex(textureAlgorithm->findData(int(melonDS::RendererSettings::GLScaleAlgorithm::CuNNy4x32)));
    if(!Check(legacyAlpha->isEnabled()&&legacyAlpha->isChecked(),"neural model accepts the legacy padding choice"))return 1;
    textureAlgorithm->setCurrentIndex(textureAlgorithm->findData(int(melonDS::RendererSettings::GLScaleAlgorithm::Spline36)));
    textureAlpha->setCurrentIndex(1);
    if(!Check(legacyAlpha->isEnabled(),"alternate alpha reconstruction accepts the legacy padding choice"))return 1;
    textureAlpha->setCurrentIndex(0);
    textures->setChecked(false);
    if(!Check(!legacyAlpha->isEnabled()&&legacyAlpha->isChecked(),"disabled enhancement retains inactive legacy preference"))return 1;
    textures->setChecked(true);legacyAlpha->setChecked(false);
    alphaMips->setChecked(savedAlphaMips);sourceMips->setChecked(savedSourceMips);
    if(!Check(smart2D->isEnabled(),"native UI fill policy requires texture reconstruction"))return 1;
    smart2D->setChecked(!originalSmart2D);
    if(!Check(cfg.GetBool("3D.GL.TextureFilterSmart2D")!=originalSmart2D,"native texture fill policy round trip"))return 1;
    if(!Check((!deferredTextures->isHidden())&&deferredTextures->isEnabled()&&!deferredTextures->isChecked(),"deferred enhancement is opt-in and reachable"))return 1;
    deferredTextures->setChecked(true);
    if(!Check(cfg.GetBool("3D.GL.TextureScalingDeferred"),"deferred texture preference round trip"))return 1;
    textures->setChecked(false);
    if(!Check(!deferredTextures->isEnabled()&&deferredTextures->isChecked(),"inactive enhancement preserves deferred preference"))return 1;
    textures->setChecked(true);
    textureAlpha->setCurrentIndex(textureAlpha->findData(2));
    if(!Check(cfg.GetInt("3D.GL.TextureScalingAlpha")==2,"neural texture alpha round trip"))return 1;
    textureAlpha->setCurrentIndex(textureAlpha->findData(3));
    if(!Check(cfg.GetInt("3D.GL.TextureScalingAlpha")==3,"noncontiguous xBRZ alpha enum round trip"))return 1;
    textureAlpha->setCurrentIndex(1);
    if(!Check(textureAlpha->isEnabled()&&cfg.GetInt("3D.GL.TextureScalingAlpha")==1,"texture alpha round trip"))return 1;
    if(!Check(textureAlgorithm->isEnabled(),"texture reconstruction enables its model selector"))return 1;
    textureAlgorithm->setCurrentIndex(textureAlgorithm->findData(int(melonDS::RendererSettings::GLScaleAlgorithm::NNEDI3)));
    if(!Check(cfg.GetInt("3D.GL.TextureScalingAlgorithm")==int(melonDS::RendererSettings::GLScaleAlgorithm::NNEDI3),"texture model round trip"))return 1;
    resolution->setCurrentIndex(resolution->findData(3));
    if(!Check(textureAlpha->isEnabled()&&textureAlpha->currentIndex()==1,"3x retains active texture alpha"))return 1;
    if (!Check(textures->isEnabled() && cfg.GetBool("3D.GL.TextureScaling"), "texture scaling supports 3x independently of source artwork interpolation")) return 1;
    resolution->setCurrentIndex(resolution->findData(4));
    if (!Check(updates >= 6 && capture->isEnabled() && algorithm->isEnabled() &&
               cfg.GetInt("3D.GL.ScaleFactor") == 4 &&
               cfg.GetBool("3D.Vulkan.HighResolutionCapture") &&
               cfg.GetBool("3D.GL.WholeScene2DScale") &&
               cfg.GetInt("3D.GL.WholeScene2DScaleAlgorithm") ==
                   static_cast<int>(melonDS::RendererSettings::GLScaleAlgorithm::XBRZ),
               "Vulkan controls update their matching configuration values"))
        return 1;
    for (const auto filter : {melonDS::RendererSettings::GLScaleAlgorithm::NNEDI3,
                              melonDS::RendererSettings::GLScaleAlgorithm::ArtCNN,
                              melonDS::RendererSettings::GLScaleAlgorithm::ArtCNNDN,
                              melonDS::RendererSettings::GLScaleAlgorithm::CuNNy4x32})
    {
        const int value = static_cast<int>(filter);
        const int index = algorithm->findData(value);
        if (!Check(index >= 0, "neural filter is exposed by the shared control")) return 1;
        algorithm->setCurrentIndex(index);
        if (!Check(cfg.GetInt("3D.GL.WholeScene2DScaleAlgorithm") == value &&
                   melonDS::RendererSettings::GetScaleAlgorithm(value) == filter,
                   "neural filter selection retains its shared settings value"))
            return 1;
    }
    // These are the same controls and preferences when changing backends.
    auto* tabs=dialog.findChild<QTabWidget*>("videoSettingsTabs");
    auto* advanced=dialog.findChild<QCheckBox*>("cbAdvancedVideoSettings");
    auto* texturesPage=dialog.findChild<QWidget*>("videoTexturesPage");
    auto* scenePage=dialog.findChild<QWidget*>("videoScreenPage");
    auto* experiments=dialog.findChild<QWidget*>("videoExperimentsPage");
    auto* group=dialog.findChild<QGroupBox*>("groupVulkanScene");
    if(!Check(tabs&&advanced&&texturesPage&&scenePage&&experiments&&group&&experiments->isAncestorOf(group)&&
        group->isAncestorOf(capture)&&group->title()=="Vulkan",
        "Vulkan options live in the Vulkan experiments group"))return 1;
    advanced->setChecked(true);
    tabs->setCurrentWidget(experiments);
    auto* half = experiments->findChild<QCheckBox*>("cbCNNHalf");
    if (!Check(half && !group->isAncestorOf(half) && half->isVisible() && half->isEnabled() &&
               !half->isChecked() && !cfg.GetBool("3D.GL.CNNHalf"),
               "shared FP16 defaults off and is accessible under Vulkan")) return 1;
    auto* vectors = experiments->findChild<QCheckBox*>("cbCuNNyVectors");
    if (!Check(vectors && vectors->isVisible() && !vectors->isEnabled() && !vectors->isChecked() &&
               !cfg.GetBool("3D.GL.CuNNyVectors"), "CuNNy vectors default off and require FP16")) return 1;
    half->click();
    if (!Check(cfg.GetBool("3D.GL.CNNHalf") && vectors->isEnabled() && !vectors->isChecked(),
               "Vulkan enables shared FP16 with original matrix products")) return 1;
    vectors->click();
    if (!Check(cfg.GetBool("3D.GL.CuNNyVectors"), "Vulkan opts into CuNNy vectors")) return 1;
    if (!Check(texturesPage->isAncestorOf(ssao) && ssao->isEnabled(), "SSAO available on the 3D tab")) return 1;
    auto* wideMethod = dialog.findChild<QComboBox*>("widescreenMethod");
    if (!Check(wideMethod != nullptr, "widescreen method available")) return 1;
    const int originalWideMethod = wideMethod->currentIndex();
    wideMethod->setCurrentIndex(wideMethod->findData(WideMelon::Renderer));
    if (!Check(ssao->isEnabled(), "SSAO available with Expanded view")) return 1;
    tabs->setCurrentWidget(texturesPage);
    ssao->click();
    if (!Check(cfg.GetBool("3D.SSAO") && ssao->parentWidget()->isAncestorOf(strength) && strength->isVisible(),
               "Vulkan exposes SSAO strength under the 3D Lighting toggle")) return 1;
    tabs->setCurrentWidget(experiments);
    strength->setValue(400);
    if (!Check(cfg.GetInt("3D.SSAOStrengthPercent") == 400, "SSAO strength allows four times the default shading")) return 1;
#ifdef OGLRENDERER_ENABLED
    for (int backend : {renderer3D_OpenGL, renderer3D_OpenGLCompute})
    {
        const int index = renderer->findData(backend);
        if (index < 0 || !renderer->model()->flags(renderer->model()->index(index, 0)).testFlag(Qt::ItemIsEnabled))
            continue;
        renderer->setCurrentIndex(index);
        if (!Check(half->isVisible() && half->isEnabled() && half->isChecked() && group->isHidden(),
                   "OpenGL inherits FP16 outside the Vulkan group")) return 1;
        if (!Check(ssao->isEnabled() && ssao->isChecked() && strength->isVisibleTo(texturesPage) && strength->value() == 400,
                   "OpenGL inherits the shared SSAO choice and strength")) return 1;
        half->click();
        if (!Check(!cfg.GetBool("3D.GL.CNNHalf") && !vectors->isEnabled(), "OpenGL disables shared FP16")) return 1;
        half->click();
        if (!Check(vectors->isVisible() && vectors->isEnabled() && vectors->isChecked(),
                   "OpenGL remembers the shared CuNNy vector preference")) return 1;
    }
    renderer->setCurrentIndex(vulkan);
    if (!Check(half->isChecked() && cfg.GetBool("3D.GL.CNNHalf"), "OpenGL FP16 choice reaches Vulkan")) return 1;
#endif
    wideMethod->setCurrentIndex(originalWideMethod);
    tabs->setCurrentWidget(texturesPage);
    ssao->click();
    if (!Check(!cfg.GetBool("3D.SSAO") && !strength->isVisible() && cfg.GetInt("3D.SSAOStrengthPercent") == 400,
               "Disabling SSAO hides the slider and retains its value")) return 1;
    tabs->setCurrentWidget(experiments);
    auto* profiling = group->findChild<QCheckBox*>("cbGPUProfiling");
    if (!Check(profiling && profiling->isVisible(), "advanced Vulkan control is accessible")) return 1;
    if (!Check(!profiling->isChecked() && !cfg.GetBool("3D.Vulkan.GPUProfiling"),
               "Vulkan profiling defaults to off")) return 1;
    profiling->click();
    if (!Check(cfg.GetBool("3D.Vulkan.GPUProfiling"), "profiling can be enabled")) return 1;
    profiling->click();
    if (!Check(!cfg.GetBool("3D.Vulkan.GPUProfiling"), "profiling can be disabled")) return 1;
    tabs->setCurrentWidget(texturesPage);
    auto* hires=dialog.findChild<QCheckBox*>("cbxComputeHiResCoords");
    auto* precision=dialog.findChild<QCheckBox*>("cb3DHighPrecisionTextureCoordinates");
    if(!Check(hires&&hires->isEnabled()&&precision&&precision->isVisible()&&precision->isEnabled(),
        "Vulkan exposes geometry and texture-coordinate precision preferences"))return 1;
    hires->setChecked(false);precision->setChecked(false);
    if(!Check(!cfg.GetBool("3D.GL.HiresCoordinates")&&!cfg.GetBool("3D.GL.TextureScalingHighPrecisionCoordinates")&&
        renderer->currentData().toInt()==renderer3D_Vulkan,"Vulkan stores both off choices and remains selected"))return 1;
    hires->setChecked(true);precision->setChecked(true);
    if(!Check(textures->isVisible()&&textureAlgorithm->isVisible()&&textureAlpha->isVisible(),
        "shared texture controls are usable on the textures tab"))return 1;
    // The optional artwork canvas has a separate resolution limit.
    resolution->setCurrentIndex(resolution->findData(16));
    textureAlgorithm->setCurrentIndex(textureAlgorithm->findData(int(melonDS::RendererSettings::GLScaleAlgorithm::NNEDI3)));
    textureAlpha->setCurrentIndex(textureAlpha->findData(2));deferredTextures->setChecked(true);
    VkPhysicalDeviceProperties props{};
    melonDS::Vulkan::Context probe;
    if (probe.Init()) vkGetPhysicalDeviceProperties(probe.GetPhysicalDevice(), &props);
    const int maxScale = melonDS::VulkanRenderer3D::MaxRasterScale(props.limits, WideMelon::Width(), WideMelon::Height());
    for (int i = 0; i < resolution->count(); ++i)
    {
        const bool supported = resolution->itemData(i).toInt() <= maxScale;
        if (!Check(resolution->model()->flags(resolution->model()->index(i, 0)).testFlag(Qt::ItemIsEnabled) == supported &&
                   resolution->itemData(i, Qt::ToolTipRole).toString().isEmpty() == supported,
                   "Vulkan scale choices and explanations follow this device's limits")) return 1;
    }
    probe.Reset();
    if(!Check(cfg.GetInt("3D.GL.ScaleFactor")==16,"Vulkan preserves 16x and explains any device limit independently of artwork availability"))return 1;
    renderer->setCurrentIndex(renderer->findData(renderer3D_Software));
    if(!Check(!textures->isEnabled()&&cfg.GetInt("3D.GL.TextureScalingAlpha")==2,
        "software disables unsupported controls without erasing shared preferences"))return 1;
    renderer->setCurrentIndex(vulkan);
    const int neural=textureAlgorithm->findData(int(melonDS::RendererSettings::GLScaleAlgorithm::NNEDI3));
    if(!Check(cfg.GetInt("3D.GL.ScaleFactor")==16&&textureAlgorithm->currentIndex()==neural&&
        textureAlpha->currentData().toInt()==2&&deferredTextures->isChecked()&&
        textureAlgorithm->model()->flags(textureAlgorithm->model()->index(neural,0)).testFlag(Qt::ItemIsEnabled),
        "renderer switching preserves and restores the shared texture settings"))return 1;
#ifdef OGLRENDERER_ENABLED
    const int gl=renderer->findData(renderer3D_OpenGL);
    if(gl>=0&&renderer->model()->flags(renderer->model()->index(gl,0)).testFlag(Qt::ItemIsEnabled)){
        renderer->setCurrentIndex(gl);
        if(!Check(resolution->currentData().toInt()==16&&textures->isChecked()&&
            textureAlgorithm->currentIndex()==neural&&textureAlpha->currentData().toInt()==2&&deferredTextures->isChecked()&&
            smart2D->isChecked()==!originalSmart2D,
            "OpenGL consumes the same edited texture and artwork protection preferences"))return 1;
        renderer->setCurrentIndex(vulkan);
    }
#endif
    resolution->setCurrentIndex(resolution->findData(1));
    if(!Check(!textures->isEnabled()&&textures->isChecked()&&!textureAlgorithm->isEnabled()&&
        !textureAlpha->isEnabled()&&deferredTextures->isChecked(),
        "native Vulkan keeps inactive shared upscaling preferences"))return 1;
    resolution->setCurrentIndex(resolution->findData(4));
#else
    if (!Check(vulkan < 0, "Vulkan-disabled builds offer their supported renderers"))
        return 1;
#endif
    renderer->setCurrentIndex(renderer->findData(renderer3D_Software));
    if (!Check(!resolution->isEnabled() && !capture->isVisible(),
               "software rendering hides Vulkan controls"))
        return 1;
    display->setCurrentIndex(Config::DisplayOpenGL);
    dialog.findChild<QComboBox*>("cbxAFImplementation")->setCurrentIndex((originalAF+1)%3);
    const int beforeCancel = recreates;
    dialog.reject();
    if (!Check(!cfg.GetBool("3D.GL.CNNHalf") && !cfg.GetBool("3D.GL.CuNNyVectors"),
               "Cancel restores shared FP16 and CuNNy vectors")) return 1;
    if (!Check(cfg.GetInt("3D.SSAOStrengthPercent") == 100, "Cancel restores SSAO strength")) return 1;
    if(!Check(cfg.GetInt("3D.GL.AFImplementation")==originalAF,"Cancel restores AF implementation"))return 1;
    if(!Check(window->getWindowConfig().GetBool("ScreenFilter")==originalScreenFilter,
        "Cancel restores screen filtering after native-presenter edits"))return 1;
    if(!Check(cfg.GetBool("3D.GL.TextureScalingLegacyAlphaHandling")==originalLegacyAlpha,"Cancel restores shared legacy alpha preference"))return 1;
    if(!Check(cfg.GetBool("3D.GL.TextureScalingFrequentChangePolicy")==originalChangePolicy,"Cancel restores shared texture churn preference"))return 1;
    if(!Check(cfg.GetBool("3D.GL.TextureFilterSmart2D")==originalSmart2D,"Cancel restores native texture fill policy"))return 1;

    if (!Check(cfg.GetInt("Screen.DisplayMethod") == originalMethod,
               "Cancel restores the opening display method")) return 1;
#if defined(_WIN32) && defined(VULKANRENDERER_ENABLED)
    if (!Check(recreates == beforeCancel+1, "Cancel recreates the original presenter")) return 1;
#endif
    if (!Check(cfg.GetInt("3D.Renderer") == renderer3D_Software &&
               cfg.GetInt("3D.GL.ScaleFactor") == 1 &&
               cfg.GetBool("3D.Vulkan.HighResolutionCapture") &&
               !cfg.GetBool("3D.GL.TextureScaling") &&
               !cfg.GetBool("3D.GL.TextureScalingDeferred") &&
               cfg.GetInt("3D.GL.TextureScalingAlgorithm")==int(melonDS::RendererSettings::GLScaleAlgorithm::Spline36) &&
               cfg.GetInt("3D.GL.TextureScalingAlpha")==0 &&
               !cfg.GetBool("3D.GL.WholeScene2DScale"),
               "Cancel restores the original renderer and Vulkan settings"))
        return 1;
#ifndef VULKANRENDERER_ENABLED
    cfg.SetInt("3D.Renderer", renderer3D_Vulkan);
    VideoSettingsDialog fallback(window);
    fallback.setAttribute(Qt::WA_DeleteOnClose, false);
    auto* fallbackRenderer = fallback.findChild<QComboBox*>("cbxVideoRenderer");
    if (!Check(fallbackRenderer && fallbackRenderer->currentData().toInt() == renderer3D_Software &&
               !fallback.findChild<QComboBox*>("cbxGLResolution")->isEnabled(),
               "saved Vulkan selections show the software fallback in Vulkan-disabled builds"))
        return 1;
    fallback.reject();
    if (!Check(cfg.GetInt("3D.Renderer") == renderer3D_Software,
               "Cancel retains the supported renderer chosen by configuration normalization"))
        return 1;
#endif
#ifdef VULKANRENDERER_ENABLED
    {
        const auto previous = WideMelon::CurrentConfiguration();
        auto patch = WideMelon::ResolveConfiguration(384, WideMelon::Top, 192, true, false,
            false, 4, 3, 100, WideMelon::GamePatch, 16, 10);
        auto expanded = patch; expanded.Method = WideMelon::Renderer; expanded.Width = 384;
        if (!Check(!RendererBackend::RequiresOpenGLView(renderer3D_Vulkan, patch) &&
                   !RendererBackend::RequiresOpenGLView(renderer3D_Vulkan, expanded) &&
                   RendererBackend::RequiresOpenGLView(renderer3D_Software, patch),
                   "game patches and expanded renderer views have separate backend requirements")) return 1;
        auto repaired=expanded;repaired.ExpandNarrowBorders=true;
        if(!Check(!RendererBackend::RequiresOpenGLView(renderer3D_Vulkan,repaired)&&
            RendererBackend::RequiresOpenGLView(renderer3D_Software,repaired),
            "expanded view and border repair keep Vulkan active in a normal build"))return 1;
        WideMelon::ApplyConfiguration(patch);
        cfg.SetInt("3D.Renderer", renderer3D_Vulkan);
        cfg.SetInt("Screen.DisplayMethod", Config::DisplayAutomatic);
        {
            VideoSettingsDialog patched(window);
            patched.setAttribute(Qt::WA_DeleteOnClose, false);
            auto* choice = patched.findChild<QComboBox*>("cbxVideoRenderer");
            if (!Check(choice && choice->currentData().toInt() == renderer3D_Vulkan,
                "game-patch mode retains the selected Vulkan renderer")) return 1;
#ifdef _WIN32
            if (!Check(window->getEmuInstance()->usesVulkanPresentation() == RendererBackend::VulkanWindowAvailable() &&
                       window->getEmuInstance()->usesOpenGL() != RendererBackend::VulkanWindowAvailable(),
                "game-patch mode respects the driver's window presentation support")) return 1;
#endif
            patched.reject();
        }
        WideMelon::ApplyConfiguration(previous);
        cfg.SetInt("3D.Renderer", renderer3D_Software);
        cfg.SetInt("Screen.DisplayMethod", originalMethod);
    }
#endif
    return 0;
}
