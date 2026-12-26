#include "ui/reader/ai_panel.h"

#include <QClipboard>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QLabel>
#include <QLocale>
#include <QPainter>
#include <QTextBrowser>
#include <QVBoxLayout>

#include <algorithm>

#include "services/ai_prompts.h"
#include "services/ai_service.h"
#include "ui/theme.h"
#include "ui/widgets/buttons.h"

namespace tide::ui {
namespace {
constexpr int kMaxBodyHeight = 260;
}  // namespace

QString languageDisplayName(const QString& code) {
    const QLocale locale(code);
    if (locale.language() == QLocale::C) return code;
    const QString name = QLocale::languageToString(locale.language());
    return code.contains(u'-') ? QStringLiteral("%1 (%2)").arg(
                                     name, QLocale::territoryToString(locale.territory()))
                               : name;
}

AiPanel::AiPanel(services::AiService& ai, const ThemeManager* theme, QWidget* parent)
    : QWidget(parent), ai_(ai), theme_(theme), heading_(new QLabel(this)),
      status_(new QLabel(this)), body_(new QTextBrowser(this)),
      copy_(new IconButton(Icon::Copy, tr("Copy text"), theme, this)),
      again_(new IconButton(Icon::Refresh, tr("Ask again"), theme, this)) {
    auto* close = new IconButton(Icon::Close, tr("Close"), theme, this);
    for (IconButton* button : {copy_, again_, close}) button->setIconSizePx(15);
    status_->setTextFormat(Qt::PlainText);
    status_->setWordWrap(true);
    body_->setOpenLinks(false);
    body_->setAccessibleName(tr("Assistant's answer"));  // Until it has a heading.
    body_->setFrameShape(QFrame::NoFrame);

    auto* top = new QHBoxLayout;
    top->addWidget(heading_);
    top->addStretch();
    top->addWidget(copy_);
    top->addWidget(again_);
    top->addWidget(close);
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(20, 8, 12, 12);
    layout->setSpacing(4);
    layout->addLayout(top);
    layout->addWidget(status_);
    layout->addWidget(body_);

    connect(copy_, &QAbstractButton::clicked, this,
            [this] { QGuiApplication::clipboard()->setText(text_); });
    connect(again_, &QAbstractButton::clicked, this, [this] { run(true); });
    connect(close, &QAbstractButton::clicked, this, &AiPanel::close);
    if (theme_ != nullptr) connect(theme_, &ThemeManager::changed, this, &AiPanel::applyTheme);
    applyTheme();
    hide();
}

void AiPanel::summarize(qint64 articleId) {
    articleId_ = articleId;
    translating_ = false;
    language_.clear();
    run(false);
}

void AiPanel::translate(qint64 articleId, const QString& language) {
    articleId_ = articleId;
    translating_ = true;
    language_ = language;
    run(false);
}

void AiPanel::close() {
    ++generation_;
    text_.clear();
    hide();
}

QString AiPanel::text() const {
    return text_;
}

void AiPanel::run(bool regenerate) {
    heading_->setText(translating_
                          ? tr("Translation: %1").arg(languageDisplayName(language_))
                          : tr("Summary"));
    body_->setAccessibleName(heading_->text());
    setBusy(true);
    show();
    const quint64 generation = ++generation_;
    QFuture<services::AiResult> future = translating_
                                             ? ai_.translate(articleId_, language_, regenerate)
                                             : ai_.summarize(articleId_, regenerate);
    // A request that is already running hands out the same future, and a future keeps only one
    // continuation. A watcher does not take that place.
    auto* watcher = new QFutureWatcher<services::AiResult>(this);
    connect(watcher, &QFutureWatcherBase::finished, this, [this, watcher, generation] {
        watcher->deleteLater();
        if (generation != generation_) return;
        showResult(watcher->future().resultCount() > 0 ? watcher->result()
                                                       : services::AiResult{});
    });
    watcher->setFuture(future);
}

void AiPanel::setBusy(bool busy) {
    copy_->setEnabled(!busy);
    again_->setEnabled(!busy);
    if (!busy) return;
    text_.clear();
    body_->hide();
    status_->setText(translating_ ? tr("Translating…") : tr("Summarizing…"));
    status_->show();
}

void AiPanel::showResult(const services::AiResult& result) {
    setBusy(false);
    text_ = result.content;
    copy_->setEnabled(result.ok());
    if (!result.ok()) {
        const bool canceled = result.status == services::AiStatus::Canceled;
        status_->setText(canceled || result.message.isEmpty() ? tr("The request was stopped.")
                                                              : result.message);
        return;
    }
    status_->setText(tr("This post is long, so only its beginning was used."));
    status_->setVisible(result.truncated);
    body_->setHtml(services::aiTextToHtml(result.content));
    body_->show();
    fitHeight();
}

void AiPanel::fitHeight() {
    body_->document()->setTextWidth(std::max(100, width() - 40));
    const int wanted = qRound(body_->document()->size().height()) + 4;
    body_->setFixedHeight(std::min(wanted, kMaxBodyHeight));
}

void AiPanel::applyTheme() {
    const Theme& theme = themeOf(theme_);
    heading_->setStyleSheet(
        QStringLiteral("color: %1; font-weight: 600;").arg(theme.text.name()));
    status_->setStyleSheet(QStringLiteral("color: %1;").arg(theme.muted.name()));
    body_->setStyleSheet(QStringLiteral("QTextBrowser { background: %1; color: %2; border: none;"
                                        " border-radius: 0; padding: 0; }")
                             .arg(theme.rail.name(), theme.text.name()));
    update();
}

void AiPanel::paintEvent(QPaintEvent*) {
    const Theme& theme = themeOf(theme_);
    QPainter painter(this);
    painter.fillRect(rect(), theme.rail);
    painter.fillRect(0, height() - 1, width(), 1, theme.border);
}

}  // namespace tide::ui
