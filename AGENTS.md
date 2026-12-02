## Git preparation

When the user says `prep git`, `git prepare`, or makes an equivalent request, create a Windows batch file named `update-git.bat` in the repository root. Have it stage the intended additions, modifications, and deletions, commit them with a descriptive message, and push the commit to `origin/main`. Follow any branch, remote, commit message, or scope the user specifies. The script should stop if a Git command fails. Run the prepared batch file immediately as part of the same request unless the user explicitly asks for preparation only. Report the result.

## Shared UI and BitGUI

Check BitGUI's public API before introducing a UI concept, improving an interaction, or fixing a UI bug. Reuse an existing BitGUI implementation where it fits. When the behavior belongs in the shared library, implement and verify it in BitGUI, then consume the updated revision in ToyCut. Avoid hardcoded copies and application-side workarounds for shared defects. Keep media-editing policy and application-specific layout in ToyCut.

Always report BitGUI changes and submodule updates to the user. Include the revision, the affected API or behavior, and any migration or verification steps relevant to other consumers such as ToyFix. Identify unpublished library changes explicitly so other projects know when they can adopt them.
