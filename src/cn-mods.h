#pragma once

#include <glib.h>

/* One mod folder discovered on disk. */
typedef struct
{
  gchar *folder_name;
  gchar *path;
  gchar *name;
  gchar *author;
  gchar *version;
  gchar *nexus_url;
  gint64 mod_id;
  gint64 file_id;
  gchar *category;
  gchar *source;     /* where it was discovered: NCPD, Amethyst, Steam… */
  gint64 size;       /* actual bytes on disk */
  gboolean personal; /* local-only overlay (never uploaded) */
} CnMod;

/* Scan @mods_dir for subdirectories containing a meta.ini. @personal_prefixes
 * is a comma-separated list of folder prefixes that should be treated as a
 * user-supplied personal overlay. Returns an empty array when nothing is
 * found. */
GPtrArray *cn_mods_scan (const gchar *mods_dir, const gchar *personal_prefixes);

/* Scan @mods_dir for subdirectories that look like mods even when no meta.ini
 * exists (e.g. Amethyst / manual installs). Folders containing meta.ini are
 * parsed the same way as cn_mods_scan(); other folders are included with
 * best-effort metadata. */
GPtrArray *cn_mods_scan_lenient (const gchar *mods_dir,
                                 const gchar *personal_prefixes,
                                 const gchar *source_label);

void cn_mods_free (GPtrArray *mods);

/* Stable selection key for a library mod that is not part of the curated
 * pack. The key is derived from the discovery source and folder name (never
 * the absolute path), so it survives moving the library directory. */
gchar *cn_mod_custom_key (const CnMod *mod);
gboolean cn_mod_is_custom_key (const gchar *key);

/* Custom mods are opt-in library folders: a directory discovered with the
 * strict NCPD source label. Game-directory loose files and Amethyst folders
 * are intentionally excluded because NCPD must not deploy/uninstall them. */
gboolean cn_mod_is_custom_candidate (const CnMod *mod);
CnMod *cn_mods_find_by_custom_key (GPtrArray *mods, const gchar *key);

/* Resolve NCPD's own mods directory (never the game dir). */
gchar *cn_mods_default_dir (const gchar *steam_library, const gchar *game_path);

/* Scan NCPD mods plus known game/Amethyst locations. @amethyst_dir is
 * an optional override: either the Amethyst per-game staging folder, the
 * Amethyst staging root (containing "Cyberpunk 2077/mods"), or the Amethyst
 * config directory (containing games/Cyberpunk 2077/paths.json). */
GPtrArray *cn_mods_scan_sources (const gchar *mods_dir,
                                 const gchar *steam_library,
                                 const gchar *game_path,
                                 const gchar *amethyst_dir,
                                 const gchar *personal_prefixes);

/* Like cn_mods_scan_sources(), optionally leaving Amethyst folders out of
 * the merged result. The GUI uses include_amethyst=FALSE and lists the
 * Amethyst result separately (read-only) via cn_mods_scan_amethyst(). */
GPtrArray *cn_mods_scan_sources_ex (const gchar *mods_dir,
                                    const gchar *steam_library,
                                    const gchar *game_path,
                                    const gchar *amethyst_dir,
                                    const gchar *personal_prefixes,
                                    gboolean include_amethyst);

/* Scan only Amethyst-managed Cyberpunk mods, referenced in place. This is
 * game-gated like the main scan and never copies files. */
GPtrArray *cn_mods_scan_amethyst (const gchar *game_path,
                                  const gchar *amethyst_dir,
                                  const gchar *personal_prefixes);
