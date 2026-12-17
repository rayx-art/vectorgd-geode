#include <Geode/Geode.hpp>
#include <Geode/modify/LevelInfoLayer.hpp>
#include <Geode/modify/MenuLayer.hpp>
#include <Geode/modify/PlayLayer.hpp>
#include <Geode/ui/BasedButtonSprite.hpp>
#include <Geode/ui/Notification.hpp>
#include <Geode/ui/Popup.hpp>
#include <Geode/ui/TextInput.hpp>
#include <Geode/utils/async.hpp>
#include <Geode/utils/web.hpp>
#include <argon/argon.hpp>
#include <matjson.hpp>

#include <algorithm>
#include <array>
#include <cctype>
#include <chrono>
#include <ctime>
#include <functional>
#include <iomanip>
#include <sstream>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

using namespace geode::prelude;

namespace {
    struct PresetOption {
        char const* id;
        char const* shortLabel;
    };

    constexpr std::array<PresetOption, 7> PRESET_OPTIONS = {{
        { "auto", "Tier: Auto" },
        { "t1_5", "Tier: 1-5" },
        { "t4_10", "Tier: 4-10" },
        { "t8_15", "Tier: 8-15" },
        { "t13_21", "Tier: 13-21" },
        { "t20_28", "Tier: 20-28" },
        { "t25_39", "Tier: 25-39" },
    }};

    struct ActiveChallengeState {
        bool loaded = false;
        bool hasRoulette = false;
        int rouletteLevelId = 0;
        std::string rouletteLevelName;
        std::string rouletteDifficulty;
        int rouletteTargetPct = 1;
        int roulettePassed = 0;
        int rouletteSkips = 0;
        std::string roulettePreset;
        int selectedPresetIdx = 0;

        int dailyLevelId = 0;
        std::string dailyLevelName;
        std::string dailyDifficulty;
        bool dailyCompleted = false;
        int dailyStreak = 0;
    };

    struct LevelPreviewCacheEntry {
        std::string label;
        std::string subLabel;
        bool alreadyCompleted = false;
        bool isChallenge = false;
    };

    // Accessed strictly on the Cocos2d main thread
    ActiveChallengeState g_challenge;
    std::unordered_set<int> g_trackedChallengeIds;
    std::unordered_map<int, LevelPreviewCacheEntry> g_levelPreviewCache;
    bool g_initialSyncRequested = false;

    std::string truncateDisplay(std::string const& s, size_t maxLen) {
        if (s.size() <= maxLen) return s;
        if (maxLen <= 3) return s.substr(0, maxLen);
        return s.substr(0, maxLen - 3) + "...";
    }

    std::string getServerUrl() {
        auto url = Mod::get()->getSettingValue<std::string>("server-url");
        while (!url.empty() && (url.back() == '/' || url.back() == ' ')) {
            url.pop_back();
        }
        if (url.empty() || url == "http://localhost:3000" || url == "http://127.0.0.1:3000") {
            std::string const liveUrl = "https://vectorgd.vercel.app";
            if (url != liveUrl) {
                Mod::get()->setSettingValue<std::string>("server-url", liveUrl);
            }
            return liveUrl;
        }
        return url;
    }

    std::string getAuthToken() {
        return Mod::get()->getSavedValue<std::string>("auth-token", "");
    }

    void setAuthToken(std::string const& token) {
        Mod::get()->setSavedValue<std::string>("auth-token", token);
    }

    std::string getLinkedUser() {
        return Mod::get()->getSavedValue<std::string>("linked-username", "");
    }

    void setLinkedUser(std::string const& username) {
        Mod::get()->setSavedValue<std::string>("linked-username", username);
    }

    char const* getPlatformName() {
#ifdef GEODE_IS_MOBILE
        return "Mobile";
#else
        return "PC";
#endif
    }

    std::string todayIsoDate() {
        std::time_t now = std::time(nullptr);
        std::tm localTm{};
#ifdef _WIN32
        localtime_s(&localTm, &now);
#else
        localtime_r(&now, &localTm);
#endif
        std::ostringstream oss;
        oss << std::put_time(&localTm, "%Y-%m-%d");
        return oss.str();
    }

    std::string demonDifficultyToString(int demonDiff) {
        switch (demonDiff) {
            case 3:
                return "Easy Demon";
            case 4:
                return "Medium Demon";
            case 0:
                return "Hard Demon";
            case 5:
                return "Insane Demon";
            case 6:
                return "Extreme Demon";
            default:
                return "Hard Demon";
        }
    }

    bool isTrackableDemon(GJGameLevel* level) {
        return level != nullptr && level->m_levelID.value() > 0 && level->m_demon.value() > 0;
    }

    std::string sanitizePairCode(std::string const& raw) {
        std::string out;
        out.reserve(raw.size());
        for (unsigned char ch : raw) {
            if (std::isalnum(ch) || ch == '-') {
                out.push_back(static_cast<char>(std::toupper(ch)));
                if (out.size() >= 16) break;
            }
        }
        return out;
    }

    void openLevelInGD(int levelId) {
        if (levelId <= 0) return;
        auto* searchObj = GJSearchObject::create(SearchType::Search, std::to_string(levelId));
        if (!searchObj) return;
        if (auto* scene = LevelBrowserLayer::scene(searchObj)) {
            CCDirector::sharedDirector()->replaceScene(CCTransitionFade::create(0.3f, scene));
        }
    }

    CCNode* createGlassBox(
        float w,
        float h,
        ccColor3B fillColor,
        ccColor3B borderColor,
        GLubyte fillAlpha = 235,
        GLubyte borderAlpha = 110
    ) {
        auto* root = CCNode::create();
        root->setContentSize({ w, h });
        root->setAnchorPoint({ 0.5f, 0.5f });

        if (auto* border = CCScale9Sprite::create("square02b_001.png")) {
            border->setContentSize({ w + 2.f, h + 2.f });
            border->setColor(borderColor);
            border->setOpacity(borderAlpha);
            border->setPosition({ w / 2.f, h / 2.f });
            root->addChild(border);
        }
        if (auto* fill = CCScale9Sprite::create("square02b_001.png")) {
            fill->setContentSize({ w, h });
            fill->setColor(fillColor);
            fill->setOpacity(fillAlpha);
            fill->setPosition({ w / 2.f, h / 2.f });
            root->addChild(fill);
        }
        return root;
    }

    CCMenuItemSpriteExtra* createVectorButton(
        std::string const& text,
        float w,
        float h,
        ccColor3B fillColor,
        ccColor3B borderColor,
        ccColor3B textColor,
        std::function<void(CCObject*)> cb,
        GLubyte fillAlpha = 240,
        GLubyte borderAlpha = 185
    ) {
        auto* container = createGlassBox(w, h, fillColor, borderColor, fillAlpha, borderAlpha);
        if (auto* lbl = CCLabelBMFont::create(text.c_str(), "bigFont.fnt")) {
            lbl->setScale(0.36f);
            float maxW = std::max(20.f, w - 12.f);
            float curW = lbl->getScaledContentSize().width;
            if (curW > maxW && curW > 0.f) {
                lbl->setScale(lbl->getScale() * (maxW / curW));
            }
            lbl->setColor(textColor);
            lbl->setPosition({ w / 2.f, h / 2.f + 0.5f });
            container->addChild(lbl);
        }
        return CCMenuItemExt::createSpriteExtra(container, std::move(cb));
    }

    void fetchActiveChallenge(std::function<void(bool, std::string)> onDone = nullptr) {
        std::string token = getAuthToken();
        if (token.empty()) {
            if (onDone) {
                geode::queueInMainThread([onDone]() {
                    onDone(false, "Not connected");
                });
            }
            return;
        }

        web::WebRequest req;
        req.header("Authorization", fmt::format("Bearer {}", token));
        req.userAgent("VectorGD-Geode/1.3.0");
        req.timeout(std::chrono::seconds(15));

        std::string endpoint = fmt::format("{}/api/geode/roulette", getServerUrl());

        async::spawn(
            req.get(endpoint),
            [onDone](web::WebResponse res) {
                bool ok = false;
                std::string msg = "Challenge check failed";
                ActiveChallengeState parsed;
                parsed.selectedPresetIdx = g_challenge.selectedPresetIdx;
                std::vector<int> parsedTrackedIds;

                if (auto jsonRes = res.json(); jsonRes.isOk()) {
                    auto obj = jsonRes.unwrap();
                    if (res.ok() && obj["ok"].asBool().unwrapOr(false)) {
                        ok = true;
                        parsed.loaded = true;
                        parsed.hasRoulette = obj["hasRoulette"].asBool().unwrapOr(false);
                        parsed.rouletteLevelId = static_cast<int>(obj["levelId"].asInt().unwrapOr(0));
                        parsed.rouletteLevelName = obj["levelName"].asString().unwrapOr("");
                        parsed.rouletteDifficulty = obj["difficulty"].asString().unwrapOr("");
                        parsed.rouletteTargetPct = static_cast<int>(obj["targetPct"].asInt().unwrapOr(1));
                        parsed.roulettePassed = static_cast<int>(obj["passedCount"].asInt().unwrapOr(0));
                        parsed.rouletteSkips = static_cast<int>(obj["skipsCount"].asInt().unwrapOr(0));
                        parsed.roulettePreset = obj["presetLabel"].asString().unwrapOr("");

                        parsed.dailyLevelId = static_cast<int>(obj["dailyLevelId"].asInt().unwrapOr(0));
                        parsed.dailyLevelName = obj["dailyLevelName"].asString().unwrapOr("");
                        parsed.dailyDifficulty = obj["dailyDifficulty"].asString().unwrapOr("");
                        parsed.dailyCompleted = obj["dailyCompleted"].asBool().unwrapOr(false);
                        parsed.dailyStreak = static_cast<int>(obj["dailyStreak"].asInt().unwrapOr(0));

                        if (auto arrRes = obj["trackedChallengeIds"].asArray(); arrRes.isOk()) {
                            for (auto const& el : arrRes.unwrap()) {
                                int cid = static_cast<int>(el.asInt().unwrapOr(0));
                                if (cid > 0) parsedTrackedIds.push_back(cid);
                            }
                        }
                        msg = "Challenges updated";
                    } else {
                        msg = obj["modError"].asString().unwrapOr(
                            obj["error"].asString().unwrapOr(fmt::format("HTTP {}", res.code()))
                        );
                    }
                } else if (!res.ok()) {
                    msg = fmt::format("HTTP {}", res.code());
                }

                geode::queueInMainThread([ok, msg, parsed, parsedTrackedIds, onDone]() {
                    if (ok) {
                        int keepPreset = g_challenge.selectedPresetIdx;
                        g_challenge = parsed;
                        g_challenge.selectedPresetIdx = keepPreset;
                        if (!parsedTrackedIds.empty()) {
                            g_trackedChallengeIds.clear();
                            for (int cid : parsedTrackedIds) {
                                g_trackedChallengeIds.insert(cid);
                            }
                        }
                    }
                    if (onDone) {
                        onDone(ok, msg);
                    }
                });
            }
        );
    }

