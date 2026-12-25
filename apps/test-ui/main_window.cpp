#include "main_window.h"

#include "application/combined_plate_reader.h"
#include "domain/plate_format.h"
#include "image_box.h"
#include "infrastructure/qt/evidence_sink.h"
#include "infrastructure/qt/media_frame_sources.h"
#include "infrastructure/qt/qt_image.h"
#include "infrastructure/qt/sqlite_passage_repository.h"
#include "infrastructure/qt/synthetic_frame_source.h"
#include "infrastructure/tracking/byte_tracker.h"
#include "language.h"
#include "simulation/synthetic_scene.h"
#include "video_view.h"

#ifdef VPR_HAS_ONNX
#include "infrastructure/onnx/plate_models.h"
#include "infrastructure/onnx/vehicle_attributes.h"
#include "infrastructure/onnx/yolox_detector.h"
#endif

#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QDebug>
#include <QDir>
#include <QEvent>
#include <QFile>
#include <QFileDialog>
#include <QHeaderView>
#include <QInputDialog>
#include <QLabel>
#include <QLineEdit>
#include <QLocale>
#include <QPushButton>
#include <QSplitter>
#include <QStandardPaths>
#include <QStatusBar>
#include <QTableWidget>
#include <QSettings>
#include <QToolBar>
#include <QVBoxLayout>

using namespace vpr;

namespace {

constexpr qint64 kRetentionMs = 30LL * 24 * 60 * 60 * 1000;

// Stand ins for models that are missing or not trained yet.
class NoVehicleDetector final : public IVehicleDetector {
public:
    std::vector<Detection> detect(const Image&) override { return {}; }
};
class NoPlateDetector final : public IPlateDetector {
public:
    std::vector<Detection> detect(const Image&) override { return {}; }
};
class NoPlateReader final : public IPlateReader {
public:
    std::optional<PlateReading> read(const Image&) override { return std::nullopt; }
};

// Keeps the wall clock in the database, because file timestamps start at zero on every run.
class StoreSink final : public IPassageSink {
public:
    StoreSink(const QString& database, const QString& evidence) : m_evidence(evidence), m_repository(database, evidence) {}

    void onPassage(const PassageEvent& source) override
    {
        PassageEvent event = source;
        event.timestampMs = QDateTime::currentMSecsSinceEpoch();
        m_evidence.onPassage(event);
        m_repository.onPassage(event);
    }

private:
    qt::EvidenceSink m_evidence;
    qt::SqlitePassageRepository m_repository;
};

// A plate reads left to right in every language. Without this mark a right to left window shows
// "777 OQ 01" as "OQ 01 777".
// Plates read left to right in every language. A Persian letter is also fenced with left to right
// marks, or it pulls the digits around it into right to left order: "12ت34567" would show as
// "1234567ت". Texts in a plate format already carry these marks, raw unknown texts do not.
QString leftToRight(const QString& text)
{
    if (text.isEmpty())
        return text;
    QString out(QChar(0x202A));
    for (const QChar c : text) {
        const bool rightToLeft = c.direction() == QChar::DirR || c.direction() == QChar::DirAL;
        if (rightToLeft)
            out += QChar(0x200E);
        out += c;
        if (rightToLeft)
            out += QChar(0x200E);
    }
    return out + QChar(0x202C);
}

// A whole reading below the reading threshold is not trusted, but its characters that reach it are kept in
// their places. 0.75 by default so dirty plates give more characters (user's choice, 20 Dec 2026, 0.9
// before). The user can change it in the toolbar, also while a source runs, and it is saved.
constexpr double kDefaultReadingThreshold = 0.75;
const QString kThresholdKey = QStringLiteral("readingThreshold");

// The speed is off until it is asked for, because it needs the view angle of the camera. 36 degrees is the
// angle found for the phone videos from Yerevan; every other camera has its own.
constexpr double kDefaultCameraAngle = 36.0;
const QString kSpeedKey = QStringLiteral("speed");
const QString kCameraAngleKey = QStringLiteral("cameraAngle");

constexpr int kVehicleColumn = 4;
constexpr int kSpeedColumn = 5;
constexpr int kStatusColumn = 6;

QSettings settings()
{
    return QSettings(QStringLiteral("VehiclePlateRecognition"), QStringLiteral("test-ui"));
}

QString statusText(PassageStatus status)
{
    switch (status) {
    case PassageStatus::Read: return MainWindow::tr("Read");
    case PassageStatus::UnknownFormat: return MainWindow::tr("Unknown format");
    case PassageStatus::NotVisible: return MainWindow::tr("No plate read");
    case PassageStatus::PartlyRead: return MainWindow::tr("Partly read");
    }
    return {};
}

QString speedText(const std::optional<double>& kmh)
{
    return kmh ? MainWindow::tr("%L1 km/h").arg(qRound(*kmh)) : QString();
}

QString kindText(PlateKind kind)
{
    switch (kind) {
    case PlateKind::Undetermined: return {};
    case PlateKind::Private: return MainWindow::tr("Private", "type of plate");
    case PlateKind::Public: return MainWindow::tr("Public", "type of plate: buses, trucks and other public or commercial vehicles");
    case PlateKind::Taxi: return MainWindow::tr("Taxi", "type of plate");
    }
    return {};
}

QString vehicleTypeText(VehicleType type)
{
    switch (type) {
    case VehicleType::Undetermined: return {};
    case VehicleType::Light: return MainWindow::tr("Light", "type of vehicle: cars, vans, pickups and motorcycles");
    case VehicleType::Heavy: return MainWindow::tr("Heavy", "type of vehicle: trucks and buses");
    }
    return {};
}

QString vehicleColourText(VehicleColour colour)
{
    switch (colour) {
    case VehicleColour::Undetermined: return {};
    case VehicleColour::White: return MainWindow::tr("White", "colour of vehicle");
    case VehicleColour::Gray: return MainWindow::tr("Gray", "colour of vehicle, silver too");
    case VehicleColour::Yellow: return MainWindow::tr("Yellow", "colour of vehicle");
    case VehicleColour::Red: return MainWindow::tr("Red", "colour of vehicle");
    case VehicleColour::Green: return MainWindow::tr("Green", "colour of vehicle");
    case VehicleColour::Blue: return MainWindow::tr("Blue", "colour of vehicle");
    case VehicleColour::Black: return MainWindow::tr("Black", "colour of vehicle");
    }
    return {};
}

// "Light, White". What is undetermined is left out.
QString vehicleText(VehicleType type, VehicleColour colour)
{
    QStringList parts{vehicleTypeText(type), vehicleColourText(colour)};
    parts.removeAll(QString());
    return parts.join(MainWindow::tr(", ", "between the type and the colour of a vehicle"));
}

#ifdef VPR_HAS_ONNX
// VPR_MODELS, or a models folder next to the program or in any folder above it. Build folders made by
// IDEs, such as build/Desktop_Qt_..._Debug/apps/test-ui, sit at different depths below the project.
QString findModel(const QString& fileName)
{
    QStringList folders;
    if (qEnvironmentVariableIsSet("VPR_MODELS"))
        folders << qEnvironmentVariable("VPR_MODELS");
    for (QDir folder(QCoreApplication::applicationDirPath());;) {
        folders << folder.filePath(QStringLiteral("models"));
        if (!folder.cdUp())
            break;
    }
    for (const QString& folder : std::as_const(folders)) {
        const QString path = QDir(folder).filePath(fileName);
        if (QFile::exists(path))
            return QDir::cleanPath(path);
    }
    return {};
}
#endif

} // namespace

