/*
    SPDX-FileCopyrightText: 2026 Kai Uwe Broulik <kde@broulik.de>

    SPDX-License-Identifier: GPL-2.0-or-later
*/

/*
 * Cross-fades between wallpaper windows.
 *
 * The standalone plasma-wallpaper app creates a new layer-shell window for
 * every wallpaper change and closes the previous one once the new window has
 * drawn its first frame. New wallpaper windows are stacked above older ones,
 * so fading the new window in from fully transparent reveals the old wallpaper
 * underneath and produces a cross-fade.
 *
 * Closed wallpaper windows are kept at full opacity for the duration of the
 * animation so that they remain visible below the fading-in window until it is
 * fully opaque.
 */

class WallpaperFadeEffect {
    constructor() {
        this.duration = animationTime(500);

        effects.windowAdded.connect(this.windowAdded.bind(this));
        effects.windowClosed.connect(this.windowClosed.bind(this));
    }

    isWallpaper(window) {
        return window && window.wallpaper;
    }

    hasOtherWallpaperOnSameScreen(window) {
        for (const other of effects.stackingOrder) {
            if (other !== window && this.isWallpaper(other) && other.screen === window.screen) {
                return true;
            }
        }
        return false;
    }

    windowAdded(window) {
        if (!this.isWallpaper(window)) {
            return;
        }

        /*if (!this.hasOtherWallpaperOnSameScreen(window)) {
            return;
        }*/

        if (window.wallpaperFadeInAnimation) {
            cancel(window.wallpaperFadeInAnimation);
            delete window.wallpaperFadeInAnimation;
        }

        // If there is no wallpaper yet, scale in like a window for a nice
        // startup effect. Otherwise cross-fade.
        if (!this.hasOtherWallpaperOnSameScreen(window)) {
            window.wallpaperFadeInAnimation = animate({
                window: window,
                curve: QEasingCurve.OutCubic,
                duration: this.duration,
                animations: [
                    {
                        type: Effect.Scale,
                        from: 0.8
                    },
                    {
                        type: Effect.Opacity,
                        from: 0
                    }
                ]
            });
        } else {
            window.wallpaperFadeInAnimation = animate({
                window,
                duration: this.duration,
                curve: QEasingCurve.InOutQuad,
                type: Effect.Opacity,
                from: 0.0,
                to: 1.0,
            });
        }
    }

    windowClosed(window) {
        if (!this.isWallpaper(window)) {
            return;
        }

        // Keep the old wallpaper fully opaque while the new window fades in on
        // top of it. The animation also keeps the closed window (and its scene
        // item) alive until it has finished.
        if (window.wallpaperKeepAliveAnimation) {
            cancel(window.wallpaperKeepAliveAnimation);
            delete window.wallpaperKeepAliveAnimation;
        }

        window.wallpaperKeepAliveAnimation = animate({
            window,
            duration: this.duration,
            type: Effect.Opacity,
            from: 1.0,
            to: 1.0,
        });
    }
}

new WallpaperFadeEffect();
