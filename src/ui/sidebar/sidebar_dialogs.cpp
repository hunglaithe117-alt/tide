#include "ui/sidebar/sidebar_dialogs.h"

#include <QCheckBox>
#include <QColorDialog>
#include <QCoreApplication>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMessageBox>
#include <QPushButton>
#include <QVBoxLayout>

#include <array>

#include "services/library.h"
#include "ui/sidebar/sidebar_model.h"
#include "ui/widgets/accessibility.h"

namespace tide::ui {
namespace {

constexpr std::array<const char*, 8> kTagSwatches = {
    "#3b82f6", "#10b981", "#f59e0b", "#ef4444", "#8b5cf6", "#14b8a6", "#ec4899", "#6b7280",
};

QString trDialogs(const char* text) {
    return QCoreApplication::translate("SidebarDialogs", text);
}

QString countNoun(int count, const QString& singular, const QString& plural) {
    return count == 1 ? QStringLiteral("1 ") + singular
                      : QString::number(count) + QLatin1Char(' ') + plural;
}

}  // namespace

QString formatDeleteFolderMessage(const QString& folderName, const storage::FolderImpact& impact) {
    const QString subfolders =
        countNoun(impact.subfolders, trDialogs("subfolder"), trDialogs("subfolders"));
    const QString feeds = countNoun(impact.feeds, trDialogs("feed"), trDialogs("feeds"));
    const QString rules = countNoun(impact.rules, trDialogs("rule"), trDialogs("rules"));

    return trDialogs(
               "Delete folder \"%1\"?\n\n"
               "• %2 will also be deleted.\n"
               "• %3 will be moved to the root (feeds are not unsubscribed).\n"
               "• %4 scoped to this folder or its subfolders will be permanently deleted.")
        .arg(folderName, subfolders, feeds, rules);
}

QString formatUnsubscribeFeedMessage(const QString& feedTitle, int ruleCount) {
    if (ruleCount > 0) {
        const QString rules = countNoun(ruleCount, trDialogs("rule"), trDialogs("rules"));
        return trDialogs(
                   "Unsubscribe from \"%1\"?\n\n"
                   "All downloaded articles from this feed and %2 scoped to it will be permanently "
                   "deleted.")
            .arg(feedTitle, rules);
    }
    return trDialogs(
               "Unsubscribe from \"%1\"?\n\n"
               "All downloaded articles from this feed will be permanently deleted.")
        .arg(feedTitle);
}

bool confirmDeleteFolder(QWidget* parent, const QString& folderName,
                         const storage::FolderImpact& impact) {
    QMessageBox box(parent);
    box.setWindowTitle(trDialogs("Delete Folder"));
    box.setIcon(QMessageBox::Warning);
    box.setText(formatDeleteFolderMessage(folderName, impact));
    QPushButton* deleteBtn = box.addButton(trDialogs("Delete"), QMessageBox::DestructiveRole);
    QPushButton* cancelBtn = box.addButton(QMessageBox::Cancel);
    box.setDefaultButton(cancelBtn);
    box.exec();
    return box.clickedButton() == deleteBtn;
}

bool confirmUnsubscribeFeed(QWidget* parent, const QString& feedTitle, int ruleCount) {
    QMessageBox box(parent);
    box.setWindowTitle(trDialogs("Unsubscribe"));
    box.setIcon(QMessageBox::Warning);
    box.setText(formatUnsubscribeFeedMessage(feedTitle, ruleCount));
    QPushButton* unsubBtn = box.addButton(trDialogs("Unsubscribe"), QMessageBox::DestructiveRole);
    QPushButton* cancelBtn = box.addButton(QMessageBox::Cancel);
    box.setDefaultButton(cancelBtn);
    box.exec();
    return box.clickedButton() == unsubBtn;
}

QString formatDeleteTagMessage(const QString& tagName, int postCount) {
    const QString posts =
        countNoun(postCount, trDialogs("post will lose it."), trDialogs("posts will lose it."));
    return trDialogs(
               "Delete tag \"%1\"?\n\n"
               "%2 Feeds with this tag lose it too. No post is deleted.")
        .arg(tagName, posts);
}

bool confirmDeleteTag(QWidget* parent, const QString& tagName, int postCount) {
    QMessageBox box(parent);
    box.setWindowTitle(trDialogs("Delete Tag"));
    box.setIcon(QMessageBox::Warning);
    box.setText(postCount >= 0
                    ? formatDeleteTagMessage(tagName, postCount)
                    : trDialogs("Delete tag \"%1\"?\n\n"
                                "The tag will be removed from all articles and feeds. Articles "
                                "themselves will not be deleted.")
                          .arg(tagName));
    QPushButton* deleteBtn = box.addButton(trDialogs("Delete"), QMessageBox::DestructiveRole);
    QPushButton* cancelBtn = box.addButton(QMessageBox::Cancel);
    box.setDefaultButton(cancelBtn);
    box.exec();
    return box.clickedButton() == deleteBtn;
}

bool confirmDeleteSavedSearch(QWidget* parent, const QString& name) {
    QMessageBox box(parent);
    box.setWindowTitle(trDialogs("Delete Saved Search"));
    box.setIcon(QMessageBox::Warning);
    box.setText(trDialogs("Delete saved search \"%1\"?").arg(name));
    QPushButton* deleteBtn = box.addButton(trDialogs("Delete"), QMessageBox::DestructiveRole);
    QPushButton* cancelBtn = box.addButton(QMessageBox::Cancel);
    box.setDefaultButton(cancelBtn);
    box.exec();
    return box.clickedButton() == deleteBtn;
}

// ---- TagEditDialog ----

TagEditDialog::TagEditDialog(const QString& initialName, const QString& initialColor,
                             QWidget* parent)
    : QDialog(parent) {
    setWindowTitle(initialName.isEmpty() ? tr("New Tag") : tr("Edit Tag"));
    setMinimumWidth(320);

    auto* root = new QVBoxLayout(this);
    auto* form = new QFormLayout;

    nameEdit_ = new QLineEdit(initialName, this);
    nameEdit_->setPlaceholderText(tr("Tag name"));
    form->addRow(tr("Name:"), nameEdit_);

    auto* colorRow = new QHBoxLayout;
    previewDot_ = new QLabel(this);
    previewDot_->setFixedSize(16, 16);
    colorEdit_ = new QLineEdit(initialColor, this);
    colorEdit_->setPlaceholderText(QStringLiteral("#3b82f6"));
    colorEdit_->setAccessibleName(tr("Color"));
    auto* pickBtn = new QPushButton(tr("Pick…"), this);
    colorRow->addWidget(previewDot_);
    colorRow->addWidget(colorEdit_, 1);
    colorRow->addWidget(pickBtn);
    form->addRow(tr("Color:"), colorRow);

    auto* swatches = new QHBoxLayout;
    swatches->setSpacing(6);
    for (const char* hex : kTagSwatches) {
        const QString hexStr = QString::fromLatin1(hex);
        auto* btn = new QPushButton(this);
        btn->setFixedSize(20, 20);
        btn->setToolTip(hexStr);
        btn->setAccessibleName(tr("Color %1").arg(hexStr));
        btn->setStyleSheet(
            QStringLiteral("QPushButton { background: %1; border-radius: 10px; border: none; }")
                .arg(hexStr));
        connect(btn, &QPushButton::clicked, this,
                [this, hexStr] { colorEdit_->setText(hexStr); });
        swatches->addWidget(btn);
    }
    swatches->addStretch(1);
    form->addRow(QString(), swatches);
    root->addLayout(form);

    errorLabel_ = new QLabel(this);
    errorLabel_->setStyleSheet(QStringLiteral("color: #dc2626;"));
    errorLabel_->setVisible(false);
    root->addWidget(errorLabel_);

    auto* buttons =
        new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this);
    root->addWidget(buttons);

