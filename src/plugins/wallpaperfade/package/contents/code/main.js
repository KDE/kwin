/*
    KWin - the KDE window manager
    This file is part of the KDE project.

    SPDX-License-Identifier: GPL-2.0-or-later
*/

"use strict";

const wallpaperResourceName = "random-wallpaper-layer random-wallpaper-layer";

function isWallpaperWindow(window) {
    return window.windowClass === wallpaperResourceName;
}

var wallpaperFadeEffect = {
    windowAdded: function (window) {
        console.log("Wallpaper Fade: windowAdded resourceName='" + window.resourceName + "' windowClass='" + window.windowClass + "' visible=" + window.visible);
        if (!isWallpaperWindow(window) || !window.visible) {
            return;
        }
        if (!effect.grab(window, Effect.WindowAddedGrabRole)) {
            console.log("Wallpaper Fade: could not grab added window");
            return;
        }
        console.log("Wallpaper Fade: starting fade-in");
        window.wallpaperFadeInAnimation = animate({
            window: window,
            duration: animationTime(2500),
            type: Effect.Opacity,
            from: 0.0,
            to: 1.0
        });
    },
    windowClosed: function (window) {
        console.log("Wallpaper Fade: windowClosed resourceName='" + window.resourceName + "' windowClass='" + window.windowClass + "' visible=" + window.visible + " skipsCloseAnimation=" + window.skipsCloseAnimation);
        if (!isWallpaperWindow(window) || !window.visible || window.skipsCloseAnimation) {
            return;
        }
        if (!effect.grab(window, Effect.WindowClosedGrabRole)) {
            console.log("Wallpaper Fade: could not grab closing window");
            return;
        }
        console.log("Wallpaper Fade: starting fade-out");
        window.wallpaperFadeOutAnimation = animate({
            window: window,
            duration: animationTime(2500),
            type: Effect.Opacity,
            to: 0.0
        });
    },
    windowDataChanged: function (window, role) {
        if (role === Effect.WindowAddedGrabRole && window.wallpaperFadeInAnimation && effect.isGrabbed(window, role)) {
            cancel(window.wallpaperFadeInAnimation);
            delete window.wallpaperFadeInAnimation;
        } else if (role === Effect.WindowClosedGrabRole && window.wallpaperFadeOutAnimation && effect.isGrabbed(window, role)) {
            cancel(window.wallpaperFadeOutAnimation);
            delete window.wallpaperFadeOutAnimation;
        }
    },
    init: function () {
        effects.windowAdded.connect(wallpaperFadeEffect.windowAdded);
        effects.windowClosed.connect(wallpaperFadeEffect.windowClosed);
        effects.windowDataChanged.connect(wallpaperFadeEffect.windowDataChanged);
    }
};

wallpaperFadeEffect.init();
