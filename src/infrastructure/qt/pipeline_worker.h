#pragma once
#include "application/passage_pipeline.h"
#include "domain/ports.h"

#include <QImage>
#include <QMetaType>
#include <QObject>
#include <QVector>

#include <deque>
#include <functional>
#include <memory>
#include <mutex>

namespace vpr::qt {

// Runs the pipeline on its own thread. For a live camera it keeps only the newest frame: when processing
// is slower than the camera, old frames are dropped instead of building up delay. The tracker predicts
// by time, so most vehicles survive the gaps, but a fast one can pass unseen. For a source that can wait
// (a file) it keeps every frame, and asks the source to wait when a few are queued.
class PipelineWorker final : public QObject {
    Q_OBJECT
public:
    // Called on the worker thread, because model sessions and database connections belong there.
    using Factory = std::function<PassagePipeline::Dependencies()>;

    PipelineWorker(Factory factory, PlateFormatRegistry formats, PipelineConfig config, bool keepEveryFrame = false);
    ~PipelineWorker() override;

    void submit(const Frame& frame);  // thread safe

public slots:
    void initialize();
    void setLine(double ax, double ay, double bx, double by);
    void setMinReadingConfidence(double confidence);
    void setCameraAngle(double degrees);  // for the speed, 0 turns it off
    void finish();
    void shutdown();  // releases sessions and connections on the thread that created them

signals:
    void frameProcessed(const QImage& image, const QVector<vpr::Track>& tracks,
                        const vpr::PassageCounters& counters, qint64 droppedFrames);
    void passage(const vpr::PassageEvent& event);
    void countersChanged(const vpr::PassageCounters& counters);
    void waitRequested(bool waiting);  // only with keepEveryFrame, see IFrameSource::setWaiting
    void failed(const QString& message);
    void finished();

private:
    void processNext();

    Factory m_factory;
    PlateFormatRegistry m_formats;
    PipelineConfig m_config;
    bool m_keepEveryFrame = false;
    std::unique_ptr<PassagePipeline> m_pipeline;

    std::mutex m_mutex;
    std::deque<Frame> m_waiting;
    bool m_sourceWaits = false;
    bool m_scheduled = false;
    qint64 m_dropped = 0;
};

} // namespace vpr::qt

Q_DECLARE_METATYPE(vpr::Track)
Q_DECLARE_METATYPE(vpr::PassageCounters)
Q_DECLARE_METATYPE(vpr::PassageEvent)
