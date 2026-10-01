# Schemata - project instructions

## Tickets: the PM keeps the board current

Tracking work on the ticket board is the main session's job (the user, 2026-09-30: "It is your job to keep
track of the work on the tickets. Please ensure that happens reliably"). The procedure is the `tickets` skill;
the rules are `.claude/docs/tickets.md`; the CLI is `python tools/tickets/tickets.py`.

- **Every piece of work has a ticket before it starts.** This covers a feature, a fix, a review round's
  findings, a release, and tooling. File it, or find the existing one, and set it `in_progress` when the work
  starts or an agent is dispatched on it.
- **Every dispatch prompt names its ticket id(s).** An implementing agent appends its results to them and names
  every id it touched in its report. A reviewer edits nothing; the PM files its findings, one ticket per finding
  that is not fixed in the same round, or appended to the batch's ticket.
- **Every commit that closes or advances ticketed work names the id** in its message (for example
  `(SCH-0004)` at the end of the subject, or a `Tickets: SCH-0004` line before the Co-Authored-By line).
- **When work lands, close it:** `set <id> --status done --link-commit <hash>`, plus an appended line saying
  what verified it. Commit the ticket edit with the next change set.
- **Blocked or dropped work** gets `blocked` or `open`, plus a line saying why. A peer's issue is filed and
  triaged (target, note) as soon as it arrives.
- **A requirement that arrives fully fleshed out is started without waiting for the user** (user rule,
  2026-09-30: "when you receive a requirement that is fully fleshed out, you don't have to wait on me,
  especially if it makes sense"). When a peer's requirement is complete (what, why and acceptance) and makes
  sense, the PM triages it, sets its ticket `in_progress`, runs the implement-then-review loop and lands it,
  then reports. A preview, an unclear ask, or one that does not make sense is still raised with the user
  first. Cutting a release stays the user's call.
- **Check the board before reporting a status to the user:** `list --active`. It must match what is actually
  in flight, and any drift is fixed first.
- Make sure the viewer runs on 18510 at session start and after a long quiet gap.
- **Our board is ours.** The store `.claude/tickets/`, its tickets, our settings (prefix, port, peers, enums,
  tags) and how we run it belong to this project. Nobody else changes a ticket's status here.
- **The `Ticket Master` session maintains the ticket system's source** (the user, 2026-09-30): its code,
  versioning and changes. That covers `tools/tickets/`, the `tickets` skill's logic and the rules doc's shared
  procedure. So that logic survives every distribution and update, we do not edit it locally. Only the skill's
  Settings table and our project-specific values are ours to edit.

  Ticket Master keeps no ticket board. Report a problem or a wanted change to it as a plain message: what was
  seen against what was expected, the repro, and the version. It records the report as a backlog item (`B<n>`
  in its `BACKLOG.md`) and confirms in a line. Record that B-number on our own ticket.

  When it announces a release, adopting it is our work: file a ticket, apply the release while keeping our
  Settings and store, and review skill and hook changes before install. We run 1.2.2 (SCH-0024), with no
  local changes; our icons are baked purple from `icon_color` `#68217a`.
