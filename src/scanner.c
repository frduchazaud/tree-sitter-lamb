/*
 * External scanner for Lamb. See grammar.js for how its tokens are used.
 *
 * All tokens but the parts of comments, string contents, the dots of qualified names and of
 * numbers, the positions of tuples, the `$` before a string, the `{` of a code point, the
 * `\` of `\cases` and a `,` that opens a line are empty: the scanner reads ahead to the end of the line, then marks
 * a position.
 *
 * Editors run it as WebAssembly, where few functions of the C library exist: keep
 * to `strlen`, `memcpy` and `memset`.
 */

#include "tree_sitter/alloc.h"
#include "tree_sitter/parser.h"

#include <stddef.h>
#include <string.h>

enum TokenType {
  COMMENT_START,
  DOC_COMMENT_START,
  BLOCK_COMMENT_START,
  BLOCK_DOC_COMMENT_START,
  COMMENT_TEXT,
  CODE_SPAN,
  DIRECTIVE,
  LINE_COMMENT_END,
  BLOCK_COMMENT_END,
  /* The next eight are in the order of `DocMark`. */
  DOC_TEXT,
  DOC_EMPHASIS,
  DOC_STRONG,
  DOC_STRONG_EMPHASIS,
  DOC_UNDERLINE,
  DOC_UNDERLINE_EMPHASIS,
  DOC_TITLE,
  DOC_TITLE_EMPHASIS,
  DOC_MARK,
  DOC_MARGIN,
  LIST_MARKER,
  LINK_TEXT,
  DOC_FIELD,
  CODE_TEXT,
  ESCAPE,
  FENCE_START,
  CODE_LINE,
  FOREIGN_CODE,
  FENCE_END,
  DOC_COMMENT_END,
  ITEM_START,
  SIGNATURE_START,
  DEFINITION_START,
  HEADER_START,
  PHANTOM_START,
  NESTED_SIGNATURE_START,
  NESTED_SIGNATURE_END,
  ANNOTATION_END,
  NESTED_DEFINITION_START,
  NESTED_DEFINITION_END,
  NESTED_USE_START,
  NESTED_FIXITY_START,
  LINE_START,
  BINDING_START,
  VARIABLE_START,
  PARAMETER_START,
  BOUND_START,
  ALIAS_START,
  LOCAL_START,
  RECURSIVE_START,
  PATTERN_START,
  PATTERN_ITEM_START,
  EQUATION_START,
  EQUATION_ITEM_START,
  IN_PATTERN,
  IN_TYPE,
  IN_RECORD,
  IN_BRACKETS,
  INTERFACE_VARIABLE_START,
  KEYWORD_START,
  DEPRECATED_START,
  QUALIFIER_DOT,
  DECIMAL_POINT,
  HEXADECIMAL_POINT,
  LEADING_POINT,
  POSITION,
  DECIMAL_EXPONENT_MARK,
  BINARY_EXPONENT_MARK,
  TEMPLATE_MARK,
  CASES_MARK,
  LEADING_COMMA,
  CODE_POINT_START,
  LINE_CONTENT,
  BLOCK_CONTENT,
  LINE_TEMPLATE_CONTENT,
  BLOCK_TEMPLATE_CONTENT,
  UNCLOSED,
  ERROR_RECOVERY,
};

/* What is read of a line; a head longer than this is not recognised. */
#define LINE_MAX_LENGTH 512

/* Definitions nested deeper than this are not recognised. */
#define MAX_DEFINITIONS 16

/* A pattern or a head spread over more lines than this is not recognised. */
#define MAX_PATTERN_LINES 64

/* A name bound when this many are in scope is not followed. */
#define MAX_BINDINGS 64

/* In blocks nested deeper than this, a name is followed from its definition only. */
#define MAX_BLOCKS 16

/* An interface with more variables than this has the first ones only. */
#define MAX_INTERFACE_VARIABLES 8

/* A definition being read. `indent` is 0 for a top-level one. */
typedef struct {
  uint32_t name_hash;
  uint16_t indent;
  /* Whether a block defines it: it is neither top-level nor a member. */
  bool is_local;
} Definition;

/* The name that a pattern, an `as` or a `∀` binds, a variable or a module; or one that a
 * block defines, which is `is_local`. */
typedef struct {
  uint32_t name_hash;
  /* A line that starts left of this column is out of its scope. */
  uint16_t column;
  bool is_local;
} Binding;

#include "doc_comment.h"

typedef struct {
  uint16_t definition_count;
  uint16_t interface_variable_count;
  uint16_t binding_count;
  uint16_t block_count;
  /* Whether the item being read is an interface or an instance. */
  bool has_members;
  /* The `column` of what the current line binds. */
  uint16_t binding_column;
  /* Whether the last line ended with `is`: the pattern of the next one belongs to it. */
  bool is_after_is;
  /* The `binding_column` of the line of the `if` whose `then` was not read, or 0. */
  uint16_t condition_column;
  /* Indentation of the nested signature, or of the nested `use`, being read. */
  uint16_t signature_indent;
  /* Whether `handle` was read and its `with` was not. */
  bool in_handle;
  /* How many block comments enclose the part being read. */
  uint16_t comment_depth;
  /* Whether that part is against a code span or a directive: an `@` there is text. */
  bool is_after_name;
  DocComment doc;
  /* The arrays come last: only what they hold is serialized.
   * The enclosing definitions, outermost first. */
  Definition definitions[MAX_DEFINITIONS];
  /* The variables that the head of the interface being read introduces. */
  uint32_t interface_variables[MAX_INTERFACE_VARIABLES];
  Binding bindings[MAX_BINDINGS];
  /* The columns of the enclosing blocks whose definitions were read, outermost first. */
  uint16_t blocks[MAX_BLOCKS];
} Scanner;

_Static_assert(sizeof(Scanner) <= TREE_SITTER_SERIALIZATION_BUFFER_SIZE,
               "the state of the scanner does not fit");

/* The rest of a line, ended by 0. Characters beyond ASCII are kept as they are. */
typedef struct {
  int32_t at[LINE_MAX_LENGTH + 1];
  unsigned length;
} Line;

typedef enum { NOT_A_HEAD, SIGNATURE_HEAD, DEFINITION_HEAD } Head;

/* What a line opens with: `Ok x ->` or `Ok x |` is a branch, `(a, b) =` a binding, and
 * `x && y =` an equation. `Ok x` alone opens a branch if the next lines say so, and
 * PATTERN_OPEN leaves a bracket open. */
typedef enum {
  NO_PATTERN,
  PATTERN_ALONE,
  PATTERN_OPEN,
  BRANCH,
  BINDING,
  EQUATION
} Opening;

static bool is_lower(int32_t c) { return c >= 'a' && c <= 'z'; }
static bool is_upper(int32_t c) { return c >= 'A' && c <= 'Z'; }
static bool is_digit(int32_t c) { return c >= '0' && c <= '9'; }
static bool is_word(int32_t c) {
  return is_lower(c) || is_upper(c) || is_digit(c) || c == '_';
}
static bool is_space(int32_t c) {
  return c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '\f';
}
static bool is_among(int32_t c, const char *characters) {
  for (; *characters; characters++) {
    if (c == *characters) return true;
  }
  return false;
}
static bool is_symbol(int32_t c) {
  return c == 0x2192 /* → */ || is_among(c, "!$%^&*+<>~\\/|=?#:.@-");
}

