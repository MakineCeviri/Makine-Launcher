// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (c) 2026 Makine Çeviri

#include "pluginmanager.h"
#include "crashreporter.h"
#include "telemetryrules.h"
#include "apppaths.h"
#include "capturehide.h"
#include "cdnconfig.h"
#include "gameservice.h"
#include "networksecurity.h"
#include "overlayfonts.h"
#include "pluginprocess.h"
#include "pluginregistry.h"
#include "pluginupdate.h"
#include "pluginwake.h"
#include "processscanner.h"

#include <makine/plugin/abi.h>

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QColor>
#include <QDateTime>
#include <QDesktopServices>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QJsonArray>
#include <QJsonDocument>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QPointer>
#include <QSaveFile>
#include <QScreen>
#include <QSettings>
#include <QTimer>
#include <QWindow>

#include <functional>
#include <utility>

#ifdef Q_OS_WIN
#include <windows.h>
#include <dpapi.h>
#endif

using namespace makine;

namespace {

constexpr int kMaxLogLines = 500;
constexpr qint64 kMaxLogFileBytes = 1024 * 1024;
constexpr qint64 kCrashWindowMs = 5 * 60 * 1000;
constexpr int kMaxCrashes = 3;
constexpr int kRestartDelaysMs[] = {1000, 5000, 15000};
constexpr qint64 kMaxPackageBytes = 200LL * 1024 * 1024;

const QString kEnabledKey = QStringLiteral("plugins/enabled");
const QString kDeveloperModeKey = QStringLiteral("plugins/developerMode");
// Bundled plugins already enabled once: from then on the enabled list is the user's choice.
const QString kBundledSeenKey = QStringLiteral("plugins/bundledSeen");
const QString kRemoteOffKey = QStringLiteral("plugins/remoteOff");
// Bundled plugins the user removed: their files are the launcher's (read-only, back with every update), so
// "Kaldır" hides them instead: not loaded, not listed, never woken; the catalogue offers them again.
const QString kRemovedBundledKey = QStringLiteral("plugins/removedBundled");

bool removedBundled(const plugininstaller::ResolvedFolder& r)
{
    return !r.bundledDir.isEmpty() && r.folder.dir == r.bundledDir
           && QSettings().value(kRemovedBundledKey).toStringList().contains(r.id);
}

// A plugin's own data and log (uninstall with "remove data").
void removePluginData(const QString& id)
{
    QDir(AppPaths::pluginDataDir() + u'/' + id).removeRecursively();
    // The log holds whatever the plugin wrote, so it goes with the data.
    const QString log = AppPaths::logsDir() + QStringLiteral("/plugins/") + id + QStringLiteral(".log");
    QFile::remove(log);
    QFile::remove(log + QStringLiteral(".1"));
}
constexpr int kInvokeTimeoutMs = 120000;   // a screen call may wait for the user (region, login)
// A downloaded auto-update waits for its running host to be idle on two checks in a row.
constexpr int kPendingCheckMs = 30 * 1000;
constexpr int kIdleChecksBeforeRestart = 2;
// The registry is fetched 2 s after the first frame, then again this often.
constexpr int kRegistryRefreshMs = 6 * 60 * 60 * 1000;

// Read-only under MSIX: nothing is ever written here.
QString bundledRoot()
{
    return QCoreApplication::applicationDirPath() + QStringLiteral("/plugins");
}

QString key(const char* group, const QString& id)
{
    return QStringLiteral("plugins/%1/%2").arg(QLatin1String(group), id);
}

QString capabilityLabel(const QString& id)
{
    if (id == QLatin1String("network"))          return PluginManager::tr("İnternete bağlanır");
    if (id == QLatin1String("screen-capture"))   return PluginManager::tr("Ekran görüntüsü alır");
    if (id == QLatin1String("overlay"))          return PluginManager::tr("Oyunun üzerine pencere çizer");
    if (id == QLatin1String("game-files-read"))  return PluginManager::tr("Oyun klasörlerini okur");
    if (id == QLatin1String("game-files-write")) return PluginManager::tr("Oyun dosyalarını değiştirir");
    if (id == QLatin1String("process-inject"))   return PluginManager::tr("Çalışan oyuna bağlanır");
    return id;
}

QVariantList capabilityList(const QList<PluginCapability>& caps, const QStringList& skip = {})
{
    QVariantList list;
    for (const auto& c : caps)
        if (!skip.contains(c.id))
            list.append(QVariantMap{{"id", c.id}, {"label", capabilityLabel(c.id)}, {"reason", c.reason}});
    return list;
}

// Plugins speak physical pixels of the virtual desktop (the host is per-monitor
// DPI aware, so DXGI and BitBlt need no scaling); QML speaks Qt's logical pixels.
// Qt keeps each screen's top-left at its native position and scales only inside
// the screen, so the conversion is per screen around that origin.
QRect toPhysical(const QRect& logical)
{
    const QScreen* screen = QGuiApplication::screenAt(logical.center());
    if (!screen) screen = QGuiApplication::primaryScreen();
    if (!screen) return logical;
    const qreal dpr = screen->devicePixelRatio();
    const QPoint origin = screen->geometry().topLeft();
    const QPointF topLeft = QPointF(origin) + QPointF(logical.topLeft() - origin) * dpr;
    return QRect(qRound(topLeft.x()), qRound(topLeft.y()),
                 qRound(logical.width() * dpr), qRound(logical.height() * dpr));
}

QRect toLogical(const QRect& physical)
{
    for (const QScreen* screen : QGuiApplication::screens()) {
        const qreal dpr = screen->devicePixelRatio();
        const QPoint origin = screen->geometry().topLeft();
        if (!QRect(origin, screen->geometry().size() * dpr).contains(physical.center())) continue;
        const QPointF topLeft = QPointF(origin) + QPointF(physical.topLeft() - origin) / dpr;
        return QRect(qRound(topLeft.x()), qRound(topLeft.y()),
                     qRound(physical.width() / dpr), qRound(physical.height() / dpr));
    }
    return physical;
}

// overlay.show `style`: known keys only, each checked and bounded; the overlay
// falls back to its own defaults for anything left out.
QVariantMap sanitizeOverlayStyle(const QJsonObject& in)
{
    QVariantMap out;
    const auto number = [&](const char* key, double lo, double hi) {
        const QJsonValue v = in.value(QLatin1String(key));
        if (v.isDouble()) out.insert(QLatin1String(key), qBound(lo, v.toDouble(), hi));
    };
    const auto oneOf = [&](const char* key, const QStringList& allowed) {
        const QString v = in.value(QLatin1String(key)).toString();
        if (allowed.contains(v)) out.insert(QLatin1String(key), v);
    };
    const auto color = [&](const char* key) {
        const QString v = in.value(QLatin1String(key)).toString();
        if (!v.isEmpty() && v.size() <= 32 && QColor::isValidColorName(v)) out.insert(QLatin1String(key), v);
    };
    const auto flag = [&](const char* key) {
        const QJsonValue v = in.value(QLatin1String(key));
        if (v.isBool()) out.insert(QLatin1String(key), v.toBool());
    };
    oneOf("preset", {"classic", "contrast", "band", "minimal"});
    oneOf("position", {"bottom", "top", "region"});
    if (const QString font = in.value(u"font").toString(); !font.isEmpty())
        out.insert(QStringLiteral("font"), font.left(64));
    number("fontWeight", 100, 900);
    oneOf("animIn", {"fade", "slide", "pop", "none"});
    oneOf("animChange", {"fade", "none"});
    number("sizePx", 10, 96);
    number("maxLines", 1, 8);
    color("textColor");
    color("bandColor");
    number("bandOpacity", 0, 1);
    number("outlinePx", 0, 8);
    flag("shadow");
    number("widthPct", 10, 100);
    number("marginPx", 0, 400);
    flag("showSource");
    flag("showOnStream");
    number("boxX", 0, 1);
    number("boxY", 0, 1);
    return out;
}

QString appVersion()
{
    return QCoreApplication::applicationVersion();
}

// Every Makine release carries "-beta"; a plugin asking for 0.2.0 means the 0.2.0
// line, so the launcher's own pre-release tag is not held against it.
bool launcherAtLeast(const QString& minLauncher)
{
    return pluginmanifest::compareVersions(appVersion().section(u'-', 0, 0), minLauncher) >= 0;
}

QString describeStartFailure(int code, const QString& message, const QJsonValue& data)
{
    if (code == -32000) {
        switch (data.toObject().value(u"winError").toInt()) {
        case 126: return PluginManager::tr("Eklentinin ihtiyaç duyduğu bir DLL eksik; paket hatalı.");
        case 193: return PluginManager::tr("Eklenti 64 bit Windows için derlenmemiş.");
        case 2:
        case 3:   return PluginManager::tr("Eklenti dosyası bulunamadı.");
        case 0:   return PluginManager::tr("Eklenti Makine eklentisi değil: %1").arg(message);
        default:  return PluginManager::tr("Eklenti yüklenemedi (Windows hata kodu %1).")
                            .arg(data.toObject().value(u"winError").toInt());
        }
    }
    if (code == MAKINE_E_UNSUPPORTED) return PluginManager::tr("Bu eklenti Makine'nin bu sürümüyle çalışmıyor.");
    if (code == MAKINE_E_TIMEOUT) return PluginManager::tr("Eklenti zamanında başlamadı.");
    return PluginManager::tr("Eklenti başlatılamadı: %1").arg(message);
}

#ifdef Q_OS_WIN
// DPAPI, bound to the current Windows user; the plugin id is the entropy so one
// plugin's blob cannot be replayed as another's.
QByteArray dpapi(const QByteArray& data, const QByteArray& entropy, bool protect)
{
    DATA_BLOB in{static_cast<DWORD>(data.size()), reinterpret_cast<BYTE*>(const_cast<char*>(data.data()))};
    DATA_BLOB ent{static_cast<DWORD>(entropy.size()), reinterpret_cast<BYTE*>(const_cast<char*>(entropy.data()))};
    DATA_BLOB out{};
    const BOOL ok = protect
        ? CryptProtectData(&in, L"Makine plugin setting", &ent, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &out)
        : CryptUnprotectData(&in, nullptr, &ent, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &out);
    if (!ok) return {};
    QByteArray result(reinterpret_cast<const char*>(out.pbData), static_cast<qsizetype>(out.cbData));
    SecureZeroMemory(out.pbData, out.cbData);
    LocalFree(out.pbData);
    return result;
}
#else
QByteArray dpapi(const QByteArray&, const QByteArray&, bool) { return {}; }
#endif

} // namespace

