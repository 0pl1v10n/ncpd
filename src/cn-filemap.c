#include "cn-filemap.h"

#include "cn-util.h"

#include <errno.h>
#include <gio/gio.h>
#include <glib/gstdio.h>
#include <string.h>

static const gchar *const required_tops[] = {
  "bin", "r6", "archive", "red4ext", "engine", "mods", "tools", NULL
};

gboolean
cn_filemap_is_required_top (const gchar *name)
{
  if (name == NULL)
    return FALSE;

  for (guint i = 0; required_tops[i] != NULL; i++)
    {
      if (g_strcmp0 (name, required_tops[i]) == 0)
        return TRUE;
    }

  return FALSE;
}

static gboolean
extension_is_routed (const gchar *path)
{
  if (path == NULL)
    return FALSE;

  return g_str_has_suffix (path, ".archive") ||
         g_str_has_suffix (path, ".xl") ||
         g_str_has_suffix (path, ".archive.xl");
}

gchar *
cn_filemap_map_relative (const gchar *relative)
{
  if (relative == NULL || *relative == '\0')
    return NULL;

  if (g_path_is_absolute (relative))
    return NULL;

  gchar *normalised = g_strdup (relative);
  g_strdelimit (normalised, "\\", '/');

  /* Drop leading "./" and slash repetitions. */
  const gchar *start = normalised;
  while (start[0] == '.' && start[1] == '/')
    start += 2;
  while (*start == '/')
    start++;

  gchar *lower = g_ascii_strdown (start, -1);
  g_free (normalised);

  gchar **parts = g_strsplit (lower, "/", -1);
  guint count = g_strv_length (parts);
  GPtrArray *clean = g_ptr_array_new ();

  for (guint i = 0; i < count; i++)
    {
      if (parts[i] == NULL || *parts[i] == '\0' || g_strcmp0 (parts[i], ".") == 0)
        continue;

      if (g_strcmp0 (parts[i], "..") == 0)
        {
          g_ptr_array_unref (clean);
          g_strfreev (parts);
          g_free (lower);
          return NULL;
        }

      g_ptr_array_add (clean, g_strdup (parts[i]));
    }

  g_strfreev (parts);
  g_free (lower);

  if (clean->len == 0)
    {
    g_ptr_array_free (clean, TRUE);
    return NULL;
  }

  gchar *last = g_ptr_array_index (clean, clean->len - 1);
  guint start_index = G_MAXUINT;

  for (guint i = 0; i < clean->len; i++)
    {
      const gchar *part = g_ptr_array_index (clean, i);

      if (cn_filemap_is_required_top (part))
        {
          start_index = i;
          break;
        }
    }

  gchar *result = NULL;

  if (start_index != G_MAXUINT)
    {
      GString *out = g_string_new (NULL);

      for (guint i = start_index; i < clean->len; i++)
        {
          if (i > start_index)
            g_string_append_c (out, '/');

          g_string_append (out, (const gchar *) g_ptr_array_index (clean, i));
        }

      result = g_string_free (out, FALSE);

      if (g_str_has_prefix (result, "archive/pc/patch/"))
        {
          gchar *remapped = g_strdup_printf ("archive/pc/mod/%s",
                                             result + strlen ("archive/pc/patch/"));
          g_free (result);
          result = remapped;
        }
    }
  else if (extension_is_routed (last))
    {
      result = g_strdup_printf ("archive/pc/mod/%s", last);
    }
  else if (g_str_has_suffix (last, ".reds"))
    {
      result = g_strdup_printf ("r6/scripts/%s", last);
    }

  g_ptr_array_unref (clean);
  return result;
}

gchar *
cn_filemap_archive_dir (const gchar *game_path)
{
  if (game_path == NULL)
    return NULL;

  gchar *archive = g_build_filename (game_path, "archive", NULL);
  gchar *pc = g_build_filename (archive, "pc", NULL);
  gchar *mod = g_build_filename (pc, "mod", NULL);

  g_free (archive);
  g_free (pc);
  return mod;
}

