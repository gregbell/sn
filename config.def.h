// Compile-time defaults (override by editing config.h)
static const char *notes_dir = "~/notes";     // default notes directory
static const char *default_editor = "vi";     // fallback editor if $EDITOR unset
static const int write_header = 1;             // write YAML front matter at top of new notes
static const char *date_fmt = "%Y%m%dT%H%M%S"; // ID format
static const char *ext = "md";                 // file extension for notes

// Control which fields are included in YAML front matter for new notes
static const int fm_include_id = 1;
static const int fm_include_title = 1;
static const int fm_include_tags = 1;
static const int fm_include_created = 1;

// Optional additional default properties in YAML front matter for new notes
// Terminate with {NULL, NULL}
static const char *default_props[][2] = {
    // {"type", "note"},
    {NULL, NULL}
};

// Default interactive prompts (order matters). Valid entries: "title", "tags".
static const char *default_new_prompts[] = { "title", "tags", NULL };
static const char *default_mv_prompts[]  = { "title", "tags", NULL };

// Search/backlink command templates (run from inside the notes dir)
// The format strings must contain two %s placeholders:
//   1) place for extra flags (can be empty string)
//   2) the literal search pattern
// Defaults use grep and are filtered to Markdown files only. To switch to ripgrep,
// uncomment the rg lines and comment the grep lines.
// Grep (default):
static const char *search_cmd_fmt    = "grep -RIn --include='*.md' %s -- '%s' .";
static const char *backlinks_cmd_fmt = "grep -RIn --include='*.md' %s -- '%s' .";
// Ripgrep (alternative):
// static const char *search_cmd_fmt    = "rg --with-filename --line-number -g '*.md' %s -- '%s'";
// static const char *backlinks_cmd_fmt = "rg --with-filename --line-number -g '*.md' %s -- '%s'";
