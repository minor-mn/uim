// The languages uim can highlight. The grammars are in third_party (see the
// Makefile), and the queries in src/queries.g.c (see tool/gen_queries.py).
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "highlight.h"
#include "util.h"

#define GRAMMAR(name) extern const TSLanguage *tree_sitter_##name(void)
#define QUERY(name) extern const char name##_highlights[]

GRAMMAR(bash);
GRAMMAR(c);
GRAMMAR(cpp);
GRAMMAR(crystal);
GRAMMAR(css);
GRAMMAR(dart);
GRAMMAR(dockerfile);
GRAMMAR(elixir);
GRAMMAR(erlang);
GRAMMAR(groovy);
GRAMMAR(hcl);
GRAMMAR(html);
GRAMMAR(ini);
GRAMMAR(java);
GRAMMAR(javascript);
GRAMMAR(json);
GRAMMAR(json5);
GRAMMAR(kotlin);
GRAMMAR(make);
GRAMMAR(nginx);
GRAMMAR(properties);
GRAMMAR(ruby);
GRAMMAR(ssh_config);
GRAMMAR(swift);
GRAMMAR(toml);
GRAMMAR(tsx);
GRAMMAR(typescript);
GRAMMAR(xml);
GRAMMAR(yaml);

QUERY(bash);
QUERY(c);
QUERY(cpp);
QUERY(crystal);
QUERY(css);
QUERY(dart);
QUERY(dockerfile);
QUERY(elixir);
QUERY(erlang);
QUERY(groovy);
QUERY(hcl);
QUERY(html);
QUERY(ini);
QUERY(java);
QUERY(javascript);
QUERY(json);
QUERY(json5);
QUERY(kotlin);
QUERY(make);
QUERY(nginx);
QUERY(properties);
QUERY(ruby);
QUERY(ssh_config);
QUERY(swift);
QUERY(terraform);
QUERY(toml);
QUERY(tsx);
QUERY(typescript);
QUERY(xml);
QUERY(yaml);

#define LIST(...) ((const char *const[]){__VA_ARGS__, NULL})
static const char *const none[] = {NULL};

// The first language that fits is used.
static const Language languages[] = {
    {tree_sitter_bash, bash_highlights, LIST("sh", "bash", "zsh"),
     LIST(".bashrc", ".bash_profile", ".zshrc", ".zprofile", ".env"),
     LIST(".env."), none},
    {tree_sitter_c, c_highlights, LIST("c", "h"), none, none, none},
    {tree_sitter_cpp, cpp_highlights,
     LIST("cc", "cpp", "cxx", "hh", "hpp", "hxx"), none, none, none},
    {tree_sitter_crystal, crystal_highlights, LIST("cr"), none, none, none},
    {tree_sitter_css, css_highlights, LIST("css"), none, none, none},
    {tree_sitter_dart, dart_highlights, LIST("dart"), none, none, none},
    {tree_sitter_dockerfile, dockerfile_highlights, none, LIST("Dockerfile"),
     LIST("Dockerfile."), none},
    {tree_sitter_elixir, elixir_highlights, LIST("ex", "exs"), none, none,
     none},
    {tree_sitter_erlang, erlang_highlights, LIST("erl", "hrl"), none, none,
     none},
    {tree_sitter_groovy, groovy_highlights, LIST("groovy", "gradle"),
     LIST("Jenkinsfile"), none, none},
    {tree_sitter_hcl, hcl_highlights, LIST("hcl"), none, none, none},
    {tree_sitter_html, html_highlights, LIST("html", "htm", "erb"), none, none,
     none},
    {tree_sitter_ini, ini_highlights, LIST("ini"),
     LIST(".editorconfig", ".gitconfig"), none, none},
    {tree_sitter_java, java_highlights, LIST("java"), none, none, none},
    {tree_sitter_javascript, javascript_highlights,
     LIST("js", "mjs", "cjs", "jsx"), none, none, none},
    {tree_sitter_json, json_highlights, LIST("json"), none, none, none},
    {tree_sitter_json5, json5_highlights, LIST("json5", "jsonc"), none, none,
     none},
    {tree_sitter_kotlin, kotlin_highlights, LIST("kt", "kts"), none, none,
     none},
    {tree_sitter_make, make_highlights, LIST("mk"),
     LIST("Makefile", "makefile", "GNUmakefile"), none, none},
    {tree_sitter_nginx, nginx_highlights, LIST("conf"), none, none, none},
    {tree_sitter_properties, properties_highlights, LIST("properties"), none,
     none, none},
    {tree_sitter_ruby, ruby_highlights, LIST("rb", "rake", "gemspec"),
     LIST("Gemfile", "Rakefile"), none, none},
    {tree_sitter_ssh_config, ssh_config_highlights, none, none, none,
     LIST("/.ssh/config")},
    {tree_sitter_swift, swift_highlights, LIST("swift"), none, none, none},
    {tree_sitter_hcl, terraform_highlights, LIST("tf"), none, none, none},
    {tree_sitter_toml, toml_highlights, LIST("toml"), none, none, none},
    {tree_sitter_tsx, tsx_highlights, LIST("tsx"), none, none, none},
    {tree_sitter_typescript, typescript_highlights, LIST("ts", "mts", "cts"),
     none, none, none},
    {tree_sitter_xml, xml_highlights, LIST("xml", "plist", "svg"), none, none,
     none},
    {tree_sitter_yaml, yaml_highlights, LIST("yaml", "yml"), none, none, none},
};

static bool contains(const char *const *list, const char *s) {
  for (; *list; list++) {
    if (strcmp(*list, s) == 0) return true;
  }
  return false;
}

static bool starts_with_any(const char *const *list, const char *s) {
  for (; *list; list++) {
    if (strncmp(s, *list, strlen(*list)) == 0) return true;
  }
  return false;
}

static bool ends_with_any(const char *const *list, const char *s) {
  size_t n = strlen(s);
  for (; *list; list++) {
    size_t m = strlen(*list);
    if (n >= m && strcmp(s + n - m, *list) == 0) return true;
  }
  return false;
}

const Language *language_for_path(const char *path) {
  char *absolute = NULL;
  if (path[0] == '/') {
    absolute = xstrdup(path);
  } else {
    char *cwd = getcwd(NULL, 0);
    absolute = xasprintf("%s/%s", cwd ? cwd : "", path);
    free(cwd);
  }
  const char *slash = strrchr(path, '/');
  const char *name = slash ? slash + 1 : path;
  const char *dot = strrchr(name, '.');
  const char *extension = dot && dot > name ? dot + 1 : NULL;
  const Language *found = NULL;
  for (size_t i = 0; i < sizeof languages / sizeof languages[0]; i++) {
    const Language *l = &languages[i];
    if (contains(l->file_names, name) ||
        starts_with_any(l->file_name_prefixes, name) ||
        ends_with_any(l->path_suffixes, absolute) ||
        (extension && contains(l->extensions, extension))) {
      found = l;
      break;
    }
  }
  free(absolute);
  return found;
}

/// Every language, for the check that their queries can be used.
const Language *language_at(size_t index) {
  return index < sizeof languages / sizeof languages[0] ? &languages[index]
                                                        : NULL;
}