gchar *
cn_filemap_archive_modlist_path (const gchar *game_path)
{
  gchar *dir = cn_filemap_archive_dir (game_path);

  if (dir == NULL)
    return NULL;

  gchar *path = g_build_filename (dir, "modlist.txt", NULL);
  g_free (dir);
  return path;
}

static gchar *
modlist_state_path (const gchar *game_path)
{
  gchar *staging = cn_deploy_staging_root (game_path);

  if (staging == NULL)
    return NULL;

  gchar *path = g_build_filename (staging, "archive_modlist.state", NULL);
  g_free (staging);
  return path;
}

gboolean
cn_filemap_is_managed_modlist (const gchar *game_path)
{
  gchar *state_path = modlist_state_path (game_path);
  gboolean managed = state_path != NULL &&
                     g_file_test (state_path, G_FILE_TEST_IS_REGULAR);
  g_free (state_path);
  return managed;
}

gboolean
cn_filemap_write_modlist (const gchar *game_path,
                          GPtrArray *archive_names,
                          gboolean *written,
                          GError **error)
{
  if (written != NULL)
    *written = FALSE;

  if (game_path == NULL)
    {
      g_set_error_literal (error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT,
                           "Game path is required");
      return FALSE;
    }

  gchar *dest = cn_filemap_archive_modlist_path (game_path);
  gchar *state_path = modlist_state_path (game_path);

  if (archive_names == NULL || archive_names->len == 0)
    {
      g_free (dest);
      g_free (state_path);
      return cn_filemap_cleanup_modlist (game_path, error);
    }

  GString *content = g_string_new (NULL);

  for (guint i = 0; i < archive_names->len; i++)
    {
      const gchar *name = g_ptr_array_index (archive_names, i);

      if (name == NULL || *name == '\0')
        continue;

      g_string_append (content, name);
      g_string_append (content, "\r\n");
    }

  if (content->len == 0)
    {
      g_string_free (content, TRUE);
      g_free (dest);
      g_free (state_path);
      return cn_filemap_cleanup_modlist (game_path, error);
    }

  if (g_file_test (dest, G_FILE_TEST_EXISTS))
    {
      gchar *existing = NULL;
      gchar *state = NULL;

      gboolean owned = FALSE;

      if (state_path != NULL &&
          g_file_get_contents (state_path, &state, NULL, NULL) &&
          g_file_get_contents (dest, &existing, NULL, NULL))
        owned = g_strcmp0 (existing, state) == 0;

      g_free (existing);
      g_free (state);

      if (!owned)
        {
          /* Custom archive order: never overwrite it. */
          g_info ("Archive load order: preserving existing custom modlist.txt");
          g_string_free (content, TRUE);
          g_free (dest);
          g_free (state_path);
          return TRUE;
        }
    }

  gchar *dir = g_path_get_dirname (dest);

  if (g_mkdir_with_parents (dir, 0755) != 0)
    {
      g_set_error (error, G_IO_ERROR, g_io_error_from_errno (errno),
                   "Cannot create '%s'", dir);
      g_free (dir);
      g_string_free (content, TRUE);
      g_free (dest);
      g_free (state_path);
      return FALSE;
    }

  g_free (dir);

  gchar *state_dir = state_path != NULL ? g_path_get_dirname (state_path) : NULL;

  if (state_dir != NULL)
    {
      g_mkdir_with_parents (state_dir, 0755);
      g_free (state_dir);
    }

  gboolean ok = g_file_set_contents (dest, content->str, (gssize) content->len,
                                     error);

  if (ok && state_path != NULL)
    ok = g_file_set_contents (state_path, content->str,
                              (gssize) content->len, error);

  if (ok && written != NULL)
    *written = TRUE;

  if (ok)
    g_info ("Archive load order: wrote modlist.txt with %u archive(s)",
            archive_names->len);

  g_string_free (content, TRUE);
  g_free (dest);
  g_free (state_path);
  return ok;
}

