/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * stackfolder — a GTK4 file manager with vertical tabs, a sibling of stackterm.
 *
 * Locations are icons in a narrow strip on the left: home, the file system
 * root and mounted media to start with; more can be added and tabs can be
 * parked at the bottom. Double-clicking a folder opens a folder bar: a narrow
 * column with that folder highlighted among its siblings. At most three bars
 * are visible; older ones slide out to the left and come back on Up.
 * Files can be copied, moved, renamed and deleted, with the right-click
 * menu, the usual keys or drag and drop.
 */
#include <gtk/gtk.h>
#include <gtksourceview/gtksource.h>
#include <math.h>
#include <string.h>
#include <sys/stat.h>

#define APP_ID "nl.davekok.StackFolder"
#ifndef VERSION
#define VERSION "0.1.0"   /* normally set by the Makefile */
#endif
#define FRAME_COLOR "#353535"  /* labwc theme's window.active.title.bg.color */
#define MAX_BARS 3
#define BAR_WIDTH_DEFAULT 200
#define BAR_WIDTH_MIN 110
#define BAR_WIDTH_MAX 480
#define DETAILS_WIDTH_DEFAULT 320
#define DETAILS_WIDTH_MIN 220
#define DETAILS_WIDTH_MAX 1000
#define COL_WIDTH_MIN 40
#define COL_WIDTH_MAX 600
#define TEXT_PREVIEW_BYTES (16 * 1024)
#define HEX_PREVIEW_BYTES (8 * 1024)
#define SVG_PREVIEW_SIZE 2048  /* longest side vector images are drawn at */
#define IMAGE_PREVIEW_MAX (64 * 1024 * 1024)

#define LIST_ATTRS "standard::name,standard::display-name,standard::type," \
                   "standard::icon,standard::content-type,standard::size," \
                   "standard::is-hidden,standard::is-symlink,time::modified"
#define BAR_ATTRS  "standard::name,standard::display-name,standard::type," \
                   "standard::is-hidden,standard::is-symlink"
#define DETAIL_ATTRS "standard::*,time::*,unix::mode,owner::user,owner::group," \
                     "thumbnail::*,access::*"

typedef struct _SfWindow SfWindow;

typedef enum { TAB_EMPTY, TAB_HOME, TAB_ROOT, TAB_MEDIA, TAB_FOLDER } TabKind;

/*
 * A tab is shared by its sidebar row and its page, and either may be
 * destroyed first (closing the window tears the widgets down in whatever
 * order GTK likes). Each holds one reference, as do pending async jobs;
 * when the row or page goes away it clears its pointer here, so handlers can
 * tell the tab is half gone.
 */
typedef struct {
    SfWindow    *win;
    TabKind      kind;
    GFile       *root;        /* where the tab starts; NULL while empty */
    char        *name;
    GMount      *mount;       /* media tabs */
    GPtrArray   *trail;       /* GFile*: folders opened from root, one bar each */
    GFile       *pending_select; /* select this file once the list has it */

    GtkWidget   *row;         /* NULL once the row is finalized */
    GtkWidget   *page;        /* NULL once the page is finalized */
    GtkWidget   *icon;        /* the tab's icon in the sidebar */
    GtkWidget   *page_stack;  /* "empty" or "browse" */
    GtkWidget   *browse;      /* bars | list | details; parent of the menu */
    GtkWidget   *menu;        /* right-click menu of the file list */
    GtkWidget   *details;     /* the details pane (its width is shared) */
    GtkWidget   *bars_box;
    GPtrArray   *bars;        /* GtkWidget* (owned refs) with an SfBar attached */

    GtkDirectoryList   *dirlist;
    GtkFilter          *filter;
    GListModel         *sorted;
    GtkMultiSelection  *selection;
    GtkColumnView      *view;
    GtkWidget          *list_area; /* the view's scroller: clicks and drops land here */
    GtkColumnViewColumn *cols[4];  /* name, type, size, modified */
    GtkWidget   *grips[3];    /* resize grips at the left of type, size, modified */
    int          list_width;
    GtkWidget   *list_status;

    GtkWidget   *preview;     /* box holding the preview */
    GtkWidget   *detail_name;
    GtkWidget   *detail_grid;
    GCancellable *detail_cancel;
} SfTab;

/* A folder bar: the folders in dir, with sel highlighted. */
typedef struct {
    SfTab       *tab;         /* borrowed: the tab outlives its bars */
    GFile       *dir;         /* NULL: sel is a file system root, shown alone */
    GFile       *sel;
    GtkWidget   *widget;
    GtkWidget   *scroller;
    GtkListBox  *list;
    GtkDirectoryList *dl;
    GtkFilter   *filter;
    GListModel  *model;
    guint        tick;
    int          tries;
    gboolean     force_center;
} SfBar;

struct _SfWindow {
    GtkApplication *app;
    GtkWindow      *window;
    GtkWidget      *sidebar;
    GtkWidget      *title_pad; /* holds Back, kept as wide as the sidebar */
    GtkWidget      *up;
    GtkWidget      *titlebar;  /* ours, at the top of the window's content */
    GtkWidget      *wbuttons;  /* minimize, maximize, close: hidden in full screen */
    GtkWidget      *path_stack;/* "show" (label) or "edit" (text) */
    GtkWidget      *path_label;
    GtkWidget      *path_text;
    gboolean        editing;
    guint           error_id;
    GFilenameCompleter *completer;
    GtkWidget      *max_glyph; /* maximize button glyph, redrawn on (un)maximize */
    GtkListBox     *list;      /* tabs, top of the sidebar */
    GtkListBox     *parked;    /* tabs parked at the bottom of the sidebar */
    SfTab          *current;   /* selected tab (borrowed; NULL once it closes) */
    gboolean        moving;    /* a row is being moved between or within the lists */
    gboolean        dying;     /* the window is being torn down */
    GtkWidget      *sidebar_area; /* overlay over the sidebar's contents; takes drops */
    GtkWidget      *drop_line; /* shows where a dragged tab will land */
    GtkWidget      *add;       /* the + button */
    GtkStack       *stack;
    GtkWidget      *menu;      /* right-click popover */
    SfTab          *menu_tab;  /* tab the popover is for (borrowed) */
    GtkWidget      *menu_top, *menu_up, *menu_down, *menu_bottom, *menu_park,
                   *menu_unmount, *menu_close, *menu_sep1, *menu_sep2;
    guint32         middle_time; /* time of the last middle-click a tab handled */
    gint64          state_changed_at; /* last full screen / maximized switch */
    GtkWidget      *hint_owner;/* widget whose hint shows on the right (compared only) */
    GtkWidget      *hint_label;
    GVolumeMonitor *monitor;
    int             drag_width;/* width being resized when a drag began */
    double          drag_x0;   /* pointer x (window coordinates) when it began */
    GSimpleActionGroup *actions;
    GList          *jobs;      /* running file operations (Job*) */
    GtkWidget      *jobs_box;  /* their progress strips */
    GtkWidget      *drop_hl;   /* row highlighted as a drop target (weak) */
    SfTab          *spring_tab;/* tab a drag hovers, switched to after a moment */
    guint           spring_id;
};

static SfWindow *window_new(GtkApplication *app);
static GdkContentProvider *on_drag_prepare(GtkDragSource *src, double x, double y, SfTab *tab);
static void on_drag_begin(GtkDragSource *src, GdkDrag *drag, SfTab *tab);
static void tab_refresh(SfTab *tab, GFile *select);
static void update_title(SfWindow *st);
static void details_update(SfTab *tab);
static void path_edit_start(SfWindow *st);
static void path_edit_end(SfWindow *st);
static void bars_apply_width(SfWindow *st);
static void details_apply_width(SfWindow *st);
static void cols_apply(SfWindow *st);
static SfTab *tab_new(SfWindow *st, TabKind kind, GFile *root, const char *name,
                      GMount *mount, gboolean at_end);
static gboolean tab_can_up(SfTab *tab);
static void bar_add_dnd(SfBar *bar);
static void actions_update(SfWindow *st);
static void list_try_select(SfTab *tab);
static void tab_apply_sort(SfTab *tab);
static void tab_reinsert(SfTab *tab, GtkListBox *box, int pos);

/* ------------------------------------------------------------------ */
/* Settings                                                           */

static int  bar_width = BAR_WIDTH_DEFAULT;
static int  details_width = DETAILS_WIDTH_DEFAULT;
static int  col_width[4] = { 0, 170, 90, 150 };  /* name takes the rest */
static gboolean show_hidden = FALSE;
static const char *sort_keys[4] = { "name", "type", "size", "modified" };
static int  sort_column = 0;
static gboolean sort_desc = FALSE;

static char *settings_path(void)
{
    return g_build_filename(g_get_user_config_dir(), "stackfolder", "settings.ini", NULL);
}

static void settings_load(void)
{
    char *path = settings_path();
    GKeyFile *kf = g_key_file_new();
    if (g_key_file_load_from_file(kf, path, G_KEY_FILE_NONE, NULL)) {
        GError *err = NULL;
        int w = g_key_file_get_integer(kf, "view", "bar-width", &err);
        if (!err)
            bar_width = CLAMP(w, BAR_WIDTH_MIN, BAR_WIDTH_MAX);
        g_clear_error(&err);
        gboolean h = g_key_file_get_boolean(kf, "view", "show-hidden", &err);
        if (!err)
            show_hidden = h;
        g_clear_error(&err);
        w = g_key_file_get_integer(kf, "view", "details-width", &err);
        if (!err)
            details_width = CLAMP(w, DETAILS_WIDTH_MIN, DETAILS_WIDTH_MAX);
        g_clear_error(&err);
        gsize n = 0;
        int *cw = g_key_file_get_integer_list(kf, "view", "column-widths", &n, NULL);
        for (gsize i = 0; cw && i < n && i < 3; i++)
            col_width[i + 1] = CLAMP(cw[i], COL_WIDTH_MIN, COL_WIDTH_MAX);
        g_free(cw);
        char *sort = g_key_file_get_string(kf, "view", "sort", NULL);
        for (int i = 0; sort && i < 4; i++)
            if (g_str_equal(sort, sort_keys[i]))
                sort_column = i;
        g_free(sort);
        sort_desc = g_key_file_get_boolean(kf, "view", "sort-descending", NULL);
    }
    g_key_file_unref(kf);
    g_free(path);
}

static void settings_save(void)
{
    char *path = settings_path();
    char *dir = g_path_get_dirname(path);
    g_mkdir_with_parents(dir, 0700);
    GKeyFile *kf = g_key_file_new();
    g_key_file_load_from_file(kf, path, G_KEY_FILE_KEEP_COMMENTS, NULL);
    g_key_file_set_integer(kf, "view", "bar-width", bar_width);
    g_key_file_set_boolean(kf, "view", "show-hidden", show_hidden);
    g_key_file_set_integer(kf, "view", "details-width", details_width);
    g_key_file_set_integer_list(kf, "view", "column-widths", col_width + 1, 3);
    g_key_file_set_string(kf, "view", "sort", sort_keys[sort_column]);
    g_key_file_set_boolean(kf, "view", "sort-descending", sort_desc);
    g_key_file_save_to_file(kf, path, NULL);
    g_key_file_unref(kf);
    g_free(dir);
    g_free(path);
}

/* ------------------------------------------------------------------ */
/* Icons                                                              */

/*
 * Sidebar and title bar icons come from Adwaita when it is installed: it has
 * the flat "-symbolic" icons, which GTK tints with the CSS text colour.
 * File icons in the list use the desktop's own theme.
 */
static GtkIconTheme *icon_theme(void)
{
    static GtkIconTheme *theme;
    if (!theme) {
        theme = gtk_icon_theme_new();
        gtk_icon_theme_set_theme_name(theme, "Adwaita");
    }
    return theme;
}

/* Loads an icon at the image's pixel size (a paintable ignores pixel-size). */
static void set_icon(GtkWidget *image, const char *name)
{
    GtkIconTheme *theme = icon_theme();
    int size = gtk_image_get_pixel_size(GTK_IMAGE(image));
    if (!gtk_icon_theme_has_icon(theme, name)) {
        gtk_image_set_from_icon_name(GTK_IMAGE(image), name);
        return;
    }
    /* scale 2 keeps icons sharp on fractionally scaled outputs */
    GtkIconPaintable *icon = gtk_icon_theme_lookup_icon(
        theme, name, NULL, size > 0 ? size : 18, 2, GTK_TEXT_DIR_NONE, 0);
    gtk_image_set_from_paintable(GTK_IMAGE(image), GDK_PAINTABLE(icon));
    g_object_unref(icon);
}

/*
 * Folders get the app icon's red folder, not the theme's: a flat shape drawn
 * from SVG at twice the size, for fractionally scaled outputs, and kept.
 */
#define FOLDER_RED "#ff4f4f"
static GdkPaintable *folder_paintable(int size)
{
    static GHashTable *cache;
    if (!cache)
        cache = g_hash_table_new_full(NULL, NULL, NULL, g_object_unref);
    GdkPaintable *p = g_hash_table_lookup(cache, GINT_TO_POINTER(size));
    if (p)
        return p;
    static const char svg[] =
        "<svg xmlns='http://www.w3.org/2000/svg' width='16' height='16' viewBox='0 0 16 16'>"
        "<path fill='" FOLDER_RED "' d='M1.5 3.6a1.1 1.1 0 0 1 1.1-1.1h3.5l1.6 1.8h5.7"
        "a1.1 1.1 0 0 1 1.1 1.1v7.2a1.1 1.1 0 0 1-1.1 1.1H2.6a1.1 1.1 0 0 1-1.1-1.1z'/></svg>";
    GInputStream *in = g_memory_input_stream_new_from_data(svg, sizeof svg - 1, NULL);
    GdkPixbuf *pb = gdk_pixbuf_new_from_stream_at_scale(in, size * 2, size * 2, TRUE, NULL, NULL);
    g_object_unref(in);
    if (!pb)
        return NULL;
G_GNUC_BEGIN_IGNORE_DEPRECATIONS
    p = GDK_PAINTABLE(gdk_texture_new_for_pixbuf(pb));
G_GNUC_END_IGNORE_DEPRECATIONS
    g_object_unref(pb);
    g_hash_table_insert(cache, GINT_TO_POINTER(size), p);
    return p;
}

/* A file's icon in an image: the red folder for folders, else the theme's. */
static void set_file_icon(GtkWidget *image, GFileInfo *info, int size)
{
    GdkPaintable *folder = g_file_info_get_file_type(info) == G_FILE_TYPE_DIRECTORY
        ? folder_paintable(size) : NULL;
    GIcon *icon = g_file_info_get_icon(info);
    if (folder)
        gtk_image_set_from_paintable(GTK_IMAGE(image), folder);
    else if (icon)
        gtk_image_set_from_gicon(GTK_IMAGE(image), icon);
    else
        gtk_image_clear(GTK_IMAGE(image));
}

static void set_gicon(GtkWidget *image, GIcon *gicon)
{
    int size = gtk_image_get_pixel_size(GTK_IMAGE(image));
    GtkIconPaintable *icon = gtk_icon_theme_lookup_by_gicon(
        icon_theme(), gicon, size > 0 ? size : 18, 2, GTK_TEXT_DIR_NONE, 0);
    gtk_image_set_from_paintable(GTK_IMAGE(image), GDK_PAINTABLE(icon));
    g_object_unref(icon);
}

static GtkWidget *icon_new(const char *name, int size)
{
    GtkWidget *image = gtk_image_new();
    gtk_image_set_pixel_size(GTK_IMAGE(image), size);
    set_icon(image, name);
    return image;
}

/* ------------------------------------------------------------------ */
/* Small helpers                                                      */

static GFile *info_file(GFileInfo *info)
{
    return G_FILE(g_file_info_get_attribute_object(info, "standard::file"));
}

static gboolean files_equal(GFile *a, GFile *b)
{
    return a == b || (a && b && g_file_equal(a, b));
}

/* A directory, or a symbolic link to one (checked once, then remembered). */
static gboolean info_is_dir(GFileInfo *info)
{
    GFileType type = g_file_info_get_file_type(info);
    if (type == G_FILE_TYPE_DIRECTORY || type == G_FILE_TYPE_MOUNTABLE)
        return TRUE;
    if (type != G_FILE_TYPE_SYMBOLIC_LINK)
        return FALSE;
    gpointer cached = g_object_get_data(G_OBJECT(info), "sf-is-dir");
    if (cached)
        return GPOINTER_TO_INT(cached) == 2;
    GFile *file = info_file(info);
    gboolean dir = file &&
        g_file_query_file_type(file, G_FILE_QUERY_INFO_NONE, NULL) == G_FILE_TYPE_DIRECTORY;
    g_object_set_data(G_OBJECT(info), "sf-is-dir", GINT_TO_POINTER(dir ? 2 : 1));
    return dir;
}

static gboolean info_hidden(GFileInfo *info)
{
    return g_file_info_get_is_hidden(info) ||
           g_str_has_prefix(g_file_info_get_name(info), ".");
}

/* Collation key for natural, case-insensitive name order (cached on the info). */
static const char *info_key(GFileInfo *info)
{
    const char *key = g_object_get_data(G_OBJECT(info), "sf-key");
    if (!key) {
        char *k = g_utf8_collate_key_for_filename(g_file_info_get_display_name(info), -1);
        g_object_set_data_full(G_OBJECT(info), "sf-key", k, g_free);
        key = k;
    }
    return key;
}

static double gesture_root_x(GtkGesture *g)
{
    double x, y;
    GtkWidget *w = gtk_event_controller_get_widget(GTK_EVENT_CONTROLLER(g));
    if (!gtk_gesture_get_point(g, gtk_gesture_get_last_updated_sequence(g), &x, &y))
        return 0;
    graphene_point_t out;
    if (!gtk_widget_compute_point(w, GTK_WIDGET(gtk_widget_get_root(w)),
                                  &GRAPHENE_POINT_INIT((float)x, (float)y), &out))
        return x;
    return out.x;
}

/*
 * A box that places its one child at its natural height with the child's
 * middle 40% of the way down, rather than in the exact centre, which looks
 * low. When the child doesn't fit it simply fills the box.
 */
#define BIAS_FRACTION 0.4

static void bias_measure(GtkWidget *w, GtkOrientation o, int for_size,
                         int *min, int *nat, int *min_base, int *nat_base)
{
    GtkWidget *c = gtk_widget_get_first_child(w);
    *min = *nat = 0;
    *min_base = *nat_base = -1;
    if (c && gtk_widget_should_layout(c))
        gtk_widget_measure(c, o, for_size, min, nat, NULL, NULL);
}

static void bias_allocate(GtkWidget *w, int width, int height, int baseline)
{
    (void)baseline;
    GtkWidget *c = gtk_widget_get_first_child(w);
    if (!c || !gtk_widget_should_layout(c))
        return;
    int cmin, cnat;
    gtk_widget_measure(c, GTK_ORIENTATION_VERTICAL, width, &cmin, &cnat, NULL, NULL);
    int h = MAX(cmin, MIN(cnat, height));
    int y = CLAMP((int)(height * BIAS_FRACTION - h / 2.0), 0, MAX(0, height - h));
    gtk_widget_size_allocate(c, &(GtkAllocation){ 0, y, width, h }, -1);
}

static GtkWidget *bias_box_new(GtkWidget *child)
{
    GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_widget_set_layout_manager(box, gtk_custom_layout_new(NULL, bias_measure, bias_allocate));
    gtk_box_append(GTK_BOX(box), child);
    return box;
}

static GtkOrdering ordering(int c)
{
    return c < 0 ? GTK_ORDERING_SMALLER : c > 0 ? GTK_ORDERING_LARGER : GTK_ORDERING_EQUAL;
}

/* The path as the title bar shows it: "~" for home, URIs for remote files. */
static char *display_path(GFile *file)
{
    char *path = g_file_get_path(file);
    if (!path)
        return g_file_get_parse_name(file);
    const char *home = g_get_home_dir();
    size_t n = strlen(home);
    if (strncmp(path, home, n) == 0 && (path[n] == '\0' || path[n] == '/')) {
        char *s = g_strconcat("~", path + n, NULL);
        g_free(path);
        return s;
    }
    return path;
}

static char *file_display_name(GFile *file)
{
    char *base = g_file_get_basename(file);
    if (!base || g_str_equal(base, "/")) {
        g_free(base);
        return g_file_get_parse_name(file);
    }
    char *name = g_filename_display_name(base);
    g_free(base);
    return name;
}

/* Human description of a content type ("PNG image"), cached. */
static const char *type_description(const char *content_type)
{
    static GHashTable *cache;
    if (!content_type)
        return "";
    if (!cache)
        cache = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
    const char *d = g_hash_table_lookup(cache, content_type);
    if (!d) {
        char *desc = g_content_type_get_description(content_type);
        g_hash_table_insert(cache, g_strdup(content_type), desc);
        d = desc;
    }
    return d;
}

static char *format_list_date(GDateTime *dt)
{
    if (!dt)
        return g_strdup("");
    GDateTime *local = g_date_time_to_local(dt);
    GDateTime *now = g_date_time_new_now_local();
    const char *fmt =
        g_date_time_get_year(local) != g_date_time_get_year(now) ? "%-d %b %Y" :
        g_date_time_get_day_of_year(local) == g_date_time_get_day_of_year(now)
            ? "Today %H:%M" : "%-d %b %H:%M";
    char *s = g_date_time_format(local, fmt);
    g_date_time_unref(now);
    g_date_time_unref(local);
    return s;
}

static char *format_full_date(GDateTime *dt)
{
    if (!dt)
        return NULL;
    GDateTime *local = g_date_time_to_local(dt);
    char *s = g_date_time_format(local, "%-d %B %Y, %H:%M:%S");
    g_date_time_unref(local);
    return s;
}

static char *format_mode(guint32 mode)
{
    char s[11];
    s[0] = S_ISDIR(mode) ? 'd' : S_ISLNK(mode) ? 'l' : S_ISCHR(mode) ? 'c' :
           S_ISBLK(mode) ? 'b' : S_ISFIFO(mode) ? 'p' : S_ISSOCK(mode) ? 's' : '-';
    const char *rwx = "rwxrwxrwx";
    for (int i = 0; i < 9; i++)
        s[i + 1] = (mode & (0400 >> i)) ? rwx[i] : '-';
    if (mode & S_ISUID) s[3] = (mode & S_IXUSR) ? 's' : 'S';
    if (mode & S_ISGID) s[6] = (mode & S_IXGRP) ? 's' : 'S';
    if (mode & S_ISVTX) s[9] = (mode & S_IXOTH) ? 't' : 'T';
    s[10] = '\0';
    return g_strdup_printf("%s  (%04o)", s, mode & 07777);
}

/* ------------------------------------------------------------------ */
/* Tab lifetime                                                       */

static void tab_clear(gpointer data)
{
    SfTab *tab = data;
    g_clear_object(&tab->root);
    g_clear_object(&tab->mount);
    g_clear_object(&tab->pending_select);
    g_free(tab->name);
    g_ptr_array_unref(tab->trail);
    g_ptr_array_unref(tab->bars);
    if (tab->detail_cancel) {
        g_cancellable_cancel(tab->detail_cancel);
        g_object_unref(tab->detail_cancel);
    }
}

static SfTab *tab_ref(SfTab *tab)   { return g_rc_box_acquire(tab); }
static void   tab_unref(SfTab *tab) { g_rc_box_release_full(tab, tab_clear); }

static void tab_row_gone(gpointer data)
{
    SfTab *tab = data;
    tab->row = NULL;
    tab_unref(tab);
}

static void tab_page_gone(gpointer data)
{
    SfTab *tab = data;
    tab->page = NULL;
    tab_unref(tab);
}

/* A tab is live while its row is still in the sidebar and its page exists. */
static gboolean tab_live(SfTab *tab)
{
    return tab && tab->row && tab->page && gtk_widget_get_parent(tab->row) &&
           !tab->win->dying;
}

static SfTab *tab_from_row(GtkListBoxRow *row)
{
    return row ? g_object_get_data(G_OBJECT(row), "sf-tab") : NULL;
}

static SfTab *current_tab(SfWindow *st)
{
    return tab_live(st->current) ? st->current : NULL;
}

static int box_count(GtkListBox *box)
{
    int n = 0;
    while (gtk_list_box_get_row_at_index(box, n))
        n++;
    return n;
}

static int tab_count(SfWindow *st)
{
    return box_count(st->list) + box_count(st->parked);
}

/* The list a tab's row is in: the tabs at the top or the parked ones. */
static GtkListBox *tab_box(SfTab *tab)
{
    return GTK_LIST_BOX(gtk_widget_get_parent(tab->row));
}

/* Tabs are numbered top to bottom: the top list, then the parked tabs. */
static SfTab *tab_at(SfWindow *st, int idx)
{
    int top = box_count(st->list);
    return idx < top ? tab_from_row(gtk_list_box_get_row_at_index(st->list, idx))
                     : tab_from_row(gtk_list_box_get_row_at_index(st->parked, idx - top));
}

static int tab_index(SfTab *tab)
{
    SfWindow *st = tab->win;
    GtkListBox *box = tab_box(tab);
    int idx = gtk_list_box_row_get_index(GTK_LIST_BOX_ROW(tab->row));
    return box == st->parked ? box_count(st->list) + idx : idx;
}

/* Home and the file system root stay at the top: not moved, parked or closed. */
static gboolean tab_pinned(SfTab *tab)
{
    return tab->kind == TAB_HOME || tab->kind == TAB_ROOT;
}

static int pinned_count(SfWindow *st)
{
    int n = 0;
    SfTab *t;
    while ((t = tab_from_row(gtk_list_box_get_row_at_index(st->list, n))) && tab_pinned(t))
        n++;
    return n;
}

static void select_tab(SfTab *tab)
{
    if (tab_live(tab))
        gtk_list_box_select_row(tab_box(tab), GTK_LIST_BOX_ROW(tab->row));
}

/* The folder the tab shows: the last one opened, else where it started. */
static GFile *tab_dir(SfTab *tab)
{
    return tab->trail->len ? g_ptr_array_index(tab->trail, tab->trail->len - 1) : tab->root;
}

static GPtrArray *files_array(void)
{
    return g_ptr_array_new_with_free_func(g_object_unref);
}

static GPtrArray *trail_copy(GPtrArray *trail)
{
    GPtrArray *copy = files_array();
    for (guint i = 0; i < trail->len; i++)
        g_ptr_array_add(copy, g_object_ref(g_ptr_array_index(trail, i)));
    return copy;
}

/* ------------------------------------------------------------------ */
/* Title bar hints                                                    */

/*
 * No popups: hovering a tab icon, a button or a shortened folder name shows
 * what it is on the right of the title bar, next to the app name. The left
 * side always shows the path.
 */

static void hint_show(SfWindow *st, GtkWidget *owner, const char *text)
{
    st->hint_owner = owner;
    gtk_label_set_text(GTK_LABEL(st->hint_label), text);
    gtk_widget_set_visible(st->hint_label, TRUE);
}

static void hint_hide(SfWindow *st, GtkWidget *owner)
{
    if (st->hint_owner != owner)
        return;
    st->hint_owner = NULL;
    gtk_widget_set_visible(st->hint_label, FALSE);
}

static void on_hint_enter(GtkEventControllerMotion *c, double x, double y, SfWindow *st)
{
    (void)x; (void)y;
    GtkWidget *w = gtk_event_controller_get_widget(GTK_EVENT_CONTROLLER(c));
    const char *text = g_object_get_data(G_OBJECT(w), "sf-hint");
    if (text && gtk_widget_get_sensitive(w))
        hint_show(st, w, text);
}

static void on_hint_leave(GtkEventControllerMotion *c, SfWindow *st)
{
    hint_hide(st, gtk_event_controller_get_widget(GTK_EVENT_CONTROLLER(c)));
}

/* text must be a string that lives as long as the widget (a literal) */
static void hint_attach(SfWindow *st, GtkWidget *widget, const char *text)
{
    g_object_set_data(G_OBJECT(widget), "sf-hint", (gpointer)text);
    GtkEventController *motion = gtk_event_controller_motion_new();
    g_signal_connect(motion, "enter", G_CALLBACK(on_hint_enter), st);
    g_signal_connect(motion, "leave", G_CALLBACK(on_hint_leave), st);
    gtk_widget_add_controller(widget, motion);
}

static void on_tab_enter(GtkEventControllerMotion *c, double x, double y, SfTab *tab)
{
    (void)c; (void)x; (void)y;
    if (!tab_live(tab))
        return;
    char *text;
    if (tab->root) {
        char *path = display_path(tab_dir(tab));
        text = g_strdup_printf("%s — %s", tab->name, path);
        g_free(path);
    } else {
        text = g_strdup("New tab");
    }
    hint_show(tab->win, tab->row, text);
    g_free(text);
}

static void on_tab_leave(GtkEventControllerMotion *c, SfTab *tab)
{
    (void)c;
    hint_hide(tab->win, tab->row);
}

/* ------------------------------------------------------------------ */
/* Updating the title bar                                             */

static void update_title(SfWindow *st)
{
    SfTab *tab = current_tab(st);
    gboolean placeholder = !tab || !tab->root;
    char *path = placeholder ? NULL : display_path(tab_dir(tab));
    char *name = placeholder ? NULL : file_display_name(tab_dir(tab));

    if (name) {
        char *title = g_strdup_printf("%s — StackFolder", name);
        gtk_window_set_title(st->window, title);
        g_free(title);
    } else {
        gtk_window_set_title(st->window, "StackFolder");
    }
    gtk_label_set_text(GTK_LABEL(st->path_label),
                       placeholder ? "Type a location…" : path);
    if (placeholder)
        gtk_widget_add_css_class(st->path_label, "sf-placeholder");
    else
        gtk_widget_remove_css_class(st->path_label, "sf-placeholder");
    gtk_widget_set_sensitive(st->up, tab && tab_can_up(tab));
    if (!gtk_widget_get_sensitive(st->up))
        hint_hide(st, st->up);
    g_free(path);
    g_free(name);
}

/* ------------------------------------------------------------------ */
/* Folder bars                                                        */

/*
 * Each bar lists the folders in one directory, the opened one highlighted.
 * It is centred on that folder when the bar appears (and when Back brings a
 * highlight out of view); after that it scrolls freely.
 */

static gboolean bar_filter_func(gpointer item, gpointer data)
{
    (void)data;
    GFileInfo *info = item;
    return info_is_dir(info) && (show_hidden || !info_hidden(info));
}

static int name_compare(gconstpointer a, gconstpointer b, gpointer data)
{
    (void)data;
    return ordering(strcmp(info_key((GFileInfo *)a), info_key((GFileInfo *)b)));
}

static int bar_find(SfBar *bar)
{
    guint n = g_list_model_get_n_items(bar->model);
    for (guint i = 0; i < n; i++) {
        GFileInfo *info = g_list_model_get_item(bar->model, i);
        gboolean hit = files_equal(info_file(info), bar->sel);
        g_object_unref(info);
        if (hit)
            return (int)i;
    }
    return -1;
}

/* Centre the highlighted row once the bar has its size; with force FALSE
 * only when it is out of view. */
static gboolean bar_center_tick(GtkWidget *widget, GdkFrameClock *clock, gpointer data)
{
    (void)widget; (void)clock;
    SfBar *bar = data;
    GtkListBoxRow *row = gtk_list_box_get_selected_row(bar->list);
    GtkAdjustment *adj = gtk_scrolled_window_get_vadjustment(GTK_SCROLLED_WINDOW(bar->scroller));
    double page = gtk_adjustment_get_page_size(adj);
    graphene_rect_t b;
    if (!row || page <= 1 ||
        !gtk_widget_compute_bounds(GTK_WIDGET(row), GTK_WIDGET(bar->list), &b) ||
        b.size.height <= 0 || gtk_adjustment_get_upper(adj) < b.origin.y + b.size.height) {
        if (++bar->tries < 30)
            return G_SOURCE_CONTINUE;  /* not laid out yet */
        bar->tick = 0;
        return G_SOURCE_REMOVE;
    }
    double value = gtk_adjustment_get_value(adj);
    gboolean visible = b.origin.y >= value && b.origin.y + b.size.height <= value + page;
    if (bar->force_center || !visible)
        gtk_adjustment_set_value(adj, b.origin.y + b.size.height / 2 - page / 2);
    bar->tick = 0;
    return G_SOURCE_REMOVE;
}

static void bar_center(SfBar *bar, gboolean force)
{
    bar->force_center = bar->force_center || force;
    bar->tries = 0;
    if (!bar->tick)
        bar->tick = gtk_widget_add_tick_callback(bar->scroller, bar_center_tick, bar, NULL);
}