    void sendChallengeLiveSync(
        int levelId,
        std::string const& name,
        std::string const& creator,
        int bestPct,
        int attemptsDelta,
        bool completed,
        std::function<void(bool, std::string)> onDone = nullptr
    ) {
        std::string token = getAuthToken();
        if (token.empty() || levelId <= 0) return;

        auto payload = matjson::makeObject({
            { "gdLevelId", levelId },
            { "name", name },
            { "creator", creator },
            { "bestPercent", bestPct },
            { "attemptsDelta", attemptsDelta },
            { "completed", completed },
        });

        web::WebRequest req;
        req.header("Content-Type", "application/json");
        req.header("Authorization", fmt::format("Bearer {}", token));
        req.userAgent("VectorGD-Geode/1.3.0");
        req.timeout(std::chrono::seconds(15));
        req.bodyJSON(payload);

        std::string endpoint = fmt::format("{}/api/geode/challenge", getServerUrl());

        async::spawn(
            req.post(endpoint),
            [levelId, completed, onDone](web::WebResponse res) {
                bool ok = false;
                std::string msg = "Challenge sync failed";
                if (auto jsonRes = res.json(); jsonRes.isOk()) {
                    auto obj = jsonRes.unwrap();
                    if (res.ok() && obj["ok"].asBool().unwrapOr(false)) {
                        ok = true;
                        int pts = static_cast<int>(obj["challengerPoints"].asInt().unwrapOr(0));
                        std::string nm = obj["name"].asString().unwrapOr("Challenge");
                        msg = completed
                            ? fmt::format("Challenge Cleared: {} ({} CL pts)", nm, pts)
                            : fmt::format("Challenge synced ({} CL pts)", pts);
                    } else {
                        msg = obj["modError"].asString().unwrapOr(fmt::format("HTTP {}", res.code()));
                    }
                } else if (!res.ok()) {
                    msg = fmt::format("HTTP {}", res.code());
                }

                geode::queueInMainThread([ok, msg, levelId, completed, onDone]() {
                    if (ok && completed) {
                        g_levelPreviewCache.erase(levelId);
                    }
                    if (onDone) onDone(ok, msg);
                });
            }
        );
    }

    void sendRouletteAction(
        std::string const& action,
        std::string const& presetId,
        std::function<void(bool, std::string)> onDone = nullptr
    ) {
        std::string token = getAuthToken();
        if (token.empty()) {
            if (onDone) {
                geode::queueInMainThread([onDone]() {
                    onDone(false, "Connect account first");
                });
            }
            return;
        }

        auto payload = matjson::makeObject({
            { "action", action },
            { "presetId", presetId },
        });

        web::WebRequest req;
        req.header("Content-Type", "application/json");
        req.header("Authorization", fmt::format("Bearer {}", token));
        req.userAgent("VectorGD-Geode/1.2.1");
        req.timeout(std::chrono::seconds(20));
        req.bodyJSON(payload);

        std::string endpoint = fmt::format("{}/api/geode/roulette", getServerUrl());

        async::spawn(
            req.post(endpoint),
            [action, onDone](web::WebResponse res) {
                bool ok = false;
                std::string msg = "Action failed";
                bool hasR = false;
                int lvlId = 0;
                std::string lvlName;
                std::string diff;
                int target = 1;
                int passed = 0;
                int skips = 0;
                std::string presetLbl;

                if (auto jsonRes = res.json(); jsonRes.isOk()) {
                    auto obj = jsonRes.unwrap();
                    if (res.ok() && obj["ok"].asBool().unwrapOr(false)) {
                        ok = true;
                        hasR = obj["hasRoulette"].asBool().unwrapOr(false);
                        lvlId = static_cast<int>(obj["levelId"].asInt().unwrapOr(0));
                        lvlName = obj["levelName"].asString().unwrapOr("");
                        diff = obj["difficulty"].asString().unwrapOr("");
                        target = static_cast<int>(obj["targetPct"].asInt().unwrapOr(1));
                        passed = static_cast<int>(obj["passedCount"].asInt().unwrapOr(0));
                        skips = static_cast<int>(obj["skipsCount"].asInt().unwrapOr(0));
                        presetLbl = obj["presetLabel"].asString().unwrapOr("");

                        if (action == "skip") {
                            msg = hasR ? fmt::format("Skipped -> {} ({}%+)", lvlName, target) : "Queue finished";
                        } else {
                            msg = fmt::format("New Run: {} ({}%+)", lvlName, target);
                        }
                    } else {
                        msg = obj["modError"].asString().unwrapOr(
                            obj["error"].asString().unwrapOr(fmt::format("HTTP {}", res.code()))
                        );
                    }
                } else if (!res.ok()) {
                    msg = fmt::format("HTTP {}", res.code());
                }

                geode::queueInMainThread([ok, msg, hasR, lvlId, lvlName, diff, target, passed, skips, presetLbl, onDone]() {
                    if (ok) {
                        g_challenge.loaded = true;
                        g_challenge.hasRoulette = hasR;
                        g_challenge.rouletteLevelId = lvlId;
                        g_challenge.rouletteLevelName = lvlName;
                        g_challenge.rouletteDifficulty = diff;
                        g_challenge.rouletteTargetPct = target;
                        g_challenge.roulettePassed = passed;
                        g_challenge.rouletteSkips = skips;
                        if (!presetLbl.empty()) {
                            g_challenge.roulettePreset = presetLbl;
                        }
                    }
                    if (onDone) {
                        onDone(ok, msg);
                    }
                });
            }
        );
    }

    void submitChallengeProgress(
        int levelId,
        int achievedPct,
        std::function<void(bool, std::string)> onDone = nullptr
    ) {
        std::string token = getAuthToken();
        if (token.empty() || levelId <= 0) return;

        auto payload = matjson::makeObject({
            { "action", "progress" },
            { "levelId", levelId },
            { "achievedPct", achievedPct },
        });

        web::WebRequest req;
        req.header("Content-Type", "application/json");
        req.header("Authorization", fmt::format("Bearer {}", token));
        req.userAgent("VectorGD-Geode/1.2.1");
        req.timeout(std::chrono::seconds(15));
        req.bodyJSON(payload);

        std::string endpoint = fmt::format("{}/api/geode/roulette", getServerUrl());

        async::spawn(
            req.post(endpoint),
            [onDone](web::WebResponse res) {
                bool ok = false;
                std::string msg;
                bool rouletteAdv = false;
                bool rouletteWon = false;
                int nextId = 0;
                std::string nextName;
                int nextTarget = 1;
                int passed = 0;
                bool dailyDone = false;
                int streak = 0;

                if (auto jsonRes = res.json(); jsonRes.isOk()) {
                    auto obj = jsonRes.unwrap();
                    if (res.ok() && obj["ok"].asBool().unwrapOr(false)) {
                        ok = true;
                        rouletteAdv = obj["rouletteAdvanced"].asBool().unwrapOr(false);
                        rouletteWon = obj["rouletteWon"].asBool().unwrapOr(false);
                        nextId = static_cast<int>(obj["nextLevelId"].asInt().unwrapOr(0));
                        nextName = obj["nextLevelName"].asString().unwrapOr("");
                        nextTarget = static_cast<int>(obj["nextTargetPct"].asInt().unwrapOr(1));
                        passed = static_cast<int>(obj["passedCount"].asInt().unwrapOr(0));
                        dailyDone = obj["dailyJustCompleted"].asBool().unwrapOr(false);
                        streak = static_cast<int>(obj["dailyStreak"].asInt().unwrapOr(0));

                        if (rouletteWon) {
                            msg = fmt::format("Roulette Won! {} demons cleared!", passed);
                        } else if (rouletteAdv && nextId > 0) {
                            msg = fmt::format("Roulette +1! Next: {} ({}%+)", nextName, nextTarget);
                        } else if (dailyDone) {
                            msg = fmt::format("Daily Demon Complete! Streak: {}d", streak);
                        }
                    }
                }

                geode::queueInMainThread([ok, msg, rouletteAdv, rouletteWon, nextId, nextName, nextTarget, passed, dailyDone, streak, onDone]() {
                    if (ok) {
                        if (rouletteWon) {
                            g_challenge.hasRoulette = false;
                            g_challenge.rouletteLevelId = 0;
                            g_challenge.rouletteLevelName = "";
                            g_challenge.roulettePassed = passed;
                        } else if (rouletteAdv) {
                            g_challenge.hasRoulette = nextId > 0;
                            g_challenge.rouletteLevelId = nextId;
                            g_challenge.rouletteLevelName = nextName;
                            g_challenge.rouletteTargetPct = nextTarget;
                            g_challenge.roulettePassed = passed;
                        }
                        if (dailyDone) {
                            g_challenge.dailyCompleted = true;
                            g_challenge.dailyStreak = streak;
                        }
                    }
                    if (onDone && !msg.empty()) {
                        onDone(ok, msg);
                    }
                });
            }
        );
    }

