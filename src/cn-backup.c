#define _DEFAULT_SOURCE

#include "cn-backup.h"

#include "cn-archive.h"
#include "cn-deploy.h"
#include "cn-filemap.h"
#include "cn-profiles.h"
#include "cn-selection.h"
#include "cn-util.h"
#include "cn-vfs.h"

#include <errno.h>
#include <glib/gstdio.h>
#include <json-glib/json-glib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

typedef struct
{
  gchar *relative;
  gchar *sha256;
  gchar *owner;
  gchar *link_target;
  gint64 size;
  gboolean own;
} BackupEntry;

typedef struct
{
  CnBackup *backup;
  gchar *deploy_mode;
  GPtrArray *entries; /* BackupEntry * */
  gboolean has_modlist;
  gboolean has_profiles_file;
  gboolean has_selection_file;
} BackupManifest;

static void
backup_entry_free (BackupEntry *entry)
{
  if (entry == NULL)
    return;

  g_free (entry->relative);
  g_free (entry->sha256);
  g_free (entry->owner);
  g_free (entry->link_target);
  g_free (entry);
}

static void
manifest_free (BackupManifest *manifest)
{
  if (manifest == NULL)
    return;

  cn_backup_free (manifest->backup);
  g_free (manifest->deploy_mode);
  g_ptr_array_unref (manifest->entries);
  g_free (manifest);
}

void
cn_backup_free (CnBackup *backup)
{
  if (backup == NULL)
    return;

  g_free (backup->id);
  g_free (backup->name);
  g_free (backup->path);
  g_free (backup->profile_id);
  g_free (backup->deploy_mode);
  g_free (backup);
}

void
cn_backups_free (GPtrArray *backups)
{
  if (backups != NULL)
    g_ptr_array_free (backups, TRUE);
}

gchar *
cn_backup_dir (void)
{
  const gchar *override = cn_env_override ("BACKUPS_DIR");

  if (override != NULL && *override != '\0')
    return g_strdup (override);

  return cn_data_subdir ("backups");
}

gchar *
cn_backup_path_for_id (const gchar *id)
{
  gchar *root = cn_backup_dir ();

  if (id == NULL || *id == '\0' || strchr (id, '/') != NULL ||
      strstr (id, "..") != NULL)
    {
      g_free (root);
      return NULL;
    }

  gchar *path = g_build_filename (root, id, NULL);
  g_free (root);
  return path;
}

static gboolean
copy_file_contents (const gchar *source, const gchar *dest, GError **error)
{
  gchar *parent = g_path_get_dirname (dest);

  if (g_mkdir_with_parents (parent, 0755) != 0)
    {
      g_set_error (error, G_IO_ERROR, g_io_error_from_errno (errno),
                   "Cannot create '%s'", parent);
      g_free (parent);
      return FALSE;
    }

  g_free (parent);

  gchar *contents = NULL;
  gsize length = 0;

  if (!g_file_get_contents (source, &contents, &length, error))
    return FALSE;

  gboolean ok = g_file_set_contents (dest, contents, (gssize) length, error);
  g_free (contents);
  return ok;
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

  if (node == NULL || !JSON_NODE_HOLDS_VALUE (node))
    return 0;

  if (json_node_get_value_type (node) == G_TYPE_INT64)
    return json_node_get_int (node);

  if (json_node_get_value_type (node) == G_TYPE_DOUBLE)
    return (gint64) json_node_get_double (node);

  return 0;
}

static gboolean
object_bool (JsonObject *object, const gchar *member)
{
  JsonNode *node = object != NULL ? json_object_get_member (object, member)
                                  : NULL;

  return node != NULL && JSON_NODE_HOLDS_VALUE (node) &&
         json_node_get_value_type (node) == G_TYPE_BOOLEAN &&
         json_node_get_boolean (node);
}

