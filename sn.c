#include <ctype.h>
#include <errno.h>
#include <dirent.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>

#include "config.h"

#ifndef PATH_MAX
#define PATH_MAX 4096
#endif

// Forward declarations for helpers used across sections
static int split_underscore_tags(const char *s, char out[][256], int maxn);
static int tag_contains(char arr[][256], int n, const char *tag);
static void join_tags_underscore(char arr[][256], int n, char *out, size_t outsz);
static int update_yaml_tags_in_file(const char *path, char tags[][256], int n);

static void die(const char *msg) {
    perror(msg);
    exit(1);
}

static void usage(void) {
    fprintf(stderr,
            "sn - minimal suckless-style note tool\n"
            "Usage:\n"
            "  sn new [--title [value]] [--tags [csv]] [-t csv] [-d dir] [--no-header] [--no-edit] [Title]\n"
            "  sn list [-t tag]\n"
            "  sn open <ID>|--pick\n"
            "  sn grep <pattern> [-- extra args]\n"
            "  sn backlinks <ID>\n"
            "  sn prop <ID> <key> <value>\n"
            "  sn tag add <ID> tag1,tag2 | sn tag rm <ID> tag1,tag2\n"
            "  sn mv <ID> [--title] [--tags]\n"
            "  sn link [--pick] [--md] [--text TXT] [--path] [<ID|path>]\n"
            "  sn title <ID|path>\n"
            "  sn pick [--path]\n");
}

static int ensure_dir(const char *path) {
    // simple mkdir -p
    char tmp[PATH_MAX];
    size_t len = strnlen(path, sizeof(tmp) - 1);
    if (len == 0 || len >= sizeof(tmp)) return -1;
    memcpy(tmp, path, len);
    tmp[len] = '\0';
    if (tmp[len - 1] == '/') tmp[len - 1] = '\0';

    for (char *p = tmp + 1; *p; p++) {
        if (*p == '/') {
            *p = '\0';
            if (mkdir(tmp, 0700) == -1 && errno != EEXIST) return -1;
            *p = '/';
        }
    }
    if (mkdir(tmp, 0700) == -1 && errno != EEXIST) return -1;
    return 0;
}

static void expand_tilde(const char *in, char *out, size_t outsz) {
    if (in[0] == '~') {
        const char *home = getenv("HOME");
        if (!home) home = "/"; // fallback
        snprintf(out, outsz, "%s%s", home, in + 1);
    } else {
        snprintf(out, outsz, "%s", in);
    }
}

static void join_path(const char *a, const char *b, char *out, size_t outsz) {
    if (a[0] == '\0') {
        snprintf(out, outsz, "%s", b);
        return;
    }
    size_t la = strlen(a);
    if (la && a[la - 1] == '/')
        snprintf(out, outsz, "%s%s", a, b);
    else
        snprintf(out, outsz, "%s/%s", a, b);
}

static void sanitize_slug(const char *in, char *out, size_t outsz) {
    size_t j = 0;
    int prevdash = 0;
    for (size_t i = 0; in[i] != '\0' && j + 1 < outsz; i++) {
        unsigned char c = (unsigned char)in[i];
        if (isalnum(c)) {
            out[j++] = (char)tolower(c);
            prevdash = 0;
        } else if (c == ' ' || c == '-' || c == '_' ) {
            if (!prevdash && j) {
                out[j++] = '-';
                prevdash = 1;
            }
        } else {
            // skip other chars
        }
    }
    // trim trailing dash
    while (j > 0 && out[j-1] == '-') j--;
    out[j] = '\0';
}

static void sanitize_tag(const char *in, char *out, size_t outsz) {
    size_t j = 0;
    for (size_t i = 0; in[i] != '\0' && j + 1 < outsz; i++) {
        unsigned char c = (unsigned char)in[i];
        if (isalnum(c) || c=='-' ) {
            out[j++] = (char)tolower(c);
        } // else skip
    }
    out[j] = '\0';
}

// removed: build_tags (unused)

static void make_id(char *out, size_t outsz) {
    time_t t = time(NULL);
    struct tm tm;
    localtime_r(&t, &tm);
    strftime(out, outsz, date_fmt, &tm);
}

static void detect_tool(const char *tool, int *found) {
    // naive PATH search
    char *path = getenv("PATH");
    if (!path) { *found = 0; return; }
    char pbuf[4096]; snprintf(pbuf, sizeof(pbuf), "%s", path);
    char *save = NULL; char *dir = strtok_r(pbuf, ":", &save);
    struct stat st;
    char cand[PATH_MAX];
    while (dir) {
        snprintf(cand, sizeof(cand), "%s/%s", dir, tool);
        if (stat(cand, &st) == 0 && (st.st_mode & S_IXUSR)) { *found = 1; return; }
        dir = strtok_r(NULL, ":", &save);
    }
    *found = 0;
}

static const char *get_editor(void) {
    const char *e = getenv("DNOTE_EDITOR");
    if (!e || !*e) e = getenv("EDITOR");
    if (!e || !*e) e = default_editor;
    return e;
}

static int spawn_shell(const char *cmd) {
    int rc = system(cmd);
    if (rc == -1) return -1;
    if (WIFEXITED(rc)) return WEXITSTATUS(rc);
    return rc;
}

static void yaml_quote(const char *in, char *out, size_t outsz) {
    // naive YAML double-quoted scalar escaping for quotes and backslashes
    size_t j = 0;
    if (outsz == 0) return;
    out[j++] = '"';
    for (size_t i = 0; in[i] && j + 2 < outsz; i++) {
        unsigned char c = (unsigned char)in[i];
        if (c == '"' || c == '\\') {
            if (j + 2 >= outsz) break;
            out[j++] = '\\';
            out[j++] = (char)c;
        } else if ((c >= 0 && c < 32)) {
            // skip control characters
        } else {
            out[j++] = (char)c;
        }
    }
    if (j < outsz) out[j++] = '"';
    if (j <= outsz) out[j] = '\0';
}

static void yaml_unquote_trim(char *s) {
    // Trim leading/trailing spaces and surrounding double quotes if present
    // Operates in place
    if (!s) return;
    // trim leading spaces
    while (*s == ' ' || *s == '\t') memmove(s, s+1, strlen(s));
    // trim trailing spaces/newline
    size_t n = strlen(s);
    while (n && (s[n-1] == ' ' || s[n-1] == '\t' || s[n-1] == '\r' || s[n-1] == '\n')) { s[--n] = '\0'; }
    if (n >= 2 && s[0] == '"' && s[n-1] == '"') {
        // remove quotes
        memmove(s, s+1, n-2);
        s[n-2] = '\0';
    }
}

