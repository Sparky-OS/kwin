/*
    SPDX-FileCopyrightText: 2026 Daniel Campos Ramos <Capitain_Jack@yahoo.com>
    SPDX-License-Identifier: GPL-2.0-or-later
*/
// The first colour profile of an output (Sparky Stereo OS row 688): an output whose EDID declares real colours starts
// on its built-in profile; one that declares none gets the profile the edition saved for its screen (a record of the
// hardware layer), and only then KDE's sRGB; a source already saved is kept. The EDIDs are one monitor's EDID with its
// base block's colour characteristics (bytes 0x19 to 0x22) and sRGB flag (byte 0x18 bit 2) rewritten.

#include "mock_drm.h"

#include "core/gpumanager.h"
#include "core/iccprofile.h"
#include "core/outputconfiguration.h"
#include "core/session.h"
#include "drm_backend.h"
#include "drm_connector.h"
#include "drm_gpu.h"
#include "drm_output.h"
#include "outputconfigurationstore.h"
#include "utils/displayprofilerecords.h"
#include "utils/edid.h"
#include "utils/orientationsensor.h"
#include "qpainter/qpainterbackend.h"

#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QScopeGuard>
#include <QStandardPaths>
#include <QTest>

#include <cmath>
#include <fcntl.h>

using namespace KWin;
using Source = BackendOutput::ColorProfileSource;

static std::unique_ptr<MockGpu> findRenderDevice(int crtcCount)
{
    const int deviceCount = drmGetDevices2(0, nullptr, 0);
    if (deviceCount <= 0) {
        return nullptr;
    }
    QList<drmDevice *> devices(deviceCount);
    if (drmGetDevices2(0, devices.data(), devices.size()) < 0) {
        return nullptr;
    }
    auto cleanup = qScopeGuard([&devices]() {
        drmFreeDevices(devices.data(), devices.size());
    });
    for (drmDevice *device : std::as_const(devices)) {
        if (device->available_nodes & (1 << DRM_NODE_RENDER)) {
            const int fd = open(device->nodes[DRM_NODE_RENDER], O_RDWR | O_CLOEXEC);
            if (fd != -1) {
                return std::make_unique<MockGpu>(fd, device->nodes[DRM_NODE_RENDER], crtcCount);
            }
        }
    }
    return nullptr;
}

// red x, y, green x, y, blue x, y, white x, y, as the base block holds them in ten-bit fractions at bytes 0x19 to 0x22
// (libdisplay-info, edid.c parse_chromaticity_coords)
using Chromaticity = std::array<double, 8>;
Q_DECLARE_METATYPE(Chromaticity)

static QByteArray edidWithColours(const Chromaticity &xy, bool srgbFlag)
{
    QFile file(QFINDTESTDATA("../integration/data/Odyssey G5.bin"));
    if (!file.open(QIODevice::ReadOnly)) {
        return QByteArray();
    }
    QByteArray edid = file.readAll();
    std::array<int, 8> value;
    for (size_t i = 0; i < xy.size(); ++i) {
        value[i] = std::clamp(int(std::lround(xy[i] * 1024)), 0, 1023);
    }
    edid[0x18] = char(srgbFlag ? (uint8_t(edid[0x18]) | 0x04) : (uint8_t(edid[0x18]) & ~0x04));
    edid[0x19] = char(((value[0] & 3) << 6) | ((value[1] & 3) << 4) | ((value[2] & 3) << 2) | (value[3] & 3));
    edid[0x1a] = char(((value[4] & 3) << 6) | ((value[5] & 3) << 4) | ((value[6] & 3) << 2) | (value[7] & 3));
    for (int i = 0; i < 8; ++i) {
        edid[0x1b + i] = char(value[i] >> 2);
    }
    uint8_t sum = 0;
    for (int i = 0; i < 127; ++i) {
        sum += uint8_t(edid[i]);
    }
    edid[127] = char(uint8_t(256 - sum));
    return edid;
}

static const Chromaticity s_imac = {0.6533, 0.3339, 0.2998, 0.6201, 0.1464, 0.0498, 0.3125, 0.3291};
static const Chromaticity s_zeros = {0, 0, 0, 0, 0, 0, 0, 0};

static std::shared_ptr<MockConnector> addConnector(MockGpu *gpu, const QByteArray &edid)
{
    auto connector = std::make_shared<MockConnector>(gpu);
    auto blob = std::make_unique<MockPropertyBlob>(gpu, edid.constData(), edid.size());
    connector->setProp(QStringLiteral("EDID"), blob->id);
    gpu->propertyBlobs.push_back(std::move(blob));
    connector->addMode(1920, 1080, 60.0, true);
    gpu->connectors.push_back(connector);
    return connector;
}

