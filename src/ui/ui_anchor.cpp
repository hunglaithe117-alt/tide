#include "ui/ui_anchor.h"

#include <QWidget>

namespace tide::ui {

QString layerName() {
    // QWidget is the marker that this target is allowed to link Qt6::Widgets (01 §2).
    return QStringLiteral("tide_ui");
}

}  // namespace tide::ui
