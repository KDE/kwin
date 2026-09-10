/*
    SPDX-FileCopyrightText: 2016 Martin Gräßlin <mgraesslin@kde.org>
    SPDX-FileCopyrightText: 2021 Vlad Zahorodnii <vlad.zahorodnii@kde.org>

    SPDX-License-Identifier: GPL-2.0-or-later
*/

#pragma once

#include "effect/globals.h"
#include "kwin_export.h"

#include <QObject>

namespace KWin
{

enum class PointerButtonState {
    Released,
    Pressed,
};

enum class PointerAxis {
    Vertical,
    Horizontal,
};

enum class PointerAxisSource {
    Unknown,
    Wheel,
    Finger,
    Continuous,
    WheelTilt,
};

enum class KeyboardKeyState {
    Released,
    Pressed,
    Repeated,
};

enum class SwitchState {
    Off,
    On,
};

class KWIN_EXPORT InputDeviceTabletTool : public QObject
{
    Q_OBJECT

public:
    enum Type {
        Pen,
        Eraser,
        Brush,
        Pencil,
        Airbrush,
        Finger,
        Mouse,
        Lens,
        Totem,
    };

    enum Capability {
        Tilt,
        Pressure,
        Distance,
        Rotation,
        Slider,
        Wheel,
    };

    explicit InputDeviceTabletTool(QObject *parent = nullptr);

    virtual quint64 serialId() const = 0;
    virtual quint64 uniqueId() const = 0;

    virtual Type type() const = 0;
    virtual QList<Capability> capabilities() const = 0;

    uint64_t pressedButtons() const;
    void notifyButtonState(uint32_t button, bool pressed);

    void setDown(bool down);
    bool down() const;

    bool hasImplicitGrab() const;

private:
    uint64_t m_buttons = 0;
    bool m_down = false;
};

struct InputDeviceTabletPadModeGroup
{
    int modeCount = 0;
    QList<int> buttons;
    QList<int> rings;
    QList<int> strips;
    QList<int> dials;
};

/**
 * The InputDevice class represents an input device, e.g. a mouse, or a keyboard, etc.
 */
class KWIN_EXPORT InputDevice : public QObject
{
    Q_OBJECT

public:
    explicit InputDevice(QObject *parent = nullptr);

    virtual QString sysPath() const;
    virtual QString name() const = 0;
    virtual quint32 vendor() const;
    virtual quint32 product() const;
    virtual quint32 busType() const;

    virtual void *group() const;

    virtual bool isEnabled() const = 0;
    virtual void setEnabled(bool enabled) = 0;

    virtual LEDs leds() const;
    virtual void setLeds(LEDs leds);

    virtual bool isKeyboard() const = 0;
    virtual bool isPointer() const = 0;
    virtual bool isTouchpad() const = 0;
    virtual bool isTouch() const = 0;
    virtual bool isTabletTool() const = 0;
    virtual bool isTabletPad() const = 0;
    virtual bool isTabletModeSwitch() const = 0;
    virtual bool isLidSwitch() const = 0;

    virtual QString outputName() const;
    virtual void setOutputName(const QString &outputName);

    virtual int tabletPadButtonCount() const;
    virtual int tabletPadDialCount() const;
    virtual int tabletPadRingCount() const;
    virtual int tabletPadStripCount() const;

    virtual QList<InputDeviceTabletPadModeGroup> modeGroups() const;

