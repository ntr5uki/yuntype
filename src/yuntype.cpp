#include "yuntype.h"
#include "../core/pinyin_util.h"
#include "../core/utf8_util.h"

#include <clipboard_public.h>

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <filesystem>
#include <utility>

#include <fcitx-utils/log.h>
#include <fcitx-utils/standardpath.h>
#include <fcitx-utils/utf8.h>
#include <fcitx/candidatelist.h>
#include <fcitx/inputmethodengine.h>
#include <fcitx/inputmethodentry.h>
#include <fcitx/inputmethodmanager.h>
#include <fcitx/inputpanel.h>

namespace fcitx5_yuntype {

using yuntype::hasAsciiAlpha;
using yuntype::isAllAsciiGraphicOrSpace;

namespace {

constexpr uint64_t kPollIntervalUsec = 40000;      // 40 ms
constexpr uint64_t kCompactionIntervalUsec = 100000; // 100 ms
constexpr uint64_t kOwnKeysResetUsec = 300000;     // 300 ms
constexpr std::size_t kMaxAsciiTrackBytes = 512;

constexpr std::size_t kMaxReferenceChars = 2000;

void clearStatusHint(fcitx::InputContext *ic, YunTypeState *state) {
    if (state->statusHint_.empty()) {
        return;
    }
    auto &panel = ic->inputPanel();
    if (panel.auxDown().toString() == state->statusHint_) {
        panel.setAuxDown(fcitx::Text());
        ic->updateUserInterface(fcitx::UserInterfaceComponent::InputPanel);
    }
    state->statusHint_.clear();
}

void insertAppAscii(YunTypeState *state, std::string_view text) {
    if (text.empty()) {
        return;
    }
    if (state->appAsciiCursor_ > state->appAscii_.size()) {
        state->appAsciiCursor_ = state->appAscii_.size();
    }
    state->appAscii_.insert(state->appAsciiCursor_, text);
    state->appAsciiCursor_ += text.size();
    if (state->appAscii_.size() > kMaxAsciiTrackBytes) {
        const std::size_t drop = state->appAscii_.size() - kMaxAsciiTrackBytes;
        state->appAscii_.erase(0, drop);
        state->appAsciiCursor_ = state->appAsciiCursor_ > drop ? state->appAsciiCursor_ - drop : 0;
    }
}

uint64_t persistIdleDelayUsec(int configSeconds) {
    if (const char *env = std::getenv("FCITX5_YUNTYPE_PERSIST_IDLE_MS"); env && *env) {
        char *end = nullptr;
        unsigned long long ms = std::strtoull(env, &end, 10);
        if (end && *end == '\0' && ms >= 10) {
            return static_cast<uint64_t>(ms) * 1000ULL;
        }
    }
    const int clamped = std::clamp(configSeconds, 1, 3600);
    return static_cast<uint64_t>(clamped) * 1000000ULL;
}

uint64_t persistMaxDelayUsec(int configSeconds) {
    if (const char *env = std::getenv("FCITX5_YUNTYPE_PERSIST_MAX_MS"); env && *env) {
        char *end = nullptr;
        unsigned long long ms = std::strtoull(env, &end, 10);
        if (end && *end == '\0' && ms >= 10) {
            return static_cast<uint64_t>(ms) * 1000ULL;
        }
    }
    const int clamped = std::clamp(configSeconds, 1, 86400);
    return static_cast<uint64_t>(clamped) * 1000000ULL;
}

uint64_t shadowTimeoutUsec() {
    if (const char *env = std::getenv("FCITX5_YUNTYPE_SHADOW_TIMEOUT_MS"); env && *env) {
        char *end = nullptr;
        unsigned long long ms = std::strtoull(env, &end, 10);
        if (end && *end == '\0' && ms >= 10) {
            return static_cast<uint64_t>(ms) * 1000ULL;
        }
    }
    return SentenceHistory::kDefaultShadowTimeoutUsec;
}

std::string defaultHistoryFilePath() {
    if (const char *env = std::getenv("FCITX5_YUNTYPE_HISTORY_FILE"); env && *env) {
        return env;
    }
    if (const char *xdg = std::getenv("XDG_DATA_HOME"); xdg && *xdg) {
        return std::string(xdg) + "/fcitx5-yuntype/history.json";
    }
    if (const char *home = std::getenv("HOME"); home && *home) {
        return std::string(home) + "/.local/share/fcitx5-yuntype/history.json";
    }
    return {};
}

bool hasCommandModifier(fcitx::KeyStates states) {
    return states.testAny(fcitx::KeyStates{
        fcitx::KeyState::Ctrl, fcitx::KeyState::Alt, fcitx::KeyState::Super});
}

bool hasLocalPreedit(fcitx::InputContext *ic) {
    const auto &panel = ic->inputPanel();
    const auto candidates = panel.candidateList();
    return !panel.clientPreedit().empty() || !panel.preedit().empty() ||
           (candidates && !candidates->empty());
}

std::string defaultKeyFilePath() {
    if (const char *env = std::getenv("FCITX5_YUNTYPE_KEY_FILE"); env && *env) {
        return env;
    }
    if (const char *xdg = std::getenv("XDG_CONFIG_HOME"); xdg && *xdg) {
        return std::string(xdg) + "/fcitx5-yuntype/api.key";
    }
    if (const char *home = std::getenv("HOME"); home && *home) {
        return std::string(home) + "/.config/fcitx5-yuntype/api.key";
    }
    return {};
}

std::optional<std::string> selectedSurroundingAscii(fcitx::InputContext *ic) {
    if (!ic || !ic->capabilityFlags().test(fcitx::CapabilityFlag::SurroundingText)) {
        return std::nullopt;
    }
    const auto &s = ic->surroundingText();
    if (!s.isValid() || s.cursor() == s.anchor()) {
        return std::nullopt;
    }
    const auto &text = s.text();
    const unsigned startChar = std::min(s.cursor(), s.anchor());
    const unsigned endChar = std::max(s.cursor(), s.anchor());
    const auto totalChars = fcitx::utf8::length(text);
    if (endChar > totalChars) {
        return std::nullopt;
    }
    const std::size_t startByte =
        startChar == 0 ? 0 : fcitx::utf8::ncharByteLength(text.begin(), startChar);
    const std::size_t endByte =
        endChar == 0 ? 0 : fcitx::utf8::ncharByteLength(text.begin(), endChar);
    if (endByte <= startByte || endByte > text.size()) {
        return std::nullopt;
    }
    std::string sel = text.substr(startByte, endByte - startByte);
    if (!hasAsciiAlpha(sel)) {
        return std::nullopt;
    }
    return sel;
}

std::optional<yuntype::ReplaceablePinyinRange>
surroundingAroundCursor(fcitx::InputContext *ic, const yuntype::RoutingMarkers &markers) {
    if (!ic || !ic->capabilityFlags().test(fcitx::CapabilityFlag::SurroundingText)) {
        return std::nullopt;
    }
    const auto &s = ic->surroundingText();
    if (!s.isValid() || s.cursor() != s.anchor()) {
        return std::nullopt;
    }
    const auto &text = s.text();
    const auto totalChars = fcitx::utf8::length(text);
    if (s.cursor() > totalChars) {
        return std::nullopt;
    }
    const std::size_t cursorByte =
        s.cursor() == 0 ? 0 : fcitx::utf8::ncharByteLength(text.begin(), s.cursor());
    if (cursorByte > text.size()) {
        return std::nullopt;
    }
    std::string_view before(text.data(), cursorByte);
    if (before.size() > kMaxAsciiTrackBytes) {
        before = before.substr(before.size() - kMaxAsciiTrackBytes);
        while (!before.empty() &&
               (static_cast<unsigned char>(before.front()) & 0xC0) == 0x80) {
            before.remove_prefix(1);
        }
    }
    std::string_view after(text.data() + cursorByte, text.size() - cursorByte);
    if (after.size() > kMaxAsciiTrackBytes) {
        after = after.substr(0, kMaxAsciiTrackBytes);
        while (!after.empty() && (static_cast<unsigned char>(after.back()) & 0xC0) == 0x80) {
            after.remove_suffix(1);
        }
        if (!after.empty() && (static_cast<unsigned char>(after.back()) & 0x80) != 0) {
            after.remove_suffix(1);
        }
    }
    auto range = yuntype::extractReplaceablePinyinAroundCursor(before, after, markers);
    if (range.empty()) {
        return std::nullopt;
    }
    return range;
}

bool surroundingEndsWithNonAscii(fcitx::InputContext *ic) {
    if (!ic || !ic->capabilityFlags().test(fcitx::CapabilityFlag::SurroundingText)) {
        return false;
    }
    const auto &s = ic->surroundingText();
    if (!s.isValid() || s.cursor() != s.anchor() || s.cursor() == 0) {
        return false;
    }
    const auto &text = s.text();
    const auto totalChars = fcitx::utf8::length(text);
    if (s.cursor() > totalChars) {
        return false;
    }
    const std::size_t cursorByte =
        fcitx::utf8::ncharByteLength(text.begin(), s.cursor());
    if (cursorByte == 0 || cursorByte > text.size()) {
        return false;
    }
    return static_cast<unsigned char>(text[cursorByte - 1]) >= 0x80;
}

class YunTypeCandidateWord : public fcitx::CandidateWord {
public:
    YunTypeCandidateWord(YunTypeAddon *addon, std::size_t index, std::string text)
        : fcitx::CandidateWord(fcitx::Text(std::move(text))),
          addon_(addon),
          index_(index) {}

