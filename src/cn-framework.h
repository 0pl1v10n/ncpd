#pragma once

#include <glib.h>

/* Framework state matches the banner model used across Linux mod managers:
 * deployed in the game root, staged but not deployed, staged but disabled in
 * the active selection, or absent everywhere. Detection is game-gated: when
 * Cyberpunk 2077 is not installed cn_frameworks_detect() returns an empty
 * array rather than probing unrelated folders. */
typedef enum
{
  CN_FRAMEWORK_INSTALLED,
  CN_FRAMEWORK_NOT_DEPLOYED,
  CN_FRAMEWORK_NOT_ENABLED,
  CN_FRAMEWORK_MISSING
} CnFrameworkState;

typedef struct
{
  gchar *id;
  gchar *name;
  gchar *relative_path;
  gchar *found_path;
  CnFrameworkState state;
} CnFramework;

/* Scan @mods (or @mods_dir when using the convenience function) and the
 * installed game at @game_path. @enabled_keys, when non-NULL, is a set of mod
 * folder names or manifest keys that are enabled in the current selection. */
GPtrArray *cn_frameworks_detect_ex (const gchar *game_path,
                                    GPtrArray *mods,
                                    GHashTable *enabled_keys);
GPtrArray *cn_frameworks_detect (const gchar *game_path,
                                 const gchar *mods_dir,
                                 const gchar *personal_prefixes);
void cn_frameworks_free (GPtrArray *frameworks);

const gchar *cn_framework_state_name (CnFrameworkState state);
const gchar *cn_framework_state_label (CnFrameworkState state);
const gchar *cn_framework_state_css (CnFrameworkState state);
