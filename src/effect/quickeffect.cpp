/*
    SPDX-FileCopyrightText: 2021 Vlad Zahorodnii <vlad.zahorodnii@kde.org>

    SPDX-License-Identifier: GPL-2.0-or-later
*/

#include "effect/quickeffect.h"
#include "core/output.h"
#include "effect/effecthandler.h"
#include "input_event.h"
#include "options.h"
#include "scene/stereodepth.h"
#include "virtualdesktops.h"

#include "logging_p.h"

#include <QQmlContext>
#include <QQmlEngine>
#include <QQmlIncubator>
#include <QQuickItem>
#include <QQuickWindow>
#include <qpa/qwindowsysteminterface.h>

namespace KWin
{

static QHash<QQuickWindow *, QuickSceneView *> s_views;

class QuickSceneViewIncubator : public QQmlIncubator
{
public:
    QuickSceneViewIncubator(QuickSceneEffect *effect, LogicalOutput *screen, const std::function<void(QuickSceneViewIncubator *)> &statusChangedCallback)
        : QQmlIncubator(QQmlIncubator::Asynchronous)
        , m_effect(effect)
        , m_screen(screen)
        , m_statusChangedCallback(statusChangedCallback)
    {
    }

    std::unique_ptr<QuickSceneView> result()
    {
        return std::move(m_view);
    }

    void setInitialState(QObject *object) override
    {
        m_view = std::make_unique<QuickSceneView>(m_effect, m_screen);
        m_view->setAutomaticRepaint(false);
        m_view->setRootItem(qobject_cast<QQuickItem *>(object));
    }

    void statusChanged(QQmlIncubator::Status status) override
    {
        m_statusChangedCallback(this);
    }

private:
    QuickSceneEffect *m_effect;
    LogicalOutput *m_screen;
    std::function<void(QuickSceneViewIncubator *)> m_statusChangedCallback;
    std::unique_ptr<QuickSceneView> m_view;
};

class QuickSceneEffectPrivate
{
public:
    static QuickSceneEffectPrivate *get(QuickSceneEffect *effect)
    {
        return effect->d.get();
    }
    bool isItemOnScreen(QQuickItem *item, LogicalOutput *screen) const;

