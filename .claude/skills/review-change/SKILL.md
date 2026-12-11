---
name: review-change
description: Review an ArangoDB change (PR number, branch or local diff) with a design pass and a mandatory hazard sweep from REVIEW.md. Use when asked to review a PR, a branch, a commit or the current diff in this repository.
---

# Review an ArangoDB change

The checklist in `REVIEW.md` (repository root) is the single source of truth
for the hazard classes. Read it before you start. Do not copy its content into
this skill.

## 1. Get the exact change

- PR: `gh pr view <n> --json body,commits,headRefOid,baseRefName,mergeCommit`
  and `gh pr diff <n>`. If the PR is merged, read the files at the merge
  commit (`git show <merge>:<path>`).
- Compare the local checkout with the PR head. A stale local branch gives a
  review of code that was not merged. If they differ, say so and review the PR
  head.
- Do not post on GitHub unless the user asks for it.

## 2. Collect context

- Read every changed function completely, including the unchanged parts.
- For each function whose behaviour, signature or error contract changed,
  grep all callers, also callers outside the diff.
- Compare the PR description, the commit history and the final diff. Note
  scope that the description does not mention, and commits whose changes are
  not in the final diff.

## 3. Design pass

Does the change solve the stated problem completely? Does it fit the existing
design? What does it cost (blocking, memory, complexity)?

## 4. Hazard sweep

Decide which triggered sections of `REVIEW.md` apply. Then do one section
at a time: list the candidate sites first, then check each one. Do not merge
this with the design pass. Findings from the two kinds of reading hide each
other.

For each site, write down the evidence, not only the result: what you traced
and why it holds. A site with only "OK" was not checked. Mark each site result
as **verified** or **assumed**.

If the change has more than a few files, give sections to subagents. Give each
subagent the diff, the merged file versions, the section text and the
instruction to return the sites it checked, with evidence. If the change
touches deferred work, always give section 1 to a separate subagent.

When a fact from one section affects another section, check the other section
again.

## 5. Verify the findings

- Every finding needs a `file:line` and a concrete scenario
  (input or state → wrong result or crash).
- Mark each claim as **verified** (you read the code that proves it) or
  **assumed**. Do not present an assumption as a fact.
- Say whether the change introduced the defect or it existed before. Report
  both kinds.
- Look for the reason why existing tests did not catch the finding.

## 6. Report

1. Summary: what the change does, and the overall judgement.
2. Findings, most severe first, each with location, scenario, confidence and
   whether the change introduced it.
3. Sweep log: one line per `REVIEW.md` section with the number of sites
   checked and the result, or why it does not apply. A section without a line
   was not checked. Say so.
4. Suggestions for `REVIEW.md`: if a finding belongs to a defect class
   that the checklist does not cover, propose an item.
