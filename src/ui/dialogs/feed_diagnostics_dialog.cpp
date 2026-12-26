#include "ui/dialogs/feed_diagnostics_dialog.h"

#include <QDateTime>
#include <QFormLayout>
#include <QFrame>
#include <QFuture>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QLocale>
#include <QMessageBox>
#include <QPushButton>
#include <QTableWidget>
#include <QVBoxLayout>
#include <QtConcurrentRun>

#include <algorithm>
#include <utility>

#include "core/log_redact.h"
#include "net/http_fetcher.h"
#include "services/fetch_scheduler.h"
#include "services/library.h"
#include "services/sources/source_parser.h"
#include "services/sources/source_registry.h"
#include "storage/repositories/feed_repository.h"
#include "storage/repositories/rule_repository.h"
#include "storage/repositories/statement.h"
#include "storage/repositories/transaction.h"
#include "storage/storage_engine.h"
#include "ui/sidebar/sidebar_dialogs.h"
#include "ui/theme.h"
#include "ui/widgets/accessibility.h"
#include "ui/widgets/buttons.h"

namespace tide::ui {
namespace {

const QString kDash = QStringLiteral("—");

QString formatTimestamp(qint64 epoch) {
    if (epoch <= 0) return kDash;
    return QLocale().toString(QDateTime::fromSecsSinceEpoch(epoch), QLocale::ShortFormat);
}

QString formatBytes(qint64 bytes) {
    if (bytes < 0) return kDash;
    return QLocale().formattedDataSize(bytes);
}

QString formatDuration(qint64 startedAt, qint64 finishedAt) {
    if (startedAt <= 0 || finishedAt < startedAt) return kDash;
    return QStringLiteral("%1 s").arg(finishedAt - startedAt);
}

QString sourceKindLabel(SourceKind kind) {
    switch (kind) {
    case SourceKind::Rss: return QStringLiteral("RSS / Atom / JSON Feed");
    case SourceKind::YouTube: return QStringLiteral("YouTube");
    case SourceKind::Mastodon: return QStringLiteral("Mastodon");
    case SourceKind::Bluesky: return QStringLiteral("Bluesky");
    case SourceKind::Telegram: return QStringLiteral("Telegram");
    case SourceKind::GoogleNews: return QStringLiteral("Google News");
    case SourceKind::HtmlScrape: return QStringLiteral("HTML Scrape");
    case SourceKind::Imap: return QStringLiteral("IMAP Newsletter");
    }
    return QStringLiteral("RSS");
}

// An address without its user name, password or tokens; other text is returned as it is.
QString withoutSecrets(const QString& text) {
    return text.contains(QLatin1String("://")) ? core::redactUrlForLog(QUrl(text)) : text;
}

// The settings the source adapter stored, one per line. They never hold a secret by contract;
// a key that sounds like one is left out all the same.
QStringList configLines(const QString& json) {
    static const QStringList kSecretNames{QStringLiteral("password"), QStringLiteral("secret"),
                                          QStringLiteral("token")};
    QStringList lines;
    const QJsonObject config = QJsonDocument::fromJson(json.toUtf8()).object();
    for (auto it = config.begin(); it != config.end(); ++it) {
        bool secret = false;
        for (const QString& name : kSecretNames) {
            secret = secret || it.key().contains(name, Qt::CaseInsensitive);
        }
        if (secret) continue;
        const QJsonValue value = it.value();
        const QString text = value.isString() ? value.toString()
                                              : value.toVariant().toString();
        if (!text.isEmpty()) {
            lines << QStringLiteral("%1: %2").arg(it.key(), withoutSecrets(text));
        }
    }
    return lines;
}

// The stored spelling of feed.source_kind when this version does not know it; reading a feed row
// turns such a value into a plain web feed, so it has to be asked for separately.
std::optional<storage::StorageError> unknownSourceKind(storage::Database& db, qint64 feedId,
                                                       QString* out) {
    static const QStringList kKnown{
        QStringLiteral("rss"),         QStringLiteral("youtube"),  QStringLiteral("mastodon"),
        QStringLiteral("bluesky"),     QStringLiteral("telegram"), QStringLiteral("google_news"),
        QStringLiteral("html_scrape"), QStringLiteral("imap")};
    storage::Statement statement(db, "SELECT source_kind FROM feed WHERE id = ?1",
                                 "feed source kind");
    if (auto failure = statement.failure()) return failure;
    if (auto failure = statement.bind(1, feedId)) return failure;
    bool row = false;
    if (auto failure = statement.step(&row)) return failure;
    if (row && !kKnown.contains(statement.text(0))) *out = statement.text(0);
    return std::nullopt;
}

struct LoadedDiagnostics {
    Feed feed;
    QString unknownKind;
    bool found = false;
    QVector<storage::FetchLogRow> rows;
    qint64 existingFeedId = 0;  // A redirect collision that is still open.
    QString existingTitle;
    QHash<qint64, QString> ruleNames;
    int scopedRules = 0;
    QString error;
};

}  // namespace

FeedDiagnosticsDialog::FeedDiagnosticsDialog(qint64 feedId, const AppContext& context,
                                             QWidget* parent)
    : QDialog(parent), feedId_(feedId), context_(context) {
    setWindowTitle(tr("Feed Diagnostics"));
    setMinimumSize(720, 560);

    auto* root = new QVBoxLayout(this);
    root->setSpacing(10);

    // 301/308 permanent-redirect collision banner (hidden until conflict is set).
    redirectBanner_ = new QFrame(this);
    redirectBanner_->setObjectName(QStringLiteral("feed_diag.redirect_banner"));
    redirectBanner_->setFrameShape(QFrame::StyledPanel);
    auto* redirectLayout = new QHBoxLayout(redirectBanner_);
    redirectLabel_ = new QLabel(redirectBanner_);
    redirectLabel_->setWordWrap(true);
    redirectMergeButton_ = new QPushButton(tr("Merge into Existing"), redirectBanner_);
    redirectRemoveButton_ = new QPushButton(tr("Remove This Feed"), redirectBanner_);
    connect(redirectMergeButton_, &QPushButton::clicked, this, [this] {
        if (conflictFeedId_ > 0) emit redirectMergeRequested(feedId_, conflictFeedId_);
    });
    connect(redirectRemoveButton_, &QPushButton::clicked, this,
            [this] { emit redirectRemoveRequested(feedId_); });
    redirectMergeButton_->setObjectName(QStringLiteral("feed_diag.merge"));
    redirectRemoveButton_->setObjectName(QStringLiteral("feed_diag.remove"));
    redirectMergeButton_->setAutoDefault(false);
    redirectRemoveButton_->setAutoDefault(false);
    connect(this, &FeedDiagnosticsDialog::redirectMergeRequested, this,
            [this](qint64, qint64 existing) { mergeIntoExisting(existing); });
    connect(this, &FeedDiagnosticsDialog::redirectRemoveRequested, this,
            &FeedDiagnosticsDialog::removeThisFeed);
    redirectLayout->addWidget(redirectLabel_, 1);
    redirectLayout->addWidget(redirectMergeButton_);
    redirectLayout->addWidget(redirectRemoveButton_);
    redirectBanner_->hide();
    root->addWidget(redirectBanner_);

    // Slow rule warning area (hidden until populated).
    slowRuleBanner_ = new QFrame(this);
    slowRuleBanner_->setObjectName(QStringLiteral("feed_diag.slow_rules"));
    slowRuleBanner_->setFrameShape(QFrame::StyledPanel);
    auto* slowLayout = new QVBoxLayout(slowRuleBanner_);
    slowRuleLabel_ = new QLabel(slowRuleBanner_);
    slowRuleLabel_->setWordWrap(true);
    slowLayout->addWidget(slowRuleLabel_);
    slowRuleBanner_->hide();
    root->addWidget(slowRuleBanner_);

    unknownKindLabel_ = new QLabel(this);
    unknownKindLabel_->setObjectName(QStringLiteral("feed_diag.unknown_kind"));
    unknownKindLabel_->setTextFormat(Qt::PlainText);
    unknownKindLabel_->setWordWrap(true);
    unknownKindLabel_->hide();
    root->addWidget(unknownKindLabel_);

    // Metadata grid.
    auto* form = new QFormLayout;
    form->setFieldGrowthPolicy(QFormLayout::ExpandingFieldsGrow);
    form->setSpacing(6);

    const auto makeValue = [this]() {
        auto* label = new QLabel(kDash, this);
        label->setWordWrap(true);
        label->setTextInteractionFlags(Qt::TextSelectableByMouse);
        return label;
    };

    urlValue_ = makeValue();
    urlValue_->setObjectName(QStringLiteral("feed_diag.url"));
    urlKeyValue_ = makeValue();
    urlKeyValue_->setObjectName(QStringLiteral("feed_diag.url_key"));
    etagValue_ = makeValue();
    etagValue_->setObjectName(QStringLiteral("feed_diag.etag"));
    lastModifiedValue_ = makeValue();
    lastModifiedValue_->setObjectName(QStringLiteral("feed_diag.last_modified"));
    nextFetchValue_ = makeValue();
    nextFetchValue_->setObjectName(QStringLiteral("feed_diag.next_fetch_at"));
    lastFetchValue_ = makeValue();
    errorCountValue_ = makeValue();
    errorCountValue_->setObjectName(QStringLiteral("feed_diag.error_count"));
    lastErrorValue_ = makeValue();
    statusValue_ = makeValue();
    statusValue_->setObjectName(QStringLiteral("feed_diag.status"));

    form->addRow(tr("URL:"), urlValue_);
    form->addRow(tr("Canonical Key:"), urlKeyValue_);
    form->addRow(tr("Status:"), statusValue_);
    form->addRow(tr("ETag:"), etagValue_);
    form->addRow(tr("Last-Modified:"), lastModifiedValue_);
    form->addRow(tr("Last Fetch:"), lastFetchValue_);
    form->addRow(tr("Next Fetch:"), nextFetchValue_);
    form->addRow(tr("Error Count:"), errorCountValue_);
    form->addRow(tr("Last Error:"), lastErrorValue_);
    root->addLayout(form);

    // Source adapter diagnostics slot.
    sourceSlot_ = new QWidget(this);
    sourceSlot_->setObjectName(QStringLiteral("feed_diag.source_slot"));
    auto* sourceLayout = new QVBoxLayout(sourceSlot_);
    sourceLayout->setContentsMargins(0, 0, 0, 0);
    sourceDiagLabel_ = new QLabel(sourceSlot_);
    sourceDiagLabel_->setObjectName(QStringLiteral("feed_diag.source"));
    sourceDiagLabel_->setTextFormat(Qt::PlainText);
    sourceDiagLabel_->setWordWrap(true);
    sourceDiagLabel_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    sourceLayout->addWidget(sourceDiagLabel_);
    root->addWidget(sourceSlot_);

    testResult_ = new QLabel(this);
    testResult_->setObjectName(QStringLiteral("feed_diag.test_result"));
    testResult_->setTextFormat(Qt::PlainText);
    testResult_->setWordWrap(true);
    testResult_->hide();
    root->addWidget(testResult_);

    // Recent fetch_log rows (up to 50).
    auto* logHeader = new QLabel(tr("Recent Fetch Log (last %1 attempts):").arg(kMaxFetchLogRows),
                                 this);
    root->addWidget(logHeader);

    fetchLogTable_ = new QTableWidget(0, 6, this);
    fetchLogTable_->setObjectName(QStringLiteral("feed_diag.fetch_log"));
    fetchLogTable_->setAccessibleName(tr("Recent fetches"));
    fetchLogTable_->setHorizontalHeaderLabels(
        {tr("Started"), tr("Duration"), tr("HTTP"), tr("Bytes"), tr("Items"), tr("Error")});
    fetchLogTable_->verticalHeader()->setVisible(false);
    fetchLogTable_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    fetchLogTable_->setSelectionBehavior(QAbstractItemView::SelectRows);
    fetchLogTable_->horizontalHeader()->setSectionResizeMode(0, QHeaderView::ResizeToContents);
    fetchLogTable_->horizontalHeader()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
    fetchLogTable_->horizontalHeader()->setSectionResizeMode(2, QHeaderView::ResizeToContents);
    fetchLogTable_->horizontalHeader()->setSectionResizeMode(3, QHeaderView::ResizeToContents);
    fetchLogTable_->horizontalHeader()->setSectionResizeMode(4, QHeaderView::ResizeToContents);
    fetchLogTable_->horizontalHeader()->setSectionResizeMode(5, QHeaderView::Stretch);
    root->addWidget(fetchLogTable_, 1);

    errorBanner_ = new QLabel(this);
    errorBanner_->setWordWrap(true);
    errorBanner_->hide();
    root->addWidget(errorBanner_);

    auto* buttons = new QHBoxLayout;
    resetFetchButton_ = new QPushButton(tr("Reset Errors && Fetch Now"), this);
    resetFetchButton_->setObjectName(QStringLiteral("feed_diag.reset_fetch"));
    resetFetchButton_->setEnabled(false);
    connect(resetFetchButton_, &QPushButton::clicked, this,
            &FeedDiagnosticsDialog::resetErrorsAndFetchNow);

    toggleDisableButton_ = new QPushButton(tr("Disable"), this);
    toggleDisableButton_->setObjectName(QStringLiteral("feed_diag.toggle_disable"));
    toggleDisableButton_->setEnabled(false);
    connect(toggleDisableButton_, &QPushButton::clicked, this,
            &FeedDiagnosticsDialog::toggleDisabled);

    testButton_ = new QPushButton(tr("Test Now"), this);
    testButton_->setObjectName(QStringLiteral("feed_diag.test_now"));
    testButton_->setEnabled(false);
    testButton_->setAutoDefault(false);
    testButton_->setVisible(canTest());
    connect(testButton_, &QPushButton::clicked, this, &FeedDiagnosticsDialog::testNow);

    closeButton_ = new QPushButton(tr("Close"), this);
    closeButton_->setDefault(true);
    connect(closeButton_, &QPushButton::clicked, this, &QDialog::accept);

    buttons->addWidget(testButton_);
    buttons->addWidget(resetFetchButton_);
    buttons->addWidget(toggleDisableButton_);
    buttons->addStretch();
    buttons->addWidget(closeButton_);
    root->addLayout(buttons);

    if (context_.scheduler != nullptr) {
        connect(context_.scheduler, &services::FetchScheduler::redirectConflict, this,
                [this](qint64 conflictingId, qint64 existingId) {
                    if (conflictingId != feedId_) return;
                    setRedirectConflict(existingId, tr("Feed #%1").arg(existingId));
                    if (context_.engine == nullptr) return;
                    context_.engine
                        ->submit(storage::StoragePriority::Interactive,
                                 [existingId](storage::StorageContext& context) -> QString {
                                     Feed existing;
                                     bool found = false;
                                     if (storage::FeedRepository(context.db)
                                             .get(existingId, &existing, &found)) {
                                         return {};
                                     }
                                     return found ? existing.displayTitle() : QString();
                                 })
                        .then(this, [this, existingId](QFuture<QString> future) {
                            if (conflictFeedId_ != existingId || future.resultCount() == 0) return;
                            const QString title = future.result();
                            if (!title.isEmpty()) setRedirectConflict(existingId, title);
                        });
                });
    }
    if (context_.theme != nullptr) {
        connect(context_.theme, &ThemeManager::changed, this, &FeedDiagnosticsDialog::applyTheme);
    }
    if (context_.activity != nullptr) {
        connect(context_.activity, &IngestActivity::changed, this, [this] {
            const auto& slow = context_.activity->slowRules();
            // A rule that has not been seen needs its name read first.
            for (auto it = slow.cbegin(); it != slow.cend(); ++it) {
                if (!ruleNames_.contains(it.key())) return reload();
            }
            if (loaded_) renderSlowRules();
        });
    }
    applyTheme();
    orderFocusByLayout(this);
    reload();
}

int FeedDiagnosticsDialog::fetchLogRowCount() const {
    return fetchLogTable_->rowCount();
}

void FeedDiagnosticsDialog::setRedirectConflict(qint64 existingFeedId,
                                                const QString& existingFeedTitle) {
    conflictFeedId_ = existingFeedId;
    existingTitle_ = existingFeedTitle;
    redirectLabel_->setText(
        tr("This feed permanently redirected (HTTP 301/308) to a URL already subscribed as "
           "\"%1\".").arg(existingFeedTitle));
    redirectBanner_->show();
}

void FeedDiagnosticsDialog::clearRedirectConflict() {
    conflictFeedId_ = 0;
    redirectBanner_->hide();
}

void FeedDiagnosticsDialog::addSlowRuleWarning(qint64 ruleId, const QString& ruleName,
                                               qint64 elapsedMs) {
    const QString label = ruleName.isEmpty() ? tr("Rule #%1").arg(ruleId) : ruleName;
    slowRuleWarnings_.append(
        tr("Slow rule \"%1\" took %2 ms during ingest.").arg(label).arg(elapsedMs));
    slowRuleLabel_->setText(slowRuleWarnings_.join(QLatin1Char('\n')));
    slowRuleBanner_->show();
}

void FeedDiagnosticsDialog::clearSlowRuleWarnings() {
    slowRuleWarnings_.clear();
    slowRuleLabel_->clear();
    slowRuleBanner_->hide();
}

void FeedDiagnosticsDialog::setSourceDiagnosticsText(const QString& text) {
    hasCustomSourceDiag_ = !text.isEmpty();
    sourceDiagLabel_->setText(text);
    sourceSlot_->setVisible(!text.isEmpty());
}

void FeedDiagnosticsDialog::reload() {
    if (context_.engine == nullptr) {
        errorBanner_->setText(tr("Storage service is unavailable."));
        errorBanner_->show();
        return;
    }

    const qint64 id = feedId_;
    context_.engine
        ->submit(storage::StoragePriority::Interactive,
                 [id](storage::StorageContext& context) {
                     LoadedDiagnostics out;
                     if (auto err = storage::FeedRepository(context.db).get(id, &out.feed,
                                                                            &out.found)) {
                         out.error = err->message;
                         return out;
                     }
                     if (!out.found) {
                         out.error = QStringLiteral("Feed not found.");
                         return out;
                     }
                     if (auto err = unknownSourceKind(context.db, id, &out.unknownKind)) {
                         out.error = err->message;
                         return out;
                     }
                     if (auto err = storage::FetchLogRepository(context.db)
                                        .recent(id, kMaxFetchLogRows, &out.rows)) {
                         out.error = err->message;
                         return out;
                     }
                     storage::FeedRepository feeds(context.db);
                     if (auto err = feeds.redirectConflict(id, &out.existingFeedId)) {
                         out.error = err->message;
                         return out;
                     }
                     if (out.existingFeedId != 0) {
                         Feed existing;
                         bool found = false;
                         if (auto err = feeds.get(out.existingFeedId, &existing, &found)) {
                             out.error = err->message;
                             return out;
                         }
                         out.existingTitle = existing.displayTitle();
                     }
                     storage::RuleRepository repository(context.db);
                     if (auto err = repository.countForFeed(id, &out.scopedRules)) {
                         out.error = err->message;
                         return out;
                     }
                     QVector<storage::StoredRule> rules;
                     if (auto err = repository.list(&rules)) {
                         out.error = err->message;
                         return out;
                     }
                     for (const storage::StoredRule& rule : rules) {
                         out.ruleNames.insert(rule.definition.id, rule.name);
                     }
                     return out;
                 })
        .then(this, [this](QFuture<LoadedDiagnostics> future) {
            if (future.resultCount() == 0) return;
            const LoadedDiagnostics data = future.result();
            if (!data.error.isEmpty()) {
                errorBanner_->setText(data.error);
                errorBanner_->show();
                return;
            }
            errorBanner_->hide();
            feed_ = data.feed;
            logRows_ = data.rows;
            loaded_ = true;
            renderFeed();
            unknownKindLabel_->setText(
                tr("This version of Tide does not know this feed's source type, \"%1\". The feed "
                   "is read as a plain web feed; a newer version of Tide may be needed.")
                    .arg(data.unknownKind));
            unknownKindLabel_->setVisible(!data.unknownKind.isEmpty());
            renderFetchLog();
            if (data.existingFeedId != 0) {
                setRedirectConflict(data.existingFeedId, data.existingTitle);
            } else {
                clearRedirectConflict();
            }
            scopedRules_ = data.scopedRules;
            ruleNames_ = data.ruleNames;
            // A rule deleted meanwhile has no name; it must not ask for one again.
            if (context_.activity != nullptr) {
                const auto& slow = context_.activity->slowRules();
                for (auto it = slow.cbegin(); it != slow.cend(); ++it) {
                    if (!ruleNames_.contains(it.key())) ruleNames_.insert(it.key(), QString());
                }
                renderSlowRules();
            }
            testButton_->setEnabled(true);
            resetFetchButton_->setEnabled(true);
            toggleDisableButton_->setEnabled(true);
            emit loaded();
        });
}

void FeedDiagnosticsDialog::resetErrorsAndFetchNow() {
    if (!loaded_ || context_.engine == nullptr) return;
    resetFetchButton_->setEnabled(false);

    const qint64 id = feedId_;
    const qint64 now = QDateTime::currentSecsSinceEpoch();
    context_.engine
        ->submit(storage::StoragePriority::Interactive,
                 [id, now](storage::StorageContext& context) -> QString {
                     storage::Transaction tx(context.db, "feed reset for refresh");
                     if (auto err = tx.failure()) return err->message;
                     if (auto err =
                             storage::FeedRepository(context.db).resetForManualRefresh(id, now)) {
                         return err->message;
                     }
                     if (auto err = tx.commit()) return err->message;
                     context.deltas.feedsChanged();
                     return {};
                 })
        .then(this, [this](QFuture<QString> future) {
            resetFetchButton_->setEnabled(true);
            if (future.resultCount() == 0) return;
            const QString error = future.result();
            if (!error.isEmpty()) {
                errorBanner_->setText(error);
                errorBanner_->show();
                return;
            }
            if (context_.scheduler != nullptr) {
                context_.scheduler->refresh({feedId_});
            }
            emit resetAndFetchRequested(feedId_);
            reload();
        });
}

void FeedDiagnosticsDialog::toggleDisabled() {
    if (!loaded_ || context_.engine == nullptr) return;
    toggleDisableButton_->setEnabled(false);

    const qint64 id = feedId_;
    const bool nextDisabled = !feed_.disabled;
    if (nextDisabled && context_.scheduler != nullptr) {
        context_.scheduler->cancelFeed(id);
    }
    const qint64 now = QDateTime::currentSecsSinceEpoch();
    context_.engine
        ->submit(storage::StoragePriority::Interactive,
                 [id, nextDisabled, now](storage::StorageContext& context) -> QString {
                     storage::Transaction tx(context.db, "feed toggle disabled");
                     if (auto err = tx.failure()) return err->message;
                     storage::FeedRepository repo(context.db);
                     Feed fresh;
                     bool found = false;
                     if (auto err = repo.get(id, &fresh, &found)) return err->message;
                     if (!found) return QStringLiteral("Feed no longer exists.");
                     fresh.disabled = nextDisabled;
                     fresh.updatedAt = now;
                     if (auto err = repo.update(fresh)) return err->message;
                     if (auto err = tx.commit()) return err->message;
                     context.deltas.feedsChanged();
                     return {};
                 })
        .then(this, [this, nextDisabled](QFuture<QString> future) {
            toggleDisableButton_->setEnabled(true);
            if (future.resultCount() == 0) return;
            const QString error = future.result();
            if (!error.isEmpty()) {
                errorBanner_->setText(error);
                errorBanner_->show();
                return;
            }
            emit disabledToggled(feedId_, nextDisabled);
            reload();
        });
}

void FeedDiagnosticsDialog::renderSlowRules() {
    clearSlowRuleWarnings();
    const auto& slow = context_.activity->slowRules();
    for (auto it = slow.cbegin(); it != slow.cend(); ++it) {
        addSlowRuleWarning(it.key(), ruleNames_.value(it.key()), it.value());
    }
}

bool FeedDiagnosticsDialog::canTest() const {
    return context_.sources != nullptr || context_.fetcher != nullptr;
}

void FeedDiagnosticsDialog::testNow() {
    if (!loaded_ || !canTest()) return;
    testButton_->setEnabled(false);
    testResult_->setText(tr("Testing the source\u2026"));
    testResult_->show();

    net::FetchRequest request;
    request.lane = net::FetchLane::Interactive;
    request.kind = FetchKind::Feed;
    request.url = QUrl(feed_.url);
    QFuture<net::FetchResult> fetched =
        context_.sources != nullptr ? context_.sources->fetch(feed_, std::move(request))
                                    : context_.fetcher->fetch(std::move(request));
    const auto report = [this](const QString& text) {
        testResult_->setText(text);
        testButton_->setEnabled(true);
    };
    fetched.then(this, [this, report, feed = feed_](QFuture<net::FetchResult> future) {
        if (future.resultCount() == 0) return report(tr("The test was canceled."));
        const net::FetchResult response = future.result();
        if (response.status != net::FetchStatus::Ok) {
            // A mailbox has no HTTP status worth showing.
            const QString why = response.httpStatus > 0 && feed.sourceKind != SourceKind::Imap
                                    ? tr("HTTP %1").arg(response.httpStatus)
                                    : response.errorMessage;
            return report(tr("Test failed: %1")
                              .arg(why.isEmpty() ? QString::fromLatin1(
                                                       net::fetchStatusName(response.status))
                                                 : why));
        }
        // A large feed takes long enough to read that the window would stall.
        QtConcurrent::run([feed, response] {
            return services::parseSource(feed, response, QDateTime::currentSecsSinceEpoch());
        }).then(this, [report, bytes = response.bytesRead](
                          const services::ParsedSource& parsed) {
            if (!parsed.ok()) return report(tr("Test failed: %1").arg(parsed.error));
            QString text = tr("Test passed: %1 received, %n item(s) read.", nullptr,
                              static_cast<int>(parsed.feed.items.size()))
                               .arg(formatBytes(bytes));
            if (!parsed.feed.items.isEmpty()) {
                text += QLatin1Char('\n')
                      + tr("First: %1").arg(parsed.feed.items.constFirst().title);
            }
            report(text);
        });
    });
}

void FeedDiagnosticsDialog::mergeIntoExisting(qint64 existingFeedId) {
    if (context_.engine == nullptr) return;
    const auto answer = QMessageBox::question(
        this, tr("Merge feeds"),
        tr("Merge \"%1\" into \"%2\"? Posts, stars, notes and tags move over and \"%1\" is "
           "removed.")
            .arg(feed_.displayTitle(), existingTitle_),
        QMessageBox::Yes | QMessageBox::Cancel, QMessageBox::Cancel);
    if (answer != QMessageBox::Yes) return;
    if (context_.scheduler != nullptr) context_.scheduler->cancelFeed(feedId_);
    redirectBanner_->setEnabled(false);
    const qint64 id = feedId_;
    context_.engine
        ->submit(storage::StoragePriority::Interactive,
                 [id, existingFeedId](storage::StorageContext& context) -> QString {
                     storage::Transaction tx(context.db, "feed merge");
                     if (auto err = tx.failure()) return err->message;
                     QVector<qint64> changed;
                     QVector<qint64> removed;
                     if (auto err = storage::FeedRepository(context.db)
                                        .mergeInto(id, existingFeedId, &changed, &removed)) {
                         return err->message;
                     }
                     if (auto err = tx.commit()) return err->message;
                     context.deltas.updated(changed);
                     context.deltas.removed(removed);
                     context.deltas.feedsChanged();
                     return {};
                 })
        .then(this, [this](const QString& error) {
            redirectBanner_->setEnabled(true);
            if (error.isEmpty()) return accept();
            errorBanner_->setText(error);
            errorBanner_->show();
        });
}

void FeedDiagnosticsDialog::removeThisFeed() {
    if (context_.library == nullptr) return;
    if (!confirmUnsubscribeFeed(this, feed_.displayTitle(), scopedRules_)) return;
    redirectBanner_->setEnabled(false);
    context_.library->removeFeed(feedId_).then(this, [this](const services::LibraryResult& result) {
        redirectBanner_->setEnabled(true);
        if (result.ok()) return accept();
        errorBanner_->setText(result.error);
        errorBanner_->show();
    });
}

void FeedDiagnosticsDialog::renderFeed() {
    setWindowTitle(tr("Feed Diagnostics — %1").arg(feed_.displayTitle()));
    urlValue_->setText(feed_.url.isEmpty() ? kDash : withoutSecrets(feed_.url));
    urlKeyValue_->setText(feed_.urlKey.isEmpty() ? kDash : withoutSecrets(feed_.urlKey));
    etagValue_->setText(feed_.etag.isEmpty() ? kDash : feed_.etag);
    lastModifiedValue_->setText(feed_.lastModified.isEmpty() ? kDash : feed_.lastModified);
    lastFetchValue_->setText(formatTimestamp(feed_.lastFetchAt));
    nextFetchValue_->setText(formatTimestamp(feed_.nextFetchAt));
    errorCountValue_->setText(QString::number(feed_.errorCount));
    lastErrorValue_->setText(feed_.lastError.isEmpty() ? kDash : feed_.lastError);
    statusValue_->setText(feed_.disabled ? tr("Disabled") : tr("Active"));
    toggleDisableButton_->setText(feed_.disabled ? tr("Enable") : tr("Disable"));
    if (!hasCustomSourceDiag_) {
        QStringList lines{tr("Source type: %1").arg(sourceKindLabel(feed_.sourceKind))};
        lines += configLines(feed_.sourceConfigJson);
        sourceDiagLabel_->setText(lines.join(QLatin1Char('\n')));
        sourceSlot_->setVisible(true);
    }
}

void FeedDiagnosticsDialog::renderFetchLog() {
    const int count = static_cast<int>(logRows_.size());
    fetchLogTable_->setRowCount(count);
    for (int row = 0; row < count; ++row) {
        const storage::FetchLogRow& entry = logRows_.at(row);
        fetchLogTable_->setItem(row, 0, new QTableWidgetItem(formatTimestamp(entry.startedAt)));
        fetchLogTable_->setItem(
            row, 1, new QTableWidgetItem(formatDuration(entry.startedAt, entry.finishedAt)));
        fetchLogTable_->setItem(
            row, 2,
            new QTableWidgetItem(entry.httpStatus > 0 ? QString::number(entry.httpStatus) : kDash));
        fetchLogTable_->setItem(row, 3, new QTableWidgetItem(formatBytes(entry.byteCount)));
        fetchLogTable_->setItem(row, 4, new QTableWidgetItem(QString::number(entry.itemCount)));
        fetchLogTable_->setItem(
            row, 5, new QTableWidgetItem(entry.error.isEmpty() ? kDash : entry.error));
    }
}

void FeedDiagnosticsDialog::applyTheme() {
    const Theme& theme = themeOf(context_.theme);
    redirectBanner_->setStyleSheet(
        QStringLiteral("QFrame { background: %1; border: 1px solid %2; border-radius: 6px; "
                       "padding: 6px; }")
            .arg(theme.raised.name(), theme.danger.name()));
    slowRuleBanner_->setStyleSheet(
        QStringLiteral("QFrame { background: %1; border: 1px solid %2; border-radius: 6px; "
                       "padding: 6px; }")
            .arg(theme.raised.name(), theme.star.name()));
    errorBanner_->setStyleSheet(QStringLiteral("QLabel { color: %1; }").arg(theme.danger.name()));
}

}  // namespace tide::ui
