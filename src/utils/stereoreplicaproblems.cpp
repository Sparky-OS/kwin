/*
    SPDX-FileCopyrightText: 2026 Daniel Campos Ramos <Capitain_Jack@yahoo.com>
    SPDX-License-Identifier: GPL-2.0-or-later
*/
#include "stereoreplicaproblems.h"

#include "core/backendoutput.h"
#include "utils/common.h"
#include "utils/edid.h"

#include <QCryptographicHash>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLibrary>
#include <QProcess>

#ifndef KWIN_SPARKY_STEREO_PROBLEMS_LIBRARY
#define KWIN_SPARKY_STEREO_PROBLEMS_LIBRARY ""
#endif

namespace KWin
{

static void reportProblem(BackendOutput *output, std::optional<StereoReplicaFailure> failure, const QString &prefix, const QString &identity)
{
    // Clear a record from an earlier compositor process once too; cache both
    // transitions so the engine is not called on every successful frame.
    static QHash<QString, int> reported;
    if (!output) {
        return;
    }
    const QString key = prefix + QString::fromLatin1(QCryptographicHash::hash(identity.toUtf8(), QCryptographicHash::Sha256).toHex());
    const int state = failure ? int(*failure) + 1 : 0;
    const auto existing = reported.constFind(key);
    if (existing != reported.cend() && *existing == state) {
        return;
    }
    reported.insert(key, state);

    // Keep the engine's private library out of libkwin's ELF dependencies.
    static QLibrary library(QString::fromUtf8(KWIN_SPARKY_STEREO_PROBLEMS_LIBRARY));
    library.setLoadHints(QLibrary::PreventUnloadHint);
    using Keep = int (*)(int, const char *, const char *, const char *, const char *const *, int, const char *);
    using Clear = int (*)(int, const char *, const char *);
    const auto keep = library.fileName().isEmpty() ? nullptr : reinterpret_cast<Keep>(library.resolve("ssp_keep"));
    const auto clear = library.fileName().isEmpty() ? nullptr : reinterpret_cast<Clear>(library.resolve("ssp_clear"));
    const QByteArray id = key.toUtf8();
    int result;
    if (failure && keep) {
        const QByteArray name = output->name().toUtf8();
        const char *args[] = {name.constData(), *failure == StereoReplicaFailure::Renderer ? "@LOCAL3" : "@LOCAL4"};
        result = keep(2, "kwin-wayland", id.constData(), "LOCAL2", args, 2, nullptr);
    } else if (!failure && clear) {
        result = clear(2, "kwin-wayland", id.constData());
    } else {
        QStringList args;
        if (failure) {
            args = {QStringLiteral("keep"), QStringLiteral("--person"), QStringLiteral("--quiet"), QStringLiteral("kwin-wayland"), key,
                    QStringLiteral("LOCAL2"), output->name(), *failure == StereoReplicaFailure::Renderer ? QStringLiteral("@LOCAL3") : QStringLiteral("@LOCAL4")};
        } else {
            args = {QStringLiteral("clear"), QStringLiteral("--person"), QStringLiteral("kwin-wayland"), key};
        }
        result = QProcess::execute(QStringLiteral("/usr/bin/sparky-stereo-problems"), args);
    }
    if (result != 0) {
        qCWarning(KWIN_CORE) << "Could not" << (failure ? "tell the person about a failed stereo copy" : "clear a recovered stereo copy problem") << output->name() << result;
    }
}

void setStereoReplicaProblem(BackendOutput *output, std::optional<StereoReplicaFailure> failure, bool capture)
{
    if (!output) {
        return;
    }
    reportProblem(output, failure, capture ? QStringLiteral("stereo-capture-") : QStringLiteral("stereo-output-"), output->uuid().isEmpty() ? output->name() : output->uuid());
}

void setStereoReplicaConfigurationProblem(BackendOutput *output, std::optional<StereoReplicaFailure> failure, const QString &identity)
{
    reportProblem(output, failure, QStringLiteral("stereo-configuration-"), identity);
}

void setTransmissionSizeProblem(BackendOutput *output, std::optional<std::pair<QSize, QSize>> chosenAndSent)
{
    static QHash<QString, QString> reported;
    if (!output) {
        return;
    }
    const QString identity = output->uuid().isEmpty() ? output->name() : output->uuid();
    const QString key = QStringLiteral("transmission-size-") + QString::fromLatin1(QCryptographicHash::hash(identity.toUtf8(), QCryptographicHash::Sha256).toHex());
    auto text = [](const QSize &size) {
        return QStringLiteral("%1x%2").arg(size.width()).arg(size.height());
    };
    const QString state = chosenAndSent ? text(chosenAndSent->first) + QLatin1Char('/') + text(chosenAndSent->second) : QString();
    const auto existing = reported.constFind(key);
    if ((existing != reported.cend() && *existing == state) || (existing == reported.cend() && state.isEmpty())) {
        return;
    }
    reported.insert(key, state);
    static QLibrary library(QString::fromUtf8(KWIN_SPARKY_STEREO_PROBLEMS_LIBRARY));
    library.setLoadHints(QLibrary::PreventUnloadHint);
    using Keep = int (*)(int, const char *, const char *, const char *, const char *const *, int, const char *);
    using Clear = int (*)(int, const char *, const char *);
    const auto keep = library.fileName().isEmpty() ? nullptr : reinterpret_cast<Keep>(library.resolve("ssp_keep"));
    const auto clear = library.fileName().isEmpty() ? nullptr : reinterpret_cast<Clear>(library.resolve("ssp_clear"));
    const QByteArray id = key.toUtf8();
    int result;
    if (chosenAndSent) {
        const QByteArray name = (output->model().isEmpty() ? output->name() : output->model()).toUtf8();
        const QByteArray chosen = text(chosenAndSent->first).toUtf8();
        const QByteArray sent = text(chosenAndSent->second).toUtf8();
        if (keep) {
            const char *args[] = {name.constData(), chosen.constData(), sent.constData()};
            result = keep(2, "kwin-wayland", id.constData(), "LOCAL9", args, 3, nullptr);
        } else {
            result = QProcess::execute(QStringLiteral("/usr/bin/sparky-stereo-problems"),
                                       {QStringLiteral("keep"), QStringLiteral("--person"), QStringLiteral("--quiet"), QStringLiteral("kwin-wayland"), key,
                                        QStringLiteral("LOCAL9"), QString::fromUtf8(name), QString::fromUtf8(chosen), QString::fromUtf8(sent)});
        }
    } else if (clear) {
        result = clear(2, "kwin-wayland", id.constData());
    } else {
        result = QProcess::execute(QStringLiteral("/usr/bin/sparky-stereo-problems"), {QStringLiteral("clear"), QStringLiteral("--person"), QStringLiteral("kwin-wayland"), key});
    }
    if (result != 0) {
        qCWarning(KWIN_CORE) << "Could not" << (chosenAndSent ? "tell the person that a screen's picture is not sent at the size chosen" : "clear the told transmission size")
                             << output->name() << result;
    }
}

static const char xwaylandStoppedKey[] = "xwayland-stopped";

void setXwaylandStoppedNotice(const QString &time, const QStringList &programs)
{
    static QLibrary library(QString::fromUtf8(KWIN_SPARKY_STEREO_PROBLEMS_LIBRARY));
    library.setLoadHints(QLibrary::PreventUnloadHint);
    using Keep = int (*)(int, const char *, const char *, const char *, const char *const *, int, const char *);
    const auto keep = library.fileName().isEmpty() ? nullptr : reinterpret_cast<Keep>(library.resolve("ssp_keep"));
    // An event, not a lasting failure: a notice in the person's own store, kept until the person dismisses it. The
    // time is an argument, so a later stop replaces it and is told again even after this one was dismissed. The engine
    // is not called at KWin's start: a call there moved which of Xwayland's death signals KWin read first.
    static const char details[] = "{\"severity\":\"notice\"}";
    const QByteArray when = time.toUtf8();
    const QByteArray names = programs.isEmpty() ? QByteArrayLiteral("@LOCAL7") : programs.join(QStringLiteral(", ")).toUtf8();
    int result;
    if (keep) {
        const char *args[] = {when.constData(), names.constData()};
        result = keep(2, "kwin-wayland", xwaylandStoppedKey, "LOCAL6", args, 2, details);
    } else {
        result = QProcess::execute(QStringLiteral("/usr/bin/sparky-stereo-problems"),
                                   {QStringLiteral("keep"), QStringLiteral("--person"), QStringLiteral("--quiet"), QStringLiteral("--details"),
                                    QString::fromLatin1(details), QStringLiteral("kwin-wayland"), QString::fromLatin1(xwaylandStoppedKey),
                                    QStringLiteral("LOCAL6"), time, QString::fromUtf8(names)});
    }
    if (result != 0) {
        qCWarning(KWIN_CORE) << "Could not tell the person that Xwayland stopped and closed the X11 programs" << programs << result;
    }
}

// The colour profile notices are kept and cleared through the engine's library only: they are reported while KWin makes
// its first output configuration, at its start, where starting a process is avoided (see setXwaylandStoppedNotice).
static void keepOrClearColourProfileNotice(BackendOutput *output, const QString &prefix, const char *message, const QList<QByteArray> &arguments, const QByteArray &details)
{
    static QHash<QString, QByteArray> reported;
    if (!output) {
        return;
    }
    const QByteArray hash = output->edid().hash().toUtf8();
    const QString identity = hash.isEmpty() ? output->name() : QString::fromUtf8(hash);
    const QString key = prefix + QString::fromLatin1(QCryptographicHash::hash(identity.toUtf8(), QCryptographicHash::Sha256).toHex());
    QByteArray state = message ? QByteArray(message) : QByteArray();
    for (const QByteArray &argument : arguments) {
        state += '\n' + argument;
    }
    state += '\n' + details;
    const auto existing = reported.constFind(key);
    if (existing != reported.cend() && *existing == state) {
        return;
    }
    static QLibrary library(QString::fromUtf8(KWIN_SPARKY_STEREO_PROBLEMS_LIBRARY));
    library.setLoadHints(QLibrary::PreventUnloadHint);
    using Keep = int (*)(int, const char *, const char *, const char *, const char *const *, int, const char *);
    using Clear = int (*)(int, const char *, const char *);
    const auto keep = library.fileName().isEmpty() ? nullptr : reinterpret_cast<Keep>(library.resolve("ssp_keep"));
    const auto clear = library.fileName().isEmpty() ? nullptr : reinterpret_cast<Clear>(library.resolve("ssp_clear"));
    const QByteArray id = key.toUtf8();
    int result = -1;
    if (message && keep) {
        QList<const char *> args;
        for (const QByteArray &argument : arguments) {
            args.append(argument.constData());
        }
        result = keep(2, "kwin-wayland", id.constData(), message, args.constData(), args.size(), details.isEmpty() ? nullptr : details.constData());
    } else if (!message && clear) {
        result = clear(2, "kwin-wayland", id.constData());
    }
    if (result != 0) {
        qCWarning(KWIN_CORE) << "Could not" << (message ? "tell the person" : "clear the told") << prefix << "for" << output->name() << result;
        return;
    }
    reported.insert(key, state);
}

void setColourProfileOffer(BackendOutput *output, const QStringList &command)
{
    if (command.isEmpty()) {
        keepOrClearColourProfileNotice(output, QStringLiteral("colour-profile-offer-"), nullptr, {}, {});
        return;
    }
    const QByteArray name = (output && !output->model().isEmpty() ? output->model() : output ? output->name() : QString()).toUtf8();
    const QJsonObject action{
        {QStringLiteral("id"), QStringLiteral("get-profile")},
        {QStringLiteral("label"), QJsonArray{QStringLiteral("LOCAL12")}},
        {QStringLiteral("command"), QJsonArray::fromStringList(command)},
    };
    const QJsonObject details{
        {QStringLiteral("severity"), QStringLiteral("notice")},
        {QStringLiteral("actions"), QJsonArray{action}},
    };
    keepOrClearColourProfileNotice(output, QStringLiteral("colour-profile-offer-"), "LOCAL11", {name}, QJsonDocument(details).toJson(QJsonDocument::Compact));
}

void setColourProfileFailure(BackendOutput *output, const QString &path, std::optional<ColourProfileFailure> failure)
{
    if (!failure) {
        keepOrClearColourProfileNotice(output, QStringLiteral("colour-profile-failure-"), nullptr, {}, {});
        return;
    }
    const QByteArray name = (output && !output->model().isEmpty() ? output->model() : output ? output->name() : QString()).toUtf8();
    const QByteArray reason = *failure == ColourProfileFailure::Missing ? QByteArrayLiteral("@LOCAL15") : QByteArrayLiteral("@LOCAL16");
    keepOrClearColourProfileNotice(output, QStringLiteral("colour-profile-failure-"), "LOCAL14", {name, path.toUtf8(), reason}, {});
}
}
