/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "kwin_wayland_test.h"
#include "backends/virtual/virtual_backend.h"
#include "core/outputconfiguration.h"
#include "outputconfigurationstore.h"
#include "utils/orientationsensor.h"
#include "wayland_server.h"
#include "workspace.h"
#include <KWayland/Client/registry.h>
#include <KWayland/Client/event_queue.h>

namespace KWin
{

class RecordedMode : public QtWayland::kde_output_device_mode_v2
{
public:
    explicit RecordedMode(::kde_output_device_mode_v2 *mode)
        : QtWayland::kde_output_device_mode_v2(mode) {}
    ~RecordedMode() override { kde_output_device_mode_v2_destroy(object()); }
    uint32_t flags = 0;
    QSize panelSize;
    QSize viewSize;
protected:
    void kde_output_device_mode_v2_size(int32_t width, int32_t height) override { panelSize = QSize(width, height); }
#ifdef KDE_OUTPUT_DEVICE_MODE_V2_VIEW_SIZE_SINCE_VERSION
    void kde_output_device_mode_v2_view_size(int32_t width, int32_t height) override { viewSize = QSize(width, height); }
#endif
    void kde_output_device_mode_v2_flags(uint32_t value) override { flags = value; }
};

class RecordedOutput : public QtWayland::kde_output_device_v2
{
public:
    explicit RecordedOutput(::kde_output_device_v2 *output)
        : QtWayland::kde_output_device_v2(output) {}
    ~RecordedOutput() override { release(); }
    std::vector<std::unique_ptr<RecordedMode>> modes;
    ::kde_output_device_mode_v2 *current = nullptr;
    int doneCount = 0;
    int currentEvents = 0;
    int toggleEvents = 0;
    uint32_t anaglyph = 0;
    uint32_t other = 0;
    QString stereoPartner;
    uint32_t stereoPairMode = 0;
    uint32_t stereoPairRole = 0;
    uint32_t stereoPairReflection = 0;
    QString uuid;
protected:
    void kde_output_device_v2_mode(::kde_output_device_mode_v2 *mode) override { modes.push_back(std::make_unique<RecordedMode>(mode)); }
    void kde_output_device_v2_current_mode(::kde_output_device_mode_v2 *mode) override { current = mode; ++currentEvents; }
    void kde_output_device_v2_done() override { ++doneCount; }
    void kde_output_device_v2_stereo_formats(uint32_t a, uint32_t o) override
    {
        ++toggleEvents;
        anaglyph = a;
        other = o;
    }
    void kde_output_device_v2_stereo_pair(const QString &partner, uint32_t mode, uint32_t role, uint32_t reflection) override
    {
        stereoPartner = partner;
        stereoPairMode = mode;
        stereoPairRole = role;
        stereoPairReflection = reflection;
    }
    void kde_output_device_v2_uuid(const QString &value) override { uuid = value; }
};

class RecordedRegistry : public QtWayland::kde_output_device_registry_v2
{
public:
    std::vector<std::unique_ptr<RecordedOutput>> outputs;
protected:
    void kde_output_device_registry_v2_output(::kde_output_device_v2 *output) override { outputs.push_back(std::make_unique<RecordedOutput>(output)); }
};

class VirtualStereoProtocolTest : public QObject
{
    Q_OBJECT
private Q_SLOTS:
    void initTestCase()
    {
        QVERIFY(waylandServer()->init(qAppName()));
        kwinApp()->start();
    }
    void init() { QVERIFY(Test::setupWaylandConnection()); }
    void cleanup() { Test::destroyWaylandConnection(); }
#ifdef KDE_OUTPUT_DEVICE_MODE_V2_VIEW_SIZE_SINCE_VERSION
    void nativeViewport()
    {
        auto backend = qobject_cast<VirtualBackend *>(kwinApp()->outputBackend());
        backend->setVirtualOutputs({});
        const VirtualOutputProperties properties{.name = QStringLiteral("protocol-phone"), .pixelSize = QSize(2400, 1080), .refreshRate = 59940, .scale = 1.25, .splitEye = true};
        auto output = backend->createVirtualOutput(properties);
        QVERIFY(output);
        auto logical = workspace()->findOutput(output);
        QVERIFY(logical);
        QCOMPARE(logical->geometryF().size(), QSizeF(960, 864));
        QCOMPARE(output->modeSize(), QSize(2400, 1080));
        QCOMPARE(output->refreshRate(), 59940);

        KWayland::Client::EventQueue queue;
        queue.setup(Test::waylandConnection());
        KWayland::Client::Registry registry;
        registry.setEventQueue(&queue);
        RecordedRegistry devices;
        connect(&registry, &KWayland::Client::Registry::interfaceAnnounced, &registry, [&](const QByteArray &interface, uint32_t name, uint32_t advertised) {
            if (interface == kde_output_device_registry_v2_interface.name) {
                QVERIFY(advertised >= 25u);
                devices.init(registry, name, 25);
            }
        });
        QSignalSpy announced(&registry, &KWayland::Client::Registry::interfacesAnnounced);
        registry.create(Test::waylandConnection());
        registry.setup();
        QVERIFY(announced.wait());
        QVERIFY(Test::waylandSync());
        QTRY_COMPARE(devices.outputs.size(), 1u);
        auto &device = *devices.outputs.front();
        QTRY_VERIFY(device.doneCount > 0);
        // row 1034: each size split-eye and plain (the panel's own per eye, 1280x720, the computer's screens), and the
        // panel's whole size as a plain mode
        QCOMPARE(device.modes.size(), size_t(output->modes().size()));
        QVERIFY(device.modes.size() >= 5u);
        const auto current = std::ranges::find_if(device.modes, [&](const auto &mode) { return mode->object() == device.current; });
        QVERIFY(current != device.modes.end());
        QCOMPARE((*current)->panelSize, QSize(2400, 1080));
        QCOMPARE((*current)->viewSize, QSize(1200, 1080));
        for (const auto &mode : device.modes) {
            QCOMPARE(mode->viewSize, mode->flags & 4 ? QSize(mode->panelSize.width() / 2, mode->panelSize.height()) : mode->panelSize);
        }
        devices.stop();
        backend->removeVirtualOutput(output);
    }
#endif
    void protocol_data()
    {
        QTest::addColumn<int>("version");
        QTest::addColumn<bool>("interlaced");
        for (const int version : {21, 23, 24, 25, 31}) {
            QTest::newRow(qPrintable(QStringLiteral("progressive-%1").arg(version))) << version << false;
            QTest::newRow(qPrintable(QStringLiteral("interlaced-%1").arg(version))) << version << true;
        }
    }
    void protocol()
    {
        QFETCH(int, version);
        QFETCH(bool, interlaced);
        using Flag = OutputModeline::Flag;
        const auto scan = interlaced ? OutputModeline::Flags(Flag::Interlaced) : OutputModeline::Flags{};
        const OutputModeline base(QSize(1920, 1080), 60000, Flag::Preferred | scan);
        const OutputModeline hdmi(base.size(), 60000, Flag::Stereo3DSideBySideHalf | scan);
        const OutputModeline twin(base.size(), 60000, Flag::VirtualStereo | Flag::Stereo3DSideBySideHalf | scan);
        const OutputModeline rows(base.size(), 60000, Flag::VirtualStereo | Flag::Stereo3DRowsLeftFirst | scan);
        auto backend = qobject_cast<VirtualBackend *>(kwinApp()->outputBackend());
        backend->setVirtualOutputs({VirtualBackend::OutputInfo{
            .size = base.size(),
            .modes = {base, hdmi, twin, rows},
            .edidIdentifierOverride = QByteArrayLiteral("VirtualStereoProtocol"),
        }});
        const auto output = backend->outputs().front();
        workspace()->outputConfigureStore()->clear();
        const auto fresh = workspace()->outputConfigureStore()->queryConfig({output}, false, AccelerometerOrientation::Undefined, false);
        QVERIFY(fresh);
        QCOMPARE(*fresh->first.constChangeSet(output)->currentMode, base);

        KWayland::Client::EventQueue queue;
        queue.setup(Test::waylandConnection());
        KWayland::Client::Registry registry;
        registry.setEventQueue(&queue);
        RecordedRegistry devices;
        std::unique_ptr<Test::WaylandOutputManagementV2> management;
        connect(&registry, &KWayland::Client::Registry::interfaceAnnounced, &registry, [&](const QByteArray &interface, uint32_t name, uint32_t advertised) {
            if (interface == kde_output_device_registry_v2_interface.name) {
                QVERIFY(advertised >= uint32_t(version));
                devices.init(registry, name, uint32_t(version));
            } else if (interface == kde_output_management_v2_interface.name) {
                management = std::make_unique<Test::WaylandOutputManagementV2>(registry, name, std::min(24u, advertised));
            }
        });
        QSignalSpy announced(&registry, &KWayland::Client::Registry::interfacesAnnounced);
        registry.create(Test::waylandConnection());
        registry.setup();
        QVERIFY(announced.wait());
        QVERIFY(Test::waylandSync());
        QTRY_COMPARE(devices.outputs.size(), 1u);
        auto &device = *devices.outputs.front();
        QTRY_VERIFY(device.doneCount > 0);
        QVERIFY(management);
        QCOMPARE(device.modes.size(), version >= 24 ? 4u : 2u);
        const uint32_t scanFlag = interlaced && version >= 31 ? 0x2000000u : 0u;
        QCOMPARE(device.modes[0]->flags, scanFlag);
        QCOMPARE(device.modes[1]->flags, 4u | scanFlag);
        QCOMPARE(device.toggleEvents, version >= 24 ? 1 : 0);
        if (version >= 24) {
            QCOMPARE(device.modes[2]->flags, 0x4004u | scanFlag);
            QCOMPARE(device.modes[3]->flags, 0x4100u | scanFlag);
            std::unique_ptr<Test::WaylandOutputConfigurationV2> config(management->createConfiguration());
            QSignalSpy applied(config.get(), &Test::WaylandOutputConfigurationV2::applied);
            config->set_stereo_formats(device.object(), 1, 0);
            config->apply();
            QVERIFY(applied.wait());
            QTRY_COMPARE(device.anaglyph, 1u);
            QCOMPARE(device.other, 0u);
            QVERIFY(output->anaglyph());
            QVERIFY(!output->otherStereoFormats());

            std::unique_ptr<Test::WaylandOutputConfigurationV2> invalid(management->createConfiguration());
            QSignalSpy failed(invalid.get(), &Test::WaylandOutputConfigurationV2::failed);
            invalid->set_stereo_formats(device.object(), 2, 1);
            invalid->apply();
            QVERIFY(failed.wait());
            QVERIFY(output->anaglyph());
            QVERIFY(!output->otherStereoFormats());
        }
        const int doneBefore = device.doneCount;
        const int currentBefore = device.currentEvents;
        OutputConfiguration activate;
        activate.changeSet(output)->currentMode = twin;
        output->applyChanges(activate);
        QVERIFY(Test::waylandSync());
        QTRY_VERIFY(device.doneCount > doneBefore);
        QTRY_COMPARE(device.currentEvents, currentBefore + 1);
        QCOMPARE(device.current, device.modes[version >= 24 ? 2 : 0]->object());
        devices.stop();
    }

