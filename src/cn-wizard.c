#define _DEFAULT_SOURCE

#include "cn-wizard.h"

#include "cn-filemap.h"

#include <errno.h>
#include <gio/gio.h>
#include <glib/gstdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

/* ------------------------------------------------------------------------- */
/* Small helpers                                                             */
/* ------------------------------------------------------------------------- */

static void
wizard_option_free (CnWizardOption *option)
{
  if (option == NULL)
    return;

  g_free (option->id);
  g_free (option->label);
  g_free (option->description);
  g_free (option);
}

static void
wizard_group_free (CnWizardGroup *group)
{
  if (group == NULL)
    return;

  g_free (group->name);
  g_free (group->description);
  g_ptr_array_unref (group->options);
  g_free (group);
}

const gchar *
cn_wizard_kind_name (CnWizardKind kind)
{
  switch (kind)
    {
    case CN_WIZARD_FOMOD:  return "FOMOD";
    case CN_WIZARD_BAIN:   return "BAIN";
    case CN_WIZARD_BUNDLE: return "Bundle";
    case CN_WIZARD_PLAIN:
    default:               return "Plain";
    }
}

static gboolean
has_layout_marker (const gchar *dir)
{
  static const gchar *const markers[] = {
    "archive", "r6", "bin", "red4ext", "engine", "mods", "tools", NULL
  };

  for (guint i = 0; markers[i] != NULL; i++)
    {
      gchar *path = g_build_filename (dir, markers[i], NULL);
      gboolean found = g_file_test (path, G_FILE_TEST_IS_DIR);
      g_free (path);

      if (found)
        return TRUE;
    }

  return FALSE;
}

static gboolean
is_ignored_name (const gchar *name)
{
  if (name == NULL || *name == '\0' || name[0] == '.')
    return TRUE;

  return g_ascii_strcasecmp (name, "__MACOSX") == 0 ||
         g_ascii_strcasecmp (name, "fomod") == 0 ||
         g_ascii_strcasecmp (name, "docs") == 0 ||
         g_ascii_strcasecmp (name, "images") == 0 ||
         g_ascii_strcasecmp (name, "screenshots") == 0 ||
         g_ascii_strcasecmp (name, "package.txt") == 0 ||
         g_ascii_strcasecmp (name, "meta.ini") == 0 ||
         g_str_has_prefix (name, "--");
}

static gchar *
sanitise_folder_name (const gchar *name)
{
  if (name == NULL || *name == '\0')
    return g_strdup ("Nexus Mod");

  GString *out = g_string_new (NULL);

  for (const gchar *p = name; *p != '\0'; p++)
    {
      if (*p == '/' || *p == '\\' || *p == ':' || g_ascii_iscntrl (*p))
        g_string_append_c (out, '_');
      else
        g_string_append_c (out, *p);
    }

  gchar *result = g_strstrip (g_string_free (out, FALSE));
  const gchar *start = result;

  while (*start == '.')
    start++;

  gchar *trimmed = g_strdup (start);
  gsize len = strlen (trimmed);

  while (len > 0 && (trimmed[len - 1] == '.' || trimmed[len - 1] == ' '))
    trimmed[--len] = '\0';

  g_free (result);
  result = trimmed;

  if (*result == '\0' || g_strcmp0 (result, ".") == 0 ||
      g_strcmp0 (result, "..") == 0)
    {
      g_free (result);
      return g_strdup ("Nexus Mod");
    }

  return result;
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
copy_tree_internal (const gchar *source,
                    const gchar *dest,
                    gboolean skip_manager_metadata,
                    GError **error)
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
          if (skip_manager_metadata &&
              (g_ascii_strcasecmp (name, "meta.ini") == 0 ||
               g_ascii_strcasecmp (name, "package.txt") == 0 ||
               g_ascii_strcasecmp (name, "fomod") == 0))
            continue;

          gchar *from = g_build_filename (source, name, NULL);
          gchar *to = g_build_filename (dest, name, NULL);

          ok = copy_tree_internal (from, to, FALSE, error);
          g_free (from);
          g_free (to);
        }

      g_dir_close (dir);
      return ok;
    }

  if (S_ISREG (st.st_mode))
    return copy_regular (source, dest, error);

  /* Device nodes, sockets and fifos never belong in a mod. */
  return TRUE;
}

