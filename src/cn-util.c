#define _DEFAULT_SOURCE

#include "cn-util.h"

#include "cn-legacy.h"

#include <errno.h>
#include <gio/gio.h>
#include <glib/gstdio.h>
#include <sys/stat.h>
#include <string.h>
#include <unistd.h>

const gchar *
cn_env_override (const gchar *suffix)
{
  if (suffix == NULL)
    return NULL;

  gchar *primary = g_strconcat ("NCPD_", suffix, NULL);
  const gchar *value = g_getenv (primary);
  g_free (primary);

  if (value != NULL && *value != '\0')
    return value;

  gchar *legacy = cn_legacy_env_name (suffix);
  value = g_getenv (legacy);
  g_free (legacy);

  return value != NULL && *value != '\0' ? value : NULL;
}

GHashTable *
cn_parse_ini_file (const char *path)
{
  gchar *contents = NULL;

  if (!g_file_get_contents (path, &contents, NULL, NULL))
    return NULL;

  GHashTable *map = g_hash_table_new_full (g_str_hash, g_str_equal,
                                           g_free, g_free);
  gchar **lines = g_strsplit (contents, "\n", -1);

  for (guint i = 0; lines[i] != NULL; i++)
    {
      gchar *line = g_strstrip (lines[i]);

      if (*line == '\0' || *line == '#' || *line == ';' || *line == '[')
        continue;

      gchar *eq = strchr (line, '=');
      if (eq == NULL)
        continue;

      *eq = '\0';

      gchar *key = g_strstrip (line);
      gchar *value = g_strstrip (eq + 1);

      if (*key != '\0')
        g_hash_table_replace (map, g_strdup (key), g_strdup (value));
    }

  g_strfreev (lines);
  g_free (contents);

  return map;
}

guint64
cn_dir_size (const char *path)
{
  GDir *dir = g_dir_open (path, 0, NULL);
  if (dir == NULL)
    return 0;

  guint64 total = 0;
  const gchar *name;

  while ((name = g_dir_read_name (dir)) != NULL)
    {
      gchar *child = g_build_filename (path, name, NULL);
      GStatBuf st;

      if (g_stat (child, &st) == 0)
        {
          if (S_ISDIR (st.st_mode))
            total += cn_dir_size (child);
          else if (S_ISREG (st.st_mode))
            total += (guint64) st.st_size;
        }

      g_free (child);
    }

  g_dir_close (dir);
  return total;
}

gchar *
cn_sha256_file (const char *path)
{
  GFile *file = g_file_new_for_path (path);
  GFileInputStream *stream = g_file_read (file, NULL, NULL);

  g_object_unref (file);

  if (stream == NULL)
    return NULL;

  GChecksum *checksum = g_checksum_new (G_CHECKSUM_SHA256);
  guint8 buffer[65536];
  gssize read;

  while ((read = g_input_stream_read (G_INPUT_STREAM (stream), buffer,
                                      sizeof buffer, NULL, NULL)) > 0)
    g_checksum_update (checksum, buffer, (gsize) read);

  g_input_stream_close (G_INPUT_STREAM (stream), NULL, NULL);
  g_object_unref (stream);

  gchar *result = g_strdup (g_checksum_get_string (checksum));
  g_checksum_free (checksum);

  return result;
}

static void
collect_files (const gchar *root, GPtrArray *files)
{
  GDir *dir = g_dir_open (root, 0, NULL);
  if (dir == NULL)
    return;

  const gchar *name;

  while ((name = g_dir_read_name (dir)) != NULL)
    {
      gchar *child = g_build_filename (root, name, NULL);
      GStatBuf st;

      if (g_stat (child, &st) != 0)
        {
          g_free (child);
          continue;
        }

      if (S_ISDIR (st.st_mode))
        {
          collect_files (child, files);
          g_free (child);
        }
      else if (S_ISREG (st.st_mode))
        {
          /* Ownership moves to the array. */
          g_ptr_array_add (files, child);
        }
      else
        {
          g_free (child);
        }
    }

  g_dir_close (dir);
}

static gint
str_ptr_compare (gconstpointer a, gconstpointer b)
{
  return g_strcmp0 (*(const gchar * const *) a, *(const gchar * const *) b);
}

gchar *
cn_sha256_dir (const char *path)
{
  GPtrArray *files = g_ptr_array_new_with_free_func (g_free);
  collect_files (path, files);

  if (files->len == 0)
    {
      g_ptr_array_free (files, TRUE);
      return NULL;
    }

  g_ptr_array_sort (files, str_ptr_compare);

  GChecksum *checksum = g_checksum_new (G_CHECKSUM_SHA256);

  for (guint i = 0; i < files->len; i++)
    {
      const gchar *file = g_ptr_array_index (files, i);
      const gchar *relative = file + strlen (path);
      while (*relative == '/')
        relative++;

      gchar *file_hash = cn_sha256_file (file);

      g_checksum_update (checksum, (const guchar *) relative, strlen (relative));
      g_checksum_update (checksum, (const guchar *) "\0", 1);

      if (file_hash != NULL)
        {
          g_checksum_update (checksum, (const guchar *) file_hash,
                             strlen (file_hash));
          g_free (file_hash);
        }

      g_checksum_update (checksum, (const guchar *) "\n", 1);
    }

  gchar *result = g_strdup (g_checksum_get_string (checksum));
  g_checksum_free (checksum);
  g_ptr_array_free (files, TRUE);

  return result;
}

