#define _DEFAULT_SOURCE

#include "cn-deploy.h"

#include "cn-archive.h"
#include "cn-filemap.h"
#include "cn-util.h"
#include "cn-vfs.h"

#include <errno.h>
#include <gio/gio.h>
#include <glib/gstdio.h>
#include <json-glib/json-glib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

/* ------------------------------------------------------------------------- */
/* Paths                                                                     */
/* ------------------------------------------------------------------------- */

gchar *
cn_deploy_staging_root (const gchar *game_path)
{
  if (game_path == NULL)
    return NULL;

  const gchar *marker = g_strstr_len (game_path, -1, "/steamapps/common/");

  if (marker != NULL)
    {
      gchar *prefix = g_strndup (game_path, (gsize) (marker - game_path));
      gchar *root = g_build_filename (prefix, "steamapps", "ncpd",
                                      "staging", NULL);
      g_free (prefix);
      return root;
    }

  return g_build_filename (game_path, ".ncpd", "staging", NULL);
}

gchar *
cn_deploy_journal_path (const gchar *game_path)
{
  gchar *root = cn_deploy_staging_root (game_path);
  gchar *path = g_build_filename (root, "journal.json", NULL);
  g_free (root);
  return path;
}

const gchar *
cn_deploy_mode_to_string (CnDeployMode mode)
{
  switch (mode)
    {
    case CN_DEPLOY_SYMLINK:
      return "symlink";
    case CN_DEPLOY_COPY:
      return "copy";
    case CN_DEPLOY_VFS:
      return "vfs";
    case CN_DEPLOY_HARDLINK:
    default:
      return "hardlink";
    }
}

CnDeployMode
cn_deploy_mode_from_string (const gchar *text)
{
  if (text == NULL)
    return CN_DEPLOY_HARDLINK;
  if (g_ascii_strcasecmp (text, "symlink") == 0 ||
      g_ascii_strcasecmp (text, "sym") == 0)
    return CN_DEPLOY_SYMLINK;
  if (g_ascii_strcasecmp (text, "copy") == 0)
    return CN_DEPLOY_COPY;
  if (g_ascii_strcasecmp (text, "vfs") == 0)
    return CN_DEPLOY_VFS;
  return CN_DEPLOY_HARDLINK;
}

/* ------------------------------------------------------------------------- */
/* Deployment model                                                          */
/* ------------------------------------------------------------------------- */

static void
deploy_file_free (CnDeployFile *file)
{
  if (file == NULL)
    return;

  g_free (file->relative);
  g_free (file->source);
  g_free (file->sha256);
  g_free (file->owner);
  g_free (file);
}

CnDeployment *
cn_deployment_new (void)
{
  CnDeployment *deployment = g_new0 (CnDeployment, 1);
  deployment->files = g_ptr_array_new_with_free_func (
    (GDestroyNotify) deploy_file_free);
  deployment->load_order = g_ptr_array_new_with_free_func (g_free);
  return deployment;
}

void
cn_deployment_free (CnDeployment *deployment)
{
  if (deployment == NULL)
    return;

  g_ptr_array_unref (deployment->files);
  g_ptr_array_unref (deployment->load_order);
  g_free (deployment);
}

void
cn_deployment_set_load_order (CnDeployment *deployment,
                              GPtrArray *load_order)
{
  if (deployment == NULL)
    return;

  g_ptr_array_set_size (deployment->load_order, 0);

  if (load_order == NULL)
    return;

  for (guint i = 0; i < load_order->len; i++)
    {
      const gchar *key = g_ptr_array_index (load_order, i);

      if (key != NULL && *key != '\0')
        g_ptr_array_add (deployment->load_order, g_strdup (key));
    }
}

void
cn_deployment_set_mode (CnDeployment *deployment, CnDeployMode mode)
{
  if (deployment != NULL)
    deployment->mode = mode;
}

CnDeployMode
cn_deployment_get_mode (CnDeployment *deployment)
{
  return deployment != NULL ? deployment->mode : CN_DEPLOY_HARDLINK;
}

static gint
file_compare (gconstpointer a, gconstpointer b)
{
  const CnDeployFile *fa = *(const CnDeployFile * const *) a;
  const CnDeployFile *fb = *(const CnDeployFile * const *) b;

  return g_strcmp0 (fa->relative, fb->relative);
}

static CnDeployFile *
find_relative (CnDeployment *deployment, const gchar *relative)
{
  for (guint i = 0; i < deployment->files->len; i++)
    {
      CnDeployFile *file = g_ptr_array_index (deployment->files, i);

      if (g_strcmp0 (file->relative, relative) == 0)
        return file;
    }

  return NULL;
}

static gboolean
add_file (CnDeployment *deployment,
          const gchar *raw_relative,
          const gchar *source,
          const gchar *owner,
          GError **error)
{
  gchar *relative = cn_filemap_map_relative (raw_relative);

  if (relative == NULL)
    {
      /* Excluded docs, unknown top-level folders, or unsafe traversal. */
      return TRUE;
    }

  CnDeployFile *existing = find_relative (deployment, relative);
  gchar *sha256 = cn_sha256_file (source);

  if (sha256 == NULL)
    {
      g_set_error (error, G_IO_ERROR, G_IO_ERROR_FAILED,
                   "Cannot hash '%s'", source);
      g_free (relative);
      return FALSE;
    }

  if (existing != NULL)
    {
      if (g_strcmp0 (existing->sha256, sha256) != 0)
        {
          g_set_error (error, G_IO_ERROR, G_IO_ERROR_FAILED,
                       "Conflicting source for '%s': '%s' and '%s'",
                       relative, existing->source, source);
          g_free (sha256);
          g_free (relative);
          return FALSE;
        }

      if (existing->owner == NULL && owner != NULL)
        existing->owner = g_strdup (owner);

      g_free (sha256);
      g_free (relative);
      return TRUE;
    }

  GStatBuf st;

  if (g_stat (source, &st) != 0)
    {
      g_set_error (error, G_IO_ERROR, g_io_error_from_errno (errno),
                   "Cannot stat '%s'", source);
      g_free (sha256);
      return FALSE;
    }

  CnDeployFile *file = g_new0 (CnDeployFile, 1);
  file->relative = relative;
  file->source = g_strdup (source);
  file->sha256 = sha256;
  file->owner = g_strdup (owner);
  file->size = st.st_size;
  file->own = TRUE;
  g_ptr_array_add (deployment->files, file);

  return TRUE;
}

