#include "cn-framework.h"

#include "cn-mods.h"

#include <string.h>

typedef struct
{
  const gchar *id;
  const gchar *name;
  const gchar *relative;
  const gchar *const *aliases;
} FrameworkDefinition;

static const gchar *const cet_aliases[] = {
  "cyber engine tweaks", "cyber_engine_tweaks", "cyberenginetweaks", "cet",
  NULL
};
static const gchar *const red4ext_aliases[] = {
  "red4ext", "red4ext.dll", NULL
};
static const gchar *const archivexl_aliases[] = {
  "archivexl", NULL
};
static const gchar *const redscript_aliases[] = {
  "redscript", "scc.exe", NULL
};
static const gchar *const tweakxl_aliases[] = {
  "tweakxl", NULL
};
static const gchar *const codeware_aliases[] = {
  "codeware", NULL
};
static const gchar *const redmod_aliases[] = {
  "redmod", "redmod.exe", NULL
};

static const FrameworkDefinition definitions[] = {
  { "cet", "Cyber Engine Tweaks",
    "bin/x64/plugins/cyber_engine_tweaks.asi", cet_aliases },
  { "red4ext", "RED4ext", "red4ext/RED4ext.dll", red4ext_aliases },
  { "archivexl", "ArchiveXL", "red4ext/plugins/ArchiveXL/ArchiveXL.dll",
    archivexl_aliases },
  { "redscript", "Redscript", "engine/tools/scc.exe", redscript_aliases },
  { "tweakxl", "TweakXL", "red4ext/plugins/TweakXL/TweakXL.dll",
    tweakxl_aliases },
  { "codeware", "Codeware", "red4ext/plugins/Codeware/Codeware.dll",
    codeware_aliases },
  { "redmod", "REDmod", "tools/redmod/bin/redMod.exe", redmod_aliases },
};

static void
framework_free (CnFramework *framework)
{
  if (framework == NULL)
    return;

  g_free (framework->id);
  g_free (framework->name);
  g_free (framework->relative_path);
  g_free (framework->found_path);
  g_free (framework);
}

static gboolean
name_matches_aliases (const gchar *text, const gchar *const *aliases)
{
  if (text == NULL || *text == '\0')
    return FALSE;

  gchar *normalised = g_utf8_strdown (text, -1);
  GString *compact = g_string_new (NULL);

  for (const gchar *p = normalised; *p != '\0'; p++)
    {
      if (g_ascii_isalnum (*p))
        g_string_append_c (compact, *p);
    }

  gboolean matched = FALSE;

  for (guint i = 0; aliases != NULL && aliases[i] != NULL && !matched; i++)
    {
      GString *alias = g_string_new (NULL);

      for (const gchar *p = aliases[i]; *p != '\0'; p++)
        {
          if (g_ascii_isalnum (*p))
            g_string_append_c (alias, g_ascii_tolower (*p));
        }

      if (alias->len >= 3 && compact->len >= 3 &&
          (strstr (compact->str, alias->str) != NULL ||
           strstr (alias->str, compact->str) != NULL))
        matched = TRUE;

      g_string_free (alias, TRUE);
    }

  g_string_free (compact, TRUE);
  g_free (normalised);
  return matched;
}

static gboolean
mod_contains_framework (const gchar *mod_path, const FrameworkDefinition *def)
{
  if (mod_path == NULL || !g_file_test (mod_path, G_FILE_TEST_IS_DIR))
    return FALSE;

  gchar *candidate = g_build_filename (mod_path, def->relative, NULL);
  gboolean found = g_file_test (candidate, G_FILE_TEST_EXISTS);
  g_free (candidate);

  if (found)
    return TRUE;

  /* Some archives keep an extra wrapper folder. Probe the usual layouts. */
  static const gchar *const wrappers[] = {
    "Cyberpunk 2077", "game", "root", NULL
  };

  for (guint i = 0; wrappers[i] != NULL && !found; i++)
    {
      gchar *wrapped = g_build_filename (mod_path, wrappers[i],
                                         def->relative, NULL);
      found = g_file_test (wrapped, G_FILE_TEST_EXISTS);
      g_free (wrapped);
    }

  return found;
}