static void bar_highlight(SfBar *bar, gboolean center, gboolean force)
{
    if (bar->dl && gtk_directory_list_is_loading(bar->dl))
        return;  /* done when loading finishes */
    int idx = bar_find(bar);
    GtkListBoxRow *row = idx >= 0 ? gtk_list_box_get_row_at_index(bar->list, idx) : NULL;
    if (row)
        gtk_list_box_select_row(bar->list, row);
    else
        gtk_list_box_unselect_all(bar->list);
    if (row && center)
        bar_center(bar, force);
}

static void on_bar_loading(GtkDirectoryList *dl, GParamSpec *pspec, SfBar *bar)
{
    (void)dl; (void)pspec;
    if (!gtk_directory_list_is_loading(bar->dl))
        bar_highlight(bar, TRUE, bar->force_center);
}

static void on_bar_items_changed(GListModel *model, guint pos, guint removed,
                                 guint added, SfBar *bar)
{
    (void)model; (void)pos; (void)removed; (void)added;
    if (!bar->dl || !gtk_directory_list_is_loading(bar->dl))
        bar_highlight(bar, FALSE, FALSE);  /* rows may have been rebuilt */
}

static void bar_navigate(SfTab *tab, guint index, GFile *file);

static void on_bar_row_activated(GtkListBox *list, GtkListBoxRow *row, SfBar *bar)
{
    (void)list;
    SfTab *tab = bar->tab;
    if (!tab_live(tab))
        return;
    GFileInfo *info = g_list_model_get_item(bar->model, gtk_list_box_row_get_index(row));
    if (!info)
        return;
    guint pos;
    if (g_ptr_array_find(tab->bars, bar->widget, &pos)) {
        guint start = tab->trail->len - tab->bars->len;
        bar_navigate(tab, start + pos, info_file(info));
    }
    g_object_unref(info);
}

/* Hovering a shortened name shows it in full on the right of the title bar. */
static void on_bar_row_enter(GtkEventControllerMotion *c, double x, double y, SfWindow *st)
{
    (void)x; (void)y;
    GtkWidget *row = gtk_event_controller_get_widget(GTK_EVENT_CONTROLLER(c));
    GtkWidget *label = gtk_list_box_row_get_child(GTK_LIST_BOX_ROW(row));
    if (pango_layout_is_ellipsized(gtk_label_get_layout(GTK_LABEL(label))))
        hint_show(st, row, gtk_label_get_text(GTK_LABEL(label)));
}

static void on_bar_row_leave(GtkEventControllerMotion *c, SfWindow *st)
{
    hint_hide(st, gtk_event_controller_get_widget(GTK_EVENT_CONTROLLER(c)));
}

static GtkWidget *bar_row_new(gpointer item, gpointer data)
{
    SfBar *bar = data;
    GtkWidget *label = gtk_label_new(g_file_info_get_display_name(item));
    gtk_label_set_xalign(GTK_LABEL(label), 0.0f);
    gtk_label_set_ellipsize(GTK_LABEL(label), PANGO_ELLIPSIZE_MIDDLE);
    gtk_label_set_single_line_mode(GTK_LABEL(label), TRUE);
    GtkWidget *row = gtk_list_box_row_new();
    gtk_list_box_row_set_child(GTK_LIST_BOX_ROW(row), label);
    gtk_widget_set_focusable(row, FALSE);
    GtkEventController *motion = gtk_event_controller_motion_new();
    g_signal_connect(motion, "enter", G_CALLBACK(on_bar_row_enter), bar->tab->win);
    g_signal_connect(motion, "leave", G_CALLBACK(on_bar_row_leave), bar->tab->win);
    gtk_widget_add_controller(row, motion);
    return row;
}

/* Dragging the line at a bar's right edge resizes all bars together. */
static void on_grip_begin(GtkGestureDrag *g, double x, double y, SfWindow *st)
{
    (void)x; (void)y;
    st->drag_width = bar_width;
    st->drag_x0 = gesture_root_x(GTK_GESTURE(g));
}

static void on_grip_update(GtkGestureDrag *g, double dx, double dy, SfWindow *st)
{
    (void)dx; (void)dy;
    int w = CLAMP(st->drag_width + (int)(gesture_root_x(GTK_GESTURE(g)) - st->drag_x0),
                  BAR_WIDTH_MIN, BAR_WIDTH_MAX);
    if (w != bar_width) {
        bar_width = w;
        bars_apply_width(st);
    }
}

static void on_grip_end(GtkGestureDrag *g, double dx, double dy, SfWindow *st)
{
    (void)g; (void)dx; (void)dy; (void)st;
    settings_save();
}

static void bar_free(gpointer data)
{
    SfBar *bar = data;
    if (bar->dl)
        g_signal_handlers_disconnect_by_data(bar->dl, bar);
    g_signal_handlers_disconnect_by_data(bar->model, bar);
    g_clear_object(&bar->model);
    g_clear_object(&bar->dl);
    g_clear_object(&bar->dir);
    g_clear_object(&bar->sel);
    g_free(bar);
}

static SfBar *bar_new(SfTab *tab, GFile *dir, GFile *sel)
{
    SfWindow *st = tab->win;
    SfBar *bar = g_new0(SfBar, 1);
    bar->tab = tab;
    bar->dir = dir ? g_object_ref(dir) : NULL;
    bar->sel = g_object_ref(sel);
    bar->force_center = TRUE;

    if (dir) {
        bar->dl = gtk_directory_list_new(BAR_ATTRS, dir);
        bar->filter = GTK_FILTER(gtk_custom_filter_new(bar_filter_func, NULL, NULL));
        GtkFilterListModel *filtered = gtk_filter_list_model_new(
            G_LIST_MODEL(g_object_ref(bar->dl)), bar->filter);  /* takes the filter */
        bar->model = G_LIST_MODEL(gtk_sort_list_model_new(
            G_LIST_MODEL(filtered),
            GTK_SORTER(gtk_custom_sorter_new(name_compare, NULL, NULL))));
    } else {
        /* a file system root has no parent to list: show it on its own */
        GListStore *store = g_list_store_new(G_TYPE_FILE_INFO);
        GFileInfo *info = g_file_info_new();
        char *name = file_display_name(sel);
        g_file_info_set_name(info, name);
        g_file_info_set_display_name(info, name);
        g_file_info_set_file_type(info, G_FILE_TYPE_DIRECTORY);
        g_file_info_set_attribute_object(info, "standard::file", G_OBJECT(sel));
        g_list_store_append(store, info);
        g_object_unref(info);
        g_free(name);
        bar->model = G_LIST_MODEL(store);
    }

    bar->list = GTK_LIST_BOX(gtk_list_box_new());
    gtk_list_box_set_selection_mode(bar->list, GTK_SELECTION_SINGLE);
    gtk_list_box_bind_model(bar->list, bar->model, bar_row_new, bar, NULL);
    g_signal_connect(bar->list, "row-activated", G_CALLBACK(on_bar_row_activated), bar);
    bar_add_dnd(bar);

    bar->scroller = gtk_scrolled_window_new();
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(bar->scroller),
                                   GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(bar->scroller),
                                  bias_box_new(GTK_WIDGET(bar->list)));
    gtk_widget_set_size_request(bar->scroller, bar_width, -1);
    gtk_widget_set_vexpand(bar->scroller, TRUE);

    GtkWidget *grip = gtk_drawing_area_new();
    gtk_widget_add_css_class(grip, "sf-grip");
    gtk_widget_set_cursor_from_name(grip, "col-resize");
    GtkGesture *drag = gtk_gesture_drag_new();
    g_signal_connect(drag, "drag-begin", G_CALLBACK(on_grip_begin), st);
    g_signal_connect(drag, "drag-update", G_CALLBACK(on_grip_update), st);
    g_signal_connect(drag, "drag-end", G_CALLBACK(on_grip_end), st);
    gtk_widget_add_controller(grip, GTK_EVENT_CONTROLLER(drag));

    bar->widget = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    gtk_widget_add_css_class(bar->widget, "sf-bar");
    gtk_widget_set_overflow(bar->widget, GTK_OVERFLOW_HIDDEN);  /* rows keep to the corners */
    gtk_box_append(GTK_BOX(bar->widget), bar->scroller);
    gtk_box_append(GTK_BOX(bar->widget), grip);
    g_object_ref_sink(bar->widget);
    g_object_set_data_full(G_OBJECT(bar->widget), "sf-bar", bar, bar_free);

    g_signal_connect(bar->model, "items-changed", G_CALLBACK(on_bar_items_changed), bar);
    if (bar->dl)
        g_signal_connect(bar->dl, "notify::loading", G_CALLBACK(on_bar_loading), bar);
    bar_highlight(bar, TRUE, TRUE);
    return bar;
}

static SfBar *bar_from_widget(GtkWidget *w)
{
    return g_object_get_data(G_OBJECT(w), "sf-bar");
}

/*
 * Show the last MAX_BARS folders of the trail as bars. Bars that still list
 * the same directory are kept (with their scroll position); the rest are
 * replaced.
 */
static void bars_sync(SfTab *tab)
{
    GPtrArray *keep = g_ptr_array_new_with_free_func(g_object_unref);
    guint n = tab->trail->len;
    guint start = n > MAX_BARS ? n - MAX_BARS : 0;
    for (guint i = start; i < n; i++) {
        GFile *sel = g_ptr_array_index(tab->trail, i);
        GFile *dir = g_file_get_parent(sel);
        SfBar *bar = NULL;
        for (guint j = 0; j < tab->bars->len; j++) {
            SfBar *b = bar_from_widget(g_ptr_array_index(tab->bars, j));
            if (files_equal(b->dir, dir) && !g_ptr_array_find(keep, b->widget, NULL)) {
                bar = b;
                break;
            }
        }
        if (bar) {
            g_ptr_array_add(keep, g_object_ref(bar->widget));
            if (!files_equal(bar->sel, sel)) {
                g_set_object(&bar->sel, sel);
                bar_highlight(bar, TRUE, FALSE);
            }
        } else {
            bar = bar_new(tab, dir, sel);
            g_ptr_array_add(keep, bar->widget);  /* bar_new's reference */
        }
        g_clear_object(&dir);
    }
    for (guint j = 0; j < tab->bars->len; j++) {
        GtkWidget *w = g_ptr_array_index(tab->bars, j);
        if (!g_ptr_array_find(keep, w, NULL))
            gtk_box_remove(GTK_BOX(tab->bars_box), w);
    }
    GtkWidget *prev = NULL;
    for (guint j = 0; j < keep->len; j++) {
        GtkWidget *w = g_ptr_array_index(keep, j);
        if (gtk_widget_get_parent(w))
            gtk_box_reorder_child_after(GTK_BOX(tab->bars_box), w, prev);
        else
            gtk_box_insert_child_after(GTK_BOX(tab->bars_box), w, prev);
        /* the middle one a shade darker, to tell the bars apart */
        if (j == 1)
            gtk_widget_add_css_class(w, "sf-bar-mid");
        else
            gtk_widget_remove_css_class(w, "sf-bar-mid");
        prev = w;
    }
    g_ptr_array_unref(tab->bars);
    tab->bars = keep;
    gtk_widget_set_visible(tab->bars_box, keep->len > 0);
}

/* ------------------------------------------------------------------ */
/* Navigation                                                         */

static void tab_set_trail(SfTab *tab, GPtrArray *trail, GFile *select)
{
    g_ptr_array_unref(tab->trail);
    tab->trail = trail;
    tab_refresh(tab, select);
}

/* Double-click on a folder in the list: open it in a new bar. */
static void tab_open_folder(SfTab *tab, GFile *folder)
{
    GPtrArray *trail = trail_copy(tab->trail);
    g_ptr_array_add(trail, g_object_ref(folder));
    tab_set_trail(tab, trail, NULL);
}

/* Click on a folder in a bar: switch to it, closing the bars to its right. */
static void bar_navigate(SfTab *tab, guint index, GFile *file)
{
    if (index + 1 == tab->trail->len &&
        files_equal(g_ptr_array_index(tab->trail, index), file))
        return;
    GPtrArray *trail = trail_copy(tab->trail);
    g_ptr_array_set_size(trail, index);
    g_ptr_array_add(trail, g_object_ref(file));
    tab_set_trail(tab, trail, NULL);
}

/*
 * Up closes the last folder bar. It stops at the tab's starting folder, or
 * for a typed location outside it, at the file system root.
 */
static gboolean tab_can_up(SfTab *tab)
{
    if (!tab->root || tab->trail->len == 0)
        return FALSE;
    if (tab->trail->len > 1)
        return TRUE;
    GFile *parent = g_file_get_parent(g_ptr_array_index(tab->trail, 0));
    gboolean inside = parent && g_file_equal(parent, tab->root);
    g_clear_object(&parent);
    return inside;
}

static void tab_up(SfTab *tab)
{
    if (!tab || !tab_can_up(tab))
        return;
    GFile *from = g_object_ref(tab_dir(tab));
    GPtrArray *trail = trail_copy(tab->trail);
    g_ptr_array_set_size(trail, trail->len - 1);
    tab_set_trail(tab, trail, from);
    g_object_unref(from);
}

/* Double-click on the tab: back to where it started, all bars closed. */
static void tab_reset(SfTab *tab)
{
    if (!tab_live(tab) || !tab->root || tab->trail->len == 0)
        return;
    tab_set_trail(tab, files_array(), NULL);
}

/*
 * The folders from the tab's start down to target, one bar each. A target
 * outside the tab's start gets the whole chain from its file system root.
 */
static GPtrArray *trail_to(GFile *root, GFile *target)
{
    GPtrArray *trail = files_array();
    if (files_equal(root, target))
        return trail;
    gboolean inside = g_file_has_prefix(target, root);
    GFile *f = g_object_ref(target);
    while (f && !(inside && g_file_equal(f, root))) {
        g_ptr_array_insert(trail, 0, f);
        f = g_file_get_parent(f);
    }
    g_clear_object(&f);
    return trail;
}

static void tab_set_icon(SfTab *tab);

/* Go to a typed location: a folder, or a file (shown selected in its folder). */
static void tab_go(SfTab *tab, GFile *target, gboolean is_dir)
{
    GFile *select = NULL, *dir = g_object_ref(target);
    if (!is_dir) {
        GFile *parent = g_file_get_parent(target);
        if (!parent) {
            g_object_unref(dir);
            return;
        }
        select = target;
        g_object_unref(dir);
        dir = parent;
    }
    if (!tab->root) {
        /* an empty tab becomes a tab for this folder */
        tab->kind = TAB_FOLDER;
        tab->root = g_object_ref(dir);
        g_free(tab->name);
        tab->name = file_display_name(dir);
        tab_set_icon(tab);
        tab_set_trail(tab, files_array(), select);
    } else if (!files_equal(dir, tab_dir(tab)) || select) {
        tab_set_trail(tab, trail_to(tab->root, dir), select);
    }
    g_object_unref(dir);
}

static void on_launched(GObject *source, GAsyncResult *res, gpointer data);

static void launch_file(SfWindow *st, GFile *file, gboolean ask)
{
    GtkFileLauncher *launcher = gtk_file_launcher_new(file);
    gtk_file_launcher_set_always_ask(launcher, ask);
    gtk_file_launcher_launch(launcher, st->window, NULL, on_launched, NULL);
    g_object_unref(launcher);
}

/* ------------------------------------------------------------------ */
/* Selection                                                          */

static guint selected_count(SfTab *tab)
{
    GtkBitset *set = gtk_selection_model_get_selection(GTK_SELECTION_MODEL(tab->selection));
    guint n = (guint)gtk_bitset_get_size(set);
    gtk_bitset_unref(set);
    return n;
}

/* The selected items as GFileInfo (owned references), in list order. */
static GPtrArray *selected_infos(SfTab *tab)
{
    GPtrArray *infos = g_ptr_array_new_with_free_func(g_object_unref);
    GtkBitset *set = gtk_selection_model_get_selection(GTK_SELECTION_MODEL(tab->selection));
    GtkBitsetIter iter;
    guint pos;
    for (gboolean ok = gtk_bitset_iter_init_first(&iter, set, &pos); ok;
         ok = gtk_bitset_iter_next(&iter, &pos))
        g_ptr_array_add(infos, g_list_model_get_item(tab->sorted, pos));
    gtk_bitset_unref(set);
    return infos;
}

static GPtrArray *selected_files(SfTab *tab)
{
    GPtrArray *infos = selected_infos(tab);
    GPtrArray *files = files_array();
    for (guint i = 0; i < infos->len; i++) {
        GFile *f = info_file(g_ptr_array_index(infos, i));
        if (f)
            g_ptr_array_add(files, g_object_ref(f));
    }
    g_ptr_array_unref(infos);
    return files;
}

/* ------------------------------------------------------------------ */
/* Dialogs                                                            */

static void on_dialog_key_escape(GtkEventControllerKey *c, guint keyval, guint keycode,
                                 GdkModifierType state, GtkWindow *win)
{
    (void)c; (void)keycode; (void)state;
    if (keyval == GDK_KEY_Escape)
        gtk_window_close(win);
}

/* A small modal window: heading, optional body, and a row for buttons. */
static GtkWidget *dialog_new(SfWindow *st, const char *title, const char *heading,
                             GtkWidget *body, GtkWidget **buttons)
{
    GtkWidget *win = gtk_window_new();
    gtk_window_set_transient_for(GTK_WINDOW(win), st->window);
    gtk_window_set_modal(GTK_WINDOW(win), TRUE);
    gtk_window_set_title(GTK_WINDOW(win), title);
    gtk_window_set_resizable(GTK_WINDOW(win), FALSE);
    gtk_window_set_default_size(GTK_WINDOW(win), 440, -1);
    gtk_widget_add_css_class(win, "sf-dialog");

    GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 12);
    gtk_widget_set_margin_start(box, 20);
    gtk_widget_set_margin_end(box, 20);
    gtk_widget_set_margin_top(box, 18);
    gtk_widget_set_margin_bottom(box, 18);
    GtkWidget *h = gtk_label_new(heading);
    gtk_label_set_wrap(GTK_LABEL(h), TRUE);
    gtk_label_set_xalign(GTK_LABEL(h), 0.0f);
    gtk_label_set_max_width_chars(GTK_LABEL(h), 50);
    gtk_widget_add_css_class(h, "sf-dlg-heading");
    gtk_box_append(GTK_BOX(box), h);
    if (body)
        gtk_box_append(GTK_BOX(box), body);
    *buttons = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    gtk_widget_set_halign(*buttons, GTK_ALIGN_END);
    gtk_widget_set_margin_top(*buttons, 6);
    gtk_box_append(GTK_BOX(box), *buttons);
    gtk_window_set_child(GTK_WINDOW(win), box);

    GtkEventController *keys = gtk_event_controller_key_new();
    g_signal_connect(keys, "key-pressed", G_CALLBACK(on_dialog_key_escape), win);
    gtk_widget_add_controller(win, keys);
    return win;
}

static GtkWidget *dialog_button(GtkWidget *buttons, const char *label, const char *style)
{
    GtkWidget *b = gtk_button_new_with_mnemonic(label);
    if (style)
        gtk_widget_add_css_class(b, style);
    gtk_box_append(GTK_BOX(buttons), b);
    return b;
}

/* ------------------------------------------------------------------ */
/* File operation jobs                                                */

/*
 * Copy, move and delete run in a worker thread, one thread per job. There
 * is no trash: deleting is permanent, after one confirmation. The window
 * shows a progress strip for jobs that take more than a moment. When the
 * thread meets a name clash it asks the main thread and waits.
 */

typedef enum { OP_COPY, OP_MOVE, OP_DELETE } OpKind;
typedef enum { ANS_NONE, ANS_CANCEL, ANS_SKIP, ANS_KEEP, ANS_REPLACE } Answer;

typedef struct {
    GApplication *app;
    SfWindow    *win;        /* main thread only; NULL once the window is gone */
    OpKind       kind;
    GPtrArray   *sources;
    GFile       *dest;
    GCancellable *cancel;
    GMutex       lock;
    GCond        cond;
    /* progress (under lock) */
    guint64      total, done, base;
    int          nitems, nitems_done;
    char        *current;
    /* a name clash for the user to settle (under lock) */
    GFile       *p_src, *p_dst;
    gboolean     waiting;
    Answer       answer;
    gboolean     answer_all;
    /* thread only */
    Answer       conflict_all;
    /* outcome (under lock) */
    int          nerrors;
    char        *error;
    GFile       *first_result;
    /* main thread */
    GtkWidget   *row, *label, *bar, *button;
    guint        timer;
    gint64       started;
} Job;

static void job_clear(gpointer data)
{
    Job *j = data;
    g_ptr_array_unref(j->sources);
    g_clear_object(&j->dest);
    g_object_unref(j->cancel);
    g_mutex_clear(&j->lock);
    g_cond_clear(&j->cond);
    g_free(j->current);
    g_clear_object(&j->p_src);
    g_clear_object(&j->p_dst);
    g_free(j->error);
    g_clear_object(&j->first_result);
    g_object_unref(j->app);
}

static Job *job_ref(Job *j)   { return g_atomic_rc_box_acquire(j); }
static void job_unref(Job *j) { g_atomic_rc_box_release_full(j, job_clear); }

static GFileType file_type_nofollow(GFile *f, GCancellable *c)
{
    return g_file_query_file_type(f, G_FILE_QUERY_INFO_NOFOLLOW_SYMLINKS, c);
}

static gboolean job_cancelled(Job *j)
{
    return g_cancellable_is_cancelled(j->cancel);
}

static void job_set_current(Job *j, GFile *f)
{
    char *name = file_display_name(f);
    g_mutex_lock(&j->lock);
    g_free(j->current);
    j->current = name;
    g_mutex_unlock(&j->lock);
}

static void job_fail(Job *j, GFile *f, const GError *e)
{
    if (g_error_matches(e, G_IO_ERROR, G_IO_ERROR_CANCELLED))
        return;
    char *name = file_display_name(f);
    g_mutex_lock(&j->lock);
    j->nerrors++;
    if (!j->error)
        j->error = g_strdup_printf("%s: %s", name, e->message);
    g_mutex_unlock(&j->lock);
    g_free(name);
}

static int job_errors(Job *j)
{
    g_mutex_lock(&j->lock);
    int n = j->nerrors;
    g_mutex_unlock(&j->lock);
    return n;
}

static void job_progress(goffset current, goffset total, gpointer data)
{
    (void)total;
    Job *j = data;
    g_mutex_lock(&j->lock);
    j->done = j->base + current;
    g_mutex_unlock(&j->lock);
}

/* Adds up the bytes to copy, so progress can be shown as a fraction. */
static void job_scan(Job *j, GFile *f, GFileInfo *known)
{
    GFileInfo *info = known ? g_object_ref(known)
        : g_file_query_info(f, "standard::type,standard::size",
                            G_FILE_QUERY_INFO_NOFOLLOW_SYMLINKS, j->cancel, NULL);
    if (!info)
        return;
    if (g_file_info_get_file_type(info) == G_FILE_TYPE_DIRECTORY) {
        GFileEnumerator *e = g_file_enumerate_children(f, "standard::name,standard::type,standard::size",
                                                       G_FILE_QUERY_INFO_NOFOLLOW_SYMLINKS, j->cancel, NULL);
        GFileInfo *ci;
        while (e && (ci = g_file_enumerator_next_file(e, j->cancel, NULL))) {
            GFile *c = g_file_enumerator_get_child(e, ci);
            job_scan(j, c, ci);
            g_object_unref(c);
            g_object_unref(ci);
        }
        g_clear_object(&e);
    } else {
        g_mutex_lock(&j->lock);
        j->total += g_file_info_get_size(info);
        g_mutex_unlock(&j->lock);
    }
    g_object_unref(info);
}

/* Copies a file or a whole tree; merge writes into existing folders and
 * over existing files. FALSE only when cancelled. */
static gboolean copy_tree(Job *j, GFile *src, GFile *dst, gboolean merge)
{
    if (job_cancelled(j))
        return FALSE;
    GError *e = NULL;
    GFileInfo *info = g_file_query_info(src, "standard::type,standard::size",
                                        G_FILE_QUERY_INFO_NOFOLLOW_SYMLINKS, j->cancel, &e);
    if (!info) {
        job_fail(j, src, e);
        g_error_free(e);
        return !job_cancelled(j);
    }
    gboolean ok = TRUE;
    if (g_file_info_get_file_type(info) == G_FILE_TYPE_DIRECTORY) {
        job_set_current(j, src);
        if (!g_file_make_directory(dst, j->cancel, &e)) {
            if (merge && g_error_matches(e, G_IO_ERROR, G_IO_ERROR_EXISTS) &&
                file_type_nofollow(dst, NULL) == G_FILE_TYPE_DIRECTORY) {
                g_clear_error(&e);
            } else {
                job_fail(j, src, e);
                g_error_free(e);
                g_object_unref(info);
                return !job_cancelled(j);
            }
        }
        GFileEnumerator *en = g_file_enumerate_children(src, "standard::name",
            G_FILE_QUERY_INFO_NOFOLLOW_SYMLINKS, j->cancel, &e);
        if (!en) {
            job_fail(j, src, e);
            g_clear_error(&e);
        }
        GFileInfo *ci;
        while (ok && en && (ci = g_file_enumerator_next_file(en, j->cancel, NULL))) {
            GFile *c = g_file_enumerator_get_child(en, ci);
            GFile *d = g_file_get_child(dst, g_file_info_get_name(ci));
            ok = copy_tree(j, c, d, merge);
            g_object_unref(d);
            g_object_unref(c);
            g_object_unref(ci);
        }
        g_clear_object(&en);
        g_file_copy_attributes(src, dst, G_FILE_COPY_NOFOLLOW_SYMLINKS | G_FILE_COPY_ALL_METADATA,
                               j->cancel, NULL);
    } else {
        job_set_current(j, src);
        GFileCopyFlags flags = G_FILE_COPY_NOFOLLOW_SYMLINKS | G_FILE_COPY_ALL_METADATA |
                               (merge ? G_FILE_COPY_OVERWRITE : 0);
        if (!g_file_copy(src, dst, flags, j->cancel, job_progress, j, &e)) {
            job_fail(j, src, e);
            g_clear_error(&e);
        }
        g_mutex_lock(&j->lock);
        j->base += g_file_info_get_size(info);
        j->done = j->base;
        g_mutex_unlock(&j->lock);
    }
    g_object_unref(info);
    return ok && !job_cancelled(j);
}

/* Deletes a file or a whole tree. FALSE only when cancelled. */
static gboolean delete_tree(Job *j, GFile *f)
{
    if (job_cancelled(j))
        return FALSE;
    GError *e = NULL;
    gboolean ok = TRUE;
    if (file_type_nofollow(f, j->cancel) == G_FILE_TYPE_DIRECTORY) {
        GFileEnumerator *en = g_file_enumerate_children(f, "standard::name",
            G_FILE_QUERY_INFO_NOFOLLOW_SYMLINKS, j->cancel, NULL);
        GFileInfo *ci;
        while (ok && en && (ci = g_file_enumerator_next_file(en, j->cancel, NULL))) {
            GFile *c = g_file_enumerator_get_child(en, ci);
            ok = delete_tree(j, c);
            g_object_unref(c);
            g_object_unref(ci);
        }
        g_clear_object(&en);
    }
    if (!ok)
        return FALSE;
    job_set_current(j, f);
    if (!g_file_delete(f, j->cancel, &e)) {
        job_fail(j, f, e);
        g_error_free(e);
    }
    return !job_cancelled(j);
}

static gboolean job_prompt_idle(gpointer data);

/* Ask the user about a name clash (from the worker thread) and wait. */
static Answer job_ask(Job *j, GFile *src, GFile *dst)
{
    Answer *all = &j->conflict_all;
    if (*all != ANS_NONE)
        return *all;
    g_mutex_lock(&j->lock);
    g_set_object(&j->p_src, src);
    g_set_object(&j->p_dst, dst);
    j->waiting = TRUE;
    j->answer = ANS_NONE;
    j->answer_all = FALSE;
    g_mutex_unlock(&j->lock);
    g_idle_add(job_prompt_idle, job_ref(j));

    g_mutex_lock(&j->lock);
    while (j->waiting)
        g_cond_wait(&j->cond, &j->lock);
    Answer a = j->answer;
    gboolean apply_all = j->answer_all;
    g_mutex_unlock(&j->lock);
    if (a == ANS_NONE)
        a = ANS_CANCEL;
    if (a == ANS_CANCEL)
        g_cancellable_cancel(j->cancel);
    else if (apply_all)
        *all = a;
    return a;
}

/* "name (copy).ext", "name (copy 2).ext", ...: the first that is free. */
static GFile *unique_name(GFile *dir, GFile *src, gboolean is_dir)
{
    char *base = g_file_get_basename(src);
    const char *dot = is_dir ? NULL : strrchr(base, '.');
    if (dot == base)
        dot = NULL;
    char *stem = dot ? g_strndup(base, dot - base) : g_strdup(base);
    const char *ext = dot ? dot : "";
    GFile *f = NULL;
    for (int i = 1; ; i++) {
        char *name = i == 1 ? g_strdup_printf("%s (copy)%s", stem, ext)
                            : g_strdup_printf("%s (copy %d)%s", stem, i, ext);
        f = g_file_get_child(dir, name);
        g_free(name);
        if (file_type_nofollow(f, NULL) == G_FILE_TYPE_UNKNOWN)
            break;
        g_object_unref(f);
    }
    g_free(stem);
    g_free(base);
    return f;
}

static void job_note_result(Job *j, GFile *dst)
{
    g_mutex_lock(&j->lock);
    if (!j->first_result)
        j->first_result = g_object_ref(dst);
    g_mutex_unlock(&j->lock);
}

static void job_copy_or_move(Job *j, GFile *src)
{
    gboolean move = j->kind == OP_MOVE, merge = FALSE;
    char *base = g_file_get_basename(src);
    GFile *dst = g_file_get_child(j->dest, base);
    GFile *parent = g_file_get_parent(src);
    gboolean same_dir = parent && g_file_equal(parent, j->dest);
    GFileType type = file_type_nofollow(src, j->cancel);
    GError *e = NULL;
    int errors_before;
    g_free(base);
    g_clear_object(&parent);
    job_set_current(j, src);

    if (type == G_FILE_TYPE_UNKNOWN) {
        GError *err = g_error_new_literal(G_IO_ERROR, G_IO_ERROR_NOT_FOUND, "It no longer exists");
        job_fail(j, src, err);
        g_error_free(err);
        goto done;
    }
    if (same_dir) {
        if (move)
            goto done;  /* already there */
        g_object_unref(dst);
        dst = unique_name(j->dest, src, type == G_FILE_TYPE_DIRECTORY);
    } else if (g_file_equal(src, j->dest) || g_file_has_prefix(j->dest, src)) {
        GError *err = g_error_new_literal(G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT,
            move ? "A folder can't be moved into itself" : "A folder can't be copied into itself");
        job_fail(j, src, err);
        g_error_free(err);
        goto done;
    } else if (file_type_nofollow(dst, j->cancel) != G_FILE_TYPE_UNKNOWN) {
        switch (job_ask(j, src, dst)) {
        case ANS_SKIP:
            goto done;
        case ANS_KEEP:
            g_object_unref(dst);
            dst = unique_name(j->dest, src, type == G_FILE_TYPE_DIRECTORY);
            break;
        case ANS_REPLACE:
            if (type == G_FILE_TYPE_DIRECTORY &&
                file_type_nofollow(dst, j->cancel) == G_FILE_TYPE_DIRECTORY)
                merge = TRUE;  /* folders are merged, files inside replaced */
            else if (!delete_tree(j, dst))
                goto done;
            break;
        default:
            goto done;  /* cancelled */
        }
    }

    if (move && !merge) {
        if (g_file_move(src, dst, G_FILE_COPY_NOFOLLOW_SYMLINKS | G_FILE_COPY_ALL_METADATA,
                        j->cancel, NULL, NULL, &e)) {
            job_note_result(j, dst);
            goto done;
        }
        if (!g_error_matches(e, G_IO_ERROR, G_IO_ERROR_WOULD_RECURSE) &&
            !g_error_matches(e, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED)) {
            job_fail(j, src, e);
            g_clear_error(&e);
            goto done;
        }
        g_clear_error(&e);  /* a folder to another file system: copy, then delete */
    }
    if (move)
        job_scan(j, src, NULL);
    errors_before = job_errors(j);
    if (copy_tree(j, src, dst, merge)) {
        job_note_result(j, dst);
        if (move && job_errors(j) == errors_before)
            delete_tree(j, src);
    }
done:
    g_object_unref(dst);
}

static gboolean job_done_idle(gpointer data);

