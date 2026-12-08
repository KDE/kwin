/*
    This file is part of the KDE project.

    SPDX-FileCopyrightText: 2012 Martin Gräßlin <mgraesslin@kde.org>

    SPDX-License-Identifier: GPL-2.0-or-later
*/

"use strict";

class Transition {
    constructor() {
        this.crossFadeId = undefined;
        this.sizeId = undefined;
        this.positionId = undefined;
        this.translationId = undefined;
    }

    canBeDeleted() {
        return this.crossFadeId === undefined
            && this.sizeId === undefined
            && this.positionId === undefined
            && this.translationId === undefined;
    }

    reset(animationId) {
        if (this.crossFadeId == animationId) {
            this.crossFadeId = undefined;
        } else if (this.sizeId == animationId) {
            this.sizeId = undefined;
        } else if (this.positionId == animationId) {
            this.positionId = undefined;
        } else if (this.translationId == animationId) {
            this.translationId = undefined;
        }
    }
}

class MaximizeEffect {
    constructor() {
        this.transitions = new Map();

        effect.configChanged.connect(this.loadConfig.bind(this));
        effect.animationEnded.connect(this.onAnimationEnded.bind(this));

        effects.windowAdded.connect(this.manage.bind(this));
        for (const window of effects.stackingOrder) {
            this.manage(window);
        }

        this.loadConfig();
    }

    loadConfig() {
        this.duration = animationTime(250);
    }

    manage(window) {
        window.windowFrameGeometryAboutToChange.connect(this.onWindowFrameGeometryAboutToChange.bind(this));
        window.windowFrameGeometryChanged.connect(this.onWindowFrameGeometryChanged.bind(this));
        window.windowMaximizedStateAboutToChange.connect(this.onWindowMaximizedStateAboutToChange.bind(this));
        window.windowTileAboutToChange.connect(this.onWindowTileAboutToChange.bind(this));
    }

    startCrossFading(window) {
        if (!window.visible) {
            return;
        }

        window.setData(Effect.WindowForceBlurRole, true);

        let transition = this.transitions.get(window);
        if (!transition) {
            transition = new Transition();
            this.transitions.set(window, transition);
        }

        transition.crossFadeId = animate({
            window: window,
            duration: this.duration,
            type: Effect.CrossFadePrevious,
            to: 1.0,
            from: 0.0,
            curve: QEasingCurve.OutCubic
        })[0];
    }

    onWindowMaximizedStateAboutToChange(window) {
        this.startCrossFading(window);
    }

    onWindowFrameGeometryAboutToChange(window) {
        if (effects.moveResizeWindow && effects.moveResizeWindow.resize) {
            return;
        }

        if (window.tile) {
            this.startCrossFading(window);
        }
    }

    onWindowFrameGeometryChanged(window, oldGeometry) {
        const transition = this.transitions.get(window);
        if (!transition) {
            return;
        }

        if (Math.abs(window.geometry.x - oldGeometry.x) >= 1 ||
            Math.abs(window.geometry.y - oldGeometry.y) >= 1) {
            if (window.move) {
                if (transition.translationId === undefined) {
                    transition.translationId = animate({
                        window: window,
                        duration: this.duration,
                        type: Effect.Translation,
                        sourceAnchor: Effect.Top | Effect.Left,
                        targetAnchor: Effect.Top | Effect.Left,
                        to: {
                            value1: 0,
                            value2: 0,
                        },
                        from: {
                            value1: oldGeometry.x - window.geometry.x,
                            value2: oldGeometry.y - window.geometry.y,
                        },
                        curve: QEasingCurve.OutCubic
                    })[0];
                }
            } else {
                if (transition.positionId === undefined) {
                    transition.positionId = animate({
                        window: window,
                        duration: this.duration,
                        type: Effect.Position,
                        sourceAnchor: Effect.Top | Effect.Left,
                        targetAnchor: Effect.Top | Effect.Left,
                        to: {
                            value1: window.geometry.x,
                            value2: window.geometry.y,
                        },
                        from: {
                            value1: oldGeometry.x,
                            value2: oldGeometry.y,
                        },
                        curve: QEasingCurve.OutCubic
                    })[0];
                } else {
                    retarget(transition.positionId, {
                        value1: window.geometry.x,
                        value2: window.geometry.y,
                    });
                }
            }
        }

        if (Math.abs(window.geometry.width - oldGeometry.width) >= 1 ||
            Math.abs(window.geometry.height - oldGeometry.height) >= 1) {
            if (transition.sizeId === undefined) {
                transition.sizeId = animate({
                    window: window,
                    duration: this.duration,
                    type: Effect.Size,
                    sourceAnchor: Effect.Top | Effect.Left,
                    targetAnchor: Effect.Top | Effect.Left,
                    to: {
                        value1: window.geometry.width,
                        value2: window.geometry.height,
                    },
                    from: {
                        value1: oldGeometry.width,
                        value2: oldGeometry.height,
                    },
                    curve: QEasingCurve.OutCubic
                })[0];
            } else {
                retarget(transition.sizeId, {
                    value1: window.geometry.width,
                    value2: window.geometry.height,
                });
            }
        }
    }

    onWindowTileAboutToChange(window, tile) {
        this.startCrossFading(window);
    }

    onAnimationEnded(window, animationId) {
        let transition = this.transitions.get(window);
        if (!transition) {
            return;
        }

        transition.reset(animationId);
        if (!transition.canBeDeleted()) {
            return;
        }

        this.transitions.delete(window);
        window.setData(Effect.WindowForceBlurRole, null);
    }
}

new MaximizeEffect();
