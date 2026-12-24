#include "BackgroundRemover.h"
#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QStandardPaths>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QEventLoop>
#include <QMutexLocker>
#include <QDebug>
#include <cmath>
#include <algorithm>
#include <map>
#include <thread>
#include <vector>
#include "OnnxRuntimeHelper.h"

BackgroundRemover::BackgroundRemover(QObject* parent)
    : QObject(parent)
{
}

BackgroundRemover::~BackgroundRemover() {
    requestCancel();
    unloadModel();
}

void BackgroundRemover::setPaused(bool paused) {
    QMutexLocker locker(&m_pauseMutex);
    m_paused.store(paused);
    if (!paused) {
        m_pauseCond.wakeAll();
    }
}

void BackgroundRemover::requestCancel() {
    {
        QMutexLocker locker(&m_pauseMutex);
        m_cancelled.store(true);
        m_paused.store(false);
        m_pauseCond.wakeAll();
    }
    std::lock_guard<std::mutex> lock(m_terminateMutex);
    if (m_activeTerminateFn && m_activeTerminateCtx) {
        m_activeTerminateFn(m_activeTerminateCtx);
    }
}

void BackgroundRemover::resetControlFlags() {
    QMutexLocker locker(&m_pauseMutex);
    m_cancelled.store(false);
    m_paused.store(false);
    m_lastPercent = 0;
    m_lastError.clear();
}

QString BackgroundRemover::activeBackend() const {
    return (m_session && !m_session->backendLabel.isEmpty()) ? m_session->backendLabel : QStringLiteral("CPU");
}

void BackgroundRemover::emitStage(int basePercent, int nextPercent, const QString& statusText) {
    m_lastPercent = basePercent;
    emit progressChanged(basePercent, statusText);
    emit progressStageChanged(basePercent, nextPercent, statusText);
}

bool BackgroundRemover::waitIfPaused() {
    QMutexLocker locker(&m_pauseMutex);
    while (m_paused.load() && !m_cancelled.load()) {
        locker.unlock();
        emit progressChanged(m_lastPercent, "Paused — Click Resume to continue");
        locker.relock();
        if (m_paused.load() && !m_cancelled.load()) {
            m_pauseCond.wait(&m_pauseMutex);
        }
    }
    return !m_cancelled.load();
}

QString BackgroundRemover::getModelUrl() {
    return "https://huggingface.co/datasets/RohitPoul/15-09-2026/resolve/main/g4.onnx";
}

QString BackgroundRemover::getModelPath() const {
    QString appData = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
    QDir modelDir(appData + "/models");
    if (!modelDir.exists()) {
        modelDir.mkpath(".");
    }
    return modelDir.filePath("g4.onnx");
}

bool BackgroundRemover::isModelAvailable() const {
    QFileInfo fi(getModelPath());
    return fi.exists() && fi.isFile() && fi.size() >= MIN_V2_MODEL_BYTES;
}

bool BackgroundRemover::hasLegacyModel() const {
    QFileInfo fi(getModelPath());
    return fi.exists() && fi.isFile() && fi.size() > 1024 * 1024 && fi.size() < MIN_V2_MODEL_BYTES;
}

BackgroundRemover::Settings BackgroundRemover::resolveEffectiveSettings(
    int width, int height, const Settings& input
) {
    Settings eff = input;
    const int tSz = (input.tileSize > 0) ? input.tileSize : DEFAULT_TILE_SIZE;
    eff.tileSize = tSz;

    if (input.autoBest) {
        const int mx = std::max(width, height);
        if (mx <= tSz) {
            // Native fit: single clean Global pass at tileSize (1536) + H-Flip TTA (no downscale or tile seams)
            eff.mode = StitchMode::GlobalOnly;
            eff.globalSize = tSz;
            eff.tileSize = tSz;
            eff.enableTiling = false;
            eff.useGlobalAnchor = true;
            eff.overlap = 0.50f;
            eff.ttaHFlip = true;
            eff.corridorPx = 18;
        } else {
            // Hi-Res / 4K: U3 Confidence-Gated Physics Ribbon (G1280+TTA + T1536 50% overlap)
            eff.mode = StitchMode::U3Balanced;
            eff.globalSize = DEFAULT_GLOBAL_SIZE;
            eff.tileSize = tSz;
            eff.enableTiling = true;
            eff.useGlobalAnchor = true;
            eff.overlap = 0.50f;
            eff.ttaHFlip = true;
            eff.corridorPx = std::clamp(
                static_cast<int>(std::lround(12.0 * static_cast<double>(mx) / static_cast<double>(DEFAULT_GLOBAL_SIZE))),
                18, 36
            );
        }
        return eff;
    }

    // Manual override
    if (eff.globalSize <= 0) {
        eff.globalSize = DEFAULT_GLOBAL_SIZE;
    }
    if (eff.mode == StitchMode::GlobalOnly) {
        eff.enableTiling = false;
        eff.useGlobalAnchor = true;
    } else if (eff.mode == StitchMode::PureCrops) {
        eff.enableTiling = true;
        eff.useGlobalAnchor = false;
    } else {
        eff.enableTiling = (std::max(width, height) > eff.tileSize) && input.enableTiling;
        eff.useGlobalAnchor = input.useGlobalAnchor || !eff.enableTiling;
    }
    return eff;
}

