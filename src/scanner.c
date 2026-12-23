/*
 * External scanner for Lamb. See grammar.js for how its tokens are used.
 *
 * All tokens but the parts of comments, string contents, the dots of qualified names and of
 * numbers, the positions of tuples, the `$` before a string and the `{` of a code
 * point are empty: the scanner reads ahead to the end of the line, then marks a position.
 *
 * Editors run it as WebAssembly, where few functions of the C library exist: keep
 * to `strlen`, `memcpy` and `memset`.
 */

#include "tree_sitter/alloc.h"
#include "tree_sitter/parser.h"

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
  NESTED_DEFINITION_START,
  NESTED_DEFINITION_END,
  RECURSIVE_START,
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

/* An interface with more variables than this has the first ones only. */
#define MAX_INTERFACE_VARIABLES 8

/* A definition being read. `indent` is 0 for a top-level one. */
typedef struct {
  uint32_t name_hash;
  uint16_t indent;
} Definition;

#include "doc_comment.h"

typedef struct {
  /* The enclosing definitions, outermost first. */
  Definition definitions[MAX_DEFINITIONS];
  uint16_t definition_count;
  /* The variables that the head of the interface being read introduces. */
  uint16_t interface_variable_count;
  uint32_t interface_variables[MAX_INTERFACE_VARIABLES];
  /* Indentation of the nested signature being read. */
  uint16_t signature_indent;
  /* Whether `handle` was read and its `with` was not. */
  bool in_handle;
  /* How many block comments enclose the part being read. */
  uint16_t comment_depth;
  /* Whether that part is against a code span or a directive: an `@` there is text. */
  bool is_after_name;
  DocComment doc;
} Scanner;

/* The rest of a line, ended by 0. Characters beyond ASCII are kept as they are. */
typedef struct {
  int32_t at[LINE_MAX_LENGTH + 1];
  unsigned length;
} Line;

typedef enum { NOT_A_HEAD, SIGNATURE_HEAD, DEFINITION_HEAD } Head;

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

/* What the operator at `i`, if it is `:` or `=`, makes of the line. */
static Head head_of_operator(const Line *line, unsigned i) {
  if (operator_end(line, i) != i + 1) return NOT_A_HEAD;
  if (line->at[i] == ':') return SIGNATURE_HEAD;
  if (line->at[i] == '=') return DEFINITION_HEAD;
  return NOT_A_HEAD;
}

/*
 * A line is a head when it opens with a name, then holds parameters or patterns
 * and a `:` or `=`, with no other operator outside brackets; or when it opens
 * with an operator and then has the `:` or `=` at once.
 */
