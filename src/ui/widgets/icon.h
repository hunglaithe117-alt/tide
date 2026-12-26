// Tide's own icon set, drawn as vector paths so one shape serves every size, colour and theme.
#pragma once

#include <QColor>
#include <QIcon>
#include <QPixmap>
#include <QRectF>

class QPainter;

namespace tide::ui {

enum class Icon {
    Home, Feeds, Discover, Settings, Search, Back, Next, Chevron, ChevronDown, Play, Pause, Stop,
    Share, Tag, Star, StarFilled, Check, MarkRead, Unread, Sidebar, Sparkle, Note, Sliders, Plus,
    Refresh, Folder, Warning, Close, External, More, DragHandle, Mail, Globe, Import, Export, Video,
    Chat, Calendar, Code, Trash, Edit, Headphones, Offline, Image, Link, Bell, Translate, Chart,
    Clock, Newspaper, Copy,
    Last = Copy
};

// Paints the icon centred in `rect`, keeping it square.
void paintIcon(QPainter* painter, Icon icon, const QRectF& rect, const QColor& color);

QPixmap iconPixmap(Icon icon, int size, const QColor& color, qreal devicePixelRatio = 2.0);

// For menus, item views and buttons that take a QIcon. The colour is fixed: rebuild it when the
// theme changes.
QIcon makeIcon(Icon icon, const QColor& color, int size = 18);

}  // namespace tide::ui
