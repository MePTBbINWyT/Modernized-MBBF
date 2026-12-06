# Modernized MBBF (Modern Brawl Bug Fix SKSE) v1.0.3

---

## [RU] ОПИСАНИЕ *(ENG is below)*

Нативный SKSE-плагин (`C++` / `CommonLibSSE-NG`), устраняющий известный **Brawl Bug** в Skyrim на уровне движка — без единого `.esp`/`.esl` файла и без перезаписи ванильных Papyrus-скриптов.

### Что нового в v1.0.3:
* **Внутриигровое меню настроек через SKSE Menu Framework (опционально):** живой статус защиты дуэли, переключатели всех функций в реальном времени, выбор языка интерфейса (*English* / *Русский* / *Chinese*) через внешний файл `ModernizedMBBF_Locale.json` и кнопка горячей перезагрузки конфига/профилей без перезапуска игры.
* **Защита зевак, напарников и питомцев (`"protectBystanders": true`):** на время активного кулачного боя блокирует случайные попадания и магические тики от участников дуэли по невраждебным жителям, спутникам и мирным животным — без штрафа *Assault* и срыва поединка при игре с *Precision* / *BFCO*.
* **Исправлен сброс авто-детектора в обычном бою (крик «Разоружение» и враги с низкой агрессией):** авто-детект мгновенно отключается и заносит противника во временный чёрный список на 10 секунд, как только тот достаёт оружие, магию или получает *Disarm*, возвращая напарников в бой; добавлен пост-дуэльный кулдаун (`4.5 с`).
* **Подавление фейковых проджектайлов комбат-модов в строгом режиме:** добавлены перехватчики `Projectile::HandleHits` для отсечения бездамажных технических снарядов анимаций и силовых атак в строгих профилях (например, дуэль с Габриэлем в *Falskaar*) и опция `"forceStrictMode"` в меню и JSON.
* **Улучшена поддержка NFF (*Nether's Follower Framework*) и точечная пацификация напарников:** доработана обработка предупреждения Вилкаса (`stage 100`).
* **Полноценный JSON-парсер (`nlohmann::json`):** добавлена диагностика синтаксических ошибок и сохранение настроек из меню без потери пользовательских профилей.
* **Задел на v1.0.4:** пункт «Правила драк (Разрешает магию и оружие)» добавлен в меню как `[WORK IN PROGRESS]` и запланирован к выпуску в `v1.0.4`.

### Что делает плагин:
1. **Динамическая защита магических эффектов (`kNoHitEvent`):**
   При загрузке игры сканирует весь порядок загрузки и индексирует невраждебные плащи, скриптовые ауры, расовые и предметные способности, а также триггеры перков (*Ordinator* / *Vokrii* / *Adamant* и др.). Флаг `kNoHitEvent` включается **ТОЛЬКО на время активной кулачной дуэли** и мгновенно снимается после её окончания, поэтому вне поединков любые сторонние моды (*Wildcat*, *Wet and Cold*, *Wounds* и др.) работают в 100% оригинальном режиме.
2. **Умная фильтрация наложения эффектов и снарядов (`AddTarget` / `Projectile`):**
   На уровне движка отсекает скрытые триггеры перков, комбат-модов (*For Honor* / *MVC* / *BFCO*) и тики невраждебных плащей во время боя, сохраняя при этом честные правила дуэли (доставание оружия, боевая магия или враждебные ауры по-прежнему засчитываются как нарушение правил).
3. **Защита зевак, спутников и питомцев:**
   Блокирует случайные удары и эффекты по невраждебным NPC, напарникам и домашним животным вокруг во время дуэли, предотвращая случайные штрафы и агрессию зрителей.
4. **Успокоение спутников:**
   Мгновенно останавливает напарников (включая *NFF* / *AFT* / *EFF*) и убирает их оружие/магию, если они пытаются вмешаться в ваш поединок.
5. **Поддержка ванили, модов и пользовательского JSON-конфига:**
   * Встроенные профили для всех таверн/городов (`DGIntimidateQuest`), тренировки с Вилкасом, поединков Соратников, спаррингов Клинков, сцен в Йоррваскре / Виндхельме и дуэли с Габриэлем в *Falskaar* (со спецзащитой `strictPlayerAlias`).
   * Автоматическое покрытие большинства модовых и уличных дуэлей (*3DNPC*, *Bruma*, *Wyrmstooth* и др.) через встроенный авто-детектор безоружных драк.
   * Внешние файлы `Data\SKSE\Plugins\ModernizedMBBF.json` (настройки и кастомные профили) и `Data\SKSE\Plugins\ModernizedMBBF_Locale.json` (переводы меню).

### Требования:
* Skyrim SE (`1.5.97`), AE (`1.6.x` / `1.6.1170+`), GOG (`1.6.1179` / `1.7.104`) или VR
* SKSE64
* Address Library for SKSE Plugins
* SKSE Menu Framework *(опционально — для настройки в игре)*

### Установка:
Установите готовый релизный архив из раздела **Releases** через Mod Organizer 2 или Vortex (или скопируйте папку `SKSE` в папку `Data` вашей игры). Не занимает слот плагина и безопасно ставится/удаляется в середине прохождения.

### Настройка конфига (`Data\SKSE\Plugins\ModernizedMBBF.json`):
Все основные параметры можно менять прямо в игре через **SKSE Menu Framework** (раздел `Modernized MBBF -> Settings`) либо вручную в JSON:

```json
{
  "language": "en",
  "autoDetectBrawls": true,
  "protectBystanders": true,
  "forceStrictMode": false,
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
* `language` — язык меню (`"en"`, `"ru"` или `"zh"`; переводы хранятся в `ModernizedMBBF_Locale.json`).
* `autoDetectBrawls` — глобальный переключатель авто-детектора незарегистрированных безоружных драк (по умолчанию `true`).
* `protectBystanders` — защита мирных жителей, напарников и питомцев от случайных попаданий во время драки (по умолчанию `true`).
* `forceStrictMode` — принудительный строгий режим фильтрации невидимых проджектайлов и нулевых взрывов для совместимости с экзотическими комбат-модами (по умолчанию `false`).
* `questFormID` / `factionFormID` — локальные FormID из SSEEdit (без первых 2 цифр индекса загрузки; если фракции нет, укажите `"000000"` — сработает поиск по алиасам квеста).
* `strictPlayerAlias` — ставьте `true` только для модов со сломанным фильтром на алиасе игрока (как в *Falskaar*).
* `pacifyTeammates` — ставьте `false` для сценарных боёв, где спутники должны помогать вам (например, преследование убийцы).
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
   *(Для сборки диагностической версии с подробным логированием укажите `-DDIAG_BUILD=1` или поменяйте `#define DIAG_BUILD 1` в `src/main.cpp`.)*
3. Скомпилированный плагин появится по пути `build/release-msvc/ModernizedMBBF.dll`.

---

## [EN] DESCRIPTION *(RU is above)*

A native C++ (`CommonLibSSE-NG`) SKSE plugin that resolves the infamous Skyrim **Brawl Bug** at the engine level — without taking up an ESP/ESL plugin slot or overwriting vanilla Papyrus scripts.

### What's New in v1.0.3:
* **In-game settings menu via SKSE Menu Framework (optional):** displays live brawl protection status, real-time toggles for all features, interface language selector (*English* / *Русский* / *Chinese*) backed by `ModernizedMBBF_Locale.json`, and a hot-reload button to refresh config and profiles without restarting the game.
* **Bystander, follower & pet protection (`"protectBystanders": true`):** blocks stray melee hits and magic ticks from brawl participants against non-hostile civilians, followers, and peaceful animals during an active brawl — preventing *Assault* bounties and aborted fights when using wide hitboxes (*Precision* / *BFCO*).
* **Fixed auto-detector reset in normal combat (Disarm shouts and low-aggression enemies):** auto-detect now immediately disengages and blacklists an opponent for 10 seconds the moment they draw a weapon, equip a spell, or get hit by *Disarm*, releasing your followers back into combat; added a `4.5s` post-brawl cooldown.
* **Combat-mod dummy projectile suppression in strict mode:** added `Projectile::HandleHits` hooks to filter zero-damage technical power-attack projectiles in strict profiles (such as Gabriel's brawl in *Falskaar*) along with a `"forceStrictMode"` toggle in the menu and JSON.
* **Improved Nether's Follower Framework (NFF) detection:** targeted per-aggressor follower pacification and refined Vilkas warning handling (`stage 100`).
* **Full JSON parser (`nlohmann::json`):** added syntax diagnostics and non-destructive settings saving from the in-game menu.
* **Planned for v1.0.4:** added `"Brawl Rules (Allow Magic & Weapons)"` to the menu as `[WORK IN PROGRESS]` (scheduled for `v1.0.4`).

### Key Features:
1. **Dynamic Magic Effect Protection (`kNoHitEvent`):**
   Scans your entire load order on startup and indexes non-hostile cloaks, script auras, racial/item abilities, and perk hit-spells (*Ordinator* / *Vokrii* / *Adamant*, etc.). The `kNoHitEvent` flag is toggled **ONLY during an active brawl** and restored immediately afterward, ensuring external mods (*Wildcat*, *Wet and Cold*, *Wounds*, etc.) run 100% untouched outside of duels.
2. **Smart Effect & Projectile Filtering (`AddTarget` / `Projectile` Hooks):**
   Filters out hidden perk/combat-mod triggers (*For Honor* / *MVC* / *BFCO*) and non-hostile cloak ticks at the engine level during combat while keeping genuine anti-cheat rules intact (drawing a weapon, casting offensive spells, or hostile damage-dealing auras will still forfeit the brawl).
3. **Bystander, Follower & Pet Protection:**
   Blocks stray punches and magic effects from hitting non-hostile NPCs, companions, and pets nearby during an active brawl, preventing accidental bounties and bystander aggro.
4. **Companion Pacification:**
   Immediately stops followers (including *NFF* / *AFT* / *EFF* teammates) and sheaths their weapons/magic if they attempt to interfere in your brawl.
5. **Built-in Mod Support + Custom JSON Config:**
   * Out-of-the-box support for vanilla tavern/city brawls (`DGIntimidateQuest`), Companions training/duels, Blades sparring, Jorrvaskr / Windhelm scripted encounters, and *Falskaar* (Gabriel's brawl with `strictPlayerAlias` protection).
   * Automatic protection for most mod-added and street brawls (*3DNPC*, *Bruma*, *Wyrmstooth*, etc.) via built-in unarmed duel detection.
   * External `Data\SKSE\Plugins\ModernizedMBBF.json` (settings and custom quest profiles) and `Data\SKSE\Plugins\ModernizedMBBF_Locale.json` (menu translations).

### Requirements:
* Skyrim SE (`1.5.97`), AE (`1.6.x` / `1.6.1170+`), GOG (`1.6.1179` / `1.7.104`), or VR
* SKSE64
* Address Library for SKSE Plugins
* SKSE Menu Framework *(optional — for in-game configuration)*

### Installation:
Download the archive from **Releases** and install it with Mod Organizer 2 or Vortex (or extract the `SKSE` folder into your game's `Data` directory). Uses zero plugin slots and is safe to install or uninstall mid-playthrough.

### Custom Brawl Configuration (`Data\SKSE\Plugins\ModernizedMBBF.json`):
All core settings can be toggled in-game via **SKSE Menu Framework** (under `Modernized MBBF -> Settings`) or edited manually in JSON:

```json
{
  "language": "en",
  "autoDetectBrawls": true,
  "protectBystanders": true,
  "forceStrictMode": false,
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
* `language` — menu language (`"en"`, `"ru"`, or `"zh"`; strings are stored in `ModernizedMBBF_Locale.json`).
* `autoDetectBrawls` — global toggle for automatic detection of unregistered unarmed brawls (defaults to `true`).
* `protectBystanders` — protects civilians, followers, and pets from stray hits during an active brawl (defaults to `true`).
* `forceStrictMode` — forces strict filtering of invisible projectiles and zero-damage explosions for compatibility with heavy combat overhauls (defaults to `false`).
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
   ```powershell
   cmake --preset release-msvc
   cmake --build --preset release-msvc
   ```
   *(To build the verbose diagnostic binary, pass `-DDIAG_BUILD=1` or set `#define DIAG_BUILD 1` in `src/main.cpp`.)*
3. The compiled plugin will be generated at `build/release-msvc/ModernizedMBBF.dll`.

---

## Credits & Inspiration
* **JonWd7** for the original *Brawl Bugs Patch* (2012) and **Enai Siaion** for *Modern Brawl Bug Fix*, which inspired this native SKSE reimplementation.
* **powerofthree** (*Simple Offence Suppression*), **Muzik** (*Brawling - No Hitting Bystanders*), and the author of *Brawl Bypass* for design inspiration behind friendly-fire protection, bystander immunity, and upcoming brawl-rule toggles.
* Written 100% from scratch in C++ using **CommonLibSSE-NG** — contains zero scripts, assets, or code from previous brawl bug fixes.
* Built with the **CommonLibSSE-NG** project template.
