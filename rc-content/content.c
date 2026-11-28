#include "content.h"

// Aggregate content registration. Calls every per-module register
// fn; isolation builds simply omit the .c files they don't want,
// and the linker resolves only the modules actually compiled in.
//
// Adding a new content module:
//   1. Drop the .c file under the appropriate category directory
//      (encounters/, regions/, quests/).
//   2. Declare its register fn in rc-content/content.h.
//   3. Add a call below under the matching section.
//
// Why this is not a table or a weak-symbol dance: symmetric, easy
// to read, and a missing register fn is a link error at build time
// (good — isolation builds fail loudly when they reference content
// they've excluded).

int rc_content_register_all(struct RcWorld *world) {
    if (!world) return 0;
    int ok = 1;
    // ---- Combat -----------------------------------------------------
    ok &= rc_content_combat_register(world);
    ok &= rc_content_consumables_register(world);
    ok &= rc_content_storage_register(world);

    // ---- Encounters -------------------------------------------------
    ok &= rc_content_vorkath_register(world);
    ok &= rc_content_alchemical_hydra_register(world);
    ok &= rc_content_the_nightmare_register(world);
    ok &= rc_content_phantom_muspah_register(world);
    ok &= rc_content_duke_sucellus_register(world);
    ok &= rc_content_leviathan_register(world);
    ok &= rc_content_whisperer_register(world);
    ok &= rc_content_gauntlet_register(world);
    ok &= rc_content_nex_register(world);
    ok &= rc_content_raids_register(world);

    // ---- Raids ------------------------------------------------------
    ok &= rc_content_chambers_of_xeric_register(world);
    ok &= rc_content_tombs_of_amascut_register(world);

    // ---- Regions ----------------------------------------------------
    ok &= rc_content_raid_transports_register(world);

    // ---- Quests -----------------------------------------------------
    // (none yet)
    return ok;
}
