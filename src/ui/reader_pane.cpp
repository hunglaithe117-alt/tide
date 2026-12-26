#include "ui/reader_pane.h"

#include <QClipboard>
#include <QDesktopServices>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QLabel>
#include <QMenu>
#include <QStackedWidget>
#include <QUrl>
#include <QVBoxLayout>

#include <algorithm>
#include <optional>

#include "core/log.h"
#include "core/reader_html.h"
#include "services/ai_service.h"
#include "services/article_actions.h"
#include "services/content_extractor.h"
#include "services/outbox_worker.h"
#include "services/settings_store.h"
#include "services/tts_controller.h"
#include "storage/repositories/article_repository.h"
#include "storage/repositories/feed_repository.h"
#include "storage/storage_engine.h"
#include "storage/storage_signals.h"
#include "ui/reader/ai_panel.h"
#include "ui/reader/article_browser.h"
#include "ui/reader/notes_drawer.h"
#include "ui/reader/reader_document.h"
#include "ui/reader/tag_picker.h"
#include "ui/reader/toggle_switch.h"
#include "ui/reader/tts_bar.h"
#include "ui/theme.h"
#include "ui/widgets/buttons.h"
#include "ui/widgets/icon.h"
#include "ui/widgets/state_view.h"
#include "ui/widgets/toast.h"

namespace tide::ui {
namespace {

struct LoadedArticle {
    bool found = false;
    QString error;
    ArticleDetail detail;
    QString feedTitle;
};

}  // namespace

struct ReaderPane::Private {
    AppContext context;
    std::optional<ArticleDetail> article;
    QString feedTitle;
    QVector<QUrl> clickedImages;
    bool showExtracted = false;
    quint64 loadGeneration = 0;
    qint64 requestedId = 0;  // The article last asked for, which may still be loading.

    QStackedWidget* stack = nullptr;
    StateView* stateView = nullptr;
    qint64 failedId = 0;  // The article whose load failed, for Retry.
    QWidget* contentWidget = nullptr;

    IconButton* toggleListBtn = nullptr;
    ToggleSwitch* simpleSwitch = nullptr;
    AiPanel* aiPanel = nullptr;
    TtsBar* ttsBar = nullptr;
    ArticleBrowser* browser = nullptr;
    NotesDrawer* notes = nullptr;
    TagPicker* tagPicker = nullptr;
    Toast* toast = nullptr;

    IconButton* shareBtn = nullptr;
    IconButton* listenBtn = nullptr;
    IconButton* starBtn = nullptr;
    IconButton* readBtn = nullptr;
    IconButton* tagBtn = nullptr;
    IconButton* notesBtn = nullptr;
    IconButton* aiBtn = nullptr;
    IconButton* openBtn = nullptr;
    IconButton* nextBtn = nullptr;

    ReaderStyle currentStyle() const {
        ReaderStyle style;
        style.theme = themeOf(context.theme);
        if (context.settings != nullptr) {
            style.fontFamily =
                context.settings->value(QStringLiteral("reading.font_family")).toString();
            style.fontSizePx =
                context.settings->value(QStringLiteral("reading.font_size_px")).toInt();
            style.lineHeight =
                context.settings->value(QStringLiteral("reading.line_height")).toDouble();
            style.maxWidthPx =
                context.settings->value(QStringLiteral("reading.max_width_px")).toInt();
        }
        return style;
    }

    // Takes the place of the article.
    void showState(StateView::State state, const QString& title, const QString& action = {}) {
        stateView->setState(state, title, {}, action);
        stack->setCurrentWidget(stateView);
    }

