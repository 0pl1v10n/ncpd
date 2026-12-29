#define _DEFAULT_SOURCE

#include "cn-archive.h"

#include "cn-util.h"
#include "cn-wizard.h"
#include "config.h"

#include <errno.h>
#include <fcntl.h>
#include <gio/gio.h>
#include <glib/gstdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#ifdef HAVE_LIBARCHIVE
#include <archive.h>
#include <archive_entry.h>
#endif

#define CN_ARCHIVE_MAX_ENTRIES 500000
#define CN_ARCHIVE_MAX_BYTES (200ULL * 1024ULL * 1024ULL * 1024ULL)

/* ------------------------------------------------------------------------- */
/* Paths and files                                                           */
/* ------------------------------------------------------------------------- */

static gboolean
safe_relative_path (const gchar *path)
{
  if (path == NULL || *path == '\0')
    return FALSE;

  if (g_path_is_absolute (path) || strchr (path, '\\') != NULL)
    return FALSE;

  gchar **parts = g_strsplit (path, "/", -1);
  gboolean ok = TRUE;

  for (guint i = 0; parts[i] != NULL; i++)
    {
      if (g_strcmp0 (parts[i], "..") == 0)
        {
          ok = FALSE;
          break;
        }
    }

  g_strfreev (parts);
  return ok;
}

static gchar *
normalise_relative (const gchar *path)
{
  if (path == NULL)
    return NULL;

  gchar *copy = g_strdup (path);
  g_strdelimit (copy, "\\", '/');

  const gchar *start = copy;

  while (start[0] == '.' && start[1] == '/')
    start += 2;

  if (start != copy)
    memmove (copy, start, strlen (start) + 1);

  return copy;
}

gboolean
cn_remove_tree (const gchar *path)
{
  if (path == NULL || !g_file_test (path, G_FILE_TEST_EXISTS))
    return TRUE;

  GStatBuf st;

  if (g_lstat (path, &st) != 0)
    return FALSE;

  if (!S_ISDIR (st.st_mode) || S_ISLNK (st.st_mode))
    return g_remove (path) == 0;

  GDir *dir = g_dir_open (path, 0, NULL);

  if (dir == NULL)
    return FALSE;

  gboolean ok = TRUE;
  const gchar *name;

  while ((name = g_dir_read_name (dir)) != NULL)
    {
      gchar *child = g_build_filename (path, name, NULL);

      if (!cn_remove_tree (child))
        ok = FALSE;

      g_free (child);
    }

  g_dir_close (dir);

  if (ok)
    ok = g_rmdir (path) == 0;

  return ok;
}

/* ------------------------------------------------------------------------- */
/* Extraction                                                                */
/* ------------------------------------------------------------------------- */

#ifdef HAVE_LIBARCHIVE
static gboolean
copy_archive_entry (struct archive *archive,
                    const gchar *target,
                    GError **error)
{
  gchar *parent = g_path_get_dirname (target);

  if (g_mkdir_with_parents (parent, 0755) != 0)
    {
      g_set_error (error, G_IO_ERROR, g_io_error_from_errno (errno),
                   "Cannot create '%s'", parent);
      g_free (parent);
      return FALSE;
    }

  g_free (parent);

  gint fd = g_open (target, O_WRONLY | O_CREAT | O_TRUNC, 0600);

  if (fd < 0)
    {
      g_set_error (error, G_IO_ERROR, g_io_error_from_errno (errno),
                   "Cannot create '%s'", target);
      return FALSE;
    }

  guchar buffer[64 * 1024];
  gboolean ok = TRUE;

  for (;;)
    {
      la_ssize_t read = archive_read_data (archive, buffer, sizeof (buffer));

      if (read == 0)
        break;

      if (read < 0)
        {
          g_set_error (error, G_IO_ERROR, G_IO_ERROR_FAILED,
                       "Cannot read archive entry: %s",
                       archive_error_string (archive));
          ok = FALSE;
          break;
        }

      gssize written = 0;

      while (written < read)
        {
          ssize_t chunk = write (fd, buffer + written,
                                 (size_t) (read - written));

          if (chunk < 0)
            {
              if (errno == EINTR)
                continue;

              g_set_error (error, G_IO_ERROR, g_io_error_from_errno (errno),
                           "Cannot write '%s'", target);
              ok = FALSE;
              break;
            }

          written += chunk;
        }

      if (!ok)
        break;
    }

  if (close (fd) != 0 && ok)
    {
      g_set_error (error, G_IO_ERROR, g_io_error_from_errno (errno),
                   "Cannot close '%s'", target);
      ok = FALSE;
    }

  if (!ok)
    g_remove (target);

  return ok;
}
#endif

