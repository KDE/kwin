/*
    KWin - the KDE window manager
    This file is part of the KDE project.

    SPDX-FileCopyrightText: 2020 Marco Martin <mart@kde.org>
    SPDX-FileCopyrightText: 2026 Kristen McWilliam <kristen@kde.org>

    SPDX-License-Identifier: GPL-2.0-or-later
*/
#include "kwin_wayland_test.h"

#include "core/output.h"
#include "inputmethod.h"
#include "inputpanelv1window.h"
#include "keyboard_input.h"
#include "main.h"
#include "pointer_input.h"
#include "qwayland-input-method-unstable-v1.h"
#include "qwayland-text-input-unstable-v3.h"
#include "virtualkeyboard_dbus.h"
#include "wayland/clientconnection.h"
#include "wayland/display.h"
#include "wayland/seat.h"
#include "wayland/surface.h"
#include "wayland_server.h"
#include "window.h"
#include "workspace.h"
#include "xkb.h"

#include <QDBusConnection>
#include <QDBusMessage>
#include <QDBusPendingReply>
#include <QPainter>
#include <QRasterWindow>
#include <QSignalSpy>
#include <QTest>

#include <KWayland/Client/compositor.h>
#include <KWayland/Client/connection_thread.h>
#include <KWayland/Client/output.h>
#include <KWayland/Client/region.h>
#include <KWayland/Client/registry.h>
#include <KWayland/Client/seat.h>
#include <KWayland/Client/surface.h>
#include <KWayland/Client/textinput.h>
#include <linux/input-event-codes.h>
#include <memory>
#include <sys/mman.h>
#include <wayland-client.h>

using namespace KWin;
using KWin::VirtualKeyboardDBus;

class InputMethodTest : public QObject
{
    Q_OBJECT
private Q_SLOTS:
    void initTestCase();
    void init();
    void cleanup();

    void testOpenClose();
    void testEnableDisableV3();
    void testEnableActive();
    void testShowPanelWithoutInputContext();
    void testHidePanel();
    void testUnmapPanel();
    void testReactivateFocus();
    void testSwitchFocusedSurfaces();
    void testV2V3SameClient();
    void testV3Styling();
    void testDisableShowInputPanel();
    void testModifierForwarding();
    void testModifierForwardingAsyncReplay();
    void testFakeEventFallback();
    void testOverlayPositioning_data();
    void testOverlayPositioning();
    void testV3AutoCommit();
    void testSendRepeatInfo();
    void testSendRepeatInfoV10();
    void testWindowNoIMActivation();
    void testForceActivate();
    void testMouseClickDoesNotShowPanel();

private:
    void touchNow()
    {
        static int time = 0;
        Test::touchDown(0, {100, 100}, ++time);
        Test::touchUp(0, ++time);
    }
};

void InputMethodTest::initTestCase()
{
    QDBusConnection::sessionBus().registerService(QStringLiteral("org.kde.kwin.testvirtualkeyboard"));

    qRegisterMetaType<KWin::Window *>();
    qRegisterMetaType<KWayland::Client::Output *>();

    QVERIFY(waylandServer()->init(qAppName()));

    static_cast<WaylandTestApplication *>(kwinApp())->setInputMethodServerToStart("internal");
    kwinApp()->start();
    Test::setOutputConfig({
        Rect(0, 0, 1280, 1024),
        Rect(1280, 0, 1280, 1024),
    });
    const auto outputs = workspace()->outputs();
    QCOMPARE(outputs.count(), 2);
    QCOMPARE(outputs[0]->geometry(), Rect(0, 0, 1280, 1024));
    QCOMPARE(outputs[1]->geometry(), Rect(1280, 0, 1280, 1024));
}

void InputMethodTest::init()
{
    workspace()->setActiveOutput(QPoint(640, 512));
    KWin::input()->pointer()->warp(QPoint(640, 512));

    touchNow();

    QVERIFY(Test::setupWaylandConnection(waylandServer()->createInputMethodConnection(), Test::AdditionalWaylandInterface::Seat | Test::AdditionalWaylandInterface::TextInputManagerV2 | Test::AdditionalWaylandInterface::InputMethodV1 | Test::AdditionalWaylandInterface::TextInputManagerV3));

    kwinApp()->inputMethod()->setMode(InputMethod::VirtualKeyboardVisibility::NonMouseInput);
}

void InputMethodTest::cleanup()
{
    Test::destroyWaylandConnection();
}

void InputMethodTest::testOpenClose()
{
    QSignalSpy windowAddedSpy(workspace(), &Workspace::windowAdded);
    QSignalSpy windowRemovedSpy(workspace(), &Workspace::windowRemoved);

    // Create an xdg_toplevel surface and wait for the compositor to catch up.
    std::unique_ptr<KWayland::Client::Surface> surface(Test::createSurface());
    std::unique_ptr<Test::XdgToplevel> shellSurface(Test::createXdgToplevelSurface(surface.get()));
    Window *window = Test::renderAndWaitForShown(surface.get(), QSize(1280, 1024), Qt::red);
    QVERIFY(window);
    QVERIFY(window->isActive());
    QCOMPARE(window->frameGeometry().size(), QSize(1280, 1024));
    QSignalSpy frameGeometryChangedSpy(window, &Window::frameGeometryChanged);
    QSignalSpy toplevelConfigureRequestedSpy(shellSurface.get(), &Test::XdgToplevel::configureRequested);
    QSignalSpy surfaceConfigureRequestedSpy(shellSurface->xdgSurface(), &Test::XdgSurface::configureRequested);
    QVERIFY(surfaceConfigureRequestedSpy.wait());

    std::unique_ptr<KWayland::Client::TextInput> textInput(Test::waylandTextInputManager()->createTextInput(Test::waylandSeat()));
    QVERIFY(textInput != nullptr);

    // Show the keyboard
    touchNow();
    textInput->enable(surface.get());
    textInput->showInputPanel();
    QSignalSpy paneladded(kwinApp()->inputMethod(), &KWin::InputMethod::panelChanged);
    QVERIFY(windowAddedSpy.wait());
    QCOMPARE(paneladded.count(), 1);

    Window *keyboardClient = windowAddedSpy.last().first().value<Window *>();
    QVERIFY(keyboardClient);
    QVERIFY(keyboardClient->isInputMethod());

    // Do the actual resize
    QVERIFY(surfaceConfigureRequestedSpy.wait());

    Test::render(surface.get(), toplevelConfigureRequestedSpy.last().first().value<QSize>(), Qt::red);
    QVERIFY(frameGeometryChangedSpy.wait());

    QCOMPARE(window->frameGeometry().height(), 1024 - keyboardClient->frameGeometry().height());

    // Hide the keyboard
    textInput->hideInputPanel();

    QVERIFY(surfaceConfigureRequestedSpy.wait());
    Test::render(surface.get(), toplevelConfigureRequestedSpy.last().first().value<QSize>(), Qt::red);
    QVERIFY(frameGeometryChangedSpy.wait());

    QCOMPARE(window->frameGeometry().height(), 1024);

    // show the keyboard again
    touchNow();
    textInput->enable(surface.get());
    textInput->showInputPanel();

    QVERIFY(surfaceConfigureRequestedSpy.wait());
    QVERIFY(keyboardClient->isShown());

    // Destroy the test window.
    shellSurface.reset();
    QVERIFY(Test::waitForWindowClosed(window));
}

void InputMethodTest::testEnableDisableV3()
{
    // Create an xdg_toplevel surface and wait for the compositor to catch up.
    std::unique_ptr<KWayland::Client::Surface> surface(Test::createSurface());
    std::unique_ptr<Test::XdgToplevel> shellSurface(Test::createXdgToplevelSurface(surface.get()));
    Window *window = Test::renderAndWaitForShown(surface.get(), QSize(1280, 1024), Qt::red);
    QVERIFY(window);
    QVERIFY(window->isActive());
    QCOMPARE(window->frameGeometry().size(), QSize(1280, 1024));

    auto textInputV3 = std::make_unique<Test::TextInputV3>();
    textInputV3->init(Test::waylandTextInputManagerV3()->get_text_input(Test::kwinSeat()->object()));

    // Show the keyboard
    touchNow();
    textInputV3->enable();

    QSignalSpy windowAddedSpy(workspace(), &Workspace::windowAdded);
    QSignalSpy inputMethodActiveSpy(kwinApp()->inputMethod(), &InputMethod::activeChanged);
    // just enabling the text-input should not show it but rather on commit
    QVERIFY(!kwinApp()->inputMethod()->isActive());
    textInputV3->commit();
    QVERIFY(inputMethodActiveSpy.count() || inputMethodActiveSpy.wait());
    QVERIFY(kwinApp()->inputMethod()->isActive());

    QVERIFY(windowAddedSpy.wait());
    Window *keyboardClient = windowAddedSpy.last().first().value<Window *>();
    QVERIFY(keyboardClient);
    QVERIFY(keyboardClient->isInputMethod());
    QVERIFY(keyboardClient->isShown());

    // Text input v3 doesn't have hideInputPanel, just simiulate the hide from dbus call
    kwinApp()->inputMethod()->hide();
    QVERIFY(!keyboardClient->isShown());

    QSignalSpy hiddenChangedSpy(keyboardClient, &Window::hiddenChanged);
    // Force enable the text input object. This is what's done by Gtk.
    textInputV3->enable();
    textInputV3->commit();

    hiddenChangedSpy.wait();
    QVERIFY(keyboardClient->isShown());

    // disable text input and ensure that it is not hiding input panel without commit
    inputMethodActiveSpy.clear();
    QVERIFY(kwinApp()->inputMethod()->isActive());
    textInputV3->disable();
    textInputV3->commit();
    QVERIFY(inputMethodActiveSpy.count() || inputMethodActiveSpy.wait());
    QVERIFY(!kwinApp()->inputMethod()->isActive());
}

