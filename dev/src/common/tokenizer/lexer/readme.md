# Lexer

@tableofcontents

Module implementing the conversion from source code to tokens using keyword definitions provided by `lang_definitions` module.

@note Lexer supports ordinary, multiline and format strings. Raw strings, number separators,
some comment features (token from text, recursive comments) and handling of ignorable format
controls are not supported. It does not normalize literal contents.

Multiline strings
=================

An ordinary string uses `"..."`. A multiline string uses `"""..."""` and produces the same
`String` token type and `str` expression type. Its contents can start on the opening line,
and the closing delimiter can appear anywhere in the text:

~~~~~text
"""first line
  second line"""
~~~~~

The value above is equivalent to `"first line\n  second line"`.

- All whitespace inside the delimiters is preserved, including indentation and the newlines
  immediately after opening or before closing. There is no automatic indentation stripping.
- Source line endings are preserved: LF stays LF, and CRLF stays CRLF.
- One or two double quotes are ordinary text. The first unescaped sequence of three double
  quotes closes the literal. `""""""` is an empty multiline string.
- Escape sequences have the same meaning as in ordinary strings: `\n`, `\r`, `\t`, `\v`,
  `\b`, `\f`, `\a`, `\e`, `\\`, `\"`, `\'` and `\0`. To include three double quotes in
  the value, escape one of them, for example `\"""`.
- A backslash followed by a physical line ending is not a continuation: semantic analysis
  reports an unknown escape sequence. Use `\n` to insert a newline through an escape.
- EOF before the closing delimiter is an error pointing to the opening `"""`.
- Multiline interpolation (`f"""..."""`) is not supported. Ordinary `f"..."` strings retain
  their existing syntax.

The formatter preserves the original literal spelling, including delimiters and whitespace.

Usage
=====

~~~~~cpp
    :caption: Basic usage

    #include <init/init.hpp>
    #include <lexer/lexer.hpp>
    #include <lang_definitions/key_spec_op.hpp>

    int main() {
        init::InitObject _;

        lang_def::setKeywordMode(lang_def::KeywordMode::DucklingSource);

        fs::File file("path/to/duckling/file");
        lexer::TokenData td = lexer::tokenizeFile(file);
    }
~~~~~

If decoding or tokenization fails then `lexer::tokenizeFile` function prints error to `std::cerr` and throws a `base::LogicError`.

Interface
=========

All symbols are in namespace `lexer`.

The main ways of interfacing with the lexer are in files `lexer.hpp` and `token.hpp`.

lexer.hpp
---------

`lexer.hpp` contains the interface needed to run the lexer.

### init

Initializes resources that are needed to run the lexer.

~~~~~cpp
    void init();
~~~~~

### tokenizeFile

Returns a tokenization of a given file or outputs errors to `std::cerr` and throws `base::LogicError`.

~~~~~cpp
    TokenData tokenizeFile(fs::File file);
~~~~~

token.hpp
---------

`token.hpp` contains the interface with the structures returned by lexing.

### TokenData

The result of lexing. It contains:
 
1. `Tokens tokens` - List of top level tokens.
2. `Token eof_sentinel` - Token that can be used as EOF.
3. `base::SharedView file_content` - Pointer to the contents of the source file.

### Token

The building block of the result of lexing. It keeps all of the important information about the properties of a given token and has an interface (shown in the source code section) that allows to check against that information.

It includes two enums:

1. `Type` - a general type of a token 
2. `BracketType` - type describing different bracket types.

Tests
=====

- test.cpp - contains tests that check if correct types of tokens are created in the correct layout
- token_position_test.cpp - checks for differences in output with a correct output.
- decode_test.cpp - checks if decode correctly accepts well encoded programs and finds errors in badly encoded programs.
