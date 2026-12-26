#include "ui/shell/discover_page.h"

#include <QDialog>
#include <QDialogButtonBox>
#include <QFileDialog>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QPointer>
#include <QPushButton>
#include <QScrollArea>
#include <QStyleOptionButton>
#include <QStylePainter>
#include <QVBoxLayout>

#include "services/feed_finder.h"
#include "services/library.h"
#include "services/opml_service.h"
#include "services/sources/source_registry.h"
#include "ui/dialogs/add_feed_dialog.h"
#include "ui/widgets/accessibility.h"

namespace tide::ui {
namespace {

// A source card: half of a narrow pane wide, its name wrapped onto a second line if needed.
class SourceCard final : public QPushButton {
public:
    using QPushButton::QPushButton;

    QSize sizeHint() const override { return minimumSizeHint(); }
    QSize minimumSizeHint() const override { return {96, 2 * fontMetrics().height() + 16}; }

protected:
    void paintEvent(QPaintEvent*) override {
        QStylePainter painter(this);
        QStyleOptionButton option;
        initStyleOption(&option);
        option.text.clear();
        painter.drawControl(QStyle::CE_PushButton, option);
        painter.setPen(option.palette.color(QPalette::ButtonText));
        painter.drawText(rect().adjusted(6, 2, -6, -2), Qt::AlignCenter | Qt::TextWordWrap, text());
    }
};

}  // namespace

DiscoverPage::DiscoverPage(const AppContext& context, QWidget* parent)
    : QWidget(parent), context_(context) {
    setObjectName(QStringLiteral("discoverPage"));
    setAccessibleName(tr("Discover feeds"));

    auto* outer = new QVBoxLayout(this);
    outer->setContentsMargins(12, 16, 12, 12);
    outer->setSpacing(10);

    auto* heading = new QLabel(tr("Discover"), this);
    QFont hf = heading->font();
    hf.setPointSize(16);
    hf.setWeight(QFont::Bold);
    heading->setFont(hf);
    outer->addWidget(heading);

    auto* bar = new QHBoxLayout;
    input_ = new QLineEdit(this);
    input_->setObjectName(QStringLiteral("discover.input"));
    input_->setPlaceholderText(tr("Search for feeds or add a URL"));
    input_->setAccessibleName(tr("Feed or website URL"));
    auto* goBtn = new QPushButton(tr("Find"), this);
    goBtn->setAutoDefault(true);
    bar->addWidget(input_, 1);
    bar->addWidget(goBtn);
    outer->addLayout(bar);

    status_ = new QLabel(this);
    status_->setWordWrap(true);
    outer->addWidget(status_);

    results_ = new QListWidget(this);
    results_->setMaximumHeight(140);
    results_->setVisible(false);
    results_->setAccessibleName(tr("Discovered feeds"));
    outer->addWidget(results_);

    connect(goBtn, &QPushButton::clicked, this, &DiscoverPage::onLookup);
    connect(input_, &QLineEdit::returnPressed, this, &DiscoverPage::onLookup);
    connect(results_, &QListWidget::itemActivated, this, [this](QListWidgetItem* item) {
        if (item == nullptr || context_.library == nullptr) return;
        Feed f;
        f.url = item->data(Qt::UserRole).toString();
        f.title = item->text();
        context_.library->addFeed(f).then(this, [this](const services::LibraryResult& r) {
            if (r.ok()) {
                status_->setText(r.existed ? tr("Already subscribed.") : tr("Subscribed!"));
                emit feedSubscribed(r.id);
            } else {
                status_->setText(r.error);
            }
        });
    });

    // Source adapter cards grouped by Feeds / Social / More.
    if (context_.sources != nullptr) {
        auto* scroll = new QScrollArea(this);
        scroll->setWidgetResizable(true);
        scroll->setFrameShape(QFrame::NoFrame);
        scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        auto* container = new QWidget;
        auto* vbox = new QVBoxLayout(container);
        vbox->setContentsMargins(0, 0, 0, 0);
        vbox->setSpacing(10);

        auto addGroup = [&](services::SourceGroup group, const QString& title) {
            auto* lbl = new QLabel(title, container);
            QFont gf = lbl->font();
            gf.setWeight(QFont::DemiBold);
            lbl->setFont(gf);
            vbox->addWidget(lbl);

            auto* grid = new QGridLayout;
            grid->setColumnStretch(0, 1);
            grid->setColumnStretch(1, 1);
            int idx = 0;
            for (const services::SourceForm& form : context_.sources->forms()) {
                if (form.group != group) continue;
                auto* card = new SourceCard(form.title, container);
                card->setToolTip(form.description);
                card->setAccessibleName(form.title);
                card->setAccessibleDescription(form.description);
                card->setAutoDefault(false);
                const QString id = form.id;
                connect(card, &QPushButton::clicked, this,
                        [this, id] { openAdapterForm(id, {}); });
                grid->addWidget(card, idx / 2, idx % 2);
                ++idx;
            }
            vbox->addLayout(grid);
        };

        addGroup(services::SourceGroup::Feeds, tr("Feeds"));
        addGroup(services::SourceGroup::Social, tr("Social"));
        addGroup(services::SourceGroup::More, tr("More"));
        vbox->addStretch(1);
        scroll->setWidget(container);
        outer->addWidget(scroll, 1);
    }

    // OPML import / export bar at bottom (Feeder parity).
    auto* opmlBar = new QHBoxLayout;
    auto* importBtn = new QPushButton(tr("Import OPML..."), this);
    auto* exportBtn = new QPushButton(tr("Export as OPML..."), this);
    importBtn->setAutoDefault(false);
    exportBtn->setAutoDefault(false);
    importBtn->setObjectName(QStringLiteral("discover.importOpml"));
    exportBtn->setObjectName(QStringLiteral("discover.exportOpml"));
    opmlBar->addWidget(importBtn);
    opmlBar->addWidget(exportBtn);
    outer->addLayout(opmlBar);

    connect(importBtn, &QPushButton::clicked, this, &DiscoverPage::onImportOpml);
    connect(exportBtn, &QPushButton::clicked, this, &DiscoverPage::onExportOpml);
}

void DiscoverPage::onLookup() {
    const QString text = input_->text().trimmed();
    if (text.isEmpty()) return;

    if (context_.sources != nullptr) {
        if (const auto detected = context_.sources->detect(text)) {
            openAdapterForm(detected->adapterId, detected->values);
            return;
        }
    }

    if (context_.feedFinder == nullptr) {
        status_->setText(tr("Feed discovery is unavailable."));
        return;
    }
    status_->setText(tr("Searching for feeds..."));
    results_->clear();
    results_->setVisible(false);

    context_.feedFinder->find(text).then(
        this, [this](const services::DiscoveryResult& result) {
            if (!result.error.isEmpty()) {
                status_->setText(result.error);
                return;
            }
            if (result.feeds.isEmpty()) {
                status_->setText(tr("No feeds found at that address."));
                return;
            }
            status_->setText(
                tr("Found %1 feed(s). Double-click one to subscribe:").arg(result.feeds.size()));
            results_->clear();
            for (const services::DiscoveredFeed& c : result.feeds) {
                auto* item = new QListWidgetItem(
                    c.title.isEmpty() ? c.url.toString() : c.title, results_);
                item->setData(Qt::UserRole, c.url.toString(QUrl::FullyEncoded));
            }
            results_->setVisible(true);
        });
}

void DiscoverPage::openAdapterForm(const QString& adapterId,
                                   const QHash<QString, QString>& initialValues) {
    const QPointer<QDialog> dialog = createAdapterDialog(adapterId, initialValues);
    if (dialog == nullptr) return;
    dialog->exec();
    delete dialog.data();
}

QDialog* DiscoverPage::createAdapterDialog(const QString& adapterId,
                                           const QHash<QString, QString>& initialValues) {
    if (context_.sources == nullptr || context_.library == nullptr) return nullptr;
    services::ISourceAdapter* adapter = context_.sources->adapter(adapterId);
    if (adapter == nullptr) return nullptr;
    const services::SourceForm form = adapter->form();

    auto* dlg = new QDialog(this);
    dlg->setObjectName(QStringLiteral("discover.adapterDialog"));
    dlg->setWindowTitle(form.title);
    dlg->setMinimumWidth(440);
    auto* root = new QVBoxLayout(dlg);
    auto* desc = new QLabel(form.description, dlg);
    desc->setWordWrap(true);
    root->addWidget(desc);

    auto* fields = new SourceFormWidget(dlg);
    fields->setForm(adapter, form, initialValues);
    root->addWidget(fields);

    auto* errLabel = new QLabel(dlg);
    errLabel->setWordWrap(true);
    root->addWidget(errLabel);

    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, dlg);
    buttons->button(QDialogButtonBox::Ok)->setText(form.submitLabel);
    root->addWidget(buttons);
    connect(buttons, &QDialogButtonBox::rejected, dlg, &QDialog::reject);
    connect(buttons, &QDialogButtonBox::accepted, dlg,
            [this, dlg, fields, errLabel, buttons, adapter] {
        const services::SourceValues values = fields->values();
        const auto errors = adapter->validate(values);
        if (!errors.isEmpty()) {
            errLabel->setText(errors.first().message);
            return;
        }
        buttons->setEnabled(false);
        errLabel->setText(tr("Checking source..."));
        adapter->resolve(values).then(
            dlg, [this, dlg, errLabel, buttons](const services::SourceResolveResult& res) {
                buttons->setEnabled(true);
                if (!res.ok()) {
                    errLabel->setText(res.error.isEmpty() ? tr("Could not add source.") : res.error);
                    return;
                }
                Feed feed;
                feed.sourceKind = res.subscription.kind;
                feed.url = res.subscription.url;
                feed.urlKey = res.subscription.urlKey;
                feed.title = res.subscription.title;
                feed.siteUrl = res.subscription.siteUrl;
                feed.sourceConfigJson = res.subscription.configJson;
                feed.pollIntervalMinutes = res.subscription.pollIntervalMinutes;

                const QString secret = res.subscription.secret;
                const SourceKind kind = feed.sourceKind;
                context_.library->addFeed(feed).then(
                    dlg, [this, dlg, errLabel, secret, kind](const services::LibraryResult& lr) {
                        if (!lr.ok()) {
                            errLabel->setText(lr.error);
                            return;
                        }
                        if (!secret.isEmpty() && context_.sources != nullptr) {
                            QString kErr;
                            context_.sources->storeSecret(kind, lr.id, secret, &kErr);
                        }
                        emit feedSubscribed(lr.id);
                        dlg->accept();
                    });
            });
    });
    orderFocusByLayout(dlg);
    return dlg;
}

