# TurboDL Link Relay

A Manifest V3 popup extension that copies the current tab URL or a shell-specific TurboDL CLI command for review.

## Install as an unpacked extension

1. Unzip `turbodl-link-relay.zip`.
2. Open `chrome://extensions/`.
3. Enable Developer mode.
4. Choose “Load unpacked” and select the unzipped folder.

## Permissions

- `tabs`: read the active tab URL and title.
- `storage`: keep up to five explicitly saved links locally. Saving is off by default; query/fragment links are not saved, and history can be cleared.

Only Bash/Zsh and PowerShell command quoting is provided; Windows CMD is not supported. It does not execute commands. Review the command before running.

The extension does not inject content scripts, read page content, call remote APIs, or upload browsing history.
