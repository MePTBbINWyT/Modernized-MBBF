# Modernized MBBF (Modern Brawl Bug Fix SKSE) v1.0.2

---

## [RU] ОПИСАНИЕ *(ENG is below)*

Нативный SKSE-плагин (`C++` / `CommonLibSSE-NG`), устраняющий известный **Brawl Bug** в Skyrim на уровне движка — без единого `.esp`/`.esl` файла и без перезаписи ванильных Papyrus-скриптов.

### Что нового в v1.0.2:
* **Улучшена совместимость с тренировкой Вилкаса (`C00VilkasTrainingQuest`, `0x0A3EBC`):** расширен диапазон стадий до `10..199` и отключено вмешательство в AI-пакеты участников спарринга, сохранив тихую фильтрацию фоновых плащей в хуке `AddTarget` (поведение Вилкаса после магии или криков теперь на 100% соответствует USSEP).
* **Улучшено усмирение напарников:** убран глобальный сброс тревоги (`StopAlarmOnActor`), из-за которого у противников в дуэлях могли сбиваться AI-пакеты удержания цели.
* **Мгновенное восстановление защиты после загрузки:** добавлена реактивация защиты при загрузке сохранения, сделанного посреди зарегистрированной дуэли (`kPostLoadGame`).
* **Новые настройки в `ModernizedMBBF.json`:** добавлен глобальный переключатель `"autoDetectBrawls": true/false` (позволяет отключить автодетект уличных драк) и флаг `"dynamicNoHit"` для профилей.
* **Внутренние улучшения:** кэширование `ActorTypeNPC`, фильтрация эффектов архетипа `kDualValueModifier` и вынос именованных констант.

### Что делает плагин:
1. **Динамическая защита магических эффектов (`kNoHitEvent`):**
   При загрузке игры сканирует весь порядок загрузки и индексирует невраждебные плащи, скриптовые ауры, расовые и предметные способности, а также триггеры перков (*Ordinator* / *Vokrii* / *Adamant* и др.). Флаг `kNoHitEvent` включается **ТОЛЬКО на время активной кулачной дуэли** и мгновенно снимается после её окончания, поэтому вне поединков любые сторонние моды (*Wildcat*, *Wet and Cold*, *Wounds* и др.) работают в 100% оригинальном режиме.
2. **Умная фильтрация наложения эффектов (хук `MagicTarget::AddTarget`):**
   На уровне движка отсекает скрытые триггеры перков, комбат-модов (*For Honor* / *MVC* / *BFCO*) и тики невраждебных плащей во время боя, при этом сохраняя иммерсивные эффекты окружения (например, разбиваемые бутылки *SIMP*) и честные правила дуэли (доставание оружия, боевая магия или враждебные ауры по-прежнему засчитываются как жульничество при наличии у них соответствующих флагов).
3. **Успокоение спутников:**
   Мгновенно останавливает напарников (включая *NFF* / *AFT* / *EFF*) и убирает их оружие/магию, если они пытаются влезть в ваш поединок один на один и превратить его в резню.
4. **Поддержка ванили, модов и пользовательского JSON-конфига:**
   * Встроенные профили для всех таверн/городов (`DGIntimidateQuest`), тренировки с Вилкасом, поединков Соратников, спаррингов Клинков, сцен в Йоррваскре / Виндхельме и дуэли с Габриэлем в *Falskaar* (со спецзащитой `strictPlayerAlias`).
   * Автоматическое покрытие большинства модовых дуэлей (*3DNPC*, *Bruma*, *Wyrmstooth* и др.) через встроенный авто-детектор безоружных поединков.
   * Внешний конфиг `Data\SKSE\Plugins\ModernizedMBBF.json` для ручного добавления нестандартных пользовательских квестов.

### Требования:
* Skyrim SE (`1.5.97`), AE (`1.6.x` / `1.6.1170+`), GOG (`1.6.1179` / `1.7.104`) или VR
* SKSE64
* Address Library for SKSE Plugins

### Установка:
Установите готовый релизный архив из раздела **Releases** через Mod Organizer 2 или Vortex (или скопируйте папку `SKSE` в папку `Data` вашей игры). Не занимает слот плагина и безопасно ставится/удаляется в середине прохождения.

