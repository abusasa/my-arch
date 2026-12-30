#define _GNU_SOURCE
#include <ctype.h>
#include <errno.h>
#include <math.h>
#include <signal.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include <glib-unix.h>
#include <gtk/gtk.h>
#include <gtk-layer-shell/gtk-layer-shell.h>
#include <pulse/glib-mainloop.h>
#include <pulse/pulseaudio.h>

typedef struct {
    uint32_t index;
    char *name;
    char *description;
    pa_cvolume volume;
    int mute;
} DeviceItem;

typedef struct {
    uint32_t index;
    uint32_t sink;
    char *app_key;
    char *display_name;
    char *media_name;
    pa_cvolume volume;
    int mute;
} StreamItem;

typedef struct {
    char *app_key;
    char *display_name;
} ClientItem;

typedef struct {
    int pct;
    int mute;
    gboolean has_override;
} SavedVol;

typedef struct {
    char *app_key;
    char *display_name;
    GArray *stream_indices;   /* uint32_t */
    GArray *stream_channels;  /* uint8_t */
    int pct;
    int mute;
    gboolean active;          /* TRUE if has at least 1 active sink_input */
    char *tooltip;
} AppGroup;

typedef struct {
    char *app_key;
    GtkWidget *scale;
    GtkWidget *pct_label;
    GtkWidget *mute_btn;
    gboolean dragging;
} AppWidgets;

typedef struct {
    GtkWidget *win;
    GtkWidget *stack;
    GtkWidget *tab_out_btn;
    GtkWidget *tab_apps_btn;
    GtkWidget *tab_mic_btn;
    GtkWidget *out_box;
    GtkWidget *apps_box;
    GtkWidget *mic_box;
    char active_tab[16];

    /* Master output controls */
    uint32_t active_sink_idx;
    uint8_t active_sink_channels;
    GtkWidget *sink_scale;
    GtkWidget *sink_pct_label;
    GtkWidget *sink_mute_btn;
    gboolean sink_dragging;

    /* Master input controls */
    uint32_t active_source_idx;
    uint8_t active_source_channels;
    GtkWidget *source_scale;
    GtkWidget *source_pct_label;
    GtkWidget *source_mute_btn;
    gboolean source_dragging;

    /* Dynamic per-app widgets */
    GPtrArray *app_widgets;

    /* PulseAudio */
    pa_glib_mainloop *pa_ml;
    pa_context *pa_ctx;
    char *default_sink_name;
    char *default_source_name;

    /* Current and staged snapshots */
    GPtrArray *sinks;
    GPtrArray *sources;
    GPtrArray *streams;
    GPtrArray *clients;
    GPtrArray *app_groups;

    GPtrArray *next_sinks;
    GPtrArray *next_sources;
    GPtrArray *next_streams;
    GPtrArray *next_clients;
    int pending_ops;

    /* Saved per-app volumes (key -> SavedVol*) */
    GHashTable *saved_vols;
    GHashTable *wp_vols;

    guint refresh_timer_id;
    guint save_timer_id;
    gboolean suppress_signals;
    char *last_structure_sig;
    char pid_path[128];
} MixerApp;

static MixerApp *g_app = NULL;

/* --- Normalization and system-client filtering --- */

static const char *base_name(const char *path) {
    if (!path) return "";
    const char *slash = strrchr(path, '/');
    return slash ? slash + 1 : path;
}

static char *str_lower_dup(const char *s) {
    if (!s) return strdup("");
    size_t n = strlen(s);
    char *out = malloc(n + 1);
    if (!out) return NULL;
    for (size_t i = 0; i < n; i++) {
        out[i] = (char)tolower((unsigned char)s[i]);
    }
    out[n] = '\0';
    return out;
}

static void strip_suffix_ci(char *s, const char *suffix) {
    size_t slen = strlen(s);
    size_t suflen = strlen(suffix);
    if (slen > suflen && strcasecmp(s + slen - suflen, suffix) == 0) {
        s[slen - suflen] = '\0';
    }
}

static bool is_ignored_client(const char *binary, const char *app_name) {
    static const char *const ignored_bins[] = {
        "pipewire", "wireplumber", "pipewire-pulse", "pipewire-media-session",
        "pulseaudio", "xdg-desktop-portal", "xdg-desktop-portal-hyprland",
        "xdg-desktop-portal-gtk", "xdg-desktop-portal-wlr",
        "waybar", "waybar-audio-mixer", "hyprland", "pactl", "wpctl",
        "pw-cli", "pw-dump", "pw-metadata", "pw-mon", "pw-top",
        "mako", "swaync", "dunst", "fuzzel", "app-drawer", "app-powerd",
        "gsd-media-keys", "gnome-shell", "kded5", "kded6", "pavucontrol",
        "pwvucontrol", "easyeffects", "speech-dispatcher", "orca",
        "at-spi-bus-launcher", "dbus-daemon", "systemd", NULL
    };

    char *bin_l = str_lower_dup(base_name(binary ? binary : ""));
    char *app_l = str_lower_dup(app_name ? app_name : "");

    bool ignored = false;
    for (int i = 0; ignored_bins[i]; i++) {
        if ((bin_l[0] && strcmp(bin_l, ignored_bins[i]) == 0) ||
            (app_l[0] && strcmp(app_l, ignored_bins[i]) == 0)) {
            ignored = true;
            break;
        }
    }
    if (!ignored) {
        if (strncmp(app_l, "wireplumber", 11) == 0 ||
            strncmp(app_l, "pipewire", 8) == 0 ||
            strncmp(app_l, "xdg-desktop-portal", 18) == 0 ||
            strncmp(bin_l, "xdg-desktop-portal", 18) == 0) {
            ignored = true;
        }
    }

    free(bin_l);
    free(app_l);
    return ignored;
}

static void normalize_app_identity(const char *raw_binary, const char *raw_name,
                                   char **out_key, char **out_display) {
    const char *bin = base_name(raw_binary ? raw_binary : "");
    char *bin_l = str_lower_dup(bin);
    char *name_clean = strdup(raw_name ? raw_name : "");
    strip_suffix_ci(name_clean, " input");
    strip_suffix_ci(name_clean, " output");
    strip_suffix_ci(name_clean, " playback");
    char *name_l = str_lower_dup(name_clean);

    const char *key = NULL;
    const char *disp = NULL;

    if (strncmp(bin_l, "chromium", 8) == 0 || strcmp(name_l, "chromium") == 0) {
        key = "chromium";
        disp = "Chromium";
    } else if (strncmp(bin_l, "google-chrome", 13) == 0 || strcmp(bin_l, "chrome") == 0 ||
               strcmp(name_l, "google chrome") == 0) {
        key = "google-chrome";
        disp = "Google Chrome";
    } else if (strncmp(bin_l, "firefox", 7) == 0 || strcmp(name_l, "firefox") == 0) {
        key = "firefox";
        disp = "Firefox";
    } else if (strstr(bin_l, "discord") || strstr(bin_l, "vesktop") ||
               strstr(bin_l, "armcord") || strcmp(name_l, "discord") == 0 ||
               strcmp(name_l, "discord_capture") == 0) {
        key = "discord";
        disp = "Discord";
    } else if (strstr(bin_l, "telegram") || strcmp(name_l, "telegram desktop") == 0) {
        key = "telegram";
        disp = "Telegram";
    } else if (strcmp(bin_l, "spotify") == 0 || strcmp(name_l, "spotify") == 0) {
        key = "spotify";
        disp = "Spotify";
    } else if (strcmp(bin_l, "mpv") == 0 || strcmp(name_l, "mpv") == 0) {
        key = "mpv";
        disp = "mpv";
    } else if (strcmp(bin_l, "vlc") == 0 || strcmp(name_l, "vlc") == 0) {
        key = "vlc";
        disp = "VLC";
    } else if (strcmp(bin_l, "antigravity") == 0 || strcmp(name_l, "antigravity") == 0) {
        key = "antigravity";
        disp = "Antigravity";
    }

    if (key) {
        *out_key = strdup(key);
        *out_display = strdup(disp);
    } else {
        if (bin_l[0]) {
            *out_key = strdup(bin_l);
        } else if (name_l[0]) {
            *out_key = strdup(name_l);
        } else {
            *out_key = strdup("unknown");
        }

        if (name_clean[0] && strcasecmp(name_clean, "WEBRTC VoiceEngine") != 0) {
            *out_display = strdup(name_clean);
        } else if (bin[0]) {
            char *d = strdup(bin);
            d[0] = (char)toupper((unsigned char)d[0]);
            *out_display = d;
        } else {
            *out_display = strdup("Приложение");
        }
    }

    free(bin_l);
    free(name_clean);
    free(name_l);
}

/* --- Volume storage (state file + WirePlumber fallback) --- */

static void get_state_paths(char *dir_buf, size_t dir_sz, char *file_buf, size_t file_sz) {
    const char *home = getenv("HOME");
    if (!home) home = "/tmp";
    snprintf(dir_buf, dir_sz, "%s/.local/state/waybar-audio-mixer", home);
    snprintf(file_buf, file_sz, "%s/app-volumes.conf", dir_buf);
}

