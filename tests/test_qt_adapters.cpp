#include "domain/plate_format.h"
#include "infrastructure/qt/evidence_sink.h"
#include "infrastructure/qt/pipeline_worker.h"
#include "infrastructure/qt/qt_image.h"
#include "infrastructure/qt/sqlite_passage_repository.h"
#include "infrastructure/qt/synthetic_frame_source.h"
#include "infrastructure/tracking/byte_tracker.h"
#include "simulation/synthetic_scene.h"

#include <QDir>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSignalSpy>
#include <QSqlDatabase>
#include <QSqlQuery>
#include <QTemporaryDir>
#include <QThread>
#include <QtTest>

#include <algorithm>

using namespace vpr;

namespace {

PassageEvent sampleEvent()
{
    PassageEvent event;
    event.timestampMs = 1000;
    event.trackId = 3;
    event.status = PassageStatus::Read;
    event.plateText = "34AB567";
    event.displayText = "34 AB 567";
    event.countryCode = "AM";
    event.kind = PlateKind::Private;
    event.confidence = 0.9F;
    event.speedKmh = 42.4;
    event.vehicleType = VehicleType::Heavy;
    event.vehicleColour = VehicleColour::Blue;
    event.vehicleImage = blankImage(40, 30);
    event.plateImage = blankImage(20, 10);
    return event;
}

} // namespace

class TestQtAdapters : public QObject {
    Q_OBJECT

private slots:
    void imageConversionKeepsPixels()
    {
        QImage source(4, 2, QImage::Format_RGB32);
        source.fill(QColor(10, 20, 30));
        const Image image = qt::toDomainImage(source, 5);
        QCOMPARE(image.width, 4);
        QCOMPARE(image.height, 2);
        QCOMPARE(image.timestampMs, std::int64_t(5));
        QCOMPARE(int((*image.pixels)[1]), 20);
        QCOMPARE(qt::toQImage(image).pixelColor(3, 1), QColor(10, 20, 30));
    }

    void evidenceSinkWritesJsonAndPhotos()
    {
        QTemporaryDir dir;
        qt::EvidenceSink sink(dir.path());
        sink.onPassage(sampleEvent());

        QFile file(QDir(dir.path()).filePath("passage_1000_3.json"));
        QVERIFY(file.open(QIODevice::ReadOnly));
        const QJsonObject json = QJsonDocument::fromJson(file.readAll()).object();
        QCOMPARE(json["plate"].toString(), QString("34AB567"));
        QCOMPARE(json["status"].toString(), QString("read"));
        QCOMPARE(json["plateType"].toString(), QString("private"));
        QCOMPARE(json["speedKmh"].toInt(), 42);
        QCOMPARE(json["vehicleType"].toString(), QString("heavy"));
        QCOMPARE(json["vehicleColour"].toString(), QString("blue"));
        QVERIFY(QFile::exists(QDir(dir.path()).filePath(json["vehiclePhoto"].toString())));
        QVERIFY(QFile::exists(QDir(dir.path()).filePath(json["platePhoto"].toString())));
    }

    void repositoryStoresAndSearches()
    {
        QTemporaryDir dir;
        qt::SqlitePassageRepository repository(QDir(dir.path()).filePath("p.db"), dir.path());
        QVERIFY(repository.isOpen());
        repository.onPassage(sampleEvent());
        PassageEvent other = sampleEvent();
        other.plateText = encodeUtf8(U"12ب34567");
        other.countryCode = "IR";
        other.kind = PlateKind::Taxi;
        other.speedKmh.reset();
        other.vehicleType = VehicleType::Light;
        other.vehicleColour = VehicleColour::Undetermined;
        repository.onPassage(other);

        QCOMPARE(repository.search({"", 10}).size(), std::size_t(2));
        const auto found = repository.search({"AB 5", 10});
        QCOMPARE(found.size(), std::size_t(1));
        QCOMPARE(found[0].plateText, std::string("34AB567"));
        const auto iranian = repository.search({encodeUtf8(U"ب"), 10});
        QCOMPARE(iranian.size(), std::size_t(1));
        QVERIFY(iranian[0].kind == PlateKind::Taxi);
        QCOMPARE(found[0].speedKmh.value_or(-1), 42.4);
        QVERIFY(!iranian[0].speedKmh);  // not measured, which is not the same as standing still
        QCOMPARE(found[0].vehicleType, VehicleType::Heavy);
        QCOMPARE(found[0].vehicleColour, VehicleColour::Blue);
        QCOMPARE(iranian[0].vehicleType, VehicleType::Light);
        QCOMPARE(iranian[0].vehicleColour, VehicleColour::Undetermined);
        QCOMPARE(repository.search({"%", 10}).size(), std::size_t(0));  // a wildcard is plain text
    }