MainWindow::MainWindow(Language& language, const QString& dataDirectory, QWidget* parent)
    : QMainWindow(parent), m_language(language)
{
    resize(1200, 680);

    m_dataDirectory = dataDirectory.isEmpty()
                          ? QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation)
                          : dataDirectory;
    // The demo has its own store, so that its scripted plates never mix with real results.
    const auto openStore = [](const QString& folder) {
        const QString evidence = QDir(folder).filePath(QStringLiteral("evidence"));
        QDir().mkpath(evidence);
        auto store = std::make_unique<qt::SqlitePassageRepository>(QDir(folder).filePath(QStringLiteral("passages.db")),
                                                                   evidence);
        store->purgeOlderThan(QDateTime::currentMSecsSinceEpoch() - kRetentionMs);
        return store;
    };
    m_repository = openStore(m_dataDirectory);
    m_demoRepository = openStore(QDir(m_dataDirectory).filePath(QStringLiteral("demo")));

    // Item texts are set in retranslate(), only the number of items is fixed here.
    m_toolbar = addToolBar(QString());
    m_toolbar->setMovable(false);
    m_sourceBox = new QComboBox(this);
    for (int i = 0; i < 4; ++i)
        m_sourceBox->addItem(QString());
    m_toolbar->addWidget(m_sourceBox);
    m_countryBox = new QComboBox(this);
    // One country at a time: a vehicle that enters either country from abroad gets a temporary plate of
    // that country, so its roads carry one kind of plate. Armenia is first and the default.
    for (int i = 0; i < 2; ++i)
        m_countryBox->addItem(QString());
    m_toolbar->addWidget(m_countryBox);
    m_thresholdBox = new QDoubleSpinBox(this);
    m_thresholdBox->setRange(0.30, 0.99);
    m_thresholdBox->setSingleStep(0.05);
    m_thresholdBox->setDecimals(2);
    m_thresholdBox->setValue(settings().value(kThresholdKey, kDefaultReadingThreshold).toDouble());
    m_toolbar->addWidget(m_thresholdBox);
    m_speedBox = new QCheckBox(this);
    m_speedBox->setChecked(settings().value(kSpeedKey, false).toBool());
    m_toolbar->addWidget(m_speedBox);
    m_angleBox = new QDoubleSpinBox(this);
    m_angleBox->setRange(2.0, 120.0);
    m_angleBox->setDecimals(1);
    m_angleBox->setSuffix(QStringLiteral("°"));
    m_angleBox->setValue(settings().value(kCameraAngleKey, kDefaultCameraAngle).toDouble());
    m_toolbar->addWidget(m_angleBox);
    m_startButton = new QPushButton(this);
    m_stopButton = new QPushButton(this);
    m_stopButton->setEnabled(false);
    m_toolbar->addWidget(m_startButton);
    m_toolbar->addWidget(m_stopButton);
    auto* gap = new QWidget(this);
    gap->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
    m_toolbar->addWidget(gap);
    m_languageBox = new QComboBox(this);
    for (const Language::Option& option : Language::available()) {
        m_languageBox->addItem(option.nativeName, option.code);
        if (option.code == m_language.current())
            m_languageBox->setCurrentIndex(m_languageBox->count() - 1);
    }
    m_toolbar->addWidget(m_languageBox);

    m_view = new VideoView(this);
    m_plateText = new QLabel(this);
    QFont plateFont = m_plateText->font();
    plateFont.setPointSizeF(plateFont.pointSizeF() * 1.8);
    plateFont.setBold(true);
    m_plateText->setFont(plateFont);
    m_plateText->setAlignment(Qt::AlignCenter);
    m_plateText->setTextInteractionFlags(Qt::TextSelectableByMouse);
    m_vehicleText = new QLabel(this);
    QFont vehicleFont = m_vehicleText->font();
    vehicleFont.setPointSizeF(vehicleFont.pointSizeF() * 1.3);
    m_vehicleText->setFont(vehicleFont);
    m_vehicleText->setAlignment(Qt::AlignCenter);
    m_platePhoto = new ImageBox(QString(), this);
    m_platePhoto->setFixedHeight(70);
    m_vehiclePhoto = new ImageBox(QString(), this);
    m_vehiclePhoto->setMinimumHeight(200);
    m_search = new QLineEdit(this);
    m_search->setClearButtonEnabled(true);
    m_table = new QTableWidget(0, 7, this);
    m_table->horizontalHeader()->setSectionResizeMode(QHeaderView::ResizeToContents);
    m_table->horizontalHeader()->setStretchLastSection(true);  // the plate is always shown whole
    m_table->setSelectionBehavior(QAbstractItemView::SelectRows);
    m_table->setSelectionMode(QAbstractItemView::SingleSelection);
    m_table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    m_table->verticalHeader()->hide();
    m_counters = new QLabel(this);
    m_counters->setWordWrap(true);

    auto* side = new QWidget(this);
    auto* sideLayout = new QVBoxLayout(side);
    sideLayout->addWidget(m_plateText);
    sideLayout->addWidget(m_vehicleText);
    sideLayout->addWidget(m_platePhoto);
    sideLayout->addWidget(m_vehiclePhoto, 2);
    sideLayout->addWidget(m_search);
    sideLayout->addWidget(m_table, 3);
    sideLayout->addWidget(m_counters);

    auto* splitter = new QSplitter(this);
    splitter->addWidget(m_view);
    splitter->addWidget(side);
    splitter->setStretchFactor(0, 3);
    splitter->setStretchFactor(1, 2);
    splitter->setSizes({720, 480});  // wide enough for every column of the table
    setCentralWidget(splitter);

    connect(m_startButton, &QPushButton::clicked, this, &MainWindow::start);
    connect(m_stopButton, &QPushButton::clicked, this, &MainWindow::stop);
    connect(m_search, &QLineEdit::textChanged, this, &MainWindow::showRows);
    connect(m_sourceBox, &QComboBox::currentIndexChanged, this, [this]() {
        if (searching())
            showRows();
    });
    connect(m_table, &QTableWidget::itemSelectionChanged, this, &MainWindow::showSelectedPassage);
    connect(m_thresholdBox, &QDoubleSpinBox::valueChanged, this, &MainWindow::applyReadingThreshold);
    connect(m_speedBox, &QCheckBox::toggled, this, [this](bool on) {
        settings().setValue(kSpeedKey, on);
        applySpeed();
    });
    connect(m_angleBox, &QDoubleSpinBox::valueChanged, this, [this](double degrees) {
        settings().setValue(kCameraAngleKey, degrees);
        applySpeed();
    });
    // The translators send QEvent::LanguageChange, which reaches changeEvent() below.
    connect(m_languageBox, &QComboBox::currentIndexChanged, this,
            [this](int index) { m_language.apply(m_languageBox->itemData(index).toString()); });

    m_status = [] { return tr("Ready. Drag either end of the yellow line to move it."); };
    retranslate();
    applySpeed();
    clearRun();  // the list shows this run only, stored passages are reached through search
}

