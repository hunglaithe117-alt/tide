#include "ui/dialogs/feed_settings_dialog.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDateTime>
#include <QFormLayout>
#include <QFuture>
#include <QHBoxLayout>
#include <QHash>
#include <QIcon>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QPainter>
#include <QPixmap>
#include <QPushButton>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QStackedWidget>
#include <QStringList>
#include <QVBoxLayout>

#include <algorithm>
#include <utility>

#include "services/library.h"
#include "services/settings_store.h"
#include "storage/repositories/feed_repository.h"
#include "storage/repositories/folder_repository.h"
#include "storage/repositories/library_repository.h"
#include "storage/repositories/tag_repository.h"
#include "storage/repositories/transaction.h"
#include "storage/storage_engine.h"
#include "ui/theme.h"
#include "ui/widgets/accessibility.h"
#include "ui/widgets/buttons.h"
#include "ui/widgets/tab_strip.h"

namespace tide::ui {
namespace {

QString folderBreadcrumb(const QHash<qint64, Folder>& byId, qint64 id) {
    QStringList parts;
    qint64 current = id;
    for (int depth = 0; depth < core::kMaxFolderDepth && byId.contains(current); ++depth) {
        const Folder& folder = byId.value(current);
        parts.prepend(folder.name);
        if (!folder.parentId) break;
        current = *folder.parentId;
    }
    return parts.join(QStringLiteral(" / "));
}

QIcon colorDotIcon(const QString& hexColor) {
    const QColor color(hexColor);
    if (!color.isValid()) return {};
    QPixmap pix(12, 12);
    pix.fill(Qt::transparent);
    QPainter painter(&pix);
    painter.setRenderHint(QPainter::Antialiasing, true);
    painter.setPen(Qt::NoPen);
    painter.setBrush(color);
    painter.drawEllipse(1, 1, 10, 10);
    return QIcon(pix);
}

struct LoadedFeedSettings {
    Feed feed;
    bool found = false;
    QVector<Folder> folders;
    QVector<Tag> allTags;
    QVector<Tag> feedTags;
    QString error;
};

}  // namespace

FeedSettingsDialog::FeedSettingsDialog(qint64 feedId, const AppContext& context, QWidget* parent)
    : QDialog(parent), feedId_(feedId), context_(context) {
    setWindowTitle(tr("Feed Settings"));
    setMinimumSize(500, 400);

    auto* root = new QVBoxLayout(this);
    root->setSpacing(10);

    tabs_ = new TabStrip(context_.theme, this);
    tabs_->addTab(tr("General"));
    tabs_->addTab(tr("Feed Tags"));
    root->addWidget(tabs_);

    pages_ = new QStackedWidget(this);
    pages_->addWidget(buildGeneralTab());
    pages_->addWidget(buildTagsTab());
    root->addWidget(pages_, 1);

    connect(tabs_, &TabStrip::currentChanged, pages_, &QStackedWidget::setCurrentIndex);

    errorLabel_ = new QLabel(this);
    errorLabel_->setObjectName(QStringLiteral("feed_settings.error"));
    errorLabel_->setWordWrap(true);
    errorLabel_->hide();
    root->addWidget(errorLabel_);

    auto* buttons = new QHBoxLayout;
    buttons->addStretch();
    cancelButton_ = new QPushButton(tr("Cancel"), this);
    connect(cancelButton_, &QPushButton::clicked, this, &QDialog::reject);
    saveButton_ = new QPushButton(tr("Save"), this);
    saveButton_->setObjectName(QStringLiteral("feed_settings.save"));
    saveButton_->setDefault(true);
    saveButton_->setEnabled(false);
    connect(saveButton_, &QPushButton::clicked, this, &FeedSettingsDialog::save);
    buttons->addWidget(cancelButton_);
    buttons->addWidget(saveButton_);
    root->addLayout(buttons);

    if (context_.theme != nullptr) {
        connect(context_.theme, &ThemeManager::changed, this, &FeedSettingsDialog::applyTheme);
    }
    applyTheme();
    orderFocusByLayout(this);
    loadData();
}

QWidget* FeedSettingsDialog::buildGeneralTab() {
    auto* page = new QWidget(this);
    auto* form = new QFormLayout(page);
    form->setContentsMargins(0, 8, 0, 0);
    form->setFieldGrowthPolicy(QFormLayout::ExpandingFieldsGrow);
    form->setSpacing(10);

    publisherTitleLabel_ = new QLabel(page);
    publisherTitleLabel_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    form->addRow(tr("Publisher title:"), publisherTitleLabel_);

    urlLabel_ = new QLabel(page);
    urlLabel_->setWordWrap(true);
    urlLabel_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    form->addRow(tr("Feed URL:"), urlLabel_);

    customTitleEdit_ = new QLineEdit(page);
    customTitleEdit_->setObjectName(QStringLiteral("feed_settings.custom_title"));
    customTitleEdit_->setPlaceholderText(tr("Leave empty to use publisher title"));
    form->addRow(tr("Custom title:"), customTitleEdit_);

    folderCombo_ = new QComboBox(page);
    folderCombo_->setObjectName(QStringLiteral("feed_settings.folder"));
    folderCombo_->addItem(tr("(No folder)"), qint64{0});
    form->addRow(tr("Folder:"), folderCombo_);

    auto* pollRow = new QHBoxLayout;
    customPollCheck_ = new QCheckBox(tr("Custom:"), page);
    customPollCheck_->setObjectName(QStringLiteral("feed_settings.poll_override"));
    pollSpin_ = new QSpinBox(page);
    pollSpin_->setObjectName(QStringLiteral("feed_settings.poll_minutes"));
    pollSpin_->setAccessibleName(tr("Check interval in minutes"));
    pollSpin_->setRange(1, 1440);
    pollSpin_->setSuffix(tr(" min"));
    int defaultPoll = 30;
    if (context_.settings != nullptr) {
        const int stored =
            context_.settings->value(QStringLiteral("polling.default_interval_min")).toInt();
        if (stored >= 1 && stored <= 1440) defaultPoll = stored;
    }
    pollSpin_->setValue(defaultPoll);
    pollSpin_->setEnabled(false);
    connect(customPollCheck_, &QCheckBox::toggled, pollSpin_, &QSpinBox::setEnabled);
    pollRow->addWidget(customPollCheck_);
    pollRow->addWidget(pollSpin_);
    pollRow->addStretch();
    form->addRow(tr("Check interval:"), pollRow);

    auto* retentionRow = new QHBoxLayout;
    customRetentionCheck_ = new QCheckBox(tr("Custom:"), page);
    customRetentionCheck_->setObjectName(QStringLiteral("feed_settings.retention_override"));
    retentionSpin_ = new QSpinBox(page);
    retentionSpin_->setObjectName(QStringLiteral("feed_settings.retention_limit"));
    retentionSpin_->setAccessibleName(tr("Articles to keep"));
    retentionSpin_->setRange(0, 50000);
    retentionSpin_->setSpecialValueText(tr("Unlimited"));
    retentionSpin_->setSuffix(tr(" articles"));
    int defaultRetention = 500;
    if (context_.settings != nullptr) {
        defaultRetention =
            std::max(0, context_.settings->value(QStringLiteral("retention.per_feed_default")).toInt());
    }
    retentionSpin_->setValue(defaultRetention);
    retentionSpin_->setEnabled(false);
    connect(customRetentionCheck_, &QCheckBox::toggled, retentionSpin_, &QSpinBox::setEnabled);
    retentionRow->addWidget(customRetentionCheck_);
    retentionRow->addWidget(retentionSpin_);
    retentionRow->addStretch();
    form->addRow(tr("Retention:"), retentionRow);

    notifyCheck_ = new QCheckBox(tr("Notify about new posts from this feed"), page);
    notifyCheck_->setObjectName(QStringLiteral("feed_settings.notify_new"));
    form->addRow(tr("Notifications:"), notifyCheck_);

    return page;
}

QWidget* FeedSettingsDialog::buildTagsTab() {
    auto* page = new QWidget(this);
    auto* layout = new QVBoxLayout(page);
    layout->setContentsMargins(0, 8, 0, 0);
    layout->setSpacing(8);

    auto* hint = new QLabel(tr("Select tags to associate with this feed:"), page);
    hint->setWordWrap(true);
    layout->addWidget(hint);

    tagList_ = new QListWidget(page);
    tagList_->setObjectName(QStringLiteral("feed_settings.tags"));
    tagList_->setAccessibleName(tr("Feed tags"));
    connect(tagList_, &QListWidget::itemChanged, this, [this](QListWidgetItem* item) {
        if (item == nullptr) return;
        const qint64 id = item->data(Qt::UserRole).toLongLong();
        if (item->checkState() == Qt::Checked) {
            selectedTags_.insert(id);
        } else {
            selectedTags_.remove(id);
        }
    });
    layout->addWidget(tagList_, 1);

    auto* addRow = new QHBoxLayout;
    newTagEdit_ = new QLineEdit(page);
    newTagEdit_->setObjectName(QStringLiteral("feed_settings.new_tag"));
    newTagEdit_->setAccessibleName(tr("New tag name"));
    newTagEdit_->setPlaceholderText(tr("New tag name"));
    connect(newTagEdit_, &QLineEdit::returnPressed, this, &FeedSettingsDialog::addNewTag);

    addTagButton_ = new QPushButton(tr("Add Tag"), page);
    addTagButton_->setObjectName(QStringLiteral("feed_settings.add_tag"));
    connect(addTagButton_, &QPushButton::clicked, this, &FeedSettingsDialog::addNewTag);

    addRow->addWidget(newTagEdit_, 1);
    addRow->addWidget(addTagButton_);
    layout->addLayout(addRow);

    return page;
}

void FeedSettingsDialog::loadData() {
    if (context_.engine == nullptr) {
        errorLabel_->setText(tr("Storage service is unavailable."));
        errorLabel_->show();
        return;
    }

    const qint64 id = feedId_;
    context_.engine
        ->submit(storage::StoragePriority::Interactive,
                 [id](storage::StorageContext& context) {
                     LoadedFeedSettings out;
                     if (auto err = storage::FeedRepository(context.db).get(id, &out.feed,
                                                                            &out.found)) {
                         out.error = err->message;
                         return out;
                     }
                     if (!out.found) {
                         out.error = QStringLiteral("Feed not found.");
                         return out;
                     }
                     if (auto err = storage::FolderRepository(context.db).list(&out.folders)) {
                         out.error = err->message;
                         return out;
                     }
                     if (auto err = storage::TagRepository(context.db).list(&out.allTags)) {
                         out.error = err->message;
                         return out;
                     }
                     if (auto err =
                             storage::LibraryRepository(context.db).feedTags(id, &out.feedTags)) {
                         out.error = err->message;
                         return out;
                     }
                     return out;
                 })
        .then(this, [this](QFuture<LoadedFeedSettings> future) {
            if (future.resultCount() == 0) return;
            const LoadedFeedSettings data = future.result();
            if (!data.error.isEmpty()) {
                errorLabel_->setText(data.error);
                errorLabel_->show();
                return;
            }
            feed_ = data.feed;
            folders_ = data.folders;
            allTags_ = data.allTags;
            selectedTags_.clear();
            for (const Tag& tag : data.feedTags) selectedTags_.insert(tag.id);

            setWindowTitle(tr("Feed Settings — %1").arg(feed_.displayTitle()));
            publisherTitleLabel_->setText(feed_.title.isEmpty() ? tr("(Untitled)") : feed_.title);
            urlLabel_->setText(feed_.url);
            customTitleEdit_->setText(feed_.customTitle);

            QHash<qint64, Folder> byId;
            for (const Folder& folder : std::as_const(folders_)) byId.insert(folder.id, folder);
            folderCombo_->clear();
            folderCombo_->addItem(tr("(No folder)"), qint64{0});
            for (const Folder& folder : std::as_const(folders_)) {
                folderCombo_->addItem(folderBreadcrumb(byId, folder.id), folder.id);
            }
            setFolderId(feed_.folderId);
            setPollIntervalOverride(feed_.pollIntervalMinutes);
            setRetentionOverride(feed_.retentionOverride);
            notifyCheck_->setChecked(feed_.notifyNew);

            rebuildTagList();
            loaded_ = true;
            saveButton_->setEnabled(true);
            emit loaded();
        });
}

void FeedSettingsDialog::rebuildTagList() {
    const QSignalBlocker blocker(tagList_);
    tagList_->clear();
    for (const Tag& tag : std::as_const(allTags_)) {
        auto* item = new QListWidgetItem(tag.name, tagList_);
        item->setData(Qt::UserRole, tag.id);
        item->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable | Qt::ItemIsUserCheckable);
        item->setCheckState(selectedTags_.contains(tag.id) ? Qt::Checked : Qt::Unchecked);
        if (!tag.color.isEmpty()) item->setIcon(colorDotIcon(tag.color));
    }
}

