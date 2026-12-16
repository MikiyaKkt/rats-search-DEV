#include "ui/adultmodeunlockgesture.h"

#include <QLabel>
#include <QMouseEvent>
#include <QPushButton>
#include <QtTest>

namespace {
struct Fixture {
    Fixture()
        : icon(QStringLiteral("Icon"), &window), elsewhere(QStringLiteral("Search"), &window),
          gesture(&icon, [this] { ++attempts; return saveSucceeds; }, [this] { return milliseconds * 1'000'000; })
    {
        window.resize(160, 100);
        icon.setGeometry(0, 0, 48, 48);
        elsewhere.setGeometry(72, 12, 80, 24);
        window.show();
        QCoreApplication::processEvents();
        gesture.setEnabled(true);
    }

    void click(qint64 time)
    {
        milliseconds = time;
        QTest::mouseClick(&icon, Qt::LeftButton);
    }

    QWidget window;
    QLabel icon;
    QPushButton elsewhere;
    qint64 milliseconds = 0;
    int attempts = 0;
    bool saveSucceeds = true;
    AdultModeUnlockGesture gesture;
};
}

class TestAdultModeUnlock : public QObject {
    Q_OBJECT

private slots:
    void boundaries_data();
    void boundaries();
    void expiredClickStartsSlidingWindow();
    void nativeDoubleClickCountsTwoReleases();
    void outsideAndDeactivationReset();
    void invalidReleaseAndNonLeftInput();
    void failedSaveAllowsFreshAttempt();
};

void TestAdultModeUnlock::boundaries_data()
{
    QTest::addColumn<int>("lastClick");
    QTest::addColumn<bool>("unlocks");
    QTest::newRow("just inside") << 2999 << true;
    QTest::newRow("inclusive boundary") << 3000 << true;
    QTest::newRow("just outside") << 3001 << false;
}

void TestAdultModeUnlock::boundaries()
{
    QFETCH(int, lastClick);
    QFETCH(bool, unlocks);
    Fixture fixture;
    for (const int time : {0, 700, 1500, 2200})
        fixture.click(time);
    QCOMPARE(fixture.attempts, 0);
    fixture.click(lastClick);
    QCOMPARE(fixture.attempts, unlocks ? 1 : 0);
}

void TestAdultModeUnlock::expiredClickStartsSlidingWindow()
{
    Fixture fixture;
    for (const int time : {0, 500, 1300, 2100, 3001})
        fixture.click(time);
    QCOMPARE(fixture.attempts, 0);
    fixture.click(3500);
    QCOMPARE(fixture.attempts, 1);
    for (int i = 0; i < 5; ++i)
        fixture.click(3501 + i);
    QCOMPARE(fixture.attempts, 1);
}

void TestAdultModeUnlock::nativeDoubleClickCountsTwoReleases()
{
    Fixture fixture;
    auto* window = fixture.window.windowHandle();
    QVERIFY(window);
    const QPoint point = fixture.icon.geometry().center();
    fixture.milliseconds = 100;
    QTest::mouseDClick(window, Qt::LeftButton, Qt::NoModifier, point, 1);
    fixture.milliseconds = 300;
    QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, point);
    fixture.milliseconds = 600;
    QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, point);
    QCOMPARE(fixture.attempts, 0);
    fixture.milliseconds = 900;
    QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, point);
    QCOMPARE(fixture.attempts, 1);
}

void TestAdultModeUnlock::outsideAndDeactivationReset()
{
    Fixture fixture;
    for (int i = 0; i < 4; ++i)
        fixture.click(i);
    QTest::mouseClick(&fixture.elsewhere, Qt::LeftButton);
    for (int i = 4; i < 8; ++i)
        fixture.click(i);
    QCOMPARE(fixture.attempts, 0);

    QEvent deactivate(QEvent::WindowDeactivate);
    QCoreApplication::sendEvent(&fixture.window, &deactivate);
    for (int i = 8; i < 12; ++i)
        fixture.click(i);
    QCOMPARE(fixture.attempts, 0);
    fixture.click(12);
    QCOMPARE(fixture.attempts, 1);
}

void TestAdultModeUnlock::invalidReleaseAndNonLeftInput()
{
    Fixture fixture;
    for (int i = 0; i < 4; ++i)
        fixture.click(i);
    QTest::mouseRelease(&fixture.icon, Qt::LeftButton); // no matching press
    QCOMPARE(fixture.attempts, 0);

    QTest::mousePress(&fixture.icon, Qt::LeftButton);
    QTest::mouseRelease(&fixture.icon, Qt::LeftButton, Qt::NoModifier, {100, 90});
    for (int i = 4; i < 8; ++i)
        fixture.click(i);
    QTest::mouseClick(&fixture.icon, Qt::RightButton);
    const QPoint point = fixture.icon.rect().center();
    QWheelEvent wheel(point, fixture.icon.mapToGlobal(point), {}, {0, 120}, Qt::NoButton, Qt::NoModifier, Qt::NoScrollPhase, false);
    QCoreApplication::sendEvent(&fixture.icon, &wheel);
    QCOMPARE(fixture.attempts, 0);
    fixture.click(8);
    QCOMPARE(fixture.attempts, 1);
}

void TestAdultModeUnlock::failedSaveAllowsFreshAttempt()
{
    Fixture fixture;
    fixture.saveSucceeds = false;
    for (int i = 0; i < 5; ++i)
        fixture.click(i);
    QCOMPARE(fixture.attempts, 1);
    fixture.saveSucceeds = true;
    for (int i = 5; i < 9; ++i)
        fixture.click(i);
    QCOMPARE(fixture.attempts, 1);
    fixture.click(9);
    QCOMPARE(fixture.attempts, 2);
}

QTEST_MAIN(TestAdultModeUnlock)
#include "test_adult_mode_unlock.moc"