static void load_saved_vols(GHashTable *tbl) {
    g_hash_table_remove_all(tbl);
    char dir[256], path[300];
    get_state_paths(dir, sizeof(dir), path, sizeof(path));
    FILE *f = fopen(path, "r");
    if (!f) return;

    char line[512];
    while (fgets(line, sizeof(line), f)) {
        line[strcspn(line, "\r\n")] = '\0';
        if (!line[0] || line[0] == '#') continue;
        char *t1 = strchr(line, '\t');
        if (!t1) continue;
        *t1 = '\0';
        int pct = 100, mute = 0;
        if (sscanf(t1 + 1, "%d %d", &pct, &mute) >= 1) {
            if (pct < 0) pct = 0;
            if (pct > 150) pct = 150;
            SavedVol *sv = g_new0(SavedVol, 1);
            sv->pct = pct;
            sv->mute = mute ? 1 : 0;
            sv->has_override = TRUE;
            g_hash_table_replace(tbl, g_strdup(line), sv);
        }
    }
    fclose(f);
}

static void save_saved_vols(GHashTable *tbl) {
    char dir[256], path[300], tmp[320];
    get_state_paths(dir, sizeof(dir), path, sizeof(path));
    g_mkdir_with_parents(dir, 0700);
    snprintf(tmp, sizeof(tmp), "%s.tmp.%d", path, (int)getpid());

    FILE *f = fopen(tmp, "w");
    if (!f) return;

    GHashTableIter iter;
    gpointer k, v;
    g_hash_table_iter_init(&iter, tbl);
    while (g_hash_table_iter_next(&iter, &k, &v)) {
        const char *key = k;
        const SavedVol *sv = v;
        fprintf(f, "%s\t%d %d\n", key, sv->pct, sv->mute ? 1 : 0);
    }
    fclose(f);
    rename(tmp, path);
}

static void load_wireplumber_vols(GHashTable *tbl) {
    g_hash_table_remove_all(tbl);
    const char *home = getenv("HOME");
    if (!home) return;
    char path[300];
    snprintf(path, sizeof(path), "%s/.local/state/wireplumber/stream-properties", home);
    FILE *f = fopen(path, "r");
    if (!f) return;

    const char *prefix = "Output/Audio:application.name:";
    size_t plen = strlen(prefix);
    char line[1024];
    while (fgets(line, sizeof(line), f)) {
        if (strncmp(line, prefix, plen) != 0) continue;
        char *eq = strchr(line + plen, '=');
        if (!eq) continue;
        *eq = '\0';
        const char *raw_app = line + plen;
        const char *json = eq + 1;

        /* Unescape WirePlumber "\s" spaces */
        char unesc[256];
        size_t j = 0;
        for (size_t i = 0; raw_app[i] && j + 1 < sizeof(unesc); i++) {
            if (raw_app[i] == '\\' && raw_app[i + 1] == 's') {
                unesc[j++] = ' ';
                i++;
            } else {
                unesc[j++] = raw_app[i];
            }
        }
        unesc[j] = '\0';

        double vol_linear = 1.0;
        const char *cv = strstr(json, "\"channelVolumes\"");
        if (cv) {
            const char *br = strchr(cv, '[');
            if (br) {
                double v = 0.0;
                if (sscanf(br + 1, "%lf", &v) == 1 && v >= 0.0) {
                    vol_linear = cbrt(v);
                }
            }
        } else {
            const char *vp = strstr(json, "\"volume\"");
            if (vp) {
                const char *col = strchr(vp, ':');
                if (col) {
                    double v = 0.0;
                    if (sscanf(col + 1, "%lf", &v) == 1 && v >= 0.0) {
                        vol_linear = cbrt(v);
                    }
                }
            }
        }

        int mute = (strstr(json, "\"mute\":true") != NULL) ? 1 : 0;
        int pct = (int)lround(vol_linear * 100.0);
        if (pct < 0) pct = 0;
        if (pct > 150) pct = 150;

        char *key = NULL, *disp = NULL;
        normalize_app_identity("", unesc, &key, &disp);
        SavedVol *sv = g_new0(SavedVol, 1);
        sv->pct = pct;
        sv->mute = mute;
        sv->has_override = FALSE;
        g_hash_table_replace(tbl, g_strdup(key), sv);
        free(key);
        free(disp);
    }
    fclose(f);
}

/* --- Free helpers --- */

static void device_item_free(gpointer ptr) {
    DeviceItem *d = ptr;
    if (!d) return;
    free(d->name);
    free(d->description);
    free(d);
}

static void stream_item_free(gpointer ptr) {
    StreamItem *s = ptr;
    if (!s) return;
    free(s->app_key);
    free(s->display_name);
    free(s->media_name);
    free(s);
}

static void client_item_free(gpointer ptr) {
    ClientItem *c = ptr;
    if (!c) return;
    free(c->app_key);
    free(c->display_name);
    free(c);
}

static void app_group_free(gpointer ptr) {
    AppGroup *g = ptr;
    if (!g) return;
    free(g->app_key);
    free(g->display_name);
    free(g->tooltip);
    if (g->stream_indices) g_array_unref(g->stream_indices);
    if (g->stream_channels) g_array_unref(g->stream_channels);
    free(g);
}

static void app_widgets_free(gpointer ptr) {
    AppWidgets *w = ptr;
    if (!w) return;
    free(w->app_key);
    free(w);
}

static int volume_to_pct(const pa_cvolume *vol) {
    pa_volume_t avg = pa_cvolume_avg(vol);
    return (int)lround(((double)avg / (double)PA_VOLUME_NORM) * 100.0);
}

static pa_volume_t pct_to_volume(int pct) {
    if (pct < 0) pct = 0;
    if (pct > 150) pct = 150;
    return (pa_volume_t)lround(((double)pct / 100.0) * (double)PA_VOLUME_NORM);
}

static DeviceItem *find_device_by_name(GPtrArray *arr, const char *name) {
    if (!arr || !name) return NULL;
    for (guint i = 0; i < arr->len; i++) {
        DeviceItem *d = g_ptr_array_index(arr, i);
        if (d->name && strcmp(d->name, name) == 0) return d;
    }
    return arr->len > 0 ? g_ptr_array_index(arr, 0) : NULL;
}

static DeviceItem *find_device_by_index(GPtrArray *arr, uint32_t idx) {
    if (!arr) return NULL;
    for (guint i = 0; i < arr->len; i++) {
        DeviceItem *d = g_ptr_array_index(arr, i);
        if (d->index == idx) return d;
    }
    return NULL;
}

static AppGroup *find_app_group(GPtrArray *arr, const char *app_key) {
    if (!arr || !app_key) return NULL;
    for (guint i = 0; i < arr->len; i++) {
        AppGroup *g = g_ptr_array_index(arr, i);
        if (g->app_key && strcmp(g->app_key, app_key) == 0) return g;
    }
    return NULL;
}

static gint compare_app_groups(gconstpointer a, gconstpointer b) {
    const AppGroup *ga = *(const AppGroup *const *)a;
    const AppGroup *gb = *(const AppGroup *const *)b;
    if (ga->active != gb->active) {
        return ga->active ? -1 : 1;
    }
    return strcasecmp(ga->display_name, gb->display_name);
}

static void rebuild_app_groups(MixerApp *app) {
    g_ptr_array_set_size(app->app_groups, 0);

    /* 1. Group active sink_input streams by application */
    for (guint i = 0; i < app->streams->len; i++) {
        StreamItem *s = g_ptr_array_index(app->streams, i);
        AppGroup *g = find_app_group(app->app_groups, s->app_key);
        if (!g) {
            g = calloc(1, sizeof(AppGroup));
            g->app_key = strdup(s->app_key);
            g->display_name = strdup(s->display_name);
            g->stream_indices = g_array_new(FALSE, FALSE, sizeof(uint32_t));
            g->stream_channels = g_array_new(FALSE, FALSE, sizeof(uint8_t));
            g->pct = volume_to_pct(&s->volume);
            g->mute = s->mute ? 1 : 0;
            g->active = TRUE;
            g_ptr_array_add(app->app_groups, g);
        } else {
            /* If at least one stream is unmuted, treat app as unmuted */
            if (!s->mute) g->mute = 0;
        }
        g_array_append_val(g->stream_indices, s->index);
        uint8_t ch = s->volume.channels > 0 ? s->volume.channels : 2;
        g_array_append_val(g->stream_channels, ch);
    }

    /* 2. Add running PulseAudio user clients that currently have no active stream */
    for (guint i = 0; i < app->clients->len; i++) {
        ClientItem *c = g_ptr_array_index(app->clients, i);
        if (find_app_group(app->app_groups, c->app_key)) continue;

        AppGroup *g = calloc(1, sizeof(AppGroup));
        g->app_key = strdup(c->app_key);
        g->display_name = strdup(c->display_name);
        g->stream_indices = g_array_new(FALSE, FALSE, sizeof(uint32_t));
        g->stream_channels = g_array_new(FALSE, FALSE, sizeof(uint8_t));
        g->active = FALSE;

        SavedVol *sv = g_hash_table_lookup(app->saved_vols, c->app_key);
        if (!sv) sv = g_hash_table_lookup(app->wp_vols, c->app_key);
        if (sv) {
            g->pct = sv->pct;
            g->mute = sv->mute;
        } else {
            g->pct = 100;
            g->mute = 0;
        }
        g_ptr_array_add(app->app_groups, g);
    }

    /* Build tooltips and sort (active first, then alphabetical) */
    for (guint i = 0; i < app->app_groups->len; i++) {
        AppGroup *g = g_ptr_array_index(app->app_groups, i);
        if (g->active) {
            g->tooltip = g_strdup_printf("%s (активных потоков: %u)",
                                         g->display_name, g->stream_indices->len);
        } else {
            g->tooltip = g_strdup_printf("%s (пауза / ожидание звука)", g->display_name);
        }
    }
    g_ptr_array_sort(app->app_groups, compare_app_groups);
}

