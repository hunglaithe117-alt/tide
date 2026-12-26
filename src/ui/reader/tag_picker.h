// A popup for tagging one article: type to filter, Return to add or remove, or to create a tag.
#pragma once

#include <QFrame>
#include <QPoint>
#include <QSet>
#include <QVector>

#include "core/types.h"

class QLineEdit;
class QListWidget;
class QListWidgetItem;

namespace tide::services {
class ArticleActions;
}
namespace tide::storage {
class StorageEngine;
}

namespace tide::ui {

class ThemeManager;

class TagPicker : public QFrame {
    Q_OBJECT

public:
    TagPicker(storage::StorageEngine& engine, services::ArticleActions& actions,
              const ThemeManager* theme, QWidget* parent = nullptr);

    // Loads the tags, then opens with its bottom centre at `anchor` (global), or below it when
    // there is no room above.
    void openFor(qint64 articleId, const QPoint& anchor);

signals:
    void opened();

protected:
    bool eventFilter(QObject* watched, QEvent* event) override;

private:
    void onLoaded(const QVector<Tag>& tags, const QSet<qint64>& attached);
    void filter();
    void activate(QListWidgetItem* item);
    void applyTheme();

    storage::StorageEngine& engine_;
    services::ArticleActions& actions_;
    const ThemeManager* theme_;
    QLineEdit* field_;
    QListWidget* list_;
    qint64 articleId_ = 0;
    quint64 generation_ = 0;  // Guards against tags loaded for an earlier article.
    QPoint anchor_;
    QVector<Tag> tags_;
    QSet<qint64> attached_;
};

}  // namespace tide::ui
