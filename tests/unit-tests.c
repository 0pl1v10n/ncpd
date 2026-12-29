#define _DEFAULT_SOURCE

/* Unit tests for NCPD core services. */

#include <glib.h>
#include <glib/gstdio.h>
#include <json-glib/json-glib.h>

#include "cn-archive.h"
#include "cn-backup.h"
#include "cn-deps.h"
#include "cn-deploy.h"
#include "cn-filemap.h"
#include "cn-fomod.h"
#include "cn-framework.h"
#include "cn-install.h"
#include "cn-launch.h"
#include "cn-legacy.h"
#include "cn-mods.h"
#include "cn-notes.h"
#include "cn-overlay.h"
#include "cn-pack.h"
#include "cn-packops.h"
#include "cn-profiles.h"
#include "cn-provider.h"
#include "cn-redmod.h"
#include "cn-saves.h"
#include "cn-selection.h"
#include "cn-settings.h"
#include "cn-store.h"
#include "cn-updates.h"
#include "cn-util.h"
#include "cn-vfs.h"
#include "cn-wizard.h"
#include "config.h"

#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#ifdef HAVE_LIBARCHIVE
#include <archive.h>
#include <archive_entry.h>
#endif

static gchar *
test_pack_path (void)
{
  const gchar *env = g_getenv ("CN_TEST_PACK");

  if (env != NULL && *env != '\0')
    return g_strdup (env);

  return g_build_filename ("..", "pack", "pack.json", NULL);
}

static gboolean
write_text (const gchar *path, const gchar *text)
{
  gchar *parent = g_path_get_dirname (path);
  gboolean ok;

  if (g_file_test (parent, G_FILE_TEST_IS_DIR))
    ok = g_file_set_contents (path, text, -1, NULL);
  else
    ok = g_mkdir_with_parents (parent, 0755) == 0 &&
         g_file_set_contents (path, text, -1, NULL);
  g_free (parent);

  return ok;
}

static void
test_version_compare (void)
{
  g_assert_cmpint (cn_updates_version_compare ("1.2.3", "1.2.3"), ==, 0);
  g_assert_cmpint (cn_updates_version_compare ("1.2.3", "1.2.10"), <, 0);
  g_assert_cmpint (cn_updates_version_compare ("2.0", "1.9.9"), >, 0);
  g_assert_cmpint (cn_updates_version_compare ("1.21.0", "1.21"), >=, 0);
  g_assert_cmpint (cn_updates_version_compare (NULL, "1.0"), <, 0);
}

static CnGithubAsset *
add_release_asset (CnAppRelease *release, const gchar *name,
                   const gchar *url, guint64 size)
{
  CnGithubAsset *asset = g_new0 (CnGithubAsset, 1);
  asset->name = g_strdup (name);
  asset->url = g_strdup (url);
  asset->size = size;
  g_ptr_array_add (release->assets, asset);
  return asset;
}

static void
test_update_system_selection (void)
{
  g_assert_cmpint (cn_updates_asset_kind_for_system ("ubuntu", "debian",
                                                     "x86_64"),
                   ==, CN_UPDATE_ASSET_DEB);
  g_assert_cmpint (cn_updates_asset_kind_for_system ("linuxmint", "ubuntu",
                                                     "x86_64"),
                   ==, CN_UPDATE_ASSET_DEB);
  g_assert_cmpint (cn_updates_asset_kind_for_system ("fedora", NULL,
                                                     "x86_64"),
                   ==, CN_UPDATE_ASSET_RPM);
  g_assert_cmpint (cn_updates_asset_kind_for_system ("nobara", "fedora",
                                                     "x86_64"),
                   ==, CN_UPDATE_ASSET_RPM);
  g_assert_cmpint (cn_updates_asset_kind_for_system ("cachyos", "arch",
                                                     "x86_64"),
                   ==, CN_UPDATE_ASSET_ARCH);
  g_assert_cmpint (cn_updates_asset_kind_for_system ("manjaro", "arch",
                                                     "x86_64"),
                   ==, CN_UPDATE_ASSET_ARCH);
  g_assert_cmpint (cn_updates_asset_kind_for_system ("opensuse-tumbleweed",
                                                     "suse", "x86_64"),
                   ==, CN_UPDATE_ASSET_RPM);
  g_assert_cmpint (cn_updates_asset_kind_for_system ("gentoo", NULL,
                                                     "x86_64"),
                   ==, CN_UPDATE_ASSET_TARBALL);
  g_assert_cmpint (cn_updates_asset_kind_for_system (NULL, NULL, NULL),
                   ==, CN_UPDATE_ASSET_TARBALL);
  g_assert_cmpstr (cn_updates_asset_kind_name (CN_UPDATE_ASSET_DEB), ==,
                   "deb");
  g_assert_cmpstr (cn_updates_asset_kind_name (CN_UPDATE_ASSET_ARCH), ==,
                   "arch");

  gchar *os_id = NULL;
  gchar *os_like = NULL;
  gchar *arch = NULL;
  cn_updates_detect_system (&os_id, &os_like, &arch);
  g_assert_nonnull (arch);
  g_assert_cmpstr (arch, !=, "");
  g_free (os_id);
  g_free (os_like);
  g_free (arch);
}

static void
test_update_asset_selection (void)
{
  CnAppRelease *release = g_new0 (CnAppRelease, 1);
  release->tag = g_strdup ("v0.2.0");
  release->version = g_strdup ("0.2.0");
  release->assets = g_ptr_array_new_with_free_func (
    (GDestroyNotify) NULL);
  /* Use the library's real free function by attaching assets manually and
   * clearing them through cn_app_release_free at the end. */

  add_release_asset (release, "ncpd_0.2.0_amd64.deb",
                     "https://example.test/deb", 100);
  add_release_asset (release, "ncpd-0.2.0-1.fc45.x86_64.rpm",
                     "https://example.test/rpm", 200);
  add_release_asset (release, "ncpd-0.2.0-arch-x86_64.zip",
                     "https://example.test/arch", 300);
  add_release_asset (release, "ncpd-0.2.0-linux-x86_64.tar.gz",
                     "https://example.test/tar", 400);
  add_release_asset (release, "SHA256SUMS", "https://example.test/sums", 50);
  add_release_asset (release, "ncpd_0.1.0_amd64.deb",
                     "https://example.test/old-deb", 90);

  g_assert_true (cn_updates_find_asset (release, "SHA256SUMS") != NULL);
  g_assert_null (cn_updates_find_asset (release, "missing.bin"));

  CnUpdateAssetKind kind = CN_UPDATE_ASSET_NONE;
  GError *error = NULL;
  CnGithubAsset *selected = cn_updates_select_asset (
    release, "debian", "debian", "x86_64", &kind, &error);
  g_assert_no_error (error);
  g_assert_cmpint (kind, ==, CN_UPDATE_ASSET_DEB);
  g_assert_cmpstr (selected->name, ==, "ncpd_0.2.0_amd64.deb");

  selected = cn_updates_select_asset (release, "fedora", NULL, "x86_64",
                                      &kind, &error);
  g_assert_no_error (error);
  g_assert_cmpint (kind, ==, CN_UPDATE_ASSET_RPM);
  g_assert_cmpstr (selected->name, ==, "ncpd-0.2.0-1.fc45.x86_64.rpm");

  selected = cn_updates_select_asset (release, "arch", "arch", "x86_64",
                                      &kind, &error);
  g_assert_no_error (error);
  g_assert_cmpint (kind, ==, CN_UPDATE_ASSET_ARCH);
  g_assert_cmpstr (selected->name, ==, "ncpd-0.2.0-arch-x86_64.zip");

  selected = cn_updates_select_asset (release, "gentoo", NULL, "amd64",
                                      &kind, &error);
  g_assert_no_error (error);
  g_assert_cmpint (kind, ==, CN_UPDATE_ASSET_TARBALL);
  g_assert_cmpstr (selected->name, ==, "ncpd-0.2.0-linux-x86_64.tar.gz");

  /* Nix packages are immutable; direct users to the flake instead of
   * extracting a tarball into /usr. */
  selected = cn_updates_select_asset (release, "nixos", NULL, "x86_64",
                                      &kind, &error);
  g_assert_null (selected);
  g_assert_cmpint (kind, ==, CN_UPDATE_ASSET_NONE);
  g_assert_nonnull (error);
  g_assert_true (g_error_matches (error, G_IO_ERROR,
                                  G_IO_ERROR_NOT_SUPPORTED));
  g_clear_error (&error);

  /* No arm64 assets in this release. */
  selected = cn_updates_select_asset (release, "ubuntu", "debian", "arm64",
                                      &kind, &error);
  g_assert_null (selected);
  g_assert_nonnull (error);
  g_assert_true (g_error_matches (error, G_IO_ERROR, G_IO_ERROR_NOT_FOUND));
  g_clear_error (&error);

  /* Another release without assets fails cleanly. */
  CnAppRelease *empty = g_new0 (CnAppRelease, 1);
  empty->version = g_strdup ("0.2.0");
  empty->assets = g_ptr_array_new ();
  selected = cn_updates_select_asset (empty, "ubuntu", "debian", "x86_64",
                                      &kind, &error);
  g_assert_null (selected);
  g_assert_cmpint (kind, ==, CN_UPDATE_ASSET_NONE);
  g_assert_nonnull (error);
  g_clear_error (&error);
  cn_app_release_free (empty);

  /* A tag/version mismatch means none of the 0.2.0 filenames match. */
  CnAppRelease *other = g_new0 (CnAppRelease, 1);
  other->version = g_strdup ("0.3.0");
  other->assets = g_ptr_array_new ();
  add_release_asset (other, "ncpd_0.2.0_amd64.deb", "https://example.test/x",
                     1);
  selected = cn_updates_select_asset (other, "ubuntu", "debian", "x86_64",
                                      &kind, &error);
  g_assert_null (selected);
  g_assert_nonnull (error);
  g_clear_error (&error);
  cn_app_release_free (other);

  g_ptr_array_set_free_func (release->assets, NULL);
  g_ptr_array_set_size (release->assets, 0);
  cn_app_release_free (release);
}

static void
test_update_sums_and_verify (void)
{
  const gchar *hash_a =
    "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef";
  const gchar *hash_b =
    "ABCDEF0123456789ABCDEF0123456789ABCDEF0123456789ABCDEF0123456789";
  gchar *sums = g_strdup_printf (
    "# generated checksums\n%s  ncpd_0.2.0_amd64.deb\n%s *ncpd-0.2.0-1.fc45.x86_64.rpm\n%s  short-hash.deb\n",
    hash_a, hash_b, "abc123");

  GError *error = NULL;
  gchar *found = cn_updates_lookup_sha256 (sums, "ncpd_0.2.0_amd64.deb",
                                           &error);
  g_assert_no_error (error);
  g_assert_cmpstr (found, ==, hash_a);
  g_free (found);

  found = cn_updates_lookup_sha256 (sums, "ncpd-0.2.0-1.fc45.x86_64.rpm",
                                    &error);
  g_assert_no_error (error);
  g_assert_cmpstr (found, ==, "abcdef0123456789abcdef0123456789abcdef0123456789abcdef0123456789");
  g_free (found);

  found = cn_updates_lookup_sha256 (sums, "not-listed.deb", &error);
  g_assert_null (found);
  g_assert_nonnull (error);
  g_assert_true (g_error_matches (error, G_IO_ERROR, G_IO_ERROR_NOT_FOUND));
  g_clear_error (&error);

  found = cn_updates_lookup_sha256 (sums, "short-hash.deb", &error);
  g_assert_null (found);
  g_assert_nonnull (error);
  g_assert_true (g_error_matches (error, G_IO_ERROR,
                                  G_IO_ERROR_INVALID_DATA));
  g_clear_error (&error);
  g_free (sums);

  gchar *tmp = g_dir_make_tmp ("cn-update-verify-XXXXXX", NULL);
  g_assert_nonnull (tmp);
  gchar *file = g_build_filename (tmp, "asset.bin", NULL);
  const gchar *content = "verified update payload\n";
  g_assert_true (write_text (file, content));
  gchar *hash = cn_sha256_file (file);
  g_assert_nonnull (hash);

  g_assert_true (cn_updates_verify_file (file, hash, strlen (content), &error));
  g_assert_no_error (error);

  gchar *upper = g_ascii_strup (hash, -1);
  g_assert_true (cn_updates_verify_file (file, upper, 0, &error));
  g_assert_no_error (error);
  g_free (upper);

  gchar *wrong = g_strdup (hash);
  wrong[0] = wrong[0] == '0' ? '1' : '0';
  g_assert_false (cn_updates_verify_file (file, wrong, strlen (content),
                                          &error));
  g_assert_nonnull (error);
  g_assert_true (g_error_matches (error, G_IO_ERROR,
                                  G_IO_ERROR_INVALID_DATA));
  g_clear_error (&error);
  g_free (wrong);

  g_assert_false (cn_updates_verify_file (file, hash, strlen (content) + 1,
                                          &error));
  g_assert_nonnull (error);
  g_assert_true (g_error_matches (error, G_IO_ERROR,
                                  G_IO_ERROR_INVALID_DATA));
  g_clear_error (&error);

  g_assert_false (cn_updates_verify_file (file, "not-a-hash",
                                          strlen (content), &error));
  g_assert_nonnull (error);
  g_assert_true (g_error_matches (error, G_IO_ERROR,
                                  G_IO_ERROR_INVALID_ARGUMENT));
  g_clear_error (&error);

  gchar *missing = g_build_filename (tmp, "missing.bin", NULL);
  g_assert_false (cn_updates_verify_file (missing, hash, 0, &error));
  g_assert_nonnull (error);
  g_clear_error (&error);

  g_free (missing);
  g_free (hash);
  g_free (file);
  cn_remove_tree (tmp);
  g_free (tmp);
}

static void
test_fomod_parser (void)
{
  const gchar *xml =
    "<?xml version=\"1.0\" encoding=\"UTF-8\"?>"
    "<config><moduleName>Test</moduleName>"
    "<requiredInstallFiles>"
    "<file source=\"Core/req.txt\" destination=\"r6/tweaks/req.yaml\"/>"
    "</requiredInstallFiles>"
    "<installSteps><installStep name=\"Main\"><optionalFileGroups>"
    "<group name=\"Choice\" type=\"SelectExactlyOne\"><plugins>"
    "<plugin name=\"Recommended\"><description>Recommended pick"
    "</description><typeDescriptor><type name=\"Recommended\"/></typeDescriptor>"
    "<files><file source=\"Data/rec.txt\" destination=\"r6/tweaks/rec.yaml\"/>"
    "</files></plugin>"
    "<plugin name=\"Alternative\"><description>Alt pick</description>"
    "<typeDescriptor><type name=\"Optional\"/></typeDescriptor>"
    "<files><folder source=\"Data/alt\" destination=\"archive/pc/mod\"/>"
    "</files></plugin>"
    "<plugin name=\"Broken\"><typeDescriptor><type name=\"NotUsable\"/>"
    "</typeDescriptor><files><file source=\"Data/broken.txt\" "
    "destination=\"r6/tweaks/broken.yaml\"/></files></plugin>"
    "</plugins></group>"
    "<group name=\"Extras\" type=\"SelectAll\"><plugins>"
    "<plugin name=\"Extra A\"><typeDescriptor><type name=\"Optional\"/>"
    "</typeDescriptor><files><file source=\"Data/extra.txt\" "
    "destination=\"r6/tweaks/extra.yaml\"/></files></plugin>"
    "<plugin name=\"Extra Disabled\"><typeDescriptor><type name=\"NotUsable\"/>"
    "</typeDescriptor><files><file source=\"Data/nope.txt\" "
    "destination=\"r6/tweaks/nope.yaml\"/></files></plugin>"
    "</plugins></group>"
    "</optionalFileGroups></installStep></installSteps></config>";

  GError *error = NULL;
  CnFomodConfig *config = cn_fomod_load_data (xml, -1, &error);
  g_assert_no_error (error);
  g_assert_nonnull (config);
  g_assert_cmpuint (config->required->len, ==, 1);
  g_assert_cmpuint (config->groups->len, ==, 2);

  CnFomodGroup *choice = g_ptr_array_index (config->groups, 0);
  CnFomodGroup *extras = g_ptr_array_index (config->groups, 1);
  g_assert_cmpstr (choice->step_name, ==, "Main");
  g_assert_cmpstr (choice->name, ==, "Choice");
  g_assert_true (cn_fomod_group_is_exclusive (choice));
  g_assert_false (cn_fomod_group_is_exclusive (extras));
  g_assert_cmpuint (choice->plugins->len, ==, 3);
  CnFomodPlugin *recommended = g_ptr_array_index (choice->plugins, 0);
  g_assert_cmpstr (recommended->type, ==, "Recommended");
  g_assert_cmpstr (recommended->description, ==, "Recommended pick");
  g_assert_cmpstr (((CnFomodEntry *) g_ptr_array_index (
                      recommended->entries, 0))->destination,
                   ==, "r6/tweaks/rec.yaml");
  CnFomodPlugin *alternative = g_ptr_array_index (choice->plugins, 1);
  g_assert_true (((CnFomodEntry *) g_ptr_array_index (
                    alternative->entries, 0))->folder);
  CnFomodPlugin *broken = g_ptr_array_index (choice->plugins, 2);
  g_assert_cmpstr (broken->type, ==, "NotUsable");

  GPtrArray *defaults = cn_fomod_default_selection (config);
  g_assert_cmpuint (defaults->len, ==, 2);
  gboolean saw_recommended = FALSE;
  gboolean saw_extra = FALSE;
  gboolean saw_alternative = FALSE;

  for (guint i = 0; i < defaults->len; i++)
    {
      const gchar *key = g_ptr_array_index (defaults, i);

      if (g_strcmp0 (key, "g0:p0") == 0)
        saw_recommended = TRUE;
      else if (g_strcmp0 (key, "g1:p0") == 0)
        saw_extra = TRUE;
      else if (g_strcmp0 (key, "g0:p1") == 0)
        saw_alternative = TRUE;
    }

  g_assert_true (saw_recommended);
  g_assert_true (saw_extra);
  g_assert_false (saw_alternative);
  g_ptr_array_unref (defaults);

  gchar *root = g_dir_make_tmp ("cn-test-fomod-XXXXXX", NULL);
  gchar *source = g_build_filename (root, "source", NULL);
  gchar *dest = g_build_filename (root, "dest", NULL);
  gchar *req = g_build_filename (source, "Core", "req.txt", NULL);
  gchar *rec = g_build_filename (source, "Data", "rec.txt", NULL);
  gchar *alt_file = g_build_filename (source, "Data", "alt", "alt.archive",
                                      NULL);
  gchar *extra = g_build_filename (source, "Data", "extra.txt", NULL);
  g_assert_true (write_text (req, "required"));
  g_assert_true (write_text (rec, "recommended"));
  g_assert_true (write_text (alt_file, "alternative"));
  g_assert_true (write_text (extra, "extra"));

  GPtrArray *alternate = g_ptr_array_new_with_free_func (g_free);
  g_ptr_array_add (alternate, g_strdup ("g0:p1"));
  g_ptr_array_add (alternate, g_strdup ("g1:p0"));
  error = NULL;
  g_assert_true (cn_fomod_apply_selection (config, source, dest, alternate,
                                           &error));
  g_assert_no_error (error);

  gchar *dest_req = g_build_filename (dest, "r6", "tweaks", "req.yaml", NULL);
  gchar *dest_rec = g_build_filename (dest, "r6", "tweaks", "rec.yaml", NULL);
  gchar *dest_alt = g_build_filename (dest, "archive", "pc", "mod",
                                      "alt.archive", NULL);
  gchar *dest_extra = g_build_filename (dest, "r6", "tweaks", "extra.yaml",
                                        NULL);
  g_assert_true (g_file_test (dest_req, G_FILE_TEST_IS_REGULAR));
  g_assert_false (g_file_test (dest_rec, G_FILE_TEST_EXISTS));
  g_assert_true (g_file_test (dest_alt, G_FILE_TEST_IS_REGULAR));
  g_assert_true (g_file_test (dest_extra, G_FILE_TEST_IS_REGULAR));

  /* Unsafe FOMOD paths are rejected and never escape the destination. */
  const gchar *bad_xml =
    "<config><requiredInstallFiles>"
    "<file source=\"../escape.txt\" destination=\"r6/tweaks/x.yaml\"/>"
    "</requiredInstallFiles></config>";
  CnFomodConfig *bad = cn_fomod_load_data (bad_xml, -1, &error);
  g_assert_no_error (error);
  g_assert_nonnull (bad);
  gchar *bad_dest = g_build_filename (root, "bad-dest", NULL);
  error = NULL;
  g_assert_false (cn_fomod_apply_selection (bad, source, bad_dest, NULL,
                                            &error));
  g_assert_nonnull (error);
  g_clear_error (&error);
  g_assert_false (g_file_test (g_build_filename (root, "escape.txt", NULL),
                               G_FILE_TEST_EXISTS));

  cn_fomod_free (bad);
  g_free (bad_dest);
  g_free (dest_extra);
  g_free (dest_alt);
  g_free (dest_rec);
  g_free (dest_req);
  g_ptr_array_unref (alternate);
  g_free (extra);
  g_free (alt_file);
  g_free (rec);
  g_free (req);
  g_free (dest);
  g_free (source);
  cn_remove_tree (root);
  g_free (root);
  cn_fomod_free (config);
}