static gboolean
add_tree_internal (CnDeployment *deployment,
                   const gchar *root,
                   const gchar *directory,
                   const gchar *owner,
                   GError **error)
{
  GDir *dir = g_dir_open (directory, 0, error);

  if (dir == NULL)
    return FALSE;

  const gchar *name;

  while ((name = g_dir_read_name (dir)) != NULL)
    {
      if (g_strcmp0 (name, ".git") == 0 ||
          g_strcmp0 (name, ".svn") == 0 ||
          g_strcmp0 (name, ".DS_Store") == 0 ||
          g_strcmp0 (name, "thumbs.db") == 0)
        continue;

      gchar *path = g_build_filename (directory, name, NULL);
      GStatBuf st;

      if (g_lstat (path, &st) != 0)
        {
          g_set_error (error, G_IO_ERROR, g_io_error_from_errno (errno),
                       "Cannot stat '%s'", path);
          g_free (path);
          g_dir_close (dir);
          return FALSE;
        }

      if (S_ISDIR (st.st_mode))
        {
          if (!add_tree_internal (deployment, root, path, owner, error))
            {
              g_free (path);
              g_dir_close (dir);
              return FALSE;
            }
        }
      else if (S_ISREG (st.st_mode))
        {
          /* Never deploy manager metadata into the game. */
          if (g_strcmp0 (name, "meta.ini") == 0 ||
              g_strcmp0 (name, "modlist.txt") == 0)
            {
              g_free (path);
              continue;
            }

          const gchar *relative = path + strlen (root);

          while (*relative == '/')
            relative++;

          if (!add_file (deployment, relative, path, owner, error))
            {
              g_free (path);
              g_dir_close (dir);
              return FALSE;
            }
        }
      else if (S_ISLNK (st.st_mode))
        {
          /* Skip symlinks rather than following them outside the tree. */
          g_free (path);
          continue;
        }

      g_free (path);
    }

  g_dir_close (dir);
  return TRUE;
}

gboolean
cn_deployment_add_tree_owned (CnDeployment *deployment,
                              const gchar *source_root,
                              const gchar *owner,
                              GError **error)
{
  if (deployment == NULL || source_root == NULL)
    {
      g_set_error_literal (error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT,
                           "Deployment and source are required");
      return FALSE;
    }

  if (!g_file_test (source_root, G_FILE_TEST_IS_DIR))
    {
      g_set_error (error, G_IO_ERROR, G_IO_ERROR_NOT_DIRECTORY,
                   "'%s' is not a directory", source_root);
      return FALSE;
    }

  gboolean ok = add_tree_internal (deployment, source_root, source_root, owner,
                                   error);

  if (ok)
    g_ptr_array_sort (deployment->files, file_compare);

  return ok;
}

gboolean
cn_deployment_add_tree (CnDeployment *deployment,
                        const gchar *source_root,
                        GError **error)
{
  return cn_deployment_add_tree_owned (deployment, source_root, NULL, error);
}

/* ------------------------------------------------------------------------- */
/* Journal                                                                   */
/* ------------------------------------------------------------------------- */

static gboolean
write_journal (CnDeployment *deployment,
               const gchar *game_path,
               const gchar *journal_path,
               GError **error)
{
  JsonBuilder *builder = json_builder_new ();

  json_builder_begin_object (builder);
  json_builder_set_member_name (builder, "schema_version");
  json_builder_add_int_value (builder, 1);
  json_builder_set_member_name (builder, "game_path");
  json_builder_add_string_value (builder, game_path);
  json_builder_set_member_name (builder, "deploy_mode");
  json_builder_add_string_value (builder,
                                 cn_deploy_mode_to_string (deployment->mode));
  json_builder_set_member_name (builder, "load_order");
  json_builder_begin_array (builder);

  for (guint i = 0; i < deployment->load_order->len; i++)
    json_builder_add_string_value (builder,
                                   g_ptr_array_index (deployment->load_order,
                                                      i));

  json_builder_end_array (builder);
  json_builder_set_member_name (builder, "files");
  json_builder_begin_array (builder);

  for (guint i = 0; i < deployment->files->len; i++)
    {
      CnDeployFile *file = g_ptr_array_index (deployment->files, i);

      json_builder_begin_object (builder);
      json_builder_set_member_name (builder, "relative");
      json_builder_add_string_value (builder, file->relative);
      json_builder_set_member_name (builder, "source");
      json_builder_add_string_value (builder, file->source);
      json_builder_set_member_name (builder, "sha256");
      json_builder_add_string_value (builder, file->sha256);
      json_builder_set_member_name (builder, "owner");
      json_builder_add_string_value (builder, file->owner != NULL ? file->owner : "");
      json_builder_set_member_name (builder, "size");
      json_builder_add_int_value (builder, file->size);
      json_builder_set_member_name (builder, "own");
      json_builder_add_boolean_value (builder, file->own);
      json_builder_end_object (builder);
    }

  json_builder_end_array (builder);
  json_builder_end_object (builder);

  JsonNode *root = json_builder_get_root (builder);
  JsonGenerator *generator = json_generator_new ();
  json_generator_set_root (generator, root);
  json_generator_set_pretty (generator, TRUE);

  gchar *directory = g_path_get_dirname (journal_path);
  gboolean ok = g_mkdir_with_parents (directory, 0755) == 0;

  if (!ok)
    g_set_error (error, G_IO_ERROR, g_io_error_from_errno (errno),
                 "Cannot create '%s'", directory);
  else
    ok = json_generator_to_file (generator, journal_path, error);

  g_free (directory);
  g_object_unref (generator);
  json_node_free (root);
  g_object_unref (builder);

  return ok;
}

