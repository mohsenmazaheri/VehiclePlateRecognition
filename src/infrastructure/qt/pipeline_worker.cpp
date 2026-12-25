#include "pipeline_worker.h"

#include "qt_image.h"

#include <exception>
#include <optional>

namespace vpr::qt {

namespace {

// A waiting frame of a road camera takes about 7 MB, so the queue is short. The player still delivers a
// frame or two after it is asked to wait, and those are kept as well.
constexpr std::size_t kFullQueue = 4;
constexpr std::size_t kLowQueue = 1;

// Forwards to the configured sink and notifies the UI.
class TeeSink final : public IPassageSink {
public:
    TeeSink(std::shared_ptr<IPassageSink> next, PipelineWorker* worker) : m_next(std::move(next)), m_worker(worker) {}

    void onPassage(const PassageEvent& event) override
    {
        emit m_worker->passage(event);  // the display first, writing photos takes longer
        m_next->onPassage(event);
    }

private:
    std::shared_ptr<IPassageSink> m_next;
    PipelineWorker* m_worker;
};

} // namespace

PipelineWorker::PipelineWorker(Factory factory, PlateFormatRegistry formats, PipelineConfig config, bool keepEveryFrame)
    : m_factory(std::move(factory)), m_formats(std::move(formats)), m_config(config), m_keepEveryFrame(keepEveryFrame)
{
    qRegisterMetaType<vpr::Track>();
    qRegisterMetaType<QVector<vpr::Track>>();
    qRegisterMetaType<vpr::PassageCounters>();
    qRegisterMetaType<vpr::PassageEvent>();
}

PipelineWorker::~PipelineWorker() = default;

void PipelineWorker::initialize()
{
    PassagePipeline::Dependencies deps = m_factory();
    deps.sink = std::make_shared<TeeSink>(deps.sink, this);
    m_pipeline = std::make_unique<PassagePipeline>(std::move(deps), m_formats, m_config);
}

void PipelineWorker::submit(const Frame& frame)
{
    bool ask = false;
    {
        std::lock_guard lock(m_mutex);
        if (!m_keepEveryFrame && !m_waiting.empty()) {
            m_waiting.clear();
            ++m_dropped;
        }
        m_waiting.push_back(frame);
        if (m_keepEveryFrame && !m_sourceWaits && m_waiting.size() >= kFullQueue)
            ask = m_sourceWaits = true;
        if (!m_scheduled) {
            m_scheduled = true;
            QMetaObject::invokeMethod(this, &PipelineWorker::processNext, Qt::QueuedConnection);
        }
    }
    if (ask)
        emit waitRequested(true);
}

void PipelineWorker::processNext()
{
    std::optional<Frame> frame;
    qint64 dropped = 0;
    bool resume = false;
    {
        std::lock_guard lock(m_mutex);
        if (!m_waiting.empty()) {
            frame = std::move(m_waiting.front());
            m_waiting.pop_front();
        }
        // One frame per event, so that a line or threshold change gets its turn in between.
        m_scheduled = !m_waiting.empty();
        if (m_scheduled)
            QMetaObject::invokeMethod(this, &PipelineWorker::processNext, Qt::QueuedConnection);
        if (m_sourceWaits && m_waiting.size() <= kLowQueue) {
            m_sourceWaits = false;
            resume = true;
        }
        dropped = m_dropped;
    }
    if (resume)
        emit waitRequested(false);
    if (!frame || !m_pipeline)
        return;

    TrackUpdate update;
    try {
        update = m_pipeline->process(*frame);
    } catch (const std::exception& error) {
        emit failed(QString::fromUtf8(error.what()));
        return;
    }
    emit frameProcessed(toQImage(frame->image),
                        QVector<vpr::Track>(update.active.begin(), update.active.end()),
                        m_pipeline->counters(), dropped);
}

void PipelineWorker::setLine(double ax, double ay, double bx, double by)
{
    m_config.line = CountingLine{{ax, ay}, {bx, by}};
    if (m_pipeline)
        m_pipeline->setLine(m_config.line);
}

void PipelineWorker::setMinReadingConfidence(double confidence)
{
    m_config.minReadingConfidence = static_cast<float>(confidence);
    if (m_pipeline)
        m_pipeline->setMinReadingConfidence(m_config.minReadingConfidence);
}

void PipelineWorker::setCameraAngle(double degrees)
{
    m_config.speed.cameraAngleDegrees = degrees;
    if (m_pipeline)
        m_pipeline->setCameraAngle(degrees);
}

void PipelineWorker::finish()
{
    for (;;) {
        {
            std::lock_guard lock(m_mutex);
            if (m_waiting.empty())
                break;
        }
        processNext();
    }
    if (m_pipeline) {
        m_pipeline->flush();
        emit countersChanged(m_pipeline->counters());
    }
    emit finished();
}

void PipelineWorker::shutdown()
{
    m_pipeline.reset();
}

} // namespace vpr::qt