static void
test_filemap_loose_routing (void)
{
  gchar *mapped = cn_filemap_map_relative ("downloads/Outfit.archive");
  g_assert_cmpstr (mapped, ==, "archive/pc/mod/outfit.archive");
  g_free (mapped);
  mapped = cn_filemap_map_relative ("loose/Outfit.archive.xl");
  g_assert_cmpstr (mapped, ==, "archive/pc/mod/outfit.archive.xl");
  g_free (mapped);
  mapped = cn_filemap_map_relative ("tweak.xl");
  g_assert_cmpstr (mapped, ==, "archive/pc/mod/tweak.xl");
  g_free (mapped);
  mapped = cn_filemap_map_relative ("scripts/cool.reds");
  g_assert_cmpstr (mapped, ==, "r6/scripts/cool.reds");
  g_free (mapped);
  mapped = cn_filemap_map_relative ("archive/pc/patch/legacy.archive");
  g_assert_cmpstr (mapped, ==, "archive/pc/mod/legacy.archive");
  g_free (mapped);
  g_assert_null (cn_filemap_map_relative ("readme.txt"));
  g_assert_null (cn_filemap_map_relative ("../archive/pc/mod/evil.archive"));
}

static void
test_deployment_import_owner (void)
{
  gchar *root = g_dir_make_tmp ("cn-test-import-owner-XXXXXX", NULL);
  gchar *game = g_build_filename (root, "game", NULL);
  gchar *mod_root = g_build_filename (root, "store-mod", NULL);
  gchar *source = g_build_filename (mod_root, "archive", "pc", "mod",
                                    "store.archive", NULL);
  g_assert_true (write_text (source, "store-archive"));
  g_assert_cmpint (g_mkdir_with_parents (game, 0755), ==, 0);

  GError *error = NULL;
  guint added = 0;
  guint skipped = 0;
  g_assert_true (cn_deployment_import_mod_owned (game, mod_root, "store-mod",
                                                 &added, &skipped, &error));
  g_assert_no_error (error);
  g_assert_cmpuint (added, ==, 1);
  g_assert_cmpuint (skipped, ==, 0);

  gchar *journal_path = cn_deploy_journal_path (game);
  gchar *journal = NULL;
  g_assert_true (g_file_get_contents (journal_path, &journal, NULL, NULL));
  g_assert_nonnull (strstr (journal, "\"owner\" : \"store-mod\""));
  g_assert_nonnull (strstr (journal, "\"store-mod\""));

  gchar *modlist = cn_filemap_archive_modlist_path (game);
  gchar *modlist_contents = NULL;
  g_assert_true (g_file_get_contents (modlist, &modlist_contents, NULL,
                                      NULL));
  g_assert_nonnull (strstr (modlist_contents, "store.archive"));

  g_free (modlist_contents);
  g_free (modlist);
  g_free (journal);
  g_free (journal_path);
  cn_remove_tree (root);
  g_free (root);
  g_free (source);
  g_free (mod_root);
  g_free (game);
}

static void
test_pack_load_validate (void)
{
  gchar *path = test_pack_path ();
  GError *error = NULL;
  CnPack *pack = cn_pack_load_file (path, &error);

  g_assert_no_error (error);
  g_assert_nonnull (pack);
  g_assert_cmpint (pack->schema_version, ==, 1);
  g_assert_cmpuint (pack->mods->len, >, 0);
  g_assert_cmpuint (pack->groups->len, >, 0);
  g_assert_nonnull (cn_pack_find_mod (pack, "red4ext"));
  g_assert_nonnull (cn_pack_find_group (pack, "core"));

  GPtrArray *issues = NULL;
  g_assert_true (cn_pack_validate (pack, &issues));
  g_assert_true (issues == NULL || issues->len == 0);

  if (issues != NULL)
    g_ptr_array_unref (issues);

  cn_pack_free (pack);
  g_free (path);
}

static void
test_deps_enhanced (void)
{
  gchar *path = test_pack_path ();
  CnPack *pack = cn_pack_load_file (path, NULL);
  CnPackPlaystyle *style = NULL;

  g_assert_nonnull (pack);

  for (guint i = 0; i < pack->playstyles->len; i++)
    {
      CnPackPlaystyle *candidate = g_ptr_array_index (pack->playstyles, i);

      if (g_strcmp0 (candidate->id, "enhanced") == 0)
        style = candidate;
    }

  g_assert_nonnull (style);

  GPtrArray *missing = NULL;
  GPtrArray *enabled = cn_deps_resolve (pack, style->enabled_groups,
                                        style->enabled_mods, &missing);

  g_assert_nonnull (enabled);
  g_assert_cmpuint (enabled->len, >, 0);
  g_assert_true (missing == NULL || missing->len == 0);

  /* Every required dependency of every enabled mod must be present. */
  for (guint i = 0; i < enabled->len; i++)
    {
      const gchar *key = g_ptr_array_index (enabled, i);
      CnPackMod *mod = cn_pack_find_mod (pack, key);

      g_assert_nonnull (mod);

      for (guint r = 0; r < mod->required->len; r++)
        {
          const gchar *dep = g_ptr_array_index (mod->required, r);
          g_assert_true (g_ptr_array_find_with_equal_func (
            enabled, dep, g_str_equal, NULL));
        }
    }

  g_ptr_array_unref (enabled);

  if (missing != NULL)
    g_ptr_array_unref (missing);

  cn_pack_free (pack);
  g_free (path);
}

static void
test_provider_table (void)
{
  GPtrArray *providers = cn_provider_list ();

  g_assert_cmpuint (providers->len, ==, 3);

  CnProvider *open77 = cn_provider_find ("open77");
  g_assert_nonnull (open77);
  g_assert_false (open77->linux_client);
  g_assert_true (open77->uses_proton);
  g_assert_nonnull (open77->server_api);

  gchar *uri = cn_provider_connect_uri (open77, "42");
  g_assert_cmpstr (uri, ==, "open77://connect?server=42");
  g_free (uri);

  CnProvider *nightcoop = cn_provider_find ("nightcoop");
  g_assert_nonnull (nightcoop);
  g_assert_null (nightcoop->connect_uri);

  cn_providers_free (providers);
}

static void
test_overlay_roundtrip (void)
{
  gchar *root = g_dir_make_tmp ("cn-test-overlay-XXXXXX", NULL);
  g_assert_nonnull (root);

  gchar *mods_dir = g_build_filename (root, "mods", NULL);
  gchar *mod_dir = g_build_filename (mods_dir, "Sky0_Test", NULL);
  gchar *meta = g_build_filename (mod_dir, "meta.ini", NULL);
  gchar *asset = g_build_filename (mod_dir, "archive", "pc", "mod",
                                   "test.archive", NULL);

  g_assert_true (write_text (meta,
    "[General]\n"
    "modid=1\n"
    "fileid=2\n"
    "nexusname=Sky0 Test Outfit\n"
    "author=SkylineXXC\n"
    "version=1.0\n"
    "nexusurl=https://www.nexusmods.com/cyberpunk2077/mods/1\n"));
  g_assert_true (write_text (asset, "outfit-bytes"));

  GPtrArray *mods = cn_mods_scan (mods_dir, "Sky0_");
  g_assert_cmpuint (mods->len, ==, 1);

  CnMod *mod = g_ptr_array_index (mods, 0);
  g_assert_true (mod->personal);
  g_assert_cmpstr (mod->name, ==, "Sky0 Test Outfit");
  g_assert_cmpint (mod->mod_id, ==, 1);

  gchar *overlay_path = g_build_filename (root, "local-pack.json", NULL);
  GError *error = NULL;
  g_assert_true (cn_overlay_write (overlay_path, mods, TRUE, &error));
  g_assert_no_error (error);

  JsonParser *parser = json_parser_new ();
  g_assert_true (json_parser_load_from_file (parser, overlay_path, &error));
  g_assert_no_error (error);

  JsonObject *object = json_node_get_object (json_parser_get_root (parser));
  JsonArray *entries = json_object_get_array_member (object, "mods");

  g_assert_cmpuint (json_array_get_length (entries), ==, 1);

  JsonObject *entry = json_array_get_object_element (entries, 0);
  const gchar *sha = json_object_get_string_member (entry, "sha256");

  g_assert_nonnull (sha);
  g_assert_cmpuint (strlen (sha), ==, 64);
  g_assert_true (json_object_get_boolean_member (entry, "personal"));

  g_object_unref (parser);
  cn_mods_free (mods);
  cn_remove_tree (root);
  g_free (overlay_path);
  g_free (asset);
  g_free (meta);
  g_free (mod_dir);
  g_free (mods_dir);
  g_free (root);
}

static void
test_selection_roundtrip (void)
{
  gchar *path = test_pack_path ();
  CnPack *pack = cn_pack_load_file (path, NULL);
  g_assert_nonnull (pack);

  CnSelection *selection = cn_selection_for_playstyle (pack, "open77");
  g_assert_nonnull (selection);
  g_assert_cmpstr (selection->playstyle_id, ==, "open77");

  cn_selection_set_group (selection, "appearance", TRUE);
  cn_selection_set_mod (selection, "virtual-atelier", FALSE);

  gchar *root = g_dir_make_tmp ("cn-test-selection-XXXXXX", NULL);
  gchar *dest = g_build_filename (root, "selection.json", NULL);
  GError *error = NULL;

  g_assert_true (cn_selection_save (selection, dest, &error));
  g_assert_no_error (error);

  CnSelection *loaded = cn_selection_load (dest);
  g_assert_nonnull (loaded);
  g_assert_cmpstr (loaded->playstyle_id, ==, "open77");
  g_assert_true (cn_selection_has_group (loaded, "appearance"));
  g_assert_true (cn_selection_has_disabled_mod (loaded, "virtual-atelier"));

  cn_selection_free (loaded);
  cn_selection_free (selection);
  cn_remove_tree (root);
  g_free (dest);
  g_free (root);
  cn_pack_free (pack);
  g_free (path);
}

static void
test_install_find_folder (void)
{
  gchar *root = g_dir_make_tmp ("cn-test-install-XXXXXX", NULL);
  g_assert_nonnull (root);

  gchar *mods_dir = g_build_filename (root, "mods", NULL);
  gchar *mod_dir = g_build_filename (mods_dir, "ArchiveXL", NULL);
  gchar *meta = g_build_filename (mod_dir, "meta.ini", NULL);
  gchar *asset = g_build_filename (mod_dir, "archive", "pc", "mod",
                                   "archivexl.archive", NULL);

  g_assert_true (write_text (meta,
    "[General]\n"
    "modid = 4198\n"
    "fileid = 184341\n"
    "nexusname = ArchiveXL\n"
    "author = psiberx\n"
    "version = 1.28.13\n"));
  g_assert_true (write_text (asset, "framework-bytes"));

  GPtrArray *mods = cn_mods_scan (mods_dir, "Sky0_");
  g_assert_cmpuint (mods->len, ==, 1);

  gchar *pack_path = test_pack_path ();
  CnPack *pack = cn_pack_load_file (pack_path, NULL);
  g_assert_nonnull (pack);

  CnPackMod *archivexl = cn_pack_find_mod (pack, "archivexl");
  g_assert_nonnull (archivexl);

  CnMod *found = cn_install_find_folder (archivexl, mods);
  g_assert_nonnull (found);
  g_assert_cmpstr (found->folder_name, ==, "ArchiveXL");

  /* A mod the collection does not contain stays unmatched. */
  CnPackMod *equipment = cn_pack_find_mod (pack, "equipment-ex");
  g_assert_nonnull (equipment);
  g_assert_null (cn_install_find_folder (equipment, mods));

  cn_pack_free (pack);
  cn_mods_free (mods);
  cn_remove_tree (root);
  g_free (asset);
  g_free (meta);
  g_free (mod_dir);
  g_free (mods_dir);
  g_free (pack_path);
  g_free (root);
}

static void
test_store_choose_file (void)
{
  CnStoreFile main = { .file_id = 1, .category = "MAIN", .uploaded = 100 };
  CnStoreFile optional_new = {
    .file_id = 2, .category = "OPTIONAL", .uploaded = 900,
  };
  CnStoreFile optional_primary = {
    .file_id = 3, .category = "OPTIONAL", .primary = TRUE, .uploaded = 50,
  };
  CnStoreFile old = {
    .file_id = 4, .category = "OLD_VERSION", .uploaded = 1000,
  };
  CnStoreFile update = {
    .file_id = 5, .category = "UPDATE", .uploaded = 1000,
  };

  GPtrArray *files = g_ptr_array_new ();
  g_ptr_array_add (files, &optional_new);
  g_ptr_array_add (files, &old);
  g_ptr_array_add (files, &main);
  g_ptr_array_add (files, &update);

  g_assert_true (cn_store_choose_file (files) == &main);

  g_ptr_array_remove (files, &main);
  g_assert_true (cn_store_choose_file (files) == &optional_new);

  g_ptr_array_add (files, &optional_primary);
  g_assert_true (cn_store_choose_file (files) == &optional_primary);

  GPtrArray *empty = g_ptr_array_new ();
  g_assert_null (cn_store_choose_file (empty));
  g_ptr_array_free (empty, TRUE);
  g_ptr_array_free (files, TRUE);
}


static void
test_settings_roundtrip (void)
{
  gchar *root = g_dir_make_tmp ("cn-test-settings-XXXXXX", NULL);
  g_assert_nonnull (root);

  gchar *path = g_build_filename (root, "settings.ini", NULL);
  gchar *old_override = g_strdup (g_getenv ("NCPD_SETTINGS_FILE"));
  g_setenv ("NCPD_SETTINGS_FILE", path, TRUE);

  GError *error = NULL;
  CnSettings *defaults = cn_settings_load ();
  g_assert_no_error (error);
  g_assert_nonnull (defaults);
  g_assert_cmpuint (defaults->store_page_size, ==,
                    CN_SETTINGS_DEFAULT_STORE_PAGE_SIZE);
  g_assert_true (defaults->hide_adult);
  g_assert_true (defaults->auto_update_check);
  cn_settings_free (defaults);

  g_assert_true (write_text (
    path,
    "[account]\n"
    "api_key=  test-key-123  \n"
    "\n[store]\n"
    "store_page_size=999\n"
    "hide_adult=no\n"
    "\n[behavior]\n"
    "auto_update_check=off\n"));
  CnSettings *loaded = cn_settings_load ();
  g_assert_cmpstr (loaded->api_key, ==, "test-key-123");
  g_assert_cmpuint (loaded->store_page_size, ==,
                    CN_SETTINGS_MAX_STORE_PAGE_SIZE);
  g_assert_false (loaded->hide_adult);
  g_assert_false (loaded->auto_update_check);
  cn_settings_free (loaded);

  CnSettings *saved = cn_settings_load ();
  g_free (saved->client_id);
  saved->client_id = g_strdup ("client-abc");
  g_free (saved->mods_dir);
  saved->mods_dir = g_strdup ("/tmp/mods");
  g_free (saved->downloads_dir);
  saved->downloads_dir = g_strdup ("/tmp/downloads");
  g_free (saved->amethyst_dir);
  saved->amethyst_dir = g_strdup ("/tmp/amethyst");
  saved->store_page_size = 36;
  saved->hide_adult = FALSE;
  saved->auto_update_check = FALSE;

  g_assert_true (cn_settings_save (saved, &error));
  g_assert_no_error (error);
  cn_settings_free (saved);

  CnSettings *reloaded = cn_settings_load ();
  g_assert_cmpstr (reloaded->client_id, ==, "client-abc");
  g_assert_cmpstr (reloaded->api_key, ==, "test-key-123");
  g_assert_cmpstr (reloaded->mods_dir, ==, "/tmp/mods");
  g_assert_cmpstr (reloaded->downloads_dir, ==, "/tmp/downloads");
  g_assert_cmpstr (reloaded->amethyst_dir, ==, "/tmp/amethyst");
  g_assert_cmpuint (reloaded->store_page_size, ==, 36);
  g_assert_false (reloaded->hide_adult);
  g_assert_false (reloaded->auto_update_check);
  cn_settings_free (reloaded);

  if (old_override != NULL)
    g_setenv ("NCPD_SETTINGS_FILE", old_override, TRUE);
  else
    g_unsetenv ("NCPD_SETTINGS_FILE");

  g_free (old_override);
  cn_remove_tree (root);
  g_free (path);
  g_free (root);
}

static void
test_legacy_constants_frozen (void)
{
  /* These historic spellings are intentionally duplicated here: the test is
   * the guard that prevents a typo in cn-legacy.h from breaking migration. */
  gchar *env_name = cn_legacy_env_name ("SETTINGS_FILE");
  g_assert_cmpstr (env_name, ==, "CYBER_NEXUS_SETTINGS_FILE");
  g_free (env_name);

  g_assert_cmpstr (CN_LEGACY_CONFIG_DIR, ==, "cyber-nexus");
  g_assert_cmpstr (CN_LEGACY_DATA_DIR, ==, "cyber-nexus");
  g_assert_cmpstr (CN_LEGACY_MODS_DIR, ==, "cyber-nexus-mods");
  g_assert_cmpstr (CN_LEGACY_GITHUB_REPO, ==, "0pl1v10n/cyber-nexus");
  g_assert_cmpstr (CN_LEGACY_GITHUB_HOST_PATH, ==,
                     "github.com/0pl1v10n/cyber-nexus");
  g_assert_cmpstr (CN_LEGACY_API_KEY_SECRET_SCHEMA, ==,
                     "io.github._0pl1v10n.CyberNexus.ApiKey");
  g_assert_cmpstr (CN_LEGACY_TOKEN_SECRET_SCHEMA, ==,
                     "io.github._0pl1v10n.CyberNexus.Token");

  gchar *mods = cn_legacy_mods_path ("/tmp/example-library");
  g_assert_cmpstr (mods, ==, "/tmp/example-library/cyber-nexus-mods");
  g_free (mods);
}

static void
test_env_override_legacy (void)
{
  gchar *legacy_name = cn_legacy_env_name ("UNIT_TEST_OVERRIDE");

  g_unsetenv ("NCPD_UNIT_TEST_OVERRIDE");
  g_unsetenv (legacy_name);
  g_assert_null (cn_env_override ("UNIT_TEST_OVERRIDE"));

  g_setenv (legacy_name, "legacy", TRUE);
  g_assert_cmpstr (cn_env_override ("UNIT_TEST_OVERRIDE"), ==, "legacy");

  g_setenv ("NCPD_UNIT_TEST_OVERRIDE", "current", TRUE);
  g_assert_cmpstr (cn_env_override ("UNIT_TEST_OVERRIDE"), ==, "current");

  g_unsetenv ("NCPD_UNIT_TEST_OVERRIDE");
  g_unsetenv (legacy_name);
  g_free (legacy_name);
}

