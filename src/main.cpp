#include <Geode/Geode.hpp>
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
#include <vector>

using namespace geode::prelude;

namespace {
    struct ActiveChallengeState {
        bool loaded = false;
        bool hasRoulette = false;
        int rouletteLevelId = 0;
        std::string rouletteLevelName;
        int rouletteTargetPct = 1;
        int roulettePassed = 0;
        std::string roulettePreset;

        int dailyLevelId = 0;
        std::string dailyLevelName;
        bool dailyCompleted = false;
        int dailyStreak = 0;
    };

    // Accessed strictly on the Cocos2d main thread
    ActiveChallengeState g_challenge;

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
        req.userAgent("VectorGD-Geode/1.1.0");
        req.timeout(std::chrono::seconds(15));

        std::string endpoint = fmt::format("{}/api/geode/roulette", getServerUrl());

        async::spawn(
            req.get(endpoint),
            [onDone](web::WebResponse res) {
                bool ok = false;
                std::string msg = "Challenge check failed";
                ActiveChallengeState parsed;

                if (auto jsonRes = res.json(); jsonRes.isOk()) {
                    auto obj = jsonRes.unwrap();
                    if (res.ok() && obj["ok"].asBool().unwrapOr(false)) {
                        ok = true;
                        parsed.loaded = true;
                        parsed.hasRoulette = obj["hasRoulette"].asBool().unwrapOr(false);
                        parsed.rouletteLevelId = static_cast<int>(obj["levelId"].asInt().unwrapOr(0));
                        parsed.rouletteLevelName = obj["levelName"].asString().unwrapOr("");
                        parsed.rouletteTargetPct = static_cast<int>(obj["targetPct"].asInt().unwrapOr(1));
                        parsed.roulettePassed = static_cast<int>(obj["passedCount"].asInt().unwrapOr(0));
                        parsed.roulettePreset = obj["presetLabel"].asString().unwrapOr("");

                        parsed.dailyLevelId = static_cast<int>(obj["dailyLevelId"].asInt().unwrapOr(0));
                        parsed.dailyLevelName = obj["dailyLevelName"].asString().unwrapOr("");
                        parsed.dailyCompleted = obj["dailyCompleted"].asBool().unwrapOr(false);
                        parsed.dailyStreak = static_cast<int>(obj["dailyStreak"].asInt().unwrapOr(0));
                        msg = "Challenges updated";
                    } else {
                        msg = obj["modError"].asString().unwrapOr(
                            obj["error"].asString().unwrapOr(fmt::format("HTTP {}", res.code()))
                        );
                    }
                } else if (!res.ok()) {
                    msg = fmt::format("HTTP {}", res.code());
                }

                geode::queueInMainThread([ok, msg, parsed, onDone]() {
                    if (ok) {
                        g_challenge = parsed;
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
            { "levelId", levelId },
            { "achievedPct", achievedPct },
        });

        web::WebRequest req;
        req.header("Content-Type", "application/json");
        req.header("Authorization", fmt::format("Bearer {}", token));
        req.userAgent("VectorGD-Geode/1.1.0");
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
        req.userAgent("VectorGD-Geode/1.1.0");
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
    CCLabelBMFont* m_statusLabel = nullptr;
    CCLabelBMFont* m_urlLabel = nullptr;
    CCLabelBMFont* m_rouletteLabel = nullptr;
    CCLabelBMFont* m_dailyLabel = nullptr;
    TextInput* m_codeInput = nullptr;
    bool m_busy = false;

    void refreshChallengeLabels() {
        if (!m_rouletteLabel || !m_dailyLabel) return;
        if (getAuthToken().empty()) {
            m_rouletteLabel->setString("Roulette: Connect account first");
            m_rouletteLabel->setColor({ 160, 175, 200 });
            m_dailyLabel->setString("Daily Demon: Connect account to view");
            m_dailyLabel->setColor({ 160, 175, 200 });
            return;
        }

        if (!g_challenge.loaded) {
            m_rouletteLabel->setString("Roulette: Loading from server...");
            m_rouletteLabel->setColor({ 200, 210, 230 });
            m_dailyLabel->setString("Daily Demon: Loading...");
            m_dailyLabel->setColor({ 200, 210, 230 });
            return;
        }

        if (g_challenge.hasRoulette && g_challenge.rouletteLevelId > 0) {
            std::string rTxt = fmt::format(
                "Roulette: {} ({}%+) [Done: {}]",
                g_challenge.rouletteLevelName,
                g_challenge.rouletteTargetPct,
                g_challenge.roulettePassed
            );
            m_rouletteLabel->setString(rTxt.c_str());
            m_rouletteLabel->setColor({ 96, 165, 250 });
        } else {
            m_rouletteLabel->setString("Roulette: No active run (start on site)");
            m_rouletteLabel->setColor({ 170, 185, 210 });
        }

        if (g_challenge.dailyLevelId > 0) {
            std::string dTxt = fmt::format(
                "Daily: {} [{}] (Streak: {}d)",
                g_challenge.dailyLevelName,
                g_challenge.dailyCompleted ? "DONE" : "OPEN",
                g_challenge.dailyStreak
            );
            m_dailyLabel->setString(dTxt.c_str());
            m_dailyLabel->setColor(g_challenge.dailyCompleted ? ccColor3B{ 74, 222, 128 } : ccColor3B{ 251, 191, 36 });
        } else {
            m_dailyLabel->setString("Daily Demon: Unavailable");
            m_dailyLabel->setColor({ 170, 185, 210 });
        }
    }

    void refreshStatus() {
        if (!m_statusLabel) return;
        std::string token = getAuthToken();
        if (token.empty()) {
            m_statusLabel->setString("Status: Not connected");
            m_statusLabel->setColor({ 248, 113, 113 });
        } else {
            std::string user = getLinkedUser();
            std::string text = user.empty()
                ? "Status: Connected"
                : fmt::format("Status: Connected ({})", user);
            m_statusLabel->setString(text.c_str());
            m_statusLabel->setColor({ 74, 222, 128 });
        }
        if (m_urlLabel) {
            m_urlLabel->setString(fmt::format("Server: {}", getServerUrl()).c_str());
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
        req.userAgent("VectorGD-Geode/1.1.0");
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
                            if (popup->m_statusLabel) {
                                popup->m_statusLabel->setString("Status: Refreshing Argon token...");
                                popup->m_statusLabel->setColor({ 250, 204, 21 });
                            }
                        }
                        async::spawn(
                            argon::startAuth(account),
                            [self, code, account, serverUrl](Result<std::string> retryRes) {
                                std::string nextToken = retryRes.isOk()
                                    ? std::move(retryRes).unwrap()
                                    : std::string();
                                if (retryRes.isErr()) {
                                    log::warn("VectorGD Argon retry failed ({}), using direct pair", retryRes.unwrapErr());
                                }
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
        if (m_statusLabel) {
            m_statusLabel->setString("Status: Verifying via Argon...");
            m_statusLabel->setColor({ 250, 204, 21 });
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
                    std::string err = argonRes.unwrapErr();
                    log::warn("VectorGD Argon timed out/failed ({}), falling back to direct pair", err);
                    geode::queueInMainThread([self]() {
                        if (auto popup = self.lock()) {
                            if (popup->m_statusLabel) {
                                popup->m_statusLabel->setString("Status: Argon timeout, direct pair...");
                                popup->m_statusLabel->setColor({ 250, 204, 21 });
                            }
                        }
                    });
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
        if (m_statusLabel) {
            m_statusLabel->setString("Status: Syncing legacy save...");
            m_statusLabel->setColor({ 250, 204, 21 });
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
            Notification::create("Connect VectorGD first", NotificationIcon::Warning)->show();
            return;
        }
        if (!g_challenge.hasRoulette || g_challenge.rouletteLevelId <= 0) {
            Notification::create("Start a Demon Roulette run on VECTOR.GD first", NotificationIcon::Info, 2.5f)->show();
            return;
        }
        int targetId = g_challenge.rouletteLevelId;
        this->onClose(nullptr);
        openLevelInGD(targetId);
    }

    void onPlayDailyClicked(CCObject*) {
        if (getAuthToken().empty()) {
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
        if (getAuthToken().empty()) {
            Notification::create("Connect VectorGD first", NotificationIcon::Warning)->show();
            return;
        }
        WeakRef<VectorPopup> self(this);
        fetchActiveChallenge([self](bool ok, std::string msg) {
            if (auto popup = self.lock()) {
                popup->refreshChallengeLabels();
            }
            Notification::create(
                msg,
                ok ? NotificationIcon::Success : NotificationIcon::Warning,
                2.0f
            )->show();
        });
    }

    bool init() {
        if (!Popup::init(410.f, 295.f)) return false;

        this->setTitle("VECTOR.GD v1.1");

        m_statusLabel = CCLabelBMFont::create("Status: Checking...", "bigFont.fnt");
        m_statusLabel->setScale(0.38f);
        m_mainLayer->addChildAtPosition(m_statusLabel, Anchor::Top, ccp(0, -44));

        m_urlLabel = CCLabelBMFont::create("Server: ...", "chatFont.fnt");
        if (m_urlLabel) {
            m_urlLabel->setScale(0.60f);
            m_urlLabel->setColor({ 180, 195, 220 });
            m_mainLayer->addChildAtPosition(m_urlLabel, Anchor::Top, ccp(0, -61));
        }

        m_codeInput = TextInput::create(210.f, "Pair Code", "bigFont.fnt");
        m_codeInput->setFilter("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-");
        m_codeInput->setMaxCharCount(16);
        m_codeInput->setLabel("Enter 8-char code from Settings");
        m_mainLayer->addChildAtPosition(m_codeInput, Anchor::Center, ccp(-42, 46));

        auto pasteMenu = CCMenu::create();
        pasteMenu->setContentSize({ 80.f, 34.f });
        auto pasteBtn = CCMenuItemExt::createSpriteExtra(
            ButtonSprite::create("Paste", "goldFont.fnt", "GJ_button_04.png", 0.72f),
            [this](CCObject*) {
                std::string clip = sanitizePairCode(geode::utils::clipboard::read());
                if (clip.empty()) {
                    Notification::create("Clipboard has no code", NotificationIcon::Warning, 2.0f)->show();
                    return;
                }
                if (m_codeInput) {
                    m_codeInput->setString(clip);
                }
                Notification::create(fmt::format("Pasted: {}", clip), NotificationIcon::Info, 1.8f)->show();
            }
        );
        pasteMenu->addChild(pasteBtn);
        pasteMenu->setLayout(RowLayout::create());
        pasteMenu->updateLayout();
        m_mainLayer->addChildAtPosition(pasteMenu, Anchor::Center, ccp(112, 46));

        auto hint = CCLabelBMFont::create(
            "Site -> Settings -> Generate Code -> Connect",
            "chatFont.fnt"
        );
        if (hint) {
            hint->setScale(0.60f);
            hint->setColor({ 155, 170, 195 });
            m_mainLayer->addChildAtPosition(hint, Anchor::Center, ccp(0, 16));
        }

        m_rouletteLabel = CCLabelBMFont::create("Roulette: ...", "chatFont.fnt");
        if (m_rouletteLabel) {
            m_rouletteLabel->setScale(0.66f);
            m_mainLayer->addChildAtPosition(m_rouletteLabel, Anchor::Center, ccp(0, -10));
        }

        m_dailyLabel = CCLabelBMFont::create("Daily Demon: ...", "chatFont.fnt");
        if (m_dailyLabel) {
            m_dailyLabel->setScale(0.66f);
            m_mainLayer->addChildAtPosition(m_dailyLabel, Anchor::Center, ccp(0, -28));
        }

        auto challengeMenu = CCMenu::create();
        challengeMenu->setContentSize({ 360.f, 34.f });

        auto playRouletteBtn = CCMenuItemExt::createSpriteExtra(
            ButtonSprite::create("Play Roulette", "goldFont.fnt", "GJ_button_01.png", 0.65f),
            [this](CCObject* sender) {
                this->onPlayRouletteClicked(sender);
            }
        );
        auto playDailyBtn = CCMenuItemExt::createSpriteExtra(
            ButtonSprite::create("Play Daily", "goldFont.fnt", "GJ_button_05.png", 0.65f),
            [this](CCObject* sender) {
                this->onPlayDailyClicked(sender);
            }
        );
        auto refreshBtn = CCMenuItemExt::createSpriteExtra(
            ButtonSprite::create("Refresh", "goldFont.fnt", "GJ_button_04.png", 0.65f),
            [this](CCObject* sender) {
                this->onRefreshChallengeClicked(sender);
            }
        );

        challengeMenu->addChild(playRouletteBtn);
        challengeMenu->addChild(playDailyBtn);
        challengeMenu->addChild(refreshBtn);
        challengeMenu->setLayout(RowLayout::create()->setGap(8.f)->setAutoScale(true));
        challengeMenu->updateLayout();
        m_mainLayer->addChildAtPosition(challengeMenu, Anchor::Center, ccp(0, -58));

        auto menu = CCMenu::create();
        menu->setContentSize({ 360.f, 42.f });

        auto connectBtn = CCMenuItemExt::createSpriteExtra(
            ButtonSprite::create("Connect", "goldFont.fnt", "GJ_button_01.png", 0.80f),
            [this](CCObject* sender) {
                this->onConnectClicked(sender);
            }
        );

        auto syncBtn = CCMenuItemExt::createSpriteExtra(
            ButtonSprite::create("Sync Save", "goldFont.fnt", "GJ_button_02.png", 0.80f),
            [this](CCObject* sender) {
                this->onSyncLegacyClicked(sender);
            }
        );

        auto unlinkBtn = CCMenuItemExt::createSpriteExtra(
            ButtonSprite::create("Unlink", "goldFont.fnt", "GJ_button_06.png", 0.80f),
            [this](CCObject* sender) {
                this->onUnlinkClicked(sender);
            }
        );

        menu->addChild(connectBtn);
        menu->addChild(syncBtn);
        menu->addChild(unlinkBtn);
        menu->setLayout(RowLayout::create()->setGap(10.f)->setAutoScale(true));
        menu->updateLayout();

        m_mainLayer->addChildAtPosition(menu, Anchor::Bottom, ccp(0, 28));

        this->refreshStatus();

        if (!getAuthToken().empty()) {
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

        if (
            (isTrackableDemon(level) || isChallengeLevel)
            && !getAuthToken().empty()
            && Mod::get()->getSettingValue<bool>("auto-sync-live")
        ) {
            auto* f = m_fields.self();
            f->active = true;
            f->levelId = lvlId;
            f->levelName = std::string(level->m_levelName);
            f->creatorName = std::string(level->m_creatorName);
            f->difficulty = demonDifficultyToString(level->m_demonDifficulty);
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
