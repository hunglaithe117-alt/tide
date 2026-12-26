#include "bench/generator.h"

#include <QDateTime>
#include <QTimeZone>
#include <QVector>

#include <algorithm>
#include <optional>
#include <stdexcept>

#include "core/hash.h"
#include "core/url.h"
#include "storage/database.h"
#include "storage/repositories/feed_repository.h"
#include "storage/repositories/folder_repository.h"
#include "storage/repositories/ingest.h"
#include "storage/repositories/statement.h"
#include "storage/repositories/tag_repository.h"

namespace tide::bench {
namespace {

void check(const std::optional<storage::StorageError>& error) {
    if (error) throw std::runtime_error(error->message.toStdString());
}

void execute(storage::Database& db, const char* sql) {
    storage::Statement statement(db, sql, "bench data");
    check(statement.failure());
    bool row = false;
    check(statement.step(&row));
}

}  // namespace

int Generator::between(int low, int high) {
    // Not std::uniform_int_distribution: its output differs between standard libraries.
    return low + static_cast<int>(random_() % static_cast<unsigned>(high - low + 1));
}

QString Generator::words(int bytes) {
    static const char* const kSyllables[] = {"ta", "ri", "no", "ke", "lum", "ver", "so", "pan",
                                             "di", "mer", "ga", "el", "tor", "qui", "ba", "sen"};
    static const char* const kTopics[] = {"C++",    "Rust",   "climate",  "battery", "market",
                                          "privacy", "update", "security", "Việt",    "design"};
    QString text;
    text.reserve(bytes + 16);
    while (text.size() < bytes) {
        if (between(0, 39) == 0) {
            text += QString::fromUtf8(kTopics[between(0, 9)]);
        } else {
            for (int count = between(1, 4); count > 0; --count) {
                text += QLatin1String(kSyllables[between(0, 15)]);
            }
        }
        text += between(0, 11) == 0 ? QStringLiteral(". ") : QStringLiteral(" ");
    }
    return text.trimmed();
}

void Generator::fill(storage::Database& db, int feeds, int articles) {
    QVector<qint64> folderIds;
    for (int index = 0; index < kFolders; ++index) {
        Folder folder;
        folder.name = QStringLiteral("Folder %1").arg(index);
        folder.position = index;
        folder.createdAt = kNow;
        if (index >= kFolders / 2) folder.parentId = folderIds.at(index - kFolders / 2);
        qint64 id = 0;
        check(storage::FolderRepository(db).insert(folder, &id));
        folderIds.append(id);
    }

    for (int index = 0; index < feeds; ++index) {
        Feed feed;
        feed.url = QStringLiteral("https://feed%1.example.com/rss").arg(index);
        feed.urlKey = core::canonicalUrlKey(feed.url);
        feed.title = QStringLiteral("Feed %1 ").arg(index) + words(12);
        feed.position = index;
        feed.createdAt = kNow;
        if (index % 5 != 0) feed.folderId = folderIds.at(index % kFolders);
        qint64 feedId = 0;
        check(storage::FeedRepository(db).insert(feed, &feedId));

        storage::IngestRequest request;
        request.feedId = feedId;
        request.fetchedAt = kNow;
        request.metadata.title = feed.title;
        request.metadata.fetchedAt = kNow;
        request.metadata.nextFetchAt = kNow + 1800;
        const int count = articles / feeds + (index < articles % feeds ? 1 : 0);
        for (int item = 0; item < count; ++item) {
            storage::IngestArticle article;
            article.guid = QStringLiteral("%1-%2").arg(index).arg(item);
            article.url = QStringLiteral("https://feed%1.example.com/%2").arg(index).arg(item);
            article.title = words(between(20, 90));
            article.author = words(12);
            article.contentText = words(between(2'000, 25'000) / 2);
            article.contentHtml = QStringLiteral("<p>%1</p>").arg(article.contentText);
            article.summary = article.contentText.left(240);
            article.hash = core::articleDuplicateHash(article.title, article.contentText);
            article.publishedAt = kNow - between(0, 365 * 86'400);
            request.items.append(article);
        }
        IngestDelta delta;
        check(storage::IngestTransaction(db).ingest(request, &delta));
    }

    for (int index = 0; index < 12; ++index) {
        qint64 id = 0;
        check(storage::TagRepository(db).insert(QStringLiteral("Tag %1").arg(index), {}, &id));
    }
    execute(db, "UPDATE article SET is_read = 1, read_at = published_at WHERE id % 10 >= 3");
    execute(db, "UPDATE article SET is_starred = 1 WHERE id % 50 = 7");
    execute(db, "INSERT INTO article_tag(article_id, tag_id) "
                "SELECT id, 1 + (id / 20) % 12 FROM article WHERE id % 20 = 0");
    execute(db, "PRAGMA optimize");
}

QByteArray Generator::rssFeed(int serial, int items) {
    QString xml = QStringLiteral(
            "<?xml version=\"1.0\" encoding=\"UTF-8\"?><rss version=\"2.0\" "
            "xmlns:content=\"http://purl.org/rss/1.0/modules/content/\"><channel>"
            "<title>Fresh</title><link>https://fresh.example.com/</link>");
    for (int item = 0; item < items; ++item) {
        const QString when =
                QDateTime::fromSecsSinceEpoch(kNow - item * 60, QTimeZone::utc())
                        .toString(Qt::RFC2822Date);
        xml += QStringLiteral("<item><guid>fresh-%1-%2</guid><title>%3</title>"
                              "<link>https://fresh.example.com/%1/%2</link><pubDate>%4</pubDate>"
                              "<content:encoded><![CDATA[")
                       .arg(serial)
                       .arg(item)
                       .arg(words(60), when);
        for (int bytes = between(2'000, 25'000); bytes > 0; bytes -= 700) {
            xml += QStringLiteral("<p onclick=\"x()\">%1 <a href=\"/a?utm_source=x\">link</a> "
                                  "<b>bold</b> <img src=\"/i.png\" width=\"40\"></p>")
                           .arg(words(560));
        }
        xml += QStringLiteral("<script>x()</script>]]></content:encoded></item>");
    }
    xml += QStringLiteral("</channel></rss>");
    return xml.toUtf8();
}

}  // namespace tide::bench
