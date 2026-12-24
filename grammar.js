/*
 * Tree-sitter grammar for the Lamb language.
 *
 * It covers the language of the specifications (doc/lambSamples in the Lamb
 * repository), which is wider than what lib/Lexer.mll accepts today.
 *
 * A file is a sequence of top-level items, one for each line that starts in
 * column 0. Inside an item, brackets, strings and signatures are modelled; the
 * rest is a flat sequence of tokens. Scopes and expressions are left out on
 * purpose, because their syntax still moves.
 *
 * src/scanner.c decides what needs a look at the line: where items start, which
 * names are defined, and which words are keywords in one position only. It does
 * so with empty tokens (the `_..._start` externals) placed before the name.
 */

/**
 * Every symbol an operator is made of. `$"` is longer, so it stays a string. `∀` is
 * not one of them: it is a keyword.
 */
const OPERATOR = /[!$%^&*+<>~\\/|=?#:.@→-]+/;

/** The end of a bracket or a string, or where it should have ended. */
const end = ($, close) => choice(close, $._unclosed);

// A structure: a list, a record, a tuple, or one of their types or patterns. If a `,` opens
// a line, as the formatter writes them, each line is a node, for the queries that pair a
// bracket with the next `,`. `tokens` is a rule for what a line holds, and `line` one made by
// `separated`.
const structure = ($, open, close, tokens, line) =>
  seq(
    open,
    choice(
      optional(tokens),
      seq(
        optional(alias(tokens, $.first_line)),
        repeat1(alias(line, $.next_line))
      )
    ),
    end($, close)
  );

const separated = ($, tokens) =>
  seq(alias($._leading_comma, $.separator), optional(tokens));

// The tokens of a pattern, where a new name is a `variable`: a `parameter`, or a
// `pattern_variable` that the scanner follows.
const patternToken = ($, variable, { group, list, record }) =>
  choice(
    $._in_pattern,
    variable,
    $.wildcard,
    alias($.type_identifier, $.constructor),
    $.qualified_name,
    $.typed_hole,
    $.number,
    $.character,
    $.string,
    $._as_name,
    alias(group, $.parenthesized),
    alias(list, $.list),
    alias(record, $.record)
  );

// What the brackets of a pattern hold.
const innerPattern = ($, token) =>
  choice(token, $.operator, '=', '|', ',', ';', $.annotation, $._in_brackets);

// What stands before a `.`: a `node`, or the name that `use … as` gives to a module.
const qualifier = ($, node) =>
  choice(
    field('qualifier', alias($.type_identifier, node)),
    seq(
      $._alias_start,
      field('qualifier', alias($.type_identifier, $.module_alias))
    )
  );

// A number: its digits and its decimals, one of which may be missing, `1.` or `.5`,
// then its exponent. `leading` is the point of a number that starts with it.
const numeral = ($, { digits, point, leading, decimals, exponent }) =>
  seq(
    choice(
      seq(
        digits,
        optional(
          seq(
            alias(point, $.decimal_point),
            optional(alias(token.immediate(decimals), $.decimals))
          )
        )
      ),
      seq(
        alias(leading, $.decimal_point),
        alias(token.immediate(decimals), $.decimals)
      )
    ),
    optional(alias(exponent, $.exponent))
  );

// The same after a prefix. The exponent is a power of two, `p`, as `e` is a
// hexadecimal digit.
const basedNumeral = ($, prefix, point, digits, decimals) =>
  seq(
    alias(prefix, $.number_prefix),
    numeral($, {
      digits: token.immediate(digits),
      point,
      leading: point,
      decimals,
      exponent: $._binary_exponent,
    })
  );

// What `.0` can be attached to; after a space it opens a number, `f .5`.
const attachable = ($, ...terms) =>
  seq(choice(...terms), repeat(alias($._position, $.field_access)));

module.exports = grammar({
  name: 'lamb',

  externals: ($) => [
    $._comment_start,
    $._doc_comment_start,
    $._block_comment_start,
    $._block_doc_comment_start,
    $._comment_text,
    $.code_span,
    $.directive,
    $._line_comment_end,
    $._block_comment_end,
    $._doc_text,
    $.doc_emphasis,
    $.doc_strong,
    $.doc_strong_emphasis,
    $.doc_underline,
    $.doc_underline_emphasis,
    $.doc_title,
    $.doc_title_emphasis,
    $.doc_mark,
    $._doc_margin,
    $.list_marker,
    $.link_text,
    $.doc_field,
    $.code_text,
    $._escape,
    $._fence_start,
    $.code_line,
    $.foreign_code,
    $._fence_end,
    $._doc_comment_end,
    $._item_start,
    $._signature_start,
    $._definition_start,
    $._header_start,
    $._phantom_start,
    $._nested_signature_start,
    $._nested_signature_end,
    $._annotation_end,
    $._nested_definition_start,
    $._nested_definition_end,
    $._nested_use_start,
    $._nested_fixity_start,
    $._line_start,
    $._binding_start,
    $._variable_start,
    $._parameter_start,
    $._bound_start,
    $._alias_start,
    $._local_start,
    $._recursive_start,
    $._pattern_start,
    $._pattern_item_start,
    $._equation_start,
    $._equation_item_start,
    // Never sent. They tell the scanner what stands here: a pattern or a type, where a name
    // is no use of a variable, the braces of a record, where a name before a `=` or a `:` is
    // a label, and any bracket of a pattern, whose lines are those of one pattern.
    $._in_pattern,
    $._in_type,
    $._in_record,
    $._in_brackets,
    $._interface_variable_start,
    $._keyword_start,
    $._deprecated_start,
    $._qualifier_dot,
    $._decimal_point,
    $._hexadecimal_point,
    $._leading_point,
    $._position,
    $._decimal_exponent_mark,
    $._binary_exponent_mark,
    $.template_mark,
    $._cases_mark,
    $._leading_comma,
    $._code_point_start,
    $._line_content,
    $._block_content,
    $._line_template_content,
    $._block_template_content,
    $._unclosed,
    // Never used in a rule: valid only while the parser recovers from an error.
    $._error_recovery,
  ],

  extras: ($) => [
    /\s/,
    $.comment,
    $.doc_comment,
    $.block_comment,
    $.block_doc_comment,
  ],

  word: ($) => $.identifier,

  rules: {
    // The leading tokens are those of a snippet that starts indented.
    source_file: ($) => seq(repeat($._token), repeat($._item)),

    _item: ($) =>
      choice(
        $.value_declaration,
        $.type_declaration,
        $.type_alias,
        $.phantom_declaration,
        $.interface_declaration,
        $.instance_declaration,
        $.fixity_declaration,
        $.header,
        $.expect,
        $.other_item
      ),

    // --- Items ---------------------------------------------------------------

    // A signature and the definition right after it are one declaration.
    value_declaration: ($) =>
      prec.right(choice(seq($.signature, optional($.definition)), $.definition)),

    signature: ($) =>
      seq(
        $._signature_start,
        field('name', $._definition_name),
        ':',
        repeat(choice($._type_token, $._constraints)),
        optional($.deprecation)
      ),

    definition: ($) =>
      prec.right(
        seq(
          $._definition_start,
          field('name', $._definition_name),
          repeat($._parameter_token),
          '=',
          repeat($._token),
          optional($.deprecation)
        )
      ),

    type_declaration: ($) =>
      seq(
        $._item_start,
        'type',
        field('name', $._type_name),
        repeat(choice($._type_token, $._constraints)),
        optional(seq('=', optional('|'), $.variant, repeat(seq('|', $.variant)))),
        optional(alias($.type_deprecation, $.deprecation))
      ),

    variant: ($) => $._row_element,

    type_alias: ($) =>
      seq(
        $._item_start,
        'type',
        'alias',
        field('name', $._type_name),
        repeat(choice($._type_token, $._constraints)),
        optional(seq('=', repeat(choice($._type_token, '|')))),
        optional(alias($.type_deprecation, $.deprecation))
      ),

    phantom_declaration: ($) =>
      seq(
        $._phantom_start,
        alias($.identifier, $.keyword),
        'family',
        optional('*'),
        field('name', $._type_name),
        optional('*'),
        '=',
        optional('|'),
        $.variant,
        repeat(seq('|', $.variant))
      ),

    interface_declaration: ($) =>
      prec.right(
        seq(
          $._item_start,
          'interface',
          field('name', $._interface_name),
          repeat(choice($._type_token, $._constraints)),
          optional(seq('=', repeat($._token)))
        )
      ),

    instance_declaration: ($) =>
      prec.right(
        seq(
          $._item_start,
          'instance',
          field('head', $.instance_head),
          optional(seq('=', repeat($._token)))
        )
      ),

    instance_head: ($) =>
      choice(
        seq($._interface_name, repeat(choice($._type_token, $._constraints))),
        repeat1(choice($._type_token, $._constraints))
      ),

    fixity_declaration: ($) =>
      seq(
        $._item_start,
        $._fixity,
        field('operator', $._fixity_operator),
        optional($.string)
      ),

    // That of a member, or of an operator that a block defines, which is a `local_name`.
    nested_fixity: ($) =>
      prec.right(
        seq(
          $._nested_fixity_start,
          $._fixity,
          field(
            'operator',
            choice($._fixity_operator, seq($._local_start, alias($.operator, $.local_name)))
          ),
          optional($.string)
        )
      ),

    _fixity: ($) => seq(choice('infix', 'infixl', 'infixr', 'postfix'), $.number),

    _fixity_operator: ($) =>
      choice(
        alias($.operator, $.definition_name),
        alias('|', $.definition_name),
        alias(':', $.definition_name),
        alias('=', $.definition_name)
      ),

    header: ($) =>
      choice(
        seq(
          $._header_start,
          alias($.identifier, $.keyword),
          repeat($._header_token)
        ),
        seq($._item_start, 'module', repeat($._header_token)),
        seq($._item_start, $._use)
      ),

    // `use Str trim`, `use Data.List as L`.
    _use: ($) =>
      prec.right(
        1,
        seq(
          choice('use', 'use!'),
          optional(
            seq(
              alias($.type_identifier, $.module_name),
              repeat(
                seq(
                  alias($._qualifier_dot, '.'),
                  alias($.type_identifier, $.module_name)
                )
              )
            )
          ),
          repeat(choice($._header_token, $._module_alias))
        )
      ),

    _module_alias: ($) =>
      prec.right(
        1,
        seq(
          'as',
          optional(
            seq(
              $._binding_start,
              alias($.type_identifier, $.module_alias)
            )
          )
        )
      ),

    expect: ($) => prec(1, seq($._item_start, 'expect', repeat($._token))),

    other_item: ($) =>
      prec.right(
        -1,
        choice(
          seq($._item_start, repeat1($._token)),
          seq($._pattern_item_start, $._pattern_tokens, repeat($._token)),
          seq($._equation_item_start, $._equation_head, repeat($._token))
        )
      ),

    deprecation: ($) =>
      seq(
        $._deprecated_start,
        alias($.identifier, $.keyword),
        repeat($._token)
      ),

    // The law of a deprecated type relates types: `law Never ==> []`.
    type_deprecation: ($) =>
      seq(
        $._deprecated_start,
        alias($.identifier, $.keyword),
        repeat(choice($._type_token, $.string))
      ),

    _definition_name: ($) =>
      choice(
        alias($._name, $.definition_name),
        alias($.operator, $.definition_name)
      ),

    // That of a member of an interface or of an instance, or of an equation that opens with
    // the name of its function, is a `definition_name`, like a top-level one.
    _nested_name: ($) => choice($._definition_name, $._local_name),

    // A name that a block defines, there and wherever it is used.
    _local_name: ($) =>
      seq(
        $._local_start,
        choice(alias($._name, $.local_name), alias($.operator, $.local_name))
      ),

    // A name, and the `!` that ends the name of an effect. It is always aliased, so
    // `read!` is one node with an `effect_suffix` inside.
    _name: ($) => seq(alias($.identifier, 'name'), optional($.effect_suffix)),

    effect_suffix: ($) => token.immediate(prec(1, /!+/)),

    _type_name: ($) => alias($.type_identifier, $.type),

    _interface_name: ($) => prec(1, alias($.type_identifier, $.interface_name)),

    // --- Expressions and patterns: a flat sequence of tokens -------------------

    _token: ($) =>
      choice(
        $._inner_token,
        ':',
        ',',
        ';',
        $.nested_signature,
        $.nested_definition,
        $.nested_use,
        $.nested_fixity,
        seq($._equation_start, $._equation_head)
      ),

    // Lasts until a line indented no deeper than the name.
    nested_signature: ($) =>
      seq(
        $._nested_signature_start,
        field('name', $._nested_name),
        ':',
        repeat(choice($._type_token, $._constraints, $.string)),
        $._nested_signature_end
      ),

    // Lasts like a nested signature. The equations of a `\cases\` that open with
    // the name of the function are nested definitions too.
    nested_definition: ($) =>
      seq(
        $._nested_definition_start,
        field('name', $._nested_name),
        repeat($._parameter_token),
        '=',
        repeat($._token),
        $._nested_definition_end
      ),

    // `use` in a local scope. It lasts like a nested signature, and ends like one.
    nested_use: ($) =>
      seq($._nested_use_start, $._use, $._nested_signature_end),

    _inner_token: ($) =>
      choice(
        $._keyword,
        $._pattern,
        $._contextual_keyword,
        $._line_start,
        attachable(
          $,
          $._recursive_name,
          $._local_name,
          seq($._bound_start, alias($._name, $.bound_variable)),
          alias($._name, $.identifier),
          $.qualified_name,
          seq($.field_access, optional($.effect_suffix)),
          $.parenthesized
        ),
        $.wildcard,
        alias($.type_identifier, $.constructor),
        $.typed_hole,
        $.number,
        $.character,
        $.string,
        $.operator,
        '=',
        '|',
        $.list,
        $.record
      ),

    _keyword: ($) =>
      choice(
        'if',
        'then',
        'else',
        'when',
        'as',
        'expect',
        'dbg',
        'crash!!',
        $._quantified,
        $.cases
      ),

    // --- Patterns
    //
    // Left of the `=` of a definition, between the `\` and the `->` of a lambda, after
    // `is`, and at the start of a line that the scanner takes for a branch. A pattern lasts
    // as long as its tokens do, so it is a sequence without a node: what counts is that a
    // name in it is a `pattern_variable`, or a `parameter` if the pattern is that of a
    // function: a definition, a lambda, or an equation of a `\cases\`.

    _pattern: ($) =>
      prec.right(
        choice(
          seq('is', repeat($._pattern_token)),
          seq('\\', repeat($._parameter_token)),
          seq($._pattern_start, $._pattern_tokens)
        )
      ),

    // As many as there are: what follows could be read as one more, or as an expression.
    _pattern_tokens: ($) => prec.right(repeat1($._pattern_token)),

    // `x && y =`, in a `\cases\`.
    _equation_head: ($) =>
      seq(
        repeat1($._parameter_token),
        choice(
          $.operator,
          seq($._recursive_start, alias($.operator, $.recursive_name)),
          seq($._local_start, alias($.operator, $.local_name))
        ),
        repeat1($._parameter_token),
        '='
      ),

    // `::` builds a list, so it takes one apart without brackets.
    _pattern_token: ($) =>
      choice($._line_start, $._pattern_part, alias('::', $.operator)),

    _new_variable: ($) =>
      seq($._variable_start, alias($._name, $.pattern_variable)),

    _pattern_part: ($) =>
      patternToken($, $._new_variable, {
        group: $._parenthesized_pattern,
        list: $._list_pattern,
        record: $._record_pattern,
      }),

    _parenthesized_pattern: ($) =>
      structure($, '(', ')', $._pattern_elements, $._pattern_line),

    _list_pattern: ($) =>
      structure($, '[', ']', $._pattern_elements, $._pattern_line),

    _record_pattern: ($) =>
      structure($, '{', '}', $._pattern_fields, $._pattern_fields_line),

    _pattern_elements: ($) => repeat1($._inner_pattern),
    _pattern_line: ($) => separated($, $._pattern_elements),

    _pattern_fields: ($) => repeat1(choice($._inner_pattern, $.field, $._in_record)),
    _pattern_fields_line: ($) => separated($, $._pattern_fields),

    _inner_pattern: ($) => innerPattern($, $._pattern_part),

    _parameter_token: ($) => choice($._line_start, $._parameter_part),

    // The scanner is told of a name that was bound: that scope is over, as Lamb has no
    // shadowing.
    _new_parameter: ($) =>
      seq(optional($._parameter_start), alias($._name, $.parameter)),

    _parameter_part: ($) =>
      patternToken($, $._new_parameter, {
        group: $._parenthesized_parameter,
        list: $._list_parameter,
        record: $._record_parameter,
      }),

    _parenthesized_parameter: ($) =>
      structure($, '(', ')', $._parameter_elements, $._parameter_line),

    _list_parameter: ($) =>
      structure($, '[', ']', $._parameter_elements, $._parameter_line),

    _record_parameter: ($) =>
      structure($, '{', '}', $._parameter_fields, $._parameter_fields_line),

    _parameter_elements: ($) => repeat1($._inner_parameter),
    _parameter_line: ($) => separated($, $._parameter_elements),

    _parameter_fields: ($) => repeat1(choice($._inner_parameter, $.field, $._in_record)),
    _parameter_fields_line: ($) => separated($, $._parameter_fields),

    _inner_parameter: ($) => innerPattern($, $._parameter_part),

    // `as whole`. The name is a `bound_variable` here and wherever it is used.
    _as_name: ($) =>
      prec.right(
        seq(
          'as',
          optional(seq($._binding_start, alias($._name, $.bound_variable)))
        )
      ),

    // `∀ x y.` in a law: the names are bound like that of an `as`.
    _quantified: ($) =>
      prec.right(
        seq(
          $._quantifier,
          repeat(seq($._binding_start, alias($._name, $.bound_variable)))
        )
      ),

    // One keyword with two spellings.
    _quantifier: ($) => choice('forall', '∀'),

    _contextual_keyword: ($) =>
      seq($._keyword_start, alias($.identifier, $.keyword)),

    // The name of a definition inside itself, if it is no local one: a recursive call, or the
    // operator in the head of an equation, `x && y = …`.
    _recursive_name: ($) =>
      seq(
        $._recursive_start,
        choice(
          alias($._name, $.recursive_name),
          alias($.operator, $.recursive_name)
        )
      ),

    // The scanner tells it from a lambda whose parameter would be `cases`.
    cases: ($) =>
      seq(
        alias($._cases_mark, '\\'),
        token.immediate('cases'),
        optional(token.immediate('\\'))
      ),

    qualified_name: ($) =>
      seq(
        qualifier($, $.type),
        alias($._qualifier_dot, '.'),
        choice(
          alias($._name, $.identifier),
          alias($.type_identifier, $.constructor),
          $.qualified_name,
          $.row_type
        )
      ),

    parenthesized: ($) =>
      structure($, '(', ')', $._elements, $._elements_line),

    list: ($) =>
      structure($, '[', ']', $._elements, $._elements_line),

    record: ($) =>
      structure($, '{', '}', $._fields, $._fields_line),

    _elements: ($) => repeat1(choice($._inner_token, ',', ';', $.annotation)),
    _elements_line: ($) => separated($, $._elements),

    _fields: ($) =>
      repeat1(choice($._inner_token, ',', ';', $.annotation, $.field, $._in_record)),
    _fields_line: ($) => separated($, $._fields),

    field: ($) =>
      prec(
        1,
        seq(
          field('name', alias($._name, $.field_name)),
          choice('=', $.annotation)
        )
      ),

    // To the end of the bracket, or to the next comma.
    annotation: ($) =>
      prec.right(seq(':', repeat($._type_token), optional($._annotation_end))),

    // --- Types -----------------------------------------------------------------

    _type_token: ($) =>
      choice(
        alias($.type_identifier, $.type),
        $.qualified_type,
        $._other_type_token
      ),

    _other_type_token: ($) =>
      choice(
        $._in_type,
        $._line_start,
        alias($.identifier, $.type_variable),
        $._interface_variable,
        $.wildcard,
        $.typed_hole,
        $.operator,
        alias('->', $.operator),
        $.effect_arrow,
        $._quantifier,
        $.phantom_member,
        $._type_keyword,
        '*',
        $.parenthesized_type,
        $.row_type,
        $.record_type
      ),

    // `->{Console}`: the row of effects is attached to the arrow, so `-> {}` is a
    // plain arrow before a record.
    effect_arrow: ($) =>
      seq(
        alias('->', $.operator),
        token.immediate(prec(1, '{')),
        optional($._effect),
        repeat(
          seq(
            choice(',', alias($._leading_comma, $.separator)),
            optional($._effect)
          )
        ),
        end($, '}')
      ),

    // `Exn Str`: the first type is the name of an effect, the others are its arguments. `..e`
    // is a variable. A `|` is an error of the reader, kept inside: only `,` ends an effect.
    _effect: ($) =>
      prec.right(
        choice(
          seq(
            repeat(choice($._other_argument_token, '|')),
            $._effect_name,
            repeat(choice($._argument_token, '|'))
          ),
          repeat1(choice($._other_argument_token, '|'))
        )
      ),

    // The tokens of a type in an effect row. They are those of any type, but a query cannot
    // tell how deep a node is, so the types have names of their own.
    _argument_token: ($) =>
      choice(
        alias($.type_identifier, $.effect_argument),
        alias($._qualified_argument, $.qualified_type),
        $._other_argument_token
      ),

    _other_argument_token: ($) =>
      choice(
        alias($.identifier, $.effect_variable),
        $._interface_variable,
        $.wildcard,
        $.typed_hole,
        $.operator,
        alias('->', $.operator),
        $.effect_arrow,
        $._quantifier,
        $.phantom_member,
        $._type_keyword,
        '*',
        alias($._parenthesized_argument, $.parenthesized_type),
        alias($._row_argument, $.row_type),
        alias($._record_argument, $.record_type)
      ),

    _qualified_argument: ($) =>
      seq(
        qualifier($, $.effect_argument),
        alias($._qualifier_dot, '.'),
        choice(
          alias($.type_identifier, $.effect_argument),
          alias($._qualified_argument, $.qualified_type),
          alias($._row_argument, $.row_type)
        )
      ),

    _parenthesized_argument: ($) =>
      structure($, '(', ')', $._argument_elements, $._argument_line),

    _argument_elements: ($) => repeat1(choice($._argument_token, '|', ',')),
    _argument_line: ($) => separated($, $._argument_elements),

    _row_argument: ($) =>
      seq(
        '[',
        optional(alias($._argument_variant, $.variant)),
        repeat(
          seq(alias('|', $.bar), optional(alias($._argument_variant, $.variant)))
        ),
        end($, ']')
      ),

    _argument_variant: ($) =>
      prec.right(repeat1(choice($._argument_element, ','))),

    _argument_element: ($) =>
      prec.right(
        choice(
          seq($._row_tag, repeat($._argument_token)),
          repeat1($._argument_token)
        )
      ),

    _record_argument: ($) =>
      structure($, '{', '}', $._argument_fields, $._argument_fields_line),

    _argument_fields: ($) => repeat1(choice($._argument_token, '|', ',', $.field_type)),
    _argument_fields_line: ($) => separated($, $._argument_fields),

    _effect_name: ($) =>
      choice(
        alias($.type_identifier, $.effect_name),
        alias($._qualified_effect, $.qualified_type)
      ),

    _qualified_effect: ($) =>
      seq(
        qualifier($, $.type),
        alias($._qualifier_dot, '.'),
        $._effect_name
      ),

    // `| ( Eq a, Ord a )`, whose brackets belong to the `|`.
    _constraints: ($) =>
      prec.right(
        seq('|', optional($.constraint_list))
      ),

    constraint_list: ($) =>
      prec(
        1,
        seq(
          '(',
          optional($._interfaces),
          repeat(separated($, $._interfaces)),
          end($, ')')
        )
      ),

    // `derive ( Eq, Ord )`.
    _type_keyword: ($) =>
      prec.right(seq($._contextual_keyword, optional($.interface_list))),

    interface_list: ($) =>
      prec(1, structure($, '(', ')', $._interfaces, $._interfaces_line)),

    // Each element opens with the name of an interface.
    _interfaces: ($) => repeat1(choice($._interface_element, ',')),
    _interfaces_line: ($) => separated($, $._interfaces),

    _interface_element: ($) =>
      prec.right(
        choice(
          seq($._interface_name, repeat($._type_token)),
          repeat1($._type_token)
        )
      ),

    // A variable that the head of the interface introduces, in the head and in the
    // types of the members.
    _interface_variable: ($) =>
      seq(
        $._interface_variable_start,
        alias($.identifier, $.interface_variable)
      ),

    qualified_type: ($) =>
      seq(
        qualifier($, $.type),
        alias($._qualifier_dot, '.'),
        choice(alias($.type_identifier, $.type), $.qualified_type, $.row_type)
      ),

    // `**.Open`, or the end of `*FileState*.Open`.
    phantom_member: ($) =>
      seq(choice('**.', '*.'), alias($.type_identifier, $.constructor)),

    parenthesized_type: ($) =>
      structure($, '(', ')', $._type_elements, $._type_line),

    _type_elements: ($) => repeat1(choice($._type_token, '|', ',')),
    _type_line: ($) => separated($, $._type_elements),

    // `[ A Int | B ]`, `[ ..a | ..b ]`: a row of tags.
    // The `|` has a name because an anchor of a query passes over a token without one: `[`
    // would be next to the `A` of `[ | A ]`.
    row_type: ($) =>
      seq(
        '[',
        optional(alias($._row_variant, $.variant)),
        repeat(seq(alias('|', $.bar), optional(alias($._row_variant, $.variant)))),
        end($, ']')
      ),

    // A `,` is an error of the reader, kept inside: only `|` and `]` end a variant.
    _row_variant: ($) => prec.right(repeat1(choice($._row_element, ','))),

    _row_element: ($) =>
      prec.right(
        choice(
          seq($._row_tag, repeat($._type_token)),
          repeat1($._type_token)
        )
      ),

    _row_tag: ($) => prec(1, alias($.type_identifier, $.constructor)),

    record_type: ($) =>
      structure($, '{', '}', $._type_fields, $._type_fields_line),

    _type_fields: ($) => repeat1(choice($._type_token, '|', ',', $.field_type)),
    _type_fields_line: ($) => separated($, $._type_fields),

    field_type: ($) =>
      prec(1, seq(field('name', alias($._name, $.field_name)), ':')),

    // --- Headers: `module`, `use`, `app`, `platform` -----------------------------

    _header_token: ($) =>
      choice(
        alias($.type_identifier, $.type),
        alias($._name, $.identifier),
        $.wildcard,
        $.operator,
        $.string,
        $._contextual_keyword,
        ',',
        ':',
        alias($.header_list, $.list),
        alias($.header_record, $.record),
        alias($.header_group, $.parenthesized)
      ),

    header_list: ($) =>
      structure($, '[', ']', $._header_elements, $._header_line),
    header_record: ($) =>
      structure($, '{', '}', $._header_elements, $._header_line),
    header_group: ($) =>
      structure($, '(', ')', $._header_elements, $._header_line),

    _header_elements: ($) => repeat1($._header_token),
    _header_line: ($) => separated($, $._header_elements),

    // --- Strings -----------------------------------------------------------------

    string: ($) =>
      choice(
        seq(
          '"',
          repeat(choice(alias($._line_content, $.string_content), $.escape)),
          end($, token.immediate('"'))
        ),
        seq(
          '"""',
          repeat(choice(alias($._block_content, $.string_content), $.escape)),
          end($, token.immediate('"""'))
        ),
        seq(
          $.template_mark,
          token.immediate('"'),
          repeat(
            choice(
              alias($._line_template_content, $.string_content),
              $._template_part
            )
          ),
          end($, token.immediate('"'))
        ),
        seq(
          $.template_mark,
          token.immediate('"""'),
          repeat(
            choice(
              alias($._block_template_content, $.string_content),
              $._template_part
            )
          ),
          end($, token.immediate('"""'))
        )
      ),

    _template_part: ($) =>
      choice(
        $.escape,
        alias(token.immediate('$$'), $.escape),
        $.interpolation
      ),

    interpolation: ($) =>
      seq(token.immediate('{'), repeat(choice($._inner_token, ',')), end($, '}')),

    // `\u{1F600}` has its parts; the scanner checks that its brace is closed.
    escape: ($) =>
      choice(
        token.immediate(/\\[^u]/),
        seq(
          token.immediate('\\u'),
          optional(
            seq(
              alias($._code_point_start, '{'),
              optional($.code_point),
              token.immediate('}')
            )
          )
        )
      ),

    code_point: ($) => token.immediate(/[^}"'\\\n]+/),

    // --- Tokens --------------------------------------------------------------------

    // The scanner reads comments: they nest, and `--` is no operator. Their parts are
    // the code between backquotes, and directives such as `@pipe`.
    comment: ($) =>
      seq($._comment_start, repeat($._comment_part), $._line_comment_end),

    block_comment: ($) =>
      seq($._block_comment_start, repeat($._comment_part), $._block_comment_end),

    // Neighbouring lines that start with `---` are one comment.
    doc_comment: ($) =>
      seq($._doc_comment_start, repeat($._doc_part), $._doc_comment_end),

    block_doc_comment: ($) =>
      seq($._block_doc_comment_start, repeat($._doc_part), $._doc_comment_end),

    // Markdown. The parts say how a text looks, not how it is built: `doc_title` is a
    // title or the first line of a table, and `doc_mark` what only gives the structure.
    // `doc_strong` holds no other part: in `**a *b***`, `b` is a `doc_strong_emphasis`.
    _doc_part: ($) =>
      choice(
        $._doc_text,
        $.doc_emphasis,
        $.doc_strong,
        $.doc_strong_emphasis,
        $.doc_underline,
        $.doc_underline_emphasis,
        $.doc_title,
        $.doc_title_emphasis,
        $.doc_mark,
        $._doc_margin,
        $.list_marker,
        $.link_text,
        $.directive,
        $.doc_field,
        $.code,
        $.code_block
      ),

    // In a table, `\|` is a `|` of the code: the `\` is not part of it.
    code: ($) =>
      prec.right(repeat1(choice($.code_text, alias($._escape, $.doc_mark)))),

    // One node for each line, so that the margin of the comment is not part of the code.
    code_block: ($) =>
      seq(
        alias($._fence_start, $.doc_mark),
        repeat(
          choice(
            $.code_line,
            $.foreign_code,
            $.doc_mark,
            alias($._doc_margin, $.doc_margin)
          )
        ),
        alias($._fence_end, $.doc_mark)
      ),

    _comment_part: ($) => choice($._comment_text, $.code_span, $.directive),

    // The parts that tell how to read the digits are nodes. The scanner reads the
    // points: `1..5` holds an operator, and `t.0` a position.
    number: ($) =>
      choice(
        basedNumeral(
          $,
          /0[xX]/,
          $._hexadecimal_point,
          /[0-9a-fA-F_]+/,
          /[0-9a-fA-F][0-9a-fA-F_]*/
        ),
        basedNumeral($, /0[bB]/, $._decimal_point, /[01_]+/, /[01][01_]*/),
        basedNumeral($, /0[oO]/, $._decimal_point, /[0-7_]+/, /[0-7][0-7_]*/),
        numeral($, {
          digits: /[0-9][0-9_]*/,
          point: $._decimal_point,
          leading: $._leading_point,
          decimals: /[0-9][0-9_]*/,
          exponent: $._decimal_exponent,
        })
      ),

    // `e` for a power of ten, and `p` after a prefix for a power of two.
    _decimal_exponent: ($) =>
      seq(
        alias($._decimal_exponent_mark, $.exponent_mark),
        token.immediate(/[+-]?[0-9]+/)
      ),
    _binary_exponent: ($) =>
      seq(
        alias($._binary_exponent_mark, $.exponent_mark),
        token.immediate(/[+-]?[0-9]+/)
      ),

    character: ($) =>
      choice(/'[^'\\\n]'/, seq("'", $.escape, token.immediate("'"))),

    // `x'` is a name. The `!` of an effect is a token of its own, see `_name`.
    identifier: ($) => /[a-z][a-zA-Z0-9_]*'*/,

    type_identifier: ($) => /[A-Z][a-zA-Z0-9_]*'*/,

    wildcard: ($) => /_[a-zA-Z0-9_]*/,

    // `.name`, or `.0` in a tuple.
    field_access: ($) => /\.([a-z][a-zA-Z0-9_]*'*|[0-9]+)/,

    typed_hole: ($) => /\?[a-zA-Z][a-zA-Z0-9_]*/,

    // `_` ends an operator only in `#_`, `?_` and `??_`.
    operator: ($) => token(choice(OPERATOR, '#_', '?_', '??_')),
  },
});
