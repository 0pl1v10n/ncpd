#define _GNU_SOURCE
#define _DEFAULT_SOURCE

#include "cn-vfs.h"

#include "cn-deploy.h"
#include "cn-util.h"
#include "config.h"

#include <errno.h>
#include <dirent.h>
#include <fcntl.h>
#include <glib/gstdio.h>
#include <json-glib/json-glib.h>
#include <signal.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#ifdef HAVE_FUSE3
#define FUSE_USE_VERSION 34
#include <fuse3/fuse.h>
#endif

void
cn_vfs_mount_free (CnVfsMount *mount)
{
  if (mount == NULL)
    return;

  g_free (mount->mount_point);
  g_free (mount->upper_dir);
  g_free (mount->work_dir);
  g_free (mount);
}

static gchar *
vfs_root (const gchar *game_path)
{
  gchar *staging = cn_deploy_staging_root (game_path);

  if (staging == NULL)
    return NULL;

  gchar *root = g_build_filename (staging, "vfs", NULL);
  g_free (staging);
  return root;
}

gchar *
cn_vfs_upper_dir (const gchar *game_path)
{
  gchar *root = vfs_root (game_path);

  if (root == NULL)
    return NULL;

  gchar *path = g_build_filename (root, "upper", NULL);
  g_free (root);
  return path;
}

gchar *
cn_vfs_work_dir (const gchar *game_path)
{
  gchar *root = vfs_root (game_path);

  if (root == NULL)
    return NULL;

  gchar *path = g_build_filename (root, "work", NULL);
  g_free (root);
  return path;
}

gchar *
cn_vfs_mount_info_path (const gchar *game_path)
{
  gchar *root = vfs_root (game_path);

  if (root == NULL)
    return NULL;

  gchar *path = g_build_filename (root, "mount.json", NULL);
  g_free (root);
  return path;
}

gboolean
cn_vfs_available (gchar **reason_out)
{
  if (reason_out != NULL)
    *reason_out = NULL;

#ifndef HAVE_FUSE3
  if (reason_out != NULL)
    *reason_out = g_strdup ("built without libfuse3");

  return FALSE;
#else
  if (!g_file_test ("/dev/fuse", G_FILE_TEST_EXISTS))
    {
      if (reason_out != NULL)
        *reason_out = g_strdup ("/dev/fuse is not available");

      return FALSE;
    }

  gchar *fusermount = g_find_program_in_path ("fusermount3");

  if (fusermount == NULL)
    fusermount = g_find_program_in_path ("fusermount");

  if (fusermount == NULL)
    {
      if (reason_out != NULL)
        *reason_out = g_strdup ("fusermount3 is not on PATH");

      return FALSE;
    }

  g_free (fusermount);
  return TRUE;
#endif
}

static gchar *
unescape_mount_field (const gchar *field)
{
  /* /proc/mounts escapes spaces as \040 (and a few other octal escapes). */
  GString *out = g_string_new (NULL);

  for (const gchar *p = field; *p != '\0'; p++)
    {
      if (*p == '\\' && g_ascii_isdigit (p[1]) && g_ascii_isdigit (p[2]) &&
          g_ascii_isdigit (p[3]))
        {
          gchar *end = NULL;
          long value = strtol (p + 1, &end, 8);

          if (end == p + 4 && value >= 0 && value < 256)
            {
              g_string_append_c (out, (gchar) value);
              p += 3;
              continue;
            }
        }

      g_string_append_c (out, *p);
    }

  return g_string_free (out, FALSE);
}

gboolean
cn_vfs_is_mounted (const gchar *game_path)
{
  if (game_path == NULL)
    return FALSE;

  gchar *canonical = g_canonicalize_filename (game_path, NULL);
  gchar *contents = NULL;

  if (!g_file_get_contents ("/proc/mounts", &contents, NULL, NULL))
    {
      g_free (canonical);
      return FALSE;
    }

  gboolean mounted = FALSE;
  gchar **lines = g_strsplit (contents, "\n", -1);

  for (guint i = 0; lines[i] != NULL && !mounted; i++)
    {
      gchar **fields = g_strsplit (lines[i], " ", -1);

      if (fields[0] != NULL && fields[1] != NULL && fields[2] != NULL)
        {
          gchar *mount_point = unescape_mount_field (fields[1]);

          if (g_strcmp0 (mount_point, canonical) == 0 &&
              strstr (fields[2], "fuse") != NULL)
            mounted = TRUE;

          g_free (mount_point);
        }

      g_strfreev (fields);
    }

  g_strfreev (lines);
  g_free (contents);
  g_free (canonical);
  return mounted;
}

static gboolean
write_mount_info (const gchar *game_path, gint64 pid, GError **error)
{
  gchar *info_path = cn_vfs_mount_info_path (game_path);
  gchar *upper = cn_vfs_upper_dir (game_path);
  gchar *work = cn_vfs_work_dir (game_path);
  JsonBuilder *builder = json_builder_new ();

  json_builder_begin_object (builder);
  json_builder_set_member_name (builder, "pid");
  json_builder_add_int_value (builder, pid);
  json_builder_set_member_name (builder, "mount_point");
  json_builder_add_string_value (builder, game_path);
  json_builder_set_member_name (builder, "upper_dir");
  json_builder_add_string_value (builder, upper);
  json_builder_set_member_name (builder, "work_dir");
  json_builder_add_string_value (builder, work);
  json_builder_set_member_name (builder, "started_at");
  json_builder_add_int_value (builder,
                              (gint64) g_get_real_time () / 1000000);
  json_builder_end_object (builder);

  JsonNode *root = json_builder_get_root (builder);
  JsonGenerator *generator = json_generator_new ();
  json_generator_set_root (generator, root);
  json_generator_set_pretty (generator, TRUE);

  gsize length = 0;
  gchar *text = json_generator_to_data (generator, &length);
  gboolean ok = text != NULL &&
                cn_write_file_atomic (info_path, text, length, error);

  g_free (text);
  g_free (upper);
  g_free (work);
  g_free (info_path);
  g_object_unref (generator);
  json_node_free (root);
  g_object_unref (builder);
  return ok;
}

