#include "cn-packops.h"

#include "cn-archive.h"
#include "cn-install.h"
#include "cn-mods.h"
#include "cn-profiles.h"
#include "cn-util.h"

#include <errno.h>
#include <glib/gstdio.h>
#include <string.h>
#include <sys/stat.h>

static GPtrArray *
array_new (void)
{
  return g_ptr_array_new_with_free_func (g_free);
}

static gboolean
array_contains (GPtrArray *array, const gchar *value)
{
  for (guint i = 0; array != NULL && i < array->len; i++)
    {
      if (g_strcmp0 (g_ptr_array_index (array, i), value) == 0)
        return TRUE;
    }

  return FALSE;
}

static void
array_add (GPtrArray *array, const gchar *value)
{
  if (value != NULL && *value != '\0' && !array_contains (array, value))
    g_ptr_array_add (array, g_strdup (value));
}

void
cn_pack_update_plan_free (CnPackUpdatePlan *plan)
{
  if (plan == NULL)
    return;

  g_free (plan->from_version);
  g_free (plan->to_version);
  g_ptr_array_unref (plan->added_keys);
  g_ptr_array_unref (plan->removed_keys);
  g_ptr_array_unref (plan->changed_keys);
  g_ptr_array_unref (plan->unchanged_keys);
  g_ptr_array_unref (plan->new_required_keys);
  g_free (plan);
}

gboolean
cn_packops_mod_changed (CnPackMod *old_mod, CnPackMod *new_mod)
{
  if (old_mod == NULL || new_mod == NULL)
    return old_mod != new_mod;

  return g_strcmp0 (old_mod->version, new_mod->version) != 0 ||
         old_mod->file_id != new_mod->file_id ||
         old_mod->nexus_mod_id != new_mod->nexus_mod_id ||
         g_strcmp0 (old_mod->md5, new_mod->md5) != 0 ||
         old_mod->role != new_mod->role ||
         g_strcmp0 (old_mod->group, new_mod->group) != 0 ||
         old_mod->default_enabled != new_mod->default_enabled ||
         g_strcmp0 (old_mod->name, new_mod->name) != 0;
}

CnPackUpdatePlan *
cn_packops_plan (CnPack *old_pack, CnPack *new_pack)
{
  CnPackUpdatePlan *plan = g_new0 (CnPackUpdatePlan, 1);
  plan->from_version = g_strdup (old_pack != NULL ? old_pack->pack_version
                                                  : "");
  plan->to_version = g_strdup (new_pack != NULL ? new_pack->pack_version : "");
  plan->added_keys = array_new ();
  plan->removed_keys = array_new ();
  plan->changed_keys = array_new ();
  plan->unchanged_keys = array_new ();
  plan->new_required_keys = array_new ();

  if (new_pack != NULL)
    {
      for (guint i = 0; i < new_pack->mods->len; i++)
        {
          CnPackMod *mod = g_ptr_array_index (new_pack->mods, i);
          CnPackMod *old = old_pack != NULL ? cn_pack_find_mod (old_pack,
                                                                mod->key) : NULL;

          if (old == NULL)
            {
              array_add (plan->added_keys, mod->key);

              if (mod->role == CN_ROLE_CORE || mod->default_enabled)
                array_add (plan->new_required_keys, mod->key);
            }
          else if (cn_packops_mod_changed (old, mod))
            array_add (plan->changed_keys, mod->key);
          else
            array_add (plan->unchanged_keys, mod->key);
        }
    }

  if (old_pack != NULL)
    {
      for (guint i = 0; i < old_pack->mods->len; i++)
        {
          CnPackMod *mod = g_ptr_array_index (old_pack->mods, i);

          if (new_pack == NULL || cn_pack_find_mod (new_pack, mod->key) == NULL)
            array_add (plan->removed_keys, mod->key);
        }
    }

  return plan;
}

