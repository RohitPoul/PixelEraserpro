#ifndef REMOVERDIALOG_H
#define REMOVERDIALOG_H

#include <QComboBox>
#include <QLabel>
#include <QProgressBar>
#include "BackgroundRemover.h"
#include "GlassWidgets.h"

class RemoverDialog : public GlassModalDialog {
    Q_OBJECT

public:
    explicit RemoverDialog(int imageWidth, int imageHeight, BackgroundRemover* remover, QWidget* parent = nullptr);

    BackgroundRemover::Settings getSettings() const;

private slots:
    void onPresetChanged(int index);
    void onManualSettingChanged();
    void onDownloadClicked();
    void onRunClicked();

private:
    void setupUI();
    void updateSchedulePreview();
    void updateModelStatus();

    int m_imgWidth;
    int m_imgHeight;
    bool m_updatingControls = false;
    bool m_autoBestActive = true;
    BackgroundRemover* m_remover;

    LiquidGlassTabBar* m_presetTabBar = nullptr;
    GlassButton* m_tuneBtn = nullptr;
    GlassPanel* m_tuneDrawer = nullptr;

    LiquidGlassTabBar* m_tileSizeTabBar = nullptr;   // Auto (0) | 1024 | 1280 | 1536
    LiquidGlassTabBar* m_globalSizeTabBar = nullptr; // 1024 | 1280 | 1536
    QComboBox* m_modeCombo = nullptr;
    GlassSliderControl* m_overlapSlider = nullptr;   // 10 .. 75 (%)
    GlassSliderControl* m_gapPowerSlider = nullptr;  // 0 .. 100 (%)
    GlassSliderControl* m_cleanEpsSlider = nullptr;  // 0 .. 50 (x0.001)
    GlassToggleSwitch* m_ttaSwitch = nullptr;
    GlassToggleSwitch* m_decontSwitch = nullptr;

    QLabel* m_scheduleLabel = nullptr;
    QLabel* m_statusLabel = nullptr;
    QProgressBar* m_downloadProgress = nullptr;
    GlassButton* m_downloadBtn = nullptr;
    GlassButton* m_runBtn = nullptr;
    GlassButton* m_cancelBtn = nullptr;
};

#endif // REMOVERDIALOG_H