static gpointer job_thread(gpointer data)
{
    Job *j = data;
    if (j->kind == OP_COPY)
        for (guint i = 0; i < j->sources->len && !job_cancelled(j); i++)
            job_scan(j, g_ptr_array_index(j->sources, i), NULL);
    g_mutex_lock(&j->lock);
    j->nitems = j->sources->len;
    g_mutex_unlock(&j->lock);
    for (guint i = 0; i < j->sources->len && !job_cancelled(j); i++) {
        GFile *src = g_ptr_array_index(j->sources, i);
        switch (j->kind) {
        case OP_COPY:
        case OP_MOVE:   job_copy_or_move(j, src); break;
        case OP_DELETE: delete_tree(j, src); break;
        }
        g_mutex_lock(&j->lock);
        j->nitems_done++;
        g_mutex_unlock(&j->lock);
    }
    g_idle_add(job_done_idle, j);  /* hands over the thread's reference */
    return NULL;
}

/* main thread from here */

static void job_answer(Job *j, Answer a, gboolean all)
{
    g_mutex_lock(&j->lock);
    if (j->waiting) {
        j->answer = a;
        j->answer_all = all;
        j->waiting = FALSE;
        g_cond_signal(&j->cond);
    }
    g_mutex_unlock(&j->lock);
}

static void jobs_box_update(SfWindow *st)
{
    gtk_widget_set_visible(st->jobs_box, gtk_widget_get_first_child(st->jobs_box) != NULL);
}

/* The strip's button cancels a running job, or dismisses a finished one. */
static void on_job_button(GtkButton *b, SfWindow *st)
{
    Job *j = g_object_get_data(G_OBJECT(b), "sf-job");
    if (j) {
        g_cancellable_cancel(j->cancel);
        job_answer(j, ANS_CANCEL, FALSE);
        return;
    }
    GtkWidget *row = gtk_widget_get_parent(GTK_WIDGET(b));
    gtk_box_remove(GTK_BOX(st->jobs_box), row);
    jobs_box_update(st);
}

static GtkWidget *glyph_new_close(void);

static void job_row_new(Job *j)
{
    SfWindow *st = j->win;
    j->label = gtk_label_new(NULL);
    gtk_label_set_xalign(GTK_LABEL(j->label), 0.0f);
    gtk_label_set_ellipsize(GTK_LABEL(j->label), PANGO_ELLIPSIZE_MIDDLE);
    gtk_widget_set_hexpand(j->label, TRUE);
    j->bar = gtk_progress_bar_new();
    gtk_widget_set_size_request(j->bar, 220, -1);
    gtk_widget_set_valign(j->bar, GTK_ALIGN_CENTER);
    j->button = gtk_button_new();
    gtk_button_set_child(GTK_BUTTON(j->button), glyph_new_close());
    gtk_widget_add_css_class(j->button, "flat");
    gtk_widget_add_css_class(j->button, "sf-job-button");
    gtk_widget_set_focusable(j->button, FALSE);
    g_object_set_data(G_OBJECT(j->button), "sf-job", j);
    g_signal_connect(j->button, "clicked", G_CALLBACK(on_job_button), st);
    j->row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12);
    gtk_widget_add_css_class(j->row, "sf-job");
    gtk_box_append(GTK_BOX(j->row), j->label);
    gtk_box_append(GTK_BOX(j->row), j->bar);
    gtk_box_append(GTK_BOX(j->row), j->button);
    gtk_box_append(GTK_BOX(st->jobs_box), j->row);
    jobs_box_update(st);
}

static const char *op_doing(OpKind k)
{
    return k == OP_COPY ? "Copying" : k == OP_MOVE ? "Moving" : "Deleting";
}

static gboolean job_tick(gpointer data)
{
    Job *j = data;
    if (!j->win) {
        j->timer = 0;
        return G_SOURCE_REMOVE;
    }
    if (!j->row) {
        if (g_get_monotonic_time() - j->started < 400 * 1000)
            return G_SOURCE_CONTINUE;
        job_row_new(j);
    }
    g_mutex_lock(&j->lock);
    guint64 total = j->total, done = j->done;
    int n = j->nitems, n_done = j->nitems_done;
    char *current = g_strdup(j->current ? j->current : "");
    gboolean waiting = j->waiting;
    g_mutex_unlock(&j->lock);

    char *text;
    double fraction;
    if (waiting) {
        text = g_strdup_printf("%s — waiting for your answer", op_doing(j->kind));
        fraction = total ? (double)done / total : n ? (double)n_done / n : 0;
    } else if (total > 0) {
        char *a = g_format_size(done), *b = g_format_size(total);
        text = g_strdup_printf("%s %s of %s — %s", op_doing(j->kind), a, b, current);
        fraction = (double)done / total;
        g_free(a);
        g_free(b);
    } else if (n > 0) {
        text = g_strdup_printf("%s %d of %d — %s", op_doing(j->kind), MIN(n_done + 1, n), n, current);
        fraction = (double)n_done / n;
    } else {
        text = g_strdup_printf("%s — preparing", op_doing(j->kind));
        fraction = 0;
    }
    gtk_label_set_text(GTK_LABEL(j->label), text);
    gtk_progress_bar_set_fraction(GTK_PROGRESS_BAR(j->bar), CLAMP(fraction, 0.0, 1.0));
    g_free(text);
    g_free(current);
    return G_SOURCE_CONTINUE;
}

static gboolean job_done_idle(gpointer data)
{
    Job *j = data;
    if (j->timer)
        g_source_remove(j->timer);
    j->timer = 0;
    SfWindow *st = j->win;
    if (st) {
        st->jobs = g_list_remove(st->jobs, j);
        if (j->nerrors) {
            if (!j->row)
                job_row_new(j);
            const char *verb = j->kind == OP_COPY ? "copy" : j->kind == OP_MOVE ? "move" : "delete";
            char *text = j->nerrors == 1
                ? g_strdup_printf("Couldn't %s %s", verb, j->error)
                : g_strdup_printf("Couldn't %s %d items. %s", verb, j->nerrors, j->error);
            gtk_label_set_text(GTK_LABEL(j->label), text);
            g_free(text);
            gtk_widget_set_visible(j->bar, FALSE);
            gtk_widget_add_css_class(j->row, "sf-job-error");
            g_object_set_data(G_OBJECT(j->button), "sf-job", NULL);  /* now dismisses */
        } else if (j->row) {
            gtk_box_remove(GTK_BOX(st->jobs_box), j->row);
        }
        jobs_box_update(st);
        /* show what was pasted or dropped, if it landed in the folder on screen */
        SfTab *tab = current_tab(st);
        if (j->first_result && tab && tab->root && files_equal(tab_dir(tab), j->dest)) {
            g_set_object(&tab->pending_select, j->first_result);
            list_try_select(tab);
        }
    }
    g_application_release(j->app);
    job_unref(j);
    return G_SOURCE_REMOVE;
}

/* Start a job on sources (taken over); dest is the target folder for copy/move. */
static void job_start(SfWindow *st, OpKind kind, GPtrArray *sources, GFile *dest)
{
    if (!sources || sources->len == 0) {
        if (sources)
            g_ptr_array_unref(sources);
        return;
    }
    Job *j = g_atomic_rc_box_new0(Job);
    j->app = G_APPLICATION(g_object_ref(st->app));
    j->win = st;
    j->kind = kind;
    j->sources = sources;
    j->dest = dest ? g_object_ref(dest) : NULL;
    j->cancel = g_cancellable_new();
    g_mutex_init(&j->lock);
    g_cond_init(&j->cond);
    j->started = g_get_monotonic_time();
    j->timer = g_timeout_add(150, job_tick, j);
    st->jobs = g_list_prepend(st->jobs, j);
    g_application_hold(j->app);  /* finish even when the last window closes */
    g_thread_unref(g_thread_new("sf-file-op", job_thread, j));
}

/* --- questions from a job --- */

typedef struct {
    Job       *job;
    GtkWidget *win;
    GtkWidget *all;
    gboolean   answered;
} PromptDlg;

static void on_prompt_button(GtkButton *b, PromptDlg *p)
{
    Answer a = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(b), "sf-answer"));
    job_answer(p->job, a, p->all && gtk_check_button_get_active(GTK_CHECK_BUTTON(p->all)));
    p->answered = TRUE;
    gtk_window_destroy(GTK_WINDOW(p->win));
}

static void on_prompt_destroy(GtkWidget *w, PromptDlg *p)
{
    (void)w;
    if (!p->answered)
        job_answer(p->job, ANS_CANCEL, FALSE);
    job_unref(p->job);
    g_free(p);
}

static GtkWidget *prompt_button(PromptDlg *p, GtkWidget *buttons, const char *label,
                                Answer a, const char *style)
{
    GtkWidget *b = dialog_button(buttons, label, style);
    g_object_set_data(G_OBJECT(b), "sf-answer", GINT_TO_POINTER(a));
    g_signal_connect(b, "clicked", G_CALLBACK(on_prompt_button), p);
    return b;
}

static char *describe_file(GFile *f)
{
    GFileInfo *info = g_file_query_info(f, "standard::type,standard::size,time::modified",
                                        G_FILE_QUERY_INFO_NOFOLLOW_SYMLINKS, NULL, NULL);
    if (!info)
        return g_strdup("");
    GDateTime *dt = g_file_info_has_attribute(info, G_FILE_ATTRIBUTE_TIME_MODIFIED)
                  ? g_file_info_get_modification_date_time(info) : NULL;
    char *date = format_full_date(dt);
    char *s;
    if (g_file_info_get_file_type(info) == G_FILE_TYPE_DIRECTORY) {
        s = g_strdup_printf("folder, modified %s", date ? date : "?");
    } else {
        char *size = g_format_size(g_file_info_get_size(info));
        s = g_strdup_printf("%s, modified %s", size, date ? date : "?");
        g_free(size);
    }
    g_free(date);
    if (dt)
        g_date_time_unref(dt);
    g_object_unref(info);
    return s;
}

static gboolean job_prompt_idle(gpointer data)
{
    Job *j = data;
    if (!j->win) {
        job_answer(j, ANS_CANCEL, FALSE);
        job_unref(j);
        return G_SOURCE_REMOVE;
    }
    g_mutex_lock(&j->lock);
    GFile *src = j->p_src ? g_object_ref(j->p_src) : NULL;
    GFile *dst = j->p_dst ? g_object_ref(j->p_dst) : NULL;
    g_mutex_unlock(&j->lock);

    PromptDlg *p = g_new0(PromptDlg, 1);
    p->job = j;  /* takes the idle's reference */
    char *name = file_display_name(src);
    GtkWidget *buttons, *body = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
    GFile *dir = g_file_get_parent(dst);
    char *dirname = dir ? file_display_name(dir) : g_strdup("");
    char *heading = g_strdup_printf("“%s” already exists in “%s”", name, dirname);
    char *old = describe_file(dst), *new = describe_file(src);
    char *t1 = g_strdup_printf("Existing: %s", old), *t2 = g_strdup_printf("Incoming: %s", new);
    GtkWidget *l1 = gtk_label_new(t1), *l2 = gtk_label_new(t2);
    gtk_label_set_xalign(GTK_LABEL(l1), 0.0f);
    gtk_label_set_xalign(GTK_LABEL(l2), 0.0f);
    gtk_widget_add_css_class(l1, "sf-dlg-text");
    gtk_widget_add_css_class(l2, "sf-dlg-text");
    gtk_box_append(GTK_BOX(body), l1);
    gtk_box_append(GTK_BOX(body), l2);
    g_free(t1); g_free(t2); g_free(old); g_free(new); g_free(dirname);
    g_clear_object(&dir);
    if (j->sources->len > 1) {
        p->all = gtk_check_button_new_with_mnemonic("_Apply to all conflicts");
        gtk_widget_set_margin_top(p->all, 6);
        gtk_box_append(GTK_BOX(body), p->all);
    }

    p->win = dialog_new(j->win, "Name conflict", heading, body, &buttons);
    prompt_button(p, buttons, "_Cancel", ANS_CANCEL, NULL);
    prompt_button(p, buttons, "_Skip", ANS_SKIP, NULL);
    prompt_button(p, buttons, "_Keep both", ANS_KEEP, NULL);
    gboolean dirs = file_type_nofollow(src, NULL) == G_FILE_TYPE_DIRECTORY &&
                    file_type_nofollow(dst, NULL) == G_FILE_TYPE_DIRECTORY;
    GtkWidget *def = prompt_button(p, buttons, dirs ? "_Merge" : "_Replace", ANS_REPLACE,
                                   "suggested-action");
    g_signal_connect(p->win, "destroy", G_CALLBACK(on_prompt_destroy), p);
    gtk_window_set_default_widget(GTK_WINDOW(p->win), def);
    gtk_window_present(GTK_WINDOW(p->win));
    g_free(heading);
    g_free(name);
    g_clear_object(&src);
    g_clear_object(&dst);
    return G_SOURCE_REMOVE;
}

/* --- delete, after asking --- */

typedef struct {
    SfWindow  *st;
    GPtrArray *files;
} DeleteAsk;

static void on_delete_answer(GObject *source, GAsyncResult *res, gpointer data)
{
    DeleteAsk *d = data;
    int button = gtk_alert_dialog_choose_finish(GTK_ALERT_DIALOG(source), res, NULL);
    if (button == 1 && g_object_get_data(G_OBJECT(d->st->window), "sf-window") == d->st)
        job_start(d->st, OP_DELETE, g_ptr_array_ref(d->files), NULL);
    g_object_unref(d->st->window);
    g_ptr_array_unref(d->files);
    g_free(d);
}

static void ask_delete(SfWindow *st, GPtrArray *files)
{
    char *name = files->len == 1 ? file_display_name(g_ptr_array_index(files, 0)) : NULL;
    GtkAlertDialog *dlg = name
        ? gtk_alert_dialog_new("Delete “%s”?", name)
        : gtk_alert_dialog_new("Delete %u items?", files->len);
    gtk_alert_dialog_set_detail(dlg, "This can't be undone.");
    const char *buttons[] = { "_Cancel", "_Delete", NULL };
    gtk_alert_dialog_set_buttons(dlg, buttons);
    gtk_alert_dialog_set_cancel_button(dlg, 0);
    gtk_alert_dialog_set_default_button(dlg, 0);
    DeleteAsk *d = g_new0(DeleteAsk, 1);
    d->st = st;
    d->files = files;
    g_object_ref(st->window);
    gtk_alert_dialog_choose(dlg, st->window, NULL, on_delete_answer, d);
    g_object_unref(dlg);
    g_free(name);
}

/* ------------------------------------------------------------------ */
/* Rename and new folder                                              */

typedef struct {
    SfTab     *tab;
    GFile     *file;      /* the file to rename, or the folder to create in */
    gboolean   rename;
    char      *original;
    gboolean   busy;
    GtkWidget *win, *entry, *error, *ok;
} NameDlg;

static void name_dlg_free(gpointer data)
{
    NameDlg *d = data;
    tab_unref(d->tab);
    g_object_unref(d->file);
    g_free(d->original);
    g_free(d);
}

static gboolean on_name_close(GtkWindow *w, NameDlg *d)
{
    (void)w;
    return d->busy;  /* wait for the rename or mkdir to finish */
}

static void name_dlg_error(NameDlg *d, const char *msg)
{
    d->busy = FALSE;
    gtk_widget_set_sensitive(d->ok, TRUE);
    gtk_label_set_text(GTK_LABEL(d->error), msg);
    gtk_widget_set_visible(d->error, TRUE);
    gtk_widget_grab_focus(d->entry);
}

static void name_dlg_done(NameDlg *d, GFile *result)
{
    d->busy = FALSE;
    if (tab_live(d->tab)) {
        g_set_object(&d->tab->pending_select, result);
        list_try_select(d->tab);
    }
    gtk_window_destroy(GTK_WINDOW(d->win));
}

static void on_renamed(GObject *source, GAsyncResult *res, gpointer data)
{
    NameDlg *d = data;
    GError *e = NULL;
    GFile *f = g_file_set_display_name_finish(G_FILE(source), res, &e);
    if (f) {
        name_dlg_done(d, f);
        g_object_unref(f);
    } else {
        name_dlg_error(d, e->message);
        g_error_free(e);
    }
}

static void on_made_dir(GObject *source, GAsyncResult *res, gpointer data)
{
    NameDlg *d = data;
    GError *e = NULL;
    if (g_file_make_directory_finish(G_FILE(source), res, &e)) {
        name_dlg_done(d, G_FILE(source));
    } else {
        name_dlg_error(d, e->message);
        g_error_free(e);
    }
}

static void on_name_ok(GtkWidget *w, NameDlg *d)
{
    (void)w;
    if (d->busy)
        return;
    char *name = g_strstrip(g_strdup(gtk_editable_get_text(GTK_EDITABLE(d->entry))));
    if (!*name) {
        name_dlg_error(d, "Enter a name.");
    } else if (strchr(name, '/')) {
        name_dlg_error(d, "Names can't contain “/”.");
    } else if (g_str_equal(name, ".") || g_str_equal(name, "..")) {
        name_dlg_error(d, "“.” and “..” are reserved names.");
    } else if (d->rename && g_str_equal(name, d->original)) {
        gtk_window_destroy(GTK_WINDOW(d->win));
    } else {
        d->busy = TRUE;
        gtk_widget_set_sensitive(d->ok, FALSE);
        if (d->rename) {
            g_file_set_display_name_async(d->file, name, G_PRIORITY_DEFAULT, NULL, on_renamed, d);
        } else {
            GError *e = NULL;
            GFile *child = g_file_get_child_for_display_name(d->file, name, &e);
            if (child) {
                g_file_make_directory_async(child, G_PRIORITY_DEFAULT, NULL, on_made_dir, d);
                g_object_unref(child);
            } else {
                name_dlg_error(d, e->message);
                g_error_free(e);
            }
        }
    }
    g_free(name);
}

static void on_name_cancel(GtkButton *b, NameDlg *d)
{
    (void)b;
    if (!d->busy)
        gtk_window_destroy(GTK_WINDOW(d->win));
}

/* rename: file is renamed, current is its name; else a folder is made in file */
static void name_dialog(SfTab *tab, gboolean rename, GFile *file, const char *current,
                        gboolean is_dir)
{
    SfWindow *st = tab->win;
    NameDlg *d = g_new0(NameDlg, 1);
    d->tab = tab_ref(tab);
    d->file = g_object_ref(file);
    d->rename = rename;
    d->original = g_strdup(current);

    GtkWidget *body = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
    d->entry = gtk_entry_new();
    gtk_editable_set_text(GTK_EDITABLE(d->entry), current);
    gtk_entry_set_activates_default(GTK_ENTRY(d->entry), FALSE);
    g_signal_connect(d->entry, "activate", G_CALLBACK(on_name_ok), d);
    d->error = gtk_label_new(NULL);
    gtk_label_set_xalign(GTK_LABEL(d->error), 0.0f);
    gtk_label_set_wrap(GTK_LABEL(d->error), TRUE);
    gtk_widget_add_css_class(d->error, "sf-dlg-error");
    gtk_widget_set_visible(d->error, FALSE);
    gtk_box_append(GTK_BOX(body), d->entry);
    gtk_box_append(GTK_BOX(body), d->error);

    char *heading = rename ? g_strdup_printf("Rename “%s”", current) : g_strdup("New folder");
    GtkWidget *buttons;
    d->win = dialog_new(st, rename ? "Rename" : "New folder", heading, body, &buttons);
    g_free(heading);
    GtkWidget *cancel = dialog_button(buttons, "_Cancel", NULL);
    g_signal_connect(cancel, "clicked", G_CALLBACK(on_name_cancel), d);
    d->ok = dialog_button(buttons, rename ? "_Rename" : "C_reate", "suggested-action");
    g_signal_connect(d->ok, "clicked", G_CALLBACK(on_name_ok), d);
    g_signal_connect(d->win, "close-request", G_CALLBACK(on_name_close), d);
    g_object_set_data_full(G_OBJECT(d->win), "sf-name-dlg", d, name_dlg_free);
    gtk_window_present(GTK_WINDOW(d->win));

    /* select the name without its extension, ready to type over */
    gtk_widget_grab_focus(d->entry);
    const char *dot = (!rename || is_dir) ? NULL : strrchr(current, '.');
    int end = dot && dot != current ? (int)g_utf8_pointer_to_offset(current, dot) : -1;
    gtk_editable_select_region(GTK_EDITABLE(d->entry), 0, end);
}

/* ------------------------------------------------------------------ */
/* Clipboard                                                          */

/*
 * Copied files go on the clipboard as a file list (text/uri-list for other
 * apps) and in the format GNOME file managers use, which also says whether
 * they were cut; pasting reads either.
 */

static void clipboard_set(SfWindow *st, GPtrArray *files, gboolean cut)
{
    if (files->len == 0) {
        g_ptr_array_unref(files);
        return;
    }
    GSList *list = NULL;
    GString *gnome = g_string_new(cut ? "cut" : "copy");
    GString *plain = g_string_new(NULL);
    for (guint i = files->len; i-- > 0; )
        list = g_slist_prepend(list, g_ptr_array_index(files, i));
    for (guint i = 0; i < files->len; i++) {
        char *uri = g_file_get_uri(g_ptr_array_index(files, i));
        char *name = g_file_get_parse_name(g_ptr_array_index(files, i));
        g_string_append_printf(gnome, "\n%s", uri);
        g_string_append_printf(plain, "%s%s", i ? "\n" : "", name);
        g_free(uri);
        g_free(name);
    }
    GdkFileList *fl = gdk_file_list_new_from_list(list);
    GBytes *bytes = g_bytes_new(gnome->str, gnome->len);
    GdkContentProvider *parts[3] = {
        gdk_content_provider_new_typed(GDK_TYPE_FILE_LIST, fl),
        gdk_content_provider_new_for_bytes("x-special/gnome-copied-files", bytes),
        gdk_content_provider_new_typed(G_TYPE_STRING, plain->str),
    };
    GdkContentProvider *provider = gdk_content_provider_new_union(parts, 3);
    gdk_clipboard_set_content(gtk_widget_get_clipboard(GTK_WIDGET(st->window)), provider);
    g_object_unref(provider);
    g_bytes_unref(bytes);
    g_boxed_free(GDK_TYPE_FILE_LIST, fl);
    g_string_free(gnome, TRUE);
    g_string_free(plain, TRUE);
    g_slist_free(list);
    g_ptr_array_unref(files);
}

static gboolean clipboard_has_files(SfWindow *st)
{
    GdkContentFormats *f = gdk_clipboard_get_formats(gtk_widget_get_clipboard(GTK_WIDGET(st->window)));
    return gdk_content_formats_contain_gtype(f, GDK_TYPE_FILE_LIST) ||
           gdk_content_formats_contain_mime_type(f, "text/uri-list") ||
           gdk_content_formats_contain_mime_type(f, "x-special/gnome-copied-files");
}

typedef struct {
    SfTab *tab;
    GFile *dest;
    char  *mime;
} PasteCtx;

static void paste_ctx_free(PasteCtx *p)
{
    tab_unref(p->tab);
    g_object_unref(p->dest);
    g_free(p->mime);
    g_free(p);
}

static void on_paste_data(GObject *source, GAsyncResult *res, gpointer data)
{
    PasteCtx *p = data;
    if (g_output_stream_splice_finish(G_OUTPUT_STREAM(source), res, NULL) < 0 || !tab_live(p->tab)) {
        paste_ctx_free(p);
        return;
    }
    GBytes *bytes = g_memory_output_stream_steal_as_bytes(G_MEMORY_OUTPUT_STREAM(source));
    gsize len;
    const char *raw = g_bytes_get_data(bytes, &len);
    char *text = g_strndup(raw ? raw : "", len);
    char **lines = g_strsplit(text, "\n", -1);
    gboolean gnome = g_str_equal(p->mime, "x-special/gnome-copied-files"), cut = FALSE;
    GPtrArray *files = files_array();
    for (int i = 0; lines[i]; i++) {
        char *line = g_strstrip(lines[i]);
        if (gnome && i == 0) {
            cut = g_str_equal(line, "cut");
            continue;
        }
        if (*line && *line != '#')
            g_ptr_array_add(files, g_file_new_for_uri(line));
    }
    SfWindow *st = p->tab->win;
    if (cut && files->len)  /* cut files are moved once; the clipboard is spent */
        gdk_clipboard_set_content(gtk_widget_get_clipboard(GTK_WIDGET(st->window)), NULL);
    job_start(st, cut ? OP_MOVE : OP_COPY, files, p->dest);
    g_strfreev(lines);
    g_free(text);
    g_bytes_unref(bytes);
    paste_ctx_free(p);
}

static void on_paste_read(GObject *source, GAsyncResult *res, gpointer data)
{
    PasteCtx *p = data;
    const char *mime = NULL;
    GInputStream *in = gdk_clipboard_read_finish(GDK_CLIPBOARD(source), res, &mime, NULL);
    if (!in) {
        paste_ctx_free(p);
        return;
    }
    p->mime = g_strdup(mime);
    GOutputStream *out = g_memory_output_stream_new_resizable();
    g_output_stream_splice_async(out, in,
        G_OUTPUT_STREAM_SPLICE_CLOSE_SOURCE | G_OUTPUT_STREAM_SPLICE_CLOSE_TARGET,
        G_PRIORITY_DEFAULT, NULL, on_paste_data, p);
    g_object_unref(out);
    g_object_unref(in);
}

static void paste_into(SfTab *tab, GFile *dest)
{
    static const char *mimes[] = { "x-special/gnome-copied-files", "text/uri-list", NULL };
    PasteCtx *p = g_new0(PasteCtx, 1);
    p->tab = tab_ref(tab);
    p->dest = g_object_ref(dest);
    gdk_clipboard_read_async(gtk_widget_get_clipboard(GTK_WIDGET(tab->win->window)), mimes,
                             G_PRIORITY_DEFAULT, NULL, on_paste_read, p);
}

/* ------------------------------------------------------------------ */
/* Drag and drop                                                      */

/*
 * Files can be dragged from the list to other apps and dropped from them:
 * on a folder row (into that folder), on empty list space (into the folder
 * shown), on a folder bar row, or on a tab icon. Hovering a tab while
 * dragging switches to it. Moving is the default within one file system,
 * copying across file systems; the compositor's Shift / Ctrl choice wins.
 */

/* The list item under (x, y) in the column view, if any. */
/* The item at (x, y) in the list area (the view is centred inside it). */
static GFileInfo *list_info_at(SfTab *tab, double x, double y, guint *pos, GtkWidget **cell)
{
    graphene_point_t p;
    if (!gtk_widget_compute_point(tab->list_area, GTK_WIDGET(tab->view),
                                  &GRAPHENE_POINT_INIT((float)x, (float)y), &p))
        return NULL;
    GtkWidget *w = gtk_widget_contains(GTK_WIDGET(tab->view), p.x, p.y)
                 ? gtk_widget_pick(GTK_WIDGET(tab->view), p.x, p.y, GTK_PICK_DEFAULT) : NULL;
    for (; w && w != GTK_WIDGET(tab->view); w = gtk_widget_get_parent(w)) {
        GtkListItem *item = g_object_get_data(G_OBJECT(w), "sf-item");
        if (item && gtk_list_item_get_item(item)) {
            if (pos)
                *pos = gtk_list_item_get_position(item);
            if (cell)
                *cell = w;
            return gtk_list_item_get_item(item);
        }
    }
    return NULL;
}

static void drop_highlight(SfWindow *st, GtkWidget *w)
{
    if (st->drop_hl == w)
        return;
    if (st->drop_hl) {
        gtk_widget_remove_css_class(st->drop_hl, "sf-drop");
        g_object_remove_weak_pointer(G_OBJECT(st->drop_hl), (gpointer *)&st->drop_hl);
        st->drop_hl = NULL;
    }
    if (w) {
        st->drop_hl = w;
        g_object_add_weak_pointer(G_OBJECT(w), (gpointer *)&st->drop_hl);
        gtk_widget_add_css_class(w, "sf-drop");
    }
}

static GPtrArray *drop_files(const GValue *value)
{
    if (!value || !G_VALUE_HOLDS(value, GDK_TYPE_FILE_LIST))
        return NULL;
    GPtrArray *files = files_array();
    GSList *list = gdk_file_list_get_files(g_value_get_boxed(value));
    for (GSList *l = list; l; l = l->next)
        g_ptr_array_add(files, g_object_ref(l->data));
    g_slist_free(list);
    return files;
}

static char *fs_id(GFile *f)
{
    GFileInfo *info = g_file_query_info(f, G_FILE_ATTRIBUTE_ID_FILESYSTEM,
                                        G_FILE_QUERY_INFO_NONE, NULL, NULL);
    char *id = info ? g_strdup(g_file_info_get_attribute_string(info, G_FILE_ATTRIBUTE_ID_FILESYSTEM))
                    : NULL;
    g_clear_object(&info);
    return id;
}

/* What dropping the dragged files into dest would do (0: nothing). */
static GdkDragAction drop_choose(GtkDropTarget *target, const GValue *value, GFile *dest)
{
    if (!dest)
        return 0;
    GdkDrop *drop = gtk_drop_target_get_current_drop(target);
    GdkDragAction actions = drop ? gdk_drop_get_actions(drop) : (GDK_ACTION_COPY | GDK_ACTION_MOVE);
    actions &= GDK_ACTION_COPY | GDK_ACTION_MOVE;
    GPtrArray *files = drop_files(value ? value : gtk_drop_target_get_value(target));
    if (!files)
        return actions & GDK_ACTION_COPY ? GDK_ACTION_COPY : actions;
    gboolean all_here = TRUE;
    for (guint i = 0; i < files->len; i++) {
        GFile *f = g_ptr_array_index(files, i);
        if (g_file_equal(f, dest) || g_file_has_prefix(dest, f)) {
            g_ptr_array_unref(files);
            return 0;  /* a folder into itself */
        }
        GFile *parent = g_file_get_parent(f);
        if (!files_equal(parent, dest))
            all_here = FALSE;
        g_clear_object(&parent);
    }
    GdkDragAction a;
    if (gdk_drag_action_is_unique(actions)) {
        a = actions;
    } else {
        char *s = fs_id(g_ptr_array_index(files, 0)), *d = fs_id(dest);
        a = s && d && g_str_equal(s, d) ? GDK_ACTION_MOVE : GDK_ACTION_COPY;
        g_free(s);
        g_free(d);
        if (!(a & actions))
            a = actions & GDK_ACTION_COPY ? GDK_ACTION_COPY : actions;
    }
    g_ptr_array_unref(files);
    if (all_here && a == GDK_ACTION_MOVE)
        return 0;  /* already there */
    return a;
}

static gboolean drop_run(SfWindow *st, GtkDropTarget *target, const GValue *value, GFile *dest)
{
    GdkDragAction a = drop_choose(target, value, dest);
    GPtrArray *files = a ? drop_files(value) : NULL;
    if (!files)
        return FALSE;
    job_start(st, a == GDK_ACTION_MOVE ? OP_MOVE : OP_COPY, files, dest);
    return TRUE;
}

static GtkDropTarget *file_drop_target_new(void)
{
    GtkDropTarget *t = gtk_drop_target_new(GDK_TYPE_FILE_LIST, GDK_ACTION_COPY | GDK_ACTION_MOVE);
    gtk_drop_target_set_preload(t, TRUE);
    return t;
}

/* --- the file list --- */

static GFile *list_drop_dest(SfTab *tab, double x, double y, GtkWidget **row)
{
    GtkWidget *cell = NULL;
    GFileInfo *info = list_info_at(tab, x, y, NULL, &cell);
    *row = NULL;
    if (info && info_is_dir(info)) {
        /* cell content → GtkColumnViewCell → GtkColumnViewRow widget */
        GtkWidget *p = gtk_widget_get_parent(cell);
        *row = p ? gtk_widget_get_parent(p) : NULL;
        return info_file(info);
    }
    return tab_dir(tab);
}

static GdkDragAction on_list_drop_motion(GtkDropTarget *t, double x, double y, SfTab *tab)
{
    if (!tab_live(tab) || !tab->root)
        return 0;
    GtkWidget *row;
    GFile *dest = list_drop_dest(tab, x, y, &row);
    GdkDragAction a = drop_choose(t, NULL, dest);
    if (!a && row) {  /* not into this folder: maybe into the one shown */
        row = NULL;
        dest = tab_dir(tab);
        a = drop_choose(t, NULL, dest);
    }
    drop_highlight(tab->win, a ? row : NULL);
    return a;
}

static void on_any_drop_leave(GtkDropTarget *t, SfWindow *st)
{
    (void)t;
    drop_highlight(st, NULL);
}

static gboolean on_list_drop(GtkDropTarget *t, const GValue *value, double x, double y, SfTab *tab)
{
    if (!tab_live(tab) || !tab->root)
        return FALSE;
    drop_highlight(tab->win, NULL);
    GtkWidget *row;
    GFile *dest = list_drop_dest(tab, x, y, &row);
    if (!drop_choose(t, value, dest))
        dest = tab_dir(tab);
    return drop_run(tab->win, t, value, dest);
}

/* --- dragging from the list: one source per cell --- */