static BackupManifest *
manifest_from_root (JsonObject *root, const gchar *path)
{
  BackupManifest *manifest = g_new0 (BackupManifest, 1);
  manifest->entries = g_ptr_array_new_with_free_func (
    (GDestroyNotify) backup_entry_free);

  CnBackup *backup = g_new0 (CnBackup, 1);
  backup->id = object_string (root, "id", NULL);
  backup->name = object_string (root, "name", backup->id);
  backup->path = g_strdup (path);
  backup->profile_id = object_string (root, "profile_id", "");
  backup->deploy_mode = object_string (root, "deploy_mode", "");
  backup->created_at = object_int (root, "created_at");
  backup->file_count = (guint) object_int (root, "file_count");
  backup->size_bytes = (guint64) object_int (root, "size_bytes");
  backup->has_journal = object_bool (root, "has_journal");
  backup->has_profiles = object_bool (root, "has_profiles");
  manifest->backup = backup;
  manifest->deploy_mode = g_strdup (backup->deploy_mode);
  manifest->has_modlist = object_bool (root, "has_modlist");
  manifest->has_profiles_file = object_bool (root, "has_profiles_file");
  manifest->has_selection_file = object_bool (root, "has_selection_file");

  JsonNode *files = json_object_get_member (root, "files");

  if (files != NULL && JSON_NODE_HOLDS_ARRAY (files))
    {
      JsonArray *array = json_node_get_array (files);

      for (guint i = 0; i < json_array_get_length (array); i++)
        {
          JsonObject *entry_obj = json_array_get_object_element (array, i);

          if (entry_obj == NULL)
            continue;

          BackupEntry *entry = g_new0 (BackupEntry, 1);
          entry->relative = object_string (entry_obj, "relative", "");
          entry->sha256 = object_string (entry_obj, "sha256", "");
          entry->owner = object_string (entry_obj, "owner", "");
          entry->link_target = object_string (entry_obj, "link_target", NULL);
          entry->size = object_int (entry_obj, "size");
          entry->own = object_bool (entry_obj, "own");
          g_ptr_array_add (manifest->entries, entry);
        }
    }

  return manifest;
}

static BackupManifest *
manifest_load_path (const gchar *path, GError **error)
{
  gchar *manifest_path = g_build_filename (path, "manifest.json", NULL);
  JsonParser *parser = json_parser_new ();
  GError *parse_error = NULL;

  if (!json_parser_load_from_file (parser, manifest_path, &parse_error))
    {
      g_propagate_error (error, parse_error);
      g_object_unref (parser);
      g_free (manifest_path);
      return NULL;
    }

  g_free (manifest_path);
  JsonNode *root = json_parser_get_root (parser);

  if (root == NULL || !JSON_NODE_HOLDS_OBJECT (root))
    {
      g_object_unref (parser);
      g_set_error_literal (error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA,
                           "Backup manifest is not a JSON object");
      return NULL;
    }

  BackupManifest *manifest = manifest_from_root (json_node_get_object (root),
                                                 path);
  g_object_unref (parser);
  return manifest;
}