    void sendSyncBatch(
        matjson::Value levelsArray,
        std::function<void(bool, std::string)> onDone = nullptr
    ) {
        std::string token = getAuthToken();
        if (token.empty()) {
            if (onDone) {
                geode::queueInMainThread([onDone]() {
                    onDone(false, "Not connected");
                });
            }
            return;
        }

        auto payload = matjson::makeObject({
            { "platform", getPlatformName() },
            { "levels", std::move(levelsArray) },
        });

        web::WebRequest req;
        req.header("Content-Type", "application/json");
        req.header("Authorization", fmt::format("Bearer {}", token));
        req.userAgent("VectorGD-Geode/1.2.1");
        req.timeout(std::chrono::seconds(20));
        req.bodyJSON(payload);

        std::string endpoint = fmt::format("{}/api/geode/sync", getServerUrl());

        async::spawn(
            req.post(endpoint),
            [onDone](web::WebResponse res) {
                bool success = false;
                std::string message = "Sync failed";

                if (auto jsonRes = res.json(); jsonRes.isOk()) {
                    auto obj = jsonRes.unwrap();
                    bool okFlag = obj["ok"].asBool().unwrapOr(false);
                    if (res.ok() && okFlag) {
                        auto processed = obj["processedCount"].asInt().unwrapOr(0);
                        auto pts = obj["overallPts"].asInt().unwrapOr(0);
                        auto rank = obj["overallRank"].asString().unwrapOr("Iron");
                        success = true;
                        message = fmt::format("Synced {} levels ({} pts, {})", processed, pts, rank);
                        log::info("VectorGD {}", message);
                    } else {
                        message = obj["modError"].asString().unwrapOr(
                            obj["error"].asString().unwrapOr(fmt::format("HTTP {}", res.code()))
                        );
                        log::warn("VectorGD sync error: {}", message);
                    }
                } else if (!res.ok()) {
                    message = fmt::format("HTTP {}: {}", res.code(), res.errorMessage());
                    log::warn("VectorGD sync HTTP error: {}", message);
                }

                if (onDone) {
                    geode::queueInMainThread([onDone, success, message]() {
                        onDone(success, message);
                    });
                }
            }
        );
    }

    void syncLegacyDemons(std::function<void(bool, std::string)> onDone = nullptr) {
        if (getAuthToken().empty()) {
            if (onDone) onDone(false, "Connect your account first");
            return;
        }

        auto* glm = GameLevelManager::sharedState();
        if (!glm || !glm->m_onlineLevels) {
            if (onDone) onDone(false, "No cached levels found in save");
            return;
        }

        auto levelsArr = matjson::Value::array();
        int count = 0;

        for (auto [key, lvl] : CCDictionaryExt<std::string_view, GJGameLevel*>(glm->m_onlineLevels)) {
            if (count >= 180) break;
            if (!isTrackableDemon(lvl)) continue;

            int normalPct = std::clamp(lvl->m_normalPercent.value(), 0, 100);
            int practicePct = std::clamp(lvl->m_practicePercent, 0, 100);
            int attempts = std::max(0, lvl->m_attempts.value());

            if (normalPct <= 0 && practicePct <= 0 && attempts <= 0) {
                continue;
            }

            auto item = matjson::makeObject({
                { "gdLevelId", lvl->m_levelID.value() },
                { "name", std::string(lvl->m_levelName) },
                { "creator", std::string(lvl->m_creatorName) },
                { "difficulty", demonDifficultyToString(lvl->m_demonDifficulty) },
                { "mode", "Legacy" },
                { "bestPercent", normalPct },
                { "practicePercent", practicePct },
                { "legacyAttempts", attempts },
                { "attemptsDelta", 0 },
            });

            levelsArr.push(std::move(item));
            count++;
        }

        if (count == 0) {
            if (onDone) {
                onDone(false, "No cached demons found in save");
            }
            return;
        }

        sendSyncBatch(std::move(levelsArr), std::move(onDone));
    }
} // namespace

class VectorPopup : public geode::Popup {
protected:
    CCLabelBMFont* m_statusPill = nullptr;

    // Tab switching
    bool m_showChallenges = true;
    CCNode* m_tabChallengesActiveBg = nullptr;
    CCNode* m_tabAccountActiveBg = nullptr;
    CCNode* m_challengesTab = nullptr;
    CCNode* m_accountTab = nullptr;
    std::vector<CCMenu*> m_challengesMenus;
    std::vector<CCMenu*> m_accountMenus;

    // Challenges tab labels
    CCLabelBMFont* m_rouletteMetaLbl = nullptr;
    CCLabelBMFont* m_rouletteNameLbl = nullptr;
    CCLabelBMFont* m_rouletteTargetLbl = nullptr;
    CCLabelBMFont* m_rouletteSubLbl = nullptr;
    CCLabelBMFont* m_presetBtnLbl = nullptr;

    CCLabelBMFont* m_dailyStreakLbl = nullptr;
    CCLabelBMFont* m_dailyNameLbl = nullptr;
    CCLabelBMFont* m_dailyStatusLbl = nullptr;

    // Account tab labels
    CCLabelBMFont* m_accStatusLbl = nullptr;
    CCLabelBMFont* m_urlLbl = nullptr;
    TextInput* m_codeInput = nullptr;
    bool m_busy = false;

    void switchTab(bool showChallenges) {
        m_showChallenges = showChallenges;
        if (m_challengesTab) m_challengesTab->setVisible(showChallenges);
        for (auto* m : m_challengesMenus) {
            if (m) {
                m->setVisible(showChallenges);
                m->setTouchEnabled(showChallenges);
            }
        }
        if (m_accountTab) m_accountTab->setVisible(!showChallenges);
        for (auto* m : m_accountMenus) {
            if (m) {
                m->setVisible(!showChallenges);
                m->setTouchEnabled(!showChallenges);
            }
        }
        if (m_tabChallengesActiveBg) m_tabChallengesActiveBg->setVisible(showChallenges);
        if (m_tabAccountActiveBg) m_tabAccountActiveBg->setVisible(!showChallenges);
    }

    void refreshChallengeLabels() {
        int presetIdx = std::clamp(
            g_challenge.selectedPresetIdx,
            0,
            static_cast<int>(PRESET_OPTIONS.size()) - 1
        );
        if (m_presetBtnLbl) {
            m_presetBtnLbl->setString(PRESET_OPTIONS[presetIdx].shortLabel);
        }

        if (getAuthToken().empty()) {
            if (m_rouletteMetaLbl) m_rouletteMetaLbl->setString("Not connected");
            if (m_rouletteNameLbl) {
                m_rouletteNameLbl->setString("Link account first");
                m_rouletteNameLbl->setColor({ 148, 163, 184 });
            }
            if (m_rouletteTargetLbl) m_rouletteTargetLbl->setString("--%");
            if (m_rouletteSubLbl) m_rouletteSubLbl->setString("Open Account tab -> paste 8-char code");
            if (m_dailyStreakLbl) m_dailyStreakLbl->setString("Streak: 0d");
            if (m_dailyNameLbl) m_dailyNameLbl->setString("Daily Demon locked");
            if (m_dailyStatusLbl) {
                m_dailyStatusLbl->setString("OFFLINE");
                m_dailyStatusLbl->setColor({ 148, 163, 184 });
            }
            return;
        }

        if (!g_challenge.loaded) {
            if (m_rouletteMetaLbl) m_rouletteMetaLbl->setString("Syncing...");
            if (m_rouletteNameLbl) {
                m_rouletteNameLbl->setString("Loading Roulette...");
                m_rouletteNameLbl->setColor({ 203, 213, 225 });
            }
            if (m_rouletteTargetLbl) m_rouletteTargetLbl->setString("...");
            if (m_rouletteSubLbl) m_rouletteSubLbl->setString("Fetching from vectorgd.vercel.app");
            if (m_dailyNameLbl) m_dailyNameLbl->setString("Loading Daily Demon...");
            return;
        }

        if (m_rouletteMetaLbl) {
            m_rouletteMetaLbl->setString(
                fmt::format("Done: {}  |  Skips: {}", g_challenge.roulettePassed, g_challenge.rouletteSkips).c_str()
            );
        }

        if (g_challenge.hasRoulette && g_challenge.rouletteLevelId > 0) {
            if (m_rouletteNameLbl) {
                m_rouletteNameLbl->setString(truncateDisplay(g_challenge.rouletteLevelName, 22).c_str());
                m_rouletteNameLbl->setColor({ 248, 250, 252 });
            }
            if (m_rouletteTargetLbl) {
                m_rouletteTargetLbl->setString(fmt::format("{}%+", g_challenge.rouletteTargetPct).c_str());
                m_rouletteTargetLbl->setColor({ 56, 189, 248 });
            }
            if (m_rouletteSubLbl) {
                std::string diff = g_challenge.rouletteDifficulty.empty() ? "Demon" : g_challenge.rouletteDifficulty;
                m_rouletteSubLbl->setString(fmt::format("{}  |  ID {}", diff, g_challenge.rouletteLevelId).c_str());
            }
        } else {
            if (m_rouletteNameLbl) {
                m_rouletteNameLbl->setString("No active run");
                m_rouletteNameLbl->setColor({ 148, 163, 184 });
            }
            if (m_rouletteTargetLbl) m_rouletteTargetLbl->setString("NEW");
            if (m_rouletteSubLbl) {
                m_rouletteSubLbl->setString("Pick Tier and click New Run to start");
            }
        }

        if (m_dailyStreakLbl) {
            m_dailyStreakLbl->setString(fmt::format("Streak: {}d", g_challenge.dailyStreak).c_str());
        }

        if (g_challenge.dailyLevelId > 0) {
            if (m_dailyNameLbl) {
                m_dailyNameLbl->setString(truncateDisplay(g_challenge.dailyLevelName, 24).c_str());
                m_dailyNameLbl->setColor({ 248, 250, 252 });
            }
            if (m_dailyStatusLbl) {
                m_dailyStatusLbl->setString(g_challenge.dailyCompleted ? "DONE" : "OPEN");
                m_dailyStatusLbl->setColor(
                    g_challenge.dailyCompleted ? ccColor3B{ 52, 211, 153 } : ccColor3B{ 251, 191, 36 }
                );
            }
        } else {
            if (m_dailyNameLbl) m_dailyNameLbl->setString("Daily Demon unavailable");
            if (m_dailyStatusLbl) {
                m_dailyStatusLbl->setString("--");
                m_dailyStatusLbl->setColor({ 148, 163, 184 });
            }
        }
    }

