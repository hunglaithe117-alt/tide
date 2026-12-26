// T5.3: searches typed into the list over 1 000 known posts, what the excerpt may mark, and a
// saved search after a restart.
#include <catch2/catch_test_macros.hpp>

#include <QDateTime>
#include <QDialog>
#include <QImage>
#include <QListWidget>
#include <QSet>
#include <QTemporaryDir>
#include <QTest>

#include <functional>

#include "storage/repositories/transaction.h"
#include "services/article_actions.h"
#include "services/library.h"
#include "storage/repositories/saved_search_repository.h"
#include "ui/app_context.h"
#include "ui/article_pane.h"
#include "ui/list/article_list_model.h"
#include "ui/list/article_list_view.h"
#include "ui/reader/article_browser.h"
#include "ui/reader_pane.h"
#include "ui/shell/feeds_list_page.h"
#include "ui/ui_test_support.h"
#include "ui/widgets/search_field.h"
#include "ui/widgets/tab_strip.h"

using namespace tide;
using test::addArticle;
using test::addFeed;
using test::addTag;
using test::settle;
using test::waitUntil;
using Model = ui::ArticleListModel;

namespace {

constexpr int kPosts = 1000;
// Ages in days. None is near seven, so that "after:7d" does not depend on the time of day.
constexpr int kAges[] = {0, 1, 2, 3, 14, 20, 30};

qint64 noonToday() {
    return QDateTime(QDate::currentDate(), QTime(12, 0)).toSecsSinceEpoch();
}

bool mentionsCpp(int i) { return i % 10 == 0; }
bool mentionsCsharp(int i) { return i % 10 == 2; }
bool mentionsCrypto(int i) { return i % 7 == 0; }
bool isRecent(int i) { return kAges[i % 7] <= 3; }
bool isUnread(int i) { return i % 3 != 0; }
bool isLwn(int i) { return i % 4 == 0; }
bool isTagged(int i) { return i % 25 == 0; }
bool isNoted(int i) { return i % 50 == 0; }

void seed(test::StorageFixture& storage) {
    const qint64 lwn = addFeed(storage, QStringLiteral("LWN"));
    const qint64 other = addFeed(storage, QStringLiteral("Other"));
    const qint64 release = addTag(storage, QStringLiteral("release"));
    const qint64 noon = noonToday();
    storage.run([&](storage::StorageContext& context) {
        storage::Transaction transaction(context.db, "seed");
        storage::ArticleRepository repository(context.db);
        const auto exec = [&](const QString& sql) {
            const QByteArray utf8 = sql.toUtf8();
            storage::Statement statement(context.db, utf8, "seed");
            bool row = false;
            test::StorageFixture::check(statement.step(&row));
        };
        for (int i = 0; i < kPosts; ++i) {
            storage::IngestArticle article;
            article.guid = article.hash = QString::number(i);
            article.title = QStringLiteral("Story %1").arg(i)
                            + (mentionsCpp(i)       ? QStringLiteral(" about C++")
                               // The index reads these two as the same word as "C++".
                               : i % 10 == 1        ? QStringLiteral(" about C")
                               : mentionsCsharp(i)  ? QStringLiteral(" about C#")
                                                    : QString());
            article.contentText = mentionsCrypto(i) ? QStringLiteral("plain words and crypto")
                                                    : QStringLiteral("plain words");
            article.publishedAt = noon - qint64{kAges[i % 7]} * 86400 - i;
            storage::UpsertOutcome outcome;
            test::StorageFixture::check(repository.upsert(isLwn(i) ? lwn : other, article,
                                                          noon, 0, &outcome));
            const QString id = QString::number(outcome.id);
            if (!isUnread(i)) exec(QStringLiteral("UPDATE article SET is_read = 1 WHERE id = ") + id);
            if (isNoted(i)) exec(QStringLiteral("UPDATE article SET note = 'mine' WHERE id = ") + id);
            if (isTagged(i)) {
                exec(QStringLiteral("INSERT INTO article_tag (article_id, tag_id) VALUES (%1, %2)")
                         .arg(id)
                         .arg(release));
            }
        }
        test::StorageFixture::check(transaction.commit());
        return true;
    });
}

struct World {
    test::StorageFixture storage;
    services::ArticleActions actions{storage.engine(), storage.settings()};

