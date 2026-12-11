/*
    SPDX-FileCopyrightText: 2026 Kai Uwe Broulik <kde@broulik.de>

    SPDX-License-Identifier: GPL-2.0-or-later
*/

#include "desktopiconsitem.h"
#include "core/output.h"
#include "window.h"
#if KWIN_BUILD_ACTIVITIES
#include "activities.h"
#endif
#include "core/outputbackend.h"
#include "main.h"
#include "scripting_logging.h"
#include "virtualdesktops.h"
#include "workspace.h"

namespace KWin
{

DesktopIconsItem::DesktopIconsItem(QQuickItem *parent)
    : DesktopBackgroundItem(parent)
{
}

// TODO just make an abstract thing and a predicate or something so we don't duplicate all of this.
void DesktopIconsItem::updateWindow()
{
    if (!isComponentComplete()) {
        return;
    }

    if (Q_UNLIKELY(!output())) {
        qCWarning(KWIN_SCRIPTING) << "DesktopIconsItem.output is required";
        return;
    }

    VirtualDesktop *currentDesktop = desktop();
    if (!currentDesktop) {
        currentDesktop = VirtualDesktopManager::self()->currentDesktop(output());
    }

    QString currentActivity = activity();
    if (currentActivity.isEmpty()) {
#if KWIN_BUILD_ACTIVITIES
        currentActivity = Workspace::self()->activities()->current();
#endif
    }

    Window *clientCandidate = nullptr;

    const auto clients = workspace()->windows();
    for (Window *client : clients) {
        if (client->isDesktop() && client->isOnOutput(output()) && client->isOnDesktop(currentDesktop) && client->isOnActivity(currentActivity)) {
            // In the unlikely event there are multiple desktop windows (e.g. conky's floating panel is of type "desktop")
            // choose the one which matches the output size, if possible.
            if (!clientCandidate || client->size() == output()->geometry().size()) {
                clientCandidate = client;
            }
        }
    }

    setClient(clientCandidate);
}

} // namespace KWin

#include "moc_desktopiconsitem.cpp"
