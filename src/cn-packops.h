#pragma once

#include "cn-pack.h"
#include "cn-selection.h"

#include <glib.h>

/* Transactional pack update lifecycle.
 *
 * cn_packops_plan() diffs two manifests (added / removed / changed /
 * unchanged mods, plus newly required mods). cn_packops_migrate_selection()
 * carries a user's enable/disable/load-order choices across a pack update:
 * choices for surviving mods are preserved, core mods are stripped from the
 * explicit lists, and removed mods are dropped.
 *
 * cn_packops_apply_manifest_update() writes the new manifest and migrated
 * selection atomically, rolling the manifest back when the selection cannot
 * be saved. cn_packops_apply_staged_mods() installs replacement mod folders
 * for added/changed mods (and removes folders for deleted mods) as one
 * transaction: every replacement is fully staged and metadata-checked
 * before any live folder is touched, old folders are moved aside swaps are
 * rolled back on failure, and Nexus metadata in meta.ini is verified
 * against the new manifest pins. */

typedef struct
{
  gchar *from_version;
  gchar *to_version;
  GPtrArray *added_keys;
  GPtrArray *removed_keys;
  GPtrArray *changed_keys;
  GPtrArray *unchanged_keys;
  GPtrArray *new_required_keys; /* added core/default-enabled mods */
} CnPackUpdatePlan;

void cn_pack_update_plan_free (CnPackUpdatePlan *plan);

/* TRUE when any pinned field (version, file id, md5, Nexus id, role, group,
 * default-enabled flag) differs between @old_mod and @new_mod. */
gboolean cn_packops_mod_changed (CnPackMod *old_mod, CnPackMod *new_mod);

CnPackUpdatePlan *cn_packops_plan (CnPack *old_pack, CnPack *new_pack);

/* Migrate @old_selection across a pack update. Returns a new selection the
 * caller frees with cn_selection_free(). */
CnSelection *cn_packops_migrate_selection (CnPack *old_pack,
                                           CnPack *new_pack,
                                           CnSelection *old_selection);

/* Atomically install @remote_manifest_text at @manifest_dest and the
 * migrated selection at @selection_dest. @plan_out and @selection_out are
 * optional. Either path may be NULL to skip that write. */
gboolean cn_packops_apply_manifest_update (CnPack *old_pack,
                                           CnPack *new_pack,
                                           const gchar *remote_manifest_text,
                                           CnSelection *old_selection,
                                           const gchar *manifest_dest,
                                           const gchar *selection_dest,
                                           CnPackUpdatePlan **plan_out,
                                           CnSelection **selection_out,
                                           GError **error);

/* Install staged replacement folders for every added/changed mod in @plan.
 * @staged_roots maps mod key -> extracted folder path. Removed mods have
 * their folders (when they live directly below @mods_dir and match the old
 * manifest by Nexus id or folder) moved aside and deleted on success.
 * @changed_out, when non-NULL, receives one installed/removed folder path
 * per affected mod. */
gboolean cn_packops_apply_staged_mods (CnPack *old_pack,
                                       CnPack *new_pack,
                                       CnPackUpdatePlan *plan,
                                       GHashTable *staged_roots,
                                       const gchar *mods_dir,
                                       GPtrArray **changed_out,
                                       GError **error);