static gint64
read_mount_pid (const gchar *game_path)
{
  gchar *info_path = cn_vfs_mount_info_path (game_path);
  JsonParser *parser = json_parser_new ();
  gint64 pid = 0;

  if (json_parser_load_from_file (parser, info_path, NULL))
    {
      JsonNode *root = json_parser_get_root (parser);

      if (root != NULL && JSON_NODE_HOLDS_OBJECT (root))
        {
          JsonNode *node = json_object_get_member (json_node_get_object (root),
                                                   "pid");

          if (node != NULL && JSON_NODE_HOLDS_VALUE (node) &&
              json_node_get_value_type (node) == G_TYPE_INT64)
            pid = json_node_get_int (node);
        }
    }

  g_object_unref (parser);
  g_free (info_path);
  return pid;
}

static CnVfsMount *
mount_info_new (const gchar *game_path, gint64 pid)
{
  CnVfsMount *mount = g_new0 (CnVfsMount, 1);
  mount->mount_point = g_strdup (game_path);
  mount->upper_dir = cn_vfs_upper_dir (game_path);
  mount->work_dir = cn_vfs_work_dir (game_path);
  mount->pid = pid;
  return mount;
}

gboolean
cn_vfs_mount_if_needed (const gchar *game_path,
                        CnVfsMount **mount_out,
                        GError **error)
{
  if (mount_out != NULL)
    *mount_out = NULL;

  if (game_path == NULL || !g_file_test (game_path, G_FILE_TEST_IS_DIR))
    {
      g_set_error_literal (error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT,
                           "A game directory is required to mount the overlay");
      return FALSE;
    }

  gchar *reason = NULL;

  if (!cn_vfs_available (&reason))
    {
      g_set_error (error, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED,
                   "VFS overlay unavailable: %s",
                   reason != NULL ? reason : "unknown reason");
      g_free (reason);
      return FALSE;
    }

  if (cn_vfs_is_mounted (game_path))
    {
      if (mount_out != NULL)
        *mount_out = mount_info_new (game_path,
                                     read_mount_pid (game_path));

      return TRUE;
    }

  gchar *upper = cn_vfs_upper_dir (game_path);
  gchar *work = cn_vfs_work_dir (game_path);

  if (g_mkdir_with_parents (upper, 0755) != 0 ||
      g_mkdir_with_parents (work, 0755) != 0)
    {
      g_set_error (error, G_IO_ERROR, g_io_error_from_errno (errno),
                   "Cannot create the VFS overlay directories");
      g_free (upper);
      g_free (work);
      return FALSE;
    }

  gchar *executable = g_file_read_link ("/proc/self/exe", NULL);

  if (executable == NULL)
    executable = g_find_program_in_path ("ncpd");

  if (executable == NULL)
    {
      g_set_error_literal (error, G_IO_ERROR, G_IO_ERROR_NOT_FOUND,
                           "Cannot locate the NCPD executable for the VFS daemon");
      g_free (upper);
      g_free (work);
      return FALSE;
    }

  gchar *canonical_game = g_canonicalize_filename (game_path, NULL);
  gchar *argv[] = { executable, "--vfs-daemon", canonical_game, upper, work,
                    NULL };
  GPid pid = 0;
  GError *spawn_error = NULL;

  if (!g_spawn_async (NULL, argv, NULL,
                      G_SPAWN_DO_NOT_REAP_CHILD | G_SPAWN_STDOUT_TO_DEV_NULL |
                      G_SPAWN_STDERR_TO_DEV_NULL,
                      NULL, NULL, &pid, &spawn_error))
    {
      g_propagate_error (error, spawn_error);
      g_free (canonical_game);
      g_free (executable);
      g_free (upper);
      g_free (work);
      return FALSE;
    }

  gboolean mounted = FALSE;

  for (guint i = 0; i < 100 && !mounted; i++)
    {
      mounted = cn_vfs_is_mounted (game_path);

      if (!mounted && pid > 0 && kill (pid, 0) != 0)
        break;

      if (!mounted)
        g_usleep (50000);
    }

  if (!mounted)
    {
      if (pid > 0)
        {
          kill (pid, SIGKILL);
          waitpid (pid, NULL, 0);
        }

      g_set_error (error, G_IO_ERROR, G_IO_ERROR_FAILED,
                   "The VFS overlay daemon did not mount '%s'", game_path);
      g_free (canonical_game);
      g_free (executable);
      g_free (upper);
      g_free (work);
      return FALSE;
    }

  if (!write_mount_info (game_path, (gint64) pid, error))
    {
      kill (pid, SIGKILL);
      waitpid (pid, NULL, 0);
      g_free (canonical_game);
      g_free (executable);
      g_free (upper);
      g_free (work);
      return FALSE;
    }

  g_info ("VFS overlay mounted on %s (daemon pid %d)", game_path, (int) pid);

  if (mount_out != NULL)
    *mount_out = mount_info_new (game_path, (gint64) pid);

  g_free (canonical_game);
  g_free (executable);
  g_free (upper);
  g_free (work);
  return TRUE;
}

