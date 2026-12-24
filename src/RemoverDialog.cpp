#include "RemoverDialog.h"
#include <QVBoxLayout>
#include <QHBoxLayout>
#include <QApplication>
#include <cmath>

RemoverDialog::RemoverDialog(int imageWidth, int imageHeight, BackgroundRemover* remover, QWidget* parent)
    : GlassModalDialog("BiRefNet-V2 G4 AI Remover Studio", parent)
    , m_imgWidth(imageWidth)
    , m_imgHeight(imageHeight)
    , m_remover(remover)
{
    setMinimumWidth(580);
    setupUI();
    onPresetChanged(0);
    updateModelStatus();
}

void RemoverDialog::setupUI() {
    const GlassTheme& th = ThemeManager::instance().current();
    QVBoxLayout* root = contentLayout();

    // Hero Glass Card
    GlassPanel* heroCard = new GlassPanel();
    heroCard->setCornerRadius(20.0);
    heroCard->setAccentGlow(true);
    QVBoxLayout* heroLay = new QVBoxLayout(heroCard);
    heroLay->setContentsMargins(18, 16, 18, 16);
    heroLay->setSpacing(6);

    QHBoxLayout* hdrRow = new QHBoxLayout();
    QLabel* titleLbl = new QLabel("BiRefNet-V2 G4 AI Matting");
    titleLbl->setStyleSheet("color: #ffffff; font-size: 17px; font-weight: 700; background: transparent;");

    QLabel* badgeLbl = new QLabel("V2 · A100 E12 · U3 Auto-Best");
    badgeLbl->setStyleSheet(QString(
        "color: %1; font-size: 11px; font-weight: 700; "
        "background-color: rgba(%2,%3,%4,%5); border: 1px solid rgba(%6,%7,%8,%9); "
        "border-radius: 10px; padding: 3px 10px;"
    ).arg(th.badgeText.name())
     .arg(th.badgeBg.red()).arg(th.badgeBg.green()).arg(th.badgeBg.blue()).arg(th.badgeBg.alpha())
     .arg(th.badgeBorder.red()).arg(th.badgeBorder.green()).arg(th.badgeBorder.blue()).arg(th.badgeBorder.alpha()));
    hdrRow->addWidget(titleLbl);
    hdrRow->addStretch();
    hdrRow->addWidget(badgeLbl);
    heroLay->addLayout(hdrRow);

    QLabel* subLbl = new QLabel(QString("Input Canvas: %1 × %2 px  ·  Universal U3 Confidence-Gated Engine")
        .arg(m_imgWidth).arg(m_imgHeight));
    subLbl->setStyleSheet("color: #b4b8c2; font-size: 12px; background: transparent;");
    heroLay->addWidget(subLbl);
    root->addWidget(heroCard);

    // Profile & Schedule Glass Card with Smooth Liquid Glass Sliding Tab Bar
    GlassPanel* profCard = new GlassPanel();
    profCard->setCornerRadius(20.0);
    QVBoxLayout* profLay = new QVBoxLayout(profCard);
    profLay->setContentsMargins(18, 16, 18, 16);
    profLay->setSpacing(12);

    QHBoxLayout* topRow = new QHBoxLayout();
    topRow->setSpacing(10);

    GlassPanel* tabPillWrap = new GlassPanel();
    tabPillWrap->setCornerRadius(19.0);
    tabPillWrap->setSubSurface(true);
    tabPillWrap->setElevated(false);
    tabPillWrap->setFixedHeight(38);
    QHBoxLayout* twLay = new QHBoxLayout(tabPillWrap);
    twLay->setContentsMargins(3, 2, 3, 2);

    m_presetTabBar = new LiquidGlassTabBar();
    m_presetTabBar->setPillHeight(34);
    m_presetTabBar->addTab(0, "Auto Best", "", "", "BiRefNet-V2 Auto-Best · Native 1536+TTA (<=1536) or U3 G1280+TTA + T1536 50%");
    m_presetTabBar->addTab(1, "Fast", "", "", "Single Global Pass · No TTA · ~0.5s on RTX GPU");
    m_presetTabBar->addTab(2, "Crop-First", "", "", "100% Pure 1:1 Crop Edges & Hair Gaps + Global Interior Protection");
    m_presetTabBar->addTab(3, "Max Gaps", "", "", "U3 G1280+TTA + T1536 50% · High Gap Carving (75%) for Fine Hair");
    twLay->addWidget(m_presetTabBar);

    topRow->addWidget(tabPillWrap, 1);

    m_tuneBtn = new GlassButton("Tune", GlassButton::Ghost);
    m_tuneBtn->setIconName("tune");
    m_tuneBtn->setCheckable(true);
    m_tuneBtn->setToolTip("Expand manual Global/Tile Sizes (1024/1280/1536), Stitching Mode, Overlap, Gap Power, TTA & Decontamination");
    topRow->addWidget(m_tuneBtn);
    profLay->addLayout(topRow);

    m_scheduleLabel = new QLabel();
    m_scheduleLabel->setWordWrap(true);
    m_scheduleLabel->setStyleSheet(QString(
        "color: %1; font-size: 11px; font-weight: 600; "
        "background-color: rgba(%2,%3,%4,%5); border: 1px solid rgba(%6,%7,%8,%9); "
        "border-radius: 12px; padding: 9px 13px;"
    ).arg(th.badgeText.name())
     .arg(th.badgeBg.red()).arg(th.badgeBg.green()).arg(th.badgeBg.blue()).arg(th.badgeBg.alpha())
     .arg(th.badgeBorder.red()).arg(th.badgeBorder.green()).arg(th.badgeBorder.blue()).arg(th.badgeBorder.alpha()));
    profLay->addWidget(m_scheduleLabel);

    // Collapsible Universal U3 Tune Drawer
    m_tuneDrawer = new GlassPanel();
    m_tuneDrawer->setCornerRadius(16.0);
    m_tuneDrawer->setSubSurface(true);
    m_tuneDrawer->setAccentGlow(false);
    m_tuneDrawer->setElevated(false);

    QVBoxLayout* tuneLay = new QVBoxLayout(m_tuneDrawer);
    tuneLay->setContentsMargins(14, 14, 14, 14);
    tuneLay->setSpacing(10);

    // 1. Crop / Tile Size Selector (Auto | 1024 | 1280 | 1536)
    QHBoxLayout* tileRow = new QHBoxLayout();
    tileRow->setSpacing(10);
    QLabel* tileLbl = new QLabel("Crop / Tile Size");
    tileLbl->setStyleSheet("color: #d4d8e0; font-weight: 600; background: transparent;");

    GlassPanel* tilePillWrap = new GlassPanel();
    tilePillWrap->setCornerRadius(17.0);
    tilePillWrap->setSubSurface(true);
    tilePillWrap->setElevated(false);
    tilePillWrap->setFixedHeight(34);
    QHBoxLayout* tileWrapLay = new QHBoxLayout(tilePillWrap);
    tileWrapLay->setContentsMargins(3, 2, 3, 2);

    m_tileSizeTabBar = new LiquidGlassTabBar();
    m_tileSizeTabBar->setPillHeight(30);
    m_tileSizeTabBar->addTab(0, "Auto", "", "", "Auto HQ 1536px tile size");
    m_tileSizeTabBar->addTab(1024, "1024", "", "", "1024px high-detail crop");
    m_tileSizeTabBar->addTab(1280, "1280", "", "", "1280px balanced crop");
    m_tileSizeTabBar->addTab(1536, "1536", "", "", "1536px native BiRefNet-V2 HQ crop");
    tileWrapLay->addWidget(m_tileSizeTabBar);

    tileRow->addWidget(tileLbl);
    tileRow->addWidget(tilePillWrap, 1);
    tuneLay->addLayout(tileRow);

    // 2. Global Context Size Selector (1024 | 1280 | 1536)
    QHBoxLayout* globalRow = new QHBoxLayout();
    globalRow->setSpacing(10);
    QLabel* globalLbl = new QLabel("Global Context");
    globalLbl->setStyleSheet("color: #d4d8e0; font-weight: 600; background: transparent;");

    GlassPanel* globalPillWrap = new GlassPanel();
    globalPillWrap->setCornerRadius(17.0);
    globalPillWrap->setSubSurface(true);
    globalPillWrap->setElevated(false);
    globalPillWrap->setFixedHeight(34);
    QHBoxLayout* globalWrapLay = new QHBoxLayout(globalPillWrap);
    globalWrapLay->setContentsMargins(3, 2, 3, 2);

    m_globalSizeTabBar = new LiquidGlassTabBar();
    m_globalSizeTabBar->setPillHeight(30);
    m_globalSizeTabBar->addTab(1024, "1024", "", "", "1024px fast global pass");
    m_globalSizeTabBar->addTab(1280, "1280", "", "", "1280px optimal BiRefNet-V2 global context");
    m_globalSizeTabBar->addTab(1536, "1536", "", "", "1536px full-resolution global pass");
    globalWrapLay->addWidget(m_globalSizeTabBar);

    globalRow->addWidget(globalLbl);
    globalRow->addWidget(globalPillWrap, 1);
    tuneLay->addLayout(globalRow);

    // 3. Stitching Mode
    QHBoxLayout* modeRow = new QHBoxLayout();
    QLabel* modeLbl = new QLabel("Cutting Mode");
    modeLbl->setStyleSheet("color: #d4d8e0; font-weight: 600; background: transparent;");
    m_modeCombo = new QComboBox();
    m_modeCombo->setMinimumHeight(32);
    m_modeCombo->addItems({
        "U3 Balanced (Confidence-Gated Ribbon)",
        "Crop-First (100% Crop Edges & Gaps)",
        "Global Only (No Tiles)",
        "Pure 1:1 Crops (Tiles Only)"
    });
    modeRow->addWidget(modeLbl);
    modeRow->addWidget(m_modeCombo, 1);
    tuneLay->addLayout(modeRow);

    // 4. Overlap, Gap Carving Power & Optional Edge Deep Clean
    m_overlapSlider = new GlassSliderControl("Tile Overlap", 10, 75, 50, "%");
    m_gapPowerSlider = new GlassSliderControl("Gap Carving Power (U3)", 0, 100, 35, "%");
    m_cleanEpsSlider = new GlassSliderControl("Edge Deep-Clean (×0.001)", 0, 50, 0);
    m_cleanEpsSlider->setZeroLabel("Off");
    tuneLay->addWidget(m_overlapSlider);
    tuneLay->addWidget(m_gapPowerSlider);
    tuneLay->addWidget(m_cleanEpsSlider);

    // 5. Fast Global H-Flip TTA & Hair Edge Color Decontamination
    QHBoxLayout* ttaRow = new QHBoxLayout();
    QLabel* ttaLbl = new QLabel("Global H-Flip TTA (Fast +0.5s, cleaner silhouette)");
    ttaLbl->setStyleSheet("color: #dadde4; font-size: 12px; font-weight: 600; background: transparent;");
    m_ttaSwitch = new GlassToggleSwitch();
    m_ttaSwitch->setChecked(true);
    ttaRow->addWidget(ttaLbl);
    ttaRow->addStretch();
    ttaRow->addWidget(m_ttaSwitch);
    tuneLay->addLayout(ttaRow);

    QHBoxLayout* decRow = new QHBoxLayout();
    QLabel* decLbl = new QLabel("Decontaminate Hair Edges (2-pass halo removal)");
    decLbl->setStyleSheet("color: #dadde4; font-size: 12px; font-weight: 600; background: transparent;");
    m_decontSwitch = new GlassToggleSwitch();
    m_decontSwitch->setChecked(true);
    decRow->addWidget(decLbl);
    decRow->addStretch();
    decRow->addWidget(m_decontSwitch);
    tuneLay->addLayout(decRow);

    // 6. Footer + Reset Auto
    QHBoxLayout* tuneFoot = new QHBoxLayout();
    QLabel* engineLbl = new QLabel("Standalone BF16 ONNX · Native FlashAttention");
    engineLbl->setStyleSheet("color: #9ca2ae; font-size: 11px; font-weight: 600; background: transparent;");
    GlassButton* resetBtn = new GlassButton("Reset Auto Best", GlassButton::Ghost);
    resetBtn->setFixedHeight(28);
    connect(resetBtn, &QPushButton::clicked, this, [this]() {
        m_presetTabBar->setCurrentId(0, true);
        onPresetChanged(0);
    });
    tuneFoot->addWidget(engineLbl);
    tuneFoot->addStretch();
    tuneFoot->addWidget(resetBtn);
    tuneLay->addLayout(tuneFoot);

    m_tuneDrawer->setVisible(false);
    profLay->addWidget(m_tuneDrawer);
    root->addWidget(profCard);

    // Model Status Glass Card
    GlassPanel* stCard = new GlassPanel();
    stCard->setCornerRadius(16.0);
    stCard->setAccentGlow(false);
    QVBoxLayout* stLay = new QVBoxLayout(stCard);
    stLay->setContentsMargins(16, 12, 16, 12);
    stLay->setSpacing(8);

    QHBoxLayout* stRow = new QHBoxLayout();
    m_statusLabel = new QLabel();
    m_statusLabel->setStyleSheet("background: transparent;");
    m_downloadBtn = new GlassButton("Download (600 MB)", GlassButton::Ghost);
    stRow->addWidget(m_statusLabel, 1);
    stRow->addWidget(m_downloadBtn);
    stLay->addLayout(stRow);

    m_downloadProgress = new QProgressBar();
    m_downloadProgress->setFixedHeight(8);
    m_downloadProgress->setTextVisible(false);
    m_downloadProgress->setVisible(false);
    stLay->addWidget(m_downloadProgress);
    root->addWidget(stCard);

    // Bottom Actions
    QHBoxLayout* btnRow = new QHBoxLayout();
    btnRow->setSpacing(10);
    btnRow->addStretch();

    m_cancelBtn = new GlassButton("Cancel", GlassButton::Ghost);
    m_cancelBtn->setMinimumSize(104, 38);

    m_runBtn = new GlassButton("Remove Background", GlassButton::White);
    m_runBtn->setIconName("sparkle");
    m_runBtn->setDefault(true);
    m_runBtn->setMinimumSize(188, 38);

    btnRow->addWidget(m_cancelBtn);
    btnRow->addWidget(m_runBtn);
    root->addLayout(btnRow);

    connect(m_presetTabBar, &LiquidGlassTabBar::tabSelected, this, &RemoverDialog::onPresetChanged);
    connect(m_tileSizeTabBar, &LiquidGlassTabBar::tabSelected, this, [this](int) { onManualSettingChanged(); });
    connect(m_globalSizeTabBar, &LiquidGlassTabBar::tabSelected, this, [this](int) { onManualSettingChanged(); });
    connect(m_tuneBtn, &QPushButton::toggled, this, [this](bool checked) {
        m_tuneDrawer->setVisible(checked);
        adjustSize();
    });
    connect(m_modeCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), this, &RemoverDialog::onManualSettingChanged);
    connect(m_overlapSlider, &GlassSliderControl::valueChanged, this, &RemoverDialog::onManualSettingChanged);
    connect(m_gapPowerSlider, &GlassSliderControl::valueChanged, this, &RemoverDialog::onManualSettingChanged);
    connect(m_cleanEpsSlider, &GlassSliderControl::valueChanged, this, &RemoverDialog::onManualSettingChanged);
    connect(m_ttaSwitch, &QAbstractButton::toggled, this, &RemoverDialog::onManualSettingChanged);
    connect(m_decontSwitch, &QAbstractButton::toggled, this, &RemoverDialog::onManualSettingChanged);
    connect(m_downloadBtn, &QPushButton::clicked, this, &RemoverDialog::onDownloadClicked);
    connect(m_runBtn, &QPushButton::clicked, this, &RemoverDialog::onRunClicked);
    connect(m_cancelBtn, &QPushButton::clicked, this, &QDialog::reject);
}