/* Parse a BAIN numeric prefix ("00 Core", "01a Variant", "10_patch"). */
static gboolean
bain_prefix_number (const gchar *name, guint *number_out)
{
  if (name == NULL || !g_ascii_isdigit (name[0]))
    return FALSE;

  guint value = 0;
  const gchar *p = name;

  while (g_ascii_isdigit (*p))
    {
      value = value * 10 + (guint) (*p - '0');
      p++;
    }

  while (g_ascii_isalpha (*p))
    p++;

  /* A numeric prefix must be separated from the label. A folder named just
   * "2024" is not a BAIN package marker. */
  if (*p != '\0' && *p != ' ' && *p != '_' && *p != '-' && *p != '.')
    return FALSE;

  if (number_out != NULL)
    *number_out = value;

  return TRUE;
}

static gchar *
bain_display_name (const gchar *name)
{
  const gchar *p = name;

  while (g_ascii_isdigit (*p) || g_ascii_isalpha (*p))
    p++;

  while (*p == ' ' || *p == '_' || *p == '-' || *p == '.')
    p++;

  const gchar *trimmed = *p != '\0' ? p : name;
  return g_strstrip (g_strdup (trimmed));
}

static void
add_option (CnWizardGroup *group,
            const gchar *id,
            const gchar *label,
            const gchar *description,
            gboolean selected,
            gboolean disabled)
{
  CnWizardOption *option = g_new0 (CnWizardOption, 1);
  option->id = g_strdup (id);
  option->label = g_strdup (label != NULL && *label != '\0' ? label : id);
  option->description = description != NULL ? g_strdup (description)
                                            : g_strdup ("");
  option->selected = selected && !disabled;
  option->disabled = disabled;
  g_ptr_array_add (group->options, option);
}

static CnWizardGroup *
add_group (CnWizard *wizard, const gchar *name, const gchar *description,
           gboolean multi)
{
  CnWizardGroup *group = g_new0 (CnWizardGroup, 1);
  group->name = g_strdup (name != NULL && *name != '\0' ? name : "Options");
  group->description = g_strdup (description != NULL ? description : "");
  group->multi = multi;
  group->options = g_ptr_array_new_with_free_func (
    (GDestroyNotify) wizard_option_free);
  g_ptr_array_add (wizard->groups, group);
  return group;
}

static gboolean
array_contains_string (GPtrArray *array, const gchar *value)
{
  for (guint i = 0; array != NULL && i < array->len; i++)
    {
      if (g_strcmp0 (g_ptr_array_index (array, i), value) == 0)
        return TRUE;
    }

  return FALSE;
}

/* ------------------------------------------------------------------------- */
/* Inspection                                                                */
/* ------------------------------------------------------------------------- */

static gboolean
build_fomod_groups (CnWizard *wizard, GError **error)
{
  wizard->fomod = cn_fomod_load_file (wizard->fomod_config_path, error);

  if (wizard->fomod == NULL)
    return FALSE;

  GPtrArray *defaults = cn_fomod_default_selection (wizard->fomod);

  for (guint gi = 0; gi < wizard->fomod->groups->len; gi++)
    {
      CnFomodGroup *source = g_ptr_array_index (wizard->fomod->groups, gi);
      gchar *title = source->step_name != NULL && *source->step_name != '\0'
                       ? g_strdup_printf ("%s — %s", source->step_name,
                                          source->name != NULL
                                            ? source->name : "Options")
                       : g_strdup (source->name != NULL ? source->name
                                                        : "Options");
      CnWizardGroup *group = add_group (
        wizard, title,
        source->type != NULL ? source->type : "Select exactly one", FALSE);

      group->multi = !cn_fomod_group_is_exclusive (source);

      if (source->type != NULL &&
          (g_ascii_strcasecmp (source->type, "SelectAll") == 0 ||
           g_ascii_strcasecmp (source->type, "SelectAny") == 0))
        group->multi = TRUE;

      for (guint pi = 0; pi < source->plugins->len; pi++)
        {
          CnFomodPlugin *plugin = g_ptr_array_index (source->plugins, pi);
          gchar *key = cn_fomod_plugin_key (gi, pi);
          gboolean unusable = plugin->type != NULL &&
                              g_ascii_strcasecmp (plugin->type,
                                                  "NotUsable") == 0;
          gboolean selected = !unusable &&
                              array_contains_string (defaults, key);

          add_option (group, key,
                      plugin->name != NULL ? plugin->name : "Plugin",
                      plugin->description,
                      selected, unusable);
          g_free (key);
        }

      g_free (title);

      if (group->options->len == 0)
        {
          g_ptr_array_remove (wizard->groups, group);
          wizard_group_free (group);
        }
    }

  g_ptr_array_unref (defaults);
  return TRUE;
}