static Head head_of_line(const Line *line) {
  static const char *const KEYWORDS[] = {
      "if",       "then",   "else",   "when",    "is",     "as",
      "type",     "interface", "instance", "infix", "infixl", "infixr",
      "postfix",  "module", "use",    "use!",    "expect", "dbg",
      "crash!!",  "forall",
  };

  if (is_symbol(line->at[0])) {
    unsigned end = operator_end(line, 0);
    if (end == 1 && is_among(line->at[0], "=:|")) return NOT_A_HEAD;
    return head_of_operator(line, skip_spaces(line, end));
  }

  if (!is_lower(line->at[0])) return NOT_A_HEAD;

  unsigned i = word_end(line, 0);
  for (unsigned k = 0; k < sizeof KEYWORDS / sizeof *KEYWORDS; k++) {
    if (is_the_word(line, 0, i, KEYWORDS[k])) return NOT_A_HEAD;
  }

  int depth = 0;
  while (line->at[i]) {
    int32_t c = line->at[i];
    if (c == '"' || is_comment(line, i)) return NOT_A_HEAD;

    if (c == '\'' && line->at[i + 1]) {
      /* A character literal: its content is neither bracket nor operator. */
      i += line->at[i + 1] == '\\' ? 3 : 2;
      while (line->at[i] && line->at[i] != '\'') i++;
      if (line->at[i]) i++;
    } else if (is_word(c)) {
      i = word_end(line, i);
    } else if (c == '(' || c == '[' || c == '{') {
      depth++;
      i++;
    } else if (c == ')' || c == ']' || c == '}') {
      if (--depth < 0) return NOT_A_HEAD;
      i++;
    } else if (is_symbol(c)) {
      if (depth == 0) return head_of_operator(line, i);
      i = operator_end(line, i);
    } else {
      i++;
    }
  }

  return NOT_A_HEAD;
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

static void open_definition(Scanner *scanner, const Line *line,
                            uint32_t indent) {
  Definition *definition = &scanner->definitions[scanner->definition_count++];
  definition->name_hash = hash_name(line);
  definition->indent = indent > UINT16_MAX ? UINT16_MAX : (uint16_t)indent;
}

/* The innermost definition, if it is a nested one. */
static const Definition *nested_definition(const Scanner *scanner) {
  if (scanner->definition_count == 0) return NULL;
  const Definition *last =
      &scanner->definitions[scanner->definition_count - 1];
  return last->indent > 0 ? last : NULL;
}

/* Whether the name that opens `line` is that of an enclosing definition. */
static bool is_recursive(const Scanner *scanner, const Line *line) {
  if (!is_lower(line->at[0]) && !is_symbol(line->at[0])) return false;

  unsigned end = name_end(line);
  if (is_symbol(line->at[0])) {
    /* `?hole`, `.field` and `$"` are no operators. */
    int32_t last = line->at[end - 1], next = line->at[end];
    if ((last == '?' || last == '.') && is_word(next)) return false;
    if (last == '$' && next == '"') return false;
  } else if (head_of_operator(line, skip_spaces(line, end)) != NOT_A_HEAD) {
    return false; /* The label of a record field. */
  }

  uint32_t hash = hash_name(line);
  for (unsigned i = 0; i < scanner->definition_count; i++) {
    if (scanner->definitions[i].name_hash == hash) return true;
  }
  return false;
}

/* The keyword the first word of a line is because of its position, if any. */
static bool keyword_of_line(const Line *line, unsigned column,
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
  if (is_the_word(line, 0, end, "derive") && c == '(') {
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
    } else if (valid[UNCLOSED] && column == 0 && !is_among(first, ")]}")) {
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

  /* The point of `.5`. */
  if (first == '.' && valid[LEADING_POINT] && !is_closing) {
    advance(lexer);
    if (is_digit(lexer->lookahead)) {
      lexer->mark_end(lexer);
      return emit(lexer, valid, LEADING_POINT);
    }
    line.at[line.length++] = first;
  }

  /* The `$` of `$"`, which is no operator. */
  if (first == '$' && valid[TEMPLATE_MARK] && !is_closing) {
    advance(lexer);
    if (lexer->lookahead == '"') {
      lexer->mark_end(lexer);
      return emit(lexer, valid, TEMPLATE_MARK);
    }
    line.at[line.length++] = first;
  }

  if (is_recovering) return false;

  if (is_closing) {
    if (closing == NESTED_DEFINITION_END) scanner->definition_count--;
    return emit(lexer, valid, closing);
  }

  bool may_be_recursive = valid[RECURSIVE_START] &&
                          scanner->definition_count > 0 &&
                          (is_lower(first) || is_symbol(first));
  bool may_be_variable = valid[INTERFACE_VARIABLE_START] &&
                         scanner->interface_variable_count > 0 &&
                         is_lower(first);

  if (!is_line_start) {
    bool may_be_keyword = valid[KEYWORD_START] && is_among(first, "phw");
    if (!may_be_recursive && !may_be_variable && !may_be_keyword) return false;

    read_line(lexer, &line);
    if (may_be_keyword && is_inline_keyword(scanner, &line)) {
      return emit(lexer, valid, KEYWORD_START);
    }
    if (may_be_variable && is_interface_variable(scanner, &line)) {
      return emit(lexer, valid, INTERFACE_VARIABLE_START);
    }
    return may_be_recursive && is_recursive(scanner, &line) &&
           emit(lexer, valid, RECURSIVE_START);
  }

  read_line(lexer, &line);

  enum TokenType keyword;
  bool is_keyword = keyword_of_line(&line, column, &keyword);
  Head head = is_keyword ? NOT_A_HEAD : head_of_line(&line);

  /* Column 0 opens an item, unless that has just been said. */
  if (column == 0 && valid[ITEM_START]) {
    scanner->definition_count = 0;
    read_interface_variables(scanner, &line);
    if (is_keyword && (keyword == HEADER_START || keyword == PHANTOM_START)) {
      return emit(lexer, valid, keyword);
    }
    if (head == DEFINITION_HEAD) open_definition(scanner, &line, 0);
    return emit(lexer, valid,
                head == SIGNATURE_HEAD    ? SIGNATURE_START
                : head == DEFINITION_HEAD ? DEFINITION_START
                                          : ITEM_START);
  }

  if (is_keyword) return emit(lexer, valid, keyword);
  if (is_inline_keyword(scanner, &line)) {
    return emit(lexer, valid, KEYWORD_START);
  }

  if (column > 0 && head == SIGNATURE_HEAD && valid[NESTED_SIGNATURE_START]) {
    scanner->signature_indent = column > UINT16_MAX ? UINT16_MAX : column;
    return emit(lexer, valid, NESTED_SIGNATURE_START);
  }
  if (column > 0 && head == DEFINITION_HEAD &&
      valid[NESTED_DEFINITION_START] &&
      scanner->definition_count < MAX_DEFINITIONS) {
    open_definition(scanner, &line, column);
    return emit(lexer, valid, NESTED_DEFINITION_START);
  }
  if (may_be_variable && is_interface_variable(scanner, &line)) {
    return emit(lexer, valid, INTERFACE_VARIABLE_START);
  }
  return may_be_recursive && is_recursive(scanner, &line) &&
         emit(lexer, valid, RECURSIVE_START);
}

void *tree_sitter_lamb_external_scanner_create(void) {
  return ts_calloc(1, sizeof(Scanner));
}

void tree_sitter_lamb_external_scanner_destroy(void *payload) {
  ts_free(payload);
}

unsigned tree_sitter_lamb_external_scanner_serialize(void *payload,
                                                     char *buffer) {
  memcpy(buffer, payload, sizeof(Scanner));
  return sizeof(Scanner);
}

void tree_sitter_lamb_external_scanner_deserialize(void *payload,
                                                   const char *buffer,
                                                   unsigned length) {
  memset(payload, 0, sizeof(Scanner));
  if (length == sizeof(Scanner)) memcpy(payload, buffer, length);
}

bool tree_sitter_lamb_external_scanner_scan(void *payload, TSLexer *lexer,
                                            const bool *valid_symbols) {
  return scan((Scanner *)payload, lexer, valid_symbols);
}