CnSelection *
cn_packops_migrate_selection (CnPack *old_pack,
                              CnPack *new_pack,
                              CnSelection *old_selection)
{
  (void) old_pack;
  CnSelection *migrated = cn_selection_new ();

  if (new_pack == NULL)
    return migrated;

  if (old_selection != NULL)
    {
      g_free (migrated->playstyle_id);
      migrated->playstyle_id = g_strdup (old_selection->playstyle_id);

      if (migrated->playstyle_id == NULL || *migrated->playstyle_id == '\0' ||
          cn_pack_find_mod (new_pack, migrated->playstyle_id) != NULL)
        {
          /* playstyle ids are not mod keys; validated against playstyles
           * below instead. */
        }

      gboolean playstyle_exists = FALSE;

      for (guint i = 0; i < new_pack->playstyles->len; i++)
        {
          CnPackPlaystyle *style = g_ptr_array_index (new_pack->playstyles, i);

          if (g_strcmp0 (style->id, migrated->playstyle_id) == 0)
            playstyle_exists = TRUE;
        }

      if (!playstyle_exists && new_pack->playstyles->len > 0)
        {
          CnPackPlaystyle *style = g_ptr_array_index (new_pack->playstyles, 0);
          g_free (migrated->playstyle_id);
          migrated->playstyle_id = g_strdup (style->id);
        }

      for (guint i = 0; i < old_selection->groups->len; i++)
        {
          const gchar *group_id = g_ptr_array_index (old_selection->groups, i);

          if (cn_pack_find_group (new_pack, group_id) != NULL)
            array_add (migrated->groups, group_id);
        }

      for (guint i = 0; i < old_selection->enabled_mods->len; i++)
        {
          const gchar *key = g_ptr_array_index (old_selection->enabled_mods, i);
          CnPackMod *mod = cn_pack_find_mod (new_pack, key);

          if ((mod != NULL && mod->role != CN_ROLE_CORE) ||
              cn_mod_is_custom_key (key))
            array_add (migrated->enabled_mods, key);
        }

      for (guint i = 0; i < old_selection->disabled_mods->len; i++)
        {
          const gchar *key = g_ptr_array_index (old_selection->disabled_mods,
                                                i);
          CnPackMod *mod = cn_pack_find_mod (new_pack, key);

          if ((mod != NULL && mod->role != CN_ROLE_CORE) ||
              cn_mod_is_custom_key (key))
            array_add (migrated->disabled_mods, key);
        }

      for (guint i = 0; i < old_selection->load_order->len; i++)
        {
          const gchar *key = g_ptr_array_index (old_selection->load_order, i);

          if (cn_pack_find_mod (new_pack, key) != NULL ||
              cn_mod_is_custom_key (key))
            array_add (migrated->load_order, key);
        }
    }
  else if (new_pack->playstyles->len > 0)
    {
      CnPackPlaystyle *style = g_ptr_array_index (new_pack->playstyles, 0);
      g_free (migrated->playstyle_id);
      migrated->playstyle_id = g_strdup (style->id);
    }

  /* New mods join the tail of the load order in manifest order so earlier
   * user ordering is never disturbed. */
  for (guint i = 0; i < new_pack->mods->len; i++)
    {
      CnPackMod *mod = g_ptr_array_index (new_pack->mods, i);
      array_add (migrated->load_order, mod->key);
    }

  return migrated;
}

