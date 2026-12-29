#include "cn-launch.h"

#include "cn-steam.h"

#include <gio/gio.h>
#include <string.h>

static GPtrArray *
string_array_new (void)
{
  return g_ptr_array_new_with_free_func (g_free);
}

static gboolean
env_key_valid (const gchar *key)
{
  if (key == NULL || *key == '\0')
    return FALSE;

  if (!g_ascii_isalpha (*key) && *key != '_')
    return FALSE;

  for (const gchar *p = key + 1; *p != '\0'; p++)
    {
      if (!g_ascii_isalnum (*p) && *p != '_')
        return FALSE;
    }

  return TRUE;
}

gboolean
cn_launch_parse_env (const gchar *text, GPtrArray **env_out, GError **error)
{
  if (env_out != NULL)
    *env_out = NULL;

  GPtrArray *result = string_array_new ();

  if (text == NULL || *text == '\0')
    {
      if (env_out != NULL)
        *env_out = result;
      else
        g_ptr_array_unref (result);

      return TRUE;
    }

  gchar *normalised = g_strdup (text);
  g_strdelimit (normalised, "\r\n", ';');
  gchar **parts = g_strsplit (normalised, ";", -1);
  g_free (normalised);

  for (guint i = 0; parts[i] != NULL; i++)
    {
      gchar *part = g_strstrip (parts[i]);

      if (*part == '\0' || *part == '#')
        continue;

      gchar *eq = strchr (part, '=');

      if (eq == NULL || eq == part)
        {
          g_set_error (error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA,
                       "Launch environment entry '%s' is not KEY=VALUE", part);
          g_strfreev (parts);
          g_ptr_array_unref (result);
          return FALSE;
        }

      *eq = '\0';
      gchar *key = g_strstrip (part);
      const gchar *value = eq + 1;

      if (!env_key_valid (key))
        {
          g_set_error (error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA,
                       "Launch environment key '%s' is invalid", key);
          g_strfreev (parts);
          g_ptr_array_unref (result);
          return FALSE;
        }

      gchar *entry = g_strdup_printf ("%s=%s", key, value);
      gboolean replaced = FALSE;

      for (guint k = 0; k < result->len; k++)
        {
          const gchar *existing = g_ptr_array_index (result, k);
          gsize key_len = strlen (key);

          if (strncmp (existing, key, key_len) == 0 &&
              existing[key_len] == '=')
            {
              g_free ((gpointer) existing);
              g_ptr_array_index (result, k) = entry;
              replaced = TRUE;
              break;
            }
        }

      if (!replaced)
        g_ptr_array_add (result, entry);
    }

  g_strfreev (parts);

  if (env_out != NULL)
    *env_out = result;
  else
    g_ptr_array_unref (result);

  return TRUE;
}

gboolean
cn_launch_split_args (const gchar *text, GPtrArray **args_out, GError **error)
{
  if (args_out != NULL)
    *args_out = NULL;

  GPtrArray *result = string_array_new ();

  if (text == NULL || *text == '\0')
    {
      if (args_out != NULL)
        *args_out = result;
      else
        g_ptr_array_unref (result);

      return TRUE;
    }

  GString *token = g_string_new (NULL);
  gboolean in_token = FALSE;
  gboolean in_single = FALSE;
  gboolean in_double = FALSE;

  for (const gchar *p = text; *p != '\0'; p++)
    {
      gchar c = *p;

      if (in_single)
        {
          if (c == '\'')
            in_single = FALSE;
          else
            g_string_append_c (token, c);

          continue;
        }

      if (in_double)
        {
          if (c == '"')
            in_double = FALSE;
          else if (c == '\\' && (p[1] == '"' || p[1] == '\\'))
            {
              p++;
              g_string_append_c (token, *p);
            }
          else
            g_string_append_c (token, c);

          continue;
        }

      if (c == '\'')
        {
          in_single = TRUE;
          in_token = TRUE;
        }
      else if (c == '"')
        {
          in_double = TRUE;
          in_token = TRUE;
        }
      else if (c == '\\' && p[1] != '\0')
        {
          p++;
          g_string_append_c (token, *p);
          in_token = TRUE;
        }
      else if (g_ascii_isspace (c))
        {
          if (in_token)
            {
              g_ptr_array_add (result, g_string_free (token, FALSE));
              token = g_string_new (NULL);
              in_token = FALSE;
            }
        }
      else
        {
          g_string_append_c (token, c);
          in_token = TRUE;
        }
    }

  if (in_single || in_double)
    {
      g_set_error_literal (error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA,
                           "Launch arguments have an unterminated quote");
      g_string_free (token, TRUE);
      g_ptr_array_unref (result);
      return FALSE;
    }

  if (in_token)
    g_ptr_array_add (result, g_string_free (token, FALSE));
  else
    g_string_free (token, TRUE);

  if (args_out != NULL)
    *args_out = result;
  else
    g_ptr_array_unref (result);

  return TRUE;
}

