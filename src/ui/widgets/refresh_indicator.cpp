#include "ui/widgets/refresh_indicator.h"

#include <QDateTime>

#include <algorithm>

#include "services/fetch_scheduler.h"
#include "storage/repositories/statement.h"
#include "storage/storage_engine.h"
#include "ui/theme.h"
#include "ui/widgets/buttons.h"

namespace tide::ui {

RefreshIndicator::RefreshIndicator(const services::FetchScheduler* scheduler,
                                   const ThemeManager* theme, QWidget* parent)
    : QLabel(parent), scheduler_(scheduler), theme_(theme) {
    setObjectName(QStringLiteral("refreshIndicator"));
    setContentsMargins(12, 4, 12, 4);
    if (scheduler_ != nullptr) {
        connect(scheduler_, &services::FetchScheduler::feedStarted, this,
                &RefreshIndicator::refresh);
        connect(scheduler_, &services::FetchScheduler::statsChanged, this,
                &RefreshIndicator::refresh);
    }
    if (theme_ != nullptr) {
        connect(theme_, &ThemeManager::changed, this, &RefreshIndicator::applyTheme);
    }
    minute_.setInterval(60'000);
    connect(&minute_, &QTimer::timeout, this, &RefreshIndicator::refresh);
    applyTheme();
    refresh();
}

void RefreshIndicator::showLastCheck() {
    showLastCheck_ = true;
    refresh();
}

void RefreshIndicator::readLastCheck(storage::StorageEngine& engine) {
    engine
        .submit(storage::StoragePriority::Interactive,
                [](storage::StorageContext& context) {
                    storage::Statement statement(context.db,
                                                 "SELECT MAX(last_fetch_at) FROM feed",
                                                 "last check");
                    bool row = false;
                    if (statement.step(&row) || !row) return qint64{0};
                    return statement.integer64(0);
                })
        .then(this, [this](qint64 last) {
            // A round that ended meanwhile is newer than anything stored.
            if (last <= 0 || sinceCheck_.isValid()) return;
            ageAtStartMs_ =
                std::max<qint64>(0, QDateTime::currentSecsSinceEpoch() - last) * 1000;
            sinceCheck_.start();
            minute_.start();
            refresh();
        });
}

void RefreshIndicator::refresh() {
    const int count = scheduler_ != nullptr ? scheduler_->stats().inFlight : 0;
    if (count > 0) {
        fetching_ = true;
        setText(count == 1 ? tr("Updating 1 feed") : tr("Updating %1 feeds").arg(count));
        setVisible(true);
        return;
    }
    if (fetching_) {
        fetching_ = false;
        ageAtStartMs_ = 0;
        sinceCheck_.start();
        minute_.start();
    }
    if (!showLastCheck_ || !sinceCheck_.isValid()) {
        setVisible(false);
        return;
    }
    const qint64 minutes = (ageAtStartMs_ + sinceCheck_.elapsed()) / 60'000;
    if (minutes < 1) setText(tr("Checked just now"));
    else if (minutes < 60) setText(tr("Checked %1 min ago").arg(minutes));
    else setText(tr("Checked %1 h ago").arg(minutes / 60));
    setVisible(true);
}

void RefreshIndicator::applyTheme() {
    setStyleSheet(QStringLiteral("QLabel { color: %1; }").arg(themeOf(theme_).muted.name()));
}

}  // namespace tide::ui