static void update_mute_button_style(GtkWidget *btn, int muted, gboolean is_mic) {
    GtkStyleContext *sc = gtk_widget_get_style_context(btn);
    if (muted) {
        gtk_style_context_add_class(sc, "muted");
        gtk_button_set_label(GTK_BUTTON(btn), is_mic ? "X" : "M");
    } else {
        gtk_style_context_remove_class(sc, "muted");
        gtk_button_set_label(GTK_BUTTON(btn), is_mic ? "I" : "V");
    }
}

static void clear_container(GtkWidget *box) {
    GList *children = gtk_container_get_children(GTK_CONTAINER(box));
    for (GList *it = children; it; it = it->next) {
        gtk_widget_destroy(GTK_WIDGET(it->data));
    }
    g_list_free(children);
}

static char *compute_structure_sig(MixerApp *app) {
    GString *sig = g_string_new("");
    g_string_append_printf(sig, "DS:%s|DI:%s|",
        app->default_sink_name ? app->default_sink_name : "",
        app->default_source_name ? app->default_source_name : "");

    g_string_append(sig, "S:");
    for (guint i = 0; i < app->sinks->len; i++) {
        DeviceItem *d = g_ptr_array_index(app->sinks, i);
        g_string_append_printf(sig, "%u=%s;", d->index, d->description ? d->description : "");
    }
    g_string_append(sig, "|I:");
    for (guint i = 0; i < app->sources->len; i++) {
        DeviceItem *d = g_ptr_array_index(app->sources, i);
        g_string_append_printf(sig, "%u=%s;", d->index, d->description ? d->description : "");
    }
    g_string_append(sig, "|A:");
    for (guint i = 0; i < app->app_groups->len; i++) {
        AppGroup *g = g_ptr_array_index(app->app_groups, i);
        g_string_append_printf(sig, "%s=%s:%d;", g->app_key, g->display_name, g->active ? 1 : 0);
    }
    return g_string_free(sig, FALSE);
}

/* --- Debounced state save --- */

static gboolean on_save_timer(gpointer data) {
    MixerApp *app = data;
    app->save_timer_id = 0;
    save_saved_vols(app->saved_vols);
    return G_SOURCE_REMOVE;
}

static void schedule_save_vols(MixerApp *app) {
    if (app->save_timer_id != 0) return;
    app->save_timer_id = g_timeout_add(120, on_save_timer, app);
}

static void set_saved_app_vol(MixerApp *app, const char *app_key, int pct, int mute, gboolean immediate) {
    SavedVol *sv = g_hash_table_lookup(app->saved_vols, app_key);
    if (!sv) {
        sv = g_new0(SavedVol, 1);
        g_hash_table_insert(app->saved_vols, g_strdup(app_key), sv);
    }
    sv->pct = pct;
    sv->mute = mute ? 1 : 0;
    sv->has_override = TRUE;
    if (immediate) {
        if (app->save_timer_id) {
            g_source_remove(app->save_timer_id);
            app->save_timer_id = 0;
        }
        save_saved_vols(app->saved_vols);
    } else {
        schedule_save_vols(app);
    }
}

/* --- Tab switching --- */

static void set_active_tab(MixerApp *app, const char *name) {
    if (name != app->active_tab) {
        snprintf(app->active_tab, sizeof(app->active_tab), "%s", name);
    }
    gtk_stack_set_visible_child_name(GTK_STACK(app->stack), app->active_tab);

    GtkWidget *btns[3] = {app->tab_out_btn, app->tab_apps_btn, app->tab_mic_btn};
    const char *names[3] = {"out", "apps", "mic"};
    for (int i = 0; i < 3; i++) {
        GtkStyleContext *sc = gtk_widget_get_style_context(btns[i]);
        if (strcmp(names[i], app->active_tab) == 0) {
            gtk_style_context_add_class(sc, "active");
        } else {
            gtk_style_context_remove_class(sc, "active");
        }
    }
}

static void on_tab_clicked(GtkButton *btn, gpointer data) {
    MixerApp *app = data;
    const char *tab = g_object_get_data(G_OBJECT(btn), "tab-name");
    if (tab) set_active_tab(app, tab);
}

static void on_close_clicked(GtkButton *btn, gpointer data) {
    (void)btn; (void)data;
    gtk_main_quit();
}

/* --- Callbacks for audio actions --- */

static gboolean on_sink_scale_press(GtkWidget *w, GdkEventButton *ev, gpointer data) {
    (void)w; (void)ev;
    ((MixerApp *)data)->sink_dragging = TRUE;
    return FALSE;
}

static gboolean on_sink_scale_release(GtkWidget *w, GdkEventButton *ev, gpointer data) {
    (void)w; (void)ev;
    ((MixerApp *)data)->sink_dragging = FALSE;
    return FALSE;
}

static void on_sink_volume_changed(GtkRange *range, gpointer data) {
    MixerApp *app = data;
    if (app->suppress_signals || !app->pa_ctx || app->active_sink_idx == PA_INVALID_INDEX) return;

    int pct = (int)lround(gtk_range_get_value(range));
    char buf[16];
    snprintf(buf, sizeof(buf), "%d%%", pct);
    if (app->sink_pct_label) gtk_label_set_text(GTK_LABEL(app->sink_pct_label), buf);

    pa_cvolume vol;
    pa_cvolume_set(&vol, app->active_sink_channels > 0 ? app->active_sink_channels : 2, pct_to_volume(pct));
    pa_operation *op = pa_context_set_sink_volume_by_index(app->pa_ctx, app->active_sink_idx, &vol, NULL, NULL);
    if (op) pa_operation_unref(op);
}

static void on_sink_mute_clicked(GtkButton *btn, gpointer data) {
    (void)btn;
    MixerApp *app = data;
    if (!app->pa_ctx || app->active_sink_idx == PA_INVALID_INDEX) return;
    DeviceItem *d = find_device_by_index(app->sinks, app->active_sink_idx);
    if (!d) return;
    pa_operation *op = pa_context_set_sink_mute_by_index(app->pa_ctx, d->index, d->mute ? 0 : 1, NULL, NULL);
    if (op) pa_operation_unref(op);
}

static void on_select_sink_clicked(GtkButton *btn, gpointer data) {
    MixerApp *app = data;
    if (!app->pa_ctx) return;
    const char *sink_name = g_object_get_data(G_OBJECT(btn), "dev-name");
    uint32_t sink_idx = GPOINTER_TO_UINT(g_object_get_data(G_OBJECT(btn), "dev-index"));
    if (!sink_name) return;

    pa_operation *op = pa_context_set_default_sink(app->pa_ctx, sink_name, NULL, NULL);
    if (op) pa_operation_unref(op);

    for (guint i = 0; i < app->streams->len; i++) {
        StreamItem *s = g_ptr_array_index(app->streams, i);
        pa_operation *mv = pa_context_move_sink_input_by_index(app->pa_ctx, s->index, sink_idx, NULL, NULL);
        if (mv) pa_operation_unref(mv);
    }
}

static gboolean on_source_scale_press(GtkWidget *w, GdkEventButton *ev, gpointer data) {
    (void)w; (void)ev;
    ((MixerApp *)data)->source_dragging = TRUE;
    return FALSE;
}

static gboolean on_source_scale_release(GtkWidget *w, GdkEventButton *ev, gpointer data) {
    (void)w; (void)ev;
    ((MixerApp *)data)->source_dragging = FALSE;
    return FALSE;
}

static void on_source_volume_changed(GtkRange *range, gpointer data) {
    MixerApp *app = data;
    if (app->suppress_signals || !app->pa_ctx || app->active_source_idx == PA_INVALID_INDEX) return;

    int pct = (int)lround(gtk_range_get_value(range));
    char buf[16];
    snprintf(buf, sizeof(buf), "%d%%", pct);
    if (app->source_pct_label) gtk_label_set_text(GTK_LABEL(app->source_pct_label), buf);

    pa_cvolume vol;
    pa_cvolume_set(&vol, app->active_source_channels > 0 ? app->active_source_channels : 1, pct_to_volume(pct));
    pa_operation *op = pa_context_set_source_volume_by_index(app->pa_ctx, app->active_source_idx, &vol, NULL, NULL);
    if (op) pa_operation_unref(op);
}

static void on_source_mute_clicked(GtkButton *btn, gpointer data) {
    (void)btn;
    MixerApp *app = data;
    if (!app->pa_ctx || app->active_source_idx == PA_INVALID_INDEX) return;
    DeviceItem *d = find_device_by_index(app->sources, app->active_source_idx);
    if (!d) return;
    pa_operation *op = pa_context_set_source_mute_by_index(app->pa_ctx, d->index, d->mute ? 0 : 1, NULL, NULL);
    if (op) pa_operation_unref(op);
}