static SfTab *cell_tab(GtkWidget *cell)
{
    GtkWidget *view = gtk_widget_get_ancestor(cell, GTK_TYPE_COLUMN_VIEW);
    return view ? g_object_get_data(G_OBJECT(view), "sf-tab") : NULL;
}

static GdkContentProvider *on_cell_drag_prepare(GtkDragSource *src, double x, double y, gpointer data)
{
    (void)x; (void)y; (void)data;
    GtkWidget *cell = gtk_event_controller_get_widget(GTK_EVENT_CONTROLLER(src));
    GtkListItem *item = g_object_get_data(G_OBJECT(cell), "sf-item");
    SfTab *tab = cell_tab(cell);
    if (!item || !gtk_list_item_get_item(item) || !tab_live(tab))
        return NULL;
    guint pos = gtk_list_item_get_position(item);
    GtkSelectionModel *sel = GTK_SELECTION_MODEL(tab->selection);
    if (!gtk_selection_model_is_selected(sel, pos))
        gtk_selection_model_select_item(sel, pos, TRUE);
    GPtrArray *files = selected_files(tab);
    GSList *list = NULL;
    for (guint i = files->len; i-- > 0; )
        list = g_slist_prepend(list, g_ptr_array_index(files, i));
    GdkFileList *fl = gdk_file_list_new_from_list(list);
    GdkContentProvider *p = gdk_content_provider_new_typed(GDK_TYPE_FILE_LIST, fl);
    g_boxed_free(GDK_TYPE_FILE_LIST, fl);
    g_slist_free(list);
    g_ptr_array_unref(files);
    return p;
}

static void on_cell_drag_begin(GtkDragSource *src, GdkDrag *drag, gpointer data)
{
    (void)drag; (void)data;
    GtkWidget *cell = gtk_event_controller_get_widget(GTK_EVENT_CONTROLLER(src));
    GtkListItem *item = g_object_get_data(G_OBJECT(cell), "sf-item");
    GFileInfo *info = item ? gtk_list_item_get_item(item) : NULL;
    GIcon *gicon = info ? g_file_info_get_icon(info) : NULL;
    if (info && g_file_info_get_file_type(info) == G_FILE_TYPE_DIRECTORY &&
        folder_paintable(16)) {  /* 32 px: drawn at twice the size */
        gtk_drag_source_set_icon(src, folder_paintable(16), 16, 16);
        return;
    }
    if (!gicon)
        return;
    GtkIconPaintable *icon = gtk_icon_theme_lookup_by_gicon(
        gtk_icon_theme_get_for_display(gtk_widget_get_display(cell)), gicon, 32, 1,
        GTK_TEXT_DIR_NONE, 0);
    gtk_drag_source_set_icon(src, GDK_PAINTABLE(icon), 16, 16);
    g_object_unref(icon);
}

/* Every cell's content knows its list item and can start a drag. */
static void cell_prepare(GtkWidget *child, GtkListItem *item)
{
    g_object_set_data(G_OBJECT(child), "sf-item", item);
    GtkDragSource *drag = gtk_drag_source_new();
    gtk_drag_source_set_actions(drag, GDK_ACTION_COPY | GDK_ACTION_MOVE);
    g_signal_connect(drag, "prepare", G_CALLBACK(on_cell_drag_prepare), NULL);
    g_signal_connect(drag, "drag-begin", G_CALLBACK(on_cell_drag_begin), NULL);
    gtk_widget_add_controller(child, GTK_EVENT_CONTROLLER(drag));
}

/* --- folder bars --- */

static GFile *bar_file_at(SfBar *bar, double y, GtkWidget **row_out)
{
    GtkListBoxRow *row = gtk_list_box_get_row_at_y(bar->list, (int)y);
    *row_out = GTK_WIDGET(row);
    if (!row)
        return NULL;
    GFileInfo *info = g_list_model_get_item(bar->model, gtk_list_box_row_get_index(row));
    if (!info)
        return NULL;
    GFile *f = info_file(info);  /* the info holds it; the model holds the info */
    g_object_unref(info);
    return f;
}

static GdkDragAction on_bar_drop_motion(GtkDropTarget *t, double x, double y, SfBar *bar)
{
    (void)x;
    if (!tab_live(bar->tab))
        return 0;
    GtkWidget *row;
    GFile *dest = bar_file_at(bar, y, &row);
    GdkDragAction a = drop_choose(t, NULL, dest);
    drop_highlight(bar->tab->win, a ? row : NULL);
    return a;
}

static gboolean on_bar_drop(GtkDropTarget *t, const GValue *value, double x, double y, SfBar *bar)
{
    (void)x;
    if (!tab_live(bar->tab))
        return FALSE;
    drop_highlight(bar->tab->win, NULL);
    GtkWidget *row;
    GFile *dest = bar_file_at(bar, y, &row);
    return dest && drop_run(bar->tab->win, t, value, dest);
}

/* Middle-click on a folder in a bar opens it as a new tab, and switches to it. */
static void on_bar_middle(GtkGestureClick *g, int n, double x, double y, SfBar *bar)
{
    (void)n; (void)x;
    if (!tab_live(bar->tab))
        return;
    GtkWidget *row;
    GFile *f = bar_file_at(bar, y, &row);
    if (!f)
        return;
    gtk_gesture_set_state(GTK_GESTURE(g), GTK_EVENT_SEQUENCE_CLAIMED);
    select_tab(tab_new(bar->tab->win, TAB_FOLDER, f, NULL, NULL, FALSE));
}

static void bar_add_dnd(SfBar *bar)
{
    GtkDropTarget *t = file_drop_target_new();
    g_signal_connect(t, "enter", G_CALLBACK(on_bar_drop_motion), bar);
    g_signal_connect(t, "motion", G_CALLBACK(on_bar_drop_motion), bar);
    g_signal_connect(t, "leave", G_CALLBACK(on_any_drop_leave), bar->tab->win);
    g_signal_connect(t, "drop", G_CALLBACK(on_bar_drop), bar);
    gtk_widget_add_controller(GTK_WIDGET(bar->list), GTK_EVENT_CONTROLLER(t));

    GtkGesture *middle = gtk_gesture_click_new();
    gtk_gesture_single_set_button(GTK_GESTURE_SINGLE(middle), GDK_BUTTON_MIDDLE);
    gtk_event_controller_set_propagation_phase(GTK_EVENT_CONTROLLER(middle), GTK_PHASE_CAPTURE);
    g_signal_connect(middle, "pressed", G_CALLBACK(on_bar_middle), bar);
    gtk_widget_add_controller(GTK_WIDGET(bar->list), GTK_EVENT_CONTROLLER(middle));
}

/* --- tab icons: drop into the tab's folder; hover to switch to it --- */

static gboolean spring_switch(gpointer data)
{
    SfWindow *st = data;
    st->spring_id = 0;
    if (tab_live(st->spring_tab))
        select_tab(st->spring_tab);
    st->spring_tab = NULL;
    return G_SOURCE_REMOVE;
}

static void spring_cancel(SfWindow *st)
{
    if (st->spring_id)
        g_source_remove(st->spring_id);
    st->spring_id = 0;
    st->spring_tab = NULL;
}

static GdkDragAction on_tab_drop_motion(GtkDropTarget *t, double x, double y, SfTab *tab)
{
    (void)x; (void)y;
    if (!tab_live(tab))
        return 0;
    SfWindow *st = tab->win;
    if (current_tab(st) != tab && st->spring_tab != tab) {
        spring_cancel(st);
        st->spring_tab = tab;
        st->spring_id = g_timeout_add(700, spring_switch, st);
    }
    GdkDragAction a = tab->root ? drop_choose(t, NULL, tab_dir(tab)) : 0;
    drop_highlight(st, a ? tab->row : NULL);
    return a;
}

static void on_tab_drop_leave(GtkDropTarget *t, SfTab *tab)
{
    (void)t;
    if (tab->win->spring_tab == tab)
        spring_cancel(tab->win);
    drop_highlight(tab->win, NULL);
}

static gboolean on_tab_drop(GtkDropTarget *t, const GValue *value, double x, double y, SfTab *tab)
{
    (void)x; (void)y;
    if (!tab_live(tab) || !tab->root)
        return FALSE;
    spring_cancel(tab->win);
    drop_highlight(tab->win, NULL);
    return drop_run(tab->win, t, value, tab_dir(tab));
}

/* ------------------------------------------------------------------ */
/* Context menu of the file list                                      */

static void menu_add(GMenu *section, const char *label, const char *action, const char *accel)
{
    GMenuItem *item = g_menu_item_new(label, action);
    if (accel)
        g_menu_item_set_attribute(item, "accel", "s", accel);
    g_menu_append_item(section, item);
    g_object_unref(item);
}

static void menu_add_section(GMenu *menu, GMenu *section)
{
    g_menu_append_section(menu, NULL, G_MENU_MODEL(section));
    g_object_unref(section);
}

/* "name-asc", "size-desc", ...: the sort action's state and targets. */
static char *sort_state(int col, gboolean desc)
{
    return g_strdup_printf("%s-%s", sort_keys[col], desc ? "desc" : "asc");
}

/* The column under x (in the list's coordinates): 0 name ... 3 modified. */
static int column_at(SfTab *tab, double x)
{
    int edge = tab->list_width;
    for (int k = 3; k >= 1; k--) {
        edge -= col_width[k];
        if (x >= edge)
            return k;
    }
    return 0;
}

/* Sorting for the column that was right-clicked: ascending or descending,
 * appended as one section headed by the column's name. */
static void menu_add_sort(GMenu *menu, int col)
{
    static const char *titles[4] = { "Name", "Type", "Size", "Modified" };
    GMenu *s = g_menu_new();
    for (int desc = 0; desc < 2; desc++) {
        char *target = sort_state(col, desc);
        char *action = g_strdup_printf("sf.sort::%s", target);
        menu_add(s, desc ? "Sort _descending" : "Sort _ascending", action, NULL);
        g_free(action);
        g_free(target);
    }
    g_menu_append_section(menu, titles[col], G_MENU_MODEL(s));
    g_object_unref(s);
}

/* Right-click: select what was clicked (unless it already is), then the menu. */
static void on_list_menu(GtkGestureClick *g, int n, double x, double y, SfTab *tab)
{
    (void)n;
    if (!tab_live(tab) || !tab->root)
        return;
    gtk_gesture_set_state(GTK_GESTURE(g), GTK_EVENT_SEQUENCE_CLAIMED);
    GtkSelectionModel *sel = GTK_SELECTION_MODEL(tab->selection);
    guint pos;
    if (list_info_at(tab, x, y, &pos, NULL)) {
        if (!gtk_selection_model_is_selected(sel, pos))
            gtk_selection_model_select_item(sel, pos, TRUE);
    } else {
        gtk_selection_model_unselect_all(sel);
    }
    actions_update(tab->win);

    GMenu *menu = g_menu_new(), *s;
    if (selected_count(tab) > 0) {
        s = g_menu_new();
        menu_add(s, "_Open", "sf.open", "Return");
        menu_add(s, "Open _with…", "sf.open-with", NULL);
        menu_add(s, "Open in new _tab", "sf.open-tab", NULL);
        menu_add_section(menu, s);
        s = g_menu_new();
        menu_add(s, "Cu_t", "sf.cut", "<Control>x");
        menu_add(s, "_Copy", "sf.copy", "<Control>c");
        menu_add(s, "_Paste", "sf.paste", "<Control>v");
        menu_add_section(menu, s);
        s = g_menu_new();
        menu_add(s, "_Rename…", "sf.rename", "F2");
        menu_add(s, "_Delete…", "sf.delete", "Delete");
        menu_add_section(menu, s);
        s = g_menu_new();
        menu_add(s, "Copy _location", "sf.copy-path", NULL);
        menu_add_section(menu, s);
    } else {
        s = g_menu_new();
        menu_add(s, "_New folder…", "sf.new-folder", "<Control><Shift>n");
        menu_add(s, "_Paste", "sf.paste", "<Control>v");
        menu_add_section(menu, s);
        s = g_menu_new();
        menu_add(s, "Copy _location", "sf.copy-path", NULL);
        menu_add(s, "Show _hidden files", "sf.hidden", "<Control>h");
        menu_add_section(menu, s);
    }
    menu_add_sort(menu, column_at(tab, x));

    gtk_popover_menu_set_menu_model(GTK_POPOVER_MENU(tab->menu), G_MENU_MODEL(menu));
    g_object_unref(menu);
    graphene_point_t p;
    if (!gtk_widget_compute_point(tab->list_area, tab->browse,
                                  &GRAPHENE_POINT_INIT((float)x, (float)y), &p))
        return;
    GdkRectangle r = { (int)p.x, (int)p.y, 1, 1 };
    gtk_popover_set_pointing_to(GTK_POPOVER(tab->menu), &r);
    gtk_popover_popup(GTK_POPOVER(tab->menu));
}

/* Middle-click on a folder in the list opens it as a new tab, and switches to it. */
static void on_list_middle(GtkGestureClick *g, int n, double x, double y, SfTab *tab)
{
    (void)n;
    if (!tab_live(tab))
        return;
    GFileInfo *info = list_info_at(tab, x, y, NULL, NULL);
    if (!info || !info_is_dir(info))
        return;
    gtk_gesture_set_state(GTK_GESTURE(g), GTK_EVENT_SEQUENCE_CLAIMED);
    select_tab(tab_new(tab->win, TAB_FOLDER, info_file(info), NULL, NULL, FALSE));
}

/* ------------------------------------------------------------------ */
/* File list                                                          */

static gboolean list_filter_func(gpointer item, gpointer data)
{
    (void)data;
    return show_hidden || !info_hidden(item);
}

static int folders_first(gconstpointer a, gconstpointer b, gpointer data)
{
    (void)data;
    return ordering((int)info_is_dir((GFileInfo *)b) - (int)info_is_dir((GFileInfo *)a));
}

static int type_compare(gconstpointer a, gconstpointer b, gpointer data)
{
    (void)data;
    GFileInfo *ia = (GFileInfo *)a, *ib = (GFileInfo *)b;
    int c = g_utf8_collate(type_description(g_file_info_get_content_type(ia)),
                           type_description(g_file_info_get_content_type(ib)));
    return c ? ordering(c) : name_compare(a, b, NULL);
}

static int size_compare(gconstpointer a, gconstpointer b, gpointer data)
{
    (void)data;
    GFileInfo *ia = (GFileInfo *)a, *ib = (GFileInfo *)b;
    goffset sa = info_is_dir(ia) ? -1 : g_file_info_get_size(ia);
    goffset sb = info_is_dir(ib) ? -1 : g_file_info_get_size(ib);
    return sa != sb ? ordering(sa < sb ? -1 : 1) : name_compare(a, b, NULL);
}

static gint64 info_mtime(GFileInfo *info)
{
    return g_file_info_get_attribute_uint64(info, G_FILE_ATTRIBUTE_TIME_MODIFIED);
}

static int date_compare(gconstpointer a, gconstpointer b, gpointer data)
{
    (void)data;
    gint64 ta = info_mtime((GFileInfo *)a), tb = info_mtime((GFileInfo *)b);
    return ta != tb ? ordering(ta < tb ? -1 : 1) : name_compare(a, b, NULL);
}

static void name_setup(GtkSignalListItemFactory *f, GtkListItem *item, gpointer data)
{
    (void)f; (void)data;
    GtkWidget *box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    GtkWidget *image = gtk_image_new();
    gtk_image_set_pixel_size(GTK_IMAGE(image), 16);
    GtkWidget *label = gtk_label_new(NULL);
    gtk_label_set_xalign(GTK_LABEL(label), 0.0f);
    gtk_label_set_ellipsize(GTK_LABEL(label), PANGO_ELLIPSIZE_END);
    gtk_box_append(GTK_BOX(box), image);
    gtk_box_append(GTK_BOX(box), label);
    gtk_list_item_set_child(item, box);
    cell_prepare(box, item);
}

static void name_bind(GtkSignalListItemFactory *f, GtkListItem *item, gpointer data)
{
    (void)f; (void)data;
    GFileInfo *info = gtk_list_item_get_item(item);
    GtkWidget *box = gtk_list_item_get_child(item);
    GtkWidget *image = gtk_widget_get_first_child(box);
    GtkWidget *label = gtk_widget_get_next_sibling(image);
    set_file_icon(image, info, 16);
    gtk_label_set_text(GTK_LABEL(label), g_file_info_get_display_name(info));
    if (g_file_info_get_is_symlink(info))
        gtk_widget_add_css_class(label, "sf-link");
    else
        gtk_widget_remove_css_class(label, "sf-link");
}

static void label_setup(GtkSignalListItemFactory *f, GtkListItem *item, gpointer data)
{
    (void)f;
    GtkWidget *label = gtk_label_new(NULL);
    gtk_label_set_xalign(GTK_LABEL(label), GPOINTER_TO_INT(data) ? 1.0f : 0.0f);
    gtk_label_set_ellipsize(GTK_LABEL(label), PANGO_ELLIPSIZE_END);
    gtk_widget_add_css_class(label, "sf-dim");
    gtk_list_item_set_child(item, label);
    cell_prepare(label, item);
}

static void type_bind(GtkSignalListItemFactory *f, GtkListItem *item, gpointer data)
{
    (void)f; (void)data;
    GFileInfo *info = gtk_list_item_get_item(item);
    gtk_label_set_text(GTK_LABEL(gtk_list_item_get_child(item)),
                       info_is_dir(info) ? "Folder"
                       : type_description(g_file_info_get_content_type(info)));
}

static void size_bind(GtkSignalListItemFactory *f, GtkListItem *item, gpointer data)
{
    (void)f; (void)data;
    GFileInfo *info = gtk_list_item_get_item(item);
    char *s = info_is_dir(info) ? g_strdup("") : g_format_size(g_file_info_get_size(info));
    gtk_label_set_text(GTK_LABEL(gtk_list_item_get_child(item)), s);
    g_free(s);
}

static void date_bind(GtkSignalListItemFactory *f, GtkListItem *item, gpointer data)
{
    (void)f; (void)data;
    GFileInfo *info = gtk_list_item_get_item(item);
    GDateTime *dt = g_file_info_has_attribute(info, G_FILE_ATTRIBUTE_TIME_MODIFIED)
                  ? g_file_info_get_modification_date_time(info) : NULL;
    char *s = format_list_date(dt);
    gtk_label_set_text(GTK_LABEL(gtk_list_item_get_child(item)), s);
    g_free(s);
    if (dt)
        g_date_time_unref(dt);
}

static GtkColumnViewColumn *add_column(GtkColumnView *view, const char *title,
                                       GCallback setup, GCallback bind, gpointer data,
                                       GCompareDataFunc compare, int width)
{
    GtkListItemFactory *factory = gtk_signal_list_item_factory_new();
    g_signal_connect(factory, "setup", setup, data);
    g_signal_connect(factory, "bind", bind, data);
    GtkColumnViewColumn *col = gtk_column_view_column_new(title, factory);
    GtkSorter *sorter = GTK_SORTER(gtk_custom_sorter_new(compare, NULL, NULL));
    gtk_column_view_column_set_sorter(col, sorter);
    g_object_unref(sorter);
    gtk_column_view_column_set_resizable(col, TRUE);
    if (width > 0)
        gtk_column_view_column_set_fixed_width(col, width);
    else
        gtk_column_view_column_set_expand(col, TRUE);
    gtk_column_view_append_column(view, col);
    g_object_unref(col);
    return col;
}

/* Space at each side of the file list, so a highlighted row stands clear of
 * the edges; set on the view itself so the columns fit inside it. */
#define LIST_INSET 12

/*
 * No column headers: sorting is in the right-click menu, and a grip at the
 * left of each fixed column shows on hover and drags to resize it (in all
 * tabs; the name column takes what is left).
 */
static void cols_place(SfTab *tab)
{
    int x = tab->list_width - LIST_INSET;
    for (int k = 3; k >= 1; k--) {
        x -= col_width[k];
        gtk_widget_set_margin_start(tab->grips[k - 1], MAX(0, x - 4));
    }
}

static void on_cols_resize(GtkDrawingArea *area, int w, int h, SfTab *tab)
{
    (void)area; (void)h;
    tab->list_width = w;
    cols_place(tab);
}

static void cols_apply(SfWindow *st)
{
    for (int i = 0; ; i++) {
        SfTab *tab = tab_at(st, i);
        if (!tab)
            break;
        if (!tab_live(tab))
            continue;
        for (int k = 1; k < 4; k++)
            gtk_column_view_column_set_fixed_width(tab->cols[k], col_width[k]);
        cols_place(tab);
    }
}

static void on_colgrip_begin(GtkGestureDrag *g, double x, double y, SfWindow *st)
{
    (void)x; (void)y;
    GtkWidget *w = gtk_event_controller_get_widget(GTK_EVENT_CONTROLLER(g));
    st->drag_width = col_width[GPOINTER_TO_INT(g_object_get_data(G_OBJECT(w), "sf-col"))];
    st->drag_x0 = gesture_root_x(GTK_GESTURE(g));
}

static void on_colgrip_update(GtkGestureDrag *g, double dx, double dy, SfWindow *st)
{
    (void)dx; (void)dy;
    GtkWidget *w = gtk_event_controller_get_widget(GTK_EVENT_CONTROLLER(g));
    int k = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(w), "sf-col"));
    /* dragging the grip left widens the column to its right */
    int width = CLAMP(st->drag_width - (int)(gesture_root_x(GTK_GESTURE(g)) - st->drag_x0),
                      COL_WIDTH_MIN, COL_WIDTH_MAX);
    if (width != col_width[k]) {
        col_width[k] = width;
        cols_apply(st);
    }
}

static void on_colgrip_end(GtkGestureDrag *g, double dx, double dy, SfWindow *st)
{
    (void)g; (void)dx; (void)dy; (void)st;
    settings_save();
}

static GtkWidget *colgrip_new(SfTab *tab, int col)
{
    GtkWidget *line = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_widget_set_halign(line, GTK_ALIGN_CENTER);
    gtk_widget_set_vexpand(line, TRUE);
    GtkWidget *grip = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_widget_add_css_class(grip, "sf-colgrip");
    gtk_widget_set_size_request(grip, 9, -1);
    gtk_widget_set_halign(grip, GTK_ALIGN_START);
    gtk_widget_set_valign(grip, GTK_ALIGN_FILL);
    gtk_widget_set_cursor_from_name(grip, "col-resize");
    gtk_box_append(GTK_BOX(grip), line);
    g_object_set_data(G_OBJECT(grip), "sf-col", GINT_TO_POINTER(col));
    GtkGesture *drag = gtk_gesture_drag_new();
    g_signal_connect(drag, "drag-begin", G_CALLBACK(on_colgrip_begin), tab->win);
    g_signal_connect(drag, "drag-update", G_CALLBACK(on_colgrip_update), tab->win);
    g_signal_connect(drag, "drag-end", G_CALLBACK(on_colgrip_end), tab->win);
    gtk_widget_add_controller(grip, GTK_EVENT_CONTROLLER(drag));
    return grip;
}

/* Select the file we were asked to, once the list has it. */
static void list_try_select(SfTab *tab)
{
    if (!tab->pending_select)
        return;
    guint n = g_list_model_get_n_items(tab->sorted);
    for (guint i = 0; i < n; i++) {
        GFileInfo *info = g_list_model_get_item(tab->sorted, i);
        gboolean hit = files_equal(info_file(info), tab->pending_select);
        g_object_unref(info);
        if (hit) {
            gtk_column_view_scroll_to(tab->view, i, NULL,
                                      GTK_LIST_SCROLL_SELECT | GTK_LIST_SCROLL_FOCUS, NULL);
            g_clear_object(&tab->pending_select);
            return;
        }
    }
    if (!gtk_directory_list_is_loading(tab->dirlist))
        g_clear_object(&tab->pending_select);  /* it is not there */
}

static void list_update_status(SfTab *tab)
{
    const GError *err = gtk_directory_list_get_error(tab->dirlist);
    const char *text = NULL;
    char *msg = NULL;
    if (err)
        text = msg = g_strdup_printf("Can't open this folder: %s", err->message);
    else if (!gtk_directory_list_is_loading(tab->dirlist) &&
             g_list_model_get_n_items(tab->sorted) == 0)
        text = "This folder is empty";
    gtk_label_set_text(GTK_LABEL(tab->list_status), text ? text : "");
    gtk_widget_set_visible(tab->list_status, text != NULL);
    g_free(msg);
}

static void on_list_loading(GtkDirectoryList *dl, GParamSpec *pspec, SfTab *tab)
{
    (void)dl; (void)pspec;
    if (!tab_live(tab))
        return;
    list_try_select(tab);
    list_update_status(tab);
}

static void on_list_items_changed(GListModel *model, guint pos, guint removed,
                                  guint added, SfTab *tab)
{
    (void)model; (void)pos; (void)removed; (void)added;
    if (!tab_live(tab))
        return;
    list_try_select(tab);
    list_update_status(tab);
}

static void on_selection_changed(GtkSelectionModel *model, guint pos, guint n, SfTab *tab)
{
    (void)model; (void)pos; (void)n;
    if (!tab_live(tab))
        return;
    details_update(tab);
    if (current_tab(tab->win) == tab)
        actions_update(tab->win);
}

static void on_launched(GObject *source, GAsyncResult *res, gpointer data)
{
    (void)data;
    GError *err = NULL;
    if (!gtk_file_launcher_launch_finish(GTK_FILE_LAUNCHER(source), res, &err)) {
        if (!g_error_matches(err, GTK_DIALOG_ERROR, GTK_DIALOG_ERROR_DISMISSED))
            g_warning("could not open file: %s", err->message);
        g_error_free(err);
    }
}

/* Double-click or Enter: open a folder in a new bar, a file in its app. */
static void on_list_activate(GtkColumnView *view, guint pos, SfTab *tab)
{
    (void)view;
    if (!tab_live(tab))
        return;
    GFileInfo *info = g_list_model_get_item(tab->sorted, pos);
    if (!info)
        return;
    GFile *file = info_file(info);
    if (info_is_dir(info))
        tab_open_folder(tab, file);
    else if (file)
        launch_file(tab->win, file, FALSE);
    g_object_unref(info);
}

static gboolean on_list_key(GtkEventControllerKey *c, guint keyval, guint keycode,
                            GdkModifierType state, SfTab *tab)
{
    (void)c; (void)keycode;
    if (keyval == GDK_KEY_BackSpace && !(state & GDK_MODIFIER_MASK)) {
        tab_up(tab);
        return TRUE;
    }
    return FALSE;
}

static GtkWidget *file_list_new(SfTab *tab)
{
    tab->dirlist = gtk_directory_list_new(LIST_ATTRS, NULL);
    tab->filter = GTK_FILTER(gtk_custom_filter_new(list_filter_func, NULL, NULL));
    GtkFilterListModel *filtered = gtk_filter_list_model_new(
        G_LIST_MODEL(tab->dirlist), tab->filter);  /* takes the filter */

    tab->view = GTK_COLUMN_VIEW(gtk_column_view_new(NULL));
    gtk_column_view_set_reorderable(tab->view, FALSE);
    gtk_widget_add_css_class(GTK_WIDGET(tab->view), "sf-list");
    gtk_widget_set_margin_start(GTK_WIDGET(tab->view), LIST_INSET);
    gtk_widget_set_margin_end(GTK_WIDGET(tab->view), LIST_INSET);

    GtkMultiSorter *sorter = gtk_multi_sorter_new();
    gtk_multi_sorter_append(sorter, GTK_SORTER(gtk_custom_sorter_new(folders_first, NULL, NULL)));
    gtk_multi_sorter_append(sorter, g_object_ref(gtk_column_view_get_sorter(tab->view)));
    tab->sorted = G_LIST_MODEL(gtk_sort_list_model_new(G_LIST_MODEL(filtered), GTK_SORTER(sorter)));

    tab->selection = gtk_multi_selection_new(g_object_ref(tab->sorted));
    gtk_column_view_set_model(tab->view, GTK_SELECTION_MODEL(tab->selection));
    g_object_unref(tab->selection);   /* the view keeps it, and it the rest */
    g_object_unref(tab->sorted);

    tab->cols[0] = add_column(tab->view, "Name", G_CALLBACK(name_setup), G_CALLBACK(name_bind),
                              NULL, name_compare, 0);
    tab->cols[1] = add_column(tab->view, "Type", G_CALLBACK(label_setup), G_CALLBACK(type_bind),
                              GINT_TO_POINTER(0), type_compare, col_width[1]);
    tab->cols[2] = add_column(tab->view, "Size", G_CALLBACK(label_setup), G_CALLBACK(size_bind),
                              GINT_TO_POINTER(1), size_compare, col_width[2]);
    tab->cols[3] = add_column(tab->view, "Modified", G_CALLBACK(label_setup), G_CALLBACK(date_bind),
                              GINT_TO_POINTER(0), date_compare, col_width[3]);
    tab_apply_sort(tab);
    /* no header row: sorting is in the right-click menu */
    for (GtkWidget *c = gtk_widget_get_first_child(GTK_WIDGET(tab->view)); c;
         c = gtk_widget_get_next_sibling(c))
        if (g_str_equal(gtk_widget_get_css_name(c), "header"))
            gtk_widget_set_visible(c, FALSE);
    g_object_set_data(G_OBJECT(tab->view), "sf-tab", tab);

    g_signal_connect(tab->view, "activate", G_CALLBACK(on_list_activate), tab);
    g_signal_connect(tab->selection, "selection-changed", G_CALLBACK(on_selection_changed), tab);
    g_signal_connect(tab->sorted, "items-changed", G_CALLBACK(on_list_items_changed), tab);
    g_signal_connect(tab->dirlist, "notify::loading", G_CALLBACK(on_list_loading), tab);
    g_signal_connect(tab->dirlist, "notify::error", G_CALLBACK(on_list_loading), tab);

    GtkEventController *keys = gtk_event_controller_key_new();
    g_signal_connect(keys, "key-pressed", G_CALLBACK(on_list_key), tab);
    gtk_widget_add_controller(GTK_WIDGET(tab->view), keys);

    /* rows a little above the middle: the scroller is only as tall as they
     * are (scrolling once they don't fit), placed in the list area */
    GtkWidget *rows = gtk_scrolled_window_new();
    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(rows), GTK_WIDGET(tab->view));
    gtk_scrolled_window_set_propagate_natural_height(GTK_SCROLLED_WINDOW(rows), TRUE);
    GtkWidget *scroller = tab->list_area = bias_box_new(rows);
    gtk_widget_set_hexpand(scroller, TRUE);
    gtk_widget_set_vexpand(scroller, TRUE);
    gtk_widget_add_css_class(scroller, "sf-list-area");

    GtkGesture *menu = gtk_gesture_click_new();
    gtk_gesture_single_set_button(GTK_GESTURE_SINGLE(menu), GDK_BUTTON_SECONDARY);
    gtk_event_controller_set_propagation_phase(GTK_EVENT_CONTROLLER(menu), GTK_PHASE_CAPTURE);
    g_signal_connect(menu, "pressed", G_CALLBACK(on_list_menu), tab);
    gtk_widget_add_controller(scroller, GTK_EVENT_CONTROLLER(menu));

    GtkGesture *middle = gtk_gesture_click_new();
    gtk_gesture_single_set_button(GTK_GESTURE_SINGLE(middle), GDK_BUTTON_MIDDLE);
    gtk_event_controller_set_propagation_phase(GTK_EVENT_CONTROLLER(middle), GTK_PHASE_CAPTURE);
    g_signal_connect(middle, "pressed", G_CALLBACK(on_list_middle), tab);
    gtk_widget_add_controller(scroller, GTK_EVENT_CONTROLLER(middle));

    GtkDropTarget *drop = file_drop_target_new();
    g_signal_connect(drop, "enter", G_CALLBACK(on_list_drop_motion), tab);
    g_signal_connect(drop, "motion", G_CALLBACK(on_list_drop_motion), tab);
    g_signal_connect(drop, "leave", G_CALLBACK(on_any_drop_leave), tab->win);
    g_signal_connect(drop, "drop", G_CALLBACK(on_list_drop), tab);
    gtk_widget_add_controller(scroller, GTK_EVENT_CONTROLLER(drop));

    tab->list_status = gtk_label_new(NULL);
    gtk_widget_add_css_class(tab->list_status, "sf-status");
    gtk_label_set_wrap(GTK_LABEL(tab->list_status), TRUE);
    gtk_label_set_justify(GTK_LABEL(tab->list_status), GTK_JUSTIFY_CENTER);
    gtk_widget_set_halign(tab->list_status, GTK_ALIGN_CENTER);
    gtk_widget_set_valign(tab->list_status, GTK_ALIGN_CENTER);
    gtk_widget_set_can_target(tab->list_status, FALSE);
    gtk_widget_set_visible(tab->list_status, FALSE);

    GtkWidget *overlay = gtk_overlay_new();
    gtk_widget_add_css_class(overlay, "sf-list-frame");  /* rounded, stacked on the bars */
    gtk_widget_set_overflow(overlay, GTK_OVERFLOW_HIDDEN);
    gtk_overlay_set_child(GTK_OVERLAY(overlay), scroller);
    gtk_overlay_add_overlay(GTK_OVERLAY(overlay), tab->list_status);

    /* an invisible layer that reports the list's width, to place the grips */
    GtkWidget *ruler = gtk_drawing_area_new();
    gtk_widget_set_can_target(ruler, FALSE);
    g_signal_connect(ruler, "resize", G_CALLBACK(on_cols_resize), tab);
    gtk_overlay_add_overlay(GTK_OVERLAY(overlay), ruler);
    for (int k = 1; k < 4; k++) {
        tab->grips[k - 1] = colgrip_new(tab, k);
        gtk_overlay_add_overlay(GTK_OVERLAY(overlay), tab->grips[k - 1]);
    }
    return overlay;
}