PluginManager::PluginManager(QObject* parent)
    : QObject(parent)
    , m_net(new QNetworkAccessManager(this))
{
    security::installTlsPinning(m_net);
    m_registry = new PluginRegistry(m_net, this);
    connect(m_registry, &PluginRegistry::loadingChanged, this, &PluginManager::catalogChanged);
    connect(m_registry, &PluginRegistry::failed, this, &PluginManager::catalogChanged);
    connect(m_registry, &PluginRegistry::updated, this, [this] {
        emit catalogChanged();
        emit pluginsChanged();   // update flags
        autoUpdate();
    });
    m_pendingTimer = new QTimer(this);
    m_pendingTimer->setInterval(kPendingCheckMs);
    connect(m_pendingTimer, &QTimer::timeout, this, &PluginManager::applyPendingUpdates);
    m_registryTimer = new QTimer(this);
    m_registryTimer->setInterval(kRegistryRefreshMs);
    connect(m_registryTimer, &QTimer::timeout, this, &PluginManager::refreshCatalog);
}

PluginManager::~PluginManager() = default;

void PluginManager::setGameService(GameService* service)
{
    m_gameService = service;
    if (!service) return;
    connect(service, &GameService::translationInstallCompleted, this,
            [this](const QString& gameId, bool success, const QString&) {
        if (success) broadcast(QStringLiteral("translation.installed"), {{"gameId", gameId}});
    });
    connect(service, &GameService::translationUninstalled, this,
            [this](const QString& gameId, bool success, const QString&) {
        if (success) broadcast(QStringLiteral("translation.uninstalled"), {{"gameId", gameId}});
    });
}

// game.started payload and games.running result: pid/exe are optional extras (Live reads
// the PC region only while that process's window is in front)
QJsonObject PluginManager::runningGameJson() const
{
    // A game outside the catalogue has no catalogue id: "exe:<exe>", and catalog false
    if (!m_processScanner->gameRunning() && m_processScanner->otherGameRunning())
        return QJsonObject{{"gameId", m_processScanner->otherGameId()}, {"name", m_processScanner->otherGameName()},
                           {"pid", qint64(m_processScanner->otherGamePid())}, {"exe", m_processScanner->otherGameExe()},
                           {"catalog", false}};
    QJsonObject game{{"gameId", m_processScanner->runningGameId()}, {"name", m_processScanner->runningGameName()}};
    if (const quint32 pid = m_processScanner->runningPid()) game.insert(QStringLiteral("pid"), qint64(pid));
    if (const QString exe = m_processScanner->runningExeName(); !exe.isEmpty()) game.insert(QStringLiteral("exe"), exe);
    return game;
}

void PluginManager::setProcessScanner(ProcessScanner* scanner)
{
    m_processScanner = scanner;
    if (!scanner) return;
    const auto onChange = [this] {
        const QString now = m_processScanner->gameRunning() ? m_processScanner->runningGameId()
                          : m_processScanner->otherGameRunning() ? m_processScanner->otherGameId() : QString();
        if (now == m_runningGameId) return;
        if (!m_runningGameId.isEmpty())
            broadcast(QStringLiteral("game.stopped"), {{"gameId", m_runningGameId}});
        m_runningGameId = now;
        if (!now.isEmpty())
            broadcast(QStringLiteral("game.started"), runningGameJson());
    };
    connect(scanner, &ProcessScanner::runningGameChanged, this, onChange);
    connect(scanner, &ProcessScanner::gameRunningChanged, this, onChange);
    connect(scanner, &ProcessScanner::otherGameChanged, this, onChange);
    updateGameWatch();
}

// ── Lifecycle ───────────────────────────────────────────────────────────────

void PluginManager::load()
{
    m_remoteOff = QSettings().value(kRemoteOffKey).toMap();
    const QString root = AppPaths::pluginsDir();
    QDir().mkpath(root);
    plugininstaller::cleanUp(root);
    // An update cut short by exit: put the old version back if the new one never
    // landed; otherwise the new one still has to prove that it starts.
    const QString previousRoot = root + QStringLiteral("/.previous");
    for (const QString& id : QDir(previousRoot).entryList(QDir::Dirs | QDir::NoDotAndDotDot))
        if (!QFileInfo::exists(root + u'/' + id)) plugininstaller::rollback(root, id);
    for (const auto& resolved : scanAll())
        if (!removedBundled(resolved)) loadFolder(resolved);
    saveEnabled();   // bundled plugins seen for the first time are enabled now
    for (auto& [id, p] : m_plugins) {
        if (QFileInfo::exists(previousRoot + u'/' + id)) {
            if (p.enabled && !p.runsBundled()) p.updatePending = true;
            else plugininstaller::dropPrevious(root, id);
        }
    }
    emit pluginsChanged();
}

void PluginManager::afterWindowShown()
{
    if (m_started || m_shuttingDown) return;
    m_started = true;
    // The rule says no (pluginwake::Reason::Launch); asked anyway so the policy lives in one place.
    for (auto& [id, p] : m_plugins)
        if (p.enabled && p.manifest
            && pluginwake::startsHost(pluginwake::Reason::Launch, !p.bundledDir.isEmpty(), p.manifest->events))
            startPlugin(p);
    refreshCatalog();
    m_registryTimer->start();
}

void PluginManager::setRemoteSwitches(const QVariantMap& off)
{
    if (off == m_remoteOff) return;
    const QVariantMap before = std::exchange(m_remoteOff, off);
    QSettings().setValue(kRemoteOffKey, m_remoteOff);
    for (auto& [id, p] : m_plugins) {
        if (m_remoteOff.contains(id)) {
            if (p.process) stopThen(p, nullptr);   // onFinished -> park -> remote-off
            else if (p.enabled) park(p);
        } else if (before.contains(id)) {
            if (p.enabled) park(p);
            else setState(p, QStringLiteral("disabled"));
        }
    }
    emit pluginsChanged();
}

void PluginManager::shutdownAll()
{
    m_shuttingDown = true;
    for (auto& [id, p] : m_plugins)
        if (p.process) p.process->stop(1500);
    for (auto& [id, p] : m_plugins)
        if (p.process) p.process->waitForExit(2000);
}

QList<plugininstaller::ResolvedFolder> PluginManager::scanAll() const
{
    return plugininstaller::resolve(plugininstaller::scan(AppPaths::pluginsDir()),
                                    plugininstaller::scan(bundledRoot()));
}

void PluginManager::loadFolder(const plugininstaller::ResolvedFolder& resolved)
{
    const plugininstaller::InstalledFolder& folder = resolved.folder;
    const QString& id = resolved.id;
    Installed& p = m_plugins[id];
    QSettings s;
    p.id = id;
    p.dir = folder.dir;
    p.bundledDir = resolved.bundledDir;
    p.manifest = folder.manifest;
    p.enabled = s.value(kEnabledKey).toStringList().contains(id);
    if (!p.bundledDir.isEmpty()) {
        // First run with this bundled plugin: on. Later the user's choice stands.
        QStringList seen = s.value(kBundledSeenKey).toStringList();
        if (!seen.contains(id)) {
            seen.append(id);
            s.setValue(kBundledSeenKey, seen);
            p.enabled = true;
        }
    }
    // Shipped with the launcher (reviewed with it) or installed from the signed registry:
    // verified, and granted by origin whatever its manifest declares now, so a capability
    // an update adds never stops it. A file install runs with what the user granted.
    p.verified = p.runsBundled() || s.value(key("verified", id)).toBool();
    p.granted = pluginupdate::granted(p.verified, p.manifest ? p.manifest->capabilityIds() : QStringList{},
                                      s.value(key("granted", id)).toStringList());
    loadSettings(p);
    if (!p.manifest)
        setState(p, QStringLiteral("invalid"),
                 tr("Eklenti dosyaları okunamadı; kaldırıp yeniden kurun. (%1)").arg(folder.error));
    else if (!p.enabled) setState(p, QStringLiteral("disabled"));
    else park(p);
}

void PluginManager::reloadOne(const QString& id)
{
    for (const auto& resolved : scanAll())
        if (resolved.id == id && !removedBundled(resolved)) loadFolder(resolved);
}

void PluginManager::clearUiState(Installed& p)
{
    if (p.uiState.isEmpty()) return;
    p.uiState = {};
    emit pluginStateChanged(p.id);
}

