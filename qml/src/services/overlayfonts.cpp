// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (c) 2026 Makine Çeviri

#include "overlayfonts.h"

#include "apppaths.h"

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QFontDatabase>
#include <QSet>
#include <QStringList>
#include <QtGlobal>

namespace makine::overlayfonts {

namespace {

constexpr qint64 kMaxBytes = 30LL * 1024 * 1024;

bool fontSuffix(const QString& suffix)
{
    const QString s = suffix.toLower();
    return s == QLatin1String("ttf") || s == QLatin1String("otf") || s == QLatin1String("ttc");
}

QSet<QString>& added()
{
    static QSet<QString> families;
    return families;
}

// The families one file gave, remembered for families(); empty when Qt could not read it
QStringList registerFile(const QString& path)
{
    const int id = QFontDatabase::addApplicationFont(path);
    if (id < 0) return {};
    const QStringList families = QFontDatabase::applicationFontFamilies(id);
    for (const QString& f : families) added().insert(f);
    return families;
}

} // namespace

QString dir()
{
    return AppPaths::root() + QStringLiteral("/fonts");
}

void loadAll()
{
    const QDir d(dir());
    if (!d.exists()) return;
    for (const QFileInfo& f : d.entryInfoList(QDir::Files))
        if (fontSuffix(f.suffix()) && f.size() <= kMaxBytes) registerFile(f.absoluteFilePath());
}

Imported import(const QString& path)
{
    const QFileInfo src(path);
    if (!src.isFile()) return {{}, QStringLiteral("Dosya bulunamadı.")};
    if (!fontSuffix(src.suffix()))
        return {{}, QStringLiteral("Yalnızca .ttf, .otf ve .ttc yazı tipi dosyaları eklenebilir.")};
    if (src.size() > kMaxBytes) return {{}, QStringLiteral("Yazı tipi dosyası çok büyük (en çok 30 MB).")};
    QFile in(path);
    if (!in.open(QIODevice::ReadOnly)) return {{}, QStringLiteral("Dosya açılamadı.")};
    const QByteArray data = in.readAll();
    // Named by content: the same font added twice is one copy, two fonts with one file name are two
    const QString name = QString::fromLatin1(QCryptographicHash::hash(data, QCryptographicHash::Sha256).toHex().left(16))
                         + QLatin1Char('.') + src.suffix().toLower();
    if (!QDir().mkpath(dir())) return {{}, QStringLiteral("Yazı tipi klasörü oluşturulamadı.")};
    const QString target = dir() + QLatin1Char('/') + name;
    const bool existed = QFileInfo::exists(target);
    if (!existed) {
        QFile out(target);
        if (!out.open(QIODevice::WriteOnly) || out.write(data) != data.size()) {
            out.remove();
            return {{}, QStringLiteral("Yazı tipi kaydedilemedi.")};
        }
    }
    const QStringList families = registerFile(target);
    if (families.isEmpty()) {
        if (!existed) QFile::remove(target);
        return {{}, QStringLiteral("Bu dosya bir yazı tipi olarak okunamadı.")};
    }
    return {families.first(), {}};
}

QStringList families()
{
    QStringList out(added().cbegin(), added().cend());
    out.sort(Qt::CaseInsensitive);
    return out;
}

} // namespace makine::overlayfonts
