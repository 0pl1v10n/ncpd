#pragma once

#include <glib.h>

/* Deployment backups and vanilla restore.
 *
 * A backup snapshots the current deployment journal, every journal-owned
 * game file, the generated archive modlist state, and (when present) the
 * profiles/selection documents into ~/.local/share/ncpd/backups/<id>/ with a
 * manifest.json. Restoring undeploys whatever is currently journalled,
 * copies the snapshot back into the game through the staging directory (so
 * hardlink/symlink semantics match the backup), restores the journal and
 * modlist, and verifies the result. Files the journal does not own are never
 * deleted or overwritten. */

typedef struct
{
  gchar *id;
  gchar *name;
  gchar *path;          /* backup directory */
  gchar *profile_id;    /* active profile id when the backup was taken */
  gchar *deploy_mode;   /* mode recorded in the journal, or "" */
  gint64 created_at;    /* unix seconds */
  guint file_count;     /* journal-owned files with a payload copy */
  guint64 size_bytes;   /* payload bytes on disk */
  gboolean has_journal;
  gboolean has_profiles;
} CnBackup;

gchar *cn_backup_dir (void);
gchar *cn_backup_path_for_id (const gchar *id);

/* Snapshot the deployment at @game_path. @name may be NULL for a generated
 * name. On success @backup_out (optional) receives a newly allocated
 * CnBackup the caller frees with cn_backup_free(). */
gboolean cn_backup_create (const gchar *game_path,
                           const gchar *name,
                           CnBackup **backup_out,
                           GError **error);

/* List backups newest first. Returns an empty array when the backups
 * directory does not exist. */
GPtrArray *cn_backup_list (void);
void cn_backups_free (GPtrArray *backups);
void cn_backup_free (CnBackup *backup);

/* Load one backup manifest by id. */
CnBackup *cn_backup_load (const gchar *id, GError **error);

/* Restore a backup into @game_path. When @restore_deployment is TRUE the
 * current journalled deployment is replaced by the snapshot; when
 * @restore_profiles is TRUE the backed-up profile documents are restored.
 * Refuses to overwrite unmanaged game files. */
gboolean cn_backup_restore (const gchar *id,
                            const gchar *game_path,
                            gboolean restore_deployment,
                            gboolean restore_profiles,
                            GError **error);

/* Delete a backup directory. Only directories below the backups directory
 * whose id is a plain slug are ever removed. */
gboolean cn_backup_delete (const gchar *id, GError **error);

/* Return the game to vanilla: undeploy every journalled file (and the
 * generated modlist). Unmanaged files are left untouched. Succeeds when no
 * deployment exists. */
gboolean cn_vanilla_restore (const gchar *game_path, GError **error);
