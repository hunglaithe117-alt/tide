#include "ui/dialogs/add_feed_dialog.h"

#include <QCheckBox>
#include <QComboBox>
#include <QFileDialog>
#include <QFormLayout>
#include <QFuture>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QPointer>
#include <QPushButton>
#include <QScrollArea>
#include <QSpinBox>
#include <QStackedWidget>
#include <QStringList>
#include <QToolButton>
#include <QVBoxLayout>

#include <algorithm>
#include <utility>

#include "core/url.h"
#include "services/library.h"
#include "services/opml_service.h"
#include "services/settings_store.h"
#include "services/sources/source_registry.h"
#include "storage/repositories/folder_repository.h"
#include "storage/storage_engine.h"
#include "ui/dialogs/import_report_dialog.h"
#include "ui/theme.h"
#include "ui/widgets/accessibility.h"
#include "ui/widgets/buttons.h"
#include "ui/widgets/state_view.h"
#include "ui/widgets/tab_strip.h"

namespace tide::ui {
namespace {

QString formatDisplayName(const QString& format) {
    if (format == QLatin1String("rss2")) return QStringLiteral("RSS 2.0");
    if (format == QLatin1String("rss1")) return QStringLiteral("RSS 1.0");
    if (format == QLatin1String("atom1")) return QStringLiteral("Atom");
    if (format == QLatin1String("json1")) return QStringLiteral("JSON Feed");
    return format.isEmpty() ? QStringLiteral("Feed") : format;
}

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

QWidget* editorFor(const services::SourceField& field, const QString& value, QWidget* parent) {
    switch (field.type) {
        case services::SourceFieldType::Number: {
            auto* spin = new QSpinBox(parent);
            spin->setRange(field.minimum, field.maximum > field.minimum ? field.maximum : 99999);
            if (!value.isEmpty()) spin->setValue(value.toInt());
            return spin;
        }
        case services::SourceFieldType::Choice: {
            auto* combo = new QComboBox(parent);
            for (const services::SourceChoice& choice : field.choices) {
                combo->addItem(choice.label, choice.value);
            }
            const int chosen = combo->findData(value);
            if (chosen >= 0) combo->setCurrentIndex(chosen);
            return combo;
        }
        case services::SourceFieldType::Toggle: {
            auto* check =
                new QCheckBox(field.help.isEmpty() ? field.label : field.help, parent);
            check->setChecked(value == QLatin1String("true"));
            return check;
        }
        case services::SourceFieldType::Text:
        case services::SourceFieldType::Password:
        case services::SourceFieldType::Selector: break;
    }
    auto* edit = new QLineEdit(parent);
    if (field.type == services::SourceFieldType::Password) edit->setEchoMode(QLineEdit::Password);
    edit->setPlaceholderText(field.placeholder);
    edit->setText(value);
    return edit;
}

}  // namespace

// ---- SourceFormWidget

SourceFormWidget::SourceFormWidget(QWidget* parent) : QWidget(parent) {
    layout_ = new QVBoxLayout(this);
    layout_->setContentsMargins(0, 0, 0, 0);
}

void SourceFormWidget::setForm(services::ISourceAdapter* adapter,
                               const services::SourceForm& form,
                               const services::SourceValues& initial) {
    ++generation_;
    adapter_ = adapter;
    editors_.clear();
    previewButton_ = nullptr;
    previewStatus_ = nullptr;
    previewList_ = nullptr;
    if (body_ != nullptr) {
        body_->hide();
        body_->setParent(nullptr);
        body_->deleteLater();
    }
    body_ = new QWidget(this);
    layout_->addWidget(body_);

    auto* column = new QVBoxLayout(body_);
    column->setContentsMargins(0, 0, 0, 0);
    auto* basic = new QFormLayout;
    column->addLayout(basic);
    QFormLayout* advanced = nullptr;
    bool selectors = false;

    for (const services::SourceField& field : form.fields) {
        selectors = selectors || field.type == services::SourceFieldType::Selector;
        QFormLayout* rows = basic;
        if (field.advanced) {
            if (advanced == nullptr) {
                auto* disclose = new QToolButton(body_);
                disclose->setObjectName(QStringLiteral("source.advanced"));
                disclose->setText(tr("Advanced options"));
                disclose->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
                disclose->setArrowType(Qt::RightArrow);
                disclose->setAutoRaise(true);
                disclose->setCheckable(true);
                disclose->setFocusPolicy(Qt::StrongFocus);
                column->addWidget(disclose);
                auto* host = new QWidget(body_);
                host->setObjectName(QStringLiteral("source.advanced_fields"));
                advanced = new QFormLayout(host);
                advanced->setContentsMargins(0, 0, 0, 0);
                column->addWidget(host);
                host->hide();
                connect(disclose, &QToolButton::toggled, host, [disclose, host](bool open) {
                    disclose->setArrowType(open ? Qt::DownArrow : Qt::RightArrow);
                    host->setVisible(open);
                });
            }
            rows = advanced;
        }
        const QString value =
            initial.contains(field.key) ? initial.value(field.key) : field.defaultValue;
        QWidget* editor = editorFor(field, value, rows->parentWidget());
        if (editor->parentWidget() == nullptr) editor->setParent(body_);
        editor->setObjectName(QStringLiteral("source.field.") + field.key);
        editor->setToolTip(field.help);
        editors_.insert(field.key, editor);
        rows->addRow(field.label + QStringLiteral(":"), editor);
    }

    if (!selectors || adapter_ == nullptr) return;
    previewButton_ = new QPushButton(tr("Preview selectors"), body_);
    previewButton_->setObjectName(QStringLiteral("source.preview"));
    previewButton_->setAutoDefault(false);
    connect(previewButton_, &QPushButton::clicked, this, &SourceFormWidget::preview);
    column->addWidget(previewButton_, 0, Qt::AlignLeft);
    previewStatus_ = new QLabel(body_);
    previewStatus_->setObjectName(QStringLiteral("source.preview_status"));
    previewStatus_->setTextFormat(Qt::PlainText);
    previewStatus_->setWordWrap(true);
    column->addWidget(previewStatus_);
    previewList_ = new QListWidget(body_);
    previewList_->setObjectName(QStringLiteral("source.preview_list"));
    previewList_->setAccessibleName(tr("Previewed rows"));
    previewList_->setMinimumHeight(110);
    previewList_->setMaximumHeight(160);
    previewList_->hide();
    column->addWidget(previewList_);
}

services::SourceValues SourceFormWidget::values() const {
    services::SourceValues values;
    for (auto it = editors_.constBegin(); it != editors_.constEnd(); ++it) {
        if (const auto* edit = qobject_cast<const QLineEdit*>(it.value())) {
            values.insert(it.key(), edit->text().trimmed());
        } else if (const auto* spin = qobject_cast<const QSpinBox*>(it.value())) {
            values.insert(it.key(), QString::number(spin->value()));
        } else if (const auto* combo = qobject_cast<const QComboBox*>(it.value())) {
            values.insert(it.key(), combo->currentData().toString());
        } else if (const auto* check = qobject_cast<const QCheckBox*>(it.value())) {
            values.insert(it.key(),
                          check->isChecked() ? QStringLiteral("true") : QStringLiteral("false"));
        }
    }
    return values;
}

void SourceFormWidget::preview() {
    if (adapter_ == nullptr || previewButton_ == nullptr) return;
    previewList_->clear();
    previewList_->hide();
    const services::SourceValues typed = values();
    const QVector<services::SourceFieldError> errors = adapter_->validate(typed);
    if (!errors.isEmpty()) {
        previewStatus_->setText(errors.constFirst().message);
        return;
    }
    previewButton_->setEnabled(false);
    previewStatus_->setText(tr("Reading the page\u2026"));
    const quint64 generation = ++generation_;
    adapter_->resolve(typed).then(
        this, [this, generation](QFuture<services::SourceResolveResult> future) {
            if (generation != generation_) return;
            previewButton_->setEnabled(true);
            if (future.resultCount() == 0) {
                previewStatus_->clear();
                return;
            }
            const services::SourceResolveResult result = future.result();
            if (!result.ok()) {
                const QString why = !result.fieldErrors.isEmpty()
                                        ? result.fieldErrors.constFirst().message
                                        : result.error;
                previewStatus_->setText(why.isEmpty() ? tr("Could not read the page.") : why);
                return;
            }
            const int found = static_cast<int>(result.preview.items.size());
            for (int i = 0; i < std::min(found, kPreviewRows); ++i) {
                const ParsedItem& item = result.preview.items.at(i);
                const QString link = item.url.toDisplayString();
                QString text = item.title.isEmpty() ? link : item.title;
                if (!item.title.isEmpty() && !link.isEmpty()) text += QLatin1Char('\n') + link;
                previewList_->addItem(text);
            }
            previewList_->setVisible(found > 0);
            previewStatus_->setText(
                found == 0 ? tr("No rows matched. Check the item selector.")
                           : tr("Rows found: %1. The first %2 are shown.")
                                 .arg(found)
                                 .arg(previewList_->count()));
        });
}

AddFeedDialog::AddFeedDialog(const AppContext& context, QWidget* parent)
    : QDialog(parent), context_(context), opmlService_(context.opml) {
    setWindowTitle(tr("Add Feed"));
    setMinimumSize(540, 440);

    auto* root = new QVBoxLayout(this);
    root->setSpacing(10);

    tabs_ = new TabStrip(context_.theme, this);
    tabs_->addTab(tr("Feed URL"));
    tabs_->addTab(tr("Source Adapter"));
    tabs_->addTab(tr("Import OPML"));
    root->addWidget(tabs_);

    pages_ = new QStackedWidget(this);
    pages_->addWidget(buildUrlTab());
    pages_->addWidget(buildAdapterTab());
    pages_->addWidget(buildOpmlTab());
    root->addWidget(pages_, 1);

    connect(tabs_, &TabStrip::currentChanged, pages_, &QStackedWidget::setCurrentIndex);

    if (context_.sources != nullptr) {
        setSourceRegistry(context_.sources);
    }

    if (context_.theme != nullptr) {
        connect(context_.theme, &ThemeManager::changed, this, &AddFeedDialog::applyTheme);
    }
    applyTheme();
    orderFocusByLayout(this);
    loadFolders();
}

AddFeedDialog::~AddFeedDialog() {
    if (context_.feedFinder != nullptr) context_.feedFinder->cancel();
}

void AddFeedDialog::setSourceRegistry(services::SourceRegistry* sources) {
    sources_ = sources;
    adapterForms_.clear();
    adapterCombo_->clear();
    if (sources_ == nullptr) {
        adapterStack_->setCurrentIndex(0);
        return;
    }
    adapterForms_ = sources_->forms();
    if (adapterForms_.isEmpty()) {
        adapterStack_->setCurrentIndex(0);
        return;
    }
    for (const services::SourceForm& form : std::as_const(adapterForms_)) {
        adapterCombo_->addItem(form.title, form.id);
    }
    adapterStack_->setCurrentIndex(1);
    rebuildAdapterForm();
}

void AddFeedDialog::setOpmlService(services::OpmlService* opmlService) {
    opmlService_ = opmlService;
}

void AddFeedDialog::setInitialUrl(const QString& url) {
    candidates_.clear();
    candidateList_->clear();
    urlEdit_->setText(url);
    updateSubscribeEnabled();
}

void AddFeedDialog::setActiveTab(int index) {
    tabs_->setCurrentIndex(index);
}

int AddFeedDialog::activeTab() const {
    return tabs_->currentIndex();
}

int AddFeedDialog::candidateCount() const {
    return static_cast<int>(candidates_.size());
}

QString AddFeedDialog::selectedFeedUrl() const {
    const int row = candidateList_->currentRow();
    if (row >= 0 && row < static_cast<int>(candidates_.size())) {
        return candidates_.at(row).url.toString();
    }
    const QUrl direct = services::FeedFinder::urlFromInput(urlEdit_->text());
    return direct.isValid() ? direct.toString() : QString();
}

std::optional<qint64> AddFeedDialog::selectedFolderId() const {
    if (folderCombo_ == nullptr) return std::nullopt;
    const qint64 id = folderCombo_->currentData().toLongLong();
    return id > 0 ? std::optional<qint64>(id) : std::nullopt;
}

std::optional<int> AddFeedDialog::selectedPollInterval() const {
    if (customPollCheck_ == nullptr || !customPollCheck_->isChecked()) return std::nullopt;
    return pollSpin_->value();
}

QString AddFeedDialog::statusText() const {
    return statusLabel_->text();
}

void AddFeedDialog::setFolderId(std::optional<qint64> folderId) {
    pendingFolderId_ = folderId;
    const qint64 target = folderId.value_or(0);
    const int index = folderCombo_->findData(target);
    if (index >= 0) folderCombo_->setCurrentIndex(index);
}

void AddFeedDialog::setPollIntervalOverride(std::optional<int> minutes) {
    if (minutes) {
        customPollCheck_->setChecked(true);
        pollSpin_->setValue(std::clamp(*minutes, 1, 1440));
    } else {
        customPollCheck_->setChecked(false);
    }
}

void AddFeedDialog::startDiscovery() {
    const QString raw = urlEdit_->text().trimmed();
    if (raw.isEmpty()) {
        statusLabel_->setText(tr("Enter a feed or website address."));
        return;
    }

    candidates_.clear();
    candidateList_->clear();
    updateSubscribeEnabled();

    if (context_.feedFinder == nullptr) {
        const QUrl parsed = services::FeedFinder::urlFromInput(raw);
        if (!parsed.isValid()) {
            statusLabel_->setText(tr("Enter a valid http or https address."));
            return;
        }
        statusLabel_->setText(tr("Feed discovery service is unavailable; you can subscribe directly."));
        updateSubscribeEnabled();
        return;
    }

    context_.feedFinder->cancel();
    statusLabel_->setText(tr("Searching for feeds…"));
    const quint64 generation = ++discoveryGeneration_;

    context_.feedFinder->find(raw).then(
        this, [this, generation](QFuture<services::DiscoveryResult> future) {
            if (generation != discoveryGeneration_) return;
            if (future.resultCount() == 0) {
                statusLabel_->setText(tr("Search was canceled."));
                return;
            }
            const services::DiscoveryResult result = future.result();
            if (result.canceled) {
                statusLabel_->clear();
                return;
            }
            candidates_ = result.feeds;
            candidateList_->clear();
            for (const services::DiscoveredFeed& feed : std::as_const(candidates_)) {
                const QString title =
                    feed.title.isEmpty() ? feed.url.toString() : feed.title;
                const QString meta =
                    tr("%1 · %2 item(s) · %3")
                        .arg(formatDisplayName(feed.format))
                        .arg(feed.itemCount)
                        .arg(feed.url.toString());
                auto* item = new QListWidgetItem(QStringLiteral("%1\n%2").arg(title, meta),
                                                 candidateList_);
                item->setData(Qt::UserRole, feed.url.toString());
            }
            if (!candidates_.isEmpty()) {
                candidateList_->setCurrentRow(0);
                statusLabel_->setText(
                    tr("Found %1 feed(s). Select one and click Subscribe.")
                        .arg(static_cast<int>(candidates_.size())));
            } else {
                statusLabel_->setText(result.error.isEmpty()
                                          ? tr("No feeds were found at that address.")
                                          : result.error);
            }
            updateSubscribeEnabled();
            emit discoveryFinished(result);
        });
}

void AddFeedDialog::subscribe() {
    if (subscribing_) return;

    Feed feed;
    const int row = candidateList_->currentRow();
    if (row >= 0 && row < static_cast<int>(candidates_.size())) {
        const services::DiscoveredFeed& chosen = candidates_.at(row);
        feed.url = chosen.url.toString();
        feed.title = chosen.title;
    } else {
        const QUrl direct = services::FeedFinder::urlFromInput(urlEdit_->text());
        if (!direct.isValid()) {
            statusLabel_->setText(tr("Select a discovered feed or enter a valid http(s) URL."));
            return;
        }
        feed.url = direct.toString();
        feed.title = direct.host();
    }

    feed.urlKey = core::canonicalUrlKey(feed.url);
    if (feed.urlKey.isEmpty()) {
        statusLabel_->setText(tr("That address is not a valid http or https feed URL."));
        return;
    }
    feed.folderId = selectedFolderId();
    feed.pollIntervalMinutes = selectedPollInterval();
    finishSubscribe(std::move(feed));
}

void AddFeedDialog::reject() {
    ++discoveryGeneration_;
    if (context_.feedFinder != nullptr) context_.feedFinder->cancel();
    QDialog::reject();
}

QWidget* AddFeedDialog::buildUrlTab() {
    auto* page = new QWidget(this);
    auto* layout = new QVBoxLayout(page);
    layout->setContentsMargins(0, 6, 0, 0);
    layout->setSpacing(10);

    auto* urlRow = new QHBoxLayout;
    urlEdit_ = new QLineEdit(page);
    urlEdit_->setObjectName(QStringLiteral("add_feed.url"));
    urlEdit_->setPlaceholderText(tr("https://example.com or feed URL"));
    urlEdit_->setAccessibleName(tr("Feed or website URL"));
    connect(urlEdit_, &QLineEdit::returnPressed, this, &AddFeedDialog::startDiscovery);
    connect(urlEdit_, &QLineEdit::textEdited, this, [this](const QString&) {
        if (!candidates_.isEmpty()) {
            candidates_.clear();
            candidateList_->clear();
        }
        updateSubscribeEnabled();
    });
    connect(urlEdit_, &QLineEdit::textChanged, this, &AddFeedDialog::updateSubscribeEnabled);

    findButton_ = new QPushButton(tr("Find Feeds"), page);
    findButton_->setObjectName(QStringLiteral("add_feed.find"));
    connect(findButton_, &QPushButton::clicked, this, &AddFeedDialog::startDiscovery);

    urlRow->addWidget(urlEdit_, 1);
    urlRow->addWidget(findButton_);
    layout->addLayout(urlRow);

    statusLabel_ = new QLabel(page);
    statusLabel_->setObjectName(QStringLiteral("add_feed.status"));
    statusLabel_->setWordWrap(true);
    layout->addWidget(statusLabel_);

    candidateList_ = new QListWidget(page);
    candidateList_->setObjectName(QStringLiteral("add_feed.candidates"));
    candidateList_->setAccessibleName(tr("Discovered feeds"));
    connect(candidateList_, &QListWidget::currentRowChanged, this,
            [this](int) { updateSubscribeEnabled(); });
    connect(candidateList_, &QListWidget::itemDoubleClicked, this,
            [this](QListWidgetItem*) { subscribe(); });
    layout->addWidget(candidateList_, 1);

    auto* options = new QFormLayout;
    options->setFieldGrowthPolicy(QFormLayout::ExpandingFieldsGrow);

    folderCombo_ = new QComboBox(page);
    folderCombo_->setObjectName(QStringLiteral("add_feed.folder"));
    folderCombo_->addItem(tr("(No folder)"), qint64{0});
    options->addRow(tr("Folder:"), folderCombo_);

    auto* pollRow = new QHBoxLayout;
    customPollCheck_ = new QCheckBox(tr("Override check interval:"), page);
    customPollCheck_->setObjectName(QStringLiteral("add_feed.poll_override"));
    pollSpin_ = new QSpinBox(page);
    pollSpin_->setObjectName(QStringLiteral("add_feed.poll_minutes"));
    pollSpin_->setAccessibleName(tr("Check interval in minutes"));
    pollSpin_->setRange(1, 1440);
    pollSpin_->setSuffix(tr(" min"));
    int defaultMinutes = 30;
    if (context_.settings != nullptr) {
        const int stored =
            context_.settings->value(QStringLiteral("polling.default_interval_min")).toInt();
        if (stored >= 1 && stored <= 1440) defaultMinutes = stored;
    }
    pollSpin_->setValue(defaultMinutes);
    pollSpin_->setEnabled(false);
    connect(customPollCheck_, &QCheckBox::toggled, pollSpin_, &QSpinBox::setEnabled);
    pollRow->addWidget(customPollCheck_);
    pollRow->addWidget(pollSpin_);
    pollRow->addStretch();
    options->addRow(tr("Polling:"), pollRow);
    layout->addLayout(options);

    auto* buttons = new QHBoxLayout;
    buttons->addStretch();
    cancelButton_ = new QPushButton(tr("Cancel"), page);
    connect(cancelButton_, &QPushButton::clicked, this, &AddFeedDialog::reject);
    subscribeButton_ = new QPushButton(tr("Subscribe"), page);
    subscribeButton_->setObjectName(QStringLiteral("add_feed.subscribe"));
    subscribeButton_->setEnabled(false);
    connect(subscribeButton_, &QPushButton::clicked, this, &AddFeedDialog::subscribe);
    buttons->addWidget(cancelButton_);
    buttons->addWidget(subscribeButton_);
    layout->addLayout(buttons);

    return page;
}

QWidget* AddFeedDialog::buildAdapterTab() {
    auto* page = new QWidget(this);
    auto* layout = new QVBoxLayout(page);
    layout->setContentsMargins(0, 6, 0, 0);

    adapterStack_ = new QStackedWidget(page);
    adapterPlaceholder_ = new StateView(context_.theme, page);
    adapterPlaceholder_->setState(
        StateView::State::Empty, tr("Source Adapters"),
        tr("Connect YouTube, Mastodon, Bluesky, Telegram, HTML scrape, or IMAP newsletter "
           "sources once a source registry is configured."));
    adapterStack_->addWidget(adapterPlaceholder_);

    auto* active = new QWidget(page);
    auto* activeLayout = new QVBoxLayout(active);
    activeLayout->setContentsMargins(0, 0, 0, 0);
    activeLayout->setSpacing(8);

    auto* pickerRow = new QHBoxLayout;
    pickerRow->addWidget(new QLabel(tr("Source:"), active));
    adapterCombo_ = new QComboBox(active);
    adapterCombo_->setObjectName(QStringLiteral("add_feed.adapter"));
    adapterCombo_->setAccessibleName(tr("Source"));
    connect(adapterCombo_, qOverload<int>(&QComboBox::currentIndexChanged), this,
            [this](int) { rebuildAdapterForm(); });
    pickerRow->addWidget(adapterCombo_, 1);
    activeLayout->addLayout(pickerRow);

    adapterDescription_ = new QLabel(active);
    adapterDescription_->setWordWrap(true);
    activeLayout->addWidget(adapterDescription_);

    auto* scroll = new QScrollArea(active);
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setFocusPolicy(Qt::NoFocus);
    scroll->setWidgetResizable(true);
    auto* host = new QWidget;
    auto* hostLayout = new QVBoxLayout(host);
    hostLayout->setContentsMargins(0, 0, 0, 0);
    adapterFields_ = new SourceFormWidget(host);
    hostLayout->addWidget(adapterFields_);
    hostLayout->addStretch(1);
    scroll->setWidget(host);
    activeLayout->addWidget(scroll, 1);

    adapterStatus_ = new QLabel(active);
    adapterStatus_->setWordWrap(true);
    activeLayout->addWidget(adapterStatus_);

    auto* btnRow = new QHBoxLayout;
    btnRow->addStretch();
    adapterSubmitButton_ = new QPushButton(tr("Add Source"), active);
    connect(adapterSubmitButton_, &QPushButton::clicked, this,
            &AddFeedDialog::resolveSelectedAdapter);
    btnRow->addWidget(adapterSubmitButton_);
    activeLayout->addLayout(btnRow);

    adapterStack_->addWidget(active);
    adapterStack_->setCurrentIndex(0);
    layout->addWidget(adapterStack_, 1);

    return page;
}

QWidget* AddFeedDialog::buildOpmlTab() {
    auto* page = new QWidget(this);
    auto* layout = new QVBoxLayout(page);
    layout->setContentsMargins(0, 12, 0, 0);
    layout->setSpacing(12);

    auto* intro = new QLabel(
        tr("Import your existing feeds and folder hierarchy from an OPML 2.0 subscription file."),
        page);
    intro->setWordWrap(true);
    layout->addWidget(intro);

    opmlChooseButton_ = new QPushButton(tr("Choose OPML File…"), page);
    opmlChooseButton_->setObjectName(QStringLiteral("add_feed.choose_opml"));
    connect(opmlChooseButton_, &QPushButton::clicked, this, [this] {
        QPointer<AddFeedDialog> guard(this);
        const QString path = QFileDialog::getOpenFileName(
            this, tr("Import Subscriptions (OPML)"), QString(),
            tr("OPML files (*.opml *.xml);;All files (*)"));
        if (!guard || path.isEmpty()) return;
        emit importOpmlRequested(path);
        if (opmlService_ == nullptr) return;
        opmlChooseButton_->setEnabled(false);
        opmlStatus_->setText(tr("Importing OPML…"));
        opmlService_->importFile(path).then(
            this, [this](QFuture<services::ImportReport> future) {
                opmlChooseButton_->setEnabled(true);
                if (future.resultCount() == 0) {
                    opmlStatus_->setText(tr("Import canceled."));
                    return;
                }
                const services::ImportReport report = future.result();
                opmlStatus_->setText(
                    report.ok()
                        ? tr("Imported %1 feed(s).").arg(report.importedCount)
                        : report.error);
                auto* reportDialog =
                    new ImportReportDialog(report, opmlService_, context_.theme, this);
                reportDialog->setAttribute(Qt::WA_DeleteOnClose);
                reportDialog->show();
            });
    });
    layout->addWidget(opmlChooseButton_, 0, Qt::AlignLeft);

    opmlStatus_ = new QLabel(page);
    opmlStatus_->setWordWrap(true);
    layout->addWidget(opmlStatus_);
    layout->addStretch(1);

    return page;
}

void AddFeedDialog::loadFolders() {
    if (context_.engine == nullptr) return;
    context_.engine
        ->submit(storage::StoragePriority::Interactive,
                 [](storage::StorageContext& context) {
                     QVector<Folder> folders;
                     storage::FolderRepository(context.db).list(&folders);
                     return folders;
                 })
        .then(this, [this](QFuture<QVector<Folder>> future) {
            if (future.resultCount() == 0) return;
            populateFolders(future.result());
        });
}

void AddFeedDialog::populateFolders(const QVector<Folder>& folders) {
    QHash<qint64, Folder> byId;
    for (const Folder& folder : folders) byId.insert(folder.id, folder);

    const std::optional<qint64> keep = pendingFolderId_ ? pendingFolderId_ : selectedFolderId();
    folderCombo_->clear();
    folderCombo_->addItem(tr("(No folder)"), qint64{0});
    for (const Folder& folder : folders) {
        folderCombo_->addItem(folderBreadcrumb(byId, folder.id), folder.id);
    }
    if (keep) {
        const int idx = folderCombo_->findData(*keep);
        if (idx >= 0) folderCombo_->setCurrentIndex(idx);
    }
}

void AddFeedDialog::rebuildAdapterForm() {
    adapterStatus_->clear();

    const int index = adapterCombo_->currentIndex();
    if (index < 0 || index >= static_cast<int>(adapterForms_.size())) return;
    const services::SourceForm& form = adapterForms_.at(index);
    adapterDescription_->setText(form.description);
    adapterSubmitButton_->setText(form.submitLabel.isEmpty() ? tr("Add Source") : form.submitLabel);
    adapterFields_->setForm(sources_ != nullptr ? sources_->adapter(form.id) : nullptr, form);
    orderFocusByLayout(this);
}

void AddFeedDialog::resolveSelectedAdapter() {
    if (sources_ == nullptr) return;
    const QString adapterId = adapterCombo_->currentData().toString();
    services::ISourceAdapter* adapter = sources_->adapter(adapterId);
    if (adapter == nullptr) return;

    const services::SourceValues values = adapterFields_->values();
    const QVector<services::SourceFieldError> errors = adapter->validate(values);
    if (!errors.isEmpty()) {
        adapterStatus_->setText(errors.first().message);
        return;
    }

    adapterSubmitButton_->setEnabled(false);
    adapterStatus_->setText(tr("Checking source…"));
    adapter->resolve(values).then(this, [this](QFuture<services::SourceResolveResult> future) {
        adapterSubmitButton_->setEnabled(true);
        if (future.resultCount() == 0) return;
        const services::SourceResolveResult result = future.result();
        if (!result.ok()) {
            const QString msg = !result.fieldErrors.isEmpty() ? result.fieldErrors.first().message
                                                              : result.error;
            adapterStatus_->setText(msg.isEmpty() ? tr("Could not resolve source.") : msg);
            return;
        }
        Feed feed;
        feed.sourceKind = result.subscription.kind;
        feed.url = result.subscription.url;
        feed.urlKey = result.subscription.urlKey;
        feed.title = result.subscription.title;
        feed.siteUrl = result.subscription.siteUrl;
        feed.sourceConfigJson = result.subscription.configJson;
        feed.pollIntervalMinutes =
            selectedPollInterval() ? selectedPollInterval()
                                   : result.subscription.pollIntervalMinutes;
        feed.folderId = selectedFolderId();
        finishSubscribe(std::move(feed), result.subscription.secret, adapterStatus_);
    });
}

void AddFeedDialog::finishSubscribe(Feed feed, QString secretToStore, QLabel* feedbackLabel) {
    QLabel* const feedback = feedbackLabel != nullptr ? feedbackLabel : statusLabel_;
    if (context_.engine == nullptr && context_.library == nullptr) {
        feedback->setText(tr("Storage service is unavailable."));
        return;
    }

    subscribing_ = true;
    subscribeButton_->setEnabled(false);
    if (adapterSubmitButton_ != nullptr) adapterSubmitButton_->setEnabled(false);
    const SourceKind kind = feed.sourceKind;

    QFuture<services::LibraryResult> future;
    if (context_.library != nullptr) {
        future = context_.library->addFeed(std::move(feed));
    } else {
        services::Library library(*context_.engine, context_.scheduler);
        future = library.addFeed(std::move(feed));
    }

    future.then(this, [this, kind, secretToStore, feedback](QFuture<services::LibraryResult> res) {
        subscribing_ = false;
        updateSubscribeEnabled();
        if (adapterSubmitButton_ != nullptr) adapterSubmitButton_->setEnabled(true);
        if (res.resultCount() == 0) return;
        const services::LibraryResult result = res.result();
        if (!result.ok()) {
            feedback->setText(result.error);
            return;
        }
        if (result.existed) {
            feedback->setText(tr("You are already subscribed to this feed."));
            return;
        }
        if (!secretToStore.isEmpty() && sources_ != nullptr) {
            QString secretError;
            if (!sources_->storeSecret(kind, result.id, secretToStore, &secretError)
                && !secretError.isEmpty()) {
                feedback->setText(secretError);
            }
        }
        emit feedSubscribed(result.id);
        accept();
    });
}

void AddFeedDialog::updateSubscribeEnabled() {
    if (subscribing_) {
        subscribeButton_->setEnabled(false);
        return;
    }
    const bool hasCandidate = candidateList_->currentRow() >= 0
                              && candidateList_->currentRow() < static_cast<int>(candidates_.size());
    const bool hasDirectUrl = services::FeedFinder::urlFromInput(urlEdit_->text()).isValid();
    subscribeButton_->setEnabled(hasCandidate || hasDirectUrl);
}

void AddFeedDialog::applyTheme() {
    const Theme& theme = themeOf(context_.theme);
    statusLabel_->setStyleSheet(QStringLiteral("QLabel { color: %1; }").arg(theme.muted.name()));
    adapterStatus_->setStyleSheet(QStringLiteral("QLabel { color: %1; }").arg(theme.muted.name()));
    opmlStatus_->setStyleSheet(QStringLiteral("QLabel { color: %1; }").arg(theme.muted.name()));
}

}  // namespace tide::ui
