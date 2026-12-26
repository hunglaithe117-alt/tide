// Confirmation dialogs and lightweight editors used by SidebarView context menus.
//
// Delete-folder warning text is factored into a pure helper so tests can assert the exact
// cascade wording (subfolders, feeds moved to root, and rules deleted) without blocking on exec().
#pragma once

#include <QDialog>
#include <QString>
#include <QVector>

#include <optional>

#include "core/types.h"
#include "storage/repositories/library_repository.h"
#include "storage/repositories/saved_search_repository.h"

class QCheckBox;
class QLabel;
class QLineEdit;
class QListWidget;

namespace tide::ui {

// Formats the folder-deletion warning using the single-query FolderImpact summary (T5.1 #4).
QString formatDeleteFolderMessage(const QString& folderName, const storage::FolderImpact& impact);
QString formatUnsubscribeFeedMessage(const QString& feedTitle, int ruleCount = 0);

bool confirmDeleteFolder(QWidget* parent, const QString& folderName,
                         const storage::FolderImpact& impact);
bool confirmUnsubscribeFeed(QWidget* parent, const QString& feedTitle, int ruleCount = 0);
QString formatDeleteTagMessage(const QString& tagName, int postCount);
// `postCount` says how many posts carry the tag; negative when not known.
bool confirmDeleteTag(QWidget* parent, const QString& tagName, int postCount = -1);
bool confirmDeleteSavedSearch(QWidget* parent, const QString& name);

class TagEditDialog : public QDialog {
    Q_OBJECT

public:
    explicit TagEditDialog(const QString& initialName = {}, const QString& initialColor = {},
                           QWidget* parent = nullptr);

    QString tagName() const;
    QString tagColor() const;

private:
    void validateAndAccept();
    void updatePreview();

    QLineEdit* nameEdit_ = nullptr;
    QLineEdit* colorEdit_ = nullptr;
    QLabel* previewDot_ = nullptr;
    QLabel* errorLabel_ = nullptr;
};

class SavedSearchEditDialog : public QDialog {
    Q_OBJECT

public:
    explicit SavedSearchEditDialog(const storage::SavedSearch& initial, QWidget* parent = nullptr);

    storage::SavedSearch result() const;

private:
    void validateAndAccept();

    storage::SavedSearch initial_;
    QLineEdit* nameEdit_ = nullptr;
    QLineEdit* queryEdit_ = nullptr;
    QCheckBox* notifyCheck_ = nullptr;
    QLabel* errorLabel_ = nullptr;
};

class MoveToFolderDialog : public QDialog {
    Q_OBJECT

public:
    struct FolderChoice {
        std::optional<qint64> folderId;  // std::nullopt = root (uncategorised).
        QString label;
    };

    MoveToFolderDialog(const QVector<FolderChoice>& choices,
                       std::optional<qint64> currentFolderId, QWidget* parent = nullptr);

    std::optional<qint64> selectedFolderId() const;

private:
    QListWidget* list_ = nullptr;
};

}  // namespace tide::ui
