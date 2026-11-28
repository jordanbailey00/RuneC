# rc-content

`rc-content` holds the OSRS-specific game content: boss scripts, quest
state machines, and region-specific NPC behavior. It links against
`rc-core` (the generic engine) and exposes per-module registration
functions that callers invoke after creating a world.

`consumables.c` registers reviewed B237 food/potion definitions and the prayer
restoration equipment bonus. Core owns transactions/timers; content owns item
identities, replacement links and effect values. Registration validates the
installed item definitions and fails openly. Repeat registration after world
reset. See [consumables](../docs/consumables.md) for support and exclusions.

`storage.c` registers B237 bank/deposit option bindings and bankability from
`storage_policy.inc`. Regenerate/check with
`python3 tools/export_storage_policy.py --cache "$RUNEC_B237_CACHE" [--check]`.
The exporter verifies the B237 `no_bank` parameter signature, preserves item
parameters and rejects incomplete definitions. Generic Deposit/Collect/Use
actions do not grant personal-bank access. Core owns arrival, session lifetime,
amounts, notes, capacity and transactions. Register again after world reset;
no reference checkout, extra runtime pack or loader fallback is needed.

This layer is what turns the generic engine into an OSRS game while
still allowing narrow RL builds to link only the content they need.
An Inferno sim should not need quest code, unrelated bosses, or other
region behavior just to run Inferno combat.

This document is **normative**. Every design decision involving
where new content goes must honor the rules here. See also
`rc-core/README.md` for the engine-side rules; this file is its
content-side counterpart.

Planning and task tracking are kept in local Markdown files. This README is
the tracked technical overview of content boundaries and module structure.

---

## 1. Why this split exists

`rc-core` is the **generic game engine** — tick loop, pathfinding,
combat math, event bus, subsystem dispatch, generic encounter
primitives (`telegraphed_aoe_tile`, `spawn_npcs`, etc.). It knows
nothing about "Scurrius" or "Kalphite Queen" by name. The same
binary could, in principle, run a different game with the same
tick/combat shape.

`rc-content` is the **OSRS content layer** — boss-specific scripts,
per-quest state machines, region-specific NPC overrides. This is
where "Scurrius's phase-2 heal walk to the food pile" lives, not
in the engine.

### What we gain

1. **Isolated-sim build targets.** Link `rc-core` +
   only the needed `rc-content/` modules = an Inferno-only or
   Colosseum-only simulator that doesn't drag in unrelated boss,
   quest, or region code. Target RL training workloads that only
   care about one slice of the game.
2. **Clean content boundaries.** Each boss / region / quest is
   self-contained in its own file. To understand how Scurrius
   works, you open `encounters/scurrius.c` — not grep across
   `rc-core/`.
3. **Engine reusability.** `rc-core` can be reused for non-OSRS
   simulations or for headless testing without content deps.

### What we explicitly avoid

- **No plugin loader.** Static linking. Modules are `.c` files +
  `register` fns; CMake picks which ones compile in.
- **No runtime discovery.** A module not linked in is a link
  error if referenced — not a silent no-op.
- **No over-modularization.** 99% of NPCs (bankers, shopkeepers,
  wandering guards) are pure data. Only content with **code**
  (boss scripts, quest state machines) gets a module here.

---

## 2. Directory layout

```
rc-content/
├── content.h             shared content-registration API
├── content.c             aggregate rc_content_register_all()
├── combat/dragonfire.c   breath protection tables (npc_breath_max_hit)
├── encounters/           per-boss modules (one .c per boss)
│   ├── README.md
│   ├── vorkath.c          Poke wakes the sleeping form
│   └── ...                scripts for unadmitted bosses (inactive)
├── raids/                Chambers of Xeric (2.2), Tombs of Amascut (2.3)
├── regions/              region-specific NPC / object behavior
└── quests/               per-quest varbit state machines
```

## 2.1 Key files

- `combat/gear.c`, `combat/specials.c`
  - own worn gear, set effects and special attacks by item ID, read from the
    generated `gear_rows.inc` (see `content/items/gear.tsv` and
    `special_attacks.tsv`; run `tools/export_gear_tables.py` after editing)
  - gear state that survives between attacks lives in `RcPlayer.content_gear`,
    indexed by `RC_GEAR_STATE_*`
- `combat/magic.c`
  - owns spell/staff compatibility, elemental scaling, native powered attacks,
    charge capacities/depletion and basic landed magic effects
  - charged weapons use remaining charges in the existing item-state scalar;
    the validation bank seeds charged/empty versions, while recharge interfaces
    remain DSA-031
  - `content/combat/spell_effects.tsv` supplies reviewed combat values to both
    spell export and snapshot-based rebuilds without changing spell indices,
    rune costs or unrelated definitions
  - restricted targets use the reviewed subset in
    `content/combat/npc_attributes.inc`; unknown eligibility rejects
  - owns supported spell/weapon gameplay arrival delays; attack events carry
    per-hit timing, never projectile assets
- `combat/runes.c`
  - one staged payment algorithm for inventory, combination/substitute runes,
    carried regular/divine pouches, finite tomes, Bryophyta and Iban charges
  - pouch deposit/empty and payment use core item transactions; no detached
    pouch supplies, empty-tome supplies or partial payment on failure
- `combat/ammunition.c`
  - compatible ammo/fuel slots, supported atlatl damage and chinchompa fuse
    inputs; salamander fuel applies across melee/ranged/magic modes
  - Ava/recovery, secondary targets and unsupported internal containers remain
    explicit audit follow-ups, not complete weapon-content parity
- `combat/ralos.c`
  - owns Tonalztics charge actions, independent hits and B237-era Division
  - for this item family, the existing stack `state_id` encodes remaining
    charges (1..20,000 for charged 28922, zero for uncharged 28919); it is not
    a shared handle table or a new per-player charge field
  - transfers and depletion use core item transactions; the core hit batch
    reserves capacity, commits payment and publishes attacks atomically
- `content.h`
  - shared declarations for per-module register functions
- `content.c`
  - aggregate registration entry point for the full content build
- `encounters/`
  - boss-specific scripts and encounter-only helpers
  - `scripts.c` registers authored script names that are not yet
    backed by a per-boss implementation
- `regions/`
  - region-scoped overrides that do not belong in generic engine code
  - `raid_transports.c` handles raid entrances and exits (ToB,
    The Fractured Archive): it moves the player between each lobby and the
    raid's static map template, which serves as the single-player instance.
    Chambers of Xeric and Tombs of Amascut own their own entries and exits
    (`raids/cox_raid.c`, `raids/toa_raid.c`)
- `raids/raid_util.c`
  - helpers every raid shares: game messages, walkable tiles, runtime loc
    changes and interaction registration
- `quests/`
  - quest-specific state machines and handlers

## 2.2 Chambers of Xeric (`raids/`)

The whole raid except loot and Challenge Mode: entry and difficulty, one
fixed layout, every room's mechanics, resources and potions, and the Great
Olm. Solo only (RuneC worlds hold one player), so every party-size rule is
evaluated at one player.

