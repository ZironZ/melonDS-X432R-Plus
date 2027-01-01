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

#include <QFileDialog>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QGridLayout>
#include <QGroupBox>
#include <QLabel>
#include <QLayout>
#include <QPushButton>
#include <QSignalBlocker>
#include <QTimer>
#include <QSpinBox>
#include <QSlider>
#include <QStyle>
#include <QFormLayout>
#include <QStandardItemModel>
#include <QVBoxLayout>
#include <QWhatsThis>
#include <QtGlobal>

#include "types.h"
#include "Platform.h"
#include "Config.h"
#include "GPU.h"
#include "RendererSettings.h"
#include "WholeSceneScalePolicy.h"
#include "WideMelon.h"
#include "WideGamePatches.h"
#include "widescreen/Hooks.h"
#include "NDS.h"
#include "main.h"

#include "VideoSettingsDialog.h"
#include "ui_VideoSettingsDialog.h"


bool VideoSettingsDialog::UsesGL()
{
    return emuInstance->usesOpenGL();
}

VideoSettingsDialog* VideoSettingsDialog::currentDlg = nullptr;

namespace
{
using GLScaleAlgorithm = melonDS::RendererSettings::GLScaleAlgorithm;
using WholeScene2DScaleMode = melonDS::RendererSettings::WholeScene2DScaleMode;
using WholeScene2DFragmentationFallback = melonDS::RendererSettings::WholeScene2DFragmentationFallback;
using FinalUpscale3DDownsampleFilter = melonDS::RendererSettings::FinalUpscale3DDownsampleFilter;
using TextureFilterMipDepth = melonDS::RendererSettings::TextureFilterMipDepth;

int ReadScaleAlgorithmConfig(Config::Table& cfg, const char* algorithmKey, bool allowXBRZ)
{
    auto algorithm = melonDS::RendererSettings::GetScaleAlgorithm(cfg.GetInt(algorithmKey));
    if (!allowXBRZ && algorithm == GLScaleAlgorithm::XBRZ)
        algorithm = GLScaleAlgorithm::Spline36;
    return melonDS::RendererSettings::GetGLScaleAlgorithmIndex(algorithm);
}

void WriteScaleAlgorithmConfig(Config::Table& cfg, const char* algorithmKey, int index, bool allowXBRZ)
{
    auto algorithm = melonDS::RendererSettings::GetScaleAlgorithm(index);
    if (!allowXBRZ && algorithm == GLScaleAlgorithm::XBRZ)
        algorithm = GLScaleAlgorithm::Spline36;
    cfg.SetInt(algorithmKey, melonDS::RendererSettings::GetGLScaleAlgorithmIndex(algorithm));
}

void PopulateScaleAlgorithmCombo(QComboBox* combo, std::initializer_list<GLScaleAlgorithm> algorithms)
{
    int item = 0;
    for (GLScaleAlgorithm algorithm : algorithms)
        combo->setItemData(item++, melonDS::RendererSettings::GetGLScaleAlgorithmIndex(algorithm));
}

int ReadScaleAlgorithmCombo(const QComboBox* combo)
{
    QVariant data = combo->currentData();
    return data.isValid() ? data.toInt() : combo->currentIndex();
}

void SetScaleAlgorithmCombo(QComboBox* combo, int algorithmIndex)
{
    int comboIndex = combo->findData(algorithmIndex);
    combo->setCurrentIndex(comboIndex >= 0 ? comboIndex : 0);
}

void PopulateWholeScene2DScaleModeCombo(QComboBox* combo, bool advanced, int selectedMode)
{
    QSignalBlocker blocker(combo);
    combo->clear();

    auto addMode = [combo](const char* name, WholeScene2DScaleMode mode)
    {
        combo->addItem(name, melonDS::RendererSettings::GetWholeScene2DScaleModeIndex(mode));
    };

    addMode("Hybrid Upscale", WholeScene2DScaleMode::ConservativeHybridUpscale);
    addMode("Postprocessing Upscale", WholeScene2DScaleMode::FinalNativeUpscale);

    if (advanced)
    {
        addMode("Presentation Overlay Upscale", WholeScene2DScaleMode::OverlayOperatorUpscale);
        addMode("High-resolution Compositor", WholeScene2DScaleMode::HighResCompositor);
        addMode("Native Stack Upscale", WholeScene2DScaleMode::LegacyNativeUpscale);
    }
    else
    {
        const auto selected = melonDS::RendererSettings::GetWholeScene2DScaleMode(selectedMode);
        switch (selected)
        {
        case WholeScene2DScaleMode::OverlayOperatorUpscale:
            addMode("Presentation Overlay Upscale (custom)", selected);
            break;
        case WholeScene2DScaleMode::HighResCompositor:
            addMode("High-resolution Compositor (custom)", selected);
            break;
        case WholeScene2DScaleMode::LegacyNativeUpscale:
            addMode("Native Stack Upscale (custom)", selected);
            break;
        default:
            break;
        }
    }

    int comboIndex = combo->findData(selectedMode);
    combo->setCurrentIndex(comboIndex >= 0 ? comboIndex : 0);
}

int ReadWholeScene2DScaleModeCombo(const QComboBox* combo)
{
    QVariant data = combo->currentData();
    return data.isValid() ? data.toInt() : combo->currentIndex();
}

void SetWholeScene2DScaleModeCombo(QComboBox* combo, int modeIndex)
{
    int comboIndex = combo->findData(modeIndex);
    combo->setCurrentIndex(comboIndex >= 0 ? comboIndex : 0);
}

void PopulateWholeScene2DFragmentationFallbackCombo(QComboBox* combo)
{
    combo->setItemData(0, melonDS::RendererSettings::GetWholeScene2DFragmentationFallbackIndex(WholeScene2DFragmentationFallback::AutoCurrentForBitmap));
    combo->setItemData(1, melonDS::RendererSettings::GetWholeScene2DFragmentationFallbackIndex(WholeScene2DFragmentationFallback::FinalNative));
    combo->setItemData(2, melonDS::RendererSettings::GetWholeScene2DFragmentationFallbackIndex(WholeScene2DFragmentationFallback::CurrentForSevere));
    combo->setItemData(3, melonDS::RendererSettings::GetWholeScene2DFragmentationFallbackIndex(WholeScene2DFragmentationFallback::Off));
}

int ReadWholeScene2DFragmentationFallbackCombo(const QComboBox* combo)
{
    QVariant data = combo->currentData();
    return data.isValid() ? data.toInt() : combo->currentIndex();
}

void SetWholeScene2DFragmentationFallbackCombo(QComboBox* combo, int fallbackIndex)
{
    int comboIndex = combo->findData(fallbackIndex);
    combo->setCurrentIndex(comboIndex >= 0 ? comboIndex : 0);
}

void PopulateFinalUpscale3DFilterCombo(QComboBox* combo)
{
    combo->setItemData(0, melonDS::RendererSettings::GetFinalUpscale3DDownsampleFilterIndex(FinalUpscale3DDownsampleFilter::Area));
    combo->setItemData(1, melonDS::RendererSettings::GetFinalUpscale3DDownsampleFilterIndex(FinalUpscale3DDownsampleFilter::Linear));
    combo->setItemData(2, melonDS::RendererSettings::GetFinalUpscale3DDownsampleFilterIndex(FinalUpscale3DDownsampleFilter::Tent));
}

int ReadFinalUpscale3DFilterCombo(const QComboBox* combo)
{
    QVariant data = combo->currentData();
    return data.isValid() ? data.toInt() : combo->currentIndex();
}

void SetFinalUpscale3DFilterCombo(QComboBox* combo, int filterIndex)
{
    int comboIndex = combo->findData(filterIndex);
    combo->setCurrentIndex(comboIndex >= 0 ? comboIndex : 0);
}

void PopulateAnisotropyCombo(QComboBox* combo)
{
    static const int levels[] = {1, melonDS::RendererSettings::TextureFilterSettings::Trilinear, 2, 4, 8, 16};
    for (int i = 0; i < int(std::size(levels)); i++)
        combo->setItemData(i, levels[i]);
}

int ReadAnisotropyCombo(const QComboBox* combo)
{
    QVariant data = combo->currentData();
    return data.isValid() ? data.toInt() : 1;
}

void SetAnisotropyCombo(QComboBox* combo, int anisotropy)
{
    int comboIndex = combo->findData(anisotropy);
    combo->setCurrentIndex(comboIndex >= 0 ? comboIndex : 0);
}

void PopulateTextureFilterMipDepthCombo(QComboBox* combo)
{
    combo->setItemData(0, melonDS::RendererSettings::GetTextureFilterMipDepthIndex(TextureFilterMipDepth::Full));
    combo->setItemData(1, melonDS::RendererSettings::GetTextureFilterMipDepthIndex(TextureFilterMipDepth::Min8));
    combo->setItemData(2, melonDS::RendererSettings::GetTextureFilterMipDepthIndex(TextureFilterMipDepth::Min16));
    combo->setItemData(3, melonDS::RendererSettings::GetTextureFilterMipDepthIndex(TextureFilterMipDepth::Min32));
}

int ReadTextureFilterMipDepthCombo(const QComboBox* combo)
{
    QVariant data = combo->currentData();
    return data.isValid() ? data.toInt() : combo->currentIndex();
}

void SetTextureFilterMipDepthCombo(QComboBox* combo, int mipDepthIndex)
{
    int comboIndex = combo->findData(mipDepthIndex);
    combo->setCurrentIndex(comboIndex >= 0 ? comboIndex : 0);
}

void SetLayoutVisible(QLayout* layout, bool visible)
{
    for (int i = 0; i < layout->count(); i++)
    {
        QLayoutItem* item = layout->itemAt(i);
        if (QWidget* widget = item->widget())
            widget->setVisible(visible);
        if (QLayout* childLayout = item->layout())
            SetLayoutVisible(childLayout, visible);
    }
}

bool SetCompactGridOptions(QGridLayout* layout, std::initializer_list<std::pair<QWidget*, bool>> options, int columns)
{
    for (const auto& option : options)
    {
        layout->removeWidget(option.first);
        option.first->setVisible(option.second);
    }

    int visibleIndex = 0;
    for (const auto& option : options)
    {
        if (!option.second)
            continue;

        layout->addWidget(option.first, visibleIndex / columns, visibleIndex % columns);
        visibleIndex++;
    }
    return visibleIndex > 0;
}

void CopyWhatsThis(QWidget* target, const QWidget* source)
{
    if (target && source && target->whatsThis().isEmpty())
        target->setWhatsThis(source->whatsThis());
}
}

void VideoSettingsDialog::setupEnhancementSections()
{
    // Reuse the existing controls and connections so layout changes do not
    // translate, reset, or combine renderer settings.
    auto makeSection = [this](const QString& title, const char* name, int row)
    {
        auto* group = new QGroupBox(title, ui->groupBox_3);
        group->setObjectName(QString::fromLatin1(name));
        ui->gridLayout_4->addWidget(group, row, 0);
        return group;
    };
    auto moveLayout = [](QLayout* from, QLayout* layout, QGridLayout* to, int row)
    {
        from->removeItem(layout);
        layout->setParent(nullptr);
        to->addLayout(layout, row, 0);
    };

    affineGroup = new QGroupBox(tr("Sprite and background enhancements"), ui->groupBoxWholeScene2DScaling);
    affineGroup->setObjectName("groupAffine");
    affineGroup->setWhatsThis(tr("Use Hybrid at a resolution above 1× to enhance supported sprites and backgrounds."));
    ui->gridLayoutWholeScene2DScaling->addWidget(affineGroup, 6, 0, 1, 3);
    auto* affineLayout = new QVBoxLayout(affineGroup);
    affineBasicLayout = new QGridLayout;
    affineLayout->addLayout(affineBasicLayout);

    affineReconstructionGroup = new QGroupBox(tr("Sprite edges and sampling"), affineGroup);
    auto* reconstructionLayout = new QGridLayout(affineReconstructionGroup);
    affineAlphaCombo = new QComboBox(affineReconstructionGroup);
    affineAlphaCombo->setObjectName("cbxAffineAlphaReconstruction");
    affineAlphaCombo->addItem(tr("Automatic"), 5);
    affineAlphaCombo->addItem(tr("Original pixel edges"), 0);
    affineAlphaCombo->addItem(tr("Bilinear"), 1);
    affineAlphaCombo->addItem(tr("Spline36"), 2);
    affineAlphaCombo->addItem(tr("NNEDI3"), 3);
    affineAlphaCombo->addItem(tr("xBRZ"), 4);
    affineAlphaCombo->setWhatsThis(tr("Choose how transparency and outlines are reconstructed for supported sprites and backgrounds. Automatic follows the upscaling algorithm: Spline36 and xBRZ use matching transparency reconstruction; neural upscalers use NNEDI3. Select another option to keep a fixed algorithm. Original pixel edges retains the original transparency outline. The game's drawing order and blending effects are preserved."));
    affineSamplingCombo = new QComboBox(affineReconstructionGroup);
    affineSamplingCombo->setObjectName("cbxAffineSampling");
    affineSamplingCombo->addItem(tr("Standard sampling"), 0);
    affineSamplingCombo->addItem(tr("2x sprite supersampling"), 1);
    affineSamplingCombo->setWhatsThis(tr("Standard sampling evaluates reconstructed artwork at the selected output resolution. 2x sprite supersampling takes extra samples to smooth some sprite edges. It costs more and may make little difference in some scenes. Neither choice changes the transparency algorithm or which sprite pieces are combined."));
    affineAlphaCombo->setAccessibleName(tr("Transparency reconstruction"));
    affineSamplingCombo->setAccessibleName(tr("Sampling"));
    auto* alphaLabel = new QLabel(tr("Transparency reconstruction:"));
    alphaLabel->setBuddy(affineAlphaCombo);
    reconstructionLayout->addWidget(alphaLabel, 0, 0);
    reconstructionLayout->addWidget(affineAlphaCombo, 0, 1);
    auto* samplingLabel = new QLabel(tr("Sampling:"));
    samplingLabel->setBuddy(affineSamplingCombo);
    reconstructionLayout->addWidget(samplingLabel, 1, 0);
    reconstructionLayout->addWidget(affineSamplingCombo, 1, 1);
    nnedi3PremultipliedRGB = new QCheckBox(tr("Premultiplied color (NNEDI3, experimental)"), affineReconstructionGroup);
    nnedi3PremultipliedRGB->setObjectName("cbNNEDI3PremultipliedRGB");
    nnedi3PremultipliedRGB->setWhatsThis(tr("Reconstruct color with transparency included in the color values. This changes sprite and background edge colors and may introduce artifacts. Requires NNEDI3 for both color and transparency reconstruction, with sprite and background artwork upscaling enabled. Applies immediately; turn off to compare. Does not affect whole-screen postprocessing or 3D texture upscaling."));
    reconstructionLayout->addWidget(nnedi3PremultipliedRGB, 2, 0, 1, 2);
    connect(nnedi3PremultipliedRGB, &QCheckBox::toggled, this, [this](bool enabled) {
        emuInstance->getGlobalConfig().SetBool("3D.GL.HybridNNEDI3PremultipliedRGB", enabled);
        emit updateVideoSettings(false);
        setEnabled();
    });
    affineLayout->addWidget(affineReconstructionGroup);
    auto changeReconstruction = [this]()
    {
        auto& cfg = emuInstance->getGlobalConfig();
        cfg.SetInt("3D.GL.HybridAffineAlpha", affineAlphaCombo->currentData().toInt());
        cfg.SetInt("3D.GL.HybridAffineSampling", affineSamplingCombo->currentData().toInt());
        emit updateVideoSettings(false);
        setEnabled();
    };
    connect(affineAlphaCombo, qOverload<int>(&QComboBox::currentIndexChanged), this,
        [changeReconstruction](int) { changeReconstruction(); });
    connect(affineSamplingCombo, qOverload<int>(&QComboBox::currentIndexChanged), this,
        [changeReconstruction](int) { changeReconstruction(); });
    affineAssemblyGroup = new QGroupBox(tr("Sprite piece assembly"), affineGroup);
    affineAssemblyLayout = new QGridLayout(affineAssemblyGroup);
    affineLayout->addWidget(affineAssemblyGroup);
    affineEdgeGroup = new QGroupBox(tr("Final edge smoothing"), affineGroup);
    auto* edgeLayout = new QVBoxLayout(affineEdgeGroup);
    edgeLayout->addWidget(ui->cbWholeScene2DScaleHybridStrictAffineMaskedOBJMLAA);
    affineLayout->addWidget(affineEdgeGroup);

    compatibilityGroup = new QGroupBox(tr("Rendering compatibility"), ui->groupBoxWholeScene2DScaling);
    compatibilityGroup->setObjectName("groupCompatibility");
    ui->gridLayoutWholeScene2DScaling->addWidget(compatibilityGroup, 7, 0, 1, 3);
    auto* compatibilityContents = new QGridLayout(compatibilityGroup);
    compatibilityLayout = new QGridLayout;
    compatibilityContents->addLayout(compatibilityLayout, 2, 0);
    moveLayout(ui->gridLayoutWholeScene2DScaling,
               ui->horizontalLayoutWholeScene2DScaleFinalUpscale3DFilter, compatibilityContents, 1);

    experimentsGroup = makeSection(QString(), "groupRendererExperiments", 13);
    auto* experimentsLayout = new QGridLayout(experimentsGroup);
    ui->gridLayout_4->removeWidget(ui->cbReadable3DTextureCache);
    experimentsLayout->addWidget(ui->cbReadable3DTextureCache, 1, 0);
    moveLayout(ui->gridLayoutWholeScene2DScaling,
               ui->gridLayoutWholeScene2DScaleOptions, experimentsLayout, 2);

    ui->groupBoxTextureEnhancements->setTitle(tr("Texture enhancements"));
    ui->groupBoxTextureFiltering->setTitle(QString());
    ui->groupBoxTextureFiltering->setFlat(true);
    ui->groupBoxTextureFiltering->setStyleSheet("QGroupBox#groupBoxTextureFiltering { border: none; margin-top: 0px; }");
    ui->groupBoxTextureScaling->setTitle(QString());
    ui->groupBoxTextureScaling->setFlat(true);
    ui->groupBoxTextureScaling->setStyleSheet("QGroupBox#groupBoxTextureScaling { border: none; margin-top: 0px; }");
    ui->cb3DTextureScaling->setText(tr("Upscale textures"));
    ui->groupBoxWholeScene2DScaling->setTitle(tr("Screen upscaling"));
    ui->cbWholeScene2DScale->setText(tr("Enable screen upscaling"));
    ui->lblWholeScene2DScaleMode->setText(tr("Method:"));
    ui->lblWholeScene2DScaleFragmentationFallback->setText(tr("Slowdown fallback:"));
    ui->lblWholeScene2DScaleAlgorithm->setText(tr("Upscaling algorithm:"));
    ui->lbl3DTextureScalingAlgorithm->setText(tr("Upscaling algorithm:"));
}