    void anOlderStoreGetsTheNewColumns()
    {
        QTemporaryDir dir;
        const QString path = QDir(dir.path()).filePath("old.db");
        {
            QSqlDatabase db = QSqlDatabase::addDatabase("QSQLITE", "old");
            db.setDatabaseName(path);
            QVERIFY(db.open());
            QSqlQuery query(db);
            QVERIFY(query.exec("CREATE TABLE passages (id INTEGER PRIMARY KEY AUTOINCREMENT, timestamp_ms INTEGER NOT NULL,"
                               " status INTEGER NOT NULL, plate TEXT NOT NULL, display TEXT NOT NULL, country TEXT NOT NULL,"
                               " confidence REAL NOT NULL, vehicle_photo TEXT NOT NULL)"));
            QVERIFY(query.exec("INSERT INTO passages VALUES (1, 1000, 0, '34AB567', '34 AB 567', 'AM', 0.9, '')"));
        }
        QSqlDatabase::removeDatabase("old");

        for (int i = 0; i < 2; ++i) {  // opening it again must not add the column twice
            qt::SqlitePassageRepository repository(path, dir.path());
            QVERIFY(repository.isOpen());
        }
        qt::SqlitePassageRepository repository(path, dir.path());
        repository.onPassage(sampleEvent());
        const auto rows = repository.search({"34AB567", 10});  // newest first
        QCOMPARE(rows.size(), std::size_t(2));
        QVERIFY(rows[0].kind == PlateKind::Private);
        QVERIFY(rows[1].kind == PlateKind::Undetermined);
        QCOMPARE(rows[0].speedKmh.value_or(-1), 42.4);
        QVERIFY(!rows[1].speedKmh);
        QCOMPARE(rows[0].vehicleType, VehicleType::Heavy);
        QCOMPARE(rows[0].vehicleColour, VehicleColour::Blue);
        QCOMPARE(rows[1].vehicleType, VehicleType::Undetermined);
        QCOMPARE(rows[1].vehicleColour, VehicleColour::Undetermined);
    }

    void purgeRemovesRowsAndFiles()
    {
        QTemporaryDir dir;
        qt::EvidenceSink sink(dir.path());
        qt::SqlitePassageRepository repository(QDir(dir.path()).filePath("p.db"), dir.path());
        const PassageEvent event = sampleEvent();
        sink.onPassage(event);
        repository.onPassage(event);

        const QString photo = qt::EvidenceSink::vehiclePhotoPath(dir.path(), event);
        QVERIFY(QFile::exists(photo));
        QCOMPARE(repository.purgeOlderThan(500), 0);
        QVERIFY(QFile::exists(photo));
        QCOMPARE(repository.purgeOlderThan(2000), 1);
        QVERIFY(!QFile::exists(photo));
        QVERIFY(!QFile::exists(QDir(dir.path()).filePath("passage_1000_3.json")));
        QVERIFY(!QFile::exists(QDir(dir.path()).filePath("passage_1000_3_plate.jpg")));
        QVERIFY(repository.search({"", 10}).empty());
    }