void PluginManager::startPlugin(Installed& p)
{
    if (!p.enabled || p.process || !p.manifest || m_shuttingDown) return;
    const PluginManifest& m = *p.manifest;

    if (m_remoteOff.contains(p.id))
        return setState(p, QStringLiteral("remote-off"), m_remoteOff.value(p.id).toString());

    if (!launcherAtLeast(m.minLauncher))
        return setState(p, QStringLiteral("incompatible"),
                        tr("Bu eklenti Makine %1 veya daha yeni bir sürüm istiyor.").arg(m.minLauncher));
    for (const auto& c : m.capabilities)
        if (!p.granted.contains(c.id)) return setState(p, QStringLiteral("needs-consent"));
    const QString exe = hostExe();
    if (!QFileInfo::exists(exe))
        return setState(p, QStringLiteral("error"),
                        tr("makine-plugin-host.exe bulunamadı; Makine'yi yeniden kurun."));

    const QString dataDir = AppPaths::pluginDataDir() + u'/' + p.id;
    QDir().mkpath(dataDir);

    auto* proc = new PluginProcess(exe, p.dir + u'/' + m.entry, this);
    p.process = proc;
    const QString id = p.id;
    connect(proc, &PluginProcess::ready, this, [this, id, proc] { onReady(id, proc); });
    connect(proc, &PluginProcess::startFailed, this,
            [this, id, proc](int code, const QString& message, const QJsonValue& data) {
        onStartFailed(id, proc, code, message, data);
    });
    connect(proc, &PluginProcess::finished, this,
            [this, id, proc](bool requested, int) { onFinished(id, proc, requested); });
    connect(proc, &PluginProcess::callRequested, this,
            [this, id](const QJsonValue& callId, const QString& method, const QJsonValue& params) {
        onCall(id, callId, method, params);
    });
    connect(proc, &PluginProcess::eventEmitted, this,
            [this, id, proc](const QString& event, const QJsonValue& payload) {
        Installed* q = find(id);
        if (q && q->process == proc) handleRequest(*q, QJsonValue::Undefined, event, payload.toObject());
    });
    connect(proc, &PluginProcess::logLine, this, [this, id](int level, const QString& line) {
        if (Installed* q = find(id)) appendLog(*q, level, line);
    });

    const QJsonObject init{
        {"pluginId", p.id},
        {"version", m.version},
        {"launcherVersion", appVersion()},
        {"abi", static_cast<int>(MAKINE_PLUGIN_ABI_VERSION)},
        {"locale", "tr"},
        {"dataDir", QDir::toNativeSeparators(dataDir)},
        {"pluginDir", QDir::toNativeSeparators(p.dir)},
        {"settings", settingValues(p)},
        {"bundled", p.runsBundled()},
    };
    setState(p, QStringLiteral("starting"));
    appendLog(p, MAKINE_LOG_INFO, tr("Başlatılıyor: %1 %2").arg(m.name, m.version));
    proc->start(init);
}

void PluginManager::park(Installed& p)
{
    if (p.process) return;
    if (m_remoteOff.contains(p.id))
        setState(p, QStringLiteral("remote-off"), m_remoteOff.value(p.id).toString());
    else
        setState(p, QStringLiteral("idle"));
}

void PluginManager::whenReady(Installed& p, std::function<void()> run, std::function<void(const QString&)> fail)
{
    if (p.process && p.process->isReady()) return run();
    if (!p.enabled || !p.manifest) {
        if (fail) fail(tr("Eklenti kapalı."));
        return;
    }
    p.waiting.append({std::move(run), std::move(fail)});
    if (!p.process) startPlugin(p);
    if (!p.process)   // consent missing, switched off, incompatible, no host
        failWaiting(p, p.lastError.isEmpty() ? tr("Eklenti başlatılamadı.") : p.lastError);
}

void PluginManager::failWaiting(Installed& p, const QString& why)
{
    const auto waiting = std::exchange(p.waiting, {});
    for (const auto& w : waiting)
        if (w.second) w.second(why);
}

void PluginManager::stopThen(Installed& p, std::function<void()> next)
{
    if (!p.process) {
        if (next) next();
        return;
    }
    p.afterStop = std::move(next);
    setState(p, QStringLiteral("stopping"));
    p.process->stop();
}

void PluginManager::onReady(const QString& id, PluginProcess* proc)
{
    Installed* p = find(id);
    if (!p || p->process != proc) return;
    setState(*p, QStringLiteral("running"));
    appendLog(*p, MAKINE_LOG_INFO, tr("Çalışıyor."));
    if (p->updatePending) {
        p->updatePending = false;
        plugininstaller::dropPrevious(AppPaths::pluginsDir(), id);
    }
    const auto waiting = std::exchange(p->waiting, {});
    for (const auto& w : waiting) w.first();
}

void PluginManager::onStartFailed(const QString& id, PluginProcess* proc, int code,
                                  const QString& message, const QJsonValue& data)
{
    Installed* p = find(id);
    if (!p || p->process != proc) return;
    p->process = nullptr;
    proc->deleteLater();
    hideOverlayOf(id);
    clearUiState(*p);

    const QString reason = describeStartFailure(code, message, data);
    appendLog(*p, MAKINE_LOG_ERROR, QStringLiteral("%1 [%2: %3]").arg(reason).arg(code).arg(message));

    if (p->updatePending) {
        p->updatePending = false;
        // Never auto-install this version again; a newer one, or a manual update, still can.
        if (p->manifest) QSettings().setValue(key("failedVersion", id), p->manifest->version);
        if (plugininstaller::rollback(AppPaths::pluginsDir(), id)) {
            reloadOne(id);
            emit pluginsChanged();
            const QString note = tr("Yeni sürüm başlatılamadı (%1); önceki sürüme dönüldü.").arg(reason);
            if (Installed* q = find(id)) {
                appendLog(*q, MAKINE_LOG_WARN, note);
                startPlugin(*q);
                if (!q->process) failWaiting(*q, note);
            }
            emit pluginError(id, note);
            return;
        }
        // An update over the shipped copy has no .previous: fall back to the shipped one.
        if (!p->bundledDir.isEmpty() && !p->runsBundled()) {
            QString removeError;
            if (plugininstaller::remove(AppPaths::pluginsDir(), id, &removeError)) {
                reloadOne(id);
                emit pluginsChanged();
                if (Installed* q = find(id)) {
                    appendLog(*q, MAKINE_LOG_WARN,
                              tr("Yeni sürüm başlatılamadı (%1); Makine ile gelen sürüme dönüldü.").arg(reason));
                    startPlugin(*q);
                    if (!q->process) failWaiting(*q, reason);
                }
                return;
            }
        }
    }
    setState(*p, QStringLiteral("error"), reason);
    failWaiting(*p, reason);
    // A bundled plugin the player never installed shows its error on its own
    // screen and in Eklentiler, not as a toast on every start.
    if (p->bundledDir.isEmpty()) emit pluginError(id, reason);
}

void PluginManager::onFinished(const QString& id, PluginProcess* proc, bool requested)
{
    Installed* p = find(id);
    if (!p || p->process != proc) return;   // already handled by onStartFailed
    p->process = nullptr;
    proc->deleteLater();
    hideOverlayOf(id);
    clearUiState(*p);
    for (auto it = m_requests.begin(); it != m_requests.end();) {
        if (it->pluginId != id) {
            ++it;
            continue;
        }
        const int requestId = it.key();
        it = m_requests.erase(it);
        emit requestCancelled(requestId);
    }

    if (requested || m_shuttingDown) {
        appendLog(*p, MAKINE_LOG_INFO, tr("Durduruldu."));
        failWaiting(*p, tr("Eklenti durduruldu."));
        if (p->enabled) park(*p);
        else setState(*p, QStringLiteral("disabled"));
        if (auto next = std::exchange(p->afterStop, {}))
            next();   // may erase *p
        return;
    }

    // Crash: restart with back-off, give up after kMaxCrashes in the window.
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    p->crashTimes.append(now);
    p->crashTimes.removeIf([now](qint64 t) { return now - t > kCrashWindowMs; });
    appendLog(*p, MAKINE_LOG_ERROR, tr("Eklenti beklenmedik şekilde kapandı."));
    // Sentry: the first exit of a crash window, and giving up; not every restart.
    if (!p->bundledDir.isEmpty() && (p->crashTimes.size() == 1 || p->crashTimes.size() >= kMaxCrashes)) {
        const bool gaveUp = p->crashTimes.size() >= kMaxCrashes;
        CrashReporter::reportPlugin(id, p->manifest->version, gaveUp ? QStringLiteral("host_gave_up") : QStringLiteral("host_exit"),
                                    QStringLiteral("error"),
                                    gaveUp ? QStringLiteral("Plugin host exited %1 times in 5 minutes; stopped").arg(p->crashTimes.size())
                                           : QStringLiteral("Plugin host exited unexpectedly"));
    }
    if (p->crashTimes.size() >= kMaxCrashes) {
        const QString reason = tr("Eklenti 5 dakika içinde %1 kez çöktü ve durduruldu.").arg(p->crashTimes.size());
        setState(*p, QStringLiteral("crashed"), reason);
        failWaiting(*p, reason);
        if (p->bundledDir.isEmpty()) emit pluginError(id, reason);
        return;
    }
    setState(*p, QStringLiteral("starting"), tr("Eklenti çöktü; yeniden başlatılıyor."));
    const int delay = kRestartDelaysMs[qMin(p->crashTimes.size(), qsizetype(std::size(kRestartDelaysMs))) - 1];
    QTimer::singleShot(delay, this, [this, id] {
        Installed* q = find(id);
        if (q && q->enabled && !q->process && q->state == QLatin1String("starting")) startPlugin(*q);
    });
}

// ── Queries ─────────────────────────────────────────────────────────────────

PluginManager::Installed* PluginManager::find(const QString& id)
{
    const auto it = m_plugins.find(id);
    return it == m_plugins.end() ? nullptr : &it->second;
}

const PluginManager::Installed* PluginManager::find(const QString& id) const
{
    const auto it = m_plugins.find(id);
    return it == m_plugins.end() ? nullptr : &it->second;
}

QVariantMap PluginManager::toVariant(const Installed& p) const
{
    QVariantMap map{
        {"id", p.id},
        {"name", p.id},
        {"enabled", p.enabled},
        {"verified", p.verified},
        {"state", p.state},
        {"statusText", p.statusText},
        {"lastError", p.lastError},
        {"capabilities", QVariantList()},
        {"missingCapabilities", QVariantList()},
        {"actions", QVariantList()},
        {"hasSettings", false},
        {"updateAvailable", false},
        {"availableVersion", QString()},
        {"bundled", p.runsBundled()},   // the shipped copy runs: disable only, no uninstall
        {"screen", QVariantMap()},
    };
    if (!p.manifest) return map;

    const PluginManifest& m = *p.manifest;
    map["name"] = m.name;
    map["version"] = m.version;
    map["description"] = m.description;
    map["publisher"] = m.publisher;
    map["homepage"] = m.homepage;
    map["license"] = m.license;
    map["capabilities"] = capabilityList(m.capabilities);
    map["missingCapabilities"] = capabilityList(m.capabilities, p.granted);
    QVariantList actions;
    for (const auto& a : m.actions)
        actions.append(QVariantMap{{"id", a.id}, {"label", a.label}, {"description", a.description}});
    map["actions"] = actions;
    map["hasSettings"] = !m.settings.isEmpty();
    if (!m.screenTitle.isEmpty())
        map["screen"] = QVariantMap{{"title", m.screenTitle}, {"icon", m.screenIcon}};
    if (const auto* e = m_registry->find(p.id);
        e && pluginmanifest::compareVersions(e->version, m.version) > 0) {
        map["updateAvailable"] = true;
        map["availableVersion"] = e->version;
    }
    return map;
}