static void advance(TSLexer *lexer) { lexer->advance(lexer, false); }

static void read_line(TSLexer *lexer, Line *line) {
  while (!lexer->eof(lexer) && lexer->lookahead != '\n' &&
         line->length < LINE_MAX_LENGTH) {
    line->at[line->length++] = lexer->lookahead;
    advance(lexer);
  }
  line->at[line->length] = 0;
}

/* The last line that was read ahead, if its length is not 0. */
typedef struct {
  Line line;
  uint32_t indent;
} Ahead;

/* Reads the next line that has a text, and gives its indentation. */
static uint32_t read_next_line(TSLexer *lexer, Line *line) {
  while (!lexer->eof(lexer) && lexer->lookahead != '\n') advance(lexer);
  uint32_t indent = 0;
  for (; is_space(lexer->lookahead); advance(lexer)) {
    indent = lexer->lookahead == '\n' ? 0 : indent + 1;
  }
  line->length = 0;
  read_line(lexer, line);
  return indent;
}

static unsigned skip_spaces(const Line *line, unsigned i) {
  while (is_space(line->at[i])) i++;
  return i;
}

static bool starts_with(const Line *line, unsigned i, const char *text) {
  for (; *text; text++, i++) {
    if (line->at[i] != *text) return false;
  }
  return true;
}

/* Whether the word that spans `from`..`to` is `word`. */
static bool is_the_word(const Line *line, unsigned from, unsigned to,
                        const char *word) {
  return to - from == strlen(word) && starts_with(line, from, word);
}

static unsigned word_end(const Line *line, unsigned i) {
  while (is_word(line->at[i])) i++;
  while (line->at[i] == '\'') i++;
  while (line->at[i] == '!') i++;
  return i;
}

static unsigned operator_end(const Line *line, unsigned i) {
  while (is_symbol(line->at[i])) i++;
  if (line->at[i] == '_' && i > 0 &&
      (line->at[i - 1] == '#' || line->at[i - 1] == '?')) {
    i++;
  }
  return i;
}

static bool is_comment(const Line *line, unsigned i) {
  return starts_with(line, i, "--") || starts_with(line, i, "{-");
}

/* Whether `word` stands alone somewhere from `i` on. */
static bool has_word(const Line *line, unsigned i, const char *word) {
  for (; line->at[i]; i++) {
    if (starts_with(line, i, word) && !is_word(line->at[i + strlen(word)]) &&
        (i == 0 || !is_word(line->at[i - 1]))) {
      return true;
    }
  }
  return false;
}

/* Whether the symbol at `i` is a part of a token: the `.` of `Color.Red` or `2.5`, a
 * `?hole`, or the sign of an exponent. */
static bool is_in_a_token(const Line *line, unsigned i) {
  if (operator_end(line, i) != i + 1) return false;
  int32_t c = line->at[i], next = line->at[i + 1];
  int32_t last = i > 0 ? line->at[i - 1] : 0;
  return (c == '.' && is_word(last) && (is_upper(next) || is_digit(last))) ||
         (c == '?' && is_word(next)) ||
         (c == '-' && is_word(last) && is_digit(next));
}

/* What the operator at `i`, if it is `:` or `=`, makes of the line. */
static Head head_of_operator(const Line *line, unsigned i) {
  if (operator_end(line, i) != i + 1) return NOT_A_HEAD;
  if (line->at[i] == ':') return SIGNATURE_HEAD;
  if (line->at[i] == '=') return DEFINITION_HEAD;
  return NOT_A_HEAD;
}

static bool is_reserved(const Line *line, unsigned from, unsigned to) {
  static const char *const KEYWORDS[] = {
      "if",       "then",   "else",   "when",    "is",     "as",
      "type",     "interface", "instance", "infix", "infixl", "infixr",
      "postfix",  "module", "use",    "use!",    "expect", "dbg",
      "crash!!",  "forall",
  };
  for (unsigned k = 0; k < sizeof KEYWORDS / sizeof *KEYWORDS; k++) {
    if (is_the_word(line, from, to, KEYWORDS[k])) return true;
  }
  return false;
}

/* After a character literal, whose content is neither bracket nor operator. */
static unsigned character_end(const Line *line, unsigned i) {
  i += line->at[i + 1] == '\\' ? 3 : 2;
  while (line->at[i] && line->at[i] != '\'') i++;
  return line->at[i] ? i + 1 : i;
}

/* The same for what stands from `i` on, after a name or its parameters. `depth` counts the
 * brackets left open, and is 0 when the line is no head. */
static Head head_from(const Line *line, unsigned i, int *depth) {
  while (line->at[i]) {
    int32_t c = line->at[i];
    if (c == '"' || is_comment(line, i)) break;

    if (c == '\'' && line->at[i + 1]) {
      i = character_end(line, i);
    } else if (is_word(c)) {
      i = word_end(line, i);
    } else if (is_among(c, "([{")) {
      ++*depth;
      i++;
    } else if (is_among(c, ")]}")) {
      if (--*depth < 0) break;
      i++;
    } else if (is_symbol(c)) {
      if (*depth == 0 && !is_in_a_token(line, i)) return head_of_operator(line, i);
      i = operator_end(line, i);
    } else {
      i++;
    }
  }

  if (line->at[i]) *depth = 0;
  return NOT_A_HEAD;
}

/*
 * A line is a head when it opens with a name, then holds parameters or patterns
 * and a `:` or `=`, with no other operator outside brackets; or when it opens
 * with an operator and then has the `:` or `=` at once.
 */
static Head head_of_line(const Line *line, int *depth) {
  if (is_symbol(line->at[0])) {
    unsigned end = operator_end(line, 0);
    if (end == 1 && is_among(line->at[0], "=:|")) return NOT_A_HEAD;
    return head_of_operator(line, skip_spaces(line, end));
  }

  if (!is_lower(line->at[0])) return NOT_A_HEAD;

  unsigned i = word_end(line, 0);
  if (is_reserved(line, 0, i)) return NOT_A_HEAD;

  return head_from(line, i, depth);
}

/* The same, where a parameter may be spread over the next lines, deeper than `column`. */
static Head read_head(TSLexer *lexer, const Line *line, uint32_t column,
                      Ahead *next) {
  int depth = 0;
  Head head = head_of_line(line, &depth);

  for (int k = 0; depth > 0 && k < MAX_PATTERN_LINES; k++) {
    next->indent = read_next_line(lexer, &next->line);
    if (next->indent <= column) return NOT_A_HEAD;
    if (starts_with(&next->line, 0, "--")) continue;
    head = head_from(&next->line, 0, &depth);
    if (head != NOT_A_HEAD) return head;
  }

  return head;
}

/* What was read of a pattern. */
typedef struct {
  int depth;
  bool has_token, has_operator, has_cons;
} Reading;