static int read_yaml_title(const char *path, char *out, size_t outsz) {
    FILE *fp = fopen(path, "rb");
    if (!fp) return -1;
    char line[1024];
    if (!fgets(line, sizeof(line), fp)) { fclose(fp); return -1; }
    if (strncmp(line, "---", 3) != 0) { fclose(fp); return 1; }
    while (fgets(line, sizeof(line), fp)) {
        if (strncmp(line, "---", 3) == 0) break;
        // find title:
        const char *p = line;
        while (*p == ' ' || *p == '\t') p++;
        if (strncmp(p, "title:", 6) == 0) {
            p += 6;
            while (*p == ' ' || *p == '\t') p++;
            char buf[1024];
            snprintf(buf, sizeof(buf), "%s", p);
            yaml_unquote_trim(buf);
            snprintf(out, outsz, "%s", buf);
            fclose(fp);
            return 0;
        }
    }
    fclose(fp);
    return 1; // no title in YAML
}

static void derive_title_from_filename(const char *base, char *out, size_t outsz) {
    // base like ID--slug__tags.ext or ID--slug.ext
    const char *sep = strstr(base, "--");
    if (!sep) { out[0] = '\0'; return; }
    const char *after = sep + 2;
    const char *tagsep = strstr(after, "__");
    const char *dot = strrchr(after, '.');
    const char *end = after + strlen(after);
    if (tagsep && (!dot || tagsep < dot)) end = tagsep; else if (dot) end = dot;
    size_t len = (size_t)(end - after);
    if (len >= outsz) len = outsz - 1;
    size_t j = 0;
    for (size_t i = 0; i < len && j + 1 < outsz; i++) {
        char c = after[i];
        out[j++] = (c == '-') ? ' ' : c;
    }
    out[j] = '\0';
}

static int write_note_header(FILE *fp, const char *id, const char *title, const char *tags_csv) {
    char created[64];
    time_t t = time(NULL);
    struct tm tm; localtime_r(&t, &tm);
    strftime(created, sizeof(created), "%Y-%m-%d %H:%M", &tm);
    if (fprintf(fp, "---\n") < 0) return -1;
    if (fm_include_id && id && *id) {
        if (fprintf(fp, "id: %s\n", id) < 0) return -1;
    }
    if (fm_include_title && title && *title) {
        char q[1024]; yaml_quote(title, q, sizeof(q));
        if (fprintf(fp, "title: %s\n", q) < 0) return -1;
    }
    if (fm_include_tags && tags_csv && *tags_csv) {
        // Build YAML list from CSV tags
        char buf[1024]; snprintf(buf, sizeof(buf), "%s", tags_csv);
        char *save = NULL; char *tok = strtok_r(buf, ",", &save);
        if (fprintf(fp, "tags: [") < 0) return -1;
        int first = 1;
        while (tok) {
            while (*tok==' '||*tok=='\t') tok++;
            char q[256]; yaml_quote(tok, q, sizeof(q));
            if (!first) { if (fprintf(fp, ", ") < 0) return -1; }
            if (fprintf(fp, "%s", q) < 0) return -1;
            first = 0;
            tok = strtok_r(NULL, ",", &save);
        }
        if (fprintf(fp, "]\n") < 0) return -1;
    }
    if (fm_include_created) {
        if (fprintf(fp, "created: %s\n", created) < 0) return -1;
    }
    // extra default props
    for (int i = 0; default_props[i][0]; i++) {
        char q[512]; yaml_quote(default_props[i][1], q, sizeof(q));
        if (fprintf(fp, "%s: %s\n", default_props[i][0], q) < 0) return -1;
    }
    if (fprintf(fp, "---\n\n") < 0) return -1;
    return 0;
}

static void get_notes_dir(char *out, size_t outsz, const char *override) {
    char base[PATH_MAX];
    const char *env = getenv("NOTES_DIR");
    const char *use = override && *override ? override : (env && *env ? env : notes_dir);
    expand_tilde(use, base, sizeof(base));
    snprintf(out, outsz, "%s", base);
}

static int find_note_by_id(const char *dir, const char *id, char *out, size_t outsz) {
    // scan directory and find file starting with id + "--"
    char pattern[64]; snprintf(pattern, sizeof(pattern), "%s--", id);
    DIR *dp = opendir(dir);
    if (!dp) return -1;
    struct dirent *de;
    int found = -1;
    while ((de = readdir(dp))) {
        if (de->d_name[0] == '.') continue;
        if (strncmp(de->d_name, pattern, strlen(pattern)) == 0) {
            join_path(dir, de->d_name, out, outsz);
            found = 0; break;
        }
    }
    closedir(dp);
    return found;
}

// forward decls for interactive tag selection used by new
static int choose_tags_with_fzf(const char *dir, char out[][256], int maxn);
static int split_csv_to_tags(const char *csv, char out[][256], int maxn);
static void join_tags_csv(char arr[][256], int n, char *out, size_t outsz);
static int prompt_line(const char *prompt, char *out, size_t outsz);

static void apply_prompt_defaults(const char *const *defs, int *ptitle, int *ptags) {
    for (int i = 0; defs && defs[i]; i++) {
        if (!strcmp(defs[i], "title")) *ptitle = 1;
        else if (!strcmp(defs[i], "tags")) *ptags = 1;
    }
}