    void updateActionStates() {
        const bool has = article.has_value();
        if (starBtn != nullptr) {
            starBtn->setEnabled(has);
            starBtn->setIconKind(has && article->isStarred ? Icon::StarFilled : Icon::Star);
            starBtn->setChecked(has && article->isStarred);
            starBtn->setTint(has && article->isStarred ? themeOf(context.theme).star : QColor());
        }
        if (readBtn != nullptr) {
            readBtn->setEnabled(has);
            readBtn->setIconKind(has && article->isRead ? Icon::Unread : Icon::MarkRead);
            readBtn->setChecked(has && !article->isRead);
        }
        if (openBtn != nullptr) openBtn->setEnabled(has && isOpenableLink(QUrl(article->url)));
        if (tagBtn != nullptr) tagBtn->setEnabled(has);
        if (notesBtn != nullptr) {
            notesBtn->setEnabled(has);
            notesBtn->setChecked(notes != nullptr && notes->isVisible());
        }
        if (listenBtn != nullptr) {
            listenBtn->setVisible(context.tts != nullptr);
            const bool readable = has && !article->contentText.trimmed().isEmpty();
            listenBtn->setEnabled(readable);
            listenBtn->setToolTip(has && !readable ? ReaderPane::tr("No text to read aloud")
                                                   : ReaderPane::tr("Listen"));
        }
        if (shareBtn != nullptr) shareBtn->setEnabled(has);
        if (simpleSwitch != nullptr) {
            simpleSwitch->setEnabled(has);
            simpleSwitch->setChecked(showExtracted);
        }

        const bool aiOn =
            context.ai != nullptr && context.settings != nullptr
            && context.settings->value(QStringLiteral("ai.enabled")).toBool();
        if (aiBtn != nullptr) {
            aiBtn->setVisible(aiOn);
            aiBtn->setEnabled(has && aiOn);
        }
        if (!aiOn && aiPanel != nullptr) {
            aiPanel->close();
        }
    }