static gchar *
unwrap_single_folder (const gchar *root)
{
  GDir *dir = g_dir_open (root, 0, NULL);

  if (dir == NULL)
    return g_strdup (root);

  const gchar *only = NULL;
  guint count = 0;
  const gchar *name;

  while ((name = g_dir_read_name (dir)) != NULL)
    {
      if (name[0] == '.')
        continue;

      count++;

      if (count == 1)
        only = name;
    }

  gchar *result = NULL;

  if (count == 1 && only != NULL &&
      g_ascii_strcasecmp (only, "fomod") != 0 &&
      g_ascii_strcasecmp (only, "__MACOSX") != 0)
    {
      gchar *child = g_build_filename (root, only, NULL);

      if (g_file_test (child, G_FILE_TEST_IS_DIR) &&
          !has_layout_marker (root))
        result = g_strdup (child);
      else
        g_free (child);
    }

  g_dir_close (dir);
  return result != NULL ? result : g_strdup (root);
}

static gboolean
detect_bain (CnWizard *wizard)
{
  gchar *root = unwrap_single_folder (wizard->extract_root);

  if (has_layout_marker (root))
    {
      g_free (root);
      return FALSE;
    }

  GPtrArray *names = g_ptr_array_new_with_free_func (g_free);
  GDir *dir = g_dir_open (root, 0, NULL);

  if (dir == NULL)
    {
      g_free (root);
      g_ptr_array_unref (names);
      return FALSE;
    }

  const gchar *name;

  while ((name = g_dir_read_name (dir)) != NULL)
    {
      if (is_ignored_name (name))
        continue;

      gchar *path = g_build_filename (root, name, NULL);
      gboolean is_dir = g_file_test (path, G_FILE_TEST_IS_DIR);
      g_free (path);

      if (!is_dir)
        continue;

      guint number = 0;

      if (bain_prefix_number (name, &number))
        g_ptr_array_add (names, g_strdup (name));
    }

  g_dir_close (dir);

  if (names->len < 2)
    {
      g_ptr_array_unref (names);
      g_free (root);
      return FALSE;
    }

  /* Insertion sort by name so "00" precedes "10". */
  for (guint i = 1; i < names->len; i++)
    {
      gchar *key = g_ptr_array_index (names, i);

      for (guint j = i; j > 0; j--)
        {
          gchar *prev = g_ptr_array_index (names, j - 1);

          if (g_ascii_strcasecmp (prev, key) <= 0)
            break;

          g_ptr_array_index (names, j) = prev;
          g_ptr_array_index (names, j - 1) = key;
        }
    }

  CnWizardGroup *group = add_group (
    wizard, "BAIN sub-packages",
    "Expandable BAIN package: later numbered packages override earlier ones.",
    TRUE);

  for (guint i = 0; i < names->len; i++)
    {
      const gchar *pkg = g_ptr_array_index (names, i);
      guint number = 0;
      gboolean selected = bain_prefix_number (pkg, &number) && number == 0;
      gchar *label = bain_display_name (pkg);
      gchar *desc = g_strdup_printf ("Sub-package folder: %s", pkg);
      add_option (group, pkg, label, desc, selected, FALSE);
      g_free (desc);
      g_free (label);
    }

  wizard->kind = CN_WIZARD_BAIN;
  g_free (wizard->content_root);
  wizard->content_root = g_strdup (root);
  g_ptr_array_unref (names);
  g_free (root);
  return TRUE;
}

static gint
string_ptr_compare (gconstpointer a, gconstpointer b)
{
  const gchar *sa = *(const gchar * const *) a;
  const gchar *sb = *(const gchar * const *) b;
  return g_strcmp0 (sa, sb);
}

