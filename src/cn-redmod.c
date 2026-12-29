#include "cn-redmod.h"

#include "cn-util.h"

#include <errno.h>
#include <glib/gstdio.h>
#include <json-glib/json-glib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

void
cn_redmod_mod_free (CnRedmodMod *mod)
{
  if (mod == NULL)
    return;

  g_free (mod->folder_name);
  g_free (mod->path);
  g_free (mod->name);
  g_free (mod->version);
  g_free (mod->author);
  g_free (mod->id);
  g_free (mod);
}

void
cn_redmod_mods_free (GPtrArray *mods)
{
  if (mods != NULL)
    g_ptr_array_free (mods, TRUE);
}

gchar *
cn_redmod_mods_dir (const gchar *game_path)
{
  if (game_path == NULL)
    return NULL;

  return g_build_filename (game_path, "mods", NULL);
}

gchar *
cn_redmod_info_path (const gchar *mod_path)
{
  if (mod_path == NULL)
    return NULL;

  return g_build_filename (mod_path, "info.json", NULL);
}

static gint
parse_prefix (const gchar *folder_name, const gchar **base_out)
{
  const gchar *p = folder_name;
  gint value = 0;
  gboolean any = FALSE;

  while (g_ascii_isdigit (*p))
    {
      value = value * 10 + (*p - '0');
      p++;
      any = TRUE;
    }

  if (any && (*p == '-' || *p == '_') && p[1] != '\0')
    {
      if (base_out != NULL)
        *base_out = p + 1;

      return value;
    }

  if (base_out != NULL)
    *base_out = folder_name;

  return -1;
}

static gchar *
json_string_member (JsonObject *object, const gchar *member)
{
  JsonNode *node = object != NULL ? json_object_get_member (object, member)
                                  : NULL;

  if (node != NULL && JSON_NODE_HOLDS_VALUE (node) &&
      json_node_get_value_type (node) == G_TYPE_STRING)
    return g_strdup (json_node_get_string (node));

  if (node != NULL && JSON_NODE_HOLDS_VALUE (node) &&
      json_node_get_value_type (node) == G_TYPE_INT64)
    return g_strdup_printf ("%" G_GINT64_FORMAT, json_node_get_int (node));

  if (node != NULL && JSON_NODE_HOLDS_VALUE (node) &&
      json_node_get_value_type (node) == G_TYPE_DOUBLE)
    return g_strdup_printf ("%g", json_node_get_double (node));

  return g_strdup ("");
}

static gint
redmod_compare (gconstpointer a, gconstpointer b)
{
  const CnRedmodMod *ma = *(CnRedmodMod * const *) a;
  const CnRedmodMod *mb = *(CnRedmodMod * const *) b;
  gboolean a_prefixed = ma->prefix >= 0;
  gboolean b_prefixed = mb->prefix >= 0;

  if (a_prefixed != b_prefixed)
    return a_prefixed ? -1 : 1;

  if (a_prefixed && ma->prefix != mb->prefix)
    return ma->prefix - mb->prefix;

  gint by_name = g_ascii_strcasecmp (ma->folder_name, mb->folder_name);

  if (by_name != 0)
    return by_name;

  return g_strcmp0 (ma->folder_name, mb->folder_name);
}

