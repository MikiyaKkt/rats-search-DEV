#ifndef RATS_UI_TORRENTIMPORTDIALOG_H
#define RATS_UI_TORRENTIMPORTDIALOG_H

#include "services/torrent_import_item.h"

#include <QDialog>

class QCheckBox;
class QLabel;
class QProgressBar;
class QPushButton;
class QPlainTextEdit;
class TorrentImportResults;
namespace rats::app { class Application; }

class TorrentImportDialog : public QDialog {
    Q_OBJECT

public:
    TorrentImportDialog(rats::app::Application* app, QStringList paths, bool includesDirectory, QWidget* parent);
    explicit TorrentImportDialog(rats::app::Application* app, QWidget* parent);

public slots:
    void reject() override;

private:
    void start(const QStringList& paths);
    void setup(bool includesDirectory);
    void requestCancel();
    void receive(const QVector<rats::service::TorrentImportItem>& items);
    void finish(bool cancelled);
    void updateSummary();

    rats::app::Application* app_;
    QStringList paths_;
    TorrentImportResults* results_;
    QPlainTextEdit* links_ = nullptr;
    QCheckBox* recursive_;
    QCheckBox* favorites_;
    QLabel* status_;
    QLabel* summary_;
    QProgressBar* progress_;
    QPushButton* start_;
    QPushButton* cancel_;
    QPushButton* retry_;
    QVector<rats::domain::Torrent> toFavorite_;
    bool running_ = false;
    bool magnets_ = false;
};

#endif
