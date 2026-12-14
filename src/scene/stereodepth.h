/*
    SPDX-FileCopyrightText: 2026 Daniel Campos Ramos <Capitain_Jack@yahoo.com>

    SPDX-License-Identifier: GPL-2.0-or-later
*/

#pragma once

#include "core/rect.h"
#include "effect/globals.h"

#include <QPointF>

#include <chrono>
#include <utility>

#include <kwin_export.h>

namespace KWin
{

class LogicalOutput;
class Window;

/**
 * The depth levels of the desktop's own elements on a stereo output, and who sits at which one.
 *
 * A level runs from -1 (the sunk limit, behind the screen) through 0 (the screen) to +1 (the
 * popped limit, in front of it). Anything between is valid, nothing goes beyond (but for what
 * opens over a pinned window, below). The active
 * window is at the screen's level and what pops up over it (menus, dialogs, tooltips) is popped,
 * the inactive windows step back one layer each (a fifth of the sunk limit) in their stacking order, the first right behind the screen and the sixth and the rest at the limit, and a chain of menus puts level n at n popped limits from its base, the wallpaper is at
 * the sunk limit, panels are at the screen's level, and a popped thing that touches the edge of
 * its output stays at the screen's level. A window the user or a rule pinned above the others
 * (Keep Above) stays at the popped limit and one pinned below (Keep Below) at the sunk limit,
 * whatever is active. What opens over a pinned-above window (its menus and sub-menus, and the
 * notifications and on-screen displays shown over it) is the one exception to "nothing goes
 * beyond": it stacks further out than the popped limit, each layer a step nearer than the layer
 * under it, the layers sharing one more popped limit. Fullscreen windows and windows that are not part of
 * the desktop's own elements stay at the screen's level, and so does a caption or subtitle shown over the desktop (a layer
 * surface whose namespace is one of the person's CaptionScopes): one picture, the same in both eyes, never in the pile.
 *
 * Nothing is behind what it covers: the active window comes to the screen's level once it is on
 * top of the windows it overlaps, so with a delayed raise it stays in their pile until it is
 * raised, and a popped thing is never behind the popped thing it was opened from.
 */
class KWIN_EXPORT StereoDepth
{
public:
    /**
     * A depth that follows its level in a short eased motion. Towards the viewer it is quick, so
     * that nothing is drawn behind what it is over for more than an instant, and away from the
     * viewer it is gentle. Both ease out, follow the animation speed, and are instant when
     * animations are off. Depths are in pixels of a view 1920 wide, positive in front of the screen.
     */
    class KWIN_EXPORT Motion
    {
    public:
        /**
         * Moves towards @a depth from where the motion is at @a time. The first depth is taken at once.
         */
        void setTarget(qreal depth, std::chrono::nanoseconds time);
        qreal depth(std::chrono::nanoseconds time) const;
        bool isMoving(std::chrono::nanoseconds time) const;

        /**
         * How long a motion towards the viewer and away from it lasts at the animation speed.
         */
        static std::chrono::nanoseconds riseDuration();
        static std::chrono::nanoseconds sinkDuration();

    private:
        qreal m_from = 0;
        qreal m_to = 0;
        std::chrono::nanoseconds m_start = std::chrono::nanoseconds::zero();
        std::chrono::nanoseconds m_duration = std::chrono::nanoseconds::zero();
        bool m_started = false;
    };

    /**
     * Whether any level is switched on. With both limits at zero the desktop is drawn as before.
     */
    static bool isEnabled();

    /**
     * Whether @a window is part of what is drawn over the windows rather than a window of its
     * own: panels, and what pops up (menus, tooltips, notifications, on-screen displays). The
     * graphics picture of L + depth + graphics + graphics-depth carries these and the pointer.
     */
    static bool isDesktopChrome(const Window *window);

    static qreal level(const Window *window);

    /**
     * Whether the elements a program draws inside @a window may be shown in depth now: the window
     * is shown on a stereo output and awake, as the active window on top of what it overlaps, what
     * pops up, a panel, the desktop or a window pinned above the others are, rather than lying flat
     * in the pile behind the active window (kde_stereo_depth_v1.depth_state).
     */
    static bool isAwake(const Window *window);

    /**
     * The edges of @a window's frame that lie on an edge of its output. A popped thing touching
     * them stays at the screen's level.
     */
    static Qt::Edges outputEdges(const Window *window);

    /**
     * Whether effects may use depth: either of the effects' limits is above zero. Effects
     * describe their motion in depth with a z in pixels of a view 1920 wide, the unit of the
     * limits, and the renderer turns it into the parallax between the eyes (RenderViewport).
     */
    static bool effectsEnabled();

    /**
     * How far effects may reach in front of and behind the screen, in pixels of a view 1920 wide.
     * They are the user's own settings and are not bound by the desktop's limits above: an
     * effect's motion may be bolder than where the windows sit.
     */
    static qreal effectPoppedLimit();
    static qreal effectSunkLimit();