static int cmd_new(int argc, char **argv) {
    const char *dir_override = NULL;
    int no_header = 0;
    int no_edit = 0;
    const char *title = NULL;
    int prompt_title = 0;
    const char *tags_csv_arg = NULL;
    int prompt_tags = 0;

    // start with defaults (both title and tags by default)
    apply_prompt_defaults(default_new_prompts, &prompt_title, &prompt_tags);

    int i = 0;
    if (i < argc && argv[i][0] != '-') { title = argv[i++]; prompt_title = 0; }
    for (; i < argc; i++) {
        if (!strcmp(argv[i], "-t") && i + 1 < argc) { tags_csv_arg = argv[++i]; }
        else if (!strcmp(argv[i], "--tags")) {
            if (i + 1 < argc && argv[i+1][0] != '-') tags_csv_arg = argv[++i];
            else prompt_tags = 1;
        }
        else if (!strcmp(argv[i], "--title")) {
            if (i + 1 < argc && argv[i+1][0] != '-') title = argv[++i];
            else prompt_title = 1;
        }
        else if (!strcmp(argv[i], "-d") && i + 1 < argc) { dir_override = argv[++i]; }
        else if (!strcmp(argv[i], "--no-header")) { no_header = 1; }
        else if (!strcmp(argv[i], "--no-edit") || !strcmp(argv[i], "-n")) { no_edit = 1; }
        else { /* ignore unknown minimalistically */ }
    }

    char dir[PATH_MAX]; get_notes_dir(dir, sizeof(dir), dir_override);
    if (ensure_dir(dir) != 0) die("mkdir notes dir");

    // Prompt for title if needed
    char title_buf[512];
    if (!title || prompt_title) {
        if (prompt_line("Title: ", title_buf, sizeof(title_buf)) != 0) return 1;
        if (title_buf[0]) title = title_buf; else title = "note";
    }

    // Choose tags if requested or not provided
    char chosen[64][256]; int nchosen = 0;
    if (tags_csv_arg && *tags_csv_arg) {
        nchosen = split_csv_to_tags(tags_csv_arg, chosen, 64);
    } else if (prompt_tags) {
        nchosen = choose_tags_with_fzf(dir, chosen, 64);
        if (nchosen < 0) {
            char csv[1024] = {0};
            if (prompt_line("Tags CSV (optional): ", csv, sizeof(csv)) != 0) return 1;
            if (csv[0]) nchosen = split_csv_to_tags(csv, chosen, 64);
            else nchosen = 0; // explicit none
        }
    }

    // Build filename parts
    char id[32]; make_id(id, sizeof(id));
    char slug[256]; sanitize_slug(title, slug, sizeof(slug));
    if (!slug[0]) snprintf(slug, sizeof(slug), "note");

    char tag_underscore[1024] = {0};
    if (nchosen > 0) join_tags_underscore(chosen, nchosen, tag_underscore, sizeof(tag_underscore));

    char name[PATH_MAX];
    if (tag_underscore[0]) snprintf(name, sizeof(name), "%s--%s__%s.%s", id, slug, tag_underscore, ext);
    else snprintf(name, sizeof(name), "%s--%s.%s", id, slug, ext);

    char path[PATH_MAX]; join_path(dir, name, path, sizeof(path));

    FILE *fp = fopen(path, "wx");
    if (!fp) die("create note");
    if (!no_header && write_header) {
        char tags_csv_hdr[1024] = {0};
        if (nchosen > 0) join_tags_csv(chosen, nchosen, tags_csv_hdr, sizeof(tags_csv_hdr));
        if (write_note_header(fp, id, title, tags_csv_hdr[0]?tags_csv_hdr:NULL) != 0) { fclose(fp); die("write header"); }
    }
    // If stdin is not a TTY, append its content as the body
    if (!isatty(STDIN_FILENO)) {
        char buf[4096]; size_t r;
        while ((r = fread(buf, 1, sizeof(buf), stdin)) > 0) {
            if (fwrite(buf, 1, r, fp) != r) { fclose(fp); die("write body"); }
        }
    }
    fclose(fp);

    int rc = 0;
    if (!no_edit) {
        const char *ed = get_editor();
        char cmd[PATH_MAX + 128];
        snprintf(cmd, sizeof(cmd), "%s '%s'", ed, path);
        rc = spawn_shell(cmd);
        if (rc != 0) fprintf(stderr, "editor exited with %d\n", rc);
    }
    printf("%s\n", path);
    return 0;
}

static int has_ext(const char *name) {
    const char *dot = strrchr(name, '.');
    if (!dot) return 0;
    return strcmp(dot + 1, ext) == 0;
}

static int cmd_list(int argc, char **argv) {
    const char *tag = NULL;
    for (int i = 0; i < argc; i++) {
        if (!strcmp(argv[i], "-t") && i + 1 < argc) { tag = argv[++i]; }
    }
    char dir[PATH_MAX]; get_notes_dir(dir, sizeof(dir), NULL);
    DIR *dp = opendir(dir);
    if (!dp) die("open notes dir");
    struct dirent *de;
    while ((de = readdir(dp))) {
        if (de->d_name[0] == '.') continue;
        if (!has_ext(de->d_name)) continue;
        if (tag && !strstr(de->d_name, tag)) continue; // simple filter
        printf("%s\n", de->d_name);
    }
    closedir(dp);
    return 0;
}

static int cmd_open(int argc, char **argv) {
    if (argc < 1) { usage(); return 1; }
    char dir[PATH_MAX]; get_notes_dir(dir, sizeof(dir), NULL);
    char path[PATH_MAX]; path[0] = '\0';
    if (!strcmp(argv[0], "--pick")) {
        int has_fzf = 0; detect_tool("fzf", &has_fzf);
        if (!has_fzf) {
            fprintf(stderr, "fzf not found. Install fzf or specify an ID.\n");
            return 1;
        }
        char cwd[PATH_MAX];
        if (!getcwd(cwd, sizeof(cwd))) die("getcwd");
        if (chdir(dir) != 0) die("chdir notes dir");
        FILE *fp = popen("sh -c \"ls -1 | FZF_DEFAULT_OPTS= fzf --header 'Select a note (ENTER to open, ESC to cancel)' --prompt 'Notes> ' --preview ''\"", "r");
        if (!fp) { chdir(cwd); die("popen fzf"); }
        char sel[PATH_MAX];
        if (!fgets(sel, sizeof(sel), fp)) { pclose(fp); chdir(cwd); return 1; }
        pclose(fp);
        if (chdir(cwd) != 0) die("chdir back");
        size_t l = strlen(sel); if (l && sel[l-1]=='\n') sel[l-1]='\0';
        join_path(dir, sel, path, sizeof(path));
    } else {
        char cand[PATH_MAX];
        expand_tilde(argv[0], cand, sizeof(cand));
        if (access(cand, F_OK) == 0) {
            snprintf(path, sizeof(path), "%s", cand);
        } else {
            const char *id = argv[0];
            if (find_note_by_id(dir, id, path, sizeof(path)) != 0) {
                fprintf(stderr, "note not found: %s\n", id);
                return 1;
            }
        }
    }
    const char *ed = get_editor();
    char cmd[PATH_MAX + 128];
    snprintf(cmd, sizeof(cmd), "%s '%s'", ed, path);
    int rc = spawn_shell(cmd);
    if (rc != 0) fprintf(stderr, "editor exited with %d\n", rc);
    return rc;
}

static int cmd_grep(int argc, char **argv) {
    if (argc < 1) { usage(); return 1; }
    const char *pattern = argv[0];
    char dir[PATH_MAX]; get_notes_dir(dir, sizeof(dir), NULL);
    char cwd[PATH_MAX]; if (!getcwd(cwd, sizeof(cwd))) die("getcwd");
    if (chdir(dir) != 0) die("chdir notes");
    char extra[4096] = {0};
    int dashdash = -1;
    for (int i = 1; i < argc; i++) if (!strcmp(argv[i], "--")) { dashdash = i; break; }
    if (dashdash >= 0 && dashdash + 1 < argc) {
        size_t pos = 0;
        for (int i = dashdash + 1; i < argc; i++) {
            size_t left = sizeof(extra) - pos;
            int n = snprintf(extra + pos, left, "%s%s", (pos?" ":""), argv[i]);
            if (n < 0 || (size_t)n >= left) break; pos += (size_t)n;
        }
    }
    char cmd[8192];
    snprintf(cmd, sizeof(cmd), search_cmd_fmt, extra, pattern);
    int rc = spawn_shell(cmd);
    if (chdir(cwd) != 0) die("chdir back");
    return rc;
}

