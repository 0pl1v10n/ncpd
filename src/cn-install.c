#include "cn-install.h"

#include "cn-filemap.h"
#include "cn-notes.h"

#include <stdlib.h>
#include <string.h>

/* Lower-case alphanumeric signature used for fuzzy folder matching. */
static gchar *
normalise (const gchar *text)
{
  GString *out = g_string_new (NULL);

  for (const gchar *p = text; p != NULL && *p != '\0'; p++)
    {
      if (g_ascii_isalnum (*p))
        g_string_append_c (out, g_ascii_tolower (*p));
    }

  return g_string_free (out, FALSE);
}

static gboolean
key_matches_folder (const gchar *key, const gchar *folder)
{
  gchar *a = normalise (key);
  gchar *b = normalise (folder);
  gboolean equal = g_strcmp0 (a, b) == 0;
  g_free (a);
  g_free (b);
  return equal;
}

static const gchar *
resolve_source_path (CnPackMod *mod, GPtrArray *mods)
{
  if (mod == NULL)
    return NULL;

  if (mod->path != NULL && *mod->path != '\0' &&
      g_file_test (mod->path, G_FILE_TEST_IS_DIR))
    return mod->path;

  if (mod->nexus_mod_id > 0)
    {
      for (guint i = 0; mods != NULL && i < mods->len; i++)
        {
          CnMod *candidate = g_ptr_array_index (mods, i);

          if (candidate->mod_id == mod->nexus_mod_id)
            return candidate->path;
        }
    }

  for (guint i = 0; mods != NULL && i < mods->len; i++)
    {
      CnMod *candidate = g_ptr_array_index (mods, i);

      if (key_matches_folder (mod->key, candidate->folder_name))
        return candidate->path;
    }

  for (guint i = 0; mods != NULL && i < mods->len; i++)
    {
      CnMod *candidate = g_ptr_array_index (mods, i);

      if (mod->name != NULL && key_matches_folder (mod->name, candidate->name))
        return candidate->path;
    }

  return NULL;
}

CnMod *
cn_install_find_folder (CnPackMod *mod, GPtrArray *mods)
{
  const gchar *path = resolve_source_path (mod, mods);

  if (path == NULL || mods == NULL)
    return NULL;

  for (guint i = 0; i < mods->len; i++)
    {
      CnMod *candidate = g_ptr_array_index (mods, i);

      if (g_strcmp0 (candidate->path, path) == 0)
        return candidate;
    }

  return NULL;
}

gboolean
cn_install_mod_is_pack_matched (CnPack *pack, GPtrArray *mods, CnMod *mod)
{
  if (pack == NULL || mods == NULL || mod == NULL)
    return FALSE;

  for (guint i = 0; pack->mods != NULL && i < pack->mods->len; i++)
    {
      CnPackMod *pack_mod = g_ptr_array_index (pack->mods, i);

      if (cn_install_find_folder (pack_mod, mods) == mod)
        return TRUE;
    }

  return FALSE;
}

static gboolean
string_array_contains (GPtrArray *array, const gchar *value)
{
  if (array == NULL || value == NULL)
    return FALSE;

  for (guint i = 0; i < array->len; i++)
    {
      if (g_strcmp0 (g_ptr_array_index (array, i), value) == 0)
        return TRUE;
    }

  return FALSE;
}

gboolean
cn_install_custom_selected (GPtrArray *enabled_mods,
                            GPtrArray *disabled_mods,
                            const gchar *key)
{
  return key != NULL && cn_mod_is_custom_key (key) &&
         string_array_contains (enabled_mods, key) &&
         !string_array_contains (disabled_mods, key);
}