/* ------------------------------------------------------------------ */
/* Details and preview                                                */

typedef struct {
    char    *content_type;
    char    *thumbnail;
    goffset  size;
    gboolean is_dir;
    int      hex_cols;   /* bytes per line of a hex dump, to fit the pane */
} PreviewJob;

/* Every way the file can be shown; the pane offers them as tabs. */
typedef struct {
    GdkTexture *texture;
    char       *text;
    char       *hex;
    int         count;   /* items in a folder, -1 if not counted */
    int         img_w, img_h;  /* an image's size in pixels, 0 if not an image */
} PreviewResult;

static void preview_job_free(gpointer data)
{
    PreviewJob *job = data;
    g_free(job->content_type);
    g_free(job->thumbnail);
    g_free(job);
}

static void preview_result_free(gpointer data)
{
    PreviewResult *r = data;
    g_clear_object(&r->texture);
    g_free(r->text);
    g_free(r->hex);
    g_free(r);
}

static gboolean looks_like_text(const char *content_type, goffset size)
{
    return g_content_type_is_a(content_type, "text/plain") ||
           (g_content_type_is_unknown(content_type) && size < 1024 * 1024);
}

/* "0000  48 65 6c 6c 6f 0a 00 00  Hello..." */
static char *hex_dump(const guchar *p, gsize n, int cols, goffset total)
{
    GString *s = g_string_sized_new(n * 5);
    for (gsize off = 0; off < n; off += cols) {
        g_string_append_printf(s, "%04" G_GSIZE_MODIFIER "x  ", off);
        for (int i = 0; i < cols; i++) {
            if (off + i < n)
                g_string_append_printf(s, "%02x ", p[off + i]);
            else
                g_string_append(s, "   ");
            if (i == 7 && cols > 8)
                g_string_append_c(s, ' ');
        }
        g_string_append_c(s, ' ');
        for (int i = 0; i < cols && off + i < n; i++)
            g_string_append_c(s, p[off + i] >= 0x20 && p[off + i] < 0x7f ? p[off + i] : '.');
        g_string_append_c(s, '\n');
    }
    if (total > (goffset)n) {
        char *shown = g_format_size(n), *all = g_format_size(total);
        g_string_append_printf(s, "\n… first %s of %s", shown, all);
        g_free(shown);
        g_free(all);
    }
    return g_string_free(s, FALSE);
}

/* Runs in a worker thread: whatever is slow about the preview. */
static void preview_thread(GTask *task, gpointer source, gpointer data, GCancellable *cancel)
{
    GFile *file = source;
    PreviewJob *job = data;
    PreviewResult *r = g_new0(PreviewResult, 1);
    r->count = -1;

    if (job->is_dir) {
        GFileEnumerator *e = g_file_enumerate_children(
            file, G_FILE_ATTRIBUTE_STANDARD_NAME, G_FILE_QUERY_INFO_NOFOLLOW_SYMLINKS,
            cancel, NULL);
        if (e) {
            int n = 0;
            GFileInfo *info;
            while (n < 1000000 && (info = g_file_enumerator_next_file(e, cancel, NULL))) {
                n++;
                g_object_unref(info);
            }
            r->count = n;
            g_object_unref(e);
        }
    }
    gboolean image = !job->is_dir && job->content_type &&
                     g_content_type_is_mime_type(job->content_type, "image/*");
    if (image) {
        /* the size from the header, even for images too big to show */
        char *path = g_file_get_path(file);
        if (path)
            gdk_pixbuf_get_file_info(path, &r->img_w, &r->img_h);
        /* the image itself, not a thumbnail: those are 256 pixels at most.
         * Vector images are drawn large, so they fill the preview sharply. */
        if (path && g_content_type_is_a(job->content_type, "image/svg+xml") &&
            job->size < IMAGE_PREVIEW_MAX) {
            GdkPixbuf *pb = gdk_pixbuf_new_from_file_at_scale(path, SVG_PREVIEW_SIZE,
                                                              SVG_PREVIEW_SIZE, TRUE, NULL);
            if (pb) {
                G_GNUC_BEGIN_IGNORE_DEPRECATIONS
                r->texture = gdk_texture_new_for_pixbuf(pb);
                G_GNUC_END_IGNORE_DEPRECATIONS
                g_object_unref(pb);
            }
        }
        if (!r->texture && job->size < IMAGE_PREVIEW_MAX)
            r->texture = gdk_texture_new_from_file(file, NULL);
        if (r->texture && r->img_w <= 0) {
            r->img_w = gdk_texture_get_width(r->texture);
            r->img_h = gdk_texture_get_height(r->texture);
        }
        g_free(path);
    }
    if (!r->texture && !job->is_dir && job->thumbnail)  /* PDFs, videos, ... */
        r->texture = gdk_texture_new_from_filename(job->thumbnail, NULL);
    if (!job->is_dir && job->content_type) {
        /* the start of the file: as text if it is text (SVG too), else in hex */
        GFileInputStream *in = job->size > 0 ? g_file_read(file, cancel, NULL) : NULL;
        if (in) {
            char *buf = g_malloc(TEXT_PREVIEW_BYTES + 1);
            gsize got = 0;
            g_input_stream_read_all(G_INPUT_STREAM(in), buf, TEXT_PREVIEW_BYTES,
                                    &got, cancel, NULL);
            if (got > 0 && looks_like_text(job->content_type, job->size) &&
                !memchr(buf, '\0', got))
                r->text = g_utf8_make_valid(buf, got);
            else if (got > 0)
                r->hex = hex_dump((guchar *)buf, MIN(got, HEX_PREVIEW_BYTES), job->hex_cols,
                                  job->size);
            g_free(buf);
            g_object_unref(in);
        }
    }
    g_task_return_pointer(task, r, preview_result_free);
}

/* The rounded, dark frame previews sit on, with child a little above its middle. */
static GtkWidget *preview_frame_new(GtkWidget *child)
{
    GtkWidget *frame = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_widget_set_vexpand(frame, TRUE);
    gtk_widget_set_hexpand(frame, TRUE);
    gtk_widget_set_overflow(frame, GTK_OVERFLOW_HIDDEN);
    gtk_widget_add_css_class(frame, "sf-preview-frame");
    GtkWidget *placed = bias_box_new(child);
    gtk_widget_set_vexpand(placed, TRUE);
    gtk_box_append(GTK_BOX(frame), placed);
    return frame;
}

static void preview_set(SfTab *tab, GtkWidget *child)
{
    GtkWidget *old;
    while ((old = gtk_widget_get_first_child(tab->preview)))
        gtk_box_remove(GTK_BOX(tab->preview), old);
    if (child)
        gtk_box_append(GTK_BOX(tab->preview), child);
}

static void details_reflow(SfTab *tab);
static void detail_row(GtkGrid *grid, int *row, const char *key, const char *value);

/* An image's size, slotted in right after Size once the worker found it. */
static void details_add_dimensions(SfTab *tab, int w, int h)
{
    int size_index = 0, row = 0;
    for (GtkWidget *c = gtk_widget_get_first_child(tab->detail_grid); c;
         c = gtk_widget_get_next_sibling(c)) {
        if (!g_object_get_data(G_OBJECT(c), "sf-value"))
            continue;
        row++;
        if (g_str_equal(gtk_label_get_text(GTK_LABEL(c)), "Size"))
            size_index = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(c), "sf-index"));
    }
    char *s = g_strdup_printf("%d × %d pixels", w, h);
    int at = row;
    detail_row(GTK_GRID(tab->detail_grid), &at, "Dimensions", s);
    g_free(s);
    for (GtkWidget *c = gtk_widget_get_first_child(tab->detail_grid); c;
         c = gtk_widget_get_next_sibling(c))
        if (GTK_IS_LABEL(c) && g_object_get_data(G_OBJECT(c), "sf-value") &&
            g_str_equal(gtk_label_get_text(GTK_LABEL(c)), "Dimensions"))
            g_object_set_data(G_OBJECT(c), "sf-index", GINT_TO_POINTER(size_index + 1));
    details_reflow(tab);
}

/*
 * The image preview: it fits the frame (never enlarged past its own pixels),
 * and the scroll wheel zooms in around the pointer, up to ZOOM_MAX times the
 * fitted size. Drag to pan; double-click to fit again.
 */
/* A texture drawn with a chosen filter: smooth when shrunk, blocky when an
 * image pixel covers several screen pixels, so zoomed-in pixels stay crisp. */
#define SF_TYPE_SCALED (sf_scaled_get_type())
G_DECLARE_FINAL_TYPE(SfScaled, sf_scaled, SF, SCALED, GObject)

struct _SfScaled {
    GObject          parent;
    GdkTexture      *texture;
    GskScalingFilter filter;
};

static void sf_scaled_snapshot(GdkPaintable *p, GdkSnapshot *snapshot, double w, double h)
{
    SfScaled *self = SF_SCALED(p);
    gtk_snapshot_append_scaled_texture(GTK_SNAPSHOT(snapshot), self->texture, self->filter,
                                       &GRAPHENE_RECT_INIT(0, 0, (float)w, (float)h));
}

static int sf_scaled_width(GdkPaintable *p)  { return gdk_texture_get_width(SF_SCALED(p)->texture); }
static int sf_scaled_height(GdkPaintable *p) { return gdk_texture_get_height(SF_SCALED(p)->texture); }

static void sf_scaled_paintable_init(GdkPaintableInterface *iface)
{
    iface->snapshot = sf_scaled_snapshot;
    iface->get_intrinsic_width = sf_scaled_width;
    iface->get_intrinsic_height = sf_scaled_height;
}

G_DEFINE_TYPE_WITH_CODE(SfScaled, sf_scaled, G_TYPE_OBJECT,
                        G_IMPLEMENT_INTERFACE(GDK_TYPE_PAINTABLE, sf_scaled_paintable_init))

static void sf_scaled_finalize(GObject *o)
{
    g_clear_object(&SF_SCALED(o)->texture);
    G_OBJECT_CLASS(sf_scaled_parent_class)->finalize(o);
}

static void sf_scaled_class_init(SfScaledClass *klass)
{
    G_OBJECT_CLASS(klass)->finalize = sf_scaled_finalize;
}

static void sf_scaled_init(SfScaled *self)
{
    self->filter = GSK_SCALING_FILTER_TRILINEAR;
}

static SfScaled *sf_scaled_new(GdkTexture *texture)
{
    SfScaled *self = g_object_new(SF_TYPE_SCALED, NULL);
    self->texture = g_object_ref(texture);
    return self;
}

static void sf_scaled_set_filter(SfScaled *self, GskScalingFilter filter)
{
    if (self->filter == filter)
        return;
    self->filter = filter;
    gdk_paintable_invalidate_contents(GDK_PAINTABLE(self));
}

#define ZOOM_MAX 16.0
#define ZOOM_MARGIN 16

typedef struct {
    GtkWidget *scroller, *picture;
    GtkWidget *label;          /* the zoom percentage, when there is no switcher */
    GtkStackPage *page;        /* its tab in the view switcher, if any */
    guint      label_id;
    SfScaled  *paintable;
    int     img_w;             /* the image's own width, for the percentage */
    int     tex_w, tex_h;
    int     view_w, view_h;    /* the frame's size */
    double  zoom;              /* 1 = fitted */
    double  px, py;            /* pointer, in the scroller */
    double  anchor_x, anchor_y;/* content point to keep under the pointer, as fractions */
    gboolean anchoring;
    guint   tick;
    double  pan_h, pan_v;      /* adjustments' values when a drag began */
} ZoomView;

static void zoom_view_free(gpointer data)
{
    ZoomView *z = data;
    if (z->tick)
        gtk_widget_remove_tick_callback(z->scroller, z->tick);
    if (z->label_id)
        g_source_remove(z->label_id);
    g_clear_object(&z->paintable);
    g_free(z);
}

static void zoom_size(ZoomView *z, int *w, int *h)
{
    double aw = MAX(1, z->view_w - 2 * ZOOM_MARGIN), ah = MAX(1, z->view_h - 2 * ZOOM_MARGIN);
    double fit = MIN(1.0, MIN(aw / z->tex_w, ah / z->tex_h));
    *w = MAX(1, (int)(z->tex_w * fit * z->zoom));
    *h = MAX(1, (int)(z->tex_h * fit * z->zoom));
}

/* After a zoom, once the new size is laid out: keep the anchor under the pointer. */
static gboolean zoom_anchor_tick(GtkWidget *w, GdkFrameClock *clock, gpointer data)
{
    (void)w; (void)clock;
    ZoomView *z = data;
    GtkScrolledWindow *sw = GTK_SCROLLED_WINDOW(z->scroller);
    GtkAdjustment *h = gtk_scrolled_window_get_hadjustment(sw);
    GtkAdjustment *v = gtk_scrolled_window_get_vadjustment(sw);
    int cw, ch;
    zoom_size(z, &cw, &ch);
    if (gtk_adjustment_get_upper(h) + 1 < cw + 2 * ZOOM_MARGIN && z->zoom > 1)
        return G_SOURCE_CONTINUE;  /* not laid out yet */
    gtk_adjustment_set_value(h, ZOOM_MARGIN + z->anchor_x * cw - z->px);
    gtk_adjustment_set_value(v, ZOOM_MARGIN + z->anchor_y * ch - z->py);
    z->anchoring = FALSE;
    z->tick = 0;
    return G_SOURCE_REMOVE;
}

static void zoom_apply(ZoomView *z)
{
    int w, h;
    zoom_size(z, &w, &h);
    gtk_widget_set_size_request(z->picture, w, h);
    gtk_widget_set_cursor_from_name(z->scroller, z->zoom > 1 ? "grab" : NULL);
    /* past the image's own pixels (in device pixels): nearest-neighbour */
    GtkNative *native = gtk_widget_get_native(z->picture);
    GdkSurface *surface = native ? gtk_native_get_surface(native) : NULL;
    double scale = surface ? gdk_surface_get_scale(surface) : gtk_widget_get_scale_factor(z->picture);
    sf_scaled_set_filter(z->paintable, w * scale > z->tex_w * 1.01
                         ? GSK_SCALING_FILTER_NEAREST : GSK_SCALING_FILTER_TRILINEAR);
}

static gboolean zoom_label_hide(gpointer data)
{
    ZoomView *z = data;
    gtk_widget_remove_css_class(z->label, "visible");  /* fades out */
    z->label_id = 0;
    return G_SOURCE_REMOVE;
}

/* "250%": the image's pixels per screen pixel. In the switcher's Image tab
 * while zoomed in, or else shown for a moment over the image. */
static void zoom_label_show(ZoomView *z)
{
    int w, h;
    zoom_size(z, &w, &h);
    if (z->page) {
        char *title = z->zoom > 1 ? g_strdup_printf("Image (%.0f%%)", 100.0 * w / z->img_w)
                                  : g_strdup("Image");
        gtk_stack_page_set_title(z->page, title);
        g_free(title);
        return;
    }
    char *s = g_strdup_printf("%.0f%%", 100.0 * w / z->img_w);
    gtk_label_set_text(GTK_LABEL(z->label), s);
    g_free(s);
    gtk_widget_add_css_class(z->label, "visible");
    if (z->label_id)
        g_source_remove(z->label_id);
    z->label_id = g_timeout_add(1200, zoom_label_hide, z);
}

static void zoom_set(ZoomView *z, double zoom)
{
    zoom = CLAMP(zoom, 1.0, ZOOM_MAX);
    if (zoom == z->zoom) {
        zoom_label_show(z);  /* at a limit: still say where it is */
        return;
    }
    /* the content point under the pointer, as a fraction of the image */
    GtkScrolledWindow *sw = GTK_SCROLLED_WINDOW(z->scroller);
    graphene_point_t p;
    int cw, ch;
    zoom_size(z, &cw, &ch);
    if (gtk_widget_compute_point(z->scroller, z->picture,
                                 &GRAPHENE_POINT_INIT((float)z->px, (float)z->py), &p)) {
        z->anchor_x = CLAMP(p.x / cw, 0, 1);
        z->anchor_y = CLAMP(p.y / ch, 0, 1);
    } else {
        z->anchor_x = z->anchor_y = 0.5;
    }
    (void)sw;
    z->zoom = zoom;
    zoom_apply(z);
    zoom_label_show(z);
    if (!z->tick)
        z->tick = gtk_widget_add_tick_callback(z->scroller, zoom_anchor_tick, z, NULL);
}

static gboolean on_zoom_scroll(GtkEventControllerScroll *c, double dx, double dy, ZoomView *z)
{
    (void)dx;
    GdkScrollUnit unit = gtk_event_controller_scroll_get_unit(c);
    double steps = unit == GDK_SCROLL_UNIT_WHEEL ? dy : dy / 20.0;  /* touchpads: smoother */
    zoom_set(z, z->zoom * pow(1.25, -steps));
    return TRUE;  /* the wheel zooms; it doesn't scroll */
}

static void on_zoom_motion(GtkEventControllerMotion *c, double x, double y, ZoomView *z)
{
    (void)c;
    z->px = x;
    z->py = y;
}

static void on_zoom_resize(GtkDrawingArea *area, int w, int h, ZoomView *z)
{
    (void)area;
    z->view_w = w;
    z->view_h = h;
    zoom_apply(z);
}

static void on_zoom_pan_begin(GtkGestureDrag *g, double x, double y, ZoomView *z)
{
    (void)g; (void)x; (void)y;
    GtkScrolledWindow *sw = GTK_SCROLLED_WINDOW(z->scroller);
    z->pan_h = gtk_adjustment_get_value(gtk_scrolled_window_get_hadjustment(sw));
    z->pan_v = gtk_adjustment_get_value(gtk_scrolled_window_get_vadjustment(sw));
    if (z->zoom > 1)
        gtk_widget_set_cursor_from_name(z->scroller, "grabbing");
}

static void on_zoom_pan_update(GtkGestureDrag *g, double dx, double dy, ZoomView *z)
{
    (void)g;
    GtkScrolledWindow *sw = GTK_SCROLLED_WINDOW(z->scroller);
    gtk_adjustment_set_value(gtk_scrolled_window_get_hadjustment(sw), z->pan_h - dx);
    gtk_adjustment_set_value(gtk_scrolled_window_get_vadjustment(sw), z->pan_v - dy);
}

static void on_zoom_pan_end(GtkGestureDrag *g, double dx, double dy, ZoomView *z)
{
    (void)g; (void)dx; (void)dy;
    gtk_widget_set_cursor_from_name(z->scroller, z->zoom > 1 ? "grab" : NULL);
}

static void on_zoom_click(GtkGestureClick *g, int n, double x, double y, ZoomView *z)
{
    (void)g; (void)x; (void)y;
    if (n == 2) {
        z->zoom = 1;
        zoom_apply(z);
        zoom_label_show(z);
    }
}

static GtkWidget *zoom_view_new(GdkTexture *texture, int img_w)
{
    ZoomView *z = g_new0(ZoomView, 1);
    z->tex_w = MAX(1, gdk_texture_get_width(texture));
    z->tex_h = MAX(1, gdk_texture_get_height(texture));
    z->img_w = img_w > 0 ? img_w : z->tex_w;  /* an SVG is drawn larger than it is */
    z->zoom = 1;

    z->paintable = sf_scaled_new(texture);
    z->picture = gtk_picture_new_for_paintable(GDK_PAINTABLE(z->paintable));
    gtk_picture_set_content_fit(GTK_PICTURE(z->picture), GTK_CONTENT_FIT_CONTAIN);
    gtk_picture_set_can_shrink(GTK_PICTURE(z->picture), TRUE);
    gtk_widget_set_halign(z->picture, GTK_ALIGN_CENTER);
    gtk_widget_set_margin_start(z->picture, ZOOM_MARGIN);
    gtk_widget_set_margin_end(z->picture, ZOOM_MARGIN);
    gtk_widget_set_margin_top(z->picture, ZOOM_MARGIN);
    gtk_widget_set_margin_bottom(z->picture, ZOOM_MARGIN);

    /* fitted, it sits a little above the middle; zoomed in, it scrolls */
    z->scroller = gtk_scrolled_window_new();
    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(z->scroller), bias_box_new(z->picture));
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(z->scroller),
                                   GTK_POLICY_EXTERNAL, GTK_POLICY_EXTERNAL);
    gtk_widget_set_vexpand(z->scroller, TRUE);
    gtk_widget_set_hexpand(z->scroller, TRUE);
    g_object_set_data_full(G_OBJECT(z->scroller), "sf-zoom", z, zoom_view_free);

    GtkEventController *scroll = gtk_event_controller_scroll_new(
        GTK_EVENT_CONTROLLER_SCROLL_VERTICAL);
    gtk_event_controller_set_propagation_phase(scroll, GTK_PHASE_CAPTURE);
    g_signal_connect(scroll, "scroll", G_CALLBACK(on_zoom_scroll), z);
    gtk_widget_add_controller(z->scroller, scroll);
    GtkEventController *motion = gtk_event_controller_motion_new();
    g_signal_connect(motion, "enter", G_CALLBACK(on_zoom_motion), z);
    g_signal_connect(motion, "motion", G_CALLBACK(on_zoom_motion), z);
    gtk_widget_add_controller(z->scroller, motion);
    GtkGesture *pan = gtk_gesture_drag_new();
    g_signal_connect(pan, "drag-begin", G_CALLBACK(on_zoom_pan_begin), z);
    g_signal_connect(pan, "drag-update", G_CALLBACK(on_zoom_pan_update), z);
    g_signal_connect(pan, "drag-end", G_CALLBACK(on_zoom_pan_end), z);
    gtk_widget_add_controller(z->scroller, GTK_EVENT_CONTROLLER(pan));
    GtkGesture *click = gtk_gesture_click_new();
    g_signal_connect(click, "pressed", G_CALLBACK(on_zoom_click), z);
    gtk_widget_add_controller(z->scroller, GTK_EVENT_CONTROLLER(click));

    /* an invisible layer that reports the frame's size, to fit the image */
    GtkWidget *ruler = gtk_drawing_area_new();
    gtk_widget_set_can_target(ruler, FALSE);
    g_signal_connect(ruler, "resize", G_CALLBACK(on_zoom_resize), z);
    GtkWidget *overlay = gtk_overlay_new();
    gtk_overlay_set_child(GTK_OVERLAY(overlay), z->scroller);
    gtk_overlay_add_overlay(GTK_OVERLAY(overlay), ruler);
    z->label = gtk_label_new(NULL);
    gtk_widget_add_css_class(z->label, "sf-zoom-label");
    gtk_widget_set_halign(z->label, GTK_ALIGN_CENTER);
    gtk_widget_set_valign(z->label, GTK_ALIGN_END);
    gtk_widget_set_margin_bottom(z->label, 14);
    gtk_widget_set_can_target(z->label, FALSE);
    gtk_overlay_add_overlay(GTK_OVERLAY(overlay), z->label);

    GtkWidget *frame = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_widget_set_vexpand(frame, TRUE);
    gtk_widget_set_hexpand(frame, TRUE);
    gtk_widget_set_overflow(frame, GTK_OVERFLOW_HIDDEN);
    gtk_widget_add_css_class(frame, "sf-preview-frame");
    gtk_box_append(GTK_BOX(frame), overlay);
    g_object_set_data(G_OBJECT(frame), "sf-zoom", z);  /* owned by the scroller */
    return frame;
}

#define TEXT_SCHEME "Adwaita-dark"  /* colours for code; the background stays ours */

/*
 * Text or a hex dump in a rounded, scrollable frame. Text in a language
 * GtkSourceView recognises (from the name, else the content type) is
 * highlighted.
 */
static GtkWidget *preview_text_new(const char *text, gboolean wrap,
                                   const char *filename, const char *content_type)
{
    GtkWidget *view;
    GtkSourceLanguage *lang = NULL;
    if (filename || content_type) {
        static gboolean source_ready;
        if (!source_ready) {
            gtk_source_init();
            source_ready = TRUE;
        }
        lang = gtk_source_language_manager_guess_language(
            gtk_source_language_manager_get_default(), filename, content_type);
    }
    if (lang) {
        GtkSourceBuffer *buf = gtk_source_buffer_new_with_language(lang);
        gtk_source_buffer_set_style_scheme(buf, gtk_source_style_scheme_manager_get_scheme(
            gtk_source_style_scheme_manager_get_default(), TEXT_SCHEME));
        gtk_source_buffer_set_highlight_matching_brackets(buf, FALSE);
        view = gtk_source_view_new_with_buffer(buf);
        g_object_unref(buf);
    } else {
        view = gtk_text_view_new();
    }
    gtk_text_view_set_editable(GTK_TEXT_VIEW(view), FALSE);
    gtk_text_view_set_cursor_visible(GTK_TEXT_VIEW(view), FALSE);
    gtk_text_view_set_monospace(GTK_TEXT_VIEW(view), TRUE);
    gtk_text_view_set_wrap_mode(GTK_TEXT_VIEW(view), wrap ? GTK_WRAP_CHAR : GTK_WRAP_NONE);
    gtk_text_view_set_left_margin(GTK_TEXT_VIEW(view), 10);
    gtk_text_view_set_right_margin(GTK_TEXT_VIEW(view), 10);
    /* no top and bottom margins: the frame's padding gives the space, the
     * same at the start of the text as while scrolling */
    GtkTextBuffer *buffer = gtk_text_view_get_buffer(GTK_TEXT_VIEW(view));
    if (lang)  /* nothing to undo: don't keep a copy for it */
        gtk_text_buffer_set_enable_undo(buffer, FALSE);
    gtk_text_buffer_set_text(buffer, text, -1);
    gtk_widget_add_css_class(view, "sf-preview-text");
    GtkWidget *scroller = gtk_scrolled_window_new();
    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(scroller), view);
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroller),
                                   wrap ? GTK_POLICY_NEVER : GTK_POLICY_AUTOMATIC,
                                   GTK_POLICY_AUTOMATIC);
    gtk_widget_set_vexpand(scroller, TRUE);
    gtk_widget_set_hexpand(scroller, TRUE);
    gtk_widget_set_overflow(scroller, GTK_OVERFLOW_HIDDEN);
    gtk_widget_add_css_class(scroller, "sf-preview-frame");
    gtk_widget_add_css_class(scroller, "sf-preview-textframe");
    return scroller;
}

static void on_preview_done(GObject *source, GAsyncResult *res, gpointer data)
{
    (void)source;
    SfTab *tab = data;
    GError *err = NULL;
    PreviewResult *r = g_task_propagate_pointer(G_TASK(res), &err);
    if (!r || !tab_live(tab)) {
        g_clear_error(&err);
        if (r)
            preview_result_free(r);
        tab_unref(tab);
        return;
    }
    if (r->img_w > 0 && r->img_h > 0)
        details_add_dimensions(tab, r->img_w, r->img_h);

    /* most specific first: the first view is the one shown */
    GtkWidget *views[3];
    const char *titles[3];
    int nv = 0;
    if (r->texture) {
        GtkWidget *box = zoom_view_new(r->texture, r->img_w);  /* on the same frame as text */
        titles[nv] = "Image";
        views[nv++] = box;
    }
    if (r->text) {
        PreviewJob *job = g_task_get_task_data(G_TASK(res));
        char *name = g_file_get_basename(G_FILE(source));
        titles[nv] = "Text";
        views[nv++] = preview_text_new(r->text, TRUE, name, job->content_type);
        g_free(name);
    }
    if (r->hex) {
        titles[nv] = "Hex";
        views[nv++] = preview_text_new(r->hex, FALSE, NULL, NULL);
    }
    if (nv == 1) {
        preview_set(tab, views[0]);
    } else if (nv > 1) {
        GtkWidget *stack = gtk_stack_new();
        gtk_widget_set_vexpand(stack, TRUE);
        for (int i = 0; i < nv; i++) {
            GtkStackPage *page = gtk_stack_add_titled(GTK_STACK(stack), views[i], titles[i], titles[i]);
            ZoomView *z = g_object_get_data(G_OBJECT(views[i]), "sf-zoom");
            if (z)
                z->page = page;  /* the zoom goes in its tab title */
        }
        GtkWidget *switcher = gtk_stack_switcher_new();
        gtk_stack_switcher_set_stack(GTK_STACK_SWITCHER(switcher), GTK_STACK(stack));
        gtk_widget_set_halign(switcher, GTK_ALIGN_CENTER);
        gtk_widget_add_css_class(switcher, "sf-views");
        GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
        gtk_box_append(GTK_BOX(box), switcher);
        gtk_box_append(GTK_BOX(box), stack);
        preview_set(tab, box);
    }
    if (nv == 0 && r->count >= 0) {
        GtkWidget *caption = g_object_get_data(G_OBJECT(tab->preview), "sf-caption");
        if (caption) {
            char *s = r->count == 0 ? g_strdup("Empty folder")
                    : g_strdup_printf(g_dngettext(NULL, "%d item", "%d items", r->count), r->count);
            gtk_label_set_text(GTK_LABEL(caption), s);
            g_free(s);
        }
    }
    preview_result_free(r);
    tab_unref(tab);
}

static void detail_row(GtkGrid *grid, int *row, const char *key, const char *value)
{
    if (!value || !*value)
        return;
    GtkWidget *k = gtk_label_new(key);
    gtk_label_set_xalign(GTK_LABEL(k), 1.0f);
    gtk_label_set_yalign(GTK_LABEL(k), 0.0f);
    gtk_widget_add_css_class(k, "sf-key");
    gtk_widget_set_valign(k, GTK_ALIGN_START);
    GtkWidget *v = gtk_label_new(value);
    gtk_label_set_xalign(GTK_LABEL(v), 0.0f);
    gtk_label_set_wrap(GTK_LABEL(v), TRUE);
    gtk_label_set_wrap_mode(GTK_LABEL(v), PANGO_WRAP_WORD_CHAR);
    gtk_label_set_selectable(GTK_LABEL(v), TRUE);
    gtk_widget_set_focusable(v, FALSE);  /* mouse selection only: no caret, no focus */
    gtk_label_set_max_width_chars(GTK_LABEL(v), 40);
    gtk_widget_set_valign(v, GTK_ALIGN_START);  /* level with its key when a row is taller */
    gtk_widget_add_css_class(v, "sf-val");
    gtk_grid_attach(grid, k, 0, *row, 1, 1);
    gtk_grid_attach(grid, v, 1, *row, 1, 1);
    g_object_set_data(G_OBJECT(k), "sf-value", v);
    g_object_set_data(G_OBJECT(k), "sf-index", GINT_TO_POINTER(*row * 2));  /* odd: inserted later */
    (*row)++;
}

#define FACT_COLUMN_WIDTH 300  /* room one key/value column needs */

static int fact_index_cmp(gconstpointer a, gconstpointer b)
{
    return GPOINTER_TO_INT(g_object_get_data(*(GObject **)a, "sf-index")) -
           GPOINTER_TO_INT(g_object_get_data(*(GObject **)b, "sf-index"));
}

/* Flow the facts into as many columns as the pane has room for, centred:
 * top to bottom, then left to right. Empty columns
 * at both ends share the spare width. */
