#ifndef RATS_SERVICE_SEARCH_SERVICE_H
#define RATS_SERVICE_SEARCH_SERVICE_H

#include "data/torrent_repository.h"
#include "domain/torrent.h"

#include <QObject>
#include <QThreadPool>
#include <QVector>
#include <functional>
#include <optional>

namespace rats::service {

// Facade over local search. It owns the search *policy* (how a query maps to a
// repository query, safe-search defaults, torrent-vs-file search) so the API
// and P2P layers share one implementation instead of each building repository
// queries by hand. Cross-source fallback (DHT metadata lookup, remote peers) is
// async source-combining and lives in the API orchestration layer, not here.
class SearchService : public QObject {
    Q_OBJECT

public:
    // Request shape shared by the front-ends; translated to a repository query.
    struct Request {
        QString query;
        int offset = 0;
        int limit = 10;
        QString sort;
        bool descending = true;
        domain::AdultContentMode adultMode = domain::AdultContentMode::All;
        bool fuzzy = false;
        QString contentType;
        qint64 sizeMin = 0;
        qint64 sizeMax = 0;
        int filesMin = 0;
        int filesMax = 0;
    };

    explicit SearchService(data::TorrentRepository* repository, QObject* parent = nullptr);
    ~SearchService() override;

    enum class Mode { Torrents, Files, Both };
    enum class Lane { Desktop, Details, Api, Peer };
    struct Results {
        QVector<domain::SearchHit> torrents;
        QVector<domain::SearchHit> files;
        bool hashMayFetch = false;
    };
    struct LookupResult {
        std::optional<domain::Torrent> torrent;
        bool mayFetch = false;
    };
    bool searchAsync(QObject* receiver, Request request, Mode mode, Lane lane,
        std::function<void(Results)> completed);
    bool getAsync(QObject* receiver, QString hash, bool includeFiles, Lane lane, domain::AdultContentMode adultMode,
        std::function<void(LookupResult)> completed);
    void cancelDetails();
    bool refreshMetadataAsync(QObject* receiver, domain::Torrent metadata, std::function<void(bool)> completed);
    bool browseAsync(QObject* receiver, data::TorrentRepository::LibraryQuery query,
        std::function<void(std::optional<data::TorrentRepository::LibraryPage>)> completed);
    // Runs an index read or export using the API worker pool. The work returns
    // an error message, or an empty string on success.
    using ExportWork = std::function<QString(data::TorrentRepository&, const std::function<bool()>& cancelled)>;
    bool exportAsync(QObject* receiver, ExportWork work,
        std::function<void(QString)> completed);
    void startAsync();
    void stopAsync();

    QVector<domain::SearchHit> searchTorrents(const Request& request,
        const data::TorrentRepository::SearchCancellation& cancellation = {});
    QVector<domain::SearchHit> searchFiles(const Request& request,
        const data::TorrentRepository::SearchCancellation& cancellation = {});

    QVector<domain::Torrent> recent(int limit = 10);
    QVector<domain::Torrent> top(const QString& type, const QString& time, int offset, int limit);
    std::optional<domain::Torrent> get(const QString& hash, bool includeFiles = true);

    // Shared validation for the desktop and REST. The REST file endpoint
    // retains its historical minimum length for non-CJK/Thai queries.
    static QString queryError(const QString& query, bool requireLongQuery = false);
    static bool canSendLegacyQuery(const QString& query);
    static bool matchesFilters(const Request& request, const domain::Torrent& torrent);

    // Extracts a normalized (lower-case) 40-hex info-hash from a search query,
    // accepting both a bare hash and a full "magnet:?xt=urn:btih:..." link.
    // Hashes embedded in ordinary text or quotes are full-text search terms.
    static QString extractInfoHash(const QString& query);

private:
    template<typename Work, typename Done>
    bool submit(QObject* receiver, Lane lane, Work work, Done done);
    static data::TorrentRepository::SearchQuery toRepositoryQuery(const Request& request);

    data::TorrentRepository* repository_;
    QThreadPool desktopPool_;
    QThreadPool detailsPool_;
    QThreadPool apiPool_;
    QThreadPool peerPool_;
    qsizetype pendingApi_ = 0;
    qsizetype pendingPeer_ = 0;
    quint64 generation_ = 0;
    data::TorrentRepository::SearchCancellation desktopCancellation_;
    data::TorrentRepository::SearchCancellation detailsCancellation_;
    data::TorrentRepository::SearchCancellation sharedCancellation_;
};

} // namespace rats::service

#endif // RATS_SERVICE_SEARCH_SERVICE_H
