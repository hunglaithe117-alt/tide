// RulesEditor UI tests (T6.3): nested tree round-trip, inline validation, live preview matching
// RuleEngine::evaluate, position reorder, JSON export/import round-trip, and Hidden Articles
// recovery.
#include <catch2/catch_test_macros.hpp>

#include <QCoreApplication>
#include <QDateTime>
#include <QComboBox>
#include <QElapsedTimer>
#include <QListWidget>
#include <QSignalSpy>

#include <functional>

#include "core/rule_compiler.h"
#include "core/rule_engine.h"
#include "services/article_actions.h"
#include "storage/repositories/article_repository.h"
#include "storage/repositories/folder_repository.h"
#include "storage/repositories/rule_repository.h"
#include "support/storage_fixture.h"
#include "ui/app_context.h"
#include "ui/rules/hidden_articles_drawer.h"
#include "ui/rules/rule_draft.h"
#include "ui/rules/rules_editor.h"

using namespace tide;
using test::StorageFixture;

namespace {

bool waitUntil(const std::function<bool()>& condition, int timeoutMs = 4000) {
    QElapsedTimer timer;
    timer.start();
    while (!condition()) {
        if (timer.elapsed() > timeoutMs) return false;
        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
    }
    return true;
}

qint64 addFolder(StorageFixture& fixture, const QString& name) {
    return fixture.run([&](storage::StorageContext& context) {
        Folder folder;
        folder.name = name;
        qint64 id = 0;
        StorageFixture::check(storage::FolderRepository(context.db).insert(folder, &id));
        return id;
    });
}

qint64 addArticle(StorageFixture& fixture, qint64 feedId, const QString& title,
                  const QString& content, qint64 publishedAt, int wordCount = 150) {
    return fixture.run([&](storage::StorageContext& context) {
        storage::IngestArticle article;
        article.guid = title + QString::number(publishedAt);
        article.url = QStringLiteral("https://example.com/posts/%1").arg(publishedAt);
        article.title = title;
        article.contentText = content;
        article.wordCount = wordCount;
        article.hash = article.guid;
        article.publishedAt = publishedAt;
        storage::UpsertOutcome outcome;
        StorageFixture::check(storage::ArticleRepository(context.db)
                                  .upsert(feedId, article, publishedAt, 0, &outcome));
        return outcome.id;
    });
}

ui::AppContext makeContext(StorageFixture& fixture, services::ArticleActions* actions = nullptr) {
    ui::AppContext context;
    context.engine = &fixture.engine();
    context.settings = &fixture.settings();
    context.articleActions = actions;
    return context;
}

}  // namespace

TEST_CASE("RulesEditor round-trips a nested All/Any/None rule tree through storage",
          "[rules_editor]") {
    StorageFixture fixture;
    const qint64 folderId = addFolder(fixture, QStringLiteral("Engineering"));

    ui::RuleDraft expected;
    expected.name = QStringLiteral("Deep Nested Rule");
    expected.enabled = true;
    expected.scope = core::RuleScope::Folder;
    expected.scopeId = folderId;
    expected.stop = true;
    expected.match = ui::DraftNode::group(
        ui::DraftNode::Kind::All,
        {
            ui::DraftNode::group(
                ui::DraftNode::Kind::Any,
                {
                    ui::DraftNode::condition(QStringLiteral("title"), QStringLiteral("contains"),
                                             QStringLiteral("Rust")),
                    ui::DraftNode::condition(QStringLiteral("word_count"), QStringLiteral("gt"),
                                             QStringLiteral("500")),
                }),
            ui::DraftNode::group(
                ui::DraftNode::Kind::None,
                {
                    ui::DraftNode::condition(QStringLiteral("title"), QStringLiteral("contains"),
                                             QStringLiteral("Sponsored")),
                }),
        });
    expected.actions = {
        ui::DraftAction{QStringLiteral("star"), {}},
        ui::DraftAction{QStringLiteral("tag"), QStringLiteral("MustRead")},
    };

    {
        ui::RulesEditor editor(makeContext(fixture));
        QSignalSpy loaded(&editor, &ui::RulesEditor::loaded);
        REQUIRE(waitUntil([&] { return loaded.count() >= 1; }));

        editor.setCurrentDraft(expected);
        QSignalSpy saved(&editor, &ui::RulesEditor::ruleSaved);
        editor.saveCurrentRule();
        REQUIRE(waitUntil([&] { return saved.count() >= 1; }));
    }

    // Reopen a brand new editor instance and confirm identical tree & actions.
    ui::RulesEditor reopened(makeContext(fixture));
    QSignalSpy loaded(&reopened, &ui::RulesEditor::loaded);
    REQUIRE(waitUntil([&] { return loaded.count() >= 1; }));
    REQUIRE(reopened.ruleCount() == 1);

    const ui::RuleDraft actual = reopened.currentDraft();
    CHECK(actual.name == expected.name);
    CHECK(actual.scope == core::RuleScope::Folder);
    CHECK(actual.scopeId == folderId);
    CHECK(actual.stop == true);
    CHECK(actual.match == expected.match);
    CHECK(actual.actions == expected.actions);
}