/* What the first tokens of a line are, up to the symbol that ends a pattern. */
static Opening opening_of_line(const Line *line, Reading *reading) {
  bool has_token = reading->has_token, has_operator = reading->has_operator,
       has_cons = reading->has_cons;
  int depth = reading->depth;
  bool is_spread = depth > 0;

  for (unsigned i = 0; line->at[i];) {
    int32_t c = line->at[i];
    unsigned from = i;

    if (is_space(c)) {
      i++;
      continue;
    }
    if (starts_with(line, i, "--")) break;
    if (starts_with(line, i, "{-")) return NO_PATTERN;

    if (c == '"') {
      for (i++; line->at[i] && line->at[i] != '"'; i++) {
        if (line->at[i] == '\\' && line->at[i + 1]) i++;
      }
      if (!line->at[i++]) return NO_PATTERN;
    } else if (c == '\'' && line->at[i + 1]) {
      i = character_end(line, i);
    } else if (is_word(c)) {
      i = word_end(line, i);
      if (is_reserved(line, from, i) && !is_the_word(line, from, i, "as")) {
        return NO_PATTERN;
      }
    } else if (is_among(c, "([{")) {
      depth++;
      i++;
    } else if (is_among(c, ")]}")) {
      if (--depth < 0) return NO_PATTERN;
      i++;
    } else if (is_symbol(c)) {
      i = operator_end(line, i);
      if (depth > 0) continue;
      if (i == from + 2 && starts_with(line, from, "::")) {
        if (!has_token) return NO_PATTERN;
        has_cons = true;
        has_token = false;
        continue;
      }

      bool is_single = i == from + 1;
      bool is_sign = is_single && c == '-' && has_token && is_digit(line->at[i]);
      if (!is_sign && !is_in_a_token(line, from)) {
        bool is_arrow = (is_single && c == 0x2192 /* → */) ||
                        (i == from + 2 && starts_with(line, from, "->"));
        if (!has_token) return NO_PATTERN;
        if (is_single && c == '=') {
          return !has_operator ? BINDING : has_cons ? NO_PATTERN : EQUATION;
        }
        if (has_operator) return NO_PATTERN;
        if (is_arrow || (is_single && c == '|')) return BRANCH;
        has_operator = true;
        has_token = false;
        continue;
      }
    } else {
      if (depth == 0) return NO_PATTERN;
      i++;
    }
    has_token = true;
  }

  *reading = (Reading){depth, has_token, has_operator, has_cons};
  if (depth > 0) {
    /* A name and its arguments, which are no pattern. */
    bool is_call = is_lower(line->at[0]) && !has_operator && !has_cons;
    return is_call && !is_spread ? NO_PATTERN : PATTERN_OPEN;
  }
  return has_token && !has_operator ? PATTERN_ALONE : NO_PATTERN;
}

/* The same, where a pattern alone on its line at `column` is a branch if the next lines
 * are patterns too, up to a branch or to a guard, which is indented deeper. A pattern may be
 * spread over several lines, whose `,` and last bracket stand at `column`. */
static Opening read_opening(TSLexer *lexer, const Line *first, uint32_t column,
                            Ahead *next) {
  Reading reading = {0};
  const Line *line = first;
  Opening opening = opening_of_line(line, &reading);
  bool is_first = true;

  for (int k = 0; k < MAX_PATTERN_LINES; k++) {
    if (opening != PATTERN_ALONE && opening != PATTERN_OPEN) return opening;
    uint32_t indent = next->indent = read_next_line(lexer, &next->line);
    line = &next->line;

    if (starts_with(line, 0, "--")) continue;
    if (indent < column) return NO_PATTERN;
    if (opening == PATTERN_OPEN) {
      if (indent == column && !is_among(line->at[0], ",)]}")) return NO_PATTERN;
    } else {
      if (indent > column) {
        return line->at[0] == '|' && operator_end(line, 0) == 1 ? BRANCH
                                                               : NO_PATTERN;
      }
      int depth = 0;
      if (head_of_line(line, &depth) != NOT_A_HEAD) return NO_PATTERN;
      reading = (Reading){0};
      is_first = false;
    }
    opening = opening_of_line(line, &reading);
    if (!is_first && (opening == BINDING || opening == EQUATION)) return NO_PATTERN;
  }

  return NO_PATTERN;
}

/* The end of the name, word or operator, that opens a line. */
static unsigned name_end(const Line *line) {
  return is_symbol(line->at[0]) ? operator_end(line, 0) : word_end(line, 0);
}

static uint32_t hash_span(const Line *line, unsigned from, unsigned to) {
  uint32_t hash = 2166136261u; /* FNV-1a */
  for (unsigned i = from; i < to; i++) {
    hash = (hash ^ (uint32_t)line->at[i]) * 16777619u;
  }
  return hash;
}

static uint32_t hash_name(const Line *line) {
  return hash_span(line, 0, name_end(line));
}

static uint16_t to_column(uint32_t column) {
  return column > UINT16_MAX ? UINT16_MAX : (uint16_t)column;
}

static void open_definition(Scanner *scanner, const Line *line,
                            uint32_t indent, bool is_local) {
  Definition *definition = &scanner->definitions[scanner->definition_count++];
  definition->name_hash = hash_name(line);
  definition->indent = to_column(indent);
  definition->is_local = is_local;
}

/* The innermost definition, if it is a nested one. */
static const Definition *nested_definition(const Scanner *scanner) {
  if (scanner->definition_count == 0) return NULL;
  const Definition *last =
      &scanner->definitions[scanner->definition_count - 1];
  return last->indent > 0 ? last : NULL;
}

/* Whether the name of `hash` is that of an enclosing definition, but for the local ones. */
static bool is_enclosing(const Scanner *scanner, uint32_t hash) {
  for (unsigned i = 0; i < scanner->definition_count; i++) {
    const Definition *definition = &scanner->definitions[i];
    if (definition->name_hash == hash && !definition->is_local) return true;
  }
  return false;
}

/* Whether a definition may have the name that opens `line`, which is no label if it stands
 * `in_record`. */
static bool may_be_defined(const Line *line, bool in_record) {
  if (!is_lower(line->at[0]) && !is_symbol(line->at[0])) return false;

  unsigned end = name_end(line);
  if (is_symbol(line->at[0])) {
    /* `?hole`, `.field` and `$"` are no operators. */
    int32_t last = line->at[end - 1], next = line->at[end];
    if ((last == '?' || last == '.') && is_word(next)) return false;
    return last != '$' || next != '"';
  }
  return !in_record ||
         head_of_operator(line, skip_spaces(line, end)) == NOT_A_HEAD;
}

/* Whether the name that opens `line` is that of an enclosing definition, but for the local
 * ones. */
static bool is_recursive(const Scanner *scanner, const Line *line, bool in_record) {
  return may_be_defined(line, in_record) && is_enclosing(scanner, hash_name(line));
}

/* Forgets the names whose scope a line at `column` ends, and the name of hash `except`, if
 * it is not 0. */
static bool end_bindings(Scanner *scanner, uint32_t column, uint32_t except) {
  uint16_t kept = 0;
  for (uint16_t i = 0; i < scanner->binding_count; i++) {
    Binding binding = scanner->bindings[i];
    if (binding.column <= column && (!except || binding.name_hash != except)) {
      scanner->bindings[kept++] = binding;
    }
  }
  if (kept == scanner->binding_count) return false;
  memset(&scanner->bindings[kept], 0,
         (scanner->binding_count - kept) * sizeof(Binding));
  scanner->binding_count = kept;
  return true;
}

/* Lamb has no shadowing: where a name is introduced, any former scope of it is over. */
static uint32_t unbind(Scanner *scanner, const Line *line) {
  uint32_t hash = hash_span(line, 0, word_end(line, 0));
  end_bindings(scanner, UINT32_MAX, hash);
  return hash;
}

