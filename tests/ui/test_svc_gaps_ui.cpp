// Listen without text, the unknown source kind notice, and the refresh indicator.
#include "core/ready_future.h"
#include <catch2/catch_test_macros.hpp>

#include <QLabel>
#include <QPromise>
#include <QSignalSpy>

#include <memory>

#include "net/http_fetcher.h"
#include "platform/interfaces/speech_bridge.h"
#include "services/fetch_scheduler.h"
#include "services/tts_controller.h"
#include "ui/dialogs/feed_diagnostics_dialog.h"
#include "ui/reader_pane.h"
#include "ui/ui_test_support.h"
#include "ui/widgets/buttons.h"
#include "ui/widgets/refresh_indicator.h"
#include "ui/widgets/toast.h"

namespace tide {
namespace {

using test::waitUntil;

// Speaks nothing.
class SilentSpeech final : public platform::ISpeechBridge {
public:
    QVector<platform::SpeechVoice> availableVoices() const override { return {}; }
    void speak(const QString&, const QString&, float) override { ++spoken; }
    void pause() override {}
    void resume() override {}
    void stop() override {}
    platform::SpeechState state() const override { return platform::SpeechState::Stopped; }

    int spoken = 0;
};

class NoIngest final : public services::IFeedIngestor {
public:
    QFuture<services::IngestOutcome> ingest(services::IngestJob) override {
        services::IngestOutcome outcome;
        outcome.ok = true;
        return core::makeReadyFuture(outcome);
    }
};

Feed webFeed(const QString& name) {
    Feed feed;
    feed.url = QStringLiteral("https://%1.example.com/rss").arg(name);
    feed.title = name;
    return feed;
}

void execute(test::StorageFixture& fixture, const char* sql) {
    fixture.run([sql](storage::StorageContext& context) {
        storage::Statement statement(context.db, sql, "test");
        bool row = false;
        test::StorageFixture::check(statement.step(&row));
        return true;
    });
}

}  // namespace

TEST_CASE("Listen is off for a post with no text", "[svc_gaps_ui]") {
    test::StorageFixture fixture;
    const qint64 feedId = fixture.addFeed(webFeed(QStringLiteral("a")));
    test::ArticleSeed empty;
    empty.title = QStringLiteral("picture");
    empty.text = QStringLiteral(" ");
    empty.html = QStringLiteral("<p><img src=\"https://example.com/a.png\"></p>");
    test::ArticleSeed wordy;
    wordy.title = QStringLiteral("words");
    const qint64 silent = test::addArticle(fixture, feedId, empty);
    const qint64 spoken = test::addArticle(fixture, feedId, wordy);

    SilentSpeech speech;
    services::TtsController tts(speech, fixture.settings());
    ui::AppContext context;
    context.engine = &fixture.engine();
    context.settings = &fixture.settings();
    context.tts = &tts;
    ui::ReaderPane reader(context);
    reader.resize(700, 600);
    reader.show();

    ui::IconButton* listen = nullptr;
    for (ui::IconButton* button : reader.findChildren<ui::IconButton*>()) {
        if (button->accessibleName() == QStringLiteral("Listen")) listen = button;
    }
    REQUIRE(listen != nullptr);

    reader.showArticle(spoken);
    CHECK(waitUntil([&] { return listen->isEnabled(); }));
    reader.showArticle(silent);
    CHECK(waitUntil([&] { return !listen->isEnabled(); }));
    CHECK(listen->toolTip() == QStringLiteral("No text to read aloud"));

    // The menu shortcut calls the slot directly, and is answered in words.
    reader.toggleListen();
    CHECK(speech.spoken == 0);
    auto* toast = reader.findChild<ui::Toast*>();
    REQUIRE(toast != nullptr);
    CHECK(toast->text() == QStringLiteral("This post has no text to read aloud."));
}

TEST_CASE("Diagnostics says when a feed's source type is unknown", "[svc_gaps_ui]") {
    test::StorageFixture fixture;
    ui::AppContext context;
    context.engine = &fixture.engine();

    const auto notice = [&](qint64 feedId) {
        ui::FeedDiagnosticsDialog dialog(feedId, context);
        REQUIRE(waitUntil([&] { return dialog.isLoaded(); }));
        auto* label = dialog.findChild<QLabel*>(QStringLiteral("feed_diag.unknown_kind"));
        REQUIRE(label != nullptr);
        return label->isHidden() ? QString() : label->text();
    };

    for (const SourceKind kind :
         {SourceKind::Rss, SourceKind::YouTube, SourceKind::Mastodon, SourceKind::Bluesky,
          SourceKind::Telegram, SourceKind::GoogleNews, SourceKind::HtmlScrape,
          SourceKind::Imap}) {
        Feed feed = webFeed(QString::number(static_cast<int>(kind)));
        feed.sourceKind = kind;
        CHECK(notice(fixture.addFeed(feed)).isEmpty());
    }

    const qint64 id = fixture.addFeed(webFeed(QStringLiteral("odd")));
    execute(fixture, "PRAGMA ignore_check_constraints=1");
    execute(fixture, "UPDATE feed SET source_kind='carrier_pigeon' WHERE title='odd'");
    execute(fixture, "PRAGMA ignore_check_constraints=0");
    CHECK(notice(id).contains(QStringLiteral("carrier_pigeon")));
}

TEST_CASE("The refresh indicator counts the feeds being fetched", "[svc_gaps_ui]") {
    test::StorageFixture fixture;
    const qint64 first = fixture.addFeed(webFeed(QStringLiteral("a")));
    const qint64 second = fixture.addFeed(webFeed(QStringLiteral("b")));

    // Requests stay open until the test answers them.
    QVector<std::shared_ptr<QPromise<net::FetchResult>>> open;
    services::SchedulerOptions options;
    options.transport = [&open](const Feed&, net::FetchRequest) {
        auto promise = std::make_shared<QPromise<net::FetchResult>>();
        promise->start();
        open.append(promise);
        return promise->future();
    };
    net::HttpFetcher fetcher;
    NoIngest ingestor;
    services::FetchScheduler scheduler(fixture.engine(), fetcher, fixture.settings(), ingestor,
                                       nullptr, std::move(options));
    ui::RefreshIndicator indicator(&scheduler, nullptr);
    CHECK(indicator.isHidden());

    const auto answer = [&open](qsizetype index) {
        net::FetchResult result;
        result.status = net::FetchStatus::NotModified;
        result.httpStatus = 304;
        open.at(index)->addResult(result);
        open.at(index)->finish();
    };
    scheduler.refresh({first, second});
    REQUIRE(waitUntil([&] { return open.size() == 2; }));
    CHECK(indicator.text() == QStringLiteral("Updating 2 feeds"));
    CHECK_FALSE(indicator.isHidden());
    answer(0);
    CHECK(waitUntil([&] { return indicator.text() == QStringLiteral("Updating 1 feed"); }));
    answer(1);
    CHECK(waitUntil([&] { return indicator.isHidden(); }));
    indicator.showLastCheck();
    CHECK(indicator.text() == QStringLiteral("Checked just now"));
    CHECK_FALSE(indicator.isHidden());
}

}  // namespace tide