QString FeedSettingsDialog::customTitle() const {
    return customTitleEdit_->text().simplified();
}

void FeedSettingsDialog::setCustomTitle(const QString& title) {
    customTitleEdit_->setText(title);
}

std::optional<qint64> FeedSettingsDialog::folderId() const {
    const qint64 id = folderCombo_->currentData().toLongLong();
    return id > 0 ? std::optional<qint64>(id) : std::nullopt;
}

void FeedSettingsDialog::setFolderId(std::optional<qint64> folderId) {
    const int idx = folderCombo_->findData(folderId.value_or(0));
    if (idx >= 0) folderCombo_->setCurrentIndex(idx);
}

std::optional<int> FeedSettingsDialog::pollIntervalOverride() const {
    if (!customPollCheck_->isChecked()) return std::nullopt;
    return pollSpin_->value();
}

void FeedSettingsDialog::setPollIntervalOverride(std::optional<int> minutes) {
    if (minutes) {
        customPollCheck_->setChecked(true);
        pollSpin_->setValue(std::clamp(*minutes, 1, 1440));
    } else {
        customPollCheck_->setChecked(false);
    }
}

std::optional<int> FeedSettingsDialog::retentionOverride() const {
    if (!customRetentionCheck_->isChecked()) return std::nullopt;
    return retentionSpin_->value();
}

