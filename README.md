<p align="center"><img src="assets/logo-512.png" width="128" alt=""></p>

# Omarchy Calendars

Your calendars in the Omarchy bar. The bar clock opens a month grid with your events marked on it, the selected day's agenda, and pages to create, edit and delete events. Reminders arrive as desktop notifications.

Google Calendar is the first provider. The backend is built around a provider interface, so CalDAV (Nextcloud, Fastmail, iCloud, Yandex), Microsoft 365 and read-only ICS subscriptions can be added later without touching the rest.

- **No desktop-environment dependencies.** Sign-in is standard OAuth 2.0 with PKCE in your normal browser. Tokens go to the freedesktop Secret Service keyring, which `gnome-keyring` (shipped with Omarchy), KeePassXC, KWallet and oo7 all provide.
- **C++ backend.** A single binary built with Qt 6 Core, Network and DBus, all of which are already installed as part of Omarchy. QML handles only the user interface.
- **Works offline.** Edits are queued and sent in order once the connection is back. Editing an unsent event updates the queued change instead of adding another.
- **Six languages:** English, Russian, Spanish, Simplified Chinese, Korean and Japanese. Every other language falls back to English.

## Install

Requirements: Omarchy 4.5 or later, `base-devel` (a C++ compiler and make), `qt6-base`, `rsync` and `jq`.

```bash
git clone https://github.com/nydevel/omarchy-calendars.git
cd omarchy-calendars
./install-local                  # copy into ~/.config/omarchy/plugins and build the backend
./install-local --replace-clock  # …and put it in the bar instead of the stock clock
```

`--replace-clock` backs up `shell.json` to `~/.local/state/omarchy-calendars/backups/` and keeps your clock format settings. To undo:

```bash
./uninstall          # restore the stock clock; keep accounts and events
./uninstall --purge  # also sign out of every account and delete local data
```

The backend builds itself on first use through `run.sh`, which takes about 10 seconds. The binary is placed in `~/.cache/omarchy-calendars/` and is rebuilt automatically when the sources change.

### Google sign-in

Google only lets an application sign in with an OAuth client registered in Google Cloud. A published build ships the project's own client, so users only see **Sign in**. Until that client exists, create one for yourself as described in [docs/google-oauth-client.md](docs/google-oauth-client.md). It takes about five minutes.

## Use

| Action | Mouse | Keyboard (panel open) |
| --- | --- | --- |
| Open the calendar | click the clock | |
| Cycle clock formats | right-click the clock | |
| Time zone menu | middle-click the clock | |
| Change month / year | chevrons, scroll wheel | ← → / ↑ ↓, `[` `]`, `{` `}` |
| Back to today | click the big date | `T` |
| Select a day | click it | |
| New event | `+`, or double-click a day | `N` |
| Sync now | ↻ | `S` |
| Accounts and calendars | ⚙ | `A` |
| Save in the editor | | `Enter` in the title, `Ctrl+Enter` anywhere |
| Back / close | | `Esc` |

Settings appear in Omarchy's widget settings:

- **Sync every:** background download interval, 15 minutes by default.
- **Send changes right away:** on by default.
- **Event reminders:** on by default.

Shell IPC:

```bash
omarchy-shell shell toggle io.github.nydevel.calendars
omarchy-shell io.github.nydevel.calendars sync
omarchy-shell io.github.nydevel.calendars status
```

## Backend CLI

The panel and the backend talk only through `run.sh` and JSON, so the backend can be used and debugged on its own:

```bash
./run.sh status                       # accounts, sync state, unsent changes
./run.sh login google                 # browser sign-in
./run.sh sync                         # send queued changes, then download
./run.sh events 2026-11-01 2026-12-01 # cached events in a range
echo '{"account":"…","calendar":"…","title":"Lunch","start":"2026-11-24T12:00:00+05:00","end":"2026-11-24T13:00:00+05:00"}' \
  | ./run.sh create --push
```

The full command list is at the top of [backend/src/main.cpp](backend/src/main.cpp). [docs/architecture.md](docs/architecture.md) explains how the pieces fit together.

## Files and privacy

| What | Where |
| --- | --- |
| Accounts, chosen calendars, optional `google-client.json` | `~/.config/omarchy-calendars/` |
| Cached events | `~/.local/share/omarchy-calendars/events/` |
| Unsent changes, sync status, shown reminders, lock | `~/.local/state/omarchy-calendars/` |
| Refresh tokens | Secret Service keyring (`~/.local/state/omarchy-calendars/secrets/` only when no keyring is running) |
| Backend binary | `~/.cache/omarchy-calendars/` |

All files are written atomically with mode `0600` in `0700` directories. Access tokens are kept in memory only. The backend connects only to `accounts.google.com`, `oauth2.googleapis.com` and `www.googleapis.com`, over HTTPS without following redirects. Event text reaches the backend through stdin and D-Bus, never through command-line arguments, and is shown as plain text.

Google scopes requested:
- `calendar.events`: read and write events;
- `calendar.calendarlist.readonly`: list your calendars.

## Development

```bash
# Backend tests (no network, no real account)
mkdir -p ~/.cache/omarchy-calendars-dev/tests && cd ~/.cache/omarchy-calendars-dev/tests
qmake6 ~/Work/omarchy-calendars/backend/tests/tests.pro && make -j8 && ./tst_backend
OC_TEST_SECRET_SERVICE=1 ./tst_backend secretServiceRoundTrip   # touches your keyring

# Model and translation tests
node --test tests/*.mjs
TZ=America/Santiago node --test tests/*.mjs

omarchy plugin validate .
```

Translations live in `i18n/*.json`. Add a key to every catalog; `tests/test_i18n.mjs` checks that keys, placeholders and plural forms match.

## Support the project

If Omarchy Calendars is useful to you, you can support its development through [GitHub Sponsors](https://github.com/sponsors/nydevel).

## License

MIT. Parts derive from Omarchy's built-in clock; see [NOTICE.md](NOTICE.md).
