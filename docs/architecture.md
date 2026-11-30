# Architecture

```
 Omarchy shell (Quickshell, QML)                      C++ backend (Qt Core/Network/DBus)
 ┌──────────────────────────────┐   argv + stdin    ┌──────────────────────────────────────┐
 │ BarWidget.qml  clock label   │  ───────────────▶ │ main.cpp     commands, JSON out      │
 │ Panel.qml      grid, agenda, │      run.sh       │ Engine       sync, queue, overlay    │
 │                editor, accts │  ◀─────────────── │ Store        accounts/cache/queue    │
 │ Model.js       date/event    │   one JSON line   │ providers/   Provider interface      │
 │                math (tested) │                   │   GoogleProvider (Calendar API v3)   │
 └──────────────────────────────┘                   │ OAuth2       PKCE + loopback         │
                                                    │ SecretStore  Secret Service / file   │
                                                    │ Notifier     org.freedesktop.Notif.  │
                                                    └──────────────────────────────────────┘
```

## Process model

The panel starts a short-lived backend process for each request: `events`, `sync`, `create`, `login`, and so on. Each process prints one JSON object and exits. `login` also prints a progress line carrying the browser URL.

Writers serialize on an `flock` in the state directory, so several widgets (one per monitor) or a timer firing during an edit cannot corrupt files. Reads (`events`, `status`) take no lock; every file is replaced atomically.

`run.sh` builds the backend with `qmake6` + `make` into `~/.cache/omarchy-calendars/omarchy-calendars-<hash>`:
- the hash covers all backend sources, so a changed source tree triggers a rebuild;
- the build happens outside the plugin folder, so it does not cause hot reloads.

## Data flow

1. **Sync**
   1. `push()` sends queued changes first.
   2. Each account lists its calendars. Show/hide choices are kept, and the cache of calendars that disappeared is deleted.
   3. Each enabled calendar lists its events in the window, one month back to a year ahead by default. Recurring series arrive expanded (`singleEvents=true`).
   4. The result replaces everything the cache held for that window, and the window is recorded as covered.
2. **View.** `events <from> <to>` reads the cache and lays the queue over it:
   - creates are added;
   - updates are applied;
   - deletes are hidden;
   - failed deletes stay visible, marked as failed.

   The panel asks for the six weeks the grid shows. If that range is not covered (you browsed far ahead), it starts a sync for that range once.
3. **Edit.** `create`, `update` and `delete` validate the input and append to the queue. With `--push` they send immediately. Coalescing rules:
   - editing an unsent create rewrites the create;
   - deleting an unsent create removes it, so nothing reaches the server;
   - repeated updates merge their changed-field sets;
   - a delete drops the pending updates of the event it deletes.
4. **Push.** Operations are sent in queue order:
   - **Transient errors** (network, 429, 5xx, expired sign-in): the operation stays queued, and later operations of the same account are held back so they cannot overtake it.
   - **Permanent errors** (403, 412 conflict, 404 for an update): the operation is marked failed. The panel offers *Retry* or *Discard*.

## Safety properties

- **Idempotent create.** The event id is generated on this machine (26 base32hex characters). A retried POST after a lost response gets 409 and fetches the existing event instead of creating a duplicate.
- **No lost remote edits.** Updates and deletes of a single event send `If-Match: <etag>`. A change made elsewhere surfaces as `changed_remotely` rather than being overwritten.
- **Minimal PATCH.** Only changed fields are sent. Google's HTML descriptions, attachments and conference data survive edits of other fields.
- **Recurring events.** An occurrence is edited or deleted through its instance id. *All events* edits title, description, location and reminders through the series id. Times can be changed only for a single occurrence.
- **Bounded input.** Every response, file, string, list and page count has a limit (`Common.h`). Text from Google is stripped of control characters. HTML descriptions become plain text. Links must be `https://`.
- **Credentials.**
  - Refresh tokens are stored only in the SecretStore.
  - Access tokens live in the memory of one process.
  - `logout` revokes the token at Google before deleting it locally.
- **No shell interpolation.** QML passes arguments as an argv list. Event content goes over stdin. Notifications go over D-Bus with escaped bodies.

## Adding a provider

1. Implement `Provider` (`backend/src/providers/Provider.h`) for the service, translating its format to `Event` / `CalendarInfo` / `EventDraft`. `createEvent` must be idempotent for a given `draft.id`.
2. Construct it in `makeProvider()` and set `available: true` in `providerCatalog()`.
3. Add a sign-in path to `cmdLogin` in `main.cpp`. OAuth providers reuse `oauth::loopbackLogin`. CalDAV takes a server URL, a user name and an app password through stdin, and stores the password in the SecretStore.
4. Add `provider.<kind>` strings to the catalogs and turn the "coming later" row in the accounts page into a sign-in button.

Storage, the queue, sync, reminders and the whole panel stay unchanged.