void FeedSettingsDialog::setRetentionOverride(std::optional<int> limit) {
    if (limit) {
        customRetentionCheck_->setChecked(true);
        retentionSpin_->setValue(std::clamp(*limit, 0, 50000));
    } else {
        customRetentionCheck_->setChecked(false);
    }
}

bool FeedSettingsDialog::notifyNew() const {
    return notifyCheck_->isChecked();
}

void FeedSettingsDialog::setNotifyNew(bool notify) {
    notifyCheck_->setChecked(notify);
}

QVector<qint64> FeedSettingsDialog::selectedTagIds() const {
    QVector<qint64> ids(selectedTags_.cbegin(), selectedTags_.cend());
    std::sort(ids.begin(), ids.end());
    return ids;
}

void FeedSettingsDialog::setSelectedTagIds(const QVector<qint64>& tagIds) {
    selectedTags_ = QSet<qint64>(tagIds.cbegin(), tagIds.cend());
    rebuildTagList();
}

void FeedSettingsDialog::setActiveTab(int index) {
    tabs_->setCurrentIndex(index);
}

void FeedSettingsDialog::addNewTag() {
    if (context_.engine == nullptr && context_.library == nullptr) return;
    const QString name = services::Library::cleanName(newTagEdit_->text());
    if (name.isEmpty()) return;

    addTagButton_->setEnabled(false);
    QFuture<services::LibraryResult> pending;
    if (context_.library != nullptr) {
        pending = context_.library->addTag(name, QString());
    } else {
        services::Library library(*context_.engine, context_.scheduler);
        pending = library.addTag(name, QString());
    }
    pending.then(this, [this, name](QFuture<services::LibraryResult> future) {
            addTagButton_->setEnabled(true);
            if (future.resultCount() == 0) return;
            const services::LibraryResult result = future.result();
            if (!result.ok()) {
                errorLabel_->setText(result.error);
                errorLabel_->show();
                return;
            }
            newTagEdit_->clear();
            selectedTags_.insert(result.id);
            bool present = false;
            for (const Tag& existing : std::as_const(allTags_)) {
                if (existing.id == result.id) {
                    present = true;
                    break;
                }
            }
            if (!present) {
                allTags_.append(Tag{result.id, name, QString()});
                std::sort(allTags_.begin(), allTags_.end(), [](const Tag& a, const Tag& b) {
                    return a.name.compare(b.name, Qt::CaseInsensitive) < 0;
                });
            }
            rebuildTagList();
        });
}

