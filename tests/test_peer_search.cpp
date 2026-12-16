#include "app/application.h"
#include "data/database.h"
#include "data/manticore.h"
#include "data/torrent_repository.h"
#include "domain/torrent_codec.h"
#include "net/p2p_transport.h"
#include "net/torrent_engine.h"
#include "peer/peer_api.h"
#include "rest/api_router.h"
#include "services/feed_service.h"
#include "services/indexing_service.h"
#include "services/download_service.h"
#include "services/magnet_importer.h"
#include "services/peer_registry.h"
#include "ui/searchresultmodel.h"

#include <QCryptographicHash>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QNetworkAccessManager>
#include <QNetworkDatagram>
#include <QNetworkReply>
#include <QProcess>
#include <QScopeGuard>
#include <QPointer>
#include <QSemaphore>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QTimer>
#include <QUdpSocket>
#include <QUuid>
#include <QtTest/QtTest>

#pragma push_macro("emit")
#pragma push_macro("slots")
#pragma push_macro("signals")
#undef emit
#undef slots
#undef signals
#include "librats/bittorrent/client.h"
#include "librats/dht/krpc.h"
#include "librats/dht/persistence.h"
#include "librats/subsystems/bittorrent.h"
#pragma pop_macro("signals")
#pragma pop_macro("slots")
#pragma pop_macro("emit")

using rats::app::Application;
using rats::domain::ContentCategory;
using rats::domain::ContentType;
using rats::domain::SearchHit;
using rats::domain::Torrent;
using rats::service::SearchService;

namespace {

class SlowSearchDatabase : public rats::data::Database {
public:
    explicit SlowSearchDatabase(rats::data::Manticore* manticore) : Database(manticore) {}

    Rows query(const QString&, const QVariantList&, bool* ok) override
    {
        if (++calls == 1)
            gate.tryAcquire(1, 6000);
        if (ok)
            *ok = true;
        return {};
    }

    std::atomic_int calls = 0;
    QSemaphore gate;
};

quint16 tcpPort()
{
    QTcpServer server;
    return server.listen(QHostAddress::LocalHost) ? server.serverPort() : 0;
}

bool writeFile(const QString& path, const QByteArray& bytes)
{
    QFile file(path);
    return file.open(QIODevice::WriteOnly | QIODevice::Truncate) && file.write(bytes) == bytes.size();
}

bool prepareNode(const QTemporaryDir& directory, int port, int knownPeer = 0, int httpPort = 0)
{
    QUdpSocket udp;
    if (!directory.isValid() || port == 0 || !udp.bind(QHostAddress(QHostAddress::LocalHost), 0))
        return false;
    const QJsonObject config{ { "agreementAccepted", true }, { "indexer", false }, { "trackers", false },
        { "upnp", false }, { "p2pReplication", false }, { "databaseSharing", false }, { "holePunch", false },
        { "relay", false }, { "checkUpdatesOnStartup", false }, { "p2pPort", port }, { "dhtPort", udp.localPort() },
        { "restApi", httpPort != 0 }, { "httpPort", httpPort } };
    if (!writeFile(directory.filePath("rats.json"), QJsonDocument(config).toJson()))
        return false;
    return knownPeer == 0
        || writeFile(directory.filePath("peers.json"),
            QJsonDocument(QJsonArray{ QJsonObject{ { "ip", "127.0.0.1" }, { "port", knownPeer } } }).toJson());
}

Application::Options options(const QTemporaryDir& directory)
{
    Application::Options result;
    result.dataDirectory = directory.path();
    result.clientVersion = QStringLiteral("peer-search-test");
    result.headless = true;
    return result;
}

QString searchId()
{
    return QUuid::createUuid().toString(QUuid::WithoutBraces);
}

Torrent fixture(int id, const QString& name, const QStringList& paths)
{
    Torrent torrent;
    torrent.hash = QStringLiteral("%1").arg(id, 8, 16, u'0') + QString(32, u'a');
    torrent.name = name;
    torrent.size = 1000 * paths.size();
    torrent.files = paths.size();
    torrent.pieceLength = 16384;
    torrent.contentType = ContentType::Video;
    for (const QString& path : paths)
        torrent.fileList.append({ path, 1000 });
    return torrent;
}

struct Replies {
    QSignalSpy torrents;
    QSignalSpy files;

    explicit Replies(rats::peer::PeerApi* peer)
        : torrents(peer, &rats::peer::PeerApi::remoteSearchResults)
        , files(peer, &rats::peer::PeerApi::remoteFileSearchResults)
    {
    }

    void clear()
    {
        torrents.clear();
        files.clear();
    }

    static SearchHit hit(const QList<QVariant>& reply)
    {
        return rats::domain::codec::searchHitFromJson(reply.at(1).toJsonArray().first().toObject());
    }
};

QJsonObject callApi(QNetworkAccessManager& network, int port, const QString& method, const QJsonObject& params)
{
    const QUrl url(QStringLiteral("http://127.0.0.1:%1/api/%2").arg(port).arg(method));
    QNetworkRequest request(url);
    request.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("application/json"));
    QNetworkReply* reply = network.post(request, QJsonDocument(params).toJson(QJsonDocument::Compact));
    QEventLoop loop;
    QTimer timer;
    timer.setSingleShot(true);
    QObject::connect(reply, &QNetworkReply::finished, &loop, &QEventLoop::quit);
    QObject::connect(&timer, &QTimer::timeout, &loop, &QEventLoop::quit);
    timer.start(1500);
    if (!reply->isFinished())
        loop.exec();
    const auto json = QJsonDocument::fromJson(reply->readAll()).object();
    reply->deleteLater();
    return json;
}

} // namespace

