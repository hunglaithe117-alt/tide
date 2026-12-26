// Subscribe to a new feed via autodiscovery, a source adapter, or OPML import.
#pragma once

#include <QDialog>
#include <QHash>
#include <QString>
#include <QUrl>
#include <QVector>

#include <optional>

#include "core/types.h"
#include "services/feed_finder.h"
#include "services/sources/source_adapter.h"
#include "ui/app_context.h"

class QCheckBox;
class QComboBox;
class QFormLayout;
class QLabel;
class QLineEdit;
class QListWidget;
class QPushButton;
class QSpinBox;
class QStackedWidget;
class QVBoxLayout;
class QWidget;

namespace tide::services {
class OpmlService;
class SourceRegistry;
}  // namespace tide::services

namespace tide::ui {

class StateView;
class TabStrip;

// The fields of one source adapter's form, each drawn after its type, with the rarely needed ones
// behind a disclosure. A form that takes CSS selectors can preview what they find.
class SourceFormWidget : public QWidget {
    Q_OBJECT

public:
    static constexpr int kPreviewRows = 5;

    explicit SourceFormWidget(QWidget* parent = nullptr);

    // Replaces the fields. `adapter` is what previews and must outlive this widget.
    void setForm(services::ISourceAdapter* adapter, const services::SourceForm& form,
                 const services::SourceValues& initial = {});
    services::SourceValues values() const;

public slots:
    // Looks the source up with what is typed and lists the first rows found.
    void preview();

private:
    services::ISourceAdapter* adapter_ = nullptr;
    QVBoxLayout* layout_ = nullptr;
    QWidget* body_ = nullptr;
    QHash<QString, QWidget*> editors_;
    QPushButton* previewButton_ = nullptr;
    QLabel* previewStatus_ = nullptr;
    QListWidget* previewList_ = nullptr;
    quint64 generation_ = 0;
};

class AddFeedDialog : public QDialog {
    Q_OBJECT

public:
    explicit AddFeedDialog(const AppContext& context, QWidget* parent = nullptr);
    ~AddFeedDialog() override;

    // Override services from AppContext (initialized from context.sources / context.opml).
    void setSourceRegistry(services::SourceRegistry* sources);
    void setOpmlService(services::OpmlService* opmlService);

    void setInitialUrl(const QString& url);
    void setActiveTab(int index);
    int activeTab() const;

    // Inspection / test helpers.
    int candidateCount() const;
    QString selectedFeedUrl() const;
    std::optional<qint64> selectedFolderId() const;
    std::optional<int> selectedPollInterval() const;
    QString statusText() const;

    void setFolderId(std::optional<qint64> folderId);
    void setPollIntervalOverride(std::optional<int> minutes);

public slots:
    void startDiscovery();
    void subscribe();

signals:
    void discoveryFinished(const tide::services::DiscoveryResult& result);
    void feedSubscribed(qint64 feedId);
    void importOpmlRequested(const QString& filePath);

protected:
    void reject() override;

private:
    QWidget* buildUrlTab();
    QWidget* buildAdapterTab();
    QWidget* buildOpmlTab();
    void loadFolders();
    void populateFolders(const QVector<Folder>& folders);
    void rebuildAdapterForm();
    void resolveSelectedAdapter();
    void finishSubscribe(Feed feed, QString secretToStore = {}, QLabel* feedbackLabel = nullptr);
    void updateSubscribeEnabled();
    void applyTheme();

    AppContext context_;
    services::SourceRegistry* sources_ = nullptr;
    services::OpmlService* opmlService_ = nullptr;

    TabStrip* tabs_ = nullptr;
    QStackedWidget* pages_ = nullptr;

    // Tab 0: Feed URL autodiscovery.
    QLineEdit* urlEdit_ = nullptr;
    QPushButton* findButton_ = nullptr;
    QLabel* statusLabel_ = nullptr;
    QListWidget* candidateList_ = nullptr;
    QComboBox* folderCombo_ = nullptr;
    QCheckBox* customPollCheck_ = nullptr;
    QSpinBox* pollSpin_ = nullptr;
    QPushButton* subscribeButton_ = nullptr;
    QPushButton* cancelButton_ = nullptr;

    QVector<services::DiscoveredFeed> candidates_;
    quint64 discoveryGeneration_ = 0;
    bool subscribing_ = false;
    std::optional<qint64> pendingFolderId_;

    // Tab 1: Source Adapter.
    QStackedWidget* adapterStack_ = nullptr;
    StateView* adapterPlaceholder_ = nullptr;
    QComboBox* adapterCombo_ = nullptr;
    QLabel* adapterDescription_ = nullptr;
    SourceFormWidget* adapterFields_ = nullptr;
    QLabel* adapterStatus_ = nullptr;
    QPushButton* adapterSubmitButton_ = nullptr;
    QVector<services::SourceForm> adapterForms_;

    // Tab 2: Import OPML.
    QLabel* opmlStatus_ = nullptr;
    QPushButton* opmlChooseButton_ = nullptr;
};

}  // namespace tide::ui
