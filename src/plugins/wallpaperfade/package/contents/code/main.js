/*
 * SPDX-FileCopyrightText: 2026 Kai Uwe Broulik <kde@broulik.de>
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
*/

/*
 * Cross-fades between wallpaper windows and beautifies startup/shutdown.
 *
 * plasma-wallpaper app creates a new layer-shell window for every wallpaper
 * change and closes the previous one once the new window has drawn its first
 * frame. Fade in the new window to produce a cross-fade.
 *
 * A closed wallpaper below a replacement is kept visible until the replacement
 * has finished fading in whereas a topmost wallpaper is instead faded out
 * to reveal the one below it (wallpaper preview case).
 *
 * On startup, the wallpaper is scaled in for a nice effect while the desktop
 * is faded in so the widgets don't just plop into view.
 *
 * On logout, both wallpaper and desktop are grabbed, so they don't just disappear
 * before the session fully quits.
 */
class WallpaperFadeEffect {
    constructor() {
        effect.configChanged.connect(this.loadConfig.bind(this));
        effects.windowAdded.connect(this.windowAdded.bind(this));
        effects.windowClosed.connect(this.windowClosed.bind(this));

        this.loadConfig();
    }

    loadConfig() {
        // The value is to keep compatible with the old feeling defined by "TransitionAnimationDuration" (default: 1000)
        this.fadeDuration = animationTime(1000);
        this.showDuration = animationTime(200); // matches "scale" effect.
        this.veryLongDuration = animationTime(400); // Kirigami.Units.veryLongDuration (WallpaperFader).
        this.hideDuration = animationTime(150 * 4); // matches "fadingpopups" effect.
    }

    wallpapersOnSameScreen(window, stackingOrder = effects.stackingOrder) {
        return stackingOrder.filter((other) =>
            other !== window && other.wallpaper && other.screen === window.screen
        );
    }

    isBackdrop(window) {
        return window.tag === "wallpaper-fader";
    }

    windowAdded(window) {
        if (window.wallpaperFadeInAnimation) {
            cancel(window.wallpaperFadeInAnimation);
            delete window.wallpaperFadeInAnimation;
        }
        if (window.wallpaperFadeOutAnimation) {
            cancel(window.wallpaperFadeOutAnimation);
            delete window.wallpaperFadeOutAnimation;
        }

        const isBackdrop = this.isBackdrop(window);
        if (!window.desktopWindow && !window.wallpaper && !window.lockScreenWallpaper && !isBackdrop) {
            return;
        }

        if (!effect.grab(window, Effect.WindowAddedGrabRole)) {
            return;
        }

        if (window.desktopWindow || window.lockScreenWallpaper || isBackdrop) {
            window.wallpaperFadeInAnimation = animate({
                window: window,
                // Match WallpaperFader which uses Kirigami.Units.veryLongDuration.
                duration: isBackdrop ? this.veryLongDuration : this.showDuration,
                animations: [{
                    type: Effect.Opacity,
                    from: 0
                }]
            });
            return;
        }

        // If there is no wallpaper yet, scale in like a window for a nice
        // startup effect. Otherwise slowly cross-fade.
        if (this.wallpapersOnSameScreen(window).length === 0) {
            window.wallpaperFadeInAnimation = animate({
                window: window,
                curve: QEasingCurve.OutCubic,
                duration: this.showDuration,
                animations: [{
                    type: Effect.Scale,
                    from: 0.8
                },
                {
                    type: Effect.Opacity,
                    from: 0
                }]
            });
        } else {
            window.wallpaperFadeInAnimation = animate({
                window,
                duration: this.fadeDuration,
                type: Effect.Opacity,
                from: 0
            });
        }
    }

    windowClosed(window) {
        if (window.wallpaperFadeInAnimation) {
            cancel(window.wallpaperFadeInAnimation);
            delete window.wallpaperFadeInAnimation;
        }
        if (window.wallpaperKeepAliveAnimation) {
            cancel(window.wallpaperKeepAliveAnimation);
            delete window.wallpaperKeepAliveAnimation;
        }
        if (window.wallpaperFadeOutAnimation) {
            cancel(window.wallpaperFadeOutAnimation);
            delete window.wallpaperFadeOutAnimation;
        }

        const isBackdrop = this.isBackdrop(window);
        if (!window.desktopWindow && !window.wallpaper && !window.lockScreenWallpaper && !isBackdrop) {
            return;
        }

        if (!effect.grab(window, Effect.WindowClosedGrabRole)) {
            return;
        }

        if (effects.sessionState === Globals.Quitting && (window.wallpaper || window.desktopWindow)) {
            // Keep wallpaper and desktop alive during logout.
            // We don't fade out the desktop in this case because it often happens that
            // the session quits in the middle of the animation leaving it awkwardly
            // semi-transparent before the shutdown splash shows up.
            window.wallpaperKeepAliveAnimation = animate({
                window,
                duration: 30 * 1000,
                type: Effect.Generic,
                // Don't animate anything, just keep the window.
                from: 0.0,
                to: 0.0,
            });
            return;
        }

        if (window.desktopWindow || window.lockScreenWallpaper || isBackdrop) {
            window.wallpaperFadeOutAnimation = animate({
                window,
                duration: isBackdrop ? this.veryLongDuration : this.hideDuration,
                animations: [{
                    type: Effect.Opacity,
                    curve: QEasingCurve.OutQuart,
                    to: 0.0
                }]
            });
            return;
        }

        const stackingOrder = effects.stackingOrder;
        const windowIndex = stackingOrder.indexOf(window);
        const otherWallpapers = this.wallpapersOnSameScreen(window, stackingOrder);

        const hasWallpaperAbove = otherWallpapers.some((other) =>
            !other.deleted && stackingOrder.indexOf(other) > windowIndex
        );

        if (hasWallpaperAbove) {
            // This wallpaper is being replaced by one above it. Keep it fully
            // opaque until the new wallpaper has finished fading in.
            window.wallpaperKeepAliveAnimation = animate({
                window,
                duration: this.fadeDuration,
                type: Effect.Generic,
                from: 0.0,
                to: 0.0,
            });
        } else {
            // This is the topmost or only wallpaper (e.g. a preview being closed or crash).
            // Fade it out to uncover the wallpaper below it.
            window.wallpaperFadeOutAnimation = animate({
                window,
                duration: this.fadeDuration,
                type: Effect.Opacity,
                to: 0.0,
            });
        }
    }
}

new WallpaperFadeEffect();