static void on_select_source_clicked(GtkButton *btn, gpointer data) {
    MixerApp *app = data;
    if (!app->pa_ctx) return;
    const char *src_name = g_object_get_data(G_OBJECT(btn), "dev-name");
    if (!src_name) return;

    pa_operation *op = pa_context_set_default_source(app->pa_ctx, src_name, NULL, NULL);
    if (op) pa_operation_unref(op);
}

static gboolean on_app_scale_press(GtkWidget *w, GdkEventButton *ev, gpointer data) {
    (void)w; (void)ev;
    ((AppWidgets *)data)->dragging = TRUE;
    return FALSE;
}

static gboolean on_app_scale_release(GtkWidget *w, GdkEventButton *ev, gpointer data) {
    (void)w; (void)ev;
    ((AppWidgets *)data)->dragging = FALSE;
    return FALSE;
}

static void on_app_volume_changed(GtkRange *range, gpointer data) {
    AppWidgets *aw = data;
    MixerApp *app = g_app;
    if (!app || app->suppress_signals || !app->pa_ctx) return;

    int pct = (int)lround(gtk_range_get_value(range));
    char buf[16];
    snprintf(buf, sizeof(buf), "%d%%", pct);
    gtk_label_set_text(GTK_LABEL(aw->pct_label), buf);

    AppGroup *g = find_app_group(app->app_groups, aw->app_key);
    int mute = g ? g->mute : 0;
    if (g) {
        g->pct = pct;
        for (guint i = 0; i < g->stream_indices->len; i++) {
            uint32_t idx = g_array_index(g->stream_indices, uint32_t, i);
            uint8_t ch = g_array_index(g->stream_channels, uint8_t, i);
            pa_cvolume vol;
            pa_cvolume_set(&vol, ch > 0 ? ch : 2, pct_to_volume(pct));
            pa_operation *op = pa_context_set_sink_input_volume(app->pa_ctx, idx, &vol, NULL, NULL);
            if (op) pa_operation_unref(op);
        }
    }
    set_saved_app_vol(app, aw->app_key, pct, mute, FALSE);
}

static void on_app_mute_clicked(GtkButton *btn, gpointer data) {
    (void)btn;
    AppWidgets *aw = data;
    MixerApp *app = g_app;
    if (!app || !app->pa_ctx) return;

    AppGroup *g = find_app_group(app->app_groups, aw->app_key);
    if (!g) return;
    int new_mute = g->mute ? 0 : 1;
    g->mute = new_mute;
    update_mute_button_style(aw->mute_btn, new_mute, FALSE);

    for (guint i = 0; i < g->stream_indices->len; i++) {
        uint32_t idx = g_array_index(g->stream_indices, uint32_t, i);
        pa_operation *op = pa_context_set_sink_input_mute(app->pa_ctx, idx, new_mute, NULL, NULL);
        if (op) pa_operation_unref(op);
    }
    set_saved_app_vol(app, aw->app_key, g->pct, new_mute, TRUE);
}

/* --- UI helpers --- */

static GtkWidget *make_sub_label(const char *text) {
    GtkWidget *lbl = gtk_label_new(text);
    gtk_label_set_xalign(GTK_LABEL(lbl), 0.0f);
    gtk_style_context_add_class(gtk_widget_get_style_context(lbl), "sub-title");
    return lbl;
}

static GtkWidget *make_slider_row(int pct, int muted, gboolean is_mic,
                                  GtkWidget **out_mute, GtkWidget **out_scale, GtkWidget **out_pct) {
    GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
    gtk_style_context_add_class(gtk_widget_get_style_context(row), "slider-row");

    GtkWidget *mute_btn = gtk_button_new_with_label(is_mic ? "I" : "V");
    gtk_widget_set_can_focus(mute_btn, FALSE);
    gtk_style_context_add_class(gtk_widget_get_style_context(mute_btn), "mute-btn");
    update_mute_button_style(mute_btn, muted, is_mic);

    GtkWidget *scale = gtk_scale_new_with_range(GTK_ORIENTATION_HORIZONTAL, 0.0, 100.0, 1.0);
    gtk_scale_set_draw_value(GTK_SCALE(scale), FALSE);
    gtk_widget_set_hexpand(scale, TRUE);
    gtk_widget_set_can_focus(scale, FALSE);
    gtk_range_set_value(GTK_RANGE(scale), pct > 100 ? 100 : pct);
    gtk_style_context_add_class(gtk_widget_get_style_context(scale), "vol-scale");

    char buf[16];
    snprintf(buf, sizeof(buf), "%d%%", pct);
    GtkWidget *pct_lbl = gtk_label_new(buf);
    gtk_label_set_xalign(GTK_LABEL(pct_lbl), 1.0f);
    gtk_widget_set_size_request(pct_lbl, 38, -1);
    gtk_style_context_add_class(gtk_widget_get_style_context(pct_lbl), "pct-label");

    gtk_box_pack_start(GTK_BOX(row), mute_btn, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(row), scale, TRUE, TRUE, 0);
    gtk_box_pack_start(GTK_BOX(row), pct_lbl, FALSE, FALSE, 0);

    *out_mute = mute_btn;
    *out_scale = scale;
    *out_pct = pct_lbl;
    return row;
}

static void update_ui_in_place(MixerApp *app) {
    app->suppress_signals = TRUE;

    DeviceItem *active_sink = find_device_by_name(app->sinks, app->default_sink_name);
    if (active_sink && app->sink_scale) {
        int pct = volume_to_pct(&active_sink->volume);
        if (!app->sink_dragging) {
            gtk_range_set_value(GTK_RANGE(app->sink_scale), pct > 100 ? 100 : pct);
            char buf[16];
            snprintf(buf, sizeof(buf), "%d%%", pct);
            gtk_label_set_text(GTK_LABEL(app->sink_pct_label), buf);
        }
        update_mute_button_style(app->sink_mute_btn, active_sink->mute, FALSE);
    }

    DeviceItem *active_src = find_device_by_name(app->sources, app->default_source_name);
    if (active_src && app->source_scale) {
        int pct = volume_to_pct(&active_src->volume);
        if (!app->source_dragging) {
            gtk_range_set_value(GTK_RANGE(app->source_scale), pct > 100 ? 100 : pct);
            char buf[16];
            snprintf(buf, sizeof(buf), "%d%%", pct);
            gtk_label_set_text(GTK_LABEL(app->source_pct_label), buf);
        }
        update_mute_button_style(app->source_mute_btn, active_src->mute, TRUE);
    }

    for (guint i = 0; i < app->app_widgets->len; i++) {
        AppWidgets *aw = g_ptr_array_index(app->app_widgets, i);
        AppGroup *g = find_app_group(app->app_groups, aw->app_key);
        if (!g) continue;
        if (!aw->dragging) {
            gtk_range_set_value(GTK_RANGE(aw->scale), g->pct > 100 ? 100 : g->pct);
            char buf[16];
            snprintf(buf, sizeof(buf), "%d%%", g->pct);
            gtk_label_set_text(GTK_LABEL(aw->pct_label), buf);
        }
        update_mute_button_style(aw->mute_btn, g->mute, FALSE);
    }

    app->suppress_signals = FALSE;
}

