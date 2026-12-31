# Documentation guidelines

@TODO:
Write more tutorials

This is an overview of all documentation in the Duckling project.


## Documentation structure

Duckling documentation is divided into three parts:

- [duckling-doc](#duckling-documentation) - user documentation, describing language funcionalities, usage, assumptions and goals 
- [source-doc](#source-documentation) - developer documentation, guidelines and resources for developers
- [doxygen](#doxygen-documentation) - low level description of source code, implementation details and libraries usage

[source-doc](#source-documentation) is further divided into:

- [dev-guides](../../dev-guides/index.md) - guidelines, tutorial and instructions
- [dev-handbook](../../dev-handbook/index.md) - high level description of source code


## Duckling documentation

This is the user documentation, describing language funcionalities, usage, assumptions and goals.
You can find it in the [rift-doc](https://github.com/ducktype-org/rift-doc) github repository and is currently under development.


## Source documentation

You are currently in the source documentation. This part of the documentation is intended for developers contributing to Duckling.
It is in the main Duckling repository in the `docs` directory.

It is generated using Sphinx and reStructuredText (rst) format, for which you can find a quickstart guide here: [rst-quickstart](rst-quickstart.md).


## Doxygen documentation

Doxygen documentation is generated from source code comments. 
It is intended for developers who want to understand the implementation details of Duckling.

A quick overview of Doxygen documentation can be found here: [doxygen-quickstart](doxygen-quickstart.md). 

You can also write Markdown documentation that will be included in Doxygen, see [markdown-quickstart](markdown-quickstart.md).


### Nesting Markdown pages

Every Markdown page without a parent shows up at the top level of the Doxygen sidebar.
To nest a page, link to it from its parent page as usual and put `<!-- subpage -->` after the link:

```md
* [Printer requirements](./requirements.md) <!-- subpage -->
```

Standard markdown previews hide the comment, so the file stays normal Markdown.
When Doxygen builds the docs, `docs/config/doxygen-ext/md_subpages.py` turns the marked link into a
`\subpage` and gives the target page a label. A `readme.md` with marked links (or that is the target
of one) becomes a page, so it can appear in the sidebar.

A page can have only one parent, so mark only one link to it. Other links to it stay normal links.
Keep only the entry points at the top level (for example, *Building the project*).


### Excluded directories

The following directories are excluded from Doxygen documentation (you can find them in the `Doxyfile.in` file):

- `*build*/*`
- `docs/*`
- `*/examples/*`
- `*/tests/*`


## See also

- Printer examplary documentation (now inside Doxygen, search for `printer`)

- [Discord documentation channel](https://discord.com/channels/860531247826731029/1106545291852783627)