QVariantList PluginManager::plugins() const
{
    QVariantList list;
    for (const auto& [id, p] : m_plugins) list.append(toVariant(p));
    return list;
}

int PluginManager::updateCount() const
{
    int n = 0;
    for (const auto& [id, p] : m_plugins)
        if (const auto* e = m_registry->find(id);
            e && p.manifest && pluginmanifest::compareVersions(e->version, p.manifest->version) > 0)
            ++n;
    return n;
}

QVariantMap PluginManager::plugin(const QString& id) const
{
    const Installed* p = find(id);
    return p ? toVariant(*p) : QVariantMap{};
}

QVariantList PluginManager::screens() const
{
    QVariantList list;
    for (const auto& [id, p] : m_plugins)
        if (p.enabled && p.manifest && !p.manifest->screenTitle.isEmpty())
            list.append(QVariantMap{{"id", id}, {"title", p.manifest->screenTitle}, {"icon", p.manifest->screenIcon}});
    return list;
}

QVariantMap PluginManager::pluginState(const QString& id) const
{
    const Installed* p = find(id);
    return p ? p->uiState.toVariantMap() : QVariantMap{};
}

void PluginManager::invoke(const QString& id, const QString& method, const QVariantMap& params)
{
    Installed* p = find(id);
    if (!p) {
        emit invokeFinished(id, method, false, tr("Eklenti bulunamadı."));
        return;
    }
    // A screen asking is first use (pluginwake::Reason::Screen): the host starts here.
    whenReady(*p, [this, id, method, params] {
        Installed* q = find(id);
        if (!q || !q->process) return;
        q->process->invoke(method, QJsonObject::fromVariantMap(params),
                           [this, id, method](const QJsonValue& result, const QJsonObject& error) {
            if (!error.isEmpty()) emit invokeFinished(id, method, false, error.value(u"message").toString());
            else emit invokeFinished(id, method, true, result.toVariant());
        }, kInvokeTimeoutMs);
    }, [this, id, method](const QString& why) { emit invokeFinished(id, method, false, why); });
}

bool PluginManager::keepOutOfCapture(QObject* window, bool excluded)
{
    auto* w = qobject_cast<QWindow*>(window);
    if (!w) return false;
    unsigned long error = 0;
    // winId() creates the native window if it is not there yet. Before Windows 10 2004
    // this fails and the window simply stays capturable (WDA_NONE).
    if (capturehide::setExcluded(static_cast<std::uintptr_t>(w->winId()), excluded, &error)) {
        qCDebug(lcPlugin) << "window" << (excluded ? "excluded from" : "shown to") << "screen capture";
        return true;
    }
    qCDebug(lcPlugin) << "capture affinity not set, error" << error;
    return false;
}

QVariantMap PluginManager::importOverlayFont(const QUrl& file)
{
    const overlayfonts::Imported r = overlayfonts::import(file.isLocalFile() ? file.toLocalFile() : file.toString());
    if (r.family.isEmpty()) return {{"error", r.error}};
    qCInfo(lcPlugin) << "subtitle font added:" << r.family;
    return {{"family", r.family}};
}

QStringList PluginManager::overlayUserFonts() const
{
    return overlayfonts::families();
}

QRect PluginManager::logicalRect(const QRect& physical) const
{
    return physical.isValid() ? toLogical(physical) : QRect();
}

void PluginManager::overlayMoved(int x, int y, int width, int height)
{
    Installed* p = m_overlay.moveOwner.isEmpty() ? nullptr : find(m_overlay.moveOwner);
    m_overlay.placed = QRect(x, y, width, height);
    if (!p || !p->process || !p->process->isReady()) return;
    const QRect physical = toPhysical(QRect(x, y, width, height));
    p->process->sendEvent(QStringLiteral("overlay.moved"),
                          QJsonObject{{"x", physical.x()}, {"y", physical.y()},
                                      {"width", physical.width()}, {"height", physical.height()}});
}

bool PluginManager::openUrl(const QString& url)
{
    const QUrl u(url);
    return pluginmanifest::isAllowedOpenUrl(u) && QDesktopServices::openUrl(u);
}

QVariantList PluginManager::catalog() const
{
    QVariantList list;
    for (const auto& e : m_registry->entries()) {
        const Installed* p = find(e.id);
        const bool installed = p && p->manifest;
        QString incompatible;
        if (!pluginmanifest::isSupportedAbi(e.abi)
            || !launcherAtLeast(e.minLauncher))
            incompatible = tr("Makine'yi güncelleyin (en az %1 gerekiyor).").arg(e.minLauncher);
        list.append(QVariantMap{
            {"id", e.id},
            {"name", e.name},
            {"version", e.version},
            {"description", e.description},
            {"publisher", e.publisher},
            {"homepage", e.homepage},
            {"size", e.size},
            {"capabilities", capabilityList(e.capabilities)},
            {"installed", installed},
            {"installedVersion", installed ? p->manifest->version : QString()},
            {"updateAvailable", installed && pluginmanifest::compareVersions(e.version, p->manifest->version) > 0},
            {"compatible", incompatible.isEmpty()},
            {"incompatibleReason", incompatible},
        });
    }
    // Removed bundled plugins the registry does not list: offered again from the launcher's own copy
    const QStringList removed = QSettings().value(kRemovedBundledKey).toStringList();
    for (const auto& folder : plugininstaller::scan(bundledRoot())) {
        if (!folder.manifest || !removed.contains(folder.manifest->id) || m_registry->find(folder.manifest->id)) continue;
        const PluginManifest& m = *folder.manifest;
        list.append(QVariantMap{
            {"id", m.id}, {"name", m.name}, {"version", m.version}, {"description", m.description},
            {"publisher", m.publisher}, {"homepage", m.homepage}, {"size", 0},
            {"capabilities", capabilityList(m.capabilities)},
            {"installed", false}, {"installedVersion", QString()}, {"updateAvailable", false},
            {"compatible", true}, {"incompatibleReason", QString()}, {"bundled", true},
        });
    }
    return list;
}

bool PluginManager::catalogLoading() const { return m_registry->isLoading(); }
QString PluginManager::catalogError() const { return m_registry->lastError(); }

bool PluginManager::developerMode() const
{
    return QSettings().value(kDeveloperModeKey, false).toBool();
}

void PluginManager::setDeveloperMode(bool on)
{
    if (developerMode() == on) return;
    QSettings().setValue(kDeveloperModeKey, on);
    emit developerModeChanged();
}

QStringList PluginManager::logLines(const QString& id) const
{
    const Installed* p = find(id);
    return p ? p->log : QStringList{};
}

QVariantList PluginManager::settingsCategories() const
{
    QVariantList list;
    for (const auto& [id, p] : m_plugins) {
        if (!p.enabled || !p.manifest || (p.manifest->settings.isEmpty() && p.manifest->actions.isEmpty()))
            continue;
        list.append(QVariantMap{
            {"name", p.manifest->name},
            {"description", p.manifest->description.isEmpty() ? tr("Eklenti ayarları") : p.manifest->description},
            {"isPlugin", true},
            {"pluginId", id},
        });
    }
    return list;
}

QString PluginManager::hostExe() const
{
    return QCoreApplication::applicationDirPath() + QStringLiteral("/makine-plugin-host.exe");
}

// ── User actions ────────────────────────────────────────────────────────────

void PluginManager::refreshCatalog()
{
    m_registry->refresh();
}

void PluginManager::setEnabled(const QString& id, bool enabled)
{
    Installed* p = find(id);
    if (!p || !p->manifest || p->enabled == enabled) return;
    p->enabled = enabled;
    saveEnabled();
    if (enabled) {
        p->crashTimes.clear();
        park(*p);   // starts on first use
    } else if (p->process) {
        stopThen(*p, nullptr);
    } else {
        setState(*p, QStringLiteral("disabled"));
    }
    emit pluginsChanged();   // the sidebar lists enabled plugins only
}

void PluginManager::restart(const QString& id)
{
    Installed* p = find(id);
    if (!p || !p->enabled) return;
    p->crashTimes.clear();
    if (!p->process) return startPlugin(*p);
    stopThen(*p, [this, id] {
        if (Installed* q = find(id)) startPlugin(*q);
    });
}

void PluginManager::grantCapabilities(const QString& id)
{
    Installed* p = find(id);
    if (!p || !p->manifest) return;
    for (const auto& c : p->manifest->capabilities)
        if (!p->granted.contains(c.id)) p->granted.append(c.id);
    QSettings().setValue(key("granted", id), p->granted);
    if (p->enabled) park(*p);
    emit pluginsChanged();
}

