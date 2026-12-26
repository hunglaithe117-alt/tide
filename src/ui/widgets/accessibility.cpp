#include "ui/widgets/accessibility.h"

#include <QAbstractButton>
#include <QAccessible>
#include <QAbstractItemView>
#include <QAbstractSpinBox>
#include <QAccessibleWidget>
#include <QButtonGroup>
#include <QComboBox>
#include <QLayout>
#include <QLineEdit>
#include <QList>
#include <QPlainTextEdit>
#include <QScrollArea>
#include <QSet>
#include <QSplitter>
#include <QStackedWidget>
#include <QTextEdit>

namespace tide::ui {
namespace {

class CheckableButtonAccessible final : public QAccessibleWidget {
public:
    explicit CheckableButtonAccessible(QAbstractButton* button)
        : QAccessibleWidget(button, QAccessible::Button) {}

    QAccessible::Role role() const override {
        if (!button()->isCheckable()) return QAccessible::Button;
        const bool exclusive =
            button()->autoExclusive()
            || (button()->group() != nullptr && button()->group()->exclusive());
        return exclusive ? QAccessible::RadioButton : QAccessible::CheckBox;
    }

    QString text(QAccessible::Text kind) const override {
        QString result = QAccessibleWidget::text(kind);
        if (kind == QAccessible::Name && result.isEmpty()) {
            result = button()->text();
            result.remove(QLatin1Char('&'));
        }
        return result;
    }

    QAccessible::State state() const override {
        QAccessible::State result = QAccessibleWidget::state();
        if (button()->isCheckable()) {
            result.checkable = true;
            result.checked = button()->isChecked();
        }
        return result;
    }

    QStringList actionNames() const override {
        QStringList names = QAccessibleWidget::actionNames();
        if (button()->isEnabled() && button()->isCheckable()) names.prepend(toggleAction());
        return names;
    }

    void doAction(const QString& name) override {
        if ((button()->isCheckable() && name == toggleAction()) || name == pressAction()) {
            button()->click();
            return;
        }
        QAccessibleWidget::doAction(name);
    }

private:
    QAbstractButton* button() const { return static_cast<QAbstractButton*>(widget()); }
};

// Qt's interface gives the current value as a drop-down's name, so its label is never spoken.
class ComboBoxAccessible final : public QAccessibleWidget {
public:
    explicit ComboBoxAccessible(QComboBox* combo)
        : QAccessibleWidget(combo, QAccessible::ComboBox) {}

    QString text(QAccessible::Text kind) const override {
        if (kind == QAccessible::Value) return combo()->currentText();
        QString result = QAccessibleWidget::text(kind);  // The accessible name, or the label.
        if (kind == QAccessible::Name && result.isEmpty()) result = combo()->currentText();
        return result;
    }

    QAccessible::State state() const override {
        QAccessible::State result = QAccessibleWidget::state();
        result.expandable = true;
        result.expanded = isOpen();
        result.collapsed = !result.expanded;
        result.editable = combo()->isEditable();
        return result;
    }

    // The one child is the list of choices; the text field of an editable box is its own control.
    int childCount() const override { return 1; }
    QAccessibleInterface* child(int index) const override {
        return index == 0 ? QAccessible::queryAccessibleInterface(combo()->view()) : nullptr;
    }
    int indexOfChild(const QAccessibleInterface* child) const override {
        return child != nullptr && child->object() == combo()->view() ? 0 : -1;
    }

    QStringList actionNames() const override {
        QStringList names = QAccessibleWidget::actionNames();
        if (combo()->isEnabled()) names << showMenuAction() << pressAction();
        return names;
    }

