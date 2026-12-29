#define _DEFAULT_SOURCE

#include "cn-fomod.h"

#include <errno.h>
#include <gio/gio.h>
#include <glib/gstdio.h>
#include <string.h>

typedef struct
{
  CnFomodConfig *config;
  CnFomodGroup *group;
  CnFomodPlugin *plugin;
  gchar *step_name;
  gboolean in_required;
  gboolean in_type;
  gboolean in_description;
  GString *text;
} FomodParseState;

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

static gboolean
safe_relative (const gchar *path)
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

static void
entry_free (CnFomodEntry *entry)
{
  if (entry == NULL)
    return;

  g_free (entry->source);
  g_free (entry->destination);
  g_free (entry);
}

static void
plugin_free (CnFomodPlugin *plugin)
{
  if (plugin == NULL)
    return;

  g_free (plugin->name);
  g_free (plugin->description);
  g_free (plugin->type);
  g_ptr_array_unref (plugin->entries);
  g_free (plugin);
}

static void
group_free (CnFomodGroup *group)
{
  if (group == NULL)
    return;

  g_free (group->step_name);
  g_free (group->name);
  g_free (group->type);
  g_ptr_array_unref (group->plugins);
  g_free (group);
}

void
cn_fomod_free (CnFomodConfig *config)
{
  if (config == NULL)
    return;

  g_ptr_array_unref (config->required);
  g_ptr_array_unref (config->groups);
  g_free (config);
}

static const gchar *
attribute (const gchar **names, const gchar **values, const gchar *name)
{
  if (names == NULL || values == NULL)
    return NULL;

  for (guint i = 0; names[i] != NULL; i++)
    {
      if (g_strcmp0 (names[i], name) == 0)
        return values[i];
    }

  return NULL;
}

static void
parser_start (GMarkupParseContext *context,
              const gchar *element,
              const gchar **names,
              const gchar **values,
              gpointer user_data,
              GError **error)
{
  (void) context;
  (void) error;

  FomodParseState *state = user_data;
  CnFomodConfig *config = state->config;

  if (g_strcmp0 (element, "requiredInstallFiles") == 0)
    {
      state->in_required = TRUE;
    }
  else if (g_strcmp0 (element, "installStep") == 0)
    {
      g_free (state->step_name);
      state->step_name = g_strdup (attribute (names, values, "name"));
    }
  else if (g_strcmp0 (element, "group") == 0 && state->group == NULL)
    {
      state->group = g_new0 (CnFomodGroup, 1);
      state->group->step_name = g_strdup (state->step_name);
      state->group->name = g_strdup (attribute (names, values, "name"));
      state->group->type = g_strdup (attribute (names, values, "type"));
      state->group->plugins = g_ptr_array_new_with_free_func (
        (GDestroyNotify) plugin_free);
      g_ptr_array_add (config->groups, state->group);
    }
  else if (g_strcmp0 (element, "plugin") == 0 && state->group != NULL &&
           state->plugin == NULL)
    {
      state->plugin = g_new0 (CnFomodPlugin, 1);
      state->plugin->name = g_strdup (attribute (names, values, "name"));
      state->plugin->entries = g_ptr_array_new_with_free_func (
        (GDestroyNotify) entry_free);
      g_ptr_array_add (state->group->plugins, state->plugin);
    }
  else if (g_strcmp0 (element, "type") == 0 && state->plugin != NULL &&
           state->plugin->type == NULL)
    {
      const gchar *type_name = attribute (names, values, "name");

      if (type_name != NULL && *type_name != '\0')
        state->plugin->type = g_strdup (type_name);
      else
        {
          state->in_type = TRUE;
          g_string_truncate (state->text, 0);
        }
    }
  else if (g_strcmp0 (element, "description") == 0 &&
           state->plugin != NULL && state->plugin->description == NULL)
    {
      state->in_description = TRUE;
      g_string_truncate (state->text, 0);
    }
  else if (g_strcmp0 (element, "file") == 0 ||
           g_strcmp0 (element, "folder") == 0)
    {
      const gchar *source = attribute (names, values, "source");
      const gchar *destination = attribute (names, values, "destination");

      if (source == NULL || *source == '\0')
        return;

      CnFomodEntry *entry = g_new0 (CnFomodEntry, 1);
      entry->source = normalise_relative (source);
      entry->destination = g_strdup (destination != NULL ? destination : "");
      entry->folder = g_strcmp0 (element, "folder") == 0;

      if (state->in_required)
        g_ptr_array_add (config->required, entry);
      else if (state->plugin != NULL)
        g_ptr_array_add (state->plugin->entries, entry);
      else
        entry_free (entry);
    }
}

