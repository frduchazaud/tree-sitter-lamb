/*
 * External scanner for Lamb. See grammar.js for how its tokens are used.
 *
 * All tokens but comments, string contents and the dot of a qualified name are
 * empty: the scanner reads ahead to the end of the line, then marks a position.
 *
 * Editors run it as WebAssembly, where few functions of the C library exist: keep
 * to `strlen`, `memcpy` and `memset`.
 */

#include "tree_sitter/alloc.h"
#include "tree_sitter/parser.h"

#include <string.h>

enum TokenType {
  BLOCK_COMMENT,
  BLOCK_DOC_COMMENT,
  ITEM_START,
  SIGNATURE_START,
  DEFINITION_START,
  HEADER_START,
  PHANTOM_START,
  NESTED_SIGNATURE_START,
  NESTED_SIGNATURE_END,
  NESTED_DEFINITION_START,
  KEYWORD_START,
  DEPRECATED_START,
  QUALIFIER_DOT,
  LINE_CONTENT,
  BLOCK_CONTENT,
  LINE_TEMPLATE_CONTENT,
  BLOCK_TEMPLATE_CONTENT,
  UNCLOSED,
  ERROR_RECOVERY,
};

/* What is read of a line; a head longer than this is not recognised. */
#define LINE_MAX_LENGTH 512

typedef struct {
  /* Indentation of the nested signature being read. */
  uint16_t signature_indent;
  /* Whether `handle` was read and its `with` was not. */
  bool in_handle;
} Scanner;

/* The rest of a line, ended by 0. Characters beyond ASCII are kept as they are. */
typedef struct {
  int32_t at[LINE_MAX_LENGTH + 1];
  unsigned length;
} Line;

typedef enum { NOT_A_HEAD, SIGNATURE_HEAD, DEFINITION_HEAD } Head;

static bool is_lower(int32_t c) { return c >= 'a' && c <= 'z'; }
static bool is_upper(int32_t c) { return c >= 'A' && c <= 'Z'; }
static bool is_word(int32_t c) {
  return is_lower(c) || is_upper(c) || (c >= '0' && c <= '9') || c == '_';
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
  return c == 0x2200 /* ∀ */ || c == 0x2192 /* → */ ||
         is_among(c, "!$%^&*+<>~\\/|=?#:.@-");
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
      "crash!!",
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
    bool is_law = c == '"' || c == 0x2200;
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
static bool scan_content(TSLexer *lexer, bool is_block, bool is_template) {
  bool has_content = false;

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

/* A block comment whose `{` is read. They nest. */
static void scan_block_comment(TSLexer *lexer) {
  unsigned depth = 1;
  advance(lexer);
  lexer->result_symbol = BLOCK_COMMENT;

  if (lexer->lookahead == '|') {
    lexer->result_symbol = BLOCK_DOC_COMMENT;
  } else if (lexer->lookahead == '-') {
    advance(lexer);
    if (lexer->lookahead == '-') {
      lexer->result_symbol = BLOCK_DOC_COMMENT;
    } else if (lexer->lookahead == '}') {
      advance(lexer);
      depth = 0;
    }
  }

  while (depth > 0 && !lexer->eof(lexer)) {
    int32_t c = lexer->lookahead;
    advance(lexer);

    if (c == '{' && lexer->lookahead == '-') {
      advance(lexer);
      depth++;
    } else if (c == '-' && lexer->lookahead == '}') {
      advance(lexer);
      depth--;
    }
  }

  lexer->mark_end(lexer);
}

static bool emit(TSLexer *lexer, const bool *valid, enum TokenType token) {
  lexer->result_symbol = token;
  return valid[token];
}

static bool scan(Scanner *scanner, TSLexer *lexer, const bool *valid) {
  bool is_recovering = valid[ERROR_RECOVERY];

  if (!is_recovering) {
    for (int token = LINE_CONTENT; token <= BLOCK_TEMPLATE_CONTENT; token++) {
      if (valid[token]) {
        bool is_block =
            token == BLOCK_CONTENT || token == BLOCK_TEMPLATE_CONTENT;
        lexer->result_symbol = token;
        if (scan_content(lexer, is_block, token >= LINE_TEMPLATE_CONTENT)) {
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
  }

  /* Where a signature ends: before the space, so that what follows still sees
   * that it starts a line. */
  lexer->mark_end(lexer);

  bool is_line_start = false;
  while (is_space(lexer->lookahead)) {
    if (lexer->lookahead == '\n') is_line_start = true;
    lexer->advance(lexer, true);
  }

  if (lexer->eof(lexer)) {
    return !is_recovering && (emit(lexer, valid, NESTED_SIGNATURE_END) ||
                              emit(lexer, valid, UNCLOSED));
  }

  int32_t first = lexer->lookahead;
  uint32_t column = 1;
  /* `law` and `derive` may follow the empty token that opens an item. The column
   * is not asked for each token, as it costs a walk over the line. */
  if (is_line_start || valid[ITEM_START] || first == 'l' || first == 'd') {
    column = lexer->get_column(lexer);
    if (column == 0) is_line_start = true;
  }

  if (!is_recovering && is_line_start && valid[NESTED_SIGNATURE_END] &&
      column <= scanner->signature_indent) {
    return emit(lexer, valid, NESTED_SIGNATURE_END);
  }

  lexer->mark_end(lexer);

  Line line;
  line.length = 0;

  if (first == '{') {
    advance(lexer);
    if (lexer->lookahead == '-') {
      scan_block_comment(lexer);
      return true;
    }
    line.at[line.length++] = first;
  }

  if (is_recovering) return false;

  if (!is_line_start) {
    if (!valid[KEYWORD_START] || (first != 'p' && first != 'h' && first != 'w')) {
      return false;
    }
    read_line(lexer, &line);
    return is_inline_keyword(scanner, &line) &&
           emit(lexer, valid, KEYWORD_START);
  }

  read_line(lexer, &line);
  if (is_comment(&line, 0)) return false;

  /* A bracket left open ends before the next item, so as not to hide it. */
  if (valid[UNCLOSED] && column == 0 && first != ')' && first != ']' &&
      first != '}') {
    return emit(lexer, valid, UNCLOSED);
  }

  enum TokenType keyword;
  bool is_keyword = keyword_of_line(&line, column, &keyword);
  Head head = is_keyword ? NOT_A_HEAD : head_of_line(&line);

  /* Column 0 opens an item, unless that has just been said. */
  if (column == 0 && valid[ITEM_START]) {
    if (is_keyword && (keyword == HEADER_START || keyword == PHANTOM_START)) {
      return emit(lexer, valid, keyword);
    }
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
  if (column > 0 && head == DEFINITION_HEAD) {
    return emit(lexer, valid, NESTED_DEFINITION_START);
  }
  return false;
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
