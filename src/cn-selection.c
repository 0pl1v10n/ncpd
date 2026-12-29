#include "cn-selection.h"

#include "cn-legacy.h"
#include "cn-mods.h"
#include "cn-util.h"

#include <errno.h>
#include <glib/gstdio.h>
#include <json-glib/json-glib.h>
#include <string.h>

static gboolean
array_contains (GPtrArray *array, const gchar *value)
{
  if (array == NULL)
    return FALSE;

  for (guint i = 0; i < array->len; i++)
    {
      if (g_strcmp0 (g_ptr_array_index (array, i), value) == 0)
        return TRUE;
    }

  return FALSE;
}

static void
array_add (GPtrArray *array, const gchar *value)
{
  if (value != NULL && *value != '\0' && !array_contains (array, value))
    g_ptr_array_add (array, g_strdup (value));
}

static void
array_remove (GPtrArray *array, const gchar *value)
{
  if (array == NULL || value == NULL)
    return;

  for (guint i = 0; i < array->len; i++)
    {
      if (g_strcmp0 (g_ptr_array_index (array, i), value) == 0)
        {
          g_ptr_array_remove_index (array, i);
          return;
        }
    }
}

static GPtrArray *
array_new (void)
{
  return g_ptr_array_new_with_free_func (g_free);
}

gchar *
cn_selection_default_path (void)
{
  const gchar *override = cn_env_override ("SETTINGS_FILE");

  if (override != NULL && *override != '\0')
    {
      /* Keep test/development selection data next to an overridden settings
       * file instead of touching the real user config directory. */
      gchar *dir = g_path_get_dirname (override);
      gchar *path = g_build_filename (dir, "selection.json", NULL);
      g_free (dir);
      return path;
    }

  return g_build_filename (g_get_user_config_dir (), "ncpd",
                           "selection.json", NULL);
}

gchar *
cn_selection_legacy_path (void)
{
  return cn_legacy_config_path ("selection.json");
}

CnSelection *
cn_selection_new (void)
{
  CnSelection *selection = g_new0 (CnSelection, 1);

  selection->playstyle_id = g_strdup ("");
  selection->groups = array_new ();
  selection->enabled_mods = array_new ();
  selection->disabled_mods = array_new ();
  selection->load_order = array_new ();

  return selection;
}

void
cn_selection_free (CnSelection *selection)
{
  if (selection == NULL)
    return;

  g_free (selection->playstyle_id);
  g_ptr_array_unref (selection->groups);
  g_ptr_array_unref (selection->enabled_mods);
  g_ptr_array_unref (selection->disabled_mods);
  g_ptr_array_unref (selection->load_order);
  g_free (selection);
}

gboolean
cn_selection_has_group (CnSelection *selection, const gchar *id)
{
  return selection != NULL && array_contains (selection->groups, id);
}

gboolean
cn_selection_has_enabled_mod (CnSelection *selection, const gchar *key)
{
  return selection != NULL && array_contains (selection->enabled_mods, key);
}

gboolean
cn_selection_has_disabled_mod (CnSelection *selection, const gchar *key)
{
  return selection != NULL && array_contains (selection->disabled_mods, key);
}

void
cn_selection_set_group (CnSelection *selection, const gchar *id, gboolean enabled)
{
  if (selection == NULL || id == NULL)
    return;

  if (enabled)
    array_add (selection->groups, id);
  else
    array_remove (selection->groups, id);
}

void
cn_selection_set_mod (CnSelection *selection, const gchar *key, gboolean enabled)
{
  if (selection == NULL || key == NULL)
    return;

  if (enabled)
    {
      array_remove (selection->disabled_mods, key);
      array_add (selection->enabled_mods, key);
    }
  else
    {
      array_remove (selection->enabled_mods, key);
      array_add (selection->disabled_mods, key);
    }
}