    void render(ArticleBrowser::Position pos) {
        if (!article || browser == nullptr) return;
        const bool loadRemote =
            context.settings == nullptr
            || context.settings->value(QStringLiteral("reading.load_remote_images")).toBool();
        core::ReaderHtmlOptions htmlOpts;
        htmlOpts.loadRemoteImages = loadRemote;
        htmlOpts.allowedImages = clickedImages;
        htmlOpts.enclosures = article->enclosures;

        const QString& rawHtml = (showExtracted && !article->extractedHtml.isEmpty())
                                     ? article->extractedHtml
                                     : article->contentHtml;
        ReaderPage page;
        page.title = article->title;
        page.feedTitle = feedTitle;
        page.author = article->author;
        page.publishedAt = article->publishedAt;
        for (const Tag& tag : article->tags) page.tags.append(tag.name);
        page.bodyHtml =
            core::prepareHtmlForTextBrowser(rawHtml, QUrl(article->url), htmlOpts);
        page.enclosures = article->enclosures;

        browser->showPage(readerPageHtml(page), currentStyle(), clickedImages, pos);
        updateActionStates();
    }
};

namespace {

void openLink(const QUrl& url) {
    if (isOpenableLink(url)) {
        QDesktopServices::openUrl(url);
        return;
    }
    // The scheme only: the rest of a hostile link does not belong in the log.
    core::Logger::get("ui")->info("ignored a link with scheme \"{}\"", url.scheme().toStdString());
}

}  // namespace

ReaderPane::ReaderPane(const AppContext& context, QWidget* parent)
    : QWidget(parent), d_(std::make_unique<Private>()) {
    d_->context = context;
    setObjectName(QStringLiteral("readerPane"));
    setAccessibleName(tr("Article reader"));

    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(0, 0, 0, 0);
    root->setSpacing(0);

    // Top bar: Hide/Show list on the left, Simple switch on the right.
    auto* topBar = new QWidget(this);
    auto* topLayout = new QHBoxLayout(topBar);
    topLayout->setContentsMargins(10, 6, 12, 6);
    d_->toggleListBtn =
        new IconButton(Icon::Sidebar, tr("Toggle sidebar and list"), context.theme, topBar);
    d_->toggleListBtn->setObjectName(QStringLiteral("reader.toggleList"));
    d_->simpleSwitch = new ToggleSwitch(tr("Simple"), context.theme, topBar);
    d_->simpleSwitch->setObjectName(QStringLiteral("reader.simpleSwitch"));
    d_->simpleSwitch->setAccessibleName(tr("Show extracted full text"));
    topLayout->addWidget(d_->toggleListBtn);
    topLayout->addStretch(1);
    topLayout->addWidget(d_->simpleSwitch);
    root->addWidget(topBar);

    connect(d_->toggleListBtn, &QAbstractButton::clicked, this, &ReaderPane::toggleListRequested);
    connect(d_->simpleSwitch, &QAbstractButton::clicked, this, &ReaderPane::toggleExtracted);

    d_->stack = new QStackedWidget(this);
    d_->stateView = new StateView(context.theme, d_->stack);
    d_->stateView->setState(StateView::State::Empty, tr("Select a post to read"));
    d_->stack->addWidget(d_->stateView);
    connect(d_->stateView, &StateView::actionTriggered, this,
            [this] { showArticle(d_->failedId); });

    d_->contentWidget = new QWidget(d_->stack);
    auto* contentLayout = new QVBoxLayout(d_->contentWidget);
    contentLayout->setContentsMargins(0, 0, 0, 0);
    contentLayout->setSpacing(0);

    if (context.ai != nullptr) {
        d_->aiPanel = new AiPanel(*context.ai, context.theme, d_->contentWidget);
        d_->aiPanel->setObjectName(QStringLiteral("reader.aiPanel"));
        contentLayout->addWidget(d_->aiPanel);
    }

    if (context.tts != nullptr) {
        d_->ttsBar = new TtsBar(*context.tts, context.theme, d_->contentWidget);
        d_->ttsBar->setObjectName(QStringLiteral("reader.ttsBar"));
        contentLayout->addWidget(d_->ttsBar);
    }

    d_->browser = new ArticleBrowser(context.imageCache, d_->contentWidget);
    d_->browser->setObjectName(QStringLiteral("reader.browser"));
    d_->browser->setAccessibleName(tr("Article content"));
    contentLayout->addWidget(d_->browser, 1);

    if (context.engine != nullptr) {
        d_->notes = new NotesDrawer(*context.engine, context.theme, d_->contentWidget);
        d_->notes->setObjectName(QStringLiteral("reader.notes"));
        d_->notes->setVisible(false);
        contentLayout->addWidget(d_->notes);
        connect(d_->notes, &NotesDrawer::closeRequested, this, [this] {
            d_->notes->setVisible(false);
            d_->updateActionStates();
        });
    }

    d_->stack->addWidget(d_->contentWidget);
    d_->stack->setCurrentWidget(d_->stateView);
    root->addWidget(d_->stack, 1);

    // Bottom bar: Share, Listen, Star, Read, Tag, Notes, AI, Open Original, Next.
    auto* bottomBar = new QWidget(this);
    auto* bottomLayout = new QHBoxLayout(bottomBar);
    bottomLayout->setContentsMargins(12, 6, 12, 8);
    bottomLayout->setSpacing(8);

    d_->shareBtn = new IconButton(Icon::Share, tr("Share"), context.theme, bottomBar);
    d_->listenBtn = new IconButton(Icon::Headphones, tr("Listen"), context.theme, bottomBar);
    d_->starBtn = new IconButton(Icon::Star, tr("Star"), context.theme, bottomBar);
    d_->starBtn->setCheckable(true);
    d_->readBtn = new IconButton(Icon::MarkRead, tr("Mark read / unread"), context.theme, bottomBar);
    d_->readBtn->setCheckable(true);
    d_->tagBtn = new IconButton(Icon::Tag, tr("Tags"), context.theme, bottomBar);
    d_->notesBtn = new IconButton(Icon::Note, tr("Notes"), context.theme, bottomBar);
    d_->notesBtn->setCheckable(true);
    d_->aiBtn = new IconButton(Icon::Sparkle, tr("AI summary & translation"), context.theme, bottomBar);
    d_->aiBtn->setObjectName(QStringLiteral("reader.aiButton"));
    d_->openBtn = new IconButton(Icon::External, tr("Open in browser"), context.theme, bottomBar);
    d_->nextBtn = new IconButton(Icon::Next, tr("Next post"), context.theme, bottomBar);

    bottomLayout->addStretch(1);
    bottomLayout->addWidget(d_->shareBtn);
    bottomLayout->addWidget(d_->listenBtn);
    bottomLayout->addWidget(d_->starBtn);
    bottomLayout->addWidget(d_->readBtn);
    bottomLayout->addWidget(d_->tagBtn);
    bottomLayout->addWidget(d_->notesBtn);
    bottomLayout->addWidget(d_->aiBtn);
    bottomLayout->addWidget(d_->openBtn);
    bottomLayout->addStretch(1);
    bottomLayout->addWidget(d_->nextBtn);
    root->addWidget(bottomBar);

    d_->toast = new Toast(context.theme, this);

    connect(d_->starBtn, &QAbstractButton::clicked, this, &ReaderPane::toggleStar);
    connect(d_->readBtn, &QAbstractButton::clicked, this, &ReaderPane::toggleRead);
    connect(d_->openBtn, &QAbstractButton::clicked, this, &ReaderPane::openOriginal);
    connect(d_->notesBtn, &QAbstractButton::clicked, this, &ReaderPane::toggleNotes);
    connect(d_->listenBtn, &QAbstractButton::clicked, this, &ReaderPane::toggleListen);
    connect(d_->tagBtn, &QAbstractButton::clicked, this, &ReaderPane::showTagPicker);
    connect(d_->nextBtn, &QAbstractButton::clicked, this, &ReaderPane::nextRequested);

    connect(d_->shareBtn, &QAbstractButton::clicked, this, [this] {
        if (!d_->article) return;
        QMenu menu(this);
        QAction* copy = menu.addAction(tr("Copy link"));
        connect(copy, &QAction::triggered, this, [this] {
            if (d_->article && !d_->article->url.isEmpty() && QGuiApplication::clipboard()) {
                QGuiApplication::clipboard()->setText(d_->article->url);
                d_->toast->showMessage(tr("Link copied."));
            }
        });
        if (d_->context.outbox != nullptr) {
            const auto targets = d_->context.outbox->targets();
            if (!targets.isEmpty()) menu.addSeparator();
            for (const auto& t : targets) {
                QAction* send = menu.addAction(tr("Send to %1").arg(t.name));
                connect(send, &QAction::triggered, this, [this, id = t.id] {
                    if (!d_->article) return;
                    d_->context.outbox->enqueueArticle(id, d_->article->id);
                    d_->toast->showMessage(tr("Queued for delivery."));
                });
            }
        }
        menu.exec(d_->shareBtn->mapToGlobal(QPoint(0, 0)));
    });

    connect(d_->aiBtn, &QAbstractButton::clicked, this, [this] {
        if (!d_->article || d_->aiPanel == nullptr) return;
        QMenu menu(this);
        QAction* sum = menu.addAction(tr("Summarize"));
        connect(sum, &QAction::triggered, this, [this] {
            if (d_->article && d_->aiPanel != nullptr) d_->aiPanel->summarize(d_->article->id);
        });
        QAction* trAct = menu.addAction(tr("Translate"));
        connect(trAct, &QAction::triggered, this, [this] {
            if (!d_->article || d_->aiPanel == nullptr) return;
            const QString lang =
                d_->context.settings != nullptr
                    ? d_->context.settings->value(QStringLiteral("ai.target_language")).toString()
                    : QString();
            d_->aiPanel->translate(d_->article->id, lang);
        });
        menu.exec(d_->aiBtn->mapToGlobal(QPoint(0, 0)));
    });

    connect(d_->browser, &ArticleBrowser::linkActivated, this, [](const QUrl& url) {
        openLink(url);
    });
    connect(d_->browser, &ArticleBrowser::imageRequested, this, [this](const QUrl& url) {
        if (!d_->clickedImages.contains(url)) d_->clickedImages.append(url);
        d_->render(ArticleBrowser::Position::Keep);
    });
    connect(d_->browser, &ArticleBrowser::zoomRequested, this, [this](int steps) {
        if (d_->context.settings == nullptr) return;
        const int cur =
            d_->context.settings->value(QStringLiteral("reading.font_size_px")).toInt();
        const int next = std::clamp(cur + steps, 12, 28);
        d_->context.settings->set(QStringLiteral("reading.font_size_px"), next);
    });

    if (context.settings != nullptr) {
        connect(context.settings, &services::SettingsStore::settingChanged, this,
                [this](const QString& key) {
                    if (key == QLatin1String("ai.enabled")) {
                        d_->updateActionStates();
                    } else if (key.startsWith(QLatin1String("reading."))) {
                        d_->render(ArticleBrowser::Position::Keep);
                    }
                });
    }
    if (context.theme != nullptr) {
        connect(context.theme, &ThemeManager::changed, this,
                [this] { d_->render(ArticleBrowser::Position::Keep); });
    }
    if (context.extractor != nullptr) {
        connect(context.extractor, &services::ContentExtractor::finished, this,
                [this](qint64 articleId, ExtractStatus status) {
                    if (d_->requestedId == articleId && status == ExtractStatus::Succeeded) {
                        showArticle(articleId);
                    }
                });
    }
    if (context.engine != nullptr) {
        connect(context.engine->storageSignals(), &storage::StorageSignals::articlesChanged, this,
                [this](const QVector<qint64>& ids) {
                    // Not the one on screen while another is loading: reloading it would
                    // take the reader back.
                    if (d_->requestedId != 0 && ids.contains(d_->requestedId)) {
                        showArticle(d_->requestedId);
                    }
                });
    }

    d_->updateActionStates();
}

ReaderPane::~ReaderPane() = default;

void ReaderPane::showArticle(qint64 articleId) {
    if (d_->context.engine == nullptr) return;
    if (d_->context.tts != nullptr && d_->context.tts->articleId()
        && *d_->context.tts->articleId() != articleId) {
        d_->context.tts->stop();
    }

    d_->requestedId = articleId;
    const bool sameArticle = d_->article && d_->article->id == articleId;
    if (!sameArticle) {
        d_->clickedImages.clear();
        d_->showExtracted = false;
        if (d_->aiPanel != nullptr) d_->aiPanel->close();
    }

    const quint64 gen = ++d_->loadGeneration;
    // With a post on screen it stays until the next one is there.
    if (d_->stack->currentWidget() == d_->stateView) {
        d_->showState(StateView::State::Loading, tr("Loading post..."));
    }
    d_->context.engine
        ->submit(storage::StoragePriority::Interactive,
                 [articleId](storage::StorageContext& ctx) -> LoadedArticle {
                     LoadedArticle out;
                     storage::ArticleRepository artRepo(ctx.db);
                     if (auto failure = artRepo.detail(articleId, &out.detail, &out.found)) {
                         out.error = failure->message;
                         return out;
                     }
                     if (!out.found) return out;
                     Feed feed;
                     bool feedFound = false;
                     if (!storage::FeedRepository(ctx.db).get(out.detail.feedId, &feed, &feedFound)
                         && feedFound) {
                         out.feedTitle = feed.displayTitle();
                     }
                     return out;
                 })
        .then(this, [this, gen, sameArticle, articleId](const LoadedArticle& loaded) {
            if (gen != d_->loadGeneration) return;
            if (!loaded.error.isEmpty()) {
                core::Logger::get("ui")->error("reader: {}", loaded.error.toStdString());
                clear();
                d_->failedId = articleId;
                d_->showState(StateView::State::Error, tr("Could not load this post"),
                              tr("Retry"));
                return;
            }
            if (!loaded.found) {
                clear();
                return;
            }
            d_->article = loaded.detail;
            d_->feedTitle = loaded.feedTitle;
            if (!sameArticle && !d_->article->extractedHtml.isEmpty()) {
                d_->showExtracted = true;
            }
            if (d_->notes != nullptr) {
                if (sameArticle) {
                    d_->notes->updateStored(d_->article->note);
                } else {
                    d_->notes->setArticle(d_->article->id, d_->article->note);
                }
            }
            d_->stack->setCurrentWidget(d_->contentWidget);
            d_->render(sameArticle ? ArticleBrowser::Position::Keep
                                   : ArticleBrowser::Position::Top);
        });
}

void ReaderPane::clear() {
    ++d_->loadGeneration;
    d_->requestedId = 0;
    d_->article.reset();
    d_->feedTitle.clear();
    d_->clickedImages.clear();
    d_->showExtracted = false;
    if (d_->notes != nullptr) {
        d_->notes->clearArticle();
        d_->notes->setVisible(false);
    }
    if (d_->aiPanel != nullptr) d_->aiPanel->close();
    d_->showState(StateView::State::Empty, tr("Select a post to read"));
    d_->updateActionStates();
}

void ReaderPane::toggleRead() {
    if (d_->article && d_->context.articleActions != nullptr) {
        d_->context.articleActions->toggleRead(d_->article->id);
    }
}

void ReaderPane::toggleStar() {
    if (d_->article && d_->context.articleActions != nullptr) {
        d_->context.articleActions->toggleStar(d_->article->id);
    }
}

void ReaderPane::openOriginal() {
    if (!d_->article) return;
    openLink(QUrl(d_->article->url));
}

void ReaderPane::toggleExtracted() {
    if (!d_->article) return;
    if (!d_->showExtracted && d_->article->extractedHtml.isEmpty()
        && d_->context.extractor != nullptr) {
        d_->showExtracted = true;
        d_->toast->showMessage(tr("Extracting full text..."));
        const qint64 id = d_->article->id;
        d_->context.extractor->extract(id).then(
            this, [this, id](const services::ExtractionOutcome& out) {
                if (!d_->article || d_->article->id != id) return;
                if (out.status != ExtractStatus::Succeeded) {
                    d_->showExtracted = false;
                    d_->updateActionStates();
                    d_->toast->showMessage(out.error.isEmpty()
                                               ? tr("Could not extract full text.")
                                               : out.error);
                }
            });
        return;
    }
    d_->showExtracted = !d_->showExtracted;
    d_->render(ArticleBrowser::Position::Keep);
}

void ReaderPane::toggleNotes() {
    if (!d_->article || d_->notes == nullptr) return;
    const bool show = !d_->notes->isVisible();
    d_->notes->setVisible(show);
    if (show) d_->notes->focusEditor();
    d_->updateActionStates();
}

void ReaderPane::toggleListen() {
    if (!d_->article || d_->context.tts == nullptr) return;
    if (d_->context.tts->articleId() && *d_->context.tts->articleId() == d_->article->id) {
        d_->context.tts->togglePause();
        return;
    }
    // The menu and its shortcut stay usable, so they say why nothing is heard.
    if (!d_->context.tts->play(d_->article->id, d_->article->title, d_->article->contentText)) {
        d_->toast->showMessage(tr("This post has no text to read aloud."));
    }
}

void ReaderPane::showTagPicker() {
    if (!d_->article || d_->context.engine == nullptr || d_->context.articleActions == nullptr) {
        return;
    }
    if (d_->tagPicker == nullptr) {
        d_->tagPicker =
            new TagPicker(*d_->context.engine, *d_->context.articleActions, d_->context.theme, this);
    }
    const QPoint anchor = d_->tagBtn != nullptr
                              ? d_->tagBtn->mapToGlobal(QPoint(d_->tagBtn->width() / 2, 0))
                              : mapToGlobal(rect().center());
    d_->tagPicker->openFor(d_->article->id, anchor);
}

void ReaderPane::pageDown() {
    if (d_->browser != nullptr) d_->browser->pageBy(1);
}

void ReaderPane::pageUp() {
    if (d_->browser != nullptr) d_->browser->pageBy(-1);
}

}  // namespace tide::ui