void VideoSettingsDialog::setEnabled()
{
    auto& cfg = emuInstance->getGlobalConfig();
    int renderer = RendererBackend::AvailableRenderer(cfg.GetInt("3D.Renderer"));
    if (RendererBackend::RequiresOpenGLView(renderer, WideMelon::CurrentConfiguration()) && !RendererBackend::RequiresOpenGL(renderer))
        renderer = renderer3D_OpenGL;

    bool softwareRenderer = renderer == renderer3D_Software;
    ui->cbxGLResolution->setVisible(true);
    const int maxScale = renderer == renderer3D_Vulkan ? RendererBackend::MaxVulkanScale() : 16;
    if (auto* model = qobject_cast<QStandardItemModel*>(ui->cbxGLResolution->model()))
        for (int i = 0; i < model->rowCount(); ++i)
        {
            model->item(i)->setEnabled(i < maxScale);
            setItemHelp(ui->cbxGLResolution, i, i < maxScale ? QString() :
                tr("This resolution exceeds the Vulkan device limits for the current viewport."));
        }
    ui->cbGLMSAA->setVisible(!softwareRenderer);
    ui->cbVulkanHighResolutionCapture->setEnabled(vulkanScale() > 1);
    const bool glSettings = RendererBackend::RequiresOpenGL(renderer);
    bool advancedSettings = glSettings && ui->cbAdvancedVideoSettings->isChecked();
    const bool vulkanEnhanced=renderer==renderer3D_Vulkan&&vulkanScale()>1;
    const bool vulkanTextures=renderer==renderer3D_Vulkan;
    const bool textureControls=glSettings||vulkanTextures;
    const bool textureAdvanced=textureControls&&ui->cbAdvancedVideoSettings->isChecked();
    const bool vulkanTextureScaling=vulkanEnhanced&&ui->cb3DTextureScaling->isChecked();
    const bool alphaMipControls=glSettings||vulkanTextures;
    bool textureFiltering = textureControls && (ReadAnisotropyCombo(ui->cbx3DTextureAnisotropy) != 1);
    bool alphaAwareFiltering = alphaMipControls && textureFiltering && ui->cb3DTextureFilterMipmapAlphaHandling->isChecked();
    const int sourceMipScale=std::min(vulkanScale(), melonDS::RendererSettings::MaxVulkanTextureScale);
    const bool vulkanSourceMips=vulkanTextureScaling&&(sourceMipScale>1 && (sourceMipScale&(sourceMipScale-1))==0)&&textureFiltering;
    const bool vulkanSourceMipAlpha=vulkanSourceMips&&ui->cb3DTextureScalingSourceMips->isChecked();
    bool textureScalingVisible = textureControls && ui->cb3DTextureScaling->isChecked();
    const bool textureScalingActive = textureScalingVisible && (glSettings || vulkanEnhanced);
    auto textureScalingAlgorithm = melonDS::RendererSettings::GetScaleAlgorithm(ReadScaleAlgorithmCombo(ui->cbx3DTextureScalingAlgorithm));
    bool spriteUVInsetApplicable = (glSettings||vulkanEnhanced) && (textureFiltering || textureScalingVisible || vulkanTextureScaling);
    bool smart2DFilteringApplicable = textureControls && (textureFiltering || textureScalingVisible || vulkanTextureScaling);
    bool edgeExtendApplicable = (glSettings && textureScalingVisible)||vulkanTextureScaling;
    bool spriteUVInsetVisible = textureAdvanced && spriteUVInsetApplicable;
    bool smart2DFilteringVisible = textureAdvanced && smart2DFilteringApplicable;
    bool translucentTextureGuardApplicable = textureControls && textureFiltering;
    bool translucentTextureGuardVisible = textureAdvanced && translucentTextureGuardApplicable;
    bool highRes3D = ui->cbxGLResolution->currentIndex() > 0;
    bool gpuTextureAlgorithm = glSettings && ui->cb3DTextureScaling->isChecked();

    ui->btnRecommendedDefaults->setEnabled(!softwareRenderer || (!computeShadersAvailable && ui->rb3DOpenGL->isEnabled()));
    setControlToolTip(ui->btnRecommendedDefaults, tr("Apply the balanced enhancement preset for the selected renderer."));
    ui->cbAdvancedVideoSettings->setEnabled(true);
    {
        QSignalBlocker block(ui->cbxDisplayMethod);
        const bool required = emuInstance->requiresOpenGLDisplay();
        ui->cbxDisplayMethod->setItemText(Config::DisplayOpenGL, required ? tr("OpenGL (required)") : tr("OpenGL"));
        ui->cbxDisplayMethod->setCurrentIndex(required ? Config::DisplayOpenGL : cfg.GetInt("Screen.DisplayMethod"));
        ui->cbxDisplayMethod->setEnabled(!required);
    }
    ui->cbSoftwareThreaded->setEnabled(softwareRenderer);
    ui->cbxGLResolution->setEnabled(textureControls);
    ui->cbBetterPolygons->setVisible(renderer == renderer3D_OpenGL);
    if (experimentalUpscalingGroup)
        experimentalUpscalingGroup->setVisible(textureAdvanced);
    ui->cbReadable3DTextureCache->setVisible(advancedSettings);
    ui->cbReadable3DTextureCache->setEnabled(renderer == renderer3D_OpenGL);
    setControlToolTip(ui->cbReadable3DTextureCache, tr("Classic OpenGL stores cached textures as RGBA8 for inspection. This option applies only to that renderer."));
    ui->cbx3DTextureAnisotropy->setEnabled(textureControls);
    ui->lbl3DTextureAnisotropy->setEnabled(textureControls);
    const bool afEnabled = textureControls && ReadAnisotropyCombo(ui->cbx3DTextureAnisotropy) > 1;
    ui->cbxAFImplementation->setEnabled(afEnabled);
    ui->lblAFImplementation->setEnabled(afEnabled);
    ui->cb3DTexture2DAtlasProtection->setVisible(true);
    ui->cb3DTexture2DAtlasProtection->setEnabled(smart2DFilteringApplicable);
    ui->cbxComputeHiResCoords->setVisible(true);
    SetLayoutVisible(ui->horizontalLayout3DTextureFilterMipDepth, textureAdvanced && textureFiltering);
    ui->cb3DTextureFilterBinaryAlphaHandling->setVisible(textureAdvanced && textureFiltering);
    ui->cb3DTextureFilterMipmapAlphaHandling->setVisible(textureAdvanced && alphaMipControls && textureFiltering);
    ui->cb3DTextureFilterMipmapTopologyHandling->setVisible(textureAdvanced && alphaAwareFiltering);
    ui->cb3DTextureFilterMipmapSubrectHandling->setVisible(textureAdvanced && alphaAwareFiltering);
    ui->cb3DTextureFilterSmart2D->setVisible(smart2DFilteringVisible);
    ui->cb3DTextureFilterTranslucentGuard->setVisible(translucentTextureGuardVisible);
    ui->cb3DTextureFilterSpriteUVInset->setVisible(spriteUVInsetVisible);
    ui->cb3DHighPrecisionTextureCoordinates->setVisible(
        textureAdvanced && (renderer == renderer3D_OpenGLCompute || vulkanTextures));
    ui->cbx3DTextureFilterMipDepth->setEnabled(textureFiltering);
    ui->lbl3DTextureFilterMipDepth->setEnabled(textureFiltering);
    ui->cb3DTextureFilterBinaryAlphaHandling->setEnabled(textureFiltering);
    ui->cb3DTextureFilterMipmapAlphaHandling->setEnabled(alphaMipControls && textureFiltering);
    ui->cb3DTextureFilterMipmapTopologyHandling->setEnabled(alphaAwareFiltering);
    ui->cb3DTextureFilterMipmapSubrectHandling->setEnabled(alphaAwareFiltering);
    ui->cb3DTextureFilterSmart2D->setEnabled(smart2DFilteringApplicable);
    ui->cb3DTextureFilterTranslucentGuard->setEnabled(translucentTextureGuardApplicable);
    ui->cb3DTextureFilterSpriteUVInset->setEnabled(spriteUVInsetApplicable);
    ui->cb3DHighPrecisionTextureCoordinates->setEnabled(
        (renderer == renderer3D_OpenGLCompute || vulkanTextures) && highRes3D);
    ui->cb3DTextureScaling->setEnabled(glSettings || vulkanEnhanced);
    SetLayoutVisible(ui->horizontalLayout3DTextureScalingAlgorithm, textureScalingVisible);
    ui->cb3DTextureScalingFrequentChangePolicy->setVisible(textureScalingVisible);
    ui->cb3DTextureScalingDeferred->setVisible(textureScalingVisible);
    SetCompactGridOptions(ui->gridLayout3DTextureScalingOptions, {
        {ui->cb3DTextureScalingLegacyAlphaHandling, (advancedSettings && textureScalingVisible)||
            (textureAdvanced&&vulkanTextureScaling)},
        {ui->cb3DTextureScalingNativeMipFloor, textureAdvanced && (textureScalingVisible||vulkanTextureScaling) && textureFiltering},
        {ui->cb3DTextureScalingSourceMips, (advancedSettings && textureScalingVisible && textureFiltering)||
            (textureAdvanced&&vulkanTextureScaling&&textureFiltering)},
        {ui->cb3DHighPrecisionTextureCoordinates, textureAdvanced && (renderer == renderer3D_OpenGLCompute || vulkanTextures)},
        {ui->cb3DTextureFilterSpriteUVInset, spriteUVInsetVisible},
    }, 1);
    if (artifactOptionsLayout)
    {
        // The other edge controls require a subset of the same texture enhancements.
        artifactGroup->setVisible(smart2DFilteringApplicable);
        SetCompactGridOptions(artifactOptionsLayout, {
            {ui->cb3DTexture2DAtlasProtection, true},
            {ui->cb3DTextureScalingAlphaXBRZ, !textureAdvanced},
            {ui->cb3DTextureFilterSmart2D, textureAdvanced},
            {ui->cb3DTextureScalingEdgeExtendUnusedMargins, advancedSettings||(textureAdvanced&&vulkanTextureScaling)},
            {ui->reconstruction3DOptions, advancedSettings||(textureAdvanced&&vulkanTextureScaling)},
        }, 1);
    }
    ui->cbx3DTextureScalingAlgorithm->setEnabled(textureScalingActive);
    ui->lbl3DTextureScalingAlgorithm->setEnabled(textureScalingActive);
    ui->cb3DTextureScalingFrequentChangePolicy->setEnabled(
        (glSettings && ui->cb3DTextureScaling->isChecked()) || vulkanTextureScaling);
    ui->cb3DTextureScalingDeferred->setEnabled(textureScalingActive);
    ui->cb3DTextureScalingNativeMipFloor->setEnabled(
        textureControls && (textureScalingVisible||vulkanTextureScaling) && textureFiltering);
    ui->cb3DTextureScalingSourceMips->setEnabled(
        (glSettings && ui->cb3DTextureScaling->isChecked() && textureFiltering)||vulkanSourceMips);
    ui->cb3DTextureScalingEdgeExtendUnusedMargins->setEnabled(edgeExtendApplicable);
    ui->cbReconstructCompatible3D->setEnabled((glSettings && ui->cb3DTextureScaling->isChecked())||
        (vulkanTextureScaling&&!vulkanSourceMipAlpha));
    ui->cbReconstructCompatible3DEdgeContext->setEnabled(ui->cbReconstructCompatible3D->isEnabled() && ui->cbReconstructCompatible3D->isChecked());
    ui->cbReconstructCompatible3DFractionalAlpha->setEnabled(ui->cbReconstructCompatible3D->isEnabled() && ui->cbReconstructCompatible3D->isChecked());
    ui->cb3DTextureScalingLegacyAlphaHandling->setEnabled((glSettings && ui->cb3DTextureScaling->isChecked() && gpuTextureAlgorithm)||vulkanTextureScaling);
    ui->cb3DTextureScalingAlphaXBRZ->setEnabled(textureScalingActive);
    if (textureAlphaRow) textureAlphaRow->setVisible(textureAdvanced && textureScalingVisible);
    if (textureAlphaCombo) textureAlphaCombo->setEnabled(textureScalingActive);
    ui->cbxComputeHiResCoords->setEnabled(renderer == renderer3D_OpenGLCompute || vulkanTextures);
    ui->cbGLMSAA->setEnabled(glSettings || renderer==renderer3D_Vulkan);
    if(renderer==renderer3D_Vulkan || renderer==renderer3D_OpenGLCompute)
        setControlHelp(ui->cbGLMSAA,tr("Force DS polygon-edge anti-aliasing. When unchecked, the game controls anti-aliasing."));
    else setControlHelp(ui->cbGLMSAA,tr("Enable multisample anti-aliasing with the Classic OpenGL renderer."));

    syncScreenScalingControls(renderer);
    // Setup signals can reach here before the cutscene menu has copied the
    // scaler labels. Decorate them only once all three menus exist.
    if (cutsceneScaler)
        configureComputeOptions(computeShadersAvailable);
    updateTabVisibility(ui->cbAdvancedVideoSettings->isChecked());
}

void VideoSettingsDialog::setAffineControlsVisible(bool active, bool advanced)
{
    const bool showDetails = active && advanced && ui->cbWholeScene2DScaleHybridStrictAffineHighRes->isChecked();
    SetCompactGridOptions(affineBasicLayout, {
        {ui->cbWholeScene2DScaleHybridStrictAffineHighRes, active},
        {ui->cbWholeScene2DScaleHybridStrictAffineSourceEnhancement, advanced && active},
    }, 1);
    SetCompactGridOptions(affineAssemblyLayout, {
        {ui->cbWholeScene2DScaleHybridStrictAffineConnectedSources, showDetails},
        {ui->cbWholeScene2DScaleHybridStrictAffineOpaqueAssemblies, showDetails},
    }, 1);
    affineGroup->setVisible(active);
    affineGroup->setEnabled(active);
    affineAssemblyGroup->setVisible(showDetails);
    affineReconstructionGroup->setVisible(showDetails);
    affineEdgeGroup->setVisible(showDetails);
}