gboolean
cn_vfs_unmount (const gchar *game_path, GError **error)
{
  if (game_path == NULL)
    {
      g_set_error_literal (error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT,
                           "A game path is required");
      return FALSE;
    }

  if (!cn_vfs_is_mounted (game_path))
    {
      gchar *info_path = cn_vfs_mount_info_path (game_path);
      g_remove (info_path);
      g_free (info_path);
      return TRUE;
    }

  gint64 pid = read_mount_pid (game_path);
  gchar *canonical_game = g_canonicalize_filename (game_path, NULL);
  gchar *fusermount = g_find_program_in_path ("fusermount3");

  if (fusermount == NULL)
    fusermount = g_find_program_in_path ("fusermount");

  gboolean ok = TRUE;

  if (fusermount != NULL)
    {
      gchar *argv[] = { fusermount, "-u", canonical_game, NULL };
      gint exit_status = 0;
      GError *run_error = NULL;

      ok = g_spawn_sync (NULL, argv, NULL, G_SPAWN_SEARCH_PATH, NULL, NULL,
                         NULL, NULL, &exit_status, &run_error);

      if (!ok)
        {
          g_propagate_error (error, run_error);
        }
      else if (!WIFEXITED (exit_status) || WEXITSTATUS (exit_status) != 0)
        {
          g_set_error (error, G_IO_ERROR, G_IO_ERROR_FAILED,
                       "fusermount failed to unmount '%s'", game_path);
          ok = FALSE;
        }
    }
  else
    {
      g_set_error_literal (error, G_IO_ERROR, G_IO_ERROR_NOT_FOUND,
                           "fusermount3 is not available to unmount the overlay");
      ok = FALSE;
    }

  if (pid > 0)
    {
      /* The daemon should exit once unmounted; reap it if it is our child. */
      for (guint i = 0; i < 40; i++)
        {
          int status = 0;
          pid_t waited = waitpid ((pid_t) pid, &status, WNOHANG);

          if (waited == (pid_t) pid || waited < 0)
            break;

          if (kill ((pid_t) pid, 0) != 0)
            break;

          g_usleep (50000);
        }

      if (kill ((pid_t) pid, 0) == 0)
        {
          kill ((pid_t) pid, SIGTERM);
          g_usleep (100000);

          if (kill ((pid_t) pid, 0) == 0)
            kill ((pid_t) pid, SIGKILL);

          int status = 0;
          waitpid ((pid_t) pid, &status, WNOHANG);
        }
    }

  if (ok && !cn_vfs_is_mounted (game_path))
    {
      gchar *info_path = cn_vfs_mount_info_path (game_path);
      g_remove (info_path);
      g_free (info_path);
      g_info ("VFS overlay unmounted from %s", game_path);
    }
  else if (ok)
    {
      g_set_error (error, G_IO_ERROR, G_IO_ERROR_FAILED,
                   "VFS overlay is still mounted on '%s'", game_path);
      ok = FALSE;
    }

  g_free (fusermount);
  g_free (canonical_game);
  return ok;
}

static void
cleanup_upper_tree (const gchar *dir)
{
  GDir *handle = g_dir_open (dir, 0, NULL);

  if (handle == NULL)
    return;

  const gchar *name;

  while ((name = g_dir_read_name (handle)) != NULL)
    {
      if (g_strcmp0 (name, ".") == 0 || g_strcmp0 (name, "..") == 0)
        continue;

      gchar *path = g_build_filename (dir, name, NULL);

      if (g_str_has_prefix (name, ".wh."))
        {
          /* Whiteout files are overlay bookkeeping, not game content. */
          if (!g_file_test (path, G_FILE_TEST_IS_DIR))
            g_remove (path);
        }
      else if (g_file_test (path, G_FILE_TEST_IS_DIR))
        {
          cleanup_upper_tree (path);
          g_rmdir (path);
        }

      g_free (path);
    }

  g_dir_close (handle);
}

void
cn_vfs_cleanup_upper (const gchar *game_path)
{
  gchar *upper = cn_vfs_upper_dir (game_path);

  if (upper != NULL)
    cleanup_upper_tree (upper);

  g_free (upper);
}

/* ------------------------------------------------------------------------- */
/* FUSE daemon                                                               */
/* ------------------------------------------------------------------------- */

#ifdef HAVE_FUSE3
typedef struct
{
  int lower_fd;
  int upper_fd;
  gchar *upper_root;
} VfsPrivate;

static const gchar *
relative_of (const gchar *path, gchar *buffer, gsize buffer_size)
{
  /* FUSE paths are absolute below the mountpoint; work with the relative
   * form everywhere else ("" means the root). */
  if (path == NULL || path[0] == '\0' || g_strcmp0 (path, "/") == 0)
    {
      buffer[0] = '\0';
      return buffer;
    }

  g_strlcpy (buffer, path[0] == '/' ? path + 1 : path, buffer_size);
  return buffer;
}

/* The upper layer is always accessed through the pinned upper_fd, never by
 * host path: when the staging area lives inside the game directory, host
 * paths would recurse into this very mount. */

static gchar *
whiteout_relative_for (const gchar *relative)
{
  gchar *dir = g_path_get_dirname (relative);
  gchar *base = g_path_get_basename (relative);
  gchar *whiteout_name = g_strconcat (".wh.", base, NULL);
  gchar *result = NULL;

  if (g_strcmp0 (dir, ".") == 0)
    result = g_strdup (whiteout_name);
  else
    result = g_build_filename (dir, whiteout_name, NULL);

  g_free (dir);
  g_free (base);
  g_free (whiteout_name);
  return result;
}

static gboolean
upper_stat (VfsPrivate *priv, const gchar *relative, struct stat *st)
{
  const gchar *rel = relative != NULL ? relative : "";

  if (*rel == '\0')
    return fstat (priv->upper_fd, st) == 0;

  return fstatat (priv->upper_fd, rel, st, AT_SYMLINK_NOFOLLOW) == 0;
}

/* Host paths for upper-layer entries, resolved through the pinned upper
 * dirfd (/proc/self/fd/<fd>/...) so they can never recurse into the mount
 * even when the staging area lives inside the game directory. */
static gchar *
upper_root_path (VfsPrivate *priv)
{
  return g_strdup_printf ("/proc/self/fd/%d", priv->upper_fd);
}

static gchar *
upper_path_for (VfsPrivate *priv, const gchar *relative)
{
  gchar *root = upper_root_path (priv);

  if (relative == NULL || *relative == '\0')
    return root;

  gchar *path = g_build_filename (root, relative, NULL);
  g_free (root);
  return path;
}