static gboolean
manifest_write (BackupManifest *manifest, const gchar *path, GError **error)
{
  CnBackup *backup = manifest->backup;
  JsonBuilder *builder = json_builder_new ();

  json_builder_begin_object (builder);
  json_builder_set_member_name (builder, "schema_version");
  json_builder_add_int_value (builder, 1);
  json_builder_set_member_name (builder, "id");
  json_builder_add_string_value (builder, backup->id);
  json_builder_set_member_name (builder, "name");
  json_builder_add_string_value (builder, backup->name);
  json_builder_set_member_name (builder, "profile_id");
  json_builder_add_string_value (builder, backup->profile_id);
  json_builder_set_member_name (builder, "deploy_mode");
  json_builder_add_string_value (builder, backup->deploy_mode);
  json_builder_set_member_name (builder, "created_at");
  json_builder_add_int_value (builder, backup->created_at);
  json_builder_set_member_name (builder, "file_count");
  json_builder_add_int_value (builder, (gint64) backup->file_count);
  json_builder_set_member_name (builder, "size_bytes");
  json_builder_add_int_value (builder, (gint64) backup->size_bytes);
  json_builder_set_member_name (builder, "has_journal");
  json_builder_add_boolean_value (builder, backup->has_journal);
  json_builder_set_member_name (builder, "has_profiles");
  json_builder_add_boolean_value (builder, backup->has_profiles);
  json_builder_set_member_name (builder, "has_modlist");
  json_builder_add_boolean_value (builder, manifest->has_modlist);
  json_builder_set_member_name (builder, "has_profiles_file");
  json_builder_add_boolean_value (builder, manifest->has_profiles_file);
  json_builder_set_member_name (builder, "has_selection_file");
  json_builder_add_boolean_value (builder, manifest->has_selection_file);

  json_builder_set_member_name (builder, "files");
  json_builder_begin_array (builder);

  for (guint i = 0; i < manifest->entries->len; i++)
    {
      BackupEntry *entry = g_ptr_array_index (manifest->entries, i);
      json_builder_begin_object (builder);
      json_builder_set_member_name (builder, "relative");
      json_builder_add_string_value (builder, entry->relative);
      json_builder_set_member_name (builder, "sha256");
      json_builder_add_string_value (builder, entry->sha256);
      json_builder_set_member_name (builder, "owner");
      json_builder_add_string_value (builder,
                                     entry->owner != NULL ? entry->owner : "");
      json_builder_set_member_name (builder, "size");
      json_builder_add_int_value (builder, entry->size);
      json_builder_set_member_name (builder, "own");
      json_builder_add_boolean_value (builder, entry->own);

      if (entry->link_target != NULL && *entry->link_target != '\0')
        {
          json_builder_set_member_name (builder, "link_target");
          json_builder_add_string_value (builder, entry->link_target);
        }

      json_builder_end_object (builder);
    }

  json_builder_end_array (builder);
  json_builder_end_object (builder);

  JsonNode *root = json_builder_get_root (builder);
  JsonGenerator *generator = json_generator_new ();
  json_generator_set_root (generator, root);
  json_generator_set_pretty (generator, TRUE);

  gsize length = 0;
  gchar *contents = json_generator_to_data (generator, &length);
  gboolean ok = contents != NULL;

  if (ok)
    {
      gchar *manifest_path = g_build_filename (path, "manifest.json", NULL);
      ok = cn_write_file_atomic (manifest_path, contents, length, error);
      g_free (manifest_path);
    }

  g_free (contents);
  g_object_unref (generator);
  json_node_free (root);
  g_object_unref (builder);
  return ok;
}

static BackupManifest *
manifest_new (void)
{
  BackupManifest *manifest = g_new0 (BackupManifest, 1);
  manifest->entries = g_ptr_array_new_with_free_func (
    (GDestroyNotify) backup_entry_free);
  manifest->backup = g_new0 (CnBackup, 1);
  manifest->backup->name = g_strdup ("");
  manifest->backup->profile_id = g_strdup ("");
  manifest->backup->deploy_mode = g_strdup ("");
  manifest->deploy_mode = g_strdup ("");
  return manifest;
}

static CnBackup *
backup_copy (CnBackup *source)
{
  CnBackup *copy = g_new0 (CnBackup, 1);
  copy->id = g_strdup (source->id);
  copy->name = g_strdup (source->name);
  copy->path = g_strdup (source->path);
  copy->profile_id = g_strdup (source->profile_id);
  copy->deploy_mode = g_strdup (source->deploy_mode);
  copy->created_at = source->created_at;
  copy->file_count = source->file_count;
  copy->size_bytes = source->size_bytes;
  copy->has_journal = source->has_journal;
  copy->has_profiles = source->has_profiles;
  return copy;
}