void VideoSettingsDialog::syncScreenScalingControls(int renderer)
{
    if (!settingsTabs) return;
    using Settings = melonDS::RendererSettings;
    using Mode = Settings::WholeScene2DScaleMode;
    auto& cfg = emuInstance->getGlobalConfig();
    const bool vulkan = renderer == renderer3D_Vulkan;
    const bool hardware = vulkan || RendererBackend::RequiresOpenGL(renderer);
    const bool advancedSettings = hardware && ui->cbAdvancedVideoSettings->isChecked();
    const bool wholeSceneEnabled = hardware && cfg.GetBool("3D.GL.WholeScene2DScale");
    const int scale = vulkanScale();
    const bool postOnly = vulkan && !Settings::SupportsVulkanHybrid(scale);
    const int configuredMode = cfg.GetInt("3D.GL.WholeScene2DScaleMode");
    const auto mode = vulkan ? Settings::GetVulkanSceneMode(configuredMode)
                             : Settings::GetWholeScene2DScaleMode(configuredMode);
    const int algorithm = cfg.GetInt("3D.GL.WholeScene2DScaleAlgorithm");
    const auto wholeSceneAlgorithm = Settings::SupportedScaleAlgorithm(
        Settings::GetScaleAlgorithm(algorithm), vulkan || computeShadersAvailable);
    {
        // Restore shared preferences without writing the current backend's
        // temporary fallback to the configuration.
        QSignalBlocker enableBlock(ui->cbWholeScene2DScale);
        QSignalBlocker algorithmBlock(ui->cbxWholeScene2DScaleAlgorithm);
        ui->cbWholeScene2DScale->setChecked(cfg.GetBool("3D.GL.WholeScene2DScale"));
        PopulateWholeScene2DScaleModeCombo(ui->cbxWholeScene2DScaleMode, advancedSettings,
                                          Settings::GetWholeScene2DScaleModeIndex(mode));
        SetScaleAlgorithmCombo(ui->cbxWholeScene2DScaleAlgorithm, algorithm);
    }
    updateScreenModeHelp(postOnly);
    const bool wholeSceneLegacyMode = mode == Mode::LegacyNativeUpscale;
    const bool wholeSceneHighResMode = mode == Mode::HighResCompositor;
    const bool wholeSceneFinalMode = mode == Mode::FinalNativeUpscale;
    const bool wholeSceneOverlayMode = mode == Mode::OverlayOperatorUpscale;
    const bool wholeSceneHybridMode = mode == Mode::ConservativeHybridUpscale;
    const bool active = wholeSceneEnabled && !postOnly;
    const bool hybridActive = active && wholeSceneHybridMode;
    const bool native3D = ui->cbWholeScene2DScaleFinalUpscaleRender3DNative->isChecked();
    const bool supportsNative3D = Settings::SupportsNative3DProducer(mode);
    if (ssao)
    {
        ssao->setEnabled(hardware);
        updateSSAOStrengthVisibility();
    }
    const bool showFinalUpscaleRender3DNative =
        wholeSceneEnabled && (wholeSceneFinalMode || (advancedSettings && supportsNative3D));
    const bool wholeSceneFinal3DResolve = active && supportsNative3D && scale > 1 && !native3D;
    const bool wholeSceneSplit3D = wholeSceneFinal3DResolve &&
        ui->cbWholeScene2DScaleFinalUpscale3DSplitSemantics->isChecked();
    const bool wholeSceneSupportsSourceBoundaryGuard =
        wholeSceneAlgorithm == GLScaleAlgorithm::Spline36 ||
        Settings::IsGLArtCNNAlgorithm(wholeSceneAlgorithm) ||
        Settings::IsGLCuNNyAlgorithm(wholeSceneAlgorithm) ||
        wholeSceneAlgorithm == GLScaleAlgorithm::NNEDI3 ||
        wholeSceneAlgorithm == GLScaleAlgorithm::XBRZ;

    if (cutsceneGroup)
    {
        const bool cutscenesAvailable = hybridActive && scale > 1;
        cutsceneGroup->setVisible(advancedSettings && cutscenesAvailable);
        cutsceneGroup->setEnabled(cutscenesAvailable);
    }
    ui->cbWholeScene2DScale->setEnabled(hardware);
    SetLayoutVisible(ui->horizontalLayoutWholeScene2DScaleMode, wholeSceneEnabled);
    SetLayoutVisible(ui->horizontalLayoutWholeScene2DScaleAlgorithm, wholeSceneEnabled);
    SetLayoutVisible(ui->horizontalLayoutWholeScene2DScaleFragmentationFallback, advancedSettings && wholeSceneEnabled);
    setAffineControlsVisible(hybridActive, advancedSettings);
    SetCompactGridOptions(compatibilityLayout, {
        {ui->cbWholeScene2DScaleExactFinalFallback, advancedSettings && wholeSceneEnabled && wholeSceneLegacyMode},
        {ui->cbWholeScene2DScaleForegroundOverlay, advancedSettings && wholeSceneEnabled && wholeSceneLegacyMode},
        {ui->cbWholeScene2DScaleCaptureBacked, advancedSettings && wholeSceneEnabled},
        {ui->cbWholeScene2DScaleSourceBoundaryGuard, advancedSettings && wholeSceneEnabled && wholeSceneLegacyMode &&
                                                       wholeSceneSupportsSourceBoundaryGuard},
        {ui->cbWholeScene2DScaleNoWrapFilterTaps, advancedSettings && wholeSceneEnabled && wholeSceneHighResMode &&
                                                 wholeSceneAlgorithm == Settings::GLScaleAlgorithm::Spline36},
    }, 1);
    ui->cbWholeScene2DScaleFinalUpscaleRender3DNative->setVisible(showFinalUpscaleRender3DNative);
    const bool hasScreenDiagnostics = SetCompactGridOptions(ui->gridLayoutWholeScene2DScaleOptions, {
        {ui->cbWholeScene2DScaleDebugTint, advancedSettings && wholeSceneEnabled},
        {ui->cbWholeScene2DScaleFinalUpscale3DCoverageAware, advancedSettings && wholeSceneFinal3DResolve},
        {ui->cbWholeScene2DScaleFinalUpscale3DRepresentativeSemantics, advancedSettings && wholeSceneFinal3DResolve},
        {ui->cbWholeScene2DScaleFinalUpscale3DSplitSemantics, advancedSettings && wholeSceneFinal3DResolve},
        {ui->cbWholeScene2DScaleFinalUpscale3DSharpenSplitCoverage, advancedSettings && wholeSceneSplit3D},
        {ui->cbWholeScene2DScaleLegacyFilteredCapture, advancedSettings && wholeSceneEnabled && wholeSceneFinalMode},
        {ui->cbWholeScene2DScaleOverlayLegacyUnderlay, advancedSettings && wholeSceneEnabled && (wholeSceneOverlayMode || wholeSceneHybridMode)},
        {ui->cbWholeScene2DScaleHybridWindowEdgeAssist, advancedSettings && wholeSceneEnabled && wholeSceneHybridMode},
        {ui->cbWholeScene2DScaleHybridTarget2AlphaBlendAssist, advancedSettings && wholeSceneEnabled && wholeSceneHybridMode},
        {ui->cbWholeScene2DScaleHybridNativeEffectGuard, advancedSettings && wholeSceneEnabled && wholeSceneHybridMode},
        {ui->cbWholeScene2DScaleHybridForeground2DBase, advancedSettings && wholeSceneEnabled && wholeSceneHybridMode},
        {ui->cbWholeScene2DScaleHybridCleanLegacyCandidate, advancedSettings && wholeSceneEnabled && wholeSceneHybridMode},
        {ui->cbWholeScene2DScaleHybridStrictAffineTopTextBG, advancedSettings && wholeSceneEnabled && wholeSceneHybridMode},
    }, 1);
    compatibilityGroup->setVisible(wholeSceneEnabled && (advancedSettings || wholeSceneFinalMode));
    experimentsGroup->setVisible(hasScreenDiagnostics || !ui->cbReadable3DTextureCache->isHidden());
    SetLayoutVisible(ui->horizontalLayoutWholeScene2DScaleFinalUpscale3DFilter, advancedSettings && wholeSceneFinal3DResolve);
    ui->cbxWholeScene2DScaleMode->setEnabled(wholeSceneEnabled);
    ui->lblWholeScene2DScaleMode->setEnabled(wholeSceneEnabled);
    ui->cbWholeScene2DScaleSourceBoundaryGuard->setEnabled(active && wholeSceneLegacyMode &&
                                                           wholeSceneSupportsSourceBoundaryGuard);
    ui->cbxWholeScene2DScaleAlgorithm->setEnabled(wholeSceneEnabled);
    ui->lblWholeScene2DScaleAlgorithm->setEnabled(wholeSceneEnabled);
    auto* fallbackChoices=ui->cbxWholeScene2DScaleFragmentationFallback;
    if (auto* choices=qobject_cast<QStandardItemModel*>(fallbackChoices->model()))
    {
        if (auto* final=choices->item(fallbackChoices->findData(int(WholeScene2DFragmentationFallback::FinalNative))))
        {
            final->setEnabled(wholeSceneHybridMode);
            setItemHelp(fallbackChoices, final->row(), wholeSceneHybridMode ? QString() : tr("Final-native fallback applies to Hybrid screen upscaling."));
        }
    }
    fallbackChoices->setEnabled(active);
    ui->lblWholeScene2DScaleFragmentationFallback->setEnabled(active);
    ui->cbWholeScene2DScaleExactFinalFallback->setEnabled(active && wholeSceneLegacyMode);
    ui->cbWholeScene2DScaleForegroundOverlay->setEnabled(active && wholeSceneLegacyMode);
    ui->cbWholeScene2DScaleDebugTint->setEnabled(wholeSceneEnabled);
    ui->cbWholeScene2DScaleNoWrapFilterTaps->setEnabled(
        active && wholeSceneHighResMode &&
        wholeSceneAlgorithm == Settings::GLScaleAlgorithm::Spline36);
    ui->cbWholeScene2DScaleFinalUpscaleRender3DNative->setEnabled(showFinalUpscaleRender3DNative);
    ui->cbWholeScene2DScaleFinalUpscale3DCoverageAware->setEnabled(wholeSceneFinal3DResolve);
    ui->cbWholeScene2DScaleFinalUpscale3DRepresentativeSemantics->setEnabled(wholeSceneFinal3DResolve);
    ui->cbWholeScene2DScaleFinalUpscale3DSplitSemantics->setEnabled(wholeSceneFinal3DResolve);
    ui->cbWholeScene2DScaleFinalUpscale3DSharpenSplitCoverage->setEnabled(wholeSceneSplit3D);
    ui->cbWholeScene2DScaleOverlayLegacyUnderlay->setEnabled(active && (wholeSceneOverlayMode || wholeSceneHybridMode));
    ui->cbWholeScene2DScaleHybridWindowEdgeAssist->setEnabled(hybridActive);
    ui->cbWholeScene2DScaleHybridTarget2AlphaBlendAssist->setEnabled(hybridActive);
    ui->cbWholeScene2DScaleHybridNativeEffectGuard->setEnabled(hybridActive);
    ui->cbWholeScene2DScaleHybridForeground2DBase->setEnabled(hybridActive);
    ui->cbWholeScene2DScaleHybridCleanLegacyCandidate->setEnabled(hybridActive && !(vulkan && native3D));
    ui->cbWholeScene2DScaleHybridStrictAffineHighRes->setEnabled(hybridActive);
    const bool reconstructionEnabled = hybridActive && ui->cbWholeScene2DScaleHybridStrictAffineHighRes->isChecked();
    const bool artwork = reconstructionEnabled && ui->cbWholeScene2DScaleHybridStrictAffineSourceEnhancement->isChecked();
    ui->cbWholeScene2DScaleHybridStrictAffineSourceEnhancement->setEnabled(reconstructionEnabled);
    affineReconstructionGroup->setEnabled(reconstructionEnabled);
    const auto effectiveAlpha = Settings::ResolveAffineAlphaReconstruction(
        Settings::GetAffineAlphaReconstruction(cfg.GetInt("3D.GL.HybridAffineAlpha")),
        wholeSceneAlgorithm);
    const auto automaticAlpha = Settings::ResolveAffineAlphaReconstruction(
        Settings::AffineAlphaReconstruction::Automatic, wholeSceneAlgorithm);
    affineAlphaCombo->setItemText(affineAlphaCombo->findData(5), tr("Automatic (%1)").arg(
        affineAlphaCombo->itemText(affineAlphaCombo->findData(static_cast<int>(automaticAlpha)))));
    const bool supportsPremultiplied = artwork && melonDS::UsePremultipliedArtworkRGB(true, wholeSceneAlgorithm, effectiveAlpha);
    nnedi3PremultipliedRGB->setEnabled(supportsPremultiplied);
    ui->cbWholeScene2DScaleHybridStrictAffineConnectedSources->setEnabled(reconstructionEnabled);
    ui->cbWholeScene2DScaleHybridStrictAffineOpaqueAssemblies->setEnabled(reconstructionEnabled);
    ui->cbWholeScene2DScaleHybridStrictAffineTopTextBG->setEnabled(vulkan ? reconstructionEnabled : artwork);
    ui->cbWholeScene2DScaleHybridStrictAffineMaskedOBJMLAA->setEnabled(reconstructionEnabled);
    ui->lblWholeScene2DScaleFinalUpscale3DFilter->setEnabled(wholeSceneFinal3DResolve);
    ui->cbxWholeScene2DScaleFinalUpscale3DFilter->setEnabled(wholeSceneFinal3DResolve);

    // Postprocessing uses the captured image for legacy filtering even
    // though Hybrid's foreground reconstruction is inactive.
    const bool producer = active && ui->cbVulkanHighResolutionCapture->isChecked();
    const bool premultiplied = supportsPremultiplied && nnedi3PremultipliedRGB->isChecked();
    const bool captureAvailable = vulkan ? producer && !premultiplied : wholeSceneEnabled;
    ui->cbWholeScene2DScaleCaptureBacked->setEnabled(captureAvailable);
    ui->cbWholeScene2DScaleLegacyFilteredCapture->setEnabled(
        wholeSceneFinalMode && captureAvailable && ui->cbWholeScene2DScaleCaptureBacked->isChecked());

    if (wholeSceneEnabled && postOnly)
        screenScalingHint->setText(tr("Displaying native DS pixels at 1×. Your selected mode and algorithm will resume at an enhanced resolution."));
    else if (wholeSceneEnabled && !vulkan && !computeShadersAvailable &&
             Settings::ScaleAlgorithmRequiresCompute(Settings::GetScaleAlgorithm(algorithm)))
        screenScalingHint->setText(tr("Using Spline36 on this device. Your selected algorithm requires OpenGL compute shaders."));
    else
        screenScalingHint->setText(tr("Hybrid keeps 3D sharp while upscaling supported sprites and backgrounds. Try Postprocessing if a scene looks wrong."));
}

void VideoSettingsDialog::applyTexture2DAtlasProtection(bool enabled)
{
    auto& cfg = emuInstance->getGlobalConfig();
    cfg.SetBool("3D.GL.TextureFilterSmart2D", enabled);
    cfg.SetBool("3D.GL.TextureFilterTranslucentGuard", enabled);
    cfg.SetBool("3D.GL.TextureFilterSpriteUVInset", enabled);
    cfg.SetBool("3D.GL.TextureScalingEdgeExtendUnusedMargins", enabled);
    cfg.SetBool("3D.GL.ReconstructCompatible3D", enabled);
    cfg.SetBool("3D.GL.ReconstructCompatible3DEdgeContext", enabled);
    cfg.SetBool("3D.GL.ReconstructCompatible3DFractionalAlpha", enabled);

    {
        QSignalBlocker blocker(ui->cb3DTextureFilterSmart2D);
        ui->cb3DTextureFilterSmart2D->setChecked(enabled);
    }
    {
        QSignalBlocker blocker(ui->cb3DTextureFilterTranslucentGuard);
        ui->cb3DTextureFilterTranslucentGuard->setChecked(enabled);
    }
    {
        QSignalBlocker blocker(ui->cb3DTextureFilterSpriteUVInset);
        ui->cb3DTextureFilterSpriteUVInset->setChecked(enabled);
    }
    {
        QSignalBlocker blocker(ui->cb3DTextureScalingEdgeExtendUnusedMargins);
        ui->cb3DTextureScalingEdgeExtendUnusedMargins->setChecked(enabled);
    }
    for (auto* checkbox : {ui->cbReconstructCompatible3D,
                           ui->cbReconstructCompatible3DEdgeContext,
                           ui->cbReconstructCompatible3DFractionalAlpha})
    {
        QSignalBlocker blocker(checkbox);
        checkbox->setChecked(enabled);
    }
    {
        QSignalBlocker blocker(ui->cb3DTexture2DAtlasProtection);
        ui->cb3DTexture2DAtlasProtection->setChecked(enabled);
    }
}

void VideoSettingsDialog::syncTexture2DAtlasProtectionCheckbox()
{
    const int enabledCount =
        static_cast<int>(ui->cb3DTextureFilterSmart2D->isChecked()) +
        static_cast<int>(ui->cb3DTextureFilterTranslucentGuard->isChecked()) +
        static_cast<int>(ui->cb3DTextureFilterSpriteUVInset->isChecked()) +
        static_cast<int>(ui->cb3DTextureScalingEdgeExtendUnusedMargins->isChecked()) +
        static_cast<int>(ui->cbReconstructCompatible3D->isChecked()) +
        static_cast<int>(ui->cbReconstructCompatible3DEdgeContext->isChecked()) +
        static_cast<int>(ui->cbReconstructCompatible3DFractionalAlpha->isChecked());
    const Qt::CheckState state =
        enabledCount == 0 ? Qt::Unchecked :
        enabledCount == 7 ? Qt::Checked :
        Qt::PartiallyChecked;

    QSignalBlocker blocker(ui->cb3DTexture2DAtlasProtection);
    ui->cb3DTexture2DAtlasProtection->setCheckState(state);
}