static void
parser_end (GMarkupParseContext *context,
            const gchar *element,
            gpointer user_data,
            GError **error)
{
  (void) context;
  (void) error;

  FomodParseState *state = user_data;

  if (g_strcmp0 (element, "type") == 0 && state->in_type)
    {
      state->in_type = FALSE;

      if (state->plugin != NULL && state->plugin->type == NULL)
        state->plugin->type = g_strstrip (g_strdup (state->text->str));
    }
  else if (g_strcmp0 (element, "description") == 0 &&
           state->in_description)
    {
      state->in_description = FALSE;

      if (state->plugin != NULL && state->plugin->description == NULL)
        state->plugin->description = g_strstrip (
          g_strdup (state->text->str));
    }
  else if (g_strcmp0 (element, "plugin") == 0)
    {
      state->plugin = NULL;
    }
  else if (g_strcmp0 (element, "group") == 0)
    {
      state->group = NULL;
    }
  else if (g_strcmp0 (element, "installStep") == 0)
    {
      g_clear_pointer (&state->step_name, g_free);
    }
  else if (g_strcmp0 (element, "requiredInstallFiles") == 0)
    {
      state->in_required = FALSE;
    }
}

static void
parser_text (GMarkupParseContext *context,
             const gchar *text,
             gsize length,
             gpointer user_data,
             GError **error)
{
  (void) context;
  (void) error;

  FomodParseState *state = user_data;

  if (state->in_type || state->in_description)
    g_string_append_len (state->text, text, (gssize) length);
}

CnFomodConfig *
cn_fomod_load_data (const gchar *data, gssize length, GError **error)
{
  if (data == NULL)
    {
      g_set_error_literal (error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA,
                           "FOMOD config is empty");
      return NULL;
    }

  CnFomodConfig *config = g_new0 (CnFomodConfig, 1);
  config->required = g_ptr_array_new_with_free_func (
    (GDestroyNotify) entry_free);
  config->groups = g_ptr_array_new_with_free_func (
    (GDestroyNotify) group_free);

  FomodParseState state = {
    .config = config,
    .text = g_string_new (NULL),
  };
  GMarkupParser parser = {
    .start_element = parser_start,
    .end_element = parser_end,
    .text = parser_text,
  };
  GMarkupParseContext *context = g_markup_parse_context_new (
    &parser, G_MARKUP_TREAT_CDATA_AS_TEXT, &state, NULL);
  gboolean ok = g_markup_parse_context_parse (context, data, length, error) &&
                g_markup_parse_context_end_parse (context, error);

  g_markup_parse_context_free (context);
  g_string_free (state.text, TRUE);
  g_free (state.step_name);

  if (!ok)
    {
      cn_fomod_free (config);
      return NULL;
    }

  return config;
}

CnFomodConfig *
cn_fomod_load_file (const gchar *path, GError **error)
{
  gchar *contents = NULL;
  gsize length = 0;

  if (!g_file_get_contents (path, &contents, &length, error))
    return NULL;

  CnFomodConfig *config = cn_fomod_load_data (contents, (gssize) length,
                                              error);
  g_free (contents);
  return config;
}

gchar *
cn_fomod_plugin_key (guint group, guint plugin)
{
  return g_strdup_printf ("g%u:p%u", group, plugin);
}

static gboolean
plugin_unusable (CnFomodPlugin *plugin)
{
  return plugin != NULL && plugin->type != NULL &&
         g_ascii_strcasecmp (plugin->type, "NotUsable") == 0;
}

static gboolean
plugin_is_recommended (CnFomodPlugin *plugin)
{
  return plugin != NULL && plugin->type != NULL &&
         (g_ascii_strcasecmp (plugin->type, "Recommended") == 0 ||
          g_ascii_strcasecmp (plugin->type, "Required") == 0);
}

