#include "ui/reader/notes_drawer.h"

#include <QHBoxLayout>
#include <QKeyEvent>
#include <QLabel>
#include <QPainter>
#include <QPlainTextEdit>
#include <QVBoxLayout>

#include "core/log.h"
#include "storage/repositories/article_repository.h"
#include "storage/storage_engine.h"
#include "ui/theme.h"
#include "ui/widgets/buttons.h"

namespace tide::ui {

NotesDrawer::NotesDrawer(storage::StorageEngine& engine, const ThemeManager* theme, QWidget* parent)
    : QWidget(parent), engine_(engine), theme_(theme), editor_(new QPlainTextEdit(this)),
      heading_(new QLabel(tr("Note"), this)), status_(new QLabel(this)) {
    editor_->setPlaceholderText(tr("Write a note about this post"));
    editor_->setAccessibleName(tr("Note"));
    editor_->setTabChangesFocus(true);
    editor_->setFixedHeight(110);
    auto* close = new IconButton(Icon::Close, tr("Close note"), theme, this);
    close->setIconSizePx(14);
    connect(close, &QAbstractButton::clicked, this, &NotesDrawer::closeRequested);

    auto* top = new QHBoxLayout;
    top->addWidget(heading_);
    top->addWidget(status_);
    top->addStretch();
    top->addWidget(close);
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(16, 6, 12, 10);
    layout->setSpacing(4);
    layout->addLayout(top);
    layout->addWidget(editor_);

    saveTimer_.setSingleShot(true);
    saveTimer_.setInterval(kSaveDelayMs);
    connect(&saveTimer_, &QTimer::timeout, this, &NotesDrawer::flush);
    connect(editor_, &QPlainTextEdit::textChanged, this, [this] {
        if (!articleId_) return;
        status_->clear();
        saveTimer_.start();
    });
    if (theme_ != nullptr) connect(theme_, &ThemeManager::changed, this, &NotesDrawer::applyTheme);
    applyTheme();
}

NotesDrawer::~NotesDrawer() {
    flush();
}

void NotesDrawer::setArticle(qint64 articleId, const QString& note) {
    flush();
    articleId_ = articleId;
    setText(note);
}

void NotesDrawer::clearArticle() {
    flush();
    articleId_.reset();
    setText({});
}

void NotesDrawer::updateStored(const QString& note) {
    // A save in progress would report the text from before the user typed on.
    if (!articleId_ || saving_ > 0 || text() != stored_ || note == stored_) return;
    setText(note);
}

void NotesDrawer::setText(const QString& note) {
    stored_ = note;
    if (text() != note) editor_->setPlainText(note);
    saveTimer_.stop();
    status_->clear();
}

QString NotesDrawer::text() const {
    return editor_->toPlainText();
}

void NotesDrawer::focusEditor() {
    editor_->setFocus();
}

void NotesDrawer::flush() {
    saveTimer_.stop();
    const QString note = text();
    if (!articleId_ || note == stored_) return;
    stored_ = note;
    ++saving_;
    const qint64 id = *articleId_;
    engine_
        .submit(storage::StoragePriority::Interactive,
                [id, note](storage::StorageContext& context) {
                    const auto error = storage::ArticleRepository(context.db).setNote(id, note);
                    if (!error) context.deltas.updated({id});
                    return error ? error->message : QString();
                })
        .then(this, [this, id, note](const QString& error) { onSaved(id, note, error); })
        // Qt also cancels this from ~QWidget when the drawer is destroyed with the save still
        // queued. The members and child widgets are gone by then, and `alive` with them.
        .onCanceled(this, [this, alive = std::weak_ptr<bool>(alive_), id, note] {
            if (!alive.expired()) onSaved(id, note, tr("the database is closed"));
        });
}

void NotesDrawer::onSaved(qint64 articleId, const QString& note, const QString& error) {
    --saving_;
    if (!error.isEmpty()) {
        core::Logger::get("ui")->error("note not saved: {}", error.toStdString());
        if (articleId_ == articleId) {
            stored_ = QChar(0xFFFF);  // Differs from any text, so the next flush tries again.
            status_->setText(tr("Could not save. Your text is still here."));
        }
        return;
    }
    if (articleId_ != articleId) return;
    if (text() == note) status_->setText(tr("Saved"));
    emit noteChanged(!note.isEmpty());
}

void NotesDrawer::keyPressEvent(QKeyEvent* event) {
    if (event->key() == Qt::Key_Escape) {
        emit closeRequested();
        return;
    }
    QWidget::keyPressEvent(event);
}

void NotesDrawer::applyTheme() {
    const Theme& theme = themeOf(theme_);
    heading_->setStyleSheet(
        QStringLiteral("color: %1; font-weight: 600;").arg(theme.text.name()));
    status_->setStyleSheet(QStringLiteral("color: %1;").arg(theme.muted.name()));
    update();
}

void NotesDrawer::paintEvent(QPaintEvent*) {
    const Theme& theme = themeOf(theme_);
    QPainter painter(this);
    painter.fillRect(rect(), theme.rail);
    painter.fillRect(0, 0, width(), 1, theme.border);
}

}  // namespace tide::ui