gboolean
cn_archive_extract (const gchar *archive_path,
                    const gchar *dest,
                    GError **error)
{
#ifdef HAVE_LIBARCHIVE
  if (archive_path == NULL || dest == NULL)
    {
      g_set_error_literal (error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT,
                           "Archive path and destination are required");
      return FALSE;
    }

  if (g_mkdir_with_parents (dest, 0755) != 0)
    {
      g_set_error (error, G_IO_ERROR, g_io_error_from_errno (errno),
                   "Cannot create '%s'", dest);
      return FALSE;
    }

  struct archive *archive = archive_read_new ();
  archive_read_support_filter_all (archive);
  archive_read_support_format_all (archive);

  if (archive_read_open_filename (archive, archive_path, 64 * 1024) != ARCHIVE_OK)
    {
      g_set_error (error, G_IO_ERROR, G_IO_ERROR_FAILED,
                   "Cannot open archive '%s': %s", archive_path,
                   archive_error_string (archive));
      archive_read_free (archive);
      return FALSE;
    }

  gboolean ok = TRUE;
  guint entries = 0;
  guint64 total = 0;
  struct archive_entry *entry;

  while (ok && archive_read_next_header (archive, &entry) == ARCHIVE_OK)
    {
      const gchar *raw = archive_entry_pathname_utf8 (entry);

      if (raw == NULL)
        raw = archive_entry_pathname (entry);

      gchar *relative = normalise_relative (raw);

      if (relative == NULL || *relative == '\0' ||
          g_strcmp0 (relative, ".") == 0)
        {
          g_free (relative);
          archive_read_data_skip (archive);
          continue;
        }

      if (!safe_relative_path (relative))
        {
          g_set_error (error, G_IO_ERROR, G_IO_ERROR_PERMISSION_DENIED,
                       "Refusing unsafe archive path '%s'", relative);
          g_free (relative);
          ok = FALSE;
          break;
        }

      entries++;

      if (entries > CN_ARCHIVE_MAX_ENTRIES)
        {
          g_set_error_literal (error, G_IO_ERROR, G_IO_ERROR_FAILED,
                               "Archive has too many entries");
          g_free (relative);
          ok = FALSE;
          break;
        }

      gint64 size = archive_entry_size (entry);

      if (size > 0)
        total += (guint64) size;

      if (total > CN_ARCHIVE_MAX_BYTES)
        {
          g_set_error_literal (error, G_IO_ERROR, G_IO_ERROR_FAILED,
                               "Archive expands beyond the size limit");
          g_free (relative);
          ok = FALSE;
          break;
        }

      gchar *target = g_build_filename (dest, relative, NULL);
      mode_t type = archive_entry_filetype (entry);
      mode_t mode = archive_entry_perm (entry) & 0777;

      if (type == AE_IFDIR)
        {
          if (g_mkdir_with_parents (target, 0755) != 0)
            {
              g_set_error (error, G_IO_ERROR, g_io_error_from_errno (errno),
                           "Cannot create '%s'", target);
              ok = FALSE;
            }
        }
      else if (type == AE_IFREG)
        {
          ok = copy_archive_entry (archive, target, error);

          if (ok && mode != 0)
            g_chmod (target, mode);
        }
      else
        {
          g_set_error (error, G_IO_ERROR, G_IO_ERROR_PERMISSION_DENIED,
                       "Refusing non-regular archive entry '%s'", relative);
          ok = FALSE;
        }

      g_free (target);
      g_free (relative);
      archive_read_data_skip (archive);
    }

  if (ok)
    {
      int status = archive_read_free (archive);

      if (status != ARCHIVE_OK && error != NULL && *error == NULL)
        g_set_error_literal (error, G_IO_ERROR, G_IO_ERROR_FAILED,
                             "Archive finished with an error");
      else
        return TRUE;
    }
  else
    {
      archive_read_free (archive);
    }

  return FALSE;
#else
  (void) archive_path;
  (void) dest;
  g_set_error_literal (error, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED,
                       "Built without libarchive; archive installs are "
                       "unavailable");
  return FALSE;
#endif
}