VideoSettingsDialog::VideoSettingsDialog(QWidget* parent) : QDialog(parent), ui(new Ui::VideoSettingsDialog)
{
    ui->setupUi(this);
    setupEnhancementSections();
    setAttribute(Qt::WA_DeleteOnClose);
    ui->cb3DTexture2DAtlasProtection->setTristate(true);

    QPushButton* whatsThisButton = ui->buttonBox->addButton("?", QDialogButtonBox::HelpRole);
    whatsThisButton->setAutoDefault(false);
    whatsThisButton->setDefault(false);
    whatsThisButton->setToolTip(tr("What's This?"));
    whatsThisButton->setWhatsThis(tr("Click this button, then click a video setting to show what it does."));
    connect(whatsThisButton, &QPushButton::clicked, this, [] { QWhatsThis::enterWhatsThisMode(); });

    CopyWhatsThis(ui->label_3, ui->cbxGLResolution);
    CopyWhatsThis(ui->lbl3DTextureAnisotropy, ui->cbx3DTextureAnisotropy);
    CopyWhatsThis(ui->lblAFImplementation, ui->cbxAFImplementation);
    CopyWhatsThis(ui->lbl3DTextureFilterMipDepth, ui->cbx3DTextureFilterMipDepth);
    CopyWhatsThis(ui->lbl3DTextureScalingAlgorithm, ui->cbx3DTextureScalingAlgorithm);
    CopyWhatsThis(ui->lblWholeScene2DScaleMode, ui->cbxWholeScene2DScaleMode);
    CopyWhatsThis(ui->lblWholeScene2DScaleAlgorithm, ui->cbxWholeScene2DScaleAlgorithm);
    CopyWhatsThis(ui->lblWholeScene2DScaleFinalUpscale3DFilter, ui->cbxWholeScene2DScaleFinalUpscale3DFilter);
    CopyWhatsThis(ui->lblWholeScene2DScaleFragmentationFallback, ui->cbxWholeScene2DScaleFragmentationFallback);

    emuInstance = ((MainWindow*)parent)->getEmuInstance();
    auto& cfg = emuInstance->getGlobalConfig();
    computeShadersAvailable = static_cast<MainWindow*>(parent)->supportsComputeShaders();
    // Normalize before taking Cancel snapshots, so neither the dialog nor its
    // Cancel action can restore options that this context cannot execute.
    Config::ConstrainVideoSettings(cfg, computeShadersAvailable);
    auto* wideGroup = new QGroupBox(tr("Widescreen"), this);
    auto* wideLayout = new QVBoxLayout(wideGroup);
    wideLayout->setAlignment(Qt::AlignTop);
    // Share label widths across the conditional sections, using the same
    // style-provided spacing as the other video settings groups.
    auto wideLabel = [this, wideGroup](const QString& text, QWidget* control = nullptr) {
        auto* label = new QLabel(text, wideGroup);
        label->setMinimumWidth(label->fontMetrics().horizontalAdvance(tr("Widescreen style:")));
        if (control)
        {
            label->setBuddy(control);
            label->setWhatsThis(control->whatsThis());
            label->setToolTip(control->toolTip());
        }
        return label;
    };
    auto setupWideForm = [](QFormLayout* form) {
        form->setContentsMargins(0,0,0,0);
        form->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
    };
    auto* methodRow = new QFormLayout;
    setupWideForm(methodRow);
    widescreenMethodCombo = new QComboBox(wideGroup);
    widescreenMethodCombo->setObjectName("widescreenMethod");
    widescreenMethodCombo->addItem(tr("Off"), WideMelon::Off);
    widescreenMethodCombo->addItem(tr("Expanded view (recommended)"), WideMelon::Renderer);
    widescreenMethodCombo->addItem(tr("Game patch (experimental)"), WideMelon::GamePatch);
    setItemHelp(widescreenMethodCombo, widescreenMethodCombo->findData(WideMelon::GamePatch),
        tr("Includes 542 nonempty published patch variants. Most have not been tested with this emulator. Matching uses the published game ID and header CRC; translated or modified games may behave differently."));
    setControlHelp(widescreenMethodCombo, tr(
        "<p><b>Off:</b> Use the original screen shape.</p>"
        "<p><b>Expanded view (recommended):</b> Show more scenery while keeping menus and interface proportions. "
        "Works without a game patch, but some games still hide objects or effects outside the original view.</p>"
        "<p><b>Game patch (experimental):</b> An alternative for supported games. May stretch menus and effects. "
        "Uses a published game patch and stretches the final picture, without separate FOV expansion. "
        "If no patch is available, the game keeps its original picture.</p>"
        "<p>Reset or reopen the game to apply changes. Use a fresh boot when changing methods: "
        "saved states can retain patches from the previous method.</p>"
        "<p>Supports Classic OpenGL, Compute and Vulkan. With multiple emulator instances open, "
        "close the other instances before resetting to apply widescreen changes.</p>"));
    const bool oldNative = !cfg.GetBool("3D.GL.WidescreenCustom") &&
        cfg.GetInt("3D.GL.WidescreenWidth") == 256 && cfg.GetInt("3D.GL.WidescreenHeight") == 192;
    int method = WideMelon::ValidateMethod(cfg.GetInt("3D.GL.WidescreenMethod"));
    if (method == WideMelon::Renderer && oldNative) method = WideMelon::Off;
    widescreenMethodCombo->setCurrentIndex(widescreenMethodCombo->findData(method));
    methodRow->addRow(wideLabel(tr("Widescreen method:"), widescreenMethodCombo), widescreenMethodCombo);
    wideLayout->addLayout(methodRow);
    widescreenMethodDescription = new QLabel(wideGroup);
    widescreenMethodDescription->setWordWrap(true);
    methodRow->addRow(nullptr, widescreenMethodDescription);
    widescreenRendererControls = new QWidget(wideGroup);
    auto* rendererWideLayout = new QFormLayout(widescreenRendererControls);
    setupWideForm(rendererWideLayout);
    widescreenCombo = new QComboBox(wideGroup);
    widescreenCombo->setObjectName("widescreenMode");
    widescreenCombo->addItem(tr("4:3"), 256);
    widescreenCombo->addItem(tr("16:10"), 308);
    widescreenCombo->addItem(tr("16:9"), 342);
    widescreenCombo->addItem(tr("21:9"), 448);
    widescreenCombo->addItem(tr("32:9"), 682);
    widescreenCombo->addItem(tr("3:4 (rotated games)"), -342);
    widescreenCombo->addItem(tr("9:16 (rotated games)"), -456);
    widescreenCombo->addItem(tr("Custom"), 0);
    const int wideHeight = WideMelon::ValidateHeight(cfg.GetInt("3D.GL.WidescreenHeight"));
    widescreenCombo->setCurrentIndex(std::max(0, widescreenCombo->findData(cfg.GetBool("3D.GL.WidescreenCustom") ? 0 :
        wideHeight > 192 ? -wideHeight : cfg.GetInt("3D.GL.WidescreenWidth"))));
    widescreenCombo->setWhatsThis(tr("Reveals additional 3D scenery at the sides in compatible games. "
        "Works with Classic OpenGL, Compute or Vulkan and keeps 2D content centered on the selected displays. "
        "Some games hide off-screen objects or use effects that cannot extend beyond the original screen. "
        "The 3:4 and 9:16 options extend the scene vertically for rotated games. After a 90-degree screen rotation, these appear as 4:3 and 16:9. "
        "Custom lets you choose an aspect ratio and expand the field of view on both axes. "
        "Set screen rotation separately. Reset or reopen the game to apply changes. Off restores normal renderer selection."));
    setControlHelp(widescreenCombo, widescreenCombo->whatsThis());
    rendererWideLayout->addRow(wideLabel(tr("Aspect ratio:"), widescreenCombo), widescreenCombo);
    widescreenCustomControls = new QWidget(wideGroup);
    auto* customLayout = new QFormLayout(widescreenCustomControls);
    customLayout->setContentsMargins(0, 0, 0, 0);
    auto* ratioRow = new QHBoxLayout;
    widescreenAspectWidth = new QSpinBox(widescreenCustomControls);
    widescreenAspectHeight = new QSpinBox(widescreenCustomControls);
    widescreenAspectWidth->setObjectName("widescreenAspectWidth");
    widescreenAspectHeight->setObjectName("widescreenAspectHeight");
    widescreenAspectWidth->setRange(1, 32);
    widescreenAspectHeight->setRange(1, 32);
    widescreenAspectWidth->setValue(cfg.GetInt("3D.GL.WidescreenAspectWidth"));
    widescreenAspectHeight->setValue(cfg.GetInt("3D.GL.WidescreenAspectHeight"));
    ratioRow->addWidget(widescreenAspectWidth);
    ratioRow->addWidget(new QLabel(tr(":"), widescreenCustomControls));
    ratioRow->addWidget(widescreenAspectHeight);
    ratioRow->addStretch();
    customLayout->addRow(tr("Aspect ratio:"), ratioRow);
    qobject_cast<QLabel*>(customLayout->labelForField(ratioRow))->setBuddy(widescreenAspectWidth);
    widescreenAspectWidth->setToolTip(tr("Shape of the expanded view before screen rotation, for example 4:3 or 16:9."));
    widescreenAspectHeight->setToolTip(widescreenAspectWidth->toolTip());
    setControlHelp(widescreenAspectWidth, widescreenAspectWidth->toolTip());
    setControlHelp(widescreenAspectHeight, widescreenAspectHeight->toolTip());
    widescreenFOVPercent = new QSpinBox(widescreenCustomControls);
    widescreenFOVPercent->setObjectName("widescreenFOVPercent");
    widescreenFOVPercent->setRange(100, 300);
    widescreenFOVPercent->setSingleStep(5);
    widescreenFOVPercent->setSuffix(tr("%"));
    widescreenFOVPercent->setValue(cfg.GetInt("3D.GL.WidescreenFOVPercent"));
    widescreenFOVPercent->setToolTip(tr("100% uses the smallest view of this shape that contains the original picture. "
        "Higher values reveal more scenery on both axes while preserving the native center. "
        "This is view expansion, not an angle in degrees: 4:3 at 150% gives 384 × 288. "
        "Games can still hide objects or effects outside their original view."));
    customLayout->addRow(tr("FOV expansion:"), widescreenFOVPercent);
    qobject_cast<QLabel*>(customLayout->labelForField(widescreenFOVPercent))->setBuddy(widescreenFOVPercent);
    setControlHelp(widescreenFOVPercent, widescreenFOVPercent->toolTip());
    widescreenCustomPreview = new QLabel(widescreenCustomControls);
    widescreenCustomPreview->setObjectName("widescreenCustomPreview");
    widescreenCustomPreview->setWordWrap(true);
    customLayout->addRow(widescreenCustomPreview);
    rendererWideLayout->addRow(nullptr, widescreenCustomControls);
    wideLayout->addWidget(widescreenRendererControls);
    widescreenPatchControls = new QWidget(wideGroup);
    auto* patchLayout = new QFormLayout(widescreenPatchControls);
    setupWideForm(patchLayout);
    widescreenPatchRatio = new QComboBox(widescreenPatchControls);
    widescreenPatchRatio->setObjectName("widescreenPatchRatio");
    widescreenPatchRatio->addItem(tr("16:10"), QSize(16,10));
    widescreenPatchRatio->addItem(tr("16:9"), QSize(16,9));
    widescreenPatchRatio->addItem(tr("21:9"), QSize(21,9));
    widescreenPatchRatio->addItem(tr("32:9"), QSize(32,9));
    widescreenPatchRatio->addItem(tr("Custom"), QSize(0,0));
    widescreenPatchCustomControls = new QWidget(widescreenPatchControls);
    auto* patchCustom = new QHBoxLayout(widescreenPatchCustomControls);
    patchCustom->setContentsMargins(0,0,0,0);
    widescreenPatchWidth = new QSpinBox(widescreenPatchCustomControls);
    widescreenPatchHeight = new QSpinBox(widescreenPatchCustomControls);
    widescreenPatchWidth->setObjectName("widescreenPatchAspectWidth");
    widescreenPatchHeight->setObjectName("widescreenPatchAspectHeight");
    widescreenPatchWidth->setRange(1,32); widescreenPatchHeight->setRange(1,32);
    widescreenPatchWidth->setValue(cfg.GetInt("3D.GL.WidescreenPatchAspectWidth"));
    widescreenPatchHeight->setValue(cfg.GetInt("3D.GL.WidescreenPatchAspectHeight"));
    int patchChoice = widescreenPatchRatio->count()-1;
    for (int i=0;i<widescreenPatchRatio->count()-1;++i)
    {
        const auto ratio = widescreenPatchRatio->itemData(i).toSize();
        if (ratio.width()*widescreenPatchHeight->value() == ratio.height()*widescreenPatchWidth->value()) patchChoice=i;
    }
    widescreenPatchRatio->setCurrentIndex(patchChoice);
    patchCustom->addWidget(widescreenPatchWidth);
    patchCustom->addWidget(new QLabel(":")); patchCustom->addWidget(widescreenPatchHeight); patchCustom->addStretch();
    patchLayout->addRow(wideLabel(tr("Aspect ratio:"), widescreenPatchRatio), widescreenPatchRatio);
    patchLayout->addRow(nullptr, widescreenPatchCustomControls);
    widescreenPatchStatus = new QLabel(widescreenPatchControls);
    widescreenPatchStatus->setObjectName("widescreenPatchStatus");
    widescreenPatchStatus->setWordWrap(true);
    patchLayout->addRow(nullptr, widescreenPatchStatus);
    wideLayout->addWidget(widescreenPatchControls);
    auto* displayRow = new QFormLayout;
    setupWideForm(displayRow);
    auto* displayLabel = wideLabel(tr("Display:"));
    widescreenDisplayCombo = new QComboBox(wideGroup);
    widescreenDisplayCombo->setObjectName("widescreenDisplay");
    widescreenDisplayCombo->addItem(tr("Top"), WideMelon::Top);
    widescreenDisplayCombo->addItem(tr("Bottom"), WideMelon::Bottom);
    widescreenDisplayCombo->addItem(tr("Both"), WideMelon::Both);
    widescreenDisplayCombo->setCurrentIndex(WideMelon::ValidateDisplayTarget(cfg.GetInt("3D.GL.WidescreenDisplay")));
    widescreenDisplayCombo->setWhatsThis(tr("Choose which physical display can show the extra 3D scenery. "
        "Both is useful for games that move 3D between displays; it does not duplicate the scene. "
        "Some images copied by the game and other 2D artwork still keep their original size. "
        "On a wide bottom display, touch controls stay in the original center area. Reset or reopen the game to apply changes."));
    displayLabel->setBuddy(widescreenDisplayCombo);
    displayLabel->setWhatsThis(widescreenDisplayCombo->whatsThis());
    displayRow->addRow(displayLabel, widescreenDisplayCombo);
    wideLayout->addLayout(displayRow);
    widescreenExtendWindows = new QCheckBox(tr("Extend screen masks and transitions"), wideGroup);
    widescreenExtendWindows->setObjectName("widescreenExtendWindows");
    widescreenExtendWindows->setChecked(cfg.GetBool("3D.GL.WidescreenExtendWindows"));
    widescreenExtendWindows->setWhatsThis(tr("Extend supported screen masks, the areas a game hides, and solid transition effects into the extra screen area. "
        "Continues letterboxed 3D cutscenes, sky bands, and repeating location or season banners at the sides. Inset dialogue frames stay within the original picture. "
        "Disable this if borders or transitions look wrong. Without it, masked scenes may have black margins. "
        "Reset or reopen the game to apply changes."));
    wideLayout->addWidget(widescreenExtendWindows);
    widescreenExpandNarrowBorders = new QCheckBox(tr("Expand scenes behind narrow borders"), wideGroup);
    widescreenExpandNarrowBorders->setObjectName("widescreenExpandNarrowBorders");
    widescreenExpandNarrowBorders->setChecked(cfg.GetBool("3D.GL.WidescreenExpandNarrowBorders"));
    widescreenExpandNarrowBorders->setWhatsThis(tr("Try this when a 3D scene stays inside black side borders with widescreen enabled. "
        "Reveals scenery behind some thin borders without stretching logos or other 2D artwork. "
        "May reveal unintended scenery or effects outside the original picture. "
        "Turn it off if borders or transitions look wrong. Requires Extend screen masks and transitions, "
        "and works with regular, rotated-game and Custom aspect ratios. "
        "Reset or reopen the game to apply changes."));
    wideLayout->addWidget(widescreenExpandNarrowBorders);
    widescreenGameFixes = new QCheckBox(tr("Game-specific widescreen fixes (experimental)"), wideGroup);
    widescreenGameFixes->setObjectName("widescreenGameFixes");
    widescreenGameFixes->setChecked(cfg.GetBool("3D.GL.WidescreenGameFixes"));
    wideLayout->addWidget(widescreenGameFixes);

    widescreenLoadWiderMaps = new QCheckBox(tr("Show more of the map in Pokémon"), wideGroup);
    widescreenLoadWiderMaps->setObjectName("widescreenLoadWiderMaps");
    widescreenLoadWiderMaps->setChecked(cfg.GetBool("3D.GL.WidescreenLoadWiderMaps"));
    widescreenLoadWiderMaps->setToolTip(tr("Requires game-specific widescreen fixes. Loads more nearby scenery in Black, White, Black 2, and White 2 to suit your screen shape and field of view. Very wide or tall views can still show the edge of the map. To turn this on or off, save in-game first, then restart the game. Save states only work with the setting they were created with."));
    auto* mapRow = new QHBoxLayout;
    auto* style = widescreenGameFixes->style();
    const int indent = style->pixelMetric(QStyle::PM_IndicatorWidth, nullptr, widescreenGameFixes)
                     + style->pixelMetric(QStyle::PM_CheckBoxLabelSpacing, nullptr, widescreenGameFixes);
    mapRow->setContentsMargins(indent, 0, 0, 0);
    mapRow->addWidget(widescreenLoadWiderMaps);
    wideLayout->addLayout(mapRow);
    connect(widescreenGameFixes, &QCheckBox::toggled, this, &VideoSettingsDialog::updateWidescreenControls);
    connect(widescreenExtendWindows, &QCheckBox::toggled, this, &VideoSettingsDialog::updateWidescreenControls);
    connect(widescreenCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), this, &VideoSettingsDialog::updateWidescreenControls);
    for (auto* spin : {widescreenAspectWidth, widescreenAspectHeight, widescreenFOVPercent})
        connect(spin, QOverload<int>::of(&QSpinBox::valueChanged), this, &VideoSettingsDialog::updateWidescreenControls);
    connect(widescreenMethodCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), this, &VideoSettingsDialog::updateWidescreenControls);
    connect(widescreenPatchRatio, QOverload<int>::of(&QComboBox::currentIndexChanged), this, &VideoSettingsDialog::updateWidescreenControls);
    for (auto* spin : {widescreenPatchWidth, widescreenPatchHeight})
        connect(spin, QOverload<int>::of(&QSpinBox::valueChanged), this, &VideoSettingsDialog::updateWidescreenControls);
    auto* patchStatusTimer = new QTimer(this);
    patchStatusTimer->setInterval(1000);
    connect(patchStatusTimer, &QTimer::timeout, this, [this] {
        if (widescreenMethodCombo->currentData().toInt() == WideMelon::GamePatch) updateWidescreenControls();
    });
    patchStatusTimer->start();
    updateWidescreenControls();
    auto* wideRestartHelp = new QLabel(tr("Reset or reopen the game to apply changes."), wideGroup);
    wideRestartHelp->setWordWrap(true);
    wideLayout->addWidget(wideRestartHelp);
    // Enhancement setup already occupies the diagnostics rows. Append this
    // independent section so expanding diagnostics cannot overlap it.
    ui->gridLayout_4->addWidget(wideGroup, ui->gridLayout_4->rowCount(), 0);
    oldAdvancedVideoSettings = cfg.GetBool("3D.GL.AdvancedVideoSettings");
    oldAffineAlpha = cfg.GetInt("3D.GL.HybridAffineAlpha");
    oldAffineSampling = cfg.GetInt("3D.GL.HybridAffineSampling");
    oldNNEDI3PremultipliedRGB = cfg.GetBool("3D.GL.HybridNNEDI3PremultipliedRGB");
    {
        QSignalBlocker blocker(nnedi3PremultipliedRGB);
        nnedi3PremultipliedRGB->setChecked(oldNNEDI3PremultipliedRGB);
    }
    {
        QSignalBlocker a(affineAlphaCombo), b(affineSamplingCombo);
        affineAlphaCombo->setCurrentIndex(affineAlphaCombo->findData(oldAffineAlpha));
        affineSamplingCombo->setCurrentIndex(affineSamplingCombo->findData(oldAffineSampling));
    }
    {
        QSignalBlocker blocker(ui->cbAdvancedVideoSettings);
        ui->cbAdvancedVideoSettings->setChecked(oldAdvancedVideoSettings != 0);
    }

    PopulateScaleAlgorithmCombo(ui->cbx3DTextureScalingAlgorithm, {
        GLScaleAlgorithm::Spline36,
        GLScaleAlgorithm::XBRZ,
        GLScaleAlgorithm::ArtCNN,
        GLScaleAlgorithm::ArtCNNDN,
        GLScaleAlgorithm::NNEDI3,
        GLScaleAlgorithm::CuNNy4x32,
    });
    PopulateAnisotropyCombo(ui->cbx3DTextureAnisotropy);
    PopulateTextureFilterMipDepthCombo(ui->cbx3DTextureFilterMipDepth);
    PopulateWholeScene2DScaleModeCombo(ui->cbxWholeScene2DScaleMode,
                                       ui->cbAdvancedVideoSettings->isChecked(),
                                       melonDS::RendererSettings::GetWholeScene2DScaleModeIndex(
                                           WholeScene2DScaleMode::ConservativeHybridUpscale));
    PopulateWholeScene2DFragmentationFallbackCombo(ui->cbxWholeScene2DScaleFragmentationFallback);
    PopulateFinalUpscale3DFilterCombo(ui->cbxWholeScene2DScaleFinalUpscale3DFilter);
    PopulateScaleAlgorithmCombo(ui->cbxWholeScene2DScaleAlgorithm, {
        GLScaleAlgorithm::Spline36,
        GLScaleAlgorithm::XBRZ,
        GLScaleAlgorithm::ArtCNN,
        GLScaleAlgorithm::ArtCNNDN,
        GLScaleAlgorithm::NNEDI3,
        GLScaleAlgorithm::CuNNy4x32,
    });

    connect(ui->btnRecommendedDefaults, &QPushButton::clicked,
            this, &VideoSettingsDialog::applyRecommendedDefaults);

    oldRenderer = cfg.GetInt("3D.Renderer");
    oldVulkanHighResolutionCapture = cfg.GetBool("3D.Vulkan.HighResolutionCapture");
    oldCNNHalf = cfg.GetBool("3D.GL.CNNHalf");
    oldSSAO = cfg.GetBool("3D.SSAO");
    oldSSAOStrength = cfg.GetInt("3D.SSAOStrengthPercent");
    oldCuNNyVectors = cfg.GetBool("3D.GL.CuNNyVectors");
    oldGPUProfiling = cfg.GetBool("3D.Vulkan.GPUProfiling");
    oldDisplayMethod = cfg.GetInt("Screen.DisplayMethod");
    oldVSync = cfg.GetBool("Screen.VSync");
    oldVSyncInterval = cfg.GetInt("Screen.VSyncInterval");
    oldSoftThreaded = cfg.GetBool("3D.Soft.Threaded");
    oldGLScale = cfg.GetInt("3D.GL.ScaleFactor");
    oldGLBetterPolygons = cfg.GetBool("3D.GL.BetterPolygons");
    oldReadable3DTextureCache = cfg.GetBool("3D.GL.ReadableTextureCache");
    oldHighPrecisionTextureCoordinates = cfg.GetBool("3D.GL.TextureScalingHighPrecisionCoordinates");
    oldTextureFilter.Anisotropy = cfg.GetInt("3D.GL.TextureAnisotropy");
    oldTextureFilter.Implementation = cfg.GetInt("3D.GL.AFImplementation");
    oldTextureFilter.BinaryAlphaHandling = cfg.GetBool("3D.GL.TextureFilterBinaryAlphaHandling");
    oldTextureFilter.TopologyAwareMipHandling = cfg.GetBool("3D.GL.TextureFilterMipmapPremultipliedAlphaHandling");
    oldTextureFilter.MipmapSubrectHandling = cfg.GetBool("3D.GL.TextureFilterMipmapSubrectHandling");
    oldTextureFilter.Smart2DFiltering = cfg.GetBool("3D.GL.TextureFilterSmart2D");
    oldTextureFilter.TranslucentTextureFilteringGuard = cfg.GetBool("3D.GL.TextureFilterTranslucentGuard");
    oldTextureFilter.SpriteUVInset = cfg.GetBool("3D.GL.TextureFilterSpriteUVInset");
    oldTextureFilter.MipmapAlphaHandling = cfg.GetBool("3D.GL.TextureFilterMipmapAlphaHandling");
    oldTextureFilter.MipDepth = melonDS::RendererSettings::GetTextureFilterMipDepthIndex(
        melonDS::RendererSettings::GetTextureFilterMipDepth(cfg.GetInt("3D.GL.TextureFilterMipDepth")));
    oldTextureScaling.Enabled = cfg.GetBool("3D.GL.TextureScaling");
    oldTextureScaling.Algorithm = ReadScaleAlgorithmConfig(cfg, "3D.GL.TextureScalingAlgorithm", true);
    oldTextureScaling.FrequentChangePolicy = cfg.GetBool("3D.GL.TextureScalingFrequentChangePolicy");
    oldTextureScaling.Deferred = cfg.GetBool("3D.GL.TextureScalingDeferred");
    oldTextureScaling.NativeMipFloor = cfg.GetBool("3D.GL.TextureScalingNativeMipFloor");
    oldTextureScaling.SourceMips = cfg.GetBool("3D.GL.TextureScalingSourceMips");
    oldTextureScaling.EdgeExtendUnusedMargins = cfg.GetBool("3D.GL.TextureScalingEdgeExtendUnusedMargins");
    oldTextureScaling.ReconstructCompatible3D = cfg.GetBool("3D.GL.ReconstructCompatible3D");
    oldTextureScaling.ReconstructCompatible3DEdgeContext = cfg.GetBool("3D.GL.ReconstructCompatible3DEdgeContext");
    oldTextureScaling.ReconstructCompatible3DFractionalAlpha = cfg.GetBool("3D.GL.ReconstructCompatible3DFractionalAlpha");
    oldTextureScaling.LegacyAlphaHandling = cfg.GetBool("3D.GL.TextureScalingLegacyAlphaHandling");
    oldTextureScaling.QualityAlphaHandling = cfg.GetBool("3D.GL.TextureScalingQualityAlphaHandling");
    oldTextureScaling.Alpha = cfg.GetInt("3D.GL.TextureScalingAlpha");
    oldWholeScene2D.Enabled = cfg.GetBool("3D.GL.WholeScene2DScale");
    oldWholeScene2D.SourceBoundaryGuard = cfg.GetBool("3D.GL.WholeScene2DScaleSourceBoundaryGuard");
    oldWholeScene2D.Mode = melonDS::RendererSettings::GetWholeScene2DScaleModeIndex(
        melonDS::RendererSettings::GetWholeScene2DScaleMode(cfg.GetInt("3D.GL.WholeScene2DScaleMode")));
    oldWholeScene2D.Algorithm = ReadScaleAlgorithmConfig(cfg, "3D.GL.WholeScene2DScaleAlgorithm", true);
    oldWholeScene2D.FragmentationFallback = melonDS::RendererSettings::GetWholeScene2DFragmentationFallbackIndex(
        melonDS::RendererSettings::GetWholeScene2DFragmentationFallback(cfg.GetInt("3D.GL.WholeScene2DScaleFragmentationFallback")));
    oldWholeScene2D.ExactFinalFallback = cfg.GetBool("3D.GL.WholeScene2DScaleExactFinalFallback");
    oldWholeScene2D.ForegroundOverlay = cfg.GetBool("3D.GL.WholeScene2DScaleForegroundOverlay");
    oldWholeScene2D.CaptureBacked = cfg.GetBool("3D.GL.WholeScene2DScaleCaptureBacked");
    oldWholeScene2D.DebugTint = cfg.GetBool("3D.GL.WholeScene2DScaleDebugTint");
    oldWholeScene2D.NoWrapFilterTaps = cfg.GetBool("3D.GL.WholeScene2DScaleNoWrapFilterTaps");
    oldWholeScene2D.FinalUpscaleRender3DNative = cfg.GetBool("3D.GL.WholeScene2DScaleFinalUpscaleRender3DNative");
    oldWholeScene2D.FinalUpscale3DFilter = melonDS::RendererSettings::GetFinalUpscale3DDownsampleFilterIndex(
        melonDS::RendererSettings::GetFinalUpscale3DDownsampleFilter(cfg.GetInt("3D.GL.WholeScene2DScaleFinalUpscale3DFilter")));
    oldWholeScene2D.FinalUpscale3DCoverageAware = cfg.GetBool("3D.GL.WholeScene2DScaleFinalUpscale3DCoverageAware");
    oldWholeScene2D.FinalUpscale3DRepresentativeSemantics = cfg.GetBool("3D.GL.WholeScene2DScaleFinalUpscale3DRepresentativeSemantics");
    oldWholeScene2D.FinalUpscale3DSplitSemantics = cfg.GetBool("3D.GL.WholeScene2DScaleFinalUpscale3DSplitSemantics");
    oldWholeScene2D.FinalUpscale3DSharpenSplitCoverage = cfg.GetBool("3D.GL.WholeScene2DScaleFinalUpscale3DSharpenSplitCoverage");
    oldWholeScene2D.LegacyFilteredCapture = cfg.GetBool("3D.GL.WholeScene2DScaleLegacyFilteredCapture");
    oldWholeScene2D.OverlayLegacyUnderlay = cfg.GetBool("3D.GL.WholeScene2DScaleOverlayLegacyUnderlay");
    oldWholeScene2D.HybridWindowEdgeAssist = cfg.GetBool("3D.GL.WholeScene2DScaleHybridWindowEdgeAssist");
    oldWholeScene2D.HybridTarget2AlphaBlendAssist = cfg.GetBool("3D.GL.WholeScene2DScaleHybridTarget2AlphaBlendAssist");
    oldWholeScene2D.HybridNativeEffectGuard = cfg.GetBool("3D.GL.WholeScene2DScaleHybridNativeEffectGuard");
    oldWholeScene2D.HybridForeground2DBase = cfg.GetBool("3D.GL.WholeScene2DScaleHybridForeground2DBase");
    oldWholeScene2D.HybridCleanLegacyCandidate = cfg.GetBool("3D.GL.WholeScene2DScaleHybridCleanLegacyCandidate");
    oldWholeScene2D.HybridStrictAffineHighRes = cfg.GetBool("3D.GL.WholeScene2DScaleHybridStrictAffineHighRes");
    oldWholeScene2D.HybridStrictAffineSourceEnhancement = cfg.GetBool("3D.GL.WholeScene2DScaleHybridStrictAffineSourceEnhancement");
    oldWholeScene2D.HybridStrictAffineConnectedSources = cfg.GetBool("3D.GL.WholeScene2DScaleHybridStrictAffineConnectedSources");
    oldWholeScene2D.HybridStrictAffineOpaqueAssemblies = cfg.GetBool("3D.GL.WholeScene2DScaleHybridStrictAffineOpaqueAssemblies");
    oldWholeScene2D.HybridStrictAffineTopTextBG = cfg.GetBool("3D.GL.WholeScene2DScaleHybridStrictAffineTopTextBG");
    oldWholeScene2D.HybridStrictAffineMaskedOBJMLAA = cfg.GetBool("3D.GL.WholeScene2DScaleHybridStrictAffineMaskedOBJMLAA");
    oldHiresCoordinates = cfg.GetBool("3D.GL.HiresCoordinates");
    oldGLMSAA = cfg.GetBool("3D.GL.MSAA");

    grp3DRenderer = new QButtonGroup(this);
    grp3DRenderer->addButton(ui->rb3DSoftware, renderer3D_Software);
    grp3DRenderer->addButton(ui->rb3DOpenGL,   renderer3D_OpenGL);
    grp3DRenderer->addButton(ui->rb3DCompute,  renderer3D_OpenGLCompute);
    grp3DRenderer->addButton(ui->rb3DVulkan,   renderer3D_Vulkan);