void DiscoverPage::onImportOpml() {
    if (context_.opml == nullptr) return;
    const QString path =
        QFileDialog::getOpenFileName(this, tr("Import OPML"), {}, tr("OPML Files (*.opml *.xml)"));
    if (path.isEmpty()) return;
    status_->setText(tr("Importing OPML..."));
    context_.opml->importFile(path).then(this, [this](const services::ImportReport& report) {
        if (!report.error.isEmpty()) {
            status_->setText(report.error);
            return;
        }
        status_->setText(tr("Imported %1 feed(s), %2 folder(s), skipped %3 duplicate(s).")
                             .arg(report.importedCount)
                             .arg(report.createdFolderCount)
                             .arg(report.skippedDuplicateCount));
    });
}

void DiscoverPage::onExportOpml() {
    if (context_.opml == nullptr) return;
    const QString path = QFileDialog::getSaveFileName(this, tr("Export OPML"),
                                                      QStringLiteral("tide-feeds.opml"),
                                                      tr("OPML Files (*.opml)"));
    if (path.isEmpty()) return;
    context_.opml->exportFile(path).then(this, [this](const services::ExportReport& report) {
        status_->setText(report.error.isEmpty()
                             ? tr("Exported %1 feed(s).").arg(report.feedCount)
                             : report.error);
    });
}

}  // namespace tide::ui