    void fullChainFromSourceToDatabase()
    {
        QTemporaryDir dir;
        const QString dbPath = QDir(dir.path()).filePath("p.db");
        const QString evidence = dir.path();
        const auto scene = sim::SyntheticScene::demo(480, 270);

        class StoreSink final : public IPassageSink {
        public:
            StoreSink(const QString& db, const QString& folder) : m_evidence(folder), m_repository(db, folder) {}
            void onPassage(const PassageEvent& event) override
            {
                m_evidence.onPassage(event);
                m_repository.onPassage(event);
            }

        private:
            qt::EvidenceSink m_evidence;
            qt::SqlitePassageRepository m_repository;
        };

        qt::PipelineWorker worker(
            [=]() -> PassagePipeline::Dependencies {
                return {std::make_shared<sim::SimVehicleDetector>(scene),
                        std::make_shared<sim::SimPlateDetector>(scene),
                        std::make_shared<sim::SimPlateReader>(scene),
                        std::make_shared<ByteTracker>(),
                        std::make_shared<StoreSink>(dbPath, evidence),
                        std::make_shared<sim::SimVehicleClassifier>(scene)};
            },
            defaultPlateFormats(), PipelineConfig{}, true);

        QThread thread;
        worker.moveToThread(&thread);
        thread.start();
        QMetaObject::invokeMethod(&worker, &qt::PipelineWorker::initialize, Qt::BlockingQueuedConnection);

        QSignalSpy passages(&worker, &qt::PipelineWorker::passage);
        QSignalSpy done(&worker, &qt::PipelineWorker::finished);

        // Eight times faster than real time, so the worker keeps every frame. If it dropped them, a disk that
        // is busy for a third of a second would hide a whole vehicle, which is probably what failed once on GitHub.
        qt::SyntheticFrameSource source(scene, 40, 5);
        source.start([&worker](const Frame& frame) { worker.submit(frame); }, {}, [&worker]() {
            QMetaObject::invokeMethod(&worker, &qt::PipelineWorker::finish, Qt::QueuedConnection);
        });

        QVERIFY(done.wait(60000));
        QMetaObject::invokeMethod(&worker, &qt::PipelineWorker::shutdown, Qt::BlockingQueuedConnection);
        thread.quit();
        thread.wait();

        QCOMPARE(passages.count(), 5);
        qt::SqlitePassageRepository check(dbPath, evidence);
        const auto rows = check.search({"", 10});
        QCOMPARE(rows.size(), std::size_t(5));  // a car without a visible plate is kept too
        for (const StoredPassage& row : rows) {
            QVERIFY2(QFile::exists(QString::fromStdString(row.vehicleImagePath)), row.vehicleImagePath.c_str());
            QVERIFY(row.vehicleColour != VehicleColour::Undetermined);
        }
        QCOMPARE(static_cast<int>(std::count_if(rows.begin(), rows.end(), [](const StoredPassage& row) { return row.vehicleType == VehicleType::Heavy; })), 1);
        QCOMPARE(static_cast<int>(std::count_if(rows.begin(), rows.end(), [](const StoredPassage& row) { return row.vehicleType == VehicleType::Light; })), 4);
    }

    void aSourceThatWaitsLosesNoFrame()
    {
        // Frames come faster than they are processed. With a source that can wait the worker keeps every
        // one of them and asks for a pause; for a live camera it keeps the newest and drops the rest.
        class SlowVehicles final : public IVehicleDetector {
        public:
            std::vector<Detection> detect(const Image&) override
            {
                QThread::msleep(5);
                return {};
            }
        };
        const auto scene = sim::SyntheticScene::demo(480, 270);
        QTemporaryDir dir;
        const QString dbPath = dir.filePath("p.db");
        const QString evidence = dir.filePath("evidence");
        for (const bool canWait : {true, false}) {
            qt::PipelineWorker worker(
                [=]() -> PassagePipeline::Dependencies {
                    return {std::make_shared<SlowVehicles>(), std::make_shared<sim::SimPlateDetector>(scene),
                            std::make_shared<sim::SimPlateReader>(scene), std::make_shared<ByteTracker>(),
                            std::make_shared<qt::SqlitePassageRepository>(dbPath, evidence)};
                },
                defaultPlateFormats(), PipelineConfig{}, canWait);
            QThread thread;
            worker.moveToThread(&thread);
            thread.start();
            QMetaObject::invokeMethod(&worker, &qt::PipelineWorker::initialize, Qt::BlockingQueuedConnection);
            QSignalSpy frames(&worker, &qt::PipelineWorker::frameProcessed);
            QSignalSpy waits(&worker, &qt::PipelineWorker::waitRequested);
            QSignalSpy done(&worker, &qt::PipelineWorker::finished);
            constexpr int kFrames = 30;
            for (int i = 0; i < kFrames; ++i)
                worker.submit(Frame{blankImage(64, 48, i * 40), i});
            QMetaObject::invokeMethod(&worker, &qt::PipelineWorker::finish, Qt::QueuedConnection);
            QVERIFY(done.wait(20000));
            QMetaObject::invokeMethod(&worker, &qt::PipelineWorker::shutdown, Qt::BlockingQueuedConnection);
            thread.quit();
            thread.wait();
            if (canWait) {
                QCOMPARE(frames.count(), kFrames);
                QCOMPARE(waits.count(), 2);  // wait, then go on
                QCOMPARE(waits.at(0).at(0).toBool(), true);
                QCOMPARE(waits.at(1).at(0).toBool(), false);
            } else {
                QVERIFY(frames.count() < kFrames);
                QCOMPARE(waits.count(), 0);
            }
        }
    }
};

QTEST_MAIN(TestQtAdapters)
#include "test_qt_adapters.moc"