void RemoverDialog::onPresetChanged(int index) {
    if (m_updatingControls) return;
    m_updatingControls = true;

    const bool fitsSingle1536 = (std::max(m_imgWidth, m_imgHeight) <= 1536);

    switch (index) {
        case 0: // Auto Best (BiRefNet-V2 Universal U3)
            m_autoBestActive = true;
            m_tileSizeTabBar->setCurrentId(0, true);
            m_globalSizeTabBar->setCurrentId(fitsSingle1536 ? 1536 : 1280, true);
            m_modeCombo->setCurrentIndex(fitsSingle1536 ? 2 : 0);
            m_overlapSlider->setValue(50);
            m_gapPowerSlider->setValue(35);
            m_ttaSwitch->setChecked(true);
            m_decontSwitch->setChecked(true);
            m_cleanEpsSlider->setValue(0);
            break;
        case 1: // Fast (Single Global Pass, No TTA)
            m_autoBestActive = false;
            m_tileSizeTabBar->setCurrentId(1536, true);
            m_globalSizeTabBar->setCurrentId(1280, true);
            m_modeCombo->setCurrentIndex(2); // Global Only
            m_overlapSlider->setValue(50);
            m_gapPowerSlider->setValue(35);
            m_ttaSwitch->setChecked(false);
            m_decontSwitch->setChecked(true);
            m_cleanEpsSlider->setValue(0);
            break;
        case 2: // Crop-First (100% Pure Crop Edges & Gaps)
            m_autoBestActive = false;
            m_tileSizeTabBar->setCurrentId(1536, true);
            m_globalSizeTabBar->setCurrentId(1280, true);
            m_modeCombo->setCurrentIndex(1); // Crop-First
            m_overlapSlider->setValue(50);
            m_gapPowerSlider->setValue(35);
            m_ttaSwitch->setChecked(true);
            m_decontSwitch->setChecked(true);
            m_cleanEpsSlider->setValue(0);
            break;
        case 3: // Max Gaps (U3 High Gap Carving 75%)
            m_autoBestActive = false;
            m_tileSizeTabBar->setCurrentId(1536, true);
            m_globalSizeTabBar->setCurrentId(1280, true);
            m_modeCombo->setCurrentIndex(0); // U3 Balanced
            m_overlapSlider->setValue(50);
            m_gapPowerSlider->setValue(75);
            m_ttaSwitch->setChecked(true);
            m_decontSwitch->setChecked(true);
            m_cleanEpsSlider->setValue(0);
            break;
        default:
            break;
    }

    const int modeIdx = m_modeCombo->currentIndex();
    const bool usesTiles = (modeIdx != 2);
    const bool usesGlobal = (modeIdx != 3);
    m_overlapSlider->setEnabled(usesTiles);
    m_tileSizeTabBar->setEnabled(usesTiles);
    m_globalSizeTabBar->setEnabled(usesGlobal);
    m_ttaSwitch->setEnabled(usesGlobal);
    m_gapPowerSlider->setEnabled(modeIdx == 0);
    m_updatingControls = false;
    updateSchedulePreview();
}