void InputMethodTest::testEnableActive()
{
    // This test verifies that enabling text-input twice won't change the active input method status.
    QVERIFY(!kwinApp()->inputMethod()->isActive());

    // Create an xdg_toplevel surface and wait for the compositor to catch up.
    std::unique_ptr<KWayland::Client::Surface> surface(Test::createSurface());
    std::unique_ptr<Test::XdgToplevel> shellSurface(Test::createXdgToplevelSurface(surface.get()));
    Window *window = Test::renderAndWaitForShown(surface.get(), QSize(1280, 1024), Qt::red);
    QVERIFY(window);
    QVERIFY(window->isActive());

    // Show the keyboard
    QSignalSpy windowAddedSpy(workspace(), &Workspace::windowAdded);
    std::unique_ptr<KWayland::Client::TextInput> textInput(Test::waylandTextInputManager()->createTextInput(Test::waylandSeat()));
    textInput->enable(surface.get());
    QSignalSpy paneladded(kwinApp()->inputMethod(), &KWin::InputMethod::panelChanged);
    QVERIFY(paneladded.wait());
    textInput->showInputPanel();
    QVERIFY(windowAddedSpy.wait());
    QVERIFY(kwinApp()->inputMethod()->isActive());

    // Ask the keyboard to be shown again.
    QSignalSpy activateSpy(kwinApp()->inputMethod(), &InputMethod::activeChanged);
    textInput->enable(surface.get());
    textInput->showInputPanel();
    activateSpy.wait(200);
    QVERIFY(activateSpy.isEmpty());
    QVERIFY(kwinApp()->inputMethod()->isActive());

    // Destroy the test window.
    shellSurface.reset();
    QVERIFY(Test::waitForWindowClosed(window));
}

/*!
 * Verifies that we don't show the OSK if there is no context.
 */
void InputMethodTest::testShowPanelWithoutInputContext()
{
    auto *inputMethod = kwinApp()->inputMethod();
    inputMethod->hide();
    QVERIFY(!inputMethod->isActive());
    QSignalSpy activateSpy(Test::inputMethod(), &Test::MockInputMethod::activate);

    std::unique_ptr<KWayland::Client::Surface> surface(Test::createSurface());
    std::unique_ptr<Test::XdgToplevel> shellSurface(Test::createXdgToplevelSurface(surface.get()));
    Window *window = Test::renderAndWaitForShown(surface.get(), QSize(1280, 1024), Qt::red);
    QVERIFY(window);
    QVERIFY(window->isActive());

    auto panelSurface = Test::createSurface();
    auto panelRole = Test::createInputPanelSurfaceV1(panelSurface.get(), Test::waylandOutputs().first(), Test::MockInputMethod::Mode::TopLevel);
    QVERIFY(panelRole);
    Test::render(panelSurface.get(), QSize(1280, 400), Qt::blue);
    QTRY_VERIFY(inputMethod->panel());
    QTRY_VERIFY(inputMethod->panel()->surface()->isMapped());
    QVERIFY(!inputMethod->isVisible());
    QVERIFY(!inputMethod->isActive());

    std::unique_ptr<KWayland::Client::TextInput> textInput(Test::waylandTextInputManager()->createTextInput(Test::waylandSeat()));
    QVERIFY(textInput);
    touchNow();
    // Ask to show the panel when there is no context created
    textInput->showInputPanel();
    QVERIFY(Test::waylandSync());
    QCOMPARE(activateSpy.count(), 0);
    QVERIFY(!inputMethod->isActive());
    QVERIFY(!inputMethod->isVisible());

    shellSurface.reset();
    QVERIFY(Test::waitForWindowClosed(window));
}

void InputMethodTest::testHidePanel()
{
    QVERIFY(!kwinApp()->inputMethod()->isActive());

    touchNow();
    QSignalSpy windowAddedSpy(workspace(), &Workspace::windowAdded);
    QSignalSpy windowRemovedSpy(workspace(), &Workspace::windowRemoved);

    QSignalSpy activateSpy(kwinApp()->inputMethod(), &InputMethod::activeChanged);
    std::unique_ptr<KWayland::Client::TextInput> textInput(Test::waylandTextInputManager()->createTextInput(Test::waylandSeat()));

    // Create an xdg_toplevel surface and wait for the compositor to catch up.
    std::unique_ptr<KWayland::Client::Surface> surface(Test::createSurface());
    std::unique_ptr<Test::XdgToplevel> shellSurface(Test::createXdgToplevelSurface(surface.get()));
    Window *window = Test::renderAndWaitForShown(surface.get(), QSize(1280, 1024), Qt::red);
    waylandServer()->seat()->setFocusedTextInputSurface(window->surface());

    textInput->enable(surface.get());
    QSignalSpy paneladded(kwinApp()->inputMethod(), &KWin::InputMethod::panelChanged);
    QVERIFY(paneladded.wait());
    textInput->showInputPanel();
    QVERIFY(windowAddedSpy.wait());

    QCOMPARE(workspace()->activeWindow(), window);

    QCOMPARE(windowAddedSpy.count(), 2);
    QVERIFY(activateSpy.count() || activateSpy.wait());
    QVERIFY(kwinApp()->inputMethod()->isActive());

    auto keyboardWindow = kwinApp()->inputMethod()->panel();
    auto ipsurface = Test::inputPanelSurface();
    QVERIFY(keyboardWindow);
    windowRemovedSpy.clear();
    delete ipsurface;
    QVERIFY(kwinApp()->inputMethod()->isVisible());
    QVERIFY(windowRemovedSpy.count() || windowRemovedSpy.wait());
    QVERIFY(!kwinApp()->inputMethod()->isVisible());

    // Destroy the test window.
    shellSurface.reset();
    QVERIFY(Test::waitForWindowClosed(window));
}

void InputMethodTest::testUnmapPanel()
{
    QVERIFY(!kwinApp()->inputMethod()->isActive());

    touchNow();
    QSignalSpy windowAddedSpy(workspace(), &Workspace::windowAdded);

    QSignalSpy activateSpy(kwinApp()->inputMethod(), &InputMethod::activeChanged);
    std::unique_ptr<KWayland::Client::TextInput> textInput(Test::waylandTextInputManager()->createTextInput(Test::waylandSeat()));

    // Create an xdg_toplevel surface and wait for the compositor to catch up.
    std::unique_ptr<KWayland::Client::Surface> surface(Test::createSurface());
    std::unique_ptr<Test::XdgToplevel> shellSurface(Test::createXdgToplevelSurface(surface.get()));
    Window *window = Test::renderAndWaitForShown(surface.get(), QSize(1280, 1024), Qt::red);
    waylandServer()->seat()->setFocusedTextInputSurface(window->surface());

    textInput->enable(surface.get());
    QSignalSpy paneladded(kwinApp()->inputMethod(), &KWin::InputMethod::panelChanged);
    QVERIFY(paneladded.wait());
    textInput->showInputPanel();
    QVERIFY(windowAddedSpy.wait());

    QCOMPARE(workspace()->activeWindow(), window);

    QCOMPARE(windowAddedSpy.count(), 2);
    QVERIFY(activateSpy.count() || activateSpy.wait());
    QVERIFY(kwinApp()->inputMethod()->isActive());

    auto keyboardWindow = kwinApp()->inputMethod()->panel();
    auto ipsurface = Test::inputPanelSurface();
    QVERIFY(keyboardWindow);
    QVERIFY(kwinApp()->inputMethod()->isVisible());

    QSignalSpy panelHiddenSpy(kwinApp()->inputMethod(), &InputMethod::visibleChanged);
    ipsurface->attachBuffer((wl_buffer *)nullptr);
    ipsurface->commit();
    QVERIFY(panelHiddenSpy.count() || panelHiddenSpy.wait());
    QVERIFY(!kwinApp()->inputMethod()->isVisible());

    // Destroy the test window.
    shellSurface.reset();
    QVERIFY(Test::waitForWindowClosed(window));
}

