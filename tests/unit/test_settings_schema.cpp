// SettingsSchema rows, validation and shortcut defaults.
#include <catch2/catch_test_macros.hpp>

#include <QList>
#include <QSet>
#include <QString>
#include <QStringList>
#include <QVariant>

#include <limits>

#include "core/settings_schema.h"

using tide::core::SettingSpec;
using tide::core::SettingType;
using tide::core::SettingValidation;
using tide::core::SettingsSchema;
using tide::core::ShortcutDefault;

namespace {

bool accepts(const QString& key, const QVariant& value) {
    return SettingsSchema::validate(key, value).ok;
}

QString shortcutDefault(const QString& commandId) {
    return SettingsSchema::defaultValue(SettingsSchema::shortcutKey(commandId)).toString();
}

}  // namespace

TEST_CASE("test_settings_schema_defaults_match_the_spec_table", "[settings_schema]") {
    REQUIRE(SettingsSchema::defaultValue(QStringLiteral("polling.default_interval_min"))
            == QVariant(30));
    REQUIRE(SettingsSchema::defaultValue(QStringLiteral("retention.per_feed_default"))
            == QVariant(500));
    REQUIRE(SettingsSchema::defaultValue(QStringLiteral("retention.global_max"))
            == QVariant(200000));
    REQUIRE(SettingsSchema::defaultValue(QStringLiteral("retention.protect_unread_days"))
            == QVariant(30));
    REQUIRE(SettingsSchema::defaultValue(QStringLiteral("reading.font_size_px")) == QVariant(15));
    REQUIRE(SettingsSchema::defaultValue(QStringLiteral("reading.line_height"))
            == QVariant(1.55));
    REQUIRE(SettingsSchema::defaultValue(QStringLiteral("reading.max_width_px"))
            == QVariant(720));
    REQUIRE(SettingsSchema::defaultValue(QStringLiteral("reading.theme"))
            == QVariant(QStringLiteral("system")));
    REQUIRE(SettingsSchema::defaultValue(QStringLiteral("reading.font_family"))
            == QVariant(QStringLiteral("-apple-system")));
    REQUIRE(SettingsSchema::defaultValue(QStringLiteral("reading.collapse_duplicates"))
            == QVariant(true));
    REQUIRE(SettingsSchema::defaultValue(QStringLiteral("reading.mark_duplicates_read"))
            == QVariant(false));
    REQUIRE(SettingsSchema::defaultValue(QStringLiteral("cache.image_max_mb")) == QVariant(200));
    REQUIRE(SettingsSchema::defaultValue(QStringLiteral("notifications.quiet_start"))
            == QVariant(QStringLiteral("22:00")));
    REQUIRE(SettingsSchema::defaultValue(QStringLiteral("notifications.quiet_end"))
            == QVariant(QStringLiteral("08:00")));
    REQUIRE(SettingsSchema::defaultValue(QStringLiteral("network.allow_local_feeds"))
            == QVariant(false));
    REQUIRE(SettingsSchema::defaultValue(QStringLiteral("ai.enabled")) == QVariant(false));
}

TEST_CASE("test_settings_schema_declares_a_type_per_row", "[settings_schema]") {
    const SettingSpec* lineHeight = SettingsSchema::find(QStringLiteral("reading.line_height"));
    REQUIRE(lineHeight != nullptr);
    REQUIRE(lineHeight->type == SettingType::Double);

    const SettingSpec* fontSize = SettingsSchema::find(QStringLiteral("reading.font_size_px"));
    REQUIRE(fontSize != nullptr);
    REQUIRE(fontSize->type == SettingType::Int);

    const SettingSpec* theme = SettingsSchema::find(QStringLiteral("reading.theme"));
    REQUIRE(theme != nullptr);
    REQUIRE(theme->type == SettingType::Enum);
    REQUIRE(theme->allowedValues.contains(QStringLiteral("sepia")));
}

TEST_CASE("test_settings_schema_int_range_bounds_the_value", "[settings_schema]") {
    REQUIRE(accepts(QStringLiteral("reading.font_size_px"), 12));
    REQUIRE(accepts(QStringLiteral("reading.font_size_px"), 28));
    REQUIRE_FALSE(accepts(QStringLiteral("reading.font_size_px"), 29));
    REQUIRE_FALSE(accepts(QStringLiteral("reading.font_size_px"), 11));

    REQUIRE(accepts(QStringLiteral("polling.default_interval_min"), 1));
    REQUIRE(accepts(QStringLiteral("polling.default_interval_min"), 1440));
    REQUIRE_FALSE(accepts(QStringLiteral("polling.default_interval_min"), 0));
    REQUIRE_FALSE(accepts(QStringLiteral("polling.default_interval_min"), 1441));

    // 0 means unlimited; negative values are invalid.
    REQUIRE(accepts(QStringLiteral("retention.per_feed_default"), 0));
    REQUIRE_FALSE(accepts(QStringLiteral("retention.per_feed_default"), -1));
}