static void details_reflow(SfTab *tab)
{
    GtkWidget *grid = tab->detail_grid;
    GPtrArray *keys = g_ptr_array_new();
    for (GtkWidget *c = gtk_widget_get_first_child(grid); c; c = gtk_widget_get_next_sibling(c))
        if (g_object_get_data(G_OBJECT(c), "sf-value"))
            g_ptr_array_add(keys, c);
    g_ptr_array_sort(keys, fact_index_cmp);
    int n = (int)keys->len;
    int cols = CLAMP((details_width - 32) / FACT_COLUMN_WIDTH, 1, MAX(1, n / 3));
    int rows = n ? (n + cols - 1) / cols : 0;
    if (rows)
        cols = (n + rows - 1) / rows;  /* the columns actually filled */
    GtkLayoutManager *lm = gtk_widget_get_layout_manager(grid);
    if (n) {
        GtkWidget *spacer[2] = { NULL, NULL };
        for (GtkWidget *c = gtk_widget_get_first_child(grid); c; c = gtk_widget_get_next_sibling(c))
            if (g_object_get_data(G_OBJECT(c), "sf-spacer"))
                spacer[GPOINTER_TO_INT(g_object_get_data(G_OBJECT(c), "sf-spacer")) - 1] = c;
        for (int i = 0; i < 2; i++) {
            if (!spacer[i]) {
                spacer[i] = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
                gtk_widget_set_hexpand(spacer[i], TRUE);
                g_object_set_data(G_OBJECT(spacer[i]), "sf-spacer", GINT_TO_POINTER(i + 1));
                gtk_grid_attach(GTK_GRID(grid), spacer[i], 0, 0, 1, 1);
            }
            GtkGridLayoutChild *sc = GTK_GRID_LAYOUT_CHILD(
                gtk_layout_manager_get_layout_child(lm, spacer[i]));
            gtk_grid_layout_child_set_column(sc, i ? cols * 2 + 1 : 0);
        }
    }
    for (int i = 0; i < n; i++) {
        GtkWidget *k = g_ptr_array_index(keys, i);
        GtkWidget *v = g_object_get_data(G_OBJECT(k), "sf-value");
        int col = i / rows, row = i % rows;
        GtkGridLayoutChild *kc = GTK_GRID_LAYOUT_CHILD(gtk_layout_manager_get_layout_child(lm, k));
        GtkGridLayoutChild *vc = GTK_GRID_LAYOUT_CHILD(gtk_layout_manager_get_layout_child(lm, v));
        gtk_grid_layout_child_set_column(kc, col * 2 + 1);
        gtk_grid_layout_child_set_row(kc, row);
        gtk_grid_layout_child_set_column(vc, col * 2 + 2);
        gtk_grid_layout_child_set_row(vc, row);
        gtk_widget_set_margin_start(k, col ? 20 : 0);  /* a gap between columns */
    }
    g_ptr_array_unref(keys);
}

static void detail_date(GtkGrid *grid, int *row, const char *key, GFileInfo *info,
                        const char *attr, GDateTime *(*get)(GFileInfo *))
{
    if (!g_file_info_has_attribute(info, attr))
        return;
    GDateTime *dt = get(info);
    char *s = format_full_date(dt);
    detail_row(grid, row, key, s);
    g_free(s);
    if (dt)
        g_date_time_unref(dt);
}

static void details_fill(SfTab *tab, GFile *file, GFileInfo *info)
{
    GtkGrid *grid = GTK_GRID(tab->detail_grid);
    GtkWidget *child;
    while ((child = gtk_widget_get_first_child(tab->detail_grid)))
        gtk_grid_remove(grid, child);
    int row = 0;

    const char *ct = g_file_info_get_content_type(info);
    GFileType ftype = g_file_info_get_file_type(info);
    gboolean is_dir = ftype == G_FILE_TYPE_DIRECTORY;
    gboolean is_link = g_file_info_get_is_symlink(info);

    gtk_label_set_text(GTK_LABEL(tab->detail_name), g_file_info_get_display_name(info));

    /* preview: an icon at once, then whatever the worker thread finds */
    GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
    GtkWidget *image = gtk_image_new();
    gtk_image_set_pixel_size(GTK_IMAGE(image), 96);
    set_file_icon(image, info, 96);
    gtk_box_append(GTK_BOX(box), image);
    GtkWidget *caption = gtk_label_new(NULL);
    gtk_widget_add_css_class(caption, "sf-key");
    gtk_box_append(GTK_BOX(box), caption);
    g_object_set_data(G_OBJECT(tab->preview), "sf-caption", caption);
    preview_set(tab, preview_frame_new(box));

    gboolean media = ct && (g_content_type_is_mime_type(ct, "video/*") ||
                            g_content_type_is_mime_type(ct, "audio/*"));
    if (media && !is_dir) {
        GtkWidget *video = gtk_video_new_for_file(file);
        gtk_video_set_autoplay(GTK_VIDEO(video), FALSE);
        gboolean audio = g_str_has_prefix(ct, "audio/");
        gtk_widget_set_size_request(video, -1, audio ? 60 : 200);
        gtk_widget_set_vexpand(video, !audio);
        gtk_widget_set_valign(video, audio ? GTK_ALIGN_START : GTK_ALIGN_FILL);
        gtk_widget_set_hexpand(video, TRUE);
        gtk_widget_set_overflow(video, GTK_OVERFLOW_HIDDEN);
        gtk_widget_add_css_class(video, "sf-preview-frame");
        g_object_set_data(G_OBJECT(tab->preview), "sf-caption", NULL);
        preview_set(tab, video);
    } else if (ftype == G_FILE_TYPE_REGULAR || is_dir) {
        PreviewJob *job = g_new0(PreviewJob, 1);
        job->content_type = g_strdup(ct);
        job->is_dir = is_dir;
        job->size = g_file_info_get_size(info);
        job->hex_cols = details_width >= 560 ? 16 : 8;
        const char *thumb = NULL;
        if (g_file_info_has_attribute(info, "thumbnail::path-large"))
            thumb = g_file_info_get_attribute_byte_string(info, "thumbnail::path-large");
        if (!thumb && g_file_info_has_attribute(info, G_FILE_ATTRIBUTE_THUMBNAIL_PATH))
            thumb = g_file_info_get_attribute_byte_string(info, G_FILE_ATTRIBUTE_THUMBNAIL_PATH);
        job->thumbnail = g_strdup(thumb);
        GTask *task = g_task_new(file, tab->detail_cancel, on_preview_done, tab_ref(tab));
        g_task_set_task_data(task, job, preview_job_free);
        g_task_run_in_thread(task, preview_thread);
        g_object_unref(task);
    }

    /* facts */
    detail_row(grid, &row, "Type", is_dir ? "Folder" : type_description(ct));
    if (!is_dir && ftype == G_FILE_TYPE_REGULAR) {
        goffset size = g_file_info_get_size(info);
        char *human = g_format_size(size);
        char *s = size >= 1000 ? g_strdup_printf("%s (%" G_GOFFSET_FORMAT " bytes)", human, size)
                               : g_strdup(human);
        detail_row(grid, &row, "Size", s);
        g_free(s);
        g_free(human);
    }
    GFile *parent = g_file_get_parent(file);
    if (parent) {
        char *where = display_path(parent);
        detail_row(grid, &row, "Location", where);
        g_free(where);
        g_object_unref(parent);
    }
    if (is_link)
        detail_row(grid, &row, "Link to", g_file_info_get_symlink_target(info));
    detail_row(grid, &row, "MIME type", ct);
    detail_date(grid, &row, "Modified", info, G_FILE_ATTRIBUTE_TIME_MODIFIED,
                g_file_info_get_modification_date_time);
    detail_date(grid, &row, "Accessed", info, G_FILE_ATTRIBUTE_TIME_ACCESS,
                g_file_info_get_access_date_time);
    detail_date(grid, &row, "Created", info, G_FILE_ATTRIBUTE_TIME_CREATED,
                g_file_info_get_creation_date_time);
    if (g_file_info_has_attribute(info, G_FILE_ATTRIBUTE_UNIX_MODE)) {
        char *s = format_mode(g_file_info_get_attribute_uint32(info, G_FILE_ATTRIBUTE_UNIX_MODE));
        detail_row(grid, &row, "Permissions", s);
        g_free(s);
    }
    if (g_file_info_has_attribute(info, G_FILE_ATTRIBUTE_OWNER_USER))
        detail_row(grid, &row, "Owner",
                   g_file_info_get_attribute_string(info, G_FILE_ATTRIBUTE_OWNER_USER));
    if (g_file_info_has_attribute(info, G_FILE_ATTRIBUTE_OWNER_GROUP))
        detail_row(grid, &row, "Group",
                   g_file_info_get_attribute_string(info, G_FILE_ATTRIBUTE_OWNER_GROUP));
    if (g_file_info_has_attribute(info, G_FILE_ATTRIBUTE_ACCESS_CAN_WRITE) &&
        !g_file_info_get_attribute_boolean(info, G_FILE_ATTRIBUTE_ACCESS_CAN_WRITE))
        detail_row(grid, &row, "Access", "Read only");
}

static void on_detail_info(GObject *source, GAsyncResult *res, gpointer data)
{
    SfTab *tab = data;
    GError *err = NULL;
    GFileInfo *info = g_file_query_info_finish(G_FILE(source), res, &err);
    if (tab_live(tab) && !g_error_matches(err, G_IO_ERROR, G_IO_ERROR_CANCELLED)) {
        if (info) {
            details_fill(tab, G_FILE(source), info);
            details_reflow(tab);
        } else {
            char *name = file_display_name(G_FILE(source));
            gtk_label_set_text(GTK_LABEL(tab->detail_name), name);
            g_free(name);
            preview_set(tab, NULL);
        }
    }
    g_clear_error(&err);
    g_clear_object(&info);
    tab_unref(tab);
}

/* Several items selected: how many, and how big. */
static void details_fill_many(SfTab *tab, GPtrArray *infos)
{
    GtkWidget *child;
    while ((child = gtk_widget_get_first_child(tab->detail_grid)))
        gtk_grid_remove(GTK_GRID(tab->detail_grid), child);
    int row = 0, dirs = 0, files = 0;
    goffset size = 0;
    for (guint i = 0; i < infos->len; i++) {
        GFileInfo *info = g_ptr_array_index(infos, i);
        if (info_is_dir(info)) {
            dirs++;
        } else {
            files++;
            size += g_file_info_get_size(info);
        }
    }
    char *title = g_strdup_printf("%u items selected", infos->len);
    gtk_label_set_text(GTK_LABEL(tab->detail_name), title);
    g_free(title);
    char *s = g_strdup_printf("%d", dirs);
    detail_row(GTK_GRID(tab->detail_grid), &row, "Folders", dirs ? s : NULL);
    g_free(s);
    s = g_strdup_printf("%d", files);
    detail_row(GTK_GRID(tab->detail_grid), &row, "Files", files ? s : NULL);
    g_free(s);
    if (files) {
        s = g_format_size(size);
        detail_row(GTK_GRID(tab->detail_grid), &row, "Size of files", s);
        g_free(s);
    }
    GtkWidget *icon = icon_new("edit-select-all-symbolic", 64);
    gtk_widget_add_css_class(icon, "sf-status");
    preview_set(tab, preview_frame_new(icon));
}

/* Details of the selected file, or of the folder itself when none is. */
static void details_update(SfTab *tab)
{
    if (tab->detail_cancel) {
        g_cancellable_cancel(tab->detail_cancel);
        g_object_unref(tab->detail_cancel);
    }
    tab->detail_cancel = g_cancellable_new();
    GPtrArray *infos = selected_infos(tab);
    if (infos->len > 1) {
        details_fill_many(tab, infos);
        details_reflow(tab);
        g_ptr_array_unref(infos);
        return;
    }
    GFile *file = infos->len ? info_file(g_ptr_array_index(infos, 0)) : tab_dir(tab);
    if (file)
        g_object_ref(file);
    g_ptr_array_unref(infos);
    if (!file)
        return;
    g_file_query_info_async(file, DETAIL_ATTRS, G_FILE_QUERY_INFO_NOFOLLOW_SYMLINKS,
                            G_PRIORITY_DEFAULT, tab->detail_cancel, on_detail_info,
                            tab_ref(tab));
    g_object_unref(file);
}

/* The line at the pane's left edge drags to resize it (in all tabs). */
static void on_details_grip_begin(GtkGestureDrag *g, double x, double y, SfWindow *st)
{
    (void)x; (void)y;
    st->drag_width = details_width;
    st->drag_x0 = gesture_root_x(GTK_GESTURE(g));
}

static void on_details_grip_update(GtkGestureDrag *g, double dx, double dy, SfWindow *st)
{
    (void)dx; (void)dy;
    int w = CLAMP(st->drag_width - (int)(gesture_root_x(GTK_GESTURE(g)) - st->drag_x0),
                  DETAILS_WIDTH_MIN, DETAILS_WIDTH_MAX);
    if (w != details_width) {
        details_width = w;
        details_apply_width(st);
    }
}

static void on_details_grip_end(GtkGestureDrag *g, double dx, double dy, SfWindow *st)
{
    (void)g; (void)dx; (void)dy; (void)st;
    settings_save();
}

/* Name and facts at the top; the preview below them takes the rest. */
static GtkWidget *details_new(SfTab *tab)
{
    tab->detail_name = gtk_label_new(NULL);
    gtk_label_set_wrap(GTK_LABEL(tab->detail_name), TRUE);
    gtk_label_set_wrap_mode(GTK_LABEL(tab->detail_name), PANGO_WRAP_WORD_CHAR);
    gtk_label_set_selectable(GTK_LABEL(tab->detail_name), TRUE);
    gtk_widget_set_focusable(tab->detail_name, FALSE);
    gtk_label_set_xalign(GTK_LABEL(tab->detail_name), 0.5f);
    gtk_label_set_justify(GTK_LABEL(tab->detail_name), GTK_JUSTIFY_CENTER);  /* when it wraps */
    gtk_label_set_max_width_chars(GTK_LABEL(tab->detail_name), 24);
    gtk_widget_add_css_class(tab->detail_name, "sf-name");

    tab->detail_grid = gtk_grid_new();
    gtk_grid_set_column_spacing(GTK_GRID(tab->detail_grid), 10);
    gtk_grid_set_row_spacing(GTK_GRID(tab->detail_grid), 5);

    GtkWidget *facts = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
    gtk_widget_add_css_class(facts, "sf-details-box");
    gtk_box_append(GTK_BOX(facts), tab->detail_name);
    gtk_box_append(GTK_BOX(facts), tab->detail_grid);

    tab->preview = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_widget_set_vexpand(tab->preview, TRUE);
    gtk_widget_add_css_class(tab->preview, "sf-preview");

    /* in a scroller: wrapping labels would otherwise ask for a huge minimum
     * height, and a long list of facts still fits */
    GtkWidget *facts_scroller = gtk_scrolled_window_new();
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(facts_scroller),
                                   GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    gtk_scrolled_window_set_propagate_natural_height(GTK_SCROLLED_WINDOW(facts_scroller), TRUE);
    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(facts_scroller), facts);

    tab->details = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_widget_add_css_class(tab->details, "sf-details");
    gtk_widget_set_size_request(tab->details, details_width, -1);
    gtk_widget_set_hexpand(tab->details, FALSE);  /* the wrapping labels inside expand */
    gtk_box_append(GTK_BOX(tab->details), facts_scroller);
    gtk_box_append(GTK_BOX(tab->details), tab->preview);

    GtkWidget *grip = gtk_drawing_area_new();
    gtk_widget_add_css_class(grip, "sf-grip");
    gtk_widget_add_css_class(grip, "sf-details-grip");
    gtk_widget_set_cursor_from_name(grip, "col-resize");
    GtkGesture *drag = gtk_gesture_drag_new();
    g_signal_connect(drag, "drag-begin", G_CALLBACK(on_details_grip_begin), tab->win);
    g_signal_connect(drag, "drag-update", G_CALLBACK(on_details_grip_update), tab->win);
    g_signal_connect(drag, "drag-end", G_CALLBACK(on_details_grip_end), tab->win);
    gtk_widget_add_controller(grip, GTK_EVENT_CONTROLLER(drag));

    GtkWidget *box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    gtk_box_append(GTK_BOX(box), grip);
    gtk_box_append(GTK_BOX(box), tab->details);
    return box;
}

static void details_apply_width(SfWindow *st)
{
    for (int i = 0; ; i++) {
        SfTab *tab = tab_at(st, i);
        if (!tab)
            break;
        if (tab_live(tab)) {
            gtk_widget_set_size_request(tab->details, details_width, -1);
            details_reflow(tab);
        }
    }
}

/* ------------------------------------------------------------------ */
/* Showing a tab's folder                                             */

static void tab_refresh(SfTab *tab, GFile *select)
{
    if (!tab_live(tab))
        return;
    gtk_stack_set_visible_child_name(GTK_STACK(tab->page_stack), tab->root ? "browse" : "empty");
    if (!tab->root)
        return;
    bars_sync(tab);
    g_set_object(&tab->pending_select, select);
    GFile *dir = tab_dir(tab);
    if (!files_equal(gtk_directory_list_get_file(tab->dirlist), dir)) {
        gtk_directory_list_set_file(tab->dirlist, dir);
    } else if (!select) {
        gtk_selection_model_unselect_all(GTK_SELECTION_MODEL(tab->selection));
    }
    list_try_select(tab);
    list_update_status(tab);
    details_update(tab);
    if (current_tab(tab->win) == tab)
        update_title(tab->win);
}

static void bars_apply_width(SfWindow *st)
{
    for (int i = 0; ; i++) {
        SfTab *tab = tab_at(st, i);
        if (!tab)
            break;
        for (guint j = 0; j < tab->bars->len; j++)
            gtk_widget_set_size_request(bar_from_widget(g_ptr_array_index(tab->bars, j))->scroller,
                                        bar_width, -1);
    }
}

/* Ctrl+H: show or hide hidden files, in all tabs of all windows. */
static void toggle_hidden(GtkApplication *app)
{
    show_hidden = !show_hidden;
    settings_save();
    for (GList *l = gtk_application_get_windows(app); l; l = l->next) {
        SfWindow *st = g_object_get_data(G_OBJECT(l->data), "sf-window");
        if (!st)
            continue;
        g_simple_action_set_state(G_SIMPLE_ACTION(g_action_map_lookup_action(
            G_ACTION_MAP(st->actions), "hidden")), g_variant_new_boolean(show_hidden));
        for (int i = 0; ; i++) {
            SfTab *tab = tab_at(st, i);
            if (!tab)
                break;
            if (!tab_live(tab))
                continue;
            gtk_filter_changed(tab->filter, GTK_FILTER_CHANGE_DIFFERENT);
            for (guint j = 0; j < tab->bars->len; j++) {
                SfBar *bar = bar_from_widget(g_ptr_array_index(tab->bars, j));
                if (bar->filter)
                    gtk_filter_changed(bar->filter, GTK_FILTER_CHANGE_DIFFERENT);
                bar_highlight(bar, TRUE, FALSE);
            }
        }
    }
}

/* ------------------------------------------------------------------ */
/* Actions                                                            */

/*
 * File actions live in a "sf" action group on the window: the right-click
 * menu uses them, and so do the keys (unless a text field has the focus).
 */

static GSimpleAction *find_action(SfWindow *st, const char *name)
{
    return G_SIMPLE_ACTION(g_action_map_lookup_action(G_ACTION_MAP(st->actions), name));
}

static void action_enable(SfWindow *st, const char *name, gboolean on)
{
    g_simple_action_set_enabled(find_action(st, name), on);
}

static void actions_sync_state(SfWindow *st)
{
    char *state = sort_state(sort_column, sort_desc);
    g_simple_action_set_state(find_action(st, "sort"), g_variant_new_take_string(state));
    g_simple_action_set_state(find_action(st, "hidden"), g_variant_new_boolean(show_hidden));
}

static void actions_update(SfWindow *st)
{
    SfTab *tab = current_tab(st);
    gboolean browse = tab && tab->root;
    guint n = 0;
    gboolean all_dirs = TRUE;
    if (browse) {
        GPtrArray *infos = selected_infos(tab);
        n = infos->len;
        for (guint i = 0; i < infos->len; i++)
            if (!info_is_dir(g_ptr_array_index(infos, i)))
                all_dirs = FALSE;
        g_ptr_array_unref(infos);
    }
    action_enable(st, "open", n > 0);
    action_enable(st, "open-with", n == 1 && !all_dirs);
    action_enable(st, "open-tab", n > 0 && all_dirs);
    action_enable(st, "cut", n > 0);
    action_enable(st, "copy", n > 0);
    action_enable(st, "delete", n > 0);
    action_enable(st, "rename", n == 1);
    action_enable(st, "paste", browse && clipboard_has_files(st));
    action_enable(st, "new-folder", browse);
    action_enable(st, "copy-path", browse);
}

static void on_clipboard_changed(GdkClipboard *clip, SfWindow *st)
{
    (void)clip;
    actions_update(st);
}

static void on_action(GSimpleAction *action, GVariant *param, SfWindow *st)
{
    (void)param;
    const char *name = g_action_get_name(G_ACTION(action));
    SfTab *tab = current_tab(st);
    if (!tab || !tab->root)
        return;

    if (g_str_equal(name, "open") || g_str_equal(name, "open-with") ||
        g_str_equal(name, "open-tab")) {
        GPtrArray *infos = selected_infos(tab);
        SfTab *first = NULL, *after = NULL;
        for (guint i = 0; i < infos->len; i++) {
            GFileInfo *info = g_ptr_array_index(infos, i);
            GFile *f = info_file(info);
            if (!f)
                continue;
            if (!info_is_dir(info)) {
                launch_file(st, f, g_str_equal(name, "open-with"));
            } else if (infos->len == 1 && g_str_equal(name, "open")) {
                tab_open_folder(tab, f);
            } else {
                /* new tabs go after the current one, in selection order */
                SfTab *t = tab_new(st, TAB_FOLDER, f, NULL, NULL, FALSE);
                if (after && tab_box(after) == st->list)
                    tab_reinsert(t, st->list,
                                 gtk_list_box_row_get_index(GTK_LIST_BOX_ROW(after->row)) + 1);
                after = t;
                if (!first)
                    first = t;
            }
        }
        g_ptr_array_unref(infos);
        if (first)
            select_tab(first);
    } else if (g_str_equal(name, "cut") || g_str_equal(name, "copy")) {
        clipboard_set(st, selected_files(tab), g_str_equal(name, "cut"));
    } else if (g_str_equal(name, "paste")) {
        paste_into(tab, tab_dir(tab));
    } else if (g_str_equal(name, "rename")) {
        GPtrArray *infos = selected_infos(tab);
        if (infos->len == 1) {
            GFileInfo *info = g_ptr_array_index(infos, 0);
            name_dialog(tab, TRUE, info_file(info), g_file_info_get_display_name(info),
                        info_is_dir(info));
        }
        g_ptr_array_unref(infos);
    } else if (g_str_equal(name, "delete")) {
        GPtrArray *files = selected_files(tab);
        if (files->len)
            ask_delete(st, files);
        else
            g_ptr_array_unref(files);
    } else if (g_str_equal(name, "new-folder")) {
        name_dialog(tab, FALSE, tab_dir(tab), "New folder", TRUE);
    } else if (g_str_equal(name, "copy-path")) {
        GPtrArray *files = selected_files(tab);
        if (!files->len)
            g_ptr_array_add(files, g_object_ref(tab_dir(tab)));
        GString *s = g_string_new(NULL);
        for (guint i = 0; i < files->len; i++) {
            char *p = g_file_get_parse_name(g_ptr_array_index(files, i));
            g_string_append_printf(s, "%s%s", i ? "\n" : "", p);
            g_free(p);
        }
        gdk_clipboard_set_text(gtk_widget_get_clipboard(GTK_WIDGET(st->window)), s->str);
        g_string_free(s, TRUE);
        g_ptr_array_unref(files);
    }
}

static void tab_apply_sort(SfTab *tab)
{
    gtk_column_view_sort_by_column(tab->view, tab->cols[sort_column],
                                   sort_desc ? GTK_SORT_DESCENDING : GTK_SORT_ASCENDING);
}

static void apply_sort_all(GtkApplication *app)
{
    settings_save();
    for (GList *l = gtk_application_get_windows(app); l; l = l->next) {
        SfWindow *st = g_object_get_data(G_OBJECT(l->data), "sf-window");
        if (!st)
            continue;
        for (int i = 0; ; i++) {
            SfTab *tab = tab_at(st, i);
            if (!tab)
                break;
            if (tab_live(tab))
                tab_apply_sort(tab);
        }
        actions_sync_state(st);
    }
}

static void on_sort_change(GSimpleAction *a, GVariant *value, SfWindow *st)
{
    (void)a;
    const char *v = g_variant_get_string(value, NULL);
    for (int i = 0; i < 4; i++) {
        gsize n = strlen(sort_keys[i]);
        if (strncmp(v, sort_keys[i], n) == 0 && v[n] == '-') {
            sort_column = i;
            sort_desc = g_str_equal(v + n + 1, "desc");
        }
    }
    apply_sort_all(st->app);
}

static void on_hidden_change(GSimpleAction *a, GVariant *value, SfWindow *st)
{
    (void)a;
    if (g_variant_get_boolean(value) != show_hidden)
        toggle_hidden(st->app);
}

static void actions_new(SfWindow *st)
{
    static const char *plain[] = {
        "open", "open-with", "open-tab", "cut", "copy", "paste", "rename",
        "delete", "new-folder", "copy-path",
    };
    st->actions = g_simple_action_group_new();
    for (gsize i = 0; i < G_N_ELEMENTS(plain); i++) {
        GSimpleAction *a = g_simple_action_new(plain[i], NULL);
        g_signal_connect(a, "activate", G_CALLBACK(on_action), st);
        g_action_map_add_action(G_ACTION_MAP(st->actions), G_ACTION(a));
        g_object_unref(a);
    }
    GSimpleAction *a = g_simple_action_new_stateful(
        "sort", G_VARIANT_TYPE_STRING, g_variant_new_take_string(sort_state(sort_column, sort_desc)));
    g_signal_connect(a, "change-state", G_CALLBACK(on_sort_change), st);
    g_action_map_add_action(G_ACTION_MAP(st->actions), G_ACTION(a));
    g_object_unref(a);
    a = g_simple_action_new_stateful("hidden", NULL, g_variant_new_boolean(show_hidden));
    g_signal_connect(a, "change-state", G_CALLBACK(on_hidden_change), st);
    g_action_map_add_action(G_ACTION_MAP(st->actions), G_ACTION(a));
    g_object_unref(a);
    gtk_widget_insert_action_group(GTK_WIDGET(st->window), "sf", G_ACTION_GROUP(st->actions));
}

/* ------------------------------------------------------------------ */
/* Closing and moving tabs                                            */

static void tab_close(SfTab *tab)
{
    if (!tab_live(tab) || tab_pinned(tab))
        return;

    SfWindow *st = tab->win;
    GtkListBox *box = tab_box(tab);
    GtkListBox *other = box == st->list ? st->parked : st->list;
    int idx = gtk_list_box_row_get_index(GTK_LIST_BOX_ROW(tab->row));
    gboolean was_selected = current_tab(st) == tab;
    if (st->current == tab)
        st->current = NULL;

    if (st->menu_tab == tab) {
        gtk_popover_popdown(GTK_POPOVER(st->menu));
        st->menu_tab = NULL;
    }
    hint_hide(st, tab->row);
    if (st->spring_tab == tab)
        spring_cancel(st);

    if (tab->detail_cancel)
        g_cancellable_cancel(tab->detail_cancel);
    g_signal_handlers_disconnect_by_data(tab->selection, tab);
    g_signal_handlers_disconnect_by_data(tab->sorted, tab);
    g_signal_handlers_disconnect_by_data(tab->dirlist, tab);
    gtk_stack_remove(st->stack, tab->page);
    gtk_list_box_remove(box, tab->row);  /* tab may be freed after this */

    /* the neighbour in the same list, else the nearest tab in the other one */
    GtkListBoxRow *next = gtk_list_box_get_row_at_index(box, idx);
    if (!next && idx > 0)
        next = gtk_list_box_get_row_at_index(box, idx - 1);
    if (!next)
        next = gtk_list_box_get_row_at_index(other, other == st->list ? box_count(other) - 1 : 0);
    if (!next) {
        gtk_window_destroy(st->window);
        return;
    }
    if (was_selected || !current_tab(st))
        select_tab(tab_from_row(next));
}

/* Move a tab's row to position pos (-1: the end) of box, keeping it selected. */
static void tab_reinsert(SfTab *tab, GtkListBox *box, int pos)
{
    SfWindow *st = tab->win;
    gboolean was_selected = current_tab(st) == tab;
    GtkWidget *row = g_object_ref(tab->row);
    if (box == st->list && pos != -1)
        pos = MAX(pos, pinned_count(st) - (tab_box(tab) == st->list && tab_pinned(tab) ? 1 : 0));
    st->moving = TRUE;
    gtk_list_box_remove(tab_box(tab), row);
    gtk_list_box_insert(box, row, pos);
    st->moving = FALSE;
    if (was_selected)
        select_tab(tab);
    g_object_unref(row);
}

static void tab_move(SfTab *tab, int delta)
{
    if (!tab_live(tab) || tab_pinned(tab))
        return;
    GtkListBox *box = tab_box(tab);
    int target = gtk_list_box_row_get_index(GTK_LIST_BOX_ROW(tab->row)) + delta;
    int first = box == tab->win->list ? pinned_count(tab->win) : 0;
    if (target < first || target >= box_count(box))
        return;
    tab_reinsert(tab, box, target);
}

/*
 * Middle-click parks a tab at the bottom of the sidebar, below the
 * others already parked there; doing it again on a parked tab puts it back
 * at the end of the tabs at the top.
 */
static void tab_toggle_parked(SfTab *tab)
{
    if (!tab_live(tab) || tab_pinned(tab))
        return;
    SfWindow *st = tab->win;
    tab_reinsert(tab, tab_box(tab) == st->list ? st->parked : st->list, -1);
}

/* ------------------------------------------------------------------ */
/* Right-click menu                                                   */

/* Move a tab to the top (0) or bottom (-1) of its own group. */
static void tab_move_to(SfTab *tab, int pos)
{
    if (tab_live(tab) && !tab_pinned(tab))
        tab_reinsert(tab, tab_box(tab), pos);
}

static void on_unmounted(GObject *source, GAsyncResult *res, gpointer data)
{
    (void)data;
    GError *err = NULL;
    GMount *mount = G_MOUNT(source);
    gboolean ok = g_mount_can_eject(mount)
        ? g_mount_eject_with_operation_finish(mount, res, &err)
        : g_mount_unmount_with_operation_finish(mount, res, &err);
    if (!ok) {
        if (!g_error_matches(err, G_IO_ERROR, G_IO_ERROR_FAILED_HANDLED))
            g_warning("could not unmount: %s", err->message);
        g_error_free(err);
    }
}

/* the tab closes itself when the volume monitor reports the mount gone */
static void tab_unmount(SfTab *tab)
{
    if (!tab_live(tab) || !tab->mount)
        return;
    GMountOperation *op = gtk_mount_operation_new(tab->win->window);
    if (g_mount_can_eject(tab->mount))
        g_mount_eject_with_operation(tab->mount, G_MOUNT_UNMOUNT_NONE, op, NULL, on_unmounted, NULL);
    else
        g_mount_unmount_with_operation(tab->mount, G_MOUNT_UNMOUNT_NONE, op, NULL, on_unmounted, NULL);
    g_object_unref(op);
}

#define MENU_ACTION(name, call) \
    static void name(GtkButton *b, SfWindow *st) \
    { \
        (void)b; \
        SfTab *tab = st->menu_tab;  /* popdown clears menu_tab */ \
        gtk_popover_popdown(GTK_POPOVER(st->menu)); \
        call; \
    }

MENU_ACTION(on_menu_top,     tab_move_to(tab, 0))
MENU_ACTION(on_menu_up,      tab_move(tab, -1))
MENU_ACTION(on_menu_down,    tab_move(tab, +1))
MENU_ACTION(on_menu_bottom,  tab_move_to(tab, -1))
MENU_ACTION(on_menu_park,    tab_toggle_parked(tab))
MENU_ACTION(on_menu_reset,   tab_reset(tab))
MENU_ACTION(on_menu_unmount, tab_unmount(tab))
MENU_ACTION(on_menu_close,   tab_close(tab))

static void on_menu_closed(GtkPopover *popover, SfWindow *st)
{
    (void)popover;
    st->menu_tab = NULL;
}

static GtkWidget *menu_item(const char *label, GCallback cb, SfWindow *st)
{
    GtkWidget *b = gtk_button_new_with_label(label);
    gtk_widget_add_css_class(b, "flat");
    gtk_label_set_xalign(GTK_LABEL(gtk_button_get_child(GTK_BUTTON(b))), 0.0f);
    g_signal_connect(b, "clicked", cb, st);
    return b;
}

