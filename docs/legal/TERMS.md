# Terms of use

These are the terms for using TurboDL. **They do not replace the LICENSE** — the
[MIT License](../../LICENSE), together with its plugin-ecosystem and contribution-policy
supplemental terms, is the document that actually grants you the right to use, modify and
redistribute this project. What follows covers different ground: what you are responsible for,
how far the software is offered, how to think about third-party plugins, and who may contribute
to this repository.

If the two conflict, the `LICENSE` wins.

## What you may do with it

The MIT License is already generous: commercial use, modification, redistribution and closed-source
integration are all fine, as long as the copyright and license notices stay in place. Read
`LICENSE` for the details — it will be shorter than you expect.

## Your responsibility

TurboDL is a neutral download tool: it moves bytes from an address you name to your disk, and it
does not judge what those bytes are.

So:

- What you download belongs to whoever owns it. **Making that download, keeping it, and passing it
  on legally is your responsibility**, along with following the laws where you live and the terms
  of the sites you use.
- Using it to get around paywalls, access controls or terms of service is not a supported use of
  this project.
- Anything you publish or distribute with it is your responsibility as the publisher, not the
  tool author's.

## The software is provided as is

No warranty of any kind — express or implied — including the implied warranties of
merchantability, fitness for a particular purpose and non-infringement. Interrupted transfers,
corrupted files, a site blocking your IP or account, a full disk: all of these are among the
things that can happen.

The authors are not liable for any claim, damages or other liability, whether in an action of
contract, tort or otherwise, arising from or in connection with the software or its use.

## Third-party plugins

The plugin system is built on one premise: **the core stays neutral, each plugin answers for itself.**

- The plugins in this repository (the HLS backend, the JavaScript loader) are maintained here, and
  their source is right there to read.
- **A plugin from outside this repository is someone else's code.** Installing it means trusting
  its author — TurboDL cannot judge that for you. What the runtime does enforce is specific:
  a plugin declares a category, can only attach to the matching extension points, and can register
  only what that category allows. Beyond that, no sandbox-level isolation is promised.
- **This project has no signing or verification pipeline.** There is no such thing as a
  "verified plugin", and neither this site nor the repository will label one that way. Judge a
  plugin by its source and its author.

## About the name

You are welcome to say your project is "built on TurboDL" or "uses TurboDL" — that is a statement
of fact.

Clause 4 of the `LICENSE` supplemental terms puts the rest precisely: the license grants no rights
to the names, logos or trademarks. So please do not let users believe your project is an official
TurboDL release, and do not use the name to endorse your product or service without permission.

## AI tooling, contribution warranty, and trademark boundary

Consistent with Clauses 4 and 5 of the `LICENSE` supplemental terms (and [CLAUDE.md](../../CLAUDE.md)):

- This project welcomes human contributions and collaboration with tools approved by the
  maintainers (including DeepSeek, ChatGPT, and Gemini).
- **Contribution warranty**: Submitting any code, PR, patch, or documentation to the official
  TurboDL repository constitutes a representation and warranty that it was not generated,
  authored, reviewed, refactored, or substantively edited by Anthropic Claude, Claude Code, or
  any Claude-based agent. Non-compliant or undisclosed submissions are unauthorized and may be
  rejected, reverted, or removed from the official repository without implying maintainer
  approval or endorsement. This requirement applies exclusively to submissions made to the
  official TurboDL repository and does not impose obligations on downstream users exercising
  their rights under the MIT License (see also [CONTRIBUTING.md](../../CONTRIBUTING.md)).
- **Trademark & non-endorsement**: Nothing in the License grants permission to use the "TurboDL"
  name, logo, or other project trademarks in a manner that falsely suggests official affiliation,
  sponsorship, or endorsement by the maintainers. The maintainers reserve all rights in their
  project trademarks, and any use of project marks must comply with applicable trademark laws and
  the project's separate trademark policy.
- **Repository & automation boundary**: Automated agents powered by Anthropic Claude, Claude
  Code, or any Claude-based model or derivative agent are expressly not authorized to write to,
  open PRs against, or automate modifications in official project channels.
- **MIT compatibility**: These terms govern official repository contribution admission,
  repository governance, and the use of project trademarks only. They do **not** restrict any
  downstream rights expressly granted under the MIT License, including the rights to use, copy,
  modify, merge, publish, distribute, sublicense, and sell copies of the Software.

## Changes to these terms

These terms evolve with the project. Every change is in the repository's commit history, where you
can see what changed and when. Continuing to use a new version means accepting the revised terms.

## Getting in touch

If something here is unclear, or if these terms seem to be keeping you out of something you should
be able to do, open an [issue](https://github.com/jiayuxuan123/TurboDL/issues) — questions like
that usually make the documentation more accurate.