    void select(fcitx::InputContext *inputContext) const override {
        if (addon_ && inputContext) {
            addon_->commitPendingCandidate(inputContext, index_);
        }
    }

private:
    YunTypeAddon *addon_;
    std::size_t index_;
};

fcitx::KeyList candidateSelectionKeys(int pageSize) {
    static constexpr fcitx::KeySym kSyms[10] = {
        FcitxKey_1, FcitxKey_2, FcitxKey_3, FcitxKey_4, FcitxKey_5,
        FcitxKey_6, FcitxKey_7, FcitxKey_8, FcitxKey_9, FcitxKey_0,
    };
    const int count = std::clamp(pageSize, 1, 10);
    fcitx::KeyList keys;
    keys.reserve(static_cast<std::size_t>(count));
    for (int i = 0; i < count; ++i) {
        keys.emplace_back(kSyms[i]);
    }
    return keys;
}

} // namespace

std::string extractReplaceablePinyinSuffix(std::string_view buffer,
                                           yuntype::RoutingMarkers markers) {
    return yuntype::extractReplaceablePinyinSuffix(buffer, markers);
}

class YunTypeAddon::DbusControl : public fcitx::dbus::ObjectVTable<DbusControl> {
public:
    explicit DbusControl(YunTypeAddon *addon) : addon_(addon) {}