    void refreshStatus() {
        std::string token = getAuthToken();
        std::string user = getLinkedUser();
        bool connected = !token.empty();

        if (m_statusPill) {
            std::string pill = connected
                ? (user.empty() ? "Connected" : user)
                : "Offline";
            m_statusPill->setString(pill.c_str());
            m_statusPill->setColor(connected ? ccColor3B{ 52, 211, 153 } : ccColor3B{ 248, 113, 113 });
        }
        if (m_accStatusLbl) {
            std::string txt = connected
                ? (user.empty() ? "Status: Connected" : fmt::format("Status: Connected ({})", user))
                : "Status: Not connected";
            m_accStatusLbl->setString(txt.c_str());
            m_accStatusLbl->setColor(connected ? ccColor3B{ 52, 211, 153 } : ccColor3B{ 248, 113, 113 });
        }
        if (m_urlLbl) {
            m_urlLbl->setString(fmt::format("Server: {}", getServerUrl()).c_str());
        }
        this->refreshChallengeLabels();
    }

    static void submitPairRequest(
        WeakRef<VectorPopup> self,
        std::string code,
        argon::AccountData account,
        std::string serverUrl,
        std::string argonToken,
        bool allowArgonRetry
    ) {
        auto body = matjson::makeObject({
            { "code", code },
            { "gdAccountId", account.accountId },
            { "gdUserId", account.userId },
            { "gdUsername", account.username },
            { "platform", getPlatformName() },
        });
        if (!argonToken.empty()) {
            body["argonToken"] = argonToken;
        }

        web::WebRequest req;
        req.header("Content-Type", "application/json");
        req.userAgent("VectorGD-Geode/1.2.1");
        req.timeout(std::chrono::seconds(15));
        req.bodyJSON(body);

        async::spawn(
            req.post(fmt::format("{}/api/geode/pair", serverUrl)),
            [self, code, account, serverUrl, argonToken, allowArgonRetry](web::WebResponse res) {
                bool ok = false;
                std::string tokenOut;
                std::string userOut;
                std::string errOut = fmt::format("HTTP {}", res.code());

                if (auto jsonRes = res.json(); jsonRes.isOk()) {
                    auto obj = jsonRes.unwrap();
                    if (res.ok() && obj["ok"].asBool().unwrapOr(false)) {
                        tokenOut = obj["token"].asString().unwrapOr("");
                        userOut = obj["username"].asString().unwrapOr("");
                        if (!tokenOut.empty()) {
                            ok = true;
                        }
                    } else {
                        errOut = obj["modError"].asString().unwrapOr(
                            obj["error"].asString().unwrapOr(errOut)
                        );
                    }
                }

                // If cached Argon token was rejected (401), clear it once and retry fresh auth
                if (!ok && res.code() == 401 && !argonToken.empty() && allowArgonRetry) {
                    geode::queueInMainThread([self, code, account, serverUrl]() {
                        argon::clearToken(account);
                        if (auto popup = self.lock()) {
                            if (popup->m_accStatusLbl) {
                                popup->m_accStatusLbl->setString("Status: Refreshing Argon...");
                                popup->m_accStatusLbl->setColor({ 250, 204, 21 });
                            }
                        }
                        async::spawn(
                            argon::startAuth(account),
                            [self, code, account, serverUrl](Result<std::string> retryRes) {
                                std::string nextToken = retryRes.isOk()
                                    ? std::move(retryRes).unwrap()
                                    : std::string();
                                submitPairRequest(self, code, account, serverUrl, nextToken, false);
                            }
                        );
                    });
                    return;
                }

                geode::queueInMainThread([self, ok, tokenOut, userOut, errOut]() {
                    if (ok) {
                        setAuthToken(tokenOut);
                        setLinkedUser(userOut);
                        Notification::create(
                            fmt::format("VectorGD connected ({})", userOut.empty() ? "OK" : userOut),
                            NotificationIcon::Success,
                            3.0f
                        )->show();

                        if (auto popup = self.lock()) {
                            popup->m_busy = false;
                            popup->refreshStatus();
                            popup->switchTab(true);
                        }

                        fetchActiveChallenge([self](bool, std::string) {
                            if (auto popup = self.lock()) {
                                popup->refreshChallengeLabels();
                            }
                        });

                        syncLegacyDemons([self](bool syncOk, std::string msg) {
                            Notification::create(
                                msg,
                                syncOk ? NotificationIcon::Success : NotificationIcon::Info,
                                3.0f
                            )->show();
                            if (auto popup = self.lock()) {
                                popup->refreshStatus();
                            }
                        });
                    } else {
                        if (auto popup = self.lock()) {
                            popup->m_busy = false;
                            popup->refreshStatus();
                        }
                        Notification::create(
                            fmt::format("Pair failed: {}", errOut),
                            NotificationIcon::Error,
                            3.5f
                        )->show();
                    }
                });
            }
        );
    }

    void onConnectClicked(CCObject*) {
        if (m_busy) return;

        std::string code = sanitizePairCode(m_codeInput ? std::string(m_codeInput->getString()) : "");
        if (m_codeInput && !code.empty()) {
            m_codeInput->setString(code);
        }

        if (code.size() < 4) {
            FLAlertLayer::create(
                "VectorGD",
                "Enter the 8-character pair code from Settings on the website.",
                "OK"
            )->show();
            return;
        }

        if (!argon::signedIn()) {
            FLAlertLayer::create(
                "GD Account Required",
                "Log in to your Geometry Dash account in game settings first.",
                "OK"
            )->show();
            return;
        }

        auto account = argon::getGameAccountData();
        if (!account.valid()) {
            FLAlertLayer::create(
                "GD Account Error",
                "Could not read your GD account ID. Refresh login in GD settings.",
                "OK"
            )->show();
            return;
        }

        m_busy = true;
        if (m_accStatusLbl) {
            m_accStatusLbl->setString("Status: Connecting...");
            m_accStatusLbl->setColor({ 250, 204, 21 });
        }

        WeakRef<VectorPopup> self(this);
        std::string serverUrl = getServerUrl();

        async::spawn(
            argon::startAuth(account),
            [self, code, account, serverUrl](Result<std::string> argonRes) {
                std::string argonToken;
                if (argonRes.isOk()) {
                    argonToken = std::move(argonRes).unwrap();
                } else {
                    log::warn("VectorGD Argon timed out ({}), using direct pair fallback", argonRes.unwrapErr());
                }
                submitPairRequest(self, code, account, serverUrl, argonToken, !argonToken.empty());
            }
        );
    }

    void onSyncLegacyClicked(CCObject*) {
        if (m_busy) return;
        if (getAuthToken().empty()) {
            Notification::create("Connect VectorGD first", NotificationIcon::Warning)->show();
            return;
        }

        m_busy = true;
        if (m_accStatusLbl) {
            m_accStatusLbl->setString("Status: Syncing legacy save...");
            m_accStatusLbl->setColor({ 250, 204, 21 });
        }

        WeakRef<VectorPopup> self(this);
        syncLegacyDemons([self](bool ok, std::string msg) {
            if (auto popup = self.lock()) {
                popup->m_busy = false;
                popup->refreshStatus();
            }
            Notification::create(
                msg,
                ok ? NotificationIcon::Success : NotificationIcon::Warning,
                3.0f
            )->show();
        });
    }