void RemoverDialog::onManualSettingChanged() {
    if (m_updatingControls) return;
    m_updatingControls = true;
    m_autoBestActive = false;
    const int modeIdx = m_modeCombo->currentIndex();
    const bool usesTiles = (modeIdx != 2);
    const bool usesGlobal = (modeIdx != 3);
    m_overlapSlider->setEnabled(usesTiles);
    m_tileSizeTabBar->setEnabled(usesTiles);
    m_globalSizeTabBar->setEnabled(usesGlobal);
    m_ttaSwitch->setEnabled(usesGlobal);
    m_gapPowerSlider->setEnabled(modeIdx == 0);
    m_updatingControls = false;
    updateSchedulePreview();
}

BackgroundRemover::Settings RemoverDialog::getSettings() const {
    BackgroundRemover::Settings s;
    s.autoBest = m_autoBestActive;
    s.tileSize = m_tileSizeTabBar ? m_tileSizeTabBar->currentId() : 0;
    s.globalSize = m_globalSizeTabBar ? m_globalSizeTabBar->currentId() : 1280;
    const int modeIdx = m_modeCombo ? m_modeCombo->currentIndex() : 0;
    switch (modeIdx) {
        case 1: s.mode = BackgroundRemover::StitchMode::CropFirst; break;
        case 2: s.mode = BackgroundRemover::StitchMode::GlobalOnly; break;
        case 3: s.mode = BackgroundRemover::StitchMode::PureCrops; break;
        default: s.mode = BackgroundRemover::StitchMode::U3Balanced; break;
    }
    s.enableTiling = (s.mode != BackgroundRemover::StitchMode::GlobalOnly);
    s.useGlobalAnchor = (s.mode != BackgroundRemover::StitchMode::PureCrops);
    s.overlap = m_overlapSlider->value() / 100.0f;
    s.gapPower = m_gapPowerSlider->value() / 100.0f;
    s.ttaHFlip = m_ttaSwitch->isChecked();
    s.decontaminate = m_decontSwitch->isChecked();
    s.deepCleanEps = m_cleanEpsSlider->value() / 1000.0f;
    return s;
}