static void rebuild_ui(MixerApp *app) {
    app->suppress_signals = TRUE;

    clear_container(app->out_box);
    clear_container(app->apps_box);
    clear_container(app->mic_box);

    g_ptr_array_set_size(app->app_widgets, 0);
    app->sink_scale = NULL;
    app->sink_pct_label = NULL;
    app->sink_mute_btn = NULL;
    app->active_sink_idx = PA_INVALID_INDEX;
    app->source_scale = NULL;
    app->source_pct_label = NULL;
    app->source_mute_btn = NULL;
    app->active_source_idx = PA_INVALID_INDEX;

    /* Update Apps tab label with app count */
    if (app->app_groups->len > 0) {
        char tbuf[40];
        snprintf(tbuf, sizeof(tbuf), "Приложения (%u)", app->app_groups->len);
        gtk_button_set_label(GTK_BUTTON(app->tab_apps_btn), tbuf);
    } else {
        gtk_button_set_label(GTK_BUTTON(app->tab_apps_btn), "Приложения");
    }

    /* --- TAB 1: OUTPUT --- */
    DeviceItem *active_sink = find_device_by_name(app->sinks, app->default_sink_name);
    if (active_sink) {
        app->active_sink_idx = active_sink->index;
        app->active_sink_channels = active_sink->volume.channels;
        int pct = volume_to_pct(&active_sink->volume);

        GtkWidget *row = make_slider_row(pct, active_sink->mute, FALSE,
                                         &app->sink_mute_btn, &app->sink_scale, &app->sink_pct_label);
        g_signal_connect(app->sink_scale, "button-press-event", G_CALLBACK(on_sink_scale_press), app);
        g_signal_connect(app->sink_scale, "button-release-event", G_CALLBACK(on_sink_scale_release), app);
        g_signal_connect(app->sink_scale, "value-changed", G_CALLBACK(on_sink_volume_changed), app);
        g_signal_connect(app->sink_mute_btn, "clicked", G_CALLBACK(on_sink_mute_clicked), app);
        gtk_box_pack_start(GTK_BOX(app->out_box), row, FALSE, FALSE, 0);
    }

    gtk_box_pack_start(GTK_BOX(app->out_box), make_sub_label("УСТРОЙСТВО ВЫВОДА"), FALSE, FALSE, 0);
    if (app->sinks->len == 0) {
        GtkWidget *empty = gtk_label_new("Нет устройств вывода");
        gtk_label_set_xalign(GTK_LABEL(empty), 0.0f);
        gtk_style_context_add_class(gtk_widget_get_style_context(empty), "empty-label");
        gtk_box_pack_start(GTK_BOX(app->out_box), empty, FALSE, FALSE, 0);
    } else {
        for (guint i = 0; i < app->sinks->len; i++) {
            DeviceItem *d = g_ptr_array_index(app->sinks, i);
            gboolean is_active = (active_sink && d->index == active_sink->index);

            GtkWidget *btn = gtk_button_new();
            gtk_widget_set_can_focus(btn, FALSE);
            GtkStyleContext *sc = gtk_widget_get_style_context(btn);
            gtk_style_context_add_class(sc, "device-btn");
            if (is_active) gtk_style_context_add_class(sc, "active");

            GtkWidget *lbl = gtk_label_new(d->description ? d->description : d->name);
            gtk_label_set_xalign(GTK_LABEL(lbl), 0.0f);
            gtk_label_set_ellipsize(GTK_LABEL(lbl), PANGO_ELLIPSIZE_END);
            gtk_label_set_max_width_chars(GTK_LABEL(lbl), 34);
            gtk_container_add(GTK_CONTAINER(btn), lbl);
            gtk_widget_set_tooltip_text(btn, d->description ? d->description : d->name);

            g_object_set_data_full(G_OBJECT(btn), "dev-name", g_strdup(d->name), g_free);
            g_object_set_data(G_OBJECT(btn), "dev-index", GUINT_TO_POINTER(d->index));
            g_signal_connect(btn, "clicked", G_CALLBACK(on_select_sink_clicked), app);
            gtk_box_pack_start(GTK_BOX(app->out_box), btn, FALSE, FALSE, 0);
        }
    }

    /* --- TAB 2: APPLICATIONS --- */
    if (app->app_groups->len == 0) {
        GtkWidget *empty = gtk_label_new("Нет запущенных приложений со звуком");
        gtk_label_set_xalign(GTK_LABEL(empty), 0.0f);
        gtk_style_context_add_class(gtk_widget_get_style_context(empty), "empty-label");
        gtk_box_pack_start(GTK_BOX(app->apps_box), empty, FALSE, FALSE, 0);
    } else {
        for (guint i = 0; i < app->app_groups->len; i++) {
            AppGroup *g = g_ptr_array_index(app->app_groups, i);
            GtkWidget *vbox = gtk_box_new(GTK_ORIENTATION_VERTICAL, 3);
            gtk_style_context_add_class(gtk_widget_get_style_context(vbox), "stream-box");

            GtkWidget *name_lbl = gtk_label_new(g->display_name);
            gtk_label_set_xalign(GTK_LABEL(name_lbl), 0.0f);
            gtk_label_set_ellipsize(GTK_LABEL(name_lbl), PANGO_ELLIPSIZE_END);
            gtk_label_set_max_width_chars(GTK_LABEL(name_lbl), 36);
            if (g->tooltip) gtk_widget_set_tooltip_text(name_lbl, g->tooltip);

            GtkStyleContext *nsc = gtk_widget_get_style_context(name_lbl);
            gtk_style_context_add_class(nsc, "stream-name");
            if (!g->active) gtk_style_context_add_class(nsc, "app-idle");
            gtk_box_pack_start(GTK_BOX(vbox), name_lbl, FALSE, FALSE, 0);

            AppWidgets *aw = g_new0(AppWidgets, 1);
            aw->app_key = strdup(g->app_key);

            GtkWidget *row = make_slider_row(g->pct, g->mute, FALSE, &aw->mute_btn, &aw->scale, &aw->pct_label);
            g_signal_connect(aw->scale, "button-press-event", G_CALLBACK(on_app_scale_press), aw);
            g_signal_connect(aw->scale, "button-release-event", G_CALLBACK(on_app_scale_release), aw);
            g_signal_connect(aw->scale, "value-changed", G_CALLBACK(on_app_volume_changed), aw);
            g_signal_connect(aw->mute_btn, "clicked", G_CALLBACK(on_app_mute_clicked), aw);
            gtk_box_pack_start(GTK_BOX(vbox), row, FALSE, FALSE, 0);

            g_ptr_array_add(app->app_widgets, aw);
            gtk_box_pack_start(GTK_BOX(app->apps_box), vbox, FALSE, FALSE, 0);
        }
    }

    /* --- TAB 3: MICROPHONE --- */
    DeviceItem *active_src = find_device_by_name(app->sources, app->default_source_name);
    if (active_src) {
        app->active_source_idx = active_src->index;
        app->active_source_channels = active_src->volume.channels;
        int pct = volume_to_pct(&active_src->volume);

        GtkWidget *row = make_slider_row(pct, active_src->mute, TRUE,
                                         &app->source_mute_btn, &app->source_scale, &app->source_pct_label);
        g_signal_connect(app->source_scale, "button-press-event", G_CALLBACK(on_source_scale_press), app);
        g_signal_connect(app->source_scale, "button-release-event", G_CALLBACK(on_source_scale_release), app);
        g_signal_connect(app->source_scale, "value-changed", G_CALLBACK(on_source_volume_changed), app);
        g_signal_connect(app->source_mute_btn, "clicked", G_CALLBACK(on_source_mute_clicked), app);
        gtk_box_pack_start(GTK_BOX(app->mic_box), row, FALSE, FALSE, 0);
    }

    gtk_box_pack_start(GTK_BOX(app->mic_box), make_sub_label("УСТРОЙСТВО ВВОДА"), FALSE, FALSE, 0);
    if (app->sources->len == 0) {
        GtkWidget *empty = gtk_label_new("Микрофон не найден");
        gtk_label_set_xalign(GTK_LABEL(empty), 0.0f);
        gtk_style_context_add_class(gtk_widget_get_style_context(empty), "empty-label");
        gtk_box_pack_start(GTK_BOX(app->mic_box), empty, FALSE, FALSE, 0);
    } else {
        for (guint i = 0; i < app->sources->len; i++) {
            DeviceItem *d = g_ptr_array_index(app->sources, i);
            gboolean is_active = (active_src && d->index == active_src->index);

            GtkWidget *btn = gtk_button_new();
            gtk_widget_set_can_focus(btn, FALSE);
            GtkStyleContext *sc = gtk_widget_get_style_context(btn);
            gtk_style_context_add_class(sc, "device-btn");
            if (is_active) gtk_style_context_add_class(sc, "active");

            GtkWidget *lbl = gtk_label_new(d->description ? d->description : d->name);
            gtk_label_set_xalign(GTK_LABEL(lbl), 0.0f);
            gtk_label_set_ellipsize(GTK_LABEL(lbl), PANGO_ELLIPSIZE_END);
            gtk_label_set_max_width_chars(GTK_LABEL(lbl), 34);
            gtk_container_add(GTK_CONTAINER(btn), lbl);
            gtk_widget_set_tooltip_text(btn, d->description ? d->description : d->name);

            g_object_set_data_full(G_OBJECT(btn), "dev-name", g_strdup(d->name), g_free);
            g_signal_connect(btn, "clicked", G_CALLBACK(on_select_source_clicked), app);
            gtk_box_pack_start(GTK_BOX(app->mic_box), btn, FALSE, FALSE, 0);
        }
    }

    gtk_widget_show_all(app->win);
    set_active_tab(app, app->active_tab[0] ? app->active_tab : "out");
    app->suppress_signals = FALSE;
}

static void commit_refresh_if_done(MixerApp *app) {
    app->pending_ops--;
    if (app->pending_ops > 0) return;

    g_ptr_array_unref(app->sinks);
    g_ptr_array_unref(app->sources);
    g_ptr_array_unref(app->streams);
    g_ptr_array_unref(app->clients);
    app->sinks = app->next_sinks;
    app->sources = app->next_sources;
    app->streams = app->next_streams;
    app->clients = app->next_clients;
    app->next_sinks = NULL;
    app->next_sources = NULL;
    app->next_streams = NULL;
    app->next_clients = NULL;

    rebuild_app_groups(app);

    char *sig = compute_structure_sig(app);
    if (!app->last_structure_sig || strcmp(app->last_structure_sig, sig) != 0) {
        g_free(app->last_structure_sig);
        app->last_structure_sig = sig;
        rebuild_ui(app);
    } else {
        g_free(sig);
        update_ui_in_place(app);
    }
}

/* --- PulseAudio async callbacks (UI mode) --- */

static void on_pa_server_info(pa_context *c, const pa_server_info *i, void *userdata) {
    (void)c;
    MixerApp *app = userdata;
    if (i) {
        free(app->default_sink_name);
        free(app->default_source_name);
        app->default_sink_name = i->default_sink_name ? strdup(i->default_sink_name) : NULL;
        app->default_source_name = i->default_source_name ? strdup(i->default_source_name) : NULL;
    }
    commit_refresh_if_done(app);
}

static void on_pa_sink_info(pa_context *c, const pa_sink_info *i, int eol, void *userdata) {
    (void)c;
    MixerApp *app = userdata;
    if (eol > 0) {
        commit_refresh_if_done(app);
        return;
    }
    if (!i || !app->next_sinks) return;

    DeviceItem *d = calloc(1, sizeof(DeviceItem));
    d->index = i->index;
    d->name = i->name ? strdup(i->name) : strdup("");
    d->description = i->description ? strdup(i->description) : strdup(d->name);
    d->volume = i->volume;
    d->mute = i->mute;
    g_ptr_array_add(app->next_sinks, d);
}