    ui::AppContext context() {
        ui::AppContext context;
        context.engine = &storage.engine();
        context.settings = &storage.settings();
        context.articleActions = &actions;
        return context;
    }
};

Model* modelOf(ui::ArticlePane& pane) { return pane.findChild<Model*>(); }

// Every row's post, through all pages, in list order.
QVector<ArticleListItem> everyRow(test::StorageFixture& storage, ui::ArticlePane& pane) {
    Model* model = modelOf(pane);
    waitUntil([&] { return model->state() == Model::State::Ready; });
    for (int guard = 0; guard < 20; ++guard) {
        settle(storage);
        if (!model->canFetchMore({})) break;
        model->fetchMore({});
        waitUntil([&] { return !model->isLoadingMore(); });
    }
    QVector<ArticleListItem> rows;
    for (int row = 0; row < model->rowCount(); ++row) {
        if (const ui::ArticleRow* article = model->articleAt(row)) rows.append(article->item);
    }
    return rows;
}

void search(ui::ArticlePane& pane, const QString& text) {
    auto* field = pane.findChild<ui::SearchField*>();
    field->setText(text);
    QTest::keyClick(field, Qt::Key_Return);
}

}  // namespace

TEST_CASE("searches over 1 000 posts return exactly the posts they describe",
          "[search_acceptance]") {
    World world;
    seed(world.storage);
    ui::ArticlePane pane(world.context());
    pane.resize(320, 600);
    pane.show();
    ui::ArticlePage page;
    page.scope = Scope::all();
    pane.showPage(page);
    REQUIRE(waitUntil([&] { return modelOf(pane)->state() == Model::State::Ready; }));
    settle(world.storage);

    const auto expect = [&](const QString& query, const std::function<bool(int)>& wanted) {
        INFO("query " << query.toStdString());
        search(pane, query);
        const QVector<ArticleListItem> rows = everyRow(world.storage, pane);
        QSet<int> found;
        for (const ArticleListItem& row : rows) found.insert(row.title.section(u' ', 1, 1).toInt());
        QSet<int> expected;
        for (int i = 0; i < kPosts; ++i) {
            if (wanted(i)) expected.insert(i);
        }
        CHECK(found.size() == rows.size());  // No row twice.
        CHECK(found == expected);
    };

    expect(QStringLiteral("\"C++\""), mentionsCpp);
    expect(QStringLiteral("c#"), mentionsCsharp);
    expect(QStringLiteral("after:7d"), isRecent);
    expect(QStringLiteral("is:unread"), isUnread);
    expect(QStringLiteral("feed:LWN"), isLwn);
    expect(QStringLiteral("tag:release"), isTagged);
    expect(QStringLiteral("has:note"), isNoted);
    expect(QStringLiteral("-crypto"), [](int i) { return !mentionsCrypto(i); });
    // Best matches first, over five pages.
    expect(QStringLiteral("plain"), [](int) { return true; });
    CHECK(modelOf(pane)->query().sort == SortOrder::RelevanceAsc);
    settle(world.storage);
}

TEST_CASE("only the matched words are marked; markup in a post stays text",
          "[search_acceptance]") {
    World world;
    const qint64 feed = addFeed(world.storage, QStringLiteral("News"));
    const QString title = QStringLiteral("<script>alert(1)</script> heading");
    test::ArticleSeed post;
    post.title = title;
    post.publishedAt = noonToday();
    post.text = QStringLiteral("say <b>this</b> & that, zebra");
    post.html = QStringLiteral("<p>say &lt;b&gt;this&lt;/b&gt; &amp; that, zebra</p>");
    addArticle(world.storage, feed, post);

    ui::ArticlePane pane(world.context());
    pane.resize(360, 400);
    pane.show();
    ui::ArticlePage page;
    page.scope = Scope::all();
    pane.showPage(page);
    auto* view = pane.findChild<ui::ArticleListView*>();
    const auto row = [&] {
        const Model* model = modelOf(pane);
        const QModelIndex index = model->index(model->nextArticle(-1, 1));
        return view->viewport()->grab(view->visualRect(index)).toImage();
    };
    REQUIRE(waitUntil([&] { return modelOf(pane)->rowCount() == 2; }));
    settle(world.storage);
    const QImage plain = row();

    // The word is in the body: it is marked there, and nothing else is.
    search(pane, QStringLiteral("zebra"));
    QVector<ArticleListItem> rows = everyRow(world.storage, pane);
    REQUIRE(rows.size() == 1);
    CHECK(rows.first().searchSnippet
          == QStringLiteral("say &lt;b&gt;this&lt;/b&gt; &amp; that, <b>zebra</b>"));

    // The word is in the title only: the excerpt reads exactly as it did before the search,
    // with the post's own "<b>" shown as characters.
    search(pane, QStringLiteral("heading"));
    rows = everyRow(world.storage, pane);
    REQUIRE(rows.size() == 1);
    CHECK_FALSE(rows.first().searchSnippet.contains(QStringLiteral("<b>")));
    view->clearSelection();
    view->setCurrentIndex({});
    REQUIRE(waitUntil([&] { return modelOf(pane)->rowCount() >= 1; }));
    settle(world.storage);
    CHECK(row() == plain);

    ui::ReaderPane reader(world.context());
    reader.resize(600, 400);
    reader.show();
    reader.showArticle(rows.first().id);
    const auto* browser = reader.findChild<ui::ArticleBrowser*>(QStringLiteral("reader.browser"));
    CHECK(waitUntil([&] { return browser->toPlainText().startsWith(title + u'\n'); }));
    settle(world.storage);
}

