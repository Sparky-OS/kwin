/*
    SPDX-FileCopyrightText: 2026 Daniel Campos Ramos <Capitain_Jack@yahoo.com>
    SPDX-License-Identifier: GPL-2.0-or-later
*/
#pragma once
#include "kwin_export.h"
#include <optional>
#include <QString>
#include <QStringList>

namespace KWin
{
class BackendOutput;

/**
 * A colour profile the edition saved for a screen that declares no colours of its own: a record of Sparky Stereo OS's
 * hardware layer, read from sparky-stereo-hardware/display-profiles/*.json in the configuration folders and then the
 * data folders (QStandardPaths: ~/.config, /etc/xdg, ~/.local/share, /usr/local/share, /usr/share), each folder's files
 * in name order; the first record that matches the screen wins.
 *
 * A file is {"version": 1, "displays": [RECORD, ...]}. A RECORD is
 *   {"id": "NAME",
 *    "match": {"eisa_id": "APP", "product_code": 40131, "monitor_name": "Color LCD", "serial": "...",
 *              "edid_hash": "...", "dmi_product_name": ["MacBookPro9,2"], "internal": true},
 *    "icc": "FILE.icc",
 *    "offer": {"command": ["PROGRAM", "ARG", ...]}}
 * Every key of "match" that is given must match (eisa_id, product_code, monitor_name and serial are the EDID's, edid_hash
 * is KWin's hash of the whole EDID, dmi_product_name is any of /sys/class/dmi/id/product_name, internal is a built-in
 * panel), and at least one EDID key is given. "icc" is a file, absolute or next to the record file. "offer" is what gets
 * the profile with the person: a command run in their session only when they press "Get the profile" on the notice.
 * A record with another key, or with neither "icc" nor "offer", is skipped and said in KWin's log.
 */
struct DisplayProfileRecord
{
    QString id;
    QString recordFile;
    std::optional<QString> iccPath;
    QStringList offerCommand;
};

KWIN_EXPORT QStringList displayProfileRecordDirectories();
KWIN_EXPORT std::optional<DisplayProfileRecord> findDisplayProfileRecord(const BackendOutput *output);
}