| File | Owns |
| --- | --- |
| `cox.h` | shared types (`CoxRaid`, `CoxRoom`, room state, hazards, stats) and helpers |
| `cox_raid.c` | entry and difficulty, lobby, the layout, the hole to the Great Olm and the rope back, timer, points, overlay variables, death, leaving |
| `cox_combat_rooms.c` | Tekton, Vanguards, Vasa Nistirio, Guardians, Lizardman shamans, Skeletal mystics, Muttadiles, Vespula; `cox_modify_player_hit` |
| `cox_puzzle_rooms.c` | Ice demon, Thieving, Tightrope, Jewelled crabs |
| `cox_resources.c` | scavengers and their shortcut, farming rooms, weeds, fishing, bats, cooking, herblore, potion effects, tools, storage units |
| `cox_olm.c` | the Great Olm |

### How it is built

- **One fixed layout, no instances.** RuneC has no dynamic instances, so
  every raid plays the same rooms, composed into the map once. Each room
  template exists in three exit variants (x 3264 / 3296 / 3328: exit west,
  north, east; entry always at the south edge). The map pipeline copies
  the north-exit variant of each layout room, tiles and locs, into empty
  mapsquares 54,85-88, stacked south to north from (3472, 5440)
  (`content/world/composed_maps.toml`,
  `tools/cache_pipeline/rc_cache/compose.py`): each room's north exit
  (local x 15-16) opens into the next room's south entry, so the raid is
  walked like the real one and the scene shows the rooms joined. Heights
  are offset so the joins meet. The Great Olm keeps its own chamber
  template (3200, 5696). The modules for rooms outside the layout remain
  (their tests place them at their templates), so changing the layout
  means editing the composition and `g_layout` in `cox_raid.c`.
- **Per-world state.** `rc_content_chambers_of_xeric_register` allocates the
  raid state through `rc_world_add_content_tick` (released on reset and
  destroy). Hooks and handlers reach it with `rc_world_content_ctx`.
- **NPCs.** Bosses are `owner_controlled` NPCs the room module drives with
  `rc_combat_npc_scripted_attack`; simple NPCs (scavenger beasts, soldiers,
  crabs, guards) use the core combat AI with per-life stat overrides
  (`rc_npc_apply_combat_override`). Room NPCs spawn when the room is
  entered and are re-resolved by uid every tick. The active area drops
  NPCs far from the player; a revisited room restores each one as it was
  last seen (form, HP, stats, targetability).
- **Locs.** Room changes use runtime loc states (add, replace, delete,
  revert; timed ones through `rc_world_object_expire`). Walkability checks
  read the live map where it is loaded, so gates, crystals and spawned
  rocks block like the cache's own locs. Every state the viewer must draw is listed in
  `content/world/runtime_locs.toml`: `[[dynamic]]` rows become dynamic loc
  sidecar rows in region exports, `[[spawn]]` rows become spawn templates
  (`tools/cache_pipeline/export_objects.py`,
  `tools/cache_pipeline/export_spawn_objects.py`). Leaving reverts every
  loc state inside the raid's rooms.
- **Combat hooks.** The module wraps `on_player_hit_npc` (points, room
  reactions), `on_npc_hit_player` (raid NPCs follow their room's rules, not
  the regular poisonous-monster tags) and sets `modify_player_hit` (style
  and weapon rules: Tekton, Vasa's crystals, Guardians' pickaxes, the Ice
  demon, crabs, Olm, Vespula). Generic drops are suppressed for raid NPCs.
- **Presentation.** Attack keys (`"Spark"`, `"Boulder"`, `"Sphere melee"`
  ...) map to curated rows in `content/combat_visuals/visuals.tsv`; the
  tightrope guards', crabs', shamans' and Muttadiles' rows carry the
  recorded sequences, graphics and projectile flights. The points overlay
  reads the raid's client variables, as in game: party score (varbit 5431),
  personal score (varp 4609), timer in ticks (varbit 6386) and progress
  (varbit 5425, 5 stops the timer); the viewer formats them. Choices use
  the chatbox choice prompt; messages use the game message ring. The viewer
  draws a player on a tightrope piece with the balance walk (762/763), loads
  a room NPC's model when it spawns, and offers spawned locs (barriers,
  tendrils, crystals) to clicks like map locs. Chasm floors use OSRS's
  hidden overlay (0xFF00FF), which the terrain export leaves undrawn.

### Raid flow

- **Entry and lobby.** RuneC raids are solo, so there is no party and the
  recruiting board does nothing. Entering the steps starts a normal raid.
  Captain Rimor's Set-difficulty disables level scaling. The first room
  passage asks "Start the raid?"; starting begins the timer and points.
- **Layout.** Start room, Tightrope, Jewelled crabs, Lizardman shamans,
  Muttadiles, Tekton, end room, then the Great Olm: two puzzle and three
  combat rooms, easiest to hardest, the same every raid.
- **Moving between rooms.** Exits are passages (cross 4 tiles); past one,
  the raider walks over the room's north edge into the next room, and back
  the same way. Exits stay blocked (crystals, the tightrope barrier,
  invisible barriers) until the room is complete. Once a fight has raised
  its entry gate (fire or tendrils), a raider coming back stands in front
  of it on the entry row and must Cross or Pass it, taking its damage.
- **The way down.** The end room's hole drops into the Olm antechamber
  ("Lower level complete!" with the raid time); the chamber's rope climbs
  back beside the hole.
- **Scaling** (OSRS DPS calculator): C = combat level clamped to 60..126,
  H = 55 + 44·HP/99 clamped to 55..99. Solo offence and defence are
  ⌊base·H/99⌋, HP ⌊base·C/126⌋. Clamps follow the calculator.
- **Points.** Damage dealt (5 per HP at combat 126), plus room and
  skilling points; death costs 40% of personal points.
- **Death** drops raid items where the player died and respawns them after
  5 ticks in the lobby, or beside the end room's hole once they have been
  down to the Great Olm.
  **Leaving** (steps, teleport, walking out) removes every raid item (lore
  books stay), resets the raid and reverts its locs.

### Rooms