gboolean
cn_backup_create (const gchar *game_path,
                  const gchar *name,
                  CnBackup **backup_out,
                  GError **error)
{
  if (backup_out != NULL)
    *backup_out = NULL;

  if (game_path == NULL || !g_file_test (game_path, G_FILE_TEST_IS_DIR))
    {
      g_set_error_literal (error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT,
                           "A game directory is required to create a backup");
      return FALSE;
    }

  gchar *root = cn_backup_dir ();

  if (g_mkdir_with_parents (root, 0755) != 0)
    {
      g_set_error (error, G_IO_ERROR, g_io_error_from_errno (errno),
                   "Cannot create '%s'", root);
      g_free (root);
      return FALSE;
    }

  gint64 now = (gint64) g_get_real_time () / 1000000;
  gchar *slug = cn_profile_slugify (name != NULL && *name != '\0' ? name
                                                                  : "backup");
  gchar *id = g_strdup_printf ("%" G_GINT64_FORMAT "-%s-%04x", now, slug,
                               g_random_int_range (0, 65536));
  g_free (slug);

  gchar *final_path = g_build_filename (root, id, NULL);
  gchar *staging_path = g_build_filename (root, ".staging-XXXXXX", NULL);

  if (g_mkdtemp (staging_path) == NULL)
    {
      g_set_error (error, G_IO_ERROR, g_io_error_from_errno (errno),
                   "Cannot create a staging backup directory");
      g_free (staging_path);
      g_free (final_path);
      g_free (id);
      g_free (root);
      return FALSE;
    }

  BackupManifest *manifest = manifest_new ();
  manifest->backup->id = g_strdup (id);
  g_free (manifest->backup->name);
  manifest->backup->name = g_strdup (
    name != NULL && *name != '\0' ? name : "Backup");
  manifest->backup->path = g_strdup (final_path);
  manifest->backup->created_at = now;

  CnProfiles *profiles = cn_profiles_load_default (NULL);

  if (profiles != NULL)
    {
      CnProfile *active = cn_profiles_active (profiles);

      if (active != NULL)
        {
          g_free (manifest->backup->profile_id);
          manifest->backup->profile_id = g_strdup (active->id);
        }

      cn_profiles_free (profiles);
    }

  gboolean ok = TRUE;
  GError *load_error = NULL;
  CnDeployment *deployment = cn_deployment_load_journal (game_path,
                                                         &load_error);

  if (deployment == NULL)
    {
      /* A profiles-only snapshot is still useful before switching profiles
       * on a machine with no active deployment. Other errors are fatal. */
      if (load_error != NULL &&
          g_error_matches (load_error, G_IO_ERROR, G_IO_ERROR_NOT_FOUND))
        {
          g_clear_error (&load_error);
        }
      else if (load_error != NULL)
        {
          g_propagate_error (error, load_error);
          ok = FALSE;
        }
    }

  if (ok && deployment != NULL)
    {
      manifest->backup->has_journal = TRUE;

      g_free (manifest->backup->deploy_mode);
      manifest->backup->deploy_mode =
        g_strdup (cn_deploy_mode_to_string (deployment->mode));
      g_free (manifest->deploy_mode);
      manifest->deploy_mode = g_strdup (manifest->backup->deploy_mode);

      gchar *journal_path = cn_deploy_journal_path (game_path);
      gchar *payload_journal = g_build_filename (staging_path, "journal.json",
                                                 NULL);
      ok = copy_file_contents (journal_path, payload_journal, error);
      g_free (payload_journal);
      g_free (journal_path);

      gchar *staging_root = cn_deploy_staging_root (game_path);
      gchar *state_source = g_build_filename (staging_root,
                                              "archive_modlist.state", NULL);
      gchar *state_dest = g_build_filename (staging_path,
                                            "archive_modlist.state", NULL);

      if (ok && g_file_test (state_source, G_FILE_TEST_IS_REGULAR))
        ok = copy_file_contents (state_source, state_dest, error);

      g_free (state_source);
      g_free (state_dest);
      g_free (staging_root);

      gchar *modlist = cn_filemap_archive_modlist_path (game_path);

      if (ok && modlist != NULL && g_file_test (modlist, G_FILE_TEST_IS_REGULAR))
        {
          gchar *modlist_dest = g_build_filename (staging_path, "modlist.txt",
                                                  NULL);
          manifest->has_modlist = TRUE;
          ok = copy_file_contents (modlist, modlist_dest, error);
          g_free (modlist_dest);
        }

      g_free (modlist);

      for (guint i = 0; ok && i < deployment->files->len; i++)
        {
          CnDeployFile *file = g_ptr_array_index (deployment->files, i);
          BackupEntry *entry = g_new0 (BackupEntry, 1);
          entry->relative = g_strdup (file->relative);
          entry->sha256 = g_strdup (file->sha256);
          entry->owner = g_strdup (file->owner);
          entry->size = file->size;
          entry->own = file->own;
          g_ptr_array_add (manifest->entries, entry);

          if (!file->own)
            continue;

          gchar *target = g_build_filename (game_path, file->relative, NULL);
          GStatBuf st;

          if (g_lstat (target, &st) == 0 && S_ISLNK (st.st_mode))
            entry->link_target = g_file_read_link (target, NULL);

          gchar *payload = g_build_filename (staging_path, "game",
                                             file->relative, NULL);
          ok = copy_file_contents (target, payload, error);
          g_free (payload);
          g_free (target);
        }
    }

  cn_deployment_free (deployment);

  if (ok)
    {
      gchar *profiles_path = cn_profiles_default_path ();
      gchar *profiles_dest = g_build_filename (staging_path, "profiles",
                                               "profiles.json", NULL);

      if (g_file_test (profiles_path, G_FILE_TEST_IS_REGULAR))
        {
          manifest->has_profiles_file = TRUE;
          ok = copy_file_contents (profiles_path, profiles_dest, error);
        }

      g_free (profiles_path);
      g_free (profiles_dest);

      gchar *selection_path = cn_selection_default_path ();

      if (ok && g_file_test (selection_path, G_FILE_TEST_IS_REGULAR))
        {
          gchar *selection_dest = g_build_filename (staging_path, "profiles",
                                                    "selection.json", NULL);
          manifest->has_selection_file = TRUE;
          ok = copy_file_contents (selection_path, selection_dest, error);
          g_free (selection_dest);
        }

      g_free (selection_path);
    }

  if (ok)
    {
      manifest->backup->has_profiles = manifest->has_profiles_file ||
                                       manifest->has_selection_file;

      guint owned = 0;

      for (guint i = 0; i < manifest->entries->len; i++)
        {
          BackupEntry *entry = g_ptr_array_index (manifest->entries, i);

          if (entry->own)
            owned++;
        }

      manifest->backup->file_count = owned;
      gchar *game_payload = g_build_filename (staging_path, "game", NULL);
      manifest->backup->size_bytes = cn_dir_size (game_payload);
      g_free (game_payload);

      ok = manifest_write (manifest, staging_path, error);
    }

  if (ok && g_rename (staging_path, final_path) != 0)
    {
      g_set_error (error, G_IO_ERROR, g_io_error_from_errno (errno),
                   "Cannot finalise backup '%s'", final_path);
      ok = FALSE;
    }

  if (ok && backup_out != NULL)
    *backup_out = backup_copy (manifest->backup);

  if (!ok)
    cn_remove_tree (staging_path);

  manifest_free (manifest);
  g_free (staging_path);
  g_free (final_path);
  g_free (id);
  g_free (root);
  return ok;
}