static void add_binding(Scanner *scanner, uint32_t hash, uint32_t column, bool is_local) {
  if (scanner->binding_count == MAX_BINDINGS) return;
  Binding *binding = &scanner->bindings[scanner->binding_count++];
  binding->name_hash = hash;
  binding->column = to_column(column);
  binding->is_local = is_local;
}

/* Binds the name that opens `line`. */
static void bind(Scanner *scanner, const Line *line) {
  uint32_t hash = unbind(scanner, line);
  add_binding(scanner, hash, scanner->binding_column, false);
}

static const Binding *find_binding(const Scanner *scanner, uint32_t hash) {
  for (uint16_t i = 0; i < scanner->binding_count; i++) {
    if (scanner->bindings[i].name_hash == hash) return &scanner->bindings[i];
  }
  return NULL;
}

static bool is_known_binding(const Scanner *scanner, const Line *line) {
  return find_binding(scanner, hash_span(line, 0, word_end(line, 0))) != NULL;
}

/* Whether the name that opens `line` is a bound variable, and no label. */
static bool is_bound(const Scanner *scanner, const Line *line) {
  unsigned end = word_end(line, 0);
  if (!is_lower(line->at[0]) ||
      head_of_operator(line, skip_spaces(line, end)) != NOT_A_HEAD) {
    return false;
  }
  const Binding *binding = find_binding(scanner, hash_span(line, 0, end));
  return binding && !binding->is_local;
}

/* Whether the name that opens `line` is one that an enclosing block defines. */
static bool is_local(const Scanner *scanner, const Line *line, bool in_record) {
  if (!may_be_defined(line, in_record)) return false;
  const Binding *binding = find_binding(scanner, hash_name(line));
  return binding && binding->is_local;
}

/* Follows a name that the block at `column` defines. If an outer block defines it, or if it
 * is that of an enclosing definition, as in the equations of a `\cases`, it is the same. */
static void follow_local(Scanner *scanner, uint32_t hash, uint32_t column) {
  if (is_enclosing(scanner, hash)) return;
  const Binding *known = find_binding(scanner, hash);
  if (known && known->is_local) return;
  end_bindings(scanner, UINT32_MAX, hash);
  add_binding(scanner, hash, column, true);
}

/* Whether what a line would define here is a member of an interface or of an instance. */
static bool defines_members(const Scanner *scanner) {
  return scanner->has_members && scanner->definition_count == 0;
}

/* Reads ahead, once, the names that the block at `column` defines after its first line: a
 * name may be used before its definition. `next` is what has been read of these lines.
 * Returns whether the block has just been opened. */
static bool open_block(Scanner *scanner, TSLexer *lexer, Ahead *next, uint32_t column) {
  if (scanner->block_count == MAX_BLOCKS) return false;
  if (scanner->block_count > 0 &&
      scanner->blocks[scanner->block_count - 1] == to_column(column)) {
    return false;
  }
  scanner->blocks[scanner->block_count++] = to_column(column);

  const Line *line = &next->line;
  uint32_t hash = 0;
  /* The brackets that a head leaves open at the end of its line. */
  int depth = 0;
  if (line->length == 0) next->indent = read_next_line(lexer, &next->line);
  for (; line->length > 0; next->indent = read_next_line(lexer, &next->line)) {
    if (is_comment(line, 0)) continue;
    if (next->indent < column) break;

    Head head = NOT_A_HEAD;
    if (next->indent == column) {
      depth = 0;
      head = head_of_line(line, &depth);
      hash = hash_name(line);
    } else if (depth > 0) {
      head = head_from(line, 0, &depth);
    }
    if (head != NOT_A_HEAD) follow_local(scanner, hash, column);
  }
  return true;
}

/* Whether the name that opens `line`, in a pattern, is a variable: it is no keyword, nor
 * the label of a field if it stands `in_record`. */
static bool is_new_variable(const Line *line, bool in_record) {
  unsigned end = word_end(line, 0);
  return !is_reserved(line, 0, end) &&
         (!in_record ||
          head_of_operator(line, skip_spaces(line, end)) == NOT_A_HEAD);
}

/* Whether the name that opens `line` is the alias of a module, before its `.`. */
static bool is_alias(const Scanner *scanner, const Line *line) {
  unsigned end = word_end(line, 0);
  int32_t next = line->at[end] == '.' ? line->at[end + 1] : 0;
  return is_upper(line->at[0]) && (is_word(next) || next == '[') &&
         is_known_binding(scanner, line);
}

/* The keyword the first word of a line is because of its position, if any. */
static bool keyword_of_line(const Line *line, unsigned column, bool is_in_type,
                            enum TokenType *token) {
  if (!is_lower(line->at[0])) return false;

  unsigned end = word_end(line, 0);
  unsigned next = skip_spaces(line, end);
  int32_t c = line->at[next];

  if (is_the_word(line, 0, end, "phantom") && next > end &&
      starts_with(line, next, "family") && !is_word(line->at[next + 6])) {
    *token = PHANTOM_START;
    return true;
  }
  if (is_the_word(line, 0, end, "deprecated") &&
      (c == 0 || c == '"' || is_comment(line, next))) {
    *token = DEPRECATED_START;
    return true;
  }
  /* The list may stand under `derive`, with one interface on each line. */
  if (is_the_word(line, 0, end, "derive") &&
      (c == '(' || (is_in_type && (c == 0 || is_comment(line, next))))) {
    *token = KEYWORD_START;
    return true;
  }
  if (is_the_word(line, 0, end, "law")) {
    bool is_law = c == '"' || c == 0x2200 /* ∀ */ ||
                  is_the_word(line, next, word_end(line, next), "forall");
    for (unsigned i = end; line->at[i] && !is_law; i++) {
      is_law = starts_with(line, i, "==>");
    }
    *token = KEYWORD_START;
    return is_law;
  }
  if (column == 0 &&
      ((is_the_word(line, 0, end, "app") && c == '[') ||
       (is_the_word(line, 0, end, "platform") && next > end &&
        (is_upper(c) || c == '_')))) {
    *token = HEADER_START;
    return true;
  }
  return false;
}

static bool is_known_variable(const Scanner *scanner, uint32_t hash) {
  for (unsigned i = 0; i < scanner->interface_variable_count; i++) {
    if (scanner->interface_variables[i] == hash) return true;
  }
  return false;
}

/* Notes the variables of a top-level line, up to its `=`, if it opens an
 * interface; else forgets those of the last one. */
static void read_interface_variables(Scanner *scanner, const Line *line) {
  scanner->interface_variable_count = 0;
  unsigned i = word_end(line, 0);
  if (!is_the_word(line, 0, i, "interface")) return;

  while (line->at[i] && !is_comment(line, i)) {
    unsigned from = i;
    if (is_word(line->at[i])) {
      i = word_end(line, i);
      uint32_t hash = hash_span(line, from, i);
      if (is_lower(line->at[from]) && !is_known_variable(scanner, hash) &&
          scanner->interface_variable_count < MAX_INTERFACE_VARIABLES) {
        scanner->interface_variables[scanner->interface_variable_count++] = hash;
      }
    } else if (is_symbol(line->at[i])) {
      if (head_of_operator(line, i) == DEFINITION_HEAD) return;
      i = operator_end(line, i);
    } else {
      i++;
    }
  }
}

/* Whether the name that opens `line` is a variable of the interface, and not the
 * label of a record field. */