    QPointer<QQmlComponent> delegate;
    QUrl source;
    struct
    {
        QString uri;
        QString typeName;
    } loadInfo;
    std::map<LogicalOutput *, std::unique_ptr<QQmlContext>> contexts;
    std::map<LogicalOutput *, std::unique_ptr<QQmlIncubator>> incubators;
    std::map<LogicalOutput *, std::unique_ptr<QuickSceneView>> views;
    QPointer<QuickSceneView> mouseImplicitGrab;
    bool running = false;
    bool viewCachingEnabled = false;
    bool stereo = false;
    QList<LogicalOutput *> screens;
    bool screensChosen = false;
    bool exclusive = true;
    bool grabbed = false;
};

bool QuickSceneEffectPrivate::isItemOnScreen(QQuickItem *item, LogicalOutput *screen) const
{
    if (!item || !screen) {
        return false;
    }

    const auto it = views.find(screen);
    return it != views.end() && item->window() == it->second->window();
}

QuickSceneView::QuickSceneView(QuickSceneEffect *effect, LogicalOutput *screen)
    : OffscreenQuickView(ExportMode::Texture, false)
    , m_effect(effect)
    , m_screen(screen)
{
    setStereo(effect->isStereo() && screen->hasStereoEyes());
    setGeometry(screen->geometry());
    connect(this, &OffscreenQuickView::geometryChanged, this, &QuickSceneView::stereoLimitsChanged);
    connect(options, &Options::stereoDepthChanged, this, &QuickSceneView::stereoLimitsChanged);
    connect(screen, &LogicalOutput::geometryChanged, this, [this, screen]() {
        setGeometry(screen->geometry());
    });
    connect(VirtualDesktopManager::self(), &VirtualDesktopManager::currentChanged, this, [this](VirtualDesktop *, VirtualDesktop *newDesktop, LogicalOutput *screen) {
        if (m_screen != screen) {
            return;
        }

        Q_EMIT currentDesktopChanged(newDesktop);
    });

    s_views.insert(window(), this);
}

QuickSceneView::~QuickSceneView()
{
    s_views.remove(window());
}

QQuickItem *QuickSceneView::rootItem() const
{
    return m_rootItem.get();
}

void QuickSceneView::setRootItem(QQuickItem *item)
{
    Q_ASSERT_X(item, "setRootItem", "root item cannot be null");
    m_rootItem.reset(item);
    m_rootItem->setParentItem(contentItem());

    auto updateSize = [this]() {
        m_rootItem->setSize(contentItem()->size());
    };
    updateSize();
    connect(contentItem(), &QQuickItem::widthChanged, m_rootItem.get(), updateSize);
    connect(contentItem(), &QQuickItem::heightChanged, m_rootItem.get(), updateSize);
}

QuickSceneEffect *QuickSceneView::effect() const
{
    return m_effect;
}

LogicalOutput *QuickSceneView::screen() const
{
    return m_screen;
}

// The output's limits (the person's limits times the display's factor, pixels of a view 1920 wide) in pixels of
// this view: a headset panel or a television gets its own depth, as every other layer of the desktop on it does.
qreal QuickSceneView::stereoPopped() const
{
    return StereoDepth::poppedLimit(m_screen) * geometry().width() / 1920.0;
}

qreal QuickSceneView::stereoSunk() const
{
    return StereoDepth::sunkLimit(m_screen) * geometry().width() / 1920.0;
}

bool QuickSceneView::isDirty() const
{
    return m_dirty;
}

void QuickSceneView::markDirty()
{
    m_dirty = true;
}

void QuickSceneView::resetDirty()
{
    m_dirty = false;
}

void QuickSceneView::scheduleRepaint()
{
    markDirty();
    scheduleFrame();
}

VirtualDesktop *QuickSceneView::currentDesktop() const
{
    return VirtualDesktopManager::self()->currentDesktop(m_screen);
}

void QuickSceneView::setCurrentDesktop(VirtualDesktop *desktop)
{
    VirtualDesktopManager::self()->setCurrent(desktop, m_screen);
}

QuickSceneView *QuickSceneView::findView(QQuickItem *item)
{
    return s_views.value(item->window());
}

QuickSceneView *QuickSceneView::qmlAttachedProperties(QObject *object)
{
    QQuickItem *item = qobject_cast<QQuickItem *>(object);
    if (item) {
        if (QuickSceneView *view = findView(item)) {
            return view;
        }
    }
    qCWarning(LIBKWINEFFECTS) << "Could not find SceneView for" << object;
    return nullptr;
}

QuickSceneEffect::QuickSceneEffect(QObject *parent)
    : Effect(parent)
    , d(new QuickSceneEffectPrivate)
{
    if (effects) {
        // a chosen output that goes leaves the list also while the effect is not running
        connect(effects, &EffectsHandler::screenRemoved, this, [this](LogicalOutput *screen) {
            if (!d->running && d->screensChosen && d->screens.removeAll(screen)) {
                Q_EMIT screensChanged();
            }
        });
    }
}

QuickSceneEffect::~QuickSceneEffect()
{
}

bool QuickSceneEffect::supported()
{
    return effects->compositingType() == OpenGLCompositing;
}

void QuickSceneEffect::checkItemDraggedOutOfScreen(QQuickItem *item)
{
    const RectF globalGeom = RectF(item->mapToGlobal(QPointF(0, 0)), QSizeF(item->width(), item->height()));
    QList<LogicalOutput *> screens;

    for (const auto &[screen, view] : d->views) {
        if (!d->isItemOnScreen(item, screen) && screen->geometry().intersects(globalGeom.rounded())) {
            screens << screen;
        }
    }

    Q_EMIT itemDraggedOutOfScreen(item, screens);
}

void QuickSceneEffect::checkItemDroppedOutOfScreen(const QPointF &globalPos, QQuickItem *item)
{
    const auto it = std::find_if(d->views.begin(), d->views.end(), [this, globalPos, item](const auto &view) {
        LogicalOutput *screen = view.first;
        return !d->isItemOnScreen(item, screen) && screen->geometry().contains(globalPos.toPoint());
    });
    if (it != d->views.end()) {
        Q_EMIT itemDroppedOutOfScreen(globalPos, item, it->first);
    }
}

bool QuickSceneEffect::eventFilter(QObject *watched, QEvent *event)
{
    if (event->type() == QEvent::CursorChange) {
        if (const QWindow *window = qobject_cast<QWindow *>(watched)) {
            effects->defineCursor(window->cursor().shape());
        }
    }
    return false;
}

bool QuickSceneEffect::isRunning() const
{
    return d->running;
}

void QuickSceneEffect::setRunning(bool running)
{
    if (d->running != running) {
        if (running) {
            startInternal();
        } else {
            stopInternal();
        }
    }
}

bool QuickSceneEffect::isStereo() const
{
    return d->stereo;
}

void QuickSceneEffect::setStereo(bool stereo)
{
    if (isRunning()) {
        qWarning() << "Cannot change QuickSceneEffect.stereo while running";
        return;
    }
    if (d->stereo != stereo) {
        d->stereo = stereo;
        clearCachedViews();
        Q_EMIT stereoChanged();
    }
}

QList<LogicalOutput *> QuickSceneEffect::screens() const
{
    return d->screens;
}

void QuickSceneEffect::setScreens(const QList<LogicalOutput *> &screens)
{
    if (d->screensChosen && d->screens == screens) {
        return;
    }
    d->screens = screens;
    d->screensChosen = true;
    updateScreens();
    Q_EMIT screensChanged();
}

void QuickSceneEffect::resetScreens()
{
    if (!d->screensChosen) {
        return;
    }
    d->screens.clear();
    d->screensChosen = false;
    updateScreens();
    Q_EMIT screensChanged();
}

void QuickSceneEffect::updateScreens()
{
    if (!d->running) {
        return;
    }
    const QList<LogicalOutput *> wanted = screensDrawnOn();
    std::vector<LogicalOutput *> leaving;
    for (const auto &[screen, view] : d->views) {
        if (!wanted.contains(screen)) {
            leaving.push_back(screen);
        }
    }
    for (const auto &[screen, incubator] : d->incubators) {
        if (!wanted.contains(screen) && std::find(leaving.begin(), leaving.end(), screen) == leaving.end()) {
            leaving.push_back(screen);
        }
    }
    for (LogicalOutput *screen : leaving) {
        effects->addRepaint(screen->geometry());
        removeScreen(screen);
    }
    for (LogicalOutput *screen : wanted) {
        if (!d->views.contains(screen) && !d->incubators.contains(screen)) {
            addScreen(screen);
        }
    }
}

bool QuickSceneEffect::isExclusive() const
{
    return d->exclusive;
}

void QuickSceneEffect::setExclusive(bool exclusive)
{
    if (isRunning()) {
        qWarning() << "Cannot change QuickSceneEffect.exclusive while running";
        return;
    }
    if (d->exclusive != exclusive) {
        d->exclusive = exclusive;
        Q_EMIT exclusiveChanged();
    }
}

bool QuickSceneEffect::drawsOn(LogicalOutput *screen) const
{
    return !d->screensChosen || d->screens.contains(screen);
}

QList<LogicalOutput *> QuickSceneEffect::screensDrawnOn() const
{
    QList<LogicalOutput *> screens;
    for (LogicalOutput *screen : effects->screens()) {
        if (drawsOn(screen)) {
            screens.append(screen);
        }
    }
    return screens;
}

void QuickSceneEffect::clearCachedViews()
{
    if (!d->running) {
        d->incubators.clear();
        d->views.clear();
        d->contexts.clear();
    }
}

QUrl QuickSceneEffect::source() const
{
    return d->source;
}

void QuickSceneEffect::setSource(const QUrl &url)
{
    if (isRunning()) {
        qWarning() << "Cannot change QuickSceneEffect.source while running";
        return;
    }
    if (d->source != url) {
        d->source = url;
        d->delegate.clear();
        d->loadInfo = {};
        clearCachedViews();
    }
}

QQmlComponent *QuickSceneEffect::delegate() const
{
    return d->delegate.get();
}

void QuickSceneEffect::loadFromModule(const QString &uri, const QString &typeName)
{
    if (isRunning()) {
        qWarning() << "Cannot call QuickSceneEffect::loadFromModule while running";
        return;
    }
    if (d->loadInfo.uri != uri || d->loadInfo.typeName != typeName) {
        d->delegate.clear();
        d->source = QUrl();
        d->loadInfo.uri = uri;
        d->loadInfo.typeName = typeName;
        clearCachedViews();
    }
}

void QuickSceneEffect::setDelegate(QQmlComponent *delegate)
{
    if (d->delegate.get() != delegate) {
        d->source = QUrl();
        d->loadInfo = {};
        d->delegate = delegate;
        clearCachedViews();
        if (isRunning()) {
            auto reloadViews = [this]() {
                if (!isRunning()) {
                    return;
                }
                const auto screens = effects->screens();
                for (LogicalOutput *screen : screens) {
                    removeScreen(screen);
                    addScreen(screen);
                }
            };
            QMetaObject::invokeMethod(this, reloadViews, Qt::QueuedConnection);
        }
        Q_EMIT delegateChanged();
    }
}

QuickSceneView *QuickSceneEffect::viewForScreen(LogicalOutput *screen) const
{
    const auto it = d->views.find(screen);
    return it == d->views.end() ? nullptr : it->second.get();
}

QuickSceneView *QuickSceneEffect::viewAt(const QPoint &pos) const
{
    const auto it = std::find_if(d->views.begin(), d->views.end(), [pos](const auto &view) {
        return view.second->geometry().contains(pos);
    });
    return it == d->views.end() ? nullptr : it->second.get();
}

QuickSceneView *QuickSceneEffect::activeView() const
{
    auto it = std::find_if(d->views.begin(), d->views.end(), [](const auto &view) {
        return view.second->window()->activeFocusItem();
    });
    if (it == d->views.end()) {
        it = d->views.find(effects->activeScreen());
    }
    return it == d->views.end() ? nullptr : it->second.get();
}

KWin::QuickSceneView *QuickSceneEffect::getView(Qt::Edge edge)
{
    auto screenView = activeView();

    QuickSceneView *candidate = nullptr;

    for (const auto &[screen, view] : d->views) {
        switch (edge) {
        case Qt::LeftEdge:
            if (view->geometry().left() < screenView->geometry().left()) {
                // Look for the nearest view from the current
                if (!candidate || view->geometry().left() > candidate->geometry().left() || (view->geometry().left() == candidate->geometry().left() && view->geometry().top() > candidate->geometry().top())) {
                    candidate = view.get();
                }
            }
            break;
        case Qt::TopEdge:
            if (view->geometry().top() < screenView->geometry().top()) {
                if (!candidate || view->geometry().top() > candidate->geometry().top() || (view->geometry().top() == candidate->geometry().top() && view->geometry().left() > candidate->geometry().left())) {
                    candidate = view.get();
                }
            }
            break;
        case Qt::RightEdge:
            if (view->geometry().right() > screenView->geometry().right()) {
                if (!candidate || view->geometry().right() < candidate->geometry().right() || (view->geometry().right() == candidate->geometry().right() && view->geometry().top() > candidate->geometry().top())) {
                    candidate = view.get();
                }
            }
            break;
        case Qt::BottomEdge:
            if (view->geometry().bottom() > screenView->geometry().bottom()) {
                if (!candidate || view->geometry().bottom() < candidate->geometry().bottom() || (view->geometry().bottom() == candidate->geometry().bottom() && view->geometry().left() > candidate->geometry().left())) {
                    candidate = view.get();
                }
            }
            break;
        }
    }

    return candidate;
}

void QuickSceneEffect::activateView(QuickSceneView *view)
{
    if (!view) {
        return;
    }

    auto *av = activeView();
    // Already properly active?
    if (view == av && av->window()->activeFocusItem()) {
        return;
    }

    for (const auto &[screen, otherView] : d->views) {
        if (otherView.get() == view && !view->window()->activeFocusItem()) {
            QWindowSystemInterface::handleFocusWindowChanged(view->window());
        }
    }

    Q_EMIT activeViewChanged(view);
}

bool QuickSceneEffect::isViewCachingEnabled() const
{
    return d->viewCachingEnabled;
}

void QuickSceneEffect::setViewCachingEnabled(bool enabled)
{
    d->viewCachingEnabled = enabled;
}

void QuickSceneEffect::prePaintScreen(ScreenPrePaintData &data)
{
    const auto it = d->views.find(data.screen);
    if (it != d->views.end() || !d->screensChosen) {
        data.mask |= PAINT_SCREEN_TRANSFORMED;
    }
    if (it != d->views.end()) {
        const auto &screenView = it->second;
        if (screenView->isDirty()) {
            screenView->resetDirty();
            screenView->update(data.frame);
        }
    }

    effects->prePaintScreen(data);
}

bool QuickSceneEffect::isActive() const
{
    return d->running && !d->views.empty() && !effects->isScreenLocked();
}

bool QuickSceneEffect::blocksDirectScanout() const
{
    return false;
}

QVariantMap QuickSceneEffect::initialProperties(LogicalOutput *screen)
{
    return QVariantMap();
}

void QuickSceneEffect::handleScreenAdded(LogicalOutput *screen)
{
    if (drawsOn(screen)) {
        addScreen(screen);
    }
}

void QuickSceneEffect::handleScreenRemoved(LogicalOutput *screen)
{
    removeScreen(screen);
    if (d->screensChosen && d->screens.removeAll(screen)) {
        Q_EMIT screensChanged();
    }
}

void QuickSceneEffect::addScreen(LogicalOutput *screen)
{
    auto properties = initialProperties(screen);
    properties["width"] = screen->geometry().width() * (isStereo() && screen->hasStereoEyes() ? 2 : 1);
    properties["height"] = screen->geometry().height();

    auto incubator = new QuickSceneViewIncubator(this, screen, [this, screen](QuickSceneViewIncubator *incubator) {
        if (incubator->isReady()) {
            auto view = incubator->result();
            if (view->contentItem()) {
                view->contentItem()->setFocus(false);
            }
            connect(view.get(), &QuickSceneView::renderRequested, view.get(), &QuickSceneView::scheduleRepaint);
            connect(view.get(), &QuickSceneView::sceneChanged, view.get(), &QuickSceneView::scheduleRepaint);
            view->scheduleRepaint();
            // view is returned via invokables elsewhere
            QJSEngine::setObjectOwnership(view.get(), QJSEngine::CppOwnership);
            d->views[screen] = std::move(view);
        } else if (incubator->isError()) {
            qCWarning(LIBKWINEFFECTS) << "Could not create a view for QML file" << d->delegate->url();
            qCWarning(LIBKWINEFFECTS) << incubator->errors();
        }
    });
    incubator->setInitialProperties(properties);

    QQmlContext *parentContext;
    if (QQmlContext *context = d->delegate->creationContext()) {
        parentContext = context;
    } else if (QQmlContext *context = qmlContext(this)) {
        parentContext = context;
    } else {
        parentContext = d->delegate->engine()->rootContext();
    }
    QQmlContext *context = new QQmlContext(parentContext);

    d->contexts[screen].reset(context);
    d->incubators[screen].reset(incubator);
    d->delegate->create(*incubator, context);
}

void QuickSceneEffect::removeScreen(LogicalOutput *screen)
{
    d->views.erase(screen);
    d->incubators.erase(screen);
    d->contexts.erase(screen);
}

void QuickSceneEffect::startInternal()
{
    if (d->exclusive && effects->activeFullScreenEffect()) {
        return;
    }

    if (!d->delegate) {
        if (Q_UNLIKELY(d->source.isEmpty() && d->loadInfo.uri.isEmpty())) {
            qWarning() << "QuickSceneEffect.source is empty. Did you forget to call setSource() or loadFromModule()?";
            return;
        }

        d->delegate = new QQmlComponent(effects->qmlEngine(), this);

        if (!d->source.isEmpty()) {
            d->delegate->loadUrl(d->source);
            if (d->delegate->isError()) {
                qWarning().nospace() << "Failed to load " << d->source << ": " << d->delegate->errors();
                d->delegate.clear();
                return;
            }
        } else {
            d->delegate->loadFromModule(d->loadInfo.uri, d->loadInfo.typeName);
            if (d->delegate->isError()) {
                qWarning().nospace() << "Failed to load " << (d->loadInfo.uri + u'.' + d->loadInfo.typeName) << d->delegate->errors();
                d->delegate.clear();
                return;
            }
        }

        Q_EMIT delegateChanged();
    }

    if (!d->delegate->isReady()) {
        return;
    }

    if (d->exclusive) {
        if (!effects->grabKeyboard(this)) {
            return;
        }

        effects->startMouseInterception(this, Qt::ArrowCursor);

        effects->setActiveFullScreenEffect(this);
        d->grabbed = true;
    }
    d->running = true;

    // Install an event filter to monitor cursor shape changes.
    if (d->grabbed) {
        qApp->installEventFilter(this);
    }

    if (d->viewCachingEnabled && !d->views.empty()) {
        const QList<LogicalOutput *> screens = screensDrawnOn();
        const QSet<LogicalOutput *> currentScreens(screens.begin(), screens.end());

        // Remove cached views for screens that no longer exist
        for (auto it = d->views.begin(); it != d->views.end();) {
            if (!currentScreens.contains(it->first)) {
                d->contexts.erase(it->first);
                it = d->views.erase(it);
            } else {
                ++it;
            }
        }

        // Reactivate existing cached views and create new ones for new screens
        for (LogicalOutput *screen : screens) {
            auto it = d->views.find(screen);
            if (it != d->views.end()) {
                it->second->setVisible(true);
                it->second->scheduleRepaint();
            } else {
                addScreen(screen);
            }
        }
    } else {
        // If view caching isn't enabled, create for each screen
        const QList<LogicalOutput *> screens = screensDrawnOn();
        for (LogicalOutput *screen : screens) {
            addScreen(screen);
        }
    }

    // Ensure one view has an active focus item
    activateView(activeView());

    connect(effects, &EffectsHandler::screenAdded, this, &QuickSceneEffect::handleScreenAdded);
    connect(effects, &EffectsHandler::screenRemoved, this, &QuickSceneEffect::handleScreenRemoved);

    Q_EMIT activated();
}

void QuickSceneEffect::stopInternal()
{
    Q_EMIT deactivated();

    disconnect(effects, &EffectsHandler::screenAdded, this, &QuickSceneEffect::handleScreenAdded);
    disconnect(effects, &EffectsHandler::screenRemoved, this, &QuickSceneEffect::handleScreenRemoved);

    if (d->viewCachingEnabled) {
        // Suspend views rather than destroying them
        for (auto &[screen, view] : d->views) {
            view->setVisible(false);
        }
        d->incubators.clear();
    } else {
        // Clear views if view caching isn't enabled
        d->incubators.clear();
        d->views.clear();
        d->contexts.clear();
    }

    d->running = false;
    if (d->grabbed) {
        d->grabbed = false;
        qApp->removeEventFilter(this);
        effects->ungrabKeyboard();
        effects->stopMouseInterception(this);
        effects->setActiveFullScreenEffect(nullptr);
    }
    effects->addRepaintFull();
}

void QuickSceneEffect::grabbedKeyboardEvent(QKeyEvent *keyEvent)
{
    auto *screenView = activeView();

    if (screenView) {
        // ActiveView may not have an activeFocusItem yet
        activateView(screenView);
        screenView->forwardKeyEvent(keyEvent);
    }
}

void QuickSceneEffect::pointerMotion(PointerMotionEvent *event)
{
    const Qt::MouseButtons buttons = event->buttons;
    const QPoint globalPosition = event->position.toPoint();

    if (buttons) {
        if (!d->mouseImplicitGrab) {
            d->mouseImplicitGrab = viewAt(globalPosition);
        }
    }

    QuickSceneView *target = d->mouseImplicitGrab;
    if (!target) {
        target = viewAt(globalPosition);
    }

    if (!buttons) {
        d->mouseImplicitGrab = nullptr;
    }

    if (target) {
        if (buttons) {
            activateView(target);
        }
        target->forwardPointerMotionEvent(event);
    }
}

void QuickSceneEffect::pointerButton(PointerButtonEvent *event)
{
    const Qt::MouseButtons buttons = event->buttons;
    const QPoint globalPosition = event->position.toPoint();

    if (buttons) {
        if (!d->mouseImplicitGrab) {
            d->mouseImplicitGrab = viewAt(globalPosition);
        }
    }

    QuickSceneView *target = d->mouseImplicitGrab;
    if (!target) {
        target = viewAt(globalPosition);
    }

    if (!buttons) {
        d->mouseImplicitGrab = nullptr;
    }

    if (target) {
        if (buttons) {
            activateView(target);
        }
        target->forwardPointerButtonEvent(event);
    }
}

void QuickSceneEffect::pointerAxis(PointerAxisEvent *event)
{
    const QPoint globalPosition = event->position.toPoint();
    const Qt::MouseButtons buttons = event->buttons;

    if (buttons) {
        if (!d->mouseImplicitGrab) {
            d->mouseImplicitGrab = viewAt(globalPosition);
        }
    }

    QuickSceneView *target = d->mouseImplicitGrab;
    if (!target) {
        target = viewAt(globalPosition);
    }

    if (!buttons) {
        d->mouseImplicitGrab = nullptr;
    }

    if (target) {
        if (buttons) {
            activateView(target);
        }
        target->forwardPointerAxisEvent(event);
    }
}

bool QuickSceneEffect::tabletToolAxis(TabletToolAxisEvent *event)
{
    auto mouseEvent = new PointerMotionEvent{
        .device = event->device,
        .position = event->position,
        .delta = {}, // not used
        .deltaUnaccelerated = {}, // not used
        .warp = false, // not used
        .buttons = event->buttons,
        .modifiers = Qt::NoModifier,
        .modifiersRelevantForShortcuts = Qt::NoModifier,
        .timestamp = event->timestamp,
    };
    pointerMotion(mouseEvent);
    return false;
}

bool QuickSceneEffect::tabletToolTip(TabletToolTipEvent *event)
{
    auto mouseEvent = new KWin::PointerButtonEvent{
        .device = event->device,
        .position = event->position,
        .state = event->type == TabletToolTipEvent::Press ? PointerButtonState::Pressed : PointerButtonState::Released,
        .button = Qt::LeftButton,
        .nativeButton = 0, // not used
        .buttons = event->type == TabletToolTipEvent::Press ? Qt::LeftButton : Qt::NoButton,
        .modifiers = Qt::NoModifier,
        .modifiersRelevantForShortcuts = Qt::NoModifier,
        .timestamp = event->timestamp,
    };
    pointerButton(mouseEvent);

    return false;
}

bool QuickSceneEffect::touchDown(qint32 id, const QPointF &pos, std::chrono::microseconds time)
{
    for (const auto &[screen, screenView] : d->views) {
        if (screenView->geometry().contains(pos.toPoint())) {
            activateView(screenView.get());
            return screenView->forwardTouchDown(id, pos, time);
        }
    }
    return false;
}

bool QuickSceneEffect::touchMotion(qint32 id, const QPointF &pos, std::chrono::microseconds time)
{
    for (const auto &[screen, screenView] : d->views) {
        if (screenView->geometry().contains(pos.toPoint())) {
            return screenView->forwardTouchMotion(id, pos, time);
        }
    }
    return false;
}

bool QuickSceneEffect::touchUp(qint32 id, std::chrono::microseconds time)
{
    for (const auto &[screen, screenView] : d->views) {
        if (screenView->forwardTouchUp(id, time)) {
            return true;
        }
    }
    return false;
}

void QuickSceneEffect::touchCancel()
{
    for (const auto &[screen, screenView] : d->views) {
        screenView->forwardTouchCancel();
    }
}

} // namespace KWin

#include "moc_quickeffect.cpp"