int BackgroundRemover::estimateTileCount(int width, int height, int tileSize, float overlap, bool enableTiling) {
    const int effTile = (tileSize > 0) ? tileSize : DEFAULT_TILE_SIZE;
    if (!enableTiling || std::max(width, height) <= effTile) {
        return 0;
    }
    const int stride = std::max(64, static_cast<int>(std::lround(effTile * (1.0f - overlap))));
    int ny = 0;
    int lastY = -effTile;
    for (int y = 0; y < std::max(1, height - effTile + 1); y += stride) {
        ny++;
        lastY = y;
    }
    if (ny == 0 || lastY + effTile < height) ny++;

    int nx = 0;
    int lastX = -effTile;
    for (int x = 0; x < std::max(1, width - effTile + 1); x += stride) {
        nx++;
        lastX = x;
    }
    if (nx == 0 || lastX + effTile < width) nx++;

    return nx * ny;
}

bool BackgroundRemover::downloadModel(std::function<void(qint64, qint64)> progressCallback) {
    unloadModel();
    QString url = getModelUrl();
    QString path = getModelPath();

    QNetworkAccessManager manager;
    QNetworkRequest request{QUrl(url)};
    request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::NoLessSafeRedirectPolicy);

    QNetworkReply* reply = manager.get(request);
    QFile file(path + ".part");
    if (!file.open(QIODevice::WriteOnly)) {
        m_lastError = "Cannot open file for writing: " + path;
        emit error(m_lastError);
        reply->deleteLater();
        return false;
    }

    QEventLoop loop;
    connect(reply, &QNetworkReply::readyRead, [&file, reply]() {
        file.write(reply->readAll());
    });
    if (progressCallback) {
        connect(reply, &QNetworkReply::downloadProgress, [progressCallback](qint64 received, qint64 total) {
            progressCallback(received, total);
        });
    }
    connect(reply, &QNetworkReply::finished, &loop, &QEventLoop::quit);
    loop.exec();

    file.write(reply->readAll());
    file.close();

    if (reply->error() != QNetworkReply::NoError) {
        QFile::remove(path + ".part");
        m_lastError = "Download failed: " + reply->errorString();
        emit error(m_lastError);
        reply->deleteLater();
        return false;
    }

    reply->deleteLater();
    if (QFile::exists(path)) {
        QFile::remove(path);
    }
    QFile::rename(path + ".part", path);
    return true;
}

bool BackgroundRemover::loadModel(bool allowGpu) {
    QString modelPath = getModelPath();
    if (!QFile::exists(modelPath)) {
        m_lastError = "BiRefNet-V2 G4 ONNX model file not found: " + modelPath;
        emit error(m_lastError);
        return false;
    }

    if (m_session && m_session->session && m_loadedModelPath == modelPath && (allowGpu || !m_session->usingGpu)) {
        emit backendChanged(m_session->backendLabel);
        return true;
    }

    try {
        m_session = OnnxRuntimeHelper::createSession("G4BackgroundRemover", modelPath.toStdWString(), allowGpu);
        m_loadedModelPath = modelPath;

        // Detect whether input H/W is dynamic (BiRefNet-V2 BF16) or fixed (legacy/custom static ONNX)
        m_fixedModelSize = 0;
        try {
            auto typeInfo = m_session->session->GetInputTypeInfo(0);
            auto shape = typeInfo.GetTensorTypeAndShapeInfo().GetShape();
            if (shape.size() == 4 && shape[2] > 0 && shape[3] == shape[2]) {
                m_fixedModelSize = static_cast<int>(shape[2]);
            }
        } catch (...) {
            m_fixedModelSize = 0;
        }

        emit backendChanged(m_session->backendLabel);
        return true;
    } catch (const Ort::Exception& e) {
        QString rawErr = QString::fromUtf8(e.what());
        QString msg = rawErr;
        if (rawErr.contains("Conv(22)", Qt::CaseInsensitive) || rawErr.contains("bfloat16", Qt::CaseInsensitive)) {
            msg = QString("BiRefNet-V2 G4 (BF16) requires an NVIDIA RTX GPU with CUDA 13 & cuDNN 9.\nDetails: %1").arg(rawErr);
        } else {
            msg = QString("ONNX Runtime error loading G4 model: %1").arg(rawErr);
        }
        qDebug() << msg;
        m_lastError = msg;
        emit error(msg);
        m_session.reset();
        return false;
    } catch (const std::exception& e) {
        QString msg = QString("Error loading G4 model: %1").arg(e.what());
        qDebug() << msg;
        m_lastError = msg;
        emit error(msg);
        m_session.reset();
        return false;
    }
}