- **Tekton** wakes when approached, walks to the raider and swings every 3
  ticks (stab, slash, crush; Protect from Melee lets half through) for a
  27-tick first session and 47-tick later ones, then repairs at the anvil
  (healing, sparks on each raider's 3x3); enraged after repair with higher
  defences. Ranged does nothing, magic a fifth, and it cannot be hurt at
  the anvil.
- **Vanguards** burst from their holes when approached; melee hits three
  times, ranged and magic hit the raider plus two tile strikes. A 40% HP
  gap heals and shuffles the living ones.
- **Vasa Nistirio** wakes from its crystal, throws boulders and siphons a
  crystal while teleporting the raider beside it (prayers off, freeze,
  delayed blast); destroying a crystal discards its stored heal.
- **Guardians** take damage only from pickaxes (scaled by Mining level);
  melee when adjacent, rockfall otherwise; statues remain after death.
- **Lizardman shamans** spit, splash acid (poison), jump onto the raider and
  release exploding spawn.
- **Skeletal mystics** cast fire blast and a defence-draining vulnerability
  or melee up close.
- **Muttadiles**: the small one first (spawning by the entry, as
  recorded); it eats from the meat tree to heal (chop it to stop that); the
  large one emerges after the small dies.
- **Vespula** stings lux grubs (they turn infected and offer Feed) into
  soldiers; blossoms picked from the flowered roots heal a grub by 35. She
  lands when low and enrages when her portal is hit; killing the portal
  ends the room. Her ranged attacks poison from 20, soldiers from 15.
- **Ice demon**: light the braziers with kindling to thaw it; fire spells
  deal 2.5x, demonbane 1.15x, anything else a third.
- **Thieving**: picklock chests for grubs (or bats, or gas), feed the
  corrupted scavenger, which then lets the raid through.
- **Tightrope**: two deathly rangers share the platform on one side of the
  rope and two deathly mages the other (left and right of a raider walking
  it from the entry side). They stay idle until hit (they answer 2 ticks
  later) or until a raider steps on the rope (they open the tick after),
  then attack every 4 ticks within 10 tiles: rune arrows and fire blasts
  whose hits land with the projectile. Cross faces along the rope for two
  ticks, then walks it to the tile past the far end, two tiles on the first
  tick and one a tick after, with no other action until off it. Take the
  keystone on the far side, cross back, and Dispel the barrier in front of
  the exit passage (or use the keystone on it); the barrier disperses and
  the surviving guards die.
- **Jewelled crabs**: an orb leaves the carving every time the last one
  ends; attack styles colour the crabs (Smash with a hammer roots one and
  turns it red), a crab turns the orb right and colours a white one, a
  clashing colour or a wall ends it, and a raider in its path takes 22.
  Each crystal needs its colour; four lit crystals open the room. Three
  crabs spawn on the first three of the variant's four crab tiles.
- **Scavengers** drop supplies; the large room's shortcut (stump or rubble)
  needs a skill level. **Farming rooms** have seeds, patches, the gourd
  tree, the geyser, fishing and bats. Cooking, herblore (overloads, Xeric's
  aid, revitalisation, prayer enhance, elder/twisted/kodai potions) and
  storage units (building only) work as in game.

### The Great Olm

Rises in an east or west wall with both claws; claw phases (three solo)
each rise with one power (acid, flame or crystal; no repeat until all
three are used), the penultimate phase allows all powers and four
specials, and the final stand is the head alone on the penultimate wall.
The head acts on a 4-step clock (basic, null, basic, special), turns to
the raider's view and skips a basic when it must turn; spheres sap
prayers; the left claw casts crystal burst, lightning, teleport portals
and (penultimate) heal, and clenches when hit hard after a null step. Claw
deaths sink the head under a crystal shower, then it rises on the other
wall. The head's death opens the exit; the reward chest is empty (no loot).

### Sources

OSRS Wiki pages for the raid, every room NPC and room object, and the
strategy pages; Jagex posts and Mod Ash replies; the
OSRS DPS calculator's CoX scaling (weirdgloop/osrs-dps-calc); RuneLite's
raids plugin and `gameval` constants; the
b241 cache for ids, room templates and collision; and a third-party
analysis of public RSProx recordings of live OSRS (MRobertEvers
oldschool-clientc, `docs/rsprox-analysis/cox` and the room specs in
`docs/minigames/cox/rooms`) for tick timings, tiles, spawn positions,
sequences, graphics and projectile flights. The recordings were mostly Grid Master worlds, so
their damage numbers read low; only their timings and tiles are used.

### Values chosen where sources conflict

- Level scaling: the DPS calculator's linear scaling to 126, not the
  "115 combat" wording of the 2021 post.
- Respawn past the level: beside the end room's hole, the strategy page's
  end of the previous floor, not its start.
- Tekton: 3-tick swings; sessions of 27 then 47 ticks (capture and the
  OpenOSRS helper agree); anvil 15-21 ticks.
- Olm: one power per claw phase, all powers in the penultimate phase
  (current wiki); transition crystals 16-25 / 10-16 and power crystals
  15-20 (wiki); crystal bombs 60 falling to 15 (wiki), kept in the final
  phase; teleport damage 1 + ⌊4.3·distance⌋ (capture); deep burn 6 hits
  (wiki); clench 45 ticks (capture); power attack 1 in 3, 1 in 2 in the
  final stand (Mod Ash, read as the head phase).
- Guardian HP: 151 + average Mining (both formulas agree solo).
- Tightrope: the guards' hits land when their projectiles do, while the
  raider walks the rope (the user's choice: the walk shows the hits). Live
  OSRS holds every hit landing during the walk until the tick after it
  ends (RT-X2).

### Estimates (no published value)

- The large scavenger room's shortcut tiles.
- Cooking burn rates (half at the requirement, none 30 levels above).
- Revitalisation (−) and regular amounts (9 + 20%, 10 + 25%); prayer
  enhance (−) and regular (8 fewer pulses per tier).
- Ice demon thaw rate (10 heat per kindling, 540 to thaw solo) and max hit.
- Crab points per lit crystal (500) and crab max hit.
- Vespula and soldier poison chance (1 in 4 damaging hits).
- Medivaemia roots flower again 30 ticks after a blossom is picked.
- Olm sphere rate (1 in 6), acid pool and drip lifetimes, lightning damage
  (10-20).

### Not implemented

- Loot, the score board and unclaimed loot. Raids are solo by design.
- Challenge Mode (entry, scaling, the cape).
- Random layouts, more floors, Reload, and the scavenger and farming rooms
  (their modules work, but no layout room uses them): every raid plays the
  one fixed layout.
- Item storage in storage units (building works; Private and Shared say so).
- The Olm head cannot be attacked during claw phases (melee on the head is
  unverified in sources); the snake in farming rooms is not spawned.
- Tightrope details: the Agility requirement (80-100% of the raider's
  level), the guards' shouts and idle wandering, their bones, block and
  death sequences, the keystone's take delay and animation, and a mage's
  splash (a miss shows a 0 instead of the splash graphic).

---

## 2.3 Tombs of Amascut (`raids/toa_*.c`)

Every room is built: the Nexus, the four paths with their bosses, the
Wardens and the vault's way out. Solo only, at one raid level: 150.

| File | Owns |
| --- | --- |
| `toa.h` | rooms, paths, invocation indices, the raid state and room hooks |
| `toa_raid.c` | the way in, the Nexus doors, starts and completions, the boss crystals and Osmumten, scaling, invocation rules, wipes and leaving |
| `toa_crondis.c` | Path of Crondis: the palm and water, spear traps, orbs and beams, crocodiles |
| `toa_zebak.c` | Zebak: split shots, lobs, jugs and pools, waves, boulders and the roar, the enrage |
| `toa_apmeken.c` | Path of Apmeken: eight baboon waves, venom, Apmeken's Sight (vents and roof supports) |
| `toa_scabaras.c` | Path of Scabaras: the four pad puzzles (lights-out, addition, simon-says, obelisks) and the memory game, scarabs, the obelisk pad's rock falls, the crawl hole and stepping stone |
| `toa_het.c` | Path of Het: the beam and mirrors, Het's Seal and its weakened windows, mining, orbs of darkness, the pickaxe statues |
| `toa_akkha.c` | Akkha: his styles and specials, shadows with their quadrants and the hourglass slam, the final stand |
| `toa_wardens.c` | The Wardens, phases 1 and 2: the obelisk's orbs and the Wardens' charge, discharges, the break, the surviving Warden's shield, kneel and core, its specials, the obelisk's skulls |
| `toa_wardens_core.c` | The Wardens, phases 3 and 4: slams, charges with siphons, staggers and releases, phantoms, the enrage, the death and the crystal to the vault |
| `toa_kephri.c` | Kephri: her cast clock (radials, dung strikes, eggs), three shields and two stuns with swarms, bomber scarabs and guardians, her body and death |
| `toa_baba.c` | Ba-Ba: her run and attack cycle, rocks and rubble, the shockwave and stomp, the throw and its shields, the two digs and their boulder lanes, baboons and sarcophagi, Jungle Japes |

### How it is built

- **Rooms in place.** Every room is a whole cache map square (Nexus 55_80,
  Crondis 61_82, Zebak 61_84, Scabaras 55_82, Kephri 55_84, Het 57_82,
  Akkha 57_84 plane 1, Apmeken 59_82, Ba-Ba 59_84, the Wardens 59_80 and
  61_80 plane 1, the vault 57_80). RuneC has no instances; with one player
  the cache's own squares serve, so a room is the square and plane a tile
  is on.
- **Raid level 150.** Raid level is the sum of the active invocations
  (cache struct params 1159 index, 1162 level). 150 is the lowest Normal
  Mode level (Entry is 0-149). The set is fixed and chosen for the
  foundation: the raid-wide rules, path level 1, and one or two small,
  recorded variants per boss so every boss stays at its base path tier:
  Persistence (5 attempts), Walk for It (40:00), Need Some Help?,
  Pathseeker, Deadly Prayers, Overly Draining, Lively Larvae, Aerial Assault,
  Upset Stomach, Keep Back, Jungle Japes, Boulderdash and Ancient Haste.
- **Scaling** (rsprox-analysis/toa/raid_4323.md, invocations.md): raid factor
  1 + 2% per 5 levels (1.6); path factor 1.08 at level 1. Hitpoints are base
  x raid x path, shown above 300 to the nearest 10 and from 100 to 300 to the
  nearest 5. Damage is min(raid, 2.5) x path. Defence and accuracy scale the
  rolls by the raid factor, applied as levels: (level + 9) x factor - 9.
- **Rules.** Deadly Prayers takes a fifth of each hit off Prayer on the hit's
  tick; Overly Draining makes every special cost the whole bar inside the
  Tombs. A wipe costs an attempt, resets the room and puts the raider back
  at its way in with health, prayer, run and special full; with none left
  the raid ends in the lobby. Health, prayer, run and special refill after a
  boss.

### Flow

- **Entry** (`toa_lobby_raid_entry` 46089): the recorded warning and "Are you
  sure you wish to enter?" (Yes / Yes, and don't ask again / No), then the
  Nexus with Pathseeker's four rumbling lines and the time limit's line.
- **Nexus doors**: the first path chosen starts the timer ("The timer has
  started!"). A door lands on a random tile of the path's near-end patch
  (rsprox-analysis/toa/nexus.md). A finished path's door closes; the
  Wardens' door opens once all four are done.
- **Paths**: passing the near barrier (moved two tiles through) starts the
  challenge; the far barrier passes once it is complete. The way on lands
  beside the boss room's crystal.
- **Bosses**: the crystal puts the raider on the recorded arena tile and
  starts the room. On completion Osmumten (11689) stands on his recorded
  tile; Proceed returns to the Nexus 3 ticks later.
- **The Helpful Spirit** (11694) waits in the Nexus after the second and
  the fourth path, for one Claim each: restore, balance or boost. With Need
  Some Help? the recorded sizes (nexus.md): restore 4 nectar, 4 tears of
  Elidinis, 1 ambrosia, 1 silk dressing, 1 blessed crystal scarab; balance 7
  (3 nectar, 2 tears, 1 smelling salts, 1 liquid adrenaline: the mix an
  estimate); boost 1-2 smelling salts and 1 liquid adrenaline. The Supplies
  bag is not built: the items go to the inventory.
- **Leaving**: every exit asks the recorded "Abandon the raid?" and ends in
  the lobby (3359, 9113).

### Path of Crondis

From rsprox-analysis/toa/crondis.md (8 visits) and raid_4323.md (rev 241):

- **Palm**: 175 water solo (rev 241; rev 227 had 200), stage
  1 + 4 x water / 175 as its form (11700-11704). It stands on (30,30) with
  its size-5 blocker. A pour gives the container's water: "You empty a lot of
  water onto the palm!" (100) or "a reasonable amount" (less). Full palm:
  complete, the far barrier (18, 31..33) becomes non-blocking, every
  crocodile dies (removed 4 ticks later) and the orbs go.
- **Water**: two containers (obj 27295) on (30,25) and (34,39); a taken one
  comes back 25 ticks later while the raider holds none. A waterfall fills
  the container (100) and is dry for 14 ticks.
- **Spear traps**: the map's 40 statues, each firing every 10 ticks at its
  recorded phase from the start + 3; its spear's three tiles are hot on the
  4th to 6th tick of the firing. **Orbs and beams**: every 5 ticks from the
  start + 1, orbs on two or three of a lane end's five columns (the twelve
  recorded sets, weighted by their counts), gone 3 ticks later; their beam
  reaches row r on the orb + 4 + (r + 1) / 3. A hit is checked on the tile
  the raider stood on before moving: 4-7 x the damage factor, Defence -6,
  Agility -3, half the water ("Water spills out of your container."); after
  a hit that kind misses for 2 ticks.
- **Crocodiles** (11705, 30 HP, not scaled): one a wave every 46 ticks from a
  free wall, crawling a tile every 2 ticks from 5 after rising (four straight,
  three diagonal to the palm), biting it on arrival + 0-2 and every 7
  (3-5 x the damage factor). They never attack the raider.
- **Not built**: the trap and orb animations and the beam graphic (content
  cannot play loc animations yet), the raider's fill and pour animations,
  the palm's water bar, "Perfect Crondis".

### Zebak

From rsprox-analysis/toa/zebak.md (8 kills), invocations.md and damage.md:

- **Room**: Zebak (11730, 580 base: 1000 at 150) on (14,28) with his size-9
  blocker, his tail (11731) on (5,27); they play every sequence together.
- **Rhythm**: the first basic 8-11 ticks after the crystal; 3-4 basics, the
  poison lob, 5-6 basics, the boulder lob, basics until the roar 31 after it,
  none from the roar until 11 after, then again from the 3-4 basics. Basics
  every 7 ticks, 4 enraged (path tier 0).
- **Split shot**: magic or ranged (flat odds, [M16]), 16 x the damage factor,
  landing 8 ticks after the swing; the matching protection prayer blocks it.
- **Poison lob**: lands 5 after; the five recorded jug tiles; ten acid tiles
  for the first lob and sixteen for the later ones (counts recorded, tiles
  drawn). Each landing pools and, with Upset Stomach, spits six more pools in
  the 5x5 around it the tick after (four of the eight beside it without).
  The tail attack 5 after the lob; waves 14, 21 and 28 after it.
- **Waves**: 21 tiles of the row less a 2-tile gap (3 one time in four), a
  tile a tick; the first set from the south, the second from the north,
  then alternating (not recorded). They clear pools and carry jugs; a
  raider ending a tick on one is thrown three tiles on and hit the tick
  after for 6-10 x the damage factor.
- **Boulder lob**: the first lob's one fully recorded jug layout, drawn
  layouts for later ones; 2-3 boulders in the recorded boxes. **Roar** 31
  after the lob: sweeps 3, 5 and 7 after it knock an unsheltered raider on
  the island a tile or two and hit them the tick after; a boulder shelters
  the three tiles east of it. Jugs break on the second sweep (splash 3x3
  with Upset Stomach, 5x5 without, clearing pools); boulders go 12 after.
- **Jugs**: Push and Pull roll a jug a tile a tick until blocked; Hit
  breaks it.
- **Enrage** at a quarter of his hitpoints (11732), attacking the same tick.
  **Death**: the room completes; his body and tail stay as their dead forms
  4 ticks later.
- **Estimates**: pool damage 1 to 1 + 12 x (factor - 1) (recorded 1 at Entry,
  1-29 at a capped raid); roar damage 20 x the factor (recorded 22-56 at other
  levels); the drawn lob tiles above.
- **Not built**: the poison status from pools, the bloody waves and blood
  magic (no preset invocation needs them), the water crocodiles (scenery),
  the rock fall and roar dust graphics, the split shot's two-part flight
  (drawn as one projectile).

### Path of Apmeken

From rsprox-analysis/toa/apmeken.md (41 visits), with the wiki's rules
where nothing was recorded (ENCOUNTERS.md section 8). Solo:

- **Waves**: the recorded eight-wave table with two of each pair; R is a
  shaman, volatile or cursed, evenly; each baboon from its own random hole of
  the six. Wave 1 on S + 16, each next on the first tick at least 4 after
  the last that the room is down to 2 wave baboons (3 before wave 8).
  Complete when wave 8's last baboon (thralls too) is gone: the far barrier
  opens, venom goes.
- **Baboons**: the recorded hitpoints (flat; the thrall 2 x the raid factor),
  the wiki's maxima (5 small, 7 large) times the damage factor, a tile a
  tick, attacks every 4 (shaman 8) from their reach (1, 5, 5, 7), ranged and
  magic ones 2 after spawning. Each defends +1000 against all but its
  counter (-64), so the counter is the one that lands. The shaman summons a
  thrall within 3 tiles while it has fewer than 4. A volatile beside the
  raider goes off 4 later: the 3x3 is hit for (hitpoints left + 4) x the
  damage factor (estimate) and kills every baboon in it. The cursed one
  wanders and leaves venom where it stood a tick ago, for 30 ticks.
- **Venom**: a raider in a pool takes 6 rising to 16 the tick after, every
  tick they stay; "You have been poisoned by venom!" on the first.
- **Apmeken's Sight** on S + 2. The first fault on S + 30, each next 50
  after the last less 2 for every two waves out: fumes (pour a neutralising
  potion on a vent; potions from the crates) or the roof (a hammer on a
  support; hammers from the crates). Not answered within 20 ticks: the
  recorded line and 20 damage (recorded at Entry solo); a wrong fix sets
  that fault off on its own. Corruption is party only.
- **Not built**: the counter style always landing its max hit (the defence
  bonuses make it the only one that lands), the shaman's and thrall's
  prayer drains, the fault markers and gas and rubble graphics.

### Ba-Ba

From rsprox-analysis/toa/baba.md (41 kills), with the wiki's rules and
Near-Reality's server (NR) where nothing was recorded (ENCOUNTERS.md
section 9). The arena floor is x 22-42, y 25-39 of 59_84; she comes home
on (39, 30), 660 hitpoints at raid level 150, and the raider lands on
(24, 32). Solo:

- **Her fight**: she moves on S + 6 and runs, two tiles a tick, to a side
  of her 5x5; rubble blocks her. Her turns every 6, after a first swing:
  the rocks, the shockwave, a swing, the throw, a swing, and again. A swing
  or the shockwave waits for the raider to be beside her. Her swing (24
  max, wiki) is blocked whole by Protect from Melee.
- **Rocks and rubble**: a rock on the raider's tile and two rubble 3x3s on
  open floor, landing 6 later (4 from path level 2). The rock hits (10 base,
  estimate); a raider under landing rubble is moved a tile out, unhurt.
  Rubble has 10 hitpoints, turns to its half form at half, and stands on
  `invisible_type8_blocking_size3` (42838).
- **Shockwave**: on the raider's tile beside her, the 3x3 and the four tiles
  2 out, slamming 4 later (20 base, estimate, 10 % less a tile out, NR). The
  stomp: a raider under her 2 ticks brings the larger one (5x5 and the four
  tiles 3 out) on her middle, 2 later.
- **Throw**: "Ba-Ba throws a large boulder at you.", landing 7 later (6 in
  her last form) wherever the raider stands: whole in the open (22 base,
  estimate fitted to the Expert recordings), an eighth beside a rubble's
  side (the rubble takes 20), half beside a closed sarcophagus or a baboon.
- **Digs** at 66 % and 33 %: the rubble breaks on the crossing; 2 later she
  leaps home, 2 after that the digging form and the scream ("Ba-Ba screams
  and knocks you back!") throw the raider to x 22 on their row, held 6.
  Seven volleys from 4 after the leap, every 6 (Boulderdash): five 3x3
  boulders on the lanes y 25, 28, 31, 34 and 37 at x 37, one of them weak
  (25 hitpoints, always hit for the max; its lane first one of the middle
  three, then at most two lanes from the last). Each rolls a tile west a
  tick and is gone at x 22. One reaching the raider (its front two
  columns) knocks them 6 tiles west (RSProx 4292; NR's 5 with Boulderdash is
  unrecorded), holds them 2 and hits them the tick after (14 scaled, NR); it
  kills baboons and breaks rubble in its way. She comes up 46 after the leap,
  or on a melee hit; after the second dig in her coffin form (11779, its own
  levels scaled).
- **Baboons and sarcophagi**: from 75 % (NR), two baboons beside her every
  197-250 ticks, always hit for their max (wiki). Each throws every 3 from
  4-5 after it comes (8 base, estimate). After three throws the summon's
  baboon nearest a closed sarcophagus walks to it and whacks it every 4; it
  opens 2 after the third, and the baboon goes on to the next (not replaced
  if it dies). An open one fires 2-3 skulls every 3, from 5 after it opens,
  at random tiles of the 5x4 floor in front (NR's box), landing 3 later (8
  base, estimate).
- **Jungle Japes**: a dying baboon leaves two peels (floor decorations), on
  its tile and the one north. Stepped on at T, the peel goes at T + 1 and
  the raider slips at T + 2: "You slip and fall on a banana skin!", 10
  scaled and a 5-tick stun (NR).
- **The end**: her death animation; 4 later she is gone, the room completes
  with her rubble, boulders, baboons, peels and skulls cleared and the
  sarcophagi closed, and Osmumten comes.
- **Not built**: the rock, shadow, skull and impact graphics on tiles (the
  viewer draws no tile spotanims yet), the player's knockback, knockdown and
  slip animations (content cannot play player animations), "Ouch!", rocks
  following a broken shield (wiki), the sarcophagus NPCs' bars, and Mind the
  Gap, Shaking Things Up and Gotta Have Faith (not in the preset).

### Path of Scabaras

From rsprox-analysis/toa/scabaras.md (8 visits, one solo), with the wiki
where nothing was recorded (ENCOUNTERS.md section 4). The room is built on
arrival: the four pad puzzles shuffled over the west and east sections'
south and north pads (boards x 20 / 37, z 24 / 36; each pad's floor the 5x7
x..x+4, z-1..z+5), a barrier (45335) across each section's lanes, the
17-tile memory wall at x 55, and the memory boards. Solo:

- **Puzzle N**: a pad's puzzle opens the barrier across its own section:
  the west north pad (29, 26), Puzzle 1; west south (29, 38), 2; east north
  (44, 26), 3; east south (44, 38), 4. An east pad works once its way in is
  open (south-east behind Puzzle 1, north-east behind Puzzle 2); before that
  its plates, tablet and button say "This device won't function yet.".
- **Lights-out**: eight plates on a ring 2 apart, a random 2-6 lit; arriving
  on plate k flips k - 1, k and k + 1, the tick after. Flip (op 5, not
  recorded) flips one plate for a flat 20 (wiki).
- **Addition**: the recorded 25 numbers; the tablet names 20-45 (wiki;
  recorded 22-39). Every plate walked counts once, a run's middle tile too,
  the tick after, with its overlay. Going over (not recorded) is a puzzle
  hit and the board starts again.
- **Simon-says**: the button shows five different plates of the diamond's
  nine, one a tick from the next tick; a step counts on the tile the raider
  ends a tick on. A wrong plate: the hit the tick after, and the sequence is
  gone until the button is pushed again.
- **Obelisks**: six on the pad's edge rows, the south-east one lit from the
  start; the other five in a random order. Hit (the raider's own attack)
  lights the next one; any other puts the lit ones out. Rock falls on 7-10
  random tiles of the pad every 6-8 ticks from the tick after the first hit
  until it is solved (a puzzle hit, landing 2 later: estimates).
- **Puzzle hits**: 4-5 times the damage factor (recorded).
- **Memory**: two boards of 1-9 (south z 24-28, north z 36-40, x 49-53);
  four pairs matched from the start; one open plate a board, answered the
  tick after both boards have one: a pair stays with its overlay, a
  mismatch turns back. The ninth pair opens the wall ("Puzzle 5 has been
  completed!") and the room completes the tick after.
- **Scarabs**: a pair, one a lane, on S + 33 and every 27 after while fewer
  than two are out, from the west edge (the east boxes once all four pads
  are done); a shot every 4 from 8 tiles (8 max, estimate: every recorded
  hit was prayed), landing floor((50 + 5d) / 30) later; removed 4 after
  death and all on completion.
- **Crossings**: the crawl hole from (28, 28) to (28, 36) or back, 2 ticks;
  the stepping stone from three tiles (an approach op, 40, 29 / 40, 35),
  onto it and 2 ticks later over.
- **Not built**: the "Perfect Scabaras" failure line (no player names), the
  rock fall and roof graphics (no tile spotanims yet), the crawl and jump
  animations, the party statue and scarab periods.

### Kephri

From rsprox-analysis/toa/kephri.md (8 kills), with the wiki and NR where
nothing was recorded (ENCOUNTERS.md section 5). The arena is x 23-39, y 24-40
of 55_84; she sits on (29, 30), her middle (31, 32), on her own blocker, and
never moves. 260 shield and 140 body at raid level 150. Solo:

- **Her clock**: radials on S + 6, 12 and 18; the first special's mark on
  S + 24 and its dung strike on S + 29; the next cast 8 after a strike, 6
  after eggs; five radials between shielded specials, dung and eggs by turns
  (dung while more than four agile scarabs are up), two once enraged. After
  a wake the first cast is W + 7 and 5, 4 or 2 radials come first (weighted
  7 : 3 : 2).
- **Radial**: a fireball released 3 after the cast at the raider's tile,
  landing 4 later at path level 1 (3 at 2, 2 from 3); a 3x3 with Aerial
  Assault. 24 max (wiki) scaled, Protect from Magic leaves a third.
- **Dung strike**: "Kephri throws you back!", stunned 3: thrown away from her
  (diagonal while the shorter offset is more than half the longer, the
  longer axis below; the recorded tie rule) to the arena's edge or the tile
  before dung. The line is drawn 2 later from the ring 3 out (the recorded
  origin and per-step rule) to the tile before the raider; its first three
  tiles land 4 after the strike, the rest 5. Dung (45504) blocks and stays
  until her death; dung landing on the raider is 8 scaled.
- **Eggs**: twelve on one of two layouts (estimates: the recordings keep two
  fixed layouts without their tiles here), landing 4 after the cast; 3-6
  hatch solo with Lively Larvae. 15 after landing an exploding egg goes off
  over its 3x3 (10 scaled, estimate) and a hatching one leaves an agile
  scarab; a killed egg pops harmlessly. Eggs are always hit for the max.
- **Agile scarabs**: 30 hitpoints, unscaled; keep 5-6 from the raider at two
  tiles a tick; a shot every 4 from 4 after they appear, 5 max (wiki).
- **Shield breaks**: the first two stun her (54 and 51 ticks solo). Swarms
  rise from the eight wall points (the first at random, then on one or two),
  from D + 5 at gaps of 4, 3, 2 then 1 (NR's ladder), stand 3, walk a tile a
  tick at her and are absorbed on + 10 for 11 % of the pool each; she wakes
  with 1 + what they gave, capped at 115 %. Bomber scarabs from D + 4..9 and
  every 12 at the raider's tile, landing 4 later, as her radial.
- **Guardians** (hitpoints scaled, 69; defence and accuracy not): the
  spitting scarab on the first stun (36, 37), every 3 at the raider within
  12 (10 max scaled, Protect from Missiles lets a fifth through); the soldier
  (36, 31) and arcane (36, 25) scarabs on the second. The soldier chases,
  swings when beside every 7 (17 max scaled, wiki) and heals her 6 every 4.
  The arcane rings its charge every 3 from 5 after it arrives and fires on
  the 8th (65 max, through everything; Protect from Magic leaves a third),
  then moves on round the wiki's four posts; a hit of 39+ moves it too.
- **The third break**: her body, and a dung strike on the same tick.
- **Death**: the dead body stays; 3 later her adds and dung go, the room
  completes and Osmumten comes.
- **Not built**: the dung mark, shadows and blast graphics on tiles (no tile
  spotanims yet), the spitting scarab's poison, NR's ten-tile rapid damage
  when a throw has nowhere to go, the arcane's recorded six posts (the
  wiki's four are used), her facing, Blowing Mud, More Overlords and Medic!
  (not in the preset).

### Path of Het

From rsprox-analysis/toa/het.md (8 visits, one solo) and the wiki
(ENCOUNTERS.md section 6). The room is the octagon x 15-41, z 22-42 of 57_82;
the raider comes in from the east. Built on arrival: the caster statue
(45486) on (28, 31), the shielded statue (45485) on (34, 31), Het's Seal
(11706, 130 hitpoints solo, unscaled) on its pedestal (31, 31), and three
portable mirrors. Solo:

- **The maze is not built.** The recorded room raises its walls from three
  templates with breakable-wall sets that no source here records, so the
  three portable mirrors start on open floor (39, 27), (39, 37) and (37, 32)
  (estimates) and there are no walls or fixed mirrors.
- **The cycle**: the rise on the crossing; the beam 10 later and every 9.
  It leaves west from (27, 32) and goes tile by tile, turned by mirrors and
  stopped by a mirror's back, a wall, the seal, the caster or the room's
  edge. Mirrors are corner reflectors by rotation (0 faces north-west, 1
  north-east, 2 south-east, 3 south-west; an estimate). A raider in the beam
  is hit (5 scaled, estimate). Reaching the shielded statue: "The statue has
  been struck! The seal weakens!", "The room begins to shake violently!",
  the seal weakened (11707) for 24 ticks and held mirrors broken. The reseal
  brings the next rise 2 later.
- **Mirrors**: Pick-up (into the inventory as 27296), Rotate-clockwise and
  -anticlockwise, Push (a tile away from the raider); Place puts a held one
  on the tile in front of the raider (the way they last stepped), facing 0.
- **The seal**: Destroy with a pickaxe. Protected: "A strange force is
  protecting the seal from damage. It must be weakened somehow."; weakened:
  "You swing your pick at the seal.", a swing every 3 from 2 after, the hit
  the tick after, until the raider moves or the seal closes. Damage is Mod
  Ash's rule (base 8 / 15 / 17 for visible Mining < 85 / < 100 / 100+, +2
  dragon or better, -3 below rune, +0-2). At 0 the broken seal (45489)
  stays and the room completes the tick after; the west barrier opens.
- **Pickaxe statues**: Take-pickaxe gives a bronze pickaxe when the raider
  has none (nothing stored, wiki). The statue is a multiloc on varbit 14440.
- **Orbs of darkness**: two every 7 from 11 after the rise, from edge tiles,
  a tile a tick straight in for 1-12 ticks until a wall, a mirror or the
  raider (10 scaled, estimate).
- **Not built**: the maze and its rising, the rock fall, dirty mirrors and
  cleaning (party), Deposit-pickaxe and stored pickaxes, the beam and orb
  graphics, the mining animation, the "Perfect Het" line.

### Akkha

From rsprox-analysis/toa/akkha.md (8 kills) and the wiki (ENCOUNTERS.md
section 7). The arena is the octagon x 23-42, z 22-41 of 57_84 plane 1,
quartered between x 32 | 33 and z 31 | 32 (north-west burn, north-east
darkness, south-east lightning, south-west freeze). He waits on (25, 31),
690 at raid level 150, and takes melee on the crystal. Solo:

- **Swings**: every 6 from S + 6, seven in a style; the special in the
  eighth slot as he takes the next (melee, ranged, magic). Melee lands the
  tick after and needs him beside the raider; ranged and magic land 3 after.
  30 max scaled (estimate); protection prayers are partial (wiki: a quarter
  of melee and about a sixth of ranged and magic get through). He walks to
  the raider's side in every style.
- **Specials** (solo, by turns from trailing orbs): **trailing orbs** from
  C + 2 to C + 22, an orb of the raider's quadrant on the tile they left each
  tick they move, 7 ticks each, bursting on a raider who steps back on one.
  **Memory Blast**: "Sections of the room start to glow...", gone on C + 4,
  four quadrants glow 2 apart, each beside the last; 2 after the last glow
  and every 4 every quadrant but the glowed one bursts (the hit the tick
  after); 2 after the last burst he is back on (31-32, 30-31). Heavy hits
  are 30 scaled (estimate).
- **Shadows**: at 80, 60, 40 and 20 % his hits stop on the line; the tick
  after "Shadows appear throughout the room!" (then "...are restored!"):
  four on (26, 36), (37, 36), (37, 25), (26, 25), dead ones back, living
  ones healed. One can die each time, in a quadrant no shadow has died in;
  he takes nothing ("Akkha is currently immune to your attacks, but his
  shadows are still disrupted.") until it has and his middle stands in its
  quadrant. The hourglass gains a step a tick, loses one for every attack
  on him; at 50 the living shadows slam and their quadrants flood the tick
  after (30 scaled, estimate), then it holds 4 and starts from 1.
- **Final stand**: at 0 "Akkha makes his final stand!", the shadows die; 2
  later 20 % back; 5 later on a random corner, shadows on the other three.
  He prays magic and missiles (melee only) and trades corners with a shadow
  after 3 hits. Unstable orbs every 3, 5-8 a wave crossing straight in from
  outside the floor (the recorded 56 tiles are not here: estimates), 25 at
  most, Protect from Magic a quarter off before the cap.
- **Death**: 2 later the room completes and Osmumten comes.
- **Not built**: the quadrant riders (burn, darkness, lightning, ice), the
  hourglass corners and bars, tints, the floods' graphics, Detonate and
  Double Trouble (party, not in the preset), his ashes and book.

### The Wardens

From rsprox-analysis/toa/wardens_p1p2.md and wardens_p3.md (18 kills), the
wiki and NR. Phases 1 and 2 are 59_80 plane 1 (the arena x 21-43, z 22-46);
phases 3 and 4 the next square, 61_80 plane 1 (the funnel z 37-45). One
challenge across both: the hand-over prints nothing and the clock runs from
phase 1's start. Solo, raid level 150:

- **Phase 1**: on the crystal the statues and the obelisk (420) wake. Orbs
  from 2 after, one a side every 2, a tile a tick down one of three troughs
  for 8 steps into their Warden; a raider on a side's gap or first tile
  takes 3 and that side sends nothing. Charge: 3 a tick and 6 an orb with
  Ancient Haste (2 and 4 without) from S + 4, full at 125; a discharge rests
  3 ticks and carries the overflow; by turns, pyramids first (3x3s on the
  3-tile lattice from (22, 21), Elidinis' where i + j is odd; 11 scaled +
  0-2 a tick from 6 to 10 after, NR) and the shot ("A large ball of energy
  is shot your way...", 30 seventeen later, estimate).
- **The break**: the obelisk at 0; 2 later the orbs go, the Warden whose gain
  was disrupted the most falls (wiki; a tie to Tumeken, NR) and the other
  wakes in phase 2: "As Tumeken's Warden falls, Elidinis' Warden powers up!".
- **Phase 2**: out of its chamber 14 later, 5 tiles. Elidinis' steps only
  while her target is more than 4 off; Tumeken's chases. Attacks from 23
  after the wake, every 7 (Tumeken 8): melee beside, else magic or ranged by
  a coin flip landing 5 later (20 scaled, a tenth through the prayer). After
  4 attacks a special: Entomb at or below 55 % ("You've been entombed in
  stone!", held 6), else the Divine Projectile at 30 % an attack, forced on
  the 8th (its line, "Your protection prayers have been disabled!", 22 scaled
  6 later unless prayed against). The shield (225) takes only its form's
  style (magic for the mage form, ranged for the range form), at least half
  the hit's max; empty, it kneels, is exposed 5 later (5180 at 150, a tenth
  of a percent a raid level) and its core lands 7 later three out toward the
  raider: the core's hits land five times over. Back after 1 + 21 / 29 / 37
  by health, standing up 2 later in the other style with the shield full.
  The obelisk opens 36 after the wake and 30 after each close (holding while
  the core is out) for its skulls: ten, one every 2, to random tiles, each
  bursting 4 after landing over its 7x7 but the cardinal arms (13 scaled +
  0-2). Its end: "Elidinis' Warden uses the last of its power to restore
  Tumeken's Warden!", and 15 later the raider is in the next square.
- **Phase 3**: the restored Warden (1410) on (30, 32) on its own blocker,
  Amascut's phantom behind. Slams from 6 after: east, west, both, every 7
  (6 under 50 %), landing 3 (both 5) later, half to all of 18 x the raid
  factor; their tiles are estimates (the east half, the west half, both but
  the middle three columns). Under 80 / 60 / 40 / 20 % it charges on the
  tick before the next slam: 4 / 5 / 6 / 7 siphons land 6 later (their tiles
  estimates); emptied by melee alone, all of them, it staggers 2 later for a
  twentieth of the pool (70); not in time (18) the floor erupts for 30 scaled
  a siphon left. The slams again 9 later from the east. The second and third
  charges bring the other Warden's phantoms (Zebak's and Ba-Ba's for
  Tumeken's phase 3, Akkha's and Kephri's for Elidinis'), attacking every 8.
- **Phase 4** at 5 %: a fifth of the pool back; the slams and siphons stop;
  the floor's back row (z 45) goes 6 later and one every 18 (a raider on it
  pushed a tile south-west and hit 11 scaled + 0-2), lightning in sixes
  (three ticks of shadows, three of strikes, the bolts walking, a third to
  all of 18 x the raid factor), the phantoms every 5.
- **Death**: "Challenge complete: The Wardens."; 13 later the crystal
  (45138) on (32, 34), used from 3 tiles, to the vault, where Osmumten waits
  on (32, 23) to take the raider out.
- **Not built**: the beam and sweep obelisk specials (only the skulls), the
  troughs' recorded order, the slams', siphons' and rows' recorded tiles
  (estimates above), Amascut's phantom's flashes, the death NPCs and the
  book, the fades, Penetration, Overclocked, Insanity and Acceleration (not
  in the preset), and the vault's chests and loot (raid points are not
  built).

### Not implemented yet

- Raid points and the vault's loot; the Supplies bag.
- The fades, the ToA HUD and room music; points.

## 3. Per-module conventions

Every content module follows the same shape:

**File naming.** One file per content unit, snake_case matching the
TOML/slug:
- `rc-content/encounters/scurrius.c` matches
  `content/encounters/scurrius.toml`.
- `rc-content/quests/cooks_assistant.c` matches
  `content/quests/Cook_s_Assistant/steps.toml`.

**Register function.** Every module exposes exactly one public
symbol:

```c
// rc-content/encounters/vorkath.c
#include "../content.h"

int rc_content_vorkath_register(struct RcWorld *world) {
    // Register scripts or handlers; return 1 on success, 0 on failure.
}
```

Signature: `int rc_content_<slug>_register(struct RcWorld *)`, returning 1
on success and 0 on failure. Declared in `content.h`. Install the aggregate
with `rc_world_install_content(world, rc_content_register_all)` so it runs
again after `rc_world_reset`; isolation builds install their own function.

**Internals are file-static.** Script functions inside the module
(e.g. `static void scurrius_heal_at_food_pile(...)`) are `static`
— never exposed. Only the register fn is public.

**No cross-module calls.** Scurrius's code never calls KQ's code.
If two bosses need the same logic, it's a generic primitive and
belongs in `rc-core/encounter_prims.c`, not here.

---

## 4. What goes where — the split rule

| Code | Lives in | Why |
|---|---|---|
| `telegraphed_aoe_tile`, `spawn_npcs`, `drain_prayer_on_hit` etc. — generic, shared across many bosses | `rc-core/encounter_prims.c` | Used by 15+ bosses; duplicating per-boss would be absurd. |
| `scurrius_heal_at_food_pile` — one-off boss-specific logic | `rc-content/encounters/scurrius.c` | Only Scurrius needs it. |
| `kq_shed_exoskeleton` — one-off transition animation | `rc-content/encounters/kalphite_queen.c` | Only KQ. |
| Cook's Assistant state machine | `rc-content/quests/cooks_assistant.c` | Quest-specific varbit transitions. |
| Varrock NPC-specific tick behavior (if any emerges) | `rc-content/regions/varrock.c` | Region-scoped. |
| `RcWorld`, `RcEncounterSpec`, tick dispatcher | `rc-core/*` | Engine; content-agnostic. |
| NPC def data (`npc_defs.bin`), item defs, drop tables | `data/defs/*.bin` | Pure data — not code. |
| Encounter TOML data | `content/encounters/*.toml` | Pure data — compiled to `encounters.bin`. |

**The test:** if you removed this content module, would the engine
still compile and run? If yes → it's correctly in `rc-content`.
If no → it's wrongly placed (belongs in `rc-core`).

**Conversely:** if the engine knows this content module exists by
name (e.g. hardcodes `if (npc_id == 7221) ...`), it's wrong —
should be data-driven or should move to content.

---

## 5. Data and reference sources

RuneC content logic and reviewed source content live in this repo. Generated
data and generated assets live in the ignored local `data/` runtime install and
are populated by `scripts/setup-data.sh` or maintainer rebuild tooling.

External codebases are reference material only. They are audited from local
checkouts outside the shipped runtime, with tool paths supplied through
documented CLI arguments or environment variables. They must not be called at
runtime or during normal export/rendering:

- **RSMod** — modern OSRS server emulator. Useful for combat formulas,
  tick order, pathing, and any encounter logic it actually implements.
- **OSRS Wiki** — content facts, strategy prose, and transcripts that need
  review before becoming executable content.
- **osrsreboxed** — item / NPC combat-stat research.
- **RuneLite** — cache format and ID-constant research.

Private-server and wrong-game sources are not accepted as content authority.
When an approved OSRS-native source does not cover a fact, record a source gap
or add reviewed authored content with citations.

### Rules for porting content logic

1. **Check the source class first.** Prefer b237 cache/dumps, reviewed
   RuneC-owned content, source-gap rows, and OSRS-native research references
   that have been converted into RuneC-owned code or tables.
2. **OSRS-only content** (Scurrius, Vorkath, raids, DT2 chain,
   Muspah, Hueycoatl, Royal Titans, etc.) must be reconstructed from approved
   OSRS-native sources or tracked as a source gap.
3. **Validate timing and damage against the wiki** even when a
   reference repo has working logic.
4. **Port logic, not data.** Drop tables, attack stats, etc. already
   live in our binaries.
5. **Credit in comments.** If a script is substantially ported, note
   the source file + repo in a comment.

### Example comment style

```c
// kq_shed_exoskeleton: 20-tick transition animation.
// Ported from rsmod content/bosses/kalphite_queen/KalphiteQueen.kt
//   transition() method.
// Validated against OSRS Wiki Kalphite Queen#Attacks section.
```

---

## 6. Selective content linking

Consumers can link only the content modules they need instead of
calling `rc_content_register_all`. A narrower binary can expose a
custom registration surface while still depending on the same
`rc-core` engine:

```cmake
add_library(rc-content-colosseum STATIC
    rc-content/encounters/colosseum.c
    # only the modules this sim needs
)
target_link_libraries(rc-content-colosseum PUBLIC rc-core)

add_executable(rc-sim-colosseum sims/colosseum/main.c)
target_link_libraries(rc-sim-colosseum rc-content-colosseum)
```

The sim's `main` calls only the specific register fns it needs.
Unused modules are not compiled into that target.

---

## 7. When this document and reality disagree

If content code is in the wrong place (for example boss-specific logic
in `rc-core`, or a shared generic primitive in a boss module), fix the
code or update this document first if the rule itself is what needs to
change.
