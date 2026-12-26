#include "ui/rules/hidden_articles_drawer.h"

#include <QDateTime>
#include <QFuture>
#include <QHBoxLayout>
#include <QLabel>
#include <QListWidget>
#include <QLocale>
#include <QPushButton>
#include <QVBoxLayout>

#include <utility>

#include "services/article_actions.h"
#include "storage/repositories/article_list_repository.h"
#include "storage/repositories/rule_queries.h"
#include "storage/repositories/transaction.h"
#include "storage/storage_engine.h"
#include "storage/storage_signals.h"
#include "ui/theme.h"
#include "ui/widgets/buttons.h"

namespace tide::ui {

HiddenArticlesDrawer::HiddenArticlesDrawer(const AppContext& context, QWidget* parent)
    : QWidget(parent), context_(context) {
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(6);

    auto* header = new QHBoxLayout;
    summaryLabel_ = new QLabel(tr("Hidden articles"), this);
    summaryLabel_->setObjectName(QStringLiteral("hidden_articles.summary"));
    refreshButton_ = new QPushButton(tr("Refresh"), this);
    refreshButton_->setAutoDefault(false);
    connect(refreshButton_, &QPushButton::clicked, this, &HiddenArticlesDrawer::reload);

    unhideSelectedButton_ = new QPushButton(tr("Unhide Selected"), this);
    unhideSelectedButton_->setObjectName(QStringLiteral("hidden_articles.unhide_selected"));
    unhideSelectedButton_->setAutoDefault(false);
    unhideSelectedButton_->setEnabled(false);
    connect(unhideSelectedButton_, &QPushButton::clicked, this,
            &HiddenArticlesDrawer::unhideSelected);

    unhideAllButton_ = new QPushButton(tr("Unhide All"), this);
    unhideAllButton_->setObjectName(QStringLiteral("hidden_articles.unhide_all"));
    unhideAllButton_->setAutoDefault(false);
    unhideAllButton_->setEnabled(false);
    connect(unhideAllButton_, &QPushButton::clicked, this, &HiddenArticlesDrawer::unhideAll);

    header->addWidget(summaryLabel_, 1);
    header->addWidget(refreshButton_);
    header->addWidget(unhideSelectedButton_);
    header->addWidget(unhideAllButton_);
    layout->addLayout(header);

    list_ = new QListWidget(this);
    list_->setObjectName(QStringLiteral("hidden_articles.list"));
    list_->setAccessibleName(tr("Hidden articles"));
    list_->setSelectionMode(QAbstractItemView::ExtendedSelection);
    connect(list_, &QListWidget::itemSelectionChanged, this, [this] {
        unhideSelectedButton_->setEnabled(!list_->selectedItems().isEmpty());
    });
    layout->addWidget(list_, 1);

    if (context_.engine != nullptr) {
        if (storage::StorageSignals* signals_ = context_.engine->storageSignals()) {
            connect(signals_, &storage::StorageSignals::articlesChanged, this, [this] {
                if (isVisible()) reload();
            });
        }
    }
    if (context_.theme != nullptr) {
        connect(context_.theme, &ThemeManager::changed, this, &HiddenArticlesDrawer::applyTheme);
    }
    applyTheme();
}

void HiddenArticlesDrawer::reload() {
    if (context_.engine == nullptr) return;
    context_.engine
        ->submit(storage::StoragePriority::Interactive,
                 [](storage::StorageContext& context) {
                     QVector<ArticleListItem> items;
                     storage::hiddenArticles(context.db, kMaxHiddenRows, &items);
                     return items;
                 })
        .then(this, [this](QFuture<QVector<ArticleListItem>> future) {
            if (future.resultCount() == 0) return;
            items_ = future.result();
            list_->clear();
            const QLocale locale;
            for (const ArticleListItem& item : std::as_const(items_)) {
                const QString title = item.title.isEmpty() ? tr("(Untitled)") : item.title;
                const QString when =
                    item.publishedAt > 0
                        ? locale.toString(QDateTime::fromSecsSinceEpoch(item.publishedAt),
                                          QLocale::ShortFormat)
                        : QString();
                const QString text =
                    when.isEmpty()
                        ? QStringLiteral("%1 — %2").arg(title, item.feedTitle)
                        : QStringLiteral("%1 — %2 (%3)").arg(title, item.feedTitle, when);
                auto* row = new QListWidgetItem(text, list_);
                row->setData(Qt::UserRole, item.id);
            }
            const int count = static_cast<int>(items_.size());
            summaryLabel_->setText(
                count == 0 ? tr("No hidden articles.")
                           : tr("%1 hidden article(s) — select articles to restore them.")
                                 .arg(count));
            unhideAllButton_->setEnabled(count > 0);
            unhideSelectedButton_->setEnabled(false);
            emit loaded(count);
        });
}

void HiddenArticlesDrawer::unhideSelected() {
    QVector<qint64> ids;
    for (const QListWidgetItem* item : list_->selectedItems()) {
        ids.append(item->data(Qt::UserRole).toLongLong());
    }
    unhideIds(ids);
}

void HiddenArticlesDrawer::unhideAll() {
    QVector<qint64> ids;
    ids.reserve(items_.size());
    for (const ArticleListItem& item : std::as_const(items_)) {
        ids.append(item.id);
    }
    unhideIds(ids);
}

void HiddenArticlesDrawer::unhideIds(const QVector<qint64>& ids) {
    if (ids.isEmpty() || context_.engine == nullptr) return;

    if (context_.articleActions != nullptr) {
        context_.articleActions->setHidden(ids, false);
        // Submit a follow-up Interactive barrier so `unhidden` fires only after the FIFO storage
        // write has committed, then reload the drawer.
        context_.engine
            ->submit(storage::StoragePriority::Interactive,
                     [](storage::StorageContext&) { return true; })
            .then(this, [this, ids](QFuture<bool> future) {
                if (future.resultCount() == 0) return;
                emit unhidden(ids);
                reload();
            });
        return;
    }

    context_.engine
        ->submit(storage::StoragePriority::Interactive,
                 [ids](storage::StorageContext& context) {
                     QVector<qint64> changed;
                     storage::Transaction tx(context.db, "unhide articles");
                     if (tx.failure()) return changed;
                     if (storage::ArticleListRepository(context.db).setHidden(ids, false, &changed)) {
                         return QVector<qint64>{};
                     }
                     if (tx.commit()) return QVector<qint64>{};
                     context.deltas.updated(changed);
                     return changed;
                 })
        .then(this, [this](QFuture<QVector<qint64>> future) {
            if (future.resultCount() == 0) return;
            const QVector<qint64> restored = future.result();
            if (!restored.isEmpty()) emit unhidden(restored);
            reload();
        });
}

void HiddenArticlesDrawer::applyTheme() {
    const Theme& theme = themeOf(context_.theme);
    summaryLabel_->setStyleSheet(QStringLiteral("QLabel { color: %1; }").arg(theme.muted.name()));
}

}  // namespace tide::ui
