/*
 * The Markdown of a doc comment: titles, lists, tables, links, emphasis, and the code it
 * quotes. Part of scanner.c, which includes it after `enum TokenType`.
 *
 * `editors/claude-lamb/hooks/markdown.ts`, in the repository of Lamb, does the same work
 * for Claude Code. The two must agree on every text, valid or not: change them together.
 *
 * The scanner cannot go back, only end a token before what it has read ahead. So a token
 * ends where a mark such as `*` starts, and the next one says what the mark is.
 */

#ifndef LAMB_DOC_COMMENT_H_
#define LAMB_DOC_COMMENT_H_

/* The marks that are open. A title looks like both of the last two. */
enum DocMark { EMPHASIS = 1, STRONG = 2, UNDERLINE = 4, TITLE = STRONG | UNDERLINE };

/* What comes next. */
enum DocPlace {
  AT_MARGIN, /* In a code block: the start of a line. */
  AT_LINE,   /* After the margin. */
  IN_LINE,
  AFTER_ESCAPE, /* After a `\`: the next character is text. */
  IN_CODE, /* After the backquotes that open a code span. */
  AT_CODE_END,
  IN_LINK, /* After the `[` of a link. */
  AT_LINK_END,
  AT_FENCE_NAME, /* After the backquotes that open a code block. */
};

enum DocTable { NO_TABLE, TABLE_HEADER, TABLE_BODY };

enum CharClass { SPACE, WORD, SIGN, BACKQUOTE };

typedef struct {
  bool is_block;
  /* How many block comments enclose what comes next. */
  uint16_t depth;
  /* The column of the `{` of a block. */
  uint16_t column;
  /* How many spaces of the line are not indentation. */
  uint16_t margin;
  uint8_t place;
  uint8_t marks;
  bool is_title;
  bool is_in_list;
  /* In the braces that follow a directive, up to the first `}` or empty line. */
  bool is_in_record;
  uint8_t table;
  /* The class of the last character. */
  uint8_t last;
  /* How many backquotes open the code span. */
  uint16_t quotes;
  /* How many backquotes open the code block, or 0 outside. */
  uint16_t fence;
  uint16_t fence_indent;
  bool is_lamb;
  /* Whether a line of the comment follows the line being read, in a code block. */
  bool has_next_line;
} DocComment;

/* Reads ahead. `depth` is for the last character read, not for the end of the token. */
typedef struct {
  TSLexer *lexer;
  DocComment *doc;
  uint16_t depth;
  /* Whether the `-` of the `-}` that closes the comment is read. */
  bool has_ended;
} Reader;

static void open_doc(DocComment *doc, bool is_block, uint32_t column) {
  memset(doc, 0, sizeof(DocComment));
  doc->is_block = is_block;
  doc->depth = 1;
  doc->column = column > UINT16_MAX ? UINT16_MAX : column;
  doc->margin = 1;
  doc->place = AT_LINE;
}

/* The next character, or 0 at the end of the comment or of the file. */
static int32_t peek(const Reader *r) {
  return r->has_ended || r->lexer->eof(r->lexer) ? 0 : r->lexer->lookahead;
}

/* Reads a character, or the two of a `{-` or of a nested `-}`. */
static void read_char(Reader *r) {
  TSLexer *lexer = r->lexer;
  int32_t c = lexer->lookahead;
  lexer->advance(lexer, false);
  if (!r->doc->is_block) return;
  if (c == '{' && lexer->lookahead == '-') {
    lexer->advance(lexer, false);
    r->depth++;
  } else if (c == '-' && lexer->lookahead == '}') {
    if (r->depth == 1) {
      r->has_ended = true;
    } else {
      lexer->advance(lexer, false);
      r->depth--;
    }
  }
}

/* Ends the token after what is read. */
static void end_token(Reader *r) {
  r->lexer->mark_end(r->lexer);
  r->doc->depth = r->depth;
}

static unsigned read_run(Reader *r, int32_t c) {
  unsigned length = 0;
  for (; peek(r) == c; length++) read_char(r);
  return length;
}

