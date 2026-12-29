#pragma once

#include "cn-pack.h"

#include <glib.h>

/* User choices layered on top of a pack playstyle.
 *
 * The manifest defines the playstyle defaults; this object records what the
 * user changed: optional groups they enabled and individual mods they enabled
 * or disabled. Core mods are always enabled and are not stored here. */
typedef struct
{
  gchar *playstyle_id;
  GPtrArray *groups;        /* enabled optional group ids */
  GPtrArray *enabled_mods;  /* explicitly enabled mod keys */
  GPtrArray *disabled_mods; /* explicitly disabled mod keys */
  GPtrArray *load_order;    /* mod keys, highest priority first */
} CnSelection;

gchar *cn_selection_default_path (void);
gchar *cn_selection_legacy_path (void);

CnSelection *cn_selection_new (void);
CnSelection *cn_selection_for_playstyle (CnPack *pack, const gchar *playstyle_id);

/* Load user choices. Returns NULL when the file does not exist or cannot be
 * parsed, so the caller can fall back to the manifest defaults. */
CnSelection *cn_selection_load (const gchar *path);

gboolean cn_selection_save (CnSelection *selection,
                            const gchar *path,
                            GError **error);

void cn_selection_free (CnSelection *selection);

gboolean cn_selection_has_group (CnSelection *selection, const gchar *id);
gboolean cn_selection_has_enabled_mod (CnSelection *selection, const gchar *key);
gboolean cn_selection_has_disabled_mod (CnSelection *selection, const gchar *key);

void cn_selection_set_group (CnSelection *selection,
                             const gchar *id,
                             gboolean enabled);

/* Setting a mod enabled clears its disabled flag, and vice versa. */
void cn_selection_set_mod (CnSelection *selection,
                           const gchar *key,
                           gboolean enabled);

/* Copy custom:<...> entries from @source into @target. Playstyle/profile
 * switches replace the pack selection wholesale; this preserves the user's
 * explicit choices for non-pack library mods. Disabled state wins if a
 * hand-edited file contains a key in both lists. */
void cn_selection_preserve_custom_mods (CnSelection *target,
                                        CnSelection *source);

/* Replace the persisted load order (highest priority mod key first). */
void cn_selection_set_load_order (CnSelection *selection, GPtrArray *order);

/* Move @key one slot earlier (negative @delta) or later (positive @delta) in
 * the load order, creating a complete order from @all_keys when needed. */
void cn_selection_move_in_load_order (CnSelection *selection,
                                      const gchar *key,
                                      gint delta,
                                      GPtrArray *all_keys);