static CnDeployment *
load_journal (const gchar *journal_path, GError **error)
{
  if (!g_file_test (journal_path, G_FILE_TEST_IS_REGULAR))
    {
      g_set_error (error, G_IO_ERROR, G_IO_ERROR_NOT_FOUND,
                   "No deployment journal at '%s'", journal_path);
      return NULL;
    }

  JsonParser *parser = json_parser_new ();

  if (!json_parser_load_from_file (parser, journal_path, error))
    {
      g_object_unref (parser);
      return NULL;
    }

  JsonNode *root = json_parser_get_root (parser);

  if (root == NULL || !JSON_NODE_HOLDS_OBJECT (root))
    {
      g_set_error_literal (error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA,
                           "Deployment journal is not an object");
      g_object_unref (parser);
      return NULL;
    }

  JsonObject *object = json_node_get_object (root);
  JsonNode *files_node = json_object_get_member (object, "files");
  CnDeployment *deployment = cn_deployment_new ();
  JsonNode *mode_node = json_object_get_member (object, "deploy_mode");

  if (mode_node != NULL && JSON_NODE_HOLDS_VALUE (mode_node) &&
      json_node_get_value_type (mode_node) == G_TYPE_STRING)
    deployment->mode = cn_deploy_mode_from_string (
      json_node_get_string (mode_node));

  JsonNode *order_node = json_object_get_member (object, "load_order");

  if (order_node != NULL && JSON_NODE_HOLDS_ARRAY (order_node))
    {
      JsonArray *order = json_node_get_array (order_node);
      guint length = json_array_get_length (order);

      for (guint i = 0; i < length; i++)
        {
          const gchar *key = json_array_get_string_element (order, i);

          if (key != NULL && *key != '\0')
            g_ptr_array_add (deployment->load_order, g_strdup (key));
        }
    }

  if (files_node != NULL && JSON_NODE_HOLDS_ARRAY (files_node))
    {
      JsonArray *files = json_node_get_array (files_node);
      guint length = json_array_get_length (files);

      for (guint i = 0; i < length; i++)
        {
          JsonObject *file_obj = json_array_get_object_element (files, i);

          if (file_obj == NULL)
            continue;

          CnDeployFile *file = g_new0 (CnDeployFile, 1);
          JsonNode *node;

          node = json_object_get_member (file_obj, "relative");
          file->relative = node != NULL ? g_strdup (json_node_get_string (node))
                                        : g_strdup ("");
          node = json_object_get_member (file_obj, "source");
          file->source = node != NULL ? g_strdup (json_node_get_string (node))
                                      : g_strdup ("");
          node = json_object_get_member (file_obj, "sha256");
          file->sha256 = node != NULL ? g_strdup (json_node_get_string (node))
                                      : g_strdup ("");
          node = json_object_get_member (file_obj, "owner");
          if (node != NULL && JSON_NODE_HOLDS_VALUE (node) &&
              json_node_get_value_type (node) == G_TYPE_STRING)
            {
              const gchar *owner = json_node_get_string (node);
              if (owner != NULL && *owner != '\0')
                file->owner = g_strdup (owner);
            }
          node = json_object_get_member (file_obj, "size");
          file->size = node != NULL ? json_node_get_int (node) : 0;
          node = json_object_get_member (file_obj, "own");
          file->own = node != NULL ? json_node_get_boolean (node) : TRUE;

          g_ptr_array_add (deployment->files, file);
        }
    }

  g_object_unref (parser);
  return deployment;
}

/* ------------------------------------------------------------------------- */
/* Apply                                                                     */
/* ------------------------------------------------------------------------- */

static gboolean
ensure_parent (const gchar *path, GError **error)
{
  gchar *directory = g_path_get_dirname (path);
  gboolean ok = g_mkdir_with_parents (directory, 0755) == 0;

  if (!ok)
    g_set_error (error, G_IO_ERROR, g_io_error_from_errno (errno),
                 "Cannot create '%s'", directory);

  g_free (directory);
  return ok;
}

static gboolean
path_exists_nofollow (const gchar *path)
{
  GStatBuf st;
  return g_lstat (path, &st) == 0;
}

static gboolean
copy_file_to (const gchar *source, const gchar *target, GError **error)
{
  if (path_exists_nofollow (target))
    {
      GStatBuf st;

      if (g_lstat (target, &st) == 0 && S_ISDIR (st.st_mode))
        {
          g_set_error (error, G_IO_ERROR, G_IO_ERROR_IS_DIRECTORY,
                       "Cannot replace directory '%s' with a file", target);
          return FALSE;
        }

      if (g_remove (target) != 0)
        {
          g_set_error (error, G_IO_ERROR, g_io_error_from_errno (errno),
                       "Cannot remove '%s'", target);
          return FALSE;
        }
    }

  GFile *source_file = g_file_new_for_path (source);
  GFile *target_file = g_file_new_for_path (target);
  gboolean ok = g_file_copy (source_file, target_file,
                             G_FILE_COPY_OVERWRITE, NULL, NULL, NULL, error);
  g_object_unref (source_file);
  g_object_unref (target_file);
  return ok;
}

