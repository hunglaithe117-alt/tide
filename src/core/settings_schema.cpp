#include "core/settings_schema.h"

#include <QHash>
#include <QLatin1Char>
#include <QLatin1String>
#include <QMetaType>
#include <QRegularExpression>
#include <QStringList>
#include <QVariant>

#include <cmath>
#include <limits>
#include <optional>

namespace tide::core {
namespace {

void addBool(QVector<SettingSpec>& specs, const QString& key, bool defaultValue) {
    specs.append(SettingSpec{key, SettingType::Bool, QVariant(defaultValue), std::nullopt, {}});
}

// `limit` is nullopt where the setting has no range. Out-of-range values are rejected rather than
// clamped, so a corrupt setting is visible instead of silently corrected.
void addInt(QVector<SettingSpec>& specs, const QString& key, int defaultValue,
            std::optional<SettingRange> limit = std::nullopt) {
    specs.append(SettingSpec{key, SettingType::Int, QVariant(defaultValue), limit, {}});
}

void addDouble(QVector<SettingSpec>& specs, const QString& key, double defaultValue,
               std::optional<SettingRange> limit = std::nullopt) {
    specs.append(SettingSpec{key, SettingType::Double, QVariant(defaultValue), limit, {}});
}

void addString(QVector<SettingSpec>& specs, const QString& key, const QString& defaultValue) {
    specs.append(SettingSpec{key, SettingType::String, QVariant(defaultValue), std::nullopt, {}});
}

void addEnum(QVector<SettingSpec>& specs, const QString& key, const QString& defaultValue,
             const QStringList& allowedValues) {
    specs.append(
        SettingSpec{key, SettingType::Enum, QVariant(defaultValue), std::nullopt, allowedValues});
}

// Changing a default here changes what every existing installation reads until the user
// overrides it.
QVector<SettingSpec> buildSpecs() {
    QVector<SettingSpec> specs;
    specs.reserve(51);

    addInt(specs, QStringLiteral("polling.default_interval_min"), 30,
           SettingRange{true, 1.0, true, 1440.0});
    addBool(specs, QStringLiteral("polling.pause_on_lock_idle"), true);

    addInt(specs, QStringLiteral("retention.per_feed_default"), 500,
           SettingRange{true, 0.0, false, 0.0});  // 0 = unlimited.
    addInt(specs, QStringLiteral("retention.global_max"), 200000,
           SettingRange{true, 0.0, false, 0.0});
    addInt(specs, QStringLiteral("retention.protect_unread_days"), 30,
           SettingRange{true, 0.0, false, 0.0});  // Negative days would disable the protection.

    addEnum(specs, QStringLiteral("reading.theme"), QStringLiteral("system"),
            {QStringLiteral("system"), QStringLiteral("light"), QStringLiteral("dark"),
             QStringLiteral("sepia")});
    addString(specs, QStringLiteral("reading.font_family"), QStringLiteral("-apple-system"));
    addInt(specs, QStringLiteral("reading.font_size_px"), 15,
           SettingRange{true, 12.0, true, 28.0});
    addDouble(specs, QStringLiteral("reading.line_height"), 1.55,
              SettingRange{true, 1.2, true, 2.0});
    addInt(specs, QStringLiteral("reading.max_width_px"), 720,
           SettingRange{true, 560.0, true, 1000.0});
    addBool(specs, QStringLiteral("reading.load_remote_images"), true);
    addBool(specs, QStringLiteral("reading.auto_extract_truncated"), true);
    addBool(specs, QStringLiteral("reading.collapse_duplicates"), true);
    addInt(specs, QStringLiteral("reading.duplicate_window_hours"), 72,
           SettingRange{true, 0.0, false, 0.0});

    addBool(specs, QStringLiteral("reading.mark_duplicates_read"), false);

    addDouble(specs, QStringLiteral("tts.rate"), 1.0, SettingRange{true, 0.75, true, 2.5});
    addString(specs, QStringLiteral("tts.voice"), QString());  // Empty: the system voice.

    // The image cache has no upper bound, so only the lower one is enforced.
    addInt(specs, QStringLiteral("cache.image_max_mb"), 200,
           SettingRange{true, 0.0, false, 0.0});

    addBool(specs, QStringLiteral("notifications.enabled"), true);
    addBool(specs, QStringLiteral("notifications.quiet_hours_enabled"), false);
    addString(specs, QStringLiteral("notifications.quiet_start"), QStringLiteral("22:00"));
    addString(specs, QStringLiteral("notifications.quiet_end"), QStringLiteral("08:00"));
    addBool(specs, QStringLiteral("notifications.dock_badge"), true);

    addBool(specs, QStringLiteral("network.allow_local_feeds"), false);

    // JSON owned by OutboxService. Never holds an address or a credential.
    addString(specs, QStringLiteral("integrations.targets"), QStringLiteral("[]"));
    addString(specs, QStringLiteral("integrations.digest_state"), QStringLiteral("{}"));

    addBool(specs, QStringLiteral("ai.enabled"), false);
    addString(specs, QStringLiteral("ai.base_url"), QString());
    addString(specs, QStringLiteral("ai.model"), QString());
    // Empty means the language the system runs in.
    addString(specs, QStringLiteral("ai.target_language"), QString());
    addInt(specs, QStringLiteral("ai.rules_daily_calls"), 1000,
           SettingRange{true, 0.0, false, 0.0});  // 0 = unlimited.
    // Written by AiRules, not by the user: progress and today's call count, as JSON.
    addString(specs, QStringLiteral("ai.rules_state"), QString());

    addBool(specs, QStringLiteral("mcp.enabled"), false);

    addEnum(specs, QStringLiteral("sync.backend"), QStringLiteral("none"),
            {QStringLiteral("none"), QStringLiteral("freshrss")});
    addString(specs, QStringLiteral("sync.server_url"), QString());
    addString(specs, QStringLiteral("sync.username"), QString());
    addInt(specs, QStringLiteral("sync.interval_min"), 15, SettingRange{true, 5.0, true, 1440.0});
    // The values are spdlog's level names.
    addEnum(specs, QStringLiteral("logging.level"), QStringLiteral("info"),
            {QStringLiteral("trace"), QStringLiteral("debug"), QStringLiteral("info"),
             QStringLiteral("warn"), QStringLiteral("error"), QStringLiteral("critical"),
             QStringLiteral("off")});

    // One `shortcuts.*` key per command id. The values are QKeySequence text, a Qt6::Gui type, so
    // the schema can only check that they are strings. "" means unbound.
    for (const ShortcutDefault& shortcut : SettingsSchema::shortcutDefaults()) {
        addString(specs, SettingsSchema::shortcutKey(shortcut.commandId), shortcut.sequence);
    }

    return specs;
}

const QHash<QString, int>& specIndex() {
    static const QHash<QString, int> index = [] {
        QHash<QString, int> built;
        const QVector<SettingSpec>& specs = SettingsSchema::specs();
        for (int row = 0; row < specs.size(); ++row) {
            built.insert(specs.at(row).key, row);
        }
        return built;
    }();
    return index;
}

bool isClockKey(const QString& key) {
    return key == QLatin1String("notifications.quiet_start")
        || key == QLatin1String("notifications.quiet_end");
}

// Quiet-hours values are a "HH:MM" shape, not a numeric range.
bool matchesClockFormat(const QString& text) {
    static const QRegularExpression pattern(
        QStringLiteral("^(?:[01][0-9]|2[0-3]):[0-5][0-9]$"));
    return pattern.match(text).hasMatch();
}

// NaN compares false against both bounds, so a non-finite candidate would pass a plain
// "value < min || value > max" test; validateDouble() rejects it before this is reached.
bool withinRange(double value, const SettingRange& range) {
    if (range.hasMinimum && value < range.minimum) return false;
    if (range.hasMaximum && value > range.maximum) return false;
    return true;
}

QString describeRange(const SettingRange& range) {
    if (range.hasMinimum && range.hasMaximum) {
        return QStringLiteral("%1..%2").arg(range.minimum).arg(range.maximum);
    }
    if (range.hasMinimum) return QStringLiteral(">= %1").arg(range.minimum);
    return QStringLiteral("<= %1").arg(range.maximum);
}

SettingValidation rejected(const SettingSpec& spec, const QString& detail) {
    SettingValidation validation;
    validation.ok = false;
    validation.value = spec.defaultValue;
    validation.error = QStringLiteral("%1: %2").arg(spec.key, detail);
    return validation;
}

SettingValidation accepted(const QVariant& value) {
    SettingValidation validation;
    validation.ok = true;
    validation.value = value;
    return validation;
}

SettingValidation validateBool(const SettingSpec& spec, const QVariant& candidate) {
    switch (candidate.typeId()) {
    case QMetaType::Bool:
        return accepted(candidate);
    case QMetaType::Int:
    case QMetaType::LongLong: {
        const qlonglong number = candidate.toLongLong();
        if (number == 0 || number == 1) return accepted(QVariant(number == 1));
        return rejected(spec, QStringLiteral("expected a boolean, got %1").arg(number));
    }
    case QMetaType::QString: {
        const QString text = candidate.toString().trimmed().toLower();
        if (text == QLatin1String("true") || text == QLatin1String("1")) {
            return accepted(QVariant(true));
        }
        if (text == QLatin1String("false") || text == QLatin1String("0")) {
            return accepted(QVariant(false));
        }
        return rejected(spec,
                        QStringLiteral("expected a boolean, got \"%1\"").arg(candidate.toString()));
    }
    default:
        return rejected(spec, QStringLiteral("expected a boolean"));
    }
}

SettingValidation validateInt(const SettingSpec& spec, const QVariant& candidate) {
    switch (candidate.typeId()) {
    case QMetaType::Int:
    case QMetaType::LongLong: {
        const qlonglong number = candidate.toLongLong();
        if (number < std::numeric_limits<int>::min()
            || number > std::numeric_limits<int>::max()) {
            return rejected(spec, QStringLiteral("%1 is not a 32-bit integer").arg(number));
        }
        if (spec.range && !withinRange(static_cast<double>(number), *spec.range)) {
            return rejected(spec, QStringLiteral("%1 is outside %2")
                                    .arg(number)
                                    .arg(describeRange(*spec.range)));
        }
        return accepted(QVariant(static_cast<int>(number)));
    }
    case QMetaType::Double: {
        // A JSON number can arrive as a double. An integer row rejects it either way; the
        // non-finite case gets the numeric diagnostic instead of a bare type error.
        const double number = candidate.toDouble();
        if (!std::isfinite(number)) {
            return rejected(spec, QStringLiteral("%1 is not a finite number").arg(number));
        }
        return rejected(spec, QStringLiteral("expected an integer, got %1").arg(number));
    }
    case QMetaType::QString: {
        bool parsed = false;
        const qlonglong number = candidate.toString().trimmed().toLongLong(&parsed);
        if (!parsed) {
            return rejected(spec,
                            QStringLiteral("expected an integer, got \"%1\"")
                                .arg(candidate.toString()));
        }
        return validateInt(spec, QVariant(number));
    }
    default:
        return rejected(spec, QStringLiteral("expected an integer"));
    }
}

SettingValidation validateDouble(const SettingSpec& spec, const QVariant& candidate) {
    switch (candidate.typeId()) {
    case QMetaType::Double:
    case QMetaType::Int:
    case QMetaType::LongLong: {
        const double number = candidate.toDouble();
        if (!std::isfinite(number)) {
            return rejected(spec, QStringLiteral("%1 is not a finite number").arg(number));
        }
        if (spec.range && !withinRange(number, *spec.range)) {
            return rejected(spec, QStringLiteral("%1 is outside %2")
                                    .arg(number)
                                    .arg(describeRange(*spec.range)));
        }
        return accepted(QVariant(number));
    }
    case QMetaType::QString: {
        bool parsed = false;
        const double number = candidate.toString().trimmed().toDouble(&parsed);
        if (!parsed) {
            return rejected(spec,
                            QStringLiteral("expected a number, got \"%1\"")
                                .arg(candidate.toString()));
        }
        return validateDouble(spec, QVariant(number));
    }
    default:
        return rejected(spec, QStringLiteral("expected a number"));
    }
}

SettingValidation validateString(const SettingSpec& spec, const QVariant& candidate) {
    if (candidate.typeId() != QMetaType::QString) {
        return rejected(spec, QStringLiteral("expected a string"));
    }
    const QString text = candidate.toString();
    if (isClockKey(spec.key) && !matchesClockFormat(text)) {
        return rejected(spec, QStringLiteral("expected \"HH:MM\", got \"%1\"").arg(text));
    }
    return accepted(QVariant(text));
}

SettingValidation validateEnum(const SettingSpec& spec, const QVariant& candidate) {
    if (candidate.typeId() != QMetaType::QString) {
        return rejected(spec, QStringLiteral("expected one of %1")
                                .arg(spec.allowedValues.join(QLatin1Char('|'))));
    }
    const QString text = candidate.toString();
    if (!spec.allowedValues.isEmpty() && !spec.allowedValues.contains(text)) {
        return rejected(spec, QStringLiteral("\"%1\" is not one of %2")
                                .arg(text, spec.allowedValues.join(QLatin1Char('|'))));
    }
    return accepted(QVariant(text));
}

}  // namespace

const QVector<SettingSpec>& SettingsSchema::specs() {
    static const QVector<SettingSpec> table = buildSpecs();
    return table;
}

const SettingSpec* SettingsSchema::find(const QString& key) {
    const auto row = specIndex().constFind(key);
    if (row == specIndex().constEnd()) return nullptr;
    return &specs().at(row.value());
}

bool SettingsSchema::contains(const QString& key) {
    return specIndex().contains(key);
}

QVariant SettingsSchema::defaultValue(const QString& key) {
    const SettingSpec* spec = find(key);
    return spec == nullptr ? QVariant() : spec->defaultValue;
}

SettingValidation SettingsSchema::validate(const QString& key, const QVariant& candidate) {
    const SettingSpec* spec = find(key);
    if (spec == nullptr) {
        SettingValidation validation;
        validation.ok = false;
        validation.error = QStringLiteral("%1: unknown setting key").arg(key);
        return validation;
    }

    switch (spec->type) {
    case SettingType::Bool:
        return validateBool(*spec, candidate);
    case SettingType::Int:
        return validateInt(*spec, candidate);
    case SettingType::Double:
        return validateDouble(*spec, candidate);
    case SettingType::String:
        return validateString(*spec, candidate);
    case SettingType::Enum:
        return validateEnum(*spec, candidate);
    }
    return rejected(*spec, QStringLiteral("unsupported setting type"));
}

const QVector<ShortcutDefault>& SettingsSchema::shortcutDefaults() {
    // `o` and `/` also have aliases (Return, Cmd+F). Only the primary binding is listed here; the
    // alias is meant to stay a widget-level shortcut so remapping the command does not affect it.
    static const QVector<ShortcutDefault> shortcuts = {
        {QStringLiteral("next_article"), QStringLiteral("j")},
        {QStringLiteral("previous_article"), QStringLiteral("k")},
        {QStringLiteral("page_down_reader"), QStringLiteral("Space")},
        {QStringLiteral("page_up_reader"), QStringLiteral("Shift+Space")},
        {QStringLiteral("mark_read"), QStringLiteral("m")},
        {QStringLiteral("star"), QStringLiteral("s")},
        {QStringLiteral("open_original"), QStringLiteral("o")},
        {QStringLiteral("toggle_extract"), QStringLiteral("e")},
        {QStringLiteral("notes_drawer"), QStringLiteral("n")},
        {QStringLiteral("tag_picker"), QStringLiteral("t")},
        {QStringLiteral("listen_tts"), QStringLiteral("l")},
        {QStringLiteral("focus_search"), QStringLiteral("/")},
        {QStringLiteral("refresh_current"), QStringLiteral("r")},
        {QStringLiteral("refresh_all"), QStringLiteral("Ctrl+R")},
        {QStringLiteral("mark_view_read"), QStringLiteral("Shift+A")},
        {QStringLiteral("undo_read"), QStringLiteral("Ctrl+Z")},
        {QStringLiteral("add_feed"), QStringLiteral("Ctrl+N")},
        {QStringLiteral("import_opml"), QStringLiteral("Ctrl+I")},
        {QStringLiteral("view_all"), QStringLiteral("1")},
        {QStringLiteral("view_unread"), QStringLiteral("2")},
        {QStringLiteral("view_today"), QStringLiteral("3")},
        {QStringLiteral("view_starred"), QStringLiteral("4")},
        {QStringLiteral("view_briefing"), QStringLiteral("5")},
        {QStringLiteral("view_dashboard"), QStringLiteral("6")},
    };
    return shortcuts;
}

QString SettingsSchema::shortcutKey(const QString& commandId) {
    return QStringLiteral("shortcuts.") + commandId;
}

}  // namespace tide::core