    void onUnlinkClicked(CCObject*) {
        if (m_busy) return;
        setAuthToken("");
        setLinkedUser("");
        argon::clearToken();
        g_challenge = ActiveChallengeState{};
        this->refreshStatus();
        Notification::create("VectorGD unlinked", NotificationIcon::Info)->show();
    }

    void onPlayRouletteClicked(CCObject*) {
        if (getAuthToken().empty()) {
            this->switchTab(false);
            Notification::create("Connect VectorGD first", NotificationIcon::Warning)->show();
            return;
        }
        if (!g_challenge.hasRoulette || g_challenge.rouletteLevelId <= 0) {
            Notification::create("Click New Run to start a Roulette!", NotificationIcon::Info, 2.5f)->show();
            return;
        }
        int targetId = g_challenge.rouletteLevelId;
        this->onClose(nullptr);
        openLevelInGD(targetId);
    }

    void onSkipRouletteClicked(CCObject*) {
        if (m_busy) return;
        if (getAuthToken().empty()) {
            this->switchTab(false);
            Notification::create("Connect VectorGD first", NotificationIcon::Warning)->show();
            return;
        }
        if (!g_challenge.hasRoulette || g_challenge.rouletteLevelId <= 0) {
            Notification::create("No active Roulette run — click New Run!", NotificationIcon::Warning)->show();
            return;
        }

        m_busy = true;
        if (m_rouletteNameLbl) {
            m_rouletteNameLbl->setString("Skipping level...");
            m_rouletteNameLbl->setColor({ 251, 191, 36 });
        }

        WeakRef<VectorPopup> self(this);
        sendRouletteAction("skip", "auto", [self](bool ok, std::string msg) {
            if (auto popup = self.lock()) {
                popup->m_busy = false;
                popup->refreshChallengeLabels();
            }
            Notification::create(
                msg,
                ok ? NotificationIcon::Success : NotificationIcon::Warning,
                2.5f
            )->show();
        });
    }

    void onNewRouletteClicked(CCObject*) {
        if (m_busy) return;
        if (getAuthToken().empty()) {
            this->switchTab(false);
            Notification::create("Connect VectorGD first", NotificationIcon::Warning)->show();
            return;
        }

        m_busy = true;
        if (m_rouletteNameLbl) {
            m_rouletteNameLbl->setString("Rolling new Roulette...");
            m_rouletteNameLbl->setColor({ 56, 189, 248 });
        }

        int idx = std::clamp(
            g_challenge.selectedPresetIdx,
            0,
            static_cast<int>(PRESET_OPTIONS.size()) - 1
        );
        std::string presetId = PRESET_OPTIONS[idx].id;

        WeakRef<VectorPopup> self(this);
        sendRouletteAction("new_run", presetId, [self](bool ok, std::string msg) {
            if (auto popup = self.lock()) {
                popup->m_busy = false;
                popup->refreshChallengeLabels();
            }
            Notification::create(
                msg,
                ok ? NotificationIcon::Success : NotificationIcon::Warning,
                2.8f
            )->show();
        });
    }

    void onCyclePresetClicked(CCObject*) {
        g_challenge.selectedPresetIdx =
            (g_challenge.selectedPresetIdx + 1) % static_cast<int>(PRESET_OPTIONS.size());
        this->refreshChallengeLabels();
    }

    void onPlayDailyClicked(CCObject*) {
        if (getAuthToken().empty()) {
            this->switchTab(false);
            Notification::create("Connect VectorGD first", NotificationIcon::Warning)->show();
            return;
        }
        if (g_challenge.dailyLevelId <= 0) {
            Notification::create("Click Refresh to load Daily Demon", NotificationIcon::Info, 2.2f)->show();
            return;
        }
        int targetId = g_challenge.dailyLevelId;
        this->onClose(nullptr);
        openLevelInGD(targetId);
    }

    void onRefreshChallengeClicked(CCObject*) {
        if (m_busy) return;
        if (getAuthToken().empty()) {
            this->switchTab(false);
            Notification::create("Connect VectorGD first", NotificationIcon::Warning)->show();
            return;
        }
        WeakRef<VectorPopup> self(this);
        fetchActiveChallenge([self](bool ok, std::string msg) {
            if (auto popup = self.lock()) {
                popup->refreshStatus();
            }
            Notification::create(
                msg,
                ok ? NotificationIcon::Success : NotificationIcon::Warning,
                2.0f
            )->show();
        });
    }