### Настройка кастомных дуэлей (`Data\SKSE\Plugins\ModernizedMBBF.json`):
В большинстве случаев настраивать ничего не нужно — плагин сам подхватывает модовые кулачные бои. Добавить квест в JSON стоит только для редких исключений, которые авто-детектор пропускает намеренно:
1. Спарринги и дуэли на тренировочном/деревянном оружии (не на кулаках).
2. Дружеские поединки со стражниками или вашими собственными напарниками.
3. Квесты со сломанным фильтром на алиасе игрока (как в *Falskaar*) или сценарные бои, где не нужно усыплять спутников.

**Пример конфига:**
```json
{
  "autoDetectBrawls": true,
  "profiles": [
    {
      "name": "Название дуэли",
      "plugin": "НазваниеМода.esp",
      "questFormID": "000800",
      "factionFormID": "000801",
      "minStage": 10,
      "maxStage": 99,
      "strictPlayerAlias": false,
      "pacifyTeammates": true,
      "dynamicNoHit": true
    }
  ]
}
```
* `autoDetectBrawls` — глобальный переключатель авто-детектора незарегистрированных уличных драк (по умолчанию `true`).
* `questFormID` / `factionFormID` — локальные FormID из SSEEdit (без первых 2 цифр индекса загрузки; если фракции нет, укажите `"000000"` — сработает поиск по алиасам квеста).
* `strictPlayerAlias` — ставьте `true` только для модов со сломанным фильтром на алиасе игрока (как в *Falskaar*).
* `pacifyTeammates` — ставьте `false` для сценарных боёв, где спутники должны продолжать помогать вам (например, преследование убийцы).
* `dynamicNoHit` — управляет временным включением `kNoHitEvent` для профиля (по умолчанию `true`; ставьте `false` для спаррингов, где нужна только тихая фильтрация `AddTarget` без изменения флагов эффектов).

### Лог работы:
`Documents\My Games\Skyrim Special Edition\SKSE\ModernizedMBBF.log`

---

### Сборка из исходников:
1. Установите **Visual Studio 2022 / 2026** (с компонентом *Разработка классических приложений на C++*) и **vcpkg** (пропишите переменную среды `VCPKG_ROOT`).
2. Откройте **Developer PowerShell for VS** (64-bit) в корне репозитория и выполните:
   ```powershell
   cmake --preset release-msvc
   cmake --build --preset release-msvc
   ```
3. Скомпилированный плагин появится по пути `build/release-msvc/ModernizedMBBF.dll`.

---

## [EN] DESCRIPTION *(RU is above)*

A native C++ (`CommonLibSSE-NG`) SKSE plugin that resolves the infamous Skyrim **Brawl Bug** at the engine level — without taking up an ESP/ESL plugin slot or overwriting vanilla Papyrus scripts.

### What's New in v1.0.2:
* **Refined Vilkas Sparring Handling (`C00VilkasTrainingQuest`, `0x0A3EBC`):** expanded active stage coverage to `10..199` and avoided interfering with sparring AI packages while keeping silent `AddTarget` cloak filtering intact (Vilkas now behaves 1:1 like clean USSEP after magic or shouts).
* **Improved Companion Pacification:** removed global `StopAlarmOnActor()` calls that could reset combat target-holding AI packages on duel opponents.
* **Mid-Brawl Save Load Protection:** added instant protection restoration when loading a save made mid-brawl (`kPostLoadGame`).
* **New Config Options in `ModernizedMBBF.json`:** added global `"autoDetectBrawls": true/false` toggle and per-profile `"dynamicNoHit"` flag.
* **Under-the-hood Improvements:** cached `ActorTypeNPC` keyword lookup, added `kDualValueModifier` archetype filtering, and extracted named constants.

### Key Features:
1. **Dynamic Magic Effect Protection (`kNoHitEvent`):**
   Scans your entire load order on startup and indexes non-hostile cloaks, script auras, racial/item abilities, and perk hit-spells (*Ordinator* / *Vokrii* / *Adamant*, etc.). The `kNoHitEvent` flag is toggled **ONLY during an active brawl** and restored immediately afterward, ensuring external mods (*Wildcat*, *Wet and Cold*, *Wounds*, etc.) run 100% untouched outside of duels.
2. **Smart Effect Filtering (`MagicTarget::AddTarget` Hook):**
   Filters out hidden perk/combat-mod triggers (*For Honor* / *MVC* / *BFCO*) and non-hostile cloak ticks at the engine level during combat while preserving immersive environmental effects (such as *SIMP* breakable bottles) and keeping genuine anti-cheat rules intact (drawing a weapon, casting offensive spells, or hostile damage-dealing auras will still forfeit the brawl, provided they carry the appropriate flags).