static gboolean
materialise_target (const gchar *staged,
                    const gchar *target,
                    CnDeployMode mode,
                    GError **error)
{
  /* The staging copy is never linked directly to the mod library. That keeps
   * a game-side edit from mutating the user's source mod through a shared
   * inode. Hardlink mode links staged -> target only. */
  if (mode == CN_DEPLOY_SYMLINK)
    {
      gchar *absolute = g_canonicalize_filename (staged, NULL);
      int rc = symlink (absolute, target);
      int saved_errno = errno;
      g_free (absolute);

      if (rc == 0)
        return TRUE;

      g_set_error (error, G_IO_ERROR, g_io_error_from_errno (saved_errno),
                   "Cannot symlink '%s'", target);
      return FALSE;
    }

  if (mode == CN_DEPLOY_HARDLINK)
    {
      if (link (staged, target) == 0)
        return TRUE;

      if (errno != EXDEV && errno != EPERM && errno != EMLINK &&
          errno != EOPNOTSUPP)
        {
          g_set_error (error, G_IO_ERROR, g_io_error_from_errno (errno),
                       "Cannot hardlink '%s'", target);
          return FALSE;
        }
      /* Cross-filesystem or filesystem without hardlinks: fall back to copy. */
    }

  return copy_file_to (staged, target, error);
}

static gboolean same_file (const gchar *path, const gchar *sha256,
                           gint64 size);

static gboolean
same_file (const gchar *path, const gchar *sha256, gint64 size)
{
  GStatBuf st;

  if (g_stat (path, &st) != 0 || st.st_size != size)
    return FALSE;

  gchar *actual = cn_sha256_file (path);

  if (actual == NULL)
    return FALSE;

  gboolean equal = g_strcmp0 (actual, sha256) == 0;
  g_free (actual);

  return equal;
}

static void
rollback_targets (GPtrArray *targets, const gchar *game_path)
{
  for (guint i = 0; targets != NULL && i < targets->len; i++)
    {
      const gchar *target = g_ptr_array_index (targets, i);
      if (path_exists_nofollow (target))
        g_remove (target);
    }

  for (guint i = 0; targets != NULL && i < targets->len; i++)
    {
      gchar *parent = g_path_get_dirname (g_ptr_array_index (targets, i));
      gchar *canonical_game = g_canonicalize_filename (game_path, NULL);
      gchar *canonical_parent = g_canonicalize_filename (parent, NULL);

      while (g_strcmp0 (canonical_parent, canonical_game) != 0 &&
             g_str_has_prefix (canonical_parent, canonical_game) &&
             canonical_parent[strlen (canonical_game)] == G_DIR_SEPARATOR)
        {
          if (g_rmdir (canonical_parent) != 0)
            break;

          gchar *up = g_path_get_dirname (canonical_parent);
          g_free (canonical_parent);
          canonical_parent = up;
        }

      g_free (canonical_parent);
      g_free (canonical_game);
      g_free (parent);
    }
}

static gboolean
stage_and_link_files (CnDeployment *deployment,
                      const gchar *game_path,
                      GError **error)
{
  gchar *staging_root = cn_deploy_staging_root (game_path);
  gchar *staging_files = g_build_filename (staging_root, "files", NULL);
  GPtrArray *created_targets = g_ptr_array_new_with_free_func (g_free);
  GPtrArray *created_staged = g_ptr_array_new_with_free_func (g_free);
  gboolean ok = TRUE;

  if (deployment->mode == CN_DEPLOY_VFS)
    ok = cn_vfs_mount_if_needed (game_path, NULL, error);

  for (guint i = 0; ok && i < deployment->files->len; i++)
    {
      CnDeployFile *file = g_ptr_array_index (deployment->files, i);
      gchar *target = g_build_filename (game_path, file->relative, NULL);
      gchar *staged = g_build_filename (staging_files, file->relative, NULL);

      if (!file->own)
        {
          /* Pre-existing identical game file: leave it untouched. */
          g_free (staged);
          g_free (target);
          continue;
        }

      if (!ensure_parent (target, error) || !ensure_parent (staged, error))
        {
          ok = FALSE;
          g_free (staged);
          g_free (target);
          break;
        }

      /* Always make a private staging copy. Linking source -> staging would
       * share an inode with the mod library, letting a game-side edit corrupt
       * the downloaded/source archive content. */
      if (!copy_file_to (file->source, staged, error))
        {
          ok = FALSE;
          g_free (staged);
          g_free (target);
          break;
        }
      g_ptr_array_add (created_staged, g_strdup (staged));

      if (path_exists_nofollow (target))
        {
          /* If a concurrent process created it, only accept identical data. */
          if (!same_file (target, file->sha256, file->size))
            {
              g_set_error (error, G_IO_ERROR, G_IO_ERROR_EXISTS,
                           "Refusing to overwrite unmanaged file '%s'", target);
              ok = FALSE;
              g_free (staged);
              g_free (target);
              break;
            }
        }
      else if (!materialise_target (staged, target, deployment->mode, error))
        {
          ok = FALSE;
          g_free (staged);
          g_free (target);
          break;
        }
      else
        {
          g_ptr_array_add (created_targets, g_strdup (target));
        }

      g_free (staged);
      g_free (target);
    }

  if (!ok)
    {
      rollback_targets (created_targets, game_path);
      for (guint i = 0; i < created_staged->len; i++)
        {
          const gchar *staged = g_ptr_array_index (created_staged, i);
          if (path_exists_nofollow (staged))
            g_remove (staged);
        }
    }

  g_ptr_array_unref (created_staged);
  g_ptr_array_unref (created_targets);
  g_free (staging_files);
  g_free (staging_root);
  return ok;
}

static gboolean
write_deployment_modlist (CnDeployment *deployment,
                          const gchar *game_path,
                          GError **error)
{
  GPtrArray *names = cn_filemap_order_archives (deployment,
                                                deployment->load_order);
  gboolean ok;

  if (names->len > 0)
    ok = cn_filemap_write_modlist (game_path, names, NULL, error);
  else
    ok = cn_filemap_cleanup_modlist (game_path, error);

  g_ptr_array_unref (names);
  return ok;
}