MainWindow::~MainWindow()
{
    stop();
}

void MainWindow::changeEvent(QEvent* event)
{
    if (event->type() == QEvent::LanguageChange)
        retranslate();
    QMainWindow::changeEvent(event);
}

void MainWindow::retranslate()
{
    setWindowTitle(tr("Vehicle Plate Recognition: test tool"));
    m_toolbar->setWindowTitle(tr("Source"));
    m_sourceBox->setItemText(0, tr("Synthetic demo"));
    m_sourceBox->setItemText(1, tr("Video file..."));
    m_sourceBox->setItemText(2, tr("Camera"));
    m_sourceBox->setItemText(3, tr("Stream URL (RTSP)..."));
    m_countryBox->setItemText(0, tr("Plates: Armenia"));
    m_countryBox->setItemText(1, tr("Plates: Iran"));
    m_countryBox->setToolTip(tr("Only plates of this country are accepted as read. Others are listed as unknown format. "
                                "Stop the source to change the country."));
    m_languageBox->setToolTip(tr("Language"));
    m_thresholdBox->setPrefix(tr("Reading threshold: "));
    m_thresholdBox->setToolTip(tr("A plate is read in full only when every character is at least this sure. Characters below it "
                                  "are shown as ? in their places. Lower reads more of dirty plates but makes more mistakes. "
                                  "A change applies at once, also while a video runs."));
    m_speedBox->setText(tr("Speed"));
    m_speedBox->setToolTip(tr("Shows the approximate speed of each vehicle, from the size and movement of its plate. "
                              "It needs the right camera angle and is not for speed enforcement."));
    m_angleBox->setPrefix(tr("Camera angle: "));
    m_angleBox->setToolTip(tr("How wide the camera sees, from the left to the right edge of the picture. It follows from the lens: "
                              "a long lens has a small angle. If you know the true speed of one vehicle, change the angle until "
                              "it is shown: a smaller angle gives a higher speed. A change applies from the next vehicle."));
    m_startButton->setText(tr("Start"));
    m_stopButton->setText(tr("Stop"));
    m_platePhoto->setPlaceholder(tr("Plate photo"));
    m_vehiclePhoto->setPlaceholder(tr("Vehicle photo appears when a vehicle crosses the line"));
    m_search->setPlaceholderText(tr("Search stored plates"));
    m_table->setHorizontalHeaderLabels({tr("Time"), tr("Plate"), tr("Country"), tr("Type"), tr("Vehicle"), tr("Speed"), tr("Status")});

    if (m_shown) {
        const ShownPassage shown = *m_shown;  // showPassage() replaces m_shown
        showPassage(shown);
    } else {
        m_plateText->setText(tr("No passage yet"));
        m_vehicleText->clear();
        m_vehiclePhoto->clear();
        m_platePhoto->clear();
    }
    showRows();
    showCounters(m_counterValues);
    setStatus(m_status);
}