static void
test_legacy_settings_import (void)
{
  gchar *root = g_dir_make_tmp ("cn-test-legacy-settings-XXXXXX", NULL);
  g_assert_nonnull (root);

  gchar *old_xdg = g_strdup (g_getenv ("XDG_CONFIG_HOME"));
  gchar *old_override = g_strdup (g_getenv ("NCPD_SETTINGS_FILE"));
  gchar *legacy_env_name = cn_legacy_env_name ("SETTINGS_FILE");
  gchar *old_legacy_override = g_strdup (g_getenv (legacy_env_name));
  g_unsetenv ("NCPD_SETTINGS_FILE");
  g_unsetenv (legacy_env_name);
  g_setenv ("XDG_CONFIG_HOME", root, TRUE);

  gchar *legacy_dir = g_build_filename (root, CN_LEGACY_CONFIG_DIR, NULL);
  g_assert_cmpint (g_mkdir_with_parents (legacy_dir, 0755), ==, 0);
  gchar *legacy_path = g_build_filename (legacy_dir, "settings.ini", NULL);
  gchar *legacy_contents = g_strdup_printf (
    "[account]\n"
    "api_key=legacy-key-456\n"
    "\n[pack]\n"
    "pack_source_url=https://%s/releases/latest/download/pack.json\n"
    "\n[updates]\n"
    "github_repo=%s\n"
    "\n[store]\n"
    "store_page_size=12\n"
    "hide_adult=false\n",
    CN_LEGACY_GITHUB_HOST_PATH, CN_LEGACY_GITHUB_REPO);
  g_assert_true (write_text (legacy_path, legacy_contents));
  g_free (legacy_contents);

  CnSettings *loaded = cn_settings_load ();
  g_assert_nonnull (loaded);
  g_assert_cmpstr (loaded->api_key, ==, "legacy-key-456");
  g_assert_cmpstr (loaded->github_repo, ==, "0pl1v10n/ncpd");
  g_assert_nonnull (strstr (loaded->pack_source_url,
                            "github.com/0pl1v10n/ncpd/releases/latest/download/pack.json"));
  g_assert_cmpuint (loaded->store_page_size, ==, 12);
  g_assert_false (loaded->hide_adult);

  GError *error = NULL;
  g_assert_true (cn_settings_save (loaded, &error));
  g_assert_no_error (error);
  cn_settings_free (loaded);

  gchar *new_path = g_build_filename (root, "ncpd", "settings.ini", NULL);
  g_assert_true (g_file_test (new_path, G_FILE_TEST_IS_REGULAR));

  /* Blank the current ini key and clear the keyring: the still-on-disk
   * legacy plaintext must be consulted instead of reporting no key. */
  CnSettings *cleared = cn_settings_load ();
  g_assert_nonnull (cleared);
  g_free (cleared->api_key);
  cleared->api_key = g_strdup ("");
  g_assert_true (cn_settings_save (cleared, &error));
  g_assert_no_error (error);
  cn_settings_free (cleared);

  CnSettings *shadow = cn_settings_load ();
  g_assert_nonnull (shadow);
  g_assert_cmpstr (shadow->api_key, ==, "legacy-key-456");
  g_assert_cmpuint (shadow->store_page_size, ==, 12);
  g_free (shadow->api_key);
  shadow->api_key = g_strdup ("");
  g_assert_true (cn_settings_save (shadow, &error));
  g_assert_no_error (error);
  cn_settings_free (shadow);

  g_free (new_path);
  g_free (legacy_path);
  g_free (legacy_dir);
  if (old_xdg != NULL)
    g_setenv ("XDG_CONFIG_HOME", old_xdg, TRUE);
  else
    g_unsetenv ("XDG_CONFIG_HOME");
  if (old_override != NULL)
    g_setenv ("NCPD_SETTINGS_FILE", old_override, TRUE);
  else
    g_unsetenv ("NCPD_SETTINGS_FILE");
  if (old_legacy_override != NULL)
    g_setenv (legacy_env_name, old_legacy_override, TRUE);
  else
    g_unsetenv (legacy_env_name);
  g_free (legacy_env_name);
  g_free (old_xdg);
  g_free (old_override);
  g_free (old_legacy_override);
  cn_remove_tree (root);
  g_free (root);
}

static void
test_deployment_import_remove (void)
{
  gchar *root = g_dir_make_tmp ("cn-test-deploy-XXXXXX", NULL);
  g_assert_nonnull (root);

  gchar *game = g_build_filename (root, "game", NULL);
  gchar *library = g_build_filename (root, "mods", NULL);
  gchar *mod1 = g_build_filename (library, "ModOne", NULL);
  gchar *mod2 = g_build_filename (library, "ModTwo", NULL);
  gchar *mod3 = g_build_filename (library, "ModConflict", NULL);
  gchar *mod4 = g_build_filename (library, "ModUnmanaged", NULL);
  gchar *file1 = g_build_filename (mod1, "archive", "pc", "mod", "one.archive",
                                   NULL);
  gchar *meta1 = g_build_filename (mod1, "meta.ini", NULL);
  gchar *file2 = g_build_filename (mod2, "r6", "tweaks", "two.yaml", NULL);
  gchar *file3 = g_build_filename (mod3, "r6", "tweaks", "two.yaml", NULL);
  gchar *file4 = g_build_filename (mod4, "r6", "tweaks", "unmanaged.yaml",
                                   NULL);

  g_assert_true (write_text (file1, "one-bytes"));
  g_assert_true (write_text (meta1, "[General]\nmodid=1\n"));
  g_assert_true (write_text (file2, "two-bytes"));
  g_assert_true (write_text (file3, "different-bytes"));
  g_assert_true (write_text (file4, "unmanaged-mod-bytes"));

  gchar *target1 = g_build_filename (game, "archive", "pc", "mod",
                                     "one.archive", NULL);
  gchar *target2 = g_build_filename (game, "r6", "tweaks", "two.yaml", NULL);
  gchar *target4 = g_build_filename (game, "r6", "tweaks", "unmanaged.yaml",
                                     NULL);
  gchar *journal = cn_deploy_journal_path (game);

  GError *error = NULL;
  guint added = 0;
  guint skipped = 0;

  g_assert_true (cn_deployment_import_mod (game, mod1, &added, &skipped,
                                           &error));
  g_assert_no_error (error);
  g_assert_cmpuint (added, ==, 1);
  g_assert_cmpuint (skipped, ==, 0);
  g_assert_true (g_file_test (target1, G_FILE_TEST_IS_REGULAR));
  g_assert_false (g_file_test (g_build_filename (game, "meta.ini", NULL),
                               G_FILE_TEST_EXISTS));
  g_assert_true (g_file_test (journal, G_FILE_TEST_IS_REGULAR));

  g_assert_true (cn_deployment_import_mod (game, mod1, &added, &skipped,
                                           &error));
  g_assert_no_error (error);
  g_assert_cmpuint (added, ==, 0);
  g_assert_cmpuint (skipped, ==, 1);

  g_assert_true (cn_deployment_import_mod (game, mod2, &added, &skipped,
                                           &error));
  g_assert_no_error (error);
  g_assert_cmpuint (added, ==, 1);
  g_assert_true (g_file_test (target2, G_FILE_TEST_IS_REGULAR));

  GPtrArray *failures = NULL;
  g_assert_true (cn_deployment_verify (game, &failures, &error));
  g_assert_no_error (error);
  g_assert_true (failures == NULL || failures->len == 0);
  if (failures != NULL)
    g_ptr_array_unref (failures);

  /* Conflicting with an already deployed file is rejected. */
  g_assert_false (cn_deployment_import_mod (game, mod3, &added, &skipped,
                                            &error));
  g_assert_nonnull (error);
  g_assert_true (g_error_matches (error, G_IO_ERROR, G_IO_ERROR_EXISTS));
  g_clear_error (&error);

  gchar *contents = NULL;
  g_assert_true (g_file_get_contents (target2, &contents, NULL, NULL));
  g_assert_cmpstr (contents, ==, "two-bytes");
  g_free (contents);

  /* Refuse to overwrite an unmanaged game file. */
  g_assert_true (write_text (target4, "stock-or-other-mod"));
  g_assert_false (cn_deployment_import_mod (game, mod4, &added, &skipped,
                                            &error));
  g_assert_nonnull (error);
  g_assert_true (g_error_matches (error, G_IO_ERROR, G_IO_ERROR_EXISTS));
  g_clear_error (&error);
  g_assert_true (g_file_get_contents (target4, &contents, NULL, NULL));
  g_assert_cmpstr (contents, ==, "stock-or-other-mod");
  g_free (contents);
  g_assert_true (cn_deployment_verify (game, &failures, &error));
  g_assert_no_error (error);
  if (failures != NULL)
    g_ptr_array_unref (failures);

  /* Removing one source leaves the other source deployed. */
  g_assert_true (cn_deployment_remove_source (game, mod1, &error));
  g_assert_no_error (error);
  g_assert_false (g_file_test (target1, G_FILE_TEST_EXISTS));
  g_assert_true (g_file_test (target2, G_FILE_TEST_IS_REGULAR));
  g_assert_true (g_file_test (journal, G_FILE_TEST_IS_REGULAR));

  g_assert_true (cn_deployment_verify (game, &failures, &error));
  g_assert_no_error (error);
  g_assert_true (failures == NULL || failures->len == 0);
  if (failures != NULL)
    g_ptr_array_unref (failures);

  g_assert_true (cn_deployment_remove_source (game, mod2, &error));
  g_assert_no_error (error);
  g_assert_false (g_file_test (target2, G_FILE_TEST_EXISTS));
  g_assert_false (g_file_test (journal, G_FILE_TEST_EXISTS));

  g_free (target4);
  g_free (target2);
  g_free (target1);
  g_free (journal);
  g_free (file4);
  g_free (file3);
  g_free (file2);
  g_free (meta1);
  g_free (file1);
  g_free (mod4);
  g_free (mod3);
  g_free (mod2);
  g_free (mod1);
  g_free (library);
  g_free (game);
  cn_remove_tree (root);
  g_free (root);
}

static JsonObject *
find_filter_condition (JsonArray *filter, const gchar *member)
{
  for (guint i = 0; i < json_array_get_length (filter); i++)
    {
      JsonNode *node = json_array_get_element (filter, i);

      if (node == NULL || !JSON_NODE_HOLDS_OBJECT (node))
        continue;

      JsonObject *object = json_node_get_object (node);

      if (json_object_has_member (object, member))
        return object;
    }

  return NULL;
}

static void
test_store_search_variables (void)
{
  GError *error = NULL;
  gchar *variables = cn_store_build_search_variables (
    "8597", "downloads", "Gameplay", TRUE, 12, 24);
  g_assert_nonnull (variables);

  JsonParser *parser = json_parser_new ();
  g_assert_true (json_parser_load_from_data (parser, variables, -1, &error));
  g_assert_no_error (error);

  JsonObject *root = json_node_get_object (json_parser_get_root (parser));
  g_assert_cmpint (json_object_get_int_member (root, "count"), ==, 12);
  g_assert_cmpint (json_object_get_int_member (root, "offset"), ==, 24);

  JsonObject *filter = json_object_get_object_member (root, "filter");
  g_assert_cmpstr (json_object_get_string_member (filter, "op"), ==, "AND");
  JsonArray *conditions = json_object_get_array_member (filter, "filter");
  g_assert_cmpuint (json_array_get_length (conditions), ==, 4);

  JsonObject *game = find_filter_condition (conditions, "gameDomainName");
  g_assert_nonnull (game);
  JsonObject *game_value = json_object_get_object_member (game,
                                                           "gameDomainName");
  g_assert_cmpstr (json_object_get_string_member (game_value, "value"), ==,
                   "cyberpunk2077");

  JsonObject *category = find_filter_condition (conditions, "categoryName");
  g_assert_nonnull (category);
  JsonObject *category_value = json_object_get_object_member (category,
                                                               "categoryName");
  g_assert_cmpstr (json_object_get_string_member (category_value, "value"),
                   ==, "Gameplay");
  g_assert_cmpstr (json_object_get_string_member (category_value, "op"), ==,
                   "EQUALS");

  JsonObject *adult = find_filter_condition (conditions, "adultContent");
  g_assert_nonnull (adult);
  JsonObject *adult_value = json_object_get_object_member (adult,
                                                            "adultContent");
  g_assert_false (json_object_get_boolean_member (adult_value, "value"));

  JsonObject *numeric = find_filter_condition (conditions, "modId");
  g_assert_nonnull (numeric);
  JsonArray *mod_ids = json_object_get_array_member (numeric, "modId");
  g_assert_cmpuint (json_array_get_length (mod_ids), ==, 1);
  JsonObject *mod_id_value = json_array_get_object_element (mod_ids, 0);
  g_assert_cmpstr (json_object_get_string_member (mod_id_value, "value"), ==,
                   "8597");

  g_object_unref (parser);
  g_free (variables);

  variables = cn_store_build_search_variables ("outfit", "updated", NULL,
                                               FALSE, 24, 0);
  parser = json_parser_new ();
  g_assert_true (json_parser_load_from_data (parser, variables, -1, &error));
  g_assert_no_error (error);
  root = json_node_get_object (json_parser_get_root (parser));
  filter = json_object_get_object_member (root, "filter");
  conditions = json_object_get_array_member (filter, "filter");
  g_assert_cmpuint (json_array_get_length (conditions), ==, 2);
  g_assert_null (find_filter_condition (conditions, "adultContent"));
  JsonObject *name = find_filter_condition (conditions, "name");
  g_assert_nonnull (name);
  JsonArray *names = json_object_get_array_member (name, "name");
  g_assert_cmpuint (json_array_get_length (names), ==, 1);
  JsonObject *name_value = json_array_get_object_element (names, 0);
  g_assert_cmpstr (json_object_get_string_member (name_value, "value"), ==,
                   "outfit");
  g_assert_cmpstr (json_object_get_string_member (name_value, "op"), ==,
                   "WILDCARD");
  g_assert_cmpint (json_object_get_int_member (root, "count"), ==, 24);
  g_assert_cmpint (json_object_get_int_member (root, "offset"), ==, 0);

  g_object_unref (parser);
  g_free (variables);
}

static void
test_store_parse_files (void)
{
  GError *error = NULL;
  const gchar *wrapped =
    "{\"file_updates\":[],\"files\":["
    "{\"file_id\":11,\"name\":\"Main file\",\"version\":\"1.0\","
    "\"category_name\":\"MAIN\",\"file_name\":\"main.zip\","
    "\"uploaded_timestamp\":100,\"is_primary\":true,\"size_kb\":2048},"
    "{\"file_id\":12,\"name\":\"Optional file\",\"version\":\"0.9\","
    "\"category_name\":\"OPTIONAL\",\"file_name\":\"optional.zip\","
    "\"uploaded_timestamp\":200,\"is_primary\":false,\"size_kb\":512}"
    "]}";

  GPtrArray *files = cn_store_parse_files_json (8597, wrapped, &error);
  g_assert_no_error (error);
  g_assert_nonnull (files);
  g_assert_cmpuint (files->len, ==, 2);

  CnStoreFile *main = g_ptr_array_index (files, 0);
  g_assert_cmpint (main->file_id, ==, 11);
  g_assert_cmpstr (main->name, ==, "Main file");
  g_assert_cmpstr (main->category, ==, "MAIN");
  g_assert_true (main->primary);
  g_assert_cmpuint (main->size, ==, 2048u * 1024u);
  g_assert_true (cn_store_choose_file (files) == main);
  cn_store_files_free (files);

  const gchar *array_response =
    "[{\"file_id\":21,\"name\":\"Array file\","
    "\"category_name\":\"MAIN\",\"uploaded_timestamp\":300}]";
  files = cn_store_parse_files_json (8597, array_response, &error);
  g_assert_no_error (error);
  g_assert_nonnull (files);
  g_assert_cmpuint (files->len, ==, 1);
  g_assert_cmpint (((CnStoreFile *) g_ptr_array_index (files, 0))->file_id,
                   ==, 21);
  cn_store_files_free (files);

  const gchar *invalid = "{\"message\":\"Rate limited\"}";
  error = NULL;
  g_test_expect_message (NULL, G_LOG_LEVEL_WARNING,
                         "*invalid file list response*");
  files = cn_store_parse_files_json (8597, invalid, &error);
  g_test_assert_expected_messages ();
  g_assert_null (files);
  g_assert_nonnull (error);
  g_assert_true (g_error_matches (error, G_IO_ERROR,
                                  G_IO_ERROR_INVALID_DATA));
  g_assert_nonnull (strstr (error->message,
                            "Nexus returned an invalid file list for mod 8597"));
  g_assert_nonnull (strstr (error->message, "Rate limited"));
  g_clear_error (&error);
}

static gboolean
has_mod_named (GPtrArray *mods, const gchar *folder_name, const gchar *source)
{
  for (guint i = 0; i < mods->len; i++)
    {
      CnMod *mod = g_ptr_array_index (mods, i);

      if (g_strcmp0 (mod->folder_name, folder_name) == 0 &&
          (source == NULL || g_strcmp0 (mod->source, source) == 0))
        return TRUE;
    }

  return FALSE;
}

static void
test_scan_sources (void)
{
  gchar *root = g_dir_make_tmp ("cn-test-sources-XXXXXX", NULL);
  g_assert_nonnull (root);

  gchar *library = g_build_filename (root, "library", NULL);
  gchar *game = g_build_filename (root, "game", NULL);
  gchar *amethyst = g_build_filename (root, "amethyst", NULL);

  gchar *paths[] = {
    g_build_filename (library, "FromLibrary", "meta.ini", NULL),
    g_build_filename (library, "FromLibrary", "archive", "pc", "mod",
                      "lib.archive", NULL),
    g_build_filename (game, "mods", "RedMod", "info.json", NULL),
    g_build_filename (game, "bin", "x64", "plugins", "SomePlugin.asi", NULL),
    g_build_filename (game, "bin", "x64", "plugins", "cyber_engine_tweaks",
                      "mods", "CetMod", "init.lua", NULL),
    g_build_filename (game, "red4ext", "plugins", "RedExt", "RedExt.dll",
                      NULL),
    g_build_filename (game, "archive", "pc", "mod", "Loose.archive", NULL),
    g_build_filename (game, "archive", "pc", "mod", "ArchMod",
                      "ArchMod.archive", NULL),
    g_build_filename (game, "r6", "tweaks", "TweakFile.yaml", NULL),
    g_build_filename (game, "r6", "tweaks", "TweakDir", "inner.yaml", NULL),
    g_build_filename (game, "r6", "scripts", "Loose.reds", NULL),
    g_build_filename (game, "r6", "scripts", "ScriptDir", "script.reds",
                      NULL),
    g_build_filename (game, "r6", "input", "InputMod.xml", NULL),
    g_build_filename (game, "r6", "audioware", "AudioMod", "audio.wav", NULL),
    g_build_filename (game, "ImmersiveThirdPerson.dll", NULL),
    g_build_filename (game, "libcrypto-1_1-x64.dll", NULL),
    g_build_filename (amethyst, "mods", "AmethystMod", "meta.ini", NULL),
    g_build_filename (amethyst, "mods", "AmethystMod", "archive", "pc", "mod",
                      "amethyst.archive", NULL),
  };

  g_assert_true (write_text (paths[0],
                             "[General]\nnexusname=Library Mod\nmodid=5\n"));
  for (guint i = 1; i < G_N_ELEMENTS (paths); i++)
    g_assert_true (write_text (paths[i], "data"));

  GPtrArray *mods = cn_mods_scan_sources (library, NULL, game, amethyst,
                                          "Sky0_");
  g_assert_nonnull (mods);

  g_assert_true (has_mod_named (mods, "FromLibrary", "NCPD"));
  g_assert_true (has_mod_named (mods, "RedMod", "REDmod"));
  g_assert_true (has_mod_named (mods, "SomePlugin.asi", "Plugin"));
  g_assert_true (has_mod_named (mods, "CetMod", "CET"));
  g_assert_true (has_mod_named (mods, "RedExt", "RED4EXT"));
  g_assert_true (has_mod_named (mods, "Loose.archive", "Archive"));
  g_assert_true (has_mod_named (mods, "ArchMod", "Archive"));
  g_assert_true (has_mod_named (mods, "TweakFile.yaml", "Tweak"));
  g_assert_true (has_mod_named (mods, "TweakDir", "Tweak"));
  g_assert_true (has_mod_named (mods, "Loose.reds", "Script"));
  g_assert_true (has_mod_named (mods, "ScriptDir", "Script"));
  g_assert_true (has_mod_named (mods, "InputMod.xml", "Input"));
  g_assert_true (has_mod_named (mods, "AudioMod", "Audioware"));
  g_assert_true (has_mod_named (mods, "ImmersiveThirdPerson.dll",
                                "Game DLL"));
  g_assert_false (has_mod_named (mods, "libcrypto-1_1-x64.dll", NULL));
  g_assert_true (has_mod_named (mods, "AmethystMod", "Amethyst"));

  cn_mods_free (mods);
  for (guint i = 0; i < G_N_ELEMENTS (paths); i++)
    g_free (paths[i]);
  g_free (amethyst);
  g_free (game);
  g_free (library);
  cn_remove_tree (root);
  g_free (root);
}