void InputMethodTest::testReactivateFocus()
{
    touchNow();
    QVERIFY(!kwinApp()->inputMethod()->isActive());

    std::unique_ptr<KWayland::Client::Surface> surface(Test::createSurface());
    std::unique_ptr<Test::XdgToplevel> shellSurface(Test::createXdgToplevelSurface(surface.get()));
    Window *window = Test::renderAndWaitForShown(surface.get(), QSize(1280, 1024), Qt::red);
    QVERIFY(window);
    QVERIFY(window->isActive());
    QCOMPARE(window->frameGeometry().size(), QSize(1280, 1024));

    // Show the keyboard
    QSignalSpy windowAddedSpy(workspace(), &Workspace::windowAdded);
    std::unique_ptr<KWayland::Client::TextInput> textInput(Test::waylandTextInputManager()->createTextInput(Test::waylandSeat()));
    textInput->enable(surface.get());
    QSignalSpy paneladded(kwinApp()->inputMethod(), &KWin::InputMethod::panelChanged);
    QVERIFY(paneladded.wait());
    textInput->showInputPanel();
    QVERIFY(windowAddedSpy.wait());
    QVERIFY(kwinApp()->inputMethod()->isActive());

    QSignalSpy activeSpy(kwinApp()->inputMethod(), &InputMethod::activeChanged);

    // Hide keyboard like keyboardToggle button on navigation panel
    kwinApp()->inputMethod()->setActive(false);
    activeSpy.wait(200);
    QVERIFY(!kwinApp()->inputMethod()->isActive());

    // Reactivate
    textInput->enable(surface.get());
    textInput->showInputPanel();
    activeSpy.wait(200);
    QVERIFY(kwinApp()->inputMethod()->isActive());

    // Destroy the test window
    shellSurface.reset();
    QVERIFY(Test::waitForWindowClosed(window));
}

void InputMethodTest::testSwitchFocusedSurfaces()
{
    touchNow();
    QVERIFY(!kwinApp()->inputMethod()->isActive());

    QSignalSpy windowAddedSpy(workspace(), &Workspace::windowAdded);
    QSignalSpy windowRemovedSpy(workspace(), &Workspace::windowRemoved);

    QSignalSpy activateSpy(kwinApp()->inputMethod(), &InputMethod::activeChanged);
    std::unique_ptr<KWayland::Client::TextInput> textInput(Test::waylandTextInputManager()->createTextInput(Test::waylandSeat()));

    QList<Window *> windows;
    std::vector<std::unique_ptr<KWayland::Client::Surface>> surfaces;
    std::vector<std::unique_ptr<Test::XdgToplevel>> toplevels;
    // We create 3 surfaces
    for (int i = 0; i < 3; ++i) {
        std::unique_ptr<KWayland::Client::Surface> surface = Test::createSurface();
        auto shellSurface = Test::createXdgToplevelSurface(surface.get());
        windows += Test::renderAndWaitForShown(surface.get(), QSize(1280, 1024), Qt::red);
        QCOMPARE(workspace()->activeWindow(), windows.constLast());
        surfaces.push_back(std::move(surface));
        toplevels.push_back(std::move(shellSurface));
    }
    QCOMPARE(windowAddedSpy.count(), 3);
    waylandServer()->seat()->setFocusedTextInputSurface(windows.constFirst()->surface());

    QVERIFY(!kwinApp()->inputMethod()->isActive());
    textInput->enable(surfaces.back().get());
    QVERIFY(!kwinApp()->inputMethod()->isActive());
    waylandServer()->seat()->setFocusedTextInputSurface(windows.first()->surface());
    QVERIFY(!kwinApp()->inputMethod()->isActive());
    activateSpy.clear();
    waylandServer()->seat()->setFocusedTextInputSurface(windows.last()->surface());
    QVERIFY(activateSpy.count() || activateSpy.wait());
    QVERIFY(kwinApp()->inputMethod()->isActive());

    activateSpy.clear();
    waylandServer()->seat()->setFocusedTextInputSurface(windows.first()->surface());
    QVERIFY(activateSpy.count() || activateSpy.wait());
    QVERIFY(!kwinApp()->inputMethod()->isActive());
}

void InputMethodTest::testV2V3SameClient()
{
    touchNow();
    QVERIFY(!kwinApp()->inputMethod()->isActive());

    QSignalSpy windowAddedSpy(workspace(), &Workspace::windowAdded);
    QSignalSpy windowRemovedSpy(workspace(), &Workspace::windowRemoved);

    QSignalSpy activateSpy(kwinApp()->inputMethod(), &InputMethod::activeChanged);
    std::unique_ptr<KWayland::Client::TextInput> textInput(Test::waylandTextInputManager()->createTextInput(Test::waylandSeat()));

    auto textInputV3 = std::make_unique<Test::TextInputV3>();
    textInputV3->init(Test::waylandTextInputManagerV3()->get_text_input(Test::kwinSeat()->object()));

    std::unique_ptr<KWayland::Client::Surface> surface = Test::createSurface();
    std::unique_ptr<Test::XdgToplevel> toplevel(Test::createXdgToplevelSurface(surface.get()));
    Window *window = Test::renderAndWaitForShown(surface.get(), QSize(1280, 1024), Qt::red);
    QCOMPARE(workspace()->activeWindow(), window);
    QCOMPARE(windowAddedSpy.count(), 1);
    waylandServer()->seat()->setFocusedTextInputSurface(window->surface());
    QVERIFY(!kwinApp()->inputMethod()->isActive());

    // Enable and disable v2
    textInput->enable(surface.get());
    QVERIFY(activateSpy.count() || activateSpy.wait());
    QVERIFY(kwinApp()->inputMethod()->isActive());

    activateSpy.clear();
    textInput->disable(surface.get());
    QVERIFY(activateSpy.count() || activateSpy.wait());
    QVERIFY(!kwinApp()->inputMethod()->isActive());

    // Enable and disable v3
    activateSpy.clear();
    textInputV3->enable();
    textInputV3->commit();
    QVERIFY(activateSpy.count() || activateSpy.wait());
    QVERIFY(kwinApp()->inputMethod()->isActive());

    activateSpy.clear();
    textInputV3->disable();
    textInputV3->commit();
    activateSpy.clear();
    QVERIFY(activateSpy.count() || activateSpy.wait());
    QVERIFY(!kwinApp()->inputMethod()->isActive());

    // Enable v2 and v3
    activateSpy.clear();
    textInputV3->enable();
    textInputV3->commit();
    textInput->enable(surface.get());
    QVERIFY(activateSpy.count() || activateSpy.wait());
    QVERIFY(kwinApp()->inputMethod()->isActive());

    // Disable v3, should still be active since v2 is active.
    activateSpy.clear();
    textInputV3->disable();
    textInputV3->commit();
    activateSpy.wait(200);
    QVERIFY(kwinApp()->inputMethod()->isActive());

    // Disable v2
    activateSpy.clear();
    textInput->disable(surface.get());
    QVERIFY(activateSpy.count() || activateSpy.wait());
    QVERIFY(!kwinApp()->inputMethod()->isActive());

    toplevel.reset();
    QVERIFY(Test::waitForWindowClosed(window));
}