static gchar *
whiteout_path_for (VfsPrivate *priv, const gchar *relative)
{
  gchar *whiteout_rel = whiteout_relative_for (relative);
  gchar *path = upper_path_for (priv, whiteout_rel);
  g_free (whiteout_rel);
  return path;
}

static gboolean
has_whiteout (VfsPrivate *priv, const gchar *relative)
{
  if (relative == NULL || *relative == '\0')
    return FALSE;

  gchar *whiteout = whiteout_relative_for (relative);
  struct stat st;
  gboolean exists = fstatat (priv->upper_fd, whiteout, &st, 0) == 0;
  g_free (whiteout);
  return exists;
}

/* Open (creating as needed) the upper parent directory of @relative.
 * Returns a dirfd the caller closes and the final component in @base_out. */
static int
open_upper_parent (VfsPrivate *priv, const gchar *relative, gchar **base_out)
{
  gchar *dir = g_path_get_dirname (relative);
  gchar *base = g_path_get_basename (relative);
  int fd = dup (priv->upper_fd);

  if (fd < 0)
    {
      g_free (dir);
      g_free (base);
      return -1;
    }

  if (g_strcmp0 (dir, ".") != 0)
    {
      gchar **parts = g_strsplit (dir, "/", -1);

      for (guint i = 0; parts[i] != NULL && fd >= 0; i++)
        {
          if (*parts[i] == '\0')
            continue;

          if (mkdirat (fd, parts[i], 0755) != 0 && errno != EEXIST)
            {
              close (fd);
              fd = -1;
              break;
            }

          int next = openat (fd, parts[i], O_RDONLY | O_DIRECTORY);
          close (fd);
          fd = next;
        }

      g_strfreev (parts);
    }

  g_free (dir);

  if (fd < 0)
    {
      g_free (base);
      return -1;
    }

  *base_out = base;
  return fd;
}

static gboolean
is_whiteout_name (const gchar *relative)
{
  const gchar *slash = strrchr (relative, '/');
  const gchar *base = slash != NULL ? slash + 1 : relative;
  return g_str_has_prefix (base, ".wh.");
}

static void
fill_stat (struct stat *target, const struct stat *source)
{
  memset (target, 0, sizeof (*target));
  target->st_dev = source->st_dev;
  target->st_ino = source->st_ino;
  target->st_mode = source->st_mode;
  target->st_nlink = source->st_nlink;
  target->st_uid = source->st_uid;
  target->st_gid = source->st_gid;
  target->st_rdev = source->st_rdev;
  target->st_size = source->st_size;
  target->st_blksize = source->st_blksize;
  target->st_blocks = source->st_blocks;
  target->st_atime = source->st_atime;
  target->st_mtime = source->st_mtime;
  target->st_ctime = source->st_ctime;
  target->st_atim = source->st_atim;
  target->st_mtim = source->st_mtim;
  target->st_ctim = source->st_ctim;
}

static gboolean
ensure_upper_parents (VfsPrivate *priv, const gchar *relative)
{
  gchar *base = NULL;
  int fd = open_upper_parent (priv, relative, &base);

  if (fd < 0)
    return FALSE;

  close (fd);
  g_free (base);
  return TRUE;
}

static gboolean
copy_up (VfsPrivate *priv, const gchar *relative)
{
  struct stat existing;

  if (upper_stat (priv, relative, &existing))
    return TRUE;

  struct stat st;

  if (fstatat (priv->lower_fd, relative, &st, AT_SYMLINK_NOFOLLOW) != 0)
    return FALSE;

  gchar *base = NULL;
  int parent_fd = open_upper_parent (priv, relative, &base);

  if (parent_fd < 0)
    return FALSE;

  gboolean ok = FALSE;

  if (S_ISDIR (st.st_mode))
    {
      ok = mkdirat (parent_fd, base, 0755) == 0 || errno == EEXIST;
    }
  else if (S_ISLNK (st.st_mode))
    {
      gchar buffer[4096];
      ssize_t length = readlinkat (priv->lower_fd, relative, buffer,
                                   sizeof (buffer) - 1);

      if (length >= 0)
        {
          buffer[length] = '\0';
          ok = symlinkat (buffer, parent_fd, base) == 0;
        }
    }
  else if (S_ISREG (st.st_mode))
    {
      int source_fd = openat (priv->lower_fd, relative, O_RDONLY);

      if (source_fd >= 0)
        {
          int dest_fd = openat (parent_fd, base,
                                O_WRONLY | O_CREAT | O_TRUNC, st.st_mode);

          if (dest_fd >= 0)
            {
              char chunk[65536];
              ssize_t read_count;

              ok = TRUE;

              while ((read_count = read (source_fd, chunk, sizeof (chunk))) > 0)
                {
                  ssize_t written = 0;

                  while (written < read_count)
                    {
                      ssize_t rc = write (dest_fd, chunk + written,
                                          (gsize) (read_count - written));

                      if (rc <= 0)
                        {
                          ok = FALSE;
                          break;
                        }

                      written += rc;
                    }

                  if (!ok)
                    break;
                }

              if (read_count < 0)
                ok = FALSE;

              close (dest_fd);
            }

          close (source_fd);
        }
    }

  g_free (base);
  close (parent_fd);
  return ok;
}

static int
copy_up_path (const gchar *path)
{
  VfsPrivate *priv = (VfsPrivate *) fuse_get_context ()->private_data;
  gchar buffer[4096];
  const gchar *relative = relative_of (path, buffer, sizeof (buffer));

  return copy_up (priv, relative) ? 0 : -errno;
}