static int cmd_backlinks(int argc, char **argv) {
    if (argc < 1) { usage(); return 1; }
    char dir[PATH_MAX]; get_notes_dir(dir, sizeof(dir), NULL);
    const char *id = NULL; char idbuf[64];
    char pathcand[PATH_MAX]; expand_tilde(argv[0], pathcand, sizeof(pathcand));
    if (access(pathcand, F_OK) == 0) {
        const char *base = strrchr(pathcand, '/'); base = base ? base + 1 : pathcand;
        const char *sep = strstr(base, "--"); if (!sep) { fprintf(stderr, "cannot derive id from filename\n"); return 1; }
        snprintf(idbuf, sizeof(idbuf), "%.*s", (int)(sep - base), base);
        id = idbuf;
    } else {
        id = argv[0];
    }
    char target[PATH_MAX] = {0};
    (void)find_note_by_id(dir, id, target, sizeof(target)); // ok if not found

    char cwd[PATH_MAX]; if (!getcwd(cwd, sizeof(cwd))) die("getcwd");
    if (chdir(dir) != 0) die("chdir notes");
    char cmd[8192];
    snprintf(cmd, sizeof(cmd), backlinks_cmd_fmt, "", id);
    FILE *fp = popen(cmd, "r");
    if (!fp) die("popen backlinks");
    char line[8192];
    while (fgets(line, sizeof(line), fp)) {
        // format: file:line:match  (rg/grep similar)
        if (target[0]) {
            // filter out own file lines
            // target is absolute, but cmd runs in notes dir so output is relative filenames
            // Convert target to basename for comparison
            const char *base = strrchr(target, '/'); base = base ? base + 1 : target;
            size_t blen = strlen(base);
            if (strncmp(line, base, blen) == 0 && line[blen] == ':') continue;
        }
        fputs(line, stdout);
    }
    pclose(fp);
    if (chdir(cwd) != 0) die("chdir back");
    return 0;
}

static int cmd_title(int argc, char **argv) {
    if (argc < 1) { usage(); return 1; }
    char dir[PATH_MAX]; get_notes_dir(dir, sizeof(dir), NULL);
    char path[PATH_MAX];
    char cand[PATH_MAX]; expand_tilde(argv[0], cand, sizeof(cand));
    if (access(cand, F_OK) == 0) {
        snprintf(path, sizeof(path), "%s", cand);
    } else {
        if (find_note_by_id(dir, argv[0], path, sizeof(path)) != 0) {
            fprintf(stderr, "note not found: %s\n", argv[0]);
            return 1;
        }
    }
    char title[1024] = {0};
    int r = read_yaml_title(path, title, sizeof(title));
    if (r == 0 && title[0]) {
        printf("%s\n", title);
        return 0;
    }
    const char *base = strrchr(path, '/'); base = base ? base + 1 : path;
    derive_title_from_filename(base, title, sizeof(title));
    if (title[0]) { printf("%s\n", title); return 0; }
    return 1;
}

static int set_property_in_file(const char *path, const char *key, const char *value) {
    // Read whole file
    FILE *fp = fopen(path, "rb");
    if (!fp) return -1;
    struct stat st; if (stat(path, &st) != 0) { fclose(fp); return -1; }
    size_t sz = (size_t)st.st_size;
    char *buf = malloc(sz + 1);
    if (!buf) { fclose(fp); return -1; }
    size_t n = fread(buf, 1, sz, fp);
    fclose(fp);
    buf[n] = '\0';

    size_t fm_end = 0;
    if (n >= 4 && buf[0]=='-' && buf[1]=='-' && buf[2]=='-' && (buf[3]=='\n' || buf[3]=='\r')) {
        // find closing '---' at line start
        size_t i = 4;
        // skip possible CRLF variations by normalizing search to line starts
        while (i + 3 <= n) {
            if (buf[i] == '\n') { i++; continue; }
            if (buf[i] == '-' && i + 3 <= n && buf[i+1]=='-' && buf[i+2]=='-' && (i+3==n || buf[i+3]=='\n' || buf[i+3]=='\r')) {
                fm_end = (buf[i+3]=='\r' && i+4<=n && buf[i+4]=='\n') ? i+4 : (i+3<=n? i+3: i+3);
                break;
            }
            // advance to next newline or end
            while (i < n && buf[i] != '\n') i++;
            if (i < n) i++;
        }
        // if fm_end remains 0, treat as no front matter
    }

    // Build new content in memory
    FILE *tmp = tmpfile();
    if (!tmp) { free(buf); return -1; }

    if (fm_end == 0) {
        // no front matter: create one
        fprintf(tmp, "---\n");
        char qv[1024]; yaml_quote(value, qv, sizeof(qv));
        fprintf(tmp, "%s: %s\n", key, qv);
        fprintf(tmp, "---\n");
        // write original content
        fwrite(buf, 1, n, tmp);
    } else {
        // write initial '---\n'
        // find first newline after opening delimiter to know where content starts
        size_t line1_end = 0;
        for (size_t i = 0; i < n; i++) { if (buf[i] == '\n') { line1_end = i + 1; break; } }
        fwrite(buf, 1, line1_end, tmp);
        // copy existing FM lines, replacing or appending the key
        int replaced = 0;
        size_t i = line1_end;
        while (i < fm_end) {
            size_t line_start = i;
            while (i < fm_end && buf[i] != '\n') i++;
            size_t line_len = (i < fm_end ? i - line_start : fm_end - line_start);
            // compare prefix match: key:
            if (line_len >= strlen(key) + 1 && strncmp(buf + line_start, key, strlen(key)) == 0 && buf[line_start + strlen(key)] == ':') {
                char qv[1024]; yaml_quote(value, qv, sizeof(qv));
                fprintf(tmp, "%s: %s\n", key, qv);
                replaced = 1;
            } else {
                fwrite(buf + line_start, 1, line_len, tmp);
                fputc('\n', tmp);
            }
            if (i < fm_end && buf[i] == '\n') i++;
        }
        if (!replaced) {
            char qv[1024]; yaml_quote(value, qv, sizeof(qv));
            fprintf(tmp, "%s: %s\n", key, qv);
        }
        // write closing delimiter and the rest of the file
        fwrite(buf + fm_end, 1, n - fm_end, tmp);
    }

    // write tmp back to file
    fflush(tmp);
    rewind(tmp);
    fp = fopen(path, "wb");
    if (!fp) { fclose(tmp); free(buf); return -1; }
    char chunk[4096]; size_t r;
    while ((r = fread(chunk, 1, sizeof(chunk), tmp)) > 0) {
        if (fwrite(chunk, 1, r, fp) != r) { fclose(fp); fclose(tmp); free(buf); return -1; }
    }
    fclose(fp);
    fclose(tmp);
    free(buf);
    return 0;
}