void InputMethodTest::testV3Styling()
{
    // Create an xdg_toplevel surface and wait for the compositor to catch up.
    std::unique_ptr<KWayland::Client::Surface> surface(Test::createSurface());
    std::unique_ptr<Test::XdgToplevel> shellSurface(Test::createXdgToplevelSurface(surface.get()));
    Window *window = Test::renderAndWaitForShown(surface.get(), QSize(1280, 1024), Qt::red);
    QVERIFY(window);
    QVERIFY(window->isActive());
    QCOMPARE(window->frameGeometry().size(), QSize(1280, 1024));

    auto textInputV3 = std::make_unique<Test::TextInputV3>();
    textInputV3->init(Test::waylandTextInputManagerV3()->get_text_input(Test::kwinSeat()->object()));
    textInputV3->enable();

    QSignalSpy inputMethodActiveSpy(kwinApp()->inputMethod(), &InputMethod::activeChanged);
    QSignalSpy inputMethodActivateSpy(Test::inputMethod(), &Test::MockInputMethod::activate);
    // just enabling the text-input should not show it but rather on commit
    QVERIFY(!kwinApp()->inputMethod()->isActive());
    textInputV3->commit();
    QVERIFY(inputMethodActiveSpy.count() || inputMethodActiveSpy.wait());
    QVERIFY(kwinApp()->inputMethod()->isActive());
    QVERIFY(inputMethodActivateSpy.wait());
    auto context = Test::inputMethod()->context();
    QSignalSpy textInputPreeditSpy(textInputV3.get(), &Test::TextInputV3::preeditString);
    zwp_input_method_context_v1_preedit_cursor(context, 0);
    zwp_input_method_context_v1_preedit_styling(context, 0, 3, 7);
    zwp_input_method_context_v1_preedit_string(context, 0, "ABCD", "ABCD");
    QVERIFY(textInputPreeditSpy.wait());
    QCOMPARE(textInputPreeditSpy.last().at(0), QString("ABCD"));
    QCOMPARE(textInputPreeditSpy.last().at(1), 0);
    QCOMPARE(textInputPreeditSpy.last().at(2), 0);

    zwp_input_method_context_v1_preedit_cursor(context, 1);
    zwp_input_method_context_v1_preedit_styling(context, 0, 3, 7);
    zwp_input_method_context_v1_preedit_string(context, 0, "ABCDE", "ABCDE");
    QVERIFY(textInputPreeditSpy.wait());
    QCOMPARE(textInputPreeditSpy.last().at(0), QString("ABCDE"));
    QCOMPARE(textInputPreeditSpy.last().at(1), 1);
    QCOMPARE(textInputPreeditSpy.last().at(2), 1);

    zwp_input_method_context_v1_preedit_cursor(context, 2);
    // Use selection for [2, 2+2)
    zwp_input_method_context_v1_preedit_styling(context, 2, 2, 6);
    // Use high light for [3, 3+3)
    zwp_input_method_context_v1_preedit_styling(context, 3, 3, 4);
    zwp_input_method_context_v1_preedit_string(context, 0, "ABCDEF", "ABCDEF");
    QVERIFY(textInputPreeditSpy.wait());
    QCOMPARE(textInputPreeditSpy.last().at(0), QString("ABCDEF"));
    // Merged range should be [2, 6)
    QCOMPARE(textInputPreeditSpy.last().at(1), 2);
    QCOMPARE(textInputPreeditSpy.last().at(2), 6);

    zwp_input_method_context_v1_preedit_cursor(context, 2);
    // Use selection for [0, 0+2)
    zwp_input_method_context_v1_preedit_styling(context, 0, 2, 6);
    // Use high light for [3, 3+3)
    zwp_input_method_context_v1_preedit_styling(context, 3, 3, 4);
    zwp_input_method_context_v1_preedit_string(context, 0, "ABCDEF", "ABCDEF");
    QVERIFY(textInputPreeditSpy.wait());
    QCOMPARE(textInputPreeditSpy.last().at(0), QString("ABCDEF"));
    // Merged range should be none, because of the disjunction highlight.
    QCOMPARE(textInputPreeditSpy.last().at(1), 2);
    QCOMPARE(textInputPreeditSpy.last().at(2), 2);

    zwp_input_method_context_v1_preedit_cursor(context, 1);
    // Use selection for [0, 0+2)
    zwp_input_method_context_v1_preedit_styling(context, 0, 2, 6);
    // Use high light for [2, 2+3)
    zwp_input_method_context_v1_preedit_styling(context, 2, 3, 4);
    zwp_input_method_context_v1_preedit_string(context, 0, "ABCDEF", "ABCDEF");
    QVERIFY(textInputPreeditSpy.wait());
    QCOMPARE(textInputPreeditSpy.last().at(0), QString("ABCDEF"));
    // Merged range should be none, starting offset does not match.
    QCOMPARE(textInputPreeditSpy.last().at(1), 1);
    QCOMPARE(textInputPreeditSpy.last().at(2), 1);

    // Use different order of styling and cursor
    // Use high light for [3, 3+3)
    zwp_input_method_context_v1_preedit_styling(context, 3, 3, 4);
    zwp_input_method_context_v1_preedit_cursor(context, 1);
    // Use selection for [1, 1+2)
    zwp_input_method_context_v1_preedit_styling(context, 1, 2, 6);
    zwp_input_method_context_v1_preedit_string(context, 0, "ABCDEF", "ABCDEF");
    QVERIFY(textInputPreeditSpy.wait());
    QCOMPARE(textInputPreeditSpy.last().at(0), QString("ABCDEF"));
    // Merged range should be [1,6).
    QCOMPARE(textInputPreeditSpy.last().at(1), 1);
    QCOMPARE(textInputPreeditSpy.last().at(2), 6);

    shellSurface.reset();
    QVERIFY(Test::waitForWindowClosed(window));
    QVERIFY(!kwinApp()->inputMethod()->isActive());
}

void InputMethodTest::testDisableShowInputPanel()
{
    // Create an xdg_toplevel surface and wait for the compositor to catch up.
    std::unique_ptr<KWayland::Client::Surface> surface(Test::createSurface());
    std::unique_ptr<Test::XdgToplevel> shellSurface(Test::createXdgToplevelSurface(surface.get()));
    Window *window = Test::renderAndWaitForShown(surface.get(), QSize(1280, 1024), Qt::red);
    QVERIFY(window);
    QVERIFY(window->isActive());
    QCOMPARE(window->frameGeometry().size(), QSize(1280, 1024));

    std::unique_ptr<KWayland::Client::TextInput> textInputV2(Test::waylandTextInputManager()->createTextInput(Test::waylandSeat()));

    QSignalSpy inputMethodActiveSpy(kwinApp()->inputMethod(), &InputMethod::activeChanged);
    // just enabling the text-input should not show it but rather on commit
    QVERIFY(!kwinApp()->inputMethod()->isActive());
    textInputV2->enable(surface.get());
    QVERIFY(inputMethodActiveSpy.count() || inputMethodActiveSpy.wait());
    QVERIFY(kwinApp()->inputMethod()->isActive());

    // disable text input and ensure that it is not hiding input panel without commit
    inputMethodActiveSpy.clear();
    QVERIFY(kwinApp()->inputMethod()->isActive());
    textInputV2->disable(surface.get());
    QVERIFY(inputMethodActiveSpy.count() || inputMethodActiveSpy.wait());
    QVERIFY(!kwinApp()->inputMethod()->isActive());

    QSignalSpy requestShowInputPanelSpy(waylandServer()->seat()->textInputV2(), &TextInputV2Interface::requestShowInputPanel);
    textInputV2->showInputPanel();
    QVERIFY(requestShowInputPanelSpy.count() || requestShowInputPanelSpy.wait());
    QVERIFY(!kwinApp()->inputMethod()->isActive());

    shellSurface.reset();
    QVERIFY(Test::waitForWindowClosed(window));
}

void InputMethodTest::testModifierForwarding()
{
    QVERIFY(Test::waitForWaylandKeyboard());
    auto clientKeyboard = Test::kwinSeat()->getKeyboard();
    QVERIFY(clientKeyboard);
    QSignalSpy enteredSpy(clientKeyboard.get(), &Test::WlKeyboard::enter);

    // Create an xdg_toplevel surface and wait for the compositor to catch up.
    std::unique_ptr<KWayland::Client::Surface> surface(Test::createSurface());
    std::unique_ptr<Test::XdgToplevel> shellSurface(Test::createXdgToplevelSurface(surface.get()));
    Window *window = Test::renderAndWaitForShown(surface.get(), QSize(1280, 1024), Qt::red);
    QVERIFY(window);
    QVERIFY(window->isActive());
    QCOMPARE(window->frameGeometry().size(), QSize(1280, 1024));
    QVERIFY(enteredSpy.count() == 1 || enteredSpy.wait());

    auto textInputV3 = std::make_unique<Test::TextInputV3>();
    textInputV3->init(Test::waylandTextInputManagerV3()->get_text_input(Test::kwinSeat()->object()));
    textInputV3->enable();

    QSignalSpy inputMethodActiveSpy(kwinApp()->inputMethod(), &InputMethod::activeChanged);
    QSignalSpy inputMethodActivateSpy(Test::inputMethod(), &Test::MockInputMethod::activate);
    // just enabling the text-input should not show it but rather on commit
    QVERIFY(!kwinApp()->inputMethod()->isActive());
    textInputV3->commit();
    QVERIFY(inputMethodActiveSpy.count() || inputMethodActiveSpy.wait());
    QVERIFY(kwinApp()->inputMethod()->isActive());
    QVERIFY(inputMethodActivateSpy.wait());
    auto context = Test::inputMethod()->context();
    auto keyboardGrab = std::make_unique<Test::WlKeyboard>(zwp_input_method_context_v1_grab_keyboard(context));
    QSignalSpy keyboardGrabModifierSpy(keyboardGrab.get(), &Test::WlKeyboard::modifiers);
    // Wait for initial modifiers update
    QVERIFY(keyboardGrabModifierSpy.wait());

    quint32 timestamp = 1;
    quint32 serial = 1;

    connect(keyboardGrab.get(), &Test::WlKeyboard::key, keyboardGrab.get(), [context, &serial](quint32, quint32 time, quint32 key, Test::WlKeyboard::key_state state) {
        zwp_input_method_context_v1_key(context,
                                        serial++,
                                        time,
                                        key,
                                        state == Test::WlKeyboard::key_state_pressed ? WL_KEYBOARD_KEY_STATE_PRESSED : WL_KEYBOARD_KEY_STATE_RELEASED);
    });
    connect(keyboardGrab.get(), &Test::WlKeyboard::modifiers, keyboardGrab.get(), [context, &serial](quint32, quint32 depressed, quint32 latched, quint32 locked, quint32 group) {
        zwp_input_method_context_v1_modifiers(context, serial++, depressed, latched, locked, group);
    });

    QSignalSpy keySpy(clientKeyboard.get(), &Test::WlKeyboard::key);
    QSignalSpy modifierSpy(clientKeyboard.get(), &Test::WlKeyboard::modifiers);
    bool keyChanged = false;
    bool modifiersChanged = false;
    // We want to verify the order of two signals, so SignalSpy is not very useful here.
    auto keyChangedConnection = connect(clientKeyboard.get(), &Test::WlKeyboard::key, clientKeyboard.get(), [&keyChanged, &modifiersChanged]() {
        QVERIFY(!modifiersChanged);
        keyChanged = true;
    });
    auto modifiersChangedConnection = connect(clientKeyboard.get(), &Test::WlKeyboard::modifiers, clientKeyboard.get(), [&keyChanged, &modifiersChanged]() {
        QVERIFY(keyChanged);
        modifiersChanged = true;
    });
    Test::keyboardKeyPressed(KEY_LEFTCTRL, timestamp++);
    QVERIFY(keySpy.count() == 1 || keySpy.wait());
    QVERIFY(modifierSpy.count() == 1 || modifierSpy.wait());
    disconnect(keyChangedConnection);
    disconnect(modifiersChangedConnection);

    Test::keyboardKeyPressed(KEY_A, timestamp++);
    QVERIFY(keySpy.count() == 2 || keySpy.wait());
    QVERIFY(modifierSpy.count() == 1 || modifierSpy.wait());

    // verify the order of key and modifiers again. Key first, then modifiers.
    keyChanged = false;
    modifiersChanged = false;
    keyChangedConnection = connect(clientKeyboard.get(), &Test::WlKeyboard::key, clientKeyboard.get(), [&keyChanged, &modifiersChanged]() {
        QVERIFY(!modifiersChanged);
        keyChanged = true;
    });
    modifiersChangedConnection = connect(clientKeyboard.get(), &Test::WlKeyboard::modifiers, clientKeyboard.get(), [&keyChanged, &modifiersChanged]() {
        QVERIFY(keyChanged);
        modifiersChanged = true;
    });
    Test::keyboardKeyReleased(KEY_LEFTCTRL, timestamp++);
    QVERIFY(keySpy.count() == 3 || keySpy.wait());
    QVERIFY(modifierSpy.count() == 2 || modifierSpy.wait());
    disconnect(keyChangedConnection);
    disconnect(modifiersChangedConnection);

    shellSurface.reset();
    QVERIFY(Test::waitForWindowClosed(window));
    QVERIFY(!kwinApp()->inputMethod()->isActive());

    Test::keyboardKeyReleased(KEY_A, timestamp++);
}