    bool init() {
        if (!Popup::init(430.f, 305.f)) return false;

        // Replace default brown GD popup background with sleek VECTOR.GD dark-glass theme
        if (m_bgSprite) {
            m_bgSprite->setVisible(false);
        }
        auto* windowGlass = createGlassBox(430.f, 305.f, { 10, 14, 24 }, { 59, 130, 246 }, 248, 125);
        windowGlass->setZOrder(-2);
        m_mainLayer->addChildAtPosition(windowGlass, Anchor::Center);

        // Header bar
        auto* headerBar = createGlassBox(426.f, 40.f, { 18, 25, 44 }, { 59, 130, 246 }, 245, 70);
        headerBar->setZOrder(-1);
        m_mainLayer->addChildAtPosition(headerBar, Anchor::Top, ccp(0, -22));

        auto* titleLbl = CCLabelBMFont::create("VECTOR.GD", "bigFont.fnt");
        titleLbl->setScale(0.46f);
        titleLbl->setColor({ 248, 250, 252 });
        m_mainLayer->addChildAtPosition(titleLbl, Anchor::Top, ccp(-96, -22));

        auto* verLbl = CCLabelBMFont::create("v1.3", "bigFont.fnt");
        verLbl->setScale(0.32f);
        verLbl->setColor({ 56, 189, 248 });
        m_mainLayer->addChildAtPosition(verLbl, Anchor::Top, ccp(-20, -22));

        m_statusPill = CCLabelBMFont::create("Offline", "bigFont.fnt");
        m_statusPill->setScale(0.34f);
        m_statusPill->setAnchorPoint({ 1.0f, 0.5f });
        m_mainLayer->addChildAtPosition(m_statusPill, Anchor::Top, ccp(196, -22));

        // Segmented Tab Switcher (Challenges | Account)
        auto* tabTrack = createGlassBox(398.f, 28.f, { 15, 20, 34 }, { 71, 85, 105 }, 235, 95);
        m_mainLayer->addChildAtPosition(tabTrack, Anchor::Top, ccp(0, -58));

        m_tabChallengesActiveBg = createGlassBox(194.f, 22.f, { 37, 99, 235 }, { 96, 165, 250 }, 245, 190);
        m_mainLayer->addChildAtPosition(m_tabChallengesActiveBg, Anchor::Top, ccp(-99, -58));

        m_tabAccountActiveBg = createGlassBox(194.f, 22.f, { 37, 99, 235 }, { 96, 165, 250 }, 245, 190);
        m_mainLayer->addChildAtPosition(m_tabAccountActiveBg, Anchor::Top, ccp(99, -58));

        auto* tabMenu = CCMenu::create();
        tabMenu->ignoreAnchorPointForPosition(false);
        tabMenu->setAnchorPoint({ 0.5f, 0.5f });
        tabMenu->setContentSize({ 398.f, 28.f });
        auto* tabChalBtn = createVectorButton(
            "Challenges", 194.f, 22.f, { 0, 0, 0 }, { 0, 0, 0 }, { 248, 250, 252 },
            [this](CCObject*) { this->switchTab(true); },
            0, 0
        );
        auto* tabAccBtn = createVectorButton(
            "Account & Sync", 194.f, 22.f, { 0, 0, 0 }, { 0, 0, 0 }, { 248, 250, 252 },
            [this](CCObject*) { this->switchTab(false); },
            0, 0
        );
        tabMenu->addChild(tabChalBtn);
        tabMenu->addChild(tabAccBtn);
        tabMenu->setLayout(RowLayout::create()->setGap(4.f)->setAutoScale(false));
        tabMenu->updateLayout();
        m_mainLayer->addChildAtPosition(tabMenu, Anchor::Top, ccp(0, -58));

        // ================= CHALLENGES TAB =================
        m_challengesTab = CCNode::create();
        m_challengesTab->setContentSize(m_mainLayer->getContentSize());
        m_challengesTab->setPosition({ 0.f, 0.f });
        m_mainLayer->addChild(m_challengesTab);

        // Card 1: Demon Roulette
        auto* rouletteCard = createGlassBox(400.f, 122.f, { 16, 22, 37 }, { 59, 130, 246 }, 240, 95);
        rouletteCard->setPosition({ 215.f, 166.f });
        m_challengesTab->addChild(rouletteCard);

        auto* rouletteBadge = CCLabelBMFont::create("DEMON ROULETTE", "bigFont.fnt");
        rouletteBadge->setScale(0.28f);
        rouletteBadge->setColor({ 96, 165, 250 });
        rouletteBadge->setAnchorPoint({ 0.f, 0.5f });
        rouletteBadge->setPosition({ 29.f, 212.f });
        m_challengesTab->addChild(rouletteBadge);

        m_rouletteMetaLbl = CCLabelBMFont::create("Done: 0  |  Skips: 0", "chatFont.fnt");
        m_rouletteMetaLbl->setScale(0.58f);
        m_rouletteMetaLbl->setColor({ 148, 163, 184 });
        m_rouletteMetaLbl->setAnchorPoint({ 1.f, 0.5f });
        m_rouletteMetaLbl->setPosition({ 401.f, 212.f });
        m_challengesTab->addChild(m_rouletteMetaLbl);

        m_rouletteNameLbl = CCLabelBMFont::create("Loading...", "bigFont.fnt");
        m_rouletteNameLbl->setScale(0.42f);
        m_rouletteNameLbl->setColor({ 248, 250, 252 });
        m_rouletteNameLbl->setAnchorPoint({ 0.f, 0.5f });
        m_rouletteNameLbl->setPosition({ 29.f, 184.f });
        m_challengesTab->addChild(m_rouletteNameLbl);

        m_rouletteTargetLbl = CCLabelBMFont::create("1%+", "bigFont.fnt");
        m_rouletteTargetLbl->setScale(0.48f);
        m_rouletteTargetLbl->setColor({ 56, 189, 248 });
        m_rouletteTargetLbl->setAnchorPoint({ 1.f, 0.5f });
        m_rouletteTargetLbl->setPosition({ 401.f, 184.f });
        m_challengesTab->addChild(m_rouletteTargetLbl);

        m_rouletteSubLbl = CCLabelBMFont::create("Click New Run or Play", "chatFont.fnt");
        m_rouletteSubLbl->setScale(0.56f);
        m_rouletteSubLbl->setColor({ 148, 163, 184 });
        m_rouletteSubLbl->setAnchorPoint({ 0.f, 0.5f });
        m_rouletteSubLbl->setPosition({ 29.f, 164.f });
        m_challengesTab->addChild(m_rouletteSubLbl);

        auto* rouletteMenu = CCMenu::create();
        rouletteMenu->setContentSize({ 380.f, 30.f });
        rouletteMenu->setPosition({ 215.f, 127.f });

        auto* playRBtn = createVectorButton(
            "Play", 78.f, 26.f, { 37, 99, 235 }, { 96, 165, 250 }, { 255, 255, 255 },
            [this](CCObject* s) { this->onPlayRouletteClicked(s); }
        );
        auto* skipRBtn = createVectorButton(
            "Skip", 74.f, 26.f, { 30, 41, 59 }, { 245, 158, 11 }, { 251, 191, 36 },
            [this](CCObject* s) { this->onSkipRouletteClicked(s); }
        );
        auto* newRBtn = createVectorButton(
            "New Run", 96.f, 26.f, { 30, 41, 59 }, { 59, 130, 246 }, { 226, 232, 240 },
            [this](CCObject* s) { this->onNewRouletteClicked(s); }
        );

        auto* presetNode = createGlassBox(102.f, 26.f, { 20, 29, 48 }, { 71, 85, 105 }, 240, 175);
        m_presetBtnLbl = CCLabelBMFont::create("Tier: Auto", "bigFont.fnt");
        m_presetBtnLbl->setScale(0.32f);
        m_presetBtnLbl->setColor({ 56, 189, 248 });
        m_presetBtnLbl->setPosition({ 51.f, 13.5f });
        presetNode->addChild(m_presetBtnLbl);
        auto* presetBtn = CCMenuItemExt::createSpriteExtra(
            presetNode,
            [this](CCObject* s) { this->onCyclePresetClicked(s); }
        );

        rouletteMenu->addChild(playRBtn);
        rouletteMenu->addChild(skipRBtn);
        rouletteMenu->addChild(newRBtn);
        rouletteMenu->addChild(presetBtn);
        rouletteMenu->setLayout(RowLayout::create()->setGap(7.f)->setAutoScale(false));
        rouletteMenu->updateLayout();
        m_challengesTab->addChild(rouletteMenu);
        m_challengesMenus.push_back(rouletteMenu);

        // Card 2: Daily Demon
        auto* dailyCard = createGlassBox(400.f, 82.f, { 16, 22, 37 }, { 52, 211, 153 }, 240, 80);
        dailyCard->setPosition({ 215.f, 54.f });
        m_challengesTab->addChild(dailyCard);

        auto* dailyBadge = CCLabelBMFont::create("DAILY DEMON", "bigFont.fnt");
        dailyBadge->setScale(0.28f);
        dailyBadge->setColor({ 251, 191, 36 });
        dailyBadge->setAnchorPoint({ 0.f, 0.5f });
        dailyBadge->setPosition({ 29.f, 82.f });
        m_challengesTab->addChild(dailyBadge);

        m_dailyStreakLbl = CCLabelBMFont::create("Streak: 0d", "bigFont.fnt");
        m_dailyStreakLbl->setScale(0.28f);
        m_dailyStreakLbl->setColor({ 52, 211, 153 });
        m_dailyStreakLbl->setAnchorPoint({ 1.f, 0.5f });
        m_dailyStreakLbl->setPosition({ 401.f, 82.f });
        m_challengesTab->addChild(m_dailyStreakLbl);

        m_dailyNameLbl = CCLabelBMFont::create("Loading Daily...", "bigFont.fnt");
        m_dailyNameLbl->setScale(0.38f);
        m_dailyNameLbl->setColor({ 248, 250, 252 });
        m_dailyNameLbl->setAnchorPoint({ 0.f, 0.5f });
        m_dailyNameLbl->setPosition({ 29.f, 60.f });
        m_challengesTab->addChild(m_dailyNameLbl);

        m_dailyStatusLbl = CCLabelBMFont::create("OPEN", "bigFont.fnt");
        m_dailyStatusLbl->setScale(0.34f);
        m_dailyStatusLbl->setColor({ 251, 191, 36 });
        m_dailyStatusLbl->setAnchorPoint({ 1.f, 0.5f });
        m_dailyStatusLbl->setPosition({ 401.f, 60.f });
        m_challengesTab->addChild(m_dailyStatusLbl);

        auto* dailyMenu = CCMenu::create();
        dailyMenu->setContentSize({ 380.f, 28.f });
        dailyMenu->setPosition({ 215.f, 32.f });

        auto* playDailyBtn = createVectorButton(
            "Play Daily", 132.f, 24.f, { 5, 150, 105 }, { 52, 211, 153 }, { 255, 255, 255 },
            [this](CCObject* s) { this->onPlayDailyClicked(s); }
        );
        auto* refreshBtn = createVectorButton(
            "Refresh", 112.f, 24.f, { 30, 41, 59 }, { 100, 116, 139 }, { 226, 232, 240 },
            [this](CCObject* s) { this->onRefreshChallengeClicked(s); }
        );
        dailyMenu->addChild(playDailyBtn);
        dailyMenu->addChild(refreshBtn);
        dailyMenu->setLayout(RowLayout::create()->setGap(12.f)->setAutoScale(false));
        dailyMenu->updateLayout();
        m_challengesTab->addChild(dailyMenu);
        m_challengesMenus.push_back(dailyMenu);

        // ================= ACCOUNT & SYNC TAB =================
        m_accountTab = CCNode::create();
        m_accountTab->setContentSize(m_mainLayer->getContentSize());
        m_accountTab->setPosition({ 0.f, 0.f });
        m_mainLayer->addChild(m_accountTab);

        auto* accCard = createGlassBox(400.f, 214.f, { 16, 22, 37 }, { 59, 130, 246 }, 240, 95);
        accCard->setPosition({ 215.f, 120.f });
        m_accountTab->addChild(accCard);

        m_accStatusLbl = CCLabelBMFont::create("Status: Checking...", "bigFont.fnt");
        m_accStatusLbl->setScale(0.36f);
        m_accStatusLbl->setPosition({ 215.f, 206.f });
        m_accountTab->addChild(m_accStatusLbl);

        m_urlLbl = CCLabelBMFont::create("Server: https://vectorgd.vercel.app", "chatFont.fnt");
        m_urlLbl->setScale(0.60f);
        m_urlLbl->setColor({ 148, 163, 184 });
        m_urlLbl->setPosition({ 215.f, 186.f });
        m_accountTab->addChild(m_urlLbl);

        m_codeInput = TextInput::create(220.f, "Pair Code", "bigFont.fnt");
        m_codeInput->setFilter("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-");
        m_codeInput->setMaxCharCount(16);
        m_codeInput->setLabel("8-char code from Settings");
        m_codeInput->setPosition({ 162.f, 136.f });
        m_accountTab->addChild(m_codeInput);

        auto* pasteMenu = CCMenu::create();
        pasteMenu->ignoreAnchorPointForPosition(false);
        pasteMenu->setAnchorPoint({ 0.5f, 0.5f });
        pasteMenu->setContentSize({ 94.f, 34.f });
        pasteMenu->setPosition({ 338.f, 136.f });
        auto* pasteBtn = createVectorButton(
            "Paste", 88.f, 30.f, { 30, 41, 59 }, { 96, 165, 250 }, { 248, 250, 252 },
            [this](CCObject*) {
                std::string clip = sanitizePairCode(geode::utils::clipboard::read());
                if (clip.empty()) {
                    Notification::create("Clipboard has no code", NotificationIcon::Warning, 2.0f)->show();
                    return;
                }
                if (m_codeInput) m_codeInput->setString(clip);
                Notification::create(fmt::format("Pasted: {}", clip), NotificationIcon::Info, 1.8f)->show();
            }
        );
        pasteMenu->addChild(pasteBtn);
        pasteMenu->setLayout(RowLayout::create()->setAutoScale(false));
        pasteMenu->updateLayout();
        m_accountTab->addChild(pasteMenu);
        m_accountMenus.push_back(pasteMenu);

        auto* accHint = CCLabelBMFont::create(
            "vectorgd.vercel.app/settings -> Generate Code -> Connect",
            "chatFont.fnt"
        );
        accHint->setScale(0.56f);
        accHint->setColor({ 148, 163, 184 });
        accHint->setPosition({ 215.f, 96.f });
        m_accountTab->addChild(accHint);

        auto* accActions = CCMenu::create();
        accActions->setContentSize({ 368.f, 36.f });
        accActions->setPosition({ 215.f, 52.f });

        auto* connectBtn = createVectorButton(
            "Connect", 112.f, 30.f, { 37, 99, 235 }, { 96, 165, 250 }, { 255, 255, 255 },
            [this](CCObject* s) { this->onConnectClicked(s); }
        );
        auto* syncBtn = createVectorButton(
            "Sync Save", 118.f, 30.f, { 5, 150, 105 }, { 52, 211, 153 }, { 255, 255, 255 },
            [this](CCObject* s) { this->onSyncLegacyClicked(s); }
        );
        auto* unlinkBtn = createVectorButton(
            "Unlink", 96.f, 30.f, { 127, 29, 29 }, { 248, 113, 113 }, { 254, 226, 226 },
            [this](CCObject* s) { this->onUnlinkClicked(s); }
        );

        accActions->addChild(connectBtn);
        accActions->addChild(syncBtn);
        accActions->addChild(unlinkBtn);
        accActions->setLayout(RowLayout::create()->setGap(10.f)->setAutoScale(false));
        accActions->updateLayout();
        m_accountTab->addChild(accActions);
        m_accountMenus.push_back(accActions);

        // Open Challenges tab if already linked, Account tab if unlinked
        bool hasTok = !getAuthToken().empty();
        this->switchTab(hasTok);
        this->refreshStatus();

        if (hasTok) {
            WeakRef<VectorPopup> self(this);
            fetchActiveChallenge([self](bool, std::string) {
                if (auto popup = self.lock()) {
                    popup->refreshChallengeLabels();
                }
            });
        }

        return true;
    }

public:
    static VectorPopup* create() {
        auto ret = new VectorPopup();
        if (ret->init()) {
            ret->autorelease();
            return ret;
        }
        delete ret;
        return nullptr;
    }
};

