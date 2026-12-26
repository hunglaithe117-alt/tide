#include "ui/settings/theme_picker.h"

#include <QHBoxLayout>
#include <QKeyEvent>
#include <QPainter>
#include <QPainterPath>
#include <QVBoxLayout>

#include "services/settings_store.h"
#include "ui/settings/form.h"
#include "ui/widgets/buttons.h"

namespace tide::ui {
namespace {

const QString kThemeKey = QStringLiteral("reading.theme");
const QString kSystem = QStringLiteral("system");
constexpr int kPictureHeight = 76;
constexpr int kLabelHeight = 26;

// A small window: rail, two list rows and a page of text.
void paintWindow(QPainter* painter, const QRectF& frame, const Theme& theme) {
    QPainterPath clip;
    clip.addRoundedRect(frame, 8, 8);
    painter->save();
    painter->setClipPath(clip);
    painter->fillRect(frame, theme.surface);
    const double listWidth = frame.width() * 0.42;
    painter->fillRect(QRectF(frame.left(), frame.top(), listWidth, frame.height()), theme.rail);

    painter->setPen(Qt::NoPen);
    const auto bar = [&](double x, double y, double width, double height, const QColor& color) {
        painter->setBrush(color);
        painter->drawRoundedRect(QRectF(frame.left() + x, frame.top() + y, width, height),
                                 height / 2, height / 2);
    };
    bar(10, 12, listWidth * 0.35, 4, theme.accent);
    for (const double y : {26.0, 46.0}) {
        bar(10, y, listWidth - 24, 4, theme.text);
        bar(10, y + 8, listWidth - 34, 3, theme.muted);
    }
    const double page = listWidth + 12;
    const double pageWidth = frame.width() - page - 14;
    bar(page, 13, pageWidth * 0.75, 6, theme.text);
    for (const double y : {30.0, 39.0, 48.0}) bar(page, y, pageWidth, 3, theme.muted);
    bar(page, 57, pageWidth * 0.6, 3, theme.muted);
    painter->restore();
}

}  // namespace

class ThemePicker::Thumbnail : public QAbstractButton {
public:
    Thumbnail(const Theme& shown, const QString& label, const ThemeManager* theme, QWidget* parent)
        : QAbstractButton(parent), shown_(shown), theme_(theme) {
        setText(label);
        setAccessibleName(label);
        setObjectName(QStringLiteral("theme.") + shown.name);
        setCheckable(true);
        setAutoExclusive(false);
        setFocusPolicy(Qt::TabFocus);
        setCursor(Qt::PointingHandCursor);
        setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        QFont small = font();
        small.setPixelSize(12);
        setFont(small);
    }

    const QString& themeName() const { return shown_.name; }
    QSize sizeHint() const override { return {116, kPictureHeight + kLabelHeight}; }

protected:
    void paintEvent(QPaintEvent*) override {
        const Theme& theme = themeOf(theme_);
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing);
        const QRectF frame(3, 3, width() - 6, kPictureHeight - 6);
        paintWindow(&painter, frame, shown_);
        painter.setBrush(Qt::NoBrush);
        painter.setPen(QPen(isChecked() ? theme.accent : theme.border, isChecked() ? 2.5 : 1));
        painter.drawRoundedRect(frame, 8, 8);

        const QRect label(0, kPictureHeight, width(), kLabelHeight);
        painter.setPen(isChecked() ? theme.accent : theme.text);
        painter.drawText(label, Qt::AlignCenter, text());
        if (hasFocus()) {
            painter.setPen(QPen(theme.accent, 2));
            painter.drawRoundedRect(label.adjusted(18, 3, -18, -3), 6, 6);
        }
    }

private:
    Theme shown_;
    const ThemeManager* theme_;
};

ThemePicker::ThemePicker(services::SettingsStore* settings, const ThemeManager* theme,
                         QWidget* parent)
    : QWidget(parent), settings_(settings), theme_(theme) {
    auto* pictures = new QHBoxLayout;
    pictures->setSpacing(10);
    const auto add = [&](const Theme& shown, const QString& label) {
        auto* thumbnail = new Thumbnail(shown, label, theme, this);
        connect(thumbnail, &QAbstractButton::clicked, this, [this, thumbnail] {
            settings_->set(kThemeKey, thumbnail->themeName());
            refresh();
        });
        thumbnails_.append(thumbnail);
        pictures->addWidget(thumbnail);
    };
    add(Theme::light(), tr("Light"));
    add(Theme::dark(), tr("Dark"));
    add(Theme::sepia(), tr("Sepia"));

    followSystem_ = new Switch(theme, this);
    followSystem_->setObjectName(kThemeKey);
    connect(followSystem_, &QAbstractButton::clicked, this, [this](bool on) {
        // Switching off keeps what is on screen.
        settings_->set(kThemeKey, on ? kSystem : themeOf(theme_).name);
        refresh();
    });

    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 12, 0, 0);
    layout->setSpacing(2);
    pictures->setContentsMargins(14, 0, 14, 0);
    layout->addLayout(pictures);
    layout->addWidget(new SettingsRow(tr("Follow the system"),
                                      tr("Light or dark, as macOS is set."), followSystem_));

    setEnabled(settings_ != nullptr);
    if (settings_ != nullptr) {
        connect(settings_, &services::SettingsStore::settingChanged, this,
                [this](const QString& key) {
                    if (key == kThemeKey) refresh();
                });
    }
    if (theme_ != nullptr) connect(theme_, &ThemeManager::changed, this, &ThemePicker::refresh);
    refresh();
}

void ThemePicker::refresh() {
    const QString stored =
        settings_ != nullptr ? settings_->value(kThemeKey).toString() : themeOf(theme_).name;
    const QString shown = stored == kSystem ? themeOf(theme_).name : stored;
    followSystem_->setChecked(stored == kSystem);
    for (Thumbnail* thumbnail : thumbnails_) {
        thumbnail->setChecked(thumbnail->themeName() == shown);
        thumbnail->update();
    }
}

}  // namespace tide::ui