TEST_CASE("test_settings_schema_double_range_bounds_the_value", "[settings_schema]") {
    REQUIRE(accepts(QStringLiteral("reading.line_height"), 1.2));
    REQUIRE(accepts(QStringLiteral("reading.line_height"), 1.55));
    REQUIRE(accepts(QStringLiteral("reading.line_height"), 2.0));
    REQUIRE_FALSE(accepts(QStringLiteral("reading.line_height"), 2.5));

    // A range failure names the row and keeps the default as the value to persist.
    const SettingValidation rejected =
        SettingsSchema::validate(QStringLiteral("reading.line_height"), 2.5);
    REQUIRE(rejected.error.contains(QStringLiteral("reading.line_height")));
    REQUIRE(rejected.value == SettingsSchema::defaultValue(QStringLiteral("reading.line_height")));
}

TEST_CASE("test_settings_schema_negative_values_are_rejected_where_zero_is_the_floor",
          "[settings_schema]") {
    // These rows have no specified range, but negative values are meaningless (a negative
    // protect_unread_days silently disables unread protection). There is no upper bound.
    const QStringList keys = {
        QStringLiteral("retention.protect_unread_days"),
        QStringLiteral("reading.duplicate_window_hours"),
        QStringLiteral("cache.image_max_mb"),
    };
    for (const QString& key : keys) {
        INFO(key.toStdString());
        REQUIRE(accepts(key, 0));
        REQUIRE(accepts(key, 100000));
        REQUIRE_FALSE(accepts(key, -1));
    }
}

TEST_CASE("test_settings_schema_rejects_non_finite_numbers", "[settings_schema]") {
    // NaN compares false against both bounds, so without an explicit check it would pass the
    // "1.2..2.0" range on reading.line_height.
    const QVariant lineHeightDefault =
        SettingsSchema::defaultValue(QStringLiteral("reading.line_height"));
    const QList<QVariant> candidates = {
        QVariant(std::numeric_limits<double>::quiet_NaN()),
        QVariant(std::numeric_limits<double>::infinity()),
        QVariant(-std::numeric_limits<double>::infinity()),
        QVariant(QStringLiteral("nan")),
    };
    for (const QVariant& candidate : candidates) {
        const SettingValidation validation =
            SettingsSchema::validate(QStringLiteral("reading.line_height"), candidate);
        REQUIRE_FALSE(validation.ok);
        REQUIRE(validation.value == lineHeightDefault);
        REQUIRE(validation.error.contains(QStringLiteral("reading.line_height")));
    }

    REQUIRE_FALSE(accepts(QStringLiteral("reading.font_size_px"),
                          QVariant(std::numeric_limits<double>::quiet_NaN())));
    REQUIRE_FALSE(accepts(QStringLiteral("reading.font_size_px"), QStringLiteral("nan")));
}

TEST_CASE("test_settings_schema_rejects_values_of_the_wrong_type", "[settings_schema]") {
    REQUIRE_FALSE(accepts(QStringLiteral("reading.font_size_px"), true));
    REQUIRE_FALSE(accepts(QStringLiteral("reading.load_remote_images"), 2));
    REQUIRE_FALSE(accepts(QStringLiteral("reading.font_family"), QVariant(15)));
    REQUIRE_FALSE(accepts(QStringLiteral("reading.theme"), 15));
}

TEST_CASE("test_settings_schema_accepts_json_encoded_text_values", "[settings_schema]") {
    // Settings are stored as JSON, so a reloaded value arrives as text.
    const SettingValidation fontSize =
        SettingsSchema::validate(QStringLiteral("reading.font_size_px"), QStringLiteral("16"));
    REQUIRE(fontSize.ok);
    REQUIRE(fontSize.value == QVariant(16));

    const SettingValidation enabled = SettingsSchema::validate(
        QStringLiteral("reading.load_remote_images"), QStringLiteral("false"));
    REQUIRE(enabled.ok);
    REQUIRE(enabled.value == QVariant(false));

    const SettingValidation lineHeight =
        SettingsSchema::validate(QStringLiteral("reading.line_height"), QStringLiteral("1.7"));
    REQUIRE(lineHeight.ok);
    REQUIRE(lineHeight.value == QVariant(1.7));

    REQUIRE_FALSE(
        accepts(QStringLiteral("reading.font_size_px"), QStringLiteral("big")));
}

