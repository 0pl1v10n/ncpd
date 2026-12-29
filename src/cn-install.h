#pragma once

#include "cn-deploy.h"
#include "cn-mods.h"
#include "cn-pack.h"

#include <glib.h>

/* Find the on-disk folder that supplies @mod.
 *
 * Resolution order:
 *   1. local-overlay entries carry an explicit path
 *   2. Nexus mod id from meta.ini
 *   3. normalised folder name == mod key
 *   4. normalised display name == pack display name
 */
CnMod *cn_install_find_folder (CnPackMod *mod, GPtrArray *mods);

/* TRUE when @mod is the on-disk folder matched to any pack entry. */
gboolean cn_install_mod_is_pack_matched (CnPack *pack,
                                         GPtrArray *mods,
                                         CnMod *mod);

/* Custom library mods are opt-in: selected only when their custom key is in
 * @enabled_mods and not in @disabled_mods (disabled wins). */
gboolean cn_install_custom_selected (GPtrArray *enabled_mods,
                                     GPtrArray *disabled_mods,
                                     const gchar *key);

/* Owned custom keys that are candidates, not matched to the pack, and
 * explicitly selected. Callers append these to the resolved pack keys. */
GPtrArray *cn_install_enabled_custom_keys (CnPack *pack,
                                           GPtrArray *mods,
                                           GPtrArray *enabled_mods,
                                           GPtrArray *disabled_mods);

/* Build a deployment for the enabled pack mods. @mods is the scanned mods
 * folder. Folders that cannot be matched are reported through @missing
 * (owned strings). A file-level conflict between two mods is reported through
 * @conflicts and stops the plan. */
CnDeployment *cn_install_plan (CnPack *pack,
                               GPtrArray *enabled,
                               GPtrArray *mods,
                               GPtrArray **missing,
                               GPtrArray **conflicts,
                               GError **error);

/* Like cn_install_plan() with an explicit load order (highest priority
 * first). Conflicts are reported and the higher-priority file wins; a mod
 * that cannot be read is reported through @conflicts instead of aborting the
 * entire plan. */
CnDeployment *cn_install_plan_ex (CnPack *pack,
                                  GPtrArray *enabled,
                                  GPtrArray *mods,
                                  GPtrArray *load_order,
                                  GPtrArray **missing,
                                  GPtrArray **conflicts,
                                  GError **error);