#ifndef VULKANRENDERER_ENABLED
    ui->rb3DVulkan->hide();
#endif
#if QT_VERSION < QT_VERSION_CHECK(5, 15, 0)
    connect(grp3DRenderer, SIGNAL(buttonClicked(int)), this, SLOT(onChange3DRenderer(int)));
#else
    connect(grp3DRenderer, SIGNAL(idClicked(int)), this, SLOT(onChange3DRenderer(int)));
#endif
    const int available = RendererBackend::AvailableRenderer(oldRenderer);
    grp3DRenderer->button(RendererBackend::RequiresOpenGLView(available, WideMelon::CurrentConfiguration()) && !RendererBackend::RequiresOpenGL(available)
        ? renderer3D_OpenGL : available)->setChecked(true);
    if (WideMelon::NeedsPresentation())
    {
        ui->rb3DSoftware->setEnabled(false);
        ui->rb3DVulkan->setEnabled(!RendererBackend::RequiresOpenGLView(renderer3D_Vulkan, WideMelon::CurrentConfiguration()));
        ui->rb3DSoftware->setWhatsThis(tr("Widescreen requires Classic OpenGL, Compute or Vulkan. Turn widescreen off and reset or reopen the game to use Software."));
    }

#ifndef OGLRENDERER_ENABLED
    ui->rb3DOpenGL->setEnabled(false);
#endif

#ifdef VULKANRENDERER_ENABLED
    if (!RendererBackend::VulkanAvailable())
    {
        ui->rb3DVulkan->setEnabled(false);
        ui->rb3DVulkan->setText(tr("Vulkan (Unavailable)"));
        ui->rb3DVulkan->setToolTip(tr("Vulkan requires a compatible Vulkan 1.1 driver and the shader compiler supplied with melonDS."));
    }
#endif
    ui->rb3DCompute->setEnabled(computeShadersAvailable);

    ui->cbVSync->setChecked(oldVSync != 0);
    ui->sbVSyncInterval->setValue(oldVSyncInterval);

    ui->cbSoftwareThreaded->setChecked(oldSoftThreaded);
    ui->cbVulkanHighResolutionCapture->setChecked(oldVulkanHighResolutionCapture);
    ui->cbCNNHalf->setChecked(oldCNNHalf);
    ui->cbCuNNyVectors->setChecked(oldCuNNyVectors);
    ui->cbCuNNyVectors->setEnabled(oldCNNHalf);
    connect(ui->cbCNNHalf, &QCheckBox::toggled, ui->cbCuNNyVectors, &QWidget::setEnabled);
    connect(ui->cbCuNNyVectors, &QCheckBox::toggled, this, [this](bool enabled) {
        emuInstance->getGlobalConfig().SetBool("3D.GL.CuNNyVectors", enabled);
        emit updateVideoSettings(false);
    });
    connect(ui->cbCNNHalf, &QCheckBox::toggled, this, [this](bool enabled) {
        emuInstance->getGlobalConfig().SetBool("3D.GL.CNNHalf", enabled);
        emit updateVideoSettings(false);
    });
    ui->cbGPUProfiling->setChecked(oldGPUProfiling);
    connect(ui->cbGPUProfiling, &QCheckBox::toggled, this, [this](bool enabled) {
        emuInstance->getGlobalConfig().SetBool("3D.Vulkan.GPUProfiling", enabled);
        emit updateVideoSettings(false);
    });
    connect(ui->cbVulkanHighResolutionCapture, &QCheckBox::toggled, this, [this](bool enabled) {
        emuInstance->getGlobalConfig().SetBool("3D.Vulkan.HighResolutionCapture", enabled);
        setEnabled();
        emit updateVideoSettings(false);
    });
    for (int i = 1; i <= 16; i++)
        ui->cbxGLResolution->addItem(QString("%1x native (%2x%3)").arg(i).arg(256*i).arg(192*i), i);
    ui->cbxGLResolution->setCurrentIndex(oldGLScale-1);

    ui->cbBetterPolygons->setChecked(oldGLBetterPolygons != 0);
    ui->cbReadable3DTextureCache->setChecked(oldReadable3DTextureCache != 0);
    SetAnisotropyCombo(ui->cbx3DTextureAnisotropy, oldTextureFilter.Anisotropy);
    ui->cbxAFImplementation->setCurrentIndex(oldTextureFilter.Implementation);
    ui->cb3DTextureFilterBinaryAlphaHandling->setChecked(oldTextureFilter.BinaryAlphaHandling != 0);
    ui->cb3DTextureFilterMipmapTopologyHandling->setChecked(oldTextureFilter.TopologyAwareMipHandling != 0);
    ui->cb3DTextureFilterMipmapSubrectHandling->setChecked(oldTextureFilter.MipmapSubrectHandling != 0);
    ui->cb3DTextureFilterSmart2D->setChecked(oldTextureFilter.Smart2DFiltering != 0);
    ui->cb3DTextureFilterTranslucentGuard->setChecked(oldTextureFilter.TranslucentTextureFilteringGuard != 0);
    ui->cb3DTextureFilterSpriteUVInset->setChecked(oldTextureFilter.SpriteUVInset != 0);
    ui->cb3DTextureFilterMipmapAlphaHandling->setChecked(oldTextureFilter.MipmapAlphaHandling != 0);
    SetTextureFilterMipDepthCombo(ui->cbx3DTextureFilterMipDepth, oldTextureFilter.MipDepth);
    {
        QSignalBlocker blocker(ui->cb3DTextureScaling);
        ui->cb3DTextureScaling->setChecked(oldTextureScaling.Enabled != 0);
    }
    ui->cb3DHighPrecisionTextureCoordinates->setChecked(
        oldHighPrecisionTextureCoordinates != 0);
    SetScaleAlgorithmCombo(ui->cbx3DTextureScalingAlgorithm, oldTextureScaling.Algorithm);
    ui->cb3DTextureScalingFrequentChangePolicy->setChecked(oldTextureScaling.FrequentChangePolicy != 0);
    ui->cb3DTextureScalingDeferred->setChecked(oldTextureScaling.Deferred != 0);
    ui->cb3DTextureScalingNativeMipFloor->setChecked(oldTextureScaling.NativeMipFloor != 0);
    ui->cb3DTextureScalingSourceMips->setChecked(oldTextureScaling.SourceMips != 0);
    ui->cb3DTextureScalingEdgeExtendUnusedMargins->setChecked(oldTextureScaling.EdgeExtendUnusedMargins != 0);
    ui->cbReconstructCompatible3D->setChecked(oldTextureScaling.ReconstructCompatible3D != 0);
    ui->cbReconstructCompatible3DEdgeContext->setChecked(oldTextureScaling.ReconstructCompatible3DEdgeContext != 0);
    ui->cbReconstructCompatible3DFractionalAlpha->setChecked(oldTextureScaling.ReconstructCompatible3DFractionalAlpha != 0);
    ui->cb3DTextureScalingLegacyAlphaHandling->setChecked(oldTextureScaling.LegacyAlphaHandling != 0);
    {
        QSignalBlocker blocker(ui->cb3DTextureScalingAlphaXBRZ);
        ui->cb3DTextureScalingAlphaXBRZ->setChecked(oldTextureScaling.Alpha == 3);
    }
    syncTexture2DAtlasProtectionCheckbox();
    ui->cbWholeScene2DScale->setChecked(oldWholeScene2D.Enabled != 0);
    ui->cbWholeScene2DScaleSourceBoundaryGuard->setChecked(oldWholeScene2D.SourceBoundaryGuard != 0);
    SetWholeScene2DScaleModeCombo(ui->cbxWholeScene2DScaleMode, oldWholeScene2D.Mode);
    SetScaleAlgorithmCombo(ui->cbxWholeScene2DScaleAlgorithm, oldWholeScene2D.Algorithm);
    SetWholeScene2DFragmentationFallbackCombo(ui->cbxWholeScene2DScaleFragmentationFallback, oldWholeScene2D.FragmentationFallback);
    ui->cbWholeScene2DScaleExactFinalFallback->setChecked(oldWholeScene2D.ExactFinalFallback != 0);
    ui->cbWholeScene2DScaleForegroundOverlay->setChecked(oldWholeScene2D.ForegroundOverlay != 0);
    ui->cbWholeScene2DScaleCaptureBacked->setChecked(oldWholeScene2D.CaptureBacked != 0);
    ui->cbWholeScene2DScaleDebugTint->setChecked(oldWholeScene2D.DebugTint != 0);
    ui->cbWholeScene2DScaleNoWrapFilterTaps->setChecked(oldWholeScene2D.NoWrapFilterTaps != 0);
    ui->cbWholeScene2DScaleFinalUpscaleRender3DNative->setChecked(oldWholeScene2D.FinalUpscaleRender3DNative != 0);
    ui->cbWholeScene2DScaleFinalUpscale3DCoverageAware->setChecked(oldWholeScene2D.FinalUpscale3DCoverageAware != 0);
    ui->cbWholeScene2DScaleFinalUpscale3DRepresentativeSemantics->setChecked(oldWholeScene2D.FinalUpscale3DRepresentativeSemantics != 0);
    ui->cbWholeScene2DScaleFinalUpscale3DSplitSemantics->setChecked(oldWholeScene2D.FinalUpscale3DSplitSemantics != 0);
    ui->cbWholeScene2DScaleFinalUpscale3DSharpenSplitCoverage->setChecked(oldWholeScene2D.FinalUpscale3DSharpenSplitCoverage != 0);
    ui->cbWholeScene2DScaleLegacyFilteredCapture->setChecked(oldWholeScene2D.LegacyFilteredCapture != 0);
    ui->cbWholeScene2DScaleOverlayLegacyUnderlay->setChecked(oldWholeScene2D.OverlayLegacyUnderlay != 0);
    ui->cbWholeScene2DScaleHybridWindowEdgeAssist->setChecked(oldWholeScene2D.HybridWindowEdgeAssist != 0);
    ui->cbWholeScene2DScaleHybridTarget2AlphaBlendAssist->setChecked(oldWholeScene2D.HybridTarget2AlphaBlendAssist != 0);
    ui->cbWholeScene2DScaleHybridNativeEffectGuard->setChecked(oldWholeScene2D.HybridNativeEffectGuard != 0);
    ui->cbWholeScene2DScaleHybridForeground2DBase->setChecked(oldWholeScene2D.HybridForeground2DBase != 0);
    ui->cbWholeScene2DScaleHybridCleanLegacyCandidate->setChecked(oldWholeScene2D.HybridCleanLegacyCandidate != 0);
    {
        QSignalBlocker blocker(ui->cbWholeScene2DScaleHybridStrictAffineHighRes);
        ui->cbWholeScene2DScaleHybridStrictAffineHighRes->setChecked(oldWholeScene2D.HybridStrictAffineHighRes != 0);
    }
    ui->cbWholeScene2DScaleHybridStrictAffineSourceEnhancement->setChecked(
        oldWholeScene2D.HybridStrictAffineSourceEnhancement != 0);
    ui->cbWholeScene2DScaleHybridStrictAffineConnectedSources->setChecked(
        oldWholeScene2D.HybridStrictAffineConnectedSources != 0);
    ui->cbWholeScene2DScaleHybridStrictAffineOpaqueAssemblies->setChecked(
        oldWholeScene2D.HybridStrictAffineOpaqueAssemblies != 0);
    ui->cbWholeScene2DScaleHybridStrictAffineTopTextBG->setChecked(
        oldWholeScene2D.HybridStrictAffineTopTextBG != 0);
    ui->cbWholeScene2DScaleHybridStrictAffineMaskedOBJMLAA->setChecked(
        oldWholeScene2D.HybridStrictAffineMaskedOBJMLAA != 0);
    SetFinalUpscale3DFilterCombo(ui->cbxWholeScene2DScaleFinalUpscale3DFilter, oldWholeScene2D.FinalUpscale3DFilter);
    ui->cbxComputeHiResCoords->setChecked(oldHiresCoordinates != 0);
    ui->cbGLMSAA->setChecked(oldGLMSAA != 0);

    if (!oldVSync)
        ui->sbVSyncInterval->setEnabled(false);
    setVsyncControlEnable(UsesGL());

    setupTabbedLayout(wideGroup);
    setEnabled();
}

void VideoSettingsDialog::configureComputeOptions(bool openGLComputeAvailable)
{
    const bool textureCompute = openGLComputeAvailable || ui->rb3DVulkan->isChecked();
    const QString help = tr("Unavailable for this renderer without OpenGL compute shaders. The preference is retained; color uses Spline36 and transparency uses Bilinear instead.");
    const auto available = [this, &help](QComboBox* combo, int index, bool supported)
    {
        if (!combo) return;
        auto* model = qobject_cast<QStandardItemModel*>(combo->model());
        if (!model || index < 0) return;
        constexpr int LabelRole = Qt::UserRole + 100;
        if (!combo->itemData(index, LabelRole).isValid())
            combo->setItemData(index, combo->itemText(index), LabelRole);
        const auto label = combo->itemData(index, LabelRole).toString();
        model->item(index)->setEnabled(supported);
        combo->setItemText(index, supported ? label : tr("%1 (unavailable here)").arg(label));
        const QString tip = supported ? QString() : combo == cutsceneScaler
            ? tr("This video scaler requires OpenGL 4.3. Your selection is saved and uses Spline36 on this device.")
            : help;
        setItemHelp(combo, index, tip);
    };
    for (auto* combo : {ui->cbx3DTextureScalingAlgorithm, ui->cbxWholeScene2DScaleAlgorithm, cutsceneScaler})
    {
        if (!combo) continue;
        for (int i = 0; i < combo->count(); ++i)
        {
            const int value = combo->itemData(i).toInt();
            const auto algorithm = combo == cutsceneScaler ? melonDS::RendererSettings::CutsceneAlgorithm(value)
                                                          : melonDS::RendererSettings::GetScaleAlgorithm(value);
            if (melonDS::RendererSettings::ScaleAlgorithmRequiresCompute(algorithm))
                available(combo, i, textureCompute);
        }
    }
    if (textureAlphaCombo)
        available(textureAlphaCombo, textureAlphaCombo->findData(
            static_cast<int>(melonDS::RendererSettings::TextureAlpha::NNEDI3)), textureCompute);
    available(affineAlphaCombo, affineAlphaCombo->findData(
        static_cast<int>(melonDS::RendererSettings::AffineAlphaReconstruction::NNEDI3)), textureCompute);
}