void MainWindow::start()
{
    stop();

    const int choice = m_sourceBox->currentIndex();
    const auto scene = sim::SyntheticScene::demoOf(iranSelected() ? "IR" : "AM");
    const bool demo = demoSelected();
    m_demoRun = demo;
    std::unique_ptr<IFrameSource> source;

    if (demo) {
        source = std::make_unique<qt::SyntheticFrameSource>(scene);
    } else if (choice == 1) {
        const QString path = !m_presetVideo.isEmpty()
                                 ? m_presetVideo
                                 : QFileDialog::getOpenFileName(this, tr("Open video"), {},
                                                                tr("Video (*.mp4 *.mov *.mkv *.avi);;All files (*)"));
        m_presetVideo.clear();
        if (path.isEmpty())
            return;
        source = std::make_unique<qt::MediaUrlFrameSource>(QUrl::fromLocalFile(path));
    } else if (choice == 2) {
        source = std::make_unique<qt::CameraFrameSource>();
    } else {
        const QString url = QInputDialog::getText(this, tr("Stream URL"), tr("Address, for example rtsp://host/stream"));
        if (url.isEmpty())
            return;
        source = std::make_unique<qt::MediaUrlFrameSource>(QUrl(url));
    }

    m_detectorStatus = demo ? Text([] { return QString(); }) : prepareDetectors();
    const std::shared_ptr<IVehicleDetector> vehicleDetector = m_vehicleDetector;
    const std::shared_ptr<IPlateDetector> plateDetector = m_plateDetector;
    const std::shared_ptr<IVehicleClassifier> vehicleClassifier = m_vehicleClassifier;
    const std::shared_ptr<IPlateReader> plateReader = iranSelected() ? m_persianReader : m_latinReader;

    const QDir store(demo ? QDir(m_dataDirectory).filePath(QStringLiteral("demo")) : m_dataDirectory);
    const QString database = store.filePath(QStringLiteral("passages.db"));
    const QString evidence = store.filePath(QStringLiteral("evidence"));
    const qt::PipelineWorker::Factory factory = [=]() -> PassagePipeline::Dependencies {
        PassagePipeline::Dependencies deps;
        if (demo) {
            deps.vehicleDetector = std::make_shared<sim::SimVehicleDetector>(scene);
            deps.plateDetector = std::make_shared<sim::SimPlateDetector>(scene);
            deps.plateReader = std::make_shared<sim::SimPlateReader>(scene);
            deps.vehicleClassifier = std::make_shared<sim::SimVehicleClassifier>(scene);
        } else {
            deps.vehicleDetector = vehicleDetector ? vehicleDetector : std::make_shared<NoVehicleDetector>();
            deps.plateDetector = plateDetector ? plateDetector : std::make_shared<NoPlateDetector>();
            deps.plateReader = plateReader ? plateReader : std::make_shared<NoPlateReader>();
            deps.vehicleClassifier = vehicleClassifier;
        }
        deps.tracker = std::make_shared<ByteTracker>();
        deps.sink = std::make_shared<StoreSink>(database, evidence);
        return deps;
    };

    PipelineConfig config;
    config.reportWhenRead = true;  // show a passage as soon as the vehicle reaches the line
    if (!demo) {
        config.readEveryNFrames = 2;
        config.maxPlateReadsPerFrame = 1;
        config.minReadingConfidence = static_cast<float>(m_thresholdBox->value());
    }
    config.speed.cameraAngleDegrees = cameraAngle();
    config.line = CountingLine{{m_view->lineA().x(), m_view->lineA().y()}, {m_view->lineB().x(), m_view->lineB().y()}};
    clearRun();
    m_worker = std::make_unique<qt::PipelineWorker>(factory, selectedFormats(), config, source->canWait());
    m_worker->moveToThread(&m_thread);
    m_thread.start();
    QMetaObject::invokeMethod(m_worker.get(), &qt::PipelineWorker::initialize, Qt::BlockingQueuedConnection);

    connect(m_view, &VideoView::lineChanged, m_worker.get(), &qt::PipelineWorker::setLine);
    connect(m_worker.get(), &qt::PipelineWorker::frameProcessed, this,
            [this](const QImage& image, const QVector<Track>& tracks, const PassageCounters& counters, qint64 dropped) {
                m_view->showFrame(image, tracks);
                m_dropped = dropped;
                showCounters(counters);
            });
    connect(m_worker.get(), &qt::PipelineWorker::waitRequested, this, [this](bool waiting) {
        if (m_source)
            m_source->setWaiting(waiting);
    });
    connect(m_worker.get(), &qt::PipelineWorker::countersChanged, this, &MainWindow::showCounters);
    connect(m_worker.get(), &qt::PipelineWorker::passage, this, &MainWindow::addPassage);
    connect(m_worker.get(), &qt::PipelineWorker::failed, this, [this](const QString& message) {
        setStatus([message] { return tr("Processing error: %1").arg(message); });
    });
    connect(m_worker.get(), &qt::PipelineWorker::finished, this, [this]() {
        setStatus([detector = m_detectorStatus] { return tr("Source finished. %1").arg(detector()); });
        qInfo().noquote() << "Source finished:" << m_counters->text();
        emit sourceFinished();
    });

    m_source = std::move(source);
    qt::PipelineWorker* worker = m_worker.get();
    m_source->start([worker](const Frame& frame) { worker->submit(frame); },
                    [this](const std::string& message) {
                        const QString text = QString::fromStdString(message);
                        QMetaObject::invokeMethod(
                            this, [this, text]() { setStatus([text] { return tr("Source error: %1").arg(text); }); },
                            Qt::QueuedConnection);
                    },
                    [worker]() { QMetaObject::invokeMethod(worker, &qt::PipelineWorker::finish, Qt::QueuedConnection); });

    m_startButton->setEnabled(false);
    m_stopButton->setEnabled(true);
    m_countryBox->setEnabled(false);
    if (demo)
        setStatus([] {
            return tr("Synthetic demo: scripted plates, kept apart from real results. It shows no real accuracy.");
        });
    else
        setStatus(m_detectorStatus);
}

