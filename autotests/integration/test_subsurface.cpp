/*
    SPDX-FileCopyrightText: 2026 Xaver Hugl <xaver.hugl@kde.org>

    SPDX-License-Identifier: GPL-2.0-or-later
*/

#include "core/region.h"
#include "kwin_wayland_test.h"
#include "wayland/subcompositor.h"
#include "wayland/surface.h"
#include "wayland_server.h"

#include <KWayland/Client/subsurface.h>

namespace KWin
{

class SubsurfaceTest : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void initTestCase();
    void init();
    void cleanup();

    void doubleCommitDamage();
    void testDoubleCommit();
};

void SubsurfaceTest::initTestCase()
{
    qRegisterMetaType<Window *>();

    QVERIFY(waylandServer()->init(qAppName()));
    kwinApp()->start();
    Test::setOutputConfig({
        Rect(0, 0, 1280, 1024),
    });
}

void SubsurfaceTest::init()
{
    QVERIFY(Test::setupWaylandConnection());
}

void SubsurfaceTest::cleanup()
{
    Test::destroyWaylandConnection();
}

void SubsurfaceTest::doubleCommitDamage()
{
    // This test verifies that committing a synchronized subsurface twice
    // before committing the parent doesn't throw away damage requests
    Test::XdgToplevelWindow window;
    QVERIFY(window.show());

    std::unique_ptr<KWayland::Client::Surface> surface = Test::createSurface();
    const auto subsurface = Test::createSubSurface(surface.get(), window.m_surface.get());
    Test::render(surface.get(), QSize(10, 10), Qt::red);
    QVERIFY(window.presentWait());

    SurfaceInterface *kwinSurface = window.m_window->surface()->above().front()->surface();
    QVERIFY(kwinSurface);

    QSignalSpy damaged(kwinSurface, &SurfaceInterface::damaged);

    // damage from a first commit must not be overwritten by a second commit
    surface->damageBuffer(QRect(0, 0, 10, 10));
    surface->commit(KWayland::Client::Surface::CommitFlag::None);
    // commit it again, before committing the parent
    surface->commit(KWayland::Client::Surface::CommitFlag::None);
    // commit the parent
    QVERIFY(window.presentWait());
    QCOMPARE(damaged.count(), 1);
    QCOMPARE(damaged.first().last().value<Region>(), Region(0, 0, 10, 10));

    // damage from each commit should be added together
    damaged.clear();
    surface->damageBuffer(QRect(0, 0, 5, 5));
    surface->commit(KWayland::Client::Surface::CommitFlag::None);
    surface->damageBuffer(QRect(5, 5, 5, 5));
    surface->commit(KWayland::Client::Surface::CommitFlag::None);
    QVERIFY(window.presentWait());
    QCOMPARE(damaged.count(), 1);
    QCOMPARE(damaged.first().last().value<Region>(), Region(0, 0, 5, 5) | Rect(5, 5, 5, 5));
}

void SubsurfaceTest::testDoubleCommit()
{
    // This test verifies that committing a nested subsurface twice
    // doesn't block the transaction when the parent surface is committed
    Test::XdgToplevelWindow window;
    QVERIFY(window.show());

    std::unique_ptr<KWayland::Client::Surface> surface1 = Test::createSurface();
    const auto subsurface1 = Test::createSubSurface(surface1.get(), window.m_surface.get());
    Test::render(surface1.get(), QSize(10, 10), Qt::red);
    std::unique_ptr<KWayland::Client::Surface> surface2 = Test::createSurface();
    const auto subsurface2 = Test::createSubSurface(surface2.get(), surface1.get());
    Test::render(surface2.get(), QSize(10, 10), Qt::red);
    QVERIFY(window.presentWait());

    SurfaceInterface *kwinSurface = window.m_window->surface()->above().front()->surface();
    QVERIFY(kwinSurface);

    surface2->commit(KWayland::Client::Surface::CommitFlag::None);
    surface1->commit(KWayland::Client::Surface::CommitFlag::None);
    surface2->commit(KWayland::Client::Surface::CommitFlag::None);
    surface1->commit(KWayland::Client::Surface::CommitFlag::None);

    QVERIFY(window.presentWait());
}

}

WAYLANDTEST_MAIN(KWin::SubsurfaceTest)
#include "test_subsurface.moc"
