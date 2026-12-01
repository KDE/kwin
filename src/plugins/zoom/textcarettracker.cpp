/*
    SPDX-FileCopyrightText: 2025 Vlad Zahorodnii <vlad.zahorodnii@kde.org>

    SPDX-License-Identifier: GPL-2.0-or-later
*/

#include "textcarettracker.h"
#include "inputmethod.h"
#include "main.h"
#include "window.h"

#if KWIN_BUILD_X11
#include "x11window.h"
#endif

namespace KWin
{

TextCaretTracker::TextCaretTracker()
{
    connect(kwinApp()->inputMethod(), &InputMethod::activeWindowChanged, this, &TextCaretTracker::tryUpdate);
    connect(kwinApp()->inputMethod(), &InputMethod::cursorRectangleChanged, this, &TextCaretTracker::tryUpdate);
    tryUpdate();
}

void TextCaretTracker::tryUpdate()
{
    const Window *followedWindow = kwinApp()->inputMethod()->activeWindow();
    if (!followedWindow) {
        m_cursorRectangle.reset();
        return;
    }

    const RectF cursorRectangle = kwinApp()->inputMethod()->cursorRectangle();
    if (cursorRectangle.isEmpty()) {
        m_cursorRectangle.reset();
        return;
    }

    if (m_cursorRectangle != cursorRectangle) {
        m_cursorRectangle = cursorRectangle;
        if (!followedWindow->isInteractiveMove() && !followedWindow->isInteractiveResize()) {
            Q_EMIT moved(m_cursorRectangle->center());
        }
    }
}

} // namespace KWin

#include "moc_textcarettracker.cpp"
