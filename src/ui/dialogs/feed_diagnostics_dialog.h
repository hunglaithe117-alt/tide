// Feed diagnostics dialog: HTTP validators, schedule, recent 50 fetch_log rows, redirect
// conflict resolution, slow-rule warnings, source diagnostics slot, and recovery actions.
#pragma once

#include <QDialog>
#include <QHash>
#include <QString>
#include <QStringList>
#include <QVector>

#include "core/types.h"
#include "storage/repositories/fetch_log_repository.h"
#include "ui/app_context.h"

class QFrame;
class QLabel;
class QPushButton;
class QTableWidget;
class QVBoxLayout;
class QWidget;

namespace tide::ui {

class FeedDiagnosticsDialog : public QDialog {
    Q_OBJECT

public:
    static constexpr int kMaxFetchLogRows = 50;

    FeedDiagnosticsDialog(qint64 feedId, const AppContext& context, QWidget* parent = nullptr);

    qint64 feedId() const { return feedId_; }
    bool isLoaded() const { return loaded_; }
    const Feed& feed() const { return feed_; }
    int fetchLogRowCount() const;

    // 301/308 permanent-redirect collision banner (D-007 / T5.6c).
    void setRedirectConflict(qint64 existingFeedId, const QString& existingFeedTitle);
    void clearRedirectConflict();

    // `ruleSlow` warning area (populated from RuleEngine slow-rule telemetry).
    void addSlowRuleWarning(qint64 ruleId, const QString& ruleName, qint64 elapsedMs);
    void clearSlowRuleWarnings();
    int slowRuleWarningCount() const { return static_cast<int>(slowRuleWarnings_.size()); }

    // Source adapter diagnostics slot (populated by T7.1 adapters or callers).
    void setSourceDiagnosticsText(const QString& text);
    QWidget* sourceDiagnosticsContainer() const { return sourceSlot_; }

public slots:
    void reload();
    void resetErrorsAndFetchNow();
    void toggleDisabled();
    // Fetches and reads the source once, storing nothing.
    void testNow();

signals:
    void loaded();
    void resetAndFetchRequested(qint64 feedId);
    void disabledToggled(qint64 feedId, bool disabled);
    void redirectMergeRequested(qint64 feedId, qint64 existingFeedId);
    void redirectRemoveRequested(qint64 feedId);

private:
    void renderFeed();
    void renderFetchLog();
    void renderSlowRules();
    void applyTheme();
    // The two ways out of a redirect collision. Both ask first and close the dialog.
    void mergeIntoExisting(qint64 existingFeedId);
    void removeThisFeed();
    bool canTest() const;

    qint64 feedId_ = 0;
    AppContext context_;
    bool loaded_ = false;
    Feed feed_;
    QVector<storage::FetchLogRow> logRows_;
    qint64 conflictFeedId_ = 0;
    QStringList slowRuleWarnings_;
    bool hasCustomSourceDiag_ = false;
    QString existingTitle_;
    int scopedRules_ = 0;  // Rules that go with the feed when it is removed.
    QHash<qint64, QString> ruleNames_;

    QLabel* urlValue_ = nullptr;
    QLabel* urlKeyValue_ = nullptr;
    QLabel* etagValue_ = nullptr;
    QLabel* lastModifiedValue_ = nullptr;
    QLabel* nextFetchValue_ = nullptr;
    QLabel* lastFetchValue_ = nullptr;
    QLabel* errorCountValue_ = nullptr;
    QLabel* lastErrorValue_ = nullptr;
    QLabel* statusValue_ = nullptr;

    QFrame* redirectBanner_ = nullptr;
    QLabel* redirectLabel_ = nullptr;
    QPushButton* redirectMergeButton_ = nullptr;
    QPushButton* redirectRemoveButton_ = nullptr;

    QFrame* slowRuleBanner_ = nullptr;
    QLabel* slowRuleLabel_ = nullptr;

    QLabel* unknownKindLabel_ = nullptr;

    QWidget* sourceSlot_ = nullptr;
    QLabel* sourceDiagLabel_ = nullptr;

    QTableWidget* fetchLogTable_ = nullptr;
    QLabel* errorBanner_ = nullptr;

    QLabel* testResult_ = nullptr;
    QPushButton* testButton_ = nullptr;
    QPushButton* resetFetchButton_ = nullptr;
    QPushButton* toggleDisableButton_ = nullptr;
    QPushButton* closeButton_ = nullptr;
};

}  // namespace tide::ui
