// The summary or translation above an article. Exists only while AI is switched on.
#pragma once

#include <QFutureWatcher>
#include <QString>
#include <QWidget>

class QLabel;
class QPushButton;
class QTextBrowser;

namespace tide::services {
class AiService;
struct AiResult;
}  // namespace tide::services

namespace tide::ui {

class IconButton;
class ThemeManager;

class AiPanel : public QWidget {
    Q_OBJECT

public:
    AiPanel(services::AiService& ai, const ThemeManager* theme, QWidget* parent = nullptr);

    // Both show the panel and use a stored result when there is one.
    void summarize(qint64 articleId);
    void translate(qint64 articleId, const QString& language);
    // Hides the panel and ignores the running request, whose result is still stored.
    void close();

    QString text() const;

protected:
    void paintEvent(QPaintEvent* event) override;

private:
    void run(bool regenerate);
    void showResult(const services::AiResult& result);
    void setBusy(bool busy);
    void fitHeight();
    void applyTheme();

    services::AiService& ai_;
    const ThemeManager* theme_;
    QLabel* heading_;
    QLabel* status_;
    QTextBrowser* body_;
    IconButton* copy_;
    IconButton* again_;
    qint64 articleId_ = 0;
    bool translating_ = false;
    QString language_;
    QString text_;
    // Increases with every request; an answer to an older one is dropped.
    quint64 generation_ = 0;
};

// Name of a language code in the user's locale, for example "Vietnamese".
QString languageDisplayName(const QString& code);

}  // namespace tide::ui
