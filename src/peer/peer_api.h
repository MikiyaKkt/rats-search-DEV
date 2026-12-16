#ifndef RATS_PEER_PEER_API_H
#define RATS_PEER_PEER_API_H

#include "services/search_service.h"

#include <QJsonArray>
#include <QJsonObject>
#include <QObject>
#include <QSet>
#include <QString>
#include <optional>

namespace rats::app {
class Application;
}

namespace rats::peer {

// The P2P front-end. It answers other peers' requests (search / files / top /
// torrent / feed / randomTorrents) by running local service queries and
// replying over the transport, and it processes their responses by funnelling
// every received torrent through the one IndexingService insertion path — never
// touching the database directly.
//
// Wire message-type names are preserved verbatim so already-deployed peers keep
// interoperating. The client_info handshake is deliberately NOT handled here:
// it lives in PeerRegistry. On connect this only drives the follow-up work the
// old handleP2PPeerConnected did on top of the handshake (feed + replication
// pull).
//
// Business logic stays in the services; PeerApi only marshals between the wire
// (QJsonObject) and the domain (via domain::codec) and emits Qt signals so the
// UI / REST layer can observe remote activity.
class PeerApi : public QObject {
    Q_OBJECT

public:
    explicit PeerApi(app::Application* app, QObject* parent = nullptr);
    ~PeerApi() override;

    void startBackground();
    void stopBackground();

    // Ask a specific peer for a torrent's full record, optionally with its file
    // list. The reply arrives asynchronously as a torrent_response, surfaced via
    // remoteTorrentReceived and cloned through the single insertion path. This is
    // how a remote-only search hit (whose files are never sent with the hit) gets
    // its file list fetched and stored on demand.
    void requestTorrent(const QString& peerId, const QString& hash, bool includeFiles = true,
        const QString& classificationSearchId = {});
    void requestSearch(const QString& searchId, const service::SearchService::Request& request);

signals:
    // Only a correlated hit from a peer queried for the active search.
    void remoteSearchResults(const QString& searchId, const QJsonArray& torrents);
    void remoteFileSearchResults(const QString& searchId, const QJsonArray& torrents);
    // A remote peer answered a single-torrent request (torrent_response). Emitted
    // even when the torrent already exists locally, so callers awaiting a fetch
    // still receive the payload.
    void remoteTorrentReceived(const QString& hash, const QJsonObject& data);

private:
    // Register every transport handler and the peer-connected hook.
    void install();

    // Request handlers (we answer these) ---------------------------------------
    void handleSearchRequest(const QString& peerId, const QJsonObject& data, bool files, const QString& searchId = {});
    void handleVersionedSearch(const QString& peerId, const QJsonObject& data);
    void handleTopTorrentsRequest(const QString& peerId, const QJsonObject& data);
    void handleTorrentRequest(const QString& peerId, const QJsonObject& data);
    void handleFeedRequest(const QString& peerId, const QJsonObject& data);
    void handleRandomTorrentsRequest(const QString& peerId, const QJsonObject& data);
    // Whole-database replication. The wire names live here; the policy (is
    // sharing on? are we busy?) and the transfer itself are the sync service's.
    void handleDatabaseRequest(const QString& peerId, const QJsonObject& data);
    void handleDatabaseCancel(const QString& peerId, const QJsonObject& data);

    // Response handlers (we consume these) -------------------------------------
    void handleVersionedSearchResult(const QString& peerId, const QJsonObject& data);
    void emitSearchHit(const QString& peerId, const QString& searchId, QJsonObject hit, bool files);
    void handleTorrentResponse(const QString& peerId, const QJsonObject& data);
    void handleFeedResponse(const QString& peerId, const QJsonObject& data);
    void handleRandomTorrentsResponse(const QString& peerId, const QJsonObject& data);
    void handleDatabaseResponse(const QString& peerId, const QJsonObject& data);
    void handleDatabaseProgress(const QString& peerId, const QJsonObject& data);
    void handleTorrentAnnounce(const QString& peerId, const QJsonObject& data);

    // Peer lifecycle -----------------------------------------------------------
    void onPeerConnected(const QString& peerId);

    // Insert one received torrent through IndexingService (the single write
    // path). Returns true only when a genuinely new torrent was stored. When
    // trackReplication is set, a new insert also pings ReplicationService.
    bool insertFromPeer(const QJsonObject& data, bool trackReplication);
    bool queueIndexing(QJsonArray rows, bool trackReplication, std::function<void(int)> completed = {});

    app::Application* app_;
    QString activeSearchId_;
    QString activeSearchHash_;
    domain::AdultContentMode activeAdultMode_ = domain::AdultContentMode::All;
    QSet<QString> versionedSearchPeers_;
    struct DeferredSearchHit {
        QJsonObject title;
        QJsonObject files;
        bool expectsSearchId = false;
        bool completed = false;
        std::optional<domain::ContentCategory> category;
    };
    QHash<QPair<QString, QString>, DeferredSearchHit> deferredSearchHits_;
    int classificationBudget_ = 0;
    QThreadPool indexPool_;
    std::shared_ptr<std::atomic_bool> indexCancellation_;
    qsizetype pendingIndexJobs_ = 0;
};

} // namespace rats::peer

#endif // RATS_PEER_PEER_API_H