void PluginManager::install(const QString& id)
{
    if (!m_busyId.isEmpty()) return;
    // A removed bundled plugin comes back from the launcher's own copy: no download, on as on its first run
    {
        QSettings s;
        QStringList removed = s.value(kRemovedBundledKey).toStringList();
        if (removed.removeAll(id) > 0) {
            s.setValue(kRemovedBundledKey, removed);
            QStringList enabled = s.value(kEnabledKey).toStringList();
            if (!enabled.contains(id)) enabled.append(id);
            s.setValue(kEnabledKey, enabled);
            reloadOne(id);
            if (find(id)) {
                emit pluginsChanged();
                emit catalogChanged();
                emit pluginInstalled(id);
                return;
            }
        }
    }
    const PluginRegistryEntry* found = m_registry->find(id);
    if (!found) {
        emit pluginError(id, tr("Eklenti katalogda bulunamadı."));
        return;
    }
    const PluginRegistryEntry entry = *found;   // the registry may refresh meanwhile
    if (!pluginmanifest::isSupportedAbi(entry.abi)
        || !launcherAtLeast(entry.minLauncher)) {
        emit pluginError(id, tr("Bu eklenti için Makine'yi güncelleyin."));
        return;
    }

    // An auto-update already downloaded this version: the user asked, so it goes in now.
    if (const auto it = m_pendingUpdates.find(id);
        it != m_pendingUpdates.end() && it->second.staged.manifest.version == entry.version) {
        const plugininstaller::StagedPlugin staged = it->second.staged;
        m_pendingUpdates.erase(it);
        replaceInstalled(staged, true, staged.manifest.capabilityIds());
        return;
    }
    dropPendingUpdate(id);

    setBusy(id, 0.0);
    fetchPackage(entry, true, [this](const plugininstaller::StagedPlugin& staged) {
        // Verified by the registry signature and the package hash: everything it declares is granted.
        replaceInstalled(staged, true, staged.manifest.capabilityIds());
    }, [this, id](const QString& message) {
        setBusy({}, 0.0);
        emit pluginError(id, message);
    });
}

void PluginManager::fetchPackage(const PluginRegistryEntry& entry, bool showProgress,
                                 std::function<void(const plugininstaller::StagedPlugin&)> done,
                                 std::function<void(const QString&)> fail)
{
    QNetworkRequest req{QUrl(entry.url)};
    req.setRawHeader("User-Agent", cdn::kUserAgent);
    req.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::NoLessSafeRedirectPolicy);
    auto* reply = m_net->get(req);
    connect(reply, &QNetworkReply::downloadProgress, this,
            [this, reply, entry, showProgress](qint64 received, qint64) {
        if (received > entry.size) reply->abort();
        else if (showProgress) setBusy(entry.id, 0.9 * double(received) / double(entry.size));
    });
    connect(reply, &QNetworkReply::finished, this, [reply, entry, done = std::move(done), fail = std::move(fail)] {
        reply->deleteLater();
        if (reply->error() != QNetworkReply::NoError)
            return fail(tr("İndirilemedi: %1").arg(reply->errorString()));
        const QByteArray data = reply->readAll();
        if (data.size() != entry.size
            || QCryptographicHash::hash(data, QCryptographicHash::Sha256).toHex() != entry.sha256.toLatin1())
            return fail(tr("İndirilen paket doğrulanamadı; kurulum yapılmadı."));
        QString error;
        auto staged = plugininstaller::stage(data, AppPaths::pluginsDir() + QStringLiteral("/.staging"), &error);
        if (!staged) return fail(tr("Paket açılamadı: %1").arg(error));
        if (staged->manifest.id != entry.id || staged->manifest.version != entry.version) {
            QDir(staged->dir).removeRecursively();
            return fail(tr("Paket katalogdaki eklentiyle eşleşmiyor; kurulum yapılmadı."));
        }
        done(*staged);
    });
}

// ── Automatic updates (verified plugins only) ───────────────────────────────

void PluginManager::autoUpdate()
{
    if (m_shuttingDown) return;
    const QSettings s;
    for (const auto& [id, p] : m_plugins) {
        const PluginRegistryEntry* found = m_registry->find(id);
        if (!found || !p.manifest) continue;
        const pluginupdate::Candidate candidate{
            p.manifest->version, p.verified, found->version,
            pluginmanifest::isSupportedAbi(found->abi) && launcherAtLeast(found->minLauncher),
            s.value(key("failedVersion", id)).toString()};
        if (!pluginupdate::shouldAutoUpdate(candidate)) continue;
        const QString tag = id + u'@' + found->version;
        if (m_autoFailed.contains(tag) || m_autoFetching.contains(id) || m_busyId == id) continue;
        if (const auto it = m_pendingUpdates.find(id);
            it != m_pendingUpdates.end() && it->second.staged.manifest.version == found->version)
            continue;
        dropPendingUpdate(id);   // an older download the registry has moved past

        const PluginRegistryEntry entry = *found;   // the registry may refresh meanwhile
        m_autoFetching.append(id);
        qCInfo(lcPlugin) << "auto-update: downloading" << id << entry.version;
        fetchPackage(entry, false, [this, id](const plugininstaller::StagedPlugin& staged) {
            m_autoFetching.removeAll(id);
            if (m_shuttingDown || !find(id)) {   // uninstalled meanwhile
                QDir(staged.dir).removeRecursively();
                return;
            }
            m_pendingUpdates[id] = PendingUpdate{staged, 0};
            applyPendingUpdates();
        }, [this, id, tag](const QString& message) {
            m_autoFetching.removeAll(id);
            m_autoFailed.append(tag);
            qCWarning(lcPlugin) << "auto-update of" << tag << "failed:" << message;
            if (Installed* q = find(id)) appendLog(*q, MAKINE_LOG_WARN, tr("Otomatik güncelleme yapılamadı: %1").arg(message));
        });
    }
}

void PluginManager::dropPendingUpdate(const QString& id)
{
    const auto it = m_pendingUpdates.find(id);
    if (it == m_pendingUpdates.end()) return;
    QDir(it->second.staged.dir).removeRecursively();
    m_pendingUpdates.erase(it);
    if (m_pendingUpdates.empty()) m_pendingTimer->stop();
}

void PluginManager::applyPendingUpdates()
{
    if (m_shuttingDown) return;
    for (auto it = m_pendingUpdates.begin(); it != m_pendingUpdates.end();) {
        const QString id = it->first;
        const Installed* p = find(id);
        // Uninstalled, or a manual update already put this version (or a newer one) in place.
        if (!p || (p->manifest && pluginmanifest::compareVersions(it->second.staged.manifest.version,
                                                                  p->manifest->version) <= 0)) {
            QDir(it->second.staged.dir).removeRecursively();
            it = m_pendingUpdates.erase(it);
            continue;
        }
        // One replace at a time; a manual install in progress goes first.
        if (!m_busyId.isEmpty()) break;

        bool userWaiting = !p->waiting.isEmpty();
        for (const auto& r : m_requests)
            if (r.pluginId == id) userWaiting = true;
        const pluginupdate::Activity activity{
            p->process != nullptr,
            !m_runningGameId.isEmpty(),
            (m_overlay.visible && m_overlay.owner == id) || (m_prompt.visible && m_prompt.owner == id),
            userWaiting,
            p->uiState.value(u"running").toBool() || p->uiState.value(u"busy").toBool(),
        };
        if (!pluginupdate::canReplaceNow(activity)) {
            it->second.idleChecks = 0;
            ++it;
            continue;
        }
        // A running host must stay idle for a while (two checks) before it is restarted.
        if (activity.hostRunning && ++it->second.idleChecks < kIdleChecksBeforeRestart) {
            ++it;
            continue;
        }
        const plugininstaller::StagedPlugin staged = it->second.staged;
        m_pendingUpdates.erase(it);
        qCInfo(lcPlugin) << "auto-update: installing" << id << staged.manifest.version
                         << (activity.hostRunning ? "(idle host restarts)" : "");
        replaceInstalled(staged, true, staged.manifest.capabilityIds(), true);
        break;   // replaceInstalled is busy until it is done; the timer picks up the rest
    }
    if (m_pendingUpdates.empty()) m_pendingTimer->stop();
    else if (!m_pendingTimer->isActive()) m_pendingTimer->start();
}

void PluginManager::installFromFile(const QUrl& file)
{
    if (!developerMode()) {
        emit pluginError({}, tr("Dosyadan eklenti kurmak için önce Geliştirici modunu açın."));
        return;
    }
    if (!m_busyId.isEmpty()) return;
    const QString path = file.isLocalFile() ? file.toLocalFile() : file.toString();
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly) || f.size() > kMaxPackageBytes) {
        emit pluginError({}, tr("Eklenti dosyası açılamadı: %1").arg(QFileInfo(path).fileName()));
        return;
    }
    QString error;
    auto staged = plugininstaller::stage(f.readAll(), AppPaths::pluginsDir() + QStringLiteral("/.staging"), &error);
    if (!staged) {
        emit pluginError({}, tr("Eklenti paketi geçersiz: %1").arg(error));
        return;
    }
    // Never replace a working version with one this launcher cannot run.
    if (!launcherAtLeast(staged->manifest.minLauncher)) {
        QDir(staged->dir).removeRecursively();
        emit pluginError(staged->manifest.id, tr("Bu eklenti Makine %1 veya daha yeni bir sürüm istiyor.")
                                                  .arg(staged->manifest.minLauncher));
        return;
    }
    // Unverified: nothing is granted, the user sees the capabilities and decides.
    replaceInstalled(*staged, false, {});
}