static bool is_line_end(const Reader *r) {
  return peek(r) == 0 || peek(r) == '\n';
}

static bool is_ascii_digit(int32_t c) { return c >= '0' && c <= '9'; }

static bool is_ascii_letter(int32_t c) {
  return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
}

static bool is_one_of(int32_t c, const char *chars) {
  for (; *chars; chars++) {
    if (c == *chars) return true;
  }
  return false;
}

static uint8_t class_of(int32_t c) {
  if (c == 0 || c == '\n' || c == ' ' || c == '\t') return SPACE;
  if (c == '`') return BACKQUOTE;
  return is_ascii_letter(c) || is_ascii_digit(c) || c == '_' ||
                 (c >= 0xC0 && c < 0x2000)
             ? WORD
             : SIGN;
}

/* What a `\` before it makes text. */
static bool is_escapable(int32_t c) { return is_one_of(c, "*_`[|\\#"); }

/* Text with the look of the marks that are open. */
static enum TokenType text_token(const DocComment *doc) {
  return DOC_TEXT + (doc->marks | (doc->is_title ? TITLE : 0));
}

/* Reads what stands before the text of a line, `---`, if the line is in the comment. */
static bool read_margin(Reader *r) {
  if (r->doc->is_block) return true;
  while (peek(r) == ' ' || peek(r) == '\t') read_char(r);
  for (int i = 0; i < 3; i++) {
    if (peek(r) != '-') return false;
    read_char(r);
  }
  return true;
}

/* From a newline to after the margin of the next line, if it is in the comment. */
static bool read_newline(Reader *r) {
  read_char(r);
  return read_margin(r);
}

/* In a code block: notes whether the line that ends here has a next one. */
static void note_next_line(Reader *r) {
  if (peek(r) == '\n') r->doc->has_next_line = read_newline(r);
}

/* What a run of `*` or `_` opens or closes, or 0. */
static uint8_t mark_of(int32_t c, unsigned length) {
  if (c == '_') return length == 1 ? UNDERLINE : 0;
  return length <= 3 ? length : 0;
}

/* After a newline and spaces: whether the line goes on with the paragraph before it. What
 * is read of it is left in `run` for a `*`, and in `last` for the rest. */
static bool goes_on(Reader *r, unsigned *run, uint8_t *last) {
  int32_t c = peek(r);
  if (is_line_end(r) || c == '#' || c == '|') return false;
  if (c == '-' || c == '+') {
    read_char(r);
    *last = SIGN;
    return peek(r) != ' ';
  }
  if (c == '*') {
    *run = read_run(r, c);
    return *run > 1 || peek(r) != ' ';
  }
  if (is_ascii_digit(c)) {
    while (is_ascii_digit(peek(r))) read_char(r);
    *last = WORD;
    return peek(r) != '.';
  }
  return true;
}

/* Reads up to the backquotes that close a code span, on the same line. */
static bool reads_code_end(Reader *r, unsigned length) {
  while (!is_line_end(r)) {
    if (peek(r) != '`') {
      read_char(r);
    } else if (read_run(r, '`') == length) {
      return true;
    }
  }
  return false;
}

/* Whether what has just been opened, `mark`, closes in its cell or paragraph, and before
 * what is already open does. */