static bool is_interface_variable(const Scanner *scanner, const Line *line) {
  unsigned end = word_end(line, 0);
  return is_lower(line->at[0]) &&
         head_of_operator(line, skip_spaces(line, end)) != SIGNATURE_HEAD &&
         is_known_variable(scanner, hash_span(line, 0, end));
}

/* The keywords that may stand anywhere in a line. */
static bool is_inline_keyword(Scanner *scanner, const Line *line) {
  unsigned end = word_end(line, 0);
  unsigned next = skip_spaces(line, end);

  if (is_the_word(line, 0, end, "platform")) {
    return next > end && line->at[next] == '"';
  }
  if (is_the_word(line, 0, end, "handle") && has_word(line, end, "with")) {
    scanner->in_handle = true;
    return true;
  }
  if (is_the_word(line, 0, end, "with") && scanner->in_handle) {
    scanner->in_handle = false;
    return true;
  }
  return false;
}

/* The text of a string up to its end, an escape or an interpolation. */
static bool scan_content(TSLexer *lexer, bool is_block, bool is_template,
                         bool has_content) {
  for (;;) {
    lexer->mark_end(lexer);
    int32_t c = lexer->lookahead;

    if (lexer->eof(lexer) || c == '\\' || (is_template && c == '{') ||
        (!is_block && (c == '"' || c == '\n'))) {
      return has_content;
    }

    advance(lexer);

    if (c == '"' && lexer->lookahead == '"') {
      advance(lexer);
      if (lexer->lookahead == '"') return has_content;
    } else if (is_template && c == '$' && lexer->lookahead == '$') {
      return has_content;
    }

    has_content = true;
  }
}

/* Opens the comment whose `{` or first `-` is read. */
static void open_comment(Scanner *scanner, TSLexer *lexer, bool is_block) {
  uint32_t column = is_block ? lexer->get_column(lexer) - 1 : 0;
  advance(lexer);
  lexer->mark_end(lexer);
  scanner->comment_depth = is_block;
  scanner->is_after_name = false;
  lexer->result_symbol = is_block ? BLOCK_COMMENT_START : COMMENT_START;

  if (is_block && lexer->lookahead == '-') {
    /* `{---` opens a doc comment, `{---}` is an empty one, and `{--}` is no doc. */
    advance(lexer);
    if (lexer->lookahead != '-') return;
    lexer->mark_end(lexer);
    advance(lexer);
    if (lexer->lookahead != '}') lexer->mark_end(lexer);
  } else if (lexer->lookahead == (is_block ? '|' : '-')) {
    advance(lexer);
    lexer->mark_end(lexer);
  } else {
    return;
  }

  lexer->result_symbol = is_block ? BLOCK_DOC_COMMENT_START : DOC_COMMENT_START;
  open_doc(&scanner->doc, is_block, column);
}

/* Reads a character of a block comment, or the two of a `{-` or `-}`, and gives the
 * depth that follows. The `}` that would close the comment is left. */
static uint16_t read_nested(TSLexer *lexer, uint16_t depth) {
  int32_t c = lexer->lookahead;
  advance(lexer);
  if (c == '{' && lexer->lookahead == '-') {
    advance(lexer);
    return depth + 1;
  }
  if (c == '-' && lexer->lookahead == '}') {
    if (depth > 1) advance(lexer);
    return depth - 1;
  }
  return depth;
}

/* Code between as many backquotes on each side, on one line; else the first ones alone,
 * as text. */
static void scan_code_span(Scanner *scanner, TSLexer *lexer, bool is_block) {
  unsigned opening = 0;
  uint16_t depth = scanner->comment_depth;
  for (; lexer->lookahead == '`'; opening++) advance(lexer);
  lexer->mark_end(lexer);
  lexer->result_symbol = COMMENT_TEXT;
  scanner->is_after_name = true;

  while (!lexer->eof(lexer) && lexer->lookahead != '\n') {
    if (lexer->lookahead == '`') {
      unsigned closing = 0;
      for (; lexer->lookahead == '`'; closing++) advance(lexer);
      if (closing == opening) {
        lexer->mark_end(lexer);
        lexer->result_symbol = CODE_SPAN;
        scanner->comment_depth = depth;
        return;
      }
    } else if (is_block) {
      depth = read_nested(lexer, depth);
      if (depth == 0) return;
    } else {
      advance(lexer);
    }
  }
}

/* The next part of a comment: text, up to a code span or a directive; one of these; or
 * the end. */
static void scan_comment(Scanner *scanner, TSLexer *lexer, bool is_block) {
  int32_t last = scanner->is_after_name ? 'a' : ' ';
  bool has_text = false;
  scanner->is_after_name = false;
  lexer->result_symbol = COMMENT_TEXT;

  for (;;) {
    lexer->mark_end(lexer);
    int32_t c = lexer->lookahead;

    if (lexer->eof(lexer) || (!is_block && c == '\n')) {
      if (!has_text) {
        lexer->result_symbol = is_block ? BLOCK_COMMENT_END : LINE_COMMENT_END;
      }
      return;
    }

    if (c == '`') {
      if (!has_text) scan_code_span(scanner, lexer, is_block);
      return;
    }

    if (c == '@' && !is_word(last) && last != '`') {
      advance(lexer);
      if (is_lower(lexer->lookahead) || is_upper(lexer->lookahead)) {
        if (has_text) return;
        while (is_lower(lexer->lookahead) || is_upper(lexer->lookahead)) {
          advance(lexer);
        }
        lexer->mark_end(lexer);
        lexer->result_symbol = DIRECTIVE;
        scanner->is_after_name = true;
        return;
      }
      last = c;
    } else if (is_block) {
      uint16_t depth = read_nested(lexer, scanner->comment_depth);
      if (depth == 0) {
        if (has_text) return;
        advance(lexer);
        lexer->mark_end(lexer);
        lexer->result_symbol = BLOCK_COMMENT_END;
      }
      bool is_brace = depth != scanner->comment_depth;
      scanner->comment_depth = depth;
      if (depth == 0) return;
      last = is_brace ? '-' : c;
    } else {
      advance(lexer);
      last = c;
    }

    has_text = true;
  }
}

static bool emit(TSLexer *lexer, const bool *valid, enum TokenType token) {
  lexer->result_symbol = token;
  return valid[token];
}

/* Whether an exponent follows its letter, which has just been read. */
static bool is_exponent(TSLexer *lexer) {
  if (is_among(lexer->lookahead, "+-")) advance(lexer);
  return is_digit(lexer->lookahead);
}

/* Whether the `.` just read, after digits, is the point of a number: decimals, an
 * exponent or nothing follow it, but neither a `.`, as in `1..5`, nor a name. */
static bool ends_a_number_or_opens_decimals(TSLexer *lexer, bool is_hexadecimal) {
  int32_t c = lexer->lookahead;
  if (is_digit(c) || (is_hexadecimal && is_among(c, "abcdefABCDEF"))) return true;
  if (is_among(c, "eEpP")) {
    advance(lexer);
    return is_exponent(lexer);
  }
  return c != '.' && !is_word(c);
}

/* Reads `{`, marks its end, and tells whether a `}` follows before a quote or an
 * escape. */
static bool is_closed_code_point(TSLexer *lexer) {
  advance(lexer);
  lexer->mark_end(lexer);
  while (!lexer->eof(lexer) && !is_among(lexer->lookahead, "}\"'\\\n")) {
    advance(lexer);
  }
  return lexer->lookahead == '}';
}

