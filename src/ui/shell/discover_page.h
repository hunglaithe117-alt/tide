// Feeder-parity Discover page: paste any URL/handle for autodiscovery, source adapter cards
// grouped by Feeds / Social / More, plus OPML import and export.
#pragma once

#include <QWidget>

#include "ui/app_context.h"

class QDialog;
class QLabel;
class QLineEdit;
class QListWidget;

namespace tide::ui {

class DiscoverPage : public QWidget {
    Q_OBJECT

public:
    explicit DiscoverPage(const AppContext& context, QWidget* parent = nullptr);

    // The form of one source, not yet shown, owned by this page. Null when there is none.
    QDialog* createAdapterDialog(const QString& adapterId,
                                 const QHash<QString, QString>& initialValues = {});

signals:
    void feedSubscribed(qint64 feedId);

private:
    void onLookup();
    void openAdapterForm(const QString& adapterId, const QHash<QString, QString>& initialValues);
    void onImportOpml();
    void onExportOpml();

    AppContext context_;
    QLineEdit* input_ = nullptr;
    QLabel* status_ = nullptr;
    QListWidget* results_ = nullptr;
};

}  // namespace tide::ui