3. **Companion Pacification:**
   Immediately stops followers (including *NFF* / *AFT* / *EFF* teammates) and sheaths their weapons/magic if they attempt to interfere in your one-on-one fistfights.
4. **Built-in Mod Support + Custom JSON Config:**
   * Out-of-the-box support for vanilla tavern/city brawls (`DGIntimidateQuest`), Companions training/duels, Blades sparring, Jorrvaskr / Windhelm scripted encounters, and *Falskaar* (Gabriel's brawl with `strictPlayerAlias` protection).
   * Automatic protection for most mod-added brawls (*3DNPC*, *Bruma*, *Wyrmstooth*, etc.) via built-in unarmed duel detection.
   * Optional `Data\SKSE\Plugins\ModernizedMBBF.json` config to register edge-case custom mod quests without recompiling.

### Requirements:
* Skyrim SE (`1.5.97`), AE (`1.6.x` / `1.6.1170+`), GOG (`1.6.1179` / `1.7.104`), or VR
* SKSE64
* Address Library for SKSE Plugins

### Installation:
Download the archive from **Releases** and install it with Mod Organizer 2 or Vortex (or extract the `SKSE` folder into your game's `Data` directory). Uses zero plugin slots and is safe to install or uninstall mid-playthrough.

### Custom Brawl Configuration (`Data\SKSE\Plugins\ModernizedMBBF.json`):
For most mods, no configuration is needed — the plugin automatically detects mod-added fistfights out of the box. Only add a quest to the JSON file for special edge cases that the auto-detector intentionally skips:
1. Sparring duels fought with practice/wooden weapons instead of fists.
2. Friendly duels against guards or your own active followers.
3. Quests with a broken PlayerAlias hit filter (such as *Falskaar*) or scripted fights where followers should still assist you.

**Example config:**
```json
{
  "autoDetectBrawls": true,
  "profiles": [
    {
      "name": "Example Mod Brawl",
      "plugin": "SomeQuestMod.esp",
      "questFormID": "000800",
      "factionFormID": "000801",
      "minStage": 10,
      "maxStage": 99,
      "strictPlayerAlias": false,
      "pacifyTeammates": true,
      "dynamicNoHit": true
    }
  ]
}
```
**Example config:**
```json
{
  "autoDetectBrawls": true,
  "profiles": [
    {
      "name": "Example Mod Brawl",
      "plugin": "SomeQuestMod.esp",
      "questFormID": "000800",
      "factionFormID": "000801",
      "minStage": 10,
      "maxStage": 99,
      "strictPlayerAlias": false,
      "pacifyTeammates": true,
      "dynamicNoHit": true
    }
  ]
}
```
* `autoDetectBrawls` — global toggle for automatic detection of unregistered street brawls (defaults to `true`).
* `questFormID` / `factionFormID` — local FormIDs from SSEEdit (strip the first two load-order hex digits; use `"000000"` if the quest uses aliases instead of a faction).
* `strictPlayerAlias` — set to `true` only for mods with a broken PlayerAlias hit filter (such as *Falskaar*).
* `pacifyTeammates` — set to `false` for scripted scenes where followers should continue assisting you (e.g. pursuing an assailant).
* `dynamicNoHit` — controls temporary `kNoHitEvent` toggling for the profile (defaults to `true`; set to `false` for sparring scenes that only need silent `AddTarget` filtering without mutating effect flags).

### Log File:
`Documents\My Games\Skyrim Special Edition\SKSE\ModernizedMBBF.log`

---

## Building from Source
1. Install **Visual Studio 2022 / 2026** (*Desktop development with C++* workload) and **vcpkg** (with the `VCPKG_ROOT` environment variable configured).
2. Open **Developer PowerShell for VS** (64-bit) in the repository root and run:

    cmake --preset release-msvc
    cmake --build --preset release-msvc

3. The compiled plugin will be generated at `build/release-msvc/ModernizedMBBF.dll`.

---

## Credits & Inspiration
* **JonWd7** for the original *Brawl Bugs Patch* (2012) and **Enai Siaion** for *Modern Brawl Bug Fix*, which inspired this native SKSE reimplementation.
* Written 100% from scratch in C++ using **CommonLibSSE-NG** — contains zero scripts, assets, or code from previous brawl bug fixes.
* Built with the **CommonLibSSE-NG** project template.