static void
test_scan_amethyst (void)
{
  gchar *root = g_dir_make_tmp ("cn-test-amethyst-XXXXXX", NULL);
  g_assert_nonnull (root);

  gchar *game = g_build_filename (root, "game", NULL);
  gchar *library = g_build_filename (root, "library", NULL);
  gchar *config = g_build_filename (root, "config", NULL);
  gchar *staging = g_build_filename (root, "staging", NULL);
  g_assert_cmpint (g_mkdir_with_parents (game, 0755), ==, 0);

  gchar *paths_json = g_build_filename (config, "games", "Cyberpunk 2077",
                                        "paths.json", NULL);
  gchar *paths_contents = g_strdup_printf (
    "{\"staging_path\":\"%s\"}", staging);
  g_assert_true (write_text (paths_json, paths_contents));
  g_free (paths_contents);

  g_assert_true (write_text (g_build_filename (staging, "mods", "MetaMod",
                                               "meta.ini", NULL),
                             "[General]\nmodid=77\nnexusname=Meta Mod\n"));
  g_assert_true (write_text (g_build_filename (staging, "mods", "MetaMod",
                                               "payload.txt", NULL),
                             "meta-payload"));
  g_assert_true (write_text (g_build_filename (staging, "mods", "NoMetaMod",
                                               "payload.txt", NULL),
                             "no-meta-payload"));

  GPtrArray *amethyst = cn_mods_scan_amethyst (game, config, NULL);
  g_assert_nonnull (amethyst);
  g_assert_cmpuint (amethyst->len, ==, 2);
  g_assert_true (has_mod_named (amethyst, "MetaMod", "Amethyst"));
  g_assert_true (has_mod_named (amethyst, "NoMetaMod", "Amethyst"));
  cn_mods_free (amethyst);

  /* The same folders are excluded from the deployable merged scan. */
  GPtrArray *merged = cn_mods_scan_sources_ex (library, NULL, game, config,
                                               NULL, FALSE);
  g_assert_nonnull (merged);
  g_assert_cmpuint (merged->len, ==, 0);
  cn_mods_free (merged);

  /* Game gate: no game directory, no Amethyst results. */
  GPtrArray *gated = cn_mods_scan_amethyst (NULL, config, NULL);
  g_assert_cmpuint (gated->len, ==, 0);
  cn_mods_free (gated);

  /* Override may point at the staging root. */
  amethyst = cn_mods_scan_amethyst (game, staging, NULL);
  g_assert_cmpuint (amethyst->len, ==, 2);
  cn_mods_free (amethyst);

  g_free (paths_json);
  g_free (staging);
  g_free (config);
  g_free (library);
  g_free (game);
  cn_remove_tree (root);
  g_free (root);
}

static void
test_no_game_gating (void)
{
  gchar *root = g_dir_make_tmp ("cn-test-nogame-XXXXXX", NULL);
  g_assert_nonnull (root);

  gchar *game = g_build_filename (root, "game", NULL);
  gchar *steam = g_build_filename (root, "steam", NULL);
  gchar *mods_dir = g_build_filename (root, "mods", NULL);
  gchar *amethyst = g_build_filename (root, "amethyst", NULL);
  gchar *mod_file = g_build_filename (mods_dir, "StagedMod", "meta.ini", NULL);
  gchar *amethyst_file = g_build_filename (amethyst, "mods", "AmethystMod",
                                           "meta.ini", NULL);

  g_assert_cmpint (g_mkdir_with_parents (steam, 0755), ==, 0);
  g_assert_true (write_text (mod_file, "[General]\nmodid=11\n"));
  g_assert_true (write_text (amethyst_file, "[General]\nmodid=12\n"));

  gchar *legacy_mods_env = cn_legacy_env_name ("MODS_DIR");
  gchar *old_mods = g_strdup (g_getenv ("NCPD_MODS_DIR"));
  gchar *old_legacy = g_strdup (g_getenv (legacy_mods_env));
  g_unsetenv ("NCPD_MODS_DIR");
  g_unsetenv (legacy_mods_env);

  /* No game + stale Steam library: never pick or create ncpd-mods. */
  gchar *library = cn_mods_default_dir (steam, game);
  g_assert_null (library);
  gchar *steam_library = g_build_filename (steam, "ncpd-mods", NULL);
  g_assert_false (g_file_test (steam_library, G_FILE_TEST_EXISTS));
  g_free (steam_library);

  gchar *game_library = cn_mods_default_dir (NULL, game);
  g_assert_null (game_library);

  /* Explicit environment override is still returned without creating it. */
  g_setenv ("NCPD_MODS_DIR", mods_dir, TRUE);
  gchar *override = cn_mods_default_dir (steam, game);
  g_assert_cmpstr (override, ==, mods_dir);
  g_free (override);

  /* Scanning is game-gated even when both mod library and Amethyst staging
   * contain real folders. */
  GPtrArray *scanned = cn_mods_scan_sources (mods_dir, steam, game, amethyst,
                                             NULL);
  g_assert_nonnull (scanned);
  g_assert_cmpuint (scanned->len, ==, 0);
  cn_mods_free (scanned);

  if (old_mods != NULL)
    g_setenv ("NCPD_MODS_DIR", old_mods, TRUE);
  else
    g_unsetenv ("NCPD_MODS_DIR");
  if (old_legacy != NULL)
    g_setenv (legacy_mods_env, old_legacy, TRUE);
  else
    g_unsetenv (legacy_mods_env);
  g_free (legacy_mods_env);
  g_free (old_mods);
  g_free (old_legacy);

  g_free (amethyst_file);
  g_free (mod_file);
  g_free (amethyst);
  g_free (mods_dir);
  g_free (steam);
  g_free (game);
  cn_remove_tree (root);
  g_free (root);
}

static CnFramework *
find_framework (GPtrArray *frameworks, const gchar *id)
{
  for (guint i = 0; i < frameworks->len; i++)
    {
      CnFramework *framework = g_ptr_array_index (frameworks, i);

      if (g_strcmp0 (framework->id, id) == 0)
        return framework;
    }

  return NULL;
}

static void
test_framework_detection (void)
{
  gchar *root = g_dir_make_tmp ("cn-test-framework-XXXXXX", NULL);
  g_assert_nonnull (root);

  gchar *game = g_build_filename (root, "game", NULL);
  gchar *mods_dir = g_build_filename (root, "mods", NULL);
  gchar *empty_amethyst = g_build_filename (root, "amethyst", NULL);
  gchar *staged_file = g_build_filename (mods_dir, "ArchiveXL", "payload.dll",
                                         NULL);
  gchar *staged_meta = g_build_filename (mods_dir, "ArchiveXL", "meta.ini",
                                         NULL);
  gchar *disabled_file = g_build_filename (mods_dir, "TweakXL",
                                           "payload.dll", NULL);
  gchar *disabled_meta = g_build_filename (mods_dir, "TweakXL", "meta.ini",
                                           NULL);
  g_assert_cmpint (g_mkdir_with_parents (empty_amethyst, 0755), ==, 0);
  g_assert_true (write_text (staged_file, "staged"));
  g_assert_true (write_text (staged_meta, "[General]\nmodid=21\n"));
  g_assert_true (write_text (disabled_file, "disabled"));
  g_assert_true (write_text (disabled_meta, "[General]\nmodid=22\n"));

  /* Absent game: framework detection is empty even with staged mods. */
  GPtrArray *none = cn_frameworks_detect (game, mods_dir, NULL);
  g_assert_nonnull (none);
  g_assert_cmpuint (none->len, ==, 0);
  cn_frameworks_free (none);

  gchar *red4ext = g_build_filename (game, "red4ext", "RED4ext.dll", NULL);
  gchar *scc = g_build_filename (game, "engine", "tools", "scc.exe", NULL);
  g_assert_true (write_text (red4ext, "dll"));
  g_assert_true (write_text (scc, "exe"));

  GPtrArray *mods = cn_mods_scan_sources (mods_dir, NULL, game,
                                          empty_amethyst, NULL);
  g_assert_nonnull (mods);

  GHashTable *enabled = g_hash_table_new (g_str_hash, g_str_equal);
  g_hash_table_add (enabled, (gpointer) "ArchiveXL");

  GPtrArray *frameworks = cn_frameworks_detect_ex (game, mods, enabled);
  g_assert_nonnull (frameworks);

  CnFramework *f = find_framework (frameworks, "red4ext");
  g_assert_nonnull (f);
  g_assert_cmpint (f->state, ==, CN_FRAMEWORK_INSTALLED);

  f = find_framework (frameworks, "redscript");
  g_assert_nonnull (f);
  g_assert_cmpint (f->state, ==, CN_FRAMEWORK_INSTALLED);

  f = find_framework (frameworks, "archivexl");
  g_assert_nonnull (f);
  g_assert_cmpint (f->state, ==, CN_FRAMEWORK_NOT_DEPLOYED);

  f = find_framework (frameworks, "tweakxl");
  g_assert_nonnull (f);
  g_assert_cmpint (f->state, ==, CN_FRAMEWORK_NOT_ENABLED);

  f = find_framework (frameworks, "cet");
  g_assert_nonnull (f);
  g_assert_cmpint (f->state, ==, CN_FRAMEWORK_MISSING);
  g_assert_cmpstr (cn_framework_state_name (f->state), ==, "missing");

  g_hash_table_destroy (enabled);
  cn_frameworks_free (frameworks);
  cn_mods_free (mods);

  g_free (scc);
  g_free (red4ext);
  g_free (disabled_meta);
  g_free (disabled_file);
  g_free (staged_meta);
  g_free (staged_file);
  g_free (empty_amethyst);
  g_free (mods_dir);
  g_free (game);
  cn_remove_tree (root);
  g_free (root);
}

static void
test_filemap_and_modlist (void)
{
  gchar *mapped = cn_filemap_map_relative (
    "Wrapper/archive/pc/patch/MyMod.archive");
  g_assert_cmpstr (mapped, ==, "archive/pc/mod/mymod.archive");
  g_free (mapped);

  mapped = cn_filemap_map_relative ("Loose.Archive");
  g_assert_cmpstr (mapped, ==, "archive/pc/mod/loose.archive");
  g_free (mapped);

  mapped = cn_filemap_map_relative ("subdir/Loose.xl");
  g_assert_cmpstr (mapped, ==, "archive/pc/mod/loose.xl");
  g_free (mapped);

  mapped = cn_filemap_map_relative ("Script.reds");
  g_assert_cmpstr (mapped, ==, "r6/scripts/script.reds");
  g_free (mapped);

  mapped = cn_filemap_map_relative ("r6/tweaks/Thing.yaml");
  g_assert_cmpstr (mapped, ==, "r6/tweaks/thing.yaml");
  g_free (mapped);

  g_assert_null (cn_filemap_map_relative ("README.txt"));
  g_assert_null (cn_filemap_map_relative ("../r6/escape.reds"));
  g_assert_null (cn_filemap_map_relative ("/etc/passwd"));
  g_assert_null (cn_filemap_map_relative (""));

  gchar *root = g_dir_make_tmp ("cn-test-filemap-XXXXXX", NULL);
  gchar *game = g_build_filename (root, "game", NULL);
  g_assert_cmpint (g_mkdir_with_parents (game, 0755), ==, 0);

  gchar *source_root = g_build_filename (root, "src", NULL);
  gchar *src_a = g_build_filename (source_root, "archive", "pc", "mod",
                                   "alpha.archive", NULL);
  gchar *src_b = g_build_filename (source_root, "archive", "pc", "mod",
                                   "beta.archive", NULL);
  g_assert_true (write_text (src_a, "alpha"));
  g_assert_true (write_text (src_b, "beta"));

  CnDeployment *deployment = cn_deployment_new ();
  GError *error = NULL;
  g_assert_true (cn_deployment_add_tree_owned (deployment, source_root,
                                               "mod-b", &error));
  g_assert_no_error (error);

  GPtrArray *load_order = g_ptr_array_new_with_free_func (g_free);
  g_ptr_array_add (load_order, g_strdup ("mod-b"));
  g_ptr_array_add (load_order, g_strdup ("mod-a"));
  cn_deployment_set_load_order (deployment, load_order);
  g_ptr_array_unref (load_order);

  GPtrArray *ordered = cn_filemap_order_archives (deployment,
                                                  deployment->load_order);
  g_assert_cmpuint (ordered->len, ==, 2);
  g_assert_cmpstr (g_ptr_array_index (ordered, 0), ==, "alpha.archive");
  g_assert_cmpstr (g_ptr_array_index (ordered, 1), ==, "beta.archive");
  g_ptr_array_unref (ordered);

  gchar *modlist = cn_filemap_archive_modlist_path (game);
  gchar *modlist_dir = g_path_get_dirname (modlist);
  g_assert_cmpint (g_mkdir_with_parents (modlist_dir, 0755), ==, 0);
  g_assert_true (write_text (modlist, "custom.archive\r\n"));

  GPtrArray *names = g_ptr_array_new_with_free_func (g_free);
  g_ptr_array_add (names, g_strdup ("alpha.archive"));
  g_ptr_array_add (names, g_strdup ("beta.archive"));

  gboolean written = FALSE;
  g_assert_true (cn_filemap_write_modlist (game, names, &written, &error));
  g_assert_no_error (error);
  g_assert_false (written);
  gchar *contents = NULL;
  g_assert_true (g_file_get_contents (modlist, &contents, NULL, NULL));
  g_assert_cmpstr (contents, ==, "custom.archive\r\n");
  g_free (contents);

  g_assert_cmpint (g_remove (modlist), ==, 0);
  g_assert_true (cn_filemap_write_modlist (game, names, &written, &error));
  g_assert_no_error (error);
  g_assert_true (written);
  g_assert_true (cn_filemap_is_managed_modlist (game));
  g_assert_true (g_file_get_contents (modlist, &contents, NULL, NULL));
  g_assert_cmpstr (contents, ==, "alpha.archive\r\nbeta.archive\r\n");
  g_free (contents);

  g_assert_true (cn_filemap_cleanup_modlist (game, &error));
  g_assert_no_error (error);
  g_assert_false (g_file_test (modlist, G_FILE_TEST_EXISTS));
  g_assert_false (cn_filemap_is_managed_modlist (game));

  /* A user-edited generated modlist is preserved when cleaning up. */
  g_assert_true (cn_filemap_write_modlist (game, names, &written, &error));
  g_assert_no_error (error);
  g_assert_true (write_text (modlist, "user-edited.archive\r\n"));
  g_assert_true (cn_filemap_cleanup_modlist (game, &error));
  g_assert_no_error (error);
  g_assert_true (g_file_test (modlist, G_FILE_TEST_IS_REGULAR));
  g_assert_true (g_file_get_contents (modlist, &contents, NULL, NULL));
  g_assert_cmpstr (contents, ==, "user-edited.archive\r\n");
  g_free (contents);

  g_ptr_array_unref (names);
  cn_deployment_free (deployment);
  g_free (modlist_dir);
  g_free (modlist);
  g_free (src_b);
  g_free (src_a);
  g_free (source_root);
  g_free (game);
  cn_remove_tree (root);
  g_free (root);
}

static void
test_deploy_modes (void)
{
  const CnDeployMode modes[] = {
    CN_DEPLOY_HARDLINK,
    CN_DEPLOY_SYMLINK,
    CN_DEPLOY_COPY,
  };

  for (guint m = 0; m < G_N_ELEMENTS (modes); m++)
    {
      gchar *root = g_dir_make_tmp ("cn-test-deploy-mode-XXXXXX", NULL);
      gchar *game = g_build_filename (root, "game", NULL);
      gchar *source = g_build_filename (root, "source", NULL);
      gchar *source_file = g_build_filename (source, "r6", "tweaks", "a.yaml",
                                             NULL);
      gchar *archive_file = g_build_filename (source, "archive", "pc", "mod",
                                              "mode.archive", NULL);
      g_assert_true (write_text (source_file, "mode-content"));
      g_assert_true (write_text (archive_file, "archive-content"));
      g_assert_cmpint (g_mkdir_with_parents (game, 0755), ==, 0);

      CnDeployment *deployment = cn_deployment_new ();
      cn_deployment_set_mode (deployment, modes[m]);
      GError *error = NULL;
      g_assert_true (cn_deployment_add_tree_owned (deployment, source,
                                                   "mode-mod", &error));
      g_assert_true (cn_deployment_apply_replace (deployment, game, TRUE,
                                                  &error));
      g_assert_no_error (error);

      gchar *target = g_build_filename (game, "r6", "tweaks", "a.yaml", NULL);
      GStatBuf st;
      g_assert_cmpint (g_lstat (target, &st), ==, 0);

      if (modes[m] == CN_DEPLOY_SYMLINK)
        g_assert_true (S_ISLNK (st.st_mode));
      else
        g_assert_true (S_ISREG (st.st_mode));

      if (modes[m] == CN_DEPLOY_COPY)
        g_assert_cmpuint (st.st_nlink, ==, 1);
      else if (modes[m] == CN_DEPLOY_HARDLINK)
        g_assert_cmpuint (st.st_nlink, >=, 2);

      gchar *contents = NULL;
      g_assert_true (g_file_get_contents (target, &contents, NULL, NULL));
      g_assert_cmpstr (contents, ==, "mode-content");
      g_free (contents);

      gchar *modlist = cn_filemap_archive_modlist_path (game);
      g_assert_true (g_file_get_contents (modlist, &contents, NULL, NULL));
      g_assert_cmpstr (contents, ==, "mode.archive\r\n");
      g_free (contents);

      GPtrArray *failures = NULL;
      g_assert_true (cn_deployment_verify (game, &failures, &error));
      g_assert_no_error (error);
      if (failures != NULL)
        g_ptr_array_unref (failures);

      g_assert_true (cn_deployment_undeploy (game, &error));
      g_assert_no_error (error);
      g_assert_false (g_file_test (target, G_FILE_TEST_EXISTS));
      g_assert_false (g_file_test (modlist, G_FILE_TEST_EXISTS));
      g_assert_false (g_file_test (cn_deploy_journal_path (game),
                                   G_FILE_TEST_EXISTS));

      g_free (modlist);
      g_free (target);
      cn_deployment_free (deployment);
      g_free (archive_file);
      g_free (source_file);
      g_free (source);
      g_free (game);
      cn_remove_tree (root);
      g_free (root);
    }
}

