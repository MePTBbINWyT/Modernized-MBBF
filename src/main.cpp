#include "PCH.h"
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <regex>
#include <shared_mutex>
#include <spdlog/sinks/basic_file_sink.h>
#include <sstream>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace
{
    void SetupLog()
    {
        auto path = logger::log_directory();
        if (!path) {
            return;
        }

        *path /= "ModernizedMBBF.log"sv;
        auto sink = std::make_shared<spdlog::sinks::basic_file_sink_mt>(path->string(), true);

        auto log = std::make_shared<spdlog::logger>("global log"s, std::move(sink));
        log->set_level(spdlog::level::info);
        log->flush_on(spdlog::level::info);

        spdlog::set_default_logger(std::move(log));
        spdlog::set_pattern("[%H:%M:%S] [%l] %v"s);
    }

    bool IsVitalAttribute(RE::ActorValue a_av)
    {
        return a_av == RE::ActorValue::kHealth ||
               a_av == RE::ActorValue::kStamina ||
               a_av == RE::ActorValue::kMagicka;
    }

    // Форм-ID ванильного оружия «Unarmed» (кулаки), ключевого слова ActorTypeNPC и смещение MagicTarget::AddTarget
    constexpr RE::FormID kUnarmedWeaponFormID = 0x000001F4;
    constexpr RE::FormID kActorTypeNpcKeywordFormID = 0x00013794;
    constexpr std::size_t kAddTargetVFuncIndex = 0x01;

    bool IsHarmlessEnvironmentalOrItemEffect(RE::EffectSetting* a_mgef)
    {
        if (!a_mgef) {
            return false;
        }

        const auto& flags = a_mgef->data.flags;
        if (flags.any(RE::EffectSetting::EffectSettingData::Flag::kHostile)) {
            return false;
        }

        const auto arch = a_mgef->data.archetype;
        if (arch == RE::EffectArchetypes::ArchetypeID::kValueModifier ||
            arch == RE::EffectArchetypes::ArchetypeID::kPeakValueModifier ||
            arch == RE::EffectArchetypes::ArchetypeID::kDualValueModifier) {
            if (IsVitalAttribute(a_mgef->data.primaryAV) || IsVitalAttribute(a_mgef->data.secondaryAV)) {
                return false;
            }
        }

        return arch == RE::EffectArchetypes::ArchetypeID::kScript ||
               arch == RE::EffectArchetypes::ArchetypeID::kValueModifier ||
               arch == RE::EffectArchetypes::ArchetypeID::kPeakValueModifier ||
               arch == RE::EffectArchetypes::ArchetypeID::kDualValueModifier;
    }

    bool IsActorInQuestAliases(RE::TESQuest* a_quest, RE::Actor* a_actor)
    {
        if (!a_quest || !a_actor || a_actor->IsPlayerRef()) {
            return false;
        }

        for (auto* alias : a_quest->aliases) {
            if (!alias) {
                continue;
            }
            if (const auto* refAlias = skyrim_cast<RE::BGSRefAlias*>(alias)) {
                if (const auto* aliasActor = refAlias->GetActorReference(); aliasActor == a_actor) {
                    return true;
                }
            }
        }
        return false;
    }

    bool IsActorUnarmedAndNoSpell(RE::Actor* a_actor)
    {
        if (!a_actor) {
            return false;
        }
        for (bool left : { false, true }) {
            if (auto* obj = a_actor->GetEquippedObject(left)) {
                if (obj->As<RE::SpellItem>()) {
                    return false;
                }
                if (auto* weap = obj->As<RE::TESObjectWEAP>(); weap && !weap->IsHandToHandMelee()) {
                    return false;
                }
            }
        }
        return true;
    }

    class UniversalBrawlGuard :
        public RE::BSTEventSink<RE::TESCombatEvent>,
        public RE::BSTEventSink<RE::TESHitEvent>,
        public RE::BSTEventSink<RE::TESQuestStageEvent>
    {
    public:
        struct BrawlEntry
        {
            std::string name;
            RE::TESQuest* quest{ nullptr };
            RE::TESFaction* faction{ nullptr };
            std::uint16_t minStage{ 0 };
            std::uint16_t maxStage{ 0xFFFF };
            bool strictPlayerAlias{ false };
            bool pacifyTeammates{ true };
            bool dynamicNoHit{ true };
            mutable std::atomic<std::uint16_t> eventStage{ 0 };
            mutable std::atomic<bool> hasEventStage{ false };

            BrawlEntry() = default;
            BrawlEntry(
                std::string a_name,
                RE::TESQuest* a_quest,
                RE::TESFaction* a_faction,
                std::uint16_t a_minStage,
                std::uint16_t a_maxStage,
                bool a_strictPlayerAlias,
                bool a_pacifyTeammates,
                bool a_dynamicNoHit = true) :
                name(std::move(a_name)),
                quest(a_quest),
                faction(a_faction),
                minStage(a_minStage),
                maxStage(a_maxStage),
                strictPlayerAlias(a_strictPlayerAlias),
                pacifyTeammates(a_pacifyTeammates),
                dynamicNoHit(a_dynamicNoHit)
            {}

            BrawlEntry(BrawlEntry&& a_other) noexcept :
                name(std::move(a_other.name)),
                quest(a_other.quest),
                faction(a_other.faction),
                minStage(a_other.minStage),
                maxStage(a_other.maxStage),
                strictPlayerAlias(a_other.strictPlayerAlias),
                pacifyTeammates(a_other.pacifyTeammates),
                dynamicNoHit(a_other.dynamicNoHit),
                eventStage(a_other.eventStage.load()),
                hasEventStage(a_other.hasEventStage.load())
            {}

            std::uint16_t GetEffectiveStage() const
            {
                if (hasEventStage.load(std::memory_order_acquire)) {
                    return eventStage.load(std::memory_order_acquire);
                }
                return quest ? quest->GetCurrentStageID() : 0;
            }
        };

        struct HarmlessExplosion
        {
            RE::BGSExplosion* explosion{ nullptr };
            float originalRadius{ 0.0f };
        };

        static UniversalBrawlGuard* GetSingleton()
        {
            static UniversalBrawlGuard singleton;
            return &singleton;
        }

        void OnPostLoadGame()
        {
            RefreshActiveProtections();
        }

        void ResetProtections()
        {
            ++protectionGen_;
            hasActiveProtections_.store(false, std::memory_order_release);

            for (const auto& entry : entries_) {
                entry.hasEventStage.store(false, std::memory_order_release);
                entry.eventStage.store(0, std::memory_order_release);
            }

            {
                std::unique_lock lock(autoDetectedMutex_);
                autoDetectedOpponents_.clear();
            }

            if (magicProtectionActive_.exchange(false)) {
                for (auto* mgef : patchedEffects_) {
                    if (mgef) {
                        mgef->data.flags.reset(RE::EffectSetting::EffectSettingData::Flag::kNoHitEvent);
                    }
                }
            }

            if (explosionsSuppressed_.exchange(false)) {
                for (const auto& item : harmlessExplosions_) {
                    if (item.explosion) {
                        item.explosion->data.radius = item.originalRadius;
                    }
                }
            }
        }

        void Init(std::vector<RE::EffectSetting*>&& a_patchableEffects)
        {
            patchedEffects_ = std::move(a_patchableEffects);
            std::sort(patchedEffects_.begin(), patchedEffects_.end());

            auto* dataHandler = RE::TESDataHandler::GetSingleton();
            if (!dataHandler) {
                return;
            }

            actorTypeNpcKeyword_ = dataHandler->LookupForm<RE::BGSKeyword>(kActorTypeNpcKeywordFormID, "Skyrim.esm");

            auto registerEntry = [&](
                std::string_view a_label,
                std::string_view a_mod,
                RE::FormID a_questID,
                RE::FormID a_factionID,
                bool a_optional = false,
                std::uint16_t a_minStage = 0,
                std::uint16_t a_maxStage = 0xFFFF,
                bool a_strictPlayerAlias = false,
                bool a_pacifyTeammates = true,
                bool a_dynamicNoHit = true) {
                if (!dataHandler->LookupModByName(a_mod)) {
                    if (!a_optional) {
                        logger::warn("Brawl profile '{}' skipped: mod '{}' not loaded.", a_label, a_mod);
                    }
                    return;
                }
                auto* quest = dataHandler->LookupForm<RE::TESQuest>(a_questID, a_mod);
                RE::TESFaction* faction = nullptr;
                if (a_factionID != 0) {
                    faction = dataHandler->LookupForm<RE::TESFaction>(a_factionID, a_mod);
                }

                if (!quest || (a_factionID != 0 && !faction)) {
                    logger::warn("Brawl profile '{}' failed lookup in '{}' (Quest [{:06X}]={}, Faction [{:06X}]={}).",
                        a_label, a_mod, a_questID, quest != nullptr, a_factionID, faction != nullptr);
                    return;
                }

                entries_.emplace_back(
                    std::string(a_label),
                    quest,
                    faction,
                    a_minStage,
                    a_maxStage,
                    a_strictPlayerAlias,
                    a_pacifyTeammates,
                    a_dynamicNoHit
                );

                if (faction) {
                    logger::info("Registered brawl profile '{}' (Quest [{:08X}], Faction [{:08X}], pacify={}, noHit={}).",
                        a_label, quest->GetFormID(), faction->GetFormID(), a_pacifyTeammates, a_dynamicNoHit);
                } else {
                    logger::info("Registered brawl profile '{}' (Quest [{:08X}], Mode: Quest Aliases, pacify={}, noHit={}).",
                        a_label, quest->GetFormID(), a_pacifyTeammates, a_dynamicNoHit);
                }
            };

            // Встроенные ванильные дуэли с участием игрока
            registerEntry("Vanilla Tavern Brawl", "Skyrim.esm", 0x00047AE6, 0x0004CFA6, false, 10, 99, false, true, true);          // DGIntimidateQuest
            registerEntry("Companions Vilkas Training", "Skyrim.esm", 0x000A3EBC, 0x000A3EBD, false, 10, 199, false, false, false); // C00VilkasTrainingQuest: только тихий AddTarget-хук без вмешательства в ИИ
            registerEntry("Companions Single Combat", "Skyrim.esm", 0x000880EB, 0x000880EC, false, 10, 99, false, true, true);      // CompanionsSingleCombatQuest
            registerEntry("Blades Sky Haven Sparring", "Skyrim.esm", 0x001092D3, 0x00072834, false, 10, 199, false, true, true);    // MQSkyHavenSparring
            // Ванильные квестовые сцены с проверкой OnHit, где НЕ нужно тормозить спутников
            registerEntry("Companions Jorrvaskr Fight", "Skyrim.esm", 0x000BC0BD, 0x00000000, false, 1, 99, false, false, false);   // C00JorrvaskrFight
            registerEntry("Windhelm Calixto Pursuit", "Skyrim.esm", 0x0001F7A3, 0x00000000, false, 110, 149, false, false, false);  // MS11
            registerEntry("Windhelm Calixto Shadow", "Skyrim.esm", 0x00020556, 0x00000000, false, 10, 19, false, false, false);     // MS11b
            // Модовые дуэли со сломанным фильтром на PlayerAlias
            registerEntry("Falskaar Gabriel Brawl", "Falskaar.esm", 0x0018FF7E, 0x0018FF80, true, 10, 99, true, true, true);        // FalskaarBrawlQuest
            // Загрузка дополнительных пользовательских профилей из Data/SKSE/Plugins/ModernizedMBBF.json
            LoadCustomProfilesFromJson(registerEntry);

            for (auto* expl : dataHandler->GetFormArray<RE::BGSExplosion>()) {
                if (expl && expl->data.damage <= 0.0f && expl->data.force <= 0.0f && expl->data.radius > 0.0f) {
                    harmlessExplosions_.push_back(HarmlessExplosion{ expl, expl->data.radius });
                }
            }

            if (auto* holder = RE::ScriptEventSourceHolder::GetSingleton()) {
                holder->AddEventSink<RE::TESCombatEvent>(this);
                holder->AddEventSink<RE::TESHitEvent>(this);
                holder->AddEventSink<RE::TESQuestStageEvent>(this);
            }

            InstallAddTargetHook();
            logger::info("UniversalBrawlGuard active (v1.0.2): {} profile(s), {} dynamic MagicEffect(s), {} harmless explosion(s).",
                entries_.size(), patchedEffects_.size(), harmlessExplosions_.size());
        }

        RE::BSEventNotifyControl ProcessEvent(
            const RE::TESQuestStageEvent* a_event,
            RE::BSTEventSource<RE::TESQuestStageEvent>*) override
        {
            if (!a_event) {
                return RE::BSEventNotifyControl::kContinue;
            }

            for (const auto& entry : entries_) {
                if (entry.quest && entry.quest->GetFormID() == a_event->formID) {
                    entry.eventStage.store(a_event->stage, std::memory_order_release);
                    entry.hasEventStage.store(true, std::memory_order_release);
                    RefreshActiveProtections();
                    break;
                }
            }

            return RE::BSEventNotifyControl::kContinue;
        }

        RE::BSEventNotifyControl ProcessEvent(
            const RE::TESCombatEvent* a_event,
            RE::BSTEventSource<RE::TESCombatEvent>*) override
        {
            if (!a_event) {
                return RE::BSEventNotifyControl::kContinue;
            }

            auto* actor = a_event->actor ? a_event->actor.get()->As<RE::Actor>() : nullptr;
            auto* target = a_event->targetActor ? a_event->targetActor.get()->As<RE::Actor>() : nullptr;
            if (actor && target) {
                if (FindActiveBrawl(actor) != nullptr) {
                    RefreshActiveProtections();
                } else if (a_event->newState == RE::ACTOR_COMBAT_STATE::kNone && !actor->IsPlayerRef()) {
                    bool erased = false;
                    {
                        std::unique_lock lock(autoDetectedMutex_);
                        erased = autoDetectedOpponents_.erase(actor->GetFormID()) > 0;
                    }
                    if (erased) {
                        RefreshActiveProtections();
                    }
                }

                if (a_event->newState == RE::ACTOR_COMBAT_STATE::kCombat && actor->IsPlayerTeammate() &&
                    FindActiveBrawl(actor) == nullptr) {
                    if (ShouldPacifyAgainstTarget(target)) {
                        QueuePacifyCompanions();
                    }
                }
            }

            return RE::BSEventNotifyControl::kContinue;
        }

        RE::BSEventNotifyControl ProcessEvent(
            const RE::TESHitEvent* a_event,
            RE::BSTEventSource<RE::TESHitEvent>*) override
        {
            if (!a_event) {
                return RE::BSEventNotifyControl::kContinue;
            }

            auto* aggressor = a_event->cause ? a_event->cause->As<RE::Actor>() : nullptr;
            auto* target = a_event->target ? a_event->target->As<RE::Actor>() : nullptr;
            auto* srcForm = a_event->source != 0 ? RE::TESForm::LookupByID(a_event->source) : nullptr;
            auto* weap = srcForm ? srcForm->As<RE::TESObjectWEAP>() : nullptr;
            const bool isUnarmedHit = (a_event->source == 0 || a_event->source == kUnarmedWeaponFormID || (weap && weap->IsHandToHandMelee()));

            if (autoDetectEnabled_.load(std::memory_order_acquire) && aggressor && target && isUnarmedHit) {
                RE::Actor* npcOpponent = nullptr;
                if (aggressor->IsPlayerRef() && !target->IsPlayerRef()) {
                    npcOpponent = target;
                } else if (target->IsPlayerRef() && !aggressor->IsPlayerRef()) {
                    npcOpponent = aggressor;
                }
                if (npcOpponent && !IsRegisteredBrawlActor(npcOpponent)) {
                    auto* player = RE::PlayerCharacter::GetSingleton();
                    if (IsLikelyUnregisteredPlayerBrawl(player, npcOpponent)) {
                        bool inserted = false;
                        {
                            std::unique_lock lock(autoDetectedMutex_);
                            inserted = autoDetectedOpponents_.emplace(npcOpponent->GetFormID(), std::chrono::steady_clock::now()).second;
                        }
                        if (inserted) {
                            RefreshActiveProtections();
                        }
                    }
                }
            }

            if (aggressor && target && aggressor->IsPlayerTeammate() &&
                FindActiveBrawl(aggressor) == nullptr && ShouldPacifyAgainstTarget(target)) {
                QueuePacifyCompanions();
            }

            return RE::BSEventNotifyControl::kContinue;
        }

    private:
        template <typename RegisterFn>
        void LoadCustomProfilesFromJson(RegisterFn&& a_registerEntry)
        {
            const std::filesystem::path jsonPath{ "Data/SKSE/Plugins/ModernizedMBBF.json" };
            std::error_code ec;
            if (!std::filesystem::exists(jsonPath, ec)) {
                return;
            }

            std::ifstream file(jsonPath);
            if (!file.is_open()) {
                return;
            }

            std::stringstream buffer;
            buffer << file.rdbuf();
            const std::string content = buffer.str();

            const std::regex objRegex(R"(\{[^{}]*\})");

            auto extractStr = [](const std::string& block, const std::string& key, const std::string& defVal) -> std::string {
                std::regex re("\"" + key + "\"\\s*:\\s*\"([^\"]*)\"");
                std::smatch m;
                return std::regex_search(block, m, re) ? m[1].str() : defVal;
            };
            auto extractHex = [&](const std::string& block, const std::string& key) -> RE::FormID {
                const auto s = extractStr(block, key, "");
                if (s.empty()) {
                    return 0;
                }
                try {
                    return static_cast<RE::FormID>(std::stoul(s, nullptr, 16));
                } catch (...) {
                    return 0;
                }
            };
            auto extractInt = [](const std::string& block, const std::string& key, int defVal) -> int {
                std::regex re("\"" + key + "\"\\s*:\\s*(-?\\d+)");
                std::smatch m;
                if (!std::regex_search(block, m, re)) {
                    return defVal;
                }
                try {
                    return std::stoi(m[1].str());
                } catch (...) {
                    return defVal;
                }
            };
            auto extractBool = [](const std::string& block, const std::string& key, bool defVal) -> bool {
                std::regex re("\"" + key + "\"\\s*:\\s*(true|false)");
                std::smatch m;
                return std::regex_search(block, m, re) ? (m[1].str() == "true") : defVal;
            };

            autoDetectEnabled_.store(extractBool(content, "autoDetectBrawls", true), std::memory_order_release);
            if (!autoDetectEnabled_.load(std::memory_order_acquire)) {
                logger::info("Auto-detect of unregistered brawls is disabled in ModernizedMBBF.json.");
            }

            std::size_t loadedCount = 0;
            for (std::sregex_iterator it(content.begin(), content.end(), objRegex), end; it != end; ++it) {
                const std::string block = it->str();
                const auto plugin = extractStr(block, "plugin", "");
                const auto questID = extractHex(block, "questFormID");
                if (plugin.empty() || questID == 0) {
                    continue;
                }
                const auto name = extractStr(block, "name", "Custom Brawl");
                const auto factionID = extractHex(block, "factionFormID");
                const auto minStage = static_cast<std::uint16_t>(extractInt(block, "minStage", 1));
                const auto maxStage = static_cast<std::uint16_t>(extractInt(block, "maxStage", 99));
                const bool strictPlayerAlias = extractBool(block, "strictPlayerAlias", false);
                const bool pacifyTeammates = extractBool(block, "pacifyTeammates", true);
                const bool dynamicNoHit = extractBool(block, "dynamicNoHit", true);
                a_registerEntry(name, plugin, questID, factionID, true, minStage, maxStage, strictPlayerAlias, pacifyTeammates, dynamicNoHit);
                ++loadedCount;
            }

            if (loadedCount > 0) {
                logger::info("Loaded {} custom profile(s) from ModernizedMBBF.json.", loadedCount);
            }
        }

        bool IsRegisteredBrawlActor(RE::Actor* a_actor) const
        {
            if (!a_actor) {
                return false;
            }
            for (const auto& entry : entries_) {
                if (!entry.quest) {
                    continue;
                }
                if (entry.faction) {
                    if (a_actor->IsInFaction(entry.faction)) {
                        return true;
                    }
                } else if (IsActorInQuestAliases(entry.quest, a_actor)) {
                    return true;
                }
            }
            return false;
        }

        bool IsLikelyUnregisteredPlayerBrawl(RE::PlayerCharacter* a_player, RE::Actor* a_npc) const
        {
            if (!a_player || !a_npc || a_npc->IsGuard() || a_npc->IsPlayerTeammate() || a_npc->IsDead()) {
                return false;
            }
            const bool isHumanoid = actorTypeNpcKeyword_
                ? a_npc->HasKeyword(actorTypeNpcKeyword_)
                : a_npc->HasKeywordString("ActorTypeNPC");
            if (!isHumanoid) {
                return false;
            }
            if (auto* avOwner = a_npc->AsActorValueOwner()) {
                if (avOwner->GetActorValue(RE::ActorValue::kAggression) >= 2.0f) {
                    return false;
                }
            }
            return IsActorUnarmedAndNoSpell(a_player) && IsActorUnarmedAndNoSpell(a_npc);
        }

        bool HasLiveAutoOpponents() const
        {
            const auto now = std::chrono::steady_clock::now();
            std::shared_lock lock(autoDetectedMutex_);
            for (const auto& [id, addedAt] : autoDetectedOpponents_) {
                if (auto* npc = RE::TESForm::LookupByID<RE::Actor>(id); npc && !npc->IsDead()) {
                    if (npc->IsInCombat() || (now - addedAt < std::chrono::seconds(2))) {
                        return true;
                    }
                }
            }
            return false;
        }

        bool IsProtectedBrawlParticipant(RE::Actor* a_actor) const
        {
            if (!a_actor) {
                return false;
            }
            if (FindActiveBrawl(a_actor) != nullptr) {
                return true;
            }
            const auto now = std::chrono::steady_clock::now();
            std::shared_lock lock(autoDetectedMutex_);
            if (!autoDetectedOpponents_.empty()) {
                if (a_actor->IsPlayerRef()) {
                    for (const auto& [id, addedAt] : autoDetectedOpponents_) {
                        if (auto* npc = RE::TESForm::LookupByID<RE::Actor>(id); npc && !npc->IsDead()) {
                            if (npc->IsInCombat() || (now - addedAt < std::chrono::seconds(2))) {
                                return true;
                            }
                        }
                    }
                } else if (auto it = autoDetectedOpponents_.find(a_actor->GetFormID()); it != autoDetectedOpponents_.end()) {
                    return !a_actor->IsDead() && (a_actor->IsInCombat() || (now - it->second < std::chrono::seconds(2)));
                }
            }
            return false;
        }

        bool ShouldPacifyAgainstTarget(RE::Actor* a_target) const
        {
            if (!a_target) {
                return false;
            }
            if (const auto* brawl = FindActiveBrawl(a_target)) {
                return brawl->pacifyTeammates;
            }
            const auto now = std::chrono::steady_clock::now();
            std::shared_lock lock(autoDetectedMutex_);
            if (!autoDetectedOpponents_.empty()) {
                if (a_target->IsPlayerRef()) {
                    for (const auto& [id, addedAt] : autoDetectedOpponents_) {
                        if (auto* npc = RE::TESForm::LookupByID<RE::Actor>(id); npc && !npc->IsDead()) {
                            if (npc->IsInCombat() || (now - addedAt < std::chrono::seconds(2))) {
                                return true;
                            }
                        }
                    }
                } else if (auto it = autoDetectedOpponents_.find(a_target->GetFormID()); it != autoDetectedOpponents_.end()) {
                    return !a_target->IsDead() && (a_target->IsInCombat() || (now - it->second < std::chrono::seconds(2)));
                }
            }
            return false;
        }

        bool HasAnyActiveBrawlOrAuto() const
        {
            for (const auto& entry : entries_) {
                if (entry.quest && (entry.quest->IsRunning() || entry.hasEventStage.load(std::memory_order_acquire))) {
                    const auto stage = entry.GetEffectiveStage();
                    if (stage >= entry.minStage && stage <= entry.maxStage) {
                        return true;
                    }
                }
            }
            return HasLiveAutoOpponents();
        }

        void RefreshActiveProtections()
        {
            const auto now = std::chrono::steady_clock::now();
            {
                std::unique_lock lock(autoDetectedMutex_);
                for (auto it = autoDetectedOpponents_.begin(); it != autoDetectedOpponents_.end();) {
                    auto* npc = RE::TESForm::LookupByID<RE::Actor>(it->first);
                    if (!npc || npc->IsDead()) {
                        it = autoDetectedOpponents_.erase(it);
                    } else if (npc->IsInCombat()) {
                        it->second = now;
                        ++it;
                    } else if (now - it->second >= std::chrono::seconds(2)) {
                        it = autoDetectedOpponents_.erase(it);
                    } else {
                        ++it;
                    }
                }
            }

            const bool anyActive = HasAnyActiveBrawlOrAuto();
            hasActiveProtections_.store(anyActive, std::memory_order_release);

            auto* player = RE::PlayerCharacter::GetSingleton();
            const auto* playerBrawl = FindActiveBrawl(player);
            const bool hasAutoOpponents = HasLiveAutoOpponents();
            const bool shouldProtectMagic = (playerBrawl != nullptr && playerBrawl->dynamicNoHit) || hasAutoOpponents;
            const bool shouldSuppressExplosions = (playerBrawl != nullptr && playerBrawl->strictPlayerAlias);

            const bool magicChanged = (magicProtectionActive_.exchange(shouldProtectMagic) != shouldProtectMagic);
            const bool explChanged = (explosionsSuppressed_.exchange(shouldSuppressExplosions) != shouldSuppressExplosions);
            if (!magicChanged && !explChanged) {
                return;
            }

            const auto gen = protectionGen_.load();
            if (auto* tasks = SKSE::GetTaskInterface()) {
                tasks->AddTask([this, gen, magicChanged, shouldProtectMagic, explChanged, shouldSuppressExplosions]() {
                    if (protectionGen_.load() != gen) {
                        return;
                    }
                    if (magicChanged) {
                        for (auto* mgef : patchedEffects_) {
                            if (mgef) {
                                if (shouldProtectMagic) {
                                    mgef->data.flags.set(RE::EffectSetting::EffectSettingData::Flag::kNoHitEvent);
                                } else {
                                    mgef->data.flags.reset(RE::EffectSetting::EffectSettingData::Flag::kNoHitEvent);
                                }
                            }
                        }
                    }
                    if (explChanged) {
                        for (const auto& item : harmlessExplosions_) {
                            if (item.explosion) {
                                item.explosion->data.radius = shouldSuppressExplosions ? 0.0f : item.originalRadius;
                            }
                        }
                    }
                });
            }
        }

        const BrawlEntry* FindActiveBrawl(RE::Actor* a_actor) const
        {
            if (!a_actor) {
                return nullptr;
            }
            for (const auto& entry : entries_) {
                if (entry.quest && (entry.quest->IsRunning() || entry.hasEventStage.load(std::memory_order_acquire))) {
                    const auto stage = entry.GetEffectiveStage();
                    if (stage >= entry.minStage && stage <= entry.maxStage) {
                        if (entry.faction) {
                            if (a_actor->IsInFaction(entry.faction)) {
                                return &entry;
                            }
                        } else if (IsActorInQuestAliases(entry.quest, a_actor)) {
                            return &entry;
                        }
                    }
                }
            }
            return nullptr;
        }

        void QueuePacifyCompanions()
        {
            bool expected = false;
            if (!pacifyQueued_.compare_exchange_strong(expected, true)) {
                return;
            }

            if (auto* tasks = SKSE::GetTaskInterface()) {
                tasks->AddTask([this]() {
                    pacifyQueued_.store(false);
                    if (auto* processLists = RE::ProcessLists::GetSingleton()) {
                        for (auto& handle : processLists->highActorHandles) {
                            if (auto actor = handle.get()) {
                                if (actor->IsPlayerTeammate() && actor->IsInCombat() && FindActiveBrawl(actor.get()) == nullptr) {
                                    auto combatTarget = actor->GetActorRuntimeData().currentCombatTarget.get();
                                    if (combatTarget && ShouldPacifyAgainstTarget(combatTarget.get())) {
                                        if (actor->IsWeaponDrawn()) {
                                            actor->DrawWeaponMagicHands(false);
                                        }
                                        // Не вызываем StopAlarmOnActor(), чтобы не сбивать AI-пакеты самого дуэлянта
                                        actor->StopCombat();
                                    }
                                }
                            }
                        }
                    }
                });
            } else {
                pacifyQueued_.store(false);
            }
        }

        static bool HandleAddTarget(RE::MagicTarget* a_this, RE::MagicTarget::AddTargetData& a_data)
        {
            auto* self = GetSingleton();
            if (!self->hasActiveProtections_.load(std::memory_order_acquire)) {
                return true;
            }

            if (a_data.effect && a_data.effect->baseEffect) {
                if (auto* ref = a_this ? a_this->GetTargetStatsObject() : nullptr) {
                    if (auto* targetActor = ref->As<RE::Actor>()) {
                        const auto* activeBrawl = self->FindActiveBrawl(targetActor);
                        const bool isAutoBrawl = !activeBrawl && self->IsProtectedBrawlParticipant(targetActor);
                        if (activeBrawl || isAutoBrawl) {
                            auto* mgef = a_data.effect->baseEffect;
                            auto* casterActor = a_data.caster ? a_data.caster->As<RE::Actor>() : nullptr;
                            auto* player = RE::PlayerCharacter::GetSingleton();
                            const bool isSelfCast = casterActor && casterActor == targetActor;
                            const bool strictAlias = activeBrawl ? activeBrawl->strictPlayerAlias : false;

                            if (!strictAlias && (casterActor == nullptr || isSelfCast)) {
                                return true;
                            }

                            const bool fromPlayerOrTeam = casterActor && (casterActor == player || casterActor->IsPlayerTeammate());
                            const bool fromBrawlParticipant =
                                fromPlayerOrTeam ||
                                isSelfCast ||
                                (casterActor && self->IsProtectedBrawlParticipant(casterActor));

                            const bool hasNoHitFlag = mgef->data.flags.any(RE::EffectSetting::EffectSettingData::Flag::kNoHitEvent);
                            const bool isInDynamicList = std::binary_search(self->patchedEffects_.begin(), self->patchedEffects_.end(), mgef);

                            const bool blockNoHit = strictAlias
                                ? ((hasNoHitFlag || isInDynamicList) && (fromBrawlParticipant || casterActor == nullptr))
                                : (!hasNoHitFlag && isInDynamicList && fromBrawlParticipant);

                            const bool isEnvNonLethal =
                                strictAlias &&
                                casterActor == nullptr &&
                                !IsVitalAttribute(mgef->data.primaryAV) &&
                                !IsVitalAttribute(mgef->data.secondaryAV);

                            const bool blockHarmlessPhysics =
                                isEnvNonLethal ||
                                (fromBrawlParticipant && IsHarmlessEnvironmentalOrItemEffect(mgef));

                            if (blockNoHit || blockHarmlessPhysics) {
                                return false;
                            }
                        }
                    }
                }
            }
            return true;
        }

        static bool Thunk_CharacterAddTarget(RE::MagicTarget* a_this, RE::MagicTarget::AddTargetData& a_data)
        {
            if (!HandleAddTarget(a_this, a_data)) {
                return false;
            }
            return funcChar_(a_this, a_data);
        }

        static bool Thunk_PlayerAddTarget(RE::MagicTarget* a_this, RE::MagicTarget::AddTargetData& a_data)
        {
            if (!HandleAddTarget(a_this, a_data)) {
                return false;
            }
            return funcPlayer_(a_this, a_data);
        }

        static void InstallAddTargetHook()
        {
            REL::Relocation<std::uintptr_t> vtblChar{ RE::VTABLE_Character[4] };
            funcChar_ = vtblChar.write_vfunc(kAddTargetVFuncIndex, Thunk_CharacterAddTarget);

            REL::Relocation<std::uintptr_t> vtblPlayer{ RE::VTABLE_PlayerCharacter[4] };
            funcPlayer_ = vtblPlayer.write_vfunc(kAddTargetVFuncIndex, Thunk_PlayerAddTarget);
        }

        static inline REL::Relocation<decltype(Thunk_CharacterAddTarget)> funcChar_;
        static inline REL::Relocation<decltype(Thunk_PlayerAddTarget)> funcPlayer_;
        RE::BGSKeyword* actorTypeNpcKeyword_{ nullptr };
        std::vector<BrawlEntry> entries_;
        std::vector<RE::EffectSetting*> patchedEffects_;
        std::vector<HarmlessExplosion> harmlessExplosions_;
        std::atomic<bool> autoDetectEnabled_{ true };
        mutable std::shared_mutex autoDetectedMutex_;
        std::unordered_map<RE::FormID, std::chrono::steady_clock::time_point> autoDetectedOpponents_;
        std::atomic<bool> pacifyQueued_{ false };
        std::atomic<bool> hasActiveProtections_{ false };
        std::atomic<bool> magicProtectionActive_{ false };
        std::atomic<bool> explosionsSuppressed_{ false };
        std::atomic<std::uint64_t> protectionGen_{ 0 };
    };

    void PatchMagicEffects()
    {
        auto* dataHandler = RE::TESDataHandler::GetSingleton();
        if (!dataHandler) {
            logger::error("TESDataHandler not found!");
            return;
        }

        std::unordered_set<RE::EffectSetting*> uniqueEffects;
        std::vector<RE::EffectSetting*> patchableEffects;
        std::size_t cloakScriptCount = 0;
        std::size_t abilityCount = 0;
        std::size_t perkSpellCount = 0;

        auto collectEffect = [&](RE::EffectSetting* a_mgef, std::size_t& a_counter) {
            if (!a_mgef) {
                return;
            }
            const auto& flags = a_mgef->data.flags;
            if (flags.any(RE::EffectSetting::EffectSettingData::Flag::kNoHitEvent) ||
                flags.any(RE::EffectSetting::EffectSettingData::Flag::kHostile) ||
                flags.any(RE::EffectSetting::EffectSettingData::Flag::kDetrimental)) {
                return;
            }
            if (uniqueEffects.insert(a_mgef).second) {
                patchableEffects.push_back(a_mgef);
                ++a_counter;
            }
        };

        auto collectSpellEffects = [&](RE::SpellItem* a_spell, std::size_t& a_counter) {
            if (!a_spell) {
                return;
            }
            for (auto* effect : a_spell->effects) {
                if (effect && effect->baseEffect) {
                    collectEffect(effect->baseEffect, a_counter);
                }
            }
        };

        // Проход 1: невраждебные плащи, скриптовые ауры и пустые триггеры
        for (auto* mgef : dataHandler->GetFormArray<RE::EffectSetting>()) {
            if (!mgef) {
                continue;
            }
            const auto archetype = mgef->data.archetype;
            const bool isCloakOrScript =
                archetype == RE::EffectArchetypes::ArchetypeID::kCloak ||
                archetype == RE::EffectArchetypes::ArchetypeID::kScript;
            const bool isDummyTrigger =
                (archetype == RE::EffectArchetypes::ArchetypeID::kValueModifier ||
                 archetype == RE::EffectArchetypes::ArchetypeID::kPeakValueModifier) &&
                mgef->data.primaryAV == RE::ActorValue::kNone &&
                mgef->data.baseCost == 0.0f;
            if (isCloakOrScript || isDummyTrigger) {
                collectEffect(mgef, cloakScriptCount);
            }
        }

        // Проход 2: пассивные способности (когти каджита, перки перчаток, расовые пассивки, камни)
        for (auto* spell : dataHandler->GetFormArray<RE::SpellItem>()) {
            if (spell && spell->GetSpellType() == RE::MagicSystem::SpellType::kAbility) {
                collectSpellEffects(spell, abilityCount);
            }
        }

        // Проход 3: заклинания, накладываемые перками (Apply Combat Hit Spell / Apply Bash Spell и др.)
        for (auto* perk : dataHandler->GetFormArray<RE::BGSPerk>()) {
            if (!perk) {
                continue;
            }
            for (auto* entry : perk->perkEntries) {
                if (!entry || entry->GetType() != RE::PERK_ENTRY_TYPE::kEntryPoint) {
                    continue;
                }
                auto* ep = static_cast<RE::BGSEntryPointPerkEntry*>(entry);
                if (auto* spellData = skyrim_cast<RE::BGSEntryPointFunctionDataSpellItem*>(ep->functionData)) {
                    collectSpellEffects(spellData->spell, perkSpellCount);
                }
            }
        }

        logger::info("ModernizedMBBF: indexed {} dynamic MagicEffects (cloaks/scripts: {}, abilities: {}, perk spells: {}).",
            patchableEffects.size(),
            cloakScriptCount,
            abilityCount,
            perkSpellCount);

        UniversalBrawlGuard::GetSingleton()->Init(std::move(patchableEffects));
    }

    void OnMessage(SKSE::MessagingInterface::Message* a_msg)
    {
        if (!a_msg) {
            return;
        }
        if (a_msg->type == SKSE::MessagingInterface::kDataLoaded) {
            PatchMagicEffects();
        } else if (a_msg->type == SKSE::MessagingInterface::kPreLoadGame) {
            UniversalBrawlGuard::GetSingleton()->ResetProtections();
        } else if (a_msg->type == SKSE::MessagingInterface::kNewGame) {
            UniversalBrawlGuard::GetSingleton()->ResetProtections();
        } else if (a_msg->type == SKSE::MessagingInterface::kPostLoadGame) {
            UniversalBrawlGuard::GetSingleton()->OnPostLoadGame();
        }
    }
}

extern "C" __declspec(dllexport) bool SKSEAPI SKSEPlugin_Load(const SKSE::LoadInterface* a_skse)
{
    SKSE::Init(a_skse);
    SetupLog();
    logger::info("ModernizedMBBF v1.0.2 loaded.");
    if (const auto* messaging = SKSE::GetMessagingInterface()) {
        messaging->RegisterListener("SKSE", OnMessage);
    }
    return true;
}