static int
vfs_getattr (const gchar *path, struct stat *stbuf, struct fuse_file_info *fi)
{
  (void) fi;
  VfsPrivate *priv = (VfsPrivate *) fuse_get_context ()->private_data;
  gchar buffer[4096];
  const gchar *relative = relative_of (path, buffer, sizeof (buffer));

  if (is_whiteout_name (relative))
    return -ENOENT;

  gchar *upper = upper_path_for (priv, relative);
  struct stat st;

  if (lstat (upper, &st) == 0)
    {
      fill_stat (stbuf, &st);
      g_free (upper);
      return 0;
    }

  g_free (upper);

  if (*relative != '\0' && has_whiteout (priv, relative))
    return -ENOENT;

  if (*relative == '\0')
    {
      if (fstat (priv->lower_fd, &st) == 0)
        {
          fill_stat (stbuf, &st);
          return 0;
        }

      return -errno;
    }

  if (fstatat (priv->lower_fd, relative, &st, AT_SYMLINK_NOFOLLOW) == 0)
    {
      fill_stat (stbuf, &st);
      return 0;
    }

  return -errno;
}

static int
vfs_access (const gchar *path, int mask)
{
  (void) mask;
  struct stat st;

  return vfs_getattr (path, &st, NULL) == 0 ? 0 : -ENOENT;
}

static int
vfs_readlink (const gchar *path, char *buf, size_t size)
{
  VfsPrivate *priv = (VfsPrivate *) fuse_get_context ()->private_data;
  gchar buffer[4096];
  const gchar *relative = relative_of (path, buffer, sizeof (buffer));
  gchar *upper = upper_path_for (priv, relative);
  ssize_t length = -1;

  if (g_file_test (upper, G_FILE_TEST_EXISTS))
    length = readlink (upper, buf, size - 1);
  else
    length = readlinkat (priv->lower_fd, relative, buf, size - 1);

  g_free (upper);

  if (length < 0)
    return -errno;

  buf[length] = '\0';
  return 0;
}

static int
vfs_readdir (const gchar *path,
             void *buf,
             fuse_fill_dir_t filler,
             off_t offset,
             struct fuse_file_info *fi,
             enum fuse_readdir_flags flags)
{
  (void) offset;
  (void) fi;
  (void) flags;
  VfsPrivate *priv = (VfsPrivate *) fuse_get_context ()->private_data;
  gchar buffer[4096];
  const gchar *relative = relative_of (path, buffer, sizeof (buffer));
  GHashTable *seen = g_hash_table_new_full (g_str_hash, g_str_equal, g_free,
                                            NULL);

  filler (buf, ".", NULL, 0, 0);
  filler (buf, "..", NULL, 0, 0);
  g_hash_table_add (seen, g_strdup ("."));
  g_hash_table_add (seen, g_strdup (".."));

  /* Lower layer. */
  int dir_fd = *relative == '\0' ? dup (priv->lower_fd)
               : openat (priv->lower_fd, relative, O_RDONLY | O_DIRECTORY);

  if (dir_fd >= 0)
    {
      DIR *handle = fdopendir (dir_fd);

      if (handle != NULL)
        {
          struct dirent *entry;

          while ((entry = readdir (handle)) != NULL)
            {
              if (g_strcmp0 (entry->d_name, ".") == 0 ||
                  g_strcmp0 (entry->d_name, "..") == 0)
                continue;

              gchar *child = *relative == '\0'
                               ? g_strdup (entry->d_name)
                               : g_build_filename (relative, entry->d_name,
                                                   NULL);

              if (has_whiteout (priv, child) ||
                  g_hash_table_contains (seen, entry->d_name))
                {
                  g_free (child);
                  continue;
                }

              filler (buf, entry->d_name, NULL, 0, 0);
              g_hash_table_add (seen, g_strdup (entry->d_name));
              g_free (child);
            }

          closedir (handle);
        }
      else
        close (dir_fd);
    }

  /* Upper layer. */
  gchar *upper_dir = upper_path_for (priv, relative);
  GDir *handle = g_dir_open (upper_dir, 0, NULL);

  if (handle != NULL)
    {
      const gchar *name;

      while ((name = g_dir_read_name (handle)) != NULL)
        {
          if (g_str_has_prefix (name, ".wh."))
            continue;

          if (!g_hash_table_contains (seen, name))
            {
              filler (buf, name, NULL, 0, 0);
              g_hash_table_add (seen, g_strdup (name));
            }
        }

      g_dir_close (handle);
    }

  g_free (upper_dir);
  g_hash_table_destroy (seen);
  return 0;
}

static int
vfs_open (const gchar *path, struct fuse_file_info *fi)
{
  VfsPrivate *priv = (VfsPrivate *) fuse_get_context ()->private_data;
  gchar buffer[4096];
  const gchar *relative = relative_of (path, buffer, sizeof (buffer));

  if (is_whiteout_name (relative))
    return -ENOENT;

  gboolean writable = (fi->flags & (O_WRONLY | O_RDWR | O_CREAT | O_TRUNC |
                                    O_APPEND)) != 0;
  gchar *upper = upper_path_for (priv, relative);
  int fd = -1;

  if (writable)
    {
      if (!copy_up (priv, relative) &&
          !(fi->flags & O_CREAT) &&
          !g_file_test (upper, G_FILE_TEST_EXISTS))
        {
          /* copy_up only fails here when the lower file is absent. */
          struct stat st;

          if (fstatat (priv->lower_fd, relative, &st, 0) == 0)
            {
              g_free (upper);
              return -EIO;
            }
        }

      if (!ensure_upper_parents (priv, relative))
        {
          g_free (upper);
          return -EIO;
        }

      fd = open (upper, fi->flags, 0644);
    }
  else if (g_file_test (upper, G_FILE_TEST_EXISTS))
    {
      fd = open (upper, fi->flags);
    }
  else if (has_whiteout (priv, relative))
    {
      g_free (upper);
      return -ENOENT;
    }
  else
    {
      fd = openat (priv->lower_fd, relative, fi->flags);
    }

  g_free (upper);

  if (fd < 0)
    return -errno;

  fi->fh = (uint64_t) (uintptr_t) fd;
  return 0;
}