static gboolean
detect_bundle (CnWizard *wizard)
{
  gchar *root = g_strdup (wizard->extract_root);

  for (guint depth = 0; depth < 2; depth++)
    {
      if (has_layout_marker (root))
        break;

      gchar *next = unwrap_single_folder (root);

      if (g_strcmp0 (next, root) == 0)
        {
          g_free (next);
          break;
        }

      g_free (root);
      root = next;
    }

  if (has_layout_marker (root))
    {
      g_free (root);
      return FALSE;
    }

  GDir *dir = g_dir_open (root, 0, NULL);

  if (dir == NULL)
    {
      g_free (root);
      return FALSE;
    }

  GPtrArray *candidates = g_ptr_array_new_with_free_func (g_free);
  const gchar *name;

  while ((name = g_dir_read_name (dir)) != NULL)
    {
      if (is_ignored_name (name))
        continue;

      gchar *child = g_build_filename (root, name, NULL);
      gboolean is_dir = g_file_test (child, G_FILE_TEST_IS_DIR);
      gchar *marker = g_build_filename (child, "meta.ini", NULL);

      if (is_dir &&
          (has_layout_marker (child) ||
           g_file_test (marker, G_FILE_TEST_IS_REGULAR)))
        g_ptr_array_add (candidates, g_strdup (name));

      g_free (marker);
      g_free (child);
    }

  g_dir_close (dir);

  if (candidates->len < 2)
    {
      g_ptr_array_unref (candidates);
      g_free (root);
      return FALSE;
    }

  g_ptr_array_sort (candidates, string_ptr_compare);

  CnWizardGroup *group = add_group (
    wizard, "Bundle contents",
    "Independent mod roots inside this archive. Each selected root installs as "
    "its own mod folder.",
    TRUE);

  for (guint i = 0; i < candidates->len; i++)
    {
      const gchar *candidate = g_ptr_array_index (candidates, i);
      add_option (group, candidate, candidate,
                  "Independent mod root", TRUE, FALSE);
    }

  wizard->kind = CN_WIZARD_BUNDLE;
  g_free (wizard->content_root);
  wizard->content_root = g_strdup (root);
  g_ptr_array_unref (candidates);
  g_free (root);
  return TRUE;
}

static gchar *
find_fomod_config (const gchar *dir, guint depth)
{
  if (dir == NULL || depth > 3)
    return NULL;

  gchar *candidate = g_build_filename (dir, "fomod", "ModuleConfig.xml",
                                       NULL);

  if (g_file_test (candidate, G_FILE_TEST_IS_REGULAR))
    return candidate;

  g_free (candidate);

  if (depth == 3)
    return NULL;

  GDir *handle = g_dir_open (dir, 0, NULL);

  if (handle == NULL)
    return NULL;

  gchar *found = NULL;
  const gchar *name;

  while (found == NULL && (name = g_dir_read_name (handle)) != NULL)
    {
      if (name[0] == '.' || g_ascii_strcasecmp (name, "__MACOSX") == 0 ||
          g_ascii_strcasecmp (name, "fomod") == 0)
        continue;

      gchar *child = g_build_filename (dir, name, NULL);

      if (g_file_test (child, G_FILE_TEST_IS_DIR))
        found = find_fomod_config (child, depth + 1);

      g_free (child);
    }

  g_dir_close (handle);
  return found;
}

CnWizard *
cn_wizard_new (const gchar *archive, GError **error)
{
  if (archive == NULL || *archive == '\0')
    {
      g_set_error_literal (error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT,
                           "Archive path is required");
      return NULL;
    }

  gchar *extract = cn_archive_extract_temp (archive, error);

  if (extract == NULL)
    return NULL;

  CnWizard *wizard = g_new0 (CnWizard, 1);
  wizard->archive = g_strdup (archive);
  wizard->extract_root = extract;
  wizard->groups = g_ptr_array_new_with_free_func (
    (GDestroyNotify) wizard_group_free);
  wizard->kind = CN_WIZARD_PLAIN;
  wizard->content_root = cn_archive_detect_root (extract);

  if (wizard->content_root == NULL)
    wizard->content_root = g_strdup (extract);

  /* FOMOD takes precedence over BAIN and bundle layouts. */
  gchar *fomod = find_fomod_config (extract, 0);

  if (fomod != NULL)
    {
      wizard->fomod_config_path = g_strdup (fomod);
      gchar *fomod_dir = g_path_get_dirname (fomod);
      wizard->fomod_base = g_path_get_dirname (fomod_dir);
      g_free (fomod_dir);
    }

  g_free (fomod);

  if (wizard->fomod_config_path != NULL)
    {
      wizard->kind = CN_WIZARD_FOMOD;

      if (!build_fomod_groups (wizard, error))
        {
          cn_wizard_free (wizard);
          return NULL;
        }

      return wizard;
    }

  if (detect_bain (wizard) || detect_bundle (wizard))
    return wizard;

  return wizard;
}

void
cn_wizard_free (CnWizard *wizard)
{
  if (wizard == NULL)
    return;

  if (wizard->extract_root != NULL && g_file_test (wizard->extract_root,
                                                   G_FILE_TEST_EXISTS))
    cn_remove_tree (wizard->extract_root);

  if (wizard->fomod != NULL)
    cn_fomod_free (wizard->fomod);

  g_ptr_array_unref (wizard->groups);
  g_free (wizard->archive);
  g_free (wizard->extract_root);
  g_free (wizard->content_root);
  g_free (wizard->fomod_base);
  g_free (wizard->fomod_config_path);
  g_free (wizard);
}