gchar *
cn_archive_extract_temp (const gchar *archive_path, GError **error)
{
  gchar *base = g_build_filename (g_get_user_data_dir (), "ncpd", "tmp",
                                  NULL);

  if (g_mkdir_with_parents (base, 0755) != 0)
    {
      g_set_error (error, G_IO_ERROR, g_io_error_from_errno (errno),
                   "Cannot create '%s'", base);
      g_free (base);
      return NULL;
    }

  gchar *template = g_build_filename (base, "extract-XXXXXX", NULL);
  gchar *dir = g_mkdtemp (template);

  if (dir == NULL)
    {
      g_set_error (error, G_IO_ERROR, g_io_error_from_errno (errno),
                   "Cannot create a temporary directory");
      g_free (template);
      g_free (base);
      return NULL;
    }

  gchar *result = g_strdup (dir);
  g_free (template);
  g_free (base);

  if (!cn_archive_extract (archive_path, result, error))
    {
      cn_remove_tree (result);
      g_free (result);
      return NULL;
    }

  return result;
}

/* ------------------------------------------------------------------------- */
/* Layout detection                                                          */
/* ------------------------------------------------------------------------- */

static const gchar *layout_markers[] = {
  "archive",
  "r6",
  "bin",
  "red4ext",
  "mods",
  NULL,
};

static gboolean
has_layout_marker (const gchar *dir)
{
  for (guint i = 0; layout_markers[i] != NULL; i++)
    {
      gchar *path = g_build_filename (dir, layout_markers[i], NULL);
      gboolean found = g_file_test (path, G_FILE_TEST_IS_DIR);
      g_free (path);

      if (found)
        return TRUE;
    }

  return FALSE;
}

static gchar *
search_layout (const gchar *dir, guint depth)
{
  if (depth > 3)
    return NULL;

  if (has_layout_marker (dir))
    return g_strdup (dir);

  gchar *gamedata = g_build_filename (dir, "gamedata", NULL);

  if (g_file_test (gamedata, G_FILE_TEST_IS_DIR))
    {
      if (has_layout_marker (gamedata))
        return gamedata;

      gchar *nested = search_layout (gamedata, depth + 1);

      if (nested != NULL)
        {
          g_free (gamedata);
          return nested;
        }
    }

  g_free (gamedata);

  GDir *children = g_dir_open (dir, 0, NULL);

  if (children == NULL)
    return NULL;

  const gchar *name;
  gchar *result = NULL;

  while (result == NULL && (name = g_dir_read_name (children)) != NULL)
    {
      gchar *child = g_build_filename (dir, name, NULL);

      if (g_file_test (child, G_FILE_TEST_IS_DIR))
        result = search_layout (child, depth + 1);

      g_free (child);
    }

  g_dir_close (children);
  return result;
}

gchar *
cn_archive_detect_root (const gchar *root)
{
  if (root == NULL)
    return NULL;

  return search_layout (root, 0);
}

/* ------------------------------------------------------------------------- */
/* Install                                                                   */
/* ------------------------------------------------------------------------- */

gboolean
cn_archive_install_ex (const gchar *archive,
                       const gchar *mods_root,
                       const CnArchiveIdentity *identity,
                       gboolean replace_existing,
                       gchar **installed_path,
                       GError **error)
{
  if (archive == NULL || mods_root == NULL || identity == NULL)
    {
      g_set_error_literal (error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT,
                           "Archive, mods folder and identity are required");
      return FALSE;
    }

  CnWizard *wizard = cn_wizard_new (archive, error);

  if (wizard == NULL)
    return FALSE;

  GPtrArray *paths = NULL;
  gboolean ok = cn_wizard_install (wizard, mods_root, identity,
                                   replace_existing,
                                   installed_path != NULL ? &paths : NULL,
                                   error);

  if (ok && installed_path != NULL)
    {
      if (paths != NULL && paths->len > 0)
        *installed_path = g_strdup (g_ptr_array_index (paths, 0));
      else
        *installed_path = NULL;
    }

  if (paths != NULL)
    g_ptr_array_unref (paths);

  cn_wizard_free (wizard);
  return ok;
}

gboolean
cn_archive_install (const gchar *archive,
                    const gchar *mods_root,
                    const CnArchiveIdentity *identity,
                    gchar **installed_path,
                    GError **error)
{
  return cn_archive_install_ex (archive, mods_root, identity, FALSE,
                                installed_path, error);
}