static void build_menu(SfWindow *st)
{
    GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    st->menu_top     = menu_item("Move to top", G_CALLBACK(on_menu_top), st);
    st->menu_up      = menu_item("Move up", G_CALLBACK(on_menu_up), st);
    st->menu_down    = menu_item("Move down", G_CALLBACK(on_menu_down), st);
    st->menu_bottom  = menu_item("Move to bottom", G_CALLBACK(on_menu_bottom), st);
    st->menu_park    = menu_item("Park", G_CALLBACK(on_menu_park), st);
    st->menu_unmount = menu_item("Unmount", G_CALLBACK(on_menu_unmount), st);
    st->menu_close   = menu_item("Close tab", G_CALLBACK(on_menu_close), st);
    st->menu_sep1    = gtk_separator_new(GTK_ORIENTATION_HORIZONTAL);
    st->menu_sep2    = gtk_separator_new(GTK_ORIENTATION_HORIZONTAL);
    gtk_box_append(GTK_BOX(box), st->menu_top);
    gtk_box_append(GTK_BOX(box), st->menu_up);
    gtk_box_append(GTK_BOX(box), st->menu_down);
    gtk_box_append(GTK_BOX(box), st->menu_bottom);
    gtk_box_append(GTK_BOX(box), st->menu_sep1);
    gtk_box_append(GTK_BOX(box), st->menu_park);
    gtk_box_append(GTK_BOX(box), menu_item("Back to start", G_CALLBACK(on_menu_reset), st));
    gtk_box_append(GTK_BOX(box), st->menu_unmount);
    gtk_box_append(GTK_BOX(box), st->menu_sep2);
    gtk_box_append(GTK_BOX(box), st->menu_close);

    st->menu = gtk_popover_new();
    gtk_popover_set_child(GTK_POPOVER(st->menu), box);
    gtk_popover_set_has_arrow(GTK_POPOVER(st->menu), FALSE);
    gtk_popover_set_position(GTK_POPOVER(st->menu), GTK_POS_RIGHT);
    gtk_widget_set_parent(st->menu, st->sidebar);  /* GtkBox unparents it on dispose */
    g_signal_connect(st->menu, "closed", G_CALLBACK(on_menu_closed), st);
}

static void show_menu(SfTab *tab)
{
    SfWindow *st = tab->win;
    graphene_rect_t bounds;
    if (!gtk_widget_compute_bounds(tab->row, st->sidebar, &bounds))
        return;
    GdkRectangle r = {
        (int)bounds.origin.x, (int)bounds.origin.y,
        (int)bounds.size.width, (int)bounds.size.height,
    };
    st->menu_tab = tab;

    /* only offer the moves that do something, within the tab's own group */
    GtkListBox *box = tab_box(tab);
    int idx = gtk_list_box_row_get_index(GTK_LIST_BOX_ROW(tab->row));
    int last = box_count(box) - 1;
    int first = box == st->list ? pinned_count(st) : 0;
    gboolean movable = !tab_pinned(tab);  /* home and root: only Back to start */
    GtkWidget *movers[] = { st->menu_top, st->menu_up, st->menu_down, st->menu_bottom,
                            st->menu_sep1, st->menu_park, st->menu_sep2, st->menu_close };
    for (gsize i = 0; i < G_N_ELEMENTS(movers); i++)
        gtk_widget_set_visible(movers[i], movable);
    gtk_widget_set_sensitive(st->menu_top, idx > first);
    gtk_widget_set_sensitive(st->menu_up, idx > first);
    gtk_widget_set_sensitive(st->menu_down, idx < last);
    gtk_widget_set_sensitive(st->menu_bottom, idx < last);
    gtk_button_set_label(GTK_BUTTON(st->menu_park), box == st->parked ? "Unpark" : "Park");
    gtk_label_set_xalign(GTK_LABEL(gtk_button_get_child(GTK_BUTTON(st->menu_park))), 0.0f);
    gtk_widget_set_visible(st->menu_unmount, tab->mount != NULL);
    gtk_widget_set_visible(st->menu_sep2, movable || tab->mount);
    if (tab->mount) {
        gtk_button_set_label(GTK_BUTTON(st->menu_unmount),
                             g_mount_can_eject(tab->mount) ? "Eject" : "Unmount");
        gtk_label_set_xalign(GTK_LABEL(gtk_button_get_child(GTK_BUTTON(st->menu_unmount))), 0.0f);
    }

    gtk_popover_set_pointing_to(GTK_POPOVER(st->menu), &r);
    gtk_popover_popup(GTK_POPOVER(st->menu));
}

/* ------------------------------------------------------------------ */
/* Creating tabs                                                      */

static void tab_set_icon(SfTab *tab)
{
    switch (tab->kind) {
    case TAB_EMPTY:  set_icon(tab->icon, "folder-new-symbolic"); break;
    case TAB_HOME:   set_icon(tab->icon, "user-home-symbolic"); break;
    case TAB_ROOT:   set_icon(tab->icon, "drive-harddisk-system-symbolic"); break;
    case TAB_FOLDER: set_icon(tab->icon, "folder-symbolic"); break;
    case TAB_MEDIA: {
        GIcon *icon = tab->mount ? g_mount_get_symbolic_icon(tab->mount) : NULL;
        if (icon) {
            set_gicon(tab->icon, icon);
            g_object_unref(icon);
        } else {
            set_icon(tab->icon, "drive-removable-media-symbolic");
        }
        break;
    }
    }
}

static void on_row_click(GtkGestureClick *gesture, int n_press, double x, double y, SfTab *tab)
{
    (void)x; (void)y;
    if (!tab_live(tab))
        return;
    guint button = gtk_gesture_single_get_current_button(GTK_GESTURE_SINGLE(gesture));
    if (button == GDK_BUTTON_PRIMARY && n_press == 2) {
        tab_reset(tab);
    } else if (button == GDK_BUTTON_MIDDLE) {
        /* tell the sidebar's own middle-click handler to leave this one alone */
        tab->win->middle_time =
            gtk_event_controller_get_current_event_time(GTK_EVENT_CONTROLLER(gesture));
        GdkModifierType mods =
            gtk_event_controller_get_current_event_state(GTK_EVENT_CONTROLLER(gesture));
        if (mods & GDK_SHIFT_MASK)
            tab_close(tab);
        else
            tab_toggle_parked(tab);
    } else if (button == GDK_BUTTON_SECONDARY) {
        show_menu(tab);
    }
}

static GtkWidget *empty_page_new(void)
{
    GtkWidget *icon = icon_new("folder-new-symbolic", 48);
    gtk_widget_add_css_class(icon, "sf-status");
    GtkWidget *label = gtk_label_new("Type a location in the title bar");
    gtk_widget_add_css_class(label, "sf-empty-title");
    GtkWidget *hint = gtk_label_new("Press Ctrl+L to edit the location; Tab completes it");
    gtk_widget_add_css_class(hint, "sf-status");
    GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
    gtk_widget_set_halign(box, GTK_ALIGN_CENTER);
    gtk_widget_set_valign(box, GTK_ALIGN_CENTER);
    gtk_box_append(GTK_BOX(box), icon);
    gtk_box_append(GTK_BOX(box), label);
    gtk_box_append(GTK_BOX(box), hint);
    GtkWidget *page = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_widget_add_css_class(page, "sf-empty-page");
    gtk_widget_set_vexpand(box, TRUE);
    gtk_box_append(GTK_BOX(page), box);
    return page;
}

/*
 * A new tab: kind and root say what it shows (NULL for an empty tab).
 * It goes after the current tab, or at the end with at_end.
 */
static SfTab *tab_new(SfWindow *st, TabKind kind, GFile *root, const char *name,
                      GMount *mount, gboolean at_end)
{
    SfTab *tab = g_rc_box_new0(SfTab);
    tab->win = st;
    tab->kind = kind;
    tab->root = root ? g_object_ref(root) : NULL;
    tab->name = name ? g_strdup(name) : root ? file_display_name(root) : g_strdup("New tab");
    tab->mount = mount ? g_object_ref(mount) : NULL;
    tab->trail = files_array();
    tab->bars = g_ptr_array_new_with_free_func(g_object_unref);

    /* page: folder bars | file list | details */
    tab->bars_box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    gtk_widget_set_visible(tab->bars_box, FALSE);
    gtk_widget_add_css_class(tab->bars_box, "sf-bars");
    GtkWidget *browse = tab->browse = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    gtk_box_append(GTK_BOX(browse), tab->bars_box);
    gtk_box_append(GTK_BOX(browse), file_list_new(tab));
    gtk_box_append(GTK_BOX(browse), details_new(tab));
    tab->menu = gtk_popover_menu_new_from_model(NULL);
    gtk_popover_set_has_arrow(GTK_POPOVER(tab->menu), FALSE);
    gtk_widget_set_halign(tab->menu, GTK_ALIGN_START);
    gtk_widget_set_parent(tab->menu, browse);  /* GtkBox unparents it on dispose */

    tab->page_stack = gtk_stack_new();
    gtk_stack_add_named(GTK_STACK(tab->page_stack), empty_page_new(), "empty");
    gtk_stack_add_named(GTK_STACK(tab->page_stack), browse, "browse");
    tab->page = tab->page_stack;
    g_object_set_data_full(G_OBJECT(tab->page), "sf-tab", tab_ref(tab), tab_page_gone);
    gtk_stack_add_child(st->stack, tab->page);

    /* sidebar row */
    tab->icon = gtk_image_new();
    gtk_image_set_pixel_size(GTK_IMAGE(tab->icon), 18);
    gtk_widget_set_halign(tab->icon, GTK_ALIGN_CENTER);
    tab_set_icon(tab);

    tab->row = gtk_list_box_row_new();
    gtk_list_box_row_set_child(GTK_LIST_BOX_ROW(tab->row), tab->icon);
    gtk_widget_set_focusable(tab->row, FALSE);
    g_object_set_data_full(G_OBJECT(tab->row), "sf-tab", tab, tab_row_gone);  /* first ref */

    GtkEventController *motion = gtk_event_controller_motion_new();
    g_signal_connect(motion, "enter", G_CALLBACK(on_tab_enter), tab);
    g_signal_connect(motion, "leave", G_CALLBACK(on_tab_leave), tab);
    gtk_widget_add_controller(tab->row, motion);

    GtkDragSource *drag = gtk_drag_source_new();
    gtk_drag_source_set_actions(drag, GDK_ACTION_MOVE);
    g_signal_connect(drag, "prepare", G_CALLBACK(on_drag_prepare), tab);
    g_signal_connect(drag, "drag-begin", G_CALLBACK(on_drag_begin), tab);
    gtk_widget_add_controller(tab->row, GTK_EVENT_CONTROLLER(drag));

    GtkGesture *click = gtk_gesture_click_new();
    gtk_gesture_single_set_button(GTK_GESTURE_SINGLE(click), 0);  /* any button */
    g_signal_connect(click, "pressed", G_CALLBACK(on_row_click), tab);
    gtk_widget_add_controller(tab->row, GTK_EVENT_CONTROLLER(click));

    GtkDropTarget *files = file_drop_target_new();
    g_signal_connect(files, "enter", G_CALLBACK(on_tab_drop_motion), tab);
    g_signal_connect(files, "motion", G_CALLBACK(on_tab_drop_motion), tab);
    g_signal_connect(files, "leave", G_CALLBACK(on_tab_drop_leave), tab);
    g_signal_connect(files, "drop", G_CALLBACK(on_tab_drop), tab);
    gtk_widget_add_controller(tab->row, GTK_EVENT_CONTROLLER(files));

    /* right after the current tab (below home and root); always in the top list */
    SfTab *cur = current_tab(st);
    int pos = !at_end && cur && tab_box(cur) == st->list
            ? gtk_list_box_row_get_index(GTK_LIST_BOX_ROW(cur->row)) + 1 : -1;
    if (pos != -1)
        pos = MAX(pos, pinned_count(st));
    gtk_list_box_insert(st->list, tab->row, pos);

    tab_refresh(tab, NULL);
    return tab;
}

static void tab_new_empty(SfWindow *st)
{
    select_tab(tab_new(st, TAB_EMPTY, NULL, NULL, NULL, FALSE));
}

/* ------------------------------------------------------------------ */
/* Mounted media                                                      */

static gboolean mount_wanted(GMount *mount)
{
    if (g_mount_is_shadowed(mount))
        return FALSE;
    GFile *root = g_mount_get_root(mount);
    char *path = g_file_get_path(root);
    gboolean wanted = !path || (!g_str_equal(path, "/") && !g_str_equal(path, g_get_home_dir()));
    g_free(path);
    g_object_unref(root);
    return wanted;
}

static SfTab *tab_for_mount(SfWindow *st, GMount *mount)
{
    for (int i = 0; ; i++) {
        SfTab *tab = tab_at(st, i);
        if (!tab)
            return NULL;
        if (tab->mount == mount)
            return tab;
    }
}

static void add_mount_tab(SfWindow *st, GMount *mount)
{
    if (!mount_wanted(mount) || tab_for_mount(st, mount))
        return;
    GFile *root = g_mount_get_root(mount);
    char *name = g_mount_get_name(mount);
    tab_new(st, TAB_MEDIA, root, name, mount, TRUE);
    g_free(name);
    g_object_unref(root);
}

static void on_mount_added(GVolumeMonitor *m, GMount *mount, SfWindow *st)
{
    (void)m;
    add_mount_tab(st, mount);
}

static void on_mount_removed(GVolumeMonitor *m, GMount *mount, SfWindow *st)
{
    (void)m;
    SfTab *tab = tab_for_mount(st, mount);
    if (tab)
        tab_close(tab);
}

static void on_mount_changed(GVolumeMonitor *m, GMount *mount, SfWindow *st)
{
    (void)m;
    SfTab *tab = tab_for_mount(st, mount);
    if (tab && !mount_wanted(mount))
        tab_close(tab);
    else if (!tab)
        add_mount_tab(st, mount);
}

static void add_default_tabs(SfWindow *st)
{
    GFile *home = g_file_new_for_path(g_get_home_dir());
    GFile *root = g_file_new_for_path("/");
    tab_new(st, TAB_HOME, home, "Home", NULL, TRUE);
    tab_new(st, TAB_ROOT, root, "File system", NULL, TRUE);
    g_object_unref(home);
    g_object_unref(root);

    GList *mounts = g_volume_monitor_get_mounts(st->monitor);
    for (GList *l = mounts; l; l = l->next)
        add_mount_tab(st, l->data);
    g_list_free_full(mounts, g_object_unref);
}

/* ------------------------------------------------------------------ */
/* Dragging tab icons                                                 */

/*
 * A tab icon can be dragged to a new place: between other icons in either
 * group, or into the empty space at the bottom to park it. The drag starts
 * only after the pointer has moved a few pixels, so clicks work as before.
 */

static GdkContentProvider *on_drag_prepare(GtkDragSource *src, double x, double y, SfTab *tab)
{
    (void)src; (void)x; (void)y;
    if (!tab_live(tab) || tab_pinned(tab))
        return NULL;
    return gdk_content_provider_new_typed(GTK_TYPE_LIST_BOX_ROW, tab->row);
}

static void on_drag_begin(GtkDragSource *src, GdkDrag *drag, SfTab *tab)
{
    (void)drag;
    if (!tab_live(tab))
        return;
    GdkPaintable *icon = gtk_widget_paintable_new(tab->icon);
    gtk_drag_source_set_icon(src, icon, 9, 9);
    g_object_unref(icon);
}

/*
 * Where a drop at (x, y) in the sidebar area would put a tab: the list and
 * position, and the y of the line that shows it.
 */
static void drop_spot(SfWindow *st, double x, double y,
                      GtkListBox **box, int *pos, double *line_y)
{
    GtkWidget *area = st->sidebar_area;
    graphene_rect_t b;
    GtkWidget *hit = gtk_widget_pick(area, x, y, GTK_PICK_DEFAULT);
    GtkWidget *row = hit ? gtk_widget_get_ancestor(hit, GTK_TYPE_LIST_BOX_ROW) : NULL;
    if (row && gtk_widget_compute_bounds(row, area, &b)) {
        gboolean after = y > b.origin.y + b.size.height / 2;
        *box = GTK_LIST_BOX(gtk_widget_get_parent(row));
        *pos = gtk_list_box_row_get_index(GTK_LIST_BOX_ROW(row)) + (after ? 1 : 0);
        *line_y = after ? b.origin.y + b.size.height + 1 : b.origin.y - 3;
        return;
    }

    /* above the (centred) icons: first, after home and root */
    GtkListBoxRow *top = gtk_list_box_get_row_at_index(st->list, 0);
    if (top && gtk_widget_compute_bounds(GTK_WIDGET(top), area, &b) && y < b.origin.y) {
        int first = pinned_count(st);
        GtkListBoxRow *r = gtk_list_box_get_row_at_index(st->list, first);
        GtkListBoxRow *prev = first ? gtk_list_box_get_row_at_index(st->list, first - 1) : NULL;
        *box = st->list;
        *pos = first;
        if (r && gtk_widget_compute_bounds(GTK_WIDGET(r), area, &b))
            *line_y = b.origin.y - 3;
        else if (prev && gtk_widget_compute_bounds(GTK_WIDGET(prev), area, &b))
            *line_y = b.origin.y + b.size.height + 1;
        else
            *line_y = y;
        return;
    }

    /* not over an icon: at or above the + it goes to the end of the top list, */
    double add_bottom = 0;
    if (gtk_widget_compute_bounds(st->add, area, &b))
        add_bottom = b.origin.y + b.size.height;
    if (y <= add_bottom) {
        int n = box_count(st->list);
        *box = st->list;
        *pos = -1;
        *line_y = b.origin.y - 1;
        GtkListBoxRow *last = n ? gtk_list_box_get_row_at_index(st->list, n - 1) : NULL;
        if (last && gtk_widget_compute_bounds(GTK_WIDGET(last), area, &b))
            *line_y = b.origin.y + b.size.height + 1;
        return;
    }
    /* below it, it is parked: above the parked tabs, or after the last one */
    *box = st->parked;
    int n = box_count(st->parked);
    GtkListBoxRow *first = n ? gtk_list_box_get_row_at_index(st->parked, 0) : NULL;
    if (first && gtk_widget_compute_bounds(GTK_WIDGET(first), area, &b) && y < b.origin.y) {
        *pos = 0;
        *line_y = b.origin.y - 3;
        return;
    }
    *pos = -1;
    GtkListBoxRow *last = n ? gtk_list_box_get_row_at_index(st->parked, n - 1) : NULL;
    if (last && gtk_widget_compute_bounds(GTK_WIDGET(last), area, &b))
        *line_y = b.origin.y + b.size.height + 1;
    else
        *line_y = gtk_widget_get_height(area) - 6;
}

static GdkDragAction on_drop_motion(GtkDropTarget *target, double x, double y, SfWindow *st)
{
    (void)target;
    GtkListBox *box;
    int pos;
    double line_y;
    drop_spot(st, x, y, &box, &pos, &line_y);
    gtk_widget_set_margin_top(st->drop_line, MAX(0, (int)line_y));
    gtk_widget_set_visible(st->drop_line, TRUE);
    return GDK_ACTION_MOVE;
}

static void on_drop_leave(GtkDropTarget *target, SfWindow *st)
{
    (void)target;
    gtk_widget_set_visible(st->drop_line, FALSE);
}

static gboolean on_drop(GtkDropTarget *target, const GValue *value,
                        double x, double y, SfWindow *st)
{
    (void)target;
    gtk_widget_set_visible(st->drop_line, FALSE);
    GtkWidget *row = g_value_get_object(value);
    SfTab *tab = row ? tab_from_row(GTK_LIST_BOX_ROW(row)) : NULL;
    if (!tab_live(tab) || tab->win != st)
        return FALSE;

    GtkListBox *box;
    int pos;
    double line_y;
    drop_spot(st, x, y, &box, &pos, &line_y);
    /* positions count the dragged row itself while it is still in place */
    if (box == tab_box(tab) && pos != -1) {
        int idx = gtk_list_box_row_get_index(GTK_LIST_BOX_ROW(tab->row));
        if (pos > idx)
            pos--;
        if (pos == idx)
            return TRUE;
    }
    tab_reinsert(tab, box, pos);
    return TRUE;
}

/* ------------------------------------------------------------------ */
/* Sidebar                                                            */

static void focus_content(SfWindow *st)
{
    SfTab *tab = current_tab(st);
    if (tab && tab->root)
        gtk_widget_grab_focus(GTK_WIDGET(tab->view));
}

/* The two lists share one selection: selecting a tab in one clears the other. */
static void on_row_selected(GtkListBox *list, GtkListBoxRow *row, SfWindow *st)
{
    SfTab *tab = tab_from_row(row);
    if (!tab_live(tab)) {
        /* the selected tab was clicked away (Ctrl+click): select it again */
        if (!row && !st->moving && st->current && tab_live(st->current) &&
            tab_box(st->current) == list)
            gtk_list_box_select_row(list, GTK_LIST_BOX_ROW(st->current->row));
        return;
    }
    if (st->current == tab)
        return;
    st->current = tab;
    gtk_list_box_unselect_all(list == st->list ? st->parked : st->list);
    gtk_stack_set_visible_child(st->stack, tab->page);
    if (st->editing)
        path_edit_end(st);
    update_title(st);
    actions_update(st);
    if (tab->root)
        focus_content(st);
    else
        path_edit_start(st);
}

static void on_add_clicked(GtkButton *button, SfWindow *st)
{
    (void)button;
    tab_new_empty(st);
}

/* Middle-click on the sidebar outside the tab icons opens a new tab. */
static void on_sidebar_middle(GtkGestureClick *gesture, int n_press,
                              double x, double y, SfWindow *st)
{
    (void)n_press;
    guint32 t = gtk_event_controller_get_current_event_time(GTK_EVENT_CONTROLLER(gesture));
    if (t != 0 && t == st->middle_time)
        return;  /* a tab icon got this click */
    GtkWidget *hit = gtk_widget_pick(st->sidebar, x, y, GTK_PICK_DEFAULT);
    if (hit && gtk_widget_get_ancestor(hit, GTK_TYPE_LIST_BOX_ROW))
        return;
    tab_new_empty(st);
}

static void select_relative(SfWindow *st, int delta)
{
    SfTab *cur = current_tab(st);
    int n = tab_count(st);
    if (!cur || n == 0)
        return;
    int idx = tab_index(cur);
    select_tab(tab_at(st, ((idx + delta) % n + n) % n));
}

/* ------------------------------------------------------------------ */
/* Location field                                                     */

/*
 * The path on the left of the title bar looks like a title until clicked
 * (or Ctrl+L): then it becomes an editable field holding the full path.
 * Enter goes there, Tab completes, Escape puts the current path back.
 */

static void path_edit_start(SfWindow *st)
{
    SfTab *tab = current_tab(st);
    if (!tab)
        return;
    char *text = tab->root ? g_file_get_parse_name(tab_dir(tab)) : g_strdup("");
    if (tab->root && g_file_is_native(tab_dir(tab)) && !g_str_has_suffix(text, "/")) {
        char *t = g_strconcat(text, "/", NULL);
        g_free(text);
        text = t;
    }
    gtk_editable_set_text(GTK_EDITABLE(st->path_text), text);
    g_free(text);
    st->editing = TRUE;
    gtk_widget_set_halign(st->path_stack, GTK_ALIGN_FILL);
    gtk_stack_set_visible_child_name(GTK_STACK(st->path_stack), "edit");
    gtk_widget_grab_focus(st->path_text);
    gtk_editable_select_region(GTK_EDITABLE(st->path_text), 0, -1);
}

static void path_edit_end(SfWindow *st)
{
    if (!st->editing)
        return;
    st->editing = FALSE;
    gtk_widget_remove_css_class(st->path_text, "error");
    gtk_widget_set_halign(st->path_stack, GTK_ALIGN_START);
    gtk_stack_set_visible_child_name(GTK_STACK(st->path_stack), "show");
    update_title(st);
    focus_content(st);
}

static gboolean path_error_done(gpointer data)
{
    SfWindow *st = data;
    st->error_id = 0;
    gtk_widget_remove_css_class(st->path_text, "error");
    return G_SOURCE_REMOVE;
}

static void path_error(SfWindow *st)
{
    gtk_widget_add_css_class(st->path_text, "error");
    if (st->error_id)
        g_source_remove(st->error_id);
    st->error_id = g_timeout_add(900, path_error_done, st);
}

/* What the user typed, as a file: "~" expanded, relative to the shown folder. */
static GFile *path_parse(SfWindow *st, const char *input)
{
    char *text = g_strstrip(g_strdup(input));
    GFile *file = NULL;
    if (!*text) {
        g_free(text);
        return NULL;
    }
    if (text[0] == '~' && (text[1] == '\0' || text[1] == '/')) {
        char *full = g_strconcat(g_get_home_dir(), text + 1, NULL);
        file = g_file_new_for_path(full);
        g_free(full);
    } else if (text[0] == '/' || strstr(text, "://")) {
        file = g_file_parse_name(text);
    } else {
        SfTab *tab = current_tab(st);
        GFile *base = tab && tab->root ? g_object_ref(tab_dir(tab))
                                       : g_file_new_for_path(g_get_home_dir());
        file = g_file_resolve_relative_path(base, text);
        g_object_unref(base);
    }
    g_free(text);
    return file;
}

static void on_path_activate(GtkText *text, SfWindow *st)
{
    (void)text;
    SfTab *tab = current_tab(st);
    GFile *file = path_parse(st, gtk_editable_get_text(GTK_EDITABLE(st->path_text)));
    GFileType type = file ? g_file_query_file_type(file, G_FILE_QUERY_INFO_NONE, NULL)
                          : G_FILE_TYPE_UNKNOWN;
    if (!tab || type == G_FILE_TYPE_UNKNOWN) {
        path_error(st);
        g_clear_object(&file);
        return;
    }
    path_edit_end(st);
    tab_go(tab, file, type == G_FILE_TYPE_DIRECTORY || type == G_FILE_TYPE_MOUNTABLE);
    update_title(st);
    focus_content(st);
    g_object_unref(file);
}

static gboolean on_path_key(GtkEventControllerKey *c, guint keyval, guint keycode,
                            GdkModifierType state, SfWindow *st)
{
    (void)c; (void)keycode; (void)state;
    if (keyval == GDK_KEY_Escape) {
        path_edit_end(st);
        return TRUE;
    }
    if (keyval == GDK_KEY_Tab) {
        const char *text = gtk_editable_get_text(GTK_EDITABLE(st->path_text));
        char *suffix = g_filename_completer_get_completion_suffix(st->completer, text);
        if (suffix && *suffix) {
            int pos = (int)g_utf8_strlen(text, -1);
            gtk_editable_insert_text(GTK_EDITABLE(st->path_text), suffix, -1, &pos);
            gtk_editable_set_position(GTK_EDITABLE(st->path_text), -1);
        } else {
            gtk_widget_error_bell(st->path_text);
        }
        g_free(suffix);
        return TRUE;  /* Tab never moves the focus away from here */
    }
    return FALSE;
}

/* Clicking elsewhere ends editing; switching to another window does not. */
static void on_path_focus_leave(GtkEventControllerFocus *c, SfWindow *st)
{
    (void)c;
    if (gtk_window_is_active(st->window))
        path_edit_end(st);
}

static void on_path_click(GtkGestureClick *g, int n, double x, double y, SfWindow *st)
{
    (void)n; (void)x; (void)y;
    gtk_gesture_set_state(GTK_GESTURE(g), GTK_EVENT_SEQUENCE_CLAIMED);  /* not a window drag */
    path_edit_start(st);
}

/* ------------------------------------------------------------------ */
/* Keyboard shortcuts                                                 */

#define SHORTCUT(name) \
    static gboolean name(GtkWidget *w, GVariant *args, gpointer data)
#define UNUSED (void)w; (void)args

SHORTCUT(sc_new_tab)    { UNUSED; tab_new_empty(data); return TRUE; }
SHORTCUT(sc_close_tab)  { UNUSED; tab_close(current_tab(data)); return TRUE; }
SHORTCUT(sc_next_tab)   { UNUSED; select_relative(data, +1); return TRUE; }
SHORTCUT(sc_prev_tab)   { UNUSED; select_relative(data, -1); return TRUE; }
SHORTCUT(sc_move_down)  { UNUSED; tab_move(current_tab(data), +1); return TRUE; }
SHORTCUT(sc_move_up)    { UNUSED; tab_move(current_tab(data), -1); return TRUE; }
SHORTCUT(sc_up)         { UNUSED; tab_up(current_tab(data)); return TRUE; }
SHORTCUT(sc_location)   { UNUSED; path_edit_start(data); return TRUE; }
SHORTCUT(sc_hidden)     { UNUSED; toggle_hidden(((SfWindow *)data)->app); return TRUE; }

/* File keys act on the list, but leave text fields (the location) alone. */
SHORTCUT(sc_action)
{
    (void)w;
    SfWindow *st = data;
    GtkWidget *focus = gtk_root_get_focus(GTK_ROOT(st->window));
    if (focus && GTK_IS_EDITABLE(focus))
        return FALSE;
    const char *name = g_variant_get_string(args, NULL);
    if (!g_action_group_get_action_enabled(G_ACTION_GROUP(st->actions), name))
        return FALSE;
    g_action_group_activate_action(G_ACTION_GROUP(st->actions), name, NULL);
    return TRUE;
}

SHORTCUT(sc_goto_tab)
{
    (void)w;
    select_tab(tab_at(data, g_variant_get_int32(args)));
    return TRUE;
}

SHORTCUT(sc_new_window)
{
    UNUSED;
    SfWindow *nw = window_new(((SfWindow *)data)->app);
    add_default_tabs(nw);
    select_tab(tab_at(nw, 0));
    gtk_window_present(nw->window);
    return TRUE;
}

SHORTCUT(sc_fullscreen)
{
    UNUSED;
    SfWindow *st = data;
    if (gtk_window_is_fullscreen(st->window))
        gtk_window_unfullscreen(st->window);
    else
        gtk_window_fullscreen(st->window);
    return TRUE;
}

SHORTCUT(sc_toggle_sidebar)
{
    UNUSED;
    SfWindow *st = data;
    gboolean show = !gtk_widget_get_visible(st->sidebar);
    gtk_widget_set_visible(st->sidebar, show);
    return TRUE;
}

static void add_shortcut(GtkShortcutController *ctrl, const char *accel,
                         GtkShortcutFunc func, SfWindow *st, GVariant *args)
{
    GtkShortcutTrigger *trigger = gtk_shortcut_trigger_parse_string(accel);
    g_return_if_fail(trigger != NULL);
    GtkShortcut *sc = gtk_shortcut_new(trigger, gtk_callback_action_new(func, st, NULL));
    if (args)
        gtk_shortcut_set_arguments(sc, args);
    gtk_shortcut_controller_add_shortcut(ctrl, sc);
}

/* The mouse's back button goes back too: up a folder, closing the last bar. */
static void on_mouse_back(GtkGestureClick *g, int n, double x, double y, SfWindow *st)
{
    (void)g; (void)n; (void)x; (void)y;
    tab_up(current_tab(st));
}

static void install_shortcuts(SfWindow *st)
{
    GtkEventController *c = gtk_shortcut_controller_new();
    GtkShortcutController *sc = GTK_SHORTCUT_CONTROLLER(c);
    gtk_event_controller_set_propagation_phase(c, GTK_PHASE_CAPTURE);

    add_shortcut(sc, "<Control>t",                sc_new_tab, st, NULL);
    add_shortcut(sc, "<Control>w",                sc_close_tab, st, NULL);
    add_shortcut(sc, "<Control>n",                sc_new_window, st, NULL);
    add_shortcut(sc, "<Control>Page_Down",        sc_next_tab, st, NULL);
    add_shortcut(sc, "<Control>Page_Up",          sc_prev_tab, st, NULL);
    add_shortcut(sc, "<Control><Shift>Page_Down", sc_move_down, st, NULL);
    add_shortcut(sc, "<Control><Shift>Page_Up",   sc_move_up, st, NULL);
    add_shortcut(sc, "<Alt>Left",                 sc_up, st, NULL);
    add_shortcut(sc, "<Alt>Up",                   sc_up, st, NULL);
    add_shortcut(sc, "<Control>l",                sc_location, st, NULL);
    add_shortcut(sc, "<Control>h",                sc_hidden, st, NULL);
    add_shortcut(sc, "<Control><Shift>b",         sc_toggle_sidebar, st, NULL);
    add_shortcut(sc, "F11",                       sc_fullscreen, st, NULL);
    static const char *file_keys[][2] = {
        { "<Control>c", "copy" }, { "<Control>x", "cut" }, { "<Control>v", "paste" },
        { "F2", "rename" }, { "Delete", "delete" }, { "KP_Delete", "delete" },
        { "<Shift>Delete", "delete" }, { "<Shift>KP_Delete", "delete" },
        { "<Control><Shift>n", "new-folder" },
    };
    for (gsize i = 0; i < G_N_ELEMENTS(file_keys); i++)
        add_shortcut(sc, file_keys[i][0], sc_action, st, g_variant_new_string(file_keys[i][1]));
    for (int i = 1; i <= 9; i++) {
        char accel[16];
        g_snprintf(accel, sizeof accel, "<Alt>%d", i);
        add_shortcut(sc, accel, sc_goto_tab, st, g_variant_new_int32(i - 1));
    }
    gtk_widget_add_controller(GTK_WIDGET(st->window), c);

    GtkGesture *back = gtk_gesture_click_new();
    gtk_gesture_single_set_button(GTK_GESTURE_SINGLE(back), 8);
    g_signal_connect(back, "pressed", G_CALLBACK(on_mouse_back), st);
    gtk_widget_add_controller(GTK_WIDGET(st->window), GTK_EVENT_CONTROLLER(back));
}