gboolean
cn_deployment_apply (CnDeployment *deployment,
                     const gchar *game_path,
                     GError **error)
{
  if (deployment == NULL || game_path == NULL)
    {
      g_set_error_literal (error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT,
                           "Deployment and game path are required");
      return FALSE;
    }

  gchar *journal_path = cn_deploy_journal_path (game_path);

  if (g_file_test (journal_path, G_FILE_TEST_IS_REGULAR))
    {
      g_set_error (error, G_IO_ERROR, G_IO_ERROR_EXISTS,
                   "A deployment already exists at '%s'; undeploy it first",
                   journal_path);
      g_free (journal_path);
      return FALSE;
    }

  /* Pre-flight: never overwrite a file we do not own, and record which game
   * files this deployment is actually responsible for. */
  gboolean ok = TRUE;

  for (guint i = 0; i < deployment->files->len && ok; i++)
    {
      CnDeployFile *file = g_ptr_array_index (deployment->files, i);
      gchar *target = g_build_filename (game_path, file->relative, NULL);

      if (!g_file_test (file->source, G_FILE_TEST_IS_REGULAR))
        {
          g_set_error (error, G_IO_ERROR, G_IO_ERROR_NOT_FOUND,
                       "Source disappeared: '%s'", file->source);
          ok = FALSE;
        }
      else if (g_file_test (target, G_FILE_TEST_EXISTS))
        {
          if (!same_file (target, file->sha256, file->size))
            {
              g_set_error (error, G_IO_ERROR, G_IO_ERROR_EXISTS,
                           "Refusing to overwrite unmanaged file '%s'", target);
              ok = FALSE;
            }
          else
            {
              file->own = FALSE;
            }
        }
      else
        {
          file->own = TRUE;
        }

      g_free (target);
    }

  if (!ok || !write_journal (deployment, game_path, journal_path, error))
    {
      g_free (journal_path);
      return FALSE;
    }

  if (ok)
    ok = stage_and_link_files (deployment, game_path, error);

  if (ok)
    {
      GError *modlist_error = NULL;

      if (!write_deployment_modlist (deployment, game_path, &modlist_error))
        {
          g_propagate_error (error, modlist_error);
          ok = FALSE;
        }
    }

  if (!ok)
    {
      /* Transactional apply: a failed file transfer never leaves a journal
       * or partial game files behind. */
      if (g_file_test (journal_path, G_FILE_TEST_IS_REGULAR))
        {
          GError *ignored = NULL;
          if (!cn_deployment_undeploy (game_path, &ignored))
            g_clear_error (&ignored);
        }
      else
        g_remove (journal_path);
    }

  g_free (journal_path);

  return ok;
}

static gboolean
copy_target_for_backup (const gchar *source,
                        const gchar *target,
                        GError **error)
{
  if (!ensure_parent (target, error))
    return FALSE;

  GFile *from = g_file_new_for_path (source);
  GFile *to = g_file_new_for_path (target);
  gboolean ok = g_file_copy (from, to,
                             G_FILE_COPY_OVERWRITE,
                             NULL, NULL, NULL, error);
  g_object_unref (from);
  g_object_unref (to);
  return ok;
}

static gchar *
backup_symlink_sidecar (const gchar *backup)
{
  return g_strconcat (backup, ".ncpd-symlink", NULL);
}

static gboolean
backup_target_preserving_link (const gchar *target,
                               const gchar *backup,
                               GError **error)
{
  GStatBuf st;

  if (g_lstat (target, &st) == 0 && S_ISLNK (st.st_mode))
    {
      gchar *link_target = g_file_read_link (target, error);

      if (link_target == NULL)
        return FALSE;

      gchar *sidecar = backup_symlink_sidecar (backup);
      gboolean ok = ensure_parent (sidecar, error) &&
                    g_file_set_contents (sidecar, link_target, -1, error);

      g_free (sidecar);
      g_free (link_target);

      if (!ok)
        return FALSE;
    }

  return copy_target_for_backup (target, backup, error);
}

static gboolean
backup_deployment_targets (CnDeployment *deployment,
                           const gchar *game_path,
                           const gchar *backup_root,
                           GError **error)
{
  for (guint i = 0; i < deployment->files->len; i++)
    {
      CnDeployFile *file = g_ptr_array_index (deployment->files, i);

      if (!file->own)
        continue;

      gchar *target = g_build_filename (game_path, file->relative, NULL);

      if (path_exists_nofollow (target))
        {
          gchar *backup = g_build_filename (backup_root, file->relative, NULL);
          gboolean ok = backup_target_preserving_link (target, backup, error);
          g_free (backup);
          g_free (target);

          if (!ok)
            return FALSE;
        }
      else
        g_free (target);
    }

  return TRUE;
}

static void
restore_staging_copy (CnDeployFile *file,
                      const gchar *game_path,
                      const gchar *backup)
{
  if (file == NULL || !file->own || game_path == NULL || backup == NULL)
    return;

  gchar *staging_root = cn_deploy_staging_root (game_path);
  gchar *staging_files = g_build_filename (staging_root, "files", NULL);
  gchar *staged = g_build_filename (staging_files, file->relative, NULL);
  GError *ignored = NULL;

  if (!copy_target_for_backup (backup, staged, &ignored))
    g_clear_error (&ignored);

  g_free (staged);
  g_free (staging_files);
  g_free (staging_root);
}

