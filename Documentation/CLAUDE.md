# CLAUDE.md

This file provides guidance to Claude Code (claude.ai/code) when working with code in this directory or subdirectories.

## Writing manuals

Write for someone learning the feature. Before editing, read the existing page, its previous version when available and the related chapters. Establish what the reader already knows and what they should be able to do after reading. Use these manuals under `Manuals/docs` as examples of how to build up an explanation.

- `00_User_Manuals/03_Resources/01_resourceSavingAndLoading.md` follows a texture from import to a saved package and back to a loaded resource.
- `00_User_Manuals/07_GUI/02_guiElements.md` introduces the units shared by GUI elements before showing how to position and size them.
- `01_Developer_Manuals/01_Low_Level_rendering/00_renderThread.md` explains what each thread does and why they need to communicate before introducing the command queue.

Start with a problem the reader recognizes. Explain the concepts from the ground up and introduce each term before relying on it. Walk through the simplest useful case, show the result and explain what it means. Build on that example as you introduce more advanced cases. Keep detailed option lists and format references where readers can consult them after learning the basic workflow.

## Documentation Style

User manuals follow specific patterns:
- Capital case method names in code examples
- Full variable names (no abbreviations)
- Use `B3D_LOG` for all logging examples
- No "This is useful for..." sections
- No "Full example" sections
- Preserve original image links
- **API verification**: When updating documentation, verify API signatures in the actual source code headers rather than assuming based on old documentation