    std::string addSelection() {
        auto [ok, message] = addon_->addSelection(nullptr);
        if (!ok) {
            throw fcitx::dbus::MethodCallError("org.fcitx.Fcitx.YunType.SelectionUnavailable", message);
        }
        return message;
    }
    void clearHistory() { addon_->clearHistory(); }
    void reloadConfig() { addon_->reloadConfig(); }
    std::string version() { return FCITX5_YUNTYPE_VERSION; }
    std::vector<fcitx::dbus::DBusStruct<std::string, std::string>> localInputMethods() {
        auto &manager = addon_->instance_->inputMethodManager();
        std::vector<fcitx::dbus::DBusStruct<std::string, std::string>> result;
        for (const auto &item : manager.currentGroup().inputMethodList()) {
            if (auto *entry = manager.entry(item.name()); entry && !entry->isKeyboard()) {
                result.emplace_back(item.name(), entry->name());
            }
        }
        return result;
    }

private:
    FCITX_OBJECT_VTABLE_METHOD(localInputMethods, "LocalInputMethods", "", "a(ss)");
    FCITX_OBJECT_VTABLE_METHOD(addSelection, "AddSelection", "", "s");
    FCITX_OBJECT_VTABLE_METHOD(clearHistory, "ClearHistory", "", "");
    FCITX_OBJECT_VTABLE_METHOD(reloadConfig, "ReloadConfig", "", "");
    FCITX_OBJECT_VTABLE_METHOD(version, "Version", "", "s");
    YunTypeAddon *addon_;
};

YunTypeAddon::YunTypeAddon(fcitx::Instance *instance)
    : instance_(instance),
      factory_([](fcitx::InputContext &) { return new YunTypeState; }) {
    instance_->inputContextManager().registerProperty("yuntypeState", &factory_);
    reloadConfig();

    try {
        auto bus = std::make_unique<fcitx::dbus::Bus>(fcitx::dbus::BusType::Session);
        if (bus->isOpen()) {
            bus->attachEventLoop(&instance_->eventLoop());
            auto ctrl = std::make_unique<DbusControl>(this);
            if (bus->addObjectVTable("/org/fcitx/YunType", "org.fcitx.Fcitx.YunType1", *ctrl) &&
                bus->requestName("org.fcitx.Fcitx.YunType",
                                 fcitx::Flags<fcitx::dbus::RequestNameFlag>{
                                     fcitx::dbus::RequestNameFlag::ReplaceExisting,
                                     fcitx::dbus::RequestNameFlag::AllowReplacement})) {
                dbusBus_ = std::move(bus);
                dbusControl_ = std::move(ctrl);
            }
        }
    } catch (...) {
    }

    localCommitConnection_ = instance_->connect<fcitx::Instance::CommitFilter>(
        [this](fcitx::InputContext *ic, std::string &text) {
            auto *state = ic->propertyFor(&factory_);
            if (!state->local_ || text.empty()) {
                return;
            }
            state->local_->committed = true;
            // Mouse selections can commit outside a key event. Let the engine finish
            // updating its preedit before deciding whether the word is complete.
            scheduleLocalCheck(ic, state);
        });
    watchers_.push_back(instance_->watchEvent(
        fcitx::EventType::InputContextSwitchInputMethod, fcitx::EventWatcherPhase::Default,
        [this](fcitx::Event &event) {
            auto *ic = static_cast<fcitx::InputContextEvent &>(event).inputContext();
            auto *state = ic->propertyFor(&factory_);
            if (state->local_ && instance_->inputMethod(ic) != state->local_->targetIM) {
                finishLocalInput(ic, state, true);
            }
        }));
    watchers_.push_back(instance_->watchEvent(
        fcitx::EventType::InputContextKeyEvent, fcitx::EventWatcherPhase::PreInputMethod,
        [this](fcitx::Event &event) {
            onPreKeyEvent(static_cast<fcitx::KeyEvent &>(event));
        }));
    watchers_.push_back(instance_->watchEvent(
        fcitx::EventType::InputContextKeyEvent, fcitx::EventWatcherPhase::PostInputMethod,
        [this](fcitx::Event &event) {
            onPostKeyEvent(static_cast<fcitx::KeyEvent &>(event));
        }));
    watchers_.push_back(instance_->watchEvent(
        fcitx::EventType::InputContextCommitString, fcitx::EventWatcherPhase::Default,
        [this](fcitx::Event &event) {
            onCommitString(static_cast<fcitx::CommitStringEvent &>(event));
        }));
    watchers_.push_back(instance_->watchEvent(
        fcitx::EventType::InputContextSurroundingTextUpdated, fcitx::EventWatcherPhase::Default,
        [this](fcitx::Event &event) {
            onSurroundingUpdated(static_cast<fcitx::SurroundingTextUpdatedEvent &>(event));
        }));
    watchers_.push_back(instance_->watchEvent(
        fcitx::EventType::InputContextFocusOut, fcitx::EventWatcherPhase::PreInputMethod,
        [this](fcitx::Event &event) {
            auto *ic = static_cast<fcitx::FocusOutEvent &>(event).inputContext();
            auto *state = ic->propertyFor(&factory_);
            // Such frontends commit their copy of client preedit on focus loss.
            if (state->local_ && ic->capabilityFlags().test(fcitx::CapabilityFlag::ClientUnfocusCommit) &&
                !ic->inputPanel().clientPreedit().toStringForCommit().empty()) {
                state->local_->committed = true;
            }
        }));
    watchers_.push_back(instance_->watchEvent(
        fcitx::EventType::InputContextFocusOut, fcitx::EventWatcherPhase::Default,
        [this](fcitx::Event &event) {
            onFocusOut(static_cast<fcitx::FocusOutEvent &>(event));
        }));
    watchers_.push_back(instance_->watchEvent(
        fcitx::EventType::InputContextReset, fcitx::EventWatcherPhase::Default,
        [this](fcitx::Event &event) {
            onReset(static_cast<fcitx::ResetEvent &>(event));
        }));
}

YunTypeAddon::~YunTypeAddon() {
    cancelLocalInputs();
    flushHistoryToDisk();
}

void YunTypeAddon::save() {
    flushHistoryToDisk();
}

void YunTypeAddon::reloadConfig() {
    fcitx::readAsIni(config_, "conf/yuntype.conf");
    applyConfig();
}

void YunTypeAddon::setConfig(const fcitx::RawConfig &config) {
    config_.load(config, true);
    fcitx::safeSaveAsIni(config_, "conf/yuntype.conf");
    applyConfig();
}

void YunTypeAddon::applyConfig() {
    if (!*config_.enabled) {
        pendingReferences_.clear();
        cancelLocalInputs();
    }
    LlmConfig llmCfg;
    llmCfg.baseUrl = *config_.baseUrl;
    llmCfg.model = *config_.model;
    llmCfg.keyFile = defaultKeyFilePath();
    llmCfg.prompt = *config_.sentencePrompt;
    llmCfg.thinkingMode = *config_.thinkingMode;
    llmCfg.extraRequestJson = *config_.extraRequestJson;
    llmCfg.shortCandidateThreshold = *config_.shortCandidateThreshold;
    llmCfg.candidatePageSize = *config_.candidatePageSize;
    if (const char *envUrl = std::getenv("FCITX5_YUNTYPE_URL"); envUrl && *envUrl) {
        llmCfg.baseUrl = envUrl;
    }
    if (const char *envModel = std::getenv("FCITX5_YUNTYPE_MODEL"); envModel && *envModel) {
        llmCfg.model = envModel;
    }
    client_.configure(llmCfg);

    const std::string newHistoryPath = defaultHistoryFilePath();
    if (newHistoryPath != historyFilePath_) {
        flushHistoryToDisk();
        historyFilePath_ = newHistoryPath;
        historyLoaded_ = false;
    }

    if (!*config_.historyEnabled) {
        flushHistoryToDisk();
        clearHistory(false);
    } else {
        if (!historyLoaded_) {
            loadHistoryFromDisk();
        }
        if (historyDirty_) {
            schedulePersistTimer();
        }
        scheduleCompaction();
    }
}

void YunTypeAddon::loadHistoryFromDisk() {
    historyLoaded_ = true;
    historyDirty_ = false;
    historyDirtySinceUsec_ = 0;
    if (historyFilePath_.empty()) {
        return;
    }
    if (history_.loadFromFile(historyFilePath_)) {
        notesSentThrough_ = 1;
        historyRevision_ = std::max<std::uint64_t>(historyRevision_, 2);
    }
}

void YunTypeAddon::markHistoryDirty() {
    if (!*config_.historyEnabled || historyFilePath_.empty()) {
        return;
    }
    const uint64_t now = fcitx::now(CLOCK_MONOTONIC);
    if (!historyDirty_) {
        historyDirty_ = true;
        historyDirtySinceUsec_ = now;
    }
    schedulePersistTimer();
}

void YunTypeAddon::schedulePersistTimer() {
    if (!historyDirty_ || !*config_.historyEnabled || historyFilePath_.empty()) {
        return;
    }
    const uint64_t now = fcitx::now(CLOCK_MONOTONIC);
    const uint64_t idleAt = now + persistIdleDelayUsec(*config_.persistIdleSeconds);
    const uint64_t capAt =
        historyDirtySinceUsec_ + persistMaxDelayUsec(*config_.persistMaxSeconds);
    const uint64_t target = std::min(idleAt, capAt);
    if (target <= now) {
        flushHistoryToDisk();
        return;
    }
    if (!persistTimer_) {
        persistTimer_ = instance_->eventLoop().addTimeEvent(
            CLOCK_MONOTONIC, target, 1000,
            [this](fcitx::EventSourceTime *, uint64_t) {
                flushHistoryToDisk();
                return true;
            });
    } else {
        persistTimer_->setTime(target);
        persistTimer_->setEnabled(true);
    }
    persistTimer_->setOneShot();
}

void YunTypeAddon::onHistoryMutated() {
    markHistoryDirty();
    if (history_.compactionStale()) {
        client_.cancelCompaction();
        history_.deferCompaction();
    }
}

void YunTypeAddon::flushHistoryToDisk() {
    if (persistTimer_) {
        persistTimer_->setEnabled(false);
    }
    if (!historyDirty_ || historyFilePath_.empty()) {
        return;
    }
    if (history_.saveToFile(historyFilePath_, notesSentThrough_)) {
        historyDirty_ = false;
        historyDirtySinceUsec_ = 0;
    }
}

void YunTypeAddon::clearHistory(bool removePersistedFile) {
    client_.cancelCompaction();
    if (persistTimer_) {
        persistTimer_->setEnabled(false);
    }
    historyDirty_ = false;
    historyDirtySinceUsec_ = 0;
    history_ = {};
    historyClearedAt_ = ++historyRevision_;
    notesSentThrough_ = 0;
    if (removePersistedFile) {
        pendingReferences_.clear();
        if (!historyFilePath_.empty()) {
            std::error_code ec;
            std::filesystem::remove(historyFilePath_, ec);
        }
    } else {
        historyLoaded_ = false;
    }
    instance_->inputContextManager().foreach([this, removePersistedFile](fcitx::InputContext *ic) {
        auto *state = ic->propertyFor(&factory_);
        state->historyDraft_.reset();
        state->shadowDraft_.reset();
        state->historyRevision_ = 0;
        if (removePersistedFile) {
            for (auto &item : state->queue_) {
                item.reference.clear();
            }
        }
        return true;
    });
}

bool YunTypeAddon::isTranslatable(fcitx::InputContext *ic) const {
    return ic && !ic->capabilityFlags().testAny(fcitx::CapabilityFlags{
                     fcitx::CapabilityFlag::PasswordOrSensitive});
}

bool YunTypeAddon::resetFromOwnKeys(fcitx::InputContext *ic) const {
    return ic && ownKeysIc_.get() == ic && ownKeysAtUsec_ != 0 &&
           fcitx::now(CLOCK_MONOTONIC) - ownKeysAtUsec_ < kOwnKeysResetUsec;
}

void YunTypeAddon::eraseAroundCursor(fcitx::InputContext *ic, std::size_t beforeCount,
                                     std::size_t afterCount, bool useSurroundingDelete) {
    if (!ic || (beforeCount == 0 && afterCount == 0)) {
        return;
    }
    if (useSurroundingDelete) {
        ownKeysIc_ = ic->watch();
        ownKeysAtUsec_ = fcitx::now(CLOCK_MONOTONIC);
        ic->deleteSurroundingText(-static_cast<int>(beforeCount),
                                  static_cast<unsigned int>(beforeCount + afterCount));
        return;
    }
    sendAppKeys(ic, FcitxKey_Delete, afterCount);
    sendAppKeys(ic, FcitxKey_BackSpace, beforeCount);
}

void YunTypeAddon::sendAppKeys(fcitx::InputContext *ic, fcitx::KeySym sym, std::size_t count) {
    if (!ic || count == 0) {
        return;
    }
    ownKeysIc_ = ic->watch();
    ownKeysAtUsec_ = fcitx::now(CLOCK_MONOTONIC);
    const fcitx::Key key(sym);
    for (std::size_t i = 0; i < count; ++i) {
        ic->forwardKey(key, false);
        ic->forwardKey(key, true);
    }
}

std::pair<bool, const char *> YunTypeAddon::addSelection(fcitx::InputContext *ic) {
    auto *focused = ic ? ic : instance_->lastFocusedInputContext();
    if (!*config_.enabled || (focused && !isTranslatable(focused))) {
        return {false, "当前无法加入上下文"};
    }
    std::string selected;
    if (ic && ic->hasFocus() && ic->capabilityFlags().test(fcitx::CapabilityFlag::SurroundingText) &&
        ic->surroundingText().isValid()) {
        selected = ic->surroundingText().selectedText();
    }
    if (selected.empty()) {
        if (auto *clipboard = instance_->addonManager().addon("clipboard")) {
            selected = clipboard->call<fcitx::IClipboard::primary>(focused);
        }
    }
    const auto end = yuntype::utf8ByteOffsetForChars(selected, kMaxReferenceChars);
    const bool truncated = end < selected.size();
    selected.resize(end);
    if (selected.find_first_not_of(" \t\r\n") == std::string::npos) {
        return {false, "未读到划选原文，请重新划选"};
    }
    if (std::find(pendingReferences_.begin(), pendingReferences_.end(), selected) != pendingReferences_.end()) {
        return {true, "这段文字已加入上下文"};
    }
    auto count = yuntype::utf8Length(selected);
    for (const auto &previous : pendingReferences_) {
        count += 1 + yuntype::utf8Length(previous);
    }
    if (count > kMaxReferenceChars) {
        return {false, "待引用文字将超过 2000 字，请先转换或缩短选区"};
    }
    pendingReferences_.push_back(std::move(selected));
    return {true, truncated ? "已加入选区的前 2000 字，下次转换时使用" : "已加入上下文，下次转换时使用"};
}

void YunTypeAddon::onPreKeyEvent(fcitx::KeyEvent &event) {
    if (!*config_.enabled || event.accepted()) {
        return;
    }
    auto *ic = event.inputContext();
    if (!ic) {
        return;
    }
    if (!isTranslatable(ic)) {
        return;
    }
    auto *state = ic->propertyFor(&factory_);
    const fcitx::Key key = event.key();
    const bool pressed = !event.isRelease() && !event.rawKey().states().test(fcitx::KeyState::Repeat);
    if (pressed) {
        clearStatusHint(ic, state);
    }
    const bool trigger = config_.triggerKey->sym() != FcitxKey_None && key.check(*config_.triggerKey);
    static const fcitx::Key readKey("Alt+R");
    if (key.check(readKey) && !trigger) {
        if (pressed) {
            state->statusHint_ = addSelection(ic).second;
            ic->inputPanel().setAuxDown(fcitx::Text(state->statusHint_));
            ic->updateUserInterface(fcitx::UserInterfaceComponent::InputPanel);
        }
        event.filterAndAccept();
        return;
    }
    if (state->local_) {
        checkLocalInput(ic);
    }
    if (trigger && (!state->local_ || !pressed)) {
        if (pressed) {
            handleTriggerKey(ic, state);
        }
        event.filterAndAccept();
        return;
    }
    if (state->local_) {
        if (!event.isRelease() && key.sym() == FcitxKey_Escape) {
            finishLocalInput(ic, state, true);
            event.filterAndAccept();
        } else {
            scheduleLocalCheck(ic, state);
        }
        return;
    }

    if (key.isModifier()) {
        return;
    }

    if (state->hasActiveWork()) {
        if (event.isRelease()) {
            return;
        }
        if (handleActiveKey(ic, state, event)) {
            event.filterAndAccept();
        }
        return;
    }
    // Native engines commonly filter composition keys before PostInputMethod runs.
    // PostInputMethod discards this tentative buffer for keys that reach the app.
    if (!event.isRelease() && !hasCommandModifier(key.states())) {
        const auto sym = key.sym();
        if (!hasLocalPreedit(ic)) {
            state->imePreeditAscii_.clear();
        }
        if (sym >= 0x20 && sym <= 0x7E) {
            state->imePreeditAscii_.push_back(static_cast<char>(sym));
            if (state->imePreeditAscii_.size() > kMaxAsciiTrackBytes) {
                state->imePreeditAscii_.erase(0, 1);
            }
        } else if (sym == FcitxKey_BackSpace && !state->imePreeditAscii_.empty()) {
            state->imePreeditAscii_.pop_back();
        } else if (sym == FcitxKey_Escape) {
            state->imePreeditAscii_.clear();
        }
    }
}

void YunTypeAddon::onPostKeyEvent(fcitx::KeyEvent &event) {
    if (!*config_.enabled || event.isRelease()) {
        return;
    }
    auto *ic = event.inputContext();
    if (!isTranslatable(ic)) {
        return;
    }
    auto *state = ic->propertyFor(&factory_);
    if (state->hasActiveWork() || state->local_) {
        return;
    }

    const fcitx::Key key = event.key();
    const auto sym = key.sym();

    if (event.accepted()) {
        // Key was consumed by the foreground IME (e.g., typing pinyin in WowType or Rime preedit)
        if (*config_.historyEnabled && state->shadowDraft_) {
            history_.touchShadow(state->shadowDraft_, fcitx::now(CLOCK_MONOTONIC),
                                 shadowTimeoutUsec());
        }
        return;
    }

    // Key was NOT accepted by foreground IME -> goes directly into the app / terminal!
    if (key.isModifier()) {
        return;
    }
    state->imePreeditAscii_.clear();
    if (hasCommandModifier(key.states())) {
        // Modifier shortcuts (Ctrl+C, Ctrl+U, Ctrl+W, Alt+B, etc.) change terminal cursor/line
        if (sym != FcitxKey_Shift_L && sym != FcitxKey_Shift_R &&
            sym != FcitxKey_Control_L && sym != FcitxKey_Control_R &&
            sym != FcitxKey_Alt_L && sym != FcitxKey_Alt_R &&
            sym != FcitxKey_Super_L && sym != FcitxKey_Super_R) {
            state->clearAppAscii();
            state->shadowDraft_.reset();
        }
        return;
    }

    const uint64_t now = fcitx::now(CLOCK_MONOTONIC);
    const uint64_t shadowTimeout = shadowTimeoutUsec();
    const bool trackShadow = *config_.historyEnabled && state->shadowDraft_.has_value();

    if (sym >= 0x20 && sym <= 0x7E) {
        const char ch = static_cast<char>(sym);
        insertAppAscii(state, std::string_view(&ch, 1));
        if (trackShadow &&
            history_.shadowInsertAscii(state->shadowDraft_, std::string_view(&ch, 1),
                                       ++historyRevision_, now, shadowTimeout)) {
            onHistoryMutated();
        }
    } else if (sym == FcitxKey_BackSpace) {
        if (state->appAsciiCursor_ > 0 && state->appAsciiCursor_ <= state->appAscii_.size()) {
            state->appAscii_.erase(state->appAsciiCursor_ - 1, 1);
            --state->appAsciiCursor_;
        } else {
            state->clearAppAscii();
        }
        if (trackShadow &&
            history_.shadowBackspace(state->shadowDraft_, ++historyRevision_, now, shadowTimeout)) {
            onHistoryMutated();
        }
    } else if (sym == FcitxKey_Delete || sym == FcitxKey_KP_Delete) {
        if (state->appAsciiCursor_ < state->appAscii_.size()) {
            state->appAscii_.erase(state->appAsciiCursor_, 1);
        } else {
            state->clearAppAscii();
        }
        if (trackShadow &&
            history_.shadowDelete(state->shadowDraft_, ++historyRevision_, now, shadowTimeout)) {
            onHistoryMutated();
        }
    } else if (sym == FcitxKey_Left) {
        if (state->appAsciiCursor_ > 0) {
            --state->appAsciiCursor_;
        } else {
            state->clearAppAscii();
        }
        if (trackShadow) {
            history_.shadowMoveLeft(state->shadowDraft_, now, shadowTimeout);
        }
    } else if (sym == FcitxKey_Right) {
        if (state->appAsciiCursor_ < state->appAscii_.size()) {
            ++state->appAsciiCursor_;
        } else {
            state->clearAppAscii();
        }
        if (trackShadow) {
            history_.shadowMoveRight(state->shadowDraft_, now, shadowTimeout);
        }
    } else if (sym == FcitxKey_Return || sym == FcitxKey_KP_Enter ||
               sym == FcitxKey_Up || sym == FcitxKey_Down ||
               sym == FcitxKey_Home || sym == FcitxKey_End ||
               sym == FcitxKey_Page_Up || sym == FcitxKey_Page_Down ||
               sym == FcitxKey_Tab || sym == FcitxKey_Escape) {
        state->clearAppAscii();
        state->shadowDraft_.reset();
    }
}

void YunTypeAddon::onCommitString(fcitx::CommitStringEvent &event) {
    auto *ic = event.inputContext();
    if (!ic) {
        return;
    }
    auto *state = ic->propertyFor(&factory_);
    state->imePreeditAscii_.clear();
    if (internalCommit_) {
        return;
    }
    const std::string &text = event.text();
    if (isAllAsciiGraphicOrSpace(text)) {
        // User pressed Enter in a Chinese IME to commit raw ASCII pinyin into the app/terminal
        insertAppAscii(state, text);
        if (*config_.historyEnabled && isTranslatable(ic) && state->shadowDraft_) {
            if (history_.shadowInsertAscii(state->shadowDraft_, text, ++historyRevision_,
                                           fcitx::now(CLOCK_MONOTONIC), shadowTimeoutUsec())) {
                onHistoryMutated();
            }
        }
    } else {
        state->clearAppAscii();
        if (*config_.historyEnabled && isTranslatable(ic) && !text.empty()) {
            history_.recordCommit(state->historyDraft_, state->shadowDraft_, *ic, text, nullptr,
                                  ++historyRevision_, fcitx::now(CLOCK_MONOTONIC),
                                  shadowTimeoutUsec());
            onHistoryMutated();
            scheduleCompaction();
        }
    }
}

void YunTypeAddon::onSurroundingUpdated(fcitx::SurroundingTextUpdatedEvent &event) {
    auto *ic = event.inputContext();
    if (!ic || !*config_.historyEnabled || !isTranslatable(ic) || !ic->hasFocus()) {
        return;
    }
    auto *state = ic->propertyFor(&factory_);
    if (ic->capabilityFlags().test(fcitx::CapabilityFlag::SurroundingText) &&
        ic->surroundingText().isValid()) {
        state->shadowDraft_.reset();
    }
    if (history_.update(state->historyDraft_, *ic, ++historyRevision_)) {
        onHistoryMutated();
    }
}

void YunTypeAddon::onFocusOut(fcitx::FocusOutEvent &event) {
    auto *ic = event.inputContext();
    if (!ic) {
        return;
    }
    auto *state = ic->propertyFor(&factory_);
    clearStatusHint(ic, state);
    if (state->local_) {
        finishLocalInput(ic, state, true);
    }
    state->clearAppAscii();
    state->imePreeditAscii_.clear();
    state->shadowDraft_.reset();
    if (state->historyDraft_) {
        state->historyDraft_->awaiting = true;
    }
    if (state->hasActiveWork()) {
        if (!state->queue_.empty() && state->queue_.front().started) {
            client_.cancelSentence(state->queue_.front().query);
        }
        if (state->pendingCandidates_ && state->pendingCandidates_->loadingMore) {
            client_.cancelSentence(state->pendingCandidates_->query);
        }
        state->queue_.clear();
        state->pendingCandidates_.reset();
        state->draft_.clear();
        state->draftCursor_ = 0;
        state->draftActive_ = false;
        updatePreedit(ic, state);
    }
}

void YunTypeAddon::onReset(fcitx::ResetEvent &event) {
    auto *ic = event.inputContext();
    if (!ic) {
        return;
    }
    auto *state = ic->propertyFor(&factory_);
    if (resetFromOwnKeys(ic)) {
        return;
    }
    clearStatusHint(ic, state);
    if (state->local_) {
        finishLocalInput(ic, state, true);
    }
    state->clearAppAscii();
    state->imePreeditAscii_.clear();
    state->shadowDraft_.reset();
    if (state->hasActiveWork()) {
        if (!state->queue_.empty() && state->queue_.front().started) {
            client_.cancelSentence(state->queue_.front().query);
        }
        if (state->pendingCandidates_ && state->pendingCandidates_->loadingMore) {
            client_.cancelSentence(state->pendingCandidates_->query);
        }
        state->queue_.clear();
        state->pendingCandidates_.reset();
        state->draft_.clear();
        state->draftCursor_ = 0;
        state->draftActive_ = false;
        updatePreedit(ic, state);
    }
}

bool YunTypeAddon::startLocalInput(fcitx::InputContext *ic, YunTypeState *state,
                                   const std::string &query, const std::string &rawOriginal,
                                   PinyinSource source, bool forceLocal, bool surroundingDelete,
                                   std::size_t beforeChars, std::size_t afterChars,
                                   const char **fallbackReason, bool *alreadyErased) {
    if (fallbackReason) {
        *fallbackReason = nullptr;
    }
    if (alreadyErased) {
        *alreadyErased = false;
    }
    const auto fail = [&](const char *reason) {
        if (forceLocal && fallbackReason) {
            *fallbackReason = reason;
        }
        return false;
    };
    const auto &configured = *config_.shortInputMethod;
    if (!ic->hasFocus()) {
        return false;
    }
    if (!state->queue_.empty()) {
        return fail("云打任务进行中，已转云打排队");
    }
    if (!forceLocal && (!pendingReferences_.empty() || configured.empty())) {
        return false;
    }
    std::string letters;
    for (char ch : query) {
        if (ch == ' ') {
            continue;
        }
        if (ch < 'a' || ch > 'z') {
            return fail("本地拼音仅支持小写字母，已转云打");
        }
        letters += ch;
        if (!forceLocal && letters.size() > static_cast<size_t>(*config_.localPinyinLength)) {
            return false;
        }
    }
    if (letters.empty()) {
        return fail("未检测到可交给本地拼音的字母，已转云打");
    }
    auto &manager = instance_->inputMethodManager();
    const auto &group = manager.currentGroup();
    const auto &items = group.inputMethodList();
    const std::string previous = instance_->inputMethod(ic);
    const std::string effectiveTarget =
        (configured.empty() && forceLocal) ? std::string("@group") : configured;
    const auto &wanted = effectiveTarget == "@group" ? group.defaultInputMethod() : effectiveTarget;
    const auto candidateEngine = [&](const fcitx::InputMethodGroupItem &item) {
        const auto *entry = manager.entry(item.name());
        return entry && !entry->isKeyboard();
    };
    auto target = std::find_if(items.begin(), items.end(), [&](const auto &item) {
        return item.name() == wanted && candidateEngine(item);
    });
    if (target == items.end() && effectiveTarget == "@group") {
        target = std::find_if(items.begin(), items.end(), candidateEngine);
    }
    if (target == items.end() || previous.empty()) {
        return fail("当前输入法组无可用本地拼音，已转云打");
    }
    const std::string name = target->name();
    auto *engine = instance_->inputMethodEngine(name);
    if (!engine) {
        return fail("当前输入法组无可用本地拼音，已转云打");
    }
    if (source == PinyinSource::Preedit && previous == name && letters == query &&
        rawOriginal == query && hasLocalPreedit(ic)) {
        state->local_ = LocalComposition{rawOriginal, previous, name, source};
        return true;
    }
    if (source == PinyinSource::Preedit) {
        // Discard the old composition before its engine can commit it on deactivation.
        if (auto *old = instance_->inputMethodEngine(ic)) {
            fcitx::InputContextEvent reset(ic, fcitx::EventType::InputContextReset);
            old->reset(*instance_->inputMethodEntry(ic), reset);
        }
        if (alreadyErased) {
            *alreadyErased = true;
        }
    }
    instance_->setCurrentInputMethod(ic, name, true);
    if (instance_->inputMethod(ic) != name) {
        return fail("无法切换至本地拼音，已转云打");
    }
    if (source == PinyinSource::BeforeCursor) {
        eraseAroundCursor(ic, beforeChars, afterChars, surroundingDelete);
        if (alreadyErased) {
            *alreadyErased = true;
        }
    } else if (source == PinyinSource::Draft) {
        updatePreedit(ic, state);
    }
    state->local_ = LocalComposition{rawOriginal, previous, name, source};
    const auto *entry = instance_->inputMethodEntry(ic);
    for (size_t i = 0; i < letters.size(); ++i) {
        // Deliver only the letters to the active engine, never to the application.
        fcitx::Key key(static_cast<fcitx::KeySym>(letters[i]));
        fcitx::KeyEvent press(ic, key);
        engine->keyEvent(*entry, press);
        fcitx::KeyEvent release(ic, key, true);
        engine->keyEvent(*entry, release);
        if (!state->local_) {
            return true;
        }
        if (!press.accepted()) {
            if (forceLocal && i == 0 && !state->local_->committed) {
                // Engine is in direct/ASCII mode and declined the first key: fall back to cloud.
                state->local_.reset();
                state->localCheck_.reset();
                state->imePreeditAscii_.clear();
                if (instance_->inputMethod(ic) == name) {
                    instance_->setCurrentInputMethod(ic, previous, true);
                }
                return fail("本地拼音未处于中文输入状态，已转云打");
            }
            // An engine in direct/ASCII mode may decline composition. Keep the input.
            if (state->local_->committed) {
                ic->commitString(letters.substr(i));
            }
            finishLocalInput(ic, state, true);
            return true;
        }
    }
    checkLocalInput(ic);
    return true;
}

void YunTypeAddon::dispatchInput(fcitx::InputContext *ic, YunTypeState *state, std::string raw,
                                 PinyinSource source, bool useSurroundingDelete,
                                 std::size_t beforeChars, std::size_t afterChars) {
    if (source == PinyinSource::BeforeCursor && beforeChars == 0 && afterChars == 0) {
        beforeChars = fcitx::utf8::length(raw);
    }
    const auto parsed = yuntype::parseRoute(raw, routingMarkers());
    const yuntype::RouteMode mode =
        yuntype::hasAsciiAlpha(parsed.query) ? parsed.mode : yuntype::RouteMode::Auto;
    std::string query = (mode == yuntype::RouteMode::Auto) ? raw : parsed.query;

    bool alreadyErased = false;
    if (mode != yuntype::RouteMode::ForceCloud) {
        const bool forceLocal = (mode == yuntype::RouteMode::ForceLocal);
        const char *fallbackReason = nullptr;
        if (startLocalInput(ic, state, query, raw, source, forceLocal, useSurroundingDelete,
                            beforeChars, afterChars, &fallbackReason, &alreadyErased)) {
            return;
        }
        if (forceLocal && fallbackReason) {
            state->statusHint_ = fallbackReason;
        }
    }

    if (source == PinyinSource::Preedit && !alreadyErased) {
        if (auto *engine = instance_->inputMethodEngine(ic)) {
            if (const auto *entry = instance_->inputMethodEntry(ic)) {
                fcitx::InputContextEvent resetEv(ic, fcitx::EventType::InputContextReset);
                engine->reset(*entry, resetEv);
            }
        }
    } else if (source == PinyinSource::BeforeCursor && !alreadyErased) {
        eraseAroundCursor(ic, beforeChars, afterChars, useSurroundingDelete);
    }

    const bool erasedFromApp =
        (source == PinyinSource::BeforeCursor || source == PinyinSource::Preedit);
    submitSentence(ic, state, std::move(query), std::move(raw), erasedFromApp);
}

void YunTypeAddon::scheduleLocalCheck(fcitx::InputContext *ic, YunTypeState *state) {
    if (!state->localCheck_) {
        state->localCheck_ = instance_->eventLoop().addDeferEvent([this, ic](fcitx::EventSource *event) {
            event->setEnabled(false);
            checkLocalInput(ic);
            return true;
        });
    }
    state->localCheck_->setOneShot();
}

void YunTypeAddon::cancelLocalInputs() {
    instance_->inputContextManager().foreach([this](fcitx::InputContext *ic) {
        finishLocalInput(ic, ic->propertyFor(&factory_), true);
        return true;
    });
}

void YunTypeAddon::checkLocalInput(fcitx::InputContext *ic) {
    auto *state = ic->propertyFor(&factory_);
    if (!state->local_) {
        return;
    }
    // Some engines offer predictions after committing the last composing syllable.
    const auto &panel = ic->inputPanel();
    if (state->local_->committed && panel.preedit().empty() && panel.clientPreedit().empty()) {
        finishLocalInput(ic, state, false);
    } else if (!hasLocalPreedit(ic)) {
        finishLocalInput(ic, state, true);
    }
}

void YunTypeAddon::finishLocalInput(fcitx::InputContext *ic, YunTypeState *state, bool cancel) {
    if (!state->local_) {
        return;
    }
    auto session = std::move(*state->local_);
    state->local_.reset();
    state->localCheck_.reset();
    state->imePreeditAscii_.clear();
    if (instance_->inputMethod(ic) == session.targetIM) {
        if (cancel && ic->hasFocus()) {
            if (auto *engine = instance_->inputMethodEngine(ic)) {
                fcitx::InputContextEvent reset(ic, fcitx::EventType::InputContextReset);
                engine->reset(*instance_->inputMethodEntry(ic), reset);
            }
        }
        instance_->setCurrentInputMethod(ic, session.previousIM, true);
    }
    if (!cancel || session.committed || session.source == PinyinSource::Selection) {
        return;
    }
    if (session.source == PinyinSource::Draft && ic->hasFocus()) {
        state->draft_ = std::move(session.original);
        state->draftCursor_ = state->draft_.size();
        state->draftActive_ = true;
        updatePreedit(ic, state);
    } else {
        ic->commitString(session.original);
    }
}

void YunTypeAddon::handleTriggerKey(fcitx::InputContext *ic, YunTypeState *state) {
    // 0. If candidate list is active: commit the currently highlighted candidate
    if (state->pendingCandidates_ && !state->draftActive_) {
        commitHighlightedCandidate(ic, state);
        return;
    }

    // 1. If already in draft mode: submit the draft or exit empty draft
    if (state->draftActive_) {
        if (state->draft_.empty()) {
            state->draftActive_ = false;
            updatePreedit(ic, state);
        } else {
            std::string raw = std::move(state->draft_);
            state->draft_.clear();
            state->draftCursor_ = 0;
            state->draftActive_ = false;
            dispatchInput(ic, state, std::move(raw), PinyinSource::Draft);
        }
        return;
    }

    if (*config_.replaceTypedPinyin) {
        // 2. If GUI app reports an active SurroundingText selection with ASCII letters
        if (auto selected = selectedSurroundingAscii(ic)) {
            state->clearAppAscii();
            state->imePreeditAscii_.clear();
            dispatchInput(ic, state, std::move(*selected), PinyinSource::Selection);
            return;
        }

        // 3. If user was typing pinyin in foreground Chinese IME's preedit (not yet committed)
        if (hasLocalPreedit(ic) && hasAsciiAlpha(state->imePreeditAscii_)) {
            std::string raw = std::move(state->imePreeditAscii_);
            state->imePreeditAscii_.clear();
            state->clearAppAscii();
            dispatchInput(ic, state, std::move(raw), PinyinSource::Preedit);
            return;
        }

        // 4. Replace ASCII pinyin around cursor (GUI SurroundingText or cursor-tracked app buffer).
        //    Skip if an active selection exists (e.g. non-ASCII selection) so selection never
        //    conflicts.
        const bool hasSurroundingCap =
            ic->capabilityFlags().test(fcitx::CapabilityFlag::SurroundingText);
        const bool surroundingValid = hasSurroundingCap && ic->surroundingText().isValid();
        const bool hasActiveSelection =
            surroundingValid && ic->surroundingText().cursor() != ic->surroundingText().anchor();

        if (!hasActiveSelection) {
            const auto markers = routingMarkers();
            auto surroundingRange = surroundingAroundCursor(ic, markers);
            const std::size_t appCursor = std::min(state->appAsciiCursor_, state->appAscii_.size());
            auto appRange = yuntype::extractReplaceablePinyinAroundCursor(
                std::string_view(state->appAscii_).substr(0, appCursor),
                std::string_view(state->appAscii_).substr(appCursor), markers);
            if (!surroundingRange && surroundingEndsWithNonAscii(ic)) {
                appRange = {};
                state->clearAppAscii();
            }

            yuntype::ReplaceablePinyinRange range;
            bool useSurroundingDelete = false;

            const bool appAheadOfSurrounding =
                surroundingRange && !appRange.empty() &&
                appRange.afterBytes == surroundingRange->afterBytes &&
                appRange.beforeBytes > surroundingRange->beforeBytes &&
                std::string_view(appRange.text)
                    .starts_with(std::string_view(surroundingRange->text)
                                     .substr(0, surroundingRange->beforeBytes)) &&
                std::string_view(appRange.text)
                    .ends_with(std::string_view(surroundingRange->text)
                                   .substr(surroundingRange->beforeBytes));

            if (appAheadOfSurrounding) {
                // Typed buffer is slightly ahead of async SurroundingText updates
                range = std::move(appRange);
                useSurroundingDelete =
                    surroundingValid && std::string_view(ic->frontend()) != "wayland_im";
            } else if (surroundingRange) {
                range = std::move(*surroundingRange);
                useSurroundingDelete = true;
            } else if (!appRange.empty()) {
                range = std::move(appRange);
                const std::size_t totalChars =
                    surroundingValid ? fcitx::utf8::length(ic->surroundingText().text()) : 0;
                const std::size_t cursorChars =
                    surroundingValid ? ic->surroundingText().cursor() : 0;
                useSurroundingDelete = surroundingValid && cursorChars >= range.beforeBytes &&
                                       (totalChars - cursorChars) >= range.afterBytes;
            }

            if (!range.empty()) {
                const std::size_t beforeBytes = range.beforeBytes;
                const std::size_t afterBytes = range.afterBytes;
                if (appCursor >= beforeBytes && state->appAscii_.size() - appCursor >= afterBytes &&
                    std::string_view(state->appAscii_)
                            .substr(appCursor - beforeBytes, range.text.size()) == range.text) {
                    state->appAscii_.erase(appCursor - beforeBytes, range.text.size());
                    state->appAsciiCursor_ = appCursor - beforeBytes;
                } else {
                    state->clearAppAscii();
                }
                if (!useSurroundingDelete && *config_.historyEnabled && isTranslatable(ic) &&
                    state->shadowDraft_) {
                    const uint64_t now = fcitx::now(CLOCK_MONOTONIC);
                    const uint64_t timeout = shadowTimeoutUsec();
                    bool mutated = false;
                    for (std::size_t i = 0; i < afterBytes; ++i) {
                        if (history_.shadowDelete(state->shadowDraft_, ++historyRevision_, now,
                                                  timeout)) {
                            mutated = true;
                        }
                    }
                    if (beforeBytes > 0 && history_.shadowEraseSuffixBeforeCursor(
                                               state->shadowDraft_,
                                               std::string_view(range.text).substr(0, beforeBytes),
                                               ++historyRevision_, now, timeout)) {
                        mutated = true;
                    }
                    if (mutated) {
                        onHistoryMutated();
                    }
                }
                // Extracted around-cursor text is pure ASCII (0x20..0x7E), so bytes == UTF-8 chars.
                dispatchInput(ic, state, std::move(range.text), PinyinSource::BeforeCursor,
                              useSurroundingDelete, beforeBytes, afterBytes);
                return;
            }
        }
    }

    // 5. Otherwise, enter standalone preedit draft mode
    if (*config_.historyEnabled && state->shadowDraft_) {
        history_.touchShadow(state->shadowDraft_, fcitx::now(CLOCK_MONOTONIC), shadowTimeoutUsec());
    }
    state->draftActive_ = true;
    state->draft_.clear();
    state->draftCursor_ = 0;
    updatePreedit(ic, state);
}

bool YunTypeAddon::handleCandidateKey(fcitx::InputContext *ic, YunTypeState *state,
                                      fcitx::KeyEvent &event) {
    if (!state->pendingCandidates_) {
        return false;
    }
    const fcitx::Key key = event.key();
    if (key.isModifier() || hasCommandModifier(key.states())) {
        return false;
    }
    const auto sym = key.sym();
    if (*config_.historyEnabled && state->shadowDraft_) {
        history_.touchShadow(state->shadowDraft_, fcitx::now(CLOCK_MONOTONIC), shadowTimeoutUsec());
    }
    if (event.rawKey().states().test(fcitx::KeyState::Repeat) &&
        (sym == FcitxKey_Return || sym == FcitxKey_KP_Enter || sym == FcitxKey_space)) {
        return true;
    }

    auto &pc = *state->pendingCandidates_;
    auto candList = ic->inputPanel().candidateList();
    auto *common = dynamic_cast<fcitx::CommonCandidateList *>(candList.get());
    const int pageSize = std::clamp(*config_.candidatePageSize, 2, 10);

    auto syncCursor = [&]() {
        if (common) {
            const int g = common->globalCursorIndex();
            if (g >= 0 && g < static_cast<int>(pc.candidates.size())) {
                pc.globalCursor = g;
            }
        }
    };

    if (sym == FcitxKey_Escape) {
        PendingCandidates cancelled = std::move(pc);
        state->pendingCandidates_.reset();
        if (cancelled.loadingMore) {
            client_.cancelSentence(cancelled.query);
        }
        if (cancelled.erasedFromApp && state->queue_.empty()) {
            updatePreedit(ic, state);
            internalCommit_ = true;
            ic->commitString(cancelled.restore);
            internalCommit_ = false;
            insertAppAscii(state, cancelled.restore);
            if (*config_.historyEnabled && isTranslatable(ic) && state->shadowDraft_) {
                if (history_.shadowInsertAscii(state->shadowDraft_, cancelled.restore,
                                               ++historyRevision_, fcitx::now(CLOCK_MONOTONIC),
                                               shadowTimeoutUsec())) {
                    onHistoryMutated();
                }
            }
        } else {
            state->draft_ = std::move(cancelled.restore);
            state->draftCursor_ = state->draft_.size();
            state->draftActive_ = true;
            updatePreedit(ic, state);
        }
        pollQueue();
        return true;
    }

    if (sym == FcitxKey_BackSpace) {
        PendingCandidates cancelled = std::move(pc);
        state->pendingCandidates_.reset();
        if (cancelled.loadingMore) {
            client_.cancelSentence(cancelled.query);
        }
        state->draft_ = std::move(cancelled.restore);
        state->draftCursor_ = state->draft_.size();
        state->draftActive_ = true;
        updatePreedit(ic, state);
        return true;
    }

    if (sym == FcitxKey_Return || sym == FcitxKey_KP_Enter || sym == FcitxKey_space) {
        commitHighlightedCandidate(ic, state);
        return true;
    }

    if (sym == FcitxKey_plus || sym == FcitxKey_KP_Add) {
        startLoadMoreCandidates(ic, state);
        return true;
    }

    if (sym == FcitxKey_minus || sym == FcitxKey_KP_Subtract ||
        sym == FcitxKey_Page_Up || sym == FcitxKey_KP_Page_Up) {
        if (auto *pageable = candList ? candList->toPageable() : nullptr;
            pageable && pageable->hasPrev()) {
            pageable->prev();
            syncCursor();
            if (!pc.loadingMore && !pc.statusNote.empty()) {
                pc.statusNote.clear();
                updatePreedit(ic, state);
            } else {
                ic->updateUserInterface(fcitx::UserInterfaceComponent::InputPanel);
            }
        }
        return true;
    }

    if (sym == FcitxKey_equal || sym == FcitxKey_Page_Down || sym == FcitxKey_KP_Page_Down) {
        if (auto *pageable = candList ? candList->toPageable() : nullptr;
            pageable && pageable->hasNext()) {
            pageable->next();
            syncCursor();
            if (!pc.loadingMore && !pc.statusNote.empty()) {
                pc.statusNote.clear();
                updatePreedit(ic, state);
            } else {
                ic->updateUserInterface(fcitx::UserInterfaceComponent::InputPanel);
            }
        } else {
            startLoadMoreCandidates(ic, state);
        }
        return true;
    }

    if (sym == FcitxKey_Up || sym == FcitxKey_Left) {
        if (auto *movable = candList ? candList->toCursorMovable() : nullptr) {
            movable->prevCandidate();
            syncCursor();
            ic->updateUserInterface(fcitx::UserInterfaceComponent::InputPanel);
        }
        return true;
    }

    if (sym == FcitxKey_Down || sym == FcitxKey_Right || sym == FcitxKey_Tab) {
        if (auto *movable = candList ? candList->toCursorMovable() : nullptr) {
            movable->nextCandidate();
            syncCursor();
            ic->updateUserInterface(fcitx::UserInterfaceComponent::InputPanel);
        }
        return true;
    }

    if (sym == FcitxKey_Home) {
        if (common && !pc.candidates.empty()) {
            common->setPage(0);
            common->setGlobalCursorIndex(0);
            pc.globalCursor = 0;
            ic->updateUserInterface(fcitx::UserInterfaceComponent::InputPanel);
        }
        return true;
    }

    if (sym == FcitxKey_End) {
        if (common && !pc.candidates.empty()) {
            const int last = static_cast<int>(pc.candidates.size()) - 1;
            common->setPage(last / pageSize);
            common->setGlobalCursorIndex(last);
            pc.globalCursor = last;
            ic->updateUserInterface(fcitx::UserInterfaceComponent::InputPanel);
        }
        return true;
    }

    if ((sym >= FcitxKey_1 && sym <= FcitxKey_9) || sym == FcitxKey_0) {
        const int idxInPage = (sym == FcitxKey_0) ? 9 : static_cast<int>(sym - FcitxKey_1);
        if (candList && idxInPage >= 0 && idxInPage < candList->size()) {
            candList->candidate(idxInPage).select(ic);
            return true;
        }
        if (idxInPage >= 0 && idxInPage < pageSize) {
            return true;
        }
    }

    // Direct continuation: typing a new letter/punctuation commits the highlighted candidate
    // and passes the new key through naturally.
    if (sym >= 0x20 && sym <= 0x7E) {
        commitHighlightedCandidate(ic, state);
        return false;
    }

    return false;
}

bool YunTypeAddon::handleActiveKey(fcitx::InputContext *ic, YunTypeState *state,
                                       fcitx::KeyEvent &event) {
    if (state->pendingCandidates_ && !state->draftActive_) {
        return handleCandidateKey(ic, state, event);
    }

    const fcitx::Key key = event.key();
    if (hasCommandModifier(key.states())) {
        return false;
    }
    const auto sym = key.sym();
    if (*config_.historyEnabled && state->shadowDraft_) {
        history_.touchShadow(state->shadowDraft_, fcitx::now(CLOCK_MONOTONIC), shadowTimeoutUsec());
    }
    if (event.rawKey().states().test(fcitx::KeyState::Repeat) &&
        (sym == FcitxKey_Return || sym == FcitxKey_KP_Enter)) {
        return true;
    }

    if (!state->draftActive_) {
        // Queue is running/errored and no new draft has started yet
        if (sym == FcitxKey_Return || sym == FcitxKey_KP_Enter) {
            if (!state->queue_.empty()) {
                auto &front = state->queue_.front();
                if (front.started) {
                    client_.cancelSentence(front.query);
                }
                front.ready = front.fallback;
                front.error.reset();
                pollQueue();
            }
            return true;
        }
        if (sym == FcitxKey_Escape || sym == FcitxKey_BackSpace) {
            if (!state->queue_.empty()) {
                auto item = std::move(state->queue_.back());
                state->queue_.pop_back();
                if (item.started) {
                    client_.cancelSentence(item.query);
                }
                if (sym == FcitxKey_Escape && item.erasedFromApp && state->queue_.empty()) {
                    // Restore back into the terminal/app immediately
                    updatePreedit(ic, state);
                    internalCommit_ = true;
                    ic->commitString(item.restore);
                    internalCommit_ = false;
                    insertAppAscii(state, item.restore);
                    if (*config_.historyEnabled && isTranslatable(ic) && state->shadowDraft_) {
                        if (history_.shadowInsertAscii(
                                state->shadowDraft_, item.restore, ++historyRevision_,
                                fcitx::now(CLOCK_MONOTONIC), shadowTimeoutUsec())) {
                            onHistoryMutated();
                        }
                    }
                } else {
                    state->draft_ = std::move(item.restore);
                    state->draftCursor_ = state->draft_.size();
                    state->draftActive_ = true;
                    updatePreedit(ic, state);
                }
            }
            return true;
        }
    }

    switch (sym) {
    case FcitxKey_Escape:
        state->draft_.clear();
        state->draftCursor_ = 0;
        state->draftActive_ = false;
        updatePreedit(ic, state);
        return true;
    case FcitxKey_Return:
    case FcitxKey_KP_Enter:
        if (state->draft_.empty()) {
            state->draftActive_ = false;
            updatePreedit(ic, state);
        } else {
            std::string raw = std::move(state->draft_);
            state->draft_.clear();
            state->draftCursor_ = 0;
            state->draftActive_ = false;
            dispatchInput(ic, state, std::move(raw), PinyinSource::Draft);
        }
        return true;
    case FcitxKey_BackSpace:
        if (state->draftCursor_ > 0) {
            std::size_t prev = state->draftCursor_ - 1;
            while (prev > 0 && (static_cast<unsigned char>(state->draft_[prev]) & 0xC0) == 0x80) {
                --prev;
            }
            state->draft_.erase(prev, state->draftCursor_ - prev);
            state->draftCursor_ = prev;
            updatePreedit(ic, state);
        }
        return true;
    case FcitxKey_Delete:
    case FcitxKey_KP_Delete:
        if (state->draftCursor_ < state->draft_.size()) {
            std::size_t next = state->draftCursor_ + 1;
            while (next < state->draft_.size() &&
                   (static_cast<unsigned char>(state->draft_[next]) & 0xC0) == 0x80) {
                ++next;
            }
            state->draft_.erase(state->draftCursor_, next - state->draftCursor_);
            updatePreedit(ic, state);
        }
        return true;
    case FcitxKey_Left:
        if (state->draftCursor_ > 0) {
            --state->draftCursor_;
            while (state->draftCursor_ > 0 &&
                   (static_cast<unsigned char>(state->draft_[state->draftCursor_]) & 0xC0) == 0x80) {
                --state->draftCursor_;
            }
            updatePreedit(ic, state);
        }
        return true;
    case FcitxKey_Right:
        if (state->draftCursor_ < state->draft_.size()) {
            ++state->draftCursor_;
            while (state->draftCursor_ < state->draft_.size() &&
                   (static_cast<unsigned char>(state->draft_[state->draftCursor_]) & 0xC0) == 0x80) {
                ++state->draftCursor_;
            }
            updatePreedit(ic, state);
        }
        return true;
    case FcitxKey_Home:
        state->draftCursor_ = 0;
        updatePreedit(ic, state);
        return true;
    case FcitxKey_End:
        state->draftCursor_ = state->draft_.size();
        updatePreedit(ic, state);
        return true;
    default:
        if (sym >= 0x20 && sym <= 0x7E) {
            char c = static_cast<char>(sym);
            state->draftActive_ = true;
            state->draft_.insert(state->draftCursor_, 1, c);
            ++state->draftCursor_;
            updatePreedit(ic, state);
            return true;
        }
        return state->draftActive_;
    }
}

void YunTypeAddon::submitSentence(fcitx::InputContext *ic, YunTypeState *state, std::string query,
                                  std::string restore, bool erasedFromApp) {
    const bool needsLlm = hasAsciiAlpha(query);
    std::string reference;
    if (needsLlm) {
        for (const auto &part : pendingReferences_) {
            if (!reference.empty()) {
                reference.push_back('\n');
            }
            reference += part;
        }
        pendingReferences_.clear();
    }
    state->queue_.push_back(SubmittedSentence{
        query,
        query,
        std::move(restore),
        erasedFromApp,
        false,
        needsLlm ? std::nullopt : std::optional<std::string>(query),
        std::nullopt,
        std::move(reference),
    });
    activeIc_ = ic->watch();
    pollQueue();
}

SentenceContext YunTypeAddon::buildHistoryContext(fcitx::InputContext *ic,
                                                      YunTypeState *state,
                                                      bool candidateMode) {
    if (!*config_.historyEnabled || !isTranslatable(ic)) {
        return {};
    }
    if (history_.update(state->historyDraft_, *ic, ++historyRevision_)) {
        onHistoryMutated();
    }
    return history_.buildContext(client_.historyBudget(), notesSentThrough_, historyRevision_,
                                 candidateMode);
}

void YunTypeAddon::commitSentenceResult(fcitx::InputContext *ic, YunTypeState *state,
                                        std::string committed, std::string turnJson,
                                        std::uint64_t sentRev, std::string_view llmOriginal,
                                        bool candidateMode) {
    internalCommit_ = true;
    const bool allowHistory =
        *config_.historyEnabled && isTranslatable(ic) &&
        ((turnJson.empty() && !candidateMode) || sentRev >= historyClearedAt_);
    if (allowHistory) {
        if (candidateMode) {
            if (history_.recordShortCommit(state->historyDraft_, state->shadowDraft_, *ic,
                                           committed, ++historyRevision_,
                                           fcitx::now(CLOCK_MONOTONIC), shadowTimeoutUsec(),
                                           llmOriginal)) {
                onHistoryMutated();
                scheduleCompaction();
            }
        } else {
            if (!turnJson.empty() && sentRev >= historyCompactedAt_) {
                notesSentThrough_ = std::max(notesSentThrough_, sentRev);
            }
            history_.recordCommit(state->historyDraft_, state->shadowDraft_, *ic, committed,
                                  turnJson.empty() ? nullptr : turnJson.c_str(),
                                  ++historyRevision_, fcitx::now(CLOCK_MONOTONIC),
                                  shadowTimeoutUsec(), llmOriginal);
            onHistoryMutated();
            scheduleCompaction();
        }
    }
    ic->commitString(committed);
    internalCommit_ = false;
}

void YunTypeAddon::startLoadMoreCandidates(fcitx::InputContext *ic, YunTypeState *state) {
    if (!ic || !state || !state->pendingCandidates_) {
        return;
    }
    auto &pc = *state->pendingCandidates_;
    if (pc.loadingMore) {
        return;
    }
    constexpr int kMaxLoadMoreRounds = 5;
    if (pc.loadMoreRounds >= kMaxLoadMoreRounds) {
        pc.statusNote = "·";
        updatePreedit(ic, state);
        return;
    }
    if (pc.sessionTurns.empty()) {
        pc.statusNote = "·";
        updatePreedit(ic, state);
        return;
    }
    pc.loadingMore = true;
    pc.statusNote.clear();
    activeIc_ = ic->watch();
    client_.startMoreCandidates(pc.query, pc.sessionTurns, pc.sentRev);
    updatePreedit(ic, state);
    schedulePollTimer(true);
}

void YunTypeAddon::commitHighlightedCandidate(fcitx::InputContext *ic, YunTypeState *state) {
    if (!ic || !state || !state->pendingCandidates_) {
        return;
    }
    const auto &pc = *state->pendingCandidates_;
    if (pc.candidates.empty()) {
        if (pc.loadingMore) {
            client_.cancelSentence(pc.query);
        }
        state->pendingCandidates_.reset();
        updatePreedit(ic, state);
        pollQueue();
        return;
    }
    if (auto candList = ic->inputPanel().candidateList()) {
        const int cur = candList->cursorIndex();
        if (cur >= 0 && cur < candList->size()) {
            candList->candidate(cur).select(ic);
            return;
        }
    }
    std::size_t idx = 0;
    if (pc.globalCursor >= 0 &&
        static_cast<std::size_t>(pc.globalCursor) < pc.candidates.size()) {
        idx = static_cast<std::size_t>(pc.globalCursor);
    }
    commitPendingCandidate(ic, idx);
}

void YunTypeAddon::commitPendingCandidate(fcitx::InputContext *ic, std::size_t index) {
    if (!ic) {
        return;
    }
    auto *state = ic->propertyFor(&factory_);
    if (!state || !state->pendingCandidates_) {
        return;
    }
    PendingCandidates pc = std::move(*state->pendingCandidates_);
    state->pendingCandidates_.reset();
    state->statusHint_.clear();
    if (pc.loadingMore) {
        client_.cancelSentence(pc.query);
    }
    if (pc.candidates.empty()) {
        updatePreedit(ic, state);
        pollQueue();
        return;
    }
    if (index >= pc.candidates.size()) {
        index = 0;
    }
    const std::string llmOriginal = pc.candidates.front();
    std::string committed = std::move(pc.candidates[index]);
    updatePreedit(ic, state);
    commitSentenceResult(ic, state, std::move(committed), {}, pc.sentRev, llmOriginal, true);
    pollQueue();
}

void YunTypeAddon::schedulePollTimer(bool active) {
    if (active) {
        const uint64_t at = fcitx::now(CLOCK_MONOTONIC) + kPollIntervalUsec;
        if (!pollTimer_) {
            pollTimer_ = instance_->eventLoop().addTimeEvent(
                CLOCK_MONOTONIC, at, 1000,
                [this](fcitx::EventSourceTime *, uint64_t) {
                    pollQueue();
                    return true;
                });
        } else {
            pollTimer_->setTime(at);
            pollTimer_->setEnabled(true);
        }
        pollTimer_->setOneShot();
    } else if (pollTimer_) {
        pollTimer_->setEnabled(false);
    }
}

void YunTypeAddon::pollQueue() {
    auto *ic = activeIc_.get();
    if (!ic) {
        return;
    }
    auto *state = ic->propertyFor(&factory_);

    if (state->pendingCandidates_ && state->pendingCandidates_->loadingMore) {
        auto &pc = *state->pendingCandidates_;
        Snapshot snap = client_.pollSentence();
        if (snap.source != pc.query) {
            pc.loadingMore = false;
            pc.statusNote = "!";
            updatePreedit(ic, state);
        } else if (snap.state == JobState::Running) {
            schedulePollTimer(true);
            return;
        } else if (snap.state == JobState::Idle || snap.state == JobState::Error) {
            pc.loadingMore = false;
            pc.statusNote = "!";
            updatePreedit(ic, state);
        } else {
            pc.loadingMore = false;
            ++pc.loadMoreRounds;
            if (!snap.turnJson.empty()) {
                pc.sessionTurns += snap.turnJson;
                pc.sessionTurns.push_back('\n');
            }
            const std::size_t oldCount = pc.candidates.size();
            for (auto &c : snap.candidates) {
                if (!c.empty() &&
                    std::find(pc.candidates.begin(), pc.candidates.end(), c) ==
                        pc.candidates.end()) {
                    pc.candidates.push_back(std::move(c));
                }
            }
            if (pc.candidates.size() > oldCount) {
                pc.globalCursor = static_cast<int>(oldCount);
                pc.statusNote.clear();
            } else {
                pc.statusNote = "·";
            }
            updatePreedit(ic, state);
        }
        schedulePollTimer(false);
        return;
    }

    while (!state->queue_.empty()) {
        if (state->pendingCandidates_) {
            break;
        }
        auto &front = state->queue_.front();
        if (front.error) {
            break;
        }
        std::string turnJson;
        std::uint64_t sentRev = 0;
        bool candidateMode = false;
        std::vector<std::string> candidates;
        if (!front.ready) {
            if (!front.started) {
                front.started = true;
                const bool useCandidates =
                    shouldRequestCandidates(client_.config(), front.query, front.reference);
                auto context = buildHistoryContext(ic, state, useCandidates);
                context.reference = std::move(front.reference);
                client_.startSentence(front.query, front.fallback, context);
            }
            Snapshot snap = client_.pollSentence();
            if (snap.source != front.query) {
                front.error = "转换任务已中断";
                break;
            }
            if (snap.state == JobState::Running) {
                break;
            }
            if (snap.state == JobState::Idle || snap.state == JobState::Error) {
                front.error = snap.error.empty() ? "转换任务已中断" : snap.error;
                break;
            }
            front.ready = snap.text;
            candidates = std::move(snap.candidates);
            turnJson = std::move(snap.turnJson);
            sentRev = snap.revision;
            candidateMode = snap.candidateMode;
        }

        if (candidates.size() > 1) {
            SubmittedSentence item = std::move(front);
            state->queue_.pop_front();
            std::string initialTurns;
            if (!turnJson.empty()) {
                initialTurns = std::move(turnJson);
                initialTurns.push_back('\n');
            }
            state->pendingCandidates_ = PendingCandidates{
                std::move(item.query),
                std::move(item.fallback),
                std::move(item.restore),
                item.erasedFromApp,
                std::move(candidates),
                sentRev,
                0,
                std::move(initialTurns),
                0,
                false,
                {},
            };
            break;
        }

        std::string committed = std::move(*front.ready);
        state->queue_.pop_front();
        updatePreedit(ic, state);
        commitSentenceResult(ic, state, std::move(committed),
                             candidateMode ? std::string{} : std::move(turnJson), sentRev, {},
                             candidateMode);
    }

    updatePreedit(ic, state);

    const bool running =
        (state->pendingCandidates_ && state->pendingCandidates_->loadingMore) ||
        (!state->pendingCandidates_ && !state->queue_.empty() && !state->queue_.front().error);
    schedulePollTimer(running);
}

void YunTypeAddon::updatePreedit(fcitx::InputContext *ic, YunTypeState *state) {
    auto &panel = ic->inputPanel();
    panel.reset();

    if (!state->hasActiveWork()) {
        if (!state->statusHint_.empty()) {
            panel.setAuxDown(fcitx::Text(state->statusHint_));
        }
        ic->updatePreedit();
        ic->updateUserInterface(fcitx::UserInterfaceComponent::InputPanel);
        return;
    }

    std::string shown;
    if (state->pendingCandidates_) {
        shown += state->pendingCandidates_->query;
        if (state->pendingCandidates_->loadingMore) {
            shown += "…";
        } else if (!state->pendingCandidates_->statusNote.empty()) {
            shown += state->pendingCandidates_->statusNote;
        }
    }
    for (const auto &item : state->queue_) {
        if (!shown.empty()) {
            shown.push_back(' ');
        }
        shown += item.fallback;
        if (!item.error) {
            shown += "…";
        }
    }
    const std::size_t prefixLen = shown.size();
    shown += state->draft_;
    const std::size_t cursor = state->draftActive_ ? (prefixLen + state->draftCursor_) : shown.size();

    fcitx::Text preedit;
    if (shown.empty() && state->draftActive_) {
        // Visual cue when draft mode is entered before typing any letters
        panel.setAuxUp(fcitx::Text("整句拼音：输入后按回车转换，Esc 取消"));
    } else {
        preedit.append(shown, fcitx::TextFormatFlag::Underline);
        preedit.setCursor(static_cast<int>(cursor));
        if (state->draftActive_ && !state->draft_.empty() && !state->pendingCandidates_) {
            const auto parsed = yuntype::parseRoute(state->draft_, routingMarkers());
            if (parsed.mode == yuntype::RouteMode::ForceLocal) {
                panel.setAuxUp(fcitx::Text(parsed.query.empty()
                                               ? "固定本地拼音：继续输入拼音，回车选词"
                                               : "固定本地拼音 · 回车本地选词（失败将转云打）"));
            } else if (parsed.mode == yuntype::RouteMode::ForceCloud) {
                panel.setAuxUp(fcitx::Text(parsed.query.empty() ? "固定云打：继续输入拼音，回车转换"
                                                                : "固定云打 · 回车直接云端转换"));
            }
        }
    }

    if (state->pendingCandidates_ && !state->pendingCandidates_->candidates.empty()) {
        const auto &pc = *state->pendingCandidates_;
        const int pageSize = std::clamp(*config_.candidatePageSize, 2, 10);
        auto list = std::make_unique<fcitx::CommonCandidateList>();
        list->setPageSize(pageSize);
        list->setSelectionKey(candidateSelectionKeys(pageSize));
        list->setCursorIncludeUnselected(false);
        list->setCursorKeepInSamePage(false);
        list->setCursorPositionAfterPaging(fcitx::CursorPositionAfterPaging::ResetToFirst);
        for (std::size_t i = 0; i < pc.candidates.size(); ++i) {
            list->append<YunTypeCandidateWord>(this, i, pc.candidates[i]);
        }
        const int total = static_cast<int>(pc.candidates.size());
        const int clampedCursor = std::clamp(pc.globalCursor, 0, total - 1);
        list->setPage(clampedCursor / pageSize);
        // The page-relative setter is only available since Fcitx 5.1.9.
        list->setGlobalCursorIndex(clampedCursor);
        panel.setCandidateList(std::move(list));
    }

    if (!state->queue_.empty() && state->queue_.front().error) {
        panel.setAuxDown(fcitx::Text("✗ " + *state->queue_.front().error +
                                     "（回车用原拼音，Esc 取回修改）"));
    } else if (!state->statusHint_.empty()) {
        panel.setAuxDown(fcitx::Text(state->statusHint_));
    }

    if (ic->capabilityFlags().test(fcitx::CapabilityFlag::Preedit)) {
        panel.setClientPreedit(preedit);
    } else {
        panel.setPreedit(preedit);
    }
    ic->updatePreedit();
    ic->updateUserInterface(fcitx::UserInterfaceComponent::InputPanel);
}

void YunTypeAddon::scheduleCompaction() {
    if (!*config_.historyEnabled) {
        return;
    }
    const std::size_t budget = client_.historyBudget();
    const std::size_t trigger = budget - budget / 4;
    const std::size_t limit = static_cast<std::size_t>(std::max(1, *config_.historyCount));
    if (!history_.compacting() && !history_.needsCompaction(limit, trigger)) {
        return;
    }
    const uint64_t at = fcitx::now(CLOCK_MONOTONIC) + kCompactionIntervalUsec;
    if (!compactionTimer_) {
        compactionTimer_ = instance_->eventLoop().addTimeEvent(
            CLOCK_MONOTONIC, at, 1000,
            [this](fcitx::EventSourceTime *source, uint64_t) {
                pollCompaction();
                const std::size_t b = client_.historyBudget();
                const std::size_t t = b - b / 4;
                const std::size_t l = static_cast<std::size_t>(std::max(1, *config_.historyCount));
                if (history_.compacting() || history_.needsCompaction(l, t)) {
                    source->setNextInterval(kCompactionIntervalUsec);
                    source->setOneShot();
                }
                return true;
            });
    } else if (!compactionTimer_->isEnabled()) {
        compactionTimer_->setTime(at);
        compactionTimer_->setOneShot();
    }
}

void YunTypeAddon::pollCompaction() {
    if (history_.compactionStale()) {
        client_.cancelCompaction();
        history_.deferCompaction();
    }
    if (history_.compacting()) {
        auto [state, summary] = client_.pollCompaction();
        if (state == JobState::Running) {
            return;
        }
        if (state == JobState::Idle) {
            history_.deferCompaction();
        } else {
            historyCompactedAt_ = ++historyRevision_;
            history_.finishCompaction(state == JobState::Done ? summary.c_str() : nullptr,
                                      historyCompactedAt_);
            markHistoryDirty();
            client_.cancelCompaction();
        }
    }
    const std::size_t budget = client_.historyBudget();
    const std::size_t trigger = budget - budget / 4;
    const std::size_t limit = static_cast<std::size_t>(std::max(1, *config_.historyCount));
    if (history_.needsCompaction(limit, trigger)) {
        std::string batch = history_.beginCompaction(budget);
        client_.startCompaction(batch, history_.summary());
    }
}

class YunTypeModuleFactory : public fcitx::AddonFactory {
public:
    fcitx::AddonInstance *create(fcitx::AddonManager *manager) override {
        return new YunTypeAddon(manager->instance());
    }
};

} // namespace fcitx5_yuntype

FCITX_ADDON_FACTORY(fcitx5_yuntype::YunTypeModuleFactory);