void
cn_selection_preserve_custom_mods (CnSelection *target, CnSelection *source)
{
  if (target == NULL || source == NULL || target == source)
    return;

  for (guint i = 0; source->disabled_mods != NULL &&
       i < source->disabled_mods->len; i++)
    {
      const gchar *key = g_ptr_array_index (source->disabled_mods, i);

      if (cn_mod_is_custom_key (key))
        cn_selection_set_mod (target, key, FALSE);
    }

  for (guint i = 0; source->enabled_mods != NULL &&
       i < source->enabled_mods->len; i++)
    {
      const gchar *key = g_ptr_array_index (source->enabled_mods, i);

      if (cn_mod_is_custom_key (key) &&
          !array_contains (target->disabled_mods, key))
        cn_selection_set_mod (target, key, TRUE);
    }

  for (guint i = 0; source->load_order != NULL && i < source->load_order->len; i++)
    {
      const gchar *key = g_ptr_array_index (source->load_order, i);

      if (cn_mod_is_custom_key (key))
        array_add (target->load_order, key);
    }
}

void
cn_selection_set_load_order (CnSelection *selection, GPtrArray *order)
{
  if (selection == NULL || selection->load_order == NULL)
    return;

  g_ptr_array_set_size (selection->load_order, 0);

  for (guint i = 0; order != NULL && i < order->len; i++)
    array_add (selection->load_order, g_ptr_array_index (order, i));
}

void
cn_selection_move_in_load_order (CnSelection *selection,
                                 const gchar *key,
                                 gint delta,
                                 GPtrArray *all_keys)
{
  if (selection == NULL || selection->load_order == NULL || key == NULL ||
      delta == 0)
    return;

  /* Build a complete order first so unlisted mods have stable positions. */
  for (guint i = 0; all_keys != NULL && i < all_keys->len; i++)
    array_add (selection->load_order, g_ptr_array_index (all_keys, i));

  guint index = G_MAXUINT;

  for (guint i = 0; i < selection->load_order->len; i++)
    {
      if (g_strcmp0 (g_ptr_array_index (selection->load_order, i), key) == 0)
        {
          index = i;
          break;
        }
    }

  if (index == G_MAXUINT)
    return;

  gint target = (gint) index + delta;

  if (target < 0 || target >= (gint) selection->load_order->len)
    return;

  gpointer moved = g_ptr_array_steal_index (selection->load_order, index);
  g_ptr_array_insert (selection->load_order, target, moved);
}

CnSelection *
cn_selection_for_playstyle (CnPack *pack, const gchar *playstyle_id)
{
  CnSelection *selection = cn_selection_new ();

  if (playstyle_id != NULL)
    {
      g_free (selection->playstyle_id);
      selection->playstyle_id = g_strdup (playstyle_id);
    }

  if (pack == NULL)
    return selection;

  CnPackPlaystyle *style = NULL;

  for (guint i = 0; i < pack->playstyles->len; i++)
    {
      CnPackPlaystyle *candidate = g_ptr_array_index (pack->playstyles, i);

      if (g_strcmp0 (candidate->id, playstyle_id) == 0)
        {
          style = candidate;
          break;
        }
    }

  if (style == NULL && pack->playstyles->len > 0)
    {
      style = g_ptr_array_index (pack->playstyles, 0);
      g_free (selection->playstyle_id);
      selection->playstyle_id = g_strdup (style->id);
    }

  if (style != NULL)
    {
      for (guint i = 0; i < style->enabled_groups->len; i++)
        array_add (selection->groups, g_ptr_array_index (style->enabled_groups, i));

      for (guint i = 0; i < style->enabled_mods->len; i++)
        array_add (selection->enabled_mods, g_ptr_array_index (style->enabled_mods, i));
    }

  return selection;
}

/* ------------------------------------------------------------------------- */
/* JSON                                                                      */
/* ------------------------------------------------------------------------- */

