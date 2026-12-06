#include "PCH.h"
#include "SKSEMenuFramework.h"
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <nlohmann/json.hpp>
#include <shared_mutex>
#include <spdlog/sinks/basic_file_sink.h>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#ifndef DIAG_BUILD
#define DIAG_BUILD 0
#endif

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

    constexpr RE::FormID kUnarmedWeaponFormID = 0x000001F4;
    constexpr RE::FormID kActorTypeNpcKeywordFormID = 0x00013794;
    constexpr RE::FormID kVilkasTrainingQuestFormID = 0x000A3EBC;
    constexpr RE::FormID kCurrentFollowerFactionFormID = 0x0005C84E;
    constexpr RE::FormID kNffFollowerFactionFormID = 0x00016EB3;
    constexpr std::size_t kAddTargetVFuncIndex = 0x01;
    constexpr std::size_t kProjectileHandleHitsVFuncIndex = 0xBE;

    constexpr auto kAutoDetectGraceWindow = std::chrono::milliseconds(4500);
    constexpr auto kPostBrawlAutoCooldown = std::chrono::milliseconds(4500);
    constexpr auto kArmedOpponentBlacklistDuration = std::chrono::seconds(10);
    constexpr auto kVilkasWarningSpeechDuration = std::chrono::milliseconds(4200);

    bool IsEffectHostileOrDamaging(const RE::EffectSetting* a_mgef)
    {
        if (!a_mgef) {
            return false;
        }
        if (a_mgef->data.flags.any(RE::EffectSetting::EffectSettingData::Flag::kHostile)) {
            return true;
        }
        const auto arch = a_mgef->data.archetype;
        if (arch == RE::EffectArchetypes::ArchetypeID::kValueModifier ||
            arch == RE::EffectArchetypes::ArchetypeID::kPeakValueModifier ||
            arch == RE::EffectArchetypes::ArchetypeID::kDualValueModifier) {
            if (IsVitalAttribute(a_mgef->data.primaryAV) || IsVitalAttribute(a_mgef->data.secondaryAV)) {
                return true;
            }
        }
        return false;
    }

    bool IsSpellHostileOrDamaging(const RE::SpellItem* a_spell)
    {
        if (!a_spell) {
            return false;
        }
        if (a_spell->IsHostile()) {
            return true;
        }
        for (const auto* effect : a_spell->effects) {
            if (effect && IsEffectHostileOrDamaging(effect->baseEffect)) {
                return true;
            }
        }
        return false;
    }

    bool SpellHasDisarmEffect(const RE::SpellItem* a_spell)
    {
        if (!a_spell) {
            return false;
        }
        for (const auto* eff : a_spell->effects) {
            if (eff && eff->baseEffect && eff->baseEffect->data.archetype == RE::EffectArchetypes::ArchetypeID::kDisarm) {
                return true;
            }
        }
        return false;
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

    bool IsNonHostileLivingActor(RE::Actor* a_actor, RE::PlayerCharacter* a_player)
    {
        if (!a_actor || !a_player || a_actor->IsPlayerRef() || a_actor->IsDead() || a_actor->IsDisabled()) {
            return false;
        }
        if (a_actor->IsHostileToActor(a_player) || a_player->IsHostileToActor(a_actor)) {
            return false;
        }
        if (auto* avOwner = a_actor->AsActorValueOwner()) {
            if (avOwner->GetActorValue(RE::ActorValue::kAggression) >= 2.0f && !a_actor->IsGuard() && !a_actor->IsPlayerTeammate()) {
                return false;
            }
        }
        return true;
    }

    struct MenuLocalization
    {
        std::string headerStatus{ "Brawl Guard Status" };
        std::string statusActive{ "Active Brawl: " };
        std::string statusIdle{ "Standby (Inactive outside brawls)" };
        std::string languageLabel{ "Language" };
        std::string headerGeneral{ "Brawl Protection & Rules" };
        std::string autoDetectLabel{ "Auto-Detect Unregistered Brawls" };
        std::string autoDetectDesc{ "DISABLE AT YOUR OWN RISK: Automatically detects brawls without a profile. Turning this off disables protection for street and most mod-added brawls." };
        std::string protectBystandersLabel{ "Protect Bystanders, Followers & Pets" };
        std::string protectBystandersDesc{ "Makes civilians, companions, and pets invulnerable to stray hits during a brawl." };
        std::string disableBrawlRulesLabel{ "Brawl Rules (Allow Magic & Weapons) [WORK IN PROGRESS]" };
        std::string disableBrawlRulesDesc{ "WORK IN PROGRESS (Scheduled for v1.0.4): Will disable rule-breaking disqualification in brawls so you can use spells, shouts, scrolls, and weapons." };
        std::string forceStrictLabel{ "Force Strict Mode (Combat Overhaul Compatibility)" };
        std::string forceStrictDesc{ "Enables strict filtering of invisible projectiles and environmental object explosions for all brawls. Enable if a brawl aborts due to modded attacks." };
        std::string btnReload{ "Reload Config & Profiles" };
        std::string reloadedMsg{ "Settings & profiles reloaded!" };
    };

    class UniversalBrawlGuard :
        public RE::BSTEventSink<RE::TESCombatEvent>,
        public RE::BSTEventSink<RE::TESHitEvent>,
        public RE::BSTEventSink<RE::TESMagicEffectApplyEvent>,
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
            bool isCustom{ false };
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
                bool a_dynamicNoHit = true,
                bool a_isCustom = false) :
                name(std::move(a_name)),
                quest(a_quest),
                faction(a_faction),
                minStage(a_minStage),
                maxStage(a_maxStage),
                strictPlayerAlias(a_strictPlayerAlias),
                pacifyTeammates(a_pacifyTeammates),
                dynamicNoHit(a_dynamicNoHit),
                isCustom(a_isCustom)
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
                isCustom(a_other.isCustom),
                eventStage(a_other.eventStage.load()),
                hasEventStage(a_other.hasEventStage.load())
            {}

            BrawlEntry& operator=(BrawlEntry&& a_other) noexcept
            {
                if (this != &a_other) {
                    name = std::move(a_other.name);
                    quest = a_other.quest;
                    faction = a_other.faction;
                    minStage = a_other.minStage;
                    maxStage = a_other.maxStage;
                    strictPlayerAlias = a_other.strictPlayerAlias;
                    pacifyTeammates = a_other.pacifyTeammates;
                    dynamicNoHit = a_other.dynamicNoHit;
                    isCustom = a_other.isCustom;
                    eventStage.store(a_other.eventStage.load());
                    hasEventStage.store(a_other.hasEventStage.load());
                }
                return *this;
            }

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

        void ResetProtections(std::string_view a_reason)
        {
            ++protectionGen_;
            hasActiveProtections_.store(false, std::memory_order_release);
            hadActiveRegisteredBrawl_.store(false, std::memory_order_release);
            pacifyAllQueued_.store(false, std::memory_order_release);
            vilkasSpeechEndTimeMs_.store(0, std::memory_order_release);

            for (const auto& entry : entries_) {
                entry.hasEventStage.store(false, std::memory_order_release);
                entry.eventStage.store(0, std::memory_order_release);
            }

            {
                std::unique_lock lock(autoDetectedMutex_);
                autoDetectedOpponents_.clear();
                armedInCurrentCombat_.clear();
                autoDetectBlacklist_.clear();
                lastRegisteredBrawlEndTime_ = std::chrono::steady_clock::time_point{};
            }
            {
                std::lock_guard lock(diagLogMutex_);
#if DIAG_BUILD
                lastCompanionLog_.clear();
                lastBlockedEffectLog_.clear();
                lastBystanderLog_.clear();
#endif
                queuedPacifyHandles_.clear();
            }

            if (magicProtectionActive_.exchange(false)) {
                for (auto* mgef : patchedEffects_) {
                    if (mgef) {
                        mgef->data.flags.reset(RE::EffectSetting::EffectSettingData::Flag::kNoHitEvent);
                    }
                }
            }

            if (strictHazardsSuppressed_.exchange(false)) {
                for (const auto& item : harmlessExplosions_) {
                    if (item.explosion) {
                        item.explosion->data.radius = item.originalRadius;
                    }
                }
            }
#if DIAG_BUILD
            logger::info("DIAG STATE RESET ({}): completed (gen={}).", a_reason, protectionGen_.load());
#else
            (void)a_reason;
#endif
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
            currentFollowerFaction_ = dataHandler->LookupForm<RE::TESFaction>(kCurrentFollowerFactionFormID, "Skyrim.esm");
            if (dataHandler->LookupModByName("nwsFollowerFramework.esp")) {
                nffFollowerFaction_ = dataHandler->LookupForm<RE::TESFaction>(kNffFollowerFactionFormID, "nwsFollowerFramework.esp");
            }

            registerEntryFn_ = [this, dataHandler](
                std::string_view a_label,
                std::string_view a_mod,
                RE::FormID a_questID,
                RE::FormID a_factionID,
                bool a_optional,
                std::uint16_t a_minStage,
                std::uint16_t a_maxStage,
                bool a_strictPlayerAlias,
                bool a_pacifyTeammates,
                bool a_dynamicNoHit,
                bool a_isCustom) {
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
                    a_dynamicNoHit,
                    a_isCustom
                );
                if (faction) {
                    logger::info("Registered brawl profile '{}' (Quest [{:08X}], Faction [{:08X}], pacify={}, noHit={}).",
                        a_label, quest->GetFormID(), faction->GetFormID(), a_pacifyTeammates, a_dynamicNoHit);
                } else {
                    logger::info("Registered brawl profile '{}' (Quest [{:08X}], Mode: Quest Aliases, pacify={}, noHit={}).",
                        a_label, quest->GetFormID(), a_pacifyTeammates, a_dynamicNoHit);
                }
            };

            {
                std::unique_lock lock(entriesMutex_);
                entries_.reserve(64);
            }

            registerEntryFn_("Vanilla Tavern Brawl", "Skyrim.esm", 0x00047AE6, 0x0004CFA6, false, 10, 99, false, true, true, false);
            registerEntryFn_("Companions Vilkas Training", "Skyrim.esm", 0x000A3EBC, 0x000A3EBD, false, 10, 199, false, true, false, false);
            registerEntryFn_("Companions Single Combat", "Skyrim.esm", 0x000880EB, 0x000880EC, false, 10, 99, false, true, true, false);
            registerEntryFn_("Blades Sky Haven Sparring", "Skyrim.esm", 0x001092D3, 0x00072834, false, 10, 199, false, true, true, false);
            registerEntryFn_("Companions Jorrvaskr Fight", "Skyrim.esm", 0x000BC0BD, 0x00000000, false, 1, 99, false, false, false, false);
            registerEntryFn_("Windhelm Calixto Pursuit", "Skyrim.esm", 0x0001F7A3, 0x00000000, false, 110, 149, false, false, false, false);
            registerEntryFn_("Windhelm Calixto Shadow", "Skyrim.esm", 0x00020556, 0x00000000, false, 10, 19, false, false, false, false);
            registerEntryFn_("Falskaar Gabriel Brawl", "Falskaar.esm", 0x0018FF7E, 0x0018FF80, true, 10, 99, true, true, true, false);

            LoadConfigAndLocalization(false);

            for (auto* expl : dataHandler->GetFormArray<RE::BGSExplosion>()) {
                if (expl && expl->data.damage <= 0.0f && expl->data.force <= 0.0f && expl->data.radius > 0.0f) {
                    harmlessExplosions_.push_back(HarmlessExplosion{ expl, expl->data.radius });
                }
            }

            std::unordered_set<RE::BGSProjectile*> hostileOrDamagingProjectiles;
            for (auto* mgef : dataHandler->GetFormArray<RE::EffectSetting>()) {
                if (!mgef || !mgef->data.projectileBase) {
                    continue;
                }
                if (IsEffectHostileOrDamaging(mgef)) {
                    hostileOrDamagingProjectiles.insert(mgef->data.projectileBase);
                }
            }

            for (auto* proj : dataHandler->GetFormArray<RE::BGSProjectile>()) {
                if (!proj || hostileOrDamagingProjectiles.contains(proj)) {
                    continue;
                }
                const bool isUnarmedOrNoWeapon =
                    proj->data.defaultWeaponSource == nullptr ||
                    proj->data.defaultWeaponSource->IsHandToHandMelee();
                if (proj->data.explosionType == nullptr &&
                    proj->data.force <= 25.0f &&
                    !proj->IsArrow() &&
                    isUnarmedOrNoWeapon) {
                    harmlessProjectiles_.insert(proj);
                }
            }

            if (auto* holder = RE::ScriptEventSourceHolder::GetSingleton()) {
                holder->AddEventSink<RE::TESCombatEvent>(this);
                holder->AddEventSink<RE::TESHitEvent>(this);
#if DIAG_BUILD
                holder->AddEventSink<RE::TESMagicEffectApplyEvent>(this);
#endif
                holder->AddEventSink<RE::TESQuestStageEvent>(this);
            }

            InstallAddTargetHook();
            InstallProjectileHooks();
            InstallHitHook();
            RegisterMenuFramework();
            logger::info("UniversalBrawlGuard active (v1.0.3{}): {} profile(s), {} dynamic MagicEffect(s), {} harmless explosion(s), {} harmless projectile(s){}{}.",
#if DIAG_BUILD
                "-diag",
#else
                "",
#endif
                entries_.size(),
                patchedEffects_.size(),
                harmlessExplosions_.size(),
                harmlessProjectiles_.size(),
                nffFollowerFaction_ ? " [NFF detected]" : "",
                SKSEMenuFramework::IsInstalled() ? " [SMF detected]" : "");
        }

        RE::BSEventNotifyControl ProcessEvent(
            const RE::TESQuestStageEvent* a_event,
            RE::BSTEventSource<RE::TESQuestStageEvent>*) override
        {
            if (!a_event) {
                return RE::BSEventNotifyControl::kContinue;
            }

            bool matched = false;
            {
                std::shared_lock lock(entriesMutex_);
                for (const auto& entry : entries_) {
                    if (entry.quest && entry.quest->GetFormID() == a_event->formID) {
                        const auto prevStage = entry.GetEffectiveStage();
                        entry.eventStage.store(a_event->stage, std::memory_order_release);
                        entry.hasEventStage.store(true, std::memory_order_release);
#if DIAG_BUILD
                        if (a_event->formID != kVilkasTrainingQuestFormID || a_event->stage != 100 || prevStage != 100) {
                            logger::info("DIAG QUEST STAGE: '{}' [{:08X}] -> stage {}",
                                entry.name, a_event->formID, a_event->stage);
                        }
#endif
                        if (a_event->formID == kVilkasTrainingQuestFormID) {
                            if (a_event->stage == 100) {
                                const auto nowMs = std::chrono::duration_cast<std::chrono::milliseconds>(
                                    std::chrono::steady_clock::now().time_since_epoch()).count();
                                const auto curEndMs = vilkasSpeechEndTimeMs_.load(std::memory_order_acquire);
                                if (curEndMs == 0 || nowMs >= curEndMs) {
                                    vilkasSpeechEndTimeMs_.store(nowMs + kVilkasWarningSpeechDuration.count(), std::memory_order_release);
                                    QueuePacifyQuestParticipants(entry.quest);
                                }
                            } else {
                                vilkasSpeechEndTimeMs_.store(0, std::memory_order_release);
                            }
                        }
                        matched = true;
                        break;
                    }
                }
            }
            if (matched) {
                RefreshActiveProtections();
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
            if (!actor || !target) {
                return RE::BSEventNotifyControl::kContinue;
            }

            if (const auto* brawl = FindActiveBrawl(actor)) {
                const auto stage = brawl->GetEffectiveStage();
#if DIAG_BUILD
                logger::info("DIAG COMBAT (participant): '{}' -> '{}' | state={} | weaponDrawn={} | quest='{}' stage={}",
                    actor->GetName(),
                    target->GetName(),
                    static_cast<int>(a_event->newState.get()),
                    actor->IsWeaponDrawn(),
                    brawl->name,
                    stage);
#endif
                (void)stage;
                RefreshActiveProtections();
            } else if (!actor->IsPlayerRef()) {
                if (a_event->newState == RE::ACTOR_COMBAT_STATE::kNone) {
                    if (ClearCombatantOnCombatExit(actor->GetFormID())) {
#if DIAG_BUILD
                        logger::info("DIAG AUTO-DETECT END (combat exit): '{}' [{:08X}]",
                            actor->GetName(), actor->GetFormID());
#endif
                        RefreshActiveProtections();
                    }
                } else if (!IsActorUnarmedAndNoSpell(actor)) {
                    if (MarkCombatantArmed(actor->GetFormID(), true)) {
#if DIAG_BUILD
                        logger::info("DIAG AUTO-DETECT ABORT (armed/spell in combat): '{}' [{:08X}]",
                            actor->GetName(), actor->GetFormID());
#endif
                        RefreshActiveProtections();
                    }
                }
            }

            if (a_event->newState == RE::ACTOR_COMBAT_STATE::kCombat &&
                IsPlayerCompanion(actor) &&
                FindActiveBrawl(actor) == nullptr) {
                const auto* targetBrawl = FindActiveBrawl(target);
                const bool isAutoTarget = !targetBrawl && IsProtectedBrawlParticipant(target);
                if (targetBrawl || isAutoTarget) {
                    if (ShouldPacifyAgainstTarget(target)) {
#if DIAG_BUILD
                        LogCompanionAggroThrottled(actor, target, false);
#endif
                        QueuePacifyCompanion(actor->GetHandle());
                    }
#if DIAG_BUILD
                    else {
                        LogCompanionAggroThrottled(actor, target, true);
                    }
#endif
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
            auto* spell = srcForm ? srcForm->As<RE::SpellItem>() : nullptr;
            auto* shout = srcForm ? srcForm->As<RE::TESShout>() : nullptr;
            const bool isUnarmedHit = (a_event->source == 0 ||
                a_event->source == kUnarmedWeaponFormID ||
                (weap && weap->IsHandToHandMelee()));
            const bool isRealArmedOrHostileSpellHit =
                (weap && !weap->IsHandToHandMelee()) ||
                IsSpellHostileOrDamaging(spell);

            bool isDisarmHit = SpellHasDisarmEffect(spell);
            if (!isDisarmHit && shout) {
                for (const auto& var : shout->variations) {
                    if (SpellHasDisarmEffect(var.spell)) {
                        isDisarmHit = true;
                        break;
                    }
                }
            }

            if (isRealArmedOrHostileSpellHit || isDisarmHit) {
                bool aborted = false;
                if (aggressor && !aggressor->IsPlayerRef() && !isDisarmHit && MarkCombatantArmed(aggressor->GetFormID(), true)) {
#if DIAG_BUILD
                    logger::info("DIAG AUTO-DETECT ABORT (armed/spell hit by): '{}' [{:08X}] | source='{}' [{:08X}]",
                        aggressor->GetName(), aggressor->GetFormID(), srcForm ? srcForm->GetName() : "None", a_event->source);
#endif
                    aborted = true;
                }
                if (target && !target->IsPlayerRef() && MarkCombatantArmed(target->GetFormID(), true)) {
#if DIAG_BUILD
                    logger::info("DIAG AUTO-DETECT ABORT ({}): '{}' [{:08X}] | source='{}' [{:08X}]",
                        isDisarmHit ? "disarm hit on" : "armed/spell hit on",
                        target->GetName(), target->GetFormID(), srcForm ? srcForm->GetName() : "None", a_event->source);
#endif
                    aborted = true;
                }
                if (aborted) {
                    RefreshActiveProtections();
                }
            }

            if (autoDetectEnabled_.load(std::memory_order_acquire) && aggressor && target && isUnarmedHit) {
                RE::Actor* npcOpponent = nullptr;
                if (aggressor->IsPlayerRef() && !target->IsPlayerRef()) {
                    npcOpponent = target;
                } else if (target->IsPlayerRef() && !aggressor->IsPlayerRef()) {
                    npcOpponent = aggressor;
                }
                if (npcOpponent &&
                    !HasActiveRegisteredBrawl() &&
                    !IsRegisteredBrawlActor(npcOpponent)) {
                    auto* player = RE::PlayerCharacter::GetSingleton();
                    if (IsLikelyUnregisteredPlayerBrawl(player, npcOpponent)) {
                        const auto now = std::chrono::steady_clock::now();
                        bool inserted = false;
                        {
                            std::unique_lock lock(autoDetectedMutex_);
                            PruneAutoDetectedLocked(now);
                            const bool inCooldown =
                                (lastRegisteredBrawlEndTime_ != std::chrono::steady_clock::time_point{}) &&
                                (now - lastRegisteredBrawlEndTime_ < kPostBrawlAutoCooldown);
                            const bool isArmedCombatant =
                                armedInCurrentCombat_.contains(npcOpponent->GetFormID()) ||
                                autoDetectBlacklist_.contains(npcOpponent->GetFormID());
                            if (!inCooldown && !isArmedCombatant) {
                                inserted = autoDetectedOpponents_.emplace(npcOpponent->GetFormID(), now).second;
                            }
                        }
                        if (inserted) {
#if DIAG_BUILD
                            const float aggr = npcOpponent->AsActorValueOwner()
                                ? npcOpponent->AsActorValueOwner()->GetActorValue(RE::ActorValue::kAggression)
                                : -1.0f;
                            logger::info("DIAG AUTO-DETECT START (unarmed hit): '{}' [{:08X}] | aggression={:.1f} | weaponDrawn={}",
                                npcOpponent->GetName(),
                                npcOpponent->GetFormID(),
                                aggr,
                                npcOpponent->IsWeaponDrawn());
#endif
                            RefreshActiveProtections();
                            QueuePacifyAllCompanions();
                        }
                    }
                }
            }

            if (aggressor && target && IsPlayerCompanion(aggressor) &&
                FindActiveBrawl(aggressor) == nullptr && ShouldPacifyAgainstTarget(target)) {
                QueuePacifyCompanion(aggressor->GetHandle());
            }

#if DIAG_BUILD
            if (target) {
                const bool targetProtected = IsProtectedBrawlParticipant(target);
                const bool aggressorProtected = aggressor && IsProtectedBrawlParticipant(aggressor);
                const bool involvesCompanion =
                    (aggressor && IsPlayerCompanion(aggressor)) ||
                    IsPlayerCompanion(target);
                if (involvesCompanion && hasActiveProtections_.load(std::memory_order_acquire)) {
                    const auto* brawl = FindActiveBrawl(targetProtected ? target : (aggressorProtected ? aggressor : RE::PlayerCharacter::GetSingleton()));
                    logger::info("DIAG COMPANION HIT: '{}' -> '{}' | source='{}' [{:08X}] | proj={:08X} | profile='{}' stage={}",
                        aggressor ? aggressor->GetName() : "None",
                        target->GetName(),
                        srcForm ? srcForm->GetName() : "Unarmed",
                        a_event->source,
                        a_event->projectile,
                        brawl ? brawl->name : "AutoDetected",
                        brawl ? brawl->GetEffectiveStage() : 0);
                }
                if (aggressorProtected && !targetProtected && !IsPlayerCompanion(target) && isUnarmedHit) {
                    LogBystanderHitThrottled(aggressor, target, srcForm, a_event->source);
                }
                if ((targetProtected || aggressorProtected) && !isUnarmedHit) {
                    const auto* brawl = FindActiveBrawl(targetProtected ? target : aggressor);
                    logger::info("DIAG HIT: '{}' -> '{}' | source='{}' [{:08X}] | proj={:08X} | profile='{}' stage={}",
                        aggressor ? aggressor->GetName() : "None",
                        target->GetName(),
                        srcForm ? srcForm->GetName() : "None",
                        a_event->source,
                        a_event->projectile,
                        brawl ? brawl->name : "AutoDetected",
                        brawl ? brawl->GetEffectiveStage() : 0);
                }
            }
#endif

            return RE::BSEventNotifyControl::kContinue;
        }

        RE::BSEventNotifyControl ProcessEvent(
            const RE::TESMagicEffectApplyEvent* a_event,
            RE::BSTEventSource<RE::TESMagicEffectApplyEvent>*) override
        {
#if DIAG_BUILD
            if (!a_event || !a_event->target) {
                return RE::BSEventNotifyControl::kContinue;
            }

            auto* target = a_event->target->As<RE::Actor>();
            if (!IsProtectedBrawlParticipant(target)) {
                return RE::BSEventNotifyControl::kContinue;
            }

            auto* mgef = RE::TESForm::LookupByID<RE::EffectSetting>(a_event->magicEffect);
            if (!mgef) {
                return RE::BSEventNotifyControl::kContinue;
            }

            const auto* brawl = FindActiveBrawl(target);
            auto* caster = a_event->caster ? a_event->caster->As<RE::Actor>() : nullptr;
            const auto& flags = mgef->data.flags;
            logger::info("DIAG MGEF APPLY (passed hook): '{}' [{:08X}] on '{}' | caster='{}' | arch={} av={} cost={:.1f} | NoHit={} Hostile={} Detrim={} | profile='{}' stage={}",
                mgef->GetName(),
                mgef->GetFormID(),
                target->GetName(),
                caster ? caster->GetName() : "None/Env",
                static_cast<int>(mgef->data.archetype),
                static_cast<int>(mgef->data.primaryAV),
                mgef->data.baseCost,
                flags.any(RE::EffectSetting::EffectSettingData::Flag::kNoHitEvent),
                flags.any(RE::EffectSetting::EffectSettingData::Flag::kHostile),
                flags.any(RE::EffectSetting::EffectSettingData::Flag::kDetrimental),
                brawl ? brawl->name : "AutoDetected",
                brawl ? brawl->GetEffectiveStage() : 0);
#else
            (void)a_event;
#endif
            return RE::BSEventNotifyControl::kContinue;
        }

    private:
        using RegisterEntryCallback = std::function<void(
            std::string_view, std::string_view, RE::FormID, RE::FormID,
            bool, std::uint16_t, std::uint16_t, bool, bool, bool, bool)>;

        void LoadLocalizationFile()
        {
            MenuLocalization loc;
            std::string lang;
            {
                std::lock_guard lock(configMutex_);
                lang = currentLanguage_;
            }

            const std::filesystem::path locPath{ "Data/SKSE/Plugins/ModernizedMBBF_Locale.json" };
            std::error_code ec;
            if (std::filesystem::exists(locPath, ec)) {
                std::ifstream file(locPath);
                if (file.is_open()) {
                    try {
                        nlohmann::json j = nlohmann::json::parse(file, nullptr, true, true);
                        const nlohmann::json* langObj = nullptr;
                        if (j.is_object()) {
                            if (auto it = j.find(lang); it != j.end() && it->is_object()) {
                                langObj = &(*it);
                            } else if (auto enIt = j.find("en"); enIt != j.end() && enIt->is_object()) {
                                langObj = &(*enIt);
                            }
                        }
                        if (langObj) {
                            loc.headerStatus = langObj->value("headerStatus", loc.headerStatus);
                            loc.statusActive = langObj->value("statusActive", loc.statusActive);
                            loc.statusIdle = langObj->value("statusIdle", loc.statusIdle);
                            loc.languageLabel = langObj->value("languageLabel", loc.languageLabel);
                            loc.headerGeneral = langObj->value("headerGeneral", loc.headerGeneral);
                            loc.autoDetectLabel = langObj->value("autoDetectLabel", loc.autoDetectLabel);
                            loc.autoDetectDesc = langObj->value("autoDetectDesc", loc.autoDetectDesc);
                            loc.protectBystandersLabel = langObj->value("protectBystandersLabel", loc.protectBystandersLabel);
                            loc.protectBystandersDesc = langObj->value("protectBystandersDesc", loc.protectBystandersDesc);
                            loc.disableBrawlRulesLabel = langObj->value("disableBrawlRulesLabel", loc.disableBrawlRulesLabel);
                            loc.disableBrawlRulesDesc = langObj->value("disableBrawlRulesDesc", loc.disableBrawlRulesDesc);
                            loc.forceStrictLabel = langObj->value("forceStrictLabel", loc.forceStrictLabel);
                            loc.forceStrictDesc = langObj->value("forceStrictDesc", loc.forceStrictDesc);
                            loc.btnReload = langObj->value("btnReload", loc.btnReload);
                            loc.reloadedMsg = langObj->value("reloadedMsg", loc.reloadedMsg);
                        }
                    } catch (const std::exception& e) {
                        logger::warn("Failed to parse ModernizedMBBF_Locale.json: {}. Using built-in English strings.", e.what());
                    }
                }
            }

            std::lock_guard lock(configMutex_);
            locale_ = std::move(loc);
        }

        void SaveConfigToJson()
        {
            const std::filesystem::path jsonPath{ "Data/SKSE/Plugins/ModernizedMBBF.json" };
            nlohmann::json root = nlohmann::json::object();
            std::error_code ec;
            if (std::filesystem::exists(jsonPath, ec)) {
                std::ifstream inFile(jsonPath);
                if (inFile.is_open()) {
                    try {
                        nlohmann::json existing = nlohmann::json::parse(inFile, nullptr, true, true);
                        if (existing.is_object()) {
                            root = std::move(existing);
                        }
                    } catch (...) {
                    }
                }
            }

            {
                std::lock_guard lock(configMutex_);
                root["language"] = currentLanguage_;
            }
            root["autoDetectBrawls"] = autoDetectEnabled_.load(std::memory_order_acquire);
            root["protectBystanders"] = protectBystandersEnabled_.load(std::memory_order_acquire);
            root["forceStrictMode"] = forceStrictMode_.load(std::memory_order_acquire);

            if (!root.contains("profiles") && !root.contains("customProfiles")) {
                root["profiles"] = nlohmann::json::array();
            }

            std::ofstream outFile(jsonPath);
            if (outFile.is_open()) {
                outFile << root.dump(2) << '\n';
            } else {
                logger::warn("Failed to write settings to '{}'.", jsonPath.string());
            }
        }

        void LoadConfigAndLocalization(bool a_isReload)
        {
            const std::filesystem::path jsonPath{ "Data/SKSE/Plugins/ModernizedMBBF.json" };
            std::error_code ec;
            if (!std::filesystem::exists(jsonPath, ec)) {
                LoadLocalizationFile();
                return;
            }

            std::ifstream file(jsonPath);
            if (!file.is_open()) {
                logger::warn("Failed to open '{}'; using built-in defaults.", jsonPath.string());
                LoadLocalizationFile();
                return;
            }

            nlohmann::json root;
            try {
                root = nlohmann::json::parse(file, nullptr, true, true);
            } catch (const nlohmann::json::parse_error& e) {
                logger::error("JSON syntax error in '{}' at byte {}: {}. Falling back to built-in defaults.",
                    jsonPath.string(), e.byte, e.what());
                LoadLocalizationFile();
                return;
            } catch (const std::exception& e) {
                logger::error("Unexpected error parsing '{}': {}. Falling back to built-in defaults.",
                    jsonPath.string(), e.what());
                LoadLocalizationFile();
                return;
            }

            if (!root.is_object()) {
                logger::error("Root element in '{}' must be a JSON object. Falling back to built-in defaults.",
                    jsonPath.string());
                LoadLocalizationFile();
                return;
            }

            if (auto it = root.find("language"); it != root.end() && it->is_string()) {
                std::string lang = it->get<std::string>();
                if (lang == "ru" || lang == "en" || lang == "zh") {
                    std::lock_guard lock(configMutex_);
                    currentLanguage_ = std::move(lang);
                }
            }

            if (auto it = root.find("autoDetectBrawls"); it != root.end() && it->is_boolean()) {
                autoDetectEnabled_.store(it->get<bool>(), std::memory_order_release);
            }
            if (!autoDetectEnabled_.load(std::memory_order_acquire)) {
                logger::info("Auto-detect of unregistered brawls is disabled in ModernizedMBBF.json.");
            }

            if (auto it = root.find("protectBystanders"); it != root.end() && it->is_boolean()) {
                protectBystandersEnabled_.store(it->get<bool>(), std::memory_order_release);
            }
            if (auto it = root.find("forceStrictMode"); it != root.end() && it->is_boolean()) {
                forceStrictMode_.store(it->get<bool>(), std::memory_order_release);
            }
            if (forceStrictMode_.load(std::memory_order_acquire)) {
                logger::warn("Force Strict Mode is ENABLED in ModernizedMBBF.json.");
            }

            LoadLocalizationFile();

            std::unique_lock entriesLock(entriesMutex_);
            if (a_isReload) {
                std::erase_if(entries_, [](const BrawlEntry& e) { return e.isCustom; });
            }

            auto parseHexFormID = [](const nlohmann::json& obj, const char* key, std::string_view profileName) -> RE::FormID {
                auto it = obj.find(key);
                if (it == obj.end() || it->is_null()) {
                    return 0;
                }
                if (it->is_number_unsigned() || it->is_number_integer()) {
                    return static_cast<RE::FormID>(it->get<std::uint32_t>());
                }
                if (it->is_string()) {
                    const auto& s = it->get_ref<const std::string&>();
                    if (s.empty()) {
                        return 0;
                    }
                    try {
                        return static_cast<RE::FormID>(std::stoul(s, nullptr, 16));
                    } catch (const std::exception& e) {
                        logger::warn("Invalid hex FormID '{}' for key '{}' in profile '{}': {}",
                            s, key, profileName, e.what());
                        return 0;
                    }
                }
                logger::warn("Unsupported JSON type for key '{}' in profile '{}'.", key, profileName);
                return 0;
            };

            auto profilesIt = root.find("profiles");
            if (profilesIt == root.end()) {
                profilesIt = root.find("customProfiles");
            }
            if (profilesIt == root.end() || !profilesIt->is_array() || !registerEntryFn_) {
                return;
            }

            std::size_t loadedCount = 0;
            for (std::size_t idx = 0; idx < profilesIt->size(); ++idx) {
                const auto& item = (*profilesIt)[idx];
                if (!item.is_object()) {
                    logger::warn("Skipping non-object entry at profiles[{}] in ModernizedMBBF.json.", idx);
                    continue;
                }
                const std::string name = item.value("name", "Custom Brawl");
                const std::string plugin = item.value("plugin", "");
                const RE::FormID questID = parseHexFormID(item, "questFormID", name);
                if (plugin.empty() || questID == 0) {
                    logger::warn("Skipping invalid custom profile '{}' (index {}): 'plugin' or 'questFormID' missing/invalid.",
                        name, idx);
                    continue;
                }
                const RE::FormID factionID = parseHexFormID(item, "factionFormID", name);
                const auto minStage = static_cast<std::uint16_t>(std::clamp(item.value("minStage", 1), 0, 0xFFFF));
                const auto maxStage = static_cast<std::uint16_t>(std::clamp(item.value("maxStage", 99), 0, 0xFFFF));
                const bool strictPlayerAlias = item.value("strictPlayerAlias", false);
                const bool pacifyTeammates = item.value("pacifyTeammates", true);
                const bool dynamicNoHit = item.value("dynamicNoHit", true);
                registerEntryFn_(name, plugin, questID, factionID, true, minStage, maxStage, strictPlayerAlias, pacifyTeammates, dynamicNoHit, true);
                ++loadedCount;
            }

            if (loadedCount > 0) {
                logger::info("Loaded {} custom profile(s) from ModernizedMBBF.json.", loadedCount);
            }
        }

        static void __stdcall RenderSettingsMenu()
        {
            auto* self = GetSingleton();
            MenuLocalization loc;
            std::string lang;
            {
                std::lock_guard lock(self->configMutex_);
                loc = self->locale_;
                lang = self->currentLanguage_;
            }

            ImGuiMCP::SeparatorText(loc.headerStatus.c_str());

            auto* player = RE::PlayerCharacter::GetSingleton();
            const auto* activeBrawl = self->FindActiveBrawl(player);
            if (activeBrawl) {
                ImGuiMCP::TextColored(
                    ImGuiMCP::ImVec4(0.35f, 0.95f, 0.45f, 1.0f),
                    "%s%s (Stage %u)",
                    loc.statusActive.c_str(),
                    activeBrawl->name.c_str(),
                    activeBrawl->GetEffectiveStage());
            } else if (self->HasLiveAutoOpponents()) {
                ImGuiMCP::TextColored(
                    ImGuiMCP::ImVec4(0.35f, 0.95f, 0.45f, 1.0f),
                    "%sAutoDetected (1v1)",
                    loc.statusActive.c_str());
            } else {
                ImGuiMCP::TextDisabled("%s", loc.statusIdle.c_str());
            }

            ImGuiMCP::Spacing();
            ImGuiMCP::SeparatorText(loc.headerGeneral.c_str());

            struct LangItem
            {
                const char* code;
                const char* label;
            };
            static constexpr LangItem kLanguages[] = {
                { "en", "English" },
                { "ru", "Русский" },
                { "zh", "Chinese (简体中文)" }
            };
            const char* currentLangLabel = "English";
            for (const auto& item : kLanguages) {
                if (lang == item.code) {
                    currentLangLabel = item.label;
                    break;
                }
            }
            if (ImGuiMCP::BeginCombo(loc.languageLabel.c_str(), currentLangLabel)) {
                for (const auto& item : kLanguages) {
                    const bool isSelected = (lang == item.code);
                    if (ImGuiMCP::Selectable(item.label, isSelected)) {
                        if (!isSelected) {
                            {
                                std::lock_guard lock(self->configMutex_);
                                self->currentLanguage_ = item.code;
                            }
                            logger::info("[Menu] Language changed -> '{}'.", item.code);
                            self->LoadLocalizationFile();
                            self->SaveConfigToJson();
                        }
                    }
                    if (isSelected) {
                        ImGuiMCP::SetItemDefaultFocus();
                    }
                }
                ImGuiMCP::EndCombo();
            }

            ImGuiMCP::Spacing();

            bool autoDetect = self->autoDetectEnabled_.load(std::memory_order_acquire);
            if (ImGuiMCP::Checkbox(loc.autoDetectLabel.c_str(), &autoDetect)) {
                self->autoDetectEnabled_.store(autoDetect, std::memory_order_release);
                logger::info("[Menu] 'Auto-Detect Unregistered Brawls' -> {}.", autoDetect ? "ENABLED" : "DISABLED");
                self->SaveConfigToJson();
            }
            ImGuiMCP::PushTextWrapPos(0.0f);
            ImGuiMCP::TextColored(ImGuiMCP::ImVec4(0.95f, 0.80f, 0.35f, 1.0f), "%s", loc.autoDetectDesc.c_str());
            ImGuiMCP::PopTextWrapPos();

            ImGuiMCP::Spacing();

            bool protectBystanders = self->protectBystandersEnabled_.load(std::memory_order_acquire);
            if (ImGuiMCP::Checkbox(loc.protectBystandersLabel.c_str(), &protectBystanders)) {
                self->protectBystandersEnabled_.store(protectBystanders, std::memory_order_release);
                logger::info("[Menu] 'Protect Bystanders, Followers & Pets' -> {}.", protectBystanders ? "ENABLED" : "DISABLED");
                self->RefreshActiveProtections();
                self->SaveConfigToJson();
            }
            ImGuiMCP::PushStyleColor(ImGuiMCP::ImGuiCol_Text, ImGuiMCP::ImVec4(0.65f, 0.65f, 0.65f, 1.0f));
            ImGuiMCP::TextWrapped("%s", loc.protectBystandersDesc.c_str());
            ImGuiMCP::PopStyleColor();

            ImGuiMCP::Spacing();

            ImGuiMCP::BeginDisabled(true);
            bool wipDisabled = false;
            ImGuiMCP::Checkbox(loc.disableBrawlRulesLabel.c_str(), &wipDisabled);
            ImGuiMCP::EndDisabled();
            ImGuiMCP::PushStyleColor(ImGuiMCP::ImGuiCol_Text, ImGuiMCP::ImVec4(0.65f, 0.65f, 0.65f, 1.0f));
            ImGuiMCP::TextWrapped("%s", loc.disableBrawlRulesDesc.c_str());
            ImGuiMCP::PopStyleColor();

            ImGuiMCP::Spacing();

            bool forceStrict = self->forceStrictMode_.load(std::memory_order_acquire);
            if (ImGuiMCP::Checkbox(loc.forceStrictLabel.c_str(), &forceStrict)) {
                self->forceStrictMode_.store(forceStrict, std::memory_order_release);
                logger::info("[Menu] 'Force Strict Mode' -> {}.", forceStrict ? "ENABLED" : "DISABLED");
                self->RefreshActiveProtections();
                self->SaveConfigToJson();
            }
            ImGuiMCP::PushStyleColor(ImGuiMCP::ImGuiCol_Text, ImGuiMCP::ImVec4(0.65f, 0.65f, 0.65f, 1.0f));
            ImGuiMCP::TextWrapped("%s", loc.forceStrictDesc.c_str());
            ImGuiMCP::PopStyleColor();

            ImGuiMCP::Spacing();
            ImGuiMCP::Separator();

            if (ImGuiMCP::Button(loc.btnReload.c_str())) {
                logger::info("[Menu] Reloading configuration and profiles from ModernizedMBBF.json.");
                self->LoadConfigAndLocalization(true);
                self->RefreshActiveProtections();
                self->statusFeedbackTime_ = std::chrono::steady_clock::now();
            }
            if (self->statusFeedbackTime_ != std::chrono::steady_clock::time_point{} &&
                (std::chrono::steady_clock::now() - self->statusFeedbackTime_ < std::chrono::seconds(3))) {
                ImGuiMCP::SameLine();
                ImGuiMCP::TextColored(ImGuiMCP::ImVec4(0.45f, 0.90f, 0.55f, 1.0f), "%s", loc.reloadedMsg.c_str());
            }
        }

        void RegisterMenuFramework()
        {
            if (!SKSEMenuFramework::IsInstalled()) {
                return;
            }
            SKSEMenuFramework::SetSection("Modernized MBBF");
            SKSEMenuFramework::AddSectionItem("Settings", RenderSettingsMenu);
        }

        bool IsPlayerCompanion(RE::Actor* a_actor) const
        {
            if (!a_actor || a_actor->IsPlayerRef()) {
                return false;
            }
            if (a_actor->IsPlayerTeammate()) {
                return true;
            }
            if (currentFollowerFaction_ && a_actor->IsInFaction(currentFollowerFaction_)) {
                return true;
            }
            if (nffFollowerFaction_ && a_actor->IsInFaction(nffFollowerFaction_)) {
                return true;
            }
            return false;
        }

        bool MarkCombatantArmed(RE::FormID a_formID, bool a_inCombat)
        {
            const auto now = std::chrono::steady_clock::now();
            std::unique_lock lock(autoDetectedMutex_);
            const bool erased = autoDetectedOpponents_.erase(a_formID) > 0;
            if (a_inCombat) {
                armedInCurrentCombat_.insert(a_formID);
            }
            autoDetectBlacklist_[a_formID] = now + kArmedOpponentBlacklistDuration;
            return erased;
        }

        bool ClearCombatantOnCombatExit(RE::FormID a_formID)
        {
            std::unique_lock lock(autoDetectedMutex_);
            armedInCurrentCombat_.erase(a_formID);
            return autoDetectedOpponents_.erase(a_formID) > 0;
        }

        void PruneAutoDetectedLocked(std::chrono::steady_clock::time_point a_now)
        {
            for (auto it = armedInCurrentCombat_.begin(); it != armedInCurrentCombat_.end();) {
                auto* npc = RE::TESForm::LookupByID<RE::Actor>(*it);
                if (!npc || npc->IsDead() || !npc->IsInCombat()) {
                    it = armedInCurrentCombat_.erase(it);
                } else {
                    ++it;
                }
            }

            for (auto it = autoDetectBlacklist_.begin(); it != autoDetectBlacklist_.end();) {
                auto* npc = RE::TESForm::LookupByID<RE::Actor>(it->first);
                if (!npc || npc->IsDead()) {
                    it = autoDetectBlacklist_.erase(it);
                } else if (!IsActorUnarmedAndNoSpell(npc)) {
                    it->second = a_now + kArmedOpponentBlacklistDuration;
                    ++it;
                } else if (a_now >= it->second) {
                    it = autoDetectBlacklist_.erase(it);
                } else {
                    ++it;
                }
            }

            for (auto it = autoDetectedOpponents_.begin(); it != autoDetectedOpponents_.end();) {
                auto* npc = RE::TESForm::LookupByID<RE::Actor>(it->first);
                if (!npc || npc->IsDead()) {
                    it = autoDetectedOpponents_.erase(it);
                } else if (!IsActorUnarmedAndNoSpell(npc)) {
#if DIAG_BUILD
                    logger::info("DIAG AUTO-DETECT ABORT (equipped weapon/spell): '{}' [{:08X}]",
                        npc->GetName(), npc->GetFormID());
#endif
                    armedInCurrentCombat_.insert(it->first);
                    autoDetectBlacklist_[it->first] = a_now + kArmedOpponentBlacklistDuration;
                    it = autoDetectedOpponents_.erase(it);
                } else if (npc->IsInCombat()) {
                    it->second = a_now;
                    ++it;
                } else if (a_now - it->second >= kAutoDetectGraceWindow) {
                    it = autoDetectedOpponents_.erase(it);
                } else {
                    ++it;
                }
            }
        }

        bool IsRegisteredBrawlActor(RE::Actor* a_actor) const
        {
            if (!a_actor) {
                return false;
            }
            std::shared_lock lock(entriesMutex_);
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

        bool HasActiveRegisteredBrawl() const
        {
            std::shared_lock lock(entriesMutex_);
            for (const auto& entry : entries_) {
                if (entry.quest && (entry.quest->IsRunning() || entry.hasEventStage.load(std::memory_order_acquire))) {
                    const auto stage = entry.GetEffectiveStage();
                    if (stage >= entry.minStage && stage <= entry.maxStage) {
                        return true;
                    }
                }
            }
            return false;
        }

        bool IsLikelyUnregisteredPlayerBrawl(RE::PlayerCharacter* a_player, RE::Actor* a_npc) const
        {
            if (!a_player || !a_npc || a_npc->IsGuard() || IsPlayerCompanion(a_npc) || a_npc->IsDead()) {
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
                if (auto* npc = RE::TESForm::LookupByID<RE::Actor>(id); npc && !npc->IsDead() && IsActorUnarmedAndNoSpell(npc)) {
                    if (npc->IsInCombat() || (now - addedAt < kAutoDetectGraceWindow)) {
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
                        if (auto* npc = RE::TESForm::LookupByID<RE::Actor>(id); npc && !npc->IsDead() && IsActorUnarmedAndNoSpell(npc)) {
                            if (npc->IsInCombat() || (now - addedAt < kAutoDetectGraceWindow)) {
                                return true;
                            }
                        }
                    }
                } else if (auto it = autoDetectedOpponents_.find(a_actor->GetFormID()); it != autoDetectedOpponents_.end()) {
                    return !a_actor->IsDead() &&
                        IsActorUnarmedAndNoSpell(a_actor) &&
                        (a_actor->IsInCombat() || (now - it->second < kAutoDetectGraceWindow));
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
                        if (auto* npc = RE::TESForm::LookupByID<RE::Actor>(id); npc && !npc->IsDead() && IsActorUnarmedAndNoSpell(npc)) {
                            if (npc->IsInCombat() || (now - addedAt < kAutoDetectGraceWindow)) {
                                return true;
                            }
                        }
                    }
                } else if (auto it = autoDetectedOpponents_.find(a_target->GetFormID()); it != autoDetectedOpponents_.end()) {
                    return !a_target->IsDead() &&
                        IsActorUnarmedAndNoSpell(a_target) &&
                        (a_target->IsInCombat() || (now - it->second < kAutoDetectGraceWindow));
                }
            }
            return false;
        }

        void RefreshActiveProtections()
        {
            const auto now = std::chrono::steady_clock::now();

            const bool registeredActive = HasActiveRegisteredBrawl();
            const bool wasRegisteredActive = hadActiveRegisteredBrawl_.exchange(registeredActive, std::memory_order_acq_rel);

            {
                std::unique_lock lock(autoDetectedMutex_);
                if (wasRegisteredActive && !registeredActive) {
                    lastRegisteredBrawlEndTime_ = now;
#if DIAG_BUILD
                    logger::info("DIAG AUTO-DETECT COOLDOWN: started ({:.1f}s) after registered brawl ended.",
                        std::chrono::duration<double>(kPostBrawlAutoCooldown).count());
#endif
                }
                if (registeredActive && !autoDetectedOpponents_.empty()) {
                    autoDetectedOpponents_.clear();
                }
                PruneAutoDetectedLocked(now);
            }

            if (!wasRegisteredActive && registeredActive) {
                QueuePacifyAllCompanions();
            }

            const bool hasAutoOpponents = HasLiveAutoOpponents();
            const bool anyActive = registeredActive || hasAutoOpponents;
            hasActiveProtections_.store(anyActive, std::memory_order_release);

            auto* player = RE::PlayerCharacter::GetSingleton();
            const auto* playerBrawl = FindActiveBrawl(player);
            const bool shouldProtectMagic = (playerBrawl != nullptr && playerBrawl->dynamicNoHit) || hasAutoOpponents;
            const bool shouldSuppressStrictHazards =
                (playerBrawl != nullptr && (playerBrawl->strictPlayerAlias || forceStrictMode_.load(std::memory_order_acquire)));

            const bool magicChanged = (magicProtectionActive_.exchange(shouldProtectMagic) != shouldProtectMagic);
            const bool strictChanged = (strictHazardsSuppressed_.exchange(shouldSuppressStrictHazards) != shouldSuppressStrictHazards);
            if (!magicChanged && !strictChanged) {
                return;
            }

            const auto gen = protectionGen_.load();
            if (auto* tasks = SKSE::GetTaskInterface()) {
                tasks->AddTask([this, gen, magicChanged, shouldProtectMagic, strictChanged, shouldSuppressStrictHazards]() {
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
#if DIAG_BUILD
                        logger::info("DIAG PROTECTION: dynamic kNoHitEvent {} ({} effects).",
                            shouldProtectMagic ? "ENABLED for active brawl" : "DISABLED (restored)",
                            patchedEffects_.size());
#endif
                    }
                    if (strictChanged) {
                        for (const auto& item : harmlessExplosions_) {
                            if (item.explosion) {
                                item.explosion->data.radius = shouldSuppressStrictHazards ? 0.0f : item.originalRadius;
                            }
                        }
#if DIAG_BUILD
                        logger::info("DIAG STRICT HAZARDS: {} ({} explosions, {} hook-filtered projectiles).",
                            shouldSuppressStrictHazards ? "ENABLED" : "DISABLED",
                            harmlessExplosions_.size(),
                            harmlessProjectiles_.size());
#endif
                    }
                });
            }
        }

        const BrawlEntry* FindActiveBrawl(RE::Actor* a_actor) const
        {
            if (!a_actor) {
                return nullptr;
            }
            std::shared_lock lock(entriesMutex_);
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

#if DIAG_BUILD
        void LogCompanionAggroThrottled(RE::Actor* a_companion, RE::Actor* a_target, bool a_unpacified)
        {
            using clock = std::chrono::steady_clock;
            const auto now = clock::now();
            const auto id = a_companion->GetFormID();
            {
                std::lock_guard lock(diagLogMutex_);
                auto it = lastCompanionLog_.find(id);
                if (it != lastCompanionLog_.end() && (now - it->second < std::chrono::seconds(5))) {
                    return;
                }
                lastCompanionLog_[id] = now;
            }
            const auto* brawl = FindActiveBrawl(a_target);
            logger::info("DIAG COMPANION AGGRO{}: '{}' -> '{}' | weaponDrawn={} | profile='{}' stage={}",
                a_unpacified ? " (unpacified)" : "",
                a_companion->GetName(),
                a_target->GetName(),
                a_target->IsWeaponDrawn(),
                brawl ? brawl->name : "AutoDetected",
                brawl ? brawl->GetEffectiveStage() : 0);
        }

        void LogBystanderHitThrottled(RE::Actor* a_aggressor, RE::Actor* a_bystander, RE::TESForm* a_source, RE::FormID a_sourceID)
        {
            using clock = std::chrono::steady_clock;
            const auto now = clock::now();
            const std::uint64_t key = (static_cast<std::uint64_t>(a_aggressor->GetFormID()) << 32) | a_bystander->GetFormID();
            {
                std::lock_guard lock(diagLogMutex_);
                auto it = lastBystanderLog_.find(key);
                if (it != lastBystanderLog_.end() && (now - it->second < std::chrono::seconds(1))) {
                    return;
                }
                lastBystanderLog_[key] = now;
            }
            const auto* brawl = FindActiveBrawl(a_aggressor);
            logger::info("DIAG BYSTANDER HIT: '{}' -> '{}' [{:08X}] | source='{}' [{:08X}] | profile='{}' stage={}",
                a_aggressor->GetName(),
                a_bystander->GetName(),
                a_bystander->GetFormID(),
                a_source ? a_source->GetName() : "Unarmed",
                a_sourceID,
                brawl ? brawl->name : "AutoDetected",
                brawl ? brawl->GetEffectiveStage() : 0);
        }

        bool ShouldLogBlockedEffectThrottled(RE::FormID a_mgefID, RE::FormID a_targetID)
        {
            using clock = std::chrono::steady_clock;
            const auto now = clock::now();
            const std::uint64_t key = (static_cast<std::uint64_t>(a_mgefID) << 32) | a_targetID;
            std::lock_guard lock(diagLogMutex_);
            auto it = lastBlockedEffectLog_.find(key);
            if (it != lastBlockedEffectLog_.end() && (now - it->second < std::chrono::seconds(1))) {
                return false;
            }
            lastBlockedEffectLog_[key] = now;
            return true;
        }
#endif

        void QueuePacifyAllCompanions()
        {
            bool expected = false;
            if (!pacifyAllQueued_.compare_exchange_strong(expected, true)) {
                return;
            }
            const auto gen = protectionGen_.load();
            if (auto* tasks = SKSE::GetTaskInterface()) {
                tasks->AddTask([this, gen]() {
                    pacifyAllQueued_.store(false);
                    if (protectionGen_.load() != gen) {
                        return;
                    }
                    if (auto* processLists = RE::ProcessLists::GetSingleton()) {
                        for (auto& handle : processLists->highActorHandles) {
                            if (auto actor = handle.get()) {
                                if (actor->IsPlayerRef() || !IsPlayerCompanion(actor.get()) || !actor->IsInCombat()) {
                                    continue;
                                }
                                if (FindActiveBrawl(actor.get()) != nullptr) {
                                    continue;
                                }
                                auto combatTarget = actor->GetActorRuntimeData().currentCombatTarget.get();
                                if (combatTarget && ShouldPacifyAgainstTarget(combatTarget.get())) {
                                    if (actor->IsWeaponDrawn()) {
                                        actor->DrawWeaponMagicHands(false);
                                    }
                                    actor->StopCombat();
#if DIAG_BUILD
                                    logger::info("DIAG COMPANION PACIFY (initial sweep): stopped combat for teammate '{}' against '{}'.",
                                        actor->GetName(), combatTarget->GetName());
#endif
                                }
                            }
                        }
                    }
                });
            } else {
                pacifyAllQueued_.store(false);
            }
        }

        void QueuePacifyCompanion(RE::ActorHandle a_companionHandle)
        {
            if (!a_companionHandle) {
                return;
            }

            {
                std::lock_guard lock(diagLogMutex_);
                if (!queuedPacifyHandles_.insert(a_companionHandle.native_handle()).second) {
                    return;
                }
            }

            const auto gen = protectionGen_.load();
            if (auto* tasks = SKSE::GetTaskInterface()) {
                tasks->AddTask([this, gen, a_companionHandle]() {
                    {
                        std::lock_guard lock(diagLogMutex_);
                        queuedPacifyHandles_.erase(a_companionHandle.native_handle());
                    }
                    if (protectionGen_.load() != gen) {
                        return;
                    }
                    auto actor = a_companionHandle.get();
                    if (!actor || actor->IsPlayerRef() || !IsPlayerCompanion(actor.get()) || !actor->IsInCombat()) {
                        return;
                    }
                    if (FindActiveBrawl(actor.get()) != nullptr) {
                        return;
                    }
                    auto combatTarget = actor->GetActorRuntimeData().currentCombatTarget.get();
                    if (combatTarget && ShouldPacifyAgainstTarget(combatTarget.get())) {
                        if (actor->IsWeaponDrawn()) {
                            actor->DrawWeaponMagicHands(false);
                        }
                        actor->StopCombat();
#if DIAG_BUILD
                        logger::info("DIAG COMPANION PACIFY: stopped combat for teammate '{}' against '{}'.",
                            actor->GetName(), combatTarget->GetName());
#endif
                    }
                });
            } else {
                std::lock_guard lock(diagLogMutex_);
                queuedPacifyHandles_.erase(a_companionHandle.native_handle());
            }
        }

        void QueuePacifyActor(RE::ActorHandle a_actorHandle)
        {
            if (!a_actorHandle) {
                return;
            }

            {
                std::lock_guard lock(diagLogMutex_);
                if (!queuedPacifyHandles_.insert(a_actorHandle.native_handle()).second) {
                    return;
                }
            }

            const auto gen = protectionGen_.load();
            if (auto* tasks = SKSE::GetTaskInterface()) {
                tasks->AddTask([this, gen, a_actorHandle]() {
                    {
                        std::lock_guard lock(diagLogMutex_);
                        queuedPacifyHandles_.erase(a_actorHandle.native_handle());
                    }
                    if (protectionGen_.load() != gen) {
                        return;
                    }
                    auto actor = a_actorHandle.get();
                    if (!actor || actor->IsPlayerRef() || !actor->IsInCombat()) {
                        return;
                    }
                    if (actor->IsWeaponDrawn()) {
                        actor->DrawWeaponMagicHands(false);
                    }
                    actor->StopCombat();
                });
            } else {
                std::lock_guard lock(diagLogMutex_);
                queuedPacifyHandles_.erase(a_actorHandle.native_handle());
            }
        }

        void QueuePacifyQuestParticipants(RE::TESQuest* a_quest)
        {
            if (!a_quest) {
                return;
            }
            const auto gen = protectionGen_.load();
            if (auto* tasks = SKSE::GetTaskInterface()) {
                tasks->AddTask([this, gen, a_quest]() {
                    if (protectionGen_.load() != gen) {
                        return;
                    }
                    if (auto* processLists = RE::ProcessLists::GetSingleton()) {
                        for (auto& handle : processLists->highActorHandles) {
                            if (auto actor = handle.get()) {
                                if (!actor->IsPlayerRef() && actor->IsInCombat()) {
                                    const auto* brawl = FindActiveBrawl(actor.get());
                                    if (brawl && brawl->quest == a_quest) {
                                        if (actor->IsWeaponDrawn()) {
                                            actor->DrawWeaponMagicHands(false);
                                        }
                                        actor->StopCombat();
                                    }
                                }
                            }
                        }
                    }
                });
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
                        auto* casterActor = a_data.caster ? a_data.caster->As<RE::Actor>() : nullptr;
                        auto* player = RE::PlayerCharacter::GetSingleton();

                        if (!activeBrawl && !isAutoBrawl) {
                            if (self->protectBystandersEnabled_.load(std::memory_order_acquire) &&
                                casterActor &&
                                (casterActor == player || self->IsPlayerCompanion(casterActor) || self->IsProtectedBrawlParticipant(casterActor)) &&
                                IsNonHostileLivingActor(targetActor, player)) {
                                return false;
                            }
                            return true;
                        }

                        if (activeBrawl || isAutoBrawl) {
                            const bool strictAlias = (activeBrawl && activeBrawl->strictPlayerAlias) ||
                                self->forceStrictMode_.load(std::memory_order_acquire);

                            if (activeBrawl &&
                                activeBrawl->quest &&
                                activeBrawl->quest->GetFormID() == kVilkasTrainingQuestFormID &&
                                activeBrawl->GetEffectiveStage() == 100 &&
                                !targetActor->IsPlayerRef() &&
                                self->IsVilkasWarningSpeaking()) {
                                if (casterActor && (casterActor == player || self->IsPlayerCompanion(casterActor))) {
                                    return false;
                                }
                            }

                            if (activeBrawl && !activeBrawl->dynamicNoHit && !strictAlias) {
                                return true;
                            }

                            auto* mgef = a_data.effect->baseEffect;
                            const bool isSelfCast = casterActor && casterActor == targetActor;

                            if (!strictAlias && (casterActor == nullptr || isSelfCast)) {
                                return true;
                            }

                            const bool fromPlayerOrTeam = casterActor && (casterActor == player || self->IsPlayerCompanion(casterActor));
                            const bool fromBrawlParticipant =
                                fromPlayerOrTeam ||
                                isSelfCast ||
                                (casterActor && self->IsProtectedBrawlParticipant(casterActor));

                            const bool hasNoHitFlag = mgef->data.flags.any(RE::EffectSetting::EffectSettingData::Flag::kNoHitEvent);
                            const bool isInDynamicList = std::binary_search(self->patchedEffects_.begin(), self->patchedEffects_.end(), mgef);

                            const bool blockNoHit = strictAlias
                                ? ((hasNoHitFlag || isInDynamicList) && (fromBrawlParticipant || casterActor == nullptr))
                                : (!hasNoHitFlag && isInDynamicList && fromPlayerOrTeam);

                            const bool isEnvNonLethal =
                                strictAlias &&
                                casterActor == nullptr &&
                                !IsVitalAttribute(mgef->data.primaryAV) &&
                                !IsVitalAttribute(mgef->data.secondaryAV);

                            const bool blockHarmlessPhysics =
                                isEnvNonLethal ||
                                ((strictAlias ? fromBrawlParticipant : fromPlayerOrTeam) && IsHarmlessEnvironmentalOrItemEffect(mgef));

                            if (blockNoHit || blockHarmlessPhysics) {
#if DIAG_BUILD
                                if (self->ShouldLogBlockedEffectThrottled(mgef->GetFormID(), targetActor->GetFormID())) {
                                    const auto& flags = mgef->data.flags;
                                    logger::info("DIAG BLOCKED: '{}' [{:08X}] on '{}' | caster='{}' | arch={} av={} cost={:.1f} | NoHit={} Hostile={} Detrim={} | profile='{}' stage={}",
                                        mgef->GetName(),
                                        mgef->GetFormID(),
                                        targetActor->GetName(),
                                        casterActor ? casterActor->GetName() : "None/Env",
                                        static_cast<int>(mgef->data.archetype),
                                        static_cast<int>(mgef->data.primaryAV),
                                        mgef->data.baseCost,
                                        flags.any(RE::EffectSetting::EffectSettingData::Flag::kNoHitEvent),
                                        flags.any(RE::EffectSetting::EffectSettingData::Flag::kHostile),
                                        flags.any(RE::EffectSetting::EffectSettingData::Flag::kDetrimental),
                                        activeBrawl ? activeBrawl->name : "AutoDetected",
                                        activeBrawl ? activeBrawl->GetEffectiveStage() : 0);
                                }
#endif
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

        static bool ShouldSuppressProjectileHit(RE::Projectile* a_proj)
        {
            auto* self = GetSingleton();
            if (!self->strictHazardsSuppressed_.load(std::memory_order_acquire) || !a_proj) {
                return false;
            }
            auto* baseProj = a_proj->GetProjectileBase();
            if (!baseProj || !self->harmlessProjectiles_.contains(baseProj)) {
                return false;
            }
#if DIAG_BUILD
            if (self->ShouldLogBlockedEffectThrottled(baseProj->GetFormID(), 0)) {
                logger::info("DIAG PROJECTILE HIT BLOCKED: '{}' [{:08X}]",
                    baseProj->GetName(),
                    baseProj->GetFormID());
            }
#endif
            return true;
        }

        template <std::size_t Index>
        static bool Thunk_ProjectileHandleHits(RE::Projectile* a_this, RE::hkpCollidable* a_collidable)
        {
            if (ShouldSuppressProjectileHit(a_this)) {
                return false;
            }
            return funcProjHandleHits_[Index](a_this, a_collidable);
        }

        static void InstallProjectileHooks()
        {
            REL::Relocation<std::uintptr_t> vtblMissile{ RE::VTABLE_MissileProjectile[0] };
            funcProjHandleHits_[0] = vtblMissile.write_vfunc(kProjectileHandleHitsVFuncIndex, Thunk_ProjectileHandleHits<0>);

            REL::Relocation<std::uintptr_t> vtblCone{ RE::VTABLE_ConeProjectile[0] };
            funcProjHandleHits_[1] = vtblCone.write_vfunc(kProjectileHandleHitsVFuncIndex, Thunk_ProjectileHandleHits<1>);

            REL::Relocation<std::uintptr_t> vtblBeam{ RE::VTABLE_BeamProjectile[0] };
            funcProjHandleHits_[2] = vtblBeam.write_vfunc(kProjectileHandleHitsVFuncIndex, Thunk_ProjectileHandleHits<2>);

            REL::Relocation<std::uintptr_t> vtblFlame{ RE::VTABLE_FlameProjectile[0] };
            funcProjHandleHits_[3] = vtblFlame.write_vfunc(kProjectileHandleHitsVFuncIndex, Thunk_ProjectileHandleHits<3>);
        }

        static void Thunk_ProcessHit(RE::Actor* a_target, RE::HitData& a_hitData)
        {
            auto* self = GetSingleton();
            if (self->hasActiveProtections_.load(std::memory_order_acquire) && a_target) {
                auto aggressorPtr = a_hitData.aggressor.get();
                auto* aggressor = aggressorPtr.get();
                auto* player = RE::PlayerCharacter::GetSingleton();

                if (aggressor) {
                    const bool aggrIsParticipant = self->IsProtectedBrawlParticipant(aggressor);
                    const bool targIsParticipant = self->IsProtectedBrawlParticipant(a_target);

                    if (self->protectBystandersEnabled_.load(std::memory_order_acquire)) {
                        const bool aggrIsSide = aggrIsParticipant || self->IsPlayerCompanion(aggressor);
                        const bool targIsSide = targIsParticipant || self->IsPlayerCompanion(a_target);

                        if (aggrIsSide && !targIsParticipant && IsNonHostileLivingActor(a_target, player)) {
                            return;
                        }
                        if (targIsSide && !aggrIsParticipant && IsNonHostileLivingActor(aggressor, player)) {
                            return;
                        }
                    }
                }
            }
            funcProcessHit_(a_target, a_hitData);
        }

        static void InstallHitHook()
        {
            REL::Relocation<std::uintptr_t> hookAddr{ RELOCATION_ID(37673, 38627), REL::VariantOffset(0x3C0, 0x4A8, 0x3C0) };
            const auto targetAddr = hookAddr.address();
            const auto opcode = *reinterpret_cast<const std::uint8_t*>(targetAddr);
            if (opcode != 0xE8) {
                logger::error("InstallHitHook: unexpected opcode 0x{:02X} at 0x{:X}; skipping bystander hook.", opcode, targetAddr);
                return;
            }
            SKSE::AllocTrampoline(14);
            auto& trampoline = SKSE::GetTrampoline();
            funcProcessHit_ = trampoline.write_call<5>(targetAddr, Thunk_ProcessHit);
        }

        static inline REL::Relocation<decltype(Thunk_CharacterAddTarget)> funcChar_;
        static inline REL::Relocation<decltype(Thunk_PlayerAddTarget)> funcPlayer_;
        static inline REL::Relocation<decltype(Thunk_ProjectileHandleHits<0>)> funcProjHandleHits_[4];
        static inline REL::Relocation<decltype(Thunk_ProcessHit)> funcProcessHit_;

        RE::BGSKeyword* actorTypeNpcKeyword_{ nullptr };
        RE::TESFaction* currentFollowerFaction_{ nullptr };
        RE::TESFaction* nffFollowerFaction_{ nullptr };
        RegisterEntryCallback registerEntryFn_;
        mutable std::shared_mutex entriesMutex_;
        std::vector<BrawlEntry> entries_;
        std::vector<RE::EffectSetting*> patchedEffects_;
        std::vector<HarmlessExplosion> harmlessExplosions_;
        std::unordered_set<RE::BGSProjectile*> harmlessProjectiles_;
        std::mutex configMutex_;
        std::string currentLanguage_{ "en" };
        MenuLocalization locale_;
        std::chrono::steady_clock::time_point statusFeedbackTime_{};
        std::mutex diagLogMutex_;
#if DIAG_BUILD
        std::unordered_map<RE::FormID, std::chrono::steady_clock::time_point> lastCompanionLog_;
        std::unordered_map<std::uint64_t, std::chrono::steady_clock::time_point> lastBlockedEffectLog_;
        std::unordered_map<std::uint64_t, std::chrono::steady_clock::time_point> lastBystanderLog_;
#endif
        std::unordered_set<std::uint32_t> queuedPacifyHandles_;
        std::atomic<bool> autoDetectEnabled_{ true };
        std::atomic<bool> protectBystandersEnabled_{ true };
        std::atomic<bool> forceStrictMode_{ false };
        std::atomic<bool> hadActiveRegisteredBrawl_{ false };
        std::atomic<bool> pacifyAllQueued_{ false };
        bool IsVilkasWarningSpeaking() const
        {
            const auto endMs = vilkasSpeechEndTimeMs_.load(std::memory_order_acquire);
            if (endMs == 0) {
                return false;
            }
            const auto nowMs = std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::steady_clock::now().time_since_epoch()).count();
            return nowMs < endMs;
        }
        mutable std::shared_mutex autoDetectedMutex_;
        std::unordered_map<RE::FormID, std::chrono::steady_clock::time_point> autoDetectedOpponents_;
        std::unordered_set<RE::FormID> armedInCurrentCombat_;
        std::unordered_map<RE::FormID, std::chrono::steady_clock::time_point> autoDetectBlacklist_;
        std::chrono::steady_clock::time_point lastRegisteredBrawlEndTime_{};
        std::atomic<std::int64_t> vilkasSpeechEndTimeMs_{ 0 };
        std::atomic<bool> hasActiveProtections_{ false };
        std::atomic<bool> magicProtectionActive_{ false };
        std::atomic<bool> strictHazardsSuppressed_{ false };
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

        for (auto* spell : dataHandler->GetFormArray<RE::SpellItem>()) {
            if (spell && spell->GetSpellType() == RE::MagicSystem::SpellType::kAbility) {
                collectSpellEffects(spell, abilityCount);
            }
        }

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
            UniversalBrawlGuard::GetSingleton()->ResetProtections("kPreLoadGame");
        } else if (a_msg->type == SKSE::MessagingInterface::kNewGame) {
            UniversalBrawlGuard::GetSingleton()->ResetProtections("kNewGame");
        } else if (a_msg->type == SKSE::MessagingInterface::kPostLoadGame) {
            UniversalBrawlGuard::GetSingleton()->OnPostLoadGame();
        }
    }
}

extern "C" __declspec(dllexport) bool SKSEAPI SKSEPlugin_Load(const SKSE::LoadInterface* a_skse)
{
    SKSE::Init(a_skse);
    SetupLog();
#if DIAG_BUILD
    logger::info("ModernizedMBBF v1.0.3-diag loaded.");
#else
    logger::info("ModernizedMBBF v1.0.3 loaded.");
#endif
    if (const auto* messaging = SKSE::GetMessagingInterface()) {
        messaging->RegisterListener("SKSE", OnMessage);
    }
    return true;
}
