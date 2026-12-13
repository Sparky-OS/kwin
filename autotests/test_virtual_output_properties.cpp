// SPDX-License-Identifier: GPL-2.0-or-later

#include "backends/drm/drm_backend.h"
#include "backends/drm/drm_layer.h"
#include "backends/drm/drm_render_backend.h"
#include "backends/virtual/virtual_backend.h"
#include "core/backendoutput.h"
#include "core/outputbackend.h"
#include "core/output.h"
#include "core/outputconfiguration.h"
#include "utils/orientationsensor.h"
#include "core/renderloop.h"
#include "outputconfigurationstore.h"

#include <QSignalSpy>
#include <QTest>
#include <QTemporaryDir>

#include <algorithm>
#include <limits>

using namespace KWin;

class NoScanoutBackend : public DrmRenderBackend
{
public:
    std::unique_ptr<DrmPipelineLayer> createDrmPlaneLayer(DrmPlane *) override { return nullptr; }
    std::unique_ptr<DrmPipelineLayer> createDrmPlaneLayer(DrmGpu *, DrmPlane::TypeIndex) override { return nullptr; }
    std::unique_ptr<DrmOutputLayer> createLayer(DrmVirtualOutput *) override { return nullptr; }
};

class TestLogicalOutput : public LogicalOutput
{
public:
    using LogicalOutput::LogicalOutput;
    using LogicalOutput::copyInfoFrom;
};