void InputMethodTest::testModifierForwardingAsyncReplay()
{
    QVERIFY(Test::waitForWaylandKeyboard());
    auto clientKeyboard = Test::kwinSeat()->getKeyboard();
    QVERIFY(clientKeyboard);
    QSignalSpy enteredSpy(clientKeyboard.get(), &Test::WlKeyboard::enter);

    std::unique_ptr<KWayland::Client::Surface> surface(Test::createSurface());
    std::unique_ptr<Test::XdgToplevel> shellSurface(Test::createXdgToplevelSurface(surface.get()));
    Window *window = Test::renderAndWaitForShown(surface.get(), QSize(1280, 1024), Qt::red);
    QVERIFY(window);
    QVERIFY(window->isActive());
    QVERIFY(enteredSpy.count() == 1 || enteredSpy.wait());

    auto textInputV3 = std::make_unique<Test::TextInputV3>();
    textInputV3->init(Test::waylandTextInputManagerV3()->get_text_input(Test::kwinSeat()->object()));
    textInputV3->enable();

    QSignalSpy inputMethodActiveSpy(kwinApp()->inputMethod(), &InputMethod::activeChanged);
    QSignalSpy inputMethodActivateSpy(Test::inputMethod(), &Test::MockInputMethod::activate);
    textInputV3->commit();
    QVERIFY(inputMethodActiveSpy.count() || inputMethodActiveSpy.wait());
    QVERIFY(kwinApp()->inputMethod()->isActive());
    QVERIFY(inputMethodActivateSpy.wait());

    auto context = Test::inputMethod()->context();
    auto keyboardGrab = std::make_unique<Test::WlKeyboard>(zwp_input_method_context_v1_grab_keyboard(context));
    QSignalSpy keyboardGrabModifierSpy(keyboardGrab.get(), &Test::WlKeyboard::modifiers);
    QVERIFY(keyboardGrabModifierSpy.wait());
    keyboardGrabModifierSpy.clear();

    struct GrabEvent
    {
        bool isKey = false;
        quint32 key = 0;
        quint32 state = 0;
        quint32 time = 0;
        quint32 depressed = 0;
        quint32 latched = 0;
        quint32 locked = 0;
        quint32 group = 0;
    };
    QList<GrabEvent> grabEvents;
    connect(keyboardGrab.get(), &Test::WlKeyboard::key, keyboardGrab.get(), [&grabEvents](quint32, quint32 time, quint32 key, Test::WlKeyboard::key_state state) {
        grabEvents.append(GrabEvent{
            .isKey = true,
            .key = key,
            .state = state == Test::WlKeyboard::key_state_pressed ? WL_KEYBOARD_KEY_STATE_PRESSED : WL_KEYBOARD_KEY_STATE_RELEASED,
            .time = time,
        });
    });
    connect(keyboardGrab.get(), &Test::WlKeyboard::modifiers, keyboardGrab.get(), [&grabEvents](quint32, quint32 depressed, quint32 latched, quint32 locked, quint32 group) {
        grabEvents.append(GrabEvent{
            .isKey = false,
            .depressed = depressed,
            .latched = latched,
            .locked = locked,
            .group = group,
        });
    });

    QList<QString> clientEvents;
    connect(clientKeyboard.get(), &Test::WlKeyboard::key, clientKeyboard.get(), [&clientEvents](quint32, quint32, quint32 key, Test::WlKeyboard::key_state state) {
        clientEvents.append(QStringLiteral("key:%1:%2").arg(key).arg(state == Test::WlKeyboard::key_state_pressed ? QStringLiteral("down") : QStringLiteral("up")));
    });
    connect(clientKeyboard.get(), &Test::WlKeyboard::modifiers, clientKeyboard.get(), [&clientEvents](quint32, quint32 depressed, quint32 latched, quint32 locked, quint32 group) {
        clientEvents.append(QStringLiteral("mod:%1:%2:%3:%4").arg(depressed).arg(latched).arg(locked).arg(group));
    });

    quint32 timestamp = 1;
    quint32 serial = 1;
    auto *xkb = input()->keyboard()->xkb();

    // Press Shift, press A, release A, release Shift before the input method replays anything.
    Test::keyboardKeyPressed(KEY_LEFTSHIFT, timestamp++);
    Test::keyboardKeyPressed(KEY_A, timestamp++);
    Test::keyboardKeyReleased(KEY_A, timestamp++);
    Test::keyboardKeyReleased(KEY_LEFTSHIFT, timestamp++);

    QTRY_COMPARE(grabEvents.size(), 6);
    QCOMPARE(xkb->modifierState().depressed, 0u);
    QVERIFY(clientEvents.isEmpty());

    const quint32 shiftMask = grabEvents[1].depressed;
    QVERIFY(shiftMask != 0);

    // Replay the events asynchronously; KWin's internal Xkb state must remain untouched
    // and no feedback modifier event should be echoed back to keyboardGrab.
    QSignalSpy xkbModifierStateChangedSpy(xkb, &Xkb::modifierStateChanged);
    keyboardGrabModifierSpy.clear();

    // Replay Shift press + Shift modifier while physical Xkb depressed is already 0.
    zwp_input_method_context_v1_key(context, serial++, grabEvents[0].time, grabEvents[0].key, grabEvents[0].state);
    zwp_input_method_context_v1_modifiers(context, serial++, grabEvents[1].depressed, grabEvents[1].latched, grabEvents[1].locked, grabEvents[1].group);
    QTRY_COMPARE(clientEvents.size(), 2);
    QCOMPARE(clientEvents[0], QStringLiteral("key:%1:down").arg(KEY_LEFTSHIFT));
    QCOMPARE(clientEvents[1], QStringLiteral("mod:%1:0:0:0").arg(shiftMask));
    QCOMPARE(xkb->modifierState().depressed, 0u);
    QCOMPARE(xkbModifierStateChangedSpy.count(), 0);

    // Replay the remaining buffered events.
    for (int i = 2; i < grabEvents.size(); ++i) {
        const auto &ev = grabEvents[i];
        if (ev.isKey) {
            zwp_input_method_context_v1_key(context, serial++, ev.time, ev.key, ev.state);
        } else {
            zwp_input_method_context_v1_modifiers(context, serial++, ev.depressed, ev.latched, ev.locked, ev.group);
        }
    }

    QTRY_COMPARE(clientEvents.size(), 6);
    QCOMPARE(clientEvents[2], QStringLiteral("key:%1:down").arg(KEY_A));
    QCOMPARE(clientEvents[3], QStringLiteral("key:%1:up").arg(KEY_A));
    QCOMPARE(clientEvents[4], QStringLiteral("key:%1:up").arg(KEY_LEFTSHIFT));
    QCOMPARE(clientEvents[5], QStringLiteral("mod:0:0:0:0"));
    QCOMPARE(xkb->modifierState().depressed, 0u);
    QCOMPARE(xkbModifierStateChangedSpy.count(), 0);
    QCOMPARE(keyboardGrabModifierSpy.count(), 0);

    // Verify that synthetic modifiers sent by the IM do not mutate KWin's internal Xkb state,
    // and that deactivating the input method resyncs the client's modifiers back to the real Xkb state.
    clientEvents.clear();
    zwp_input_method_context_v1_modifiers(context, serial++, shiftMask, 0, 0, 0);
    QTRY_COMPARE(clientEvents.size(), 1);
    QCOMPARE(clientEvents[0], QStringLiteral("mod:%1:0:0:0").arg(shiftMask));
    QCOMPARE(xkb->modifierState().depressed, 0u);

    inputMethodActiveSpy.clear();
    textInputV3->disable();
    textInputV3->commit();
    QVERIFY(inputMethodActiveSpy.count() || inputMethodActiveSpy.wait());
    QVERIFY(!kwinApp()->inputMethod()->isActive());
    keyboardGrab.reset();
    QTRY_COMPARE(clientEvents.size(), 2);
    QCOMPARE(clientEvents[1], QStringLiteral("mod:0:0:0:0"));

    // Verify that if a physical modifier is held while a grab consumes it and then the grab
    // is explicitly released, KWin resyncs the client's modifiers to the real Xkb state.
    inputMethodActiveSpy.clear();
    inputMethodActivateSpy.clear();
    textInputV3->enable();
    textInputV3->commit();
    QVERIFY(inputMethodActiveSpy.count() || inputMethodActiveSpy.wait());
    QVERIFY(kwinApp()->inputMethod()->isActive());
    QVERIFY(inputMethodActivateSpy.count() || inputMethodActivateSpy.wait());

    context = Test::inputMethod()->context();
    wl_keyboard *rawGrab = zwp_input_method_context_v1_grab_keyboard(context);
    QTRY_VERIFY(kwinApp()->inputMethod()->keyboardGrab());

    clientEvents.clear();
    Test::keyboardKeyPressed(KEY_LEFTCTRL, timestamp++);
    const quint32 ctrlMask = xkb->modifierState().depressed;
    QVERIFY(ctrlMask != 0);
    // Ensure no modifier leaked directly to the client while the grab is active.
    QTest::qWait(50);
    QVERIFY(clientEvents.isEmpty());

    // Release the grab while Ctrl is still physically held.
    wl_keyboard_release(rawGrab);
    QTRY_COMPARE(clientEvents.size(), 1);
    QCOMPARE(clientEvents[0], QStringLiteral("mod:%1:0:0:0").arg(ctrlMask));

    // Releasing Ctrl now forwards directly to the client.
    Test::keyboardKeyReleased(KEY_LEFTCTRL, timestamp++);
    QTRY_COMPARE(clientEvents.size(), 2);
    QCOMPARE(clientEvents[1], QStringLiteral("mod:0:0:0:0"));

    shellSurface.reset();
    QVERIFY(Test::waitForWindowClosed(window));
    QVERIFY(!kwinApp()->inputMethod()->isActive());
}