gboolean
cn_packops_apply_manifest_update (CnPack *old_pack,
                                  CnPack *new_pack,
                                  const gchar *remote_manifest_text,
                                  CnSelection *old_selection,
                                  const gchar *manifest_dest,
                                  const gchar *selection_dest,
                                  CnPackUpdatePlan **plan_out,
                                  CnSelection **selection_out,
                                  GError **error)
{
  if (plan_out != NULL)
    *plan_out = NULL;

  if (selection_out != NULL)
    *selection_out = NULL;

  if (new_pack == NULL)
    {
      g_set_error_literal (error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT,
                           "A valid remote pack is required");
      return FALSE;
    }

  CnPackUpdatePlan *plan = cn_packops_plan (old_pack, new_pack);
  CnSelection *migrated = cn_packops_migrate_selection (old_pack, new_pack,
                                                        old_selection);
  gchar *prior_manifest = NULL;
  gsize prior_length = 0;
  gboolean had_prior = FALSE;
  gboolean ok = TRUE;

  if (manifest_dest != NULL)
    {
      if (remote_manifest_text == NULL)
        {
          g_set_error_literal (error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT,
                               "Remote manifest text is required");
          ok = FALSE;
        }
      else
        {
          had_prior = g_file_get_contents (manifest_dest, &prior_manifest,
                                           &prior_length, NULL);
          ok = cn_write_file_atomic (manifest_dest, remote_manifest_text,
                                     strlen (remote_manifest_text), error);
        }
    }

  if (ok && selection_dest != NULL)
    {
      ok = cn_selection_save (migrated, selection_dest, error);

      if (!ok && manifest_dest != NULL)
        {
          /* Roll the manifest back so the pair never disagrees. */
          GError *rollback_error = NULL;

          if (had_prior)
            cn_write_file_atomic (manifest_dest, prior_manifest, prior_length,
                                  &rollback_error);
          else
            g_remove (manifest_dest);

          g_clear_error (&rollback_error);
        }
    }

  if (ok)
    {
      if (plan_out != NULL)
        *plan_out = plan;
      else
        cn_pack_update_plan_free (plan);

      if (selection_out != NULL)
        *selection_out = migrated;
      else
        cn_selection_free (migrated);
    }
  else
    {
      cn_pack_update_plan_free (plan);
      cn_selection_free (migrated);
    }

  g_free (prior_manifest);
  return ok;
}

/* ------------------------------------------------------------------------- */
/* Transactional staged mod installation                                     */
/* ------------------------------------------------------------------------- */

typedef struct
{
  gchar *key;
  gchar *dest;    /* live folder path */
  gchar *staged;  /* replacement folder inside the transaction temp root */
  gchar *backup;  /* moved-aside previous folder, or NULL */
  gboolean install;
  gboolean swapped;
  gboolean backed_up;
} PackSwapItem;

static void
pack_swap_item_free (PackSwapItem *item)
{
  if (item == NULL)
    return;

  g_free (item->key);
  g_free (item->dest);
  g_free (item->staged);
  g_free (item->backup);
  g_free (item);
}

static gboolean
write_mod_meta (CnPackMod *mod, const gchar *folder, GError **error)
{
  gchar *meta_path = g_build_filename (folder, "meta.ini", NULL);
  GHashTable *existing = cn_parse_ini_file (meta_path);
  const gchar *existing_id = existing != NULL
                               ? g_hash_table_lookup (existing, "modid")
                               : NULL;

  if (mod->nexus_mod_id > 0 && existing_id != NULL && *existing_id != '\0' &&
      g_ascii_strtoll (existing_id, NULL, 10) != mod->nexus_mod_id)
    {
      g_set_error (error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA,
                   "Staged meta.ini for '%s' names Nexus mod %s, expected %"
                   G_GINT64_FORMAT, mod->key, existing_id, mod->nexus_mod_id);
      if (existing != NULL)
        g_hash_table_destroy (existing);
      g_free (meta_path);
      return FALSE;
    }

  GString *contents = g_string_new (NULL);

  if (existing != NULL)
    {
      GHashTableIter iter;
      gpointer key;
      gpointer value;

      g_hash_table_iter_init (&iter, existing);

      while (g_hash_table_iter_next (&iter, &key, &value))
        g_string_append_printf (contents, "%s=%s\n",
                                (const gchar *) key,
                                (const gchar *) value);

      g_hash_table_destroy (existing);
    }

  if (mod->nexus_mod_id > 0)
    {
      /* Rewrite the id fields deterministically (appending duplicates could
       * confuse INI readers); existing values were validated above. */
      gchar *id_line = g_strdup_printf ("modid=%" G_GINT64_FORMAT "\n",
                                        mod->nexus_mod_id);
      gchar *file_line = g_strdup_printf ("fileid=%" G_GINT64_FORMAT "\n",
                                          mod->file_id);
      gchar *name_line = g_strdup_printf ("nexusname=%s\n",
                                          mod->name != NULL ? mod->name : "");
      gchar *version_line = g_strdup_printf (
        "version=%s\n", mod->version != NULL ? mod->version : "");

      g_string_append (contents, id_line);
      g_string_append (contents, file_line);
      g_string_append (contents, name_line);
      g_string_append (contents, version_line);
      g_free (id_line);
      g_free (file_line);
      g_free (name_line);
      g_free (version_line);
    }

  gboolean ok = cn_write_file_atomic (meta_path, contents->str, contents->len,
                                      error);
  g_string_free (contents, TRUE);
  g_free (meta_path);
  return ok;
}