class VirtualOutputPropertiesTest : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void creation_data()
    {
        QTest::addColumn<bool>("drm");
        QTest::addColumn<bool>("splitEye");
        QTest::newRow("headless-headset") << false << true;
        QTest::newRow("drm-headset") << true << true;
        QTest::newRow("headless-monitor") << false << false;
        QTest::newRow("drm-monitor") << true << false;
    }

    void creation()
    {
        QFETCH(bool, drm);
        QFETCH(bool, splitEye);
        NoScanoutBackend renderer;
        std::unique_ptr<OutputBackend> backend;
        if (drm) {
            auto drmBackend = std::make_unique<DrmBackend>(nullptr);
            drmBackend->setRenderBackend(&renderer);
            backend = std::move(drmBackend);
        } else {
            backend = std::make_unique<VirtualBackend>();
        }
        const VirtualOutputProperties properties{
            .name = QStringLiteral("persistent-phone-identity"),
            .description = QStringLiteral("Flat Headset (test panel)"),
            .pixelSize = QSize(2400, 1080),
            .refreshRate = 59940,
            .scale = 1.25,
            .physicalSize = QSize(150, 68),
            .splitEye = splitEye,
        };
        int announcements = 0;
        connect(backend.get(), &OutputBackend::outputAdded, this, [&](BackendOutput *output) {
            ++announcements;
            QCOMPARE(output->name(), QStringLiteral("Virtual-persistent-phone-identity"));
            QCOMPARE(output->model(), properties.description);
            QCOMPARE(output->edid().identifier(), QByteArray("persistent-phone-identity"));
            QVERIFY(output->edid().raw().isEmpty());
            QCOMPARE(output->modeSize(), QSize(2400, 1080));
            QCOMPARE(output->viewSize(), QSize(splitEye ? 1200 : 2400, 1080));
            QCOMPARE(output->refreshRate(), 59940);
            QCOMPARE(output->renderLoop()->refreshRate(), 59940);
            QCOMPARE(output->scale(), 1.25);
            QCOMPARE(output->physicalSize(), QSize(150, 68));
            QCOMPARE(output->isSplitEyeDisplay(), splitEye);
            QCOMPARE(output->hasStereoEyes(), splitEye);
            QCOMPARE(output->otherStereoFormats(), splitEye);
            QCOMPARE(output->currentMode()->flags().testFlag(OutputModeline::Flag::VirtualStereo), splitEye);
            QCOMPARE(output->currentMode()->flags().testFlag(OutputModeline::Flag::Stereo3DSideBySideHalf), splitEye);
            QCOMPARE(output->currentMode()->flags().testFlag(OutputModeline::Flag::Preferred), !splitEye);
        });
        BackendOutput *output = backend->createVirtualOutput(properties);
        QVERIFY(output);
        QCOMPARE(announcements, 1);
        QCOMPARE(backend->outputs(), QList<BackendOutput *>({output}));
        QSignalSpy removed(backend.get(), &OutputBackend::outputRemoved);
        backend->removeVirtualOutput(output);
        QCOMPARE(removed.count(), 1);
        QVERIFY(backend->outputs().isEmpty());

        auto invalid = properties;
        invalid.refreshRate = 0;
        QVERIFY(!backend->createVirtualOutput(invalid));
        QCOMPARE(announcements, 1);
        QVERIFY(backend->outputs().isEmpty());
    }

    void automaticModeAndTheSavedMode()
    {
        // Row 1034: a phone's screen comes in automatic mode (its native split-eye mode); a mode the person chose ends
        // automatic mode and comes back at the next connection, as every screen's settings do; automatic mode chosen
        // again gives the native mode back
        QTemporaryDir configHome;
        QVERIFY(configHome.isValid());
        qputenv("XDG_CONFIG_HOME", configHome.path().toUtf8());
        OutputConfigurationStore store;
        store.clear();
        VirtualBackend backend;
        const VirtualOutputProperties properties{.name = QStringLiteral("reconnecting-phone"), .pixelSize = QSize(2400, 1080), .refreshRate = 59940, .scale = 1.25, .splitEye = true};
        auto output = backend.createVirtualOutput(properties);
        QVERIFY(output->automaticMode());
        auto queried = store.queryConfig({output}, false, AccelerometerOrientation::Undefined, false);
        QVERIFY(queried);
        QCOMPARE(queried->first.constChangeSet(output)->automaticMode, std::optional<bool>(true));
        output->applyChanges(queried->first);
        QVERIFY(!output->initialVirtualMode());
        QCOMPARE(output->currentMode()->size(), QSize(2400, 1080));
        QVERIFY(output->hasStereoEyes());
        QVERIFY(output->automaticMode());
        const auto plain = OutputModeline(QSize(2400, 1080), 59940, OutputModeline::Flag::Preferred).match(output->modes());
        QVERIFY(plain);
        OutputConfiguration mono;
        mono.changeSet(output)->currentMode = plain->modeline();
        mono.changeSet(output)->desiredMode = plain->modeline();
        mono.changeSet(output)->automaticMode = false; // what a set_mode request of Display Settings carries
        mono.changeSet(output)->scaleSetting = 1.5;
        mono.changeSet(output)->pos = QPoint(80, 40);
        output->applyChanges(mono);
        QVERIFY(!output->hasStereoEyes());
        QVERIFY(!output->automaticMode());
        store.storeConfig({output}, false);
        backend.removeVirtualOutput(output);
        output = backend.createVirtualOutput(properties);
        queried = store.queryConfig({output}, false, AccelerometerOrientation::Undefined, false);
        QVERIFY(queried);
        auto changes = queried->first.constChangeSet(output);
        QCOMPARE(changes->automaticMode, std::optional<bool>(false));
        QCOMPARE(changes->currentMode, std::optional<OutputModeline>(plain->modeline()));
        QCOMPARE(changes->scaleSetting.value(), 1.5);
        QCOMPARE(changes->pos.value(), QPoint(80, 40));
        output->applyChanges(queried->first);
        QVERIFY(!output->hasStereoEyes());
        OutputConfiguration automatic;
        automatic.changeSet(output)->automaticMode = true;
        output->applyChanges(automatic);
        QVERIFY(output->hasStereoEyes());
        QVERIFY(output->currentMode()->flags().testFlag(OutputModeline::Flag::Stereo3DSideBySideHalf));
        QCOMPARE(output->currentMode()->size(), QSize(2400, 1080));
        store.storeConfig({output}, false);
        backend.removeVirtualOutput(output);
        output = backend.createVirtualOutput(properties);
        queried = store.queryConfig({output}, false, AccelerometerOrientation::Undefined, false);
        QVERIFY(queried);
        changes = queried->first.constChangeSet(output);
        QCOMPARE(changes->automaticMode, std::optional<bool>(true));
        QVERIFY(changes->currentMode->flags().testFlag(OutputModeline::Flag::Stereo3DSideBySideHalf));
        output->applyChanges(queried->first);
        QVERIFY(output->hasStereoEyes());
        backend.removeVirtualOutput(output);
    }

    void splitEyePanelModeList()
    {
        // Row 1034: each size twice, split-eye and plain: the panel's own per eye, 1280x720, the computer's screens;
        // the panel's whole size as a plain mode stays; one refresh; nothing doubled
        using Flag = OutputModeline::Flag;
        VirtualBackend backend;
        const VirtualOutputProperties properties{.name = QStringLiteral("listing-phone"), .pixelSize = QSize(1920, 1080), .refreshRate = 60000, .scale = 1,
                                                 .splitEye = true, .screenSizes = {QSize(2560, 1440), QSize(1920, 1080), QSize(2560, 1440)}};
        auto output = backend.createVirtualOutput(properties);
        QVERIFY(output);
        QVERIFY(output->capabilities().testFlag(BackendOutput::Capability::TransmissionSize));
        QVERIFY(output->capabilities().testFlag(BackendOutput::Capability::AutomaticMode));
        QVERIFY(output->capabilities().testFlag(BackendOutput::Capability::StereoSwapEyes));
        QCOMPARE(output->transmissionBound(), QSize(1920, 1080));
        QVERIFY(output->transmissionSize().isEmpty());
        QVERIFY(output->automaticMode());
        const OutputModeline::Flags split = Flag::VirtualStereo | Flag::Stereo3DSideBySideHalf;
        const QList<std::pair<QSize, OutputModeline::Flags>> expected{
            {QSize(1920, 1080), split},
            {QSize(1920, 1080), Flag::Preferred},
            {QSize(960, 1080), {}},
            {QSize(2560, 720), split},
            {QSize(1280, 720), {}},
            {QSize(5120, 1440), split},
            {QSize(2560, 1440), {}},
            {QSize(3840, 1080), split},
        };
        QCOMPARE(output->modes().size(), expected.size());
        for (int i = 0; i < expected.size(); ++i) {
            QCOMPARE(output->modes()[i]->size(), expected[i].first);
            QCOMPARE(output->modes()[i]->flags(), expected[i].second);
            QCOMPARE(output->modes()[i]->refreshRate(), 60000u);
        }
        QCOMPARE(output->currentMode(), output->modes().front());
        QCOMPARE(output->viewSizeForMode(output->modes()[5]->modeline()), QSize(2560, 1440));
        QCOMPARE(output->viewSizeForMode(output->modes()[2]->modeline()), QSize(960, 1080));
        // a monitor's screen has none of it
        const VirtualOutputProperties monitor{.name = QStringLiteral("listing-cast"), .pixelSize = QSize(1920, 1080), .refreshRate = 60000, .networked = true,
                                              .screenSizes = {QSize(2560, 1440)}};
        auto cast = backend.createVirtualOutput(monitor);
        QCOMPARE(cast->modes().size(), 1);
        QVERIFY(!cast->capabilities().testFlag(BackendOutput::Capability::TransmissionSize));
        QVERIFY(!cast->capabilities().testFlag(BackendOutput::Capability::AutomaticMode));
    }

    void automaticModeFollowsTheReplica()
    {
        // Row 1034: in automatic mode a phone's screen takes the replicated screen's size per eye, and its own again when
        // the replica ends; a mode the person chose stays whatever the screen shows
        VirtualBackend backend;
        auto monitor = backend.createVirtualOutput(QStringLiteral("monitor"), QString(), QSize(1280, 720), 1);
        OutputConfiguration named;
        named.changeSet(monitor)->uuid = QStringLiteral("monitor-uuid");
        monitor->applyChanges(named);
        QCOMPARE(monitor->uuid(), QStringLiteral("monitor-uuid"));
        const VirtualOutputProperties properties{.name = QStringLiteral("replicating-phone"), .pixelSize = QSize(1920, 1080), .refreshRate = 60000, .splitEye = true};
        auto phone = backend.createVirtualOutput(properties);
        OutputConfiguration replica;
        replica.changeSet(phone)->replicationSource = QStringLiteral("monitor-uuid");
        phone->applyChanges(replica);
        QCOMPARE(phone->currentMode()->size(), QSize(2560, 720));
        QCOMPARE(phone->viewSize(), QSize(1280, 720));
        QVERIFY(phone->hasStereoEyes());
        // a full-height or zoom view shows part of the replica at the panel's own size: the panel keeps its own mode
        OutputConfiguration cropped;
        cropped.changeSet(phone)->headsetView = HeadsetView{HeadsetView::Mode::FullHeight};
        phone->applyChanges(cropped);
        QCOMPARE(phone->viewSize(), QSize(960, 1080));
        OutputConfiguration fit;
        fit.changeSet(phone)->headsetView = HeadsetView{HeadsetView::Mode::Fit};
        phone->applyChanges(fit);
        QCOMPARE(phone->viewSize(), QSize(1280, 720));
        OutputConfiguration own;
        own.changeSet(phone)->replicationSource = QString();
        phone->applyChanges(own);
        QCOMPARE(phone->currentMode()->size(), QSize(1920, 1080));
        QCOMPARE(phone->viewSize(), QSize(960, 1080));
        // a screen whose size the list lacks (it changed after the phone came): its modes join the list
        const auto before = phone->modes().size();
        backend.removeVirtualOutput(monitor);
        auto second = backend.createVirtualOutput(QStringLiteral("second"), QString(), QSize(1600, 900), 1);
        OutputConfiguration secondNamed;
        secondNamed.changeSet(second)->uuid = QStringLiteral("second-uuid");
        second->applyChanges(secondNamed);
        OutputConfiguration secondReplica;
        secondReplica.changeSet(phone)->replicationSource = QStringLiteral("second-uuid");
        phone->applyChanges(secondReplica);
        QCOMPARE(phone->currentMode()->size(), QSize(3200, 900));
        QCOMPARE(phone->modes().size(), before + 2);
        // the person's mode
        const auto plain = OutputModeline(QSize(1280, 720), 60000, OutputModeline::Flags()).match(phone->modes());
        QVERIFY(plain);
        OutputConfiguration chosen;
        chosen.changeSet(phone)->currentMode = plain->modeline();
        chosen.changeSet(phone)->automaticMode = false;
        phone->applyChanges(chosen);
        QCOMPARE(phone->currentMode(), plain);
        OutputConfiguration back;
        back.changeSet(phone)->replicationSource = QString();
        phone->applyChanges(back);
        QCOMPARE(phone->currentMode(), plain);
        QVERIFY(!phone->automaticMode());
    }

    void transmissionSizePersists()
    {
        // Row 1034: the size a phone's screen is sent at is kept for that phone as its other settings are
        QTemporaryDir configHome;
        QVERIFY(configHome.isValid());
        qputenv("XDG_CONFIG_HOME", configHome.path().toUtf8());
        OutputConfigurationStore store;
        store.clear();
        VirtualBackend backend;
        const VirtualOutputProperties properties{.name = QStringLiteral("sending-phone"), .pixelSize = QSize(1920, 1080), .refreshRate = 60000, .splitEye = true};
        auto output = backend.createVirtualOutput(properties);
        auto queried = store.queryConfig({output}, false, AccelerometerOrientation::Undefined, false);
        QVERIFY(queried);
        QCOMPARE(queried->first.constChangeSet(output)->transmissionSize, std::optional<QSize>(QSize()));
        output->applyChanges(queried->first);
        QSignalSpy changed(output, &BackendOutput::transmissionSizeChanged);
        OutputConfiguration sized;
        sized.changeSet(output)->transmissionSize = QSize(1280, 720);
        output->applyChanges(sized);
        QCOMPARE(output->transmissionSize(), QSize(1280, 720));
        QCOMPARE(changed.count(), 1);
        store.storeConfig({output}, false);
        backend.removeVirtualOutput(output);
        output = backend.createVirtualOutput(properties);
        queried = store.queryConfig({output}, false, AccelerometerOrientation::Undefined, false);
        QVERIFY(queried);
        QCOMPARE(queried->first.constChangeSet(output)->transmissionSize, std::optional<QSize>(QSize(1280, 720)));
        output->applyChanges(queried->first);
        QCOMPARE(output->transmissionSize(), QSize(1280, 720));
        QSignalSpy sent(output, &BackendOutput::transmissionSentChanged);
        output->setTransmissionSent(QSize(1280, 720));
        output->setTransmissionSent(QSize(1280, 720));
        QCOMPARE(sent.count(), 1);
        OutputConfiguration automatic;
        automatic.changeSet(output)->transmissionSize = QSize();
        output->applyChanges(automatic);
        QVERIFY(output->transmissionSize().isEmpty());
        store.storeConfig({output}, false);
        backend.removeVirtualOutput(output);
        output = backend.createVirtualOutput(properties);
        queried = store.queryConfig({output}, false, AccelerometerOrientation::Undefined, false);
        QCOMPARE(queried->first.constChangeSet(output)->transmissionSize, std::optional<QSize>(QSize()));
        backend.removeVirtualOutput(output);
    }

    void swapEyesPersistsPerOutput()
    {
        QTemporaryDir configHome;
        QVERIFY(configHome.isValid());
        qputenv("XDG_CONFIG_HOME", configHome.path().toUtf8());
        VirtualBackend backend;
        auto first = backend.createVirtualOutput(VirtualOutputProperties{.name = QStringLiteral("swap-first"), .pixelSize = QSize(640, 480)});
        auto second = backend.createVirtualOutput(VirtualOutputProperties{.name = QStringLiteral("swap-second"), .pixelSize = QSize(640, 480)});
        QVERIFY(first);
        QVERIFY(second);
        const QList<BackendOutput *> outputs{first, second};
        {
            OutputConfigurationStore store;
            store.clear();
            const auto initial = store.queryConfig(outputs, false, AccelerometerOrientation::Undefined, false);
            QVERIFY(initial);
            for (auto output : outputs) {
                output->applyChanges(initial->first);
            }
        }
        QSignalSpy changed(first, &BackendOutput::stereoSwapEyesChanged);
        QVERIFY(!first->stereoSwapEyes());
        QVERIFY(!second->stereoSwapEyes());
        for (const bool swap : {true, false}) {
            OutputConfiguration config;
            config.changeSet(first)->stereoSwapEyes = swap;
            first->applyChanges(config);
            first->applyChanges(config);
            QCOMPARE(first->stereoSwapEyes(), swap);
            QVERIFY(!second->stereoSwapEyes());
            {
                OutputConfigurationStore store;
                store.storeConfig(outputs, false);
            }
            OutputConfigurationStore restored;
            const auto queried = restored.queryConfig(outputs, false, AccelerometerOrientation::Undefined, false);
            QVERIFY(queried);
            QCOMPARE(queried->first.constChangeSet(first)->stereoSwapEyes, std::optional<bool>(swap));
            QCOMPARE(queried->first.constChangeSet(second)->stereoSwapEyes, std::optional<bool>(false));
            const auto singleOutput = restored.queryConfig({first}, false, AccelerometerOrientation::Undefined, false);
            QVERIFY(singleOutput);
            QCOMPARE(singleOutput->first.constChangeSet(first)->stereoSwapEyes, std::optional<bool>(swap));
        }
        QCOMPARE(changed.count(), 2);
        backend.removeVirtualOutput(first);
        backend.removeVirtualOutput(second);
    }

    void ized3dOptionsPersistPerOutput()
    {
        QTemporaryDir configHome;
        QVERIFY(configHome.isValid());
        qputenv("XDG_CONFIG_HOME", configHome.path().toUtf8());
        VirtualBackend backend;
        auto first = backend.createVirtualOutput(VirtualOutputProperties{.name = QStringLiteral("ized-first"), .pixelSize = QSize(640, 480)});
        auto second = backend.createVirtualOutput(VirtualOutputProperties{.name = QStringLiteral("ized-second"), .pixelSize = QSize(640, 480)});
        QVERIFY(first);
        QVERIFY(second);
        const QList<BackendOutput *> outputs{first, second};
        QCOMPARE(first->ized3dMode(), Ized3dMode::CF);
        QCOMPARE(first->ized3dTransfer(), Ized3dTransfer::Linear);
        {
            OutputConfigurationStore store;
            store.clear();
            const auto initial = store.queryConfig(outputs, false, AccelerometerOrientation::Undefined, false);
            QVERIFY(initial);
            for (auto output : outputs) {
                output->applyChanges(initial->first);
            }
        }
        QSignalSpy changed(first, &BackendOutput::ized3dOptionsChanged);
        for (int mode = int(Ized3dMode::CF); mode <= int(Ized3dMode::Checkerboard); ++mode) {
            for (auto transfer : {Ized3dTransfer::Linear, Ized3dTransfer::Encoded}) {
                OutputConfiguration config;
                config.changeSet(first)->ized3dMode = Ized3dMode(mode);
                config.changeSet(first)->ized3dTransfer = transfer;
                first->applyChanges(config);
                first->applyChanges(config);
                QCOMPARE(first->ized3dMode(), Ized3dMode(mode));
                QCOMPARE(first->ized3dTransfer(), transfer);
                QCOMPARE(second->ized3dMode(), Ized3dMode::CF);
                QCOMPARE(second->ized3dTransfer(), Ized3dTransfer::Linear);
                {
                    OutputConfigurationStore store;
                    store.storeConfig(outputs, false);
                }
                OutputConfigurationStore restored;
                const auto queried = restored.queryConfig(outputs, false, AccelerometerOrientation::Undefined, false);
                QVERIFY(queried);
                QCOMPARE(queried->first.constChangeSet(first)->ized3dMode, std::optional<Ized3dMode>(Ized3dMode(mode)));
                QCOMPARE(queried->first.constChangeSet(first)->ized3dTransfer, std::optional<Ized3dTransfer>(transfer));
                QCOMPARE(queried->first.constChangeSet(second)->ized3dMode, std::optional<Ized3dMode>(Ized3dMode::CF));
                QCOMPARE(queried->first.constChangeSet(second)->ized3dTransfer, std::optional<Ized3dTransfer>(Ized3dTransfer::Linear));
                const auto singleOutput = restored.queryConfig({first}, false, AccelerometerOrientation::Undefined, false);
                QVERIFY(singleOutput);
                QCOMPARE(singleOutput->first.constChangeSet(first)->ized3dMode, std::optional<Ized3dMode>(Ized3dMode(mode)));
                QCOMPARE(singleOutput->first.constChangeSet(first)->ized3dTransfer, std::optional<Ized3dTransfer>(transfer));
            }
        }
        QCOMPARE(changed.count(), 11);
        backend.removeVirtualOutput(first);
        backend.removeVirtualOutput(second);
    }

    void nativeViewportGeometry()
    {
        VirtualBackend backend;
        const VirtualOutputProperties properties{.name = QStringLiteral("native-viewport"), .pixelSize = QSize(2400, 1080), .refreshRate = 59940, .scale = 1.25, .splitEye = true};
        auto output = backend.createVirtualOutput(properties);
        {
            TestLogicalOutput logical(output);
            logical.copyInfoFrom(output);
            QCOMPARE(logical.pixelSize(), QSize(1200, 1080));
            QCOMPARE(logical.geometryF().size(), QSizeF(960, 864));
            QCOMPARE(output->modeSize(), QSize(2400, 1080));
            OutputConfiguration rotated;
            rotated.changeSet(output)->transform = OutputTransform::Rotate90;
            output->applyChanges(rotated);
            logical.copyInfoFrom(output);
            QCOMPARE(logical.geometryF().size(), QSizeF(864, 960));
            // the plain mode of the panel's size, chosen by the person (row 1034: a mode given ends automatic mode)
            OutputConfiguration mono;
            mono.changeSet(output)->currentMode = OutputModeline(QSize(2400, 1080), 59940, OutputModeline::Flag::Preferred);
            mono.changeSet(output)->automaticMode = false;
            output->applyChanges(mono);
            logical.copyInfoFrom(output);
            QCOMPARE(logical.geometryF().size(), QSizeF(864, 1920));
        }
        backend.removeVirtualOutput(output);
    }

    // A network screen (a Cast device thrown to) is a screen like the others: it offers the 3D formats and the
    // eye swap a monitor offers, arrives in 2D at the device's own mode, and makes the format twins of that mode
    // when the person switches them on.
    void networkedOutput_data()
    {
        QTest::addColumn<bool>("drm");
        QTest::addColumn<QSize>("deviceSize");
        QTest::addColumn<uint>("refresh");
        QTest::newRow("headless-network") << false << QSize(1920, 1080) << 30000u;
        QTest::newRow("drm-network") << true << QSize(1920, 1080) << 30000u;
        // a mode two eyes wide also gets the side by side (full) twin, as a monitor's does
        QTest::newRow("headless-network-two-eyes-wide") << false << QSize(3840, 1080) << 30000u;
        QTest::newRow("drm-network-two-eyes-wide") << true << QSize(3840, 1080) << 30000u;
        // never frame sequential, even at a monitor's sequential rates: a stream sends a frame on damage, not at
        // every refresh, so alternate frames cannot carry alternate eyes
        QTest::newRow("headless-network-120hz") << false << QSize(1920, 1080) << 120000u;
    }

    void networkedOutput()
    {
        using Flag = OutputModeline::Flag;
        QFETCH(bool, drm);
        QFETCH(QSize, deviceSize);
        QFETCH(uint, refresh);
        NoScanoutBackend renderer;
        std::unique_ptr<OutputBackend> backend;
        if (drm) {
            auto drmBackend = std::make_unique<DrmBackend>(nullptr);
            drmBackend->setRenderBackend(&renderer);
            backend = std::move(drmBackend);
        } else {
            backend = std::make_unique<VirtualBackend>();
        }
        const VirtualOutputProperties properties{
            .name = QStringLiteral("cast-living-room"),
            .description = QStringLiteral("Living room TV"),
            .pixelSize = deviceSize,
            .refreshRate = refresh,
            .scale = 1,
            .networked = true,
        };
        BackendOutput *output = backend->createVirtualOutput(properties);
        QVERIFY(output);
        QVERIFY(output->isNetworked());
        QVERIFY(!output->isSplitEyeDisplay());
        QVERIFY(output->capabilities() & BackendOutput::Capability::VirtualStereo);
        QVERIFY(output->capabilities() & BackendOutput::Capability::StereoSwapEyes);
        QCOMPARE(output->modes().size(), 1);
        QVERIFY(output->currentMode()->flags().testFlag(Flag::Preferred));
        QVERIFY(!output->currentMode()->flags().testFlag(Flag::VirtualStereo));
        QVERIFY(!output->otherStereoFormats());
        QVERIFY(!output->anaglyph());
        QVERIFY(!output->hasStereoEyes());
        QCOMPARE(output->viewSize(), deviceSize);

        OutputConfiguration formats;
        formats.changeSet(output)->otherStereoFormats = true;
        formats.changeSet(output)->anaglyph = true;
        output->applyChanges(formats);
        QVERIFY(output->otherStereoFormats());
        QVERIFY(output->anaglyph());
        // a monitor's twins under a monitor's conditions: the device's mode is its native raster, so the interleaved
        // packings of a passive panel come too (left eye first: the swap gives the other order)
        QList<Flag> layouts{Flag::Stereo3DSideBySideHalf, Flag::Stereo3DTopAndBottom, Flag::Stereo3DRowsLeftFirst,
                            Flag::Stereo3DColumnsLeftFirst, Flag::Stereo3DCheckerboardLeftFirst, Flag::Stereo3DAnaglyphModern,
                            Flag::Stereo3DAnaglyphCrt};
        if (isTwoEyesWide(deviceSize)) {
            layouts << Flag::Stereo3DSideBySideFull;
        }
        const auto modes = output->modes();
        for (const Flag layout : layouts) {
            const auto twin = std::ranges::find_if(modes, [layout](const auto &mode) {
                return mode->flags().testFlag(layout) && mode->flags().testFlag(Flag::VirtualStereo);
            });
            QVERIFY2(twin != modes.end(), qPrintable(QString::number(int(layout))));
            QCOMPARE((*twin)->size(), deviceSize);
            QCOMPARE((*twin)->refreshRate(), refresh);
        }
        QCOMPARE(output->modes().size(), 1 + layouts.size());
        for (const auto &mode : modes) {
            QVERIFY(!mode->flags().testFlag(Flag::Stereo3DSequentialLeftFirst));
            QVERIFY(!mode->flags().testFlag(Flag::Stereo3DSequentialRightFirst));
        }
        if (isTwoEyesWide(deviceSize)) {
            const OutputModeline flat = output->currentMode()->modeline();
            OutputConfiguration full;
            full.changeSet(output)->currentMode = OutputModeline(deviceSize, refresh, Flag::VirtualStereo | Flag::Stereo3DSideBySideFull);
            output->applyChanges(full);
            QVERIFY(output->currentMode()->flags().testFlag(Flag::Stereo3DSideBySideFull));
            // the desktop is one eye, each half of the frame
            QCOMPARE(output->viewSize(), QSize(deviceSize.width() / 2, deviceSize.height()));
            OutputConfiguration back;
            back.changeSet(output)->currentMode = flat;
            output->applyChanges(back);
            QCOMPARE(output->viewSize(), deviceSize);
        }
        QVERIFY(!output->currentMode()->flags().testFlag(Flag::VirtualStereo));

        OutputConfiguration sideBySide;
        sideBySide.changeSet(output)->currentMode = OutputModeline(deviceSize, refresh, Flag::VirtualStereo | Flag::Stereo3DSideBySideHalf);
        output->applyChanges(sideBySide);
        QVERIFY(output->currentMode()->flags().testFlag(Flag::Stereo3DSideBySideHalf));
        QCOMPARE(output->viewSize(), deviceSize);

        OutputConfiguration swap;
        swap.changeSet(output)->stereoSwapEyes = true;
        output->applyChanges(swap);
        QVERIFY(output->stereoSwapEyes());
        QVERIFY(output->currentMode()->flags().testFlag(Flag::Stereo3DSideBySideHalf));

        OutputConfiguration off;
        off.changeSet(output)->otherStereoFormats = false;
        off.changeSet(output)->anaglyph = false;
        output->applyChanges(off);
        QCOMPARE(output->modes().size(), 1);
        QVERIFY(!output->currentMode()->flags().testFlag(Flag::VirtualStereo));
        QCOMPARE(output->currentMode()->size(), deviceSize);
        backend->removeVirtualOutput(output);
    }

    // The person's choice of a 3D format for a device comes back at the next Throw to the same device, and to no
    // other one; a choice made at another mode of the device is not forced onto a new mode.
    void networkedChoiceKeptByIdentity()
    {
        using Flag = OutputModeline::Flag;
        QTemporaryDir configHome;
        QVERIFY(configHome.isValid());
        qputenv("XDG_CONFIG_HOME", configHome.path().toUtf8());
        OutputConfigurationStore store;
        store.clear();
        VirtualBackend backend;
        const VirtualOutputProperties properties{.name = QStringLiteral("cast-den"), .description = QStringLiteral("Den TV"), .pixelSize = QSize(1280, 720), .refreshRate = 30000, .scale = 1, .networked = true};
        auto output = backend.createVirtualOutput(properties);
        auto queried = store.queryConfig({output}, false, AccelerometerOrientation::Undefined, false);
        QVERIFY(queried);
        QVERIFY(!queried->first.constChangeSet(output)->currentMode->flags().testFlag(Flag::VirtualStereo));
        output->applyChanges(queried->first);
        OutputConfiguration chosen;
        chosen.changeSet(output)->otherStereoFormats = true;
        // as Display Settings applies a mode: the current and the desired mode
        chosen.changeSet(output)->currentMode = OutputModeline(QSize(1280, 720), 30000, Flag::VirtualStereo | Flag::Stereo3DTopAndBottom);
        chosen.changeSet(output)->desiredMode = chosen.changeSet(output)->currentMode;
        chosen.changeSet(output)->stereoSwapEyes = true;
        output->applyChanges(chosen);
        QVERIFY(output->currentMode()->flags().testFlag(Flag::Stereo3DTopAndBottom));
        store.storeConfig({output}, false);
        backend.removeVirtualOutput(output);

        output = backend.createVirtualOutput(properties);
        queried = store.queryConfig({output}, false, AccelerometerOrientation::Undefined, false);
        QVERIFY(queried);
        auto changes = queried->first.constChangeSet(output);
        QVERIFY(changes->currentMode->flags().testFlag(Flag::Stereo3DTopAndBottom));
        QCOMPARE(changes->otherStereoFormats, std::optional<bool>(true));
        QCOMPARE(changes->stereoSwapEyes, std::optional<bool>(true));
        output->applyChanges(queried->first);
        QVERIFY(output->currentMode()->flags().testFlag(Flag::Stereo3DTopAndBottom));
        QVERIFY(output->stereoSwapEyes());
        backend.removeVirtualOutput(output);

        auto other = backend.createVirtualOutput(VirtualOutputProperties{.name = QStringLiteral("cast-kitchen"), .description = QStringLiteral("Kitchen TV"), .pixelSize = QSize(1280, 720), .refreshRate = 30000, .scale = 1, .networked = true});
        queried = store.queryConfig({other}, false, AccelerometerOrientation::Undefined, false);
        QVERIFY(queried);
        QVERIFY(!queried->first.constChangeSet(other)->currentMode->flags().testFlag(Flag::VirtualStereo));
        backend.removeVirtualOutput(other);

        auto otherMode = properties;
        otherMode.pixelSize = QSize(1920, 1080);
        output = backend.createVirtualOutput(otherMode);
        queried = store.queryConfig({output}, false, AccelerometerOrientation::Undefined, false);
        QVERIFY(queried);
        changes = queried->first.constChangeSet(output);
        QVERIFY(!changes->currentMode->flags().testFlag(Flag::VirtualStereo));
        QCOMPARE(changes->currentMode->size(), QSize(1920, 1080));
        backend.removeVirtualOutput(output);
    }

    void invalidProperties()
    {
        VirtualOutputProperties properties{.name = QStringLiteral("phone"), .pixelSize = QSize(2400, 1080), .splitEye = true};
        QVERIFY(properties.isValid());
        auto invalid = properties;
        invalid.name.clear();
        QVERIFY(!invalid.isValid());
        invalid = properties;
        invalid.pixelSize.setWidth(2399);
        QVERIFY(!invalid.isValid());
        invalid = properties;
        invalid.pixelSize.setHeight(0);
        QVERIFY(!invalid.isValid());
        invalid = properties;
        invalid.scale = std::numeric_limits<double>::quiet_NaN();
        QVERIFY(!invalid.isValid());
        invalid = properties;
        invalid.scale = 0;
        QVERIFY(!invalid.isValid());
        invalid = properties;
        invalid.refreshRate = std::numeric_limits<uint32_t>::max();
        QVERIFY(!invalid.isValid());
        invalid = properties;
        invalid.physicalSize = QSize(150, 0);
        QVERIFY(!invalid.isValid());
    }
};

QTEST_GUILESS_MAIN(VirtualOutputPropertiesTest)
#include "test_virtual_output_properties.moc"