void MainWindow::startVideo(const QString& path)
{
    m_presetVideo = path;
    m_sourceBox->setCurrentIndex(1);
    start();
}

MainWindow::Text MainWindow::prepareDetectors()
{
#ifdef VPR_HAS_ONNX
    if (!m_vehicleDetector) {
        const QString model = findModel(QStringLiteral("yolox_s.onnx"));
        if (model.isEmpty())
            return [] { return tr("No vehicle model found, so no vehicles are detected. Run scripts/fetch-dependencies.sh."); };
        try {
            auto detector = std::make_shared<YoloxVehicleDetector>(model.toStdWString());
            m_executionProvider = QString::fromStdString(detector->executionProvider());
            m_vehicleDetector = std::move(detector);
        } catch (const std::exception& error) {
            const QString reason = QString::fromUtf8(error.what());
            return [reason] { return tr("Vehicle model failed to load, so no vehicles are detected: %1").arg(reason); };
        }
    }
    if (!m_vehicleClassifier) {
        // Optional: without it, or with a file that does not load, only type and colour are missing.
        const QString model = findModel(QStringLiteral("vehicle-attributes-recognition-barrier-0042.onnx"));
        try {
            if (!model.isEmpty())
                m_vehicleClassifier = std::make_shared<VehicleAttributesClassifier>(model.toStdWString());
        } catch (const std::exception& error) {
            qWarning().noquote() << "No vehicle type and colour:" << error.what();
        }
    }
    const auto vehicles = [provider = m_executionProvider, looks = m_vehicleClassifier != nullptr] {
        const QString detector = tr("YOLOX-S on %1").arg(provider);
        return looks ? detector : tr("%1, without type and colour because that model is missing").arg(detector);
    };
    const bool iran = iranSelected();
    std::shared_ptr<IPlateReader>& plateReader = iran ? m_persianReader : m_latinReader;
    try {
        if (!m_plateDetector) {
            const QString detector = findModel(QStringLiteral("yolo-v9-t-640-license-plates-end2end.onnx"));
            if (!detector.isEmpty())
                m_plateDetector = std::make_shared<YoloV9PlateDetector>(detector.toStdWString());
        }
        if (!plateReader)
            plateReader = iran ? loadPersianReader() : loadLatinReader();
    } catch (const std::exception& error) {
        const QString reason = QString::fromUtf8(error.what());
        return [vehicles, reason] {
            return tr("Vehicles: %1. Plate models failed to load, so no plate is read: %2").arg(vehicles(), reason);
        };
    }
    if (!m_plateDetector || !plateReader) {
        return [vehicles] {
            return tr("Vehicles: %1. Plate models not found, so no plate is read. Run scripts/fetch-dependencies.sh.")
                .arg(vehicles());
        };
    }
    const auto country = [iran] { return iran ? tr("Plates: Iran") : tr("Plates: Armenia"); };
    if (iran ? m_twoPersianReaders : m_twoLatinReaders) {
        return [vehicles, country] {
            return tr("Vehicles: %1. %2, trial models, two readers together.").arg(vehicles(), country());
        };
    }
    return [vehicles, country] {
        return tr("Vehicles: %1. %2, trial models, one reader. The second one was not found. Run scripts/fetch-dependencies.sh.")
            .arg(vehicles(), country());
    };
#else
    return [] { return tr("Built without ONNX Runtime, so no vehicles are detected. Run scripts/fetch-dependencies.sh and rebuild."); };
#endif
}