static gint
backup_compare (gconstpointer a, gconstpointer b)
{
  const CnBackup *ba = *(CnBackup * const *) a;
  const CnBackup *bb = *(CnBackup * const *) b;

  if (ba->created_at != bb->created_at)
    return ba->created_at < bb->created_at ? 1 : -1;

  return g_strcmp0 (bb->id, ba->id);
}

GPtrArray *
cn_backup_list (void)
{
  GPtrArray *result = g_ptr_array_new_with_free_func (
    (GDestroyNotify) cn_backup_free);
  gchar *root = cn_backup_dir ();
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

      if (!g_file_test (path, G_FILE_TEST_IS_DIR))
        {
          g_free (path);
          continue;
        }

      GError *error = NULL;
      BackupManifest *manifest = manifest_load_path (path, &error);

      if (manifest != NULL)
        {
          g_ptr_array_add (result, backup_copy (manifest->backup));
          manifest_free (manifest);
        }
      else
        g_clear_error (&error);

      g_free (path);
    }

  g_dir_close (dir);
  g_free (root);
  g_ptr_array_sort (result, backup_compare);
  return result;
}

CnBackup *
cn_backup_load (const gchar *id, GError **error)
{
  gchar *path = cn_backup_path_for_id (id);

  if (path == NULL)
    {
      g_set_error_literal (error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT,
                           "A valid backup id is required");
      return NULL;
    }

  BackupManifest *manifest = manifest_load_path (path, error);
  g_free (path);

  if (manifest == NULL)
    return NULL;

  CnBackup *copy = backup_copy (manifest->backup);
  manifest_free (manifest);
  return copy;
}

