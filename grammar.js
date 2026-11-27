/*
 * Tree-sitter grammar for the Lamb language.
 *
 * This is a tokenizing grammar: it recognises the lexical classes of Lamb
 * (comments, numbers, identifiers, operators, punctuation) without modelling
 * the full indentation-based scope structure. That is enough to drive syntax
 * highlighting and bracket matching in Zed. Structure features (outline,
 * auto-indent) can be layered on later by extending this grammar.
 *
 * Token classes follow lib/Lexer.mll:
 *   - "--" line comment, "---" doc comment
 *   - 0x/0b/0o/0X/0B/0O and decimal integer literals, with optional "_"
 *   - lowercase-start identifiers (values), uppercase-start type identifiers
 *   - operators: = : - and ! $ % ^ & * + < > ~ \ / |
 *   - punctuation: ( ) [ ] { } , :  (hidden rule: literal tokens)
 */

module.exports = grammar({
  name: 'lamb',

  extras: ($) => [/\s/],

  rules: {
    // A source file is a flat sequence of tokens. Indentation is significant
    // in Lamb, but for highlighting we treat it as plain whitespace.
    source_file: ($) => repeat($._token),

    _token: ($) =>
      choice(
        $.doc_comment,
        $.comment,
        $.number,
        $.identifier,
        $.type_identifier,
        $.operator,
        $._punctuation
      ),

    comment: ($) => choice(/--[^\n-][^\n]*/, /--/),

    doc_comment: ($) => /---[^\n]*/,

    number: ($) =>
      choice(
        /0[xX][0-9a-fA-F_]+/,
        /0[bB][01_]+/,
        /0[oO][0-7_]+/,
        /[0-9][0-9_]*/
      ),

    identifier: ($) => /[a-z][a-zA-Z0-9_]*/,

    type_identifier: ($) => /[A-Z][a-zA-Z0-9_]*/,

    operator: ($) => /[!$%^&*+<>~\\/|=-]+/,

    _punctuation: ($) => choice("(", ")", "[", "]", "{", "}", ",", ":"),
  },
});