void RemoverDialog::updateSchedulePreview() {
    BackgroundRemover::Settings raw = getSettings();
    BackgroundRemover::Settings eff = BackgroundRemover::resolveEffectiveSettings(m_imgWidth, m_imgHeight, raw);

    const bool runGlobal = (eff.mode != BackgroundRemover::StitchMode::PureCrops);
    const bool runTiles = (eff.mode == BackgroundRemover::StitchMode::PureCrops)
                       || (eff.mode != BackgroundRemover::StitchMode::GlobalOnly && eff.enableTiling
                           && std::max(m_imgWidth, m_imgHeight) > eff.tileSize);

    const int globalPasses = runGlobal ? (eff.ttaHFlip ? 2 : 1) : 0;
    const int tiles = runTiles
        ? std::max(1, BackgroundRemover::estimateTileCount(m_imgWidth, m_imgHeight, eff.tileSize, eff.overlap, true))
        : 0;
    const int totalPasses = globalPasses + tiles;

    QString modeTag = "U3";
    if (eff.mode == BackgroundRemover::StitchMode::CropFirst) modeTag = "Crop-First";
    else if (eff.mode == BackgroundRemover::StitchMode::GlobalOnly) modeTag = "Global Only";
    else if (eff.mode == BackgroundRemover::StitchMode::PureCrops) modeTag = "Pure Crops";

    QString prefix = raw.autoBest ? "Auto Best · " : "Manual · ";
    QString decontTag = eff.decontaminate ? " · Hair Decontam" : "";

    QString sched;
    if (!runTiles) {
        sched = QString("%1%2 %3px%4  ·  %5 pass%6%7")
            .arg(prefix)
            .arg(modeTag)
            .arg(eff.globalSize)
            .arg(eff.ttaHFlip ? "+TTA" : "")
            .arg(totalPasses)
            .arg(totalPasses > 1 ? "es" : "")
            .arg(decontTag);
    } else if (!runGlobal) {
        sched = QString("%1Pure Crops · %2 × %3px (%4% Ov)  ·  %5 passes%6")
            .arg(prefix)
            .arg(tiles)
            .arg(eff.tileSize)
            .arg(static_cast<int>(std::lround(eff.overlap * 100)))
            .arg(totalPasses)
            .arg(decontTag);
    } else {
        sched = QString("%1%2 · G%3%4 + %5 × %6px (%7% Ov)  ·  %8 passes%9")
            .arg(prefix)
            .arg(modeTag)
            .arg(eff.globalSize)
            .arg(eff.ttaHFlip ? "+TTA" : "")
            .arg(tiles)
            .arg(eff.tileSize)
            .arg(static_cast<int>(std::lround(eff.overlap * 100)))
            .arg(totalPasses)
            .arg(decontTag);
    }
    m_scheduleLabel->setText(sched);
}