    void pair()
    {
        using Flag = OutputModeline::Flag;
        const OutputModeline base(QSize(1920, 1080), 60000, Flag::Preferred);
        auto backend = qobject_cast<VirtualBackend *>(kwinApp()->outputBackend());
        backend->setVirtualOutputs({VirtualBackend::OutputInfo{.size = base.size(), .modes = {base}, .edidIdentifierOverride = QByteArrayLiteral("PairA")},
                                    VirtualBackend::OutputInfo{.size = base.size(), .modes = {base}, .edidIdentifierOverride = QByteArrayLiteral("PairB")}});
        const auto outputs = backend->outputs();
        QCOMPARE(outputs.size(), 2);
        workspace()->outputConfigureStore()->clear();

        KWayland::Client::EventQueue queue;
        queue.setup(Test::waylandConnection());
        KWayland::Client::Registry registry;
        registry.setEventQueue(&queue);
        RecordedRegistry devices;
        std::unique_ptr<Test::WaylandOutputManagementV2> management;
        connect(&registry, &KWayland::Client::Registry::interfaceAnnounced, &registry, [&](const QByteArray &interface, uint32_t name, uint32_t advertised) {
            if (interface == kde_output_device_registry_v2_interface.name) {
                devices.init(registry, name, std::min(24u, advertised));
            } else if (interface == kde_output_management_v2_interface.name) {
                management = std::make_unique<Test::WaylandOutputManagementV2>(registry, name, std::min(24u, advertised));
            }
        });
        QSignalSpy announced(&registry, &KWayland::Client::Registry::interfacesAnnounced);
        registry.create(Test::waylandConnection());
        registry.setup();
        QVERIFY(announced.wait());
        QVERIFY(Test::waylandSync());
        QTRY_COMPARE(devices.outputs.size(), 2u);
        QVERIFY(management);
        auto findDevice = [&devices](const QString &uuid) -> RecordedOutput * {
            for (const auto &device : devices.outputs) {
                if (device->uuid == uuid) {
                    return device.get();
                }
            }
            return nullptr;
        };
        auto *left = findDevice(outputs[0]->uuid());
        auto *right = findDevice(outputs[1]->uuid());
        QVERIFY(left);
        QVERIFY(right);
        QTRY_VERIFY(left->doneCount > 0 && right->doneCount > 0);

        std::unique_ptr<Test::WaylandOutputConfigurationV2> config(management->createConfiguration());
        QSignalSpy applied(config.get(), &Test::WaylandOutputConfigurationV2::applied);
        config->set_stereo_pair(left->object(), right->object(), 1, 0, 0);
        config->set_stereo_pair(right->object(), left->object(), 1, 1, 0);
        config->apply();
        QVERIFY(applied.wait());
        QTRY_COMPARE(outputs[0]->stereoPartner(), outputs[1]->uuid());
        QCOMPARE(outputs[0]->stereoPairMode(), StereoPairMode::DualProjection);
        QCOMPARE(outputs[0]->stereoPairRole(), StereoPairRole::Left);
        QCOMPARE(outputs[1]->stereoPairRole(), StereoPairRole::Right);
        QCOMPARE(left->stereoPartner, outputs[1]->uuid());
        QCOMPARE(left->stereoPairMode, 1u);
        QCOMPARE(left->stereoPairRole, 0u);
        QCOMPARE(right->stereoPairRole, 1u);

        const auto stored = workspace()->outputConfigureStore()->queryConfig(outputs, false, AccelerometerOrientation::Undefined, false);
        QVERIFY(stored);
        QCOMPARE(stored->first.constChangeSet(outputs[0])->stereoPartner.value(), outputs[1]->uuid());
        QCOMPARE(stored->first.constChangeSet(outputs[1])->stereoPartner.value(), outputs[0]->uuid());
        devices.stop();
    }
};

}

WAYLANDTEST_MAIN(KWin::VirtualStereoProtocolTest)
#include "virtual_stereo_protocol_test.moc"