static void on_pa_source_info(pa_context *c, const pa_source_info *i, int eol, void *userdata) {
    (void)c;
    MixerApp *app = userdata;
    if (eol > 0) {
        commit_refresh_if_done(app);
        return;
    }
    if (!i || !app->next_sources) return;
    if (i->monitor_of_sink != PA_INVALID_INDEX) return;

    DeviceItem *d = calloc(1, sizeof(DeviceItem));
    d->index = i->index;
    d->name = i->name ? strdup(i->name) : strdup("");
    d->description = i->description ? strdup(i->description) : strdup(d->name);
    d->volume = i->volume;
    d->mute = i->mute;
    g_ptr_array_add(app->next_sources, d);
}

static void on_pa_sink_input_info(pa_context *c, const pa_sink_input_info *i, int eol, void *userdata) {
    (void)c;
    MixerApp *app = userdata;
    if (eol > 0) {
        commit_refresh_if_done(app);
        return;
    }
    if (!i || !app->next_streams) return;

    const char *role = pa_proplist_gets(i->proplist, PA_PROP_MEDIA_ROLE);
    if (role && strcmp(role, "event") == 0) return;

    const char *app_name = pa_proplist_gets(i->proplist, PA_PROP_APPLICATION_NAME);
    const char *binary = pa_proplist_gets(i->proplist, PA_PROP_APPLICATION_PROCESS_BINARY);
    const char *media_name = pa_proplist_gets(i->proplist, PA_PROP_MEDIA_NAME);
    if (is_ignored_client(binary, app_name)) return;

    char *app_key = NULL, *disp = NULL;
    normalize_app_identity(binary, app_name ? app_name : (i->name ? i->name : ""), &app_key, &disp);

    StreamItem *s = calloc(1, sizeof(StreamItem));
    s->index = i->index;
    s->sink = i->sink;
    s->app_key = app_key;
    s->display_name = disp;
    s->media_name = media_name ? strdup(media_name) : strdup("");
    s->volume = i->volume;
    s->mute = i->mute;
    g_ptr_array_add(app->next_streams, s);
}

static void on_pa_client_info(pa_context *c, const pa_client_info *i, int eol, void *userdata) {
    (void)c;
    MixerApp *app = userdata;
    if (eol > 0) {
        commit_refresh_if_done(app);
        return;
    }
    if (!i || !app->next_clients) return;

    const char *app_name = pa_proplist_gets(i->proplist, PA_PROP_APPLICATION_NAME);
    const char *binary = pa_proplist_gets(i->proplist, PA_PROP_APPLICATION_PROCESS_BINARY);
    if (!app_name || !app_name[0]) app_name = i->name;
    if (is_ignored_client(binary, app_name)) return;

    char *app_key = NULL, *disp = NULL;
    normalize_app_identity(binary, app_name ? app_name : "", &app_key, &disp);

    ClientItem *ci = calloc(1, sizeof(ClientItem));
    ci->app_key = app_key;
    ci->display_name = disp;
    g_ptr_array_add(app->next_clients, ci);
}

static gboolean do_refresh_all(gpointer data) {
    MixerApp *app = data;
    app->refresh_timer_id = 0;

    if (!app->pa_ctx || pa_context_get_state(app->pa_ctx) != PA_CONTEXT_READY) return G_SOURCE_REMOVE;
    if (app->pending_ops > 0) {
        app->refresh_timer_id = g_timeout_add(50, do_refresh_all, app);
        return G_SOURCE_REMOVE;
    }

    app->next_sinks = g_ptr_array_new_with_free_func(device_item_free);
    app->next_sources = g_ptr_array_new_with_free_func(device_item_free);
    app->next_streams = g_ptr_array_new_with_free_func(stream_item_free);
    app->next_clients = g_ptr_array_new_with_free_func(client_item_free);
    app->pending_ops = 5;

    pa_operation *op;
    op = pa_context_get_server_info(app->pa_ctx, on_pa_server_info, app);
    if (op) pa_operation_unref(op); else commit_refresh_if_done(app);

    op = pa_context_get_sink_info_list(app->pa_ctx, on_pa_sink_info, app);
    if (op) pa_operation_unref(op); else commit_refresh_if_done(app);

    op = pa_context_get_source_info_list(app->pa_ctx, on_pa_source_info, app);
    if (op) pa_operation_unref(op); else commit_refresh_if_done(app);

    op = pa_context_get_sink_input_info_list(app->pa_ctx, on_pa_sink_input_info, app);
    if (op) pa_operation_unref(op); else commit_refresh_if_done(app);

    op = pa_context_get_client_info_list(app->pa_ctx, on_pa_client_info, app);
    if (op) pa_operation_unref(op); else commit_refresh_if_done(app);

    return G_SOURCE_REMOVE;
}

static void schedule_refresh(MixerApp *app) {
    if (app->refresh_timer_id != 0) return;
    app->refresh_timer_id = g_timeout_add(40, do_refresh_all, app);
}

static void on_pa_subscribe(pa_context *c, pa_subscription_event_type_t t, uint32_t idx, void *userdata) {
    (void)c; (void)idx;
    MixerApp *app = userdata;
    pa_subscription_event_type_t fac = t & PA_SUBSCRIPTION_EVENT_FACILITY_MASK;
    if (fac == PA_SUBSCRIPTION_EVENT_SINK ||
        fac == PA_SUBSCRIPTION_EVENT_SOURCE ||
        fac == PA_SUBSCRIPTION_EVENT_SINK_INPUT ||
        fac == PA_SUBSCRIPTION_EVENT_CLIENT ||
        fac == PA_SUBSCRIPTION_EVENT_SERVER) {
        schedule_refresh(app);
    }
}

static void on_pa_state(pa_context *c, void *userdata) {
    MixerApp *app = userdata;
    if (pa_context_get_state(c) == PA_CONTEXT_READY) {
        pa_context_set_subscribe_callback(c, on_pa_subscribe, app);
        pa_operation *op = pa_context_subscribe(
            c,
            (pa_subscription_mask_t)(
                PA_SUBSCRIPTION_MASK_SINK |
                PA_SUBSCRIPTION_MASK_SOURCE |
                PA_SUBSCRIPTION_MASK_SINK_INPUT |
                PA_SUBSCRIPTION_MASK_CLIENT |
                PA_SUBSCRIPTION_MASK_SERVER),
            NULL,
            NULL);
        if (op) pa_operation_unref(op);
        do_refresh_all(app);
    }
}

/* --- Headless background watcher (--watch) --- */

typedef struct {
    GMainLoop *loop;
    pa_glib_mainloop *pa_ml;
    pa_context *pa_ctx;
    GHashTable *vols;
    char pid_path[128];
} WatchApp;

static bool is_pid_running(const char *pid_path) {
    FILE *f = fopen(pid_path, "r");
    if (!f) return false;
    pid_t pid = 0;
    if (fscanf(f, "%d", &pid) != 1) pid = 0;
    fclose(f);
    if (pid <= 1) return false;

    char comm_path[128];
    snprintf(comm_path, sizeof(comm_path), "/proc/%d/comm", pid);
    FILE *cf = fopen(comm_path, "r");
    if (!cf) return false;
    char comm[64] = {0};
    if (fgets(comm, sizeof(comm), cf)) {
        comm[strcspn(comm, "\r\n")] = '\0';
    }
    fclose(cf);
    return strncmp(comm, "waybar-audio-mi", 15) == 0;
}

static void write_pid_file(const char *pid_path) {
    FILE *f = fopen(pid_path, "w");
    if (f) {
        fprintf(f, "%d\n", (int)getpid());
        fclose(f);
    }
}

static void remove_pid_file(const char *pid_path) {
    FILE *f = fopen(pid_path, "r");
    if (!f) return;
    pid_t pid = 0;
    if (fscanf(f, "%d", &pid) == 1 && pid == getpid()) {
        fclose(f);
        unlink(pid_path);
        return;
    }
    fclose(f);
}

static void on_watch_sink_input(pa_context *c, const pa_sink_input_info *i, int eol, void *userdata) {
    if (eol > 0 || !i) return;
    WatchApp *w = userdata;

    const char *role = pa_proplist_gets(i->proplist, PA_PROP_MEDIA_ROLE);
    if (role && strcmp(role, "event") == 0) return;

    const char *app_name = pa_proplist_gets(i->proplist, PA_PROP_APPLICATION_NAME);
    const char *binary = pa_proplist_gets(i->proplist, PA_PROP_APPLICATION_PROCESS_BINARY);
    if (is_ignored_client(binary, app_name)) return;

    load_saved_vols(w->vols);

    char *app_key = NULL, *disp = NULL;
    normalize_app_identity(binary, app_name ? app_name : (i->name ? i->name : ""), &app_key, &disp);
    SavedVol *sv = g_hash_table_lookup(w->vols, app_key);
    if (sv) {
        int cur_pct = volume_to_pct(&i->volume);
        if (abs(cur_pct - sv->pct) > 1) {
            pa_cvolume vol;
            uint8_t ch = i->volume.channels > 0 ? i->volume.channels : 2;
            pa_cvolume_set(&vol, ch, pct_to_volume(sv->pct));
            pa_operation *op = pa_context_set_sink_input_volume(c, i->index, &vol, NULL, NULL);
            if (op) pa_operation_unref(op);
        }
        if ((i->mute ? 1 : 0) != (sv->mute ? 1 : 0)) {
            pa_operation *op = pa_context_set_sink_input_mute(c, i->index, sv->mute ? 1 : 0, NULL, NULL);
            if (op) pa_operation_unref(op);
        }
    }
    free(app_key);
    free(disp);
}

