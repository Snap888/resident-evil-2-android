static int g_rc = -1;
static void *pak_cache_worker(void *arg)
{
    (void)arg;
    w64_log("[pak-disk-cache] background preparation started");
    w64_pak_disk_cache_prepare();
    return NULL;
}

static void *game_thread(void *arg)
{
    (void)arg;
    /* Load the executable first; PAK cache redirects are installed before the
     * game opens archive handles. */
    if (w64_load(w64_gamedir)) { w64_log("[android] cannot load the game from %s", w64_gamedir); g_rc = 2; return NULL; }
    const char *game_storage = getenv("RE2_GAME_STORAGE");
    const char *pak_cache_opt_in = getenv("RE2_PAK_DISK_CACHE");
    int app_storage = !game_storage || !strcmp(game_storage, "app-storage");
    int use_pak_cache = app_storage || (pak_cache_opt_in && atoi(pak_cache_opt_in) != 0);
    const char *pak_cache_wait = getenv("RE2_PAK_DISK_CACHE_WAIT");
    int wait_for_external_cache = !app_storage && pak_cache_wait && atoi(pak_cache_wait) != 0;

    /* App-private installs always wait for cache validation/publication. Without
     * this barrier, early PAK handles can permanently bind to the source files
     * before the background copier publishes redirects, bypassing the warm
     * cache for the entire session. On subsequent launches this is a reuse-only
     * validation pass; missing/stale files are copied before gameplay starts. */
    if (use_pak_cache && (app_storage || wait_for_external_cache)) {
        w64_log("[pak-disk-cache] prelaunch cache barrier enabled source=%s",
            app_storage ? "app-storage" : "external");
        w64_pak_disk_cache_prepare();
        w64_log("[pak-disk-cache] cache barrier complete; gameplay opens will prefer validated cached PAKs");
    } else if (use_pak_cache) {
        pthread_t cache_thread;
        if (!pthread_create(&cache_thread, NULL, pak_cache_worker, NULL)) {
            pthread_detach(cache_thread);
        } else {
            w64_log("[pak-disk-cache] background worker creation failed; using original PAKs");
        }
    } else {
        w64_log("[pak-disk-cache] skipped for direct game storage (%s); enable External PAK cache in launcher to copy archives into app storage",
            game_storage);
    }
    g_rc = w64_run_entry();
    w64_log("[android] game returned %d", g_rc);
    w64_shutdown(g_rc);
    return NULL;
}

