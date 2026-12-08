# Agent guidelines

## Describing changes for users

Every pull request description and every set of release notes opens with a
`## What's new` section. The Discord update feed (`.github/workflows/discord-release.yml`)
posts it word for word, so write it for Nova Studio users, most of whom are not programmers:

- 1-5 short bullets in plain English: what changed for them and why it matters, e.g.
  "Resource packs can now be reordered by dragging."
- Name features as they appear to users. No file, class or function names, commit hashes,
  PR numbers, checksums, CI or build details.
- Fold internal work into one bullet ("Behind-the-scenes fixes and cleanup."). If nothing
  changes for users, write only `No user-facing changes.` and the PR is not announced.
- Technical detail, verification and rationale go in the sections after it.

A change pushed without a PR carries the same bullets in its commit message, under a plain
`What's new:` line (Git drops lines that start with `#`). Releases without their own section
are announced from the PR and commit sections since the previous release.