    /**
     * The invisible border that keeps popups off the edges of an output that shows stereo 3D (the person's PopupBorder,
     * default 10, in logical pixels like every other KWin geometry: on an output of scale 2 it is 20 device pixels). A
     * popped thing that touches an output's edge is flattened to the screen's level (see above), so the border is the gap
     * that makes the touch not happen. It is zero on an output that does not show 3D, and when the person set it to zero.
     * This one function is the scope: change it to change where the border applies.
     */
    static qreal popupBorder(const LogicalOutput *output);

    /**
     * @a area (a placement area, a client area) with the border taken off the sides where @a area meets @a output's own
     * edge; a side next to a panel keeps the panel's edge. An axis on which the border would leave less than
     * @a minimum (the size of the popup, when known) keeps @a area as it is, so a popup that cannot fit stays where stock
     * KWin puts it, and stays at the screen's level by the edge rule.
     */
    static RectF popupArea(const RectF &area, const LogicalOutput *output, const QSizeF &minimum = QSizeF());

    /**
     * @a geometry moved (not resized) into popupArea(@a area, @a output, geometry.size()) as far as needed.
     */
    static RectF keepPopupInside(const RectF &geometry, const RectF &area, const LogicalOutput *output);

    /**
     * The depth of @a window's level in pixels of a view 1920 wide, positive in front of the screen.
     */
    static qreal levelDepth(const Window *window);

    /**
     * The factor that turns the person's limits (SunkLimit and PoppedLimit, pixels of a view 1920 wide) into the limits that
     * suit @a output: libstereo-policy's stereo_policy_display_depth() reads the output's kind (a framed screen, an
     * anaglyph output, a headset: VirtualStereo) and physical size, and returns the depth of that display against the
     * reference monitor's. The browser asks the same function for its WebXR flat modes, so a page and the desktop agree
     * on the same screen. The person's choice stays on top: the limits are theirs, the factor builds on the display.
     * 1 when the output reports no physical size or is not an output of KWin's.
     */
    static qreal sunkFactor(const LogicalOutput *output);
    static qreal poppedFactor(const LogicalOutput *output);

    /**
     * The limits of @a output in pixels of a view 1920 wide: the person's limits times the output's factor.
     */
    static qreal sunkLimit(const LogicalOutput *output);
    static qreal poppedLimit(const LogicalOutput *output);
    /**
     * How far an element may sit behind or in front of what it lies on, in pixels of a view 1920 wide.
     * The two distances share the user's ElementLimit setting and use the corresponding display factors.
     */
    static std::pair<qreal, qreal> elementLimit(const LogicalOutput *output);

    /**
     * The depth of the nearest thing beneath @a window in the stack that lies under @a area (in
     * logical coordinates), in pixels of a view 1920 wide, or the lowest qreal when nothing does.
     * A piece of @a window that is drawn over @a area must not go behind it: nothing is behind
     * what it covers.
     */
    static qreal coveredDepth(const RectF &area, const Window *window);

    static qreal poppedLimit(int viewWidth);
    static qreal sunkLimit(int viewWidth);

    /**
     * The parallax between the eyes' copies of the window in pixels of a view that is
     * @a viewWidth pixels wide, positive when the window is nearer than the screen.
     */
    static int parallax(const Window *window, int viewWidth);

    /**
     * The parallax of @a depth, in pixels of a view 1920 wide, on a view @a viewWidth pixels wide.
     */
    static int parallax(qreal depth, int viewWidth);

    /**
     * The parallax of the pointer at @a pos in the 2D geometry: that of the window under its hot
     * spot, or of the window being moved or resized, and none over nothing.
     */
    static int pointerParallax(const QPointF &pos, int viewWidth);

    /**
     * The same as a depth, in pixels of a view 1920 wide.
     */
    static qreal pointerDepth(const QPointF &pos);

    /**
     * How far @a eye's copy moves for @a parallax, to the right for the left eye when the window
     * is nearer, so that the two copies end up @a parallax pixels apart.
     */
    static int eyeShift(int parallax, StereoEye eye);

    /**
     * The farthest any window's copy moves in one eye on a view that is @a viewWidth pixels wide.
     */
    static int maxEyeShift(int viewWidth);
    static int maxEyeShift(int viewWidth, const LogicalOutput *output);

    /**
     * The depth of a wallpaper in pixels of a view 1920 wide: the sunk limit, the deepest layer,
     * behind every window. The desktop's level puts it there, and the lock screen's wallpaper lies
     * there too.
     */
    static qreal wallpaperDepth();
    static qreal wallpaperDepth(const LogicalOutput *output);

    /**
     * How many columns are cut from each side of a wallpaper whose copies are @a parallax pixels
     * apart: the same columns in both eyes, as many as the farther of the two copies moves. The
     * wallpaper keeps its size and covers what is left in both eyes.
     */
    static int wallpaperCut(int parallax);

    /**
     * How many columns are cut from each side of the wallpaper on @a output, with the sunk limit at
     * @a sunkLimit pixels of a view 1920 wide: none on an output that does not show the eyes.
     */
    static int wallpaperCut(const LogicalOutput *output, qreal sunkLimit);
};

} // namespace KWin