GPtrArray *
cn_install_enabled_custom_keys (CnPack *pack,
                                GPtrArray *mods,
                                GPtrArray *enabled_mods,
                                GPtrArray *disabled_mods)
{
  GPtrArray *keys = g_ptr_array_new_with_free_func (g_free);

  if (mods == NULL)
    return keys;

  GHashTable *matched = g_hash_table_new (g_direct_hash, g_direct_equal);

  if (pack != NULL)
    {
      for (guint i = 0; pack->mods != NULL && i < pack->mods->len; i++)
        {
          CnPackMod *pack_mod = g_ptr_array_index (pack->mods, i);
          CnMod *found = cn_install_find_folder (pack_mod, mods);

          if (found != NULL)
            g_hash_table_add (matched, found);
        }
    }

  for (guint i = 0; i < mods->len; i++)
    {
      CnMod *mod = g_ptr_array_index (mods, i);

      if (!cn_mod_is_custom_candidate (mod) ||
          g_hash_table_contains (matched, mod))
        continue;

      gchar *key = cn_mod_custom_key (mod);

      if (cn_install_custom_selected (enabled_mods, disabled_mods, key))
        g_ptr_array_add (keys, key);
      else
        g_free (key);
    }

  g_hash_table_destroy (matched);
  return keys;
}

static CnDeployFile *
find_deploy_file (CnDeployment *deployment, const gchar *relative)
{
  for (guint i = 0; i < deployment->files->len; i++)
    {
      CnDeployFile *file = g_ptr_array_index (deployment->files, i);

      if (g_strcmp0 (file->relative, relative) == 0)
        return file;
    }

  return NULL;
}

static gint
rank_for_key (GPtrArray *load_order, const gchar *key, guint fallback)
{
  if (load_order == NULL)
    return (gint) fallback;

  for (guint i = 0; i < load_order->len; i++)
    {
      if (g_strcmp0 (g_ptr_array_index (load_order, i), key) == 0)
        return (gint) i;
    }

  return (gint) load_order->len + (gint) fallback;
}

typedef struct
{
  const gchar *key;
  gint rank;
  guint index;
} OrderedKey;

static int
ordered_key_compare (const void *a, const void *b)
{
  const OrderedKey *ka = a;
  const OrderedKey *kb = b;

  if (ka->rank != kb->rank)
    return ka->rank - kb->rank;

  return (gint) (ka->index - kb->index);
}

