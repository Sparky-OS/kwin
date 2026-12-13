/*
    SPDX-FileCopyrightText: 2026 Daniel Campos Ramos <Capitain_Jack@yahoo.com>
    SPDX-License-Identifier: GPL-2.0-or-later
*/
#include "displayprofilerecords.h"
#include "core/backendoutput.h"
#include "utils/common.h"
#include "utils/edid.h"
#include <QDir>
#include <algorithm>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QStandardPaths>

namespace KWin
{

static const QString s_recordFolder = QStringLiteral("sparky-stereo-hardware/display-profiles");

QStringList displayProfileRecordDirectories()
{
    QStringList dirs = QStandardPaths::locateAll(QStandardPaths::GenericConfigLocation, s_recordFolder, QStandardPaths::LocateDirectory);
    dirs += QStandardPaths::locateAll(QStandardPaths::GenericDataLocation, s_recordFolder, QStandardPaths::LocateDirectory);
    return dirs;
}

static QString dmiProductName()
{
    static const QString name = [] {
        QFile file(QStringLiteral("/sys/class/dmi/id/product_name"));
        return file.open(QIODevice::ReadOnly) ? QString::fromUtf8(file.readAll()).trimmed() : QString();
    }();
    return name;
}

static std::optional<bool> recordMatches(const QJsonObject &match, const BackendOutput *output, const QString &where)
{
    static const QStringList edidKeys = {QStringLiteral("eisa_id"), QStringLiteral("product_code"), QStringLiteral("monitor_name"), QStringLiteral("serial"), QStringLiteral("edid_hash")};
    static const QStringList otherKeys = {QStringLiteral("dmi_product_name"), QStringLiteral("internal")};
    bool namesScreen = false;
    for (auto it = match.begin(); it != match.end(); ++it) {
        if (edidKeys.contains(it.key())) {
            namesScreen = true;
        } else if (!otherKeys.contains(it.key())) {
            qCWarning(KWIN_CORE) << "Display profile record" << where << "has an unknown match key" << it.key() << "and is skipped";
            return std::nullopt;
        }
    }
    if (!namesScreen) {
        qCWarning(KWIN_CORE) << "Display profile record" << where << "names no screen (eisa_id, product_code, monitor_name, serial or edid_hash) and is skipped";
        return std::nullopt;
    }
    const Edid &edid = output->edid();
    if (!edid.isValid()) {
        return false;
    }
    if (match.contains(QLatin1String("eisa_id")) && match.value(QLatin1String("eisa_id")).toString().toLatin1() != edid.eisaId()) {
        return false;
    }
    if (match.contains(QLatin1String("product_code")) && match.value(QLatin1String("product_code")).toInteger(-1) != edid.productCode()) {
        return false;
    }
    if (match.contains(QLatin1String("monitor_name")) && match.value(QLatin1String("monitor_name")).toString().toUtf8() != edid.monitorName()) {
        return false;
    }
    if (match.contains(QLatin1String("serial")) && match.value(QLatin1String("serial")).toString().toUtf8() != edid.serialNumber()) {
        return false;
    }
    if (match.contains(QLatin1String("edid_hash")) && match.value(QLatin1String("edid_hash")).toString() != edid.hash()) {
        return false;
    }
    if (match.contains(QLatin1String("internal")) && match.value(QLatin1String("internal")).toBool() != output->isInternal()) {
        return false;
    }
    if (match.contains(QLatin1String("dmi_product_name"))) {
        const QJsonArray names = match.value(QLatin1String("dmi_product_name")).toArray();
        const QString product = dmiProductName();
        if (product.isEmpty() || std::ranges::none_of(names, [&product](const QJsonValue &name) {
                return name.toString() == product;
            })) {
            return false;
        }
    }
    return true;
}

std::optional<DisplayProfileRecord> findDisplayProfileRecord(const BackendOutput *output)
{
    if (!output) {
        return std::nullopt;
    }
    const QStringList dirs = displayProfileRecordDirectories();
    for (const QString &dirPath : dirs) {
        const QDir dir(dirPath);
        const QStringList files = dir.entryList({QStringLiteral("*.json")}, QDir::Files | QDir::Readable, QDir::Name);
        for (const QString &fileName : files) {
            const QString path = dir.absoluteFilePath(fileName);
            QFile file(path);
            if (!file.open(QIODevice::ReadOnly)) {
                continue;
            }
            QJsonParseError error;
            const QJsonDocument document = QJsonDocument::fromJson(file.readAll(), &error);
            if (error.error != QJsonParseError::NoError || !document.isObject() || document.object().value(QLatin1String("version")).toInt() != 1) {
                qCWarning(KWIN_CORE) << "Display profile records" << path << "are not version 1 JSON and are skipped:" << error.errorString();
                continue;
            }
            const QJsonArray displays = document.object().value(QLatin1String("displays")).toArray();
            for (const QJsonValue &value : displays) {
                const QJsonObject record = value.toObject();
                const QString id = record.value(QLatin1String("id")).toString();
                const QString where = path + QLatin1Char('#') + id;
                static const QStringList recordKeys = {QStringLiteral("id"), QStringLiteral("match"), QStringLiteral("icc"), QStringLiteral("offer")};
                if (std::ranges::any_of(record.keys(), [](const QString &key) {
                        return !recordKeys.contains(key);
                    })) {
                    qCWarning(KWIN_CORE) << "Display profile record" << where << "has an unknown key and is skipped";
                    continue;
                }
                const QString icc = record.value(QLatin1String("icc")).toString();
                QStringList command;
                for (const QJsonValue &argument : record.value(QLatin1String("offer")).toObject().value(QLatin1String("command")).toArray()) {
                    command.append(argument.toString());
                }
                if (icc.isEmpty() && command.isEmpty()) {
                    qCWarning(KWIN_CORE) << "Display profile record" << where << "has neither an icc file nor an offer and is skipped";
                    continue;
                }
                const auto matches = recordMatches(record.value(QLatin1String("match")).toObject(), output, where);
                if (!matches.value_or(false)) {
                    continue;
                }
                return DisplayProfileRecord{
                    .id = id,
                    .recordFile = path,
                    .iccPath = icc.isEmpty() ? std::nullopt : std::make_optional(dir.absoluteFilePath(icc)),
                    .offerCommand = command,
                };
            }
        }
    }
    return std::nullopt;
}
}