static void on_watch_subscribe(pa_context *c, pa_subscription_event_type_t t, uint32_t idx, void *userdata) {
    pa_subscription_event_type_t fac = t & PA_SUBSCRIPTION_EVENT_FACILITY_MASK;
    pa_subscription_event_type_t op_type = t & PA_SUBSCRIPTION_EVENT_TYPE_MASK;
    if (fac == PA_SUBSCRIPTION_EVENT_SINK_INPUT && op_type == PA_SUBSCRIPTION_EVENT_NEW) {
        pa_operation *op = pa_context_get_sink_input_info(c, idx, on_watch_sink_input, userdata);
        if (op) pa_operation_unref(op);
    }
}

static void on_watch_state(pa_context *c, void *userdata) {
    WatchApp *w = userdata;
    pa_context_state_t st = pa_context_get_state(c);
    if (st == PA_CONTEXT_READY) {
        pa_context_set_subscribe_callback(c, on_watch_subscribe, w);
        pa_operation *op = pa_context_subscribe(c, PA_SUBSCRIPTION_MASK_SINK_INPUT, NULL, NULL);
        if (op) pa_operation_unref(op);
    } else if (st == PA_CONTEXT_FAILED || st == PA_CONTEXT_TERMINATED) {
        g_main_loop_quit(w->loop);
    }
}

static gboolean on_watch_signal(gpointer data) {
    WatchApp *w = data;
    g_main_loop_quit(w->loop);
    return G_SOURCE_REMOVE;
}

static int run_watch_daemon(void) {
    WatchApp w = {0};
    snprintf(w.pid_path, sizeof(w.pid_path), "/tmp/waybar-audio-mixer-watch-%d.pid", (int)getuid());
    if (is_pid_running(w.pid_path)) {
        return 0;
    }

    write_pid_file(w.pid_path);
    w.vols = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
    w.loop = g_main_loop_new(NULL, FALSE);
    g_unix_signal_add(SIGTERM, on_watch_signal, &w);
    g_unix_signal_add(SIGINT, on_watch_signal, &w);

    w.pa_ml = pa_glib_mainloop_new(NULL);
    w.pa_ctx = pa_context_new(pa_glib_mainloop_get_api(w.pa_ml), "waybar-audio-mixer");
    pa_context_set_state_callback(w.pa_ctx, on_watch_state, &w);
    pa_context_connect(w.pa_ctx, NULL, PA_CONTEXT_NOFLAGS, NULL);

    g_main_loop_run(w.loop);

    if (w.pa_ctx) {
        pa_context_disconnect(w.pa_ctx);
        pa_context_unref(w.pa_ctx);
    }
    if (w.pa_ml) pa_glib_mainloop_free(w.pa_ml);
    g_main_loop_unref(w.loop);
    g_hash_table_unref(w.vols);
    remove_pid_file(w.pid_path);
    return 0;
}

static void ensure_watch_running(const char *self_exe) {
    char wpid[128];
    snprintf(wpid, sizeof(wpid), "/tmp/waybar-audio-mixer-watch-%d.pid", (int)getuid());
    if (is_pid_running(wpid)) return;

    char *argv[] = { (char *)self_exe, "--watch", NULL };
    g_spawn_async(NULL, argv, NULL, G_SPAWN_SEARCH_PATH | G_SPAWN_DO_NOT_REAP_CHILD,
                  NULL, NULL, NULL, NULL);
}

/* --- Window lifecycle --- */

static gboolean on_key_press(GtkWidget *w, GdkEventKey *ev, gpointer data) {
    (void)w; (void)data;
    if (ev->keyval == GDK_KEY_Escape) {
        gtk_main_quit();
        return TRUE;
    }
    return FALSE;
}

static gboolean on_unix_signal(gpointer data) {
    (void)data;
    gtk_main_quit();
    return G_SOURCE_REMOVE;
}

static bool toggle_existing_instance(const char *pid_path) {
    FILE *f = fopen(pid_path, "r");
    if (!f) return false;
    pid_t pid = 0;
    if (fscanf(f, "%d", &pid) != 1) pid = 0;
    fclose(f);
    if (pid <= 1) return false;

    char comm_path[128];
    snprintf(comm_path, sizeof(comm_path), "/proc/%d/comm", pid);
    FILE *cf = fopen(comm_path, "r");
    if (!cf) return false;
    char comm[64] = {0};
    if (fgets(comm, sizeof(comm), cf)) {
        comm[strcspn(comm, "\r\n")] = '\0';
    }
    fclose(cf);

    if (strncmp(comm, "waybar-audio-mi", 15) == 0) {
        if (kill(pid, SIGTERM) == 0) {
            unlink(pid_path);
            return true;
        }
    }
    return false;
}

static const char *CSS_STYLE =
    "* { font-family: 'JetBrainsMono Nerd Font', monospace; font-size: 12px; border-radius: 0; }\n"
    "window { background-color: rgba(24, 27, 30, 0.96); }\n"
    "button { background-image: none; text-shadow: none; -gtk-icon-shadow: none; box-shadow: none; outline: none; }\n"
    ".mixer-root {\n"
    "    background-color: rgba(24, 27, 30, 0.96);\n"
    "    border: 1px solid #52656f;\n"
    "}\n"
    ".tab-bar {\n"
    "    background-color: #1c2024;\n"
    "    border-bottom: 1px solid #2e373d;\n"
    "}\n"
    "button.tab-btn {\n"
    "    background-color: transparent;\n"
    "    color: #9ba5ac;\n"
    "    border: none;\n"
    "    border-bottom: 2px solid transparent;\n"
    "    padding: 8px 10px;\n"
    "    font-size: 11px;\n"
    "}\n"
    "button.tab-btn:hover {\n"
    "    background-color: rgba(82, 101, 111, 0.25);\n"
    "    color: #e6edf2;\n"
    "}\n"
    "button.tab-btn.active {\n"
    "    color: #ffffff;\n"
    "    border-bottom: 2px solid #839ca8;\n"
    "    background-color: rgba(82, 101, 111, 0.22);\n"
    "}\n"
    "button.close-btn {\n"
    "    background-color: transparent;\n"
    "    color: #8c98a0;\n"
    "    border: none;\n"
    "    padding: 6px 10px;\n"
    "    font-size: 13px;\n"
    "}\n"
    "button.close-btn:hover {\n"
    "    background-color: rgba(204, 142, 142, 0.22);\n"
    "    color: #e6edf2;\n"
    "}\n"
    ".tab-body {\n"
    "    padding: 12px 14px 14px 14px;\n"
    "}\n"
    ".sub-title {\n"
    "    color: #7d929d;\n"
    "    font-size: 10px;\n"
    "    font-weight: bold;\n"
    "    margin-top: 8px;\n"
    "    margin-bottom: 4px;\n"
    "}\n"
    ".slider-row {\n"
    "    margin-bottom: 4px;\n"
    "}\n"
    "button.mute-btn {\n"
    "    background-color: #262d32;\n"
    "    color: #d8dee3;\n"
    "    border: 1px solid #3c474f;\n"
    "    min-width: 26px;\n"
    "    min-height: 24px;\n"
    "    padding: 0 4px;\n"
    "    font-weight: bold;\n"
    "}\n"
    "button.mute-btn:hover {\n"
    "    background-color: #36424a;\n"
    "    color: #ffffff;\n"
    "}\n"
    "button.mute-btn.muted {\n"
    "    background-color: rgba(204, 142, 142, 0.22);\n"
    "    color: #cc8e8e;\n"
    "    border-color: #cc8e8e;\n"
    "}\n"
    "scale.vol-scale {\n"
    "    padding: 6px 0;\n"
    "}\n"
    "scale.vol-scale trough {\n"
    "    background-color: #2d353b;\n"
    "    min-height: 4px;\n"
    "    border: none;\n"
    "}\n"
    "scale.vol-scale highlight {\n"
    "    background-color: #839ca8;\n"
    "    min-height: 4px;\n"
    "    border: none;\n"
    "}\n"
    "scale.vol-scale slider {\n"
    "    background-color: #e6edf2;\n"
    "    min-width: 10px;\n"
    "    min-height: 14px;\n"
    "    margin: -5px 0;\n"
    "    border: none;\n"
    "    box-shadow: none;\n"
    "}\n"
    "scale.vol-scale slider:hover {\n"
    "    background-color: #ffffff;\n"
    "}\n"
    ".pct-label {\n"
    "    color: #d8dee3;\n"
    "}\n"
    "button.device-btn {\n"
    "    background-color: transparent;\n"
    "    color: #9ba5ac;\n"
    "    border: none;\n"
    "    border-left: 2px solid transparent;\n"
    "    padding: 6px 8px;\n"
    "    margin: 1px 0;\n"
    "}\n"
    "button.device-btn:hover {\n"
    "    background-color: rgba(82, 101, 111, 0.28);\n"
    "    color: #e6edf2;\n"
    "}\n"
    "button.device-btn.active {\n"
    "    background-color: rgba(82, 101, 111, 0.42);\n"
    "    color: #ffffff;\n"
    "    border-left: 2px solid #839ca8;\n"
    "}\n"
    ".stream-box {\n"
    "    margin-bottom: 8px;\n"
    "}\n"
    ".stream-name {\n"
    "    color: #d8dee3;\n"
    "    font-size: 11px;\n"
    "}\n"
    ".stream-name.app-idle {\n"
    "    color: #85929a;\n"
    "}\n"
    ".empty-label {\n"
    "    color: #67737a;\n"
    "    font-size: 11px;\n"
    "    padding: 8px 0;\n"
    "}\n"
    "scrolledwindow, viewport {\n"
    "    background: transparent;\n"
    "}\n";

