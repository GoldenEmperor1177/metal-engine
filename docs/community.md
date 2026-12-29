# Community chat

The project has a community chat server for questions, help and showing what you ported. This page
says how it is laid out and how it relates to GitHub, so that a moderator can set it up and a user
knows where to go.

## Where things go

| For | Use |
|-----|-----|
| A bug, a missing feature, a decision, anything that should be tracked | A GitHub issue |
| A change to the code or documents | A GitHub pull request |
| "How do I...", "is this supposed to work", "has anyone ported X" | The chat |
| Announcements: releases, compatibility news | The chat's announcements channel, mirrored from GitHub |

The rule of thumb: if the answer should still be findable in a year, it belongs in an issue or the
documents, not in the chat. A moderator who sees a bug report in the chat asks for an issue and
helps write it.

## Channels

| Channel | Purpose | Who can post |
|---------|---------|--------------|
| `#start-here` | What the project is and is not, the rules, how to ask for help, links to the README, getting started and the issue tracker | Moderators |
| `#announcements` | Releases and notable changes | Maintainers |
| `#general` | Conversation about the project, Direct3D 12 and Metal | Everyone |
| `#help` | Getting your program to build and run on the layer. Use the template below | Everyone |
| `#compatibility` | Which programs, engines and samples run, and what each needed. Results with a macOS version and a chip, please | Everyone |
| `#contributing` | Discussing a change before and during a pull request, finding something to work on, review questions | Everyone |
| `#showcase` | Programs and pictures made with it | Everyone |
| `#off-topic` | Anything else that follows the rules | Everyone |

Start with these and add a channel only when a topic is busy enough to drown another.

## Roles

- **Maintainer:** merges changes and decides what the project does. Can post announcements.
- **Moderator:** keeps the rules in the code of conduct, in the chat and on GitHub.
- **Contributor:** a person with a merged change. Given on request, a courtesy and nothing more.
- Everybody else has no role.

## Pinned messages

**`#start-here`**

> Metal Engine is a Direct3D 12 implementation for macOS: you build a D3D12 program's source
> against it and its calls go to Metal. It does not run Windows executables.
>
> - Bugs and feature requests: a GitHub issue, please, so they are not lost.
> - Questions: `#help`. Say your macOS version and chip, and paste the messages from
>   `ME_SetLogCallback`.
> - Rules: be kind, keep it on topic, and never post leaked or proprietary code. The full text is in
>   CODE_OF_CONDUCT.md.
> - Want to help: read CONTRIBUTING.md, then say hello in `#contributing`.

**`#help`**

> To get a useful answer, include: the macOS version and chip; what you were trying to do; what
> happened instead; the messages from `ME_SetLogCallback`; and the smallest piece of code that shows
> it. If it turns out to be a bug, we will ask you to open an issue.

## Moderating

- Remove leaked or proprietary code at once and tell the poster why.
- Move bug reports to an issue and link it in the thread.
- Reports and appeals follow the code of conduct. Two moderators is better than one: nobody should
  be the only person able to act.
- Keep the chat's own rules in step with `CODE_OF_CONDUCT.md`; the repository is the source.

## Automation

A webhook can post commits, releases and new issues into the chat, so that the chat shows what is
happening without anyone copying it over. Post releases to `#announcements` and the rest to a
read-only `#github` channel, so that conversation stays in the other channels. Keep the webhook's
address out of the repository: it goes in the repository's own settings.