/* Whether a line opens with `use` or `use!`. */
static bool opens_use(const Line *line) {
  if (!is_the_word(line, 0, 3, "use")) return false;
  int32_t next = line->at[line->at[3] == '!' ? 4 : 3];
  return next == ' ' || next == 0;
}

/* Whether `line` is that of an `infix`, with its level. */
static bool opens_fixity(const Line *line) {
  static const char *const words[] = {"infix", "infixl", "infixr", "postfix"};
  unsigned end = word_end(line, 0);
  if (!is_digit(line->at[skip_spaces(line, end)])) return false;
  for (unsigned i = 0; i < sizeof words / sizeof *words; i++) {
    if (is_the_word(line, 0, end, words[i])) return true;
  }
  return false;
}

/* Whether a line opens with `∀`, whose names hold in the next lines too. */
static bool opens_quantifier(const Line *line) {
  return line->at[0] == 0x2200 /* ∀ */ ||
         is_the_word(line, 0, word_end(line, 0), "forall");
}

/* Whether a line ends with `is`, but for a comment. */
static bool ends_with_is(const Line *line) {
  unsigned end = 0;
  for (unsigned i = 0; line->at[i] && !starts_with(line, i, "--"); i++) {
    if (!is_space(line->at[i])) end = i + 1;
  }
  return end >= 2 && starts_with(line, end - 2, "is") &&
         (end == 2 || !is_word(line->at[end - 3]));
}

/* Whether an `if` waits for its `then` at the end of `line`, given whether one did before.
 * Strings and comments do not count. */
static bool ends_in_condition(const Line *line, bool was_in_condition) {
  unsigned count = was_in_condition;
  bool in_string = false;
  for (unsigned i = 0; line->at[i]; i++) {
    int32_t c = line->at[i];
    if (in_string) {
      if (c == '\\' && line->at[i + 1]) i++;
      in_string = c != '"';
    } else if (c == '"') {
      /* Not that of the character '"'. */
      in_string = i == 0 || (line->at[i - 1] != '\'' && line->at[i - 1] != '\\');
    } else if (starts_with(line, i, "--")) {
      break;
    } else if (is_word(c)) {
      unsigned end = i;
      while (is_word(line->at[end])) end++;
      if (is_the_word(line, i, end, "if")) count++;
      if (count > 0 && is_the_word(line, i, end, "then")) count--;
      i = end - 1;
    }
  }
  return count > 0;
}

static bool continues_if(const Line *line) {
  unsigned end = word_end(line, 0);
  return is_the_word(line, 0, end, "then") || is_the_word(line, 0, end, "else");
}

/*
 * Ends the scopes that a line at `column` leaves, and notes how long those that it opens
 * last. `then`, `else` and the lines of a condition go on with the line of their `if`, and
 * a `use` or a `∀` that opens a line holds for the next ones. Tells whether a token has to
 * keep that.
 */
static bool start_line(Scanner *scanner, const Line *line, uint32_t column) {
  unsigned end = word_end(line, 0);
  bool is_in_if = continues_if(line);
  bool has_ended = end_bindings(scanner, column + is_in_if, 0);
  while (scanner->block_count > 0 &&
         scanner->blocks[scanner->block_count - 1] > column + is_in_if) {
    scanner->blocks[--scanner->block_count] = 0;
    has_ended = true;
  }
  bool goes_on = opens_use(line) || opens_quantifier(line);
  bool was_after_is = scanner->is_after_is;
  scanner->is_after_is = ends_with_is(line);
  bool was_in_condition = scanner->condition_column > 0;
  if (scanner->condition_column > column || is_the_word(line, 0, end, "then")) {
    scanner->condition_column = 0;
  }
  if (scanner->condition_column > 0) {
    scanner->binding_column = scanner->condition_column;
  } else if (!was_after_is) {
    scanner->binding_column = goes_on ? column : column + 1;
  }
  bool is_in_condition = ends_in_condition(line, scanner->condition_column > 0);
  scanner->condition_column = is_in_condition ? scanner->binding_column : 0;
  return has_ended || goes_on || was_after_is || was_in_condition || is_in_condition ||
         has_word(line, 0, "as") || has_word(line, 0, "is");
}

/* Whether what stands here belongs to a pattern or to a type. */
static bool is_outside_expression(const bool *valid) {
  return valid[IN_PATTERN] || valid[IN_TYPE];
}

/* Sends the token of the name that opens `line`, if it is new: a variable of a pattern, or
 * a parameter that has the name of a variable. */
static bool introduces(Scanner *scanner, TSLexer *lexer, const Line *line,
                       const bool *valid) {
  if (!is_new_variable(line, valid[IN_RECORD])) return false;
  if (valid[VARIABLE_START]) {
    bind(scanner, line);
    return emit(lexer, valid, VARIABLE_START);
  }
  if (!is_known_binding(scanner, line)) return false;
  unbind(scanner, line);
  return emit(lexer, valid, PARAMETER_START);
}

