# Changelog

## 0.1.0 — unreleased

- Bar clock with a calendar popup: month grid with event dots, agenda for the
  selected day, event details, editor and account management.
- C++/Qt backend (`omarchy-calendars`) with a provider interface; Google
  Calendar is the first provider.
- Sign-in with OAuth 2.0 + PKCE through the system browser; refresh tokens in
  the Secret Service keyring (file fallback).
- Create, edit and delete events, including single occurrences or whole
  recurring series; changes are queued offline, coalesced and sent in order;
  remote edits are detected with ETags.
- Desktop reminders through org.freedesktop.Notifications.
- English, Russian, Spanish, Simplified Chinese, Korean and Japanese.