int VideoSettingsDialog::vulkanScale() const
{
    return std::clamp(ui->cbxGLResolution->currentIndex() + 1,
        1, ui->rb3DVulkan->isChecked() ? RendererBackend::MaxVulkanScale() : 16);
}

VideoSettingsDialog::~VideoSettingsDialog()
{
    delete ui;
}

void VideoSettingsDialog::updateWidescreenControls()
{
    const int method = widescreenMethodCombo->currentData().toInt();
    const bool renderer = method == WideMelon::Renderer;
    const bool patch = method == WideMelon::GamePatch;
    widescreenRendererControls->setVisible(renderer);
    widescreenPatchControls->setVisible(patch);
    widescreenMethodDescription->setText(renderer ?
        tr("Show more scenery while keeping menus and interface proportions. Some objects or effects may be missing.") : patch ?
        tr("An alternative for supported games. May stretch menus and effects.") :
        tr("Use the original screen shape."));
    const int choice = widescreenCombo->currentData().toInt();
    const bool custom = choice == 0;
    const auto extent = WideMelon::ResolveCustomView(widescreenAspectWidth->value(), widescreenAspectHeight->value(), widescreenFOVPercent->value());
    widescreenCustomControls->setVisible(custom);
    widescreenCustomPreview->setText(extent.Valid ?
        tr("%1 × %2 view; original 256 × 192 picture stays centered.").arg(extent.Width).arg(extent.Height) :
        tr("This combination exceeds the supported 768 × 768 view. Reduce the FOV expansion or choose a less extreme aspect ratio."));
    bool valid = !renderer || !custom || extent.Valid;
    const auto* nds = emuInstance->getNDS();
    const auto* cart = nds ? nds->GetNDSCart() : nullptr;
    const auto* profile = cart ? melonDS::WideGamePatches::FindCommunity(cart->GetHeader().GameCode,cart->GetHeader().HeaderCRC16) : nullptr;
    // Allow setting a preference before loading a game, but do not offer
    // controls that have no effect for a known unsupported game.
    QString visibilityHelp = tr("Keeps objects visible at the edges of an expanded view in supported games. "
        "These experimental fixes may affect game behavior or performance. "
        "Turning them off also disables wider Pokémon maps. If you use wider maps, save in-game first. "
        "Reset or reopen the game to apply changes.");
    if (cart)
    {
        const auto rules = melonDS::WideGamePatches::FindRendererRules(cart->GetHeader().GameCode);
        if (rules.DistantScenery)
            visibilityHelp += tr(" This cartridge supports expanded visibility and distant scenery.");
        else if (rules.PaddedBoxTest || melonDS::WideGamePatches::HasFramePatch(cart->GetVisibilityProfile()))
            visibilityHelp += tr(" A visibility fix is available for this cartridge.");
        else
            visibilityHelp += tr(" No visibility fix matches this cartridge.");
    }
    setControlHelp(widescreenGameFixes, visibilityHelp);

    const bool patchAvailable = !cart || profile;
    widescreenPatchRatio->setEnabled(patchAvailable);
    widescreenPatchCustomControls->setEnabled(!cart || (profile && profile->CustomAspect));
    const auto selected = widescreenPatchRatio->currentData().toSize();
    const int pw = selected.width() ? selected.width() : widescreenPatchWidth->value();
    const int ph = selected.height() ? selected.height() : widescreenPatchHeight->value();
    widescreenPatchCustomControls->setVisible(selected.width()==0);
    if (auto* model = qobject_cast<QStandardItemModel*>(widescreenPatchRatio->model()))
        for (int i=0;i<widescreenPatchRatio->count();++i)
        {
            const auto ratio=widescreenPatchRatio->itemData(i).toSize();
            model->item(i)->setEnabled(!profile || profile->CustomAspect ||
                (ratio.width()>0 && melonDS::WideGamePatches::SupportsAspect(*profile,ratio.width(),ratio.height())));
        }
    QString status, details;
    if (!cart)
    {
        status=tr("Load a game to check patch support.");
        details=tr("334 variants support calculated ratios; complex codes use their published 16:10 ratio.");
    }
    else if (!profile)
    {
        status=tr("No patch available for this game.");
        details=tr("No nonempty patch matches this game and header revision. The game will keep its native picture in this mode.");
    }
    else if (!melonDS::WideGamePatches::SupportsAspect(*profile,pw,ph))
    {
        status=profile->CustomAspect ? tr("Choose a ratio from 4:3 through 32:9.") :
            tr("This game supports 16:10 only. Select 16:10.");
        details=tr("Custom ratios are available only for patches with a known aspect-ratio value. Complex patches retain their published ratio.");
        if (patch) valid=false;
    }
    else
    {
        status=profile->CustomAspect ? tr("Custom aspect ratios supported.") : tr("Supports 16:10 only.");
        details=tr("Community patch %1 — experimental. %2").arg(QString::fromLatin1(profile->ID),
            profile->CustomAspect ? tr("Calculated ratios from 4:3 to 32:9 are available; those conversions need game testing.") : tr("Published 16:10 code; other ratios are unavailable."));
        if (profile->HeaderCRC==0xFFFF) details+=tr(" This entry uses a wildcard header revision.");
        const bool current=WideMelon::SelectedMethod==WideMelon::GamePatch && pw==WideMelon::PatchAspectWidth && ph==WideMelon::PatchAspectHeight;
        details+=current ? (nds->AREngine.GetWidescreenStatus()==melonDS::AREngine::WidescreenStatus::Running ?
            tr(" Patch writes observed in this session.") : nds->AREngine.GetWidescreenStatus()==melonDS::AREngine::WidescreenStatus::InvalidCode ?
            tr(" Patch execution failed; it has been disabled for this session.") : tr(" Waiting for the game's patch conditions.")) : tr(" Reset or reopen the game to apply.");
        if (current && nds->AREngine.GetWidescreenStatus()==melonDS::AREngine::WidescreenStatus::InvalidCode)
            status=tr("Patch failed. Restart the game.");
    }
    if (patch && patchAvailable && !melonDS::WideGamePatches::ValidAspect(pw,ph)) valid=false;
    widescreenPatchStatus->setText(status);
    setControlHelp(widescreenPatchRatio, tr("Choose the screen shape used by the game's widescreen patch. "
        "Some patches support calculated ratios from 4:3 to 32:9; others support only their published 16:10 ratio. "
        "These controls are unavailable when the loaded game has no matching patch. Reset or reopen the game to apply changes.") + " " + details);
    const QString patchCustomHelp = tr("Enter the width and height of the desired screen shape, for example 16 and 9. "
        "Custom ratios from 4:3 to 32:9 are available only for patches with calculated ratio support. "
        "Patches limited to 16:10 cannot use custom ratios.") + " " + details;
    setControlHelp(widescreenPatchWidth, patchCustomHelp);
    setControlHelp(widescreenPatchHeight, patchCustomHelp);
    ui->buttonBox->button(QDialogButtonBox::Ok)->setEnabled(valid);
    const bool enabled = custom ? extent.Valid && (extent.Width > 256 || extent.Height > 192) : choice != 256;
    widescreenDisplayCombo->setEnabled((renderer && enabled) || (patch && patchAvailable));
    setControlHelp(widescreenDisplayCombo, patch ?
        tr("Choose which physical displays are stretched. Community codes may also change camera or screen routing. Touch coordinates follow the whole stretched bottom picture.") :
        tr("Choose which physical displays show additional scenery. Both is useful for games that move 3D between displays; "
        "it does not duplicate the scene. Touch controls stay in the original center area. Reset or reopen the game to apply changes."));
    const bool advanced=ui->cbAdvancedVideoSettings->isChecked();
    widescreenExtendWindows->setVisible(renderer && advanced);
    widescreenExpandNarrowBorders->setVisible(renderer && advanced);
    widescreenGameFixes->setVisible(renderer && advanced);
    widescreenGameFixes->setEnabled(renderer && enabled);
    widescreenLoadWiderMaps->setVisible(renderer && advanced);
    widescreenLoadWiderMaps->setEnabled(widescreenGameFixes->isEnabled() && widescreenGameFixes->isChecked());
    widescreenExtendWindows->setEnabled(renderer && enabled);
    widescreenExpandNarrowBorders->setEnabled(renderer && enabled && widescreenExtendWindows->isChecked());
}

void VideoSettingsDialog::on_VideoSettingsDialog_accepted()
{
    const int wideChoice = widescreenCombo->currentData().toInt();
    const auto extent = WideMelon::ResolveCustomView(widescreenAspectWidth->value(), widescreenAspectHeight->value(), widescreenFOVPercent->value());
    const int method=widescreenMethodCombo->currentData().toInt();
    if (method==WideMelon::Renderer && wideChoice == 0 && !extent.Valid) return;
    const auto selected=widescreenPatchRatio->currentData().toSize();
    emuInstance->getGlobalConfig().SetInt("3D.GL.WidescreenMethod",method);
    emuInstance->getGlobalConfig().SetInt("3D.GL.WidescreenPatchAspectWidth",selected.width()?selected.width():widescreenPatchWidth->value());
    emuInstance->getGlobalConfig().SetInt("3D.GL.WidescreenPatchAspectHeight",selected.height()?selected.height():widescreenPatchHeight->value());
    emuInstance->getGlobalConfig().SetBool("3D.GL.WidescreenGameFixes",widescreenGameFixes->isChecked());
    emuInstance->getGlobalConfig().SetBool("3D.GL.WidescreenLoadWiderMaps", widescreenLoadWiderMaps->isChecked());
    emuInstance->getGlobalConfig().SetBool("3D.GL.WidescreenCustom", wideChoice == 0);
    emuInstance->getGlobalConfig().SetInt("3D.GL.WidescreenAspectWidth", widescreenAspectWidth->value());
    emuInstance->getGlobalConfig().SetInt("3D.GL.WidescreenAspectHeight", widescreenAspectHeight->value());
    emuInstance->getGlobalConfig().SetInt("3D.GL.WidescreenFOVPercent", widescreenFOVPercent->value());
    emuInstance->getGlobalConfig().SetInt("3D.GL.WidescreenWidth", wideChoice == 0 ? extent.Width : wideChoice < 0 ? 256 : wideChoice);
    emuInstance->getGlobalConfig().SetInt("3D.GL.WidescreenHeight", wideChoice == 0 ? extent.Height : wideChoice < 0 ? -wideChoice : 192);
    emuInstance->getGlobalConfig().SetInt("3D.GL.WidescreenDisplay", widescreenDisplayCombo->currentData().toInt());
    emuInstance->getGlobalConfig().SetBool("3D.GL.WidescreenExtendWindows", widescreenExtendWindows->isChecked());
    emuInstance->getGlobalConfig().SetBool("3D.GL.WidescreenExpandNarrowBorders", widescreenExpandNarrowBorders->isChecked());
    Config::Save();

    closeDlg();
}

void VideoSettingsDialog::on_VideoSettingsDialog_rejected()
{
    auto* window = static_cast<MainWindow*>(parentWidget());
    auto& windowCfg = window->getWindowConfig();
    windowCfg.SetBool("ScreenFilter", oldScreenFilter);
    windowCfg.SetBool("ScreenSharpen", oldScreenSharpen);
    windowCfg.SetInt("ScreenSharpenStrength", oldScreenSharpenStrength);
    windowCfg.SetBool("ScreenLCDGhosting", oldScreenGhosting);
    windowCfg.SetInt("ScreenLCDGhostingMode", oldScreenGhostingMode);
    window->refreshScreenPresentationSettings();
    if (!((MainWindow*)parent())->getEmuInstance())
    {
        closeDlg();
        return;
    }

    const auto previousDisplay = emuInstance->windowDisplay();

    auto& cfg = emuInstance->getGlobalConfig();
    cfg.SetInt("3D.Renderer", oldRenderer);
    cfg.SetBool("3D.Vulkan.HighResolutionCapture", oldVulkanHighResolutionCapture);
    cfg.SetBool("3D.GL.CNNHalf", oldCNNHalf);
    cfg.SetBool("3D.SSAO", oldSSAO);
    cfg.SetInt("3D.SSAOStrengthPercent", oldSSAOStrength);
    cfg.SetBool("3D.GL.CuNNyVectors", oldCuNNyVectors);
    cfg.SetBool("3D.Vulkan.GPUProfiling", oldGPUProfiling);
    cfg.SetInt("Screen.DisplayMethod", oldDisplayMethod);
    cfg.SetBool("Screen.VSync", oldVSync);
    cfg.SetInt("Screen.VSyncInterval", oldVSyncInterval);
    cfg.SetBool("3D.Soft.Threaded", oldSoftThreaded);
    cfg.SetInt("3D.GL.ScaleFactor", oldGLScale);
    cfg.SetBool("3D.GL.BetterPolygons", oldGLBetterPolygons);
    cfg.SetBool("3D.GL.ReadableTextureCache", oldReadable3DTextureCache);
    cfg.SetBool("3D.GL.TextureScalingHighPrecisionCoordinates", oldHighPrecisionTextureCoordinates);
    cfg.SetBool("3D.GL.AdvancedVideoSettings", oldAdvancedVideoSettings);
    cfg.SetInt("3D.GL.TextureAnisotropy", oldTextureFilter.Anisotropy);
    cfg.SetInt("3D.GL.AFImplementation", oldTextureFilter.Implementation);
    cfg.SetBool("3D.GL.TextureFilterBinaryAlphaHandling", oldTextureFilter.BinaryAlphaHandling);
    cfg.SetBool("3D.GL.TextureFilterMipmapPremultipliedAlphaHandling", oldTextureFilter.TopologyAwareMipHandling);
    cfg.SetBool("3D.GL.TextureFilterMipmapSubrectHandling", oldTextureFilter.MipmapSubrectHandling);
    cfg.SetBool("3D.GL.TextureFilterSmart2D", oldTextureFilter.Smart2DFiltering);
    cfg.SetBool("3D.GL.TextureFilterTranslucentGuard", oldTextureFilter.TranslucentTextureFilteringGuard);
    cfg.SetBool("3D.GL.TextureFilterSpriteUVInset", oldTextureFilter.SpriteUVInset);
    cfg.SetBool("3D.GL.TextureFilterMipmapAlphaHandling", oldTextureFilter.MipmapAlphaHandling);
    cfg.SetInt("3D.GL.TextureFilterMipDepth", oldTextureFilter.MipDepth);
    cfg.SetBool("3D.GL.TextureScaling", oldTextureScaling.Enabled);
    WriteScaleAlgorithmConfig(cfg, "3D.GL.TextureScalingAlgorithm", oldTextureScaling.Algorithm, true);
    cfg.SetBool("3D.GL.TextureScalingFrequentChangePolicy", oldTextureScaling.FrequentChangePolicy);
    cfg.SetBool("3D.GL.TextureScalingDeferred", oldTextureScaling.Deferred);
    cfg.SetBool("3D.GL.TextureScalingNativeMipFloor", oldTextureScaling.NativeMipFloor);
    cfg.SetBool("3D.GL.TextureScalingSourceMips", oldTextureScaling.SourceMips);
    cfg.SetBool("3D.GL.TextureScalingEdgeExtendUnusedMargins", oldTextureScaling.EdgeExtendUnusedMargins);
    cfg.SetBool("3D.GL.ReconstructCompatible3D", oldTextureScaling.ReconstructCompatible3D);
    cfg.SetBool("3D.GL.ReconstructCompatible3DEdgeContext", oldTextureScaling.ReconstructCompatible3DEdgeContext);
    cfg.SetBool("3D.GL.ReconstructCompatible3DFractionalAlpha", oldTextureScaling.ReconstructCompatible3DFractionalAlpha);
    cfg.SetBool("3D.GL.TextureScalingLegacyAlphaHandling", oldTextureScaling.LegacyAlphaHandling);
    cfg.SetBool("3D.GL.TextureScalingQualityAlphaHandling", oldTextureScaling.QualityAlphaHandling);
    cfg.SetInt("3D.GL.TextureScalingAlpha", oldTextureScaling.Alpha);
    cfg.SetBool("3D.GL.WholeScene2DScale", oldWholeScene2D.Enabled);
    cfg.SetBool("3D.GL.WholeScene2DScaleSourceBoundaryGuard", oldWholeScene2D.SourceBoundaryGuard);
    cfg.SetInt("3D.GL.WholeScene2DScaleMode", oldWholeScene2D.Mode);
    WriteScaleAlgorithmConfig(cfg, "3D.GL.WholeScene2DScaleAlgorithm", oldWholeScene2D.Algorithm, true);
    cfg.SetInt("3D.GL.WholeScene2DScaleFragmentationFallback", oldWholeScene2D.FragmentationFallback);
    cfg.SetBool("3D.GL.WholeScene2DScaleExactFinalFallback", oldWholeScene2D.ExactFinalFallback);
    cfg.SetBool("3D.GL.WholeScene2DScaleForegroundOverlay", oldWholeScene2D.ForegroundOverlay);
    cfg.SetBool("3D.GL.WholeScene2DScaleCaptureBacked", oldWholeScene2D.CaptureBacked);
    cfg.SetBool("3D.GL.WholeScene2DScaleDebugTint", oldWholeScene2D.DebugTint);
    cfg.SetBool("3D.GL.WholeScene2DScaleNoWrapFilterTaps", oldWholeScene2D.NoWrapFilterTaps);
    cfg.SetBool("3D.GL.WholeScene2DScaleFinalUpscaleRender3DNative", oldWholeScene2D.FinalUpscaleRender3DNative);
    cfg.SetInt("3D.GL.WholeScene2DScaleFinalUpscale3DFilter", oldWholeScene2D.FinalUpscale3DFilter);
    cfg.SetBool("3D.GL.WholeScene2DScaleFinalUpscale3DCoverageAware", oldWholeScene2D.FinalUpscale3DCoverageAware);
    cfg.SetBool("3D.GL.WholeScene2DScaleFinalUpscale3DRepresentativeSemantics", oldWholeScene2D.FinalUpscale3DRepresentativeSemantics);
    cfg.SetBool("3D.GL.WholeScene2DScaleFinalUpscale3DSplitSemantics", oldWholeScene2D.FinalUpscale3DSplitSemantics);
    cfg.SetBool("3D.GL.WholeScene2DScaleFinalUpscale3DSharpenSplitCoverage", oldWholeScene2D.FinalUpscale3DSharpenSplitCoverage);
    cfg.SetBool("3D.GL.WholeScene2DScaleLegacyFilteredCapture", oldWholeScene2D.LegacyFilteredCapture);
    cfg.SetBool("3D.GL.WholeScene2DScaleOverlayLegacyUnderlay", oldWholeScene2D.OverlayLegacyUnderlay);
    cfg.SetBool("3D.GL.WholeScene2DScaleHybridWindowEdgeAssist", oldWholeScene2D.HybridWindowEdgeAssist);
    cfg.SetBool("3D.GL.WholeScene2DScaleHybridTarget2AlphaBlendAssist", oldWholeScene2D.HybridTarget2AlphaBlendAssist);
    cfg.SetBool("3D.GL.WholeScene2DScaleHybridNativeEffectGuard", oldWholeScene2D.HybridNativeEffectGuard);
    cfg.SetBool("3D.GL.WholeScene2DScaleHybridForeground2DBase", oldWholeScene2D.HybridForeground2DBase);
    cfg.SetBool("3D.GL.WholeScene2DScaleHybridCleanLegacyCandidate", oldWholeScene2D.HybridCleanLegacyCandidate);
    cfg.SetBool("3D.GL.WholeScene2DScaleHybridStrictAffineHighRes", oldWholeScene2D.HybridStrictAffineHighRes);
    cfg.SetInt("3D.GL.HybridAffineAlpha", oldAffineAlpha);
    cfg.SetInt("3D.GL.HybridAffineSampling", oldAffineSampling);
    cfg.SetBool("3D.GL.HybridNNEDI3PremultipliedRGB", oldNNEDI3PremultipliedRGB);
    cfg.SetBool("3D.GL.WholeScene2DScaleHybridStrictAffineSourceEnhancement", oldWholeScene2D.HybridStrictAffineSourceEnhancement);
    cfg.SetInt("3D.GL.CutsceneScaler", oldCutsceneScaler);
    cfg.SetBool("3D.GL.CutsceneTextures", oldCutsceneTextures);
    cfg.SetBool("3D.GL.WholeScene2DScaleHybridStrictAffineConnectedSources", oldWholeScene2D.HybridStrictAffineConnectedSources);
    cfg.SetBool("3D.GL.WholeScene2DScaleHybridStrictAffineOpaqueAssemblies", oldWholeScene2D.HybridStrictAffineOpaqueAssemblies);
    cfg.SetBool("3D.GL.WholeScene2DScaleHybridStrictAffineTopTextBG", oldWholeScene2D.HybridStrictAffineTopTextBG);
    cfg.SetBool("3D.GL.WholeScene2DScaleHybridStrictAffineMaskedOBJMLAA", oldWholeScene2D.HybridStrictAffineMaskedOBJMLAA);
    cfg.SetBool("3D.GL.HiresCoordinates", oldHiresCoordinates);
    cfg.SetBool("3D.GL.MSAA", oldGLMSAA);

    emit updateVideoSettings(previousDisplay != emuInstance->windowDisplay());

    closeDlg();
}