class Rig
{
public:
    explicit Rig(const QList<QByteArray> &edids)
        : mockGpu(findRenderDevice(2))
        , session(Session::create(Session::Type::Noop))
        , backend(std::make_unique<DrmBackend>(session.get()))
        , renderBackend(backend->createQPainterBackend())
    {
        if (!mockGpu) {
            return;
        }
        for (const QByteArray &edid : edids) {
            addConnector(mockGpu.get(), edid);
        }
        gpu = std::make_unique<DrmGpu>(backend.get(), mockGpu->fd, DrmDevice::open(mockGpu->devNode));
    }

    QList<BackendOutput *> outputs() const
    {
        QList<BackendOutput *> ret;
        for (DrmOutput *output : gpu->drmOutputs()) {
            ret.append(output);
        }
        return ret;
    }

    std::unique_ptr<MockGpu> mockGpu;
    std::unique_ptr<Session> session;
    std::unique_ptr<DrmBackend> backend;
    std::unique_ptr<RenderBackend> renderBackend;
    std::unique_ptr<DrmGpu> gpu;
};

static QString configPath()
{
    return QStandardPaths::writableLocation(QStandardPaths::ConfigLocation) + QStringLiteral("/kwinoutputconfig.json");
}

static QString recordsPath()
{
    return QStandardPaths::writableLocation(QStandardPaths::GenericConfigLocation) + QStringLiteral("/sparky-stereo-hardware/display-profiles");
}

static void writeRecords(const QJsonArray &displays)
{
    QVERIFY(QDir().mkpath(recordsPath()));
    QFile file(recordsPath() + QStringLiteral("/test.json"));
    QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
    file.write(QJsonDocument(QJsonObject{{QStringLiteral("version"), 1}, {QStringLiteral("displays"), displays}}).toJson());
}

// sets the saved colour profile source of every output in kwinoutputconfig.json, as a person's choice is saved
static void setSavedSource(const QString &source)
{
    QFile file(configPath());
    QVERIFY(file.open(QIODevice::ReadOnly));
    auto array = QJsonDocument::fromJson(file.readAll()).array();
    file.close();
    for (int i = 0; i < array.size(); ++i) {
        auto object = array[i].toObject();
        if (object["name"].toString() != QLatin1String("outputs")) {
            continue;
        }
        auto outputs = object["data"].toArray();
        for (int j = 0; j < outputs.size(); ++j) {
            auto output = outputs[j].toObject();
            output["colorProfileSource"] = source;
            outputs[j] = output;
        }
        object["data"] = outputs;
        array[i] = object;
    }
    QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
    file.write(QJsonDocument(array).toJson());
}

static std::optional<Source> firstSource(const QList<BackendOutput *> &outputs, BackendOutput *output)
{
    OutputConfigurationStore store;
    const auto cfg = store.queryConfig(outputs, false, AccelerometerOrientation::Undefined, false);
    if (!cfg) {
        return std::nullopt;
    }
    const auto changes = cfg->first.constChangeSet(output);
    return changes ? changes->colorProfileSource : std::nullopt;
}

class MockColourProfileTest : public QObject
{
    Q_OBJECT
private Q_SLOTS:
    void initTestCase();
    void init();
    void cleanup();

    void firstSourceFollowsTheEdid_data();
    void firstSourceFollowsTheEdid();
    void aSavedSourceIsKept_data();
    void aSavedSourceIsKept();
    void aKnownOutputKeepsItsSourceInANewSetup();
    void aSavedProfileForAScreenThatDeclaresNone_data();
    void aSavedProfileForAScreenThatDeclaresNone();
};

void MockColourProfileTest::initTestCase()
{
    QStandardPaths::setTestModeEnabled(true);
}

void MockColourProfileTest::init()
{
    GpuManager::s_self = std::make_unique<GpuManager>();
    QFile::remove(configPath());
    QDir(recordsPath()).removeRecursively();
}

void MockColourProfileTest::cleanup()
{
    GpuManager::s_self.reset();
}

