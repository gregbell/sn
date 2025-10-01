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
