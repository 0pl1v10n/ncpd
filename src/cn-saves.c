#include "cn-saves.h"

#include "cn-archive.h"
#include "cn-profiles.h"
#include "cn-util.h"

#include <errno.h>
#include <glib/gstdio.h>
#include <json-glib/json-glib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static const gchar *const proton_users_rel =
  "drive_c/users/steamuser/Saved Games/CD Projekt Red/Cyberpunk 2077";
static const gchar *const proton_rel =
  "Saved Games/CD Projekt Red/Cyberpunk 2077";

static gchar *
join_if_exists (const gchar *base, const gchar *relative)
{
  gchar *path = g_build_filename (base, relative, NULL);

  if (g_file_test (path, G_FILE_TEST_IS_DIR))
    return path;

  g_free (path);
  return NULL;
}

static gchar *
scan_proton_users (const gchar *library_path)
{
  gchar *compatdata = g_build_filename (library_path, "steamapps", "compatdata",
                                        "1091500", "pfx", "drive_c", "users",
                                        NULL);
  GDir *dir = g_dir_open (compatdata, 0, NULL);

  if (dir == NULL)
    {
      g_free (compatdata);
      return NULL;
    }

  gchar *result = NULL;
  const gchar *name;

  while (result == NULL && (name = g_dir_read_name (dir)) != NULL)
    {
      if (name[0] == '.')
        continue;

      gchar *user = g_build_filename (compatdata, name, NULL);
      gchar *candidate = g_build_filename (user, proton_rel, NULL);
      g_free (user);

      if (g_file_test (candidate, G_FILE_TEST_IS_DIR))
        result = candidate;
      else
        g_free (candidate);
    }

  g_dir_close (dir);
  g_free (compatdata);
  return result;
}

static gchar *
saves_dir_in_library (const gchar *library_path)
{
  if (library_path == NULL)
    return NULL;

  gchar *path = join_if_exists (library_path, proton_users_rel);

  if (path != NULL)
    return path;

  /* steamapps lives below the library root for the common layout; the
   * compatdata tree is library/steamapps/compatdata/... */
  gchar *steamapps_rel = g_build_filename ("steamapps", proton_users_rel, NULL);
  path = join_if_exists (library_path, steamapps_rel);
  g_free (steamapps_rel);

  if (path != NULL)
    return path;

  return scan_proton_users (library_path);
}

static gchar *
library_from_game_path (const gchar *game_path)
{
  if (game_path == NULL)
    return NULL;

  /* .../<library>/steamapps/common/Cyberpunk 2077 */
  gchar *canonical = g_canonicalize_filename (game_path, NULL);
  const gchar *marker = strstr (canonical, "/steamapps/common/");

  if (marker == NULL)
    {
      g_free (canonical);
      return NULL;
    }

  gchar *library = g_strndup (canonical, (gsize) (marker - canonical));
  g_free (canonical);
  return library;
}

gchar *
cn_saves_dir (const gchar *game_path)
{
  const gchar *override = cn_env_override ("SAVES_DIR");

  if (override != NULL && *override != '\0')
    return g_strdup (override);

  gchar *library = library_from_game_path (game_path);
  gchar *result = saves_dir_in_library (library);
  g_free (library);

  if (result != NULL)
    return result;

  /* Fall back to the standard Steam locations relative to $HOME. */
  const gchar *home = g_get_home_dir ();
  const gchar *roots[] = {
    ".local/share/Steam", ".steam/steam", ".steam/root",
    ".var/app/com.valvesoftware.Steam/data/Steam", NULL,
  };

  for (guint i = 0; roots[i] != NULL; i++)
    {
      gchar *root = g_build_filename (home, roots[i], NULL);
      result = saves_dir_in_library (root);
      g_free (root);

      if (result != NULL)
        return result;
    }

  /* Native layout (no Proton prefix). */
  gchar *native = g_build_filename (g_get_user_config_dir (),
                                    "CD Projekt Red", "Cyberpunk 2077", NULL);

  if (g_file_test (native, G_FILE_TEST_IS_DIR))
    return native;

  g_free (native);

  /* Nothing exists yet: return the canonical Proton path for the detected
   * library (or the primary Steam root) so callers can show it. */
  library = library_from_game_path (game_path);

  if (library == NULL)
    library = g_build_filename (home, ".local/share/Steam", NULL);

  result = g_build_filename (library, "steamapps", "compatdata", "1091500",
                             "pfx", proton_users_rel, NULL);
  g_free (library);
  return result;
}

