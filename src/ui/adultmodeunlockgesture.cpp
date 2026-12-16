#include "adultmodeunlockgesture.h"

#include <QGuiApplication>
#include <QMouseEvent>
#include <QWidget>
#include <QWindow>

AdultModeUnlockGesture::AdultModeUnlockGesture(QWidget* icon, std::function<bool()> unlock, Clock clock)
    : QObject(icon), icon_(icon), unlock_(std::move(unlock)), clock_(std::move(clock))
{
    elapsed_.start();
}

void AdultModeUnlockGesture::setEnabled(bool enabled)
{
    if (enabled == enabled_)
        return;
    enabled_ = enabled;
    reset();
    if (enabled_)
        qGuiApp->installEventFilter(this);
    else
        qGuiApp->removeEventFilter(this);
}

void AdultModeUnlockGesture::reset()
{
    clicks_.clear();
    pressed_ = false;
}

void AdultModeUnlockGesture::registerClick()
{
    constexpr qint64 windowNs = 3'000'000'000;
    const qint64 now = clock_ ? clock_() : elapsed_.nsecsElapsed();
    while (!clicks_.empty() && now - clicks_.front() > windowNs)
        clicks_.pop_front();
    clicks_.push_back(now);
    if (clicks_.size() == 5) {
        reset();
        if (unlock_())
            setEnabled(false);
    }
}

bool AdultModeUnlockGesture::eventFilter(QObject* watched, QEvent* event)
{
    const auto type = event->type();
    if (((type == QEvent::WindowDeactivate || type == QEvent::Hide)
            && (watched == icon_->window() || watched == icon_->window()->windowHandle()))
        || (watched == icon_ && type == QEvent::Hide)
        || (watched == icon_ && type == QEvent::UngrabMouse && pressed_)
        || type == QEvent::NonClientAreaMouseButtonPress
        || (type == QEvent::ApplicationStateChange && qGuiApp->applicationState() != Qt::ApplicationActive)) {
        reset();
        return false;
    }

    if (type != QEvent::MouseButtonPress && type != QEvent::MouseButtonDblClick && type != QEvent::MouseButtonRelease)
        return false;
    // QWidgetWindow routes each native mouse event to its actual widget.
    if (qobject_cast<QWindow*>(watched))
        return false;

    const auto* mouse = static_cast<QMouseEvent*>(event);
    if (type == QEvent::MouseButtonPress || type == QEvent::MouseButtonDblClick) {
        if (watched != icon_) {
            reset();
            return false;
        }
        // QLabel ignores other buttons. Consume their presses here so Qt
        // cannot propagate a right click on the icon as an outside press.
        if (mouse->button() == Qt::LeftButton)
            pressed_ = icon_->rect().contains(mouse->position().toPoint());
        return true;
    }

    if (mouse->button() != Qt::LeftButton)
        return false;
    if (watched != icon_ || !icon_->rect().contains(mouse->position().toPoint())) {
        if (pressed_)
            reset();
        return false;
    }
    if (pressed_) {
        pressed_ = false;
        registerClick();
    }
    // Consume the label's left-button events so propagation to its parent does
    // not turn the same click into an outside press.
    return true;
}