gboolean
cn_wizard_set_option (CnWizard *wizard,
                      guint group_index,
                      const gchar *option_id,
                      gboolean selected)
{
  if (wizard == NULL || option_id == NULL ||
      group_index >= wizard->groups->len)
    return FALSE;

  CnWizardGroup *group = g_ptr_array_index (wizard->groups, group_index);
  CnWizardOption *target = NULL;

  for (guint i = 0; i < group->options->len; i++)
    {
      CnWizardOption *option = g_ptr_array_index (group->options, i);

      if (g_strcmp0 (option->id, option_id) == 0)
        {
          target = option;
          break;
        }
    }

  if (target == NULL || target->disabled)
    return FALSE;

  if (selected && !group->multi)
    {
      for (guint i = 0; i < group->options->len; i++)
        {
          CnWizardOption *option = g_ptr_array_index (group->options, i);
          option->selected = FALSE;
        }
    }

  target->selected = selected;
  return TRUE;
}

void
cn_wizard_reset_defaults (CnWizard *wizard)
{
  if (wizard == NULL)
    return;

  GPtrArray *defaults = NULL;

  if (wizard->kind == CN_WIZARD_FOMOD && wizard->fomod != NULL)
    defaults = cn_fomod_default_selection (wizard->fomod);

  for (guint gi = 0; gi < wizard->groups->len; gi++)
    {
      CnWizardGroup *group = g_ptr_array_index (wizard->groups, gi);

      for (guint oi = 0; oi < group->options->len; oi++)
        {
          CnWizardOption *option = g_ptr_array_index (group->options, oi);

          if (wizard->kind == CN_WIZARD_FOMOD)
            option->selected = !option->disabled &&
                               array_contains_string (defaults, option->id);
          else if (wizard->kind == CN_WIZARD_BAIN)
            {
              guint number = 0;
              option->selected = bain_prefix_number (option->id, &number) &&
                                 number == 0;
            }
          else if (wizard->kind == CN_WIZARD_BUNDLE)
            option->selected = TRUE;
          else
            option->selected = FALSE;
        }
    }

  if (defaults != NULL)
    g_ptr_array_unref (defaults);
}

/* ------------------------------------------------------------------------- */
/* Installation                                                              */
/* ------------------------------------------------------------------------- */

static gboolean
write_meta_ini (const gchar *folder,
                const CnArchiveIdentity *identity,
                const gchar *child_name)
{
  gchar *path = g_build_filename (folder, "meta.ini", NULL);

  if (g_file_test (path, G_FILE_TEST_EXISTS))
    {
      g_free (path);
      return TRUE;
    }

  const gchar *base_name = identity->nexus_name != NULL ? identity->nexus_name
                             : (identity->name != NULL ? identity->name : "");
  gchar *nexus_name = child_name != NULL && *child_name != '\0'
                        ? g_strdup_printf ("%s - %s", base_name, child_name)
                        : g_strdup (base_name);
  gchar *contents = g_strdup_printf (
    "[General]\n"
    "modid=%" G_GINT64_FORMAT "\n"
    "fileid=%" G_GINT64_FORMAT "\n"
    "nexusname=%s\n"
    "version=%s\n"
    "author=%s\n",
    identity->mod_id,
    identity->file_id,
    nexus_name,
    identity->version != NULL ? identity->version : "",
    identity->author != NULL ? identity->author : "");

  gboolean ok = g_file_set_contents (path, contents, -1, NULL);
  g_free (contents);
  g_free (nexus_name);
  g_free (path);
  return ok;
}

static gchar *
create_staging (const gchar *mods_root, GError **error)
{
  if (g_mkdir_with_parents (mods_root, 0755) != 0)
    {
      g_set_error (error, G_IO_ERROR, g_io_error_from_errno (errno),
                   "Cannot create mod library '%s'", mods_root);
      return NULL;
    }

  gchar *canonical = g_canonicalize_filename (mods_root, NULL);
  gchar *template = g_build_filename (canonical, ".ncpd-install-XXXXXX", NULL);
  gchar *staging = g_mkdtemp (template);

  if (staging == NULL)
    {
      g_set_error (error, G_IO_ERROR, g_io_error_from_errno (errno),
                   "Cannot create an install staging folder");
      g_free (template);
      g_free (canonical);
      return NULL;
    }

  gchar *result = g_strdup (staging);
  g_chmod (result, 0755);
  g_free (template);
  g_free (canonical);
  return result;
}