class TestPeerSearch : public QObject {
    Q_OBJECT

private slots:
    void blockedSearchKeepsMainLoopResponsive();
    void twoNodes();
    void magnetDiscovery();
    void packagedPeer();
};

void TestPeerSearch::magnetDiscovery()
{
    using rats::net::TorrentEngine;
    using rats::service::MagnetImporter;
    using rats::service::TorrentImportItem;
    using Status = TorrentImportItem::Status;
    QTemporaryDir seedData;
    QTemporaryDir clientData;
    QVERIFY(prepareNode(seedData, tcpPort()));
    QVERIFY(prepareNode(clientData, tcpPort()));
    Application seedNode(options(seedData));
    Application clientNode(options(clientData));
    QVERIFY(seedNode.start());
    auto* seedClient = seedNode.transport()->bittorrent()->client();
    QVERIFY(seedClient);
    const auto seedPort = seedClient->listen_port();
    QVERIFY(seedPort > 0);

    const QString dhtPayload = seedData.filePath("dht-seed.txt");
    QVERIFY(writeFile(dhtPayload, "Synthetic DHT discovery fixture"));
    const auto dhtSeed = seedNode.engine()->createAndSeed(dhtPayload, {}, {}, {}, {});
    QVERIFY(dhtSeed.ok);
    const auto dhtHash = librats::bittorrent::info_hash_from_hex(dhtSeed.hash.toStdString());
    QVERIFY(dhtHash);
    QUdpSocket dhtResponder;
    QVERIFY(dhtResponder.bind(QHostAddress(QHostAddress::LocalHost), 0));
    // Seed the closest possible contact so public bootstrap replies cannot steer
    // the lookup for this fixture away from the local responder.
    librats::dht::NodeEntry contact(*dhtHash, {"127.0.0.1", dhtResponder.localPort()});
    contact.record_success(1);
    auto clientId = *dhtHash;
    clientId.front() ^= 0x80;
    QVERIFY(librats::dht::save_routing_table(clientData.filePath("dht_routing.json").toStdString(), clientId, {contact}));

    int dhtHits = 0;
    QObject::connect(&dhtResponder, &QUdpSocket::readyRead, &dhtResponder, [&] {
        using librats::KrpcProtocol;
        while (dhtResponder.hasPendingDatagrams()) {
            const auto datagram = dhtResponder.receiveDatagram();
            const auto bytes = datagram.data();
            const auto query = KrpcProtocol::decode_message({bytes.begin(), bytes.end()});
            if (!query || query->type != librats::KrpcMessageType::Query)
                continue;
            auto reply = KrpcProtocol::create_ping_response(query->transaction_id, *dhtHash);
            if (query->query_type == librats::KrpcQueryType::FindNode) {
                reply = KrpcProtocol::create_find_node_response(query->transaction_id, *dhtHash, {});
            } else if (query->query_type == librats::KrpcQueryType::GetPeers) {
                std::vector<librats::Address> peers;
                if (query->info_hash == *dhtHash) {
                    ++dhtHits;
                    peers.emplace_back("127.0.0.1", seedPort);
                }
                reply = KrpcProtocol::create_get_peers_response(query->transaction_id, *dhtHash, peers, "test");
            }
            const auto response = KrpcProtocol::encode_message(reply);
            dhtResponder.writeDatagram(reinterpret_cast<const char*>(response.data()), response.size(),
                datagram.senderAddress(), datagram.senderPort());
        }
    });

    QVERIFY(clientNode.start());
    auto* client = clientNode.transport()->bittorrent()->client();
    QVERIFY(client);
    const auto uri = [](const QString& hash) { return QStringLiteral("magnet:?xt=urn:btih:") + hash; };

    const QString trackerPayload = seedData.filePath("tracker-seed.txt");
    QVERIFY(writeFile(trackerPayload, "Synthetic tracker discovery fixture"));
    const auto trackerSeed = seedNode.engine()->createAndSeed(trackerPayload, {}, {}, {}, {});
    QVERIFY(trackerSeed.ok);
    QTcpServer tracker;
    QVERIFY(tracker.listen(QHostAddress::LocalHost));
    int trackerRequests = 0;
    QObject::connect(&tracker, &QTcpServer::newConnection, &tracker, [&] {
        while (auto* socket = tracker.nextPendingConnection()) {
            auto respond = [&, socket, request = QByteArray()]() mutable {
                request += socket->readAll();
                if (!request.contains("\r\n\r\n"))
                    return;
                ++trackerRequests;
                QByteArray peer = QByteArray::fromHex("7f000001");
                peer.append(char(seedPort >> 8));
                peer.append(char(seedPort & 0xff));
                const QByteArray body = "d8:intervali60e5:peers6:" + peer + "e";
                socket->write("HTTP/1.1 200 OK\r\nConnection: close\r\nContent-Length: " + QByteArray::number(body.size())
                    + "\r\n\r\n" + body);
                socket->disconnectFromHost();
            };
            QObject::connect(socket, &QTcpSocket::readyRead, socket, respond);
            QObject::connect(socket, &QTcpSocket::disconnected, socket, &QObject::deleteLater);
        }
    });
    MagnetImporter importer(clientNode.torrents(), clientNode.indexing(), [&](const auto& magnet, const auto& cancel, auto done) {
        const int timeout = magnet.hash.startsWith(QLatin1String("42")) ? 250 : 15000;
        return clientNode.engine()->fetchMagnetMetadata(magnet, cancel, std::move(done), timeout);
    });
    QVector<TorrentImportItem> items;
    QObject::connect(&importer, &MagnetImporter::itemsReady, this, [&](const auto& batch) { items += batch; });
    QSignalSpy finished(&importer, &MagnetImporter::finished);
    const auto trackerUrl = QStringLiteral("http://127.0.0.1:%1/announce").arg(tracker.serverPort());
    QVERIFY(importer.start({uri(trackerSeed.hash) + "&tr=" + QString::fromLatin1(QUrl::toPercentEncoding(trackerUrl))}));
    QTRY_COMPARE_WITH_TIMEOUT(finished.size(), 1, 22000);
    QVERIFY(trackerRequests > 0);
    QCOMPARE(items.size(), 1);
    QCOMPARE(items.takeFirst().status, Status::Added);
    auto stored = clientNode.torrents()->get(trackerSeed.hash, true);
    QVERIFY(stored);
    QCOMPARE(stored->fileList.first().path, QStringLiteral("tracker-seed.txt"));
    QVERIFY(!clientNode.engine()->status(trackerSeed.hash).exists);
    QVERIFY(!QFileInfo::exists(clientData.filePath("tracker-seed.txt")));
    finished.clear();

    QVERIFY(importer.start({uri(dhtSeed.hash)}));
    QTRY_COMPARE_WITH_TIMEOUT(finished.size(), 1, 22000);
    QVERIFY(dhtHits > 0);
    QCOMPARE(items.size(), 1);
    QCOMPARE(items.takeFirst().status, Status::Added);
    stored = clientNode.torrents()->get(dhtSeed.hash, true);
    QVERIFY(stored);
    QCOMPARE(stored->fileList.first().path, QStringLiteral("dht-seed.txt"));
    QVERIFY(clientNode.downloads()->allDownloads().isEmpty());
    QVERIFY(!clientNode.engine()->status(dhtSeed.hash).exists);
    finished.clear();

    const auto originalAdded = stored->added;
    stored->name = "Stale summary";
    QVERIFY(clientNode.torrents()->update(*stored));
    QVERIFY(clientNode.torrents()->updateFiles(dhtSeed.hash, {{QStringLiteral("stale.txt"), 1}}));
    QVERIFY(clientNode.torrents()->updateVotes(dhtSeed.hash, 7, 2));
    auto metadata = std::make_shared<std::optional<Torrent>>();
    using Engine = rats::net::TorrentEngine;
    const QPointer<QObject> receiver(this);
    QVERIFY(clientNode.engine()->fetchMagnetMetadata({dhtSeed.hash, {}, false}, std::make_shared<std::atomic_bool>(false),
        [metadata, receiver](Engine::MetadataStatus status, Torrent torrent) {
            QMetaObject::invokeMethod(receiver, [metadata, status, torrent = std::move(torrent)] {
                *metadata = status == Engine::MetadataStatus::Ready ? torrent : Torrent{};
            }, Qt::QueuedConnection);
        }, 10000));
    QTRY_VERIFY_WITH_TIMEOUT(metadata->has_value(), 12000);
    QVERIFY((*metadata)->isValid());
    auto updated = std::make_shared<std::optional<bool>>();
    QVERIFY(clientNode.search()->refreshMetadataAsync(this, **metadata, [updated](bool saved) { *updated = saved; }));
    QTRY_VERIFY(updated->has_value());
    QVERIFY(**updated);
    stored = clientNode.torrents()->get(dhtSeed.hash, true);
    QVERIFY(stored);
    QCOMPARE(stored->name, QStringLiteral("dht-seed.txt"));
    QCOMPARE(stored->fileList.first().path, QStringLiteral("dht-seed.txt"));
    QCOMPARE(stored->added, originalAdded);
    QCOMPARE(stored->good, 7);
    QCOMPARE(stored->bad, 2);
    QVERIFY(!clientNode.engine()->status(dhtSeed.hash).exists);
    QVERIFY(clientNode.torrents()->setExcluded({dhtSeed.hash}, true));
    QVERIFY(!clientNode.torrents()->refreshMetadata(**metadata));
    QVERIFY(clientNode.torrents()->setExcluded({dhtSeed.hash}, false));

    QVERIFY(clientNode.torrents()->remove(dhtSeed.hash));
    auto filtered = std::make_shared<std::optional<rats::Result>>();
    clientNode.api()->call("search.torrents", {{"text", uri(dhtSeed.hash)}, {"adultMode", "only"}},
        [filtered](const rats::Result& result) { *filtered = result; });
    QTRY_VERIFY_WITH_TIMEOUT(filtered->has_value(), 22000);
    QVERIFY((*filtered)->ok());
    QVERIFY((*filtered)->data().toArray().isEmpty());
    QVERIFY(clientNode.torrents()->exists(dhtSeed.hash));

    auto visible = std::make_shared<std::optional<rats::Result>>();
    clientNode.api()->call("search.torrents", {{"text", dhtSeed.hash}, {"adultMode", "hide"}},
        [visible](const rats::Result& result) { *visible = result; });
    QTRY_VERIFY_WITH_TIMEOUT(visible->has_value(), 3000);
    QVERIFY((*visible)->ok());
    QCOMPARE((*visible)->data().toArray().size(), 1);
    QCOMPARE((*visible)->data().toArray().first().toObject()["hash"].toString(), dhtSeed.hash);

    const QString unknown = QStringLiteral("42") + QString(38, u'c');
    QVERIFY(importer.start({uri(unknown)}));
    QTRY_COMPARE_WITH_TIMEOUT(finished.size(), 1, 5000);
    QCOMPARE(items.size(), 1);
    QCOMPARE(items.takeFirst().status, Status::Timeout);
    QVERIFY(!clientNode.torrents()->exists(unknown));
    QVERIFY(!clientNode.engine()->status(unknown).exists);
    finished.clear();

    QVERIFY(clientNode.engine()->addMagnet(unknown, clientData.path()));
    QVERIFY(importer.start({uri(unknown)}));
    QTRY_COMPARE_WITH_TIMEOUT(finished.size(), 1, 5000);
    QCOMPARE(items.size(), 1);
    QCOMPARE(items.takeFirst().status, Status::Timeout);
    QVERIFY(clientNode.engine()->status(unknown).exists);
    clientNode.engine()->remove(unknown);
}