CnDeployment *
cn_install_plan_ex (CnPack *pack,
                    GPtrArray *enabled,
                    GPtrArray *mods,
                    GPtrArray *load_order,
                    GPtrArray **missing,
                    GPtrArray **conflicts,
                    GError **error)
{
  CnDeployment *deployment = cn_deployment_new ();
  GPtrArray *missing_result = g_ptr_array_new_with_free_func (g_free);
  GPtrArray *conflict_result = g_ptr_array_new_with_free_func (g_free);
  gboolean ok = TRUE;
  (void) error;

  cn_deployment_set_load_order (deployment, load_order);

  /* Per-mod file overrides: files the user marked as managed replacements
   * are dropped from their mod's contribution to the plan. */
  CnModNotes *mod_notes = cn_mod_notes_load_default (NULL);

  /* Order enabled mods by the user's load order, packing the rest in their
   * resolved order. First mod wins file conflicts and archive priority. */
  GPtrArray *ordered_keys = g_ptr_array_new_with_free_func (g_free);
  OrderedKey *ordered = g_new0 (OrderedKey, enabled != NULL ? enabled->len : 0);

  for (guint i = 0; enabled != NULL && i < enabled->len; i++)
    {
      const gchar *key = g_ptr_array_index (enabled, i);
      ordered[i].key = key;
      ordered[i].rank = rank_for_key (load_order, key, i);
      ordered[i].index = i;
    }

  if (enabled != NULL && enabled->len > 1)
    qsort (ordered, enabled->len, sizeof (OrderedKey), ordered_key_compare);

  for (guint i = 0; enabled != NULL && i < enabled->len; i++)
    g_ptr_array_add (ordered_keys, g_strdup (ordered[i].key));

  g_free (ordered);

  for (guint i = 0; i < ordered_keys->len && ok; i++)
    {
      const gchar *key = g_ptr_array_index (ordered_keys, i);
      CnPackMod *mod = cn_pack_find_mod (pack, key);
      const gchar *source = NULL;
      const gchar *display_name = key;

      if (mod != NULL)
        {
          source = resolve_source_path (mod, mods);
          display_name = mod->name != NULL ? mod->name : key;

          if (source == NULL)
            {
              g_ptr_array_add (missing_result,
                               g_strdup_printf ("%s (%s)", mod->name, mod->key));
              continue;
            }
        }
      else if (cn_mod_is_custom_key (key))
        {
          CnMod *custom = cn_mods_find_by_custom_key (mods, key);

          if (custom == NULL || !cn_mod_is_custom_candidate (custom))
            {
              g_ptr_array_add (conflict_result,
                               g_strdup_printf ("Custom mod %s: not found on disk",
                                                key));
              continue;
            }

          source = custom->path;
          display_name = custom->name != NULL ? custom->name
                                              : custom->folder_name;
        }
      else
        {
          g_ptr_array_add (missing_result, g_strdup (key));
          continue;
        }

      CnDeployment *single = cn_deployment_new ();
      GError *tree_error = NULL;

      if (!cn_deployment_add_tree_owned (single, source, key, &tree_error))
        {
          gchar *message = g_strdup_printf (
            "%s: %s", display_name,
            tree_error != NULL ? tree_error->message : "cannot read folder");
          g_ptr_array_add (conflict_result, message);
          g_clear_error (&tree_error);
          cn_deployment_free (single);
          continue;
        }

      /* Drop user-excluded files for this mod before the merge. */
      GPtrArray *excluded = cn_mod_notes_excluded_for (mod_notes, key);

      for (gint f = (gint) single->files->len - 1; f >= 0; f--)
        {
          CnDeployFile *candidate = g_ptr_array_index (single->files,
                                                       (guint) f);
          gboolean drop = FALSE;

          for (guint e = 0; e < excluded->len; e++)
            {
              if (g_strcmp0 (candidate->relative,
                             g_ptr_array_index (excluded, e)) == 0)
                drop = TRUE;
            }

          if (drop)
            g_ptr_array_remove_index (single->files, (guint) f);
        }

      g_ptr_array_unref (excluded);

      for (guint f = 0; f < single->files->len; f++)
        {
          CnDeployFile *file = g_ptr_array_index (single->files, f);
          CnDeployFile *existing = find_deploy_file (deployment,
                                                     file->relative);

          if (existing != NULL)
            {
              if (g_strcmp0 (existing->sha256, file->sha256) != 0)
                {
                  gchar *message = g_strdup_printf (
                    "%s: %s wins over %s (different content)",
                    file->relative,
                    existing->owner != NULL ? existing->owner : "earlier mod",
                    file->owner != NULL ? file->owner : key);
                  g_ptr_array_add (conflict_result, message);
                }

              continue;
            }

          /* Move ownership from the temporary deployment. */
          g_ptr_array_index (single->files, f) = NULL;
          g_ptr_array_add (deployment->files, file);
        }

      cn_deployment_free (single);
    }

  g_ptr_array_unref (ordered_keys);

  if (ok)
    {
      for (guint i = 0; i < deployment->files->len; i++)
        {
          for (guint j = i + 1; j < deployment->files->len; j++)
            {
              CnDeployFile *a = g_ptr_array_index (deployment->files, i);
              CnDeployFile *b = g_ptr_array_index (deployment->files, j);

              if (g_strcmp0 (a->relative, b->relative) > 0)
                {
                  g_ptr_array_index (deployment->files, i) = b;
                  g_ptr_array_index (deployment->files, j) = a;
                }
            }
        }
    }

  cn_mod_notes_free (mod_notes);

  if (missing != NULL)
    *missing = missing_result;
  else
    g_ptr_array_unref (missing_result);

  if (conflicts != NULL)
    *conflicts = conflict_result;
  else
    g_ptr_array_unref (conflict_result);

  if (!ok)
    {
      cn_deployment_free (deployment);
      return NULL;
    }

  return deployment;
}

CnDeployment *
cn_install_plan (CnPack *pack,
                 GPtrArray *enabled,
                 GPtrArray *mods,
                 GPtrArray **missing,
                 GPtrArray **conflicts,
                 GError **error)
{
  return cn_install_plan_ex (pack, enabled, mods, NULL, missing, conflicts,
                             error);
}