static gboolean
path_is_direct_child (const gchar *path, const gchar *parent)
{
  gchar *canonical_path = g_canonicalize_filename (path, NULL);
  gchar *canonical_parent = g_canonicalize_filename (parent, NULL);
  gchar *prefix = g_strconcat (canonical_parent, "/", NULL);
  gboolean inside = g_str_has_prefix (canonical_path, prefix) &&
                    strchr (canonical_path + strlen (prefix), '/') == NULL;

  g_free (prefix);
  g_free (canonical_path);
  g_free (canonical_parent);
  return inside;
}

static gchar *
dest_folder_name (CnPackMod *mod, GPtrArray *mods)
{
  CnMod *found = cn_install_find_folder (mod, mods);

  if (found != NULL)
    return g_strdup (found->folder_name);

  if (mod->path != NULL && *mod->path != '\0')
    {
      gchar *base = g_path_get_basename (mod->path);

      if (base != NULL && *base != '\0' && g_strcmp0 (base, ".") != 0)
        return base;

      g_free (base);
    }

  const gchar *source = mod->name != NULL && *mod->name != '\0' ? mod->name
                                                                : mod->key;
  return cn_profile_slugify (source);
}

gboolean
cn_packops_apply_staged_mods (CnPack *old_pack,
                              CnPack *new_pack,
                              CnPackUpdatePlan *plan,
                              GHashTable *staged_roots,
                              const gchar *mods_dir,
                              GPtrArray **changed_out,
                              GError **error)
{
  if (changed_out != NULL)
    *changed_out = NULL;

  if (plan == NULL || new_pack == NULL || mods_dir == NULL ||
      !g_file_test (mods_dir, G_FILE_TEST_IS_DIR))
    {
      g_set_error_literal (error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT,
                           "A plan, new pack and mods directory are required");
      return FALSE;
    }

  if (g_mkdir_with_parents (mods_dir, 0755) != 0)
    {
      g_set_error (error, G_IO_ERROR, g_io_error_from_errno (errno),
                   "Cannot create '%s'", mods_dir);
      return FALSE;
    }

  GPtrArray *mods = cn_mods_scan (mods_dir, NULL);
  GPtrArray *items = g_ptr_array_new_with_free_func (
    (GDestroyNotify) pack_swap_item_free);
  gchar *transaction_root = g_build_filename (mods_dir,
                                              ".ncpd-packops-XXXXXX", NULL);

  if (g_mkdtemp (transaction_root) == NULL)
    {
      g_set_error (error, G_IO_ERROR, g_io_error_from_errno (errno),
                   "Cannot create a pack update staging directory");
      g_free (transaction_root);
      cn_mods_free (mods);
      g_ptr_array_unref (items);
      return FALSE;
    }

  gboolean ok = TRUE;
  guint counter = 0;

  /* Build every replacement folder before touching a live folder. */
  GPtrArray *install_keys = array_new ();
  for (guint i = 0; i < plan->added_keys->len; i++)
    array_add (install_keys, g_ptr_array_index (plan->added_keys, i));
  for (guint i = 0; i < plan->changed_keys->len; i++)
    array_add (install_keys, g_ptr_array_index (plan->changed_keys, i));

  for (guint i = 0; ok && i < install_keys->len; i++)
    {
      const gchar *key = g_ptr_array_index (install_keys, i);
      const gchar *staged_root = staged_roots != NULL
                                   ? g_hash_table_lookup (staged_roots, key)
                                   : NULL;

      if (staged_root == NULL || !g_file_test (staged_root, G_FILE_TEST_IS_DIR))
        {
          g_set_error (error, G_IO_ERROR, G_IO_ERROR_NOT_FOUND,
                       "No staged folder supplied for updated mod '%s'", key);
          ok = FALSE;
          break;
        }

      CnPackMod *mod = cn_pack_find_mod (new_pack, key);
      gchar *staged = g_strdup_printf ("%s/staged-%u", transaction_root,
                                       counter);
      ok = cn_copy_tree (staged_root, staged, error);

      if (ok)
        ok = write_mod_meta (mod, staged, error);

      PackSwapItem *item = g_new0 (PackSwapItem, 1);
      item->key = g_strdup (key);
      gchar *folder = dest_folder_name (mod, mods);
      item->dest = g_build_filename (mods_dir, folder, NULL);
      g_free (folder);
      item->staged = staged;
      item->install = TRUE;
      item->backup = g_strdup_printf ("%s/old-%u", transaction_root, counter);
      counter++;
      g_ptr_array_add (items, item);
    }

  g_ptr_array_unref (install_keys);

  for (guint i = 0; ok && i < plan->removed_keys->len; i++)
    {
      const gchar *key = g_ptr_array_index (plan->removed_keys, i);
      CnPackMod *old_mod = old_pack != NULL ? cn_pack_find_mod (old_pack, key)
                                            : NULL;

      if (old_mod == NULL)
        continue;

      CnMod *found = cn_install_find_folder (old_mod, mods);

      if (found == NULL || !path_is_direct_child (found->path, mods_dir))
        continue;

      PackSwapItem *item = g_new0 (PackSwapItem, 1);
      item->key = g_strdup (key);
      item->dest = g_strdup (found->path);
      item->backup = g_strdup_printf ("%s/old-%u", transaction_root, counter);
      counter++;
      g_ptr_array_add (items, item);
    }

  cn_mods_free (mods);

  /* Duplicate destination check before any swap. */
  for (guint i = 0; ok && i < items->len; i++)
    {
      PackSwapItem *a = g_ptr_array_index (items, i);

      for (guint j = i + 1; j < items->len; j++)
        {
          PackSwapItem *b = g_ptr_array_index (items, j);

          if (g_strcmp0 (a->dest, b->dest) == 0)
            {
              g_set_error (error, G_IO_ERROR, G_IO_ERROR_EXISTS,
                           "Pack update would touch '%s' twice", a->dest);
              ok = FALSE;
              break;
            }
        }
    }

  /* Swap phase: move live folders aside, move replacements into place. */
  for (guint i = 0; ok && i < items->len; i++)
    {
      PackSwapItem *item = g_ptr_array_index (items, i);

      if (g_file_test (item->dest, G_FILE_TEST_EXISTS))
        {
          if (g_rename (item->dest, item->backup) != 0)
            {
              g_set_error (error, G_IO_ERROR, g_io_error_from_errno (errno),
                           "Cannot set aside '%s'", item->dest);
              ok = FALSE;
              break;
            }

          item->backed_up = TRUE;
        }

      if (item->install)
        {
          if (g_rename (item->staged, item->dest) != 0)
            {
              g_set_error (error, G_IO_ERROR, g_io_error_from_errno (errno),
                           "Cannot install updated folder '%s'", item->dest);
              ok = FALSE;
              break;
            }

          item->swapped = TRUE;
        }
    }

  if (!ok)
    {
      /* Roll back in reverse order. */
      for (gint i = (gint) items->len - 1; i >= 0; i--)
        {
          PackSwapItem *item = g_ptr_array_index (items, (guint) i);

          if (item->swapped)
            cn_remove_tree (item->dest);

          if (item->backed_up)
            {
              if (g_file_test (item->dest, G_FILE_TEST_EXISTS))
                cn_remove_tree (item->dest);

              g_rename (item->backup, item->dest);
            }
        }
    }
  else if (changed_out != NULL)
    {
      GPtrArray *changed = array_new ();

      for (guint i = 0; i < items->len; i++)
        {
          PackSwapItem *item = g_ptr_array_index (items, i);
          array_add (changed, item->dest);
        }

      *changed_out = changed;
    }

  cn_remove_tree (transaction_root);

  g_free (transaction_root);
  g_ptr_array_unref (items);
  return ok;
}