static int cmd_prop(int argc, char **argv) {
    if (argc < 3) { usage(); return 1; }
    const char *id = argv[0];
    const char *key = argv[1];
    const char *value = argv[2];
    char dir[PATH_MAX]; get_notes_dir(dir, sizeof(dir), NULL);
    char path[PATH_MAX];
    char cand[PATH_MAX]; expand_tilde(id, cand, sizeof(cand));
    if (access(cand, F_OK) == 0) snprintf(path, sizeof(path), "%s", cand);
    else if (find_note_by_id(dir, id, path, sizeof(path)) != 0) { fprintf(stderr, "note not found: %s\n", id); return 1; }
    if (set_property_in_file(path, key, value) != 0) {
        fprintf(stderr, "failed to set property\n");
        return 1;
    }
    printf("%s\n", path);
    return 0;
}

// --- Tag management ---
static int split_csv_to_tags(const char *csv, char out[][256], int maxn) {
    int nout = 0;
    if (!csv || !*csv) return 0;
    char buf[1024]; snprintf(buf, sizeof(buf), "%s", csv);
    char *save = NULL; char *tok = strtok_r(buf, ",", &save);
    while (tok && nout < maxn) {
        while (*tok==' '||*tok=='\t') tok++;
        char tmp[256]; sanitize_tag(tok, tmp, sizeof(tmp));
        if (tmp[0]) { snprintf(out[nout++], 256, "%s", tmp); }
        tok = strtok_r(NULL, ",", &save);
    }
    return nout;
}

static int collect_all_tags(const char *dir, char out[][256], int maxn) {
    int nout = 0;
    DIR *dp = opendir(dir); if (!dp) return 0;
    struct dirent *de;
    while ((de = readdir(dp))) {
        if (de->d_name[0]=='.') continue;
        if (!has_ext(de->d_name)) continue;
        const char *core = de->d_name;
        const char *p = strstr(core, "__");
        if (!p) continue;
        const char *dot = strrchr(core, '.'); if (!dot) continue;
        char tagsbuf[1024]; snprintf(tagsbuf, sizeof(tagsbuf), "%.*s", (int)(dot - (p+2)), p+2);
        char tagsarr[64][256]; int nt = split_underscore_tags(tagsbuf, tagsarr, 64);
        for (int i = 0; i < nt; i++) {
            if (!tag_contains(out, nout, tagsarr[i]) && nout < maxn) {
                snprintf(out[nout++], 256, "%s", tagsarr[i]);
            }
        }
    }
    closedir(dp);
    return nout;
}

static int prompt_line(const char *prompt, char *out, size_t outsz) {
    fputs(prompt, stdout); fflush(stdout);
    FILE *in = fopen("/dev/tty", "r");
    if (!in) in = stdin;
    int ret = (fgets(out, outsz, in) != NULL) ? 0 : -1;
    if (in != stdin) fclose(in);
    if (ret != 0) return -1;
    size_t l = strlen(out); if (l && out[l-1]=='\n') out[l-1]='\0';
    return 0;
}

static int choose_tags_with_fzf(const char *dir, char out[][256], int maxn) {
    int has_fzf = 0; detect_tool("fzf", &has_fzf);
    if (!has_fzf) return -1;
    // Collect tag universe
    char all[256][256]; int nall = collect_all_tags(dir, all, 256);
    // Write to temp file
    char tmpl[] = "/tmp/sn_tags_XXXXXX";
    int fd = mkstemp(tmpl);
    if (fd < 0) return -1;
    FILE *tf = fdopen(fd, "w"); if (!tf) { close(fd); unlink(tmpl); return -1; }
    for (int i = 0; i < nall; i++) fprintf(tf, "%s\n", all[i]);
    fclose(tf);

    // Use --print-query so user can type new tags (CSV) while also selecting existing
    char cmd[PATH_MAX + 512];
    snprintf(cmd, sizeof(cmd),
             "sh -c \"FZF_DEFAULT_OPTS= fzf -m --print-query --header 'Type CSV for new tags; TAB to mark; ENTER to accept; ESC for none' --prompt 'Tags> ' --preview '' < %s\"",
             tmpl);
    FILE *fp = popen(cmd, "r");
    if (!fp) { unlink(tmpl); return -1; }

    int nsel = 0; char line[512];
    // First line is the query string
    char query[512] = {0};
    if (!fgets(query, sizeof(query), fp)) {
        pclose(fp); unlink(tmpl); return -1; // cancelled
    }
    size_t ql = strlen(query); if (ql && query[ql-1]=='\n') query[ql-1]='\0';

    // Following lines are the selected items
    while (nsel < maxn && fgets(line, sizeof(line), fp)) {
        size_t l = strlen(line); if (l && line[l-1]=='\n') line[l-1]='\0';
        if (line[0]) {
            // dedupe against already added
            if (!tag_contains(out, nsel, line)) snprintf(out[nsel++], 256, "%s", line);
        }
    }
    pclose(fp);
    unlink(tmpl);

    // Merge new tags from query CSV
    if (query[0]) {
        char fromq[64][256]; int nq = split_csv_to_tags(query, fromq, 64);
        for (int i = 0; i < nq && nsel < maxn; i++) {
            if (!tag_contains(out, nsel, fromq[i])) snprintf(out[nsel++], 256, "%s", fromq[i]);
        }
    }
    return nsel; // can be 0 when user typed nothing and selected nothing
}