static gboolean
same_contents (const gchar *path, const gchar *sha256, gint64 size)
{
  if (sha256 == NULL || *sha256 == '\0')
    return g_file_test (path, G_FILE_TEST_IS_REGULAR);

  GStatBuf st;

  if (g_stat (path, &st) != 0 || st.st_size != size)
    return FALSE;

  gchar *actual = cn_sha256_file (path);
  gboolean equal = actual != NULL && g_strcmp0 (actual, sha256) == 0;
  g_free (actual);
  return equal;
}

static gboolean
materialise_restored (const gchar *payload,
                      const gchar *target,
                      const gchar *staged,
                      CnDeployMode mode,
                      GError **error)
{
  if (!copy_file_contents (payload, staged, error))
    return FALSE;

  if (mode == CN_DEPLOY_VFS)
    {
      /* The caller mounts the overlay first; writing the payload through
       * the mount lands it in the upper layer. */
      return copy_file_contents (payload, target, error);
    }

  if (mode == CN_DEPLOY_SYMLINK)
    {
      gchar *absolute = g_canonicalize_filename (staged, NULL);
      int rc = symlink (absolute, target);
      int saved = errno;
      g_free (absolute);

      if (rc != 0)
        {
          g_set_error (error, G_IO_ERROR, g_io_error_from_errno (saved),
                       "Cannot symlink '%s'", target);
          return FALSE;
        }

      return TRUE;
    }

  if (mode == CN_DEPLOY_HARDLINK && link (staged, target) == 0)
    return TRUE;

  return copy_file_contents (payload, target, error);
}

static gboolean
rewrite_journal_game_path (const gchar *journal_text,
                           const gchar *game_path,
                           gchar **out,
                           GError **error)
{
  JsonParser *parser = json_parser_new ();

  if (!json_parser_load_from_data (parser, journal_text, -1, error))
    {
      g_object_unref (parser);
      return FALSE;
    }

  JsonNode *root = json_parser_get_root (parser);

  if (root == NULL || !JSON_NODE_HOLDS_OBJECT (root))
    {
      g_object_unref (parser);
      g_set_error_literal (error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA,
                           "Backup journal is not an object");
      return FALSE;
    }

  json_object_set_string_member (json_node_get_object (root), "game_path",
                                 game_path);
  JsonGenerator *generator = json_generator_new ();
  json_generator_set_root (generator, root);
  json_generator_set_pretty (generator, TRUE);
  *out = json_generator_to_data (generator, NULL);

  g_object_unref (generator);
  g_object_unref (parser);
  return *out != NULL;
}

