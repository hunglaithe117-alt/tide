// The note editor under an article. It saves by itself: shortly after typing stops, and at once
// when the article changes or the window closes.
#pragma once

#include <QString>
#include <QTimer>
#include <QWidget>

#include <memory>
#include <optional>

class QLabel;
class QPlainTextEdit;

namespace tide::storage {
class StorageEngine;
}

namespace tide::ui {

class ThemeManager;

class NotesDrawer : public QWidget {
    Q_OBJECT

public:
    static constexpr int kSaveDelayMs = 600;

    NotesDrawer(storage::StorageEngine& engine, const ThemeManager* theme,
                QWidget* parent = nullptr);
    ~NotesDrawer() override;

    // Saves the previous article's note first.
    void setArticle(qint64 articleId, const QString& note);
    void clearArticle();
    // The stored note changed elsewhere. Ignored while the user has unsaved text.
    void updateStored(const QString& note);
    // Queues the pending text for saving now.
    void flush();

    QString text() const;
    void focusEditor();

signals:
    void closeRequested();
    void noteChanged(bool hasNote);

protected:
    void paintEvent(QPaintEvent* event) override;
    void keyPressEvent(QKeyEvent* event) override;

private:
    void applyTheme();
    void setText(const QString& note);
    void onSaved(qint64 articleId, const QString& note, const QString& error);

    storage::StorageEngine& engine_;
    const ThemeManager* theme_;
    QPlainTextEdit* editor_;
    QLabel* heading_;
    QLabel* status_;
    QTimer saveTimer_;
    std::optional<qint64> articleId_;
    QString stored_;  // Last text queued for saving, or loaded.
    int saving_ = 0;
    std::shared_ptr<bool> alive_ = std::make_shared<bool>(true);
};

}  // namespace tide::ui
