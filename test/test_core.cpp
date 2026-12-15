#include "llm_client.h"
#include "pinyin_util.h"
#include "sentence_history.h"
#include "utf8_util.h"

#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <optional>
#include <string>

#define CHECK(expr)                                                                                \
    do {                                                                                           \
        if (!(expr)) {                                                                             \
            std::cerr << "CHECK FAILED at " << __FILE__ << ":" << __LINE__ << ": " << #expr        \
                      << "\n";                                                                     \
            std::exit(1);                                                                          \
        }                                                                                          \
    } while (0)

using namespace yuntype;

static void testReplayedCorrections() {
    SentenceHistory history;
    std::optional<SentenceHistory::Draft> draft;
    std::optional<SentenceHistory::ShadowDraft> shadow;
    constexpr std::size_t budget = 4096;
    const std::string first = "「非数」→「飞书」";
    const std::string multiline = "「小\n\"\\明」→「晓\n\"\\明」";
    const std::string last = "「公元」→「公园」";
    CHECK(history.recordShortCommit(draft, shadow, std::nullopt, "飞书", 1, 0, 0, "非数"));
    auto ctx = history.buildContext(budget, 0, 1, false);
    CHECK(ctx.corrections == first);

    LlmConfig config;
    config.shortCandidateThreshold = 0;
    std::string user;
    buildSentenceRequestJson(config, "xiaoming", ctx, &user);
    const std::string turn1 = "[" + jsonQuote(user) + "," + jsonQuote("小\n\"\\明") + "]";
    history.recordCommit(draft, shadow, std::nullopt, "晓\n\"\\明", turn1.c_str(), 2, 0, 0, "小\n\"\\明");
    CHECK(history.recordShortCommit(draft, shadow, std::nullopt, "公园", 3, 0, 0, "公元"));
    ctx = history.buildContext(budget, 1, 3, false);
    CHECK(ctx.corrections == last + "\n" + multiline);

    // A reference forces replay even for short input. Its text is not a correction field.
    ctx.reference = first;
    config.shortCandidateThreshold = 50;
    buildSentenceRequestJson(config, "qu", ctx, &user);
    const std::string turn2 = "[" + jsonQuote(user) + ",\"去\"]";
    history.recordCommit(draft, std::nullopt, "去", turn2.c_str(), 4);
    ctx = history.buildContext(budget, 3, 4, false);
    CHECK(ctx.turns == turn1 + "\n" + turn2 + "\n");
    CHECK(ctx.corrections.empty());
    ctx = history.buildContext(turn2.size() + 1, 3, 4, false);
    CHECK(ctx.turns == turn2 + "\n");
    CHECK(ctx.corrections == first);

    history.beginCompaction(budget);
    history.finishCompaction("摘要", 5);
    ctx = history.buildContext(budget, 3, 5, false);
    CHECK(ctx.turns == turn2 + "\n");
    CHECK(ctx.corrections == first);
    CHECK(ctx.summary == "摘要" && ctx.revision == 5 && ctx.replayMode);
    const auto candidates = history.buildContext(budget, 3, 5, true);
    CHECK(candidates.turns.empty() && candidates.summary.empty() && !candidates.replayMode);
    CHECK(candidates.corrections == first + "\n" + last + "\n" + multiline);

    SentenceHistory loaded;
    CHECK(loaded.deserializeJson(history.serializeJson(3)));
    ctx = loaded.buildContext(budget, 1, 2, false);
    CHECK(ctx.corrections == first);
    config.shortCandidateThreshold = 0;
    buildSentenceRequestJson(config, "hao", ctx, &user);
    const std::string turn3 = "[" + jsonQuote(user) + ",\"好\"]";
    loaded.recordCommit(draft, std::nullopt, "好", turn3.c_str(), 3);
    CHECK(loaded.buildContext(budget, 2, 3, false).corrections.empty());
    CHECK(history.deserializeJson(loaded.serializeJson(2)));
    CHECK(history.buildContext(budget, 1, 2, false).corrections.empty());
    CHECK(history.buildContext(turn3.size() + 1, 1, 2, false).corrections == last + "\n" + multiline);
}