gchar *
cn_save_backups_dir (void)
{
  const gchar *override = cn_env_override ("SAVE_BACKUPS_DIR");

  if (override != NULL && *override != '\0')
    return g_strdup (override);

  return cn_data_subdir ("backups/saves");
}

void
cn_save_free (CnSave *save)
{
  if (save == NULL)
    return;

  g_free (save->id);
  g_free (save->name);
  g_free (save->path);
  g_free (save);
}

void
cn_saves_free (GPtrArray *saves)
{
  if (saves != NULL)
    g_ptr_array_free (saves, TRUE);
}

void
cn_save_backup_free (CnSaveBackup *backup)
{
  if (backup == NULL)
    return;

  g_free (backup->id);
  g_free (backup->name);
  g_free (backup->path);
  g_free (backup->source_path);
  g_free (backup);
}

void
cn_save_backups_free (GPtrArray *backups)
{
  if (backups != NULL)
    g_ptr_array_free (backups, TRUE);
}

static gint
save_compare (gconstpointer a, gconstpointer b)
{
  const CnSave *sa = *(CnSave * const *) a;
  const CnSave *sb = *(CnSave * const *) b;

  if (sa->modified_at != sb->modified_at)
    return sa->modified_at < sb->modified_at ? 1 : -1;

  return g_strcmp0 (sa->id, sb->id);
}

GPtrArray *
cn_save_list (const gchar *game_path)
{
  GPtrArray *result = g_ptr_array_new_with_free_func (
    (GDestroyNotify) cn_save_free);
  gchar *saves_dir = cn_saves_dir (game_path);
  GDir *dir = g_dir_open (saves_dir, 0, NULL);

  if (dir == NULL)
    {
      g_free (saves_dir);
      return result;
    }

  const gchar *name;

  while ((name = g_dir_read_name (dir)) != NULL)
    {
      if (name[0] == '.')
        continue;

      gchar *path = g_build_filename (saves_dir, name, NULL);
      GStatBuf st;

      if (g_stat (path, &st) != 0)
        {
          g_free (path);
          continue;
        }

      CnSave *save = g_new0 (CnSave, 1);
      save->id = g_strdup (name);
      save->name = g_strdup (name);
      save->path = path;
      save->modified_at = (gint64) st.st_mtime;
      save->is_dir = S_ISDIR (st.st_mode);
      save->size_bytes = save->is_dir ? cn_dir_size (path)
                                      : (guint64) st.st_size;
      g_ptr_array_add (result, save);
    }

  g_dir_close (dir);
  g_free (saves_dir);
  g_ptr_array_sort (result, save_compare);
  return result;
}

static gchar *
object_string (JsonObject *object, const gchar *member, const gchar *fallback)
{
  JsonNode *node = object != NULL ? json_object_get_member (object, member)
                                  : NULL;

  if (node != NULL && JSON_NODE_HOLDS_VALUE (node) &&
      json_node_get_value_type (node) == G_TYPE_STRING)
    return g_strdup (json_node_get_string (node));

  return g_strdup (fallback != NULL ? fallback : "");
}

static gint64
object_int (JsonObject *object, const gchar *member)
{
  JsonNode *node = object != NULL ? json_object_get_member (object, member)
                                  : NULL;

  if (node == NULL || !JSON_NODE_HOLDS_VALUE (node) ||
      json_node_get_value_type (node) != G_TYPE_INT64)
    return 0;

  return json_node_get_int (node);
}

typedef struct
{
  CnSaveBackup *backup;
  gchar *sha256;
} SaveBackupData;

static void
save_backup_data_free (SaveBackupData *data)
{
  if (data == NULL)
    return;

  cn_save_backup_free (data->backup);
  g_free (data->sha256);
  g_free (data);
}

