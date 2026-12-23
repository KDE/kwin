/*
    SPDX-FileCopyrightText: 2026 Ian Maurice <nukecl34r@gmail.com>

    SPDX-License-Identifier: GPL-2.0-or-later
*/

#include "kwin_wayland_test.h"

#include "effect/effecthandler.h"
#include "effect/effectloader.h"
#include "effect/quickeffect.h"
#include "wayland_server.h"
#include "window.h"
#include "workspace.h"

#include <KWayland/Client/surface.h>

#include <QAccessible>
#include <QQuickWindow>

using namespace KWin;

class WindowViewTest : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void initTestCase();
    void cleanup();
    void testAccessibleActivation();
};

void WindowViewTest::initTestCase()
{
    QVERIFY(waylandServer()->init(qAppName()));
#if KWIN_BUILD_ACTIVITIES
    // DesktopBackgroundItem needs the current activity.
    kwinApp()->setUseKActivities(true);
#endif
    KConfigGroup plugins(kwinApp()->config(), QStringLiteral("Plugins"));
    for (const QString &name : EffectLoader().listOfKnownEffects()) {
        plugins.writeEntry(name + QStringLiteral("Enabled"), name == QStringLiteral("windowview"));
    }
    kwinApp()->start();
    Test::setOutputConfig({Rect(0, 0, 1280, 1024)});
}

void WindowViewTest::cleanup()
{
    Test::destroyWaylandConnection();
}

static QAccessibleInterface *findByName(QAccessibleInterface *parent, const QString &name)
{
    for (int i = 0; i < parent->childCount(); ++i) {
        auto child = parent->child(i);
        if (!child) {
            continue;
        }
        if (child->text(QAccessible::Name) == name) {
            return child;
        }
        if (auto match = findByName(child, name)) {
            return match;
        }
    }
    return nullptr;
}

void WindowViewTest::testAccessibleActivation()
{
    QVERIFY(Test::setupWaylandConnection());
    std::unique_ptr<KWayland::Client::Surface> surface(Test::createSurface());
    std::unique_ptr<Test::XdgToplevel> toplevel(Test::createXdgToplevelSurface(surface.get()));
    toplevel->set_title(QStringLiteral("First"));
    Window *first = Test::renderAndWaitForShown(surface.get(), QSize(320, 240), Qt::blue);
    QVERIFY(first);
    first->setMinimized(true);
    QTRY_COMPARE(first->isMinimized(), true);

    std::unique_ptr<KWayland::Client::Surface> otherSurface(Test::createSurface());
    std::unique_ptr<Test::XdgToplevel> otherToplevel(Test::createXdgToplevelSurface(otherSurface.get()));
    otherToplevel->set_title(QStringLiteral("Second"));
    Window *second = Test::renderAndWaitForShown(otherSurface.get(), QSize(320, 240), Qt::red);
    QVERIFY(second);
    QCOMPARE(workspace()->activeWindow(), second);

    auto effect = qobject_cast<QuickSceneEffect *>(effects->findEffect(QStringLiteral("windowview")));
    QVERIFY(effect);
    QVERIFY(QMetaObject::invokeMethod(effect, "activate"));
    QTRY_VERIFY(effect->activeView());
    auto root = QAccessible::queryAccessibleInterface(effect->activeView()->window());
    QVERIFY(root);
    QTRY_VERIFY(findByName(root, first->caption()));
    auto item = findByName(root, first->caption());
    auto action = item->actionInterface();
    QVERIFY(action);
    QVERIFY(action->actionNames().contains(QAccessibleActionInterface::pressAction()));
    QCOMPARE(item->role(), QAccessible::ListItem);
    QVERIFY(item->state().selectable);

    QSignalSpy activatedSpy(workspace(), &Workspace::windowActivated);
    action->doAction(QAccessibleActionInterface::pressAction());
    QTRY_VERIFY(!effect->isRunning());
    QCOMPARE(workspace()->activeWindow(), first);
    QVERIFY(!first->isMinimized());
    QCOMPARE(activatedSpy.count(), 1);
}

WAYLANDTEST_MAIN(WindowViewTest)

#include "windowview_test.moc"
