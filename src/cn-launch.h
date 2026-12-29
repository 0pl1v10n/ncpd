#pragma once

#include "cn-settings.h"

#include <glib.h>

/* Launch tuning: Proton environment variables, DLL overrides, extra game
 * arguments, and REDmod ("--modded") launching.
 *
 * Settings store three text values:
 *   proton_env    - ';'- or newline-separated KEY=VALUE pairs. Later pairs
 *                   win over earlier ones.
 *   dll_overrides - a WINEDLLOVERRIDES value such as "d3d11=n,b;xinput=n".
 *   launch_args   - extra arguments, split with shell-style quoting.
 * A launch plan validates and normalises all three, applies the environment
 * to the process (so the Steam child inherits it), and launches through
 * Steam. REDmod launching appends "--modded" when the REDmod executable is
 * present in the game install. */

typedef enum
{
  CN_LAUNCH_STEAM = 0,
  CN_LAUNCH_REDMOD
} CnLaunchMode;

typedef struct
{
  CnLaunchMode mode;
  GPtrArray *env;       /* "KEY=VALUE" strings */
  GPtrArray *game_args; /* extra arguments for the game */
  gchar *dll_overrides; /* normalised value, may be "" */
  gchar *redmod_exe;    /* absolute path when REDmod was found, else NULL */
  gboolean redmod_requested;
  gboolean redmod_available;
} CnLaunchPlan;

/* Parse ';'/newline-separated KEY=VALUE pairs into "KEY=VALUE" strings.
 * Later duplicates replace earlier ones. */
gboolean cn_launch_parse_env (const gchar *text,
                              GPtrArray **env_out,
                              GError **error);

/* Split @text into arguments honouring single/double quotes. */
gboolean cn_launch_split_args (const gchar *text,
                               GPtrArray **args_out,
                               GError **error);

/* Validate a WINEDLLOVERRIDES-style string; returns a normalised copy or
 * NULL with @error set. */
gchar *cn_launch_validate_dll_overrides (const gchar *text, GError **error);

/* Locate REDmod below @game_path (tools/redmod/bin/redMod.exe, falling back
 * to tools/redmod/redMod.exe). Returns an owned path or NULL. */
gchar *cn_launch_find_redmod (const gchar *game_path);

/* Build and validate a launch plan from @settings. The game path is only
 * consulted for REDmod detection; passes NULL to skip it. */
CnLaunchPlan *cn_launch_plan_new (CnSettings *settings,
                                  const gchar *game_path,
                                  GError **error);
void cn_launch_plan_free (CnLaunchPlan *plan);

/* Apply the plan environment to this process so a spawned Steam child
 * inherits it. */
void cn_launch_apply_env (CnLaunchPlan *plan);

/* Human-readable one-line description of the plan (for logs/CLI). */
gchar *cn_launch_plan_describe (CnLaunchPlan *plan);

/* Apply the environment and launch Cyberpunk 2077 through Steam. */
gboolean cn_launch_run (CnLaunchPlan *plan, GError **error);