void PluginManager::replaceInstalled(const plugininstaller::StagedPlugin& staged, bool verified,
                                     const QStringList& grant, bool automatic)
{
    const QString id = staged.manifest.id;
    // A manual install or a file install supersedes a downloaded auto-update.
    if (const auto it = m_pendingUpdates.find(id);
        it != m_pendingUpdates.end() && it->second.staged.dir != staged.dir)
        dropPendingUpdate(id);
    Installed* existing = find(id);
    const bool hadWorkingVersion = existing && existing->manifest;
    const bool enable = existing ? existing->enabled : true;
    const bool wasRunning = existing && existing->process;
    setBusy(id, 0.95);

    auto commit = [this, staged, verified, grant, id, hadWorkingVersion, enable, wasRunning, automatic] {
        QString error;
        if (!plugininstaller::commit(staged, AppPaths::pluginsDir(), &error)) {
            QDir(staged.dir).removeRecursively();
            setBusy({}, 0.0);
            if (automatic) {
                m_autoFailed.append(id + u'@' + staged.manifest.version);
                qCWarning(lcPlugin) << "auto-update of" << id << "not installed:" << error;
                if (Installed* p = find(id))
                    appendLog(*p, MAKINE_LOG_WARN, tr("Otomatik güncelleme kurulamadı: %1").arg(error));
            } else {
                emit pluginError(id, tr("Kurulamadı: %1").arg(error));
            }
            if (Installed* p = find(id); p && p->enabled && wasRunning) startPlugin(*p);
            return;
        }
        QSettings s;
        s.setValue(key("verified", id), verified);
        QStringList granted = s.value(key("granted", id)).toStringList();
        for (const auto& g : grant)
            if (!granted.contains(g)) granted.append(g);
        s.setValue(key("granted", id), granted);

        reloadOne(id);
        Installed* p = find(id);
        if (!p) return setBusy({}, 0.0);
        p->enabled = enable;
        p->crashTimes.clear();
        saveEnabled();
        // Keep the replaced version only while the new one has yet to prove it starts.
        p->updatePending = hadWorkingVersion && enable;
        if (hadWorkingVersion && !enable) plugininstaller::dropPrevious(AppPaths::pluginsDir(), id);
        setBusy({}, 0.0);
        appendLog(*p, MAKINE_LOG_INFO, (automatic ? tr("Kendiliğinden güncellendi: %1") : tr("Kuruldu: %1"))
                                           .arg(p->manifest->version));
        if (p->runsBundled() && !verified) {
            // Same or older than the copy Makine ships: that one keeps running (resolve).
            const QString note = tr("Makine ile gelen %1 sürümü bu dosyadakinden yeni ya da aynı; o çalışıyor.")
                                     .arg(p->manifest->version);
            appendLog(*p, MAKINE_LOG_WARN, note);
            emit pluginError(id, note);
        } else if (hadWorkingVersion) {
            emit pluginUpdated(id, p->manifest->version, automatic);
        } else {
            emit pluginInstalled(id);
        }
        // Back up only if it was running; otherwise on first use like any other start.
        if (p->enabled && wasRunning) startPlugin(*p);
        else if (p->enabled) park(*p);
        else setState(*p, QStringLiteral("disabled"));
        emit pluginsChanged();
        emit catalogChanged();
    };

    if (existing) stopThen(*existing, commit);
    else commit();
}

void PluginManager::uninstall(const QString& id, bool removeData)
{
    Installed* p = find(id);
    if (!p) return;
    if (p->runsBundled()) {   // the shipped copy: hidden, not deleted (see kRemovedBundledKey)
        dropPendingUpdate(id);
        stopThen(*p, [this, id, removeData] {
            QSettings s;
            QStringList removed = s.value(kRemovedBundledKey).toStringList();
            if (!removed.contains(id)) removed.append(id);
            s.setValue(kRemovedBundledKey, removed);
            s.remove(key("attach", id));
            s.remove(key("failedVersion", id));
            if (removeData) removePluginData(id);
            if (Installed* q = find(id)) clearUiState(*q);
            m_plugins.erase(id);
            saveEnabled(id);
            emit pluginsChanged();
            emit catalogChanged();
        });
        return;
    }
    dropPendingUpdate(id);
    const bool wasRunning = p->process != nullptr;
    stopThen(*p, [this, id, removeData, wasRunning] {
        QString error;
        if (!plugininstaller::remove(AppPaths::pluginsDir(), id, &error)) {
            emit pluginError(id, tr("Kaldırılamadı: %1").arg(error));
            if (Installed* q = find(id); q && q->enabled && wasRunning) startPlugin(*q);
            return;
        }
        QSettings s;
        s.remove(key("verified", id));
        s.remove(key("granted", id));
        s.remove(key("attach", id));
        s.remove(key("failedVersion", id));
        if (removeData) removePluginData(id);
        // An update of a bundled plugin: the shipped copy takes over again.
        if (Installed* q = find(id); q && !q->bundledDir.isEmpty()) {
            reloadOne(id);
            appendLog(*q, MAKINE_LOG_INFO, tr("Makine ile gelen sürüme dönüldü."));
            if (q->enabled && wasRunning) startPlugin(*q);
            emit pluginsChanged();
            emit catalogChanged();
            return;
        }
        m_plugins.erase(id);
        saveEnabled(id);
        emit pluginsChanged();
        emit catalogChanged();
    });
}

void PluginManager::runAction(const QString& id, const QString& actionId)
{
    Installed* p = find(id);
    if (!p || !p->manifest) return;
    const PluginAction* action = nullptr;
    for (const auto& a : p->manifest->actions)
        if (a.id == actionId) action = &a;
    if (!action) return;
    // Pressing an action is first use (pluginwake::Reason::Action): the host starts here.
    whenReady(*p, [this, id, actionId, method = action->method] {
        Installed* q = find(id);
        if (!q || !q->process) return;
        // Long timeout: an action may wait for the user (a region pick, a consent).
        q->process->invoke(method, QJsonObject{},
                           [this, id, actionId](const QJsonValue& result, const QJsonObject& error) {
            if (!error.isEmpty()) {
                emit actionFinished(id, actionId, false, error.value(u"message").toString());
                return;
            }
            const QString message = result.isString() ? result.toString()
                                                      : result.toObject().value(u"message").toString();
            emit actionFinished(id, actionId, true, message);
        }, 120000);
    }, [this, id, actionId](const QString& why) { emit actionFinished(id, actionId, false, why); });
}

// ── Settings ────────────────────────────────────────────────────────────────

void PluginManager::loadSettings(Installed& p)
{
    QFile f(AppPaths::pluginDataDir() + u'/' + p.id + QStringLiteral("/settings.json"));
    const QJsonObject o = f.open(QIODevice::ReadOnly) ? QJsonDocument::fromJson(f.readAll()).object() : QJsonObject{};
    p.values = o.value(u"values").toObject();
    p.secrets = o.value(u"secrets").toObject();
}

void PluginManager::saveSettings(const Installed& p) const
{
    const QString dir = AppPaths::pluginDataDir() + u'/' + p.id;
    QDir().mkpath(dir);
    QSaveFile f(dir + QStringLiteral("/settings.json"));
    if (!f.open(QIODevice::WriteOnly)) return;
    f.write(QJsonDocument(QJsonObject{{"values", p.values}, {"secrets", p.secrets}}).toJson());
    f.commit();
}

QJsonObject PluginManager::settingValues(const Installed& p) const
{
    QJsonObject out;
    if (!p.manifest) return out;
    for (const QJsonObject& def : p.manifest->settings) {
        const QString k = def.value(u"key").toString();
        if (def.value(u"type").toString() == QLatin1String("secret")) {
            const QByteArray blob = QByteArray::fromBase64(p.secrets.value(k).toString().toLatin1());
            out.insert(k, blob.isEmpty() ? QString() : QString::fromUtf8(dpapi(blob, p.id.toUtf8(), false)));
        } else if (p.values.contains(k) && pluginmanifest::isValidSettingValue(def, p.values.value(k))) {
            out.insert(k, p.values.value(k));
        } else if (def.contains(u"default")) {
            out.insert(k, def.value(u"default"));
        }
    }
    return out;
}

QVariantList PluginManager::settings(const QString& id) const
{
    const Installed* p = find(id);
    if (!p || !p->manifest) return {};
    const QJsonObject values = settingValues(*p);
    QVariantList list;
    for (const QJsonObject& def : p->manifest->settings) {
        QVariantMap item = def.toVariantMap();
        const QString k = def.value(u"key").toString();
        if (def.value(u"type").toString() == QLatin1String("secret"))
            item["hasValue"] = p->secrets.contains(k);
        else
            item["value"] = values.value(k).toVariant();
        list.append(item);
    }
    return list;
}

bool PluginManager::storeSetting(Installed& p, const QString& k, const QJsonValue& v)
{
    const QJsonObject def = p.manifest ? p.manifest->setting(k) : QJsonObject{};
    if (def.isEmpty()) return false;
    if (def.value(u"type").toString() == QLatin1String("secret")) {
        const QString text = v.toString();
        if (text.isEmpty()) {
            p.secrets.remove(k);
        } else {
            const QByteArray blob = dpapi(text.toUtf8(), p.id.toUtf8(), true);
            if (blob.isEmpty()) return false;
            p.secrets.insert(k, QString::fromLatin1(blob.toBase64()));
        }
    } else {
        QJsonValue value = v;
        // Path settings arrive from QML file dialogs as file:// URLs.
        if (def.value(u"type").toString() == QLatin1String("path") && v.toString().startsWith(QLatin1String("file:")))
            value = QDir::toNativeSeparators(QUrl(v.toString()).toLocalFile());
        if (!pluginmanifest::isValidSettingValue(def, value)) return false;
        p.values.insert(k, value);
    }
    saveSettings(p);
    emit settingsChanged(p.id);
    updateGameWatch();
    return true;
}

bool PluginManager::setSetting(const QString& id, const QString& k, const QVariant& value)
{
    Installed* p = find(id);
    if (!p || !storeSetting(*p, k, QJsonValue::fromVariant(value))) return false;
    if (p->process && p->manifest->events.contains(QStringLiteral("settings.changed")))
        p->process->sendEvent(QStringLiteral("settings.changed"),
                              QJsonObject{{"key", k}, {"value", settingValues(*p).value(k)}});
    return true;
}

// ── Plugin → launcher ───────────────────────────────────────────────────────

void PluginManager::onCall(const QString& id, const QJsonValue& callId, const QString& method,
                           const QJsonValue& params)
{
    Installed* p = find(id);
    if (!p || !p->process || !p->manifest) return;
    handleRequest(*p, callId, method, params.toObject());
}

QJsonObject PluginManager::attachResult(const QString& gameId) const
{
    const QVariantMap game = m_gameService ? m_gameService->getGameById(gameId) : QVariantMap{};
    return {{"allowed", true},
            {"gameId", gameId},
            {"name", game.value("name").toString()},
            {"installPath", QDir::toNativeSeparators(game.value("installPath").toString())}};
}

