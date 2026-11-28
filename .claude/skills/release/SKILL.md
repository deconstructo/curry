# Release
Cut a new release of curry.

Steps:
1. Ask user for new version (or compute from last tag)
2. Update version.h, the Homebrew formula, and rename the CHANGELOG.md "Unreleased" heading to "X.Y.Z - YYYY-MM-DD"
3. Run full test suite, abort on failure
4. Commit with message 'Release vX.Y.Z'
5. Create annotated tag: git tag -a vX.Y.Z -m 'Release vX.Y.Z'
6. Push commits AND tags: git push && git push --tags
7. Update SHA256 in formula, commit, push
8. Verify tag is visible on remote
9. Create the GitHub release object for the tag, with the CHANGELOG section for this version as its notes:
   - Write the text between the `### X.Y.Z - date` heading and the next `###` version heading to a file in the scratchpad (not the heading itself).
   - `gh release create vX.Y.Z --verify-tag --title vX.Y.Z --notes-file <that file>`
   - Check it with `gh release view vX.Y.Z` and report the release URL.
