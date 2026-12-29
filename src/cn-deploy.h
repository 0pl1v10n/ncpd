#pragma once

#include <glib.h>

/* How deployed files are materialised in the game root. */
typedef enum
{
  CN_DEPLOY_HARDLINK = 0,
  CN_DEPLOY_SYMLINK,
  CN_DEPLOY_COPY,
  CN_DEPLOY_VFS
} CnDeployMode;

const gchar *cn_deploy_mode_to_string (CnDeployMode mode);
CnDeployMode cn_deploy_mode_from_string (const gchar *text);

/* One file that NCPD will place in the game directory. */
typedef struct
{
  gchar *relative; /* path below the game root (canonical filemap path) */
  gchar *source;   /* absolute source file */
  gchar *sha256;
  gchar *owner;    /* mod key / folder that supplied the file, may be NULL */
  gint64 size;
  gboolean own;    /* TRUE when this deployment created the game file */
} CnDeployFile;

typedef struct
{
  GPtrArray *files;      /* CnDeployFile * */
  GPtrArray *load_order; /* optional mod owner keys, highest priority first */
  CnDeployMode mode;
} CnDeployment;

/* <library>/steamapps/ncpd for a normal Steam install, or a
 * game-local directory when the path is not a Steam layout. */
gchar *cn_deploy_staging_root (const gchar *game_path);
gchar *cn_deploy_journal_path (const gchar *game_path);

CnDeployment *cn_deployment_new (void);
void cn_deployment_free (CnDeployment *deployment);
void cn_deployment_set_mode (CnDeployment *deployment, CnDeployMode mode);
CnDeployMode cn_deployment_get_mode (CnDeployment *deployment);
void cn_deployment_set_load_order (CnDeployment *deployment,
                                   GPtrArray *load_order);

/* Add every regular file below @source_root. Existing metadata (meta.ini),
 * hidden version-control data, and symlinks are skipped. Returns FALSE on a
 * conflicting relative path with a different hash. */
gboolean cn_deployment_add_tree (CnDeployment *deployment,
                                 const gchar *source_root,
                                 GError **error);

/* Like cn_deployment_add_tree(), recording @owner (usually a mod key) on each
 * file so load-order and conflict inspection can attribute winners. */
gboolean cn_deployment_add_tree_owned (CnDeployment *deployment,
                                       const gchar *source_root,
                                       const gchar *owner,
                                       GError **error);

/* Write the journal, then materialise files (hardlink/symlink/copy) through
 * the staging directory into the game. Refuses to overwrite files the journal
 * does not own. */
gboolean cn_deployment_apply (CnDeployment *deployment,
                              const gchar *game_path,
                              GError **error);

/* Transactional deploy: when a previous deployment exists and
 * @replace_existing is TRUE, its game files and journal are backed up first.
 * If applying the new deployment fails, the previous deployment is restored. */
gboolean cn_deployment_apply_replace (CnDeployment *deployment,
                                      const gchar *game_path,
                                      gboolean replace_existing,
                                      GError **error);

/* Compare every journalled file against the game directory. @failures is an
 * owned array of human-readable strings when non-NULL. */
gboolean cn_deployment_verify (const gchar *game_path,
                               GPtrArray **failures,
                               GError **error);

/* Remove only files listed in the journal, prune empty directories, and
 * delete the journal. */
gboolean cn_deployment_undeploy (const gchar *game_path, GError **error);

/* Merge one mod folder into the game's deployment journal without disturbing
 * files already deployed from other mods. Files that are already deployed with
 * identical content are skipped; conflicting journalled paths and unmanaged
 * game files are refused. @added and @skipped (optional) report file counts. */
gboolean cn_deployment_import_mod (const gchar *game_path,
                                   const gchar *source_root,
                                   guint *added,
                                   guint *skipped,
                                   GError **error);

/* Like cn_deployment_import_mod(), recording @owner (usually a mod key) on
 * the imported files and appending it to the deployment load order. */
gboolean cn_deployment_import_mod_owned (const gchar *game_path,
                                         const gchar *source_root,
                                         const gchar *owner,
                                         guint *added,
                                         guint *skipped,
                                         GError **error);

/* Load the deployment journal for @game_path. Returns NULL and sets @error
 * when no journal exists or it cannot be parsed. */
CnDeployment *cn_deployment_load_journal (const gchar *game_path,
                                          GError **error);

/* Remove journalled files whose source lives inside @source_root (used when a
 * single mod is uninstalled while the game is deployed). Rewrites the journal,
 * deleting it when no files remain. */
gboolean cn_deployment_remove_source (const gchar *game_path,
                                      const gchar *source_root,
                                      GError **error);
