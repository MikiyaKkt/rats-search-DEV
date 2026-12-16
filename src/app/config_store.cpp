#include "app/config_store.h"

#include "common/logging.h"
#include "common/crawler_limits.h"
#include <cmath>

#include <QDebug>
#include <QDir>
#include <QFile>
#include <QSaveFile>
#include <QJsonDocument>
#include <QJsonValue>
#include <QStandardPaths>

namespace rats {
namespace app {

namespace {

constexpr int kMinP2pConnections = 10;
constexpr int kMaxP2pConnections = 1000;

// The keys with a valid range. Applied on every write and again after a load,
// so an out-of-range value can never reach the services.
QVariant clampToRange(const QString& key, const QVariant& value)
{
    int fallback = 0, maximum = 0;
    if (key == QLatin1String("spider.metadataConcurrency")) { fallback = common::CrawlerLimits::DefaultConcurrency; maximum = common::CrawlerLimits::MaxConcurrency; }
    else if (key == QLatin1String("spider.pendingLimit")) { fallback = common::CrawlerLimits::Pending; maximum = common::CrawlerLimits::Pending; }
    else if (key == QLatin1String("spider.batchSize")) { fallback = 100; maximum = 100; }
    if (maximum) {
        // Malformed or fractional input falls back to the documented default;
        // integral values outside the range are clamped on every write path.
        bool ok = false; const double n = value.toDouble(&ok);
        if (!ok || value.metaType().id() == QMetaType::Bool || !std::isfinite(n) || std::floor(n) != n) return fallback;
        return int(qBound(1.0, n, double(maximum)));
    }
    if (key == QLatin1String("uiFontScale")) {
        return qBound(ConfigStore::kMinUiFontScale, value.toInt(), ConfigStore::kMaxUiFontScale);
    }
    if (key == QLatin1String("p2pConnections")) {
        return qBound(kMinP2pConnections, value.toInt(), kMaxP2pConnections);
    }
    if (key == QLatin1String("logMaxSizeMb")) {
        return qBound(common::kMinLogMaxSizeMb, value.toInt(), common::kMaxLogMaxSizeMb);
    }
    return value;
}

} // namespace

ConfigStore::ConfigStore(const QString& configPath, QObject* parent) : QObject(parent), configPath_(configPath)
{
    setDefaults();

    if (configPath_.isEmpty()) {
        QString dataDir = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
        QDir().mkpath(dataDir);
        configPath_ = dataDir + "/rats.json";
    }
}

ConfigStore::~ConfigStore()
{
    if (dirty_) {
        save();
    }
}

service::GlobalDownloadPolicy ConfigStore::downloadPolicy() const
{
    service::GlobalDownloadPolicy policy;
    QString error;
    service::GlobalDownloadPolicy::fromJson(config_["downloadPolicy"].toObject(), policy, error);
    return policy;
}

bool ConfigStore::setDownloadPolicy(const service::GlobalDownloadPolicy& policy)
{
    if (!policy.validate().isEmpty()) return false;
    setValue("downloadPolicy", policy.toJson().toVariantMap());
    return save();
}

void ConfigStore::setDefaults()
{
    config_ = QJsonObject { // Network
        { "httpPort", 8095 }, { "p2pPort", 4444 }, { "dhtPort", 6881 },

        // P2P
        { "p2pConnections", 10 }, { "p2pReplication", true }, { "p2pReplicationServer", true },
        { "databaseSharing", true }, { "databaseSnapshotMaxAgeHours", 6 }, { "databaseSnapshotMaxDriftPercent", 10 },

        // Indexer
        { "indexer", true }, { "trackers", true }, { "restApi", false }, { "upnp", true }, { "holePunch", true },
        { "relay", true }, { "relayServe", false },

        // Spider
        { "spider", QJsonObject { { "walkInterval", 100 }, { "metadataConcurrency", common::CrawlerLimits::DefaultConcurrency }, { "pendingLimit", common::CrawlerLimits::Pending }, { "batchSize", 100 } } },

        // Filters
        { "filters",
            QJsonObject { { "maxFiles", 0 }, { "namingRegExp", "" }, { "namingRegExpNegative", false },
                { "adultFilter", false }, { "sizeMin", 0 }, { "sizeMax", 0 }, { "contentType", "" } } },

          // Downloads
        { "downloadPath", QStandardPaths::writableLocation(QStandardPaths::DownloadLocation) },
          { "downloadPolicy", service::GlobalDownloadPolicy{}.toJson() },

        // UI
        { "language", "en" }, { "darkMode", false }, { "uiFontFamily", "" }, { "uiFontScale", kDefaultUiFontScale },
        { "safeSearch", false }, { "desktopAdultModesUnlocked", false }, { "desktopAdultMode", "hide" },
        { "searchHistory", true }, { "libraryPageSize", kDefaultLibraryPageSize }, { "trayOnClose", false }, { "trayOnMinimize", true },
        { "startMinimized", false }, { "confirmExit", true }, { "checkUpdatesOnStartup", true },

        // Legal
        { "agreementAccepted", false },

        // Logging
        { "logMaxSizeMb", common::kDefaultLogMaxSizeMb }
    };
}

bool ConfigStore::load()
{
    writable_=false;
    QFile file(configPath_);
    if (!file.exists()) {
        config_["desktopAdultModesUnlocked"] = false;
        config_["desktopAdultMode"] = domain::adultContentModeKey(domain::AdultContentMode::Hide);
        qInfo() << "Config file not found, using defaults:" << configPath_;
        writable_=true;
        return true;
    }

    if (!file.open(QIODevice::ReadOnly)) {
        qWarning() << "Failed to open config file:" << configPath_;
        return false;
    }

    QByteArray data = file.readAll();
    file.close();

    QJsonParseError error;
    QJsonDocument doc = QJsonDocument::fromJson(data, &error);
    if (error.error != QJsonParseError::NoError || !doc.isObject()) {
        qWarning() << "Failed to parse config:" << error.errorString();
        return false;
    }

    // Merge loaded config with defaults
    QJsonObject loaded = doc.object();
    if (loaded.contains("downloadPolicy")) {
        service::GlobalDownloadPolicy policy;
        QString policyError;
        if (!loaded["downloadPolicy"].isObject()
            || !service::GlobalDownloadPolicy::fromJson(loaded["downloadPolicy"].toObject(), policy, policyError)) {
            qWarning() << "Invalid downloadPolicy:" << policyError;
            return false;
        }
    }
    // Only the new, explicitly persisted keys can reopen the desktop selector.
    // The old safeSearch=false was also the default on a fresh profile.
    const bool unlocked = loaded.value("desktopAdultModesUnlocked").toBool(false);
    const auto loadedMode = domain::adultContentModeFromString(loaded.value("desktopAdultMode").toString());
    loaded["desktopAdultModesUnlocked"] = unlocked;
    loaded["desktopAdultMode"] = domain::adultContentModeKey(unlocked ? loadedMode.value_or(domain::AdultContentMode::Hide)
                                                                     : domain::AdultContentMode::Hide);
    for (auto it = loaded.begin(); it != loaded.end(); ++it) {
        if (it.value().isObject() && config_.value(it.key()).isObject()) {
            // Merge nested objects
            QJsonObject base = config_.value(it.key()).toObject();
            QJsonObject overlay = it.value().toObject();
            for (auto oit = overlay.begin(); oit != overlay.end(); ++oit) {
                base[oit.key()] = oit.value();
            }
            config_[it.key()] = base;
        } else {
            config_[it.key()] = it.value();
        }
    }

    validateAndClamp();
    qInfo() << "Config loaded from" << configPath_;
    writable_=true;
    return true;
}

bool ConfigStore::save()
{
    if(!writable_){qWarning()<<"Config requires recovery; original file preserved";return false;}
    QSaveFile file(configPath_);
    if (!file.open(QIODevice::WriteOnly)) {
        qWarning() << "Failed to save config to" << configPath_;
        return false;
    }

    QJsonDocument doc(config_);
    const auto bytes = doc.toJson(QJsonDocument::Indented);
    if (file.write(bytes) != bytes.size() || !file.commit()) return false;

    dirty_ = false;
    qInfo() << "Config saved to" << configPath_;
    return true;
}

void ConfigStore::validateAndClamp()
{
    config_["p2pConnections"]
        = QJsonValue::fromVariant(clampToRange("p2pConnections", config_["p2pConnections"].toInt()));
    config_["logMaxSizeMb"] = QJsonValue::fromVariant(
        clampToRange("logMaxSizeMb", config_["logMaxSizeMb"].toInt(common::kDefaultLogMaxSizeMb)));
    config_["uiFontScale"]
        = QJsonValue::fromVariant(clampToRange("uiFontScale", config_["uiFontScale"].toInt(kDefaultUiFontScale)));

    for (const auto& key : {"spider.metadataConcurrency", "spider.pendingLimit", "spider.batchSize"}) {
        const auto current = readJsonValue(QLatin1String(key));
        writeJsonValue(QLatin1String(key), QJsonValue::fromVariant(clampToRange(QLatin1String(key), current.toVariant())));
    }
    // Replication needs the replication server. The typed setters keep this
    // invariant on writes; this repairs a config file edited by hand.
    if (config_["p2pReplication"].toBool() && !config_["p2pReplicationServer"].toBool()) {
        config_["p2pReplicationServer"] = true;
    }
}

// ============================================================================
// Nested-aware JSON accessors
// ============================================================================

QJsonValue ConfigStore::readJsonValue(const QString& key) const
{
    int dot = key.indexOf('.');
    if (dot < 0) {
        return config_.value(key);
    }
    QString group = key.left(dot);
    QString sub = key.mid(dot + 1);
    return config_.value(group).toObject().value(sub);
}

void ConfigStore::writeJsonValue(const QString& key, const QJsonValue& jsonValue)
{
    int dot = key.indexOf('.');
    if (dot < 0) {
        config_[key] = jsonValue;
        return;
    }
    QString group = key.left(dot);
    QString sub = key.mid(dot + 1);
    QJsonObject obj = config_.value(group).toObject();
    obj[sub] = jsonValue;
    config_[group] = obj;
}

// ============================================================================
// Network Settings
// ============================================================================

int ConfigStore::httpPort() const
{
    return config_["httpPort"].toInt(8095);
}
void ConfigStore::setHttpPort(int port)
{
    setValue("httpPort", port);
}

int ConfigStore::p2pPort() const
{
    return config_["p2pPort"].toInt(4444);
}
void ConfigStore::setP2pPort(int port)
{
    setValue("p2pPort", port);
}

int ConfigStore::dhtPort() const
{
    return config_["dhtPort"].toInt(6881);
}
void ConfigStore::setDhtPort(int port)
{
    setValue("dhtPort", port);
}

// ============================================================================
// P2P Settings
// ============================================================================

int ConfigStore::p2pConnections() const
{
    return config_["p2pConnections"].toInt(10);
}
void ConfigStore::setP2pConnections(int connections)
{
    setValue("p2pConnections", connections);
}

bool ConfigStore::p2pReplication() const
{
    return config_["p2pReplication"].toBool(true);
}
void ConfigStore::setP2pReplication(bool enabled)
{
    if (enabled) {
        setP2pReplicationServer(true); // replication requires the server
    }
    setValue("p2pReplication", enabled);
}

bool ConfigStore::p2pReplicationServer() const
{
    return config_["p2pReplicationServer"].toBool(true);
}
void ConfigStore::setP2pReplicationServer(bool enabled)
{
    if (!enabled) {
        setValue("p2pReplication", false); // no server => no replication
    }
    setValue("p2pReplicationServer", enabled);
}

bool ConfigStore::databaseSharing() const
{
    return config_["databaseSharing"].toBool(true);
}
void ConfigStore::setDatabaseSharing(bool enabled)
{
    setValue("databaseSharing", enabled);
}

int ConfigStore::databaseSnapshotMaxAgeHours() const
{
    // Clamped rather than trusted: a zero would rebuild the snapshot on every
    // single request, which is the behaviour the snapshot exists to remove.
    return qBound(1, config_["databaseSnapshotMaxAgeHours"].toInt(6), 24 * 30);
}
void ConfigStore::setDatabaseSnapshotMaxAgeHours(int hours)
{
    setValue("databaseSnapshotMaxAgeHours", hours);
}

int ConfigStore::databaseSnapshotMaxDriftPercent() const
{
    return qBound(1, config_["databaseSnapshotMaxDriftPercent"].toInt(10), 100);
}
void ConfigStore::setDatabaseSnapshotMaxDriftPercent(int percent)
{
    setValue("databaseSnapshotMaxDriftPercent", percent);
}

// ============================================================================
// Indexer Settings
// ============================================================================

bool ConfigStore::indexerEnabled() const
{
    return config_["indexer"].toBool(true);
}
void ConfigStore::setIndexerEnabled(bool enabled)
{
    setValue("indexer", enabled);
}

bool ConfigStore::trackersEnabled() const
{
    return config_["trackers"].toBool(true);
}
void ConfigStore::setTrackersEnabled(bool enabled)
{
    setValue("trackers", enabled);
}

bool ConfigStore::restApiEnabled() const
{
    return config_["restApi"].toBool(false);
}
void ConfigStore::setRestApiEnabled(bool enabled)
{
    setValue("restApi", enabled);
}

bool ConfigStore::upnpEnabled() const
{
    return config_["upnp"].toBool(true);
}

bool ConfigStore::holePunchEnabled() const
{
    return config_["holePunch"].toBool(true);
}

bool ConfigStore::relayEnabled() const
{
    return config_["relay"].toBool(true);
}

bool ConfigStore::relayServeEnabled() const
{
    return config_["relayServe"].toBool(false);
}

// ============================================================================
// Spider Settings
// ============================================================================

int ConfigStore::spiderWalkInterval() const
{
    return config_["spider"].toObject()["walkInterval"].toInt(100);
}
void ConfigStore::setSpiderWalkInterval(int interval)
{
    setValue("spider.walkInterval", interval);
}

int ConfigStore::spiderMetadataConcurrency() const { return config_["spider"].toObject()["metadataConcurrency"].toInt(common::CrawlerLimits::DefaultConcurrency); }
void ConfigStore::setSpiderMetadataConcurrency(int value) { setValue("spider.metadataConcurrency", value); }
int ConfigStore::spiderPendingLimit() const { return config_["spider"].toObject()["pendingLimit"].toInt(common::CrawlerLimits::Pending); }
void ConfigStore::setSpiderPendingLimit(int value) { setValue("spider.pendingLimit", value); }
int ConfigStore::spiderBatchSize() const { return config_["spider"].toObject()["batchSize"].toInt(100); }
void ConfigStore::setSpiderBatchSize(int value) { setValue("spider.batchSize", value); }

// ============================================================================
// Filter Settings
// ============================================================================

int ConfigStore::filtersMaxFiles() const
{
    return config_["filters"].toObject()["maxFiles"].toInt(0);
}
void ConfigStore::setFiltersMaxFiles(int max)
{
    setValue("filters.maxFiles", max);
}

QString ConfigStore::filtersNamingRegExp() const
{
    return config_["filters"].toObject()["namingRegExp"].toString();
}
void ConfigStore::setFiltersNamingRegExp(const QString& regexp)
{
    setValue("filters.namingRegExp", regexp);
}

bool ConfigStore::filtersNamingRegExpNegative() const
{
    return config_["filters"].toObject()["namingRegExpNegative"].toBool(false);
}
void ConfigStore::setFiltersNamingRegExpNegative(bool negative)
{
    setValue("filters.namingRegExpNegative", negative);
}

bool ConfigStore::filtersAdultFilter() const
{
    return config_["filters"].toObject()["adultFilter"].toBool(false);
}
void ConfigStore::setFiltersAdultFilter(bool enabled)
{
    setValue("filters.adultFilter", enabled);
}

qint64 ConfigStore::filtersSizeMin() const
{
    return config_["filters"].toObject()["sizeMin"].toVariant().toLongLong();
}
void ConfigStore::setFiltersSizeMin(qint64 min)
{
    setValue("filters.sizeMin", QVariant(static_cast<qlonglong>(min)));
}

qint64 ConfigStore::filtersSizeMax() const
{
    return config_["filters"].toObject()["sizeMax"].toVariant().toLongLong();
}
void ConfigStore::setFiltersSizeMax(qint64 max)
{
    setValue("filters.sizeMax", QVariant(static_cast<qlonglong>(max)));
}

QString ConfigStore::filtersContentType() const
{
    return config_["filters"].toObject()["contentType"].toString();
}
void ConfigStore::setFiltersContentType(const QString& type)
{
    setValue("filters.contentType", type);
}

service::FilterSettings ConfigStore::filterSettings() const
{
    service::FilterSettings fs;
    fs.maxFiles = filtersMaxFiles();
    fs.sizeMin = filtersSizeMin();
    fs.sizeMax = filtersSizeMax();
    fs.adultFilter = filtersAdultFilter();
    fs.namingRegExp = filtersNamingRegExp();
    fs.namingRegExpNegative = filtersNamingRegExpNegative();
    fs.contentTypeFilter = filtersContentType();
    return fs;
}

// ============================================================================
// Client Settings
// ============================================================================

QString ConfigStore::downloadPath() const
{
    return config_["downloadPath"].toString(QStandardPaths::writableLocation(QStandardPaths::DownloadLocation));
}
void ConfigStore::setDownloadPath(const QString& path)
{
    setValue("downloadPath", path);
}

// ============================================================================
// UI Settings
// ============================================================================

QString ConfigStore::language() const
{
    return config_["language"].toString("en");
}
void ConfigStore::setLanguage(const QString& lang)
{
    setValue("language", lang);
}

bool ConfigStore::darkMode() const
{
    return config_["darkMode"].toBool(false);
}
void ConfigStore::setDarkMode(bool enabled)
{
    setValue("darkMode", enabled);
}

QString ConfigStore::uiFontFamily() const
{
    return config_["uiFontFamily"].toString();
}
void ConfigStore::setUiFontFamily(const QString& family)
{
    setValue("uiFontFamily", family.trimmed());
}

int ConfigStore::uiFontScale() const
{
    return config_["uiFontScale"].toInt(kDefaultUiFontScale);
}
void ConfigStore::setUiFontScale(int percent)
{
    setValue("uiFontScale", percent);
}

domain::AdultContentMode ConfigStore::desktopAdultMode() const
{
    if (!desktopAdultModesUnlocked())
        return domain::AdultContentMode::Hide;
    return domain::adultContentModeFromString(config_["desktopAdultMode"].toString()).value_or(domain::AdultContentMode::Hide);
}

bool ConfigStore::desktopAdultModesUnlocked() const
{
    return config_["desktopAdultModesUnlocked"].toBool(false);
}

bool ConfigStore::unlockDesktopAdultModes()
{
    return desktopAdultModesUnlocked() || saveDesktopAdultContentSettings(domain::AdultContentMode::Hide);
}

bool ConfigStore::setDesktopAdultMode(domain::AdultContentMode mode)
{
    return desktopAdultModesUnlocked() && (desktopAdultMode() == mode || saveDesktopAdultContentSettings(mode));
}

bool ConfigStore::saveDesktopAdultContentSettings(domain::AdultContentMode mode)
{
    const auto value = domain::adultContentModeKey(mode);
    if (value.isEmpty())
        return false;
    const auto previous = config_;
    config_["desktopAdultModesUnlocked"] = true;
    config_["desktopAdultMode"] = value;
    if (!save()) {
        config_ = previous;
        return false;
    }
    QStringList changed;
    for (const auto& key : {QStringLiteral("desktopAdultModesUnlocked"), QStringLiteral("desktopAdultMode")}) {
        if (previous.value(key) != config_.value(key))
            changed.append(key);
    }
    emit configChanged(changed);
    return true;
}

bool ConfigStore::searchHistoryEnabled() const
{
    return config_["searchHistory"].toBool(true);
}
void ConfigStore::setSearchHistoryEnabled(bool enabled)
{
    setValue("searchHistory", enabled);
}

int ConfigStore::libraryPageSize() const
{
    return qBound(1, config_["libraryPageSize"].toInt(kDefaultLibraryPageSize), kMaximumLibraryPageSize);
}

bool ConfigStore::setLibraryPageSize(int count)
{
    count = qBound(1, count, kMaximumLibraryPageSize);
    if (count == libraryPageSize())
        return true;
    const QJsonValue previous = config_["libraryPageSize"];
    config_["libraryPageSize"] = count;
    if (!save()) {
        config_["libraryPageSize"] = previous;
        return false;
    }
    emit configChanged({QStringLiteral("libraryPageSize")});
    return true;
}

bool ConfigStore::trayOnClose() const
{
    return config_["trayOnClose"].toBool(false);
}
void ConfigStore::setTrayOnClose(bool enabled)
{
    setValue("trayOnClose", enabled);
}

bool ConfigStore::confirmExit() const
{
    return config_["confirmExit"].toBool(true);
}
void ConfigStore::setConfirmExit(bool enabled)
{
    setValue("confirmExit", enabled);
}

bool ConfigStore::trayOnMinimize() const
{
    return config_["trayOnMinimize"].toBool(true);
}
void ConfigStore::setTrayOnMinimize(bool enabled)
{
    setValue("trayOnMinimize", enabled);
}

bool ConfigStore::startMinimized() const
{
    return config_["startMinimized"].toBool(false);
}
void ConfigStore::setStartMinimized(bool enabled)
{
    setValue("startMinimized", enabled);
}

bool ConfigStore::checkUpdatesOnStartup() const
{
    return config_["checkUpdatesOnStartup"].toBool(true);
}
void ConfigStore::setCheckUpdatesOnStartup(bool enabled)
{
    setValue("checkUpdatesOnStartup", enabled);
}

bool ConfigStore::agreementAccepted() const
{
    return config_["agreementAccepted"].toBool(false);
}
void ConfigStore::setAgreementAccepted(bool accepted)
{
    if (setValue("agreementAccepted", accepted)) {
        save(); // Immediately persist agreement acceptance
    }
}

// ============================================================================
// Logging
// ============================================================================

int ConfigStore::logMaxSizeMb() const
{
    return config_["logMaxSizeMb"].toInt(common::kDefaultLogMaxSizeMb);
}
void ConfigStore::setLogMaxSizeMb(int megabytes)
{
    setValue("logMaxSizeMb", megabytes);
}

// ============================================================================
// Generic Access
// ============================================================================

QJsonObject ConfigStore::toJson() const
{
    return config_;
}

QStringList ConfigStore::fromJson(const QJsonObject& options)
{
    QStringList changed;

    // Validate the complete policy update before writing any part of a bulk
    // request. The generic API must not partially accept an invalid policy.
    auto proposedPolicy = config_["downloadPolicy"].toObject();
    bool policyTouched = false;
    if (options.contains("downloadPolicy")) {
        if (!options["downloadPolicy"].isObject()) return {};
        proposedPolicy = options["downloadPolicy"].toObject();
        policyTouched = true;
    }
    for (auto it = options.begin(); it != options.end(); ++it) {
        if (it.key().startsWith("downloadPolicy.")) {
            proposedPolicy[it.key().mid(15)] = it.value();
            policyTouched = true;
        }
    }
    if (policyTouched) {
        service::GlobalDownloadPolicy policy;
        QString error;
        if (!service::GlobalDownloadPolicy::fromJson(proposedPolicy, policy, error)) return {};
    }

    for (auto it = options.begin(); it != options.end(); ++it) {
        if (writeValue(it.key(), it.value().toVariant())) {
            changed.append(it.key());
        }
    }

    if (!changed.isEmpty()) {
        validateAndClamp();
        emit configChanged(changed);
    }

    return changed;
}

bool ConfigStore::writeValue(const QString& key, const QVariant& value)
{
    if (key == QLatin1String("desktopAdultMode") || key.startsWith(QLatin1String("desktopAdultMode."))
        || key == QLatin1String("desktopAdultModesUnlocked") || key.startsWith(QLatin1String("desktopAdultModesUnlocked.")))
        return false;
    if (key == "downloadPolicy" || key.startsWith("downloadPolicy.")) {
        auto object = config_["downloadPolicy"].toObject();
        const auto json = QJsonValue::fromVariant(value);
        if (key == "downloadPolicy") {
            if (!json.isObject()) return false;
            object = json.toObject();
        } else object[key.mid(15)] = json;
        service::GlobalDownloadPolicy policy;
        QString error;
        if (!service::GlobalDownloadPolicy::fromJson(object, policy, error)) return false;
    }
    // Clamp before comparing, so an out-of-range write dedupes against the
    // already-clamped stored value on every path (typed setter, fromJson).
    const QVariant effective = clampToRange(key, value);

    const QJsonValue newVal = QJsonValue::fromVariant(effective);
    if (readJsonValue(key) == newVal) {
        return false;
    }

    writeJsonValue(key, newVal);
    dirty_ = true;

    if (key == QLatin1String("language")) {
        emit languageChanged(effective.toString());
    } else if (key == QLatin1String("darkMode")) {
        emit darkModeChanged(effective.toBool());
    }
    return true;
}

bool ConfigStore::setValue(const QString& key, const QVariant& value)
{
    if (!writeValue(key, value)) {
        return false;
    }
    emit configChanged(QStringList { key });
    return true;
}

} // namespace app
} // namespace rats