GPtrArray *
cn_redmod_scan (const gchar *game_path)
{
  GPtrArray *result = g_ptr_array_new_with_free_func (
    (GDestroyNotify) cn_redmod_mod_free);
  gchar *mods_dir = cn_redmod_mods_dir (game_path);

  if (mods_dir == NULL)
    return result;

  GDir *dir = g_dir_open (mods_dir, 0, NULL);

  if (dir == NULL)
    {
      g_free (mods_dir);
      return result;
    }

  const gchar *name;

  while ((name = g_dir_read_name (dir)) != NULL)
    {
      if (name[0] == '.')
        continue;

      gchar *path = g_build_filename (mods_dir, name, NULL);

      if (!g_file_test (path, G_FILE_TEST_IS_DIR))
        {
          g_free (path);
          continue;
        }

      CnRedmodMod *mod = g_new0 (CnRedmodMod, 1);
      mod->folder_name = g_strdup (name);
      mod->path = path;
      mod->name = g_strdup (name);
      mod->version = g_strdup ("");
      mod->author = g_strdup ("");
      mod->id = g_strdup ("");
      mod->prefix = parse_prefix (name, NULL);
      mod->size_bytes = cn_dir_size (path);

      gchar *info_path = g_build_filename (path, "info.json", NULL);
      JsonParser *parser = json_parser_new ();

      if (json_parser_load_from_file (parser, info_path, NULL))
        {
          JsonNode *root = json_parser_get_root (parser);

          if (root != NULL && JSON_NODE_HOLDS_OBJECT (root))
            {
              JsonObject *object = json_node_get_object (root);
              gchar *info_name = json_string_member (object, "name");

              if (*info_name != '\0')
                {
                  g_free (mod->name);
                  mod->name = info_name;
                }
              else
                g_free (info_name);

              g_free (mod->version);
              mod->version = json_string_member (object, "version");
              g_free (mod->author);
              mod->author = json_string_member (object, "author");
              g_free (mod->id);
              mod->id = json_string_member (object, "id");
            }
        }

      g_object_unref (parser);
      g_free (info_path);
      g_ptr_array_add (result, mod);
    }

  g_dir_close (dir);
  g_free (mods_dir);
  g_ptr_array_sort (result, redmod_compare);
  return result;
}

GPtrArray *
cn_redmod_load_order (const gchar *game_path)
{
  GPtrArray *result = g_ptr_array_new_with_free_func (g_free);
  GPtrArray *mods = cn_redmod_scan (game_path);

  for (guint i = 0; i < mods->len; i++)
    {
      CnRedmodMod *mod = g_ptr_array_index (mods, i);
      g_ptr_array_add (result, g_strdup (mod->folder_name));
    }

  cn_redmod_mods_free (mods);
  return result;
}

GPtrArray *
cn_redmod_validate (const gchar *game_path)
{
  GPtrArray *issues = g_ptr_array_new_with_free_func (g_free);
  GPtrArray *mods = cn_redmod_scan (game_path);
  GHashTable *prefixes = g_hash_table_new_full (g_str_hash, g_str_equal,
                                                g_free, NULL);

  for (guint i = 0; i < mods->len; i++)
    {
      CnRedmodMod *mod = g_ptr_array_index (mods, i);
      gchar *info_path = cn_redmod_info_path (mod->path);

      if (!g_file_test (info_path, G_FILE_TEST_IS_REGULAR))
        {
          g_ptr_array_add (issues, g_strdup_printf (
            "%s: missing info.json", mod->folder_name));
        }
      else
        {
          JsonParser *parser = json_parser_new ();
          GError *error = NULL;

          if (!json_parser_load_from_file (parser, info_path, &error))
            {
              g_ptr_array_add (issues, g_strdup_printf (
                "%s: info.json is invalid (%s)", mod->folder_name,
                error != NULL ? error->message : "parse error"));
              g_clear_error (&error);
            }
          else
            {
              JsonNode *root = json_parser_get_root (parser);

              if (root == NULL || !JSON_NODE_HOLDS_OBJECT (root))
                {
                  g_ptr_array_add (issues, g_strdup_printf (
                    "%s: info.json is not an object", mod->folder_name));
                }
              else
                {
                  JsonObject *object = json_node_get_object (root);
                  gchar *name = json_string_member (object, "name");

                  if (*name == '\0')
                    g_ptr_array_add (issues, g_strdup_printf (
                      "%s: info.json has no name", mod->folder_name));

                  g_free (name);
                }
            }

          g_object_unref (parser);
        }

      g_free (info_path);

      if (mod->size_bytes == 0)
        g_ptr_array_add (issues, g_strdup_printf (
          "%s: folder is empty", mod->folder_name));

      if (mod->prefix >= 0)
        {
          gchar *key = g_strdup_printf ("%d", mod->prefix);

          if (g_hash_table_contains (prefixes, key))
            {
              g_ptr_array_add (issues, g_strdup_printf (
                "%s: duplicate load-order prefix %d", mod->folder_name,
                mod->prefix));
            }
          else
            g_hash_table_add (prefixes, key);
        }
    }

  g_hash_table_destroy (prefixes);
  cn_redmod_mods_free (mods);
  return issues;
}