static SaveBackupData *
save_backup_load_path (const gchar *path, GError **error)
{
  gchar *metadata_path = g_build_filename (path, "metadata.json", NULL);
  JsonParser *parser = json_parser_new ();

  if (!json_parser_load_from_file (parser, metadata_path, error))
    {
      g_object_unref (parser);
      g_free (metadata_path);
      return NULL;
    }

  g_free (metadata_path);
  JsonNode *root = json_parser_get_root (parser);

  if (root == NULL || !JSON_NODE_HOLDS_OBJECT (root))
    {
      g_object_unref (parser);
      g_set_error_literal (error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA,
                           "Save backup metadata is not an object");
      return NULL;
    }

  JsonObject *object = json_node_get_object (root);
  SaveBackupData *data = g_new0 (SaveBackupData, 1);
  CnSaveBackup *backup = g_new0 (CnSaveBackup, 1);
  const gchar *base = g_path_get_basename (path);
  backup->id = object_string (object, "id", base);
  backup->name = object_string (object, "name", backup->id);
  backup->path = g_strdup (path);
  backup->created_at = object_int (object, "created_at");
  backup->size_bytes = (guint64) object_int (object, "size_bytes");
  backup->source_path = object_string (object, "source_path", "");
  data->backup = backup;
  data->sha256 = object_string (object, "sha256", NULL);

  if (object_int (object, "created_at") == 0)
    {
      GStatBuf st;

      if (g_stat (path, &st) == 0)
        backup->created_at = (gint64) st.st_mtime;
    }

  g_object_unref (parser);
  return data;
}

static gchar *
resolve_backup_path (const gchar *backup)
{
  if (backup == NULL || *backup == '\0')
    return NULL;

  if (strchr (backup, '/') == NULL)
    {
      gchar *root = cn_save_backups_dir ();
      gchar *path = g_build_filename (root, backup, NULL);
      g_free (root);
      return path;
    }

  return g_strdup (backup);
}

gboolean
cn_save_backup (const gchar *game_path,
                const gchar *id,
                gchar **backup_path_out,
                GError **error)
{
  if (backup_path_out != NULL)
    *backup_path_out = NULL;

  if (id == NULL || *id == '\0' || strchr (id, '/') != NULL ||
      g_strcmp0 (id, ".") == 0 || g_strcmp0 (id, "..") == 0)
    {
      g_set_error_literal (error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT,
                           "A save id below the saves directory is required");
      return FALSE;
    }

  gchar *saves_dir = cn_saves_dir (game_path);
  gchar *source = g_build_filename (saves_dir, id, NULL);

  if (!g_file_test (source, G_FILE_TEST_EXISTS))
    {
      g_set_error (error, G_IO_ERROR, G_IO_ERROR_NOT_FOUND,
                   "Save '%s' does not exist below '%s'", id, saves_dir);
      g_free (source);
      g_free (saves_dir);
      return FALSE;
    }

  gchar *root = cn_save_backups_dir ();

  if (g_mkdir_with_parents (root, 0755) != 0)
    {
      g_set_error (error, G_IO_ERROR, g_io_error_from_errno (errno),
                   "Cannot create '%s'", root);
      g_free (source);
      g_free (saves_dir);
      g_free (root);
      return FALSE;
    }

  gint64 now = (gint64) g_get_real_time () / 1000000;
  gchar *slug = cn_profile_slugify (id);
  gchar *backup_id = g_strdup_printf ("%" G_GINT64_FORMAT "-%s-%04x", now, slug,
                                      g_random_int_range (0, 65536));
  g_free (slug);

  gchar *final_path = g_build_filename (root, backup_id, NULL);
  gchar *staging_path = g_build_filename (root, ".staging-XXXXXX", NULL);

  if (g_mkdtemp (staging_path) == NULL)
    {
      g_set_error (error, G_IO_ERROR, g_io_error_from_errno (errno),
                   "Cannot create a staging save backup directory");
      g_free (source);
      g_free (saves_dir);
      g_free (root);
      g_free (backup_id);
      g_free (final_path);
      g_free (staging_path);
      return FALSE;
    }

  gchar *payload = g_build_filename (staging_path, "payload", NULL);
  gboolean ok = g_file_test (source, G_FILE_TEST_IS_DIR)
                  ? cn_copy_tree (source, payload, error)
                  : cn_copy_tree (source, payload, error);

  gchar *sha256 = ok ? (g_file_test (payload, G_FILE_TEST_IS_DIR)
                          ? cn_sha256_dir (payload)
                          : cn_sha256_file (payload))
                     : NULL;

  if (ok)
    {
      JsonBuilder *builder = json_builder_new ();
      json_builder_begin_object (builder);
      json_builder_set_member_name (builder, "id");
      json_builder_add_string_value (builder, backup_id);
      json_builder_set_member_name (builder, "name");
      json_builder_add_string_value (builder, id);
      json_builder_set_member_name (builder, "created_at");
      json_builder_add_int_value (builder, now);
      json_builder_set_member_name (builder, "source_path");
      json_builder_add_string_value (builder, source);
      json_builder_set_member_name (builder, "size_bytes");
      json_builder_add_int_value (builder, (gint64) cn_dir_size (payload));
      json_builder_set_member_name (builder, "sha256");
      json_builder_add_string_value (builder, sha256 != NULL ? sha256 : "");
      json_builder_end_object (builder);

      JsonNode *node = json_builder_get_root (builder);
      JsonGenerator *generator = json_generator_new ();
      json_generator_set_root (generator, node);
      json_generator_set_pretty (generator, TRUE);

      gsize length = 0;
      gchar *contents = json_generator_to_data (generator, &length);
      gchar *metadata_path = g_build_filename (staging_path, "metadata.json",
                                               NULL);
      ok = contents != NULL &&
           cn_write_file_atomic (metadata_path, contents, length, error);
      g_free (metadata_path);
      g_free (contents);
      g_object_unref (generator);
      json_node_free (node);
      g_object_unref (builder);
    }

  if (ok && g_rename (staging_path, final_path) != 0)
    {
      g_set_error (error, G_IO_ERROR, g_io_error_from_errno (errno),
                   "Cannot finalise save backup '%s'", final_path);
      ok = FALSE;
    }

  if (!ok)
    cn_remove_tree (staging_path);

  if (ok && backup_path_out != NULL)
    *backup_path_out = g_strdup (final_path);

  g_free (sha256);
  g_free (payload);
  g_free (source);
  g_free (saves_dir);
  g_free (root);
  g_free (backup_id);
  g_free (final_path);
  g_free (staging_path);
  return ok;
}