void BackgroundRemover::unloadModel() {
    m_session.reset();
    m_loadedModelPath.clear();
    m_fixedModelSize = 0;
    m_inputBuffer.clear();
    m_inputBuffer.shrink_to_fit();
}

const cv::Mat& BackgroundRemover::getHannWindow(int size) {
    static std::map<int, cv::Mat> cache;
    static QMutex cacheMutex;
    QMutexLocker locker(&cacheMutex);
    auto it = cache.find(size);
    if (it != cache.end()) {
        return it->second;
    }

    // Matches np.hanning(size + 2)[1:-1] clamped to >= 1e-3f
    constexpr double PI = 3.14159265358979323846;
    std::vector<float> w1d(size);
    for (int i = 0; i < size; ++i) {
        double v = 0.5 * (1.0 - std::cos(2.0 * PI * static_cast<double>(i + 1) / static_cast<double>(size + 1)));
        w1d[i] = static_cast<float>(v);
    }
    cv::Mat hann2D(size, size, CV_32FC1);
    for (int y = 0; y < size; ++y) {
        float* row = hann2D.ptr<float>(y);
        float wy = w1d[y];
        for (int x = 0; x < size; ++x) {
            row[x] = std::max(wy * w1d[x], 1e-3f);
        }
    }
    auto inserted = cache.emplace(size, std::move(hann2D));
    return inserted.first->second;
}

cv::Mat BackgroundRemover::runSinglePass(const cv::Mat& rgbSquare, int sizePx) {
    const int effS = (m_fixedModelSize > 0) ? m_fixedModelSize : sizePx;
    cv::Mat workRgb;
    if (rgbSquare.rows != effS || rgbSquare.cols != effS) {
        const int interp = (rgbSquare.rows > effS || rgbSquare.cols > effS) ? cv::INTER_AREA : cv::INTER_LINEAR;
        cv::resize(rgbSquare, workRgb, cv::Size(effS, effS), 0, 0, interp);
    } else {
        workRgb = rgbSquare;
    }

    const size_t planeSize = static_cast<size_t>(effS) * effS;
    std::vector<int64_t> inputShape = {1, 3, effS, effS};
    if (m_inputBuffer.size() != 3 * planeSize) {
        m_inputBuffer.resize(3 * planeSize);
    }

    std::vector<cv::Mat> u8Channels(3);
    cv::split(workRgb, u8Channels);

    constexpr double mean[3] = {0.485, 0.456, 0.406};
    constexpr double stdVal[3] = {0.229, 0.224, 0.225};

    for (int c = 0; c < 3; ++c) {
        cv::Mat dstPlane(effS, effS, CV_32FC1, m_inputBuffer.data() + c * planeSize);
        double alpha = 1.0 / (255.0 * stdVal[c]);
        double beta = -mean[c] / stdVal[c];
        u8Channels[c].convertTo(dstPlane, CV_32FC1, alpha, beta);
    }

    if (m_cancelled.load()) return cv::Mat();

    auto memoryInfo = Ort::MemoryInfo::CreateCpu(OrtArenaAllocator, OrtMemTypeDefault);
    auto runOnce = [&]() -> cv::Mat {
        Ort::Value inputTensor = Ort::Value::CreateTensor<float>(
            memoryInfo,
            m_inputBuffer.data(),
            m_inputBuffer.size(),
            inputShape.data(),
            inputShape.size()
        );
        OnnxRuntimeHelper::ScopedRunOptions ro(
            m_terminateMutex, m_activeTerminateFn, m_activeTerminateCtx, m_cancelled, m_session->usingGpu
        );
        auto outputTensors = m_session->session->Run(
            ro.get(),
            m_session->inputNames.data(),
            &inputTensor,
            1,
            m_session->outputNames.data(),
            1
        );
        const float* outputData = outputTensors[0].GetTensorData<float>();
        cv::Mat logits(effS, effS, CV_32FC1);
        std::memcpy(logits.data, outputData, planeSize * sizeof(float));
        if (effS != sizePx) {
            cv::Mat resized;
            cv::resize(logits, resized, cv::Size(sizePx, sizePx), 0, 0, cv::INTER_LINEAR);
            return resized;
        }
        return logits;
    };

    try {
        return runOnce();
    } catch (const Ort::Exception& e) {
        if (m_cancelled.load()) {
            return cv::Mat();
        }
        if (m_session && m_session->usingGpu) {
            qWarning() << "G4 CUDA pass hit runtime/VRAM limit, attempting CPU fallback:" << e.what();
            m_session.reset();
            if (loadModel(false)) {
                try {
                    return runOnce();
                } catch (const Ort::Exception&) {
                    if (m_cancelled.load()) return cv::Mat();
                    throw;
                }
            }
        }
        throw;
    }
}

