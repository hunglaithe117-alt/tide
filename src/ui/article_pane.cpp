#include "ui/article_pane.h"

#include <QAction>
#include <QActionGroup>
#include <QClipboard>
#include <QDateTime>
#include <QFileDialog>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QInputDialog>
#include <QLabel>
#include <QLocale>
#include <QMenu>
#include <QPushButton>
#include <QStackedWidget>
#include <QTimeZone>
#include <QTimer>
#include <QVBoxLayout>

#include "core/search_query.h"
#include "services/article_actions.h"
#include "services/csv_export.h"
#include "services/image_cache.h"
#include "services/library.h"
#include "services/outbox_worker.h"
#include "services/settings_store.h"
#include "services/tts_controller.h"
#include "storage/repositories/article_repository.h"
#include "storage/repositories/saved_search_repository.h"
#include "storage/storage_engine.h"
#include "storage/storage_signals.h"
#include "ui/widgets/refresh_indicator.h"
#include "ui/list/article_delegate.h"
#include "ui/list/article_list_model.h"
#include "ui/list/article_list_view.h"
#include "ui/list/list_catalog.h"
#include "ui/list/thumbnail_store.h"
#include "ui/reader/tag_picker.h"
#include "ui/theme.h"
#include "ui/widgets/buttons.h"
#include "ui/widgets/icon.h"
#include "ui/widgets/search_field.h"
#include "ui/widgets/state_view.h"
#include "ui/widgets/tab_strip.h"
#include "ui/widgets/toast.h"
#include "ui/list/tag_drop_shelf.h"

namespace tide::ui {
namespace {

// How the text of a search was understood, for when it finds nothing.
struct SearchReading {
    bool searching = false;
    bool emptySaved = false;  // A saved search with nothing left to look for.
    core::SearchQuery parsed;

    bool usesNames() const {
        return !parsed.filters.feedName.isEmpty() || !parsed.filters.folderName.isEmpty()
            || !parsed.filters.tagName.isEmpty();
    }
    // Running it without the part that was not understood would show, and let "mark all read"
    // cover, far more than was asked.
    bool matchesNothing() const {
        return emptySaved || !parsed.unresolved.isEmpty() || !parsed.ambiguous.isEmpty();
    }
};

// No feed has this id.
constexpr qint64 kNoSuchFeed = -1;

QString quoted(const QString& text) {
    return QStringLiteral("\u201c%1\u201d").arg(text);
}

// The words of a match expression made by core::toFtsMatch: quoted strings, those after a bare
// NOT being the ones left out.
void readTerms(const QString& match, QStringList* wanted, QStringList* unwanted) {
    bool negated = false;
    for (qsizetype i = 0; i < match.size(); ++i) {
        if (match.at(i) != u'"') {
            if (QStringView(match).mid(i).startsWith(u"NOT ")) negated = true;
            continue;
        }
        QString term;
        for (++i; i < match.size(); ++i) {
            if (match.at(i) == u'"') {
                if (i + 1 >= match.size() || match.at(i + 1) != u'"') break;
                ++i;
            }
            term += match.at(i);
        }
        (negated ? unwanted : wanted)->append(quoted(term));
    }
}

bool sameQuery(const ListQuery& a, const ListQuery& b) {
    return a.scope.kind == b.scope.kind && a.scope.id == b.scope.id
        && a.scope.recursive == b.scope.recursive && a.scope.searchQuery == b.scope.searchQuery
        && a.filter == b.filter && a.sort == b.sort && a.collapseDuplicates == b.collapseDuplicates
        && a.duplicateWindowHours == b.duplicateWindowHours;
}

}  // namespace

struct ArticlePane::Private {
    AppContext context;
    ArticlePage page;
    QString searchText;
    SortOrder sortOrder = SortOrder::PublishedDesc;
    // Until the reader picks an order, a search puts the best matches first.
    bool orderChosen = false;
    bool byRelevance = false;
    SearchReading reading;
    // Where the list was before the search that is in the field.
    std::optional<ListBookmark> browsing;
    ListStyle listStyle = ListStyle::Summary;
    int activeTab = 0;  // 0 = All, 1 = Unread, 2 = Starred.

    QWidget* headerBar = nullptr;
    IconButton* backBtn = nullptr;
    QLabel* titleLabel = nullptr;
    QPushButton* editBtn = nullptr;

    TabStrip* tabs = nullptr;
    SearchField* search = nullptr;
    IconButton* saveSearchBtn = nullptr;

    QStackedWidget* bodyStack = nullptr;
    StateView* stateView = nullptr;
    QWidget* listContainer = nullptr;