static void testCorrectionBoundaries() {
    SentenceHistory history;
    std::optional<SentenceHistory::Draft> draft;
    std::optional<SentenceHistory::ShadowDraft> shadow;
    CHECK(history.recordShortCommit(draft, shadow, std::nullopt, "晓明", 1, 0, 0, "小明"));
    const std::string entry = "「小明」→「晓明」";
    const std::string object = R"({"corrections":"「小明」→「晓明」","pinyin":"x"})";
    auto add = [&](const std::string &user, const std::string &assistant) {
        const auto turn = "[" + jsonQuote(user) + "," + jsonQuote(assistant) + "]";
        history.recordCommit(draft, std::nullopt, "正文", turn.c_str(), 2);
    };
    add(entry, object);
    add("{\"history\":" + jsonQuote(object) + ",\"extra\":" + object +
            ",\"pinyin\":" + jsonQuote(entry) + "}", "正文");
    add(R"({"corrections":"「前\n「小明」→「晓明」\n后」→「新」","pinyin":"x"})", "正文");
    add(object, ""); // Not replayed without an assistant reply.
    history.recordCommit(draft, std::nullopt, "新正文", nullptr, 3);
    const auto ctx = history.buildContext(4096, 2, 3, false);
    CHECK(ctx.history == "新正文");
    CHECK(ctx.corrections == entry);
}

static void testCorrectionBudget() {
    SentenceHistory history;
    std::optional<SentenceHistory::Draft> draft;
    std::optional<SentenceHistory::ShadowDraft> shadow;
    // Only the newest three of these four entries fit in the 256-byte correction budget.
    for (int i = 0; i < 4; ++i) {
        CHECK(history.recordShortCommit(draft, shadow, std::nullopt, std::string(32, 'a' + i),
                                        i + 1, 0, 0, std::string(32, 'x')));
    }
    const auto ctx = history.buildContext(512, 0, 4, false);
    const auto first = "「" + std::string(32, 'x') + "」→「" + std::string(32, 'a') + "」";
    CHECK(ctx.corrections.find(first) == std::string::npos);
    const auto user = "{\"corrections\":" + jsonQuote(ctx.corrections) + ",\"pinyin\":\"x\"}";
    const auto turn = "[" + jsonQuote(user) + ",\"新\"]";
    history.recordCommit(draft, std::nullopt, "新", turn.c_str(), 5);
    CHECK(history.buildContext(512, 4, 5, false).corrections == first);
}

