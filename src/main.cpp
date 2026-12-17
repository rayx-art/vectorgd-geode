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

    CCNode* createSleekPanel(
        float w,
        float h,
        ccColor3B fillColor,
        ccColor3B borderColor,
        GLubyte fillAlpha = 240,
        GLubyte borderAlpha = 130,
        bool withGlow = false
    ) {
        auto* root = CCNode::create();
        root->setContentSize({ w, h });
        root->setAnchorPoint({ 0.5f, 0.5f });

        // Render square02b_001.png at 2x logical resolution scaled to 0.5x for silky anti-aliased corners
        if (withGlow) {
            if (auto* glow = CCScale9Sprite::create("square02b_001.png")) {
                glow->setContentSize({ (w + 6.f) * 2.f, (h + 6.f) * 2.f });
                glow->setScale(0.5f);
                glow->setColor(borderColor);
                glow->setOpacity(42);
                glow->setPosition({ w / 2.f, h / 2.f });
                root->addChild(glow);
            }
        }
        if (auto* border = CCScale9Sprite::create("square02b_001.png")) {
            border->setContentSize({ (w + 2.f) * 2.f, (h + 2.f) * 2.f });
            border->setScale(0.5f);
            border->setColor(borderColor);
            border->setOpacity(borderAlpha);
            border->setPosition({ w / 2.f, h / 2.f });
            root->addChild(border);
        }
        if (auto* fill = CCScale9Sprite::create("square02b_001.png")) {
            fill->setContentSize({ w * 2.f, h * 2.f });
            fill->setScale(0.5f);
            fill->setColor(fillColor);
            fill->setOpacity(fillAlpha);
            fill->setPosition({ w / 2.f, h / 2.f });
            root->addChild(fill);
        }
        return root;
    }

    CCLayerGradient* createGradientStrip(
        float w,
        float h,
        ccColor4B fromColor,
        ccColor4B toColor,
        CCPoint dir = { 1.f, 0.f }
    ) {
        auto* strip = CCLayerGradient::create(fromColor, toColor, dir);
        if (strip) {
            strip->ignoreAnchorPointForPosition(false);
            strip->setAnchorPoint({ 0.5f, 0.5f });
            strip->setContentSize({ w, h });
        }
        return strip;
    }

    CCNode* createSpritePanel(
        std::string const& sprName,
        float w,
        float h,
        ccColor3B fallbackFill = { 15, 22, 38 },
        ccColor3B fallbackBorder = { 56, 189, 248 }
    ) {
        auto* root = CCNode::create();
        root->setContentSize({ w, h });
        root->setAnchorPoint({ 0.5f, 0.5f });

        if (auto* spr = CCSprite::create(sprName.c_str())) {
            auto sz = spr->getContentSize();
            if (sz.width > 0.f && sz.height > 0.f) {
                spr->setScaleX(w / sz.width);
                spr->setScaleY(h / sz.height);
                spr->setPosition({ w / 2.f, h / 2.f });
                root->addChild(spr);
                return root;
            }
        }
        auto* fallback = createSleekPanel(w, h, fallbackFill, fallbackBorder, 242, 140, false);
        fallback->setPosition({ w / 2.f, h / 2.f });
        root->addChild(fallback);
        return root;
    }

    CCMenuItemSpriteExtra* createSpriteButton(
        std::string const& sprName,
        std::string const& text,
        float w,
        float h,
        ccColor3B textColor,
        std::function<void(CCObject*)> cb,
        ccColor3B fallbackFill = { 30, 41, 59 },
        ccColor3B fallbackBorder = { 56, 189, 248 }
    ) {
        auto* container = createSpritePanel(sprName, w, h, fallbackFill, fallbackBorder);
        container->setAnchorPoint({ 0.f, 0.f });
        if (auto* lbl = CCLabelBMFont::create(text.c_str(), "bigFont.fnt")) {
            lbl->setScale(0.35f);
            float maxW = std::max(20.f, w - 12.f);
            float curW = lbl->getScaledContentSize().width;
            if (curW > maxW && curW > 0.f) {
                lbl->setScale(lbl->getScale() * (maxW / curW));
            }
            lbl->setColor(textColor);
            lbl->setAnchorPoint({ 0.5f, 0.5f });
            lbl->setPosition({ w / 2.f, h / 2.f + 0.5f });
            container->addChild(lbl);
        }
        return CCMenuItemExt::createSpriteExtra(container, std::move(cb));
    }

    CCMenuItemSpriteExtra* createVectorButton(
        std::string const& text,
        float w,
        float h,
        ccColor3B fillColor,
        ccColor3B borderColor,
        ccColor3B textColor,
        std::function<void(CCObject*)> cb,
        GLubyte fillAlpha = 242,
        GLubyte borderAlpha = 195
    ) {
        auto* container = createSleekPanel(w, h, fillColor, borderColor, fillAlpha, borderAlpha, false);
        container->setAnchorPoint({ 0.f, 0.f });
        if (auto* lbl = CCLabelBMFont::create(text.c_str(), "bigFont.fnt")) {
            lbl->setScale(0.35f);
            float maxW = std::max(20.f, w - 12.f);
            float curW = lbl->getScaledContentSize().width;
            if (curW > maxW && curW > 0.f) {
                lbl->setScale(lbl->getScale() * (maxW / curW));
            }
            lbl->setColor(textColor);
            lbl->setAnchorPoint({ 0.5f, 0.5f });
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
        req.userAgent("VectorGD-Geode/1.5.1");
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
        req.userAgent("VectorGD-Geode/1.5.1");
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
        req.userAgent("VectorGD-Geode/1.5.1");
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
        req.userAgent("VectorGD-Geode/1.5.1");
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
        req.userAgent("VectorGD-Geode/1.5.1");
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
    CCLabelBMFont* m_tabChallengesLbl = nullptr;
    CCLabelBMFont* m_tabAccountLbl = nullptr;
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
        if (m_tabChallengesLbl) {
            m_tabChallengesLbl->setColor(showChallenges ? ccColor3B{ 255, 255, 255 } : ccColor3B{ 148, 163, 184 });
        }
        if (m_tabAccountLbl) {
            m_tabAccountLbl->setColor(!showChallenges ? ccColor3B{ 255, 255, 255 } : ccColor3B{ 148, 163, 184 });
        }
    }

    static void fitLabelWidth(CCLabelBMFont* lbl, float baseScale, float maxW) {
        if (!lbl) return;
        lbl->setScale(baseScale);
        float curW = lbl->getScaledContentSize().width;
        if (curW > maxW && curW > 0.f) {
            lbl->setScale(baseScale * (maxW / curW));
        }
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
            if (m_rouletteMetaLbl) {
                m_rouletteMetaLbl->setString("Not connected");
                fitLabelWidth(m_rouletteMetaLbl, 0.24f, 112.f);
            }
            if (m_rouletteNameLbl) {
                m_rouletteNameLbl->setString("Link account first");
                m_rouletteNameLbl->setColor({ 186, 200, 220 });
                fitLabelWidth(m_rouletteNameLbl, 0.44f, 285.f);
            }
            if (m_rouletteTargetLbl) m_rouletteTargetLbl->setString("--%");
            if (m_rouletteSubLbl) {
                m_rouletteSubLbl->setString("Account tab -> paste 8-char code");
                fitLabelWidth(m_rouletteSubLbl, 0.25f, 285.f);
            }
            if (m_dailyStreakLbl) m_dailyStreakLbl->setString("Streak: 0d");
            if (m_dailyNameLbl) {
                m_dailyNameLbl->setString("Daily Demon locked");
                fitLabelWidth(m_dailyNameLbl, 0.40f, 285.f);
            }
            if (m_dailyStatusLbl) {
                m_dailyStatusLbl->setString("OFFLINE");
                m_dailyStatusLbl->setColor({ 148, 163, 184 });
            }
            return;
        }

        if (!g_challenge.loaded) {
            if (m_rouletteMetaLbl) {
                m_rouletteMetaLbl->setString("Syncing...");
                fitLabelWidth(m_rouletteMetaLbl, 0.24f, 112.f);
            }
            if (m_rouletteNameLbl) {
                m_rouletteNameLbl->setString("Loading Roulette...");
                m_rouletteNameLbl->setColor({ 226, 232, 240 });
                fitLabelWidth(m_rouletteNameLbl, 0.44f, 285.f);
            }
            if (m_rouletteTargetLbl) m_rouletteTargetLbl->setString("...");
            if (m_rouletteSubLbl) {
                m_rouletteSubLbl->setString("Fetching vectorgd.vercel.app");
                fitLabelWidth(m_rouletteSubLbl, 0.25f, 285.f);
            }
            if (m_dailyNameLbl) {
                m_dailyNameLbl->setString("Loading Daily Demon...");
                fitLabelWidth(m_dailyNameLbl, 0.40f, 285.f);
            }
            return;
        }

        if (m_rouletteMetaLbl) {
            m_rouletteMetaLbl->setString(
                fmt::format("Done: {}  |  Skips: {}", g_challenge.roulettePassed, g_challenge.rouletteSkips).c_str()
            );
            fitLabelWidth(m_rouletteMetaLbl, 0.24f, 112.f);
        }

        if (g_challenge.hasRoulette && g_challenge.rouletteLevelId > 0) {
            if (m_rouletteNameLbl) {
                m_rouletteNameLbl->setString(truncateDisplay(g_challenge.rouletteLevelName, 26).c_str());
                m_rouletteNameLbl->setColor({ 255, 255, 255 });
                fitLabelWidth(m_rouletteNameLbl, 0.45f, 285.f);
            }
            if (m_rouletteTargetLbl) {
                m_rouletteTargetLbl->setString(fmt::format("{}%+", g_challenge.rouletteTargetPct).c_str());
                m_rouletteTargetLbl->setColor({ 103, 232, 249 });
            }
            if (m_rouletteSubLbl) {
                std::string diff = g_challenge.rouletteDifficulty.empty() ? "Demon" : g_challenge.rouletteDifficulty;
                m_rouletteSubLbl->setString(fmt::format("{}  |  ID {}", diff, g_challenge.rouletteLevelId).c_str());
                fitLabelWidth(m_rouletteSubLbl, 0.26f, 285.f);
            }
        } else {
            if (m_rouletteNameLbl) {
                m_rouletteNameLbl->setString("No active run");
                m_rouletteNameLbl->setColor({ 186, 200, 220 });
                fitLabelWidth(m_rouletteNameLbl, 0.44f, 285.f);
            }
            if (m_rouletteTargetLbl) m_rouletteTargetLbl->setString("NEW");
            if (m_rouletteSubLbl) {
                m_rouletteSubLbl->setString("Pick Tier and click New Run");
                fitLabelWidth(m_rouletteSubLbl, 0.25f, 285.f);
            }
        }

        if (m_dailyStreakLbl) {
            m_dailyStreakLbl->setString(fmt::format("Streak: {}d", g_challenge.dailyStreak).c_str());
        }

        if (g_challenge.dailyLevelId > 0) {
            if (m_dailyNameLbl) {
                m_dailyNameLbl->setString(truncateDisplay(g_challenge.dailyLevelName, 26).c_str());
                m_dailyNameLbl->setColor({ 255, 255, 255 });
                fitLabelWidth(m_dailyNameLbl, 0.40f, 285.f);
            }
            if (m_dailyStatusLbl) {
                m_dailyStatusLbl->setString(g_challenge.dailyCompleted ? "DONE" : "OPEN");
                m_dailyStatusLbl->setColor(
                    g_challenge.dailyCompleted ? ccColor3B{ 52, 211, 153 } : ccColor3B{ 251, 191, 36 }
                );
            }
        } else {
            if (m_dailyNameLbl) {
                m_dailyNameLbl->setString("Daily Demon unavailable");
                fitLabelWidth(m_dailyNameLbl, 0.40f, 285.f);
            }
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
                ? truncateDisplay(user.empty() ? "Connected" : user, 14)
                : "Offline";
            m_statusPill->setString(pill.c_str());
            m_statusPill->setColor(connected ? ccColor3B{ 110, 231, 183 } : ccColor3B{ 252, 165, 165 });
            float maxW = 94.f;
            float curW = m_statusPill->getScaledContentSize().width;
            if (curW > maxW && curW > 0.f) {
                m_statusPill->setScale(m_statusPill->getScale() * (maxW / curW));
            }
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
        req.userAgent("VectorGD-Geode/1.5.1");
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
        if (!Popup::init(440.f, 316.f)) return false;

        if (m_closeBtn) {
            m_closeBtn->setScale(0.78f);
        }

        // Replace default GD popup background with 4x UHD gradient glass theme
        if (m_bgSprite) {
            m_bgSprite->setVisible(false);
        }
        auto* windowGlass = createSpritePanel("panel_window.png"_spr, 440.f, 316.f, { 9, 13, 24 }, { 56, 189, 248 });
        windowGlass->setZOrder(-2);
        m_mainLayer->addChildAtPosition(windowGlass, Anchor::Center);

        // Sleek Branded Header Bar
        auto* headerBar = createSpritePanel("panel_header.png"_spr, 436.f, 44.f, { 15, 22, 40 }, { 59, 130, 246 });
        headerBar->setZOrder(-1);
        m_mainLayer->addChildAtPosition(headerBar, Anchor::Top, ccp(0, -24.f));

        if (auto* logoSpr = CCSprite::create("logo_mark.png"_spr)) {
            auto lsz = logoSpr->getContentSize();
            if (lsz.width > 0.f && lsz.height > 0.f) {
                logoSpr->setScaleX(22.f / lsz.width);
                logoSpr->setScaleY(22.f / lsz.height);
            }
            m_mainLayer->addChildAtPosition(logoSpr, Anchor::TopLeft, ccp(46.f, -24.f));
        } else if (auto* starIcon = CCSprite::createWithSpriteFrameName("GJ_starsIcon_001.png")) {
            starIcon->setScale(0.56f);
            starIcon->setColor({ 56, 189, 248 });
            m_mainLayer->addChildAtPosition(starIcon, Anchor::TopLeft, ccp(46.f, -24.f));
        }

        float startX = 64.f;
        auto* titleVec = CCLabelBMFont::create("VECTOR", "bigFont.fnt");
        titleVec->setScale(0.46f);
        titleVec->setAnchorPoint({ 0.f, 0.5f });
        titleVec->setColor({ 248, 250, 252 });
        m_mainLayer->addChildAtPosition(titleVec, Anchor::TopLeft, ccp(startX, -24.f));

        float gdX = startX + titleVec->getScaledContentSize().width + 1.5f;
        auto* titleGd = CCLabelBMFont::create(".GD", "bigFont.fnt");
        titleGd->setScale(0.46f);
        titleGd->setAnchorPoint({ 0.f, 0.5f });
        titleGd->setColor({ 34, 211, 238 });
        m_mainLayer->addChildAtPosition(titleGd, Anchor::TopLeft, ccp(gdX, -24.f));

        float verX = gdX + titleGd->getScaledContentSize().width + 26.f;
        auto* verBadge = createSpritePanel("pill_ver.png"_spr, 40.f, 16.f, { 12, 44, 76 }, { 56, 189, 248 });
        if (auto* verLbl = CCLabelBMFont::create("v1.5", "bigFont.fnt")) {
            verLbl->setScale(0.26f);
            verLbl->setColor({ 165, 243, 252 });
            verLbl->setPosition({ 20.f, 8.5f });
            verBadge->addChild(verLbl);
        }
        m_mainLayer->addChildAtPosition(verBadge, Anchor::TopLeft, ccp(verX, -24.f));

        // Clean Status Pill on header right (no avatar/dot square)
        auto* statusBox = createSpritePanel("pill_status.png"_spr, 110.f, 22.f, { 12, 24, 42 }, { 34, 211, 238 });
        m_mainLayer->addChildAtPosition(statusBox, Anchor::TopRight, ccp(-70.f, -24.f));

        m_statusPill = CCLabelBMFont::create("Offline", "bigFont.fnt");
        m_statusPill->setScale(0.30f);
        m_statusPill->setAnchorPoint({ 0.5f, 0.5f });
        m_statusPill->setPosition({ 55.f, 11.5f });
        statusBox->addChild(m_statusPill);

        // Bulletproof Segmented Tab Switcher (Challenges | Account & Sync)
        auto* tabTrack = createSpritePanel("tab_track.png"_spr, 408.f, 30.f, { 13, 19, 34 }, { 71, 85, 105 });
        m_mainLayer->addChildAtPosition(tabTrack, Anchor::Top, ccp(0, -64.f));

        m_tabChallengesActiveBg = createSpritePanel("tab_active.png"_spr, 200.f, 24.f, { 37, 99, 235 }, { 96, 165, 250 });
        m_mainLayer->addChildAtPosition(m_tabChallengesActiveBg, Anchor::Top, ccp(-101.f, -64.f));

        m_tabAccountActiveBg = createSpritePanel("tab_active.png"_spr, 200.f, 24.f, { 37, 99, 235 }, { 96, 165, 250 });
        m_mainLayer->addChildAtPosition(m_tabAccountActiveBg, Anchor::Top, ccp(101.f, -64.f));

        m_tabChallengesLbl = CCLabelBMFont::create("Challenges", "bigFont.fnt");
        m_tabChallengesLbl->setScale(0.34f);
        m_tabChallengesLbl->setColor({ 255, 255, 255 });
        m_mainLayer->addChildAtPosition(m_tabChallengesLbl, Anchor::Top, ccp(-101.f, -63.5f));

        m_tabAccountLbl = CCLabelBMFont::create("Account & Sync", "bigFont.fnt");
        m_tabAccountLbl->setScale(0.34f);
        m_tabAccountLbl->setColor({ 148, 163, 184 });
        m_mainLayer->addChildAtPosition(m_tabAccountLbl, Anchor::Top, ccp(101.f, -63.5f));

        auto* tabMenu = CCMenu::create();
        tabMenu->ignoreAnchorPointForPosition(false);
        tabMenu->setAnchorPoint({ 0.5f, 0.5f });
        tabMenu->setContentSize({ 408.f, 30.f });

        auto* hitLeft = CCNode::create();
        hitLeft->setContentSize({ 200.f, 26.f });
        hitLeft->setAnchorPoint({ 0.f, 0.f });
        auto* tabChalBtn = CCMenuItemExt::createSpriteExtra(
            hitLeft,
            [this](CCObject*) { this->switchTab(true); }
        );
        tabChalBtn->setPosition({ 102.f, 15.f });

        auto* hitRight = CCNode::create();
        hitRight->setContentSize({ 200.f, 26.f });
        hitRight->setAnchorPoint({ 0.f, 0.f });
        auto* tabAccBtn = CCMenuItemExt::createSpriteExtra(
            hitRight,
            [this](CCObject*) { this->switchTab(false); }
        );
        tabAccBtn->setPosition({ 306.f, 15.f });

        tabMenu->addChild(tabChalBtn);
        tabMenu->addChild(tabAccBtn);
        m_mainLayer->addChildAtPosition(tabMenu, Anchor::Top, ccp(0, -64.f));

        // ================= CHALLENGES TAB =================
        m_challengesTab = CCNode::create();
        m_challengesTab->setContentSize(m_mainLayer->getContentSize());
        m_challengesTab->setPosition({ 0.f, 0.f });
        m_mainLayer->addChild(m_challengesTab);

        // Card 1: Demon Roulette
        auto* rouletteCard = createSpritePanel("panel_card_roulette.png"_spr, 408.f, 124.f, { 15, 22, 38 }, { 56, 189, 248 });
        rouletteCard->setPosition({ 220.f, 169.f });
        m_challengesTab->addChild(rouletteCard);

        auto* rBadgeBg = createSpritePanel("pill_badge_cyan.png"_spr, 104.f, 17.f, { 14, 34, 62 }, { 59, 130, 246 });
        rBadgeBg->setPosition({ 80.f, 216.f });
        m_challengesTab->addChild(rBadgeBg);

        auto* rouletteBadge = CCLabelBMFont::create("DEMON ROULETTE", "bigFont.fnt");
        rouletteBadge->setScale(0.25f);
        rouletteBadge->setColor({ 165, 243, 252 });
        rouletteBadge->setPosition({ 52.f, 8.5f });
        rBadgeBg->addChild(rouletteBadge);

        auto* metaPillBg = createSpritePanel("pill_badge_meta.png"_spr, 124.f, 17.f, { 20, 28, 46 }, { 71, 85, 105 });
        metaPillBg->setPosition({ 351.f, 216.f });
        m_challengesTab->addChild(metaPillBg);

        m_rouletteMetaLbl = CCLabelBMFont::create("Done: 0  |  Skips: 0", "bigFont.fnt");
        m_rouletteMetaLbl->setScale(0.24f);
        m_rouletteMetaLbl->setColor({ 226, 232, 240 });
        m_rouletteMetaLbl->setPosition({ 62.f, 8.5f });
        metaPillBg->addChild(m_rouletteMetaLbl);

        m_rouletteNameLbl = CCLabelBMFont::create("Loading...", "bigFont.fnt");
        m_rouletteNameLbl->setScale(0.45f);
        m_rouletteNameLbl->setColor({ 255, 255, 255 });
        m_rouletteNameLbl->setAnchorPoint({ 0.f, 0.5f });
        m_rouletteNameLbl->setPosition({ 29.f, 190.f });
        m_challengesTab->addChild(m_rouletteNameLbl);

        m_rouletteSubLbl = CCLabelBMFont::create("Click New Run or Play", "bigFont.fnt");
        m_rouletteSubLbl->setScale(0.26f);
        m_rouletteSubLbl->setColor({ 186, 230, 253 });
        m_rouletteSubLbl->setAnchorPoint({ 0.f, 0.5f });
        m_rouletteSubLbl->setPosition({ 29.f, 167.f });
        m_challengesTab->addChild(m_rouletteSubLbl);

        auto* targetPillBg = createSpritePanel("pill_target.png"_spr, 68.f, 28.f, { 12, 38, 58 }, { 56, 189, 248 });
        targetPillBg->setPosition({ 379.f, 180.f });
        m_challengesTab->addChild(targetPillBg);

        m_rouletteTargetLbl = CCLabelBMFont::create("1%+", "bigFont.fnt");
        m_rouletteTargetLbl->setScale(0.40f);
        m_rouletteTargetLbl->setColor({ 103, 232, 249 });
        m_rouletteTargetLbl->setPosition({ 34.f, 14.5f });
        targetPillBg->addChild(m_rouletteTargetLbl);

        auto* rouletteMenu = CCMenu::create();
        rouletteMenu->ignoreAnchorPointForPosition(false);
        rouletteMenu->setAnchorPoint({ 0.5f, 0.5f });
        rouletteMenu->setContentSize({ 386.f, 30.f });
        rouletteMenu->setPosition({ 220.f, 128.f });

        auto* playRBtn = createSpriteButton(
            "btn_play.png"_spr, "Play", 80.f, 26.f, { 255, 255, 255 },
            [this](CCObject* s) { this->onPlayRouletteClicked(s); },
            { 37, 99, 235 }, { 96, 165, 250 }
        );
        auto* skipRBtn = createSpriteButton(
            "btn_skip.png"_spr, "Skip", 74.f, 26.f, { 253, 224, 71 },
            [this](CCObject* s) { this->onSkipRouletteClicked(s); },
            { 46, 30, 16 }, { 245, 158, 11 }
        );
        auto* newRBtn = createSpriteButton(
            "btn_newrun.png"_spr, "New Run", 96.f, 26.f, { 237, 233, 254 },
            [this](CCObject* s) { this->onNewRouletteClicked(s); },
            { 67, 56, 202 }, { 129, 140, 248 }
        );

        auto* presetNode = createSpritePanel("btn_tier.png"_spr, 104.f, 26.f, { 14, 30, 52 }, { 56, 189, 248 });
        presetNode->setAnchorPoint({ 0.f, 0.f });
        m_presetBtnLbl = CCLabelBMFont::create("Tier: Auto", "bigFont.fnt");
        m_presetBtnLbl->setScale(0.32f);
        m_presetBtnLbl->setColor({ 165, 243, 252 });
        m_presetBtnLbl->setPosition({ 52.f, 13.5f });
        presetNode->addChild(m_presetBtnLbl);
        auto* presetBtn = CCMenuItemExt::createSpriteExtra(
            presetNode,
            [this](CCObject* s) { this->onCyclePresetClicked(s); }
        );

        rouletteMenu->addChild(playRBtn);
        rouletteMenu->addChild(skipRBtn);
        rouletteMenu->addChild(newRBtn);
        rouletteMenu->addChild(presetBtn);
        rouletteMenu->setLayout(RowLayout::create()->setGap(8.f)->setAutoScale(false));
        rouletteMenu->updateLayout();
        m_challengesTab->addChild(rouletteMenu);
        m_challengesMenus.push_back(rouletteMenu);

        // Card 2: Daily Demon
        auto* dailyCard = createSpritePanel("panel_card_daily.png"_spr, 408.f, 88.f, { 15, 22, 38 }, { 52, 211, 153 });
        dailyCard->setPosition({ 220.f, 55.f });
        m_challengesTab->addChild(dailyCard);

        auto* dailyBadgeBg = createSpritePanel("pill_badge_amber.png"_spr, 88.f, 16.f, { 44, 28, 14 }, { 245, 158, 11 });
        dailyBadgeBg->setPosition({ 72.f, 85.f });
        m_challengesTab->addChild(dailyBadgeBg);

        auto* dailyBadge = CCLabelBMFont::create("DAILY DEMON", "bigFont.fnt");
        dailyBadge->setScale(0.24f);
        dailyBadge->setColor({ 253, 224, 71 });
        dailyBadge->setPosition({ 44.f, 8.f });
        dailyBadgeBg->addChild(dailyBadge);

        auto* streakPillBg = createSpritePanel("pill_badge_emerald.png"_spr, 86.f, 16.f, { 8, 36, 30 }, { 52, 211, 153 });
        streakPillBg->setPosition({ 370.f, 85.f });
        m_challengesTab->addChild(streakPillBg);

        m_dailyStreakLbl = CCLabelBMFont::create("Streak: 0d", "bigFont.fnt");
        m_dailyStreakLbl->setScale(0.25f);
        m_dailyStreakLbl->setColor({ 167, 243, 208 });
        m_dailyStreakLbl->setPosition({ 43.f, 8.f });
        streakPillBg->addChild(m_dailyStreakLbl);

        m_dailyNameLbl = CCLabelBMFont::create("Loading Daily...", "bigFont.fnt");
        m_dailyNameLbl->setScale(0.38f);
        m_dailyNameLbl->setColor({ 248, 250, 252 });
        m_dailyNameLbl->setAnchorPoint({ 0.f, 0.5f });
        m_dailyNameLbl->setPosition({ 29.f, 62.f });
        m_challengesTab->addChild(m_dailyNameLbl);

        auto* statusDailyBox = createSpritePanel("pill_badge_status.png"_spr, 62.f, 18.f, { 16, 32, 46 }, { 52, 211, 153 });
        statusDailyBox->setPosition({ 382.f, 62.f });
        m_challengesTab->addChild(statusDailyBox);

        m_dailyStatusLbl = CCLabelBMFont::create("OPEN", "bigFont.fnt");
        m_dailyStatusLbl->setScale(0.29f);
        m_dailyStatusLbl->setColor({ 251, 191, 36 });
        m_dailyStatusLbl->setPosition({ 31.f, 9.5f });
        statusDailyBox->addChild(m_dailyStatusLbl);

        auto* dailyMenu = CCMenu::create();
        dailyMenu->ignoreAnchorPointForPosition(false);
        dailyMenu->setAnchorPoint({ 0.5f, 0.5f });
        dailyMenu->setContentSize({ 386.f, 28.f });
        dailyMenu->setPosition({ 220.f, 31.f });

        auto* playDailyBtn = createSpriteButton(
            "btn_daily.png"_spr, "Play Daily", 126.f, 24.f, { 255, 255, 255 },
            [this](CCObject* s) { this->onPlayDailyClicked(s); },
            { 5, 150, 105 }, { 52, 211, 153 }
        );
        auto* refreshBtn = createSpriteButton(
            "btn_refresh.png"_spr, "Refresh", 106.f, 24.f, { 226, 232, 240 },
            [this](CCObject* s) { this->onRefreshChallengeClicked(s); },
            { 30, 41, 59 }, { 100, 116, 139 }
        );
        auto* openSiteBtn = createSpriteButton(
            "btn_opensite.png"_spr, "Open Site", 106.f, 24.f, { 165, 243, 252 },
            [](CCObject*) {
                geode::utils::web::openLinkInBrowser(getServerUrl());
            },
            { 14, 30, 52 }, { 56, 189, 248 }
        );
        dailyMenu->addChild(playDailyBtn);
        dailyMenu->addChild(refreshBtn);
        dailyMenu->addChild(openSiteBtn);
        dailyMenu->setLayout(RowLayout::create()->setGap(12.f)->setAutoScale(false));
        dailyMenu->updateLayout();
        m_challengesTab->addChild(dailyMenu);
        m_challengesMenus.push_back(dailyMenu);

        // ================= ACCOUNT & SYNC TAB =================
        m_accountTab = CCNode::create();
        m_accountTab->setContentSize(m_mainLayer->getContentSize());
        m_accountTab->setPosition({ 0.f, 0.f });
        m_mainLayer->addChild(m_accountTab);

        auto* accCard = createSpritePanel("panel_card_account.png"_spr, 408.f, 220.f, { 15, 22, 38 }, { 56, 189, 248 });
        accCard->setPosition({ 220.f, 121.f });
        m_accountTab->addChild(accCard);

        auto* trustPillBg = createSpritePanel("pill_trust.png"_spr, 262.f, 18.f, { 8, 36, 30 }, { 52, 211, 153 });
        trustPillBg->setPosition({ 220.f, 214.f });
        m_accountTab->addChild(trustPillBg);

        auto* trustLbl = CCLabelBMFont::create("No GD Passwords  |  Argon + Open Source", "chatFont.fnt");
        trustLbl->setScale(0.55f);
        trustLbl->setColor({ 167, 243, 208 });
        trustLbl->setPosition({ 131.f, 9.f });
        trustPillBg->addChild(trustLbl);

        m_accStatusLbl = CCLabelBMFont::create("Status: Checking...", "bigFont.fnt");
        m_accStatusLbl->setScale(0.35f);
        m_accStatusLbl->setPosition({ 220.f, 191.f });
        m_accountTab->addChild(m_accStatusLbl);

        m_urlLbl = CCLabelBMFont::create("Server: https://vectorgd.vercel.app", "chatFont.fnt");
        m_urlLbl->setScale(0.58f);
        m_urlLbl->setColor({ 148, 163, 184 });
        m_urlLbl->setPosition({ 220.f, 173.f });
        m_accountTab->addChild(m_urlLbl);

        m_codeInput = TextInput::create(230.f, "Pair Code", "bigFont.fnt");
        m_codeInput->setFilter("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-");
        m_codeInput->setMaxCharCount(16);
        m_codeInput->setLabel("8-char code from Settings");
        m_codeInput->setPosition({ 166.f, 130.f });
        m_accountTab->addChild(m_codeInput);

        auto* pasteMenu = CCMenu::create();
        pasteMenu->ignoreAnchorPointForPosition(false);
        pasteMenu->setAnchorPoint({ 0.5f, 0.5f });
        pasteMenu->setContentSize({ 94.f, 32.f });
        pasteMenu->setPosition({ 344.f, 130.f });
        auto* pasteBtn = createSpriteButton(
            "btn_paste.png"_spr, "Paste", 88.f, 30.f, { 248, 250, 252 },
            [this](CCObject*) {
                std::string clip = sanitizePairCode(geode::utils::clipboard::read());
                if (clip.empty()) {
                    Notification::create("Clipboard has no code", NotificationIcon::Warning, 2.0f)->show();
                    return;
                }
                if (m_codeInput) m_codeInput->setString(clip);
                Notification::create(fmt::format("Pasted: {}", clip), NotificationIcon::Info, 1.8f)->show();
            },
            { 30, 41, 59 }, { 96, 165, 250 }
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
        accHint->setPosition({ 220.f, 92.f });
        m_accountTab->addChild(accHint);

        auto* accActions = CCMenu::create();
        accActions->ignoreAnchorPointForPosition(false);
        accActions->setAnchorPoint({ 0.5f, 0.5f });
        accActions->setContentSize({ 374.f, 34.f });
        accActions->setPosition({ 220.f, 44.f });

        auto* connectBtn = createSpriteButton(
            "btn_connect.png"_spr, "Connect", 114.f, 30.f, { 255, 255, 255 },
            [this](CCObject* s) { this->onConnectClicked(s); },
            { 37, 99, 235 }, { 96, 165, 250 }
        );
        auto* syncBtn = createSpriteButton(
            "btn_sync.png"_spr, "Sync Save", 118.f, 30.f, { 255, 255, 255 },
            [this](CCObject* s) { this->onSyncLegacyClicked(s); },
            { 5, 150, 105 }, { 52, 211, 153 }
        );
        auto* unlinkBtn = createSpriteButton(
            "btn_unlink.png"_spr, "Unlink", 100.f, 30.f, { 254, 226, 226 },
            [this](CCObject* s) { this->onUnlinkClicked(s); },
            { 127, 29, 29 }, { 248, 113, 113 }
        );

        accActions->addChild(connectBtn);
        accActions->addChild(syncBtn);
        accActions->addChild(unlinkBtn);
        accActions->setLayout(RowLayout::create()->setGap(12.f)->setAutoScale(false));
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

        CircleButtonSprite* spr = nullptr;
        if (auto* logoSpr = CCSprite::create("logo_mark.png"_spr)) {
            spr = CircleButtonSprite::create(
                logoSpr,
                CircleBaseColor::DarkPurple,
                CircleBaseSize::MediumAlt
            );
        } else {
            spr = CircleButtonSprite::createWithSpriteFrameName(
                "GJ_starsIcon_001.png",
                1.0f,
                CircleBaseColor::Blue,
                CircleBaseSize::MediumAlt
            );
        }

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
        auto* pill = createSpritePanel("pts_badge.png"_spr, 136.f, 40.f, { 10, 15, 28 }, { 56, 189, 248 });
        pill->setPosition({ 74.f, winSize.height - 64.f });
        pill->setZOrder(25);
        pill->setID("vectorgd-pts-badge");

        auto* tagLbl = CCLabelBMFont::create("VECTOR.GD", "bigFont.fnt");
        tagLbl->setScale(0.22f);
        tagLbl->setColor({ 148, 163, 184 });
        tagLbl->setPosition({ 70.f, 30.5f });
        pill->addChild(tagLbl);

        auto* ptsLbl = CCLabelBMFont::create("Loading pts...", "bigFont.fnt");
        ptsLbl->setScale(0.32f);
        ptsLbl->setColor({ 103, 232, 249 });
        ptsLbl->setPosition({ 70.f, 18.5f });
        pill->addChild(ptsLbl);

        auto* subLbl = CCLabelBMFont::create("Checking...", "chatFont.fnt");
        subLbl->setScale(0.46f);
        subLbl->setColor({ 203, 213, 225 });
        subLbl->setPosition({ 70.f, 8.f });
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
        req.userAgent("VectorGD-Geode/1.5.1");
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
