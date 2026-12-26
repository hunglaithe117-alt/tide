// The Settings screen: a home page of groups, and one page per larger subject.
#pragma once

#include <QHash>
#include <QString>
#include <QWidget>

#include <functional>

#include "ui/app_context.h"

class QStackedWidget;

namespace tide::ui {

class LinkRow;
class SettingBinder;
class SettingsColumn;
class SettingsGroup;

class SettingsPage : public QWidget {
    Q_OBJECT

public:
    // Sections whose service is missing from `context` are left out.
    explicit SettingsPage(const AppContext& context, QWidget* parent = nullptr);

    // "home", "shortcuts", "data", "integrations", "publishing", "ai", "sync", "assistant" or
    // "about". An unknown or missing section shows the home page.
    void openSection(const QString& id);
    QString currentSection() const;

    // Opens the rules editor window, or brings it to the front.
    void openRules();

private:
    using Factory = std::function<SettingsColumn*()>;

    SettingsColumn* buildHome();
    void addAppearance(SettingsColumn* page);
    void addReading(SettingsColumn* page);
    void addRefreshing(SettingsColumn* page);
    void addNotifications(SettingsColumn* page);
    void addStorage(SettingsColumn* page);
    void addSystem(SettingsColumn* page);
    void addSections(SettingsColumn* page);
    LinkRow* addSection(SettingsGroup* group, const QString& id, const Factory& factory,
                        LinkRow* row);

    AppContext context_;
    SettingBinder* binder_;
    QStackedWidget* stack_;
    QHash<QString, Factory> factories_;  // Pages are built when first opened.
    QHash<QString, SettingsColumn*> pages_;
    QHash<QString, LinkRow*> rows_;  // To return the focus to on "back".
    QWidget* rulesWindow_ = nullptr;
};

}  // namespace tide::ui