    connect(pickBtn, &QPushButton::clicked, this, [this] {
        const QColor current = SidebarModel::parseTagColor(colorEdit_->text().trimmed());
        const QColor chosen =
            QColorDialog::getColor(current.isValid() ? current : QColor(QStringLiteral("#3b82f6")),
                                   this, tr("Choose Tag Color"));
        if (chosen.isValid()) colorEdit_->setText(chosen.name(QColor::HexRgb));
    });
    connect(colorEdit_, &QLineEdit::textChanged, this, &TagEditDialog::updatePreview);
    connect(buttons, &QDialogButtonBox::accepted, this, &TagEditDialog::validateAndAccept);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);

    updatePreview();
    orderFocusByLayout(this);
    nameEdit_->setFocus();
}

QString TagEditDialog::tagName() const {
    return services::Library::cleanName(nameEdit_->text());
}

QString TagEditDialog::tagColor() const {
    return colorEdit_->text().trimmed();
}

void TagEditDialog::updatePreview() {
    const QColor c = SidebarModel::parseTagColor(colorEdit_->text().trimmed());
    previewDot_->setPixmap(SidebarModel::tagDotIcon(c).pixmap(16, 16));
}

void TagEditDialog::validateAndAccept() {
    const QString name = tagName();
    if (name.isEmpty()) {
        errorLabel_->setText(tr("Enter a name for the tag."));
        errorLabel_->setVisible(true);
        return;
    }
    const QString color = tagColor();
    if (!services::Library::isColor(color)) {
        errorLabel_->setText(tr("Enter a hex color such as #3b82f6, or leave blank."));
        errorLabel_->setVisible(true);
        return;
    }
    errorLabel_->setVisible(false);
    accept();
}