void FeedSettingsDialog::save() {
    if (!loaded_ || saving_ || context_.engine == nullptr) return;
    saving_ = true;
    saveButton_->setEnabled(false);
    errorLabel_->hide();

    const qint64 id = feedId_;
    const QString newCustomTitle = customTitle();
    const std::optional<qint64> newFolder = folderId();
    const std::optional<int> newPoll = pollIntervalOverride();
    const std::optional<int> newRetention = retentionOverride();
    const bool newNotify = notifyNew();
    const QVector<qint64> newTags = selectedTagIds();
    const qint64 now = QDateTime::currentSecsSinceEpoch();

    context_.engine
        ->submit(storage::StoragePriority::Interactive,
                 [id, newCustomTitle, newFolder, newPoll, newRetention, newNotify, newTags,
                  now](storage::StorageContext& context) -> QString {
                     storage::Transaction tx(context.db, "feed settings save");
                     if (auto err = tx.failure()) return err->message;

                     storage::FeedRepository feeds(context.db);
                     Feed fresh;
                     bool found = false;
                     if (auto err = feeds.get(id, &fresh, &found)) return err->message;
                     if (!found) return QStringLiteral("That feed no longer exists.");

                     const bool folderChanged = fresh.folderId != newFolder;
                     fresh.customTitle = newCustomTitle;
                     fresh.pollIntervalMinutes = newPoll;
                     fresh.retentionOverride = newRetention;
                     fresh.notifyNew = newNotify;
                     fresh.updatedAt = now;

                     if (auto err = feeds.update(fresh)) return err->message;
                     storage::LibraryRepository libRepo(context.db);
                     if (folderChanged) {
                         storage::PlaceResult placed{};
                         if (auto err = libRepo.placeFeed(id, newFolder, -1, &placed)) {
                             return err->message;
                         }
                         if (placed == storage::PlaceResult::NotFound) {
                             return QStringLiteral("That feed or folder no longer exists.");
                         }
                     }
                     if (auto err = libRepo.setFeedTags(id, newTags)) {
                         return err->message;
                     }
                     if (auto err = tx.commit()) return err->message;
                     context.deltas.feedsChanged();
                     return {};
                 })
        .then(this, [this](QFuture<QString> future) {
            saving_ = false;
            saveButton_->setEnabled(true);
            if (future.resultCount() == 0) return;
            const QString error = future.result();
            if (!error.isEmpty()) {
                errorLabel_->setText(error);
                errorLabel_->show();
                return;
            }
            emit saved(feedId_);
            accept();
        });
}

void FeedSettingsDialog::applyTheme() {
    const Theme& theme = themeOf(context_.theme);
    errorLabel_->setStyleSheet(QStringLiteral("QLabel { color: %1; }").arg(theme.danger.name()));
}

}  // namespace tide::ui