static int cmd_mv(int argc, char **argv) {
    if (argc < 1) { usage(); return 1; }
    const char *id = argv[0];
    int do_title = 0, do_tags = 0;
    int any_flag = 0;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--title")) do_title = 1;
        else if (!strcmp(argv[i], "--tags")) do_tags = 1;
        else continue;
        any_flag = 1;
    }
    if (!any_flag) {
        // apply default mv prompts (both by default)
        for (int i = 0; default_mv_prompts[i]; i++) {
            if (!strcmp(default_mv_prompts[i], "title")) do_title = 1;
            else if (!strcmp(default_mv_prompts[i], "tags")) do_tags = 1;
        }
    }

    char dir[PATH_MAX]; get_notes_dir(dir, sizeof(dir), NULL);
    char path[PATH_MAX];
    char cand2[PATH_MAX]; expand_tilde(id, cand2, sizeof(cand2));
    if (access(cand2, F_OK) == 0) snprintf(path, sizeof(path), "%s", cand2);
    else if (find_note_by_id(dir, id, path, sizeof(path)) != 0) { fprintf(stderr, "note not found: %s\n", id); return 1; }

    // Parse current filename parts
    const char *base = strrchr(path, '/'); base = base ? base + 1 : path;
    const char *dot = strrchr(base, '.'); if (!dot) { fprintf(stderr, "invalid filename\n"); return 1; }
    size_t corelen = (size_t)(dot - base);
    char core[PATH_MAX]; snprintf(core, sizeof(core), "%.*s", (int)corelen, base);
    size_t idlen = strlen(id);
    if (corelen < idlen + 2 || strncmp(core, id, idlen) != 0 || core[idlen] != '-' || core[idlen+1] != '-') {
        fprintf(stderr, "unexpected filename format\n");
        return 1;
    }
    const char *after = core + idlen + 2;
    const char *sep = strstr(after, "__");
    char slug[256];
    char existing_tags_str[512] = {0};
    if (sep) {
        snprintf(slug, sizeof(slug), "%.*s", (int)(sep - after), after);
        snprintf(existing_tags_str, sizeof(existing_tags_str), "%s", sep + 2);
    } else {
        snprintf(slug, sizeof(slug), "%s", after);
    }

    char new_title[512] = {0};
    char new_slug[256]; snprintf(new_slug, sizeof(new_slug), "%s", slug);
    if (do_title) {
        // derive a human-ish title from slug
        char cur_title[512]; size_t p = 0;
        for (size_t i = 0; slug[i] && p + 2 < sizeof(cur_title); i++) {
            cur_title[p++] = (slug[i] == '-') ? ' ' : slug[i];
        }
        cur_title[p] = '\0';
        printf("Current title: %s\n", cur_title[0]?cur_title:"(none)");
        if (prompt_line("New title (blank to keep): ", new_title, sizeof(new_title)) != 0) return 1;
        if (new_title[0]) sanitize_slug(new_title, new_slug, sizeof(new_slug));
    }

    char cur_tags[64][256]; int ncur = split_underscore_tags(existing_tags_str, cur_tags, 64);
    char chosen[64][256]; int nchosen = 0;
    if (do_tags) {
        // Try fzf multi-select, fallback to CSV prompt
        nchosen = choose_tags_with_fzf(dir, chosen, 64);
        if (nchosen < 0) {
            printf("Current tags: %s\n", existing_tags_str[0]?existing_tags_str:"(none)");
            char csv[1024] = {0};
            if (prompt_line("New tags CSV (blank to keep): ", csv, sizeof(csv)) != 0) return 1;
            if (csv[0]) nchosen = split_csv_to_tags(csv, chosen, 64);
            else {
                // keep current
                for (int i = 0; i < ncur; i++) snprintf(chosen[i], 256, "%s", cur_tags[i]);
                nchosen = ncur;
            }
        }
    } else {
        for (int i = 0; i < ncur; i++) snprintf(chosen[i], 256, "%s", cur_tags[i]);
        nchosen = ncur;
    }

    // Build new filename
    char tagpart[1024] = {0};
    if (nchosen > 0) join_tags_underscore(chosen, nchosen, tagpart, sizeof(tagpart));
    char newname[PATH_MAX];
    if (nchosen > 0)
        snprintf(newname, sizeof(newname), "%s--%s__%s.%s", id, new_slug, tagpart, ext);
    else
        snprintf(newname, sizeof(newname), "%s--%s.%s", id, new_slug, ext);

    // If nothing changed, exit
    char oldname[PATH_MAX]; snprintf(oldname, sizeof(oldname), "%s", base);
    if (strcmp(oldname, newname) == 0) { printf("%s\n", path); return 0; }

    char newpath[PATH_MAX]; join_path(dir, newname, newpath, sizeof(newpath));
    if (rename(path, newpath) != 0) { perror("rename"); return 1; }

    // Update YAML front matter fields
    if (do_title && new_title[0]) {
        set_property_in_file(newpath, "title", new_title);
    }
    if (do_tags) {
        update_yaml_tags_in_file(newpath, chosen, nchosen);
    }
    printf("%s\n", newpath);
    return 0;
}

static int cmd_pick(int argc, char **argv) {
    int want_path = 0;
    for (int i = 0; i < argc; i++) if (!strcmp(argv[i], "--path")) want_path = 1;
    char dir[PATH_MAX]; get_notes_dir(dir, sizeof(dir), NULL);
    char cwd[PATH_MAX]; if (!getcwd(cwd, sizeof(cwd))) die("getcwd");
    if (chdir(dir) != 0) die("chdir notes dir");
    FILE *fp = popen("sh -c \"ls -1 | FZF_DEFAULT_OPTS= fzf --header 'Pick a note (ENTER to accept, ESC to cancel)' --prompt 'Pick> ' --preview ''\"", "r");
    if (!fp) { chdir(cwd); return 1; }
    char sel[PATH_MAX];
    if (!fgets(sel, sizeof(sel), fp)) { pclose(fp); chdir(cwd); return 1; }
    pclose(fp);
    if (chdir(cwd) != 0) die("chdir back");
    size_t l = strlen(sel); if (l && sel[l-1]=='\n') sel[l-1]='\0';
    if (want_path) {
        char full[PATH_MAX]; join_path(dir, sel, full, sizeof(full));
        printf("%s\n", full);
    } else {
        const char *sep = strstr(sel, "--"); if (!sep) { fprintf(stderr, "cannot derive id from selection\n"); return 1; }
        printf("%.*s\n", (int)(sep - sel), sel);
    }
    return 0;
}