cv::Mat BackgroundRemover::predictGlobalLogits(
    const cv::Mat& imgRgb, int sizePx, bool ttaHFlip, int progBase, int progSpan
) {
    if (!waitIfPaused()) return cv::Mat();

    const int H = imgRgb.rows;
    const int W = imgRgb.cols;
    const int interp = (H > sizePx || W > sizePx) ? cv::INTER_AREA : cv::INTER_LINEAR;

    auto runOne = [&](const cv::Mat& srcRgb) -> cv::Mat {
        cv::Mat rs;
        if (srcRgb.rows != sizePx || srcRgb.cols != sizePx) {
            cv::resize(srcRgb, rs, cv::Size(sizePx, sizePx), 0, 0, interp);
        } else {
            rs = srcRgb;
        }
        cv::Mat lgSq = runSinglePass(rs, sizePx);
        if (lgSq.empty() || m_cancelled.load()) return cv::Mat();
        if (H != sizePx || W != sizePx) {
            cv::Mat lgFull;
            cv::resize(lgSq, lgFull, cv::Size(W, H), 0, 0, cv::INTER_LINEAR);
            return lgFull;
        }
        return lgSq;
    };

    const int fwdEnd = ttaHFlip ? (progBase + progSpan / 2) : (progBase + progSpan);
    emitStage(
        progBase,
        fwdEnd,
        QString("Global %1px Pass · %2").arg(sizePx).arg(activeBackend())
    );
    cv::Mat gLogit = runOne(imgRgb);
    if (gLogit.empty() || m_cancelled.load()) return cv::Mat();

    if (ttaHFlip) {
        if (!waitIfPaused()) return cv::Mat();
        emitStage(
            fwdEnd,
            progBase + progSpan,
            QString("Global %1px H-Flip TTA · %2").arg(sizePx).arg(activeBackend())
        );
        cv::Mat flipped;
        cv::flip(imgRgb, flipped, 1);
        cv::Mat gFlipRaw = runOne(flipped);
        if (gFlipRaw.empty() || m_cancelled.load()) return cv::Mat();
        cv::Mat gFlip;
        cv::flip(gFlipRaw, gFlip, 1);
        cv::addWeighted(gLogit, 0.5, gFlip, 0.5, 0.0, gLogit);
    }

    return gLogit;
}

cv::Mat BackgroundRemover::predictTiledLogits(
    const cv::Mat& imgRgb, int tileSize, float overlap, int progBase, int progSpan
) {
    const int H = imgRgb.rows;
    const int W = imgRgb.cols;
    const int stride = std::max(64, static_cast<int>(std::lround(tileSize * (1.0f - overlap))));

    std::vector<int> ys;
    for (int y = 0; y < std::max(1, H - tileSize + 1); y += stride) {
        ys.push_back(y);
    }
    if (ys.empty() || ys.back() + tileSize < H) {
        ys.push_back(std::max(0, H - tileSize));
    }

    std::vector<int> xs;
    for (int x = 0; x < std::max(1, W - tileSize + 1); x += stride) {
        xs.push_back(x);
    }
    if (xs.empty() || xs.back() + tileSize < W) {
        xs.push_back(std::max(0, W - tileSize));
    }

    struct TileCoord { int y0, y1, x0, x1; };
    std::vector<TileCoord> coords;
    for (int y0 : ys) {
        for (int x0 : xs) {
            coords.push_back({y0, std::min(y0 + tileSize, H), x0, std::min(x0 + tileSize, W)});
        }
    }

    const int nTiles = static_cast<int>(coords.size());
    const cv::Mat& hann = getHannWindow(tileSize);
    cv::Mat accum = cv::Mat::zeros(H, W, CV_32FC1);
    cv::Mat weight = cv::Mat::zeros(H, W, CV_32FC1);

    for (int i = 0; i < nTiles; ++i) {
        if (!waitIfPaused()) return cv::Mat();

        const auto& c = coords[i];
        int th = c.y1 - c.y0;
        int tw = c.x1 - c.x0;

        int curPct = progBase + (progSpan * i) / std::max(1, nTiles);
        int nextPct = progBase + (progSpan * (i + 1)) / std::max(1, nTiles);
        emitStage(
            curPct,
            nextPct,
            QString("Tile %1 / %2 (%3px 1:1 crop) · %4").arg(i + 1).arg(nTiles).arg(tileSize).arg(activeBackend())
        );

        cv::Mat sub = imgRgb(cv::Rect(c.x0, c.y0, tw, th));
        cv::Mat paddedSub;
        if (th < tileSize || tw < tileSize) {
            // Reflect-101 matches BiRefNet-V2 training & infer_universal.py (zero black edge artifacts!)
            cv::copyMakeBorder(sub, paddedSub, 0, tileSize - th, 0, tileSize - tw, cv::BORDER_REFLECT_101);
        } else {
            paddedSub = sub;
        }

        cv::Mat tileLogits = runSinglePass(paddedSub, tileSize);
        if (tileLogits.empty() || m_cancelled.load()) return cv::Mat();

        cv::Rect roi(c.x0, c.y0, tw, th);
        cv::Rect tileRoi(0, 0, tw, th);
        cv::Mat gw = hann(tileRoi);
        cv::Mat weightedLogit;
        cv::multiply(tileLogits(tileRoi), gw, weightedLogit);
        accum(roi) += weightedLogit;
        weight(roi) += gw;
    }

    if (!waitIfPaused()) return cv::Mat();

    cv::max(weight, 1e-6f, weight);
    cv::Mat tLogit;
    cv::divide(accum, weight, tLogit);
    return tLogit;
}