#ifdef VPR_HAS_ONNX
std::shared_ptr<IPlateReader> MainWindow::loadLatinReader()
{
    const QString reader = findModel(QStringLiteral("cct_s_v2_global.onnx"));
    const QString config = findModel(QStringLiteral("cct_s_v2_global_plate_config.yaml"));
    if (reader.isEmpty() || config.isEmpty())
        return nullptr;
    std::vector<std::shared_ptr<IPlateReader>> readers{
        std::make_shared<SlotPlateReader>(reader.toStdWString(), config.toStdWString())};
    // The second reader is optional: without it the first one reads alone.
    const QString second = findModel(QStringLiteral("cct_s_v1_global.onnx"));
    const QString secondConfig = findModel(QStringLiteral("cct_s_v1_global_plate_config.yaml"));
    m_twoLatinReaders = !second.isEmpty() && !secondConfig.isEmpty();
    if (m_twoLatinReaders)
        readers.push_back(std::make_shared<SlotPlateReader>(second.toStdWString(), secondConfig.toStdWString()));
    return std::make_shared<CombinedPlateReader>(std::move(readers), armeniaPlateFormats());
}

std::shared_ptr<IPlateReader> MainWindow::loadPersianReader()
{
    const QString reader = findModel(QStringLiteral("platrix_ocr_crnn.onnx"));
    const QString labels = findModel(QStringLiteral("platrix_ocr_crnn.labels.json"));
    if (reader.isEmpty() || labels.isEmpty())
        return nullptr;
    std::vector<std::shared_ptr<IPlateReader>> readers;
    // The character finder goes first, because it corrects a plate box that cuts a character.
    const QString finder = findModel(QStringLiteral("iran_lpr_yolov8_640.onnx"));
    const QString classes = findModel(QStringLiteral("iran_lpr_yolov8.classes.json"));
    m_twoPersianReaders = !finder.isEmpty() && !classes.isEmpty();
    if (m_twoPersianReaders)
        readers.push_back(std::make_shared<PersianCharacterReader>(finder.toStdWString(), classes.toStdWString()));
    readers.push_back(std::make_shared<CtcPlateReader>(reader.toStdWString(), labels.toStdWString()));
    return std::make_shared<CombinedPlateReader>(std::move(readers), iranPlateFormats());
}
#endif