gchar *
cn_data_dir (void)
{
  const gchar *override = cn_env_override ("DATA_DIR");

  if (override != NULL && *override != '\0')
    return g_strdup (override);

  return g_build_filename (g_get_user_data_dir (), "ncpd", NULL);
}

gchar *
cn_data_subdir (const gchar *subdir)
{
  gchar *root = cn_data_dir ();

  if (subdir == NULL || *subdir == '\0')
    return root;

  gchar *path = g_build_filename (root, subdir, NULL);
  g_free (root);
  return path;
}

gboolean
cn_write_file_atomic (const gchar *path,
                      const gchar *data,
                      gsize length,
                      GError **error)
{
  if (path == NULL || data == NULL)
    {
      g_set_error_literal (error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT,
                           "Path and data are required");
      return FALSE;
    }

  gchar *directory = g_path_get_dirname (path);

  if (g_mkdir_with_parents (directory, 0755) != 0)
    {
      g_set_error (error, G_IO_ERROR, g_io_error_from_errno (errno),
                   "Cannot create '%s'", directory);
      g_free (directory);
      return FALSE;
    }

  gchar *template = g_build_filename (directory, ".ncpd-tmp-XXXXXX", NULL);
  int fd = g_mkstemp (template);

  if (fd < 0)
    {
      g_set_error (error, G_IO_ERROR, g_io_error_from_errno (errno),
                   "Cannot create a temporary file in '%s'", directory);
      g_free (template);
      g_free (directory);
      return FALSE;
    }

  gboolean ok = TRUE;
  gsize written = 0;

  while (written < length)
    {
      gssize rc = write (fd, data + written, length - written);

      if (rc < 0)
        {
          if (errno == EINTR)
            continue;

          g_set_error (error, G_IO_ERROR, g_io_error_from_errno (errno),
                       "Cannot write '%s'", path);
          ok = FALSE;
          break;
        }

      written += (gsize) rc;
    }

  if (ok && fsync (fd) != 0)
    {
      g_set_error (error, G_IO_ERROR, g_io_error_from_errno (errno),
                   "Cannot sync '%s'", path);
      ok = FALSE;
    }

  if (close (fd) != 0 && ok)
    {
      g_set_error (error, G_IO_ERROR, g_io_error_from_errno (errno),
                   "Cannot close '%s'", path);
      ok = FALSE;
    }

  if (ok && g_rename (template, path) != 0)
    {
      g_set_error (error, G_IO_ERROR, g_io_error_from_errno (errno),
                   "Cannot replace '%s'", path);
      ok = FALSE;
    }

  if (!ok)
    g_unlink (template);

  g_free (template);
  g_free (directory);
  return ok;
}

static gboolean
copy_tree_internal (const gchar *source,
                    const gchar *dest,
                    GError **error)
{
  GStatBuf st;

  if (g_lstat (source, &st) != 0)
    {
      g_set_error (error, G_IO_ERROR, g_io_error_from_errno (errno),
                   "Cannot stat '%s'", source);
      return FALSE;
    }

  if (S_ISLNK (st.st_mode))
    {
      gchar *target = g_file_read_link (source, error);

      if (target == NULL)
        return FALSE;

      gchar *parent = g_path_get_dirname (dest);
      gboolean ok = g_mkdir_with_parents (parent, 0755) == 0;

      if (!ok)
        g_set_error (error, G_IO_ERROR, g_io_error_from_errno (errno),
                     "Cannot create '%s'", parent);

      g_free (parent);

      if (ok && symlink (target, dest) != 0)
        {
          g_set_error (error, G_IO_ERROR, g_io_error_from_errno (errno),
                       "Cannot create symlink '%s'", dest);
          ok = FALSE;
        }

      g_free (target);
      return ok;
    }

  if (S_ISDIR (st.st_mode))
    {
      if (g_mkdir_with_parents (dest, 0755) != 0)
        {
          g_set_error (error, G_IO_ERROR, g_io_error_from_errno (errno),
                       "Cannot create directory '%s'", dest);
          return FALSE;
        }

      GDir *dir = g_dir_open (source, 0, error);

      if (dir == NULL)
        return FALSE;

      gboolean ok = TRUE;
      const gchar *name;

      while (ok && (name = g_dir_read_name (dir)) != NULL)
        {
          gchar *child_source = g_build_filename (source, name, NULL);
          gchar *child_dest = g_build_filename (dest, name, NULL);

          ok = copy_tree_internal (child_source, child_dest, error);
          g_free (child_source);
          g_free (child_dest);
        }

      g_dir_close (dir);
      return ok;
    }

  if (!S_ISREG (st.st_mode))
    return TRUE;

  gchar *parent = g_path_get_dirname (dest);

  if (g_mkdir_with_parents (parent, 0755) != 0)
    {
      g_set_error (error, G_IO_ERROR, g_io_error_from_errno (errno),
                   "Cannot create directory '%s'", parent);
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

  if (ok)
    g_chmod (dest, st.st_mode & 0777);

  return ok;
}

gboolean
cn_copy_tree (const gchar *source,
              const gchar *dest,
              GError **error)
{
  if (source == NULL || dest == NULL || *source == '\0' || *dest == '\0')
    {
      g_set_error_literal (error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT,
                           "Source and destination are required");
      return FALSE;
    }

  return copy_tree_internal (source, dest, error);
}