    ListCatalog* catalog = nullptr;
    ThumbnailStore* thumbnails = nullptr;
    ArticleListModel* model = nullptr;
    ArticleDelegate* delegate = nullptr;
    ArticleListView* view = nullptr;
    RoundButton* markAllBtn = nullptr;
    TagDropShelf* dropShelf = nullptr;
    bool draggingPost = false;
    Toast* toast = nullptr;
    TagPicker* tagPicker = nullptr;
    QHash<QUrl, QVector<ThumbnailStore::Done>> pendingThumbs;

    void openTagPicker(qint64 articleId, const QPoint& globalPos, QWidget* owner) {
        if (context.engine == nullptr || context.articleActions == nullptr) return;
        if (tagPicker == nullptr) {
            tagPicker = new TagPicker(*context.engine, *context.articleActions, context.theme,
                                      owner);
        }
        tagPicker->openFor(articleId, globalPos);
    }

    ListQuery buildQuery(SearchReading* reading = nullptr) const {
        ListQuery q;
        q.scope = page.scope;
        q.sort = sortOrder;
        if (context.settings != nullptr) {
            q.collapseDuplicates =
                context.settings->value(QStringLiteral("reading.collapse_duplicates")).toBool();
            q.duplicateWindowHours =
                context.settings->value(QStringLiteral("reading.duplicate_window_hours")).toInt();
        }
        if (activeTab == 1) q.filter.unreadOnly = true;
        if (activeTab == 2) q.filter.starredOnly = true;

        core::SearchParseContext pctx;
        pctx.now = QDateTime::currentSecsSinceEpoch();
        pctx.zone = QTimeZone::systemTimeZone();
        pctx.resolver = catalog;

        SearchReading read;
        QString typed = searchText;
        // A saved search's page holds the text as it was saved, and what is typed narrows it. One
        // with nothing left to look for, or that names a feed or tag that is gone, keeps its own
        // scope, which finds nothing: showing far more than was asked, with "mark all read"
        // beside it, would be worse.
        bool savedFails = false;
        if (page.scope.kind == Scope::Kind::Search) {
            const core::SearchQuery saved = core::parseSearchQuery(page.scope.searchQuery, pctx);
            read.searching = true;
            read.emptySaved = saved.isEmpty();
            // A typed filter of the same kind must not replace one of the saved search's that
            // no longer resolves.
            savedFails = !saved.unresolved.isEmpty() || !saved.ambiguous.isEmpty();
            if (savedFails) read.parsed = saved;
            if (!savedFails && !read.emptySaved) {
                q.scope = Scope::all();
                typed = page.scope.searchQuery + QLatin1Char(' ') + searchText;
            }
        }

        const QString trimmed = typed.trimmed();
        if (!trimmed.isEmpty()) {
            read.searching = true;
            const core::SearchQuery parsed = core::parseSearchQuery(trimmed, pctx);
            if (!savedFails) read.parsed = parsed;

            if (!parsed.matchExpression.isEmpty()) {
                q.filter.within = q.scope;
                q.scope = Scope::search(parsed.matchExpression);
                if (parsed.sortRelevance && (byRelevance || !orderChosen)) {
                    q.sort = SortOrder::RelevanceAsc;
                }
            }
            q.filter.excludedMatch = parsed.excludedMatch();
            q.filter.literals = parsed.literalTerms;
            if (parsed.filters.isUnread) {
                if (*parsed.filters.isUnread) q.filter.unreadOnly = true;
                else q.filter.readOnly = true;
            }
            if (parsed.filters.isStarred && *parsed.filters.isStarred) q.filter.starredOnly = true;
            if (parsed.filters.hasNote && *parsed.filters.hasNote) q.filter.notedOnly = true;
            if (parsed.filters.feedId) q.filter.feedId = *parsed.filters.feedId;
            if (parsed.filters.folderId) q.filter.folderId = *parsed.filters.folderId;
            if (parsed.filters.tagId) q.filter.tagId = *parsed.filters.tagId;
            if (parsed.filters.after) q.filter.publishedAfter = *parsed.filters.after;
            if (parsed.filters.before) q.filter.publishedBefore = *parsed.filters.before;
        }
        if (read.matchesNothing()) q.filter.feedId = kNoSuchFeed;
        if (reading != nullptr) *reading = read;
        return q;
    }

    // What a count, "mark all read" or an export runs: the list's query, with today's start,
    // which the model otherwise adds itself.
    ListQuery actionQuery() {
        ListQuery q = buildQuery();
        q.filter.todayStart = model != nullptr ? model->todayStart()
                                               : services::Library::todayStart();
        return q;
    }

    // "Unread (12)": what that tab would list, counted a moment after things stop changing.
    QTimer unreadTimer;
    quint64 unreadRequest = 0;