void PluginManager::handleRequest(Installed& p, const QJsonValue& callId, const QString& method,
                                  const QJsonObject& params)
{
    const bool isCall = !callId.isUndefined();
    PluginProcess* proc = p.process;
    const auto reply = [&](const QJsonValue& result) {
        if (isCall && proc) proc->respond(callId, result);
    };
    const auto fail = [&](int code, const QString& message) {
        if (isCall && proc) proc->respondError(callId, code, message);
        else appendLog(p, MAKINE_LOG_WARN, QStringLiteral("%1: %2").arg(method, message));
    };
    const PluginManifest& m = *p.manifest;
    const auto needs = [&](const char* capability) {
        if (m.hasCapability(QLatin1String(capability))) return true;
        fail(MAKINE_E_DENIED, QStringLiteral("capability %1 is not declared in manifest.json").arg(capability));
        return false;
    };

    if (method == QLatin1String("settings.get")) {
        const QJsonObject all = settingValues(p);
        const QString k = params.value(u"key").toString();
        if (!all.contains(k)) return fail(MAKINE_E_NOT_FOUND, QStringLiteral("unknown setting %1").arg(k));
        return reply(all.value(k));
    }
    if (method == QLatin1String("settings.all")) return reply(settingValues(p));
    if (method == QLatin1String("settings.set")) {
        const QString k = params.value(u"key").toString();
        if (m.setting(k).isEmpty()) return fail(MAKINE_E_NOT_FOUND, QStringLiteral("unknown setting %1").arg(k));
        if (!storeSetting(p, k, params.value(u"value")))
            return fail(MAKINE_E_INVALID_ARGUMENT, QStringLiteral("value does not fit setting %1").arg(k));
        return reply(true);
    }
    if (method == QLatin1String("ui.notify")) {
        QString kind = params.value(u"kind").toString(QStringLiteral("info"));
        if (!QStringList{"info", "success", "warning", "error"}.contains(kind)) kind = QStringLiteral("info");
        emit notify(p.id, m.name, params.value(u"title").toString().left(100),
                    params.value(u"message").toString().left(500), kind);
        return reply(true);
    }
    if (method == QLatin1String("ui.setStatus")) {
        const QString text = params.value(u"text").toString().left(200);
        if (text != p.statusText) {
            p.statusText = text;
            emit pluginChanged(p.id);
        }
        return reply(true);
    }
    if (method == QLatin1String("ui.openUrl")) {
        const QUrl url(params.value(u"url").toString());
        if (!pluginmanifest::isAllowedOpenUrl(url))
            return fail(MAKINE_E_DENIED, QStringLiteral("only https://makineceviri.org/ and https://discord.com/ links open"));
        QDesktopServices::openUrl(url);
        return reply(true);
    }
    if (method == QLatin1String("ui.state")) {
        p.uiState = params;
        emit pluginStateChanged(p.id);
        return reply(true);
    }
    if (method == QLatin1String("games.running")) {
        if (!m_processScanner || (!m_processScanner->gameRunning() && !m_processScanner->otherGameRunning()))
            return reply(QJsonValue::Null);
        return reply(runningGameJson());
    }
    if (method == QLatin1String("games.list")) {
        if (!needs("game-files-read")) return;
        QJsonArray games;
        if (m_gameService)
            for (const auto& g : m_gameService->games()) {
                const QVariantMap game = g.toMap();
                games.append(QJsonObject{{"id", game.value("id").toString()},
                                         {"name", game.value("name").toString()},
                                         {"engine", game.value("engine").toString()},
                                         {"installPath", QDir::toNativeSeparators(game.value("installPath").toString())}});
            }
        return reply(games);
    }
    if (method == QLatin1String("games.requestAttach")) {
        if (!needs("process-inject")) return;
        if (!isCall) return;
        const QString gameId = params.value(u"gameId").toString();
        const QVariantMap game = m_gameService ? m_gameService->getGameById(gameId) : QVariantMap{};
        if (game.isEmpty()) return fail(MAKINE_E_NOT_FOUND, QStringLiteral("unknown game %1").arg(gameId));
        // Anti-cheat: never attach, whatever the user says. A ban is not undoable.
        const bool protectedGame = m_gameService->checkAntiCheat(gameId).value("hasAntiCheat").toBool()
            || (m_processScanner && m_processScanner->runningGameId() == gameId && m_processScanner->hasAntiCheat());
        if (protectedGame)
            return fail(MAKINE_E_DENIED, tr("Bu oyunda hile koruması var; eklentiler bağlanamaz."));
        if (QSettings().value(key("attach", p.id)).toStringList().contains(gameId))
            return reply(attachResult(gameId));
        const int requestId = m_nextRequestId++;
        m_requests.insert(requestId, {QStringLiteral("attach"), p.id, callId, gameId});
        emit attachRequested(requestId, p.id, m.name, game.value("name").toString());
        return;
    }
    if (method == QLatin1String("overlay.pickRegion")) {
        if (!needs("overlay")) return;
        if (!isCall) return;
        for (const auto& r : std::as_const(m_requests))
            if (r.kind == QLatin1String("region"))
                return fail(MAKINE_E_BUSY, QStringLiteral("a region pick is already open"));
        const QJsonObject w = params.value(u"within").toObject();
        const QRect within(w.value(u"x").toInt(), w.value(u"y").toInt(),
                           w.value(u"width").toInt(), w.value(u"height").toInt());
        const int requestId = m_nextRequestId++;
        m_requests.insert(requestId, {QStringLiteral("region"), p.id, callId, {}, within.isValid() ? within : QRect()});
        emit regionRequested(requestId, p.id, m.name);
        return;
    }
    if (method == QLatin1String("overlay.show")) {
        if (!needs("overlay")) return;
        if (m_overlay.visible && m_overlay.owner != p.id)
            return fail(MAKINE_E_BUSY, QStringLiteral("another plugin owns the overlay"));
        m_overlay.owner = p.id;
        if (params.contains(u"width") && params.contains(u"height"))
            m_overlay.region = toLogical(QRect(params.value(u"x").toInt(), params.value(u"y").toInt(),
                                               params.value(u"width").toInt(), params.value(u"height").toInt()));
        {
            const QJsonObject f = params.value(u"frame").toObject();
            const QRect frame(f.value(u"x").toInt(), f.value(u"y").toInt(), f.value(u"width").toInt(), f.value(u"height").toInt());
            m_overlay.frame = frame.isValid() ? toLogical(frame) : QRect();
        }
        {
            // Long translations: wrap to maxLines, shrink to minFontScale, widen to maxWidthFrac;
            // chunk / chunks number the parts of a split line. Every key bounded.
            const QJsonObject f = params.value(u"fit").toObject();
            QVariantMap fit;
            const auto num = [&](const char* k, double lo, double hi) {
                const QJsonValue v = f.value(QLatin1String(k));
                if (v.isDouble()) fit.insert(QLatin1String(k), qBound(lo, v.toDouble(), hi));
            };
            num("maxLines", 1, 8);
            num("minFontScale", 0.5, 1);
            num("maxWidthFrac", 0.2, 1);
            num("chunk", 0, 99);
            num("chunks", 1, 99);
            m_overlay.fit = fit;
        }
        m_overlay.text = params.value(u"text").toString().left(4000);
        m_overlay.sourceText = params.value(u"sourceText").toString().left(4000);
        m_overlay.lines.clear();
        // kind ("verified" = approved) per line, or the call's own for every line
        const QString callKind = params.value(u"kind").toString().left(32);
        for (const auto& l : params.value(u"lines").toArray()) {
            if (m_overlay.lines.size() >= 8) break;
            const QJsonObject line = l.toObject();
            m_overlay.lines.append(QVariantMap{{"text", line.value(u"text").toString().left(1000)},
                                               {"label", line.value(u"label").toString().left(64)},
                                               {"sourceText", line.value(u"sourceText").toString().left(1000)},
                                               {"kind", line.contains(u"kind") ? line.value(u"kind").toString().left(32)
                                                                               : callKind}});
        }
        m_overlay.style = sanitizeOverlayStyle(params.value(u"style").toObject());
        m_overlay.visible = true;
        emit overlayChanged();
        return reply(true);
    }
    if (method == QLatin1String("overlay.setMovable")) {
        if (!needs("overlay")) return;
        const bool on = params.value(u"on").toBool();
        // Locking again answers where the box now is: its centre as a fraction of its
        // screen (the plugin keeps it as style.boxX/boxY)
        QJsonObject result;
        if (!on && m_overlay.placed.isValid()) {
            const QPoint c = m_overlay.placed.center();
            if (const QScreen* screen = QGuiApplication::screenAt(c)) {
                const QRect g = screen->geometry();
                result = {{"x", qBound(0.0, double(c.x() - g.x()) / g.width(), 1.0)},
                          {"y", qBound(0.0, double(c.y() - g.y()) / g.height(), 1.0)}};
            }
        }
        m_overlay.movable = on;
        m_overlay.moveOwner = on ? p.id : QString();
        emit overlayChanged();
        return reply(result);
    }
    if (method == QLatin1String("overlay.hide")) {
        if (!needs("overlay")) return;
        hideOverlayOf(p.id);
        return reply(true);
    }
    // A small question in the top-left corner of the game's screen ("lock the subtitle area?"). It takes
    // clicks but never the focus (the game stays in front); the answer comes back as overlay.promptAnswered.
    if (method == QLatin1String("overlay.prompt")) {
        if (!needs("overlay")) return;
        if (m_prompt.visible && m_prompt.owner != p.id)
            return fail(MAKINE_E_BUSY, QStringLiteral("another plugin owns the prompt"));
        const QString id = params.value(u"id").toString().left(64);
        const QString text = params.value(u"text").toString().left(300);
        if (id.isEmpty() || text.isEmpty()) return fail(MAKINE_E_INVALID_ARGUMENT, QStringLiteral("id and text are required"));
        QVariantList actions;
        for (const auto& a : params.value(u"actions").toArray()) {
            if (actions.size() >= 3) break;
            const QJsonObject action = a.toObject();
            const QString actionId = action.value(u"id").toString().left(32);
            if (actionId.isEmpty()) continue;
            actions.append(QVariantMap{{"id", actionId},
                                       {"label", action.value(u"label").toString().left(40)},
                                       {"key", action.value(u"key").toString().left(8)}});
        }
        const QJsonObject n = params.value(u"near").toObject();
        const QRect nearIn(n.value(u"x").toInt(), n.value(u"y").toInt(), n.value(u"width").toInt(), n.value(u"height").toInt());
        m_prompt.owner = p.id;
        m_prompt.id = id;
        m_prompt.title = params.value(u"title").toString().left(120);
        m_prompt.text = text;
        m_prompt.actions = actions;
        m_prompt.nearRect = nearIn.isValid() ? toLogical(nearIn) : QRect();
        m_prompt.visible = true;
        emit overlayChanged();
        return reply(true);
    }
    if (method == QLatin1String("overlay.promptHide")) {
        if (!needs("overlay")) return;
        const QString id = params.value(u"id").toString();
        if (m_prompt.visible && m_prompt.owner == p.id && (id.isEmpty() || id == m_prompt.id)) {
            m_prompt.visible = false;
            emit overlayChanged();
        }
        return reply(true);
    }
    // Defect reports through the launcher's Sentry (docs/plugins/README.md): one SDK, one consent,
    // one gate. Only plugins Makine ships may use it; their reports land in our project.
    if (method.startsWith(QLatin1String("telemetry."))) {
        if (p.bundledDir.isEmpty()) return fail(MAKINE_E_DENIED, QStringLiteral("telemetry is for plugins Makine ships"));
        if (method == QLatin1String("telemetry.transaction"))
            return reply(CrashReporter::reportPluginTransaction(p.id, m.version, params));
        if (method == QLatin1String("telemetry.logs")) {
            // Answered when Sentry has replied: the plugin falls back to its own upload on false.
            QPointer<PluginProcess> target = proc;
            CrashReporter::sendPluginLogs(p.id, m.version, params.value(u"lines").toArray(),
                                          params.value(u"attributes").toObject(),
                                          [target, callId, isCall](bool sent) {
                                              if (isCall && target) target->respond(callId, sent);
                                          });
            return;
        }
        if (method != QLatin1String("telemetry.capture") && method != QLatin1String("telemetry.breadcrumb"))
            return fail(MAKINE_E_NOT_FOUND, QStringLiteral("unknown method %1").arg(method));
        if (method == QLatin1String("telemetry.breadcrumb")) {
            const QByteArray category = (QStringLiteral("plugin.") + p.id).toUtf8();
            const QByteArray message = params.value(u"message").toString().left(200).toUtf8();
            const QByteArray level = telemetryrules::pluginLevel(params.value(u"level").toString(QStringLiteral("info"))).toUtf8();
            CrashReporter::addBreadcrumb(category.constData(), message.constData(), level.constData());
            return reply(true);
        }
        const QString reason = telemetryrules::pluginToken(params.value(u"reason").toString());
        if (reason.isEmpty()) return fail(MAKINE_E_INVALID_ARGUMENT, QStringLiteral("telemetry.capture needs a reason code"));
        return reply(CrashReporter::reportPlugin(p.id, m.version, reason, params.value(u"level").toString(),
                                                 params.value(u"message").toString(), params.value(u"tags").toObject()));
    }
    fail(MAKINE_E_NOT_FOUND, QStringLiteral("unknown method %1").arg(method));
}