void TestPeerSearch::blockedSearchKeepsMainLoopResponsive()
{
    QTemporaryDir dir;
    rats::data::Manticore manticore(dir.path());
    SlowSearchDatabase database(&manticore);
    rats::data::TorrentRepository repository(&database);
    SearchService service(&repository);
    service.startAsync();
    const auto release = qScopeGuard([&] { database.gate.release(); });

    SearchService::Request request;
    request.query = "blocked worker";
    int oldCallbacks = 0;
    int currentCallbacks = 0;
    QVERIFY(service.searchAsync(this, request, SearchService::Mode::Both, SearchService::Lane::Desktop,
        [&](SearchService::Results) { ++oldCallbacks; }));
    QTRY_COMPARE(database.calls.load(), 1);

    request.query = "replacement search";
    QVERIFY(service.searchAsync(this, request, SearchService::Mode::Torrents, SearchService::Lane::Desktop,
        [&](SearchService::Results) { ++currentCallbacks; }));
    // Prove an event runs while the query is blocked, without relying on how
    // many ticks the platform coalesces under parallel CI load.
    bool responsiveWhileBlocked = false;
    QTimer probe;
    probe.setSingleShot(true);
    connect(&probe, &QTimer::timeout, this, [&] {
        responsiveWhileBlocked = database.calls.load() == 1 && oldCallbacks == 0 && currentCallbacks == 0;
    });
    probe.start(100);
    QTest::qWait(3000);
    QVERIFY(responsiveWhileBlocked);
    QCOMPARE(database.calls.load(), 1);
    database.gate.release();
    QTRY_COMPARE_WITH_TIMEOUT(currentCallbacks, 1, 4500);
    QCOMPARE(oldCallbacks, 0);
    QCOMPARE(database.calls.load(), 2); // The old job skipped its file search.
}