cv::Mat BackgroundRemover::logitsToProb(const cv::Mat& logits) {
    cv::Mat prob;
    cv::min(cv::max(logits, -30.0f), 30.0f, prob);
    prob = -prob;
    cv::exp(prob, prob);
    prob += 1.0f;
    cv::divide(1.0f, prob, prob);
    return prob;
}

cv::Mat BackgroundRemover::fuseU3ConfGatedRibbon(
    const cv::Mat& gLogit, const cv::Mat& tLogit, int gSize, float gapPower
) {
    const int H = gLogit.rows;
    const int W = gLogit.cols;
    const double totalPx = static_cast<double>(H) * W;

    const double gFgFrac = cv::countNonZero(gLogit > 0.0f) / std::max(1.0, totalPx);
    const double tFgFrac = cv::countNonZero(tLogit > 0.0f) / std::max(1.0, totalPx);
    if (gFgFrac < 0.005 && tFgFrac >= 0.005) {
        return logitsToProb(tLogit);
    }

    const double gp = std::clamp(static_cast<double>(gapPower), 0.0, 1.0);
    const double ds = std::max(1.0, static_cast<double>(std::max(H, W)) / static_cast<double>(std::max(1, gSize)));
    constexpr int workMax = 1536;
    const double scale = std::min(1.0, static_cast<double>(workMax) / static_cast<double>(std::max(H, W)));

    cv::Mat gSmall;
    int wh = H, ww = W;
    if (scale < 1.0) {
        wh = std::max(1, static_cast<int>(std::lround(H * scale)));
        ww = std::max(1, static_cast<int>(std::lround(W * scale)));
        cv::resize(gLogit, gSmall, cv::Size(ww, wh), 0, 0, cv::INTER_LINEAR);
    } else {
        gSmall = gLogit;
    }

    cv::Mat gBin = (gSmall > 0.0f);
    cv::Mat k3 = cv::Mat::ones(3, 3, CV_8UC1);
    cv::Mat dil, ero;
    cv::dilate(gBin, dil, k3);
    cv::erode(gBin, ero, k3);
    cv::Mat zeroCross = (dil != ero);

    const double uncThr = (gp <= 0.35) ? 2.2 : (2.2 + 1.8 * ((gp - 0.35) / 0.65));
    cv::Mat absG;
    cv::absdiff(gSmall, cv::Scalar(0.0f), absG);
    cv::Mat uncertain;
    cv::bitwise_or(absG <= static_cast<float>(uncThr), zeroCross, uncertain);
    uncertain.convertTo(uncertain, CV_8UC1, 1.0 / 255.0);

    const double radMult = (gp <= 0.35) ? 4.0 : (4.0 + 1.0 * ((gp - 0.35) / 0.65));
    const int radNat = std::clamp(static_cast<int>(std::lround(radMult * ds)), 6, 26);
    const int radW = std::max(3, static_cast<int>(std::lround(radNat * scale))) | 1;
    cv::Mat kEll = cv::getStructuringElement(cv::MORPH_ELLIPSE, cv::Size(radW, radW));
    cv::Mat corridorU8, corridor;
    cv::dilate(uncertain, corridorU8, kEll);
    corridorU8.convertTo(corridor, CV_32FC1);

    const int kSm = std::max(5, (radW / 2) | 1);
    cv::Mat wS;
    cv::GaussianBlur(corridor, wS, cv::Size(kSm, kSm), 0);

    cv::Mat w;
    if (wh != H || ww != W) {
        cv::resize(wS, w, cv::Size(W, H), 0, 0, cv::INTER_LINEAR);
    } else {
        w = wS;
    }

    double minW = 0.15;
    double confThr = 3.2;
    if (gp <= 0.35) {
        const double t = gp / 0.35;
        minW = 0.04 + 0.11 * t;
        confThr = 2.4 + 0.8 * t;
    } else {
        const double t = (gp - 0.35) / 0.65;
        minW = 0.15 + 0.85 * t;
        confThr = 3.2 + 3.3 * t;
    }
    const float fMinW = static_cast<float>(minW);
    const float fOneMinusMinW = 1.0f - fMinW;
    const float fConfThr = static_cast<float>(confThr);

    cv::Mat fused(H, W, CV_32FC1);
    for (int y = 0; y < H; ++y) {
        const float* gRow = gLogit.ptr<float>(y);
        const float* tRow = tLogit.ptr<float>(y);
        const float* wRow = w.ptr<float>(y);
        float* fRow = fused.ptr<float>(y);
        for (int x = 0; x < W; ++x) {
            const float g = gRow[x];
            const float wx = std::clamp(wRow[x], 0.0f, 1.0f);
            const float arg = std::clamp(std::abs(g) - fConfThr, -20.0f, 20.0f);
            const float gUncert = 1.0f / (1.0f + std::exp(arg));
            const float wEff = std::clamp(wx * (fMinW + fOneMinusMinW * gUncert), 0.0f, 1.0f);
            fRow[x] = (1.0f - wEff) * g + wEff * tRow[x];
        }
    }

    return logitsToProb(fused);
}