    virtual bool tabletToolIsRelative() const;

Q_SIGNALS:
    void keyChanged(quint32 key, KWin::KeyboardKeyState, std::chrono::microseconds time, KWin::InputDevice *device);
    void keySymChanged(quint32 sym, KWin::KeyboardKeyState, std::chrono::microseconds time, KWin::InputDevice *device);
    void pointerButtonChanged(quint32 button, KWin::PointerButtonState state, std::chrono::microseconds time, KWin::InputDevice *device);
    void pointerMotionAbsolute(const QPointF &position, std::chrono::microseconds time, KWin::InputDevice *device);
    void pointerMotion(const QPointF &delta, const QPointF &deltaNonAccelerated, std::chrono::microseconds time, KWin::InputDevice *device);
    void pointerAxisChanged(KWin::PointerAxis axis, qreal delta, qint32 deltaV120, KWin::PointerAxisSource source, bool inverted, bool autoscroll, std::chrono::microseconds time, KWin::InputDevice *device);
    void pointerFrame(KWin::InputDevice *device);
    void touchFrame(KWin::InputDevice *device);
    void touchCanceled(KWin::InputDevice *device);
    void touchDown(qint32 id, const QPointF &absolutePos, std::chrono::microseconds time, KWin::InputDevice *device);
    void touchUp(qint32 id, std::chrono::microseconds time, KWin::InputDevice *device);
    void touchMotion(qint32 id, const QPointF &absolutePos, std::chrono::microseconds time, KWin::InputDevice *device);
    void swipeGestureBegin(int fingerCount, std::chrono::microseconds time, KWin::InputDevice *device);
    void swipeGestureUpdate(const QPointF &delta, std::chrono::microseconds time, KWin::InputDevice *device);
    void swipeGestureEnd(std::chrono::microseconds time, KWin::InputDevice *device);
    void swipeGestureCancelled(std::chrono::microseconds time, KWin::InputDevice *device);
    void pinchGestureBegin(int fingerCount, std::chrono::microseconds time, KWin::InputDevice *device);
    void pinchGestureUpdate(qreal scale, qreal angleDelta, const QPointF &delta, std::chrono::microseconds time, KWin::InputDevice *device);
    void pinchGestureEnd(std::chrono::microseconds time, KWin::InputDevice *device);
    void pinchGestureCancelled(std::chrono::microseconds time, KWin::InputDevice *device);
    void holdGestureBegin(int fingerCount, std::chrono::microseconds time, KWin::InputDevice *device);
    void holdGestureEnd(std::chrono::microseconds time, KWin::InputDevice *device);
    void holdGestureCancelled(std::chrono::microseconds time, KWin::InputDevice *device);
    void switchToggle(KWin::SwitchState state, std::chrono::microseconds time, KWin::InputDevice *device);
    void tabletToolAxisEvent(const QPointF &pos, qreal pressure, qreal xTilt, qreal yTilt, qreal rotation, qreal distance, bool tipDown, qreal sliderPosition, KWin::InputDeviceTabletTool *tool, std::chrono::microseconds time, KWin::InputDevice *device);
    void tabletToolAxisEventRelative(const QPointF &delta,
                                     qreal pressure, qreal xTilt, qreal yTilt, qreal rotation, qreal distance, bool tipDown, qreal sliderPosition, KWin::InputDeviceTabletTool *tool, std::chrono::microseconds time, KWin::InputDevice *device);
    void tabletToolProximityEvent(const QPointF &pos, qreal xTilt, qreal yTilt, qreal rotation, qreal distance, bool tipNear, qreal sliderPosition, KWin::InputDeviceTabletTool *tool, std::chrono::microseconds time, KWin::InputDevice *device);
    void tabletToolTipEvent(const QPointF &pos, qreal pressure, qreal xTilt, qreal yTilt, qreal rotation, qreal distance, bool tipDown, qreal sliderPosition, KWin::InputDeviceTabletTool *tool, std::chrono::microseconds time, KWin::InputDevice *device);
    void tabletToolButtonEvent(uint button, bool isPressed, KWin::InputDeviceTabletTool *tool, std::chrono::microseconds time, KWin::InputDevice *device);
    void tabletPadButtonEvent(uint button, bool isPressed, quint32 group, quint32 mode, bool isModeSwitch, std::chrono::microseconds time, KWin::InputDevice *device);
    void tabletPadStripEvent(int number, qreal position, bool isFinger, quint32 group, quint32 mode, std::chrono::microseconds time, KWin::InputDevice *device);
    void tabletPadRingEvent(int number, qreal position, bool isFinger, quint32 group, quint32 mode, std::chrono::microseconds time, KWin::InputDevice *device);
    void tabletPadDialEvent(int number, double delta, quint32 group, std::chrono::microseconds time, KWin::InputDevice *device);
};

} // namespace KWin