void TestPeerSearch::twoNodes()
{
    QTemporaryDir sendingData;
    QTemporaryDir servingData;
    const int servingPort = tcpPort();
    const int sendingPort = tcpPort();
    QVERIFY(sendingPort != servingPort);
    QVERIFY(prepareNode(servingData, servingPort));
    QVERIFY(prepareNode(sendingData, sendingPort, servingPort));
    const QString testProtocol = QStringLiteral("rats-search-test/") + searchId();
    auto servingOptions = options(servingData);
    auto sendingOptions = options(sendingData);
    servingOptions.p2pProtocolOverride = testProtocol;
    sendingOptions.p2pProtocolOverride = testProtocol;
    Application serving(servingOptions);
    Application sending(sendingOptions);
    QVERIFY(serving.start());
    QVERIFY(sending.start());
    const QString serverId = serving.transport()->ourPeerId();
    const QString clientId = sending.transport()->ourPeerId();
    QVERIFY(!serverId.isEmpty());
    QVERIFY(!clientId.isEmpty());
    QTRY_COMPARE_WITH_TIMEOUT(sending.peers()->connectedPeers().value(serverId).searchProtocol, 2, 10000);

    const QString torrentPath = servingData.filePath(QStringLiteral("\u79cd\u5b50.torrent"));
    QVERIFY(writeFile(torrentPath, "d4:infod6:lengthi1e4:name13:rest-test.txt12:piece lengthi16384e6:pieces20:"
        + QByteArray(20, 'a') + "ee"));
    int importResponses = 0;
    serving.api()->call("torrent.import", {{"file", torrentPath}}, [&](const rats::Result& result) {
        QVERIFY2(result.ok(), qPrintable(result.error()));
        const auto payload = result.data().toObject();
        QVERIFY(payload["imported"].toBool());
        QVERIFY(!payload["alreadyExists"].toBool());
        QCOMPARE(rats::domain::codec::torrentFromJson(payload).fileList.size(), 1);
        ++importResponses;
    });
    serving.api()->call("torrent.import", {{"path", torrentPath}}, [&](const rats::Result& result) {
        QVERIFY(result.ok());
        const auto payload = result.data().toObject();
        QVERIFY(!payload["imported"].toBool());
        QVERIFY(payload["alreadyExists"].toBool());
        ++importResponses;
    });
    QCOMPARE(importResponses, 2);

    const QString movie = QStringLiteral("\u7535\u5f71");
    Torrent exact = fixture(1, movie + " Ubuntu Linux 1080p",
        { "root/" + movie + " Ubuntu Linux 1080p.mkv" });
    exact.contentCategory = ContentCategory::Movie;
    const Torrent split = fixture(2, "Split paths", { movie + ".mkv", "1080p.txt" });
    Torrent excluded = fixture(3, movie + " Ubuntu Linux 1080p unsafe", { movie + " Ubuntu Linux 1080p.mkv" });
    excluded.contentCategory = ContentCategory::XXX;
    Torrent prefix = fixture(4, movie + " Ubuntux Linux 1080p", { movie + " Ubuntux Linux 1080p.mkv" });
    prefix.contentCategory = ContentCategory::Movie;
    QCOMPARE(serving.torrents()->addMany({ exact, split, excluded, prefix }), 4);
    for (const auto& method : {QStringLiteral("search.torrents"), QStringLiteral("search.files")}) {
        QJsonObject params{{"text", "\"Ubuntu Linux\""}, {"safeSearch", true}};
        const auto check = [&](const QJsonObject& options, int count) {
            auto response = std::make_shared<std::optional<rats::Result>>();
            serving.api()->call(method, options, [response](const rats::Result& result) { *response = result; });
            QTRY_VERIFY_WITH_TIMEOUT(response->has_value(), 3000);
            QCOMPARE((*response)->ok(), count >= 0);
            if (count >= 0)
                QCOMPARE((*response)->data().toArray().size(), count);
        };
        check(params, 1);
        params["adultMode"] = "only";
        check(params, 1);
        params["adultMode"] = "all";
        check(params, 2);
        params["adultMode"] = "hide";
        params["safeSearch"] = false;
        check(params, 1);
        params["adultMode"] = "invalid";
        check(params, -1);
        params["adultMode"] = 3;
        check(params, -1);
    }

    for (const QString& query : {excluded.hash, QStringLiteral("magnet:?xt=urn:btih:") + excluded.hash}) {
        auto response = std::make_shared<std::optional<rats::Result>>();
        serving.api()->call("search.torrents", {{"text", query}, {"adultMode", "hide"}},
            [response](const rats::Result& result) { *response = result; });
        QTRY_VERIFY_WITH_TIMEOUT(response->has_value(), 2000);
        QVERIFY((*response)->ok());
        QVERIFY((*response)->data().toArray().isEmpty());
    }
    Replies replies(sending.peerApi());
    auto send = [&](const SearchService::Request& request) {
        replies.clear();
        const QString id = searchId();
        sending.peerApi()->requestSearch(id, request);
        return id;
    };

    SearchService::Request request;
    request.query = movie;
    request.adultMode = rats::domain::AdultContentMode::Hide;
    request.sizeMin = request.sizeMax = 1000;
    request.filesMin = request.filesMax = 1;
    request.contentType = QStringLiteral("video");
    QVERIFY(sending.peers()->connectedPeers().value(serverId).adultSearchModes);
    const auto shortId = send(request);
    QTRY_COMPARE(replies.torrents.size(), 2);
    QTRY_COMPARE(replies.files.size(), 2);
    QCOMPARE(replies.torrents.front().at(0).toString(), shortId);
    const auto shortHit = Replies::hit(replies.files.front());
    QCOMPARE(shortHit.sourcePeerId, serverId);
    QVERIFY(shortHit.remote);
    QVERIFY(shortHit.matchingPaths.front().contains(QStringLiteral("<b>") + movie + QStringLiteral("</b>")));

    request.adultMode = rats::domain::AdultContentMode::Only;
    send(request);
    QTRY_COMPARE(replies.torrents.size(), 1);
    QTRY_COMPARE(replies.files.size(), 1);
    QCOMPARE(Replies::hit(replies.torrents.front()).torrent.hash, excluded.hash);
    QCOMPARE(Replies::hit(replies.files.front()).torrent.hash, excluded.hash);
    request.adultMode = rats::domain::AdultContentMode::Hide;

    request.query = movie + " \"Ubuntu Linux\" 1080p";
    const auto phraseId = send(request);
    QTRY_COMPARE(replies.torrents.size(), 1);
    QTRY_COMPARE(replies.files.size(), 1);
    QCOMPARE(replies.files.front().at(0).toString(), phraseId);
    QCOMPARE(Replies::hit(replies.files.front()).torrent.hash, exact.hash);

    request.query = movie + " 1080p";
    request.sizeMax = 0;
    request.filesMax = 0;
    send(request);
    QTRY_COMPARE(replies.files.size(), 2);
    for (const auto& reply : replies.files)
        QVERIFY(Replies::hit(reply).torrent.hash != split.hash);

    request.query = "\"Linux 1080p\" ubntu";
    request.fuzzy = true;
    const auto fuzzyId = send(request);
    QTRY_COMPARE(replies.torrents.size(), 1);
    QTRY_COMPARE(replies.files.size(), 1);
    QCOMPARE(replies.files.front().at(0).toString(), fuzzyId);
    QVERIFY(Replies::hit(replies.files.front()).fuzzy);

    QVERIFY(serving.torrents()->setExcluded({exact.hash}, true));
    request.query = movie;
    request.fuzzy = false;
    request.filesMax = 1;
    send(request);
    QTRY_COMPARE(replies.torrents.size(), 1);
    QTRY_COMPARE(replies.files.size(), 1);
    QCOMPARE(Replies::hit(replies.torrents.front()).torrent.hash, prefix.hash);
    QCOMPARE(Replies::hit(replies.files.front()).torrent.hash, prefix.hash);
    bool detailReturned = false;
    serving.api()->call("torrent.get", {{"hash", exact.hash}, {"files", true}}, [&](const rats::Result& result) {
        QVERIFY(!result.ok());
        detailReturned = true;
    });
    QTRY_VERIFY_WITH_TIMEOUT(detailReturned, 2000);
    QVERIFY(serving.torrents()->setExcluded({exact.hash}, false));
    request.query = "\"Linux 1080p\" ubntu";
    request.fuzzy = true;
    request.filesMax = 0;

    // Delay both real request lanes on the serving node. Reply to the old
    // search after the same text was submitted again with different options.
    QList<QJsonObject> received;
    serving.transport()->registerHandler(QStringLiteral("search_v2"),
        [&](const QString& from, const QJsonObject& payload) {
            if (from == clientId)
                received.append(payload);
        });
    const auto oldId = send(request);
    QTRY_COMPARE(received.size(), 2);
    request.descending = false;
    const auto currentId = send(request);
    QTRY_COMPARE(received.size(), 4);
    QCOMPARE(received[2]["searchId"].toString(), currentId);
    QVERIFY(!received[2]["orderDesc"].toBool(true));

    SearchResultModel model;
    connect(sending.peerApi(), &rats::peer::PeerApi::remoteFileSearchResults, &model,
        [&](const QString&, const QJsonArray& hits) {
            for (const auto& item : hits)
                model.addFileResult(rats::domain::codec::searchHitFromJson(item.toObject()));
        });
    const auto reply = [&](const QString& id, const QString& kind, const SearchHit& hit) {
        return serving.transport()->sendMessage(clientId, QStringLiteral("search_v2_response"),
            { { "searchId", id }, { "kind", kind }, { "hit", rats::domain::codec::toJson(hit) } });
    };
    SearchHit hit;
    hit.torrent = exact;
    hit.fuzzy = true;
    hit.fromFileMatch = true;
    hit.matchingPaths = { "root/<b>Ubuntu</b>.mkv" };
    QVERIFY(reply(oldId, "files", hit));
    QVERIFY(reply(currentId, "files", hit));
    QVERIFY(reply(oldId, "torrents", hit));
    QVERIFY(reply(currentId, "files", hit));
    hit.fuzzy = false;
    hit.matchingPaths = { "root/<b>Ubuntu Linux</b>.mkv" };
    QVERIFY(reply(currentId, "files", hit));
    QTRY_COMPARE(replies.files.size(), 3);
    QTest::qWait(200);
    QCOMPARE(replies.files.size(), 3);
    QVERIFY(replies.torrents.isEmpty());
    QCOMPARE(model.rowCount(), 1);
    QVERIFY(!model.getHit(0).fuzzy);
    QCOMPARE(model.getHit(0).matchingPaths, hit.matchingPaths);

    // An in-flight result for a locally excluded remote-only hash is dropped.
    QVERIFY(sending.torrents()->setExcluded({exact.hash}, true));
    QVERIFY(reply(currentId, "files", hit));
    QVERIFY(reply(currentId, "torrents", hit));
    QTest::qWait(100);
    QCOMPARE(replies.files.size(), 3);
    QVERIFY(replies.torrents.isEmpty());
    QVERIFY(sending.torrents()->setExcluded({exact.hash}, false));

    // A late legacy response from the queried peer must be ignored even when
    // it claims to match the current text.
    QJsonObject legacyHit = rats::domain::codec::toJson(exact);
    legacyHit["text"] = request.query;
    QVERIFY(serving.transport()->sendMessage(clientId, "searchTorrent_response", legacyHit));
    QVERIFY(serving.transport()->sendMessage(clientId, "searchFiles_response", legacyHit));
    QVERIFY(reply(QString(), "files", hit));
    QTest::qWait(100);
    QCOMPARE(replies.files.size(), 3);
    QVERIFY(replies.torrents.isEmpty());

    QList<QJsonObject> metadataRequests;
    serving.transport()->registerHandler("torrent", [&](const QString& from, const QJsonObject& data) {
        if (from == clientId)
            metadataRequests.append(data);
    });
    SearchHit unknown = hit;
    unknown.torrent = fixture(5, "Unclassified result", {"readme.txt"});
    QVERIFY(reply(currentId, "torrents", unknown));
    QTRY_COMPARE(metadataRequests.size(), 1);
    QCOMPARE(metadataRequests.front()["classificationSearchId"].toString(), currentId);
    QVERIFY(replies.torrents.isEmpty());
    const auto nextId = send(request);
    QVERIFY(reply(nextId, "torrents", unknown));
    QTRY_COMPARE(metadataRequests.size(), 2);
    auto metadata = rats::domain::codec::toJson(unknown.torrent, {true, false});
    metadata["classificationSearchId"] = currentId;
    QVERIFY(serving.transport()->sendMessage(clientId, "torrent_response", metadata));
    QTest::qWait(100);
    QVERIFY(replies.torrents.isEmpty());
    metadata["classificationSearchId"] = nextId;
    QVERIFY(serving.transport()->sendMessage(clientId, "torrent_response", metadata));
    QTRY_COMPARE(replies.torrents.size(), 1);
    QVERIFY(reply(nextId, "files", unknown));
    QTRY_COMPARE(replies.files.size(), 1);
    QCOMPARE(metadataRequests.size(), 2);

    QVERIFY(serving.transport()->sendMessage(clientId, "client_info", {{"searchProtocol", 2}}));
    QTRY_VERIFY(!sending.peers()->connectedPeers().value(serverId).adultSearchModes);
    received.clear();
    request.adultMode = rats::domain::AdultContentMode::Only;
    send(request);
    QTest::qWait(150);
    QVERIFY(received.isEmpty());
    request.adultMode = rats::domain::AdultContentMode::Hide;
    const auto legacyModeId = send(request);
    QTRY_COMPARE(received.size(), 2);
    QVERIFY(received.front()["safeSearch"].toBool());
    QVERIFY(!received.front().contains("adultMode"));
    SearchHit adult = hit;
    adult.torrent = excluded;
    QVERIFY(reply(legacyModeId, "torrents", adult));
    QVERIFY(reply(legacyModeId, "torrents", hit));
    QTRY_COMPARE(replies.torrents.size(), 1);
    QCOMPARE(Replies::hit(replies.torrents.front()).torrent.hash, exact.hash);

    // Legacy-only peers aren't queried by the new client. Upgraded peers can
    // still serve ordinary queries received from an older client.
    QVERIFY(serving.transport()->sendMessage(clientId, "client_info", {}));
    QTRY_COMPARE(sending.peers()->connectedPeers().value(serverId).searchProtocol, 0);
    request = SearchService::Request{};
    request.query = "Ubuntu";
    request.adultMode = rats::domain::AdultContentMode::Hide;
    received.clear();
    send(request);

    const auto legacyReplies = std::make_shared<QVector<QJsonObject>>();
    sending.transport()->registerHandler("searchTorrent_response",
        [legacyReplies](const QString&, const QJsonObject& result) { legacyReplies->append(result); });
    QTest::qWait(200);
    QVERIFY(legacyReplies->isEmpty());
    QVERIFY(sending.transport()->sendMessage(serverId, "searchTorrent", { { "text", "Ubuntu" } }));
    QTRY_VERIFY(!legacyReplies->isEmpty());
    QVERIFY(replies.torrents.isEmpty());
    QVERIFY(replies.files.isEmpty());
    QVERIFY(received.isEmpty());

    // Replication/feed traffic can arrive with no search in progress. Verify
    // that bulk feed ingestion leaves the application's main thread.
    std::atomic_int mainInserts = 0;
    std::atomic_int workerInserts = 0;
    const auto indexed = connect(sending.indexing(), &rats::service::IndexingService::torrentIndexed, this,
        [&](const Torrent&) {
            if (QThread::currentThread() == thread())
                ++mainInserts;
            else
                ++workerInserts;
        }, Qt::DirectConnection);
    const auto disconnectIndexed = qScopeGuard([&] { disconnect(indexed); });
    QJsonArray feed;
    constexpr int feedSize = 64;
    for (int i = 0; i < feedSize; ++i)
        feed.append(rats::domain::codec::toJson(fixture(100 + i, "Synthetic feed item", { "feed.mkv" })));
    QVERIFY(serving.transport()->sendMessage(clientId, "feed_response",
        { { "feed", feed }, { "size", feedSize }, { "feedDate", QDateTime::currentSecsSinceEpoch() } }));
    QTRY_COMPARE(sending.feed()->size(), feedSize);
    QCOMPARE(mainInserts.load(), 0);
    QCOMPARE(workerInserts.load(), feedSize);

    serving.stop();
    QTRY_VERIFY(!sending.transport()->connectedPeerIds().contains(serverId));
    QTRY_VERIFY(!sending.peers()->connectedPeers().contains(serverId));
}