TEST_CASE("RulesEditor blocks invalid 600-char regex with inline error and never saves",
          "[rules_editor]") {
    StorageFixture fixture;
    ui::RulesEditor editor(makeContext(fixture));
    QSignalSpy loaded(&editor, &ui::RulesEditor::loaded);
    REQUIRE(waitUntil([&] { return loaded.count() >= 1; }));

    ui::RuleDraft bad;
    bad.name = QStringLiteral("Oversized Regex");
    bad.match = ui::DraftNode::group(
        ui::DraftNode::Kind::All,
        {ui::DraftNode::condition(QStringLiteral("title"), QStringLiteral("matches"),
                                  QString(600, QLatin1Char('a')))});
    bad.actions = {ui::DraftAction{QStringLiteral("mark_read"), {}}};
    editor.setCurrentDraft(bad);

    QSignalSpy failed(&editor, &ui::RulesEditor::validationFailed);
    QSignalSpy saved(&editor, &ui::RulesEditor::ruleSaved);
    editor.saveCurrentRule();

    REQUIRE(failed.count() == 1);
    CHECK(saved.isEmpty());
    CHECK_FALSE(editor.lastValidationError().isEmpty());
    CHECK(editor.lastValidationError().contains(QStringLiteral("match")));

    // Confirm nothing was persisted to SQLite.
    const int storedCount = fixture.run([](storage::StorageContext& context) {
        QVector<storage::StoredRule> rules;
        StorageFixture::check(storage::RuleRepository(context.db).list(&rules));
        return static_cast<int>(rules.size());
    });
    CHECK(storedCount == 0);
}

TEST_CASE("RulesEditor live preview matches RuleEngine::evaluate on 50 fixture articles",
          "[rules_editor]") {
    StorageFixture fixture;
    Feed feed;
    feed.url = QStringLiteral("https://example.com/feed.xml");
    feed.title = QStringLiteral("Example");
    const qint64 feedId = fixture.addFeed(feed);

    const qint64 base = 1'700'000'000;
    for (int i = 0; i < 50; ++i) {
        const QString title =
            (i < 7) ? QStringLiteral("Release %1: Tide update").arg(i)
                    : QStringLiteral("Ordinary post %1").arg(i);
        addArticle(fixture, feedId, title, QStringLiteral("body"), base + i);
    }

    ui::RulesEditor editor(makeContext(fixture));
    QSignalSpy loaded(&editor, &ui::RulesEditor::loaded);
    REQUIRE(waitUntil([&] { return loaded.count() >= 1; }));

    ui::RuleDraft draft;
    draft.name = QStringLiteral("Release Star");
    draft.match = ui::DraftNode::group(
        ui::DraftNode::Kind::All,
        {ui::DraftNode::condition(QStringLiteral("title"), QStringLiteral("starts_with"),
                                  QStringLiteral("Release "))});
    draft.actions = {ui::DraftAction{QStringLiteral("star"), {}}};
    editor.setCurrentDraft(draft);

    QSignalSpy previewed(&editor, &ui::RulesEditor::previewUpdated);
    editor.requestPreviewNow();
    REQUIRE(waitUntil([&] { return previewed.count() >= 1; }));

    const services::RulePreview preview = editor.lastPreview();
    CHECK(preview.error.isEmpty());
    CHECK(preview.articles.size() == 50);
    CHECK(preview.matched == 7);
    CHECK(editor.previewSummaryText().contains(QStringLiteral("Matched 7 of 50")));

    // The list names exactly the matching posts, newest first, with what the rule would do.
    const auto* titles = editor.findChild<QListWidget*>(QStringLiteral("rules.preview_list"));
    REQUIRE(titles != nullptr);
    QStringList shown;
    for (int i = 0; i < titles->count(); ++i) shown << titles->item(i)->text();
    QStringList matching;
    for (int i = 6; i >= 0; --i) {
        matching << QStringLiteral("Release %1: Tide update  \u2014  [Star]").arg(i);
    }
    CHECK(shown == matching);

    // Cross-check identical evaluation against core::RuleEngine directly.
    const core::RuleCompileResult compiled = core::RuleCompiler::compile(draft.toDefinition());
    REQUIRE(compiled.ok());
    core::RuleEvaluationContext evalCtx;
    evalCtx.feedId = feedId;
    evalCtx.feedUrlHost = QStringLiteral("example.com");
    int engineMatches = 0;
    for (const services::RulePreviewArticle& article : preview.articles) {
        ParsedItem item;
        item.title = article.title;
        const core::RuleOutcome direct =
            core::RuleEngine::evaluate(item, {QStringLiteral("body"), 150}, evalCtx,
                                       {*compiled.rule});
        CHECK(direct.star == article.outcome.star);
        if (!direct.matchedRuleIds.isEmpty()) ++engineMatches;
    }
    CHECK(engineMatches == preview.matched);
}

