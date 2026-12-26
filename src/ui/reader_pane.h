// Shows one article, with its action bars, notes drawer and playback bar.
#pragma once

#include <QWidget>

#include <memory>

#include "ui/app_context.h"

namespace tide::ui {

class ReaderPane : public QWidget {
    Q_OBJECT

public:
    explicit ReaderPane(const AppContext& context, QWidget* parent = nullptr);
    ~ReaderPane() override;

    void showArticle(qint64 articleId);
    void clear();

public slots:
    void toggleRead();
    void toggleStar();
    void openOriginal();
    void toggleExtracted();
    void toggleNotes();
    void toggleListen();
    void showTagPicker();
    void pageDown();
    void pageUp();

signals:
    void toggleListRequested();  // Hide or show the panes to the left.
    void nextRequested();

private:
    struct Private;
    std::unique_ptr<Private> d_;
};

}  // namespace tide::ui
