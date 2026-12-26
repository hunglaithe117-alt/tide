// Measures the budgets of docs/architecture.md section 6 on generated data.
//
//   tide_bench [--feeds N] [--articles N] [--json FILE] [--db FILE] [--report-only]
//              [--with-rules] [--with-extraction]
//
// Exits 1 when a budget is missed, unless --report-only is given. Only numbers from a release
// build mean anything. --db keeps the database and reuses it when it exists.
#include <QCommandLineParser>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSysInfo>
#include <QTemporaryDir>
#include <QtConcurrentMap>
#include <QtConcurrentRun>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <functional>
#include <optional>
#include <stdexcept>
#include <vector>

#include <mach/mach.h>
#include <sys/sysctl.h>

#include "bench/generator.h"
#include "core/feed_parser.h"
#include "core/hash.h"
#include "core/html_sanitizer.h"
#include "core/readability_extractor.h"
#include "core/rule_compiler.h"
#include "core/rule_engine.h"
#include "core/search_query.h"
#include "storage/migration_runner.h"
#include "storage/repositories/article_repository.h"
#include "storage/repositories/feed_repository.h"
#include "storage/repositories/ingest.h"

namespace {

using namespace tide;

void check(const std::optional<storage::StorageError>& error) {
    if (error) throw std::runtime_error(error->message.toStdString());
}

double residentMb() {
    mach_task_basic_info info{};
    mach_msg_type_number_t count = MACH_TASK_BASIC_INFO_COUNT;
    if (task_info(mach_task_self(), MACH_TASK_BASIC_INFO, reinterpret_cast<task_info_t>(&info),
                  &count) != KERN_SUCCESS) {
        return -1;
    }
    return static_cast<double>(info.resident_size) / (1024 * 1024);
}

QString hardware() {
    char name[128] = {};
    std::size_t size = sizeof(name) - 1;
    sysctlbyname("machdep.cpu.brand_string", name, &size, nullptr, 0);
    return QString::fromLocal8Bit(name);
}

std::vector<double> timed(int runs, const std::function<void(int)>& body) {
    std::vector<double> samples;
    for (int run = 0; run < runs; ++run) {
        QElapsedTimer timer;
        timer.start();
        body(run);
        samples.push_back(static_cast<double>(timer.nsecsElapsed()) / 1e6);
    }
    return samples;
}

double percentile(std::vector<double> samples, double fraction) {
    std::sort(samples.begin(), samples.end());
    const auto rank = static_cast<std::size_t>(
            std::ceil(fraction * static_cast<double>(samples.size())));
    return samples[std::max<std::size_t>(rank, 1) - 1];
}

class Report {
public:
    void add(const QString& name, double value, double budget, const QString& unit) {
        const bool ok = value <= budget;
        failed_ = failed_ || !ok;
        std::printf("%-46s %10.1f %-3s  budget %7.0f  %s\n", qPrintable(name), value,
                    qPrintable(unit), budget, ok ? "ok" : "MISSED");
        std::fflush(stdout);
        rows_.append(QJsonObject{{QStringLiteral("name"), name},
                                 {QStringLiteral("value"), value},
                                 {QStringLiteral("budget"), budget},
                                 {QStringLiteral("unit"), unit},
                                 {QStringLiteral("ok"), ok}});
    }
    bool failed() const { return failed_; }
    QJsonArray rows() const { return rows_; }

private:
    QJsonArray rows_;
    bool failed_ = false;
};

storage::Database openDatabase(const QString& path) {
    storage::StorageError error;
    auto db = storage::openMigrated(path, &error);
    if (!db) throw std::runtime_error(error.message.toStdString());
    return std::move(*db);
}

void benchOpen(const QString& path, Report* report) {
    const auto samples = timed(10, [&](int) {
        storage::Database db = openDatabase(path);
        QVector<Feed> feeds;
        QHash<qint64, int> unread;
        check(storage::FeedRepository(db).list(&feeds));
        check(storage::ArticleRepository(db).unreadCounts(&unread));
        if (feeds.isEmpty() || unread.isEmpty()) throw std::runtime_error("empty database");
        check(db.close());
    });
    report->add(QStringLiteral("open + feed list + unread counts, median"),
                percentile(samples, 0.5), 100, QStringLiteral("ms"));
}

void benchPages(storage::Database& db, Report* report) {
    const std::pair<const char*, Scope> scopes[] = {
            {"All", Scope::all()},
            {"Unread", Scope::unread()},
            {"Feed", Scope::feed(3)},
            {"Folder", Scope::folder(2, true)},
    };
    storage::ArticleRepository articles(db);
    for (const auto& [name, scope] : scopes) {
        std::vector<double> samples;
        for (int run = 0; run < 3; ++run) {
            ArticleQuery query;
            query.scope = scope;
            for (int page = 1; page <= 200; ++page) {
                QVector<ArticleListItem> rows;
                const double ms = timed(1, [&](int) { check(articles.page(query, {}, &rows)); })[0];
                if (page == 1 || page == 50 || page == 200) samples.push_back(ms);
                if (rows.size() < query.limit) break;
                query.cursor = KeysetCursor::forDate(rows.last().publishedAt, rows.last().id);
            }
        }
        report->add(QStringLiteral("page of 200, %1, p95").arg(QLatin1String(name)),
                    percentile(samples, 0.95), 50, QStringLiteral("ms"));
    }
}

void benchSearch(storage::Database& db, Report* report) {
    static const char* const kQueries[] = {
            "C++", "rust battery", "\"market update\"", "viet", "privacy -climate",
            "secur*", "design is:unread", "tarino", "\"C++\" rust", "keno OR lumver"};
    storage::ArticleRepository articles(db);
    core::SearchParseContext context;
    context.now = bench::Generator::kNow;
    const auto samples = timed(50, [&](int run) {
        const core::SearchQuery parsed =
                core::parseSearchQuery(QString::fromUtf8(kQueries[run % 10]), context);
        ArticleQuery query;
        query.scope = Scope::search(parsed.matchExpression);
        query.sort = SortOrder::RelevanceAsc;
        query.limit = 50;
        storage::PageFilter filter;
        filter.unreadOnly = parsed.filters.isUnread.value_or(false);
        QVector<ArticleListItem> rows;
        check(articles.page(query, filter, &rows));
    });
    report->add(QStringLiteral("full-text search, 50 queries, p95"), percentile(samples, 0.95),
                30, QStringLiteral("ms"));
}

// A web page with an article in it, for the extraction runs.
QString benchPage() {
    QString html = QStringLiteral(
        "<!doctype html><html><head><title>Bench Article</title></head><body>"
        "<nav><a href=\"/\">Home</a><a href=\"/about\">About</a></nav>"
        "<main><article><h1>Deep Dive into Benchmark Performance</h1>");
    for (int i = 0; i < 18; ++i) {
        html += QStringLiteral(
            "<p>Paragraph %1 discusses caching, parsing, sanitization, and predictable memory "
            "usage across large local archives without sacrificing reader responsiveness.</p>")
                    .arg(i + 1);
    }
    html += QStringLiteral("</article></main><footer>Copyright 2026</footer></body></html>");
    return html;
}

// `withExtraction` queues one full-text extraction per new post on the pool that parses them.
void benchIngest(storage::Database& db, bench::Generator& generator, bool withRules,
                 bool withExtraction, Report* report) {
    const QString page = benchPage();
    QVector<QFuture<bool>> extractions;
    QVector<core::CompiledRule> compiledRules;
    if (withRules) {
        const char* const kRulePatterns[] = {
            R"({"version":1,"all":[{"field":"title","op":"contains","value":"release"}]})",
            R"({"version":1,"any":[{"field":"content","op":"contains","value":"security"},{"field":"content","op":"contains","value":"rust"}]})",
            R"({"version":1,"all":[{"field":"title","op":"contains","value":"sponsor"}]})",
            R"({"version":1,"all":[{"field":"domain","op":"equals","value":"fresh.example.com"}]})",
            R"({"version":1,"all":[{"field":"title","op":"matches","value":"\\b(update|patch|guide)\\b"}]})",
        };
        for (int i = 0; i < 5; ++i) {
            core::RuleDefinition def;
            def.id = i + 1;
            def.position = i;
            def.enabled = true;
            def.scope = core::RuleScope::All;
            def.matchJson = QString::fromUtf8(kRulePatterns[i]);
            def.actionJson = QStringLiteral(R"({"version":1,"actions":[{"type":"mark_read"}]})");
            auto compiled = core::RuleCompiler::compile(def);
            if (!compiled.ok()) throw std::runtime_error(compiled.error.toString().toStdString());
            compiledRules.append(std::move(*compiled.rule));
        }
    }

    QVector<QByteArray> bodies;
    for (int feed = 0; feed < 4; ++feed) bodies.append(generator.rssFeed(feed, 250));
    const auto samples = timed(1, [&](int) {
        for (int i = 0; withExtraction && i < 1000; ++i) {
            extractions.append(QtConcurrent::run([&page] {
                const QUrl url(QStringLiteral("https://example.com/posts/bench"));
                return core::ReadabilityExtractor::extract(page, url).ok;
            }));
        }
        const auto parse = [&](const QByteArray& body) {
            HttpMeta meta;
            meta.finalUrl = QUrl(QStringLiteral("https://fresh.example.com/rss"));
            meta.fetchedAt = bench::Generator::kNow;
            const ParseResult parsed = core::FeedParser::parse(body, meta);
            storage::IngestRequest request;
            request.fetchedAt = meta.fetchedAt;
            const core::RuleEvaluationContext ruleCtx{1, {}, QStringLiteral("fresh.example.com")};
            for (const ParsedItem& item : parsed.feed.items) {
                const core::SanitizeResult clean = core::HtmlSanitizer::sanitize(item.html, item.url);
                if (withRules) {
                    const core::RuleArticleText txt{clean.plainText, clean.wordCount};
                    (void)core::RuleEngine::evaluate(item, txt, ruleCtx, compiledRules);
                }
                storage::IngestArticle article;
                article.guid = item.guid;
                article.url = item.url.toString();
                article.title = item.title;
                article.contentHtml = clean.sanitizedHtml;
                article.contentText = clean.plainText;
                article.summary = clean.excerpt;
                article.hash = core::articleDuplicateHash(item.title, clean.plainText);
                article.publishedAt = item.publishedAt;
                request.items.append(article);
            }
            return request;
        };
        QVector<storage::IngestRequest> requests =
                QtConcurrent::blockingMapped<QVector<storage::IngestRequest>>(bodies, parse);
        qsizetype inserted = 0;
        for (int index = 0; index < requests.size(); ++index) {
            requests[index].feedId = index + 1;
            requests[index].metadata.fetchedAt = bench::Generator::kNow;
            IngestDelta delta;
            check(storage::IngestTransaction(db).ingest(requests[index], &delta));
            inserted += delta.insertedIds.size();
        }
        if (inserted != 1000) throw std::runtime_error("ingest did not add 1000 articles");
    });
    for (QFuture<bool>& extraction : extractions) {
        if (!extraction.result()) throw std::runtime_error("readability extraction failed");
    }
    const QString label = withRules ? QStringLiteral("ingest 1000 items (with 5 rules)")
                                    : QStringLiteral("ingest 1000 items");
    report->add(label, samples[0], 2000, QStringLiteral("ms"));
}

void benchScroll10k(storage::Database& db, Report* report) {
    storage::ArticleRepository articles(db);
    ArticleQuery query;
    query.scope = Scope::all();
    query.limit = 200;
    int seen = 0;
    const auto samples = timed(1, [&](int) {
        while (seen < 10'000) {
            QVector<ArticleListItem> rows;
            check(articles.page(query, {}, &rows));
            if (rows.isEmpty()) break;
            seen += static_cast<int>(rows.size());
            query.cursor = KeysetCursor::forDate(rows.last().publishedAt, rows.last().id);
            if (rows.size() < query.limit) break;
        }
    });
    report->add(QStringLiteral("scroll simulation (%1 rows keyset)").arg(seen), samples[0], 500,
                QStringLiteral("ms"));
}

void benchExtraction(Report* report) {
    const QString html = benchPage();
    const QUrl url(QStringLiteral("https://example.com/posts/bench"));
    const auto samples = timed(20, [&](int) {
        const core::ReadabilityResult res = core::ReadabilityExtractor::extract(html, url);
        if (!res.ok) throw std::runtime_error("readability extraction failed");
    });
    report->add(QStringLiteral("readability extraction, 20 pages, p95"),
                percentile(samples, 0.95), 100, QStringLiteral("ms"));
}

void openArticles(storage::Database& db) {
    for (qint64 id = 1; id <= 50; ++id) {
        ArticleDetail detail;
        bool found = false;
        check(storage::ArticleRepository(db).detail(id, &detail, &found));
    }
}

int run(const QStringList& arguments) {
    QCommandLineParser parser;
    parser.addOption({QStringLiteral("feeds"), {}, QStringLiteral("n"), QStringLiteral("500")});
    parser.addOption(
            {QStringLiteral("articles"), {}, QStringLiteral("n"), QStringLiteral("200000")});
    parser.addOption({QStringLiteral("json"), {}, QStringLiteral("file")});
    parser.addOption({QStringLiteral("db"), {}, QStringLiteral("file")});
    parser.addOption(QCommandLineOption(QStringLiteral("report-only")));
    parser.addOption(QCommandLineOption(QStringLiteral("with-rules")));
    parser.addOption(QCommandLineOption(QStringLiteral("with-extraction")));
    parser.process(arguments);

    const QTemporaryDir dir;
    const QString path = parser.isSet(QStringLiteral("db"))
                                 ? parser.value(QStringLiteral("db"))
                                 : dir.filePath(QStringLiteral("bench.db"));
    const int feeds = parser.value(QStringLiteral("feeds")).toInt();
    const int articles = parser.value(QStringLiteral("articles")).toInt();
    if (feeds < 4 || articles < feeds) throw std::runtime_error("need at least 4 feeds");

    bench::Generator generator;
    if (!QFile::exists(path)) {
        QElapsedTimer timer;
        timer.start();
        storage::Database db = openDatabase(path);
        generator.fill(db, feeds, articles);
        check(db.close());
        std::printf("generated %d feeds, %d articles in %lld s\n", feeds, articles,
                    static_cast<long long>(timer.elapsed() / 1000));
    }

    Report report;
    benchOpen(path, &report);
    storage::Database db = openDatabase(path);
    benchPages(db, &report);
    benchSearch(db, &report);
    benchScroll10k(db, &report);
    openArticles(db);
    benchIngest(db, generator, parser.isSet(QStringLiteral("with-rules")),
                parser.isSet(QStringLiteral("with-extraction")), &report);
    if (parser.isSet(QStringLiteral("with-extraction"))) benchExtraction(&report);
    report.add(QStringLiteral("resident memory"), residentMb(), 500, QStringLiteral("MB"));
    check(db.close());

    if (parser.isSet(QStringLiteral("json"))) {
        const QString jsonPath = parser.value(QStringLiteral("json"));
        const QString parentDir = QFileInfo(jsonPath).absolutePath();
        if (!parentDir.isEmpty() && !QDir().mkpath(parentDir)) {
            throw std::runtime_error("cannot create parent directory for the JSON file");
        }
        QFile file(jsonPath);
        if (!file.open(QIODevice::WriteOnly)) throw std::runtime_error("cannot write the JSON file");
        file.write(QJsonDocument(QJsonObject{
                                         {QStringLiteral("hardware"), hardware()},
                                         {QStringLiteral("os"), QSysInfo::prettyProductName()},
                                         {QStringLiteral("feeds"), feeds},
                                         {QStringLiteral("articles"), articles},
                                         {QStringLiteral("results"), report.rows()},
                                 })
                           .toJson());
    }
    return report.failed() && !parser.isSet(QStringLiteral("report-only")) ? 1 : 0;
}

}  // namespace

int main(int argc, char** argv) {
    QGuiApplication app(argc, argv);
    try {
        return run(app.arguments());
    } catch (const std::exception& error) {
        std::fprintf(stderr, "tide_bench: %s\n", error.what());
        return 2;
    }
}