gboolean
cn_backup_restore (const gchar *id,
                   const gchar *game_path,
                   gboolean restore_deployment,
                   gboolean restore_profiles,
                   GError **error)
{
  gchar *path = cn_backup_path_for_id (id);

  if (path == NULL)
    {
      g_set_error_literal (error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT,
                           "A valid backup id is required");
      return FALSE;
    }

  BackupManifest *manifest = manifest_load_path (path, error);
  g_free (path);

  if (manifest == NULL)
    return FALSE;

  gboolean ok = TRUE;

  if (restore_deployment)
    {
      if (game_path == NULL || !g_file_test (game_path, G_FILE_TEST_IS_DIR))
        {
          g_set_error_literal (error, G_IO_ERROR,
                               G_IO_ERROR_INVALID_ARGUMENT,
                               "A game directory is required to restore");
          manifest_free (manifest);
          return FALSE;
        }

      /* Pre-flight: refuse to overwrite anything the current journal does
       * not own, unless it already has the backed-up contents. */
      GError *load_error = NULL;
      CnDeployment *current = cn_deployment_load_journal (game_path,
                                                          &load_error);
      GHashTable *current_owned = g_hash_table_new_full (g_str_hash,
                                                         g_str_equal, g_free,
                                                         NULL);

      if (current != NULL)
        {
          for (guint i = 0; i < current->files->len; i++)
            {
              CnDeployFile *file = g_ptr_array_index (current->files, i);

              if (file->own)
                g_hash_table_add (current_owned, g_strdup (file->relative));
            }
        }
      else if (load_error != NULL &&
               !g_error_matches (load_error, G_IO_ERROR,
                                 G_IO_ERROR_NOT_FOUND))
        {
          g_propagate_error (error, load_error);
          g_hash_table_destroy (current_owned);
          manifest_free (manifest);
          return FALSE;
        }

      g_clear_error (&load_error);

      for (guint i = 0; ok && i < manifest->entries->len; i++)
        {
          BackupEntry *entry = g_ptr_array_index (manifest->entries, i);
          gchar *mapped = cn_filemap_map_relative (entry->relative);

          if (mapped == NULL ||
              g_strcmp0 (mapped, entry->relative) != 0)
            {
              g_set_error (error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA,
                           "Backup entry '%s' is not a safe game path",
                           entry->relative);
              ok = FALSE;
            }

          g_free (mapped);

          if (!ok || !entry->own)
            continue;

          gchar *target = g_build_filename (game_path, entry->relative, NULL);

          if (g_file_test (target, G_FILE_TEST_EXISTS) &&
              !g_hash_table_contains (current_owned, entry->relative) &&
              !same_contents (target, entry->sha256, entry->size))
            {
              g_set_error (error, G_IO_ERROR, G_IO_ERROR_EXISTS,
                           "Refusing to overwrite unmanaged file '%s'",
                           target);
              ok = FALSE;
            }

          g_free (target);
        }

      g_hash_table_destroy (current_owned);
      cn_deployment_free (current);

      if (ok && current != NULL)
        {
          /* Current ownership set has been consumed into the table above;
           * undeploy below re-reads the journal from disk. */
        }

      if (ok)
        {
          gchar *journal_path = cn_deploy_journal_path (game_path);

          if (g_file_test (journal_path, G_FILE_TEST_IS_REGULAR))
            ok = cn_deployment_undeploy (game_path, error);

          g_free (journal_path);
        }

      /* Materialise payload files through the staging directory. */
      gchar *staging_root = ok ? cn_deploy_staging_root (game_path) : NULL;
      gchar *staging_files = staging_root != NULL
                               ? g_build_filename (staging_root, "files", NULL)
                               : NULL;
      CnDeployMode mode = cn_deploy_mode_from_string (manifest->deploy_mode);

      if (ok && mode == CN_DEPLOY_VFS)
        ok = cn_vfs_mount_if_needed (game_path, NULL, error);

      for (guint i = 0; ok && i < manifest->entries->len; i++)
        {
          BackupEntry *entry = g_ptr_array_index (manifest->entries, i);

          if (!entry->own)
            continue;

          gchar *payload = g_build_filename (manifest->backup->path, "game",
                                             entry->relative, NULL);

          if (!g_file_test (payload, G_FILE_TEST_IS_REGULAR))
            {
              g_set_error (error, G_IO_ERROR, G_IO_ERROR_NOT_FOUND,
                           "Backup payload is missing for '%s'",
                           entry->relative);
              ok = FALSE;
              g_free (payload);
              break;
            }

          gchar *target = g_build_filename (game_path, entry->relative, NULL);
          gchar *staged = g_build_filename (staging_files, entry->relative,
                                            NULL);

          if (g_file_test (target, G_FILE_TEST_EXISTS))
            g_remove (target);

          ok = materialise_restored (payload, target, staged, mode, error);
          g_free (payload);
          g_free (target);
          g_free (staged);
        }

      g_free (staging_files);
      g_free (staging_root);

      if (ok && manifest->backup->has_journal)
        {
          gchar *journal_source = g_build_filename (manifest->backup->path,
                                                    "journal.json", NULL);
          gchar *journal_text = NULL;
          gsize journal_length = 0;

          if (!g_file_get_contents (journal_source, &journal_text,
                                    &journal_length, error))
            ok = FALSE;

          gchar *rewritten = NULL;

          if (ok)
            ok = rewrite_journal_game_path (journal_text, game_path,
                                            &rewritten, error);

          if (ok)
            {
              gchar *journal_path = cn_deploy_journal_path (game_path);
              ok = cn_write_file_atomic (journal_path, rewritten,
                                         strlen (rewritten), error);
              g_free (journal_path);
            }

          g_free (rewritten);
          g_free (journal_text);
          g_free (journal_source);
        }

      if (ok)
        {
          gchar *modlist = cn_filemap_archive_modlist_path (game_path);

          if (manifest->has_modlist)
            {
              gchar *source = g_build_filename (manifest->backup->path,
                                                "modlist.txt", NULL);
              ok = copy_file_contents (source, modlist, error);
              g_free (source);
            }
          else if (modlist != NULL)
            cn_filemap_cleanup_modlist (game_path, NULL);

          g_free (modlist);

          gchar *staging_root2 = cn_deploy_staging_root (game_path);
          gchar *state_source = g_build_filename (manifest->backup->path,
                                                  "archive_modlist.state",
                                                  NULL);
          gchar *state_dest = g_build_filename (staging_root2,
                                                "archive_modlist.state", NULL);

          if (g_file_test (state_source, G_FILE_TEST_IS_REGULAR))
            copy_file_contents (state_source, state_dest, NULL);
          else
            g_remove (state_dest);

          g_free (state_source);
          g_free (state_dest);
          g_free (staging_root2);
        }

      if (ok && manifest->backup->has_journal)
        {
          GPtrArray *failures = NULL;
          GError *verify_error = NULL;

          if (!cn_deployment_verify (game_path, &failures, &verify_error))
            {
              GString *detail = g_string_new ("Restored deployment failed verification");

              for (guint i = 0; failures != NULL && i < failures->len; i++)
                g_string_append_printf (detail, ": %s",
                                        (const gchar *) g_ptr_array_index (
                                          failures, i));

              g_set_error_literal (error, G_IO_ERROR, G_IO_ERROR_FAILED,
                                   detail->str);
              g_string_free (detail, TRUE);
              ok = FALSE;
            }

          if (failures != NULL)
            g_ptr_array_unref (failures);

          g_clear_error (&verify_error);
        }
    }

  if (ok && restore_profiles)
    {
      if (manifest->has_profiles_file)
        {
          gchar *source = g_build_filename (manifest->backup->path, "profiles",
                                            "profiles.json", NULL);
          gchar *dest = cn_profiles_default_path ();
          ok = copy_file_contents (source, dest, error);
          g_free (source);
          g_free (dest);
        }

      if (ok && manifest->has_selection_file)
        {
          gchar *source = g_build_filename (manifest->backup->path, "profiles",
                                            "selection.json", NULL);
          gchar *dest = cn_selection_default_path ();
          ok = copy_file_contents (source, dest, error);
          g_free (source);
          g_free (dest);
        }
    }

  manifest_free (manifest);
  return ok;
}