void VideoSettingsDialog::setVsyncControlEnable(bool hasOGL)
{
    const bool nativeVulkan = emuInstance->usesVulkanPresentation();
    const bool supported = hasOGL || nativeVulkan;
    ui->cbVSync->setEnabled(supported);
    ui->sbVSyncInterval->setEnabled(supported && ui->cbVSync->isChecked());
    ui->label_2->setEnabled(ui->sbVSyncInterval->isEnabled());
}

void VideoSettingsDialog::applyRecommendedDefaults()
{
    const bool vulkan=ui->rb3DVulkan->isChecked();
    if (!vulkan && !computeShadersAvailable && ui->rb3DOpenGL->isEnabled() && !ui->rb3DOpenGL->isChecked())
        ui->rb3DOpenGL->click();
    auto& cfg = emuInstance->getGlobalConfig();
    {
        const QSignalBlocker blocker(cutsceneScaler);
        const QSignalBlocker textureBlocker(cutsceneTextures);
        cutsceneScaler->setCurrentIndex(cutsceneScaler->findData(melonDS::RendererSettings::CutsceneAuto));
        cfg.SetInt("3D.GL.CutsceneScaler", melonDS::RendererSettings::CutsceneAuto);
        cutsceneTextures->setChecked(false);
        cutsceneTextures->setEnabled(true);
        cfg.SetBool("3D.GL.CutsceneTextures", false);
    }
    cfg.SetInt("3D.GL.ScaleFactor", 4);
    if(!vulkan){
        cfg.SetBool("3D.GL.BetterPolygons", true);
        cfg.SetBool("3D.GL.ReadableTextureCache", false);
    }
    cfg.SetBool("3D.GL.HiresCoordinates", true);
    cfg.SetBool("3D.GL.MSAA", false);

    cfg.SetInt("3D.GL.TextureAnisotropy", 4);
    cfg.SetInt("3D.GL.AFImplementation", 0);
    cfg.SetInt("3D.GL.TextureFilterMipDepth",
               melonDS::RendererSettings::GetTextureFilterMipDepthIndex(TextureFilterMipDepth::Min32));
    cfg.SetBool("3D.GL.TextureFilterBinaryAlphaHandling", true);
    cfg.SetBool("3D.GL.TextureFilterMipmapAlphaHandling", true);
    cfg.SetBool("3D.GL.TextureFilterMipmapPremultipliedAlphaHandling", false);
    cfg.SetBool("3D.GL.TextureFilterMipmapSubrectHandling", false);

    cfg.SetBool("3D.GL.CNNHalf", false);
    cfg.SetBool("3D.SSAO", false);
    cfg.SetInt("3D.SSAOStrengthPercent", melonDS::RendererSettings::DefaultSSAOStrength);
    cfg.SetBool("3D.GL.CuNNyVectors", false);
    cfg.SetBool("3D.GL.TextureScaling", false);
    cfg.SetBool("3D.GL.TextureScalingLegacyAlphaHandling", false);
    cfg.SetBool("3D.GL.TextureScalingQualityAlphaHandling", false);
    cfg.SetInt("3D.GL.TextureScalingAlpha", 0);
    cfg.SetBool("3D.GL.TextureScalingFrequentChangePolicy", true);
    cfg.SetBool("3D.GL.TextureScalingDeferred", false);
    cfg.SetBool("3D.GL.TextureScalingNativeMipFloor", false);
    cfg.SetBool("3D.GL.TextureScalingSourceMips", false);

    const int screenAlgorithm = melonDS::RendererSettings::GetGLScaleAlgorithmIndex(GLScaleAlgorithm::Spline36);
    cfg.SetBool("3D.GL.WholeScene2DScale", true);
    WriteScaleAlgorithmConfig(cfg, "3D.GL.WholeScene2DScaleAlgorithm", screenAlgorithm, true);
    cfg.SetInt("3D.GL.WholeScene2DScaleMode", int(WholeScene2DScaleMode::ConservativeHybridUpscale));
    if (vulkan)
    {
        cfg.SetBool("3D.Vulkan.HighResolutionCapture", true);
        cfg.SetBool("3D.Vulkan.GPUProfiling", false);
    }
    cfg.SetBool("3D.GL.WholeScene2DScaleSourceBoundaryGuard", false);
    cfg.SetInt("3D.GL.WholeScene2DScaleFragmentationFallback",
               melonDS::RendererSettings::GetWholeScene2DFragmentationFallbackIndex(
                   WholeScene2DFragmentationFallback::Off));
    cfg.SetBool("3D.GL.WholeScene2DScaleExactFinalFallback", false);
    cfg.SetBool("3D.GL.WholeScene2DScaleForegroundOverlay", false);
    cfg.SetBool("3D.GL.WholeScene2DScaleCaptureBacked", true);
    cfg.SetBool("3D.GL.WholeScene2DScaleDebugTint", false);
    cfg.SetBool("3D.GL.WholeScene2DScaleNoWrapFilterTaps", true);
    cfg.SetBool("3D.GL.WholeScene2DScaleFinalUpscaleRender3DNative", false);
    cfg.SetInt("3D.GL.WholeScene2DScaleFinalUpscale3DFilter",
               melonDS::RendererSettings::GetFinalUpscale3DDownsampleFilterIndex(
                   FinalUpscale3DDownsampleFilter::Area));
    cfg.SetBool("3D.GL.WholeScene2DScaleFinalUpscale3DCoverageAware", true);
    cfg.SetBool("3D.GL.WholeScene2DScaleFinalUpscale3DRepresentativeSemantics", false);
    cfg.SetBool("3D.GL.WholeScene2DScaleFinalUpscale3DSplitSemantics", true);
    cfg.SetBool("3D.GL.WholeScene2DScaleFinalUpscale3DSharpenSplitCoverage", false);
    cfg.SetBool("3D.GL.WholeScene2DScaleLegacyFilteredCapture", false);
    cfg.SetBool("3D.GL.WholeScene2DScaleOverlayLegacyUnderlay", false);
    cfg.SetBool("3D.GL.WholeScene2DScaleHybridWindowEdgeAssist", true);
    cfg.SetBool("3D.GL.WholeScene2DScaleHybridTarget2AlphaBlendAssist", true);
    cfg.SetBool("3D.GL.WholeScene2DScaleHybridNativeEffectGuard", false);
    cfg.SetBool("3D.GL.WholeScene2DScaleHybridForeground2DBase", true);
    cfg.SetBool("3D.GL.WholeScene2DScaleHybridCleanLegacyCandidate", true);
    cfg.SetBool("3D.GL.WholeScene2DScaleHybridStrictAffineHighRes", true);
    cfg.SetBool("3D.GL.WholeScene2DScaleHybridStrictAffineSourceEnhancement", true);
    cfg.SetBool("3D.GL.WholeScene2DScaleHybridStrictAffineConnectedSources", true);
    cfg.SetBool("3D.GL.WholeScene2DScaleHybridStrictAffineOpaqueAssemblies", true);
    cfg.SetBool("3D.GL.WholeScene2DScaleHybridStrictAffineTopTextBG", true);
    cfg.SetBool("3D.GL.WholeScene2DScaleHybridStrictAffineMaskedOBJMLAA", false);
    cfg.SetInt("3D.GL.HybridAffineAlpha", 5);
    cfg.SetInt("3D.GL.HybridAffineSampling", 0);
    cfg.SetBool("3D.GL.HybridNNEDI3PremultipliedRGB", false);
    nnedi3PremultipliedRGB->setChecked(false);

    auto setChecked = [](auto* widget, bool checked)
    {
        QSignalBlocker blocker(widget);
        widget->setChecked(checked);
    };
    auto setComboIndex = [](QComboBox* combo, int index)
    {
        QSignalBlocker blocker(combo);
        combo->setCurrentIndex(index);
    };

    setComboIndex(affineAlphaCombo, affineAlphaCombo->findData(5));
    setComboIndex(affineSamplingCombo, affineSamplingCombo->findData(0));
    setComboIndex(ui->cbxGLResolution, 3);
    setChecked(ui->cbCNNHalf,false);
    setChecked(ssao, false);
    ssaoStrength->setValue(melonDS::RendererSettings::DefaultSSAOStrength);
    setChecked(ui->cbCuNNyVectors,false);
    ui->cbCuNNyVectors->setEnabled(false);
    setChecked(ui->cbGLMSAA,false);
    setChecked(ui->cbxComputeHiResCoords,true);
    if(!vulkan){
        setChecked(ui->cbBetterPolygons,true);
        setChecked(ui->cbReadable3DTextureCache,false);
    }else{
        setChecked(ui->cbVulkanHighResolutionCapture,true);
        setChecked(ui->cbGPUProfiling,false);
    }

    {
        QSignalBlocker blocker(ui->cbx3DTextureAnisotropy);
        SetAnisotropyCombo(ui->cbx3DTextureAnisotropy, 4);
        QSignalBlocker implementationBlocker(ui->cbxAFImplementation);
        ui->cbxAFImplementation->setCurrentIndex(0);
    }
    {
        QSignalBlocker blocker(ui->cbx3DTextureFilterMipDepth);
        SetTextureFilterMipDepthCombo(
            ui->cbx3DTextureFilterMipDepth,
            melonDS::RendererSettings::GetTextureFilterMipDepthIndex(TextureFilterMipDepth::Min32));
    }
    setChecked(ui->cb3DTextureFilterBinaryAlphaHandling, true);
    setChecked(ui->cb3DTextureFilterMipmapAlphaHandling, true);
    setChecked(ui->cb3DTextureFilterMipmapTopologyHandling, false);
    setChecked(ui->cb3DTextureFilterMipmapSubrectHandling, false);

    applyTexture2DAtlasProtection(false);
    setChecked(ui->cb3DTextureScaling, false);
    setChecked(ui->cb3DTextureScalingLegacyAlphaHandling, false);
    setTextureAlpha(0);
    setChecked(ui->cb3DTextureScalingFrequentChangePolicy, true);
    setChecked(ui->cb3DTextureScalingDeferred, false);
    setChecked(ui->cb3DTextureScalingNativeMipFloor, false);
    setChecked(ui->cb3DTextureScalingSourceMips, false);

    setChecked(ui->cbWholeScene2DScale, true);
    {
        QSignalBlocker blocker(ui->cbxWholeScene2DScaleAlgorithm);
        SetScaleAlgorithmCombo(ui->cbxWholeScene2DScaleAlgorithm, screenAlgorithm);
    }
    setChecked(ui->cbWholeScene2DScaleSourceBoundaryGuard, false);
    {
        QSignalBlocker blocker(ui->cbxWholeScene2DScaleMode);
        SetWholeScene2DScaleModeCombo(
            ui->cbxWholeScene2DScaleMode,
            melonDS::RendererSettings::GetWholeScene2DScaleModeIndex(
                WholeScene2DScaleMode::ConservativeHybridUpscale));
    }
    {
        QSignalBlocker blocker(ui->cbxWholeScene2DScaleFragmentationFallback);
        SetWholeScene2DFragmentationFallbackCombo(
            ui->cbxWholeScene2DScaleFragmentationFallback,
            melonDS::RendererSettings::GetWholeScene2DFragmentationFallbackIndex(
                WholeScene2DFragmentationFallback::Off));
    }
    setChecked(ui->cbWholeScene2DScaleExactFinalFallback, false);
    setChecked(ui->cbWholeScene2DScaleForegroundOverlay, false);
    setChecked(ui->cbWholeScene2DScaleCaptureBacked, true);
    setChecked(ui->cbWholeScene2DScaleDebugTint, false);
    setChecked(ui->cbWholeScene2DScaleNoWrapFilterTaps, true);
    setChecked(ui->cbWholeScene2DScaleFinalUpscaleRender3DNative, false);
    {
        QSignalBlocker blocker(ui->cbxWholeScene2DScaleFinalUpscale3DFilter);
        SetFinalUpscale3DFilterCombo(
            ui->cbxWholeScene2DScaleFinalUpscale3DFilter,
            melonDS::RendererSettings::GetFinalUpscale3DDownsampleFilterIndex(
                FinalUpscale3DDownsampleFilter::Area));
    }
    setChecked(ui->cbWholeScene2DScaleFinalUpscale3DCoverageAware, true);
    setChecked(ui->cbWholeScene2DScaleFinalUpscale3DRepresentativeSemantics, false);
    setChecked(ui->cbWholeScene2DScaleFinalUpscale3DSplitSemantics, true);
    setChecked(ui->cbWholeScene2DScaleFinalUpscale3DSharpenSplitCoverage, false);
    setChecked(ui->cbWholeScene2DScaleLegacyFilteredCapture, false);
    setChecked(ui->cbWholeScene2DScaleOverlayLegacyUnderlay, false);
    setChecked(ui->cbWholeScene2DScaleHybridWindowEdgeAssist, true);
    setChecked(ui->cbWholeScene2DScaleHybridTarget2AlphaBlendAssist, true);
    setChecked(ui->cbWholeScene2DScaleHybridNativeEffectGuard, false);
    setChecked(ui->cbWholeScene2DScaleHybridForeground2DBase, true);
    setChecked(ui->cbWholeScene2DScaleHybridCleanLegacyCandidate, true);
    setChecked(ui->cbWholeScene2DScaleHybridStrictAffineHighRes, true);
    setChecked(ui->cbWholeScene2DScaleHybridStrictAffineSourceEnhancement, true);
    setChecked(ui->cbWholeScene2DScaleHybridStrictAffineConnectedSources, true);
    setChecked(ui->cbWholeScene2DScaleHybridStrictAffineOpaqueAssemblies, true);
    setChecked(ui->cbWholeScene2DScaleHybridStrictAffineTopTextBG, true);
    setChecked(ui->cbWholeScene2DScaleHybridStrictAffineMaskedOBJMLAA, false);

    // Widescreen options are saved on OK. Let the signal update the dependent
    // narrow-border control, without changing its selected value.
    widescreenExtendWindows->setChecked(true);

    auto* window = static_cast<MainWindow*>(parentWidget());
    window->getWindowConfig().SetBool("ScreenFilter", true);
    window->refreshScreenPresentationSettings();

    setVsyncControlEnable(UsesGL());
    setEnabled();
    emit updateVideoSettings(false);
}

void VideoSettingsDialog::onChange3DRenderer(int renderer)
{
    if (RendererBackend::RequiresOpenGLView(renderer, WideMelon::CurrentConfiguration()) && !RendererBackend::RequiresOpenGL(renderer)) return;
    const auto previousDisplay = emuInstance->windowDisplay();

    auto& cfg = emuInstance->getGlobalConfig();
    cfg.SetInt("3D.Renderer", renderer);

    setEnabled();

    emit updateVideoSettings(previousDisplay != emuInstance->windowDisplay());
}

void VideoSettingsDialog::on_cbxDisplayMethod_currentIndexChanged(int index)
{
    const auto previousDisplay = emuInstance->windowDisplay();
    emuInstance->getGlobalConfig().SetInt("Screen.DisplayMethod", index);
    setEnabled();
    emit updateVideoSettings(previousDisplay != emuInstance->windowDisplay());
}

void VideoSettingsDialog::on_cbVSync_stateChanged(int state)
{
    bool vsync = (state != 0);

    auto& cfg = emuInstance->getGlobalConfig();
    cfg.SetBool("Screen.VSync", vsync);
    setVsyncControlEnable(UsesGL());

    emit updateVideoSettings(false);
}

void VideoSettingsDialog::on_sbVSyncInterval_valueChanged(int val)
{
    auto& cfg = emuInstance->getGlobalConfig();
    cfg.SetInt("Screen.VSyncInterval", val);

    emit updateVideoSettings(false);
}

void VideoSettingsDialog::on_cbSoftwareThreaded_stateChanged(int state)
{
    auto& cfg = emuInstance->getGlobalConfig();
    cfg.SetBool("3D.Soft.Threaded", (state != 0));

    emit updateVideoSettings(false);
}

void VideoSettingsDialog::on_cbxGLResolution_currentIndexChanged(int idx)
{
    // prevent a spurious change
    if (ui->cbxGLResolution->count() < 16) return;

    auto& cfg = emuInstance->getGlobalConfig();
    cfg.SetInt("3D.GL.ScaleFactor", idx+1);

    setVsyncControlEnable(UsesGL());
    setEnabled();

    emit updateVideoSettings(false);
}

void VideoSettingsDialog::on_cbBetterPolygons_stateChanged(int state)
{
    auto& cfg = emuInstance->getGlobalConfig();
    cfg.SetBool("3D.GL.BetterPolygons", (state != 0));

    emit updateVideoSettings(false);
}

void VideoSettingsDialog::on_cbReadable3DTextureCache_stateChanged(int state)
{
    auto& cfg = emuInstance->getGlobalConfig();
    cfg.SetBool("3D.GL.ReadableTextureCache", (state != 0));

    emit updateVideoSettings(false);
}

void VideoSettingsDialog::on_cbxAFImplementation_currentIndexChanged(int idx)
{
    emuInstance->getGlobalConfig().SetInt("3D.GL.AFImplementation", idx);
    emit updateVideoSettings(false);
}

void VideoSettingsDialog::on_cbx3DTextureAnisotropy_currentIndexChanged(int idx)
{
    Q_UNUSED(idx);
    auto& cfg = emuInstance->getGlobalConfig();
    cfg.SetInt("3D.GL.TextureAnisotropy", ReadAnisotropyCombo(ui->cbx3DTextureAnisotropy));
    setEnabled();

    emit updateVideoSettings(false);
}

void VideoSettingsDialog::on_cb3DTextureFilterMipmapAlphaHandling_stateChanged(int state)
{
    auto& cfg = emuInstance->getGlobalConfig();
    cfg.SetBool("3D.GL.TextureFilterMipmapAlphaHandling", (state != 0));
    setEnabled();

    emit updateVideoSettings(false);
}

void VideoSettingsDialog::on_cb3DTextureFilterMipmapTopologyHandling_stateChanged(int state)
{
    auto& cfg = emuInstance->getGlobalConfig();
    cfg.SetBool("3D.GL.TextureFilterMipmapPremultipliedAlphaHandling", (state != 0));

    emit updateVideoSettings(false);
}