// ---- SavedSearchEditDialog ----

SavedSearchEditDialog::SavedSearchEditDialog(const storage::SavedSearch& initial, QWidget* parent)
    : QDialog(parent), initial_(initial) {
    setWindowTitle(tr("Edit Saved Search"));
    setMinimumWidth(360);

    auto* root = new QVBoxLayout(this);
    auto* form = new QFormLayout;

    nameEdit_ = new QLineEdit(initial.name, this);
    queryEdit_ = new QLineEdit(initial.query, this);
    notifyCheck_ = new QCheckBox(tr("Notify when new articles match"), this);
    notifyCheck_->setChecked(initial.notify);

    form->addRow(tr("Name:"), nameEdit_);
    form->addRow(tr("Query:"), queryEdit_);
    form->addRow(QString(), notifyCheck_);
    root->addLayout(form);

    errorLabel_ = new QLabel(this);
    errorLabel_->setStyleSheet(QStringLiteral("color: #dc2626;"));
    errorLabel_->setVisible(false);
    root->addWidget(errorLabel_);

    auto* buttons =
        new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this);
    root->addWidget(buttons);

    connect(buttons, &QDialogButtonBox::accepted, this, &SavedSearchEditDialog::validateAndAccept);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    orderFocusByLayout(this);
    nameEdit_->setFocus();
}

storage::SavedSearch SavedSearchEditDialog::result() const {
    storage::SavedSearch out = initial_;
    out.name = nameEdit_->text().simplified();
    out.query = queryEdit_->text().trimmed();
    out.notify = notifyCheck_->isChecked();
    return out;
}

void SavedSearchEditDialog::validateAndAccept() {
    if (nameEdit_->text().simplified().isEmpty()) {
        errorLabel_->setText(tr("Enter a name for the saved search."));
        errorLabel_->setVisible(true);
        return;
    }
    if (queryEdit_->text().trimmed().isEmpty()) {
        errorLabel_->setText(tr("Enter a search query."));
        errorLabel_->setVisible(true);
        return;
    }
    errorLabel_->setVisible(false);
    accept();
}

// ---- MoveToFolderDialog ----

MoveToFolderDialog::MoveToFolderDialog(const QVector<FolderChoice>& choices,
                                       std::optional<qint64> currentFolderId, QWidget* parent)
    : QDialog(parent) {
    setWindowTitle(tr("Move Feed to Folder"));
    setMinimumSize(300, 260);

    auto* root = new QVBoxLayout(this);
    list_ = new QListWidget(this);
    list_->setAccessibleName(tr("Folder"));
    int selectedRow = 0;
    for (int i = 0; i < static_cast<int>(choices.size()); ++i) {
        const FolderChoice& choice = choices.at(i);
        auto* item = new QListWidgetItem(choice.label, list_);
        item->setData(Qt::UserRole, choice.folderId.has_value() ? *choice.folderId : qint64{0});
        item->setData(Qt::UserRole + 1, choice.folderId.has_value());
        if (choice.folderId == currentFolderId) selectedRow = i;
    }
    if (list_->count() > 0) list_->setCurrentRow(selectedRow);
    root->addWidget(list_, 1);

    auto* buttons =
        new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this);
    root->addWidget(buttons);

    connect(list_, &QListWidget::itemDoubleClicked, this, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::accepted, this, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    orderFocusByLayout(this);
}

std::optional<qint64> MoveToFolderDialog::selectedFolderId() const {
    const QListWidgetItem* item = list_->currentItem();
    if (item == nullptr || !item->data(Qt::UserRole + 1).toBool()) return std::nullopt;
    return item->data(Qt::UserRole).toLongLong();
}

}  // namespace tide::ui
