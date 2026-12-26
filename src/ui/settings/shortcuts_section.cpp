#include "ui/settings/shortcuts_section.h"

#include <QHBoxLayout>
#include <QKeySequence>
#include <QKeySequenceEdit>
#include <QPushButton>

#include "core/settings_schema.h"
#include "services/settings_store.h"

namespace tide::ui {
namespace {

QString humanCommandName(const QString& id) {
    QString out = id;
    out.replace(QLatin1Char('_'), QLatin1Char(' '));
    if (!out.isEmpty()) out[0] = out[0].toUpper();
    return out;
}

}  // namespace

ShortcutsSection::ShortcutsSection(services::SettingsStore& settings, const ThemeManager* theme,
                                   QWidget* parent)
    : SettingsColumn(tr("Keyboard shortcuts"), tr("Settings"), theme, parent),
      settings_(settings),
      theme_(theme) {
    errorLabel_ = mutedLabel({}, this);
    errorLabel_->setVisible(false);
    add(errorLabel_);

    SettingsGroup* group = addGroup(tr("Commands"));
    for (const core::ShortcutDefault& def : core::SettingsSchema::shortcutDefaults()) {
        auto* rowWidget = new QWidget;
        auto* rowLayout = new QHBoxLayout(rowWidget);
        rowLayout->setContentsMargins(0, 0, 0, 0);
        rowLayout->setSpacing(6);

        auto* edit = new QKeySequenceEdit(rowWidget);
#if QT_VERSION >= QT_VERSION_CHECK(6, 5, 0)
        edit->setMaximumSequenceLength(1);
#endif
        edit->setMaximumWidth(140);
        edit->setAccessibleName(tr("Shortcut for %1").arg(humanCommandName(def.commandId)));
        edit->setObjectName(QStringLiteral("shortcut.") + def.commandId);
        const QString key = core::SettingsSchema::shortcutKey(def.commandId);
        edit->setKeySequence(QKeySequence(settings_.value(key).toString()));

        auto* clearBtn = new QPushButton(tr("Clear"), rowWidget);
        clearBtn->setAutoDefault(false);
        clearBtn->setAccessibleName(tr("Clear shortcut for %1").arg(humanCommandName(def.commandId)));

        rowLayout->addWidget(edit);
        rowLayout->addWidget(clearBtn);

        const QString commandId = def.commandId;
        connect(edit, &QKeySequenceEdit::editingFinished, this,
                [this, commandId, edit] { applyBinding(commandId, edit); });
        connect(clearBtn, &QPushButton::clicked, this, [this, commandId, edit] {
            edit->clear();
            applyBinding(commandId, edit);
        });

        edits_.insert(commandId, edit);
        group->addRow(humanCommandName(commandId), {}, rowWidget);
    }

    SettingsGroup* actions = addGroup();
    auto* resetBtn = new QPushButton(tr("Reset to defaults"));
    resetBtn->setAutoDefault(false);
    resetBtn->setObjectName(QStringLiteral("shortcuts.reset"));
    connect(resetBtn, &QPushButton::clicked, this, &ShortcutsSection::resetDefaults);
    actions->addRow(tr("Defaults"), tr("Restore every shortcut to its original key."), resetBtn);

    connect(&settings_, &services::SettingsStore::settingChanged, this,
            [this](const QString& key) {
                if (key.startsWith(QLatin1String("shortcuts."))) reloadFromStore();
            });
}

void ShortcutsSection::applyBinding(const QString& commandId, QKeySequenceEdit* edit) {
    const QString seq = edit->keySequence().toString(QKeySequence::PortableText);
    const QString targetKey = core::SettingsSchema::shortcutKey(commandId);

    if (!seq.isEmpty()) {
        for (const core::ShortcutDefault& other : core::SettingsSchema::shortcutDefaults()) {
            if (other.commandId == commandId) continue;
            const QString otherSeq =
                settings_.value(core::SettingsSchema::shortcutKey(other.commandId)).toString();
            if (!otherSeq.isEmpty() && otherSeq.compare(seq, Qt::CaseInsensitive) == 0) {
                setErrorText(errorLabel_,
                             tr("'%1' is already assigned to %2.")
                                 .arg(seq, humanCommandName(other.commandId)),
                             theme_);
                edit->setKeySequence(QKeySequence(settings_.value(targetKey).toString()));
                return;
            }
        }
    }

    setErrorText(errorLabel_, {}, theme_);
    // A cleared shortcut is an empty string: a null one is stored as SQL NULL and refused.
    settings_.set(targetKey, seq.isEmpty() ? QStringLiteral("") : seq);
}

void ShortcutsSection::resetDefaults() {
    setErrorText(errorLabel_, {}, theme_);
    for (const core::ShortcutDefault& def : core::SettingsSchema::shortcutDefaults()) {
        settings_.set(core::SettingsSchema::shortcutKey(def.commandId), def.sequence);
    }
    reloadFromStore();
}

void ShortcutsSection::reloadFromStore() {
    for (auto it = edits_.cbegin(); it != edits_.cend(); ++it) {
        const QString seq =
            settings_.value(core::SettingsSchema::shortcutKey(it.key())).toString();
        const QKeySequence ks(seq);
        if (it.value()->keySequence() != ks) {
            it.value()->setKeySequence(ks);
        }
    }
}

}  // namespace tide::ui