cv::Mat BackgroundRemover::fuseCropFirst(const cv::Mat& gLogit, const cv::Mat& tLogit, int corridorPx) {
    const int H = gLogit.rows;
    const int W = gLogit.cols;
    const double totalPx = static_cast<double>(H) * W;

    const double gFgFrac = cv::countNonZero(gLogit > 0.0f) / std::max(1.0, totalPx);
    const double tFgFrac = cv::countNonZero(tLogit > 0.0f) / std::max(1.0, totalPx);
    if (gFgFrac < 0.005 && tFgFrac >= 0.005) {
        return logitsToProb(tLogit);
    }

    constexpr int workMax = 1024;
    const double scale = std::min(1.0, static_cast<double>(workMax) / static_cast<double>(std::max(H, W)));
    cv::Mat gSmall;
    int wh = H, ww = W;
    if (scale < 1.0) {
        wh = std::max(1, static_cast<int>(std::lround(H * scale)));
        ww = std::max(1, static_cast<int>(std::lround(W * scale)));
        cv::resize(gLogit, gSmall, cv::Size(ww, wh), 0, 0, cv::INTER_LINEAR);
    } else {
        gSmall = gLogit;
    }

    cv::Mat gBin = (gSmall > 0.0f);
    cv::Mat k3 = cv::Mat::ones(3, 3, CV_8UC1);
    cv::Mat dil, ero;
    cv::dilate(gBin, dil, k3);
    cv::erode(gBin, ero, k3);
    cv::Mat zeroCross = (dil != ero);

    cv::Mat absG;
    cv::absdiff(gSmall, cv::Scalar(0.0f), absG);
    cv::Mat uncertain;
    cv::bitwise_or(absG <= 2.5f, zeroCross, uncertain);
    uncertain.convertTo(uncertain, CV_8UC1, 1.0 / 255.0);

    const int effCorr = std::max(4, corridorPx);
    const int radW = std::max(3, static_cast<int>(std::lround(effCorr * 2.0 * scale))) | 1;
    cv::Mat bandU8, band;
    cv::dilate(uncertain, bandU8, cv::getStructuringElement(cv::MORPH_ELLIPSE, cv::Size(radW, radW)));
    bandU8.convertTo(band, CV_32FC1);

    const int kSm = std::max(5, (radW / 2) | 1);
    cv::Mat wS;
    cv::GaussianBlur(band, wS, cv::Size(kSm, kSm), 0);

    const int coreW = std::max(3, static_cast<int>(std::lround(std::max(2.0, effCorr * 0.5) * 2.0 * scale))) | 1;
    cv::Mat coreU8, core;
    cv::dilate(uncertain, coreU8, cv::getStructuringElement(cv::MORPH_ELLIPSE, cv::Size(coreW, coreW)));
    coreU8.convertTo(core, CV_32FC1);
    cv::max(wS, core, wS);

    cv::Mat w;
    if (wh != H || ww != W) {
        cv::resize(wS, w, cv::Size(W, H), 0, 0, cv::INTER_LINEAR);
    } else {
        w = wS;
    }
    cv::min(cv::max(w, 0.0f), 1.0f, w);

    cv::Mat fused;
    cv::Mat diff = tLogit - gLogit;
    cv::multiply(diff, w, fused);
    fused += gLogit;
    return logitsToProb(fused);
}

