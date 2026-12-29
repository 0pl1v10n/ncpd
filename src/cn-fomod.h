#pragma once

#include <glib.h>

/* Structured FOMOD installer model.
 *
 * The parser covers the parts used by Cyberpunk 2077 installers: required
 * install files, install steps, optional file groups and plugins with
 * type descriptors (Recommended, Optional, Required, NotUsable, ...).
 * Selection keys have the stable form "g<group>:p<plugin>". */

typedef struct
{
  gchar *source;
  gchar *destination;
  gboolean folder;
} CnFomodEntry;

typedef struct
{
  gchar *name;
  gchar *description;
  gchar *type;
  GPtrArray *entries; /* CnFomodEntry * */
} CnFomodPlugin;

typedef struct
{
  gchar *step_name;
  gchar *name;
  gchar *type;
  GPtrArray *plugins; /* CnFomodPlugin * */
} CnFomodGroup;

typedef struct
{
  GPtrArray *required; /* CnFomodEntry * */
  GPtrArray *groups;   /* CnFomodGroup * */
} CnFomodConfig;

CnFomodConfig *cn_fomod_load_file (const gchar *path, GError **error);
CnFomodConfig *cn_fomod_load_data (const gchar *data,
                                   gssize length,
                                   GError **error);
void cn_fomod_free (CnFomodConfig *config);

/* Stable selection key for the plugin at @group/@plugin. Caller frees. */
gchar *cn_fomod_plugin_key (guint group, guint plugin);

/* Default selection: every group's Recommended/Required plugins, all plugins
 * for SelectAll groups, and the first usable plugin for SelectExactlyOne /
 * SelectAtLeastOne groups without a recommendation. Returns owned strings. */
GPtrArray *cn_fomod_default_selection (CnFomodConfig *config);

/* TRUE when @group should be treated as single-select. */
gboolean cn_fomod_group_is_exclusive (CnFomodGroup *group);

/* Apply required entries plus the selected plugins below @dest_root. When
 * @selected_keys is NULL the default selection is used. Returns FALSE and
 * sets @error if an entry is unsafe or missing. */
gboolean cn_fomod_apply_selection (CnFomodConfig *config,
                                   const gchar *source_root,
                                   const gchar *dest_root,
                                   GPtrArray *selected_keys,
                                   GError **error);
