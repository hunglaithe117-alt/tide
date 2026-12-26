#include "services/sources/source_adapters.h"

#include <QDateTime>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QPromise>
#include <QRegularExpression>
#include <QThread>
#include <QUrlQuery>

#include <memory>

#include "core/scrape_dom.h"
#include "core/url.h"
#include "platform/interfaces/keychain_bridge.h"
#include "services/sources/source_parser.h"

namespace tide::services {
namespace {

const QString kChannel = QStringLiteral("channel");
const QString kQuery = QStringLiteral("query");
const QString kLanguage = QStringLiteral("language");
const QString kCountry = QStringLiteral("country");
const QString kAccount = QStringLiteral("account");
const QString kUrl = QStringLiteral("url");
const QString kItem = QStringLiteral("item");
const QString kTitle = QStringLiteral("title");
const QString kLink = QStringLiteral("link");
const QString kSummary = QStringLiteral("summary");
const QString kDate = QStringLiteral("date");
const QString kImage = QStringLiteral("image");
const QString kDateFormat = QStringLiteral("dateFormat");
const QString kHost = QStringLiteral("host");
const QString kPort = QStringLiteral("port");
const QString kUsername = QStringLiteral("username");
const QString kPassword = QStringLiteral("password");
const QString kMailbox = QStringLiteral("mailbox");

SourceResolveResult invalidInput(QVector<SourceFieldError> errors) {
    SourceResolveResult result;
    result.status = SourceResolveStatus::InvalidInput;
    result.fieldErrors = std::move(errors);
    return result;
}

bool isValidChannelId(const QString& text) {
    static const QRegularExpression re(QStringLiteral("^UC[A-Za-z0-9_-]{10,40}$"));
    return re.match(text).hasMatch();
}

// A refused login is most often a normal account password where an app password is needed.
QString imapErrorText(const net::ImapFetchResult& result) {
    if (result.status != net::ImapStatus::AuthError) return result.errorMessage;
    return SourceText::tr(
        "The mail server rejected the login. Check the username and password. Many providers, "
        "such as Gmail, iCloud and Yahoo, need an app password instead of your normal one.");
}

}  // namespace

// ---- YouTubeAdapter

SourceForm YouTubeAdapter::form() const {
    SourceForm form;
    form.id = QStringLiteral("youtube");
    form.group = SourceGroup::Social;
    form.title = SourceText::tr("YouTube");
    form.description = SourceText::tr("Videos from a YouTube channel or playlist.");
    form.submitLabel = SourceText::tr("Add channel");

    SourceField field;
    field.key = kChannel;
    field.label = SourceText::tr("Channel or playlist");
    field.placeholder = QStringLiteral("https://www.youtube.com/@handle");
    field.help = SourceText::tr("Paste a channel URL, @handle, UC... channel ID, or playlist URL.");
    field.required = true;
    form.fields.append(field);
    return form;
}

std::optional<SourceValues> YouTubeAdapter::valuesFromInput(const QString& input) const {
    const QString trimmed = input.trimmed();
    if (isValidChannelId(trimmed)) return SourceValues{{kChannel, trimmed}};
    const QUrl url = webUrlFrom(trimmed);
    if (url.isValid() && (isHost(url, "youtube.com") || isHost(url, "youtu.be"))) {
        return SourceValues{{kChannel, trimmed}};
    }
    return std::nullopt;
}

QVector<SourceFieldError> YouTubeAdapter::validate(const SourceValues& values) const {
    return missingFields(form(), values);
}

QString YouTubeAdapter::extractChannelId(const QByteArray& html) {
    const QString text = QString::fromUtf8(html);
    static const QRegularExpression patterns[] = {
        QRegularExpression(
            QStringLiteral(R"re(feeds/videos\.xml\?channel_id=(UC[A-Za-z0-9_-]{10,40}))re")),
        QRegularExpression(
            QStringLiteral(R"re("channelId"\s*:\s*"(UC[A-Za-z0-9_-]{10,40})")re")),
        QRegularExpression(
            QStringLiteral(R"re(itemprop="channelId"\s+content="(UC[A-Za-z0-9_-]{10,40})")re")),
        QRegularExpression(
            QStringLiteral(R"re("externalId"\s*:\s*"(UC[A-Za-z0-9_-]{10,40})")re")),
    };
    for (const QRegularExpression& re : patterns) {
        const auto m = re.match(text);
        if (m.hasMatch()) return m.captured(1);
    }
    return {};
}

QFuture<SourceResolveResult> YouTubeAdapter::resolve(const SourceValues& values) {
    if (auto errors = validate(values); !errors.isEmpty()) {
        return resolvedWith(invalidInput(std::move(errors)));
    }
    const QString raw = values.value(kChannel).trimmed();

    auto makeSub = [this](const QString& queryKey, const QString& queryValue) {
        QUrl feedUrl = urlAt(origin_, QStringLiteral("/feeds/videos.xml"));
        QUrlQuery q;
        q.addQueryItem(queryKey, queryValue);
        feedUrl.setQuery(q);
        SourceSubscription sub;
        sub.kind = SourceKind::YouTube;
        sub.url = feedUrl.toString(QUrl::FullyEncoded);
        sub.urlKey = core::canonicalUrlKey(sub.url);
        sub.configJson = configText({{queryKey, queryValue}});
        return sub;
    };

    if (isValidChannelId(raw)) {
        return previewSubscription(fetcher_, makeSub(QStringLiteral("channel_id"), raw));
    }

    // A handle may contain a dot, "@a.b", which would otherwise pass for a web address.
    const QUrl parsed = raw.startsWith(QLatin1Char('@'))
                            ? urlAt(origin_, QLatin1Char('/') + raw)
                            : webUrlFrom(raw);
    if (!parsed.isValid()) {
        return resolvedWith(invalidInput(
            {{kChannel, SourceText::tr("Enter a YouTube channel URL, @handle or channel ID.")}}));
    }

    const QUrlQuery query(parsed);
    if (query.hasQueryItem(QStringLiteral("list"))) {
        const QString listId = query.queryItemValue(QStringLiteral("list")).trimmed();
        if (!listId.isEmpty()) {
            return previewSubscription(fetcher_, makeSub(QStringLiteral("playlist_id"), listId));
        }
    }
    if (query.hasQueryItem(QStringLiteral("channel_id"))) {
        const QString cid = query.queryItemValue(QStringLiteral("channel_id")).trimmed();
        if (isValidChannelId(cid)) {
            return previewSubscription(fetcher_, makeSub(QStringLiteral("channel_id"), cid));
        }
    }

    const QStringList parts = pathParts(parsed);
    if (parts.size() >= 2 && parts[0] == QLatin1String("channel") && isValidChannelId(parts[1])) {
        return previewSubscription(fetcher_, makeSub(QStringLiteral("channel_id"), parts[1]));
    }

    QUrl lookupUrl = parsed;
    if (isHost(parsed, "youtube.com")) {
        lookupUrl = urlAt(origin_, parsed.path());
        lookupUrl.setQuery(parsed.query());
    }

    const QString cacheKey = lookupUrl.toString(QUrl::FullyEncoded).toLower();
    if (const QString known = cachedChannelId(cacheKey); !known.isEmpty()) {
        return previewSubscription(fetcher_, makeSub(QStringLiteral("channel_id"), known));
    }

    return lookUp(fetcher_, lookupUrl, QStringLiteral("text/html,*/*;q=0.5"))
        .then([this, makeSub,
               cacheKey](const net::FetchResult& page) -> QFuture<SourceResolveResult> {
            if (page.status == net::FetchStatus::Canceled) {
                SourceResolveResult r;
                r.status = SourceResolveStatus::Canceled;
                return resolvedWith(std::move(r));
            }
            const QString hint = SourceText::tr(
                "Paste the channel's address in the form youtube.com/channel/UC... instead.");
            const QString err = fetchErrorText(page);
            if (!err.isEmpty()) {
                return resolvedWith(resolveError(err + QLatin1Char(' ') + hint));
            }
            const QString channelId = extractChannelId(page.body ? *page.body : QByteArray());
            if (channelId.isEmpty()) {
                return resolvedWith(resolveError(
                    SourceText::tr("Could not find a YouTube channel ID on that page.")
                    + QLatin1Char(' ') + hint));
            }
            cacheChannelId(cacheKey, channelId);
            return previewSubscription(fetcher_, makeSub(QStringLiteral("channel_id"), channelId));
        })
        .unwrap();
}

QString YouTubeAdapter::cachedChannelId(const QString& page) const {
    const QMutexLocker lock(&cacheMutex_);
    const auto it = channelIds_.constFind(page);
    return it != channelIds_.constEnd() && !it->expires.hasExpired() ? it->id : QString();
}

void YouTubeAdapter::cacheChannelId(const QString& page, const QString& channelId) {
    const QMutexLocker lock(&cacheMutex_);
    channelIds_.insert(page, {channelId, QDeadlineTimer(std::chrono::hours(24))});
}

// ---- GoogleNewsAdapter

SourceForm GoogleNewsAdapter::form() const {
    SourceForm form;
    form.id = QStringLiteral("google_news");
    form.group = SourceGroup::More;
    form.title = SourceText::tr("Google News");
    form.description = SourceText::tr("News stories matching a search query or topic.");
    form.submitLabel = SourceText::tr("Add topic");

    SourceField query;
    query.key = kQuery;
    query.label = SourceText::tr("Search query");
    query.placeholder = QStringLiteral("Qt C++ macOS");
    query.required = true;
    form.fields.append(query);

    SourceField lang;
    lang.key = kLanguage;
    lang.label = SourceText::tr("Language");
    lang.defaultValue = QStringLiteral("en");
    lang.advanced = true;
    form.fields.append(lang);

    SourceField country;
    country.key = kCountry;
    country.label = SourceText::tr("Region");
    country.defaultValue = QStringLiteral("US");
    country.advanced = true;
    form.fields.append(country);
    return form;
}

std::optional<SourceValues> GoogleNewsAdapter::valuesFromInput(const QString& input) const {
    const QUrl url = webUrlFrom(input);
    if (!url.isValid() || !isHost(url, "news.google.com")) return std::nullopt;
    const QUrlQuery q(url);
    // In a search address "+" stands for a space and a literal plus is "%2B".
    const auto decoded = [&q](const QString& key) {
        QString value = q.queryItemValue(key, QUrl::FullyEncoded);
        value.replace(QLatin1Char('+'), QLatin1Char(' '));
        return QUrl::fromPercentEncoding(value.toLatin1()).trimmed();
    };
    const QString term = decoded(QStringLiteral("q"));
    if (term.isEmpty()) return std::nullopt;
    SourceValues values{{kQuery, term}};
    // "ceid=VN:vi" names region and language together; "gl" and "hl" name them apart.
    const QString edition = decoded(QStringLiteral("ceid"));
    const qsizetype colon = edition.indexOf(QLatin1Char(':'));
    const QString country = colon > 0 ? edition.left(colon) : decoded(QStringLiteral("gl"));
    const QString language = colon > 0 ? edition.mid(colon + 1) : decoded(QStringLiteral("hl"));
    if (!country.isEmpty()) values.insert(kCountry, country);
    if (!language.isEmpty()) values.insert(kLanguage, language);
    return values;
}

QVector<SourceFieldError> GoogleNewsAdapter::validate(const SourceValues& values) const {
    return missingFields(form(), values);
}

QFuture<SourceResolveResult> GoogleNewsAdapter::resolve(const SourceValues& values) {
    if (auto errors = validate(values); !errors.isEmpty()) {
        return resolvedWith(invalidInput(std::move(errors)));
    }
    const QString term = values.value(kQuery).trimmed();
    const QString lang = values.value(kLanguage).trimmed().isEmpty()
                             ? QStringLiteral("en")
                             : values.value(kLanguage).trimmed();
    const QString country = values.value(kCountry).trimmed().isEmpty()
                                ? QStringLiteral("US")
                                : values.value(kCountry).trimmed().toUpper();

    QUrl url = urlAt(origin_, QStringLiteral("/rss/search"));
    QUrlQuery q;
    // QUrlQuery leaves "+" alone, and the server would read it as a space: "C++" would search "C".
    q.addQueryItem(QStringLiteral("q"), QString::fromLatin1(QUrl::toPercentEncoding(term)));
    q.addQueryItem(QStringLiteral("hl"), lang);
    q.addQueryItem(QStringLiteral("gl"), country);
    q.addQueryItem(QStringLiteral("ceid"), QStringLiteral("%1:%2").arg(country, lang));
    url.setQuery(q);

    SourceSubscription sub;
    sub.kind = SourceKind::GoogleNews;
    sub.url = url.toString(QUrl::FullyEncoded);
    sub.urlKey = core::canonicalUrlKey(sub.url);
    sub.title = SourceText::tr("Google News: %1").arg(term);
    return previewSubscription(fetcher_, std::move(sub));
}

// ---- MastodonAdapter

SourceForm MastodonAdapter::form() const {
    SourceForm form;
    form.id = QStringLiteral("mastodon");
    form.group = SourceGroup::Social;
    form.title = SourceText::tr("Mastodon");
    form.description = SourceText::tr("Public posts from any Mastodon or Fediverse account.");
    form.submitLabel = SourceText::tr("Add account");

    SourceField account;
    account.key = kAccount;
    account.label = SourceText::tr("Account");
    account.placeholder = QStringLiteral("@user@mastodon.social");
    account.required = true;
    form.fields.append(account);
    return form;
}

std::optional<MastodonAdapter::Account> MastodonAdapter::parseAccount(const QString& input) {
    const QString trimmed = input.trimmed();
    static const QRegularExpression handleRe(
        QStringLiteral("^@?([A-Za-z0-9_.-]+)@([A-Za-z0-9.-]+\\.[A-Za-z]{2,})$"));
    if (const auto m = handleRe.match(trimmed); m.hasMatch()) {
        return Account{m.captured(1), m.captured(2).toLower(), {}};
    }
    const QUrl url = webUrlFrom(trimmed);
    if (!url.isValid()) return std::nullopt;
    const QStringList parts = pathParts(url);
    if (parts.size() == 2 && parts[0] == QLatin1String("tags") && !url.host().isEmpty()) {
        QString tag = parts[1];
        if (tag.endsWith(QLatin1String(".rss"))) tag.chop(4);
        if (tag.isEmpty()) return std::nullopt;
        return Account{{}, url.host().toLower(), tag};
    }
    if (parts.size() == 1 && parts[0].startsWith(QLatin1Char('@')) && parts[0].size() > 1) {
        QString user = parts[0].mid(1);
        if (user.endsWith(QLatin1String(".rss"))) user.chop(4);
        // Another server's account seen through this one, "/@user@other.example", publishes its
        // feed on its own server only.
        if (user.contains(QLatin1Char('@'))) {
            const auto m = handleRe.match(user);
            if (!m.hasMatch()) return std::nullopt;
            return Account{m.captured(1), m.captured(2).toLower(), {}};
        }
        if (!user.isEmpty() && !url.host().isEmpty()) {
            return Account{user, url.host().toLower(), {}};
        }
    }
    return std::nullopt;
}

std::optional<SourceValues> MastodonAdapter::valuesFromInput(const QString& input) const {
    // Well-known sites with "/@name" pages that are not Mastodon. Feed discovery handles them.
    const QUrl url = webUrlFrom(input);
    for (const char* host : {"medium.com", "substack.com", "threads.net", "tiktok.com"}) {
        if (url.isValid() && isHost(url, host)) return std::nullopt;
    }
    // Many blogs have "/tags/name" pages, so a pasted one is left to feed discovery, which finds
    // a Mastodon tag's feed too. The Mastodon form itself takes them.
    const auto account = parseAccount(input);
    if (account && account->tag.isEmpty()) return SourceValues{{kAccount, input.trimmed()}};
    return std::nullopt;
}

QVector<SourceFieldError> MastodonAdapter::validate(const SourceValues& values) const {
    auto errors = missingFields(form(), values);
    if (errors.isEmpty() && !parseAccount(values.value(kAccount))) {
        errors.append({kAccount, SourceText::tr("Enter @user@instance, or a profile or hashtag address.")});
    }
    return errors;
}

QFuture<SourceResolveResult> MastodonAdapter::resolve(const SourceValues& values) {
    if (auto errors = validate(values); !errors.isEmpty()) {
        return resolvedWith(invalidInput(std::move(errors)));
    }
    const auto account = parseAccount(values.value(kAccount));
    QUrl base = originOverride_.isValid()
                    ? originOverride_
                    : QUrl(QStringLiteral("https://%1").arg(account->instance));
    const QString path = account->tag.isEmpty()
                                 ? QStringLiteral("/@%1.rss").arg(account->user)
                                 : QStringLiteral("/tags/%1.rss").arg(account->tag);
    QUrl feedUrl = urlAt(base, path);

    SourceSubscription sub;
    sub.kind = SourceKind::Mastodon;
    sub.url = feedUrl.toString(QUrl::FullyEncoded);
    sub.urlKey = core::canonicalUrlKey(sub.url);
    sub.configJson = configText(
        {{QStringLiteral("instance"), account->instance},
         account->tag.isEmpty() ? QPair<QString, QJsonValue>{QStringLiteral("handle"), account->user}
                                : QPair<QString, QJsonValue>{QStringLiteral("tag"), account->tag}});
    sub.title = account->tag.isEmpty()
                        ? QStringLiteral("@%1@%2").arg(account->user, account->instance)
                        : QStringLiteral("#%1 (%2)").arg(account->tag, account->instance);
    return previewSubscription(fetcher_, std::move(sub));
}

// ---- BlueskyAdapter

SourceForm BlueskyAdapter::form() const {
    SourceForm form;
    form.id = QStringLiteral("bluesky");
    form.group = SourceGroup::Social;
    form.title = SourceText::tr("Bluesky");
    form.description = SourceText::tr("Public posts from a Bluesky account.");
    form.submitLabel = SourceText::tr("Add account");

    SourceField account;
    account.key = kAccount;
    account.label = SourceText::tr("Handle or profile URL");
    account.placeholder = QStringLiteral("@handle.bsky.social");
    account.required = true;
    form.fields.append(account);
    return form;
}

QString BlueskyAdapter::parseActor(const QString& input) {
    QString trimmed = input.trimmed();
    if (trimmed.startsWith(QLatin1String("did:"))) return trimmed;
    const QUrl url = webUrlFrom(trimmed);
    if (url.isValid() && isHost(url, "bsky.app")) {
        const QStringList parts = pathParts(url);
        if (parts.size() >= 2 && parts[0] == QLatin1String("profile")) {
            return parts[1];
        }
    }
    if (trimmed.startsWith(QLatin1Char('@'))) trimmed = trimmed.mid(1);
    static const QRegularExpression handleRe(
        QStringLiteral("^[A-Za-z0-9-]+(\\.[A-Za-z0-9-]+)+$"));
    if (handleRe.match(trimmed).hasMatch()) return trimmed.toLower();
    return {};
}

std::optional<SourceValues> BlueskyAdapter::valuesFromInput(const QString& input) const {
    const QUrl url = webUrlFrom(input);
    if (url.isValid() && isHost(url, "bsky.app") && !parseActor(input).isEmpty()) {
        return SourceValues{{kAccount, input.trimmed()}};
    }
    if (input.trimmed().endsWith(QLatin1String(".bsky.social")) && !parseActor(input).isEmpty()) {
        return SourceValues{{kAccount, input.trimmed()}};
    }
    return std::nullopt;
}

QVector<SourceFieldError> BlueskyAdapter::validate(const SourceValues& values) const {
    auto errors = missingFields(form(), values);
    if (errors.isEmpty() && parseActor(values.value(kAccount)).isEmpty()) {
        errors.append({kAccount, SourceText::tr("Enter a Bluesky handle or bsky.app profile URL.")});
    }
    return errors;
}

QFuture<SourceResolveResult> BlueskyAdapter::resolve(const SourceValues& values) {
    if (auto errors = validate(values); !errors.isEmpty()) {
        return resolvedWith(invalidInput(std::move(errors)));
    }
    const QString actor = parseActor(values.value(kAccount));

    auto follow = [this, actor](const QString& did) {
        QUrl feedUrl = urlAt(apiOrigin_, QStringLiteral("/xrpc/app.bsky.feed.getAuthorFeed"));
        QUrlQuery q;
        q.addQueryItem(QStringLiteral("actor"), did);
        q.addQueryItem(QStringLiteral("limit"), QStringLiteral("30"));
        feedUrl.setQuery(q);

        SourceSubscription sub;
        sub.kind = SourceKind::Bluesky;
        sub.url = feedUrl.toString(QUrl::FullyEncoded);
        sub.urlKey = core::canonicalUrlKey(sub.url);
        sub.title = QLatin1Char('@') + actor;
        sub.configJson = configText({{QStringLiteral("did"), did}});
        return previewSubscription(fetcher_, std::move(sub));
    };
    if (actor.startsWith(QLatin1String("did:"))) return follow(actor);

    QUrl lookupUrl = urlAt(apiOrigin_, QStringLiteral("/xrpc/com.atproto.identity.resolveHandle"));
    QUrlQuery q;
    q.addQueryItem(QStringLiteral("handle"), actor);
    lookupUrl.setQuery(q);
    return lookUp(fetcher_, lookupUrl, QStringLiteral("application/json"))
        .then([follow](const net::FetchResult& answer) -> QFuture<SourceResolveResult> {
            if (answer.status == net::FetchStatus::Canceled) {
                SourceResolveResult r;
                r.status = SourceResolveStatus::Canceled;
                return resolvedWith(std::move(r));
            }
            if (const QString err = fetchErrorText(answer); !err.isEmpty()) {
                return resolvedWith(resolveError(err));
            }
            const QString did = configObject(QString::fromUtf8(answer.body ? *answer.body
                                                                           : QByteArray()))
                                    .value_or(QJsonObject{})
                                    .value(QStringLiteral("did"))
                                    .toString();
            if (!did.startsWith(QLatin1String("did:"))) {
                return resolvedWith(resolveError(
                    SourceText::tr("Bluesky did not return an account for this handle.")));
            }
            return follow(did);
        })
        .unwrap();
}

// ---- TelegramAdapter

SourceForm TelegramAdapter::form() const {
    SourceForm form;
    form.id = QStringLiteral("telegram");
    form.group = SourceGroup::Social;
    form.title = SourceText::tr("Telegram");
    form.description = SourceText::tr("Posts from a public Telegram channel.");
    form.submitLabel = SourceText::tr("Add channel");

    SourceField field;
    field.key = kChannel;
    field.label = SourceText::tr("Channel name or URL");
    field.placeholder = QStringLiteral("https://t.me/channelname");
    field.required = true;
    form.fields.append(field);
    return form;
}

QString TelegramAdapter::parseChannel(const QString& input) {
    QString trimmed = input.trimmed();
    const QUrl url = webUrlFrom(trimmed);
    if (url.isValid() && (isHost(url, "t.me") || isHost(url, "telegram.me"))) {
        const QStringList parts = pathParts(url);
        if (parts.size() >= 2 && parts[0] == QLatin1String("s")) return parts[1];
        if (!parts.isEmpty() && parts[0] != QLatin1String("s")) return parts[0];
        return {};
    }
    if (trimmed.startsWith(QLatin1Char('@'))) trimmed = trimmed.mid(1);
    static const QRegularExpression nameRe(QStringLiteral("^[A-Za-z][A-Za-z0-9_]{3,31}$"));
    return nameRe.match(trimmed).hasMatch() ? trimmed : QString();
}

std::optional<SourceValues> TelegramAdapter::valuesFromInput(const QString& input) const {
    const QUrl url = webUrlFrom(input);
    if (url.isValid() && (isHost(url, "t.me") || isHost(url, "telegram.me"))
        && !parseChannel(input).isEmpty()) {
        return SourceValues{{kChannel, input.trimmed()}};
    }
    return std::nullopt;
}

QVector<SourceFieldError> TelegramAdapter::validate(const SourceValues& values) const {
    auto errors = missingFields(form(), values);
    if (errors.isEmpty() && parseChannel(values.value(kChannel)).isEmpty()) {
        errors.append({kChannel, SourceText::tr("Enter a public Telegram channel name or t.me URL.")});
    }
    return errors;
}

QFuture<SourceResolveResult> TelegramAdapter::resolve(const SourceValues& values) {
    if (auto errors = validate(values); !errors.isEmpty()) {
        return resolvedWith(invalidInput(std::move(errors)));
    }
    const QString channel = parseChannel(values.value(kChannel));
    QUrl feedUrl = urlAt(origin_, QStringLiteral("/s/%1").arg(channel));

    SourceSubscription sub;
    sub.kind = SourceKind::Telegram;
    sub.url = feedUrl.toString(QUrl::FullyEncoded);
    sub.urlKey = core::canonicalUrlKey(sub.url);
    sub.title = QLatin1Char('@') + channel;
    sub.pollIntervalMinutes = minPollMinutes(SourceKind::Telegram);
    return previewSubscription(fetcher_, std::move(sub));
}

// ---- HtmlScrapeAdapter

SourceForm HtmlScrapeAdapter::form() const {
    SourceForm form;
    form.id = QStringLiteral("html_scrape");
    form.group = SourceGroup::More;
    form.title = SourceText::tr("Web page (HTML)");
    form.description = SourceText::tr("Follow any web page without RSS using CSS selectors.");
    form.submitLabel = SourceText::tr("Add page");

    SourceField url;
    url.key = kUrl;
    url.label = SourceText::tr("Page address");
    url.placeholder = QStringLiteral("https://example.com/news");
    url.required = true;
    form.fields.append(url);

    SourceField item;
    item.key = kItem;
    item.type = SourceFieldType::Selector;
    item.label = SourceText::tr("Item selector");
    item.placeholder = QStringLiteral("article, .post");
    item.required = true;
    form.fields.append(item);

    auto optSel = [&](const QString& key, const QString& label, const QString& placeholder) {
        SourceField f;
        f.key = key;
        f.type = SourceFieldType::Selector;
        f.label = label;
        f.placeholder = placeholder;
        f.advanced = true;
        form.fields.append(f);
    };
    optSel(kTitle, SourceText::tr("Title selector"), QStringLiteral("h2"));
    optSel(kLink, SourceText::tr("Link selector"), QStringLiteral("a"));
    optSel(kSummary, SourceText::tr("Summary selector"), QStringLiteral("p"));
    optSel(kDate, SourceText::tr("Date selector"), QStringLiteral("time"));
    optSel(kImage, SourceText::tr("Image selector"), QStringLiteral("img"));

    SourceField df;
    df.key = kDateFormat;
    df.label = SourceText::tr("Date format");
    df.placeholder = QStringLiteral("dd/MM/yyyy");
    df.advanced = true;
    form.fields.append(df);
    return form;
}

std::optional<SourceValues> HtmlScrapeAdapter::valuesFromInput(const QString&) const {
    return std::nullopt;
}

QVector<SourceFieldError> HtmlScrapeAdapter::validate(const SourceValues& values) const {
    auto errors = missingFields(form(), values);
    if (!webUrlFrom(values.value(kUrl)).isValid()) {
        errors.append({kUrl, SourceText::tr("Enter a valid http(s) web address.")});
    }
    for (const QString& key : {kItem, kTitle, kLink, kSummary, kDate, kImage}) {
        const QString sel = values.value(key).trimmed();
        if (!sel.isEmpty() && !core::ScrapeDocument::isValidSelector(sel)) {
            errors.append({key, SourceText::tr("Enter a valid CSS selector.")});
        }
    }
    return errors;
}

QFuture<SourceResolveResult> HtmlScrapeAdapter::resolve(const SourceValues& values) {
    if (auto errors = validate(values); !errors.isEmpty()) {
        return resolvedWith(invalidInput(std::move(errors)));
    }
    const QUrl url = webUrlFrom(values.value(kUrl));
    QJsonObject cfg;
    for (const QString& key : {kItem, kTitle, kLink, kSummary, kDate, kImage, kDateFormat}) {
        const QString v = values.value(key).trimmed();
        if (!v.isEmpty()) cfg.insert(key, v);
    }

    SourceSubscription sub;
    sub.kind = SourceKind::HtmlScrape;
    sub.url = url.toString(QUrl::FullyEncoded);
    sub.urlKey = core::canonicalUrlKey(sub.url);
    sub.configJson = configText(cfg);
    sub.pollIntervalMinutes = minPollMinutes(SourceKind::HtmlScrape);
    return previewSubscription(fetcher_, std::move(sub));
}

// ---- ImapAdapter

QString ImapAdapter::secretKeyForFeed(qint64 feedId) {
    return QStringLiteral("imap.%1").arg(feedId);
}

QByteArray ImapAdapter::encodeBatch(const net::ImapFetchResult& fetched) {
    QJsonArray arr;
    for (const net::ImapMessage& msg : fetched.messages) {
        arr.append(QJsonObject{
            {QStringLiteral("uid"), static_cast<qint64>(msg.uid)},
            {QStringLiteral("rawBase64"), QString::fromLatin1(msg.raw.toBase64())},
        });
    }
    const QJsonObject root{
        {QStringLiteral("uidValidity"), static_cast<qint64>(fetched.uidValidity)},
        {QStringLiteral("lastUid"), static_cast<qint64>(fetched.lastUid)},
        {QStringLiteral("messages"), arr},
    };
    return QJsonDocument(root).toJson(QJsonDocument::Compact);
}

SourceForm ImapAdapter::form() const {
    SourceForm form;
    form.id = QStringLiteral("imap");
    form.group = SourceGroup::Feeds;
    form.title = SourceText::tr("Newsletter mailbox (IMAP)");
    form.description = SourceText::tr("Read newsletters directly from an IMAP folder over TLS.");
    form.submitLabel = SourceText::tr("Connect mailbox");

    SourceField host;
    host.key = kHost;
    host.label = SourceText::tr("IMAP server");
    host.placeholder = QStringLiteral("imap.example.com");
    host.required = true;
    form.fields.append(host);

    SourceField port;
    port.key = kPort;
    port.type = SourceFieldType::Number;
    port.label = SourceText::tr("Port");
    port.defaultValue = QStringLiteral("993");
    port.minimum = 1;
    port.maximum = 65535;
    port.advanced = true;
    form.fields.append(port);

    SourceField user;
    user.key = kUsername;
    user.label = SourceText::tr("Username");
    user.placeholder = QStringLiteral("newsletters@example.com");
    user.required = true;
    form.fields.append(user);

    SourceField pass;
    pass.key = kPassword;
    pass.type = SourceFieldType::Password;
    pass.label = SourceText::tr("App password");
    pass.help = SourceText::tr("Stored only in macOS Keychain, never in the database.");
    pass.required = true;
    form.fields.append(pass);

    SourceField box;
    box.key = kMailbox;
    box.label = SourceText::tr("Folder");
    box.defaultValue = QStringLiteral("INBOX");
    form.fields.append(box);
    return form;
}

std::optional<SourceValues> ImapAdapter::valuesFromInput(const QString&) const {
    return std::nullopt;
}

QVector<SourceFieldError> ImapAdapter::validate(const SourceValues& values) const {
    return missingFields(form(), values);
}

QFuture<net::ImapFetchResult> ImapAdapter::runSession(net::ImapRequest request) const {
    auto promise = std::make_shared<QPromise<net::ImapFetchResult>>();
    promise->start();
    QFuture<net::ImapFetchResult> future = promise->future();

    auto* thread = new QThread;
    net::ImapSessionOptions options = imapOptions_;
    if (allowLocalNetwork_ && allowLocalNetwork_()) options.policy.allowPrivate = true;
    auto* session = new net::ImapSession(options);
    session->moveToThread(thread);

    QObject::connect(thread, &QThread::started, session,
                     [session, request = std::move(request), promise, thread]() mutable {
                         session->fetchNew(std::move(request))
                             .then(session,
                                   [session, promise, thread](const net::ImapFetchResult& res) {
                                       promise->addResult(res);
                                       promise->finish();
                                       session->deleteLater();
                                       thread->quit();
                                   });
                     });
    QObject::connect(thread, &QThread::finished, thread, &QObject::deleteLater);
    thread->start();
    return future;
}

QFuture<SourceResolveResult> ImapAdapter::resolve(const SourceValues& values) {
    if (auto errors = validate(values); !errors.isEmpty()) {
        return resolvedWith(invalidInput(std::move(errors)));
    }

    const QString host = values.value(kHost).trimmed();
    const quint16 port = static_cast<quint16>(
        values.value(kPort).trimmed().isEmpty() ? 993 : values.value(kPort).toInt());
    const QString username = values.value(kUsername).trimmed();
    const QString password = values.value(kPassword);
    const QString mailbox = values.value(kMailbox).trimmed().isEmpty()
                                ? QStringLiteral("INBOX")
                                : values.value(kMailbox).trimmed();

    net::ImapRequest req;
    req.host = host;
    req.port = port;
    req.username = username;
    req.password = password;
    req.mailbox = mailbox;

    return runSession(req).then([host, port, username, password,
                                 mailbox](const net::ImapFetchResult& res) {
        SourceResolveResult out;
        if (res.status == net::ImapStatus::Canceled) {
            out.status = SourceResolveStatus::Canceled;
            return out;
        }
        if (res.status != net::ImapStatus::Ok) {
            out.error = res.errorMessage.isEmpty()
                            ? SourceText::tr("Could not connect to the IMAP mailbox.")
                            : imapErrorText(res);
            return out;
        }

        const QString uri = QStringLiteral("imaps://%1@%2:%3/%4")
                                .arg(QString::fromUtf8(QUrl::toPercentEncoding(username)), host)
                                .arg(port)
                                .arg(QString::fromUtf8(QUrl::toPercentEncoding(mailbox)));
        // No cursor yet: the first poll has to store the posts this preview shows.
        const QJsonObject cfg{
            {kHost, host},
            {kPort, static_cast<int>(port)},
            {kUsername, username},
            {kMailbox, mailbox},
        };

        SourceSubscription sub;
        sub.kind = SourceKind::Imap;
        sub.url = uri;
        sub.urlKey = QStringLiteral("imap:%1:%2:%3:%4")
                         .arg(host.toLower())
                         .arg(port)
                         .arg(username.toLower(), mailbox);
        sub.title = QStringLiteral("%1 (%2)").arg(mailbox, username);
        sub.configJson = configText(cfg);
        sub.pollIntervalMinutes = minPollMinutes(SourceKind::Imap);
        sub.secret = password;

        Feed dummy;
        dummy.url = uri;
        dummy.title = sub.title;
        dummy.sourceKind = SourceKind::Imap;
        dummy.sourceConfigJson = sub.configJson;
        net::FetchResult fakeResp;
        fakeResp.status = net::FetchStatus::Ok;
        fakeResp.httpStatus = 200;
        fakeResp.body = std::make_shared<const QByteArray>(encodeBatch(res));
        fakeResp.contentType = QStringLiteral("application/x-tide-imap-batch");
        ParsedSource parsed = parseSource(dummy, fakeResp, QDateTime::currentSecsSinceEpoch());

        out.status = SourceResolveStatus::Ok;
        out.subscription = std::move(sub);
        out.preview = std::move(parsed.feed);
        return out;
    });
}

QFuture<net::FetchResult> ImapAdapter::fetch(const Feed& feed, net::FetchRequest) {
    auto failResult = [](net::FetchStatus status, const QString& message) {
        QPromise<net::FetchResult> p;
        p.start();
        net::FetchResult r;
        r.status = status;
        r.errorMessage = message;
        p.addResult(std::move(r));
        p.finish();
        return p.future();
    };

    const auto cfg = configObject(feed.sourceConfigJson);
    if (!cfg) {
        return failResult(net::FetchStatus::NetworkError,
                          SourceText::tr("The IMAP mailbox settings are missing or invalid."));
    }
    if (keychain_ == nullptr) {
        return failResult(net::FetchStatus::NetworkError,
                          SourceText::tr("Keychain is unavailable for IMAP credentials."));
    }
    QString keyErr;
    const auto password = keychain_->getSecret(secretKeyForFeed(feed.id), &keyErr);
    if (!password || password->isEmpty()) {
        return failResult(net::FetchStatus::HttpError,
                          SourceText::tr("IMAP password not found in Keychain."));
    }

    net::ImapRequest req;
    req.host = cfg->value(kHost).toString();
    req.port = static_cast<quint16>(cfg->value(kPort).toInt(993));
    req.username = cfg->value(kUsername).toString();
    req.password = *password;
    req.mailbox = cfg->value(kMailbox).toString(QStringLiteral("INBOX"));
    req.uidValidity = static_cast<quint32>(cfg->value(QLatin1String("uidValidity")).toInteger(0));
    req.lastUid = static_cast<quint32>(cfg->value(QLatin1String("lastUid")).toInteger(0));

    return runSession(req).then([url = QUrl(feed.url)](const net::ImapFetchResult& res) {
        net::FetchResult out;
        out.finalUrl = url;
        if (res.status == net::ImapStatus::Ok) {
            out.status = net::FetchStatus::Ok;
            out.httpStatus = 200;
            out.contentType = QStringLiteral("application/x-tide-imap-batch");
            out.body = std::make_shared<const QByteArray>(encodeBatch(res));
            return out;
        }
        switch (res.status) {
            case net::ImapStatus::BlockedHost:
                out.status = net::FetchStatus::BlockedUrl;
                break;
            case net::ImapStatus::Timeout:
                out.status = net::FetchStatus::Timeout;
                break;
            case net::ImapStatus::Canceled:
                out.status = net::FetchStatus::Canceled;
                break;
            case net::ImapStatus::AuthError:
                out.status = net::FetchStatus::HttpError;
                out.httpStatus = 401;
                break;
            default:
                out.status = net::FetchStatus::NetworkError;
                break;
        }
        out.errorMessage = imapErrorText(res);
        return out;
    });
}

}  // namespace tide::services