static void
test_deploy_replace_rollback (void)
{
  gchar *root = g_dir_make_tmp ("cn-test-deploy-replace-XXXXXX", NULL);
  gchar *game = g_build_filename (root, "game", NULL);
  gchar *source1 = g_build_filename (root, "source1", NULL);
  gchar *source2 = g_build_filename (root, "source2", NULL);
  g_assert_cmpint (g_mkdir_with_parents (game, 0755), ==, 0);

  gchar *file1 = g_build_filename (source1, "r6", "tweaks", "first.yaml", NULL);
  gchar *file2 = g_build_filename (source2, "r6", "tweaks", "second.yaml",
                                   NULL);
  gchar *blocked_src = g_build_filename (source2, "r6", "tweaks", "blocked.yaml",
                                         NULL);
  g_assert_true (write_text (file1, "first-v1"));
  g_assert_true (write_text (file2, "second"));
  g_assert_true (write_text (blocked_src, "blocked-mod"));

  GError *error = NULL;
  CnDeployment *plan1 = cn_deployment_new ();
  cn_deployment_set_mode (plan1, CN_DEPLOY_SYMLINK);
  g_assert_true (cn_deployment_add_tree_owned (plan1, source1, "mod-one",
                                               &error));
  g_assert_true (cn_deployment_apply_replace (plan1, game, TRUE, &error));
  g_assert_no_error (error);

  gchar *target1 = g_build_filename (game, "r6", "tweaks", "first.yaml", NULL);
  gchar *journal = cn_deploy_journal_path (game);
  gchar *prior_journal = NULL;
  g_assert_true (g_file_get_contents (journal, &prior_journal, NULL, NULL));

  /* Block the new deployment with an unmanaged game file at the target path. */
  gchar *blocked_target = g_build_filename (game, "r6", "tweaks",
                                            "blocked.yaml", NULL);
  g_assert_true (write_text (blocked_target, "stock-content"));

  CnDeployment *plan2 = cn_deployment_new ();
  cn_deployment_set_mode (plan2, CN_DEPLOY_SYMLINK);
  g_assert_true (cn_deployment_add_tree_owned (plan2, source2, "mod-two",
                                               &error));
  error = NULL;
  g_assert_false (cn_deployment_apply_replace (plan2, game, TRUE, &error));
  g_assert_nonnull (error);
  g_clear_error (&error);

  /* Old deployment, symlink mode, journal and modlist are restored. */
  GStatBuf st;
  g_assert_cmpint (g_lstat (target1, &st), ==, 0);
  g_assert_true (S_ISLNK (st.st_mode));
  gchar *contents = NULL;
  g_assert_true (g_file_get_contents (target1, &contents, NULL, NULL));
  g_assert_cmpstr (contents, ==, "first-v1");
  g_free (contents);

  gchar *after_journal = NULL;
  g_assert_true (g_file_get_contents (journal, &after_journal, NULL, NULL));
  g_assert_cmpstr (after_journal, ==, prior_journal);
  g_free (after_journal);

  gchar *blocked_after = NULL;
  g_assert_true (g_file_get_contents (blocked_target, &blocked_after, NULL,
                                      NULL));
  g_assert_cmpstr (blocked_after, ==, "stock-content");
  g_free (blocked_after);

  GPtrArray *failures = NULL;
  g_assert_true (cn_deployment_verify (game, &failures, &error));
  g_assert_no_error (error);
  if (failures != NULL)
    g_ptr_array_unref (failures);

  /* A valid replacement now succeeds and removes files from the old plan. */
  g_assert_cmpint (g_remove (blocked_target), ==, 0);
  g_assert_true (cn_deployment_apply_replace (plan2, game, TRUE, &error));
  g_assert_no_error (error);
  g_assert_false (g_file_test (target1, G_FILE_TEST_EXISTS));
  gchar *target2 = g_build_filename (game, "r6", "tweaks", "second.yaml",
                                     NULL);
  g_assert_true (g_file_test (target2, G_FILE_TEST_IS_REGULAR));

  g_free (target2);
  g_free (prior_journal);
  g_free (journal);
  g_free (target1);
  g_free (blocked_target);
  g_free (blocked_src);
  g_free (file2);
  g_free (file1);
  cn_deployment_free (plan2);
  cn_deployment_free (plan1);
  g_free (source2);
  g_free (source1);
  g_free (game);
  cn_remove_tree (root);
  g_free (root);
}

static void
test_custom_mods (void)
{
  const gchar *pack_json =
    "{\"schema_version\":1,\"pack_version\":\"1.0\",\"min_app_version\":\"0\","
    "\"game\":{\"steam_app_id\":1091500,\"nexus_domain\":\"cyberpunk2077\","
    "\"nexus_game_id\":3333},"
    "\"groups\":[{\"id\":\"g\",\"name\":\"Group\",\"optional\":true}],"
    "\"mods\":["
    "{\"key\":\"mod-a\",\"name\":\"Mod A\",\"nexus_mod_id\":1,\"file_id\":1,"
    "\"version\":\"1\",\"role\":\"optional\",\"group\":\"g\","
    "\"dependencies\":{\"required\":[],\"optional\":[],\"recommended\":[]},"
    "\"conflicts\":[]}],"
    "\"playstyles\":[]}";

  GError *error = NULL;
  CnPack *pack = cn_pack_load_data (pack_json, -1, &error);
  g_assert_no_error (error);
  g_assert_nonnull (pack);

  gchar *root = g_dir_make_tmp ("cn-test-custom-mods-XXXXXX", NULL);
  g_assert_nonnull (root);
  gchar *library = g_build_filename (root, "library", NULL);

  g_assert_true (write_text (g_build_filename (library, "PackMatched", "meta.ini", NULL),
                             "[General]\nmodid=1\nfileid=1\nnexusname=Mod A\n"));
  g_assert_true (write_text (g_build_filename (library, "PackMatched", "archive",
                                               "pc", "mod", "pack.archive", NULL),
                             "pack-bytes"));
  g_assert_true (write_text (g_build_filename (library, "CustomOne", "meta.ini", NULL),
                             "[General]\nmodid=99\nfileid=9\nnexusname=Custom One\n"));
  g_assert_true (write_text (g_build_filename (library, "CustomOne", "r6",
                                               "tweaks", "custom.yaml", NULL),
                             "custom-bytes"));
  g_assert_true (write_text (g_build_filename (library, "DisabledOne", "meta.ini", NULL),
                             "[General]\nmodid=100\nfileid=10\nnexusname=Disabled One\n"));
  g_assert_true (write_text (g_build_filename (library, "DisabledOne", "r6",
                                               "tweaks", "disabled.yaml", NULL),
                             "disabled-bytes"));

  GPtrArray *mods = cn_mods_scan (library, NULL);
  g_assert_cmpuint (mods->len, ==, 3);

  CnMod *custom = cn_mods_find_by_custom_key (mods, "custom:NCPD:CustomOne");
  g_assert_nonnull (custom);
  g_assert_true (cn_mod_is_custom_candidate (custom));
  g_assert_true (cn_mod_is_custom_key ("custom:NCPD:CustomOne"));
  g_assert_false (cn_mod_is_custom_key ("mod-a"));

  gchar *custom_key = cn_mod_custom_key (custom);
  g_assert_cmpstr (custom_key, ==, "custom:NCPD:CustomOne");

  GPtrArray *selection_enabled = g_ptr_array_new_with_free_func (g_free);
  GPtrArray *selection_disabled = g_ptr_array_new_with_free_func (g_free);
  g_ptr_array_add (selection_enabled, g_strdup (custom_key));
  g_ptr_array_add (selection_enabled, g_strdup ("custom:NCPD:PackMatched"));
  g_ptr_array_add (selection_enabled, g_strdup ("custom:NCPD:DisabledOne"));
  g_ptr_array_add (selection_disabled, g_strdup ("custom:NCPD:DisabledOne"));

  g_assert_true (cn_install_custom_selected (selection_enabled,
                                             selection_disabled, custom_key));
  g_assert_false (cn_install_custom_selected (selection_enabled,
                                              selection_disabled,
                                              "custom:NCPD:DisabledOne"));

  GPtrArray *enabled_customs = cn_install_enabled_custom_keys (
    pack, mods, selection_enabled, selection_disabled);
  g_assert_cmpuint (enabled_customs->len, ==, 1);
  g_assert_cmpstr (g_ptr_array_index (enabled_customs, 0), ==, custom_key);
  g_ptr_array_unref (enabled_customs);

  /* Enabled pack + custom keys both reach the deployment plan. */
  GPtrArray *enabled = g_ptr_array_new_with_free_func (g_free);
  g_ptr_array_add (enabled, g_strdup ("mod-a"));
  g_ptr_array_add (enabled, g_strdup (custom_key));
  GPtrArray *missing = NULL;
  GPtrArray *conflicts = NULL;
  CnDeployment *deployment = cn_install_plan_ex (
    pack, enabled, mods, NULL, &missing, &conflicts, &error);
  g_assert_no_error (error);
  g_assert_nonnull (deployment);
  g_assert_cmpuint (missing->len, ==, 0);
  g_assert_cmpuint (conflicts->len, ==, 0);

  gboolean found_pack = FALSE;
  gboolean found_custom = FALSE;
  gboolean found_disabled = FALSE;

  for (guint i = 0; i < deployment->files->len; i++)
    {
      CnDeployFile *file = g_ptr_array_index (deployment->files, i);

      if (g_strcmp0 (file->relative, "archive/pc/mod/pack.archive") == 0 &&
          g_strcmp0 (file->owner, "mod-a") == 0)
        found_pack = TRUE;
      if (g_strcmp0 (file->relative, "r6/tweaks/custom.yaml") == 0 &&
          g_strcmp0 (file->owner, custom_key) == 0)
        found_custom = TRUE;
      if (strstr (file->relative, "disabled.yaml") != NULL)
        found_disabled = TRUE;
    }

  g_assert_true (found_pack);
  g_assert_true (found_custom);
  g_assert_false (found_disabled);
  cn_deployment_free (deployment);
  g_ptr_array_unref (missing);
  g_ptr_array_unref (conflicts);
  g_ptr_array_unref (enabled);

  /* A missing custom folder is a conflict, never a deployment-blocking
   * missing pack folder. */
  enabled = g_ptr_array_new_with_free_func (g_free);
  g_ptr_array_add (enabled, g_strdup ("custom:NCPD:Ghost"));
  deployment = cn_install_plan_ex (pack, enabled, mods, NULL, &missing,
                                   &conflicts, &error);
  g_assert_no_error (error);
  g_assert_nonnull (deployment);
  g_assert_cmpuint (missing->len, ==, 0);
  g_assert_cmpuint (conflicts->len, ==, 1);
  cn_deployment_free (deployment);
  g_ptr_array_unref (missing);
  g_ptr_array_unref (conflicts);
  g_ptr_array_unref (enabled);

  /* Playstyle replacement preserves explicit custom choices. */
  CnSelection *source = cn_selection_new ();
  cn_selection_set_mod (source, custom_key, TRUE);
  cn_selection_set_mod (source, "custom:NCPD:DisabledOne", FALSE);
  g_ptr_array_add (source->load_order, g_strdup (custom_key));
  CnSelection *target = cn_selection_new ();
  cn_selection_preserve_custom_mods (target, source);
  g_assert_true (cn_selection_has_enabled_mod (target, custom_key));
  g_assert_true (cn_selection_has_disabled_mod (target,
                                                "custom:NCPD:DisabledOne"));
  g_assert_cmpuint (target->load_order->len, ==, 1);
  g_assert_cmpstr (g_ptr_array_index (target->load_order, 0), ==, custom_key);
  cn_selection_free (target);
  cn_selection_free (source);

  g_ptr_array_unref (selection_enabled);
  g_ptr_array_unref (selection_disabled);
  g_free (custom_key);
  cn_mods_free (mods);
  cn_pack_free (pack);
  cn_remove_tree (root);
  g_free (library);
  g_free (root);
}

static void
test_install_plan_conflicts (void)
{
  const gchar *pack_json =
    "{\"schema_version\":1,\"pack_version\":\"1.0\",\"min_app_version\":\"0\","
    "\"game\":{\"steam_app_id\":1091500,\"nexus_domain\":\"cyberpunk2077\","
    "\"nexus_game_id\":3333},"
    "\"groups\":[{\"id\":\"g\",\"name\":\"Group\",\"optional\":true}],"
    "\"mods\":["
    "{\"key\":\"mod-a\",\"name\":\"Mod A\",\"nexus_mod_id\":1,\"file_id\":1,"
    "\"version\":\"1\",\"role\":\"optional\",\"group\":\"g\","
    "\"dependencies\":{\"required\":[],\"optional\":[],\"recommended\":[]},"
    "\"conflicts\":[]},"
    "{\"key\":\"mod-b\",\"name\":\"Mod B\",\"nexus_mod_id\":2,\"file_id\":2,"
    "\"version\":\"1\",\"role\":\"optional\",\"group\":\"g\","
    "\"dependencies\":{\"required\":[],\"optional\":[],\"recommended\":[]},"
    "\"conflicts\":[]}],"
    "\"playstyles\":[]}";

  GError *error = NULL;
  CnPack *pack = cn_pack_load_data (pack_json, -1, &error);
  g_assert_no_error (error);
  g_assert_nonnull (pack);

  gchar *root = g_dir_make_tmp ("cn-test-plan-XXXXXX", NULL);
  gchar *mods_dir = g_build_filename (root, "mods", NULL);
  gchar *a_file = g_build_filename (mods_dir, "mod-a", "r6", "tweaks",
                                    "shared.yaml", NULL);
  gchar *b_file = g_build_filename (mods_dir, "mod-b", "r6", "tweaks",
                                    "shared.yaml", NULL);
  gchar *b_only = g_build_filename (mods_dir, "mod-b", "r6", "tweaks",
                                    "b.yaml", NULL);
  g_assert_true (write_text (a_file, "from-a"));
  g_assert_true (write_text (b_file, "from-b"));
  g_assert_true (write_text (b_only, "b-only"));

  GPtrArray *mods = cn_mods_scan_lenient (mods_dir, NULL, "NCPD");
  g_assert_cmpuint (mods->len, ==, 2);

  GPtrArray *enabled = g_ptr_array_new_with_free_func (g_free);
  g_ptr_array_add (enabled, g_strdup ("mod-a"));
  g_ptr_array_add (enabled, g_strdup ("mod-b"));
  GPtrArray *load_order = g_ptr_array_new_with_free_func (g_free);
  g_ptr_array_add (load_order, g_strdup ("mod-b"));
  g_ptr_array_add (load_order, g_strdup ("mod-a"));

  GPtrArray *missing = NULL;
  GPtrArray *conflicts = NULL;
  CnDeployment *deployment = cn_install_plan_ex (
    pack, enabled, mods, load_order, &missing, &conflicts, &error);
  g_assert_no_error (error);
  g_assert_nonnull (deployment);
  g_assert_cmpuint (missing != NULL ? missing->len : 0, ==, 0);
  g_assert_nonnull (conflicts);
  g_assert_cmpuint (conflicts->len, ==, 1);
  const gchar *conflict_text = g_ptr_array_index (conflicts, 0);
  g_assert_nonnull (strstr (conflict_text, "mod-b"));
  g_assert_nonnull (strstr (conflict_text, "mod-a"));

  gboolean found_shared = FALSE;
  for (guint i = 0; i < deployment->files->len; i++)
    {
      CnDeployFile *file = g_ptr_array_index (deployment->files, i);

      if (g_strcmp0 (file->relative, "r6/tweaks/shared.yaml") == 0)
        {
          found_shared = TRUE;
          g_assert_cmpstr (file->owner, ==, "mod-b");
          gchar *contents = NULL;
          g_assert_true (g_file_get_contents (file->source, &contents, NULL,
                                              NULL));
          g_assert_cmpstr (contents, ==, "from-b");
          g_free (contents);
        }
    }

  g_assert_true (found_shared);
  g_assert_cmpuint (deployment->files->len, ==, 2);

  g_ptr_array_unref (conflicts);
  g_ptr_array_unref (missing);
  g_ptr_array_unref (load_order);
  g_ptr_array_unref (enabled);
  cn_deployment_free (deployment);
  cn_mods_free (mods);
  cn_pack_free (pack);
  g_free (b_only);
  g_free (b_file);
  g_free (a_file);
  g_free (mods_dir);
  cn_remove_tree (root);
  g_free (root);
}

#ifdef HAVE_LIBARCHIVE
static gboolean
write_test_zip (const gchar *path, const gchar *const *names,
                const gchar *const *contents, guint count)
{
  struct archive *archive = archive_write_new ();
  archive_write_set_format_zip (archive);

  if (archive_write_open_filename (archive, path) != ARCHIVE_OK)
    {
      archive_write_free (archive);
      return FALSE;
    }

  for (guint i = 0; i < count; i++)
    {
      struct archive_entry *entry = archive_entry_new ();
      gsize length = strlen (contents[i]);

      archive_entry_set_pathname (entry, names[i]);
      archive_entry_set_filetype (entry, AE_IFREG);
      archive_entry_set_perm (entry, 0644);
      archive_entry_set_size (entry, (la_int64_t) length);

      if (archive_write_header (archive, entry) != ARCHIVE_OK)
        {
          archive_entry_free (entry);
          archive_write_close (archive);
          archive_write_free (archive);
          return FALSE;
        }

      if (length > 0 && archive_write_data (archive, contents[i], length) < 0)
        {
          archive_entry_free (entry);
          archive_write_close (archive);
          archive_write_free (archive);
          return FALSE;
        }

      archive_entry_free (entry);
    }

  archive_write_close (archive);
  archive_write_free (archive);
  return TRUE;
}
#endif

static void
test_archive_safety_and_fomod (void)
{
#ifndef HAVE_LIBARCHIVE
  g_test_skip ("libarchive is not available");
#else
  gchar *root = g_dir_make_tmp ("cn-test-archive-XXXXXX", NULL);
  g_assert_nonnull (root);
  gchar *mods_root = g_build_filename (root, "mods", NULL);
  gchar *zip = g_build_filename (root, "mod.zip", NULL);
  gchar *bad_zip = g_build_filename (root, "bad.zip", NULL);

  const gchar *fomod_xml =
    "<?xml version=\"1.0\" encoding=\"UTF-8\"?>"
    "<config>"
    "<requiredInstallFiles>"
    "<file source=\"Data/Required.txt\" "
    "destination=\"r6/tweaks/required.yaml\"/>"
    "</requiredInstallFiles>"
    "<installSteps><installStep name=\"Choices\"><optionalFileGroups>"
    "<group name=\"Pick\" type=\"SelectExactlyOne\"><plugins>"
    "<plugin name=\"A\"><typeDescriptor><type name=\"Recommended\"/>"
    "</typeDescriptor><files>"
    "<file source=\"Data/A.txt\" destination=\"r6/tweaks/a.yaml\"/>"
    "</files></plugin>"
    "<plugin name=\"B\"><typeDescriptor><type name=\"Optional\"/>"
    "</typeDescriptor><files>"
    "<file source=\"Data/B.txt\" destination=\"r6/tweaks/b.yaml\"/>"
    "</files></plugin>"
    "</plugins></group></optionalFileGroups></installStep></installSteps>"
    "</config>";

  const gchar *names[] = {
    "fomod/ModuleConfig.xml",
    "Data/Required.txt",
    "Data/A.txt",
    "Data/B.txt",
    "Wrapper/archive/pc/mod/example.archive",
  };
  const gchar *contents[] = {
    fomod_xml, "required", "choice-a", "choice-b", "archive-bytes",
  };
  g_assert_true (write_test_zip (zip, names, contents,
                                 G_N_ELEMENTS (names)));

  const CnArchiveIdentity identity = {
    .mod_id = 77,
    .file_id = 88,
    .name = "Test Mod",
    .nexus_name = "Test Mod Nexus",
    .version = "1.2.3",
    .author = "Author",
  };

  GError *error = NULL;
  gchar *installed = NULL;
  g_assert_true (cn_archive_install_ex (zip, mods_root, &identity, FALSE,
                                        &installed, &error));
  g_assert_no_error (error);
  g_assert_nonnull (installed);

  gchar *required = g_build_filename (installed, "r6", "tweaks",
                                      "required.yaml", NULL);
  gchar *choice_a = g_build_filename (installed, "r6", "tweaks", "a.yaml",
                                      NULL);
  gchar *choice_b = g_build_filename (installed, "r6", "tweaks", "b.yaml",
                                      NULL);
  gchar *meta = g_build_filename (installed, "meta.ini", NULL);
  gchar *text = NULL;
  g_assert_true (g_file_get_contents (required, &text, NULL, NULL));
  g_assert_cmpstr (text, ==, "required");
  g_free (text);
  g_assert_true (g_file_get_contents (choice_a, &text, NULL, NULL));
  g_assert_cmpstr (text, ==, "choice-a");
  g_free (text);
  g_assert_false (g_file_test (choice_b, G_FILE_TEST_EXISTS));
  g_assert_true (g_file_get_contents (meta, &text, NULL, NULL));
  g_assert_nonnull (strstr (text, "modid=77"));
  g_free (text);

  /* Path traversal in an archive is rejected. */
  const gchar *bad_names[] = { "../escape.txt" };
  const gchar *bad_contents[] = { "escape" };
  g_assert_true (write_test_zip (bad_zip, bad_names, bad_contents, 1));
  gchar *extract_dir = g_build_filename (root, "extract", NULL);
  error = NULL;
  g_assert_false (cn_archive_extract (bad_zip, extract_dir, &error));
  g_assert_nonnull (error);
  g_clear_error (&error);
  gchar *escape = g_build_filename (root, "escape.txt", NULL);
  g_assert_false (g_file_test (escape, G_FILE_TEST_EXISTS));
  g_free (escape);

  /* A failing replacement leaves the existing installation untouched. */
  const gchar *bad_fomod_xml =
    "<config><requiredInstallFiles>"
    "<file source=\"Missing.txt\" destination=\"r6/tweaks/x.yaml\"/>"
    "</requiredInstallFiles></config>";
  const gchar *fail_names[] = { "fomod/ModuleConfig.xml", "Data/Required.txt" };
  const gchar *fail_contents[] = { bad_fomod_xml, "required" };
  gchar *fail_zip = g_build_filename (root, "fail.zip", NULL);
  g_assert_true (write_test_zip (fail_zip, fail_names, fail_contents, 2));
  error = NULL;
  g_assert_false (cn_archive_install_ex (fail_zip, mods_root, &identity,
                                         TRUE, NULL, &error));
  g_assert_nonnull (error);
  g_clear_error (&error);
  g_assert_true (g_file_test (required, G_FILE_TEST_IS_REGULAR));
  g_assert_true (g_file_get_contents (required, &text, NULL, NULL));
  g_assert_cmpstr (text, ==, "required");
  g_free (text);

  /* Unsafe folder names never escape or stay hidden. */
  CnArchiveIdentity dot_identity = identity;
  dot_identity.name = "..";
  error = NULL;
  gchar *dot_installed = NULL;
  g_assert_true (cn_archive_install (zip, mods_root, &dot_identity,
                                     &dot_installed, &error));
  g_assert_no_error (error);
  gchar *fallback = g_build_filename (mods_root, "Nexus Mod", NULL);
  g_assert_cmpstr (dot_installed, ==, fallback);
  g_assert_true (g_file_test (fallback, G_FILE_TEST_IS_DIR));

  g_free (fallback);
  g_free (dot_installed);
  g_free (fail_zip);
  g_free (extract_dir);
  g_free (bad_zip);
  g_free (zip);
  g_free (meta);
  g_free (choice_b);
  g_free (choice_a);
  g_free (required);
  g_free (installed);
  g_free (mods_root);
  cn_remove_tree (root);
  g_free (root);
#endif
}