typedef struct
{
  gchar *original;
  gchar *current;
  gchar *target;
  gboolean moved_to_temp;
  gboolean installed;
} RedmodRename;

/* Locals named "rename" below would shadow the g_rename macro target. */
static int
ncpd_rename (const gchar *oldpath, const gchar *newpath)
{
  return g_rename (oldpath, newpath);
}

static void
redmod_rename_free (RedmodRename *rename)
{
  if (rename == NULL)
    return;

  g_free (rename->original);
  g_free (rename->current);
  g_free (rename->target);
  g_free (rename);
}

gboolean
cn_redmod_reorder (const gchar *game_path,
                   GPtrArray *ordered_folder_names,
                   GPtrArray **new_names_out,
                   GError **error)
{
  if (new_names_out != NULL)
    *new_names_out = NULL;

  gchar *mods_dir = cn_redmod_mods_dir (game_path);

  if (mods_dir == NULL || !g_file_test (mods_dir, G_FILE_TEST_IS_DIR))
    {
      g_set_error_literal (error, G_IO_ERROR, G_IO_ERROR_NOT_FOUND,
                           "REDmod mods directory does not exist");
      g_free (mods_dir);
      return FALSE;
    }

  GPtrArray *mods = cn_redmod_scan (game_path);
  GPtrArray *renames = g_ptr_array_new_with_free_func (
    (GDestroyNotify) redmod_rename_free);
  gboolean ok = TRUE;

  /* Validate requested names and build the full desired order. */
  GPtrArray *desired = g_ptr_array_new_with_free_func (g_free);

  for (guint i = 0; ok && ordered_folder_names != NULL &&
       i < ordered_folder_names->len; i++)
    {
      const gchar *folder = g_ptr_array_index (ordered_folder_names, i);
      gboolean found = FALSE;

      for (guint k = 0; k < mods->len; k++)
        {
          CnRedmodMod *mod = g_ptr_array_index (mods, k);

          if (g_strcmp0 (mod->folder_name, folder) == 0)
            found = TRUE;
        }

      if (!found)
        {
          g_set_error (error, G_IO_ERROR, G_IO_ERROR_NOT_FOUND,
                       "REDmod folder '%s' does not exist", folder);
          ok = FALSE;
          break;
        }

      gboolean duplicate = FALSE;

      for (guint k = 0; k < desired->len; k++)
        {
          if (g_strcmp0 (g_ptr_array_index (desired, k), folder) == 0)
            duplicate = TRUE;
        }

      if (duplicate)
        {
          g_set_error (error, G_IO_ERROR, G_IO_ERROR_EXISTS,
                       "REDmod folder '%s' is listed twice", folder);
          ok = FALSE;
          break;
        }

      if (folder[0] == '.' || strchr (folder, '/') != NULL)
        {
          g_set_error (error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT,
                       "Unsafe REDmod folder name '%s'", folder);
          ok = FALSE;
          break;
        }

      g_ptr_array_add (desired, g_strdup (folder));
    }

  if (ok)
    {
      for (guint i = 0; i < mods->len; i++)
        {
          CnRedmodMod *mod = g_ptr_array_index (mods, i);
          gboolean listed = FALSE;

          for (guint k = 0; k < desired->len; k++)
            {
              if (g_strcmp0 (g_ptr_array_index (desired, k),
                             mod->folder_name) == 0)
                listed = TRUE;
            }

          if (!listed)
            g_ptr_array_add (desired, g_strdup (mod->folder_name));
        }
    }

  for (guint i = 0; ok && i < desired->len; i++)
    {
      const gchar *folder = g_ptr_array_index (desired, i);
      const gchar *base = NULL;
      parse_prefix (folder, &base);
      gchar *target = g_strdup_printf ("%03u-%s", (i + 1) * 10, base);

      RedmodRename *rename = g_new0 (RedmodRename, 1);
      rename->original = g_strdup (folder);
      rename->current = g_strdup (folder);
      rename->target = target;
      g_ptr_array_add (renames, rename);
    }

  /* Refuse ambiguous targets before moving anything. */
  for (guint i = 0; ok && i < renames->len; i++)
    {
      RedmodRename *a = g_ptr_array_index (renames, i);

      for (guint j = i + 1; j < renames->len; j++)
        {
          RedmodRename *b = g_ptr_array_index (renames, j);

          if (g_strcmp0 (a->target, b->target) == 0)
            {
              g_set_error (error, G_IO_ERROR, G_IO_ERROR_EXISTS,
                           "REDmod reorder would create '%s' twice", a->target);
              ok = FALSE;
              break;
            }
        }
    }

  /* Phase 1: move every folder to a unique temporary name. */
  for (guint i = 0; ok && i < renames->len; i++)
    {
      RedmodRename *rename = g_ptr_array_index (renames, i);

      if (g_strcmp0 (rename->original, rename->target) == 0)
        continue;

      gchar *template = g_build_filename (mods_dir, ".ncpd-redmod-XXXXXX",
                                          NULL);

      if (g_mkdtemp (template) == NULL)
        {
          g_set_error (error, G_IO_ERROR, g_io_error_from_errno (errno),
                       "Cannot create a temporary REDmod folder name");
          ok = FALSE;
          g_free (template);
          break;
        }

      g_rmdir (template);
      gchar *source = g_build_filename (mods_dir, rename->original, NULL);

      if (ncpd_rename (source, template) != 0)
        {
          g_set_error (error, G_IO_ERROR, g_io_error_from_errno (errno),
                       "Cannot move REDmod folder '%s'", rename->original);
          ok = FALSE;
          g_free (source);
          g_free (template);
          break;
        }

      g_free (source);
      g_free (rename->current);
      rename->current = g_path_get_basename (template);
      rename->moved_to_temp = TRUE;
      g_free (template);
    }

  /* Phase 2: install final names. */
  for (guint i = 0; ok && i < renames->len; i++)
    {
      RedmodRename *rename = g_ptr_array_index (renames, i);

      if (g_strcmp0 (rename->original, rename->target) == 0)
        continue;

      gchar *source = g_build_filename (mods_dir, rename->current, NULL);
      gchar *target = g_build_filename (mods_dir, rename->target, NULL);

      if (ncpd_rename (source, target) != 0)
        {
          g_set_error (error, G_IO_ERROR, g_io_error_from_errno (errno),
                       "Cannot rename REDmod folder to '%s'", rename->target);
          ok = FALSE;
        }
      else
        {
          rename->installed = TRUE;
          g_free (rename->current);
          rename->current = g_strdup (rename->target);
        }

      g_free (source);
      g_free (target);
    }

  if (!ok)
    {
      for (gint i = (gint) renames->len - 1; i >= 0; i--)
        {
          RedmodRename *rename = g_ptr_array_index (renames, (guint) i);

          if (g_strcmp0 (rename->current, rename->original) == 0)
            continue;

          gchar *source = g_build_filename (mods_dir, rename->current, NULL);
          gchar *target = g_build_filename (mods_dir, rename->original, NULL);

          if (g_file_test (source, G_FILE_TEST_EXISTS) &&
              !g_file_test (target, G_FILE_TEST_EXISTS))
            ncpd_rename (source, target);

          g_free (source);
          g_free (target);
        }
    }
  else if (new_names_out != NULL)
    {
      GPtrArray *names = g_ptr_array_new_with_free_func (g_free);

      for (guint i = 0; i < renames->len; i++)
        {
          RedmodRename *rename = g_ptr_array_index (renames, i);
          g_ptr_array_add (names, g_strdup (rename->target));
        }

      *new_names_out = names;
    }

  g_ptr_array_unref (desired);
  g_ptr_array_unref (renames);
  cn_redmod_mods_free (mods);
  g_free (mods_dir);
  return ok;
}