gboolean
cn_fomod_group_is_exclusive (CnFomodGroup *group)
{
  if (group == NULL || group->type == NULL)
    return FALSE;

  return g_ascii_strcasecmp (group->type, "SelectExactlyOne") == 0 ||
         g_ascii_strcasecmp (group->type, "SelectAtLeastOne") == 0;
}

GPtrArray *
cn_fomod_default_selection (CnFomodConfig *config)
{
  GPtrArray *selected = g_ptr_array_new_with_free_func (g_free);

  if (config == NULL)
    return selected;

  for (guint gi = 0; gi < config->groups->len; gi++)
    {
      CnFomodGroup *group = g_ptr_array_index (config->groups, gi);
      gboolean all = group->type != NULL &&
                     g_ascii_strcasecmp (group->type, "SelectAll") == 0;
      gboolean any_recommended = FALSE;
      gboolean any_selected = FALSE;

      for (guint pi = 0; pi < group->plugins->len; pi++)
        {
          CnFomodPlugin *plugin = g_ptr_array_index (group->plugins, pi);

          if (!plugin_unusable (plugin) && plugin_is_recommended (plugin))
            any_recommended = TRUE;
        }

      for (guint pi = 0; pi < group->plugins->len; pi++)
        {
          CnFomodPlugin *plugin = g_ptr_array_index (group->plugins, pi);

          if (plugin_unusable (plugin))
            continue;

          gboolean take = all || plugin_is_recommended (plugin);

          if (!take && !any_recommended && !any_selected &&
              cn_fomod_group_is_exclusive (group))
            take = TRUE;

          if (!take)
            continue;

          any_selected = TRUE;
          g_ptr_array_add (selected, cn_fomod_plugin_key (gi, pi));
        }
    }

  return selected;
}

static gboolean
copy_regular (const gchar *source, const gchar *dest, GError **error)
{
  gchar *parent = g_path_get_dirname (dest);

  if (g_mkdir_with_parents (parent, 0755) != 0)
    {
      g_set_error (error, G_IO_ERROR, g_io_error_from_errno (errno),
                   "Cannot create '%s'", parent);
      g_free (parent);
      return FALSE;
    }

  g_free (parent);

  GFile *from = g_file_new_for_path (source);
  GFile *to = g_file_new_for_path (dest);
  gboolean ok = g_file_copy (from, to,
                             G_FILE_COPY_OVERWRITE |
                             G_FILE_COPY_NOFOLLOW_SYMLINKS,
                             NULL, NULL, NULL, error);

  if (ok)
    {
      GStatBuf st;

      if (g_stat (source, &st) == 0)
        g_chmod (dest, st.st_mode & 0777);
    }

  g_object_unref (from);
  g_object_unref (to);
  return ok;
}

static gboolean
copy_tree (const gchar *source, const gchar *dest, GError **error)
{
  GStatBuf st;

  if (g_lstat (source, &st) != 0)
    {
      g_set_error (error, G_IO_ERROR, g_io_error_from_errno (errno),
                   "Cannot read '%s'", source);
      return FALSE;
    }

  if (S_ISLNK (st.st_mode))
    {
      g_set_error (error, G_IO_ERROR, G_IO_ERROR_PERMISSION_DENIED,
                   "Refusing to copy symlink '%s'", source);
      return FALSE;
    }

  if (S_ISDIR (st.st_mode))
    {
      if (g_mkdir_with_parents (dest, 0755) != 0)
        {
          g_set_error (error, G_IO_ERROR, g_io_error_from_errno (errno),
                       "Cannot create '%s'", dest);
          return FALSE;
        }

      GDir *dir = g_dir_open (source, 0, error);

      if (dir == NULL)
        return FALSE;

      gboolean ok = TRUE;
      const gchar *name;

      while (ok && (name = g_dir_read_name (dir)) != NULL)
        {
          gchar *from = g_build_filename (source, name, NULL);
          gchar *to = g_build_filename (dest, name, NULL);

          ok = copy_tree (from, to, error);
          g_free (from);
          g_free (to);
        }

      g_dir_close (dir);
      return ok;
    }

  if (S_ISREG (st.st_mode))
    return copy_regular (source, dest, error);

  return TRUE;
}