#ifdef HAVE_LIBARCHIVE
static void
test_wizard_installers (void)
{
  gchar *root = g_dir_make_tmp ("cn-test-wizard-XXXXXX", NULL);
  gchar *mods_root = g_build_filename (root, "mods", NULL);
  GError *error = NULL;
  const CnArchiveIdentity identity = {
    .mod_id = 101,
    .file_id = 202,
    .name = "Wizard Mod",
    .nexus_name = "Wizard Nexus",
    .version = "1.0",
    .author = "Tester",
  };

  /* FOMOD with a wrapper folder and explicit option selection. */
  const gchar *fomod_xml =
    "<config><requiredInstallFiles>"
    "<file source=\"Data/req.txt\" destination=\"r6/tweaks/req.yaml\"/>"
    "</requiredInstallFiles><installSteps><installStep name=\"Pick\">"
    "<optionalFileGroups><group name=\"Choice\" type=\"SelectExactlyOne\">"
    "<plugins>"
    "<plugin name=\"One\"><description>First</description>"
    "<typeDescriptor><type name=\"Recommended\"/></typeDescriptor>"
    "<files><file source=\"Data/one.txt\" destination=\"r6/tweaks/one.yaml\"/>"
    "</files></plugin>"
    "<plugin name=\"Two\"><description>Second</description>"
    "<typeDescriptor><type name=\"Optional\"/></typeDescriptor>"
    "<files><file source=\"Data/two.txt\" destination=\"r6/tweaks/two.yaml\"/>"
    "</files></plugin>"
    "</plugins></group></optionalFileGroups></installStep></installSteps>"
    "</config>";
  gchar *fomod_zip = g_build_filename (root, "fomod.zip", NULL);
  const gchar *fomod_names[] = {
    "Wrapper/fomod/ModuleConfig.xml", "Wrapper/Data/req.txt",
    "Wrapper/Data/one.txt", "Wrapper/Data/two.txt",
  };
  const gchar *fomod_contents[] = { fomod_xml, "required", "one", "two" };
  g_assert_true (write_test_zip (fomod_zip, fomod_names, fomod_contents,
                                 G_N_ELEMENTS (fomod_names)));

  CnWizard *fomod = cn_wizard_new (fomod_zip, &error);
  g_assert_no_error (error);
  g_assert_nonnull (fomod);
  g_assert_cmpint (fomod->kind, ==, CN_WIZARD_FOMOD);
  g_assert_cmpuint (fomod->groups->len, ==, 1);
  CnWizardGroup *choice = g_ptr_array_index (fomod->groups, 0);
  g_assert_false (choice->multi);
  g_assert_cmpuint (choice->options->len, ==, 2);
  g_assert_true (((CnWizardOption *) g_ptr_array_index (choice->options, 0))
                   ->selected);
  g_assert_false (((CnWizardOption *) g_ptr_array_index (choice->options, 1))
                    ->selected);
  g_assert_true (cn_wizard_set_option (fomod, 0, "g0:p1", TRUE));
  g_assert_false (((CnWizardOption *) g_ptr_array_index (choice->options, 0))
                    ->selected);
  g_assert_true (((CnWizardOption *) g_ptr_array_index (choice->options, 1))
                   ->selected);
  g_assert_false (cn_wizard_set_option (fomod, 0, "missing", TRUE));

  GPtrArray *paths = NULL;
  g_assert_true (cn_wizard_install (fomod, mods_root, &identity, FALSE,
                                    &paths, &error));
  g_assert_no_error (error);
  g_assert_cmpuint (paths->len, ==, 1);
  const gchar *installed = g_ptr_array_index (paths, 0);
  gchar *req = g_build_filename (installed, "r6", "tweaks", "req.yaml", NULL);
  gchar *one = g_build_filename (installed, "r6", "tweaks", "one.yaml", NULL);
  gchar *two = g_build_filename (installed, "r6", "tweaks", "two.yaml", NULL);
  gchar *meta = g_build_filename (installed, "meta.ini", NULL);
  g_assert_true (g_file_test (req, G_FILE_TEST_IS_REGULAR));
  g_assert_false (g_file_test (one, G_FILE_TEST_EXISTS));
  g_assert_true (g_file_test (two, G_FILE_TEST_IS_REGULAR));
  g_assert_true (g_file_test (meta, G_FILE_TEST_IS_REGULAR));
  g_ptr_array_unref (paths);
  cn_wizard_free (fomod);

  /* BAIN expandable package: only the selected sub-package is installed. */
  gchar *bain_zip = g_build_filename (root, "bain.zip", NULL);
  const gchar *bain_names[] = {
    "Pack/00 Core/archive/pc/mod/core.archive",
    "Pack/00 Core/r6/tweaks/core.yaml",
    "Pack/01 Optional/r6/tweaks/optional.yaml",
    "Pack/readme.txt",
  };
  const gchar *bain_contents[] = {
    "core-archive", "core-yaml", "optional-yaml", "readme",
  };
  g_assert_true (write_test_zip (bain_zip, bain_names, bain_contents,
                                 G_N_ELEMENTS (bain_names)));
  CnWizard *bain = cn_wizard_new (bain_zip, &error);
  g_assert_no_error (error);
  g_assert_nonnull (bain);
  g_assert_cmpint (bain->kind, ==, CN_WIZARD_BAIN);
  g_assert_cmpuint (bain->groups->len, ==, 1);
  CnWizardGroup *bain_group = g_ptr_array_index (bain->groups, 0);
  g_assert_cmpuint (bain_group->options->len, ==, 2);
  const gchar *core_id = ((CnWizardOption *) g_ptr_array_index (
                            bain_group->options, 0))->id;
  g_assert_cmpstr (core_id, ==, "00 Core");
  g_assert_true (cn_wizard_set_option (bain, 0, "01 Optional", TRUE));
  paths = NULL;
  g_assert_true (cn_wizard_install (bain, mods_root, &identity, TRUE, &paths,
                                    &error));
  g_assert_no_error (error);
  g_assert_cmpuint (paths->len, ==, 1);
  installed = g_ptr_array_index (paths, 0);
  gchar *core_arch = g_build_filename (installed, "archive", "pc", "mod",
                                       "core.archive", NULL);
  gchar *core_yaml = g_build_filename (installed, "r6", "tweaks", "core.yaml",
                                       NULL);
  gchar *opt_yaml = g_build_filename (installed, "r6", "tweaks",
                                      "optional.yaml", NULL);
  g_assert_true (g_file_test (core_arch, G_FILE_TEST_IS_REGULAR));
  g_assert_true (g_file_test (core_yaml, G_FILE_TEST_IS_REGULAR));
  g_assert_true (g_file_test (opt_yaml, G_FILE_TEST_IS_REGULAR));
  g_ptr_array_unref (paths);
  cn_wizard_free (bain);

  /* Bundle: independent mod roots become separate mod folders. */
  gchar *bundle_zip = g_build_filename (root, "bundle.zip", NULL);
  const gchar *bundle_names[] = {
    "Bundle/Alpha/archive/pc/mod/alpha.archive",
    "Bundle/Beta/r6/tweaks/beta.yaml",
  };
  const gchar *bundle_contents[] = { "alpha", "beta" };
  g_assert_true (write_test_zip (bundle_zip, bundle_names, bundle_contents,
                                 G_N_ELEMENTS (bundle_names)));
  CnWizard *bundle = cn_wizard_new (bundle_zip, &error);
  g_assert_no_error (error);
  g_assert_nonnull (bundle);
  g_assert_cmpint (bundle->kind, ==, CN_WIZARD_BUNDLE);
  g_assert_cmpuint (bundle->groups->len, ==, 1);
  CnWizardGroup *bundle_group = g_ptr_array_index (bundle->groups, 0);
  g_assert_cmpuint (bundle_group->options->len, ==, 2);
  g_assert_cmpstr (((CnWizardOption *) g_ptr_array_index (
                      bundle_group->options, 0))->id, ==, "Alpha");
  g_assert_cmpstr (((CnWizardOption *) g_ptr_array_index (
                      bundle_group->options, 1))->id, ==, "Beta");
  g_assert_true (cn_wizard_set_option (bundle, 0, "Beta", FALSE));
  paths = NULL;
  g_assert_true (cn_wizard_install (bundle, mods_root, &identity, FALSE,
                                    &paths, &error));
  g_assert_no_error (error);
  g_assert_cmpuint (paths->len, ==, 1);
  g_assert_nonnull (strstr (g_ptr_array_index (paths, 0), "Wizard Mod - Alpha"));
  gchar *alpha_archive = g_build_filename (g_ptr_array_index (paths, 0),
                                           "archive", "pc", "mod",
                                           "alpha.archive", NULL);
  g_assert_true (g_file_test (alpha_archive, G_FILE_TEST_IS_REGULAR));
  gchar *beta_root = g_build_filename (mods_root, "Wizard Mod - Beta", NULL);
  g_assert_false (g_file_test (beta_root, G_FILE_TEST_EXISTS));
  g_ptr_array_unref (paths);
  cn_wizard_free (bundle);

  g_free (beta_root);
  g_free (alpha_archive);
  g_free (bundle_zip);
  g_free (opt_yaml);
  g_free (core_yaml);
  g_free (core_arch);
  g_free (bain_zip);
  g_free (meta);
  g_free (two);
  g_free (one);
  g_free (req);
  g_free (fomod_zip);
  cn_remove_tree (root);
  g_free (mods_root);
  g_free (root);
}
#endif

static void
test_update_safe_asset_names (void)
{
  g_assert_true (cn_updates_safe_asset_name ("ncpd_0.2.0_amd64.deb"));
  g_assert_true (cn_updates_safe_asset_name ("ncpd-0.2.0-linux-x86_64.tar.gz"));
  g_assert_false (cn_updates_safe_asset_name (NULL));
  g_assert_false (cn_updates_safe_asset_name (""));
  g_assert_false (cn_updates_safe_asset_name ("../evil.deb"));
  g_assert_false (cn_updates_safe_asset_name ("dir/file.deb"));
  g_assert_false (cn_updates_safe_asset_name ("dir\\file.deb"));
  g_assert_false (cn_updates_safe_asset_name ("/tmp/file.deb"));
  g_assert_false (cn_updates_safe_asset_name ("."));
  g_assert_false (cn_updates_safe_asset_name (".."));
  g_assert_false (cn_updates_safe_asset_name (".hidden"));
}

static gboolean
arr_contains (GPtrArray *array, const gchar *value)
{
  for (guint i = 0; array != NULL && i < array->len; i++)
    {
      if (g_strcmp0 (g_ptr_array_index (array, i), value) == 0)
        return TRUE;
    }

  return FALSE;
}

static void
test_profiles (void)
{
  g_assert_true (cn_profile_valid_id ("my-profile_1"));
  g_assert_false (cn_profile_valid_id (""));
  g_assert_false (cn_profile_valid_id ("-bad"));
  g_assert_false (cn_profile_valid_id ("has space"));
  g_assert_false (cn_profile_valid_id ("../escape"));

  gchar *slug = cn_profile_slugify ("My Cool Mods!");
  g_assert_cmpstr (slug, ==, "my-cool-mods");
  g_free (slug);

  gchar *root = g_dir_make_tmp ("cn-test-profiles-XXXXXX", NULL);
  gchar *path = g_build_filename (root, "profiles.json", NULL);
  GError *error = NULL;

  CnProfiles *db = cn_profiles_load (path, &error);
  g_assert_no_error (error);
  g_assert_nonnull (db);
  g_assert_cmpuint (db->profiles->len, ==, 0);
  cn_profiles_free (db);

  /* Legacy v1 selection documents migrate into one profile. */
  gchar *legacy = g_build_filename (root, "selection.json", NULL);
  g_assert_true (write_text (
    legacy,
    "{\"schema_version\":1,\"playstyle\":\"enhanced\","
    "\"groups\":[\"appearance\"],\"enabled_mods\":[\"some-mod\"],"
    "\"disabled_mods\":[],\"load_order\":[\"some-mod\"]}"));

  db = cn_profiles_load (legacy, &error);
  g_assert_no_error (error);
  g_assert_cmpuint (db->profiles->len, ==, 1);
  CnProfile *legacy_profile = cn_profiles_active (db);
  g_assert_nonnull (legacy_profile);
  g_assert_cmpstr (legacy_profile->playstyle_id, ==, "enhanced");
  g_assert_false (legacy_profile->built_in);
  g_assert_true (arr_contains (legacy_profile->groups, "appearance"));
  cn_profiles_free (db);

  gchar *pack_path = test_pack_path ();
  CnPack *pack = cn_pack_load_file (pack_path, NULL);
  g_assert_nonnull (pack);

  db = cn_profiles_load (path, &error);
  guint created = cn_profiles_ensure_playstyles (db, pack);
  g_assert_cmpuint (created, ==, pack->playstyles->len);
  g_assert_cmpuint (cn_profiles_ensure_playstyles (db, pack), ==, 0);

  CnSelection *selection = cn_selection_for_playstyle (pack, "enhanced");
  cn_selection_set_mod (selection, "virtual-atelier", FALSE);
  CnProfile *custom = cn_profile_from_selection ("mine", "Mine", selection);
  cn_profiles_upsert (db, custom);
  cn_profile_free (custom);
  g_assert_true (cn_profiles_set_active (db, "mine"));
  g_assert_false (cn_profiles_set_active (db, "missing"));

  CnProfile *builtin = cn_profiles_find (db, "playstyle-enhanced");
  g_assert_nonnull (builtin);
  g_assert_false (cn_profiles_remove (db, builtin->id));

  g_assert_true (cn_profiles_save (db, path, &error));
  g_assert_no_error (error);
  cn_profiles_free (db);

  db = cn_profiles_load (path, &error);
  g_assert_no_error (error);
  CnProfile *active = cn_profiles_active (db);
  g_assert_nonnull (active);
  g_assert_cmpstr (active->id, ==, "mine");

  CnSelection *roundtrip = cn_profile_to_selection (active);
  g_assert_true (cn_selection_has_disabled_mod (roundtrip, "virtual-atelier"));
  cn_selection_free (roundtrip);

  g_assert_true (cn_profiles_remove (db, "mine"));
  g_assert_nonnull (cn_profiles_active (db));
  g_assert_cmpstr (cn_profiles_active (db)->id, !=, "mine");

  cn_profiles_free (db);
  cn_selection_free (selection);
  cn_pack_free (pack);
  g_free (pack_path);
  cn_remove_tree (root);
  g_free (legacy);
  g_free (path);
  g_free (root);
}

static void
test_backup_and_vanilla (void)
{
  gchar *root = g_dir_make_tmp ("cn-test-backup-XXXXXX", NULL);
  gchar *data_dir = g_build_filename (root, "data", NULL);
  gchar *old_data = g_strdup (g_getenv ("NCPD_DATA_DIR"));
  g_setenv ("NCPD_DATA_DIR", data_dir, TRUE);

  gchar *game = g_build_filename (root, "game", NULL);
  gchar *source1 = g_build_filename (root, "source1", NULL);
  gchar *source2 = g_build_filename (root, "source2", NULL);
  g_assert_cmpint (g_mkdir_with_parents (game, 0755), ==, 0);
  g_assert_true (write_text (g_build_filename (source1, "r6", "tweaks",
                                               "one.yaml", NULL),
                             "one-v1"));
  g_assert_true (write_text (g_build_filename (source2, "r6", "tweaks",
                                               "two.yaml", NULL),
                             "two-v2"));

  GError *error = NULL;
  CnDeployment *plan1 = cn_deployment_new ();
  cn_deployment_set_mode (plan1, CN_DEPLOY_HARDLINK);
  g_assert_true (cn_deployment_add_tree_owned (plan1, source1, "mod-one",
                                               &error));
  g_assert_true (cn_deployment_apply_replace (plan1, game, TRUE, &error));
  cn_deployment_free (plan1);

  CnBackup *backup = NULL;
  g_assert_true (cn_backup_create (game, "Snapshot One", &backup, &error));
  g_assert_no_error (error);
  g_assert_nonnull (backup);
  g_assert_true (backup->has_journal);
  g_assert_cmpuint (backup->file_count, ==, 1);

  GPtrArray *list = cn_backup_list ();
  g_assert_cmpuint (list->len, ==, 1);
  cn_backups_free (list);

  /* Deploy something else, then restore the snapshot over it. */
  CnDeployment *plan2 = cn_deployment_new ();
  cn_deployment_set_mode (plan2, CN_DEPLOY_HARDLINK);
  g_assert_true (cn_deployment_add_tree_owned (plan2, source2, "mod-two",
                                               &error));
  g_assert_true (cn_deployment_apply_replace (plan2, game, TRUE, &error));
  cn_deployment_free (plan2);

  gchar *one = g_build_filename (game, "r6", "tweaks", "one.yaml", NULL);
  gchar *two = g_build_filename (game, "r6", "tweaks", "two.yaml", NULL);
  g_assert_false (g_file_test (one, G_FILE_TEST_EXISTS));

  g_assert_true (cn_backup_restore (backup->id, game, TRUE, TRUE, &error));
  g_assert_no_error (error);
  g_assert_true (g_file_test (one, G_FILE_TEST_IS_REGULAR));
  g_assert_false (g_file_test (two, G_FILE_TEST_EXISTS));

  GPtrArray *failures = NULL;
  g_assert_true (cn_deployment_verify (game, &failures, &error));
  if (failures != NULL)
    g_ptr_array_unref (failures);

  /* Vanilla restore removes only journalled files. */
  gchar *keep = g_build_filename (game, "keep-me.txt", NULL);
  g_assert_true (write_text (keep, "unmanaged"));
  g_assert_true (cn_vanilla_restore (game, &error));
  g_assert_no_error (error);
  g_assert_false (g_file_test (one, G_FILE_TEST_EXISTS));
  g_assert_true (g_file_test (keep, G_FILE_TEST_IS_REGULAR));
  g_assert_true (cn_vanilla_restore (game, &error));

  g_assert_true (cn_backup_delete (backup->id, &error));
  g_assert_cmpuint (cn_backup_list ()->len, ==, 0);

  cn_backup_free (backup);
  if (old_data != NULL)
    g_setenv ("NCPD_DATA_DIR", old_data, TRUE);
  else
    g_unsetenv ("NCPD_DATA_DIR");

  g_free (old_data);
  g_free (keep);
  g_free (one);
  g_free (two);
  g_free (source1);
  g_free (source2);
  g_free (game);
  g_free (data_dir);
  cn_remove_tree (root);
  g_free (root);
}