void InputMethodTest::testFakeEventFallback()
{
    // Create an xdg_toplevel surface and wait for the compositor to catch up.
    std::unique_ptr<KWayland::Client::Surface> surface = Test::createSurface();
    std::unique_ptr<Test::XdgToplevel> shellSurface(Test::createXdgToplevelSurface(surface.get()));
    Window *window = Test::renderAndWaitForShown(surface.get(), QSize(1280, 1024), Qt::red);
    QVERIFY(window);
    QVERIFY(window->isActive());
    QCOMPARE(window->frameGeometry().size(), QSize(1280, 1024));

    // Since we don't have a way to communicate with the client, manually activate
    // the input method.
    QSignalSpy inputMethodActiveSpy(Test::inputMethod(), &Test::MockInputMethod::activate);
    kwinApp()->inputMethod()->setActive(true);
    QVERIFY(inputMethodActiveSpy.count() || inputMethodActiveSpy.wait());

    auto keyboard = std::make_unique<Test::SimpleKeyboard>();
    auto context = Test::inputMethod()->context();
    QVERIFY(context);

    zwp_input_method_context_v1_commit_string(context, 0, "aB äÄ 안 😊");

    QTRY_COMPARE(keyboard->receviedText(), QString("aB äÄ 안 😊"));

    shellSurface.reset();
    QVERIFY(Test::waitForWindowClosed(window));
    kwinApp()->inputMethod()->setActive(false);
    QVERIFY(!kwinApp()->inputMethod()->isActive());
}

void InputMethodTest::testOverlayPositioning_data()
{
    QTest::addColumn<Rect>("cursorRectangle");
    QTest::addColumn<RectF>("result");

    QTest::newRow("regular") << Rect(10, 20, 30, 40) << RectF(60, 160, 200, 50);
    QTest::newRow("offscreen-left") << Rect(-200, 40, 30, 40) << RectF(0, 180, 200, 50);
    QTest::newRow("offscreen-right") << Rect(1200, 40, 30, 40) << RectF(1080, 180, 200, 50);
    QTest::newRow("offscreen-top") << Rect(1200, -400, 30, 40) << RectF(1080, 0, 200, 50);
    // Check it is flipped near the bottom of screen (anchor point 844 + 100 + 40 = 1024 - 40)
    QTest::newRow("offscreen-bottom-flip") << Rect(1200, 844, 30, 40) << RectF(1080, 894, 200, 50);
    // Top is (screen height 1024 - window height 50) = 984
    QTest::newRow("offscreen-bottom-slide") << Rect(1200, 1200, 30, 40) << RectF(1080, 974, 200, 50);
}

void InputMethodTest::testOverlayPositioning()
{
    QFETCH(Rect, cursorRectangle);
    QFETCH(RectF, result);
    Test::inputMethod()->setMode(Test::MockInputMethod::Mode::Overlay);
    QVERIFY(!kwinApp()->inputMethod()->isActive());

    touchNow();
    QSignalSpy windowAddedSpy(workspace(), &Workspace::windowAdded);
    QSignalSpy windowRemovedSpy(workspace(), &Workspace::windowRemoved);

    QSignalSpy activateSpy(kwinApp()->inputMethod(), &InputMethod::activeChanged);
    std::unique_ptr<KWayland::Client::TextInput> textInput(Test::waylandTextInputManager()->createTextInput(Test::waylandSeat()));

    // Create an xdg_toplevel surface and wait for the compositor to catch up.
    std::unique_ptr<KWayland::Client::Surface> surface(Test::createSurface());
    std::unique_ptr<Test::XdgToplevel> shellSurface(Test::createXdgToplevelSurface(surface.get()));
    // Make the window smaller than the screen and move it.
    Window *window = Test::renderAndWaitForShown(surface.get(), QSize(1080, 824), Qt::red);
    window->move(QPointF(50, 100));
    waylandServer()->seat()->setFocusedTextInputSurface(window->surface());

    textInput->setCursorRectangle(cursorRectangle);
    textInput->enable(surface.get());
    // Overlay is shown upon activate
    QVERIFY(windowAddedSpy.wait());

    QCOMPARE(workspace()->activeWindow(), window);

    QCOMPARE(windowAddedSpy.count(), 2);
    QVERIFY(activateSpy.count() || activateSpy.wait());
    QVERIFY(kwinApp()->inputMethod()->isActive());

    auto keyboardWindow = kwinApp()->inputMethod()->panel();
    QVERIFY(keyboardWindow);
    // Check the overlay window is placed with cursor rectangle + window position.
    QCOMPARE(keyboardWindow->frameGeometry(), result);

    // Destroy the test window.
    shellSurface.reset();
    QVERIFY(Test::waitForWindowClosed(window));

    Test::inputMethod()->setMode(Test::MockInputMethod::Mode::TopLevel);
}