static gboolean
apply_fomod (CnWizard *wizard, const gchar *staging, GError **error)
{
  GPtrArray *selected = g_ptr_array_new_with_free_func (g_free);

  if (wizard->groups->len == 0)
    {
      /* No optional groups: use the parser defaults (all required files). */
      g_ptr_array_unref (selected);
      return cn_fomod_apply_selection (wizard->fomod, wizard->fomod_base,
                                       staging, NULL, error);
    }

  for (guint gi = 0; gi < wizard->groups->len; gi++)
    {
      CnWizardGroup *group = g_ptr_array_index (wizard->groups, gi);
      guint selected_count = 0;

      for (guint oi = 0; oi < group->options->len; oi++)
        {
          CnWizardOption *option = g_ptr_array_index (group->options, oi);

          if (option->selected)
            {
              g_ptr_array_add (selected, g_strdup (option->id));
              selected_count++;
            }
        }

      if (selected_count == 0 && !group->multi)
        {
          g_set_error (error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT,
                       "Select an option for '%s'", group->name);
          g_ptr_array_unref (selected);
          return FALSE;
        }
    }

  gboolean ok = cn_fomod_apply_selection (wizard->fomod, wizard->fomod_base,
                                          staging, selected, error);
  g_ptr_array_unref (selected);
  return ok;
}

static gboolean
apply_bain (CnWizard *wizard, const gchar *staging, GError **error)
{
  if (wizard->groups->len == 0)
    {
      g_set_error_literal (error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA,
                           "BAIN archive has no sub-packages");
      return FALSE;
    }

  CnWizardGroup *group = g_ptr_array_index (wizard->groups, 0);
  guint selected_count = 0;
  gboolean ok = TRUE;

  for (guint i = 0; i < group->options->len && ok; i++)
    {
      CnWizardOption *option = g_ptr_array_index (group->options, i);

      if (!option->selected)
        continue;

      if (strchr (option->id, '/') != NULL || strchr (option->id, '\\') != NULL ||
          g_strcmp0 (option->id, "..") == 0)
        {
          g_set_error_literal (error, G_IO_ERROR, G_IO_ERROR_PERMISSION_DENIED,
                               "Unsafe BAIN package name");
          return FALSE;
        }

      selected_count++;
      gchar *package = g_build_filename (wizard->content_root, option->id,
                                         NULL);
      ok = copy_tree_internal (package, staging, TRUE, error);
      g_free (package);
    }

  if (ok && selected_count == 0)
    {
      g_set_error_literal (error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT,
                           "Select at least one BAIN sub-package");
      ok = FALSE;
    }

  return ok;
}

typedef struct
{
  gchar *staging;
  gchar *folder;
  gchar *destination;
  gchar *backup;
  gboolean had_existing;
  gboolean moved;
} InstallItem;

static void
install_item_clear (InstallItem *item)
{
  g_free (item->staging);
  g_free (item->folder);
  g_free (item->destination);
  g_free (item->backup);
}