static const gchar *packops_old_json =
  "{\"schema_version\":1,\"pack_version\":\"1.0.0\",\"min_app_version\":\"0.1.0\","
  "\"game\":{\"steam_app_id\":1091500,\"nexus_domain\":\"cyberpunk2077\","
  "\"nexus_game_id\":3333,\"tested_builds\":[]},"
  "\"groups\":[{\"id\":\"core\",\"name\":\"Core\",\"optional\":false},"
  "{\"id\":\"appearance\",\"name\":\"Appearance\",\"optional\":true}],"
  "\"mods\":["
  "{\"key\":\"core-a\",\"name\":\"Core A\",\"nexus_mod_id\":100,\"file_id\":10,"
  "\"version\":\"1.0\",\"role\":\"core\",\"default_enabled\":true,\"group\":\"core\"},"
  "{\"key\":\"mod-b\",\"name\":\"Mod B\",\"nexus_mod_id\":200,\"file_id\":20,"
  "\"version\":\"1.0\",\"role\":\"default\",\"default_enabled\":true,"
  "\"group\":\"appearance\"},"
  "{\"key\":\"mod-c\",\"name\":\"Mod C\",\"nexus_mod_id\":300,\"file_id\":30,"
  "\"version\":\"1.0\",\"role\":\"default\",\"default_enabled\":true,"
  "\"group\":\"appearance\"}],"
  "\"playstyles\":[{\"id\":\"enhanced\",\"name\":\"Enhanced\","
  "\"enabled_groups\":[\"core\"],\"enabled_mods\":[]}]}";

static const gchar *packops_new_json =
  "{\"schema_version\":1,\"pack_version\":\"2.0.0\",\"min_app_version\":\"0.1.0\","
  "\"game\":{\"steam_app_id\":1091500,\"nexus_domain\":\"cyberpunk2077\","
  "\"nexus_game_id\":3333,\"tested_builds\":[]},"
  "\"groups\":[{\"id\":\"core\",\"name\":\"Core\",\"optional\":false},"
  "{\"id\":\"appearance\",\"name\":\"Appearance\",\"optional\":true}],"
  "\"mods\":["
  "{\"key\":\"core-a\",\"name\":\"Core A\",\"nexus_mod_id\":100,\"file_id\":10,"
  "\"version\":\"1.0\",\"role\":\"core\",\"default_enabled\":true,\"group\":\"core\"},"
  "{\"key\":\"mod-b\",\"name\":\"Mod B\",\"nexus_mod_id\":200,\"file_id\":21,"
  "\"version\":\"2.0\",\"role\":\"default\",\"default_enabled\":true,"
  "\"group\":\"appearance\"},"
  "{\"key\":\"mod-d\",\"name\":\"Mod D\",\"nexus_mod_id\":400,\"file_id\":40,"
  "\"version\":\"1.0\",\"role\":\"default\",\"default_enabled\":true,"
  "\"group\":\"appearance\"}],"
  "\"playstyles\":[{\"id\":\"enhanced\",\"name\":\"Enhanced\","
  "\"enabled_groups\":[\"core\"],\"enabled_mods\":[]}]}";

static void
test_packops (void)
{
  GError *error = NULL;
  CnPack *old_pack = cn_pack_load_data (packops_old_json,
                                        (gsize) -1, &error);
  g_assert_no_error (error);
  g_assert_nonnull (old_pack);
  CnPack *new_pack = cn_pack_load_data (packops_new_json, (gsize) -1, &error);
  g_assert_no_error (error);
  g_assert_nonnull (new_pack);

  CnPackUpdatePlan *plan = cn_packops_plan (old_pack, new_pack);
  g_assert_cmpstr (plan->from_version, ==, "1.0.0");
  g_assert_cmpstr (plan->to_version, ==, "2.0.0");
  g_assert_true (arr_contains (plan->added_keys, "mod-d"));
  g_assert_true (arr_contains (plan->removed_keys, "mod-c"));
  g_assert_true (arr_contains (plan->changed_keys, "mod-b"));
  g_assert_true (arr_contains (plan->unchanged_keys, "core-a"));
  g_assert_true (arr_contains (plan->new_required_keys, "mod-d"));

  gchar *root = g_dir_make_tmp ("cn-test-packops-XXXXXX", NULL);
  gchar *manifest_dest = g_build_filename (root, "pack.json", NULL);
  gchar *selection_dest = g_build_filename (root, "selection.json", NULL);
  g_assert_true (write_text (manifest_dest, packops_old_json));

  CnSelection *old_selection = cn_selection_new ();
  g_free (old_selection->playstyle_id);
  old_selection->playstyle_id = g_strdup ("enhanced");
  cn_selection_set_group (old_selection, "appearance", TRUE);
  cn_selection_set_mod (old_selection, "mod-b", TRUE);
  cn_selection_set_mod (old_selection, "mod-c", TRUE);
  cn_selection_set_mod (old_selection, "core-a", TRUE);
  cn_selection_set_mod (old_selection, "custom:NCPD:Manual", TRUE);
  cn_selection_set_mod (old_selection, "custom:NCPD:Off", FALSE);
  g_ptr_array_add (old_selection->load_order, g_strdup ("custom:NCPD:Manual"));
  g_ptr_array_add (old_selection->load_order, g_strdup ("mod-b"));
  g_ptr_array_add (old_selection->load_order, g_strdup ("core-a"));
  g_ptr_array_add (old_selection->load_order, g_strdup ("mod-c"));

  CnPackUpdatePlan *applied_plan = NULL;
  CnSelection *migrated = NULL;
  g_assert_true (cn_packops_apply_manifest_update (
    old_pack, new_pack, packops_new_json, old_selection, manifest_dest,
    selection_dest, &applied_plan, &migrated, &error));
  g_assert_no_error (error);
  cn_pack_update_plan_free (applied_plan);
  g_assert_true (cn_selection_has_group (migrated, "appearance"));
  g_assert_true (cn_selection_has_enabled_mod (migrated, "mod-b"));
  g_assert_false (cn_selection_has_enabled_mod (migrated, "mod-c"));
  g_assert_false (cn_selection_has_enabled_mod (migrated, "core-a"));
  g_assert_true (cn_selection_has_enabled_mod (migrated, "custom:NCPD:Manual"));
  g_assert_true (cn_selection_has_disabled_mod (migrated, "custom:NCPD:Off"));
  g_assert_cmpstr (g_ptr_array_index (migrated->load_order, 0), ==,
                   "custom:NCPD:Manual");
  g_assert_true (arr_contains (migrated->load_order, "mod-b"));
  g_assert_true (arr_contains (migrated->load_order, "mod-d"));
  g_assert_false (arr_contains (migrated->load_order, "mod-c"));

  gchar *manifest_now = NULL;
  g_assert_true (g_file_get_contents (manifest_dest, &manifest_now, NULL,
                                      NULL));
  g_assert_nonnull (strstr (manifest_now, "\"2.0.0\""));
  g_free (manifest_now);

  /* Staged folder transaction: a bad Nexus id must fail before any swap. */
  gchar *mods_dir = g_build_filename (root, "mods", NULL);
  gchar *modb_dir = g_build_filename (mods_dir, "ModB", NULL);
  gchar *modc_dir = g_build_filename (mods_dir, "ModC", NULL);
  g_assert_true (write_text (g_build_filename (modb_dir, "meta.ini", NULL),
                             "modid=200\nfileid=20\nnexusname=Mod B\n"));
  g_assert_true (write_text (g_build_filename (modb_dir, "r6", "tweaks",
                                               "b.yaml", NULL),
                             "old-b"));
  g_assert_true (write_text (g_build_filename (modc_dir, "meta.ini", NULL),
                             "modid=300\nfileid=30\nnexusname=Mod C\n"));
  g_assert_true (write_text (g_build_filename (modc_dir, "r6", "tweaks",
                                               "c.yaml", NULL),
                             "old-c"));

  gchar *stage_b = g_build_filename (root, "stage-b", NULL);
  gchar *stage_d = g_build_filename (root, "stage-d", NULL);
  g_assert_true (write_text (g_build_filename (stage_b, "meta.ini", NULL),
                             "modid=999\nfileid=21\nnexusname=Mod B\n"));
  g_assert_true (write_text (g_build_filename (stage_b, "r6", "tweaks",
                                               "b.yaml", NULL),
                             "new-b"));
  g_assert_true (write_text (g_build_filename (stage_d, "archive", "pc",
                                               "mod", "d.archive", NULL),
                             "new-d"));

  GHashTable *staged = g_hash_table_new_full (g_str_hash, g_str_equal, g_free,
                                              g_free);
  g_hash_table_insert (staged, g_strdup ("mod-b"), g_strdup (stage_b));
  g_hash_table_insert (staged, g_strdup ("mod-d"), g_strdup (stage_d));

  g_assert_false (cn_packops_apply_staged_mods (old_pack, new_pack, plan,
                                                staged, mods_dir, NULL,
                                                &error));
  g_assert_nonnull (error);
  g_clear_error (&error);

  gchar *b_yaml = g_build_filename (modb_dir, "r6", "tweaks", "b.yaml", NULL);
  gchar *b_contents = NULL;
  g_assert_true (g_file_get_contents (b_yaml, &b_contents, NULL, NULL));
  g_assert_cmpstr (b_contents, ==, "old-b");
  g_free (b_contents);

  /* Fix the staged metadata; the transaction now succeeds and removes the
   * deleted mod's folder. */
  g_assert_true (write_text (g_build_filename (stage_b, "meta.ini", NULL),
                             "modid=200\nfileid=21\nnexusname=Mod B\n"));
  GPtrArray *changed = NULL;
  g_assert_true (cn_packops_apply_staged_mods (old_pack, new_pack, plan,
                                               staged, mods_dir, &changed,
                                               &error));
  g_assert_no_error (error);
  g_assert_cmpuint (changed->len, ==, 3);
  g_ptr_array_unref (changed);

  g_assert_true (g_file_get_contents (b_yaml, &b_contents, NULL, NULL));
  g_assert_cmpstr (b_contents, ==, "new-b");
  g_free (b_contents);
  g_assert_false (g_file_test (modc_dir, G_FILE_TEST_EXISTS));
  gchar *modb_meta = g_build_filename (modb_dir, "meta.ini", NULL);
  gchar *meta_contents = NULL;
  g_assert_true (g_file_get_contents (modb_meta, &meta_contents, NULL, NULL));
  g_assert_nonnull (strstr (meta_contents, "fileid=21"));
  g_free (meta_contents);
  gchar *modd_archive = g_build_filename (mods_dir, "mod-d", "archive", "pc",
                                          "mod", "d.archive", NULL);
  g_assert_true (g_file_test (modd_archive, G_FILE_TEST_IS_REGULAR));

  g_hash_table_destroy (staged);
  g_free (modd_archive);
  g_free (modb_meta);
  g_free (b_yaml);
  g_free (stage_b);
  g_free (stage_d);
  g_free (modb_dir);
  g_free (modc_dir);
  g_free (mods_dir);
  cn_selection_free (migrated);
  cn_selection_free (old_selection);
  cn_pack_update_plan_free (plan);
  cn_pack_free (old_pack);
  cn_pack_free (new_pack);
  cn_remove_tree (root);
  g_free (manifest_dest);
  g_free (selection_dest);
  g_free (root);
}

static void
test_saves (void)
{
  gchar *root = g_dir_make_tmp ("cn-test-saves-XXXXXX", NULL);
  gchar *library = g_build_filename (root, "SteamLibrary", NULL);
  gchar *game = g_build_filename (library, "steamapps", "common",
                                  "Cyberpunk 2077", NULL);
  gchar *saves = g_build_filename (
    library, "steamapps", "compatdata", "1091500", "pfx", "drive_c", "users",
    "steamuser", "Saved Games", "CD Projekt Red", "Cyberpunk 2077", NULL);
  g_assert_cmpint (g_mkdir_with_parents (game, 0755), ==, 0);
  g_assert_true (write_text (g_build_filename (saves, "Profile1", "save.dat",
                                               NULL),
                             "save-v1"));
  g_assert_true (write_text (g_build_filename (saves, "Profile1",
                                               "metadata.1", NULL),
                             "meta"));

  gchar *resolved = cn_saves_dir (game);
  g_assert_cmpstr (resolved, ==, saves);
  g_free (resolved);

  gchar *backup_root = g_build_filename (root, "save-backups", NULL);
  gchar *old_env = g_strdup (g_getenv ("NCPD_SAVE_BACKUPS_DIR"));
  g_setenv ("NCPD_SAVE_BACKUPS_DIR", backup_root, TRUE);

  GPtrArray *list = cn_save_list (game);
  g_assert_cmpuint (list->len, ==, 1);
  g_assert_cmpstr (((CnSave *) g_ptr_array_index (list, 0))->id, ==,
                   "Profile1");
  cn_saves_free (list);

  GError *error = NULL;
  gchar *backup_path = NULL;
  g_assert_true (cn_save_backup (game, "Profile1", &backup_path, &error));
  g_assert_no_error (error);
  g_assert_nonnull (backup_path);

  gchar *save_dat = g_build_filename (saves, "Profile1", "save.dat", NULL);
  g_assert_true (write_text (save_dat, "save-v2-corrupted"));

  g_assert_true (cn_save_restore (game, backup_path, &error));
  g_assert_no_error (error);
  gchar *contents = NULL;
  g_assert_true (g_file_get_contents (save_dat, &contents, NULL, NULL));
  g_assert_cmpstr (contents, ==, "save-v1");
  g_free (contents);

  /* Two more backups, then prune down to the newest one. */
  gchar *second = NULL;
  gchar *third = NULL;
  g_assert_true (cn_save_backup (game, "Profile1", &second, &error));
  g_assert_true (cn_save_backup (game, "Profile1", &third, &error));
  g_assert_cmpuint (cn_save_backup_list ()->len, ==, 3);

  guint removed = 0;
  g_assert_true (cn_save_prune_backups (1, 0, &removed, &error));
  g_assert_no_error (error);
  g_assert_cmpuint (removed, ==, 2);
  g_assert_cmpuint (cn_save_backup_list ()->len, ==, 1);

  g_free (second);
  g_free (third);
  g_free (backup_path);

  if (old_env != NULL)
    g_setenv ("NCPD_SAVE_BACKUPS_DIR", old_env, TRUE);
  else
    g_unsetenv ("NCPD_SAVE_BACKUPS_DIR");

  g_free (old_env);
  g_free (save_dat);
  g_free (backup_root);
  g_free (saves);
  g_free (game);
  g_free (library);
  cn_remove_tree (root);
  g_free (root);
}

static void
test_launch_and_settings (void)
{
  GError *error = NULL;
  GPtrArray *env = NULL;
  g_assert_true (cn_launch_parse_env (
    "DXVK_HUD=0; PROTON_ENABLE_NVAPI=1; DXVK_HUD=1", &env, &error));
  g_assert_no_error (error);
  g_assert_cmpuint (env->len, ==, 2);
  g_assert_true (arr_contains (env, "DXVK_HUD=1"));
  g_ptr_array_unref (env);

  g_assert_false (cn_launch_parse_env ("1BAD=x", &env, &error));
  g_assert_nonnull (error);
  g_clear_error (&error);
  g_assert_false (cn_launch_parse_env ("NOEQUALS", &env, &error));
  g_clear_error (&error);

  GPtrArray *args = NULL;
  g_assert_true (cn_launch_split_args (
    "--fullscreen --resolution 1920x1080 \"two words\" 'one arg' a\\ b",
    &args, &error));
  g_assert_no_error (error);
  g_assert_cmpuint (args->len, ==, 6);
  g_assert_cmpstr (g_ptr_array_index (args, 1), ==, "--resolution");
  g_assert_cmpstr (g_ptr_array_index (args, 2), ==, "1920x1080");
  g_assert_cmpstr (g_ptr_array_index (args, 3), ==, "two words");
  /* Quoted tokens follow the plain flags; find them by position. */
  g_assert_true (arr_contains (args, "two words"));
  g_assert_true (arr_contains (args, "one arg"));
  g_assert_true (arr_contains (args, "a b"));
  g_ptr_array_unref (args);

  g_assert_false (cn_launch_split_args ("\"unterminated", &args, &error));
  g_assert_nonnull (error);
  g_clear_error (&error);

  gchar *dll = cn_launch_validate_dll_overrides ("d3d11=n,b; xinput=n", &error);
  g_assert_no_error (error);
  g_assert_cmpstr (dll, ==, "d3d11=n,b;xinput=n");
  g_free (dll);
  g_assert_null (cn_launch_validate_dll_overrides ("../evil=n", &error));
  g_clear_error (&error);
  g_assert_null (cn_launch_validate_dll_overrides ("noequals", &error));
  g_clear_error (&error);

  /* Settings round-trip for the launch fields. */
  gchar *root = g_dir_make_tmp ("cn-test-launch-settings-XXXXXX", NULL);
  gchar *settings_path = g_build_filename (root, "settings.ini", NULL);
  gchar *old_env = g_strdup (g_getenv ("NCPD_SETTINGS_FILE"));
  g_setenv ("NCPD_SETTINGS_FILE", settings_path, TRUE);

  CnSettings *settings = cn_settings_load ();
  g_free (settings->launch_args);
  settings->launch_args = g_strdup ("--fullscreen");
  g_free (settings->proton_env);
  settings->proton_env = g_strdup ("DXVK_HUD=0");
  g_free (settings->dll_overrides);
  settings->dll_overrides = g_strdup ("d3d11=n,b");
  settings->launch_redmod = TRUE;
  g_assert_true (cn_settings_save (settings, &error));
  g_assert_no_error (error);
  cn_settings_free (settings);

  settings = cn_settings_load ();
  g_assert_cmpstr (settings->launch_args, ==, "--fullscreen");
  g_assert_cmpstr (settings->proton_env, ==, "DXVK_HUD=0");
  g_assert_cmpstr (settings->dll_overrides, ==, "d3d11=n,b");
  g_assert_true (settings->launch_redmod);

  gchar *game = g_build_filename (root, "game", NULL);
  g_assert_true (write_text (g_build_filename (game, "tools", "redmod", "bin",
                                               "redMod.exe", NULL),
                             "fake-redmod"));

  CnLaunchPlan *plan = cn_launch_plan_new (settings, game, &error);
  g_assert_no_error (error);
  g_assert_nonnull (plan);
  g_assert_cmpint (plan->mode, ==, CN_LAUNCH_REDMOD);
  g_assert_true (plan->redmod_available);
  g_assert_true (arr_contains (plan->game_args, "--fullscreen"));
  g_assert_true (arr_contains (plan->game_args, "--modded"));
  g_assert_true (arr_contains (plan->env, "DXVK_HUD=0"));
  g_assert_true (arr_contains (plan->env, "WINEDLLOVERRIDES=d3d11=n,b"));

  gchar *description = cn_launch_plan_describe (plan);
  g_assert_nonnull (strstr (description, "REDmod"));
  g_free (description);

  cn_launch_apply_env (plan);
  g_assert_cmpstr (g_getenv ("DXVK_HUD"), ==, "0");
  g_assert_cmpstr (g_getenv ("WINEDLLOVERRIDES"), ==, "d3d11=n,b");
  g_unsetenv ("DXVK_HUD");
  g_unsetenv ("WINEDLLOVERRIDES");

  cn_launch_plan_free (plan);
  cn_settings_free (settings);

  if (old_env != NULL)
    g_setenv ("NCPD_SETTINGS_FILE", old_env, TRUE);
  else
    g_unsetenv ("NCPD_SETTINGS_FILE");

  g_free (old_env);
  g_free (settings_path);
  g_free (game);
  cn_remove_tree (root);
  g_free (root);
}