class $modify(VectorMenuLayer, MenuLayer) {
    bool init() {
        if (!MenuLayer::init()) return false;

        auto spr = CircleButtonSprite::createWithSpriteFrameName(
            "GJ_starsIcon_001.png",
            1.0f,
            CircleBaseColor::Blue,
            CircleBaseSize::MediumAlt
        );

        auto btn = CCMenuItemExt::createSpriteExtra(spr, [](CCObject*) {
            if (auto* popup = VectorPopup::create()) {
                popup->show();
            }
        });
        btn->setID("vectorgd-btn");

        if (auto* rightMenu = this->getChildByID("right-menu")) {
            rightMenu->addChild(btn);
            rightMenu->updateLayout();
        } else if (auto* bottomMenu = this->getChildByID("bottom-menu")) {
            bottomMenu->addChild(btn);
            bottomMenu->updateLayout();
        }

        if (!g_initialSyncRequested && !getAuthToken().empty()) {
            g_initialSyncRequested = true;
            fetchActiveChallenge();
        }

        return true;
    }
};

class $modify(VectorLevelInfoLayer, LevelInfoLayer) {
    bool init(GJGameLevel* level, bool challenge) {
        if (!LevelInfoLayer::init(level, challenge)) return false;

        int lvlId = level ? level->m_levelID.value() : 0;
        bool isDemon = isTrackableDemon(level);
        bool isTrackedCl = lvlId > 0 && g_trackedChallengeIds.count(lvlId) > 0;

        if ((!isDemon && !isTrackedCl) || !Mod::get()->getSettingValue<bool>("show-level-pts-badge")) {
            return true;
        }

        auto winSize = CCDirector::sharedDirector()->getWinSize();
        auto* pill = createGlassBox(122.f, 36.f, { 12, 16, 28 }, { 59, 130, 246 }, 235, 160);
        pill->setPosition({ 68.f, winSize.height - 64.f });
        pill->setZOrder(25);
        pill->setID("vectorgd-pts-badge");

        auto* tagLbl = CCLabelBMFont::create("VECTOR.GD", "bigFont.fnt");
        tagLbl->setScale(0.22f);
        tagLbl->setColor({ 148, 163, 184 });
        tagLbl->setPosition({ 61.f, 27.5f });
        pill->addChild(tagLbl);

        auto* ptsLbl = CCLabelBMFont::create("Loading pts...", "bigFont.fnt");
        ptsLbl->setScale(0.32f);
        ptsLbl->setColor({ 56, 189, 248 });
        ptsLbl->setPosition({ 61.f, 16.5f });
        pill->addChild(ptsLbl);

        auto* subLbl = CCLabelBMFont::create("Checking...", "chatFont.fnt");
        subLbl->setScale(0.46f);
        subLbl->setColor({ 203, 213, 225 });
        subLbl->setPosition({ 61.f, 7.f });
        pill->addChild(subLbl);

        this->addChild(pill);

        auto applyBadgeText = [ptsLbl, subLbl](LevelPreviewCacheEntry const& entry) {
            if (!ptsLbl || !subLbl) return;
            ptsLbl->setString(truncateDisplay(entry.label, 18).c_str());
            float maxW = 108.f;
            float curW = ptsLbl->getScaledContentSize().width;
            if (curW > maxW && curW > 0.f) {
                ptsLbl->setScale(ptsLbl->getScale() * (maxW / curW));
            }
            if (entry.alreadyCompleted) {
                ptsLbl->setColor({ 52, 211, 153 });
            } else if (entry.isChallenge) {
                ptsLbl->setColor({ 244, 114, 182 });
            } else {
                ptsLbl->setColor({ 56, 189, 248 });
            }
            subLbl->setString(truncateDisplay(entry.subLabel, 24).c_str());
        };

        auto cacheIt = g_levelPreviewCache.find(lvlId);
        if (cacheIt != g_levelPreviewCache.end()) {
            applyBadgeText(cacheIt->second);
            return true;
        }

        std::string diff = isDemon ? demonDifficultyToString(level->m_demonDifficulty) : "Challenge";
        std::string endpoint = fmt::format(
            "{}/api/geode/level-preview?levelId={}&difficulty={}",
            getServerUrl(),
            lvlId,
            diff
        );
        // Replace spaces in difficulty query
        for (size_t pos = endpoint.find(' '); pos != std::string::npos; pos = endpoint.find(' ', pos)) {
            endpoint.replace(pos, 1, "%20");
        }

        web::WebRequest req;
        std::string token = getAuthToken();
        if (!token.empty()) {
            req.header("Authorization", fmt::format("Bearer {}", token));
        }
        req.userAgent("VectorGD-Geode/1.3.0");
        req.timeout(std::chrono::seconds(12));

        WeakRef<CCLabelBMFont> ptsRef(ptsLbl);
        WeakRef<CCLabelBMFont> subRef(subLbl);

        async::spawn(
            req.get(endpoint),
            [lvlId, ptsRef, subRef](web::WebResponse res) {
                LevelPreviewCacheEntry entry;
                bool ok = false;
                if (auto jsonRes = res.json(); jsonRes.isOk()) {
                    auto obj = jsonRes.unwrap();
                    if (res.ok() && obj["ok"].asBool().unwrapOr(false)) {
                        ok = true;
                        entry.label = obj["label"].asString().unwrapOr("Tier ?");
                        entry.subLabel = obj["subLabel"].asString().unwrapOr("VECTOR.GD");
                        entry.alreadyCompleted = obj["alreadyCompleted"].asBool().unwrapOr(false);
                        entry.isChallenge = (obj["kind"].asString().unwrapOr("") == "challenge");
                    }
                }

                geode::queueInMainThread([ok, lvlId, entry, ptsRef, subRef]() {
                    if (!ok) {
                        if (auto p = ptsRef.lock()) p->setString("PTS n/a");
                        if (auto s = subRef.lock()) s->setString("Offline");
                        return;
                    }
                    g_levelPreviewCache[lvlId] = entry;
                    if (auto p = ptsRef.lock()) {
                        p->setString(truncateDisplay(entry.label, 18).c_str());
                        float maxW = 108.f;
                        float curW = p->getScaledContentSize().width;
                        if (curW > maxW && curW > 0.f) {
                            p->setScale(p->getScale() * (maxW / curW));
                        }
                        if (entry.alreadyCompleted) {
                            p->setColor({ 52, 211, 153 });
                        } else if (entry.isChallenge) {
                            p->setColor({ 244, 114, 182 });
                        } else {
                            p->setColor({ 56, 189, 248 });
                        }
                    }
                    if (auto s = subRef.lock()) {
                        s->setString(truncateDisplay(entry.subLabel, 24).c_str());
                    }
                });
            }
        );

        return true;
    }
};

struct RunRecord {
    int startPct = 0;
    int endPct = 0;
    int attemptsCount = 1;
};

class $modify(VectorPlayLayer, PlayLayer) {
    struct Fields {
        bool active = false;
        bool isUnratedChallenge = false;
        int levelId = 0;
        std::string levelName;
        std::string creatorName;
        std::string difficulty;

        int attemptsDelta = 0;
        int bestNormalPercent = 0;
        int bestPracticePercent = 0;
        int attemptStartPct = 0;
        bool diedThisAttempt = false;
        bool completedThisAttempt = false;
        bool rouletteReported = false;
        bool dailyReported = false;