gboolean
cn_filemap_cleanup_modlist (const gchar *game_path, GError **error)
{
  if (game_path == NULL)
    return TRUE;

  gchar *dest = cn_filemap_archive_modlist_path (game_path);
  gchar *state_path = modlist_state_path (game_path);
  gchar *state = NULL;
  gchar *existing = NULL;
  gboolean owned = FALSE;

  if (state_path != NULL &&
      g_file_get_contents (state_path, &state, NULL, NULL) &&
      g_file_get_contents (dest, &existing, NULL, NULL))
    owned = g_strcmp0 (existing, state) == 0;

  gboolean ok = TRUE;

  if (owned && g_file_test (dest, G_FILE_TEST_EXISTS))
    {
      if (g_remove (dest) != 0)
        {
          g_set_error (error, G_IO_ERROR, g_io_error_from_errno (errno),
                       "Cannot remove '%s'", dest);
          ok = FALSE;
        }
    }

  if (state_path != NULL && g_file_test (state_path, G_FILE_TEST_EXISTS))
    g_remove (state_path);

  g_free (state);
  g_free (existing);
  g_free (dest);
  g_free (state_path);
  return ok;
}

static guint
owner_rank (CnDeployFile *file, GPtrArray *load_order)
{
  if (load_order == NULL)
    return G_MAXUINT;

  for (guint i = 0; i < load_order->len; i++)
    {
      if (g_strcmp0 (file->owner, g_ptr_array_index (load_order, i)) == 0)
        return i;
    }

  return load_order->len;
}

GPtrArray *
cn_filemap_order_archives (CnDeployment *deployment,
                           GPtrArray *load_order)
{
  GPtrArray *result = g_ptr_array_new_with_free_func (g_free);

  if (deployment == NULL)
    return result;

  typedef struct
  {
    gchar *name;
    guint rank;
  } ArchiveEntry;

  GPtrArray *found = g_ptr_array_new ();
  GHashTable *seen = g_hash_table_new_full (g_str_hash, g_str_equal, g_free,
                                            NULL);

  for (guint i = 0; i < deployment->files->len; i++)
    {
      CnDeployFile *file = g_ptr_array_index (deployment->files, i);

      if (file == NULL || !file->own || file->relative == NULL)
        continue;

      if (!g_str_has_prefix (file->relative, "archive/pc/mod/"))
        continue;

      const gchar *tail = file->relative + strlen ("archive/pc/mod/");

      if (*tail == '\0' || strchr (tail, '/') != NULL)
        continue;

      if (!g_str_has_suffix (tail, ".archive"))
        continue;

      if (g_hash_table_contains (seen, tail))
        continue;

      g_hash_table_add (seen, g_strdup (tail));
      ArchiveEntry *entry = g_new0 (ArchiveEntry, 1);
      entry->name = g_strdup (tail);
      entry->rank = owner_rank (file, load_order);
      g_ptr_array_add (found, entry);
    }

  g_hash_table_destroy (seen);

  /* Insertion sort by rank then filename; arrays are small (<200). */
  for (guint i = 1; i < found->len; i++)
    {
      ArchiveEntry *key = g_ptr_array_index (found, i);
      guint j = i;

      while (j > 0)
        {
          ArchiveEntry *prev = g_ptr_array_index (found, j - 1);
          if (prev->rank < key->rank ||
              (prev->rank == key->rank &&
               g_strcmp0 (prev->name, key->name) <= 0))
            break;

          g_ptr_array_index (found, j) = prev;
          j--;
        }

      g_ptr_array_index (found, j) = key;
    }

  for (guint i = 0; i < found->len; i++)
    {
      ArchiveEntry *entry = g_ptr_array_index (found, i);
      g_ptr_array_add (result, g_strdup (entry->name));
    }

  for (guint i = 0; i < found->len; i++)
    {
      ArchiveEntry *entry = g_ptr_array_index (found, i);
      g_free (entry->name);
      g_free (entry);
    }

  g_ptr_array_free (found, TRUE);
  return result;
}