static void
restore_target_from_backup (const gchar *backup,
                            const gchar *target,
                            const gchar *game_path,
                            CnDeployFile *file)
{
  gchar *sidecar = backup_symlink_sidecar (backup);

  if (g_file_test (sidecar, G_FILE_TEST_IS_REGULAR))
    {
      gchar *link_target = NULL;

      if (g_file_get_contents (sidecar, &link_target, NULL, NULL))
        {
          gchar *parent = g_path_get_dirname (target);
          g_mkdir_with_parents (parent, 0755);
          g_free (parent);

          /* Rebuild the staged copy before recreating the symlink that points
           * at it, otherwise the restored deployment would dangle. */
          restore_staging_copy (file, game_path, backup);

          if (path_exists_nofollow (target))
            g_remove (target);

          if (symlink (link_target, target) != 0)
            {
              GError *error = NULL;
              if (!copy_target_for_backup (backup, target, &error))
                {
                  g_warning ("Rollback could not restore %s: %s", target,
                             error != NULL ? error->message : "unknown error");
                  g_clear_error (&error);
                }
            }

          g_free (link_target);
          g_free (sidecar);
          return;
        }

      g_free (link_target);
    }

  g_free (sidecar);

  GError *restore_error = NULL;

  if (!copy_target_for_backup (backup, target, &restore_error))
    {
      g_warning ("Rollback could not restore %s: %s", target,
                 restore_error != NULL ? restore_error->message
                                       : "unknown error");
      g_clear_error (&restore_error);
      return;
    }

  restore_staging_copy (file, game_path, backup);
}

static void
restore_deployment_targets (CnDeployment *deployment,
                            const gchar *game_path,
                            const gchar *backup_root)
{
  for (guint i = 0; i < deployment->files->len; i++)
    {
      CnDeployFile *file = g_ptr_array_index (deployment->files, i);

      if (!file->own)
        continue;

      gchar *backup = g_build_filename (backup_root, file->relative, NULL);
      gchar *target = g_build_filename (game_path, file->relative, NULL);

      if (path_exists_nofollow (backup))
        restore_target_from_backup (backup, target, game_path, file);

      g_free (target);
      g_free (backup);
    }
}

gboolean
cn_deployment_apply_replace (CnDeployment *deployment,
                             const gchar *game_path,
                             gboolean replace_existing,
                             GError **error)
{
  if (deployment == NULL || game_path == NULL)
    {
      g_set_error_literal (error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT,
                           "Deployment and game path are required");
      return FALSE;
    }

  gchar *journal_path = cn_deploy_journal_path (game_path);

  if (!g_file_test (journal_path, G_FILE_TEST_IS_REGULAR))
    {
      g_free (journal_path);
      return cn_deployment_apply (deployment, game_path, error);
    }

  if (!replace_existing)
    {
      g_free (journal_path);
      return cn_deployment_apply (deployment, game_path, error);
    }

  GError *load_error = NULL;
  CnDeployment *previous = load_journal (journal_path, &load_error);

  if (previous == NULL)
    {
      g_propagate_error (error, load_error);
      g_free (journal_path);
      return FALSE;
    }

  gchar *prior_journal = NULL;
  gsize prior_length = 0;
  g_file_get_contents (journal_path, &prior_journal, &prior_length, NULL);

  gchar *modlist_path = cn_filemap_archive_modlist_path (game_path);
  gchar *prior_modlist = NULL;
  gsize prior_modlist_length = 0;
  gboolean had_modlist = modlist_path != NULL &&
                         g_file_get_contents (modlist_path, &prior_modlist,
                                              &prior_modlist_length, NULL);

  gchar *staging_root = cn_deploy_staging_root (game_path);
  gchar *state_path = g_build_filename (staging_root, "archive_modlist.state",
                                        NULL);
  gchar *prior_state = NULL;
  gsize prior_state_length = 0;
  gboolean had_state = state_path != NULL &&
                       g_file_get_contents (state_path, &prior_state,
                                            &prior_state_length, NULL);
  gchar *backup_root = g_build_filename (staging_root, "rollback", NULL);
  cn_remove_tree (backup_root);

  gboolean ok = TRUE;

  if (previous->mode == CN_DEPLOY_VFS)
    ok = cn_vfs_mount_if_needed (game_path, NULL, error);

  if (ok)
    ok = backup_deployment_targets (previous, game_path, backup_root,
                                    error);

  if (ok)
    ok = cn_deployment_undeploy (game_path, error);

  if (ok)
    {
      GError *apply_error = NULL;

      if (!cn_deployment_apply (deployment, game_path, &apply_error))
        {
          /* Restore the previous deployment, journal and modlist. */
          restore_deployment_targets (previous, game_path, backup_root);

          if (prior_journal != NULL)
            g_file_set_contents (journal_path, prior_journal, prior_length,
                                 NULL);

          if (had_modlist && modlist_path != NULL)
            g_file_set_contents (modlist_path, prior_modlist,
                                 prior_modlist_length, NULL);

          if (had_state && state_path != NULL)
            g_file_set_contents (state_path, prior_state, prior_state_length,
                                 NULL);

          g_propagate_error (error, apply_error);
          ok = FALSE;
        }
    }

  cn_remove_tree (backup_root);
  g_free (prior_state);
  g_free (state_path);
  g_free (prior_modlist);
  g_free (modlist_path);
  g_free (prior_journal);
  g_free (backup_root);
  g_free (staging_root);
  cn_deployment_free (previous);
  g_free (journal_path);

  return ok;
}