    void countUnread() {
        if (context.engine == nullptr || tabs == nullptr) return;
        ListQuery q = actionQuery();
        q.filter.unreadOnly = true;
        if (activeTab == 2) q.filter.starredOnly = false;
        const quint64 request = ++unreadRequest;
        context.engine
            ->submit(storage::StoragePriority::Interactive,
                     [scope = q.scope, filter = q.filter](storage::StorageContext& storage) {
                         int count = -1;
                         if (storage::ArticleRepository(storage.db).count(scope, filter, &count)) {
                             count = -1;
                         }
                         return count;
                     })
            .then(tabs, [this, request](int count) {
                if (request != unreadRequest) return;
                tabs->setTabText(1, count > 0 ? ArticlePane::tr("Unread (%1)").arg(count)
                                              : ArticlePane::tr("Unread"));
            });
    }

    void updateQuery() {
        unreadTimer.start();
        if (model == nullptr) return;
        model->setQuery(buildQuery(&reading));
        updateStateView();
    }

    // For a change the reader did not make to the list itself: they stay where they were.
    void updateQueryKeepingPlace() {
        if (model == nullptr) return;
        SearchReading read;
        const ListQuery query = buildQuery(&read);
        reading = read;
        if (sameQuery(query, model->query())) {
            updateStateView();
            return;
        }
        const std::optional<ListBookmark> place = view->bookmark();
        unreadTimer.start();
        model->setQuery(query);
        if (place) view->returnTo(*place);
        updateStateView();
    }

    void forgetPlaces() {
        browsing.reset();
        if (view != nullptr) view->forgetBookmark();
    }

    QString whyNothing() const {
        QStringList lines;
        if (reading.emptySaved) lines << tr("This saved search has nothing to search for.");
        const auto kindName = [](core::SearchNameKind kind) {
            switch (kind) {
                case core::SearchNameKind::Feed: return tr("feed");
                case core::SearchNameKind::Folder: return tr("folder");
                case core::SearchNameKind::Tag: break;
            }
            return tr("tag");
        };
        for (const core::SearchNameIssue& issue : reading.parsed.unresolved) {
            lines << tr("There is no %1 called %2.").arg(kindName(issue.kind), quoted(issue.name));
        }
        for (const core::SearchNameIssue& issue : reading.parsed.ambiguous) {
            QStringList names;
            for (const qint64 id : issue.candidates.mid(0, 4)) {
                names << quoted(catalog->nameOf(issue.kind, id));
            }
            if (issue.candidates.size() > 4) names << QStringLiteral("\u2026");
            lines << tr("%1 fits more than one %2 (%3). Type more of the name.")
                         .arg(quoted(issue.name), kindName(issue.kind),
                              names.join(QStringLiteral(", ")));
        }
        return lines.join(QLatin1Char('\n'));
    }

    // The search as it was understood, one part after the other.
    QString howItWasRead() const {
        const core::SearchFilters& filters = reading.parsed.filters;
        QStringList wanted;
        QStringList unwanted;
        readTerms(reading.parsed.matchExpression, &wanted, &unwanted);
        for (const QString& term : reading.parsed.excludedTerms) unwanted << quoted(term);

        QStringList parts;
        if (!wanted.isEmpty()) parts << tr("words %1").arg(wanted.join(QStringLiteral(", ")));
        if (!unwanted.isEmpty()) {
            parts << tr("without %1").arg(unwanted.join(QStringLiteral(", ")));
        }
        const auto named = [this](core::SearchNameKind kind, qint64 id) {
            return quoted(catalog->nameOf(kind, id));
        };
        if (filters.feedId) {
            parts << tr("in feed %1").arg(named(core::SearchNameKind::Feed, *filters.feedId));
        }
        if (filters.folderId) {
            parts << tr("in folder %1").arg(named(core::SearchNameKind::Folder, *filters.folderId));
        }
        if (filters.tagId) {
            parts << tr("tagged %1").arg(named(core::SearchNameKind::Tag, *filters.tagId));
        }
        if (filters.isUnread) parts << (*filters.isUnread ? tr("unread") : tr("read"));
        if (filters.isStarred) parts << tr("starred");
        if (filters.hasNote) parts << tr("with a note");
        const auto day = [](qint64 at) {
            return QLocale().toString(QDateTime::fromSecsSinceEpoch(at).date(),
                                      QLocale::ShortFormat);
        };
        if (filters.after) parts << tr("published from %1").arg(day(*filters.after));
        if (filters.before) parts << tr("published before %1").arg(day(*filters.before));
        if (activeTab == 1) parts << tr("in the Unread tab");
        if (activeTab == 2) parts << tr("in the Starred tab");
        if (parts.isEmpty()) return {};
        return tr("Searched for: %1").arg(parts.join(QStringLiteral(" \u00b7 ")));
    }

