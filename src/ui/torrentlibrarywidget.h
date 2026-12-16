#ifndef RATS_UI_TORRENTLIBRARYWIDGET_H
#define RATS_UI_TORRENTLIBRARYWIDGET_H

#include "data/torrent_repository.h"
#include "torrenttablewidget.h"

class QComboBox;
class QLabel;
class QPushButton;
class QSpinBox;

class TorrentLibraryWidget : public TorrentTableWidget {
    Q_OBJECT

public:
    explicit TorrentLibraryWidget(QWidget* parent = nullptr);
    void setAdultContentMode(rats::domain::AdultContentMode mode);
    static void confirmExclusion(QWidget* parent, rats::data::TorrentRepository* repository, const QStringList& hashes);
    static void manageExclusions(QWidget* parent, rats::data::TorrentRepository* repository);

signals:
    void pageChanging();
    void metadataRefreshed();
    void statusMessage(const QString& message, int timeoutMs);

protected:
    void refresh() override;
    void onApplicationSet() override;
    void showEvent(QShowEvent* event) override;
    QMenu* buildContextMenu(const rats::domain::Torrent& torrent) override;
    bool torrentVisible(const rats::domain::Torrent& torrent) const override;

private:
    void loadPage(int page, const QString& selectedHash = {});
    void syncPageSize();
    void refetchMetadata(const rats::domain::Torrent& torrent);

    QComboBox* type_;
    QComboBox* pageSize_;
    QSpinBox* pageNumber_;
    QLabel* pageStatus_;
    QPushButton* previous_;
    QPushButton* next_;
    int currentPage_ = 1;
    quint64 requestId_ = 0;
    bool metadataRefreshing_ = false;
    rats::domain::AdultContentMode adultMode_ = rats::domain::AdultContentMode::Hide;
};

#endif