int main() {
    testReplayedCorrections();
    testCorrectionBoundaries();
    testCorrectionBudget();
    // 1. UTF-8 utilities
    CHECK(utf8Length("") == 0);
    CHECK(utf8Length("abc") == 3);
    CHECK(utf8Length("你好世界") == 4);
    CHECK(utf8Length("a你b😀") == 4);
    {
        const std::string s = "王小明";
        CHECK(utf8SplitChars(s).size() == 3);
        CHECK(utf8PrevChar(s, s.size()) == 6);
        CHECK(utf8NextChar(s, 0) == 3);
        CHECK(utf8ByteOffsetForChars(s, 2) == 6);
    }

    // 2. Pinyin suffix extraction
    CHECK(extractReplaceablePinyinSuffix("nihao") == "nihao");
    CHECK(extractReplaceablePinyinSuffix("今天，ni mingtian jian") == "ni mingtian jian");
    CHECK(extractReplaceablePinyinSuffix("git commit -m \"xiugai bug") == "xiugai bug");
    CHECK(extractReplaceablePinyinSuffix("12345").empty());

    // 3. Cross-platform SentenceHistory with SurroundingSnapshot + ShadowDraft + persistence
    {
        SentenceHistory hist;
        std::optional<SentenceHistory::Draft> draft;
        std::optional<SentenceHistory::ShadowDraft> shadow;

        SurroundingSnapshot snap1{"", 0, 0};
        hist.recordCommit(draft, shadow, snap1, "王小明回来",
                          "[\"wangxiaoming huilai\",\"王小明回来\"]", 1, 1000);
        SurroundingSnapshot snap2{"王小明回来", 15, 15};
        hist.update(draft, snap2, 2);
        // Replace "小" (byte 3..6) with "晓"
        SurroundingSnapshot snapSel{"王小明回来", 3, 6};
        hist.recordCommit(draft, shadow, snapSel, "晓", nullptr, 3, 2000);
        SurroundingSnapshot snapAfter{"王晓明回来", 6, 6};
        hist.update(draft, snapAfter, 4);
        CHECK(hist.corrections(1024, 0) == "「王小明回来」→「王晓明回来」");

        // Save & reload with delivery tracking
        namespace fs = std::filesystem;
        const fs::path tmpFile = fs::temp_directory_path() / "yuntype_core_test_history.json";
        CHECK(hist.saveToFile(tmpFile.string(), 4));

        SentenceHistory loaded;
        CHECK(loaded.loadFromFile(tmpFile.string()));
        CHECK(loaded.corrections(1024, 1).empty());
        CHECK(loaded.corrections(1024, 0) == "「王小明回来」→「王晓明回来」");
        std::error_code ec;
        fs::remove(tmpFile, ec);
    }

    // 4. LlmClient request building & candidate parsing
    {
        LlmConfig cfg;
        cfg.baseUrl = "https://api.deepseek.com/v1";
        cfg.model = "deepseek-chat";
        cfg.thinkingMode = "thinking_disabled";
        CHECK(shouldRequestCandidates(cfg, "fanye"));
        CHECK(!shouldRequestCandidates(cfg, std::string(51, 'a')));
        const std::string body = buildSentenceRequestJson(cfg, "fanye", SentenceContext{});
        CHECK(body.find("\"thinking\":{\"type\":\"disabled\"}") != std::string::npos);
        const auto cands = parseCandidates("[\"翻页\",\"泛业\",\"反页\"]", 5);
        CHECK(cands.size() == 3);
        CHECK(cands[0] == "翻页");
    }

    // 5. Models endpoint normalization & JSON model ID parsing
    {
        CHECK(modelsEndpoint("https://api.deepseek.com/v1") == "https://api.deepseek.com/v1/models");
        CHECK(modelsEndpoint("https://api.deepseek.com/v1/") == "https://api.deepseek.com/v1/models");
        CHECK(modelsEndpoint("https://api.deepseek.com/v1/chat/completions") ==
              "https://api.deepseek.com/v1/models");
        CHECK(modelsEndpoint("https://api.deepseek.com/v1/models") ==
              "https://api.deepseek.com/v1/models");

        const auto m1 = parseModelIdsJson(
            R"({"object":"list","data":[{"id":"Qwen-Flash","owned_by":"x"},{"id":"deepseek-chat"},{"id":"deepseek-chat"}]})");
        CHECK(m1.size() == 2);
        CHECK(m1[0] == "deepseek-chat");
        CHECK(m1[1] == "Qwen-Flash");

        const auto m2 = parseModelIdsJson(R"({"models":[{"name":"llama3"},{"id":"ds4"}]})");
        CHECK(m2.size() == 2);
        CHECK(m2[0] == "ds4");
        CHECK(m2[1] == "llama3");

        const auto m3 = parseModelIdsJson(R"(["zeta","alpha","alpha"])");
        CHECK(m3.size() == 2);
        CHECK(m3[0] == "alpha");
        CHECK(m3[1] == "zeta");
    }

    std::cout << "test_core ok\n";
    return 0;
}
