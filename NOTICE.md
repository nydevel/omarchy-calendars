# Attribution

- **Omarchy clock.** `BarWidget.qml`, `WallClock.qml`, the clock functions in
  `Model.js` and the month grid in `Panel.qml` derive from the built-in
  `omarchy.clock` plugin of [Omarchy](https://github.com/basecamp/omarchy),
  MIT licensed, copyright David Heinemeier Hansson.
- **Feature idea.** The feature set (calendar in the bar clock, agenda,
  editing, queued sync, reminders) follows
  [i4w7w4a/omarchy-google-calendar-oauth](https://github.com/i4w7w4a/omarchy-google-calendar-oauth).
  No code from it is used: its Python scripts, Caldir runtime and GNOME
  Online Accounts sign-in were replaced by the C++ backend in `backend/`.

Google and Google Calendar are trademarks of Google LLC. This project is not
affiliated with or endorsed by Google.
