// The list pane's article view: header, tabs, search, day-grouped rows and mark-all-read.
#pragma once

#include <QIcon>
#include <QString>
#include <QWidget>

#include <memory>
#include <optional>

class QMenu;

#include "core/types.h"
#include "ui/app_context.h"

namespace tide::ui {

// What the pane shows. Tabs and search narrow `scope`; they never leave it.
struct ArticlePage {
    Scope scope;
    QString title;
    QIcon icon;
    bool canGoBack = false;  // Shows the back button.
    bool canEdit = false;    // Shows "Edit" (feed, folder, tag or saved search settings).
};

class ArticlePane : public QWidget {
    Q_OBJECT

public:
    explicit ArticlePane(const AppContext& context, QWidget* parent = nullptr);
    ~ArticlePane() override;

    void showPage(const ArticlePage& page);
    const ArticlePage& page() const;
    std::optional<qint64> currentArticleId() const;

    // The list's display, sort and export menu, not yet shown.
    std::unique_ptr<QMenu> buildOptionsMenu();

public slots:
    void selectNext();
    void selectPrevious();
    void focusSearch();
    void markAllRead();

signals:
    // The user opened an article. The pane has already marked it read.
    void articleActivated(qint64 articleId);
    void backRequested();
    void editRequested(const tide::Scope& scope);
    // Asked for from the empty list of someone with no subscriptions.
    void addFeedRequested();
    void importOpmlRequested();

protected:
    void resizeEvent(QResizeEvent* event) override;
    // The list area changes size after the pane does, so the floating button follows the area.
    bool eventFilter(QObject* watched, QEvent* event) override;

private:
    struct Private;
    std::unique_ptr<Private> d_;
};

}  // namespace tide::ui