void TestPeerSearch::packagedPeer()
{
    const QString exe = qEnvironmentVariable("RATS_PEER_SEARCH_PACKAGE");
    if (exe.isEmpty())
        QSKIP("Run explicitly against an extracted package.");
    const bool modern = qEnvironmentVariableIntValue("RATS_PEER_SEARCH_LEGACY") == 0;
    QTemporaryDir servingData;
    QTemporaryDir sendingData;
    const int serverPort = tcpPort();
    const int clientPort = tcpPort();
    const int apiPort = tcpPort();
    QVERIFY(serverPort != clientPort && clientPort != apiPort && serverPort != apiPort);
    QVERIFY(prepareNode(servingData, serverPort, 0, apiPort));
    QVERIFY(prepareNode(sendingData, clientPort, serverPort));

    QProcess process;
    const QString package = QFileInfo(exe).absolutePath();
    process.setWorkingDirectory(package);
    process.setStandardOutputFile(servingData.filePath("package.log"));
    process.setProcessChannelMode(QProcess::MergedChannels);
    process.start(exe, { "--console", "--data-dir", servingData.path(), "--no-remember-data-dir" });
    QVERIFY(process.waitForStarted(10000));
    const auto stop = qScopeGuard([&] {
        process.kill();
        process.waitForFinished(5000);
#ifdef Q_OS_WIN
        QProcess daemon;
        daemon.start(package + "/searchd.exe", { "--config", servingData.filePath("sphinx.conf"), "--stopwait" });
        if (!daemon.waitForFinished(5000)) {
            daemon.kill();
            daemon.waitForFinished(1000);
        }
#endif
    });

    QNetworkAccessManager network;
    QTRY_VERIFY_WITH_TIMEOUT(callApi(network, apiPort, "search.torrents", { { "text", "ready" } })["success"].toBool(), 10000);
    const QString movie = QStringLiteral("\u7535\u5f71");
    const auto name = (movie + " Ubuntu StageFivePackage.mkv").toUtf8();
    const auto piece = QCryptographicHash::hash(QByteArray(1048576, 'k'), QCryptographicHash::Sha1);
    const auto data = QByteArray("d4:infod6:lengthi1048576e4:name") + QByteArray::number(name.size()) + ':' + name
        + QByteArray("12:piece lengthi1048576e6:pieces20:") + piece + QByteArray("ee");
    const QString file = servingData.filePath("sample.torrent");
    QVERIFY(writeFile(file, data));
    const auto imported = callApi(network, apiPort, "torrent.import", { { "path", file } });
    QVERIFY(imported["success"].toBool());
    const QString hash = imported["data"].toObject()["hash"].toString();
    QVERIFY(!hash.isEmpty());

    Application sending(options(sendingData));
    QVERIFY(sending.start());
    QTRY_VERIFY_WITH_TIMEOUT(!sending.peers()->connectedPeers().isEmpty(), 10000);
    const auto advertised = sending.peers()->connectedPeers();
    QCOMPARE(advertised.constBegin().value().searchProtocol, modern ? 2 : 0);
    Replies replies(sending.peerApi());
    auto id = searchId();
    SearchService::Request request;
    request.query = modern ? movie : QStringLiteral("StageFivePackage");
    sending.peerApi()->requestSearch(id, request);
    if (!modern) {
        const auto wireReplies = std::make_shared<QVector<QJsonObject>>();
        sending.transport()->registerHandler("searchFiles_response",
            [wireReplies](const QString&, const QJsonObject& reply) { wireReplies->append(reply); });
        QTest::qWait(200);
        QVERIFY(wireReplies->isEmpty());
        QVERIFY(sending.transport()->sendMessage(advertised.constBegin().key(), "searchFiles",
            { { "text", request.query } }));
        QTRY_VERIFY(!wireReplies->isEmpty());
        QCOMPARE(wireReplies->front()["hash"].toString(), hash);
        QVERIFY(replies.torrents.isEmpty());
        QVERIFY(replies.files.isEmpty());
        return;
    }
    QTRY_VERIFY_WITH_TIMEOUT(!replies.torrents.isEmpty(), 10000);
    QTRY_VERIFY(!replies.files.isEmpty());
    QCOMPARE(replies.files.front().at(0).toString(), id);
    QCOMPARE(Replies::hit(replies.files.front()).torrent.hash, hash);
    QVERIFY(!Replies::hit(replies.files.front()).matchingPaths.isEmpty());
    replies.clear();
    request.query = "\"StageFivePackage\" ubntu";
    request.fuzzy = true;
    id = searchId();
    sending.peerApi()->requestSearch(id, request);
    QTRY_VERIFY(!replies.files.isEmpty());
    QCOMPARE(replies.files.front().at(0).toString(), id);
    QVERIFY(Replies::hit(replies.files.front()).fuzzy);
}

QTEST_GUILESS_MAIN(TestPeerSearch)
#include "test_peer_search.moc"
