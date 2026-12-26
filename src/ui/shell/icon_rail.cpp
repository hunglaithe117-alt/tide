#include "ui/shell/icon_rail.h"

#include <QPainter>
#include <QVBoxLayout>

#include "ui/theme.h"
#include "ui/widgets/buttons.h"
#include "ui/widgets/icon.h"

namespace tide::ui {

IconRail::IconRail(const ThemeManager* theme, QWidget* parent)
    : QWidget(parent), theme_(theme) {
    setFixedWidth(40);
    setObjectName(QStringLiteral("iconRail"));
    setAccessibleName(tr("Navigation rail"));

    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(4, 12, 4, 12);
    layout->setSpacing(10);
    layout->addStretch(1);

    auto addItem = [&](RailTab tab, Icon icon, const QString& label, const QString& objName) {
        auto* btn = new IconButton(icon, label, theme_, this);
        btn->setCheckable(true);
        btn->setObjectName(objName);
        btn->setAccessibleName(label);
        btn->setAccessibleDescription(tr("Switch to %1 view").arg(label));
        connect(btn, &QAbstractButton::clicked, this, [this, tab] {
            setCurrentTab(tab);
            emit tabClicked(tab);
        });
        buttons_.insert(static_cast<int>(tab), btn);
        layout->addWidget(btn, 0, Qt::AlignHCenter);
    };

    addItem(RailTab::Home, Icon::Home, tr("Home"), QStringLiteral("rail.home"));
    addItem(RailTab::Feeds, Icon::Feeds, tr("Feeds"), QStringLiteral("rail.feeds"));
    addItem(RailTab::Discover, Icon::Discover, tr("Discover"), QStringLiteral("rail.discover"));
    addItem(RailTab::Settings, Icon::Settings, tr("Settings"), QStringLiteral("rail.settings"));

    layout->addStretch(1);
    setCurrentTab(RailTab::Home);

    if (theme_ != nullptr) {
        connect(theme_, &ThemeManager::changed, this, qOverload<>(&QWidget::update));
    }
}

void IconRail::setCurrentTab(RailTab tab) {
    const bool changed = (tab != current_);
    current_ = tab;
    for (auto it = buttons_.cbegin(); it != buttons_.cend(); ++it) {
        it.value()->setChecked(it.key() == static_cast<int>(tab));
    }
    update();
    if (changed) emit tabChanged(tab);
}

void IconRail::paintEvent(QPaintEvent*) {
    const Theme& t = themeOf(theme_);
    QPainter p(this);
    p.fillRect(rect(), t.rail);
    p.setPen(t.border);
    p.drawLine(width() - 1, 0, width() - 1, height());
}

}  // namespace tide::ui