static bool closes(Reader *r, uint8_t mark) {
  const DocComment *doc = r->doc;
  uint8_t last = SIGN, inner = 0;
  bool is_line_start = false;

  for (;;) {
    int32_t c = peek(r);
    unsigned run = 0;

    if (is_line_end(r)) {
      if (c == 0 || doc->is_title || doc->table != NO_TABLE || !read_newline(r)) {
        return false;
      }
      read_run(r, ' ');
      last = SPACE;
      if (!goes_on(r, &run, &last)) return false;
      is_line_start = true;
      c = run ? '*' : peek(r);
      if (is_line_end(r) && !run) continue;
    }

    if (c == '\\') {
      read_char(r);
      if (is_escapable(peek(r))) read_char(r);
      last = SIGN;
    } else if (c == '`') {
      run = read_run(r, c);
      if ((is_line_start && last == SPACE && run >= 3) || !reads_code_end(r, run)) {
        return false;
      }
      last = BACKQUOTE;
    } else if (c == '*' || c == '_') {
      if (!run) run = read_run(r, c);
      uint8_t found = mark_of(c, run);
      uint8_t next = class_of(peek(r));

      if (found && last != SPACE && next != WORD) {
        uint8_t all = (mark | doc->marks | inner) & (EMPHASIS | STRONG);
        if (found == mark || (found == 3 && all == 3 && mark != UNDERLINE)) {
          return true;
        }
        if ((inner & found) == found) {
          inner &= ~found;
          found = 0;
        } else if (doc->marks & found) {
          return false;
        }
      }
      if (found && last != WORD && next != SPACE) inner |= found;
      last = SIGN;
    } else if (c == '|' && doc->table != NO_TABLE) {
      return false;
    } else {
      read_char(r);
      last = class_of(c);
    }
    is_line_start = false;
  }
}

/* A run of `*` or `_`: a mark, text, or the bullet of a list. */
static enum TokenType scan_run(Reader *r, int32_t c, bool may_be_bullet) {
  DocComment *doc = r->doc;
  unsigned length = read_run(r, c);
  uint8_t mark = mark_of(c, length);
  uint8_t last = doc->last, next = class_of(peek(r));
  enum TokenType token = text_token(doc);
  end_token(r);

  if (may_be_bullet && c == '*' && length == 1 && peek(r) == ' ') {
    doc->is_in_list = true;
    doc->marks = 0;
    doc->last = SPACE;
    return LIST_MARKER;
  }

  /* `*` and `**` recede. `_` is all that shows an underlined text: it does not. */
  doc->last = SIGN;
  if (mark && last != SPACE && next != WORD && (doc->marks & mark) == mark) {
    doc->marks &= ~mark;
    return mark == UNDERLINE ? token : DOC_MARK;
  }
  if (mark && last != WORD && next != SPACE && !(doc->marks & mark) &&
      closes(r, mark)) {
    doc->marks |= mark;
    return mark == UNDERLINE ? text_token(doc) : DOC_MARK;
  }
  return token;
}

/* Backquotes: they open a code span, a code block, or nothing. */
static enum TokenType scan_backquotes(Reader *r, bool is_line_start,
                                      unsigned indent) {
  static const char lamb[] = "lamb";
  DocComment *doc = r->doc;
  unsigned length = read_run(r, '`'), matched = 0;
  bool is_lamb = true, is_over = false;
  end_token(r);
  doc->last = BACKQUOTE;

  while (!is_line_end(r) && peek(r) != '`') {
    int32_t c = peek(r);
    read_char(r);
    if (r->has_ended) break;
    if (c == ' ') {
      is_over = matched > 0;
    } else if (!is_over && matched < 4 && c == lamb[matched]) {
      matched++;
    } else {
      is_lamb = false;
    }
  }

  if (is_line_start && length >= 3 && is_line_end(r)) {
    doc->fence = length;
    doc->fence_indent = indent;
    doc->is_lamb = is_lamb && (matched == 0 || matched == 4);
    doc->marks = 0;
    doc->place = AT_FENCE_NAME;
    doc->has_next_line = false;
    note_next_line(r);
    return FENCE_START;
  }
  if (reads_code_end(r, length)) {
    doc->quotes = length;
    doc->place = IN_CODE;
    return DOC_MARK;
  }
  return text_token(doc);
}

/* `[text](target)`, whose `[` comes next, or text. */
static enum TokenType scan_link(Reader *r) {
  read_char(r);
  end_token(r);
  r->doc->last = SIGN;

  bool has_text = false, has_target = false;
  while (!is_line_end(r) && !is_one_of(peek(r), "]|")) {
    read_char(r);
    has_text = true;
  }
  if (!has_text || peek(r) != ']') return text_token(r->doc);
  read_char(r);
  if (peek(r) != '(') return text_token(r->doc);
  read_char(r);
  while (!is_line_end(r) && !is_one_of(peek(r), "()| \t")) {
    read_char(r);
    has_target = true;
  }
  if (!has_target || peek(r) != ')') return text_token(r->doc);