TEST_CASE("RulesEditor reorder persists position and changes preview evaluation order",
          "[rules_editor]") {
    StorageFixture fixture;
    Feed feed;
    feed.url = QStringLiteral("https://order.example/rss");
    feed.title = QStringLiteral("Order Feed");
    const qint64 feedId = fixture.addFeed(feed);
    addArticle(fixture, feedId, QStringLiteral("Alpha Beta Story"), QStringLiteral("body"),
               1'700'000'100);

    ui::RulesEditor editor(makeContext(fixture));
    QSignalSpy loaded(&editor, &ui::RulesEditor::loaded);
    REQUIRE(waitUntil([&] { return loaded.count() >= 1; }));

    const auto createRule = [&](const QString& name, const QString& tag) {
        ui::RuleDraft draft;
        draft.name = name;
        draft.match = ui::DraftNode::group(
            ui::DraftNode::Kind::All,
            {ui::DraftNode::condition(QStringLiteral("title"), QStringLiteral("contains"),
                                      QStringLiteral("Alpha"))});
        draft.actions = {ui::DraftAction{QStringLiteral("tag"), tag}};
        editor.setCurrentDraft(draft);
        QSignalSpy saved(&editor, &ui::RulesEditor::ruleSaved);
        const qsizetype prevLoaded = loaded.count();
        editor.saveCurrentRule();
        REQUIRE(waitUntil([&] { return saved.count() >= 1 && loaded.count() > prevLoaded; }));
        return saved.takeFirst().at(0).toLongLong();
    };

    const qint64 firstId = createRule(QStringLiteral("First Rule"), QStringLiteral("One"));
    const qint64 secondId = createRule(QStringLiteral("Second Rule"), QStringLiteral("Two"));
    REQUIRE(editor.ruleOrderIds() == QVector<qint64>{firstId, secondId});

    // Reorder so secondId runs before firstId.
    const qsizetype prevLoaded = loaded.count();
    editor.reorderRules({secondId, firstId});
    REQUIRE(waitUntil([&] { return loaded.count() > prevLoaded; }));
    CHECK(editor.ruleOrderIds() == QVector<qint64>{secondId, firstId});

    // Run full-chain preview with the second-ranked rule selected and assert matchedRuleIds still
    // reflect the persisted position order (secondId before firstId).
    editor.selectRuleAt(1);
    QSignalSpy previewed(&editor, &ui::RulesEditor::previewUpdated);
    editor.setPreviewMode(ui::RulesEditor::PreviewMode::AllRulesInOrder);
    REQUIRE(waitUntil([&] { return previewed.count() >= 1; }));
    REQUIRE(editor.lastPreview().articles.size() == 1);
    CHECK(editor.lastPreview().articles.first().outcome.matchedRuleIds
          == QVector<qint64>{secondId, firstId});

    // Move Up swaps firstId back ahead of secondId and persists the new position.
    const qsizetype beforeMoveUp = loaded.count();
    editor.moveSelectedRuleUp();
    REQUIRE(waitUntil([&] { return loaded.count() > beforeMoveUp; }));
    CHECK(editor.ruleOrderIds() == QVector<qint64>{firstId, secondId});
}

TEST_CASE("RulesEditor JSON export and import round-trips 10 rules byte-identically",
          "[rules_editor]") {
    StorageFixture sourceFixture;
    ui::RulesEditor sourceEditor(makeContext(sourceFixture));
    QSignalSpy srcLoaded(&sourceEditor, &ui::RulesEditor::loaded);
    REQUIRE(waitUntil([&] { return srcLoaded.count() >= 1; }));

    for (int i = 0; i < 10; ++i) {
        ui::RuleDraft draft;
        draft.name = QStringLiteral("Rule %1").arg(i);
        draft.enabled = (i % 2 == 0);
        draft.stop = (i == 9);
        draft.match = ui::DraftNode::group(
            ui::DraftNode::Kind::All,
            {ui::DraftNode::condition(QStringLiteral("title"), QStringLiteral("contains"),
                                      QStringLiteral("topic-%1").arg(i))});
        draft.actions = {ui::DraftAction{QStringLiteral("tag"), QStringLiteral("Tag%1").arg(i)}};
        sourceEditor.setCurrentDraft(draft);
        const qsizetype before = srcLoaded.count();
        sourceEditor.saveCurrentRule();
        REQUIRE(waitUntil([&] { return srcLoaded.count() > before; }));
    }
    REQUIRE(sourceEditor.ruleCount() == 10);
    const QByteArray exported = sourceEditor.exportRulesJson();

    StorageFixture targetFixture;
    ui::RulesEditor targetEditor(makeContext(targetFixture));
    QSignalSpy dstLoaded(&targetEditor, &ui::RulesEditor::loaded);
    REQUIRE(waitUntil([&] { return dstLoaded.count() >= 1; }));

    const qsizetype beforeImport = dstLoaded.count();
    const ui::RuleImport imported = targetEditor.importRulesJson(exported);
    CHECK(imported.error.isEmpty());
    CHECK(imported.problems.isEmpty());
    CHECK(imported.rules.size() == 10);
    REQUIRE(waitUntil([&] { return dstLoaded.count() > beforeImport; }));
    CHECK(targetEditor.ruleCount() == 10);
    CHECK(targetEditor.exportRulesJson() == exported);
}

TEST_CASE("RulesEditor Hidden Articles drawer lists and unhides rule-hidden articles",
          "[rules_editor]") {
    StorageFixture fixture;
    Feed feed;
    feed.url = QStringLiteral("https://hidden.example/feed");
    feed.title = QStringLiteral("Hidden Feed");
    const qint64 feedId = fixture.addFeed(feed);
    const qint64 articleId =
        addArticle(fixture, feedId, QStringLiteral("Secret Ad"), QStringLiteral("promo"),
                   1'700'000'200);
    fixture.run([&](storage::StorageContext& context) {
        StorageFixture::check(storage::ArticleRepository(context.db).setHidden(articleId, true));
        return true;
    });

    services::ArticleActions actions(fixture.engine(), fixture.settings());
    ui::RulesEditor editor(makeContext(fixture, &actions));
    QSignalSpy loaded(&editor, &ui::RulesEditor::loaded);
    REQUIRE(waitUntil([&] { return loaded.count() >= 1; }));

    QSignalSpy hiddenLoaded(editor.hiddenDrawer(), &ui::HiddenArticlesDrawer::loaded);
    editor.setShowHiddenDrawer(true);
    REQUIRE(waitUntil([&] { return hiddenLoaded.count() >= 1; }));
    CHECK(editor.hiddenDrawer()->hiddenCount() == 1);

    QSignalSpy restored(&editor, &ui::RulesEditor::hiddenArticlesRestored);
    editor.hiddenDrawer()->unhideAll();
    REQUIRE(waitUntil([&] { return restored.count() >= 1; }));
    REQUIRE(waitUntil([&] { return editor.hiddenDrawer()->hiddenCount() == 0; }));

    const bool stillHidden = fixture.run([&](storage::StorageContext& context) {
        ArticleDetail detail;
        bool found = false;
        StorageFixture::check(storage::ArticleRepository(context.db).detail(articleId, &detail,
                                                                            &found));
        REQUIRE(found);
        return detail.isHidden;
    });
    CHECK_FALSE(stillHidden);
}

TEST_CASE("A rule with an AI description is made in the editor and saved", "[rules_editor]") {
    StorageFixture fixture;
    ui::RulesEditor editor(makeContext(fixture));
    QSignalSpy loaded(&editor, &ui::RulesEditor::loaded);
    REQUIRE(waitUntil([&] { return loaded.count() >= 1; }));

    ui::RuleDraft draft;
    draft.name = QStringLiteral("Releases");
    draft.match = ui::DraftNode::group(
        ui::DraftNode::Kind::All,
        {ui::DraftNode::condition(QStringLiteral("title"), QStringLiteral("contains"),
                                  QStringLiteral("a new software release"))});
    draft.actions = {ui::DraftAction{QStringLiteral("star"), {}}};
    editor.setCurrentDraft(draft);

    QComboBox* field = nullptr;
    for (QComboBox* combo : editor.findChildren<QComboBox*>()) {
        if (combo->findData(ui::kAiField) >= 0) field = combo;
    }
    REQUIRE(field != nullptr);
    field->setCurrentIndex(field->findData(ui::kAiField));
    CHECK(editor.currentDraft().match.children.at(0).op == ui::kAiField);

    QSignalSpy saved(&editor, &ui::RulesEditor::ruleSaved);
    editor.saveCurrentRule();
    REQUIRE(waitUntil([&] { return saved.count() >= 1; }));

    const QString match = fixture.run([](storage::StorageContext& context) {
        QVector<storage::StoredRule> rules;
        StorageFixture::check(storage::RuleRepository(context.db).list(&rules));
        return rules.isEmpty() ? QString() : rules.first().definition.matchJson;
    });
    CHECK(core::usesAiMatch(match));
    CHECK(match.contains(QStringLiteral("a new software release")));
}