    void updateStateView() {
        if (model == nullptr || stateView == nullptr || bodyStack == nullptr) return;
        switch (model->state()) {
            case ArticleListModel::State::Idle:
            case ArticleListModel::State::Loading:
                if (model->isEmpty()) {
                    stateView->setState(StateView::State::Loading, tr("Loading posts..."));
                    bodyStack->setCurrentWidget(stateView);
                    return;
                }
                break;
            case ArticleListModel::State::Failed:
                // A saved search that finds nothing on purpose says why, not how it failed.
                if (reading.matchesNothing()) {
                    showEmpty();
                    bodyStack->setCurrentWidget(stateView);
                    return;
                }
                stateView->setState(StateView::State::Error, tr("Could not load posts"),
                                    model->error(), tr("Retry"));
                bodyStack->setCurrentWidget(stateView);
                return;
            case ArticleListModel::State::Ready:
                if (model->isEmpty()) {
                    showEmpty();
                    bodyStack->setCurrentWidget(stateView);
                    return;
                }
                break;
        }
        bodyStack->setCurrentWidget(listContainer);
    }

    void showEmpty() {
        if (reading.searching) {
            // Names cannot be judged before they have been read.
            if (reading.usesNames() && !catalog->isLoaded()) {
                stateView->setState(StateView::State::Loading, tr("Loading posts..."));
                return;
            }
            stateView->setState(StateView::State::Empty, tr("No matching posts"),
                                reading.matchesNothing() ? whyNothing() : howItWasRead());
            return;
        }
        const QString heading = activeTab == 1
                                    ? tr("All caught up")
                                    : (activeTab == 2 ? tr("No starred posts") : tr("No posts yet"));
        if (catalog->isLoaded() && !catalog->hasFeeds()) {
            stateView->setState(StateView::State::Empty, heading,
                                tr("Add a feed, or import your subscriptions from an OPML file."),
                                tr("Add feed"), tr("Import OPML"));
            return;
        }
        stateView->setState(StateView::State::Empty, heading);
    }

    void placeMarkAllButton() {
        if (markAllBtn == nullptr || listContainer == nullptr) return;
        const QSize sz = markAllBtn->sizeHint();
        markAllBtn->setGeometry(listContainer->width() - sz.width() - 16,
                                listContainer->height() - sz.height() - 16, sz.width(),
                                sz.height());
    }