static GPtrArray *
parse_array (JsonObject *object, const gchar *member)
{
  GPtrArray *result = array_new ();
  JsonNode *node = json_object_get_member (object, member);

  if (node == NULL || !JSON_NODE_HOLDS_ARRAY (node))
    return result;

  JsonArray *array = json_node_get_array (node);
  guint length = json_array_get_length (array);

  for (guint i = 0; i < length; i++)
    {
      const gchar *value = json_array_get_string_element (array, i);

      if (value != NULL)
        array_add (result, value);
    }

  return result;
}

CnSelection *
cn_selection_load (const gchar *path)
{
  if (path == NULL || !g_file_test (path, G_FILE_TEST_IS_REGULAR))
    return NULL;

  JsonParser *parser = json_parser_new ();

  if (!json_parser_load_from_file (parser, path, NULL))
    {
      g_object_unref (parser);
      return NULL;
    }

  JsonNode *root = json_parser_get_root (parser);

  if (root == NULL || !JSON_NODE_HOLDS_OBJECT (root))
    {
      g_object_unref (parser);
      return NULL;
    }

  JsonObject *object = json_node_get_object (root);
  CnSelection *selection = cn_selection_new ();

  if (json_object_has_member (object, "playstyle"))
    {
      JsonNode *node = json_object_get_member (object, "playstyle");

      if (node != NULL && JSON_NODE_HOLDS_VALUE (node) &&
          json_node_get_value_type (node) == G_TYPE_STRING)
        {
          g_free (selection->playstyle_id);
          selection->playstyle_id = g_strdup (json_node_get_string (node));
        }
    }

  g_ptr_array_unref (selection->groups);
  g_ptr_array_unref (selection->enabled_mods);
  g_ptr_array_unref (selection->disabled_mods);
  g_ptr_array_unref (selection->load_order);

  selection->groups = parse_array (object, "groups");
  selection->enabled_mods = parse_array (object, "enabled_mods");
  selection->disabled_mods = parse_array (object, "disabled_mods");
  selection->load_order = parse_array (object, "load_order");

  g_object_unref (parser);

  return selection;
}

static void
builder_add_string_array (JsonBuilder *builder,
                          const gchar *member,
                          GPtrArray *values)
{
  json_builder_set_member_name (builder, member);
  json_builder_begin_array (builder);

  for (guint i = 0; values != NULL && i < values->len; i++)
    json_builder_add_string_value (builder, g_ptr_array_index (values, i));

  json_builder_end_array (builder);
}

gboolean
cn_selection_save (CnSelection *selection, const gchar *path, GError **error)
{
  if (selection == NULL || path == NULL)
    {
      g_set_error_literal (error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT,
                           "Selection or path is not set");
      return FALSE;
    }

  JsonBuilder *builder = json_builder_new ();

  json_builder_begin_object (builder);
  json_builder_set_member_name (builder, "schema_version");
  json_builder_add_int_value (builder, 1);
  json_builder_set_member_name (builder, "playstyle");
  json_builder_add_string_value (builder,
                                 selection->playstyle_id != NULL
                                   ? selection->playstyle_id : "");
  builder_add_string_array (builder, "groups", selection->groups);
  builder_add_string_array (builder, "enabled_mods", selection->enabled_mods);
  builder_add_string_array (builder, "disabled_mods", selection->disabled_mods);
  builder_add_string_array (builder, "load_order", selection->load_order);
  json_builder_end_object (builder);

  JsonNode *root = json_builder_get_root (builder);
  JsonGenerator *generator = json_generator_new ();
  json_generator_set_root (generator, root);
  json_generator_set_pretty (generator, TRUE);

  gchar *directory = g_path_get_dirname (path);
  gboolean ok = TRUE;

  if (g_mkdir_with_parents (directory, 0755) != 0)
    {
      g_set_error (error, G_IO_ERROR, g_io_error_from_errno (errno),
                   "Cannot create directory '%s'", directory);
      ok = FALSE;
    }
  else
    {
      ok = json_generator_to_file (generator, path, error);
    }

  g_free (directory);
  g_object_unref (generator);
  json_node_free (root);
  g_object_unref (builder);

  return ok;
}