  r->doc->place = IN_LINK;
  return DOC_MARK;
}

/* `http://…` or `https://…`, or as much text as it takes to know that it is not. */
static enum TokenType scan_url(Reader *r) {
  int32_t c = 0;
  for (const char *next = "http"; *next; next++) {
    if (peek(r) != *next) break;
    c = *next;
    read_char(r);
    if (next[1]) continue;
    if (peek(r) == 's') read_char(r), c = 's';
    for (next = "://"; *next && peek(r) == *next; next++) read_char(r), c = *next;
    if (*next || !(is_ascii_letter(peek(r)) || is_ascii_digit(peek(r)))) break;

    /* The punctuation that ends it is that of the sentence. */
    while (!is_line_end(r) && !is_one_of(peek(r), " \t<>()[]`*|\"")) {
      c = peek(r);
      read_char(r);
      if (!r->has_ended && !is_one_of(c, "'.,;:!?_")) end_token(r);
    }
    r->doc->last = WORD;
    return LINK_TEXT;
  }
  end_token(r);
  r->doc->last = class_of(c);
  return text_token(r->doc);
}

static enum TokenType scan_directive(Reader *r) {
  read_char(r);
  end_token(r);
  r->doc->last = SIGN;
  if (!is_ascii_letter(peek(r))) return text_token(r->doc);
  while (is_ascii_letter(peek(r))) read_char(r);
  end_token(r);
  r->doc->last = WORD;

  r->doc->is_in_record = false;
  read_run(r, ' ');
  if (peek(r) == '{') {
    read_char(r);
    r->doc->is_in_record = r->depth == r->doc->depth && peek(r) != '-';
  }
  return DIRECTIVE;
}

/* A word in the record of a directive: the name of a field if `=` follows, or text. */
static enum TokenType scan_word(Reader *r) {
  while (is_ascii_letter(peek(r)) || is_ascii_digit(peek(r)) || peek(r) == '_') {
    read_char(r);
  }
  end_token(r);
  r->doc->last = WORD;

  read_run(r, ' ');
  if (peek(r) != '=') return text_token(r->doc);
  read_char(r);
  return peek(r) == '=' ? text_token(r->doc) : DOC_FIELD;
}

/* Whether the rest of the line, after its first `|`, is the header of a table: the rule
 * `| --- | --- |` is under it. */
static bool is_table_header(Reader *r) {
  while (!is_line_end(r)) read_char(r);
  if (peek(r) != '\n' || !read_newline(r)) return false;
  read_run(r, ' ');
  if (peek(r) != '|') return false;

  bool has_dash = false;
  while (is_one_of(peek(r), " |:-") && peek(r)) {
    bool is_dash = peek(r) == '-';
    read_char(r);
    has_dash |= is_dash && !r->has_ended;
  }
  return has_dash && is_line_end(r);
}

/* What opens a line, after its margin. False if this is only text, which `has_text` says
 * if there is some. */