void PluginManager::answerAttach(int requestId, bool allow, bool remember)
{
    const UserRequest req = m_requests.take(requestId);
    Installed* p = find(req.pluginId);
    if (!p || !p->process || req.kind != QLatin1String("attach")) return;
    if (!allow) return p->process->respondError(req.callId, MAKINE_E_DENIED, QStringLiteral("the user declined"));
    if (remember) {
        QSettings s;
        QStringList games = s.value(key("attach", p->id)).toStringList();
        if (!games.contains(req.gameId)) games.append(req.gameId);
        s.setValue(key("attach", p->id), games);
    }
    p->process->respond(req.callId, attachResult(req.gameId));
}

void PluginManager::answerRegion(int requestId, int x, int y, int width, int height)
{
    const UserRequest req = m_requests.take(requestId);
    Installed* p = find(req.pluginId);
    if (!p || !p->process || req.kind != QLatin1String("region")) return;
    if (width <= 0 || height <= 0)
        return p->process->respondError(req.callId, MAKINE_E_DENIED, QStringLiteral("the user cancelled"));
    QRect physical = toPhysical(QRect(x, y, width, height));
    // overlay.pickRegion.within: a selection outside it falls back to all of it.
    if (req.within.isValid()) {
        const QRect clamped = physical.intersected(req.within);
        physical = clamped.isEmpty() ? req.within : clamped;
    }
    m_overlay.region = toLogical(physical);
    emit overlayChanged();
    p->process->respond(req.callId, QJsonObject{{"x", physical.x()}, {"y", physical.y()},
                                                {"width", physical.width()}, {"height", physical.height()}});
}

void PluginManager::broadcast(const QString& event, const QJsonObject& payload)
{
    for (auto& [id, p] : m_plugins) {
        if (!p.manifest || !p.manifest->events.contains(event)) continue;
        if (p.process && p.process->isReady()) {
            p.process->sendEvent(event, payload);
            continue;
        }
        // A declared event may wake a host that is not up yet (pluginwake.h); never before
        // the window is up, so a game already running at launch starts nothing.
        if (!m_started || !p.enabled || p.process
            || !pluginwake::startsHost(pluginwake::Reason::Event, !p.bundledDir.isEmpty(),
                                       p.manifest->events, event, p.values))
            continue;
        const QString pluginId = id;
        whenReady(p, [this, pluginId, event, payload] {
            if (Installed* q = find(pluginId); q && q->process) q->process->sendEvent(event, payload);
        }, nullptr);
    }
}

void PluginManager::hideOverlayOf(const QString& id)
{
    bool changed = false;
    if (m_overlay.owner == id && m_overlay.visible) {
        m_overlay.visible = false;
        m_overlay.owner.clear();
        changed = true;
    }
    if (m_prompt.owner == id && m_prompt.visible) {
        m_prompt.visible = false;
        changed = true;
    }
    if (changed) emit overlayChanged();
}

QVariantMap PluginManager::overlayPrompt() const
{
    if (!m_prompt.visible) return {};
    return {{"id", m_prompt.id}, {"title", m_prompt.title}, {"text", m_prompt.text},
            {"actions", m_prompt.actions}, {"near", m_prompt.nearRect}};
}

void PluginManager::answerPrompt(const QString& action)
{
    if (!m_prompt.visible) return;
    m_prompt.visible = false;
    emit overlayChanged();
    Installed* p = find(m_prompt.owner);
    if (!p || !p->process || !p->process->isReady()) return;
    p->process->sendEvent(QStringLiteral("overlay.promptAnswered"),
                          QJsonObject{{"id", m_prompt.id}, {"action", action.left(32)}});
}

// ── Helpers ─────────────────────────────────────────────────────────────────

void PluginManager::setBusy(const QString& id, double progress)
{
    m_busyId = id;
    m_busyProgress = progress;
    emit busyChanged();
}

void PluginManager::setState(Installed& p, const QString& state, const QString& error)
{
    p.state = state;
    p.lastError = error;
    if (state != QLatin1String("running")) p.statusText.clear();
    emit pluginChanged(p.id);
    updateGameWatch();
}

// The scan runs fast while a plugin that listens for game.started is up, or would be
// woken by it (its autoStart setting): game.started then arrives within ~3 s.
void PluginManager::updateGameWatch()
{
    if (!m_processScanner) return;
    bool wants = false;
    for (const auto& [id, p] : m_plugins) {
        if (!p.enabled || !p.manifest || !p.manifest->events.contains(QStringLiteral("game.started"))) continue;
        if (p.state == QLatin1String("running") || p.values.value(QLatin1String("autoStart")).toBool()) wants = true;
    }
    m_processScanner->setFastScan(wants);
}

void PluginManager::saveEnabled(const QString& forget) const
{
    QSettings s;
    QStringList enabled = s.value(kEnabledKey).toStringList();
    enabled.removeIf([this, &forget](const QString& id) { return id == forget || m_plugins.count(id) > 0; });
    for (const auto& [id, p] : m_plugins)
        if (p.enabled) enabled.append(id);
    s.setValue(kEnabledKey, enabled);
}

void PluginManager::appendLog(Installed& p, int level, const QString& line)
{
    static const char* const kLevels[] = {"DEBUG", "INFO", "WARN", "ERROR"};
    const char* levelName = kLevels[qBound(0, level, 3)];
    const QString text = line.left(2000);
    p.log.append(QStringLiteral("%1 %2 %3").arg(QDateTime::currentDateTime().toString(QStringLiteral("HH:mm:ss")),
                                                QLatin1String(levelName), text));
    if (p.log.size() > kMaxLogLines) p.log.remove(0, p.log.size() - kMaxLogLines);

    const QString dir = AppPaths::logsDir() + QStringLiteral("/plugins");
    const QString path = dir + u'/' + p.id + QStringLiteral(".log");
    if (QFileInfo(path).size() > kMaxLogFileBytes) {
        QFile::remove(path + QStringLiteral(".1"));
        QFile::rename(path, path + QStringLiteral(".1"));
    }
    QDir().mkpath(dir);
    QFile f(path);
    if (f.open(QIODevice::Append | QIODevice::Text))
        f.write(QStringLiteral("%1 %2 %3\n").arg(QDateTime::currentDateTime().toString(Qt::ISODate),
                                                 QLatin1String(levelName), text).toUtf8());
    qCDebug(lcPlugin).noquote() << p.id << levelName << text;
    emit logChanged(p.id);
}