static gboolean
swap_all_items (GPtrArray *items,
                const gchar *mods_root,
                gboolean replace_existing,
                GPtrArray *installed_paths,
                GError **error)
{
  gchar *canonical_root = g_canonicalize_filename (mods_root, NULL);
  gboolean ok = TRUE;

  for (guint i = 0; i < items->len && ok; i++)
    {
      InstallItem *item = g_ptr_array_index (items, i);
      item->destination = g_build_filename (canonical_root, item->folder, NULL);
      gchar *parent = g_path_get_dirname (item->destination);
      gchar *canonical_parent = g_canonicalize_filename (parent, NULL);
      gboolean contained = g_strcmp0 (canonical_parent, canonical_root) == 0;
      g_free (canonical_parent);
      g_free (parent);

      if (!contained)
        {
          g_set_error (error, G_IO_ERROR, G_IO_ERROR_PERMISSION_DENIED,
                       "Install folder escapes the mod library: '%s'",
                       item->folder);
          ok = FALSE;
        }
      else if (g_file_test (item->destination, G_FILE_TEST_EXISTS) &&
               !replace_existing)
        {
          g_set_error (error, G_IO_ERROR, G_IO_ERROR_EXISTS,
                       "'%s' is already installed", item->destination);
          ok = FALSE;
        }
    }

  /* Move existing targets aside first. */
  for (guint i = 0; i < items->len && ok; i++)
    {
      InstallItem *item = g_ptr_array_index (items, i);

      if (!g_file_test (item->destination, G_FILE_TEST_EXISTS))
        continue;

      gchar *template = g_build_filename (canonical_root,
                                          ".ncpd-backup-XXXXXX", NULL);
      gchar *backup = g_mkdtemp (template);

      if (backup == NULL)
        {
          g_set_error (error, G_IO_ERROR, g_io_error_from_errno (errno),
                       "Cannot create a backup path for '%s'",
                       item->destination);
          g_free (template);
          ok = FALSE;
          break;
        }

      gchar *backup_copy = g_strdup (backup);
      g_rmdir (backup_copy);

      if (g_rename (item->destination, backup_copy) != 0)
        {
          g_set_error (error, G_IO_ERROR, g_io_error_from_errno (errno),
                       "Cannot move existing '%s' aside", item->destination);
          g_free (backup_copy);
          g_free (template);
          ok = FALSE;
          break;
        }

      item->backup = backup_copy;
      item->had_existing = TRUE;
      g_free (template);
    }

  /* Then move every finished staging folder into its destination. */
  for (guint i = 0; i < items->len && ok; i++)
    {
      InstallItem *item = g_ptr_array_index (items, i);

      if (g_rename (item->staging, item->destination) != 0)
        {
          g_set_error (error, G_IO_ERROR, g_io_error_from_errno (errno),
                       "Cannot install '%s'", item->destination);
          ok = FALSE;
          break;
        }

      item->moved = TRUE;
    }

  if (ok)
    {
      for (guint i = 0; i < items->len; i++)
        {
          InstallItem *item = g_ptr_array_index (items, i);

          if (item->backup != NULL)
            cn_remove_tree (item->backup);

          if (installed_paths != NULL)
            g_ptr_array_add (installed_paths, g_strdup (item->destination));

          g_free (item->staging);
          item->staging = NULL;
        }
    }
  else
    {
      /* Roll back every target touched so far. */
      for (gint i = (gint) items->len - 1; i >= 0; i--)
        {
          InstallItem *item = g_ptr_array_index (items, i);

          if (item->moved)
            {
              cn_remove_tree (item->destination);
              item->moved = FALSE;
            }

          if (item->had_existing && item->backup != NULL &&
              g_file_test (item->backup, G_FILE_TEST_EXISTS))
            {
              g_rename (item->backup, item->destination);
              item->had_existing = FALSE;
            }
        }
    }

  g_free (canonical_root);
  return ok;
}

static gboolean
build_fomod_install (CnWizard *wizard,
                     const gchar *mods_root,
                     const CnArchiveIdentity *identity,
                     GPtrArray *items,
                     GError **error)
{
  gchar *staging = create_staging (mods_root, error);

  if (staging == NULL)
    return FALSE;

  if (!apply_fomod (wizard, staging, error))
    {
      cn_remove_tree (staging);
      g_free (staging);
      return FALSE;
    }

  if (!write_meta_ini (staging, identity, NULL))
    {
      g_set_error_literal (error, G_IO_ERROR, G_IO_ERROR_FAILED,
                           "Cannot write mod metadata");
      cn_remove_tree (staging);
      g_free (staging);
      return FALSE;
    }

  InstallItem *item = g_new0 (InstallItem, 1);
  item->staging = staging;
  item->folder = sanitise_folder_name (identity->name);
  g_ptr_array_add (items, item);
  return TRUE;
}

static gboolean
build_plain_install (CnWizard *wizard,
                     const gchar *mods_root,
                     const CnArchiveIdentity *identity,
                     GPtrArray *items,
                     GError **error)
{
  gchar *staging = create_staging (mods_root, error);

  if (staging == NULL)
    return FALSE;

  gboolean ok = copy_tree_internal (wizard->content_root, staging, TRUE, error);

  if (ok)
    ok = write_meta_ini (staging, identity, NULL);

  if (!ok)
    {
      if (error != NULL && *error == NULL)
        g_set_error_literal (error, G_IO_ERROR, G_IO_ERROR_FAILED,
                             "Cannot write mod metadata");
      cn_remove_tree (staging);
      g_free (staging);
      return FALSE;
    }

  InstallItem *item = g_new0 (InstallItem, 1);
  item->staging = staging;
  item->folder = sanitise_folder_name (identity->name);
  g_ptr_array_add (items, item);
  return TRUE;
}

static gboolean
build_bain_install (CnWizard *wizard,
                    const gchar *mods_root,
                    const CnArchiveIdentity *identity,
                    GPtrArray *items,
                    GError **error)
{
  gchar *staging = create_staging (mods_root, error);

  if (staging == NULL)
    return FALSE;

  gboolean ok = apply_bain (wizard, staging, error);

  if (ok)
    ok = write_meta_ini (staging, identity, NULL);

  if (!ok)
    {
      if (error != NULL && *error == NULL)
        g_set_error_literal (error, G_IO_ERROR, G_IO_ERROR_FAILED,
                             "Cannot write mod metadata");
      cn_remove_tree (staging);
      g_free (staging);
      return FALSE;
    }

  InstallItem *item = g_new0 (InstallItem, 1);
  item->staging = staging;
  item->folder = sanitise_folder_name (identity->name);
  g_ptr_array_add (items, item);
  return TRUE;
}