static bool scan(Scanner *scanner, TSLexer *lexer, const bool *valid) {
  bool is_recovering = valid[ERROR_RECOVERY];

  if (!is_recovering) {
    if (valid[LINE_COMMENT_END] || valid[BLOCK_COMMENT_END]) {
      scan_comment(scanner, lexer, valid[BLOCK_COMMENT_END]);
      return true;
    }

    if (valid[DOC_COMMENT_END] || valid[FENCE_END]) {
      lexer->result_symbol = scan_doc(&scanner->doc, lexer);
      return true;
    }

    /* The `{` of `\u{1F600}`, before the string goes on. */
    bool has_content = false;
    if (valid[CODE_POINT_START] && lexer->lookahead == '{') {
      if (is_closed_code_point(lexer)) {
        return emit(lexer, valid, CODE_POINT_START);
      }
      /* Left open, it is text, but it opens an interpolation after `$"`. */
      if (!valid[LINE_CONTENT] && !valid[BLOCK_CONTENT]) return false;
      has_content = true;
    }

    for (int token = LINE_CONTENT; token <= BLOCK_TEMPLATE_CONTENT; token++) {
      if (valid[token]) {
        bool is_block =
            token == BLOCK_CONTENT || token == BLOCK_TEMPLATE_CONTENT;
        lexer->result_symbol = token;
        if (scan_content(lexer, is_block, token >= LINE_TEMPLATE_CONTENT,
                         has_content)) {
          return true;
        }
        /* A string left open ends with its line, or with the file. */
        return (lexer->eof(lexer) || (!is_block && lexer->lookahead == '\n')) &&
               emit(lexer, valid, UNCLOSED);
      }
    }

    if (valid[QUALIFIER_DOT] && lexer->lookahead == '.') {
      advance(lexer);
      lexer->mark_end(lexer);
      lexer->result_symbol = QUALIFIER_DOT;
      return is_lower(lexer->lookahead) || is_upper(lexer->lookahead) ||
             lexer->lookahead == '[';
    }

    if ((valid[DECIMAL_POINT] || valid[HEXADECIMAL_POINT]) &&
        lexer->lookahead == '.') {
      advance(lexer);
      lexer->mark_end(lexer);
      return ends_a_number_or_opens_decimals(lexer, valid[HEXADECIMAL_POINT]) &&
             (emit(lexer, valid, DECIMAL_POINT) ||
              emit(lexer, valid, HEXADECIMAL_POINT));
    }

    /* The letter of an exponent, against the digits. */
    if ((valid[DECIMAL_EXPONENT_MARK] && is_among(lexer->lookahead, "eE")) ||
        (valid[BINARY_EXPONENT_MARK] && is_among(lexer->lookahead, "pP"))) {
      advance(lexer);
      lexer->mark_end(lexer);
      return is_exponent(lexer) && (emit(lexer, valid, DECIMAL_EXPONENT_MARK) ||
                                    emit(lexer, valid, BINARY_EXPONENT_MARK));
    }

    /* `.0` against a term; with a space before it, it opens a number, below. */
    if (valid[POSITION] && lexer->lookahead == '.') {
      advance(lexer);
      if (!is_digit(lexer->lookahead)) return false;
      while (is_digit(lexer->lookahead)) advance(lexer);
      lexer->mark_end(lexer);
      return emit(lexer, valid, POSITION);
    }
  }

  /* The tokens that close something end here, before the space, so that what
   * follows still sees that it starts a line. */
  lexer->mark_end(lexer);

  bool is_line_start = false;
  while (is_space(lexer->lookahead)) {
    if (lexer->lookahead == '\n') is_line_start = true;
    lexer->advance(lexer, true);
  }

  const Definition *nested = nested_definition(scanner);

  if (lexer->eof(lexer)) {
    if (is_recovering) return false;
    if (nested && valid[NESTED_DEFINITION_END]) {
      scanner->definition_count--;
      return emit(lexer, valid, NESTED_DEFINITION_END);
    }
    return emit(lexer, valid, NESTED_SIGNATURE_END) ||
           emit(lexer, valid, UNCLOSED);
  }

  int32_t first = lexer->lookahead;
  uint32_t column = 1;
  /* `law` and `derive` may follow the empty token that opens an item. The column
   * is not asked for each token, as it costs a walk over the line. */
  if (is_line_start || valid[ITEM_START] || first == 'l' || first == 'd') {
    column = lexer->get_column(lexer);
    if (column == 0) is_line_start = true;
  }

  bool is_closing = false;
  enum TokenType closing = ERROR_RECOVERY;
  if (!is_recovering && is_line_start) {
    if (valid[NESTED_SIGNATURE_END] && column <= scanner->signature_indent) {
      is_closing = true;
      closing = NESTED_SIGNATURE_END;
    } else if (valid[UNCLOSED] && column == 0 && !is_among(first, ")]},")) {
      /* A bracket left open ends before the next item, so as not to hide it. */
      is_closing = true;
      closing = UNCLOSED;
    } else if (valid[NESTED_DEFINITION_END] && nested &&
               column <= nested->indent) {
      is_closing = true;
      closing = NESTED_DEFINITION_END;
    }
  }
  if (!is_closing) lexer->mark_end(lexer);

  Line line;
  line.length = 0;

  /* A comment closes nothing, whatever its indentation. */
  if (first == '{' || first == '-') {
    advance(lexer);
    if (lexer->lookahead == '-') {
      open_comment(scanner, lexer, first == '{');
      return true;
    }
    line.at[line.length++] = first;
  }

  /* At the start of a line, a token that opens it comes before the next three. */
  bool waits = is_closing || (is_line_start && valid[column > 0 ? LINE_START : ITEM_START]);

  /* The point of `.5`. */
  if (first == '.' && valid[LEADING_POINT] && !waits) {
    advance(lexer);
    if (is_digit(lexer->lookahead)) {
      lexer->mark_end(lexer);
      return emit(lexer, valid, LEADING_POINT);
    }
    line.at[line.length++] = first;
  }

  /* The `$` of `$"`, which is no operator. */
  if (first == '$' && valid[TEMPLATE_MARK] && !waits) {
    advance(lexer);
    if (lexer->lookahead == '"') {
      lexer->mark_end(lexer);
      return emit(lexer, valid, TEMPLATE_MARK);
    }
    line.at[line.length++] = first;
  }

  /* The `\` of `\cases`. */
  if (first == '\\' && valid[CASES_MARK] && !waits && !is_recovering) {
    advance(lexer);
    line.at[line.length++] = first;
    if (lexer->lookahead == 'c') {
      lexer->mark_end(lexer);
      read_line(lexer, &line);
      /* Else it is a lambda, and no other token stands before it. */
      return starts_with(&line, 1, "cases") && !is_word(line.at[6]) &&
             emit(lexer, valid, CASES_MARK);
    }
  }

  if (is_recovering) return false;

  if (is_closing) {
    if (closing == NESTED_DEFINITION_END) scanner->definition_count--;
    return emit(lexer, valid, closing);
  }

  /* In a pattern a name is a new variable, and in a type that of a type. */
  bool may_be_recursive = valid[RECURSIVE_START] &&
                          scanner->definition_count > 0 &&
                          ((is_lower(first) && !is_outside_expression(valid)) ||
                           is_symbol(first));
  bool may_be_local = valid[LOCAL_START] &&
                      ((is_lower(first) && !is_outside_expression(valid)) ||
                       is_symbol(first));
  bool may_be_variable = valid[INTERFACE_VARIABLE_START] &&
                         scanner->interface_variable_count > 0 &&
                         is_lower(first);

  bool may_be_bound = valid[BOUND_START] && scanner->binding_count > 0 &&
                      is_lower(first) && !is_outside_expression(valid);
  bool may_be_alias = valid[ALIAS_START] && scanner->binding_count > 0 &&
                      is_upper(first);

  bool may_be_new = is_lower(first) && !valid[IN_TYPE] &&
                    (valid[VARIABLE_START] ||
                     (valid[PARAMETER_START] && scanner->binding_count > 0));

  /* The `,` of a structure that has one element on each line. */
  bool is_separator = first == ',' && is_line_start && valid[LEADING_COMMA];
  if (is_separator) {
    advance(lexer);
    lexer->mark_end(lexer);
    line.at[line.length++] = first;
  }

  if (!is_line_start) {
    if (scanner->binding_count == 0) may_be_local = false;
    bool may_be_keyword = valid[KEYWORD_START] && is_among(first, "phw");
    bool is_binding =
        valid[BINDING_START] && (is_lower(first) || is_upper(first));
    if (!may_be_recursive && !may_be_variable && !may_be_keyword &&
        !may_be_bound && !may_be_alias && !may_be_local && !may_be_new &&
        !is_binding) {
      return false;
    }

    read_line(lexer, &line);
    if (is_binding && !is_reserved(&line, 0, word_end(&line, 0))) {
      bind(scanner, &line);
      return emit(lexer, valid, BINDING_START);
    }
    if (may_be_keyword && is_inline_keyword(scanner, &line)) {
      return emit(lexer, valid, KEYWORD_START);
    }
    if (may_be_variable && is_interface_variable(scanner, &line)) {
      return emit(lexer, valid, INTERFACE_VARIABLE_START);
    }
    if (may_be_new && introduces(scanner, lexer, &line, valid)) return true;
    if (may_be_bound && is_bound(scanner, &line)) {
      return emit(lexer, valid, BOUND_START);
    }
    if (may_be_alias && is_alias(scanner, &line)) {
      return emit(lexer, valid, ALIAS_START);
    }
    if (may_be_local && is_local(scanner, &line, valid[IN_RECORD])) {
      return emit(lexer, valid, LOCAL_START);
    }
    return may_be_recursive && is_recursive(scanner, &line, valid[IN_RECORD]) &&
           emit(lexer, valid, RECURSIVE_START);
  }

  read_line(lexer, &line);
  if (is_separator) {
    if (!valid[IN_BRACKETS]) start_line(scanner, &line, column);
    return emit(lexer, valid, LEADING_COMMA);
  }

  enum TokenType keyword;
  bool is_keyword = keyword_of_line(&line, column, valid[IN_TYPE], &keyword);
  Ahead next;
  next.line.length = 0;
  Head head = is_keyword ? NOT_A_HEAD : read_head(lexer, &line, column, &next);
  Opening opening =
      !is_keyword && head == NOT_A_HEAD &&
              valid[column == 0 && valid[ITEM_START] ? ITEM_START : PATTERN_START]
          ? read_opening(lexer, &line, column, &next)
          : NO_PATTERN;
  /* All the names of a pattern have the scope of its first line. */
  bool is_kept = !valid[IN_BRACKETS] && start_line(scanner, &line, column);

  if (column > 0 && valid[LOCAL_START] && !valid[IN_RECORD] && !continues_if(&line) &&
      !defines_members(scanner)) {
    if (head != NOT_A_HEAD) follow_local(scanner, hash_name(&line), column);
    is_kept |= open_block(scanner, lexer, &next, column);
  }

  /* Column 0 opens an item, unless that has just been said. */
  if (column == 0 && valid[ITEM_START]) {
    scanner->definition_count = 0;
    unsigned end = word_end(&line, 0);
    scanner->has_members = is_the_word(&line, 0, end, "interface") ||
                           is_the_word(&line, 0, end, "instance");
    read_interface_variables(scanner, &line);
    if (is_keyword && (keyword == HEADER_START || keyword == PHANTOM_START)) {
      return emit(lexer, valid, keyword);
    }
    if (head == SIGNATURE_HEAD) return emit(lexer, valid, SIGNATURE_START);
    if (head == DEFINITION_HEAD) {
      open_definition(scanner, &line, 0, false);
      return emit(lexer, valid, DEFINITION_START);
    }
    if (opening == BINDING) scanner->binding_column = 0;
    return emit(lexer, valid,
                opening == NO_PATTERN ? ITEM_START
                : opening == EQUATION ? EQUATION_ITEM_START
                                      : PATTERN_ITEM_START);
  }

  if (is_keyword) return emit(lexer, valid, keyword);
  /* In a block in parentheses, that of a lambda, a definition ends the signature above. */
  if (column > 0 && head != NOT_A_HEAD && !valid[IN_RECORD] && !valid[IN_BRACKETS] &&
      emit(lexer, valid, ANNOTATION_END)) {
    return true;
  }
  if (is_inline_keyword(scanner, &line)) {
    return emit(lexer, valid, KEYWORD_START);
  }

  if (column > 0 && valid[NESTED_USE_START] && opens_use(&line)) {
    scanner->signature_indent = to_column(column);
    return emit(lexer, valid, NESTED_USE_START);
  }
  if (column > 0 && valid[NESTED_FIXITY_START] && opens_fixity(&line)) {
    return emit(lexer, valid, NESTED_FIXITY_START);
  }
  if (column > 0 && head == SIGNATURE_HEAD && valid[NESTED_SIGNATURE_START]) {
    scanner->signature_indent = to_column(column);
    return emit(lexer, valid, NESTED_SIGNATURE_START);
  }
  if (column > 0 && head == DEFINITION_HEAD &&
      valid[NESTED_DEFINITION_START] &&
      scanner->definition_count < MAX_DEFINITIONS) {
    open_definition(scanner, &line, column,
                    !defines_members(scanner) && !is_enclosing(scanner, hash_name(&line)));
    return emit(lexer, valid, NESTED_DEFINITION_START);
  }
  if (may_be_variable && is_interface_variable(scanner, &line)) {
    return emit(lexer, valid, INTERFACE_VARIABLE_START);
  }
  bool is_bound_name = may_be_bound && is_bound(scanner, &line);
  bool is_alias_name = may_be_alias && is_alias(scanner, &line);
  bool is_local_name = may_be_local && is_local(scanner, &line, valid[IN_RECORD]);
  bool is_recursion = may_be_recursive && is_recursive(scanner, &line, valid[IN_RECORD]);
  if (opening == EQUATION && valid[EQUATION_START]) {
    return emit(lexer, valid, EQUATION_START);
  }
  if ((opening == BRANCH || opening == BINDING) && valid[PATTERN_START]) {
    scanner->binding_column = opening == BINDING ? column : column + 1;
    return emit(lexer, valid, PATTERN_START);
  }
  if (is_bound_name) return emit(lexer, valid, BOUND_START);
  if (is_alias_name) return emit(lexer, valid, ALIAS_START);
  if (is_local_name) return emit(lexer, valid, LOCAL_START);
  if (is_recursion) return emit(lexer, valid, RECURSIVE_START);
  /* What decides this is the line alone: when an edit lets the parser reuse the pattern or
   * the type before the line, `valid` no longer tells that it could go on. */
  if (column > 0 && (is_kept || is_among(first, "$.\\")) &&
      emit(lexer, valid, LINE_START)) {
    return true;
  }
  return may_be_new && introduces(scanner, lexer, &line, valid);
}