static bool scan_line_start(Reader *r, enum TokenType *token, bool *has_text) {
  DocComment *doc = r->doc;
  unsigned spaces = read_run(r, ' ');
  unsigned indent = spaces > doc->margin ? spaces - doc->margin : 0;
  bool was_in_list = doc->is_in_list;
  bool may_open = indent <= 3 || was_in_list;
  uint8_t table = doc->table;
  int32_t c = peek(r);

  end_token(r);
  *has_text = spaces > 0;
  doc->last = SPACE;
  doc->table = NO_TABLE;
  if (is_line_end(r)) {
    doc->marks = 0;
    doc->is_in_record = false;
    return false;
  }
  if (c == '-' && doc->is_block) {
    read_char(r);
    if (r->has_ended) return false;
    if (r->depth < doc->depth) doc->is_in_record = false;
  }
  if (indent == 0) doc->is_in_list = false;

  if (c == '`') {
    *token = scan_backquotes(r, true, indent);
    return true;
  }
  if (c == '*') {
    *token = scan_run(r, c, may_open);
    return true;
  }
  if (c == '|') {
    read_char(r);
    end_token(r);
    *token = DOC_MARK;
    if (table == TABLE_HEADER) {
      while (!is_line_end(r)) {
        read_char(r);
        if (!r->has_ended) end_token(r);
      }
      doc->table = TABLE_BODY;
    } else if (table == TABLE_BODY) {
      doc->table = TABLE_BODY;
      doc->marks = 0;
    } else if (is_table_header(r)) {
      doc->table = TABLE_HEADER;
      doc->is_title = true;
      doc->marks = 0;
    } else {
      doc->last = SIGN;
      *token = text_token(doc);
    }
    return true;
  }

  *has_text = true;
  if (c == '#') {
    unsigned length = read_run(r, c);
    doc->last = SIGN;
    if (length > 6 || indent > 3 || peek(r) != ' ') return false;
    doc->is_title = true;
    doc->is_in_list = false;
    *token = DOC_MARK;
  } else if (c == '-' || c == '+') {
    if (c == '+' || !doc->is_block) read_char(r);
    doc->last = SIGN;
    if (!may_open || peek(r) != ' ') return false;
    doc->is_in_list = true;
    *token = LIST_MARKER;
  } else if (is_ascii_digit(c)) {
    bool has_point = false;
    while (is_ascii_digit(peek(r)) || (peek(r) == '.' && c != '.')) {
      c = peek(r);
      has_point |= c == '.';
      read_char(r);
    }
    doc->last = class_of(c);
    if (!has_point || !(c == '.' ? may_open : was_in_list) || peek(r) != ' ') {
      return false;
    }
    doc->is_in_list = true;
    *token = LIST_MARKER;
  } else {
    *has_text = spaces > 0;
    return false;
  }

  end_token(r);
  doc->last = SPACE;
  doc->marks = 0;
  return true;
}

/* A part of a line that is not in a code block. */
static enum TokenType scan_text(Reader *r) {
  DocComment *doc = r->doc;
  TSLexer *lexer = r->lexer;
  bool has_text = false;

  if (doc->place == AT_LINE) {
    enum TokenType token;
    doc->place = IN_LINE;
    if (scan_line_start(r, &token, &has_text)) return token;
  } else if (doc->place == AFTER_ESCAPE) {
    doc->place = IN_LINE;
    read_char(r);
    has_text = true;
  }

  for (;;) {
    if (r->has_ended) {
      if (has_text) return text_token(doc);
      lexer->advance(lexer, false);
      lexer->mark_end(lexer);
      return DOC_COMMENT_END;
    }

    end_token(r);
    int32_t c = peek(r);
    bool is_word = doc->is_in_record && c >= 'a' && c <= 'z' && doc->last != WORD;
    bool is_mark = is_word || is_one_of(c, "`*_[") || (c == '|' && doc->table != NO_TABLE) ||
                   (c == 'h' && doc->last != WORD) ||
                   (c == '@' && doc->last != WORD && doc->last != BACKQUOTE);

    if (has_text && (is_line_end(r) || is_mark)) return text_token(doc);

    if (c == '\n') {
      if (!read_newline(r)) return DOC_COMMENT_END;
      end_token(r);
      if (doc->is_title || doc->table != NO_TABLE) doc->marks = 0;
      doc->is_title = false;
      doc->margin = doc->is_block ? doc->column : 1;
      doc->place = AT_LINE;
      return DOC_MARGIN;
    }
    if (c == 0) return DOC_COMMENT_END;
    if (is_word) return scan_word(r);
    if (is_mark) {
      switch (c) {
        case '`': return scan_backquotes(r, false, 0);
        case '[': return scan_link(r);
        case 'h': return scan_url(r);
        case '@': return scan_directive(r);
        case '|':
          read_char(r);
          end_token(r);
          doc->marks = 0;
          doc->last = SPACE;
          return DOC_MARK;
        default: return scan_run(r, c, false);
      }
    }

    read_char(r);
    if (r->has_ended) continue;
    if (c == '}' || r->depth < doc->depth) doc->is_in_record = false;
    if (c == '\\' && is_escapable(peek(r))) {
      if (has_text) return text_token(doc);
      end_token(r);
      doc->last = SIGN;
      doc->place = AFTER_ESCAPE;
      return DOC_MARK;
    }
    doc->last = class_of(c);
    has_text = true;
  }
}