        std::array<int, 100> normalDeaths{};
        std::array<int, 100> practiceDeaths{};
        std::vector<RunRecord> runs;
    };

    void checkChallengeSubmit(int pct) {
        auto* f = m_fields.self();
        if (!f->active || f->attemptStartPct != 0) return;
        if (!Mod::get()->getSettingValue<bool>("auto-roulette-submit")) return;

        bool hitRoulette = g_challenge.hasRoulette
            && f->levelId == g_challenge.rouletteLevelId
            && pct >= g_challenge.rouletteTargetPct
            && !f->rouletteReported;

        bool hitDaily = g_challenge.dailyLevelId > 0
            && f->levelId == g_challenge.dailyLevelId
            && pct >= 100
            && !g_challenge.dailyCompleted
            && !f->dailyReported;

        if (!hitRoulette && !hitDaily) return;

        if (hitRoulette) f->rouletteReported = true;
        if (hitDaily) f->dailyReported = true;

        submitChallengeProgress(f->levelId, pct, [](bool ok, std::string msg) {
            if (ok && !msg.empty()) {
                Notification::create(msg, NotificationIcon::Success, 3.5f)->show();
            }
        });
    }

    void recordRun(int startPct, int endPct, int attemptIdx) {
        if (endPct - startPct < 20) return;

        for (auto& existing : m_fields->runs) {
            if (existing.startPct == startPct && existing.endPct == endPct) {
                existing.attemptsCount++;
                return;
            }
        }

        m_fields->runs.push_back({ startPct, endPct, std::max(1, attemptIdx) });
        std::sort(m_fields->runs.begin(), m_fields->runs.end(), [](RunRecord const& a, RunRecord const& b) {
            int spanA = a.endPct - a.startPct;
            int spanB = b.endPct - b.startPct;
            if (spanA != spanB) return spanA > spanB;
            return a.endPct > b.endPct;
        });
        if (m_fields->runs.size() > 6) {
            m_fields->runs.resize(6);
        }
    }

    void flushLiveSession(bool isCompletion) {
        auto* f = m_fields.self();
        if (!f->active) return;

        bool hasDeaths = std::any_of(f->normalDeaths.begin(), f->normalDeaths.end(), [](int v) { return v > 0; })
            || std::any_of(f->practiceDeaths.begin(), f->practiceDeaths.end(), [](int v) { return v > 0; });

        if (f->attemptsDelta <= 0 && !isCompletion && !hasDeaths && f->runs.empty()) {
            return;
        }

        if (f->isUnratedChallenge) {
            int lvlId = f->levelId;
            std::string lvlName = f->levelName;
            std::string creator = f->creatorName;
            int bestPct = f->bestNormalPercent;
            int att = std::max(0, f->attemptsDelta);
            bool realClear = isCompletion && !m_isPracticeMode && f->attemptStartPct == 0 && bestPct >= 100;

            f->attemptsDelta = 0;
            f->normalDeaths.fill(0);
            f->practiceDeaths.fill(0);
            f->runs.clear();

            sendChallengeLiveSync(lvlId, lvlName, creator, bestPct, att, realClear, [realClear](bool ok, std::string msg) {
                if (realClear) {
                    Notification::create(
                        ok ? msg : fmt::format("Challenge sync: {}", msg),
                        ok ? NotificationIcon::Success : NotificationIcon::Warning,
                        2.8f
                    )->show();
                }
            });
            return;
        }

        if (isCompletion && !m_isPracticeMode && f->bestNormalPercent >= 100) {
            g_levelPreviewCache.erase(f->levelId);
        }

        if (!isCompletion && !hasDeaths && f->runs.empty() && f->attemptsDelta <= 0) {
            return;
        }

        auto normalDeathsArr = matjson::Value::array();
        for (int v : f->normalDeaths) normalDeathsArr.push(v);

        auto practiceDeathsArr = matjson::Value::array();
        for (int v : f->practiceDeaths) practiceDeathsArr.push(v);

        std::string dateStr = todayIsoDate();
        auto runsArr = matjson::Value::array();
        for (auto const& r : f->runs) {
            runsArr.push(matjson::makeObject({
                { "range", fmt::format("{}-{}%", r.startPct, r.endPct) },
                { "startPct", r.startPct },
                { "endPct", r.endPct },
                { "attemptsCount", r.attemptsCount },
                { "date", dateStr },
                { "trust", "Live" },
            }));
        }

        auto levelObj = matjson::makeObject({
            { "gdLevelId", f->levelId },
            { "name", f->levelName },
            { "creator", f->creatorName },
            { "difficulty", f->difficulty },
            { "mode", "Live" },
            { "bestPercent", f->bestNormalPercent },
            { "practicePercent", f->bestPracticePercent },
            { "attemptsDelta", std::max(0, f->attemptsDelta) },
            { "normalDeaths100", std::move(normalDeathsArr) },
            { "practiceDeaths100", std::move(practiceDeathsArr) },
            { "bestRuns", std::move(runsArr) },
        });

        auto levelsArr = matjson::Value::array();
        levelsArr.push(std::move(levelObj));

        // Reset session deltas before sending so quit after complete does not double-count
        f->attemptsDelta = 0;
        f->normalDeaths.fill(0);
        f->practiceDeaths.fill(0);
        f->runs.clear();

        sendSyncBatch(std::move(levelsArr), [isCompletion](bool ok, std::string msg) {
            if (isCompletion) {
                Notification::create(
                    ok ? msg : fmt::format("Sync warning: {}", msg),
                    ok ? NotificationIcon::Success : NotificationIcon::Warning,
                    2.8f
                )->show();
            }
        });
    }

    bool init(GJGameLevel* level, bool useReplay, bool dontCreateObjects) {
        if (!PlayLayer::init(level, useReplay, dontCreateObjects)) return false;

        int lvlId = level ? level->m_levelID.value() : 0;
        bool isChallengeLevel = lvlId > 0 && (
            (g_challenge.hasRoulette && lvlId == g_challenge.rouletteLevelId) ||
            (g_challenge.dailyLevelId > 0 && lvlId == g_challenge.dailyLevelId)
        );
        bool isTrackedUnratedChallenge = !isTrackableDemon(level)
            && lvlId > 0
            && g_trackedChallengeIds.count(lvlId) > 0
            && !getAuthToken().empty()
            && Mod::get()->getSettingValue<bool>("auto-sync-challenges");

        if (
            (isTrackableDemon(level) || isChallengeLevel)
            && !getAuthToken().empty()
            && Mod::get()->getSettingValue<bool>("auto-sync-live")
        ) {
            auto* f = m_fields.self();
            f->active = true;
            f->isUnratedChallenge = false;
            f->levelId = lvlId;
            f->levelName = std::string(level->m_levelName);
            f->creatorName = std::string(level->m_creatorName);
            f->difficulty = demonDifficultyToString(level->m_demonDifficulty);
            f->bestNormalPercent = std::clamp(level->m_normalPercent.value(), 0, 100);
            f->bestPracticePercent = std::clamp(level->m_practicePercent, 0, 100);
        } else if (isTrackedUnratedChallenge) {
            auto* f = m_fields.self();
            f->active = true;
            f->isUnratedChallenge = true;
            f->levelId = lvlId;
            f->levelName = std::string(level->m_levelName);
            f->creatorName = std::string(level->m_creatorName);
            f->difficulty = "Challenge";
            f->bestNormalPercent = std::clamp(level->m_normalPercent.value(), 0, 100);
            f->bestPracticePercent = std::clamp(level->m_practicePercent, 0, 100);
        }

        return true;
    }

    void resetLevel() {
        PlayLayer::resetLevel();

        auto* f = m_fields.self();
        if (!f->active) return;

        f->attemptsDelta++;
        f->diedThisAttempt = false;
        f->completedThisAttempt = false;
        f->attemptStartPct = std::clamp(this->getCurrentPercentInt(), 0, 99);
    }

    void destroyPlayer(PlayerObject* player, GameObject* object) {
        PlayLayer::destroyPlayer(player, object);

        auto* f = m_fields.self();
        if (!f->active || !object || object == m_anticheatSpike || f->diedThisAttempt || f->completedThisAttempt) {
            return;
        }

        f->diedThisAttempt = true;
        int pct = std::clamp(this->getCurrentPercentInt(), 0, 99);

        if (m_isPracticeMode) {
            f->practiceDeaths[pct]++;
            f->bestPracticePercent = std::max(f->bestPracticePercent, pct);
        } else {
            f->normalDeaths[pct]++;
            if (f->attemptStartPct == 0) {
                f->bestNormalPercent = std::max(f->bestNormalPercent, pct);
                this->checkChallengeSubmit(pct);
            }
            this->recordRun(f->attemptStartPct, pct, f->attemptsDelta);
        }
    }

    void levelComplete() {
        PlayLayer::levelComplete();

        auto* f = m_fields.self();
        if (!f->active || f->completedThisAttempt) return;

        f->completedThisAttempt = true;

        if (m_isPracticeMode) {
            f->bestPracticePercent = 100;
        } else if (f->attemptStartPct == 0) {
            f->bestNormalPercent = 100;
            this->recordRun(0, 100, f->attemptsDelta);
            this->checkChallengeSubmit(100);
        } else {
            this->recordRun(f->attemptStartPct, 100, f->attemptsDelta);
        }

        this->flushLiveSession(true);
    }

    void onQuit() {
        this->flushLiveSession(false);
        PlayLayer::onQuit();
    }
};