static gboolean
copy_entry (CnFomodEntry *entry,
            const gchar *source_root,
            const gchar *dest_root,
            GError **error)
{
  gchar *relative = normalise_relative (entry->source);

  if (relative == NULL || !safe_relative (relative))
    {
      g_set_error (error, G_IO_ERROR, G_IO_ERROR_PERMISSION_DENIED,
                   "FOMOD references an unsafe source path");
      g_free (relative);
      return FALSE;
    }

  gchar *source = g_build_filename (source_root, relative, NULL);
  g_free (relative);

  if (!g_file_test (source, G_FILE_TEST_EXISTS))
    {
      gchar *gamedata = g_build_filename (source_root, "gamedata", NULL);
      gchar *alternative = g_build_filename (gamedata, entry->source, NULL);
      g_free (gamedata);

      if (g_file_test (alternative, G_FILE_TEST_EXISTS))
        {
          g_free (source);
          source = alternative;
        }
      else
        {
          g_free (alternative);
          g_set_error (error, G_IO_ERROR, G_IO_ERROR_NOT_FOUND,
                       "FOMOD source is missing: %s", entry->source);
          g_free (source);
          return FALSE;
        }
    }

  gchar *relative_dest = normalise_relative (entry->destination);
  gchar *dest = NULL;

  if (relative_dest == NULL || *relative_dest == '\0' ||
      g_strcmp0 (relative_dest, ".") == 0)
    dest = g_strdup (dest_root);
  else
    {
      if (!safe_relative (relative_dest))
        {
          g_set_error (error, G_IO_ERROR, G_IO_ERROR_PERMISSION_DENIED,
                       "FOMOD references an unsafe destination path");
          g_free (relative_dest);
          g_free (source);
          return FALSE;
        }

      dest = g_build_filename (dest_root, relative_dest, NULL);
    }

  gboolean ok = entry->folder ? copy_tree (source, dest, error)
                              : copy_regular (source, dest, error);

  g_free (dest);
  g_free (relative_dest);
  g_free (source);
  return ok;
}

gboolean
cn_fomod_apply_selection (CnFomodConfig *config,
                          const gchar *source_root,
                          const gchar *dest_root,
                          GPtrArray *selected_keys,
                          GError **error)
{
  if (config == NULL || source_root == NULL || dest_root == NULL)
    {
      g_set_error_literal (error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT,
                           "FOMOD config, source and destination required");
      return FALSE;
    }

  GPtrArray *owned_selection = NULL;

  if (selected_keys == NULL)
    {
      owned_selection = cn_fomod_default_selection (config);
      selected_keys = owned_selection;
    }

  GPtrArray *entries = g_ptr_array_new ();

  for (guint i = 0; i < config->required->len; i++)
    g_ptr_array_add (entries, g_ptr_array_index (config->required, i));

  for (guint gi = 0; gi < config->groups->len; gi++)
    {
      CnFomodGroup *group = g_ptr_array_index (config->groups, gi);

      for (guint pi = 0; pi < group->plugins->len; pi++)
        {
          CnFomodPlugin *plugin = g_ptr_array_index (group->plugins, pi);
          gchar *key = cn_fomod_plugin_key (gi, pi);
          gboolean selected = FALSE;

          for (guint k = 0; k < selected_keys->len; k++)
            {
              if (g_strcmp0 (g_ptr_array_index (selected_keys, k), key) == 0)
                {
                  selected = TRUE;
                  break;
                }
            }

          g_free (key);

          if (!selected || plugin_unusable (plugin))
            continue;

          for (guint ei = 0; ei < plugin->entries->len; ei++)
            g_ptr_array_add (entries, g_ptr_array_index (plugin->entries, ei));
        }
    }

  gboolean ok = TRUE;

  for (guint i = 0; i < entries->len && ok; i++)
    ok = copy_entry (g_ptr_array_index (entries, i), source_root, dest_root,
                     error);

  g_ptr_array_unref (entries);

  if (owned_selection != NULL)
    g_ptr_array_unref (owned_selection);

  return ok;
}