void RemoverDialog::updateModelStatus() {
    if (m_remover && m_remover->isModelAvailable()) {
        m_statusLabel->setText("●  BiRefNet-V2 G4 Model Cached Offline (600 MB)");
        m_statusLabel->setStyleSheet("color: #30d158; font-size: 12px; font-weight: 600; background: transparent;");
        m_downloadBtn->setVisible(false);
        m_runBtn->setEnabled(true);
    } else if (m_remover && m_remover->hasLegacyModel()) {
        m_statusLabel->setText("●  Legacy G4 v1 Found — Upgrade to BiRefNet-V2 (600 MB)");
        m_statusLabel->setStyleSheet("color: #ffd60a; font-size: 12px; font-weight: 600; background: transparent;");
        m_downloadBtn->setText("Upgrade (600 MB)");
        m_downloadBtn->setVisible(true);
        m_downloadBtn->setEnabled(true);
    } else {
        m_statusLabel->setText("●  BiRefNet-V2 G4 Model Not Downloaded (600 MB)");
        m_statusLabel->setStyleSheet("color: #ffd60a; font-size: 12px; font-weight: 600; background: transparent;");
        m_downloadBtn->setText("Download (600 MB)");
        m_downloadBtn->setVisible(true);
        m_downloadBtn->setEnabled(true);
    }
}