void InputMethodTest::testV3AutoCommit()
{
    Test::inputMethod()->setMode(Test::MockInputMethod::Mode::Overlay);

    // Create an xdg_toplevel surface and wait for the compositor to catch up.
    std::unique_ptr<KWayland::Client::Surface> surface(Test::createSurface());
    std::unique_ptr<Test::XdgToplevel> shellSurface(Test::createXdgToplevelSurface(surface.get()));
    Window *window = Test::renderAndWaitForShown(surface.get(), QSize(1280, 1024), Qt::red);
    QVERIFY(window);
    QVERIFY(window->isActive());

    auto textInputV3 = std::make_unique<Test::TextInputV3>();
    textInputV3->init(Test::waylandTextInputManagerV3()->get_text_input(Test::kwinSeat()->object()));
    textInputV3->enable();

    QSignalSpy textInputPreeditSpy(textInputV3.get(), &Test::TextInputV3::preeditString);
    QSignalSpy textInputCommitTextSpy(textInputV3.get(), &Test::TextInputV3::commitString);

    QSignalSpy inputMethodActiveSpy(kwinApp()->inputMethod(), &InputMethod::activeChanged);
    QSignalSpy inputMethodActivateSpy(Test::inputMethod(), &Test::MockInputMethod::activate);
    // just enabling the text-input should not show it but rather on commit
    QVERIFY(!kwinApp()->inputMethod()->isActive());
    textInputV3->commit();
    QVERIFY(inputMethodActiveSpy.count() || inputMethodActiveSpy.wait());
    QVERIFY(kwinApp()->inputMethod()->isActive());
    QVERIFY(inputMethodActivateSpy.wait());
    auto context = Test::inputMethod()->context();

    zwp_input_method_context_v1_preedit_string(context, 1, "preedit1", "commit1");
    QVERIFY(textInputPreeditSpy.wait());
    QVERIFY(textInputCommitTextSpy.count() == 0);

    // ******************
    // Non-grabbing key press
    int timestamp = 0;
    Test::keyboardKeyPressed(KEY_A, timestamp++);
    Test::keyboardKeyReleased(KEY_A, timestamp++);
    QVERIFY(textInputCommitTextSpy.wait());
    QCOMPARE(textInputCommitTextSpy.last()[0].toString(), "commit1");
    QCOMPARE(textInputPreeditSpy.last()[0].toString(), QString());

    // **************
    // Mouse clicks
    QSignalSpy windowAddedSpy(workspace(), &Workspace::windowAdded);
    textInputV3->disable();
    textInputV3->enable();
    const QList<Window *> windows = workspace()->windows();
    auto it = std::find_if(windows.begin(), windows.end(), [](Window *w) {
        return w->isInputMethod();
    });
    QVERIFY(it != windows.end());
    auto textInputWindow = *it;

    textInputV3->commit();
    zwp_input_method_context_v1_preedit_string(context, 1, "preedit2", "commit2");
    QVERIFY(textInputPreeditSpy.wait());
    QCOMPARE(textInputPreeditSpy.last()[0].toString(), QString("preedit2"));

    // mouse clicks on a VK does not submit
    Test::pointerMotion(textInputWindow->frameGeometry().center(), timestamp++);
    Test::pointerButtonPressed(1, timestamp++);
    Test::pointerButtonReleased(1, timestamp++);
    QVERIFY(!textInputCommitTextSpy.wait(20));

    // mouse clicks on our main window submits the string
    Test::pointerMotion(window->frameGeometry().center(), timestamp++);
    Test::pointerButtonPressed(1, timestamp++);
    Test::pointerButtonReleased(1, timestamp++);

    QVERIFY(textInputCommitTextSpy.wait());
    QCOMPARE(textInputCommitTextSpy.last()[0].toString(), "commit2");
    QCOMPARE(textInputPreeditSpy.last()[0].toString(), QString());

    // *****************
    // Change focus
    textInputV3->commit();
    zwp_input_method_context_v1_preedit_string(context, 1, "preedit3", "commit3");
    QVERIFY(textInputPreeditSpy.wait());
    QCOMPARE(textInputPreeditSpy.last()[0].toString(), QString("preedit3"));

    std::unique_ptr<KWayland::Client::Surface> surface2(Test::createSurface());
    std::unique_ptr<Test::XdgToplevel> shellSurface2(Test::createXdgToplevelSurface(surface2.get()));
    Window *window2 = Test::renderAndWaitForShown(surface2.get(), QSize(1280, 1024), Qt::blue);
    QVERIFY(window2->isActive());

    // these variables refer to the old window
    QVERIFY(textInputCommitTextSpy.wait());
    QCOMPARE(textInputCommitTextSpy.last()[0].toString(), "commit3");
    QCOMPARE(textInputPreeditSpy.last()[0].toString(), QString());

    shellSurface.reset();
    QVERIFY(Test::waitForWindowClosed(window));
    shellSurface2.reset();
    QVERIFY(Test::waitForWindowClosed(window2));
}

void InputMethodTest::testSendRepeatInfo()
{
    // Create a client that's using old seat version prior 10.
    auto legacyClient = Test::Connection::setup(Test::AdditionalWaylandInterface::TextInputManagerV3);
    auto *registry = legacyClient->registry;

    auto seatInterface = registry->interface(KWayland::Client::Registry::Interface::Seat);
    QVERIFY(seatInterface.version >= 5);

    // Use an old version supported by kwayland right now.
    legacyClient->seat = registry->createSeat(seatInterface.name, 5);
    QVERIFY(Test::waitForWaylandKeyboard(legacyClient->seat));
    auto legacyKeyboard = std::make_unique<Test::WlKeyboard>(wl_seat_get_keyboard(*legacyClient->seat));
    auto *wlKeyboard = legacyKeyboard->object();
    QVERIFY(wl_proxy_get_version(reinterpret_cast<wl_proxy *>(wlKeyboard)) == 5);

    QSignalSpy keyrepeatSpy(legacyKeyboard.get(), &Test::WlKeyboard::repeatInfo);
    // Wait for initial modifiers update
    QVERIFY(keyrepeatSpy.wait());
    QVERIFY(legacyKeyboard->isKeyRepeatEnabled());
    auto surface = Test::createSurface(legacyClient->compositor);
    auto shellSurface = Test::createXdgToplevelSurface(legacyClient->xdgShell, surface.get());
    Test::renderAndWaitForShown(legacyClient->shm, surface.get(), QSize(100, 100), Qt::cyan);
    QSignalSpy firstEnteredSpy(legacyKeyboard.get(), &Test::WlKeyboard::enter);
    QVERIFY(firstEnteredSpy.wait());

    auto textInputV3 = std::make_unique<Test::TextInputV3>();
    textInputV3->init(legacyClient->textInputManagerV3->get_text_input(*legacyClient->seat));
    textInputV3->enable();

    QSignalSpy inputMethodActiveSpy(kwinApp()->inputMethod(), &InputMethod::activeChanged);
    QSignalSpy inputMethodActivateSpy(Test::inputMethod(), &Test::MockInputMethod::activate);
    // just enabling the text-input should not show it but rather on commit
    QVERIFY(!kwinApp()->inputMethod()->isActive());
    textInputV3->commit();
    QVERIFY(inputMethodActiveSpy.count() || inputMethodActiveSpy.wait());
    QVERIFY(kwinApp()->inputMethod()->isActive());
    QVERIFY(inputMethodActivateSpy.wait());
    auto *context = Test::inputMethod()->context();
    auto keyboardGrab = std::make_unique<Test::WlKeyboard>(zwp_input_method_context_v1_grab_keyboard(context));

    QSignalSpy keygrabRepeatSpy(keyboardGrab.get(), &Test::WlKeyboard::repeatInfo);
    // Wait for initial modifiers update
    QVERIFY(keygrabRepeatSpy.wait());
    QVERIFY(keyboardGrab->isKeyRepeatEnabled());
}

void InputMethodTest::testSendRepeatInfoV10()
{
    // Create a client that's using latest seat version supported by kwin.
    auto client = Test::Connection::setup(Test::AdditionalWaylandInterface::TextInputManagerV3);
    auto *registry = client->registry;

    auto seatInterface = registry->interface(KWayland::Client::Registry::Interface::Seat);
    QVERIFY(seatInterface.version >= 10);

    // KWayland::Client's interface version is too low to do this test, have to use native API.
    auto *wlSeat = reinterpret_cast<wl_seat *>(wl_registry_bind(registry->registry(), seatInterface.name, &wl_seat_interface, seatInterface.version));
    client->seat = new KWayland::Client::Seat;
    client->seat->setup(wlSeat);
    QVERIFY(Test::waitForWaylandKeyboard(client->seat));
    auto keyboard = std::make_unique<Test::WlKeyboard>(wl_seat_get_keyboard(wlSeat));
    auto *wlKeyboard = keyboard->object();
    QVERIFY(wl_proxy_get_version(reinterpret_cast<wl_proxy *>(wlKeyboard)) == seatInterface.version);
    QSignalSpy keyrepeatSpy(keyboard.get(), &Test::WlKeyboard::repeatInfo);
    // Wait for initial modifiers update
    QVERIFY(keyrepeatSpy.wait());
    QVERIFY(!keyboard->isKeyRepeatEnabled());
    auto surface = Test::createSurface(client->compositor);
    auto shellSurface = Test::createXdgToplevelSurface(client->xdgShell, surface.get());
    Test::renderAndWaitForShown(client->shm, surface.get(), QSize(100, 100), Qt::cyan);
    QSignalSpy firstEnteredSpy(keyboard.get(), &Test::WlKeyboard::enter);
    QVERIFY(firstEnteredSpy.wait());

    auto textInputV3 = std::make_unique<Test::TextInputV3>();
    textInputV3->init(client->textInputManagerV3->get_text_input(*client->seat));
    textInputV3->enable();

    QSignalSpy inputMethodActiveSpy(kwinApp()->inputMethod(), &InputMethod::activeChanged);
    QSignalSpy inputMethodActivateSpy(Test::inputMethod(), &Test::MockInputMethod::activate);
    // just enabling the text-input should not show it but rather on commit
    QVERIFY(!kwinApp()->inputMethod()->isActive());
    textInputV3->commit();
    QVERIFY(inputMethodActiveSpy.count() || inputMethodActiveSpy.wait());
    QVERIFY(kwinApp()->inputMethod()->isActive());
    QVERIFY(inputMethodActivateSpy.wait());
    auto *context = Test::inputMethod()->context();
    auto keyboardGrab = std::make_unique<Test::WlKeyboard>(zwp_input_method_context_v1_grab_keyboard(context));

    QSignalSpy keygrabRepeatSpy(keyboardGrab.get(), &Test::WlKeyboard::repeatInfo);
    // Wait for initial modifiers update
    QVERIFY(keygrabRepeatSpy.wait());

    QVERIFY(!keyboardGrab->isKeyRepeatEnabled());
}