gboolean
cn_deployment_import_mod_owned (const gchar *game_path,
                                const gchar *source_root,
                                const gchar *owner,
                                guint *added_out,
                                guint *skipped_out,
                                GError **error)
{
  if (added_out != NULL)
    *added_out = 0;

  if (skipped_out != NULL)
    *skipped_out = 0;

  if (game_path == NULL || source_root == NULL)
    {
      g_set_error_literal (error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT,
                           "Game path and mod folder are required");
      return FALSE;
    }

  CnDeployment *additions = cn_deployment_new ();

  if (!cn_deployment_add_tree_owned (additions, source_root, owner, error))
    {
      cn_deployment_free (additions);
      return FALSE;
    }

  if (additions->files->len == 0)
    {
      g_set_error_literal (error, G_IO_ERROR, G_IO_ERROR_NOT_FOUND,
                           "The mod folder has no deployable files");
      cn_deployment_free (additions);
      return FALSE;
    }

  gchar *journal_path = cn_deploy_journal_path (game_path);
  CnDeployment *deployment = NULL;
  gchar *prior_journal = NULL;
  gsize prior_length = 0;
  gboolean had_journal = g_file_test (journal_path, G_FILE_TEST_IS_REGULAR);

  if (had_journal)
    {
      g_file_get_contents (journal_path, &prior_journal, &prior_length, NULL);
      deployment = load_journal (journal_path, error);

      if (deployment == NULL)
        {
          cn_deployment_free (additions);
          g_free (journal_path);
          return FALSE;
        }
    }
  else
    {
      deployment = cn_deployment_new ();
    }

  gboolean ok = TRUE;
  guint added = 0;
  guint skipped = 0;

  for (guint i = 0; i < additions->files->len && ok; i++)
    {
      CnDeployFile *file = g_ptr_array_index (additions->files, i);
      CnDeployFile *existing = find_relative (deployment, file->relative);

      if (existing != NULL)
        {
          if (g_strcmp0 (existing->sha256, file->sha256) != 0)
            {
              g_set_error (
                error, G_IO_ERROR, G_IO_ERROR_EXISTS,
                "Deploying '%s' would conflict with an already deployed file",
                file->relative);
              ok = FALSE;
            }
          else
            {
              skipped++;
            }

          continue;
        }

      gchar *target = g_build_filename (game_path, file->relative, NULL);

      if (g_file_test (target, G_FILE_TEST_EXISTS))
        {
          if (!same_file (target, file->sha256, file->size))
            {
              g_set_error (
                error, G_IO_ERROR, G_IO_ERROR_EXISTS,
                "Refusing to overwrite unmanaged game file '%s'", target);
              ok = FALSE;
            }
          else
            {
              file->own = FALSE;
            }
        }
      else
        {
          file->own = TRUE;
        }

      g_free (target);

      if (!ok)
        break;

      /* Transfer ownership from the temporary list to the journal. */
      g_ptr_array_index (additions->files, i) = NULL;
      g_ptr_array_add (deployment->files, file);
      added++;
    }

  if (ok && added > 0)
    {
      g_ptr_array_sort (deployment->files, file_compare);

      if (owner != NULL && *owner != '\0')
        {
          gboolean present = FALSE;

          for (guint i = 0; i < deployment->load_order->len; i++)
            {
              if (g_strcmp0 (g_ptr_array_index (deployment->load_order, i),
                             owner) == 0)
                {
                  present = TRUE;
                  break;
                }
            }

          if (!present)
            g_ptr_array_add (deployment->load_order, g_strdup (owner));
        }

      if (!write_journal (deployment, game_path, journal_path, error))
        ok = FALSE;
      else if (!stage_and_link_files (deployment, game_path, error))
        {
          /* Restore the previous transaction state when a transfer fails. */
          if (had_journal && prior_journal != NULL)
            g_file_set_contents (journal_path, prior_journal, prior_length,
                                 NULL);
          else
            g_remove (journal_path);
          ok = FALSE;
        }
      else
        {
          GError *modlist_error = NULL;
          if (!write_deployment_modlist (deployment, game_path,
                                         &modlist_error))
            {
              g_warning ("Cannot update archive modlist: %s",
                         modlist_error != NULL ? modlist_error->message
                                               : "unknown error");
              g_clear_error (&modlist_error);
            }
        }
    }

  g_free (prior_journal);
  if (ok)
    {
      if (added_out != NULL)
        *added_out = added;
      if (skipped_out != NULL)
        *skipped_out = skipped;
      g_info ("Imported %s into deployment: %u new files, %u already present",
              source_root, added, skipped);
    }

  cn_deployment_free (additions);
  cn_deployment_free (deployment);
  g_free (journal_path);
  return ok;
}

gboolean
cn_deployment_import_mod (const gchar *game_path,
                          const gchar *source_root,
                          guint *added_out,
                          guint *skipped_out,
                          GError **error)
{
  gchar *owner = source_root != NULL
                   ? g_path_get_basename (source_root) : NULL;
  gboolean ok = cn_deployment_import_mod_owned (game_path, source_root, owner,
                                                added_out, skipped_out,
                                                error);
  g_free (owner);
  return ok;
}

/* ------------------------------------------------------------------------- */
/* Verify and undeploy                                                       */
/* ------------------------------------------------------------------------- */

gboolean
cn_deployment_verify (const gchar *game_path,
                      GPtrArray **failures,
                      GError **error)
{
  gchar *journal_path = cn_deploy_journal_path (game_path);
  CnDeployment *deployment = load_journal (journal_path, error);

  g_free (journal_path);

  if (deployment == NULL)
    return FALSE;

  GPtrArray *result = g_ptr_array_new_with_free_func (g_free);

  gboolean vfs_unmounted = deployment->mode == CN_DEPLOY_VFS &&
                           !cn_vfs_is_mounted (game_path);

  if (vfs_unmounted)
    g_ptr_array_add (result, g_strdup ("vfs overlay not mounted"));

  for (guint i = 0; !vfs_unmounted && i < deployment->files->len; i++)
    {
      CnDeployFile *file = g_ptr_array_index (deployment->files, i);
      gchar *target = g_build_filename (game_path, file->relative, NULL);

      if (!g_file_test (target, G_FILE_TEST_IS_REGULAR))
        g_ptr_array_add (result,
                         g_strdup_printf ("%s: missing", file->relative));
      else if (!same_file (target, file->sha256, file->size))
        g_ptr_array_add (result,
                         g_strdup_printf ("%s: content mismatch",
                                          file->relative));

      g_free (target);
    }

  gboolean ok = result->len == 0;

  if (failures != NULL)
    *failures = result;
  else
    g_ptr_array_unref (result);

  cn_deployment_free (deployment);

  return ok;
}

