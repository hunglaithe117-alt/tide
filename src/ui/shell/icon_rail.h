// Feeder-parity 38 pt vertical icon rail: Home, Feeds, Discover, Settings.
#pragma once

#include <QHash>
#include <QWidget>

namespace tide::ui {

class IconButton;
class ThemeManager;

enum class RailTab { Home = 0, Feeds, Discover, Settings };

class IconRail : public QWidget {
    Q_OBJECT

public:
    explicit IconRail(const ThemeManager* theme, QWidget* parent = nullptr);

    RailTab currentTab() const { return current_; }
    void setCurrentTab(RailTab tab);

signals:
    void tabChanged(tide::ui::RailTab tab);
    void tabClicked(tide::ui::RailTab tab);

protected:
    void paintEvent(QPaintEvent* event) override;

private:
    const ThemeManager* theme_;
    RailTab current_ = RailTab::Home;
    QHash<int, IconButton*> buttons_;
};

}  // namespace tide::ui