gchar *
cn_launch_validate_dll_overrides (const gchar *text, GError **error)
{
  if (text == NULL || *text == '\0')
    return g_strdup ("");

  for (const gchar *p = text; *p != '\0'; p++)
    {
      if (g_ascii_iscntrl (*p) || *p == '/' || *p == '\\')
        {
          g_set_error_literal (error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA,
                               "DLL overrides must not contain paths or controls");
          return NULL;
        }
    }

  if (strstr (text, "..") != NULL)
    {
      g_set_error_literal (error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA,
                           "DLL overrides must not contain '..'");
      return NULL;
    }

  gchar **parts = g_strsplit (text, ";", -1);
  GString *out = g_string_new (NULL);

  for (guint i = 0; parts[i] != NULL; i++)
    {
      gchar *part = g_strstrip (parts[i]);

      if (*part == '\0')
        continue;

      gchar *eq = strchr (part, '=');

      if (eq == NULL || eq == part)
        {
          g_set_error (error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA,
                       "DLL override '%s' is not name=value", part);
          g_strfreev (parts);
          g_string_free (out, TRUE);
          return NULL;
        }

      *eq = '\0';
      gchar *name = g_strstrip (part);
      const gchar *value = eq + 1;

      for (const gchar *p = name; *p != '\0'; p++)
        {
          if (!g_ascii_isalnum (*p) && *p != '_' && *p != '-' && *p != '.')
            {
              g_set_error (error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA,
                           "DLL override name '%s' is invalid", name);
              g_strfreev (parts);
              g_string_free (out, TRUE);
              return NULL;
            }
        }

      for (const gchar *p = value; *p != '\0'; p++)
        {
          if (!g_ascii_isalpha (*p) && *p != ',' && *p != '\'' && *p != ' ')
            {
              g_set_error (error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA,
                           "DLL override value '%s' is invalid", value);
              g_strfreev (parts);
              g_string_free (out, TRUE);
              return NULL;
            }
        }

      if (out->len > 0)
        g_string_append_c (out, ';');

      g_string_append_printf (out, "%s=%s", name, value);
    }

  g_strfreev (parts);
  return g_string_free (out, FALSE);
}

gchar *
cn_launch_find_redmod (const gchar *game_path)
{
  if (game_path == NULL || *game_path == '\0')
    return NULL;

  gchar *primary = g_build_filename (game_path, "tools", "redmod", "bin",
                                     "redMod.exe", NULL);

  if (g_file_test (primary, G_FILE_TEST_IS_REGULAR))
    return primary;

  g_free (primary);

  gchar *fallback = g_build_filename (game_path, "tools", "redmod",
                                      "redMod.exe", NULL);

  if (g_file_test (fallback, G_FILE_TEST_IS_REGULAR))
    return fallback;

  g_free (fallback);
  return NULL;
}