static void
prune_empty_parents (const gchar *path, const gchar *stop)
{
  gchar *directory = g_path_get_dirname (path);

  while (directory != NULL && g_strcmp0 (directory, stop) != 0 &&
         g_str_has_prefix (directory, stop))
    {
      if (g_rmdir (directory) != 0)
        break;

      gchar *parent = g_path_get_dirname (directory);
      g_free (directory);
      directory = parent;
    }

  g_free (directory);
}

static gboolean
path_is_within (const gchar *path, const gchar *root)
{
  if (path == NULL || root == NULL)
    return FALSE;

  gchar *canonical_path = g_canonicalize_filename (path, NULL);
  gchar *canonical_root = g_canonicalize_filename (root, NULL);
  gsize root_len = strlen (canonical_root);
  gboolean inside = root_len > 0 &&
                    g_str_has_prefix (canonical_path, canonical_root) &&
                    (canonical_path[root_len] == '\0' ||
                     canonical_path[root_len] == G_DIR_SEPARATOR);

  g_free (canonical_path);
  g_free (canonical_root);
  return inside;
}

CnDeployment *
cn_deployment_load_journal (const gchar *game_path, GError **error)
{
  if (game_path == NULL)
    {
      g_set_error_literal (error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT,
                           "Game path is required");
      return NULL;
    }

  gchar *journal_path = cn_deploy_journal_path (game_path);
  CnDeployment *deployment = load_journal (journal_path, error);
  g_free (journal_path);
  return deployment;
}

gboolean
cn_deployment_remove_source (const gchar *game_path,
                             const gchar *source_root,
                             GError **error)
{
  if (game_path == NULL || source_root == NULL)
    {
      g_set_error_literal (error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT,
                           "Game path and mod folder are required");
      return FALSE;
    }

  gchar *journal_path = cn_deploy_journal_path (game_path);
  CnDeployment *deployment = load_journal (journal_path, error);

  if (deployment == NULL)
    {
      g_free (journal_path);
      return FALSE;
    }

  gchar *staging_root = cn_deploy_staging_root (game_path);
  gchar *staging_files = g_build_filename (staging_root, "files", NULL);
  CnDeployment *remaining = cn_deployment_new ();
  gboolean ok = TRUE;
  guint removed = 0;

  for (guint i = 0; i < deployment->files->len; i++)
    {
      CnDeployFile *file = g_ptr_array_index (deployment->files, i);

      if (!path_is_within (file->source, source_root))
        {
          g_ptr_array_add (remaining->files, file);
          g_ptr_array_index (deployment->files, i) = NULL;
          continue;
        }

      gchar *target = g_build_filename (game_path, file->relative, NULL);
      gchar *staged = g_build_filename (staging_files, file->relative, NULL);

      if (file->own && path_exists_nofollow (target) &&
          g_remove (target) != 0)
        {
          g_set_error (error, G_IO_ERROR, g_io_error_from_errno (errno),
                       "Cannot remove '%s'", target);
          ok = FALSE;
        }

      if (path_exists_nofollow (staged))
        g_remove (staged);

      if (file->own)
        prune_empty_parents (target, game_path);
      prune_empty_parents (staged, staging_files);

      g_free (staged);
      g_free (target);
      removed++;
    }

  if (ok)
    {
      if (remaining->files->len == 0)
        g_remove (journal_path);
      else if (removed > 0)
        ok = write_journal (remaining, game_path, journal_path, error);
    }

  if (ok)
    g_info ("Removed %u journalled files for %s", removed, source_root);

  cn_deployment_free (remaining);
  cn_deployment_free (deployment);
  g_free (staging_files);
  g_free (staging_root);
  g_free (journal_path);
  return ok;
}

gboolean
cn_deployment_undeploy (const gchar *game_path, GError **error)
{
  gchar *journal_path = cn_deploy_journal_path (game_path);
  CnDeployment *deployment = load_journal (journal_path, error);

  if (deployment == NULL)
    {
      g_free (journal_path);
      return FALSE;
    }

  gchar *staging_root = cn_deploy_staging_root (game_path);
  gchar *staging_files = g_build_filename (staging_root, "files", NULL);
  gboolean ok = TRUE;

  for (guint i = 0; i < deployment->files->len; i++)
    {
      CnDeployFile *file = g_ptr_array_index (deployment->files, i);
      gchar *target = g_build_filename (game_path, file->relative, NULL);
      gchar *staged = g_build_filename (staging_files, file->relative, NULL);

      if (file->own && path_exists_nofollow (target) &&
          g_remove (target) != 0)
        {
          g_set_error (error, G_IO_ERROR, g_io_error_from_errno (errno),
                       "Cannot remove '%s'", target);
          ok = FALSE;
        }

      if (path_exists_nofollow (staged))
        g_remove (staged);

      if (file->own)
        prune_empty_parents (target, game_path);
      prune_empty_parents (staged, staging_files);

      g_free (staged);
      g_free (target);
    }

  /* A second pass catches directories that were shared with files removed
   * later in the loop above. */
  for (guint i = 0; i < deployment->files->len; i++)
    {
      CnDeployFile *file = g_ptr_array_index (deployment->files, i);
      gchar *target = g_build_filename (game_path, file->relative, NULL);
      gchar *staged = g_build_filename (staging_files, file->relative, NULL);

      if (file->own)
        prune_empty_parents (target, game_path);
      prune_empty_parents (staged, staging_files);

      g_free (staged);
      g_free (target);
    }

  if (ok)
    {
      g_remove (journal_path);
      /* Remove a generated archive load-order file but never a custom one. */
      cn_filemap_cleanup_modlist (game_path, NULL);
    }

  if (ok && deployment->mode == CN_DEPLOY_VFS)
    {
      if (!cn_vfs_unmount (game_path, error))
        ok = FALSE;
      else
        cn_vfs_cleanup_upper (game_path);
    }

  g_free (staging_files);
  g_free (staging_root);
  g_free (journal_path);
  cn_deployment_free (deployment);

  return ok;
}