    void doAction(const QString& name) override {
        if (name != showMenuAction() && name != pressAction()) {
            QAccessibleWidget::doAction(name);
        } else if (isOpen()) {
            combo()->hidePopup();
        } else {
            combo()->showPopup();
        }
    }

private:
    QComboBox* combo() const { return static_cast<QComboBox*>(widget()); }
    bool isOpen() const { return combo()->view()->isVisible(); }
};

QAccessibleInterface* comboBoxFactory(const QString&, QObject* object) {
    auto* combo = qobject_cast<QComboBox*>(object);
    return combo != nullptr ? new ComboBoxAccessible(combo) : nullptr;
}

QAccessibleInterface* checkableButtonFactory(const QString&, QObject* object) {
    auto* button = qobject_cast<QAbstractButton*>(object);
    if (button == nullptr) return nullptr;
#if QT_VERSION >= QT_VERSION_CHECK(6, 5, 0)
    if (!button->isCheckable()) return nullptr;
#endif
    // On Qt 6.4, QAbstractButton::setCheckable(true) dispatches StateChangeEvent before updating
    // d->checkable, which would cache QAccessibleButton forever if we returned nullptr here.
    return new CheckableButtonAccessible(button);
}

void collectFocus(QWidget* widget, QList<QWidget*>* out);

void collectLayout(QLayout* layout, QList<QWidget*>* out, QSet<const QWidget*>* laidOut) {
    for (int i = 0; i < layout->count(); ++i) {
        QLayoutItem* item = layout->itemAt(i);
        if (QWidget* widget = item->widget()) {
            laidOut->insert(widget);
            collectFocus(widget, out);
        } else if (QLayout* inner = item->layout()) {
            collectLayout(inner, out, laidOut);
        }
    }
}

// A control whose own children are parts of it.
bool isLeaf(const QWidget* widget) {
    return qobject_cast<const QAbstractButton*>(widget) != nullptr
        || qobject_cast<const QLineEdit*>(widget) != nullptr
        || qobject_cast<const QComboBox*>(widget) != nullptr
        || qobject_cast<const QAbstractSpinBox*>(widget) != nullptr
        || qobject_cast<const QAbstractItemView*>(widget) != nullptr
        || qobject_cast<const QTextEdit*>(widget) != nullptr
        || qobject_cast<const QPlainTextEdit*>(widget) != nullptr;
}

void collectFocus(QWidget* widget, QList<QWidget*>* out) {
    if ((widget->focusPolicy() & Qt::TabFocus) != 0) out->append(widget);
    const auto children = widget->findChildren<QWidget*>(Qt::FindDirectChildrenOnly);
    if (isLeaf(widget)) {
        // A button laid over a list, such as its display options.
        for (QWidget* child : children) {
            if (qobject_cast<QAbstractButton*>(child) != nullptr) collectFocus(child, out);
        }
        return;
    }
    if (auto* splitter = qobject_cast<QSplitter*>(widget)) {
        for (int i = 0; i < splitter->count(); ++i) collectFocus(splitter->widget(i), out);
    } else if (auto* stack = qobject_cast<QStackedWidget*>(widget)) {
        for (int i = 0; i < stack->count(); ++i) collectFocus(stack->widget(i), out);
    } else if (auto* scroll = qobject_cast<QScrollArea*>(widget)) {
        if (scroll->widget() != nullptr) collectFocus(scroll->widget(), out);
    } else {
        QSet<const QWidget*> laidOut;
        if (widget->layout() != nullptr) collectLayout(widget->layout(), out, &laidOut);
        // Widgets placed by hand, such as a floating button, come after what is laid out.
        for (QWidget* child : children) {
            if (!child->isWindow() && !laidOut.contains(child)) collectFocus(child, out);
        }
    }
}

}  // namespace

void orderFocusByLayout(QWidget* root) {
    QList<QWidget*> order;
    collectFocus(root, &order);
    for (qsizetype i = 1; i < order.size(); ++i) {
        QWidget::setTabOrder(order.at(i - 1), order.at(i));
    }
}

void installAccessibility() {
    // Factories installed later are asked first, so this wins over the one Qt Widgets adds.
    QAccessible::installFactory(&checkableButtonFactory);
    QAccessible::installFactory(&comboBoxFactory);
}

}  // namespace tide::ui
