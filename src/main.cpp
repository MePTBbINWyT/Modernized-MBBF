#include "PCH.h"
#include <atomic>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <regex>
#include <shared_mutex>
#include <spdlog/sinks/basic_file_sink.h>
#include <sstream>
#include <string>
#include <string_view>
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
               arch == RE::EffectArchetypes::ArchetypeID::kPeakValueModifier;
    }

    bool IsActorInQuestAliases(RE::TESQuest* a_quest, RE::Actor* a_actor)
    {
        if (!a_quest || !a_actor) {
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

        void OnPreLoadGame()
        {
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

            auto* dataHandler = RE::TESDataHandler::GetSingleton();
            if (!dataHandler) {
                return;
            }

            auto registerEntry = [&](
                std::string_view a_label,
                std::string_view a_mod,
                RE::FormID a_questID,
                RE::FormID a_factionID,
                bool a_optional = false,
                std::uint16_t a_minStage = 0,
                std::uint16_t a_maxStage = 0xFFFF,
                bool a_strictPlayerAlias = false) {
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

                entries_.push_back(BrawlEntry{
                    std::string(a_label),
                    quest,
                    faction,
                    a_minStage,
                    a_maxStage,
                    a_strictPlayerAlias
                });

                if (faction) {
                    logger::info("Registered brawl profile '{}' (Quest [{:08X}], Faction [{:08X}]).",
                        a_label, quest->GetFormID(), faction->GetFormID());
                } else {
                    logger::info("Registered brawl profile '{}' (Quest [{:08X}], Mode: Quest Aliases).",
                        a_label, quest->GetFormID());
                }
            };

            // Встроенные ванильные дуэли с участием игрока
            registerEntry("Vanilla Tavern Brawl", "Skyrim.esm", 0x00047AE6, 0x0004CFA6, false, 10, 99, false);         // DGIntimidateQuest
            registerEntry("Companions Vilkas Training", "Skyrim.esm", 0x000A3EBC, 0x000A3EBD, false, 10, 20, false);   // C00VilkasTrainingQuest
            registerEntry("Companions Single Combat", "Skyrim.esm", 0x000880EB, 0x000880EC, false, 10, 99, false);     // CompanionsSingleCombatQuest
            registerEntry("Blades Sky Haven Sparring", "Skyrim.esm", 0x001092D3, 0x00072834, false, 10, 199, false);   // MQSkyHavenSparring

            // Модовые дуэли со сломанным фильтром на PlayerAlias
            registerEntry("Falskaar Gabriel Brawl", "Falskaar.esm", 0x0018FF7E, 0x0018FF80, true, 10, 99, true);       // FalskaarBrawlQuest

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
            logger::info("UniversalBrawlGuard active: {} profile(s), {} dynamic MagicEffect(s), {} harmless explosion(s).",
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
                } else if (target->IsPlayerRef() && !actor->IsPlayerRef()) {
                    auto* npcOpponent = actor;
                    auto* player = RE::PlayerCharacter::GetSingleton();
                    if (a_event->newState == RE::ACTOR_COMBAT_STATE::kCombat) {
                        if (IsLikelyUnregisteredPlayerBrawl(player, npcOpponent)) {
                            {
                                std::unique_lock lock(autoDetectedMutex_);
                                autoDetectedOpponents_.insert(npcOpponent->GetFormID());
                            }
                            RefreshActiveProtections();
                        }
                    } else if (a_event->newState == RE::ACTOR_COMBAT_STATE::kNone) {
                        bool erased = false;
                        {
                            std::unique_lock lock(autoDetectedMutex_);
                            erased = autoDetectedOpponents_.erase(npcOpponent->GetFormID()) > 0;
                        }
                        if (erased) {
                            RefreshActiveProtections();
                        }
                    }
                }

                if (a_event->newState == RE::ACTOR_COMBAT_STATE::kCombat && actor->IsPlayerTeammate()) {
                    if (IsProtectedBrawlParticipant(target)) {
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

            if (aggressor && target && aggressor->IsPlayerTeammate() && IsProtectedBrawlParticipant(target)) {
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
                return std::regex_search(block, m, re) ? std::stoi(m[1].str()) : defVal;
            };
            auto extractBool = [](const std::string& block, const std::string& key, bool defVal) -> bool {
                std::regex re("\"" + key + "\"\\s*:\\s*(true|false)");
                std::smatch m;
                return std::regex_search(block, m, re) ? (m[1].str() == "true") : defVal;
            };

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
                a_registerEntry(name, plugin, questID, factionID, true, minStage, maxStage, strictPlayerAlias);
                ++loadedCount;
            }

            if (loadedCount > 0) {
                logger::info("Loaded {} custom profile(s) from ModernizedMBBF.json.", loadedCount);
            }
        }

        static bool IsLikelyUnregisteredPlayerBrawl(RE::PlayerCharacter* a_player, RE::Actor* a_npc)
        {
            if (!a_player || !a_npc || a_npc->IsGuard() || a_npc->IsPlayerTeammate() || a_npc->IsDead()) {
                return false;
            }
            return IsActorUnarmedAndNoSpell(a_player) && IsActorUnarmedAndNoSpell(a_npc);
        }

        bool IsProtectedBrawlParticipant(RE::Actor* a_actor) const
        {
            if (!a_actor) {
                return false;
            }
            if (FindActiveBrawl(a_actor) != nullptr) {
                return true;
            }
            std::shared_lock lock(autoDetectedMutex_);
            if (!autoDetectedOpponents_.empty()) {
                if (a_actor->IsPlayerRef() || autoDetectedOpponents_.contains(a_actor->GetFormID())) {
                    return true;
                }
            }
            return false;
        }

        void RefreshActiveProtections()
        {
            auto* player = RE::PlayerCharacter::GetSingleton();
            const auto* playerBrawl = FindActiveBrawl(player);
            bool hasAutoOpponents = false;
            {
                std::shared_lock lock(autoDetectedMutex_);
                hasAutoOpponents = !autoDetectedOpponents_.empty();
            }
            const bool shouldProtectMagic = (playerBrawl != nullptr) || hasAutoOpponents;
            const bool shouldSuppressExplosions = (playerBrawl != nullptr && playerBrawl->strictPlayerAlias);
            const bool magicChanged = (magicProtectionActive_.exchange(shouldProtectMagic) != shouldProtectMagic);
            const bool explChanged = (explosionsSuppressed_.exchange(shouldSuppressExplosions) != shouldSuppressExplosions);
            if (!magicChanged && !explChanged) {
                return;
            }
            if (auto* tasks = SKSE::GetTaskInterface()) {
                tasks->AddTask([this, magicChanged, shouldProtectMagic, explChanged, shouldSuppressExplosions]() {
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
                if (entry.quest && entry.quest->IsRunning()) {
                    const auto stage = entry.quest->GetCurrentStageID();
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
                                if (actor->IsPlayerTeammate() && actor->IsInCombat()) {
                                    auto combatTarget = actor->GetActorRuntimeData().currentCombatTarget.get();
                                    if (combatTarget && IsProtectedBrawlParticipant(combatTarget.get())) {
                                        actor->StopCombat();
                                        actor->StopAlarmOnActor();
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
            if (a_data.effect && a_data.effect->baseEffect) {
                if (auto* ref = a_this ? a_this->GetTargetStatsObject() : nullptr) {
                    if (auto* targetActor = ref->As<RE::Actor>()) {
                        auto* self = GetSingleton();
                        const auto* activeBrawl = self->FindActiveBrawl(targetActor);
                        const bool isAutoBrawl = !activeBrawl && self->IsProtectedBrawlParticipant(targetActor);
                        if (activeBrawl || isAutoBrawl) {
                            self->RefreshActiveProtections();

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

                            const bool blockNoHit =
                                mgef->data.flags.any(RE::EffectSetting::EffectSettingData::Flag::kNoHitEvent) &&
                                (fromBrawlParticipant || casterActor == nullptr);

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
            funcChar_ = vtblChar.write_vfunc(0x01, Thunk_CharacterAddTarget);

            REL::Relocation<std::uintptr_t> vtblPlayer{ RE::VTABLE_PlayerCharacter[4] };
            funcPlayer_ = vtblPlayer.write_vfunc(0x01, Thunk_PlayerAddTarget);
        }

        static inline REL::Relocation<decltype(Thunk_CharacterAddTarget)> funcChar_;
        static inline REL::Relocation<decltype(Thunk_PlayerAddTarget)> funcPlayer_;
        std::vector<BrawlEntry> entries_;
        std::vector<RE::EffectSetting*> patchedEffects_;
        std::vector<HarmlessExplosion> harmlessExplosions_;
        mutable std::shared_mutex autoDetectedMutex_;
        std::unordered_set<RE::FormID> autoDetectedOpponents_;
        std::atomic<bool> pacifyQueued_{ false };
        std::atomic<bool> magicProtectionActive_{ false };
        std::atomic<bool> explosionsSuppressed_{ false };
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
            UniversalBrawlGuard::GetSingleton()->OnPreLoadGame();
        }
    }
}

extern "C" __declspec(dllexport) bool SKSEAPI SKSEPlugin_Load(const SKSE::LoadInterface* a_skse)
{
    SKSE::Init(a_skse);
    SetupLog();
    logger::info("ModernizedMBBF v1.0.0 loaded.");
    if (const auto* messaging = SKSE::GetMessagingInterface()) {
        messaging->RegisterListener("SKSE", OnMessage);
    }
    return true;
}