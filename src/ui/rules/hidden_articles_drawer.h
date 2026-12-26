// Recovery drawer listing rule-hidden articles (is_hidden = 1) with Unhide actions.
#pragma once

#include <QVector>
#include <QWidget>

#include "core/types.h"
#include "ui/app_context.h"

class QLabel;
class QListWidget;
class QPushButton;

namespace tide::ui {

class HiddenArticlesDrawer : public QWidget {
    Q_OBJECT

public:
    static constexpr int kMaxHiddenRows = 200;

    explicit HiddenArticlesDrawer(const AppContext& context, QWidget* parent = nullptr);

    int hiddenCount() const { return static_cast<int>(items_.size()); }

public slots:
    void reload();
    void unhideSelected();
    void unhideAll();

signals:
    void loaded(int count);
    void unhidden(const QVector<qint64>& articleIds);

private:
    void unhideIds(const QVector<qint64>& ids);
    void applyTheme();

    AppContext context_;
    QVector<ArticleListItem> items_;
    QLabel* summaryLabel_ = nullptr;
    QListWidget* list_ = nullptr;
    QPushButton* unhideSelectedButton_ = nullptr;
    QPushButton* unhideAllButton_ = nullptr;
    QPushButton* refreshButton_ = nullptr;
};

}  // namespace tide::ui
