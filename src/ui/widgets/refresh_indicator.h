// A one-line "Updating 3 feeds" notice while the scheduler is fetching. With showLastCheck() it
// then says how long ago the last round of fetching ended.
#pragma once

#include <QElapsedTimer>
#include <QLabel>
#include <QTimer>

namespace tide::services {
class FetchScheduler;
}
namespace tide::storage {
class StorageEngine;
}

namespace tide::ui {

class ThemeManager;

class RefreshIndicator : public QLabel {
    Q_OBJECT

public:
    // `scheduler` and `theme` may be null; without a scheduler the line never shows.
    RefreshIndicator(const services::FetchScheduler* scheduler, const ThemeManager* theme,
                     QWidget* parent = nullptr);

    void showLastCheck();
    // Takes the age of the last check from the stored fetch times, so that the line is there
    // before this session has fetched anything.
    void readLastCheck(storage::StorageEngine& engine);

private:
    void refresh();
    void applyTheme();

    const services::FetchScheduler* const scheduler_;
    const ThemeManager* const theme_;
    QElapsedTimer sinceCheck_;  // Valid once a round of fetching has ended, or one was read.
    qint64 ageAtStartMs_ = 0;   // How old that round was when sinceCheck_ started.
    QTimer minute_;
    bool fetching_ = false;
    bool showLastCheck_ = false;
};

}  // namespace tide::ui
