#pragma once

#include <glib.h>

/* True VFS deployment backend: a FUSE overlay mounted on the game directory
 * itself.
 *
 * The lower layer is the real Cyberpunk 2077 install, pinned through a
 * directory file descriptor opened before mounting, so overlay lookups never
 * recurse into the mount. The upper layer lives in the deployment staging
 * area (<library>/steamapps/ncpd/staging/vfs/upper); every write, copy-up
 * and deletion lands there (deletions of lower files become .wh.* whiteout
 * files in the upper layer). The game therefore sees vanilla files plus the
 * deployed mods, while the Steam library stays byte-identical underneath.
 *
 * The overlay is served by a private daemon process: the first mount spawns
 * `ncpd --vfs-daemon` (the same entry point is available to the unit tests)
 * and records its pid in staging/vfs/mount.json. Unmounting is explicit;
 * the daemon also exits when its mount disappears. Requires libfuse3 and
 * /dev/fuse at runtime. */

typedef struct
{
  gchar *mount_point; /* game path the overlay is mounted on */
  gchar *upper_dir;
  gchar *work_dir;
  gint64 pid;
} CnVfsMount;

void cn_vfs_mount_free (CnVfsMount *mount);

/* TRUE when this build can mount overlays and the runtime prerequisites
 * (/dev/fuse, fusermount3) exist. @reason_out (optional) explains a FALSE. */
gboolean cn_vfs_available (gchar **reason_out);

gchar *cn_vfs_upper_dir (const gchar *game_path);
gchar *cn_vfs_work_dir (const gchar *game_path);
gchar *cn_vfs_mount_info_path (const gchar *game_path);

/* TRUE when an overlay is currently mounted on @game_path. */
gboolean cn_vfs_is_mounted (const gchar *game_path);

/* Mount the overlay on @game_path if needed. When already mounted, succeeds
 * immediately. @mount_out (optional) receives mount details. */
gboolean cn_vfs_mount_if_needed (const gchar *game_path,
                                 CnVfsMount **mount_out,
                                 GError **error);

/* Unmount the overlay on @game_path and stop its daemon. Succeeds when no
 * overlay is mounted. Upper-layer contents are preserved. */
gboolean cn_vfs_unmount (const gchar *game_path, GError **error);

/* Remove whiteout files and empty directories from the upper layer (host
 * side, after unmount). */
void cn_vfs_cleanup_upper (const gchar *game_path);

/* Daemon entry point: `ncpd --vfs-daemon <game> <upper> <work>`. Blocks in
 * the FUSE loop. Returns a process exit code. */
int cn_vfs_daemon_main (int argc, char **argv);