void VideoSettingsDialog::on_cb3DTextureFilterMipmapSubrectHandling_stateChanged(int state)
{
    auto& cfg = emuInstance->getGlobalConfig();
    cfg.SetBool("3D.GL.TextureFilterMipmapSubrectHandling", (state != 0));

    emit updateVideoSettings(false);
}

void VideoSettingsDialog::on_cb3DTexture2DAtlasProtection_stateChanged(int state)
{
    applyTexture2DAtlasProtection(state != 0);
    setEnabled();

    emit updateVideoSettings(false);
}

void VideoSettingsDialog::on_cb3DTextureFilterSmart2D_stateChanged(int state)
{
    auto& cfg = emuInstance->getGlobalConfig();
    cfg.SetBool("3D.GL.TextureFilterSmart2D", (state != 0));
    syncTexture2DAtlasProtectionCheckbox();

    emit updateVideoSettings(false);
}

void VideoSettingsDialog::on_cb3DTextureFilterTranslucentGuard_stateChanged(int state)
{
    auto& cfg = emuInstance->getGlobalConfig();
    cfg.SetBool("3D.GL.TextureFilterTranslucentGuard", (state != 0));
    syncTexture2DAtlasProtectionCheckbox();

    emit updateVideoSettings(false);
}

void VideoSettingsDialog::on_cb3DTextureFilterSpriteUVInset_stateChanged(int state)
{
    auto& cfg = emuInstance->getGlobalConfig();
    cfg.SetBool("3D.GL.TextureFilterSpriteUVInset", (state != 0));
    syncTexture2DAtlasProtectionCheckbox();

    emit updateVideoSettings(false);
}

void VideoSettingsDialog::on_cb3DTextureFilterBinaryAlphaHandling_stateChanged(int state)
{
    auto& cfg = emuInstance->getGlobalConfig();
    cfg.SetBool("3D.GL.TextureFilterBinaryAlphaHandling", (state != 0));

    emit updateVideoSettings(false);
}

void VideoSettingsDialog::on_cbx3DTextureFilterMipDepth_currentIndexChanged(int idx)
{
    Q_UNUSED(idx);
    auto& cfg = emuInstance->getGlobalConfig();
    cfg.SetInt("3D.GL.TextureFilterMipDepth", ReadTextureFilterMipDepthCombo(ui->cbx3DTextureFilterMipDepth));

    emit updateVideoSettings(false);
}

void VideoSettingsDialog::on_cb3DTextureScaling_stateChanged(int state)
{
    auto& cfg = emuInstance->getGlobalConfig();
    cfg.SetBool("3D.GL.TextureScaling", (state != 0));
    setEnabled();

    emit updateVideoSettings(false);
}

void VideoSettingsDialog::on_cb3DHighPrecisionTextureCoordinates_stateChanged(int state)
{
    auto& cfg = emuInstance->getGlobalConfig();
    cfg.SetBool("3D.GL.TextureScalingHighPrecisionCoordinates", (state != 0));

    emit updateVideoSettings(false);
}

void VideoSettingsDialog::on_cbx3DTextureScalingAlgorithm_currentIndexChanged(int idx)
{
    Q_UNUSED(idx);
    auto& cfg = emuInstance->getGlobalConfig();
    WriteScaleAlgorithmConfig(cfg, "3D.GL.TextureScalingAlgorithm",
                              ReadScaleAlgorithmCombo(ui->cbx3DTextureScalingAlgorithm), true);
    setEnabled();

    emit updateVideoSettings(false);
}

void VideoSettingsDialog::on_cb3DTextureScalingLegacyAlphaHandling_stateChanged(int state)
{
    auto& cfg = emuInstance->getGlobalConfig();
    cfg.SetBool("3D.GL.TextureScalingLegacyAlphaHandling", (state != 0));
    setEnabled();

    emit updateVideoSettings(false);
}

void VideoSettingsDialog::setTextureAlpha(int value)
{
    value = static_cast<int>(melonDS::RendererSettings::GetTextureAlpha(value));
    auto& cfg = emuInstance->getGlobalConfig();
    cfg.SetInt("3D.GL.TextureScalingAlpha", value);
    QSignalBlocker checkBlock(ui->cb3DTextureScalingAlphaXBRZ);
    ui->cb3DTextureScalingAlphaXBRZ->setChecked(value == 3);
    if (textureAlphaCombo)
    {
        QSignalBlocker comboBlock(textureAlphaCombo);
        textureAlphaCombo->setCurrentIndex(textureAlphaCombo->findData(value));
    }
    setEnabled();
    emit updateVideoSettings(false);
}

void VideoSettingsDialog::on_cb3DTextureScalingAlphaXBRZ_stateChanged(int state)
{
    setTextureAlpha(state != 0 ? 3 : 0);
}

void VideoSettingsDialog::on_cb3DTextureScalingDeferred_stateChanged(int state)
{
    auto& cfg = emuInstance->getGlobalConfig();
    cfg.SetBool("3D.GL.TextureScalingDeferred", (state != 0));

    emit updateVideoSettings(false);
}

void VideoSettingsDialog::on_cb3DTextureScalingNativeMipFloor_stateChanged(int state)
{
    auto& cfg = emuInstance->getGlobalConfig();
    cfg.SetBool("3D.GL.TextureScalingNativeMipFloor", (state != 0));

    emit updateVideoSettings(false);
}

void VideoSettingsDialog::on_cb3DTextureScalingSourceMips_stateChanged(int state)
{
    auto& cfg = emuInstance->getGlobalConfig();
    cfg.SetBool("3D.GL.TextureScalingSourceMips", (state != 0));
    setEnabled();

    emit updateVideoSettings(false);
}

void VideoSettingsDialog::on_cb3DTextureScalingEdgeExtendUnusedMargins_stateChanged(int state)
{
    auto& cfg = emuInstance->getGlobalConfig();
    cfg.SetBool("3D.GL.TextureScalingEdgeExtendUnusedMargins", (state != 0));
    syncTexture2DAtlasProtectionCheckbox();

    emit updateVideoSettings(false);
}

void VideoSettingsDialog::on_cbReconstructCompatible3D_stateChanged(int state)
{
    emuInstance->getGlobalConfig().SetBool("3D.GL.ReconstructCompatible3D", state != 0);
    syncTexture2DAtlasProtectionCheckbox();
    setEnabled();
    emit updateVideoSettings(false);
}

void VideoSettingsDialog::on_cbReconstructCompatible3DEdgeContext_stateChanged(int state)
{
    emuInstance->getGlobalConfig().SetBool("3D.GL.ReconstructCompatible3DEdgeContext", state != 0);
    syncTexture2DAtlasProtectionCheckbox();
    emit updateVideoSettings(false);
}

void VideoSettingsDialog::on_cbReconstructCompatible3DFractionalAlpha_stateChanged(int state)
{
    emuInstance->getGlobalConfig().SetBool("3D.GL.ReconstructCompatible3DFractionalAlpha", state != 0);
    syncTexture2DAtlasProtectionCheckbox();
    emit updateVideoSettings(false);
}

void VideoSettingsDialog::on_cb3DTextureScalingFrequentChangePolicy_stateChanged(int state)
{
    auto& cfg = emuInstance->getGlobalConfig();
    cfg.SetBool("3D.GL.TextureScalingFrequentChangePolicy", (state != 0));

    emit updateVideoSettings(false);
}

void VideoSettingsDialog::on_cbWholeScene2DScale_stateChanged(int state)
{
    if (!settingsTabs) return; // Initial population is not a backend edit.
    auto& cfg = emuInstance->getGlobalConfig();
    cfg.SetBool("3D.GL.WholeScene2DScale", state != 0);
    setEnabled();

    emit updateVideoSettings(false);
}

void VideoSettingsDialog::on_cbWholeScene2DScaleSourceBoundaryGuard_stateChanged(int state)
{
    auto& cfg = emuInstance->getGlobalConfig();
    cfg.SetBool("3D.GL.WholeScene2DScaleSourceBoundaryGuard", (state != 0));

    emit updateVideoSettings(false);
}

void VideoSettingsDialog::on_cbxWholeScene2DScaleMode_currentIndexChanged(int idx)
{
    if (!settingsTabs) return;
    Q_UNUSED(idx);
    auto& cfg = emuInstance->getGlobalConfig();
    const int mode = ReadWholeScene2DScaleModeCombo(ui->cbxWholeScene2DScaleMode);
    if (ui->rb3DVulkan->isChecked() && mode != int(WholeScene2DScaleMode::FinalNativeUpscale) &&
        !melonDS::RendererSettings::SupportsVulkanHybrid(vulkanScale()))
    {
        setEnabled();
        return;
    }
    cfg.SetInt("3D.GL.WholeScene2DScaleMode", mode);
    setEnabled();

    emit updateVideoSettings(false);
}

void VideoSettingsDialog::on_cbxWholeScene2DScaleAlgorithm_currentIndexChanged(int idx)
{
    if (!settingsTabs) return;
    Q_UNUSED(idx);
    auto& cfg = emuInstance->getGlobalConfig();
    WriteScaleAlgorithmConfig(cfg, "3D.GL.WholeScene2DScaleAlgorithm",
                              ReadScaleAlgorithmCombo(ui->cbxWholeScene2DScaleAlgorithm), true);
    setEnabled();

    emit updateVideoSettings(false);
}

void VideoSettingsDialog::on_cbxWholeScene2DScaleFragmentationFallback_currentIndexChanged(int idx)
{
    Q_UNUSED(idx);
    auto& cfg = emuInstance->getGlobalConfig();
    cfg.SetInt("3D.GL.WholeScene2DScaleFragmentationFallback",
               ReadWholeScene2DFragmentationFallbackCombo(ui->cbxWholeScene2DScaleFragmentationFallback));

    emit updateVideoSettings(false);
}

void VideoSettingsDialog::on_cbWholeScene2DScaleExactFinalFallback_stateChanged(int state)
{
    auto& cfg = emuInstance->getGlobalConfig();
    cfg.SetBool("3D.GL.WholeScene2DScaleExactFinalFallback", (state != 0));

    emit updateVideoSettings(false);
}

void VideoSettingsDialog::on_cbWholeScene2DScaleForegroundOverlay_stateChanged(int state)
{
    auto& cfg = emuInstance->getGlobalConfig();
    cfg.SetBool("3D.GL.WholeScene2DScaleForegroundOverlay", (state != 0));

    emit updateVideoSettings(false);
}

void VideoSettingsDialog::on_cbWholeScene2DScaleCaptureBacked_stateChanged(int state)
{
    auto& cfg = emuInstance->getGlobalConfig();
    cfg.SetBool("3D.GL.WholeScene2DScaleCaptureBacked", (state != 0));
    if (settingsTabs) setEnabled();

    emit updateVideoSettings(false);
}

void VideoSettingsDialog::on_cbWholeScene2DScaleDebugTint_stateChanged(int state)
{
    auto& cfg = emuInstance->getGlobalConfig();
    cfg.SetBool("3D.GL.WholeScene2DScaleDebugTint", (state != 0));

    emit updateVideoSettings(false);
}

void VideoSettingsDialog::on_cbWholeScene2DScaleNoWrapFilterTaps_stateChanged(int state)
{
    auto& cfg = emuInstance->getGlobalConfig();
    cfg.SetBool("3D.GL.WholeScene2DScaleNoWrapFilterTaps", (state != 0));

    emit updateVideoSettings(false);
}

void VideoSettingsDialog::on_cbWholeScene2DScaleFinalUpscaleRender3DNative_stateChanged(int state)
{
    auto& cfg = emuInstance->getGlobalConfig();
    cfg.SetBool("3D.GL.WholeScene2DScaleFinalUpscaleRender3DNative", (state != 0));
    setEnabled();

    emit updateVideoSettings(false);
}

void VideoSettingsDialog::on_cbWholeScene2DScaleFinalUpscale3DCoverageAware_stateChanged(int state)
{
    auto& cfg = emuInstance->getGlobalConfig();
    cfg.SetBool("3D.GL.WholeScene2DScaleFinalUpscale3DCoverageAware", (state != 0));

    setEnabled();
    emit updateVideoSettings(false);
}

void VideoSettingsDialog::on_cbWholeScene2DScaleFinalUpscale3DRepresentativeSemantics_stateChanged(int state)
{
    auto& cfg = emuInstance->getGlobalConfig();
    cfg.SetBool("3D.GL.WholeScene2DScaleFinalUpscale3DRepresentativeSemantics", (state != 0));

    setEnabled();
    emit updateVideoSettings(false);
}

void VideoSettingsDialog::on_cbWholeScene2DScaleFinalUpscale3DSplitSemantics_stateChanged(int state)
{
    auto& cfg = emuInstance->getGlobalConfig();
    cfg.SetBool("3D.GL.WholeScene2DScaleFinalUpscale3DSplitSemantics", (state != 0));

    setEnabled();
    emit updateVideoSettings(false);
}

void VideoSettingsDialog::on_cbWholeScene2DScaleFinalUpscale3DSharpenSplitCoverage_stateChanged(int state)
{
    auto& cfg = emuInstance->getGlobalConfig();
    cfg.SetBool("3D.GL.WholeScene2DScaleFinalUpscale3DSharpenSplitCoverage", (state != 0));

    setEnabled();
    emit updateVideoSettings(false);
}

void VideoSettingsDialog::on_cbWholeScene2DScaleLegacyFilteredCapture_stateChanged(int state)
{
    auto& cfg = emuInstance->getGlobalConfig();
    cfg.SetBool("3D.GL.WholeScene2DScaleLegacyFilteredCapture", (state != 0));

    setEnabled();
    emit updateVideoSettings(false);
}

void VideoSettingsDialog::on_cbWholeScene2DScaleOverlayLegacyUnderlay_stateChanged(int state)
{
    auto& cfg = emuInstance->getGlobalConfig();
    cfg.SetBool("3D.GL.WholeScene2DScaleOverlayLegacyUnderlay", (state != 0));

    setEnabled();
    emit updateVideoSettings(false);
}

void VideoSettingsDialog::on_cbWholeScene2DScaleHybridWindowEdgeAssist_stateChanged(int state)
{
    auto& cfg = emuInstance->getGlobalConfig();
    cfg.SetBool("3D.GL.WholeScene2DScaleHybridWindowEdgeAssist", (state != 0));

    emit updateVideoSettings(false);
}

void VideoSettingsDialog::on_cbWholeScene2DScaleHybridTarget2AlphaBlendAssist_stateChanged(int state)
{
    auto& cfg = emuInstance->getGlobalConfig();
    cfg.SetBool("3D.GL.WholeScene2DScaleHybridTarget2AlphaBlendAssist", (state != 0));

    emit updateVideoSettings(false);
}

void VideoSettingsDialog::on_cbWholeScene2DScaleHybridNativeEffectGuard_stateChanged(int state)
{
    auto& cfg = emuInstance->getGlobalConfig();
    cfg.SetBool("3D.GL.WholeScene2DScaleHybridNativeEffectGuard", (state != 0));

    emit updateVideoSettings(false);
}

void VideoSettingsDialog::on_cbWholeScene2DScaleHybridForeground2DBase_stateChanged(int state)
{
    auto& cfg = emuInstance->getGlobalConfig();
    cfg.SetBool("3D.GL.WholeScene2DScaleHybridForeground2DBase", (state != 0));

    emit updateVideoSettings(false);
}

void VideoSettingsDialog::on_cbWholeScene2DScaleHybridCleanLegacyCandidate_stateChanged(int state)
{
    auto& cfg = emuInstance->getGlobalConfig();
    cfg.SetBool("3D.GL.WholeScene2DScaleHybridCleanLegacyCandidate", (state != 0));

    emit updateVideoSettings(false);
}

void VideoSettingsDialog::on_cbWholeScene2DScaleHybridStrictAffineHighRes_stateChanged(int state)
{
    auto& cfg = emuInstance->getGlobalConfig();
    cfg.SetBool("3D.GL.WholeScene2DScaleHybridStrictAffineHighRes", (state != 0));
    if (state != 0)
    {
        cfg.SetBool("3D.GL.WholeScene2DScaleHybridStrictAffineSourceEnhancement", true);
        QSignalBlocker blocker(ui->cbWholeScene2DScaleHybridStrictAffineSourceEnhancement);
        ui->cbWholeScene2DScaleHybridStrictAffineSourceEnhancement->setChecked(true);
    }

    setEnabled();
    emit updateVideoSettings(false);
}

void VideoSettingsDialog::on_cbWholeScene2DScaleHybridStrictAffineSourceEnhancement_stateChanged(int state)
{
    auto& cfg = emuInstance->getGlobalConfig();
    cfg.SetBool("3D.GL.WholeScene2DScaleHybridStrictAffineSourceEnhancement", (state != 0));

    setEnabled();
    emit updateVideoSettings(false);
}

void VideoSettingsDialog::on_cbWholeScene2DScaleHybridStrictAffineConnectedSources_stateChanged(int state)
{
    auto& cfg = emuInstance->getGlobalConfig();
    cfg.SetBool("3D.GL.WholeScene2DScaleHybridStrictAffineConnectedSources", state != 0);
    emit updateVideoSettings(false);
}

void VideoSettingsDialog::on_cbWholeScene2DScaleHybridStrictAffineOpaqueAssemblies_stateChanged(int state)
{
    auto& cfg = emuInstance->getGlobalConfig();
    cfg.SetBool("3D.GL.WholeScene2DScaleHybridStrictAffineOpaqueAssemblies", state != 0);
    emit updateVideoSettings(false);
}

void VideoSettingsDialog::on_cbWholeScene2DScaleHybridStrictAffineTopTextBG_stateChanged(int state)
{
    auto& cfg = emuInstance->getGlobalConfig();
    cfg.SetBool("3D.GL.WholeScene2DScaleHybridStrictAffineTopTextBG", (state != 0));

    setEnabled();
    emit updateVideoSettings(false);
}

void VideoSettingsDialog::on_cbWholeScene2DScaleHybridStrictAffineMaskedOBJMLAA_stateChanged(int state)
{
    auto& cfg = emuInstance->getGlobalConfig();
    cfg.SetBool("3D.GL.WholeScene2DScaleHybridStrictAffineMaskedOBJMLAA", (state != 0));

    emit updateVideoSettings(false);
}

void VideoSettingsDialog::on_cbxWholeScene2DScaleFinalUpscale3DFilter_currentIndexChanged(int idx)
{
    Q_UNUSED(idx);
    auto& cfg = emuInstance->getGlobalConfig();
    cfg.SetInt("3D.GL.WholeScene2DScaleFinalUpscale3DFilter",
               ReadFinalUpscale3DFilterCombo(ui->cbxWholeScene2DScaleFinalUpscale3DFilter));

    emit updateVideoSettings(false);
}

void VideoSettingsDialog::on_cbxComputeHiResCoords_stateChanged(int state)
{
    auto& cfg = emuInstance->getGlobalConfig();
    cfg.SetBool("3D.GL.HiresCoordinates", (state != 0));

    emit updateVideoSettings(false);
}

void VideoSettingsDialog::on_cbGLMSAA_stateChanged(int state)
{
    auto& cfg = emuInstance->getGlobalConfig();
    cfg.SetBool("3D.GL.MSAA", (state != 0));

    emit updateVideoSettings(false);
}

void VideoSettingsDialog::on_cbAdvancedVideoSettings_stateChanged(int state)
{
    auto& cfg = emuInstance->getGlobalConfig();
    cfg.SetBool("3D.GL.AdvancedVideoSettings", state != 0);

    setEnabled();
    emit updateVideoSettings(false);
}
