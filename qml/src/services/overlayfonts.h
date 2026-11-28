// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (c) 2026 Makine Çeviri

#pragma once

#include <QString>
#include <QStringList>

namespace makine::overlayfonts {

/**
 * Typefaces the player added for subtitles ("Görünüm › Yazı tipi › Dosyadan ekle").
 *
 * A picked .ttf / .otf / .ttc is copied to <AppLocalData>/fonts and registered with the
 * application's font database, so the overlay and the preview know it by its family name
 * and a style only ever carries that name, never a path (a plugin cannot make the
 * launcher open a file). The copies are registered again at every start. Fonts installed
 * in Windows need none of this: they are in Qt.fontFamilies() already.
 */

struct Imported {
    QString family;   // empty: not added
    QString error;    // why, for the player (Turkish)
};

/// <AppLocalData>/fonts
QString dir();
/// Registers every font file in dir(); at start, after the launcher's own fonts.
void loadAll();
/// Copies `path` into dir() and registers it. Up to 30 MB; the same file twice is one copy.
Imported import(const QString& path);
/// The families the added files gave, sorted.
QStringList families();

} // namespace makine::overlayfonts