static int
vfs_create (const gchar *path, mode_t mode, struct fuse_file_info *fi)
{
  VfsPrivate *priv = (VfsPrivate *) fuse_get_context ()->private_data;
  gchar buffer[4096];
  const gchar *relative = relative_of (path, buffer, sizeof (buffer));

  if (!ensure_upper_parents (priv, relative))
    return -EIO;

  gchar *whiteout = whiteout_path_for (priv, relative);
  g_remove (whiteout);
  g_free (whiteout);

  gchar *upper = upper_path_for (priv, relative);
  int fd = open (upper, O_WRONLY | O_CREAT | O_TRUNC, mode);
  g_free (upper);

  if (fd < 0)
    return -errno;

  fi->fh = (uint64_t) (uintptr_t) fd;
  return 0;
}

static int
vfs_read (const gchar *path,
          char *buf,
          size_t size,
          off_t offset,
          struct fuse_file_info *fi)
{
  (void) path;
  ssize_t length = pread ((int) (uintptr_t) fi->fh, buf, size, offset);

  return length < 0 ? -errno : (int) length;
}

static int
vfs_write (const gchar *path,
           const char *buf,
           size_t size,
           off_t offset,
           struct fuse_file_info *fi)
{
  (void) path;
  ssize_t length = pwrite ((int) (uintptr_t) fi->fh, buf, size, offset);

  return length < 0 ? -errno : (int) length;
}

static int
vfs_flush (const gchar *path, struct fuse_file_info *fi)
{
  (void) path;
  return fsync ((int) (uintptr_t) fi->fh) == 0 ? 0 : -errno;
}

static int
vfs_release (const gchar *path, struct fuse_file_info *fi)
{
  (void) path;
  close ((int) (uintptr_t) fi->fh);
  return 0;
}

static int
vfs_mkdir (const gchar *path, mode_t mode)
{
  VfsPrivate *priv = (VfsPrivate *) fuse_get_context ()->private_data;
  gchar buffer[4096];
  const gchar *relative = relative_of (path, buffer, sizeof (buffer));
  struct stat st;

  if (vfs_getattr (path, &st, NULL) == 0)
    return -EEXIST;

  if (!ensure_upper_parents (priv, relative))
    return -EIO;

  gchar *whiteout = whiteout_path_for (priv, relative);
  g_remove (whiteout);
  g_free (whiteout);

  gchar *upper = upper_path_for (priv, relative);
  int rc = mkdir (upper, mode);
  g_free (upper);
  return rc == 0 ? 0 : -errno;
}

static int
vfs_unlink (const gchar *path)
{
  VfsPrivate *priv = (VfsPrivate *) fuse_get_context ()->private_data;
  gchar buffer[4096];
  const gchar *relative = relative_of (path, buffer, sizeof (buffer));
  gchar *upper = upper_path_for (priv, relative);
  gboolean upper_exists = g_file_test (upper, G_FILE_TEST_EXISTS);
  int rc = 0;

  if (upper_exists)
    rc = g_remove (upper);

  g_free (upper);

  struct stat st;
  gboolean lower_exists = fstatat (priv->lower_fd, relative, &st,
                                   AT_SYMLINK_NOFOLLOW) == 0;

  if (lower_exists)
    {
      if (!ensure_upper_parents (priv, relative))
        return -EIO;

      gchar *whiteout = whiteout_path_for (priv, relative);
      gchar *contents = g_strdup ("");
      int saved = errno;

      if (g_file_set_contents (whiteout, contents, 0, NULL) != 0)
        {
          saved = errno;
          g_free (whiteout);
          g_free (contents);
          return rc == 0 ? -saved : -EIO;
        }

      g_free (whiteout);
      g_free (contents);
    }

  if (rc != 0)
    return -errno;

  return upper_exists || lower_exists ? 0 : -ENOENT;
}

static int
vfs_rmdir (const gchar *path)
{
  VfsPrivate *priv = (VfsPrivate *) fuse_get_context ()->private_data;
  gchar buffer[4096];
  const gchar *relative = relative_of (path, buffer, sizeof (buffer));
  gchar *upper = upper_path_for (priv, relative);
  gboolean upper_exists = g_file_test (upper, G_FILE_TEST_IS_DIR);
  int rc = 0;

  if (upper_exists)
    rc = g_rmdir (upper);

  g_free (upper);

  struct stat st;
  gboolean lower_exists = fstatat (priv->lower_fd, relative, &st, 0) == 0 &&
                          S_ISDIR (st.st_mode);

  if (lower_exists && rc == 0)
    {
      if (!ensure_upper_parents (priv, relative))
        return -EIO;

      gchar *whiteout = whiteout_path_for (priv, relative);
      gboolean ok = g_file_set_contents (whiteout, "", 0, NULL);
      g_free (whiteout);

      if (!ok)
        return -errno;
    }

  if (rc != 0)
    return -errno;

  return upper_exists || lower_exists ? 0 : -ENOENT;
}