void MockColourProfileTest::firstSourceFollowsTheEdid_data()
{
    QTest::addColumn<Chromaticity>("colours");
    QTest::addColumn<bool>("srgbFlag");
    QTest::addColumn<bool>("builtIn");
    QTest::addColumn<bool>("declared");
    QTest::addColumn<int>("source");

    QTest::addRow("declared colours (the iMac14,1's)") << s_imac << false << true << true << int(Source::EDID);
    QTest::addRow("declared colours and the sRGB flag") << s_imac << true << true << true << int(Source::EDID);
    QTest::addRow("all zeros") << s_zeros << false << false << false << int(Source::sRGB);
    // the flag gives KWin's fallback sRGB primaries, so Display Settings offers Built-in, but the screen declares none
    QTest::addRow("all zeros and the sRGB flag") << s_zeros << true << true << false << int(Source::sRGB);
    QTest::addRow("a degenerate triangle") << Chromaticity{0.3, 0.3, 0.4, 0.4, 0.5, 0.5, 0.4, 0.4} << false << false << false << int(Source::sRGB);
    QTest::addRow("a white point outside the primaries") << Chromaticity{0.64, 0.33, 0.30, 0.60, 0.15, 0.06, 0.05, 0.90} << false << false << false << int(Source::sRGB);
    QTest::addRow("no white point") << Chromaticity{0.64, 0.33, 0.30, 0.60, 0.15, 0.06, 0, 0} << false << false << false << int(Source::sRGB);
    // KWin's rule (Colorimetry::isReal) does not test the spectral locus: a red no light has is taken as declared
    QTest::addRow("a red beyond the spectral locus") << Chromaticity{0.80, 0.10, 0.20, 0.70, 0.15, 0.06, 0.3127, 0.3290} << false << true << true << int(Source::EDID);
}

void MockColourProfileTest::firstSourceFollowsTheEdid()
{
    QFETCH(Chromaticity, colours);
    QFETCH(bool, srgbFlag);
    QFETCH(bool, builtIn);
    QFETCH(bool, declared);
    QFETCH(int, source);

    Rig rig({edidWithColours(colours, srgbFlag)});
    QVERIFY(rig.mockGpu);
    QVERIFY(rig.gpu->updateOutputs());
    const auto outputs = rig.outputs();
    QCOMPARE(outputs.size(), 1);
    QVERIFY(outputs[0]->edid().isValid());
    QCOMPARE(bool(outputs[0]->capabilities() & BackendOutput::Capability::BuiltInColorProfile), builtIn);
    QCOMPARE(outputs[0]->edid().hasDeclaredColorimetry(), declared);
    QCOMPARE(int(firstSource(outputs, outputs[0]).value_or(Source(-1))), source);
}

void MockColourProfileTest::aSavedSourceIsKept_data()
{
    QTest::addColumn<QString>("saved");
    QTest::addColumn<int>("source");

    // what every earlier generation saved, and the person's own choice afterwards
    QTest::addRow("sRGB") << QStringLiteral("sRGB") << int(Source::sRGB);
    QTest::addRow("built-in") << QStringLiteral("EDID") << int(Source::EDID);
}

void MockColourProfileTest::aSavedSourceIsKept()
{
    QFETCH(QString, saved);
    QFETCH(int, source);

    Rig rig({edidWithColours(s_imac, false)});
    QVERIFY(rig.mockGpu);
    QVERIFY(rig.gpu->updateOutputs());
    const auto outputs = rig.outputs();
    {
        OutputConfigurationStore store;
        const auto cfg = store.queryConfig(outputs, false, AccelerometerOrientation::Undefined, false);
        QVERIFY(cfg);
        outputs[0]->applyChanges(cfg->first);
        store.storeConfig(outputs, false);
    }
    setSavedSource(saved);
    QCOMPARE(int(firstSource(outputs, outputs[0]).value_or(Source(-1))), source);
}

void MockColourProfileTest::aKnownOutputKeepsItsSourceInANewSetup()
{
    // the first screen alone, saved on sRGB (an earlier generation's default); then a second screen comes: the setup is
    // new, so the configuration is generated, and the known screen keeps its saved source while the new one starts on
    // its declared colours
    Rig rig({edidWithColours(s_imac, false)});
    QVERIFY(rig.mockGpu);
    QVERIFY(rig.gpu->updateOutputs());
    {
        const auto outputs = rig.outputs();
        OutputConfigurationStore store;
        const auto cfg = store.queryConfig(outputs, false, AccelerometerOrientation::Undefined, false);
        QVERIFY(cfg);
        outputs[0]->applyChanges(cfg->first);
        store.storeConfig(outputs, false);
    }
    setSavedSource(QStringLiteral("sRGB"));
    Chromaticity other = s_imac;
    other[0] = 0.68;
    addConnector(rig.mockGpu.get(), edidWithColours(other, false));
    QVERIFY(rig.gpu->updateOutputs());
    const auto outputs = rig.outputs();
    QCOMPARE(outputs.size(), 2);
    OutputConfigurationStore store;
    const auto cfg = store.queryConfig(outputs, false, AccelerometerOrientation::Undefined, false);
    QVERIFY(cfg);
    QCOMPARE(cfg->second, OutputConfigurationStore::ConfigType::Generated);
    QCOMPARE(int(cfg->first.constChangeSet(outputs[0])->colorProfileSource.value_or(Source(-1))), int(Source::sRGB));
    QCOMPARE(int(cfg->first.constChangeSet(outputs[1])->colorProfileSource.value_or(Source(-1))), int(Source::EDID));
}