TEST_CASE("a saved search is listed after a restart and finds what is there now",
          "[search_acceptance]") {
    QTemporaryDir directory;
    const QString path = directory.filePath(QStringLiteral("tide.db"));
    {
        storage::StorageError error;
        auto db = storage::openMigrated(path, &error);
        REQUIRE(db.has_value());
        REQUIRE_FALSE(db->close().has_value());
    }
    const auto post = [](storage::StorageEngine& engine, const QString& title) {
        auto done = engine.submit(
            storage::StoragePriority::Interactive, [title](storage::StorageContext& context) {
                QVector<Feed> feeds;
                storage::FeedRepository repository(context.db);
                test::StorageFixture::check(repository.list(&feeds));
                qint64 feed = feeds.isEmpty() ? 0 : feeds.first().id;
                if (feed == 0) {
                    Feed added;
                    added.url = added.urlKey = QStringLiteral("https://news.example/feed");
                    added.title = QStringLiteral("News");
                    test::StorageFixture::check(repository.insert(added, &feed));
                }
                storage::IngestArticle article;
                article.guid = article.hash = article.title = title;
                article.publishedAt = 1'700'000'000;
                storage::UpsertOutcome outcome;
                test::StorageFixture::check(storage::ArticleRepository(context.db).upsert(
                    feed, article, article.publishedAt, 0, &outcome));
                context.deltas.inserted({outcome.id});
                return true;
            });
        done.waitForFinished();
    };

    // Saved from the list's search field, as the reader does it.
    {
        storage::StorageEngine engine(path);
        REQUIRE_FALSE(engine.start().has_value());
        post(engine, QStringLiteral("rust one"));
        ui::AppContext context;
        context.engine = &engine;
        ui::ArticlePane pane(context);
        pane.show();
        ui::ArticlePage page;
        page.scope = Scope::all();
        pane.showPage(page);
        search(pane, QStringLiteral("rust"));
        QAbstractButton* save = nullptr;
        for (QAbstractButton* button : pane.findChildren<QAbstractButton*>()) {
            if (button->accessibleName() == QStringLiteral("Save search / alert")) save = button;
        }
        REQUIRE(save != nullptr);
        REQUIRE(waitUntil([&] { return save->isVisible(); }));
        test::onNextDialog([](QWidget* dialog) { static_cast<QDialog*>(dialog)->accept(); });
        save->click();
        REQUIRE(waitUntil([&] {
            auto count = engine.submit(storage::StoragePriority::Interactive,
                                       [](storage::StorageContext& storage) {
                                           QVector<storage::SavedSearch> searches;
                                           storage::SavedSearchRepository(storage.db)
                                               .list(&searches);
                                           return searches.size();
                                       });
            count.waitForFinished();
            return count.result() == 1;
        }));
        engine.close();
    }

    storage::StorageEngine engine(path);
    REQUIRE_FALSE(engine.start().has_value());
    services::Library library(engine, nullptr);
    ui::AppContext context;
    context.engine = &engine;
    context.library = &library;
    ui::FeedsListPage feeds(context);
    feeds.resize(300, 500);
    feeds.show();
    ui::ArticlePane pane(context);
    pane.resize(320, 500);
    pane.show();
    QObject::connect(&feeds, &ui::FeedsListPage::pageSelected, &pane, &ui::ArticlePane::showPage);

    // It has its own section in the list of feeds, under "My folders".
    auto* list = feeds.findChild<QListWidget*>(QStringLiteral("feedsListPage.list"));
    feeds.findChild<ui::TabStrip*>()->setCurrentIndex(1);
    REQUIRE(waitUntil([&] {
        return !list->findItems(QStringLiteral("rust"), Qt::MatchExactly).isEmpty();
    }));
    CHECK_FALSE(list->findItems(QStringLiteral("Saved searches"), Qt::MatchExactly).isEmpty());

    emit list->itemClicked(list->findItems(QStringLiteral("rust"), Qt::MatchExactly).first());
    REQUIRE(waitUntil([&] { return modelOf(pane)->rowCount() == 2; }));
    post(engine, QStringLiteral("rust two"));
    post(engine, QStringLiteral("unrelated"));
    CHECK(waitUntil([&] { return modelOf(pane)->rowCount() == 3; }));
    QTest::qWait(100);
    CHECK(modelOf(pane)->rowCount() == 3);  // One heading and the two that match.
    engine.close();
}
