#pragma once

#include <glib.h>

/* REDmod mod model.
 *
 * REDmod mods live in <game>/mods/<folder>/ with an info.json manifest
 * (name, version, author, id) and load in folder order: an optional numeric
 * prefix ("010-MyMod") sets the position, everything else follows
 * alphabetically. cn_redmod_scan() reads that model, and
 * cn_redmod_reorder() rewrites prefixes (two-phase rename through temporary
 * folder names) so a manager load order becomes the REDmod load order
 * without touching folder contents. */

typedef struct
{
  gchar *folder_name; /* current directory name below <game>/mods */
  gchar *path;
  gchar *name;        /* info.json name (falls back to folder name) */
  gchar *version;
  gchar *author;
  gchar *id;          /* info.json id, may be "" */
  gint prefix;        /* numeric prefix, -1 when the folder has none */
  guint64 size_bytes;
} CnRedmodMod;

gchar *cn_redmod_mods_dir (const gchar *game_path);
gchar *cn_redmod_info_path (const gchar *mod_path);

/* Scan REDmod mods in load order (numeric prefix first, then name). */
GPtrArray *cn_redmod_scan (const gchar *game_path);
void cn_redmod_mods_free (GPtrArray *mods);
void cn_redmod_mod_free (CnRedmodMod *mod);

/* Current folder names in load order. */
GPtrArray *cn_redmod_load_order (const gchar *game_path);

/* Friendly validation issues (duplicate prefixes, missing info.json fields,
 * empty folders). An empty array means the REDmod tree is clean. */
GPtrArray *cn_redmod_validate (const gchar *game_path);

/* Rewrite numeric folder prefixes so @ordered_folder_names load first in
 * the given order (010-, 020-, ...); unlisted mods keep their names and
 * follow alphabetically. @new_names_out (optional) receives the resulting
 * folder names in load order. */
gboolean cn_redmod_reorder (const gchar *game_path,
                            GPtrArray *ordered_folder_names,
                            GPtrArray **new_names_out,
                            GError **error);
