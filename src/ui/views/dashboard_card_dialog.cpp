#include "ui/views/dashboard_card_dialog.h"

#include <QComboBox>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QHash>
#include <QLineEdit>
#include <QPushButton>
#include <QSpinBox>
#include <QStringList>
#include <QVBoxLayout>

#include <algorithm>
#include <utility>

#include "ui/widgets/accessibility.h"

namespace tide::ui {
namespace {

QString folderBreadcrumb(const QHash<qint64, Folder>& byId, qint64 id) {
    QStringList parts;
    qint64 current = id;
    for (int depth = 0; depth < core::kMaxFolderDepth && byId.contains(current); ++depth) {
        const Folder& folder = byId.value(current);
        parts.prepend(folder.name);
        if (!folder.parentId) break;
        current = *folder.parentId;
    }
    return parts.join(QStringLiteral(" / "));
}

}  // namespace

DashboardCardDialog::DashboardCardDialog(const services::DashboardSources& sources,
                                         const ThemeManager*, QWidget* parent)
    : QDialog(parent), sources_(sources) {
    setWindowTitle(tr("Dashboard Widget"));
    setMinimumWidth(420);

    auto* root = new QVBoxLayout(this);
    auto* form = new QFormLayout;
    form->setFieldGrowthPolicy(QFormLayout::ExpandingFieldsGrow);

    kindCombo_ = new QComboBox(this);
    kindCombo_->setObjectName(QStringLiteral("dashboard_dialog.kind"));
    kindCombo_->addItem(tr("Smart View"),
                        static_cast<int>(storage::DashboardWidgetKind::SmartView));
    kindCombo_->addItem(tr("Feed"), static_cast<int>(storage::DashboardWidgetKind::Feed));
    kindCombo_->addItem(tr("Folder"), static_cast<int>(storage::DashboardWidgetKind::Folder));
    kindCombo_->addItem(tr("Tag"), static_cast<int>(storage::DashboardWidgetKind::Tag));
    kindCombo_->addItem(tr("Saved Search"),
                        static_cast<int>(storage::DashboardWidgetKind::SavedSearch));
    connect(kindCombo_, qOverload<int>(&QComboBox::currentIndexChanged), this,
            [this](int) { populateSourceCombo(); });
    form->addRow(tr("Source type:"), kindCombo_);

    sourceCombo_ = new QComboBox(this);
    sourceCombo_->setObjectName(QStringLiteral("dashboard_dialog.source"));
    form->addRow(tr("Source:"), sourceCombo_);

    titleEdit_ = new QLineEdit(this);
    titleEdit_->setObjectName(QStringLiteral("dashboard_dialog.title"));
    titleEdit_->setPlaceholderText(tr("Leave empty to use source name"));
    form->addRow(tr("Custom title:"), titleEdit_);

    spanSpin_ = new QSpinBox(this);
    spanSpin_->setObjectName(QStringLiteral("dashboard_dialog.span"));
    spanSpin_->setRange(1, storage::kMaxDashboardColumnSpan);
    spanSpin_->setValue(1);
    form->addRow(tr("Column span:"), spanSpin_);

    maxItemsSpin_ = new QSpinBox(this);
    maxItemsSpin_->setObjectName(QStringLiteral("dashboard_dialog.max_items"));
    maxItemsSpin_->setRange(1, storage::kMaxDashboardItems);
    maxItemsSpin_->setValue(10);
    form->addRow(tr("Headlines to show:"), maxItemsSpin_);

    root->addLayout(form);

    auto* buttons = new QHBoxLayout;
    buttons->addStretch();
    auto* cancelBtn = new QPushButton(tr("Cancel"), this);
    connect(cancelBtn, &QPushButton::clicked, this, &QDialog::reject);
    okButton_ = new QPushButton(tr("Save"), this);
    okButton_->setDefault(true);
    connect(okButton_, &QPushButton::clicked, this, &QDialog::accept);
    buttons->addWidget(cancelBtn);
    buttons->addWidget(okButton_);
    root->addLayout(buttons);

    populateSourceCombo();
    orderFocusByLayout(this);
}

void DashboardCardDialog::loadFromWidget(const storage::DashboardWidget& widget) {
    const int kindIdx = kindCombo_->findData(static_cast<int>(widget.kind));
    if (kindIdx >= 0) kindCombo_->setCurrentIndex(kindIdx);
    populateSourceCombo();

    if (auto source = services::DashboardSource::fromJson(widget.kind, widget.configJson)) {
        const QVariant target =
            widget.kind == storage::DashboardWidgetKind::SmartView ? QVariant(source->view)
                                                                   : QVariant(source->id);
        const int srcIdx = sourceCombo_->findData(target);
        if (srcIdx >= 0) sourceCombo_->setCurrentIndex(srcIdx);
    }
    titleEdit_->setText(widget.title);
    spanSpin_->setValue(std::clamp(widget.columnSpan, 1, storage::kMaxDashboardColumnSpan));
    maxItemsSpin_->setValue(std::clamp(widget.maxItems, 1, storage::kMaxDashboardItems));
}

services::DashboardSource DashboardCardDialog::selectedSource() const {
    services::DashboardSource source;
    source.kind = static_cast<storage::DashboardWidgetKind>(kindCombo_->currentData().toInt());
    if (source.kind == storage::DashboardWidgetKind::SmartView) {
        source.view = sourceCombo_->currentData().toString();
    } else {
        source.id = sourceCombo_->currentData().toLongLong();
    }
    return source;
}

QString DashboardCardDialog::customTitle() const {
    return titleEdit_->text().trimmed();
}

int DashboardCardDialog::columnSpan() const {
    return spanSpin_->value();
}

int DashboardCardDialog::maxItems() const {
    return maxItemsSpin_->value();
}

void DashboardCardDialog::populateSourceCombo() {
    sourceCombo_->clear();
    const auto kind = static_cast<storage::DashboardWidgetKind>(kindCombo_->currentData().toInt());
    switch (kind) {
    case storage::DashboardWidgetKind::SmartView:
        for (const char* view : {"unread", "today", "starred", "all"}) {
            const QString key = QString::fromLatin1(view);
            sourceCombo_->addItem(services::DashboardService::smartViewName(key), key);
        }
        break;
    case storage::DashboardWidgetKind::Feed:
        for (const Feed& feed : std::as_const(sources_.feeds)) {
            sourceCombo_->addItem(feed.displayTitle(), feed.id);
        }
        break;
    case storage::DashboardWidgetKind::Folder: {
        QHash<qint64, Folder> byId;
        for (const Folder& folder : std::as_const(sources_.folders)) byId.insert(folder.id, folder);
        for (const Folder& folder : std::as_const(sources_.folders)) {
            sourceCombo_->addItem(folderBreadcrumb(byId, folder.id), folder.id);
        }
        break;
    }
    case storage::DashboardWidgetKind::Tag:
        for (const Tag& tag : std::as_const(sources_.tags)) {
            sourceCombo_->addItem(tag.name, tag.id);
        }
        break;
    case storage::DashboardWidgetKind::SavedSearch:
        for (const storage::SavedSearch& search : std::as_const(sources_.searches)) {
            sourceCombo_->addItem(search.name, search.id);
        }
        break;
    }
    okButton_->setEnabled(sourceCombo_->count() > 0);
}

}  // namespace tide::ui
