#ifndef RATS_UI_ADULTMODEUNLOCKGESTURE_H
#define RATS_UI_ADULTMODEUNLOCKGESTURE_H

#include <QElapsedTimer>
#include <QObject>
#include <deque>
#include <functional>

class QWidget;

class AdultModeUnlockGesture : public QObject {
public:
    using Clock = std::function<qint64()>; // monotonic nanoseconds

    AdultModeUnlockGesture(QWidget* icon, std::function<bool()> unlock, Clock clock = {});
    void setEnabled(bool enabled);

protected:
    bool eventFilter(QObject* watched, QEvent* event) override;

private:
    void reset();
    void registerClick();

    QWidget* icon_;
    std::function<bool()> unlock_;
    Clock clock_;
    QElapsedTimer elapsed_;
    std::deque<qint64> clicks_;
    bool enabled_ = false;
    bool pressed_ = false;
};

#endif