static GtkWidget *wrap_tab_body(GtkWidget **out_box) {
    GtkWidget *scroll = gtk_scrolled_window_new(NULL, NULL);
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    gtk_scrolled_window_set_propagate_natural_height(GTK_SCROLLED_WINDOW(scroll), TRUE);
    gtk_scrolled_window_set_max_content_height(GTK_SCROLLED_WINDOW(scroll), 360);

    GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);
    gtk_style_context_add_class(gtk_widget_get_style_context(box), "tab-body");
    gtk_container_add(GTK_CONTAINER(scroll), box);
    *out_box = box;
    return scroll;
}

static GtkWidget *make_tab_button(MixerApp *app, const char *label, const char *tab_name) {
    GtkWidget *btn = gtk_button_new_with_label(label);
    gtk_widget_set_can_focus(btn, FALSE);
    gtk_style_context_add_class(gtk_widget_get_style_context(btn), "tab-btn");
    g_object_set_data(G_OBJECT(btn), "tab-name", (gpointer)tab_name);
    g_signal_connect(btn, "clicked", G_CALLBACK(on_tab_clicked), app);
    return btn;
}

int main(int argc, char **argv) {
    if (argc > 1 && strcmp(argv[1], "--watch") == 0) {
        return run_watch_daemon();
    }

    char pid_path[128];
    snprintf(pid_path, sizeof(pid_path), "/tmp/waybar-audio-mixer-%d.pid", (int)getuid());

    if (toggle_existing_instance(pid_path)) {
        return 0;
    }

    ensure_watch_running(argv[0]);

    gtk_init(&argc, &argv);

    MixerApp app = {0};
    g_app = &app;
    snprintf(app.pid_path, sizeof(app.pid_path), "%s", pid_path);
    snprintf(app.active_tab, sizeof(app.active_tab), "out");
    app.active_sink_idx = PA_INVALID_INDEX;
    app.active_source_idx = PA_INVALID_INDEX;
    app.sinks = g_ptr_array_new_with_free_func(device_item_free);
    app.sources = g_ptr_array_new_with_free_func(device_item_free);
    app.streams = g_ptr_array_new_with_free_func(stream_item_free);
    app.clients = g_ptr_array_new_with_free_func(client_item_free);
    app.app_groups = g_ptr_array_new_with_free_func(app_group_free);
    app.app_widgets = g_ptr_array_new_with_free_func(app_widgets_free);
    app.saved_vols = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
    app.wp_vols = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
    load_saved_vols(app.saved_vols);
    load_wireplumber_vols(app.wp_vols);

    write_pid_file(app.pid_path);
    g_unix_signal_add(SIGTERM, on_unix_signal, NULL);
    g_unix_signal_add(SIGINT, on_unix_signal, NULL);

    GtkCssProvider *css = gtk_css_provider_new();
    gtk_css_provider_load_from_data(css, CSS_STYLE, -1, NULL);
    gtk_style_context_add_provider_for_screen(
        gdk_screen_get_default(),
        GTK_STYLE_PROVIDER(css),
        GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
    g_object_unref(css);

    app.win = gtk_window_new(GTK_WINDOW_TOPLEVEL);
    gtk_window_set_resizable(GTK_WINDOW(app.win), FALSE);
    gtk_widget_set_size_request(app.win, 360, -1);

    gtk_layer_init_for_window(GTK_WINDOW(app.win));
    gtk_layer_set_layer(GTK_WINDOW(app.win), GTK_LAYER_SHELL_LAYER_TOP);
    gtk_layer_set_namespace(GTK_WINDOW(app.win), "waybar-audio-mixer");
    gtk_layer_set_anchor(GTK_WINDOW(app.win), GTK_LAYER_SHELL_EDGE_TOP, TRUE);
    gtk_layer_set_anchor(GTK_WINDOW(app.win), GTK_LAYER_SHELL_EDGE_RIGHT, TRUE);
    gtk_layer_set_margin(GTK_WINDOW(app.win), GTK_LAYER_SHELL_EDGE_TOP, 6);
    gtk_layer_set_margin(GTK_WINDOW(app.win), GTK_LAYER_SHELL_EDGE_RIGHT, 12);
    gtk_layer_set_exclusive_zone(GTK_WINDOW(app.win), 0);
    gtk_layer_set_keyboard_mode(GTK_WINDOW(app.win), GTK_LAYER_SHELL_KEYBOARD_MODE_ON_DEMAND);

    gtk_widget_add_events(app.win, GDK_KEY_PRESS_MASK);
    g_signal_connect(app.win, "destroy", G_CALLBACK(gtk_main_quit), NULL);
    g_signal_connect(app.win, "key-press-event", G_CALLBACK(on_key_press), &app);

    GtkWidget *root = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_style_context_add_class(gtk_widget_get_style_context(root), "mixer-root");

    /* Header tab bar */
    GtkWidget *tabs = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    gtk_style_context_add_class(gtk_widget_get_style_context(tabs), "tab-bar");

    app.tab_out_btn = make_tab_button(&app, "Выход", "out");
    app.tab_apps_btn = make_tab_button(&app, "Приложения", "apps");
    app.tab_mic_btn = make_tab_button(&app, "Микрофон", "mic");

    GtkWidget *close_btn = gtk_button_new_with_label("×");
    gtk_widget_set_can_focus(close_btn, FALSE);
    gtk_style_context_add_class(gtk_widget_get_style_context(close_btn), "close-btn");
    g_signal_connect(close_btn, "clicked", G_CALLBACK(on_close_clicked), &app);

    gtk_box_pack_start(GTK_BOX(tabs), app.tab_out_btn, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(tabs), app.tab_apps_btn, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(tabs), app.tab_mic_btn, FALSE, FALSE, 0);
    gtk_box_pack_end(GTK_BOX(tabs), close_btn, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(root), tabs, FALSE, FALSE, 0);

    /* Stack with 3 pages */
    app.stack = gtk_stack_new();
    gtk_stack_set_homogeneous(GTK_STACK(app.stack), FALSE);
    gtk_stack_set_transition_type(GTK_STACK(app.stack), GTK_STACK_TRANSITION_TYPE_NONE);

    gtk_stack_add_named(GTK_STACK(app.stack), wrap_tab_body(&app.out_box), "out");
    gtk_stack_add_named(GTK_STACK(app.stack), wrap_tab_body(&app.apps_box), "apps");
    gtk_stack_add_named(GTK_STACK(app.stack), wrap_tab_body(&app.mic_box), "mic");

    gtk_box_pack_start(GTK_BOX(root), app.stack, TRUE, TRUE, 0);
    gtk_container_add(GTK_CONTAINER(app.win), root);

    app.pa_ml = pa_glib_mainloop_new(NULL);
    app.pa_ctx = pa_context_new(pa_glib_mainloop_get_api(app.pa_ml), "waybar-audio-mixer");
    pa_context_set_state_callback(app.pa_ctx, on_pa_state, &app);
    pa_context_connect(app.pa_ctx, NULL, PA_CONTEXT_NOFLAGS, NULL);

    gtk_widget_show_all(app.win);
    set_active_tab(&app, "out");
    gtk_main();

    if (app.save_timer_id) {
        g_source_remove(app.save_timer_id);
        save_saved_vols(app.saved_vols);
    }
    if (app.refresh_timer_id) g_source_remove(app.refresh_timer_id);
    if (app.pa_ctx) {
        pa_context_disconnect(app.pa_ctx);
        pa_context_unref(app.pa_ctx);
    }
    if (app.pa_ml) pa_glib_mainloop_free(app.pa_ml);

    g_ptr_array_unref(app.sinks);
    g_ptr_array_unref(app.sources);
    g_ptr_array_unref(app.streams);
    g_ptr_array_unref(app.clients);
    g_ptr_array_unref(app.app_groups);
    g_ptr_array_unref(app.app_widgets);
    g_hash_table_unref(app.saved_vols);
    g_hash_table_unref(app.wp_vols);
    if (app.next_sinks) g_ptr_array_unref(app.next_sinks);
    if (app.next_sources) g_ptr_array_unref(app.next_sources);
    if (app.next_streams) g_ptr_array_unref(app.next_streams);
    if (app.next_clients) g_ptr_array_unref(app.next_clients);
    free(app.default_sink_name);
    free(app.default_source_name);
    g_free(app.last_structure_sig);

    remove_pid_file(app.pid_path);
    return 0;
}