void *tree_sitter_lamb_external_scanner_create(void) {
  return ts_calloc(1, sizeof(Scanner));
}

void tree_sitter_lamb_external_scanner_destroy(void *payload) {
  ts_free(payload);
}

unsigned tree_sitter_lamb_external_scanner_serialize(void *payload,
                                                     char *buffer) {
  const Scanner *scanner = payload;
  unsigned length = 0;
#define WRITE(from, size)                      \
  do {                                         \
    memcpy(buffer + length, from, size);       \
    length += (unsigned)(size);                \
  } while (0)
  WRITE(scanner, offsetof(Scanner, definitions));
  WRITE(scanner->definitions, scanner->definition_count * sizeof(Definition));
  WRITE(scanner->interface_variables,
        scanner->interface_variable_count * sizeof(uint32_t));
  WRITE(scanner->bindings, scanner->binding_count * sizeof(Binding));
  WRITE(scanner->blocks, scanner->block_count * sizeof(uint16_t));
#undef WRITE
  return length;
}

void tree_sitter_lamb_external_scanner_deserialize(void *payload,
                                                   const char *buffer,
                                                   unsigned length) {
  memset(payload, 0, sizeof(Scanner));
  if (length == 0) return;
  Scanner *scanner = payload;
#define READ(to, size)                         \
  do {                                         \
    memcpy(to, buffer, size);                  \
    buffer += (size);                          \
  } while (0)
  READ(scanner, offsetof(Scanner, definitions));
  READ(scanner->definitions, scanner->definition_count * sizeof(Definition));
  READ(scanner->interface_variables,
       scanner->interface_variable_count * sizeof(uint32_t));
  READ(scanner->bindings, scanner->binding_count * sizeof(Binding));
  READ(scanner->blocks, scanner->block_count * sizeof(uint16_t));
#undef READ
}

bool tree_sitter_lamb_external_scanner_scan(void *payload, TSLexer *lexer,
                                            const bool *valid_symbols) {
  return scan((Scanner *)payload, lexer, valid_symbols);
}
