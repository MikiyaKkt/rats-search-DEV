#ifndef TORRENTFILESWIDGET_H
#define TORRENTFILESWIDGET_H

#include <QLabel>
#include <QThreadPool>
#include <QVector>
#include <QWidget>
#include <atomic>
#include <memory>

#include "domain/torrent.h"

namespace rats::app {
class Application;
}
class QTreeView;
class TorrentFileTreeModel;

/**
 * @brief Widget for displaying torrent file list in a tree view
 *
 * This widget displays the hierarchical file structure of a torrent.
 * It is designed to be placed at the bottom of the main window (like
 * qBittorrent).
 *
 * Features:
 * - Hierarchical file tree with folders and files
 * - File size display
 * - Explicit versioned download selection dialog; browsing stays read-only
 * - File type icons based on extension
 */
class TorrentFilesWidget : public QWidget {
    Q_OBJECT

public:
    explicit TorrentFilesWidget(QWidget* parent = nullptr);
    ~TorrentFilesWidget();

    /**
     * @brief Provide access to the running application (for on-demand file
     * fetch).
     */
    void setApplication(rats::app::Application* app) { app_ = app; }

    /**
     * @brief Set files for the given torrent
     * @param hash Torrent info hash
     * @param name Torrent name (for display)
     * @param files File list (path + size)
     */
    void setFiles(const QString& hash, const QString& name, const QVector<rats::domain::File>& files);

    /**
     * @brief Display the supplied torrent's embedded file list.
     */
    void setTorrent(const rats::domain::Torrent& torrent);

    /**
     * @brief Whether the panel is currently showing a non-empty file list.
     */
    bool hasFiles() const;
    bool hasCompleteFiles(int expected) const { return fileCount_ > 0 && fileCount_ >= expected; }
    void setStatus(const QString& text);

    /**
     * @brief Clear the file tree
     */
    void clear();


private:
    void setupUi();

    void cancelBuild();
    rats::app::Application* app_ = nullptr;

    // UI elements
    QLabel* titleLabel_;
    QLabel* infoLabel_;
    QTreeView* filesTree_;
    TorrentFileTreeModel* model_;

    // Current state
    QString currentHash_;
    int fileCount_ = 0;
    bool hasStatus_ = false;
    QThreadPool buildPool_;
    std::shared_ptr<std::atomic_bool> buildCancellation_;
};

#endif // TORRENTFILESWIDGET_H
