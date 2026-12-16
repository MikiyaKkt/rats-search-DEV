#include "services/search_service.h"

#include "common/performance_metrics.h"
#include "common/infohash.h"
#include "data/query.h"
#include "domain/content_classifier.h"

#include <QPointer>
#include <QScopeGuard>
#include <QUrl>
#include <QUrlQuery>

namespace rats::service {

SearchService::SearchService(data::TorrentRepository* repository, QObject* parent)
    : QObject(parent), repository_(repository)
{
    desktopPool_.setMaxThreadCount(1);
    detailsPool_.setMaxThreadCount(1);
    apiPool_.setMaxThreadCount(2);
    peerPool_.setMaxThreadCount(2);
}

SearchService::~SearchService()
{
    stopAsync();
}

void SearchService::startAsync()
{
    sharedCancellation_ = std::make_shared<std::atomic_bool>(false);
}

void SearchService::stopAsync()
{
    if (!sharedCancellation_)
        return;
    ++generation_;
    sharedCancellation_->store(true, std::memory_order_relaxed);
    sharedCancellation_.reset();
    if (desktopCancellation_)
        desktopCancellation_->store(true, std::memory_order_relaxed);
    cancelDetails();
    desktopPool_.clear();
    apiPool_.clear();
    peerPool_.clear();
    desktopPool_.waitForDone();
    detailsPool_.waitForDone();
    apiPool_.waitForDone();
    peerPool_.waitForDone();
    pendingApi_ = pendingPeer_ = 0;
}

void SearchService::cancelDetails()
{
    if (detailsCancellation_)
        detailsCancellation_->store(true, std::memory_order_relaxed);
    detailsPool_.clear();
}

template<typename Work, typename Done>
bool SearchService::submit(QObject* receiver, Lane lane, Work work, Done done)
{
    constexpr qsizetype maxPending = 16;
    if (!sharedCancellation_)
        return false;
    if ((lane == Lane::Api && pendingApi_ >= maxPending) || (lane == Lane::Peer && pendingPeer_ >= maxPending))
        return false;

    QThreadPool* pool = &desktopPool_;
    auto cancellation = sharedCancellation_;
    if (lane == Lane::Desktop) {
        if (desktopCancellation_)
            desktopCancellation_->store(true, std::memory_order_relaxed);
        desktopPool_.clear();
        desktopCancellation_ = std::make_shared<std::atomic_bool>(false);
        cancellation = desktopCancellation_;
    } else if (lane == Lane::Details) {
        cancelDetails();
        detailsCancellation_ = std::make_shared<std::atomic_bool>(false);
        cancellation = detailsCancellation_;
        pool = &detailsPool_;
    } else if (lane == Lane::Api) {
        ++pendingApi_;
        pool = &apiPool_;
    } else {
        ++pendingPeer_;
        pool = &peerPool_;
    }

    pool->start([this, receiver = QPointer<QObject>(receiver), generation = generation_, lane, cancellation,
                    work = std::move(work), done = std::move(done)]() mutable {
        const auto connection = qScopeGuard([this] { repository_->closeCurrentThreadConnection(); });
        auto result = work(cancellation);
        QMetaObject::invokeMethod(this, [this, receiver, generation, lane, cancellation,
                                            result = std::move(result), done = std::move(done)]() mutable {
            if (generation != generation_)
                return;
            if (lane == Lane::Api)
                --pendingApi_;
            else if (lane == Lane::Peer)
                --pendingPeer_;
            if (receiver && !cancellation->load(std::memory_order_relaxed))
                done(std::move(result));
        }, Qt::QueuedConnection);
    });
    return true;
}

bool SearchService::searchAsync(QObject* receiver, Request request, Mode mode, Lane lane,
    std::function<void(Results)> completed)
{
    return submit(receiver, lane, [this, request = std::move(request), mode](const auto& cancellation) {
        Results results;
        if (mode != Mode::Files && !cancellation->load(std::memory_order_relaxed))
            results.torrents = searchTorrents(request, cancellation);
        if (mode != Mode::Torrents && !cancellation->load(std::memory_order_relaxed))
            results.files = searchFiles(request, cancellation);
        const auto hash = mode == Mode::Files ? QString() : extractInfoHash(request.query);
        if (!hash.isEmpty() && request.offset == 0 && request.limit > 0 && results.torrents.isEmpty()
            && !cancellation->load(std::memory_order_relaxed)
            && !repository_->isExcluded(hash)) {
            const auto slot = repository_->resolve(hash);
            results.hashMayFetch = !slot.failed && !slot.ours;
        }
        return results;
    }, [this, completed = std::move(completed)](Results results) {
        const auto hidden = [this](const auto& hit) { return repository_->isExcluded(hit.torrent.hash); };
        results.torrents.removeIf(hidden);
        results.files.removeIf(hidden);
        completed(std::move(results));
    });
}

bool SearchService::browseAsync(QObject* receiver, data::TorrentRepository::LibraryQuery query,
    std::function<void(std::optional<data::TorrentRepository::LibraryPage>)> completed)
{
    return submit(receiver, Lane::Api, [this, query = std::move(query)](const auto& cancellation) {
        return cancellation->load(std::memory_order_relaxed) ? std::nullopt : repository_->browse(query);
    }, [this, completed = std::move(completed)](std::optional<data::TorrentRepository::LibraryPage> page) {
        if (page)
            page->torrents.removeIf([this](const auto& torrent) { return repository_->isExcluded(torrent.hash); });
        completed(std::move(page));
    });
}

bool SearchService::exportAsync(QObject* receiver, ExportWork work,
    std::function<void(QString)> completed)
{
    return submit(receiver, Lane::Api, [this, work = std::move(work)](const auto& cancellation) {
        const auto cancelled = [&] { return cancellation->load(std::memory_order_relaxed); };
        return cancelled() ? QString() : work(*repository_, cancelled);
    }, std::move(completed));
}

bool SearchService::getAsync(QObject* receiver, QString hash, bool includeFiles, Lane lane, domain::AdultContentMode adultMode,
    std::function<void(LookupResult)> completed)
{
    return submit(receiver, lane, [this, hash, includeFiles, adultMode](const auto& cancellation) -> LookupResult {
        if (cancellation->load(std::memory_order_relaxed) || repository_->isExcluded(hash))
            return {};
        auto slot = repository_->resolve(hash, true);
        if (slot.failed || (slot.stored && !domain::allowsAdultContentMode(adultMode, slot.stored->contentCategory)))
            return {};
        if (slot.stored && includeFiles && !cancellation->load(std::memory_order_relaxed))
            slot.stored->fileList = repository_->filesOf(hash);
        return {std::move(slot.stored), true};
    }, [this, hash, completed = std::move(completed)](LookupResult result) {
        completed(repository_->isExcluded(hash) ? LookupResult{} : std::move(result));
    });
}

bool SearchService::refreshMetadataAsync(QObject* receiver, domain::Torrent metadata, std::function<void(bool)> completed)
{
    return submit(receiver, Lane::Api, [this, metadata = std::move(metadata)](const auto& cancellation) mutable {
        if (cancellation->load(std::memory_order_relaxed))
            return false;
        domain::ContentClassifier::classify(metadata);
        return repository_->refreshMetadata(metadata);
    }, std::move(completed));
}

bool SearchService::matchesFilters(const Request& request, const domain::Torrent& torrent)
{
    using domain::ContentType;
    const auto type = torrent.contentType;
    const bool typeMatches = request.contentType.isEmpty() || (request.contentType == QLatin1String("application")
        ? (type == ContentType::Software || type == ContentType::Games)
        : type == domain::contentTypeFromString(request.contentType));
    return typeMatches && domain::allowsAdultContentMode(request.adultMode, torrent.contentCategory)
        && (request.sizeMin <= 0 || torrent.size >= request.sizeMin) && (request.sizeMax <= 0 || torrent.size <= request.sizeMax)
        && (request.filesMin <= 0 || torrent.files >= request.filesMin) && (request.filesMax <= 0 || torrent.files <= request.filesMax);
}

QString SearchService::extractInfoHash(const QString& query)
{
    const QString text = query.trimmed();
    if (infohash::isValid(text))
        return infohash::normalize(text);
    if (!text.startsWith(QLatin1String("magnet:?"), Qt::CaseInsensitive))
        return {};
    const QLatin1String prefix("urn:btih:");
    const QUrlQuery magnet{ QUrl(text) };
    for (const auto& [key, value] : magnet.queryItems(QUrl::FullyDecoded)) {
        if (key.compare(QLatin1String("xt"), Qt::CaseInsensitive) == 0 && value.startsWith(prefix, Qt::CaseInsensitive)) {
            const QString hash = value.mid(prefix.size());
            if (infohash::isValid(hash))
                return infohash::normalize(hash);
        }
    }
    return {};
}

QString SearchService::queryError(const QString& query, bool requireLongQuery)
{
    if (!requireLongQuery && !extractInfoHash(query).isEmpty())
        return {};

    using data::FullTextQuery;
    switch (FullTextQuery::parse(query).error()) {
    case FullTextQuery::Error::UnclosedQuote:
        return tr("Close the quotation marks to search for a phrase.");
    case FullTextQuery::Error::EmptyPhrase:
        return tr("Enter text between the quotation marks.");
    case FullTextQuery::Error::None:
        break;
    }

    if (requireLongQuery && query.size() <= 2 && !FullTextQuery::allowsShortQuery(query))
        return tr("Query too short");
    return {};
}

bool SearchService::canSendLegacyQuery(const QString& query)
{
    const auto parsed = data::FullTextQuery::parse(query);
    return query.size() > 2 && parsed.error() == data::FullTextQuery::Error::None && !parsed.isEmpty()
        && !parsed.hasExactPhrase() && parsed.continuousTerms().isEmpty();
}

data::TorrentRepository::SearchQuery SearchService::toRepositoryQuery(const Request& r)
{
    data::TorrentRepository::SearchQuery q;
    q.text = r.query;
    q.offset = r.offset;
    q.limit = r.limit;
    q.sort = r.sort;
    q.descending = r.descending;
    q.adultMode = r.adultMode;
    q.fuzzy = r.fuzzy;
    q.contentType = r.contentType;
    q.sizeMin = r.sizeMin;
    q.sizeMax = r.sizeMax;
    q.filesMin = r.filesMin;
    q.filesMax = r.filesMax;
    return q;
}

QVector<domain::SearchHit> SearchService::searchTorrents(const Request& request,
    const data::TorrentRepository::SearchCancellation& cancellation)
{
    common::PerformanceTimer timer(QStringLiteral("search.torrents_ms"));
    auto query = toRepositoryQuery(request);
    query.cancellation = cancellation;
    const auto hash = extractInfoHash(request.query);
    if (!hash.isEmpty())
        query.text = hash;
    return repository_->searchTorrents(query);
}

QVector<domain::SearchHit> SearchService::searchFiles(const Request& request,
    const data::TorrentRepository::SearchCancellation& cancellation)
{
    common::PerformanceTimer timer(QStringLiteral("search.files_ms"));
    auto query = toRepositoryQuery(request);
    query.cancellation = cancellation;
    if (query.fuzzy && !extractInfoHash(request.query).isEmpty())
        query.fuzzy = false;
    return repository_->searchFiles(query);
}

QVector<domain::Torrent> SearchService::recent(int limit)
{
    return repository_->recent(limit);
}

QVector<domain::Torrent> SearchService::top(const QString& type, const QString& time, int offset, int limit)
{
    return repository_->top(type, time, offset, limit);
}

std::optional<domain::Torrent> SearchService::get(const QString& hash, bool includeFiles)
{
    return repository_->get(hash, includeFiles);
}

} // namespace rats::service