static int cmd_link(int argc, char **argv) {
    int use_pick = 0, use_md = 0, want_path = 0;
    const char *custom_text = NULL;
    const char *arg = NULL;
    for (int i = 0; i < argc; i++) {
        if (!strcmp(argv[i], "--pick")) use_pick = 1;
        else if (!strcmp(argv[i], "--md")) use_md = 1;
        else if (!strcmp(argv[i], "--path")) want_path = 1;
        else if (!strcmp(argv[i], "--text") && i + 1 < argc) custom_text = argv[++i];
        else arg = argv[i];
    }

    char dir[PATH_MAX]; get_notes_dir(dir, sizeof(dir), NULL);
    char path[PATH_MAX] = {0};
    char id[64] = {0};

    if (use_pick) {
        char cwd[PATH_MAX]; if (!getcwd(cwd, sizeof(cwd))) die("getcwd");
        if (chdir(dir) != 0) die("chdir notes dir");
        FILE *fp = popen("sh -c \"ls -1 | FZF_DEFAULT_OPTS= fzf --header 'Pick a note (ENTER to accept, ESC to cancel)' --prompt 'Pick> ' --preview ''\"", "r");
        if (!fp) { chdir(cwd); return 1; }
        char sel[PATH_MAX];
        if (!fgets(sel, sizeof(sel), fp)) { pclose(fp); chdir(cwd); return 1; }
        pclose(fp);
        if (chdir(cwd) != 0) die("chdir back");
        size_t l = strlen(sel); if (l && sel[l-1]=='\n') sel[l-1]='\0';
        join_path(dir, sel, path, sizeof(path));
        const char *sep = strstr(sel, "--"); if (!sep) { fprintf(stderr, "cannot derive id from selection\n"); return 1; }
        snprintf(id, sizeof(id), "%.*s", (int)(sep - sel), sel);
    } else if (arg) {
        char cand[PATH_MAX]; expand_tilde(arg, cand, sizeof(cand));
        if (access(cand, F_OK) == 0) {
            snprintf(path, sizeof(path), "%s", cand);
            const char *base = strrchr(cand, '/'); base = base ? base + 1 : cand;
            const char *sep = strstr(base, "--"); if (!sep) { fprintf(stderr, "cannot derive id from filename\n"); return 1; }
            snprintf(id, sizeof(id), "%.*s", (int)(sep - base), base);
        } else {
            if (find_note_by_id(dir, arg, path, sizeof(path)) != 0) { fprintf(stderr, "note not found: %s\n", arg); return 1; }
            snprintf(id, sizeof(id), "%s", arg);
        }
    } else {
        fprintf(stderr, "link: provide --pick or an ID/path\n");
        return 1;
    }

    if (!use_md) {
        printf("[[%s]]\n", id);
        return 0;
    }

    char textbuf[1024] = {0};
    const char *text = custom_text;
    if (!text || !*text) {
        int r = read_yaml_title(path, textbuf, sizeof(textbuf));
        if (r != 0 || !textbuf[0]) {
            const char *base = strrchr(path, '/'); base = base ? base + 1 : path;
            derive_title_from_filename(base, textbuf, sizeof(textbuf));
            if (!textbuf[0]) snprintf(textbuf, sizeof(textbuf), "%s", id);
        }
        text = textbuf;
    }

    char target[PATH_MAX];
    if (want_path) snprintf(target, sizeof(target), "%s", path);
    else {
        const char *base = strrchr(path, '/'); base = base ? base + 1 : path;
        snprintf(target, sizeof(target), "%s", base);
    }
    printf("[%s](%s)\n", text, target);
    return 0;
}
static int cmd_pick(int argc, char **argv);

static int split_underscore_tags(const char *s, char out[][256], int maxn) {
    int nout = 0;
    if (!s || !*s) return 0;
    char buf[1024]; snprintf(buf, sizeof(buf), "%s", s);
    char *save = NULL; char *tok = strtok_r(buf, "_", &save);
    while (tok && nout < maxn) {
        if (*tok) { snprintf(out[nout++], 256, "%s", tok); }
        tok = strtok_r(NULL, "_", &save);
    }
    return nout;
}

static int tag_contains(char arr[][256], int n, const char *tag) {
    for (int i = 0; i < n; i++) if (strcmp(arr[i], tag) == 0) return 1;
    return 0;
}

static void join_tags_underscore(char arr[][256], int n, char *out, size_t outsz) {
    size_t pos = 0; out[0] = '\0';
    for (int i = 0; i < n; i++) {
        size_t left = outsz - pos;
        if (!left) break;
        int wrote = snprintf(out + pos, left, "%s%s", (i?"_":""), arr[i]);
        if (wrote < 0 || (size_t)wrote >= left) { out[outsz-1]='\0'; break; }
        pos += (size_t)wrote;
    }
}

static void join_tags_csv(char arr[][256], int n, char *out, size_t outsz) {
    size_t pos = 0; out[0] = '\0';
    for (int i = 0; i < n; i++) {
        size_t left = outsz - pos;
        if (!left) break;
        int wrote = snprintf(out + pos, left, "%s%s", (i?", ":""), arr[i]);
        if (wrote < 0 || (size_t)wrote >= left) { out[outsz-1]='\0'; break; }
        pos += (size_t)wrote;
    }
}

static int update_yaml_tags_in_file(const char *path, char tags[][256], int n) {
    // Read file
    FILE *fp = fopen(path, "rb");
    if (!fp) return -1;
    struct stat st; if (stat(path, &st) != 0) { fclose(fp); return -1; }
    size_t sz = (size_t)st.st_size;
    char *buf = malloc(sz + 1);
    if (!buf) { fclose(fp); return -1; }
    size_t r = fread(buf, 1, sz, fp); fclose(fp); buf[r] = '\0';

    size_t fm_end = 0;
    if (r >= 4 && buf[0]=='-' && buf[1]=='-' && buf[2]=='-' && (buf[3]=='\n' || buf[3]=='\r')) {
        size_t i = 4;
        while (i + 3 <= r) {
            if (buf[i] == '\n') { i++; continue; }
            if (buf[i] == '-' && i + 3 <= r && buf[i+1]=='-' && buf[i+2]=='-' && (i+3==r || buf[i+3]=='\n' || buf[i+3]=='\r')) {
                fm_end = (buf[i+3]=='\r' && i+4<=r && buf[i+4]=='\n') ? i+4 : (i+3<=r? i+3: i+3);
                break;
            }
            while (i < r && buf[i] != '\n') i++;
            if (i < r) i++;
        }
    }

    FILE *tmp = tmpfile(); if (!tmp) { free(buf); return -1; }
    if (fm_end == 0) {
        // create new front matter with tags only; keep original content
        fprintf(tmp, "---\n");
        fprintf(tmp, "tags: [");
        for (int i = 0; i < n; i++) {
            char q[512]; yaml_quote(tags[i], q, sizeof(q));
            if (i) fputs(", ", tmp);
            fputs(q, tmp);
        }
        fprintf(tmp, "]\n---\n");
        fwrite(buf, 1, r, tmp);
    } else {
        size_t line1_end = 0; for (size_t i = 0; i < r; i++) { if (buf[i]=='\n') { line1_end = i+1; break; } }
        fwrite(buf, 1, line1_end, tmp);
        // rewrite FM lines
        int replaced = 0; size_t i = line1_end;
        while (i < fm_end) {
            size_t ls = i; while (i < fm_end && buf[i] != '\n') i++; size_t ll = (i < fm_end? i-ls : fm_end-ls);
            if (ll >= 6 && strncmp(buf+ls, "tags:", 5)==0 && (buf[ls+5]==' '||buf[ls+5]=='\t')) {
                // replace
                fputs("tags: [", tmp);
                for (int k = 0; k < n; k++) {
                    char q[512]; yaml_quote(tags[k], q, sizeof(q));
                    if (k) fputs(", ", tmp);
                    fputs(q, tmp);
                }
                fputs("]\n", tmp);
                replaced = 1;
            } else {
                fwrite(buf + ls, 1, ll, tmp); fputc('\n', tmp);
            }
            if (i < fm_end && buf[i] == '\n') i++;
        }
        if (!replaced) {
            fputs("tags: [", tmp);
            for (int k = 0; k < n; k++) {
                char q[512]; yaml_quote(tags[k], q, sizeof(q));
                if (k) fputs(", ", tmp);
                fputs(q, tmp);
            }
            fputs("]\n", tmp);
        }
        fwrite(buf + fm_end, 1, r - fm_end, tmp);
    }

    fflush(tmp); rewind(tmp);
    fp = fopen(path, "wb"); if (!fp) { fclose(tmp); free(buf); return -1; }
    char chunk[4096]; size_t nread;
    while ((nread = fread(chunk, 1, sizeof(chunk), tmp)) > 0) {
        if (fwrite(chunk, 1, nread, fp) != nread) { fclose(fp); fclose(tmp); free(buf); return -1; }
    }
    fclose(fp); fclose(tmp); free(buf);
    return 0;
}