static gboolean
copy_lower_tree (VfsPrivate *priv, const gchar *source_rel,
                 const gchar *dest_rel)
{
  struct stat st;

  if (fstatat (priv->lower_fd, source_rel, &st, AT_SYMLINK_NOFOLLOW) != 0)
    return FALSE;

  if (!ensure_upper_parents (priv, dest_rel))
    return FALSE;

  gchar *dest = upper_path_for (priv, dest_rel);

  if (S_ISDIR (st.st_mode))
    {
      if (g_mkdir_with_parents (dest, 0755) != 0)
        {
          g_free (dest);
          return FALSE;
        }

      int dir_fd = openat (priv->lower_fd, source_rel,
                           O_RDONLY | O_DIRECTORY);
      gboolean ok = dir_fd >= 0;

      if (ok)
        {
          DIR *handle = fdopendir (dir_fd);

          if (handle == NULL)
            {
              close (dir_fd);
              g_free (dest);
              return FALSE;
            }

          struct dirent *entry;

          while (ok && (entry = readdir (handle)) != NULL)
            {
              if (g_strcmp0 (entry->d_name, ".") == 0 ||
                  g_strcmp0 (entry->d_name, "..") == 0)
                continue;

              gchar *child_source = g_build_filename (source_rel,
                                                      entry->d_name, NULL);
              gchar *child_dest = g_build_filename (dest_rel, entry->d_name,
                                                    NULL);
              ok = copy_lower_tree (priv, child_source, child_dest);
              g_free (child_source);
              g_free (child_dest);
            }

          closedir (handle);
        }

      g_free (dest);
      return ok;
    }

  if (S_ISLNK (st.st_mode))
    {
      gchar buffer[4096];
      ssize_t length = readlinkat (priv->lower_fd, source_rel, buffer,
                                   sizeof (buffer) - 1);
      gboolean ok = FALSE;

      if (length >= 0)
        {
          buffer[length] = '\0';
          ok = symlink (buffer, dest) == 0;
        }

      g_free (dest);
      return ok;
    }

  if (!S_ISREG (st.st_mode))
    {
      g_free (dest);
      return FALSE;
    }

  int source_fd = openat (priv->lower_fd, source_rel, O_RDONLY);
  int dest_fd = source_fd >= 0 ? open (dest, O_WRONLY | O_CREAT | O_TRUNC,
                                       st.st_mode)
                               : -1;
  gboolean ok = dest_fd >= 0;

  if (ok)
    {
      char chunk[65536];
      ssize_t read_count;

      while ((read_count = read (source_fd, chunk, sizeof (chunk))) > 0)
        {
          ssize_t written = 0;

          while (written < read_count)
            {
              ssize_t rc = write (dest_fd, chunk + written,
                                  (gsize) (read_count - written));

              if (rc <= 0)
                {
                  ok = FALSE;
                  break;
                }

              written += rc;
            }

          if (!ok)
            break;
        }
    }

  if (dest_fd >= 0)
    close (dest_fd);

  if (source_fd >= 0)
    close (source_fd);

  g_free (dest);
  return ok;
}

static int
vfs_rename (const gchar *old_path, const gchar *new_path, unsigned int flags)
{
  (void) flags;
  VfsPrivate *priv = (VfsPrivate *) fuse_get_context ()->private_data;
  gchar old_buffer[4096];
  gchar new_buffer[4096];
  const gchar *old_rel = relative_of (old_path, old_buffer, sizeof (old_buffer));
  const gchar *new_rel = relative_of (new_path, new_buffer, sizeof (new_buffer));

  if (!ensure_upper_parents (priv, new_rel))
    return -EIO;

  gchar *dest_whiteout = whiteout_path_for (priv, new_rel);
  g_remove (dest_whiteout);
  g_free (dest_whiteout);

  gchar *source_upper = upper_path_for (priv, old_rel);
  gchar *dest_upper = upper_path_for (priv, new_rel);

  if (g_file_test (source_upper, G_FILE_TEST_EXISTS))
    {
      int rc = g_rename (source_upper, dest_upper);
      g_free (source_upper);
      g_free (dest_upper);

      if (rc != 0)
        return -errno;
    }
  else
    {
      g_free (source_upper);
      g_free (dest_upper);

      if (!copy_lower_tree (priv, old_rel, new_rel))
        return -EIO;
    }

  /* White out the source when it also exists in the lower layer. */
  struct stat st;

  if (fstatat (priv->lower_fd, old_rel, &st, AT_SYMLINK_NOFOLLOW) == 0)
    {
      if (!ensure_upper_parents (priv, old_rel))
        return -EIO;

      gchar *whiteout = whiteout_path_for (priv, old_rel);
      gboolean ok = g_file_set_contents (whiteout, "", 0, NULL);
      g_free (whiteout);

      if (!ok)
        return -errno;
    }

  return 0;
}

static int
vfs_truncate (const gchar *path, off_t size, struct fuse_file_info *fi)
{
  (void) fi;

  if (copy_up_path (path) != 0)
    return -EIO;

  VfsPrivate *priv = (VfsPrivate *) fuse_get_context ()->private_data;
  gchar buffer[4096];
  const gchar *relative = relative_of (path, buffer, sizeof (buffer));
  gchar *upper = upper_path_for (priv, relative);
  int rc = truncate (upper, size);
  int saved = errno;
  g_free (upper);
  return rc == 0 ? 0 : -saved;
}

static gboolean
ensure_upper_for (VfsPrivate *priv, const gchar *relative, gchar **upper_out)
{
  gchar *upper = upper_path_for (priv, relative);

  if (!g_file_test (upper, G_FILE_TEST_EXISTS) &&
      !copy_up (priv, relative))
    {
      g_free (upper);
      return FALSE;
    }

  *upper_out = upper;
  return TRUE;
}

static int
vfs_chmod (const gchar *path, mode_t mode, struct fuse_file_info *fi)
{
  (void) fi;
  VfsPrivate *priv = (VfsPrivate *) fuse_get_context ()->private_data;
  gchar buffer[4096];
  const gchar *relative = relative_of (path, buffer, sizeof (buffer));
  gchar *upper = NULL;

  if (!ensure_upper_for (priv, relative, &upper))
    return -EIO;

  int rc = chmod (upper, mode);
  int saved = errno;
  g_free (upper);
  return rc == 0 ? 0 : -saved;
}

static int
vfs_utimens (const gchar *path,
             const struct timespec tv[2],
             struct fuse_file_info *fi)
{
  (void) fi;
  VfsPrivate *priv = (VfsPrivate *) fuse_get_context ()->private_data;
  gchar buffer[4096];
  const gchar *relative = relative_of (path, buffer, sizeof (buffer));
  gchar *upper = NULL;

  if (!ensure_upper_for (priv, relative, &upper))
    return -EIO;