static void
test_redmod (void)
{
  gchar *root = g_dir_make_tmp ("cn-test-redmod-XXXXXX", NULL);
  gchar *game = g_build_filename (root, "game", NULL);
  gchar *mods = g_build_filename (game, "mods", NULL);

  g_assert_true (write_text (g_build_filename (mods, "Alpha", "info.json",
                                               NULL),
                             "{\"name\":\"Alpha\",\"version\":\"1.0\","
                             "\"author\":\"Tester\",\"id\":\"alpha\"}"));
  g_assert_true (write_text (g_build_filename (mods, "Alpha", "x.reds",
                                               NULL),
                             "alpha-script"));
  g_assert_true (write_text (g_build_filename (mods, "020-Beta", "info.json",
                                               NULL),
                             "{\"name\":\"Beta\",\"version\":\"2.0\"}"));
  g_assert_true (write_text (g_build_filename (mods, "Gamma", "data.txt",
                                               NULL),
                             "gamma"));

  GPtrArray *scan = cn_redmod_scan (game);
  g_assert_cmpuint (scan->len, ==, 3);
  g_assert_cmpstr (((CnRedmodMod *) g_ptr_array_index (scan, 0))->folder_name,
                   ==, "020-Beta");
  g_assert_cmpstr (((CnRedmodMod *) g_ptr_array_index (scan, 1))->name, ==,
                   "Alpha");
  cn_redmod_mods_free (scan);

  GPtrArray *issues = cn_redmod_validate (game);
  g_assert_cmpuint (issues->len, ==, 1);
  g_assert_nonnull (strstr (g_ptr_array_index (issues, 0), "Gamma"));
  g_ptr_array_unref (issues);

  GError *error = NULL;
  GPtrArray *order = g_ptr_array_new_with_free_func (g_free);
  g_ptr_array_add (order, g_strdup ("Gamma"));
  g_ptr_array_add (order, g_strdup ("Alpha"));
  g_ptr_array_add (order, g_strdup ("missing-folder"));

  g_assert_false (cn_redmod_reorder (game, order, NULL, &error));
  g_assert_nonnull (error);
  g_clear_error (&error);
  g_assert_true (g_file_test (g_build_filename (mods, "Alpha", NULL),
                              G_FILE_TEST_IS_DIR));

  g_ptr_array_remove_index (order, order->len - 1);
  GPtrArray *new_names = NULL;
  g_assert_true (cn_redmod_reorder (game, order, &new_names, &error));
  g_assert_no_error (error);
  g_assert_cmpuint (new_names->len, ==, 3);
  g_assert_cmpstr (g_ptr_array_index (new_names, 0), ==, "010-Gamma");
  g_assert_cmpstr (g_ptr_array_index (new_names, 1), ==, "020-Alpha");
  g_assert_cmpstr (g_ptr_array_index (new_names, 2), ==, "030-Beta");
  g_ptr_array_unref (new_names);
  g_ptr_array_unref (order);

  gchar *moved = g_build_filename (mods, "020-Alpha", "x.reds", NULL);
  g_assert_true (g_file_test (moved, G_FILE_TEST_IS_REGULAR));
  g_free (moved);

  GPtrArray *order_now = cn_redmod_load_order (game);
  g_assert_cmpstr (g_ptr_array_index (order_now, 0), ==, "010-Gamma");
  g_ptr_array_unref (order_now);

  g_free (mods);
  g_free (game);
  cn_remove_tree (root);
  g_free (root);
}

static void
test_mod_notes (void)
{
  gchar *root = g_dir_make_tmp ("cn-test-notes-XXXXXX", NULL);
  gchar *data_dir = g_build_filename (root, "data", NULL);
  gchar *old_env = g_strdup (g_getenv ("NCPD_DATA_DIR"));
  g_setenv ("NCPD_DATA_DIR", data_dir, TRUE);

  GError *error = NULL;
  CnModNotes *notes = cn_mod_notes_load_default (&error);
  g_assert_no_error (error);
  g_assert_nonnull (notes);
  cn_mod_notes_set_note (notes, "noted-mod", "managed replacement inside");
  g_assert_true (cn_mod_notes_set_excluded (notes, "noted-mod",
                                            "r6/tweaks/drop.yaml", TRUE,
                                            &error));
  g_assert_no_error (error);
  g_assert_false (cn_mod_notes_set_excluded (notes, "noted-mod",
                                             "../escape.yaml", TRUE, &error));
  g_assert_nonnull (error);
  g_clear_error (&error);
  g_assert_true (cn_mod_notes_save_default (notes, &error));
  g_assert_no_error (error);

  CnModNotesEntry *entry = cn_mod_notes_find (notes, "noted-mod");
  g_assert_nonnull (entry);
  g_assert_cmpstr (entry->note, ==, "managed replacement inside");
  cn_mod_notes_free (notes);

  GPtrArray *excluded = cn_mod_notes_excluded_for_key ("noted-mod");
  g_assert_cmpuint (excluded->len, ==, 1);
  g_assert_cmpstr (g_ptr_array_index (excluded, 0), ==, "r6/tweaks/drop.yaml");
  g_ptr_array_unref (excluded);

  /* The exclusion_bites in a real install plan. */
  const gchar *pack_json =
    "{\"schema_version\":1,\"pack_version\":\"1.0.0\","
    "\"min_app_version\":\"0.1.0\","
    "\"game\":{\"steam_app_id\":1091500,\"nexus_domain\":\"cyberpunk2077\","
    "\"nexus_game_id\":3333,\"tested_builds\":[]},"
    "\"groups\":[{\"id\":\"appearance\",\"name\":\"Appearance\","
    "\"optional\":true}],"
    "\"mods\":[{\"key\":\"noted-mod\",\"name\":\"Noted Mod\","
    "\"nexus_mod_id\":555,\"file_id\":1,\"version\":\"1.0\","
    "\"role\":\"default\",\"default_enabled\":true,\"group\":\"appearance\"}],"
    "\"playstyles\":[{\"id\":\"enhanced\",\"name\":\"Enhanced\","
    "\"enabled_groups\":[\"core\"],\"enabled_mods\":[]}]}";
  CnPack *pack = cn_pack_load_data (pack_json, (gsize) -1, &error);
  g_assert_no_error (error);
  g_assert_nonnull (pack);

  gchar *mods_dir = g_build_filename (root, "mods", NULL);
  gchar *mod_dir = g_build_filename (mods_dir, "NotedMod", NULL);
  g_assert_true (write_text (g_build_filename (mod_dir, "meta.ini", NULL),
                             "modid=555\nfileid=1\nnexusname=Noted Mod\n"));
  g_assert_true (write_text (g_build_filename (mod_dir, "r6", "tweaks",
                                               "keep.yaml", NULL),
                             "keep"));
  g_assert_true (write_text (g_build_filename (mod_dir, "r6", "tweaks",
                                               "drop.yaml", NULL),
                             "drop"));

  GPtrArray *mods = cn_mods_scan (mods_dir, NULL);
  GPtrArray *enabled = g_ptr_array_new_with_free_func (g_free);
  g_ptr_array_add (enabled, g_strdup ("noted-mod"));
  GPtrArray *missing = NULL;
  GPtrArray *conflicts = NULL;
  CnDeployment *plan = cn_install_plan_ex (pack, enabled, mods, NULL,
                                           &missing, &conflicts, &error);
  g_assert_no_error (error);
  g_assert_nonnull (plan);
  g_assert_cmpuint (plan->files->len, ==, 1);
  g_assert_cmpstr (((CnDeployFile *) g_ptr_array_index (plan->files, 0))
                     ->relative,
                   ==, "r6/tweaks/keep.yaml");

  cn_deployment_free (plan);
  g_ptr_array_unref (enabled);
  g_ptr_array_unref (missing);
  g_ptr_array_unref (conflicts);
  cn_mods_free (mods);
  cn_pack_free (pack);

  if (old_env != NULL)
    g_setenv ("NCPD_DATA_DIR", old_env, TRUE);
  else
    g_unsetenv ("NCPD_DATA_DIR");

  g_free (old_env);
  g_free (mod_dir);
  g_free (mods_dir);
  g_free (data_dir);
  cn_remove_tree (root);
  g_free (root);
}

static void
test_vfs_overlay (void)
{
  gchar *reason = NULL;

  if (!cn_vfs_available (&reason))
    {
      g_test_message ("VFS unavailable: %s",
                      reason != NULL ? reason : "unknown");
      g_free (reason);
      return;
    }

  /* The VFS overlay tests need a working FUSE runtime; they are opt-in
   * (set CN_TEST_VFS=1) because the overlay daemon is still being
   * debugged. */
  const gchar *vfs_env = g_getenv ("CN_TEST_VFS");

  if (vfs_env == NULL || g_strcmp0 (vfs_env, "1") != 0)
    {
      g_test_message ("VFS tests disabled (set CN_TEST_VFS=1 to run)");
      return;
    }

  gchar *root = g_dir_make_tmp ("cn-test-vfs-XXXXXX", NULL);
  /* Use the real Steam layout so the upper layer (outside the game
   * directory) is not masked by the overlay mount. */
  gchar *game = g_build_filename (root, "steamapps", "common", "game", NULL);
  g_assert_cmpint (g_mkdir_with_parents (game, 0755), ==, 0);
  g_assert_true (write_text (g_build_filename (game, "bin", "game.txt", NULL),
                             "lower-content"));
  g_assert_true (write_text (g_build_filename (game, "doomed.txt", NULL),
                             "to-delete"));

  GError *error = NULL;
  CnVfsMount *mount = NULL;
  g_assert_true (cn_vfs_mount_if_needed (game, &mount, &error));
  g_assert_no_error (error);
  g_assert_nonnull (mount);
  g_assert_cmpint ((int) mount->pid, >, 0);
  cn_vfs_mount_free (mount);
  g_assert_true (cn_vfs_is_mounted (game));

  /* Wait for the daemon's FUSE session to be established: reading an
   * existing lower file only succeeds once the kernel has connected
   * to the overlay. */
  gchar *probe = g_build_filename (game, "bin", "game.txt", NULL);
  gchar *probe_contents = NULL;
  for (guint i = 0; i < 200 && probe_contents == NULL; i++)
    {
      if (g_file_get_contents (probe, &probe_contents, NULL, NULL))
        break;
      g_usleep (10000);
    }
  g_assert_nonnull (probe_contents);
  g_assert_cmpstr (probe_contents, ==, "lower-content");
  g_free (probe_contents);
  g_free (probe);

  /* Writes land in the upper layer, reads merge lower + upper. */
  gchar *added = g_build_filename (game, "added.txt", NULL);
  g_assert_true (write_text (added, "upper-content"));
  gchar *upper = cn_vfs_upper_dir (game);
  g_assert_nonnull (upper);
  gchar *upper_added = g_build_filename (upper, "added.txt", NULL);
  g_assert_true (g_file_test (upper_added, G_FILE_TEST_IS_REGULAR));

  gchar *merged_lower = g_build_filename (game, "bin", "game.txt", NULL);
  gchar *contents = NULL;
  g_assert_true (g_file_get_contents (merged_lower, &contents, NULL, NULL));
  g_assert_cmpstr (contents, ==, "lower-content");
  g_free (contents);

  /* Copy-up on write: modifying a lower file must not touch the lower. */
  g_assert_true (write_text (merged_lower, "modified-in-overlay"));
  gchar *upper_lower = g_build_filename (upper, "bin", "game.txt", NULL);
  g_assert_true (g_file_test (upper_lower, G_FILE_TEST_IS_REGULAR));

  /* Deleting a lower file whiteouts it from the merged view. */
  gchar *doomed = g_build_filename (game, "doomed.txt", NULL);
  g_assert_cmpint (g_remove (doomed), ==, 0);
  g_assert_false (g_file_test (doomed, G_FILE_TEST_EXISTS));

  /* Rename through the overlay. */
  gchar *renamed = g_build_filename (game, "renamed.txt", NULL);
  g_assert_cmpint (g_rename (added, renamed), ==, 0);
  g_assert_true (g_file_test (renamed, G_FILE_TEST_IS_REGULAR));

  g_assert_true (cn_vfs_unmount (game, &error));
  g_assert_no_error (error);
  g_assert_false (cn_vfs_is_mounted (game));

  /* The lower layer is untouched by everything above. */
  g_assert_true (g_file_get_contents (merged_lower, &contents, NULL, NULL));
  g_assert_cmpstr (contents, ==, "lower-content");
  g_free (contents);
  g_assert_true (g_file_get_contents (doomed, &contents, NULL, NULL));
  g_assert_cmpstr (contents, ==, "to-delete");
  g_free (contents);
  g_assert_false (g_file_test (added, G_FILE_TEST_EXISTS));

  cn_vfs_cleanup_upper (game);
  gchar *upper_doomed = g_build_filename (upper, ".wh.doomed.txt", NULL);
  g_assert_false (g_file_test (upper_doomed, G_FILE_TEST_EXISTS));

  g_free (upper_added);
  g_free (upper_lower);
  g_free (upper);
  g_free (renamed);
  g_free (doomed);
  g_free (added);
  g_free (merged_lower);
  g_free (game);
  cn_remove_tree (root);
  g_free (root);
}

static void
test_vfs_deploy (void)
{
  gchar *reason = NULL;

  if (!cn_vfs_available (&reason))
    {
      g_test_message ("VFS unavailable: %s",
                      reason != NULL ? reason : "unknown");
      g_free (reason);
      return;
    }

  const gchar *vfs_env = g_getenv ("CN_TEST_VFS");

  if (vfs_env == NULL || g_strcmp0 (vfs_env, "1") != 0)
    {
      g_test_message ("VFS tests disabled (set CN_TEST_VFS=1 to run)");
      return;
    }

  gchar *root = g_dir_make_tmp ("cn-test-vfs-deploy-XXXXXX", NULL);
  gchar *game = g_build_filename (root, "steamapps", "common", "game", NULL);
  gchar *source = g_build_filename (root, "source", NULL);
  g_assert_cmpint (g_mkdir_with_parents (game, 0755), ==, 0);
  g_assert_true (write_text (g_build_filename (game, "bin", "base.txt", NULL),
                             "vanilla"));
  g_assert_true (write_text (g_build_filename (source, "archive", "pc", "mod",
                                               "vfs.archive", NULL),
                             "vfs-archive"));
  g_assert_true (write_text (g_build_filename (source, "r6", "tweaks",
                                               "vfs.yaml", NULL),
                             "vfs-yaml"));

  GError *error = NULL;
  CnDeployment *deployment = cn_deployment_new ();
  cn_deployment_set_mode (deployment, CN_DEPLOY_VFS);
  g_assert_true (cn_deployment_add_tree_owned (deployment, source, "vfs-mod",
                                               &error));
  g_assert_true (cn_deployment_apply_replace (deployment, game, TRUE, &error));
  g_assert_no_error (error);
  cn_deployment_free (deployment);

  g_assert_true (cn_vfs_is_mounted (game));
  gchar *target = g_build_filename (game, "r6", "tweaks", "vfs.yaml", NULL);
  gchar *contents = NULL;
  g_assert_true (g_file_get_contents (target, &contents, NULL, NULL));
  g_assert_cmpstr (contents, ==, "vfs-yaml");
  g_free (contents);
  gchar *upper = cn_vfs_upper_dir (game);
  g_assert_nonnull (upper);
  gchar *upper_target = g_build_filename (upper, "r6", "tweaks", "vfs.yaml", NULL);
  g_assert_true (g_file_test (upper_target, G_FILE_TEST_IS_REGULAR));

  GPtrArray *failures = NULL;
  g_assert_true (cn_deployment_verify (game, &failures, &error));
  g_assert_no_error (error);
  if (failures != NULL)
    g_ptr_array_unref (failures);

  g_assert_true (cn_deployment_undeploy (game, &error));
  g_assert_no_error (error);
  g_assert_false (cn_vfs_is_mounted (game));
  g_assert_false (g_file_test (target, G_FILE_TEST_EXISTS));

  gchar *base = g_build_filename (game, "bin", "base.txt", NULL);
  g_assert_true (g_file_get_contents (base, &contents, NULL, NULL));
  g_assert_cmpstr (contents, ==, "vanilla");
  g_free (contents);

  g_free (base);
  g_free (upper_target);
  g_free (upper);
  g_free (target);
  g_free (source);
  g_free (game);
  cn_remove_tree (root);
  g_free (root);
}

int
main (int argc, char **argv)
{
  if (argc > 1 && g_strcmp0 (argv[1], "--vfs-daemon") == 0)
    return cn_vfs_daemon_main (argc, argv);

  g_test_init (&argc, &argv, NULL);

  g_test_add_func ("/version/compare", test_version_compare);
  g_test_add_func ("/update/system-selection", test_update_system_selection);
  g_test_add_func ("/update/asset-selection", test_update_asset_selection);
  g_test_add_func ("/update/sums-and-verify", test_update_sums_and_verify);
  g_test_add_func ("/pack/load-validate", test_pack_load_validate);
  g_test_add_func ("/deps/enhanced", test_deps_enhanced);
  g_test_add_func ("/provider/table", test_provider_table);
  g_test_add_func ("/overlay/roundtrip", test_overlay_roundtrip);
  g_test_add_func ("/selection/roundtrip", test_selection_roundtrip);
  g_test_add_func ("/install/find-folder", test_install_find_folder);
  g_test_add_func ("/store/choose-file", test_store_choose_file);
  g_test_add_func ("/settings/roundtrip", test_settings_roundtrip);
  g_test_add_func ("/settings/legacy-import", test_legacy_settings_import);
  g_test_add_func ("/util/env-override", test_env_override_legacy);
  g_test_add_func ("/legacy/constants-frozen", test_legacy_constants_frozen);
  g_test_add_func ("/deploy/import-remove", test_deployment_import_remove);
  g_test_add_func ("/store/search-variables", test_store_search_variables);
  g_test_add_func ("/store/parse-files", test_store_parse_files);
  g_test_add_func ("/scan/sources", test_scan_sources);
  g_test_add_func ("/scan/amethyst", test_scan_amethyst);
  g_test_add_func ("/mods/custom", test_custom_mods);
  g_test_add_func ("/scan/no-game-gate", test_no_game_gating);
  g_test_add_func ("/framework/detection", test_framework_detection);
  g_test_add_func ("/filemap/modlist", test_filemap_and_modlist);
  g_test_add_func ("/deploy/modes", test_deploy_modes);
  g_test_add_func ("/deploy/replace-rollback", test_deploy_replace_rollback);
  g_test_add_func ("/install/plan-conflicts", test_install_plan_conflicts);
  g_test_add_func ("/archive/safety-fomod", test_archive_safety_and_fomod);
#ifdef HAVE_LIBARCHIVE
  g_test_add_func ("/wizard/installers", test_wizard_installers);
#endif
  g_test_add_func ("/fomod/parser", test_fomod_parser);
  g_test_add_func ("/filemap/loose-routing", test_filemap_loose_routing);
  g_test_add_func ("/deploy/import-owner", test_deployment_import_owner);
  g_test_add_func ("/update/safe-asset-name", test_update_safe_asset_names);
  g_test_add_func ("/profiles/roundtrip", test_profiles);
  g_test_add_func ("/backup/restore-vanilla", test_backup_and_vanilla);
  g_test_add_func ("/packops/update", test_packops);
  g_test_add_func ("/saves/backup-restore", test_saves);
  g_test_add_func ("/launch/tuning", test_launch_and_settings);
  g_test_add_func ("/redmod/order", test_redmod);
  g_test_add_func ("/notes/overrides", test_mod_notes);
  g_test_add_func ("/vfs/overlay", test_vfs_overlay);
  g_test_add_func ("/vfs/deploy", test_vfs_deploy);

  return g_test_run ();
}
