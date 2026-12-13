// The compiled-in settings schema (05 §7.2).
//
// Every portable preference has exactly one row here: its key, its JSON-typed value, its
// default and, where the spec gives one, its range. SettingsStore (T1.5) persists and
// broadcasts changes; this header is the single source of truth for what a valid key and
// value are, so the preference dialog, the OPML import and the config validator cannot drift.
#pragma once

#include <QString>
#include <QStringList>
#include <QVariant>
#include <QVector>

#include <optional>

namespace tide::core {

// The value domain of a setting. Int and Double are distinct because 05 §7.2's ranges are
// expressed per type ("int (12–28)" vs "double (1.2–2.0)"), and a JSON round trip must not
// turn 15 into 15.0 and back into an out-of-range value.
enum class SettingType : int {
    Bool = 0,
    Int,
    Double,
    String,
    Enum  // String constrained to allowedValues.
};

struct SettingRange {
    bool hasMinimum = false;
    double minimum = 0.0;
    bool hasMaximum = false;
    double maximum = 0.0;
};

struct SettingSpec {
    QString key;
    SettingType type = SettingType::String;
    QVariant defaultValue;
    std::optional<SettingRange> range;  // Numeric types only.
    QStringList allowedValues;          // Enum only; empty means "the value set is still open".
};

// A shortcut's compiled-in binding (05 §6): the command id that forms the `shortcuts.<id>`
// key and the portable QKeySequence text that is its default. Empty text means unbound.
struct ShortcutDefault {
    QString commandId;
    QString sequence;
};

// Outcome of validating one candidate value. `value` is always what a caller should keep:
// the coerced value on success, the schema default when the candidate was rejected.
struct SettingValidation {
    bool ok = false;
    QVariant value;
    QString error;
};

class SettingsSchema {
public:
    SettingsSchema() = delete;

    // All rows, in 05 §7.2 table order, followed by `reading.mark_duplicates_read` and the
    // `shortcuts.*` rows.
    static const QVector<SettingSpec>& specs();

    // Returns nullptr for an unknown key.
    static const SettingSpec* find(const QString& key);

    static bool contains(const QString& key);

    // The default for `key`, or an invalid QVariant for an unknown key.
    static QVariant defaultValue(const QString& key);

    // Checks `candidate` against the row's type, range and allowed values. A value of the
    // wrong type (say a QString for an Int row) is accepted when it parses exactly, because
    // the `setting` table stores JSON-encoded text (05 §7.2).
    static SettingValidation validate(const QString& key, const QVariant& candidate);

    // The compiled-in command ids and their default key sequences (05 §6).
    static const QVector<ShortcutDefault>& shortcutDefaults();

    // `shortcuts.` + commandId.
    static QString shortcutKey(const QString& commandId);
};

}  // namespace tide::core
