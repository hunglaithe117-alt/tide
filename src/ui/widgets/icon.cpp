#include "ui/widgets/icon.h"

#include <QPainter>
#include <QPainterPath>
#include <QStringList>

#include <array>
#include <cmath>
#include <cstddef>

namespace tide::ui {
namespace {

constexpr double kGrid = 24.0;
constexpr double kStroke = 1.7;
constexpr double kPi = 3.14159265358979323846;

// A stroked path and a filled path on a 24 x 24 grid. Commands:
//   M x y, L x y, H x, V y, C x1 y1 x2 y2 x y, Z   as in SVG, absolute only
//   O cx cy r                 circle
//   R x y w h r               rounded rectangle
//   A cx cy r start sweep     arc in degrees, counter-clockwise from three o'clock
//   S cx cy outer inner       five-pointed star
//   G cx cy outer inner       gear with eight teeth
struct Shape {
    const char* stroked;
    const char* filled;
};

Shape shapeOf(Icon icon) {
    switch (icon) {
        case Icon::Home:
            return {"M 3.5 11.2 L 12 4 L 20.5 11.2 M 6 9.4 V 19.5 H 18 V 9.4 "
                    "M 10 19.5 V 14 H 14 V 19.5", ""};
        case Icon::Feeds:
            return {"M 5 11 C 9.6 11 13 14.4 13 19 M 5 5 C 12.8 5 19 11.2 19 19", "O 6.4 17.6 1.7"};
        case Icon::Discover:
            return {"O 12 12 8.5 M 15.8 8.2 L 13.7 13.7 L 8.2 15.8 L 10.3 10.3 Z", ""};
        case Icon::Settings: return {"G 12 12 9 6.8 O 12 12 2.8", ""};
        case Icon::Search: return {"O 10.5 10.5 6.2 M 15.2 15.2 L 20 20", ""};
        case Icon::Back: return {"M 19.5 12 H 5 M 11 5.8 L 4.8 12 L 11 18.2", ""};
        case Icon::Next: return {"M 4.5 12 H 19 M 13 5.8 L 19.2 12 L 13 18.2", ""};
        case Icon::Chevron: return {"M 9.5 6 L 15.5 12 L 9.5 18", ""};
        case Icon::ChevronDown: return {"M 6 9.5 L 12 15.5 L 18 9.5", ""};
        case Icon::Play: return {"M 8 5.5 L 18.5 12 L 8 18.5 Z", "M 8 5.5 L 18.5 12 L 8 18.5 Z"};
        case Icon::Pause: return {"", "R 7 5.5 3.4 13 1 R 13.6 5.5 3.4 13 1"};
        case Icon::Stop: return {"", "R 6.5 6.5 11 11 2"};
        case Icon::Share:
            return {"M 12 15 V 4 M 8 7.6 L 12 3.6 L 16 7.6 M 8 11 H 5.5 V 20 H 18.5 V 11 H 16", ""};
        case Icon::Tag:
            return {"M 4 4 H 11.6 L 20.3 12.7 L 12.7 20.3 L 4 11.6 Z", "O 8.2 8.2 1.3"};
        case Icon::Star: return {"S 12 12.6 9 4", ""};
        case Icon::StarFilled: return {"S 12 12.6 9 4", "S 12 12.6 9 4"};
        case Icon::Check: return {"M 4.8 12.6 L 9.8 17.6 L 19.4 7", ""};
        case Icon::MarkRead: return {"O 12 12 8.5 M 8 12.3 L 11 15.3 L 16.2 9.4", ""};
        case Icon::Unread: return {"O 12 12 8.5", "O 12 12 3.4"};
        case Icon::Sidebar: return {"R 3.5 5 17 14 2.5 M 9.5 5 V 19", ""};
        case Icon::Sparkle:
            return {"M 10.5 4.5 C 11.2 9.7 12.9 11.4 18 12 C 12.9 12.6 11.2 14.3 10.5 19.5 "
                    "C 9.8 14.3 8.1 12.6 3 12 C 8.1 11.4 9.8 9.7 10.5 4.5 Z "
                    "M 18.6 3.6 V 7.8 M 16.5 5.7 H 20.7", ""};
        case Icon::Note:
            return {"M 5 4 H 19 V 14.3 L 13.3 20 H 5 Z M 13.3 20 V 14.3 H 19 "
                    "M 8.4 8.4 H 15.6 M 8.4 12 H 12", ""};
        case Icon::Sliders:
            return {"M 4 8 H 10.2 M 14.8 8 H 20 O 12.5 8 2.3 M 4 16 H 7.2 M 11.8 16 H 20 "
                    "O 9.5 16 2.3", ""};
        case Icon::Plus: return {"M 12 5 V 19 M 5 12 H 19", ""};
        case Icon::Refresh: return {"A 12 12 7.5 30 300 M 18.9 3.9 V 8.4 H 14.4", ""};
        case Icon::Folder: return {"M 3.5 18.8 V 5.8 H 9.6 L 11.6 8.4 H 20.5 V 18.8 Z", ""};
        case Icon::Warning:
            return {"M 12 4 L 21 19.5 H 3 Z M 12 10 V 14", "O 12 16.8 1.05"};
        case Icon::Close: return {"M 6 6 L 18 18 M 18 6 L 6 18", ""};
        case Icon::External:
            return {"M 10 5 H 5 V 19 H 19 V 14 M 14 4.5 H 19.5 V 10 M 19.5 4.5 L 11.4 12.6", ""};
        case Icon::More: return {"", "O 5.5 12 1.7 O 12 12 1.7 O 18.5 12 1.7"};
        case Icon::DragHandle:
            return {"", "O 9 6 1.5 O 15 6 1.5 O 9 12 1.5 O 15 12 1.5 O 9 18 1.5 O 15 18 1.5"};
        case Icon::Mail: return {"R 3.5 5.5 17 13 2 M 4.2 7 L 12 13 L 19.8 7", ""};
        case Icon::Globe:
            return {"O 12 12 8.5 M 3.5 12 H 20.5 M 12 3.5 C 7.6 8.2 7.6 15.8 12 20.5 "
                    "C 16.4 15.8 16.4 8.2 12 3.5", ""};
        case Icon::Import: return {"M 12 4 V 15 M 8 11 L 12 15 L 16 11 M 4.5 16 V 20 H 19.5 V 16", ""};
        case Icon::Export: return {"M 12 15 V 4 M 8 8 L 12 4 L 16 8 M 4.5 16 V 20 H 19.5 V 16", ""};
        case Icon::Video: return {"R 3.5 6 17 12 3", "M 10.3 9.2 L 15 12 L 10.3 14.8 Z"};
        case Icon::Chat: return {"M 4 5 H 20 V 16 H 11.5 L 7.5 19.8 V 16 H 4 Z M 8 9 H 16 M 8 12 H 13", ""};
        case Icon::Calendar: return {"R 4 5.5 16 14.5 2 M 4 10 H 20 M 8.5 3.5 V 7 M 15.5 3.5 V 7", ""};
        case Icon::Code: return {"M 8.5 7 L 3.5 12 L 8.5 17 M 15.5 7 L 20.5 12 L 15.5 17", ""};
        case Icon::Trash:
            return {"M 4.5 7 H 19.5 M 9 7 V 4.2 H 15 V 7 M 6.5 7 L 7.4 20 H 16.6 L 17.5 7 "
                    "M 10.3 11 V 16 M 13.7 11 V 16", ""};
        case Icon::Edit: return {"M 4.5 19.5 L 5.4 15.4 L 16 4.8 L 19.2 8 L 8.6 18.6 Z M 13.6 7.2 L 16.8 10.4", ""};
        case Icon::Headphones:
            return {"A 12 13 8 0 180 M 4 13 V 15 M 20 13 V 15 R 4 14 3.4 6 1.4 R 16.6 14 3.4 6 1.4", ""};
        case Icon::Offline:
            return {"A 12 17 9.5 40 100 A 12 17 5.6 40 100 M 4.5 4.5 L 19.5 19.5", "O 12 17 1.4"};
        case Icon::Image:
            return {"R 3.5 5 17 14 2 M 4.5 17.5 L 9.5 12 L 13 15.5 L 15.5 13 L 19.5 17", "O 15.3 9.2 1.4"};
        case Icon::Link:
            return {"M 10.5 7.5 L 13 5 C 15 3 17.5 3.4 19 5 C 20.6 6.5 21 9 19 11 L 16.5 13.5 "
                    "M 13.5 16.5 L 11 19 C 9 21 6.5 20.6 5 19 C 3.4 17.5 3 15 5 13 L 7.5 10.5 "
                    "M 9.2 14.8 L 14.8 9.2", ""};
        case Icon::Bell:
            return {"M 5 17 C 7 15 6.5 13 6.8 10.5 C 7.2 7 9.2 5 12 5 C 14.8 5 16.8 7 17.2 10.5 "
                    "C 17.5 13 17 15 19 17 Z M 10 20 H 14 M 12 5 V 3.4", ""};
        case Icon::Translate:
            return {"M 3.5 6.5 H 13 M 8.2 4 V 6.5 M 11 6.5 C 10.2 10 7.5 12.6 4 14 "
                    "M 5.6 9 C 6.8 11.4 8.8 13 11 13.8 M 11.5 20 L 16 10 L 20.5 20 M 13 17 H 19", ""};
        case Icon::Chart: return {"M 4 4 V 20 H 20 M 8.5 16 V 12 M 12.7 16 V 7.5 M 17 16 V 10", ""};
        case Icon::Clock: return {"O 12 12 8.5 M 12 7 V 12 L 15.4 14", ""};
        case Icon::Newspaper:
            return {"R 4 4.5 16 15.5 2 M 7.5 8.5 H 16.5 M 7.5 12 H 11 M 7.5 15.5 H 11 R 13.5 12 3 3.5 0.4", ""};
        case Icon::Copy: return {"R 8.5 8.5 11.5 11.5 2 M 5.5 15.5 H 4 V 4 H 15.5 V 5.5", ""};
    }
    return {"", ""};
}

QPointF onCircle(double cx, double cy, double radius, double degrees) {
    const double radians = degrees * kPi / 180.0;
    return {cx + radius * std::cos(radians), cy - radius * std::sin(radians)};
}

void addStar(QPainterPath* path, double cx, double cy, double outer, double inner) {
    QPolygonF points;
    for (int i = 0; i < 10; ++i) {
        points << onCircle(cx, cy, i % 2 == 0 ? outer : inner, 90.0 - 36.0 * i);
    }
    path->addPolygon(points);
    path->closeSubpath();
}

void addGear(QPainterPath* path, double cx, double cy, double outer, double inner) {
    QPolygonF points;
    for (int tooth = 0; tooth < 8; ++tooth) {
        const double middle = 45.0 * tooth;
        points << onCircle(cx, cy, inner, middle - 14.0) << onCircle(cx, cy, outer, middle - 9.0)
               << onCircle(cx, cy, outer, middle + 9.0) << onCircle(cx, cy, inner, middle + 14.0);
    }
    path->addPolygon(points);
    path->closeSubpath();
}

QPainterPath parse(const char* text) {
    QPainterPath path;
    const QStringList tokens =
            QString::fromLatin1(text).split(QLatin1Char(' '), Qt::SkipEmptyParts);
    qsizetype at = 0;
    const auto number = [&] { return at < tokens.size() ? tokens[at++].toDouble() : 0.0; };
    while (at < tokens.size()) {
        const char command = tokens[at++].at(0).toLatin1();
        std::array<double, 6> v{};
        const auto take = [&](std::size_t count) {
            for (std::size_t i = 0; i < count; ++i) v[i] = number();
        };
        switch (command) {
            case 'M': take(2); path.moveTo(v[0], v[1]); break;
            case 'L': take(2); path.lineTo(v[0], v[1]); break;
            case 'H': take(1); path.lineTo(v[0], path.currentPosition().y()); break;
            case 'V': take(1); path.lineTo(path.currentPosition().x(), v[0]); break;
            case 'C': take(6); path.cubicTo(v[0], v[1], v[2], v[3], v[4], v[5]); break;
            case 'Z': path.closeSubpath(); break;
            case 'O': take(3); path.addEllipse(QPointF(v[0], v[1]), v[2], v[2]); break;
            case 'R': take(5); path.addRoundedRect(QRectF(v[0], v[1], v[2], v[3]), v[4], v[4]); break;
            case 'A': {
                take(5);
                const QRectF box(v[0] - v[2], v[1] - v[2], 2 * v[2], 2 * v[2]);
                path.arcMoveTo(box, v[3]);
                path.arcTo(box, v[3], v[4]);
                break;
            }
            case 'S': take(4); addStar(&path, v[0], v[1], v[2], v[3]); break;
            case 'G': take(4); addGear(&path, v[0], v[1], v[2], v[3]); break;
            default: return path;
        }
    }
    return path;
}

struct Paths {
    QPainterPath stroked;
    QPainterPath filled;
};

const Paths& pathsOf(Icon icon) {
    static const auto all = [] {
        std::array<Paths, static_cast<std::size_t>(Icon::Last) + 1> paths;
        for (std::size_t i = 0; i < paths.size(); ++i) {
            const Shape shape = shapeOf(static_cast<Icon>(i));
            paths[i] = {parse(shape.stroked), parse(shape.filled)};
        }
        return paths;
    }();
    return all[static_cast<std::size_t>(icon)];
}

}  // namespace

void paintIcon(QPainter* painter, Icon icon, const QRectF& rect, const QColor& color) {
    const double side = qMin(rect.width(), rect.height());
    const Paths& paths = pathsOf(icon);
    painter->save();
    painter->setRenderHint(QPainter::Antialiasing);
    painter->translate(rect.center().x() - side / 2, rect.center().y() - side / 2);
    painter->scale(side / kGrid, side / kGrid);
    painter->fillPath(paths.filled, color);
    painter->strokePath(paths.stroked,
                        QPen(color, kStroke, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    painter->restore();
}

QPixmap iconPixmap(Icon icon, int size, const QColor& color, qreal devicePixelRatio) {
    QPixmap pixmap(QSize(size, size) * devicePixelRatio);
    pixmap.setDevicePixelRatio(devicePixelRatio);
    pixmap.fill(Qt::transparent);
    QPainter painter(&pixmap);
    paintIcon(&painter, icon, QRectF(0, 0, size, size), color);
    return pixmap;
}

QIcon makeIcon(Icon icon, const QColor& color, int size) {
    QIcon result;
    result.addPixmap(iconPixmap(icon, size, color));
    QColor faded = color;
    faded.setAlphaF(0.4F);
    result.addPixmap(iconPixmap(icon, size, faded), QIcon::Disabled);
    return result;
}

}  // namespace tide::ui