void MockColourProfileTest::aSavedProfileForAScreenThatDeclaresNone_data()
{
    QTest::addColumn<Chromaticity>("colours");
    QTest::addColumn<QJsonObject>("extraMatch");
    QTest::addColumn<QString>("icc");
    QTest::addColumn<bool>("offer");
    QTest::addColumn<int>("source");

    const QString profile = QFINDTESTDATA("../data/Framework 13.icc");
    const QString notAProfile = QFINDTESTDATA("../integration/data/Odyssey G5.bin");
    QTest::addRow("a profile file for the screen") << s_zeros << QJsonObject{} << profile << false << int(Source::ICC);
    QTest::addRow("the screen's own colours come first") << s_imac << QJsonObject{} << profile << false << int(Source::EDID);
    QTest::addRow("an offer while the file is not there") << s_zeros << QJsonObject{} << QStringLiteral("/nonexistent/measured.icc") << true << int(Source::sRGB);
    QTest::addRow("a file that is not a profile") << s_zeros << QJsonObject{} << notAProfile << false << int(Source::sRGB);
    QTest::addRow("another machine's record") << s_zeros << QJsonObject{{QStringLiteral("dmi_product_name"), QJsonArray{QStringLiteral("No Such Machine 1,1")}}} << profile << false << int(Source::sRGB);
    QTest::addRow("a built-in panel's record on an external screen") << s_zeros << QJsonObject{{QStringLiteral("internal"), true}} << profile << false << int(Source::sRGB);
    QTest::addRow("an unknown match key skips the record") << s_zeros << QJsonObject{{QStringLiteral("colour"), 1}} << profile << false << int(Source::sRGB);
}

void MockColourProfileTest::aSavedProfileForAScreenThatDeclaresNone()
{
    QFETCH(Chromaticity, colours);
    QFETCH(QJsonObject, extraMatch);
    QFETCH(QString, icc);
    QFETCH(bool, offer);
    QFETCH(int, source);

    Rig rig({edidWithColours(colours, false)});
    QVERIFY(rig.mockGpu);
    QVERIFY(rig.gpu->updateOutputs());
    const auto outputs = rig.outputs();
    QCOMPARE(outputs.size(), 1);
    QJsonObject match = extraMatch;
    match[QStringLiteral("eisa_id")] = QString::fromLatin1(outputs[0]->edid().eisaId());
    match[QStringLiteral("product_code")] = int(outputs[0]->edid().productCode());
    QJsonObject record{{QStringLiteral("id"), QStringLiteral("test")}, {QStringLiteral("match"), match}, {QStringLiteral("icc"), icc}};
    if (offer) {
        record[QStringLiteral("offer")] = QJsonObject{{QStringLiteral("command"), QJsonArray{QStringLiteral("true")}}};
    }
    // a record that names no screen is skipped, and so is one without a file or an offer; neither stops the search
    writeRecords({QJsonObject{{QStringLiteral("id"), QStringLiteral("no-screen")}, {QStringLiteral("match"), QJsonObject{{QStringLiteral("internal"), false}}}, {QStringLiteral("icc"), icc}},
                  QJsonObject{{QStringLiteral("id"), QStringLiteral("nothing")}, {QStringLiteral("match"), match}},
                  record});
    QVERIFY(displayProfileRecordDirectories().contains(recordsPath()));

    OutputConfigurationStore store;
    const auto cfg = store.queryConfig(outputs, false, AccelerometerOrientation::Undefined, false);
    QVERIFY(cfg);
    const auto changes = cfg->first.constChangeSet(outputs[0]);
    QCOMPARE(int(changes->colorProfileSource.value_or(Source(-1))), source);
    if (source == int(Source::ICC)) {
        QCOMPARE(changes->iccProfilePath.value_or(QString()), icc);
        QVERIFY(changes->iccProfile.value_or(nullptr));
    }
}

QTEST_GUILESS_MAIN(MockColourProfileTest)
#include "mockColourProfileTest.moc"