static gint
save_backup_compare (gconstpointer a, gconstpointer b)
{
  const CnSaveBackup *ba = *(CnSaveBackup * const *) a;
  const CnSaveBackup *bb = *(CnSaveBackup * const *) b;

  if (ba->created_at != bb->created_at)
    return ba->created_at < bb->created_at ? 1 : -1;

  return g_strcmp0 (bb->id, ba->id);
}

GPtrArray *
cn_save_backup_list (void)
{
  GPtrArray *result = g_ptr_array_new_with_free_func (
    (GDestroyNotify) cn_save_backup_free);
  gchar *root = cn_save_backups_dir ();
  GDir *dir = g_dir_open (root, 0, NULL);

  if (dir == NULL)
    {
      g_free (root);
      return result;
    }

  const gchar *name;

  while ((name = g_dir_read_name (dir)) != NULL)
    {
      if (name[0] == '.')
        continue;

      gchar *path = g_build_filename (root, name, NULL);

      if (g_file_test (path, G_FILE_TEST_IS_DIR))
        {
          GError *error = NULL;
          SaveBackupData *data = save_backup_load_path (path, &error);

          if (data != NULL)
            {
              g_ptr_array_add (result, data->backup);
              data->backup = NULL;
              save_backup_data_free (data);
            }
          else
            g_clear_error (&error);
        }

      g_free (path);
    }

  g_dir_close (dir);
  g_free (root);
  g_ptr_array_sort (result, save_backup_compare);
  return result;
}

gboolean
cn_save_backup_delete (const gchar *backup, GError **error)
{
  gchar *path = resolve_backup_path (backup);

  if (path == NULL || !g_file_test (path, G_FILE_TEST_IS_DIR))
    {
      g_set_error_literal (error, G_IO_ERROR, G_IO_ERROR_NOT_FOUND,
                           "Save backup does not exist");
      g_free (path);
      return FALSE;
    }

  const gchar *base = strrchr (path, '/');
  base = base != NULL ? base + 1 : path;

  if (base == NULL || *base == '\0' || base[0] == '.')
    {
      g_set_error_literal (error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT,
                           "Refusing to delete an unsafe save backup path");
      g_free (path);
      return FALSE;
    }

  gboolean ok = cn_remove_tree (path);
  g_free (path);
  return ok;
}