/* ------------------------------------------------------------------ */
/* Title bar                                                          */

/*
 * stackfolder draws its own frame (client-side decorations) in the colours
 * of the labwc theme, so the title bar and the tab strip form one surface.
 * Buttons are drawn like stackterm's: 1.5px strokes in the text colour.
 */

typedef enum { GLYPH_MINIMIZE, GLYPH_MAXIMIZE, GLYPH_CLOSE, GLYPH_UP, GLYPH_PLUS } Glyph;

static void glyph_draw(GtkDrawingArea *area, cairo_t *cr, int w, int h, gpointer data)
{
    Glyph glyph = GPOINTER_TO_INT(data);
    GdkRGBA color;
    gtk_widget_get_color(GTK_WIDGET(area), &color);
    gdk_cairo_set_source_rgba(cr, &color);
    cairo_set_line_width(cr, 1.5);
    cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
    cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);

    const double s = 9, x = (w - s) / 2.0, y = (h - s) / 2.0;
    switch (glyph) {
    case GLYPH_MINIMIZE:
        cairo_move_to(cr, x + 0.75, y + s - 0.75);
        cairo_line_to(cr, x + s - 0.75, y + s - 0.75);
        break;
    case GLYPH_MAXIMIZE: {
        GtkRoot *root = gtk_widget_get_root(GTK_WIDGET(area));
        if (GTK_IS_WINDOW(root) && gtk_window_is_maximized(GTK_WINDOW(root))) {
            /* restore: two overlapping frames */
            cairo_rectangle(cr, x + 0.75, y + 2.75, s - 3.5, s - 3.5);
            cairo_move_to(cr, x + 2.75, y + 2.75);
            cairo_line_to(cr, x + 2.75, y + 0.75);
            cairo_line_to(cr, x + s - 0.75, y + 0.75);
            cairo_line_to(cr, x + s - 0.75, y + s - 2.75);
            cairo_line_to(cr, x + s - 2.75, y + s - 2.75);
        } else {
            cairo_rectangle(cr, x + 0.75, y + 0.75, s - 1.5, s - 1.5);
        }
        break;
    }
    case GLYPH_CLOSE:
        cairo_move_to(cr, x + 0.75, y + 0.75);
        cairo_line_to(cr, x + s - 0.75, y + s - 0.75);
        cairo_move_to(cr, x + s - 0.75, y + 0.75);
        cairo_line_to(cr, x + 0.75, y + s - 0.75);
        break;
    case GLYPH_UP:  /* drawn pointing left, though it goes up a folder */
        cairo_move_to(cr, x + s * 0.7, y + 0.75);
        cairo_line_to(cr, x + s * 0.25, y + s / 2);
        cairo_line_to(cr, x + s * 0.7, y + s - 0.75);
        break;
    case GLYPH_PLUS:
        cairo_move_to(cr, x + 0.75, y + s / 2);
        cairo_line_to(cr, x + s - 0.75, y + s / 2);
        cairo_move_to(cr, x + s / 2, y + 0.75);
        cairo_line_to(cr, x + s / 2, y + s - 0.75);
        break;
    }
    cairo_stroke(cr);
}

static GtkWidget *glyph_new(Glyph glyph)
{
    GtkWidget *area = gtk_drawing_area_new();
    gtk_drawing_area_set_content_width(GTK_DRAWING_AREA(area), 12);
    gtk_drawing_area_set_content_height(GTK_DRAWING_AREA(area), 12);
    gtk_drawing_area_set_draw_func(GTK_DRAWING_AREA(area), glyph_draw, GINT_TO_POINTER(glyph), NULL);
    gtk_widget_set_halign(area, GTK_ALIGN_CENTER);
    return area;
}

static void on_minimize(GtkButton *b, SfWindow *st) { (void)b; gtk_window_minimize(st->window); }
static void on_close(GtkButton *b, SfWindow *st)    { (void)b; gtk_window_close(st->window); }
static void on_up(GtkButton *b, SfWindow *st)       { (void)b; tab_up(current_tab(st)); }

static GtkWidget *glyph_new_close(void) { return glyph_new(GLYPH_CLOSE); }

static void on_maximize(GtkButton *b, SfWindow *st)
{
    (void)b;
    if (gtk_window_is_maximized(st->window))
        gtk_window_unmaximize(st->window);
    else
        gtk_window_maximize(st->window);
}

/*
 * On labwc with the Xfce panel, switching full screen or maximized makes the
 * compositor hand keyboard focus to another surface (panel or desktop) a few
 * milliseconds later. When the window loses focus right after such a switch,
 * ask for it back.
 */
static void on_window_state_changed(GObject *obj, GParamSpec *pspec, SfWindow *st)
{
    (void)obj; (void)pspec;
    st->state_changed_at = g_get_monotonic_time();
    /* the title bar stays in full screen; the window buttons have nothing to do */
    gtk_widget_set_visible(st->wbuttons, !gtk_window_is_fullscreen(st->window));
}

static void on_active_changed(GObject *obj, GParamSpec *pspec, SfWindow *st)
{
    (void)obj; (void)pspec;
    if (!gtk_window_is_active(st->window) &&
        g_get_monotonic_time() - st->state_changed_at < G_USEC_PER_SEC)
        gtk_window_present(st->window);
}

static void on_maximized_changed(GObject *obj, GParamSpec *pspec, SfWindow *st)
{
    (void)obj; (void)pspec;
    gtk_widget_queue_draw(st->max_glyph);
    /* the button restores when maximized: say so in its title bar hint */
    GtkWidget *button = gtk_widget_get_parent(st->max_glyph);
    const char *hint = gtk_window_is_maximized(st->window) ? "Restore" : "Maximize";
    g_object_set_data(G_OBJECT(button), "sf-hint", (gpointer)hint);
    if (st->hint_owner == button)
        hint_show(st, button, hint);
}

static GtkWidget *title_button(Glyph glyph, const char *hint, GCallback cb,
                               SfWindow *st, GtkWidget **glyph_out)
{
    GtkWidget *area = glyph_new(glyph);
    GtkWidget *button = gtk_button_new();
    gtk_button_set_child(GTK_BUTTON(button), area);
    gtk_widget_add_css_class(button, "flat");
    gtk_widget_add_css_class(button, "sf-wbutton");
    if (glyph == GLYPH_CLOSE)
        gtk_widget_add_css_class(button, "sf-wclose");
    gtk_widget_set_focusable(button, FALSE);
    g_signal_connect(button, "clicked", cb, st);
    hint_attach(st, button, hint);
    if (glyph_out)
        *glyph_out = area;
    return button;
}

static void build_titlebar(SfWindow *st)
{
    /*
     * Back sits above the tab icons, in a box as wide as the sidebar, so the
     * path starts where the content's inset does.
     */
    st->title_pad = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    GtkSizeGroup *group = gtk_size_group_new(GTK_SIZE_GROUP_HORIZONTAL);
    gtk_size_group_add_widget(group, st->title_pad);
    gtk_size_group_add_widget(group, st->sidebar);
    g_object_unref(group);

    st->up = title_button(GLYPH_UP, "Back (Alt+←)", G_CALLBACK(on_up), st, NULL);
    gtk_widget_add_css_class(st->up, "sf-back");
    gtk_widget_set_sensitive(st->up, FALSE);
    gtk_widget_set_hexpand(st->up, TRUE);
    gtk_widget_set_halign(st->up, GTK_ALIGN_CENTER);
    gtk_box_append(GTK_BOX(st->title_pad), st->up);
    gtk_widget_set_hexpand(st->title_pad, FALSE);  /* Back's expand stays inside */

    st->path_label = gtk_label_new(NULL);
    gtk_label_set_ellipsize(GTK_LABEL(st->path_label), PANGO_ELLIPSIZE_START);
    gtk_label_set_xalign(GTK_LABEL(st->path_label), 0.0f);
    gtk_label_set_single_line_mode(GTK_LABEL(st->path_label), TRUE);
    gtk_widget_add_css_class(st->path_label, "sf-path");
    gtk_widget_set_cursor_from_name(st->path_label, "text");
    gtk_widget_set_valign(st->path_label, GTK_ALIGN_CENTER);
    GtkGesture *click = gtk_gesture_click_new();
    g_signal_connect(click, "pressed", G_CALLBACK(on_path_click), st);
    gtk_widget_add_controller(st->path_label, GTK_EVENT_CONTROLLER(click));

    st->path_text = gtk_text_new();
    gtk_text_set_placeholder_text(GTK_TEXT(st->path_text), "Type a location, e.g. ~/Documents or /mnt");
    gtk_widget_add_css_class(st->path_text, "sf-path-edit");
    gtk_widget_set_valign(st->path_text, GTK_ALIGN_CENTER);
    gtk_widget_set_hexpand(st->path_text, TRUE);
    g_signal_connect(st->path_text, "activate", G_CALLBACK(on_path_activate), st);
    GtkEventController *keys = gtk_event_controller_key_new();
    gtk_event_controller_set_propagation_phase(keys, GTK_PHASE_CAPTURE);
    g_signal_connect(keys, "key-pressed", G_CALLBACK(on_path_key), st);
    gtk_widget_add_controller(st->path_text, keys);
    GtkEventController *focus = gtk_event_controller_focus_new();
    g_signal_connect(focus, "leave", G_CALLBACK(on_path_focus_leave), st);
    gtk_widget_add_controller(st->path_text, focus);

    st->completer = g_filename_completer_new();
    g_filename_completer_set_dirs_only(st->completer, FALSE);

    st->path_stack = gtk_stack_new();
    gtk_stack_set_hhomogeneous(GTK_STACK(st->path_stack), FALSE);
    gtk_stack_set_interpolate_size(GTK_STACK(st->path_stack), FALSE);
    gtk_stack_add_named(GTK_STACK(st->path_stack), st->path_label, "show");
    gtk_stack_add_named(GTK_STACK(st->path_stack), st->path_text, "edit");
    gtk_widget_set_halign(st->path_stack, GTK_ALIGN_START);
    gtk_widget_set_margin_end(st->path_stack, 12);

    GtkWidget *path_area = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    gtk_widget_set_hexpand(path_area, TRUE);
    gtk_box_append(GTK_BOX(path_area), st->path_stack);

    /* application name on the right, next to the window buttons */
    GtkWidget *app_name = gtk_label_new("StackFolder");
    gtk_widget_set_margin_end(app_name, 8);
    gtk_widget_add_css_class(app_name, "sf-appname");
    static char *version_info;
    if (!version_info)
        version_info = g_strdup_printf("StackFolder %s · GTK %u.%u.%u", VERSION,
                                       gtk_get_major_version(), gtk_get_minor_version(),
                                       gtk_get_micro_version());
    hint_attach(st, app_name, version_info);

    st->hint_label = gtk_label_new("");
    gtk_widget_set_margin_end(st->hint_label, 12);
    gtk_label_set_ellipsize(GTK_LABEL(st->hint_label), PANGO_ELLIPSIZE_MIDDLE);
    gtk_label_set_max_width_chars(GTK_LABEL(st->hint_label), 60);
    gtk_widget_add_css_class(st->hint_label, "sf-appname");
    gtk_widget_set_visible(st->hint_label, FALSE);

    GtkWidget *buttons = st->wbuttons = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    gtk_box_append(GTK_BOX(buttons), title_button(GLYPH_MINIMIZE, "Minimize",
                                                  G_CALLBACK(on_minimize), st, NULL));
    gtk_box_append(GTK_BOX(buttons), title_button(GLYPH_MAXIMIZE, "Maximize",
                                                  G_CALLBACK(on_maximize), st, &st->max_glyph));
    gtk_box_append(GTK_BOX(buttons), title_button(GLYPH_CLOSE, "Close",
                                                  G_CALLBACK(on_close), st, NULL));

    GtkWidget *bar = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    gtk_box_append(GTK_BOX(bar), st->title_pad);
    gtk_box_append(GTK_BOX(bar), path_area);
    gtk_box_append(GTK_BOX(bar), st->hint_label);
    gtk_box_append(GTK_BOX(bar), app_name);
    gtk_box_append(GTK_BOX(bar), buttons);

    /* drag to move, double-click to maximize, right-click for labwc's window menu */
    GtkWidget *handle = gtk_window_handle_new();
    gtk_window_handle_set_child(GTK_WINDOW_HANDLE(handle), bar);
    gtk_widget_add_css_class(handle, "sf-titlebar");
    st->titlebar = handle;
    /*
     * It goes in the window's content, above the body, both on one opaque
     * background. As GTK's own title bar the two would meet mid-pixel at
     * fractional scales, each half transparent there, and the desktop showed
     * through as a hairline. An empty, hidden title bar keeps the window
     * client-side decorated.
     */
    GtkWidget *none = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    gtk_widget_set_visible(none, FALSE);
    gtk_window_set_titlebar(st->window, none);

    g_signal_connect(st->window, "notify::maximized", G_CALLBACK(on_maximized_changed), st);
    g_signal_connect(st->window, "notify::maximized", G_CALLBACK(on_window_state_changed), st);
    g_signal_connect(st->window, "notify::fullscreened", G_CALLBACK(on_window_state_changed), st);
    g_signal_connect(st->window, "notify::is-active", G_CALLBACK(on_active_changed), st);
}

/* ------------------------------------------------------------------ */
/* Window                                                             */

static const char *css =
    ".sf-sidebar { background: " FRAME_COLOR "; }"
    ".sf-sidebar scrolledwindow, .sf-sidebar viewport, .sf-sidebar list"
    "  { background: transparent; }"
    ".sf-sidebar row { padding: 7px 0; margin: 2px 4px; border-radius: 6px; color: #a8a8a6; }"
    ".sf-sidebar .sf-parked { margin-bottom: 4px; }"
    ".sf-sidebar .sf-dropline { background: #ffffff; border-radius: 1px; }"
    ".sf-sidebar :drop(active) { box-shadow: none; }"
    /* no backgrounds: hovered and selected icons are just drawn bright white */
    ".sf-sidebar row, .sf-sidebar row:hover, .sf-sidebar row:selected,"
    ".sf-sidebar row:selected:hover, .sf-sidebar row:focus"
    "  { background: none; box-shadow: none; outline: none; }"
    ".sf-sidebar row:hover, .sf-sidebar row:selected { color: #ffffff; }"
    ".sf-sidebar .sf-add { margin: 0 4px 2px; padding: 2px 0 6px; min-height: 0;"
    "  border-radius: 6px; color: #a8a8a6; }"
    ".sf-sidebar .sf-add:hover { background: none; box-shadow: none; color: #ffffff; }"
    /* our own frame in the labwc theme's colour */
    "window.csd, .sf-frame { border-radius: 8px; }"
    "window.csd.maximized, window.csd.fullscreen, window.csd.tiled,"
    "window.csd.tiled-top, window.csd.tiled-bottom, window.csd.tiled-left,"
    "window.csd.tiled-right { border-radius: 0; }"
    "window.maximized .sf-frame, window.fullscreen .sf-frame, window.tiled .sf-frame,"
    "window.tiled-top .sf-frame, window.tiled-bottom .sf-frame, window.tiled-left .sf-frame,"
    "window.tiled-right .sf-frame { border-radius: 0; }"
    ".sf-frame { background: " FRAME_COLOR "; }"
    /* the shadow fills the seam with the title bar: at fractional scales they
     * meet mid-pixel, each half transparent there, and the desktop showed through */
    ".sf-body { background: " FRAME_COLOR "; }"
    "window.csd:not(.maximized):not(.fullscreen):not(.tiled) .sf-body"
    "  { padding: 0 4px 4px 0; }"
    /* no background of its own: at fractional scales a black one would show
     * as a hairline along the edges of the details pane */
    ".sf-content { border-radius: 8px; }"
    ".sf-empty-page { background: #000000; }"
    /* rounded all round: on the left it stacks on the last folder bar */
    ".sf-list-frame { border-radius: 8px; }"
    "window.maximized .sf-content, window.tiled .sf-content { border-radius: 8px 0 0 0; }"
    "window.fullscreen .sf-content { border-radius: 0; }"
    /* against the screen's edge the list's bottom corners are square */
    "window.maximized .sf-list-frame, window.fullscreen .sf-list-frame, window.tiled .sf-list-frame,"
    "window.tiled-bottom .sf-list-frame { border-radius: 8px 8px 0 0; }"
    /* title bar */
    ".sf-titlebar { background: " FRAME_COLOR "; min-height: 29px; }"
    ".sf-appname { font-family: Sans; font-size: 9pt; color: #a8a8a6; }"
    ".sf-appname:backdrop { color: #919190; }"
    ".sf-wbutton { min-width: 30px; min-height: 29px; padding: 0; margin: 0;"
    "  border-radius: 0; color: #eeeeec; background: none; box-shadow: none; }"
    ".sf-wbutton:backdrop { color: #919190; }"
    ".sf-wbutton:hover { background: #4c4c4c; }"
    ".sf-wclose:hover { background: #c01c28; color: #ffffff; }"
    ".sf-back { min-width: 26px; }"
    ".sf-back:disabled { color: #5c5c5a; }"
    ".sf-path { font-family: Sans; font-size: 9pt; font-weight: bold; color: #eeeeec;"
    "  padding: 3px 8px; border-radius: 5px; }"
    ".sf-path:hover { background: #444444; }"
    ".sf-path:backdrop { color: #919190; }"
    ".sf-path.sf-placeholder { font-weight: normal; color: #8a8a88; }"
    ".sf-path-edit { font-family: Sans; font-size: 9pt; color: #ffffff; background: #1e1e1e;"
    "  padding: 3px 8px; border-radius: 5px; caret-color: #ffffff; min-height: 0; }"
    ".sf-path-edit.error { background: #5a1e22; transition: background 150ms; }"
    ".sf-path-edit selection { background: #3d5a80; }"
    /* folder bars */
    /*
     * Rounded on the left, stacked: each bar's shadow runs on under the next
     * one, so its colour shows in the next bar's corners. It also fills the
     * mid-pixel seam between bars at fractional scales.
     */
    ".sf-bar { background: #141414; border-radius: 8px 0 0 8px; box-shadow: 8px 0 #141414; }"
    ".sf-bar.sf-bar-mid { background: #0e0e0e; box-shadow: 8px 0 #0e0e0e; }"
    "window.maximized .sf-bar, window.fullscreen .sf-bar, window.tiled .sf-bar,"
    "window.tiled-bottom .sf-bar { border-radius: 8px 0 0 0; }"
    ".sf-bar list { background: transparent; padding: 4px 0; }"
    ".sf-bar row { padding: 3px 10px; margin: 0 4px; border-radius: 5px; color: #9a9a98;"
    "  font-size: 9.5pt; min-height: 0; }"
    ".sf-bar row:hover { background: #222222; color: #eeeeec; }"
    /* the blue of the app icon's highlighted folders, deepened for white text */
    ".sf-bar row:selected, .sf-bar row:selected:hover { background: #2f6db0; color: #ffffff; }"
    /* resize grips blend in with what's around them; a line shows on hover only */
    ".sf-grip { min-width: 5px; background: none; box-shadow: none; }"
    ".sf-grip:hover { box-shadow: inset 1px 0 #6a6a6a; }"
    /* file list: black, like the terminal */
    ".sf-list, .sf-list > listview, .sf-list-area { background: #000000; font-size: 9.5pt; }"
    ".sf-list > listview { padding: 8px 0; }"
    ".sf-list > listview > row { border-radius: 8px; }"
    ".sf-list > listview > row > cell { padding: 12px 14px; }"
    ".sf-list > listview > row:hover { background: #161616; }"
    /* the same blue as the folder bars' highlight */
    ".sf-list > listview > row:selected, .sf-list > listview > row:selected:hover"
    "  { background: #2f6db0; color: #ffffff; }"
    ".sf-colgrip > box { min-width: 1px; background: transparent; }"
    ".sf-colgrip:hover > box { background: #6a6a6a; }"
    ".sf-drop { background: #2d5a8c; border-radius: 5px; }"
    ".sf-list > listview > row.sf-drop { background: #2d5a8c; }"
    ".sf-sidebar row.sf-drop { color: #ffffff; background: #2d5a8c; }"
    ".sf-dim { color: #9a9a98; }"
    ".sf-list > listview > row:selected .sf-dim { color: #dcdcda; }"  /* readable on the blue */
    ".sf-link { font-style: italic; }"
    ".sf-status { color: #777775; }"
    ".sf-empty-title { color: #cfcfcd; font-size: 12pt; }"
    /* details */
    ".sf-details { background: " FRAME_COLOR "; }"  /* one with the title bar */
    ".sf-details-box { padding: 28px 16px 20px 16px; }"
    ".sf-preview { padding: 12px 12px 12px 12px; }"
    ".sf-preview-frame { border-radius: 12px; background: #0a0a0a; }"
    /* space at the top and bottom that stays put while the text scrolls */
    ".sf-preview-textframe { padding: 10px 0; }"
    ".sf-preview-text, .sf-preview-text > text { font-size: 8.5pt; background: #0a0a0a; color: #cfcfcd; }"
    ".sf-preview-frame scrolledwindow, .sf-preview-frame viewport { background: transparent; }"
    ".sf-zoom-label { opacity: 0; transition: opacity 300ms; padding: 3px 10px; border-radius: 8px;"
    "  background: rgba(40, 40, 40, 0.85); color: #eeeeec; font-size: 9pt; }"
    ".sf-zoom-label.visible { opacity: 1; transition: opacity 80ms; }"
    ".sf-views { margin-bottom: 10px; }"
    ".sf-views button { min-height: 0; padding: 3px 14px; font-size: 8.5pt; border: none;"
    "  box-shadow: none; background: #2e2e2e; color: #a8a8a6; }"
    ".sf-views button:hover { background: #363636; color: #eeeeec; }"
    ".sf-views button:checked { background: #464646; color: #ffffff; }"
    ".sf-views button:first-child { border-radius: 8px 0 0 8px; }"
    ".sf-views button:last-child { border-radius: 0 8px 8px 0; }"
    ".sf-name { font-weight: bold; font-size: 10.5pt; color: #ffffff; }"
    ".sf-key { color: #8a8a88; font-size: 9pt; }"
    ".sf-val { color: #dcdcda; font-size: 9pt; }"
    /* file operation progress */
    ".sf-jobs { background: #262626; box-shadow: inset 0 1px #161616; }"
    ".sf-job { padding: 6px 8px 6px 14px; font-size: 9pt; color: #cfcfcd; }"
    ".sf-job-error { color: #f08a8a; }"
    ".sf-job-button { min-width: 24px; min-height: 24px; padding: 0; color: #a8a8a6; }"
    ".sf-job-button:hover { color: #ffffff; }"
    /* dialogs */
    ".sf-dlg-heading { font-weight: bold; font-size: 11pt; }"
    ".sf-dlg-text { color: #bdbdbb; }"
    ".sf-dlg-error { color: #f08a8a; }";

static void load_css(void)
{
    static gboolean loaded = FALSE;
    if (loaded)
        return;
    loaded = TRUE;
    g_object_set(gtk_settings_get_default(), "gtk-application-prefer-dark-theme", TRUE, NULL);
    GtkCssProvider *provider = gtk_css_provider_new();
    gtk_css_provider_load_from_string(provider, css);
    gtk_style_context_add_provider_for_display(
        gdk_display_get_default(), GTK_STYLE_PROVIDER(provider),
        GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
    g_object_unref(provider);
}

static void window_free(gpointer data)
{
    SfWindow *st = data;
    if (st->error_id)
        g_source_remove(st->error_id);
    spring_cancel(st);
    drop_highlight(st, NULL);
    for (GList *l = st->jobs; l; l = l->next) {
        Job *j = l->data;  /* keeps running; its window is gone */
        j->win = NULL;
        j->row = j->label = j->bar = j->button = NULL;
    }
    g_list_free(st->jobs);
    g_signal_handlers_disconnect_by_data(gdk_display_get_clipboard(gdk_display_get_default()), st);
    g_clear_object(&st->actions);
    g_signal_handlers_disconnect_by_data(st->monitor, st);
    g_object_unref(st->monitor);
    g_object_unref(st->completer);
    g_free(st);
}

static gboolean on_close_request(GtkWindow *window, SfWindow *st)
{
    (void)window;
    st->dying = TRUE;  /* tabs are torn down from here on: handlers keep out */
    return FALSE;
}

static SfWindow *window_new(GtkApplication *app)
{
    load_css();

    SfWindow *st = g_new0(SfWindow, 1);
    st->app = app;
    st->window = GTK_WINDOW(gtk_application_window_new(app));
    g_object_set_data_full(G_OBJECT(st->window), "sf-window", st, window_free);
    gtk_window_set_title(st->window, "StackFolder");
    gtk_window_set_default_size(st->window, 1200, 700);
    gtk_window_maximize(st->window);  /* restoring brings back the size above */
    g_signal_connect(st->window, "close-request", G_CALLBACK(on_close_request), st);
    g_signal_connect(st->window, "destroy", G_CALLBACK(on_close_request), st);
    st->monitor = g_volume_monitor_get();

    /* tab strip */
    st->list = GTK_LIST_BOX(gtk_list_box_new());
    st->parked = GTK_LIST_BOX(gtk_list_box_new());
    /* SINGLE, not BROWSE: one list must be able to have nothing selected */
    gtk_list_box_set_selection_mode(st->list, GTK_SELECTION_SINGLE);
    gtk_list_box_set_selection_mode(st->parked, GTK_SELECTION_SINGLE);
    g_signal_connect(st->list, "row-selected", G_CALLBACK(on_row_selected), st);
    g_signal_connect(st->parked, "row-selected", G_CALLBACK(on_row_selected), st);
    gtk_widget_set_valign(GTK_WIDGET(st->parked), GTK_ALIGN_END);
    gtk_widget_add_css_class(GTK_WIDGET(st->parked), "sf-parked");

    GtkWidget *add = st->add = gtk_button_new();
    gtk_button_set_child(GTK_BUTTON(add), glyph_new(GLYPH_PLUS));
    gtk_widget_add_css_class(add, "flat");
    gtk_widget_add_css_class(add, "sf-add");
    gtk_widget_set_focusable(add, FALSE);
    g_signal_connect(add, "clicked", G_CALLBACK(on_add_clicked), st);
    hint_attach(st, add, "New tab (Ctrl+T)");

    /* the tabs a little above the middle, the + button right below the last one */
    GtkWidget *column = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_box_append(GTK_BOX(column), GTK_WIDGET(st->list));
    gtk_box_append(GTK_BOX(column), add);

    GtkWidget *scroller = gtk_scrolled_window_new();
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroller),
                                   GTK_POLICY_NEVER, GTK_POLICY_EXTERNAL);
    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(scroller), bias_box_new(column));
    gtk_widget_set_vexpand(scroller, TRUE);

    GtkWidget *inner = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_box_append(GTK_BOX(inner), scroller);
    gtk_box_append(GTK_BOX(inner), GTK_WIDGET(st->parked));

    /* the drop line floats over the icons while a tab is dragged */
    st->drop_line = gtk_drawing_area_new();
    gtk_widget_add_css_class(st->drop_line, "sf-dropline");
    gtk_widget_set_size_request(st->drop_line, -1, 2);
    gtk_widget_set_valign(st->drop_line, GTK_ALIGN_START);
    gtk_widget_set_margin_start(st->drop_line, 8);
    gtk_widget_set_margin_end(st->drop_line, 8);
    gtk_widget_set_can_target(st->drop_line, FALSE);
    gtk_widget_set_visible(st->drop_line, FALSE);

    st->sidebar_area = gtk_overlay_new();
    gtk_overlay_set_child(GTK_OVERLAY(st->sidebar_area), inner);
    gtk_overlay_add_overlay(GTK_OVERLAY(st->sidebar_area), st->drop_line);
    gtk_widget_set_vexpand(st->sidebar_area, TRUE);

    GtkDropTarget *drop = gtk_drop_target_new(GTK_TYPE_LIST_BOX_ROW, GDK_ACTION_MOVE);
    g_signal_connect(drop, "motion", G_CALLBACK(on_drop_motion), st);
    g_signal_connect(drop, "enter", G_CALLBACK(on_drop_motion), st);
    g_signal_connect(drop, "leave", G_CALLBACK(on_drop_leave), st);
    g_signal_connect(drop, "drop", G_CALLBACK(on_drop), st);
    gtk_widget_add_controller(st->sidebar_area, GTK_EVENT_CONTROLLER(drop));

    st->sidebar = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_widget_add_css_class(st->sidebar, "sf-sidebar");
    gtk_widget_set_size_request(st->sidebar, 44, -1);
    gtk_box_append(GTK_BOX(st->sidebar), st->sidebar_area);
    build_menu(st);

    GtkGesture *middle = gtk_gesture_click_new();
    gtk_gesture_single_set_button(GTK_GESTURE_SINGLE(middle), GDK_BUTTON_MIDDLE);
    g_signal_connect(middle, "pressed", G_CALLBACK(on_sidebar_middle), st);
    gtk_widget_add_controller(st->sidebar, GTK_EVENT_CONTROLLER(middle));

    /* one page per tab */
    st->stack = GTK_STACK(gtk_stack_new());
    gtk_stack_set_transition_type(st->stack, GTK_STACK_TRANSITION_TYPE_NONE);
    gtk_widget_set_hexpand(GTK_WIDGET(st->stack), TRUE);
    gtk_widget_set_vexpand(GTK_WIDGET(st->stack), TRUE);

    /* progress of file operations, below the pages */
    st->jobs_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_widget_add_css_class(st->jobs_box, "sf-jobs");
    gtk_widget_set_visible(st->jobs_box, FALSE);

    GtkWidget *content = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_widget_add_css_class(content, "sf-content");
    gtk_widget_set_hexpand(content, TRUE);
    gtk_widget_set_overflow(content, GTK_OVERFLOW_HIDDEN);  /* clip to the rounded corner */
    gtk_box_append(GTK_BOX(content), GTK_WIDGET(st->stack));
    gtk_box_append(GTK_BOX(content), st->jobs_box);

    GtkWidget *hbox = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    gtk_widget_add_css_class(hbox, "sf-body");
    gtk_box_append(GTK_BOX(hbox), st->sidebar);
    gtk_box_append(GTK_BOX(hbox), content);

    build_titlebar(st);
    GtkWidget *frame = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_widget_add_css_class(frame, "sf-frame");
    gtk_box_append(GTK_BOX(frame), st->titlebar);
    gtk_box_append(GTK_BOX(frame), hbox);
    gtk_window_set_child(st->window, frame);
    install_shortcuts(st);
    actions_new(st);
    g_signal_connect(gtk_widget_get_clipboard(GTK_WIDGET(st->window)), "changed",
                     G_CALLBACK(on_clipboard_changed), st);

    g_signal_connect(st->monitor, "mount-added", G_CALLBACK(on_mount_added), st);
    g_signal_connect(st->monitor, "mount-removed", G_CALLBACK(on_mount_removed), st);
    g_signal_connect(st->monitor, "mount-changed", G_CALLBACK(on_mount_changed), st);
    return st;
}

/* ------------------------------------------------------------------ */

static void on_activate(GtkApplication *app, gpointer data)
{
    (void)data;
    SfWindow *st = window_new(app);
    add_default_tabs(st);
    select_tab(tab_at(st, 0));
    gtk_window_present(st->window);
}

/* stackfolder DIR...: the usual tabs, plus one per folder given (a file
 * given opens its folder with the file selected). */
static void on_open(GApplication *app, GFile **files, int n, const char *hint, gpointer data)
{
    (void)hint; (void)data;
    SfWindow *st = window_new(GTK_APPLICATION(app));
    add_default_tabs(st);
    SfTab *first = NULL;
    for (int i = 0; i < n; i++) {
        GFileType type = g_file_query_file_type(files[i], G_FILE_QUERY_INFO_NONE, NULL);
        if (type == G_FILE_TYPE_UNKNOWN)
            continue;
        SfTab *tab = tab_new(st, TAB_EMPTY, NULL, NULL, NULL, TRUE);
        tab_go(tab, files[i], type == G_FILE_TYPE_DIRECTORY);
        if (!first)
            first = tab;
    }
    select_tab(first ? first : tab_at(st, 0));
    gtk_window_present(st->window);
}

int main(int argc, char **argv)
{
    settings_load();
    GtkApplication *app = gtk_application_new(APP_ID, G_APPLICATION_HANDLES_OPEN);
    gtk_window_set_default_icon_name(APP_ID);
    g_signal_connect(app, "activate", G_CALLBACK(on_activate), NULL);
    g_signal_connect(app, "open", G_CALLBACK(on_open), NULL);
    int status = g_application_run(G_APPLICATION(app), argc, argv);
    g_object_unref(app);
    return status;
}