cv::Mat BackgroundRemover::decontaminateFgBlurFusion(const cv::Mat& rgbU8, const cv::Mat& alphaF32) {
    // Exact 2-pass BiRefNet foreground color decontamination (r=90, r=6) from infer_universal.py
    const int H = rgbU8.rows;
    const int W = rgbU8.cols;

    cv::Mat imgF32;
    rgbU8.convertTo(imgF32, CV_32FC3, 1.0 / 255.0);

    cv::Mat a;
    cv::min(cv::max(alphaF32, 0.0f), 1.0f, a);

    cv::Mat oneMinusA = 1.0f - a;
    cv::Mat imgA(H, W, CV_32FC3);
    cv::Mat imgInvA(H, W, CV_32FC3);
    cv::Mat ba, blurImgA, blurImgInvA;

    const int radii[2] = {90, 6};
    for (int r : radii) {
        const cv::Size k(r | 1, r | 1);
        cv::blur(a, ba, k);

        for (int y = 0; y < H; ++y) {
            const cv::Vec3f* iRow = imgF32.ptr<cv::Vec3f>(y);
            const float* aRow = a.ptr<float>(y);
            const float* iaRow = oneMinusA.ptr<float>(y);
            cv::Vec3f* pA = imgA.ptr<cv::Vec3f>(y);
            cv::Vec3f* pIA = imgInvA.ptr<cv::Vec3f>(y);
            for (int x = 0; x < W; ++x) {
                const float av = aRow[x];
                const float iav = iaRow[x];
                const cv::Vec3f& px = iRow[x];
                pA[x] = px * av;
                pIA[x] = px * iav;
            }
        }

        cv::blur(imgA, blurImgA, k);
        cv::blur(imgInvA, blurImgInvA, k);

        for (int y = 0; y < H; ++y) {
            cv::Vec3f* iRow = imgF32.ptr<cv::Vec3f>(y);
            const float* aRow = a.ptr<float>(y);
            const float* iaRow = oneMinusA.ptr<float>(y);
            const float* baRow = ba.ptr<float>(y);
            const cv::Vec3f* bfRow = blurImgA.ptr<cv::Vec3f>(y);
            const cv::Vec3f* bbRow = blurImgInvA.ptr<cv::Vec3f>(y);
            for (int x = 0; x < W; ++x) {
                const float av = aRow[x];
                const float iav = iaRow[x];
                const float invBa = 1.0f / (baRow[x] + 1e-5f);
                const float invBia = 1.0f / (1.0f - baRow[x] + 1e-5f);
                const cv::Vec3f bf = bfRow[x] * invBa;
                const cv::Vec3f bb = bbRow[x] * invBia;
                cv::Vec3f res = bf + av * (iRow[x] - av * bf - iav * bb);
                res[0] = std::clamp(res[0], 0.0f, 1.0f);
                res[1] = std::clamp(res[1], 0.0f, 1.0f);
                res[2] = std::clamp(res[2], 0.0f, 1.0f);
                iRow[x] = res;
            }
        }
    }

    cv::Mat outU8(H, W, CV_8UC3);
    for (int y = 0; y < H; ++y) {
        const cv::Vec3f* iRow = imgF32.ptr<cv::Vec3f>(y);
        cv::Vec3b* oRow = outU8.ptr<cv::Vec3b>(y);
        for (int x = 0; x < W; ++x) {
            oRow[x][0] = static_cast<uchar>(std::clamp(static_cast<int>(std::lround(iRow[x][0] * 255.0f)), 0, 255));
            oRow[x][1] = static_cast<uchar>(std::clamp(static_cast<int>(std::lround(iRow[x][1] * 255.0f)), 0, 255));
            oRow[x][2] = static_cast<uchar>(std::clamp(static_cast<int>(std::lround(iRow[x][2] * 255.0f)), 0, 255));
        }
    }
    return outU8;
}

cv::Mat BackgroundRemover::applyEdgeOnlyClean(const cv::Mat& prob, float eps) {
    if (eps <= 0.0f) {
        cv::Mat clamped;
        cv::min(cv::max(prob, 0.0f), 1.0f, clamped);
        return clamped;
    }

    cv::Mat hard = (prob > 0.5f);
    cv::Mat k5 = cv::Mat::ones(5, 5, CV_8UC1);
    cv::Mat dil, ero;
    cv::dilate(hard, dil, k5);
    cv::erode(hard, ero, k5);
    cv::Mat edgeRing = (dil != ero);

    cv::Mat result = prob.clone();
    const float highThresh = 1.0f - eps;
    for (int y = 0; y < result.rows; ++y) {
        const uchar* ringRow = edgeRing.ptr<uchar>(y);
        float* probRow = result.ptr<float>(y);
        for (int x = 0; x < result.cols; ++x) {
            float p = std::clamp(probRow[x], 0.0f, 1.0f);
            if (!ringRow[x]) {
                if (p <= eps) p = 0.0f;
                else if (p >= highThresh) p = 1.0f;
            }
            probRow[x] = p;
        }
    }
    return result;
}

