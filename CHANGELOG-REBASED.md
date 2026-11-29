# KeePassXC Rebased Changelog

Changes of KeePassXC Rebased compared to [KeePassXC](https://github.com/keepassxreboot/keepassxc).
Changes of KeePassXC itself are listed in [CHANGELOG.md](CHANGELOG.md); each release below names
the KeePassXC version it is based on.

## Unreleased (based on KeePassXC 2.8.0 development)

Upstream synchronized through `98c81033` (2026-11-28).

### New Features
- Search in all keyboard layouts: a search word also matches as if it was typed in any other
  keyboard layout enabled in the system, e.g. `ецшееук` finds `twitter` (macOS, Windows; enabled
  by default, minimum word length configurable)
- Prompt for quick unlock (Touch ID / Windows Hello) right away when the quick unlock screen of a
  database appears in the main window, once each time it appears (enabled by default)
- Paste copied local files and clipboard images into entry attachments using the Paste button
  or the system paste shortcut while the attachment list has focus; images are stored as PNG files

### Changes
- Renamed to KeePassXC Rebased with its own macOS bundle identifier, launch agent and, on macOS
  and Windows, its own settings
- Check for updates in the KeePassXC Rebased releases
- The fork and the official KeePassXC never run at the same time: the fork refuses to start while
  the official one is running, and an official KeePassXC started later hands over to the fork
- macOS: the app no longer freezes while the Touch ID prompt is shown
- While a database is being unlocked, its unlock dialog stays open on that database and no database
  tab can be closed until the unlock finishes
- macOS: configure signing for the fork's own Apple Developer team and provisioning profile;
  do not bundle the official KeePassXC provisioning profile
- macOS: deploy only the Qt plugins needed by the application and sign the completed bundle
  after packaging its resources
- Include license texts and copyright notices in application packages, with support for collected
  notices of bundled third-party libraries
- macOS: check that notarization was accepted and validate the stapled notarization ticket
- Preserve numeric comparison of `-rebasedN` releases alongside the updated upstream version checker
- Save the trimmed password when accepting the upstream warning about leading or trailing spaces;
  keeping the spaces leaves the password unchanged
- Keep external attachment editing sessions active across Apply and reopening the entry, and
  preserve accepted external edits without applying stale changes to removed or replaced attachments
- Recognize local clipboard file URLs with a `localhost` host; ignore remote file URLs
- macOS: bundle the Qt SVG icon engine so entry editor and other application icons render correctly
- macOS: use numeric bundle version fields and a separate build number for distribution