void MainWindow::stop()
{
    if (m_source) {
        m_source->stop();
        m_source.reset();
    }
    if (m_worker) {
        QMetaObject::invokeMethod(m_worker.get(), &qt::PipelineWorker::finish, Qt::BlockingQueuedConnection);
        QMetaObject::invokeMethod(m_worker.get(), &qt::PipelineWorker::shutdown, Qt::BlockingQueuedConnection);
        m_thread.quit();
        m_thread.wait();
        m_worker.reset();
    }
    if (m_startButton) {
        m_startButton->setEnabled(true);
        m_stopButton->setEnabled(false);
        m_countryBox->setEnabled(true);
    }
}

bool MainWindow::searching() const
{
    return !m_search->text().trimmed().isEmpty();
}

void MainWindow::fillRow(int row, const ShownPassage& passage)
{
    // The locale gives Persian digits and month names in Persian, the plate keeps its own characters.
    const QString time = QLocale().toString(passage.time, passage.stored ? QStringLiteral("dd MMM HH:mm:ss")
                                                                          : QStringLiteral("HH:mm:ss"));
    m_table->setItem(row, 0, new QTableWidgetItem(time));
    m_table->setItem(row, 1, new QTableWidgetItem(leftToRight(passage.plate)));
    m_table->setItem(row, 2, new QTableWidgetItem(passage.country));
    m_table->setItem(row, 3, new QTableWidgetItem(kindText(passage.kind)));
    m_table->setItem(row, kVehicleColumn, new QTableWidgetItem(vehicleText(passage.vehicleType, passage.vehicleColour)));
    // Only the number, the unit stands under the plate above and would push the status out of view.
    m_table->setItem(row, kSpeedColumn,
                     new QTableWidgetItem(passage.speedKmh ? QLocale().toString(qRound(*passage.speedKmh)) : QString()));
    m_table->setItem(row, kStatusColumn, new QTableWidgetItem(statusText(passage.status)));
}

// Without search text the table lists this run, newest first. With it, the store of the chosen source.
void MainWindow::showRows()
{
    const QSignalBlocker blocker(m_table);
    const int selected = m_table->currentRow();
    m_table->clearContents();
    if (!searching()) {
        m_searchResults.clear();
        const int count = static_cast<int>(m_runPassages.size());
        m_table->setRowCount(count);
        for (int i = 0; i < count; ++i)
            fillRow(i, m_runPassages[static_cast<std::size_t>(count - 1 - i)]);
        if (selected >= 0 && selected < count)
            m_table->selectRow(selected);
        return;
    }

    m_searchResults.clear();
    for (const StoredPassage& row : repository().search({m_search->text().trimmed().toStdString(), 200})) {
        ShownPassage passage;
        passage.time = QDateTime::fromMSecsSinceEpoch(row.timestampMs);
        passage.stored = true;
        passage.plate = QString::fromStdString(row.displayText);
        passage.country = QString::fromStdString(row.countryCode);
        passage.kind = row.kind;
        passage.status = row.status;
        passage.speedKmh = row.speedKmh;
        passage.vehicleType = row.vehicleType;
        passage.vehicleColour = row.vehicleColour;
        passage.vehiclePath = QString::fromStdString(row.vehicleImagePath);
        m_searchResults.push_back(std::move(passage));
    }
    m_table->setRowCount(static_cast<int>(m_searchResults.size()));
    for (int i = 0; i < static_cast<int>(m_searchResults.size()); ++i)
        fillRow(i, m_searchResults[static_cast<std::size_t>(i)]);
}

void MainWindow::addPassage(const PassageEvent& event)
{
    ShownPassage passage;
    passage.time = QDateTime::currentDateTime();
    passage.plate = QString::fromStdString(event.displayText);
    passage.country = QString::fromStdString(event.countryCode);
    passage.kind = event.kind;
    passage.status = event.status;
    passage.speedKmh = event.speedKmh;
    passage.vehicleType = event.vehicleType;
    passage.vehicleColour = event.vehicleColour;
    // Kept small, a long run holds hundreds of these.
    const QImage vehicle = qt::toQImage(event.vehicleImage);
    passage.vehicle = vehicle.width() > 480 ? vehicle.scaledToWidth(480, Qt::SmoothTransformation) : vehicle;
    passage.platePicture = qt::toQImage(event.plateImage);
    m_runPassages.push_back(passage);

    if (!searching()) {
        const QSignalBlocker blocker(m_table);
        m_table->insertRow(0);
        fillRow(0, passage);
        m_table->selectRow(0);
    }
    showPassage(passage);
}

