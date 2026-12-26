#include "services/sources/url_recipes.h"

#include <QCoreApplication>
#include <QRegularExpression>
#include <QUrlQuery>

#include "core/url.h"

namespace tide::services {
namespace {

// A context of its own, spelled so that lupdate finds the strings.
struct Text {
    Q_DECLARE_TR_FUNCTIONS(UrlRecipes)
};

const QString kUrl = QStringLiteral("url");
const QString kCommunity = QStringLiteral("community");
const QString kSort = QStringLiteral("sort");

// Reddit answers 429 to faster polling.
constexpr int kRedditMinutes = 30;

SourceSubscription plainFeed(const QUrl& url) {
    SourceSubscription subscription;
    subscription.kind = SourceKind::Rss;
    subscription.url = url.toString(QUrl::FullyEncoded);
    subscription.urlKey = core::canonicalUrlKey(subscription.url);
    return subscription;
}

QVector<SourceFieldError> checkUrl(const SourceForm& form, const SourceValues& values,
                                   const std::function<bool(const QString&)>& isRight,
                                   const QString& message) {
    QVector<SourceFieldError> errors = missingFields(form, values);
    if (errors.isEmpty() && !isRight(values.value(kUrl))) errors.append({kUrl, message});
    return errors;
}

bool isGoogleAlert(const QString& input) {
    const QUrl url = webUrlFrom(input);
    static const QRegularExpression path(QStringLiteral("^/alerts/feeds/\\d+/\\d+$"));
    const QString host = url.host();
    return (host.startsWith(QLatin1String("www.google.")) || host.startsWith(QLatin1String("google.")))
           && path.match(url.path()).hasMatch();
}

SourceResolveResult invalid(QVector<SourceFieldError> errors) {
    SourceResolveResult result;
    result.status = SourceResolveStatus::InvalidInput;
    result.fieldErrors = std::move(errors);
    return result;
}

}  // namespace

// ---- Any feed ---------------------------------------------------------------------------------

SourceForm WebFeedRecipe::form() const {
    SourceForm form;
    form.id = QStringLiteral("web");
    form.group = SourceGroup::Feeds;
    form.title = Text::tr("Website or RSS feed");
    form.description = Text::tr("Follow any site that offers an RSS, Atom or JSON feed.");
    form.submitLabel = Text::tr("Add feed");
    SourceField url;
    url.key = kUrl;
    url.label = Text::tr("Address");
    url.placeholder = QStringLiteral("https://example.com/feed.xml");
    url.required = true;
    form.fields = {url};
    return form;
}

std::optional<SourceValues> WebFeedRecipe::valuesFromInput(const QString& input) const {
    if (!webUrlFrom(input).isValid()) return std::nullopt;
    return SourceValues{{kUrl, input.trimmed()}};
}

QVector<SourceFieldError> WebFeedRecipe::validate(const SourceValues& values) const {
    return checkUrl(form(), values, [](const QString& text) { return webUrlFrom(text).isValid(); },
                    Text::tr("Enter a web address, such as example.com."));
}

QFuture<SourceResolveResult> WebFeedRecipe::resolve(const SourceValues& values) {
    if (auto errors = validate(values); !errors.isEmpty()) return resolvedWith(invalid(errors));
    return previewSubscription(fetcher_, plainFeed(webUrlFrom(values.value(kUrl))));
}

// ---- Reddit -----------------------------------------------------------------------------------

SourceForm RedditRecipe::form() const {
    SourceForm form;
    form.id = QStringLiteral("reddit");
    form.group = SourceGroup::Social;
    form.title = Text::tr("Reddit");
    form.description = Text::tr("Posts from a community or a user.");
    form.submitLabel = Text::tr("Follow");
    SourceField community;
    community.key = kCommunity;
    community.label = Text::tr("Community or user");
    community.placeholder = QStringLiteral("r/vietnam");
    community.help = Text::tr("Type r/name for a community, u/name for a user, or paste an address.");
    community.required = true;
    SourceField sort;
    sort.key = kSort;
    sort.type = SourceFieldType::Choice;
    sort.label = Text::tr("Posts");
    sort.defaultValue = QStringLiteral("hot");
    sort.choices = {{QStringLiteral("hot"), Text::tr("Popular now")},
                    {QStringLiteral("new"), Text::tr("Newest")},
                    {QStringLiteral("top"), Text::tr("Best of the day")}};
    form.fields = {community, sort};
    return form;
}

QUrl RedditRecipe::feedUrl(const QUrl& page, const QUrl& origin) {
    static const QRegularExpression name(QStringLiteral("^[A-Za-z0-9_+-]{2,100}$"));
    QStringList parts = pathParts(page);
    if (parts.size() < 2 || !name.match(parts.at(1)).hasMatch()) return {};
    const QString section = parts.at(0).toLower();
    QUrl url = origin;
    if (section == QLatin1String("u") || section == QLatin1String("user")) {
        url.setPath(QLatin1String("/user/") + parts.at(1) + QLatin1String("/.rss"));
        return url;
    }
    if (section != QLatin1String("r")) return {};
    QString path = QLatin1String("/r/") + parts.at(1);
    const QString tail = parts.value(2).toLower();
    if (tail == QLatin1String("comments") && parts.size() >= 4) {
        path += QLatin1String("/comments/") + parts.at(3);
    } else if (tail == QLatin1String("new") || tail == QLatin1String("top")) {
        path += QLatin1Char('/') + tail;
    }
    url.setPath(path + QLatin1String("/.rss"));
    if (tail == QLatin1String("top")) url.setQuery(QStringLiteral("t=day"));
    return url;
}

std::optional<SourceValues> RedditRecipe::valuesFromInput(const QString& input) const {
    static const QRegularExpression shorthand(
        QStringLiteral("^/?(r|u|user)/([A-Za-z0-9_+-]{2,100})/?$"));
    const QString text = input.trimmed();
    if (const auto match = shorthand.match(text); match.hasMatch()) {
        return SourceValues{{kCommunity, match.captured(1).left(1) + QLatin1Char('/')
                                             + match.captured(2)}};
    }
    const QUrl url = webUrlFrom(text);
    if (!isHost(url, "reddit.com") || feedUrl(url, origin_).isEmpty()) return std::nullopt;
    const QStringList parts = pathParts(url);
    // A post keeps its address: the short form names a community or a user.
    if (parts.value(2) == QLatin1String("comments")) return SourceValues{{kCommunity, text}};
    SourceValues values{
        {kCommunity, parts.at(0).left(1).toLower() + QLatin1Char('/') + parts.at(1)}};
    const QString sort = parts.value(2).toLower();
    if (sort == QLatin1String("new") || sort == QLatin1String("top")) values.insert(kSort, sort);
    return values;
}

QVector<SourceFieldError> RedditRecipe::validate(const SourceValues& values) const {
    QVector<SourceFieldError> errors = missingFields(form(), values);
    if (errors.isEmpty() && !valuesFromInput(values.value(kCommunity))) {
        errors.append({kCommunity, Text::tr("Type r/name for a community or u/name for a user.")});
    }
    return errors;
}

QFuture<SourceResolveResult> RedditRecipe::resolve(const SourceValues& values) {
    if (auto errors = validate(values); !errors.isEmpty()) return resolvedWith(invalid(errors));
    const QString community = valuesFromInput(values.value(kCommunity))->value(kCommunity);
    QUrl page = webUrlFrom(community);
    if (!isHost(page, "reddit.com")) {
        QString path = QLatin1Char('/') + community;
        const QString sort = values.value(kSort);
        if (sort == QLatin1String("new") || sort == QLatin1String("top")) {
            path += QLatin1Char('/') + sort;
        }
        page = urlAt(origin_, path);
    }
    SourceSubscription subscription = plainFeed(feedUrl(page, origin_));
    subscription.title = community;
    subscription.pollIntervalMinutes = kRedditMinutes;
    return previewSubscription(fetcher_, subscription);
}

// ---- Google Alerts ----------------------------------------------------------------------------

SourceForm GoogleAlertsRecipe::form() const {
    SourceForm form;
    form.id = QStringLiteral("google_alerts");
    form.group = SourceGroup::More;
    form.title = Text::tr("Google Alerts");
    form.description = Text::tr("New search results for a phrase you watch.");
    form.submitLabel = Text::tr("Add alert");
    SourceField url;
    url.key = kUrl;
    url.label = Text::tr("Feed address of the alert");
    url.placeholder = QStringLiteral("https://www.google.com/alerts/feeds/123/456");
    url.help = Text::tr("On google.com/alerts, create an alert, open Show options and set Deliver to to "
                  "RSS feed. Then copy the address of the RSS icon beside the alert.");
    url.required = true;
    form.fields = {url};
    return form;
}

std::optional<SourceValues> GoogleAlertsRecipe::valuesFromInput(const QString& input) const {
    if (!isGoogleAlert(input)) return std::nullopt;
    return SourceValues{{kUrl, input.trimmed()}};
}

QVector<SourceFieldError> GoogleAlertsRecipe::validate(const SourceValues& values) const {
    return checkUrl(form(), values, isGoogleAlert,
                    Text::tr("This is not the address of an alert's RSS feed."));
}

QFuture<SourceResolveResult> GoogleAlertsRecipe::resolve(const SourceValues& values) {
    if (auto errors = validate(values); !errors.isEmpty()) return resolvedWith(invalid(errors));
    return previewSubscription(fetcher_, plainFeed(webUrlFrom(values.value(kUrl))));
}

// ---- Calendars --------------------------------------------------------------------------------

SourceForm CalendarRecipe::form() const {
    SourceForm form;
    form.id = QStringLiteral("calendar");
    form.group = SourceGroup::More;
    form.title = Text::tr("Calendar");
    form.description = Text::tr("Events from Google Calendar, iCloud, Outlook or any .ics address.");
    form.submitLabel = Text::tr("Add calendar");
    SourceField url;
    url.key = kUrl;
    url.label = Text::tr("Calendar address");
    url.placeholder = QStringLiteral("https://example.com/calendar.ics");
    url.help = Text::tr("In Google Calendar, open the calendar's settings and copy an address in iCal "
                  "format from Integrate calendar. Anyone who has a secret address can read the "
                  "calendar, so do not share it.");
    url.required = true;
    form.fields = {url};
    return form;
}

QUrl CalendarRecipe::calendarUrl(const QString& input) {
    QString text = input.trimmed();
    if (text.startsWith(QLatin1String("webcal://"), Qt::CaseInsensitive)) {
        text = QLatin1String("https://") + text.mid(9);
    } else if (text.startsWith(QLatin1String("webcals://"), Qt::CaseInsensitive)) {
        text = QLatin1String("https://") + text.mid(10);
    }
    QUrl url = webUrlFrom(text);
    if (!isHost(url, "calendar.google.com")) return url;
    // The page of a public calendar: .../calendar/embed?src=<id> or .../calendar/u/0?cid=<base64>.
    const QUrlQuery query(url);
    QString id = query.queryItemValue(QStringLiteral("src"), QUrl::FullyDecoded);
    if (id.isEmpty()) {
        const QByteArray cid =
            query.queryItemValue(QStringLiteral("cid"), QUrl::FullyDecoded).toLatin1();
        id = cid.contains('@') ? QString::fromLatin1(cid)
                               : QString::fromUtf8(QByteArray::fromBase64(cid));
    }
    if (!id.contains(QLatin1Char('@')) || id.contains(QLatin1Char('/'))) return url;
    QUrl ics;
    ics.setScheme(QStringLiteral("https"));
    ics.setHost(QStringLiteral("calendar.google.com"));
    ics.setPath(QLatin1String("/calendar/ical/") + QString::fromLatin1(QUrl::toPercentEncoding(id))
                    + QLatin1String("/public/basic.ics"),
                QUrl::TolerantMode);
    return ics;
}

std::optional<SourceValues> CalendarRecipe::valuesFromInput(const QString& input) const {
    const QString text = input.trimmed();
    const QUrl url = calendarUrl(text);
    const bool isCalendar = text.startsWith(QLatin1String("webcal"), Qt::CaseInsensitive)
                            || url.path().endsWith(QLatin1String(".ics"), Qt::CaseInsensitive);
    if (!url.isValid() || !isCalendar) return std::nullopt;
    return SourceValues{{kUrl, text}};
}

QVector<SourceFieldError> CalendarRecipe::validate(const SourceValues& values) const {
    return checkUrl(form(), values, [](const QString& text) { return calendarUrl(text).isValid(); },
                    Text::tr("Enter the calendar's web address."));
}

QFuture<SourceResolveResult> CalendarRecipe::resolve(const SourceValues& values) {
    if (auto errors = validate(values); !errors.isEmpty()) return resolvedWith(invalid(errors));
    return previewSubscription(fetcher_, plainFeed(calendarUrl(values.value(kUrl))))
        .then([](SourceResolveResult result) {
            if (result.status == SourceResolveStatus::Failed) {
                result.error = Text::tr("No calendar was found at this address.") + QLatin1Char(' ')
                               + result.error;
            }
            return result;
        });
}

}  // namespace tide::services