/* A part of a code span: its text, up to its end or to the `\` of a `\|` in a table; or
 * this `\`. */
static enum TokenType scan_code(Reader *r) {
  DocComment *doc = r->doc;
  bool has_text = false;

  for (;; has_text = true) {
    end_token(r);
    int32_t c = peek(r);
    if (c == '`') {
      if (read_run(r, '`') == doc->quotes) break;
    } else if (is_line_end(r)) {
      break;
    } else {
      read_char(r);
      if (c == '\\' && peek(r) == '|' && doc->table != NO_TABLE) {
        if (has_text) return CODE_TEXT;
        end_token(r);
        return ESCAPE;
      }
    }
  }

  doc->place = AT_CODE_END;
  return CODE_TEXT;
}

/* A part of a code block. Its lines hold the newline that ends them, and the one that
 * ends its first fence. */
static enum TokenType scan_code_block(Reader *r) {
  DocComment *doc = r->doc;
  enum TokenType code = doc->is_lamb ? CODE_LINE : FOREIGN_CODE;
  bool has_code = false;

  if (doc->place == AT_FENCE_NAME) {
    doc->place = IN_LINE;
    while (!is_line_end(r)) {
      read_char(r);
      if (r->has_ended) break;
      end_token(r);
      has_code = true;
    }
    if (has_code) return DOC_MARK;
  }

  if (doc->place == AT_MARGIN) {
    doc->place = AT_LINE;
    doc->margin = doc->is_block ? doc->column : 1;
    if (!doc->is_block) {
      read_margin(r);
      end_token(r);
      note_next_line(r);
      return DOC_MARGIN;
    }
  }

  if (doc->place == AT_LINE) {
    unsigned wanted = doc->margin + doc->fence_indent, spaces = 0;
    doc->place = IN_LINE;
    for (; spaces < wanted && peek(r) == ' '; spaces++) read_char(r);
    end_token(r);
    has_code = read_run(r, ' ') > 0;

    unsigned length = read_run(r, '`');
    if (length >= doc->fence) {
      end_token(r);
      doc->fence = 0;
      doc->last = SPACE;
      return FENCE_END;
    }
    if (spaces > 0) {
      note_next_line(r);
      return DOC_MARGIN;
    }
    has_code |= length > 0;
  }

  for (;;) {
    if (r->has_ended) break;
    end_token(r);
    if (is_line_end(r)) break;
    read_char(r);
    if (!r->has_ended) has_code = true;
  }
  if (has_code) {
    note_next_line(r);
    return code;
  }
  if (peek(r) == '\n' && doc->has_next_line) {
    read_char(r);
    end_token(r);
    doc->place = AT_MARGIN;
    return code;
  }

  /* The block is left open. */
  doc->fence = 0;
  return FENCE_END;
}

/* The next part of a doc comment, or its end. */
static enum TokenType scan_doc(DocComment *doc, TSLexer *lexer) {
  Reader reader = {lexer, doc, doc->depth, false}, *r = &reader;
  lexer->mark_end(lexer);

  switch (doc->place) {
    case IN_CODE: return scan_code(r);
    case AT_CODE_END:
      doc->place = IN_LINE;
      read_run(r, '`');
      end_token(r);
      doc->last = BACKQUOTE;
      return DOC_MARK;
    case IN_LINK:
      doc->place = AT_LINK_END;
      while (!is_line_end(r) && peek(r) != ']') read_char(r);
      end_token(r);
      return LINK_TEXT;
    case AT_LINK_END:
      doc->place = IN_LINE;
      while (!is_line_end(r) && peek(r) != ')') read_char(r);
      read_char(r);
      end_token(r);
      doc->last = SIGN;
      return DOC_MARK;
    default: return doc->fence ? scan_code_block(r) : scan_text(r);
  }
}

#endif
