#ifndef BACKGROUNDREMOVER_H
#define BACKGROUNDREMOVER_H

#include <QObject>
#include <QString>
#include <QMutex>
#include <QWaitCondition>
#include <opencv2/opencv.hpp>
#include <atomic>
#include <memory>
#include <mutex>
#include <functional>

namespace OnnxRuntimeHelper {
struct SessionBundle;
}

class BackgroundRemover : public QObject {
    Q_OBJECT

public:
    enum class StitchMode {
        U3Balanced = 0,  // Confidence-Gated Physics Ribbon (BiRefNet-V2 Auto Best default)
        CropFirst = 1,   // 100% pure 1:1 crop edges & hair gaps + Global interior/bg protection
        GlobalOnly = 2,  // Single global pass (lowest memory & fastest)
        PureCrops = 3    // 1:1 Tiles only, zero global
    };

    struct Settings {
        bool autoBest = true;                      // Auto-pick best BiRefNet-V2 U3 settings for image size
        StitchMode mode = StitchMode::U3Balanced;
        int globalSize = 1280;                     // 1024 | 1280 | 1536
        int tileSize = 0;                          // 0 = Auto (1536), 1024, 1280, 1536
        bool useGlobalAnchor = true;               // Global context enabled when tiling
        bool enableTiling = true;                  // Tiling enabled when image > tileSize
        float overlap = 0.50f;                     // 0.10 .. 0.75 (0.50 default for BiRefNet-V2 U3)
        bool ttaHFlip = true;                      // Fast Global H-Flip TTA (+0.5s, cleaner edges)
        float gapPower = 0.35f;                    // 0.00 .. 1.00 (0.35 = exact U3 Champion)
        int corridorPx = 24;                       // Crop-First edge band in px (6 .. 80)
        bool decontaminate = true;                 // 2-pass blur-fusion foreground color decontamination
        float deepCleanEps = 0.0f;                 // 0.00 .. 0.05 optional edge-only deep clean (default Off for V2)
    };

    explicit BackgroundRemover(QObject* parent = nullptr);
    ~BackgroundRemover();

    // Locate or check if the BiRefNet-V2 G4 ONNX model (~628 MB) is available locally
    bool isModelAvailable() const;
    bool hasLegacyModel() const;
    QString getModelPath() const;
    QString lastError() const { return m_lastError; }

    // Download g4.onnx from HuggingFace (also upgrades legacy 425 MB Swin-L model)
    bool downloadModel(std::function<void(qint64, qint64)> progressCallback = nullptr);

    // Explicitly release cached GPU/CPU session (e.g. before running Real-ESRGAN Upscaler)
    void unloadModel();

    // Pause / Resume / Cancel controls (thread-safe, callable from UI thread)
    void setPaused(bool paused);
    bool isPaused() const { return m_paused.load(); }
    void requestCancel();
    bool isCancelled() const { return m_cancelled.load(); }
    void resetControlFlags();

    // Run full BiRefNet-V2 Auto-Best / U3 background removal pipeline with warm CUDA session & pause/cancel support
    cv::Mat removeBackground(const cv::Mat& input, const Settings& settings);
    cv::Mat removeBackground(const cv::Mat& input) { return removeBackground(input, Settings{}); }
    QString activeBackend() const;

    static QString getModelUrl();
    static Settings resolveEffectiveSettings(int width, int height, const Settings& input);
    static int estimateTileCount(int width, int height, int tileSize, float overlap, bool enableTiling);

signals:
    void progressChanged(int percent, const QString& statusText);
    void progressStageChanged(int basePercent, int nextPercent, const QString& statusText);
    void backendChanged(const QString& backendLabel);
    void error(const QString& message);

private:
    std::unique_ptr<OnnxRuntimeHelper::SessionBundle> m_session;
    QString m_loadedModelPath;
    QString m_lastError;
    int m_fixedModelSize = 0;         // 0 = dynamic H/W (BiRefNet-V2), >0 = fixed square fallback
    std::vector<float> m_inputBuffer; // Reused across passes to avoid repeated allocations

    std::atomic<bool> m_paused{false};
    std::atomic<bool> m_cancelled{false};
    mutable QMutex m_pauseMutex;
    QWaitCondition m_pauseCond;
    std::mutex m_terminateMutex;
    void (*m_activeTerminateFn)(void*) = nullptr;
    void* m_activeTerminateCtx = nullptr;
    int m_lastPercent = 0;

    bool waitIfPaused();
    bool loadModel(bool allowGpu = true);
    void emitStage(int basePercent, int nextPercent, const QString& statusText);

    cv::Mat runSinglePass(const cv::Mat& rgbSquare, int sizePx);
    cv::Mat predictGlobalLogits(const cv::Mat& imgRgb, int sizePx, bool ttaHFlip, int progBase, int progSpan);
    cv::Mat predictTiledLogits(const cv::Mat& imgRgb, int tileSize, float overlap, int progBase, int progSpan);

    static cv::Mat logitsToProb(const cv::Mat& logits);
    static cv::Mat fuseU3ConfGatedRibbon(const cv::Mat& gLogit, const cv::Mat& tLogit, int gSize, float gapPower);
    static cv::Mat fuseCropFirst(const cv::Mat& gLogit, const cv::Mat& tLogit, int corridorPx);
    static cv::Mat decontaminateFgBlurFusion(const cv::Mat& rgbU8, const cv::Mat& alphaF32);
    static cv::Mat applyEdgeOnlyClean(const cv::Mat& prob, float eps);
    static const cv::Mat& getHannWindow(int size);

    static constexpr int DEFAULT_TILE_SIZE = 1536;
    static constexpr int DEFAULT_GLOBAL_SIZE = 1280;
    static constexpr qint64 MIN_V2_MODEL_BYTES = 550LL * 1024 * 1024; // BiRefNet-V2 BF16 is ~628 MB (legacy Swin-L was ~446 MB)
};

#endif // BACKGROUNDREMOVER_H
