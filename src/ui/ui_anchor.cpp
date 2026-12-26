#include "ui/ui_anchor.h"

#include <QWidget>

namespace tide::ui {

QString layerName() {
    // QWidget shows that this target is allowed to link Qt6::Widgets.
    return QStringLiteral("tide_ui");
}

}  // namespace tide::ui