  int rc = utimensat (AT_FDCWD, upper, tv, 0);
  int saved = errno;
  g_free (upper);
  return rc == 0 ? 0 : -saved;
}

static int
vfs_symlink (const gchar *target, const gchar *path)
{
  VfsPrivate *priv = (VfsPrivate *) fuse_get_context ()->private_data;
  gchar buffer[4096];
  const gchar *relative = relative_of (path, buffer, sizeof (buffer));

  if (!ensure_upper_parents (priv, relative))
    return -EIO;

  gchar *whiteout = whiteout_path_for (priv, relative);
  g_remove (whiteout);
  g_free (whiteout);

  gchar *upper = upper_path_for (priv, relative);
  int rc = symlink (target, upper);
  int saved = errno;
  g_free (upper);
  return rc == 0 ? 0 : -saved;
}

static int
vfs_mknod (const gchar *path, mode_t mode, dev_t rdev)
{
  (void) rdev;
  VfsPrivate *priv = (VfsPrivate *) fuse_get_context ()->private_data;
  gchar buffer[4096];
  const gchar *relative = relative_of (path, buffer, sizeof (buffer));

  if (!S_ISREG (mode) && !S_ISFIFO (mode))
    return -EPERM;

  if (!ensure_upper_parents (priv, relative))
    return -EIO;

  gchar *upper = upper_path_for (priv, relative);
  int rc;

  if (S_ISFIFO (mode))
    rc = mkfifo (upper, mode);
  else
    {
      int fd = open (upper, O_WRONLY | O_CREAT, mode);
      rc = fd >= 0 ? 0 : -1;

      if (fd >= 0)
        close (fd);
    }

  int saved = errno;
  g_free (upper);
  return rc == 0 ? 0 : -saved;
}

static int
vfs_statfs (const gchar *path, struct statvfs *stbuf)
{
  (void) path;
  VfsPrivate *priv = (VfsPrivate *) fuse_get_context ()->private_data;

  return fstatvfs (priv->lower_fd, stbuf) == 0 ? 0 : -errno;
}

static void *
vfs_init (struct fuse_conn_info *conn, struct fuse_config *cfg)
{
  (void) conn;
  cfg->hard_remove = 0;
  return fuse_get_context ()->private_data;
}

static const struct fuse_operations vfs_operations = {
  .getattr = vfs_getattr,
  .access = vfs_access,
  .readlink = vfs_readlink,
  .readdir = vfs_readdir,
  .open = vfs_open,
  .create = vfs_create,
  .read = vfs_read,
  .write = vfs_write,
  .flush = vfs_flush,
  .release = vfs_release,
  .mkdir = vfs_mkdir,
  .unlink = vfs_unlink,
  .rmdir = vfs_rmdir,
  .rename = vfs_rename,
  .truncate = vfs_truncate,
  .chmod = vfs_chmod,
  .utimens = vfs_utimens,
  .symlink = vfs_symlink,
  .mknod = vfs_mknod,
  .statfs = vfs_statfs,
  .init = vfs_init,
};

#endif /* HAVE_FUSE3 */

int
cn_vfs_daemon_main (int argc, char **argv)
{
#ifndef HAVE_FUSE3
  (void) argc;
  (void) argv;
  g_printerr ("ncpd was built without libfuse3; VFS overlay unavailable\n");
  return 1;
#else
  if (argc != 5)
    {
      g_printerr ("usage: ncpd --vfs-daemon <game> <upper> <work>\n");
      return 2;
    }

  const gchar *game_path = argv[2];
  const gchar *upper_root = argv[3];
  const gchar *work_root = argv[4];

  if (g_mkdir_with_parents (upper_root, 0755) != 0 ||
      g_mkdir_with_parents (work_root, 0755) != 0)
    {
      g_printerr ("cannot create VFS upper/work directories\n");
      return 1;
    }

  int lower_fd = open (game_path, O_RDONLY | O_DIRECTORY);

  if (lower_fd < 0)
    {
      g_printerr ("cannot open game directory '%s': %s\n", game_path,
                  g_strerror (errno));
      return 1;
    }

  int upper_fd = open (upper_root, O_RDONLY | O_DIRECTORY);

  if (upper_fd < 0)
    {
      g_printerr ("cannot open VFS upper directory '%s': %s\n", upper_root,
                  g_strerror (errno));
      close (lower_fd);
      return 1;
    }

  VfsPrivate *priv = g_new0 (VfsPrivate, 1);
  priv->lower_fd = lower_fd;
  priv->upper_fd = upper_fd;
  priv->upper_root = g_strdup (upper_root);

  struct fuse_args args = FUSE_ARGS_INIT (0, NULL);
  fuse_opt_add_arg (&args, argv[0]);
  /* No -f/-s: fuse_new rejects fuse_main options, and fuse_loop blocks
   * in the foreground anyway. */

  struct fuse *fuse = fuse_new (&args, &vfs_operations, sizeof (vfs_operations),
                                priv);

  if (fuse == NULL)
    {
      g_printerr ("cannot create the VFS fuse session\n");
      close (lower_fd);
      close (upper_fd);
      g_free (priv->upper_root);
      g_free (priv);
      fuse_opt_free_args (&args);
      return 1;
    }

  if (fuse_mount (fuse, game_path) != 0)
    {
      g_printerr ("cannot mount the VFS overlay on '%s'\n", game_path);
      fuse_destroy (fuse);
      close (lower_fd);
      close (upper_fd);
      g_free (priv->upper_root);
      g_free (priv);
      fuse_opt_free_args (&args);
      return 1;
    }

  int rc = fuse_loop (fuse);

  fuse_unmount (fuse);
  fuse_destroy (fuse);
  fuse_opt_free_args (&args);
  close (lower_fd);
  close (upper_fd);
  g_free (priv->upper_root);
  g_free (priv);
  return rc == 0 ? 0 : 1;
#endif
}