TEST_CASE("test_settings_schema_rejects_an_unknown_enum_value", "[settings_schema]") {
    REQUIRE_FALSE(accepts(QStringLiteral("reading.theme"), QStringLiteral("neon")));
    REQUIRE(accepts(QStringLiteral("reading.theme"), QStringLiteral("dark")));
    REQUIRE_FALSE(accepts(QStringLiteral("sync.backend"), QStringLiteral("dropbox")));
    REQUIRE_FALSE(accepts(QStringLiteral("logging.level"), QStringLiteral("loud")));
}

TEST_CASE("test_settings_schema_checks_quiet_hours_format", "[settings_schema]") {
    REQUIRE(accepts(QStringLiteral("notifications.quiet_start"), QStringLiteral("07:30")));
    REQUIRE(accepts(QStringLiteral("notifications.quiet_end"), QStringLiteral("00:00")));
    REQUIRE_FALSE(accepts(QStringLiteral("notifications.quiet_start"), QStringLiteral("25:00")));
    REQUIRE_FALSE(accepts(QStringLiteral("notifications.quiet_end"), QStringLiteral("8:00")));
}

TEST_CASE("test_settings_schema_rejects_an_unknown_key", "[settings_schema]") {
    REQUIRE_FALSE(SettingsSchema::contains(QStringLiteral("reading.font_size")));
    REQUIRE(SettingsSchema::find(QStringLiteral("reading.font_size")) == nullptr);
    REQUIRE_FALSE(SettingsSchema::defaultValue(QStringLiteral("reading.font_size")).isValid());
    REQUIRE_FALSE(accepts(QStringLiteral("reading.font_size"), 15));
}

TEST_CASE("test_settings_schema_table_is_unique_and_complete", "[settings_schema]") {
    // 38 settings plus one row per command shortcut. A duplicate key would silently shadow a
    // setting.
    REQUIRE(SettingsSchema::specs().size() == 62);
    REQUIRE(SettingsSchema::contains(QStringLiteral("integrations.targets")));
    REQUIRE(SettingsSchema::contains(QStringLiteral("integrations.digest_state")));
    REQUIRE(SettingsSchema::contains(QStringLiteral("tts.rate")));
    REQUIRE(SettingsSchema::contains(QStringLiteral("mcp.enabled")));
    REQUIRE(SettingsSchema::contains(QStringLiteral("sync.interval_min")));
    QSet<QString> keys;
    for (const SettingSpec& spec : SettingsSchema::specs()) {
        keys.insert(spec.key);
    }
    REQUIRE(keys.size() == SettingsSchema::specs().size());
}

TEST_CASE("test_settings_schema_shortcut_defaults_match_the_command_table", "[settings_schema]") {
    REQUIRE(shortcutDefault(QStringLiteral("mark_read")) == QStringLiteral("m"));
    REQUIRE(shortcutDefault(QStringLiteral("star")) == QStringLiteral("s"));
    REQUIRE(shortcutDefault(QStringLiteral("focus_search")) == QStringLiteral("/"));
    REQUIRE(shortcutDefault(QStringLiteral("undo_read")) == QStringLiteral("Ctrl+Z"));
    REQUIRE(shortcutDefault(QStringLiteral("refresh_all")) == QStringLiteral("Ctrl+R"));
    REQUIRE(shortcutDefault(QStringLiteral("view_dashboard")) == QStringLiteral("6"));
    // "open_original" also responds to Return; the compiled-in default is the primary key.
    REQUIRE(shortcutDefault(QStringLiteral("open_original")) == QStringLiteral("o"));

    // "" means unbound and is a legal binding.
    REQUIRE(SettingsSchema::shortcutDefaults().size() == 24);
    for (const ShortcutDefault& shortcut : SettingsSchema::shortcutDefaults()) {
        const QString key = SettingsSchema::shortcutKey(shortcut.commandId);
        REQUIRE(SettingsSchema::contains(key));
        REQUIRE(accepts(key, QStringLiteral("")));
        REQUIRE(accepts(key, QStringLiteral("Ctrl+Shift+K")));
    }
}
