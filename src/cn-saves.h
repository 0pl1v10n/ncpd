#pragma once

#include <glib.h>

/* Cyberpunk 2077 save management.
 *
 * Saves live in the Proton prefix (Saved Games/CD Projekt Red/Cyberpunk
 * 2077) on Linux. This module discovers that directory from the Steam
 * library (or NCPD_SAVES_DIR), lists save folders/files, and snapshots them
 * under ~/.local/share/ncpd/backups/saves/<id>/ with a metadata.json holding
 * the SHA-256 of the payload. Restores are transactional: the backed-up
 * payload is staged beside the live save, hash-verified, swapped into place
 * and the previous save kept until the swap succeeds. Pruning keeps the
 * newest N backups and/or drops backups older than a given age. */

typedef struct
{
  gchar *id;        /* folder or file name below the saves directory */
  gchar *name;
  gchar *path;      /* absolute path */
  gint64 modified_at;
  guint64 size_bytes;
  gboolean is_dir;
} CnSave;

typedef struct
{
  gchar *id;
  gchar *name;        /* original save id */
  gchar *path;        /* backup directory */
  gint64 created_at;
  guint64 size_bytes;
  gchar *source_path;
} CnSaveBackup;

gchar *cn_saves_dir (const gchar *game_path);
gchar *cn_save_backups_dir (void);

/* List saves below the saves directory for @game_path (newest first). */
GPtrArray *cn_save_list (const gchar *game_path);
void cn_saves_free (GPtrArray *saves);
void cn_save_free (CnSave *save);

/* Snapshot save @id. On success @backup_path_out (optional) receives the
 * backup directory path. */
gboolean cn_save_backup (const gchar *game_path,
                         const gchar *id,
                         gchar **backup_path_out,
                         GError **error);

GPtrArray *cn_save_backup_list (void);
void cn_save_backups_free (GPtrArray *backups);
void cn_save_backup_free (CnSaveBackup *backup);

/* Restore a save backup (full backup path, or a bare backup id) into the
 * saves directory for @game_path. */
gboolean cn_save_restore (const gchar *game_path,
                          const gchar *backup,
                          GError **error);

/* Delete one save backup by path or bare id. */
gboolean cn_save_backup_delete (const gchar *backup, GError **error);

/* Delete older save backups beyond @keep_newest (0 keeps none by count) and
 * backups older than @max_age_days (0 disables the age rule). At least one
 * rule must be active. Returns the aantal removed via @removed_out. */
gboolean cn_save_prune_backups (guint keep_newest,
                                guint max_age_days,
                                guint *removed_out,
                                GError **error);
