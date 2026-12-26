// Per-feed configuration dialog: custom title, folder, polling, retention, notifications, and tags.
#pragma once

#include <QDialog>
#include <QSet>
#include <QString>
#include <QVector>

#include <optional>

#include "core/types.h"
#include "ui/app_context.h"

class QCheckBox;
class QComboBox;
class QLabel;
class QLineEdit;
class QListWidget;
class QPushButton;
class QSpinBox;
class QStackedWidget;

namespace tide::ui {

class TabStrip;

class FeedSettingsDialog : public QDialog {
    Q_OBJECT

public:
    FeedSettingsDialog(qint64 feedId, const AppContext& context, QWidget* parent = nullptr);

    qint64 feedId() const { return feedId_; }
    bool isLoaded() const { return loaded_; }

    // Read/write helpers for callers and tests.
    QString customTitle() const;
    void setCustomTitle(const QString& title);

    std::optional<qint64> folderId() const;
    void setFolderId(std::optional<qint64> folderId);

    std::optional<int> pollIntervalOverride() const;
    void setPollIntervalOverride(std::optional<int> minutes);

    std::optional<int> retentionOverride() const;
    void setRetentionOverride(std::optional<int> limit);

    bool notifyNew() const;
    void setNotifyNew(bool notify);

    QVector<qint64> selectedTagIds() const;
    void setSelectedTagIds(const QVector<qint64>& tagIds);

    void setActiveTab(int index);

public slots:
    void save();
    void addNewTag();

signals:
    void loaded();
    void saved(qint64 feedId);

private:
    QWidget* buildGeneralTab();
    QWidget* buildTagsTab();
    void loadData();
    void rebuildTagList();
    void applyTheme();

    qint64 feedId_ = 0;
    AppContext context_;
    bool loaded_ = false;
    bool saving_ = false;

    Feed feed_;
    QVector<Folder> folders_;
    QVector<Tag> allTags_;
    QSet<qint64> selectedTags_;

    TabStrip* tabs_ = nullptr;
    QStackedWidget* pages_ = nullptr;
    QLabel* errorLabel_ = nullptr;

    // General tab.
    QLabel* publisherTitleLabel_ = nullptr;
    QLabel* urlLabel_ = nullptr;
    QLineEdit* customTitleEdit_ = nullptr;
    QComboBox* folderCombo_ = nullptr;
    QCheckBox* customPollCheck_ = nullptr;
    QSpinBox* pollSpin_ = nullptr;
    QCheckBox* customRetentionCheck_ = nullptr;
    QSpinBox* retentionSpin_ = nullptr;
    QCheckBox* notifyCheck_ = nullptr;

    // Feed Tags tab.
    QListWidget* tagList_ = nullptr;
    QLineEdit* newTagEdit_ = nullptr;
    QPushButton* addTagButton_ = nullptr;

    QPushButton* saveButton_ = nullptr;
    QPushButton* cancelButton_ = nullptr;
};

}  // namespace tide::ui