cv::Mat BackgroundRemover::removeBackground(const cv::Mat& input, const Settings& settings) {
    if (input.empty()) return cv::Mat();

    resetControlFlags();
    emitStage(2, 6, "Initializing BiRefNet-V2 G4 Engine...");
    if (!waitIfPaused() || !loadModel(true)) {
        return cv::Mat();
    }

    try {
        cv::Mat rgb;
        if (input.channels() == 4) {
            cv::cvtColor(input, rgb, cv::COLOR_BGRA2RGB);
        } else if (input.channels() == 3) {
            cv::cvtColor(input, rgb, cv::COLOR_BGR2RGB);
        } else {
            cv::cvtColor(input, rgb, cv::COLOR_GRAY2RGB);
        }

        const int H = rgb.rows;
        const int W = rgb.cols;
        const Settings eff = resolveEffectiveSettings(W, H, settings);

        const bool runGlobal = (eff.mode != StitchMode::PureCrops);
        const bool runTiles = (eff.mode == StitchMode::PureCrops)
                           || (eff.mode != StitchMode::GlobalOnly && eff.enableTiling && std::max(H, W) > eff.tileSize);

        cv::Mat gLogit;
        cv::Mat tLogit;

        if (runGlobal && !runTiles) {
            gLogit = predictGlobalLogits(rgb, eff.globalSize, eff.ttaHFlip, 6, 86);
            if (gLogit.empty() || m_cancelled.load()) return cv::Mat();
        } else if (!runGlobal && runTiles) {
            tLogit = predictTiledLogits(rgb, eff.tileSize, eff.overlap, 6, 86);
            if (tLogit.empty() || m_cancelled.load()) return cv::Mat();
        } else {
            // Both Global (+ fast H-Flip TTA) and 1:1 Reflect-Padded Hann Tiles
            gLogit = predictGlobalLogits(rgb, eff.globalSize, eff.ttaHFlip, 6, 26);
            if (gLogit.empty() || m_cancelled.load()) return cv::Mat();

            try {
                tLogit = predictTiledLogits(rgb, eff.tileSize, eff.overlap, 32, 58);
                if (tLogit.empty() || m_cancelled.load()) return cv::Mat();
            } catch (const std::exception& e) {
                if (m_cancelled.load()) return cv::Mat();
                qWarning() << "Tiled pass memory fallback triggered, using Global pass:" << e.what();
                tLogit = cv::Mat();
            }
        }

        if (!waitIfPaused()) return cv::Mat();

        cv::Mat prob;
        if (eff.mode == StitchMode::PureCrops && !tLogit.empty()) {
            prob = logitsToProb(tLogit);
        } else if (tLogit.empty()) {
            prob = logitsToProb(gLogit);
        } else if (gLogit.empty()) {
            prob = logitsToProb(tLogit);
        } else if (eff.mode == StitchMode::CropFirst) {
            emitStage(90, 94, QString("Fusing Crop-First (%1px edge band)...").arg(eff.corridorPx));
            prob = fuseCropFirst(gLogit, tLogit, eff.corridorPx);
        } else {
            emitStage(90, 94, "Fusing U3 Confidence-Gated Physics Ribbon...");
            prob = fuseU3ConfGatedRibbon(gLogit, tLogit, eff.globalSize, eff.gapPower);
        }

        if (eff.deepCleanEps > 0.0f) {
            prob = applyEdgeOnlyClean(prob, eff.deepCleanEps);
        } else {
            cv::min(cv::max(prob, 0.0f), 1.0f, prob);
        }

        cv::Mat fgRgb = rgb;
        if (eff.decontaminate) {
            emitStage(94, 98, "Decontaminating semi-transparent hair edges...");
            fgRgb = decontaminateFgBlurFusion(rgb, prob);
        }

        cv::Mat output(H, W, CV_8UC4);
        for (int y = 0; y < H; ++y) {
            const cv::Vec3b* rgbRow = fgRgb.ptr<cv::Vec3b>(y);
            const float* probRow = prob.ptr<float>(y);
            cv::Vec4b* outRow = output.ptr<cv::Vec4b>(y);
            for (int x = 0; x < W; ++x) {
                int a = static_cast<int>(std::lround(probRow[x] * 255.0f));
                outRow[x][0] = rgbRow[x][2]; // B
                outRow[x][1] = rgbRow[x][1]; // G
                outRow[x][2] = rgbRow[x][0]; // R
                outRow[x][3] = static_cast<uchar>(std::clamp(a, 0, 255));
            }
        }

        emitStage(100, 100, "Done");
        // Keep CUDA session warm across consecutive images for ~0.5s/0.77s passes!
        return output;
    } catch (const Ort::Exception& e) {
        if (m_cancelled.load()) {
            return cv::Mat();
        }
        QString msg = QString("ONNX Runtime error during BiRefNet-V2 G4 removal: %1").arg(e.what());
        qDebug() << msg;
        m_lastError = msg;
        emit error(msg);
        unloadModel();
        return cv::Mat();
    } catch (const std::exception& e) {
        if (m_cancelled.load()) {
            return cv::Mat();
        }
        QString msg = QString("Error during BiRefNet-V2 G4 removal: %1").arg(e.what());
        qDebug() << msg;
        m_lastError = msg;
        emit error(msg);
        unloadModel();
        return cv::Mat();
    }
}