    // Along the bottom of the list, over the button, for as long as a post is being dragged.
    void placeDropShelf() {
        if (dropShelf == nullptr) return;
        const bool shown = draggingPost && dropShelf->count() > 0;
        if (shown) {
            const int height =
                dropShelf->heightFor(listContainer->width(), listContainer->height() * 2 / 5);
            dropShelf->setGeometry(0, listContainer->height() - height, listContainer->width(),
                                   height);
            dropShelf->raise();
        }
        dropShelf->setVisible(shown);
    }
};

ArticlePane::ArticlePane(const AppContext& context, QWidget* parent)
    : QWidget(parent), d_(std::make_unique<Private>()) {
    d_->context = context;
    setObjectName(QStringLiteral("articlePane"));
    setAccessibleName(tr("Article list"));

    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(0, 0, 0, 0);
    root->setSpacing(0);

    // Optional feed/folder drill-down header (hidden on Home).
    d_->headerBar = new QWidget(this);
    auto* headerLayout = new QHBoxLayout(d_->headerBar);
    headerLayout->setContentsMargins(8, 8, 8, 4);
    headerLayout->setSpacing(6);
    d_->backBtn = new IconButton(Icon::Back, tr("Back"), context.theme, d_->headerBar);
    d_->titleLabel = new QLabel(d_->headerBar);
    QFont titleFont = d_->titleLabel->font();
    titleFont.setWeight(QFont::DemiBold);
    d_->titleLabel->setFont(titleFont);
    d_->editBtn = new QPushButton(tr("Edit"), d_->headerBar);
    d_->editBtn->setFlat(true);
    d_->editBtn->setAutoDefault(false);
    headerLayout->addWidget(d_->backBtn);
    headerLayout->addWidget(d_->titleLabel, 1);
    headerLayout->addWidget(d_->editBtn);
    d_->headerBar->setVisible(false);
    root->addWidget(d_->headerBar);

    connect(d_->backBtn, &QAbstractButton::clicked, this, &ArticlePane::backRequested);
    connect(d_->editBtn, &QPushButton::clicked, this,
            [this] { emit editRequested(d_->page.scope); });

    // Tabs: All posts | Unread | Starred.
    d_->tabs = new TabStrip(context.theme, this);
    d_->tabs->setObjectName(QStringLiteral("articlePane.tabs"));
    d_->tabs->addTab(tr("All posts"));
    d_->tabs->addTab(tr("Unread"));
    d_->tabs->addTab(tr("Starred"));
    root->addWidget(d_->tabs);

    d_->unreadTimer.setSingleShot(true);
    d_->unreadTimer.setInterval(150);
    connect(&d_->unreadTimer, &QTimer::timeout, this, [this] { d_->countUnread(); });
    if (context.engine != nullptr) {
        const auto recount = [this] { d_->unreadTimer.start(); };
        const storage::StorageSignals* changes = context.engine->storageSignals();
        connect(changes, &storage::StorageSignals::articlesInserted, this, recount);
        connect(changes, &storage::StorageSignals::articlesChanged, this, recount);
        connect(changes, &storage::StorageSignals::articlesRemoved, this, recount);
    }

    auto* status = new RefreshIndicator(context.scheduler, context.theme, this);
    status->showLastCheck();
    if (context.engine != nullptr) status->readLastCheck(*context.engine);
    root->addWidget(status);

    // Search field + Save Search button.
    auto* searchBar = new QWidget(this);
    auto* searchLayout = new QHBoxLayout(searchBar);
    searchLayout->setContentsMargins(8, 6, 8, 6);
    searchLayout->setSpacing(4);
    d_->search = new SearchField(tr("Search posts..."), context.theme, searchBar);
    d_->search->setObjectName(QStringLiteral("articlePane.search"));
    d_->search->setAccessibleName(tr("Search posts"));
    d_->saveSearchBtn =
        new IconButton(Icon::Bell, tr("Save search / alert"), context.theme, searchBar);
    d_->saveSearchBtn->setVisible(false);
    searchLayout->addWidget(d_->search, 1);
    searchLayout->addWidget(d_->saveSearchBtn);
    root->addWidget(searchBar);

    d_->bodyStack = new QStackedWidget(this);
    d_->stateView = new StateView(context.theme, d_->bodyStack);
    d_->bodyStack->addWidget(d_->stateView);

    d_->listContainer = new QWidget(d_->bodyStack);
    d_->listContainer->installEventFilter(this);
    auto* listLayout = new QVBoxLayout(d_->listContainer);
    listLayout->setContentsMargins(0, 0, 0, 0);
    listLayout->setSpacing(0);

    if (context.engine != nullptr) {
        d_->catalog = new ListCatalog(*context.engine, this);
        d_->thumbnails = new ThumbnailStore(this);
        if (context.imageCache != nullptr) {
            connect(context.imageCache, &services::ImageCache::imageReady, this,
                    [this](const QUrl& url, const QByteArray& bytes) {
                        const auto waiters = d_->pendingThumbs.take(url);
                        for (const auto& cb : waiters) cb(bytes);
                    });
            connect(context.imageCache, &services::ImageCache::imageFailed, this,
                    [this](const QUrl& url) {
                        const auto waiters = d_->pendingThumbs.take(url);
                        for (const auto& cb : waiters) cb({});
                    });
            d_->thumbnails->setFetcher([this](const QUrl& url, ThumbnailStore::Done done) {
                d_->pendingThumbs[url].append(std::move(done));
                d_->context.imageCache->request(url, services::ImageRequest::Automatic);
            });
        }
        d_->model = new ArticleListModel(*context.engine, this);
        connect(d_->model, &ArticleListModel::dayChanged, this,
                [this] { d_->unreadTimer.start(); });
        d_->delegate = new ArticleDelegate(context.theme, d_->catalog, d_->thumbnails, this);
        d_->view = new ArticleListView(*d_->model, *d_->delegate, context.theme, d_->listContainer);
        d_->view->setObjectName(QStringLiteral("articlePane.list"));
        d_->view->setAccessibleName(tr("Articles"));
        listLayout->addWidget(d_->view);

        d_->markAllBtn =
            new RoundButton(Icon::Check, tr("Mark all read"), context.theme, d_->listContainer);
        d_->markAllBtn->setObjectName(QStringLiteral("articlePane.markAllRead"));
        d_->markAllBtn->raise();
        connect(d_->markAllBtn, &QAbstractButton::clicked, this, &ArticlePane::markAllRead);

        if (context.articleActions != nullptr) {
            d_->dropShelf = new TagDropShelf(*context.engine, context.theme, d_->listContainer);
            d_->dropShelf->setObjectName(QStringLiteral("articlePane.tagShelf"));
            d_->dropShelf->hide();
            connect(context.engine->storageSignals(), &storage::StorageSignals::feedsChanged,
                    d_->dropShelf, &TagDropShelf::reload);
            connect(d_->dropShelf, &TagDropShelf::loaded, this,
                    [this] { d_->placeDropShelf(); });
            connect(d_->view, &ArticleListView::dragStarted, this, [this] {
                d_->draggingPost = true;
                d_->placeDropShelf();
            });
            connect(d_->view, &ArticleListView::dragEnded, this, [this] {
                d_->draggingPost = false;
                d_->placeDropShelf();
            });
            connect(d_->dropShelf, &TagDropShelf::articlesDropped, this,
                    [this](const QVector<qint64>& ids, qint64 tagId, const QString& name) {
                        d_->context.articleActions->addTag(ids, tagId);
                        if (d_->toast != nullptr) {
                            d_->toast->showMessage(tr("Tagged \u201c%1\u201d.").arg(name));
                        }
                    });
        }

        // Display options menu on the sticky header button.
        connect(d_->view->optionsButton(), &QAbstractButton::clicked, this, [this] {
            const std::unique_ptr<QMenu> menu = buildOptionsMenu();
            menu->exec(d_->view->optionsButton()->mapToGlobal(
                QPoint(0, d_->view->optionsButton()->height())));
        });

        connect(d_->catalog, &ListCatalog::changed, this, [this] {
            if (d_->reading.usesNames()) d_->updateQueryKeepingPlace();
            else d_->updateStateView();
        });

        connect(d_->model, &ArticleListModel::stateChanged, this,
                [this] { d_->updateStateView(); });
        connect(d_->model, &QAbstractItemModel::rowsInserted, this,
                [this] { d_->updateStateView(); });
        connect(d_->model, &QAbstractItemModel::rowsRemoved, this,
                [this] { d_->updateStateView(); });
        connect(d_->model, &QAbstractItemModel::modelReset, this,
                [this] { d_->updateStateView(); });
        connect(d_->stateView, &StateView::actionTriggered, this, [this] {
            if (d_->stateView->state() == StateView::State::Error) d_->model->reload();
            else emit addFeedRequested();
        });
        connect(d_->stateView, &StateView::secondActionTriggered, this,
                &ArticlePane::importOpmlRequested);

        connect(d_->view, &ArticleListView::articleOpened, this, [this](qint64 articleId) {
            if (d_->context.articleActions != nullptr) {
                d_->context.articleActions->markOpened(articleId);
            }
            emit articleActivated(articleId);
        });

        // The tag rows are on another page, so a post cannot be dragged onto one.
        connect(d_->view, &ArticleListView::menuRequested, this,
                [this](qint64 articleId, const QPoint& globalPos) {
                    if (d_->context.articleActions == nullptr) return;
                    QMenu menu(this);
                    QAction* tags = menu.addAction(tr("Tags..."));
                    tags->setObjectName(QStringLiteral("article.tags"));
                    connect(tags, &QAction::triggered, this, [this, articleId, globalPos] {
                        d_->openTagPicker(articleId, globalPos, this);
                    });
                    menu.exec(globalPos);
                });

        connect(d_->view, &ArticleListView::actionTriggered, this,
                [this](qint64 articleId, RowAction action, const QPoint& globalPos) {
                    if (action == RowAction::Duplicates) {
                        d_->model->toggleDuplicates(articleId);
                        return;
                    }
                    if (action == RowAction::Star && d_->context.articleActions != nullptr) {
                        d_->context.articleActions->toggleStar(articleId);
                    } else if (action == RowAction::MarkRead
                               && d_->context.articleActions != nullptr) {
                        d_->context.articleActions->toggleRead(articleId);
                    } else if (action == RowAction::Tag) {
                        d_->openTagPicker(articleId, globalPos, this);
                    } else if (action == RowAction::Listen && d_->context.tts != nullptr
                               && d_->context.engine != nullptr) {
                        d_->context.engine
                            ->submit(storage::StoragePriority::Interactive,
                                     [articleId](storage::StorageContext& ctx) {
                                         ArticleDetail detail;
                                         bool found = false;
                                         storage::ArticleRepository(ctx.db).detail(articleId,
                                                                                   &detail, &found);
                                         return found ? std::optional<ArticleDetail>(detail)
                                                      : std::nullopt;
                                     })
                            .then(this, [this](const std::optional<ArticleDetail>& detail) {
                                if (detail && d_->context.tts != nullptr
                                    && !d_->context.tts->play(detail->id, detail->title,
                                                              detail->contentText)
                                    && d_->toast != nullptr) {
                                    d_->toast->showMessage(
                                        tr("This post has no text to read aloud."));
                                }
                            });
                    } else if (action == RowAction::Share && d_->context.engine != nullptr) {
                        QMenu menu(this);
                        QAction* copyLink = menu.addAction(tr("Copy link"));
                        connect(copyLink, &QAction::triggered, this, [this, articleId] {
                            d_->context.engine
                                ->submit(storage::StoragePriority::Interactive,
                                         [articleId](storage::StorageContext& ctx) {
                                             ArticleDetail detail;
                                             bool found = false;
                                             storage::ArticleRepository(ctx.db).detail(
                                                 articleId, &detail, &found);
                                             return found ? detail.url : QString();
                                         })
                                .then(this, [this](const QString& url) {
                                    if (!url.isEmpty() && QGuiApplication::clipboard() != nullptr) {
                                        QGuiApplication::clipboard()->setText(url);
                                        if (d_->toast != nullptr) {
                                            d_->toast->showMessage(tr("Link copied."));
                                        }
                                    }
                                });
                        });
                        if (d_->context.outbox != nullptr) {
                            const auto targets = d_->context.outbox->targets();
                            if (!targets.isEmpty()) menu.addSeparator();
                            for (const auto& t : targets) {
                                QAction* send = menu.addAction(tr("Send to %1").arg(t.name));
                                connect(send, &QAction::triggered, this,
                                        [this, id = t.id, articleId] {
                                            d_->context.outbox->enqueueArticle(id, articleId);
                                            if (d_->toast != nullptr) {
                                                d_->toast->showMessage(tr("Queued for delivery."));
                                            }
                                        });
                            }
                        }
                        menu.exec(globalPos);
                    }
                });
    }

    d_->bodyStack->addWidget(d_->listContainer);
    root->addWidget(d_->bodyStack, 1);

    // Undo toast over the bottom of the pane.
    d_->toast = new Toast(context.theme, this);
    if (context.articleActions != nullptr) {
        connect(context.articleActions, &services::ArticleActions::undoAvailable, this,
                [this](const QString& text, int, int msLeft) {
                    d_->toast->showMessage(text, tr("Undo"), msLeft, true);
                });
        connect(context.articleActions, &services::ArticleActions::undoEnded, d_->toast,
                &Toast::dismiss);
        connect(d_->toast, &Toast::actionTriggered, context.articleActions,
                &services::ArticleActions::undo);
    }

    connect(d_->tabs, &TabStrip::currentChanged, this, [this](int idx) {
        d_->activeTab = idx;
        d_->forgetPlaces();
        d_->updateQuery();
    });
    connect(d_->search, &SearchField::searchChanged, this, [this](const QString& text) {
        const bool wasSearching = !d_->searchText.trimmed().isEmpty();
        const bool searching = !text.trimmed().isEmpty();
        if (d_->view != nullptr) {
            if (!wasSearching && searching) d_->browsing = d_->view->bookmark();
            d_->view->forgetBookmark();
        }
        d_->searchText = text;
        d_->saveSearchBtn->setVisible(searching && d_->context.engine != nullptr);
        d_->updateQuery();
        // Leaving a search goes back to where the reader was before it.
        if (!searching && d_->browsing) {
            d_->view->returnTo(*d_->browsing);
            d_->browsing.reset();
        }
    });
    connect(d_->saveSearchBtn, &QAbstractButton::clicked, this, [this] {
        if (d_->context.engine == nullptr || d_->searchText.trimmed().isEmpty()) return;
        bool ok = false;
        const QString name = QInputDialog::getText(
            this, tr("Save search"), tr("Name:"), QLineEdit::Normal, d_->searchText.trimmed(), &ok);
        if (!ok || name.trimmed().isEmpty()) return;
        storage::SavedSearch ss;
        ss.name = name.trimmed();
        ss.query = d_->searchText.trimmed();
        ss.notify = true;
        ss.createdAt = QDateTime::currentSecsSinceEpoch();
        d_->context.engine
            ->submit(storage::StoragePriority::Interactive,
                     [ss](storage::StorageContext& ctx) {
                         qint64 id = 0;
                         return !storage::SavedSearchRepository(ctx.db).insert(ss, &id).has_value();
                     })
            .then(this, [this](bool saved) {
                if (d_->toast != nullptr) {
                    d_->toast->showMessage(saved ? tr("Saved search created.")
                                                 : tr("Could not save search."));
                }
            });
    });

    if (context.settings != nullptr) {
        connect(context.settings, &services::SettingsStore::settingChanged, this,
                [this](const QString& key) {
                    if (key == QLatin1String("reading.collapse_duplicates")
                        || key == QLatin1String("reading.duplicate_window_hours")) {
                        d_->updateQueryKeepingPlace();
                    }
                });
    }
}

ArticlePane::~ArticlePane() = default;

void ArticlePane::showPage(const ArticlePage& page) {
    d_->forgetPlaces();
    d_->page = page;
    d_->headerBar->setVisible(page.canGoBack || !page.title.isEmpty());
    d_->backBtn->setVisible(page.canGoBack);
    d_->titleLabel->setText(page.title);
    d_->editBtn->setVisible(page.canEdit);
    d_->updateQuery();
    d_->placeMarkAllButton();
}

std::unique_ptr<QMenu> ArticlePane::buildOptionsMenu() {
    auto menu = std::make_unique<QMenu>(this);
    auto* styleGroup = new QActionGroup(menu.get());
    auto addStyle = [&](const QString& label, ListStyle st) {
        QAction* a = menu->addAction(label);
        a->setCheckable(true);
        a->setChecked(d_->listStyle == st);
        styleGroup->addAction(a);
        connect(a, &QAction::triggered, this, [this, st] {
            d_->listStyle = st;
            if (d_->view != nullptr) d_->view->setListStyle(st);
        });
    };
    addStyle(tr("Summary"), ListStyle::Summary);
    addStyle(tr("Title only"), ListStyle::Title);
    addStyle(tr("Cards"), ListStyle::Cards);

    menu->addSeparator();
    const bool canRank = d_->reading.searching && !d_->reading.parsed.matchExpression.isEmpty();
    const bool ranked = d_->model != nullptr
                     && d_->model->query().sort == SortOrder::RelevanceAsc;
    auto* sortGroup = new QActionGroup(menu.get());
    const auto addSort = [&](const QString& name, const QString& label, bool checked,
                             std::function<void()> choose) {
        QAction* a = menu->addAction(label);
        a->setObjectName(name);
        a->setCheckable(true);
        a->setChecked(checked);
        sortGroup->addAction(a);
        connect(a, &QAction::triggered, this, [this, choose = std::move(choose)] {
            d_->orderChosen = true;
            choose();
            d_->forgetPlaces();
            d_->updateQuery();
        });
        return a;
    };
    // Only words can be ranked. A very common word is ranked among the newest matches only.
    addSort(QStringLiteral("sort.relevance"),
            tr("Relevance (ranks the newest %1 matches)")
                .arg(QLocale().toString(storage::kRankedMatches)),
            ranked, [this] { d_->byRelevance = true; })
        ->setEnabled(canRank);
    addSort(QStringLiteral("sort.newest"), tr("Newest first"),
            !ranked && d_->sortOrder == SortOrder::PublishedDesc, [this] {
                d_->byRelevance = false;
                d_->sortOrder = SortOrder::PublishedDesc;
            });
    addSort(QStringLiteral("sort.oldest"), tr("Oldest first"),
            !ranked && d_->sortOrder == SortOrder::PublishedAsc, [this] {
                d_->byRelevance = false;
                d_->sortOrder = SortOrder::PublishedAsc;
            });

    menu->addSeparator();
    QAction* exportCsv = menu->addAction(tr("Export view to CSV..."));
    connect(exportCsv, &QAction::triggered, this, [this] {
        const QString path = QFileDialog::getSaveFileName(
            this, tr("Export articles to CSV"), QStringLiteral("tide-articles.csv"),
            tr("CSV Files (*.csv)"));
        if (path.isEmpty() || d_->context.engine == nullptr) return;
        const ListQuery q = d_->actionQuery();
        services::exportScopeToCsv(*d_->context.engine, q.scope, q.filter, path)
            .then(this, [this](const services::CsvExportResult& r) {
                if (d_->toast != nullptr) {
                    d_->toast->showMessage(
                        r.ok ? tr("Exported %1 post(s) to CSV.").arg(r.rowsWritten) : r.error);
                }
            });
    });
    return menu;
}

std::optional<qint64> ArticlePane::currentArticleId() const {
    return d_->view != nullptr ? d_->view->currentArticleId() : std::nullopt;
}

void ArticlePane::selectNext() {
    if (d_->view != nullptr) d_->view->openNext();
}

void ArticlePane::selectPrevious() {
    if (d_->view != nullptr) d_->view->openPrevious();
}

void ArticlePane::focusSearch() {
    if (d_->search != nullptr) {
        d_->search->setFocus();
        d_->search->selectAll();
    }
}

const ArticlePage& ArticlePane::page() const { return d_->page; }

void ArticlePane::markAllRead() {
    if (d_->context.articleActions == nullptr) return;
    const ListQuery q = d_->actionQuery();
    d_->context.articleActions->markScopeRead(q.scope, q.filter);
}

void ArticlePane::resizeEvent(QResizeEvent* event) {
    QWidget::resizeEvent(event);
    d_->placeMarkAllButton();
}

bool ArticlePane::eventFilter(QObject* watched, QEvent* event) {
    if (watched == d_->listContainer && event->type() == QEvent::Resize) {
        d_->placeMarkAllButton();
        d_->placeDropShelf();
    }
    return QWidget::eventFilter(watched, event);
}

}  // namespace tide::ui