CnLaunchPlan *
cn_launch_plan_new (CnSettings *settings, const gchar *game_path, GError **error)
{
  CnLaunchPlan *plan = g_new0 (CnLaunchPlan, 1);
  plan->env = string_array_new ();
  plan->game_args = string_array_new ();
  plan->dll_overrides = g_strdup ("");

  const gchar *env_text = settings != NULL ? settings->proton_env : NULL;
  const gchar *args_text = settings != NULL ? settings->launch_args : NULL;
  const gchar *dll_text = settings != NULL ? settings->dll_overrides : NULL;

  GPtrArray *env = NULL;

  if (!cn_launch_parse_env (env_text, &env, error))
    {
      cn_launch_plan_free (plan);
      return NULL;
    }

  if (env != NULL)
    {
      for (guint i = 0; i < env->len; i++)
        g_ptr_array_add (plan->env, g_strdup (g_ptr_array_index (env, i)));

      g_ptr_array_unref (env);
    }

  gchar *dll = cn_launch_validate_dll_overrides (dll_text, error);

  if (dll == NULL)
    {
      cn_launch_plan_free (plan);
      return NULL;
    }

  g_free (plan->dll_overrides);
  plan->dll_overrides = dll;

  if (*dll != '\0')
    {
      gchar *entry = g_strdup_printf ("WINEDLLOVERRIDES=%s", dll);
      gboolean replaced = FALSE;

      for (guint i = 0; i < plan->env->len; i++)
        {
          const gchar *existing = g_ptr_array_index (plan->env, i);

          if (g_str_has_prefix (existing, "WINEDLLOVERRIDES="))
            {
              g_free ((gpointer) existing);
              g_ptr_array_index (plan->env, i) = entry;
              replaced = TRUE;
              break;
            }
        }

      if (!replaced)
        g_ptr_array_add (plan->env, entry);
    }

  GPtrArray *args = NULL;

  if (!cn_launch_split_args (args_text, &args, error))
    {
      cn_launch_plan_free (plan);
      return NULL;
    }

  if (args != NULL)
    {
      for (guint i = 0; i < args->len; i++)
        g_ptr_array_add (plan->game_args, g_strdup (g_ptr_array_index (args, i)));

      g_ptr_array_unref (args);
    }

  plan->redmod_requested = settings != NULL && settings->launch_redmod;
  plan->redmod_exe = cn_launch_find_redmod (game_path);
  plan->redmod_available = plan->redmod_exe != NULL;

  if (plan->redmod_requested && plan->redmod_available)
    {
      plan->mode = CN_LAUNCH_REDMOD;
      g_ptr_array_add (plan->game_args, g_strdup ("--modded"));
    }

  return plan;
}

void
cn_launch_plan_free (CnLaunchPlan *plan)
{
  if (plan == NULL)
    return;

  g_ptr_array_unref (plan->env);
  g_ptr_array_unref (plan->game_args);
  g_free (plan->dll_overrides);
  g_free (plan->redmod_exe);
  g_free (plan);
}

void
cn_launch_apply_env (CnLaunchPlan *plan)
{
  if (plan == NULL)
    return;

  for (guint i = 0; i < plan->env->len; i++)
    {
      const gchar *entry = g_ptr_array_index (plan->env, i);
      const gchar *eq = strchr (entry, '=');

      if (eq == NULL)
        continue;

      gchar *key = g_strndup (entry, (gsize) (eq - entry));
      g_setenv (key, eq + 1, TRUE);
      g_free (key);
    }
}

gchar *
cn_launch_plan_describe (CnLaunchPlan *plan)
{
  if (plan == NULL)
    return g_strdup ("no launch plan");

  GString *out = g_string_new (plan->mode == CN_LAUNCH_REDMOD
                                 ? "REDmod via Steam"
                                 : "Steam");

  if (plan->env->len > 0)
    g_string_append_printf (out, " · %u env override(s)", plan->env->len);

  if (plan->dll_overrides != NULL && *plan->dll_overrides != '\0')
    g_string_append_printf (out, " · dll overrides %s", plan->dll_overrides);

  if (plan->game_args->len > 0)
    {
      g_string_append (out, " · args");

      for (guint i = 0; i < plan->game_args->len; i++)
        g_string_append_printf (out, " %s",
                                (const gchar *) g_ptr_array_index (
                                  plan->game_args, i));
    }

  if (plan->redmod_requested && !plan->redmod_available)
    g_string_append (out, " · REDmod requested but not installed");

  return g_string_free (out, FALSE);
}

gboolean
cn_launch_run (CnLaunchPlan *plan, GError **error)
{
  if (plan == NULL)
    {
      g_set_error_literal (error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT,
                           "A launch plan is required");
      return FALSE;
    }

  cn_launch_apply_env (plan);
  return cn_steam_launch_game_args (plan->game_args, error);
}