gboolean
cn_backup_delete (const gchar *id, GError **error)
{
  gchar *path = cn_backup_path_for_id (id);

  if (path == NULL)
    {
      g_set_error_literal (error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT,
                           "A valid backup id is required");
      return FALSE;
    }

  gboolean ok = g_file_test (path, G_FILE_TEST_IS_DIR) &&
                cn_remove_tree (path);

  if (!ok)
    {
      g_set_error (error, G_IO_ERROR, G_IO_ERROR_NOT_FOUND,
                   "Backup '%s' could not be removed", id);
    }

  g_free (path);
  return ok;
}

gboolean
cn_vanilla_restore (const gchar *game_path, GError **error)
{
  if (game_path == NULL || !g_file_test (game_path, G_FILE_TEST_IS_DIR))
    {
      g_set_error (error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT,
                   "Game path '%s' does not exist",
                   game_path != NULL ? game_path : "(none)");
      return FALSE;
    }

  gchar *journal_path = cn_deploy_journal_path (game_path);

  if (!g_file_test (journal_path, G_FILE_TEST_IS_REGULAR))
    {
      g_free (journal_path);
      cn_filemap_cleanup_modlist (game_path, NULL);
      return TRUE;
    }

  g_free (journal_path);
  return cn_deployment_undeploy (game_path, error);
}
