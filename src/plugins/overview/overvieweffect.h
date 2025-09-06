/*
    SPDX-FileCopyrightText: 2021 Vlad Zahorodnii <vlad.zahorodnii@kde.org>

    SPDX-License-Identifier: GPL-2.0-or-later
*/

#pragma once

#include "effect/effecttogglablestate.h"
#include "effect/quickeffect.h"
#include <KRunner/RunnerManager>

namespace KWin
{

class ConfigurableGesture;
class VirtualDesktop;
class ConfigurableGesture;

class OverviewEffect : public QuickSceneEffect
{
    Q_OBJECT
    Q_PROPERTY(int animationDuration READ animationDuration NOTIFY animationDurationChanged)
    Q_PROPERTY(bool ignoreMinimized READ ignoreMinimized NOTIFY ignoreMinimizedChanged)
    Q_PROPERTY(bool filterWindows READ filterWindows NOTIFY filterWindowsChanged)
    Q_PROPERTY(bool organizedGrid READ organizedGrid NOTIFY organizedGridChanged)
    Q_PROPERTY(int gestureThreshold READ gestureThreshold CONSTANT)
    Q_PROPERTY(qreal overviewPartialActivationFactor READ overviewPartialActivationFactor NOTIFY overviewPartialActivationFactorChanged)
    // More efficient from a property binding pov rather than checking if partialActivationFactor is strictly between 0 and 1
    Q_PROPERTY(bool overviewGestureInProgress READ overviewGestureInProgress NOTIFY overviewGestureInProgressChanged)
    Q_PROPERTY(KWin::EffectTogglableState::Status overviewStatus READ overviewStatus NOTIFY overviewStatusChanged)
    Q_PROPERTY(qreal transitionPartialActivationFactor READ transitionPartialActivationFactor NOTIFY transitionPartialActivationFactorChanged)
    Q_PROPERTY(bool transitionGestureInProgress READ transitionGestureInProgress NOTIFY transitionGestureInProgressChanged)
    Q_PROPERTY(qreal gridPartialActivationFactor READ gridPartialActivationFactor NOTIFY gridPartialActivationFactorChanged)
    Q_PROPERTY(bool gridGestureInProgress READ gridGestureInProgress NOTIFY gridGestureInProgressChanged)
    Q_PROPERTY(KWin::EffectTogglableState::Status gridStatus READ gridStatus NOTIFY gridStatusChanged)
    Q_PROPERTY(QString searchText MEMBER m_searchText WRITE setSearchText NOTIFY searchTextChanged)

public:
    OverviewEffect();
    ~OverviewEffect() override;

    bool ignoreMinimized() const;
    bool organizedGrid() const;
    qreal gestureThreshold() const;

    bool filterWindows() const;
    void setFilterWindows(bool filterWindows);

    int animationDuration() const;
    void setAnimationDuration(int duration);

    qreal overviewPartialActivationFactor() const;
    bool overviewGestureInProgress() const;
    EffectTogglableState::Status overviewStatus() const;
    qreal transitionPartialActivationFactor() const;
    bool transitionGestureInProgress() const;
    qreal gridPartialActivationFactor() const;
    bool gridGestureInProgress() const;
    EffectTogglableState::Status gridStatus() const;
    QPointF desktopOffset() const;
    Q_INVOKABLE QPointF desktopOffsetForScreen(KWin::LogicalOutput *screen) const;

    int requestedEffectChainPosition() const override;
    bool borderActivated(ElectricBorder border) override;
    void reconfigure(ReconfigureFlags flags) override;

    void setSearchText(const QString &text);

Q_SIGNALS:
    void animationDurationChanged();
    void overviewPartialActivationFactorChanged();
    void overviewGestureInProgressChanged();
    void overviewStatusChanged();
    void transitionPartialActivationFactorChanged();
    void transitionGestureInProgressChanged();
    void gridPartialActivationFactorChanged();
    void gridGestureInProgressChanged();
    void gridStatusChanged();
    void ignoreMinimizedChanged();
    void filterWindowsChanged();
    void organizedGridChanged();
    void desktopOffsetChanged(KWin::LogicalOutput *screen);
    void searchTextChanged();

public Q_SLOTS:
    void activate();
    void deactivate();

private:
    void deactivateNow();
    void cycle();
    void reverseCycle();

    EffectTogglableState *const m_overviewState;
    EffectTogglableState *const m_transitionState;
    EffectTogglableState *const m_gridState;
    EffectTogglableTouchBorder *const m_border;
    EffectTogglableTouchBorder *const m_gridBorder;

    std::unique_ptr<ConfigurableGesture> m_forwardGesture;
    std::unique_ptr<ConfigurableGesture> m_backwardGesture;

    QTimer *m_shutdownTimer;
    QList<ElectricBorder> m_borderActivate;
    QList<ElectricBorder> m_gridBorderActivate;
    QHash<LogicalOutput *, QPointF> m_screenDesktopOffsets;
    QString m_searchText;
    bool m_filterWindows = true;
    int m_animationDuration = 400;
    KRunner::RunnerManager *const m_manager;
};

} // namespace KWin