static gboolean
build_bundle_install (CnWizard *wizard,
                      const gchar *mods_root,
                      const CnArchiveIdentity *identity,
                      GPtrArray *items,
                      GError **error)
{
  if (wizard->groups->len == 0)
    {
      g_set_error_literal (error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA,
                           "Bundle has no mod folders");
      return FALSE;
    }

  CnWizardGroup *group = g_ptr_array_index (wizard->groups, 0);
  gchar *base = sanitise_folder_name (identity->name);
  guint selected_count = 0;

  for (guint i = 0; i < group->options->len; i++)
    {
      CnWizardOption *option = g_ptr_array_index (group->options, i);

      if (!option->selected)
        continue;

      selected_count++;

      if (strchr (option->id, '/') != NULL || strchr (option->id, '\\') != NULL ||
          g_strcmp0 (option->id, "..") == 0)
        {
          g_set_error_literal (error, G_IO_ERROR, G_IO_ERROR_PERMISSION_DENIED,
                               "Unsafe bundle folder name");
          g_free (base);
          return FALSE;
        }

      gchar *staging = create_staging (mods_root, error);

      if (staging == NULL)
        {
          g_free (base);
          return FALSE;
        }

      gchar *source = g_build_filename (wizard->content_root, option->id,
                                        NULL);
      gboolean ok = copy_tree_internal (source, staging, TRUE, error);
      g_free (source);

      if (ok)
        ok = write_meta_ini (staging, identity, option->label);

      if (!ok)
        {
          if (error != NULL && *error == NULL)
            g_set_error_literal (error, G_IO_ERROR, G_IO_ERROR_FAILED,
                                 "Cannot write mod metadata");
          cn_remove_tree (staging);
          g_free (staging);
          g_free (base);
          return FALSE;
        }

      InstallItem *item = g_new0 (InstallItem, 1);
      item->staging = staging;
      gchar *safe_child = sanitise_folder_name (option->label);
      item->folder = g_strdup_printf ("%s - %s", base, safe_child);
      g_free (safe_child);
      g_ptr_array_add (items, item);
    }

  g_free (base);

  if (selected_count == 0)
    {
      g_set_error_literal (error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT,
                           "Select at least one bundle item to install");
      return FALSE;
    }

  return TRUE;
}

static void
install_item_free (gpointer data)
{
  InstallItem *item = data;

  if (item == NULL)
    return;

  install_item_clear (item);
  g_free (item);
}

gboolean
cn_wizard_install (CnWizard *wizard,
                   const gchar *mods_root,
                   const CnArchiveIdentity *identity,
                   gboolean replace_existing,
                   GPtrArray **installed_paths,
                   GError **error)
{
  if (wizard == NULL || mods_root == NULL || identity == NULL)
    {
      g_set_error_literal (error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT,
                           "Wizard, mods folder and identity are required");
      return FALSE;
    }

  GPtrArray *items = g_ptr_array_new_with_free_func (install_item_free);
  gboolean ok = FALSE;

  switch (wizard->kind)
    {
    case CN_WIZARD_FOMOD:
      ok = build_fomod_install (wizard, mods_root, identity, items, error);
      break;
    case CN_WIZARD_BAIN:
      ok = build_bain_install (wizard, mods_root, identity, items, error);
      break;
    case CN_WIZARD_BUNDLE:
      ok = build_bundle_install (wizard, mods_root, identity, items, error);
      break;
    case CN_WIZARD_PLAIN:
    default:
      ok = build_plain_install (wizard, mods_root, identity, items, error);
      break;
    }

  GPtrArray *paths = g_ptr_array_new_with_free_func (g_free);

  if (ok)
    ok = swap_all_items (items, mods_root, replace_existing, paths, error);

  if (!ok)
    {
      for (guint i = 0; i < items->len; i++)
        {
          InstallItem *item = g_ptr_array_index (items, i);

          if (item->staging != NULL)
            {
              cn_remove_tree (item->staging);
              g_clear_pointer (&item->staging, g_free);
            }
        }
    }

  g_ptr_array_unref (items);

  if (ok)
    {
      if (installed_paths != NULL)
        *installed_paths = paths;
      else
        g_ptr_array_unref (paths);
    }
  else
    g_ptr_array_unref (paths);

  return ok;
}