class IMQueryObject : public QObject
{
    Q_OBJECT

public:
    explicit IMQueryObject(bool enabled, QObject *parent = nullptr)
        : QObject(parent)
        , m_enabled(enabled)
    {
    }

protected:
    bool event(QEvent *event) override
    {
        if (event->type() == QEvent::InputMethodQuery) {
            auto *query = static_cast<QInputMethodQueryEvent *>(event);
            if (query->queries() & Qt::ImEnabled) {
                query->setValue(Qt::ImEnabled, m_enabled);
            }
            return true;
        }
        return QObject::event(event);
    }

private:
    bool m_enabled;
};

class WindowWithFocusObject : public QRasterWindow
{
    Q_OBJECT

public:
    explicit WindowWithFocusObject(bool inputMethodEnabled)
        : QRasterWindow(nullptr)
        , m_focusObject(new IMQueryObject(inputMethodEnabled, this))
    {
    }

    QObject *focusObject() const override
    {
        return m_focusObject;
    }

private:
    IMQueryObject *m_focusObject;
};

// Verify that a window without input method support does not cause the input method to activate
void InputMethodTest::testWindowNoIMActivation()
{
    QVERIFY(!kwinApp()->inputMethod()->isActive());

    // Window without IM
    QRasterWindow win;
    win.setGeometry(0, 0, 200, 200);
    win.show();
    win.requestActivate();

    QVERIFY(!kwinApp()->inputMethod()->isActive());

    // Window with a focus object that explicitly rejects IM should still not activate it
    WindowWithFocusObject winWithoutIM(false);
    winWithoutIM.setGeometry(0, 0, 200, 200);
    winWithoutIM.show();
    winWithoutIM.requestActivate();

    QVERIFY(!kwinApp()->inputMethod()->isActive());

    // Window with focused IM
    WindowWithFocusObject winWithIM(true);
    winWithIM.setGeometry(0, 0, 200, 200);
    winWithIM.show();
    winWithIM.requestActivate();

    QVERIFY(kwinApp()->inputMethod()->isActive());

    // Switching back to the plain window should deactivate the IM again
    win.requestActivate();

    QVERIFY(!kwinApp()->inputMethod()->isActive());
}

/**
 * Verify that forceActivate() shows the on-screen keyboard.
 *
 * forceActivate() should show the OSK whether the current window supports input method or
 * not, since if it doesn't the OSK emulates hardware keyboard input.
 */
void InputMethodTest::testForceActivate()
{
    QVERIFY(!kwinApp()->inputMethod()->isActive());

    // First, set up a Wayland surface with text input to create the IM panel.
    // The panel must exist before we can test forceActivate() on a non-IM window.
    std::unique_ptr<KWayland::Client::Surface> surface(Test::createSurface());
    std::unique_ptr<Test::XdgToplevel> shellSurface(Test::createXdgToplevelSurface(surface.get()));
    Window *window = Test::renderAndWaitForShown(surface.get(), QSize(1280, 1024), Qt::red);
    QVERIFY(window);
    QVERIFY(window->isActive());

    std::unique_ptr<KWayland::Client::TextInput> textInput(Test::waylandTextInputManager()->createTextInput(Test::waylandSeat()));
    textInput->enable(surface.get());
    QSignalSpy paneladded(kwinApp()->inputMethod(), &KWin::InputMethod::panelChanged);
    QVERIFY(paneladded.wait());
    QVERIFY(kwinApp()->inputMethod()->isActive());

    // Deactivate the input method; this makes the input method destroy its panel surface.
    kwinApp()->inputMethod()->setActive(false);
    QVERIFY(!kwinApp()->inputMethod()->isActive());
    QTRY_VERIFY(!kwinApp()->inputMethod()->panel());

    // Window without IM
    QRasterWindow win;
    win.setGeometry(0, 0, 200, 200);
    win.show();
    win.requestActivate();

    // Simulate a mouse click, like when the user clicks outside of the input method panel.
    // This makes the input method not allowed to show itself based on the input device.
    int timestamp = 0;
    Test::pointerMotion(QPointF(workspace()->activeOutput()->geometry().center()), timestamp++);
    Test::pointerButtonPressed(BTN_LEFT, timestamp++);
    Test::pointerButtonReleased(BTN_LEFT, timestamp++);

    // Force activate the input method. This makes the input method create a new panel
    // surface, which must be shown despite the input method not being allowed to show
    // itself based on the input device.
    QSignalSpy visibleSpy(kwinApp()->inputMethod(), &InputMethod::visibleChanged);
    kwinApp()->inputMethod()->forceActivate();
    QVERIFY(kwinApp()->inputMethod()->isActive());

    // Verify the OSK is visible
    QVERIFY(visibleSpy.wait());
    QVERIFY(kwinApp()->inputMethod()->isVisible());

    // Switching to a window with IM should keep the IM active
    WindowWithFocusObject winWithIM(true);
    winWithIM.setGeometry(0, 0, 200, 200);
    winWithIM.show();
    winWithIM.requestActivate();

    QVERIFY(kwinApp()->inputMethod()->isActive());

    // Switching back to the plain window should still keep the IM active
    win.requestActivate();

    QVERIFY(kwinApp()->inputMethod()->isActive());

    // Force deactivate the input method
    kwinApp()->inputMethod()->setActive(false);

    QVERIFY(!kwinApp()->inputMethod()->isActive());

    // Destroy the test window.
    shellSurface.reset();
    QVERIFY(Test::waitForWindowClosed(window));
}

/**
 * Verify that clicking a text input field with the mouse does not show the
 * on-screen keyboard when the virtual keyboard mode is NonMouseInput.
 *
 * The panel may only show itself when the last input device permits it (e.g.
 * touch), unless the panel was explicitly force activated.
 */
void InputMethodTest::testMouseClickDoesNotShowPanel()
{
    QVERIFY(!kwinApp()->inputMethod()->isActive());

    // Create an xdg_toplevel surface and wait for the compositor to catch up.
    std::unique_ptr<KWayland::Client::Surface> surface(Test::createSurface());
    std::unique_ptr<Test::XdgToplevel> shellSurface(Test::createXdgToplevelSurface(surface.get()));
    Window *window = Test::renderAndWaitForShown(surface.get(), QSize(1280, 1024), Qt::red);
    QVERIFY(window);
    QVERIFY(window->isActive());

    // Simulate a mouse click on the text input field. In NonMouseInput mode (the default)
    // this must not show the on-screen keyboard.
    int timestamp = 0;
    Test::pointerMotion(QPointF(workspace()->activeOutput()->geometry().center()), timestamp++);
    Test::pointerButtonPressed(BTN_LEFT, timestamp++);
    Test::pointerButtonReleased(BTN_LEFT, timestamp++);

    std::unique_ptr<KWayland::Client::TextInput> textInput(Test::waylandTextInputManager()->createTextInput(Test::waylandSeat()));
    textInput->enable(surface.get());
    textInput->showInputPanel();

    QSignalSpy paneladded(kwinApp()->inputMethod(), &KWin::InputMethod::panelChanged);
    QVERIFY(paneladded.wait());
    QVERIFY(kwinApp()->inputMethod()->isActive());

    // The input method is active and its panel was created, but since the last
    // input device was a mouse, the on-screen keyboard must not be shown.
    QTRY_VERIFY(!kwinApp()->inputMethod()->isVisible());

    // With a touch event as the last input, the same panel is shown.
    touchNow();
    textInput->showInputPanel();
    QTRY_VERIFY(kwinApp()->inputMethod()->isVisible());

    // Hide the keyboard again.
    textInput->hideInputPanel();
    QTRY_VERIFY(!kwinApp()->inputMethod()->isVisible());

    // Destroy the test window.
    shellSurface.reset();
    QVERIFY(Test::waitForWindowClosed(window));
}

WAYLANDTEST_MAIN(InputMethodTest)

#include "inputmethod_test.moc"