static int cmd_tag(int argc, char **argv) {
    if (argc < 3) { usage(); return 1; }
    const char *action = argv[0];
    const char *id_or_path = argv[1];
    const char *csv = argv[2];
    char dir[PATH_MAX]; get_notes_dir(dir, sizeof(dir), NULL);
    char path[PATH_MAX];
    char cand[PATH_MAX]; expand_tilde(id_or_path, cand, sizeof(cand));
    char idstr[64];
    if (access(cand, F_OK) == 0) {
        snprintf(path, sizeof(path), "%s", cand);
        const char *base = strrchr(path, '/'); base = base ? base + 1 : path;
        const char *sep = strstr(base, "--"); if (!sep) { fprintf(stderr, "cannot derive id from filename\n"); return 1; }
        snprintf(idstr, sizeof(idstr), "%.*s", (int)(sep - base), base);
    } else {
        if (find_note_by_id(dir, id_or_path, path, sizeof(path)) != 0) { fprintf(stderr, "note not found: %s\n", id_or_path); return 1; }
        snprintf(idstr, sizeof(idstr), "%s", id_or_path);
    }

    // Parse basename components
    const char *base = strrchr(path, '/'); base = base ? base + 1 : path;
    const char *dot = strrchr(base, '.'); if (!dot) { fprintf(stderr, "invalid filename\n"); return 1; }
    size_t corelen = (size_t)(dot - base);
    char core[PATH_MAX]; snprintf(core, sizeof(core), "%.*s", (int)corelen, base);
    size_t idlen = strlen(idstr);
    if (corelen < idlen + 2 || strncmp(core, idstr, idlen) != 0 || core[idlen] != '-' || core[idlen+1] != '-') {
        fprintf(stderr, "unexpected filename format\n");
        return 1;
    }
    const char *after = core + idlen + 2;
    const char *sep = strstr(after, "__");
    char slug[256];
    char existing_tags_str[512] = {0};
    if (sep) {
        snprintf(slug, sizeof(slug), "%.*s", (int)(sep - after), after);
        snprintf(existing_tags_str, sizeof(existing_tags_str), "%s", sep + 2);
    } else {
        snprintf(slug, sizeof(slug), "%s", after);
    }

    char cur[64][256]; int ncur = split_underscore_tags(existing_tags_str, cur, 64);
    char mods[64][256]; int nmods = split_csv_to_tags(csv, mods, 64);

    if (!strcmp(action, "add")) {
        for (int i = 0; i < nmods; i++) {
            if (!tag_contains(cur, ncur, mods[i]) && ncur < 64) {
                snprintf(cur[ncur++], 256, "%s", mods[i]);
            }
        }
    } else if (!strcmp(action, "rm")) {
        for (int i = 0; i < nmods; i++) {
            for (int j = 0; j < ncur; j++) {
                if (strcmp(cur[j], mods[i]) == 0) {
                    for (int k = j + 1; k < ncur; k++) snprintf(cur[k-1], 256, "%s", cur[k]);
                    ncur--; j--; break;
                }
            }
        }
    } else {
        fprintf(stderr, "unknown action: %s\n", action);
        return 1;
    }

    // Build new filename
    char tagpart[1024] = {0};
    if (ncur > 0) join_tags_underscore(cur, ncur, tagpart, sizeof(tagpart));
    char newname[PATH_MAX];
    if (ncur > 0)
        snprintf(newname, sizeof(newname), "%s--%s__%s.%s", idstr, slug, tagpart, ext);
    else
        snprintf(newname, sizeof(newname), "%s--%s.%s", idstr, slug, ext);

    char newpath[PATH_MAX];
    join_path(dir, newname, newpath, sizeof(newpath));
    if (rename(path, newpath) != 0) { perror("rename"); return 1; }

    // Update YAML front matter tags
    if (update_yaml_tags_in_file(newpath, cur, ncur) != 0) {
        fprintf(stderr, "failed to update YAML tags\n");
        return 1;
    }
    printf("%s\n", newpath);
    return 0;
}

int main(int argc, char **argv) {
    if (argc < 2) { usage(); return 1; }
    const char *cmd = argv[1];
    if (!strcmp(cmd, "new")) return cmd_new(argc - 2, argv + 2);
    if (!strcmp(cmd, "list")) return cmd_list(argc - 2, argv + 2);
    if (!strcmp(cmd, "open")) return cmd_open(argc - 2, argv + 2);
    if (!strcmp(cmd, "grep")) return cmd_grep(argc - 2, argv + 2);
    if (!strcmp(cmd, "backlinks")) return cmd_backlinks(argc - 2, argv + 2);
    if (!strcmp(cmd, "prop")) return cmd_prop(argc - 2, argv + 2);
    if (!strcmp(cmd, "tag")) return cmd_tag(argc - 2, argv + 2);
    if (!strcmp(cmd, "mv")) return cmd_mv(argc - 2, argv + 2);
    if (!strcmp(cmd, "pick")) return cmd_pick(argc - 2, argv + 2);
    if (!strcmp(cmd, "link")) return cmd_link(argc - 2, argv + 2);
    if (!strcmp(cmd, "title")) return cmd_title(argc - 2, argv + 2);
    usage();
    return 1;
}