gboolean
cn_save_prune_backups (guint keep_newest,
                        guint max_age_days,
                        guint *removed_out,
                        GError **error)
{
  if (removed_out != NULL)
    *removed_out = 0;

  if (keep_newest == 0 && max_age_days == 0)
    {
      g_set_error_literal (error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT,
                           "Keep count or maximum age is required");
      return FALSE;
    }

  GPtrArray *backups = cn_save_backup_list ();
  gint64 cutoff = max_age_days > 0
                    ? (gint64) g_get_real_time () / 1000000 -
                      (gint64) max_age_days * 86400
                    : 0;
  guint removed = 0;

  for (guint i = 0; i < backups->len; i++)
    {
      CnSaveBackup *backup = g_ptr_array_index (backups, i);
      gboolean too_many = keep_newest > 0 && i >= keep_newest;
      gboolean too_old = cutoff > 0 && backup->created_at < cutoff;

      /* Age-based pruning only applies when no keep-count was requested, or
       * when the backup is both beyond the kept count and too old. */
      gboolean drop = too_many && (keep_newest == 0 || max_age_days == 0 ||
                                   too_old);

      if (max_age_days > 0 && keep_newest == 0)
        drop = too_old;

      if (drop)
        {
          GError *delete_error = NULL;

          if (cn_save_backup_delete (backup->path, &delete_error))
            removed++;
          else
            {
              if (error != NULL && *error == NULL)
                g_propagate_error (error, delete_error);
              else
                g_clear_error (&delete_error);
            }
        }
    }

  if (removed_out != NULL)
    *removed_out = removed;

  cn_save_backups_free (backups);
  return TRUE;
}

gboolean
cn_save_restore (const gchar *game_path,
                 const gchar *backup,
                 GError **error)
{
  gchar *path = resolve_backup_path (backup);

  if (path == NULL)
    {
      g_set_error_literal (error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT,
                           "A save backup is required");
      return FALSE;
    }

  SaveBackupData *data = save_backup_load_path (path, error);
  g_free (path);

  if (data == NULL)
    return FALSE;

  const gchar *name = data->backup->name;
  gchar *payload = g_build_filename (data->backup->path, "payload", NULL);

  if (!g_file_test (payload, G_FILE_TEST_EXISTS))
    {
      g_set_error (error, G_IO_ERROR, G_IO_ERROR_NOT_FOUND,
                   "Save backup payload is missing");
      g_free (payload);
      save_backup_data_free (data);
      return FALSE;
    }

  gchar *actual = g_file_test (payload, G_FILE_TEST_IS_DIR)
                    ? cn_sha256_dir (payload)
                    : cn_sha256_file (payload);

  if (data->sha256 != NULL && *data->sha256 != '\0' &&
      g_strcmp0 (actual, data->sha256) != 0)
    {
      g_set_error_literal (error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA,
                           "Save backup failed its SHA-256 check; refusing to restore");
      g_free (actual);
      g_free (payload);
      save_backup_data_free (data);
      return FALSE;
    }

  g_free (actual);

  gchar *saves_dir = cn_saves_dir (game_path);

  if (g_mkdir_with_parents (saves_dir, 0755) != 0)
    {
      g_set_error (error, G_IO_ERROR, g_io_error_from_errno (errno),
                   "Cannot create '%s'", saves_dir);
      g_free (payload);
      g_free (saves_dir);
      save_backup_data_free (data);
      return FALSE;
    }

  gchar *dest = g_build_filename (saves_dir, name, NULL);
  gchar *staging = g_build_filename (saves_dir, ".ncpd-save-XXXXXX", NULL);

  if (g_mkdtemp (staging) == NULL)
    {
      g_set_error (error, G_IO_ERROR, g_io_error_from_errno (errno),
                   "Cannot create a staging save directory");
      g_free (payload);
      g_free (saves_dir);
      g_free (dest);
      g_free (staging);
      save_backup_data_free (data);
      return FALSE;
    }

  /* g_mkdtemp created the directory; copy payload beside it, then swap. */
  gchar *staged_payload = g_build_filename (staging, "payload", NULL);
  gboolean ok = cn_copy_tree (payload, staged_payload, error);
  gchar *previous = g_strdup_printf ("%s.previous", staging);

  if (ok && g_file_test (dest, G_FILE_TEST_EXISTS))
    {
      if (g_rename (dest, previous) != 0)
        {
          g_set_error (error, G_IO_ERROR, g_io_error_from_errno (errno),
                       "Cannot set aside the current save '%s'", dest);
          ok = FALSE;
        }
    }

  if (ok && g_rename (staged_payload, dest) != 0)
    {
      g_set_error (error, G_IO_ERROR, g_io_error_from_errno (errno),
                   "Cannot install restored save '%s'", dest);
      ok = FALSE;
    }

  if (!ok && g_file_test (previous, G_FILE_TEST_EXISTS) &&
      !g_file_test (dest, G_FILE_TEST_EXISTS))
    g_rename (previous, dest);

  if (ok)
    cn_remove_tree (previous);

  cn_remove_tree (staging);

  g_free (previous);
  g_free (staged_payload);
  g_free (payload);
  g_free (saves_dir);
  g_free (dest);
  g_free (staging);
  save_backup_data_free (data);
  return ok;
}