GPtrArray *
cn_frameworks_detect_ex (const gchar *game_path,
                         GPtrArray *mods,
                         GHashTable *enabled_keys)
{
  GPtrArray *result = g_ptr_array_new_with_free_func (
    (GDestroyNotify) framework_free);

  /* Game-gated: never report runtime frameworks for an absent install. */
  if (game_path == NULL || *game_path == '\0' ||
      !g_file_test (game_path, G_FILE_TEST_IS_DIR))
    return result;

  for (guint i = 0; i < G_N_ELEMENTS (definitions); i++)
    {
      const FrameworkDefinition *def = &definitions[i];
      CnFramework *framework = g_new0 (CnFramework, 1);
      framework->id = g_strdup (def->id);
      framework->name = g_strdup (def->name);
      framework->relative_path = g_strdup (def->relative);

      gchar *installed = g_build_filename (game_path, def->relative, NULL);
      gchar *alternate = NULL;

      if (g_strcmp0 (def->id, "redmod") == 0 && !g_file_test (installed, G_FILE_TEST_EXISTS))
        {
          alternate = g_build_filename (game_path, "tools", "redmod",
                                        "redMod.exe", NULL);

          if (g_file_test (alternate, G_FILE_TEST_EXISTS))
            {
              g_free (installed);
              installed = alternate;
              alternate = NULL;
            }
        }

      if (g_file_test (installed, G_FILE_TEST_EXISTS))
        {
          framework->state = CN_FRAMEWORK_INSTALLED;
          framework->found_path = installed;
          installed = NULL;
          alternate = NULL;
        }
      else
        {
          g_free (alternate);
          g_free (installed);
          framework->state = CN_FRAMEWORK_MISSING;

          for (guint m = 0; mods != NULL && m < mods->len; m++)
            {
              CnMod *mod = g_ptr_array_index (mods, m);

              if (!name_matches_aliases (mod->folder_name, def->aliases) &&
                  !name_matches_aliases (mod->name, def->aliases))
                continue;

              /* A folder with the framework name is enough to consider it
               * staged; prefer a real contained file for found_path. */
              framework->found_path = g_strdup (mod->path);
              gboolean enabled = TRUE;

              if (enabled_keys != NULL)
                {
                  enabled = g_hash_table_contains (enabled_keys,
                                                   mod->folder_name) ||
                            (mod->name != NULL &&
                             g_hash_table_contains (enabled_keys, mod->name));
                }

              framework->state = enabled ? CN_FRAMEWORK_NOT_DEPLOYED
                                         : CN_FRAMEWORK_NOT_ENABLED;
              break;
            }

          if (framework->state == CN_FRAMEWORK_MISSING && mods != NULL)
            {
              /* Also match archives whose folder name differs but which
               * contain the exact framework payload. */
              for (guint m = 0; m < mods->len; m++)
                {
                  CnMod *mod = g_ptr_array_index (mods, m);

                  if (!mod_contains_framework (mod->path, def))
                    continue;

                  framework->found_path = g_strdup (mod->path);
                  gboolean enabled = TRUE;

                  if (enabled_keys != NULL)
                    enabled = g_hash_table_contains (enabled_keys,
                                                     mod->folder_name);
                  framework->state = enabled ? CN_FRAMEWORK_NOT_DEPLOYED
                                             : CN_FRAMEWORK_NOT_ENABLED;
                  break;
                }
            }
        }

      g_ptr_array_add (result, framework);
    }

  return result;
}

GPtrArray *
cn_frameworks_detect (const gchar *game_path,
                      const gchar *mods_dir,
                      const gchar *personal_prefixes)
{
  if (game_path == NULL || !g_file_test (game_path, G_FILE_TEST_IS_DIR))
    return g_ptr_array_new_with_free_func ((GDestroyNotify) framework_free);

  GPtrArray *mods = mods_dir != NULL
                      ? cn_mods_scan_lenient (mods_dir, personal_prefixes,
                                              "NCPD")
                      : NULL;
  GPtrArray *result = cn_frameworks_detect_ex (game_path, mods, NULL);

  if (mods != NULL)
    cn_mods_free (mods);

  return result;
}

void
cn_frameworks_free (GPtrArray *frameworks)
{
  if (frameworks != NULL)
    g_ptr_array_unref (frameworks);
}

const gchar *
cn_framework_state_name (CnFrameworkState state)
{
  switch (state)
    {
    case CN_FRAMEWORK_INSTALLED:
      return "installed";
    case CN_FRAMEWORK_NOT_DEPLOYED:
      return "not_deployed";
    case CN_FRAMEWORK_NOT_ENABLED:
      return "not_enabled";
    case CN_FRAMEWORK_MISSING:
    default:
      return "missing";
    }
}

const gchar *
cn_framework_state_label (CnFrameworkState state)
{
  switch (state)
    {
    case CN_FRAMEWORK_INSTALLED:
      return "INSTALLED";
    case CN_FRAMEWORK_NOT_DEPLOYED:
      return "NOT DEPLOYED";
    case CN_FRAMEWORK_NOT_ENABLED:
      return "NOT ENABLED";
    case CN_FRAMEWORK_MISSING:
    default:
      return "MISSING";
    }
}

const gchar *
cn_framework_state_css (CnFrameworkState state)
{
  switch (state)
    {
    case CN_FRAMEWORK_INSTALLED:
      return "cn-pill-ok";
    case CN_FRAMEWORK_NOT_DEPLOYED:
      return "cn-pill-warn";
    case CN_FRAMEWORK_NOT_ENABLED:
      return "cn-pill-info";
    case CN_FRAMEWORK_MISSING:
    default:
      return "cn-pill-bad";
    }
}