void MainWindow::showPassage(const ShownPassage& passage)
{
    m_shown = passage;
    m_plateText->setText(passage.plate.isEmpty() ? statusText(passage.status)
                                                 : leftToRight(QStringLiteral("%1   %2").arg(passage.plate, passage.country)));
    // "About", because it is an estimate. Empty when the views of the plate did not allow one.
    QStringList vehicleParts{vehicleText(passage.vehicleType, passage.vehicleColour)};
    if (passage.speedKmh && m_speedBox->isChecked())
        vehicleParts << QStringLiteral("≈ ") + speedText(passage.speedKmh);
    vehicleParts.removeAll(QString());
    m_vehicleText->setText(vehicleParts.join(QStringLiteral("   ")));
    QImage vehicle = passage.vehicle;
    QImage plate = passage.platePicture;
    if (vehicle.isNull() && !passage.vehiclePath.isEmpty()) {
        vehicle.load(passage.vehiclePath);
        QString base = passage.vehiclePath;
        base.chop(QStringLiteral("_vehicle.jpg").size());
        plate.load(base + QStringLiteral("_plate.jpg"));
    }
    m_vehiclePhoto->setImage(vehicle, tr("No vehicle photo"));
    m_platePhoto->setImage(plate, tr("No plate photo"));
}

void MainWindow::showSelectedPassage()
{
    const int row = m_table->currentRow();
    if (row < 0)
        return;
    const auto index = static_cast<std::size_t>(row);
    if (searching()) {
        if (index < m_searchResults.size())
            showPassage(m_searchResults[index]);
    } else if (index < m_runPassages.size()) {
        showPassage(m_runPassages[m_runPassages.size() - 1 - index]);
    }
}

void MainWindow::clearRun()
{
    m_runPassages.clear();
    m_shown.reset();
    m_dropped = 0;
    m_plateText->setText(tr("No passage yet"));
    m_vehicleText->clear();
    m_vehiclePhoto->clear();
    m_platePhoto->clear();
    showCounters({});
    showRows();
}

bool MainWindow::demoSelected() const
{
    return m_sourceBox->currentIndex() == 0;
}

qt::SqlitePassageRepository& MainWindow::repository() const
{
    return demoSelected() ? *m_demoRepository : *m_repository;
}

void MainWindow::applyReadingThreshold(double value)
{
    settings().setValue(kThresholdKey, value);
    if (m_worker && !m_demoRun)  // the demo's scripted readings do not use the threshold
        QMetaObject::invokeMethod(m_worker.get(), [worker = m_worker.get(), value]() { worker->setMinReadingConfidence(value); },
                                  Qt::QueuedConnection);
}

double MainWindow::cameraAngle() const
{
    return m_speedBox->isChecked() ? m_angleBox->value() : 0.0;
}

void MainWindow::applySpeed()
{
    const bool on = m_speedBox->isChecked();
    m_angleBox->setEnabled(on);
    m_table->setColumnHidden(kSpeedColumn, !on);
    if (m_shown) {
        const ShownPassage shown = *m_shown;  // showPassage() replaces m_shown
        showPassage(shown);
    }
    if (m_worker)
        QMetaObject::invokeMethod(m_worker.get(), [worker = m_worker.get(), angle = cameraAngle()]() { worker->setCameraAngle(angle); },
                                  Qt::QueuedConnection);
}

void MainWindow::setCameraAngle(double degrees)
{
    const QSignalBlocker speedBlocker(m_speedBox);
    const QSignalBlocker angleBlocker(m_angleBox);
    m_speedBox->setChecked(true);
    m_angleBox->setValue(degrees);
    applySpeed();
}

bool MainWindow::iranSelected() const
{
    return m_countryBox->currentIndex() == 1;
}

void MainWindow::setCountry(const QString& code)
{
    if (code.compare(QStringLiteral("am"), Qt::CaseInsensitive) == 0)
        m_countryBox->setCurrentIndex(0);
    else if (code.compare(QStringLiteral("ir"), Qt::CaseInsensitive) == 0)
        m_countryBox->setCurrentIndex(1);
}

PlateFormatRegistry MainWindow::selectedFormats() const
{
    return iranSelected() ? iranPlateFormats() : armeniaPlateFormats();
}

void MainWindow::showCounters(const PassageCounters& counters)
{
    m_counterValues = counters;
    // %L uses the digits of the chosen language.
    QString read = QLocale().toString(static_cast<qlonglong>(counters.read));
    if (counters.readPublic + counters.readTaxi > 0)
        read = tr("%L1 (public %L2, taxi %L3)").arg(counters.read).arg(counters.readPublic).arg(counters.readTaxi);
    m_counters->setText(tr("Crossed %L1 | Read %L2 | Partly read %L3 | Unknown %L4 | No plate %L5 | Dropped frames %L6")
                            .arg(counters.crossed).arg(read).arg(counters.partlyRead)
                            .arg(counters.unknownFormat).arg(counters.notVisible).arg(m_dropped));
}

void MainWindow::setStatus(Text text)
{
    m_status = std::move(text);
    statusBar()->showMessage(m_status ? m_status() : QString());
}

void MainWindow::setLine(double ax, double ay, double bx, double by)
{
    m_view->setLine({ax, ay}, {bx, by});
}