void RemoverDialog::onDownloadClicked() {
    if (!m_remover) return;
    m_downloadBtn->setEnabled(false);
    m_runBtn->setEnabled(false);
    m_downloadProgress->setVisible(true);
    m_downloadProgress->setRange(0, 100);
    m_downloadProgress->setValue(0);
    m_statusLabel->setText("Downloading BiRefNet-V2 G4 model...");
    m_statusLabel->setStyleSheet("color: #c8d2e2; font-size: 12px; font-weight: 600; background: transparent;");

    bool ok = m_remover->downloadModel([this](qint64 received, qint64 total) {
        if (total > 0) {
            int pct = static_cast<int>((received * 100) / total);
            m_downloadProgress->setValue(pct);
            double mbRecv = received / (1024.0 * 1024.0);
            double mbTot = total / (1024.0 * 1024.0);
            m_statusLabel->setText(QString("Downloading BiRefNet-V2 G4: %1 / %2 MB (%3%)")
                .arg(mbRecv, 0, 'f', 1)
                .arg(mbTot, 0, 'f', 1)
                .arg(pct));
        }
        QApplication::processEvents();
    });

    m_downloadProgress->setVisible(false);
    updateModelStatus();
    if (!ok) {
        GlassDialog::warning(this, "Download Failed",
            "Could not download g4.onnx from HuggingFace.",
            "Please check your internet connection and try again.");
    }
}

void RemoverDialog::onRunClicked() {
    if (m_remover && !m_remover->isModelAvailable()) {
        const bool isUpgrade = m_remover->hasLegacyModel();
        bool yes = GlassDialog::confirm(this,
            isUpgrade ? "Upgrade to BiRefNet-V2 G4" : "Download BiRefNet-V2 G4 Model",
            isUpgrade
                ? "Your cached G4 v1 model is outdated. PixelEraser Pro now uses BiRefNet-V2 A100 E12 (600 MB)."
                : "The BiRefNet-V2 G4 AI Background Remover model (600 MB) is not cached locally yet.",
            "Download it once now for offline use?",
            isUpgrade ? "Upgrade Now" : "Download Now",
            "Cancel");
        if (yes) {
            onDownloadClicked();
            if (!m_remover->isModelAvailable()) return;
        } else {
            return;
        }
    }
    accept();
}
